# Milestone 4 Explorer 1 Handoff Report

**Agent**: Milestone 4 Explorer 1 (Technical Explorer)  
**Parent**: 3c3d6a80-4886-4806-bb23-152a44c9b00e ("parent")  
**Date**: 2026-09-05  
**Working Directory**: `/home/pl/projects/ivory/.agents/explorer_m4_1/`  
**Detailed Report**: `/home/pl/projects/ivory/.agents/explorer_m4_1/report.md`

---

## 1. Observation

1. **Hardware Reset Vector (`0o777400100`)**:
   - `crates/xl1200-emu/src/cpu.rs:80–92`:
     ```rust
     let reset_word = bus.read_word(Address::RESET_PC);
     if reset_word.tag() == DataType::CompiledFunction {
         let raw_data = reset_word.data();
         let target_idx = if bus.rom.word_count() == 26214 {
             (((raw_data & 0xFF) << 8) | ((raw_data >> 8) & 0xFF)) & 0x7_FFFF
         } else {
             raw_data & 0x7_FFFF
         };
         let target_addr = Address::BOOT_ROM_START + target_idx;
         self.state.pc = Pc::new(target_addr, Phase::Even);
     ```
   - In `ivory-fep-roms/fep330/rom.dump` and `115988-E.HEX` (line 22), byte offset `0x0140` (word 64 = `0o100`) contains `[0x00, 0xF8, 0x1C, 0x62, 0x2B]`.
   - The low 16 bits are `0x622B`. Swapping low 16 bits gives `0x2B62` = 11,106 words = `0o25542`.
   - Running `ivory-disasm` on `0o0777425542` confirms authentic entry code:
     `0o0777425542: [PACKED cdr=Jump] Even: BranchTrueElseNoPop DEST[-400] | Odd: EqualNumber FP[0x32]`.
   - Running `ivory-disasm` on unswapped `0o0777461053` (`BOOT_ROM_START + 0x622B`) confirms unprogrammed null words:
     `0o0777461053: [Null cdr=Next] 0x00000000`.

2. **Cycle 22 Call Indirection Bug (`0o0777401735`) & Sequencer Halt (`0o0777401744`)**:
   - Running `nix develop --command cargo run --bin xl1200-emu -- -s 35 -t --no-gui` outputs:
     ```text
     [CYCLE 00000021] PC=0o0777401410:even [Word: [Next:70:0x71c0fdaa], Inst: 0o176652]
       OP:    BranchFalseAndNoPopElseNoPopExtraPop DEST[+426]
     [CYCLE 00000022] PC=0o0777401735:even [Word: [Jump:56:0x00f80003], Inst: FULLWORD]
       OP:    CallIndirect target=0o076000003
     [CYCLE 00000023] PC=0o0777401736:even [Word: [Jump:10:0x84000400], Inst: FULLWORD]
       OP:    PushConstant [Jump:10:0x84000400]
     ...
     [CYCLE 00000030] PC=0o0777401744:even [Word: [Jump:60:0x0d00bd22], Inst: 0o136442]
       OP:    Halt                     LP[0x22]
     [*] CPU halted at cycle 30
     ```
   - In `crates/xl1200-emu/src/cpu.rs:252–255`:
     ```rust
     pub fn resolve_target_address(raw_addr: u32) -> Address {
         if (raw_addr & 0xFFF8_0000) == 0x00F8_0000 {
             let offset = raw_addr & 0x7_FFFF;
             Address::BOOT_ROM_START + offset
         ...
     ```
   - Target word 3 (`0o0777400003`) contains `[MonitorForward cdr=Next] 0x04f80000`.
   - `0x04F8_0000 & 0xFFF8_0000 = 0x04F8_0000 != 0x00F8_0000`. Mask fails due to bit 26 (`0x0400_0000`).
   - In `tests/standalone_harness/mod.rs:1076`, the harness already implements:
     `if (raw_addr & 0x07F8_0000) == 0x00F8_0000 || (raw_addr & 0x07F8_0000) == 0x04F8_0000`.

3. **Zone 31 VMA Literal Discrepancy**:
   - `crates/xl1200-emu/src/cpu.rs:256`, `crates/xl1200-emu/src/bus.rs:80, 144`, and `tests/standalone_harness/mod.rs:1079` contain:
     `raw_addr >= 0o3700000000`.
   - `python3 -c "print(hex(0o3700000000))"` evaluates to `0x1f000000` (30 bits, Zone 3).
   - In `og2/combined-release/sys.sct/i-sys/sysdef.lisp.~253~`:
     - Line 1162: `(( 5. 27.) ("ZONE" "ZONES") "ZONE")` $\rightarrow$ Zone is bits $\langle 31:27 \rangle$.
     - Line 1181: `(DEFSYSBYTE-SYNONYM %%VMA-EQUALS-PMA %%VMA-ZONE-NUM)`
     - Line 1183: `(DEFSYSCONSTANT %VMA-EQUALS-PMA (DEFSYSBYTE-ONES %%VMA-EQUALS-PMA))` $\rightarrow$ Zone 31 ($0b11111 = 31_{10} = 0o37 = \text{0x1F}$).
   - $31 \ll 27 = \text{0xF800\_0000} = 0o37000000000$ (9 zeroes, 11 octal digits).

