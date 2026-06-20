// Ayarlar > PENCERE (start with Windows / in the tray) and KLAVYE (keyboard shortcuts, global hotkeys).
#include "app/Autostart.h"
#include "app/Commands.h"
#include "app/SettingsWidgets.h"
#ifndef _WIN32
#include "app/Tray.h"   // Tray::shownInDesktop (Windows: the notification area is always there)
#endif
#include "app/Shortcuts.h"
#include "core/I18n.h"
#include "ui/Popups.h"
#include "ui/Window.h"

#ifndef _WIN32
#include "ui/Platform.h"   // ui::sys::keyDown (GetKeyState's stand-in)
#endif

namespace st::app {

namespace {

using gfx::accent;
using gfx::colors;
namespace type = gfx::type;
using shortcuts::Combo;

std::wstring problemText(shortcuts::Problem p) {
    switch (p) {
#ifdef _WIN32
    case shortcuts::Problem::Reserved: return L"This key is reserved for keyboard navigation and Windows.";
    case shortcuts::Problem::NeedsModifier:
        return L"Global shortcuts need Ctrl, Alt or Win (F keys excepted).";
    case shortcuts::Problem::WinKey: return L"Win key combinations are reserved for Windows and can't be used inside the app.";
    case shortcuts::Problem::MediaKey: return L"Media keys already work through Windows' media controls.";
#else
    // The desktop takes the Super key; the media keys reach the app through its MPRIS player.
    case shortcuts::Problem::Reserved: return L"This key is reserved for keyboard navigation and the desktop.";
    case shortcuts::Problem::NeedsModifier:
        return L"Global shortcuts need Ctrl, Alt or Super (F keys excepted).";
    case shortcuts::Problem::WinKey:
        return L"Super key combinations are reserved for the desktop and can't be used inside the app.";
    case shortcuts::Problem::MediaKey:
        return L"Media keys already work through the desktop's media controls (MPRIS).";
#endif
    case shortcuts::Problem::None: break;
    }
    return {};
}

// The combo of one action as a pill; click (or Enter / Space) records a new one: the next key chord is taken,
// Esc cancels, Backspace / Delete clears. While recording it takes every key (not activatable), so Space, arrows
// and Enter can be bound too; losing focus (click elsewhere, Tab) cancels.
class ComboButton : public ui::Widget {
public:
    explicit ComboButton(bool global) : global_(global) {
        focusable = true;
        text_.setOptions({gfx::TextAlign::Center});
    }
    std::function<void(const Combo&)> onRecorded;

    void setCombo(const Combo& c) {
        text_.setText(c.empty() ? std::wstring(L"Not set") : shortcuts::display(c));
        empty_ = c.empty();
        invalidate();
    }

    bool activatable() const override { return !recording_; }
    bool onActivate() override {
        start();
        return true;
    }
    bool onMouseDown(const ui::MouseEvent& e) override { return e.button == ui::MouseButton::Left; }
    void onMouseUp(const ui::MouseEvent& e) override {
        if (!pill().contains(e.pos)) return;
        focus();
        start();
    }
    void onMouseEnter() override { hover_.to(1, ui::motion::microMs(ui::motion::fast)); }
    void onMouseLeave() override { hover_.to(0, ui::motion::microMs(ui::motion::fast)); }
    LPCWSTR cursor() const override { return IDC_HAND; }
    void onFocusChanged(bool focused) override {
        if (!focused) stop();
    }
    Rect focusRect() const override { return pill(); }
    ui::FocusShape focusShape() const override { return ui::FocusShape::Pill; }

    bool onKeyDown(const ui::KeyEvent& e) override {
        if (!recording_) return false;
        if (shortcuts::isModifierKey(e.vk) || e.repeat) return true;
#ifdef _WIN32
        const bool win = GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0;
#else
        const bool win = ui::sys::keyDown(VK_LWIN) || ui::sys::keyDown(VK_RWIN);
#endif
        const bool plain = !e.ctrl && !e.alt && !e.shift && !win;
        if (e.vk == VK_ESCAPE && plain) {
            stop();
            return true;
        }
        if ((e.vk == VK_BACK || e.vk == VK_DELETE) && plain) {
            stop();
            if (onRecorded) {
                const auto cb = onRecorded;   // may rebuild the rows
                cb(Combo{});
            }
            return true;
        }
        Combo c{e.vk, e.ctrl, e.alt, e.shift, win};
        if (shortcuts::format(c).empty()) return true;   // a key without a name (OEM / IME): keep waiting
        if (const auto p = shortcuts::check(c, global_); p != shortcuts::Problem::None) {
            toast(problemText(p), true);
            return true;
        }
        stop();
        if (onRecorded) {
            const auto cb = onRecorded;
            cb(c);
        }
        return true;
    }

