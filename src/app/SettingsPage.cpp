// Settings page and the page factory.
#include "app/AccessTier.h"
#include "app/Bpm.h"
#include "app/Accounts.h"
#include "app/Commands.h"
#include "app/LyricsService.h"
#include "app/PageWidgets.h"
#include "app/Pages.h"
#include "app/Scrobbler.h"
#include "app/YtmHistory.h"
#include "app/SettingsCards.h"
#include "app/SettingsWidgets.h"
#ifndef _WIN32
#include "app/Tray.h"   // Tray::shownInDesktop (Windows: the notification area is always there)
#endif
#include "app/Social.h"
#include "app/Source.h"
#include "app/SpotifyExport.h"
#include "app/SystemOpen.h"
#include "core/CrashHandler.h"
#include "core/I18n.h"
#include "core/Paths.h"
#include "core/Settings.h"
#include "core/Utf.h"
#include "gfx/ImageCache.h"
#include "gfx/Theme.h"
#include "player/AudioCache.h"
#include "spotify/Session.h"
#include "ui/Controls.h"
#include "ui/Popups.h"
#include "ui/TextBox.h"
#include "ui/Window.h"
#include "ytmusic/YtMusic.h"

#ifdef _WIN32
#include <shellapi.h>
#else
#include "app/WinCompat_linux.h"

#include <glib.h>   // g_get_user_special_dir: the Music folder the download texts name
#endif

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <set>
#include <string_view>

namespace st::app {

std::unique_ptr<Page> makeHomePage();
std::unique_ptr<Page> makeCollectionPage(RouteKind kind, const std::string& id);
std::unique_ptr<Page> makeSearchPage(const std::string& q);
std::unique_ptr<Page> makeLibraryPage(const std::string& id);
std::unique_ptr<Page> makeArtistPage(const std::string& id);
std::unique_ptr<Page> makeDownloadsPage();
std::unique_ptr<Page> makeStatsPage();
std::unique_ptr<Page> makeLocalFilesPage(const std::string& id);
std::unique_ptr<Page> makeRadioPage(const std::string& id);
std::unique_ptr<Page> makePodcastsPage(const std::string& id);
std::unique_ptr<Page> makeAudiobooksPage(const std::string& id);
std::unique_ptr<Page> makeSmartListPage(const std::string& id);
std::unique_ptr<Page> makeProfilePage(const std::string& id);

using gfx::accent;
using gfx::colors;
using ui::Button;
using ui::ButtonKind;
namespace type = gfx::type;

namespace {

#ifndef _WIN32
// The default download folder as Linux names it (core/Paths_linux downloadsDir, without creating it): the desktop's
// Music folder (XDG, e.g. /home/ada/Müzik) / AeroTube, written in full (the UI font's small "~" reads as a dash).
std::wstring defaultDownloadsShown() {
    const char* music = g_get_user_special_dir(G_USER_DIRECTORY_MUSIC);
    const std::string base = music && *music ? std::string(music) : std::string(g_get_home_dir()) + "/Music";
    return toWide(base + "/AeroTube");
}
#endif

uintmax_t folderSize(const std::filesystem::path& p) {
    std::error_code ec;
    uintmax_t total = 0;
    for (const auto& e : std::filesystem::recursive_directory_iterator(p, ec))
        if (e.is_regular_file(ec)) total += e.file_size(ec);
    return total;
}

// "12,3 MB" with the UI language's decimal separator (the unit is a text too: French "Mo", Russian "МБ").
std::wstring mb(uintmax_t bytes) {
    wchar_t b[32];
    swprintf(b, 32, L"%.1f", bytes / 1048576.0);
    std::wstring n = b;
    std::replace(n.begin(), n.end(), L'.', i18n::decimalSeparator());
    return i18n::format(L"{} MB", {n});
}

// The category cards in page order. The ids are the deep links (Route{Settings, <id>}: "--route settings:<id>", the
// command palette), unchanged from the sections the page had before the cards.
constexpr const char* kCardIds[] = {"tier",      "spotify", "connections", "playback", "lyrics", "audio",
                                    "appearance", "window", "keyboard",    "downloads", "local", "storage",
                                    "remote",     "jam",    "filters",     "blocklist", "about"};

bool isCardId(std::string_view id) {
    return std::any_of(std::begin(kCardIds), std::end(kCardIds), [&](const char* k) { return id == k; });
}

// Ids of the open cards, for the whole run: kept across page rebuilds and navigation. Dev: AEROTUBE_SETTINGS_OPEN =
// "all" or a comma list ("audio,keyboard") starts with those open (screenshots).
std::set<std::string>& openCards() {
    static std::set<std::string> open = [] {
        std::set<std::string> s;
        s.insert("tier");
        wchar_t buf[512];
        const DWORD n = GetEnvironmentVariableW(L"AEROTUBE_SETTINGS_OPEN", buf, 512);
        if (n == 0 || n >= 512) return s;
        const std::string v = toUtf8(std::wstring_view(buf, n));
        for (size_t i = 0; i <= v.size();) {
            size_t j = v.find(',', i);
            if (j == std::string::npos) j = v.size();
            const std::string id = v.substr(i, j - i);
            if (id == "all") s.insert(std::begin(kCardIds), std::end(kCardIds));
            else if (isCardId(id)) s.insert(id);
            i = j + 1;
        }
        return s;
    }();
    return open;
}

// Dev (screenshots): AEROTUBE_SETTINGS_SEARCH = text typed into the search box at startup, AEROTUBE_SETTINGS_SCROLL
// = DIPs to scroll down once laid out (after a deep link's jump).
std::wstring devEnv(const wchar_t* name) {
    wchar_t buf[256];
    const DWORD n = GetEnvironmentVariableW(name, buf, 256);
    return n > 0 && n < 256 ? std::wstring(buf, n) : std::wstring{};
}

class SettingsPage : public ScrollPage {
public:
    // `route`: the id of a card to open scrolled to (kCardIds: "appearance", "keyboard"...), e.g. the start route
    // "settings:appearance".
    explicit SettingsPage(std::string route = {}) : route_(std::move(route)) {
        if (isCardId(route_)) {
            focus_ = route_;
            openedByLink_ = openCards().insert(route_).second;
        }
        static bool devUsed = false;   // the dev search / scroll apply to the first Settings page only
        std::wstring devQuery;
        if (!devUsed) {
            devUsed = true;
            const std::wstring scroll = devEnv(L"AEROTUBE_SETTINGS_SCROLL");
            if (!scroll.empty()) devScroll_ = static_cast<float>(_wtof(scroll.c_str()));
            devQuery = devEnv(L"AEROTUBE_SETTINGS_SEARCH");
        }
        buildFrame();
        build();
        if (!devQuery.empty()) search_->setText(devQuery, true);
        if (ctx().session)
            ctx().session->subscribe(life_.ref(), [this] {
                Dispatcher::post([this, ref = life_.ref()] {
                    if (!ref.expired()) build();
                });
            });
        // The page takes over the Scrobbler's single change slot while it is alive (connect / disconnect).
        if (auto* sc = ctx().scrobbler)
            sc->onChanged = [this, ref = life_.ref()] {
                Dispatcher::post([this, ref] {
                    if (!ref.expired()) build();
                });
            };
        // ... and the YouTube Music history's (connected, refused, a play added).
        if (auto* yh = ctx().ytmHistory)
            yh->onChanged = [this, ref = life_.ref()] {
                Dispatcher::post([this, ref] {
                    if (!ref.expired()) build();
                });
            };
#ifndef _WIN32
        watchTray(20);
#endif
    }

#ifndef _WIN32
    // Linux: whether the desktop shows tray icons is known only once a StatusNotifierWatcher took AeroTube's icon
    // (app/Tray, asynchronous over D-Bus): a page built before that (started straight into Ayarlar) is built again
    // with the tray rows when the answer comes, looked at every 0.5 s for the page's first 10 s.
    void watchTray(int tries) {
        if (tries <= 0) return;
        Dispatcher::postDelayed(std::chrono::milliseconds(500), [this, ref = life_.ref(), tries] {
            if (ref.expired()) return;
            if (Tray::shownInDesktop() != builtWithTray_) {
                build();
                return;
            }
            watchTray(tries - 1);
        });
    }
    bool builtWithTray_ = false;
#endif

