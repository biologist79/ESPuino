#include "SpotifyConnect.h"

#include <AccessKeyFetcher.h>
#include <BellHTTPServer.h>
#include <BellUtils.h>
#include <CSpotContext.h>
#include <Logger.h>
#include <LoginBlob.h>
#include <MDNSService.h>
#include <SpircHandler.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <vector>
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
#include "SpotifyCatalog.h"
#include "SpotifyPlayer.h"

// The ZeroConf/login handling follows audio-mini-esp32 by pjwasowicz (GPL-3.0), which keeps cspot
// working against Spotify's servers without a developer.spotify.com app (keymaster client id).

namespace {

constexpr const char *NVS_NS = "cspot"; // own namespace, ESPuino's data stays untouched
constexpr const char *KEYMASTER_CLIENT_ID = "65b708073fc0480ea92a077233ca87bd";
constexpr int ZEROCONF_PORT = SpotifyConnect::HTTP_PORT;
constexpr int64_t SILENCE_MS = 30000; // after cspot's ping limit (2 min + 5 s)
constexpr uint32_t CSPOT_STACK = 32 * 1024;
constexpr uint32_t WEB_STACK = 32 * 1024; // HTTPS, JSON and possibly a token refresh (login5)
constexpr int REQUEST_TIMEOUT_MS = 20000; // web interface requests that wait for Spotify
constexpr size_t CARD_WINDOW = 40; // tracks per Spirc frame, see cardTracks
constexpr int64_t CARD_START_DELAY_MS = 500; // let the Spirc hello/subscription go out first (takes ~200 ms)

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
// position in the track that is playing (from SpotifyPlayer), for ESPuino's LED progress
std::atomic<uint32_t> trackPositionMs {0};
std::atomic<uint32_t> trackDurationMs {0};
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

// ---- work that must run on the cspot task (Mercury requests, loading a card) ----

std::mutex jobMtx;
std::vector<std::function<void()>> jobs;
// Set on the cspot task once the session runs. Only jobs use them, and jobs run on that task too.
std::shared_ptr<cspot::Context> sessionCtx;
std::shared_ptr<cspot::SpircHandler> sessionHandler;

void postJob(std::function<void()> fn) {
	std::lock_guard<std::mutex> l(jobMtx);
	jobs.push_back(std::move(fn));
}

void runJobs() {
	std::vector<std::function<void()>> todo;
	{
		std::lock_guard<std::mutex> l(jobMtx);
		todo.swap(jobs);
	}
	for (auto &job : todo) {
		job();
	}
}

// A result that a web request (civetweb thread) waits for. Shared with the producer, so a request
// that timed out does not leave it writing into freed memory.
struct PendingResult {
	SemaphoreHandle_t done = xSemaphoreCreateBinary();
	std::string json;
	~PendingResult() {
		if (done) {
			vSemaphoreDelete(done);
		}
	}
	void finish(std::string result) {
		json = std::move(result);
		xSemaphoreGive(done);
	}
	std::string wait() {
		if (!done || xSemaphoreTake(done, pdMS_TO_TICKS(REQUEST_TIMEOUT_MS)) != pdTRUE) {
			return errorJson("timeout");
		}
		return json;
	}
	static std::string errorJson(const char *code) {
		return nlohmann::json {{"error", code}}.dump();
	}
};

// ---- blocking HTTPS work (search, playlist fallback) on an own task with a large PSRAM stack ----

QueueHandle_t webQueue = nullptr;

void webTask(void *) {
	while (true) {
		std::function<void()> *raw = nullptr;
		if (xQueueReceive(webQueue, &raw, portMAX_DELAY) != pdPASS || !raw) {
			continue;
		}
		std::unique_ptr<std::function<void()>> job(raw);
		(*job)();
	}
}

// false if the worker is missing or busy
bool postWeb(std::function<void()> fn) {
	if (!webQueue) {
		return false;
	}
	auto *job = new std::function<void()>(std::move(fn));
	if (xQueueSend(webQueue, &job, 0) != pdPASS) {
		delete job;
		return false;
	}
	return true;
}

// Fetches the track list of an album, playlist or single track via Mercury and calls done on the cspot task. Must run
// on the cspot task. A playlist that Mercury does not deliver is fetched over HTTP instead.
void fetchContent(const std::string &uri, std::function<void(bool, SpotifyCatalog::Content &)> done) {
	const SpotifyCatalog::Kind kind = SpotifyCatalog::contextKind(uri);
	std::string path;
	std::vector<uint8_t> gid;
	if (kind == SpotifyCatalog::Kind::Album && SpotifyCatalog::parseAlbumUri(uri, gid)) {
		path = "hm://metadata/4/album/" + SpotifyCatalog::gidToHex(gid);
	} else if (kind == SpotifyCatalog::Kind::Track && SpotifyCatalog::parseTrackUri(uri, gid)) {
		path = "hm://metadata/4/track/" + SpotifyCatalog::gidToHex(gid);
	} else if (kind == SpotifyCatalog::Kind::Playlist) {
		path = "hm://playlist/v2/playlist/" + uri.substr(uri.rfind(':') + 1);
	}
	if (!sessionCtx || path.empty()) {
		SpotifyCatalog::Content none;
		done(false, none);
		return;
	}
	sessionCtx->session->execute(cspot::MercurySession::RequestType::GET, path, [done, kind, uri, gid](cspot::MercurySession::Response &res) {
		SpotifyCatalog::Content content;
		bool ok = !res.fail && !res.parts.empty();
		if (ok) {
			switch (kind) {
				case SpotifyCatalog::Kind::Album:
					ok = SpotifyCatalog::parseAlbum(res.parts[0], content);
					break;
				case SpotifyCatalog::Kind::Track:
					ok = SpotifyCatalog::parseTrack(res.parts[0], gid, content);
					break;
				default:
					ok = SpotifyCatalog::parsePlaylist(res.parts[0], content);
					break;
			}
		}
		if (ok || kind != SpotifyCatalog::Kind::Playlist) {
			done(ok, content);
			return;
		}
		BELL_LOG(info, "spotify", "playlist not available via Mercury, trying HTTP");
		const bool queued = postWeb([done, uri]() {
			SpotifyCatalog::Content fromHttp;
			std::string access, client;
			const bool httpOk = cspot::webTokens(access, client) && SpotifyCatalog::fetchPlaylist(uri, access, client, fromHttp);
			BELL_LOG(info, "spotify", "playlist via HTTP: %s", httpOk ? "ok" : "failed");
			postJob([done, httpOk, fromHttp]() mutable { done(httpOk, fromHttp); });
		});
		if (!queued) {
			done(false, content);
		}
	});
}

std::string contentJson(const std::string &uri, const SpotifyCatalog::Content &content) {
	return nlohmann::json {{"uri", uri}, {"name", content.name}, {"artist", content.artist}, {"tracks", content.tracks.size()}, {"truncated", content.truncated}}
		.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

// ---- Spotify card: album/playlist/track requested by ESPuino, started once the session is ready ----

std::mutex cardMtx;
std::string requestedCard;

// The card's whole track list stays here; cspot (and every Spirc frame to the Spotify app) only gets
// CARD_WINDOW tracks at a time. A frame with ~170 tracks (17 KB) made Spotify drop the connection. When a
// part has played to its end, the next one is loaded. Only touched on the cspot task.
std::string cardUri;
std::vector<cspot::TrackReference> cardTracks;
size_t cardNext = 0; // first track not handed to cspot yet
std::atomic<bool> audioEnded {false}; // set by the player when the last track of a part has played out

void loadCardPart() {
	const size_t end = std::min(cardTracks.size(), cardNext + CARD_WINDOW);
	std::vector<cspot::TrackReference> part(cardTracks.begin() + cardNext, cardTracks.begin() + end);
	if (cardTracks.size() > CARD_WINDOW) {
		BELL_LOG(info, "spotify", "card: tracks %u-%u of %u", (unsigned) cardNext + 1, (unsigned) end, (unsigned) cardTracks.size());
	}
	cardNext = end;
	audioEnded = false;
	sessionHandler->loadContext(cardUri, std::move(part));
}

// Next part of a long card, once the current one has played out (and nothing else was chosen in the app)
void continueCard() {
	if (!audioEnded.exchange(false) || cardNext >= cardTracks.size() || !sessionHandler) {
		return;
	}
	if (sessionHandler->getContextUri() != cardUri) {
		cardTracks.clear(); // something else was played in the meantime
		return;
	}
	loadCardPart();
}

void startRequestedCard() {
	std::string uri;
	{
		std::lock_guard<std::mutex> l(cardMtx);
		if (requestedCard.empty() || nowMs() - sessionStart < CARD_START_DELAY_MS) {
			return;
		}
		uri.swap(requestedCard);
	}
	BELL_LOG(info, "spotify", "card: loading %s (%lld ms after boot)", uri.c_str(), (long long) nowMs());
	fetchContent(uri, [uri](bool ok, SpotifyCatalog::Content &content) {
		if (!ok || !sessionHandler) {
			BELL_LOG(error, "spotify", "card: %s not found or empty", uri.c_str());
			return;
		}
		std::vector<cspot::TrackReference> tracks;
		tracks.reserve(content.tracks.size());
		for (auto &gid : content.tracks) {
			cspot::TrackReference ref;
			ref.type = cspot::TrackReference::Type::TRACK;
			ref.uri = "spotify:track:" + SpotifyCatalog::gidToBase62(gid);
			// no per-track context: the frame carries the context URI once, and every byte counts there
			ref.gid = std::move(gid);
			tracks.push_back(std::move(ref));
		}
		BELL_LOG(info, "spotify", "card: %s - %s (%u tracks%s, %lld ms after boot)", content.artist.c_str(), content.name.c_str(),
			(unsigned) tracks.size(), content.truncated ? ", list cut" : "", (long long) nowMs());
		cardUri = uri;
		cardTracks = std::move(tracks);
		cardNext = 0;
		loadCardPart();
	});
}

// ---- web interface: search, album/playlist info, what is playing ----

std::string contentInfo(const std::string &uri) {
	if (!sessionActive) {
		return PendingResult::errorJson("not-connected");
	}
	auto r = std::make_shared<PendingResult>();
	postJob([r, uri]() {
		fetchContent(uri, [r, uri](bool ok, SpotifyCatalog::Content &content) {
			r->finish(ok ? contentJson(uri, content) : PendingResult::errorJson("not-found"));
		});
	});
	return r->wait();
}

std::string currentContent() {
	if (!sessionActive) {
		return PendingResult::errorJson("not-connected");
	}
	auto r = std::make_shared<PendingResult>();
	postJob([r]() {
		const std::string uri = sessionHandler ? sessionHandler->getContextUri() : std::string();
		if (SpotifyCatalog::contextKind(uri) == SpotifyCatalog::Kind::None) {
			r->finish(uri.empty() ? PendingResult::errorJson("nothing-playing") : PendingResult::errorJson("not-supported"));
			return;
		}
		fetchContent(uri, [r, uri](bool ok, SpotifyCatalog::Content &content) {
			r->finish(ok ? contentJson(uri, content) : PendingResult::errorJson("not-found"));
		});
	});
	return r->wait();
}

std::mutex searchMtx; // one search at a time

std::string search(const std::string &query, const std::string &type) {
	const SpotifyCatalog::Kind kind = (type == "playlist") ? SpotifyCatalog::Kind::Playlist : (type == "track") ? SpotifyCatalog::Kind::Track : SpotifyCatalog::Kind::Album;
	if (!sessionActive || !webQueue) {
		return PendingResult::errorJson("not-connected");
	}
	std::unique_lock<std::mutex> busy(searchMtx, std::try_to_lock);
	if (!busy.owns_lock()) {
		return PendingResult::errorJson("busy");
	}
	auto r = std::make_shared<PendingResult>();
	const bool queued = postWeb([r, query, kind]() {
		std::string access, client;
		if (!cspot::webTokens(access, client)) {
			r->finish(PendingResult::errorJson("no-token"));
			return;
		}
		r->finish(SpotifyCatalog::search(query, kind, access, client));
	});
	return queued ? r->wait() : PendingResult::errorJson("busy");
}

std::string queryParam(struct mg_connection *conn, const char *name) {
	char value[256] = {0};
	const char *qs = mg_get_request_info(conn)->query_string;
	if (!qs || mg_get_var(qs, strlen(qs), name, value, sizeof(value)) <= 0) {
		return "";
	}
	return value;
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
	// For ESPuino's web interface (Spotify cards). The server allows cross-origin requests.
	server->registerGet("/espuino/search", [server](struct mg_connection *conn) {
		return server->makeJsonResponse(search(queryParam(conn, "q"), queryParam(conn, "type")));
	});
	server->registerGet("/espuino/info", [server](struct mg_connection *conn) {
		return server->makeJsonResponse(contentInfo(queryParam(conn, "uri")));
	});
	server->registerGet("/espuino/current", [server](struct mg_connection *conn) {
		return server->makeJsonResponse(currentContent());
	});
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
			// the first attempt right after WiFi came up is sometimes reset by the AP: retry quickly once
			BELL_SLEEP_MS(attempt == 0 ? 500 : 2000);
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
	sessionCtx = ctx;
	sessionHandler = handler;
	ctx->session->startTask();
	auto audioSink = std::make_unique<SpotifyAudioSink>(cfg.i2sBclk, cfg.i2sLrc, cfg.i2sDout);
	audioSink->setGain(currentGain);
	sink = audioSink.get();

	SpotifyPlayerListener listener;
	listener.playState = [](bool isPlaying) { playing = isPlaying; };
	listener.remoteVolume = [](int volume) { xQueueOverwrite(remoteVolumeQueue, &volume); };
	listener.disconnected = []() {
		playing = false;
		trackDurationMs = 0;
	};
	listener.ended = []() { audioEnded = true; };
	listener.progress = [](uint32_t positionMs, uint32_t durationMs) {
		trackPositionMs = positionMs;
		trackDurationMs = durationMs;
	};
	auto player = std::make_shared<SpotifyPlayer>(std::move(audioSink), handler, listener);

	lastPacket = nowMs();
	sessionStart = nowMs();
	webQueue = xQueueCreate(4, sizeof(std::function<void()> *));
	if (!webQueue || xTaskCreatePinnedToCoreWithCaps(webTask, "spotify_web", WEB_STACK, nullptr, 4, nullptr, tskNO_AFFINITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
		BELL_LOG(error, "spotify", "no web task - search and playlist fallback unavailable");
		webQueue = nullptr;
	}
	sessionActive = true;
	xTaskCreate(watchdogTask, "spotify_wd", 3072, nullptr, 4, nullptr);
	BELL_LOG(info, "spotify", "Spotify ready as %s (%lld ms after boot)", ctx->config.username.c_str(), (long long) nowMs());

	try {
		while (true) {
			ctx->session->handlePacket(); // waits at most 200 ms
			if (!ctx->session->triggerTimeout()) {
				lastPacket = nowMs();
			}
			cspot::obsluzWymuszenieTokenu(); // token refresh requested by the login5 patch
			handleCommands(*handler);
			runJobs();
			startRequestedCard();
			continueCard();
		}
	} catch (const std::exception &e) {
		BELL_LOG(error, "spotify", "session ended: %s", e.what());
	}
	sessionActive = false;
	trackDurationMs = 0;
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

void playCard(const char *uri) {
	std::lock_guard<std::mutex> l(cardMtx);
	requestedCard = uri ? uri : "";
}

bool trackProgress(uint32_t &positionMs, uint32_t &durationMs) {
	durationMs = trackDurationMs;
	positionMs = trackPositionMs;
	if (!sessionActive || durationMs == 0) {
		return false;
	}
	if (positionMs > durationMs) {
		positionMs = durationMs;
	}
	return true;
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
