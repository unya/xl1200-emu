# Comprehensive Specification Mining Report: Ivory Macroinstructions (Groups 1–4)

**Target Groups**:
- **Group 1**: Logic, bitwise, and field manipulation (`ROT`, `LSH`, `ALU`, `STORE_CONDITIONAL`, `TAG`, `SET_TAG`, `DEREFERENCE`, `MERGE_CDR_NO_POP`, `SET_CDR_CODE_1`, `SET_CDR_CODE_2`).
- **Group 2**: Streaming BAR block operations (`BLOCK_0..3_READ`, `BLOCK_0..3_WRITE`, `BLOCK_0..3_READ_SHIFT`, `BLOCK_0..3_READ_TEST`, `BLOCK_0..3_READ_ALU`, `STACK_BLT`, `STACK_BLT_ADDRESS`, `ALLOCATE_LIST_BLOCK`, `ALLOCATE_STRUCTURE_BLOCK`).
- **Group 3**: Type predicates and loop conditionals (`TYPE_MEMBER_0..7`, `UNSIGNED_LESSP`, `UNSIGNED_LESSP_NO_POP`, `LOOP_INCREMENT_TOS_LESS_THAN`, `LOOP_DECREMENT_TOS`).
- **Group 4**: List, search, and logic variables (`RGETF`, `MEMBER`, `ASSOC`, `UNIFY`, `LOGIC_TAIL_TEST`, `PUSH_GLOBAL_LOGIC_VARIABLE`, `PUSH_LOCAL_LOGIC_VARIABLES`).

**Authoritative Specification Sources**:
1. `og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~` (Genera 2.0 authoritative macro-instruction definitions)
2. `linux-vlm/alpha-emulator/` (`ifunbits.as`, `ifunblok.as`, `ifunpred.as`, `ifunloop.as`, `ifunlist.as`, `ifunjosh.as`, `ifunsubp.as`, `ifuncom1.as`, `ifuncom2.as`, `imac*.lisp`)
3. `linux-vlm/c-emulator/` (`emulator.c`, `traps.c`, `ivory.h`)
4. `crates/ivory-core/src/instruction.rs`
5. `crates/xl1200-emu/src/cpu.rs` & `crates/xl1200-emu/src/subprimitives/`

---

## 1. Executive Summary

The Symbolics Ivory architecture defines a 40-bit tagged word architecture executing 18-bit packed halfword macroinstructions (2 per word under tags `0o60`–`0o77`). Macroinstruction Groups 1 through 4 comprise 53 distinct opcode assignments (31 functional instruction archetypes) that form the operational backbone of Symbolics Genera:
- **Group 1** implements primitive tagged word field extraction, bitwise rotation, logical shifting, microcode ALU dispatch, atomic compare-and-swap (`STORE_CONDITIONAL`), CDR-code modification, and forwarding pointer dereferencing.
- **Group 2** executes streaming burst memory transfers through the hardware Base Address Registers (`BAR0`..`BAR3`), high-speed memory allocation with cache registers (`LCAREA`/`SCAREA`), and stack frame block transfers (`STACK_BLT`).
- **Group 3** accelerates runtime type dispatching via 64-bit bitmap masking (`TYPE_MEMBER_0`..`7`), unsigned pointer comparisons (`UNSIGNED_LESSP`), and dedicated branch-on-loop counters (`LOOP_DECREMENT_TOS`, `LOOP_INCREMENT_TOS_LESS_THAN`).
- **Group 4** implements list search (`MEMBER`, `ASSOC`), property-list search (`RGETF`), and Joshua AI / Prolog unification and logic variable substrate primitives.

In the existing codebase (`crates/xl1200-emu/src/cpu.rs`), only `LOOP_DECREMENT_TOS` is partially implemented (missing type checks), while `BLOCK_READ` and `BLOCK_WRITE` are stubbed with incorrect operand-addressing logic that bypasses the hardware BAR registers. The remaining 50 opcodes are currently missing from the CPU dispatch loop.

---

## 2. Features Discovered

