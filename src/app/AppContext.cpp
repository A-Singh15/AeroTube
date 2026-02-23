#include "app/AccessTier.h"
#include "app/AppContext.h"

#include "app/AudiobookUi.h"
#include "app/Blacklist.h"
#include "app/Commands.h"
#include "app/MaxCheck.h"
#include "app/ContentFilterUi.h"
#include "app/CreditsUi.h"
#include "app/SongInfoUi.h"
#include "app/DownloadSync.h"
#include "app/InternetRadio.h"
#include "app/LocalLibrary.h"
#include "app/PlaylistEditing.h"
#include "app/PodcastUi.h"
#include "app/Radio.h"
#include "app/Router.h"
#include "app/Shell.h"
#include "app/SmartShuffle.h"
#include "app/Taste.h"
#include "app/Snooze.h"
#include "app/Source.h"
#include "app/Stations.h"
#include "app/Preview.h"
#include "app/SystemOpen.h"
#include "app/TagEditor.h"
#include "catalog/TrackKind.h"
#include "core/I18n.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "core/SafeFile.h"
#include "core/Utf.h"
#include "gfx/Theme.h"
#include "ui/Popups.h"
#include "ui/TextBox.h"
#include "ui/Window.h"
#include "ytmusic/Parse.h"

#ifdef _WIN32
#include <dwmapi.h>
#include <shellapi.h>
#else
#include "app/WinCompat_linux.h"   // localtime_s
#include "ui/Clipboard.h"
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <random>
#include <unordered_map>

#ifdef _WIN32
#pragma comment(lib, "dwmapi.lib")
#endif

