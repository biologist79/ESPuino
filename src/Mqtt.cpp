#include <Arduino.h>
#include "settings.h"

#include "Mqtt.h"

#include "AudioPlayer.h"
#include "Led.h"
#include "Log.h"
#include "MemX.h"
#include "Queues.h"
#include "System.h"
#include "Wlan.h"
#include "gitrevision.h"
#include "mqtt_client.h"

#include <Rfid.h>
#include <WiFi.h>
#include <charconv>
#include <limits>
#include <string_view>

// MQTT-helper
#ifdef MQTT_ENABLE
static WiFiClient Mqtt_WifiClient;
static esp_mqtt_client_handle_t mqtt_client = NULL;
// Please note: all of them are defaults that can be changed later via GUI
String gBaseTopic = ""; // Base topic for MQTT (if not found in NVS this one will be taken)
String gDeviceId = device_id; // Device ID that is used for MQTT (if not found in NVS this one will be taken)
String gMqttClientId = device_id; // ClientId for the MQTT-server, must be server wide unique (if not found in NVS this one will be taken)
String gMqttServer = ""; // IP-address of MQTT-server (if not found in NVS this one will be taken)
String gMqttUser = ""; // MQTT-user
String gMqttPassword = ""; // MQTT-password
uint16_t gMqttPort = 1883; // MQTT-Port
constexpr uint8_t MQTT_TOPIC_MAX_LENGTH = 128u; // Maximal length of MQTT-topic
#endif

#ifdef MQTT_ENABLE
// helper to replace <MAC> or <mac> with actual MAC-address (no colons, uppercase). Uses Wlan_GetMacAddress() which is available earlier than WiFi
static String ReplaceMacToken(const String &in) {
	if (in.indexOf("<MAC>") == -1 && in.indexOf("<mac>") == -1) {
		return in;
	}
	String mac = Wlan_GetMacAddress(); // returns AA:BB:CC:DD:EE:FF or empty
	mac.replace(":", "");
	mac.toUpperCase();
	// if MAC not available yet, indicate unresolved by returning empty string so callers can fallback to defaults
	if (mac.length() == 0) {
		return String();
	}
	String out = in;
	out.replace("<MAC>", mac);
	out.replace("<mac>", mac);
	return out;
}
#endif

// MQTT
static bool Mqtt_Enabled = false;

#ifdef MQTT_ENABLE
static void mqtt_event_handler(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data);
static void Mqtt_ClientCallback(const char *topic_buf, uint32_t topic_length, const char *payload_buf, uint32_t payload_length);
// Returned by value: topics are built from several tasks at once (main loop, MQTT event task, web
// server). With a shared static buffer one of them could get the other's topic, e.g. the subscriptions
// at connect raced the main loop publishing sleep_timer_state, and the box subscribed to its own state
// topic instead of one of its command topics.
struct MqttTopic {
	char str[MQTT_TOPIC_MAX_LENGTH];
	operator const char *() const { return str; }
};
static MqttTopic Mqtt_GetStateTopic(const char *topic);
static MqttTopic Mqtt_GetCommandTopic(const char *topic);
#endif

