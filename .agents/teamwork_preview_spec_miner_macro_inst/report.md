# Specification Report: Ivory Extended Macroinstruction Set (Milestone 1)

**Investigator**: Specification Miner  
**Date**: 2026-09-05  
**Target Architecture**: Symbolics Ivory (I-Machine) Processor Architecture  
**Primary Specification Sources**:
- OpenGenera 2.0 Canonical Instruction Definitions: `og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~`
- OpenGenera 2.0 Instruction Stream Disassembler: `og2/combined-release/sys.sct/i-compiler/disassemble.lisp.~60~`
- OpenGenera 2.0 Compiler Back-End & Byte Specifiers: `og2/combined-release/sys.sct/i-compiler/i-back-end.lisp.~371~`, `i-defs.lisp.~32~`
- OpenGenera 2.0 VLM Emulator Substrate: `linux-vlm/alpha-emulator/` (`ifuncom1.as`, `ifuncom2.as`, `ifunfext.as`, `ifunarra.as`, `ifunfcal.as`, `ifunmath.as`, `imacarra.lisp`, `imacmath.lisp`, `fcallmac.lisp`, `intrpmac.lisp`, `aihead.lisp`)
- VLM C Stubs: `linux-vlm/stub/ifuncom1.c`, `linux-vlm/stub/ifunfext.c`
- Native Ivory Emulator & Lexicon: `crates/ivory-core/src/instruction.rs`, `docs/instruction-set-lexicon.md`

---

## Executive Summary & Opcode Resolution

During authoritative specification mining across `opdef.lisp.~103~`, `xtranslat.lisp`, `instruction.rs`, and the Alpha VLM implementation, a critical disambiguation was identified regarding the opcode numbers provided in dispatch queries vs canonical Ivory ISA opcode numbering:

| Instruction | Dispatch Query Opcode | Canonical Ivory Opcode (Octal) | Canonical Opcode (Decimal) | Status / Role in Ivory Architecture |
|:---|:---:|:---:|:---:|:---|
| `Ldb` | `0o042` | **`0o170`** | `120` | Byte field extraction (`0o042` is `TypeMember2`) |
| `Dpb` | `0o043` | **`0o370`** | `248` | Byte field deposition (`0o043` is `TypeMember3`) |
| `CharLdb` | - | **`0o171`** | `121` | Character attribute bit extraction |
| `CharDpb` | - | **`0o371`** | `249` | Character attribute bit deposition |
| `Aref1` | `0o120` | **`0o312`** | `202` | 1D array element lookup (`0o120` is `Block0Read`) |
| `Aset1` | `0o121` | **`0o310`** | `200` | 1D array element mutation (`0o121` is `Block1Read`) |
| `Aloc1` | `0o122` | **`0o313`** | `203` | 1D array locative generation (`0o122` is `Block2Read`) |
| `Setup1DArray` | `0o124` | **`0o003`** | `3` | Cache 1D array descriptor (`0o124` is `Block0ReadShift`) |
| `ArrayLeader` | `0o125` | **`0o316`** | `206` | Read array leader slot (`0o125` is `Block1ReadShift`) |
| `StoreArrayLeader` | `0o126` | **`0o314`** | `204` | Mutate array leader slot (`0o126` is `Block2ReadShift`) |
| `AlocLeader` | - | **`0o317`** | `207` | Return locative to array leader slot |
| `ReturnMultiple` | `0o152` | **`0o104`** | `68` | Multi-value return to caller (`0o152` is `SetSpToAddressSaveTos`) |
| `ReturnSingle` | - | **`0o115`** | `77` | Single value return to caller |
| `TakeValues` | - | **`0o106`** | `70` | Caller multi-value count padding/pruning |
| `FinishCallN` | `0o154` | **`0o134`** | `92` | Finish function call frame (`0o154` is `ReadInternalRegister`) |
| `FinishCallNApply` | - | **`0o135`** | `93` | Finish call frame applying rest list |
| `Ceiling` | - | **`0o204`** | `132` | Division rounded towards $+\infty$, returns quotient & remainder |
| `Floor` | - | **`0o205`** | `133` | Division rounded towards $-\infty$, returns quotient & remainder |
| `Truncate` | - | **`0o206`** | `134` | Division rounded towards zero, returns quotient & remainder |
| `Round` | - | **`0o207`** | `135` | Division rounded to nearest even integer, returns quotient & remainder |
| `RationalQuotient`| - | **`0o211`** | `137` | Division returning exact quotient or trapping to Rational ratio |

