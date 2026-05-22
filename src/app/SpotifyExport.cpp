// Reading Spotify's data export (see app/SpotifyExport.h). The import itself (picker, matching, the library) is
// app/SpotifyExportUi.cpp.
#include "app/SpotifyExport.h"

#include "app/HistoryImport.h"   // history::zipEntries / zipRead
#include "core/Http.h"
#include "core/Log.h"

#include <YoutubeExplode/Exceptions.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <system_error>
#include <unordered_map>
#include <unordered_set>

namespace st::app::spotify_export {

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

constexpr const char* kTag = "spotify-export";

std::string str(const json& o, const char* key) {
    if (!o.is_object()) return {};
    const auto it = o.find(key);
    return it != o.end() && it->is_string() ? it->get<std::string>() : std::string{};
}

std::string lower(std::string_view s) {
    std::string out(s);
    for (auto& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

// The file name without its folders ("Spotify Account Data/Playlist1.json" -> "playlist1.json"), lower case.
std::string baseName(std::string_view path) {
    const size_t slash = path.find_last_of("/\\");
    return lower(slash == std::string_view::npos ? path : path.substr(slash + 1));
}

bool isPlaylistDoc(const std::string& base) {
    // "playlist1.json", "playlist12.json"
    if (base.size() < 14 || base.rfind("playlist", 0) != 0 || base.substr(base.size() - 5) != ".json") return false;
    const std::string digits = base.substr(8, base.size() - 13);
    return !digits.empty() && std::all_of(digits.begin(), digits.end(), [](char c) { return c >= '0' && c <= '9'; });
}

// "2021-03-04" (a date, Spotify's addedDate) -> unix seconds at midnight UTC; 0 when it isn't one.
int64_t dateSeconds(const std::string& d) {
    int y = 0, m = 0, day = 0;
    if (d.size() < 10 || std::sscanf(d.c_str(), "%4d-%2d-%2d", &y, &m, &day) != 3 || m < 1 || m > 12 || day < 1 || day > 31)
        return 0;
    // Days from the civil date (Howard Hinnant's algorithm): no time zone involved.
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * static_cast<unsigned>(m + (m > 2 ? -3 : 9)) + 2) / 5 + static_cast<unsigned>(day) - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (static_cast<int64_t>(era) * 146097 + static_cast<int64_t>(doe) - 719468) * 86400;
}

std::string urlDecode(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '+') {
            out += ' ';
        } else if (c == '%' && i + 2 < s.size() && std::isxdigit(static_cast<unsigned char>(s[i + 1])) &&
                   std::isxdigit(static_cast<unsigned char>(s[i + 2]))) {
            out += static_cast<char>(std::stoi(std::string(s.substr(i + 1, 2)), nullptr, 16));
            i += 2;
        } else {
            out += c;
        }
    }
    return out;
}

svc::Song song(std::string title, std::string artist, std::string album, std::string uri) {
    svc::Song s;
    s.title = std::move(title);
    if (!artist.empty()) s.artists.push_back(std::move(artist));
    s.album = std::move(album);
    s.serviceId = std::move(uri);
    return s;
}

bool parseLibrary(const json& j, Library& into) {
    if (!j.is_object() || !(j.contains("tracks") || j.contains("albums") || j.contains("artists"))) return false;
    if (const auto t = j.find("tracks"); t != j.end() && t->is_array())
        for (const auto& o : *t) {
            std::string title = str(o, "track");
            if (title.empty()) continue;
            into.liked.push_back(song(std::move(title), str(o, "artist"), str(o, "album"), str(o, "uri")));
        }
    if (const auto a = j.find("albums"); a != j.end() && a->is_array())
        for (const auto& o : *a)
            if (std::string title = str(o, "album"); !title.empty()) into.albums.push_back({std::move(title), str(o, "artist"), str(o, "uri")});
    if (const auto a = j.find("artists"); a != j.end() && a->is_array())
        for (const auto& o : *a)
            if (std::string name = str(o, "name"); !name.empty()) into.artists.push_back({std::move(name), str(o, "uri")});
    return true;
}

