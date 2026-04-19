#include "app/HeadphoneEqSettings.h"

#include "app/AccessTier.h"
#include "app/AppContext.h"
#include "app/AutoEq.h"
#include "app/Features.h"
#include "app/PageWidgets.h"
#include "app/Router.h"
#include "app/SettingsWidgets.h"
#include "app/SystemOpen.h"
#include "audio/AudioEngine.h"
#include "audio/ParametricEq.h"
#include "core/Async.h"
#include "core/Dispatcher.h"
#include "core/I18n.h"
#include "core/Log.h"
#include "core/Utf.h"
#include "gfx/Theme.h"
#include "player/Player.h"
#include "ui/Layout.h"
#include "ui/Popups.h"
#include "ui/TextBox.h"
#include "ui/Window.h"

#ifdef _WIN32
#include <shellapi.h>
#include <shobjidl.h>
#include <wrl/client.h>
#else
#include "app/WinCompat_linux.h"
#include "ui/FileDialog.h"

#include <glib.h>   // g_get_user_special_dir
#endif

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>

namespace st::app {

using gfx::accent;
using gfx::colors;
#ifdef _WIN32
using Microsoft::WRL::ComPtr;
#endif
namespace type = gfx::type;

namespace {

// ---- helpers --------------------------------------------------------------------------------------------------------

// "−6,3 dB" / "+2 dB" with the UI language's decimal separator.
std::wstring dbLabel(double db) {
    const double r = std::round(db * 10) / 10;
    wchar_t b[24];
    if (r == 0) return L"0 dB";
    swprintf(b, 24, r == std::floor(r) ? L"%+.0f dB" : L"%+.1f dB", r);
    std::wstring s = b;
    std::replace(s.begin(), s.end(), L'.', i18n::decimalSeparator());
    if (!s.empty() && s[0] == L'-') s[0] = L'\x2212';
    return s;
}

std::wstring formLabel(const std::string& form) {
    if (form == "over-ear") return L"Over-ear";
    if (form == "in-ear") return L"In-ear";
    if (form == "earbud") return L"Earbud";
    return {};
}

// The device the correction applies to: the one playing now, else the one picked in Ayarlar, else Windows' default.
struct Device {
    std::wstring id, name;
    bool headphones = false;
    bool operator==(const Device&) const = default;
};

// The render endpoints, enumerated once per panel (worker).
struct DeviceList {
    std::vector<audio::OutputDevice> devices;
    bool ready = false;
};

Device currentDevice(const DeviceList& list) {
    const auto& s = Settings::get();
    audio::OutputInfo o;
    if (const auto* p = ctx().player) o = p->outputInfo();
    auto known = [&](const std::wstring& id) -> const audio::OutputDevice* {
        for (const auto& d : list.devices)
            if (d.id == id) return &d;
        return nullptr;
    };
    if (o.open && !o.deviceId.empty()) return {o.deviceId, o.deviceName, o.headphones};
    if (!s.outputDeviceId.empty()) {
        const std::wstring id = toWide(s.outputDeviceId);
        if (const auto* d = known(id)) return {d->id, d->name, d->headphones};
        return {id, toWide(s.outputDeviceName), false};
    }
    for (const auto& d : list.devices)
        if (d.isDefault) return {d.id, d.name, d.headphones};
    if (!o.deviceId.empty()) return {o.deviceId, o.deviceName, o.headphones};
    return {};
}

void openPage(const std::string& url) {
    if (url.rfind("https://", 0) != 0) return;
    sysopen::url(url);
}

// ---- the AutoEq search dialog --------------------------------------------------------------------------------------

constexpr float kListH = 336;
constexpr size_t kMaxRows = 120;

// The index, parsed once per run (the dialog may open many times).
std::shared_ptr<const std::vector<autoeq::Entry>>& indexCache() {
    static std::shared_ptr<const std::vector<autoeq::Entry>> index;
    return index;
}

// One entry: the model, then its measurement source and type.
class EntryRow : public ui::Widget {
public:
    EntryRow(const autoeq::Entry& e, bool current) : current_(current) {
        focusable = true;
        title_ = gfx::Text(toWide(e.model), type::body);
        std::wstring meta = toWide(autoeq::describeSource(e));
        if (const std::wstring f = formLabel(e.form); !f.empty()) meta += L" · " + f;
        meta_ = gfx::Text(meta, type::caption);
    }
    std::function<void()> onPick;