void Mqtt_Init() {
#ifdef MQTT_ENABLE
	// Get MQTT-enable from NVS
	uint8_t nvsEnableMqtt = gPrefsSettings.getUChar("enableMQTT", 99);
	switch (nvsEnableMqtt) {
		case 99:
			gPrefsSettings.putUChar("enableMQTT", Mqtt_Enabled);
			Log_Println(wroteMqttFlagToNvs, LOGLEVEL_ERROR);
			break;
		case 1:
			Mqtt_Enabled = nvsEnableMqtt;
			Log_Printf(LOGLEVEL_INFO, restoredMqttActiveFromNvs, nvsEnableMqtt);
			break;
		case 0:
			Mqtt_Enabled = nvsEnableMqtt;
			Log_Printf(LOGLEVEL_INFO, restoredMqttDeactiveFromNvs, nvsEnableMqtt);
			break;
	}

	// Get MQTT-clientid / device id from NVS
	String nvsMqttDeviceId = gPrefsSettings.getString("mqttDeviceId", "-1");
	if (!nvsMqttDeviceId.compareTo("-1") || nvsMqttDeviceId.length() == 0) {
		// not found: store default (from settings.h) and persist
		gPrefsSettings.putString("mqttDeviceId", gDeviceId);
		gDeviceId = ReplaceMacToken(gDeviceId);
	} else {
		// If device id contains <MAC> it'll be replaced
		gDeviceId = ReplaceMacToken(nvsMqttDeviceId);
	}

	// Also make sure client id follows device id if not set explicitly
	String nvsMqttClientId = gPrefsSettings.getString("mqttClientId", "-1");
	if (!nvsMqttClientId.compareTo("-1") || nvsMqttClientId.length() == 0) {
		// not found: store default (from settings.h) and persist
		gPrefsSettings.putString("mqttClientId", gMqttClientId);
		gMqttClientId = ReplaceMacToken(gMqttClientId);
		Log_Println(wroteMqttClientIdToNvs, LOGLEVEL_INFO);
	} else {
		gMqttClientId = ReplaceMacToken(nvsMqttClientId);
		Log_Printf(LOGLEVEL_INFO, restoredMqttClientIdFromNvs, nvsMqttClientId.c_str());
	}

	// Get MQTT-server from NVS
	String nvsMqttServer = gPrefsSettings.getString("mqttServer", "-1");
	if (!nvsMqttServer.compareTo("-1")) {
		gPrefsSettings.putString("mqttServer", gMqttServer);
		Log_Println(wroteMqttServerToNvs, LOGLEVEL_ERROR);
	} else {
		gMqttServer = nvsMqttServer;
		Log_Printf(LOGLEVEL_INFO, restoredMqttServerFromNvs, nvsMqttServer.c_str());
	}

	// Get Base topic from NVS (sanitize leading/trailing slashes)
	String nvsMqttBaseTopic = gPrefsSettings.getString("mqttBaseTopic", "-1");
	if (!nvsMqttBaseTopic.compareTo("-1")) {
		gPrefsSettings.putString("mqttBaseTopic", gBaseTopic);
		Log_Println(wroteMqttServerToNvs, LOGLEVEL_ERROR);
	} else {
		String tmp = nvsMqttBaseTopic;
		tmp.trim();
		while (tmp.startsWith("/")) {
			tmp = tmp.substring(1);
		}
		while (tmp.endsWith("/")) {
			tmp = tmp.substring(0, tmp.length() - 1);
		}
		gBaseTopic = tmp;
		Log_Printf(LOGLEVEL_INFO, "restored BaseTopic from NVS: %s", gBaseTopic.c_str());
	}

	// Get MQTT-user from NVS
	String nvsMqttUser = gPrefsSettings.getString("mqttUser", "-1");
	if (!nvsMqttUser.compareTo("-1")) {
		gPrefsSettings.putString("mqttUser", (String) gMqttUser);
		Log_Println(wroteMqttUserToNvs, LOGLEVEL_ERROR);
	} else {
		gMqttUser = nvsMqttUser;
		if (gMqttUser.length() > 0) { // a broker without login has nothing to report here
			Log_Printf(LOGLEVEL_INFO, restoredMqttUserFromNvs, nvsMqttUser.c_str());
		}
	}

	// Get MQTT-password from NVS
	String nvsMqttPassword = gPrefsSettings.getString("mqttPassword", "-1");
	if (!nvsMqttPassword.compareTo("-1")) {
		gPrefsSettings.putString("mqttPassword", (String) gMqttPassword);
		Log_Println(wroteMqttPwdToNvs, LOGLEVEL_ERROR);
	} else {
		gMqttPassword = nvsMqttPassword;
		if (gMqttPassword.length() > 0) {
			Log_Println(restoredMqttPwdFromNvs, LOGLEVEL_INFO);
		}
	}

	// Get MQTT-password from NVS
	uint32_t nvsMqttPort = gPrefsSettings.getUInt("mqttPort", 99999);
	if (nvsMqttPort == 99999) {
		gPrefsSettings.putUInt("mqttPort", gMqttPort);
	} else {
		gMqttPort = nvsMqttPort;
		Log_Printf(LOGLEVEL_INFO, restoredMqttPortFromNvs, gMqttPort);
	}

	// Only enable MQTT if requested
	if (Mqtt_Enabled) {
		esp_mqtt_client_config_t mqtt_cfg = {};

		mqtt_cfg.credentials.client_id = gMqttClientId.c_str();
		mqtt_cfg.broker.address.hostname = gMqttServer.c_str();
		mqtt_cfg.broker.address.transport = esp_mqtt_transport_t::MQTT_TRANSPORT_OVER_TCP;
		mqtt_cfg.broker.address.port = gMqttPort;
		if ((gMqttUser.length() > 0u) && (gMqttPassword.length()) > 0u) {
			mqtt_cfg.credentials.username = gMqttUser.c_str();
			mqtt_cfg.credentials.authentication.password = gMqttPassword.c_str();
		}
		// Last will: if the connection drops without a clean shutdown (power cut, crash, out of WiFi range),
		// the broker publishes "Offline" on topicState itself, once the keepalive has run out. Static, as the
		// client keeps the pointer.
		static MqttTopic lastWillTopic;
		lastWillTopic = Mqtt_GetStateTopic(topicState);
		mqtt_cfg.session.last_will.topic = lastWillTopic;
		mqtt_cfg.session.last_will.msg = "Offline";
		mqtt_cfg.session.last_will.qos = 0;
		mqtt_cfg.session.last_will.retain = 0; // non-retained, like every other ESPuino topic
		mqtt_cfg.session.keepalive = 60; // seconds; the broker notices a dead connection after ~1.5x this
		mqtt_cfg.task.priority = 1; // default is 5, keep it below the audio
		mqtt_cfg.buffer.size = 2048; //
		mqtt_cfg.buffer.out_size = 2048; //

		mqtt_client = esp_mqtt_client_init(&mqtt_cfg);
		esp_mqtt_client_register_event(mqtt_client, esp_mqtt_event_id_t::MQTT_EVENT_ANY, mqtt_event_handler, NULL);

		// don't start the task yet, wait for WiFi to be connected
	}
#else
	Mqtt_Enabled = false;
#endif
}

