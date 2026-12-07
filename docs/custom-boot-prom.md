# XL1200 Boot PROM (`prom/`) & Custom IFEP Overlays

`prom/` implements a clean-room, open-source **Symbolics XL1200 Stage-2 Device PROM (v1.1)** and a sample dynamic IFEP 328 overlay (`custom-diag.flod`) written entirely in 40-bit Ivory Rev 4/4A assembly and assembled with [`tools/ivasm/`](ivory-assembler.md).

On real XL1200 hardware, cold boot runs in two stages:
1. **Stage-1 Boot ROM** (Cypress **`CY7C291`** PROMs at `0x07FE0000`, CPU cold-reset vector `0x07FE0040`): owns the read-only 64-word `BOOT-COMMUNICATION-AREA` (`0xFFFE0000..0xFFFE003F`, including `*BOOT-PROM-VERSION*` at `+0x0A`), unpacks Stage-2 Device PROM sections into Zone 31 RAM, records Stage-2's version in `BOOT-DEVICE-PROM-VERSION` (`*BOOT-SPY-BLOCK-ADDRESS* + 0x36` = `0xF8000F36`), and enters Stage-2.
2. **Stage-2 Device PROM** (EPROM pair **`115988`** low + **`115989`** high = 128 KiB `rom.dump`): packaged in the `"IFEP prom"` container format — a 30-byte header starting with the **9-byte** ASCII magic `"IFEP prom"` followed at byte offset **`9`** by a little-endian `uint32_t` version (`330` = `0x0000014A`, whose LSB `0x4A` is ASCII `'J'`, per `cp/fep-file-commands.lisp:1937-1945`).

The assembled Stage-2 firmware (`prom/build/custom-rom.dump`, plus split 64 KiB `115988-custom.bin` and `115989-custom.bin` EPROM images) uses this standard checksummed `"IFEP prom"` (`u32@9 = 330`) container. It loads through [`emu/src/loader.c`](../emu/src/loader.c) and executes unmodified on emulated Merlin-II and WD33C93/WD33C93A SCSI hardware — allowing direct cold boot of user-supplied IFEP kernels from FEPFS hard disks (`FEP7:`–`FEP13:`) or ISO-9660 CD-ROMs (`CART7:`–`CART13:`) without proprietary Device PROM dumps.

> [!IMPORTANT]
> **Clean-Room Scope**: `prom/` contains zero Symbolics binaries or proprietary firmware code. It boots **user-supplied** IFEP kernels (such as `i328-kernel.fep` on a FEPFS disk or `I325_BOL.FEP` on a Genera 8.3 distribution CD-ROM) using only documented Merlin-II, SCN2674, WD33C93/WD33C93A, SCN68562, AM9517/8237A, FEPFS, and ISO-9660 hardware and on-disk interfaces.

---

## 1. Building the Boot PROM & Sample Overlay

### Prerequisites
- A supported Common Lisp runtime on `PATH`: **SBCL** (default), **ECL**, or **GNU CLISP**.
- No C compiler or Quicklisp packages are required to assemble `prom/`.

### Build Commands
```bash
# Build Boot PROM (combined + split 64 KiB EPROMs), sample .flod overlay, and diagnostic PROM
make -C prom

# Build individual targets
make -C prom prom
make -C prom overlay
make -C prom diag

# Verify committed emu/tests/fixtures/diag-prom.dump matches prom/diag/*.lisp byte-for-byte
make -C prom check-diag

# Build and inspect section layout, entry VMA, and overlay command metadata
make -C prom inspect

# Use an alternate Common Lisp runtime (ecl or clisp)
IVASM_LISP=ecl make -C prom clean all

# Remove build artifacts (keeps committed emu/tests/fixtures/diag-prom.dump)
make -C prom clean
```