    bool activatable() const override { return true; }
    bool onActivate() override {
        if (!onPick) return false;
        const auto pick = onPick;   // closes the dialog
        pick();
        return true;
    }
    float preferredHeight(float) override { return 52; }
    bool onMouseDown(const ui::MouseEvent& e) override { return e.button == ui::MouseButton::Left; }
    void onMouseUp(const ui::MouseEvent& e) override {
        if (rect().contains(e.pos) && onPick) {
            const auto pick = onPick;
            pick();
        }
    }
    void onMouseEnter() override { hover_.to(1, ui::motion::microMs(ui::motion::fast)); }
    void onMouseLeave() override { hover_.to(0, ui::motion::microMs(ui::motion::fast)); }
    LPCWSTR cursor() const override { return IDC_HAND; }
    void paint(Canvas& c) override {
        const Rect r = rect();
        const auto& col = colors();
        if (current_) {
            c.fillRect(r, accent().tint12);
            c.fillRect({r.x, r.y, 2, r.h}, accent().base);
        } else {
            c.fillRect(r, col.overlayHover.mulAlpha(hover_));
        }
        c.text(title_, {r.x + 12, r.y + 7, r.w - 24, 20}, current_ ? accent().base : col.fgPrimary, gfx::VAlign::Center);
        c.text(meta_, {r.x + 12, r.y + 28, r.w - 24, 16}, col.fgSecondary, gfx::VAlign::Center);
    }

private:
    bool current_;
    gfx::Text title_, meta_;
    ui::Anim hover_;
};

class SearchBody : public ui::Widget {
public:
    SearchBody(Device device, ui::Dialog* dialog) : device_(std::move(device)), dialog_(dialog) {
        query_ = add<ui::TextBox>(ui::TextBox::Look::Field, L"Search headphone models");
        if (const auto* p = autoeq::profileFor(device_.id); p && !p->fromFile()) {
            query_->setText(toWide(p->name));
            currentPath_ = p->path;
        }
        query_->onChange = [this](const std::wstring&) { filter(); };
        query_->onSubmit = [this](const std::wstring&) { filter(); };
        scroll_ = add<ui::ScrollView>();
        list_ = scroll_->setContent<ui::Column>(2.f);
        note_ = add<ui::Label>(L"Measurements: the AutoEq project (MIT license) and the sources that measured them.", type::caption,
                               ui::Tone::Tertiary);
        load();
    }
    ~SearchBody() override { life_.renew(); }

    ui::TextBox* field() const { return query_; }
    float preferredHeight(float) override { return 40 + 12 + kListH + 12 + 18; }
    void layout() override {
        const Rect r = rect();
        query_->setRect({0, 0, r.w, 40});
        scroll_->setRect({0, 52, r.w, kListH});
        note_->setRect({2, 52 + kListH + 12, r.w - 4, 18});
    }
    void paint(Canvas& c) override {
        c.strokeRounded(scroll_->rect(), gfx::radii().field, colors().hairDefault);
        paintChildren(c);
    }

private:
    void relayout() {
        scroll_->contentChanged();
        requestLayout();
        invalidate();
    }
    void load() {
        list_->clearChildren();
        if (indexCache()) {
            filter();
            return;
        }
        list_->add<SkeletonLines>(6, 52.f);
        relayout();
        async(Priority::High, life_.ref(), [] { return autoeq::loadIndex({}); },
              [this](Result<std::shared_ptr<const std::vector<autoeq::Entry>>> r) {
                  list_->clearChildren();
                  if (!r || !*r || (*r)->empty()) {
                      ST_LOG_WARN("autoeq", "index unavailable: {}", r ? std::string("empty") : r.errorMessage());
                      auto* p = list_->add<MessagePanel>("offline", L"Couldn't reach the AutoEq list. Check your connection.",
                                                         std::wstring(), L"Try again", [this, ref = life_.ref()] {
                                                             Dispatcher::post([this, ref] {   // after the click
                                                                 if (!ref.expired()) load();
                                                             });
                                                         });
                      p->setTone(MessagePanel::Tone::Offline).setCompact(true);
                      relayout();
                      return;
                  }
                  indexCache() = *r;
                  filter();
              });
    }
    void filter() {
        const auto index = indexCache();
        if (!index) return;
        list_->clearChildren();
        const std::string q = toUtf8(query_->text());
        std::vector<size_t> hits;
        if (q.find_first_not_of(" \t") == std::string::npos) {
            // Nothing typed: the start of the list (AutoEq's own order).
            for (size_t i = 0; i < index->size() && i < kMaxRows; ++i) hits.push_back(i);
        } else {
            hits = autoeq::search(*index, q, kMaxRows);
        }
        if (hits.empty()) {
            noResultsState(list_, L"No headphones by that name. Try without the brand or with fewer words.");
        }
        for (const size_t i : hits) {
            const autoeq::Entry& e = (*index)[i];
            auto* row = list_->add<EntryRow>(e, !currentPath_.empty() && e.path == currentPath_);
            row->onPick = [this, e] { pick(e); };
        }
        scroll_->scrollTo(0, false);
        relayout();
    }
    // The profile is downloaded after the dialog has gone; the device gets it then.
    void pick(const autoeq::Entry& e) {
        const Device device = device_;
        dialog_->close();
        auto keep = std::make_shared<Lifetime>();
        async(Priority::High, keep->ref(), [e] { return autoeq::fetchProfile(e, {}); },
              [keep, e, device](Result<audio::PeqProfile> r) {
                  if (!r) {
                      ST_LOG_WARN("autoeq", "profile download failed: {}", r.errorMessage());
                      toast(L"Couldn't download the profile. Check your connection and try again.", true);
                      return;
                  }
                  autoeq::DeviceProfile p;
                  p.deviceId = device.id;
                  p.deviceName = toUtf8(device.name);
                  p.name = e.model;
                  p.source = autoeq::describeSource(e);
                  p.path = e.path;
                  p.profile = std::move(*r);
                  p.profile.enabled = true;
                  autoeq::setProfile(std::move(p));
                  toast(i18n::format(L"Headphone correction on: {}", {toWide(e.model)}));
              });
    }