void Mqtt_OnWifiConnected(void) {
#ifdef MQTT_ENABLE
	if (mqtt_client == NULL) {
		return;
	}
	static bool mqtt_started = false;
	if (!mqtt_started) {
		esp_mqtt_client_start(mqtt_client);
		mqtt_started = true;
	} else {
		esp_mqtt_client_reconnect(mqtt_client);
	}
#endif
}

#ifdef MQTT_ENABLE
static MqttTopic Mqtt_GetTopic(const char *topic, bool isStateTopic) {
	MqttTopic result;
	char *out_string = result.str;

	// Build the topic string with schema: base_topic/device_id/keyword[/set]
	if (gBaseTopic.length() > 0) {
		if (!isStateTopic) {
			snprintf(out_string, MQTT_TOPIC_MAX_LENGTH, "%s/%s/%s/%s", gBaseTopic.c_str(), gDeviceId.c_str(), topic, setter_token);
		} else {
			snprintf(out_string, MQTT_TOPIC_MAX_LENGTH, "%s/%s/%s", gBaseTopic.c_str(), gDeviceId.c_str(), topic);
		}
	} else {
		if (!isStateTopic) {
			snprintf(out_string, MQTT_TOPIC_MAX_LENGTH, "%s/%s/%s", gDeviceId.c_str(), topic, setter_token);
		} else {
			snprintf(out_string, MQTT_TOPIC_MAX_LENGTH, "%s/%s", gDeviceId.c_str(), topic);
		}
	}

	return result;
}

static MqttTopic Mqtt_GetStateTopic(const char *topic) {
	return Mqtt_GetTopic(topic, true);
}
static MqttTopic Mqtt_GetCommandTopic(const char *topic) {
	return Mqtt_GetTopic(topic, false);
}
#endif

void Mqtt_Exit(void) {
#ifdef MQTT_ENABLE
	if (Mqtt_Enabled == false || mqtt_client == NULL) {
		return;
	}
	Log_Println("shutdown MQTT..", LOGLEVEL_NOTICE);
	publishMqtt(topicState, "Offline", false);
	publishMqtt(topicSleep, "OFF", false);
	publishMqtt(topicTrack, "---", false);
	// Publish a clean OFF before going down (deep sleep / restart / power off) so a live consumer does
	// not sit on the last "MINUTES, 1" value. Explicit literal, not Mqtt_PublishSleepTimerState(): the
	// sleep-mode flags are still set at this point (we are shutting down *because* the timer fired).
	publishMqtt(topicSleepTimerState, "{\"mode\":\"OFF\",\"remainingMinutes\":0,\"remainingTracks\":0}", false);
	// Allow some time for messages to be sent before stopping the client
	vTaskDelay(pdMS_TO_TICKS(10));

	esp_mqtt_client_disconnect(mqtt_client);
	esp_mqtt_client_stop(mqtt_client);
	esp_mqtt_client_destroy(mqtt_client);
	mqtt_client = NULL;
#endif
}

bool Mqtt_IsEnabled(void) {
	return Mqtt_Enabled;
}