---

## 1. Byte Field Operations Technical Specification

### 1.1 Operand Encoding: 10-Bit Immediate Byte Specifier
In Ivory 18-bit halfword instructions, field extraction/deposition instructions (`Ldb`, `Dpb`, `CharLdb`, `CharDpb`, `%PLdb`, `%PDpb`, `%PTagLdb`, `%PTagDpb`) do not use standard addressing modes. Instead, bits `<9:0>` are an immediate byte specifier:
- **Bits `<4:0>` (5 bits)**: Bit Position / Rotation:
  - For **Load** instructions (`Ldb`, `CharLdb`, `%PLdb`, `%PTagLdb`):
    The operand stores `rot = (32 - position) & 0x1F` (per `convert-l-to-i-byte-specifier` in `i-defs.lisp.~32~`: `(if load-instruction-p (- 32 pp) pp)`).
    Rotating left by $(32 - \text{position}) \pmod{32}$ shifts bit $\text{position}$ down to bit 0.
  - For **Deposit** instructions (`Dpb`, `CharDpb`, `%PDpb`, `%PTagDpb`):
    The operand stores `pos = position & 0x1F` ($0 \le \text{pos} \le 31$).
- **Bits `<9:5>` (5 bits)**: Field Size Minus 1 (`size - 1`):
  - Encodes field width $ss - 1$ ($0 \le \text{size}-1 \le 31$, representing width 1 to 32 bits).
  - Mask generation: `mask = (1 << size) - 1` (or in Alpha VLM: `~((-2) << (size - 1))`).

### 1.2 Instruction Contracts & Stack Dynamics

#### `Ldb` (Load Byte, Opcode `0o170`)
- **Inputs**:
  - `TOS`: Source word `from`. Must be `DataType::Fixnum` (`tag & 0x3F == 0o05`).
  - Instruction 10-bit operand: `rot` in `<4:0>`, `size - 1` in `<9:5>`.
- **Execution**:
  - `data = from.data()`
  - Left rotate `data` by `rot`: `val = ((data << rot) | (data >> (32 - rot))) & 0xFFFF_FFFF`
  - Mask: `mask = if size == 32 { 0xFFFF_FFFF } else { (1 << size) - 1 }`
  - `result = val & mask`
  - Stack top is updated in-place: `TOS = Word::new(CdrCode::Next, DataType::Fixnum, result)`
- **Signed vs Unsigned**:
  - `Ldb` is strictly **unsigned** and zero-extended.
- **Error Conditions**:
  - If `from.tag != DataType::Fixnum`, traps with `NumericTypeException` / `LdbException`.

#### `Dpb` (Deposit Byte, Opcode `0o370`)
- **Inputs**:
  - `SP[0]` (TOS): `target` word. Must be `DataType::Fixnum`.
  - `SP[-1]` (one below TOS): `new_value` word. Must be `DataType::Fixnum`.
  - Instruction 10-bit operand: `pos` in `<4:0>`, `size - 1` in `<9:5>`.
- **Execution**:
  - `mask = if size == 32 { 0xFFFF_FFFF } else { (1 << size) - 1 }`
  - `field = (new_value.data() & mask) << pos`
  - `cleared_target = target.data() & !(mask << pos)`
  - `result = cleared_target | field`
  - Stack pointer popped by 1 word: `SP = SP - 1`
  - Stack top receives: `*SP = Word::new(CdrCode::Next, DataType::Fixnum, result)`
- **Error Conditions**:
  - If `target.tag != DataType::Fixnum` or `new_value.tag != DataType::Fixnum`, traps with `NumericTypeException`.

#### `CharLdb` (Character Load Byte, Opcode `0o171`)
- **Inputs**:
  - `TOS`: Character word `ch`. Must have tag `DataType::Character` (`0o06`).
- **Execution**:
  - Extracts bitfield from character payload (e.g. character code, font number, shift/hyper/super bits).
  - Result pushed/overwritten to `TOS` as `DataType::Fixnum`.
- **Error Conditions**:
  - If `ch.tag != DataType::Character`, traps with `char-ldb-type-error` (`illegal-operand`).

