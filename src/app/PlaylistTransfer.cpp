// Playlist import / export flows (see PlaylistTransfer.h; the file formats are app/PlaylistIO).
#include "app/PlaylistTransfer.h"

#include "app/AppContext.h"
#include "app/CatalogMatch.h"
#include "app/Downloads.h"
#include "app/DownloadSync.h"
#include "app/DroppedFiles.h"
#include "app/InternetRadio.h"
#include "app/Links.h"
#include "app/LocalLibrary.h"
#include "app/PlaylistEditing.h"
#include "app/PlaylistIO.h"
#include "app/Router.h"
#include "app/ServiceImport.h"
#include "app/SettingsWidgets.h"
#include "app/Source.h"
#include "app/SystemOpen.h"
#include "catalog/TrackKind.h"
#include "core/Http.h"
#include "core/I18n.h"
#include "core/Log.h"
#include "core/Utf.h"
#include "gfx/Theme.h"
#include "musicbrainz/MusicBrainz.h"
#include "player/Player.h"
#include "spotify/Session.h"
#include "spotify/SpotifyApi.h"
#include "ui/TextBox.h"
#include "ui/Window.h"
#include "youtube/MatchService.h"
#include "ytmusic/YtMusic.h"

#ifdef _WIN32
#include <knownfolders.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>
#else
#include "app/WinCompat_linux.h"
#include "ui/FileDialog.h"

#include <glib.h>   // g_get_user_special_dir
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <fstream>
#include <optional>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace st::app::transfer {

