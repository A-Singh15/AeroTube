#pragma once
// AeroTube v2 welcome wizard overlay: starts with Spotify sp_dc cookie sign-in (and browser login), with quick tabs
// for importing public playlists by Spotify ID or importing my_spotify_data.zip, plus one-click open catalogs
// (YouTube Music / MusicBrainz) underneath.
#include "app/AppContext.h"
#include "gfx/Text.h"
#include "ui/Widget.h"

#include <vector>

namespace st::ui {
class Button;
class TextBox;
}

namespace st::app {

class Segmented;

class ConnectScreen : public ui::Widget {
public:
    ConnectScreen();
    void layout() override;
    void paint(ui::Canvas& c) override;

private:
    enum class Tab { Cookie = 0, SpotifyId = 1, ZipImport = 2, SoundCloud = 3 };

    void setTab(Tab t, bool focusInput = true);
    void submitCookie();
    void submitSpotifyId();
    void submitSoundCloud();
    void syncSessionState();
    static gfx::TextOptions wrapCentered(int maxLines);
    static gfx::TextOptions wrapLeft(int maxLines);

    Tab tab_ = Tab::Cookie;
    std::vector<Tab> tabOrder_;

    // Header + Hero
    gfx::Text brand_, versionBadge_, heroPre_, heroBrand_, subtitle_;
    bool splitHero_ = false;
    gfx::Rect headerBrandR_{}, badgeR_{}, titleRowR_{}, subR_{};

    // Centered setup card
    Segmented* tabs_ = nullptr;
    ui::TextBox* cookieBox_ = nullptr;
    ui::Button* cookieBtn_ = nullptr;
    ui::Button* browserBtn_ = nullptr;
    ui::TextBox* idBox_ = nullptr;
    ui::Button* idBtn_ = nullptr;
    ui::Button* importBtn_ = nullptr;
    ui::TextBox* scBox_ = nullptr;
    ui::Button* scBtn_ = nullptr;
    ui::Button* scOpenBtn_ = nullptr;
    gfx::Text panelEyebrow_, panelTitle_, panelDesc_;
    gfx::Rect cardR_{}, accentBarR_{}, dividerR_{}, panelEyeR_{}, panelTitleR_{}, panelDescR_{};

    // Bottom open-catalog strip
    ui::Button* ytm_ = nullptr;
    ui::Button* skip_ = nullptr;
    gfx::Text altLabel_;
    gfx::Rect altLabelR_{};

    Lifetime life_;
};

} // namespace st::app
