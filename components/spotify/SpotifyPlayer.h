#pragma once

#include <functional>
#include <string>

#include <atomic>
#include <memory>
#include <mutex>

#include "AudioSink.h"
#include "BellTask.h"

namespace bell {
class BellDSP;
class CentralAudioBuffer;
} // namespace bell
namespace cspot {
class SpircHandler;
} // namespace cspot

// Pulls decoded PCM from cspot's buffer and feeds the I2S sink.
// Based on audio-mini-esp32 by pjwasowicz (GPL-3.0).
//
// Listener callbacks run on cspot's tasks (PSRAM stacks): they must only hand the data over
// (queue/atomics), never touch NVS, LEDs or the web server directly.
struct SpotifyPlayerListener {
	std::function<void(bool playing)> playState;
	std::function<void(int volume)> remoteVolume; // 0..65535 from the Spotify app
	std::function<void(const std::string &artist, const std::string &title)> track;
	std::function<void()> disconnected;
	// the last track of the queue has played out completely
	std::function<void()> ended;
	// position in the track that is playing (what reached the speaker) and its length, both in ms;
	// called often (every audio chunk), duration 0 = no track
	std::function<void(uint32_t positionMs, uint32_t durationMs)> progress;
};
class SpotifyPlayer : public bell::Task {
public:
	SpotifyPlayer(std::unique_ptr<AudioSink> sink, std::shared_ptr<cspot::SpircHandler> spircHandler, SpotifyPlayerListener listener);
	void disconnect();

private:
	std::shared_ptr<cspot::SpircHandler> handler;
	std::shared_ptr<bell::BellDSP> dsp;
	std::unique_ptr<AudioSink> audioSink;
	SpotifyPlayerListener listener;
	std::shared_ptr<bell::CentralAudioBuffer> centralAudioBuffer;

	std::atomic<bool> pauseRequested = false;
	std::atomic<bool> fading = false;
	std::atomic<bool> isPaused = true;
	std::atomic<bool> isRunning = true;
	std::mutex runningMutex;
	std::atomic<bool> playlistEnd = false;

	// track position: basePositionMs (start or seek target) + PCM bytes fed since then
	std::atomic<uint32_t> durationMs = 0;
	std::atomic<uint32_t> basePositionMs = 0;
	std::atomic<uint32_t> requestedPositionMs = 0; // from PLAYBACK_START, applies when the track reaches the speaker
	std::atomic<uint64_t> playedBytes = 0;
	void reportProgress();

	void runTask() override;
};