/* Wrapper-functions for MQTT-publish */
bool publishMqtt(const char *topic, const char *payload, bool retained) {
#ifdef MQTT_ENABLE
	if (mqtt_client == NULL) {
		return false;
	}
	if (strcmp(topic, "") != 0) {
		int qos = 0;
		int ret = esp_mqtt_client_publish(mqtt_client, Mqtt_GetStateTopic(topic), payload, 0, qos, retained);
		// int ret = esp_mqtt_client_enqueue(mqtt_client, topic, payload, 0, qos, retained, true);
		return ret == 0;
	}
#endif

	return false;
}

bool publishMqtt(const char *topic, int32_t payload, bool retained) {
#ifdef MQTT_ENABLE
	if (mqtt_client == NULL) {
		return false;
	}
	char buf[11];
	snprintf(buf, sizeof(buf) / sizeof(buf[0]), "%ld", payload);
	return publishMqtt(topic, buf, retained);
#else
	return false;
#endif
}

bool publishMqtt(const char *topic, uint32_t payload, bool retained) {
#ifdef MQTT_ENABLE
	if (mqtt_client == NULL) {
		return false;
	}
	char buf[11];
	snprintf(buf, sizeof(buf) / sizeof(buf[0]), "%lu", payload);
	return publishMqtt(topic, buf, retained);
#else
	return false;
#endif
}

template <typename NumberType>
static NumberType toNumber(const std::string str) {
	NumberType result;
	const auto [ptr, ec] = std::from_chars(str.data(), str.data() + str.size(), result);

	// Mimic return behavior of previously used strtoul function
	if (ec == std::errc()) {
		return result;
	}
	if (ec == std::errc::result_out_of_range) {
		return std::numeric_limits<NumberType>::max();
	}
	// ec == std::errc::invalid_argument
	return 0;
}

#ifdef MQTT_ENABLE
// The mutually-exclusive sleep-timer modes, in the priority order the state topics report them.
enum class SleepTimerMode {
	Off,
	Minutes,
	EOT,
	EOP,
	EO5T
};

// Detects which sleep mode is currently active. The track-based flags take precedence over the
// minute-timer, matching how the command handler sets them (setting a track mode disables the others).
static SleepTimerMode Mqtt_CurrentSleepTimerMode(void) {
	if (gPlayProperties.sleepAfterCurrentTrack) {
		return SleepTimerMode::EOT;
	}
	if (gPlayProperties.playUntilTrackNumber > 0) {
		return SleepTimerMode::EO5T;
	}
	if (gPlayProperties.sleepAfterPlaylist) {
		return SleepTimerMode::EOP;
	}
	if (System_GetSleepTimerTimeStamp() > 0) {
		return SleepTimerMode::Minutes;
	}
	return SleepTimerMode::Off;
}

// Single source for the mode <-> string mapping. The EOT/EOP/EO5T strings double as the legacy
// topicSleepTimer values, so both the JSON status and the legacy topic reuse this.
static const char *Mqtt_SleepTimerModeToString(SleepTimerMode mode) {
	switch (mode) {
		case SleepTimerMode::Minutes:
			return "MINUTES";
		case SleepTimerMode::EOT:
			return "EOT";
		case SleepTimerMode::EOP:
			return "EOP";
		case SleepTimerMode::EO5T:
			return "EO5T";
		case SleepTimerMode::Off:
			return "OFF";
	}
	return "OFF";
}