#### `CharDpb` (Character Deposit Byte, Opcode `0o371`)
- **Inputs**:
  - `SP[0]` (TOS): `target` character. Must be `DataType::Character`.
  - `SP[-1]`: `new_value` integer. Must be `DataType::Fixnum`.
- **Execution**:
  - Deposits low `size` bits of `new_value` into `target` at `pos`.
  - Stack popped by 1.
  - Result written to `*SP` with tag **`DataType::Character`**.
- **Error Conditions**:
  - If `target.tag != DataType::Character` or `new_value.tag != DataType::Fixnum`, traps with `char-dpb-type-error`.

---

## 2. 1D Array & Sequence Operations Technical Specification

### 2.1 Memory Layout of Ivory Arrays
In Ivory, an array reference (`DataType::Array` or `DataType::String`) contains the address $A$ of the **Array Header**:
```text
Address          Word Tag            Payload / Content
-------          --------            -----------------
A - L            [Any Lisp Tag]      Array Leader Slot (L - 1)
...              ...                 ...
A - 2            [Any Lisp Tag]      Array Leader Slot 1
A - 1            [Any Lisp Tag]      Array Leader Slot 0
A                DataType::HeaderI   Array Header Word (32-bit bitfields)
A + 1            [Element Tag / Q]   Array Data Element 0
A + 2            [Element Tag / Q]   Array Data Element 1
...              ...                 ...
A + N            [Element Tag / Q]   Array Data Element (N - 1)
```

### 2.2 Array Header Word Bitfields (`DataType::HeaderI`)
From `linux-vlm/emulator/aihead.lisp`:
- **Bits `<14:0>` (15 bits)**: `ArrayLength` (`ArrayLengthMask = 0x7FFF = 32767`). Total element count for 1D arrays.
  - Bit `<14>`: `ArrayDisplacedBit` (if long prefix).
  - Bit `<13>`: `ArrayDiscontiguousBit`.
- **Bits `<22:15>` (8 bits)**: `ArrayLeaderLength` (`ArrayLeaderLengthFieldMask = 0xFF = 255`). Number of leader elements preceding header.
- **Bit `<23>` (1 bit)**: `ArrayLongPrefixBit`. If 1, indicates multidimensional, displaced, or complex array. If 0, simple 1D array.
- **Bit `<24>` (1 bit)**: `ArraySpare1`.
- **Bit `<25>` (1 bit)**: `ArrayNamedStructureBit`.
- **Bit `<26>` (1 bit)**: `ArrayListBit`.
- **Bits `<29:27>` (3 bits)**: `ArrayBytePacking` (`ArrayBytePackingMask = 0x7`):
  - `0`: 32-bit full words (1 element per word, ART-Q, fixnum, etc.)
  - `1`: 16-bit halfwords (2 elements per word)
  - `2`: 8-bit bytes (4 elements per word, ART-STRING, 8-bit bytes)
  - `3`: 4-bit nibbles (8 elements per word)
  - `4`: 2-bit crumbs (16 elements per word)
  - `5`: 1-bit booleans (32 elements per word, bit-vectors)
- **Bits `<31:30>` (2 bits)**: `ArrayElementType` (`ArrayElementTypeMask = 0x3`):
  - `0`: `ArrayElementTypeFixnum` (elements coerced to `DataType::Fixnum`)
  - `1`: `ArrayElementTypeCharacter` (elements coerced to `DataType::Character`)
  - `2`: `ArrayElementTypeBoolean` (elements returned as `NIL` or `T`)
  - `3`: `ArrayElementTypeObject` (general Lisp Q-types, preservation of tags)

### 2.3 Instruction Contracts

#### `Aref1` (Opcode `0o312`)
- **Inputs**: Array object on stack, Index from operand/stack.
- **Validation**:
  - Array tag must be `DataType::Array` or `DataType::String`.
  - Header word at array pointer must have tag `DataType::HeaderI`.
  - Bounds check: `0 <= index < ArrayLength`.
- **Element Extraction**:
  - If `BytePacking == 0`: word address is `header_addr + 1 + index`. Word loaded directly.
  - If `BytePacking > 0`:
    - Word index: `index >> BytePacking`
    - Word address: `header_addr + 1 + word_index`
    - Bit offset: `(index & ((1 << BytePacking) - 1)) * (32 >> BytePacking)`
    - Extracts `32 >> BytePacking` bits.
    - Tags: Character array produces `DataType::Character`; Fixnum array produces `DataType::Fixnum`; Boolean array produces `T` or `NIL`.

