# tnprelay Features and Protocol Support

This document describes the components, protocols, supported features, CLI flags, and bring-up commands in `tnprelay`. For build prerequisites, quick-start steps, and hardware interoperability, see [`../README.md`](../README.md).

---

## 1. Architecture Overview

| Component | Path | Purpose |
| --- | --- | --- |
| `libtnp` | `include/tnp/`, `src/libtnp/` | Core TNP protocol library (framing, EP0, discovery, LED, EDID, VDC 1.5, G1 USB, G1 audio). |
| `panod` | `src/panod/` | Multi-interface discovery daemon and per-MAC relay dispatcher. |
| `panotest` | `src/panotest/` | Hardware diagnostic and bring-up relay (status, EDID, LED, button, pattern, VDC color bars). |
| `panosim` | `src/panosim/` | Mock Pano G2 Rev B responder for automated tests without hardware. |
| `Xpano` | `src/xpano/` | Standalone Xorg video (`pano_drv.so`) and XInput (`panoinput_drv.so`) DDX launcher for G1. |
| `pano-audio` | `src/panoaudio/` | Standalone PipeWire bridge daemon for G1 full-duplex audio (`AF_UNIX` `SOCK_SEQPACKET` IPC). |
| `panovnc` | `src/panovnc/` | Clean-room C11 VNC (RFB 3.3/3.7/3.8) to TNP relay for G1. |
| `panordp` | `src/panordp/` | FreeRDP 3 RDP to TNP relay for G1. |
| `login_ui` | `include/tnp/login_ui.h`, `src/common/login_ui.c` | Shared interactive on-screen login window for `panovnc` and `panordp`. |

---

## 2. Core Library, Discovery, and Diagnostics

### `libtnp` (`include/tnp/`, `src/libtnp/`)
- **TNP Framing & Codec (`codec.c`):** Header encode/decode for UDP `8320` (discovery) and `8321` (stream), endpoint multiplexing, and EP0 opcode encoding.
- **Reliable Stream Session (`session.c`):** `SYN` / `SYN+ACK` / `ACK` / `NACK` / `RST` state machine, EP0 `CFG`/`MEM` register reads and writes, EP0 interrupt callbacks (button press), non-blocking `MSG_DONTWAIT` receives, and EP1/3/4/5 send paths.
- **Discovery (`discover.c`):** Stateless `DGRAM` broadcast and unicast probes returning board ID, FPGA revision, MAC, IP, and serial number.
- **Peripherals (`led.c`, `edid.c`):** LED color/state control and I2C EDID 128-byte reader, validator, and preferred-timing parser.
- **Video (`video.c`):** G1 LPDDR and ICS307 clock setup, timing generator presets, VDC 1.5 Endpoint 1 encoders (`fill_rect`, solid RLE, 2-color, 4-color, general RLE, `mem_blit`), and EP5 32×32 ARGB/2-color hardware cursor.
- **G1 USB Host (`usb.c`):** Strictly guarded by `cfg[0x00] == TNP_BOARD_G1`. Initializes the NXP ISP1760 controller over EP4 (toggling `mem[0x00F0]` bit 0 only), recursively enumerates the 2-level G1 hub chain (internal hub → SMSC USB2513 Multi-TT hub), supports live hotplug scanning, and reads boot-protocol HID keyboards and mice (with HID LED sync for Num/Caps/Scroll Lock).
- **G1 Audio (`audio.c`):** Strictly guarded by `cfg[0x00] == TNP_BOARD_G1`. Configures the Wolfson WM8750BL codec over I2C (`0x00340000`) and streams full-duplex signed 8-bit (`S8`) mono PCM over Endpoint 3 (`48000`, `44100`, `22050`, or `8000` Hz), with 1st-order error-feedback noise-shaped `S16_LE` → `S8` playback conversion and hardware FIFO tracking (`mem[0x4004]`).

### `panod` (`src/panod/`)
- Multi-interface L2 broadcast and routed unicast/CIDR discovery.
- Strict `/etc/panologic/devices.conf` lookup: exact MAC section (case-insensitive, `:` or `-`) or `[default]` fallback, with **no inheritance**.
- Direct `execv()` child launch (no shell) with `%i`, `%m`, `%M`, `%b`, `%B`, `%r`, `%s`, `%%` placeholders and `PANO_*` environment variables.
- Dual-mode `autoconnect = false` button trigger (`DGRAM MemRead(0x00ff)` with automatic fallback to an idle TNP session interrupt watcher for stock G2 firmware that ignores `DGRAM MemRead`).
- Exponential restart backoff on child exits.
- Hot-reload via `SIGHUP` and `inotify` (keeps unchanged relays running, restarts changed entries, stops disabled entries, rejects invalid configs).

