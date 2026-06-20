// Ayarlar rows of the playback features: "Sonsuz çalma" (OYNATMA) and the KARA LİSTE section (with the snoozed songs).
#include "app/Blacklist.h"
#include "app/Radio.h"
#include "app/Snooze.h"
#include "app/SettingsWidgets.h"
#include "core/I18n.h"
#include "core/Utf.h"

namespace st::app {

void buildEndlessPlaybackRows(ui::Column* c, const std::function<void()>&) {
    settingsToggle(c, L"Autoplay",
                   L"When your queue ends, similar songs keep playing (Spotify radio). Requires a Spotify connection.",
                   Settings::get().endlessPlayback, [](bool v) {
                       Settings::get().endlessPlayback = v;
                       if (v) endlessCheck();   // already on the last track: fill the queue now
                   });
}

void buildBlacklistSection(ui::Column* c, const std::function<void()>& rebuild) {
    const auto& artists = blacklist::blockedArtists();
    const auto& tracks = blacklist::blockedTracks();
    if (artists.empty() && tracks.empty()) {
        c->add<SettingRow>(L"Nothing blocked",
                           L"Right-click a song and choose \"Block this song\" or \"Block artist\". Blocked items are skipped in the queue, shuffle, radio and autoplay; a song you click in a list still plays.");
        return;
    }
    c->add<SettingRow>(L"Blocked songs and artists",
                       L"Skipped in the queue, shuffle, radio and autoplay; dimmed in lists. A song you click in a list still plays.");
    auto removeButton = [](SettingRow* row) {
        return row->control<ui::Button>(96.f, ui::ButtonKind::Secondary, L"Remove");
    };
    // The description is a " · " list of facts: kind, [artists,] when ("Şarkı · Sanatçı · 3 gün önce engellendi").
    auto when = [](int64_t at) {
        const std::wstring rel = relativeTime(at);
        return rel.empty() ? std::wstring{} : L" · " + i18n::format(L"Blocked {}", {rel});
    };
    // "Kaldır" removes exactly that entry (no matching rules: another entry of a similar song stays).
    auto removeOnClick = [rebuild](const blacklist::Entry& e) {
        return [e, rebuild] {
            blacklist::remove(e);
            toast(i18n::format(L"Unblocked \"{}\"", {toWide(e.name)}));
            rebuild();
        };
    };
    for (const auto& a : artists) {
        auto* row = c->add<SettingRow>(toWide(a.name), L"Artist" + when(a.addedAt));
        removeButton(row)->onClick = removeOnClick(a);
    }
    for (const auto& t : tracks) {
        std::wstring desc = L"Song";
        if (!t.artists.empty()) desc += L" · " + toWide(t.artists);
        desc += when(t.addedAt);
        auto* row = c->add<SettingRow>(toWide(t.name), desc);
        removeButton(row)->onClick = removeOnClick(t);
    }
}

// "Ertelenenler": the songs snoozed with "30 gün ertele" that are still running, the newest first; nothing while there
// are none (the song menu is where it starts).
void buildSnoozeSection(ui::Column* c, const std::function<void()>& rebuild) {
    const auto& songs = snooze::entries();
    if (songs.empty()) return;
    settingsSubheading(c, L"Snoozed");
    c->add<SettingRow>(L"Snoozed songs",
                       L"Skipped in the queue, shuffle, radio and autoplay for 30 days; they come back by themselves when the time is up. A song you click in a list still plays.");
    const int64_t now = snooze::now();
    for (const auto& e : songs) {
        std::wstring desc = L"Song";
        if (!e.artists.empty()) desc += L" · " + toWide(e.artists);
        desc += L" · " + i18n::plural(L"{} day left", L"{} days left", snooze::daysLeft(e.until, now));
        auto* row = c->add<SettingRow>(toWide(e.name), desc);
        row->control<ui::Button>(96.f, ui::ButtonKind::Secondary, L"Remove")->onClick = [e, rebuild] {
            snooze::remove(e);
            toast(i18n::format(L"\"{}\" is no longer snoozed", {toWide(e.name)}));
            rebuild();
        };
    }
}

} // namespace st::app