#### `Aset1` (Opcode `0o310`)
- **Inputs**: `new_value`, `array`, `index`.
- **Execution**: Validates bounds and array header. Mutates element at calculated position. For byte arrays, reads word, performs byte deposit (`DPB`), and writes back word.
- **Stack Effect**: Consumes all 3 operands; returns 0 values (`:clobbers-tos`).

#### `Aloc1` (Opcode `0o313`)
- **Inputs**: `array`, `index`.
- **Constraint**: Header must have `ArrayElementType == ArrayElementTypeObject` (`3`).
- **Error Behavior**: If `ArrayElementType != 3` (e.g. string or packed bit array), traps with `aloc-non-object-array`. Subword bits cannot have locative pointers!
- **Output**: Pushes `DataType::Locative` with address `header_addr + 1 + index`.

#### `Setup1DArray` (Opcode `0o003`)
- **Inputs**: Array object `arr` on TOS.
- **Stack Effect**: Pops `arr`, pushes **4 values** representing cached array register state:
  1. `Array`: Original array object (`DataType::Array` / `DataType::String`).
  2. `Control Word`: `DataType::Fixnum`, encoding byte packing in bits `<29:27>` and `AREVENTCOUNT` in bits `<21:0>`.
  3. `Storage Locative`: `DataType::Locative`, pointing to element 0 (`header_addr + 1`).
  4. `Length`: `DataType::Fixnum`, array length from header bits `<14:0>`.

#### `ArrayLeader` (Opcode `0o316`) & `StoreArrayLeader` (Opcode `0o314`) & `AlocLeader` (Opcode `0o317`)
- **Leader Addressing**:
  Leader slot $k$ is stored at physical address:
  $$\text{Target Address} = \text{Array Header Address} - k - 1$$
- **Bounds Check**:
  `0 <= index < LeaderLength` (where `LeaderLength` is extracted from header bits `<22:15>`). If out of bounds, traps `subscript-bounds-error`.
- `ArrayLeader`: Pushes word at $A - index - 1$.
- `StoreArrayLeader`: Writes `new_value` to $A - index - 1$, consumes operands, returns 0 values.
- `AlocLeader`: Pushes `DataType::Locative` pointing to $A - index - 1$.

---

## 3. Advanced Function Return & Calling Technical Specification

### 3.1 Function Call Frame Header Structure
When a function is called, the Ivory CPU allocates a call frame header on the stack:
- `FP + 0`: **Continuation**: Tag `DataType::EvenPc` or `DataType::OddPc` encoding return address `ret_pc`, with CDR code `CdrCode::Jump`.
- `FP + 1`: **Control Register**: Caller's saved 32-bit control register.

### 3.2 Control Register Bitfields & Value Disposition
From `aihead.lisp` and `fcallmac.lisp`:
- **Bits `<19:18>`**: `Value Disposition`:
  - `0` (`ValueDispositionEffect`): Caller ignores return values.
  - `1` (`ValueDispositionValue`): Caller expects exactly 1 return value.
  - `2` (`ValueDispositionReturn`): Tail call / pass-through return to caller's caller.
  - `3` (`ValueDispositionMultiple`): Caller expects multiple values (e.g. `multiple-value-bind`).
- **Bits `<17:9>`**: `CallerFrameSize`: Size of caller's stack frame in words (`(FP_new - FP_old) / 8`).
- **Bit `<17>` / `<14>`**: `Apply`: Set if call was initiated with an applied argument list.
- **Bits `<7:0>`**: `ArgumentSize`: Number of arguments passed (`(LP - FP) / 8`).

### 3.3 Instruction Dynamics

#### `ReturnMultiple` (Opcode `0o104`)
- **Inputs**:
  - $N$ values already pushed on stack: $V_0, V_1, \dots, V_{N-1}$.
  - $N$: Count of values returned (passed as 10-bit immediate operand or popped from stack as Fixnum).
