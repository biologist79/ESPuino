#include "SpotifyConnect.h"

#include <AccessKeyFetcher.h>
#include <BellHTTPServer.h>
#include <BellUtils.h>
#include <CSpotContext.h>
#include <Logger.h>
#include <LoginBlob.h>
#include <MDNSService.h>
#include <SpircHandler.h>
#include <atomic>
#include <civetweb.h>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mdns.h"
#include "nvs.h"

#include "SpotifyAudioSink.h"
#include "SpotifyPlayer.h"

// The ZeroConf/login handling follows audio-mini-esp32 by pjwasowicz (GPL-3.0), which keeps cspot
// working against Spotify's servers without a developer.spotify.com app (keymaster client id).

namespace {

constexpr const char *NVS_NS = "cspot"; // own namespace, ESPuino's data stays untouched
constexpr const char *KEYMASTER_CLIENT_ID = "65b708073fc0480ea92a077233ca87bd";
constexpr int ZEROCONF_PORT = 8080;
constexpr int64_t SILENCE_MS = 30000; // after cspot's ping limit (2 min + 5 s)
constexpr uint32_t CSPOT_STACK = 32 * 1024;

enum class Command : uint8_t {
	PlayPause,
	Next,
	Previous,
	Volume
};
struct CommandMsg {
	Command cmd;
	int value;
};

QueueHandle_t commandQueue = nullptr; // ESPuino -> cspot task
QueueHandle_t remoteVolumeQueue = nullptr; // Spotify app -> ESPuino (0..65535)

std::atomic<bool> taskStarted {false};
std::atomic<bool> sessionActive {false};
std::atomic<bool> playing {false};
std::atomic<int64_t> lastPacket {0};
int64_t sessionStart = 0;
std::atomic<SpotifyAudioSink *> sink {nullptr};
std::atomic<float> currentGain {0.0f};

std::mutex zeroconfMtx;
std::string activeUser;
std::string loggingInUser;
std::string loginToSave;
std::string deviceName;
SpotifyConnect::Config cfg {};
constexpr const char *RESPONSE_OK = R"({"status":101,"statusString":"OK","spotifyError":0})";

int64_t nowMs() {
	return esp_timer_get_time() / 1000;
}

// Flash access disables the cache, so it must never run on a task whose stack lives in PSRAM
// (the cspot task does). runInternal() executes the function on a short-lived task with an
// internal-RAM stack and waits for it.
void runInternal(std::function<void()> fn) {
	struct Job {
		std::function<void()> fn;
		SemaphoreHandle_t done;
	} job {std::move(fn), xSemaphoreCreateBinary()};
	xTaskCreatePinnedToCore(
		[](void *arg) {
			auto *j = static_cast<Job *>(arg);
			j->fn();
			xSemaphoreGive(j->done);
			vTaskDelete(nullptr);
		},
		"spotify_nvs", 4096, &job, 5, nullptr, tskNO_AFFINITY);
	xSemaphoreTake(job.done, portMAX_DELAY);
	vSemaphoreDelete(job.done);
}

std::string nvsGetStr(const char *key) {
	std::string out;
	runInternal([&] {
		nvs_handle_t h;
		if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
			return;
		}
		size_t len = 0;
		if (nvs_get_str(h, key, nullptr, &len) == ESP_OK && len > 1) {
			out.resize(len);
			nvs_get_str(h, key, out.data(), &len);
			out.resize(len - 1);
		}
		nvs_close(h);
	});
	return out;
}

void nvsSetStr(const char *key, const std::string &value) {
	runInternal([&] {
		nvs_handle_t h;
		if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
			return;
		}
		nvs_set_str(h, key, value.c_str());
		nvs_commit(h);
		nvs_close(h);
	});
}

// restart, but come back in Spotify mode (session hiccups, new login)
void restartIn(int ms) {
	xTaskCreate(
		[](void *a) {
			vTaskDelay(pdMS_TO_TICKS((int) (intptr_t) a));
			if (!loginToSave.empty()) {
				nvsSetStr("login", loginToSave);
			}
			cfg.restartKeepingMode();
		},
		"spotify_rst", 4096, (void *) (intptr_t) ms, 5, nullptr);
}

