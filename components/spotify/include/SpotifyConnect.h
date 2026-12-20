#pragma once
// Spotify Connect (cspot) as a self-contained component.
//
// This header is the only part visible to ESPuino: it must not pull in any cspot/bell header,
// because those clash with ESPuino and Arduino (HTTPClient.h, fmt, macros from values.h).

#include <stdint.h>

namespace SpotifyConnect {

// cspot's HTTP server (ZeroConf login and the /espuino/... requests below)
constexpr int HTTP_PORT = 8080;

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

// Spotify card: play this album, playlist or single track ("spotify:album:<id>" / "spotify:playlist:<id>" /
// "spotify:track:<id>", id = 22 base62 chars). May be called before start(); it starts once the session is ready. The latest
// request wins.
void playCard(const char *uri);

// The web interface talks to the cspot HTTP server (HTTP_PORT) directly for Spotify cards:
//   GET /espuino/search?q=<text>&type=album|playlist|track
//                                  search  -> {"items":[{"uri","name","artist","image"[,"year"]}]}
//                                             ("artist" is the owner for playlists)
//   GET /espuino/info?uri=<uri>    album/playlist/track info -> {"uri","name","artist","tracks","truncated"}
//   GET /espuino/current           what is playing (album or playlist; a single track by itself) -> like /espuino/info
// Errors come as {"error":"<code>"}. Only available in Spotify mode, once the session runs.

bool isSessionActive();
bool isPlaying();
// Position and length of the track that is playing; false if there is none
bool trackProgress(uint32_t &positionMs, uint32_t &durationMs);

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
