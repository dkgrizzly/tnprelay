# tnprelay

Clean-room C11 discovery, dispatch, and relay suite for stock **Pano Logic** G1/G2 zero clients speaking the original **TNP** (UDP 8320/8321) protocol.

## Phase 1 Components

- **`libtnp`** (`include/tnp/`, `src/libtnp/`): TNP header/endpoint/EP0 codec, reliable stream session (`SYN`/`ACK`/`NACK`/`RST`, EP0 register access, EP0 interrupts, EP1/3/4 send), stateless `DGRAM` discovery, LED helpers, EDID I2C reader & parser, and VDC 1.5 Endpoint 1 encoders.
- **`panod`** (`src/panod/`): Multi-interface L2 broadcast + routed unicast/CIDR discovery daemon, strict `/etc/panologic/devices.conf` lookup (with `[default]` fallback and **no inheritance**), direct `execv()` relay launcher, dual-mode `autoconnect = false` button detection (`DGRAM 0x00ff` with automatic idle TNP session fallback), exponential restart backoff, and `SIGHUP` + `inotify` hot-reload.
- **`panotest`** (`src/panotest/`): Phase 1 test relay for verifying real G2 hardware (TNP session, read-only register dump, EDID, LED demo, button watcher, hardware pattern `0x3001=2/3`, and VDC 1.5 Endpoint 1 color bars).
- **`panosim`** (`src/panosim/`): Mock Pano G2 Rev B responder for automated end-to-end testing without physical hardware.

## Build & Test

Phase 1 (`libtnp`, `panod`, `panotest`, `panosim`) requires only a C11 compiler, POSIX `make`, and Linux headers (`inotify`, `signalfd`, `prctl`).

`make all` also builds the Phase 2 `Xpano` Xorg DDX modules (`pano_drv.so`, `panoinput_drv.so`), which require:
- The `third_party/xserver` submodule (`xorg-server-21.1.16` headers)
- Build dependencies: `pkg-config`, `libpixman-1-dev`, and `x11proto-dev` (`xproto`)
- Optional build dependency for `pano-audio` (PipeWire relay): `libpipewire-0.3-dev` (auto-detected via `pkg-config`)
- Runtime dependency for `Xpano`: `xserver-xorg-core` (`/usr/lib/xorg/Xorg`)
- Optional build dependencies for `panovnc`: `zlib1g-dev`, `libjpeg-dev` (or `libjpeg62-turbo-dev`), and `libssl-dev` (all auto-detected via `pkg-config`)
- Optional build dependencies for `panordp`: `freerdp3-dev` and `libwinpr3-dev` (auto-detected via `pkg-config`)
- Optional build dependencies for `--login-background` PNG/JPEG images in `panovnc` and `panordp`: `libpng-dev` and `libjpeg-dev` (auto-detected via `pkg-config`; falls back to solid black background if absent)
- Optional runtime dependency for `pano-audio`: `pipewire` plus a session manager (e.g. `wireplumber`). `Xpano` continues gracefully without audio if PipeWire is absent or `--no-audio` is passed.

```sh
git submodule update --init --depth 1
make all
make test
```

## Configuration

- `/etc/panologic/discovery.conf` — daemon settings (see `etc/discovery.conf.example`).
- `/etc/panologic/devices.conf` — per-MAC and `[default]` dispatch table (see `etc/devices.conf.example`).

```sh
sudo make install
sudo cp /etc/panologic/discovery.conf.example /etc/panologic/discovery.conf
sudo cp /etc/panologic/devices.conf.example /etc/panologic/devices.conf
```

## Real Pano G2 Bring-Up Checklist

1. **Discovery check:**
   ```sh
   ./build/panod -f -v -c ./etc/discovery.conf.example -d ./etc/devices.conf.example
   ```
   Confirm the G2 replies on UDP `8320 -> 8321` with MAC, board ID (`0x08010000` Rev B / `0x08010002` Rev C), FPGA revision, and serial.

2. **Read-only status, EDID, LED & button check:**
   ```sh
   ./build/panotest --ip <g2-ip> --dump-regs --led-demo --button-watch 10 --mode status
   ```
   Note: `panotest` does **not** run G1 DDR init writes or touch `0x00f0` reset. `--set-timing` is opt-in only.

3. **Hardware test pattern (`0x3001 = 2/3`):**
   ```sh
   ./build/panotest --ip <g2-ip> --mode pattern --hold 10
   ```

4. **VDC 1.5 Endpoint 1 color bars:**
   ```sh
   ./build/panotest --ip <g2-ip> --mode vdc-bars --hold 15
   ```

