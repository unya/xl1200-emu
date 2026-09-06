# Handoff Report: Specification Mining for Ivory Macroinstructions (Groups 1–4)

## 1. Observation
1. **Ground Truth Definitions**:
   - `og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~`:
     - Line 1: `;;; -*- Mode: Lisp; Base: 8; Lowercase: T; Syntax: Zetalisp -*-` establishing that all numeric literals in the file are in Octal.
     - Lines 77–88: `(defopcode rgetf 225 ...)`, `(defopcode member 226 ...)`, `(defopcode assoc 227 ...)`, `(defopcode dereference 13 ...)`, `(defopcode unify 237 ...)`, `(defopcode push-local-logic-variables 103 ...)`, `(defopcode push-global-logic-variable 55 ...)`, `(defopcode logic-tail-test 14 ...)`.
     - Lines 113–115: `(defopcode type-member (40 41 42 43) ...)`, `(defopcode type-member-no-pop (44 45 46 47) ...)`.
     - Lines 166–167: `(defopcode rot 220 ...)`, `(defopcode lsh 221 ...)`.
     - Lines 198–199: `(defopcode stack-blt 224 ...)`, `(defopcode stack-blt-address 352 ...)`.
     - Lines 262–263: `(defopcode loop-decrement-tos 175 ...)`, `(defopcode loop-increment-tos-less-than 375 ...)`.
     - Lines 267–290: `(defopcode %block-0..3-read (120..123) ...)`, `(defopcode %block-0..3-read-shift (124..127) ...)`, `(defopcode %block-0..3-read-alu (160..163) ...)`, `(defopcode %block-0..3-read-test (130..133) ...)`, `(defopcode %block-0..3-write (30..33) ...)`.
     - Lines 359–392: `%unsigned-lessp 331`, `%unsigned-lessp-no-pop 335`, `%alu 214`, `%allocate-list-block 311`, `%allocate-structure-block 315`, `%tag 12`, `%set-tag 327`, `store-conditional 233`, `%set-cdr-code-1 146`, `%set-cdr-code-2 147`, `%merge-cdr-no-pop 342`.
2. **Reference Emulator Implementation**:
   - `linux-vlm/alpha-emulator/ifunbits.as`:
     - Lines 71–76: `DoRot` uses `count & 0x1F` circular left rotation via `SLL` and `EXTLL`.
     - Lines 78–99: `DoLsh` performs 32-bit zero-extended logical right shift or left shift; shift counts $\ge 32$ or $\le -32$ return 0.
   - `linux-vlm/alpha-emulator/imacialu.lisp`:
     - Lines 85–193: Detailed decoding of `ALU_AND_ROTATE_CONTROL` (internal register `0o0013`) into 16 Boolean functions, Byte operations (LDB/DPB with rotate latch), Adder with carry-in/borrow/overflow tracking.
   - `linux-vlm/alpha-emulator/memoryem.lisp`:
     - Lines 822–840: `store-conditional-internal` reads memory at locative address, matches both data and DTP tag (ignoring CDR code), preserves existing memory CDR code upon successful store, and returns boolean `T` or `NIL`.
   - `linux-vlm/alpha-emulator/imacblok.lisp`:
     - Lines 23–208: Defines execution of streaming block transfers through `BAR0`..`BAR3` (`IvoryCpu.bar[0..3]`), decoding immediate control bits (bit 2 no-increment, bit 4 force CDR-NEXT, bit 5 fixnum-only check).
   - `linux-vlm/alpha-emulator/imacpred.lisp`:
     - Lines 144–162: `itypemember` extracts 6-bit DTP tag, shifts 8-bit slice `(inst.raw >> 8) & 0xF` by 4 bits across a 64-bit type mask, testing `((mask >> tag) & 1) != 0`.
