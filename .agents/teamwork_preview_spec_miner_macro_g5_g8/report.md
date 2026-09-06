# Specification Mining Report: Ivory Macroinstruction Groups 5 through 8

**Author**: `teamwork_preview_spec_miner_macro_g5_g8`  
**Date**: 2026-09-06  
**Scope**: Ivory macroinstruction set Groups 5 through 8 (Instance variables & Flavors/CLOS, Bignum & extended arithmetic, Function calling & non-local exits, Physical word bitfield ops).  
**Authoritative Specification Sources**:
- OpenGenera 2.0 macroinstruction definitions: `og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~`
- OpenGenera 2.0 disassembler & compiler backend: `og2/combined-release/sys.sct/i-compiler/disassemble.lisp.~60~`
- VLM Reference implementation & macros:
  - `linux-vlm/alpha-emulator/ifuninst.as`, `imacinst.lisp` (Group 5)
  - `linux-vlm/alpha-emulator/ifunbnum.as`, `idouble.as`, `ifunmath.as` (Group 6)
  - `linux-vlm/alpha-emulator/ifunfcal.as`, `imacgene.lisp`, `ifungene.as` (Group 7)
  - `linux-vlm/alpha-emulator/ifunfext.as`, `c-emulator/emulator.c` (Group 8)
- Existing workspace crates: `crates/ivory-core/src/instruction.rs`, `crates/xl1200-emu/src/cpu.rs`, `crates/xl1200-emu/src/subprimitives/`

---

## 1. Features Discovered

The following master table documents every macroinstruction discovered and probed in Groups 5 through 8, including all related and newly discovered variants.

