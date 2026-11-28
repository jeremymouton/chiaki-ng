
![chiaki-ng Logo](gui/res/chiaking-logo.svg)

# ChiakiVibeTV — a chiaki-ng fork

> **This is a fork of [chiaki-ng](https://github.com/chiaki-ng/chiaki-ng) v1.10.1** maintained by [@jeremymouton](https://github.com/jeremymouton). It ships on macOS, Windows, Steam Deck (AppImage), and Android TV (Chromecast / Xiaomi stick) under the name **Chiaki TV** (desktop) and **ChiakiVibe TV** (Android TV).
>
> The fork keeps upstream's code at its core and adds the features below on top. Upstream's README continues below.

## What this fork adds

### Across every desktop build (macOS, Windows, Linux/Steam Deck)

- **Frame generation everywhere** — Vulkan compute engine on the shared GPU on macOS, Windows and the Deck AppImage (no CPU round-trip); RIFE 4.15/4.3 ladder, 30→60 and 30→90, 10-bit HDR aware.
- **Stream stability** — recovers from Wi-Fi dropouts (data queue skips abandoned gaps after authentication; session ends cleanly on long outages), scheduler clock catches up after stalls, connection retries once a second instead of every 6 ms.
- **Stream picture** — fast camera-pan halfway blend before RIFE, near-still frame hold, RIFE on softened input warped to sharp output.
- **In-play panel** — left-half Picture panel with Compare starting at 75%; compact top-right stats readout; full diagnostics only while Picture is open.
- **New TV menu** — section rail (Play / Picture / Stream / Controls / Consoles / General), one list of rows; settings only change after a row is selected.

### Steam Deck specifically

- Frame generation in the AppImage (Linux), GPU-resident decode path.
- Launcher opens fullscreen in Steam Deck game mode; gamescope Live picture no longer freezes on resize; Live picture button is a quiet pill that hides after 3 s idle.
- Trackpad haptics support (opt-in).

### Windows specifically

- Installer drops the OpenGL Start menu shortcut; Steam entry is "Chiaki TV"; launcher opens fullscreen when Steam starts it.
- Menu WebEngine renders on the GPU, so animated "Try live picture" controls play.

### Android TV (Chromecast with Google TV, Xiaomi Mi TV Stick)

- **App menu in a WebView** — the desktop TV menu runs in an embedded WebView (not a separate Android UI), so the same Rail menu appears on the TV. `TvMenuActivity` is the launcher.
- **Build is optimised and non-debuggable** — cold menu start went from ~6 s to ~1.2 s on the Chromecast; ANRs on early input are gone; `run-as` and WebView DevTools no longer work on installed builds (use `adb logcat`).
- **Controller rumble from PS5 haptics** — `enable_dualsense` + haptics sink turns haptics audio into per-motor rumble through `VibratorManager`; rumble runs in 60 ms pulses refreshed every 30 ms at half strength so it feels crisp instead of muddy.
- **FSR 1.0 sharpening (RCAS)** for 30 fps streams; default Sharpness 85 (linear) matches PXPlay's measured sharpening.
- **Sharpening into an 8-bit buffer** — `display overlay` instead of `GPU composition`; present-interval std went from ~15 ms to 8–12 ms on the Chromecast.
- **PSN sign-in** — register a console without a link code by signing in to PSN on the TV; PSN tokens stay out of backups and trust only system roots.
- **H.265 on Amlogic boxes** — the Xiaomi Mi TV Stick plays H.265 again (parameter sets go in as codec config instead of in-band).
- **DualSense adaptive triggers over Bluetooth** — merged upstream PR #831 (DualSense output reports via `org.lsposed.hiddenapibypass`); Settings → Controls → "Adaptive triggers" sends trigger resistance, fine rumble, lightbar and player LEDs to a DualSense paired to the TV.

### Mac specifically

- `CHIAKI_TV_SNAPSHOT=<path>` makes a running app save its visible menu once a second to that file (used by menu-harness checks when screen capture is unavailable).

## Builds

`builds/` in this fork ships signed installers/APKs from the latest verified run:

- `Chiaki TV.app` (macOS bundle)
- `ChiakiTV-Setup.exe` (Windows)
- `ChiakiTV-SteamDeck.AppImage` (Steam Deck)
- `ChiakiVibe-TV.apk` (Android TV — 32-bit and 64-bit ARM, signed)

## Relationship to upstream

- Forked from `chiaki-ng/chiaki-ng` v1.10.1.
- Selectively merges upstream PRs by topic (e.g. PR #831 for DualSense triggers).
- Local feature branches live under `feature/...`; deploys bundle a verified set of them.
- This project is not endorsed or certified by Sony Interactive Entertainment LLC.

---

# [chiaki-ng](https://chiaki-ng.github.io/chiaki-ng/)

An open source PlayStation remote play project serving as the next-generation of Chiaki with improvements and ongoing support now that the original Chiaki project is in maintenance mode only. [Click here to see the accompanying site for documentation, updates and more](https://chiaki-ng.github.io/chiaki-ng/).

## Discord
[chiaki-ng community Discord](https://discord.gg/tAMbRuwXDH)

## Official downloads
Only download chiaki-ng from these sources:

- [GitHub Releases](https://github.com/chiaki-ng/chiaki-ng/releases)
- [Flathub](https://flathub.org/apps/io.github.streetpea.Chiaki4deck)
- winget: `winget install --id=StreetPea.chiaki-ng -e`
- Homebrew: `brew install --cask streetpea/streetpea/chiaki-ng`

Other websites offering chiaki-ng downloads, such as chiaki-ng.com, are not run by this project, and we can't vouch for the files they serve.

## Disclaimer
This project is not endorsed or certified by Sony Interactive Entertainment LLC.

Chiaki is a Free and Open Source Software Client for PlayStation 4 and PlayStation 5 Remote Play
for Linux, FreeBSD, OpenBSD, Android, macOS, Windows, Nintendo Switch and potentially even more platforms.
