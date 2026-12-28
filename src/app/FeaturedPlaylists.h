#pragma once
// Featured playlists surfaced permanently across Home, Sidebar, and Your Library regardless of Spotify login state.
// Metadata and tracks are fetched anonymously through source::publicSpotifyApi() when no Spotify account is connected.
#include "catalog/Models.h"
#include "core/Async.h"

#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace st::app::featured {

// UI thread: the featured playlists (pre-populated with fallback metadata before live Spotify data arrives).
const std::vector<catalog::Playlist>& playlists();
const catalog::Playlist* find(std::string_view id);
bool isFeatured(std::string_view id);
bool loaded();

// UI thread: kicks off background metadata/cover loading once per session (throttled retries on transient failure).
void ensureLoaded();

// UI thread: updates cached metadata when a featured playlist is opened in CollectionPage, notifying listeners.
void noteLoaded(const std::string& uri, const catalog::Playlist& meta, const std::string& owner, int total);

// UI thread: invokes `fn` whenever featured playlist metadata updates while `owner` stays alive.
void subscribe(Lifetime::Ref owner, std::function<void()> fn);

} // namespace st::app::featured
