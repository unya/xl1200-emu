# Symbolics Ivory Macroinstruction Set Lexicon

This document provides a comprehensive technical lexicon of the instruction set architecture for the Symbolics Ivory processor (I-Machine), derived from the *I-Machine Architecture Specification* (Chapter 3 and Appendix F), cross-referenced with `crates/ivory-disasm` and `linux-vlm/translator/xtranslat.lisp`.

---

## 1. Instruction Formats & Word Packing

Ivory instructions are represented in 40-bit tagged words:
- Bits `<39:38>`: CDR Code (controls instruction sequencing and prefetching).
- Bits `<37:32>`: Data Type tag.
- Bits `<31:0>`: Instruction payload or address.

```text
+----------+------------+-------------------------------------------------------+
| CDR (2)  |  DTP (6)   | Payload / Address / Packed Instructions (32)          |
+----------+------------+-------------------------------------------------------+
    39   38  37        32 31                                                   0
```

### 1.1 Instruction Classes

1. **Full-Word Call Instructions** (`0o50` .. `0o57`):
   Contains a single instruction initiating a function call. The 32-bit payload directly specifies the function or entry target address.
   - `0o50`: `CallCompiledEven`
   - `0o51`: `CallCompiledOdd`
   - `0o52`: `CallIndirect`
   - `0o53`: `CallGeneric`
   - `0o54`: `CallCompiledEvenPrefetch`
   - `0o55`: `CallCompiledOddPrefetch`
   - `0o56`: `CallIndirectPrefetch`
   - `0o57`: `CallGenericPrefetch`

2. **Full-Word Entry Instructions**:
   Special `dtp-packed-instruction` word at function entry encoding required, optional, and rest argument bounds.

3. **Full-Word Constants & Value Cells**:
   Any standard Lisp object reference encountered in the instruction stream is treated as an immediate constant pushed directly onto the control stack (e.g. `dtp-fixnum`, `dtp-symbol`, `dtp-list`, `dtp-character`). `dtp-external-value-cell-pointer` fetches and pushes the contents of the addressed cell.

4. **Packed Half-Word Instructions** (`0o60` .. `0o77`):
   The primary execution format. Each 40-bit word contains **two 18-bit instructions**:
   - **Even Halfword**: Bits `<35:18>`
   - **Odd Halfword**: Bits `<17:0>`

```text
 39 38 37    36 35                                18 17                                 0
+-----+--------+------------------------------------+------------------------------------+
| CDR | DTP-PI |       Even Instruction (18b)       |       Odd Instruction (18b)        |
+-----+--------+------------------------------------+------------------------------------+
```

### 1.2 CDR-Code Instruction Sequencing

The 2-bit CDR code of an instruction word controls program counter (PC) progression:

| CDR Code | Binary | Name | PC Increment | Behavioral Semantics |
|:---:|:---:|:---|:---:|:---|
| `0` | `00_2` | `cdr-next` | **+1** | Normal straightline execution (Even $\rightarrow$ Odd $\rightarrow$ next word Even). |
| `1` | `01_2` | `cdr-nil` | *Illegal* | Execution fence; marks the end of a compiled function. Traps if executed. |
| `2` | `10_2` | `cdr-normal` | **-1** | Used on constants following an even instruction to adjust PC back. |
| `3` | `11_2` | `cdr-jump` | **+2 / +3** | Prefetch/constant skip: skips trailing constant words without requiring a NoOp. |

---

## 2. Half-Word Addressing Modes

Each 18-bit halfword instruction is divided into a 10-bit instruction/opcode field and an 8-bit operand or 10-bit immediate field:

```text
 17         10 9   8 7                                      0
+-------------+-----+----------------------------------------+
| Opcode (8b) | Mode|          Operand Specifier (8b)        |
+-------------+-----+----------------------------------------+
```

Bits `<9:8>` select one of four addressing modes:

| Mode Bits | Mode Name | Syntax | Effective Address / Value |
|:---:|:---|:---|:---|
| `00_2` (0) | **Frame Pointer** | `FP[n]` | References argument / frame slot at `FP + n` ($0 \le n \le 255$). |
| `01_2` (1) | **Local Pointer** | `LP[n]` | References local variable at `LP + n` ($0 \le n \le 255$). |
| `10_2` (2) | **Stack / POP** | `POP` or `SP[-n]` | If $n = 0$: **`POP`** (pops top of stack).<br>If $n > 0$: **`SP[n - 255]`** (stack offset relative to SP). |
| `11_2` (3) | **Immediate / Dest** | `IMM[n]` / `DEST[d]` | For branch instructions: 10-bit signed branch displacement.<br>For other instructions: 8-bit/10-bit unsigned immediate value. |

---

## 3. Instruction Categorical Lexicon

### 3.1 List Operations

