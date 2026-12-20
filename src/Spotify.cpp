#include <Arduino.h>
#include "settings.h"

#include "Spotify.h"

#include "Log.h"
#include "System.h"

#ifdef SPOTIFY_ENABLE

	#include "AudioPlayer.h"
	#include "SpotifyConnect.h"
	#include "Wlan.h"
	#include "values.h"

	#include <math.h>

// Wlan.cpp / AudioPlayer.cpp
extern const String getHostname();
extern float Audio_GetVolume(float t);

static bool Spotify_Enabled = false;
static bool Spotify_Started = false;
static String Spotify_DeviceName;
static uint8_t Spotify_LastRemoteVolume = 0xff; // ESPuino scale, last value known to the Spotify app

static int Spotify_ToRemote(uint8_t volume) {
	return (int) ((uint32_t) volume * 65535u / AUDIOPLAYER_VOLUME_MAX);
}

static bool Spotify_WifiConnected() {
	return Wlan_IsConnected();
}

void Spotify_Init(void) {
	if (System_GetOperationMode() != OPMODE_SPOTIFY) {
		return;
	}
	Spotify_Enabled = true;
	Spotify_DeviceName = getHostname();
	if (!Spotify_DeviceName.length()) {
		Spotify_DeviceName = "ESPuino";
	}
	Spotify_ApplyVolume(AudioPlayer_GetCurrentVolume());
	Log_Printf(LOGLEVEL_NOTICE, "Spotify mode: '%s' appears in the Spotify app once WiFi is up", Spotify_DeviceName.c_str());

	// entered by a Spotify card: start its album/playlist as soon as the session is ready
	const char *card = System_GetSpotifyStartCard();
	if (card[0]) {
		Log_Printf(LOGLEVEL_NOTICE, "Spotify card: %s", card);
		SpotifyConnect::playCard(card);
	}
}

// "spotify:album:", "spotify:playlist:" or "spotify:track:" + 22 base62 chars, the rest of fileOrUrl
// (after a space) is just a label
static bool Spotify_ExtractCardUri(const char *fileOrUrl, char *uri, size_t size) {
	static const char *const prefixes[] = {"spotify:album:", "spotify:playlist:", "spotify:track:"};
	constexpr size_t idLen = 22;
	size_t prefixLen = 0;
	for (const char *prefix : prefixes) {
		if (fileOrUrl && strncmp(fileOrUrl, prefix, strlen(prefix)) == 0) {
			prefixLen = strlen(prefix);
		}
	}
	if (prefixLen == 0 || size <= prefixLen + idLen) {
		return false;
	}
	for (size_t i = 0; i < idLen; i++) {
		if (!isalnum((unsigned char) fileOrUrl[prefixLen + i])) {
			return false;
		}
	}
	const char end = fileOrUrl[prefixLen + idLen];
	if (end != '\0' && end != ' ') {
		return false;
	}
	memcpy(uri, fileOrUrl, prefixLen + idLen);
	uri[prefixLen + idLen] = '\0';
	return true;
}

void Spotify_PlayCard(const char *fileOrUrl) {
	char uri[48];
	if (!Spotify_ExtractCardUri(fileOrUrl, uri, sizeof(uri))) {
		Log_Printf(LOGLEVEL_ERROR, "Spotify card: no valid album/playlist/song in '%s'", fileOrUrl ? fileOrUrl : "");
		System_IndicateError();
		return;
	}
	switch (System_GetOperationMode()) {
		case OPMODE_SPOTIFY:
			// the card that switched into Spotify mode is still on the reader: its album/playlist is already starting
			if (System_IsModeSwitchCardGuardActive() && strcmp(uri, System_GetSpotifyStartCard()) == 0) {
				return;
			}
			Log_Printf(LOGLEVEL_NOTICE, "Spotify card: %s", uri);
			SpotifyConnect::playCard(uri);
			break;
		case OPMODE_NORMAL:
			if (!System_RestartIntoSpotifyWithCard(uri)) {
				Log_Println("Spotify card: cannot switch to Spotify mode", LOGLEVEL_ERROR);
				System_IndicateError();
			}
			break;
		default:
			Log_Println("Spotify card: not possible in this operation mode", LOGLEVEL_ERROR);
			System_IndicateError();
			break;
	}
}

