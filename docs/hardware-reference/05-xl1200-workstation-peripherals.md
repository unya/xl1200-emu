# Volume 5 — Symbolics XL1200 / XL1201 Workstation Peripherals & Native I/O

This volume documents every native I/O peripheral on the **Symbolics XL1200 / XL1201** standalone workstation (Merlin-II Main Board + Merlin I/O Board 0). All addresses, bitfields, DMA layouts, and firmware quirks are derived from Genera 8.3 system sources (`genera-original/sys.sct/i-sys/`, `l-sys/wired-console.lisp`, `network/82586-ethernet-driver.lisp`, `storage/`) and verified against live-booted FEP 3.30 (`"IFEP prom"` `v330`) and Genera 8.3 in [`emu/include/ivory_hw.h`](../../emu/include/ivory_hw.h) and `emu/src/`.

---

## 1. Merlin I/O Board 0 Address Map Overview

Merlin I/O Board 0 occupies three disjoint regions in the Merlin-II physical word space:

| Physical Word Range (Hex) | Octal | Size | Function |
| :--- | :--- | :--- | :--- |
| `0x40000000..0x4000FFFF` | `#o10000000000` | 64 KW (256 KiB) | **Shared I/O DMA SRAM** (4 bytes/word LE inside `DTP-FIXNUM` words): Serial 8237A DMA (`0x40004200`), SCSI 32 KiB ring (`0x40005000`), Intel 82586 Ethernet (`SCP` at byte offset `0x01FFF4`). |
| `0x41008000..0x41008005` | `#o10100100000` | 6 words | **Ethernet MAC Mirror** (`MERLIN_IO0_MAC_MIRROR_PMA`, ID ROM bytes `16..21` in `<15:8>`). |
| `0x44014000` | `#o10400240000` | 1 word | `MERLIN_ESDI_CABLE_STATUS_PMA` — ESDI cable / status register. |
| `0x44014800` | `#o10400244000` | 1 word | `MERLIN_SERIAL_CTRL_PMA` — Serial reset, DMAC IRQ clear, active-HIGH DMAC 64 KiB bank select, NMI enable, DTR, DSR/RI status. |
| `0x44015000` | `#o10400250000` | 1 word | `MERLIN_SCSI_CTRL_PMA` — WD33C93/A reset, SCSI bus reset, DMA direction & disable control. |
| `0x44016000..0x4401601F` | `#o10400260000` | 32 words | **I/O Board 0 ID ROM** in `<15:8>` **shared at `0x44016000` bits `<7:5>` with Intel 82586 Ethernet Control**. |
| `0x44017000..0x440170FF` | `#o10400270000` | 256 words | **Signetics SCN26562 / 68562 DUSCC** Polled Write Window (`MERLIN_DUSCC_WRITE_PMA`) & shared 8-bit poll readback (`0x44017000`). |
| `0x44017100..0x440171FF` | `#o10400270400` | 256 words | **Signetics SCN26562 / 68562 DUSCC** Polled Read Trigger (`MERLIN_DUSCC_READ_PMA`). |
| `0x44017200..0x440172FF` | `#o10400271000` | 256 words | **Intel 8237A 4-Channel DMAC** Polled Write Window (`MERLIN_DMAC_WRITE_PMA`). |
| `0x44017300..0x440173FF` | `#o10400271400` | 256 words | **Intel 8237A 4-Channel DMAC** Polled Read Trigger (`MERLIN_DMAC_READ_PMA`). |
| `0x44017800..0x440178FF` | `#o10400274000` | 256 words | **WD33C93 / WD33C93A SCSI Controller** Polled Write Window (`MERLIN_SCSI_POLL_WRITE_PMA`). |
| `0x44017900..0x440179FF` | `#o10400274400` | 256 words | **WD33C93 / WD33C93A SCSI Controller** Polled Read Trigger (`MERLIN_SCSI_POLL_READ_PMA`). |
| `0x4401A000..0x4401B800` | `#o10400320000`..`334000` | 4 regs | **SCSI DMA Ring Registers**: `START_WRAP` (`0x4401A000`), `OVERRUN` (`0x4401A800`), `TRIGGER` (`0x4401B000`), `DMA_COUNTER` (`0x4401B800`). |
| `0x44020000..0x4402003F` | `#o10400400000` | 64 words | **National DP8466 ESDI Disk Controller** register window (`MERLIN_ESDI_DP8466_BASE_PMA`). |
| `0x44024000` | `#o10400440000` | 1 word | `MERLIN_VIDEO_VPOS_PMA` — Vertical raster scanline counter (`<9:0>`). |
| `0x4402C000` | `#o10400540000` | 1 word | `MERLIN_VIDEO_CTRL_PMA` — Polarity (BOW/WOB), video enable, forced black, speaker/audio bits (`<4:0>`), vertical retrace (`<31>`). |
| `0x4402D000..0x4402D001` | `#o10400550000` | 2 words | **Signetics SCN2674 AVDC** Initialization Register Port (`MERLIN_VIDEO_SCN2674_DATA_PMA`) and Command Register (`MERLIN_VIDEO_SCN2674_CTRL_PMA`). |
| `0x48000000..0x4800FFFF` | `#o11000000000` | 64 KW (256 KiB) | **Monochrome Console Framebuffer VRAM** (`MERLIN_VRAM_BASE_PMA`, `2048×1024×1bpp`, `1152×880` visible). |