namespace {

using catalog::Track;
#ifdef _WIN32
using Microsoft::WRL::ComPtr;
#endif
using CT = YoutubeExplode::CancellationToken;
namespace fs = std::filesystem;
namespace pio = playlistio;

Lifetime g_life;   // work of this module dies with the app
int g_reading = 0;  // imports being read

struct ImportJob;
std::vector<std::weak_ptr<ImportJob>>& liveJobs();
void cancelJob(ImportJob& job);

// Exit: a list being read or matched stops (its worker uses the Spotify Api / MatchService App frees next; App waits
// for the pool before it does). The token of the workers that have none of their own; UI thread.
CT exitToken() {
    static YoutubeExplode::CancellationTokenSource exit;
    static const bool hooked = [] {
        ctx().persistHooks.push_back([] {
            exit.cancel();
            for (const auto& j : liveJobs())
                if (const auto job = j.lock()) cancelJob(*job);
        });
        return true;
    }();
    (void)hooked;
    return exit.token();
}

// ---- Fetching a whole list ------------------------------------------------------------------------------------------

// Worker thread: every page of a Spotify playlist / Liked Songs (a short pause between pages: rate limits).
std::vector<Track> spotifyTracks(spotify::Api* api, const std::string& uri, const CT& ct) {
    std::vector<Track> out;
    int offset = 0;
    for (int page = 0; page < 200; ++page) {   // at most 20 000 rows
        ct.throwIfCancellationRequested();
        auto p = api->playlistTracks(uri, offset, 100, ct);
        const int next = p.nextOffset >= 0 ? p.nextOffset : offset + static_cast<int>(p.items.size());
        for (auto& t : p.items) out.push_back(std::move(t));
        if (next <= offset || next >= p.total) break;
        offset = next;
        for (int i = 0; i < 5 && !ct.isCancellationRequested(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return out;
}

// Songs only: no radio stations or podcast episodes in a playlist file.
std::vector<Track> songsOnly(std::vector<Track> tracks) {
    std::erase_if(tracks, [](const Track& t) { return t.id.empty() || radio::isStationId(t.id) || catalog::isPodcastId(t.id); });
    return tracks;
}

// The export rows: each song with its local file (a download, a local / dropped file) and its matched video.
std::vector<pio::Row> rowsFor(const std::vector<Track>& tracks) {
    std::vector<pio::Row> rows;
    rows.reserve(tracks.size());
    auto* matcher = ctx().matcher;
    for (const auto& t : tracks) {
        pio::Row r;
        r.track = t;
        if (const auto* d = ctx().downloads.item(t.id); d && d->state == DlState::Done) r.filePath = d->filePath;
        if (r.filePath.empty() && t.id.rfind("local:", 0) == 0) {
            std::wstring p = LocalLibrary::get().pathFor(t.id);
            if (p.empty()) p = dropped::Store::get().pathFor(t.id);
            r.filePath = toUtf8(p);
        }
        if (matcher && t.id.rfind("local:", 0) != 0)
            if (const auto m = matcher->cachedMatch(t.id)) r.videoId = m->videoId;
        rows.push_back(std::move(r));
    }
    return rows;
}

// A file name from a list name: no characters Windows refuses, not empty.
std::wstring safeFileName(const std::string& name) {
    std::wstring w = toWide(name);
    for (auto& c : w)
        if (c < 32 || wcschr(L"<>:\"/\\|?*", c)) c = L'_';
    while (!w.empty() && (w.back() == L' ' || w.back() == L'.')) w.pop_back();
    if (w.empty()) w = L"Playlist";
    if (w.size() > 120) w.resize(120);
    return w;
}

// Save dialog owned by the main window: the file and the format (the type picked; a typed extension of another
// known format wins). Modal: call it posted, outside a widget event.
bool askSaveFile(const std::string& name, fs::path& file, pio::Format& format) {
#ifndef _WIN32
    // Linux: the format is the chosen name's extension; the one picked last time is offered first (and added to a name
    // without one); the first time it starts in Music.
    static constexpr pio::Format kFormats[] = {pio::Format::M3U, pio::Format::CSV, pio::Format::XSPF, pio::Format::JSON};
    static pio::Format last = pio::Format::M3U;
    static fs::path lastFolder;
    const std::wstring names[] = {L"M3U8 playlist (VLC, foobar2000, Winamp…)", L"CSV table (Excel)",
                                  L"XSPF playlist", L"AeroTube list (JSON)"};
    ui::filedialog::Options o;
    o.title = L"Export playlist";
    o.acceptLabel = L"Export";
    o.fileName = safeFileName(name);
    for (int pass = 0; pass < 2; ++pass)
        for (size_t i = 0; i < 4; ++i)
            if ((kFormats[i] == last) == (pass == 0))
                o.filters.push_back({names[i], {L"*" + toWide(pio::extension(kFormats[i]))}});
    o.defaultExtension = toWide(pio::extension(last)).substr(1);
    if (!lastFolder.empty()) o.folder = lastFolder;
    else if (const char* music = g_get_user_special_dir(G_USER_DIRECTORY_MUSIC)) o.folder = music;
    file = ui::filedialog::save(ctx().window, o);
    if (file.empty()) return false;
    lastFolder = file.parent_path();
    format = last;
    if (const auto byExt = pio::formatFromPath(file)) format = *byExt;
    else file += toWide(pio::extension(format));
    last = format;
    return true;
#else
    static UINT lastType = 1;   // M3U8 first, then whatever was picked last time
    ComPtr<IFileSaveDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return false;
    const std::wstring m3u = L"M3U8 playlist (VLC, foobar2000, Winamp…)", csv = L"CSV table (Excel)",
                       xspf = L"XSPF playlist", json = L"AeroTube list (JSON)";
    const COMDLG_FILTERSPEC types[] = {{m3u.c_str(), L"*.m3u8"}, {csv.c_str(), L"*.csv"}, {xspf.c_str(), L"*.xspf"},
                                       {json.c_str(), L"*.json"}};
    dlg->SetFileTypes(4, types);
    dlg->SetFileTypeIndex(lastType);
    dlg->SetDefaultExtension(L"m3u8");
    dlg->SetFileName(safeFileName(name).c_str());
    dlg->SetTitle(L"Export playlist");
    dlg->SetOkButtonLabel(L"Export");
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_OVERWRITEPROMPT | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    ComPtr<IShellItem> music;   // first time: Music (later Windows remembers the last folder)
    if (SUCCEEDED(SHGetKnownFolderItem(FOLDERID_Music, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&music))))
        dlg->SetDefaultFolder(music.Get());
    if (dlg->Show(ctx().window ? ctx().window->hwnd() : nullptr) != S_OK) return false;
    UINT type = 1;
    dlg->GetFileTypeIndex(&type);
    ComPtr<IShellItem> item;
    PWSTR path = nullptr;
    if (FAILED(dlg->GetResult(&item)) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) || !path) return false;
    file = path;
    CoTaskMemFree(path);
    static constexpr pio::Format kFormats[] = {pio::Format::M3U, pio::Format::CSV, pio::Format::XSPF, pio::Format::JSON};
    format = kFormats[std::clamp<UINT>(type, 1, 4) - 1];
    if (const auto byExt = pio::formatFromPath(file)) format = *byExt;
    else file += toWide(pio::extension(format));
    lastType = std::clamp<UINT>(type, 1, 4);
    return true;
#endif
}

void showFileToast(const std::wstring& message, const fs::path& file) {
    ui::Toasts::show(ctx().window, message, ui::ToastKind::Success, L"Show file", [file] {
        sysopen::reveal(file.wstring());
    });
}

// UI thread: the rows are ready -> the save dialog -> written on a worker.
void saveRows(std::string name, std::vector<Track> tracks) {
    tracks = songsOnly(std::move(tracks));
    if (tracks.empty()) {
        toast(L"No songs to export");
        return;
    }
    auto rows = std::make_shared<std::vector<pio::Row>>(rowsFor(tracks));
    Dispatcher::post([name, rows] {
        fs::path file;
        pio::Format format = pio::Format::M3U;
        if (!askSaveFile(name, file, format)) return;
        async(
            Priority::High, g_life.ref(),
            [name, rows, file, format] {
                const std::string text = pio::write(format, name, *rows);
                std::ofstream out(file, std::ios::binary | std::ios::trunc);
                out.write(text.data(), static_cast<std::streamsize>(text.size()));
                if (!out) throw std::runtime_error("write failed");
                return rows->size();
            },
            [file](Result<size_t> r) {
                if (!r) {
                    ST_LOG_WARN("transfer", "export to {} failed: {}", toUtf8(file.wstring()), r.errorMessage());
                    toast(L"Couldn't export the list", true);
                    return;
                }
                ST_LOG_INFO("transfer", "exported {} song(s) to {}", *r, toUtf8(file.wstring()));
                showFileToast(i18n::plural(L"{} song exported", L"{} songs exported", static_cast<long long>(*r)), file);
            });
    });
}

// ---- Import ---------------------------------------------------------------------------------------------------------

// A Deezer / Apple Music / TIDAL list matched to the active catalog (importService): what the preview reports.
struct ServiceInfo {
    links::Service service = links::Service::None;
    std::wstring label;                 // "Deezer çalma listesi"
    std::wstring catalog;               // the catalog the songs were looked up in
    std::vector<char> found;            // parallel to Prepared::tracks: the catalog has the song
    int foundCount = 0, byIsrc = 0, skipped = 0, expected = 0;
    bool partial = false, interrupted = false;
    std::string description;            // the list's own, plain text
    std::vector<uint8_t> coverJpeg;     // its cover as the local playlist's (square, small), empty = none
};

struct Prepared {
    std::string name;
    std::vector<Track> tracks;
    std::vector<pio::Problem> unresolved;
    std::vector<local::Entry> localEntries;   // read local files, remembered so they keep playing
    std::optional<ServiceInfo> service;
};

std::string lowerPath(const std::wstring& p) {
    std::wstring w = fs::path(p).lexically_normal().wstring();
    w = toLowerSimple(w);
    return toUtf8(w);
}

// A YouTube video as a song (title / artist from the video, its 16:9 thumbnails, exactly that video as the source).
Track videoTrack(const std::string& videoId, const std::string& title, const std::string& channel, int durationMs) {
    const auto song = links::videoSong(title, channel);
    Track t;
    t.id = "yt:" + videoId;
    t.videoId = videoId;
    t.name = song.title.empty() ? title : song.title;
    if (!song.artist.empty()) t.artists.push_back({"", song.artist});
    t.durationMs = durationMs;
    t.album.images.push_back({"https://i.ytimg.com/vi/" + videoId + "/mqdefault.jpg", 320, 180});
    return t;
}

// Worker thread: local files read, id-only songs named (Spotify / YouTube / MusicBrainz, at most kMaxLookups).
Prepared prepare(pio::Parsed parsed, spotify::Api* api, youtube::MatchService* matcher, const CT& ct) {
    Prepared out;
    out.name = parsed.name;
    out.unresolved = std::move(parsed.unresolved);
    // Local files: read once each through the local library's reader (tags, embedded covers).
    std::vector<std::wstring> paths;
    std::unordered_set<std::string> seen;
    for (const auto& e : parsed.entries)
        if (!e.localPath.empty() && seen.insert(lowerPath(toWide(e.localPath))).second) paths.push_back(toWide(e.localPath));
    std::unordered_map<std::string, const local::Entry*> byPath;
    dropped::Collected collected;
    if (!paths.empty()) {
        collected = dropped::collect(paths, dropped::Store::coverDir(), 20'000);
        for (const auto& le : collected.entries) byPath[lowerPath(le.path)] = &le;
    }
    int lookups = 0;
    for (auto& e : parsed.entries) {
        ct.throwIfCancellationRequested();
        if (!e.localPath.empty()) {
            if (const auto it = byPath.find(lowerPath(toWide(e.localPath))); it != byPath.end()) {
                Track t = local::toTrack(*it->second);
                t.addedAt = e.track.addedAt;
                out.tracks.push_back(std::move(t));
                continue;
            }
            // The file is gone (or unreadable): a song the list names ("Artist - Title") is still matched on YouTube.
            if (!e.track.artists.empty() && !e.track.name.empty()) {
                Track t = e.track;
                t.id = pio::importId(t.name, t.artists[0].name);
                out.tracks.push_back(std::move(t));
            } else {
                out.unresolved.push_back({e.line, e.localPath});
            }
            continue;
        }
        Track& t = e.track;
        if (!t.name.empty()) {
            out.tracks.push_back(std::move(t));
            continue;
        }
        // Only an id: ask its service for the title (a few hundred at most; the rest are reported).
        bool named = false;
        if (lookups < kMaxLookups) {
            ++lookups;
            try {
                if (t.id.rfind("spotify:track:", 0) == 0 && api) {
                    Track full = api->track(t.id, ct);
                    full.addedAt = t.addedAt;
                    t = std::move(full);
                    std::this_thread::sleep_for(std::chrono::milliseconds(120));
                } else if (t.id.rfind("yt:", 0) == 0 && matcher) {
                    const auto v = matcher->client().videos().get(t.videoId, ct);
                    t = videoTrack(t.videoId, v.title(), v.author().channelTitle(),
                                   v.duration() ? static_cast<int>(v.duration()->count()) : 0);
                } else if (links::isMbid(t.id)) {
                    Track full = mb::recording(t.id, ct);
                    full.addedAt = t.addedAt;
                    t = std::move(full);
                }
                named = !t.name.empty();
            } catch (const std::exception& ex) {
                ST_LOG_WARN("transfer", "{}: not found ({})", t.id, ex.what());
            }
        }
        if (named) out.tracks.push_back(std::move(t));
        else out.unresolved.push_back({e.line, t.id});
    }
    out.localEntries = std::move(collected.entries);
    return out;
}

// Adds the songs to the new Spotify playlist 100 at a time (the first batch went with the creation).
void addSpotifyBatches(std::string uri, std::shared_ptr<std::vector<std::string>> uris, size_t from, int added) {
    auto* sess = ctx().session;
    if (!sess || from >= uris->size()) {
        toast(i18n::plural(L"Also created on Spotify: {} song", L"Also created on Spotify: {} songs", added));
        return;
    }
    const size_t to = std::min(uris->size(), from + 100);
    std::vector<std::string> batch(uris->begin() + static_cast<std::ptrdiff_t>(from), uris->begin() + static_cast<std::ptrdiff_t>(to));
    const int n = static_cast<int>(batch.size());
    sess->addToPlaylist(uri, std::move(batch), [uri, uris, to, added, n](bool ok) {
        if (!ok) {
            toast(i18n::plural(L"Only {} song could be added to the Spotify playlist", L"Only {} songs could be added to the Spotify playlist", added), true);
            return;
        }
        addSpotifyBatches(uri, uris, to, added + n);
    });
}

void createOnSpotify(const std::string& name, const std::vector<Track>& tracks) {
    auto* sess = ctx().session;
    if (!sess || !sess->loggedIn()) return;
    auto uris = std::make_shared<std::vector<std::string>>();
    std::unordered_set<std::string> seen;
    for (const auto& t : tracks)
        if (t.id.rfind("spotify:track:", 0) == 0 && seen.insert(t.id).second) uris->push_back(t.id);
    if (uris->empty()) return;
    std::vector<std::string> first(uris->begin(), uris->begin() + static_cast<std::ptrdiff_t>(std::min<size_t>(100, uris->size())));
    const size_t firstCount = first.size();
    sess->createPlaylist(name, std::move(first), [uris, firstCount](const std::string& uri, int added) {
        if (uri.empty()) {
            toast(L"Couldn't create the Spotify playlist", true);
            return;
        }
        addSpotifyBatches(uri, uris, firstCount, added);
    });
}

// The preview: name, what was found, the rows that name no song, and "Spotify'da da oluştur" (logged in, when some
// songs have Spotify ids). "İçe aktar" creates the local playlist and opens it.
void showPreview(std::shared_ptr<Prepared> prep, std::wstring source) {
    auto& tracks = prep->tracks;
    if (tracks.empty()) {
        toast(prep->unresolved.empty() ? L"No songs found in the list"
                                       : i18n::plural(L"No songs found in the list; {} row couldn't be read", L"No songs found in the list; {} rows couldn't be read",
                                                      static_cast<long long>(prep->unresolved.size())),
              true);
        return;
    }
    auto* d = ui::Dialog::open(ctx().window, L"Import playlist", source, 560);
    if (!d) return;
    auto* body = d->body();
    auto* nameBox = body->add<ui::TextBox>(ui::TextBox::Look::Field, L"Playlist name");
    nameBox->setText(toWide(prep->name.empty() ? toUtf8(L"Imported playlist") : prep->name));
    int spotifyCount = 0, localCount = 0, ytCount = 0;
    for (size_t i = 0; i < tracks.size(); ++i) {
        const auto& t = tracks[i];
        if (prep->service && !prep->service->found[i]) continue;   // songs known by name only: counted below
        if (t.id.rfind("spotify:track:", 0) == 0) ++spotifyCount;
        else if (t.id.rfind("local:", 0) == 0) ++localCount;
        else if (t.id.rfind("yt:", 0) == 0) ++ytCount;
    }
    constexpr size_t kShown = 6;
    ui::Toggle* keepMissing = nullptr;
    if (const auto& svcInfo = prep->service) {
        // "<n> songs · YouTube Music: <m> matched (<k> exactly by ISRC) · <x> not found", then the songs not found.
        const int missing = static_cast<int>(tracks.size()) - svcInfo->foundCount;
        std::wstring summary = i18n::plural(L"{} song read", L"{} songs read", static_cast<long long>(tracks.size())) + L" · " +
                               i18n::format(L"{}: {} matched", {svcInfo->catalog, std::to_wstring(svcInfo->foundCount)});
        if (svcInfo->byIsrc > 0) summary += L" (" + i18n::plural(L"{} exactly by ISRC", L"{} exactly by ISRC", svcInfo->byIsrc) + L")";
        if (missing > 0) summary += L" · " + i18n::plural(L"{} not found", L"{} not found", missing);
        auto* sum = body->add<ui::Label>(summary, gfx::type::secondary, ui::Tone::Secondary);
        sum->setWrap(true);
        std::vector<std::wstring> notes;
        if (svcInfo->partial)
            notes.push_back(i18n::format(L"{} only gave the first {} songs of this list; it may be longer.",
                                         {svc::serviceName(svcInfo->service), std::to_wstring(tracks.size())}));
        if (svcInfo->skipped > 0)
            notes.push_back(i18n::plural(L"{} item skipped: a video or a song the service no longer has.", L"{} items skipped: videos or songs the service no longer has.", svcInfo->skipped));
        if (svcInfo->interrupted)
            notes.push_back(L"Matching stopped halfway because of connection problems; the remaining songs are added by name.");
        for (const auto& n : notes) body->add<ui::Label>(n, gfx::type::caption, ui::Tone::Tertiary)->setWrap(true, 3);
        size_t shown = 0;
        for (size_t i = 0; i < tracks.size() && shown < kShown; ++i) {
            if (svcInfo->found[i]) continue;
            ++shown;
            const auto& t = tracks[i];
            const std::string line = t.artistLine().empty() ? t.name : t.artistLine() + " \xE2\x80\x94 " + t.name;
            body->add<ui::Label>(std::to_wstring(i + 1) + L". " + toWide(line), gfx::type::caption, ui::Tone::Tertiary)->setWrap(true, 2);
        }
        if (missing > static_cast<int>(kShown))
            body->add<ui::Label>(i18n::plural(L"and {} more song", L"and {} more songs", missing - static_cast<long long>(kShown)), gfx::type::caption,
                                 ui::Tone::Tertiary);
        if (missing > 0) {
            auto* row = body->add<SettingRow>(L"Add the ones not found too",
                                              L"They are added by name and looked up on YouTube by name when played.");
            keepMissing = row->control<ui::Toggle>(40.f);
            keepMissing->setOn(true, false);
        }
    } else {
        std::wstring summary = i18n::plural(L"{} song found", L"{} songs found", static_cast<long long>(tracks.size()));
        if (localCount > 0) summary += L" · " + i18n::plural(L"{} local file", L"{} local files", localCount);
        if (ytCount > 0) summary += L" · " + i18n::plural(L"{} YouTube video", L"{} YouTube videos", ytCount);
        if (!prep->unresolved.empty())
            summary += L" · " + i18n::plural(L"{} row couldn't be read", L"{} rows couldn't be read", static_cast<long long>(prep->unresolved.size()));
        auto* sum = body->add<ui::Label>(summary, gfx::type::secondary, ui::Tone::Secondary);
        sum->setWrap(true);
        for (size_t i = 0; i < prep->unresolved.size() && i < kShown; ++i) {
            const auto& u = prep->unresolved[i];
            auto* l = body->add<ui::Label>(i18n::format(L"Row {}: {}", {std::to_wstring(u.line), toWide(u.text)}),
                                           gfx::type::caption, ui::Tone::Tertiary);
            l->setWrap(true, 2);
        }
        if (prep->unresolved.size() > kShown)
            body->add<ui::Label>(i18n::plural(L"and {} more row", L"and {} more rows", static_cast<long long>(prep->unresolved.size() - kShown)),
                                 gfx::type::caption, ui::Tone::Tertiary);
    }
    ui::Toggle* spotify = nullptr;
    if (source::loggedIn() && spotifyCount > 0) {
        auto* row = body->add<SettingRow>(L"Also create it on Spotify",
                                          i18n::plural(L"A playlist with {} Spotify song is also created in your account.", L"A playlist with {} Spotify songs is also created in your account.",
                                                       spotifyCount));
        spotify = row->control<ui::Toggle>(40.f);
    }
    d->addButton(L"Cancel", ui::ButtonKind::Ghost, {});
    d->addButton(L"Import", ui::ButtonKind::Primary, [prep, nameBox, spotify, keepMissing] {
        std::wstring name = nameBox->text();
        if (name.empty()) name = L"Imported playlist";
        if (!prep->localEntries.empty()) dropped::Store::get().remember(prep->localEntries);   // they keep playing
        std::vector<Track> songs = prep->tracks;
        if (prep->service && keepMissing && !keepMissing->on()) {
            songs.clear();
            for (size_t i = 0; i < prep->tracks.size(); ++i)
                if (prep->service->found[i]) songs.push_back(prep->tracks[i]);
        }
        auto& lib = ctx().library;
        const std::string id = lib.createPlaylist(name);
        const int added = lib.addToPlaylist(id, songs);
        if (prep->service) {
            if (!prep->service->description.empty()) lib.setPlaylistDescription(id, toWide(prep->service->description));
            if (!prep->service->coverJpeg.empty()) lib.setPlaylistCover(id, &prep->service->coverJpeg);
        }
        ST_LOG_INFO("transfer", "imported {} song(s) into {}", added, id);
        if (spotify && spotify->on()) createOnSpotify(toUtf8(name), songs);
        toast(i18n::plural(L"{} song imported", L"{} songs imported", added));
        const std::string open = id;
        Dispatcher::post([open] { ctx().router->navigate({RouteKind::Playlist, open}); });
    });
    nameBox->focus();
    nameBox->selectAll();
}

void runImport(std::function<pio::Parsed(const CT&)> read, std::wstring source) {
    spotify::Api* api = source::activeApi();
    auto* matcher = ctx().matcher;
    ++g_reading;
    // Most files read at once; a long list (or a YouTube playlist) says so when it isn't done within a second.
    SetTimer(nullptr, 0, 1000, [](HWND, UINT, UINT_PTR id, DWORD) {
        KillTimer(nullptr, id);
        if (g_reading > 0) toast(L"Reading the list…");
    });
    async(
        Priority::High, g_life.ref(),
        [read = std::move(read), api, matcher, ct = exitToken()] {
            return std::make_shared<Prepared>(prepare(read(ct), api, matcher, ct));
        },
        [source](Result<std::shared_ptr<Prepared>> r) {
            --g_reading;
            if (!r) {
                ST_LOG_WARN("transfer", "import failed: {}", r.errorMessage());
                toast(L"Couldn't read the list", true);
                return;
            }
            showPreview(*r, source);
        });
}

void pickImportFile() {
#ifndef _WIN32
    ui::filedialog::Options o;
    o.title = L"Import a playlist";
    o.acceptLabel = L"Import";
    o.filters = {{L"Playlists (M3U, CSV, XSPF, JSON)", {L"*.m3u", L"*.m3u8", L"*.csv", L"*.tsv", L"*.xspf", L"*.json", L"*.txt"}},
                 {L"All files", {L"*"}}};
    const auto files = ui::filedialog::open(ctx().window, o);
    if (files.empty()) return;
    const std::wstring file = files[0].wstring();
#else
    ComPtr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return;
    FILEOPENDIALOGOPTIONS opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST);
    const std::wstring lists = L"Playlists (M3U, CSV, XSPF, JSON)", all = L"All files";
    const COMDLG_FILTERSPEC types[] = {{lists.c_str(), L"*.m3u;*.m3u8;*.csv;*.tsv;*.xspf;*.json;*.txt"}, {all.c_str(), L"*.*"}};
    dlg->SetFileTypes(2, types);
    dlg->SetTitle(L"Import a playlist");
    dlg->SetOkButtonLabel(L"Import");
    if (dlg->Show(ctx().window ? ctx().window->hwnd() : nullptr) != S_OK) return;
    ComPtr<IShellItem> item;
    PWSTR path = nullptr;
    if (FAILED(dlg->GetResult(&item)) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) || !path) return;
    const std::wstring file = path;
    CoTaskMemFree(path);
#endif
    importFile(file);
}

// ---- Deezer / Apple Music / TIDAL -------------------------------------------------------------------------------------

catmatch::Catalog activeCatalog() {
    switch (source::active()) {
    case source::Catalog::Spotify: return catmatch::Catalog::Spotify;
    case source::Catalog::YouTubeMusic: return catmatch::Catalog::YouTubeMusic;
    case source::Catalog::MusicBrainz: break;
    }
    return catmatch::Catalog::MusicBrainz;
}

std::wstring kindLabel(links::Service s, svc::Kind k) {
    const std::wstring name = svc::serviceName(s);
    switch (k) {
    case svc::Kind::Playlist: return i18n::format(L"{} playlist", {name});
    case svc::Kind::Album: return i18n::format(L"{} album", {name});
    case svc::Kind::Track: return i18n::format(L"{} song", {name});
    }
    return name;
}

// Why a list could not be read, for a toast.
std::wstring errorText(const std::exception_ptr& error, links::Service s, svc::Kind k) {
    const std::wstring name = svc::serviceName(s);
    try {
        std::rethrow_exception(error);
    } catch (const svc::Error& e) {
        switch (e.code) {
        case svc::Error::NotFound:
            return k == svc::Kind::Playlist ? L"This playlist couldn't be opened: it may be private, deleted or unavailable in this country."
                                            : L"This album or song wasn't found: it may have been removed or be unavailable in this country.";
        case svc::Error::Private: return L"This list is private: it can't be read unless its owner makes it public.";
        case svc::Error::Unavailable: return L"This list isn't available in this country.";
        case svc::Error::Blocked:
            return i18n::format(L"{} isn't allowing reading without an account right now. Try again in a while.", {name});
        case svc::Error::Network: return i18n::format(L"{} isn't responding. Check your connection.", {name});
        case svc::Error::Format: break;
        }
    } catch (...) {
    }
    return i18n::format(L"{}'s answer couldn't be read.", {name});
}

// A running service import, shared by the worker and the progress dialog.
struct ImportJob {
    YoutubeExplode::CancellationTokenSource cts;
    links::Service service = links::Service::None;
    svc::Kind kind = svc::Kind::Playlist;
    std::wstring catalog;
    std::atomic<int> phase{0};   // 0 reading the service, 1 matching in the catalog
    std::atomic<int> read{0}, expected{0}, total{0};
    std::atomic<bool> finished{false};
    catmatch::Counters counters;
    ui::Dialog* dialog = nullptr;   // UI thread; null once it closed
    bool cancelled = false;         // UI thread: "Vazgeç" / Escape
};

std::vector<std::weak_ptr<ImportJob>>& liveJobs() {
    static std::vector<std::weak_ptr<ImportJob>> jobs;
    return jobs;
}
void cancelJob(ImportJob& job) {
    job.cancelled = true;
    job.cts.cancel();
}

// The progress dialog's content: the step, songs done / all and a 2 px progress line (Stats' import banner's look);
// it repaints itself ~7 times a second until the job is done.
class ImportProgressView : public ui::Widget {
public:
    explicit ImportProgressView(std::shared_ptr<ImportJob> job)
        : job_(std::move(job)), text_({}, gfx::type::body), count_({}, gfx::type::monoMeta), detail_({}, gfx::type::caption) {
        hitTestVisible = false;
    }
    // Gone with its dialog: after a close (the job is done or was cancelled then) or when the app quits with the import
    // still running, which must not keep the process alive until the matching ends.
    ~ImportProgressView() override {
        job_->dialog = nullptr;
        if (!job_->finished) {
            job_->cancelled = true;
            job_->cts.cancel();
        }
    }
    float preferredHeight(float) override { return 58; }
    void paint(gfx::Canvas& c) override {
        const gfx::Rect r = rect();
        const auto& col = gfx::colors();
        const auto& j = *job_;
        std::wstring title, count, detail;
        float f = 0;
        if (j.phase == 0) {
            title = i18n::format(L"Reading {}…", {svc::serviceName(j.service)});
            const int n = j.read, e = j.expected;
            count = e > 0 ? std::to_wstring(n) + L" / " + std::to_wstring(e) : n > 0 ? std::to_wstring(n) : std::wstring{};
            f = e > 0 ? std::min(1.f, static_cast<float>(n) / static_cast<float>(e)) : 0.f;
            detail = L"The songs are read with their names and ISRC codes.";
        } else {
            title = i18n::format(L"Matching in the {} catalog…", {j.catalog});
            const int done = j.counters.done, total = std::max(1, j.total.load());
            count = std::to_wstring(std::min(done, total)) + L" / " + std::to_wstring(total);
            f = std::min(1.f, static_cast<float>(done) / static_cast<float>(total));
            detail = i18n::plural(L"{} song matched", L"{} songs matched", j.counters.found.load());
            if (j.counters.byIsrc > 0) detail += L" · " + i18n::plural(L"{} exactly by ISRC", L"{} exactly by ISRC", j.counters.byIsrc.load());
        }
        text_.setText(title);
        count_.setText(count);
        detail_.setText(detail);
        const float cw = std::ceil(count_.measure().w);
        c.text(text_, {r.x, r.y, std::max(0.f, r.w - cw - 16), 22}, col.fgPrimary, gfx::VAlign::Center);
        c.text(count_, {r.right() - cw, r.y, cw, 22}, col.fgTertiary, gfx::VAlign::Center);
        c.text(detail_, {r.x, r.y + 24, r.w, 18}, col.fgSecondary, gfx::VAlign::Center);
        const gfx::Rect track{r.x, r.bottom() - 4, r.w, 2};
        c.fillRect(track, col.hairSubtle);
        c.fillRect({track.x, track.y, std::round(track.w * f), track.h}, gfx::accent().base);
        if (!j.finished)
            if (auto* w = window()) w->invalidateAfter(150);
    }

private:
    std::shared_ptr<ImportJob> job_;
    gfx::Text text_, count_, detail_;
};

// Reads the list (unless `preRead` has it), matches its songs in the active catalog behind a progress dialog with
// "Vazgeç", fetches its cover, then shows the preview.
void importService(const svc::Ref& ref, std::shared_ptr<svc::List> preRead) {
    auto job = std::make_shared<ImportJob>();
    (void)exitToken();   // the exit hook cancels live jobs too
    std::erase_if(liveJobs(), [](const auto& j) { return j.expired(); });
    liveJobs().push_back(job);
    job->service = ref.service;
    job->kind = ref.kind;
    const catmatch::Catalog catalog = activeCatalog();
    job->catalog = catmatch::catalogName(catalog);
    spotify::Api* api = catalog == catmatch::Catalog::Spotify ? source::activeApi() : nullptr;
    if (preRead) job->read = job->expected = static_cast<int>(preRead->songs.size());
    const std::wstring label = kindLabel(ref.service, ref.kind);
    auto* d = ui::Dialog::open(ctx().window, L"Importing playlist", label, 520);
    if (!d) return;
    job->dialog = d;
    d->body()->add<ImportProgressView>(job);
    d->addButton(L"Cancel", ui::ButtonKind::Ghost, {});
    d->onClosed = [job] {
        job->dialog = nullptr;
        if (!job->finished) {
            job->cancelled = true;
            job->cts.cancel();
            ST_LOG_INFO("transfer", "service import cancelled");
        }
    };
    async(
        Priority::High, g_life.ref(),
        [job, ref, preRead, catalog, api, label] {
            const CT ct = job->cts.token();
            svc::List list = preRead ? *preRead
                                     : svc::read(ref, svc::liveFetch(), [job](int r, int e) {
                                           job->read = r;
                                           job->expected = e;
                                       }, ct);
            job->total = static_cast<int>(list.songs.size());
            job->phase = 1;
            bool interrupted = false;
            auto results = catmatch::matchAll(list.songs, catalog, api, job->counters, ct, &interrupted);
            auto prep = std::make_shared<Prepared>();
            prep->name = list.title;
            ServiceInfo info;
            info.service = ref.service;
            info.label = label;
            info.catalog = catmatch::catalogName(catalog);
            info.foundCount = job->counters.found;
            info.byIsrc = job->counters.byIsrc;
            info.skipped = list.skipped;
            info.expected = list.expected;
            info.partial = list.partial;
            info.interrupted = interrupted;
            info.description = list.description;
            for (auto& r : results) {
                info.found.push_back(r.found ? 1 : 0);
                prep->tracks.push_back(std::move(r.track));
            }
            // The list's cover as the local playlist's (best effort; an album's cover is its songs' anyway).
            if (!list.coverUrl.empty() && ref.kind == svc::Kind::Playlist) {
                try {
                    const auto resp = http::get(list.coverUrl, {}, ct);
                    if (resp.isSuccessStatusCode() && !resp.body.empty())
                        info.coverJpeg = pledit::squareJpeg(reinterpret_cast<const uint8_t*>(resp.body.data()), resp.body.size()).jpeg;
                } catch (const std::exception& e) {
                    if (ct.isCancellationRequested()) throw;
                    ST_LOG_WARN("transfer", "cover of {} not fetched: {}", list.title, e.what());
                }
            }
            prep->service = std::move(info);
            return prep;
        },
        [job, label](Result<std::shared_ptr<Prepared>> r) {
            job->finished = true;
            if (job->dialog) job->dialog->close();
            if (job->cancelled) return;
            if (!r) {
                ST_LOG_WARN("transfer", "service import failed: {}", r.errorMessage());
                toast(errorText(r.error(), job->service, job->kind), true);
                return;
            }
            showPreview(*r, label);
        });
}

// A song link: its match in the active catalog plays (else the song by name: MatchService finds its video).
void playServiceTrack(const svc::Ref& ref) {
    const catmatch::Catalog catalog = activeCatalog();
    spotify::Api* api = catalog == catmatch::Catalog::Spotify ? source::activeApi() : nullptr;
    toast(L"Opening link…");
    async(
        Priority::High, g_life.ref(),
        [ref, catalog, api, ct = exitToken()] {
            const svc::List l = svc::read(ref, svc::liveFetch(), {}, ct);
            catmatch::Counters c;
            auto results = catmatch::matchAll(l.songs, catalog, api, c, ct);
            if (results.empty()) throw svc::Error(svc::Error::NotFound, "no song");
            return results.front();
        },
        [ref](Result<catmatch::Result> r) {
            if (!r) {
                ST_LOG_WARN("transfer", "service song not opened: {}", r.errorMessage());
                toast(errorText(r.error(), ref.service, ref.kind), true);
                return;
            }
            ST_LOG_INFO("transfer", "service song -> {} ({})", r->track.id, r->found ? "catalog" : "by name");
            if (auto* p = ctx().player) p->playContext({r->track}, 0, {"link", kindLabel(ref.service, ref.kind)});
        });
}

// An album link: the active catalog's album opens when it has it; otherwise its songs are imported like a playlist.
// `importAlways`: the import dialog asked for it (no album page).
void openServiceAlbum(const svc::Ref& ref, bool importAlways) {
    if (importAlways) return importService(ref, nullptr);
    const catmatch::Catalog catalog = activeCatalog();
    spotify::Api* api = catalog == catmatch::Catalog::Spotify ? source::activeApi() : nullptr;
    toast(L"Opening link…");
    struct Out {
        std::shared_ptr<svc::List> album;
        std::string catalogId;
    };
    async(
        Priority::High, g_life.ref(),
        [ref, catalog, api, ct = exitToken()] {
            Out o;
            o.album = std::make_shared<svc::List>(svc::read(ref, svc::liveFetch(), {}, ct));
            try {
                o.catalogId = catmatch::findAlbum(*o.album, catalog, api, ct);
            } catch (const std::exception& e) {
                ST_LOG_WARN("transfer", "album lookup failed: {}", e.what());
            }
            return o;
        },
        [ref](Result<Out> r) {
            if (!r) {
                ST_LOG_WARN("transfer", "service album not opened: {}", r.errorMessage());
                toast(errorText(r.error(), ref.service, ref.kind), true);
                return;
            }
            ST_LOG_INFO("transfer", "service album '{}' -> {}", r->album->title, r->catalogId.empty() ? "(import)" : r->catalogId);
            if (!r->catalogId.empty() && ctx().router) ctx().router->navigate({RouteKind::Album, r->catalogId});
            else importService(ref, r->album);
        });
}

void openServiceRef(const svc::Ref& ref, bool fromImportDialog) {
    switch (ref.kind) {
    case svc::Kind::Playlist: return importService(ref, nullptr);
    case svc::Kind::Album: return openServiceAlbum(ref, fromImportDialog);
    case svc::Kind::Track: return playServiceTrack(ref);
    }
}

void openServiceLinkImpl(const links::Link& link, bool fromImportDialog) {
    if (link.kind == links::Kind::ServiceShortLink) {
        toast(L"Opening link…");
        const std::string url = link.id;
        async(Priority::High, g_life.ref(), [url] { return svc::resolveShortLink(url, svc::liveFetch()); },
              [fromImportDialog](Result<std::optional<svc::Ref>> r) {
                  if (!r || !*r) {
                      ST_LOG_WARN("transfer", "short link not resolved: {}", r ? "no list" : r.errorMessage());
                      toast(L"This Deezer link has expired or doesn't lead to a playlist, album or song.", true);
                      return;
                  }
                  openServiceRef(**r, fromImportDialog);
              });
        return;
    }
    if (const auto ref = svc::ref(link)) openServiceRef(*ref, fromImportDialog);
}

} // namespace

