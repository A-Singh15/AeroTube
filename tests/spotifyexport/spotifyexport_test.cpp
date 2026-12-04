// spotifyexport_test: offline checks for Spotify's data export and public Spotify ID reader (app/SpotifyExport).
//
//   parse     : YourLibrary.json (liked songs, albums, artists; rows without a name left out), PlaylistN.json (name,
//               description, songs, a local file's URI, episodes counted as skipped, addedDate), other names and broken
//               JSON refused
//   localSong : spotify:local: URIs (URL-encoded parts, the length, no title = none)
//   read      : my_spotify_data.zip (fixtures/), the unpacked folder, a single .json, nothing usable = an error
//   distinct  : a song liked and in a playlist is matched once; the rows point at it
//
// Everything runs in a temp folder: the user's profile is never touched.
#include "app/SpotifyExport.h"

#include "../TestEnv.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace st::app;
namespace fs = std::filesystem;
namespace se = st::app::spotify_export;

static int g_failures = 0;
static void check(bool ok, const char* what) {
    std::printf("  [%s] %s\n", ok ? " OK " : "FAIL", what);
    if (!ok) ++g_failures;
}

static void writeFile(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
}

static std::string readFile(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

static const char* kLibrary = R"({
  "tracks": [
    {"artist": "Daft Punk", "album": "Discovery", "track": "One More Time", "uri": "spotify:track:0DiWol3AO6WpXZgp0goxAV"},
    {"artist": "Tarkan", "album": "Ölürüm Sana", "track": "Şımarık", "uri": "spotify:track:5W3cjX2J3tjhG8zb6u0qHn"},
    {"artist": "Nobody", "album": "Nothing", "track": "", "uri": "spotify:track:000000000000000000000"}
  ],
  "albums": [{"artist": "Daft Punk", "album": "Discovery", "uri": "spotify:album:2noRn2Aes5aoNVsU6iWThc"}],
  "shows": [], "episodes": [], "bannedTracks": [],
  "artists": [{"name": "Daft Punk", "uri": "spotify:artist:4tZwfgrHOc3mvqYlEYSvVi"}, {"name": "", "uri": "spotify:artist:x"}],
  "bannedArtists": [], "other": []
})";

static const char* kPlaylists = R"({
  "playlists": [
    {"name": "Yol", "lastModifiedDate": "2024-05-03", "description": "Uzun yol için", "numberOfFollowers": 0, "items": [
      {"track": {"trackName": "One More Time", "artistName": "Daft Punk", "albumName": "Discovery",
                 "trackUri": "spotify:track:0DiWol3AO6WpXZgp0goxAV"},
       "episode": null, "audiobook": null, "localTrack": null, "addedDate": "2024-05-01"},
      {"track": null, "episode": {"episodeName": "Bölüm 1", "showName": "Bir Podcast", "episodeUri": "spotify:episode:1"},
       "audiobook": null, "localTrack": null, "addedDate": "2024-05-02"},
      {"track": null, "episode": null, "audiobook": null,
       "localTrack": {"uri": "spotify:local:Bar%C4%B1%C5%9F+Man%C3%A7o:Sar%C4%B1+Bal:G%C3%BCl%C3%BCm+Benim:245"},
       "addedDate": "2024-05-03"}
    ]},
    {"name": "", "lastModifiedDate": "2024-01-01", "items": [], "numberOfFollowers": 0}
  ]
})";

static void testParse() {
    std::printf("parse\n");
    se::Library lib;
    check(se::parse("Spotify Account Data/YourLibrary.json", kLibrary, lib), "YourLibrary.json read");
    check(lib.liked.size() == 2, "two liked songs (the one without a title left out)");
    check(lib.liked.size() == 2 && lib.liked[1].title == "Şımarık" && lib.liked[1].artists == std::vector<std::string>{"Tarkan"} &&
              lib.liked[1].album == "Ölürüm Sana" && lib.liked[1].serviceId == "spotify:track:5W3cjX2J3tjhG8zb6u0qHn",
          "a liked song's title, artist, album and URI");
    check(lib.albums.size() == 1 && lib.albums[0].title == "Discovery" && lib.albums[0].artist == "Daft Punk",
          "the saved album");
    check(lib.artists.size() == 1 && lib.artists[0].name == "Daft Punk", "the followed artist (no nameless one)");
    check(lib.documents == 1, "one document");

    check(se::parse("PLAYLIST1.json", kPlaylists, lib), "Playlist1.json read (any case)");
    check(lib.playlists.size() == 1, "one playlist (the empty nameless one left out)");
    if (lib.playlists.size() == 1) {
        const auto& p = lib.playlists[0];
        check(p.name == "Yol" && p.description == "Uzun yol için", "its name and description");
        check(p.songs.size() == 2 && p.skipped == 1, "two songs, the episode skipped");
        check(p.songs.size() == 2 && p.songs[0].addedAt == 1714521600, "addedDate as midnight UTC");
        check(p.songs.size() == 2 && p.songs[1].title == "Gülüm Benim" && p.songs[1].artists.size() == 1 &&
                  p.songs[1].artists[0] == "Barış Manço" && p.songs[1].album == "Sarı Bal" && p.songs[1].durationMs == 245000 &&
                  p.songs[1].serviceId.empty(),
              "the local file: decoded title, artist, album and length, no URI");
    }
    check(lib.documents == 2 && lib.playlistSongs() == 2 && !lib.empty(), "two documents, two playlist songs");

    se::Library other;
    check(!se::parse("StreamingHistory_music_0.json", "[]", other), "the listening history is not a library document");
    check(!se::parse("Playlist.json", kPlaylists, other) && !se::parse("PlaylistA.json", kPlaylists, other),
          "Playlist.json / PlaylistA.json are not playlist documents");
    check(!se::parse("YourLibrary.json", "{\"tracks\": [", other), "broken JSON refused");
    check(!se::parse("YourLibrary.json", "{\"userName\": \"x\"}", other), "a document without tracks / albums / artists refused");
    check(!se::parse("Playlist2.json", "{\"items\": []}", other), "a playlist document without \"playlists\" refused");
    check(other.empty() && other.documents == 0, "nothing added by the refused ones");
}

