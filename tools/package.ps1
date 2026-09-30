﻿# Builds an AeroTube release, both editions:
#   dist\AeroTube-<version>-win64.zip    portable: the single self-contained exe (static CRT, static WebView2 loader,
#                                         all assets embedded) plus a short README.txt and the licenses
#   dist\AeroTube-<version>-setup.exe    the setup (src/setup, AeroTubeSetup.exe): its own window, per-user install,
#                                         the same exe inside as a sealed LZMS payload; /S for package managers
# each with a .sha256 next to it. The printed "sha256: <hex>" lines go into the GitHub release notes: the in-app
# updater (app/Updater) refuses a downloaded package whose SHA-256 is not among them. It updates installed and portable
# copies alike from the zip (the setup is never picked as the app).
#
#   powershell -ExecutionPolicy Bypass -File tools\package.ps1                      # build Release + package
#   powershell -ExecutionPolicy Bypass -File tools\package.ps1 -SkipBuild           # package the existing Release build
#   powershell -ExecutionPolicy Bypass -File tools\package.ps1 -BuildDir build\X    # another (Release) build folder
param([switch]$SkipBuild, [string]$BuildDir = 'build\Release')

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

$cm = Get-Content (Join-Path $root 'CMakeLists.txt') -Raw
if ($cm -notmatch 'project\(AeroTube VERSION ([0-9]+\.[0-9]+\.[0-9]+)') { throw 'version not found in CMakeLists.txt' }
$version = $Matches[1]

if (-not $SkipBuild) {
    # The setup target builds the app first and packs exactly that exe.
    & (Join-Path $root 'build.bat') Release AeroTubeSetup $BuildDir
    if ($LASTEXITCODE -ne 0) { throw "Release build failed ($LASTEXITCODE)" }
}

$bin = Join-Path $root "$BuildDir\bin"
$exe = Join-Path $bin 'AeroTube.exe'
$setupExe = Join-Path $bin 'AeroTubeSetup.exe'
foreach ($f in @($exe, $setupExe)) { if (-not (Test-Path $f)) { throw "missing $f (build first)" } }
# The setup carries the app it was built with: both must be this version (a stale setup would ship an old app).
$setupInfo = (Get-Item $setupExe).VersionInfo
if ($setupInfo.ProductName -ne 'AeroTube Setup' -or $setupInfo.ProductVersion -ne $version) {
    throw "AeroTubeSetup.exe is '$($setupInfo.ProductName)' $($setupInfo.ProductVersion), expected 'AeroTube Setup' $version"
}
if ((Get-Item $setupExe).LastWriteTime -lt (Get-Item $exe).LastWriteTime) { throw 'AeroTubeSetup.exe is older than AeroTube.exe (rebuild it)' }

$name = "AeroTube-$version-win64"
$dist = Join-Path $root 'dist'
$stage = Join-Path $dist $name
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
New-Item -ItemType Directory -Force -Path $stage | Out-Null
Copy-Item $exe $stage

$readme = @"
AeroTube $version (Windows x64, portable)
==========================================

No installation required: put AeroTube.exe in any folder and run it.

Requirements
- Windows 10 (1809+) or Windows 11, 64-bit.
- Optional Microsoft Edge WebView2 Runtime for YouTube Music sign-in (included on Windows 11;
  on Windows 10 install from https://developer.microsoft.com/microsoft-edge/webview2/).

First launch
- Pick a catalog: "Explore with YouTube Music" or "Explore with MusicBrainz". No account needed.
- Coming from Spotify? Choose "Import your Spotify library..." and pick Spotify's data archive
  (my_spotify_data.zip) to bring over liked songs, playlists, albums, and artists.
- Audio plays from matching YouTube recordings.

Where is your data?
- Settings, library, sessions, cache: %LOCALAPPDATA%\AeroTube
  (Sessions and Last.fm/ListenBrainz credentials are encrypted with Windows DPAPI.)
- Downloaded tracks: %LOCALAPPDATA%\AeroTube\downloads (offline playback inside the app).

Installer (optional)
- AeroTube-$version-setup.exe installs per user to %LOCALAPPDATA%\Programs\AeroTube and
  creates a Start Menu shortcut. No administrator permissions needed; shares the same settings
  and library with the portable edition.

Updates
- AeroTube checks GitHub releases up to once a day (Settings > About). "Download and install"
  downloads, verifies, and swaps the executable cleanly.

Uninstall
- Installed: Windows Settings > Apps > Installed apps > AeroTube > Uninstall.
- Portable: delete AeroTube.exe and %LOCALAPPDATA%\AeroTube.
"@
[System.IO.File]::WriteAllText((Join-Path $stage 'README.txt'), $readme, (New-Object System.Text.UTF8Encoding($false)))
# Licenses travel with the binary (BSD-4-Clause, OFL for embedded fonts). The setup carries the same files.
Copy-Item (Join-Path $root 'LICENSE') (Join-Path $stage 'LICENSE.txt')
Copy-Item (Join-Path $root 'THIRD_PARTY_NOTICES.md') (Join-Path $stage 'THIRD_PARTY_NOTICES.md')
Copy-Item (Join-Path $root 'assets\fonts\OFL.txt') (Join-Path $stage 'OFL.txt')

$zip = Join-Path $dist "$name.zip"
if (Test-Path $zip) { Remove-Item $zip -Force }
Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $zip

$setupName = "AeroTube-$version-setup.exe"
$setup = Join-Path $dist $setupName
Copy-Item $setupExe $setup -Force

# sha256sum format ("<hex>  <name>"), ASCII, next to each file; upload all four to the release.
$lines = @()
foreach ($f in @($zip, $setup)) {
    $hash = (Get-FileHash $f -Algorithm SHA256).Hash.ToLowerInvariant()
    $leaf = Split-Path $f -Leaf
    [System.IO.File]::WriteAllText("$f.sha256", "$hash  $leaf`n", (New-Object System.Text.ASCIIEncoding))
    Write-Output ("{0}  ({1:N0} bytes)" -f $f, (Get-Item $f).Length)
    Write-Output "$f.sha256"
    $lines += "sha256: $hash  $leaf"
}
Write-Output ''
Write-Output 'Release notes lines (the in-app updater verifies the zip against them):'
$lines | ForEach-Object { Write-Output $_ }