    Device device_;
    ui::Dialog* dialog_;
    std::string currentPath_;
    ui::TextBox* query_;
    ui::ScrollView* scroll_;
    ui::Column* list_;
    ui::Label* note_;
    Lifetime life_;
};

void showSearch(const Device& device) {
    if (!ctx().window || device.id.empty()) return;
    auto* d = ui::Dialog::open(ctx().window, L"Find your headphones",
                               i18n::format(L"Pick the headphones for \"{}\". A model may have been measured by several sources; the first is the one AutoEq recommends.",
                                            {device.name.empty() ? L"This device" : device.name}),
                               640);
    if (!d) return;
    auto* body = d->body()->add<SearchBody>(device, d);
    d->addButton(L"Close", ui::ButtonKind::Ghost, {});
    body->field()->focus();
}

// ---- import from a file -----------------------------------------------------------------------------------------

std::wstring pickEqFile() {
#ifndef _WIN32
    ui::filedialog::Options o;
    o.title = L"Choose an equalizer file";
    o.filters = {{L"Equalizer settings (.txt, .cfg)", {L"*.txt", L"*.cfg"}}, {L"All files", {L"*"}}};
    const auto files = ui::filedialog::open(ctx().window, o);
    return files.empty() ? std::wstring() : files[0].wstring();
#else
    ComPtr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return {};
    FILEOPENDIALOGOPTIONS opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST);
    const std::wstring files = L"Equalizer settings (.txt, .cfg)", all = L"All files";
    const COMDLG_FILTERSPEC types[] = {{files.c_str(), L"*.txt;*.cfg"}, {all.c_str(), L"*.*"}};
    dlg->SetFileTypes(2, types);
    const std::wstring title = L"Choose an equalizer file";
    dlg->SetTitle(title.c_str());
    if (dlg->Show(ctx().window ? ctx().window->hwnd() : nullptr) != S_OK) return {};
    ComPtr<IShellItem> item;
    PWSTR path = nullptr;
    if (FAILED(dlg->GetResult(&item)) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) || !path) return {};
    std::wstring file = path;
    CoTaskMemFree(path);
    return file;
#endif
}

struct Imported {
    std::optional<audio::PeqProfile> profile;
    audio::PeqParseInfo info;
};