## Phase 2 Components

- **`Xpano` + `pano_drv.so` + `panoinput_drv.so`** (`src/xpano/`): Standalone Xorg video (`ABI_VIDEODRV_VERSION 25.2`, `HW_SKIP_CONSOLE`) and native XInput (`ABI_XINPUT_VERSION 24.4`) DDX drivers plus thin launcher wrapping `/usr/lib/xorg/Xorg` for stock Pano G1 clients:
  - **Milestone 1 (Video + HW Cursor):** Builds against `third_party/xserver` (`xorg-server-21.1.16`) and `src/xpano/xorg_compat/` headers. Negotiates EDID preferred mode (`--geometry` override, `1024x768` fallback), initializes G1 LPDDR + ICS307 + VDC 1.5, tracks dirty regions via Xorg `Damage`, encodes 24bpp tiles (`fill_rect`, solid RLE, 2-color, 4-color, general RLE) in ≤1400B UDP packets, and drives the native 32×32 ARGB/2-color hardware cursor via EP5 + `mem[0x3021]`.
  - **Milestone 2 (G1 USB HID Input):** `libtnp` (`src/libtnp/usb.c`) initializes the G1 ISP1760 USB host over EP4 (strictly guarded by `cfg[0x00] == TNP_BOARD_G1`, toggling `mem[0x00F0]` bit 0 only), recursively enumerates the 2-level G1 hub chain (internal hub → SMSC USB2513 Multi-TT hub) and downstream boot-protocol HID keyboards/mice with live hotplug scanning, and feeds `panoinput_drv.so` (`PanoKbd` / `PanoMouse`) over local `AF_UNIX` `SOCK_DGRAM` IPC (`include/tnp/input_ipc.h`). Disable with `--no-usb`.
  - **Milestone 3 (G1 Audio ↔ PipeWire Relay):** `libtnp` (`src/libtnp/audio.c`) configures the G1 Wolfson WM8750BL codec over I2C (`0x00340000`) and performs full-duplex signed 8-bit (`S8`) mono PCM streaming over Endpoint 3 (`48 kHz` default; `44.1 / 22.05 / 8 kHz` supported, strictly guarded by `cfg[0x00] == TNP_BOARD_G1`), with 1st-order error-feedback noise-shaped `S16_LE` → `S8` playback conversion and hardware FIFO tracking (`mem[0x4004]`). The standalone `pano-audio` PipeWire bridge (`src/panoaudio/main.c`) connects over `AF_UNIX` `SOCK_SEQPACKET` IPC (`include/tnp/audio_ipc.h`) and exposes virtual `Audio/Sink` (`pano-<ip>-sink`, stereo `S16_LE`) and `Audio/Source` (`pano-<ip>-source`, mono `S16_LE`) nodes, using PipeWire software volume with WM8750BL hardware mute forwarding (`0x05` DAC soft-mute / ADC mute). Flags: `--no-audio`, `--audio-rate <48000|44100|22050|8000>`, `--audio-socket <path>`, `--audio-bin <path>`.
  - Session modes: `--exec <cmd>` (or `-- <argv...>`), `--xdmcp-query <host>`, `--xdmcp-broadcast`, or passive (`--display :N`).

```sh
# Local session command on G1 (auto EDID mode + USB HID):
./build/Xpano --ip 10.0.0.2 --exec /usr/bin/xterm

# XDMCP classic X terminal mode:
./build/Xpano --ip 10.0.0.2 --xdmcp-query <xdmcp-host>

# Passive X display with fixed resolution (USB disabled):
./build/Xpano --ip 10.0.0.2 --display :10 --geometry 1024x768 --no-usb

# Offline headless smoke test (no Pano hardware):
./build/Xpano --no-hardware --geometry 800x600 --exec true
```

## Phase 3 Components