| # | Category | Feature | Description | Inputs | Outputs | Error Behavior | Discovered Via |
|---|----------|---------|-------------|--------|---------|----------------|----------------|
| 1 | Group 5 (CLOS) | `PUSH_INSTANCE_VARIABLE` (`0o110`, `0x48`, 72) | Pushes mapped instance variable from `Self` (`FP+3`) via mapping table (`FP+2`) at 10-bit immediate index `n`. | Operand `n` (10-bit imm); `FP+2` (map array), `FP+3` (Self instance) | Pushes slot value to TOS (`SP += 1`) | Non-Array map: `self-mapping-table-type-error`; index OOB: `mapping-table-index-out-of-bounds`; non-Fixnum map entry: exception trap `PushIVException`; bad Self tag: `self-type-error` | `opdef.lisp:340`, `ifuncom2.as:18`, `imacinst.lisp:13` |
| 2 | Group 5 (CLOS) | `PUSH_ADDRESS_INSTANCE_VARIABLE` (`0o111`, `0x49`, 73) | Resolves mapped instance variable address from `Self` via mapping table at index `n` and pushes locative pointer. | Operand `n` (10-bit imm); `FP+2` (map), `FP+3` (Self) | Pushes `Locative(slot_addr)` to TOS (`SP += 1`) | Same map/Self validation errors as `PUSH_INSTANCE_VARIABLE` | `opdef.lisp:343`, `ifuninst.as:45`, `imacinst.lisp:13` |
| 3 | Group 5 (CLOS) | `PUSH_INSTANCE_VARIABLE_ORDERED` (`0o112`, `0x4A`, 74) | Pushes unmapped/ordered instance variable from `Self` (`FP+3`) at direct slot offset `n`. | Operand `n` (10-bit imm); `FP+3` (Self instance) | Pushes slot value to TOS (`SP += 1`) | Bad Self tag (not `0o20..=0o23`): `self-type-error` | `opdef.lisp:345`, `ifuninst.as:59`, `imacinst.lisp:55` |
| 4 | Group 5 (CLOS) | `PUSH_ADDRESS_INSTANCE_VARIABLE_ORDERED` (`0o113`, `0x4B`, 75) | Computes unmapped instance variable address (`Self + n`) and pushes locative pointer. | Operand `n` (10-bit imm); `FP+3` (Self instance) | Pushes `Locative(Self + n)` to TOS (`SP += 1`) | Bad Self tag (not `0o20..=0o23`): `self-type-error` | `opdef.lisp:348`, `ifuninst.as:84`, `imacinst.lisp:55` |
| 5 | Group 5 (CLOS) | `POP_INSTANCE_VARIABLE` (`0o320`, `0xD0`, 208) | Pops value from TOS and stores into mapped instance variable slot of `Self`. | Operand `n` (10-bit imm); TOS (val); `FP+2` (map), `FP+3` (Self) | Pops TOS (`SP -= 1`); writes memory at `Self + mapped_offset` | Same map/Self validation errors; non-Fixnum map entry: exception `popiviex` | `opdef.lisp:341`, `ifuninst.as:11`, `imacinst.lisp:13` |
| 6 | Group 5 (CLOS) | `MOVEM_INSTANCE_VARIABLE` (`0o321`, `0xD1`, 209) | Reads value from TOS (without popping) and stores into mapped instance variable slot of `Self`. | Operand `n` (10-bit imm); TOS (val); `FP+2` (map), `FP+3` (Self) | TOS preserved (`SP` unchanged); writes memory at `Self + mapped_offset` | Same map/Self validation errors; non-Fixnum map entry: exception `movemiviex` | `opdef.lisp:342`, `ifuninst.as:27`, `imacinst.lisp:13` |
| 7 | Group 5 (CLOS) | `POP_INSTANCE_VARIABLE_ORDERED` (`0o322`, `0xD2`, 210) | Pops value from TOS and stores into unmapped instance variable slot (`Self + n`). | Operand `n` (10-bit imm); TOS (val); `FP+3` (Self) | Pops TOS (`SP -= 1`); writes memory at `Self + n` | Bad Self tag (not `0o20..=0o23`): `self-type-error` | `opdef.lisp:346`, `ifuninst.as:67`, `imacinst.lisp:55` |
| 8 | Group 5 (CLOS) | `MOVEM_INSTANCE_VARIABLE_ORDERED` (`0o323`, `0xD3`, 211) | Reads value from TOS (without popping) and stores into unmapped instance variable slot (`Self + n`). | Operand `n` (10-bit imm); TOS (val); `FP+3` (Self) | TOS preserved (`SP` unchanged); writes memory at `Self + n` | Bad Self tag (not `0o20..=0o23`): `self-type-error` | `opdef.lisp:347`, `ifuninst.as:75`, `imacinst.lisp:55` |
| 9 | Group 5 (CLOS) | `INSTANCE_REF` / `%INSTANCE-REF` (`0o324`, `0xD4`, 212) | Reads slot at specified Fixnum offset in arbitrary instance object. | TOS: instance word; Operand: slot offset (Fixnum) | Replaces TOS with slot value (CDR code forced to `Next`) | Instance tag not in `0o20..=0o23`: `%instance-reference-type-error`; offset not Fixnum or out-of-bounds: `illegal-instance-variable-index-from-memory` | `opdef.lisp:350`, `ifuninst.as:96`, `imacinst.lisp:63` |
| 10 | Group 5 (CLOS) | `INSTANCE_SET` / `%INSTANCE-SET` (`0o325`, `0xD5`, 213) | Writes new value into slot at specified Fixnum offset in arbitrary instance object. | Operand: offset (Fixnum); TOS: instance; TOS-1: new value | Pops 2 stack words (`SP -= 2`), writes memory at `instance + offset` | Non-instance: `%instance-reference-type-error`; offset not Fixnum or OOB: `illegal-instance-variable-index-from-memory` | `opdef.lisp:351`, `ifuninst.as:110`, `imacinst.lisp:63` |
| 11 | Group 5 (CLOS) | `INSTANCE_LOC` / `%INSTANCE-LOC` (`0o326`, `0xD6`, 214) | Computes address of slot at Fixnum offset in arbitrary instance and returns locative. | TOS: instance; Operand: offset (Fixnum) | Replaces TOS with `Locative(instance + offset)` | Same instance/offset validation errors as `INSTANCE_REF` | `opdef.lisp:352`, `ifuninst.as:126`, `imacinst.lisp:63` |
| 12 | Group 6 (Bignum) | `DOUBLE_FLOAT_OP` / `%DOUBLE-FLOAT-OP` (`0o016`, `0x0E`, 14) | Executes 64-bit IEEE double float operation (Add=0, Sub=1, Mul=2, Div=3) on two boxed double floats unpacked across 4 stack words. | TOS: Y_low; TOS-1: Y_high; TOS-2: X_low; TOS-3: X_high (all Fixnums); Operand: sub-op (Fixnum 0..3) | Pops 4 words, pushes `res_high` (Fixnum), `res_low` (Fixnum), and `exception_p` (`T`/`NIL`) (net `SP -= 1`) | Invalid sub-op code: `unknown-double-float-op`. Arithmetic exceptions (NaN, div-by-zero, overflow) return `exception_p = T` without trapping | `opdef.lisp:183`, `idouble.as:21`, `aihead.lisp:1606` |
| 13 | Group 6 (Bignum) | `MULTIPLY_DOUBLE` / `%MULTIPLY-DOUBLE` (`0o222`, `0x92`, 146) | Signed 32x32 -> 64-bit integer multiplication of TOS and operand. | TOS: `arg1` (Fixnum signed 32-bit); Operand: `arg2` (Fixnum signed 32-bit) | Overwrites TOS with `Fixnum(low_32)`; pushes `Fixnum(high_32)` to TOS+1 (net `SP += 1`) | Either argument tag != Fixnum: `two-operand-fixnum-type-error` | `opdef.lisp:172`, `ifunmath.as:110` |
| 14 | Group 6 (Bignum) | `LSHC_BIGNUM_STEP` / `%LSHC-BIGNUM-STEP` (`0o223`, `0x93`, 147) | Concatenates two 32-bit words (`high` in TOS, `low` in TOS-1) into 64-bit word, shifts left by signed count, extracts top 32 bits. | TOS: `high` (Fixnum); TOS-1: `low` (Fixnum); Operand: shift count (Fixnum signed) | Pops 1 word (`SP -= 1`), replaces TOS with `Fixnum((64_bit_val << shift) >> 32)` | Any argument tag != Fixnum: `three-operand-fixnum-type-error` | `opdef.lisp:178`, `ifunbnum.as:105` |
| 15 | Group 6 (Bignum) | `ADD_BIGNUM_STEP` / `%ADD-BIGNUM-STEP` (`0o304`, `0xC4`, 196) | Unsigned 32-bit addition with carry: `(arg1 + arg2 + carry_in)`. | TOS: `arg2` (Fixnum); TOS-1: `arg1` (Fixnum); Operand: `carry_in` (Fixnum) | Replaces TOS-1 with `Fixnum(sum & 0xFFFFFFFF)`, TOS with `Fixnum(sum >> 32)` (`SP` unchanged) | Any argument tag != Fixnum: `three-operand-fixnum-type-error` | `opdef.lisp:174`, `ifunbnum.as:10` |
| 16 | Group 6 (Bignum) | `SUB_BIGNUM_STEP` / `%SUB-BIGNUM-STEP` (`0o305`, `0xC5`, 197) | Unsigned 32-bit subtraction with borrow: `(arg1 - arg2 - borrow_in)`. | TOS: `arg2` (Fixnum); TOS-1: `arg1` (Fixnum); Operand: `borrow_in` (Fixnum) | Replaces TOS-1 with `Fixnum(diff & 0xFFFFFFFF)`, TOS with `Fixnum(borrow)` (`SP` unchanged) | Any argument tag != Fixnum: `three-operand-fixnum-type-error` | `opdef.lisp:175`, `ifunbnum.as:34` |
| 17 | Group 6 (Bignum) | `MULTIPLY_BIGNUM_STEP` / `%MULTIPLY-BIGNUM-STEP` (`0o306`, `0xC6`, 198) | Unsigned 32x32 -> 64-bit multiplication of TOS and operand. | TOS: `arg1` (Fixnum unsigned); Operand: `arg2` (Fixnum unsigned) | Overwrites TOS with `Fixnum(low_32)`; pushes `Fixnum(high_32)` to TOS+1 (net `SP += 1`) | Either argument tag != Fixnum: `two-operand-fixnum-type-error` | `opdef.lisp:176`, `ifunbnum.as:60` |
| 18 | Group 6 (Bignum) | `DIVIDE_BIGNUM_STEP` / `%DIVIDE-BIGNUM-STEP` (`0o307`, `0xC7`, 199) | Unsigned 64-bit by 32-bit division: `(high << 32 \| low) / divisor`. | TOS: `high` (Fixnum); TOS-1: `low` (Fixnum); Operand: `divisor` (Fixnum) | Replaces TOS-1 with `Fixnum(quotient)`, TOS with `Fixnum(remainder)` (`SP` unchanged) | Any tag != Fixnum: `three-operand-fixnum-type-error`; divisor == 0: `%divide-bignum-step-not-fixnum-or-zero` | `opdef.lisp:177`, `ifunbnum.as:79` |
| 19 | Group 7 (Call/Exit) | `LOCATE_LOCALS` (`0o050`, `0x28`, 40) | Establishes local variables frame from dynamic call arguments; updates `LP`, adjusts Control Register `arg_size`, pushes actual argument count. | None (reads `SP`, `FP`, and Control Register) | Sets `LP = SP`; updates `CR<7:0> = (LP - FP)`; pushes `Fixnum((old_CR & 0xFF) - 2)` to stack (`SP += 1`) | None | `opdef.lisp:308`, `ifunfcal.as:72` |
| 20 | Group 7 (Call/Exit) | `CATCH_CLOSE` (`0o051`, `0x29`, 41) | Closes innermost catch block; unwinds dynamic variable bindings on binding stack back to saved BSP, restores `CATCH_BLOCK` and CR flags. | None (reads `CATCH_BLOCK` register pointing to stack catch block) | Unwinds binding stack; restores `CATCH_BLOCK` & CR; for unwind-protect, jumps to cleanup PC | Catch block pointer corrupted: `DBUNWINDCATCHTRAP` | `opdef.lisp:329`, `ifunfcal.as:276` |
| 21 | Group 7 (Call/Exit) | `GENERIC_DISPATCH` / `%GENERIC-DISPATCH` (`0o052`, `0x2A`, 42) | CLOS/Flavors method dispatch: looks up generic function (`FP+2`) in instance's (`FP+3`) method hash table; updates mapping table parameter in `FP+2` and jumps to method PC. | `FP+2` (generic fn), `FP+3` (instance), `CR` arity (`CR<7:0> >= 4`) | Writes method mapping table to `FP+2` (if non-NIL); branches PC to method entry point | Arity < 4: `too-few-arguments` / `PullApplyArgs`; method not EvenPc/OddPc: `generic-search-table-entry-not-pc` | `opdef.lisp:394`, `imacgene.lisp:104`, `ifungene.as:9` |
| 22 | Group 7 (Call/Exit) | `MESSAGE_DISPATCH` / `%MESSAGE-DISPATCH` (`0o053`, `0x2B`, 43) | Object-oriented message dispatch: looks up message selector (`FP+3`) on target instance (`FP+2`); arranges method mapping table / swaps args in frame and jumps to method PC. | `FP+2` (instance), `FP+3` (message selector), `CR` arity (`CR<7:0> >= 4`) | Updates `FP+2`/`FP+3` frame slots; branches PC to method entry point | Arity < 4: `too-few-arguments` / `PullApplyArgs`; method not EvenPc/OddPc: `generic-search-table-entry-not-pc` | `opdef.lisp:395`, `imacgene.lisp:128`, `ifungene.as:11` |
| 23 | Group 7 (Call/Exit) | `TAKE_VALUES` (`0o106`, `0x46`, 70) | Adjusts multiple values returned on stack to match expected count `M`: pops actual count `N`, pops excess values or pads with `NIL`. | TOS: `provided` count `N` (Fixnum); Operand: `expected` count `M` (unsigned imm) | Pops count `N`; adjusts stack: if `N > M`, pops `N - M` values; if `N < M`, pushes `M - N` `NIL`s | Non-Fixnum count: `take-values-type-error` | `opdef.lisp:312`, `ifunfcal.as:221` |
| 24 | Group 7 (Call/Exit) | `CATCH_OPEN` (`0o376`, `0xFE`, 254) | Opens dynamic catch / unwind-protect frame on stack: saves BSP, previous catch block pointer, and continuation return PC; updates `CATCH_BLOCK` register. | Operand: 10-bit imm (bit 0: unwind-protect flag; bits 7:6: disposition) | Pushes 2 words (unwind-protect) or 3 words (catch); sets `CATCH_BLOCK = SP`, sets `CR<26>` (`cleanup-catch`) | Stack overflow check | `opdef.lisp:328`, `ifunfcal.as:243` |
| 25 | Group 7 (Call/Exit) | `RETURN_MULTIPLE` (`0o104`, `0x44`, 68) | Returns multiple values to caller; adjusts caller stack per caller's continuation disposition bits. | Count in operand or TOS; return values on stack | Restores caller frame (`FP`, `LP`, `SP`, `PC`, `CR`), delivers values | Underflow / frame cleanup | `opdef.lisp:310`, `ifunfcal.as:103`, `cpu.rs:1407` (existing) |
| 26 | Group 7 (Call/Exit) | `RETURN_KLUDGE` (`0o105`, `0x45`, 69) | Specialized multi-value return variant for internal compiler runtime support. | Same as `RETURN_MULTIPLE` | Same as `RETURN_MULTIPLE` | Same as `RETURN_MULTIPLE` | `opdef.lisp:311`, `cpu.rs:1407` (existing) |
| 27 | Group 7 (Call/Exit) | `RETURN_SINGLE` (`0o115`, `0x4D`, 77) | Returns single value to caller, restoring caller frame. | TOS: return value | Restores caller frame, delivers single value per disposition | Underflow / frame cleanup | `opdef.lisp:309`, `cpu.rs:1359` (existing) |
| 28 | Group 8 (Bitfield) | `P_LDB` / `%P-LDB` (`0o172`, `0x7A`, 122) | Loads 32-bit word from memory at pointer address on stack, extracts rotated bitfield, pushes Fixnum result. | TOS: pointer (`Locative` or physical address); Operand: byte specifier `size_rotation` | Pops pointer (`SP -= 1`); pushes `Fixnum(extracted_field)` (`SP += 1`, net `SP` unchanged) | Bus error / Page fault on memory read | `opdef.lisp:207`, `ifunfext.as:32`, `c-emulator:2269` |
| 29 | Group 8 (Bitfield) | `P_TAG_LDB` / `%P-TAG-LDB` (`0o173`, `0x7B`, 123) | Loads 40-bit word from memory at pointer address, extracts bitfield from 8-bit tag/CDR byte, pushes Fixnum result. | TOS: pointer (`Locative` or physical address); Operand: byte specifier `size_rotation` | Pops pointer (`SP -= 1`); pushes `Fixnum(extracted_field)` (`SP += 1`, net `SP` unchanged) | Bus error / Page fault on memory read | `opdef.lisp:210`, `ifunfext.as:53`, `c-emulator:2291` |
| 30 | Group 8 (Bitfield) | `P_DPB` / `%P-DPB` (`0o372`, `0xFA`, 250) | Deposits bitfield into the 32-bit payload of the word at pointer address in memory. | TOS: pointer (`Locative`/addr); TOS-1: `newbyte` (Fixnum); Operand: byte spec `size_pos` | Pops 2 words from stack (`SP -= 2`); writes modified word back to memory (0 values returned) | Non-Fixnum `newbyte`: `%p-dpb-type-error`; memory faults | `opdef.lisp:208`, `ifunfext.as:120`, `c-emulator:2351` |
| 31 | Group 8 (Bitfield) | `P_TAG_DPB` / `%P-TAG-DPB` (`0o373`, `0xFB`, 251) | Deposits bitfield into the 8-bit tag/CDR byte of the word at pointer address in memory. | TOS: pointer (`Locative`/addr); TOS-1: `newbyte` (Fixnum); Operand: byte spec `size_pos` | Pops 2 words from stack (`SP -= 2`); writes modified word back to memory (0 values returned) | Non-Fixnum `newbyte`: `%p-dpb-type-error`; memory faults | `opdef.lisp:211`, `ifunfext.as:147`, `c-emulator:2377` |