| # | Category | Feature | Description | Inputs | Outputs | Error Behavior | Discovered Via |
|---|----------|---------|-------------|--------|---------|----------------|----------------|
| 1 | Group 1 (Logic/Bitwise) | `ROT` (`0o220`) | 32-bit circular left rotation by count | `( val count )` | `res` | Traps `two-operand-fixnum-type-error` if either arg not Fixnum | `opdef.lisp:166`, `ifunbits.as:71` |
| 2 | Group 1 (Logic/Bitwise) | `LSH` (`0o221`) | 32-bit logical shift (zero-extended right shift) | `( val shift )` | `res` | Traps `two-operand-fixnum-type-error` if either arg not Fixnum | `opdef.lisp:167`, `ifunbits.as:78` |
| 3 | Group 1 (Logic/Bitwise) | `ALU` (`0o214`) | Execution unit micro-ALU operation via internal registers | `( op1 op2 )` | `res` | Traps `two-operand-fixnum-type-error` if either arg not Fixnum | `opdef.lisp:362`, `ifunsubp.as:188`, `imacialu.lisp:85` |
| 4 | Group 1 (Logic/Bitwise) | `STORE_CONDITIONAL` (`0o233`) | Interlocked atomic compare-and-swap on locative | `( loc old new )` | `bool` (T/NIL) | Traps `operand-1-type-error` if `loc` not Locative; memory write fault | `opdef.lisp:384`, `ifunsubp.as:101`, `memoryem.lisp:822` |
| 5 | Group 1 (Field Ops) | `TAG` (`0o012`) | Extract 6-bit DTP tag of object as Fixnum | `( obj )` | `tag` | None | `opdef.lisp:381`, `ifuncom2.as:240` |
| 6 | Group 1 (Field Ops) | `SET_TAG` (`0o327`) | Replace DTP tag of TOS with low 6 bits of operand | `( val tag )` | `res` | Traps `one-operand-fixnum-type-error` if tag not Fixnum | `opdef.lisp:382`, `ifuncom1.as:537` |
| 7 | Group 1 (Field Ops) | `DEREFERENCE` (`0o013`) | Chase forwarding pointers (`OneQ`, `Header`, `Element`, `EVC`) or convert `LogicVariable` | `( var )` | `val` | Page fault on forwarding read | `opdef.lisp:84`, `ifunjosh.as:9` |
| 8 | Group 1 (Field Ops) | `MERGE_CDR_NO_POP` (`0o342`) | Merge CDR code from TOS into tag of operand in-place | `( a b )` | in-place update | Illegal operand if Immediate mode | `opdef.lisp:392`, `ifuncom2.as:341` |
| 9 | Group 1 (Field Ops) | `SET_CDR_CODE_1` (`0o146`) | Set CDR code of operand word in-place to 1 (`cdr-nil`) | `( loc )` | in-place update | Illegal operand if Immediate mode | `opdef.lisp:389`, `ifunsubp.as:137`, `imacsubp.lisp:105` |
| 10 | Group 1 (Field Ops) | `SET_CDR_CODE_2` (`0o147`) | Set CDR code of operand word in-place to 2 (`cdr-normal`) | `( loc )` | in-place update | Illegal operand if Immediate mode | `opdef.lisp:390`, `ifunsubp.as:140`, `imacsubp.lisp:105` |
| 11 | Group 2 (Streaming BAR) | `BLOCK_0_READ` (`0o120`) | Burst read word from `BAR0.base` with flag options | 10-bit immediate | `val` | Traps `block-read-transport-and-fixnum-type-check` if fixnum-only check fails | `opdef.lisp:267`, `ifunblok.as:9`, `imacblok.lisp:23` |
| 12 | Group 2 (Streaming BAR) | `BLOCK_1_READ` (`0o121`) | Burst read word from `BAR1.base` with flag options | 10-bit immediate | `val` | Same as BLOCK_0_READ | `opdef.lisp:268`, `ifunblok.as:13`, `imacblok.lisp:23` |
| 13 | Group 2 (Streaming BAR) | `BLOCK_2_READ` (`0o122`) | Burst read word from `BAR2.base` with flag options | 10-bit immediate | `val` | Same as BLOCK_0_READ | `opdef.lisp:269`, `ifunblok.as:13`, `imacblok.lisp:23` |
| 14 | Group 2 (Streaming BAR) | `BLOCK_3_READ` (`0o123`) | Burst read word from `BAR3.base` with flag options | 10-bit immediate | `val` | Same as BLOCK_0_READ | `opdef.lisp:270`, `ifunblok.as:13`, `imacblok.lisp:23` |
| 15 | Group 2 (Streaming BAR) | `BLOCK_0_WRITE` (`0o030`) | Burst write word to `BAR0.base`, auto-incrementing address | `val` operand | None (`:tos-unchanged`) | Memory write fault | `opdef.lisp:286`, `ifunblok.as:16`, `imacblok.lisp:57` |
| 16 | Group 2 (Streaming BAR) | `BLOCK_1_WRITE` (`0o031`) | Burst write word to `BAR1.base`, auto-incrementing address | `val` operand | None (`:tos-unchanged`) | Memory write fault | `opdef.lisp:287`, `ifunblok.as:21`, `imacblok.lisp:57` |
| 17 | Group 2 (Streaming BAR) | `BLOCK_2_WRITE` (`0o032`) | Burst write word to `BAR2.base`, auto-incrementing address | `val` operand | None (`:tos-unchanged`) | Memory write fault | `opdef.lisp:288`, `ifunblok.as:21`, `imacblok.lisp:57` |
| 18 | Group 2 (Streaming BAR) | `BLOCK_3_WRITE` (`0o033`) | Burst write word to `BAR3.base`, auto-incrementing address | `val` operand | None (`:tos-unchanged`) | Memory write fault | `opdef.lisp:289`, `ifunblok.as:21`, `imacblok.lisp:57` |
| 19 | Group 2 (Streaming BAR) | `BLOCK_0_READ_SHIFT` (`0o124`) | Burst read from `BAR0.base` with rotate latch DPB | 10-bit immediate | `val` | Traps `block-read-transport-and-fixnum-type-check` if non-fixnum | `opdef.lisp:273`, `ifunblok.as:24`, `imacblok.lisp:68` |
| 20 | Group 2 (Streaming BAR) | `BLOCK_1_READ_SHIFT` (`0o125`) | Burst read from `BAR1.base` with rotate latch DPB | 10-bit immediate | `val` | Same as BLOCK_0_READ_SHIFT | `opdef.lisp:274`, `ifunblok.as:37`, `imacblok.lisp:68` |
| 21 | Group 2 (Streaming BAR) | `BLOCK_2_READ_SHIFT` (`0o126`) | Burst read from `BAR2.base` with rotate latch DPB | 10-bit immediate | `val` | Same as BLOCK_0_READ_SHIFT | `opdef.lisp:275`, `ifunblok.as:32`, `imacblok.lisp:68` |
| 22 | Group 2 (Streaming BAR) | `BLOCK_3_READ_SHIFT` (`0o127`) | Burst read from `BAR3.base` with rotate latch DPB | 10-bit immediate | `val` | Same as BLOCK_0_READ_SHIFT | `opdef.lisp:276`, `ifunblok.as:28`, `imacblok.lisp:68` |
| 23 | Group 2 (Streaming BAR) | `BLOCK_0_READ_TEST` (`0o130`) | Burst read from `BAR0.base`, ALU test against TOS, branch | 10-bit immediate + TOS | None (conditional branch) | Traps if non-fixnum | `opdef.lisp:282`, `ifunblok.as:66`, `imacblok.lisp:148` |
| 24 | Group 2 (Streaming BAR) | `BLOCK_1_READ_TEST` (`0o131`) | Burst read from `BAR1.base`, ALU test against TOS, branch | 10-bit immediate + TOS | None (conditional branch) | Traps if non-fixnum | `opdef.lisp:283`, `ifunblok.as:79`, `imacblok.lisp:148` |
| 25 | Group 2 (Streaming BAR) | `BLOCK_2_READ_TEST` (`0o132`) | Burst read from `BAR2.base`, ALU test against TOS, branch | 10-bit immediate + TOS | None (conditional branch) | Traps if non-fixnum | `opdef.lisp:284`, `ifunblok.as:74`, `imacblok.lisp:148` |
| 26 | Group 2 (Streaming BAR) | `BLOCK_3_READ_TEST` (`0o133`) | Burst read from `BAR3.base`, ALU test against TOS, branch | 10-bit immediate + TOS | None (conditional branch) | Traps if non-fixnum | `opdef.lisp:285`, `ifunblok.as:70`, `imacblok.lisp:148` |
| 27 | Group 2 (Streaming BAR) | `BLOCK_0_READ_ALU` (`0o160`) | Burst read from `BAR0.base`, ALU op with operand, in-place write | `op` operand | in-place operand update | Traps `block-read-transport-and-fixnum-type-check` if non-fixnum | `opdef.lisp:278`, `ifunblok.as:44`, `imacblok.lisp:103` |
| 28 | Group 2 (Streaming BAR) | `BLOCK_1_READ_ALU` (`0o161`) | Burst read from `BAR1.base`, ALU op with operand, in-place write | `op` operand | in-place operand update | Same as BLOCK_0_READ_ALU | `opdef.lisp:279`, `ifunblok.as:59`, `imacblok.lisp:103` |
| 29 | Group 2 (Streaming BAR) | `BLOCK_2_READ_ALU` (`0o162`) | Burst read from `BAR2.base`, ALU op with operand, in-place write | `op` operand | in-place operand update | Same as BLOCK_0_READ_ALU | `opdef.lisp:280`, `ifunblok.as:52`, `imacblok.lisp:103` |
| 30 | Group 2 (Streaming BAR) | `BLOCK_3_READ_ALU` (`0o163`) | Burst read from `BAR3.base`, ALU op with operand, in-place write | `op` operand | in-place operand update | Same as BLOCK_0_READ_ALU | `opdef.lisp:281`, `ifunblok.as:48`, `imacblok.lisp:103` |
| 31 | Group 2 (Streaming BAR) | `STACK_BLT` (`0o224`) | Block copy stack slice `[src..SP]` to `dest`, set `SP` to end | `( dest src )` | None | Traps `stack-blt-type-error` if address outside stack cache | `opdef.lisp:198`, `ifunmove.as:57` |
| 32 | Group 2 (Streaming BAR) | `STACK_BLT_ADDRESS` (`0o352`) | Block copy stack slice `[src..SP]` to `dest` with raw SCA | `( dest src )` | None | Traps `stack-blt-type-error` | `opdef.lisp:199`, `ifunmove.as:85` |
| 33 | Group 2 (Streaming BAR) | `ALLOCATE_LIST_BLOCK` (`0o311`) | Fast-path list/cons allocation using processor list cache | `( area size )` | `ptr` | Traps `%allocate-type-error` if size not Fixnum; traps `allocate-list-block` on miss | `opdef.lisp:364`, `ifunsubp.as:58`, `imacsubp.lisp:63` |
| 34 | Group 2 (Streaming BAR) | `ALLOCATE_STRUCTURE_BLOCK` (`0o315`) | Fast-path structure allocation using structure cache | `( area size )` | `ptr` | Traps `%allocate-type-error` if size not Fixnum; traps `allocate-structure-block` on miss | `opdef.lisp:365`, `ifunsubp.as:61`, `imacsubp.lisp:63` |
| 35 | Group 3 (Predicates) | `TYPE_MEMBER_0` (`0o040`) | 64-bit type mask test on TOS tag, overwrites TOS with T/NIL | 12-bit immediate | `bool` | None | `opdef.lisp:113`, `ifuncom1.as:363`, `imacpred.lisp:144` |
| 36 | Group 3 (Predicates) | `TYPE_MEMBER_1` (`0o041`) | 64-bit type mask test slice 1 | 12-bit immediate | `bool` | None | `opdef.lisp:113`, `ifuncom1.as:363` |
| 37 | Group 3 (Predicates) | `TYPE_MEMBER_2` (`0o042`) | 64-bit type mask test slice 2 | 12-bit immediate | `bool` | None | `opdef.lisp:113`, `ifuncom1.as:363` |
| 38 | Group 3 (Predicates) | `TYPE_MEMBER_3` (`0o043`) | 64-bit type mask test slice 3 | 12-bit immediate | `bool` | None | `opdef.lisp:113`, `ifuncom1.as:363` |
| 39 | Group 3 (Predicates) | `TYPE_MEMBER_4` (`0o044`) | 64-bit type mask test slice 0, pushes T/NIL (`no-pop`) | 12-bit immediate | `bool` (pushed) | None | `opdef.lisp:115`, `ifuncom1.as:363` |
| 40 | Group 3 (Predicates) | `TYPE_MEMBER_5` (`0o045`) | 64-bit type mask test slice 1, pushes T/NIL (`no-pop`) | 12-bit immediate | `bool` (pushed) | None | `opdef.lisp:115`, `ifuncom1.as:363` |
| 41 | Group 3 (Predicates) | `TYPE_MEMBER_6` (`0o046`) | 64-bit type mask test slice 2, pushes T/NIL (`no-pop`) | 12-bit immediate | `bool` (pushed) | None | `opdef.lisp:115`, `ifuncom1.as:363` |
| 42 | Group 3 (Predicates) | `TYPE_MEMBER_7` (`0o047`) | 64-bit type mask test slice 3, pushes T/NIL (`no-pop`) | 12-bit immediate | `bool` (pushed) | None | `opdef.lisp:115`, `ifuncom1.as:363` |
| 43 | Group 3 (Predicates) | `UNSIGNED_LESSP` (`0o331`) | 32-bit unsigned integer comparison `TOS < op`, overwrites TOS | `( a b )` | `bool` | None | `opdef.lisp:359`, `ifunsubp.as:29` |
| 44 | Group 3 (Predicates) | `UNSIGNED_LESSP_NO_POP` (`0o335`) | 32-bit unsigned comparison `TOS < op`, pushes T/NIL | `( a b )` | `a bool` | None | `opdef.lisp:360`, `ifunsubp.as:29` |
| 45 | Group 3 (Loop Control) | `LOOP_DECREMENT_TOS` (`0o175`) | Decrements TOS; if `TOS-1 > 0` branches by displacement | 10-bit signed disp + TOS | updated TOS | Traps `unary-arithmetic-operand-type-error` if TOS not Fixnum | `opdef.lisp:262`, `ifunloop.as:50`, `imacloop.lisp:43` |
| 46 | Group 3 (Loop Control) | `LOOP_INCREMENT_TOS_LESS_THAN` (`0o375`) | Increments TOS; if `TOS+1 <= TOS-1` branches by displacement | 10-bit signed disp + TOS + TOS-1 | updated TOS | Traps `binary-arithmetic-operand-type-error` if not Fixnum | `opdef.lisp:263`, `ifunloop.as:53`, `imacloop.lisp:80` |
| 47 | Group 4 (List Search) | `RGETF` (`0o225`) | Reverse property-list search for key in plist | `( key plist )` | `( val tail )` or `( nil nil )` | Traps on non-immediate numeric key; traps on odd-length plist | `opdef.lisp:77`, `ifunlist.as:108`, `imaclist.lisp:204` |
| 48 | Group 4 (List Search) | `MEMBER` (`0o226`) | Fast-path list membership testing via EQ comparison | `( item list )` | `sublist` or `NIL` | Traps on non-immediate numeric item; `ListTypeException` if list not cons/nil | `opdef.lisp:78`, `ifunlist.as:87`, `imaclist.lisp:204` |
| 49 | Group 4 (List Search) | `ASSOC` (`0o227`) | Fast-path association list lookup via EQ comparison | `( item alist )` | `pair` or `NIL` | Traps on numeric item; `assoc-list-element-not-list` if alist element invalid | `opdef.lisp:79`, `ifunlist.as:52`, `imaclist.lisp:204` |
| 50 | Group 4 (Logic Vars) | `UNIFY` (`0o237`) | Hardware unification of two logic terms | `( term1 term2 )` | None (`:clobbers-tos`) | Traps to Lisp exception handler for unification / trail handling | `opdef.lisp:85`, `ifunjosh.as:25`, `traps.c:175` |
| 51 | Group 4 (Logic Vars) | `LOGIC_TAIL_TEST` (`0o014`) | Tests if choice point pointer is at end of logic tail | `( loc )` | `bool` | Traps `logic-tail-test` exception if tag not List, ListInstance, or EVC | `opdef.lisp:88`, `ifunjosh.as:54` |
| 52 | Group 4 (Logic Vars) | `PUSH_GLOBAL_LOGIC_VARIABLE` (`0o055`) | Allocates self-referential EVC on structure stack (`BAR2`) | None | `lvar` | Memory write fault | `opdef.lisp:87`, `ifunjosh.as:45` |
| 53 | Group 4 (Logic Vars) | `PUSH_LOCAL_LOGIC_VARIABLES` (`0o103`) | Allocates `n` self-referential logic variables on stack | `n` count | `lvar_1 .. lvar_n` | Traps `one-operand-fixnum-type-error` if count not Fixnum | `opdef.lisp:86`, `ifunjosh.as:29` |

