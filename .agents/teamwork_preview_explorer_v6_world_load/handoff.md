# Handoff Report: Life-Support Channels, Disk Subsystem, and Genera World Loading

**Agent**: Explorer 3 (`teamwork_preview_explorer_v6_world_load`)  
**Parent**: 42270162-9396-4973-a9e7-dde6e0be069e  
**Handoff Type**: Hard (Task Complete)  
**Date**: 2026-09-08

---

## 1. Observation

1. **Life-Support Channels in `xl1200-emu`**:
   - `crates/xl1200-emu/src/life_support/comm_area.rs` (lines 192–196, 231–258): Defines channel slots and signal bits (`ColdLoadInputSignal = 0x1`, `ColdLoadOutputSignal = 0x2`, `DiskSignal = 0x10`, `HostFileSignal = 0x20`, `NetworkSignal = 0x40`).
   - `crates/xl1200-emu/src/life_support/disk.rs` (lines 15–19, 178–181):
     - Line 15: `pub const EMB_DISK_CHANNEL_TYPE: u32 = 1;`
     - Lines 18: `pub const WORDS_PER_PAGE: u32 = 256;`
     - Line 181: `let byte_offset = (page * WORDS_PER_PAGE * 4) as u64;` computes $256 \times 4 = 1024$ bytes per page.
   - `genera-original/sun/sun-ux-support/src/life.h` (line 98) and `docs/reference/macivory/substrate/disk-life.c` (line 53):
     - Explicitly define: `#define PageSize 1280 /* Bytes per logical Ivory page */`.
     - Byte offset formula in `ivory_disk.c` (line 136): `off_t off = cmd->page * PageSize;` ($1280 \times \text{page}$).

2. **Disk Image `macivory/MacIvory_Virginal_9GB.img` Geometry & APM Partitioning**:
   - Total size: `9,105,018,880` bytes (8.48 GiB).
   - Block 0: Driver Descriptor Record (`sbSig = 0x4552` `'ER'`).
   - Blocks 1..63: Apple Partition Map (`pmSig = 0x504D` `'PM'`).
   - Partition 6 (blocks `4446337 .. 8891967`, 2,170.7 MiB): `Apple_HFS` with volume name `FEP0`.
   - `docs/reference/macivory/substrate/partitions.c` (lines 110–126): Defines MacIvory virtual partitions as contiguous invisible files with Mac type `'IVRY'`, creator `'IVRY'`, name `MacIvory FEP0`.
   - `MacIvory FEP0` data fork length: `2,145,117,440` bytes ($1,675,873 \times 1280$ bytes).
   - Logical DPN 0 inside `MacIvory_Virginal_9GB.img` begins at byte offset `0x87d4bb00` (byte 2,278,865,664).

3. **Symbolics FEP Filesystem Directory on `FEP0:>`**:
   - DPN 65 (`0x87d60000` in image): Contains `FEPD` directory header with 27 entries (44 bytes per entry: 32 bytes name, 4 bytes type, 4 bytes version, 4 bytes DPN).
   - Direct verification reveals critical files at exact DPNs:
     - `ROOT-DIRECTORY.DIR` v1 at DPN 65 (`0x87d60000`).
     - `DISK-LABEL.FEP` v1 at DPN 66 (`0x87d60500`).
     - `I328-LOADERS.FLOD` v1 at DPN 860 (`0x87e59500`). Contains 28 commands including `Load World` (Entry `0o37000024304`) and `Start` (Entry `0o37000015335`).
     - `Genera-8-3.ilod` v1 at DPN 1,000,921 (offset `0x4C5D3D00` from DPN 0, size 44,403 pages = 56.8 MB).
     - `Genera-8-3-Y2K-fixed.ilod` v1 at DPN 1,045,324 (offset `0x4FC07C00`, size 2,073 pages).
     - `Hello.boot` v1 at DPN 1,126,658 (`0x55F50A00`), verbatim content:
       ```text
       Load World FEP0:>Genera-8-3-Y2K-fixed.ilod.1
       Start
       ```
     - `Local.boot` v1 at DPN 1,126,660 (`0x55F51400`), verbatim content:
       ```text
       Hello I328
       Hello Local
       ```

4. **Sun-UX `autoboot.c` & Command Loop Driving**:
   - `genera-original/sun/sun-ux-support/src/autoboot.c` (lines 82–93):
     `manage_autoboot_input` loops while `fep_status == RunningFEPStatus && !fep_busy && !fep_error`, feeding characters via `clsoInputChar (0200L)` into `ColdLoadChannel.keyboard_input_queue` with `ASCIItoLispM` translation, yielding on `\n`.
   - `genera-original/sun/sun-ux-support/src/genera.c` (lines 563–575): Once input file reaches EOF, verifies `fep_status == IdleFEPStatus` indicating Lisp takeover.

5. **Channel Dispatch Ground Truth**:
   - `genera-original/sys.sct/storage/embedded-disk-driver.lisp` (lines 43–61):
     `%toy-disk-read (#o21)` and `%toy-disk-write (#o22)` are issued directly to `disk-channel-type (1)`.
   - Disassembly of `solstice-device.prom` and `Device-PROM`:
     Driver flavors `PMACIVORY-PSEUDO-DISK-CONTROLLER` and `PMACIVORY-PSEUDO-DISK` wrap `EmbDiskChannel` (Channel Type 1).
   - FEP overlays (`.flod`) and world images (`.ilod`) are fetched exclusively via `DiskChannel` (Channel Type 1).
   - `HostFileChannel` (Channel Type 7) is invoked only for pathnames starting with `HOST:`.
   - `SCSIChannel` (Channel Type 5) is invoked only for external physical SCSI devices.