---

## 2. Deep-Dive Specification & Operational Semantics

### 2.1 Group 5: Instance Variables & Flavors/CLOS

In Genera, an instance object (data types `Instance = 0o20`, `ListInstance = 0o21`, `ArrayInstance = 0o22`, `StringInstance = 0o23`) contains a header word pointing to its instance descriptor, followed by ordered and mapped instance variable slots.

Method functions are executed with a standardized stack frame:
- `FP + 0`: Continuation (Return PC, caller frame disposition)
- `FP + 1`: Control Register (saved caller control state)
- `FP + 2`: Mapping Table (Array containing Fixnum offsets for mapped instance variables)
- `FP + 3`: `Self` (the receiver instance)

#### 1. `PUSH_INSTANCE_VARIABLE` (`0o110`, 10-bit immediate index `n`)
- **Action**:
  1. Reads Mapping Table array from `FP + 2`. Verifies tag is `DataType::Array`.
  2. Reads array header at `map_addr`. Extracts array length: `header.data() & 0x7FFF`.
  3. Asserts `n < length`. If `n >= length`, fault `mapping-table-index-out-of-bounds`.
  4. Reads map entry at `Address(map_addr + 1 + n)`.
  5. If entry tag is `DataType::Fixnum`: mapped offset is `entry.data()`.
  6. If entry tag != `DataType::Fixnum`: triggers `PushIVException` (instruction exception trap into Flavors runtime).
  7. Reads `Self` from `FP + 3`. Asserts tag is in `0o20..=0o23` (`TypeInstance` to `TypeStringInstance`).
  8. If `Self`'s CDR code != `CdrCode::Jump` (0x40 in VLM), updates `FP + 3` with CDR code 1 after reading instance header.
  9. Reads memory word at `Address(self_addr + mapped_offset)`.
  10. Pushes word to execution stack (`SP += 1`).

