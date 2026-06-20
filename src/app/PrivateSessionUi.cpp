// Gizli oturum in the app (see PrivateSession.h / PrivateSessionUi.h): startup, the toggles, the title bar chip and its
// row in Ayarlar.
#include "app/PrivateSessionUi.h"

#include "app/AppContext.h"
#include "app/PrivateSession.h"
#include "app/SettingsWidgets.h"
#include "core/I18n.h"
#include "core/Log.h"
#include "core/Settings.h"
#include "core/Utf.h"
#include "gfx/Theme.h"
#include "ui/Popups.h"
#include "ui/Window.h"

#include <algorithm>
#include <cmath>

namespace st::app {

using gfx::accent;
using gfx::colors;
namespace type = gfx::type;

namespace {

privsession::Ends endsSetting() { return privsession::endsFromSetting(Settings::get().privateSessionEnds); }

// "5 sa 12 dk sonra kendiliğinden kapanır" / "Uygulama kapanınca biter".
std::wstring endsText() {
    const auto& s = privsession::state();
    if (s.endsAt <= 0) return L"Ends when the app closes";
    const int64_t left = std::max<int64_t>(60, s.endsAt - privsession::now());
    const int64_t h = left / 3600, m = (left % 3600 + 59) / 60;
    const std::wstring span = h > 0 ? i18n::format(L"{} hr {} min", {std::to_wstring(h), std::to_wstring(m)})
                                    : i18n::format(L"{} min", {std::to_wstring(m)});
    return i18n::format(L"Turns itself off in {}", {span});
}

void remember() {
    auto& s = Settings::get();
    const int64_t v = privsession::persistValue();
    if (s.privateSessionUntil != v) {
        s.privateSessionUntil = v;
        s.markDirty();
    }
}

} // namespace

void initPrivateSession() {
    const auto& s = Settings::get();
    // "Uygulama kapanınca": nothing survives a restart; six hours: a session still running goes on until its end.
    privsession::init(endsSetting() == privsession::Ends::AtRestart ? 0 : s.privateSessionUntil);
    remember();
    privsession::onChanged([] {
        remember();
        if (ctx().window) ctx().window->invalidate();
    });
    // Every ~2 s: a six-hour session that is over ends (a short note says so).
    ctx().housekeepingHooks.push_back([] {
        if (privsession::tick()) toast(L"Private session ended: your plays are recorded again");
    });
    ctx().persistHooks.push_back([] { remember(); });
}

void togglePrivateSession() {
    privsession::toggle(endsSetting());
    if (privsession::active())
        toast(L"Private session on: your plays aren't saved to history, stats or scrobbles", false, true);
    else
        toast(L"Private session off");
}

ui::MenuItem privateSessionMenuItem() {
    ui::MenuItem m{L"Private session", "lock", L"", [] { togglePrivateSession(); }};
    m.checked = privsession::active();
    m.tooltip = m.checked ? endsText()
                          : std::wstring(L"Your plays aren't saved to history, stats, Last.fm / ListenBrainz, the YouTube Music history or Discord.");
    return m;
}

// ---- The title bar chip -------------------------------------------------------------------------------------------------

PrivateSessionChip::PrivateSessionChip() : text_(toUpperTr(L"Private session"), type::monoLabel) { focusable = true; }

bool PrivateSessionChip::visibleNow() { return privsession::active(); }

float PrivateSessionChip::naturalWidth() { return 10 + 12 + 6 + std::ceil(text_.measure().w) + 10; }

void PrivateSessionChip::paint(gfx::Canvas& c) {
    const Rect r = rect();
    const auto& col = colors();
    const float h = hover_;
    c.fillPill(r, accent().tint06);
    if (h > 0.001f) c.fillPill(r, col.overlayHover.mulAlpha(h));
    c.strokePill(r.inset(0.5f), accent().base.mulAlpha(0.45f));
    c.icon("lock", {r.x + 10, r.cy() - 6, 12, 12}, accent().base);
    c.text(text_, {r.x + 10 + 12 + 6, r.y, std::max(0.f, r.w - 38), r.h}, Color::lerp(col.fgSecondary, col.fgPrimary, h),
           gfx::VAlign::Center);
}

bool PrivateSessionChip::onMouseDown(const ui::MouseEvent& e) {
    if (e.button != ui::MouseButton::Left) return false;
    pressed_ = true;
    return true;
}

void PrivateSessionChip::onMouseUp(const ui::MouseEvent& e) {
    const bool was = std::exchange(pressed_, false);
    if (was && rect().contains(e.pos)) open();
}

void PrivateSessionChip::onMouseEnter() { hover_.to(1, ui::motion::microMs(ui::motion::fast)); }

void PrivateSessionChip::onMouseLeave() { hover_.to(0, ui::motion::microMs(ui::motion::fast)); }

bool PrivateSessionChip::onActivate() {
    open();
    return true;
}

std::wstring PrivateSessionChip::tooltip() const {
    return std::wstring(L"Private session on: your plays aren't saved to history, stats or scrobbles") + L"\n" + endsText();
}

void PrivateSessionChip::open() {
    if (!ctx().window) return;
    const Rect wr = toWindow(rect());
    ui::MenuItem info{endsText(), "clock", L"", {}};
    info.enabled = false;
    ui::Menu::open(ctx().window, {wr.x, wr.bottom() + 4},
                   {std::move(info), ui::MenuItem::sep(), {L"End private session", "close", L"", [] { togglePrivateSession(); }}});
}

// ---- Ayarlar ----------------------------------------------------------------------------------------------------------

void buildPrivateSessionRows(ui::Column* c, const std::function<void()>&) {
    settingsSubheading(c, L"Privacy");
    auto* row = c->add<SettingRow>(L"Private session",
                                   L"While it's on, your plays aren't saved to history, stats, recommendations, Last.fm / ListenBrainz, the YouTube Music history or Discord. Turn it on from the account menu, the tray or the command palette.");
    const int selected = endsSetting() == privsession::Ends::AtRestart ? 1 : 0;
    auto* seg = row->control<Segmented>(240.f, std::vector<std::wstring>{L"Ends after 6 hours", L"Ends when the app closes"},
                                        selected);
    seg->onChange = [](int i) {
        Settings::get().privateSessionEnds = privsession::settingValue(i == 1 ? privsession::Ends::AtRestart : privsession::Ends::AfterHours);
        remember();
        Settings::get().markDirty();
    };
}

} // namespace st::app
