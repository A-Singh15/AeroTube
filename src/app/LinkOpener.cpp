#include "app/AccessTier.h"
#include "app/LinkOpener.h"

#include "app/AppContext.h"
#include "app/Blends.h"
#include "app/PlaylistTransfer.h"
#include "app/Router.h"
#include "app/ServiceImport.h"
#include "app/SoundCloudAccount.h"
#include "app/Source.h"
#include "app/Together.h"
#include "core/I18n.h"
#include "core/Log.h"
#include "core/Utf.h"
#include "musicbrainz/MusicBrainz.h"
#include "player/Player.h"
#include "spotify/SpotifyApi.h"
#include "ui/Window.h"
#include "youtube/MatchService.h"
#include "ytmusic/Parse.h"

#ifdef _WIN32
#include <windows.h>
#else
#include "ui/Clipboard.h"
#endif

#include <chrono>
#include <cmath>
#include <utility>

namespace st::app {
namespace {

using links::Kind;
using links::Link;
using links::Service;

// A newer link supersedes one still being looked up (only the last paste plays).
Lifetime g_linkLife;

#ifdef _WIN32
std::wstring clipboardText() {
    HWND hwnd = ctx().window ? ctx().window->hwnd() : nullptr;
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT) || !OpenClipboard(hwnd)) return {};
    std::wstring out;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (const auto* p = static_cast<const wchar_t*>(GlobalLock(h))) {
            // A link is short: anything longer is a document, not something to open.
            const size_t n = wcsnlen(p, 4096);
            if (n < 4096) out.assign(p, n);
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return out;
}
#endif

// Plays `tracks` from `index` as the album `album` (or alone when the song isn't in it) and shows the album page.
void playInAlbum(const catalog::Track& track, const catalog::Album& album) {
    auto* p = ctx().player;
    if (!p) return;
    int index = -1;
    for (size_t i = 0; i < album.tracks.size(); ++i)
        if (album.tracks[i].id == track.id) index = static_cast<int>(i);
    if (index >= 0) p->playContext(album.tracks, index, {"album:" + album.id, toWide(album.name)});
    else p->playContext({track}, 0, {"link", L"Link"});
    const std::string albumId = !album.id.empty() ? album.id : track.album.id;
    if (!albumId.empty() && ctx().router) ctx().router->navigate({RouteKind::Album, albumId});
}

void openSpotifyTrack(const std::string& uri) {
    spotify::Api* api = source::activeApi();
    toast(L"Opening link…");
    struct Out {
        catalog::Track track;
        catalog::Album album;
    };
    async(Priority::High, g_linkLife.ref(),
          [api, uri] {
              Out o;
              spotify::Api* s = source::publicSpotifyApi(api, {});
              o.track = s->track(uri);
              if (!o.track.album.id.empty()) {
                  try {
                      o.album = s->album(o.track.album.id);
                  } catch (const std::exception& e) {
                      ST_LOG_WARN("links", "album of {} not loaded: {}", uri, e.what());
                  }
              }
              return o;
          },
          [uri](Result<Out> r) {
              if (!r) {
                  ST_LOG_WARN("links", "Spotify track {} not opened: {}", uri, r.errorMessage());
                  toast(L"Couldn't find this song on Spotify", true);
                  return;
              }
              playInAlbum(r->track, r->album);
          });
}

void openSoundCloudLink(const std::string& urlOrUser, Kind kind) {
    if (kind == Kind::SoundCloudUser) {
        if (auto* sc = ctx().soundcloud) {
            toast(L"Connecting SoundCloud profile…");
            sc->connect(urlOrUser, [](bool ok, std::wstring msg) {
                if (ok) toast(i18n::format(L"Connected to SoundCloud as {} — AeroTube Pro unlocked!", {msg}));
                else toast(std::move(msg), true);
            });
        }
        return;
    }
    auto* matcher = ctx().matcher;
    if (!matcher) return;
    toast(L"Opening SoundCloud link…");
    youtube::soundcloud::SoundCloud* client = &matcher->soundCloudClient();
    const std::string token = ctx().soundcloud ? ctx().soundcloud->oauthToken() : std::string{};
    async(
        Priority::High, g_linkLife.ref(),
        [client, urlOrUser, token] { return client->resolveUrl(urlOrUser, token); },
        [](Result<youtube::soundcloud::ResolvedLink> r) {
            if (!r) {
                ST_LOG_WARN("links", "SoundCloud link failed: {}", r.errorMessage());
                toast(L"Couldn't open SoundCloud link: " + toWide(r.errorMessage()), true);
                return;
            }
            using RL = youtube::soundcloud::ResolvedLink;
            if (r->kind == RL::Kind::Track) {
                catalog::Track track = youtube::soundcloud::trackFromCandidate(r->served.track);
                if (auto* p = ctx().player) p->playContext({std::move(track)}, 0, {"link", L"SoundCloud"});
                return;
            }
            if (r->kind == RL::Kind::Playlist) {
                if (r->playlist.tracks.empty()) {
                    toast(L"This SoundCloud playlist has no playable tracks.", true);
                    return;
                }
                if (!tier::unlocked() && static_cast<int>(ctx().library.playlists().size()) >= tier::kDemoPlaylistLimit) {
                    tier::requireUnlocked(L"SoundCloud Playlist Import");
                    return;
                }
                const std::wstring name = toWide(r->playlist.title.empty() ? "SoundCloud playlist" : r->playlist.title);
                const std::string plId = ctx().library.createPlaylist(name);
                if (!r->playlist.description.empty())
                    ctx().library.setPlaylistDescription(plId, toWide(r->playlist.description));
                ctx().library.addToPlaylist(plId, r->playlist.tracks);
                ctx().library.saveIfDirty(true);
                toast(i18n::format(L"Imported \"{}\" ({} tracks)", {name, std::to_wstring(r->playlist.tracks.size())}));
                if (ctx().router) ctx().router->navigate({RouteKind::Playlist, plId});
                return;
            }
            if (r->kind == RL::Kind::User && !r->user.username.empty() && ctx().soundcloud) {
                ctx().soundcloud->connect(r->user.username, [](bool ok, std::wstring msg) {
                    if (ok) toast(i18n::format(L"Connected to SoundCloud as {} — AeroTube Pro unlocked!", {msg}));
                    else toast(std::move(msg), true);
                });
            }
        });
}

void openMbRecording(const std::string& id) {
    toast(L"Opening link…");
    struct Out {
        catalog::Track track;
        catalog::Album album;
    };
    async(Priority::High, g_linkLife.ref(),
          [id] {
              Out o;
              o.track = mb::recording(id);
              if (!o.track.album.id.empty()) {
                  try {
                      o.album = mb::album(o.track.album.id);
                  } catch (const std::exception& e) {
                      ST_LOG_WARN("links", "album of recording {} not loaded: {}", id, e.what());
                  }
              }
              return o;
          },
          [id](Result<Out> r) {
              if (!r) {
                  ST_LOG_WARN("links", "MusicBrainz recording {} not opened: {}", id, r.errorMessage());
                  toast(L"Couldn't find this recording on MusicBrainz", true);
                  return;
              }
              playInAlbum(r->track, r->album);
          });
}

void openMbRelease(const std::string& id) {
    async(Priority::High, g_linkLife.ref(), [id] { return mb::releaseGroupOfRelease(id); },
          [id](Result<std::string> r) {
              if (!r || r->empty()) {
                  ST_LOG_WARN("links", "release {} has no release group: {}", id, r ? "empty" : r.errorMessage());
                  toast(L"Couldn't find this album on MusicBrainz", true);
                  return;
              }
              if (ctx().router) ctx().router->navigate({RouteKind::Album, *r});
          });
}

// The video as a song: title / artist from the video, its thumbnails as the cover, and the video pinned as the match
// so the player (and "Yanlış eşleşme?", downloads) use exactly this upload.
void openYouTubeVideo(const std::string& videoId) {
    auto* matcher = ctx().matcher;
    if (!matcher) return;
    toast(L"Opening link…");
    struct Out {
        catalog::Track track;
        youtube::Match match;
        bool live = false;
    };
    async(Priority::High, g_linkLife.ref(),
          [matcher, videoId] {
              const auto video = matcher->client().videos().get(videoId);
              Out o;
              o.live = video.isLive();
              const auto song = links::videoSong(video.title(), video.author().channelTitle());
              auto& t = o.track;
              t.id = "yt:" + videoId;
              t.videoId = videoId;
              t.name = song.title;
              t.artists.push_back({"", song.artist});
              if (video.duration())
                  t.durationMs = static_cast<int>(video.duration()->count());
              // 16:9 frames only: a letterboxed 4:3 thumbnail would show its black bars in the square cover.
              for (const auto& th : video.thumbnails()) {
                  const auto& res = th.resolution();
                  if (res.height() <= 0 || std::abs(static_cast<double>(res.width()) / res.height() - 16.0 / 9.0) > 0.1)
                      continue;
                  t.album.images.push_back({th.url(), res.width(), res.height()});
              }
              if (t.album.images.empty())
                  t.album.images.push_back({"https://i.ytimg.com/vi/" + videoId + "/mqdefault.jpg", 320, 180});
              auto& m = o.match;
              m.videoId = videoId;
              m.title = video.title();
              m.channel = video.author().channelTitle();
              m.durationSec = t.durationMs / 1000;
              m.score = 100;
              m.manual = true;
              m.thumbnailUrl = t.album.images.front().url;
              return o;
          },
          [matcher, videoId](Result<Out> r) {
              if (!r) {
                  ST_LOG_WARN("links", "YouTube video {} not opened: {}", videoId, r.errorMessage());
                  toast(L"Couldn't open this YouTube video", true);
                  return;
              }
              if (r->live) {
                  toast(L"Live streams can't be played", true);
                  return;
              }
              matcher->pin(r->track.id, r->match);
              if (auto* p = ctx().player) p->playContext({r->track}, 0, {"link", L"YouTube link"});
          });
}

} // namespace

