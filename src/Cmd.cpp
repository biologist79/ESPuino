#include <Arduino.h>
#include "settings.h"

#include "Cmd.h"

#include "AudioPlayer.h"
#include "Battery.h"
#include "Bluetooth.h"
#include "Ftp.h"
#include "Led.h"
#include "Log.h"
#include "Mqtt.h"
#include "Queues.h"
#include "Spotify.h"
#include "System.h"
#include "Wlan.h"

#include <algorithm>

static void Cmd_HandleSleepAction(bool enable, const char *enLogMsg, const char *enMqttMsg) {
	System_SetNightmode(enable);
	if (enable) {
		Log_Println(enLogMsg, LOGLEVEL_INFO);
#ifdef MQTT_ENABLE
		publishMqtt(topicSleepTimer, enMqttMsg, false);
#endif
	} else {
		System_DisableSleepTimer();
		Log_Println(modificatorSleepd, LOGLEVEL_INFO);
#ifdef MQTT_ENABLE
		publishMqtt(topicSleepTimer, "0", false);
#endif
	}
}

void Cmd_Action(const uint16_t mod) {
	switch (mod) {
		case CMD_LOCK_BUTTONS_MOD: { // Locks/unlocks all buttons
			System_ToggleLockControls();
			if (System_AreControlsLocked()) {
				Log_Println(modificatorAllButtonsLocked, LOGLEVEL_NOTICE);
#ifdef MQTT_ENABLE
				publishMqtt(topicLockControls, "ON", false);
#endif
			} else {
				Log_Println(modificatorAllButtonsUnlocked, LOGLEVEL_NOTICE);
#ifdef MQTT_ENABLE
				publishMqtt(topicLockControls, "OFF", false);
#endif
			}
			System_IndicateOk();
			break;
		}

		case CMD_SLEEP_TIMER_MOD_15: { // Enables/disables sleep after 15 minutes
			System_SetSleepTimer(15u);

			gPlayProperties.sleepAfterCurrentTrack = false; // deactivate/overwrite if already active
			gPlayProperties.sleepAfterPlaylist = false; // deactivate/overwrite if already active
			gPlayProperties.playUntilTrackNumber = 0;
			System_IndicateOk();
			break;
		}

		case CMD_SLEEP_TIMER_MOD_30: { // Enables/disables sleep after 30 minutes
			System_SetSleepTimer(30u);

			gPlayProperties.sleepAfterCurrentTrack = false; // deactivate/overwrite if already active
			gPlayProperties.sleepAfterPlaylist = false; // deactivate/overwrite if already active
			gPlayProperties.playUntilTrackNumber = 0;
			System_IndicateOk();
			break;
		}

		case CMD_SLEEP_TIMER_MOD_60: { // Enables/disables sleep after 60 minutes
			System_SetSleepTimer(60u);

			gPlayProperties.sleepAfterCurrentTrack = false; // deactivate/overwrite if already active
			gPlayProperties.sleepAfterPlaylist = false; // deactivate/overwrite if already active
			gPlayProperties.playUntilTrackNumber = 0;
			System_IndicateOk();
			break;
		}

		case CMD_SLEEP_TIMER_MOD_120: { // Enables/disables sleep after 2 hrs
			System_SetSleepTimer(120u);

			gPlayProperties.sleepAfterCurrentTrack = false; // deactivate/overwrite if already active
			gPlayProperties.sleepAfterPlaylist = false; // deactivate/overwrite if already active
			gPlayProperties.playUntilTrackNumber = 0;
			System_IndicateOk();
			break;
		}

		case CMD_SLEEP_AFTER_END_OF_TRACK: { // Puts uC to sleep after end of current track
			if (gPlayProperties.playMode == NO_PLAYLIST) {
				Log_Println(modificatorNotallowedWhenIdle, LOGLEVEL_NOTICE);
				System_IndicateError();
				return;
			}

			gPlayProperties.sleepAfterPlaylist = false;
			gPlayProperties.playUntilTrackNumber = 0;
			gPlayProperties.sleepAfterCurrentTrack = !gPlayProperties.sleepAfterCurrentTrack;

			Cmd_HandleSleepAction(gPlayProperties.sleepAfterCurrentTrack, modificatorSleepAtEOT, "EOT");
			System_IndicateOk();
			break;
		}

		case CMD_SLEEP_AFTER_END_OF_PLAYLIST: { // Puts uC to sleep after end of whole playlist (can take a while :->)
			if (gPlayProperties.playMode == NO_PLAYLIST) {
				Log_Println(modificatorNotallowedWhenIdle, LOGLEVEL_NOTICE);
				System_IndicateError();
				return;
			}
			gPlayProperties.sleepAfterCurrentTrack = false;
			gPlayProperties.playUntilTrackNumber = 0;
			gPlayProperties.sleepAfterPlaylist = !gPlayProperties.sleepAfterPlaylist;

			Cmd_HandleSleepAction(gPlayProperties.sleepAfterPlaylist, modificatorSleepAtEOP, "EOP");
			System_IndicateOk();
			break;
		}

		case CMD_SLEEP_AFTER_5_TRACKS: {
			if (gPlayProperties.playMode == NO_PLAYLIST || !gPlayProperties.playlist) {
				Log_Println(modificatorNotallowedWhenIdle, LOGLEVEL_NOTICE);
				System_IndicateError();
				return;
			}

			gPlayProperties.sleepAfterCurrentTrack = false;
			gPlayProperties.sleepAfterPlaylist = false;

			// Drive playUntilTrackNumber -- the only flag AudioPlayer_Loop() actually acts on for
			// "sleep after N tracks"; the old sleepAfter5Tracks flag was written but never read, so this
			// modification card never triggered a sleep. Same semantics as the MQTT EO5T command.
			if (gPlayProperties.playUntilTrackNumber > 0) {
				gPlayProperties.playUntilTrackNumber = 0; // reapplying the card toggles it off
			} else if ((gPlayProperties.playlist->size() - 1) >= (gPlayProperties.currentTrackNumber + 5)) {
				gPlayProperties.playUntilTrackNumber = gPlayProperties.currentTrackNumber + 5;
			} else {
				// fewer than 5 tracks left -> fall back to sleep at end of playlist
				Cmd_Action(CMD_SLEEP_AFTER_END_OF_PLAYLIST);
				break;
			}
			Cmd_HandleSleepAction(gPlayProperties.playUntilTrackNumber > 0, sleepTimerEO5, "EO5T");
			System_IndicateOk();
			break;
		}

		case CMD_REPEAT_PLAYLIST: {
			if (gPlayProperties.playMode == NO_PLAYLIST) {
				Log_Println(modificatorNotallowedWhenIdle, LOGLEVEL_NOTICE);
				System_IndicateError();
			} else {
				if (gPlayProperties.repeatPlaylist) {
					Log_Println(modificatorPlaylistLoopDeactive, LOGLEVEL_NOTICE);
				} else {
					Log_Println(modificatorPlaylistLoopActive, LOGLEVEL_NOTICE);
				}
				gPlayProperties.repeatPlaylist = !gPlayProperties.repeatPlaylist;
#ifdef MQTT_ENABLE
				publishMqtt(topicRepeatMode, static_cast<uint32_t>(AudioPlayer_GetRepeatMode()), false);
#endif
				System_IndicateOk();
			}
			break;
		}

		case CMD_REPEAT_TRACK: { // Introduces looping for track-mode
			if (gPlayProperties.playMode == NO_PLAYLIST) {
				Log_Println(modificatorNotallowedWhenIdle, LOGLEVEL_NOTICE);
				System_IndicateError();
			} else {
				if (gPlayProperties.repeatCurrentTrack) {
					Log_Println(modificatorTrackDeactive, LOGLEVEL_NOTICE);
				} else {
					Log_Println(modificatorTrackActive, LOGLEVEL_NOTICE);
				}
				gPlayProperties.repeatCurrentTrack = !gPlayProperties.repeatCurrentTrack;
#ifdef MQTT_ENABLE
				publishMqtt(topicRepeatMode, static_cast<uint32_t>(AudioPlayer_GetRepeatMode()), false);
#endif
				System_IndicateOk();
			}
			break;
		}

		case CMD_DIMM_LEDS_NIGHTMODE: {
			System_ToggleNightmode();
			System_IndicateOk();
			break;
		}

		case CMD_TOGGLE_AMBIENT_LIGHT: {
			Led_ToggleAmbientLight();
			break;
		}

		case CMD_TOGGLE_WIFI_STATUS: {
			System_SetOperationMode(OPMODE_NORMAL); // escape from BT-mode, WiFi cannot coexist with BT and can cause a crash
			Wlan_ToggleEnable();
			System_IndicateOk();
			break;
		}

		case CMD_TOGGLE_SPOTIFY_MODE: {
#ifdef SPOTIFY_ENABLE
			if (System_IsModeSwitchCardGuardActive()) {
				// the card that just switched the mode is still lying on the reader
				Log_Println("Spotify card ignored right after the mode switch", LOGLEVEL_INFO);
			} else if (System_GetOperationMode() == OPMODE_SPOTIFY) {
				System_IndicateOk();
				System_SetOperationMode(OPMODE_NORMAL);
			} else if (System_GetOperationMode() == OPMODE_NORMAL) {
				System_IndicateOk();
				System_SetOperationMode(OPMODE_SPOTIFY);
			} else {
				System_IndicateError();
			}
#else
			System_IndicateError();
#endif
			break;
		}

#ifdef BLUETOOTH_ENABLE
		case CMD_TOGGLE_BLUETOOTH_SINK_MODE: {
			if (System_GetOperationModeFromNvs() == OPMODE_NORMAL) {
				System_IndicateOk();
				System_SetOperationMode(OPMODE_BLUETOOTH_SINK);
			} else if (System_GetOperationModeFromNvs() == OPMODE_BLUETOOTH_SINK) {
				System_IndicateOk();
				System_SetOperationMode(OPMODE_NORMAL);
			} else {
				System_IndicateError();
			}
			break;
		}
		case CMD_TOGGLE_BLUETOOTH_SOURCE_MODE: {
			if (System_GetOperationModeFromNvs() == OPMODE_NORMAL) {
				System_IndicateOk();
				System_SetOperationMode(OPMODE_BLUETOOTH_SOURCE);
			} else if (System_GetOperationModeFromNvs() == OPMODE_BLUETOOTH_SOURCE) {
				System_IndicateOk();
				System_SetOperationMode(OPMODE_NORMAL);
			} else {
				System_IndicateError();
			}
			break;
		}
		case CMD_TOGGLE_MODE: {
			if (System_GetOperationModeFromNvs() == OPMODE_NORMAL) {
				System_IndicateOk();
				System_SetOperationMode(OPMODE_BLUETOOTH_SINK);
			} else if (System_GetOperationModeFromNvs() == OPMODE_BLUETOOTH_SINK) {
				System_IndicateOk();
				System_SetOperationMode(OPMODE_BLUETOOTH_SOURCE);
			} else if (System_GetOperationModeFromNvs() == OPMODE_BLUETOOTH_SOURCE) {
				System_IndicateOk();
				System_SetOperationMode(OPMODE_NORMAL);
			} else {
				System_IndicateError();
			}
			break;
		}
#endif

#ifdef FTP_ENABLE
		case CMD_ENABLE_FTP_SERVER: {
			if (millis() <= 30000) { // Only allow to enable FTP within the first 30s after start (to prevent children it mess it up)
				Ftp_EnableServer();
			} else {
				Log_Println(ftpEnableTooLate, LOGLEVEL_ERROR);
				System_IndicateError();
			}
			break;
		}
#endif

		case CMD_TELL_IP_ADDRESS: {
			if (Wlan_IsConnected()) {
				gPlayProperties.tellMode = TTS_IP_ADDRESS;
				gPlayProperties.currentSpeechActive = true;
				gPlayProperties.lastSpeechActive = true;
				System_IndicateOk();
			} else {
				Log_Println(unableToTellIpAddress, LOGLEVEL_ERROR);
				System_IndicateError();
			}
			break;
		}

		case CMD_TELL_CURRENT_TIME: {
			if (Wlan_IsConnected()) {
				gPlayProperties.tellMode = TTS_CURRENT_TIME;
				gPlayProperties.currentSpeechActive = true;
				gPlayProperties.lastSpeechActive = true;
				System_IndicateOk();
			} else {
				Log_Println(unableToTellTime, LOGLEVEL_ERROR);
				System_IndicateError();
			}
			break;
		}

		case CMD_PLAYPAUSE: {
			if ((OPMODE_NORMAL == System_GetOperationMode()) || (OPMODE_BLUETOOTH_SOURCE == System_GetOperationMode())) {
				AudioPlayer_SetTrackControl(PAUSEPLAY);
			} else if (OPMODE_SPOTIFY == System_GetOperationMode()) {
				Spotify_PlayPause();
			} else {
				Bluetooth_PlayPauseTrack();
			}
			break;
		}

		case CMD_PREVTRACK: {
			if ((OPMODE_NORMAL == System_GetOperationMode()) || (OPMODE_BLUETOOTH_SOURCE == System_GetOperationMode())) {
				AudioPlayer_SetTrackControl(PREVIOUSTRACK);
			} else if (OPMODE_SPOTIFY == System_GetOperationMode()) {
				Spotify_Previous();
			} else {
				Bluetooth_PreviousTrack();
			}
			break;
		}

		case CMD_NEXTTRACK: {
			if ((OPMODE_NORMAL == System_GetOperationMode()) || (OPMODE_BLUETOOTH_SOURCE == System_GetOperationMode())) {
				AudioPlayer_SetTrackControl(NEXTTRACK);
			} else if (OPMODE_SPOTIFY == System_GetOperationMode()) {
				Spotify_Next();
			} else {
				Bluetooth_NextTrack();
			}
			break;
		}

		case CMD_FIRSTTRACK: {
			AudioPlayer_SetTrackControl(FIRSTTRACK);
			break;
		}

		case CMD_LASTTRACK: {
			AudioPlayer_SetTrackControl(LASTTRACK);
			break;
		}

		case CMD_NEXTFOLDER: {
			AudioPlayer_SetTrackControl(NEXTFOLDER);
			break;
		}

		case CMD_PREVFOLDER: {
			AudioPlayer_SetTrackControl(PREVIOUSFOLDER);
			break;
		}

		case CMD_VOLUMEINIT: {
			AudioPlayer_SetVolume(AudioPlayer_GetInitVolume());
			break;
		}

		case CMD_VOLUMEUP: {
			if (OPMODE_BLUETOOTH_SINK != System_GetOperationMode()) {
				AudioPlayer_SetVolume(AudioPlayer_GetCurrentVolume() + 1);
			} else {
				Bluetooth_SetVolume(Bluetooth_GetCurrentVolume() + 1);
			}
			break;
		}

		case CMD_VOLUMEDOWN: {
			if (OPMODE_BLUETOOTH_SINK != System_GetOperationMode()) {
				AudioPlayer_SetVolume(AudioPlayer_GetCurrentVolume() - 1);
			} else {
				Bluetooth_SetVolume(Bluetooth_GetCurrentVolume() - 1);
			}
			break;
		}

		case CMD_MEASUREBATTERY: {
#ifdef BATTERY_MEASURE_ENABLE
			Battery_LogStatus();
			Battery_PublishMQTT();
			Led_Indicate(LedIndicatorType::Voltage);
#endif
			break;
		}

		case CMD_SLEEPMODE: {
			System_RequestSleep();
			break;
		}

		case CMD_RESTARTSYSTEM: {
			System_Restart();
			break;
		}

		case CMD_SEEK_FORWARDS: {
			// Accumulate rather than set a flag: the flag was a single overwrite-able enum consumed once per
			// audio-loop iteration, so N detents of a fast rotary spin collapsed into a single jump.
			// Read per use (like rotSeekStep in RotaryEncoder.cpp) so a change in the web UI applies at once.
			AudioPlayer_AddSeekOffset(static_cast<int16_t>(gPrefsSettings.getUChar("jumpOffset", SEEK_STEP_BUTTON_DEFAULT)));
			break;
		}

		case CMD_SEEK_BACKWARDS: {
			AudioPlayer_AddSeekOffset(-static_cast<int16_t>(gPrefsSettings.getUChar("jumpOffset", SEEK_STEP_BUTTON_DEFAULT)));
			break;
		}

		case CMD_SEEK_PREVIEW: {
			// Rotary-gesture-only: RotaryEncoder.cpp intercepts this command directly (it needs the raw,
			// bidirectional detent delta to move a preview target, not a single fire-and-forget action) and
			// never dispatches it here. This case only exists so an unexpected direct dispatch (e.g. a
			// misconfigured short/long-press assignment) is a silent no-op instead of falling into "unknown
			// command" below.
			break;
		}

		case CMD_BRIGHTNESS_UP:
		case CMD_BRIGHTNESS_DOWN: {
			// Led_SetBrightness() takes a uint8_t and does not bounds-check, so clamping is the caller's job:
			// brightness 2 minus a step would otherwise wrap to ~255 and blast a dark room at full power.
			const int16_t step = (mod == CMD_BRIGHTNESS_UP) ? LED_BRIGHTNESS_STEP : -static_cast<int16_t>(LED_BRIGHTNESS_STEP);
			const int16_t target = static_cast<int16_t>(Led_GetBrightness()) + step;
			Led_SetBrightness(static_cast<uint8_t>(std::clamp<int16_t>(target, LED_BRIGHTNESS_MIN, 255)));
			Log_Printf(LOGLEVEL_INFO, "LED-brightness: %u", Led_GetBrightness());
			break;
		}

		case CMD_STOP: {
			AudioPlayer_SeekPreviewCancel(); // don't let a stopped track's leftover preview commit onto whatever plays next
			AudioPlayer_SetTrackControl(STOP);
			break;
		}

		case CMD_VIRTUAL_RFID_CARD_01: {
			xQueueSend(gRfidCardQueue, VIRTUAL_RFID_CARD_01, 0);
			break;
		}

		case CMD_VIRTUAL_RFID_CARD_02: {
			xQueueSend(gRfidCardQueue, VIRTUAL_RFID_CARD_02, 0);
			break;
		}

		case CMD_VIRTUAL_RFID_CARD_03: {
			xQueueSend(gRfidCardQueue, VIRTUAL_RFID_CARD_03, 0);
			break;
		}

		case CMD_VIRTUAL_RFID_CARD_04: {
			xQueueSend(gRfidCardQueue, VIRTUAL_RFID_CARD_04, 0);
			break;
		}

		case CMD_VIRTUAL_RFID_CARD_05: {
			xQueueSend(gRfidCardQueue, VIRTUAL_RFID_CARD_05, 0);
			break;
		}

		case CMD_VIRTUAL_RFID_CARD_06: {
			xQueueSend(gRfidCardQueue, VIRTUAL_RFID_CARD_06, 0);
			break;
		}

		case CMD_VIRTUAL_RFID_CARD_07: {
			xQueueSend(gRfidCardQueue, VIRTUAL_RFID_CARD_07, 0);
			break;
		}

		case CMD_VIRTUAL_RFID_CARD_08: {
			xQueueSend(gRfidCardQueue, VIRTUAL_RFID_CARD_08, 0);
			break;
		}

		case CMD_VIRTUAL_RFID_CARD_09: {
			xQueueSend(gRfidCardQueue, VIRTUAL_RFID_CARD_09, 0);
			break;
		}

		case CMD_VIRTUAL_RFID_CARD_10: {
			xQueueSend(gRfidCardQueue, VIRTUAL_RFID_CARD_10, 0);
			break;
		}

		case PRINT_TASK_STATS: {
			System_esp_print_tasks();
			break;
		}

		default: {
			Log_Printf(LOGLEVEL_ERROR, modificatorDoesNotExist, mod);
			System_IndicateError();
		}
	}
}
