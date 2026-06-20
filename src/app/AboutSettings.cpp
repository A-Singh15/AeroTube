// Ayarlar › HAKKINDA: version, update check (GitHub releases) and the installed copy's uninstall. The work itself lives
// in app/Updater (check / download / verify / swap) and app/Installer (uninstall key / relaunch); this file owns the
// UI-thread state, the startup check and the rows. Installing is the setup's job (src/setup, AeroTubeSetup.exe): a
// portable copy offers no install here. Linux: the check and the version only; a package manager, Flathub or a new
// AppImage updates the app, so a found release links to its page instead of "İndir ve kur" (no install rows either).
// Android: "İndir ve kur" downloads the release's APK and hands it to the system's package installer, which asks.
#include "app/HomeCustomize.h"
#include "app/Installer.h"
#include "app/SettingsWidgets.h"
#include "app/Updater.h"
#include "app/WinShell.h"
#include "core/Async.h"
#include "core/I18n.h"
#include "core/Log.h"
#include "core/Utf.h"
#include "ui/Popups.h"
#include "ui/Window.h"

#ifndef _WIN32
#include <gio/gio.h>   // g_application_quit
#endif

#include <cstdio>
#include <memory>

namespace st::app {

namespace fs = std::filesystem;
using ui::Button;
using ui::ButtonKind;

namespace {

enum class Phase { Idle, Checking, UpToDate, NoReleases, Failed, Available, Downloading };

// The release's package this copy can install in place (Linux: none, see the top).
const updater::Asset* installable(const updater::Release& r) {
#if defined(_WIN32) || defined(__ANDROID__)
    return updater::pickAsset(r);
#else
    (void)r;
    return nullptr;
#endif
}

// One per app run (UI thread).
struct UpdateState {
    Phase phase = Phase::Idle;
    updater::Release release;   // UpToDate / Available / Downloading
    std::wstring error;         // Failed
    int64_t done = 0, total = -1;
    std::shared_ptr<YoutubeExplode::CancellationTokenSource> cancel;   // Downloading: "Vazgeç" / quitting cancel it
    bool autoCheckDone = false;
    int64_t startedAt = 0;      // steadyMs() at startup
};

UpdateState& state() {
    static UpdateState s;
    return s;
}

// Guards the updater's own async continuations (lives as long as the app).
Lifetime& life() {
    static Lifetime l;
    return l;
}

// Rebuild of the open Ayarlar page (SettingsPage's rebuilder: posted, a no-op once that page is gone). Only for the
// uninstall, which changes more than one row; update-phase changes use refreshUpdateRow().
std::function<void()>& pageRebuild() {
    static std::function<void()> f;
    return f;
}
void refresh() {
    if (const auto& f = pageRebuild()) f();
}

// Holder of the update row inside the open Ayarlar page (UI thread; cleared by its destructor).
class UpdateSlot;
UpdateSlot* g_updateSlot = nullptr;
class UpdateSlot : public ui::Column {
public:
    UpdateSlot() : ui::Column(0.f) { g_updateSlot = this; }
    ~UpdateSlot() override {
        if (g_updateSlot == this) g_updateSlot = nullptr;
    }
};

void buildUpdateRow(ui::Column* c);

// Rebuilds just the update row (posted: a click handler never deletes its own row). The rest of the page, e.g. a key
// being typed into a text field, stays as it is.
void refreshUpdateRow() {
    Dispatcher::post([] {
        if (!g_updateSlot) return;
        g_updateSlot->clearChildren();
        buildUpdateRow(g_updateSlot);
        g_updateSlot->requestLayout();
        g_updateSlot->invalidate();
    });
}

// Quits like the tray's "Çıkış" (App::quit also saves the window placement); WM_QUIT when the hook is not set.
void quitApp() {
    if (const auto quit = ctx().quitApp) quit();
#ifdef _WIN32
    else PostQuitMessage(0);
#else
    else if (GApplication* app = g_application_get_default()) g_application_quit(app);
#endif
}

std::wstring megabytes(int64_t bytes, bool unit = true) {
    wchar_t b[32];
    swprintf(b, 32, L"%.1f", static_cast<double>(bytes) / 1048576.0);
    std::wstring s = b;
    std::replace(s.begin(), s.end(), L'.', i18n::decimalSeparator());
    return unit ? i18n::format(L"{} MB", {s}) : s;   // the unit is a text too (French "Mo", Russian "МБ")
}

std::wstring releaseDate(const std::string& iso) {
    int y = 0, m = 0, d = 0;
    if (std::sscanf(iso.c_str(), "%d-%d-%d", &y, &m, &d) != 3 || y < 1601 || y > 9999 || m < 1 || m > 12 || d < 1 || d > 31)
        return {};
    return i18n::longDate(y, m, d);
}

// ---- Rows ------------------------------------------------------------------------------------------------------

// SettingRow with several right-aligned buttons, a replaceable description and an optional 2 px accent progress line
// along the bottom edge (the download).
class AboutRow;
AboutRow* g_progressRow = nullptr;   // the row showing the download (UI thread; cleared by its destructor)

class AboutRow : public ui::Widget, public SettingsSearchable {
public:
    std::wstring searchText() const override { return title_.text() + L"\n" + desc_.text(); }
    AboutRow(std::wstring title, std::wstring desc) : title_(std::move(title), gfx::type::body), desc_(std::move(desc), gfx::type::secondary) {
        hitTestVisible = false;
        gfx::TextOptions wrap;
        wrap.wrap = true;
        desc_.setOptions(wrap);
    }
    ~AboutRow() override {
        if (g_progressRow == this) g_progressRow = nullptr;
    }
    Button* button(ButtonKind kind, std::wstring label, std::string icon, std::function<void()> onClick, bool enabled = true) {
        auto* b = add<Button>(kind, std::move(label), std::move(icon));
        b->onClick = std::move(onClick);
        b->setEnabled(enabled);
        buttons_.push_back(b);
        requestLayout();
        return b;
    }
    void setDesc(std::wstring desc) {
        if (desc == desc_.text()) return;
        desc_.setText(std::move(desc));
        requestLayout();
        invalidate();
    }
    void setProgress(float p) {
        progress_ = p;
        invalidate();
    }
    // A phone: the texts at full width, the buttons under them, right-aligned, wrapping onto more rows when they do not
    // fit one (the last button, the main one, ends the first row).
    static bool stacked() { return gfx::metrics::compact(); }
    float textWidth(float w) const { return stacked() || buttons_.empty() ? w : w - controlsWidth() - 48; }
    // Stacked: each button's place (x, row) for width w, right to left.
    std::vector<std::pair<float, int>> places(float w) const {
        std::vector<std::pair<float, int>> out(buttons_.size());
        float x = w;
        int row = 0;
        for (size_t i = buttons_.size(); i-- > 0;) {
            const float bw = std::ceil(buttons_[i]->naturalWidth());
            if (x - bw < 0 && x < w) {
                ++row;
                x = w;
            }
            x -= bw;
            out[i] = {x, row};
            x -= 8;
        }
        return out;
    }
    int rows(float w) const { return buttons_.empty() ? 0 : places(w).front().second + 1; }
    float preferredHeight(float w) override {
        const float text = 22 + 20 + desc_.measure(textWidth(w)).h + 18;
        return stacked() && !buttons_.empty() ? text + static_cast<float>(rows(w)) * 48.f + 8 : std::max(64.f, text);
    }
    void layout() override {
        const Rect r = rect();
        if (stacked()) {
            const auto p = places(r.w);
            for (size_t i = 0; i < buttons_.size(); ++i) {
                const float bw = std::ceil(buttons_[i]->naturalWidth());
                // row 0 is the bottom one
                buttons_[i]->setRect({p[i].first, r.h - 16 - 40 - static_cast<float>(p[i].second) * 48.f, bw, 40});
            }
            return;
        }
        float x = r.w;
        for (auto it = buttons_.rbegin(); it != buttons_.rend(); ++it) {
            const float bw = std::ceil((*it)->naturalWidth());
            x -= bw;
            (*it)->setRect({x, r.h * 0.5f - 20, bw, 40});
            x -= 8;
        }
    }
    void paint(Canvas& c) override {
        const Rect r = rect();
        const auto& col = gfx::colors();
        const float tw = textWidth(r.w);
        c.text(title_, {r.x, r.y + 18, tw, 20}, col.fgPrimary);
        c.text(desc_, {r.x, r.y + 40, tw, std::max(20.f, r.h - 52 - (stacked() ? static_cast<float>(rows(r.w)) * 48.f + 8.f : 0.f))}, col.fgSecondary);
        c.hline(r.x, r.right(), r.bottom() - 1, col.hairSubtle);
        if (progress_ >= 0) c.fillRect({r.x, r.bottom() - 2, r.w * std::clamp(progress_, 0.f, 1.f), 2}, gfx::accent().base);
        paintChildren(c);
    }

private:
    float controlsWidth() const {
        float w = 0;
        for (Button* b : buttons_) w += std::ceil(b->naturalWidth()) + 8;
        return w > 0 ? w - 8 : 0;
    }
    gfx::Text title_, desc_;
    std::vector<Button*> buttons_;
    float progress_ = -1;
};

float downloadFraction() {
    const auto& s = state();
    return s.total > 0 ? static_cast<float>(static_cast<double>(s.done) / static_cast<double>(s.total)) : 0.f;
}

// A release without this platform's package.
std::wstring noPackage(const std::wstring& version) {
#ifdef __ANDROID__
    return i18n::format(L"AeroTube {} is out; no Android package yet", {version});
#else
    return i18n::format(L"AeroTube {} is out, but there's no Windows package yet", {version});
#endif
}

std::wstring downloadText() {
    const auto& s = state();
    if (s.total > 0 && s.done >= s.total) return L"Downloaded. Verifying and installing…";
    if (s.total > 0)   // "%42 · 12,3 / 45,6 MB. …": percent, downloaded, size (with its unit)
        return i18n::format(
#ifdef __ANDROID__
            L"{}% · {} / {}. When it's done, Android asks you to confirm the update.",
#else
            L"{}% · {} / {}. When it's done, AeroTube restarts on the new version and keeps your queue.",
#endif
            {std::to_wstring(s.done * 100 / s.total), megabytes(s.done, false), megabytes(s.total)});
    return i18n::format(L"{} downloaded…", {megabytes(s.done)});
}

// ---- Update check / install --------------------------------------------------------------------------------

void startUpdate();

// Toast for a found release: with an "İndir ve kur" action when the main window is on screen. A release without a
// Windows package offers nothing to install: quiet at startup, a plain note when the user asked.
void announce(bool manual) {
    const std::wstring version = toWide(state().release.version);
#if !defined(_WIN32) && !defined(__ANDROID__)
    // Linux: the release page (its notes and packages); updating is the package manager's / Flathub's job.
    if (auto* w = ctx().window; w && w->isShown() && !state().release.htmlUrl.empty())
        ui::Toasts::show(w, i18n::format(L"AeroTube {} is out", {version}), ui::ToastKind::Info, L"Release page",
                         [url = toWide(state().release.htmlUrl)] { openPath(url); });
    else if (manual) toast(i18n::format(L"AeroTube {} is out", {version}));
    return;
#endif
    if (!installable(state().release)) {
        if (manual) toast(noPackage(version));
        return;
    }
    if (auto* w = ctx().window; w && w->isShown())
        ui::Toasts::show(w, i18n::format(L"AeroTube {} is out", {version}), ui::ToastKind::Info, L"Download and install",
                         [] { startUpdate(); });
    else toast(i18n::format(L"AeroTube {} is out. You can install it from Settings › About.", {version}), false, true);
}

void startCheck(bool manual) {
    auto& s = state();
    if (s.phase == Phase::Checking || s.phase == Phase::Downloading) return;
    s.phase = Phase::Checking;
    refreshUpdateRow();
    async(Priority::Low, life().ref(), [] { return updater::check(updater::currentVersion()); },
          [manual](Result<updater::CheckResult> r) {
              auto& s = state();
              auto& st = Settings::get();
              if (!r) {
                  s.phase = Phase::Failed;
                  s.error = toWide(r.errorMessage());
                  ST_LOG_WARN("update", "check failed: {}", r.errorMessage());
                  if (manual) toast(i18n::format(L"Couldn't check for updates: {}", {s.error}), true);
                  refreshUpdateRow();
                  return;
              }
              st.lastUpdateCheck = nowUnix();
              st.markDirty();
              switch (r->status) {
              case updater::CheckStatus::NoReleases:
                  s.phase = Phase::NoReleases;
                  if (manual) toast(L"No releases on GitHub yet");
                  break;
              case updater::CheckStatus::UpToDate:
                  s.phase = Phase::UpToDate;
                  s.release = std::move(r->release);
                  if (manual) toast(i18n::format(L"AeroTube is up to date ({})", {toWide(updater::currentVersion())}));
                  break;
              case updater::CheckStatus::Available:
                  s.phase = Phase::Available;
                  s.release = std::move(r->release);
                  // A version the user skipped stays quiet at startup; asking explicitly always shows it.
                  if (manual || s.release.version != st.skippedVersion) announce(manual);
                  break;
              }
              refreshUpdateRow();
          });
}

void onProgress(int64_t done, int64_t total) {
    auto& s = state();
    if (s.phase != Phase::Downloading) return;
    s.done = done;
    if (total > 0) s.total = total;
    if (g_progressRow) {
        g_progressRow->setDesc(downloadText());
        g_progressRow->setProgress(downloadFraction());
    }
}

void startUpdate() {
    auto& s = state();
    if (s.phase != Phase::Available) return;
    const updater::Release release = s.release;
    const updater::Asset* asset = installable(release);
    if (!asset) {   // e.g. a stale toast action
        toast(noPackage(toWide(release.version)));
        return;
    }
    s.phase = Phase::Downloading;
    s.done = 0;
    s.total = asset->size > 0 ? asset->size : -1;
    s.cancel = std::make_shared<YoutubeExplode::CancellationTokenSource>();
    refreshUpdateRow();
    toast(i18n::format(L"Downloading AeroTube {}…", {toWide(release.version)}));
    const fs::path target = updater::currentExe();
    async(
        Priority::Normal, life().ref(),
        [release, target, token = s.cancel->token()] {
            updater::downloadAndInstall(
                release, target, [](int64_t done, int64_t total) { Dispatcher::post([done, total] { onProgress(done, total); }); },
                token);
        },
        [release, target](Result<Unit> r) {
            auto& s = state();
            if (!r) {
                bool cancelled = false;
                try {
                    std::rethrow_exception(r.error());
                } catch (const updater::Cancelled&) {
                    cancelled = true;
                } catch (...) {
                }
                s.phase = Phase::Available;
                s.cancel.reset();
                if (cancelled) {
                    toast(L"Update canceled");
                } else {
                    ST_LOG_WARN("update", "install of {} failed: {}", release.version, r.errorMessage());
                    toast(i18n::format(L"Couldn't install the update: {}", {toWide(r.errorMessage())}), true);
                }
                refreshUpdateRow();
                return;
            }
#ifdef __ANDROID__
            // The system's installer asks now; installing stops this process (the next start is the new version).
            ST_LOG_INFO("update", "{} handed to the package installer", release.version);
            s.phase = Phase::Available;
            s.cancel.reset();
            refreshUpdateRow();
#else
            // The new exe is in place (the old one is parked and recorded until the next start): restart into it.
            ST_LOG_INFO("update", "{} installed, restarting", release.version);
            installer::launchAfterExit(target, L"--updated");
            quitApp();
#endif
        });
}

void skipVersion() {
    auto& st = Settings::get();
    st.skippedVersion = state().release.version;
    st.markDirty();
    state().phase = Phase::Idle;
    toast(i18n::format(L"Skipped AeroTube {}. You'll be notified when a newer version is out.", {toWide(st.skippedVersion)}));
    refreshUpdateRow();
}

// ---- Uninstall ---------------------------------------------------------------------------------------------

void runUninstall(bool removeData, bool self) {
    async(Priority::Normal, life().ref(),
          [removeData] {
              // The data folder is shared by every copy: never delete it under another running AeroTube.
              const bool keepData = removeData && installer::otherInstanceRunning();
              installer::uninstall(removeData && !keepData);
              return keepData;
          },
          [removeData, self](Result<bool> r) {
              if (!r) {
                  toast(i18n::format(L"Couldn't uninstall: {}", {toWide(r.errorMessage())}), true);
                  refresh();
                  return;
              }
              const bool keptData = *r;
              if (keptData) toast(L"Settings and data weren't deleted because another copy of AeroTube is running", true, true);
              // This copy is the installed one, or its data is going: the files go once this process has exited.
              if (self || (removeData && !keptData)) {
                  quitApp();
                  return;
              }
              toast(L"Installed copy removed");
              // This copy keeps running: the app identity the uninstall removed with the installed copy (key, Start
              // menu shortcut, jump list) is registered again for it, as its next start would.
              initWinShell();
              refresh();
          });
}

void confirmUninstall() {
    const auto installed = installer::installedExe();
    const fs::path dir = installed ? installed->parent_path() : installer::locations().dir;
    const bool self = installer::runningInstalled();
    const bool others = installer::otherInstanceRunning();   // e.g. a portable / dev copy: it uses the same data
    const std::wstring body =
        self ? i18n::format(L"The program files, Start menu shortcut and Installed apps entry will be removed, and AeroTube will close. Location: {}",
                            {dir.wstring()})
             : i18n::format(L"The program files, Start menu shortcut and Installed apps entry will be removed. Location: {}",
                            {dir.wstring()});
    auto* d = ui::Dialog::open(ctx().window, L"Uninstall AeroTube?", body, 520);
    if (!d) return;
    auto removeData = std::make_shared<bool>(false);
    // One whole text per case (the "AeroTube closes" note is never appended to a translated sentence).
    const wchar_t* dataDesc =
        others ? L"Another copy of AeroTube is running. Close it first to delete settings and data."
        : self ? L"Your library, downloaded songs, settings, sessions and cache will be deleted from this computer."
               : L"Your library, downloaded songs, settings, sessions and cache will be deleted from this computer. This option also closes AeroTube.";
    auto* row = d->body()->add<SettingRow>(L"Also delete settings and cache", dataDesc);
    auto* toggle = row->control<ui::Toggle>(40.f);
    toggle->setEnabled(!others);
    toggle->onChange = [removeData](bool v) { *removeData = v; };
    d->addButton(L"Cancel", ButtonKind::Ghost, {});
    d->addButton(L"Uninstall", ButtonKind::Secondary, [removeData, self] { runUninstall(*removeData, self); })
        ->setDestructive(true);
}

// ---- Section ---------------------------------------------------------------------------------------------------

void buildUpdateRow(ui::Column* c) {
    auto& s = state();
    const auto& st = Settings::get();
    const std::wstring version = toWide(s.release.version);
    // A whole sentence ("Son denetim: 3 saat önce." / "Henüz denetlenmedi."): the trailing "{}" of the texts below.
    const std::wstring last =
        st.lastUpdateCheck > 0 ? i18n::format(L"Last checked {}.", {relativeTime(st.lastUpdateCheck)}) : L"Not checked yet.";
    switch (s.phase) {
    case Phase::Available: {
        const updater::Asset* asset = installable(s.release);
        std::wstring desc;
        if (asset && asset->size > 0) desc += megabytes(asset->size);
        if (const std::wstring date = releaseDate(s.release.publishedAt); !date.empty()) desc += (desc.empty() ? L"" : L" · ") + date;
        if (!desc.empty()) desc += L". ";
#ifdef _WIN32
        desc += asset ? L"The download is verified; AeroTube restarts on the new version and keeps your queue."
                      : L"This release has no Windows package.";
#elif defined(__ANDROID__)
        desc += asset ? L"The download is verified; then Android asks you to confirm the update."
                      : L"This release has no Android package.";
#else
        desc += L"On Linux, your package manager, Flathub or a new AppImage from the release page does the update.";
#endif
        auto* row = c->add<AboutRow>(i18n::format(L"Version {} is available", {version}), desc);
        if (!s.release.htmlUrl.empty())
            row->button(ButtonKind::Ghost, L"Release notes", "external-link", [url = toWide(s.release.htmlUrl)] { openPath(url); });
        row->button(ButtonKind::Ghost, L"Skip this version", {}, [] { skipVersion(); });
        if (asset) row->button(ButtonKind::Primary, L"Download and install", "download", [] { startUpdate(); });
        return;
    }
    case Phase::Downloading: {
        auto* row = c->add<AboutRow>(i18n::format(L"Downloading AeroTube {}", {version}), downloadText());
        row->button(ButtonKind::Ghost, L"Cancel", {}, [] {
            if (const auto& cancel = state().cancel) cancel->cancel();
        });
        row->setProgress(downloadFraction());
        g_progressRow = row;
        return;
    }
    default: break;
    }
    std::wstring title = L"Updates", desc;
    switch (s.phase) {
    case Phase::Checking: desc = L"Checking GitHub for a new version…"; break;
    case Phase::UpToDate: {
        // The running version (a dev build may be newer than the latest release).
        const std::string current = updater::currentVersion();
        title = L"AeroTube is up to date";
        desc = updater::compareVersions(s.release.version, current) < 0
                   ? i18n::format(L"You're on AeroTube {} (latest on GitHub: {}). {}", {toWide(current), version, last})
                   : i18n::format(L"You're on AeroTube {}. {}", {toWide(current), last});
        break;
    }
    case Phase::NoReleases: desc = i18n::format(L"No releases on GitHub yet. {}", {last}); break;
    case Phase::Failed: desc = i18n::format(L"Couldn't check: {}", {s.error}); break;
    default:
#if defined(_WIN32) || defined(__ANDROID__)
        desc = i18n::format(L"New versions are published on GitHub; when one is found, it's downloaded, verified and installed in one click. {}", {last});
#else
        desc = i18n::format(L"New versions are published on GitHub; you're told when one is found. {}", {last});
#endif
        if (!st.skippedVersion.empty()) desc += L" " + i18n::format(L"Skipped version {}.", {toWide(st.skippedVersion)});
        break;
    }
    auto* row = c->add<AboutRow>(title, desc);
    const bool busy = s.phase == Phase::Checking;
    row->button(ButtonKind::Secondary,
                busy                         ? L"Checking…"
                : s.phase == Phase::Failed ? L"Try again"
                                             : L"Check for updates",
                "refresh", [] { startCheck(true); }, !busy);
}

// The installed copy (AeroTubeSetup.exe put it there): where it is and "Uygulamayı kaldır". A portable copy without an
// installed one shows nothing here (installing is the setup's job).
void buildInstallRow(ui::Column* c) {
    const auto installed = installer::installedExe();
    if (!installed) return;
    if (installer::runningInstalled()) {
        auto* row = c->add<AboutRow>(i18n::format(L"Installed: {}", {installed->parent_path().wstring()}),
                                     L"Opens from the Start menu and appears in Windows Settings › Apps › Installed apps. When you uninstall, you can choose to keep your settings.");
        row->button(ButtonKind::Secondary, L"Uninstall", "trash", [] { confirmUninstall(); });
        return;
    }
    // A portable copy runs while an installed one exists: both use the same settings and library.
    const std::string v = updater::fileProductVersion(*installed);
    auto* row = c->add<AboutRow>(
        i18n::format(L"Installed: {}", {installed->parent_path().wstring()}),
        v.empty() ? L"You're running a portable copy right now; both use the same settings and library."
                  : i18n::format(L"Installed version {}. You're running a portable copy right now; both use the same settings and library.",
                                 {toWide(v)}));
    row->button(ButtonKind::Secondary, L"Uninstall", "trash", [] { confirmUninstall(); });
}

} // namespace

void initUpdater() {
    auto& s = state();
    s.startedAt = steadyMs();
    // Leftovers of an update (the previous process may still be exiting, hence the retries on a worker) and, for the
    // installed copy, a registration that follows the updated exe.
    background(Priority::Low, [exe = updater::currentExe()] {
        updater::cleanupAfterUpdate(exe, 30000);
        installer::refreshRegistration();
    });
    if (installer::hasArg(L"--updated"))
        Dispatcher::post([] { toast(i18n::format(L"AeroTube updated to {}", {toWide(updater::currentVersion())})); });
    if (installer::hasArg(L"--installed")) Dispatcher::post([] { toast(L"AeroTube is installed. You can open it from the Start menu."); });
    // Quitting (or the session ending) cancels a running update download: a process whose windows are gone must never
    // swap the exe behind the user's back. The worker stops at its next read and removes its temp files.
    ctx().persistHooks.push_back([] {
        if (const auto& cancel = state().cancel) cancel->cancel();
    });
    // Automatic check: once, ~20 s after startup (off the startup path), at most once a day.
    ctx().housekeepingHooks.push_back([] {
        auto& s = state();
        if (s.autoCheckDone || steadyMs() - s.startedAt < 20000) return;
        s.autoCheckDone = true;
        const auto& st = Settings::get();
        const int64_t now = nowUnix();
        if (!st.updateCheck || (st.lastUpdateCheck > 0 && now >= st.lastUpdateCheck && now - st.lastUpdateCheck < 86400)) return;
        startCheck(false);
    });
}

void buildAboutSection(ui::Column* c, const std::function<void()>& rebuild) {
    pageRebuild() = rebuild;
    const std::string version = updater::currentVersion();
#ifdef _WIN32
    c->add<SettingRow>(L"AeroTube " + toWide(version),
                       L"A native Windows app built with Direct2D + DirectWrite. Catalog: MusicBrainz, Cover Art Archive, ListenBrainz and Wikimedia Commons (open data). Audio: YouTube (YoutubeExplode C++). Lyrics: LRCLIB.");
#elif defined(__ANDROID__)
    c->add<SettingRow>(L"AeroTube " + toWide(version),
                       L"A native Android app written in C++. Catalog: MusicBrainz, Cover Art Archive, ListenBrainz and Wikimedia Commons (open data). Audio: YouTube (YoutubeExplode C++). Lyrics: LRCLIB.");
#elif defined(__APPLE__)
    c->add<SettingRow>(L"AeroTube " + toWide(version),
                       L"A native macOS app written in C++. Catalog: MusicBrainz, Cover Art Archive, ListenBrainz and Wikimedia Commons (open data). Audio: YouTube (YoutubeExplode C++). Lyrics: LRCLIB.");
#else
    c->add<SettingRow>(L"AeroTube " + toWide(version),
                       L"A native Linux app written in C++. Catalog: MusicBrainz, Cover Art Archive, ListenBrainz and Wikimedia Commons (open data). Audio: YouTube (YoutubeExplode C++). Lyrics: LRCLIB.");
#endif
    auto* author = c->add<AboutRow>(L"Aaron Singh (AaronS)",
                                    L"Author of AeroTube v2 · GitHub (A-Singh15), X (@itsaaronsi), and aarons.vercel.app");
    author->button(ButtonKind::Secondary, L"GitHub", "external-link", [] { openPath(L"https://github.com/A-Singh15"); });
    author->button(ButtonKind::Ghost, L"X (@itsaaronsi)", "external-link", [] { openPath(L"https://x.com/itsaaronsi"); });
    author->button(ButtonKind::Ghost, L"Website", "external-link", [] { openPath(L"https://aarons.vercel.app/"); });
    settingsToggle(c, L"Check for updates automatically",
                   L"Checks GitHub for new versions at startup, at most once a day. Only version info is requested.",
                   Settings::get().updateCheck, [](bool v) { Settings::get().updateCheck = v; });
    buildUpdateRow(c->add<UpdateSlot>());   // refreshed in place by refreshUpdateRow()
    buildInstallRow(c);
}

} // namespace st::app