#### 2. `PUSH_ADDRESS_INSTANCE_VARIABLE` (`0o111`, 10-bit immediate index `n`)
- **Action**: Same resolution as `PUSH_INSTANCE_VARIABLE`, but pushes `Word::new(CdrCode::Next, DataType::Locative, self_addr + mapped_offset)`.

#### 3. `PUSH_INSTANCE_VARIABLE_ORDERED` (`0o112`, 10-bit immediate index `n`)
- **Action**:
  1. Reads `Self` from `FP + 3`. Asserts tag is in `0o20..=0o23`.
  2. Reads memory word at `Address(self_addr + n)`.
  3. Pushes word to execution stack (`SP += 1`).

#### 4. `PUSH_ADDRESS_INSTANCE_VARIABLE_ORDERED` (`0o113`, 10-bit immediate index `n`)
- **Action**: Reads `Self` from `FP + 3`. Pushes `Word::new(CdrCode::Next, DataType::Locative, self_addr + n)`.

#### 5. `POP_INSTANCE_VARIABLE` (`0o320`, 10-bit immediate index `n`)
- **Action**:
  1. Resolves mapped slot address `Address(self_addr + mapped_offset)` via `FP + 2` and `FP + 3`.
  2. Pops value from TOS (`pop_stack(bus)`).
  3. Writes popped value to `Address(self_addr + mapped_offset)`.

#### 6. `MOVEM_INSTANCE_VARIABLE` (`0o321`, 10-bit immediate index `n`)
- **Action**:
  1. Resolves mapped slot address `Address(self_addr + mapped_offset)`.
  2. Reads TOS value (`self.state.tos` without popping).
  3. Writes value to `Address(self_addr + mapped_offset)`.

#### 7. `POP_INSTANCE_VARIABLE_ORDERED` (`0o322`, 10-bit immediate index `n`)
- **Action**:
  1. Asserts `FP + 3` (`Self`) tag is in `0o20..=0o23`.
  2. Pops value from TOS.
  3. Writes popped value to `Address(self_addr + n)`.

#### 8. `MOVEM_INSTANCE_VARIABLE_ORDERED` (`0o323`, 10-bit immediate index `n`)
- **Action**:
  1. Asserts `FP + 3` (`Self`) tag is in `0o20..=0o23`.
  2. Reads TOS value (no pop).
  3. Writes value to `Address(self_addr + n)`.

#### 9. `INSTANCE_REF` (`0o324`)
- **Action**:
  1. Evaluates operand `offset = read_operand(inst, bus)`. Must have `DataType::Fixnum`.
  2. TOS has `instance = self.pop_stack(bus)`. Tag must be in `0o20..=0o23`.
  3. Reads instance header at `Address(instance.data())`. Header points to descriptor: `desc_addr = header.data()`.
  4. Reads length word at `Address(desc_addr - 1)`. Must have `DataType::Fixnum`. Let `length = len_word.data()`.
  5. Asserts `offset.signed_data() >= 0 && offset.data() < length`. If not, fault `illegal-instance-variable-index-from-memory`.
  6. Reads word at `Address(instance.data() + offset.data())`.
  7. Forces CDR code to `CdrCode::Next` (0).
  8. Pushes word to TOS (`SP += 1`, net TOS replaced).

#### 10. `INSTANCE_SET` (`0o325`)
- **Action**:
  1. Evaluates operand `offset = read_operand(inst, bus)` (Fixnum).
  2. Pops `instance = self.pop_stack(bus)` (Instance tag `0o20..=0o23`).
  3. Pops `new_value = self.pop_stack(bus)`.
  4. Bounds-checks offset against instance descriptor length at `Address(header.data() - 1)`.
  5. Writes `new_value` to `Address(instance.data() + offset.data())`.
  6. No return value (`SP` reduced by 2).

#### 11. `INSTANCE_LOC` (`0o326`)
- **Action**: Same validation and bounds check as `INSTANCE_REF`. Pushes `Word::new(CdrCode::Next, DataType::Locative, instance.data() + offset.data())`.

---

### 2.2 Group 6: Bignum & Extended Arithmetic

Ivory's bignum architecture represents multi-precision integers as arrays of 32-bit unsigned words, using hardware step instructions for low-level multi-word arithmetic.

#### 1. `ADD_BIGNUM_STEP` (`0o304`)
- **Inputs**:
  - `carry_in`: instruction operand (`read_operand`), tag must be `Fixnum`.
  - `arg2`: TOS (`pop_stack`), tag must be `Fixnum`.
  - `arg1`: TOS-1 (`pop_stack`), tag must be `Fixnum`.
- **Computation**:
  $$\text{sum}_{64} = (\text{arg1 as } u64) + (\text{arg2 as } u64) + (\text{carry\_in as } u64)$$
  $$\text{result} = (\text{sum}_{64} \ \& \ \text{0xFFFF\_FFFF}) \text{ as } u32$$
  $$\text{carry\_out} = (\text{sum}_{64} \gg 32) \text{ as } u32 \quad (\in \{0, 1, 2\})$$
- **Stack Effect**:
  Pushes `Word::new(CdrCode::Next, DataType::Fixnum, result)` (into TOS-1).  
  Pushes `Word::new(CdrCode::Next, DataType::Fixnum, carry_out)` (into TOS).  
  Net change in `SP`: 0.

#### 2. `SUB_BIGNUM_STEP` (`0o305`)
- **Inputs**:
  - `borrow_in`: instruction operand, tag must be `Fixnum`.
  - `arg2`: TOS, tag must be `Fixnum`.
  - `arg1`: TOS-1, tag must be `Fixnum`.
- **Computation**:
  $$\text{step1} = (\text{arg1 as } i64) - (\text{arg2 as } i64)$$
  $$\text{borrow1} = \text{if } \text{step1} < 0 \{ 1 \} \text{ else } \{ 0 \}$$
  $$\text{step1\_trunc} = (\text{step1 as } u32) \text{ as } i64$$
  $$\text{step2} = \text{step1\_trunc} - (\text{borrow\_in as } i64)$$
  $$\text{borrow2} = \text{if } \text{step2} < 0 \{ 1 \} \text{ else } \{ 0 \}$$
  $$\text{result} = \text{step2 as } u32$$
  $$\text{borrow\_out} = (\text{borrow1} + \text{borrow2}) \text{ as } u32 \quad (\in \{0, 1, 2\})$$
