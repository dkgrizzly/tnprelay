# tnprelay

`tnprelay` is a C11 software suite for stock Pano Logic zero clients that use the TNP protocol. It includes `panod`, `panotest`, `panochooser`, `panosaver`, `lightdm-pano-greeter`, and four relays: `Xpano`, `panovnc`, `panordp`, and `panospice`.

For protocol details, supported features, and all command flags, see [`docs/FEATURES.md`](docs/FEATURES.md) and [`docs/PROTOCOL_NOTES.md`](docs/PROTOCOL_NOTES.md).

## Hardware Interoperability

| Variant | Board ID (`cfg[0x00]`) | FPGA | Support Status | Notes |
| --- | --- | --- | --- | --- |
| Pano G1 | `0x00050000` | `XC3S1600E` | **Full** | Video, cursor, USB HID, audio, USB redirection, and all four relays work. |
| Pano G1+ | `0x10010001` | `XC6SLX100` | Untested | No test unit is available. The code guards G1 hardware access to `0x00050000`. |
| Pano G2 Rev B | `0x08010000` | `XC6SLX150` | Partial | Video, audio, discovery, EDID, and LEDs work. USB HID and hardware cursor need more work. |
| Pano G2 Rev C | `0x08010002` | `XC6SLX100` | Untested | Same G2 family as Rev B. No test unit is available. |
| Fujitsu DZ22-2 | `0x08011000` | `XC6SLX150` | Untested | Same G2 family as Rev B. No test unit is available. |

Pano G1 has full relay support today. Pano G2 Rev B supports DVI0 video and WM8750BL audio. Relays clamp G2 EDID modes to 1920x1080 and 165 MHz. Relays use a software cursor on G2. G2 USB uses a pure-RTL USB3300 ULPI controller on Endpoint 7. All relays guard G1 ISP1760 USB commands from G2 clients. Full G2 USB host support requires more reverse work on Endpoint 7.

## Build Prerequisites

### Core Tools
- C11 compiler (GCC or Clang)
- POSIX `make`
- `git`
- Linux kernel headers (`inotify`, `signalfd`, `prctl`)

### `Xpano` Xorg Modules
- `third_party/xserver` git submodule (`xorg-server-21.1.16` headers)
- `pkg-config`
- `libpixman-1-dev`
- `x11proto-dev` (`xproto`)
- Runtime: `xserver-xorg-core` (`/usr/lib/xorg/Xorg`)

### Optional Dependencies
The `Makefile` detects these libraries with `pkg-config` and skips optional targets if absent:
- `pano-audio` (PipeWire audio bridge): `libpipewire-0.3-dev` (runtime: `pipewire` and a session manager such as `wireplumber`)
- `panovnc`: `zlib1g-dev`, `libjpeg-dev` (or `libjpeg62-turbo-dev`), `libssl-dev`
- `panordp`: `freerdp3-dev`, `libwinpr3-dev`
- `panospice`: `libspice-client-glib-2.0-dev`, `libusbredirparser-dev`
- `panosaver` and `lightdm-pano-greeter`: `libx11-dev` (optional runtime for `panosaver`: `xlock` or `xscreensaver`)
- Background images (`panovnc`, `panordp`, `panospice`, `panochooser`, `lightdm-pano-greeter`): `libpng-dev`, `libjpeg-dev`

## Quick Start

### Build, Test, and Install

1. Get the Xorg header submodule.
   ```sh
   git submodule update --init --depth 1
   ```
2. Build all targets.
   ```sh
   make all
   ```
3. Run the unit tests and integration tests.
   ```sh
   make test
   ```
4. Install the binaries and example configuration files.
   ```sh
   sudo make install
   ```
5. Copy the example configuration files if you plan to run `panod`.
   ```sh
   sudo cp /etc/panologic/discovery.conf.example /etc/panologic/discovery.conf
   sudo cp /etc/panologic/devices.conf.example /etc/panologic/devices.conf
   ```

### Run Relays Without `panod`

You can start each relay directly with the IP address of a Pano G1 device:

- Start an X11 session with `xterm`:
  ```sh
  ./build/Xpano --ip 10.0.0.2 --exec /usr/bin/xterm
  ```
- Connect to a VNC server (prompts on screen if the server asks for a password):
  ```sh
  ./build/panovnc --ip 10.0.0.2 --host 10.0.0.10 --port 5900
  ```
- Connect to an RDP server (prompts on screen if the server asks for NLA credentials):
  ```sh
  ./build/panordp --ip 10.0.0.2 --host 10.0.0.11 --port 3389
  ```
- Connect to a SPICE server (prompts on screen if the server asks for credentials):
  ```sh
  ./build/panospice --ip 10.0.0.2 --host 10.0.0.12 --port 5900
  ```
- Open the session chooser on a Pano G1 device:
  ```sh
  ./build/panochooser --ip 10.0.0.2 --config /etc/panologic/chooser.conf
  ```

## Documentation

- [`docs/FEATURES.md`](docs/FEATURES.md) — features, protocols, command flags, and steps to test hardware.
- [`docs/PROTOCOL_NOTES.md`](docs/PROTOCOL_NOTES.md) — verified register maps and G1/G2 hardware notes.
- [`etc/discovery.conf.example`](etc/discovery.conf.example) — example configuration for `panod`.
- [`etc/devices.conf.example`](etc/devices.conf.example) — example device dispatch table for `panod`.
- [`etc/chooser.conf.example`](etc/chooser.conf.example) — example session list and options for `panochooser`.
- [`etc/saver.conf.example`](etc/saver.conf.example) — example default configuration for `panosaver`.
- [`etc/lightdm-pano-greeter.conf.example`](etc/lightdm-pano-greeter.conf.example) — example configuration for `lightdm-pano-greeter`.

## License

This project uses the [MIT License](LICENSE).
