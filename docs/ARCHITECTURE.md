# Dospeka architecture

Dospeka is split into three layers: a portable **core** that knows nothing about sockets, threads or windows; a shared **engine** that serves the stream on Windows and POSIX; and one **front end** per operating system that captures the sound and draws the window.

```text
   system output (what the PC plays)
                 |
                 v
 platform/<os>/capture_*.c          WASAPI loopback / PulseAudio monitor
   float32 frames, any channels     (capture thread)
                 |
                 v  ds_server_push()
 +----------------------------------------------+
 | engine/server.c                              |
 |   core/pcm.c   stereo s16le, 20 ms chunks    |
 |   core/http.c  core/ws.c  core/sha1.c        |
 |   network thread: select(), one queue per    |
 |   client, silence keep-alive, test tone      |
 +----------------------------------------------+
                 |  WebSocket over the LAN
                 v
   web/client.html in the phone's browser       Web Audio, drift correction
```

## Ground rules

1. **No third-party code.** Every line in this repository is original. A front end may only use what its operating system provides (Win32 and WASAPI, GTK 3 and libpulse on Linux) plus the C standard library. Pictures are drawn by code; there are no image, font or sound files.
2. **The core is portable C99.** Files in `src/core/` must not include platform headers, must not do I/O and must build warning-free with `-std=c99 -Wall -Wextra -Wpedantic` on GCC and Clang and with `/W4` on MSVC.
3. **The engine is shared.** `src/engine/` uses sockets and threads behind `#ifdef _WIN32`, and is the same code on every system.
4. **Front ends are thin.** Capture, the window, settings and installation; everything else belongs in the core or the engine.

## The core (`src/core/`)

| File | Purpose |
| --- | --- |
| `dsbuf.c/.h` | Growable byte buffer, allocation helpers (abort on out-of-memory), base64. |
| `sha1.c/.h` | SHA-1 (FIPS 180-4), needed only for the WebSocket handshake. |
| `http.c/.h` | Parses a request head (method, path, the upgrade headers) and writes complete responses. |
| `ws.c/.h` | RFC 6455 server side: the accept key, the handshake response, unmasked server frames, parsing masked client frames with the protocol's limits. |
| `pcm.c/.h` | Float to stereo s16le with a surround downmix (front at full level, centre and rear at -3 dB, LFE dropped), RMS and dBFS for the meter, the test tone with fades. |
| `png.c/.h` | PNG writer: RGBA, the best of the five row filters per row, and deflate from RFC 1951 (LZ77 with hash chains and lazy matching; each block stored, fixed or dynamic Huffman, whichever is smallest), own CRC-32 and Adler-32. No compression library: the 192 px logo is about 8 KB. |
| `qr.c/.h` | QR code encoder from ISO/IEC 18004: byte mode, versions 1 to 10, level M, Reed-Solomon over GF(256), all eight masks scored by the four penalty rules. No tables of precomputed symbols, no global state. |
| `icon.c/.h` | The logo as geometry: a rounded square with the brand gradient and a white speaker mark (two rings and a centre dot, two sound-wave arcs). Used by the icon tool, the cover tool, both windows and the `/icon.png` the page and the lock screen show. |
| `client_page.h` | The web page as a byte array, generated at build time from `web/client.html` by `tools/embed.c`. |

## The engine (`src/engine/`)

| File | Purpose |
| --- | --- |
| `server.c/.h` | The streaming server. `server.h` is the reference for the routes and the wire protocol. |
| `capture.h` | The interface every front end implements for capturing the system output. |
| `netif.c/.h` | IPv4 addresses of the adapters that are up, default route first, then Ethernet and Wi-Fi, then virtual adapters. Windows: `GetAdaptersAddresses` and `GetBestInterfaceEx`; Linux: `getifaddrs`, `/sys/class/net` and `/proc/net/route`. Sends no packets. |
| `os.c/.h` | Threads, a mutex, a monotonic clock (`QueryPerformanceCounter` on Windows, because 15.6 ms ticks are too coarse for 20 ms pacing) and the computer's name. |

### The wire protocol

The page connects to `/ws`. The first message is a text frame with the format:

```json
{"type":"config","sampleRate":48000,"channels":2,"format":"s16le","chunkMs":20,
 "version":"2.0.0","host":"DESKTOP-1234","source":"Speakers (Realtek(R) Audio)"}
```

It is sent again whenever the source or its sample rate changes; the page rebuilds its audio graph without asking the user to tap again. Every binary frame after it is 20 ms of interleaved stereo signed 16-bit little-endian PCM (3840 bytes at 48 kHz). The server sends a ping every 15 seconds and closes a client that has been silent for 45 seconds. The page sends nothing but control frames.

### Threads and timing

The capture thread never touches a socket. `ds_server_push()` collects frames into exact chunks (`ds_chunk_frames()`, 960 at 48 kHz), converts and measures them, appends them to a queue under a short lock and wakes the network thread (a connected loopback UDP pair on Windows, a pipe on POSIX). The network thread runs `select()` over the listening socket, the clients and the wake-up socket, and copies each chunk into every client's output buffer.

A client that cannot keep up (more than 400 ms of sound waiting) skips whole new chunks instead of being disconnected; the page's drift correction absorbs the gap. Control frames and config messages always go through. Config changes travel through the same queue as the sound, so a page never plays a chunk at the wrong rate.

