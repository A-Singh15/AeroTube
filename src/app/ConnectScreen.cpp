#include "app/ConnectScreen.h"

#include "app/Accounts.h"
#include "app/SettingsWidgets.h"
#include "app/SoundCloudAccount.h"
#include "app/Source.h"
#include "app/SpotifyExport.h"
#include "app/SystemOpen.h"
#include "app/WinShell.h"
#include "core/I18n.h"
#include "core/Settings.h"
#include "core/Utf.h"
#include "gfx/Corners.h"
#include "gfx/Theme.h"
#include "spotify/Auth.h"
#include "spotify/Session.h"
#include "ui/Controls.h"
#include "ui/TextBox.h"
#include "ui/Window.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace st::app {

using gfx::accent;
using gfx::colors;
using gfx::Rect;
using ui::Button;
using ui::ButtonKind;
using ui::TextBox;
namespace type = gfx::type;

namespace {

void explore(const char* catalog) {
    auto& s = Settings::get();
    if (s.openCatalog != catalog || !s.catalogChosen) {
        s.openCatalog = catalog;
        s.catalogChosen = true;
        s.markDirty();
    }
    source::applyOpenCatalog(true);
    if (ctx().showConnect) ctx().showConnect(false);
}

struct TabCopy {
    const wchar_t* eyebrow;
    const wchar_t* title;
    const wchar_t* desc;
};

TabCopy copyFor(int tab) {
    switch (tab) {
    case 0:
        return {
            L"PRO UNLOCK · SPOTIFY COOKIE SIGN-IN",
            L"Sign in with your Spotify sp_dc cookie",
            L"Log in to open.spotify.com in your browser, open DevTools (F12) → Application / Storage → Cookies, copy sp_dc and paste it below. Signing in unlocks full AeroTube Pro access.",
        };
    case 1:
        return {
            L"NO SIGN-IN · PUBLIC PLAYLIST IMPORT",
            L"Input your Spotify ID",
            L"Enter a Spotify username, profile link, or playlist / album ID. Public playlists are matched directly into your active catalog.",
        };
    case 2:
        return {
            L"OFFLINE ARCHIVE · FULL LIBRARY",
            L"Import my_spotify_data.zip",
            L"Select Spotify's Account Data zip (or JSON files) to import liked songs, private playlists, saved albums and followed artists.",
        };
    default:
        return {
            L"PRO UNLOCK · SOUNDCLOUD ACCOUNT",
            L"Connect SoundCloud",
            L"Enter your SoundCloud username, profile link, or oauth_token cookie to unlock AeroTube Pro, direct SoundCloud playback, and library import.",
        };
    }
}

} // namespace

gfx::TextOptions ConnectScreen::wrapCentered(int maxLines) {
    gfx::TextOptions o;
    o.wrap = true;
    o.maxLines = maxLines;
    o.align = gfx::TextAlign::Center;
    return o;
}

gfx::TextOptions ConnectScreen::wrapLeft(int maxLines) {
    gfx::TextOptions o;
    o.wrap = true;
    o.maxLines = maxLines;
    return o;
}

