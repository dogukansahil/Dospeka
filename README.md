# <img src="logo.png" width="40" height="40" align="left" style="margin-right:8px"> DoBrowserSpeaker

[![Release](https://img.shields.io/badge/version-1.0.1-blue)](https://github.com/dogukansahil/DoBrowserSpeaker/releases/latest)
[![Download](https://img.shields.io/badge/download-releases-brightgreen)](https://github.com/dogukansahil/DoBrowserSpeaker/releases/latest)
[![Windows](https://img.shields.io/badge/Windows-0078d4?logo=windows&logoColor=white)](https://github.com/dogukansahil/DoBrowserSpeaker/releases/latest)
[![Linux](https://img.shields.io/badge/Linux-FCC624?logo=linux&logoColor=black)](https://github.com/dogukansahil/DoBrowserSpeaker/releases/latest)
[![License](https://img.shields.io/badge/license-GPL%203.0-lightgrey)](LICENSE)
[![Made with Claude](https://img.shields.io/badge/built%20with-Claude-orange)](https://claude.ai)

Turn any phone, tablet, or laptop 📱 into a wireless speaker for your Windows or Linux PC 💻. Anything that has a browser becomes an extra speaker on the same network 🌐 — no app to install on the client.

## How it works

Requires Python 3.10+ to build. End users do not need Python — only the built binary.

The PC captures its own audio output (WASAPI loopback on Windows, PipeWire/PulseAudio monitor on Linux) and streams raw PCM over a local WebSocket. Clients open `http://<your-pc-ip>:8765` in any browser and play it back through Web Audio API.

<div style="display: flex; align-items: center; justify-content: center; gap: 10px; width: 100%;">
  <img src="docs/screenshot1.png" alt="DoBrowserSpeaker PC UI" style="height: 500px; width: auto; object-fit: contain;">
  <img src="docs/screenshot2.png" alt="DoBrowserSpeaker Mobile UI" style="height: 500px; width: auto; object-fit: contain;">
</div>

## Features

- 48 kHz stereo Float32 PCM streaming, ~80 ms end-to-end buffer
- Adaptive playback-rate drift correction (±2 %) — no clicks, no buffer resets
- Per-device source selection (WASAPI loopback on Windows, PipeWire sinks on Linux)
- Per-interface network selection (Ethernet, Wi-Fi, virtual adapters)
- Live RMS / dBFS meter and a built-in test-tone generator
- QR code for one-tap mobile join
- Media Session integration — lock-screen title, artwork, background playback
- Keeps streaming with the screen off — audio continues in the background on most mobile browsers
- Silence keep-alive so the mobile media session never decays when the PC is quiet
- Optional auto-start on boot (Windows registry / Linux XDG autostart)
- Auto-minimize when a client connects, auto-restore on disconnect

## Download

Pre-built binaries are available on the [Releases page](https://github.com/dogukansahil/DoBrowserSpeaker/releases/latest):

| Platform | File |
|----------|------|
| Windows | `DoBrowserSpeaker.exe` |
| Linux (Debian/Ubuntu, amd64) | `dobrowserspeaker_1.0.1_amd64.deb` |

Install on Linux:
```
sudo apt install ./dobrowserspeaker_1.0.1_amd64.deb
```

## Build it yourself

> **Don't want to build?** Grab a pre-built binary from the [Releases page](https://github.com/dogukansahil/DoBrowserSpeaker/releases/latest) instead.

If you prefer to compile yourself:

On Windows:

```
git clone https://github.com/dogukansahil/dobrowserspeaker
cd dobrowserspeaker
python -m venv .venv
.venv\Scripts\pip install -r requirements.txt
python build.py
```

The result is `dist\DoBrowserSpeaker.exe` (~40 MB), fully self-contained.

On Linux (Debian/Ubuntu):

```
git clone https://github.com/dogukansahil/dobrowserspeaker
cd dobrowserspeaker
python3 -m venv .venv
.venv/bin/pip install -r requirements.txt
python3 build_linux.py --deb
```

The build script automatically installs `python3-tk` if missing (via a graphical sudo prompt).
The result is `dist/dobrowserspeaker_1.0.1_amd64.deb`. Install it with:

```
sudo apt install ./dist/dobrowserspeaker_1.0.1_amd64.deb
```

> This path assumes you just built it yourself. If you downloaded from the Releases page, run `sudo apt install ./dobrowserspeaker_1.0.1_amd64.deb` from your download folder instead.

For AppImage instead of .deb:

```
python3 build_linux.py --appimage
```

The Linux build captures system audio via PipeWire (`pw-record`) with a fallback to PulseAudio monitor sources through `sounddevice`.

## Run from source

On Windows:
```
.venv\Scripts\python server.py
```

On Linux:
```
.venv/bin/python server.py
```

## On the client

Open the URL the PC window shows, or scan the QR. Tap **Start**. Make sure both devices are on the same network.

## Troubleshooting

### The PC shows a URL, but the client can't connect

Almost always the firewall, not the app. The server is up — the OS is dropping
inbound packets before they reach it, silently. Check the server first:

```powershell
Invoke-WebRequest http://127.0.0.1:8765/ -UseBasicParsing | Select-Object StatusCode
```

`200` means the app is fine and the problem is the path to it.

**Windows** — inbound is blocked by default, and if you ever clicked *Cancel*
on the "allow this app?" prompt, there's a block rule overriding everything.
In an **admin** PowerShell:

```powershell
Get-NetFirewallRule -Direction Inbound -Action Block |
  Where-Object { ($_ | Get-NetFirewallApplicationFilter).Program -like "*DoBrowserSpeaker*" } |
  Remove-NetFirewallRule

New-NetFirewallRule -DisplayName "DoBrowserSpeaker" -Direction Inbound -Action Allow `
  -Protocol TCP -LocalPort 8765 -Profile Any -RemoteAddress LocalSubnet
```

`-Profile Any` because Windows often files home networks as **Public**, where
Private-scoped rules don't apply. `-RemoteAddress LocalSubnet` keeps the port
closed on café Wi-Fi — leave it in. Retry from the phone right away; no restart
needed. Undo with `Remove-NetFirewallRule -DisplayName "DoBrowserSpeaker"`.

**Linux** — `sudo ufw allow from 192.168.0.0/16 to any port 8765 proto tcp`

### Firewall is open, still nothing

- **Wrong IP** — a PC with both Ethernet and Wi-Fi has two. Use the one shown
  in the app window.
- **AP / client isolation** on the router, which stops Wi-Fi devices from
  seeing each other. Always on for **guest** networks.
- **VPN** on either device routes LAN traffic away.

### Connected, but no sound

Tap **Start** — browsers won't play audio without a tap. If the test tone
plays but your music doesn't, capture is on the wrong source; change it in the
device selector.


## Roadmap

Ideas that may or may not happen:

- Multiple senders (stream from more than one PC simultaneously)
- Multiple named receivers (select which browser plays which source)

## Notes

- Windows Defender occasionally flags PyInstaller one-file executables as a false positive. If it eats the exe, add the folder to Defender exclusions or build it yourself and trust your own binary.
- For lowest latency, prefer 5 GHz Wi-Fi or Ethernet over 2.4 GHz.

## Disclaimer

This software is provided **as is**, without warranty of any kind, express or implied. It is open source — you are expected to read it, build it, and run it on your own machine, under your own responsibility. The author is not liable for any data loss, audio routing mishaps, network exposure, antivirus false positives, hearing damage from accidentally maxed-out volume, or any other unintended consequence. By running this code you accept full responsibility for it.

## License

Licensed under the **GNU General Public License v3.0**. See [LICENSE](LICENSE) for the full text and [NOTICE](NOTICE.md) for third-party attributions.

---

[github.com/dogukansahil](https://github.com/dogukansahil/)