static void testLocalSong() {
    std::printf("localSong\n");
    const auto a = se::localSong("spotify:local:Daft+Punk:Discovery:One+More+Time:320");
    check(a && a->title == "One More Time" && a->artists.size() == 1 && a->artists[0] == "Daft Punk" && a->album == "Discovery" &&
              a->durationMs == 320000,
          "title, artist, album, length");
    const auto b = se::localSong("spotify:local:::Only+A+Title:");
    check(b && b->title == "Only A Title" && b->artists.empty() && b->album.empty() && b->durationMs == 0,
          "only a title: no artist, no length");
    const auto c = se::localSong("spotify:local:A%3AB:Album:Song%2B1:61");
    check(c && c->artists.size() == 1 && c->artists[0] == "A:B" && c->title == "Song+1", "encoded ':' and '+' kept");
    check(!se::localSong("spotify:local:Artist:Album::100"), "no title: none");
    check(!se::localSong("spotify:track:0DiWol3AO6WpXZgp0goxAV"), "not a local URI: none");
}

static void testRead(const fs::path& tmp) {
    std::printf("read\n");
    const fs::path zip = fs::path(ST_SPOTIFYEXPORT_FIXTURES) / "my_spotify_data.zip";
    try {
        const auto lib = se::read({zip});
        check(lib.documents == 2, "the zip: two library documents");
        check(lib.otherFiles == 1, "the zip: the listening history counted as another file (the PDF not at all)");
        check(lib.liked.size() == 2 && lib.playlists.size() == 1 && lib.albums.size() == 1 && lib.artists.size() == 1,
              "the zip: liked songs, the playlist, the album, the artist");
    } catch (const std::exception& e) {
        std::printf("    %s\n", e.what());
        check(false, "the zip read");
    }

    const fs::path folder = tmp / "unpacked" / "Spotify Account Data";
    writeFile(folder / "YourLibrary.json", kLibrary);
    writeFile(folder / "Playlist1.json", kPlaylists);
    writeFile(folder / "Userdata.json", "{\"username\": \"someone\"}");
    try {
        const auto lib = se::read({tmp / "unpacked"});
        check(lib.documents == 2 && lib.otherFiles == 1 && lib.liked.size() == 2 && lib.playlists.size() == 1,
              "the unpacked folder (subfolders too)");
    } catch (const std::exception& e) {
        std::printf("    %s\n", e.what());
        check(false, "the unpacked folder read");
    }
    try {
        const auto lib = se::read({folder / "Playlist1.json"});
        check(lib.documents == 1 && lib.liked.empty() && lib.playlists.size() == 1, "a single playlist .json");
    } catch (const std::exception& e) {
        std::printf("    %s\n", e.what());
        check(false, "a single .json read");
    }
    bool threw = false;
    try {
        (void)se::read({folder / "Userdata.json"});
    } catch (const std::runtime_error&) {
        threw = true;
    }
    check(threw, "nothing usable: an error");
    threw = false;
    writeFile(tmp / "broken.zip", "PK\x03\x04 not a zip at all");
    try {
        (void)se::read({tmp / "broken.zip"});
    } catch (const std::runtime_error&) {
        threw = true;
    }
    check(threw, "a damaged zip: an error");
}

