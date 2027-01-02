# TNP Protocol Notes (Live G2 Hardware & `progfpga_multiboot`)

This document records verified observations from:
1. Live testing against a stock **Pano Logic G2 Rev B**.
2. Static analysis of the unstripped `series2/lx150/progfpga_multiboot` binary from `skiphansen/pano_progfpga`.

---

## 1. Live Stock Pano G2 Rev B Findings

Unit identity read over TNP (`UDP 8320 -> 8321` discovery and ephemeral-port stream session):

| Register | Value | Meaning |
| --- | --- | --- |
| `Cfg 0x00` | `0x08010000` | Pano G2 Rev B (`XC6SLX150`) |
| `Cfg 0x01` | `0x08010014` | FPGA revision (`0x0801` / minor `20`) |
| `Cfg 0x04..0x07` | `0x34333231, 0x38373635, 0x322d4339, 0x30434c50` | Serial `123456789C-2PLC0` (bytes reversed per 32-bit word) |
| `Cfg 0x10..0x11` | `0x0000001c, 0x02aabbcc` | MAC `00:1c:02:aa:bb:cc` |
| `Cfg 0x12` | `0x0a000002` | IP `10.0.0.2` |
| `Cfg 0x13` | `0xffffff00` | Netmask `255.255.255.0` |
| `Cfg 0x16` | `0x0a000001` | Gateway `10.0.0.1` |
| `Cfg 0x18` | `0x0a000003` | Last peer IP `10.0.0.3` |
| `Cfg 0x27` | `0x00000000` | Watchdog disabled |
| `Cfg 0x28` | `0x00000008` | Discovery reply mask |
| `Cfg 0x30` | `0x0000000f` | `ncp_ctrl` |

### Verified Working Behavior
- **Discovery (`UDP 8320 -> 8321`):** `panod` discovered the G2 in ~1 ms via broadcast discovery and decoded board ID, revision, MAC, and serial.
- **Stream sessions:** Ephemeral host UDP source ports work directly to `<g2-ip>:8321` with `SYN` / `SYN+ACK` / `ACK` / `RST`.
- **EDID over I2C (`0x6000..0x6010`):** Successfully read and validated the full 128-byte EDID from the IP-KVM (`1920x1080 @ 60.0 Hz`, pixel clock `148.50 MHz`).
- **Connectionless `DGRAM MemRead(0x00ff)`:** Stock G2 **does not respond** to `DGRAM MemRead`. `panod` timed out twice as designed and cleanly fell back to the idle TNP session button watcher, sending `RST` on shutdown.

### Memory Map & Boot Defaults Observed
- **Unmapped register signature:** Reading unmapped addresses in `mem` space returns `0xdeadXXXX` (where `XXXX` mirrors the low address bits, e.g., `0x6001 -> 0xdead0601`).
- **CFG `0x80..0xfe`:** All zero on stock G2 Rev B.