namespace st::app {

using json = nlohmann::json;
using namespace catalog;

AppContext& ctx() {
    static AppContext instance;
    return instance;
}

int64_t nowUnix() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// ===================================================================================================
// Library

static std::filesystem::path libraryFile() { return paths::appData() / L"library.json"; }

void Library::load() {
    // A damaged file is set aside as library.json.corrupt (never saved over) and the previous copy (.old) loaded.
    const auto loaded = safefile::readJson(libraryFile());
    if (!loaded) return;
    const json& j = *loaded;
    for (const auto& t : j.value("liked", json::array())) {
        auto tr = trackFromJson(t);
        if (tr.id.empty() || likedIds_.contains(tr.id)) continue;
        likedIds_.insert(tr.id);
        liked_.push_back(std::move(tr));
    }
    for (const auto& a : j.value("albums", json::array())) albums_.push_back(albumFromJson(a));
    for (const auto& a : j.value("artists", json::array())) artists_.push_back(artistFromJson(a));
    for (const auto& p : j.value("playlists", json::array())) {
        pledit::LocalPlaylist pl;
        if (!pledit::fromJson(p, pl)) continue;
        playlistTracks_[pl.meta.id] = std::move(pl.tracks);
        if (!pl.cover.empty()) covers_[pl.meta.id] = pl.cover;
        refreshPlaylistMeta(pl.meta);
        playlists_.push_back(std::move(pl.meta));
    }
    for (const auto& h : j.value("history", json::array()))
        history_.push_back({trackFromJson(h.value("t", json::object())), h.value("at", int64_t{0})});
    ST_LOG_INFO("library", "loaded: {} liked, {} albums, {} artists, {} playlists", liked_.size(), albums_.size(),
                artists_.size(), playlists_.size());
}

namespace {

// What library.json holds, copied off the UI thread's model for a worker to serialize and write.
struct LibrarySnapshot {
    std::vector<Track> liked;
    std::vector<Album> albums;
    std::vector<Artist> artists;
    std::vector<pledit::LocalPlaylist> playlists;
    std::deque<HistoryItem> history;
};

std::string libraryText(const LibrarySnapshot& s) {
    json j;
    j["version"] = 1;
    json liked = json::array();
    for (const auto& t : s.liked) liked.push_back(toJson(t));
    j["liked"] = std::move(liked);
    json albums = json::array();
    for (const auto& a : s.albums) albums.push_back(toJson(a));
    j["albums"] = std::move(albums);
    json artists = json::array();
    for (const auto& a : s.artists) artists.push_back(toJson(a));
    j["artists"] = std::move(artists);
    json pls = json::array();
    for (const auto& pl : s.playlists) pls.push_back(pledit::toJson(pl));
    j["playlists"] = std::move(pls);
    json hist = json::array();
    for (const auto& h : s.history) hist.push_back({{"t", toJson(h.track)}, {"at", h.playedAt}});
    j["history"] = std::move(hist);
    return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

void writeLibrary(const LibrarySnapshot& s, uint64_t ticket) {
    const auto t0 = std::chrono::steady_clock::now();
    const std::string text = libraryText(s);
    const auto t1 = std::chrono::steady_clock::now();
    const bool ok = safefile::write(libraryFile(), text, {.ticket = ticket});
    const auto ms = [](auto d) { return std::chrono::duration<double, std::milli>(d).count(); };
    ST_LOG_DEBUG("library", "library.json: {} KB, serialized in {:.1f} ms, written in {:.1f} ms{}", text.size() / 1024, ms(t1 - t0),
                 ms(std::chrono::steady_clock::now() - t1), ok ? "" : " (failed)");
}

} // namespace

void Library::saveIfDirty(bool now) {
    if (!dirty_) return;
    dirty_ = false;
    // Copied here (UI thread), serialized and written (flushed to the disk) on a worker: library.json is saved after every
    // song start (the history). 10 000 liked songs, Debug build (userdata_test "timing"): the copy 33 ms, serializing
    // 876 ms, the flushed write 8 ms - 0.12 did the last two here. The exit writes at once; an older worker save never
    // lands after it (the ticket).
    const auto t0 = std::chrono::steady_clock::now();
    auto snap = std::make_shared<LibrarySnapshot>();
    snap->liked = liked_;
    snap->albums = albums_;
    snap->artists = artists_;
    snap->playlists.reserve(playlists_.size());
    for (const auto& p : playlists_) {
        pledit::LocalPlaylist pl;
        pl.meta = p;
        if (auto it = playlistTracks_.find(p.id); it != playlistTracks_.end()) pl.tracks = it->second;
        if (auto it = covers_.find(p.id); it != covers_.end()) pl.cover = it->second;
        snap->playlists.push_back(std::move(pl));
    }
    snap->history = history_;
    const uint64_t ticket = safefile::ticket();
    ST_LOG_DEBUG("library", "library snapshot in {:.2f} ms",
                 std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    if (now) return writeLibrary(*snap, ticket);
    background(Priority::Low, [snap, ticket] { writeLibrary(*snap, ticket); });
}

void Library::touch() {
    dirty_ = true;
    notify();
}

void Library::notify() {
    std::erase_if(listeners_, [](const auto& l) { return l.first.expired(); });
    auto ls = listeners_;   // a listener may subscribe new listeners while we iterate
    for (auto& [owner, fn] : ls)
        if (!owner.expired() && fn) fn();
}

int Library::updateTrackInfo(const Track& t) {
    int changed = 0;
    const auto update = [&](Track& copy) {
        if (copy.id != t.id) return;
        copy.name = t.name;
        copy.artists = t.artists;
        copy.album = t.album;
        copy.trackNumber = t.trackNumber;
        if (t.durationMs > 0) copy.durationMs = t.durationMs;
        ++changed;
    };
    for (auto& x : liked_) update(x);
    for (auto& [id, tracks] : playlistTracks_)
        for (auto& x : tracks) update(x);
    for (auto& h : history_) update(h.track);
    if (changed > 0) {
        for (auto& p : playlists_) refreshPlaylistMeta(p);   // a list's cover mosaic may use the new cover
        touch();
    }
    return changed;
}

bool Library::isLiked(const std::string& trackId) const {
    if (source::loggedIn()) return ctx().session->isLiked(trackId);
    return likedIds_.contains(trackId);
}

bool Library::canLike(const std::string& trackId) const {
    // Radio stations have their own favorites (app/InternetRadio), not Liked Songs; podcast episodes have none.
    return !trackId.empty() && !radio::isStationId(trackId) && !catalog::isPodcastId(trackId) && (!source::loggedIn() || trackId.rfind("spotify:track:", 0) == 0);
}

void Library::setLiked(const Track& t, bool liked) {
    if (t.id.empty() || catalog::isPodcastId(t.id) || isLiked(t.id) == liked) return;
    if (source::loggedIn()) {
        if (!canLike(t.id)) {
            toast(L"Only Spotify songs can be liked", true);
            return;
        }
        // Spotify is the source of truth: update the heart optimistically and mirror the write.
        ctx().session->markLiked(t.id, liked);
        auto* api = &ctx().session->api();
        const std::string id = t.id;
        background(Priority::Low, [api, id, liked] { api->setTracksSaved({id}, liked); });
        toast(liked ? L"Added to Liked Songs" : L"Removed from Liked Songs");
        notify();
        return;
    }
    if (liked) {
        Track copy = t;
        copy.addedAt = nowUnix();
        liked_.insert(liked_.begin(), std::move(copy));
        likedIds_.insert(t.id);
        toast(L"Added to Liked Songs");
    } else {
        std::erase_if(liked_, [&](const Track& x) { return x.id == t.id; });
        likedIds_.erase(t.id);
        toast(L"Removed from Liked Songs");
    }
    touch();
}

int Library::likeAll(const std::vector<Track>& tracks) {
    std::vector<const Track*> fresh;
    std::unordered_set<std::string> seen;
    for (const auto& t : tracks)
        if (canLike(t.id) && !isLiked(t.id) && seen.insert(t.id).second) fresh.push_back(&t);
    if (fresh.empty()) return 0;
    if (source::loggedIn()) {
        std::vector<std::string> ids;
        for (const Track* t : fresh) {
            ctx().session->markLiked(t->id, true);
            ids.push_back(t->id);
        }
        auto* api = &ctx().session->api();
        background(Priority::Low, [api, ids] { api->setTracksSaved(ids, true); });
        notify();
        return static_cast<int>(fresh.size());
    }
    // Newest first: the first of the dropped songs ends up on top.
    for (auto it = fresh.rbegin(); it != fresh.rend(); ++it) {
        Track copy = **it;
        copy.addedAt = nowUnix();
        liked_.insert(liked_.begin(), std::move(copy));
        likedIds_.insert((*it)->id);
    }
    touch();
    return static_cast<int>(fresh.size());
}

bool Library::isSavedAlbum(const std::string& id) const {
    if (source::loggedIn()) return ctx().session->isSavedAlbum(id);
    return std::any_of(albums_.begin(), albums_.end(), [&](const Album& a) { return a.id == id; });
}

void Library::setSavedAlbum(const Album& a, bool saved) {
    if (a.id.empty() || isSavedAlbum(a.id) == saved) return;
    if (source::loggedIn()) {
        if (a.id.rfind("spotify:album:", 0) != 0) {   // never send a MusicBrainz / local id to Spotify
            toast(L"Only Spotify albums can be saved to Your Library", true);
            return;
        }
        ctx().session->markAlbumSaved(a, saved);
        auto* api = &ctx().session->api();
        const std::string id = a.id;
        background(Priority::Low, [api, id, saved] { api->setAlbumsSaved({id}, saved); });
        toast(saved ? L"Album saved to Your Library" : L"Album removed from Your Library");
        notify();
        return;
    }
    if (saved) {
        Album copy = a;
        copy.tracks.clear();   // tracklists come from the (cached) catalog
        albums_.insert(albums_.begin(), std::move(copy));
        toast(L"Album saved to Your Library");
    } else {
        std::erase_if(albums_, [&](const Album& x) { return x.id == a.id; });
        toast(L"Album removed from Your Library");
    }
    touch();
}

int Library::saveAlbums(const std::vector<Album>& albums) {
    std::vector<const Album*> fresh;
    std::unordered_set<std::string> seen;
    for (const auto& a : albums)
        if (!a.id.empty() && !isSavedAlbum(a.id) && seen.insert(a.id).second) fresh.push_back(&a);
    if (fresh.empty()) return 0;
    if (source::loggedIn()) {
        std::vector<std::string> ids;
        for (const Album* a : fresh) {
            if (a->id.rfind("spotify:album:", 0) != 0) continue;
            ctx().session->markAlbumSaved(*a, true);
            ids.push_back(a->id);
        }
        if (ids.empty()) return 0;
        auto* api = &ctx().session->api();
        background(Priority::Low, [api, ids] { api->setAlbumsSaved(ids, true); });
        notify();
        return static_cast<int>(ids.size());
    }
    for (auto it = fresh.rbegin(); it != fresh.rend(); ++it) {
        Album copy = **it;
        copy.tracks.clear();
        albums_.insert(albums_.begin(), std::move(copy));
    }
    touch();
    return static_cast<int>(fresh.size());
}

bool Library::isFollowing(const std::string& id) const {
    if (source::loggedIn()) return ctx().session->isFollowing(id);
    return std::any_of(artists_.begin(), artists_.end(), [&](const Artist& a) { return a.id == id; });
}

void Library::setFollow(const Artist& a, bool follow) {
    if (a.id.empty() || isFollowing(a.id) == follow) return;
    if (source::loggedIn()) {
        if (a.id.rfind("spotify:artist:", 0) != 0) {   // never send a MusicBrainz / local id to Spotify
            toast(L"Only Spotify artists can be followed", true);
            return;
        }
        ctx().session->markArtistFollowed(a, follow);
        auto* api = &ctx().session->api();
        const std::string id = a.id;
        background(Priority::Low, [api, id, follow] { api->setArtistsFollowed({id}, follow); });
        notify();
        return;
    }
    if (follow) {
        Artist copy = a;
        copy.tags.clear();
        artists_.insert(artists_.begin(), std::move(copy));
    } else {
        std::erase_if(artists_, [&](const Artist& x) { return x.id == a.id; });
    }
    touch();
}

int Library::followArtists(const std::vector<Artist>& artists) {
    std::vector<const Artist*> fresh;
    std::unordered_set<std::string> seen;
    for (const auto& a : artists)
        if (!a.id.empty() && !isFollowing(a.id) && seen.insert(a.id).second) fresh.push_back(&a);
    if (fresh.empty()) return 0;
    if (source::loggedIn()) {
        std::vector<std::string> ids;
        for (const Artist* a : fresh) {
            if (a->id.rfind("spotify:artist:", 0) != 0) continue;
            ctx().session->markArtistFollowed(*a, true);
            ids.push_back(a->id);
        }
        if (ids.empty()) return 0;
        auto* api = &ctx().session->api();
        background(Priority::Low, [api, ids] { api->setArtistsFollowed(ids, true); });
        notify();
        return static_cast<int>(ids.size());
    }
    for (auto it = fresh.rbegin(); it != fresh.rend(); ++it) {
        Artist copy = **it;
        copy.tags.clear();
        artists_.insert(artists_.begin(), std::move(copy));
    }
    touch();
    return static_cast<int>(fresh.size());
}

const Playlist* Library::playlist(const std::string& id) const {
    for (const auto& p : playlists_)
        if (p.id == id) return &p;
    return nullptr;
}

const std::vector<Track>* Library::playlistTracks(const std::string& id) const {
    auto it = playlistTracks_.find(id);
    return it == playlistTracks_.end() ? nullptr : &it->second;
}

static std::filesystem::path coverDir() { return paths::appData() / L"playlist-covers"; }

void Library::refreshPlaylistMeta(Playlist& p) {
    const auto& tracks = playlistTracks_[p.id];
    p.totalTracks = static_cast<int>(tracks.size());
    p.images.clear();
    if (auto c = covers_.find(p.id); c != covers_.end()) {   // the user's own picture
        p.images.push_back({local::fileUrl(c->second), 0, 0});
        return;
    }
    for (const auto& t : tracks) {
        if (!t.album.images.empty()) {
            p.images = t.album.images;
            break;
        }
    }
}

std::string Library::createPlaylist(const std::wstring& name) {
    static std::mt19937_64 rng(std::random_device{}());
    char id[40];
    snprintf(id, sizeof id, "local:%016llx", static_cast<unsigned long long>(rng()));
    Playlist p;
    p.id = id;
    p.name = toUtf8(name.empty() ? L"New playlist" : name);
    p.createdAt = nowUnix();
    playlistTracks_[p.id];
    playlists_.insert(playlists_.begin(), p);
    touch();
    return p.id;
}

void Library::renamePlaylist(const std::string& id, const std::wstring& name) {
    for (auto& p : playlists_)
        if (p.id == id) p.name = toUtf8(name);
    touch();
}

void Library::setPlaylistDescription(const std::string& id, const std::wstring& description) {
    for (auto& p : playlists_)
        if (p.id == id) p.description = toUtf8(description);
    touch();
}

bool Library::setPlaylistCover(const std::string& id, const std::vector<uint8_t>* jpeg) {
    auto p = std::find_if(playlists_.begin(), playlists_.end(), [&](const Playlist& x) { return x.id == id; });
    if (p == playlists_.end()) return false;
    std::wstring file;
    if (jpeg) {
        file = pledit::saveCover(coverDir(), id, *jpeg);
        if (file.empty()) {
            ST_LOG_WARN("library", "could not write the cover of playlist {}", id);
            return false;
        }
    }
    if (auto old = covers_.find(id); old != covers_.end()) {
        pledit::deleteCover(coverDir(), old->second);
        covers_.erase(old);
    }
    if (!file.empty()) covers_[id] = file;
    refreshPlaylistMeta(*p);
    touch();
    return true;
}

bool Library::hasCustomCover(const std::string& id) const { return covers_.contains(id); }

void Library::deletePlaylist(const std::string& id) {
    std::erase_if(playlists_, [&](const Playlist& p) { return p.id == id; });
    playlistTracks_.erase(id);
    if (auto c = covers_.find(id); c != covers_.end()) {
        pledit::deleteCover(coverDir(), c->second);
        covers_.erase(c);
    }
    touch();
}

int Library::addToPlaylist(const std::string& id, const std::vector<Track>& tracks) {
    auto it = playlistTracks_.find(id);
    if (it == playlistTracks_.end()) return 0;
    int added = 0;
    std::unordered_set<std::string> have;   // linear for large imports (thousands of songs)
    have.reserve(it->second.size() + tracks.size());
    for (const auto& x : it->second) have.insert(x.id);
    for (const auto& t : tracks) {
        if (t.id.empty() || !have.insert(t.id).second) continue;
        Track copy = t;
        copy.addedAt = nowUnix();
        it->second.push_back(std::move(copy));
        ++added;
    }
    for (auto& p : playlists_)
        if (p.id == id) refreshPlaylistMeta(p);
    touch();
    return added;
}

void Library::removeFromPlaylist(const std::string& id, const std::string& trackId) {
    auto it = playlistTracks_.find(id);
    if (it == playlistTracks_.end()) return;
    std::erase_if(it->second, [&](const Track& t) { return t.id == trackId; });
    for (auto& p : playlists_)
        if (p.id == id) refreshPlaylistMeta(p);
    touch();
}

std::vector<std::pair<int, Track>> Library::removeFromPlaylist(const std::string& id,
                                                              const std::vector<std::string>& trackIds) {
    std::vector<std::pair<int, Track>> removed;
    auto it = playlistTracks_.find(id);
    if (it == playlistTracks_.end() || trackIds.empty()) return removed;
    const std::unordered_set<std::string> gone(trackIds.begin(), trackIds.end());
    std::vector<Track> kept;
    kept.reserve(it->second.size());
    for (size_t i = 0; i < it->second.size(); ++i) {
        if (gone.contains(it->second[i].id)) removed.emplace_back(static_cast<int>(i), std::move(it->second[i]));
        else kept.push_back(std::move(it->second[i]));
    }
    it->second = std::move(kept);
    if (removed.empty()) return removed;
    for (auto& p : playlists_)
        if (p.id == id) refreshPlaylistMeta(p);
    touch();
    return removed;
}

void Library::restoreToPlaylist(const std::string& id, std::vector<std::pair<int, Track>> removed) {
    auto it = playlistTracks_.find(id);
    if (it == playlistTracks_.end() || removed.empty()) return;
    // A song that came back some other way meanwhile stays where it is now (a playlist holds each song once).
    std::unordered_set<std::string> have;
    for (const auto& t : it->second) have.insert(t.id);
    std::erase_if(removed, [&](const auto& r) { return !have.insert(r.second.id).second; });
    pledit::reinsert(it->second, std::move(removed));
    for (auto& p : playlists_)
        if (p.id == id) refreshPlaylistMeta(p);
    touch();
}

bool Library::reorderPlaylist(const std::string& id, const std::vector<std::string>& trackIds) {
    auto it = playlistTracks_.find(id);
    if (it == playlistTracks_.end() || trackIds.size() != it->second.size()) return false;
    std::unordered_map<std::string, size_t> at;
    for (size_t i = 0; i < it->second.size(); ++i) at.emplace(it->second[i].id, i);
    std::vector<Track> next;
    next.reserve(trackIds.size());
    std::vector<char> used(it->second.size(), 0);
    for (const auto& tid : trackIds) {
        const auto f = at.find(tid);
        if (f == at.end() || used[f->second]) return false;
        used[f->second] = 1;
        next.push_back(it->second[f->second]);
    }
    it->second = std::move(next);
    for (auto& p : playlists_)
        if (p.id == id) refreshPlaylistMeta(p);   // the artwork comes from the first songs
    touch();
    return true;
}

void Library::recordPlay(const Track& t) {
    if (t.name.empty()) return;
    if (!history_.empty() && history_.front().track.id == t.id) {
        history_.front().playedAt = nowUnix();   // repeat-one: one entry
    } else {
        history_.push_front({t, nowUnix()});
        if (history_.size() > 300) history_.pop_back();
    }
    dirty_ = true;   // no notify: history shouldn't rebuild visible pages
}

std::vector<ArtistRef> Library::topArtists(size_t n) const {
    std::unordered_map<std::string, std::pair<int, ArtistRef>> counts;
    for (const auto& h : history_) {
        if (h.track.artists.empty() || h.track.artists[0].id.empty()) continue;
        auto& e = counts[h.track.artists[0].id];
        e.first++;
        e.second = h.track.artists[0];
    }
    std::vector<std::pair<int, ArtistRef>> v;
    for (auto& [_, e] : counts) v.push_back(e);
    std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<ArtistRef> out;
    for (size_t i = 0; i < v.size() && i < n; ++i) out.push_back(v[i].second);
    return out;
}

std::vector<AlbumRef> Library::recentAlbums(size_t n) const {
    std::vector<AlbumRef> out;
    std::unordered_set<std::string> seen;
    for (const auto& h : history_) {
        const auto& al = h.track.album;
        if (al.id.empty() || !seen.insert(al.id).second) continue;
        AlbumRef ref = al;
        if (ref.images.empty()) ref.images = coverArt(al.id);
        out.push_back(std::move(ref));
        if (out.size() >= n) break;
    }
    return out;
}

// ===================================================================================================
// Menus & dialogs

namespace {
// Tray notifications for toasts nobody could see: at most one per kBalloonGapMs, repeats of the same text within
// kBalloonRepeatMs dropped; what a burst swallows is summarised as "+N bildirim daha" on the next one.
constexpr int64_t kBalloonGapMs = 10000, kBalloonRepeatMs = 60000;
struct BalloonGate {
    int64_t lastAt = -1000000;
    std::wstring lastText;
    int swallowed = 0;
} g_balloon;

void trayNotify(const std::wstring& message, bool error) {
    auto& c = ctx();
    if (!c.trayBalloon) return;
    const int64_t now = steadyMs();
    if (message == g_balloon.lastText && now - g_balloon.lastAt < kBalloonRepeatMs) return;
    if (now - g_balloon.lastAt < kBalloonGapMs) {
        ++g_balloon.swallowed;
        return;
    }
    std::wstring text = message;
    if (g_balloon.swallowed > 0) text += L"\n" + i18n::plural(L"+{} more notification", L"+{} more notifications", g_balloon.swallowed);
    ST_LOG_INFO("toast", "tray notification ({}{} swallowed)", error ? "error, " : "", g_balloon.swallowed);
    g_balloon = {now, message, 0};
    c.trayBalloon(error ? L"AeroTube · something went wrong" : L"AeroTube", text, error);
}
} // namespace

void toast(const std::wstring& message, bool error, bool important) {
    auto& c = ctx();
    ui::Window* main = c.window;
    // The main window is on screen (or the app is still starting / shutting down: no routing hooks): unchanged.
    if (!main || main->isShown() || (!c.miniToast && !c.trayBalloon)) {
        ui::Toasts::show(main, message, error ? ui::ToastKind::Error : ui::ToastKind::Info);
        return;
    }
    try {
        // Mini player open (it replaces the main window): its own compact toast.
        if (c.miniToast && c.miniToast(message, error)) return;
        // No window of ours visible (tray / minimized): only what the user must know.
        if (error || important) trayNotify(message, error);
    } catch (const std::exception& e) {
        ST_LOG_WARN("toast", "routing failed: {}", e.what());
    }
}

void clearQueueWithUndo() {
    auto* p = ctx().player;
    if (!p) return;
    const std::vector<int> order = p->order();
    const int pos = p->currentOrderIndex();
    const uint64_t gen = p->queueGeneration();
    p->clearQueue();
    if (p->order().size() >= order.size()) return;   // nothing to clear, or refused (a listen-together guest)
    ui::Toasts::show(ctx().window, L"Queue cleared", ui::ToastKind::Info, L"Put back", [order, pos, gen] {
        auto* pl = ctx().player;
        if (!pl || pl->queueGeneration() != gen || !pl->restoreOrder(order, pos))
            toast(L"The queue has changed, couldn't undo", true);
    });
}

namespace {
// ui::Window sets the DWM frame attributes once at creation. When it offers applyTheme() (integration snippet),
// that is used; until then the same attributes are set here directly.
template <class W>
void applyFrame(W& w) {
    if constexpr (requires { w.applyTheme(); }) {
        w.applyTheme();
    } else {
#ifdef _WIN32
        const HWND h = w.hwnd();
        if (!h) return;
        const BOOL dark = gfx::Theme::get().isLight() ? FALSE : TRUE;
        DwmSetWindowAttribute(h, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
        const auto bg = gfx::colors().bgBase;
        const COLORREF border = RGB(static_cast<int>(bg.r * 255), static_cast<int>(bg.g * 255), static_cast<int>(bg.b * 255));
        DwmSetWindowAttribute(h, DWMWA_BORDER_COLOR, &border, sizeof border);
        DwmSetWindowAttribute(h, DWMWA_CAPTION_COLOR, &border, sizeof border);
#endif
    }
    w.scheduleLayout();
    w.invalidate();
}
} // namespace

void applyWindowTheme(ui::Window* window) {
    if (window) applyFrame(*window);
}

ThemeMode themeMode() { return ctx().themeOverride.value_or(Settings::get().theme); }

void setThemeMode(ThemeMode mode) {
    auto& c = ctx();
    c.themeOverride.reset();
    auto& s = Settings::get();
    if (s.theme != mode) {
        s.theme = mode;
        s.markDirty();
    }
    if (c.applyTheme) c.applyTheme();
}

void copyText(const std::wstring& s) {
#ifndef _WIN32
    ui::clipboard::setText(ctx().window, s);
#else
    HWND hwnd = ctx().window ? ctx().window->hwnd() : nullptr;
    if (!OpenClipboard(hwnd)) return;
    EmptyClipboard();
    const size_t bytes = (s.size() + 1) * sizeof(wchar_t);
    if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
        memcpy(GlobalLock(h), s.c_str(), bytes);
        GlobalUnlock(h);
        SetClipboardData(CF_UNICODETEXT, h);
    }
    CloseClipboard();
#endif
}

static std::wstring trimmed(std::wstring s) {
    const auto ws = [](wchar_t c) { return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n'; };
    while (!s.empty() && ws(s.back())) s.pop_back();
    size_t i = 0;
    while (i < s.size() && ws(s[i])) ++i;
    return s.substr(i);
}

static spotify::Session* spotifySession() {
    return source::loggedIn() && ctx().session ? ctx().session : nullptr;
}

std::vector<std::string> spotifyTrackUris(const std::vector<Track>& tracks) {
    std::vector<std::string> out;
    for (const auto& t : tracks)
        if (t.id.rfind("spotify:track:", 0) == 0) out.push_back(t.id);
    return out;
}

bool isEditableSpotifyPlaylist(const std::string& id) {
    auto* s = spotifySession();
    if (!s || id.rfind("spotify:playlist:", 0) != 0) return false;
    const Playlist* p = s->findPlaylist(id);
    return p && p->editable;
}

// Leave a playlist's page once the playlist is gone.
static void leavePlaylistPage(const std::string& id) {
    auto* r = ctx().router;
    if (!r) return;
    Route cur = r->current();
    if (auto hash = cur.id.find('#'); hash != std::string::npos) cur.id.resize(hash);
    if (cur.kind == RouteKind::Playlist && cur.id == id) r->navigate({RouteKind::Library}, true);
}

// Appended (after a space) to a playlist toast when local files / MusicBrainz rows were left out of a Spotify list.
static std::wstring skippedNote(size_t skipped) {
    return i18n::plural(L"({} song not on Spotify was skipped)", L"({} songs not on Spotify were skipped)", static_cast<long long>(skipped));
}

void promptNewPlaylist(std::function<void(const std::string&)> created, std::vector<Track> tracks) {
    const bool sp = spotifySession() != nullptr;
    if (!sp && !tier::unlocked() && ctx().library.playlists().size() >= tier::kDemoPlaylistLimit) {
        tier::requireUnlocked(L"Unlimited custom playlists (Demo Free limit: 3)");
        return;
    }
    // Logged in, playlists live on Spotify: songs that are not on Spotify (local files, MusicBrainz rows) cannot go
    // there, so don't create an empty playlist for them.
    if (sp && !tracks.empty() && spotifyTrackUris(tracks).empty()) {
        toast(L"These songs aren't on Spotify, so they can't be saved to a Spotify playlist", true);
        return;
    }
    auto* d = ui::Dialog::open(ctx().window, L"New playlist",
                               sp ? L"It'll be created in your Spotify account. You can rename it later."
                                  : L"Give it a name. You can change it later.");
    if (!d) return;
    auto* box = d->body()->add<ui::TextBox>(ui::TextBox::Look::Field, L"Playlist name");
    auto submit = [box, created, tracks] {
        std::wstring name = trimmed(box->text());
        if (name.empty()) name = L"New playlist";
        if (auto* s = spotifySession()) {
            const auto uris = spotifyTrackUris(tracks);
            const size_t skipped = tracks.size() - uris.size();
            s->createPlaylist(toUtf8(name), uris, [created, n = uris.size(), skipped](const std::string& uri, int added) {
                if (uri.empty()) {
                    toast(L"Couldn't create the playlist", true);
                    return;
                }
                // The playlist exists even if adding the songs failed: say so instead of claiming they were added.
                const bool addFailed = n > 0 && added == 0;
                std::wstring msg = addFailed   ? L"Playlist created, but the songs couldn't be added"
                                   : added > 0 ? i18n::plural(L"Playlist created with {} song", L"Playlist created with {} songs", added)
                                               : L"Playlist created";
                if (skipped > 0) msg += L" " + skippedNote(skipped);
                toast(msg, addFailed);
                if (created) created(uri);
            });
            return;
        }
        const std::string id = ctx().library.createPlaylist(name);
        if (!tracks.empty()) ctx().library.addToPlaylist(id, tracks);
        toast(L"Playlist created");
        if (created) created(id);
    };
    box->onSubmit = [d, submit](const std::wstring&) {
        submit();
        d->close();
    };
    d->addButton(L"Cancel", ui::ButtonKind::Ghost, {});
    d->addButton(L"Create", ui::ButtonKind::Primary, submit);
    box->focus();
}

void promptRenamePlaylist(const std::string& id, const std::wstring& currentName) {
    auto* d = ui::Dialog::open(ctx().window, L"Rename");
    if (!d) return;
    auto* box = d->body()->add<ui::TextBox>(ui::TextBox::Look::Field, L"Playlist name");
    box->setText(currentName);
    box->selectAll();
    auto apply = [box, id, currentName] {
        const std::wstring name = trimmed(box->text());
        if (name.empty() || name == currentName) return;
        if (source::isSpotifyId(id)) {
            auto* s = spotifySession();
            if (!s) {
                toast(L"Not connected to Spotify", true);
                return;
            }
            s->renamePlaylist(id, toUtf8(name), [](bool ok) {
                toast(ok ? L"Playlist renamed" : L"Couldn't rename the playlist",
                      !ok);
            });
            return;
        }
        ctx().library.renamePlaylist(id, name);
    };
    box->onSubmit = [d, apply](const std::wstring&) {
        apply();
        d->close();
    };
    d->addButton(L"Cancel", ui::ButtonKind::Ghost, {});
    d->addButton(L"Save", ui::ButtonKind::Primary, apply);
    box->focus();
}

void confirmDeletePlaylist(const std::string& id, const std::wstring& name) {
    if (source::isSpotifyId(id)) {
        auto* s = spotifySession();
        if (!s) return;
        const Playlist* p = s->findPlaylist(id);
        const bool owned = p && p->owned;
        ui::Dialog::confirm(
            ctx().window, owned ? L"Delete playlist?" : L"Remove from Your Library?",
            i18n::format(owned ? L"\"{}\" will be deleted from your Spotify account."
                               : L"\"{}\" will no longer appear in Your Library.",
                         {name}),
            owned ? L"Delete" : L"Remove",
            [id, owned] {
                if (auto* ss = spotifySession())
                    ss->deletePlaylist(id, [id, owned](bool ok) {
                        if (!ok) {
                            toast(owned ? L"Couldn't delete the playlist" : L"Couldn't remove from Your Library", true);
                            return;
                        }
                        toast(owned ? L"Playlist deleted" : L"Removed from Your Library");
                        leavePlaylistPage(id);
                    });
            },
            true);
        return;
    }
    ui::Dialog::confirm(ctx().window, L"Delete playlist?",
                        i18n::format(L"\"{}\" will be permanently deleted.", {name}), L"Delete",
                        [id] {
                            ctx().library.deletePlaylist(id);
                            leavePlaylistPage(id);
                        },
                        true);
}

// "Çalma listesine ekle": a new playlist, then the playlists the songs can go into (the track menu's submenu and the
// menu of its own). All of them: a long menu scrolls, and opened as filterable (MenuItem::filterable, Menu::open's
// last argument) it gets a filter field; "Yeni çalma listesi…" stays while filtering.
std::vector<ui::MenuItem> addToPlaylistItems(const std::vector<Track>& tracks) {
    std::vector<ui::MenuItem> items;
    items.push_back({L"New playlist…", "plus", L"", [tracks] { promptNewPlaylist({}, tracks); }});
    items.back().pinned = true;
    if (auto* s = spotifySession()) {
        // The user's Spotify playlists they can add to (owned or collaborative), in library order.
        const auto uris = spotifyTrackUris(tracks);
        const auto editable = s->editablePlaylists();
        if (!editable.empty()) items.push_back(ui::MenuItem::sep());
        for (size_t i = 0; i < editable.size(); ++i) {
            const std::string id = editable[i].id;
            items.push_back({toWide(editable[i].name), "playlist", L"", [tracks, id] { addToPlaylistWithToast(id, tracks); }});
        }
        return items;
    }
    if (!ctx().library.playlists().empty()) items.push_back(ui::MenuItem::sep());
    for (const auto& p : ctx().library.playlists()) {
        const std::string id = p.id;
        items.push_back({toWide(p.name), "playlist", L"", [tracks, id] { addToPlaylistWithToast(id, tracks); }});
    }
    return items;
}

void showAddToPlaylistMenu(const std::vector<Track>& tracks, gfx::Point windowPos) {
    ui::Menu::open(ctx().window, windowPos, addToPlaylistItems(tracks), true);
}

void addToPlaylistWithToast(const std::string& id, const std::vector<Track>& tracks) {
    if (auto* ss = spotifySession()) {
        const Playlist* p = ss->findPlaylist(id);
        if (!p) return;
        const std::wstring name = toWide(p->name);
        const auto uris = spotifyTrackUris(tracks);
        if (uris.empty()) {
            toast(L"Only Spotify songs can be added", true);
            return;
        }
        const size_t skipped = tracks.size() - uris.size();   // local files / MusicBrainz rows never go to Spotify
        ss->addToPlaylist(id, uris, [name, skipped](bool ok) {
            std::wstring msg = i18n::format(ok ? L"Added to \"{}\"" : L"Couldn't add to \"{}\"", {name});
            if (ok && skipped > 0) msg += L" " + skippedNote(skipped);
            toast(msg, !ok);
        });
        return;
    }
    const Playlist* p = ctx().library.playlist(id);
    if (!p) return;
    const std::wstring name = toWide(p->name);
    const int n = ctx().library.addToPlaylist(id, tracks);
    toast(n > 0 ? i18n::format(L"Added to \"{}\"", {name}) : L"Already in this playlist");
}

// ---- Sleep timer ----------------------------------------------------------------------------------

int64_t steadyMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Re-sync the player chrome (player bar button state) through the player's change hook.
static void syncPlayerChrome() {
    if (auto* p = ctx().player; p && p->onChanged) p->onChanged();
}

void setSleepTimer(int minutes) {
    auto& c = ctx();
    c.sleepAtTrackEnd = false;
    c.sleepDeadlineMs = minutes > 0 ? steadyMs() + static_cast<int64_t>(minutes) * 60'000 : 0;
    if (minutes > 0) toast(i18n::plural(L"Sleep timer: stopping in {} minute", L"Sleep timer: stopping in {} minutes", minutes));
    else toast(L"Sleep timer turned off");
    syncPlayerChrome();
}

void setSleepAtTrackEnd() {
    auto& c = ctx();
    c.sleepDeadlineMs = 0;
    c.sleepAtTrackEnd = true;
    // A book's section (app/AudiobooksPage) is a section, not a track: the same timer, in the book's words.
    toast(playingAudiobook() ? L"Sleep timer: stopping after this section" : L"Sleep timer: stopping after this track");
    syncPlayerChrome();
}

bool sleepTimerActive() { return ctx().sleepDeadlineMs > 0 || ctx().sleepAtTrackEnd; }

std::wstring sleepTimerLabel() {
    const auto& c = ctx();
    if (c.sleepAtTrackEnd) return playingAudiobook() ? L"End of section" : L"End of track";
    if (c.sleepDeadlineMs <= 0) return L"";
    const int64_t left = std::max<int64_t>(0, c.sleepDeadlineMs - steadyMs());
    return i18n::plural(L"{} min left", L"{} min left", (left + 59'999) / 60'000);
}

void showSleepTimerMenu(gfx::Point windowPos) {
    std::vector<ui::MenuItem> items;
    const auto& c = ctx();
    for (int m : {15, 30, 45, 60, 90}) {
        ui::MenuItem it{m == 60   ? i18n::plural(L"{} hour", L"{} hours", 1)
                        : m == 90 ? std::wstring(L"1.5 hours")
                                  : i18n::plural(L"{} minute", L"{} minutes", m),
                        "clock", L"", [m] { setSleepTimer(m); }};
        items.push_back(std::move(it));
    }
    // A live station never ends: no "when this track ends" (unless it is already set, so it can be seen and changed).
    if (!(c.player && c.player->isLive()) || c.sleepAtTrackEnd) {
        const bool book = playingAudiobook();
        ui::MenuItem end{book ? L"End of section" : L"End of track", book ? "book" : "music-note", L"", [] { setSleepAtTrackEnd(); }};
        end.checked = c.sleepAtTrackEnd;
        items.push_back(std::move(end));
    }
    if (sleepTimerActive()) {
        items.push_back(ui::MenuItem::sep());
        // "Kapat (23 dk kaldı)": turns the running timer off.
        items.push_back({i18n::format(L"Turn off ({})", {sleepTimerLabel()}), "close", L"", [] { setSleepTimer(0); }});
    }
    ui::Menu::open(ctx().window, windowPos, std::move(items));
}

// "Klasöre indir": a new download folder, then the existing ones.
static std::vector<ui::MenuItem> downloadFolderItems(const std::vector<Track>& tracks) {
    std::vector<ui::MenuItem> items;
    items.push_back({L"New folder…", "plus", L"", [tracks] {
                         auto* d = ui::Dialog::open(ctx().window, L"New folder",
                                                    L"Give it a name to group your downloads.");
                         if (!d) return;
                         auto* box = d->body()->add<ui::TextBox>(ui::TextBox::Look::Field, L"Folder name");
                         auto submit = [box, tracks] {
                             const std::string id = ctx().downloads.createCollection(box->text());
                             ctx().downloads.addToCollection(id, tracks);
                             toast(L"Downloading to folder");
                         };
                         box->onSubmit = [d, submit](const std::wstring&) { submit(); d->close(); };
                         d->addButton(L"Cancel", ui::ButtonKind::Ghost, {});
                         d->addButton(L"Create", ui::ButtonKind::Primary, submit);
                         box->focus();
                     }});
    if (!ctx().downloads.collections().empty()) items.push_back(ui::MenuItem::sep());
    for (const auto& c : ctx().downloads.collections()) {
        const std::string id = c.id;
        const std::wstring name = toWide(c.name);
        items.push_back({name, "folder", L"", [tracks, id, name] {
                             ctx().downloads.addToCollection(id, tracks);
                             toast(i18n::format(L"Downloading to \"{}\"", {name}));
                         }});
    }
    return items;
}

void showDownloadFolderMenu(const std::vector<Track>& tracks, gfx::Point windowPos) {
    ui::Menu::open(ctx().window, windowPos, downloadFolderItems(tracks));
}

void showTrackMenu(const std::vector<Track>& picked, gfx::Point windowPos, const std::string& playlistId,
                   const std::string& recommendKey, std::function<void(const std::vector<Track>&)> removeRows) {
    if (picked.empty()) return;
    // Internet radio stations and podcast episodes are no songs: nothing to download here, match on YouTube, like,
    // block or add to a playlist. A station or an episode gets its own menu; in a mixed selection they are left out.
    std::vector<Track> tracks;
    for (const auto& t : picked)
        if (!radio::isStationId(t.id) && !catalog::isPodcastId(t.id)) tracks.push_back(t);
    if (tracks.empty()) {
        if (picked.size() == 1 && catalog::isPodcastId(picked.front().id)) showEpisodeMenu(picked.front(), windowPos);
        else if (picked.size() == 1) showStationMenu(picked.front(), windowPos);
        return;
    }
    // Smart shuffle / "Geliştir": a recommendation can go into the list it was recommended for, or the suggestions can
    // stop. Whatever the menu does below with the songs makes them the user's own (no badge).
    const Track recommendation = tracks.front();
    const bool recommended = tracks.size() == 1 && recommendation.recommended;
    std::vector<Track> ownRows;   // "Bu çalma listesinden kaldır": the list's own rows only
    for (auto& t : tracks) {
        if (!t.recommended) ownRows.push_back(t);
        t.recommended = false;
    }
    const Track track = tracks.front();
    const bool many = tracks.size() > 1;
    std::vector<ui::MenuItem> items;
    // Öğrenen öneriler: why the app picked this song (app/Taste).
    if (!many)
        if (std::wstring why = taste::reasonText(track.id); !why.empty()) {
            ui::MenuItem m{std::move(why), "sparkle", L"", {}};
            m.enabled = false;
            m.tooltip = L"Learning recommendations picked this song for this reason";
            items.push_back(std::move(m));
            if (!recommended) items.push_back(ui::MenuItem::sep());
        }
    if (recommended) {
        if (smartshuffle::canAdd(recommendKey, recommendation))
            items.push_back({L"Add this recommendation to the list", "plus", L"",
                             [recommendKey, recommendation] { smartshuffle::add(recommendKey, recommendation); }});
        items.push_back({L"Don't recommend this song", "minus", L"",
                         [recommendKey, recommendation] { smartshuffle::hide(recommendKey, recommendation); }});
        items.push_back({L"Don't show recommendations", "close", L"", [recommendKey] { smartshuffle::stop(recommendKey); }});
        items.push_back(ui::MenuItem::sep());
    }
    if (auto sample = preview::menuItem(tracks, windowPos)) items.push_back(std::move(*sample));   // song preview
    items.push_back({L"Play next", "queue", L"", [tracks] {
                         for (auto it = tracks.rbegin(); it != tracks.rend(); ++it) ctx().player->playNext(*it);
                         toast(L"Playing next");
                     }});
    items.push_back({L"Add to queue", "plus", L"", [tracks] {
                         ctx().player->enqueue(tracks);
                         toast(L"Added to queue");
                     }});
    {
        ui::MenuItem add{L"Add to playlist…", "playlist", L"", {}};
        add.submenu = [tracks] { return addToPlaylistItems(tracks); };
        add.filterable = true;
        items.push_back(std::move(add));
    }
    items.push_back(ui::MenuItem::sep());
    // Local files (Yerel dosyalar) are already on disk: no download / YouTube source; one of them opens its folder.
    const auto isLocal = [](const Track& t) { return t.id.rfind("local:", 0) == 0; };
    std::vector<Track> downloadable;
    for (const auto& t : tracks)
        if (!isLocal(t)) downloadable.push_back(t);
    bool fileGroup = false;
    if (!many && isLocal(track)) {
        const std::wstring path = LocalLibrary::get().pathFor(track.id);
        if (!path.empty()) {
            items.push_back({L"Open file location", "folder", L"", [path] {
                                 sysopen::reveal(path);
                             }});
            fileGroup = true;
        }
    }
    // The files' tags (Yerel dosyalar, dropped files, downloads: app/TagEditor).
    if (auto edit = tagedit::menuItem(tracks)) {
        items.push_back(std::move(*edit));
        fileGroup = true;
    }
    if (fileGroup) items.push_back(ui::MenuItem::sep());
    // Download (MP3).
    if (!downloadable.empty()) {
        const bool downloaded = !many && ctx().downloads.isDownloaded(track.id);
        const bool downloading = !many && ctx().downloads.isActive(track.id);
        items.push_back({downloaded    ? L"Downloaded — show file"
                         : downloading ? L"Downloading…"
                         : many        ? L"Download selected"
                                       : L"Download",
                         downloaded ? "downloaded" : "download", L"", [downloadable, downloaded] {
                             if (downloaded) {
                                 if (const auto* it = ctx().downloads.item(downloadable.front().id); it && !it->filePath.empty()) {
                                     sysopen::reveal(toWide(it->filePath));
                                 }
                                 return;
                             }
                             if (!tier::requireUnlocked(L"Offline Downloads")) return;
                             ctx().downloads.enqueue(downloadable);
                             toast(downloadable.size() > 1 ? L"Added to downloads" : L"Downloading…");
                         }});
        ui::MenuItem folder{L"Download to folder…", "folder", L"", {}};
        folder.submenu = [downloadable] { return downloadFolderItems(downloadable); };
        if (!tier::unlocked()) {
            folder.submenu = {};
            folder.action = [] { tier::requireUnlocked(L"Offline Downloads"); };
        }
        items.push_back(std::move(folder));
        // Delete the download; take songs out of (or back into) the synced collections that keep them offline.
        for (auto& it : sync::trackMenuItems(downloadable)) items.push_back(std::move(it));
        // Maksimum: whether these songs have YouTube Premium's audio (app/MaxCheck).
        if (auto max = maxcheck::tracksMenuItem(downloadable)) items.push_back(std::move(*max));
        items.push_back(ui::MenuItem::sep());
    }
    if (!many) {
        if (ctx().library.canLike(track.id)) {
            const bool liked = ctx().library.isLiked(track.id);
            // The playing song: its "like" key does the same (Ctrl+L by default).
            const Track* playing = ctx().player ? ctx().player->current() : nullptr;
            const std::wstring hint = playing && playing->id == track.id ? commands::shortcutHint("like") : std::wstring();
            items.push_back({liked ? L"Remove from Liked Songs" : L"Add to Liked Songs",
                             liked ? "heart-filled" : "heart", hint, [track] { ctx().library.toggleLiked(track); }});
        }
        if (!track.album.id.empty())
            items.push_back({L"Go to album", "album", L"", [track] { ctx().router->navigate({RouteKind::Album, track.album.id}); }});
        if (!track.artists.empty() && !track.artists[0].id.empty())
            items.push_back({L"Go to artist", "artist", L"",
                             [track] { ctx().router->navigate({RouteKind::Artist, track.artists[0].id}); }});
        // The song radio: Spotify tracks, YouTube videos / YouTube Music songs (a local file / MusicBrainz recording
        // has no seed).
        if (radioAvailable() && (track.id.rfind("spotify:track:", 0) == 0 || ytm::isTrackId(track.id)) && !radioSeed(track.id).empty())
            items.push_back({L"Song radio", "wifi", L"", [track] { startRadio(track.id, toWide(track.name)); }});
        // The radio builder (app/Stations) with this song as its first pick.
        if (stations::canSeed(track))
            items.push_back({L"Build a radio with this…", "radio", L"", [track] { stations::openBuilder({}, stations::seedOf(track)); }});
        // Who made it (app/CreditsUi): performers, writers, producers and the label.
        if (auto credits = creditsMenuItem(track)) items.push_back(std::move(*credits));
        if (auto info = songInfoMenuItem(track)) items.push_back(std::move(*info));
        items.push_back(ui::MenuItem::sep());
        if (!isLocal(track))
            items.push_back({L"Change YouTube source", "swap-match", L"", [track] {
                                 if (ctx().showMatchPicker) ctx().showMatchPicker(track);
                             }});
        if ((!track.id.empty() && track.id.find(':') == std::string::npos) || (ytm::isTrackId(track.id) && source::ytmMode()))
            items.push_back({source::copyLinkLabel(track.id), "link", L"", [track] {
                                 copyText(source::webLink("track", track.id));
                                 toast(L"Link copied");
                             }});
        // Kara liste: the song, and its artist (several credited artists: a second menu, one checkable row each).
        items.push_back(ui::MenuItem::sep());
        // "30 gün ertele" (app/Snooze): left out of automatic playback for a while; again on a snoozed song: undo.
        if (const int64_t until = snooze::snoozedUntil(track); until > 0) {
            ui::MenuItem un{L"Unsnooze", "clock", L"", [track] {
                                snooze::unsnooze(track);
                                toast(L"Snooze removed");
                            }};
            un.tooltip = i18n::plural(L"Ends by itself in {} day", L"Ends by itself in {} days", snooze::daysLeft(until, snooze::now()));
            items.push_back(std::move(un));
        } else if (!track.name.empty()) {
            ui::MenuItem sn{L"Snooze for 30 days", "clock", L"", [track] {
                                snooze::snooze(track);
                                toast(L"Snoozed for 30 days: it won't play by itself until then");
                            }};
            sn.tooltip = L"Lists, shuffle, radio and autoplay skip this song for 30 days; picking it still plays it.";
            items.push_back(std::move(sn));
        }
        const bool trackBlocked = blacklist::trackMatches(track);
        items.push_back({trackBlocked ? L"Unblock" : L"Block this song", trackBlocked ? "check" : "error", L"",
                         [track, trackBlocked] {
                             blacklist::setTrackBlocked(track, !trackBlocked);
                             toast(trackBlocked ? L"Song unblocked"
                                                : L"Song blocked. It won't play automatically anymore.");
                         }});
        std::vector<ArtistRef> credits;
        for (const auto& a : track.artists)
            if (!a.name.empty()) credits.push_back(a);
        auto toggleArtist = [](const ArtistRef& a, bool blocked) {
            blacklist::setArtistBlocked(a.id, a.name, !blocked);
            const std::wstring name = toWide(a.name);
            toast(i18n::format(blocked ? L"Unblocked \"{}\""
                                       : L"Blocked \"{}\". Their songs won't play automatically anymore.",
                               {name}));
        };
        if (credits.size() == 1) {
            const bool blocked = blacklist::artistMatches(credits[0]);
            items.push_back({blocked ? L"Unblock artist" : L"Block artist",
                             blocked ? "check" : "error", L"",
                             [a = credits[0], blocked, toggleArtist] { toggleArtist(a, blocked); }});
        } else if (credits.size() > 1) {
            ui::MenuItem block{L"Block artist…", "error", L"", {}};
            block.submenu = [credits, toggleArtist] {
                std::vector<ui::MenuItem> artists;
                for (const auto& a : credits) {
                    const bool blocked = blacklist::artistMatches(a);
                    ui::MenuItem it{toWide(a.name), "artist", L"", [a, blocked, toggleArtist] { toggleArtist(a, blocked); }};
                    it.checked = blocked;   // checked = blocked; picking it toggles
                    artists.push_back(std::move(it));
                }
                return artists;
            };
            items.push_back(std::move(block));
        }
        // İçerik filtreleri: "Yapay zekâ değil" / "Yapay zekâ olarak işaretle" (while the AI filter is on).
        filters::addAiMenuItems(items, credits);
    }
    if (!playlistId.empty() && !ownRows.empty()) {
        items.push_back(ui::MenuItem::sep());
        ui::MenuItem rm{ownRows.size() > 1 ? L"Remove selected from playlist" : L"Remove from this playlist",
                        "trash", L"", [tracks = ownRows, playlistId, removeRows] {
                            if (removeRows) {   // the open list removes them (with undo)
                                removeRows(tracks);
                                return;
                            }
                            if (source::isSpotifyId(playlistId)) {
                                // Spotify removes playlist ROWS (uids), so a duplicate elsewhere in the list stays.
                                std::vector<std::string> uids;
                                for (const auto& t : tracks)
                                    if (!t.uid.empty()) uids.push_back(t.uid);
                                auto* s = spotifySession();
                                if (!s || uids.empty()) {
                                    toast(L"Couldn't remove from the playlist", true);
                                    return;
                                }
                                s->removeFromPlaylist(playlistId, std::move(uids), [](bool ok) {
                                    toast(ok ? L"Removed from playlist"
                                             : L"Couldn't remove from the playlist",
                                          !ok);
                                });
                                return;
                            }
                            for (const auto& t : tracks) ctx().library.removeFromPlaylist(playlistId, t.id);
                            toast(L"Removed from playlist");
                        }};
        rm.destructive = true;
        items.push_back(std::move(rm));
    }
    ui::Menu::open(ctx().window, windowPos, std::move(items));
}

// ===================================================================================================
// Formatting

std::wstring greeting() {
#ifdef _LIBCPP_VERSION
    // libc++ (macOS, Android) has no time zone database (current_zone): the C library's local time.
    const std::time_t secs = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm local{};
    localtime_r(&secs, &local);
    const int h = local.tm_hour;
#else
    const auto now = std::chrono::current_zone()->to_local(std::chrono::system_clock::now());
    const auto h = std::chrono::hh_mm_ss(now - std::chrono::floor<std::chrono::days>(now)).hours().count();
#endif
    // Home's two-line headline, one text each so the whole sentence is translated; the page draws the line before
    // the "\n" in bold and the rest light.
    if (h >= 5 && h < 12) return L"Good morning,\nwhat should we play?";
    if (h >= 12 && h < 18) return L"Good afternoon,\nwhat should we play?";
    if (h >= 18 && h < 23) return L"Good evening,\nwhat should we play?";
    return L"Up late?\nWhat should we play?";
}

// "27 EYL" / "27 SEP" / "27 СЕН": the UI language's month abbreviation from Windows, upper-cased like the mono
// labels. Where the abbreviation is only a number (ja / ko: "9") the full name reads better ("9月").
std::wstring trDate(int64_t unixSeconds, bool withYear) {
    const std::time_t t = static_cast<std::time_t>(unixSeconds);
    std::tm tm{};
    localtime_s(&tm, &t);
    // Day / month order and the month form come from Windows' month-day picture of the UI locale ("d MMMM" tr,
    // "MMMM d" en, "d. MMMM" de, "M月d日" ja) with an abbreviated month: "28 EYL", "SEP 28", "9月28日".
    std::wstring pat = i18n::monthDayPattern();
    if (const auto m = pat.find(L"MMMM"); m != std::wstring::npos) pat.erase(m, 1);
    if (withYear) {
        const bool cjk = pat.find(L'\u6708') != std::wstring::npos || pat.find(L'\uC6D4') != std::wstring::npos;   // 月 / 월
        const bool en = std::string_view(i18n::code()) == "en";
        pat = cjk ? (pat.find(L'\uC6D4') != std::wstring::npos ? L"yyyy'\uB144' " : L"yyyy'\u5E74'") + pat
                  : pat + (en ? L", yyyy" : L" yyyy");
    }
    const std::wstring out = i18n::formatDate(pat, tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
    if (out.empty()) return std::to_wstring(tm.tm_mday);
    return toUpperTr(out);
}

std::wstring speedLabel(float speed) {
    wchar_t b[16];
    const float r = std::round(speed * 100.f) / 100.f;
    swprintf(b, 16, r == std::floor(r) ? L"%.0f" : (r * 10.f == std::floor(r * 10.f) ? L"%.1f" : L"%.2f"), r);
    std::wstring s = b;
    std::replace(s.begin(), s.end(), L'.', i18n::decimalSeparator());
    return s + L"\u00D7";
}

const std::vector<float>& speedSteps() {
    static const std::vector<float> steps{0.5f, 0.75f, 1.f, 1.25f, 1.5f, 1.75f, 2.f, 2.5f, 3.f};
    return steps;
}

float speedStep(float speed, int direction) {
    const auto& steps = speedSteps();
    if (direction > 0) {
        for (float s : steps)
            if (s > speed + 0.01f) return s;
        return steps.back();
    }
    for (auto it = steps.rbegin(); it != steps.rend(); ++it)
        if (*it < speed - 0.01f) return *it;
    return steps.front();
}

std::wstring relativeTime(int64_t unixSeconds) {
    if (unixSeconds <= 0) return L"";
    const int64_t d = std::max<int64_t>(0, nowUnix() - unixSeconds);
    if (d < 3600) return L"just now";
    if (d < 86400) return i18n::plural(L"{} hour ago", L"{} hours ago", d / 3600);
    if (d < 7 * 86400) return i18n::plural(L"{} day ago", L"{} days ago", d / 86400);
    if (d < 30 * 86400) return i18n::plural(L"{} week ago", L"{} weeks ago", d / (7 * 86400));
    if (d < 365 * 86400) return i18n::plural(L"{} month ago", L"{} months ago", d / (30 * 86400));
    return trDate(unixSeconds, true);
}

// Abbreviated units ("dk" = minutes, "sa" = hours) need no plural forms.
std::wstring totalDuration(int64_t ms) {
    const int64_t min = ms / 60000;
    if (min < 60) return i18n::format(L"{} min", min);
    return i18n::format(L"{} hr {} min", {std::to_wstring(min / 60), std::to_wstring(min % 60)});
}

std::wstring thousands(int64_t n) { return i18n::number(n); }

// One decimal with the UI language's separator; "B" = bin (thousand), "Mn" = milyon (million).
std::wstring compactCount(int64_t n) {
    if (n < 1'000) return std::to_wstring(n);
    wchar_t b[32];
    swprintf(b, 32, L"%.1f", n >= 1'000'000 ? n / 1'000'000.0 : n / 1'000.0);
    std::wstring num = b;
    std::replace(num.begin(), num.end(), L'.', i18n::decimalSeparator());
    return i18n::format(n >= 1'000'000 ? L"{}M" : L"{}K", {num});
}

} // namespace st::app
