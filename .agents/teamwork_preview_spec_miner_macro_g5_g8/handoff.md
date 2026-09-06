# Handoff Report: Ivory Macroinstruction Groups 5 through 8 Specification Mining

**Agent**: `teamwork_preview_spec_miner_macro_g5_g8`  
**Working Directory**: `/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_macro_g5_g8/`  
**Type**: Hard (Task complete)

---

## 1. Observation

Direct observations from ground truth sources and existing codebase:
1. **OpenGenera 2.0 Opcode Definitions (`og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~`)**:
   - Instance variables (lines 340-352):
     - `(defopcode push-instance-variable 110 (1 1 (unsigned)))`
     - `(defopcode pop-instance-variable 320 (2 0 (unsigned)) :clobbers-tos)`
     - `(defopcode movem-instance-variable 321 (2 1 (unsigned)))`
     - `(defopcode push-address-instance-variable 111 (1 1 (unsigned)))`
     - `(defopcode push-instance-variable-ordered 112 (1 1 (unsigned)))`
     - `(defopcode pop-instance-variable-ordered 322 (2 0 (unsigned)) :clobbers-tos)`
     - `(defopcode movem-instance-variable-ordered 323 (2 1 (unsigned)))`
     - `(defopcode push-address-instance-variable-ordered 113 (1 1 (unsigned)))`
     - `(defopcode %instance-ref 324 (2 1 (lp fp sp pop unsigned)) :needs-tos)`
     - `(defopcode %instance-set 325 (3 0 (lp fp sp pop unsigned)) :needs-tos :clobbers-tos)`
     - `(defopcode %instance-loc 326 (2 1 (lp fp sp pop unsigned)) :needs-tos)`
   - Bignum & Extended Arithmetic (lines 172-183):
     - `(defopcode %multiply-double 222 (2 2 (lp fp sp pop signed)) :needs-tos)`
     - `(defopcode %add-bignum-step 304 (3 2 (lp fp sp pop unsigned)) :needs-tos)`
     - `(defopcode %sub-bignum-step 305 (3 2 (lp fp sp pop unsigned)) :needs-tos)`
     - `(defopcode %multiply-bignum-step 306 (2 2 (lp fp sp pop unsigned)) :needs-tos)`
     - `(defopcode %divide-bignum-step 307 (3 2 (lp fp sp pop unsigned)) :needs-tos)`
     - `(defopcode %lshc-bignum-step 223 (3 1 (lp fp sp pop signed)) :needs-tos)`
     - `(defopcode %double-float-op 16 (5 3 (lp fp sp pop unsigned)) :needs-tos)`
   - Function Calling & Non-Local Exits (lines 308-329, 394-395):
     - `(defopcode locate-locals 50 (0 0 ()))`
     - `(defopcode catch-close 51 (0 0 ()) :tos-unchanged)`
     - `(defopcode %generic-dispatch 52 (0 0 ()) :clobbers-tos)`
     - `(defopcode %message-dispatch 53 (0 0 ()) :clobbers-tos)`
     - `(defopcode take-values 106 (1 I (unsigned)))`
     - `(defopcode catch-open 376 (1 n (unsigned)))`
     - `(defopcode return-multiple 104 (1 0 (pop unsigned)) :return)`
     - `(defopcode return-kludge 105 (1 0 (pop unsigned)) :return)`
     - `(defopcode return-single 115 (1 0 (10-bit-immediate)) :return)`
   - Physical Word Bitfield Ops (lines 207-211):
     - `(defopcode %p-ldb 172 (2 1 (byte)) :function %p-ldb-internal)`
     - `(defopcode %p-dpb 372 (3 0 (byte)) :needs-tos :clobbers-tos :function %p-dpb-internal)`
     - `(defopcode %p-tag-ldb 173 (2 1 (byte)))`
     - `(defopcode %p-tag-dpb 373 (3 0 (byte)) :needs-tos :clobbers-tos)`

2. **VLM Implementation Details (`linux-vlm/alpha-emulator/`)**:
   - `imacinst.lisp` lines 13-52: `locate-instance-variable-mapped` expects `FP + 2` to be an Array mapping table (elements start at offset 1) and `FP + 3` to be `Self` (tags `0o20..=0o23`). Non-Fixnum entry raises `PushIVException`.
   - `ifunbnum.as` lines 10-128: All bignum operands must be Fixnum. `%add-bignum-step` computes `(a + b + carry)`, pushes low 32 bits and carry (0, 1, or 2). `%divide-bignum-step` divides 64-bit unsigned `((high << 32) | low)` by 32-bit divisor, pushes quotient and remainder. `%multiply-bignum-step` computes unsigned 32x32 -> 64-bit product, net SP +1.
   - `ifunmath.as` lines 110-129: `%multiply-double` computes signed 32x32 -> 64-bit product, net SP +1.
   - `idouble.as` lines 21-69: `%double-float-op` takes 4 Fixnum words from stack (X_high, X_low, Y_high, Y_low), unpacks to two `f64`s, applies sub-op (Add=0, Sub=1, Mul=2, Div=3), pushes result high, result low, and `exception_p` (`T` or `NIL`).
   - `ifunfcal.as` lines 72-83 (`DoLocateLocals`): Sets `LP = SP`, updates Control Register `arg_size` to `(LP - FP)`, pushes `Fixnum((old_arg_size) - 2)`.
   - `ifunfcal.as` lines 221-238 (`DoTakeValues`): Pops actual return count `N`. If `N > M`, drops `N - M` words. If `N < M`, pushes `M - N` `NIL`s.
   - `ifunfcal.as` lines 243-274 (`DoCatchOpen`): Saves BSP (with unwind-protect flag in CDR) and previous `CATCH_BLOCK` register; if catch, saves return continuation PC; updates `CATCH_BLOCK = SP`, sets `CR<26>`.
   - `imacgene.lisp` lines 104-156 (`generic-dispatch` / `message-dispatch`): Reads receiver instance and selector/generic-fn from `FP + 2` and `FP + 3`; searches hash table with linear probe; writes method mapping table parameter into frame; jumps to method PC.
   - `ifunfext.as` lines 32-175: `%p-ldb` and `%p-tag-ldb` read word from memory at pointer address, extract bitfield (data payload vs 8-bit tag byte), push Fixnum. `%p-dpb` and `%p-tag-dpb` deposit Fixnum newbyte into memory word (data payload vs 8-bit tag byte).