### Build Outputs (`prom/build/` & `emu/tests/fixtures/`)
| Artifact | Size | Format | Purpose |
| :--- | :---: | :--- | :--- |
| `prom/build/custom-rom.dump` | `9,975 B` (`1,985` words) | `"IFEP prom"` (`u32@9=330`) | Combined Stage-2 Device PROM container (`#xF8007162..#xF8007923`, entry `0xF8007162`) |
| `prom/build/115988-custom.bin` | `65,536 B` | Low 64 KiB EPROM | Physical low-half `115988` EPROM chip image (zero-padded to 64 KiB) |
| `prom/build/115989-custom.bin` | `65,536 B` | High 64 KiB EPROM | Physical high-half `115989` EPROM chip image (zero-padded to 64 KiB) |
| `prom/build/custom-diag.flod` | `509 B` (`76` words) | `IFEP overlayH` v1 | Dynamic IFEP 328 overlay (`#xF8001100..#xF800114C`) adding `Show Emulator Info` at `FEP Command:` |
| `emu/tests/fixtures/diag-prom.dump` | `5,410 B` (`1,072` words) | `"IFEP prom"` (`u32@9=330`) | Clean-room Ivory Rev 4/4A Diagnostic PROM (`prom/diag/*.lisp`, 6 suites / 72 checks covering ALU/branches/calls/lists/PHT/FPA/Merlin-II) executed by `test_diff_lockstep` |

---

## 2. Running with `ivory-xl1200`

### Command-Line Usage
```bash
# Boot an XL1200 FEPFS hard disk (auto-boots FEP7: after the 3-second countdown)
./emu/build/ivory-xl1200 --rom prom/build/custom-rom.dump \
  --disk-overlay disks/genera83.raw --autostart

# Boot using the split 64 KiB EPROM pair (115988 auto-pairs 115989 beside it)
./emu/build/ivory-xl1200 --rom prom/build/115988-custom.bin \
  --disk-overlay disks/genera83.raw --autostart

# Attach multiple disks + Genera 8.3 CD-ROM and use the 3s interactive boot menu
./emu/build/ivory-xl1200 --rom prom/build/custom-rom.dump \
  --disk-overlay disks/genera83.raw \
  --scsi-disk 2:disks/backup-fep.raw:ro \
  --cdrom genera-8-3.iso --autostart

# Mirror PROM serial console output (SCN68562 Ch.B) to a host log file
./emu/build/ivory-xl1200 --headless --no-debug-sock \
  --rom prom/build/custom-rom.dump \
  --disk disks/genera83.raw \
  --serial-b file:/tmp/prom-boot.log --steps 75000000
```

### GUI & `xl1200.scm` Configuration
- **GUI**: Open **Machine → Configure Machine...** → **Firmware & Memory**, select `prom/build/custom-rom.dump` (leave **Boot PROM high** blank) or `prom/build/115988-custom.bin` (auto-fills `115989-custom.bin`), attach your disk/CD-ROM under **Disks & SCSI**, and click **Save & Power On**.
- **`xl1200.scm`**:
  ```scheme
  (define-machine
    :rom "prom/build/custom-rom.dump"   ; or '("prom/build/115988-custom.bin" "prom/build/115989-custom.bin")
    :scsi '((0 :disk "disks/genera83.raw" :mode :overlay)
            (4 :cdrom "genera-8-3.iso"))
    ...)
  ```

---

## 3. Boot Flow & Architecture