---

## 2. Monochrome Console Video, Timing & Speaker

### 2.1 Framebuffer Geometry (`0x48000000..0x4800FFFF`)

- **Size**: **64 KWords** (`0x10000` words = `2048 × 1024 × 1 bpp / 32`; `l-sys/console.lisp:608` clears `(* 64 1024)` words; tags are ignored on video scanout).
- **Hardware Stride**: **64 words per scanline** (`2,048` pixels per scanline row: `row_base = row * 64`).
- **Bit Ordering**: **LSB-leftmost** — pixel `x` on row `y` is bit `(x & 31)` of word `VRAM[y * 64 + (x >> 5)]`.
- **Visible Raster**: **`1152 × 880`** monochrome pixels (1 bpp, programmed via SCN2674: `36` 32-pixel characters × `110` 8-line rows). The FEP draws its console in a `1024 × 846` window at `(61, 18)`.

### 2.2 Video Control, Raster Position & Signetics SCN2674 AVDC

| PMA | Register | Bit Layout |
| :--- | :--- | :--- |
| `0x44024000` | `MERLIN_VIDEO_VPOS_PMA` (RO) | `<9:0>`: Current vertical scanline position (polled by `console-wait-for-vertical-sync`). |
| `0x4402C000` | `MERLIN_VIDEO_CTRL_PMA` (R/W) | `<0>`: Polarity (`0` = Black-on-White / BOW, `1` = White-on-Black / WOB)<br>`<1>`: Video display enable (`1` = enabled)<br>`<2>`: Forced black (`1` = blank screen)<br>`<3>`: Speaker / console audio bit (`1` = speaker active / beep pulse)<br>`<4>`: Audio frequency / tone select<br>`<31>` (RO): Vertical retrace flag |
| `0x4402D000` | `MERLIN_VIDEO_SCN2674_DATA_PMA` (W) | **Signetics SCN2674** initialization register port (auto-increments `IR0..IR14`). |
| `0x4402D001` | `MERLIN_VIDEO_SCN2674_CTRL_PMA` (W) | **Signetics SCN2674** command port (`0x00` ×2 = master reset, `0x10|n` = load IR pointer, `0x29` = display on). |

IFEP `PRECALCULATED-SCN2674-SYNC-PROGRAM` writes `IR0..IR7`:
- **`:80MHZ`** (standard XL1200 80 MHz B&W console): `(56 14 9 2 109 35 0 192)` → `8` lines/row × `110` rows = **`880`** lines, `36` × `32` = **`1152`** pixels; `1472` total pixels/line (`54.35 kHz` H), `899` total lines/frame (`60.45 Hz` V).
- **`:MONITERM`**: `(56 14 9 4 109 35 0 192)` (`1152 × 880`).

### 2.3 Console Beeper (`VIDEO_CTRL<3:4>`) & SLB Volume Control (`0x92`)

Genera's native console bell (`sys:beep` / `i-sys/console.lisp:117-121, 350-364`) combines two hardware paths:
- **Tone gate & pitch (`MERLIN_VIDEO_CTRL_PMA = 0x4402C000`)**: Bit `<3>` (`0x08`, `VIDEO_CTRL_AUDIO_ENABLE`) gates the square-wave console speaker on/off; bit `<4>` (`0x10`, `VIDEO_CTRL_AUDIO_FREQ`) selects the pitch (low vs. high frequency).
- **Speaker volume (SLB command `0x92` over DUSCC Channel A TX)**: `%CONSOLE-SET-VOLUME` sends the 2-byte command `[0x92, vol & 0x3F]` (6-bit gain `0..63`) to the console; the console latches the volume and replies on Channel A RX with a 2-byte `STATUS` subtype `1` packet (`[0xB2, vol & 0x3F]`).

---

## 3. Serial & Console Subsystem: Signetics DUSCC + Intel 8237A DMAC + SLB Protocol

Both the Symbolics console keyboard/mouse link (Channel A) and the auxiliary RS-232 serial port (Channel B) are driven by a **Signetics SCN26562 / 68562 Dual Universal Serial Communications Controller (DUSCC)** paired with an **Intel 8237A 4-channel DMA Controller**.

### 3.1 Serial Control Register (`0x44014800`)

`MERLIN_SERIAL_CTRL_PMA` (`#o10400244000`, `serial/channel-defs.lisp:231-238`):

