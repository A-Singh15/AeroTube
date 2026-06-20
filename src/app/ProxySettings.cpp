// Ayarlar › Bağlantılar › Proxy (core/Proxy): Sistem / Kapalı / HTTP / SOCKS5, the server, an optional user name and
// password, "Yerel adresleri atla" and a connection test. Everything applies at once (core/Proxy picks the session per
// request; streams and listen together reconnect): the mode and the toggle as they change, the text fields on Enter,
// with the test, when they lose focus and when the page goes away (typing a host or a port must not reconnect the app
// on every key).
#include "app/ProxySettings.h"

#include "app/AppContext.h"
#include "app/SettingsWidgets.h"
#include "core/Async.h"
#include "core/Dispatcher.h"
#include "core/I18n.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "core/Proxy.h"
#include "core/SafeFile.h"
#include "core/Secret.h"
#include "core/Utf.h"
#include "ui/TextBox.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <string.h>    // explicit_bzero
#include <strings.h>   // strncasecmp
#endif

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <utility>
#include <string>


namespace st::app {

namespace {

constexpr char kTag[] = "proxy";
constexpr wchar_t kPasswordFile[] = L"proxy.dat";   // in the profile, sealed by core/Secret (this user only)

std::filesystem::path passwordFile() { return paths::appData() / kPasswordFile; }

// The password of the saved setting (startup and UI thread).
std::string& savedPassword() {
    static std::string p;
    return p;
}

std::string readPassword() {
    std::ifstream f(passwordFile(), std::ios::binary);
    if (!f) return {};
    std::string enc((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (enc.empty()) return {};
    auto plain = st::secret::unprotect(enc);   // core/Secret: DPAPI on Windows, the keyring's key on Linux
    if (!plain) {
        ST_LOG_WARN(kTag, "{}", "the saved proxy password could not be decrypted");
        return {};
    }
    return std::move(*plain);
}

// Overwrites a password in memory before it is dropped.
void wipeBytes(void* p, size_t n) {
    if (n == 0) return;
#ifdef _WIN32
    SecureZeroMemory(p, n);
#else
    explicit_bzero(p, n);
#endif
}
void wipe(std::string& s) { wipeBytes(s.data(), s.size()); }
void wipe(std::wstring& s) { wipeBytes(s.data(), s.size() * sizeof(wchar_t)); }

// Empty: the file goes.
bool writePassword(const std::string& secret) {
    if (secret.empty()) {
        std::error_code ec;
        std::filesystem::remove(passwordFile(), ec);
        std::filesystem::remove(safefile::sibling(passwordFile(), L".tmp"), ec);
        return true;
    }
    const auto blob = st::secret::protect(secret, L"AeroTube proxy");
    if (!blob) return false;
    // Flushed before the rename (core/SafeFile). No .old copy: a removed password must not stay behind.
    const bool ok = safefile::write(passwordFile(), *blob, {.keepOld = false});
    if (!ok) ST_LOG_WARN(kTag, "could not write {}", toUtf8(kPasswordFile));
    return ok;
}

proxy::Config configFromSettings() {
    const auto& s = Settings::get();
    proxy::Config c;
    c.mode = proxy::parseMode(s.proxyMode).value_or(proxy::Mode::System);
    c.host = s.proxyHost;
    c.port = static_cast<uint16_t>(std::clamp(s.proxyPort, 0, 65535));
    c.user = s.proxyUser;
    if (!c.user.empty()) c.password = savedPassword();
    c.bypassLocal = s.proxyBypassLocal;
    return c;
}

void applySettings() { proxy::configure(configFromSettings()); }

// What the user reads for a failure of the proxy itself (toasts, the test row).
std::wstring problemText(proxy::Problem p) {
    switch (p) {
    case proxy::Problem::Unusable: return L"The proxy setting is incomplete: enter the server name and port.";
    case proxy::Problem::NameNotFound: return L"Proxy server not found: check its name.";
    case proxy::Problem::Unreachable: return L"Can't connect to the proxy server: make sure it is running and the port is right.";
    case proxy::Problem::Timeout: return L"The proxy server isn't responding.";
    case proxy::Problem::AuthRequired: return L"The proxy server asks for a user name and password.";
    case proxy::Problem::AuthFailed: return L"The proxy server didn't accept the user name or password.";
    case proxy::Problem::Protocol: return L"This server doesn't answer like a proxy of the chosen kind: is it HTTP or SOCKS5?";
    case proxy::Problem::Refused: return L"The proxy server refused this connection.";
    default: return {};
    }
}

// Two fields side by side in one row's control slot: the second has a fixed width (`secondW`), or both share it.
class FieldPair : public ui::Widget {
public:
    FieldPair(float secondW, std::wstring firstHint, std::wstring secondHint) : secondW_(secondW) {
        first = add<ui::TextBox>(ui::TextBox::Look::Field, std::move(firstHint));
        second = add<ui::TextBox>(ui::TextBox::Look::Field, std::move(secondHint));
    }
    ui::TextBox* first = nullptr;
    ui::TextBox* second = nullptr;
    void layout() override {
        const Rect r = rect();
        constexpr float gap = 8;
        const float sw = secondW_ > 0 ? secondW_ : (r.w - gap) / 2;
        first->setRect({0, 0, r.w - sw - gap, r.h});
        second->setRect({r.w - sw, 0, sw, r.h});
    }

private:
    float secondW_;
};

// The test row: its description shows the result; the Lifetime keeps a late result away from a rebuilt page.
class TestRow : public SettingRow {
public:
    using SettingRow::SettingRow;
    Lifetime life;
};

// The server typed in the two fields; nothing when it isn't valid. A pasted URL's scheme goes ("socks5://host:1080"),
// and "host:port" typed in the first field fills both.
std::optional<proxy::Target> parseServer(const std::wstring& hostText, const std::wstring& portText) {
    std::string h = toUtf8(hostText);
    h.erase(0, h.find_first_not_of(" \t"));
    while (!h.empty() && (h.back() == ' ' || h.back() == '\t' || h.back() == '/')) h.pop_back();
    for (const char* scheme : {"http://", "https://", "socks5h://", "socks5://", "socks://"})
#ifdef _WIN32
        if (const size_t n = std::strlen(scheme); h.size() > n && _strnicmp(h.c_str(), scheme, n) == 0) {
#else
        if (const size_t n = std::strlen(scheme); h.size() > n && strncasecmp(h.c_str(), scheme, n) == 0) {
#endif
            h.erase(0, n);
            break;
        }
    std::string p = toUtf8(portText);
    std::erase_if(p, [](char ch) { return ch == ' ' || ch == '\t'; });
    uint16_t fieldPort = 0;
    if (!p.empty()) {
        const bool digits = p.size() <= 5 && std::all_of(p.begin(), p.end(), [](char ch) { return ch >= '0' && ch <= '9'; });
        const int n = digits ? std::stoi(p) : 0;
        if (n < 1 || n > 65535) return std::nullopt;
        fieldPort = static_cast<uint16_t>(n);
    }
    // The port field is the default for a host typed alone: parseAuthority() refuses a bare host without one, which
    // turned away every server typed into the two fields, the usual way, since the rows came in 0.13.0 (#55).
    auto target = proxy::parseAuthority(h, fieldPort);
    if (!target) return std::nullopt;   // also "host" alone with the port field empty
    if (fieldPort) target->port = fieldPort;   // the port field wins over a "host:port" typed in the first
    return target;
}

std::string trimmedUser(const std::wstring& text) {
    std::string u = toUtf8(text);
    u.erase(0, u.find_first_not_of(" \t"));
    while (!u.empty() && (u.back() == ' ' || u.back() == '\t')) u.pop_back();
    return u;
}

// Saves a server with its user name and password (an empty password typed keeps the saved one) and applies it, now
// or (`later`) on the next turn of the UI loop. False: the password could not be written.
bool commit(const proxy::Target& target, const std::string& user, const std::wstring& typedPassword, bool later) {
    std::string typed = toUtf8(typedPassword);
    std::string pw = user.empty() ? std::string() : (typed.empty() ? savedPassword() : typed);
    wipe(typed);
    if (pw != savedPassword()) {
        if (!writePassword(pw)) {
            wipe(pw);
            return false;
        }
        savedPassword() = pw;
    }
    wipe(pw);
    auto& s = Settings::get();
    s.proxyHost = target.host;
    s.proxyPort = target.port;
    s.proxyUser = user;
    s.markDirty();
    if (later) Dispatcher::post([] { applySettings(); });
    else applySettings();
    return true;
}

// The text fields as typed and not yet applied. They apply on Enter, with the test, when they lose focus and when the
// page goes away with them edited (another page, a rebuild after a mode switch, the app closing): a server typed
// and left without Enter was lost before (#55). Only a valid server applies without Enter or the test, silently.
struct Draft {
    ui::TextBox* host = nullptr;
    ui::TextBox* port = nullptr;
    ui::TextBox* user = nullptr;
    ui::TextBox* password = nullptr;
    ui::Button* test = nullptr;
    TestRow* testRow = nullptr;
    bool dirty = false;
    // The fields' text as typed (setText() doesn't notify): what the page saves when it goes, its widgets gone by then.
    std::wstring hostText, portText, userText, passwordText;

    ~Draft() {
        saveTyped(/*later=*/true);
        wipe(passwordText);
    }

    void markDirty() {
        if (dirty) return;
        dirty = true;
        test->setLabel(L"Apply and test");
        testRow->requestLayout();
    }

    // Without the widgets (the page is going): saves a valid edited server, silently.
    void saveTyped(bool later) {
        if (!dirty) return;
        if (auto target = parseServer(hostText, portText); target && commit(*target, trimmedUser(userText), passwordText, later)) {
            dirty = false;
            ST_LOG_INFO(kTag, "{}", "the edited proxy server was saved as the page went");
        }
    }

    // A field lost focus: applies an edited server once it is valid, silently (half typed: nothing yet).
    void applyIfValid() {
        if (dirty && parseServer(hostText, portText)) apply(false);
    }

    // Saves and applies the fields. `report`: a toast for invalid input or for the change itself. False: invalid.
    bool apply(bool report) {
        auto target = parseServer(hostText, portText);
        host->setError(!target);
        port->setError(!target);
        if (!target) {
            if (report) toast(L"Invalid proxy server: enter a name or an IP address and a port from 1 to 65535.", true);
            return false;
        }
        const std::string u = trimmedUser(userText);
        if (!commit(*target, u, passwordText, /*later=*/false)) {
            if (report) toast(L"The password couldn't be saved.", true);
            return false;
        }
        // The fields show what is kept ("host:port" typed in one goes into both).
        hostText = toWide(target->host);
        portText = std::to_wstring(target->port);
        host->setText(hostText);
        port->setText(portText);
        wipe(passwordText);
        passwordText.clear();
        password->setText({});
        password->setPlaceholder(savedPassword().empty() ? L"Password" : L"Password saved");
        dirty = false;
        test->setLabel(L"Test connection");
        testRow->requestLayout();
        if (report) toast(L"Proxy setting applied");
        return true;
    }
};

// The page's draft, for the exit hook (App::persist saves settings.json before the pages are destroyed).
std::weak_ptr<Draft>& liveDraft() {
    static std::weak_ptr<Draft> d;
    return d;
}

void runTest(const std::shared_ptr<Draft>& draft) {
    if (draft->dirty && !draft->apply(true)) return;
    TestRow* row = draft->testRow;
    ui::Button* button = draft->test;
    row->setDescription(L"Testing…");
    button->setEnabled(false);
    const bool named = proxy::named();
    async(
        Priority::Normal, row->life.ref(), [] { return proxy::test(); },
        [row, button, named](Result<proxy::TestResult> r) {
            button->setEnabled(true);
            if (r && r->ok) {
                row->setDescription(i18n::format(L"The connection works: YouTube answered in {} ms.", {std::to_wstring(r->ms)}));
                return;
            }
            std::wstring text;
            if (r && named && r->report.problem != proxy::Problem::None) text = problemText(r->report.problem);
            if (text.empty()) text = named ? L"YouTube couldn't be reached through the proxy." : L"YouTube couldn't be reached: check your internet connection.";
            row->setDescription(text);
        });
}

} // namespace

void buildProxyRows(ui::Column* c, const std::function<void()>& rebuild) {
    const auto& s = Settings::get();
    const proxy::Mode mode = proxy::parseMode(s.proxyMode).value_or(proxy::Mode::System);
    settingsSubheading(c, L"Proxy");
#ifdef _WIN32
    auto* row = c->add<SettingRow>(
        L"Connect via",
        L"System: the Windows proxy setting. Off: always direct. With HTTP or SOCKS5, all of the app's connections (Spotify sign-in and listen together included) go through that server; if it can't be reached, requests fail instead of going direct. No restart needed; an open Spotify sign-in window uses the new setting once it is opened again.");
#else
    // core/Proxy_linux: the proxy environment variables, else GNOME's org.gnome.system.proxy.
    auto* row = c->add<SettingRow>(
        L"Connect via",
        L"System: environment variables such as http_proxy, else the desktop's proxy setting. Off: always direct. With HTTP or SOCKS5, all of the app's connections (Spotify sign-in and listen together included) go through that server; if it can't be reached, requests fail instead of going direct. No restart needed; an open Spotify sign-in window uses the new setting once it is opened again.");
#endif
    const std::vector<std::wstring> modes{L"System", L"Off", L"HTTP", L"SOCKS5"};   // protocol names stay
    auto* seg = row->control<Segmented>(Segmented(modes, 0).naturalWidth(), modes, static_cast<int>(mode));
    seg->onChange = [rebuild](int i) {
        static const proxy::Mode kModes[] = {proxy::Mode::System, proxy::Mode::Off, proxy::Mode::Http, proxy::Mode::Socks5};
        auto& st = Settings::get();
        const bool namedBefore = proxy::Config{proxy::parseMode(st.proxyMode).value_or(proxy::Mode::System)}.named();
        st.proxyMode = proxy::modeName(kModes[i]);
        st.markDirty();
        applySettings();
        // The server rows exist only for HTTP / SOCKS5 (and their port hint follows the kind).
        if (namedBefore || proxy::Config{kModes[i]}.named()) rebuild();
    };

    auto draft = std::make_shared<Draft>();
    if (mode == proxy::Mode::Http || mode == proxy::Mode::Socks5) {
        auto* server = c->add<SettingRow>(
            L"Server",
            L"The proxy server's name or IP address and its port. Takes effect when you leave the field, press Enter or test the connection." +
                (mode == proxy::Mode::Socks5 ? L" " + std::wstring(L"Names are resolved by the server: this computer makes no DNS lookups.")
                                             : std::wstring()));
        auto* pair = server->control<FieldPair>(320.f, 84.f, L"Server name or IP",
                                                mode == proxy::Mode::Socks5 ? L"1080" : L"8080");
        draft->host = pair->first;
        draft->port = pair->second;
        draft->host->setText(toWide(s.proxyHost));
        if (s.proxyPort > 0) draft->port->setText(std::to_wstring(s.proxyPort));

        auto* cred = c->add<SettingRow>(
            L"User name and password",
            L"If the server asks for them. The password is stored encrypted on this computer; clearing the user name deletes the password too.");
        auto* creds = cred->control<FieldPair>(320.f, 0.f, L"User name",
                                               savedPassword().empty() ? L"Password" : L"Password saved");
        draft->user = creds->first;
        draft->password = creds->second;
        draft->password->setMasked(true);
        draft->user->setText(toWide(s.proxyUser));

        settingsToggle(c, L"Bypass local addresses",
                       L"Addresses on this computer and the local network (192.168.x.x, .local names, names without a dot) connect directly, without the proxy.",
                       s.proxyBypassLocal, [](bool on) {
                           Settings::get().proxyBypassLocal = on;
                           applySettings();
                       });
    }

    auto* testRow = c->add<TestRow>(L"Connection test", L"Sends a request to YouTube with this setting.");
    draft->testRow = testRow;
    draft->test = testRow->control<ui::Button>(160.f, ui::ButtonKind::Secondary, L"Test connection", "refresh");
    draft->test->onClick = [draft] { runTest(draft); };
    if (draft->host) {
        draft->hostText = draft->host->text();
        draft->portText = draft->port->text();
        draft->userText = draft->user->text();
        const std::pair<ui::TextBox*, std::wstring Draft::*> fields[] = {
            {draft->host, &Draft::hostText}, {draft->port, &Draft::portText},
            {draft->user, &Draft::userText}, {draft->password, &Draft::passwordText}};
        // The draft lives as long as the last of these callbacks, i.e. until the page's widgets are destroyed; its
        // destructor then saves what was typed (it never touches the widgets).
        for (const auto& [box, text] : fields) {
            box->onChange = [draft, text](const std::wstring& t) {
                if (text == &Draft::passwordText) wipe((*draft).*text);
                (*draft).*text = t;
                draft->markDirty();
            };
            box->onSubmit = [draft](const std::wstring&) { draft->apply(true); };
            box->onBlur = [draft] { draft->applyIfValid(); };
        }
    }
    liveDraft() = draft;
    static const bool exitHook = [] {
        // App::persist (the app closing) saves settings.json before the pages are destroyed: a server typed and not
        // yet applied goes in now.
        ctx().persistHooks.push_back([] {
            if (auto d = liveDraft().lock()) d->saveTyped(/*later=*/true);
        });
        return true;
    }();
    (void)exitHook;
}

namespace proxysettings {

void applySaved() {
    if (!Settings::get().proxyUser.empty()) savedPassword() = readPassword();
    applySettings();
}

void installNotices() {
    proxy::setListener([](const proxy::Report& r) {
        const proxy::Problem problem = r.problem;
        Dispatcher::post([problem] {
            // One toast for a run of failures (every request fails the same way while the proxy is down).
            static int64_t lastAt = 0;
            static proxy::Problem last = proxy::Problem::None;
            const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now().time_since_epoch()).count();
            if (lastAt && now - lastAt < (problem == last ? 60'000 : 8'000)) return;
            lastAt = now;
            last = problem;
            if (!ctx().window) return;
            toast(problemText(problem), true);
        });
    });
}

void uninstallNotices() { proxy::setListener(nullptr); }

} // namespace proxysettings

} // namespace st::app