---

## 3. Deep-Dive Specification by Functional Group

### Group 1: Logic, Bitwise, and Field Manipulation

#### 1. `ROT` (`rot`, Opcode `0o220` = `144` = `0x90`)
- **Instruction Format**: 18-bit packed halfword.
- **Legal Operands**: `(lp fp sp pop signed)` (`:needs-tos`).
- **Stack Effect**: `( val count -- res )` (TOS is `val`, operand is `count`).
- **Execution Contract**:
  1. Both `val` and `count` must have data type `DataType::Fixnum` (`0o01`). If either is not Fixnum, raise `two-operand-fixnum-type-error`.
  2. The effective rotation count is `(count.data() & 0x1F) as u32`.
  3. Result data is `(val.data() as u32).rotate_left(rotation)`.
  4. Write `Word::new(CdrCode::Next, DataType::Fixnum, result)` back to TOS.

#### 2. `LSH` (`lsh`, Opcode `0o221` = `145` = `0x91`)
- **Instruction Format**: 18-bit packed halfword.
- **Legal Operands**: `(lp fp sp pop signed)` (`:needs-tos`).
- **Stack Effect**: `( val shift -- res )` (TOS is `val`, operand is `shift`).
- **Execution Contract**:
  1. Both `val` and `shift` must have data type `DataType::Fixnum`. If either is not Fixnum, raise `two-operand-fixnum-type-error`.
  2. `shift_amount` is signed 32-bit integer `shift.signed_data()`.
  3. If `shift_amount >= 0`:
     - If `shift_amount >= 32`, result is 0.
     - Else `result = (val.data() as u32) << shift_amount`.
  4. If `shift_amount < 0`:
     - `rshift = (-shift_amount) as u32`.
     - If `rshift >= 32`, result is 0.
     - Else `result = (val.data() as u32) >> rshift` (logical right shift, zeroes shifted in).
  5. Write `Word::new(CdrCode::Next, DataType::Fixnum, result)` back to TOS.