WASAPI loopback delivers nothing while no program plays sound. When no real audio has arrived for 100 ms, the network thread sends silent chunks itself, paced by a deadline that advances exactly 20 ms per chunk. Phones would otherwise end their media session after a few seconds of no data, and the lock-screen controls would disappear. The test tone is generated the same way and replaces the pushed sound while it plays.

### HTTP

`GET` and `HEAD` of `/` (the page, with `@VERSION@` replaced once at start) and `/icon.png` (the logo rendered once at 192 px), and the upgrade on `/ws`. Unknown paths get 404, other methods 405, a malformed request 400, a head over 8 KB 431, `/ws` without a proper upgrade 426, and the 33rd listener 503. The page is sent with a Content Security Policy that allows only its own inline script and style, its icon and the WebSocket back to the same server.

On Windows the socket is bound with `SO_EXCLUSIVEADDRUSE`, so no other program can take over the port while Dospeka runs; "Port 8765 is in use by another program." is reported to the window, which offers *Retry*.

## The web page (`web/client.html`)

One self-contained file with inline style and script, embedded into the program. It creates the `AudioContext` inside the tap (as iOS requires), at the stream's sample rate, and routes it through a `MediaStreamAudioDestinationNode` into an `<audio>` element, so the system treats the page as media playback: lock-screen title and artwork (Media Session), playback with the screen off. Each binary message becomes an `AudioBuffer` scheduled back to back on the context clock. It starts 60 ms ahead, aims for an 80 ms buffer, and steers towards it by changing the playback rate by at most ±2 % (smoothed); only when the buffer runs dry or exceeds 500 ms does it jump. A dropped connection is retried after 1, 2, 4 and then every 8 seconds while the user has not pressed Stop. The volume is a `GainNode` remembered in `localStorage`.

## The Windows front end (`src/platform/win32/`)

| File | Purpose |
| --- | --- |
| `main.c` | The window, drawn entirely by Dospeka with double-buffered GDI (selectors open a popup menu), theme, single instance, autostart, migration from DoBrowserSpeaker, wiring capture to the server. |
| `capture_wasapi.c` | WASAPI loopback capture, device list, following the default output. |
| `install.c` | Self-installer: Program Files copy, Start menu shortcut, *Installed apps* entry, uninstall. |
| `settings.c` | Per-user settings in `HKEY_CURRENT_USER\Software\Dospeka`. |
| `util.c` | UTF-8 and UTF-16 conversion. |
| `Dospeka.rc`, `resource.h`, `Dospeka.manifest` | Icon, version information, manifest (per-monitor DPI awareness, common controls 6). |

Capture runs on its own thread with COM in the multithreaded apartment and the MMCSS "Audio" class. It opens the endpoint's mix format in shared mode with `AUDCLNT_STREAMFLAGS_LOOPBACK`, converts integer mix formats to float if a driver uses one, and treats `AUDCLNT_BUFFERFLAGS_SILENT` packets as zeros. It waits for packets with a short timeout and asks `GetNextPacketSize` anyway, because loopback does not signal its event on every Windows version while nothing plays. An `IMMNotificationClient` reports a new default output (capture is restarted on the capture thread, never inside the callback) and devices that disappear or come back; an unplugged device (`AUDCLNT_E_DEVICE_INVALIDATED`) is reported to the window and picked up again when it returns.

The window has a fixed size scaled with the monitor's DPI and follows the Windows *apps* theme, including a dark title bar on Windows 11. A 60 ms timer reads `ds_server_get_info()` for the listener count, the level meter (fast attack, slow release) and the status line, and the adapter list is checked every few seconds. A second start finds the running window through a named mutex and its window class, brings it forward and exits.

## The Linux front end (`src/platform/gtk/`)

| File | Purpose |
| --- | --- |
| `main.c` | GTK 3 application (`GtkApplication`, so a second start activates the first window), the window, settings in `~/.config/dospeka/settings.ini`, XDG autostart, wiring capture to the server. |
| `capture_pulse.c` | Capture with the libpulse threaded main loop: sinks and the default sink from the server, recording from `<sink>.monitor` as float32, following the default sink through server change events. Works with PipeWire through its PulseAudio service, the default on Debian 13. |

The icon is drawn at run time from `src/core/icon.c`, and `build.sh deb` turns the build into a Debian package with `packaging/linux/io.github.dogukansahil.Dospeka.desktop` (named after the application id, so Wayland docks link the window to its launcher).

## Adding a front end for another system

A new front end lives in `src/platform/<name>/` and needs to:

1. Implement `src/engine/capture.h` with the system's audio API (on macOS, a Core Audio process tap or an aggregate device of the output).
2. Start the server with `ds_server_start()`, pass the capture events to `ds_server_set_source()` and `ds_server_push()`, and show `ds_server_get_info()`, the address of the chosen adapter (`ds_netif_list()`) and its QR code (`ds_qr_encode()`).
3. Implement settings, autostart and installation the way the platform expects.
4. Add the build to `build.sh` and to the CI workflow.

Keep the user-visible behaviour consistent with Windows: the same window layout and wording, the same command line options and the same privacy rules (no network access beyond answering listeners).