| Bits | Field | Access | Meaning |
| :--- | :--- | :---: | :--- |
| `<2>` | `NMI_DISABLE_L` | R/W | Active-low NMI disable (`1` = allow `h-c-FUNCTION` CPU reset pin NMI, `0` = mask NMI during Boot PROM). |
| `<3>` | `DTR_L` | R/W | Active-low RS-232 DTR output (`merlin-interface.lisp:257`). |
| `<4>` | `XMIT_CLOCK` | R/W | Active-high transmit clock select. |
| `<5>` | `DMAC_BANK` | R/W | **Active-HIGH** address bit 16 for Intel 8237A 16-bit byte addresses in I/O Board 0 SRAM (`1` → `+0x10000` byte offset, matching `0x40004200` = byte `0x10800`; FEP writes `0xA4`). |
| `<6>` | `DMAC_IRQ_CLR_L` | R/W | Active-low clear for the latched `serial_dmac` interrupt (`0x0A00000C` bit `<17>`). |
| `<7>` | `SERIAL_RESET_L` | R/W | Active-low hardware reset to DUSCC and 8237A (`1` = running, `0` = reset). |
| `<8>` | `RI_L` | RO | Live RS-232 Ring Indicator input (active-low). |
| `<9>` | `DSR_L` | RO | Live RS-232 Data Set Ready input (active-low). |

### 3.2 Two-Step 8-Bit Peripheral Polled Bus (`0x44017000..0x44017FFF`)

All 8-bit peripheral chips on I/O Board 0 (DUSCC `0x44017100+r`, 8237A DMAC `0x44017300+r`, and WD33C93 `0x44017900+r`) share a **two-step polled read bus**:
1. Writing any value to the chip's read-trigger address (`0x44017100+r`, `0x44017300+r`, or `0x44017900+r`) executes the 8-bit peripheral read **once** and latches the byte into the board's shared polled read latch.
2. Reading back from the poll register (`0x44017000` for DUSCC/DMAC per `i-sys/console.lisp:188-197`, or `0x44017900+r` for WD33C93 per `i-sys/merlin-scsi-hardware.lisp:474-482`) returns the latched byte as `DTP-FIXNUM` once ready (real hardware returns `DTP-SINGLE-FLOAT` while the 8-bit cycle is in flight) without re-triggering side effects.

### 3.3 Signetics SCN26562 / 68562 DUSCC (`0x44017000` / `0x44017100`)

- **Channel Select**: Address bit `<5>` (`0x20`) selects **Channel A** (`0` = Symbolics SLB keyboard/mouse console) vs. **Channel B** (`1` = auxiliary RS-232 serial port).
- **Key Per-Channel Registers (`local = reg & 0x1F`)**:
  - `CMR1` (`0x00`), `CMR2` (`0x01`): Channel Mode Registers (async/sync, DMA mode enable).
  - `CTPRH`/`CTPRL` (`0x08`/`0x09`), `CTH`/`CTL` (`0x0C`/`0x0D`): Counter/Timer preset & current value.
  - `CCR` (`0x0F`): Channel Command Register (enable/disable/reset TX and RX).
  - `TXFIFO` (`0x10..0x13`) / `RXFIFO` (`0x14..0x17`): 4-byte transmit/receive FIFOs.
  - `RSR` (`0x18`), `TRSR` (`0x19`): Receiver and Transmitter/Receiver Status (write-1-to-clear).
  - `ICTSR` (`0x1A`): Input & Counter/Timer Status (`<3:0>` live modem status lines: DCD, CTS, DSR).
  - `IER` (`0x1C`): Channel Interrupt Enable Register.
- **Shared Global Registers (`serial/channel-defs.lisp:294-296`)**: `GSR` (`0x1B`, Global Status), **`IVR` (`0x1E`, Interrupt Vector)**, **`ICR` (`0x1F`, Interrupt Control)**, **`IVRM` (`0x3E`, Read-Only Modified Interrupt Vector)**. Active unmasked DUSCC interrupts assert `serial_scc` (`0x0A00000C` bit `<16>`).

### 3.4 Intel 8237A 4-Channel DMAC (`0x44017200` / `0x44017300`)

- **Polled Windows**: Writes at `0x44017200 + reg`, reads at `0x44017300 + reg`.
- **Channel Assignment** (DMA buffer in I/O Board 0 SRAM at `0x40004200`, `+ #o41000`, `0x0E00` words):
  - **Channel 0**: DUSCC Channel A **RX** (SLB keyboard/mouse incoming stream)
  - **Channel 1**: DUSCC Channel A **TX** (SLB commands to keyboard/console)
  - **Channel 2**: DUSCC Channel B **RX** (auxiliary serial input)
  - **Channel 3**: DUSCC Channel B **TX** (auxiliary serial output)