std::wstring linkLabel(const Link& link) {
    const std::wstring service = svc::serviceName(link.service);   // Deezer / Apple Music / TIDAL
    switch (link.kind) {
    case Kind::None: return {};
    case Kind::SpotifyTrack: return L"Spotify song";
    case Kind::SpotifyAlbum: return L"Spotify album";
    case Kind::SpotifyPlaylist: return L"Spotify playlist";
    case Kind::SpotifyArtist: return L"Spotify artist";
    case Kind::SpotifyShow: return L"Spotify podcast";
    case Kind::SpotifyUser: return L"Spotify profile";
    case Kind::YouTubeVideo: return L"YouTube video";
    case Kind::YouTubePlaylist: return L"YouTube playlist";
    case Kind::YtmAlbum: return L"YouTube Music album";
    case Kind::YtmArtist: return L"YouTube Music artist";
    case Kind::MbReleaseGroup:
    case Kind::MbRelease: return L"MusicBrainz album";
    case Kind::MbArtist: return L"MusicBrainz artist";
    case Kind::MbRecording: return L"MusicBrainz recording";
    case Kind::JamInvite: return L"Listen together invite";
    case Kind::BlendInvite: return L"Blend invite";
    case Kind::ServicePlaylist: return i18n::format(L"{} playlist", {service});
    case Kind::ServiceAlbum: return i18n::format(L"{} album", {service});
    case Kind::ServiceTrack: return i18n::format(L"{} song", {service});
    case Kind::ServiceShortLink: return i18n::format(L"{} link", {service});
    case Kind::SoundCloudTrack: return L"SoundCloud track";
    case Kind::SoundCloudPlaylist: return L"SoundCloud playlist";
    case Kind::SoundCloudUser: return L"SoundCloud profile";
    case Kind::Unsupported: break;
    }
    return L"Unsupported link";
}

