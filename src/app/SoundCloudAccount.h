#pragma once
// SoundCloud account connection & library import (app/SoundCloudAccount).
//
// Connects either by public SoundCloud username / soundcloud.com/<handle> URL (via api-v2 /resolve) or by a
// browser-signed-in SoundCloud oauth_token cookie (via api-v2 /me, stored encrypted in <appData>/soundcloud.dat via
// core/Secret). Connecting SoundCloud enables SoundCloud fallback/direct playback on MatchService, unlocks AeroTube Pro,
// and lets the user import SoundCloud Likes & Playlists directly into AeroTube's Library.
//
// UI-thread only; network work runs on workers through ctx().matcher->soundCloudClient().
#include "core/Async.h"
#include "youtube/SoundCloud.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace st::app {

class SoundCloudAccount {
public:
    explicit SoundCloudAccount(std::filesystem::path storeFile = {});

    void load();
    bool connected() const { return profile_.id > 0 && !profile_.username.empty(); }
    bool hasOAuth() const { return !oauthToken_.empty(); }
    bool busy() const { return connecting_ || importing_; }

    const youtube::soundcloud::UserProfile& profile() const { return profile_; }
    const std::string& oauthToken() const { return oauthToken_; }

    void connect(std::string input, std::function<void(bool ok, std::wstring nameOrError)> done = {});
    void disconnect();

    // Imports the connected profile's SoundCloud likes or playlists into AeroTube's Library (deduplicated by name/track id).
    void importLikes(std::function<void(int added, std::wstring message)> done = {});
    void importPlaylists(std::function<void(int playlists, std::wstring message)> done = {});

    // Keeps MatchService synchronized with the connected SoundCloud session state.
    void syncMatcher() const;

    std::function<void()> onChanged;

private:
    void save() const;
    void changed();

    std::filesystem::path file_;
    youtube::soundcloud::UserProfile profile_;
    std::string oauthToken_;
    uint64_t gen_ = 0;
    bool connecting_ = false;
    bool importing_ = false;
    Lifetime life_;
};

} // namespace st::app