```mermaid
flowchart TD
    RESET["Cold Reset: PC = 0xF8007162 (TRAP-MODE-FEP)"]
    INIT["1. Merlin-II Bring-Up (entry.lisp)\nLED 0x01/0x02, Cache Mode 2 (0x0A000004),\nSCN2674 1152x880 + 64 KW VRAM BOW (0x4402C000),\nSERIAL_CTRL 0x00->0x80->0xA0 (NMI bit 2=0),\nDUSCC Ch.A + AM9517 DMA Ring + Ch.B TX/RX,\nBOOT-DATA-AREA at 0xF8000F00 (Boot Comm RO)"]
    SCSI["2. WD33C93/A SCSI Reset (scsi-wd33c93a.lisp)\nLED 0x03, OWN_ID=0x87 + WD_CMD_RESET,\nTwo-Step io-read, 32 KiB IO0 SRAM DMA Ring (0x40005000)"]
    COUNT["3. 3-Second Interruptible Prompt (boot-main.lisp)\nIVORY_REG_MICROSECOND_CLOCK (#o47): 3 2 1\nPolls SLB Keyboard (Ch.A) + Serial Ch.B"]
    SCAN["4. Full SCSI Bus Scan (IDs 0..6)\nProbe FEPFS Disks (LABL + FEPF) -> FEP7..13:\nProbe ISO-9660 CD-ROMs (LBA 17/16) -> CART7..13:"]
    MENU{"Key pressed\nduring 3s?"}
    PICK["Interactive Boot Device Menu\nLists all eligible SCSI IDs with [default]\nReads [0-6] or Enter/Esc"]
    AUTO["Auto-Select Default Target\nFEP7: (ID 0) -> any Disk -> CART11: (ID 4) -> any CD"]
    DISK["5A. FEPFS Disk Loader (LED 0x04)\nFlatten FEPF/FEPP extents, stream 1,280B pages"]
    CD["5B. ISO-9660 CD-ROM Loader (LED 0x05)\nStream 2,048B sectors, reblock 512 -> 320 u32 words"]
    FEP["6. Shared .fep Loader & Handoff (fep-loader.lisp)\nUnpack 20B tag-first chunks, apply FCA patches,\nverify 32-bit ones-comp checksum,\nwrite BOOT-FEP-KERNEL-DPN, LED 0x07 -> FEP-STARTUP"]
    HALT["Error Halt (LED 0x0F)"]

    RESET --> INIT --> SCSI --> COUNT --> SCAN --> MENU
    MENU -- "Yes" --> PICK
    MENU -- "No (timeout)" --> AUTO
    PICK --> DISK
    PICK --> CD
    AUTO --> DISK
    AUTO --> CD
    DISK --> FEP
    CD --> FEP
    SCAN -- "0 eligible devices" --> HALT
    FEP -- "Checksum/IO error" --> HALT
```

---

## 4. Console, Font & Interactive 3-Second Boot Menu

### Dual Output: Signetics SCN2674 1bpp Monochrome VRAM + Serial Ch.B
Every character written via `console-putc` ([`prom/src/console.lisp`](../prom/src/console.lisp)) is sent simultaneously to:
1. **SCN68562 DUSCC Serial Ch.B TXFIFO** (`PMA 0x44017030`) as raw ASCII.
2. **Signetics SCN2674 AVDC (`0x4402D000`/`0x4402D001`) + 1bpp Monochrome Framebuffer** (`PMA 0x48000000`, `64 KW` B&W VRAM, **`1152×880`** visible raster programmed via the `:80MHZ` sync parameters `(56 14 9 2 109 35 0 192)`, stride `64` words/row, `VIDEO_CTRL = 0x02` Black-on-White, LSB = leftmost pixel):
   - Uses a clean-room 5×7-in-8×8 LSB-first bitmap font ([`prom/src/font8x8.lisp`](../prom/src/font8x8.lisp), ASCII `0x20..0x7E`, `95` glyphs × `2` `DTP-FIXNUM` words = `190` words).
   - Starts text at `x0 = 64 px` (word column `2`), `y0 = 48 px`, `12 px` row pitch (`116` columns × `54` rows), keeping all text cleanly visible inside both full (`1152×880`) and overscan-trimmed (`1084×812`) viewports.
   - Deposits each 8-bit glyph row directly into VRAM using Ivory's tag-agnostic physical read-modify-write instruction **`OP_P_DPB`** (`(p-dpb (byte 8 0/8/16/24))`), avoiding type traps on zero-initialized (`DTP-NULL`) cold VRAM words, and advances scanlines with `(pointer-plus (imm 64))` to preserve `DTP-PHYSICAL-ADDRESS`.