std::wstring linkAction(const Link& link) {
    switch (link.kind) {
    case Kind::SpotifyTrack:
    case Kind::ServiceTrack:
    case Kind::MbRecording: return L"Play song";
    case Kind::ServicePlaylist: return L"Import as a local playlist";
    case Kind::ServiceAlbum: return L"Open album";
    case Kind::ServiceShortLink: return L"Open link";
    case Kind::YouTubeVideo: return L"Play the video as a song";
    case Kind::YouTubePlaylist: return source::ytmMode() ? L"Open playlist" : L"Import as a local playlist";
    case Kind::SpotifyAlbum:
    case Kind::MbReleaseGroup:
    case Kind::YtmAlbum:
    case Kind::MbRelease: return L"Open album";
    case Kind::SpotifyPlaylist: return L"Open playlist";
    case Kind::SpotifyArtist:
    case Kind::YtmArtist:
    case Kind::MbArtist: return L"Open artist";
    case Kind::JamInvite: return L"Join the session";
    case Kind::BlendInvite: return L"Join a Blend";
    case Kind::SpotifyShow: return L"Open podcast";
    case Kind::SpotifyUser: return L"Open profile";
    case Kind::SoundCloudTrack: return L"Play SoundCloud track";
    case Kind::SoundCloudPlaylist: return L"Import SoundCloud playlist";
    case Kind::SoundCloudUser: return L"Connect SoundCloud profile";
    case Kind::None:
    case Kind::Unsupported: break;
    }
    return {};
}

const char* linkIcon(const Link& link) {
    switch (link.service) {
    case Service::Spotify: return "spotify-link";
    case Service::YouTube: return "youtube-source";
    case Service::AeroTube: return "users";
    default: return "link";
    }
}

bool linkNeedsSpotify(const Link& link) {
    if (link.service != Service::Spotify || link.kind == Kind::Unsupported || source::loggedIn()) return false;
    return link.kind == Kind::SpotifyShow || link.kind == Kind::SpotifyUser;
}