bool parsePlaylists(const json& j, Library& into) {
    if (!j.is_object()) return false;
    const auto lists = j.find("playlists");
    if (lists == j.end() || !lists->is_array()) return false;
    for (const auto& o : *lists) {
        Playlist p;
        p.name = str(o, "name");
        p.description = str(o, "description");
        if (const auto items = o.find("items"); o.is_object() && items != o.end() && items->is_array()) {
            for (const auto& it : *items) {
                std::optional<svc::Song> s;
                if (const auto t = it.find("track"); it.is_object() && t != it.end() && t->is_object()) {
                    std::string title = str(*t, "trackName");
                    if (!title.empty())
                        s = song(std::move(title), str(*t, "artistName"), str(*t, "albumName"), str(*t, "trackUri"));
                } else if (const auto l = it.find("localTrack"); it.is_object() && l != it.end() && l->is_object()) {
                    s = localSong(str(*l, "uri"));
                }
                if (!s) {
                    ++p.skipped;
                    continue;
                }
                s->addedAt = dateSeconds(str(it, "addedDate"));
                p.songs.push_back(std::move(*s));
            }
        }
        if (p.name.empty() && p.songs.empty()) continue;
        into.playlists.push_back(std::move(p));
    }
    return true;
}

std::string readFile(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) throw std::runtime_error("cannot open " + p.filename().string());
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

bool isLibraryDoc(const std::string& base) { return base == "yourlibrary.json" || isPlaylistDoc(base); }

void readOne(const fs::path& file, Library& lib) {
    const std::string ext = lower(file.extension().string());
    if (ext == ".zip") {
        for (const auto& e : history::zipEntries(file)) {
            const std::string base = baseName(e.name);
            if (base.size() < 5 || base.substr(base.size() - 5) != ".json") continue;
            if (!isLibraryDoc(base)) {
                ++lib.otherFiles;
                continue;
            }
            if (!parse(e.name, history::zipRead(file, e), lib)) ++lib.otherFiles;
        }
        return;
    }
    if (ext == ".json") {
        if (!isLibraryDoc(baseName(file.filename().string())) || !parse(file.filename().string(), readFile(file), lib))
            ++lib.otherFiles;
    }
}

} // namespace

int Library::playlistSongs() const {
    int n = 0;
    for (const auto& p : playlists) n += static_cast<int>(p.songs.size());
    return n;
}

std::optional<svc::Song> localSong(std::string_view uri) {
    constexpr std::string_view prefix = "spotify:local:";
    if (uri.substr(0, prefix.size()) != prefix) return std::nullopt;
    std::vector<std::string> parts;
    std::string_view rest = uri.substr(prefix.size());
    while (true) {
        const size_t colon = rest.find(':');
        parts.push_back(urlDecode(rest.substr(0, colon)));
        if (colon == std::string_view::npos) break;
        rest.remove_prefix(colon + 1);
    }
    if (parts.size() < 3 || parts[2].empty()) return std::nullopt;
    svc::Song s = song(parts[2], parts[0], parts[1], {});
    if (parts.size() >= 4) {
        int seconds = 0;
        if (std::sscanf(parts[3].c_str(), "%d", &seconds) == 1 && seconds > 0) s.durationMs = seconds * 1000;
    }
    return s;
}

bool parse(std::string_view fileName, std::string_view text, Library& into) {
    const std::string base = baseName(fileName);
    if (!isLibraryDoc(base)) return false;
    const json j = json::parse(text, nullptr, false);
    if (j.is_discarded()) return false;
    const bool ok = base == "yourlibrary.json" ? parseLibrary(j, into) : parsePlaylists(j, into);
    if (ok) ++into.documents;
    return ok;
}

