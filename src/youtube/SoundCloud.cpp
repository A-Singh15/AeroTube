#include "youtube/SoundCloud.h"

#include "core/Http.h"
#include "core/Log.h"

#include <YoutubeExplode/Exceptions.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <unordered_map>

namespace st::youtube::soundcloud {

namespace yte = YoutubeExplode;
using json = nlohmann::json;
using CT = yte::CancellationToken;
using Clock = std::chrono::steady_clock;

namespace {

constexpr const char* kHome = "https://soundcloud.com/";
constexpr const char* kApi = "https://api-v2.soundcloud.com";
constexpr auto kClientIdTtl = std::chrono::hours(12);
constexpr auto kBudget = std::chrono::seconds(25);       // one find(): client_id, search, stream URL, probe
constexpr auto kFetchBudget = std::chrono::seconds(35);  // likes / playlists pagination
constexpr auto kRequest = std::chrono::seconds(8);
constexpr int kMaxDurationDiffMs = 3000;
constexpr double kMinimumScore = 70;                      // TrackMatcher: title 30 + artist 25 + duration 30 = 85

Clock::time_point requestDeadline(Clock::time_point end) { return std::min(Clock::now() + kRequest, end); }

std::string trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return std::string(s);
}

std::string toLower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string jstr(const json& o, const char* key) {
    const auto it = o.find(key);
    return it != o.end() && it->is_string() ? it->get<std::string>() : std::string{};
}

int64_t jint(const json& o, const char* key) {
    const auto it = o.find(key);
    if (it == o.end()) return 0;
    if (it->is_number_integer()) return it->get<int64_t>();
    if (it->is_number_float()) return static_cast<int64_t>(it->get<double>());
    return 0;
}

std::string upgradeArtwork(std::string url) {
    if (url.empty()) return url;
    for (std::string_view sz : {std::string_view("-large."), std::string_view("-t300x300."), std::string_view("-crop.")}) {
        if (const size_t pos = url.rfind(sz); pos != std::string::npos) {
            url.replace(pos, sz.size(), "-t500x500.");
            break;
        }
    }
    return url;
}

std::optional<Candidate> candidateFromJson(const json& t) {
    if (!t.is_object()) return std::nullopt;
    const std::string kind = jstr(t, "kind");
    if (!kind.empty() && kind != "track") return std::nullopt;
    Candidate c;
    c.id = jint(t, "id");
    c.title = jstr(t, "title");
    if (const auto u = t.find("user"); u != t.end() && u->is_object()) c.user = jstr(*u, "username");
    c.permalink = jstr(t, "permalink_url");
    c.artworkUrl = upgradeArtwork(jstr(t, "artwork_url"));
    if (c.artworkUrl.empty()) {
        if (const auto u = t.find("user"); u != t.end() && u->is_object())
            c.artworkUrl = upgradeArtwork(jstr(*u, "avatar_url"));
    }
    c.durationMs = static_cast<int>(jint(t, "duration"));
    c.policy = jstr(t, "policy");
    c.trackAuthorization = jstr(t, "track_authorization");
    const auto media = t.find("media");
    if (media != t.end() && media->is_object())
        if (const auto tc = media->find("transcodings"); tc != media->end() && tc->is_array())
            for (const auto& x : *tc) {
                if (!x.is_object() || x.value("snipped", false)) continue;
                const auto format = x.find("format");
                if (format == x.end() || !format->is_object()) continue;
                const std::string mime = jstr(*format, "mime_type");
                if (jstr(*format, "protocol") == "progressive" && mime.starts_with("audio/mpeg")) {
                    c.progressiveUrl = jstr(x, "url");
                    break;
                }
            }
    if (c.id <= 0 || c.title.empty()) return std::nullopt;
    return c;
}

UserProfile userFromJson(const json& u) {
    UserProfile p;
    if (!u.is_object()) return p;
    p.id = jint(u, "id");
    p.username = jstr(u, "username");
    if (p.username.empty()) p.username = jstr(u, "permalink");
    p.fullName = trim(jstr(u, "full_name"));
    p.permalink = jstr(u, "permalink_url");
    if (p.permalink.empty() && !jstr(u, "permalink").empty())
        p.permalink = "https://soundcloud.com/" + jstr(u, "permalink");
    p.avatarUrl = upgradeArtwork(jstr(u, "avatar_url"));
    p.tracksCount = static_cast<int>(jint(u, "track_count"));
    p.playlistCount = static_cast<int>(jint(u, "playlist_count"));
    p.likesCount = static_cast<int>(jint(u, "likes_count"));
    return p;
}

Playlist playlistFromJson(const json& pJson, std::vector<int64_t>* missingTrackIdsOut) {
    Playlist pl;
    if (!pJson.is_object()) return pl;
    pl.id = jint(pJson, "id");
    pl.title = jstr(pJson, "title");
    pl.description = jstr(pJson, "description");
    pl.permalink = jstr(pJson, "permalink_url");
    if (const auto u = pJson.find("user"); u != pJson.end() && u->is_object())
        pl.owner = !jstr(*u, "username").empty() ? jstr(*u, "username") : jstr(*u, "permalink");
    pl.coverUrl = upgradeArtwork(jstr(pJson, "artwork_url"));
    if (const auto tracks = pJson.find("tracks"); tracks != pJson.end() && tracks->is_array()) {
        for (const auto& t : *tracks) {
            if (!t.is_object()) continue;
            if (auto c = candidateFromJson(t)) {
                catalog::Track ctTrack = trackFromCandidate(*c);
                if (pl.coverUrl.empty() && !ctTrack.album.images.empty())
                    pl.coverUrl = ctTrack.album.images.front().url;
                pl.tracks.push_back(std::move(ctTrack));
            } else if (missingTrackIdsOut) {
                const int64_t tid = jint(t, "id");
                if (tid > 0) missingTrackIdsOut->push_back(tid);
            }
        }
    }
    return pl;
}

// Words as TrackMatcher compares them: Unicode lower case without accents, punctuation separates them.
std::vector<std::string> words(std::string_view s) {
    std::vector<std::string> out;
    const std::string text = yte::Music::TrackMatcher::normalize(s);
    for (size_t pos = 0; pos < text.size();) {
        const size_t end = std::min(text.find(' ', pos), text.size());
        if (end > pos) out.push_back(text.substr(pos, end - pos));
        pos = end + 1;
    }
    return out;
}

std::string withParam(const std::string& url, const std::string& param) {
    return url + (url.find('?') == std::string::npos ? "?" : "&") + param;
}

std::string oauthHeaderFor(std::string_view token) {
    if (token.empty()) return {};
    return "Authorization: OAuth " + std::string(token) + "\r\n";
}

bool validHandleSlug(std::string_view slug) {
    if (slug.empty() || slug.size() > 128) return false;
    static constexpr const char* kReserved[] = {"discover", "stream",   "search",   "you",   "settings",
                                                "charts",   "upload",   "pages",    "jobs",  "people",
                                                "messages", "notifications", "terms-of-use", "pro"};
    const std::string low = toLower(slug);
    for (const char* r : kReserved)
        if (low == r) return false;
    return std::all_of(slug.begin(), slug.end(), [](char c) {
        const auto uc = static_cast<unsigned char>(c);
        return std::isalnum(uc) != 0 || c == '-' || c == '_' || c == '.';
    });
}

bool validOAuthShape(std::string_view s) {
    // SoundCloud oauth_token values look like "2-295123-123456789-AbCdEfGhIjK123" (or a long opaque bearer).
    if (s.size() < 12 || s.size() > 512) return false;
    const bool hasWhitespace = std::any_of(s.begin(), s.end(), [](char c) {
        return std::isspace(static_cast<unsigned char>(c)) != 0 || c == ';';
    });
    if (hasWhitespace) return false;
    if (s.starts_with("2-") || s.starts_with("1-")) return s.find('-', 2) != std::string_view::npos;
    return false;
}

} // namespace

