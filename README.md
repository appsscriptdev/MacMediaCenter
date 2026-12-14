<p align="center">
  <img src="resources/AppIcon.png" width="112" alt="Mac Media Center Icon" />
</p>

# Mac Media Center (v1.0.0)

A standalone, zero-backend native macOS media center written in C++20 and Objective-C++17 with Metal rendering and Apple Silicon VideoToolbox hardware decoding.

Mac Media Center connects directly to your own Google Drive via local Desktop OAuth 2.0 (PKCE) — no backend server, Firebase, or third-party relay required.

## Key Features

- **Cinematic 10-Foot Fullscreen UI**: Metal-backed Dear ImGui interface with a full-bleed hero billboard, horizontal Continue Watching / Movies / TV Shows swimlanes, season/episode browser, and an auto-hiding gradient player HUD.
- **Direct Google Drive Streaming**: Streams personal video files (`.mkv`, `.mp4`, `.mov`, `.avi`, `.webm`, etc.) directly from Google Drive using `libmpv` with `hwdec=videotoolbox` and automatic mid-playback OAuth token refresh.
- **Automated Setup Wizard**: 1-click import of Google Cloud `client_secret_*.json` from `~/Downloads`, Smart Paste detection, native macOS file pickers, and browser-based Google Drive folder selection.
- **Local SQLite Library & TMDB Metadata**: Recursively indexes authorized Google Drive folders into `~/Library/Application Support/MacMediaCenter/library.db`, pairs external subtitles (`.srt`, `.ass`, `.ssa`, `.vtt`), and caches TMDB posters & widescreen backdrops locally.
- **Encrypted Local Credential Vault**: Stores OAuth tokens and API keys in an AES-256-GCM encrypted local vault (`vault.enc`, `0600`) without triggering repeated macOS Keychain prompts on local rebuilds.
- **Bluetooth Controller Support**: Full SDL2 HIDAPI support for Xbox 360 / One / Series, Nintendo Switch Pro / Joy-Con, PlayStation DualShock / DualSense, and 8BitDo controllers.
- **Embedded BitTorrent Transfer Manager**: Optional client powered by `libtorrent-rasterbar` for staging, organizing, and uploading **personal, user-owned, Creative Commons, and public-domain** `.torrent` / magnet distributions to your Google Drive, followed by automatic local cache cleanup.

## Prerequisites (Homebrew)

```bash
brew install cmake ninja sdl2 mpv curl sqlite openssl nlohmann-json pkg-config libtorrent-rasterbar
```

## Build & Test

```bash
cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
./build/macmediacenter_tests
```

Launch the app:
```bash
open build/MacMediaCenter.app
```

## First-Time Setup

1. **Google Cloud Console**:
   - Enable **Google Drive API** and **Google Picker API**.
   - Create an **OAuth 2.0 Client ID** of type **Desktop app** and download the `client_secret_*.json` file.
   - Add your Google account under **Audience → Test users** while the app is in Testing mode.
   - Create an **API Key** for Google Picker.
2. **TMDB (Optional)**:
   - Create a free TMDB v3 API key for automatic movie/series posters and widescreen backdrops.
3. Open **Mac Media Center**, click **1-Click Import from Downloads** in the Setup Wizard, sign in with Google, and pick your Google Drive media folders.

## Bluetooth Controller Bindings

- **Library**: `D-Pad / Left Stick` Navigate • `A` Select / Play • `B` Back • `LB / RB` Switch Tabs • `Y` Sync Library • `Start` Settings • `Right Stick` Scroll
- **Player**: `A / Start` Play / Pause • `D-Pad L/R` or `LB / RB` ±10s • `LT / RT` ±60s • `D-Pad U/D` Volume • `Y` Subtitles • `X` Audio • `B` Exit to Library • `Back / Select` Fullscreen

## Intended Use & Legal Notice

Mac Media Center is a personal media player and cloud library organizer intended strictly for lawful use with media you own, have created, or are explicitly authorized to access, including public-domain and Creative Commons-licensed content. Users are solely responsible for ensuring they have the legal rights to any files they store, transfer, or stream.

## License

MIT License — see [LICENSE](LICENSE).