#### 3. `ALU` (`%alu`, Opcode `0o214` = `140` = `0x8C`)
- **Instruction Format**: 18-bit packed halfword.
- **Legal Operands**: `(lp fp sp pop signed)` (`:needs-tos`).
- **Stack Effect**: `( op1 op2 -- res )` (TOS is `op1`, operand is `op2`).
- **Execution Contract**:
  1. Both `op1` and `op2` must have `DataType::Fixnum`. If either is not Fixnum, raise `two-operand-fixnum-type-error`.
  2. Read processor register `ALU_AND_ROTATE_CONTROL` (`0o0013`). Extract `function_class = (ctrl >> 14) & 0x3`:
     - `0` (`ALUFunctionBoolean`): Extract boolean op `(ctrl >> 10) & 0xF`. Apply 1 of 16 Common Lisp `boole` functions to `(op1.data(), op2.data())`.
     - `1` (`ALUFunctionByte`): Extract `size = (ctrl >> 5) & 0x1F`, `rotate = ctrl & 0x1F`, `bgnd_select = (ctrl >> 10) & 0x3`, `byte_func = (ctrl >> 13) & 0x1` (0 = LDB, 1 = DPB). Apply rotated bitfield operation. If `rotate_latch` enabled (`(ctrl >> 12) & 1 == 1`), update processor rotate latch.
     - `2` (`ALUFunctionAdder`): Compute `op1 + op2_transformed + carry_in`. Op2 transformation: 0 = `op2`, 1 = 0, 2 = `-op2`, 3 = -1. Compute carry and overflow. Update internal registers `ALUOVERFLOW` (bit 31 XOR bit 32), `ALUBORROW`, and `ALULESSTHAN`. If `load_carry_in` bit (bit 24) is set, write carry bit back into bit 10 of `ALU_AND_ROTATE_CONTROL`.
     - `3` (`ALUFunctionMultiplyDivide`): Not implemented in microcode (unimplemented trap).
  3. Write 32-bit result to TOS as `DataType::Fixnum`.

#### 4. `STORE_CONDITIONAL` (`store-conditional`, Opcode `0o233` = `155` = `0x9B`)
- **Instruction Format**: 18-bit packed halfword.
- **Legal Operands**: `(lp fp sp pop signed)` (`:needs-tos`).
- **Stack Effect**: `( loc old new -- ok )`:
  - `loc` (address) is popped from stack below `old`.
  - `old` is popped from TOS.
  - `new` is evaluated from operand.
- **Execution Contract**:
  1. Verify `loc.tag() == DataType::Locative`. If not, raise `operand-1-type-error`.
  2. Read current word from memory at `Address(loc.data())`.
  3. Compare current word with `old`:
     - Must match data: `cur_word.data() == old.data()`.
     - Must match DTP tag (ignoring CDR code): `cur_word.tag() == old.tag()`.
  4. If match:
     - Preserve memory cell's original CDR code `cur_word.cdr()`.
     - Combine `new.tag()` and `new.data()` with preserved CDR code:
       `written_word = Word::new(cur_word.cdr(), new.tag(), new.data())`.
     - Write `written_word` to memory at `Address(loc.data())`.
     - Push `SYMBOL_T` (`Word::new(CdrCode::Next, DataType::Symbol, SYMBOL_T_ADDR)`).
  5. If mismatch:
     - Do not modify memory.
     - Push `NIL` (`Word::new(CdrCode::Next, DataType::Null, 0)`).

#### 5. `TAG` (`%tag`, Opcode `0o012` = `10` = `0x0A`)
- **Instruction Format**: 18-bit packed halfword.
- **Legal Operands**: `(lp fp sp pop signed)`.
- **Stack Effect**: `( obj -- tag )`.
- **Execution Contract**:
  1. Read `obj` from operand (or TOS if pop).
  2. Extract 6-bit DTP tag: `tag_num = (obj.tag_bits() & 0x3F) as u32`.
  3. Push `Word::new(CdrCode::Next, DataType::Fixnum, tag_num)` onto stack.

#### 6. `SET_TAG` (`%set-tag`, Opcode `0o327` = `215` = `0xD7`)
- **Instruction Format**: 18-bit packed halfword.
- **Legal Operands**: `(lp fp sp pop unsigned)` (`:needs-tos`).
- **Stack Effect**: `( val tag -- res )` (TOS is `val`, operand is `tag`).
- **Execution Contract**:
  1. `tag` must have `DataType::Fixnum`. If not, raise `one-operand-fixnum-type-error`.
  2. New tag is `DataType::from_bits((tag.data() & 0x3F) as u8)`.
  3. Update TOS: `self.state.tos = Word::new(self.state.tos.cdr(), new_tag, self.state.tos.data())`.
  4. Write updated TOS back to stack cache memory at `self.state.sp`.

#### 7. `DEREFERENCE` (`dereference`, Opcode `0o013` = `11` = `0x0B`)
- **Instruction Format**: 18-bit packed halfword.
- **Legal Operands**: `(lp fp sp pop signed)`.
- **Stack Effect**: `( var -- val )`.
- **Execution Contract**:
  1. Read `var` from operand (or pop from TOS).
  2. Inspect `var.tag()`:
     - `DataType::OneQForward` | `DataType::ElementForward` | `DataType::HeaderForward` | `DataType::ExternalValueCellPointer`:
       Read memory at `Address(var.data())` with data read cycle. Push read word.
     - `DataType::LogicVariable`:
       Convert to `ExternalValueCellPointer`: push `Word::new(CdrCode::Next, DataType::ExternalValueCellPointer, var.data())`.
     - Otherwise:
       Push `var` unchanged.

#### 8. `MERGE_CDR_NO_POP` (`%merge-cdr-no-pop`, Opcode `0o342` = `226` = `0xE2`)
- **Instruction Format**: 18-bit packed halfword.
- **Legal Operands**: `(lp fp sp)` (`:needs-tos`). Immediate mode is illegal.
- **Stack Effect**: `( a b -- )` in stack frame; TOS is unchanged.
- **Execution Contract**:
  1. Resolve operand memory address `op_addr = self.get_operand_address(inst)`.
  2. Read operand word `op_word = bus.read_word(op_addr)`.
  3. Extract CDR code from TOS: `cdr = self.state.tos.cdr()`.
  4. Construct updated word: `updated = Word::new(cdr, op_word.tag(), op_word.data())`.
  5. Write `updated` back to `op_addr`. TOS remains untouched.

#### 9. `SET_CDR_CODE_1` & `SET_CDR_CODE_2` (Opcodes `0o146` & `0o147`)
- **Instruction Format**: 18-bit packed halfword.
- **Legal Operands**: `(lp fp sp)` (`:tos-unchanged`). Immediate mode is illegal.
- **Stack Effect**: In-place modification of operand location.
- **Execution Contract**:
  1. Resolve operand address `op_addr = self.get_operand_address(inst)`.
  2. Read word `w = bus.read_word(op_addr)`.
  3. For `SET_CDR_CODE_1`: new CDR code is `CdrCode::Illegal` (1, `CDR-NIL`).
  4. For `SET_CDR_CODE_2`: new CDR code is `CdrCode::Normal` (2, `CDR-NORMAL`).
  5. Write updated word `Word::new(new_cdr, w.tag(), w.data())` back to `op_addr`.