### `panotest` & `panosim`
- **`panosim`:** Mock Pano G2 Rev B responder used by `./tests/run_integration.sh` to validate discovery, dispatch, hot-reload, button triggers, and clean shutdown without physical hardware.
- **`panotest`:** Safe hardware bring-up tool (does **not** run G1 DDR init writes or touch `0x00f0` reset; `--set-timing` is opt-in only):

```sh
# 1. Verify TNP discovery (UDP 8320 -> 8321):
./build/panod -f -v -c ./etc/discovery.conf.example -d ./etc/devices.conf.example

# 2. Read-only status, EDID, LED demo, and button watch:
./build/panotest --ip <device-ip> --dump-regs --led-demo --button-watch 10 --mode status

# 3. Hardware test pattern (0x3001 = 2/3):
./build/panotest --ip <device-ip> --mode pattern --hold 10

# 4. VDC 1.5 Endpoint 1 color bars:
./build/panotest --ip <device-ip> --mode vdc-bars --hold 15
```

---

## 3. X11 Relay (`Xpano`, `pano_drv.so`, `panoinput_drv.so`, `pano-audio`)

Standalone Xorg video (`ABI_VIDEODRV_VERSION 25.2`, `HW_SKIP_CONSOLE`) and native XInput (`ABI_XINPUT_VERSION 24.4`) DDX modules plus a thin launcher wrapping `/usr/lib/xorg/Xorg` for stock Pano Logic G1 clients.

- **Board Guard:** `pano_drv.so` checks `cfg[0x00] == TNP_BOARD_G1` (`0x00050000`) during `PanoPreInit` and exits with an error for non-G1 clients (such as G2) before any DDR, video, USB, or audio writes, matching `panovnc` and `panordp`.
- **Video & HW Cursor:** Builds against `third_party/xserver` (`xorg-server-21.1.16`) and `src/xpano/xorg_compat/`. Negotiates EDID preferred mode (`--geometry` override, `1024x768` fallback), initializes G1 LPDDR + ICS307 + VDC 1.5, tracks dirty regions with Xorg `Damage`, packs 24bpp tiles in ≤1400 B UDP packets, and drives the native 32×32 ARGB/2-color cursor on EP5 + `mem[0x3021]`.
- **USB HID Input:** `pano_drv.so` polls G1 ISP1760 HID devices and sends events to `panoinput_drv.so` (`PanoKbd` / `PanoMouse`) over local `AF_UNIX` `SOCK_DGRAM` IPC (`include/tnp/input_ipc.h`). Disable with `--no-usb`.
- **Audio ↔ PipeWire Bridge (`pano-audio`):** Connects over `AF_UNIX` `SOCK_SEQPACKET` IPC (`include/tnp/audio_ipc.h`) and creates virtual `Audio/Sink` (`pano-<ip>-sink`, stereo `S16_LE`) and `Audio/Source` (`pano-<ip>-source`, mono `S16_LE`) PipeWire nodes. Uses PipeWire software volume with WM8750BL hardware mute forwarding (`0x05` DAC soft-mute / ADC mute) to avoid double attenuation. `Xpano` continues gracefully without audio if PipeWire is absent or `--no-audio` is set.
- **Session Modes:** `--exec <cmd>` (or `-- <argv...>`), `--xdmcp-query <host>`, `--xdmcp-broadcast`, passive `--display :N`, and `--no-hardware`.
- **Audio CLI Flags:** `--no-audio`, `--audio-rate <48000|44100|22050|8000>`, `--audio-socket <path>`, `--audio-bin <path>`.

```sh
# Local command session (auto EDID mode + USB HID + PipeWire audio):
./build/Xpano --ip 10.0.0.2 --exec /usr/bin/xterm

# XDMCP classic X terminal mode:
./build/Xpano --ip 10.0.0.2 --xdmcp-query 10.0.0.3

# Passive X display with fixed resolution (USB disabled):
./build/Xpano --ip 10.0.0.2 --display :10 --geometry 1024x768 --no-usb

# Offline headless smoke test (no Pano hardware):
./build/Xpano --no-hardware --geometry 800x600 --exec true
```

---

## 4. VNC Relay (`panovnc`)

