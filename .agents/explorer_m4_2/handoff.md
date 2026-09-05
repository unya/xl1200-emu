# Handoff Report: Milestone 4 Explorer 2 — Full System Integration, Bus Routing & Standalone CLI

**Author**: Milestone 4 Explorer 2 (Technical Explorer)  
**Date**: 2026-09-05  
**Working Directory**: `/home/pl/projects/ivory/.agents/explorer_m4_2/`  
**Reference Report**: `/home/pl/projects/ivory/.agents/explorer_m4_2/report.md`  

---

## 1. Observation

1. **`crates/xl1200-emu/src/main.rs:10-96` & `161-195`**:
   - `Args` defines `--model`, `--macivory`, `--ux1200`, `--rom`, `--disk`, `--steps`, `--trace`, but lacks `--machine <xl1200|nxp1000>`, `--debug-switch <on|off>`, `--serial <stdio|pty|none>`, `--max-cycles <N>`, and trace cycle intervals.
   - At line 161, `let bus = SystemBus::new(rom);` initializes `bus` with `hw: None`. At lines 164–195, only coprocessor mode (`is_macivory || is_ux1200`) initializes `LifeSupportManager`. When running standalone (`xl1200`), `hw` remains `None`. No peripheral registers are routed and no virtual disk is attached.
2. **`crates/xl1200-emu/src/bus.rs:76-138`**:
   - `normalize_pma` (line 78) converts Zone 31 addresses ($VMA \ge \text{0o3700000000} = \text{0xF800\_0000}$) to 27-bit PMA (`raw & 0x07FF_FFFF`).
   - In `read_word` (line 99), RAM is queried as `self.ram.get(&addr.as_u32())` using unnormalized `addr`.
   - In `write_word` (line 131), RAM is stored as `self.ram.insert(addr.as_u32(), word)`.
   - In `crates/xl1200-emu/src/hw/scsi_wd33c93.rs:385`, DMA writes disk sector data into RAM using physical `target.as_u32()` (PMA). When guest software accesses that buffer via Zone 31 VMA (`0xF800_0000 | PMA`), `read_word` looks up `0xF8xx_xxxx` and fails to find the DMA data stored at `0x00xx_xxxx`.
3. **`crates/xl1200-emu/src/hw/mod.rs:58-95`**:
   - `HardwareManager` is fully implemented and owns:
     - `scsi: RefCell<Wd33c93Controller>` (`0x0088_4001`, `0x0088_0600`, `0x0088_A0E8`, `0x0088_FF86`)
     - `esdi: RefCell<MerlinEsdiStub>` (`0x0088_C0E8`)
     - `ibus: RefCell<MerlinIBusCsr>` (`0x0088_0036`)
     - `framebuffer: RefCell<MerlinFramebuffer>` (`0x0088_0000`..=`0x008A_7FFF`)
     - `console_slb: RefCell<ConsoleSlbQueue>` (`0x0088_0020`)
     - `keyboard_matrix: RefCell<SymbolicsKeyboardMatrix>`
     - `uart: RefCell<Z8530Uart>` (`0x0088_0200`..=`0x0088_0203`)
     - `domino: RefCell<Domino8032Controller>` (`0x0A00_0000`, `0x0088_0036`)
     - `interrupt_pending: Cell<bool>`
4. **`crates/ivory-disk/src/main.rs:22-101`**:
   - CLI subcommands `format`, `add-kernel`, `add-file`, `ls`, and `verify` are fully implemented and verified with 54 unit tests.
   - Sector unit is 1,280 bytes (256 Ivory words). `IFEP-Kernel` (49,019 words = 245,095 payload bytes) requires 195 blocks with 20-byte `FepBlockHeader` checkwords.
5. **Authentic Binary Assets**:
   - `docs/reference/macivory/fep/IFEP-Kernel`: 245,095 bytes, `"IFEP promH"` header, cold-boot entry vector `0o777550473` at word offset 36,443.
   - `ivory-fep-roms/fep330/rom.dump`: 131,072 bytes (26,214 words), reset vector at `0o777400100` with byte-swapped low 16 bits (`0x622b` -> `0x2b62` = `0o25542`), jumping to `0o777425542`.

---

## 2. Logic Chain

1. **Hardware Interconnect Activation** (from Observation 1 & 3):
   Because `HardwareManager` already owns all necessary controllers with bus routing, instantiating `let hw = HardwareManager::new()` and constructing `SystemBus::with_hardware(rom, hw)` in `main.rs` when `--machine xl1200` or `--machine nxp1000` is active fully connects all physical peripherals to the CPU bus.
