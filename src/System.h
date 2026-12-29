#pragma once
#include <Preferences.h>

extern Preferences gPrefsRfid;
extern Preferences gPrefsSettings;

void System_Init_Rfid_Prefs(void);
void System_Init(void);
void System_Cyclic(void);
// Tells the loop supervisor that the loop task is alive. System_Cyclic() does that on every pass of
// loop(); an operation that legitimately keeps the loop task busy for minutes (e.g. a MediaHub
// download) has to call it as well, or the supervisor restarts the box after two minutes.
void System_LoopHeartbeat(void);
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
// Wake-up alarm: plays an RFID assignment at a time of day and wakes the box from deep-sleep for it.
// To be called after the alarm settings were written to NVS.
void System_ReloadAlarm(void);
// To be called when NTP has set the clock.
void System_NotifyTimeSynced(void);
// True if the clock was set (NTP) since the box was powered on. Without that there is no alarm.
bool System_IsTimeKnown(void);
// True if it was the alarm that woke the box from deep-sleep.
bool System_IsAlarmWakeup(void);
// For code that sends the box back to deep-sleep on its own, right after a wake-up (LPCD without a
// known card): sets the timer again for the alarm the box was sleeping towards. Call it right before
// esp_deep_sleep_start().
void System_RearmAlarmWakeup(void);
void System_SetLockControls(bool value);
void System_ToggleLockControls(void);
bool System_AreControlsLocked(void);
void System_IndicateError(void);
void System_IndicateOk(void);
bool System_IsWebControlAllowed(void);
bool System_SetOperationMode(uint8_t opMode);
uint8_t System_GetOperationMode(void);
uint8_t System_GetOperationModeFromNvs(void);
void System_esp_print_tasks(void);
void System_ShowWakeUpReason();
void System_PauseTasksDuringUpload(bool pause);