Clean-room C11 VNC (`RFB 3.3 / 3.7 / 3.8`) to TNP relay for stock Pano Logic G1 clients. Rejects non-G1 boards (`cfg[0x00] != TNP_BOARD_G1`) before any hardware initialization.

- **Authentication & TLS:**
  - `None` (type 1)
  - `VNCAuth` (type 2): pure C11 DES-ECB; accepts plaintext or 8-/16-byte `vncpasswd` files (`--passwd-file`) or `$PANO_VNC_PASSWORD`
  - `VeNCrypt 0.2` (type 19): `X509*` (verified via system CA + optional `--ca-file` + host/IP check, `--tls-insecure` opt-out), anonymous `TLS*`, and `Plain` (OpenSSL)
  - `Tight` security (type 16): tunnel/auth capability negotiation and post-`ServerInit` capability handling
  - `Apple Remote Desktop` / ARD (type 30): DH + MD5 + AES-128-ECB (OpenSSL 3)
- **Encodings & Pseudo-Encodings:** `Raw`, `CopyRect` (overlap-safe + direct `tnp_vdc_mem_blit()`), `RRE`, `Hextile`, `ZRLE` (`zlib`), `Tight` (Fill, Copy/Palette/Gradient, JPEG via `libjpeg`), `RichCursor` (G1 EP5 32×32 ARGB HW cursor), `DesktopSize`, `ExtendedDesktopSize`, `QEMU Extended Key Event`, and `Fence`.
- **Resolution Negotiation:** Uses G1 EDID preferred mode (or `--geometry` override, `1024×768` fallback) → sends `SetDesktopSize` if `ExtendedDesktopSize` is supported → switches G1 preset timing if available → centered letterbox fallback.
- **Input:** G1 ISP1760 USB HID polling, US QWERTY KeySym + QEMU XT scancodes, Caps/Num/Scroll Lock LED sync, scroll buttons, and clean exit on disconnect or Pano button (`--reconnect <sec>` optional).
- **Audio:** `--audio <auto|qemu|pipewire|none>` (default `auto`), `--no-audio`, `--audio-rate <hz>`, `--audio-socket <path>`, `--audio-bin <path>`. Supports native RFB QEMU Audio (`-259`, `S16_LE` stereo → noise-shaped G1 EP3 `S8` mono) and automatic fallback to `pano-audio` over `AF_UNIX` `SOCK_SEQPACKET` IPC.
- **Adaptive Interactive Login GUI:** Uses probe-first RFB auth detection so missing credentials prompt locally on the G1 without consuming failed-auth attempts or timing out the server. Auto-adapts between compact Password-only mode (`VNCAuth`/`TLSVnc`/`X509Vnc`) and Username + Password mode (`VeNCrypt Plain`/`ARD`). Initializes G1 USB HID for login even under `--view-only` (unless `--no-usb`), then suppresses forwarding during the session. Exits with an error on missing/bad credentials only under `--no-hardware` or when USB HID is unavailable.

```sh
# Basic VNC connection (EDID negotiation + USB HID + HW cursor + auto audio):
./build/panovnc --ip 10.0.0.2 --host 10.0.0.10 --port 5900

# Interactive on-screen password prompt with custom background and placement:
./build/panovnc --ip 10.0.0.2 --host 10.0.0.10 --login-gravity se --login-margin 48,36 --login-background bg.jpg --no-hostname

# Password file + self-signed VeNCrypt TLS:
./build/panovnc --ip 10.0.0.2 --host 10.0.0.10 --passwd-file ~/.vnc/passwd --tls-insecure

# Apple Remote Desktop / macOS Screen Sharing:
./build/panovnc --ip 10.0.0.2 --host 10.0.0.20 --port 5900 --user macuser --passwd-file ~/.vnc/ard.pw

# Offline smoke test (no Pano hardware):
./build/panovnc --no-hardware --host 127.0.0.1:59 --max-frames 1 --verbose
```

---

## 5. RDP Relay (`panordp`)

FreeRDP 3 to TNP relay for stock Pano Logic G1 clients. Rejects non-G1 boards (`cfg[0x00] != TNP_BOARD_G1`) before any hardware initialization.