- **`panovnc`** (`src/panovnc/`): Clean-room C11 VNC (RFB 3.3/3.7/3.8) → TNP relay for stock Pano Logic G1 clients (strictly guarded by `cfg[0x00] == TNP_BOARD_G1`):
  - **Milestone 1 (Core Video, TLS, Input):**
    - Auth/TLS: `None`, `VNCAuth` (pure C11 DES-ECB, plaintext or 8-/16-byte `vncpasswd` `--passwd-file`, or `$PANO_VNC_PASSWORD`), and `VeNCrypt 0.2` (`X509*` verified via system CA + optional `--ca-file` + host/IP check, `--tls-insecure` opt-out, plus anonymous `TLS*` and `Plain` via OpenSSL).
    - Encodings: `Raw`, `CopyRect` (overlap-safe + direct `tnp_vdc_mem_blit()`), `RRE`, `Hextile`, `ZRLE` (`zlib`), `Tight` (Fill, Copy/Palette/Gradient, JPEG via `libjpeg`), `RichCursor` (G1 EP5 32×32 ARGB HW cursor), `DesktopSize`, `ExtendedDesktopSize`, `QEMU Extended Key Event`, and `Fence`.
    - Resolution negotiation: G1 EDID preferred (or `--geometry` override, `1024×768` fallback) → request remote `SetDesktopSize` if `ExtendedDesktopSize` supported → switch G1 preset timing if supported → centered letterbox fallback.
    - Input: G1 ISP1760 USB HID polling, US QWERTY KeySym + QEMU XT scancodes, Caps/Num/Scroll Lock LED sync, scroll buttons, and clean exit on disconnect or Pano button (`--reconnect <sec>` optional).
  - **Milestone 2 (Audio + Extended Auth):**
    - Audio (`--audio <auto|qemu|pipewire|none>`, `--no-audio`, `--audio-rate`, `--audio-socket`, `--audio-bin`): supports native RFB QEMU Audio (`-259`, `S16_LE` stereo → noise-shaped G1 EP3 `S8` mono) and automatic fallback to the standalone `pano-audio` PipeWire bridge (`AF_UNIX` `SOCK_SEQPACKET` IPC).
    - Extended Auth: Apple Remote Desktop (`type 30`, DH + MD5 + AES-128-ECB via OpenSSL 3) and Tight security (`type 16`, tunnel/auth capability negotiation + post-`ServerInit` capability handling).
  - **Interactive Login GUI** (`include/tnp/login_ui.h`, `src/common/login_ui.c`):
    - Shared with `panordp`. Uses probe-first RFB auth detection so missing credentials prompt locally on the G1 without consuming failed-auth attempts or triggering server timeouts.
    - Auto-adapts by RFB auth type: compact Password-only card (`460×158` with header, `460×128` with `--no-hostname`) for `VNCAuth`/`TLSVnc`/`X509Vnc`, and Username + Password card (`460×232` / `460×202`) for `VeNCrypt Plain` and `ARD`.
    - Falls back to the login GUI with the server's error message if CLI/env credentials are rejected (or on connection errors during login flow), exiting with an error only under `--no-hardware` or when USB HID is unavailable. Initializes G1 USB HID for login even with `--view-only` (unless `--no-usb`), then suppresses forwarding once the VNC session starts.
    - Flags: `--login-gravity <nw|n|ne|e|se|s|sw|w|c>` (default `c`), `--login-margin <N|X,Y>` (default `32,32`), `--login-background <png|jpg>`, and `--no-hostname`.

```sh
# Basic VNC connection (EDID negotiation + USB HID + HW cursor + auto audio):
./build/panovnc --ip 10.0.0.2 --host 10.0.0.10 --port 5900

# Interactive on-screen password prompt with custom background and positioning:
./build/panovnc --ip 10.0.0.2 --host 10.0.0.10 --login-gravity se --login-margin 48,36 --login-background bg.jpg --no-hostname

# Password file + self-signed VeNCrypt TLS:
./build/panovnc --ip 10.0.0.2 --host 10.0.0.10 --passwd-file ~/.vnc/passwd --tls-insecure

# Apple Remote Desktop / macOS Screen Sharing:
./build/panovnc --ip 10.0.0.2 --host 10.0.0.20 --port 5900 --user macuser --passwd-file ~/.vnc/ard.pw

# Offline smoke test (no Pano hardware):
./build/panovnc --no-hardware --host 127.0.0.1:59 --max-frames 1 --verbose
```

## Phase 4 Components

