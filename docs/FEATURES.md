# tnprelay Features and Protocol Support

This document describes the components, protocols, supported features, CLI flags, and bring-up commands in `tnprelay`. For build prerequisites, quick-start steps, and hardware interoperability, see [`../README.md`](../README.md).

---

## 1. Architecture Overview

| Component | Path | Purpose |
| --- | --- | --- |
| `libtnp` | `include/tnp/`, `src/libtnp/` | Core TNP protocol library (framing, EP0, discovery, LED, EDID, VDC 1.5, G1/G2 video & audio, G1 USB). |
| `panod` | `src/panod/` | Multi-interface discovery daemon and per-MAC relay dispatcher. |
| `panotest` | `src/panotest/` | Hardware diagnostic and bring-up relay (status, EDID, LED, button, pattern, VDC color bars). |
| `panosim` | `src/panosim/` | Mock Pano G2 Rev B responder for automated tests without hardware. |
| `Xpano` | `src/xpano/` | Standalone Xorg video (`pano_drv.so`) and XInput (`panoinput_drv.so`) DDX launcher for G1 and G2 (video/audio). |
| `pano-audio` | `src/panoaudio/` | Standalone PipeWire bridge daemon for G1/G2 full-duplex audio (`AF_UNIX` `SOCK_SEQPACKET` IPC). |
| `panovnc` | `src/panovnc/` | Clean-room C11 VNC (RFB 3.3/3.7/3.8) to TNP relay for G1 and G2 (video/audio). |
| `panordp` | `src/panordp/` | FreeRDP 3 RDP to TNP relay for G1 and G2 (video/audio). |
| `panospice` | `src/panospice/` | `spice-client-glib-2.0` + `libusbredirparser` SPICE to TNP relay for G1 (full) and G2 (video/audio). |
| `ui_gfx` | `include/tnp/ui_gfx.h`, `src/common/ui_gfx.c` | Shared XRGB8888 rendering, font, background loader, cursor, keyboard, and layout primitives. |
| `login_ui` | `include/tnp/login_ui.h`, `src/common/login_ui.c` | Shared interactive on-screen login window for `panovnc`, `panordp`, `panospice`, and `lightdm-pano-greeter`. |
| `panochooser` | `src/panochooser/` | On-screen session/host chooser for G1 (full) and G2 (video) with two-stage screensaver/blanking idle pipeline. |
| `panosaver` | `src/panosaver/` | `Xpano` screensaver wrapper (`auto`, `xlock`, `xscreensaver`, `builtin`, or custom command). |
| `lightdm-pano-greeter` | `src/lightdm-greeter/` | Pure C11 + `libX11` LightDM greeter speaking LightDM's binary IPC protocol directly. |

---

## 2. Core Library, Discovery, and Diagnostics

### `libtnp` (`include/tnp/`, `src/libtnp/`)
- **TNP Framing & Codec (`codec.c`):** Header encode/decode for UDP `8320` (discovery) and `8321` (stream), endpoint multiplexing, and EP0 opcode encoding.
- **Reliable Stream Session (`session.c`):** `SYN` / `SYN+ACK` / `ACK` / `NACK` / `RST` state machine, EP0 `CFG`/`MEM` register reads and writes, EP0 interrupt callbacks (button press), non-blocking `MSG_DONTWAIT` receives, and EP1/3/4/5 send paths.
- **Discovery (`discover.c`):** Stateless `DGRAM` broadcast and unicast probes returning board ID, FPGA revision, MAC, IP, and serial number.
- **Peripherals (`led.c`, `edid.c`):** LED color/state control and I2C EDID 128-byte reader, validator, and preferred-timing parser.
- **Video (`video.c`):** Board-aware `tnp_ddr_init()` / `tnp_video_init()` helpers (`_g1` and `_g2` entry points). Configures G1 LPDDR + ICS307 or G2 pixel clock PLL (`0xa000`, `96.0 MHz` base, `D >= 3`) + CH7301C I2C3 wake (`0x5024..0x502b`, `high_clk` at `>= 65 MHz`), clamps G2 EDID timings to `<= 1920x1080` / `165 MHz` (`tnp_video_clamp_timing()`), sets VDC 1.5 (`2048`-px stride), provides Endpoint 1 encoders (`fill_rect`, solid RLE, 2-color, 4-color, general RLE, `mem_blit`), and supports the G1 EP5 32×32 ARGB/2-color hardware cursor.
- **G1 USB Host (`usb.c`):** Strictly guarded by `cfg[0x00] == TNP_BOARD_G1`. Initializes the NXP ISP1760 controller over EP4 (toggling `mem[0x00F0]` bit 0 only), recursively enumerates the 2-level G1 hub chain (internal hub → SMSC USB2513 Multi-TT hub), tracks general USB devices (`devs[]`, full config descriptors up to 1024 B, per-endpoint toggles), supports live hotplug scanning, Control/Bulk/Interrupt transfers (chunked payloads and `ISP_ATL_BULK_PAYLOAD`), raw INT PTD slots with shared read-to-clear `pending_int_donemap`, `tnp_usb_claim_raw()` / `tnp_usb_release_raw()` / `tnp_usb_reset_dev()`, and boot-protocol HID keyboards and mice (with HID LED sync for Num/Caps/Scroll Lock).
- **G1 & G2 Audio (`audio.c`):** `tnp_audio_init()` supports G1 (`cfg[0x00] == TNP_BOARD_G1`) and the G2 family (`tnp_board_is_g2()`), keeping `tnp_audio_init_g1()` guarded to G1. Configures the Wolfson WM8750BL codec over I2C (`0x00340000`, setting `CLKDIV2 = 1` / `R8 |= 0x040` on G2 for its `24.0 MHz` MCLK) and streams signed 8-bit (`S8`) mono PCM over Endpoint 3 (`48000`, `44100`, `22050`, or `8000` Hz) with 1st-order error-feedback noise-shaped `S16_LE` → `S8` playback conversion. On G1, TX pacing tracks the hardware consumed-byte counter in `mem[0x4004][31:16]`; on G2 (`mem[0x4004][31:16] == 0`), TX pacing uses wall-clock sample rate estimation with `0x4004` underrun/overflow monitoring.

