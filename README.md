<p align="center">
  <img src="docs/images/cover.png" width="100%" alt="Dospeka: your PC's sound on every phone, tablet and laptop, written in plain C">
</p>

<p align="center">
  Turn any phone, tablet or laptop into a wireless speaker for your Windows or Linux PC. Anything with a browser on the same network can listen; nothing is installed on it.
</p>

<p align="center">
  <a href="LICENSE"><img alt="License: GPL-3.0" src="https://img.shields.io/badge/license-GPL--3.0-blue.svg"></a>
  <a href="https://github.com/dogukansahil/Dospeka/releases/latest"><img alt="Latest release" src="docs/images/badge-release.svg"></a>
  <a href="https://github.com/dogukansahil/Dospeka/actions/workflows/build.yml"><img alt="Build status" src="https://github.com/dogukansahil/Dospeka/actions/workflows/build.yml/badge.svg?branch=main"></a>
  <img alt="Platform: Windows 10 and 11" src="https://img.shields.io/badge/Windows-10%20%7C%2011-0a7bbb">
  <img alt="Platform: Linux (Debian, GTK 3)" src="https://img.shields.io/badge/Linux-Debian%20%7C%20GTK%203-d70a53">
  <img alt="Language: C" src="https://img.shields.io/badge/language-C11-555555">
  <img alt="Dependencies: none" src="https://img.shields.io/badge/dependencies-none-brightgreen">
  <img alt="Size: 450 KB" src="https://img.shields.io/badge/size-450%20KB-informational">
</p>

## How it works

The PC captures what it plays (WASAPI loopback on Windows, the monitor of a PulseAudio or PipeWire output on Linux) and streams it as 16-bit stereo PCM over a WebSocket on your local network. A phone opens `http://<your-pc>:8765` in its browser, or scans the QR code in the window, taps **Start**, and plays the stream with the Web Audio API. Every device that opens the page plays the same sound at the same time.

## Why Dospeka

- **Nothing to install on the listeners.** Any browser is a speaker: Android, iPhone, iPad, another laptop, a smart TV with a browser.
- **One small program.** On Windows, `Dospeka.exe` is a single 450 KB file that uses about 3 MB of memory while streaming; on Linux it is a small GTK 3 program in a Debian package. There is no Python, framework or browser engine inside.
- **Written from scratch.** The HTTP and WebSocket server, SHA-1, the QR code encoder, the PNG writer, the logo and the installer are original C code in this repository. Dospeka uses only the operating system and the C standard library.
- **Private by design.** No telemetry, no accounts, no cloud. Dospeka never connects anywhere; it only answers devices on your network that open its address.

*Size is the release file; memory is the "Commit size" column of Task Manager's Details tab with two devices listening, measured on Windows 11 (x64) with version 2.0.0.*

## Why C

Up to version 1.0.1 the program was called DoBrowserSpeaker and was written in Python, with aiohttp, PyAudioWPatch, sounddevice, pulsectl, qrcode, Pillow and tkinter, packed into one executable by PyInstaller. It worked, but carried that whole stack to every user. Version 2.0 rewrites it in C. What that changed, plainly:

- **A much smaller download.** The Windows file went from about 40 MB to about 450 KB, and the Debian package is about 75 KB, because there is no Python interpreter, library bundle or GUI toolkit inside.
- **Nothing to unpack at start.** A PyInstaller one-file program extracts itself to a temporary folder every time it starts; `Dospeka.exe` just runs. The 1.0 README also had to warn that Windows Defender sometimes flags such executables as a false positive.
- **No third-party code to track.** The ten components listed in the old `NOTICE.md` (and their updates and licences) are gone. The server, WebSocket, SHA-1, QR code and PNG code are short, tested C files in this repository; the only libraries used are the ones the operating system ships.
- **Closer to the system's audio.** Capture now talks to WASAPI and PulseAudio/PipeWire directly, which made it practical to follow the default output, survive unplugged headphones and keep pages connected when the source changes.
- **Building is simpler.** A C compiler is enough: `build.bat` with the free Microsoft build tools, or `./build.sh` with `gcc` and the GTK and PulseAudio development packages. No virtual environment, no `pip`.

What it did not change: the sound quality and the latency are set by the stream format and the page's buffer, not by the language, and they are the same as before. C also means more care for memory safety; the core and the server are covered by tests that run on every build and were checked with AddressSanitizer and ThreadSanitizer.

## Features

