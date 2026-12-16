# Changelog

All notable changes to Dospeka are documented in this file. The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

## Versioning

Dospeka uses [Semantic Versioning](https://semver.org/) in the form `MAJOR.MINOR.PATCH`:

- **PATCH** (`2.0.0` to `2.0.1`): bug fixes only, no new behaviour.
- **MINOR** (`2.0.1` to `2.1.0`): new features that keep existing settings, command line options and the stream working with pages already open.
- **MAJOR** (`2.4.2` to `3.0.0`): changes that break something users rely on.

Every change that reaches `main` is listed under *Unreleased* first. A release moves those entries under a new version heading, bumps the number in `src/version.h` (and the manifest and the version in `docs/images/badge-release.svg`, the release badge of the README), and is tagged `vMAJOR.MINOR.PATCH`; the CI then publishes `Dospeka.exe` and the Debian package for that tag, with this file's section for that version as the release notes.

## [Unreleased]

## [2.0.0] - 2026-12-16

DoBrowserSpeaker is now **Dospeka**, rewritten from scratch in plain C. The Windows download shrinks from a 40 MB Python bundle to one file of about 450 KB, and the program no longer contains any third-party code.

### Changed

- New name, Dospeka, and a new logo drawn from geometry by the program itself (the same speaker rings and sound waves).
- Rewritten in C11 with the portable core in C99. The HTTP and WebSocket server, SHA-1, the QR code encoder and the PNG writer are original code; Python, aiohttp, PyAudioWPatch, sounddevice, pulsectl, qrcode, Pillow, Tcl/Tk and PyInstaller are gone, and so is `NOTICE.md`.
- Windows: sound is captured with WASAPI loopback directly; Linux: from the monitor of a PulseAudio or PipeWire output through libpulse, instead of `pw-record` and PortAudio.
- The stream is 16-bit stereo PCM instead of 32-bit float, half the network traffic with the same audible quality. Surround output is mixed down to stereo on the PC.
- Changing the sound source no longer disconnects the listening devices: the page receives the new format and carries on.
- New window, compact and landscape: the QR code, the address and *Copy address* on the left; the sound source and network lists, *Test tone*, the number of listening devices, a level meter and the stream status on the right. Light and dark theme, following the system.
- Licence: GPL-3.0-only, as the sister project Domdly (was GPL-3.0-or-later).

### Added

- Windows: Dospeka installs itself: on the first start it offers *Install Dospeka* (Program Files, Start menu, *Installed apps*) or *Run without installing*; install and uninstall are also in the menu and on the command line (`--install`, `--uninstall`, `--quiet`).
- *Default output* follows the system: when the default speakers change, or headphones are plugged in or out, capture moves with them. A chosen device that is unplugged is picked up again when it comes back.
- The page reconnects by itself after a dropped connection, and has a volume slider and a buffer and drift readout (tap the status text).
- The phone's lock screen shows the Dospeka logo, the PC's name and the sound source.
- *Minimize when a device connects* can be turned off in the menu.
- Starting Dospeka a second time brings the running window forward instead of failing on the port.
- Command line: `--portable`, `--minimized` (used by *Start with Windows* / *Start on login*) and `--port N`.
- A clear message with a *Retry* button when the port is in use.
- Tests for the core and for the server over a real loopback connection, run by every build and by the CI on Windows, Linux and macOS.

### Migration

- An existing *Start on Windows boot* / *Start on startup* entry of DoBrowserSpeaker is replaced by Dospeka's own on the first start.
- The Debian package `dospeka` replaces `dobrowserspeaker`.

## [1.0.1] - 2026-06-21

- Renamed to DoBrowserSpeaker; licence changed from Apache-2.0 to GPL-3.0.

## [1.0] - 2026-05-31

- Linux build (PipeWire and PulseAudio capture, Debian package and AppImage), reworked audio engine with drift correction, background playback.

## [0.2] - 2026-05-26

- App icon and logo, smaller server and client fixes.

## [0.1] - 2026-05-26

- First version: audio streaming server, browser client and Windows build.