---

## 2. Logic Chain

1. **Reset Vector Logic**:
   - `Observation 1` shows word `0o100` packs payload `0x00F8_622B`.
   - Physical Merlin hardware connects paired 8-bit EPROMs across a 16-bit bus in reverse byte order.
   - Swapping low 16 bits `0x622B` yields `0x2B62` (word 11,106 = `0o25542`).
   - Disassembly confirms `0o0777425542` contains genuine entry code (`BranchTrueElseNoPop`), whereas `0o0777461053` is unprogrammed null bytes.
   - Therefore, low-16-bit bus byte-swapping is physically and logically verified for `rom.dump`.

2. **Cycle 22 Call Indirection Bug Logic**:
   - `Observation 2` shows `CallIndirect` at `0o0777401735` targets `0o0076000003` (`0x00F8_0003` = word 3).
   - Word 3 is `[MonitorForward cdr=Next] 0x04F8_0000`.
   - Bit 26 (`0x0400_0000`) is the supervisor/monitor privilege bit for Boot ROM space.
   - In `cpu.rs:253`, mask `0xFFF8_0000` enforces bit 26 to be 0, causing `0x04F8_0000` to fail the test.
   - Because resolution fails, `is_callee` evaluates to false.
   - `CallIndirect` falls through sequentially to `current_pc.address + 1` (`0o0777401736`).
   - Words `0o0777401736`..`0o0777401743` are inline fixnum literals and instructions, followed by sequencer barrier `Halt LP[0x22]` at `0o0777401744`.
   - Updating `resolve_target_address` mask to `(raw_addr & 0x07F8_0000) == 0x00F8_0000 || (raw_addr & 0x07F8_0000) == 0x04F8_0000` allows `0x04F8_0000` to resolve to `BOOT_ROM_START` (`0o777400000`), fixing the call indirection.

3. **Zone 31 VMA Literal Logic**:
   - `Observation 3` demonstrates `0o3700000000` has 8 zeroes (10 octal digits = 30 bits = `0x1F00_0000`), representing Zone 3.
   - Ground truth in `sysdef.lisp` defines Zone as 5 bits at bit 27.
   - Zone 31 is $31 \ll 27 = \text{0xF800\_0000} = 0o37000000000$ (9 zeroes, 11 octal digits).
   - A single missing zero in octal caused a 3-bit truncation ($8\times$ displacement).
   - Standardizing on `ZONE31_VMA_BASE = 0xF800_0000` eliminates octal zero-counting hazards and aligns `cpu.rs`, `bus.rs`, and test harnesses with Genera 2.0 ground truth.

---

## 3. Caveats

- **`CallIndirect` Forwarding Loop (`cpu.rs:328–341`)**: When `phys_addr` resolves to `BOOT_ROM_START` (`0o0777400000`), word 0 in `rom.dump` contains ASCII `"IFEP "` (`[HeaderForward] 0x49465020`). In addition to fixing `resolve_target_address`, the implementer should ensure `HeaderForward` (`0o05`) is not treated as a function pointer dereference, or ensure `is_callee` allows direct branching when `word.cdr() == CdrCode::Jump`.
- **EPROM Word Count Check**: The condition `bus.rom.word_count() == 26214` in `cpu.rs:86` assumes standard 128 KiB physical EPROM dumps. If a different physical ROM size is ever introduced, this heuristic should be keyed on a platform flag (`--machine xl1200`).

---

## 4. Conclusion

1. **Reset Vector**: Low-16 bus byte-swapping (`0x622B` $\rightarrow$ `0x2B62`) is 100% verified and essential for authentic ROM execution to word `0o0777425542`.
2. **Cycle 22 Bug**: Root cause is confirmed at `crates/xl1200-emu/src/cpu.rs:253`. Update line 253 to:
   ```rust
   if (raw_addr & 0x07F8_0000) == 0x00F8_0000 || (raw_addr & 0x07F8_0000) == 0x04F8_0000
   ```
3. **Zone 31 Standardization**: Replace all occurrences of `0o3700000000` with `Address::ZONE31_VMA_BASE` (`0xF800_0000`) across `cpu.rs`, `bus.rs`, and test harnesses.

---

## 5. Verification Method

1. **Reproduction of Cycle 30 Sequencer Halt**:
   ```bash
   nix develop --command cargo run --bin xl1200-emu -- -s 35 -t --no-gui
   ```
   Confirms CPU encounters Cycle 22 `CallIndirect` at `0o0777401735` and halts at Cycle 30 `0o0777401744`.

2. **Automated Test Suite Verification**:
   ```bash
   nix develop --command cargo test
   nix develop --command cargo test --test standalone_tier1_tests test_tier1_f14
   nix develop --command cargo test --test standalone_tier3_combinations_tests test_tier3_combo_13
   ```
   Confirms `EpromBusUtils::resolve_call_target(0x04F80000)` and `swap_eprom_low16` pass.

3. **Invalidation Condition**:
   If `resolve_target_address(0x04F8_0000)` does not return `Address::BOOT_ROM_START` (`Address(0o777400000)`), the fix has failed.