// ---- Public API -----------------------------------------------------------------------------------------------------

void listTracks(What what, const std::string& id, const std::string& name,
                std::function<void(const std::string& name, std::vector<Track> tracks)> use) {
    auto& lib = ctx().library;
    switch (what) {
    case What::Queue: {
        std::vector<Track> tracks;
        if (auto* p = ctx().player)
            for (const int i : p->order()) tracks.push_back(p->items()[static_cast<size_t>(i)]);
        return use(name.empty() ? toUtf8(L"Queue") : name, std::move(tracks));
    }
    case What::Liked:
        if (id != sync::kSpotifyLikedId && (id == sync::kLocalLikedId || !source::loggedIn()))
            return use(name, lib.liked());
        break;
    case What::Playlist:
        if (id.rfind("spotify:", 0) != 0 && !source::isYtmId(id)) {
            const auto* tracks = lib.playlistTracks(id);
            return use(name, tracks ? *tracks : std::vector<Track>{});
        }
        break;
    case What::Album: break;
    }
    // Spotify / YouTube Music lists and albums: fetched in full on a worker.
    spotify::Api* api = source::activeApi();
    const bool ytmList = what == What::Playlist && source::isYtmId(id);
    const bool publicSpotify = (what == What::Playlist || what == What::Album) && source::isSpotifyId(id);
    if (what != What::Album && !ytmList && !publicSpotify && !api) {
        toast(L"You're not connected to Spotify", true);
        return;
    }
    const std::string uri = what == What::Liked ? std::string(spotify::Api::kLikedSongsUri) : id;
    toast(L"Preparing the list…");
    async(
        Priority::High, g_life.ref(),
        [api, uri, what, ytmList, ct = exitToken()] {
            if (ytmList) return ytm::playlistTracks(uri, 5000, ct);
            if (what == What::Album) {
                auto album = source::album(api, uri, ct);
                for (auto& t : album.tracks)
                    if (t.album.name.empty()) t.album = {album.id, album.name, album.images};
                return album.tracks;
            }
            return spotifyTracks(source::publicSpotifyApi(api, ct), uri, ct);
        },
        [name, use = std::move(use)](Result<std::vector<Track>> r) {
            if (!r) {
                ST_LOG_WARN("transfer", "export listing failed: {}", r.errorMessage());
                toast(L"Couldn't get the list", true);
                return;
            }
            use(name, std::move(*r));
        });
}