bool openLink(const Link& link) {
    if (!link) return false;
    g_linkLife.renew();
    // An invite link is the session's key: never logged.
    const bool invite = link.kind == Kind::JamInvite || link.kind == Kind::BlendInvite;
    ST_LOG_INFO("links", "open kind {} id {}", static_cast<int>(link.kind), invite ? std::string("(invite)") : link.id);
    if (link.kind == Kind::JamInvite) {
        if (!together::join(link.id)) toast(L"This invite is broken or wasn't copied completely", true);
        return true;
    }
    if (link.kind == Kind::BlendInvite) {
        if (!blends::openInvite(link.id)) toast(L"This Blend invite is broken or was copied incompletely", true);
        return true;
    }
    if (link.kind == Kind::Unsupported && link.service == Service::AeroTube) {
        toast(L"This AeroTube link can't be opened", true);
        return true;
    }
    if (link.kind == Kind::Unsupported && !svc::serviceName(link.service).empty()) {   // Deezer / Apple Music / TIDAL
        toast(i18n::format(L"This {} link can't be opened. Playlist, album and song links are supported.",
                           {svc::serviceName(link.service)}),
              true);
        return true;
    }
    if (link.kind == Kind::Unsupported) {
        toast(L"This link can't be opened. Song, album, playlist, artist, podcast and profile links are supported.", true);
        return true;
    }
    if (linkNeedsSpotify(link)) {
        toast(L"Connect to Spotify to open Spotify links", true);
        return true;
    }
    auto* router = ctx().router;
    switch (link.kind) {
    case Kind::SpotifyAlbum:
        if (router) router->navigate({RouteKind::Album, link.spotifyUri()});
        break;
    case Kind::SpotifyPlaylist:
        if (router) router->navigate({RouteKind::Playlist, link.spotifyUri()});
        break;
    case Kind::SpotifyArtist:
        if (router) router->navigate({RouteKind::Artist, link.spotifyUri()});
        break;
    case Kind::SpotifyShow:   // Podcastler resolves it to its public feed (app/PodcastsSpotify)
        if (router) router->navigate({RouteKind::Podcasts, link.spotifyUri()});
        break;
    case Kind::SpotifyUser:
        if (router) router->navigate({RouteKind::Profile, link.spotifyUri()});
        break;
    case Kind::SpotifyTrack: openSpotifyTrack(link.spotifyUri()); break;
    case Kind::YouTubeVideo: openYouTubeVideo(link.id); break;
    case Kind::YouTubePlaylist:
        // With YouTube Music as the catalog the list opens as its page (which can still copy it into a local list).
        if (source::ytmMode() && router) router->navigate({RouteKind::Playlist, ytm::playlistId(link.id)});
        else transfer::importYouTubePlaylist(link.id);
        break;
    case Kind::YtmAlbum:
        if (router) router->navigate({RouteKind::Album, ytm::albumId(link.id)});
        break;
    case Kind::YtmArtist:
        if (router) router->navigate({RouteKind::Artist, ytm::artistId(link.id)});
        break;
    case Kind::MbReleaseGroup:
        if (router) router->navigate({RouteKind::Album, link.id});
        break;
    case Kind::MbRelease: openMbRelease(link.id); break;
    case Kind::MbArtist:
        if (router) router->navigate({RouteKind::Artist, link.id});
        break;
    case Kind::MbRecording: openMbRecording(link.id); break;
    case Kind::ServicePlaylist:
    case Kind::ServiceAlbum:
    case Kind::ServiceTrack:
    case Kind::ServiceShortLink: transfer::openServiceLink(link); break;
    case Kind::SoundCloudTrack:
    case Kind::SoundCloudPlaylist:
    case Kind::SoundCloudUser: openSoundCloudLink(link.id, link.kind); break;
    case Kind::JamInvite:
    case Kind::BlendInvite:
    case Kind::None:
    case Kind::Unsupported: break;
    }
    return true;
}

bool openClipboardLink() {
#ifdef _WIN32
    const std::wstring text = clipboardText();
    if (text.empty()) return false;
    return openLink(links::parse(std::wstring_view(text)));
#else
    // Linux: another program may own the clipboard, so its text comes later (ui/Clipboard); the key is taken either
    // way and a text that is no link does nothing.
    ui::clipboard::readText(ctx().window, [](std::wstring text) {
        if (text.empty() || text.size() >= 4096) return;   // a link is short: anything longer is a document
        openLink(links::parse(std::wstring_view(text)));
    });
    return true;
#endif
}

} // namespace st::app