ConnectScreen::ConnectScreen()
    : brand_(L"AeroTube", type::body.withSize(20).withWeight(700)),
      versionBadge_(L"V2.0", type::monoLabel.withSize(10).withWeight(700)),
      heroPre_(L"Welcome to ", type::displayL.withSize(40)),
      heroBrand_(L"AeroTube.", type::displayL.withSize(40).withWeight(300)),
      subtitle_(L"Your music library, streamed via YouTube with zero ads. Connect with Spotify below or jump straight into an open catalog.",
                type::bodyL, wrapCentered(3)),
      panelEyebrow_(copyFor(0).eyebrow, type::monoLabel),
      panelTitle_(copyFor(0).title, type::sectionTitle.withSize(17)),
      panelDesc_(copyFor(0).desc, type::caption, wrapLeft(4)),
      altLabel_(L"OR EXPLORE IN DEMO FREE · STANDARD QUALITY", type::monoLabel) {
    std::vector<std::wstring> tabNames{L"Cookie Sign-In", L"Spotify ID"};
    tabOrder_ = {Tab::Cookie, Tab::SpotifyId};
    if (spotify_export::kCanImport) {
        tabNames.push_back(L"Zip Import");
        tabOrder_.push_back(Tab::ZipImport);
    }
    tabNames.push_back(L"SoundCloud");
    tabOrder_.push_back(Tab::SoundCloud);
    tabs_ = add<Segmented>(std::move(tabNames), 0);
    tabs_->onChange = [this](int i) {
        if (i >= 0 && static_cast<size_t>(i) < tabOrder_.size()) setTab(tabOrder_[static_cast<size_t>(i)], true);
    };

    // Tab 0: Spotify sp_dc cookie sign-in + browser login option
    cookieBox_ = add<TextBox>(TextBox::Look::Field, L"Paste sp_dc cookie value (or sp_dc=…)");
    cookieBox_->setMasked(true);
    cookieBox_->onChange = [this](const std::wstring&) { cookieBox_->setError(false); };
    cookieBox_->onSubmit = [this](const std::wstring&) { submitCookie(); };

    cookieBtn_ = add<Button>(ButtonKind::Primary, L"Connect with Cookie", "check");
    cookieBtn_->onClick = [this] { submitCookie(); };

    browserBtn_ = add<Button>(ButtonKind::Ghost, L"Or sign in via Spotify browser window", "spotify-link");
    browserBtn_->onClick = [] {
        if (ctx().startSpotifyLogin) ctx().startSpotifyLogin();
    };

    // Tab 1: Input Spotify ID
    idBox_ = add<TextBox>(TextBox::Look::Field, L"Spotify user ID, profile link, or playlist ID…");
    if (!Settings::get().spotifyUserId.empty()) idBox_->setText(toWide(Settings::get().spotifyUserId));
    idBox_->onChange = [this](const std::wstring&) { idBox_->setError(false); };
    idBox_->onSubmit = [this](const std::wstring&) { submitSpotifyId(); };

    idBtn_ = add<Button>(ButtonKind::Primary, L"Continue with Spotify ID", "spotify-link");
    idBtn_->onClick = [this] { submitSpotifyId(); };

    // Tab 2: Import my_spotify_data.zip
    importBtn_ = add<Button>(ButtonKind::Primary, L"Choose my_spotify_data.zip…", "folder");
    importBtn_->setVisible(spotify_export::kCanImport);
    importBtn_->onClick = [] {
        if (ctx().showConnect) ctx().showConnect(false);
        auto& s = Settings::get();
        if (!s.catalogChosen) {
            s.catalogChosen = true;
            s.markDirty();
        }
        spotify_export::openImport();
    };

    // Tab 3: Connect SoundCloud (handle, profile URL, or oauth_token)
    scBox_ = add<TextBox>(TextBox::Look::Field, L"soundcloud.com/user or oauth_token");
    scBox_->onChange = [this](const std::wstring&) { scBox_->setError(false); };
    scBox_->onSubmit = [this](const std::wstring&) { submitSoundCloud(); };

    scBtn_ = add<Button>(ButtonKind::Primary, L"Connect SoundCloud", "link");
    scBtn_->onClick = [this] { submitSoundCloud(); };

    scOpenBtn_ = add<Button>(ButtonKind::Ghost, L"Open soundcloud.com in browser", "external-link");
    scOpenBtn_->onClick = [] { sysopen::url("https://soundcloud.com/"); };

    // Bottom open catalogs
    ytm_ = add<Button>(ButtonKind::Secondary, L"YouTube Music", "youtube-source");
    ytm_->setTooltip(L"Browse YouTube Music catalog (charts, playlists, albums, artists)");
    ytm_->onClick = [] { explore("ytmusic"); };

    skip_ = add<Button>(ButtonKind::Secondary, L"MusicBrainz", "music-note");
    skip_->setTooltip(L"Browse open MusicBrainz and ListenBrainz data");
    skip_->onClick = [] { explore("musicbrainz"); };

    if (ctx().session) {
        ctx().session->subscribe(life_.ref(), [this] { syncSessionState(); });
    }
    if (ctx().soundcloud) {
        ctx().soundcloud->onChanged = [this, ref = life_.ref()] {
            if (!ref.expired()) syncSessionState();
        };
    }
    setTab(Tab::Cookie, false);
    syncSessionState();
}