std::string markFromPhone(const std::string &json) {
	auto j = nlohmann::json::parse(json);
	j["zeroconf"] = true;
	return j.dump();
}

// A TCP connection can hang silently after a router restart
void watchdogTask(void *) {
	while (true) {
		vTaskDelay(pdMS_TO_TICKS(5000));
		if (!sessionActive) {
			continue;
		}
		if (nowMs() - lastPacket > SILENCE_MS) {
			BELL_LOG(error, "spotify", "no packets from Spotify server - restart");
			cfg.restartKeepingMode();
		}
		if (cspot::daneLogowaniaOdrzucone) { // "login data rejected" flag from the login5 patch
			cspot::daneLogowaniaOdrzucone = false;
			if (nowMs() - sessionStart > 120000) {
				BELL_LOG(error, "spotify", "login5 rejected session data - restart with stored login");
				cfg.restartKeepingMode();
			}
			BELL_LOG(error, "spotify", "stored login rejected - pick '%s' in the Spotify app again", deviceName.c_str());
		}
	}
}

void handleCommands(cspot::SpircHandler &handler) {
	CommandMsg msg;
	while (xQueueReceive(commandQueue, &msg, 0) == pdPASS) {
		switch (msg.cmd) {
			case Command::PlayPause:
				handler.setPause(playing.load());
				break;
			case Command::Next:
				handler.nextSong();
				break;
			case Command::Previous:
				handler.previousSong();
				break;
			case Command::Volume:
				handler.setRemoteVolume(msg.value);
				break;
		}
	}
}