// Publishes the sleep-timer status as a single JSON object on topicSleepTimerState, e.g.
// {"mode":"MINUTES","remainingMinutes":29,"remainingTracks":0}. One topic instead of several scalars
// keeps the flat topic scheme uncluttered. Published non-retained, like every other ESPuino state
// topic (the broker keeps nothing stale; the reconnect handler re-publishes current state).
// Self-deduplicating so System_SleepHandler() can call it every loop: it only actually publishes when
// the payload changed (or force=true), which is what drives the minute/track countdown and reflects a
// timer set from any source (MQTT, RFID modification card, button) within one loop iteration.
void Mqtt_PublishSleepTimerState(bool force) {
	const SleepTimerMode mode = Mqtt_CurrentSleepTimerMode();
	unsigned remainingMinutes = 0; // unsigned (not uint32_t) to match the %u in snprintf below
	unsigned remainingTracks = 0;

	switch (mode) {
		case SleepTimerMode::Minutes:
			remainingMinutes = System_GetSleepTimerRemainingMinutes();
			break;
		case SleepTimerMode::EOT:
			remainingTracks = 1; // sleep after the current track
			break;
		case SleepTimerMode::EO5T:
			// Guard on !playlistFinished: at the end of the playlist AudioPlayer_Loop() resets
			// currentTrackNumber to 0 while the sleep flag is still set (until the device actually
			// sleeps), which would otherwise make the difference report the full track count.
			if (!gPlayProperties.playlistFinished && gPlayProperties.playUntilTrackNumber > gPlayProperties.currentTrackNumber) {
				remainingTracks = gPlayProperties.playUntilTrackNumber - gPlayProperties.currentTrackNumber;
			}
			break;
		case SleepTimerMode::EOP:
			if (!gPlayProperties.playlistFinished && gPlayProperties.playlist && gPlayProperties.playlist->size() > gPlayProperties.currentTrackNumber) {
				remainingTracks = gPlayProperties.playlist->size() - gPlayProperties.currentTrackNumber;
			}
			break;
		case SleepTimerMode::Off:
			break;
	}

	char payload[96];
	snprintf(payload, sizeof(payload), "{\"mode\":\"%s\",\"remainingMinutes\":%u,\"remainingTracks\":%u}", Mqtt_SleepTimerModeToString(mode), remainingMinutes, remainingTracks);

	static char lastPayload[96] = "";
	if (!force && strcmp(payload, lastPayload) == 0) {
		return;
	}
	// Remember only what actually went out: if the publish fails (e.g. not connected yet), leave
	// lastPayload so the next loop retries; the reconnect handler additionally forces a fresh publish.
	if (publishMqtt(topicSleepTimerState, payload, false)) {
		strncpy(lastPayload, payload, sizeof(lastPayload) - 1);
		lastPayload[sizeof(lastPayload) - 1] = '\0';
	}
}
#else
// Mqtt.h declares this unconditionally, so keep a no-op for builds without MQTT. Today's only caller
// in System_SleepHandler() is guarded itself, but a future unguarded one should link instead of
// re-opening the gap this #ifdef closes -- same idea as the #else branch of publishMqtt() above.
void Mqtt_PublishSleepTimerState(bool) {
}
#endif