void ConnectScreen::setTab(Tab t, bool focusInput) {
    if (t == Tab::ZipImport && !spotify_export::kCanImport) t = Tab::Cookie;
    tab_ = t;
    const auto copy = copyFor(static_cast<int>(t));
    panelEyebrow_.setText(copy.eyebrow);
    panelTitle_.setText(copy.title);
    panelDesc_.setText(copy.desc);

    const bool isCookie = t == Tab::Cookie;
    const bool isId = t == Tab::SpotifyId;
    const bool isZip = t == Tab::ZipImport && spotify_export::kCanImport;
    const bool isSc = t == Tab::SoundCloud;

    cookieBox_->setVisible(isCookie);
    cookieBtn_->setVisible(isCookie);
    browserBtn_->setVisible(isCookie);
    idBox_->setVisible(isId);
    idBtn_->setVisible(isId);
    importBtn_->setVisible(isZip);
    scBox_->setVisible(isSc);
    scBtn_->setVisible(isSc);
    scOpenBtn_->setVisible(isSc);

    requestLayout();
    invalidate();
    if (focusInput && window()) {
        if (isCookie) window()->setFocus(cookieBox_);
        else if (isId) window()->setFocus(idBox_);
        else if (isSc) window()->setFocus(scBox_);
    }
}

void ConnectScreen::submitCookie() {
    const std::wstring raw = cookieBox_->text();
    const std::string spDc = spotify::parseSpDc(toUtf8(raw));
    if (spDc.empty()) {
        cookieBox_->setError(true);
        accounts::signInWithCookie(raw);
        if (window()) window()->setFocus(cookieBox_);
        return;
    }
    cookieBox_->setText(L"");
    accounts::signInWithCookie(toWide(spDc));
}

void ConnectScreen::submitSpotifyId() {
    const std::wstring val = idBox_->text();
    bool hasNonSpace = false;
    for (wchar_t ch : val) {
        if (ch != L' ' && ch != L'\t' && ch != L'\r' && ch != L'\n') {
            hasNonSpace = true;
            break;
        }
    }
    if (!hasNonSpace) {
        idBox_->setError(true);
        toast(L"Enter your Spotify username, profile link, or playlist ID.", true);
        if (window()) window()->setFocus(idBox_);
        return;
    }
    spotify_export::importById(val, [] {
        auto& s = Settings::get();
        if (!s.catalogChosen) {
            s.catalogChosen = true;
            s.markDirty();
        }
        source::applyOpenCatalog(false);
        if (ctx().showConnect) ctx().showConnect(false);
    });
}

void ConnectScreen::submitSoundCloud() {
    auto* sc = ctx().soundcloud;
    if (!sc) return;
    const std::string raw = toUtf8(scBox_->text());
    if (raw.empty()) {
        scBox_->setError(true);
        toast(L"Enter your SoundCloud username, soundcloud.com/<user>, or oauth_token.", true);
        if (window()) window()->setFocus(scBox_);
        return;
    }
    toast(L"Connecting to SoundCloud…");
    sc->connect(raw, [this, ref = life_.ref()](bool ok, std::wstring msg) {
        if (!ok) {
            if (!ref.expired()) scBox_->setError(true);
            toast(std::move(msg), true);
            return;
        }
        auto& s = Settings::get();
        if (!s.catalogChosen) {
            s.catalogChosen = true;
            s.markDirty();
        }
        source::applyOpenCatalog(false);
        if (ctx().showConnect) ctx().showConnect(false);
        toast(i18n::format(L"Connected to SoundCloud as {} — AeroTube Pro unlocked!", {msg}));
    });
}

void ConnectScreen::syncSessionState() {
    const bool connecting = ctx().session && ctx().session->state() == spotify::SessionState::Connecting;
    const bool scBusy = ctx().soundcloud && ctx().soundcloud->busy();
    cookieBtn_->setLabel(connecting ? L"Connecting…" : L"Connect with Cookie");
    browserBtn_->setLabel(connecting ? L"Connecting to Spotify…" : L"Or sign in via Spotify browser window");
    scBtn_->setLabel(scBusy ? L"Connecting…" : L"Connect SoundCloud");
    scBtn_->setEnabled(!scBusy);
    requestLayout();
    invalidate();
}