### `panod` (`src/panod/`)
- Multi-interface L2 broadcast and routed unicast/CIDR discovery.
- Strict `/etc/panologic/devices.conf` lookup: exact MAC section (case-insensitive, `:` or `-`) or `[default]` fallback, with **no inheritance**.
- Direct `execv()` child launch (no shell) with `%i`, `%m`, `%M`, `%b`, `%B`, `%r`, `%s`, `%g` (optional `WxH` geometry), `%%` placeholders and `PANO_*` environment variables.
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

- **Board Guard:** `pano_drv.so` accepts stock G1 (`0x00050000`) and G2 family clients (`tnp_board_is_g2()`), rejecting other board IDs before hardware writes. On G2, `pano_drv.so` clamps EDID modes to `<= 1920x1080 / 165 MHz`, uses Xorg software cursor (EP5 hardware cursor register TBD), enables WM8750BL audio (`EP3`), and skips G1 ISP1760 USB initialization (EP7 USB host support pending).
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

Clean-room C11 VNC (`RFB 3.3 / 3.7 / 3.8`) to TNP relay for stock Pano Logic G1 (full) and G2 (video/audio; software cursor; G1 ISP1760 USB skipped until EP7 host support lands) clients.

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
- **Adaptive Interactive Login GUI:** Uses probe-first RFB auth detection so missing credentials prompt locally on the G1 without consuming failed-auth attempts or timing out the server. Auto-adapts between compact Password-only mode (`VNCAuth`/`TLSVnc`/`X509Vnc`) and Username + Password mode (`VeNCrypt Plain`/`ARD`). Initializes G1 USB HID for login even under `--view-only` (unless `--no-usb`), then suppresses forwarding during the session. Supports `--login-timeout <n>[s|m]`, resetting on any HID input and exiting `0` (after zeroing passwords) so control can return to `panochooser`. Exits with an error on missing/bad credentials only under `--no-hardware` or when USB HID is unavailable.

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

FreeRDP 3 to TNP relay for stock Pano Logic G1 (full) and G2 (video/audio; software cursor; G1 ISP1760 USB skipped until EP7 host support lands) clients.