- **`panordp`** (`src/panordp/`): FreeRDP 3 → TNP relay for stock Pano Logic G1 clients (strictly guarded by `cfg[0x00] == TNP_BOARD_G1`):
  - **Milestone 1 (Core Video, TLS/NLA, DISP, Input):**
    - Graphics & Display: `PIXEL_FORMAT_BGRX32` GDI + `RDPGFX` dynamic pipeline (`--no-gfx` falls back to GDI/RFX), plus `DISP` dynamic display control for EDID preferred mode negotiation (`--geometry` override, `1024×768` fallback, letterbox fallback).
    - Security & Auth: NLA/CredSSP, TLS, and RDP security (`--user`, `--domain`, `--passwd-file` or `$PANO_RDP_PASSWORD`, `--no-nla`); strict CA verification by default with `--cert-tofu` (stores new cert, rejects changes) and `--cert-ignore` (accepts untrusted/self-signed certs for the session).
    - Cursor & Input: G1 EP5 32×32 ARGB hardware cursor (`--no-hw-cursor` to disable, large-pointer crop/hotspot clamping) and G1 ISP1760 USB HID keyboard/mouse forwarding (`--no-usb` / `--view-only`, XT Set-1 extended scancodes, Lock LED ↔ `KBD_SYNC_*` sync).
    - Thread-safe TNP I/O with recursive mutex guarding G1 session/USB access from FreeRDP worker threads and `MSG_DONTWAIT` socket reads.
  - **Milestone 2 (Audio: `RDPSND`, `AUDIN`, PipeWire Bridge):**
    - Audio flags: `--audio <auto|rdp|pipewire|none>` (default `auto`), `--no-audio`, `--no-mic`, `--audio-rate <48000|44100|22050|8000>`, `--audio-socket <path>`, and `--audio-bin <path>`.
    - Custom FreeRDP 3 `pano` backends for `RDPSND` playback (stereo/mono `S16_LE` resampled and noise-shaped to G1 WM8750BL/EP3 `S8` mono, with volume/mute sync) and `AUDIN` mic capture (G1 EP3 capture resampled to the negotiated RDP PCM format).
    - Optional `--audio pipewire` mode bridges G1 audio to the standalone `pano-audio` daemon over `AF_UNIX` `SOCK_SEQPACKET` IPC (removing static `rdpsnd` when RDP audio is inactive).
  - **Interactive NLA Login GUI** (`include/tnp/login_ui.h`, `src/common/login_ui.c`):
    - Shared with `panovnc`. Uses a probe-first `AuthenticateEx` flow: when the RDP server demands NLA and no credentials were supplied, the probe aborts immediately and presents the on-screen login window so the server never times out while the user types.
    - Supports `DOMAIN\user` syntax in the Username field, rounded sky-blue window with soft blurred label drop shadows, 3-state circular submit button (inactive white outline/arrow, hover/focus yellow fill + black arrow, pressed black fill + yellow outline/arrow), error-pill feedback, and automatic retry on auth failure or connection error.
    - Flags: `--login-gravity <nw|n|ne|e|se|s|sw|w|c>` (default `c`), `--login-margin <N|X,Y>` (default `32,32`), `--login-background <png|jpg>`, and `--no-hostname`.

```sh
# Basic RDP connection (EDID negotiation + USB HID + HW cursor + RDPSND/AUDIN):
./build/panordp --ip 10.0.0.2 --host 10.0.0.11 --user alice --passwd-file ~/.rdp/pw

# Interactive NLA login prompt with custom position and background:
./build/panordp --ip 10.0.0.2 --host 10.0.0.11 --login-gravity se --login-margin 48,36 --login-background bg.jpg --no-hostname

# PipeWire bridge instead of RDP audio channels:
./build/panordp --ip 10.0.0.2 --host 10.0.0.11 --audio pipewire --user alice --passwd-file ~/.rdp/pw

# Self-signed TLS / xrdp without NLA (playback only, mic disabled):
./build/panordp --ip 10.0.0.2 --host 10.0.0.11 --port 3389 --no-nla --cert-ignore --no-mic

# Trust-on-first-use certificate pinning:
./build/panordp --ip 10.0.0.2 --host 10.0.0.11 --cert-tofu

# Offline smoke test (no Pano hardware):
./build/panordp --no-hardware --host 127.0.0.1:13389 --no-nla --cert-ignore --max-frames 2 --verbose
```

## Roadmap

- `panovnc` Milestones 1 & 2 complete (core RFB 3.8, VeNCrypt/ARD/Tight auth, QEMU Audio, PipeWire bridge, adaptive interactive login GUI).
- `panordp` Milestones 1 & 2 complete (FreeRDP 3 `RDPGFX`/`DISP`, NLA/TLS/cert policies, EP5 HW cursor, USB HID, `RDPSND`/`AUDIN`, PipeWire bridge, interactive NLA login GUI).

## Documentation

- [`docs/PROTOCOL_NOTES.md`](docs/PROTOCOL_NOTES.md) — verified G1/G2 TNP register maps, I2C controller layout, G1 ISP1760 EP4 wire format, G1 WM8750BL/EP3 audio protocol, and current G2 DVI/USB status.

## License

Licensed under the [MIT License](LICENSE).
