# Handoff Report: Extended Ivory Macroinstruction Set Technical Specification

## 1. Observation
- **Opcode Definitions**: In `og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~`:
  - Line 203: `(defopcode ldb 170 (2 1 (byte)) :function ldb-internal)`
  - Line 204: `(defopcode dpb 370 (3 1 (byte)) :needs-tos :function dpb-internal)`
  - Line 205: `(defopcode char-ldb 171 (2 1 (byte)))`
  - Line 206: `(defopcode char-dpb 371 (3 1 (byte)) :needs-tos)`
  - Line 215: `(defopcode aref-1 312 (2 1 (lp fp sp pop unsigned)) :needs-tos :function ar-1)`
  - Line 216: `(defopcode aset-1 310 (3 0 (lp fp sp pop unsigned)) :needs-tos :clobbers-tos :function as-1)`
  - Line 218: `(defopcode aloc-1 313 (2 1 (lp fp sp pop unsigned)) :needs-tos :function ap-1)`
  - Line 220: `(defopcode setup-1d-array 3 (1 4 (lp fp sp pop signed)))`
  - Line 226: `(defopcode array-leader 316 (2 1 (lp fp sp pop unsigned)) :needs-tos)`
  - Line 227: `(defopcode store-array-leader 314 (3 0 (lp fp sp pop unsigned)) :needs-tos :clobbers-tos)`
  - Line 296: `(defopcode finish-call-n 134 (1 0 (10-bit-immediate)) :finish-call :smashes-lp #|:tos-unchanged|#)`
  - Line 310: `(defopcode return-multiple 104 (1 0 (pop unsigned)) :return)`
  - Line 312: `(defopcode take-values 106 (1 I (unsigned)))`
  - Line 140: `(defopcode ceiling 204 (2 2 (lp fp sp pop signed)) :needs-tos)`
  - Line 142: `(defopcode floor 205 (2 2 (lp fp sp pop signed)) :needs-tos)`
  - Line 144: `(defopcode truncate 206 (2 2 (lp fp sp pop signed)) :needs-tos)`
  - Line 146: `(defopcode round 207 (2 2 (lp fp sp pop signed)) :needs-tos)`
  - Line 150: `(defopcode rational-quotient 211 (2 1 (lp fp sp pop signed)) :needs-tos)`
- **Byte Specifier Structure**: In `og2/combined-release/sys.sct/i-compiler/i-defs.lisp.~32~`, lines 229-237:
  ```lisp
  (defun convert-l-to-i-byte-specifier (value load-instruction-p)
    (let ((pp (ldb (byte 6 6) value))
          (ss (ldb (byte 6 0) value)))
      (dpb (1- ss) (byte 5 5)
           (if load-instruction-p
               (- 32. pp)
               pp))))
  ```
- **Byte Execution**: In `linux-vlm/stub/ifuncom1.c`, lines 2217-2248:
  - `arg1 = (operand >> 5) & 31` (`size - 1`), `arg2 = operand & 31` (`rotation = 32 - pos`).
  - Left circular rotation of data by `arg2` followed by masking to `size` bits.
- **Array Layout & Leader Addressing**: In `linux-vlm/alpha-emulator/ifunarra.as`, lines 297-298:
  - `(SUBQ arg4 arg2 arg2)` followed by `(SUBQ arg2 1 arg2)` where `arg4` is array header address and `arg2` is leader index. Slot $k$ is at `header - k - 1`.
- **Array Header Fields**: In `linux-vlm/emulator/aihead.lisp`, lines 234-305:
  - `ArrayElementTypePos = 30` (size 2), `ArrayBytePackingPos = 27` (size 3), `ArrayLongPrefixBitPos = 23`, `ArrayLeaderLengthFieldPos = 15` (size 8), `ArrayLengthPos = 0` (size 15).
- **Multi-Value Return & Calling**:
  - In `linux-vlm/alpha-emulator/ifunfcal.as`, lines 110-137: `DoReturnMultiple` checks Value Disposition in Control Register (`0 = effect`, `1 = value`, `2 = return`, `3 = multiple`). For `multiple`, copies values and pushes count $N$.
  - In `linux-vlm/alpha-emulator/ifunfcal.as`, lines 221-238: `DoTakeValues` adjusts returned count $N$ against expected count $M$, popping excess or padding with `NIL`.
  - In `linux-vlm/alpha-emulator/fcallmac.lisp`, lines 198-252: `finish-call-guts` computes `LP = SP + 1`, `FP = SP - N`, sets `caller_frame_size` and `arg_size` in Control Register, saves continuation, jumps to target.
