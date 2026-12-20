
#include "SpotifyPlayer.h"

#include <algorithm>
#include <deque>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "BellDSP.h"
#include "BellUtils.h"
#include "CentralAudioBuffer.h"
#include "Logger.h"
#include "SpircHandler.h"
#include "StreamInfo.h"
#include "TrackPlayer.h"
#include "TrackQueue.h"
#include "esp_timer.h"

// 44.1 kHz, 16 bit, stereo
static constexpr uint64_t PCM_BYTES_PER_SECOND = 44100 * 2 * 2;

// hash of the data in the buffer -> track identifier, so cspot learns which queue entry really
// started playing (cspot PR #179); the last few entries are enough
static std::mutex idMtx;
static std::deque<std::pair<size_t, std::string>> idForHash;

SpotifyPlayer::SpotifyPlayer(std::unique_ptr<AudioSink> sink, std::shared_ptr<cspot::SpircHandler> handler, SpotifyPlayerListener listener)
	: bell::Task("player", 8 * 1024, 0, 0) {
	this->handler = handler;
	this->audioSink = std::move(sink);
	this->listener = std::move(listener);

	// 384 chunks of 4 KB ~ 9 s of audio (1.6 MB in PSRAM): headroom for weak WiFi
	this->centralAudioBuffer = std::make_shared<bell::CentralAudioBuffer>(384);
	this->dsp = std::make_shared<bell::BellDSP>(this->centralAudioBuffer);

	this->handler->getTrackPlayer()->setDataCallback([this](uint8_t *data, size_t bytes, std::string_view trackId) {
		auto hash = std::hash<std::string_view>()(trackId);
		{
			std::lock_guard<std::mutex> l(idMtx);
			if (idForHash.empty() || idForHash.back().first != hash) {
				idForHash.emplace_back(hash, std::string(trackId));
				if (idForHash.size() > 8) {
					idForHash.pop_front();
				}
			}
		}
		return this->centralAudioBuffer->writePCM(data, bytes, hash);
	});

	this->handler->setEventHandler([this](std::unique_ptr<cspot::SpircHandler::Event> event) {
		switch (event->eventType) {
			case cspot::SpircHandler::EventType::PLAY_PAUSE:
				if (std::get<bool>(event->data)) {
					this->pauseRequested = true;
				} else {
					this->isPaused = false;
					this->pauseRequested = false;
					this->fading = false;
				}
				CSPOT_LOG(info, "%s (%lld ms after boot)", std::get<bool>(event->data) ? "Pause" : "Play", (long long) (esp_timer_get_time() / 1000));
				if (this->listener.playState) {
					this->listener.playState(!std::get<bool>(event->data));
				}
				break;
			case cspot::SpircHandler::EventType::TRACK_INFO: {
				// sent when a track reaches the speaker: from here on its position counts
				auto info = std::get<cspot::TrackInfo>(event->data);
				this->durationMs = info.duration;
				this->basePositionMs = this->requestedPositionMs.exchange(0);
				this->playedBytes = 0;
				this->reportProgress();
				CSPOT_LOG(info, "Track: %s - %s (%s)", info.artist.c_str(), info.name.c_str(), info.album.c_str());
				if (this->listener.track) {
					this->listener.track(info.artist, info.name);
				}
				break;
			}
			case cspot::SpircHandler::EventType::FLUSH:
				this->centralAudioBuffer->clearBuffer();
				break;
			case cspot::SpircHandler::EventType::SEEK:
				this->centralAudioBuffer->clearBuffer();
				this->basePositionMs = (uint32_t) std::max(0, std::get<int>(event->data));
				this->playedBytes = 0;
				this->reportProgress();
				break;
			case cspot::SpircHandler::EventType::DISC:
				this->centralAudioBuffer->clearBuffer();
				this->durationMs = 0;
				this->reportProgress();
				CSPOT_LOG(info, "Disconnected from the Spotify app");
				if (this->listener.disconnected) {
					this->listener.disconnected();
				}
				break;
			case cspot::SpircHandler::EventType::PLAYBACK_START:
				this->requestedPositionMs = (uint32_t) std::max(0, std::get<int>(event->data));
				this->isPaused = true;
				this->playlistEnd = false;
				this->centralAudioBuffer->clearBuffer();
				break;
			case cspot::SpircHandler::EventType::DEPLETED:
				this->playlistEnd = true;
				break;
			case cspot::SpircHandler::EventType::VOLUME:
				if (this->listener.remoteVolume) {
					this->listener.remoteVolume(std::get<int>(event->data));
				}
				break;
			default:
				break;
		}
	});
	startTask();
}

void SpotifyPlayer::runTask() {
	std::scoped_lock lock(runningMutex);
	bell::CentralAudioBuffer::AudioChunk *chunk;
	size_t lastHash = 0;

	while (isRunning) {
		if (this->isPaused) {
			BELL_SLEEP_MS(10);
			continue;
		}
		chunk = this->centralAudioBuffer->readChunk();

		if (this->pauseRequested) {
			this->pauseRequested = false;
			auto effect = std::make_unique<bell::BellDSP::FadeEffect>(44100 / 2, false, [this]() {
				this->isPaused = true;
				this->fading = false;
			});
			this->fading = true;
			this->dsp->queryInstantEffect(std::move(effect));
		}

		if (chunk && chunk->pcmSize > bell::CentralAudioBuffer::PCM_CHUNK_SIZE) {
			CSPOT_LOG(error, "Corrupt audio chunk (%u B), clearing buffer", (unsigned) chunk->pcmSize);
			this->centralAudioBuffer->clearBuffer();
			continue;
		}
		if (!chunk || chunk->pcmSize == 0) {
			if (this->playlistEnd) {
				this->handler->notifyAudioEnded();
				this->playlistEnd = false;
				if (this->listener.ended) {
					this->listener.ended();
				}
			}
			BELL_SLEEP_MS(10);
			continue;
		}
		if (lastHash != chunk->trackHash) {
			lastHash = chunk->trackHash;
			std::string id;
			{
				std::lock_guard<std::mutex> l(idMtx);
				for (auto &p : idForHash) {
					if (p.first == chunk->trackHash) {
						id = p.second;
					}
				}
			}
			this->handler->notifyAudioReachedPlayback(id);
		}
		if (this->fading) {
			this->dsp->process(chunk->pcmData, chunk->pcmSize, 2, 44100, bell::BitWidth::BW_16);
		}
		this->audioSink->feedPCMFrames(chunk->pcmData, chunk->pcmSize);
		this->playedBytes += chunk->pcmSize;
		this->reportProgress();
	}
}

void SpotifyPlayer::reportProgress() {
	if (!this->listener.progress) {
		return;
	}
	const uint32_t duration = this->durationMs;
	const uint64_t position = this->basePositionMs + this->playedBytes * 1000 / PCM_BYTES_PER_SECOND;
	this->listener.progress((uint32_t) std::min<uint64_t>(position, duration), duration);
}

void SpotifyPlayer::disconnect() {
	isRunning = false;
	std::scoped_lock lock(runningMutex);
}