void cspotTask(void *) {
	// ESPuino's Wlan already started mDNS with its hostname (MDNS_ENABLE); start it only if not
	if (mdns_init() == ESP_OK) {
		mdns_hostname_set(deviceName.c_str());
	}

	std::atomic<bool> gotBlob = false;
	bool fromPhone = false;
	auto blob = std::make_shared<cspot::LoginBlob>(deviceName);

	// stable device id across reboots
	std::string devId = nvsGetStr("devid");
	if (devId.empty()) {
		devId = blob->getDeviceId();
		nvsSetStr("devid", devId);
	}
	blob->setDeviceId(devId);

	auto server = std::make_shared<bell::BellHTTPServer>(ZEROCONF_PORT);

	auto info = [blob]() {
		auto j = nlohmann::json::parse(blob->buildZeroconfInfo());
		j["availability"] = "";
		// like go-librespot: the phone creates login data for this client id (keymaster)
		j["clientID"] = KEYMASTER_CLIENT_ID;
		j["version"] = "2.9.0";
		j["resolverVersion"] = "1";
		j["scope"] = "streaming";
		j["supported_capabilities"] = 1;
		std::lock_guard<std::mutex> l(zeroconfMtx);
		j["activeUser"] = activeUser;
		return j.dump();
	};
	server->registerGet("/spotify_info", [server, info](struct mg_connection *conn) {
		return server->makeJsonResponse(info());
	});
	server->registerPost("/spotify_info", [server, blob, info, &gotBlob, &fromPhone](struct mg_connection *conn) {
		std::string body;
		auto requestInfo = mg_get_request_info(conn);
		if (requestInfo->content_length > 0) {
			size_t total = requestInfo->content_length;
			body.resize(total);
			size_t got = 0;
			while (got < total) {
				int n = mg_read(conn, body.data() + got, total - got);
				if (n <= 0) {
					break;
				}
				got += n;
			}
			body.resize(got);
		}
		mg_header hd[16];
		int num = body.empty() ? 0 : mg_split_form_urlencoded(body.data(), hd, 16);
		std::map<std::string, std::string> query;
		for (int i = 0; i < num; i++) {
			query[hd[i].name] = hd[i].value;
		}
		const std::string &action = query["action"];
		if (action == "getInfo") {
			return server->makeJsonResponse(info());
		}
		if (action != "addUser") {
			return server->makeJsonResponse("{}", 400);
		}
		for (const char *field : {"userName", "blob", "clientKey", "deviceName"}) {
			if (query[field].empty()) {
				return server->makeJsonResponse("{}", 500);
			}
		}
		const std::string user = query["userName"];
		{
			std::lock_guard<std::mutex> l(zeroconfMtx);
			if (loggingInUser == user) {
				return server->makeJsonResponse(RESPONSE_OK);
			}
			if (!loggingInUser.empty()) {
				return server->makeJsonResponse("{}", 403);
			}
			loggingInUser = user;
		}
		try {
			blob->loadZeroconfQuery(query);
		} catch (const std::exception &e) {
			BELL_LOG(error, "spotify", "login failed: %s", e.what());
			std::lock_guard<std::mutex> l(zeroconfMtx);
			loggingInUser.clear();
			return server->makeJsonResponse("{}", std::string(e.what()).find("MAC") != std::string::npos ? 400 : 500);
		}
		BELL_LOG(info, "spotify", "login from phone: %s", user.c_str());
		if (sessionActive) {
			{
				std::lock_guard<std::mutex> l(zeroconfMtx);
				activeUser.clear();
			}
			loginToSave = markFromPhone(blob->toJson());
			restartIn(800);
		} else {
			fromPhone = true;
			gotBlob = true;
		}
		return server->makeJsonResponse(RESPONSE_OK);
	});
	bell::MDNSService::registerService(blob->getDeviceName(), "_spotify-connect", "_tcp", "", ZEROCONF_PORT,
		{{"CPath", "/spotify_info"}, {"VERSION", "1.0"}, {"Stack", "SP"}});

	// stored login: connect right away, without waiting for the phone
	std::string stored = nvsGetStr("login");
	if (!stored.empty()) {
		try {
			blob->loadJson(stored);
			fromPhone = nlohmann::json::parse(stored).value("zeroconf", false);
			{
				std::lock_guard<std::mutex> l(zeroconfMtx);
				loggingInUser = blob->getUserName();
			}
			gotBlob = true;
			BELL_LOG(info, "spotify", "stored login: %s", blob->getUserName().c_str());
		} catch (const std::exception &e) {
			BELL_LOG(error, "spotify", "stored login unreadable: %s", e.what());
		}
	}
	if (!gotBlob) {
		BELL_LOG(info, "spotify", "waiting: pick '%s' in the Spotify app", deviceName.c_str());
	}
	while (!gotBlob) {
		BELL_SLEEP_MS(500);
	}

	auto ctx = cspot::Context::createFromBlob(blob);
	bool connected = false;
	for (int attempt = 0; attempt < 5 && !connected; attempt++) {
		try {
			ctx->session->connectWithRandomAp();
			connected = true;
		} catch (const std::exception &e) {
			BELL_LOG(error, "spotify", "no connection to Spotify AP (%d): %s", attempt, e.what());
			BELL_SLEEP_MS(2000);
		}
	}
	if (!connected) {
		BELL_SLEEP_MS(10000);
		cfg.restartKeepingMode();
	}
	try {
		ctx->config.authData = ctx->session->authenticate(blob);
	} catch (const std::exception &e) {
		BELL_LOG(error, "spotify", "login rejected: %s", e.what());
	}
	if (ctx->config.authData.empty()) {
		BELL_LOG(error, "spotify", "server rejected login - pick '%s' in the Spotify app", deviceName.c_str());
		{
			std::lock_guard<std::mutex> l(zeroconfMtx);
			loggingInUser.clear();
			activeUser.clear();
		}
		gotBlob = false;
		while (!gotBlob) {
			BELL_SLEEP_MS(500);
		}
		loginToSave = markFromPhone(blob->toJson());
		restartIn(800);
		while (true) {
			BELL_SLEEP_MS(1000);
		}
	}
	if (!ctx->session->canonicalUsername.empty()) {
		ctx->config.username = ctx->session->canonicalUsername;
	}
	if (fromPhone) {
		// like go-librespot: save reusable credentials only after a login from the phone
		blob->authType = 1; // AUTHENTICATION_STORED_SPOTIFY_CREDENTIALS
		blob->authData = ctx->config.authData;
		nvsSetStr("login", nlohmann::json {{"username", ctx->config.username}, {"authType", 1}, {"authData", nlohmann::json::parse(blob->toJson())["authData"]}}.dump());
		BELL_LOG(info, "spotify", "saved Spotify login (%s)", ctx->config.username.c_str());
	}
	{
		std::lock_guard<std::mutex> l(zeroconfMtx);
		loggingInUser.clear();
		activeUser = ctx->config.username;
	}

	auto handler = std::make_shared<cspot::SpircHandler>(ctx);
	ctx->session->startTask();
	auto audioSink = std::make_unique<SpotifyAudioSink>(cfg.i2sBclk, cfg.i2sLrc, cfg.i2sDout);
	audioSink->setGain(currentGain);
	sink = audioSink.get();

	SpotifyPlayerListener listener;
	listener.playState = [](bool isPlaying) { playing = isPlaying; };
	listener.remoteVolume = [](int volume) { xQueueOverwrite(remoteVolumeQueue, &volume); };
	listener.disconnected = []() { playing = false; };
	auto player = std::make_shared<SpotifyPlayer>(std::move(audioSink), handler, listener);

	lastPacket = nowMs();
	sessionStart = nowMs();
	sessionActive = true;
	xTaskCreate(watchdogTask, "spotify_wd", 3072, nullptr, 4, nullptr);
	BELL_LOG(info, "spotify", "Spotify ready as %s", ctx->config.username.c_str());

	try {
		while (true) {
			ctx->session->handlePacket(); // waits at most 200 ms
			if (!ctx->session->triggerTimeout()) {
				lastPacket = nowMs();
			}
			cspot::obsluzWymuszenieTokenu(); // token refresh requested by the login5 patch
			handleCommands(*handler);
		}
	} catch (const std::exception &e) {
		BELL_LOG(error, "spotify", "session ended: %s", e.what());
	}
	sessionActive = false;
	while (!cfg.isWifiConnected()) {
		BELL_SLEEP_MS(500);
	}
	BELL_SLEEP_MS(2000);
	cfg.restartKeepingMode();
}