### Dual Input: XL1200 SLB Console Keyboard (AM9517 DMA Ring) + Serial Ch.B
`console-init` resets the serial subsystem via `MERLIN_SERIAL_CTRL_PMA` (`0x44014800`: `0x00 → 0x80 → 0xA0`, keeping `NMI_DISABLE_L` bit `<2> = 0` so `h-c-FUNCTION` stays masked during PROM bring-up), initializes DUSCC Ch.A with an **AM9517 / Intel 8237A Ch.0 1 KiB RX DMA ring** in I/O Board 0 SRAM (`0x40004000`), and enables Serial Ch.B TX/RX. All 8-bit peripheral reads (DUSCC, AM9517, WD33C93) use the Merlin-II **two-step `io-read`** protocol (write read-trigger address `0x44017100+r` / `0x44017300+r` / `0x44017900+r`, then read the latched byte from the poll register).

`console-poll-key` checks both channels non-blockingly:
- **XL1200 SLB Console Keyboard on Ch.A RX (AM9517 Ch.0 DMA ring)**: reads incoming bytes from the `0x40004000` SRAM ring, parses 2-byte `SLB_TYPE_KEY_DOWN` (`0xC0` + 7-bit SLB keycode) wire packets, ignores `KEY_UP` (`0xD0`) and pure Shift modifiers, and decodes digits `'0'..'6'`, `Return`, `Escape`, and any other key (mapped to Space to interrupt the countdown).
- **Serial Ch.B RX** (`GSR` bit 4, `RXFIFO 0x44017134` via two-step `io-read`): returns raw ASCII bytes for headless serial consoles.

### 3-Second Countdown & Interactive Menu Transcript
Timing uses `IVORY_REG_MICROSECOND_CLOCK` (`#o47`, read via `(read-internal-register :microsecond-clock)`) with wrap-safe `(32-bit-difference (sp-pop))`:
- In interactive realtime GUI mode: exact **3.0 wall-clock seconds** (`3,000,000` µs = `#x2DC6C0`).
- In deterministic headless `--steps` / `--puppet` mode: `12,000,000` instructions (`1 µs` per 4 instructions).

Example session when interrupted with two FEPFS disks (IDs 0 and 2) and a Genera 8.3 CD-ROM (ID 4) attached:

```text
XL1200 Clean-Room SCSI/CD-ROM Boot PROM v1.1
Press any key within 3s to select SCSI boot device... 3
PROM: scanning SCSI bus (IDs 0..6)...
Eligible SCSI boot devices:
  [0] SCSI ID 0 -> FEP7:   (FEPFS Disk, dpn=232) [default]
  [2] SCSI ID 2 -> FEP9:   (FEPFS Disk, dpn=232)
  [4] SCSI ID 4 -> CART11: (ISO-9660 CD-ROM, lba=158514)
Select SCSI target ID [0-6] (Enter = default ID 0): 4
PROM: loading IFEP kernel from CART11: (ISO-9660)...
PROM: cache=2, handing off to FEP-STARTUP...
```

- Pressing **`0`–`6`** selects that SCSI target if bootable (non-bootable IDs print `Target <N> has no bootable media` and re-prompt).
- Pressing **`Enter`** or **`Escape`** boots the `[default]` target.
- Default selection priority: Target `0` (`FEP7:`) → first bootable FEPFS disk (`0..6`) → Target `4` (`CART11:`) → first bootable ISO-9660 CD-ROM (`0..6`).

---

## 5. Storage Drivers & `.fep` Kernel Loader