- **Graphics & Display:** `PIXEL_FORMAT_BGRX32` software GDI + `RDPGFX` dynamic pipeline (`--no-gfx` falls back to GDI/RFX), plus `DISP` dynamic display control for EDID preferred mode negotiation (`--geometry` override, `1024×768` fallback, letterbox fallback).
- **Security & Auth:** NLA/CredSSP, TLS, and RDP security (`--user`, `--domain`, `--passwd-file` or `$PANO_RDP_PASSWORD`, `--no-nla`). Strict CA verification by default; `--cert-tofu` trusts new certificates on first use and rejects changes; `--cert-ignore` accepts untrusted/self-signed certificates for the session.
- **Cursor & Input:** G1 EP5 32×32 ARGB hardware cursor (`--no-hw-cursor` to disable, large-pointer crop and hotspot clamping) and G1 ISP1760 USB HID keyboard/mouse forwarding (`--no-usb`, `--view-only`, XT Set-1 extended scancodes, Lock LED ↔ `KBD_SYNC_*` sync).
- **Concurrency:** Recursive mutex protects G1 session, USB, and framebuffer state across FreeRDP worker threads alongside `MSG_DONTWAIT` socket reads.
- **Audio (`RDPSND`, `AUDIN`, PipeWire):** Custom FreeRDP 3 `pano` backends for `RDPSND` playback (stereo/mono `S16_LE` resampled and noise-shaped to G1 WM8750BL/EP3 `S8` mono, with volume/mute sync) and `AUDIN` mic capture (G1 EP3 capture resampled to the negotiated RDP PCM format). Flags: `--audio <auto|rdp|pipewire|none>` (default `auto`), `--no-audio`, `--no-mic`, `--audio-rate <48000|44100|22050|8000>`, `--audio-socket <path>`, `--audio-bin <path>`. `--audio pipewire` removes static `rdpsnd` and bridges G1 audio to `pano-audio`.
- **Interactive NLA Login GUI:** Probe-first `AuthenticateEx` aborts immediately when NLA requires credentials and none are supplied, preventing server timeouts while the user types. Accepts `DOMAIN\user` in the Username field, displays auth error feedback, and retries on failure or disconnect. Supports `--login-timeout <n>[s|m]`, resetting on any HID input and exiting `0` (after zeroing passwords) so control can return to `panochooser`.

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

## 6. SPICE Relay (`panospice`)

`libspice-client-glib-2.0` SPICE to TNP relay for stock Pano Logic G1 (full, including G1 ISP1760 USB redirection via `libusbredirparser`) and G2 (video/audio; software cursor; G1 ISP1760 USB skipped until EP7 host support lands) clients (`src/panospice/`). Reuses `src/panordp/{keymap,util,audio}.c` and the shared `login_ui` on a single GLib `GMainLoop`.

- **Display & Resize:** Supports `SPICE_SURFACE_FMT_32_xRGB`, `32_ARGB`, `16_565`, and `16_555` (both positive and negative strides). Reads G1 EDID preferred mode (`--geometry` override, `1024×768` fallback), switches G1 preset timings when possible (centered letterbox fallback), and requests guest monitor resize over `vdagent` when `agent-connected` is true.
- **Cursor & Input:** G1 EP5 32×32 ARGB hardware cursor (`--no-hw-cursor` to disable, cropped/hotspot-clamped) and G1 ISP1760 USB HID keyboard/mouse forwarding (`--no-usb`, `--view-only`, XT Set-1 `0x100|xt` scancodes, client and server mouse modes, scroll wheel buttons, bidirectional Lock LED sync).
- **Audio (`Playback`, `Record`, PipeWire):** Native SPICE `Playback` and `Record` channels resampled and noise-shaped to G1 WM8750BL/EP3 (`S8` mono), with volume/mute synchronization. Flags: `--audio <auto|spice|pipewire|none>` (default `auto`), `--no-audio`, `--no-mic`, `--audio-rate <48000|44100|22050|8000>`, `--audio-socket <path>`, `--audio-bin <path>`.
- **G1 USB Redirection (`spice_usb_chan.{h,c}`, `usb_bridge.{h,c}`):** Acquires the session `connection_id` via `spice_session_open_fd(session, -1)` and a `socketpair` probe on the first `SpiceUsbredirChannel`, then opens clean-room SPICE v2 `SPICE_CHANNEL_USBREDIR` connections (RSA-OAEP-SHA1 ticket auth, mini-header framing, `SET_ACK`/`ACK_SYNC`/`ACK`/`PING`/`PONG`) paired with `libusbredirparser` host instances bridged to `libtnp`'s G1 ISP1760 Control/Bulk/Interrupt API (up to 8 channels, with hotplug attach/detach).
  - `--usb-mode <all|non-hid|inputs>` (default `all`): `all` redirects every eligible G1 USB device including boot keyboard/mouse once connected (keeping them local during `login_ui`, and automatically falling back to native SPICE Inputs if the server offers 0 or fewer `USBREDIR` channels); `non-hid` keeps boot keyboard/mouse on SPICE Inputs and redirects all other devices; `inputs` disables `USBREDIR`.
  - `--usb-allow <VID:PID>` / `--usb-deny <VID:PID>` (repeatable, accepts `*` wildcard, case-insensitive hex): deny rules always win; when any allow rule is present, devices must match an allow rule.
  - On disconnect or return to `login_ui`, all redirected devices are released via `tnp_usb_release_raw()` so local keyboard/mouse immediately resume.
  - Isochronous transfers and USB 3 bulk streams are not supported on the G1 ISP1760 and return `usb_redir_inval`. TLS-only servers without a plaintext port fall back to SPICE Inputs for `USBREDIR`.