---

### Group 2: Streaming BAR Block Operations

Ivory maintains 4 hardware Base Address Registers (`BAR0`..`BAR3`, stored in `IvoryCpu.bar[0..3]`).
Each BAR contains:
- `base: Address` (current physical or virtual stream word address)
- `active: bool`

#### 1. `BLOCK_0..3_READ` (Opcodes `0o120`–`0o123` = `80`–`83` = `0x50`–`0x53`)
- **Instruction Format**: 18-bit packed halfword.
- **Legal Operands**: `10-bit-immediate`.
- **Immediate Bitfield Layout**:
  - Bits `<9:6>`: Memory cycle type (0 = DataRead, etc.)
  - Bit `<5>`: `fixnum_only` flag
  - Bit `<4>`: `cdr_code_next` flag
  - Bit `<2>`: `no_increment` flag
- **Execution Contract**:
  1. Select register `bar_idx = (inst.opcode - op::BLOCK_0_READ) as usize`.
  2. Read word from memory: `val = bus.read_word(self.bar[bar_idx].base)`.
  3. If `(inst.raw & 32) != 0`: verify `val.tag() == DataType::Fixnum`. If not, trap `block-read-transport-and-fixnum-type-check`.
  4. If `(inst.raw & 4) == 0`: auto-increment stream address: `self.bar[bar_idx].base += 1`.
  5. If `(inst.raw & 16) != 0`: force CDR code to `CdrCode::Next`: `val = Word::new(CdrCode::Next, val.tag(), val.data())`.
  6. Push `val` onto stack.

#### 2. `BLOCK_0..3_WRITE` (Opcodes `0o030`–`0o033` = `24`–`27` = `0x18`–`0x1B`)
- **Instruction Format**: 18-bit packed halfword.
- **Legal Operands**: `(lp fp sp pop signed)` (`:tos-unchanged`).
- **Execution Contract**:
  1. Select `bar_idx = (inst.opcode - op::BLOCK_0_WRITE) as usize`.
  2. Read `val = self.read_operand(inst, bus)`.
  3. Write `val` to memory at `self.bar[bar_idx].base`.
  4. Increment stream address: `self.bar[bar_idx].base += 1`.
  5. TOS is unchanged (unless addressing mode was SP pop).

#### 3. `BLOCK_0..3_READ_SHIFT` (Opcodes `0o124`–`0o127` = `84`–`87` = `0x54`–`0x57`)
- **Instruction Format**: 18-bit packed halfword.
- **Legal Operands**: `10-bit-immediate`.
- **Execution Contract**:
  1. Read word from `self.bar[bar_idx].base`.
  2. Check fixnum if flag bit 5 set; increment address if flag bit 2 clear; force CDR-NEXT if flag bit 4 set.
  3. Execute ALU byte-shift operation using processor rotate latch and byte size/position controls.
  4. Push resulting word onto stack.

#### 4. `BLOCK_0..3_READ_TEST` (Opcodes `0o130`–`0o133` = `88`–`91` = `0x58`–`0x5B`)
- **Instruction Format**: 18-bit packed halfword.
- **Legal Operands**: `10-bit-immediate` (`:needs-tos`).
- **Execution Contract**:
  1. Read word `w = bus.read_word(self.bar[bar_idx].base)`.
  2. Read comparison operand from TOS `op2 = self.state.tos`.
  3. If bit 5 set, verify both are Fixnum.
  4. Perform active ALU operation and test condition code in `ALU_AND_ROTATE_CONTROL`.
  5. If condition evaluates to TRUE:
     - Branch to target PC read from stack at `SP - 1 word` (`stack-read2-disp iSP -8`).
  6. If condition evaluates to FALSE:
     - If bit 2 is clear, increment `self.bar[bar_idx].base += 1`.
     - Proceed sequentially to next instruction.

#### 5. `BLOCK_0..3_READ_ALU` (Opcodes `0o160`–`0o163` = `112`–`115` = `0x70`–`0x73`)
- **Instruction Format**: 18-bit packed halfword.
- **Legal Operands**: `(lp fp sp)` (`:tos-unchanged`).
- **Execution Contract**:
  1. Read word `mem_val = bus.read_word(self.bar[bar_idx].base)`.
  2. Read operand word `op_val` from stack frame address `op_addr`.
  3. Verify both `mem_val` and `op_val` are Fixnum.
  4. Increment `self.bar[bar_idx].base += 1`.
  5. Compute ALU operation on `(mem_val, op_val)` using `ALU_AND_ROTATE_CONTROL`.
  6. Write result data back to `op_addr` in stack frame. TOS is unchanged.

#### 6. `STACK_BLT` & `STACK_BLT_ADDRESS` (Opcodes `0o224` & `0o352`)
- **Instruction Format**: 18-bit packed halfword.
- **Legal Operands**: `(lp fp sp pop signed)` (`:needs-tos`).
- **Execution Contract**:
  1. Pop destination locative `dest_loc` from TOS.
  2. Read source locative `src_loc` from operand.
  3. Validate both destinations lie within active stack bounds:
     `stack_base <= dest_loc <= stack_top`.
  4. Number of words to transfer is `count = (self.state.sp.0 - src_loc.data()) + 1`.
  5. Transfer slice `[src..SP]` into `[dest..dest + count - 1]`.
  6. Update `self.state.sp = Address(dest_loc.data() + count - 1)`.

#### 7. `ALLOCATE_LIST_BLOCK` & `ALLOCATE_STRUCTURE_BLOCK` (Opcodes `0o311` & `0o315`)
- **Instruction Format**: 18-bit packed halfword.
- **Legal Operands**: `(lp fp sp pop unsigned)` (`:needs-tos`).
- **Stack Effect**: `( area size -- ptr )` (TOS is `area`, operand is `size`).
- **Execution Contract**:
  1. `size` must have `DataType::Fixnum`. If not, raise `%allocate-type-error`.
  2. Check allocation cache:
     - For List: compare `area` against `self.registers.read(LCAREA)`.
     - For Structure: compare `area` against `self.registers.read(SCAREA)`.
  3. If cache area matches and `size.data() <= remaining_cache_length`:
     - `remaining_length -= size.data()`.
     - Write remaining length back to `LCLENGTH` or `SCLENGTH`.
     - Fetch current allocation address `alloc_addr = self.registers.read(LCADDRESS/SCADDRESS)`.
     - Arm `BAR1`: `self.bar[1].base = Address(alloc_addr.data())`.
     - Update cache address: `new_alloc_addr = alloc_addr.data() + size.data()`.
     - Write `new_alloc_addr` back to `LCADDRESS/SCADDRESS`.
     - Write `alloc_addr` to TOS as return pointer.
  4. If cache miss or insufficient cache length:
     - Trap with `allocate-list-block` or `allocate-structure-block` exception so Lisp runtime can allocate a new memory quantum.

---

### Group 3: Type Predicates and Loop Conditionals

#### 1. `TYPE_MEMBER_0`..`7` (Opcodes `0o040`–`0o047` = `32`–`39` = `0x20`–`0x27`)
- **Instruction Format**: 18-bit packed halfword.
- **Legal Operands**: `12-bit-unsigned-immediate`.
- **Decoding Layout**:
  - `inst.opcode & 0o004`: Pop bit:
    - 0 (`0o040`..`0o043` = `TYPE_MEMBER_0`..`3`): Pop operand / overwrite TOS with result.
    - 1 (`0o044`..`0o047` = `TYPE_MEMBER_4`..`7`): No-pop / push result onto TOS.
  - `slice_index`: Bits `(inst.raw >> 8) & 0x0F` (a 4-bit nibble combining operand mode bits and opcode bits).
  - Shift amount: `shift = slice_index * 4`.
  - 8-bit byte mask: `byte_mask = (inst.raw & 0xFF) as u64`.
  - Full 64-bit type mask: `type_mask = byte_mask << shift`.