- **Stack Effect**:
  Pushes `Fixnum(result)` to TOS-1.  
  Pushes `Fixnum(borrow_out)` to TOS.  
  Net change in `SP`: 0.

#### 3. `MULTIPLY_BIGNUM_STEP` (`0o306`)
- **Inputs**:
  - `arg2`: instruction operand (Fixnum unsigned 32-bit).
  - `arg1`: TOS (Fixnum unsigned 32-bit).
- **Computation**:
  $$\text{prod}_{64} = (\text{arg1.data() as } u64) \times (\text{arg2.data() as } u64)$$
  $$\text{low\_word} = (\text{prod}_{64} \ \& \ \text{0xFFFF\_FFFF}) \text{ as } u32$$
  $$\text{high\_word} = (\text{prod}_{64} \gg 32) \text{ as } u32$$
- **Stack Effect**:
  Replaces TOS with `Fixnum(low_word)`.  
  Pushes `Fixnum(high_word)` onto stack (`SP += 1`).  
  Net change in `SP`: +1.

#### 4. `DIVIDE_BIGNUM_STEP` (`0o307`)
- **Inputs**:
  - `divisor`: instruction operand (Fixnum unsigned 32-bit). If 0, fault `%divide-bignum-step-not-fixnum-or-zero`.
  - `high`: TOS (Fixnum unsigned 32-bit).
  - `low`: TOS-1 (Fixnum unsigned 32-bit).
- **Computation**:
  $$\text{dividend}_{64} = ((\text{high.data() as } u64) \ll 32) \mid (\text{low.data() as } u64)$$
  $$\text{quotient} = \text{dividend}_{64} / (\text{divisor.data() as } u64)$$
  $$\text{remainder} = \text{dividend}_{64} \ \% \ (\text{divisor.data() as } u64)$$
- **Stack Effect**:
  Replaces TOS-1 with `Fixnum(quotient as u32)`.  
  Replaces TOS with `Fixnum(remainder as u32)`.  
  Net change in `SP`: 0.

#### 5. `LSHC_BIGNUM_STEP` (`0o223`)
- **Inputs**:
  - `shift_count`: instruction operand (Fixnum signed 32-bit).
  - `high`: TOS (Fixnum 32-bit).
  - `low`: TOS-1 (Fixnum 32-bit).
- **Computation**:
  $$\text{combined}_{64} = ((\text{high.data() as } u64) \ll 32) \mid (\text{low.data() as } u64)$$
  $$\text{shifted} = \text{combined}_{64} \ll (\text{shift\_count.data()} \ \& \ \text{0x3F})$$
  $$\text{result} = (\text{shifted} \gg 32) \text{ as } u32$$
- **Stack Effect**:
  Pops TOS; replaces TOS-1 with `Fixnum(result)`. Net change in `SP`: -1.

#### 6. `MULTIPLY_DOUBLE` (`0o222`)
- **Inputs**:
  - `arg2`: instruction operand (Fixnum signed 32-bit integer).
  - `arg1`: TOS (Fixnum signed 32-bit integer).
- **Computation**:
  $$\text{prod}_{64} = (\text{arg1.signed\_data() as } i64) \times (\text{arg2.signed\_data() as } i64)$$
  $$\text{low\_word} = (\text{prod}_{64} \ \& \ \text{0xFFFF\_FFFF}) \text{ as } u32$$
  $$\text{high\_word} = ((\text{prod}_{64} \gg 32) \ \& \ \text{0xFFFF\_FFFF}) \text{ as } u32$$
- **Stack Effect**:
  Replaces TOS with `Fixnum(low_word)`.  
  Pushes `Fixnum(high_word)` onto stack (`SP += 1`).  
  Net change in `SP`: +1.

#### 7. `DOUBLE_FLOAT_OP` (`0o016`)
- **Inputs**:
  - Operand: sub-operation code (Fixnum):
    - `0 = DoubleFloatOpAdd`
    - `1 = DoubleFloatOpSub`
    - `2 = DoubleFloatOpMultiply`
    - `3 = DoubleFloatOpDivide`
  - Stack (TOS down to TOS-3):
    - `TOS` (`SP[0]`): `Y_low` (Fixnum)
    - `TOS-1` (`SP[-1]`): `Y_high` (Fixnum)
    - `TOS-2` (`SP[-2]`): `X_low` (Fixnum)
    - `TOS-3` (`SP[-3]`): `X_high` (Fixnum)
- **Computation**:
  $$\text{x\_bits} = ((\text{X\_high.data() as } u64) \ll 32) \mid (\text{X\_low.data() as } u64)$$
  $$\text{y\_bits} = ((\text{Y\_high.data() as } u64) \ll 32) \mid (\text{Y\_low.data() as } u64)$$
  $$x = \text{f64::from\_bits}(\text{x\_bits}), \quad y = \text{f64::from\_bits}(\text{y\_bits})$$
  Evaluates operation ($x + y, x - y, x \times y, x / y$). Detects IEEE-754 overflow, NaN, or division by zero.
  If exception occurs: `exception_p = Word::new(CdrCode::Next, DataType::Symbol, SYMBOL_T_ADDRESS)` (or boolean `true`).  
  If valid: `exception_p = Word::new(CdrCode::Next, DataType::Nil, 0)`.
- **Stack Effect**:
  Pops 4 words (`SP -= 4`).  
  Pushes `Fixnum(result_bits >> 32)`.  
  Pushes `Fixnum(result_bits & 0xFFFFFFFF)`.  
  Pushes `exception_p`.  
  Net change in `SP`: -1 (4 popped, 3 pushed).

---

### 2.3 Group 7: Function Calling & Non-Local Exits

#### 1. `LOCATE_LOCALS` (`0o050`)
- **Purpose**: Called at function entry when a function accepts variable (`&rest`) arguments, converting extra arguments on the evaluation stack into local variables.
- **Action**:
  1. `self.state.lp = self.state.sp + 1` (sets Local Pointer `LP` to top of stack).
  2. `new_arg_size = (self.state.lp.as_u32() - self.state.fp.as_u32())` in words.
  3. `actual_args = (self.state.control & 0xFF).saturating_sub(2)` (subtracts 2-word call frame header).
  4. Updates Control Register: `self.state.control = (self.state.control & !0xFF) | (new_arg_size & 0xFF)`.
  5. Pushes `Word::new(CdrCode::Next, DataType::Fixnum, actual_args)` to execution stack (`SP += 1`).

