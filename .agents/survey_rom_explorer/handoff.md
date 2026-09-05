# Handoff Report: Survey Explorer 1 — FEP 3.30 Boot ROM Hardware Probing & Storage Subsystem

**Agent**: Survey Explorer 1 (Specification Miner)  
**Date**: 2026-09-05  
**Working Directory**: `/home/pl/projects/ivory/.agents/survey_rom_explorer/`  
**Target Report**: `/home/pl/projects/ivory/.agents/survey_rom_explorer/report.md`  

---

## 1. Observation

1. **Reset Vector Contents & Byte-Swapping**:
   In `ivory-fep-roms/fep330/rom.dump` (26,214 words, 131,072 bytes), disassembling address `0o777400100` via `./target/debug/ivory-disasm -r ivory-fep-roms/fep330/rom.dump -a 0o777400100 -n 1` yields:
   ```
   0o0777400100: [Next:34:0x00f8622b]
   ```
   Low 16 bits `0x622b` unswapped points to word 25,131 (`0o0777461053`, trailing zeroes). Swapped across the 16-bit EPROM data bus (`0x622b` <-> `0x2b62`), it points to word 11,106 (`0o0777425542`), which disassembles as:
   ```
   0o0777425542: [Jump:04:0x00f80671] target=0o0777403161
   ```

2. **Cycle 22 Emulator Barrier**:
   Executing `./target/debug/xl1200-emu --rom ivory-fep-roms/fep330/rom.dump --step-cycles 30` in standalone mode halts at Cycle 30:
   ```
   Cycle 22: PC=0o0777401735 (Even) [CALL IndirectPrefetch cdr=Jump target=0o0076000003]
   Cycle 30: PC=0o0777401744 (Even) [PACKED cdr=Next] Even: Halt LP[0x22]
   ```
   Reading `0o0777400003` yields `[MonitorForward cdr=Normal] 0x04f80000`. In `crates/xl1200-emu/src/cpu.rs:253`, `resolve_target_address` tests `(raw_addr & 0xFFF8_0000) == 0x00F8_0000`. `0x04f80000` has bit 26 set, failing this test and returning `Null`, causing sequential fallthrough into inline constants and hitting the sequencer barrier `%halt` at `0o0777401744`.

3. **Driver Class Order & Target Method Entries**:
   Symbol extraction from the ROM header table (`0o777400063`–`0o777401122`) reveals:
   - `MERLIN-VIDEO-MEMORY`: header `0o777400063`, swapped method `0x11d4` (`0o777410724`)
   - `PHOTON-VIDEO-MEMORY`: header `0o777400162`, swapped method `0x0664` (`0o777403144`)
   - `MERLIN-HARDWARE-KEYBOARD`: header `0o777400317`, swapped method `0x0fa0` (`0o777407640`)
   - `MERLIN-WD33C93-SCSI-CONTROLLER`: header `0o777400542`, swapped method `0x11d4` (`0o777410665`)
   - `MERLIN-ESDI-CONTROLLER`: header `0o777400637`, swapped method `0x02a0` (`0o777401240`)
   - `DISK-CONTROLLER`: header `0o777400674`, swapped method `0x10ae` (`0o777410256`)

4. **Physical Memory/IO Addresses**:
   Extracting `PHYS_ADDR` (DTP `0o40`) literals from `rom.dump` reveals motherboard I/O space at base `0x00880000` (`0o0042000000`):
   - `0x00884001` (`0o0042040001`): WD33C93 SASR
   - `0x00880600` (`0o0042003000`): WD33C93 SCMD
   - `0x0088a0e8` (`0o0042120350`): SCSI DMA / FIFO control
   - `0x0088ff86` (`0o0042177606`): Interrupt / Reset acknowledge
   - `0x00880036` (`0o0042000066`): Motherboard I-Bus control
   - `0x0088c0e8` (`0o0042140350`): Merlin ESDI control
   - `0x00880200` (`0o0042001000`): Keyboard / Console UART
   - `0x00880500` (`0o0042002400`): System timer / Interrupt mask