// Plain scans rather than std::regex: the scripts are megabytes long.
std::vector<std::string> scriptUrls(std::string_view html) {
    static constexpr std::string_view kPrefix = "src=\"https://a-v2.sndcdn.com/assets/";
    std::vector<std::string> out;
    for (size_t pos = html.find(kPrefix); pos != std::string_view::npos; pos = html.find(kPrefix, pos + 1)) {
        const size_t begin = pos + 5;
        const size_t end = html.find('"', begin);
        if (end == std::string_view::npos) break;
        const std::string_view url = html.substr(begin, end - begin);
        if (url.ends_with(".js") && url.find_first_of(" <>'") == std::string_view::npos) out.emplace_back(url);
    }
    return out;
}

std::optional<std::string> parseClientId(std::string_view script) {
    static constexpr std::string_view kKey = "client_id";
    auto alnum = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; };
    for (size_t pos = script.find(kKey); pos != std::string_view::npos; pos = script.find(kKey, pos + 1)) {
        if (pos > 0 && (alnum(script[pos - 1]) || script[pos - 1] == '_')) continue;   // "some_client_id"
        size_t p = pos + kKey.size();
        while (p < script.size() && script[p] == ' ') ++p;
        if (p >= script.size() || script[p] != ':') continue;
        ++p;
        while (p < script.size() && script[p] == ' ') ++p;
        if (p >= script.size() || script[p] != '"') continue;
        const std::string_view value = script.substr(p + 1, 33);
        if (value.size() == 33 && value[32] == '"' && std::all_of(value.begin(), value.end() - 1, alnum))
            return std::string(value.substr(0, 32));
    }
    return std::nullopt;
}