void importFile(const Device& device) {
    Dispatcher::post([device] {   // the picker is modal: outside the click
        const std::wstring path = pickEqFile();
        if (path.empty()) return;
        auto keep = std::make_shared<Lifetime>();
        async(Priority::High, keep->ref(),
              [path] {
                  Imported out;
                  std::ifstream f(std::filesystem::path(path), std::ios::binary);
                  if (!f) throw std::runtime_error("unreadable");
                  std::string text(256 * 1024, '\0');
                  f.read(text.data(), static_cast<std::streamsize>(text.size()));
                  text.resize(static_cast<size_t>(f.gcount()));
                  out.profile = audio::parsePeqText(text, &out.info);
                  return out;
              },
              [keep, device, path](Result<Imported> r) {
                  if (!r) {
                      toast(L"Couldn't read the file.", true);
                      return;
                  }
                  if (!r->profile) {
                      toast(r->info.graphicEq ? L"The GraphicEQ format isn't supported: choose AutoEq's ParametricEQ.txt file."
                                              : L"No parametric EQ filters found in this file.",
                            true);
                      return;
                  }
                  autoeq::DeviceProfile p;
                  p.deviceId = device.id;
                  p.deviceName = toUtf8(device.name);
                  p.name = toUtf8(std::filesystem::path(path).stem().wstring());
                  p.profile = std::move(*r->profile);
                  p.profile.enabled = true;
                  const int n = static_cast<int>(p.profile.filters.size());
                  autoeq::setProfile(std::move(p));
                  std::wstring note = i18n::plural(L"Profile imported: {} filter", L"Profile imported: {} filters", n);
                  if (r->info.skipped > 0) note += L" · " + i18n::plural(L"{} line skipped", L"{} lines skipped", r->info.skipped);
                  toast(note);
              });
    });
}

// ---- the panel under the toggle -------------------------------------------------------------------------------------

// The device, the profile and its response (20 Hz .. 20 kHz, ±12 dB; the curve is what the engine applies: the filters
// plus the gain in front of them), the buttons. Polls the device twice a second (it changes with playback and plugs).
class HeadphoneEqPanel : public ui::Widget {
public:
    explicit HeadphoneEqPanel(ui::Toggle* toggle) : toggle_(toggle) {
        device_ = add<ui::Label>(std::wstring(), type::caption, ui::Tone::Tertiary);
        name_ = add<ui::Label>(std::wstring(), type::body, ui::Tone::Primary);
        meta_ = add<ui::Label>(std::wstring(), type::caption, ui::Tone::Secondary);
        search_ = add<ui::Button>(ui::ButtonKind::Secondary, L"Find headphones…", "search");
        search_->onClick = [this] {
            if (!tier::requireUnlocked(L"Headphone Correction (AutoEq)")) return;
            showSearch(dev_);
        };
        import_ = add<ui::Button>(ui::ButtonKind::Secondary, L"Import from a file…", "folder");
        import_->setTooltip(L"AutoEq's ParametricEQ.txt file or an Equalizer APO config file");
        import_->onClick = [this] {
            if (!tier::requireUnlocked(L"Headphone Correction (AutoEq)")) return;
            importFile(dev_);
        };
        import_->setVisible(features::fileDialogs);
        source_ = add<ui::Button>(ui::ButtonKind::Ghost, L"Measurement page", "external-link");
        source_->setTooltip(L"This profile's page on AutoEq (measurement and target curve)");
        source_->onClick = [this] {
            if (const auto* p = autoeq::profileFor(dev_.id); p && !p->fromFile()) {
                autoeq::Entry e;
                e.path = p->path;
                openPage(autoeq::pageUrl(e));
            }
        };
        remove_ = add<ui::Button>(ui::ButtonKind::Ghost, L"Remove", "trash");
        remove_->setTooltip(L"Delete this device's profile");
        remove_->onClick = [this] { autoeq::removeProfile(dev_.id); };
        toggle_->onChange = [this](bool on) {
            if (on && !tier::requireUnlocked(L"Headphone Correction (AutoEq)")) {
                toggle_->setOn(false, false);
                return;
            }
            if (autoeq::profileFor(dev_.id)) {
                autoeq::setEnabled(dev_.id, on);
            } else if (on) {
                toggle_->setOn(false);
                showSearch(dev_);   // nothing to turn on yet: find one
            }
        };
        autoeq::onChanged([ref = life_.ref(), this] {
            if (!ref.expired()) sync(true);
        });
        async(Priority::High, life_.ref(), [] { return audio::AudioEngine::outputDevices(); },
              [this](Result<std::vector<audio::OutputDevice>> r) {
                  if (r) list_.devices = std::move(*r);
                  list_.ready = true;
                  refresh();
              });
        instance_ = this;
        ++count_;
        if (!timer_) timer_ = SetTimer(nullptr, 0, 500, [](HWND, UINT, UINT_PTR, DWORD) {
            if (instance_) instance_->refresh();
        });
        refresh();
        sync(true);
    }
    ~HeadphoneEqPanel() override {
        life_.renew();
        if (instance_ == this) instance_ = nullptr;
        if (--count_ == 0 && timer_) {
            KillTimer(nullptr, timer_);
            timer_ = 0;
        }
    }