### WD33C93 / WD33C93A SCSI Driver (`prom/src/scsi-wd33c93a.lisp`)
- Drives the Merlin-II WD33C93/WD33C93A window (`0x44015000` SCSI/DMA control, `0x44017800`/`0x44017900` two-step polled registers, `0x4401A000` `START_WRAP = 0x3D`, `0x4401B800` `DMA_COUNTER`) and the 32 KiB IO0 SRAM DMA ring (`0x40005000..0x40006FFF`).
- `scsi-reset` programs `OWN_ID = 0x87` (initiator ID 7 + clock divisor), issues `WD_CMD_RESET` (`0x00`), waits for the reset interrupt, and configures `TIMEOUT`, `SOURCE_ID`, and `CONTROL`.
- Supports `TEST UNIT READY` (`0x00`), `REQUEST SENSE` (`0x03`, including automatic Unit Attention retry before `READ CAPACITY(10)`), `INQUIRY` (`0x12`), `READ CAPACITY` (`0x25`), and `READ(10)` (`0x28`), including multi-chunk transfers pausing at `CMD_PHASE = 0x46` (`SCSI_STATUS = 0x49`/`0x48`) and resuming at `CMD_PHASE = 0x45` when transfers exceed 32 KiB.

### Boot Path A: FEPFS Hard Disk (`prom/src/fepfs-boot.lisp`)
1. `fepfs-probe-target (tid)`: confirms `INQUIRY` peripheral device type `0x00`, `READ CAPACITY`, sector 0 `"LABL"` magic (`0x4C42414C` LE), non-zero `fep_dpn = LABL[53] & 0x07FFFFFF`, and `"FEPF"` header (`0x46455046` LE) at `fep_dpn`.
2. `fepfs-boot-target (tid fep-dpn)`: caches disk label word 55 (`labl-color-startup-dpn`), flattens direct extents and indirect `FEPP` blocks (bit 24 set) from the `FEPF` header into `VMA-EXTENT-TBL` (up to 512 extents), streams 1,280-byte pages through `fep-load-and-verify-stream`, writes `BOOT-FEP-KERNEL-DPN = ((7 + tid) << 27) | (fep_dpn & 0x07FFFFFF)` to **`0xF8000F35`** (`*BOOT-SPY-BLOCK-ADDRESS* + 0x35`), and propagates `labl-color-startup-dpn` with `((7 + tid) << 27)` into **`VMA-BOOT-COLOR-STARTUP-DPN` (`0xF8000F37`)** so IFEP cold-boots onto a FrameThrower CCU primary console when configured.

### Boot Path B: ISO-9660 CD-ROM (`prom/src/iso9660-boot.lisp`)
1. `iso9660-probe-target (tid)`: confirms `INQUIRY` peripheral device type `0x05` (CD-ROM) and `READ CAPACITY` (retrying on Unit Attention).
   - **Fast path (LBA 17 Boot Record)**: verifies type `0x00` + `"CD00"` and reads the 32-bit LE kernel starting LBA at `bytes[72..75]` (e.g., LBA `158514` → `SYS/IFEP/I325_BOL.FEP;11`).
   - **PVD fallback (LBA 16)**: parses Root Directory extent (`bytes[158..161]`), walks `SYS` → `IFEP` (case-insensitive, stripping `;version`), and locates `I325_BOL.FEP` or `I328_KERNEL.FEP`.
2. `iso9660-boot-target (tid kern-lba)`: streams 2,048-byte CD sectors (`512` u32 words) through a word-aligned reblocker into 1,280-byte FEP pages (`320` u32 words) for `fep-load-and-verify-stream`, then writes `BOOT-FEP-KERNEL-DPN = ((7 + tid) << 27) | (kern_lba & 0x07FFFFFF)` to **`0xF8000F35`** (e.g. `0x58000000 | lba` for `CART11:`).
   - **Unit naming (`CART:` vs. `CDROMn:`)**: The Device PROM and `i325-bol.fep` (Boot Overlay Loader) address SCSI CD-ROM target `tid` as **`CART<7+tid>:`** (unit `7 + tid`, e.g., SCSI ID 4 → `CART11:`). Once Genera 8.3 boots, Genera's ISO-9660 access path names the same target **`CDROM<tid>:`** (e.g., SCSI ID 4 → `LOCAL|CDROM4:>`).