    void paint(Canvas& c) override {
        const auto& col = colors();
        const Rect r = pill();
        const float h = hover_;
        if (recording_) {
            c.fillPill(r, accent().tint12);
            c.strokePill(r, accent().base, 1.5f);
            c.text(L"Press keys…", type::monoMeta, r.inset(14, 0), accent().base, gfx::TextAlign::Center, gfx::VAlign::Center);
            return;
        }
        c.fillPill(r, col.overlayHover.mulAlpha(h));
        c.strokePill(r, Color::lerp(col.hairControl, col.fgSecondary.withAlpha(0.6f), h));
        c.text(text_, r.inset(14, 0), empty_ ? col.fgTertiary : col.fgPrimary, gfx::VAlign::Center);
    }

private:
    Rect pill() const { return rect().center(rect().w, 32); }
    void start() {
        recording_ = true;
        invalidate();
    }
    void stop() {
        if (!recording_) return;
        recording_ = false;
        invalidate();
    }
    bool global_;
    bool recording_ = false, empty_ = false;
    gfx::Text text_{L"", type::monoMeta};
    ui::Anim hover_;
};

// One action: name on the left, [reset] [combo] on the right, hairline below.
class ShortcutRow : public ui::Widget, public SettingsSearchable {
public:
    // The search finds an action by its name or its keys ("ctrl+k").
    std::wstring searchText() const override {
        return name_.text() + L"\n" + shortcuts::display(shortcuts::binding(Settings::get().shortcuts, action_.id, global_));
    }
    ShortcutRow(const shortcuts::Action& a, bool global, std::function<void()> refreshAll)
        : action_(a), global_(global), refreshAll_(std::move(refreshAll)), name_(a.name(), type::bodyRegular),
          error_(L"Another app is using this combination", type::caption) {
        hitTestVisible = false;
        combo_ = add<ComboButton>(global);
        combo_->onRecorded = [this](const Combo& c) { apply(c); };
        reset_ = add<ui::Button>(ui::ButtonKind::Icon, L"", global ? "close" : "refresh");
        reset_->setTooltip(global ? L"Remove shortcut" : L"Reset to default");
        reset_->onClick = [this] { resetBinding(); };
        refresh();
    }
    void refresh() {
        const auto& o = Settings::get().shortcuts;
        combo_->setCombo(shortcuts::binding(o, action_.id, global_));
        reset_->setVisible(!shortcuts::isDefault(o, action_.id, global_));
        failed_ = global_ && commands::globalHotkeyFailed(action_.id);
        invalidate();
    }
    float preferredHeight(float) override { return failed_ ? 60.f : 48.f; }
    void layout() override {
        const Rect r = rect();
        const float cw = std::max(168.f, std::ceil(comboWidth()));
        combo_->setRect({r.w - cw, 0, cw, r.h});
        reset_->setRect({r.w - cw - 8 - 32, r.h * 0.5f - 16, 32, 32});
    }
    void paint(Canvas& c) override {
        const Rect r = rect();
        const auto& col = colors();
        const float tw = r.w - 168 - 56;
        if (failed_) {
            c.text(name_, {r.x, r.y + 10, tw, 20}, col.fgPrimary, gfx::VAlign::Center);
            c.text(error_, {r.x, r.y + 32, tw, 16}, col.error, gfx::VAlign::Center);
        } else {
            c.text(name_, {r.x, r.y, tw, r.h}, col.fgPrimary, gfx::VAlign::Center);
        }
        c.hline(r.x, r.right(), r.bottom() - 1, col.hairSubtle);
        paintChildren(c);
    }

private:
    float comboWidth() {
        gfx::Text t(shortcuts::display(shortcuts::binding(Settings::get().shortcuts, action_.id, global_)), type::monoMeta);
        return t.measure().w + 40;
    }
    void apply(const Combo& c) {
        auto& s = Settings::get();
        const auto displaced = shortcuts::assign(s.shortcuts, action_.id, c, global_);
        s.markDirty();
        if (global_) commands::applyGlobalHotkeys();
        if (!displaced.empty())
            if (const auto* other = shortcuts::find(displaced.front()))
                toast(i18n::format(L"{} now does this. \"{}\" no longer has a shortcut.", {shortcuts::display(c), other->name()}));
        if (global_ && !c.empty() && commands::globalHotkeyFailed(action_.id))
            toast(L"Another app is using this combination. Try a different one.", true);
        const auto refresh = refreshAll_;   // relayouts every row
        refresh();
    }
    void resetBinding() {
        auto& s = Settings::get();
        const auto displaced = shortcuts::reset(s.shortcuts, action_.id, global_);
        s.markDirty();
        if (global_) commands::applyGlobalHotkeys();
        if (!displaced.empty())
            if (const auto* other = shortcuts::find(displaced.front()))
                toast(i18n::format(L"\"{}\" no longer has a shortcut.", {other->name()}));
        const auto refresh = refreshAll_;
        refresh();
    }