Library read(const std::vector<fs::path>& files) {
    Library lib;
    for (const auto& f : files) {
        std::error_code ec;
        if (fs::is_directory(f, ec)) {
            for (auto it = fs::recursive_directory_iterator(f, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
                if (!it->is_regular_file(ec)) continue;
                const std::string ext = lower(it->path().extension().string());
                if (ext == ".json" || ext == ".zip") readOne(it->path(), lib);
            }
            continue;
        }
        readOne(f, lib);
    }
    ST_LOG_INFO(kTag, "{} document(s): {} liked, {} playlist(s) with {} song(s), {} album(s), {} artist(s); {} other file(s)",
                lib.documents, lib.liked.size(), lib.playlists.size(), lib.playlistSongs(), lib.albums.size(), lib.artists.size(),
                lib.otherFiles);
    if (lib.documents == 0) throw std::runtime_error("no library document (YourLibrary.json / PlaylistN.json)");
    return lib;
}

std::vector<svc::Song> distinctSongs(const Library& lib, std::vector<size_t>& liked, std::vector<std::vector<size_t>>& playlists) {
    std::vector<svc::Song> out;
    std::unordered_map<std::string, size_t> seen;
    auto key = [](const svc::Song& s) {
        return !s.serviceId.empty() ? s.serviceId : "local:" + lower(s.title) + "\n" + lower(s.artists.empty() ? "" : s.artists[0]);
    };
    auto index = [&](const svc::Song& s) {
        const auto [it, fresh] = seen.emplace(key(s), out.size());
        if (fresh) out.push_back(s);
        return it->second;
    };
    liked.clear();
    for (const auto& s : lib.liked) liked.push_back(index(s));
    playlists.assign(lib.playlists.size(), {});
    for (size_t p = 0; p < lib.playlists.size(); ++p)
        for (const auto& s : lib.playlists[p].songs) playlists[p].push_back(index(s));
    return out;
}

namespace {

std::string trimAscii(std::string_view s) {
    while (!s.empty() && static_cast<unsigned char>(s.front()) <= 0x20) s.remove_prefix(1);
    while (!s.empty() && static_cast<unsigned char>(s.back()) <= 0x20) s.remove_suffix(1);
    return std::string(s);
}

// Replaces UTF-8 non-breaking space (\xC2\xA0) with ASCII space and trims.
std::string cleanSpace(std::string s) {
    for (size_t i = 0; (i = s.find("\xc2\xa0", i)) != std::string::npos;) s.replace(i, 2, " ");
    return trimAscii(s);
}

std::vector<std::string> splitArtists(std::string_view subtitle) {
    std::vector<std::string> out;
    const std::string clean = cleanSpace(std::string(subtitle));
    size_t pos = 0;
    while (pos < clean.size()) {
        size_t comma = clean.find(", ", pos);
        std::string a = trimAscii(comma == std::string::npos ? std::string_view(clean).substr(pos)
                                                             : std::string_view(clean).substr(pos, comma - pos));
        if (!a.empty()) out.push_back(std::move(a));
        if (comma == std::string::npos) break;
        pos = comma + 2;
    }
    return out;
}

bool isBase62Id(std::string_view s) {
    return s.size() == 22 && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isalnum(c) != 0; });
}

bool isSafeUsername(std::string_view s) {
    return !s.empty() && s.size() <= 128 &&
           std::all_of(s.begin(), s.end(), [](unsigned char c) {
               return std::isalnum(c) != 0 || c == '.' || c == '_' || c == '+' || c == '-' || c == '%';
           });
}

enum class SpotifyTargetKind { Unknown, User, Playlist, Album, Track };

struct SpotifyTarget {
    SpotifyTargetKind kind = SpotifyTargetKind::Unknown;
    std::string id;
    bool bare = false;
};