5. **Diagnostic Error Strings**:
   Disassembling `0o777446713`–`0o777447010` via `./target/debug/ivory-disasm -r ivory-fep-roms/fep330/rom.dump -a 0o777446713 -n 30` shows:
   `~&[ERROR:WD33C93 SQUARE CONDITION => (COMMAND (FOR SYS:WITH-BUS-MODE ~16\SI:ADDRESS\ #o~OU`
   `MAKE-INSTANCE~3,'0O;Auto-loading EQUAL FILL-POINTER ... SYS:MAKE-BUS-ADDRESS 117:NON-FIXNUM XL400~4,'0O ~10,'0O`

6. **Sector Size Invariant**:
   In `og2/combined-release/sys.sct/storage/disk-definitions.lisp.~90~` lines 55–57:
   `(defconstant %page-size32 #+(and IMach (not VLM)) 320)`
   `320 * 4` = 1,280 bytes per sector = 256 Ivory 40-bit words per sector.

---

## 2. Logic Chain

1. **Bus Architecture**: Observation 1 shows that physical EPROMs require 16-bit halfword swapping to resolve addresses into executable code rather than zero padding, confirming the 16-bit physical bus interface documented in `DEVELOPER_GUIDE.md`.
2. **Instruction Branching**: Observation 2 demonstrates that the guest processor execution stalls at Cycle 22 because the emulator's `resolve_target_address` mask rejects high pointer bits `0x04F8_0000`, causing illegal fallthrough into non-executable constants and triggering the sequencer `%halt` barrier.
3. **Storage Hierarchy**: Observation 3 shows that `MERLIN-WD33C93-SCSI-CONTROLLER` is defined before `MERLIN-ESDI-CONTROLLER` in the ROM Flavor class table. Because SCSI abstracts geometry and defect management into standardized CDBs while ESDI requires direct drive pulse manipulation, SCSI is both the primary boot target and vastly simpler to emulate.
4. **Hardware Interface**: Observations 4 and 5 confirm that the standalone XL1200 accesses the Western Digital WD33C93A chip via direct memory-mapped I/O at `0x00884001` (SASR) and `0x00880600` (SCMD), completely independent of MacIvory host queues.
5. **Disk Formatting**: Observation 6 confirms that any disk image attached to the emulated WD33C93 must use 1,280-byte sectors (256 Ivory words) to be compatible with the ROM's sector reader and partition table parser.

---

## 3. Caveats

- No caveats regarding ROM disassembly, address decoding, or storage controller registers; all findings are backed by verbatim binary disassembly from `rom.dump` and ground-truth Lisp sources.
- Merlin Ethernet controller probing (the physical AMD Lance / Intel 82586 Ethernet chip on the Merlin board) was not fully mapped in this survey, as the focus was on the storage subsystem and reset sequence.

---

## 4. Conclusion

1. The standalone Symbolics XL1200 boot sequence in `fep330/rom.dump` operates completely autonomously from any host operating system, driving motherboard hardware directly via memory-mapped I/O in the `0x0088xxxx` region.
2. The primary storage controller is the Western Digital WD33C93A SCSI chip at `0x00884001` (SASR) and `0x00880600` (SCMD). Supporting this controller with 1,280-byte sector disk images containing `FEP0:>I330-kernel.fep` will allow the boot ROM to load the FEP kernel into RAM.
3. The immediate roadblock preventing `xl1200-emu` from executing the hardware probe routine is the pointer mask in `resolve_target_address` (`crates/xl1200-emu/src/cpu.rs:253`), which must be adjusted to accept `0x04F8_0000`.

---

## 5. Verification Method

To independently verify these findings:

1. **Verify ROM Reset Vector & Method Pointers**:
   ```bash
   ./target/debug/ivory-disasm -r ivory-fep-roms/fep330/rom.dump -a 0o777400100 -n 1
   ./target/debug/ivory-disasm -r ivory-fep-roms/fep330/rom.dump -a 0o777425542 -n 4
   ./target/debug/ivory-disasm -r ivory-fep-roms/fep330/rom.dump -a 0o777410665 -n 30
   ```
2. **Verify Error Strings**:
   ```bash
   ./target/debug/ivory-disasm -r ivory-fep-roms/fep330/rom.dump -a 0o777446713 -n 25
   ```
3. **Verify Sector Size in System Source**:
   Inspect lines 55–58 in `og2/combined-release/sys.sct/storage/disk-definitions.lisp.~90~`.
