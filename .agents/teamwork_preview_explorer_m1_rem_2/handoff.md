# Handoff Report: Remediation Explorer 2 (Milestone 1 Remediation)

## 1. Observation

1. **Reproduction & Command Execution**:
   Running `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 120 -t --no-gui` exits with code 1 and error message:
   ```text
   [CYCLE 00000115] PC=0o0777435552:even [Word: [Jump:56:0x00f80200], Inst: FULLWORD]
     OP:    CallIndirect target=0o076001000
     STATE: SP=0o0000020075 FP=0o0000020000 LP=0o0000020000 TOS=[Illegal:34:0x00f803fc]
   [CYCLE 00000116] PC=0o0777435553:even [Word: [Next:65:0x09c0be4c], Inst: 0o137114]
     OP:    Halt                     SP[-179]
     STATE: SP=0o0000020077 FP=0o0000020000 LP=0o0000020000 TOS=[Next:10:0x00400001]
   Error: CPU is halted
   ```

2. **Crucial Prior Instruction at Cycle 102–103**:
   ```text
   [CYCLE 00000102] PC=0o0777435717:even [Word: [Next:63:0x3c800c00], Inst: 0o6000]
     OP:    Setup1DArray             FP[0x00]
     STATE: SP=0o0000020065 FP=0o0000020000 LP=0o0000020000 TOS=[Next:24:0x00000000]
   [CYCLE 00000103] PC=0o0777435717:odd [Word: [Next:63:0x3c800c00], Inst: 0o147440]
     OP:    BranchTrueExtraPop       DEST[-224]
     STATE: SP=0o0000020066 FP=0o0000020000 LP=0o0000020000 TOS=[Next:10:0x00000000]
   ```

3. **Current Implementation in `crates/xl1200-emu/src/cpu.rs:806–810`**:
   ```rust
   op::SETUP_1D_ARRAY => {
       let arr = self.read_operand(inst, bus);
       let _len = bus.read_word(Address(arr.data()));
       self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, 0));
   }
   ```

4. **Architectural Ground Truth for `SETUP_1D_ARRAY`**:
   In `og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~:220`:
   ```lisp
   (defopcode setup-1d-array 	3 (1 4 (lp fp sp pop signed)))
   (defopcode setup-force-1d-array 4 (1 4 (lp fp sp pop signed)))
   ```
   In `linux-vlm/c-emulator/emulator.c:2501–2517`:
   `leaves 4 values on stack; array, control-word, locative, limit`:
   ```c
   vma = MemoryReadHeader(op2->DATA.u, &header);
   PushConstant(TagType(op2->TAG), vma);
   PushFixnum(SetArrayRegisterEventCount(ps->ArrayEventCount, header.DATA.u));
   PushConstant(TypeLocative, vma + 1);
   PushFixnum(ArrayShortLength(header.DATA.u));
   ```

5. **Disassembly of ROM Region `0o0777435540` to `0o0777435553`**:
   ```text
   0o0777435540: [PACKED cdr=Jump] Even: Add FP[0x12] | Odd: SpareOp357 IMM[0x46]
   0o0777435541: [NIL cdr=Illegal] (0x04f80300)
   0o0777435542: [SYMBOL cdr=Next] 0o0077063400 (0x00fc6700)
   ...
   0o0777435547: [HEADER-I cdr=Next] total_size=59723 suffix_size=256 (0x0400e94b)
   0o0777435550: [COMPILED-FUNCTION cdr=Illegal] entry=0o0076001774 (0x00f803fc)
   0o0777435551: [PACKED cdr=Jump] Even: TypeMember1 FP[0x4d] | Odd: Car IMM[0x40]
   0o0777435552: [CALL IndirectPrefetch cdr=Jump] target=0o0076001000 (0x00f80200)
   0o0777435553: [PACKED cdr=Next] Even: Halt SP[-179] | Odd: Block0Read SP[-143]
   ```

6. **Reset Vector Byte-Swapping Heuristic in `crates/xl1200-emu/src/cpu.rs:74–77`**:
   ```rust
   let reset_word = bus.read_word(Address::RESET_PC);
   if reset_word.tag() == DataType::CompiledFunction {
       let raw_data = reset_word.data();
       // Hardware reset vector in EPROMs has byte-swapped low 16-bit offset
       let target_idx = (((raw_data & 0xFF) << 8) | ((raw_data >> 8) & 0xFF)) & 0x7_FFFF;
       let target_addr = Address::BOOT_ROM_START + target_idx;
       self.state.pc = Pc::new(target_addr, Phase::Even);
   }
   ```
   At `0o0777400100`, `reset_word` in `Device-PROM` has data `0x00f8d13b`. Byte-swapping `0xd13b` yields `0x3bd1` (`0o35721`), setting the initial PC to `0o0777435721`.