    void paint(Canvas& c) override {
        if (rect().w > 0) {
            // Deep link: once laid out, jump (no animation) to the requested card, opened by the constructor.
            if (!focus_.empty()) {
                if (auto* k = findCard(focus_); k && k->visible()) scroll_->scrollTo(std::max(0.f, contentY(k) - 24), false);
                focus_.clear();
            }
            if (devScroll_ >= 0) {
                scroll_->scrollTo(scroll_->scrollY() + devScroll_, false);
                devScroll_ = -1;
            }
        }
        ScrollPage::paint(c);
    }

    // Back / Forward restore where the page was (not its deep link); selecting the current deep link again (y = 0)
    // opens its card and scrolls to it again instead of to the top.
    void restoreScroll(float y) override {
        if (y > 0) {
            focus_.clear();
            if (openedByLink_) {   // the card is as it was when the page was left (the offset was measured so)
                openCards().erase(route_);
                if (auto* k = findCard(route_)) k->setOpen(false, false);
                updateAllLink();
            }
            openedByLink_ = false;
            ScrollPage::restoreScroll(y);
            return;
        }
        auto* k = findCard(route_);
        if (!k) {
            ScrollPage::restoreScroll(y);
            return;
        }
        if (!filtering()) {
            openCards().insert(route_);
            k->setOpen(true, false);
            updateAllLink();
        }
        focus_ = route_;
        invalidate();
    }

    // Ctrl+F (the "search" shortcut) on this page: the settings search instead of the Search page.
    bool focusSearch() override {
        if (!search_) return false;
        for (const ui::Widget* w = search_; w; w = w->parent())
            if (!w->visible()) return false;   // e.g. Now Playing covers the page
        search_->focus();
        search_->selectAll();
        search_->scrollIntoView();
        return true;
    }

private:
    // Title, search box and "Tümünü aç" - built once, so the search keeps its text and focus across rebuilds - and the
    // column the cards are (re)built into.
    void buildFrame() {
        auto* c = resetContent(0.f);
        auto* top = c->add<ui::Box>();
        top_ = top;
        auto* title = top->add<ui::Label>(L"Settings", type::displayM);
        title->setVAlign(gfx::VAlign::Center);
        all_ = top->add<Button>(ButtonKind::Link, L"Expand all");
        all_->onClick = [this] { toggleAll(); };
        search_ = top->add<ui::TextBox>(ui::TextBox::Look::Search, L"Search settings");
        search_->onChange = [this](const std::wstring& q) { setQuery(q); };
        // Esc clears the search (back to the cards as they were), a second Esc leaves the box.
        search_->onEscape = [this] {
            if (!search_->text().empty()) search_->setText({}, true);
            else if (auto* w = window()) w->setFocus(nullptr);
        };
        top->onPreferredHeight = [](float) { return gfx::metrics::compact() ? 116.f : 72.f; };
        top->onLayout = [this, title](ui::Box& b) {
            const float w = b.rect().w, h = b.rect().h;
            if (gfx::metrics::compact()) {   // a phone: the title and "Tümünü aç" above a full-width search box
                const float lw = all_->visible() ? std::ceil(all_->naturalWidth()) : 0.f;
                if (all_->visible()) all_->setRect({w - lw, 28 - 16, lw, 32});
                title->setRect({0, 0, std::max(0.f, w - lw - 16), 56});
                search_->setRect({0, h - gfx::metrics::searchH, w, gfx::metrics::searchH});
                return;
            }
            const float bw = std::clamp(w * 0.4f, 240.f, 380.f);
            search_->setRect({w - bw, h * 0.5f - gfx::metrics::searchH * 0.5f, bw, gfx::metrics::searchH});
            float x = w - bw;
            if (all_->visible()) {
                const float lw = std::ceil(all_->naturalWidth());
                x -= 20 + lw;
                all_->setRect({x, h * 0.5f - 16, lw, 32});
            }
            title->setRect({0, 0, std::max(0.f, x - 24), h});
        };
        c->add<Spacer>(28.f);
        cards_ = c->add<ui::Column>(8.f);
    }