void exportList(What what, const std::string& id, const std::string& name) {
    listTracks(what, id, name, [](const std::string& n, std::vector<Track> tracks) { saveRows(n, std::move(tracks)); });
}

ui::MenuItem exportMenuItem(What what, const std::string& id, const std::string& name) {
    return {L"Export…", "share", L"", [what, id, name] { exportList(what, id, name); }};
}

void exportTracks(const std::string& name, std::vector<Track> tracks) { saveRows(name, std::move(tracks)); }

void importFromFile() { Dispatcher::post([] { pickImportFile(); }); }

void importFile(const std::wstring& path) {
    const fs::path file = path;
    runImport([file](const CT&) { return pio::parseFile(file); }, file.filename().wstring());
}

bool isPlaylistFile(const std::wstring& path) { return pio::formatFromPath(fs::path(path)).has_value(); }

void importFromLink(links::Service service) {
    Dispatcher::post([service] {
        // Every dialog takes any of the links; the service only picks the wording and the example.
        std::wstring title, text, example;
        const std::wstring catalog = catmatch::catalogName(activeCatalog());
        switch (service) {
        case links::Service::Deezer:
            title = L"Import from Deezer";
            example = L"https://www.deezer.com/playlist/…";
            break;
        case links::Service::AppleMusic:
            title = L"Import from Apple Music";
            example = L"https://music.apple.com/…/playlist/…";
            break;
        case links::Service::Tidal:
            title = L"Import from TIDAL";
            example = L"https://tidal.com/playlist/…";
            break;
        default: break;
        }
        if (title.empty()) {
            title = L"Import a YouTube playlist";
            text = L"Paste the link of a YouTube or YouTube Music playlist. Its videos become a local playlist that plays exactly those recordings.";
            example = L"https://www.youtube.com/playlist?list=…";
        } else {
            text = i18n::format(L"Paste the link of a {} playlist or album. Its songs are matched in the {} catalog and become a local playlist; the list has to be public.",
                                {svc::serviceName(service), catalog});
        }
        auto* d = ui::Dialog::open(ctx().window, title, text, 520);
        if (!d) return;
        auto* box = d->body()->add<ui::TextBox>(ui::TextBox::Look::Field, example);
        auto submit = [box] {
            const auto link = links::parse(box->text());
            switch (link.kind) {
            case links::Kind::YouTubePlaylist: return importYouTubePlaylist(link.id);
            case links::Kind::ServicePlaylist:
            case links::Kind::ServiceAlbum:
            case links::Kind::ServiceTrack:
            case links::Kind::ServiceShortLink:   // after this dialog closed (the progress dialog takes its place)
                Dispatcher::post([link] { openServiceLinkImpl(link, true); });
                return;
            default: break;
            }
            toast(L"This link can't be imported. YouTube, Deezer, Apple Music and TIDAL playlist or album links are supported.",
                  true);
        };
        box->onSubmit = [d, submit](const std::wstring&) {
            submit();
            d->close();
        };
        d->addButton(L"Cancel", ui::ButtonKind::Ghost, {});
        d->addButton(L"Import", ui::ButtonKind::Primary, submit);
        box->focus();
    });
}