- **TLS & Interactive Login GUI:** Supports `--port`, `--tls-port`, `--unix-path`, `--ca-file`, `--host-subject`, `--tls-insecure`, `--user`, `--passwd-file`, and `$PANO_SPICE_PASSWORD`. On `SPICE_CHANNEL_ERROR_AUTH`, automatically selects compact Password-only mode (ticket auth) or Username + Password mode (SASL), honoring `--login-gravity`, `--login-margin`, `--login-background`, `--no-hostname`, and `--login-timeout <n>[s|m]`.

```sh
# Basic SPICE connection (EDID negotiation + USB redirection + audio):
./build/panospice --ip 10.0.0.2 --host 10.0.0.12 --port 5900

# Redirect only non-HID devices, deny a specific VID:PID:
./build/panospice --ip 10.0.0.2 --host 10.0.0.12 --port 5900 --usb-mode non-hid --usb-deny 046d:c52b

# Disable USB redirection (use native SPICE Inputs only):
./build/panospice --ip 10.0.0.2 --host 10.0.0.12 --port 5900 --usb-mode inputs

# TLS with CA verification and password file:
./build/panospice --ip 10.0.0.2 --host 10.0.0.12 --tls-port 5901 --ca-file ca.pem --passwd-file ~/.spice/pw

# Interactive login prompt with timeout (returns 0 to panochooser on inactivity):
./build/panospice --ip 10.0.0.2 --host 10.0.0.12 --port 5900 --login-timeout 2m

# Example headless QEMU SPICE server with audio and 2 USB redirection slots:
qemu-system-x86_64 -display none -vga qxl \
  -spice port=15931,addr=127.0.0.1,disable-ticketing=on \
  -audiodev spice,id=snd0 -device intel-hda -device hda-duplex,audiodev=snd0 \
  -device ich9-usb-ehci1,id=usb \
  -chardev spicevmc,name=usbredir,id=ur1 -device usb-redir,chardev=ur1,id=ud1 \
  -chardev spicevmc,name=usbredir,id=ur2 -device usb-redir,chardev=ur2,id=ud2

# Offline smoke test (no Pano hardware):
./build/panospice --no-hardware --host 127.0.0.1 --port 15931 --max-frames 2 --verbose
```

---

## 7. Shared UI Primitives and Login GUI (`ui_gfx`, `login_ui`)

Low-level drawing, layout, and input primitives live in `include/tnp/ui_gfx.h` and `src/common/ui_gfx.c` and are shared across `login_ui`, `panochooser`, and `lightdm-pano-greeter`. `login_ui` (`include/tnp/login_ui.h`, `src/common/login_ui.c`) builds the self-contained XRGB8888 login window and USB HID input state machine on top of `ui_gfx` without adding PNG, JPEG, X11, or math dependencies to `libtnp.a`.

- **`ui_gfx` Helpers:** XRGB8888 alpha-blended rounded rectangles and lines, clean-room geometric stroke font, blurred SDF drop shadows, 3-state circular arrow button, aspect-preserving PNG/JPEG cover-scaled background loader, 32×32 ARGB32 cursor builder, `ui_kbd_state_t`/ASCII keyboard helpers, and `ui_parse_gravity`, `ui_parse_margin`, `ui_parse_duration_sec`, and `ui_place_rect`.
- **Visual Design:** Darkened sky-blue rounded window (`#509BCE` → `#357FB6`, border `#81B8D9`), clean-room geometric stroke font, smooth blurred SDF drop shadows behind labels, and a red status pill for auth/connection errors.
- **3-State Submit Button:** Circular right-arrow button vertically centered on the Password field:
  - Inactive: transparent (window blue shows through), white outline and white arrow.
  - Hover or keyboard focus: yellow fill (`#FFD43B`) and black arrow (white focus ring when focused).
  - Pressed: black fill, yellow outline, and yellow arrow.