#### 2. `CATCH_OPEN` (`0o376`, 10-bit immediate operand `arg1`)
- **Purpose**: Establishes a dynamic catch or `unwind-protect` handler block on the execution stack.
- **Action**:
  1. Inspects operand: `unwind_protect = (arg1 & 1) != 0`, `disposition = (arg1 & 0xC0)`.
  2. Reads current Binding Stack Pointer `bsp = self.binding_stack_pointer`.
  3. Pushes Word 1: `bsp` packed with unwind-protect bit in CDR:  
     `Word::new(if unwind_protect { CdrCode::Jump } else { CdrCode::Next }, DataType::Locative, bsp.as_u32())`.
  4. Reads current `CATCH_BLOCK` register: `prev_catch = self.registers.read(reg::CATCH_BLOCK_POINTER)`.
  5. Packs previous CR cleanup-catch bit (`CR<26>`) and extra-arg bit (`CR<8>`) into `prev_catch` tag/CDR code.
  6. Pushes Word 2: packed `prev_catch` word.
  7. If `!unwind_protect` (standard catch block):
     Pushes Word 3: Return continuation PC with disposition bits:  
     `Word::new(CdrCode::Next, ret_tag, (self.state.pc.address.as_u32() & !0xC0) | disposition)`.
  8. Updates `CATCH_BLOCK` register to point to this new block on the stack:  
     `self.registers.write(reg::CATCH_BLOCK_POINTER, Word::new(CdrCode::Next, DataType::Locative, new_block_addr))`.
  9. Sets `cleanup-catch` bit in Control Register: `self.state.control |= (1 << 26)`.

#### 3. `CATCH_CLOSE` (`0o051`)
- **Purpose**: Closes the innermost catch block, unwinding dynamic bindings and restoring registers.
- **Action**:
  1. Locates catch block on stack via `catch_ptr = self.registers.read(reg::CATCH_BLOCK_POINTER).data()`.
  2. Reads Word 1 (`bsp_word`) and Word 2 (`prev_catch_word`).
  3. Unwinds binding stack: while `self.binding_stack_pointer > bsp_word.data()`, unbinds dynamic variable pairs (restoring binding values in memory) until `BSP == bsp_word.data()`.
  4. Restores `CATCH_BLOCK` register from `prev_catch_word.data()`.
  5. Restores Control Register bits 26 (`cleanup-catch`) and 8 (`extra-arg`).
  6. If `bsp_word` has unwind-protect bit set:
     Reads protected cleanup continuation PC from the catch block, sets `cleanup-in-progress` bit in Control Register (`CR<23> = 1`), and branches directly to the cleanup code!

#### 4. `GENERIC_DISPATCH` (`0o052`)
- **Purpose**: CLOS / Flavors generic function method dispatch.
- **Action**:
  1. Checks arity in Control Register: `nargs = self.state.control & 0xFF`. If `nargs < 4`, triggers `too-few-arguments` trap.
  2. Reads generic function from `FP + 2` (`g_fn = bus.read_word(self.state.fp + 2)`).
  3. Reads instance argument from `FP + 3` (`inst = bus.read_word(self.state.fp + 3)`).
  4. Traverses instance descriptor method hash table:
     - Header at `inst.data()` points to descriptor `desc_addr`.
     - `mask = bus.read_word(Address(desc_addr)).data()`.
     - `table_addr = bus.read_word(Address(desc_addr + 1)).data()`.
     - `hash_index = (g_fn.data() & mask) * 3`.
     - Linear probe (stride 3) until entry key matches `g_fn` or `key == NIL`.
  5. If entry found:
     - `method_pc = bus.read_word(entry_addr + 1)`. Must have tag `DataType::EvenPc` or `DataType::OddPc`.
     - `param = bus.read_word(entry_addr + 2)`.
     - If `param.tag() != DataType::Nil`: writes `param` to `FP + 2` (becomes mapping table array for instance variables inside the method body!).
     - Sets `self.state.pc = Pc::new(Address(method_pc.data()), if method_pc.tag() == DataType::OddPc { Phase::Odd } else { Phase::Even })`.

#### 5. `MESSAGE_DISPATCH` (`0o053`)
- **Purpose**: Object-oriented message send dispatch (`send instance message ...`).
- **Action**:
  1. Identical to `GENERIC_DISPATCH`, except frame slots at entry are:
     - `FP + 2`: target instance
     - `FP + 3`: message selector
  2. After method resolution:
     - If `param != NIL`: writes `param` (mapping table) to `FP + 2`, and writes `instance` to `FP + 3`.
     - If `param == NIL`: swaps `FP + 2 = message` and `FP + 3 = instance`.
     - Branches to resolved `method_pc`.

#### 6. `TAKE_VALUES` (`0o106`, unsigned immediate operand `expected`)
- **Purpose**: Multiple-value binding resolution.
- **Action**:
  1. Pops `provided = self.pop_stack(bus).data() as usize` from TOS (the count pushed by `RETURN_MULTIPLE` or callee).
  2. `expected = inst.offset as usize`.
  3. If `provided > expected`:
     Pops `provided - expected` excess words from stack (`self.state.sp -= (provided - expected)`).
  4. If `provided < expected`:
     Pushes `expected - provided` `NIL` words onto the stack (`Word::new(CdrCode::Next, DataType::Nil, 0)`).
  5. If `provided == expected`: stack is already exact; no adjustment needed.

---

### 2.4 Group 8: Physical Word Bitfield Ops

In Symbolics Ivory, physical word operations (`%p-ldb`, `%p-tag-ldb`, `%p-dpb`, `%p-tag-dpb`) operate directly on memory words at specified pointer addresses (`DataType::Locative` or physical PMA addresses in Zone 31), bypassing object encapsulation to read or write raw bitfields in either the 32-bit data payload or the 8-bit tag/CDR byte.

Operand encoding:
In Ivory 18-bit halfword instructions, field extraction / deposit instructions encode the byte specifier in bits `<9:0>`:
- `position = (inst.raw & 0x1F) as u8` (bits 4:0)
- `size = (((inst.raw >> 5) & 0x1F) + 1) as u8` (bits 9:5, 1 to 32 bits)
- For LDB instructions, `rotation = (inst.raw & 0x1F) as u8`.

#### 1. `P_LDB` (`0o172`)
- **Inputs**: TOS is pointer word (`ptr = self.pop_stack(bus)`).
- **Action**:
  1. `addr = Address(ptr.data())`.
  2. Reads raw memory word: `word = bus.read_word(addr)`.
  3. Extracts bitfield from payload: `result = AluSubprimitives::ldb_rotated(size, rotation, word.data())`.
  4. Pushes `Word::new(CdrCode::Next, DataType::Fixnum, result)` to stack.

#### 2. `P_TAG_LDB` (`0o173`)
- **Inputs**: TOS is pointer word (`ptr = self.pop_stack(bus)`).
- **Action**:
  1. `addr = Address(ptr.data())`.
  2. Reads raw memory word: `word = bus.read_word(addr)`.
  3. Extracts raw 8-bit tag byte: `tag_byte = ((word.raw() >> 32) & 0xFF) as u32` (bits 7:6 CDR code, bits 5:0 DTP tag).
  4. Extracts bitfield: `result = AluSubprimitives::ldb_rotated(size, rotation, tag_byte)`.
  5. Pushes `Word::new(CdrCode::Next, DataType::Fixnum, result)` to stack.

#### 3. `P_DPB` (`0o372`)
- **Inputs**:
  - TOS is pointer word: `ptr = self.pop_stack(bus)`.
  - TOS-1 is new value word: `newbyte = self.pop_stack(bus)`. Tag must be `DataType::Fixnum`.
- **Action**:
  1. `addr = Address(ptr.data())`.
  2. Reads raw memory word: `word = bus.read_word(addr)`.
  3. Deposits bits into payload:  
     `new_payload = AluSubprimitives::dpb(newbyte.data(), size, position, word.data())`.
  4. Constructs modified word: `new_word = Word::new(word.cdr(), word.tag(), new_payload)`.
  5. Writes `new_word` to `addr` (`bus.write_word(addr, new_word)`).
  6. No return value (`SP -= 2`).