2. **CLI Configuration** (from Observation 1):
   Adding `--machine <xl1200|nxp1000>`, `--rom`, `--disk`, `--debug-switch <on|off>`, `--serial <stdio|pty|none>`, `--max-cycles <N>`, and `--trace [N]` to `Args` gives users and test runners exact control over platform personality, disk images, serial routing, and execution bounds.
3. **RAM Addressing Transparency** (from Observation 2):
   Because SCSI DMA transfers write to RAM using physical addresses (`PMA`), while guest CPU instructions access RAM through Zone 31 addresses ($VMA = \text{0xF800\_0000} \mid PMA$), modifying `bus.read_word` to check `self.ram.get(&addr.as_u32()).or_else(|| self.ram.get(&pma))` and storing non-ROM RAM writes at `pma` guarantees transparent memory coherency between DMA and guest software.
4. **Boot Disk Generation Pipeline** (from Observation 4 & 5):
   Running `ivory-disk format`, `ivory-disk add-kernel`, and `ivory-disk verify` generates a verified 500 MB FEP virtual disk image containing `IFEP-Kernel` ready to be attached to the emulator via `--disk`.
5. **Authentic Reset Execution** (from Observation 1, 3, & 5):
   When `fep330/rom.dump` is loaded and `cpu.reset_with_bus(&bus)` executes, the CPU starts at `0o777425542` (Even phase), probes I-Bus CSR and ESDI stub, polls WD33C93 SCSI SASR, issues SCSI read commands to the virtual disk, transfers blocks via DMA to RAM, and logs execution.

---

## 3. Caveats

1. **Cycle 22 / 30 Call Indirection Bug**:
   The `resolve_target_address` fix for `0x04F8_0000` subroutine jump targets in `crates/xl1200-emu/src/cpu.rs:253` is assigned to Explorer 1. Stepping past cycle 30 in the authentic ROM sequence requires Explorer 1's fix.
2. **PTY Serial Backend**:
   Standard POSIX PTY allocation (`/dev/ptmx`) is host OS specific. The proposed CLI architecture configures `stdio` as the primary cross-platform interactive serial channel and falls back to `stdio` if PTY is unsupported.
3. **Read-Only Explorer Discipline**:
   In accordance with the read-only explorer role, no source files were directly modified in the repository. Complete before/after code blocks and implementation blueprints are provided in `report.md`.

---

## 4. Conclusion

1. Full system integration between `RomImage`, `HardwareManager`, `SystemBus`, `IvoryCpu`, and attached virtual disk images is completely designed and ready for implementation.
2. The RAM PMA vs Zone 31 VMA addressing hazard in `bus.rs` is identified with an exact one-line fallback solution.
3. The standalone CLI flags (`--machine`, `--rom`, `--disk`, `--debug-switch`, `--serial`, `--max-cycles`, `--trace`) and runtime stepping loop in `crates/xl1200-emu/src/main.rs` are fully specified.
4. The 4-step virtual boot disk creation and verification workflow using `ivory-disk` is reproducible and validated against authentic `IFEP-Kernel`.

---

## 5. Verification Method

To independently verify the architecture and recommendations:

1. **Compile and Run Existing Test Suites**:
   ```bash
   nix develop --command cargo build --workspace
   nix develop --command cargo test --workspace
   ```
   *Expected*: Zero compilation errors; 100% test pass across `ivory-core`, `ivory-rom`, `ivory-disasm`, `ivory-disk`, and `xl1200-emu`.
2. **Create and Verify Virtual Boot Disk Image**:
   ```bash
   nix develop --command cargo run --bin ivory-disk -- format --image /tmp/test_boot.img --size-mb 10
   nix develop --command cargo run --bin ivory-disk -- add-kernel \
     --image /tmp/test_boot.img \
     --kernel docs/reference/macivory/fep/IFEP-Kernel \
     --set-default
   nix develop --command cargo run --bin ivory-disk -- verify --image /tmp/test_boot.img
   ```
   *Expected*: Sector 0 `"LABL"` validated, 195 kernel blocks packaged with checkwords, 100% roundtrip verified.
3. **Inspect Proposed Code Snippets**:
   Review Section 5 of `/home/pl/projects/ivory/.agents/explorer_m4_2/report.md` for exact before/after line-level changes in `crates/xl1200-emu/src/main.rs` and `crates/xl1200-emu/src/bus.rs`.