    float preferredHeight(float) override { return kPlotTop + kPlotH + 30 + 36 + 20; }
    void layout() override {
        const Rect r = rect();
        device_->setRect({0, 0, r.w, 18});
        name_->setRect({0, 24, r.w, 22});
        meta_->setRect({0, 48, r.w, 18});
        float x = 0;
        const float y = kPlotTop + kPlotH + 30;
        for (auto* b : {search_, import_, source_, remove_}) {
            if (!b->visible()) continue;
            const float w = std::ceil(b->naturalWidth());
            b->setRect({x, y, w, 36});
            x += w + 8;
        }
    }
    void paint(Canvas& c) override {
        const auto& col = colors();
        const Rect r = rect();
        const Rect p = plot();
        const auto* prof = autoeq::profileFor(dev_.id);
        const bool on = prof && prof->profile.enabled;
        // Grid: +12 / 0 / -12 dB across, 100 Hz / 1 kHz / 10 kHz down; labels outside on the right and below.
        for (const float db : {12.f, 6.f, 0.f, -6.f, -12.f}) {
            const float y = yFor(db);
            c.hline(p.x, p.right(), y, db == 0 ? col.hairDefault : col.hairSubtle);
            if (db == 12 || db == 0 || db == -12)
                c.text(db == 0 ? std::wstring(L"0 dB") : dbLabel(db), type::monoMeta, {p.right() + 8, y - 8, 52, 16}, col.fgTertiary,
                       gfx::TextAlign::Leading, gfx::VAlign::Center);
        }
        static const std::pair<double, const wchar_t*> kTicks[] = {{20, L"20"}, {100, L"100"}, {1000, L"1K"}, {10000, L"10K"}, {20000, L"20K"}};
        for (const auto& [f, label] : kTicks) {
            const float x = xFor(f);
            if (f != 20 && f != 20000) c.vline(x, p.y, p.bottom(), col.hairSubtle);
            c.text(label, type::monoMeta, {x - 24, p.bottom() + 6, 48, 16}, col.fgTertiary, gfx::TextAlign::Center);
        }
        if (prof) {
            // What the engine applies: the filters and the (clip-safe) gain in front of them.
            const double gain = audio::peqGainDb(prof->profile);
            std::vector<gfx::Point> pts;
            pts.reserve(static_cast<size_t>(p.w / 2) + 2);
            for (float x = p.x; x <= p.right() + 0.5f; x += 2) {
                const double f = fAt(x);
                const double db = audio::peqResponseDb(prof->profile, f) + gain;
                pts.push_back({std::min(x, p.right()), yFor(static_cast<float>(std::clamp(db, -12.0, 12.0)))});
            }
            c.polyline(pts.data(), pts.size(), on ? accent().base : col.fgTertiary, 1.5f);
        } else {
            c.text(L"Find your headphones or import a ParametricEQ.txt file.", type::caption,
                   {p.x, p.y + 6, p.w, 16}, col.fgTertiary, gfx::TextAlign::Center);
        }
        paintChildren(c);
        c.hline(r.x, r.right(), r.bottom() - 1, col.hairSubtle);
    }

private:
    static constexpr float kPlotTop = 80, kPlotH = 112;

    Rect plot() const {
        const Rect r = rect();
        return {r.x, r.y + kPlotTop, std::max(40.f, r.w - 60), kPlotH};
    }
    float xFor(double f) const {
        const Rect p = plot();
        return p.x + static_cast<float>((std::log10(f) - std::log10(20.0)) / 3.0) * p.w;
    }
    double fAt(float x) const {
        const Rect p = plot();
        return std::pow(10.0, std::log10(20.0) + 3.0 * (x - p.x) / p.w);
    }
    float yFor(float db) const {
        const Rect p = plot();
        return p.y + (12 - db) / 24 * p.h;
    }

