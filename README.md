
![chiaki-ng Logo](gui/res/chiaking-logo.svg)

# ChiakiVibe — a chiaki-ng fork

> **ChiakiVibe is a fork of [chiaki-ng](https://github.com/chiaki-ng/chiaki-ng) 1.10.1**, maintained by [@jeremymouton](https://github.com/jeremymouton), for PlayStation Remote Play on Mac, Windows, Steam Deck and Android TV. Downloads are on the [Releases page](https://github.com/jeremymouton/chiaki-ng/releases). Upstream's README continues below.

## What ChiakiVibe adds

### Mac, Windows and Steam Deck

- **Frame generation** turns a 30 fps stream into 60 or 90 fps, with a Low lag mode for the shortest delay. When a stream catches up after a stall, ChiakiVibe skips generating pictures that have already missed their display time.
- **Steadier streams**: recovers from Wi-Fi dropouts, and an optional Wi-Fi streaming mode stops the Wi-Fi scans that cause stutters.
- **Less delay** means controllers are read every millisecond during play. Audio catches up sooner when a large backlog persists. The stream’s Motion controls can measure your input lag.
- **TV-style menu**: Play, Picture, Stream, Controls, Consoles and General.
- **Picture panel during play**: adjust the picture and compare it with the original while you play.

### Android TV (Chromecast with Google TV, Xiaomi Mi TV Stick)

- Runs on Chromecast with Google TV, where the original chiaki-ng Android app crashes.
- The same menu as the desktop apps.
- Sign in with your PlayStation account to add a console; no link code needed.
- DualSense adaptive triggers, rumble and light bar on a controller paired to the TV.
- The DualSense touchpad works in games, instead of moving a mouse pointer.
- Less input lag, and the TV switches to the PS5's 59.94 Hz while you play.
- HDR on HDR TVs, and optional sharpening.

## Relationship to upstream

- Forked from chiaki-ng 1.10.1. Some upstream pull requests are merged in, such as #831 (DualSense triggers on Android).
- All of ChiakiVibe's work is on the `chiaki-vibe` branch.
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