#### Verified G2 Rev B EP0 Memory Map (`0x0000..0xffff`)
| Range | Default / R/W Notes | Function / Findings |
| --- | --- | --- |
| `0x0002` | `0x0` | NumLock indicator. |
| `0x0010..0x0011` | `0x0010 = 0x00010000` (`rw=0x00010101`) | Legacy G1 ICS307 bit-bang. **Not wired to CH7301C I2C on G2:** driving `bit 0 = 1` then setting `bit 16 = 1` reads `1` immediately in `0x0011` and decays to `0` within 50 ms (floating/unconnected pin). |
| `0x0014` | `0x0` (`rw=0x00000001`) | 1-bit RW control register. Tested `0x0014=1` with `0x3001=3`/`0x3801=3` — no effect on KVM HDMI, USB HID, or I2C visibility of `0x76`/`0x75`. |
| `0x0015` | `0x000000ff` (8-bit RO) | Master clock/PLL lock status. Bit 2 (`0x04`) tracks `0xa000` lock; bit 3 (`0x08`) tracks `0xa001` lock. |
| `0x00b0..0x00bf` | — | **DO NOT WRITE** — pinpointed `0x00b0`: writing `1` drops Ethernet / stalls subsequent EP0 reads until power cycle (likely board/PHY reset). |
| `0x00d0..0x00d5` | `0x00d0` (`rw=0x00000303`), `0x00d1` (`rw=0x1fff1fff`), `0x00d3 = 0x00010001` (`rw=0x0fff0fff`), `0x00d5 = 0x0000000a` (`rw=0x000000ff`) | Dual-channel registers (unidentified; writing `0x00d0=0x303`, `0x00d1=0x10001` with `0x3001=3` left RO `0x00d2`/`0x00d4`, `0x3020..0x3022`, and KVM HDMI/HID unchanged). |
| `0x00e0..0x00e9` | `0x00e1`/`0x00e3`/`0x00e5` (`rw=0x007f007f`), `0x00e7`/`0x00e8`/`0x00e9` (`rw=0x3fff3fff`) | Even addresses `0x00e0`/`0x00e2`/`0x00e4`/`0x00e6` are RO `0` (writing `0x7f007f`/`0x10001` with `0x3001=3` left RO regs and KVM HDMI/HID unchanged). |
| `0x00f0..0x00f6` | `0x00f0 = 0x1` (`[7:0]` RO), `0x00f1 = 0x2` (`rw=0x1`), `0x00f2..0x00f4`/`0x00f6` (`rw=0xffffffff`), `0x00f5 = 0x0001ffff` (`rw=0x0001ffff`) | **WARNING:** `mem[0x00f0]` bit 8 (`0x100`) reboots board into golden image. Tested `0x00f1=1`, `0x00f5=0`, and individual bit clears `0..16` of `0x00f5` — no effect on clock locks (`0x0015`), KVM HDMI/HID, or I2C visibility of `0x76`/`0x75`. |
| `0x0100..0x0105` | `0x0100`/`0x0103` (`rw=0xbfff3fff`), `0x0101`/`0x0102`/`0x0104` (`rw=0x3fff3fff`), `0x0105 = 0x40000000` (`rw=0x3fff3fff`) | Two symmetric 3-register channels; `0x0105[31:30]` is a 2-state latch (`0x40000000` -> writing `0xc0000000` switches to `0x80000000`, which latches across `0x40000000` and resets to `0x40000000` on `0x00000000`; `0x0106..0x010f` alias `0x0105`), consistent with a dual-channel/double-buffer control block. Setting `0x0100`/`0x0103` bit 31 with `0x3001=3` had no effect on KVM HDMI. |
| `0x0200..0x0202` | `0x0200 = 0x00001000` (`rw=0xffffcfff`, `[13:12]` RO `0x1000`); `0x0201` low 16 RW / high 16 RO (mirrored at `0x0202`) | **Marvell 88E1119R Ethernet PHY MDIO controller.** Writing `0x0200 = 0x80000002` reads PHY Reg 0 (`BMCR` `0x1140` shifted left by 1 + turnaround bit = `0x2281`). Writing `0x0200 = 0x80000000` writes `0x0000` to PHY Reg 0 and drops Gigabit Ethernet. **Do not write `0x0200`.** |
| `0x1000..0x102f`, `0x1800..0x182f` | `0x1000 = 0x0` (RO after enable/reset; `0x1` on earlier snapshot), `0x1001` (`rw=0x13`), `0x1003..0x100f = 0x80`, `0x1803..0x180f = 0x80` | Dual symmetric VDC 1.5 instances (`0x1000` and `0x1800`; `0x1001 = 0x23` in G1; `0x1100..0x1700` read `0xaa`). |
| `0x2000..0x2003` | `0x2000 = 0x0000000f`, `0x2001 = 0x01018080`, `0x2002 = 0x00010101`, `0x2003 = 0x01307c1f` | Spartan-6 MCB DDR2 (not G1 LPDDR; `0x2004..0x2040` read `0`). |
| `0x3000..0x30ff`, `0x3800..0x38ff` | Both default to 800×600 @ 60 Hz (`0x40f, 0x31f, 0x257, 0x359, 0x3d1, 0x27e, 0x284, 0x299`); writable: `0x3000..0x3009`, `0x300c`, `0x3023` (`rw=0x7`), `0x3024`/`0x3025` (`rw=0x00ffffff`) | **Dual Display Timing Generators** (Display 0 at `0x3000`, Display 1 at `0x3800`). `0x300a`/`0x300b` read back as `0x3009`. `0x3024`/`0x3025` (mirrored at `0x3824`/`0x3825`) are two 24-bit RGB registers (setting them had no effect on KVM HDMI); `0x3026..0x30ff` are RO `0`. `0x3100..0x37ff` reads `0x1` when Display 0 is disabled (`0x3001=0`) and `0x0` when enabled (`0x3001=3`). `0x3022` (CRC) remained `0` during test-pattern mode. |
| `0x4000..0x4007` | `0x08000000, 0x0, 0x1, 0x0, 0x0, 0x5, 0x0, 0x0` | Audio control. |
| `0x5000..0x5fff` | `0x5024..0x502b` CH7301C I2C3; `0x5100` stalls | `0x5000..0x5002` SPI Flash; `0x5024..0x502b` is the G2 CH7301C I2C3 controller (single-word EP0 reads/writes only). **DO NOT read `0x5100` or burst past `0x502b`** (stalls EP0 until power cycle). |
| `0x6000..0x6011`, `0x6014..0x6025` | `0x6000 = 0x00a1a060`, `0x6014 = 0x00a5a460`; `0x6026..0x6fff` unmapped (`0xdead`) | **Two Pano I2C Masters** (see details below). |
| `0x7000..0x7fff` | — | RSA/Crypto — **DO NOT TOUCH**. |
| `0x8000..0x80ff` | `0x8000 = 0x1`, `0x8001 = 0x5` | LEDs (`0x8100..0x8f00` read `0x1`). |
| `0x9000..0x9003` | `0x9000` (`rw=0xffffffff`), `0x9001` (`rw=0xffffffff`), `0x9002` (RO `0`) | Appears to be a 2-arg + command + blocking-read engine. **DO NOT WRITE `0x9002`** (stalls EP0 without TNP ACK) and **DO NOT READ `0x9003` or `0x9004`** (stalls EP0 until power cycle). |
| `0xa000..0xa002` | `0xa000 = 0x000011cf` (`rw=0x2fff`), `0xa001 = 0x000011cf` (`rw=0x3fff`), `0xa002` readback `0x3c` | **Dual Pixel Clock Generators.** `0xa000` (Display 0) bit 12 is RO `LOCKED` (coupled to `0x0015` bit 2). `0xa001` (Display 1) bit 12 tracks `LOCKED` (coupled to `0x0015` bit 3). `0xa002` is 6-bit clock control/reset with inverted active-low bits: writing `0x00` restores `0x3c` and locks both clocks; writing `0x3c` unlocks both clocks and drops `0x0015` to `0xf3`. |
| `0xb000..0xffff` | — | Unacked bus slots (`0xb000` and `0xc000` stall EP0 until power cycle — **DO NOT READ**). |

