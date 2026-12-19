<div align="center">

<img src="assets/logo/logo-mark.svg" width="84" alt="AeroTube logo" />

# AeroTube

**Fast, native C++20 music player for macOS, Android, Linux, and Windows.**

[![Release](https://img.shields.io/github/v/release/A-Singh15/AeroTube?style=flat-square&color=DDFF47&labelColor=0F0D0B)](https://github.com/A-Singh15/AeroTube/releases/latest)
[![Platform](https://img.shields.io/badge/macOS%20%7C%20Android%20%7C%20Linux%20%7C%20Windows-DDFF47?style=flat-square&labelColor=0F0D0B)](https://github.com/A-Singh15/AeroTube/releases)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-DDFF47?style=flat-square&labelColor=0F0D0B)](docs/DEVELOPMENT.md)
[![License](https://img.shields.io/badge/license-BSD--4--Clause-DDFF47?style=flat-square&labelColor=0F0D0B)](LICENSE)

[**Releases**](https://github.com/A-Singh15/AeroTube/releases/latest) ·
[**Website**](https://a-singh15.github.io/AeroTube/) ·
[**Development**](docs/DEVELOPMENT.md) ·
[**Changelog**](CHANGELOG.md)

</div>

---

AeroTube streams your music cleanly in a native hardware-accelerated UI (Direct2D, Cairo, Skia) — no Electron, no telemetry, zero servers of our own.

## Features

- **Setup Wizard & Spotify Sign-In** — Connect via Spotify `sp_dc` cookie or browser window, import public playlists by Spotify ID/URL, or load `my_spotify_data.zip`.
- **SoundCloud Connect** — Connect your SoundCloud handle or encrypted `oauth_token`, import Likes & Playlists, play `soundcloud.com` / `on.soundcloud.com` links directly, and use standalone SoundCloud fallback audio.
- **Demo Free & AeroTube Pro** — Start browsing YouTube Music or MusicBrainz right away (`Data saver` quality, up to 3 playlists). Connect any account (Spotify, SoundCloud, YouTube Music, Last.fm, or ListenBrainz) to unlock **AeroTube Pro**:
  - High & Max audio streaming, offline downloads, and song caching
  - 10-band equalizer, AutoEq headphone correction, Crossfeed, Crossfade, and AutoMix
  - Synced & word-by-word lyrics, Music Video mode, full-screen Visualizer
  - Chromecast/DLNA/Sonos casting, Phone Remote control, Listen Together, and Blend

## Downloads

Grab the latest release builds from the [Releases page](https://github.com/A-Singh15/AeroTube/releases/latest):

- **macOS (Apple Silicon)**: `AeroTube-<version>-arm64.dmg`
- **Android (arm64-v8a)**: `AeroTube-<version>-android.apk`
- **Linux (`x86_64`)**: `.deb`, `.flatpak`, `.AppImage`
- **Windows (`x64`)**: `AeroTube-<version>-setup.exe` / portable `.zip`

## Build from source

See [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md) for prerequisites and full instructions.

- **macOS**: `./build-mac.sh Release && packaging/macos/bundle-app.sh build/mac-release`
- **Android**: `tools/build-android.sh all Release`
- **Linux**: `cmake -S . -B build/release -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build/release`
- **Windows**: `build.bat Release`

## Author

**Aaron Singh** ([AaronS](https://aarons.vercel.app/)) — [GitHub (`A-Singh15`)](https://github.com/A-Singh15) · [X (`@itsaaronsi`)](https://x.com/itsaaronsi) · [aarons.vercel.app](https://aarons.vercel.app/)

## License

[BSD 4-Clause](LICENSE)
