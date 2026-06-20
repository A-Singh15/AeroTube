// Ayarlar › Bağlantılar › YouTube Music: the listening history (app/YtmHistory). The switch, the account (or the sign-in:
// the Google window, and a session pasted from a browser for when Google refuses that window) and what Google does not
// promise.
#include "app/AccessTier.h"
#include "app/AppContext.h"
#include "app/LoginWindow.h"
#include "app/SettingsWidgets.h"
#include "app/YtmHistory.h"
#include "core/I18n.h"
#include "core/Settings.h"
#include "core/Utf.h"
#include "ui/TextBox.h"
#include "ui/Window.h"

#include <filesystem>
#include <string>

namespace st::app {

using ui::Button;
using ui::ButtonKind;

namespace {

void connectWith(std::string cookies) {
    auto* h = ctx().ytmHistory;
    if (!h) return;
    toast(L"Checking the YouTube Music session…");
    h->connect(std::move(cookies), [](bool ok, std::wstring nameOrError) {
        if (ok) {
            tier::syncChanged();
            toast(i18n::format(L"YouTube Music connected: {}", {nameOrError}));
        } else {
            toast(nameOrError, true);
        }
    });
}

#ifndef __APPLE__
// The Google sign-in window: a browser profile of its own, removed again as soon as the window is gone (it holds the
// session unencrypted while open).
void signIn() {
    auto* w = ctx().window;
    if (!ctx().ytmHistory || !w) return;
    YtmHistory::removeLoginDir(0);
    std::error_code ec;
    std::filesystem::create_directories(YtmHistory::loginDir(), ec);
#ifdef _WIN32
    void* const parent = w->hwnd();
#else
    void* const parent = w->gtkWindow();
#endif
    LoginWindow::open(parent, YtmHistory::loginDir().wstring(), YtmHistory::loginSpec(), [](std::string cookies) {
        YtmHistory::removeLoginDir();
        if (cookies.empty()) return toast(L"Google sign-in wasn't completed.");
        connectWith(std::move(cookies));
    });
}
#endif

} // namespace

void buildYtmHistoryRows(ui::Column* c, const std::function<void()>&) {
    auto* h = ctx().ytmHistory;
    if (!h) return;
    settingsSubheading(c, L"YouTube Music");   // brand name: the same in every language
    settingsToggle(c, L"Add to YouTube Music history",
                   L"Songs you actually listen to (half of a song longer than 30 seconds, or 4 minutes at most) are added to your Google account's YouTube Music history. Local files, radio, podcasts and private sessions are never sent.",
                   Settings::get().ytmHistoryEnabled, [](bool v) {
                       Settings::get().ytmHistoryEnabled = v;
                       if (auto* h2 = ctx().ytmHistory) {
                           h2->enabled = v;
                           if (v && !h2->connected()) toast(L"Sign in with your Google account to start sending.");
                       }
                   });

    if (h->connected()) {
        std::wstring who = toWide(h->accountName());
        if (!h->accountHandle().empty()) who += L" (" + toWide(h->accountHandle()) + L")";
        std::wstring desc;
        if (h->needsSignIn()) {
            desc = i18n::format(L"Google no longer accepts the session of {}. Nothing you play is sent until you sign in again.",
                                {who});
        } else {
            desc = i18n::format(L"You're connected as {}.", {who});
            // A Google account with several channels: the plays go to the one the sign-in chose (#3).
            desc += std::wstring(L" ") +
                    L"Your plays go to this channel's history (with several channels on the Google account, the one chosen at sign-in).";
            if (h->sentThisRun() > 0)
                desc += L" " + i18n::format(L"Songs added to the history this session: {}.", {std::to_wstring(h->sentThisRun())});
        }
        auto* row = c->add<SettingRow>(h->needsSignIn() ? L"Session expired" : std::wstring(L"YouTube Music"), desc);
        auto* out = row->control<Button>(150.f, ButtonKind::Secondary, L"Disconnect", "logout");
        out->onClick = [] {
            if (auto* h2 = ctx().ytmHistory) h2->disconnect();
            tier::syncChanged();
            toast(L"Disconnected from YouTube Music");
        };
    }

    if (!h->connected() || h->needsSignIn()) {
#ifndef __APPLE__
        auto* inRow = c->add<SettingRow>(
            L"Sign in with Google",
            L"You sign in with your Google account in a separate window. Only the session (not your password) is kept on this computer, encrypted.");
        auto* in = inRow->control<Button>(130.f, ButtonKind::Primary, L"Sign in", "user");
        in->onClick = [] { signIn(); };
#endif
        auto* pasteRow = c->add<SettingRow>(
            L"Or paste the session from a browser",
            L"If Google won't let you sign in from that window: sign in to music.youtube.com in your browser, open the developer tools (F12), pick a request to music.youtube.com in the Network tab and copy the \"cookie\" value from its request headers into this field.");
        auto* box = pasteRow->control<ui::TextBox>(320.f, ui::TextBox::Look::Field, L"Cookie header");
        box->setMasked(true);   // a session: dots on screen, nothing copied back out
        auto* vRow = c->add<SettingRow>(L"Verify the session",
                                        L"The session is checked with YouTube Music, then kept on this computer, encrypted.");
        auto* verify = vRow->control<Button>(120.f, ButtonKind::Primary, L"Verify", "check");
        auto submit = [box] {
            std::string text = toUtf8(box->text());
            box->setText(L"");
            if (text.empty()) return toast(L"Paste the Cookie header first.", true);
            connectWith(std::move(text));
        };
        verify->onClick = submit;
        box->onSubmit = [submit](const std::wstring&) { submit(); };
    }

    // Maksimum (youtube/PremiumSession): the same session signs the playback requests; said next to the sign-in.
    c->add<SettingRow>(L"Max audio quality",
                       L"While the audio quality is Max, AeroTube sends the playback request of every song it plays (YouTube Music's player request) with this Google session: that is the only way YouTube Premium's 256 kbps audio comes. High and Data saver stay without the session.");

    c->add<SettingRow>(L"Limits",
                       L"Google doesn't say what counts toward Recap: the songs show up in your history, but how Recap counts them (listening time in particular) isn't guaranteed. It uses an unofficial interface, so a change on Google's side could break it until AeroTube is updated.");
}

} // namespace st::app