std::vector<Candidate> parseSearch(std::string_view body) {
    const json j = json::parse(body.begin(), body.end(), nullptr, false);
    const auto items = j.is_object() ? j.find("collection") : j.end();
    if (j.is_discarded() || !j.is_object() || items == j.end() || !items->is_array())
        throw alt::AltSourceError("unexpected SoundCloud search response");
    std::vector<Candidate> out;
    for (const auto& t : *items) {
        if (auto c = candidateFromJson(t)) out.push_back(std::move(*c));
    }
    return out;
}

std::string extractOAuthToken(std::string_view input) {
    std::string s = trim(input);
    if (s.empty()) return {};
    // Strip surrounding quotes if pasted from JSON/shell.
    if (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') || (s.front() == '\'' && s.back() == '\'')))
        s = trim(std::string_view(s).substr(1, s.size() - 2));
    const std::string low = toLower(s);
    if (low.starts_with("oauth ")) {
        std::string tok = trim(std::string_view(s).substr(6));
        return validOAuthShape(tok) || (tok.size() >= 20 && tok.find(' ') == std::string::npos) ? tok : std::string{};
    }
    // Cookie jar or key=value text ("oauth_token=2-...; ...").
    for (const char* key : {"oauth_token=", "oauth_token:"}) {
        const size_t pos = low.find(key);
        if (pos == std::string::npos) continue;
        size_t start = pos + std::char_traits<char>::length(key);
        while (start < s.size() && (s[start] == ' ' || s[start] == '"' || s[start] == '\'')) ++start;
        size_t end = s.find_first_of("; \t\r\n\"'", start);
        if (end == std::string::npos) end = s.size();
        std::string tok = s.substr(start, end - start);
        if (tok.size() >= 12 && tok.size() <= 512) return tok;
    }
    if (validOAuthShape(s)) return s;
    return {};
}

std::string parseHandle(std::string_view input) {
    std::string s = trim(input);
    if (s.empty()) return {};
    if (s.front() == '@') s.erase(0, 1);
    const std::string low = toLower(s);
    if (low.starts_with("https://")) s.erase(0, 8);
    else if (low.starts_with("http://")) s.erase(0, 7);
    if (const size_t q = s.find_first_of("?#"); q != std::string::npos) s.resize(q);
    while (!s.empty() && s.back() == '/') s.pop_back();
    const std::string checkLow = toLower(s);
    for (const char* host : {"www.soundcloud.com/", "m.soundcloud.com/", "soundcloud.com/"}) {
        if (checkLow.starts_with(host)) {
            s.erase(0, std::char_traits<char>::length(host));
            if (const size_t slash = s.find('/'); slash != std::string::npos) s.resize(slash);
            break;
        }
    }
    s = trim(s);
    return validHandleSlug(s) ? toLower(s) : std::string{};
}

