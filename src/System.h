#pragma once
#include <Preferences.h>

extern Preferences gPrefsRfid;
extern Preferences gPrefsSettings;

void System_Init_Rfid_Prefs(void);
void System_Init(void);
void System_Cyclic(void);
void System_UpdateActivityTimer(void);
void System_RequestSleep(void);
void System_Restart(void);
// True once a restart or sleep/shutdown has been requested but not yet acted
// on (System_Cyclic() only runs the actual restart/sleep from loop() - a
// long-running blocking operation elsewhere, e.g. a MediaHub download, must
// poll this itself and bail out early so the request doesn't just sit there
// until that operation finishes on its own).
bool System_IsRestartOrSleepPending(void);
bool System_SetSleepTimer(uint8_t minutes);
void System_DisableSleepTimer();
bool System_IsSleepTimerEnabled(void);
uint32_t System_GetSleepTimerTimeStamp(void);
bool System_IsSleepPending(void);
uint8_t System_GetSleepTimer(void);
uint8_t System_GetSleepTimerRemainingMinutes(void);
// Night mode: dims the LEDs and is the hook further "it's bedtime" behaviour hangs off. Set by the
// long-press command, by every sleep trigger (timer, modification cards, MQTT) and by the
// single-random-track play mode.
void System_SetNightmode(bool enabled);
bool System_GetNightmode(void);
void System_ToggleNightmode(void);
void System_SetLockControls(bool value);
void System_ToggleLockControls(void);
bool System_AreControlsLocked(void);
void System_IndicateError(void);
void System_IndicateOk(void);
bool System_IsWebControlAllowed(void);
void System_SetOperationMode(uint8_t opMode);
uint8_t System_GetOperationMode(void);
uint8_t System_GetOperationModeFromNvs(void);
// Spotify mode: restart and come back in Spotify mode (used by cspot after session errors)
void System_RestartKeepingSpotifyMode(void);
// True for the first seconds after a switch into/out of Spotify mode: a card still lying on the
// reader must not toggle the mode straight back
bool System_IsModeSwitchCardGuardActive(void);
// Spotify card in normal mode: restart into Spotify mode and start this album/playlist/song there ("spotify:album:<id>",
// "spotify:playlist:<id>", "spotify:track:<id>").
// False (and no restart) if that is not possible from the current mode.
bool System_RestartIntoSpotifyWithCard(const char *cardUri);
// Album/playlist to start right after a switch into Spotify mode by a Spotify card, "" if none
const char *System_GetSpotifyStartCard(void);
void System_esp_print_tasks(void);
void System_ShowWakeUpReason();
void System_PauseTasksDuringUpload(bool pause);