void importYouTubePlaylist(const std::string& playlistId) {
    auto* matcher = ctx().matcher;
    if (!matcher) return;
    runImport(
        [matcher, playlistId](const CT& ct) {
            pio::Parsed p;
            const auto& client = matcher->client();
            const auto meta = client.playlists().get(playlistId, ct);
            p.name = meta.title();
            int n = 0;
            for (const auto& v : client.playlists().getVideos(playlistId, 5000, ct)) {
                pio::Entry e;
                e.line = ++n;
                e.track = videoTrack(v.id().value(), v.title(), v.author().channelTitle(),
                                     v.duration() ? static_cast<int>(v.duration()->count()) : 0);
                p.entries.push_back(std::move(e));
            }
            return p;
        },
        L"YouTube playlist");
}

void importYtmPlaylist(const std::string& id) {
    runImport(
        [id](const CT& ct) {
            pio::Parsed p;
            p.name = ytm::playlist(id, ct).playlist.name;
            int n = 0;
            for (auto& t : ytm::playlistTracks(id, 5000, ct)) {   // named and pinned to their videos: no lookups
                pio::Entry e;
                e.line = ++n;
                e.track = std::move(t);
                p.entries.push_back(std::move(e));
            }
            return p;
        },
        L"YouTube Music playlist");
}

void openServiceLink(const links::Link& link) { openServiceLinkImpl(link, false); }

std::vector<ui::MenuItem> importMenuItems() {
    return {{L"Import from a file…", "folder", L"", [] { importFromFile(); }},
            {L"Import a YouTube playlist…", "youtube-source", L"", [] { importFromLink(links::Service::YouTube); }},
            {L"Import from Deezer…", "link", L"", [] { importFromLink(links::Service::Deezer); }},
            {L"Import from Apple Music…", "link", L"", [] { importFromLink(links::Service::AppleMusic); }},
            {L"Import from TIDAL…", "link", L"", [] { importFromLink(links::Service::Tidal); }}};
}

void showImportMenu(gfx::Point windowPos) { ui::Menu::open(ctx().window, windowPos, importMenuItems()); }

} // namespace st::app::transfer