std::optional<int64_t> parseTrackId(std::string_view id) {
    if (!id.starts_with("sc:")) return std::nullopt;
    id.remove_prefix(3);
    if (id.empty()) return std::nullopt;
    int64_t out = 0;
    const auto [ptr, ec] = std::from_chars(id.data(), id.data() + id.size(), out);
    if (ec != std::errc{} || ptr != id.data() + id.size() || out <= 0) return std::nullopt;
    return out;
}

catalog::Track trackFromCandidate(const Candidate& c) {
    catalog::Track t;
    t.id = "sc:" + std::to_string(c.id);
    t.name = c.title;
    if (!c.user.empty()) t.artists.push_back({"", c.user});
    t.durationMs = c.durationMs;
    if (!c.artworkUrl.empty()) t.album.images.push_back({c.artworkUrl, 500, 500});
    return t;
}

UserProfile parseUser(std::string_view body) {
    const json j = json::parse(body.begin(), body.end(), nullptr, false);
    if (j.is_discarded() || !j.is_object()) throw alt::AltSourceError("unexpected SoundCloud profile response");
    UserProfile p = userFromJson(j);
    if (p.id <= 0 || p.username.empty()) throw alt::AltSourceError("invalid SoundCloud profile response");
    return p;
}

std::vector<catalog::Track> parseLikes(std::string_view body, std::string& nextHrefOut) {
    nextHrefOut.clear();
    const json j = json::parse(body.begin(), body.end(), nullptr, false);
    if (j.is_discarded() || !j.is_object()) throw alt::AltSourceError("unexpected SoundCloud likes response");
    nextHrefOut = jstr(j, "next_href");
    const auto items = j.find("collection");
    if (items == j.end() || !items->is_array()) return {};
    std::vector<catalog::Track> out;
    for (const auto& entry : *items) {
        if (!entry.is_object()) continue;
        const json* trackObj = &entry;
        if (const auto nested = entry.find("track"); nested != entry.end() && nested->is_object()) trackObj = &*nested;
        if (auto c = candidateFromJson(*trackObj)) out.push_back(trackFromCandidate(*c));
    }
    return out;
}

Playlist parsePlaylist(std::string_view body, std::vector<int64_t>* missingTrackIdsOut) {
    if (missingTrackIdsOut) missingTrackIdsOut->clear();
    const json j = json::parse(body.begin(), body.end(), nullptr, false);
    if (j.is_discarded() || !j.is_object()) throw alt::AltSourceError("unexpected SoundCloud playlist response");
    return playlistFromJson(j, missingTrackIdsOut);
}

std::vector<Playlist> parseUserPlaylists(std::string_view body) {
    const json j = json::parse(body.begin(), body.end(), nullptr, false);
    if (j.is_discarded() || !j.is_object()) throw alt::AltSourceError("unexpected SoundCloud playlists response");
    const auto items = j.find("collection");
    if (items == j.end() || !items->is_array()) return {};
    std::vector<Playlist> out;
    for (const auto& entry : *items) {
        if (!entry.is_object()) continue;
        const json* plObj = &entry;
        if (const auto nested = entry.find("playlist"); nested != entry.end() && nested->is_object()) plObj = &*nested;
        Playlist pl = playlistFromJson(*plObj, nullptr);
        if (pl.id > 0 && !pl.title.empty()) out.push_back(std::move(pl));
    }
    return out;
}