- **Low latency:** 20 ms chunks and an 80 ms buffer on the listening device, with adaptive drift correction (at most ±2 % playback rate, inaudible), so the buffer never grows or runs dry and there are no clicks or resets
- **Lock screen and background playback:** the page plays as real media, so phones show Dospeka with its logo on the lock screen, keep playing with the screen off and offer pause and play there; a silent keep-alive stream keeps the media session alive while the PC is quiet
- **Reconnects by itself** when Wi-Fi drops for a moment or Dospeka restarts on the PC
- **Sound source:** *Default output* follows the system (change speakers or plug in headphones and Dospeka moves with it), or pick any output device. Surround sound is mixed down to stereo
- **Network:** pick the adapter whose address is shown (Ethernet, Wi-Fi; virtual adapters are listed last), with a QR code for one-tap joining
- **Volume** on each listening device, remembered by its browser
- **Level meter**, test tone and a count of listening devices
- **Light and dark theme**, following the system
- **Start with Windows** or **Start on login** (Linux), minimized; optionally minimizes itself when a device connects and comes back when the last one leaves
- **Installs itself** on Windows (see below), or runs as a portable app
- One window for every start: opening Dospeka again brings the running window forward

## Install

### Windows

1. Download `Dospeka.exe` from the [latest release](https://github.com/dogukansahil/Dospeka/releases/latest).
2. Run it. Dospeka asks whether to install itself:
   - **Install Dospeka** copies it to `C:\Program Files\Dospeka`, adds a Start menu shortcut and registers it in *Settings > Apps > Installed apps*. Windows asks for administrator approval once.
   - **Run without installing** keeps using the downloaded file as a portable app.

You can install later from the menu (**Install Dospeka on This PC**). To remove it, use *Settings > Apps > Installed apps* or **Uninstall Dospeka** in the menu.

The first time Dospeka runs, Windows Defender Firewall asks whether to allow it on networks. Allow it on private networks, or phones cannot reach it (see [Troubleshooting](#troubleshooting)).

### Linux (Debian and derivatives)

Download `dospeka_<version>_amd64.deb` from the [latest release](https://github.com/dogukansahil/Dospeka/releases/latest) and install it:

```sh
sudo apt install ./dospeka_2.0.0_amd64.deb
```

Dospeka then appears in the applications menu. `sudo apt remove dospeka` removes it. Settings are kept in `~/.config/dospeka/`. The package replaces `dobrowserspeaker` if it is installed.

### Command line

```text
Dospeka.exe [--portable] [--minimized] [--port N]
Dospeka.exe --install [--quiet]      install for all users (asks for elevation)
Dospeka.exe --uninstall [--quiet]    remove an installation
```

`--portable` skips the install offer, `--minimized` starts in the taskbar, `--port` uses another port than 8765 (1024 to 65535). On Linux the program is `dospeka` and takes the same options except the install ones.

## On the listening device

Open the address the PC window shows, or scan the QR code with the camera. Tap **Start**. Both devices must be on the same network. Tap the status text to see the buffer and drift figures.

## Troubleshooting

### The PC shows an address, but the phone cannot connect

Almost always the firewall, not the app. Dospeka is up; the system drops the incoming connection before it reaches it. Check on the PC first:

```powershell
Invoke-WebRequest http://127.0.0.1:8765/ -UseBasicParsing | Select-Object StatusCode
```

`200` means Dospeka is fine and the problem is the path to it.

**Windows:** incoming connections are blocked by default, and if you ever clicked *Cancel* on the "allow this app?" prompt, a block rule overrides everything. In an **administrator** PowerShell:

```powershell
Get-NetFirewallRule -Direction Inbound -Action Block |
  Where-Object { ($_ | Get-NetFirewallApplicationFilter).Program -like "*Dospeka*" } |
  Remove-NetFirewallRule

New-NetFirewallRule -DisplayName "Dospeka" -Direction Inbound -Action Allow `
  -Protocol TCP -LocalPort 8765 -Profile Any -RemoteAddress LocalSubnet
```

`-Profile Any` because Windows often files home networks as **Public**, where rules for private networks do not apply. `-RemoteAddress LocalSubnet` keeps the port closed on café Wi-Fi; leave it in. Retry from the phone right away, no restart needed. Undo with `Remove-NetFirewallRule -DisplayName "Dospeka"`.

**Linux:** `sudo ufw allow from 192.168.0.0/16 to any port 8765 proto tcp`

### The firewall is open, still nothing

- **Wrong address:** a PC with both Ethernet and Wi-Fi has two. Pick the network the phone is on in the *Network* list.
- **AP or client isolation** on the router stops Wi-Fi devices from seeing each other. It is always on for **guest** networks.
- **A VPN** on either device sends local traffic elsewhere.

### Connected, but no sound

Tap **Start**: browsers do not play sound without a tap. If the test tone plays but your music does not, the wrong output is captured; choose it under *Sound source*. On a phone, check that it is not muted and that the volume slider on the page is up.

### "Port 8765 is in use by another program"

Another program, or an older DoBrowserSpeaker, is using the port. Close it and press **Retry**, or start Dospeka with `--port 8766`.

## Build from source

### Windows

Requirements: Windows 10 or 11 and the free [Build Tools for Visual Studio](https://visualstudio.microsoft.com/downloads/) (2019 or newer) with the *Desktop development with C++* workload. Nothing else.

```bat
git clone https://github.com/dogukansahil/Dospeka.git
cd Dospeka
build.bat
```

The result is `build\windows\Dospeka.exe`. Other targets: `build.bat debug`, `build.bat test` (tests only), `build.bat cover` (draws `docs\images\cover.png`) and `build.bat clean`. The script finds the compiler on its own; it also works inside a *Developer Command Prompt*.

The build embeds the web page, runs the test suite (the core, and the server over a real loopback connection), draws the icon with `tools/mkicon.c`, compiles the resources and links `Dospeka.exe` with the static C runtime, so the program runs on a clean Windows installation.

### Linux

Requirements on Debian 13 (or Debian 12, Ubuntu and other derivatives):

```sh
sudo apt install build-essential pkg-config libgtk-3-dev libpulse-dev
git clone https://github.com/dogukansahil/Dospeka.git
cd Dospeka
./build.sh          # tests and the app: build/linux/dospeka
./build.sh deb      # also a Debian package: build/linux/dospeka_<version>_<arch>.deb
```

Other targets: `./build.sh test` (tests only, also on macOS) and `./build.sh clean`. Windows and Linux builds never mix: they go to `build/windows/` and `build/linux/`.

See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) for how the code is organised.

## Project layout

```text
src/
  core/               portable C99, no I/O: buffers, SHA-1, HTTP, WebSocket,
                      sample conversion, PNG writer, QR encoder, the logo
  engine/             shared by the front ends: the streaming server,
                      network adapters, threads (Winsock or POSIX)
  platform/win32/     Windows front end, WASAPI capture, installer, resources
  platform/gtk/       Linux front end (GTK 3), PulseAudio capture
  version.h           version number used everywhere
web/client.html       the page phones open, built into the program
tests/                core and engine tests
tools/
  embed.c             turns web/client.html into C at build time
  mkicon.c            draws the application icon at build time
  mkcover.c           draws docs/images/cover.png (build.bat cover)
packaging/linux/      desktop entry for the Debian package
docs/                 architecture notes, images
build.bat / build.sh  build scripts
```

## Roadmap

- [x] Rewrite in plain C with no bundled libraries (2.0)
- [x] Self-installing executable
- [x] Following the default output device
- [x] Automatic reconnect and lock-screen playback
- [ ] macOS front end
- [ ] Several PCs on one page, choose which one to play

Ideas and pull requests are welcome; please read [CONTRIBUTING.md](CONTRIBUTING.md) first.

## Security

Dospeka is a server on your local network, so it is built to expose as little as possible:

- It serves exactly three things: the page, its icon and the sound stream. There are no settings, files or controls reachable from the network; a listener can only listen.
- It never connects anywhere on its own and has no telemetry.
- The page loads nothing from the internet and carries a strict Content Security Policy.
- Requests and WebSocket messages are size-limited, slow or silent connections are closed, and at most 32 devices listen at once.
- The stream is not encrypted (plain HTTP on your network, like most local media streaming). Anyone on the same network who opens the address can listen; use it on networks you trust.

Please report security problems privately, as described in [SECURITY.md](SECURITY.md).

## License

Dospeka is free software: you can redistribute it and/or modify it under the terms of the [GNU General Public License version 3](LICENSE) (`GPL-3.0-only`). It comes with no warranty.

Copyright (C) 2026 Dogukan Sahil and Dospeka contributors.

**Third-party material:** none is included. The source code, the web page, the application icon (drawn by `src/core/icon.c` from simple geometry), the cover image (drawn by `tools/mkcover.c`), and the interface icons are original to this project. Dospeka uses system components that ship with Windows (for example WASAPI, Winsock and the Segoe UI font) without redistributing them. The Microsoft C runtime is linked statically by the compiler as a system library. On Linux it links to the system's GTK 3 and libpulse libraries (LGPL, installed by the package manager, not bundled).

Names such as Windows, Linux, Android, iPhone and GitHub are trademarks of their respective owners. Dospeka is an independent project and is not affiliated with or endorsed by them.

## Credits

Developed and maintained by Dogukan Sahil, with the help of the project's [contributors](https://github.com/dogukansahil/Dospeka/graphs/contributors). Dospeka was called DoBrowserSpeaker up to version 1.0.1.