#### 4. `P_TAG_DPB` (`0o373`)
- **Inputs**:
  - TOS is pointer word: `ptr = self.pop_stack(bus)`.
  - TOS-1 is new value word: `newbyte = self.pop_stack(bus)`. Tag must be `DataType::Fixnum`.
- **Action**:
  1. `addr = Address(ptr.data())`.
  2. Reads raw memory word: `word = bus.read_word(addr)`.
  3. Extracts raw 8-bit tag byte: `tag_byte = ((word.raw() >> 32) & 0xFF) as u32`.
  4. Deposits bits into tag byte:  
     `new_tag_byte = AluSubprimitives::dpb(newbyte.data(), size, position, tag_byte) & 0xFF`.
  5. Re-packs 40-bit word:  
     `new_raw = (word.raw() & 0x0000_0000_FFFF_FFFF) | ((new_tag_byte as u64) << 32)`.
  6. Writes `Word::from_raw(new_raw)` to `addr` (`bus.write_word(addr, Word::from_raw(new_raw))`).
  7. No return value (`SP -= 2`).

---

## 3. Codebase Cross-Reference & Gap Analysis

| Opcode / Symbol | Value (Octal) | `crates/ivory-core/src/instruction.rs` | `crates/xl1200-emu/src/subprimitives/` | `crates/xl1200-emu/src/cpu.rs` | Current Status |
|-----------------|---------------|---------------------------------------|----------------------------------------|--------------------------------|----------------|
| `PUSH_INSTANCE_VARIABLE` | `0o110` | Constant defined (line 101) | Not defined | Not handled in `execute_instruction` | **MISSING** |
| `PUSH_ADDRESS_INSTANCE_VARIABLE` | `0o111` | Constant defined (line 102) | Not defined | Not handled in `execute_instruction` | **MISSING** |
| `PUSH_INSTANCE_VARIABLE_ORDERED` | `0o112` | Constant defined (line 103) | Not defined | Not handled in `execute_instruction` | **MISSING** |
| `PUSH_ADDRESS_INSTANCE_VARIABLE_ORDERED` | `0o113` | Constant defined (line 104) | Not defined | Not handled in `execute_instruction` | **MISSING** |
| `POP_INSTANCE_VARIABLE` | `0o320` | Constant defined (line 227) | Not defined | Not handled in `execute_instruction` | **MISSING** |
| `MOVEM_INSTANCE_VARIABLE` | `0o321` | Constant defined (line 228) | Not defined | Not handled in `execute_instruction` | **MISSING** |
| `POP_INSTANCE_VARIABLE_ORDERED` | `0o322` | Constant defined (line 229) | Not defined | Not handled in `execute_instruction` | **MISSING** |
| `MOVEM_INSTANCE_VARIABLE_ORDERED` | `0o323` | Constant defined (line 230) | Not defined | Not handled in `execute_instruction` | **MISSING** |
| `INSTANCE_REF` | `0o324` | Constant defined (line 231) | Not defined | Not handled in `execute_instruction` | **MISSING** |
| `INSTANCE_SET` | `0o325` | Constant defined (line 232) | Not defined | Not handled in `execute_instruction` | **MISSING** |
| `INSTANCE_LOC` | `0o326` | Constant defined (line 233) | Not defined | Not handled in `execute_instruction` | **MISSING** |
| `DOUBLE_FLOAT_OP` | `0o016` | Constant defined (line 45) | Not defined | Not handled in `execute_instruction` | **MISSING** |
| `MULTIPLY_DOUBLE` | `0o222` | Constant defined (line 169) | Not defined | Not handled in `execute_instruction` | **MISSING** |
| `LSHC_BIGNUM_STEP` | `0o223` | Constant defined (line 170) | Not defined | Not handled in `execute_instruction` | **MISSING** |
| `ADD_BIGNUM_STEP` | `0o304` | Constant defined (line 215) | Not defined | Not handled in `execute_instruction` | **MISSING** |
| `SUB_BIGNUM_STEP` | `0o305` | Constant defined (line 216) | Not defined | Not handled in `execute_instruction` | **MISSING** |
| `MULTIPLY_BIGNUM_STEP` | `0o306` | Constant defined (line 217) | Not defined | Not handled in `execute_instruction` | **MISSING** |
| `DIVIDE_BIGNUM_STEP` | `0o307` | Constant defined (line 218) | Not defined | Not handled in `execute_instruction` | **MISSING** |
| `LOCATE_LOCALS` | `0o050` | Constant defined (line 69) | Not defined | Not handled in `execute_instruction` | **MISSING** |
| `CATCH_CLOSE` | `0o051` | Constant defined (line 70) | Not defined | Not handled in `execute_instruction` | **MISSING** |
| `GENERIC_DISPATCH` | `0o052` | Constant defined (line 71) | Not defined | Not handled in `execute_instruction` | **MISSING** |
| `MESSAGE_DISPATCH` | `0o053` | Constant defined (line 72) | Not defined | Not handled in `execute_instruction` | **MISSING** |
| `TAKE_VALUES` | `0o106` | Constant defined (line 99) | Not defined | Not handled in `execute_instruction` | **MISSING** |
| `CATCH_OPEN` | `0o376` | Constant defined (line 248) | Not defined | Not handled in `execute_instruction` | **MISSING** |
| `RETURN_MULTIPLE` | `0o104` | Constant defined (line 97) | Not defined | Implemented (line 1407) | **IMPLEMENTED** |
| `RETURN_KLUDGE` | `0o105` | Constant defined (line 98) | Not defined | Implemented (line 1407) | **IMPLEMENTED** |
| `RETURN_SINGLE` | `0o115` | Constant defined (line 106) | Not defined | Implemented (line 1359) | **IMPLEMENTED** |
| `P_LDB` | `0o172` | Constant defined (line 146) | `AluSubprimitives::ldb_rotated` available | Not handled in `execute_instruction` | **MISSING** |
| `P_TAG_LDB` | `0o173` | Constant defined (line 147) | `AluSubprimitives::ldb_rotated` available | Not handled in `execute_instruction` | **MISSING** |
| `P_DPB` | `0o372` | Constant defined (line 245) | `AluSubprimitives::dpb` available | Not handled in `execute_instruction` | **MISSING** |
| `P_TAG_DPB` | `0o373` | Constant defined (line 246) | `AluSubprimitives::dpb` available | Not handled in `execute_instruction` | **MISSING** |

---

## 4. Edge Cases