const Candidate* pick(const std::vector<Candidate>& candidates, const catalog::Track& track,
                      const yte::Music::TrackMatcher& ranker) {
    if (track.durationMs <= 0) return nullptr;   // the duration check is what keeps covers / edits out
    yte::Music::TrackQuery query;
    query.title = track.name;
    for (const auto& a : track.artists) query.artists.push_back(a.name);
    query.duration = std::chrono::milliseconds(track.durationMs);
    query.album = track.album.name;
    // TrackMatcher ranks YouTube search results: each candidate goes in under a stand-in video id ("sc" + its index).
    std::vector<yte::Search::VideoSearchResult> results;
    std::vector<const Candidate*> byIndex;
    for (const auto& c : candidates) {
        if (c.policy != "ALLOW" || c.progressiveUrl.empty() || std::abs(c.durationMs - track.durationMs) > kMaxDurationDiffMs)
            continue;
        char id[16];
        std::snprintf(id, sizeof id, "sc%09zu", byIndex.size());
        results.emplace_back(yte::Videos::VideoId(id), c.title, yte::Common::Author("", c.user),
                             std::optional<yte::TimeSpan>(std::chrono::milliseconds(c.durationMs)), std::vector<yte::Common::Thumbnail>{});
        byIndex.push_back(&c);
    }
    // Uploads are user re-uploads: also reject titles that name more than the song ("A - Song / Other Song / Third").
    std::vector<std::string> known = words(track.name);
    for (const auto& a : track.artists)
        for (auto& w : words(a.name)) known.push_back(std::move(w));
    for (const char* noise : {"official", "audio", "video", "music", "lyrics", "lyric", "hd", "hq", "feat", "ft", "featuring",
                              "original", "version", "remastered", "remaster", "full", "song", "x", "and"})
        known.emplace_back(noise);
    for (const auto& r : ranker.rank(query, results)) {
        if (r.score < kMinimumScore) break;
        int extra = 0;
        for (const auto& w : words(r.video.title()))
            if (std::find(known.begin(), known.end(), w) == known.end() &&
                !(w.size() == 4 && std::all_of(w.begin(), w.end(), [](unsigned char c) { return std::isdigit(c) != 0; })))
                ++extra;   // a year ("2011") is no other song
        if (extra > 2) continue;
        const size_t index = std::stoul(r.video.id().value().substr(2));
        return index < byIndex.size() ? byIndex[index] : nullptr;
    }
    return nullptr;
}

std::string SoundCloud::clientId(bool refresh, Clock::time_point deadline, const CT& ct) {
    {
        std::lock_guard lock(mutex_);
        if (!refresh && !clientId_.empty() && Clock::now() - clientIdAt_ < kClientIdTtl) return clientId_;
    }
    const auto home = alt::fetchText(kHome, requestDeadline(deadline), ct, 2u << 20);
    if (!home.ok()) throw alt::AltSourceError(std::format("soundcloud.com answered HTTP {}", home.status));
    auto scripts = scriptUrls(home.body);
    // The id sits in one of the last bundles (the app's own code, after the vendor libraries).
    for (auto it = scripts.rbegin(); it != scripts.rend(); ++it) {
        ct.throwIfCancellationRequested();
        if (Clock::now() >= deadline) break;
        const auto js = alt::fetchText(*it, requestDeadline(deadline), ct, 8u << 20);
        if (!js.ok()) continue;
        if (auto id = parseClientId(js.body)) {
            std::lock_guard lock(mutex_);
            clientId_ = *id;
            clientIdAt_ = Clock::now();
            return clientId_;
        }
    }
    throw alt::AltSourceError(std::format("no client_id in soundcloud.com's {} script(s)", scripts.size()));
}

alt::HttpResult SoundCloud::api(const std::string& url, Clock::time_point deadline, const CT& ct,
                                std::string_view oauthToken) {
    const std::string hdrs = oauthHeaderFor(oauthToken);
    for (int attempt = 0;; ++attempt) {
        const std::string id = clientId(attempt > 0, deadline, ct);
        const std::string fullUrl =
            url.find("client_id=") != std::string::npos ? url : withParam(url, "client_id=" + id);
        auto r = alt::fetchText(fullUrl, requestDeadline(deadline), ct, 4u << 20, hdrs);
        if ((r.status == 401 || r.status == 403) && attempt == 0 && oauthToken.empty()) {
            ST_LOG_INFO("soundcloud", "client_id refused (HTTP {}): reading a new one", r.status);
            continue;
        }
        if (!r.ok()) throw alt::AltSourceError(std::format("SoundCloud API answered HTTP {}", r.status));
        return r;
    }
}

Served SoundCloud::serveCandidate(const Candidate& c, Clock::time_point deadline, const CT& ct,
                                  std::string_view oauthToken) {
    if (c.progressiveUrl.empty())
        throw alt::AltSourceError("SoundCloud track has no progressive MP3 stream (preview/HLS only)");
    std::string transcoding = c.progressiveUrl;
    if (!c.trackAuthorization.empty())
        transcoding = withParam(transcoding, "track_authorization=" + http::urlEncode(c.trackAuthorization));
    const auto resolved = api(transcoding, deadline, ct, oauthToken);
    const json j = json::parse(resolved.body, nullptr, false);
    const std::string url = j.is_object() ? jstr(j, "url") : std::string{};
    if (!url.starts_with("https://")) throw alt::AltSourceError("SoundCloud gave no stream URL");
    Served s;
    s.stream.url = url;
    s.stream.mimeType = "audio/mpeg";
    s.stream.codec = "mp3";
    s.stream.bitrate = 128000;   // progressive transcodings are mp3_1_0 / mp3_0_1: 128 kbps
    s.track = c;
    ct.throwIfCancellationRequested();
    alt::probeStream(s.stream, deadline, ct);
    return s;
}