#### Pano G2 I2C Controllers (`0x6000..0x6011` & `0x6014..0x6025`)
Control word layout matches `tnptest.cc`: `[28:20]` byte count, `[19:8]` clkdiv, `[7:5]` mux, `[4]` `addr1_valid`, `[3]` `addr0_valid`, `[2]` `segment_valid`, `[1]` read/write, `[0]` start.
- **Status register (`0x6010` / `0x6024`):** `bit 0` (`0x01`) = write done/idle, `bit 2` (`0x04`) = busy/in-progress, `bit 3` (`0x08`) = read data ready.
- **Supported modes:** `0x1f` (EDID read with segment) and split `0x11` (write) + `0x13` (read) work cleanly. Mode `0x1b` (`addr1+addr0`, no segment) is unsupported and returns `0xdead0608`.
- **Bus 0 (`0x6000`, default `0x00a1a060`):**
  - `bit 5 = 0` (`mux = 0, 2, 4, 6`): `DDC1` (`C14`/`C17`). A 7-bit read scan found `0x3a` and `0x50` (KVM EDID).
  - `bit 5 = 1` (`mux = 1, 3, 5, 7`): Wolfson WM8750 (`U17`). Clean test of `mux = 7` returned `st=0x8, d=0xff` for `0x76`/`0x75`/`0x50`, confirming only `bit 5` (`0x20`) selects the bus mux.
  - `0x6011` (`rw=0xffffffff`): setting bit 0 clears/zeros `0x6008` reads.