void ConnectScreen::layout() {
    const Rect r = rect();
    const bool compact = r.w < 580.f || gfx::metrics::compact();
    const bool tightH = r.h < 680.f;
    const float marginX = compact ? 18.f : std::clamp(r.w * 0.05f, 32.f, 64.f);
    const float availW = std::max(260.f, r.w - marginX * 2);
    const float cardW = std::min(540.f, availW);
    const float padX = compact ? 18.f : 26.f;
    const float padY = (compact || tightH) ? 16.f : 22.f;
    const float innerW = std::max(200.f, cardW - padX * 2);

    // Headline sizing: fit inline ("Welcome to AeroTube.") cleanly on wide screens, or wrap onto 2 lines when narrow.
    splitHero_ = true;
    float heroSize = 40.f;
    for (const float sz : {42.f, 36.f, 32.f, 28.f}) {
        heroSize = sz;
        heroPre_.setStyle(type::displayL.withSize(sz));
        heroBrand_.setStyle(type::displayL.withSize(sz).withWeight(300));
        if (heroPre_.measure().w + heroBrand_.measure().w <= availW) {
            splitHero_ = false;
            break;
        }
    }
    if (splitHero_) {
        for (const float sz : {34.f, 30.f, 26.f}) {
            heroSize = sz;
            heroPre_.setStyle(type::displayL.withSize(sz));
            heroBrand_.setStyle(type::displayL.withSize(sz).withWeight(300));
            if (std::max(heroPre_.measure().w, heroBrand_.measure().w) <= availW) break;
        }
    }
    const float lineH = std::ceil(heroSize * 1.12f);
    const float heroH = splitHero_ ? lineH * 2 : lineH;
    const float subW = std::min(540.f, availW);
    const float subH = std::ceil(subtitle_.measure(subW).h);

    // Brand lockup pill
    const float brandW = std::ceil(brand_.measure().w);
    const float badgeW = std::ceil(versionBadge_.measure().w) + 16.f;
    const float lockupW = 28.f + 8.f + brandW + 10.f + badgeW;
    const float lockupH = 30.f;

    // Active tab card content height
    const float tabsW = std::min(innerW, std::ceil(tabs_->naturalWidth()));
    const float tabsH = 32.f;
    const float descH = std::ceil(panelDesc_.measure(innerW).h);
    const float inputH = gfx::metrics::inputH + 4.f;
    const float ctaH = gfx::metrics::pillH + 4.f;
    const float ghostH = gfx::metrics::ghostH;

    float bodyH = 14.f + 6.f + 22.f + 6.f + descH + (tightH ? 10.f : 14.f);
    if (tab_ == Tab::Cookie || tab_ == Tab::SoundCloud) bodyH += inputH + (tightH ? 10.f : 12.f) + ctaH + (tightH ? 6.f : 8.f) + ghostH;
    else if (tab_ == Tab::SpotifyId) bodyH += inputH + (tightH ? 10.f : 12.f) + ctaH;
    else bodyH += ctaH;
    const float tabsGap = tightH ? 12.f : 16.f;
    const float cardH = padY + tabsH + tabsGap + 1.f + tabsGap + bodyH + padY;

    // Bottom catalog strip
    const float catH = gfx::metrics::pillH;
    const bool catSide = (cardW >= 340.f) && (ytm_->naturalWidth() + 12.f + skip_->naturalWidth() <= cardW);
    const float catBtnsH = catSide ? catH : (catH * 2 + 8.f);
    const float altGap = tightH ? 6.f : 10.f;
    const float altH = 16.f + altGap + catBtnsH;

    const float gapLockHero = (compact || tightH) ? 8.f : 12.f;
    const float gapHeroSub = tightH ? 4.f : 6.f;
    const float gapSubCard = tightH ? 12.f : (compact ? 14.f : 18.f);
    const float gapCardAlt = tightH ? 10.f : (compact ? 14.f : 16.f);
    const float totalH = lockupH + gapLockHero + heroH + gapHeroSub + subH + gapSubCard + cardH + gapCardAlt + altH;

    float y = std::max(tightH ? 10.f : (compact ? 14.f : 18.f), std::floor((r.h - totalH) * 0.46f));

    const float lx = std::floor((r.w - lockupW) * 0.5f);
    headerBrandR_ = {lx, y, lockupW, lockupH};
    badgeR_ = {lx + 28.f + 8.f + brandW + 10.f, y + 5.f, badgeW, 20.f};
    y += lockupH + gapLockHero;

    titleRowR_ = {std::floor((r.w - availW) * 0.5f), y, availW, heroH};
    y += heroH + gapHeroSub;

    subR_ = {std::floor((r.w - subW) * 0.5f), y, subW, subH + 2.f};
    y += subH + gapSubCard;

    const float cardX = std::floor((r.w - cardW) * 0.5f);
    cardR_ = {cardX, y, cardW, cardH};
    accentBarR_ = {cardX + padX, y, 52.f, 3.f};

    float cy = y + padY;
    const float ix = cardX + padX;
    tabs_->setRect({std::floor(cardX + (cardW - tabsW) * 0.5f), cy, tabsW, tabsH});
    cy += tabsH + tabsGap;
    dividerR_ = {ix, cy, innerW, 1.f};
    cy += 1.f + tabsGap;

    panelEyeR_ = {ix, cy, innerW, 14.f};
    cy += 14.f + 6.f;
    panelTitleR_ = {ix, cy, innerW, 22.f};
    cy += 22.f + 6.f;
    panelDescR_ = {ix, cy, innerW, descH + 2.f};
    cy += descH + (tightH ? 10.f : 14.f);

    if (tab_ == Tab::Cookie) {
        cookieBox_->setRect({ix, cy, innerW, inputH});
        cy += inputH + (tightH ? 10.f : 12.f);
        cookieBtn_->setRect({ix, cy, innerW, ctaH});
        cy += ctaH + (tightH ? 6.f : 8.f);
        const float gw = std::min(innerW, std::ceil(browserBtn_->naturalWidth()) + 16.f);
        browserBtn_->setRect({std::floor(cardX + (cardW - gw) * 0.5f), cy, gw, ghostH});
    } else if (tab_ == Tab::SpotifyId) {
        idBox_->setRect({ix, cy, innerW, inputH});
        cy += inputH + (tightH ? 10.f : 12.f);
        idBtn_->setRect({ix, cy, innerW, ctaH});
    } else if (tab_ == Tab::SoundCloud) {
        scBox_->setRect({ix, cy, innerW, inputH});
        cy += inputH + (tightH ? 10.f : 12.f);
        scBtn_->setRect({ix, cy, innerW, ctaH});
        cy += ctaH + (tightH ? 6.f : 8.f);
        const float gw = std::min(innerW, std::ceil(scOpenBtn_->naturalWidth()) + 16.f);
        scOpenBtn_->setRect({std::floor(cardX + (cardW - gw) * 0.5f), cy, gw, ghostH});
    } else {
        importBtn_->setRect({ix, cy, innerW, ctaH});
    }

    y = cardR_.bottom() + gapCardAlt;
    altLabelR_ = {cardX, y, cardW, 16.f};
    y += 16.f + altGap;
    if (catSide) {
        const float bw = std::floor((cardW - 12.f) * 0.5f);
        ytm_->setRect({cardX, y, bw, catH});
        skip_->setRect({cardX + bw + 12.f, y, cardW - bw - 12.f, catH});
    } else {
        ytm_->setRect({cardX, y, cardW, catH});
        skip_->setRect({cardX, y + catH + 8.f, cardW, catH});
    }
}

