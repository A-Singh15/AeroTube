#include "app/FeaturedPlaylists.h"

#include "app/AppContext.h"
#include "app/Source.h"
#include "core/Log.h"
#include "spotify/SpotifyApi.h"

#include <YoutubeExplode/Exceptions.hpp>

#include <algorithm>
#include <iterator>
#include <utility>

namespace st::app::featured {

namespace {

struct Spec {
    const char* uri;
    const char* fallbackName;
    const char* fallbackOwner;
};

constexpr Spec kEntries[] = {
    {"spotify:playlist:2FW9wv0PVWkEMYwzaHBp6R", "Aerosi songs", "AaronS"},
    {"spotify:playlist:7h92lF8QGmUfAB9JJtOkTe", "Waheguru ji WMK", "AaronS"},
};

constexpr int64_t kRetryDelayMs = 60'000;

std::string trimAscii(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n'))
        s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n'))
        s.remove_suffix(1);
    return std::string(s);
}

struct State {
    Lifetime life;
    std::vector<catalog::Playlist> list;
    std::vector<std::pair<Lifetime::Ref, std::function<void()>>> listeners;
    bool initialized = false;
    bool loading = false;
    bool loaded = false;
    int64_t lastAttemptMs = 0;

    void init() {
        if (initialized) return;
        initialized = true;
        list.reserve(std::size(kEntries));
        for (const auto& e : kEntries) {
            catalog::Playlist p;
            p.id = e.uri;
            p.name = e.fallbackName;
            p.ownerName = e.fallbackOwner;
            list.push_back(std::move(p));
        }
    }
};

State& state() {
    static State s;
    s.init();
    return s;
}

void notifyListeners() {
    auto& listeners = state().listeners;
    std::erase_if(listeners, [](const auto& l) { return l.first.expired(); });
    const auto copy = listeners;
    for (const auto& [ref, fn] : copy)
        if (!ref.expired() && fn) fn();
}

void applyEntry(catalog::Playlist& dst, const catalog::Playlist& meta, const std::string& owner, int total) {
    if (const std::string clean = trimAscii(meta.name); !clean.empty()) dst.name = clean;
    if (!meta.description.empty()) dst.description = meta.description;
    if (!meta.images.empty()) dst.images = meta.images;
    if (!owner.empty()) dst.ownerName = owner;
    if (total >= 0) {
        dst.totalTracks = total;
        dst.countKnown = true;
    }
    dst.editable = false;
    dst.owned = false;
}

} // namespace

const std::vector<catalog::Playlist>& playlists() { return state().list; }

const catalog::Playlist* find(std::string_view id) {
    for (const auto& p : state().list)
        if (p.id == id) return &p;
    return nullptr;
}

bool isFeatured(std::string_view id) { return find(id) != nullptr; }

bool loaded() { return state().loaded; }

void ensureLoaded() {
    auto& s = state();
    if (s.loaded || s.loading) return;
    const int64_t now = steadyMs();
    if (s.lastAttemptMs != 0 && now - s.lastAttemptMs < kRetryDelayMs) return;
    s.loading = true;
    s.lastAttemptMs = now;

    struct Item {
        std::string uri;
        catalog::Playlist meta;
        std::string owner;
        int total = -1;
    };
    spotify::Api* sessionApi = source::activeApi();
    async(
        Priority::Low, s.life.ref(),
        [sessionApi] {
            std::vector<Item> out;
            spotify::Api* api = source::publicSpotifyApi(sessionApi, {});
            for (const auto& e : kEntries) {
                Item item;
                item.uri = e.uri;
                try {
                    const auto page = api->playlistTracks(e.uri, 0, 1, {}, &item.meta, &item.owner);
                    item.total = page.total;
                    out.push_back(std::move(item));
                } catch (const YoutubeExplode::Exceptions::OperationCanceledException&) {
                    throw;
                } catch (const std::exception& ex) {
                    ST_LOG_WARN("featured", "metadata fetch for {} failed: {}", e.uri, ex.what());
                }
            }
            return out;
        },
        [](Result<std::vector<Item>> r) {
            auto& s = state();
            s.loading = false;
            if (!r) {
                ST_LOG_WARN("featured", "featured playlists fetch failed: {}", r.errorMessage());
                return;
            }
            if (r->empty()) return;
            for (const auto& item : *r)
                for (auto& dst : s.list)
                    if (dst.id == item.uri) applyEntry(dst, item.meta, item.owner, item.total);
            if (r->size() == std::size(kEntries)) s.loaded = true;
            notifyListeners();
        });
}

void noteLoaded(const std::string& uri, const catalog::Playlist& meta, const std::string& owner, int total) {
    for (auto& dst : state().list) {
        if (dst.id != uri) continue;
        applyEntry(dst, meta, owner, total);
        notifyListeners();
        return;
    }
}

void subscribe(Lifetime::Ref owner, std::function<void()> fn) {
    state().listeners.emplace_back(std::move(owner), std::move(fn));
}

} // namespace st::app::featured
