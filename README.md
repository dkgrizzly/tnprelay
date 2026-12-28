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

## Roadmap

- Follow-up relays: `panovnc` and `panordp`, dispatched directly from `/etc/panologic/devices.conf`.

## Documentation

- [`docs/PROTOCOL_NOTES.md`](docs/PROTOCOL_NOTES.md) — verified G1/G2 TNP register maps, I2C controller layout, G1 ISP1760 EP4 wire format, G1 WM8750BL/EP3 audio protocol, and current G2 DVI/USB status.

## License

Licensed under the [MIT License](LICENSE).