void ConnectScreen::paint(ui::Canvas& c) {
    const Rect r = rect();
    const auto& col = colors();
    const auto& acc = accent();
    const auto& rad = gfx::radii();
    c.fillSurface(r);

    // Subtle atmospheric glows + centered orbital arcs behind the setup card.
    c.fillRadialGradient(r, {r.cx(), r.y + r.h * 0.14f}, std::max(r.w, r.h) * 0.72f, acc.base.withAlpha(0.14f),
                         acc.base.withAlpha(0));
    c.fillRadialGradient(r, {r.cx(), r.bottom() - r.h * 0.12f}, std::max(r.w, r.h) * 0.65f, acc.base.withAlpha(0.06f),
                         acc.base.withAlpha(0));
    if (r.w >= 580.f) {
        const gfx::Point origin{r.cx(), r.y + r.h * 0.22f};
        c.strokeCircle(origin, r.w * 0.24f, col.hairSubtle.withAlpha(0.28f), 1.f);
        c.strokeCircle(origin, r.w * 0.36f, col.hairSubtle.withAlpha(0.14f), 1.f);
    }

    auto at = [&r](const Rect& g) { return Rect{r.x + g.x, r.y + g.y, g.w, g.h}; };

    // Top brand lockup (v2 mark + AeroTube + V2.0 badge)
    const Rect hr = at(headerBrandR_);
    c.iconRecolored("logo/logo-mark", {hr.x, hr.y + 1, 28, 28}, gfx::Color::rgb(winshell::kLogoAccent), acc.base);
    c.text(brand_, {hr.x + 36, hr.y, 200, hr.h}, col.fgPrimary, gfx::VAlign::Center);
    const Rect br = at(badgeR_);
    c.fillPill(br, acc.tint12);
    c.strokePill(br, acc.base.withAlpha(0.45f), 1.f);
    c.text(versionBadge_, {br.x + 8, br.y, br.w - 16, br.h}, acc.base, gfx::VAlign::Center);

    // Centered Hero
    const Rect tr = at(titleRowR_);
    if (!splitHero_) {
        const float w1 = std::ceil(heroPre_.measure().w);
        const float w2 = std::ceil(heroBrand_.measure().w);
        const float sx = tr.x + std::floor((tr.w - (w1 + w2)) * 0.5f);
        c.text(heroPre_, {sx, tr.y, w1 + 2, tr.h}, col.fgPrimary, gfx::VAlign::Center);
        c.text(heroBrand_, {sx + w1, tr.y, w2 + 4, tr.h}, acc.base, gfx::VAlign::Center);
    } else {
        const float lineH = tr.h * 0.5f;
        const float w1 = std::ceil(heroPre_.measure().w);
        const float w2 = std::ceil(heroBrand_.measure().w);
        c.text(heroPre_, {tr.x + std::floor((tr.w - w1) * 0.5f), tr.y, w1 + 2, lineH}, col.fgPrimary,
               gfx::VAlign::Center);
        c.text(heroBrand_, {tr.x + std::floor((tr.w - w2) * 0.5f), tr.y + lineH, w2 + 4, lineH}, acc.base,
               gfx::VAlign::Center);
    }
    c.text(subtitle_, at(subR_), col.fgSecondary);

    // Centered Setup Wizard Card
    const Rect card = at(cardR_);
    c.shadow(card, rad.surface, 32.f, 12.f, col.shadowCard);
    c.fillRounded(card, rad.surface, col.bgRaised);
    c.strokeRounded(card.inset(0.5f), rad.surface, col.hairDefault);
    c.fillPill(at(accentBarR_), acc.base);
    c.hline(r.x + dividerR_.x, r.x + dividerR_.right(), r.y + dividerR_.y, col.hairSubtle);

    const Rect pe = at(panelEyeR_);
    c.text(panelEyebrow_, pe, acc.base, gfx::VAlign::Center);
    c.text(panelTitle_, at(panelTitleR_), col.fgPrimary, gfx::VAlign::Center);
    c.text(panelDesc_, at(panelDescR_), col.fgSecondary);

    // Open catalog footer label
    const Rect al = at(altLabelR_);
    const float lw = std::min(al.w, std::ceil(altLabel_.measure().w));
    c.text(altLabel_, {al.x + std::floor((al.w - lw) * 0.5f), al.y, lw + 2, al.h}, col.fgTertiary,
           gfx::VAlign::Center);

    paintChildren(c);
}

} // namespace st::app
