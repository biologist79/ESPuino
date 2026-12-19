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

	void runTask() override;
};