SpotifyTarget parseSpotifyTarget(std::string_view raw) {
    std::string s = trimAscii(raw);
    while (s.size() >= 2 && ((s.front() == '<' && s.back() == '>') || (s.front() == '"' && s.back() == '"') ||
                             (s.front() == '\'' && s.back() == '\''))) {
        s = trimAscii(std::string_view(s).substr(1, s.size() - 2));
    }
    while (!s.empty() && s.back() == '/') s.pop_back();
    if (s.empty() || s.find_first_of(" \t\r\n") != std::string::npos) return {};

    const std::string low = lower(s);
    if (low.rfind("spotify:", 0) == 0) {
        std::vector<std::string> parts;
        std::string_view rest = std::string_view(s).substr(8);
        while (!rest.empty()) {
            const size_t c = rest.find(':');
            parts.emplace_back(rest.substr(0, c));
            if (c == std::string_view::npos) break;
            rest.remove_prefix(c + 1);
        }
        if (parts.size() >= 2) {
            const std::string k = lower(parts[0]);
            if (k == "user" && isSafeUsername(parts[1])) {
                if (parts.size() >= 4 && lower(parts[2]) == "playlist" && isBase62Id(parts[3]))
                    return {SpotifyTargetKind::Playlist, parts[3], false};
                return {SpotifyTargetKind::User, parts[1], false};
            }
            if (k == "playlist" && isBase62Id(parts[1])) return {SpotifyTargetKind::Playlist, parts[1], false};
            if (k == "album" && isBase62Id(parts[1])) return {SpotifyTargetKind::Album, parts[1], false};
            if (k == "track" && isBase62Id(parts[1])) return {SpotifyTargetKind::Track, parts[1], false};
        }
        return {};
    }

    if (low.find("open.spotify.com/") != std::string::npos) {
        std::string_view rest = s;
        if (low.rfind("https://", 0) == 0) rest.remove_prefix(8);
        else if (low.rfind("http://", 0) == 0) rest.remove_prefix(7);
        const size_t slash = rest.find('/');
        if (slash != std::string_view::npos) {
            rest.remove_prefix(slash + 1);
            if (const size_t q = rest.find_first_of("?#"); q != std::string_view::npos) rest = rest.substr(0, q);
            std::vector<std::string> seg;
            while (!rest.empty()) {
                const size_t p = rest.find('/');
                std::string_view part = rest.substr(0, p);
                if (!part.empty()) seg.emplace_back(part);
                if (p == std::string_view::npos) break;
                rest.remove_prefix(p + 1);
            }
            if (!seg.empty() && lower(seg[0]).rfind("intl-", 0) == 0) seg.erase(seg.begin());
            if (!seg.empty() && lower(seg[0]) == "embed") seg.erase(seg.begin());
            if (seg.size() >= 4 && lower(seg[0]) == "user" && lower(seg[2]) == "playlist" && isBase62Id(seg[3]))
                return {SpotifyTargetKind::Playlist, seg[3], false};
            if (seg.size() >= 2) {
                const std::string k = lower(seg[0]);
                if (k == "user" && isSafeUsername(seg[1])) return {SpotifyTargetKind::User, seg[1], false};
                if (k == "playlist" && isBase62Id(seg[1])) return {SpotifyTargetKind::Playlist, seg[1], false};
                if (k == "album" && isBase62Id(seg[1])) return {SpotifyTargetKind::Album, seg[1], false};
                if (k == "track" && isBase62Id(seg[1])) return {SpotifyTargetKind::Track, seg[1], false};
            }
        }
        return {};
    }

    if (isSafeUsername(s)) return {SpotifyTargetKind::User, s, true};
    return {};
}

const char* embedPathPrefix(SpotifyTargetKind kind) {
    switch (kind) {
    case SpotifyTargetKind::Playlist: return "https://open.spotify.com/embed/playlist/";
    case SpotifyTargetKind::Album: return "https://open.spotify.com/embed/album/";
    case SpotifyTargetKind::Track: return "https://open.spotify.com/embed/track/";
    default: return nullptr;
    }
}

bool fetchUrl(const std::string& url, const YoutubeExplode::CancellationToken& ct, std::string& body, int& status) {
    const http::Headers headers{
        {"User-Agent", "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36"},
        {"Accept-Language", "en-US,en;q=0.9"},
    };
    const auto resp = http::get(url, headers, ct);
    status = resp.statusCode;
    body = resp.body;
    return status >= 200 && status < 300;
}

} // namespace

std::vector<std::string> extractUserPlaylistIds(std::string_view html) {
    std::vector<std::string> out;
    std::unordered_set<std::string> seen;
    for (const std::string_view pat : {std::string_view("/playlist/"), std::string_view("spotify:playlist:")}) {
        size_t pos = 0;
        while ((pos = html.find(pat, pos)) != std::string_view::npos) {
            pos += pat.size();
            if (pos + 22 <= html.size()) {
                const std::string_view id = html.substr(pos, 22);
                const bool boundary = pos + 22 == html.size() ||
                                      std::isalnum(static_cast<unsigned char>(html[pos + 22])) == 0;
                if (boundary && isBase62Id(id) && seen.emplace(id).second) out.emplace_back(id);
            }
        }
    }
    return out;
}

