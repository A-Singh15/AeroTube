#include "app/SoundCloudAccount.h"

#include "app/AccessTier.h"
#include "app/AppContext.h"
#include "core/I18n.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "core/SafeFile.h"
#include "core/Secret.h"
#include "core/Settings.h"
#include "core/Utf.h"
#include "youtube/MatchService.h"

#include <nlohmann/json.hpp>

#include <fstream>
#include <iterator>
#include <unordered_set>
#include <utility>

namespace st::app {

using json = nlohmann::json;
namespace sc = youtube::soundcloud;

namespace {

constexpr const char* kTag = "soundcloud";

void wipe(std::string& s) {
    volatile char* p = s.data();
    for (size_t i = 0; i < s.size(); ++i) p[i] = 0;
    s.clear();
}

std::string jstr(const json& j, const char* key) {
    const auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string{};
}

// Finds an existing local playlist by exact name or creates one, then appends only tracks whose ID isn't present yet.
int mergeIntoPlaylist(Library& lib, const std::wstring& title, const std::wstring& desc,
                      const std::vector<catalog::Track>& incoming) {
    std::string plId;
    const std::string wantName = toUtf8(title);
    for (const auto& p : lib.playlists()) {
        if (p.name == wantName) {
            plId = p.id;
            break;
        }
    }
    if (plId.empty()) {
        plId = lib.createPlaylist(title);
        if (!desc.empty()) lib.setPlaylistDescription(plId, desc);
    }
    std::unordered_set<std::string> have;
    if (const auto* existing = lib.playlistTracks(plId)) {
        for (const auto& t : *existing) have.insert(t.id);
    }
    std::vector<catalog::Track> fresh;
    for (const auto& t : incoming) {
        if (!t.id.empty() && have.insert(t.id).second) fresh.push_back(t);
    }
    return fresh.empty() ? 0 : lib.addToPlaylist(plId, fresh);
}

} // namespace

SoundCloudAccount::SoundCloudAccount(std::filesystem::path storeFile)
    : file_(storeFile.empty() ? paths::appData() / L"soundcloud.dat" : std::move(storeFile)) {}

void SoundCloudAccount::changed() {
    if (onChanged) onChanged();
}

void SoundCloudAccount::syncMatcher() const {
    if (!ctx().matcher) return;
    ctx().matcher->setSoundCloudConnected(connected());
    ctx().matcher->setSoundCloudAuth(connected() ? oauthToken_ : std::string{});
    ctx().matcher->setSoundCloud(Settings::get().altSoundCloud || connected());
}

void SoundCloudAccount::load() {
    try {
        std::ifstream f(file_, std::ios::binary);
        if (!f) return;
        std::string enc((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (enc.empty()) return;
        std::optional<std::string> plain = secret::unprotect(enc);
        if (!plain || plain->empty()) {
            ST_LOG_WARN(kTag, "soundcloud.dat could not be decrypted; ignoring it");
            return;
        }
        const json j = json::parse(*plain, nullptr, false);
        wipe(*plain);
        if (!j.is_object()) return;
        profile_.id = j.value("id", int64_t{0});
        profile_.username = jstr(j, "username");
        profile_.fullName = jstr(j, "fullName");
        profile_.permalink = jstr(j, "permalink");
        profile_.avatarUrl = jstr(j, "avatarUrl");
        oauthToken_ = jstr(j, "oauth");
        if (connected()) {
            ST_LOG_INFO(kTag, "connected profile loaded: @{} ({})", profile_.username,
                        hasOAuth() ? "oauth session" : "public profile");
            syncMatcher();
        }
    } catch (const std::exception& e) {
        ST_LOG_WARN(kTag, "load failed: {}", e.what());
    }
}

void SoundCloudAccount::save() const {
    try {
        std::error_code ec;
        if (!connected()) {
            std::filesystem::remove(file_, ec);
            return;
        }
        const json j = {
            {"v", 1},
            {"id", profile_.id},
            {"username", profile_.username},
            {"fullName", profile_.fullName},
            {"permalink", profile_.permalink},
            {"avatarUrl", profile_.avatarUrl},
            {"oauth", oauthToken_},
        };
        std::string plain = j.dump(-1, ' ', false, json::error_handler_t::replace);
        const auto enc = secret::protect(plain, L"AeroTube SoundCloud");
        wipe(plain);
        if (!enc) return ST_LOG_WARN(kTag, "could not encrypt soundcloud session");
        if (!safefile::write(file_, *enc, {.keepOld = false})) ST_LOG_WARN(kTag, "could not save soundcloud.dat");
    } catch (const std::exception& e) {
        ST_LOG_WARN(kTag, "save failed: {}", e.what());
    }
}

void SoundCloudAccount::connect(std::string input, std::function<void(bool, std::wstring)> done) {
    const std::string token = sc::extractOAuthToken(input);
    const std::string handle = token.empty() ? sc::parseHandle(input) : std::string{};
    wipe(input);
    if (token.empty() && handle.empty()) {
        if (done) done(false, L"Enter a SoundCloud username, soundcloud.com/<user> link, or oauth_token.");
        return;
    }
    auto* matcher = ctx().matcher;
    if (!matcher) {
        if (done) done(false, L"Audio matcher isn't ready yet.");
        return;
    }
    const uint64_t gen = ++gen_;
    connecting_ = true;
    changed();
    sc::SoundCloud* client = &matcher->soundCloudClient();
    struct Verified {
        sc::UserProfile profile;
        std::string oauth;
    };
    async(
        Priority::Normal, life_.ref(),
        [client, token, handle]() -> Verified {
            Verified v;
            if (!token.empty()) {
                v.profile = client->verifyOAuth(token);
                v.oauth = token;
            } else {
                v.profile = client->verifyHandle(handle);
            }
            return v;
        },
        [this, gen, done = std::move(done)](Result<Verified> r) mutable {
            if (gen != gen_) return;
            connecting_ = false;
            if (!r) {
                ST_LOG_WARN(kTag, "connect failed: {}", r.errorMessage());
                changed();
                if (done) done(false, L"Couldn't connect to SoundCloud: " + toWide(r.errorMessage()));
                return;
            }
            profile_ = std::move(r->profile);
            oauthToken_ = std::move(r->oauth);
            if (!Settings::get().altSoundCloud) {
                Settings::get().altSoundCloud = true;
                Settings::get().markDirty();
            }
            save();
            syncMatcher();
            changed();
            tier::syncChanged();
            if (done) done(true, toWide(profile_.displayName()));
        });
}

void SoundCloudAccount::disconnect() {
    ++gen_;
    connecting_ = false;
    importing_ = false;
    profile_ = {};
    wipe(oauthToken_);
    save();
    syncMatcher();
    changed();
    tier::syncChanged();
}

void SoundCloudAccount::importLikes(std::function<void(int, std::wstring)> done) {
    if (!connected() || !ctx().matcher) {
        if (done) done(0, L"Connect a SoundCloud account first.");
        return;
    }
    if (importing_) {
        if (done) done(0, L"A SoundCloud import is already running.");
        return;
    }
    importing_ = true;
    changed();
    sc::SoundCloud* client = &ctx().matcher->soundCloudClient();
    const int64_t userId = profile_.id;
    const std::string username = profile_.username;
    const std::string token = oauthToken_;
    const uint64_t gen = gen_;
    async(
        Priority::Normal, life_.ref(),
        [client, userId, token] { return client->fetchUserLikes(userId, token, 500); },
        [this, gen, username, done = std::move(done)](Result<std::vector<catalog::Track>> r) {
            if (gen != gen_) return;
            importing_ = false;
            if (!r) {
                ST_LOG_WARN(kTag, "likes import failed: {}", r.errorMessage());
                changed();
                if (done) done(0, L"Couldn't read SoundCloud likes: " + toWide(r.errorMessage()));
                return;
            }
            if (r->empty()) {
                changed();
                if (done) done(0, L"No public liked tracks found on this SoundCloud profile.");
                return;
            }
            const std::wstring plName = L"SoundCloud Likes · @" + toWide(username);
            const int added = mergeIntoPlaylist(ctx().library, plName,
                                                L"Liked tracks imported from SoundCloud (@" + toWide(username) + L")", *r);
            const int liked = ctx().library.likeAll(*r);
            ctx().library.saveIfDirty(true);
            changed();
            const std::wstring msg =
                added > 0 || liked > 0
                    ? i18n::format(L"Imported {} SoundCloud liked track(s) into \"{}\"",
                                   {std::to_wstring(r->size()), plName})
                    : i18n::format(L"\"{}\" is already up to date ({} tracks)", {plName, std::to_wstring(r->size())});
            if (done) done(added, msg);
        });
}

void SoundCloudAccount::importPlaylists(std::function<void(int, std::wstring)> done) {
    if (!connected() || !ctx().matcher) {
        if (done) done(0, L"Connect a SoundCloud account first.");
        return;
    }
    if (importing_) {
        if (done) done(0, L"A SoundCloud import is already running.");
        return;
    }
    importing_ = true;
    changed();
    sc::SoundCloud* client = &ctx().matcher->soundCloudClient();
    const int64_t userId = profile_.id;
    const std::string token = oauthToken_;
    const uint64_t gen = gen_;
    async(
        Priority::Normal, life_.ref(),
        [client, userId, token] {
            auto lists = client->fetchUserPlaylists(userId, token, 40);
            for (auto& pl : lists) {
                if (pl.tracks.empty() && !pl.permalink.empty()) {
                    try {
                        pl = client->fetchPlaylist(pl.permalink, token);
                    } catch (...) {
                    }
                }
            }
            return lists;
        },
        [this, gen, done = std::move(done)](Result<std::vector<sc::Playlist>> r) {
            if (gen != gen_) return;
            importing_ = false;
            if (!r) {
                ST_LOG_WARN(kTag, "playlists import failed: {}", r.errorMessage());
                changed();
                if (done) done(0, L"Couldn't read SoundCloud playlists: " + toWide(r.errorMessage()));
                return;
            }
            if (r->empty()) {
                changed();
                if (done) done(0, L"No playlists found on this SoundCloud profile.");
                return;
            }
            int importedCount = 0;
            int totalSongs = 0;
            for (const auto& pl : *r) {
                if (pl.tracks.empty()) continue;
                const std::wstring name = toWide(pl.title);
                const std::wstring desc = toWide(pl.description.empty() ? "Imported from SoundCloud (" + pl.permalink + ")" : pl.description);
                totalSongs += mergeIntoPlaylist(ctx().library, name, desc, pl.tracks);
                ++importedCount;
            }
            ctx().library.saveIfDirty(true);
            changed();
            const std::wstring msg = i18n::format(L"Synced {} SoundCloud playlist(s) ({} new track(s) added)",
                                                  {std::to_wstring(importedCount), std::to_wstring(totalSongs)});
            if (done) done(importedCount, msg);
        });
}

} // namespace st::app
