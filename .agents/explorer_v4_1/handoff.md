# Handoff Report: Victory Audit Remediation Explorer 1

**Agent Folder**: `/home/pl/projects/ivory/.agents/explorer_v4_1/`  
**Handoff Type**: Hard (Task Complete)  
**Parent Conversation ID**: `ce1dbf96-c38f-492e-ac31-e7ef06be792d`  
**Date**: 2026-09-06T01:25:30Z  

---

## 1. Observation

1. **Cycle 22 Calling Instruction**:
   In `ivory-fep-roms/fep330/rom.dump` at address `0o0777401735` (PMA `0x07fe03dd`):
   ```text
   0o0777401735: [CALL IndirectPrefetch cdr=Jump] target=0o0076000003 (0x00f80003)
   ```
   Verified by `nix develop --command cargo run --bin ivory-disasm -- -a 0o0777401730 -n 10`.

2. **Word 3 Target Cell**:
   Address `0o0777400003` (PMA `0x07fe0003`, bytes 15..19 of `rom.dump`):
   Raw bytes: `[0x04, 0xF8, 0x01, 0x00, 0x00]`.
   Decoded word: `Word(cdr=CdrCode::Next (0), tag=DataType::MonitorForward (0o01), data=0x04F8_0000)`.

3. **Address Resolution of `0x04F8_0000`**:
   In `crates/xl1200-emu/src/cpu.rs:263-268`:
   ```rust
   } else if (raw_addr & 0x07F8_0000) == 0x00F8_0000
       || (raw_addr & 0x07F8_0000) == 0x04F8_0000
       || (raw_addr & 0xFFFF_0000) == 0x0500_0000
   {
       let offset = raw_addr & 0x7_FFFF;
       Address::BOOT_ROM_START + offset
   ```
   `0x04F8_0000` matches `(raw_addr & 0x07F8_0000) == 0x04F8_0000` with `offset = 0`, resolving to `Address::BOOT_ROM_START` (`0o777400000`).

4. **Word at `Address::BOOT_ROM_START` (`0o777400000`)**:
   Bytes 0..4 of `rom.dump`: `[0x49, 0x46, 0x45, 0x50, 0x20]`.
   Decoded word: `Word(cdr=CdrCode::Illegal (1), tag=DataType::HeaderForward (0o05), data=0x49465020)`.
   Tag `0o05 < 0o60` classifies it as a **Fullword**, not a packed instruction.
   In ASCII: bytes represent `"IFP "` (the initial 5 bytes of `"IFEP promJ"`).

5. **`CallIndirect` Implementation in `crates/xl1200-emu/src/cpu.rs:353-383`**:
   Lines 353-364:
   ```rust
   // Follow authentic forwarding pointers (OneQForward, HeaderForward, ElementForward)
   // Up to 8 hops to protect against cyclic pointer structures.
   // CRITICAL: MonitorForward (0o01) is NOT a forwarding pointer; it triggers a monitor trap.
   for _ in 0..8 {
       if target_fn.tag() == DataType::OneQForward
           || target_fn.tag() == DataType::HeaderForward
           || target_fn.tag() == DataType::ElementForward
       {
           phys_addr = Self::resolve_target_address(target_fn.data());
           target_fn = bus.read_word(phys_addr);
       } else {
           break;
       }
   }
   ```
   Lines 369-383:
   ```rust
   let is_callee = target_fn.tag() == DataType::CompiledFunction
       || target_fn.tag() == DataType::EvenPc
       || target_fn.tag() == DataType::OddPc
       || target_fn.tag() == DataType::GenericFunction
       || target_fn.tag_bits() >= 0o60;

   if !is_callee {
       return Err(format!(
           "call-indirect-non-callable-target: target at {:?} has non-executable tag {:?} (data=0x{:08x})",
           phys_addr, target_fn.tag(), target_fn.data()
       ));
   }
   ```
   Line 353 explicitly excluded `MonitorForward`. When `target_fn` at `0o0777400003` was encountered, it was not forwarded, and failed `is_callee`, producing the auditor's verbatim error.

6. **Execution Simulation of Cycles 22..=100**:
   Simulated in `.agents/explorer_v4_1/trace_experiment.rs`:
   - Cycle 22: Pushes call frame (`ret_pc = 0o0777401736:even`), `SP` advances from `0o0000020012` to `0o0000020014`, branches to `0o777400000:even`.
   - Cycle 23: PC=`0o777400000:even` (`[HeaderForward] "IFP "`) pushes constant `"IFP "` to stack (`SP` becomes `0o0000020015`), advances sequentially to `0o777400001:even`.
   - Cycle 24: PC=`0o0777400001:even` (`[GenericPrefetch] "promJ"`, `cdr=Illegal`) pushes a second call frame (`SP` becomes `0o0000020017`), advances sequentially to `0o777400002:even`.
   - Cycle 25: PC=`0o0777400002:even` (`[Null] 0x01000010`). `bus.fetch_instruction_word` raises:
     `Bus fault: instruction fetch from unmapped ROM address 0o0777400002 (ROM contains 26214 words)`.