| Opcode (Octal) | Mnemonic | Stack Effect | Description |
|:---|:---|:---:|:---|
| `0o0000` | `Car` | `( x -- car )` | Reads CAR of cons cell `x`; respects CDR codes and forwarding pointers. |
| `0o0001` | `Cdr` | `( x -- cdr )` | Reads CDR of cons cell `x`; resolves `cdr-next`, `cdr-normal`, `cdr-nil`. |
| `0o0002` | `Endp` | `( list -- bool )` | Returns `T` if list is `NIL`, `NIL` if cons, traps if not list. |
| `0o0144` | `SetToCar` | `( loc -- )` | In-place replacement: updates location `loc` with its CAR. |
| `0o0145` | `SetToCdr` | `( loc -- )` | In-place replacement: updates location `loc` with its CDR. |
| `0o0146` | `SetToCdrPushCar`| `( loc -- car )` | Replaces `loc` with its CDR and pushes original CAR to stack. |
| `0o0200` | `Rplaca` | `( cons val -- cons )`| Stores `val` into CAR of `cons`. |
| `0o0201` | `Rplacd` | `( cons val -- cons )`| Stores `val` into CDR of `cons`. |
| `0o0225` | `Rgetf` | `( plist prop -- val )`| Searches property list `plist` for indicator `prop`. |
| `0o0226` | `Member` | `( item list -- sublist )`| Searches for `item` in `list` using `eql`. |
| `0o0227` | `Assoc` | `( item alist -- pair )`| Searches association list `alist` for pair matching `item`. |

### 3.2 Predicates & Comparisons

| Opcode (Octal) | Mnemonic | Stack Effect | Description |
|:---|:---|:---:|:---|
| `0o0034` | `Zerop` | `( x -- bool )` | Tests if number is zero. |
| `0o0035` | `Minusp` | `( x -- bool )` | Tests if signed number is negative. |
| `0o0036` | `Plusp` | `( x -- bool )` | Tests if signed number is strictly positive. |
| `0o0040` .. `0o0047` | `TypeMember0`..`7` | `( x -- bool )` | Fast bitmask test of object `x`'s DTP data type against type set. |
| `0o0260` | `EqualNumber` | `( a b -- bool )` | Numeric equality comparison (`=`). |
| `0o0261` | `Lessp` | `( a b -- bool )` | Numeric less than (`<`). |
| `0o0262` | `Greaterp` | `( a b -- bool )` | Numeric greater than (`>`). |
| `0o0263` | `Eql` | `( a b -- bool )` | Standard Common Lisp `eql` equivalence. |
| `0o0270` | `Eq` | `( a b -- bool )` | Pointer identity check (`eq`). |
| `0o0273` | `Logtest` | `( a b -- bool )` | Tests `(logand a b) /= 0`. |
| `0o0311` | `%UnsignedLessp` | `( a b -- bool )` | 32-bit unsigned magnitude comparison (`<`). |

*(Note: All binary predicates have corresponding `*-NoPop` variants that leave operand `a` on the stack for chained evaluations).*

### 3.3 Control Flow & Branches

Branch instructions use Mode 3 with a 10-bit signed PC relative halfword displacement:

| Opcode (Octal) | Mnemonic | Stack Condition | Action |
|:---|:---|:---:|:---|
| `0o0011` | `Jump` | None | Unconditional branch to address. |
| `0o0060` | `BranchTrue` | Pops TOS | Branch if TOS is not `NIL`. |
| `0o0061` | `BranchTrueElseExtraPop` | Pops TOS | Branch if true; if false, pops an extra word. |
| `0o0062` | `BranchTrueAndExtraPop` | Pops TOS | Branch if true and pops extra word; if false, no pop. |
| `0o0063` | `BranchTrueExtraPop` | Pops TOS | Always pops extra word; branches if true. |
| `0o0064` | `BranchTrueNoPop` | Peeks TOS | Branch if true without popping TOS. |
| `0o0065` | `BranchTrueAndNoPop` | Cond Pop | If true, branch and keep TOS; if false, pops TOS. |
| `0o0066` | `BranchTrueElseNoPop` | Cond Pop | If true, branch and pop TOS; if false, keeps TOS. |
| `0o0070` | `BranchFalse` | Pops TOS | Branch if TOS is `NIL`. |
| `0o0074` | `BranchFalseNoPop` | Peeks TOS | Branch if false without popping TOS. |
| `0o0076` | `BranchFalseElseNoPop`| Cond Pop | If false, branch and pop TOS; if true, keeps TOS. |
| `0o0177` | `LoopDecrementTos` | In-place | Decrements Fixnum TOS; branches if $\ge 0$. |

### 3.4 Stack Frame & Variable Access