- **Card Modes & Dimensions:**
  - Username + Password (default for `panordp`, `panovnc` `VeNCrypt Plain`/`ARD`, and `lightdm-pano-greeter`): `460×232` (with hostname header) or `460×202` (`--no-hostname`). Accepts `DOMAIN\user` in the Username box for RDP.
  - Password-only (compact mode for `panovnc` `VNCAuth`/`TLSVnc`/`X509Vnc`): `460×158` (with hostname header) or `460×128` (`--no-hostname`). Tab cycles strictly between Password and Submit.
- **CLI Options (shared by `panovnc`, `panordp`, and `panospice`):**
  - `--login-gravity <nw|n|ne|e|se|s|sw|w|c>`: window anchor position (default `c`).
  - `--login-margin <N|X,Y>`: distance in pixels from screen edges (default `32,32`).
  - `--login-background <path>`: optional `.png` or `.jpg` image, aspect-preserving cover-scaled behind the window (solid black fallback if omitted or if image libs are absent).
  - `--no-hostname`: hide the hostname/IP header and divider line.
  - `--login-timeout <n>[s|m]`: inactivity timeout on the login screen; resets on any HID input and exits `0` to return control to `panochooser`.
- **Security:** Password buffers are zeroed on failure retry, reconnect, and exit.

---

## 8. Session Chooser (`panochooser`)

On-screen session and host chooser for stock Pano Logic G1 clients (`src/panochooser/`), matching the rounded sky-blue styling of `panordp`/`panovnc` via `ui_gfx`.

- **Board Guard:** Accepts stock G1 (`0x00050000`) and G2 family clients (`tnp_board_is_g2()`). On G2, clamps EDID to `<= 1920x1080 / 165 MHz`, disables EP5 hardware cursor, and skips G1 ISP1760 USB initialization until EP7 USB host support lands.
- **Configuration & Live Reload:** Reads an INI file (`--config /etc/panologic/chooser.conf`) containing an optional `[chooser]` section (`title`, `gravity`, `margin`, `background`, `no_title`, `saver_after`, `blank_after`, `saver_command`) and one `[Session Label]` section per entry (`description`, `command`). Also accepts repeatable `--entry "Label[|Description]=command"` flags. Reloads configuration cleanly on `SIGHUP`.
- **Direct Launch & Geometry Pass-Through:** Expands placeholders (`%i`, `%m`, `%M`, `%b`, `%B`, `%r`, `%s`, `%g`, `%%`) via `src/panod/argv.c` and launches selected commands directly with `execv()` (no shell). When `--geometry <WxH>` is set, `panochooser` substitutes `%g` in session commands and passes `--geometry %g` to auto-launched `panosaver`.
- **Two-Stage Idle Pipeline:**
  - `--saver-after <n>[s|m]`: launches `panosaver` (or `--saver-cmd` / `saver_command`) after the idle threshold; resumes the chooser when `panosaver` exits on user input.
  - `--blank-after <n>[s|m]`: stops `panosaver` if running and puts the monitor to sleep (`VGA_CTRL=0`) until USB HID input or a Pano button press.
- **Controls:** Up/Down, Home/End, PageUp/PageDown, `1`–`9` quick-select, Tab (toggle focus between list and launch button), Enter/Space, mouse click/double-click, launch button click, and scroll wheel (displays up to 6 visible rows at a time).
- **CLI Flags:** `--ip <addr>`, `--tnp-port <port>`, `--mac <mac>`, `--config <path>`, `--entry <L[|D]=cmd>`, `--title <text>`, `--geometry <WxH>`, `--menu-gravity <nw|n|ne|e|se|s|sw|w|c>`, `--menu-margin <N|X,Y>`, `--menu-background <path>`, `--no-title`, `--saver-after <n>[s|m]`, `--blank-after <n>[s|m]`, `--saver-cmd <cmd>`, `--no-hw-cursor`, `--duration <sec>`, `--verbose`.

```sh
# Launch chooser using config file:
./build/panochooser --ip 10.0.0.2 --config /etc/panologic/chooser.conf

# Inline entries with two-stage screensaver/blanking and fixed geometry:
./build/panochooser --ip 10.0.0.2 --geometry 1024x768 \
  --entry "Office RDP=panordp --ip %i --geometry %g --host 10.0.0.11 --login-timeout 2m" \
  --menu-gravity c --saver-after 5m --blank-after 15m
```

---

## 9. Screensaver Wrapper (`panosaver`)

Lightweight launcher (`src/panosaver/main.c`) that starts `Xpano` with a screensaver backend and exits on user input so control returns to `panochooser`.