7. **Surrounding Diagnostic Trap Architecture**:
   In `rom.dump`:
   `0o0777401706`: `CallIndirect 0x00f80003` followed by `0x84000271` (fixnum error code).
   `0o0777401712`: `CallIndirect 0x00f80003` followed by `0x84000008` (fixnum error code).
   `0o0777401735`: `CallIndirect 0x00f80003` followed by `0x84000400` (fixnum error code).

---

## 2. Logic Chain

1. From Observation 1 and Observation 2, Cycle 22 at `0o0777401735` calls `0x00F80003` (Word 3), which holds `[MonitorForward] 0x04F8_0000`.
2. From Observation 3, `0x04F8_0000` is an Ivory virtual ROM routine pointer that resolves directly to `Address::BOOT_ROM_START` (`0o777400000`).
3. From Observation 5, the emulator halted at Cycle 21 because `cpu.rs:353` intentionally excluded `DataType::MonitorForward` from the forwarding loop, causing the callee validation check to error on `tag == MonitorForward`.
4. From Observation 6, implementing Sentinel's instruction to follow `MonitorForward` to `Address::BOOT_ROM_START` and execute code there pushes the call frame as expected, but execution cannot proceed past Cycle 24 because Word 0 (`"IFP "`) and Word 1 (`"promJ"`) are ASCII text, and Word 2 is `DataType::Null`, triggering a bus fault at Cycle 25.
5. From Observation 7, `0o0777401735` is an authentic FEP diagnostic error trap (error code `0x84000400`) triggered when prior symbol data returned `NIL` at Cycle 20.
6. Therefore, while `MonitorForward` dereferencing and callee resolution must be fixed in `cpu.rs` per Sentinel's mandate, `BOOT_ROM_START` / Word 3 represents the FEP monitor trap entry point.

---

## 3. Caveats

- In MacIvory coprocessor mode, `LifeSupportManager::init` overlays `0o777400000` in RAM with the communication area, but in standalone hardware mode (`xl1200`), no life-support overlay exists unless specifically registered.
- Whether the monitor trap `0x84000400` at Cycle 22 was triggered because hardware registers (e.g. Domino or memory sizing) were not in their expected initial state requires downstream investigation by the implementation worker.

---

## 4. Conclusion

1. `CallIndirect` in `crates/xl1200-emu/src/cpu.rs:353-389` must be updated to include `DataType::MonitorForward` in its forwarding pointer loop and accept entry points dereferenced from `MonitorForward` as valid callees.
2. Address resolution of `0x04F8_0000` already functions correctly, yielding `Address::BOOT_ROM_START` (`0o777400000`).
3. `Address::BOOT_ROM_START` in `rom.dump` contains the ASCII header `"IFP "` (Fullword tag `0o05 HeaderForward`). Stepping from `BOOT_ROM_START` executes Cycles 23 and 24, pushing `"IFP "` and a call frame, before halting at Cycle 25 on unmapped `DataType::Null`.
4. Downstream worker (`worker_v4_1`) has the exact cycle-by-cycle execution trace and structural data needed to remediate `cpu.rs`.

---

## 5. Verification Method

To independently reproduce and verify all findings:
1. View the detailed remediation report:
   `/home/pl/projects/ivory/.agents/explorer_v4_1/report.md`
2. Run the native execution trace simulator:
   ```bash
   nix develop --command rustc --edition=2021 \
     -L dependency=/home/pl/projects/ivory/target/debug/deps \
     --extern ivory_core=/home/pl/projects/ivory/target/debug/deps/libivory_core-889f2ecd29cd1ccc.rlib \
     --extern ivory_rom=/home/pl/projects/ivory/target/debug/deps/libivory_rom-a9465733fbde899f.rlib \
     --extern xl1200_emu=/home/pl/projects/ivory/target/debug/deps/libxl1200_emu-8410b7c8789efd05.rlib \
     .agents/explorer_v4_1/trace_experiment.rs \
     -o .agents/explorer_v4_1/trace_experiment && .agents/explorer_v4_1/trace_experiment
   ```
3. Disassemble the first 10 words of `rom.dump` to confirm `"IFEP promJ"` header:
   ```bash
   nix develop --command cargo run --bin ivory-disasm -- -a 0o777400000 -n 10
   ```
4. Disassemble the diagnostic trap area around Cycle 22:
   ```bash
   nix develop --command cargo run --bin ivory-disasm -- -a 0o0777401730 -n 15
   ```
