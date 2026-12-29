#include <Arduino.h>
#include "settings.h"

#include "AudioPlayer.h"
#include "Cmd.h"
#include "Common.h"
#include "Led.h"
#include "Log.h"
#include "MediaHub.h"
#include "MemX.h"
#include "Mqtt.h"
#include "Queues.h"
#include "Rfid.h"
#include "RfidConfig.h"
#include "System.h"
#include "Web.h"

#include <atomic>
#include <inttypes.h>

unsigned long Rfid_LastRfidCheckTimestamp = 0;

// The one place that writes the linear NVS format Rfid_PreferenceLookupHandler()
// parses: #<fileOrUrl>#<lastPlayPos>#<playMode>#<trackLastPlayed>, with "0" as
// fileOrUrl for modification cards. Assembling it per call site is how a field
// like the MEDIAHUB marker gets overwritten by accident. Reads the value back,
// since putString()'s return value alone doesn't prove it landed.
// A music card that switches on night mode when it starts gets a fifth field,
// #1. It is only written when set, so every other assignment stays exactly as
// it was and is still understood by older firmware. Modification cards play
// nothing, and MediaHub cards are started by MediaHub.cpp, which doesn't know
// about it - neither gets the field.
bool Rfid_SaveAssignment(const char *cardId, const char *fileOrUrl, uint8_t playModeOrModId, uint32_t lastPlayPos, uint16_t trackLastPlayed, bool nightMode) {
	nightMode = nightMode && playModeOrModId < 100 && playModeOrModId != MEDIAHUB;
	char rfidString[275]; // longest path the web interface accepts, plus the numeric fields
	snprintf(rfidString, sizeof(rfidString) / sizeof(rfidString[0]), "%s%s%s%" PRIu32 "%s%u%s%" PRIu16 "%s%s",
		stringDelimiter, fileOrUrl, stringDelimiter, lastPlayPos, stringDelimiter, (unsigned) playModeOrModId, stringDelimiter, trackLastPlayed,
		nightMode ? stringDelimiter : "", nightMode ? "1" : "");
	gPrefsRfid.putString(cardId, rfidString);
	return gPrefsRfid.getString(cardId, "-1") == rfidString;
}

// The path can't contain the delimiter (the web interface refuses it), so the
// optional night-mode field is whatever follows the fifth one.
bool Rfid_AssignmentWantsNightmode(const char *assignment) {
	uint8_t delimiters = 0;
	for (const char *c = assignment; *c != '\0'; c++) {
		if (*c == stringDelimiter[0] && ++delimiters == 5) {
			return strtoul(c + 1, NULL, 10) != 0;
		}
	}
	return false;
}
char gCurrentRfidTagId[cardIdStringSize] = ""; // No crap here as otherwise it could be shown in GUI
char gOldRfidTagId[cardIdStringSize] = "X"; // Init with crap