| Opcode (Octal) | Mnemonic | Stack Effect | Description |
|:---|:---|:---:|:---|
| `0o0020` .. `0o0027` | `PushLexicalVar0`..`7` | `( -- val )` | Pushes lexical variable from lexical frame slot 0..7. |
| `0o0100` | `Push` | `( src -- val )` | Pushes operand `src` onto top of control stack. |
| `0o0101` | `PushNNils` | `( -- nil*n )` | Pushes `n` consecutive `NIL` words onto stack. |
| `0o0102` | `PushAddressSpRelative`| `( -- loc )`| Computes locative address of an SP slot and pushes it. |
| `0o0107` | `UnbindN` | `( -- )` | Unbinds `n` dynamic bindings from the binding stack. |
| `0o0110` .. `0o0113` | `Push[Address]InstanceVar[Ordered]` | `( -- val )` | Accesses instance variable of current self instance. |
| `0o0147` | `PushAddress` | `( loc -- loc )` | Pushes the locative address of the operand. |
| `0o0150` | `SetSpToAddress` | `( loc -- )` | Unwinds / sets SP directly to specified stack address. |
| `0o0151` | `SetSpToAddressSaveTos`| `( loc -- )`| Sets SP to address but preserves top data word. |
| `0o0340` | `Pop` | `( val -- )` | Stores popped TOS into destination operand. |
| `0o0341` | `Movem` | `( val -- val )` | Stores TOS into destination operand without popping. |

### 3.5 Numeric & Bitwise Operations

| Opcode (Octal) | Mnemonic | Stack Effect | Description |
|:---|:---|:---:|:---|
| `0o0114` | `UnaryMinus` | `( x -- -x )` | Negates number `x`. |
| `0o0140` | `Increment` | `( x -- x+1 )` | Adds 1 to operand in place. |
| `0o0141` | `Decrement` | `( x -- x-1 )` | Subtracts 1 from operand in place. |
| `0o0202` | `Multiply` | `( a b -- prod )`| Generic multiplication (`*`). |
| `0o0203` | `Quotient` | `( a b -- quot )`| Generic division (`/`). |
| `0o0204` | `Ceiling` | `( a b -- quot rem )`| Ceiling division. |
| `0o0205` | `Floor` | `( a b -- quot rem )`| Floor division. |
| `0o0206` | `Truncate` | `( a b -- quot rem )`| Truncating division. |
| `0o0207` | `Round` | `( a b -- quot rem )`| Rounding division. |
| `0o0215` | `Logand` | `( a b -- res )` | Bitwise logical AND. |
| `0o0216` | `Logxor` | `( a b -- res )` | Bitwise logical XOR. |
| `0o0217` | `Logior` | `( a b -- res )` | Bitwise logical inclusive OR. |
| `0o0220` | `Rot` | `( val n -- res )`| 32-bit circular bit rotation. |
| `0o0221` | `Lsh` | `( val n -- res )`| Logical shift by `n` bits. |
| `0o0222` | `%MultiplyDouble`| `( a b -- lo hi )` | 32-bit by 32-bit multiply yielding 64-bit product. |
| `0o0232` | `Ash` | `( val n -- res )`| Arithmetic shift by `n` bits. |
| `0o0240` | `Add` | `( a b -- sum )` | Generic addition (`+`). |
| `0o0241` | `Sub` | `( a b -- diff )`| Generic subtraction (`-`). |
| `0o0242` | `%32BitPlus` | `( a b -- sum )` | Fast 32-bit modular integer addition (ignores overflow). |
| `0o0243` | `%32BitDifference` | `( a b -- diff )`| Fast 32-bit modular integer subtraction. |
| `0o0244` .. `0o0247` | `%Add/Sub/Mul/DivBignumStep` | Varies | Multi-precision bignum arithmetic pipeline primitives. |

### 3.6 Byte & Field Extraction

| Opcode (Octal) | Mnemonic | Stack Effect | Description |
|:---|:---|:---:|:---|
| `0o0174` | `Ldb` | `( from -- val )` | Loads byte field defined by position/width in instruction. |
| `0o0175` | `CharLdb` | `( char -- val )` | Extracts character subfield (e.g. code, bits, font). |
| `0o0176` | `%PLdb` | `( loc -- val )` | Pointer indirect LDB from memory cell. |
| `0o0177` | `%PTagLdb` | `( loc -- tag )` | Extracts the 6-bit DTP tag of the addressed word. |
| `0o0374` | `Dpb` | `( val into -- res )`| Deposits byte field into word. |
| `0o0375` | `CharDpb` | `( val char -- res )`| Deposits character subfield into character object. |
| `0o0376` | `%PDpb` | `( val loc -- )` | Pointer indirect DPB writing modified word to memory. |
| `0o0377` | `%PTagDpb` | `( tag loc -- )` | Updates only the 6-bit DTP tag of the addressed memory word. |