- Supports standard 8237A MSB/LSB flip-flop addressing, base/current address and count registers, single/all-channel mask registers, auto-initialization wraparound, and terminal-count assertion of `serial_dmac` (`0x0A00000C` bit `<17>`).

### 3.5 Symbolics SLB Keyboard, Mouse & Console Command Wire Protocol

Per `genera-original/sys.sct/l-sys/wired-console.lisp` (`272-337`) and `i-sys/console.lisp` (`237-244, 350-364`), the Symbolics console keyboard and mouse transmit **16-bit SLB logical packets** serialized onto the 8-bit Channel A serial wire as **1-byte** or **2-byte** framed messages:

- **Byte 1 (Command Byte)**: Bit `<7> = 1`, bits `<6:4>` = 3-bit packet type, bits `<3:0>` = command payload nibble.
- **Byte 2 (Data Byte, present only for 2-byte types)**: Bit `<7> = 0`, bits `<6:0>` = 7-bit data payload.

| Type (`<6:4>`) | Name | Wire Length | Payload |
| :---: | :--- | :---: | :--- |
| `0` | `MOUSE-SWITCH` | 1 byte | Mouse button state transitions (Left / Middle / Right). |
| `1` | `MOUSE-MOVE` | 1 byte | Signed relative X/Y mouse delta nibble. |
| `2` | `ALL-KEYS-UP` | 2 bytes | Synchronizes release of all held keys. |
| `3` | `STATUS` | 2 bytes | Keyboard/console status response (subtype `0` brightness, `1` volume, `2` monitor switchpack). |
| `4` | `KEY-DOWN` | 2 bytes | Symbolics keycode make event (7-bit key index). |
| `5` | `KEY-UP` | 2 bytes | Symbolics keycode break event (7-bit key index). |
| `6` | `SERIAL-WINDOW` | 1 byte | Console serial flow-control window update. |
| `7` | `SERIAL-IN` | 2 bytes | Multiplexed console serial data byte. |

**Host → Console TX Commands (DUSCC Channel A TX)**:
- `0x80` (`%CONSOLE-INITIALIZE-CONSOLE`): console replies with 2-byte `STATUS` subtype `2` (`[0xB4 | (switchpack >> 7), switchpack & 0x7F]`; default `0x06` = 80 MHz B&W monitor).
- `0x90` / `0x91` + 7-bit byte (`%CONSOLE-SET-BRIGHTNESS`): latches monitor brightness and replies `STATUS` subtype `0`.
- `0x92` + 6-bit byte (`%CONSOLE-SET-VOLUME`): latches console beeper volume (`val & 0x3F`) and replies `STATUS` subtype `1` (`[0xB2, val & 0x3F]`).

Bytes arrive in DUSCC Channel A RX and are automatically drained into I/O Board 0 SRAM by 8237A DMAC Channel 0 (or read directly from `RXFIFO` during polled FEP operation).

---

## 4. SCSI Subsystem: Western Digital WD33C93A & Ring DMA

Per `genera-original/sys.sct/i-sys/merlin-scsi-hardware.lisp`, Merlin I/O Board 0 integrates a **Western Digital WD33C93A** SCSI Bus Interface Controller paired with a hardware 32-KiB ring DMA engine in I/O Board 0 SRAM.

### 4.1 SCSI Control & DMA Ring Registers

| PMA | Register | Bit Layout & Function |
| :--- | :--- | :--- |
| `0x44015000` | `MERLIN_SCSI_CTRL_PMA` | `<0>` `INHIBIT_WD_RESET` (`1`=run, `0`=reset WD33C93A), `<3>` `RESET_BUS` (asserts SCSI RST & IRQ bit `<11>`), `<6>` `DMA_TRANSMIT` (`1`=SRAM→SCSI Data-Out, `0`=SCSI→SRAM Data-In), `<7>` `DMA_DISABLE` (`1`=DMA halted, `0`=DMA active). Reset default `0xB7`. |
| `0x44017800 + r` | `MERLIN_SCSI_POLL_WRITE_PMA` | Direct register write to WD33C93A register `r` (`0x00..0x19`, plus `0x1F` = Auxiliary Status). |
| `0x44017900 + r` | `MERLIN_SCSI_POLL_READ_PMA` | Direct register read from WD33C93A register `r` (`0x00..0x19`, plus `0x1F` = Auxiliary Status). |
| `0x4401A000` | `MERLIN_SCSI_START_WRAP_PMA` | 4-KWord segment boundaries for the hardware DMA ring inside `0x40000000..0x40007FFF` (default FEP/Genera ring: `0x40005000..0x40006FFF`, `0x2000` words = 32 KiB). |
| `0x4401A800` | `MERLIN_SCSI_OVERRUN_PMA` | DMA ring overrun threshold (word offset); crossing asserts `scsi_overrun` (`0x0A00000C` bit `<10>`). |
| `0x4401B000` | `MERLIN_SCSI_TRIGGER_PMA` | DMA ring trigger threshold (word offset); crossing asserts `scsi_trigger` (`0x0A00000C` bit `<9>`). |
| `0x4401B800` | `MERLIN_SCSI_DMA_COUNTER_PMA` | 15-bit word offset into `0x40000000..0x40007FFF` tracking the current DMA pointer. |

