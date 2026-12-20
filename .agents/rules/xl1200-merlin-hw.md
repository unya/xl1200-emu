---
trigger: model_decision
description: "Use when working on Merlin-II XL1200 board peripherals, physical memory map, Zone 31/PHT paging, IFEP prom Device PROM loading, cold power-reset, WD33C93/WD33C93A SCSI multi-chunk DMA, NVRAM, or Ethernet/Serial hardware."
---

# Merlin-II XL1200 Hardware, Paging, Boot PROM & SCSI DMA Invariants

## 1. Paging, Zone 31 & Boot Comm Area
- **256-Word Paging**: 256 words/page (1,280 bytes/sector on SCSI disks), translated via the Page Hash Table (PHT) with inlined `ivory_pht_hash()` / 4-lane scalar `pht_probe_bucket()`, split I/D `ic_map_cache` (`code_map_epoch`), and coherent 2,048-page (`512×4`) `IvoryDcache` (`map_epoch`).
- **Zone 31 (`0xF8000000`–`0xFFFFFFFF`, VMA=PMA)**: Strips `<31:27>` to a 27-bit physical bus (`VMA & 0x07FFFFFF`, 128 MW window). Top 64 KW (`0x07FE0000`–`0x07FEFFFF`, `#o777400000`–`#o777577777`) holds the read-only 64-word Wired Boot Comm Area (`0xFFFE0000`, `*BOOT-SPY-PC*` halt vector at `+0x10..+0x12`, `*BOOT-SPY-BLOCK-ADDRESS*` at `+0x07`, `*BOOT-PROM-VERSION*` at `+0x0A`) and Stage-1 Boot ROM (`CY7C291`, cold reset vector `0xFFFE0040`).
- **Boot Data Area (`0xF8000F00..0xF8000FFF`)**: `*BOOT-SPY-BLOCK-ADDRESS*` (`0xFFFE0007`) points to **`0xF8000F00`** (above the boot stack `0xF8000100..0xF8000EFF` and below IFEP overlays `0xF8001000..`), NOT `0xF8040940` (`GENERA_8_3.ILOD` wired loadmap entry 0 overwrites `0xF8040000..0xF8050BFF`, wiping `BOOT-FEP-KERNEL-DPN` and `BOOT-DEVICE-PROM-VERSION` if placed there). `BOOT-FEP-KERNEL-DPN` lives at `+0x35` (`0xF8000F35`) and `BOOT-DEVICE-PROM-VERSION` lives at `+0x36` (`0xF8000F36`).

## 2. `"IFEP prom"` Device PROM Loading & Cold Power Reset
- **Split-Chip & Combined Device PROMs (`emu/src/loader.c`)**:
  - `ifep_load_rom_files(lo, hi)` joins the two raw 64 KiB Stage-2 Device PROM EPROM dumps (`115988-*.bin` low ‖ `115989-*.bin` high == 128 KiB `rom.dump`) and parses them as one `"IFEP prom"` image (`hi == NULL` loads a combined image).
  - 30-byte header: **9-byte** ASCII magic `"IFEP prom"` followed at offset **`9`** by a little-endian `uint32_t` version (`330` = `0x0000014A` for FEP 3.30 — its LSB `0x4A` is ASCII `'J'`, verified in `cp/fep-file-commands.lisp:1937-1945`), followed by 4 LE words and 1 pad byte; then checksummed sections (`vma_base`, `word_count`, LE 5-byte words `[data<7:0>, data<15:8>, data<23:16>, data<31:24>, (cdr<<6)|dtp]`) and footer (`entry_vma`, `0xFFFFFFFF`), with no bus byte-swapping.
  - CLI: `--rom 115988-e.bin --rom-hi 115989-e.bin` (a lone `--rom 115988-*.bin` auto-pairs `115989` via `ifep_guess_rom_hi_path`) or `--rom rom.dump`. Config: `:rom '("115988-e.bin" "115989-e.bin")` or a string.
  - ROMs are user-supplied; ROM-dependent tests locate them via `emu/tests/test_rom_fixture.h` (`$IVORY_FEP_ROM_DIR`, then `ivory-fep-roms/fep330`) and exit `77` (SKIP) when absent.
