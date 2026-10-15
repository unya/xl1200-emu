# Volume 2: Instruction Set Architecture (ISA), Stack Frames & Execution Semantics

**Target Platforms:** Symbolics XL1200 / XL1201 Workstation & UX1200S VMEbus Coprocessor  
**Primary Ground-Truth Sources:**
- `genera-original/sys.sct/i-sys/opdef.lisp` (All hardware `DEFOPCODE` definitions)
- `genera-original/sys.sct/i-compiler/i-instruction-set.lisp` (Compiler instruction & immediate format tables)
- `genera-original/sys.sct/i-compiler/disassemble.lisp` (Disassembler & fullword/halfword sequencing)
- `genera-original/sys.sct/i-sys/sysdef.lisp` & `genera-original/sys.sct/i-sys/sysdf1.lisp` (Trap vectors, ALU, frame headers)
- `I_Machine/I-Machine_Architecture_Specification.pdf` (Chapters 3–6: Instructions, Calling, Exceptions)

---

## 1. Instruction Stream Representation & PC Sequencing

Ivory compiled functions (`DTP-COMPILED-FUNCTION`, `#o34`) consist of a sequence of 40-bit words in virtual memory. Unlike conventional byte-addressed RISC or CISC processors, Ivory's Program Counter (`PC`) addresses **halfwords within 40-bit tagged words** using two dedicated PC data types:
- **`DTP-EVEN-PC` (`#o46`)**: Points to word `VMA` and selects the **Even** 18-bit halfword (`<17:0>`) or the full 40-bit word.
- **`DTP-ODD-PC` (`#o47`)**: Points to word `VMA` and selects the **Odd** 18-bit halfword (`<35:18>`).