// Tries to lookup RFID-tag-string in NVS and extracts parameter from it if found
void Rfid_PreferenceLookupHandler(void) {
#if defined(RFID_READER_TYPE_RUNTIME)
	BaseType_t rfidStatus;
	char rfidTagId[cardIdStringSize];
	char _file[255];
	uint32_t _lastPlayPos = 0;
	uint16_t _trackLastPlayed = 0;
	uint32_t _playMode = 1;

	rfidStatus = xQueueReceive(gRfidCardQueue, &rfidTagId, 0);
	if (rfidStatus == pdPASS) {
		System_UpdateActivityTimer();
		strncpy(gCurrentRfidTagId, rfidTagId, cardIdStringSize - 1);
		Log_Printf(LOGLEVEL_INFO, "%s: %s", rfidTagReceived, gCurrentRfidTagId);
		Web_SendWebsocketData(0, WebsocketCodeType::CurrentRfid); // Push new rfidTagId to all websocket-clients
		String s = "-1";
		if (gPrefsRfid.isKey(gCurrentRfidTagId)) {
			s = gPrefsRfid.getString(gCurrentRfidTagId, "-1"); // Try to lookup rfidId in NVS
		}
		if (!s.compareTo("-1")) {
	#ifdef MQTT_ENABLE
			publishMqtt(topicRfid, gCurrentRfidTagId, false); // Publish unknown RFID to MQTT so that it can be handled by the user
	#endif
			// Not in NVS -- but a registered MediaHub may already know this card,
			// in which case it's adopted here instead of having to be assigned by
			// hand first (forum #4779). Only in normal mode: in the Bluetooth
			// modes an unknown card means "get me out of here", which is exactly
			// what the escape below does, and there's no decoder of ours to play
			// anything with anyway.
			if (System_GetOperationMode() == OPMODE_NORMAL && MediaHub_TryAdoptUnknownCard(gCurrentRfidTagId)) {
				return;
			}
			Log_Println(rfidTagUnknownInNvs, LOGLEVEL_ERROR);
			System_IndicateError();
			// allow to escape from bluetooth mode with an unknown card, switch back to normal mode
			System_SetOperationMode(OPMODE_NORMAL);
			return;
		}

		const bool _nightMode = Rfid_AssignmentWantsNightmode(s.c_str()); // before strtok() cuts the string up
		char *token;
		uint8_t i = 1;
		token = strtok((char *) s.c_str(), stringDelimiter);
		while (token != NULL) { // Try to extract data from string after lookup
			if (i == 1) {
				strncpy(_file, token, sizeof(_file) - 1);
				_file[sizeof(_file) - 1] = '\0';
			} else if (i == 2) {
				_lastPlayPos = strtoul(token, NULL, 10);
			} else if (i == 3) {
				_playMode = strtoul(token, NULL, 10);
			} else if (i == 4) {
				_trackLastPlayed = strtoul(token, NULL, 10);
			}
			i++;
			token = strtok(NULL, stringDelimiter);
		}

		if (i != 5 && i != 6) { // four fields, plus the optional night-mode one
			Log_Println(errorOccuredNvs, LOGLEVEL_ERROR);
			System_IndicateError();
		} else {
			// Only pass file to queue if strtok revealed 3 items
			if (_playMode >= 100) {
				// Modification-cards can change some settings (e.g. introducing track-looping or sleep after track/playlist).
				Cmd_Action(_playMode);
			} else {
				if (gPlayProperties.dontAcceptRfidTwice) {
					if (strncmp(gCurrentRfidTagId, gOldRfidTagId, 12) == 0) {
						// If pause is active, resume playback when the same RFID is put on again.
						if (gPlayProperties.pausePlay && gPlayProperties.resumeOnSameRfid) {
							Log_Printf(LOGLEVEL_INFO, "Same RFID while paused -> resume playback (%s)", gCurrentRfidTagId);
							Led_IndicateRfidTagAccepted();
							AudioPlayer_SetTrackControl(PAUSEPLAY);
							return;
						}
						Log_Printf(LOGLEVEL_ERROR, dontAccepctSameRfid, gCurrentRfidTagId);
						// System_IndicateError(); // Enable to have shown error @neopixel every time
						return;
					} else {
						strncpy(gOldRfidTagId, gCurrentRfidTagId, 12);
						// Arm the lock-reset now that a new tag was accepted. This must not depend on playback
						// actually starting, otherwise a tag whose first track fails immediately stays locked forever.
						AudioPlayer_ArmRfidResetOnIdle();
					}
				}
				// Only here, past the dontAcceptRfidTwice dedup: a tag that was refused as a duplicate
				// did not do anything, so it must not be acknowledged as if it had.
				Led_IndicateRfidTagAccepted();

	#ifdef MQTT_ENABLE
				publishMqtt(topicRfid, gCurrentRfidTagId, false);
	#endif

	#ifdef BLUETOOTH_ENABLE
				// if music rfid was read, go back to normal mode
				if (System_GetOperationMode() == OPMODE_BLUETOOTH_SINK) {
					if (System_SetOperationMode(OPMODE_NORMAL)) {
						return; // the card is read again after the restart
					}
				}
	#endif

				if (_playMode == MEDIAHUB) {
					// Dispatch to MediaHub before the normal AudioPlayer logic gets
					// a chance to interpret _file (concept: mediahub-konzept.md §8).
					MediaHub_HandleCardTapped(gCurrentRfidTagId, _file, _lastPlayPos, _trackLastPlayed);
				} else {
					AudioPlayer_SetPlaylist(_file, _lastPlayPos, _playMode, _trackLastPlayed, _nightMode);
				}
			}
		}
	}
#endif
}

