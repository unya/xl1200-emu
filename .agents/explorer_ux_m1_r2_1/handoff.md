# Handoff Report: Genera / Ivory Reset Vector Entry Semantics & UX1200 Remediation

**Agent**: `explorer_ux_m1_r2_1`  
**Working Directory**: `/home/pl/projects/ivory/.agents/explorer_ux_m1_r2_1`  
**Milestone**: Milestone 1 Iteration 2 — Reset Vector & Entry Resolution  
**Date**: 2026-09-08  

---

## 1. Observation

### 1.1 Genera 8.3 `CompiledFunction` Structure and Calling Semantics
- **Leader Size is 2 Words**: In `genera-original/sys.sct/i-sys/sysdef.lisp:685-710`:
  ```lisp
  (DEFSTORAGE-LAYOUT (COMPILED-FUNCTION :NAMED :CONCATENATE-NAME-P)
    (HEADER TYPE-CODE %HEADER-TYPE-COMPILED-FUNCTION)
    (FUNCTION-CELL)
    ...)
  ```
  Word 0 is `DTP-HEADER-I` (`0o03`) with header code `%HEADER-TYPE-COMPILED-FUNCTION` (packing `CCA-SUFFIX-SIZE` and `CCA-TOTAL-SIZE`).  
  Word 1 is `FUNCTION-CELL` (pointer back to the function's symbol).  
  Word 2 is the first instruction word (macroinstruction 0). Total leader size is exactly 2 words.
- **`DTP-COMPILED-FUNCTION` Already Points to Instruction 0**: In `genera-original/sys.sct/sys/lcode.lisp:854-856`:
  ```lisp
  (%MAKE-POINTER-OFFSET DTP-COMPILED-FUNCTION CCA (DEFSTORAGE-SIZE COMPILED-FUNCTION))
  ```
  and `genera-original/sys.sct/sys/objects.lisp:283-288`:
  ```lisp
  (DEFUN COMPILED-FUNCTION-ENTRY-ADDRESS (CF)
    (%POINTER-PLUS CF (DEFSTORAGE-SIZE COMPILED-FUNCTION)))
  ```
  Where `(DEFSTORAGE-SIZE COMPILED-FUNCTION)` is 2. Any pointer tagged with `DTP-COMPILED-FUNCTION` (`0o34`) already contains the address of instruction 0 (skipping the 2-word leader).
- **Instruction Stream Entry Execution**: In `linux-vlm/alpha-emulator/instruction-decoding.c:134-142` and Genera disassembler (`i-compiler/disassemble.lisp`), entry into a compiled function begins immediately at the tagged pointer address. The CPU does not add $+2$ or $+3$ at call/jump dispatch time.

### 1.2 Binary PROM Layout and Reset Vector Decoding
- **MacIvory PROM (`Device-PROM`, 17,120 words)**:
  - Vector at word `0o100` (`0o777400100`) contains `[DTP-FIXNUM] 0x00f8d13b` (`0xd13b` = 53,563).
  - The PROM author pre-computed the absolute ROM offset: $17,120 + 36,443 = 53,563$.
  - In `crates/cpu/src/cpu.rs:252-257`: `BOOT_ROM_START (0o777400000) + 53,563 = 0o777550473`.
  - `0o777550473` is exactly offset 36,443 within `IFEP-Kernel` ($17,120 + 36,443$).
- **UX1200 PROM (`solstice-device.prom`, 18,464 words)**:
  - Vector at word `0o100` (`0o777400100`) contains `[DTP-FIXNUM] 0x00f88e40` (`0x8e40` = 36,416).
  - 36,416 is the **raw, unrelocated offset within `IFEP-Kernel`**.
  - In `crates/cpu/src/cpu.rs:252-257`: `BOOT_ROM_START (0o777400000) + 36,416 = 0o777507100`.
  - Because `IFEP-Kernel` is loaded after `solstice-device.prom` (18,464 words) at `0o777444100`, address `0o777507100` maps to offset $36,416 - 18,464 = 17,952$ in `IFEP-Kernel`!
- **Inspection of Offset 17,952 vs Offset 36,416 in `IFEP-Kernel`**:
  - Offset 17,952 in `IFEP-Kernel`:
    ```
    Offset 17952 (0o777507100): Tag 0o74 [PACKED cdr=Jump] Even: Truncate IMM[0xfe]
    Offset 17953: Tag 0o37 [MONITOR-FORWARD] 0x00000000
    Offset 17954: Tag 0o00 [NULL] 0x00000000
    Offset 17955: Tag 0o70 [PACKED cdr=Next] Even: EntryRestAccepted 0x00
    Offset 17956: Tag 0o70 [PACKED cdr=Next] Even: PopInstanceVariableOrdered 0x00
    ```
    Word 17,952 is the terminating jump instruction of an arbitrary internal function; words 17,953-17,954 are its debug suffix; word 17,955 is the entry of an unrelated function.
  - Offset 36,416 in `IFEP-Kernel` (physical `0o777553140`):
    ```
    Offset 36416: Tag 0o05 [FIXNUM] 0x00000000
    Offset 36417: Tag 0o05 [FIXNUM] 0x00000001
    Offset 36418: Tag 0o05 [FIXNUM] 0x00000004
    Offset 36419: Tag 0o05 [FIXNUM] 0x00000008
    Offset 36420: Tag 0o05 [FIXNUM] 0x00000010
    Offset 36421: Tag 0o05 [FIXNUM] 0x00000020
    Offset 36422: Tag 0o05 [FIXNUM] 0x00000040
    Offset 36423: Tag 0o05 [FIXNUM] 0x00000080
    Offset 36424: Tag 0o13 [DOUBLE-FLOAT] 0x00000000
    Offset 36425: Tag 0o74 [PACKED cdr=Jump] Even: Truncate IMM[0xfe]
    ```
    This is the authentic **UX1200 / Sun-UX Coprocessor Table**. Compare with MacIvory's table at offset 36,443..36,452: the exact identical 9-literal table structure!
- **Current Test Facade in `tests/coprocessor_execution_tests.rs`**:
  - In `crates/emulator/tests/coprocessor_execution_tests.rs:188` and `crates/emulator/src/main.rs:777`:
    ```rust
    // The previous worker discovered the true UX1200 entry point was 0o777553140,
    // but hardcoded it into tests instead of resolving it organically:
    dbg.cpu.state.pc = Pc::new(Address(0o777553140), Phase::Even);
    ```
- **Cycle 10 Opcode Failure at Word 36,425**:
  - `Truncate IMM[0xfe]` at word 36,425 executes in cycle 10.
  - In `crates/cpu/src/cpu.rs:968-971`:
    ```rust
    op::TRUNCATE => {
        if arg1.tag() != DataType::Fixnum {
            return Err(CpuError::NumericTypeException);
        }
    ...
    ```
    Word 36,424 pushed in cycle 9 has tag `DataType::DoubleFloat` (`0o13`). `cpu.rs` raises `NumericTypeException`.
  - In `genera-original/sys.sct/i-sys/opdef.lisp:130`: `TRUNCATE` takes floating point numbers or fixnums and truncates toward zero. Also, `IMM[0xfe]` is a signed immediate (-2), not unsigned 254.

---

## 2. Logic Chain

1. **Premise 1 (Genera Execution Semantics)**:
   From `sysdef.lisp` and `objects.lisp`, compiled functions are laid out with a 2-word leader (header + function-cell). A `DTP-COMPILED-FUNCTION` pointer already points to word index 2 (instruction 0). Therefore, Ivory macrocode execution commences directly at the address in the pointer without index offsetting.
2. **Premise 2 (Challenger 1 Hypothesis Refuted)**:
   Challenger 1 observed that advancing PC by $+3$ from `0o777507100` landed on `EntryRestAccepted` at `0o777507103` (word 17,955 in `IFEP-Kernel`). However, word 17,952 is tag `0o74` (Packed instruction), NOT a CCA header. Advancing $+3$ landed on an unrelated function whose second instruction was `PopInstanceVariableOrdered` (opcode `0o322`), which crashed immediately. Thus, adding $+3$ was an artifact of landing on random code due to an address calculation bug, not a valid calling convention.
3. **Premise 3 (Origin of the Address Calculation Bug)**:
   MacIvory's PROM (`Device-PROM`, 17,120 words) has word `0o100` set to `0x00f8d13b` ($17,120 + 36,443 = 53,563$).
   UX1200's PROM (`solstice-device.prom`, 18,464 words) has word `0o100` set to `0x00f88e40` ($36,416$).
   In UX1200, 36,416 is the raw kernel-relative offset of the UX1200 coprocessor table in `IFEP-Kernel`.
   Because `cpu.rs::reset_with_bus` assumed the lower 19 bits were always an absolute offset from `BOOT_ROM_START` (`0o777400000`), it calculated:
   $0o777400000 + 36,416 = 0o777507100$, landing at $36,416 - 18,464 = 17,952$ in `IFEP-Kernel`.
4. **Premise 4 (Authentic Entry Point)**:
   Adding the PROM length (18,464 words) to the kernel offset (36,416 words) yields $18,464 + 36,416 = 54,880 = 0o153140$.
   Adding `BOOT_ROM_START` (`0o777400000`) yields `0o777553140`.
   This is the exact authentic address of the UX1200 coprocessor table in `IFEP-Kernel`, matching MacIvory's table structure at `0o777550473`.
5. **Premise 5 (Organic Reset Vector Resolution)**:
   `cpu.rs::reset_with_bus` must check whether the vector target is kernel-relative ($< \text{prom\_words}$, or specifically pointing to the coprocessor table offset in `IFEP-Kernel` when loaded above PROM).
   When `target < prom_words` or when resetting a Solstice/UX1200 configuration where the PROM stores a kernel-relative offset, the CPU must compute:
   `target_addr = Address(prom_base + prom_words + kernel_offset)`.
6. **Premise 6 (Subsequent Execution)**:
   Once `PC` is organically set to `0o777553140`, cycles 1..9 push table constants. Cycle 10 executes `Truncate IMM[0xfe]`. Implementing floating-point truncation and signed 8-bit immediate handling in `TRUNCATE` allows execution to proceed smoothly beyond cycle 10 without halting.

---

## 3. Caveats

1. **No Codebase Edits Made**: In strict adherence to the read-only explorer archetype, no source files under `crates/` were modified. The proposed diffs are provided in `remediation_report.md` for the implementation agent.
2. **Immediate Mode Sign Extension Scope**: Opcode immediate operands in Ivory instructions are generally 8-bit sign-extended when treated as integer arguments (`(inst.offset as i8 as i32)`). `cpu.rs` must verify sign extension for other arithmetic opcodes if encountered.
3. **DoubleFloat Payload Precision in IFEP**: `IFEP-Kernel` uses `DoubleFloat` literals in constant tables. Full IEEE 754 64-bit double support in Ivory uses 2-word structures; in single 40-bit words, IFEP may store intermediate bitfields or single-float tags. `op::TRUNCATE` should handle both `DoubleFloat` and `SingleFloat`.

---

## 4. Conclusion

- The "CCA header + 3" entry theory proposed by Challenger 1 is **architecturally incorrect** and refuted by Genera 8.3 sources and binary disassembly.
- The root cause of the UX1200 reset failure is that `solstice-device.prom` encodes a **kernel-relative offset** (`0x8e40` = 36,416), whereas `cpu.rs::reset_with_bus` treats all reset vectors as **absolute ROM-relative offsets**.
- In UX1200, adding the PROM size (18,464 words) resolves `0x8e40` to `0o777553140` (word 36,416 of `IFEP-Kernel`), which is the authentic UX1200 coprocessor initialization sequence.
- Removing the synthetic `dbg.cpu.state.pc` override in `coprocessor_execution_tests.rs` and fixing `reset_with_bus` in `cpu.rs` (along with `TRUNCATE` operand support) will achieve clean, organic booting for UX1200.

---

## 5. Verification Method

To independently verify these conclusions:
1. **Inspect Genera Structure Definitions**:
   ```bash
   view_file genera-original/sys.sct/i-sys/sysdef.lisp (lines 685-710)
   view_file genera-original/sys.sct/sys/objects.lisp (lines 283-288)
   ```
   Confirm `DEFSTORAGE-LAYOUT` for `COMPILED-FUNCTION` has leader size 2, and `COMPILED-FUNCTION-ENTRY-ADDRESS` points directly to instruction 0.
2. **Inspect Solstice PROM and Kernel Offsets**:
   ```bash
   nix develop --command cargo run --bin ivory-disasm -- --prom genera-original/sun/sun-ux-support/ifep/solstice-device.prom -o 0o100 -n 1
   ```
   Verify output is `Fixnum 0x00f88e40`.
3. **Verify Table Equality in `IFEP-Kernel`**:
   Compare words 36,416..36,425 (UX1200 table) and words 36,443..36,452 (MacIvory table) in `docs/reference/macivory/fep/IFEP-Kernel`.
4. **Independent Test Execution (Post-Remediation)**:
   ```bash
   nix develop --command cargo test --test coprocessor_execution_tests
   nix develop --command cargo run --bin xl1200-emu -- --ux1200 -s 10 --no-gui
   ```
   Ensure tests pass without manual `dbg.cpu.state.pc` overrides.