- **RAM-Resident IFEP Device PROMs & Cold `power-reset`**:
  - FEP 3.30 (`"IFEP prom"` v330) loads into Zone 31 RAM (`0xF8001000..0xF80071F2`, cold-boot entry `0xF8007162`). Cold `power-reset` zeroes RAM and must reload `--rom`/`--kernel` into RAM using saved `DebugCtlServer` boot fields.
  - `debug_ctl_open()` calls `debug_ctl_init()` (`memset` on `DebugCtlServer`); always save and restore `boot_rom_path`, `boot_rom_hi_path`, `boot_kernel_path`, and `boot_entry_vma` across `debug_ctl_open()`.
  - In `power-reset` tests, free RAM markers must stay above `0x00007200` (addresses inside `0x00001088..0x000071F2` overlap reloaded `rom.dump` section `[0]`).

## 3. Verified Merlin-II XL1200 Physical Memory Map (`emu/include/ivory_hw.h`)
Peripherals are accessed via `DTP-PHYSICAL-ADDRESS`:
- `0x00000000`–`0x007FFFFF`: Contiguous mainboard RAM (8 MW cap for genuine IFEP, which probes 4 × 2 MW chunks at `0, 2, 4, 6 MW`; RAM `> 8 MW` routes to Expansion Memory Boards #0–#2 at `0x10/0x20/0x30_000000`).
- `0x07FE0000`–`0x07FEFFFF`: Read-only Boot Comm Area (`0xFFFE0000..0xFFFE003F`) & Stage-1 Boot ROM (`CY7C291`, reset vector `0xFFFE0040`).
- `0x08000000`–`0x08000003`: Intel 82C54 PIT (Timers 0/1/2 + Control).
- `0x09000000`–`0x090007FF`: Mostek MK48T02 2 KiB NVRAM & TOD clock (`0x090007F8..0x090007FF`).
- `0x0A000000`..`0x0A00000C`: Diagnostic LEDs (`0x0A000000`), Cache Control (`0x0A000004`), read-only ECO Register (`0x0A000008`, `MERLIN_VME_TIMEOUT_PMA`, default **`0xFFF5FFF1`** with `mem0..2` absent `<15:4> = 0xFFF` when mainboard-only; `0xFFF51111` with 3 expansion memory boards), Merlin-II Interrupt Status/Control (`0x0A00000C`).
- `0x40000000` (`64 KW`): IO0 Shared SRAM (Ethernet rings, Serial DMA buffer `+0x4200`, SCSI DMA buffer `+0x5000`); `0x41008000..0x41008005` IO0 Ethernet MAC mirror.
- `0x44014000`..`0x4402D001`: IO0 registers — ESDI status (`0x44014000`), Serial Ctrl (`0x44014800`), SCSI Ctrl (`0x44015000`), IO0 ID ROM read / Intel 82586 Ethernet Ctrl `<7:5>` write (`0x44016000`, `MERLIN_IO0_ID_ROM_BASE_PMA`), SCN68562 DUSCC (`0x44017000`/`0x44017100`), Intel 8237A DMAC (`0x44017200`/`0x44017300`), WD33C93/WD33C93A SCSI (`0x44017800`..`0x4401B800`), DP8466 ESDI (`0x44020000`), Video VPOS (`0x44024000`), Video/Audio Ctrl `<4:0>` (`0x4402C000`), **Signetics SCN2674 AVDC** (`0x4402D000`/`0x4402D001`).
- `0x48000000` (`64 KW` real B&W VRAM): 1bpp monochrome VRAM (**`1152×880`** visible raster via SCN2674, stride 64 words/row, LSB = leftmost pixel).
- `0x80000000` (1 MiB VME Slave Buffer `0x80000000..0x8003FFFF`, vector `#x5F`, BERR when absent), `0x88000000..0x880002FF` (Polled VME + VIC068, plus shuffled polled-data `0x98/0xA8/0xB8_000080`), `0xC0000000..0xFFFFFFFF` (Direct VME window). (`0x8FF80000` is Merlin-I / XL400 only.)
- **Multiple Merlin I/O Boards & Slot 2 Limit**: IO0 (`0x4xxxxxxx`) and IO1 (`0x5xxxxxxx`) support SCSI + ESDI + Ethernet (IO0 also carries Serial/Console/VRAM). **IO2 (`0x6xxxxxxx`) is Ethernet-only** (single IRQ bit `<19>`, no SCSI/ESDI in hardware or Genera 8.3). Keep `sizeof(MerlinBoard)` frozen at `278528U` by storing optional subsystem pointers (`esdi`, `extra_io[2]`, `serial_ext`) inside `_reserved`.
- **DP8466 ESDI ECO Drive-ID Quirk**: When IO0 ECO (`0x0A000008<19:16>`) is neither `0` nor `0xF`, Genera's `twiddle-Merlin-ESDI-drive-id` bit-reverses the 3-bit ESDI drive ID (`1↔4`, `3↔6`); both the emulator and Boot PROM must mirror this mapping.
- **Merlin-II VMEbus Slave-Buffer Constraint**: External VME masters cannot DMA into Ivory main RAM — only into the 1 MiB VME Slave Buffer (`0x80000000..0x8003FFFF`, vector `#x5F`). Stock Genera 8.3 ships no third-party VME storage/serial/network drivers beyond Univision and FrameThrower.

## 4. WD33C93 / WD33C93A Multi-Chunk DMA (`> 32 KiB` Transfers)
- Merlin's SCSI SRAM ring buffer is `32 KiB`, whereas Genera streams (such as `iso9660-input-stream-mixin`) issue `64 KiB` `READ_10`/`READ_6` requests.
- When chunk DMA reaches transfer count `0` with remaining data, pause at **`CMD_PHASE = 0x46`** and raise status **`0x49`** (Data-In) / **`0x48`** (Data-Out) while staying connected; Genera drains/refills SRAM, writes **`CMD_PHASE = 0x45`**, and resumes cleanly on `Select-and-Transfer` (`scsi-transfer-reconnect`).
- Because `scsi-transfer-reconnect` clears `DEST_ID<2:0>` to `0`, track the active target in bus-isolated `WD_REG_INT_ACTIVE_TARGET` (`0x1DU`).

## 5. NVRAM RTC, Console Audio, VMEbus Cards & Genera Distribution Media
- **MK48T02 NVRAM RTC Default**: `nvram->time_offset_sec` MUST default to `0` (authentic unshifted host UTC); `-28y` shifting (`--rtc-y2k-shift` / Machine Setup checkbox) must remain strictly opt-in.
- **SLB Console Audio (`0x4402C000<3:4>` & SLB `0x92`)**: `VIDEO_CTRL<3:4>` drives the 880/1320 Hz beeper; SLB `0x92` (`%CONSOLE-SET-VOLUME`) encodes **inverted 6-bit attenuation** (`0`/`1` = loudest, `63` = mute per `sys/console.lisp:145-151` & FEP 3.30 boot `0x92 0x00`).
- **VMEbus Card Core Decoupling (`vme_*.c`)**: Never call `merlin.o`-only helpers such as `merlin_refresh_irq_cache()` from VME card drivers (breaks standalone `test_mem` linkage); call `vme_bus_refresh_irqs()` + `vme_bus_pending_merlin_irqs()` and update `board->irq_active_cached` bits `0x0C` directly.
- **Genera FEPFS & Distribution `.TAPE` Encoding (`ivory-fep-convert`)**:
  - FEPFS (`FEPn:`) is flat-root with **4-char max file types** and performs zero newline/tab translation. Host text/Lisp files injected into FEPFS (`--inject --text`) or uncompressed `EMBEDDED-LENGTH-STREAM VERSION 1` `.TAPE` images MUST apply only the exact raw-byte 6-byte `si:*unix-translation-table*` (`0x0A↔0x8D`, `0x09↔0x89`, `0x08↔0x88`, `0x0C↔0x8C`, `0x0D↔0x8A`, `0x7F↔0x87`), preserving embedded LispM bytes (`0x1C` `≤`, `0x1D` `≥`, `0x18`/`0x19`) verbatim.
  - `.IBIN` files in Distribution `.TAPE` manifests (`bin16`) require package-qualified `:ELEMENT-TYPE (LISP:UNSIGNED-BYTE 16)` (since `with-standard-io-environment` binds `*package*` to `ZL-USER`) and `:LENGTH-IN-BYTES = file_bytes / 2` (16-bit halfword count).
- **VMEbus A32 Allocation & Coexistence (`IVPV` / `IVFB` vs. FrameThrower CCU)**:
  - `IVPV` occupies top-of-VME **`0xFE000000..0xFE0003FF`** (`IVPV_VME_BASE`), and `IVFB` occupies **`0xF8000000..0xFA00FFFF`** (Ctrl `0xFA000000`). Both coexist cleanly with FrameThrower CCU primary console (`base 0`), 4B secondary FrameThrower, Univision (`0x90000000`), and full 776 MW expansion RAM (`0x10/0x20/0x30_000000` physical).
  - In wired Ivory guest Lisp (`lisp/xl1200-emu/`), encode VME A32 addresses `>= 0x80000000` as signed 32-bit fixnums (e.g. `#x-2000000` for `0xFE000000`, `#x-8000000` for `0xF8000000`) rather than bignums.
- **Non-Syncing VRAM / SRAM Fast Paths (`cpu_addr_needs_mmio_sync`, `VmeDeviceOps::is_nosync_vram`)**:
  - On-board monochrome VRAM (`MERLIN_VRAM_BASE_PMA`, `0x48000000`, preserving `vram_dirty_bitmap` / `console.vram_dirty` on writes) and IO0 SRAM (`0x40000000`) bypass per-access timer sync.
  - VME cards expose `VmeDeviceOps::is_nosync_vram(ctx, vme_addr)` for linear framebuffer apertures while keeping control/doorbell/IRQ registers strictly synced: **IVFB** returns `true` for `< VME_IVFB_VRAM_TOTAL_SIZE` (32 MiB VRAM, with 32-bit `__builtin_bswap32` fast path) and `false` for `>= VME_IVFB_CTRL_OFFSET`; **FrameThrower** returns `false` while `lle_active && asq_running` or for `>= 0x00700000`, and `true` otherwise for VRAM/DP apertures (`seg >= 1` or `seg_w < 0x00700000`).

## 6. Ethernet TAP/L2 Bridge, Idle-Yield Wakeup & DECnet Phase IV
- **TAP RX wakeup & 60-byte wire padding (`main.c`, `eth_tap_linux.c`, `eth_82586.c`)**: Both `IVPV` and hardware idle-yield MUST check `eth_tap_linux_has_rx()`, cap sleep to `1 ms` when Ethernet is attached, broadcast `wake_cv` on TAP `POLLIN`, and poll RX immediately after wakeup. Host-originated Linux TAP frames shorter than 60 B (`14..59` B, e.g., 42 B Linux ARP) MUST be zero-padded to the 60 B Ethernet wire minimum before handing to `eth_82586_rx`.
- **Dual-node MAC boot rule & DECnet Phase IV scope**: Keep Symbolics OUI (`08:00:05:xx:xx:xx`) on `--eth-mac` / `--mac` so `i328-loaders.flod` boots; let `FEP7:>Local.boot` reprogram Intel 82586 IA to DECnet Phase IV `AA-00-04-00-xx-xx` via `CMD_IA_SETUP` + `CMD_MC_SETUP` (`AB-00-00-03/04-00-00`). Symbolics `DNA 434.0` is strictly Phase IV (non-routing endnode RL/NSP/Session Control + DAP/CTERM/MAIL over `0x6003`, no Phase V/OSI CLNP/NSAP/TP4).
- **Isolated L2 bridge (`scripts/xl1200-net-bridge.sh`)**: For dual-node L2 tests, use `br-xl1200` (`10.12.0.1/24`, `stp_state=0`, `forward_delay=0`, `mcast_snooping=0`, persistent user-owned `tap-xl0`/`tap-xl1`, scoped `iptables` rules) — never alter host uplink NICs or default routes.
- **CHUDP / Chaosnet ARP (`0x0806`, `ptype=0x0804`)**: Because `libslirp` drops non-IPv4 ARP packets, `eth_mux.c` must route Ethernet ARP frames with `ptype=0x0804` to `eth_chaos_udp.c` for immediate Chaosnet ARP reply synthesis.