- **Execution according to caller's Value Disposition**:
  1. `ValueDispositionEffect` ($0$): Frame abandoned. No values returned. Caller's `SP` remains at caller's original top.
  2. `ValueDispositionValue` ($1$): Frame abandoned.
     - If $N == 0$: Pushes `NIL` (`DataType::Nil`) to caller's stack.
     - If $N \ge 1$: Pushes $V_0$ (with CDR code cleared to `CdrNext`) to caller's stack.
  3. `ValueDispositionMultiple` ($3$): Frame abandoned.
     - Copies all $N$ values $V_0 \dots V_{N-1}$ to caller's stack.
     - **Pushes Fixnum $N$ on top of stack** (`(stack-push-fixnum N)`).
     - Net caller stack: $V_0, V_1, \dots, V_{N-1}, N$.
  4. `ValueDispositionReturn` ($2$): Frame abandoned, transferring values and returning upward to next continuation.

#### `TakeValues` (Opcode `0o106`)
- **Function**: Adjusts multiple values returned on the stack to match caller's expected count $M$.
- **Inputs**:
  - Immediate operand: $M$ (number of values expected).
  - `TOS`: $N$ (number of values provided by `ReturnMultiple`, popped from stack).
- **Execution**:
  - Let $\Delta = M - N$.
  - If $\Delta == 0$: Exact match, stack is already correct.
  - If $M < N$ (`takevalueslose`): Pops excess $(N - M)$ values: `SP = SP - (N - M)`.
  - If $M > N$ (`takevaluespad`): Pushes $(M - N)$ words of `DataType::Nil`.

#### `FinishCallN` (Opcode `0o134`) & `FinishCallNApply` (Opcode `0o135`)
- **Operand Format (10-bit immediate)**:
  - Bits `<7:0>`: `nargs_+1` ($N + 1$, where $N$ is argument count).
  - Bits `<9:8>`: `disposition` (0=Effect, 1=Value, 2=Return, 3=Multiple).
- **Execution (`finish-call-guts`)**:
  - Computes new `LP`: `SP + 1` (or `SP` if Apply).
  - Computes new `FP`: `SP - N` words.
  - Calculates `arg_size = (new_LP - new_FP)` and `caller_frame_size = (new_FP - old_FP)`.
  - Updates Control Register with `disposition`, `caller_frame_size`, and `arg_size`.
  - Updates continuation return PC to the next sequential instruction word.
  - Loads new `PC` from target function entry point and transfers control.

---

## 4. Specialized Arithmetic Technical Specification

### 4.1 Division & Remainder Operations
Ivory provides hardware division instructions matching Common Lisp rounding functions:
- `Quotient` (`0o203`): 2 inputs, 1 output (truncated quotient).
- `RationalQuotient` (`0o211`): 2 inputs, 1 output.
- `Ceiling` (`0o204`): 2 inputs, 2 outputs (`quotient`, `remainder`).
- `Floor` (`0o205`): 2 inputs, 2 outputs (`quotient`, `remainder`).
- `Truncate` (`0o206`): 2 inputs, 2 outputs (`quotient`, `remainder`).
- `Round` (`0o207`): 2 inputs, 2 outputs (`quotient`, `remainder`).

### 4.2 Mathematical Semantics & Stack Contracts
Let $a$ be the dividend (pushed earlier, `SP[-1]`), and $b$ be the divisor (TOS `SP[0]`):

| Instruction | Opcode | Inputs | Outputs | Quotient Definition ($q$) | Remainder Definition ($r = a - q \times b$) |
|:---|:---:|:---:|:---:|:---|:---|
| `Truncate` | `0o206` | $a, b$ | $q, r$ | $\operatorname{trunc}(a / b)$ (rounds towards 0) | $\operatorname{sign}(r) == \operatorname{sign}(a)$ (or 0) |
| `Floor` | `0o205` | $a, b$ | $q, r$ | $\lfloor a / b \rfloor$ (rounds towards $-\infty$) | $\operatorname{sign}(r) == \operatorname{sign}(b)$ (or 0) |
| `Ceiling` | `0o204` | $a, b$ | $q, r$ | $\lceil a / b \rceil$ (rounds towards $+\infty$) | $\operatorname{sign}(r) == -\operatorname{sign}(b)$ (or 0) |
| `Round` | `0o207` | $a, b$ | $q, r$ | Nearest integer; ties round to nearest **even** | $r = a - q \times b$ |
| `RationalQuotient` | `0o211` | $a, b$ | $q$ | Exact integer if $a \pmod b == 0$; else **traps** | None |

