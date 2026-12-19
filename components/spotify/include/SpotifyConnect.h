#pragma once
// Spotify Connect (cspot) as a self-contained component.
//
// This header is the only part visible to ESPuino: it must not pull in any cspot/bell header,
// because those clash with ESPuino and Arduino (HTTPClient.h, fmt, macros from values.h).

#include <stdint.h>

namespace SpotifyConnect {

struct Config {
	const char *deviceName; // name shown in the Spotify app (copied)
	int i2sBclk;
	int i2sLrc;
	int i2sDout;
	void (*restartKeepingMode)(); // restart that comes back in Spotify mode
	bool (*isWifiConnected)();
};

// Starts the cspot task (stack in PSRAM). Call once WiFi is connected. False if PSRAM is missing.
bool start(const Config &config);

bool isSessionActive();
bool isPlaying();

void playPause();
void next();
void previous();

// Output gain 0..1 (linear, already shaped by the caller's volume curve)
void setGain(float gain);
// Slider position in the Spotify app, 0..65535
void sendRemoteVolume(int volume);
// Volume set in the Spotify app (0..65535) since the last call; false if none
bool takeRemoteVolume(int &volume);

} // namespace SpotifyConnect