### Shared `.fep` Unpacker & Handoff (`prom/src/fep-loader.lisp`)
- Unpacks 1,280-byte pages structured as 64 × 20-byte **tag-first** chunks (`bytes[0..3]` = 4 tag bytes, `bytes[4..19]` = 4 little-endian 32-bit data words).
- Walks Page 0's 3-word descriptors starting at word 8 (`target_vma`, `spec`, `source`):
  - **Page extents**: streams pages into destination Zone 31 VMAs.
  - **Inline patches (`spec` bit 24)**: writes `FEP-COMMUNICATION-AREA` fields including `FEP-VERSION-NUMBER` (`0xF8041000`) and `(FUNCTION FEP-STARTUP)` (`0xF8041002`).
- Verifies the running 32-bit ones-complement end-around-carry checksum against Page 0 word 5, sets Merlin-II Cache Mode 2 (`0x0A000004 = 2`) preserved from early init, sets LED `0x07`, and invokes `(FUNCTION FEP-STARTUP)` at `0xF8041002` via `START-CALL` / `FINISH-CALL-N :effect 0`.

---

## 6. Hardware & Memory Reference Tables

### Merlin-II Diagnostic LED Milestones (`PMA 0x0A000000`)
| LED Value | Stage | Meaning |
| :---: | :--- | :--- |
| `0x01` | Early POST | Cold reset reached `0xF8007162` |
| `0x02` | Cache Init | Merlin-II Main-Board Cache Mode 2 enabled (`0x0A000004 ← 0x02`) |
| `0x03` | SCSI & Menu | WD33C93A reset, 3s countdown prompt, SCSI `0..6` scan, and interactive menu |
| `0x04` | Disk Load | Loading IFEP kernel from FEPFS hard disk (`FEP<7+tid>:`) |
| `0x05` | CD-ROM Load | Loading IFEP kernel from ISO-9660 CD-ROM (`CART<7+tid>:`) |
| `0x07` | Handoff | Checksum verified; transferring control to `(FUNCTION FEP-STARTUP)` |
| `0x0F` | Fatal Halt | No bootable SCSI device found or kernel load/checksum failure (`HALT`) |

### Zone 31 PROM Memory & Scratch Map
| VMA Range | Size | Purpose |
| :--- | :---: | :--- |
| `0xF8000100..0xF8000EFF` | `3,584 W` (`0xE00`) | Cold-reset Ivory control stack (`*BOOT-STACK-BASE* = 0xF8000100`, `FP = 0xF8000100`) |
| `0xF8000F00..0xF8000FFF` | `256 W` | **`BOOT-DATA-AREA` (`*BOOT-SPY-BLOCK-ADDRESS*`)**: `CRASH-ACTION = 2` at `+0x30` (`0xF8000F30`), `BOOT-FEP-KERNEL-DPN` at `+0x35` (`0xF8000F35`), `BOOT-DEVICE-PROM-VERSION` at `+0x36` (`0xF8000F36`, written by Stage-1 Boot ROM and preserved by Stage-2), `VMA-BOOT-COLOR-STARTUP-DPN` at `+0x37` (`0xF8000F37`, populated from `LABL[55]` `labl-color-startup-dpn` with `(unit << 27)` for FrameThrower CCU cold boot) |
| `0xF8007162..0xF8007923` | `1,985 W` (`9,925 B` payload) | Stage-2 Device PROM v1.1 executable code, string tables, and `font8x8-table` |
| `0xF8008000..0xF8008014` | `21 W` | PROM runtime globals (active target, block size, stream state, FB cursor, SLB parser state, default target, eligible count) |
| `0xF8008040..0xF800805B` | `28 W` | `VMA-SCSI-SCAN-TBL`: 7 SCSI targets × 4 words `(kind, boot_loc, blksize, flags)` |
| `0xF8008100..0xF80082FF` | `512 W` | `VMA-CD-SECTOR-BUF`: 2,048-byte CD-ROM sector / `FEPF` header buffer |
| `0xF8008400..0xF800853F` | `320 W` | `VMA-RAW-PAGE-BUF`: 1,280-byte raw `LABL` / `FEPP` / `.fep` page buffer |
| `0xF8008600..0xF80086FF` | `256 W` | `VMA-FEP-PAGE0-BUF`: unpacked 40-bit `.fep` Page 0 descriptor table |
| `0xF8008800..0xF8008BFF` | `1,024 W` | `VMA-EXTENT-TBL`: up to 512 flattened `(dpn, npages)` disk extents |
| `0xF8041000..0xF8041002` | `3 W` | `FEP-COMMUNICATION-AREA` (`FEP-VERSION-NUMBER`, `(FUNCTION FEP-STARTUP)`) |
| `0xFFFE0000..0xFFFE003F` | `64 W` | Read-Only Wired Boot Comm Area (`*BOOT-SPY-PC*`, `*BOOT-SPY-BLOCK-ADDRESS* = 0xF8000F00`, `*BOOT-PROM-VERSION*`; owned by Stage-1 Boot ROM, never overwritten by Stage-2) |

