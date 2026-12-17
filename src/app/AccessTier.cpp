#include "app/AccessTier.h"

#include "app/Accounts.h"
#include "app/AppContext.h"
#include "app/Router.h"
#include "app/Scrobbler.h"
#include "app/SettingsWidgets.h"
#include "app/Shell.h"
#include "app/SoundCloudAccount.h"
#include "app/YtmHistory.h"
#include "core/I18n.h"
#include "core/Log.h"
#include "core/Utf.h"
#include "player/Player.h"
#include "spotify/Session.h"
#include "ui/Controls.h"
#include "ui/Popups.h"
#include "ui/Window.h"

namespace st::app::tier {

namespace {

bool g_initialized = false;
bool g_lastUnlocked = false;

} // namespace

Snapshot current() {
    const auto& c = ctx();
    const bool sp = c.session && c.session->loggedIn();
    const bool ytm = c.ytmHistory && c.ytmHistory->connected();
    const bool sc = c.soundcloud && c.soundcloud->connected();
    const bool lfm = c.scrobbler && c.scrobbler->lastfmConnected();
    const bool lb = c.scrobbler && c.scrobbler->listenbrainzConnected();
    return evaluate(sp, ytm, sc, lfm, lb);
}

bool unlocked() { return current().unlocked(); }

AudioQuality effectiveQuality(AudioQuality requested) {
    return effectiveQualityFor(unlocked(), requested);
}

void openUpgradeModal(const std::wstring& feature) {
    if (!ctx().window) return;
    std::wstring body;
    if (!feature.empty()) body += feature + L" is unlocked in AeroTube Pro.\n\n";
    body += L"You're currently running in Demo Free mode (standard streaming quality & up to 3 custom playlists).\n\n"
            L"Connect any account below (Spotify sp_dc cookie or browser login, SoundCloud, YouTube Music, Last.fm, or ListenBrainz) "
            L"to unlock full Pro access immediately:\n"
            L"• High & Max streaming quality\n"
            L"• Offline MP3 & audio downloads + sync\n"
            L"• 10-Band Equalizer, AutoEq, Crossfeed & AutoMix\n"
            L"• Music Video mode, Visualizer, Cast & Listen Together\n"
            L"• Phone remote control & unlimited playlists";

    auto* d = ui::Dialog::open(ctx().window, L"Unlock AeroTube Pro", body, 520);
    if (!d) return;
    d->addButton(L"Not now", ui::ButtonKind::Ghost, {});
    d->addButton(L"Other Accounts", ui::ButtonKind::Secondary, [] {
        if (ctx().showConnect) ctx().showConnect(false);
        if (ctx().router) ctx().router->navigate({RouteKind::Settings, "connections"});
    });
    d->addButton(L"Connect Spotify", ui::ButtonKind::Primary, [] {
        if (ctx().showConnect) ctx().showConnect(true);
        else if (ctx().router) ctx().router->navigate({RouteKind::Settings, "spotify"});
    });
}

bool requireUnlocked(const std::wstring& feature) {
    if (unlocked()) return true;
    openUpgradeModal(feature);
    return false;
}

void syncChanged(bool announce) {
    const Snapshot s = current();
    const bool now = s.unlocked();
    auto& c = ctx();
    const bool transitioned = g_initialized && (now != g_lastUnlocked);
    const bool firstInit = !g_initialized;
    g_initialized = true;
    g_lastUnlocked = now;
    if (c.player && (firstInit || transitioned)) c.player->setDemoMode(!now);
    if (transitioned) {
        ST_LOG_INFO("tier", "access tier changed: {}", now ? toUtf8(s.accountSummary()) : "Demo Free");
        if (announce && now) toast(L"AeroTube Pro unlocked — full access active!");
        else if (announce && !now) toast(L"Returned to Demo Free mode (no account connected)");
        if (c.applyQuality) c.applyQuality();
        if (c.router) {
            const Route cur = c.router->current();
            if (cur.kind == RouteKind::Settings) c.router->navigate(cur, true);
        }
        if (c.window) c.window->invalidate();
    } else if (firstInit && c.window) {
        c.window->invalidate();
    }
}

void buildSettingsCard(ui::Column* c, const std::function<void()>& rebuild) {
    const Snapshot s = current();
    if (s.unlocked()) {
        auto* row = c->add<SettingRow>(
            L"AeroTube Pro · Active",
            i18n::format(L"Full access unlocked via {}. Enjoy High & Max quality audio, offline downloads, 10-band EQ, AutoEq, Crossfeed, AutoMix, Video mode, Visualizer, Cast, Listen Together, and unlimited playlists.",
                         {s.accountSummary()}));
        auto* btn = row->control<ui::Button>(160.f, ui::ButtonKind::Secondary, L"Manage accounts", "user");
        btn->onClick = [rebuild] {
            if (ctx().router) ctx().router->navigate({RouteKind::Settings, "spotify"});
            if (rebuild) rebuild();
        };
    } else {
        auto* row = c->add<SettingRow>(
            L"AeroTube Demo Free · Upgrade for free",
            L"Currently limited to Data Saver quality and up to 3 custom playlists. Connect a Spotify cookie/account, SoundCloud, YouTube Music, Last.fm, or ListenBrainz account to unlock all Pro features right away.");
        auto* unlock = row->control<ui::Button>(170.f, ui::ButtonKind::Primary, L"Connect Spotify", "spotify-link");
        unlock->onClick = [] {
            if (ctx().showConnect) ctx().showConnect(true);
            else accounts::openCookieLogin();
        };
        auto* other = c->add<SettingRow>(
            L"Or connect another account",
            L"Connecting SoundCloud, YouTube Music (Google), Last.fm, or ListenBrainz under Connections also unlocks full AeroTube Pro access.");
        auto* goConn = other->control<ui::Button>(170.f, ui::ButtonKind::Secondary, L"Open Connections", "link");
        goConn->onClick = [] {
            if (ctx().router) ctx().router->navigate({RouteKind::Settings, "connections"});
        };
    }
}

} // namespace st::app::tier
