#pragma once
// Demo Free vs AeroTube Pro (account-unlocked access tier).
//
// Using open catalogs (YouTube Music / MusicBrainz) without any connected account runs in Demo Free mode:
// standard streaming quality (Data saver / Normal) and up to 3 custom playlists, while offline downloads, 10-band EQ /
// AutoEq / Crossfeed / AutoMix, High/Max audio, Music Video mode, Visualizer, Cast to Device, Listen Together (Jam),
// Phone Remote Control, and unlimited custom playlists unlock immediately once the user connects any account
// (Spotify sp_dc cookie or browser login, YouTube Music / Google, Last.fm, or ListenBrainz).
#include "core/Settings.h"

#include <functional>
#include <string>

namespace st::ui {
class Column;
}

namespace st::app::tier {

inline constexpr int kDemoPlaylistLimit = 3;

struct Snapshot {
    bool spotify = false;
    bool youtubeMusic = false;
    bool soundcloud = false;
    bool lastfm = false;
    bool listenbrainz = false;

    bool unlocked() const { return spotify || youtubeMusic || soundcloud || lastfm || listenbrainz; }
    std::wstring accountSummary() const;
    std::wstring badgeLabel() const;
};

// Pure evaluation helpers (tested offline in tests/tier).
Snapshot evaluate(bool spotify, bool youtubeMusic, bool soundcloud, bool lastfm, bool listenbrainz);
AudioQuality effectiveQualityFor(bool unlocked, AudioQuality requested);

// Live AppContext queries (UI thread).
Snapshot current();
bool unlocked();
AudioQuality effectiveQuality(AudioQuality requested);

// If unlocked(), returns true. Otherwise opens an "Unlock AeroTube Pro" dialog explaining what connecting an account
// unlocks (with quick buttons to open the Spotify Sign-In Wizard or Connections settings) and returns false.
bool requireUnlocked(const std::wstring& feature);
void openUpgradeModal(const std::wstring& feature = {});

// Synchronizes runtime caps (Player quality cap, TitleBar / AccountChip) after any account connect/disconnect event.
// Announces the Demo -> Pro transition with a toast when `announce` is true.
void syncChanged(bool announce = true);

// Settings card rows rendered in Settings › AeroTube Tier.
void buildSettingsCard(ui::Column* c, const std::function<void()>& rebuild);

} // namespace st::app::tier