### 4.3 Type Handling & Exceptions
- **Fixnum / Fixnum**:
  - If $b == 0$: Traps with `divide-by-zero`.
  - If $a == \text{i32::MIN}$ and $b == -1$: 32-bit signed overflow; traps with `ArithmeticException` (bignum promotion).
  - Quotients are `DataType::Fixnum`. For two-value operations, remainder is `DataType::Fixnum`.
- **SingleFloat / DoubleFloat**:
  - Handles float contagion. Quotient returned as `DataType::Fixnum`, remainder returned as float matching divisor precision.
- **Bignum / Ratio / Complex**:
  - Traps via `BinaryArithmeticDivisionPrelude` (`NumericTypeException`) into Genera software math subsystem.

---

## Features Discovered

| # | Category | Feature | Description | Inputs | Outputs | Error Behavior | Discovered Via |
|---|----------|---------|-------------|--------|---------|----------------|----------------|
| 1 | Byte Field | `Ldb` (`0o170`) | Extract unsigned bitfield of specified size and position | `TOS`: Fixnum `from`; Operand: 10-bit byte specifier | `TOS`: Fixnum result | Traps `NumericTypeException` if `from` not Fixnum | `opdef.lisp`, `ifuncom1.as`, `i-defs.lisp` |
| 2 | Byte Field | `Dpb` (`0o370`) | Deposit bitfield into target integer word | `SP[0]`: Fixnum `target`, `SP[-1]`: Fixnum `new_value`; Operand: 10-bit specifier | Stack popped 1; `*SP`: Fixnum result | Traps `NumericTypeException` if either operand not Fixnum | `opdef.lisp`, `ifunfext.as` |
| 3 | Byte Field | `CharLdb` (`0o171`) | Extract character subfield (code, font, bits) | `TOS`: Character `ch`; Operand: 10-bit specifier | `TOS`: Fixnum result | Traps `char-ldb-type-error` if not Character | `opdef.lisp`, `ifunfext.as` |
| 4 | Byte Field | `CharDpb` (`0o371`) | Deposit bitfield into character word | `SP[0]`: Character `target`, `SP[-1]`: Fixnum `new_value`; Operand: 10-bit specifier | Stack popped 1; `*SP`: Character result | Traps `char-dpb-type-error` if tags invalid | `opdef.lisp`, `ifunfext.as` |
| 5 | Byte Field | `%PLdb` (`0o172`) | Memory-indirect bitfield load | `TOS`: Pointer/address; Operand: 10-bit specifier | `TOS`: Fixnum result | Traps memory fault or physical address error | `opdef.lisp`, `ifunfext.as` |
| 6 | Byte Field | `%PDpb` (`0o372`) | Memory-indirect bitfield deposit | `SP[0]`: Pointer, `SP[-1]`: Fixnum; Operand: 10-bit specifier | Consumes both; 0 values returned | Traps memory fault or type error | `opdef.lisp`, `ifunfext.as` |
| 7 | Array | `Aref1` (`0o312`) | 1D array element dereference with bounds check | `array` (Array/String), `index` (Fixnum) | `TOS`: element value | Traps `subscript-bounds-error` or array type error | `opdef.lisp`, `ifuncom1.as`, `imacarra.lisp` |
| 8 | Array | `Aset1` (`0o310`) | 1D array element mutation with bounds check | `new_value`, `array`, `index` | 0 values returned (`:clobbers-tos`) | Traps `subscript-bounds-error` or array type error | `opdef.lisp`, `ifuncom2.as`, `imacarra.lisp` |
| 9 | Array | `Aloc1` (`0o313`) | Return locative to array element at index | `array`, `index` (Fixnum) | `TOS`: `DataType::Locative` | Traps `aloc-non-object-array` if packed subword array | `opdef.lisp`, `ifunarra.as` |
| 10 | Array | `Setup1DArray` (`0o003`) | Preload 1D array descriptor into stack cache | `array` on TOS | 4 values: Array, ControlWord, StorageLocative, Length | Traps `setup-array-operand-not-array` | `opdef.lisp`, `ifunarra.as`, `imacarra.lisp` |
| 11 | Array | `ArrayLeader` (`0o316`) | Access array leader slot preceding header ($A - k - 1$) | `array`, `index` (Fixnum) | `TOS`: Leader slot word | Traps `subscript-bounds-error` if $k \ge \text{LeaderLength}$ | `opdef.lisp`, `ifunarra.as` |
| 12 | Array | `StoreArrayLeader` (`0o314`) | Mutate array leader slot preceding header ($A - k - 1$) | `array`, `value`, `index` (Fixnum) | 0 values returned (`:clobbers-tos`) | Traps `subscript-bounds-error` if $k \ge \text{LeaderLength}$ | `opdef.lisp`, `ifunarra.as` |
| 13 | Array | `AlocLeader` (`0o317`) | Return locative pointer to array leader slot | `array`, `index` (Fixnum) | `TOS`: `DataType::Locative` to $A - k - 1$ | Traps `subscript-bounds-error` | `opdef.lisp`, `ifunarra.as` |
| 14 | Array | `FastAref1` (`0o350`) | Fast unchecked 1D array read using cached register | `array`, `index` | `TOS`: element value | Assumes cached array register valid | `opdef.lisp`, `ifuncom2.as` |
| 15 | Array | `FastAset1` (`0o351`) | Fast unchecked 1D array write using cached register | `new_value`, `array`, `index` | 0 values returned | Assumes cached array register valid | `opdef.lisp`, `ifunarra.as` |
| 16 | Calling/Return | `ReturnMultiple` (`0o104`) | Complete multi-value return to caller frame | $N$ values on stack; operand: count $N$ | Transferred values (+ Fixnum $N$ if Multiple disposition) | Adjusts based on caller disposition; underflow check | `opdef.lisp`, `ifunfcal.as` |
| 17 | Calling/Return | `ReturnSingle` (`0o115`) | Fast single-value return to caller frame | 1 value on stack | Transferred single value | Discards or passes value per caller disposition | `opdef.lisp`, `ifunfcal.as` |
| 18 | Calling/Return | `TakeValues` (`0o106`) | Prune or pad multiple values returned from callee | $M$ expected (operand), $N$ returned (TOS) | Exactly $M$ values on stack | Pushes $(M - N)$ `NIL`s if too few; drops $(N - M)$ if too many | `opdef.lisp`, `ifunfcal.as` |
| 19 | Calling/Return | `FinishCallN` (`0o134`) | Complete function call frame with $N$ arguments | $N$ arguments on stack; 10-bit operand (nargs, disp) | Sets LP, FP, ControlRegister, jumps to callee | Traps stack overflow if stack cache exceeds limit | `opdef.lisp`, `ifuncom1.as`, `fcallmac.lisp` |
| 20 | Calling/Return | `FinishCallNApply` (`0o135`) | Complete function call frame applying rest list | Arguments + Rest list on stack; 10-bit operand | Sets LP, FP, sets cr.apply bit, jumps to callee | Traps if rest argument cannot be spread | `opdef.lisp`, `ifuncom1.as`, `fcallmac.lisp` |
| 21 | Arithmetic | `Truncate` (`0o206`) | Integer division rounded towards zero | `dividend`, `divisor` | `SP[-1]`: quotient, `SP[0]`: remainder | Traps `divide-by-zero`; traps overflow on `i32::MIN / -1` | `opdef.lisp`, `ifunmath.as`, `imacmath.lisp` |
| 22 | Arithmetic | `Floor` (`0o205`) | Integer division rounded towards $-\infty$ | `dividend`, `divisor` | `SP[-1]`: quotient, `SP[0]`: remainder | Traps `divide-by-zero`; traps overflow on `i32::MIN / -1` | `opdef.lisp`, `ifunmath.as`, `imacmath.lisp` |
| 23 | Arithmetic | `Ceiling` (`0o204`) | Integer division rounded towards $+\infty$ | `dividend`, `divisor` | `SP[-1]`: quotient, `SP[0]`: remainder | Traps `divide-by-zero`; traps overflow on `i32::MIN / -1` | `opdef.lisp`, `ifunmath.as`, `imacmath.lisp` |
| 24 | Arithmetic | `Round` (`0o207`) | Integer division rounded to nearest even | `dividend`, `divisor` | `SP[-1]`: quotient, `SP[0]`: remainder | Traps `divide-by-zero`; traps overflow on `i32::MIN / -1` | `opdef.lisp`, `ifunmath.as`, `imacmath.lisp` |
| 25 | Arithmetic | `RationalQuotient` (`0o211`) | Exact quotient or ratio trap | `dividend`, `divisor` | `TOS`: exact integer quotient | Traps `divide-by-zero`; traps `RatioTrap` if inexact | `opdef.lisp`, `ifunmath.as`, `imacmath.lisp` |