### 4.2 WD33C93A Register File (`0x00..0x19` + `0x1F`)

Key registers accessed via the polled windows:
- `0x00` `OWN_ID` (initiator ID, typically `7`, and clock divisor), `0x01` `CONTROL` (`DMA` bit `<7>`), `0x02` `TIMEOUT`, `0x03..0x0E` 12-byte CDB (`CDB_1..CDB_12`).
- `0x0F` `TARGET_LUN`, `0x10` `CMD_PHASE` (tracks Selection/Command/Data/Status/Complete progress), `0x11` `SYNC_XFER`, `0x12..0x14` 24-bit `XFER_COUNT` (MSB/Mid/LSB).
- `0x15` `DEST_ID` (`<2:0>` target SCSI ID `0..7`, `<6>` `DPD` data phase direction), `0x16` `SRC_ID`, `0x17` `SCSI_STATUS` (reading clears `AUX_STATUS<7>` INT bit and `scsi_controller` IRQ bit `<8>`, advancing any queued status such as `0x85` Disconnect behind `0x16` when `CONTROL<3>` `EDI == 0`), `0x18` `COMMAND`, `0x19` `DATA` (programmed I/O byte port), `0x1F` `AUX_STATUS` (`<7>` INT, `<6>` LCI, **`<5>` BSY**, **`<4>` CIP**, `<0>` DBR).
- **WD33C93 vs. WD33C93A Revision Probing**: Writing `OWN_ID = 0x0F` and issuing Reset (`0x00`) returns status `0x00` on an original WD33C93 (as on XL1201 boards) or `0x01` on a WD33C93A (`Show Machine Configuration` appends `"SCSI part WD33C93A"` and enables CDB-size + bug-P1 handling).

### 4.3 Multi-Chunk DMA Transfers (>32 KiB) & the `scsi-transfer-reconnect` Quirk