- **Lifecycle:** Outer process spawns `Xpano` targeting its own `--_inner` X11 watcher mode. After a short settle period, the watcher polls `XQueryPointer` and `XQueryKeymap` and exits cleanly on mouse motion, clicks, or key presses, tearing down the screensaver and `Xpano`.
- **Backends (`--backend`):**
  - `auto` (default): prefers `xlock`, then `xscreensaver`, then `builtin`.
  - `xlock`: runs `xlock` (optional `--mode <name>`).
  - `xscreensaver`: launches an `xscreensaver` hack/daemon.
  - `builtin`: built-in lightweight X11 animated saver (no extra packages required).
  - `cmd`: runs a custom command supplied via `--saver-cmd <cmd>`.
- **Configuration File:** Reads `/etc/panologic/saver.conf` if present (or `--config <path>`, required if specified explicitly). Supports `backend`, `mode`, `saver_cmd`, `xpano_bin`, `geometry`, and `duration` under `[saver]`. Command-line flags override config file values.
- **CLI Flags:** `--config <path>`, `--ip <addr>`, `--tnp-port <port>`, `--mac <mac>`, `--geometry <WxH>`, `--xpano-bin <path>`, `--backend <name>`, `--mode <name>`, `--saver-cmd <cmd>`, `--no-hardware`, `--duration <sec>`, `--verbose`.

```sh
# Auto-detect backend using /etc/panologic/saver.conf defaults:
./build/panosaver --ip 10.0.0.2

# Force built-in saver with custom geometry for a 30-second test:
./build/panosaver --ip 10.0.0.2 --backend builtin --geometry 1024x768 --duration 30
```

---

## 10. LightDM Greeter (`lightdm-pano-greeter`)

Pure C11 + `libX11` LightDM greeter (`src/lightdm-greeter/`) reusing `login_ui` so LightDM logins match `panordp` and `panovnc` without GTK, GLib, or `liblightdm-gobject` dependencies.

- **IPC Protocol (`ldm_proto.{h,c}`):** Speaks LightDM's big-endian binary greeter IPC directly over `LIGHTDM_TO_SERVER_FD` / `LIGHTDM_FROM_SERVER_FD` or `LIGHTDM_GREETER_PIPE`. Handles `CONNECT` / `CONNECTED` / `CONNECTED_V2`, PAM `PROMPT_AUTHENTICATION` (`ECHO_ON`, `ECHO_OFF`, `ERROR_MSG`, `TEXT_INFO`), `CONTINUE_AUTHENTICATION`, `CANCEL_AUTHENTICATION`, `END_AUTHENTICATION`, `START_SESSION`, and `SESSION_RESULT`.
- **Session Selector (`sessions.{h,c}`):** Scans `/usr/share/xsessions` (or `--sessions-dir <path>`) for `.desktop` entries and displays a clickable `Session: <name>` pill in the lower-right corner of the login card (also cycles with `F2`).
- **Configuration & Integration:** Reads `/etc/lightdm/lightdm-pano-greeter.conf` (or `--config <path>`) with `gravity`, `margin`, `background`, `no_hostname`, and `default_session`. Ships `etc/lightdm-pano-greeter.desktop` for LightDM greeter registration.
- **Testing Flags:** `--test-mode` (run without a LightDM daemon), `--dump-png <path>` (headless preview render when built with `libpng`), `--geometry <WxH>`, and `--duration <sec>`.

---

## 11. References

- [`PROTOCOL_NOTES.md`](PROTOCOL_NOTES.md) — verified G1/G2 TNP register maps, I2C controllers, G1 ISP1760 EP4 format, G1 WM8750BL/EP3 audio protocol, and current G2 DVI/USB findings.
- [`../etc/discovery.conf.example`](../etc/discovery.conf.example) — sample `panod` daemon configuration.
- [`../etc/devices.conf.example`](../etc/devices.conf.example) — sample per-MAC and `[default]` dispatch table (includes a commented `panochooser` example).
- [`../etc/chooser.conf.example`](../etc/chooser.conf.example) — sample `panochooser` session menu configuration.
- [`../etc/saver.conf.example`](../etc/saver.conf.example) — sample default `panosaver` configuration.
- [`../etc/lightdm-pano-greeter.conf.example`](../etc/lightdm-pano-greeter.conf.example) — sample `lightdm-pano-greeter` configuration.
- [`../etc/lightdm-pano-greeter.desktop`](../etc/lightdm-pano-greeter.desktop) — LightDM greeter `.desktop` entry.
