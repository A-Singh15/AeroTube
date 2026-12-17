// Settings › Connections › SoundCloud: connect via SoundCloud username/link or oauth_token cookie,
// unlock Pro + SoundCloud fallback/direct playback, and import SoundCloud likes & playlists.
#include "app/AppContext.h"
#include "app/SettingsWidgets.h"
#include "app/SoundCloudAccount.h"
#include "app/SystemOpen.h"
#include "core/I18n.h"
#include "core/Utf.h"
#include "ui/TextBox.h"

namespace st::app {

using ui::Button;
using ui::ButtonKind;

void buildSoundCloudRows(ui::Column* c, const std::function<void()>& rebuild) {
    auto* sc = ctx().soundcloud;
    if (!sc) return;

    settingsSubheading(c, L"SoundCloud");

    if (sc->connected()) {
        const auto& p = sc->profile();
        const std::wstring who = p.fullName.empty() ? L"@" + toWide(p.username)
                                                    : toWide(p.fullName) + L" (@" + toWide(p.username) + L")";
        const std::wstring mode = sc->hasOAuth() ? L"Signed-in cookie · AeroTube Pro unlocked"
                                                 : L"Public profile · AeroTube Pro unlocked";
        auto* row = c->add<SettingRow>(L"SoundCloud", i18n::format(L"Connected as {} ({}). Direct soundcloud.com links and audio fallback play from SoundCloud.",
                                                                   {who, mode}));
        auto* out = row->control<Button>(150.f, ButtonKind::Secondary, L"Disconnect", "logout");
        out->onClick = [rebuild] {
            if (auto* acc = ctx().soundcloud) acc->disconnect();
            toast(L"Disconnected from SoundCloud");
            if (rebuild) rebuild();
        };

        auto* likesRow = c->add<SettingRow>(
            L"SoundCloud likes",
            L"Imports your SoundCloud liked tracks into a local playlist so every track plays cleanly, even exclusive SoundCloud uploads.");
        auto* likesBtn = likesRow->control<Button>(160.f, ButtonKind::Secondary, sc->busy() ? L"Working…" : L"Import likes", "heart");
        likesBtn->setEnabled(!sc->busy());
        likesBtn->onClick = [rebuild] {
            auto* acc = ctx().soundcloud;
            if (!acc) return;
            toast(L"Fetching SoundCloud likes…");
            acc->importLikes([rebuild](int, std::wstring msg) {
                toast(std::move(msg));
                if (rebuild) rebuild();
            });
        };

        auto* plRow = c->add<SettingRow>(
            L"SoundCloud playlists",
            L"Syncs your SoundCloud playlists into AeroTube's Library without duplicating tracks.");
        auto* plBtn = plRow->control<Button>(160.f, ButtonKind::Secondary, sc->busy() ? L"Working…" : L"Import playlists", "playlist");
        plBtn->setEnabled(!sc->busy());
        plBtn->onClick = [rebuild] {
            auto* acc = ctx().soundcloud;
            if (!acc) return;
            toast(L"Fetching SoundCloud playlists…");
            acc->importPlaylists([rebuild](int, std::wstring msg) {
                toast(std::move(msg));
                if (rebuild) rebuild();
            });
        };
        return;
    }

    auto* inputRow = c->add<SettingRow>(
        L"Username, URL, or cookie",
        L"Enter your SoundCloud handle (e.g. soundcloud.com/name) or paste oauth_token from DevTools → Application → Cookies on soundcloud.com.");
    auto* box = inputRow->control<ui::TextBox>(320.f, ui::TextBox::Look::Field, L"soundcloud.com/user or oauth_token");

    auto* actionRow = c->add<SettingRow>(
        L"Connect to SoundCloud",
        L"Unlocks AeroTube Pro, enables direct soundcloud.com link playback, and lets you import your SoundCloud likes and playlists.");
    auto* btn = actionRow->control<Button>(150.f, ButtonKind::Primary, sc->busy() ? L"Connecting…" : L"Connect", "link");
    btn->setEnabled(!sc->busy());

    auto submit = [box, rebuild] {
        auto* acc = ctx().soundcloud;
        if (!acc) return;
        const std::string raw = toUtf8(box->text());
        if (raw.empty()) {
            box->setError(true);
            toast(L"Enter a SoundCloud username, URL, or oauth_token first.", true);
            return;
        }
        toast(L"Connecting to SoundCloud…");
        acc->connect(raw, [rebuild](bool ok, std::wstring nameOrErr) {
            if (ok) toast(i18n::format(L"Connected to SoundCloud as {}", {nameOrErr}));
            else toast(std::move(nameOrErr), true);
            if (rebuild) rebuild();
        });
    };
    btn->onClick = submit;
    box->onChange = [box](const std::wstring&) { box->setError(false); };
    box->onSubmit = [submit](const std::wstring&) { submit(); };

    auto* openRow = c->add<SettingRow>(
        L"Open SoundCloud in browser",
        L"Open soundcloud.com to copy your profile URL or oauth_token cookie.");
    auto* openBtn = openRow->control<Button>(190.f, ButtonKind::Ghost, L"Open soundcloud.com", "external-link");
    openBtn->onClick = [] { sysopen::url("https://soundcloud.com/"); };
}

} // namespace st::app
