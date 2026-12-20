#pragma once
// Spotify catalogue helpers for Spotify cards: album/playlist URIs, their track lists (Mercury) and
// the search for the web interface. Internal to the spotify component.

#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

namespace SpotifyCatalog {

constexpr size_t GID_SIZE = 16;
// Tracks kept for one card (cspot gets them in parts, see SpotifyConnect.cpp); longer playlists are cut
// (the first tracks play).
constexpr size_t MAX_CARD_TRACKS = 500;

enum class Kind { None, Album, Playlist, Track };

// "spotify:album:<id>" / "spotify:playlist:<id>" / "spotify:track:<id>" (id = 22 base62 chars) -> kind,
// else Kind::None
Kind contextKind(const std::string &uri);
// "spotify:album:<22 base62 chars>" -> 16-byte gid. False for anything else.
bool parseAlbumUri(const std::string &uri, std::vector<uint8_t> &gid);
// "spotify:track:<22 base62 chars>" -> 16-byte gid. False for anything else.
bool parseTrackUri(const std::string &uri, std::vector<uint8_t> &gid);
// 16-byte gid -> 22 base62 chars
std::string gidToBase62(const std::vector<uint8_t> &gid);
std::string gidToHex(const std::vector<uint8_t> &gid);

// What a card plays: an album, a playlist or a single track
struct Content {
	std::string name;
	std::string artist; // album/track: first artist; playlist: owner's user name (may be empty)
	std::vector<std::vector<uint8_t>> tracks; // track gids, in playing order
	bool truncated = false; // Spotify sent only part of the list, or it was cut to MAX_CARD_TRACKS
};
// Decodes the Album message from hm://metadata/4/album/<hex gid>. False if it has no tracks.
bool parseAlbum(const std::vector<uint8_t> &pb, Content &out);
// Decodes the Track message from hm://metadata/4/track/<hex gid> (name, first artist); the content's
// only track is gid.
bool parseTrack(const std::vector<uint8_t> &pb, const std::vector<uint8_t> &gid, Content &out);
// Decodes SelectedListContent from hm://playlist/v2/playlist/<base62 id>. Episodes and local files
// are skipped. False if no track is left.
bool parsePlaylist(const std::vector<uint8_t> &pb, Content &out);

// The same playlist over Spotify's HTTP interface (spclient), for when the Mercury request fails.
// Blocking HTTPS request: call it on a task with a large stack.
bool fetchPlaylist(const std::string &uri, const std::string &accessToken, const std::string &clientToken, Content &out);

// Search through Spotify's internal web API (the one the Spotify web player uses), with the
// session's login5 token. Blocking HTTPS request: call it on a task with a large stack.
// kind is Album, Playlist or Track. Returns JSON for the web interface:
// {"items":[{"uri","name","artist","image"[,"year"]}]} ("artist" is the owner for playlists) or
// {"error":"<code>"}.
std::string search(const std::string &query, Kind kind, const std::string &accessToken, const std::string &clientToken);

} // namespace SpotifyCatalog