static void testDistinct() {
    std::printf("distinct\n");
    se::Library lib;
    se::parse("YourLibrary.json", kLibrary, lib);
    se::parse("Playlist1.json", kPlaylists, lib);
    std::vector<size_t> liked;
    std::vector<std::vector<size_t>> playlists;
    const auto songs = se::distinctSongs(lib, liked, playlists);
    check(songs.size() == 3, "three distinct songs (One More Time once)");
    check(liked.size() == 2 && liked[0] == 0 && liked[1] == 1, "the liked rows, in order, first");
    check(playlists.size() == 1 && playlists[0].size() == 2 && playlists[0][0] == 0 && playlists[0][1] == 2,
          "the playlist's rows point at the same song and at the local file");
    // A local file and a song with the same name and artist in two playlists: one song, case aside.
    se::Library two;
    se::Playlist a, b;
    a.name = "A";
    b.name = "B";
    a.songs.push_back(*se::localSong("spotify:local:Artist:Album:Song:100"));
    b.songs.push_back(*se::localSong("spotify:local:ARTIST::song:"));
    two.playlists = {a, b};
    const auto s2 = se::distinctSongs(two, liked, playlists);
    check(s2.size() == 1 && playlists.size() == 2 && playlists[1][0] == 0 && liked.empty(), "local files by title + artist");
}

static void testPublicSpotify() {
    std::printf("publicSpotify:\n");
    const std::string userHtml =
        "<a href=\"/playlist/37i9dQZF1DXcBWIGoYBM5M\">A</a>"
        "<a href=\"https://open.spotify.com/playlist/37i9dQZF1DXcBWIGoYBM5M?si=abc\">Dup</a>"
        "<a href=\"spotify:playlist:11223344556677889900Aa\">B</a>"
        "<a href=\"/playlist/short\">Invalid</a>";
    const auto ids = se::extractUserPlaylistIds(userHtml);
    check(ids.size() == 2 && ids[0] == "37i9dQZF1DXcBWIGoYBM5M" && ids[1] == "11223344556677889900Aa",
          "extractUserPlaylistIds dedupes and validates 22-char base62 IDs");

    const std::string playlistHtml =
        "<html><script id=\"__NEXT_DATA__\" type=\"application/json\">"
        "{\"props\":{\"pageProps\":{\"state\":{\"data\":{\"entity\":{"
        "\"type\":\"playlist\",\"title\":\"Road Trip\",\"trackList\":["
        "{\"title\":\"VOGUE\",\"subtitle\":\"Don Toliver,\xc2\xa0Tame Impala\",\"duration\":187000,\"uri\":\"spotify:track:0KZi2EIPlUGzm75Mcp9MGo\"},"
        "{\"title\":\"\",\"subtitle\":\"Nobody\"}"
        "]}}}}}}</script></html>";
    se::Library lib;
    check(se::parseEmbedPage(playlistHtml, lib) && lib.playlists.size() == 1, "parseEmbedPage playlist ok");
    check(lib.playlists[0].name == "Road Trip" && lib.playlists[0].songs.size() == 1 && lib.playlists[0].skipped == 1,
          "parseEmbedPage playlist skips empty rows");
    check(lib.playlists[0].songs[0].artists.size() == 2 && lib.playlists[0].songs[0].artists[0] == "Don Toliver" &&
              lib.playlists[0].songs[0].artists[1] == "Tame Impala",
          "parseEmbedPage normalizes NBSP and splits artists");

    const std::string albumHtml =
        "<html><script id=\"__NEXT_DATA__\" type=\"application/json\">"
        "{\"props\":{\"pageProps\":{\"state\":{\"data\":{\"entity\":{"
        "\"type\":\"album\",\"title\":\"Discovery\",\"subtitle\":\"Daft Punk\",\"uri\":\"spotify:album:2noRn2Aes5aoNVsU6iWThc\""
        "}}}}}}</script></html>";
    check(se::parseEmbedPage(albumHtml, lib) && lib.albums.size() == 1 && lib.albums[0].title == "Discovery" &&
              lib.albums[0].artist == "Daft Punk",
          "parseEmbedPage album ok");

    const std::string trackHtml =
        "<html><script id=\"__NEXT_DATA__\" type=\"application/json\">"
        "{\"props\":{\"pageProps\":{\"state\":{\"data\":{\"entity\":{"
        "\"type\":\"track\",\"title\":\"Never Gonna Give You Up\",\"artists\":[{\"name\":\"Rick Astley\"}],\"duration\":213560,\"uri\":\"spotify:track:4uLU6hMCjMI75M1A2tKUQC\""
        "}}}}}}</script></html>";
    check(se::parseEmbedPage(trackHtml, lib) && lib.liked.size() == 1 && lib.liked[0].artists.size() == 1 &&
              lib.liked[0].artists[0] == "Rick Astley",
          "parseEmbedPage track ok");

    se::Library bad;
    check(!se::parseEmbedPage("<html>not found</html>", bad), "parseEmbedPage rejects HTML without __NEXT_DATA__");
}

int main() {
    st::testenv::utf8Console();
    const fs::path tmp = st::testenv::tempDir() / ("aerotube-spotifyexport-" + std::to_string(st::testenv::pid()));
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp);
    st::testenv::setEnv("AEROTUBE_DATA_DIR", tmp / "data");

    testParse();
    testLocalSong();
    testRead(tmp);
    testDistinct();
    testPublicSpotify();

    fs::remove_all(tmp, ec);
    std::printf("\n%s (%d failure(s))\n", g_failures == 0 ? "ALL OK" : "FAILED", g_failures);
    return g_failures == 0 ? 0 : 1;
}