    const shortcuts::Action& action_;
    bool global_;
    std::function<void()> refreshAll_;
    ComboButton* combo_;
    ui::Button* reset_;
    gfx::Text name_, error_;
    bool failed_ = false;
};

// The rows of the KLAVYE section: refreshing one binding may change others (a taken combo moves).
class ShortcutList : public ui::Column {
public:
    ShortcutList() : ui::Column(0) {}
    void refresh() {
        for (const auto& ch : children())
            if (auto* row = dynamic_cast<ShortcutRow*>(ch.get())) row->refresh();
        requestLayout();
        invalidate();
    }
};

// A group of rows ("Oynatma") inside the section.
void groupLabel(ui::Column* c, std::wstring text) {
    c->add<Spacer>(20.f);
    c->add<ui::Label>(std::move(text), type::secondary.withWeight(600), ui::Tone::Secondary);
    c->add<Spacer>(4.f);
}

} // namespace

void buildStartupRows(ui::Column* c, const std::function<void()>& rebuild) {
    auto& s = Settings::get();
    const bool blocked = s.startWithWindows && autostart::disabledByWindows();
#ifdef _WIN32
    std::wstring desc = L"AeroTube opens by itself when you sign in to Windows.";
    if (blocked)
        desc += L" " + std::wstring(L"It's currently turned off in Windows' Startup apps settings; turn this off and on again to re-enable it.");
    const wchar_t* title = L"Start with Windows";
#elif defined(__APPLE__)
    // macOS: a launchd agent (app/Autostart_linux); Login Items can turn it off, and only the user turns it back on there.
    std::wstring desc = L"AeroTube opens by itself when you log in.";
    if (blocked)
        desc += L" " + std::wstring(L"It's currently off in System Settings › General › Login Items; allow AeroTube there.");
    const wchar_t* title = L"Start on login";
#else
    // Linux: an XDG autostart entry (app/Autostart_linux; the Background portal in a Flatpak).
    std::wstring desc = L"AeroTube opens by itself when you log in.";
    if (blocked)
        desc += L" " + std::wstring(L"It's currently turned off in your desktop's startup apps settings; turn this off and on again to re-enable it.");
    const wchar_t* title = L"Start on login";
#endif
    settingsToggle(c, title, desc, s.startWithWindows, [rebuild](bool v) {
        Settings::get().startWithWindows = v;
        if (autostart::allowed()) {
            if (v) autostart::clearWindowsDisabled();
            const bool now = autostart::sync(v, commands::autostartExe());
            if (v && !now) toast(L"Couldn't register AeroTube to start with Windows.", true);
        }
        rebuild();
    });
#ifdef _WIN32
    auto* tray = settingsToggle(c, L"Start in the tray",
                                L"When it starts with Windows, no window opens: AeroTube waits in the notification area with your queue loaded but paused.",
                                s.startInTray, [](bool v) { Settings::get().startInTray = v; });
#else
    if (!Tray::shownInDesktop()) return;   // no tray on this desktop (stock GNOME): nothing to start into
    auto* tray = settingsToggle(c, L"Start in the tray",
                                L"When it starts on login, no window opens: AeroTube waits in the system tray with your queue loaded but paused.",
                                s.startInTray, [](bool v) { Settings::get().startInTray = v; });
#endif
    tray->setEnabled(s.startWithWindows);
}

void buildShortcutRows(ui::Column* c, const std::function<void()>&) {
    const auto& o = Settings::get().shortcuts;
    auto* intro = c->add<SettingRow>(
        L"Keyboard shortcuts",
        i18n::format(L"Click a shortcut and press the new key combination: Esc cancels, Backspace removes the shortcut. The command palette ({}) opens everything from one place.",
                     {shortcuts::display(shortcuts::binding(o, "command-palette", false))}));
    auto* resetAll = intro->control<ui::Button>(150.f, ui::ButtonKind::Secondary, L"Reset all", "refresh");
    auto* list = c->add<ShortcutList>();
    const auto refreshAll = [list] { list->refresh(); };
    resetAll->onClick = [list] {
        auto& s = Settings::get();
        shortcuts::resetAll(s.shortcuts);
        s.markDirty();
        commands::applyGlobalHotkeys();
        list->refresh();
        toast(L"Shortcuts reset to defaults");
    };

    for (auto cat : {shortcuts::Category::Playback, shortcuts::Category::Navigation, shortcuts::Category::View}) {
        groupLabel(list, shortcuts::categoryName(cat));
        for (const auto& a : shortcuts::actions())
            if (a.category == cat && !(a.flags & shortcuts::kGlobalOnly)) list->add<ShortcutRow>(a, false, refreshAll);
    }

    // Global hotkeys: no defaults, registered on the main window for the whole run. Linux: none (Wayland gives apps no
    // system-wide keys; the media keys reach the app through MPRIS).
#ifndef _WIN32
    return;
#endif
    groupLabel(list, L"Global shortcuts");
    list->add<SettingRow>(L"Also work while the app is in the background",
                          L"AeroTube answers these combinations even behind another window or from the tray. Use Ctrl, Alt or Win; media keys always work anyway.");
    for (const auto& a : shortcuts::actions())
        if (a.flags & shortcuts::kGlobal) list->add<ShortcutRow>(a, true, refreshAll);
}

} // namespace st::app