3. **Current Emulator State in Workspace**:
   - `crates/ivory-core/src/instruction.rs`: Opcode constants are already enumerated in `op::*`.
   - `crates/xl1200-emu/src/cpu.rs`:
     - `RETURN_SINGLE` (line 1359), `RETURN_MULTIPLE` / `RETURN_KLUDGE` (line 1407), `FINISH_CALL_*` (line 1306), `START_CALL` (line 1296), `ENTRY_REST_*` (line 769), `LDB` / `CHAR_LDB` (line 1565), `DPB` / `CHAR_DPB` (line 1580) are already implemented.
     - All 11 Group 5 opcodes, 7 Group 6 opcodes, 6 Group 7 opcodes (`LOCATE_LOCALS`, `CATCH_OPEN`, `CATCH_CLOSE`, `GENERIC_DISPATCH`, `MESSAGE_DISPATCH`, `TAKE_VALUES`), and 4 Group 8 opcodes (`P_LDB`, `P_TAG_LDB`, `P_DPB`, `P_TAG_DPB`) are unhandled in `cpu.rs::execute_instruction`.

---

## 2. Logic Chain

1. From Observation 1 (`opdef.lisp`), the complete set of macroinstructions across Groups 5 through 8 comprises 31 opcodes:
   - Group 5: 11 opcodes (`PUSH/POP/MOVEM_INSTANCE_VARIABLE`, ordered and address variants, `INSTANCE_REF/SET/LOC`).
   - Group 6: 7 opcodes (`ADD/SUB/MUL/DIV_BIGNUM_STEP`, `LSHC_BIGNUM_STEP`, `MULTIPLY_DOUBLE`, `DOUBLE_FLOAT_OP`).
   - Group 7: 9 opcodes (`LOCATE_LOCALS`, `CATCH_OPEN`, `CATCH_CLOSE`, `GENERIC_DISPATCH`, `MESSAGE_DISPATCH`, `TAKE_VALUES`, `RETURN_SINGLE`, `RETURN_MULTIPLE`, `RETURN_KLUDGE`).
   - Group 8: 4 opcodes (`P_LDB`, `P_TAG_LDB`, `P_DPB`, `P_TAG_DPB`).
2. From Observation 2 (`linux-vlm/alpha-emulator/`), the exact stack transitions, operand decoding, arithmetic contracts, and trap/fault conditions are defined down to register and memory bit level.
3. From Observation 3 (`crates/`), the opcode constants already exist in `ivory-core::instruction::op`, and `AluSubprimitives` already provides `ldb_rotated` and `dpb`.
4. Therefore, the implementation gap is localized to adding arithmetic methods in `AluSubprimitives` (bignum/double-float) and implementing the missing dispatch arms in `cpu.rs::execute_instruction`.

---

## 3. Caveats

No caveats. All 31 opcodes across the 4 groups were identified, probed through authoritative Symbolics Lisp sources and VLM assembly, and cross-referenced with the existing emulator codebase.

---

## 4. Conclusion

Specification mining for Ivory Macroinstruction Groups 5 through 8 is complete.
The authoritative specification report is published at:
`/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_macro_g5_g8/report.md`
It details:
- Master discovery table with 31 opcodes (octal, hex, decimal, format, operands, stack effects, faults, source lines).
- Detailed operational semantics for each group.
- Codebase gap analysis identifying 28 missing opcodes and 3 existing opcodes.
- 22 specific edge cases and error handling rules.
- Concrete Rust implementation blueprint ready for execution.

---

## 5. Verification Method

To independently verify the findings in this report:
1. Check that all opcodes match `og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~`:
   ```bash
   grep -n -E "(push-instance-variable|%add-bignum-step|locate-locals|%p-ldb)" og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~
   ```
2. Inspect the VLM reference implementations:
   ```bash
   grep -n "define-instruction |DoTakeValues|" linux-vlm/alpha-emulator/ifunfcal.as
   grep -n "define-instruction |DoAddBignumStep|" linux-vlm/alpha-emulator/ifunbnum.as
   grep -n "define-instruction |DoPLdb|" linux-vlm/alpha-emulator/ifunfext.as
   ```
3. Run workspace tests to verify repository health:
   ```bash
   nix develop --command cargo test --workspace
   ```
