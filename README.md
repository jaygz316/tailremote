<div align="center">

<br />

<img src="docs/assets/logo.png" width="88" height="88" alt="TailRemote" />

# TailRemote (Fedora fork)

**Native remote desktop host (macOS, Windows, Linux) over Tailscale and LAN.**

This is `jaygz316/tailremote`, a Fedora-first fork of [LewisOrton/tailremote](https://github.com/LewisOrton/tailremote) (AGPL-3.0). It adds end-to-end hardware AV1, zero-copy NVENC DMA-BUF and HDR10, 500 Mbps stream profiles, KDE Plasma 6.8+ integration, and optional VictoriaLogs and GlitchTip telemetry.

**[Releases](https://github.com/jaygz316/tailremote/releases/latest)** &nbsp;·&nbsp; **[Issues](https://github.com/jaygz316/tailremote/issues)** &nbsp;·&nbsp; **[Linux support matrix](linux/README.md)** &nbsp;·&nbsp; **[TailRTC](tailrtc/README.md)** &nbsp;·&nbsp; **[Upstream](https://github.com/LewisOrton/tailremote)**

<br />

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/assets/hero-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="docs/assets/hero-light.svg" />
  <img src="docs/assets/hero-dark.svg" width="900" alt="TailRemote native macOS, Windows, and Linux Wayland remote desktop host streaming hardware video via peer-to-peer WebRTC to any browser over Tailscale or LAN" />
</picture>

</div>

<br />

Install TailRemote on the machine you want to control, open a link or scan a QR code in any modern browser, and stream your desktop at up to 120 fps over a peer-to-peer WebRTC connection. On Linux, the host is a pure C11 Wayland binary (~0.5 MB packaged) with no Electron, Qt, WebView, or FFmpeg runtime.

## Quick start

Download the latest packages built from this fork:

| Platform | Download | Size | Notes |
| :--- | :--- | ---: | :--- |
| **Fedora / RHEL** (`x86_64`) | [tailremote-x86_64.rpm](https://github.com/jaygz316/tailremote/releases/latest/download/tailremote-x86_64.rpm) | ~0.55 MB | Includes `firewalld` service and hardened systemd user unit |
| **Fedora / RHEL** (`aarch64`) | [tailremote-aarch64.rpm](https://github.com/jaygz316/tailremote/releases/latest/download/tailremote-aarch64.rpm) | ~0.56 MB | Includes `firewalld` service and hardened systemd user unit |
| **Ubuntu / Debian** (`amd64`) | [tailremote-amd64.deb](https://github.com/jaygz316/tailremote/releases/latest/download/tailremote-amd64.deb) | ~0.47 MB | Ubuntu 24.04+ and Debian |
| **Ubuntu / Debian** (`arm64`) | [tailremote-arm64.deb](https://github.com/jaygz316/tailremote/releases/latest/download/tailremote-arm64.deb) | ~0.46 MB | Ubuntu 24.04+ and Debian |
| **Arch Linux** (`x86_64`) | [tailremote-x86_64.pkg.tar.zst](https://github.com/jaygz316/tailremote/releases/latest/download/tailremote-x86_64.pkg.tar.zst) | ~0.53 MB | Arch and Omarchy |
| **macOS** (`arm64`, 14.0+) | [TailRemote-arm64.dmg](https://github.com/jaygz316/tailremote/releases/latest/download/TailRemote-arm64.dmg) · [.zip](https://github.com/jaygz316/tailremote/releases/latest/download/TailRemote-arm64.zip) · [.tar.xz](https://github.com/jaygz316/tailremote/releases/latest/download/TailRemote-arm64.tar.xz) | ~0.60 MB | Ad-hoc signed in fork CI |
| **Windows** (`x64`, 10 / 11) | [TailRemote-windows-x64-setup.exe](https://github.com/jaygz316/tailremote/releases/latest/download/TailRemote-windows-x64-setup.exe) · [Portable .zip](https://github.com/jaygz316/tailremote/releases/latest/download/TailRemote-windows-x64.zip) | ~0.57 MB | Unsigned in fork CI |

Every release also publishes versioned filenames, `SHA256SUMS.txt`, per-file `.sha256` digests, and `latest.json` on the [latest release page](https://github.com/jaygz316/tailremote/releases/latest).

### Install on Linux

```sh
# Fedora / RHEL (replace x86_64 with aarch64 if needed)
sudo dnf install -y ./tailremote-x86_64.rpm

# Ubuntu / Debian (replace amd64 with arm64 if needed)
sudo apt install ./tailremote-amd64.deb

# Arch Linux
sudo pacman -U tailremote-x86_64.pkg.tar.zst

# Enable and start the user service
systemctl --user daemon-reload
systemctl --user enable --now tailremote-host.service
```

After installation:

1. Enable HTTPS certificates in your [Tailscale Admin Console](https://login.tailscale.com/admin/dns), or switch TailRemote to **LAN / VPN** mode for local networks, Headscale, NetBird, ZeroTier, or WireGuard.
2. Run `tailremote status` or open `https://<your-machine>.ts.net:7443` in a browser (or scan the QR code in the Hub UI).
3. On macOS, drag `TailRemote.app` to `/Applications` and grant Screen Recording and Accessibility permissions. Because fork CI builds ad-hoc macOS bundles and unsigned Windows installers, your OS may warn on first launch.

### Firewall ports

The web UI and signaling use `tcp/7443` in Tailscale mode and `tcp/7444` in Direct mode (HTTP and TLS share port `7444`). WebRTC media uses ephemeral peer-to-peer UDP (`udp:*`). Allow both directions between viewer and host so ICE does not stall at `checking`.

The Fedora RPM installs `/usr/lib/firewalld/services/tailremote.xml` covering `tcp/7443` and `tcp/7444`:

```sh
sudo firewall-cmd --permanent --add-service=tailremote
sudo firewall-cmd --reload
```

## What this fork adds

### Hardware AV1 encoding end-to-end

- `TailRTC` adds `TAILRTC_CODEC_AV1`, an AOM RTP packetizer (`tailrtc/src/rtp_av1.c`) that strips temporal delimiter and padding OBUs plus inline LEB128 sizes, and SDP offer/answer negotiation preferring `profile=0`.
- The Linux host adds NVENC SDK 12.0 AV1 encoding (`NV_ENC_LEVEL_AV1_AUTOSELECT = 24`) with High Tier (`tier = 1`) above 100 Mbps and automatic fallback to tier 0 or H.264 if initialization fails.
- The browser viewer detects `supportsEfficientAV1`, selects AV1, H.265, or H.264 automatically (keeping H.265 Main10 for HDR), falls back on decode failure, supports `?codec=av1`, and exposes a **Codec** selector in the stream panel.

### Zero-copy NVENC DMA-BUF and HDR10

- Headless EGL/GL FBO blit and CUDA GL interop (`linux/src/encoder/tr_nvenc_dmabuf.c`) converts captured DMA-BUF frames directly on the GPU into NVENC input buffers, handling scaling, `y_invert`, and tiled NVIDIA modifiers in one pass.
- The encoder maintains a process-wide shared NVIDIA `EGLDisplay`, an 8-slot `EGLImageKHR` LRU cache, explicit `DMA_BUF_IOCTL_EXPORT_SYNC_FILE` synchronization, a dedicated non-blocking `CUstream`, and `GL_RGBA16` plus a PTX packer for zero-copy 10-bit HDR10 (`ABGR2101010` to `NV_ENC_BUFFER_FORMAT_ABGR10`).
- PipeWire negotiation queries `eglQueryDmaBufModifiersEXT` and advertises real tiled NVIDIA modifiers before `LINEAR` for both SDR and HDR10, with 6 capture buffers and a 3-failure threshold before falling back to SHM.
- Wlroots GBM capture permits NVIDIA render nodes when `tr_nvenc_supports_dmabuf` succeeds.

### Stream profiles, encoder controls, and 500 Mbps ceiling

- The browser **Mode** selector provides **Maxxing**, **Gaming**, **Quality**, and **Data Saver**, applying live encoder reconfiguration without disconnecting.
- **Advanced & diagnostics** adds controls for codec, encoder backend (`Auto`, `NVENC`, `VA-API`, `Software`), NVENC preset (`P1` through `P7`, zero B-frames enforced across all profiles), frame rate cap, max bitrate up to 500 Mbps (defaults: 100 Mbps for Auto, 150 Mbps for Gaming, 250 Mbps for Quality), latency buffer (`Auto`, `Min`, `Smooth`), HDR toggle on HDR displays, Ctrl/Cmd swap, image refresh, and reset.
- Outside Data Saver, the host and viewer enforce a 60 fps floor (Gaming ignores caps below 60 fps). Gaming selects `P1`, single-pass rate control, and a tighter VBV (`bitrate / 10`); Quality selects `P6`/`P5`, full-resolution two-pass, AQ strength 10, and VBV `/ 4`.
- `TailRTC` expands gigabit transport headroom with 4096 slab and history slots, an 8192-packet BWE ring, 4 MB UDP socket buffers, a 750 Mbps audio pace cap, and a 25 Mbps initial pre-BWE video target (ramping up to 50 Mbps on clean LAN paths).

### Linux transport and latency optimizations

- UDP sockets set DSCP `AF41` (`0x88`) for Wi-Fi WMM `AC_VI` prioritization.
- The `tailrtc-io` thread replaces `pipe()`/`select()` with Linux `eventfd()`/`ppoll()`, runs at nice `-5`, removes locking from the SPSC audio ring, and batches up to 16 SRTP packets per `sendmmsg()` syscall.
- On clean paths with RTT under 15 ms, RTP `playout-delay` is capped at 0 to 10 ms (up to 40 ms when impaired).
- PipeWire audio adds Opus silence DTX suppression so idle audio does not keep the playout buffer elevated.
- PipeWire capture negotiates `SPA_META_VideoDamage` and skips full video re-encodes on cursor-only updates when `show_cursor` is off. VA-API bumps `TR_VAAPI_DMABUF_CACHE_SIZE` from 4 to 8.
- Portal/EIS input drops redundant monitor wakeups and preserves discrete scroll detents.

### Fedora and KDE Plasma 6.8+ support

- `linux/packaging/rpm/tailremote.spec` targets Fedora and RHEL on `x86_64` and `aarch64`, with `firewalld` XML, exact runtime dependencies, guarded `systemd-update-helper` scriptlets, and Release hardening (`-Os` cold code, `-O3` media hot paths, PIE, `RELRO`/`BIND_NOW`, `_FORTIFY_SOURCE=3`, stack clash protection, CFI/BTI, build IDs, and unwind tables plus frame pointers for `backtrace()` and `perf`).
- `tailremote-host.service` loads optional `~/.config/tailremote/telemetry.env`, sets `Slice=session.slice`, `ManagedOOMPreference=avoid`, `OOMScoreAdjust=-200`, `UMask=0077`, and `LimitNOFILE=8192`, and keeps PAM `unix_chkpwd`, CUDA, and Mesa JIT working.
- The in-app updater points to `jaygz316/tailremote`, detects RPM installs via `/usr/lib/sysimage/rpm/rpmdb.sqlite`, adds `ptyxis` and `kgx` terminals, and supports `dnf`, `rpm-ostree` (Atomic Desktops), and `rpm`.
- KDE Plasma 6 support adds PAM remote unlock, DPMS wake via `org.freedesktop.ScreenSaver.SimulateUserActivity` and `kscreen-doctor --dpms on`, deferred portal starts while locked with exponential backoff (500 ms to 10 s), and KWin `/Scripting` window pull and restore (`POST /api/displays/{id}/pull-windows`).
- The viewer adds virtual display presets (Fold `1104x960@2x`, Tablet `1280x800@2x`, 1080p `1920x1080@1x`, 1440p `2560x1440@1x`) and persists per-device auto-recreation preferences in `localStorage` (`tailremote.virtualDisplay`).

### Optional telemetry and Prometheus metrics

Telemetry is off by default. It activates only when `VLOGS_URL` / `TAILREMOTE_VLOGS_URL` or `GLITCHTIP_DSN` / `TAILREMOTE_GLITCHTIP_DSN` is set, and `TAILREMOTE_NO_TELEMETRY=1` forces it off. When enabled, the host streams scrubbed JSONLine logs and structured `tailremote.UsageMetric` events to VictoriaLogs, reports fatal crashes and errors to GlitchTip, and saves crash backtraces to `~/.cache/tailremote/last-crash.log`.

The local HTTP API also exposes Prometheus 0.0.4 metrics at `GET /api/metrics` (`tailremote_up`, `tailremote_info`, `tailremote_displays_total`, `tailremote_portal_timeouts_total`, `tailremote_sessions_active`, and per-session gauges labeled by `codec`, `encoder`, `capture`, and `direct`).

## Architecture

<div align="center">
<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/assets/architecture-dark.svg" />
  <source media="(prefers-color-scheme: light)" srcset="docs/assets/architecture-light.svg" />
  <img src="docs/assets/architecture-dark.svg" width="900" alt="TailRemote architecture from native hosts to web and native viewers" />
</picture>
</div>

<br />

| Component | Stack |
| :--- | :--- |
| **Linux host** (`linux/`) | C11, Wayland Hub and SNI tray, PipeWire audio, Wayland/wlroots and `xdg-desktop-portal` capture and input, NVENC/VA-API/x264/OpenH264, `TailOpus`, POSIX sockets |
| **macOS host** (`macos/`) | Swift, AppKit, ScreenCaptureKit, VideoToolbox, AudioToolbox, CGVirtualDisplay, `Network.framework` |
| **Windows host** (`windows/`) | C++, Win32/Direct2D, DXGI/WGC, WMF/NVENC/AMF/QSV, WASAPI, `TailOpus`, signed VDD, Winsock2 |
| **[`TailRTC`](tailrtc/README.md)** | Pure-C11 WebRTC stack: ICE/STUN, DTLS 1.2, SRTP, TWCC/GCC congestion control, SCTP DataChannels, Audio RED, AV1/HEVC/H.264 RTP packetizers |
| **`TailVision`** | Pure-C11 closed-loop bitrate and image quality controller |
| **`TailHTTP`** | Zero-dependency RFC 9112 HTTP/1.1 server serving the embedded web UI and signaling, with dual HTTP/TLS on port `7444` in Direct mode |

## CLI

All hosts ship the `tailremote` CLI with plain-text output (see [SKILL.md](SKILL.md) for agent usage):

```sh
tailremote up                                              # Start the Linux host in the foreground
tailremote status                                          # URL, codecs, encoders, displays, sessions, and pkg=rpm
tailremote start                                           # Start host silently and print URL (macOS / Windows)
tailremote stop                                            # Stop host (Linux: systemctl --user stop tailremote-host.service)
tailremote wake <peer|mac>                                 # Wake a sleeping peer over LAN or Tailnet relay
tailremote display add --width 1920 --height 1080 --hidpi  # Create a 2x HiDPI virtual display (macOS)
```

## Optional telemetry configuration

Create `~/.config/tailremote/telemetry.env` (mode `0600`) with your own endpoints:

```sh
VLOGS_URL=https://vlogs.example.com/insert/jsonline
GLITCHTIP_DSN=https://publickey@glitchtip.example.com/1
APP_ENV=production
```

Set `TAILREMOTE_NO_TELEMETRY=1` to disable telemetry even if the file exists. Restart the service after changing it, then check local status and Prometheus metrics:

```sh
tailremote status
curl -sS -H "X-TailRemote-Local: $(cat ~/.config/tailremote/local.key)" http://127.0.0.1:7442/api/metrics
```

## Build from source

### Fedora 44 dependencies

```sh
sudo dnf install cmake ninja-build gcc pkgconf-pkg-config wayland-devel wayland-protocols-devel \
  libdrm-devel pipewire-devel openssl-devel pam-devel systemd-devel libei-devel rpm-build python3
```

### Linux build, test, and RPM packaging

```sh
VER="$(git describe --tags --abbrev=0 | sed 's/^v//')"
cmake -S linux -B linux/build -G Ninja -DCMAKE_BUILD_TYPE=Release -DTAILREMOTE_VERSION="$VER"
cmake --build linux/build --parallel
ctest --test-dir linux/build --output-on-failure

./linux/packaging/rpm/build-rpm.sh \
  --binary linux/build/tailremote \
  --version "$VER" \
  --arch x86_64 \
  --out-dir dist

sudo dnf install -y "dist/tailremote-${VER}-1.x86_64.rpm"
systemctl --user daemon-reload
systemctl --user enable --now tailremote-host.service
```

### macOS and Windows

```sh
# macOS (Swift 5.10+ / Xcode Command Line Tools + CMake)
./tailrtc/scripts/build_mbedtls_min.sh
./macos/install.sh
open ~/Applications/TailRemote.app

# Windows (CMake 3.24+ / Visual Studio 2022 Build Tools)
.\windows\build.ps1 -Architecture x64
```

See [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md) for benchmark harnesses and end-to-end test scripts.

## Upstream and license

This repository tracks [LewisOrton/tailremote](https://github.com/LewisOrton/tailremote) via a weekly GitHub Actions sync workflow (`.github/workflows/sync-upstream.yml`) that opens pull requests from upstream `main`.

Original TailRemote is built by [Lewis Orton](https://lewiso.com/about).

<div align="center">

<sub>
Licensed under <a href="LICENSE">AGPL-3.0</a> · <a href="SECURITY.md">Security</a> · <a href="THIRD_PARTY_LICENSES.md">Third-Party Licenses</a> · Not affiliated with Tailscale Inc.
</sub>

</div>
