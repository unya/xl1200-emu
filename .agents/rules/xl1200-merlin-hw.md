---
trigger: model_decision
description: "Use when working on Merlin-II XL1200 board peripherals, physical memory map, Zone 31/PHT paging, IFEP promJ Boot PROM loading, cold power-reset, WD33C93A SCSI multi-chunk DMA, NVRAM, or Ethernet/Serial hardware."
---

# Merlin-II XL1200 Hardware, Paging, Boot PROM & SCSI DMA Invariants

## 1. Paging, Zone 31 & Boot Comm Area
- **256-Word Paging**: 256 words/page (1,280 bytes/sector on SCSI disks), translated via the Page Hash Table (PHT) with grouped bit-run `ivory_pht_hash()` and coherent 256-page `IvoryDcache` (`map_epoch`).
- **Zone 31 (`0xF8000000`–`0xFFFFFFFF`, VMA=PMA)**: Strips `<31:27>` to a 27-bit physical bus (`VMA & 0x07FFFFFF`, 128 MW window). Top 64 KW (`0x07FE0000`–`0x07FEFFFF`, `#o777400000`–`#o777577777`) holds the 64-word Wired Boot Comm Area (`0xFFFE0000`, `*BOOT-SPY-PC*` halt vector at `+0x10..+0x12`) and Boot PROM window.

## 2. `IFEP promJ` Boot PROM Loading & Cold Power Reset
- **Split-Chip & Combined PROMs (`emu/src/loader.c`)**:
  - `ifep_load_rom_files(lo, hi)` joins the two raw 64 KiB EPROM dumps (`115988-*.bin` low ‖ `115989-*.bin` high == 128 KiB `rom.dump`) and parses them as one `IFEP prom` image (`hi == NULL` loads a combined image).
  - 30-byte header (`"IFEP prom"` + version + 5 LE words), followed by checksummed sections (`vma_base`, `word_count`, LE 5-byte words `[data<7:0>, data<15:8>, data<23:16>, data<31:24>, (cdr<<6)|dtp]`) and footer (`entry_vma`, `0xFFFFFFFF`), with no bus byte-swapping.
  - CLI: `--rom 115988-e.bin --rom-hi 115989-e.bin` (a lone `--rom 115988-*.bin` auto-pairs `115989` via `ifep_guess_rom_hi_path`) or `--rom rom.dump`. Config: `:rom '("115988-e.bin" "115989-e.bin")` or a string.
  - ROMs are user-supplied; ROM-dependent tests locate them via `emu/tests/test_rom_fixture.h` (`$IVORY_FEP_ROM_DIR`, then `ivory-fep-roms/fep330`) and exit `77` (SKIP) when absent.
- **RAM-Resident IFEP ROMs & Cold `power-reset`**:
  - FEP 3.30 (`IFEP promJ`) loads into Zone 31 RAM (`0xF8001000..0xF80071F2`, cold-boot entry `0xF8007162`). Cold `power-reset` zeroes RAM and must reload `--rom`/`--kernel` into RAM using saved `DebugCtlServer` boot fields.
  - `debug_ctl_open()` calls `debug_ctl_init()` (`memset` on `DebugCtlServer`); always save and restore `boot_rom_path`, `boot_rom_hi_path`, `boot_kernel_path`, and `boot_entry_vma` across `debug_ctl_open()`.
  - In `power-reset` tests, free RAM markers must stay above `0x00007200` (addresses inside `0x00001088..0x000071F2` overlap reloaded `rom.dump` section `[0]`).

## 3. Verified Merlin-II XL1200 Physical Memory Map (`emu/include/ivory_hw.h`)
Peripherals are accessed via `DTP-PHYSICAL-ADDRESS`:
- `0x00000000`–`0x007FFFFF`: Contiguous main RAM (8 MW default; expandable via `--ram-mw`, preserving `0x00800000` hardware boundary in Zone 31).
- `0x07FE0000`–`0x07FEFFFF`: Boot Comm Area (`0xFFFE0000`) & Boot PROM window.
- `0x08000000`: Intel 82C54 PIT (Timers 0/1/2).
- `0x09000000`: Mostek MK48T02 2 KiB NVRAM & TOD clock (`0x090007F8..0x090007FF`).
- `0x0A000000`..`0x0A00000C`: Diagnostic LEDs (`0x0A000000`), Cache Control (`0x0A000004`), ECO / VME Timeout (`0x0A000008`, `MERLIN_VME_TIMEOUT_PMA`, default `0x0FF4FF11`), Merlin-II Interrupt Status/Control (`0x0A00000C`).
- `0x40000000` (`64 KW`): IO0 Shared SRAM (Ethernet rings, Serial DMA buffer `+0x4200`, SCSI DMA buffer `+0x5000`).
- `0x44014000`..`0x4402D001`: IO0 registers — ESDI status (`0x44014000`), Serial Ctrl (`0x44014800`), SCSI Ctrl (`0x44015000`), IO0 ID ROM read / Intel 82586 Ethernet Ctrl `<7:5>` write (`0x44016000`, `MERLIN_IO0_ID_ROM_BASE_PMA`), SCN68562 DUSCC (`0x44017000`/`0x44017100`), Intel 8237A DMAC (`0x44017200`/`0x44017300`), WD33C93A SCSI (`0x44017800`..`0x4401B800`), DP8466 ESDI (`0x44020000`), Video VPOS (`0x44024000`), Video/Audio Ctrl `<4:0>` (`0x4402C000`), Brooktree 8158 RAMDAC (`0x4402D000`/`0x4402D001`).
- `0x48000000` (`512 KW`): 1bpp monochrome VRAM (`1152×896`, stride 64 words/row, LSB = leftmost pixel).
- `0x80000000`, `0x88000000`, `0x8FF80000`: VMEbus control & VIC068 interface.

## 4. WD33C93A Multi-Chunk DMA (`> 32 KiB` Transfers)
- Merlin's SCSI SRAM ring buffer is `32 KiB`, whereas Genera streams (such as `iso9660-input-stream-mixin`) issue `64 KiB` `READ_10` requests.
- When chunk DMA finishes with remaining transfer count, pause at `command-phase = 0x45` (`0x19` Data-In / `0x18` Data-Out) and resume cleanly on `scsi-transfer-reconnect`.
- Because `scsi-transfer-reconnect` clears `DEST_ID<2:0>` to `0`, track the active target in bus-isolated `WD_REG_INT_ACTIVE_TARGET` (`0x1DU`).