void sendCommand(Command cmd, int value = 0) {
	if (!commandQueue) {
		return;
	}
	CommandMsg msg {cmd, value};
	xQueueSend(commandQueue, &msg, 0);
}

} // namespace

namespace SpotifyConnect {

bool start(const Config &config) {
	if (taskStarted) {
		return true;
	}
	if (heap_caps_get_total_size(MALLOC_CAP_SPIRAM) == 0) {
		return false;
	}
	cfg = config;
	deviceName = config.deviceName ? config.deviceName : "ESPuino";
	commandQueue = xQueueCreate(8, sizeof(CommandMsg));
	remoteVolumeQueue = xQueueCreate(1, sizeof(int));
	bell::setDefaultLogger();
	taskStarted = true;
	return xTaskCreatePinnedToCoreWithCaps(cspotTask, "cspot", CSPOT_STACK, nullptr, 5, nullptr, 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
}

bool isSessionActive() {
	return sessionActive;
}

bool isPlaying() {
	return playing;
}

void playPause() {
	sendCommand(Command::PlayPause);
}

void next() {
	sendCommand(Command::Next);
}

void previous() {
	sendCommand(Command::Previous);
}

void setGain(float gain) {
	currentGain = gain;
	if (SpotifyAudioSink *s = sink.load()) {
		s->setGain(gain);
	}
}

void sendRemoteVolume(int volume) {
	// queued until the session runs (the queue holds the latest few commands)
	sendCommand(Command::Volume, volume);
}

bool takeRemoteVolume(int &volume) {
	return remoteVolumeQueue && xQueueReceive(remoteVolumeQueue, &volume, 0) == pdPASS;
}

} // namespace SpotifyConnect
