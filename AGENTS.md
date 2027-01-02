# AGENTS.md — tailremote (Fedora RPM + Telemetry Fork)

Fork of [LewisOrton/tailremote](https://github.com/LewisOrton/tailremote) (`jaygz316/tailremote`) with first-class **Fedora RPM packaging/updater support**, **hardware AV1 + zero-copy NVENC DMA-BUF/HDR10**, **stream profiles**, and **optional VictoriaLogs + GlitchTip telemetry**.

## Remotes & Sync

- **Push remote:** `origin` (`https://github.com/jaygz316/tailremote.git`)
- **Upstream remote (never push):** `upstream` (`https://github.com/LewisOrton/tailremote.git`)
- Sync upstream releases via `git fetch upstream --tags && git merge upstream/main` (or rebase local commits onto the new upstream tag).
- Do not commit `dist/` or `linux/build/`.

## Architecture Overview

Upstream TailRemote is a pure-C11 ultra-low-latency remote desktop host over Tailscale & LAN:

- `linux/` — Native C11 Wayland host (PipeWire audio, Wayland/wlroots & `xdg-desktop-portal` capture/input, NVENC/VA-API/x264/OpenH264 encoding, native Wayland Hub UI & tray, Wake-on-LAN, in-app updater, CLI).
- `tailrtc/` — Shared pure-C11 WebRTC/DTLS/SRTP/SCTP stack (OpenSSL 3 backend on Linux).
- `tailvision/` — Shared adaptive video bitrate/quality controller.
- `shared/` — Shared C headers and codecs (`TailOpus.c`, `MiniQr.c`, wire/capture helpers).
- `web/` — Browser viewer static assets (minified via `scripts/minify-web.py` during packaging).
- `macos/`, `windows/` — Upstream macOS (Swift) and Windows (C++) hosts.
- `tests/linux/` — Python packaging and HTTP contract tests (`test_deb_packaging_contract.py`, `test_rpm_packaging_contract.py`, `test_tailhttp_contract.py`).

## Fork Additions

### KDE Plasma 6.8 Portal, DPMS Wake, Virtual Display Panel Persistence & Window Pull
- `linux/src/capture/portal/tr_portal_kde.h` & `linux/src/capture/portal/tr_portal_kde.c` — Detects KDE Plasma (`XDG_CURRENT_DESKTOP`/`XDG_SESSION_DESKTOP`), checks `logind` `LockedHint` before portal starts, wakes DPMS via `org.freedesktop.ScreenSaver.SimulateUserActivity` + `kscreen-doctor --dpms on`, and exposes KWin `/Scripting` window pull/restore helpers.
- `linux/src/capture/portal/tr_portal_kde_plasma.h` & `linux/src/capture/portal/tr_portal_kde_plasma.c` — Keeps virtual displays (`Virtual-virtual-xdp-kde-`) at the lowest KWin priority (last screen index) via `kscreen-doctor` (handling KDE Plasma 6.8.4's omitted `"enabled"` field), tracks baseline non-virtual panels, catches Plasma 6.8's `p.screen === 0` / `lastScreen === 0` bug on newly added virtual-display panels by probing live KWin dock windows via `/Scripting` `callDBus` (falling back to `plasmashellrc` `[Horizontal<N>]`/`[Vertical<N>]` size headers), fixes those panels to `screen=vs` / `lastScreen=vs` before KWin closes the virtual output, snapshots their IDs to `~/.config/tailremote/kde_vdisp_panels.json` (overridable via `TAILREMOTE_KDE_VDISP_STATE_PATH`), and restores their screen and horizontal length bounds on reconnect. Hooked from `tr_portal_virtual.c` with unit tests in `linux/tests/test_kde_vdisp_plasma.c`.
- `linux/src/capture/tr_portal_session.c` — Defers portal starts while locked on KDE, retries wake via `tr_portal_wake_kde`, and adds thread-safe exponential Start-timeout backoff (500ms..10s) incrementing `tr_telemetry_inc_portal_timeout()`.
- `linux/src/capture/tr_capture_displays.c` — Calls `tr_portal_wake_kde_dpms()` on KDE.
- `linux/src/host/tr_host_sessions.c` & `linux/src/host/tr_host_status.c` — Adds `POST /api/displays/{id}/pull-windows` (`mode`: `active`/`all`/`restore`) and reports `"windowPull"` in `/api/status`.
- `web/panels.js` — Adds virtual display presets (Fold `1104x960@2x`, Tablet `1280x800@2x`, 1080p `1920x1080@1x`, 1440p `2560x1440@1x`), active preset highlighting, an **Auto-connect** (`On`/`Off`) toggle, and Pull Active Window / Return Windows buttons when `windowPull === true`.
- `web/virtual-display-prefs.js`, `web/app.js`, `web/display-mode.js`, `web/index.html`, `tests/virtual-display-prefs.test.mjs` — Persists per-device virtual display auto-recreation preferences (`tailremote.virtualDisplay` in `localStorage`) including `enabled`, `matchViewer`, `displayId`, and custom preset geometry so disconnecting still runs the host's 3-second idle cleanup while reconnecting automatically recreates the virtual display at its saved size.

### Zero-Copy NVENC DMA-BUF & HDR10 (Desktop NVIDIA)
- `linux/src/encoder/tr_nvenc_dmabuf.h` & `linux/src/encoder/tr_nvenc_dmabuf.c` — Headless EGL/GL FBO blit + CUDA GL interop (`DMA-BUF FD -> eglCreateImageKHR -> glEGLImageTargetTexture2DOES -> glBlitFramebuffer -> GL_RGBA8/GL_RGBA16 dst_tex -> cuGraphicsGLRegisterImage -> cuGraphicsSubResourceGetMappedArray -> cuMemcpy2DAsync -> NVENC`), handling scaling, `y_invert`, and tiled NVIDIA modifiers (e.g. `0x300000000e08014`) in one GPU pass without `cuGraphicsEGLRegisterImage`. Uses a process-wide shared NVIDIA `EGLDisplay` (matching `0x10de` DRM device files before `eglInitialize`), 8-slot `EGLImageKHR` LRU cache (keyed when `dmabuf_id != 0`), explicit `DMA_BUF_IOCTL_EXPORT_SYNC_FILE` + `eglCreateSyncKHR`/`eglWaitSyncKHR`, `GL_NEAREST` for 1:1 blits, `glFlush()` instead of `glFinish()`, and `GL_RGBA16` + PTX `pack_rgba16_to_abgr10` for zero-copy 10-bit HDR10 (`ABGR2101010`/`XBGR2101010` -> `NV_ENC_BUFFER_FORMAT_ABGR10`).
- `linux/src/encoder/tr_nvenc_abi.h`, `linux/src/encoder/tr_encoder_nvenc_probe.c`, `linux/src/encoder/tr_encoder_nvenc.c`, `linux/src/encoder/tr_nvenc_scale.c` — `CU_CTX_SCHED_BLOCKING_SYNC`, dedicated non-blocking `CUstream` wired via `nvEncSetIOCudaStreams`, Preset P4/P3 (`TAILREMOTE_NVENC_PRESET` override, fallback to P1), Spatial AQ (`aqStrength = 8`), `NV_ENC_TWO_PASS_QUARTER_RESOLUTION` (with init fallback), `lowDelayKeyFrameScale = 2`, tightened VBV (`bitrate_bps / 8`), `bitstreamRestrictionFlag = 1` on H.264/HEVC VUI, and direct `ABGR10` SHM HDR10 fast-path.
- `linux/src/capture/pipewire/tr_pw_dmabuf_mods.h` & `linux/src/capture/pipewire/tr_pw_dmabuf_mods.c` — Dynamically dlopens `libEGL.so.1` and queries `eglQueryDmaBufModifiersEXT` for SDR (`XRGB8888`) and HDR (`ABGR2101010`) modifiers (preferring NVIDIA `0x10de` DRM devices before `eglInitialize` and never calling `eglTerminate()`), falling back to `[LINEAR, INVALID]` when unavailable or `TAILREMOTE_PW_NO_EGL_MODS=1`.
- `linux/src/capture/tr_capture_wayland_dmabuf.c`, `linux/src/capture/tr_capture_pipewire.c`, `linux/src/capture/tr_capture_pipewire_cursor.c`, `linux/src/capture/pipewire/tr_capture_hdr.c`, `linux/src/host/tr_host_media.c` — Allows NVIDIA render nodes in wlroots GBM capture when `tr_nvenc_supports_dmabuf` succeeds, offers real tiled EGL DMA-BUF modifiers before `LINEAR` in PipeWire SDR/HDR10 negotiation (`pod_buf[8192]`, `SPA_FORMAT_VIDEO_maxFramerate` with `+1` Hz headroom, default `6` buffers), prefers native tiled modifiers in `tr_pw_select_dmabuf_modifier()`, and requires 3 consecutive DMA-BUF encode failures before downgrading to SHM.

### End-to-End Hardware AV1 Encoding
- `tailrtc/src/rtp_av1.c`, `tailrtc/src/sdp.c`, `tailrtc/src/sdp_answer.c`, `tailrtc/src/tailrtc.c`, `tailrtc/src/tailrtc_send.c`, `tailrtc/src/rtp_rtcp.c` — Adds `TAILRTC_CODEC_AV1`, AOM RTP payloadizer (strips TD/PADDING OBUs and inline LEB128 size fields, `W=0` multi-OBU packing with `Z`/`Y`/`N`/`M` bits), AV1 SDP offer/answer negotiation (`profile=0` preferred, fallback to H.264/H.265), and unit tests in `tailrtc/tests/test_rtp_packetizer.c` and `tailrtc/tests/test_sdp.c`.
- `linux/src/encoder/tr_nvenc_abi.h`, `linux/src/encoder/tr_encoder_nvenc.c`, `linux/src/encoder/tr_encoder_nvenc_probe.c`, `linux/src/encoder/tr_encoder.c` — Adds NVENC SDK 12.0 AV1 ABI (`NV_ENC_LEVEL_AV1_AUTOSELECT = 24`, `NV_ENC_CONFIG_AV1`), `TR_CODEC_AV1`, `tr_encoder_supports_av1()`, and runtime AV1→H.264 fallback.
- `linux/src/host/tr_host_status.c`, `linux/src/host/tr_host_offer.c`, `linux/src/host/tr_host_media.c`, `linux/src/main.c` — Advertises `"AV1"` in `/api/status` and `tailremote status`, negotiates/encodes AV1 sessions, and reports active codec.
- `web/codec.js`, `web/app.js`, `web/session.js`, `web/panels.js`, `web/panel-stream.js`, `tests/codec-sdp.test.mjs` — Adds `supportsEfficientAV1`, `AV1` `profile=0` sorting, `?codec=av1` + persisted `prefs.codec`, auto `AV1 → H265 → H264` selection with decode-failure fallback (HDR keeps `H265` Main10), and a **Codec** segmented control in the stream panel.
- `linux/tests/hardware/test_nvenc_hw.c` — Hardware CTest (`SKIP_RETURN_CODE 77` if no NVENC GPU) verifying `h264`/`hevc`/`av1` probe, real 1280×720@60 NVENC AV1 encode with Sequence Header OBU fed through `tailrtc_av1_packetize_frame`, and real GBM DMA-BUF HEVC zero-copy encode (preferring NVIDIA `0x10de` render node on hybrid systems).

### Stream Profiles, Multi-Backend Encoder Selection & Advanced Panel
- `tailrtc/include/tailrtc.h`, `tailrtc/src/tailrtc_internal.h`, `tailrtc/src/tailrtc.c`, `tailrtc/src/tailrtc_media.c`, `tailrtc/src/bwe/pacer.h`, `tailrtc/src/bwe.c`, `tailrtc/src/wire/slab.h`, `tailrtc/src/tailrtc_bwe.h` — Adds thread-safe `tailrtc_set_low_latency_mode()`, expires stale `last_audio_send_us` before entering the low-latency branch, caps RTP `playout-delay` to `0..10 ms` on clean `<15 ms` paths (up to `40 ms` when impaired) even while audio is active, expands gigabit headroom (`TAILRTC_SLAB_SLOTS = 4096`, `TAILRTC_HISTORY_SLOTS = 4096`, `TAILRTC_BWE_PKT_RING = 8192`, 4 MB `SO_SNDBUF`/`SO_RCVBUF`, `AUDIO_VIDEO_BURST_LIMIT = 262144`, audio pace cap `750 Mbps`, clean-LAN initial start up to `50 Mbps` and `growth_per_sec = 2.00`), and allows mid-frame completion in low-latency mode.
- `linux/include/tr_encoder.h`, `linux/src/encoder/tr_encoder.c`, `linux/src/encoder/tr_nvenc_abi.h`, `linux/src/encoder/tr_encoder_nvenc.c`, `linux/src/encoder/tr_encoder_vaapi.c`, `linux/src/encoder/tr_vaapi_buffers.c`, `linux/src/encoder/tr_encoder_sw.c` — Adds `tr_encoder_backend_t` (`AUTO`/`NVENC`/`VAAPI`/`SW`), `tr_stream_profile_t` (`AUTO`/`GAMING`/`QUALITY`/`SAVER`), `tr_encoder_preset_t` (`AUTO`/`P1`..`P7`), `tr_encoder_probe_backends()`, `tr_encoder_supports_dmabuf_for_backend()`, NVENC `P5`–`P7` GUIDs with `LOW_LATENCY` tuning fallback (zero B-frames enforced across all profiles), AV1 High Tier (`tier = 1`) for `bitrate_bps > 100 Mbps` with tier-0 init fallback, Gaming (`P1`, single-pass, VBV `/10`, skips `tr_refresh_fps()` 6 fps settle reconfigures) and Quality (`P6`/`P5`, full-res 2-pass, AQ strength `10`, VBV `/4`) tuning, plus VA-API VBV/QP window and x264/OpenH264 preset tuning.
- `linux/src/host/tr_host_internal.h`, `linux/src/host/tr_host_status.c`, `linux/src/host/tr_host_offer.c`, `linux/src/host/tr_host_sessions.c`, `linux/src/host/tr_host_media.c` — Advertises `"encoders"`, `"supportsStreamProfiles": true`, and `"maxBitrateMbps": 500` in `/api/status`; accepts `"profile"`, `"encoder"`, `"encoderPreset"`, `"lowLatency"`, and `maxBitrateMbps` up to `500` (defaults: `auto=100`, `gaming=150`, `quality=250` Mbps; initial pre-BWE target `25 Mbps`) on `/api/offer` and live `/api/sessions/{id}/stream` (re-initializing the encoder on profile/backend/preset change without disconnecting); and exposes `"profile"`, `"encoderPreset"`, and `"capture"` in `/api/sessions/{id}/stats`.
- `web/stream-profiles.js`, `web/panel-stream.js`, `web/panels.js`, `web/app.js`, `web/session.js`, `web/codec.js`, `web/overlay.js`, `web/rtc-stats.js`, `web/i18n.js`, `web/style.css`, `tests/stream-profiles.test.mjs` — Adds stacked **Mode** control (`Maxxing`, `Gaming`, `Quality`, `Data Saver`) with live `role="status"` description, top-level **Swap Ctrl/Cmd** toggle (matching upstream `v2.6.2`), plus **Advanced & diagnostics** controls (Codec, Encoder backend, Encoder preset, Frame rate cap, Max bitrate up to 500 Mbps with defaults `auto=100`, `gaming=150`, `quality=250`, Latency buffer `Auto`/`Min`/`Smooth`, HDR toggle on HDR displays, Refresh image, Reset advanced), live `createJitterBufferController()` mode switching (`min` uses `10 ms` / `20 ms` to avoid 0 ms WireGuard drops), 60 fps minimum enforcement outside Data Saver (and ignoring `<60` fps caps in `gaming`), DMA-BUF/SHM + profile tags in Host Encoder diagnostics, richer quality report diagnostics (`profile`, `capture`, `framesPerSecond`, `framesDropped`, `decoderImplementation`, `powerEfficientDecoder`, `jitterBufferDelayMs`), and full legacy host payload compatibility.

### Fedora RPM Packaging, Hardening, firewalld & Fork Release/Sync Workflows
- `linux/CMakeLists.txt`, `tailrtc/CMakeLists.txt`, `tailvision/CMakeLists.txt` — Release builds use `-Os` for cold code and `-O3` on media hot paths (`tailopus`, `tr_sw_csc.c`, `tr_vaapi_upload.c`, `tr_encoder_nvenc.c`, `tr_nvenc_dmabuf.c`, `tr_nvenc_scale.c`, `tr_encoder_vaapi.c`, cursor blend, Wayland capture, `tr_cursor_hash.c`, `tr_audio_pipewire.c`, `tr_host_media.c`, and `tailrtc` RTP/AV1/SRTP/BWE/SCTP/slab/send/transport/media files) with PIE (`-fPIE -pie`), `-Wl,-z,relro,-z,now`, `-Wl,-O1`, `-Wl,--hash-style=gnu`, `-fno-semantic-interposition`, `-fstack-protector-strong`, `-fstack-clash-protection`, `-D_FORTIFY_SOURCE=3`, `-fcf-protection`/`-mbranch-protection=standard`, `-Wl,--build-id=sha1`, `-fasynchronous-unwind-tables`, and `-fno-omit-frame-pointer` (preserving glibc `backtrace()` stacks for GlitchTip, `perf`, and `coredumpctl`).
- `linux/packaging/rpm/tailremote.spec` — Parameterized RPM spec for Fedora/RHEL (`x86_64`, `aarch64`) with `_userunitdir` fallback for non-Fedora rpmbuild hosts, disabling debuginfo/build-id/re-strip for prebuilt stripped binaries, declaring exact runtime `Requires`/`Recommends` (`(intel-media-driver or libva-intel-media-driver)`, `mesa-libgbm`, `libglvnd-egl`, `(libglvnd-opengl or libglvnd-glx)`, `pam-libs`)/`Suggests` (`libkscreen`, `xorg-x11-drv-nvidia-cuda-libs`), guarded `firewall-cmd --reload` in `%post`/`%postun`, and guarded `systemd-update-helper` user unit scriptlets in `%post`/`%preun`/`%postun`.
- `linux/packaging/rpm/tailremote.xml` — `firewalld` service definition exposing `tcp/7443` and `tcp/7444`, installed to `/usr/lib/firewalld/services/tailremote.xml`.
- `linux/packaging/rpm/build-rpm.sh`, `linux/packaging/deb/build-deb.sh`, `linux/packaging/arch/PKGBUILD` — Build `.rpm`, `.deb`, and `.pkg.tar.zst` packages without stripping `.note.ABI-tag` so `GNU_RELRO` remains intact.
- `linux/packaging/tailremote-host.service` — Adds `EnvironmentFile=-%h/.config/tailremote/telemetry.env`, `pipewire.socket`/`xdg-desktop-portal.service` ordering, `Slice=session.slice`, `ManagedOOMPreference=avoid`, `OOMScoreAdjust=-200`, `UMask=0077`, and `LimitNOFILE=8192` (explicitly avoiding `NoNewPrivileges`/`MemoryDenyWriteExecute`/`PrivateDevices` so PAM `unix_chkpwd`, CUDA, and Mesa JIT stay functional).
- `linux/src/host/tr_update.h` & `linux/src/host/tr_update.c` — Repoints `TR_UPDATE_DEFAULT_URL` (overridable via CMake `TAILREMOTE_UPDATE_URL`) and RPM fallback URLs/prerelease `~` filenames to `jaygz316/tailremote`, checks `/usr/lib/sysimage/rpm/rpmdb.sqlite` ahead of `dpkg`, adds Fedora Workstation `ptyxis`/`kgx` terminals, and handles `rpm-ostree` (Atomic Desktops) + `dnf` + `rpm` cleanly without falling through on `dnf` failure.
- `linux/src/host/tr_host_lock.c`, `linux/src/capture/portal/tr_portal_kde.c`, `linux/src/capture/tr_portal_virtual.c` — Enables KDE Plasma 6 PAM remote unlock (`org.freedesktop.impl.portal.desktop.kde`/`org.kde.KWin`), sets `startup->error` when locked, clears stale KWin `tailremote_pull` scripts before loading and invokes `/Scripting/Script<id>.run`, and only caches `kwin_wayland --version` when parsing succeeds.
- `linux/src/util/tr_diag.c` — Reports `pkg=rpm` in `tailremote status` when `rpm -q --quiet tailremote` succeeds.
- `tests/linux/test_rpm_packaging_contract.py` — Contract tests verifying spec dependencies, `firewalld` reload + `systemd-update-helper` scriptlets, prerelease version normalization, and real `rpmbuild` + `rpm -qp` output when `rpmbuild` is installed.
- `.github/workflows/ci-checks.yml` — Runs `build-linux-rpm` across `fedora:43` and `fedora:44` with `openssl`, `dbus-daemon`, `desktop-file-validate`, pinned `esbuild`/`terser`, and `GNU_RELRO` verification, and includes `test_telemetry` in Arch ASan/UBSan tests.
- `.github/workflows/release.yml` — Unified multi-platform release workflow building macOS (`arm64` `.dmg`, `.zip`, `.tar.xz`; signed when Apple secrets exist, ad-hoc otherwise), Windows (`x64` `-setup.exe`, `.zip`; SignPath when secrets exist, unsigned otherwise), Arch (`x86_64` `.pkg.tar.zst`), Debian (`amd64` + `arm64` `.deb`), and Fedora (`x86_64` + `aarch64` `.rpm`), generating unversioned aliases + `.sha256`, `SHA256SUMS.txt`, and unified `latest.json` on `v*` tags or `workflow_dispatch`.
- `.github/workflows/sync-upstream.yml` — Weekly merge from `LewisOrton/tailremote` into `sync/upstream` opening a PR via `gh`.

### Linux Runtime, Audio, Input & WebRTC Transport Optimizations
- `tailrtc/src/tailrtc.c`, `tailrtc/src/tailrtc_transport.c`, `tailrtc/src/tailrtc_media.c`, `tailrtc/src/tailrtc_send.c`, `tailrtc/src/slab.c` — Sets DSCP `AF41` (`0x88`) on IPv4/IPv6 UDP sockets for Wi-Fi WMM `AC_VI`, replaces `pipe()`/`select()` with Linux `eventfd()`/`ppoll()`, names and raises `tailrtc-io` priority (`-5`), removes `audio_lock` from the SPSC audio ring, throttles empty-ring playout-delay checks to 250 ms while keeping immediate expiry on mute/timeout, and batches up to 16 SRTP-protected RTP packets per `sendmmsg()` syscall via `tailrtc_slab_peek_at()`.
- `linux/src/tr_audio_pipewire.c` — Adds Opus silence DTX suppression (stops sending 3-byte silence frames after 2 consecutive frames so `tailrtc` restores 0–20 ms playout delay and full burst throughput when idle).
- `linux/src/capture/pipewire/tr_capture_refresh.c`, `linux/src/capture/tr_capture_pipewire_cursor.c`, `linux/src/encoder/tr_vaapi_internal.h` — Negotiates `SPA_META_VideoDamage`, skips full video re-encodes on cursor-only updates when `show_cursor` is off, and bumps `TR_VAAPI_DMABUF_CACHE_SIZE` from `4` to `8`.
- `linux/src/capture/tr_portal_dbus_input.c`, `linux/src/capture/tr_portal_eis.c`, `linux/src/tr_input_wayland.c`, `linux/src/input/tr_input_wire.h`, `linux/src/input/tr_input_portal.c` — Eliminates redundant monitor wakeups, duplicate `eis` dispatches, and Wayland FD polls on pointer events in Portal/EIS mode, and preserves `is_pixel` for discrete scroll detents (`ei_device_scroll_discrete` / `zwlr_virtual_pointer_v1_axis_discrete`).
- `linux/src/capture/tr_capture_pipewire_shape.c`, `linux/src/capture/cursor/tr_cursor_theme.c` — Raises cursor theme poll interval to 15 s and queries GNOME cursor settings via D-Bus `org.freedesktop.portal.Settings.Read` before falling back to `popen("gsettings ...")`.

### Modular VictoriaLogs, GlitchTip & Prometheus Metrics
- `linux/src/util/tr_glitchtip.h` & `linux/src/util/tr_glitchtip.c` — GlitchTip DSN parser, JSON escaping, Sentry Store API v7 formatter, and `libcurl`-based fail-open event sender (`platform: "native"`, `release: "tailremote@<ver>"`, 3s timeout).
- `linux/src/util/tr_telemetry.h` & `linux/src/util/tr_telemetry.c` — Dormant unless `VLOGS_URL`/`TAILREMOTE_VLOGS_URL` or `GLITCHTIP_DSN`/`TAILREMOTE_GLITCHTIP_DSN` is set (and disabled with `TAILREMOTE_NO_TELEMETRY=1`). Loads `~/.config/tailremote/telemetry.env`, dynamically allocates its 256-entry ring buffer only when VictoriaLogs ingestion is enabled (avoiding 285 KiB static `.bss`), scrubs tokens/Bearer headers/cookies/DSN credentials while preserving harmless `session=/org/freedesktop/login1/...` D-Bus object paths, tracks `tr_telemetry_inc_portal_timeout()`, emits structured `tag="tailremote.UsageMetric"` INFO events (`session_heartbeat` every 5m in `tr_host.c`, `session_end` in `tr_host_media.c`), classifies `stderr` lines (`FATAL`/`WARN`/`ERROR`/`INFO`), captures fatal crash backtraces to `~/.cache/tailremote/last-crash.log`, and tees `stderr` asynchronously via a non-blocking pipe -> ring buffer -> flusher thread.
- `linux/src/host/tr_host_metrics.c` & `linux/src/host/tr_host_http.c` — Serves Prometheus 0.0.4 text at `GET /api/metrics` (`tailremote_up`, `tailremote_info`, `tailremote_displays_total`, `tailremote_portal_timeouts_total`, `tailremote_sessions_active`, and per-session gauges labeled by `codec`, `encoder`, `capture`, `direct`), respecting local-key and direct-mode auth guards.
- `linux/src/main.c` — Enables telemetry only for long-running modes (`up`, `panel`), never short CLI commands.
- `linux/tests/test_telemetry.c` — Tests DSN parsing, env file loading, line classification, secret scrubbing + `login1` path preservation, portal timeout counter, JSONLine formatting, and live loopback HTTP POST.

## Optional Telemetry Configuration

Telemetry is disabled by default. To enable it, create `~/.config/tailremote/telemetry.env` (mode `0600`) with placeholder keys replaced by your own endpoints:

```sh
VLOGS_URL=https://vlogs.example.com/insert/jsonline
GLITCHTIP_DSN=https://publickey@glitchtip.example.com/1
APP_ENV=production
```

Set `TAILREMOTE_NO_TELEMETRY=1` to force telemetry off even if a config file exists. Never commit secrets or `telemetry.env`.

## Build, Test, Package & Install Commands

```bash
# Configure, build, and run all C + Python tests
VER="$(git describe --tags --abbrev=0 | sed 's/^v//')"
cmake -S linux -B linux/build -G Ninja -DCMAKE_BUILD_TYPE=Release -DTAILREMOTE_VERSION="$VER"
cmake --build linux/build --parallel
ctest --test-dir linux/build --output-on-failure

# Build Fedora RPM
./linux/packaging/rpm/build-rpm.sh \
  --binary linux/build/tailremote \
  --version "$VER" \
  --arch x86_64 \
  --out-dir dist

# Install / upgrade on Fedora and restart user service
sudo dnf install -y "dist/tailremote-${VER}-1.x86_64.rpm"   # or dnf reinstall -y
systemctl --user daemon-reload
systemctl --user enable --now tailremote-host.service
systemctl --user restart tailremote-host.service

# Verify status and Prometheus metrics
tailremote status
curl -sS -H "X-TailRemote-Local: $(cat ~/.config/tailremote/local.key)" http://127.0.0.1:7442/api/metrics
```

## Fedora 44 Build Dependencies

```bash
sudo dnf install cmake ninja-build gcc pkgconf-pkg-config wayland-devel wayland-protocols-devel \
  libdrm-devel pipewire-devel openssl-devel pam-devel systemd-devel libei-devel rpm-build python3
```