---

## Edge Cases

| # | Feature | Input | Observed Behavior |
|---|---------|-------|-------------------|
| 1 | `Ldb` | `size = 32`, `position = 0` | Extracts all 32 bits of fixnum data payload without truncation or overflow. |
| 2 | `Ldb` | `from` has non-Fixnum tag (e.g. `DataType::List`) | Traps immediately with `NumericTypeException` without modifying stack or memory. |
| 3 | `Ldb` | `position + size > 32` | Bitfield wraps around circularly through left rotation, matching Ivory hardware barrel shifter behavior. |
| 4 | `Dpb` | `new_value` larger than `size` bits | Higher bits of `new_value` are masked off (`new_value & ((1 << size) - 1)`), depositing only the specified field. |
| 5 | `CharDpb` | `target` has tag `DataType::Fixnum` | Traps with `char-dpb-type-error`; `CharDpb` requires `DataType::Character` target. |
| 6 | `CharLdb` | `ch` has tag `DataType::Character` | Always returns result with tag `DataType::Fixnum`. |
| 7 | `Aref1` | `index == ArrayLength` | Traps `subscript-bounds-error` (unsigned comparison `index < length`). |
| 8 | `Aref1` | `index < 0` (negative fixnum) | Traps `subscript-bounds-error` due to unsigned interpretation of index (`CMPULT`). |
| 9 | `Aref1` | Packed string (`BytePacking == 2`), index = 3 | Calculates word offset 0, extracts bits `<31:24>`, returns `DataType::Character`. |
| 10 | `Aloc1` | Packed string or bit-vector array | Traps `aloc-non-object-array`. Only arrays with element type `ArrayElementTypeObject` support locatives. |
| 11 | `ArrayLeader` | `index == 0` | Reads slot at `ArrayHeaderAddress - 1`. |
| 12 | `ArrayLeader` | `index >= LeaderLength` | Traps `subscript-bounds-error`. |
| 13 | `Setup1DArray`| Non-array object on stack | Traps with `setup-array-operand-not-array`. |
| 14 | `ReturnMultiple` | $N = 0$, caller expects single value (`ValueDispositionValue`) | Pushes `DataType::Nil` onto caller stack. |
| 15 | `ReturnMultiple` | $N = 3$, caller expects multiple values (`ValueDispositionMultiple`) | Pushes $V_0, V_1, V_2$, followed by Fixnum `3` on top of stack. |
| 16 | `ReturnMultiple` | Caller expects effect only (`ValueDispositionEffect`) | Abandons frame without copying any values; caller stack pointer remains unchanged. |
| 17 | `TakeValues` | Caller expects $M = 3$, callee returned $N = 1$ | Leaves $V_0$, pushes 2 `DataType::Nil` words onto stack. |
| 18 | `TakeValues` | Caller expects $M = 1$, callee returned $N = 3$ | Retains $V_0$, pops $V_1, V_2$ from stack (`SP = SP - 2`). |
| 19 | `Floor` / `Truncate` | Divisor is 0 | Traps with `divide-by-zero`. |
| 20 | `Truncate` | `dividend = -7`, `divisor = 3` | Quotient = `-2`, Remainder = `-1`. |
| 21 | `Floor` | `dividend = -7`, `divisor = 3` | Quotient = `-3`, Remainder = `+2` ($\text{sign}(r) == \text{sign}(\text{divisor})$). |
| 22 | `Ceiling` | `dividend = -7`, `divisor = 3` | Quotient = `-2`, Remainder = `-1`. |
| 23 | `Round` | `dividend = 5`, `divisor = 2` | Halfway ($2.5$): rounds to nearest even integer $\rightarrow$ Quotient = `2`, Remainder = `+1`. |
| 24 | `Round` | `dividend = 7`, `divisor = 2` | Halfway ($3.5$): rounds to nearest even integer $\rightarrow$ Quotient = `4`, Remainder = `-1`. |
| 25 | `RationalQuotient` | `dividend = 7`, `divisor = 3` | Inexact division: traps to runtime to construct `DTP-RATIO`. |
| 26 | `Truncate` | `dividend = i32::MIN`, `divisor = -1` | Two's complement integer overflow: traps with `ArithmeticException` for bignum promotion. |
