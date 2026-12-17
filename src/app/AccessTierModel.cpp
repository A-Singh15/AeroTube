#include "app/AccessTier.h"

#include <vector>

namespace st::app::tier {

namespace {

std::wstring joinNames(const std::vector<std::wstring>& parts) {
    std::wstring out;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) out += L" + ";
        out += parts[i];
    }
    return out;
}

} // namespace

Snapshot evaluate(bool spotify, bool youtubeMusic, bool soundcloud, bool lastfm, bool listenbrainz) {
    return Snapshot{spotify, youtubeMusic, soundcloud, lastfm, listenbrainz};
}

AudioQuality effectiveQualityFor(bool isUnlocked, AudioQuality requested) {
    return isUnlocked ? requested : AudioQuality::Normal;
}

std::wstring Snapshot::accountSummary() const {
    std::vector<std::wstring> active;
    if (spotify) active.push_back(L"Spotify");
    if (youtubeMusic) active.push_back(L"YouTube Music");
    if (soundcloud) active.push_back(L"SoundCloud");
    if (lastfm) active.push_back(L"Last.fm");
    if (listenbrainz) active.push_back(L"ListenBrainz");
    return joinNames(active);
}

std::wstring Snapshot::badgeLabel() const {
    return unlocked() ? L"PRO UNLOCKED" : L"DEMO FREE";
}

} // namespace st::app::tier