void Rfid_ResetOldRfid() {
	strncpy(gOldRfidTagId, "X", cardIdStringSize - 1);
}

// Set by Rfid_ResetLastTag(), consumed by the reader task. The reader's "same card re-applied"
// buffer is task-local, so it can only be cleared from within the task itself.
static std::atomic<bool> gResetLastTagRequested {false};

// Forget the tag that was last seen/accepted, in both places that remember it: gOldRfidTagId (the
// dontAcceptRfidTwice dedup) and the reader task's own last-card buffer (the pauseIfRfidRemoved dedup).
// Call this whenever something *other than the reader* changes what a tag means -- an assignment being
// written, deleted or restored, or playback being started from the web UI.
//
// Without this, re-applying a tag whose assignment just changed is short-circuited before the NVS lookup
// ever happens: in pauseIfRfidRemoved-mode the reader turns it into a play/pause toggle on the playlist
// that is still loaded, so the *old* book resumes. Both dedups live only in RAM, which is why a reboot or
// a deep-sleep cycle appears to "fix" it.
void Rfid_ResetLastTag() {
	Rfid_ResetOldRfid();
	gResetLastTagRequested.store(true, std::memory_order_relaxed);
}

bool Rfid_ConsumeLastTagReset() {
	return gResetLastTagRequested.exchange(false, std::memory_order_relaxed);
}

#if defined(RFID_READER_TYPE_RUNTIME)
extern TaskHandle_t rfidTaskHandle;
#endif

// The reader task is never suspended or deleted from outside while it runs: if that hits it in the middle
// of an SPI/I2C transfer or while it holds a lock (NVS, log, bus), every later user of that resource blocks
// until it resumes -- or forever. Instead it is asked to park at the start of its loop, where it holds
// nothing, and confirms that via Rfid_TaskParked.
enum class RfidTaskRequest : uint8_t {
	Run,
	Pause,
	Stop
};
static std::atomic<RfidTaskRequest> Rfid_TaskRequest {RfidTaskRequest::Run};
static std::atomic<bool> Rfid_TaskParked {false};

void Rfid_TaskParkIfRequested(void) {
	if (Rfid_TaskRequest == RfidTaskRequest::Run) {
		return;
	}
	Rfid_TaskParked = true;
	while (Rfid_TaskRequest != RfidTaskRequest::Run) {
		vTaskDelay(pdMS_TO_TICKS(20));
	}
	Rfid_TaskParked = false;
}

bool Rfid_TaskStop(uint32_t timeoutMs) {
	Rfid_TaskRequest = RfidTaskRequest::Stop;
	const uint32_t start = millis();
	while (!Rfid_TaskParked) {
		if ((millis() - start) >= timeoutMs) {
			return false;
		}
		vTaskDelay(pdMS_TO_TICKS(5));
	}
	return true;
}

void Rfid_TaskPause(void) {
#if defined(RFID_READER_TYPE_RUNTIME)
	if (rfidTaskHandle != NULL) {
		// no need to wait: the task parks after its current pass
		Rfid_TaskRequest = RfidTaskRequest::Pause;
	}
#endif
}
void Rfid_TaskResume(void) {
#if defined(RFID_READER_TYPE_RUNTIME)
	if (rfidTaskHandle != NULL && Rfid_TaskRequest == RfidTaskRequest::Pause) {
		Rfid_TaskReset(); // Reset state machine to initial state
		Rfid_TaskRequest = RfidTaskRequest::Run;
	}
#endif
}
