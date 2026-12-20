#include "SpotifyCatalog.h"

#include <cstdlib>
#include <cstring>
#include <functional>
#include <nlohmann/json.hpp>

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"

namespace SpotifyCatalog {

namespace {

const char *TAG = "spotify_catalog";
constexpr const char *BASE62 = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
constexpr const char *ALBUM_PREFIX = "spotify:album:";
constexpr const char *PLAYLIST_PREFIX = "spotify:playlist:";
constexpr const char *TRACK_PREFIX = "spotify:track:";
constexpr size_t BASE62_ID_LEN = 22;

// Spotify's internal GraphQL endpoint and the persisted queries of the web player's search.
// A hash changes when Spotify changes the query; the endpoint then answers 412 ("outdated").
constexpr const char *PATHFINDER_URL = "https://api-partner.spotify.com/pathfinder/v2/query";
// Playlist contents over HTTP (what current librespot uses), fallback if the Mercury request fails
constexpr const char *SPCLIENT_PLAYLIST_URL = "https://spclient.wg.spotify.com/playlist/v2/playlist/";
constexpr const char *SEARCH_ALBUMS_HASH = "202cb3305e31e5a0767ba7925f28bd728cf8f8b0217e6da43909056071cd70e9";
constexpr const char *SEARCH_PLAYLISTS_HASH = "d520014e748f9ea44f7707d8df1819867ac1205e8b7f3e28f22fe5fc858921b1";
constexpr const char *SEARCH_TRACKS_HASH = "b02683192a98dde7966b5e6655a79eeb62713eab703eda9902c932818dd52751";
constexpr const char *USER_AGENT = "Spotify/127700358 Win32_x86_64/Windows 10 (10.0.19045; x64)";
constexpr int SEARCH_LIMIT = 10;
constexpr size_t MAX_RESPONSE = 512 * 1024;
constexpr int PREFERRED_COVER_WIDTH = 300;

using json = nlohmann::json;

// ---- minimal protobuf reader (only what the album/playlist messages need) ----

struct Field {
	uint32_t number;
	uint8_t wire;
	uint64_t value; // varint
	const uint8_t *data; // length-delimited
	size_t len;
};

bool readVarint(const uint8_t *&p, const uint8_t *end, uint64_t &v) {
	v = 0;
	for (int shift = 0; shift < 64; shift += 7) {
		if (p >= end) {
			return false;
		}
		const uint8_t c = *p++;
		v |= (uint64_t) (c & 0x7f) << shift;
		if (!(c & 0x80)) {
			return true;
		}
	}
	return false;
}

// Calls f for every field; false if the message is malformed or f returns false
bool forEachField(const uint8_t *p, size_t n, const std::function<bool(const Field &)> &f) {
	const uint8_t *end = p + n;
	while (p < end) {
		uint64_t key;
		if (!readVarint(p, end, key)) {
			return false;
		}
		Field field {(uint32_t) (key >> 3), (uint8_t) (key & 7), 0, nullptr, 0};
		switch (field.wire) {
			case 0:
				if (!readVarint(p, end, field.value)) {
					return false;
				}
				break;
			case 1:
				if (end - p < 8) {
					return false;
				}
				p += 8;
				break;
			case 2: {
				uint64_t len;
				if (!readVarint(p, end, len) || len > (uint64_t) (end - p)) {
					return false;
				}
				field.data = p;
				field.len = (size_t) len;
				p += len;
				break;
			}
			case 5:
				if (end - p < 4) {
					return false;
				}
				p += 4;
				break;
			default:
				return false;
		}
		if (!f(field)) {
			return false;
		}
	}
	return true;
}

// "<prefix><22 base62 chars>" -> 16-byte gid
bool parseBase62Uri(const std::string &uri, const char *prefix, std::vector<uint8_t> &gid) {
	const size_t prefixLen = strlen(prefix);
	if (uri.size() != prefixLen + BASE62_ID_LEN || uri.compare(0, prefixLen, prefix) != 0) {
		return false;
	}
	std::vector<uint8_t> n(GID_SIZE, 0);
	for (size_t i = prefixLen; i < uri.size(); i++) {
		const char *pos = strchr(BASE62, uri[i]);
		if (!pos || uri[i] == '\0') {
			return false;
		}
		// n = n * 62 + digit (big-endian, 128 bit)
		uint32_t carry = (uint32_t) (pos - BASE62);
		for (int b = (int) GID_SIZE - 1; b >= 0; b--) {
			const uint32_t x = (uint32_t) n[b] * 62u + carry;
			n[b] = (uint8_t) (x & 0xff);
			carry = x >> 8;
		}
		if (carry) {
			return false; // larger than 128 bit: not a Spotify id
		}
	}
	gid = std::move(n);
	return true;
}

void addTrack(Content &out, std::vector<uint8_t> gid) {
	if (out.tracks.size() < MAX_CARD_TRACKS) {
		out.tracks.push_back(std::move(gid));
	} else {
		out.truncated = true;
	}
}

// ---- JSON helpers that never throw on missing keys ----

const json *child(const json &obj, const char *key) {
	if (!obj.is_object()) {
		return nullptr;
	}
	auto it = obj.find(key);
	return it == obj.end() ? nullptr : &*it;
}

std::string childString(const json &obj, const char *key) {
	const json *v = child(obj, key);
	return (v && v->is_string()) ? v->get<std::string>() : std::string();
}

std::string errorJson(const std::string &code) {
	return json {{"error", code}}.dump();
}

struct HttpBuffer {
	std::string data;
	bool overflow = false;
};

esp_err_t onHttpEvent(esp_http_client_event_t *e) {
	if (e->event_id == HTTP_EVENT_ON_DATA && e->user_data && e->data_len > 0) {
		auto *buf = static_cast<HttpBuffer *>(e->user_data);
		if (buf->data.size() + e->data_len > MAX_RESPONSE) {
			buf->overflow = true;
		} else {
			buf->data.append(static_cast<const char *>(e->data), e->data_len);
		}
	}
	return ESP_OK;
}

// The image closest to PREFERRED_COVER_WIDTH from a [{url, width}] array
std::string pickImage(const json *sources) {
	if (!sources || !sources->is_array()) {
		return "";
	}
	std::string best;
	int bestDiff = 1 << 30;
	for (const auto &s : *sources) {
		const std::string url = childString(s, "url");
		if (url.empty()) {
			continue;
		}
		const json *w = child(s, "width");
		const int diff = (w && w->is_number_integer()) ? std::abs(w->get<int>() - PREFERRED_COVER_WIDTH) : (1 << 29);
		if (diff < bestDiff) {
			bestDiff = diff;
			best = url;
		}
	}
	return best;
}

// album: coverArt.sources; track: albumOfTrack.coverArt.sources; playlist: images.items[0].sources
std::string coverUrl(const json &entry) {
	if (const json *cover = child(entry, "coverArt")) {
		return pickImage(child(*cover, "sources"));
	}
	if (const json *album = child(entry, "albumOfTrack")) {
		const json *cover = child(*album, "coverArt");
		return cover ? pickImage(child(*cover, "sources")) : std::string();
	}
	const json *images = child(entry, "images");
	const json *items = images ? child(*images, "items") : nullptr;
	if (items && items->is_array() && !items->empty()) {
		return pickImage(child((*items)[0], "sources"));
	}
	return "";
}

// album/track: artists.items[].profile.name (joined); playlist: ownerV2.data.name
std::string artistOf(const json &entry, bool playlist) {
	if (playlist) {
		const json *owner = child(entry, "ownerV2");
		const json *ownerData = owner ? child(*owner, "data") : nullptr;
		return ownerData ? childString(*ownerData, "name") : std::string();
	}
	std::string artists;
	const json *artistObj = child(entry, "artists");
	const json *artistItems = artistObj ? child(*artistObj, "items") : nullptr;
	if (artistItems && artistItems->is_array()) {
		for (const auto &a : *artistItems) {
			const json *profile = child(a, "profile");
			const std::string name = profile ? childString(*profile, "name") : std::string();
			if (!name.empty()) {
				artists += (artists.empty() ? "" : ", ") + name;
			}
		}
	}
	return artists;
}

// Blocking HTTPS request with the session's tokens. body empty = GET. Returns "" on HTTP 200, else an
// error code for the web interface.
std::string httpRequest(const std::string &url, const std::string &body, const std::string &accept, const std::string &accessToken,
	const std::string &clientToken, HttpBuffer &response) {
	const std::string auth = "Bearer " + accessToken;
	esp_http_client_config_t config = {};
	config.url = url.c_str();
	config.method = body.empty() ? HTTP_METHOD_GET : HTTP_METHOD_POST;
	config.timeout_ms = 15000;
	config.crt_bundle_attach = esp_crt_bundle_attach;
	config.event_handler = onHttpEvent;
	config.user_data = &response;
	config.user_agent = USER_AGENT;
	config.buffer_size = 4096;
	config.buffer_size_tx = 4096; // the two tokens make the request headers long
	config.keep_alive_enable = false;

	esp_http_client_handle_t client = esp_http_client_init(&config);
	if (!client) {
		return "no-memory";
	}
	esp_http_client_set_header(client, "Authorization", auth.c_str());
	esp_http_client_set_header(client, "client-token", clientToken.c_str());
	esp_http_client_set_header(client, "Accept", accept.c_str());
	esp_http_client_set_header(client, "app-platform", "WebPlayer");
	if (!body.empty()) {
		esp_http_client_set_header(client, "Content-Type", "application/json;charset=UTF-8");
		esp_http_client_set_post_field(client, body.data(), (int) body.size());
	}
	const esp_err_t err = esp_http_client_perform(client);
	const int status = esp_http_client_get_status_code(client);
	esp_http_client_cleanup(client);

	if (err != ESP_OK) {
		ESP_LOGE(TAG, "%s: %s", url.c_str(), esp_err_to_name(err));
		return "network";
	}
	if (status != 200) {
		ESP_LOGE(TAG, "%s: HTTP %d", url.c_str(), status);
		if (status == 412 || status == 400) {
			return "outdated"; // persisted query no longer known / changed
		}
		if (status == 401 || status == 403) {
			return "auth";
		}
		if (status == 404) {
			return "not-found";
		}
		if (status == 429) {
			return "rate-limited";
		}
		return "http-" + std::to_string(status);
	}
	if (response.overflow) {
		return "too-large";
	}
	return "";
}

} // namespace

Kind contextKind(const std::string &uri) {
	std::vector<uint8_t> gid;
	if (parseBase62Uri(uri, ALBUM_PREFIX, gid)) {
		return Kind::Album;
	}
	if (parseBase62Uri(uri, PLAYLIST_PREFIX, gid)) {
		return Kind::Playlist;
	}
	if (parseBase62Uri(uri, TRACK_PREFIX, gid)) {
		return Kind::Track;
	}
	return Kind::None;
}

bool parseAlbumUri(const std::string &uri, std::vector<uint8_t> &gid) {
	return parseBase62Uri(uri, ALBUM_PREFIX, gid);
}

bool parseTrackUri(const std::string &uri, std::vector<uint8_t> &gid) {
	return parseBase62Uri(uri, TRACK_PREFIX, gid);
}

std::string gidToBase62(const std::vector<uint8_t> &gid) {
	if (gid.size() != GID_SIZE) {
		return "";
	}
	std::vector<uint8_t> n(gid);
	std::string out(BASE62_ID_LEN, '0');
	for (int i = (int) BASE62_ID_LEN - 1; i >= 0; i--) {
		// n = n / 62, remainder = next digit (from the right)
		uint32_t rem = 0;
		for (size_t b = 0; b < GID_SIZE; b++) {
			const uint32_t cur = (rem << 8) | n[b];
			n[b] = (uint8_t) (cur / 62u);
			rem = cur % 62u;
		}
		out[i] = BASE62[rem];
	}
	return out;
}

std::string gidToHex(const std::vector<uint8_t> &gid) {
	static const char *hex = "0123456789abcdef";
	std::string out;
	out.reserve(gid.size() * 2);
	for (uint8_t b : gid) {
		out.push_back(hex[b >> 4]);
		out.push_back(hex[b & 0x0f]);
	}
	return out;
}

bool parseAlbum(const std::vector<uint8_t> &pb, Content &out) {
	out = Content {};
	// Album: 2 name, 3 artist (Artist: 2 name), 11 disc (Disc: 3 track (Track: 1 gid))
	const bool ok = forEachField(pb.data(), pb.size(), [&out](const Field &f) {
		if (f.wire != 2) {
			return true;
		}
		if (f.number == 2) {
			out.name.assign(reinterpret_cast<const char *>(f.data), f.len);
		} else if (f.number == 3 && out.artist.empty()) {
			return forEachField(f.data, f.len, [&out](const Field &a) {
				if (a.number == 2 && a.wire == 2) {
					out.artist.assign(reinterpret_cast<const char *>(a.data), a.len);
				}
				return true;
			});
		} else if (f.number == 11) {
			return forEachField(f.data, f.len, [&out](const Field &d) {
				if (d.number != 3 || d.wire != 2) {
					return true;
				}
				return forEachField(d.data, d.len, [&out](const Field &t) {
					if (t.number == 1 && t.wire == 2 && t.len == GID_SIZE) {
						addTrack(out, std::vector<uint8_t>(t.data, t.data + t.len));
					}
					return true;
				});
			});
		}
		return true;
	});
	return ok && !out.tracks.empty();
}

bool parseTrack(const std::vector<uint8_t> &pb, const std::vector<uint8_t> &gid, Content &out) {
	out = Content {};
	if (gid.size() != GID_SIZE) {
		return false;
	}
	// Track: 2 name, 4 artist (Artist: 2 name)
	const bool ok = forEachField(pb.data(), pb.size(), [&out](const Field &f) {
		if (f.wire != 2) {
			return true;
		}
		if (f.number == 2) {
			out.name.assign(reinterpret_cast<const char *>(f.data), f.len);
		} else if (f.number == 4 && out.artist.empty()) {
			return forEachField(f.data, f.len, [&out](const Field &a) {
				if (a.number == 2 && a.wire == 2) {
					out.artist.assign(reinterpret_cast<const char *>(a.data), a.len);
				}
				return true;
			});
		}
		return true;
	});
	if (!ok) {
		return false;
	}
	out.tracks.push_back(gid);
	return true;
}

bool parsePlaylist(const std::vector<uint8_t> &pb, Content &out) {
	out = Content {};
	// SelectedListContent: 3 attributes (ListAttributes: 1 name), 5 contents (ListItems: 2 truncated,
	// 3 items (Item: 1 uri)), 16 owner_username
	const bool ok = forEachField(pb.data(), pb.size(), [&out](const Field &f) {
		if (f.number == 3 && f.wire == 2) {
			return forEachField(f.data, f.len, [&out](const Field &a) {
				if (a.number == 1 && a.wire == 2) {
					out.name.assign(reinterpret_cast<const char *>(a.data), a.len);
				}
				return true;
			});
		}
		if (f.number == 16 && f.wire == 2) {
			out.artist.assign(reinterpret_cast<const char *>(f.data), f.len);
			return true;
		}
		if (f.number != 5 || f.wire != 2) {
			return true;
		}
		return forEachField(f.data, f.len, [&out](const Field &c) {
			if (c.number == 2 && c.wire == 0 && c.value) {
				out.truncated = true;
			}
			if (c.number != 3 || c.wire != 2) {
				return true;
			}
			return forEachField(c.data, c.len, [&out](const Field &item) {
				if (item.number != 1 || item.wire != 2) {
					return true;
				}
				std::vector<uint8_t> gid;
				if (parseBase62Uri(std::string(reinterpret_cast<const char *>(item.data), item.len), TRACK_PREFIX, gid)) {
					addTrack(out, std::move(gid));
				} // else: episode, local file, ... -> skipped
				return true;
			});
		});
	});
	return ok && !out.tracks.empty();
}

bool fetchPlaylist(const std::string &uri, const std::string &accessToken, const std::string &clientToken, Content &out) {
	if (contextKind(uri) != Kind::Playlist) {
		return false;
	}
	HttpBuffer response;
	const std::string err = httpRequest(SPCLIENT_PLAYLIST_URL + uri.substr(uri.rfind(':') + 1), "", "application/x-protobuf", accessToken, clientToken, response);
	if (!err.empty()) {
		return false;
	}
	const std::vector<uint8_t> pb(response.data.begin(), response.data.end());
	response.data.clear();
	response.data.shrink_to_fit();
	return parsePlaylist(pb, out);
}

std::string search(const std::string &query, Kind kind, const std::string &accessToken, const std::string &clientToken) {
	if (query.empty()) {
		return errorJson("empty-query");
	}
	if (kind != Kind::Album && kind != Kind::Playlist && kind != Kind::Track) {
		return errorJson("bad-kind");
	}
	const bool playlists = (kind == Kind::Playlist);
	const char *operation = playlists ? "searchPlaylists" : (kind == Kind::Track ? "searchTracks" : "searchAlbums");
	const char *hash = playlists ? SEARCH_PLAYLISTS_HASH : (kind == Kind::Track ? SEARCH_TRACKS_HASH : SEARCH_ALBUMS_HASH);
	const char *sectionName = playlists ? "playlists" : (kind == Kind::Track ? "tracksV2" : "albumsV2");
	const json body = {
		{"variables", {
			{"searchTerm", query},
			{"offset", 0},
			{"limit", SEARCH_LIMIT},
			{"numberOfTopResults", SEARCH_LIMIT},
			{"includeAudiobooks", false},
			{"includePreReleases", false},
			{"includeAlbumPreReleases", false},
			{"includeAuthors", false},
			{"includeEpisodeContentRatingsV2", false},
		}},
		{"operationName", operation},
		{"extensions", {{"persistedQuery", {{"version", 1}, {"sha256Hash", hash}}}}},
	};
	const std::string payload = body.dump(-1, ' ', false, json::error_handler_t::replace);

	HttpBuffer response;
	const std::string err = httpRequest(PATHFINDER_URL, payload, "application/json", accessToken, clientToken, response);
	if (!err.empty()) {
		return errorJson(err == "not-found" ? "outdated" : err);
	}

	const json doc = json::parse(response.data, nullptr, false);
	response.data.clear();
	response.data.shrink_to_fit();
	const json *data = child(doc, "data");
	const json *searchV2 = data ? child(*data, "searchV2") : nullptr;
	const json *section = searchV2 ? child(*searchV2, sectionName) : nullptr;
	const json *items = section ? child(*section, "items") : nullptr;
	if (!items || !items->is_array()) {
		return errorJson("bad-response");
	}

	json result = {{"items", json::array()}};
	for (const auto &item : *items) {
		// albums/playlists: items[].data; tracks: items[].item.data
		const json *inner = child(item, "item");
		const json &outer = inner ? *inner : item;
		const json *wrapped = child(outer, "data");
		const json &entry = wrapped ? *wrapped : outer;
		const std::string uri = childString(entry, "uri");
		if (contextKind(uri) != kind) {
			continue;
		}
		json out = {{"uri", uri}, {"name", childString(entry, "name")}, {"artist", artistOf(entry, playlists)}, {"image", coverUrl(entry)}};
		const json *date = child(entry, "date");
		const json *year = date ? child(*date, "year") : nullptr;
		if (year && year->is_number_integer()) {
			out["year"] = year->get<int>();
		}
		result["items"].push_back(std::move(out));
	}
	return result.dump(-1, ' ', false, json::error_handler_t::replace);
}

} // namespace SpotifyCatalog