// Is called if there's a new MQTT-message for us
#ifdef MQTT_ENABLE
void mqtt_event_handler(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data) {
	// Log_Printf(LOGLEVEL_DEBUG, "Event dispatched from event loop base=%s, event_id=%" PRIi32 "", base, event_id);
	esp_mqtt_event_handle_t event = reinterpret_cast<esp_mqtt_event_handle_t>(event_data);
	esp_mqtt_client_handle_t client = event->client;

	switch ((esp_mqtt_event_id_t) event_id) {
		case MQTT_EVENT_CONNECTED: {
			int qos = 0;

			// Deepsleep-subscription
			esp_mqtt_client_subscribe(client, Mqtt_GetCommandTopic(topicSleep), qos);

			// RFID-"mqtt_debug"-ID-subscription
			esp_mqtt_client_subscribe(client, Mqtt_GetCommandTopic(topicRfid), qos);

			// Loudness-subscription
			esp_mqtt_client_subscribe(client, Mqtt_GetCommandTopic(topicLoudness), qos);

			// Sleep-Timer-subscription
			esp_mqtt_client_subscribe(client, Mqtt_GetCommandTopic(topicSleepTimer), qos);

			// Ambient-Light-subscription
			esp_mqtt_client_subscribe(client, Mqtt_GetCommandTopic(topicAmbientLight), qos);

			// Next/previous/stop/play-track-subscription
			esp_mqtt_client_subscribe(client, Mqtt_GetCommandTopic(topicTrackControl), qos);

			// Lock controls
			esp_mqtt_client_subscribe(client, Mqtt_GetCommandTopic(topicLockControls), qos);

			// Current repeat-Mode
			esp_mqtt_client_subscribe(client, Mqtt_GetCommandTopic(topicRepeatMode), qos);

			// LED-brightness
			esp_mqtt_client_subscribe(client, Mqtt_GetCommandTopic(topicLedBrightness), qos);

			// Publish current state
			publishMqtt(topicState, "Online", false);
			publishMqtt(topicSleep, "ON", false);
			publishMqtt(topicTrack, gPlayProperties.title, false);
			publishMqtt(topicCoverChanged, "", false);
			publishMqtt(topicLoudness, static_cast<uint32_t>(AudioPlayer_GetCurrentVolume()), false);
			// Legacy topicSleepTimer: re-publish the current mode/value. The previous code published
			// System_GetSleepTimerTimeStamp() here -- the internal millis() start-timestamp, a meaningless
			// huge number for consumers.
			const SleepTimerMode reconnectMode = Mqtt_CurrentSleepTimerMode();
			switch (reconnectMode) {
				case SleepTimerMode::Minutes:
					publishMqtt(topicSleepTimer, static_cast<uint32_t>(System_GetSleepTimer()), false);
					break;
				case SleepTimerMode::EOT:
				case SleepTimerMode::EOP:
				case SleepTimerMode::EO5T:
					// The mode string is the legacy topic value for these three.
					publishMqtt(topicSleepTimer, Mqtt_SleepTimerModeToString(reconnectMode), false);
					break;
				case SleepTimerMode::Off:
					publishMqtt(topicSleepTimer, static_cast<uint32_t>(0), false);
					break;
			}
			Mqtt_PublishSleepTimerState(true);
			publishMqtt(topicLockControls, System_AreControlsLocked() ? "ON" : "OFF", false);
			publishMqtt(topicAmbientLight, Led_GetAmbientLight() ? "ON" : "OFF", false);
			publishMqtt(topicPlaymode, static_cast<uint32_t>(gPlayProperties.playMode), false);
			if (gPlayProperties.playMode == NO_PLAYLIST) { // idle
				publishMqtt(topicPausePlay, "idle", false);
			} else {
				if (gPlayProperties.pausePlay == false) {
					publishMqtt(topicPausePlay, "play", false);
				} else { // paused
					publishMqtt(topicPausePlay, "pause", false);
				}
			}
			publishMqtt(topicLedBrightness, static_cast<uint32_t>(Led_GetBrightness()), false);
			publishMqtt(topicCurrentIPv4IP, Wlan_GetIpAddress().c_str(), false);
			publishMqtt(topicRepeatMode, static_cast<uint32_t>(AudioPlayer_GetRepeatMode()), false);

			char revBuf[16];
			strncpy(revBuf, softwareRevisionShort, sizeof(revBuf) - 1);
			revBuf[sizeof(revBuf) - 1] = '\0';
			publishMqtt(topicSRevision, revBuf, false);

			break;
		}
		case MQTT_EVENT_DISCONNECTED: {
			break;
		}
		case MQTT_EVENT_SUBSCRIBED: {
			break;
		}
		case MQTT_EVENT_UNSUBSCRIBED: {
			break;
		}
		case MQTT_EVENT_PUBLISHED: {
			break;
		}
		case MQTT_EVENT_DATA: {
			Mqtt_ClientCallback(event->topic, event->topic_len, event->data, event->data_len);
			break;
		}
		case MQTT_EVENT_BEFORE_CONNECT: {
			break;
		}
		case MQTT_EVENT_ERROR: {
			Log_Printf(LOGLEVEL_ERROR, "MQTT_EVENT_ERROR. Last errno string (%s)", strerror(event->error_handle->esp_transport_sock_errno));
			break;
		}
		default: {
			Log_Printf(LOGLEVEL_INFO, "MQTT: Other event id:%d", event->event_id);
			break;
		}
	}
}
#endif