    void refresh() {
        const Device d = currentDevice(list_);
        if (d == dev_) return;
        dev_ = d;
        sync(false);
    }
    void sync(bool profileChanged) {
        std::wstring device;
        if (dev_.id.empty()) device = L"The output device isn't known yet";
        else device = i18n::format(dev_.headphones ? L"Device: {} · headphones" : L"Device: {}",
                                   {dev_.name.empty() ? L"Selected device" : dev_.name});
        device_->setText(device);
        const auto* prof = autoeq::profileFor(dev_.id);
        if (prof) {
            name_->setText(toWide(prof->name.empty() ? std::string("ParametricEQ") : prof->name));
            std::wstring meta = prof->fromFile() ? L"From a file" : L"AutoEq · " + toWide(prof->source);
            meta += L" · " + i18n::plural(L"{} filter", L"{} filters", static_cast<long long>(prof->profile.filters.size()));
            meta += L" · " + i18n::format(L"preamp {}", {dbLabel(audio::peqGainDb(prof->profile))});
            meta_->setText(meta);
        } else {
            name_->setText(L"No profile for this device");
#ifdef _WIN32
            meta_->setText(dev_.headphones ? L"Windows recognizes this device as headphones." : std::wstring());
#else   // a guess from the name and Bluetooth (audio/MiniaudioOutput)
            meta_->setText(dev_.headphones ? L"This device looks like headphones." : std::wstring());
#endif
        }
        toggle_->setOn(prof && prof->profile.enabled, profileChanged);
        search_->setEnabled(!dev_.id.empty());
        import_->setEnabled(!dev_.id.empty());
        source_->setVisible(prof && !prof->fromFile());
        remove_->setVisible(prof != nullptr);
        requestLayout();
        invalidate();
    }

    ui::Toggle* toggle_;
    ui::Label *device_, *name_, *meta_;
    ui::Button *search_, *import_, *source_, *remove_;
    DeviceList list_;
    Device dev_;
    Lifetime life_;
    static inline HeadphoneEqPanel* instance_ = nullptr;
    static inline int count_ = 0;
    static inline UINT_PTR timer_ = 0;
};

} // namespace

void buildHeadphoneEqRows(ui::Column* c, const std::function<void()>&) {
    auto* row = c->add<SettingRow>(L"Headphone correction (AutoEq)",
                                   L"A parametric equalizer that flattens your headphones' frequency response: from the AutoEq project's thousands of measurements or a ParametricEQ.txt / Equalizer APO file. Each output device remembers its own profile, and the profile follows the device. Applied after the 10-band equalizer.");
    auto* toggle = row->control<ui::Toggle>(40.f);
    c->add<HeadphoneEqPanel>(toggle);
}

// Kapalı / Hafif / Orta / Güçlü (the segments in audio::CrossfeedPreset's order), applied while playing: the engine
// ramps to it over 20 ms. It applies to whatever output plays. There is no "only on headphones": the app can't tell
// reliably (a USB DAC or amplifier, or a jack Windows reports as "Speakers / Headphones", says speakers; on Linux the
// engine only guesses from the name), and a switch that silently did nothing there would be worse than none.
void buildCrossfeedRow(ui::Column* c) {
    auto* row = c->add<SettingRow>(
        L"Crossfeed",
        L"Makes sounds panned fully left or right (common on old stereo recordings) sound natural on headphones and less tiring: a little of each channel's bass also reaches the other ear, slightly delayed, as it would from speakers. Sounds in the centre stay as they are. Light changes the least, Strong is closest to speakers; not needed when you listen on speakers.");
    const std::vector<std::wstring> modes{L"Off", L"Light", L"Medium", L"Strong"};
    const int cur = tier::unlocked() ? static_cast<int>(audio::crossfeedFromId(Settings::get().crossfeed)) : 0;
    auto* seg = row->control<Segmented>(Segmented(modes, 0).naturalWidth(), modes, cur);
    seg->onChange = [](int i) {
        if (i > 0 && !tier::requireUnlocked(L"Crossfeed Audio")) {
            if (ctx().router) ctx().router->navigate(ctx().router->current(), true);
            return;
        }
        auto& s = Settings::get();
        s.crossfeed = audio::crossfeedId(static_cast<audio::CrossfeedPreset>(i));
        s.markDirty();
        if (auto* p = ctx().player) p->applyAudioSettings();
    };
}

// Startup: the profiles to the engine, and again after every change.
void initHeadphoneEq() {
    autoeq::load();
    auto push = [] {
        if (auto* p = ctx().player) p->setDeviceEq(autoeq::engineProfiles());
    };
    push();
    autoeq::onChanged(push);
}

} // namespace st::app