- **Graphics & Display:** `PIXEL_FORMAT_BGRX32` software GDI + `RDPGFX` dynamic pipeline (`--no-gfx` falls back to GDI/RFX), plus `DISP` dynamic display control for EDID preferred mode negotiation (`--geometry` override, `1024×768` fallback, letterbox fallback).
- **Security & Auth:** NLA/CredSSP, TLS, and RDP security (`--user`, `--domain`, `--passwd-file` or `$PANO_RDP_PASSWORD`, `--no-nla`). Strict CA verification by default; `--cert-tofu` trusts new certificates on first use and rejects changes; `--cert-ignore` accepts untrusted/self-signed certificates for the session.
- **Cursor & Input:** G1 EP5 32×32 ARGB hardware cursor (`--no-hw-cursor` to disable, large-pointer crop and hotspot clamping) and G1 ISP1760 USB HID keyboard/mouse forwarding (`--no-usb`, `--view-only`, XT Set-1 extended scancodes, Lock LED ↔ `KBD_SYNC_*` sync).
- **Concurrency:** Recursive mutex protects G1 session, USB, and framebuffer state across FreeRDP worker threads alongside `MSG_DONTWAIT` socket reads.
- **Audio (`RDPSND`, `AUDIN`, PipeWire):** Custom FreeRDP 3 `pano` backends for `RDPSND` playback (stereo/mono `S16_LE` resampled and noise-shaped to G1 WM8750BL/EP3 `S8` mono, with volume/mute sync) and `AUDIN` mic capture (G1 EP3 capture resampled to the negotiated RDP PCM format). Flags: `--audio <auto|rdp|pipewire|none>` (default `auto`), `--no-audio`, `--no-mic`, `--audio-rate <48000|44100|22050|8000>`, `--audio-socket <path>`, `--audio-bin <path>`. `--audio pipewire` removes static `rdpsnd` and bridges G1 audio to `pano-audio`.
- **Interactive NLA Login GUI:** Probe-first `AuthenticateEx` aborts immediately when NLA requires credentials and none are supplied, preventing server timeouts while the user types. Accepts `DOMAIN\user` in the Username field, displays auth error feedback, and retries on failure or disconnect.

```sh
# Basic RDP connection (EDID negotiation + USB HID + HW cursor + RDPSND/AUDIN):
./build/panordp --ip 10.0.0.2 --host 10.0.0.11 --user alice --passwd-file ~/.rdp/pw

# Interactive NLA login prompt with custom placement and background:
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

---

## 6. Shared Interactive Login GUI (`include/tnp/login_ui.h`, `src/common/login_ui.c`)

Self-contained XRGB8888 renderer and USB HID input state machine shared by `panovnc` and `panordp` (does not add PNG/JPEG/math dependencies to `libtnp.a`).

- **Visual Design:** Darkened sky-blue rounded window (`#509BCE` → `#357FB6`, border `#81B8D9`), clean-room geometric stroke font, smooth blurred SDF drop shadows behind labels, and a red status pill for auth/connection errors.
- **3-State Submit Button:** Circular right-arrow button vertically centered on the Password field:
  - Inactive: transparent (window blue shows through), white outline and white arrow.
  - Hover or keyboard focus: yellow fill (`#FFD43B`) and black arrow (white focus ring when focused).
  - Pressed: black fill, yellow outline, and yellow arrow.
- **Card Modes & Dimensions:**
  - Username + Password (default for `panordp` and `panovnc` `VeNCrypt Plain`/`ARD`): `460×232` (with hostname header) or `460×202` (`--no-hostname`). Accepts `DOMAIN\user` in the Username box for RDP.
  - Password-only (compact mode for `panovnc` `VNCAuth`/`TLSVnc`/`X509Vnc`): `460×158` (with hostname header) or `460×128` (`--no-hostname`). Tab cycles strictly between Password and Submit.
- **CLI Options (shared by `panovnc` and `panordp`):**
  - `--login-gravity <nw|n|ne|e|se|s|sw|w|c>`: window anchor position (default `c`).
  - `--login-margin <N|X,Y>`: distance in pixels from screen edges (default `32,32`).
  - `--login-background <path>`: optional `.png` or `.jpg` image, aspect-preserving cover-scaled behind the window (solid black fallback if omitted or if image libs are absent).
  - `--no-hostname`: hide the hostname/IP header and divider line.
- **Security:** Password buffers are zeroed on failure retry, reconnect, and exit.

---

## 7. References

- [`PROTOCOL_NOTES.md`](PROTOCOL_NOTES.md) — verified G1/G2 TNP register maps, I2C controllers, G1 ISP1760 EP4 format, G1 WM8750BL/EP3 audio protocol, and current G2 DVI/USB findings.
- [`../etc/discovery.conf.example`](../etc/discovery.conf.example) — sample `panod` daemon configuration.
- [`../etc/devices.conf.example`](../etc/devices.conf.example) — sample per-MAC and `[default]` dispatch table.