- **Bus 1 (`0x6014`, default `0x00a5a460`):**
  - `bit 5 = 0` (`mux = 0, 2, 4, 6`): `DDC2` (`AA21`/`AB19`, micro-HDMI, empty when unplugged).
  - `bit 5 = 1` (`mux = 1, 3`): inactive — does not start (`st=0x00`) and hangs subsequent bus 1 accesses until power cycle.
  - `0x6025` (`rw=0xffffffff`): setting bit 0 clears/zeros `0x601c` reads.

### Verified G2 CH7301C I2C3 Controller (`0x5024..0x502b`) & DVI Wake
Static bitstream disassembly of `stock_g2_lx150.bin` (`V_SPC`=`E8`, `V_SPD`=`D9`) and live verification against a stock G2 Rev B resolved DVI transmitter bring-up:
- **Shared I2C3 controller at `0x5024..0x502b`:** Single-word EP0 accesses only (never burst into `0x5100`). Requires `mem[0x6011] == 0` and `mem[0x6025] == 0` so the I2C mux routes `0x5024..0x502b` onto `E8`/`D9`.
- **Resets (`V1_RESET_N`=`C15`, `V2_RESET_N`=`W18`):** Driven active-high automatically after external reset (`AB14`).
- **Register layout:**
  - `0x5025` (`CTRL`): default `0`.
  - `0x5026` (`CMD/STATUS`): `[7:0]` sub-reg, `[9]` RO `BUSY`, `[10]` RO `DONE`, `[11]` RW `GO` (posedge-triggered `0 -> 1`), `[12]` RW `READ` (`1=read`, `0=write`), `[19:13]` RW 7-bit I2C slave (`0x76` DVI-I, `0x75` micro-HDMI), `[22:20]` RW byte count (`1..4`). Wait >=2 ms after setting `GO` before polling `BUSY == 0 && DONE == 1`.
  - `0x5027` (`TXDATA`): byte 0 in `[7:0]`.
  - `0x502a` (`RXDATA`, RO): byte 0 lands in `[7:0]`. Single-byte reads carry a 1-read per-chip `RAB` pointer lag (read #1 returns prior `RAB` and sets `RAB = reg`; read #2 returns `reg` cleanly in `[7:0]`). Writes (`RW=0`) target `reg` directly.
- **Verified live results (`0x76` and `0x75`):** Double-read returned `VID = 0x95` (`0x4a`), `DID = 0x17` (`0x4b`) on both chips. Writing wake sequence `0x49=0xc0, 0x21=0x09, 0x33=0x08, 0x34=0x16, 0x36=0x60, 0x1c=0x00, 0x1d=0x47, 0x1f=0x80, 0x48=0x18` (for <65 MHz; use `0x33=0x06, 0x34=0x26, 0x36=0xa0` for >=65 MHz) read back exact bytes on all 9 registers, and `0x76` Connection Detect (`0x20`) reported `0x2a` (sink present on attached display) while unplugged `0x75` reported `0x00`. Enable scanout via `0x3001` (Display 0) and `0x3801` (Display 1).

### Critical G2 USB Warning
- Stock **G2** hardware uses an SMSC USB3300 ULPI PHY + USB2514 hub (**no** NXP ISP1760 controller).
- On the live G2, `mem[0x00f0]` reads `0x0` both before and after writing `0x1`.
- **DO NOT send G1 `ISP1760` Endpoint 4 `ReadRequest` (`0x31 ...`) packets to a G2.** On our test unit, those reads returned no reply and subsequent scans stalled the G2's EP0/DGRAM response pipeline: the board still replied to TNP `SYN` with `SYN+ACK` (`01c3221000000000`), but `DGRAM` discovery and `EP0` reads timed out until a physical power cycle.

---

## 2. Decoded G1 Endpoint 4 (`ISP1760Driver`) Wire Format

Extracted from unstripped symbols/disassembly of `series2/lx150/progfpga_multiboot` (applies to **G1 / ISP1760** hardware; G2 USB protocol requires separate verification against Pano Direct Service / G2 PCAP):

### Host -> Pano (Endpoint 4)

#### `ReadRequest` (6 bytes)
| Byte(s) | Field |
| --- | --- |
| 0 | `0x30 \| (((byte_len + 3) >> 2) & 0x0F)` (word count field; `0x31` for 4-byte read) |
| 1–3 | 24-bit big-endian **16-bit word address** (`byte_addr >> 1`, masked to bit 16 in byte 1) |
| 4–5 | 16-bit big-endian `seqNum` |

#### `Write` (6 + `padded_len` bytes)
| Byte(s) | Field |
| --- | --- |
| 0 | `0x40` |
| 1–3 | 24-bit big-endian **16-bit word address** (`byte_addr >> 1`, masked to bit 16 in byte 1) |
| 4–5 | `0x00, 0x00` |
| 6+ | Data padded to 4-byte boundary, each 32-bit word byte-swapped (`htonl`) |

### Pano -> Host (Endpoint 4)

Dispatch is on `(byte[0] >> 4) & 0x0F`:

| High Nibble | Class | Notes |
| --- | --- | --- |
| `0x5` | `ReadResponse` | 6-byte header (word addr in bytes 1–3, `seqNum` in bytes 4–5) + big-endian 32-bit words (`ntohl`) |
| `0x7` | `PtdCompletion` | Completed ISP1760 PTD notification |
| `0x8` | `GeneralCompletion` | General USB transfer completion |
| `0x9` | `MouseNotification` | Client-parsed HID mouse notification |

### G1 `usbInit()` Sequence (`progfpga_multiboot`)
1. `EP0` `mem[0x00f0] = 0` (read back), then `mem[0x00f0] = 1` (read back) to release ISP1760 reset.
2. `EP4` writes: `0x300 = 0` (`HW_MODE`), `0x134 = 0xffffffff`, `0x144 = 0xffffffff`, `0x154 = 0xffffffff`, `0x130 = 0`, `0x140 = 0`, `0x150 = 0`, `0x30c = 1` (`SW_RESET`).

---

## 3. Verified Stock G1 Audio Protocol (WM8750BL + Endpoint 3)

Verified live against a stock **Pano Logic G1 Rev C** (`cfg[0x00] == 0x00050000`) by streaming test waveforms over EP3 and capturing analog Line-Out via FFT:

### FPGA Audio Core (`0x4000..0x4005`)
| Register | Default | Notes |
| --- | --- | --- |
| `0x4000` | `0x08000001` | Writable bits: `bit 31` (`RxEn`), `bit 30` (`TxEn`), `bit 27` (`I2S_EN`, **must be 1** for WM8750BL output), `bit 20` (gate/mute, keep `0`), `bit 0` (BCLK domain reset). |
| `0x4002` | `0xCAFEBABE` | Unused legacy AC'97 CSR status on WM8750BL boards. |
| `0x4003` | `0x00000000` | Writable mask `0x1F`: RX packet trigger (`9` → ~512 `S8` samples + 1 B seq trailer at 48 kHz). |
| `0x4004` | `0xFFFF0000` | Read-and-clear status: `[31:16]` = exact TX samples clocked out since last read (`0xFFFF` sentinel immediately after reset); `bit 0` = TX FIFO overflow; `bit 1` = TX FIFO underrun. Write `1` to clear sticky flags. |
| `0x4005` | `0x00000002` | Read-only. |

### Endpoint 3 Wire Format
- **TX (Host → G1):** Raw linear **signed 8-bit (`S8`) mono** PCM (`≤ 1024 B` per packet), driven identically to both L and R output jacks. Hardware TX FIFO capacity is ~8,192 bytes (target ~3,072 B fill).
  - Verified @ 48 kHz (`WM8750 reg 0x08 = 0x001`): `440 Hz` sine → `440.0 Hz`, purity `1.000` on L & R.
  - Verified @ 44.1 kHz (`WM8750 reg 0x08 = 0x023`): `440 Hz` buffer played at 44.1 kHz → `404.0 Hz`, purity `1.000`.
- **RX (G1 → Host):** `N` linear **signed 8-bit (`S8`) mono** samples followed by 1 trailing 8-bit sequence counter byte (`pkt[len - 1]`). Observed packet sizes: `513 B` @ 48 kHz (`93.75 pkt/s`), `471–472 B` @ 44.1 kHz, `236–237 B` @ 22.05 kHz.
  - **1-byte seq-only packets:** When the ADC stream is digitally silent or unarmed (e.g., `I2S_EN` set without BCLK reset + `RxEn`, or ALC suppressing input), the FPGA emits 1-byte EP3 RX packets containing only the incrementing sequence byte (`len == 1`).
- **Full-duplex (`0x4000 = 0xC8000000`):** Verified live @ 48 kHz alongside PipeWire `pw-play` + `pw-record`: TX measured `440.0 Hz`, purity `1.000` on L & R while receiving `93.8 pkt/s` of live 513-byte EP3 RX packets.
- **Idle/arm sequencing:** Perform a BCLK reset (`0x4000 = 1`, wait `15 ms`) before arming `RxEn`/`TxEn` (`TRIG = 9` when RX enabled, `IRQ = 1`). When both TX and RX are idle, write `0x4000 = 0`, `0x4003 = 0`, `0x4004 = 1` to avoid continuous 1-byte idle EP3 RX packets.
- **WM8750BL I2C (`0x6000..0x6010`):** Slave addr `0x00340000`, `ctrl = 0x0020FF31`, data word = `((val9 & 0xFF) << 8) | ((val9 >> 8) & 1) | ((reg & 0x7F) << 1)`.
  - Capture PGA notes: `0x00`/`0x01` (`LINVOL`/`RINVOL`) power up muted (`0x097`) and must be unmuted (`0x017`/`0x117`); `0x20`/`0x21` select `LINPUT1`/`RINPUT1` with +20 dB mic boost (`0x020`); `0x11 = 0x000` (ALC disabled), `0x14 = 0x000` (noise gate disabled), `0x18 = 0x040` (`HPSWEN=1`).
  - PipeWire volume handling: `libspa-audioconvert` applies `SPA_PROP_volume`/`SPA_PROP_channelVolumes` in software (cubic curve), so `pano-audio` keeps WM8750BL digital gain at unity (`0 dB` / `100%`) and forwards only mute state (`0x05 = 0x008` DAC soft-mute / ADC mute) to avoid double attenuation.

---

## 4. Verified Stock G2 Rev B Video, Audio, and USB (`EP7`) Findings

Verified live against a stock **Pano Logic G2 Rev B** (`cfg[0x00] == 0x08010000`, `XC6SLX150`) with DVI0 attached to an IP-KVM and analog Line-Out attached to a host sound card.

### Video (`0xa000..0xa002`, `CH7301C`, `VDC 1.5`)
- **Spartan-6 MCB DDR2:** Boots ready for framebuffer scanout with zero DDR initialization writes.
- **Pixel clock PLL (`mem[0xa000]` Display 0):** Encoding is `((M - 1) << 6) | (D - 1)` with `f_pix = 96.0 MHz * M / D` (`M in [2..64]`, `D in [3..64]`; `D < 3` unlocks). Bit 12 (`0x1000`) is RO `LOCKED` (mirrors `mem[0x0015]` bit 2).
  - 4-point KVM calibration at `800x600` (`663,168 px/frame`):
    - `0x0044` (`M=2, D=5`, `38.40 MHz`): `57.9 Hz` predicted, KVM `59`
    - `0x010b` (`M=5, D=12`, `40.00 MHz`): `60.3 Hz` predicted, KVM `62`
    - `0x0360` (`M=14, D=33`, `40.73 MHz`): `61.4 Hz` predicted, KVM `62`
    - `0x014b` (`M=6, D=12`, `48.00 MHz`): `72.4 Hz` predicted, KVM `73`
- **CH7301C `high_clk` threshold:** `1024x768` (`0x0459`, `66.46 MHz` synthesized) requires `high_clk = true` (`0x33=0x06, 0x34=0x26, 0x36=0xa0`); using `>= 65000 kHz` ensures clean lock at `1024x768` and above.
- **Verified bring-up order:**
  1. `mem[0x3001] = 0` (disable scanout during clock change)
  2. Write `mem[0xa000]` and poll bit 12 (`0x1000`) up to `250 ms`
  3. `tnp_video_set_timing()` (note `0x300a`/`0x300b` alias `0x3009` and ignore writes)
  4. `tnp_ch7301_init_g2()` (retry once after `50 ms` on transient I2C error)
  5. `mem[0x1001] = 0x23` (reads back `0x03`), `tnp_vdc_set_dest(origin=0, stride=2048)` on EP1, `mem[0x3001] = 1` (`0x3001 = 3` is solid blank on G2, not a rainbow test pattern)
- **Verified resolutions:** `800x600`, `1024x768` (`0x02d0` and `0x0459`), `1280x720`, and `1920x1080` (`0x040a` and `0x048b`) all locked and rendered 24bpp tiled VDC 1.5 updates (`fill_rect`, RLE, 2-color, 4-color tiles).
- **EDID clamp:** Displays advertising > `1920x1080` or > `165 MHz` (e.g., `2560x1440 @ 60 Hz`, `240.55 MHz`) exceed CH7301C single-link DVI limits and must clamp/fall back to `1920x1080 @ 60 Hz` (`148.50 MHz`).
- **Hardware cursor:** EP5 32×32 ARGB cursor uploads succeed, but `mem[0x3021]` is unimplemented (`0x0`) and no cursor renders via `0x3021`/`0x3024`/`0x3025`/`0x00e7..0x00e9`. Relays disable HW cursor on G2 until the G2 cursor register is identified.

### Audio (`WM8750BL` + `0x4000..0x4005` + `EP3`)
- **WM8750BL MCLK = `24.000 MHz`** (2× G1's `12.000 MHz`). Master mode (`R7 = 0x042`) is required, and `R8` **must** set `CLKDIV2 = 1` (`0x040`):
  - `48000 Hz`: `R8 = 0x041` (`440.00 Hz` sine verified at `101.4 dB` SNR, `0x4004 = 0`)
  - `44100 Hz`: `R8 = 0x063` (`440.00 Hz` sine verified at `108.8 dB` SNR, `0x4004 = 0`)
  - Without `CLKDIV2`, `R8 = 0x001` runs at `72.000 kHz` (`660.00 Hz`, `104.4 dB` SNR). `R8 = 0x040` runs at `46.875 kHz` (`430.00 Hz`, `106.4 dB` SNR).
- **`mem[0x4000]`** (`rw = 0x48100000`): `TX_EN = 0x40000000`, `I2S_EN = 0x08000000`, `GATE = 0x00100000` (setting `GATE = 1` silences output). Bit 31 (`RX_EN`) reads back `0`; 1-byte seq-only silence-suppressed EP3 RX packets arrive when `0x4003 != 0` and the codec clocks I2S.
- **`mem[0x4004]`:** Reports status flags (`0x0` = OK, `0x2` = TX underrun, write `1` to clear), and **`[31:16]` is always `0`** (no consumed-byte counter on G2). `libtnp` paces G2 EP3 TX by wall-clock sample rate and reacts to `0x4004 & 0x2` underruns.

### USB (`EP7` Pure-RTL Controller)
Stock G2 uses a pure-RTL `USB3300` ULPI PHY + `USB2514` hub controller on **TNP Endpoint 7** (32-bit little-endian words; never send odd 4-byte word counts):
- **Read (`N` bytes, 4-byte aligned):**
  - Host → G2 (`8 B`): `[addr, byte_len]`
  - G2 → Host (`8 + byte_len B`, on `EP=7`): `[addr, 0x00020000 | byte_len, data[0..byte_len-1]]`
- **Write (`N` bytes, 4-byte aligned):**
  - Host → G2 (`8 + byte_len B`): `[0x10000000 | addr, byte_len, data[0..byte_len-1]]`
  - G2 → Host: none
- **Reset register `0x0000`:** Bit 0 drives `USB3300` `RESET` (active-high, pin `C9`); bit 1 drives `USB2514` `RESET_N` (active-low, pin `W11`); bits `[12:10]` must stay `000` to keep EP7 TX replies enabled. Writing `[0x10000000, 4, 0x00000002]` releases both resets and reads back `0x00000002`.
- **Hazard:** Sending `[0x40000000, 4]` returned `[0x60000000, 0x00020008, 0x10000000, 0x00000000]` and silenced EP7 until power cycle. Do not send `0x40000000` until decoded.
- **Address space:** `0x0000..0x001c` returned `00000002 00000000 ffffffff 00000000 ffffffff 00000000 ffffffff 00000000`; `0x0020..0x1000+` behaves as read/write memory (`0x0020` verified RW). Full USB transaction framing (ULPI/hub enumeration/SETUP/IN/OUT) remains to be reverse-engineered.