- **Execution Contract**:
  1. Extract DTP tag of TOS: `tag = (self.state.tos.tag_bits() & 0x3F) as usize`.
  2. Check membership: `matched = ((type_mask >> tag) & 1) != 0`.
  3. Result word: `res = if matched { Word::new(CdrCode::Next, DataType::Symbol, SYMBOL_T_ADDR) } else { Word::new(CdrCode::Next, DataType::Null, 0) }`.
  4. If pop bit == 0 (`TYPE_MEMBER_0..3`):
     - Overwrite TOS: `self.state.tos = res; bus.write_word(self.state.sp, res);`.
  5. If pop bit == 1 (`TYPE_MEMBER_4..7`):
     - Push result: `self.push_stack(bus, res);`.

#### 2. `UNSIGNED_LESSP` & `UNSIGNED_LESSP_NO_POP` (Opcodes `0o331` & `0o335`)
- **Instruction Format**: 18-bit packed halfword.
- **Legal Operands**: `(lp fp sp pop unsigned)` (`:needs-tos`).
- **Stack Effect**:
  - `UNSIGNED_LESSP`: `( a b -- bool )` (overwrites TOS with result).
  - `UNSIGNED_LESSP_NO_POP`: `( a b -- a bool )` (pushes result onto TOS).
- **Execution Contract**:
  1. Extract 32-bit payload: `a = self.state.tos.data() as u32`.
  2. Extract 32-bit payload from operand: `b = self.read_operand(inst, bus).data() as u32`.
  3. Evaluate unsigned comparison: `matched = a < b`.
  4. Result is `T` if `matched`, else `NIL`.
  5. For `UNSIGNED_LESSP`: overwrite TOS.
  6. For `UNSIGNED_LESSP_NO_POP`: push result onto stack.

#### 3. `LOOP_DECREMENT_TOS` (Opcode `0o175` = `125` = `0x7D`)
- **Instruction Format**: 18-bit packed halfword with 10-bit signed branch displacement.
- **Legal Operands**: `relative-pc` (`:needs-tos`).
- **Stack Effect**: `( count -- count-1 )`.
- **Execution Contract**:
  1. Verify `self.state.tos.tag() == DataType::Fixnum`. If not, raise `unary-arithmetic-operand-type-error`.
  2. Compute `new_count = self.state.tos.signed_data() - 1`.
  3. Write decremented value back to TOS:
     `self.state.tos = Word::new(CdrCode::Next, DataType::Fixnum, new_count as u32);`
     `bus.write_word(self.state.sp, self.state.tos);`
  4. If `new_count > 0`: take branch `self.apply_branch(inst_pc, inst.branch_displacement())`.
  5. If `new_count <= 0`: fall through to next instruction.

#### 4. `LOOP_INCREMENT_TOS_LESS_THAN` (Opcode `0o375` = `253` = `0xFD`)
- **Instruction Format**: 18-bit packed halfword with 10-bit signed branch displacement.
- **Legal Operands**: `relative-pc` (`:needs-tos`).
- **Stack Effect**: `( limit idx -- limit idx+1 )` (TOS is `idx`, TOS-1 is `limit`).
- **Execution Contract**:
  1. Verify `self.state.tos.tag() == DataType::Fixnum`. If not, raise `binary-arithmetic-operand-type-error`.
  2. Read limit from `self.state.sp - 1`: `limit_word = bus.read_word(self.state.sp - 1)`.
  3. Verify `limit_word.tag() == DataType::Fixnum`. If not, raise `binary-arithmetic-operand-type-error`.
  4. Compute `new_idx = self.state.tos.signed_data() + 1`.
  5. Write incremented index back to TOS:
     `self.state.tos = Word::new(CdrCode::Next, DataType::Fixnum, new_idx as u32);`
     `bus.write_word(self.state.sp, self.state.tos);`
  6. If `new_idx <= limit_word.signed_data()`: take branch `self.apply_branch(inst_pc, inst.branch_displacement())`.
  7. If `new_idx > limit`: fall through to next instruction.

---

### Group 4: List, Search, and Logic Variables

#### 1. `RGETF` (`rgetf`, Opcode `0o225` = `149` = `0x95`)
- **Instruction Format**: 18-bit packed halfword.
- **Legal Operands**: `(lp fp sp pop)` (`:needs-tos`).
- **Stack Effect**: `( key plist -- val tail )` or `( key plist -- nil nil )`.
- **Execution Contract**:
  1. TOS is property `key`, operand is `plist`.
  2. If `key` is a complex numeric type (bignum/flonum), trap to Lisp exception handler for full EQL semantics.
  3. Traverse `plist`:
     - If current sublist is NIL: write NIL to TOS, push NIL as 2nd return value.
     - Extract `prop_key = car(sublist)`. Extract `prop_cdr = cdr(sublist)`.
     - If `prop_key.tag() == key.tag() && prop_key.data() == key.data()` (EQ match):
       - If `prop_cdr` is NIL: odd-length plist trap!
       - Extract `prop_val = car(prop_cdr)`. Extract `tail = cdr(prop_cdr)`.
       - Write `prop_val` to TOS (1st value).
       - Push `tail` onto stack (2nd value).
       - Return.
     - If no match: step to `cddr(sublist)` and repeat.

#### 2. `MEMBER` (`member`, Opcode `0o226` = `150` = `0x96`)
- **Instruction Format**: 18-bit packed halfword.
- **Legal Operands**: `(lp fp sp pop)` (`:needs-tos`).
- **Stack Effect**: `( item list -- sublist/nil )`.
- **Execution Contract**:
  1. TOS is `item`, operand is `list`.
  2. If `item` is a complex numeric type, trap to Lisp exception handler.
  3. Loop down `list`:
     - If `list` is NIL: write NIL to TOS, return.
     - If `list` is not a cons cell (`tag != List`): raise `ListTypeException`.
     - Read `elt = car(list)`.
     - If `elt.tag() == item.tag() && elt.data() == item.data()`:
       Write current cons cell pointer `Word::new(CdrCode::Next, DataType::List, cur_addr)` to TOS, return.
     - Advance `list = cdr(list)`.

#### 3. `ASSOC` (`assoc`, Opcode `0o227` = `151` = `0x97`)
- **Instruction Format**: 18-bit packed halfword.
- **Legal Operands**: `(lp fp sp pop)` (`:needs-tos`).
- **Stack Effect**: `( item alist -- pair/nil )`.
- **Execution Contract**:
  1. TOS is `item`, operand is `alist`.
  2. If `item` is complex numeric type, trap to Lisp exception handler.
  3. Loop down `alist`:
     - If `alist` is NIL: write NIL to TOS, return.
     - Read `pair = car(alist)`.
     - If `pair` is NIL: skip to next element.
     - If `pair.tag() != DataType::List`: raise `assoc-list-element-not-list`.
     - Read `entry_key = car(pair)`.
     - If `entry_key.tag() == item.tag() && entry_key.data() == item.data()`:
       Write `pair` cons cell to TOS, return.
     - Advance `alist = cdr(alist)`.