Served SoundCloud::find(const catalog::Track& track, const yte::Music::TrackMatcher& ranker, const CT& ct,
                        std::string_view oauthToken) {
    const auto deadline = Clock::now() + kBudget;
    yte::Music::TrackQuery q;
    q.title = track.name;
    for (const auto& a : track.artists) q.artists.push_back(a.name);
    // "Artist - Title" finds re-uploads too ("Artist - Title (Official Audio)"); the ranking sorts them.
    const std::string query = yte::Music::TrackMatcher::buildQuery(q);
    const auto search = api(std::format("{}/search/tracks?q={}&limit=20", kApi, http::urlEncode(query)), deadline, ct, oauthToken);
    const auto candidates = parseSearch(search.body);
    const Candidate* best = pick(candidates, track, ranker);
    if (!best) {
        const auto previews = std::count_if(candidates.begin(), candidates.end(), [](const Candidate& c) { return c.policy == "SNIP"; });
        throw alt::AltSourceError(std::format("SoundCloud: no full-length match among {} result(s){}", candidates.size(),
                                              previews ? std::format(" ({} only as 30 s previews)", previews) : std::string{}));
    }
    return serveCandidate(*best, deadline, ct, oauthToken);
}

UserProfile SoundCloud::verifyHandle(std::string_view rawInput, const CT& ct) {
    const std::string handle = parseHandle(rawInput);
    if (handle.empty()) throw alt::AltSourceError("Invalid SoundCloud username or profile link");
    const auto deadline = Clock::now() + kBudget;
    const std::string target = "https://soundcloud.com/" + handle;
    const auto r = api(std::format("{}/resolve?url={}", kApi, http::urlEncode(target)), deadline, ct);
    const json j = json::parse(r.body, nullptr, false);
    if (!j.is_object() || jstr(j, "kind") != "user")
        throw alt::AltSourceError("SoundCloud profile not found");
    return parseUser(r.body);
}

UserProfile SoundCloud::verifyOAuth(std::string_view oauthToken, const CT& ct) {
    const std::string tok = extractOAuthToken(oauthToken);
    if (tok.empty()) throw alt::AltSourceError("Invalid SoundCloud oauth_token");
    const auto deadline = Clock::now() + kBudget;
    const auto r = api(std::format("{}/me", kApi), deadline, ct, tok);
    return parseUser(r.body);
}

Served SoundCloud::findByTrackId(int64_t trackId, std::string_view oauthToken, const CT& ct) {
    if (trackId <= 0) throw alt::AltSourceError("Invalid SoundCloud track id");
    const auto deadline = Clock::now() + kBudget;
    const auto r = api(std::format("{}/tracks/{}", kApi, trackId), deadline, ct, oauthToken);
    const json j = json::parse(r.body, nullptr, false);
    const auto c = candidateFromJson(j);
    if (!c) throw alt::AltSourceError("SoundCloud track not found");
    return serveCandidate(*c, deadline, ct, oauthToken);
}