> **Why `BOOT-DATA-AREA` is at `0xF8000F00` (not `0xF8040940`)**: `GENERA_8_3.ILOD` wired loadmap entry 0 loads `0x10C00` words starting at `0xF8040000`, overwriting `0xF8040940..0xF8040978`. Placing `*BOOT-SPY-BLOCK-ADDRESS*` at `0xF8000F00` (between the boot stack `0xF8000100..0xF8000EFF` and IFEP overlays `0xF8001000..`) matches genuine `fep330/rom.dump` (which dereferences `0xFFFE0007` everywhere) and preserves both `BOOT-FEP-KERNEL-DPN` and `BOOT-DEVICE-PROM-VERSION` across `Boot`.

### Source Inventory (`prom/`)
| File | Role |
| :--- | :--- |
| [`prom/Makefile`](../prom/Makefile) | Assembles `custom-rom.dump`, split `115988`/`115989` EPROMs, `custom-diag.flod`, and `emu/tests/fixtures/diag-prom.dump` (`diag` / `check-diag`) |
| [`prom/src/boot-prom.lisp`](../prom/src/boot-prom.lisp) | Top-level `:ifep-prom` module (`:entry boot-entry`, `:vma #xF8007162`) |
| [`prom/src/hw-defs.lisp`](../prom/src/hw-defs.lisp) | Merlin-II PMA constants, DUSCC Ch.A/B, WD33C93A regs, Zone 31 globals & buffers (incl. `VMA-BOOT-COLOR-STARTUP-DPN`) |
| [`prom/src/entry.lisp`](../prom/src/entry.lisp) | Reset vector, Cache Mode 2, video/DUSCC init, Boot Comm & Spy block init, fatal halt |
| [`prom/src/console.lisp`](../prom/src/console.lisp) | 1bpp VRAM text renderer (`OP_P_DPB`), Serial Ch.B TX/RX, SLB Ch.A keyboard decoder, `read-us-clock` |
| [`prom/src/font8x8.lisp`](../prom/src/font8x8.lisp) | Clean-room 5×7-in-8×8 LSB-first ASCII bitmap font (`0x20..0x7E`) |
| [`prom/src/scsi-wd33c93a.lisp`](../prom/src/scsi-wd33c93a.lisp) | WD33C93A + 32 KiB SRAM DMA ring driver (`INQUIRY`, `READ CAPACITY`, `READ(10)`) |
| [`prom/src/fep-loader.lisp`](../prom/src/fep-loader.lisp) | Shared `.fep` Page 0 parser, 20-byte tag-first unpacker, ones-complement checksum |
| [`prom/src/fepfs-boot.lisp`](../prom/src/fepfs-boot.lisp) | Multi-target `LABL`/`FEPF`/`FEPP` probe, `labl-color-startup-dpn` propagation (`0xF8000F37`), and `FEP<7+tid>:` disk loader |
| [`prom/src/iso9660-boot.lisp`](../prom/src/iso9660-boot.lisp) | Multi-target ISO-9660 LBA 17/16 probe and `CART<7+tid>:` 2,048B → 1,280B reblocker |
| [`prom/src/boot-main.lisp`](../prom/src/boot-main.lisp) | 3s countdown, SCSI `0..6` scanner, interactive selection menu, `FEP-STARTUP` handoff |
| [`prom/overlays/ifep328-sdk.lisp`](../prom/overlays/ifep328-sdk.lisp) | IFEP 328 Kernel UID, resident service indirect cells, and hardware PMA constants |
| [`prom/overlays/hello-overlay.lisp`](../prom/overlays/hello-overlay.lisp) | Sample dynamic `.flod` overlay implementing `Show Emulator Info` |
| [`prom/diag/diag-prom.lisp`](../prom/diag/diag-prom.lisp) | Top-level clean-room Ivory Rev 4/4A Diagnostic PROM (`emu/tests/fixtures/diag-prom.dump`) for `test_diff_lockstep` |
| [`prom/diag/diag-defs.lisp`](../prom/diag/diag-defs.lisp) | Diagnostic PROM mailbox (`0xF8008000..0xF8008003`), CRC-32 accumulator, and pass/fail helpers |
| [`prom/diag/suite-arith-branch.lisp`](../prom/diag/suite-arith-branch.lisp) | Suites 0–1: ALU, bitfields, tags, all 8 `TYPE-MEMBER*`, all 16 conditional branches, and cross-page jumps |
| [`prom/diag/suite-calls-stack.lisp`](../prom/diag/suite-calls-stack.lisp) | Suite 2: Deep call/return stack-cache spill/fill, odd/indirect/prefetch calls, and EVCP |
| [`prom/diag/suite-lists-mem-pht.lisp`](../prom/diag/suite-lists-mem-pht.lisp) | Suites 3–4: CDR-coded lists, `ONE-Q`/`ELEMENT` forwarding, Zone 0 PHT collisions, page-fault restart, and SMC |
| [`prom/diag/suite-fpa-hw.lisp`](../prom/diag/suite-fpa-hw.lisp) | Suite 5: Weitek W3x64 FPA float ops plus Merlin-II cache, LEDs, microsecond clock, and 1-bpp VRAM |