void Spotify_Cyclic(void) {
	if (!Spotify_Enabled) {
		return;
	}
	if (!Spotify_Started && Wlan_IsConnected()) {
		Spotify_Started = true;
		Wlan_SetPowerSave(false); // stable stream
		SpotifyConnect::Config config {};
		config.deviceName = Spotify_DeviceName.c_str();
		config.i2sBclk = I2S_BCLK;
		config.i2sLrc = I2S_LRC;
		config.i2sDout = I2S_DOUT;
		config.restartKeepingMode = System_RestartKeepingSpotifyMode;
		config.isWifiConnected = Spotify_WifiConnected;
		if (!SpotifyConnect::start(config)) {
			Log_Println("Spotify: cannot start (PSRAM missing?)", LOGLEVEL_ERROR);
			System_IndicateError();
			return;
		}
		// the app's slider starts at ESPuino's current volume
		Spotify_LastRemoteVolume = AudioPlayer_GetCurrentVolume();
		SpotifyConnect::sendRemoteVolume(Spotify_ToRemote(Spotify_LastRemoteVolume));
	}

	// volume changed in the Spotify app -> ESPuino volume (clamped to the speaker/headphone/night limits)
	int remote;
	if (SpotifyConnect::takeRemoteVolume(remote)) {
		const uint8_t vol = (uint8_t) (((uint32_t) remote * AUDIOPLAYER_VOLUME_MAX + 32767u) / 65535u);
		Spotify_LastRemoteVolume = vol;
		AudioPlayer_SetVolume(vol); // calls back into Spotify_ApplyVolume()
	}

	// keep ESPuino awake while music plays; paused, the normal inactivity timeout sends it to sleep
	static uint32_t lastActivity = 0;
	if (SpotifyConnect::isPlaying() && millis() - lastActivity > 1000) {
		lastActivity = millis();
		System_UpdateActivityTimer();
	}
}

bool Spotify_IsPlaying(void) {
	return Spotify_Started && SpotifyConnect::isPlaying();
}

bool Spotify_GetTrackProgress(double &percent) {
	uint32_t positionMs, durationMs;
	if (!Spotify_Started || !SpotifyConnect::trackProgress(positionMs, durationMs)) {
		return false;
	}
	// in 250 ms steps like the SD player, so the LEDs are not redrawn for every audio chunk
	positionMs -= positionMs % 250;
	percent = (double) positionMs * 100.0 / durationMs;
	return true;
}

void Spotify_PlayPause(void) {
	if (Spotify_Started) {
		SpotifyConnect::playPause();
	}
}

void Spotify_Next(void) {
	if (Spotify_Started) {
		SpotifyConnect::next();
	}
}

void Spotify_Previous(void) {
	if (Spotify_Started) {
		SpotifyConnect::previous();
	}
}

void Spotify_ApplyVolume(uint8_t volume) {
	if (!Spotify_Enabled) {
		return;
	}
	// same loudness curve as the SD/webstream player (the curve is in dB, 0 = mute)
	const float gain = (volume == 0) ? 0.0f : powf(10.0f, Audio_GetVolume((float) volume / AUDIOPLAYER_VOLUME_MAX) / 20.0f);
	SpotifyConnect::setGain(gain);
	// keep the app's slider in step (also when ESPuino clamped a value coming from the app)
	if (Spotify_Started && volume != Spotify_LastRemoteVolume) {
		Spotify_LastRemoteVolume = volume;
		SpotifyConnect::sendRemoteVolume(Spotify_ToRemote(volume));
	}
}

#else // SPOTIFY_ENABLE

void Spotify_Init(void) { }
void Spotify_Cyclic(void) { }
bool Spotify_IsPlaying(void) {
	return false;
}
bool Spotify_GetTrackProgress(double &) {
	return false;
}
void Spotify_PlayPause(void) { }
void Spotify_Next(void) { }
void Spotify_Previous(void) { }
void Spotify_ApplyVolume(uint8_t) { }
void Spotify_PlayCard(const char *) {
	Log_Println("Spotify card, but this firmware has no Spotify support", LOGLEVEL_ERROR);
	System_IndicateError();
}

#endif
