#pragma once
#include <stdint.h>

// Spotify Connect (cspot) as ESPuino operation mode OPMODE_SPOTIFY.
//
// The mode is entered with a modification card (CMD_TOGGLE_SPOTIFY_MODE) via a restart and is never
// persistent: power-off, deep sleep or a crash always bring ESPuino back in normal mode.
// Music is chosen in the Spotify app; buttons, rotary encoder, headphone detection and the volume
// limits of ESPuino keep working. The Spotify login is stored in NVS namespace "cspot".

void Spotify_Init(void); // call in setup(), only does something in OPMODE_SPOTIFY
void Spotify_Cyclic(void); // call from loop()
bool Spotify_IsPlaying(void);
// Spotify mode with a track loaded: its position in percent (0..100) for the LED progress; false otherwise
bool Spotify_GetTrackProgress(double &percent);
void Spotify_PlayPause(void);
void Spotify_Next(void);
void Spotify_Previous(void);
// ESPuino volume (AUDIOPLAYER_VOLUME_MIN..MAX, already clamped) -> Spotify output gain and app slider
void Spotify_ApplyVolume(uint8_t volume);
// Spotify card (play mode SPOTIFY_CARD): fileOrUrl is "spotify:album:<id>", "spotify:playlist:<id>" or
// "spotify:track:<id>" plus an optional label after a space. Plays it in Spotify mode; in normal mode ESPuino restarts into Spotify mode first.
void Spotify_PlayCard(const char *fileOrUrl);