Converting between a `(VMA, Phase)` pair and a linear halfword PC (`halfword_pc`) is defined by (`sysdef.lisp:240-265`):
$$\text{halfword\_pc} = (\text{VMA} \ll 1) \mid \begin{cases} 0 & \text{if } \text{tag} = \text{DTP-EVEN-PC } (\text{\#o46}) \\ 1 & \text{if } \text{tag} = \text{DTP-ODD-PC } (\text{\#o47}) \end{cases}$$

### 1.1 Three Classes of Words in an Instruction Stream

When the processor fetches the 40-bit word at `PC.vma`, it dispatches on the 6-bit `%%Q-DATA-TYPE` (`<37:32>`):

| Word Tag Range | Word Class | Execution & PC Advancement Semantics |
| :--- | :--- | :--- |
| **`#o60`..`#o77`** (`<37:36> == 11_2`) | **Packed Halfword Instructions** | Contains two 18-bit instructions: **Even** in `<17:0>` and **Odd** in `<35:18>` (note: bits `<35:32>` of the Odd opcode overlap the low 4 bits of `%%Q-DATA-TYPE`).<br>• At **`DTP-EVEN-PC`**: Executes `<17:0>`. If `CDR == 3` (`CDR-JUMP`), advances to `(PC.vma + 1, DTP-EVEN-PC)`. Otherwise advances to `(PC.vma, DTP-ODD-PC)`.<br>• At **`DTP-ODD-PC`**: Executes `<35:18>` and advances to `(PC.vma + 1, DTP-EVEN-PC)`. |
| **`#o50`..`#o57`** (`<37:35> == 101_2`) | **Fullword Call Starters** | Full 40-bit `StartCall` instruction (`DTP-CALL-COMPILED-EVEN`, `DTP-CALL-COMPILED-ODD`, `DTP-CALL-INDIRECT`, `DTP-CALL-GENERIC`, plus prefetch variants `#o54..#o57`). Valid only at `DTP-EVEN-PC`.<br>• Pushes the 2-word stack frame header (`continuation`, `control`) onto the control stack.<br>• Loads the target entry into `%REGISTER-CONTINUATION`, sets `CR.CALL-STARTED = 1`, and sets the pending value disposition/extra-arg state.<br>• **Advances sequentially to `(PC.vma + 1, DTP-EVEN-PC)`** so the caller can push arguments before executing `FinishCall`. |
| **`#o00`..`#o47`** | **Fullword Immediate Constants** | Embedded 40-bit constant (`DTP-FIXNUM`, `DTP-SYMBOL`, `DTP-LOCATIVE`, `DTP-NIL`, `DTP-LIST`, `DTP-SINGLE-FLOAT`, etc.) in the instruction stream (Except for word 0 of a function which is `DTP-HEADER-I`).<br>• Valid at `DTP-EVEN-PC` (normally tagged with `CDR-JUMP = 3`).<br>• The processor pushes the 40-bit word directly onto the top of the control stack with its `%%Q-CDR-CODE` cleared to `0` (`CDR-NEXT`), and advances to `(PC.vma + 1, DTP-EVEN-PC)`. |

### 1.2 Instruction Sequence Codes (`%%Q-CDR-CODE <39:38>`)

In compiled code streams (`disassemble.lisp:70-140`, `sysdef.lisp:740-746`):
- **`0` (`SEQUENCING-PC+1`)**: Both Even and Odd halfwords are valid instructions.
- **`1` (`SEQUENCING-FENCE` / `CDR-NIL`)**: Marks the boundary after the final instruction of a compiled function. Words starting after the fence contain the function's debug info (`DTP-LIST` / `DTP-SYMBOL`).
- **`2` (`SEQUENCING-PC-1`)**: Reserved sequence code.
- **`3` (`CDR-JUMP` / `SEQUENCING-PC-EVEN+2-ODD+3`)**: Indicates that this 40-bit word contains **only one** instruction (an Even halfword instruction in `<17:0>` whose Odd halfword is unused padding, or a 40-bit Fullword Call Starter / Constant). Sequential execution after the Even/fullword instruction skips the Odd phase and advances directly to `(PC.vma + 1, DTP-EVEN-PC)`.

---

## 2. Packed 18-Bit Instruction Formats & Addressing Modes

Every packed halfword instruction is 18 bits wide (`<17:0>` in Even phase, `<35:18>` in Odd phase), with an **8-bit opcode** in bits `<17:10>` (`%%INSTRUCTION-OPCODE = (byte 8 10.)`) and a **10-bit operand specifier** in bits `<9:0>`.

```
Format 1: Operand-from-Stack / Address-Operand
 17                 10 9     8 7                      0
+---------------------+-------+------------------------+
|     OPCODE (8b)     | MODE  |  OFFSET / IMMED8 (8b)  |
+---------------------+-------+------------------------+

Format 2: 10-Bit Immediate
 17                 10 9                              0
+---------------------+--------------------------------+
|     OPCODE (8b)     |      10-BIT IMMEDIATE (10b)    |
+---------------------+--------------------------------+

Format 3: 10-Bit Signed Branch Offset
 17                 10 9                              0
+---------------------+--------------------------------+
|     OPCODE (8b)     |  SIGNED HALFWORD OFFSET (10b)  |
+---------------------+--------------------------------+

Format 4: Function Entry Header Instruction (#o260..#o263)
 17                 10  9   8  7          4 3          0
+---------------------+---+---+------------+------------+
|  #o260..#o263 (8b)  |KLD|APL|  MAX-ARGS  |  MIN-ARGS  |
+---------------------+---+---+------------+------------+
```

### 2.1 Control Stack Addressing Modes (`Format 1`, `I-Machine Spec` pp. 83–84)

For instructions using the `operand-from-stack` or `address-operand` format:
1. If the instruction takes **multiple arguments** (e.g., binary operations `add`, `sub`, `rplaca`, `aref-1`, `aset-1`), the operand specified by bits `<9:0>` of the instruction is **always the LAST argument** of the operation.
2. Any preceding arguments (`arg1`, `arg2`, ...) are implicitly popped from the top of the control stack (`SP`).
3. **Evaluation Order Rule for `SP` Mode (`mode == 10_2`)**:
   - When `mode == 10_2` and `offset == 0` (**`SP-pop` mode**): The explicit last operand is popped from the top of the stack **first**, *before* any implicit stack arguments are popped!
     - *Example (`sub sp-pop` after pushing `A` then `B`)*: First `SP-pop` pops `B` as `arg2` (the subtrahend); next the implicit pop pops `A` as `arg1` (the minuend); finally `A - B` is pushed onto the stack.
   - When `mode == 10_2` and `offset != 0` (**`SP-relative` mode**): The effective stack address is computed relative to the value of `SP` **prior** to popping any implicit arguments:
     $$\text{EA} = \text{SP}_{\text{initial}} + \text{offset} - 255$$
     Thus `offset == 255` addresses `SP_initial` (`TOS`) without popping it, `offset == 254` addresses `SP_initial - 1`, and `offset == 1` addresses `SP_initial - 254`.

| `mode<9:8>` | Mnemonic | Effective Address (`EA`) / Operand Value | Valid for `address-operand`? |
| :---: | :--- | :--- | :---: |
| **`00`** | `FP\|offset` | `EA = FP + offset` (unsigned `0..255`) | **Yes** (`DTP-LOCATIVE` to `EA`) |
| **`01`** | `LP\|offset` | `EA = LP + offset` (unsigned `0..255`) | **Yes** (`DTP-LOCATIVE` to `EA`) |
| **`10`** (`offset > 0`) | `SP\|offset` | `EA = SP_initial + offset - 255` (`offset` in `1..255`) | **Yes** (`DTP-LOCATIVE` to `EA`) |
| **`10`** (`offset == 0`) | `SP-pop` | Pops `TOS` (`EA = SP_initial; SP--`) *before* implicit pops | **Illegal** (traps) |
| **`11`** | `Immediate` | `DTP-FIXNUM` with value `offset` (unsigned `0..255`, or sign-extended `-128..+127`, or shifted `(offset - 128) << 24` for `float-op`) | **Illegal** (traps) |

---

## 3. Complete 256-Opcode Master Reference (`#o000`–`#o377`)

Every opcode defined in `genera-original/sys.sct/i-sys/opdef.lisp` and `genera-original/sys.sct/i-compiler/i-instruction-set.lisp` is listed below.
- **Format Legend**:
  - `Stack (Uns)` / `Stack (Sgn)` / `Stack (Flt)`: Format 1 (`operand-from-stack`), where `mode=11` immediate is unsigned (`0..255`), signed (`-128..+127`), or float-shifted (`(imm-128)<<24`).
  - `AddrOp`: Format 1 (`address-operand`), computes `DTP-LOCATIVE` to stack slot (`FP|n`, `LP|n`, `SP|n`); `SP-pop` and `Immediate` are illegal.
  - `Imm10`: Format 2 (10-bit immediate in `<9:0>`).
  - `Branch10`: Format 3 (10-bit signed halfword branch offset in `<9:0>`).
  - `Entry10`: Format 4 (10-bit function entry descriptor in `<9:0>`).

### 3.1 List Function Operations (10 Instructions)

| Octal | Hex | Mnemonic | Format | Stack Contract (`Before -> After`) | Memory Cycles & Semantics |
| :---: | :---: | :--- | :--- | :--- | :--- |
| `#o000` | `0x00` | `car` | `Stack (Sgn)` | `(list) -> (car)` | Accepts `DTP-LIST`, `DTP-LOCATIVE`, `DTP-NIL` (-> `NIL`). Traps to software on `DTP-LIST-INSTANCE`. Performs `data-read` at `list.pointer`. |
| `#o001` | `0x01` | `cdr` | `Stack (Sgn)` | `(list) -> (cdr)` | Accepts `DTP-LIST`, `DTP-LOCATIVE`, `DTP-NIL` (-> `NIL`). For `DTP-LOCATIVE`, performs `data-read` at `loc.pointer`. For `DTP-LIST`, performs `cdr-read` at `list.pointer`:<br>• `CDR-NEXT (0)`: returns `DTP-LIST` with `list.pointer + 1`.<br>• `CDR-NIL (1)`: returns `DTP-NIL`.<br>• `CDR-NORMAL (2)`: performs `data-read` at `list.pointer + 1`.<br>• `CDR-ERROR (3)`: takes error pre-trap. |
| `#o140` | `0x60` | `set-to-car` | `AddrOp` | `() -> ()` (mutates `*EA`) | Reads `arg = *EA`, computes `car(arg)`, stores back into `*EA` preserving `*EA.cdr_code`. |
| `#o141` | `0x61` | `set-to-cdr` | `AddrOp` | `() -> ()` (mutates `*EA`) | Reads `arg = *EA`, computes `cdr(arg)`, stores back into `*EA` preserving `*EA.cdr_code`. |
| `#o142` | `0x62` | `set-to-cdr-push-car` | `AddrOp` | `() -> (car)` (mutates `*EA`) | Reads `arg = *EA`, stores `cdr(arg)` into `*EA` (preserving `*EA.cdr_code`), and pushes `car(arg)` (`CDR-NEXT`) onto stack. |
| `#o200` | `0x80` | `rplaca` | `Stack (Sgn)` | `(list, new_car) -> ()` | Pops `list`, fetches `new_car`. Accepts `DTP-LIST`, `DTP-LOCATIVE` (exception on `DTP-LIST-INSTANCE`). Performs `data-write` of `new_car` at `list.pointer` (preserving existing CDR code). |
| `#o201` | `0x81` | `rplacd` | `Stack (Sgn)` | `(list, new_cdr) -> ()` | Pops `list`, fetches `new_cdr`. For `DTP-LOCATIVE`, performs `data-write` at `loc.pointer`. For `DTP-LIST`, performs `cdr-read` at `list.pointer`: if `CDR-NORMAL (2)`, performs `data-write` at `list.pointer + 1`; if `CDR-NEXT (0)` or `CDR-NIL (1)`, takes instruction exception to allocate a 2-word cons cell and forward with `DTP-HEADER-FORWARD`. |
| `#o225` | `0x95` | `rgetf` | `Stack (Sgn)` | `(plist, indicator) -> (val, tail_or_nil)` | Searches property list `plist` using `eq` against `indicator`. Pushes 2 values: `(value,rest-plist)` if found, or `(NIL, NIL)` if `plist` reaches `NIL`. Checks preempt request each iteration. |
| `#o226` | `0x96` | `member` | `Stack (Sgn)` | `(item, list) -> (sublist_or_nil)` | Searches `list` for an element `eq` to `item`; pushes matching tail sublist or `NIL`. Checks preempt request each iteration. |
| `#o227` | `0x97` | `assoc` | `Stack (Sgn)` | `(key, alist) -> (cons_or_nil)` | Searches association list `alist` (skipping `NIL` elements) for a cons whose `car` is `eq` to `key`; pushes matching cons or `NIL`. |

### 3.2 Predicate Instructions (24 Instructions)

| Octal | Hex | Mnemonic | Format | Stack Contract | Semantics |
| :---: | :---: | :--- | :--- | :--- | :--- |
| `#o002` | `0x02` | `endp` | `Stack (Sgn)` | `(list) -> (T/NIL)` | Pushes `T` if `DTP-NIL`, `NIL` if `DTP-LIST` or `DTP-LIST-INSTANCE`; error trap on other types. |
| `#o007` | `0x07` | `ephemeralp` | `Stack (Sgn)` | `(obj) -> (T/NIL)` | Pushes `T` if `obj` is a pointer type whose address is in Ephemeral Space (`Zone 0`, `VMA<31:27> == 0`), else `NIL`. |
| `#o034` | `0x1C` | `zerop` | `Stack (Sgn)` | `(num) -> (T/NIL)` | Pushes `T` if numeric `num == 0` (or `0.0`), else `NIL`. |
| `#o035` | `0x1D` | `minusp` | `Stack (Sgn)` | `(num) -> (T/NIL)` | Pushes `T` if numeric `num < 0` (or `< 0.0`), else `NIL`. |
| `#o036` | `0x1E` | `plusp` | `Stack (Sgn)` | `(num) -> (T/NIL)` | Pushes `T` if numeric `num > 0` (or `> 0.0`), else `NIL`. |
| `#o040`..`#o043` | `0x20`..`0x23` | `type-member-0..3` | `Imm10` | `(obj) -> (T/NIL)` | Pops `obj`. Opcode bit `<0>` (`field` $F \in \{0..3\}$) and bits `<9:8>` select one of sixteen 4-type groups (`group = (opcode<1:0> << 2) \| immed<9:8>`); `immed<7:0>` is an 8-bit mask over 8 consecutive `DTP` values `(group * 4) .. (group * 4 + 7)`. Pushes `T` if `obj.data_type` bit is 1 in mask, else `NIL`. |
| `#o044`..`#o047` | `0x24`..`0x27` | `type-member-no-pop-0..3` | `Imm10` | `(obj) -> (obj, T/NIL)` | Same as `type-member-0..3`, but leaves `obj` on the stack beneath `T`/`NIL`. |
| `#o270` | `0xB8` | `equal-number` | `Stack (Flt)` | `(x, y) -> (T/NIL)` | Numeric `=` comparison (hardware handles Fixnum/SingleFloat; exception for other numeric combinations). |
| `#o271` | `0xB9` | `lessp` | `Stack (Flt)` | `(x, y) -> (T/NIL)` | Numeric `<` comparison (`x < y`). |
| `#o272` | `0xBA` | `greaterp` | `Stack (Flt)` | `(x, y) -> (T/NIL)` | Numeric `>` comparison (`x > y`). |
| `#o273` | `0xBB` | `eql` | `Stack (Flt)` | `(x, y) -> (T/NIL)` | `T` if `x` and `y` have identical 38-bit `DTP + POINTER` (and for `-0.0` vs `+0.0`, traps on extended numbers of same tag). |
| `#o274`..`#o277` | `0xBC`..`0xBF` | `equal-number-no-pop`, `lessp-no-pop`, `greaterp-no-pop`, `eql-no-pop` | `Stack (Flt)` | `(x, y) -> (x, T/NIL)` | Leaves `x` on stack and pushes `T` or `NIL`. |
| `#o300` | `0xC0` | `eq` | `Stack (Sgn)` | `(x, y) -> (T/NIL)` | Pushes `T` if `x` and `y` have identical 6-bit `data_type` and 32-bit `pointer` (`<37:0>`), else `NIL`. |
| `#o303` | `0xC3` | `logtest` | `Stack (Sgn)` | `(x, y) -> (T/NIL)` | Pushes `T` if `(x & y) != 0` for fixnums `x, y` (exception on bignums). |
| `#o304` | `0xC4` | `eq-no-pop` | `Stack (Sgn)` | `(x, y) -> (x, T/NIL)` | Same as `eq`, leaving `x` on stack. |
| `#o307` | `0xC7` | `logtest-no-pop` | `Stack (Sgn)` | `(x, y) -> (x, T/NIL)` | Same as `logtest`, leaving `x` on stack. |

### 3.3 Numeric & Bitwise Instructions (29 Instructions)

| Octal | Hex | Mnemonic | Format | Stack Contract | Semantics |
| :---: | :---: | :--- | :--- | :--- | :--- |
| `#o114` | `0x4C` | `unary-minus` | `Stack (Flt)` | `(x) -> (-x)` | Negates `x`. Takes exception if `x == -2^31` (overflow to bignum) or extended number. |
| `#o143` | `0x63` | `increment` | `AddrOp` | `() -> ()` (mutates `*EA`) | Increments fixnum/single-float at `*EA` by `1` (`1.0`), preserving `*EA.cdr_code`. |
| `#o144` | `0x64` | `decrement` | `AddrOp` | `() -> ()` (mutates `*EA`) | Decrements fixnum/single-float at `*EA` by `1` (`1.0`), preserving `*EA.cdr_code`. |
| `#o202` | `0x82` | `multiply` | `Stack (Flt)` | `(x, y) -> (x * y)` | Signed 32-bit multiply (or FP via coprocessor); traps on 32-bit signed overflow. |
| `#o203` | `0x83` | `quotient` | `Stack (Flt)` | `(x, y) -> (x / y)` | Floating-point / exact division. |
| `#o204` | `0x84` | `ceiling` | `Stack (Flt)` | `(x, y) -> (q, r)` | Pushes 2 values: `ceiling(x/y)` and remainder `r`. |
| `#o205` | `0x85` | `floor` | `Stack (Flt)` | `(x, y) -> (q, r)` | Pushes 2 values: `floor(x/y)` and remainder `r`. |
| `#o206` | `0x86` | `truncate` | `Stack (Flt)` | `(x, y) -> (q, r)` | Pushes 2 values: `truncate(x/y)` toward zero and remainder `r`. |
| `#o207` | `0x87` | `round` | `Stack (Flt)` | `(x, y) -> (q, r)` | Pushes 2 values: round-to-even `round(x/y)` and remainder `r`. |
| `#o210` | `0x88` | `remainder` | `Stack (Flt)` | `(x, y) -> (r)` | Pushes single value `rem(x, y)`. |
| `#o211` | `0x89` | `rational-quotient` | `Stack (Flt)` | `(x, y) -> (q)` | Exact rational division (produces fixnum or traps to create `DTP-SMALL-RATIO`/`DTP-BIG-RATIO`). |
| `#o212` | `0x8A` | `min` | `Stack (Flt)` | `(x, y) -> (min)` | Minimum of `x` and `y`. |
| `#o213` | `0x8B` | `max` | `Stack (Flt)` | `(x, y) -> (max)` | Maximum of `x` and `y`. |
| `#o214` | `0x8C` | `alu` | `Stack (Sgn)` | `(op1, op2) -> (res)` | Executes the 32-bit operation configured in `%REGISTER-ALU-AND-ROTATE-CONTROL` (`#o13`). |
| `#o215` | `0x8D` | `logand` | `Stack (Sgn)` | `(x, y) -> (x & y)` | 32-bit bitwise AND on fixnums (exception on bignums). |
| `#o216` | `0x8E` | `logxor` | `Stack (Sgn)` | `(x, y) -> (x ^ y)` | 32-bit bitwise XOR on fixnums (exception on bignums). |
| `#o217` | `0x8F` | `logior` | `Stack (Sgn)` | `(x, y) -> (x \| y)` | 32-bit bitwise inclusive OR on fixnums (exception on bignums). |
| `#o220` | `0x90` | `rot` | `Stack (Uns)` | `(val, count) -> (res)` | 32-bit left barrel rotation of fixnum `val` by `count & 31` bits. |
| `#o221` | `0x91` | `lsh` | `Stack (Sgn)` | `(val, count) -> (res)` | 32-bit logical shift of fixnum `val` by signed `count` (`>0` left, `<0` right zero-fill; `\|count\| >= 32` -> `0`). |
| `#o222` | `0x92` | `multiply-double` | `Stack (Sgn)` | `(x, y) -> (low, high)` | 64-bit signed product of 32-bit fixnums `x, y`: pushes unsigned `low<31:0>` then signed `high<63:32>`. |
| `#o223` | `0x93` | `lshc-bignum-step` | `Stack (Sgn)` | `(low, high, count) -> (res)` | Concatenates `<high:low>` (64 bits), shifts by `count` (`-32..+32`), pushes shifted 32-bit word. |
| `#o232` | `0x9A` | `ash` | `Stack (Sgn)` | `(val, count) -> (res)` | Arithmetic shift; traps on signed overflow when shifting left. |
| `#o310` | `0xC8` | `add` | `Stack (Flt)` | `(x, y) -> (x + y)` | Numeric addition (Fixnum/SingleFloat in hardware; traps on 32-bit overflow or mixed/extended types). |
| `#o311` | `0xC9` | `sub` | `Stack (Flt)` | `(x, y) -> (x - y)` | Numeric subtraction (`x - y`). |
| `#o312` | `0xCA` | `%32-bit-plus` | `Stack (Sgn)` | `(x, y) -> ((x+y) mod 2^32)` | Wrap-around 32-bit two's-complement addition (`DTP-FIXNUM`, never overflows). |
| `#o313` | `0xCB` | `%32-bit-difference` | `Stack (Sgn)` | `(x, y) -> ((x-y) mod 2^32)` | Wrap-around 32-bit two's-complement subtraction (`DTP-FIXNUM`, never overflows). |
| `#o314` | `0xCC` | `%add-bignum-step` | `Stack (Uns)` | `(c_in, x, y) -> (sum, c_out)` | Unsigned 32-bit full adder step: `sum = x + y + c_in`, pushes `sum<31:0>` and `carry_out (0/1)`. |
| `#o315` | `0xCD` | `%sub-bignum-step` | `Stack (Uns)` | `(b_in, x, y) -> (diff, b_out)` | Unsigned 32-bit full subtractor step: `diff = x - y - b_in`, pushes `diff<31:0>` and `borrow_out (0/1)`. |
| `#o316` | `0xCE` | `%multiply-bignum-step` | `Stack (Uns)` | `(x, y) -> (prod_lo, prod_hi)` | Unsigned $32 \times 32 \to 64$-bit multiply: pushes `prod<31:0>` and `prod<63:32>` as `DTP-FIXNUM`s. |
| `#o317` | `0xCF` | `%divide-bignum-step` | `Stack (Uns)` | `(div_lo, div_hi, d) -> (q, r)` | Unsigned $64 \div 32 \to (32, 32)$ division step. |

### 3.4 Data Movement & Stack Manipulation Instructions (10 Instructions)

| Octal | Hex | Mnemonic | Format | Stack Contract | Semantics |
| :---: | :---: | :--- | :--- | :--- | :--- |
| `#o100` | `0x40` | `push` | `Stack (Sgn)` | `() -> (val)` | Pushes operand onto stack with `CDR-NEXT` (`0`). |
| `#o101` | `0x41` | `push-n-nils` | `Stack (Uns)` | `() -> (nil * N)` | Pushes `N` copies of `DTP-NIL` (`CDR-NEXT`) onto the stack; checks stack overflow limit. |
| `#o102` | `0x42` | `push-address-sp-relative` | `Stack (Uns)` | `() -> (locative)` | Computes `VMA = SP_initial - operand - 1` and pushes `DTP-LOCATIVE` (`CDR-NEXT`). |
| `#o150` | `0x68` | `push-address` | `AddrOp` | `() -> (locative)` | Pushes a `DTP-LOCATIVE` (`CDR-NEXT`) pointing to the stack location `EA`. |
| `#o151` | `0x69` | `set-sp-to-address` | `AddrOp` | `(...) -> ()` | Sets `SP = EA`. `TOS` is invalid after. |
| `#o152` | `0x6A` | `set-sp-to-address-save-tos` | `AddrOp` | `(..., tos) -> (tos)` | Copies `TOS` into `*EA` (with `TOS`'s CDR code) and sets `SP = EA`. |
| `#o224` | `0x94` | `stack-blt` | `Stack (Sgn)` | `(src_ptr, dst_loc) -> ()` | Copies words on the control stack from `src_ptr` down to `SP` into `dst_loc`, adjusting `SP`. |
| `#o340` | `0xE0` | `pop` | `AddrOp` | `(tos) -> ()` (writes `*EA`) | Pops `TOS` from stack and writes full 40-bit word (including `TOS` CDR code) into `*EA`. |
| `#o341` | `0xE1` | `movem` | `AddrOp` | `(tos) -> (tos)` (writes `*EA`) | Copies `TOS` (including `TOS` CDR code) into `*EA` without popping `SP`. (`movem SP|255` makes `TOS` valid). |
| `#o352` | `0xEA` | `stack-blt-address` | `AddrOp` | `(src_loc) -> ()` | Block-copies stack words from `src_loc..SP` down to `EA`. |

### 3.5 Field Extraction & Byte Deposit Instructions (8 Instructions)

For `ldb`, `char-ldb`, `%p-ldb`, `%p-tag-ldb`, `dpb`, `char-dpb`, `%p-dpb`, and `%p-tag-dpb`, the 10-bit immediate (`Format 2`) encodes a byte specifier (`(byte size position)`):
- **`size - 1`**: Bits `<9:5>` (`(byte 5 5)`, representing `size = (immed<9:5> + 1)` in `1..32`).
- **`position`**: Bits `<4:0>` (`(byte 5 0)`, representing bit offset `0..31`).

| Octal | Hex | Mnemonic | Format | Stack Contract | Semantics |
| :---: | :---: | :--- | :--- | :--- | :--- |
| `#o170` | `0x78` | `ldb` | `Imm10` | `(int_val, [pos_override]) -> (field)` | Note: In Ivory, `ldb` pops `val` from stack (`operand-from-stack` is **not** used; `val` is at `TOS`). Wait: `ldb` extracts `(byte (s+1) p)` from `val<31:0>` and pushes unsigned `DTP-FIXNUM` (if `val` is bignum or `p+s > 32` on negative fixnum, handles sign extension / traps). |
| `#o171` | `0x79` | `char-ldb` | `Imm10` | `(char_val) -> (field)` | Verifies `char_val` is `DTP-CHARACTER` (`#o43`), extracts `(byte (s+1) p)` from `<31:0>`, pushes `DTP-FIXNUM`. |
| `#o172` | `0x7A` | `%p-ldb` | `Imm10` | `(ptr) -> (field)` | Performs `raw-read` (`11`) at `ptr.pointer`, extracts `(byte (s+1) p)` from `<31:0>`, pushes `DTP-FIXNUM`. |
| `#o173` | `0x7B` | `%p-tag-ldb` | `Imm10` | `(ptr) -> (field)` | Performs `raw-read` (`11`) at `ptr.pointer`, extracts `(byte (s+1) p)` from the **8-bit tag field `<39:32>`**, pushes `DTP-FIXNUM`. |
| `#o370` | `0xF8` | `dpb` | `Imm10` | `(new_byte, target_int) -> (res)` | Deposits low `(s+1)` bits of `new_byte` into `target_int` at bit `p`. |
| `#o371` | `0xF9` | `char-dpb` | `Imm10` | `(new_byte, target_char) -> (res_char)` | Deposits low `(s+1)` bits of `new_byte` into `DTP-CHARACTER` `target_char` at bit `p`, returning `DTP-CHARACTER`. |
| `#o372` | `0xFA` | `%p-dpb` | `Imm10` | `(new_byte, ptr) -> ()` | Performs `raw-read` at `ptr.pointer`, deposits `(s+1)` bits at `p` in `<31:0>` (preserving tag `<39:32>`), and writes back. |
| `#o373` | `0xFB` | `%p-tag-dpb` | `Imm10` | `(new_byte, ptr) -> ()` | Performs `raw-read` at `ptr.pointer`, deposits `(s+1)` bits at `p` in the **8-bit tag `<39:32>`** (preserving `<31:0>`), and writes back. |

### 3.6 Array & Fast-Array Operations (10 Instructions)

| Octal | Hex | Mnemonic | Format | Stack Contract | Semantics |
| :---: | :---: | :--- | :--- | :--- | :--- |
| `#o003` | `0x03` | `setup-1d-array` | `Stack (Sgn)` | `(array) -> (hdr, base_loc, len)` | Reads array header via `header-read` (`6`), pushes 3-word Fast Array Register descriptor (`array_header`, `base_data_locative`, `fixnum_length`). Traps to software on long/displaced arrays. |
| `#o004` | `0x04` | `setup-force-1d-array` | `Stack (Sgn)` | `(array) -> (hdr, base_loc, len)` | Like `setup-1d-array`, but forces any multi-dimensional/displaced array into a linear 1D fast-array descriptor via trap handler if needed. |
| `#o320` | `0xD0` | `aset-1` | `Stack (Uns)` | `(val, array, index) -> ()` | Stores `val` into 1D `array[index]`. Performs `header-read` at `array.pointer`, checks `0 <= index < short_length`, packs `val` according to `ARRAY-TYPE-FIELD`, and writes element. |
| `#o322` | `0xD2` | `aref-1` | `Stack (Uns)` | `(array, index) -> (val)` | Reads 1D `array[index]`. Performs `header-read` at `array.pointer`, checks `0 <= index < short_length`, reads and unpacks element (`DTP-FIXNUM`, `DTP-CHARACTER`, `T`/`NIL`, or `ART-Q` object). |
| `#o323` | `0xD3` | `aloc-1` | `Stack (Uns)` | `(array, index) -> (locative)` | Verifies `array` is `ART-Q` or `ART-Q-LIST` (`byte_packing == 0`, `element_type == OBJECT`), checks bounds, pushes `DTP-LOCATIVE` to `array.pointer + 1 + index`. |
| `#o324` | `0xD4` | `store-array-leader` | `Stack (Uns)` | `(val, array, index) -> ()` | Performs `header-read` at `array.pointer`, checks `0 <= index < leader_length`, performs `data-write` of `val` at `array.pointer - 1 - index`. |
| `#o326` | `0xD6` | `array-leader` | `Stack (Uns)` | `(array, index) -> (val)` | Performs `header-read` at `array.pointer`, checks `0 <= index < leader_length`, performs `data-read` at `array.pointer - 1 - index`. |
| `#o327` | `0xD7` | `aloc-leader` | `Stack (Uns)` | `(array, index) -> (locative)` | Performs `header-read` at `array.pointer`, checks `0 <= index < leader_length`, pushes `DTP-LOCATIVE` to `array.pointer - 1 - index`. |
| `#o350` | `0xE8` | `fast-aref-1` | `AddrOp` | `(index) -> (val)` | `EA` points to a 3-word Fast Array Register on the stack (`EA+0 = header`, `EA+1 = base_loc`, `EA+2 = length`). Pops `index`, checks `0 <= index < length`, reads/unpacks `base_loc[index]` without re-reading the array header from memory! |
| `#o351` | `0xE9` | `fast-aset-1` | `AddrOp` | `(val, index) -> ()` | Pops `index` and `val`, uses 3-word Fast Array Register at `EA..EA+2` to bounds-check and store `val` into `base_loc[index]`. |

### 3.7 Branch & Loop Instructions (19 Instructions, `Format 3`)

All branch instructions encode a **10-bit signed halfword offset** (`-512 .. +511` halfwords) in bits `<9:0>`.
- If the branch is **taken**, the new halfword PC is:
  $$\text{halfword\_pc}_{\text{target}} = \text{halfword\_pc}_{\text{branch}} + \text{sign\_extend\_10}(\text{immed10})$$
  (An offset of `0` is illegal as a short branch and triggers an instruction exception to perform a long branch).
- Conditional branches (`#o060..#o077`) test whether `TOS` is non-`NIL` (**True**, `TOS.data_type != DTP_NIL`) or `NIL` (**False**, `TOS.data_type == DTP_NIL`), and control how many words (`0`, `1`, or `2`) are popped from `SP` along the **Branch-Taken** vs. **Fall-Through (Else)** paths:

| Octal | Mnemonic | Condition | Pops if Taken | Pops if Not Taken (Else) |
| :---: | :--- | :---: | :---: | :---: |
| `#o060` | `branch-true` | `TOS != NIL` | 1 (`TOS`) | 1 (`TOS`) |
| `#o061` | `branch-true-else-extra-pop` | `TOS != NIL` | 1 (`TOS`) | 2 (`TOS`, `TOS-1`) |
| `#o062` | `branch-true-and-extra-pop` | `TOS != NIL` | 2 (`TOS`, `TOS-1`) | 1 (`TOS`) |
| `#o063` | `branch-true-extra-pop` | `TOS != NIL` | 2 (`TOS`, `TOS-1`) | 2 (`TOS`, `TOS-1`) |
| `#o064` | `branch-true-no-pop` | `TOS != NIL` | 0 | 0 |
| `#o065` | `branch-true-and-no-pop` | `TOS != NIL` | 0 | 1 (`TOS`) |
| `#o066` | `branch-true-else-no-pop` | `TOS != NIL` | 1 (`TOS`) | 0 |
| `#o067` | `branch-true-and-no-pop-else-no-pop-extra-pop` | `TOS != NIL` | 0 | 2 (`TOS`, `TOS-1`) |
| `#o070` | `branch-false` | `TOS == NIL` | 1 (`TOS`) | 1 (`TOS`) |
| `#o071` | `branch-false-else-extra-pop` | `TOS == NIL` | 1 (`TOS`) | 2 (`TOS`, `TOS-1`) |
| `#o072` | `branch-false-and-extra-pop` | `TOS == NIL` | 2 (`TOS`, `TOS-1`) | 1 (`TOS`) |
| `#o073` | `branch-false-extra-pop` | `TOS == NIL` | 2 (`TOS`, `TOS-1`) | 2 (`TOS`, `TOS-1`) |
| `#o074` | `branch-false-no-pop` | `TOS == NIL` | 0 | 0 |
| `#o075` | `branch-false-and-no-pop` | `TOS == NIL` | 0 | 1 (`TOS`) |
| `#o076` | `branch-false-else-no-pop` | `TOS == NIL` | 1 (`TOS`) | 0 |
| `#o077` | `branch-false-and-no-pop-else-no-pop-extra-pop` | `TOS == NIL` | 0 | 2 (`TOS`, `TOS-1`) |
| `#o174` | `branch` | Unconditional | 0 | — |
| `#o175` | `loop-decrement-tos` | Decrements `TOS`; branches if `TOS > 0` | 0 (mutates `TOS`) | 1 (pops `TOS` on exit) |
| `#o375` | `loop-increment-tos-less-than` | `TOS-1 += 1`; branches if `TOS-1 < TOS` | 0 (mutates `TOS-1`) | 2 (pops `TOS` and `TOS-1` on exit) |

### 3.8 Block Address Register (`BAR0`–`BAR3`) Instructions (20 Instructions)

The four Block Address Registers (`BAR0`..`BAR3`) support high-speed block memory scanning, copying, GC scavenging, and ALU bitblt loops. Opcode bits `<1:0>` select the BAR register $k \in \{0, 1, 2, 3\}$:

| Octal | Mnemonic | Format | Semantics |
| :---: | :--- | :--- | :--- |
| `#o030`..`#o033` | `%block-0..3-write` | `Stack (Sgn)` | Writes operand to memory at `BAR[k]` using `raw-write` (preserving/writing full 40-bit word), then increments `BAR[k].pointer += 1`. |
| `#o120`..`#o123` | `%block-0..3-read` | `Imm10` | Performs memory read at `BAR[k]` using cycle type `immed<9:6>`, pushes word (or keeps `TOS` if `no-pop`), optionally increments `BAR[k]` according to `immed<5:0>` options (`sysdef.lisp:876-889`). |
| `#o124`..`#o127` | `%block-0..3-read-shift` | `Imm10` | Like `%block-k-read`, passing the read word through the barrel shifter/byte extractor configured in `%REGISTER-ALU-AND-ROTATE-CONTROL`. |
| `#o130`..`#o133` | `%block-0..3-read-test` | `Imm10` | Reads word at `BAR[k]`, tests condition in `%REGISTER-ALU-AND-ROTATE-CONTROL`, conditionally stops or increments `BAR[k]`. |
| `#o160`..`#o163` | `%block-0..3-read-alu` | `AddrOp` | Reads word at `BAR[k]`, combines with `*EA` using `%REGISTER-ALU-AND-ROTATE-CONTROL`, stores into `*EA`, increments `BAR[k]`. |

### 3.9 Function Calling, Entry & Return Instructions (12 Halfword + 8 Fullword)

| Octal | Mnemonic | Format | Semantics |
| :---: | :--- | :--- | :--- |
| `#o010` | `start-call` | `Stack (Sgn)` | Pushes 2-word frame header (`continuation`, `control`), loads callable operand into `%REGISTER-CONTINUATION` (unpacking `DTP-LEXICAL-CLOSURE` if needed), sets `CR.CALL-STARTED = 1`. |
| `#o011` | `jump` | `Stack (Sgn)` | Transfers control directly to compiled function operand without pushing a new frame. |
| `#o012` | `more-stack-arguments` | `Stack (Uns)` | Appends additional list arguments onto the current stack frame during `apply` setup. |
| `#o050` | `locate-locals` | `Stack (Sgn)` | Sets `LP = SP + 1` (used after variable-length `&rest` arguments have been pushed on stack). |
| `#o052` | `generic-dispatch` | `Stack (Sgn)` | Performs hardware table-lookup dispatch for a `DTP-GENERIC-FUNCTION` call. |
| `#o053` | `message-dispatch` | `Stack (Sgn)` | Performs Flavor message dispatch using the instance's flavor mapping table. |
| `#o104` | `return-multiple` | `Imm10` | Returns $K$ values (located at top of stack) to caller according to `CR.VALUE-DISPOSITION`. |
| `#o105` | `return-kludge` | `Stack (Uns)` | Returns $K$ values from a trap/exception handler or lexpr frame, restoring caller frame and making `TOS` valid. |
| `#o106` | `take-values` | `Imm10` | Adjusts multiple returned values on stack to match the count expected by a `multiple-value-bind` caller. |
| `#o115` | `return-single` | `Imm10` | Returns 1 value (`TOS` or immediate `NIL`/`T` encoded in `immed10`) to caller, restoring `FP`, `LP`, `SP`, `CR`, and `PC` from the frame header at `FP[0..1]`. |
| `#o134` | `finish-call-n` | `Imm10` | Completes a call started by `StartCall`. Low 8 bits `immed<7:0>` encode **`(1 + nargs)`** (i.e. `N + 1`); bits `<9:8>` encode caller's `VALUE-DISPOSITION` (`0=EFFECT`, `1=VALUE`, `2=RETURN`, `3=MULTIPLE`). |
| `#o135` | `finish-call-n-apply` | `Imm10` | Like `finish-call-n`, but the final argument on the stack is a list of extra arguments (`CR.APPLY = 1`). |
| `#o136` | `finish-call-tos` | `Imm10` | Pops argument count `N` (`DTP-FIXNUM`) from `TOS`, then completes call with `N` arguments and disposition `immed<9:8>`. |
| `#o137` | `finish-call-tos-apply` | `Imm10` | Pops argument count `N` from `TOS`, then completes `apply` call with `N` arguments. |
| `#o176` | `entry-rest-accepted` | `Imm10` | Function prologue instruction for `&rest` functions (`min_args`, `max_args`); spreads or packages excess arguments into a CDR-coded list on the stack. |
| `#o177` | `entry-rest-not-accepted` | `Imm10` | Function prologue instruction for fixed/optional argument functions; verifies `min_args <= actual_args <= max_args` and pushes default `NIL`s for unsupplied `&optional` args. |
| `#o260`..`#o263` | `entry-header-0..3` | `Entry10` | First instruction of a compiled function (`Format 4`). Validates argument count and initializes `LP = FP + CR.ARGUMENT-SIZE`. |

### 3.10 Lexical Variable & Instance Variable Instructions (35 Instructions)

- **`push-lexical-var-0..7` (`#o020`..`#o027`)**: `Stack (Uns)` — Reads environment pointer `env` from operand, adds offset `(opcode & 7)`, performs `data-read`, and pushes value onto stack.
- **`pop-lexical-var-0..7` (`#o240`..`#o247`)**: `Stack (Uns)` — Pops `TOS` and performs `data-write` into `env + (opcode & 7)`.
- **`movem-lexical-var-0..7` (`#o250`..`#o257`)**: `Stack (Uns)` — Copies `TOS` (without popping) via `data-write` into `env + (opcode & 7)`.
- **`push-instance-variable` (`#o110`)**, **`pop-instance-variable` (`#o330`)**, **`movem-instance-variable` (`#o331`)**, **`push-address-instance-variable` (`#o111`)**: `Stack (Uns)` — Accesses an instance variable of `self` (`FP|2`) via the mapping table in `FP|3`.
- **`push-instance-variable-ordered` (`#o112`)**, **`pop-instance-variable-ordered` (`#o332`)**, **`movem-instance-variable-ordered` (`#o333`)**, **`push-address-instance-variable-ordered` (`#o113`)**: `Stack (Uns)` — Directly accesses slot `FP|2.pointer + 1 + offset` of an ordered instance without a mapping table lookup.
- **`%instance-ref` (`#o334`)**, **`%instance-set` (`#o335`)**, **`%instance-loc` (`#o336`)**: Direct indexed slot read, write, or locative creation on an instance.

### 3.11 Dynamic Binding, Catch/Unwind, Logic & Subprimitive Instructions (37 Instructions)

| Octal | Mnemonic | Format | Stack Contract & Semantics |
| :---: | :--- | :--- | :--- |
| `#o005` | `bind-locative` | `Stack (Sgn)` | `(locative) -> ()` — Binds cell at `locative` to its current value on `%REGISTER-BINDING-STACK-POINTER`, setting `CR.CLEANUP-BINDINGS = 1`. |
| `#o006` | `%restore-binding-stack` | `Stack (Sgn)` | `(new_bsp) -> ()` — Unbinds special variables from `%REGISTER-BINDING-STACK-POINTER` down to `new_bsp` using `bind-write`. |
| `#o107` | `unbind-n` | `Stack (Uns)` | `() -> ()` — Unbinds `N` bindings from the binding stack. |
| `#o236` | `bind-locative-to-value` | `Stack (Sgn)` | `(locative, new_val) -> ()` — Saves old value of `*locative` on binding stack (`bind-read`), writes `new_val` into `*locative` (`bind-write`), sets `CR.CLEANUP-BINDINGS = 1`. |
| `#o051` | `catch-close` | `Stack (Sgn)` | Pops a 4-word `catch-open` block from the stack and updates `%REGISTER-CATCH-BLOCK-LIST`. |
| `#o376` | `catch-open` | `Imm10` | Starts a `catch` or `unwind-protect` frame on the stack, linking it onto `%REGISTER-CATCH-BLOCK-LIST` and setting `CR.CLEANUP-CATCH = 1`. |
| `#o054` | `check-preempt-request` | `Imm10` | Checks `%REGISTER-PREEMPT-REGISTER`; if interrupt or sequence-break is pending and allowed by `CR.TRAP-MODE`, takes trap. |
| `#o056` | `no-op` | `Imm10` | No operation. |
| `#o057`, `#o377` | `%halt` | `Imm10` | Halts the Ivory processor (in FEP mode or hardware diagnostic halt). |
| `#o116` | `%memory-read` | `Imm10` | `(address) -> (word)` — Reads memory at `address.pointer` using cycle type `immed<9:6>` and options `immed<5:0>`. |
| `#o117` | `%memory-read-address` | `Imm10` | `(address) -> (final_locative)` — Follows forwarding pointers according to cycle type `immed<9:6>` and pushes the final resolved `DTP-LOCATIVE` without reading the final payload. |
| `#o145` | `%pointer-increment` | `AddrOp` | Increments the 32-bit `pointer` field of `*EA` by 1 (`+1 mod 2^32`), preserving `*EA`'s tag and CDR code. |
| `#o146` | `%set-cdr-code-1` | `AddrOp` | Sets `%%Q-CDR-CODE` of `*EA` to `1` (`CDR-NIL`). |
| `#o147` | `%set-cdr-code-2` | `AddrOp` | Sets `%%Q-CDR-CODE` of `*EA` to `2` (`CDR-NORMAL`). |
| `#o154` | `read-internal-register` | `Imm10` | `() -> (val)` — Pushes contents of internal register `immed<9:0>` onto stack. |
| `#o155` | `write-internal-register` | `Imm10` | `(val) -> ()` — Pops `TOS` and writes to internal register `immed<9:0>`. |
| `#o156`, `#o157` | `%coprocessor-read`, `%coprocessor-write` | `Imm10` | Reads/writes Weitek floating-point coprocessor register `immed<9:0>`. |
| `#o230` | `%pointer-plus` | `Stack (Sgn)` | `(ptr, offset) -> (new_ptr)` — Adds 32-bit `offset` to `ptr.pointer`, returning a word with `ptr.data_type` and `CDR-NEXT`. |
| `#o231` | `%pointer-difference` | `Stack (Sgn)` | `(ptr1, ptr2) -> (diff)` — Pushes `DTP-FIXNUM` `(ptr1.pointer - ptr2.pointer)`. |
| `#o233` | `store-conditional` | `Stack (Sgn)` | `(address, old_val, new_val) -> (T/NIL)` — Atomic read-modify-write (`data-read` locked + `data-write`): if `*address` is `eq` to `old_val`, stores `new_val` and pushes `T`; else leaves memory unchanged and pushes `NIL`. |
| `#o234` | `%memory-write` | `Stack (Sgn)` | `(address, val) -> ()` — Writes full 40-bit `val` (including its `CDR` code!) to `address.pointer` using a raw memory write. |
| `#o235` | `%p-store-contents` | `Stack (Sgn)` | `(address, val) -> ()` — Writes `val` to `address.pointer` using a `data-write` cycle (follows forwarding pointers and **preserves** target's existing CDR code). |
| `#o321` | `%allocate-list-block` | `Stack (Uns)` | `(area, size) -> (locative)` — Allocates `size` words from `%REGISTER-LIST-CACHE-*` if `area == LIST-CACHE-AREA` and `size <= LIST-CACHE-LENGTH` (decrementing length and advancing address); otherwise traps to software allocator. |
| `#o325` | `%allocate-structure-block` | `Stack (Uns)` | `(area, size) -> (locative)` — Allocates `size` words from `%REGISTER-STRUCTURE-CACHE-*` (or traps if cache miss). |
| `#o337` | `%set-tag` | `Stack (Uns)` | `(word, tag_fixnum) -> (new_word)` — Replaces 8-bit `%%Q-TAG <39:32>` of `word` with `tag_fixnum<7:0>`. |
| `#o342` | `%merge-cdr-no-pop` | `AddrOp` | Copies the 2-bit `%%Q-CDR-CODE` of `TOS` into `*EA` without popping `TOS`. |

---

## 4. Control Stack Frame Layout & Two-Phase Function Calling

### 4.1 Stack Frame Anatomy (`I-Machine Spec` Chapter 4, `istack.lisp`)

Every active call frame on the control stack begins with a **2-word Frame Header** at `FP + 0` and `FP + 1`, both marked with `CDR-ERROR` (`3`) so accidental list operations on a frame header immediately trap:

```
Higher Stack Addresses (Growth Direction ^)
+-------------------------------------------------------------------+
| Temporary / Expression Evaluation Stack                           | <-- SP (Top of Stack)
+-------------------------------------------------------------------+
| Local Variable M-1                                                |
| ...                                                               |
| Local Variable 0                                                  | <-- LP (Local Pointer = FP + CR.ARGUMENT-SIZE)
+-------------------------------------------------------------------+
| Argument N-1                                                      |
| ...                                                               |
| Argument 0                                                        |
| [Optional Extra Argument: Lexical Environment / Generic Datum]    | <-- FP + 2
+-------------------------------------------------------------------+
| Word 1: Saved Caller Control Register (DTP-FIXNUM, CDR = 3)       | <-- FP + 1
| Word 0: Saved Caller Return PC (DTP-EVEN-PC / DTP-ODD-PC, CDR=3)  | <-- FP + 0 (Frame Pointer)
+-------------------------------------------------------------------+
Lower Stack Addresses
```

### 4.2 Phase 1: `StartCall` (Fullword `#o50..#o57` or Halfword `start-call #o010`)
1. Pushes two words onto the stack (`SP += 2`):
   - `SP - 1`: Current `%REGISTER-CONTINUATION` (with `CDR = 3`).
   - `SP`: Current `%REGISTER-CONTROL-REGISTER` (`DTP-FIXNUM`, `CDR = 3`).
2. Resolves the target callable:
   - **`DTP-CALL-COMPILED-EVEN` (`#o50`, `#o54`)**: Target is `DTP-EVEN-PC` with the instruction's pointer field.
   - **`DTP-CALL-COMPILED-ODD` (`#o51`, `#o55`)**: Target is `DTP-ODD-PC` with the instruction's pointer field.
   - **`DTP-CALL-INDIRECT` (`#o52`, `#o56`)**: Performs `data-read` at the instruction's pointer VMA (e.g., symbol function cell `symbol + 2`) to obtain the callable object.
   - **`DTP-LEXICAL-CLOSURE` (`#o32`)**: Unpacks the 2-word closure at `callable.pointer`: performs `data-read` at `closure + 0` (`environment`) and `closure + 1` (`inner_function`), **pushes `environment` onto the stack (`SP += 1`) as an implicit first word after the frame header**, sets `CR.EXTRA-ARGUMENT = 1`, and uses `inner_function` as the callable target!
3. Stores the resolved target into `%REGISTER-CONTINUATION` and sets `CR.CALL-STARTED = 1`.
4. **Advances `PC` sequentially** to the caller's next instruction so argument expressions can be evaluated and pushed onto the stack.

### 4.3 Phase 2: `FinishCall` (`finish-call-n #o134`, `finish-call-tos #o136`, and `-apply` variants)
1. Determines argument count `N`:
   - For `finish-call-n` / `finish-call-n-apply`: `N = (immed10 & 0xFF) - 1` (since the low 8 bits encode **`1 + N`**).
   - For `finish-call-tos` / `finish-call-tos-apply`: Pops `DTP-FIXNUM` `N` from `TOS`.
2. Computes the new Frame Pointer:
   $$\text{new\_FP} = \text{SP} - N - \text{CR.EXTRA-ARGUMENT} - 1$$
   (which points directly to `Word 0` of the frame header pushed by `StartCall`).
3. Saves the caller's return PC (the instruction following `FinishCall`) into `new_FP[0]`, and updates `new_FP[1]` with the caller's `CR`.
4. Updates `CR`:
   - `CR.CALLER-FRAME-SIZE = new_FP - old_FP`
   - `CR.ARGUMENT-SIZE = SP - new_FP + 1` (equals $N + 2 + \text{extra\_arg}$)
   - `CR.VALUE-DISPOSITION = (immed10 >> 8) & 3`
   - `CR.APPLY = 1` if `-apply` variant, else `0`
   - `CR.CALL-STARTED = 0`, `CR.CLEANUP-BITS = 0`
5. Sets `FP = new_FP`, `LP = SP + 1`, and branches `PC` to `%REGISTER-CONTINUATION` (executing the callee's entry header instruction `#o260..#o263`).

---

## 5. Hardware Exception & Trap Vector Architecture

All hardware traps dispatch through a table in unmapped physical/wired memory (`Zone 31`):
- **Normal Trap Vector Base (`CR.TRAP-MODE != 3`)**: VMA **`#o37001000000` (`0xF8040000`)**, corresponding to physical RAM address `0x00040000` (`sysdef.lisp:1704`, `sysdf1.lisp:19-165`).
- **FEP Mode Trap Vector Base (`CR.TRAP-MODE == 3`, `TRAP-MODE-FEP`)**: VMA stored in **`%REGISTER-FEP-MODE-TRAP-VECTOR-ADDRESS` (`#o1024`)**.

### 5.1 Pre-Traps vs. Post-Traps (`sysdf1.lisp:19-165`)

| Trap Vector Offset (Octal) | Symbolic Name | Trap Class | Trigger Condition |
| :---: | :--- | :--- | :--- |
| `#o0000` | `%TRAP-VECTOR-FEP-MODE-RESTART` | Reset / Restart | FEP mode warm restart entry. |
| `#o0002` | `%TRAP-VECTOR-ARITHMETIC-INSTRUCTION-EXCEPTION` | Post-Trap | Extended numeric instruction exception base. |
| `#o0026` | `%TRAP-VECTOR-LOOP-INSTRUCTION-EXCEPTION` | Post-Trap | `loop-decrement-tos` / `loop-increment-tos-less-than` non-fixnum or overflow. |
| `#o0050` | `%TRAP-VECTOR-STACK-OVERFLOW` | Pre-Trap | `SP` exceeds `%REGISTER-CONTROL-STACK-LIMIT` (or `EXTRA-LIMIT`). |
| `#o0051` | `%TRAP-VECTOR-INSTRUCTION-TRAP` | Pre-Trap | Illegal instruction or unimplemented opcode trap. |
| `#o0052` | `%TRAP-VECTOR-ERROR` | Pre-Trap | Type check failure, `DTP-NULL` unbound read, bounds error, or `CDR-ERROR`. Passes `(microstate, VMA)`. |
| `#o0053` | `%TRAP-VECTOR-INTERRUPT` | Pre-Trap | External hardware interrupt pending in `%REGISTER-PREEMPT-REGISTER`. |
| `#o0054` | `%TRAP-VECTOR-TRACE` | Pre-Trap | Frame exit trace (`CR.TRAP-ON-EXIT-BIT`) or call/instruction trace. |
| `#o0055` | `%TRAP-VECTOR-PREEMPT-REQUEST` | Pre-Trap | Software sequence break (`PREEMPT-REQUEST` bit set at `check-preempt-request`). |
| `#o0056` | `%TRAP-VECTOR-LOW-PRIORITY-SEQUENCE-BREAK` | Pre-Trap | Low-priority scheduler sequence break. |
| `#o0057` | `%TRAP-VECTOR-HIGH-PRIORITY-SEQUENCE-BREAK` | Pre-Trap | High-priority scheduler sequence break. |
| `#o0060` | `%TRAP-VECTOR-MONITOR-TRAP` | Pre-Trap | Memory reference encountered `DTP-MONITOR-FORWARD` (`#o01`). |
| `#o0061` | `%TRAP-VECTOR-PAGE-NOT-RESIDENT` | Pre-Trap | Virtual page not found in PHT (`pht-lookup` reached end of collision chain). |
| `#o0062` | `%TRAP-VECTOR-PAGE-FAULT-REQUEST` | Pre-Trap | PHT entry matched VPN, but `%%PHT0-FAULT-REQUEST (<6>) == 1`. |
| `#o0063` | `%TRAP-VECTOR-PAGE-WRITE-FAULT` | Pre-Trap | Memory write cycle to a page with `%%PHT1-WRITE-PROTECT (<28>) == 1`. |
| `#o0064` | `%TRAP-VECTOR-UNCORRECTABLE-MEMORY-ERROR` | Pre-Trap | Double-bit uncorrectable ECC error on memory bus read. |
| `#o0065` | `%TRAP-VECTOR-BUS-ERROR` | Pre-Trap | Memory/VME/I-Bus timeout or bus fault. |
| `#o0066` | `%TRAP-VECTOR-DB-UNWIND-FRAME` | Pre-Trap | Frame return cleanup when `CR.CLEANUP-BINDINGS` or `CR.CLEANUP-CATCH` is set. |
| `#o0067` | `%TRAP-VECTOR-DB-UNWIND-CATCH` | Pre-Trap | Non-local `throw` unwinding across catch and binding frames. |
| `#o0070`..`#o0077` | `%TRAP-VECTOR-TRANSPORT-*` | Pre-Trap | GC oldspace reference read from memory when `%%PHT1-TRANSPORT-TRAP == 1`. |
| `#o0400 + opcode` | `%TRAP-VECTOR-INSTRUCTION-EXCEPTION-BASE` | Post-Trap | Instruction-specific software emulation post-trap for `opcode` (`#o000..#o377`). |