---

## 2. Logic Chain

1. **Stack Mismatch & Branch Trigger**:
   - By Observation 3, `SETUP_1D_ARRAY` pushed 1 value (`Fixnum(0)`).
   - By Observation 4, `SETUP_1D_ARRAY` must push 4 values.
   - Pushing 1 value leaves TOS holding `Fixnum(0)` and misaligns SP by 3 words.
   - In Lisp, `Fixnum(0)` is non-NIL, so `BranchTrueExtraPop` at Cycle 103 evaluates to `true` (Observation 2).
   - DEST is `-224` halfwords (-112 words), causing a jump from `0o0777435717` back to `0o0777435537:odd`.

2. **Sequential Fall-Through into Function Metadata**:
   - At Cycle 105, `0o0777435540:even` executes `Add FP[0x12]` with `CdrCode::Jump`.
   - The word at `0o0777435540` was the final instruction of that routine.
   - Word `0o0777435541` begins the non-executable function trailer (`[NIL cdr=Illegal]`) and constant pool (Observation 5).
   - Because `cpu.rs:286` treats tags `< 0o60` as constant pushes, the CPU walked past the function trailer, through `HEADER-I` (`0o0777435547`) and `COMPILED-FUNCTION` (`0o0777435550`), pushing metadata words onto the stack.

3. **Execution of Non-Code Words at 0o0777435551–0o0777435553**:
   - At `0o0777435550`, the compiled function header entry vector points to `0o0777401774`. The following words (`0o0777435551`–`0o0777435553`) are descriptor parameters/metadata, NOT code intended for sequential execution.
   - `TypeMember1` at Cycle 114 is unimplemented in `cpu.rs:1065` and silently no-ops.
   - `CallIndirect` at Cycle 115 pushes a call frame but sequentially advances `PC` to `PC.address + 1` (`0o0777435553:even`).
   - Word `0o0777435553` has raw bits `0x09c0be4c`, where bits `<17:10>` are `0o057` (`op::HALT`).
   - The CPU executes `op::HALT`, sets `self.state.halted = true`, and terminates execution at Cycle 116 (Observation 1).

4. **Upstream Root Cause (Reset Vector Entry Mismatch)**:
   - By Observation 6, the emulator blindly byte-swaps the reset vector offset in all modes.
   - In MacIvory mode, `0x00f8d13b` should resolve to `Address::BOOT_ROM_START + 0xd13b` (`0o0777550473`), targeting the `IFEP-Kernel` loaded into RAM above `Device-PROM`.
   - Byte-swapping diverted the CPU to `0o0777435721`, dropping the CPU directly into a driver method table inside `Device-PROM`.

---

## 3. Caveats

- **Full MacIvory Boot Sequence Execution**: Fixing `SETUP_1D_ARRAY`, `TYPE_MEMBER`, `ROT`, and the reset vector will allow the CPU to proceed past Cycle 116. However, full cold boot into Genera requires ongoing host life-support servicing (Cold-Load keyboard/console queues, disk packet queues, and memory communications handshake).
- **Instruction Exception Trapping**: In genuine hardware and VLM, executing into words with `CdrCode::Illegal` or `DataType::HeaderI` triggers a trap rather than silent constant pushing. Implementing proper trap handling will catch future control flow excursions early.

---

## 4. Conclusion

The Cycle 116 halt at `PC=0o0777435553:even` is a false halt caused by the CPU executing non-code function metadata in `Device-PROM`. This occurred due to:
1. `SETUP_1D_ARRAY` and `SETUP_FORCE_1D_ARRAY` pushing only 1 word instead of 4 words to the stack.
2. `TYPE_MEMBER_0`..`7` and `ROT` being unimplemented in `cpu.rs`.
3. Inappropriate byte-swapping of the MacIvory reset vector offset at `0o0777400100`.

The remediation plan provided in `remediation_report.md` contains exact code replacements for Worker M1 to resolve each issue.

---

## 5. Verification Method

1. **Build Verification**:
   ```bash
   nix develop --command cargo check --workspace
   nix develop --command cargo test
   ```
2. **MacIvory Emulation Trace**:
   Run the emulator with tracing:
   ```bash
   nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui
   ```
   **Pass Criteria**:
   - The CPU MUST NOT halt at Cycle 116.
   - Instructions from Cycle 100 to 125 must proceed without executing `Halt` at `PC=0o0777435553:even`.
   - `SETUP_1D_ARRAY` must leave exactly 4 words on the stack.