---

## 7. Custom IFEP 328 Overlays (`.flod`)

`prom/overlays/hello-overlay.lisp` demonstrates writing and loading a new interactive command into an authentic running `i328-kernel.fep` session:

1. **Assemble the overlay**:
   ```bash
   make -C prom overlay
   # -> prom/build/custom-diag.flod (Kernel UID 5c3931aef3e75a93, command "Show Emulator Info")
   ```
2. **Inject it into an XL1200 FEPFS disk image** (use a writable copy):
   ```bash
   ./emu/build/ivory-fep-convert --inject disks/my-fep.raw prom/build/custom-diag.flod CUSTOM-DIAG FLOD 1
   ```
3. **Scan and execute at `FEP Command:`**:
   ```text
   FEP Command: Scan FEP7:>custom-diag.flod.1
   FEP Command: Show Emulator Info
   XL1200 Clean-Room Emulator Overlay: IFEP 328, Merlin-II Cache=2, Boot Unit=7 DPN=232
     Merlin-II VideoCtrl=2 LEDs=0x4 (assembled with portable CL ivasm)
   ```

For the full IFEP 328 overlay ABI, Kernel Build UID matching, resident service entry points (`FORMAT`, default command dispatch, symbol addresses), and `0xF8001100` overlay window details, see [`docs/fep-internals-and-overlays.md`](fep-internals-and-overlays.md).