#### 4. `UNIFY` (`unify`, Opcode `0o237` = `159` = `0x9F`)
- **Instruction Format**: 18-bit packed halfword.
- **Legal Operands**: `(lp fp sp pop signed)` (`:needs-tos :clobbers-tos`).
- **Stack Effect**: `( term1 term2 -- )`.
- **Execution Contract**:
  1. Pops `term1` from stack and reads `term2` from operand.
  2. In microcode/emulator: traps to Lisp unification exception handler `unify` (`InstructionExceptionInfo[0237]`), which performs recursive Robinson unification and trail binding management.

#### 5. `LOGIC_TAIL_TEST` (`logic-tail-test`, Opcode `0o014` = `12` = `0x0C`)
- **Instruction Format**: 18-bit packed halfword.
- **Legal Operands**: `(lp fp sp pop signed)`.
- **Stack Effect**: `( loc -- bool )`.
- **Execution Contract**:
  1. Read `loc` from operand.
  2. Inspect `loc.tag()`:
     - `DataType::List` | `DataType::ListInstance`: Push `NIL`.
     - `DataType::ExternalValueCellPointer`: Push `T`.
     - Otherwise: Trap with `logic-tail-test` exception.

#### 6. `PUSH_GLOBAL_LOGIC_VARIABLE` (`push-global-logic-variable`, Opcode `0o055` = `45` = `0x2D`)
- **Instruction Format**: 18-bit packed halfword.
- **Legal Operands**: `()` (0 args, 1 return).
- **Execution Contract**:
  1. Fetch structure stack pointer from `BAR2`: `addr = self.bar[2].base`.
  2. Construct self-referential external value cell:
     `evc = Word::new(CdrCode::Next, DataType::ExternalValueCellPointer, addr.as_u32())`.
  3. Write `evc` to memory at `addr`.
  4. Increment structure stack pointer: `self.bar[2].base += 1`.
  5. Push `evc` onto stack.

#### 7. `PUSH_LOCAL_LOGIC_VARIABLES` (`push-local-logic-variables`, Opcode `0o103` = `67` = `0x43`)
- **Instruction Format**: 18-bit packed halfword.
- **Legal Operands**: `(lp fp sp unsigned)`.
- **Stack Effect**: `( n -- lvar_1 ... lvar_n )`.
- **Execution Contract**:
  1. Read `n_word = self.read_operand(inst, bus)`.
  2. Verify `n_word.tag() == DataType::Fixnum`. If not, raise `one-operand-fixnum-type-error`.
  3. For each iteration `0..n`:
     - Allocate next stack slot: `self.state.sp += 1`.
     - Construct self-referential local logic variable:
       `lvar = Word::new(CdrCode::Next, DataType::LogicVariable, self.state.sp.as_u32())`.
     - Write `lvar` to stack at `self.state.sp`.
  4. Update `self.state.tos` to the last pushed word.

---

## 4. Gap Analysis: instruction.rs and cpu.rs

### Instruction Definitions (`crates/ivory-core/src/instruction.rs`)
| Opcode Group | Constants Present? | Mnemonics Present? | Branch Detection? | Notes |
|:---|:---:|:---:|:---:|:---|
| **Group 1** | Yes (all 10) | Yes (all 10) | N/A | All opcodes defined in `op::*` module |
| **Group 2** | Yes (all 24) | Yes (all 24) | N/A | All opcodes defined in `op::*` module |
| **Group 3** | Yes (all 12) | Yes (all 12) | Yes (`0o175`, `0o375`) | `is_branch_opcode` correctly includes 0o175 and 0o375 |
| **Group 4** | Yes (all 7) | Yes (all 7) | N/A | All opcodes defined in `op::*` module |

### CPU Dispatch Execution (`crates/xl1200-emu/src/cpu.rs`)
| Feature | Opcode(s) | Current State in cpu.rs | Required Fix / Implementation |
|:---|:---:|:---|:---|
| `ROT` | `0o220` | **Missing** | Add `op::ROT =>` in arithmetic section; 32-bit rotate with Fixnum validation |
| `LSH` | `0o221` | **Missing** | Add `op::LSH =>` in arithmetic section; 32-bit logical shift with zero padding |
| `ALU` | `0o214` | **Missing** | Add `op::ALU =>` dispatching via `AluSubprimitives` & `ALU_AND_ROTATE_CONTROL` |
| `STORE_CONDITIONAL` | `0o233` | **Missing** | Add atomic CAS matching tag/data, preserving CDR code, pushing T/NIL |
| `TAG` | `0o012` | **Missing** | Add `op::TAG =>`: extract low 6 bits of tag, push as Fixnum |
| `SET_TAG` | `0o327` | **Missing** | Add `op::SET_TAG =>`: replace TOS tag with operand Fixnum & 0x3F |
| `DEREFERENCE` | `0o013` | **Missing** | Add `op::DEREFERENCE =>`: chase forwarding pointers (`OneQ`, `EVC`, etc.) |
| `MERGE_CDR_NO_POP` | `0o342` | **Missing** | Add `op::MERGE_CDR_NO_POP =>`: in-place operand update with TOS CDR code |
| `SET_CDR_CODE_1/2` | `0o146`, `0o147` | **Missing** | Add `op::SET_CDR_CODE_1..=op::SET_CDR_CODE_2 =>`: in-place operand update |
| `BLOCK_0..3_READ` | `0o120`..`0o123` | **Bogus Stub** (lines 1209-1213) | Re-implement to read from `self.bar[n].base` using 10-bit immediate flags |
| `BLOCK_0..3_WRITE` | `0o030`..`0o033` | **Bogus Stub** (lines 1203-1207) | Re-implement to write to `self.bar[n].base`, incrementing address |
| `BLOCK_0..3_READ_SHIFT` | `0o124`..`0o127` | **Missing** | Implement reading from `self.bar[n].base` with rotate latch DPB |
| `BLOCK_0..3_READ_TEST` | `0o130`..`0o133` | **Missing** | Implement reading from `self.bar[n].base` with ALU condition branch |
| `BLOCK_0..3_READ_ALU` | `0o160`..`0o163` | **Missing** | Implement reading from `self.bar[n].base` with in-place operand ALU update |
| `STACK_BLT(_ADDRESS)` | `0o224`, `0o352` | **Missing** | Implement stack slice block transfer and `SP` update |
| `ALLOCATE_LIST/STRUCT` | `0o311`, `0o315` | **Missing** | Implement cache allocation via `LCAREA`/`SCAREA` or exception trap |
| `TYPE_MEMBER_0..7` | `0o040`..`0o047` | **Missing** | Implement 64-bit bitmap test on TOS tag with pop/no-pop dispatch |
| `UNSIGNED_LESSP(_NO_POP)` | `0o331`, `0o335` | **Missing** | Implement 32-bit unsigned comparison with pop/no-pop dispatch |
| `LOOP_DECREMENT_TOS` | `0o175` | **Incomplete** (lines 760-767) | Add `DataType::Fixnum` validation before decrementing |
| `LOOP_INCREMENT_TOS_LESS_THAN` | `0o375` | **Missing** | Implement index increment and branch on `idx <= limit` with Fixnum checks |
| `RGETF` | `0o225` | **Missing** | Implement plist search returning `(values val tail)` or `(values nil nil)` |
| `MEMBER` | `0o226` | **Missing** | Implement list traversal returning sublist or NIL |
| `ASSOC` | `0o227` | **Missing** | Implement alist traversal returning pair or NIL |
| `UNIFY` | `0o237` | **Missing** | Implement dispatch raising unification exception or Robinson unify |
| `LOGIC_TAIL_TEST` | `0o014` | **Missing** | Implement test on choice point tail tags |
| `PUSH_GLOBAL_LOGIC_VAR` | `0o055` | **Missing** | Implement structure stack allocation via `BAR2` |
| `PUSH_LOCAL_LOGIC_VARS` | `0o103` | **Missing** | Implement stack allocation of self-referential logic variables |