### 3.7 Array & String Operations

| Opcode (Octal) | Mnemonic | Stack Effect | Description |
|:---|:---|:---:|:---|
| `0o0003` | `Setup1DArray` | `( arr -- )` | Preloads array descriptor into internal hardware registers. |
| `0o0250` | `Aset1` | `( val arr i -- val )`| Sets 1D array element with bounds and type checking. |
| `0o0252` | `Aref1` | `( arr i -- val )` | Reads 1D array element with bounds and type checking. |
| `0o0253` | `Aloc1` | `( arr i -- loc )` | Computes locative pointer to 1D array element. |
| `0o0254` | `StoreArrayLeader` | `( val arr i -- val )`| Stores element into array leader at index `i`. |
| `0o0256` | `ArrayLeader` | `( arr i -- val )` | Reads element from array leader at index `i`. |
| `0o0350` | `FastAref1` | `( arr i -- val )` | Unchecked fast 1D array reference using active BAR. |
| `0o0351` | `FastAset1` | `( val arr i -- val )`| Unchecked fast 1D array store using active BAR. |

### 3.8 Function Calling, Return & Catch

| Opcode (Octal) | Mnemonic | Stack Effect | Description |
|:---|:---|:---:|:---|
| `0o0010` | `StartCall` | `( fn -- )` | Opens a new stack frame for calling function `fn`. |
| `0o0104` | `ReturnMultiple` | `( vals*n n -- )` | Returns `n` values to the caller's frame. |
| `0o0105` | `ReturnKludge` | `( -- )` | Legacy multi-value return interface. |
| `0o0106` | `TakeValues` | `( -- )` | Adjusts values returned from multi-value callee. |
| `0o0115` | `ReturnSingle` | `( val -- )` | Returns single value from stack frame to caller. |
| `0o0134` | `FinishCallN` | `( args*n -- res )` | Completes call with `n` pushed arguments. |
| `0o0135` | `FinishCallNApply` | `( args rest -- res )`| Completes call applying trailing list. |
| `0o0136` | `FinishCallTos` | `( args*n n -- res )`| Completes call taking argument count from TOS. |
| `0o0137` | `FinishCallTosApply`| `( args n -- res )` | Completes call taking count from TOS with apply. |
| `0o0230` | `LocateLocals` | `( -- )` | Allocates and initializes stack space for local variables. |
| `0o0231` | `CatchClose` | `( -- )` | Closes and removes the innermost catch frame. |
| `0o0372` | `CatchOpen` | `( tag -- )` | Pushes catch block descriptor for `catch`/`unwind-protect`. |

### 3.9 Block Transfers & Memory Subprimitives

| Opcode (Octal) | Mnemonic | Stack Effect | Description |
|:---|:---|:---:|:---|
| `0o0030` .. `0o0033` | `%Block0`..`3Write` | `( val -- )` | Burst writes `val` to stream in `BAR0`..`3`, auto-incrementing address. |
| `0o0120` .. `0o0123` | `%Block0`..`3Read` | `( -- val )` | Burst reads word from stream in `BAR0`..`3`, auto-incrementing address. |
| `0o0124` .. `0o0127` | `%Block0`..`3ReadShift` | `( -- val )` | Burst reads word from `BAR0`..`3` with bit shift. |
| `0o0130` .. `0o0133` | `%Block0`..`3ReadTest` | `( -- val )` | Burst reads word from `BAR0`..`3` with conditional test. |
| `0o0154` | `%ReadInternalRegister` | `( -- val )` | Reads internal hardware register by number onto stack. |
| `0o0155` | `%WriteInternalRegister`| `( val -- )` | Writes word to internal hardware register by number. |
| `0o0156` | `%CoprocessorRead` | `( -- val )` | Reads external hardware coprocessor register. |
| `0o0157` | `%CoprocessorWrite` | `( val -- )` | Writes external hardware coprocessor register. |
| `0o0213` | `%Ephemeralp` | `( ptr -- bool )` | Tests if pointer references ephemeral address space (Zone 0). |
| `0o0214` | `%Tag` | `( obj -- tag )` | Returns the 6-bit DTP tag as a fixnum. |
| `0o0223` | `%MemoryWrite` | `( val addr -- )` | Writes 40-bit word to virtual or physical address. |
| `0o0224` | `StoreConditional` | `( old new addr -- ok )`| Interlocked atomic compare-and-swap primitive. |
| `0o0233` | `%Halt` | `( -- )` | Halts processor pipeline (invokes hardware monitor). |
| `0o0251` | `%AllocateListBlock` | `( size area -- loc )` | Fast inline memory block allocation for conses/lists. |
| `0o0255` | `%AllocateStructureBlock`| `( size area -- loc )`| Fast inline memory allocation for structures/instances. |