void Mqtt_ClientCallback(const char *topic_buf, uint32_t topic_length, const char *payload_buf, uint32_t payload_length) {
#ifdef MQTT_ENABLE
	// If message's size is zero => discard (https://forum.espuino.de/t/mqtt-broker-verbindung-von-iobroker-schaltet-espuino-aus/3167)
	if (!payload_length || !topic_length) {
		return;
	}

	// Create null-terminated copies
	const std::string topic_str(topic_buf, topic_length); // Copies data + adds '\0'
	const std::string payload_str(payload_buf, payload_length); // Copies data + adds '\0'

	Log_Printf(LOGLEVEL_INFO, mqttMsgReceived, topic_str.c_str(), payload_str.c_str());

	// Define the prefix to match (e.g., "base_topic/device_id/" or "device_id/")
	char prefix[MQTT_TOPIC_MAX_LENGTH];
	if (gBaseTopic.length() > 0) {
		snprintf(prefix, sizeof(prefix), "%s/%s/", gBaseTopic.c_str(), gDeviceId.c_str());
	} else {
		snprintf(prefix, sizeof(prefix), "%s/", gDeviceId.c_str());
	}

	// Check if the topic starts with the prefix
	// also check if the topic ends with the setter token)
	bool starts_with_prefix = (strncmp(topic_str.c_str(), prefix, strlen(prefix)) == 0);
	bool ends_with_setter = false;
	String setter_part = String("/") + String(setter_token);
	if (topic_str.length() >= (strlen(prefix) + setter_part.length() + 1)) {
		String end_of_topic = topic_str.substr(topic_str.length() - setter_part.length()).c_str();
		ends_with_setter = (end_of_topic == setter_part);
	}

	if (starts_with_prefix && ends_with_setter) {
		// Remove the prefix from the topic
		std::string reduced_topic_str = std::string(topic_str.c_str() + strlen(prefix));
		// Also remove the setter token at the end
		reduced_topic_str = reduced_topic_str.substr(0, reduced_topic_str.length() - setter_part.length());

		// Go to sleep?
		if (reduced_topic_str == topicSleep) {
			if (payload_str == "OFF" || payload_str == "0") {
				// Not System_RequestSleepByUser(): this is what home automation uses to switch the box off
				// in the evening, so it must not play the shutdown sound.
				System_RequestSleep();
			}
		}
		// New track to play? Take RFID-ID as input
		else if (reduced_topic_str == topicRfid) {
			if (payload_str.size() >= (cardIdStringSize - 1)) {
				xQueueSend(gRfidCardQueue, payload_str.data(), 0);
			} else {
				System_IndicateError();
			}
		}
		// Loudness to change?
		else if (reduced_topic_str == topicLoudness) {
			if (!System_IsWebControlAllowed()) {
				Log_Println(notAllowedInCurrentMode, LOGLEVEL_NOTICE);
				return;
			}
			unsigned long vol = toNumber<uint32_t>(payload_str);
			AudioPlayer_SetVolume(vol);
		}
		// Modify sleep-timer?
		else if (reduced_topic_str == topicSleepTimer) {
			if (gPlayProperties.playMode == NO_PLAYLIST) { // Don't allow sleep-modications if no playlist is active
				Log_Println(modificatorNotallowedWhenIdle, LOGLEVEL_INFO);
				publishMqtt(topicSleepTimer, static_cast<uint32_t>(0), false);
				System_IndicateError();
				return;
			}
			if (payload_str == "EOP") {
				gPlayProperties.sleepAfterPlaylist = true;
				Log_Println(sleepTimerEOP, LOGLEVEL_NOTICE);
				publishMqtt(topicSleepTimer, "EOP", false);
				System_SetNightmode(true);
				System_IndicateOk();
				return;
			} else if (payload_str == "EOT") {
				gPlayProperties.sleepAfterCurrentTrack = true;
				Log_Println(sleepTimerEOT, LOGLEVEL_NOTICE);
				publishMqtt(topicSleepTimer, "EOT", false);
				System_SetNightmode(true);
				System_IndicateOk();
				return;
			} else if (payload_str == "EO5T") {
				if (gPlayProperties.playMode == NO_PLAYLIST || !gPlayProperties.playlist) {
					Log_Println(modificatorNotallowedWhenIdle, LOGLEVEL_NOTICE);
					System_IndicateError();
					return;
				}
				if ((gPlayProperties.playlist->size() - 1) >= (gPlayProperties.currentTrackNumber + 5)) {
					gPlayProperties.playUntilTrackNumber = gPlayProperties.currentTrackNumber + 5;
				} else {
					gPlayProperties.sleepAfterPlaylist = true; // If +5 tracks is > than active playlist, take end of current playlist
				}
				Log_Println(sleepTimerEO5, LOGLEVEL_NOTICE);
				publishMqtt(topicSleepTimer, "EO5T", false);
				System_SetNightmode(true);
				System_IndicateOk();
				return;
			} else if (payload_str == "0") { // Disable sleep after it was active previously
				if (System_IsSleepTimerEnabled()) {
					System_DisableSleepTimer();
					Log_Println(sleepTimerStop, LOGLEVEL_NOTICE);
					System_IndicateOk();
					System_SetNightmode(false);
					publishMqtt(topicSleepTimer, static_cast<uint32_t>(0), false);
					gPlayProperties.sleepAfterPlaylist = false;
					gPlayProperties.sleepAfterCurrentTrack = false;
					gPlayProperties.playUntilTrackNumber = 0;
				} else {
					Log_Println(sleepTimerAlreadyStopped, LOGLEVEL_INFO);
					System_IndicateError();
				}
				return;
			}
			System_SetSleepTimer(toNumber<uint8_t>(payload_str));
			Log_Printf(LOGLEVEL_NOTICE, sleepTimerSetTo, System_GetSleepTimer());
			System_IndicateOk();

			gPlayProperties.sleepAfterPlaylist = false;
			gPlayProperties.sleepAfterCurrentTrack = false;
		}
		// Track-control (pause/play, stop, first, last, next, previous)
		else if (reduced_topic_str == topicTrackControl) {
			uint8_t controlCommand = toNumber<uint8_t>(payload_str);
			if (!System_IsWebControlAllowed()) {
				Log_Println(notAllowedInCurrentMode, LOGLEVEL_NOTICE);
				return;
			}
			AudioPlayer_SetTrackControl(controlCommand);
		}

		// Ambient Light
		else if (reduced_topic_str == topicAmbientLight) {
			if (payload_str == "OFF" || payload_str == "0") {
				Led_SetAmbientLight(false);
			} else if (payload_str == "ON" || payload_str == "1") {
				Led_SetAmbientLight(true);
			}
		}

		// Check if controls should be locked
		else if (reduced_topic_str == topicLockControls) {
			if (payload_str == "OFF") {
				System_SetLockControls(false);
				Log_Println(allowButtons, LOGLEVEL_NOTICE);
				publishMqtt(topicLockControls, "OFF", false);
				System_IndicateOk();
			} else if (payload_str == "ON") {
				System_SetLockControls(true);
				Log_Println(lockButtons, LOGLEVEL_NOTICE);
				publishMqtt(topicLockControls, "ON", false);
				System_IndicateOk();
			}
		}

		// Check if playmode should be adjusted
		else if (reduced_topic_str == topicRepeatMode) {
			uint8_t repeatMode = toNumber<uint8_t>(payload_str);
			Log_Printf(LOGLEVEL_NOTICE, "Repeat: %d", repeatMode);
			if (gPlayProperties.playMode != NO_PLAYLIST) {
				if (gPlayProperties.playMode == NO_PLAYLIST) {
					publishMqtt(topicRepeatMode, static_cast<uint32_t>(AudioPlayer_GetRepeatMode()), false);
					Log_Println(noPlaylistNotAllowedMqtt, LOGLEVEL_ERROR);
					System_IndicateError();
				} else {
					switch (repeatMode) {
						case NO_REPEAT:
							gPlayProperties.repeatCurrentTrack = false;
							gPlayProperties.repeatPlaylist = false;
							publishMqtt(topicRepeatMode, static_cast<uint32_t>(AudioPlayer_GetRepeatMode()), false);
							Log_Println(modeRepeatNone, LOGLEVEL_INFO);
							System_IndicateOk();
							break;

						case TRACK:
							gPlayProperties.repeatCurrentTrack = true;
							gPlayProperties.repeatPlaylist = false;
							publishMqtt(topicRepeatMode, static_cast<uint32_t>(AudioPlayer_GetRepeatMode()), false);
							Log_Println(modeRepeatTrack, LOGLEVEL_INFO);
							System_IndicateOk();
							break;

						case PLAYLIST:
							gPlayProperties.repeatCurrentTrack = false;
							gPlayProperties.repeatPlaylist = true;
							publishMqtt(topicRepeatMode, static_cast<uint32_t>(AudioPlayer_GetRepeatMode()), false);
							Log_Println(modeRepeatPlaylist, LOGLEVEL_INFO);
							System_IndicateOk();
							break;

						case TRACK_N_PLAYLIST:
							gPlayProperties.repeatCurrentTrack = true;
							gPlayProperties.repeatPlaylist = true;
							publishMqtt(topicRepeatMode, static_cast<uint32_t>(AudioPlayer_GetRepeatMode()), false);
							Log_Println(modeRepeatTracknPlaylist, LOGLEVEL_INFO);
							System_IndicateOk();
							break;

						default:
							System_IndicateError();
							publishMqtt(topicRepeatMode, static_cast<uint32_t>(AudioPlayer_GetRepeatMode()), false);
							break;
					}
				}
			}
		}

		// Check if LEDs should be dimmed
		else if (reduced_topic_str == topicLedBrightness) {
			Led_SetBrightness(toNumber<uint8_t>(payload_str));
		}

		// Requested something that isn't specified?
		else {
			Log_Printf(LOGLEVEL_ERROR, noValidTopic, topic_str.c_str());
			System_IndicateError();
		}
	} else {
		// Topic doesn't start with the prefix
		Log_Printf(LOGLEVEL_ERROR, noValidTopic, topic_str.c_str());
		System_IndicateError();
	}
#endif
}