void SoundCloud::hydratePlaylist(Playlist& playlist, const std::vector<int64_t>& missingIds,
                                 Clock::time_point deadline, const CT& ct, std::string_view oauthToken) {
    if (missingIds.empty()) return;
    std::unordered_map<int64_t, catalog::Track> resolved;
    for (size_t i = 0; i < missingIds.size() && Clock::now() < deadline; i += 50) {
        ct.throwIfCancellationRequested();
        std::string idsParam;
        const size_t end = std::min(i + 50, missingIds.size());
        for (size_t k = i; k < end; ++k) {
            if (!idsParam.empty()) idsParam += ',';
            idsParam += std::to_string(missingIds[k]);
        }
        try {
            const auto r = api(std::format("{}/tracks?ids={}", kApi, idsParam), deadline, ct, oauthToken);
            const json arr = json::parse(r.body, nullptr, false);
            if (!arr.is_array()) continue;
            for (const auto& item : arr) {
                if (auto c = candidateFromJson(item)) resolved[c->id] = trackFromCandidate(*c);
            }
        } catch (const yte::Exceptions::OperationCanceledException&) {
            throw;
        } catch (const std::exception& e) {
            ST_LOG_WARN("soundcloud", "playlist track hydration batch failed: {}", e.what());
        }
    }
    for (int64_t id : missingIds) {
        if (auto it = resolved.find(id); it != resolved.end()) {
            if (playlist.coverUrl.empty() && !it->second.album.images.empty())
                playlist.coverUrl = it->second.album.images.front().url;
            playlist.tracks.push_back(std::move(it->second));
        }
    }
}

ResolvedLink SoundCloud::resolveUrl(std::string_view url, std::string_view oauthToken, const CT& ct) {
    const auto deadline = Clock::now() + kBudget;
    const auto r = api(std::format("{}/resolve?url={}", kApi, http::urlEncode(url)), deadline, ct, oauthToken);
    const json j = json::parse(r.body, nullptr, false);
    if (!j.is_object()) throw alt::AltSourceError("Unexpected SoundCloud resolve response");
    const std::string kind = jstr(j, "kind");
    ResolvedLink out;
    if (kind == "track") {
        const auto c = candidateFromJson(j);
        if (!c) throw alt::AltSourceError("SoundCloud track unavailable");
        out.kind = ResolvedLink::Kind::Track;
        out.served = serveCandidate(*c, deadline, ct, oauthToken);
        return out;
    }
    if (kind == "playlist") {
        std::vector<int64_t> missing;
        out.kind = ResolvedLink::Kind::Playlist;
        out.playlist = playlistFromJson(j, &missing);
        hydratePlaylist(out.playlist, missing, deadline, ct, oauthToken);
        return out;
    }
    if (kind == "user") {
        out.kind = ResolvedLink::Kind::User;
        out.user = userFromJson(j);
        return out;
    }
    throw alt::AltSourceError("Unsupported SoundCloud link type");
}

Playlist SoundCloud::fetchPlaylist(std::string_view url, std::string_view oauthToken, const CT& ct) {
    const auto deadline = Clock::now() + kFetchBudget;
    const auto r = api(std::format("{}/resolve?url={}", kApi, http::urlEncode(url)), deadline, ct, oauthToken);
    std::vector<int64_t> missing;
    Playlist pl = parsePlaylist(r.body, &missing);
    hydratePlaylist(pl, missing, deadline, ct, oauthToken);
    return pl;
}

std::vector<catalog::Track> SoundCloud::fetchUserLikes(int64_t userId, std::string_view oauthToken, int maxItems,
                                                       const CT& ct) {
    if (userId <= 0) return {};
    const auto deadline = Clock::now() + kFetchBudget;
    std::vector<catalog::Track> all;
    std::string url = std::format("{}/users/{}/track_likes?limit=100", kApi, userId);
    while (!url.empty() && static_cast<int>(all.size()) < maxItems && Clock::now() < deadline) {
        ct.throwIfCancellationRequested();
        const auto r = api(url, deadline, ct, oauthToken);
        std::string nextHref;
        auto page = parseLikes(r.body, nextHref);
        if (page.empty()) break;
        for (auto& t : page) {
            if (static_cast<int>(all.size()) >= maxItems) break;
            all.push_back(std::move(t));
        }
        url = std::move(nextHref);
    }
    return all;
}

std::vector<Playlist> SoundCloud::fetchUserPlaylists(int64_t userId, std::string_view oauthToken, int maxLists,
                                                     const CT& ct) {
    if (userId <= 0) return {};
    const auto deadline = Clock::now() + kFetchBudget;
    const auto r = api(std::format("{}/users/{}/playlists?limit={}", kApi, userId, std::clamp(maxLists, 1, 50)),
                       deadline, ct, oauthToken);
    return parseUserPlaylists(r.body);
}

} // namespace st::youtube::soundcloud