    void build() {
        auto& s = Settings::get();
#ifndef _WIN32
        builtWithTray_ = Tray::shownInDesktop();
#endif
        filter_.forget();   // the old cards and rows die with the rebuild
        cards_->clearChildren();
        cardList_.clear();
        ui::Column* c = nullptr;

        c = card("tier", "sparkle", tier::unlocked() ? L"AeroTube Pro" : L"AeroTube Demo Free",
                 tier::unlocked() ? i18n::format(L"Full access unlocked via {}", {tier::current().accountSummary()})
                                  : L"Connect Spotify, SoundCloud, YouTube Music, Last.fm, or ListenBrainz to unlock all Pro features");
        tier::buildSettingsCard(c, rebuilder());

        c = card("spotify", "spotify-link", L"Spotify account", L"Account connection and new release notifications");
        {
            auto* sess = ctx().session;
            // Connection trouble of the account on: Spotify refused its cookie (sign in again), or Spotify can't be
            // reached right now (the session keeps trying; the music and what is on screen stay).
            if (sess && sess->loggedIn() && sess->expired()) {
                auto* row = c->add<SettingRow>(L"Spotify session expired", L"Spotify no longer accepts this session: it was signed out or has expired. Sign in again to get back to your library.");
                auto* again = row->control<Button>(160.f, ButtonKind::Primary, L"Reconnect", "spotify-link");
                again->onClick = [] {
                    if (ctx().startSpotifyLogin) ctx().startSpotifyLogin();
                };
            } else if (sess && sess->loggedIn() && sess->offline()) {
                auto* row = c->add<SettingRow>(L"Offline", L"Spotify can't be reached right now. It is tried again on its own once the connection is back; you stay signed in.");
                auto* again = row->control<Button>(140.f, ButtonKind::Secondary, L"Try again", "refresh");
                again->onClick = [] {
                    if (ctx().session) ctx().session->retryNow();
                };
            }
            if (sess && sess->loggedIn()) {
                const auto& p = sess->profile();
                const std::wstring who = toWide(p.name.empty() ? p.username : p.name);
                auto* row = c->add<SettingRow>(
                    L"Spotify account",
                    i18n::format(L"You're connected as {}. Your library, playlists and search come from Spotify; audio plays from the matching YouTube upload.",
                                 {who}));
                auto* out = row->control<Button>(120.f, ButtonKind::Secondary, L"Log out", "logout");
                out->onClick = [] {
                    if (ctx().logoutSpotify) ctx().logoutSpotify();
                };
#ifndef __ANDROID__   // desktop notifications (Android: none sent yet)
                toggle(c, L"New release notifications",
#ifdef _WIN32
                       L"Shows a Windows notification when an artist you follow releases a new album, single or EP. New releases are checked every few hours.",
#else
                       L"Shows a desktop notification when an artist you follow releases a new album, single or EP. New releases are checked every few hours.",
#endif
                       s.newReleaseNotifications, [](bool v) { Settings::get().newReleaseNotifications = v; });
#endif
            } else if (sess && sess->state() == spotify::SessionState::Connecting && sess->offline()) {
                // A saved account that couldn't connect (no network at startup): tried again, the cookie stays.
                auto* row = c->add<SettingRow>(L"Spotify", L"Spotify can't be reached right now. It is tried again on its own once the connection is back; you stay signed in.");
                auto* btn = row->control<Button>(160.f, ButtonKind::Secondary, L"Try again", "refresh");
                btn->onClick = [] {
                    if (ctx().session) ctx().session->retryNow();
                };
            } else if (sess && sess->state() == spotify::SessionState::LoggedOut && sess->expired()) {
                auto* row = c->add<SettingRow>(L"Spotify session expired", L"Spotify no longer accepts this session: it was signed out or has expired. Sign in again to get back to your library.");
                auto* btn = row->control<Button>(160.f, ButtonKind::Primary, L"Reconnect", "spotify-link");
                btn->onClick = [] {
                    if (ctx().startSpotifyLogin) ctx().startSpotifyLogin();
                };
            } else {
                const bool connecting = sess && sess->state() == spotify::SessionState::Connecting;
                auto* row = c->add<SettingRow>(
                    L"Spotify", L"Connect your Spotify account to bring in your library, playlists and search. Your password goes straight to Spotify, not to AeroTube.");
                auto* btn = row->control<Button>(160.f, ButtonKind::Primary,
                                                 connecting ? L"Connecting…" : L"Connect Spotify",
                                                 "spotify-link");
                btn->onClick = [] {
                    if (ctx().startSpotifyLogin) ctx().startSpotifyLogin();
                };
            }
            // The other accounts on this PC (Geç / Çıkış yap) and "Hesap ekle" (app/Accounts).
            accounts::buildSettingsRows(c, rebuilder());
            // The open catalog: what search, albums, artists and Home read while no Spotify account is connected.
            auto* row = c->add<SettingRow>(
                L"Catalog without Spotify",
                L"While Spotify isn't connected, search, albums, artists and Home come from here. YouTube Music: songs play from exactly that recording, with playlists and radio too. MusicBrainz: the open music database.");
            auto* seg = row->control<Segmented>(260.f, std::vector<std::wstring>{L"YouTube Music", L"MusicBrainz"},
                                                s.openCatalog == "ytmusic" ? 0 : 1);
            seg->onChange = [](int i) {
                Settings::get().openCatalog = i == 0 ? "ytmusic" : "musicbrainz";
                Settings::get().catalogChosen = true;
                Settings::get().markDirty();
                source::applyOpenCatalog();
            };
            if (spotify_export::kCanImport) {
                auto* imp = c->add<SettingRow>(
                    L"Import Spotify library",
                    L"Bring public playlists via a Spotify ID / link, or import my_spotify_data.zip without signing in.");
                auto* impBtn = imp->control<Button>(170.f, ButtonKind::Secondary, L"Import .zip…", "folder");
                impBtn->onClick = [] { spotify_export::openImport(); };
            }
        }

        c = card("connections", "link", L"Connections", L"SoundCloud, Last.fm, ListenBrainz, YouTube Music, Discord, proxy");
        buildConnections(c);
        buildPrivateSessionRows(c, rebuilder());   // Gizli oturum: when it ends (app/PrivateSessionUi.cpp)
        buildArtistEventsRows(c, rebuilder());   // concerts and upcoming releases (app/ArtistEventsUi)

        c = card("playback", "play", L"Playback", L"Audio quality, autoplay, fallback source");
        {
            // Highest first: Maksimum (YouTube Premium through the YouTube Music sign-in), Yüksek, Veri tasarrufu.
            static constexpr AudioQuality kLevels[] = {AudioQuality::Max, AudioQuality::High, AudioQuality::Normal};
            auto* row = c->add<SettingRow>(
                L"Audio quality",
                L"Max: 256 kbps (AAC / Opus) with YouTube Premium; needs the YouTube Music sign-in under Connections. High: the highest bitrate (Opus 160 / AAC 128). Data saver: at most 128 kbps AAC.");
            const AudioQuality eff = tier::effectiveQuality(s.quality);
            const int cur = eff == AudioQuality::Max ? 0 : eff == AudioQuality::High ? 1 : 2;
            auto* seg = row->control<Segmented>(
                330.f, std::vector<std::wstring>{L"Max", L"High", L"Data saver"}, cur);
            seg->onChange = [rebuild = rebuilder()](int i) {
                if ((i == 0 || i == 1) && !tier::requireUnlocked(L"High & Max Audio Quality")) {
                    Dispatcher::post([rebuild] { rebuild(); });
                    return;
                }
                Settings::get().quality = kLevels[std::clamp(i, 0, 2)];
                Settings::get().markDirty();
                if (ctx().applyQuality) ctx().applyQuality();
            };
            toggle(c, L"Preload the next song",
                   L"25 seconds before a track ends, the next song is found on YouTube and buffered for a seamless transition.",
                   s.preloadNext, [](bool v) { Settings::get().preloadNext = v; });
            toggle(c, L"Skip non-music segments",
                   L"Talk, sponsor and promo segments in music videos are skipped automatically during playback and cut from MP3 downloads, using SponsorBlock community data. The server never learns which video you're listening to.",
                   s.sponsorBlockEnabled, [](bool v) { Settings::get().sponsorBlockEnabled = v; });
            buildEndlessPlaybackRows(c, rebuilder());
            buildSmartShuffleRows(c, rebuilder());
            buildTasteRows(c, rebuilder());
            buildAltSourceRows(c, rebuilder());
            buildPreviewRows(c, rebuilder());
            buildVideoRows(c, rebuilder());
            buildAudioFocusRows(c, rebuilder());   // headphones / Bluetooth gone, calls (app/AudioFocusUi.cpp)
        }

        // Lyrics: on / off, the translation language, the online sources and their order.
        c = card("lyrics", "lyrics", L"Lyrics", L"Sources and their order, word-by-word lyrics, translation language");
        {
            toggle(c, L"Lyrics",
                   L"Synced lyrics from the sources below, in their order; .lrc files next to music files and lyrics in their tags are read first. Shown in Now Playing, the full-screen lyrics view and the mini player.",
                   s.lyricsEnabled, [](bool v) { Settings::get().lyricsEnabled = v; });
            buildLyricsTranslationRow(c);
            buildLyricsSourceRows(c, rebuilder());
        }

        // Equalizer, crossfade, output device.
        c = card("audio", "sliders", L"Audio", L"Volume normalization, crossfade, equalizer, output device");
        buildAudioRows(c, rebuilder());

#ifdef _WIN32
        c = card("appearance", "palette", L"Appearance",
                 L"Themes, accent color, corners, font, scale, Mica");
#else
        c = card("appearance", "palette", L"Appearance",
                 L"Themes, accent color, corners, font, scale");   // no Mica on Linux (3.84)
#endif
        {
            // Tema + the theme gallery, theme files, accent source + fixed color, corners, UI font (app/ThemeStudioUi.cpp).
            buildThemeStudioRows(c, rebuilder());
            toggle(c, L"Reduce motion", L"Page transitions and micro-animations happen instantly.",
                   s.reduceMotion, [](bool v) {
                       Settings::get().reduceMotion = v;
                       ui::motion::setReduced(v);
                   });
            // The seek bars (player bar, Now Playing, mini player) as a flowing wave, or a straight line
            // (ui::setFlatSeek). The wave also goes still with reduce motion or the system's animations off.
            toggle(c, L"Wavy progress bar",
#ifdef _WIN32
                   L"Playback progress flows as a wave; off, it is a straight line. With Reduce motion on, or animation effects turned off in Windows, the wave stands still.",
#else
                   L"Playback progress flows as a wave; off, it is a straight line. With Reduce motion on, or animations turned off on the desktop, the wave stands still.",
#endif
                   s.seekWave, [](bool v) {
                       Settings::get().seekWave = v;
                       ui::setFlatSeek(!v);
                       if (ctx().window) ctx().window->invalidate();
                   });
            // A soft accent light round the main window's edge while music plays (app/EdgeLight). Like the wave it
            // never shows with reduce motion or the system's animations off; off, it goes at once (a whole frame).
            toggle(c, L"Edge light", L"While music plays, a soft light in the accent color travels around the window's edge.",
                   s.edgeLight, [](bool v) {
                       Settings::get().edgeLight = v;
                       if (ctx().window) ctx().window->invalidate();
                   });
            toggle(c, L"Page transitions",
#ifdef _WIN32
                   L"Pages change with a short slide and fade; the cover of the album or playlist you open flies to its place on the new page. With Reduce motion on, or animation effects turned off in Windows, pages change instantly.",
#else
                   // The desktop's switch: gtk-enable-animations (GNOME: Erişilebilirlik › Animasyonlar).
                   L"Pages change with a short slide and fade; the cover of the album or playlist you open flies to its place on the new page. With Reduce motion on, or animations turned off on the desktop, pages change instantly.",
#endif
                   s.pageTransitions, [](bool v) { Settings::get().pageTransitions = v; });
            buildDisplayRows(c, rebuilder());   // "Arayüz ölçeği", "Liste yoğunluğu" (app/Display.cpp)
#ifdef _WIN32
            // Mica (Windows 11 22H2+) behind the main window; the mini player stays opaque. Live once the window was
            // created with it (ui::Window::backdropLive), else from the next start. Linux: no such material, no row.
            {
                using Avail = ui::Window::BackdropAvailability;
                const Avail avail = ui::Window::backdropAvailability();
                const bool live = ctx().window && ctx().window->backdropLive();
                const wchar_t* desc =
                    avail == Avail::NeedsWindows11
                        ? L"Windows 11's translucent Mica material. Not available on this version of Windows: it needs Windows 11 22H2 or later."
                    : avail == Avail::HighContrast
                        ? L"Not available while a contrast theme is on; the window stays opaque."
                    : avail == Avail::TransparencyOff
                        ? L"Not active right now because transparency effects are off in Windows (Settings › Personalization › Colors). Once they're on, the Mica background applies by itself."
                    : s.micaBackdrop && !live
                        ? L"Applies after a restart: the window background uses Windows 11's translucent Mica material and your desktop's color shows through slightly."
                        : L"The window background uses Windows 11's translucent Mica material: your desktop's color shows through slightly. Cards, menus and Now Playing stay opaque.";
                auto* mica = settingsToggle(c, L"Mica background", desc, s.micaBackdrop && avail != Avail::NeedsWindows11,
                                            [rebuild = rebuilder(), live](bool v) {
                                                Settings::get().micaBackdrop = v;
                                                if (ctx().window) ctx().window->setBackdrop(v);
                                                if (!live) rebuild();   // "Yeniden başlatınca uygulanır" note
                                            });
                mica->setEnabled(avail != Avail::NeedsWindows11);
                // Turned on in a window created without it: only a new start gets the composition swap chain. Closing
                // the window may not end AeroTube (tray, a quit still saving), so offer the restart right here.
                if (s.micaBackdrop && !live && avail != Avail::NeedsWindows11 && avail != Avail::HighContrast) {
                    auto* again = c->add<SettingRow>(L"Restart required",
                                                     L"The Mica background applies once AeroTube restarts.");
                    auto* restart = again->control<Button>(170.f, ButtonKind::Primary, L"Restart", "refresh");
                    restart->onClick = [] {
                        Settings::get().save();
                        if (ctx().restartApp) ctx().restartApp();
                    };
                }
            }
#endif
        }

#ifndef __ANDROID__   // a phone has no windows, tray, login start or global shortcuts
#ifdef _WIN32
        c = card("window", "mini-player", L"Window and system",
                 L"System tray, mini player, start with Windows");
#else
        // The tray's rows only where the desktop shows tray icons (below).
        c = card("window", "mini-player", L"Window and system",
                 Tray::shownInDesktop() ? L"System tray, mini player, start on login"
                                        : L"Mini player, start on login");
#endif
        {
#ifdef _WIN32
            toggle(c, L"Minimize to tray on close",
                   L"When you close the window, AeroTube keeps playing in the notification area. To quit completely, right-click the tray icon and choose Exit.",
                   s.closeToTray, [](bool v) { Settings::get().closeToTray = v; });
            toggle(c, L"One-color tray icon",
                   L"The icon in the notification area turns white like Windows' own icons; dark on a light taskbar.",
                   s.trayIconMono, [](bool v) {
                       Settings::get().trayIconMono = v;
                       if (ctx().applyTrayIcon) ctx().applyTrayIcon();
                   });
#else
            // Only where the desktop shows tray icons (a StatusNotifierWatcher; stock GNOME has none).
            if (Tray::shownInDesktop())
                toggle(c, L"Minimize to tray on close",
                       L"When you close the window, AeroTube keeps playing in the system tray. To quit completely, choose Exit from the tray icon's menu.",
                       s.closeToTray, [](bool v) { Settings::get().closeToTray = v; });
#endif
#ifdef _WIN32
            auto* row = c->add<SettingRow>(
                L"Mini player", L"A small always-on-top window; the main window hides. Expand takes you back to the full window, and its position is remembered.");
#else
            // Linux: the desktop places the window and keeps it in the normal stacking (3.84).
            auto* row = c->add<SettingRow>(
                L"Mini player", L"A small window; the main window hides. Expand takes you back to the full window.");
#endif
            auto* open = row->control<Button>(100.f, ButtonKind::Secondary, L"Open", "mini-player");
            open->onClick = [] {
                if (ctx().openMiniPlayer) ctx().openMiniPlayer();
            };
#ifdef _WIN32
            // The taskbar button's progress (winshell::ThumbBar); Linux has no taskbar progress of its own.
            toggle(c, L"Show progress on the taskbar",
                   L"The playing song's position shows on the taskbar button: green while playing, yellow when paused.",
                   s.taskbarProgress, [](bool v) { Settings::get().taskbarProgress = v; });
#endif
            buildSongNotificationRow(c, rebuilder());   // app/SongNotifier.cpp
            buildStartupRows(c, rebuilder());
        }

#ifdef _WIN32
        c = card("keyboard", "keyboard", L"Keyboard shortcuts", L"In-app and global shortcuts");
#else
        // Global shortcuts only where the desktop offers them (app/SystemSettings.cpp, buildShortcutRows).
        c = card("keyboard", "keyboard", L"Keyboard shortcuts",
                 commands::globalHotkeysAvailable() ? L"In-app and global shortcuts"
                                                    : L"In-app shortcuts");
#endif
        buildShortcutRows(c, rebuilder());
#endif

        c = card("downloads", "download", L"Downloads and offline", L"Download quality, folder, offline sync");
        {
#ifdef _WIN32
            auto* row = c->add<SettingRow>(
                L"Download quality",
                L"Songs are downloaded from YouTube and converted to real MP3s (Music\\AeroTube\\Artist\\Album). Higher quality = bigger files. \"Original\" saves them as m4a without converting.");
#else
            auto* row = c->add<SettingRow>(
                L"Download quality",
                i18n::format(L"Songs are downloaded from YouTube and converted to real MP3s ({}/Artist/Album). Higher quality = bigger files. \"Original\" saves them as m4a without converting.",
                             {defaultDownloadsShown()}));
#endif
            const int cur = s.downloadMp3Kbps == 0 ? 3 : s.downloadMp3Kbps >= 320 ? 0 : s.downloadMp3Kbps >= 256 ? 1 : 2;
            // Bit rates are not words; only "Orijinal" is a text.
            auto* seg = row->control<Segmented>(
                320.f, std::vector<std::wstring>{L"MP3 320", L"256", L"192", L"Original"}, cur);
            seg->onChange = [](int i) {
                static const int kbps[] = {320, 256, 192, 0};
                Settings::get().downloadMp3Kbps = kbps[i];
                Settings::get().markDirty();
            };
            toggle(c, L"Add lyrics to downloads",
                   L"Lyrics are written into the MP3's tags; synced lyrics are also saved next to the file as an .lrc file with the same name.",
                   s.lyricsInDownloads, [](bool v) { Settings::get().lyricsInDownloads = v; });
#ifndef __ANDROID__   // the app's own Music folder (a file manager shows it under Android/data): no row
#ifdef _WIN32
            auto* row2 = c->add<SettingRow>(
                L"Download folder", L"Default: Music\\AeroTube. Files are saved in Artist/Album subfolders with cover art and tags.");
#else
            auto* row2 = c->add<SettingRow>(
                L"Download folder",
                i18n::format(L"Default: {}. Files are saved in Artist/Album subfolders with cover art and tags.",
                             {defaultDownloadsShown()}));
#endif
            auto* open = row2->control<Button>(140.f, ButtonKind::Secondary, L"Open folder", "folder");
            open->onClick = [] {
                const auto& st = Settings::get();
                std::filesystem::path p = st.downloadsDir.empty() ? paths::downloadsDir() : std::filesystem::path(toWide(st.downloadsDir));
                std::error_code ec;
                std::filesystem::create_directories(p, ec);
                openPath(p.wstring());
            };
#endif
            buildDownloadSyncRows(c, rebuilder());
        }

#ifndef __ANDROID__   // ponytail: music folders need Android's folder picker (ui/Platform_android.cpp: no file dialogs yet)
        c = card("local", "folder", L"Local music", L"Music folders and scanning");
        buildLocalFilesSection(c, rebuilder());
        bpm::buildSettingsRows(c, rebuilder());   // Tempo (BPM) analizi (app/Bpm)
#endif

        c = card("storage", "cache", L"Library and storage", L"Library file, cache, crash reports");
        {
            auto& lib = ctx().library;
            const auto count = [](size_t n) { return static_cast<long long>(n); };
            // The four counts, each with its own plural form: "12 beğeni, 3 çalma listesi, 4 albüm, 5 sanatçı".
            auto* row = c->add<SettingRow>(
                L"Your library is on this computer",
                i18n::format(L"{}, {}, {}, {}. No account needed; everything is stored in library.json.",
                             {i18n::plural(L"{} liked song", L"{} liked songs", count(lib.liked().size())),
                              i18n::plural(L"{} playlist", L"{} playlists", count(lib.playlists().size())),
                              i18n::plural(L"{} album", L"{} albums", count(lib.albums().size())),
                              i18n::plural(L"{} artist", L"{} artists", count(lib.artists().size()))}));
#ifndef __ANDROID__   // the app's private storage: no file manager opens it
            auto* open = row->control<Button>(140.f, ButtonKind::Secondary, L"Open folder", "folder");
            open->onClick = [] { openPath(paths::appData().wstring()); };
#endif

            const auto images = folderSize(paths::imageCacheDir());
            const auto catalogCache = folderSize(paths::cacheDir() / L"mb") + ytm::diskCacheBytes();   // + YouTube Music's pages
            const auto memory = gfx::ImageCache::get().memoryBytes();
            // Three sizes: "Kapaklar 12,3 MB, katalog 1,5 MB. Bellekte 30,1 MB görsel." (disk: covers, catalog; RAM)
            auto* row2 = c->add<SettingRow>(L"Cache",
                                            i18n::format(L"Covers {}, catalog {}. {} of images in memory.",
                                                         {mb(images), mb(catalogCache), mb(memory)}));
            const int dumps = crash::dumpCount();
            // {} = the first sentence: "Kayıtlı rapor yok." / "3 rapor."
            auto* row3 = c->add<SettingRow>(
                L"Crash reports",
#ifdef _WIN32
                i18n::format(L"{} If AeroTube crashes, a .dmp file is saved here and never sent anywhere. You can share it when reporting a problem.",
#else
                // core/CrashHandler_linux.cpp writes a text report (.log): the signal, the stack, the threads.
                i18n::format(L"{} If AeroTube crashes, a .log file is saved here and never sent anywhere. You can share it when reporting a problem.",
#endif
                             {dumps == 0 ? std::wstring(L"No saved reports.")
                                         : i18n::plural(L"{} report.", L"{} reports.", dumps)}));
#ifndef __ANDROID__
            auto* crashes = row3->control<Button>(140.f, ButtonKind::Secondary, L"Open folder", "folder");
            crashes->onClick = [] { openPath(crash::dumpDir().wstring()); };
#else
            (void)row3;
#endif

            auto* clr = row2->control<Button>(120.f, ButtonKind::Secondary, L"Clear", "trash");
            clr->onClick = [this] {
                std::error_code ec;
                for (const auto& e : std::filesystem::directory_iterator(paths::imageCacheDir(), ec)) std::filesystem::remove(e.path(), ec);
                gfx::ImageCache::get().clear();
                ytm::clearDiskCache();   // YouTube Music's saved pages go with the covers
                ytm::clearCache();
                toast(L"Image cache cleared");
                Dispatcher::post([this, ref = life_.ref()] {
                    if (!ref.expired()) build();
                });
            };
            buildSongCacheRows(c);
        }

#ifndef __ANDROID__   // the app is already on the phone
        c = card("remote", "wifi", L"Phone remote", L"Control AeroTube from your phone on the same network");
        buildRemoteSection(c, rebuilder());
#endif

        c = card("jam", "users", L"Listen together", L"Display name, MQTT server, privacy");
        buildJamRows(c, rebuilder());

        c = card("filters", "filter", L"Content filters", L"AI music, explicit content, genres");
        buildContentFilterRows(c, rebuilder());

        c = card("blocklist", "error", L"Blocklist", L"Blocked songs and artists");
        buildBlacklistSection(c, rebuilder());
        buildSnoozeSection(c, rebuilder());   // Ertelenenler: songs snoozed for 30 days (app/PlaybackSettings.cpp)

        c = card("about", "info", L"About", L"Version, author, updates");
        buildAboutSection(c, rebuilder());

        updateAllLink();
        if (filtering()) applyFilter();
        contentReady();
    }

    // Song cache (player/AudioCache): its size limit, what it holds and "Temizle". File work runs on a worker; the page
    // is built again once it is done.
    void buildSongCacheRows(ui::Column* c) {
        auto* cache = ctx().audioCache;
        if (!cache) return;
        if (!cache->loaded())   // opened right at startup: the counts once the index is read
            async(Priority::Low, life_.ref(), [cache] { cache->load(); }, [this](Result<Unit>) { build(); });
        auto* row = c->add<SettingRow>(
            L"Song cache",
            L"Songs that loaded completely while playing are kept on this computer: played again, they start right away, even without internet. At the limit, the ones not played for the longest are removed first. Songs you downloaded take no space here.");
        static const int kLimits[] = {0, 500, 1024, 2048, 5120};
        const int mbNow = Settings::get().audioCacheMb;
        int cur = 0;   // a hand-edited limit shows as the nearest step
        for (int i = 1; i < 5; ++i)
            if (std::abs(kLimits[i] - mbNow) < std::abs(kLimits[cur] - mbNow)) cur = i;
        auto gb = [](int n) { return i18n::format(L"{} GB", {std::to_wstring(n)}); };
        auto* seg = row->control<Segmented>(
            300.f, std::vector<std::wstring>{L"Off", i18n::format(L"{} MB", {L"500"}), gb(1), gb(2), gb(5)}, cur);
        seg->onChange = [this, cache](int i) {
            const int mb = kLimits[std::clamp(i, 0, 4)];
            Settings::get().audioCacheMb = mb;
            Settings::get().markDirty();
            cache->setLimit(int64_t{mb} << 20);
            // A lower limit evicts at once; "Kapalı" empties the cache.
            async(Priority::Low, life_.ref(), [cache] { cache->trim(); }, [this](Result<Unit>) { build(); });
        };
        const auto st = cache->stats();
        auto* row2 = c->add<SettingRow>(
            L"Songs in the cache",
            st.count == 0 ? std::wstring(L"No songs yet.")
                          : i18n::format(L"{} · {} used.", {i18n::plural(L"{} song", L"{} songs", st.count), mb(static_cast<uintmax_t>(st.bytes))}));
        auto* clr = row2->control<Button>(120.f, ButtonKind::Secondary, L"Clear", "trash");
        clr->setEnabled(st.count > 0);
        clr->onClick = [this, cache] {
            async(Priority::Low, life_.ref(), [cache] { cache->clear(); }, [this](Result<Unit>) {
                toast(L"Song cache cleared");
                build();
            });
        };
    }

    // ---- Cards --------------------------------------------------------------------------------------------------

    // Adds a card (open if it was open before) and returns the column its rows go into.
    ui::Column* card(const char* id, const char* icon, std::wstring title, std::wstring summary) {
        auto* k = cards_->add<SettingsCard>(id, icon, std::move(title), std::move(summary), openCards().count(id) > 0);
        cardList_.push_back(k);
        k->onToggle = [this, k](bool open) {
            // While searching, a card opens / closes for this search only.
            if (!filtering()) {
                if (open) openCards().insert(k->id());
                else openCards().erase(k->id());
            }
            k->setOpen(open, true, true);
            updateAllLink();
        };
        k->onOpened = [this, k, ref = life_.ref()] {
            Dispatcher::post([this, k, ref] {
                if (!ref.expired() && std::find(cardList_.begin(), cardList_.end(), k) != cardList_.end()) revealCard(k);
            });
        };
        k->onHeightChanged = [this] { scroll_->contentChanged(); };
        return k->body();
    }

    SettingsCard* findCard(std::string_view id) const {
        for (auto* k : cardList_)
            if (k->id() == id) return k;
        return nullptr;
    }

    // Top of `w` in the ScrollView's content coordinates.
    float contentY(const ui::Widget* w) const {
        const ui::Widget* content = scroll_->content();
        return w->toWindow(w->rect()).y - content->toWindow(content->rect()).y;
    }

    // A card the user just opened: scroll the least so that its header and as much of its body as fits are visible.
    void revealCard(SettingsCard* k) {
        const float h = std::min(k->rect().h, scroll_->viewport().h - 96);
        scroll_->revealRect({0, contentY(k), k->rect().w, std::max(SettingsCard::kHeaderH, h)});
    }

    void toggleAll() {
        const bool open = std::any_of(cardList_.begin(), cardList_.end(), [](auto* k) { return !k->isOpen(); });
        for (auto* k : cardList_) {
            if (open) openCards().insert(k->id());
            else openCards().erase(k->id());
            k->setOpen(open, true);
        }
        updateAllLink();
    }

    void updateAllLink() {
        const bool anyClosed = std::any_of(cardList_.begin(), cardList_.end(), [](auto* k) { return !k->isOpen(); });
        all_->setLabel(anyClosed ? L"Expand all" : L"Collapse all");
        all_->setVisible(!filtering());
        top_->requestLayout();
    }

    // ---- Search -------------------------------------------------------------------------------------------------

    bool filtering() const { return !words_.empty(); }

    void setQuery(const std::wstring& q) {
        auto words = settingsQueryWords(q);
        if (words == words_) return;
        const bool was = filtering();
        words_ = std::move(words);
        applyFilter();
        if (!was && filtering()) scroll_->scrollTo(0, false);   // the results start under the search box
    }

    // Filters the cards for the current words; without words, back to the cards as they were (open / closed).
    void applyFilter() {
        filter_.restore(cards_, cardList_);
        if (empty_) {
            col_->removeChild(empty_);
            empty_ = nullptr;
        }
        if (!filtering()) {
            for (auto* k : cardList_) k->setOpen(openCards().count(k->id()) > 0, false);
        } else {
            const int shown = filter_.apply(cardList_, words_);
            for (auto* k : cardList_)
                if (k->visible()) k->setOpen(true, false);
            if (shown == 0)
                empty_ = col_->add<MessagePanel>(
                    "search", L"No results",
                    i18n::format(L"No setting matches \"{}\". Try another word.", {search_->text()}));
        }
        updateAllLink();
        scroll_->contentChanged();
        invalidate();
    }

    // SoundCloud account + Last.fm / ListenBrainz scrobbling + YouTube Music + Discord + proxy (app/ProxySettings).
    void buildConnections(ui::Column* c) {
        auto& s = Settings::get();
        buildSoundCloudRows(c, rebuilder());   // SoundCloud account, fallback & library import (app/SoundCloudUi.cpp)
        toggle(c, L"Scrobble your plays",
               L"Songs over 30 seconds are scrobbled to Last.fm and ListenBrainz once you've listened to half of them (or 4 minutes, whichever comes first).",
               s.scrobbleEnabled, [](bool v) {
                   Settings::get().scrobbleEnabled = v;
                   if (ctx().scrobbler) ctx().scrobbler->enabled = v;
               });

        if (auto* sc = ctx().scrobbler) {
            settingsSubheading(c, L"Last.fm");   // brand names: the same in every language
            if (sc->lastfmConnected()) {
                auto* row = c->add<SettingRow>(
                    L"Last.fm", i18n::format(L"You're connected as {}. What you play is scrobbled to your Last.fm profile.",
                                             {toWide(sc->lastfmUser())}));
                auto* out = row->control<Button>(150.f, ButtonKind::Secondary, L"Disconnect", "logout");
                out->onClick = [] {
                    if (ctx().scrobbler) ctx().scrobbler->lastfmDisconnect();
                    tier::syncChanged();
                    toast(L"Disconnected from Last.fm");
                };
            } else {
                auto* keyRow = c->add<SettingRow>(
                    L"Last.fm API key",
                    L"Create a free API account at last.fm/api/account/create and paste the \"API key\" value here.");
                auto* key = keyRow->control<ui::TextBox>(320.f, ui::TextBox::Look::Field, L"API key");
                key->setText(toWide(sc->lastfmApiKey()));
                auto* secRow = c->add<SettingRow>(
                    L"Last.fm shared secret",
                    L"The \"Shared secret\" value from the same page. Stored encrypted on this computer.");
                auto* secret = secRow->control<ui::TextBox>(
                    320.f, ui::TextBox::Look::Field,
                    sc->lastfmHasSecret() ? L"Saved (type to change)" : L"Shared secret");
                auto* linkRow = c->add<SettingRow>(
                    L"Connect to Last.fm",
                    L"The Last.fm authorization page opens in your browser. After clicking \"Yes, allow access\", come back here and click \"Done\".");
                auto* link = linkRow->control<Button>(120.f, ButtonKind::Primary, L"Connect", "external-link");
                link->onClick = [key, secret] {
                    auto* sc2 = ctx().scrobbler;
                    if (!sc2) return;
                    sc2->lastfmSetKeys(toUtf8(key->text()), toUtf8(secret->text()));
                    sc2->lastfmBeginAuth([](std::string url, std::string err) {
                        // `err` is a message for the user: Scrobbler translates it where it is produced.
                        if (!err.empty()) return toast(toWide(err), true);
                        sysopen::url(url);
                        toast(L"Allow access in your browser, then click \"Done\".");
                    });
                };
                if (sc->lastfmAuthPending()) {
                    auto* okRow = c->add<SettingRow>(
                        L"Waiting for approval", L"If you've allowed access on the Last.fm page, finish connecting.");
                    auto* ok = okRow->control<Button>(130.f, ButtonKind::Primary, L"Done", "check");
                    ok->onClick = [] {
                        if (auto* sc2 = ctx().scrobbler)
                            sc2->lastfmFinishAuth([](bool done, std::string err) {
                                if (done) {
                                    tier::syncChanged();
                                    toast(i18n::format(
                                        L"Connected to Last.fm as {}",
                                        {toWide(ctx().scrobbler ? ctx().scrobbler->lastfmUser() : std::string{})}));
                                } else {
                                    toast(toWide(err), true);
                                }
                            });
                    };
                }
            }

            settingsSubheading(c, L"ListenBrainz");
            if (sc->listenbrainzConnected()) {
                auto* row = c->add<SettingRow>(
                    L"ListenBrainz",
                    i18n::format(L"You're connected as {}. What you play is submitted to your ListenBrainz profile.",
                                 {toWide(sc->listenbrainzUser())}));
                auto* out = row->control<Button>(150.f, ButtonKind::Secondary, L"Disconnect", "logout");
                out->onClick = [] {
                    if (ctx().scrobbler) ctx().scrobbler->listenbrainzDisconnect();
                    tier::syncChanged();
                    toast(L"Disconnected from ListenBrainz");
                };
            } else {
                auto* tokRow = c->add<SettingRow>(
                    L"ListenBrainz user token",
                    L"Paste the \"User token\" value from listenbrainz.org/settings. Once verified, it's stored encrypted on this computer.");
                auto* tok = tokRow->control<ui::TextBox>(320.f, ui::TextBox::Look::Field, L"User token");
                auto* vRow =
                    c->add<SettingRow>(L"Connect to ListenBrainz", L"The token is verified with ListenBrainz.");
                auto* verify = vRow->control<Button>(120.f, ButtonKind::Primary, L"Verify", "check");
                auto submit = [tok] {
                    if (auto* sc2 = ctx().scrobbler)
                        sc2->listenbrainzSetToken(toUtf8(tok->text()), [](bool ok, std::string userOrError) {
                            if (ok) {
                                tier::syncChanged();
                                toast(i18n::format(L"Connected to ListenBrainz as {}", {toWide(userOrError)}));
                            } else {
                                toast(toWide(userOrError), true);
                            }
                        });
                };
                verify->onClick = submit;
                tok->onSubmit = [submit](const std::wstring&) { submit(); };
            }
        }

        buildYtmHistoryRows(c, rebuilder());   // the YouTube Music history (app/YtmHistoryUi.cpp)
        buildYtmSyncRows(c, rebuilder());      // its sync of likes and playlists (app/YtmSyncUi.cpp)

#ifndef __ANDROID__   // Discord Rich Presence talks to the desktop client over its local IPC socket
        settingsSubheading(c, L"Discord");
        toggle(c, L"Show on Discord",
               L"The current song shows on your Discord profile as \"Listening to\". Does nothing if Discord isn't running.",
               s.discordEnabled, [](bool v) {
                   Settings::get().discordEnabled = v;
                   if (ctx().syncDiscord) ctx().syncDiscord();
               });
        auto* dRow = c->add<SettingRow>(
            L"Discord application ID",
            L"Create an application at discord.com/developers/applications (its name shows on your profile as \"Listening to …\") and paste its Application ID. Leave it empty to keep the Discord status off.");
        // "Application ID" is the field's name on Discord's (English) developer site; a translation may keep it.
        auto* appId = dRow->control<ui::TextBox>(320.f, ui::TextBox::Look::Field, L"Application ID");
        appId->setText(toWide(s.discordAppId));
        // A complete id (17-20 digits) or empty is applied as soon as it is pasted/typed; Enter also reports errors.
        auto apply = [](const std::wstring& raw, bool report) {
            std::wstring v = raw;
            std::erase_if(v, [](wchar_t ch) { return ch == L' ' || ch == L'\t'; });
            const bool digits = std::all_of(v.begin(), v.end(), [](wchar_t ch) { return ch >= L'0' && ch <= L'9'; });
            if (!v.empty() && (!digits || v.size() < 17 || v.size() > 20)) {
                if (report) toast(L"Invalid Application ID: it must be a 17–20 digit number.", true);
                return;
            }
            auto& st = Settings::get();
            const std::string id = toUtf8(v);
            if (st.discordAppId != id) {
                st.discordAppId = id;
                st.markDirty();
                if (ctx().syncDiscord) ctx().syncDiscord();
            }
            if (report) toast(v.empty() ? L"Discord status turned off" : L"Discord application ID saved");
        };
        appId->onChange = [apply](const std::wstring& v) { apply(v, false); };
        appId->onSubmit = [apply](const std::wstring& v) { apply(v, true); };
#endif

        buildProxyRows(c, rebuilder());
    }

    // "Dil": a menu of the UI languages ("" = Windows' display language). The running language never changes; when
    // the choice differs from it, a second row offers "Yeniden başlat".
    // The language of the lyrics translation ("Çeviri" in Now Playing and the full-screen lyrics). Applies at once:
    // the lyrics views follow it as they paint.
    void buildLyricsTranslationRow(ui::Column* c) {
        const std::string chosen = Settings::get().lyricsTranslateTo;
        auto* row = c->add<SettingRow>(
            L"Lyrics translation language",
            L"The Translation button in the lyrics shows each line's translation into this language below it; it's hidden when the lyrics already are in this language. Spotify's own translation is used when there is one, otherwise Google Translate.");
        auto* pick = row->control<Button>(200.f, ButtonKind::Secondary,
                                          chosen.empty() ? L"App language" : lyricsTranslationLanguageName(chosen),
                                          "chevron-down");
        pick->setDropdown(true);
        pick->onClick = [this, pick] {
            const std::string cur = Settings::get().lyricsTranslateTo;
            auto choose = [this](std::string code) {
                return [this, code] {
                    Settings::get().lyricsTranslateTo = code;
                    Settings::get().markDirty();
                    rebuilder()();
                };
            };
            std::vector<ui::MenuItem> items;
            ui::MenuItem follow{L"App language", "settings", L"", choose("")};
            follow.checked = cur.empty();
            items.push_back(std::move(follow));
            items.push_back(ui::MenuItem::sep());
            for (const auto& l : lyrics::targetLanguages()) {
                ui::MenuItem it{l.name, "", L"", choose(l.code)};
                it.checked = cur == l.code;
                items.push_back(std::move(it));
            }
            const gfx::Rect r = pick->toWindow(pick->rect());
            ui::Menu::open(ctx().window, {r.x, r.bottom() + 4}, std::move(items));
        };
    }

    void toggle(ui::Column* c, const wchar_t* title, const wchar_t* desc, bool value, std::function<void(bool)> apply) {
        settingsToggle(c, title, desc, value, std::move(apply));
    }

    // For the feature rows: rebuild the page after the current event (the clicked row is deleted by it).
    std::function<void()> rebuilder() {
        return [this, ref = life_.ref()] {
            Dispatcher::post([this, ref] {
                if (!ref.expired()) build();
            });
        };
    }

    std::string route_;               // the deep link this page was opened with ("" = none)
    std::string focus_;               // card to jump to at the next paint
    bool openedByLink_ = false;       // the deep link opened its card (it was closed)
    float devScroll_ = -1;            // AEROTUBE_SETTINGS_SCROLL, applied at the first paint
    ui::Box* top_ = nullptr;          // title, "Tümünü aç", search box
    Button* all_ = nullptr;
    ui::TextBox* search_ = nullptr;
    ui::Column* cards_ = nullptr;     // rebuilt by build()
    std::vector<SettingsCard*> cardList_;
    std::vector<std::wstring> words_; // folded search words (empty = no search)
    SettingsSearch filter_;
    MessagePanel* empty_ = nullptr;   // "Sonuç yok"
};

} // namespace

std::unique_ptr<Page> createPage(const Route& route) {
    switch (route.kind) {
    case RouteKind::Home: return makeHomePage();
    case RouteKind::Search: return makeSearchPage(route.id);
    case RouteKind::Library: return makeLibraryPage(route.id);
    case RouteKind::Liked: return makeCollectionPage(RouteKind::Liked, route.id);
    case RouteKind::Playlist: return makeCollectionPage(RouteKind::Playlist, route.id);
    case RouteKind::Album: return makeCollectionPage(RouteKind::Album, route.id);
    case RouteKind::Artist: return makeArtistPage(route.id);
    case RouteKind::Downloads: return makeDownloadsPage();
    case RouteKind::Settings: return std::make_unique<SettingsPage>(route.id);
    case RouteKind::Stats: return makeStatsPage();
    case RouteKind::LocalFiles: return makeLocalFilesPage(route.id);
    case RouteKind::Radio: return makeRadioPage(route.id);
    case RouteKind::Podcasts: return makePodcastsPage(route.id);
    case RouteKind::Audiobooks: return makeAudiobooksPage(route.id);
    case RouteKind::SmartList: return makeSmartListPage(route.id);
    case RouteKind::NewReleases: return makeNewReleasesPage();
    case RouteKind::Profile: return makeProfilePage(route.id);
    }
    return makeHomePage();
}

} // namespace st::app