---

## 2. Logic Chain

1. **Evidence 1.1 + 1.2 $\implies$ Sector/Page Offset Discrepancy**:
   `disk.rs` computes `byte_offset = page * 1024`. Because physical Ivory pages are 1280 bytes ($256 \times 5$), every seek for page $N > 0$ is shifted by $256 \times N$ bytes, reading corrupt blocks. Fixing this requires `byte_offset = base_offset + (page * 1280)`.
2. **Evidence 2.1 + 2.2 + 2.3 $\implies$ Disk Image Base Offset Requirement**:
   Passing `--disk macivory/MacIvory_Virginal_9GB.img` without partition awareness causes `disk.rs` to read from byte 0 (the Apple partition map). The actual Symbolics FEP partition `MacIvory FEP0` starts at `0x87d4bb00`. Direct verification proves that with `base_offset = 0x87d4bb00` and `PageSize = 1280`, DPN 65 reads the authentic `FEPD` directory, DPN 860 reads `I328-LOADERS.FLOD`, and DPN 1,045,324 reads `Genera-8-3-Y2K-fixed.ilod`.
3. **Evidence 3.1 + 5.1 + 5.2 $\implies$ Channel Dispatch Confirmation**:
   The FEP kernel and PROM drivers (`PMACIVORY-PSEUDO-DISK`) direct all `FEP0:>` file accesses to `DiskChannel` (Channel Type 1). `HostFileChannel` (Type 7) and `SCSIChannel` (Type 5) are not used for FEP overlay or world loading from `FEP0:>`.
4. **Evidence 3.2 + 4.1 + 4.2 $\implies$ Autoboot Sequencing Flow**:
   When the FEP starts, `Load World` is not yet available in the base kernel. The FEP must first execute `Hello I328` (from `Local.boot`), which reads `I328-LOADERS.FLOD` (DPN 860) over `DiskChannel`. Once loaded, the 28 loader commands become active. Then `Hello.boot` executes `Load World FEP0:>Genera-8-3-Y2K-fixed.ilod.1` followed by `Start`.

---

## 3. Caveats

1. **Paging File Pre-allocation**:
   `FEP0:>` lists two 640 MB paging files (`page.page` v1 and v2, DPN 919 and 500920). If Genera attempts to initialize swap on these files during world boot, `DiskChannel` write path must be functional.
2. **Y2K-Fixed vs Base World**:
   `Hello.boot` references `Genera-8-3-Y2K-fixed.ilod.1` (2,073 pages). In Genera, this is an incremental world whose parent is `Genera-8-3.ilod.1` (44,403 pages). Both worlds reside on `FEP0:>`.
3. **Multi-DAP Reads**:
   While single-page reads use 1 DAP, large world-load chunks may issue multi-DAP requests (`n_addresses > 1`). `DiskChannel` must support iterating over all DAPs in `EmbDiskQueueElement`.

---

## 4. Conclusion

The path to autoboot and Genera world loading is fully mapped and grounded in authentic media:
1. `macivory/MacIvory_Virginal_9GB.img` contains the complete, authentic Genera 8.3 distribution, FEP overlays, and boot scripts inside `MacIvory FEP0` at image byte offset `0x87d4bb00`.
2. All file and world reads are serviced by **`DiskChannel` (Channel Type 1)**.
3. Enabling world loading in `xl1200-emu` requires four focused fixes in `crates/xl1200-emu/src/life_support/disk.rs`:
   - Set page size to 1280 bytes (`FEP_PAGE_SIZE = 1280`).
   - Add partition base offset support (`base_offset = 0x87d4bb00` for `MacIvory_Virginal_9GB.img`).
   - Support multi-DAP buffer iteration.
   - Assert `DiskSignal` in `host_to_guest_signals` upon command completion.
4. Autobooting is driven via `ColdLoadChannel.keyboard_input_queue` by scripting `Hello I328`, `Load World FEP0:>Genera-8-3-Y2K-fixed.ilod.1`, and `Start`.

---

## 5. Verification Method

To independently verify these findings:

1. **Verify APM and Partition Offsets**:
   ```bash
   python3 -c '
   with open("macivory/MacIvory_Virginal_9GB.img", "rb") as f:
       f.seek(0x87d60000) # DPN 65
       assert f.read(4) == b"DPEF", "Missing FEPD header at 0x87d60000"
       print("[PASS] DPN 65 FEPD verified at 0x87d60000")
   '
   ```

2. **Verify Directory Entries & World Image Locations**:
   ```bash
   python3 -c '
   with open("macivory/MacIvory_Virginal_9GB.img", "rb") as f:
       base = 0x87d4bb00
       f.seek(base + 1126658 * 1280) # Hello.boot
       data = f.read(64)
       swapped = bytearray(data)
       for i in range(0, len(swapped)-3, 4): swapped[i:i+4] = swapped[i:i+4][::-1]
       assert b"Load World" in swapped, "Hello.boot missing Load World"
       print("[PASS] Hello.boot verified at DPN 1126658:", bytes(swapped[:40]))
   '
   ```

3. **Verify FLOD Overlay Loaders Command Set**:
   ```bash
   nix develop --command cargo run --bin ivory-disasm -- --flod genera-original/sys.sct/ifep/i328-loaders.flod.~24~ --list-commands
   ```
   Asserts presence of `Load World` (Entry `0o37000024304`) and `Start` (Entry `0o37000015335`).

4. **Verify Workspace Tests**:
   ```bash
   ./scripts/test_1gb.sh
   ```