| # | Feature | Input Condition | Observed / Required Behavior |
|---|---------|-----------------|------------------------------|
| 1 | `PUSH_INSTANCE_VARIABLE` | Mapping table tag is not `DataType::Array` | Must abort with `Err("self-mapping-table-type-error")`. |
| 2 | `PUSH_INSTANCE_VARIABLE` | Immediate index `n >= map_length` | Must abort with `Err("mapping-table-index-out-of-bounds")`. |
| 3 | `PUSH_INSTANCE_VARIABLE` | Mapping table entry has non-Fixnum tag | Must trigger `PushIVException` / instruction exception trap. |
| 4 | `PUSH_INSTANCE_VARIABLE` | `FP + 3` (`Self`) tag is not `0o20..=0o23` | Must abort with `Err("self-type-error")`. |
| 5 | `INSTANCE_REF` | Instance header is forwarding pointer (`DataType::HeaderForward`) | Forwarding pointer must be chased to canonical instance header. |
| 6 | `INSTANCE_REF` / `SET` | Offset is negative or `offset >= descriptor_length` | Must abort with `Err("illegal-instance-variable-index-from-memory")`. |
| 7 | `ADD_BIGNUM_STEP` | `arg1 = 0xFFFFFFFF`, `arg2 = 0xFFFFFFFF`, `carry_in = 2` | `sum = 0x200000000`. Low word `0x00000000`, `carry_out = 2`. Both pushed cleanly as Fixnums. |
| 8 | `SUB_BIGNUM_STEP` | `arg1 = 0`, `arg2 = 0xFFFFFFFF`, `borrow_in = 1` | `step1 = -0xFFFFFFFF` (borrow 1), `step2 = 1 - 1 = 0`. Net `borrow_out = 1`. |
| 9 | `MULTIPLY_BIGNUM_STEP` | `arg1 = 0xFFFFFFFF`, `arg2 = 0xFFFFFFFF` | 64-bit product `0xFFFFFFFE00000001`. TOS gets `0x00000001`, pushes `0xFFFFFFFE`. |
| 10 | `MULTIPLY_DOUBLE` | `arg1 = -2147483648` (`0x80000000`), `arg2 = -1` (`0xFFFFFFFF`) | Signed 32x32: `(-2^31) * (-1) = +2^31` (`0x0000000080000000`). Low gets `0x80000000`, high gets `0x00000000`. |
| 11 | `DIVIDE_BIGNUM_STEP` | `divisor = 0` | Must abort with `Err("%divide-bignum-step-not-fixnum-or-zero")`. |
| 12 | `DOUBLE_FLOAT_OP` | Division by zero or NaN operand | Must NOT panic or halt; sets `exception_p = T` and returns IEEE result. |
| 13 | `LOCATE_LOCALS` | Function called with 0 arguments (`CR<7:0> == 2`) | Sets `LP = SP`, updates `CR<7:0> = 0`, pushes `Fixnum(0)`. |
| 14 | `TAKE_VALUES` | `expected == provided` | Zero stack mutations; count popped, leaves exact values on stack. |
| 15 | `TAKE_VALUES` | `expected > provided` | Pushes `(expected - provided)` `DataType::Nil` words to pad stack. |
| 16 | `TAKE_VALUES` | `expected < provided` | Pops `(provided - expected)` excess words from stack. |
| 17 | `TAKE_VALUES` | `expected == 0` | Discards all `provided` values from stack. |
| 18 | `CATCH_OPEN` | Unwind-protect block (`arg1 & 1 == 1`) | Pushes exactly 2 words (BSP and prev catch); skips return PC word. |
| 19 | `CATCH_OPEN` | Catch block (`arg1 & 1 == 0`) | Pushes exactly 3 words (BSP, prev catch, and continuation PC with disposition). |
| 20 | `CATCH_CLOSE` | Unwind-protect catch block closed | Sets `CR<23>` (`cleanup-in-progress`) and branches directly to cleanup continuation PC. |
| 21 | `P_TAG_LDB` | Extracting CDR code from bit 6..7 | `size = 2`, `rotation = 6`. Correctly extracts 2-bit CDR code from 8-bit tag byte. |
| 22 | `P_DPB` / `P_TAG_DPB` | `newbyte` is not `DataType::Fixnum` | Must abort with `Err("%p-dpb-type-error")`. |

---

## 5. Rust Implementation Blueprint

To complete implementation of Groups 5 through 8 in `xl1200-emu`:

### Module Additions in `crates/xl1200-emu/src/subprimitives/`:
1. **Extend `alu.rs`** with bignum step operations:
   ```rust
   impl AluSubprimitives {
       pub fn add_bignum_step(a: u32, b: u32, carry_in: u32) -> (u32, u32) {
           let sum = (a as u64) + (b as u64) + (carry_in as u64);
           ((sum & 0xFFFF_FFFF) as u32, (sum >> 32) as u32)
       }

       pub fn sub_bignum_step(a: u32, b: u32, borrow_in: u32) -> (u32, u32) {
           let step1 = (a as i64) - (b as i64);
           let b1 = if step1 < 0 { 1i64 } else { 0i64 };
           let step2 = ((step1 as u32) as i64) - (borrow_in as i64);
           let b2 = if step2 < 0 { 1i64 } else { 0i64 };
           (step2 as u32, (b1 + b2) as u32)
       }

       pub fn multiply_bignum_step(a: u32, b: u32) -> (u32, u32) {
           let prod = (a as u64) * (b as u64);
           ((prod & 0xFFFF_FFFF) as u32, (prod >> 32) as u32)
       }

       pub fn divide_bignum_step(high: u32, low: u32, divisor: u32) -> Result<(u32, u32), &'static str> {
           if divisor == 0 {
               return Err("%divide-bignum-step-not-fixnum-or-zero");
           }
           let dividend = ((high as u64) << 32) | (low as u64);
           let q = dividend / (divisor as u64);
           let r = dividend % (divisor as u64);
           Ok((q as u32, r as u32))
       }

       pub fn lshc_bignum_step(high: u32, low: u32, shift: i32) -> u32 {
           let combined = ((high as u64) << 32) | (low as u64);
           let shifted = combined << ((shift as u32) & 0x3F);
           (shifted >> 32) as u32
       }

       pub fn multiply_double(a: i32, b: i32) -> (u32, u32) {
           let prod = (a as i64) * (b as i64);
           ((prod & 0xFFFF_FFFF) as u32, ((prod >> 32) & 0xFFFF_FFFF) as u32)
       }
   }
   ```

2. **Dispatch Integration in `crates/xl1200-emu/src/cpu.rs` (`execute_instruction`)**:
   Add dedicated match arms for:
   - `op::PUSH_INSTANCE_VARIABLE` .. `op::PUSH_ADDRESS_INSTANCE_VARIABLE_ORDERED`
   - `op::POP_INSTANCE_VARIABLE` .. `op::MOVEM_INSTANCE_VARIABLE_ORDERED`
   - `op::INSTANCE_REF` .. `op::INSTANCE_LOC`
   - `op::ADD_BIGNUM_STEP` .. `op::DIVIDE_BIGNUM_STEP`, `op::LSHC_BIGNUM_STEP`, `op::MULTIPLY_DOUBLE`, `op::DOUBLE_FLOAT_OP`
   - `op::LOCATE_LOCALS`, `op::CATCH_OPEN`, `op::CATCH_CLOSE`, `op::GENERIC_DISPATCH`, `op::MESSAGE_DISPATCH`, `op::TAKE_VALUES`
   - `op::P_LDB`, `op::P_TAG_LDB`, `op::P_DPB`, `op::P_TAG_DPB`

This establishes full specification coverage for Groups 5, 6, 7, and 8.