Genera's SCSI driver (`merlin-scsi-hardware.lisp`) caps each DMA ring cycle to the 32-KiB (`0x2000`-word) SRAM ring buffer:
1. When a single SCSI `READ`/`WRITE` CDB requests more than 32 KiB (such as `ISO9660-ACCESS-PATH`'s 64 KiB `READ(6)` streams), the WD33C93 transfer count reaches `0` while the target still requests data: per WD33C93A Datasheet §7.6.1, `CMD_PHASE` advances to **`0x46`** and the chip raises an unexpected-information-phase interrupt with **`SCSI_STATUS = 0x49`** (Data-In) or **`0x48`** (Data-Out) while keeping the target connected.
2. Genera copies the completed 32 KiB chunk between SRAM and main memory, resets the ring pointers, reloads `XFER_COUNT`, writes **`CMD_PHASE = 0x45`**, and issues `Select-and-Transfer` (`scsi-transfer-reconnect`) to resume.
3. **Hardware/Driver Quirk**: Genera's `scsi-transfer-reconnect` writes `0` to `DEST_ID<2:0>` on reconnect even when talking to target IDs `1..6`. Because the SCSI bus never disconnected, the active target ID must be preserved in an internal bus-isolated latch (not overwritten by `DEST_ID`).

### 4.4 Supported SCSI Media Formats (IDs 0–6)

| Device Class | Sector / Record Format | Typical SCSI IDs | Supported Commands |
| :--- | :--- | :---: | :--- |
| **FEPFS / LMFS Hard Disk** | **1,280-byte sectors** (256 × 40-bit Ivory words = 1 virtual page, little-endian 32-bit words on XL1200) | `0..3` | `TEST_UNIT_READY`, `REQUEST_SENSE`, `INQUIRY`, `MODE_SENSE`, `MODE_SELECT`, `START_STOP_UNIT`, `READ_CAPACITY`, `READ_6`, `WRITE_6`, `READ_10`, `WRITE_10`, `VERIFY`, `REZERO_UNIT`, `FORMAT_UNIT`. |
| **ISO-9660 CD-ROM** | **2,048-byte sectors** (read-only) | `2` / `4` | Same block read/inquiry/capacity set; reports `UNIT ATTENTION` (`0x06/0x29` on bus reset, `0x06/0x28` on disc swap) so `ISO9660-ACCESS-PATH` invalidates cached volume state, `NOT READY` (`0x02/0x3A`) when empty, and `DATA PROTECT` (`0x07/0x27`) on writes. |
| **Streaming Tape (SIMH `.tap`)** | Variable-length records with 32-bit LE length headers/trailers (`0x00000000` = EOF filemark, `0xFFFFFFFF` = EOM, `0xFFFFFFFE` = erase gap) | `5..6` | Sequential-access SCSI commands: `REWIND`, `READ_BLOCK_LIMITS`, `READ_6`, `WRITE_6`, `WRITE_FILEMARKS`, `SPACE`, `ERASE`, `LOAD_UNLOAD`, `MODE_SENSE`, `INQUIRY`, `REQUEST_SENSE`. |

---

## 5. ESDI Disk Controller (`0x44020000` & `0x44014000`)

Merlin I/O Board 0 also includes a **National Semiconductor DP8466** Disk Data Controller interface for native Merlin ESDI drives:
- **`0x44020000..0x4402003F`** (`MERLIN_ESDI_DP8466_BASE_PMA`): 64-word DP8466 register window.
- **`0x44014000`** (`MERLIN_ESDI_CABLE_STATUS_PMA`): Cable presence and drive status bits.
- Interrupts route to `0x0A00000C` bits `<12:15>` (`esdi_controller`, `esdi_trigger`, `esdi_overrun`, `esdi_cable`). On SCSI-only XL1200 systems, the ESDI cable status reports no drive attached so Genera boots directly from SCSI.

---

## 6. Intel 82586 Ethernet Controller (`0x44016000` & `0x40000000`)

Per `genera-original/sys.sct/network/82586-ethernet-driver.lisp`, Merlin I/O Board 0 uses an **Intel 82586 LAN Coprocessor** sharing the 64-KWord (256 KiB) I/O Board 0 SRAM at `0x40000000..0x4000FFFF`.

### 6.1 Control Register (`0x44016000` Bits `<7:5>`)

The Ethernet control lines share word address `0x44016000` (`#o10400260000`) with byte 0 of the I/O Board 0 ID ROM (`<15:8>`):

| Bit | Constant | Function |
| :---: | :--- | :--- |
| `<7>` | `ETH_82586_CTRL_INHIBIT_RESET` | `0` = Hold 82586 in hardware reset; `1` = Run. |
| `<6>` | `ETH_82586_CTRL_CA` | **Channel Attention**: A **`1 → 0` falling edge** pulses `CA` on the 82586 (initializing from SCP on first CA after reset, or processing SCB commands thereafter). |
| `<5>` | `ETH_82586_CTRL_INHIBIT_LOOPBACK` | `0` = External transceiver loopback enabled; `1` = Normal wire operation. |

### 6.2 Shared-SRAM Data Structures (Little-Endian Byte Addressing)

The 82586 views I/O Board 0 SRAM (`0x40000000..0x4000FFFF`) as a 256-KiB little-endian byte array packed **4 bytes per IvoryWord** inside `DTP-FIXNUM` payloads (`word_idx = byte_addr >> 2`, `shift = (byte_addr & 3) * 8`):

1. **System Configuration Pointer (`SCP`)**: Located at Merlin alias byte offset **`0x01FFF4`** (mapping the 82586's reset `0xFFFFF4`/`0xFFFFF6` vector into the 256-KiB SRAM window). Contains `SYSBUS` width and the 24-bit pointer to the `ISCP`.
2. **Intermediate System Configuration Pointer (`ISCP`)**: Contains the `BUSY` flag (cleared to `0` by the 82586 on successful init), 16-bit `SCB` offset, and 24-bit `SCB_BASE` segment base.
3. **System Control Block (`SCB`)**:
   - **Status (`+0`)**: Interrupt flags (`CX` `<15>`, `FR` `<14>`, `CNA` `<13>`, `RNR` `<12>`), Command Unit Status `CUS` `<10:8>` (`0=Idle, 1=Suspended, 2=Active`), Receive Unit Status `RUS` `<6:4>` (`0=Idle, 1=Suspended, 2=No Resources, 4=Ready`). Any non-zero bit in `<15:12>` asserts `net_controller` (`0x0A00000C` bit `<18>`).
   - **Command (`+2`)**: Interrupt acknowledge bits `<15:12>`, `CUC` `<10:8>`, `RESET` `<7>`, `RUC` `<6:4>` (`0=NOP, 1=Start, 2=Resume, 3=Suspend, 4=Abort`).
   - **Pointers & Error Counters (`+4..+15`)**: `CBL_OFFSET`, `RFA_OFFSET`, and 16-bit saturating counters (`CRCERRS`, `ALNERRS`, `RSCERRS`, `OVRNERRS`).
4. **Command Block List (`CBL`)**: Linked list of Command Blocks (`EL`, `S`, `I`, `CMD<2:0>`): `0=NOP`, `1=IA-SETUP` (6-byte MAC), `2=CONFIGURE` (12-byte config: `AL-LOC`, `INT-LP`/`EXT-LP`, `PRM`, `BC-DIS`, `MIN-FRM-LEN`), `3=MC-SETUP` (64-bit multicast hash table indexed by top 6 bits of Ethernet CRC-32), `4=TRANSMIT` (chained `TBD` Transmit Buffer Descriptors), `5=TDR`, `6=DUMP` (170 bytes), `7=DIAGNOSE`.
5. **Receive Frame Area (`RFA`)**: Linked list of Receive Frame Descriptors (`RFD`) and Receive Buffer Descriptors (`RBD`) delivering incoming frames with Ethernet header filtering (unicast `IA`, broadcast, 64-bit multicast hash, or promiscuous mode).

---

## 7. Hardware Identity: I/O Board 0 ID ROM, Main Board ID ROM & ECO

Genera identifies the workstation serial number, manufacturing date, Ethernet MAC address, and attached monitor type from three hardware identity sources:

### 7.1 I/O Board 0 32-Byte ID ROM (`0x44016000..0x4401601F`)

Each word at `0x44016000 + i` (`i = 0..31`) exposes ID ROM byte `i` in bits **`<15:8>`**:

| Byte Offset | Size | Default Value | Field |
| :--- | :---: | :--- | :--- |
| `0..1` | 2 B | `0xAA, 0x55` | Magic header cookies |
| `2` | 1 B | `1` | ID ROM format type (`id-type`) |
| `3..6` | 4 B | `170082` (LE) | Symbolics board part number (`170082` = Merlin I/O Board) |
| `7..10` | 4 B | `1200` (LE) | Board serial number |
| `11..13` | 3 B | mfg / func / minor | Board revision fields |
| `14..15` | 2 B | `3650` (LE) | Manufacturing date (days since `1982-01-01`) |
| `16..21` | 6 B | `08:00:05:00:00:01` | **Ethernet MAC address** (Symbolics IEEE OUI `08:00:05`, required by `i328-loaders.flod`) |
| `22` | 1 B | `0` (`0`=Philips, `1`=Sony) | Console monitor type |
| `23..27` | 5 B | `0x00` | Reserved |
| `28` | 1 B | Computed | **Rotated-byte checksum** over bytes `0..27` |
| `29` | 1 B | `28` | Checksummed payload length |
| `30..31` | 2 B | `0x00, 0xFF` | End sentinel |

### 7.2 Main Board ID ROM Shadow & ECO

- **Main Board ID ROM**: Bytes `0..5` (4-byte LE serial + 2-byte LE manufacturing days) are shadowed in the Wired Boot Communication Area at `0x07FE0020..0x07FE0025` (`#o777400040`) and fallback `0x07FE0030..0x07FE0035` (`#o777400060`).
- **Ethernet MAC Mirror**: Bytes `16..21` of the I/O Board 0 ID ROM are mirrored at `0x41008000..0x41008005` in bits `<15:8>`.
- **ECO Register (`0x0A000008`, RO)**: `0xFFF5FFF1` for mainboard-only RAM (Main=1, Mem0..2 absent, IO0=5, IO1/IO2 absent); nibbles `<7:4>`, `<11:8>`, and `<15:12>` are automatically synthesized to `0x1` per populated expansion memory bank (`0x10/0x20/0x30_000000`, e.g., `0xFFF51111` when all three expansion boards are present).

---

## 8. Mostek MK48T02 2 KB NVRAM & BCD Time-of-Day Clock (`0x09000000..0x090007FF`)

Per `genera-original/sys.sct/i-sys/i-clocks.lisp`, the battery-backed **Mostek MK48T02 Zeropower Timekeeper** is mapped across 2,048 word addresses (`0x09000000..0x090007FF`), with one byte per word in bits `<7:0>`:

### 8.1 Non-Volatile RAM (`0x09000000..0x090007F7`, 2,040 bytes)

- **Merlin NVRAM FEP Options (`+0..+15`, `sysdef.lisp:2169-2199`)**: `0x55` (`+0`), `0xAA` (`+1`), version `1` (`+2`), size `16` (`+3`), checksum (`+4`), and 11 option bytes (`+5..+15`).
- **Ethernet MAC Copy (`+0x20..+0x25`)**: 6-byte Symbolics MAC address (`08:00:05:xx:xx:xx`), kept synchronized with the I/O Board 0 ID ROM.

### 8.2 BCD Time-of-Day Clock (`0x090007F8..0x090007FF`)

Genera reads the MK48T02 TOD clock as **GMT/UTC** (`i-clocks.lisp:67`, `io1/time.lisp:554`) and applies its site time zone. Unpatched Genera 8.3 rejects two-digit years outside `85..99` (`io1/time.lisp:553`); shifting by `-28 years` (`-883,612,800 s` = exactly `1,461` weeks) preserves exact day-of-week and leap-year alignment for unpatched worlds.

| Offset | PMA | Register | Encoding & Control Bits |
| :---: | :--- | :--- | :--- |
| `0x7F8` | `0x090007F8` | **Control** | Bit `<7>` (`0x80`): **`WRITE`** (1 = halt clock updates & latch writes; `1→0` transition commits latched registers atomically).<br>Bit `<6>` (`0x40`): **`READ`** (1 = freeze external shadow registers for coherent multi-byte reads). |
| `0x7F9` | `0x090007F9` | **Seconds** | BCD `00..59`; bit `<7>` (`0x80`) = **`STOP`** (1 = halt 32.768 kHz oscillator). |
| `0x7FA` | `0x090007FA` | **Minutes** | BCD `00..59`. |
| `0x7FB` | `0x090007FB` | **Hours** | BCD `00..23`; bit `<7>` (`0x80`) = **`START`** (oscillator kick-start). |
| `0x7FC` | `0x090007FC` | **Day of Week** | BCD `01..07` (`1` = Sunday); bit `<6>` (`0x40`) = **`FT`** (Frequency Test). |
| `0x7FD` | `0x090007FD` | **Date** | BCD `01..31`. |
| `0x7FE` | `0x090007FE` | **Month** | BCD `01..12`. |
| `0x7FF` | `0x090007FF` | **Year** | BCD `00..99` (two-digit year). |

---

## 9. Two-Stage Cold Boot (Boot ROM + `"IFEP prom"` Device PROM Split EPROMs)

An XL1200 workstation boots in two stages:
1. **Stage-1 Boot ROM** (Cypress `CY7C291` PROMs at `0x07FE0000`, entry `0x07FE0040`): owns the read-only `BOOT-COMMUNICATION-AREA`, unpacks Stage-2 sections into Zone 31 RAM, writes the Device PROM's version to `BOOT-DEVICE-PROM-VERSION` (`*BOOT-SPY-BLOCK-ADDRESS* + 0x36`), initializes the boot stack, and enters the Device PROM.
2. **Stage-2 Device PROM**: a pair of 64-KiB EPROM chips concatenated into a 128-KiB image:
   - **Low Chip**: `115988` (bytes `0x00000..0x0FFFF`, e.g., `115988-e.bin`)
   - **High Chip**: `115989` (bytes `0x10000..0x1FFFF`, e.g., `115989-e.bin`)
   - **Combined Image**: `rom.dump` (131,072 bytes)

### 9.1 `"IFEP prom"` Sectioned Container Format

Verified against `cp/fep-file-commands.lisp:1937-1945` and `fep330/rom.dump`:
1. **30-byte Header**: **9-byte** ASCII signature `"IFEP prom"` followed at byte offset **`9`** by a little-endian `uint32_t` version (`330` = `0x0000014A` for FEP 3.30, whose LSB `0x4A` is ASCII `'J'`), followed by 4 aligned little-endian `uint32_t` metadata words and 1 pad byte.
2. **Section Records**: Repeated until the footer sentinel:
   - `vma_base` (4-byte LE word address in Zone 31, e.g., `0xF8001000`)
   - `word_count` (4-byte LE count of 40-bit Ivory words)
   - `word_count` × **5-byte little-endian words**: `[b0 (bits 7:0), b1 (15:8), b2 (23:16), b3 (31:24), tag_byte (CDR<7:6> | DTP<5:0>)]`
   - 4-byte LE section checksum
3. **Footer Record**: `(entry_vma, 0xFFFFFFFF)` sentinel.

For FEP 3.30 (`fep330/rom.dump`), the loader unpacks sections into wired Zone 31 RAM across **`0xF8001000..0xF80071F2`** and transfers control to cold-boot entry **`0xF8007162`** (Even PC), which initializes the PHT, probes Merlin boards via `0x0A000008` and I/O Board 0 ID ROM (`0x44016000`), initializes the SCN2674 monochrome console and WD33C93/A SCSI controller, mounts the FEPFS disk on SCSI ID 0, and enters the `FEP>` command loop (`Hello` / `Load World` / `Start`) to boot Genera 8.3.

---

## 10. Related Documentation

- [Volume 4 — Merlin-II Motherboard Core, Timers, Interrupts & VMEbus Architecture](./04-merlin-ii-core-and-vmebus.md) — Core physical memory map, 82C54 PIT, cache control, ECO, and 32-bit `%merlin-ii-interrupt`.
- [C11 Emulator Peripherals & Host Backends](../emulator/peripherals-and-backends.md) — From-scratch C11 implementation details for every peripheral in this volume (`merlin.c`, `nvram_mk48t02.c`, `scsi_wd33c93.c`, `eth_82586.c`, `console_hw.c`, `serial_host.c`, `loader.c`, `fep_convert.c`).
- [Memory Maps & I/O Spaces](../memory-maps-and-io-spaces.md) — Cross-platform comparison (XL1200, UX1200S, NXP1000 Domino, MacIvory).