- **Division Rounding**: In `linux-vlm/alpha-emulator/imacmath.lisp`, lines 462-524 and `ifunmath.as` lines 70-95:
  - `Floor`, `Ceiling`, `Truncate`, `Round` return 2 values (`quotient`, `remainder`). `Quotient` and `RationalQuotient` return 1 value. Inexact `RationalQuotient` traps to `RatioTrap`.

## 2. Logic Chain
1. **Opcode Resolution**: The dispatch request listed opcodes in parentheses (e.g., `Ldb (0o042)`, `Aref1 (0o120)`). Cross-referencing with `opdef.lisp.~103~`, `xtranslat.lisp`, `instruction.rs`, and `docs/instruction-set-lexicon.md` proved that in canonical Ivory architecture:
   - `0o042` is `TypeMember2`, while `Ldb` is `0o170`.
   - `0o043` is `TypeMember3`, while `Dpb` is `0o370`.
   - `0o120..0o126` are `BlockRead` operations, while array operations are `0o310..0o317` (and `Setup1DArray` is `0o003`).
   - `0o152` is `SetSpToAddressSaveTos`, while `ReturnMultiple` is `0o104`.
   - `0o154` is `ReadInternalRegister`, while `FinishCallN` is `0o134`.
   The implementation must bind the canonical opcodes to maintain binary compatibility with Genera world images and FEP binaries.
2. **Byte Specifier Extraction**: `convert-l-to-i-byte-specifier` demonstrates that the 10-bit immediate operand stores `size - 1` in bits `<9:5>` and position in bits `<4:0>`. For load operations, position is encoded as `(32 - pos) mod 32` so that a hardware left circular rotation by `rot` directly aligns the field at bit 0 for masking.
3. **Array Organization**: Memory read offsets in `ifunarra.as` establish that array elements succeed the header word (`A + 1 + index`), whereas leader slots precede the header (`A - 1 - index`), with lengths validated against header fields. Subword arrays cannot produce locatives via `Aloc1`, requiring an `aloc-non-object-array` trap.
4. **Continuation Frame Protocol**: `DoReturnMultiple` and `DoTakeValues` collaborate through the frame header's Value Disposition bits: `ReturnMultiple` supplies values plus count when disposition is Multiple (3), and `TakeValues` guarantees that the caller's stack matches expected arity $M$ by padding or pruning.
5. **Division Semantics**: Canonical Common Lisp rounding functions produce 2 values on stack (quotient replacing dividend, remainder pushed onto TOS), except `RationalQuotient` which returns only the quotient and traps on non-zero remainder.

## 3. Caveats
- No implementation code was written or modified, preserving the read-only mining constraint.
- Complex/multidimensional arrays with the long prefix bit asserted (`ArrayLongPrefixBit == 1`) branch to `Setup1DLongArray` to chase displaced pointer chains; simple 1D array operations handle standard non-displaced arrays directly.
- Floating-point remainder conversions follow Alpha IEEE floating-point rules and return `DataType::SingleFloat` or `DataType::DoubleFloat` when floating operands are present.

## 4. Conclusion
Milestone 1 macroinstructions are thoroughly specified with exact opcode numbers, operand decoding rules, stack input/output structures, memory layout mathematics, and edge-case trap behaviors. The complete specification report has been compiled in `/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_macro_inst/report.md`.

## 5. Verification Method
- Inspect the specification document:
  `view_file /home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_macro_inst/report.md`
- Verify opcode alignment with canonical sources:
  `grep -n "defopcode ldb\|defopcode aref-1\|defopcode return-multiple" og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~`
- Verify byte specifier encoding:
  `grep -A 10 "defun convert-l-to-i-byte-specifier" og2/combined-release/sys.sct/i-compiler/i-defs.lisp.~32~`
- Verify workspace tests remain green:
  `nix develop --command cargo test`