---

## 5. Edge Cases & Boundary Conditions

| # | Feature | Input Scenario | Expected / Observed Behavior |
|---|---------|----------------|------------------------------|
| 1 | `ROT` | `val = 0x8000_0000`, `count = 1` | Bit 31 rotates into bit 0 -> `0x0000_0001` (tag `Fixnum`). Does not sign extend. |
| 2 | `ROT` | `count = 35` | Masked to `35 & 0x1F = 3` bits left rotate. |
| 3 | `ROT` | Non-fixnum input | Traps with `two-operand-fixnum-type-error`. |
| 4 | `LSH` | `val = 0x8000_0000`, `shift = -1` | Logical right shift: high bit is 0 -> `0x4000_0000`. (Not arithmetic shift ASH). |
| 5 | `LSH` | `shift = 32` or `shift = -32` | Returns 0. |
| 6 | `STORE_CONDITIONAL` | Memory cell data matches, but memory tag != expected tag | Mismatch! Does NOT write, pushes `NIL`. |
| 7 | `STORE_CONDITIONAL` | Memory cell matches, but memory cell has CDR code `CdrCode::Jump` | Writes new value preserving `CdrCode::Jump` on the memory cell, pushes `T`. |
| 8 | `SET_TAG` | `tag = 100` | Truncated to `100 & 0x3F = 36` (`DataType::Instance`). |
| 9 | `MERGE_CDR_NO_POP` | Immediate mode addressing | Hardware fault / `illegal-operand`. Only `lp`, `fp`, `sp` valid. |
| 10 | `BLOCK_READ` | Bit 5 set, memory contains non-fixnum word | Traps with `block-read-transport-and-fixnum-type-check`. Address NOT incremented. |
| 11 | `BLOCK_READ` | Bit 2 set (`no-increment`) | Word is read and pushed, but `BAR[n].base` remains unchanged. |
| 12 | `BLOCK_READ_TEST` | Condition evaluates to true | Takes branch to PC found at `SP - 1 word`. Stream address is not incremented. |
| 13 | `STACK_BLT` | Destination address outside stack cache boundaries | Traps `stack-blt-type-error`. Stack is not corrupted. |
| 14 | `ALLOCATE_LIST_BLOCK` | Requested size exceeds `LCLENGTH` | Traps with `allocate-list-block` exception for Lisp heap quantum refill. |
| 15 | `TYPE_MEMBER_0` | TOS tag matches bit in mask | Overwrites TOS with `SYMBOL_T`. |
| 16 | `TYPE_MEMBER_4` | TOS tag matches bit in mask (`no-pop`) | Leaves TOS intact, pushes `SYMBOL_T` on top. |
| 17 | `UNSIGNED_LESSP` | `a = 0x0000_0001`, `b = 0xFFFF_FFFF` | `1 < 4294967295` is TRUE -> returns `T`. |
| 18 | `UNSIGNED_LESSP` | `a = 0xFFFF_FFFF`, `b = 0x0000_0001` | `4294967295 < 1` is FALSE -> returns `NIL`. |
| 19 | `LOOP_DECREMENT_TOS` | TOS contains 1 | Decrements to 0. `0 > 0` is false -> fall through to next instruction. |
| 20 | `LOOP_DECREMENT_TOS` | TOS contains Symbol or Locative | Traps `unary-arithmetic-operand-type-error`. |
| 21 | `LOOP_INCREMENT_TOS_LESS_THAN` | TOS contains 5, TOS-1 contains 5 | Increments to 6. `6 <= 5` is false -> fall through. |
| 22 | `RGETF` | Property found at end of list with no value | Odd-length plist error -> traps with exception. |
| 23 | `RGETF` | Key is Bignum or Float | Traps to Lisp exception handler for full Common Lisp `eql` comparison. |
| 24 | `ASSOC` | Element in alist is NIL | Skipped without error; continues traversal. |
| 25 | `ASSOC` | Element in alist is a Symbol | Traps `assoc-list-element-not-list`. |
| 26 | `PUSH_LOCAL_LOGIC_VARIABLES` | Count is 0 | No-op; 0 variables pushed. |

---

## 6. Rust Implementation Architecture & Stack Transition Contracts

### A. Subprimitives Integration
The implementation should leverage and extend `crates/xl1200-emu/src/subprimitives/`:
1. `AluSubprimitives::rot(val: u32, count: u32) -> u32`:
   ```rust
   #[inline(always)]
   pub fn rot(val: u32, count: u32) -> u32 {
       val.rotate_left(count & 0x1F)
   }
   ```
2. `AluSubprimitives::lsh(val: u32, shift: i32) -> u32`:
   ```rust
   #[inline(always)]
   pub fn lsh(val: u32, shift: i32) -> u32 {
       if shift >= 32 || shift <= -32 {
           0
       } else if shift >= 0 {
           val << (shift as u32)
       } else {
           val >> ((-shift) as u32)
       }
   }
   ```
3. Type Member 64-bit Mask Calculation:
   ```rust
   #[inline(always)]
   pub fn type_member_mask(inst_raw: u32) -> u64 {
       let slice = ((inst_raw >> 8) & 0x0F) as u32;
       let byte_mask = (inst_raw & 0xFF) as u64;
       byte_mask << (slice * 4)
   }
   ```

### B. BAR Stream Operations in `cpu.rs`
```rust
// BLOCK_0..3_WRITE
let bar_idx = (inst.opcode - op::BLOCK_0_WRITE) as usize;
let val = self.read_operand(inst, bus);
bus.write_word(self.bar[bar_idx].base, val);
self.bar[bar_idx].base += 1;

// BLOCK_0..3_READ
let bar_idx = (inst.opcode - op::BLOCK_0_READ) as usize;
let val = bus.read_word(self.bar[bar_idx].base);
if (inst.raw & 32) != 0 && val.tag() != DataType::Fixnum {
    return Err("block-read-transport-and-fixnum-type-check".into());
}
if (inst.raw & 4) == 0 {
    self.bar[bar_idx].base += 1;
}
let res = if (inst.raw & 16) != 0 {
    Word::new(CdrCode::Next, val.tag(), val.data())
} else {
    val
};
self.push_stack(bus, res);
```

### C. Atomic Store Conditional in `cpu.rs`
```rust
let old = self.pop_stack(bus);
let loc = self.pop_stack(bus);
if loc.tag() != DataType::Locative {
    return Err("operand-1-type-error: expected Locative".into());
}
let new_val = self.read_operand(inst, bus);
let cur = bus.read_word(Address(loc.data()));
if cur.data() == old.data() && cur.tag() == old.tag() {
    let to_write = Word::new(cur.cdr(), new_val.tag(), new_val.data());
    bus.write_word(Address(loc.data()), to_write);
    self.push_stack(bus, Word::new(CdrCode::Next, DataType::Symbol, SYMBOL_T_ADDRESS));
} else {
    self.push_stack(bus, Word::new(CdrCode::Next, DataType::Null, 0));
}
```

### D. List Operations Traversal Guard
For `MEMBER`, `ASSOC`, and `RGETF`:
1. Check if the searched item/key tag is non-immediate numeric (`tag == DataType::Bignum || tag == DataType::SingleFloat || tag == DataType::DoubleFloat || tag == DataType::BigRatio || tag == DataType::Complex`). If so, raise an exception or dispatch to Lisp EQL handler.
2. Limit traversal cycles to prevent infinite loops on circular lists (e.g. max 100,000 steps).
3. Handle CDR-NEXT, CDR-NORMAL, and CDR-NIL accurately using `bus.read_word`.