bool parseEmbedPage(std::string_view html, Library& into) {
    const size_t tag = html.find("id=\"__NEXT_DATA__\"");
    if (tag == std::string_view::npos) return false;
    const size_t gt = html.find('>', tag);
    if (gt == std::string_view::npos) return false;
    const size_t end = html.find("</script>", gt + 1);
    if (end == std::string_view::npos) return false;
    const json root = json::parse(html.substr(gt + 1, end - gt - 1), nullptr, false);
    if (!root.is_object()) return false;
    const json* ent = &root;
    for (const char* key : {"props", "pageProps", "state", "data", "entity"}) {
        if (!ent->is_object()) return false;
        const auto it = ent->find(key);
        if (it == ent->end()) return false;
        ent = &*it;
    }
    if (!ent->is_object()) return false;

    const std::string kind = lower(str(*ent, "type"));
    std::string title = cleanSpace(str(*ent, "title"));
    if (title.empty()) title = cleanSpace(str(*ent, "name"));
    const std::string uri = str(*ent, "uri");

    if (kind == "track") {
        if (title.empty()) return false;
        svc::Song s;
        s.title = std::move(title);
        s.serviceId = uri;
        if (const auto d = ent->find("duration"); d != ent->end() && d->is_number_integer())
            s.durationMs = std::max(0, d->get<int>());
        if (const auto a = ent->find("artists"); a != ent->end() && a->is_array()) {
            for (const auto& item : *a) {
                std::string aname = cleanSpace(str(item, "name"));
                if (!aname.empty()) s.artists.push_back(std::move(aname));
            }
        }
        if (s.artists.empty()) s.artists = splitArtists(str(*ent, "subtitle"));
        into.liked.push_back(std::move(s));
        ++into.documents;
        return true;
    }

    if (kind == "album") {
        if (title.empty()) return false;
        into.albums.push_back({std::move(title), cleanSpace(str(*ent, "subtitle")), uri});
        ++into.documents;
        return true;
    }

    if (kind == "playlist") {
        const auto list = ent->find("trackList");
        if (list == ent->end() || !list->is_array()) return false;
        Playlist p;
        p.name = title.empty() ? "Spotify playlist" : std::move(title);
        p.description = "Imported from Spotify";
        for (const auto& item : *list) {
            if (!item.is_object()) continue;
            std::string tname = cleanSpace(str(item, "title"));
            if (tname.empty()) {
                ++p.skipped;
                continue;
            }
            svc::Song s;
            s.title = std::move(tname);
            s.artists = splitArtists(str(item, "subtitle"));
            s.serviceId = str(item, "uri");
            if (const auto d = item.find("duration"); d != item.end() && d->is_number_integer())
                s.durationMs = std::max(0, d->get<int>());
            p.songs.push_back(std::move(s));
        }
        if (p.songs.empty()) return false;
        into.playlists.push_back(std::move(p));
        ++into.documents;
        return true;
    }
    return false;
}

Library readPublicId(std::string_view input, const YoutubeExplode::CancellationToken& ct) {
    auto fetchEmbed = [&](SpotifyTargetKind kind, const std::string& id, Library& into) {
        const char* prefix = embedPathPrefix(kind);
        if (!prefix) return false;
        std::string body;
        int status = 0;
        if (!fetchUrl(std::string(prefix) + id, ct, body, status)) return false;
        return parseEmbedPage(body, into);
    };
    const SpotifyTarget target = parseSpotifyTarget(input);
    if (target.kind == SpotifyTargetKind::Unknown)
        throw std::runtime_error("Enter a Spotify username, profile link, or playlist/album/track link.");

    Library lib;
    if (target.kind == SpotifyTargetKind::User) {
        std::string html;
        int status = 0;
        const bool userOk = fetchUrl("https://open.spotify.com/user/" + http::urlEncode(target.id), ct, html, status);
        if (userOk) {
            const auto ids = extractUserPlaylistIds(html);
            constexpr size_t kMaxUserPlaylists = 25;
            for (size_t i = 0; i < ids.size() && i < kMaxUserPlaylists; ++i) {
                ct.throwIfCancellationRequested();
                try {
                    fetchEmbed(SpotifyTargetKind::Playlist, ids[i], lib);
                } catch (const YoutubeExplode::Exceptions::OperationCanceledException&) {
                    throw;
                } catch (const std::exception& e) {
                    ST_LOG_WARN(kTag, "embed playlist {} skipped: {}", ids[i], e.what());
                }
            }
            if (!lib.empty()) return lib;
            if (!target.bare || !isBase62Id(target.id))
                throw std::runtime_error("No public playlists are visible on this Spotify profile. Use my_spotify_data.zip for private playlists and Liked Songs.");
        }
        if (target.bare && isBase62Id(target.id)) {
            for (const SpotifyTargetKind k : {SpotifyTargetKind::Playlist, SpotifyTargetKind::Album, SpotifyTargetKind::Track}) {
                ct.throwIfCancellationRequested();
                if (fetchEmbed(k, target.id, lib) && !lib.empty()) return lib;
            }
        }
        throw std::runtime_error(status == 404
                                     ? "Spotify user or playlist was not found."
                                     : "Couldn't read that Spotify profile or playlist.");
    }

    if (fetchEmbed(target.kind, target.id, lib) && !lib.empty()) return lib;
    throw std::runtime_error("Couldn't read that public Spotify link.");
}

} // namespace st::app::spotify_export