3. **Current Emulator State**:
   - `crates/ivory-core/src/instruction.rs`:
     - All 53 opcode constants and canonical disassembler mnemonics are present in `pub mod op` and `pub fn mnemonic`.
     - Line 319: `is_branch_opcode` correctly recognizes `0o175` (`LOOP_DECREMENT_TOS`) and `0o375` (`LOOP_INCREMENT_TOS_LESS_THAN`).
   - `crates/xl1200-emu/src/cpu.rs`:
     - Lines 1203–1213: `BLOCK_0_WRITE..=op::BLOCK_3_WRITE` and `BLOCK_0_READ..=op::BLOCK_3_READ` contain incorrect dummy implementations that pop/read an arbitrary operand and ignore `self.bar[n]`.
     - Lines 760–767: `LOOP_DECREMENT_TOS` is present but lacks type checking on TOS.
     - All other 50 opcodes are completely absent from `IvoryCpu::execute_instruction`.

## 2. Logic Chain
1. Authoritative ground truth `opdef.lisp` and `alpha-emulator` specify exact contracts, operands, stack effects, and trap rules for all 53 opcode variations across Groups 1–4.
2. In `crates/ivory-core/src/instruction.rs`, the opcode constants and branch predicates already conform to Genera definitions.
3. In `crates/xl1200-emu/src/cpu.rs`, the CPU dispatch table has an execution coverage deficit:
   - 50 opcodes are completely missing (unhandled opcode error).
   - 2 opcodes (`BLOCK_READ`, `BLOCK_WRITE`) are stubbed with incorrect memory addressing logic.
   - 1 opcode (`LOOP_DECREMENT_TOS`) misses runtime operand type validation.
4. Therefore, implementing full coverage for Groups 1–4 requires:
   - Adding helper methods in `crates/xl1200-emu/src/subprimitives/` for `rot`, `lsh`, `type_member_mask`, and BAR stream accesses.
   - Replacing bogus stubs for `BLOCK_READ`/`BLOCK_WRITE` with authentic `self.bar[n]` register operations.
   - Adding clean opcode match arms in `crates/xl1200-emu/src/cpu.rs` for all remaining 50 opcodes.

## 3. Caveats
- `UNIFY` (`0o237`): The hardware emulator reference (`alpha-emulator/ifunjosh.as:26` and `c-emulator/emulator.c:4452`) treats `Unify` as an unhandled microcode trap that transfers to the Genera condition/trap system (`InstructionExceptionInfo[0237]`). Emulators may either trap to the Lisp handler or implement basic structural Robinson unification.
- `ALLOCATE_LIST_BLOCK` & `ALLOCATE_STRUCTURE_BLOCK`: When the allocation cache (`LCAREA`/`SCAREA`) is empty or mismatched, hardware traps to Genera memory management (`allocate-list-block` / `allocate-structure-block` exception). The emulator must cleanly trap or allocate directly if virtual memory allocation is supported.

## 4. Conclusion
Comprehensive specification mining for Groups 1–4 is complete. All 53 opcodes have been documented with octal/dec/hex values, operand formats, stack transitions, fault conditions, and reference implementations in:
`/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_macro_g1_g4/report.md`

## 5. Verification Method
1. Inspect the generated report:
   ```bash
   cat /home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_macro_g1_g4/report.md
   ```
2. Cross-check opcode numbers against `opdef.lisp`:
   ```bash
   grep -E -n "defopcode (rot|lsh|%alu|store-conditional|%tag|%set-tag|dereference|%merge-cdr|%set-cdr|%block|stack-blt|%allocate|type-member|%unsigned-lessp|loop-|rgetf|member|assoc|unify|logic-tail-test|push-global-logic|push-local-logic)" og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~
   ```
3. Verify existing constants in `crates/ivory-core/src/instruction.rs`:
   ```bash
   grep -E -n "(ROT|LSH|ALU|STORE_CONDITIONAL|TAG|SET_TAG|DEREFERENCE|MERGE_CDR_NO_POP|SET_CDR_CODE|BLOCK_|STACK_BLT|ALLOCATE_|TYPE_MEMBER|UNSIGNED_LESSP|LOOP_|RGETF|MEMBER|ASSOC|UNIFY|LOGIC_TAIL_TEST|PUSH_GLOBAL_LOGIC|PUSH_LOCAL_LOGIC)" crates/ivory-core/src/instruction.rs
   ```
