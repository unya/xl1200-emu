# Volume 1: Ivory Processor Architecture, Tagged Data Types & Internal Registers

**Target Platforms:** Symbolics XL1200 / XL1201 Workstation & UX1200S VMEbus Coprocessor (Merlin-II Architecture)  
**Primary Ground-Truth Sources:**
- `genera-original/sys.sct/i-sys/sysdef.lisp`
- `genera-original/sys.sct/i-sys/sysdf1.lisp`
- `genera-original/sys.sct/i-compiler/i-sysdef-support.lisp`
- `I_Machine/I-Machine_Architecture_Specification.pdf`
- `I_Machine/Ivory_Processor_Technical_Summary.pdf`

---

## 1. Ivory VLSI Processor Overview & Silicon Revisions

The **Symbolics Ivory** is a single-chip 40-bit tagged-architecture VLSI microprocessor designed specifically to execute compiled Common Lisp, Zetalisp, and Genera system software. Unlike the discrete-TTL 36-bit Symbolics 3600 (L-machine), Ivory integrates the instruction fetch unit, 128-word Top-of-Stack (control stack) cache, 4-set Block Address Registers (`BAR0`–`BAR3`), hardware Page Hash Table (PHT) hash generator, 1,024-entry virtual-to-physical map cache, 32-bit barrel shifter/ALU, tag-checking hardware, and ephemeral garbage collection write/read barriers onto a single CMOS die coupled with an optional Weitek floating-point coprocessor.

### 1.1 Hardware Silicon Revisions (`%REGISTER-CHIP-REVISION`, `#o20`)

Reading internal register `#o20` (`%REGISTER-CHIP-REVISION`) returns the silicon revision integer in the lower bits of a `DTP-FIXNUM`:

| Revision | Board Families | Architectural Additions & Differences |
| :--- | :--- | :--- |
| **Rev 0** | Early prototype silicon | Prototype errata: array headers used `%HEADER-TYPE-NAMED-STRUCTURE` (`3`); different `stack-blt` and `return-kludge` behavior. Not used in production XL1200/UX1200S. |
| **Rev 1** | Early XL400 / UX400 | Initial production Ivory silicon. Standard `%HEADER-TYPE-ARRAY` (`1`). |
| **Rev 2** | XL400 / UX400 | Minor microcode and bus timing fixes. |
| **Rev 3** | XL1200 / UX1200S | Added extended ALU condition codes (`#o24` through `#o33`) in `%REGISTER-ALU-AND-ROTATE-CONTROL` (`sysdef.lisp:814-825`). |
| **Rev 4** | XL1200 / XL1201 / UX1200S | High-clock-rate CMOS shrink used on 200%-performance Merlin-II boards (`XL1200`, `UX1200S`). Added internal registers **`%REGISTER-ADDRESS-MASK` (`#o37`)** and **`%REGISTER-MICROSECOND-CLOCK` (`#o47`)** (`sysdf1.lisp:581, 591`). |

---

## 2. The 40-Bit Tagged Word ("Lisp Word")

Every word in Ivory main memory, the control stack cache, internal registers, and I/O buses is **40 bits wide** (`IvoryWord` / `LispWord` in `ivory_hw.h`).

```
 39  38 37          32 31                                                        0
+------+--------------+-----------------------------------------------------------+
| CDR  |  DATA-TYPE   |                  POINTER / IMMEDIATE DATA                 |
| (2b) |     (6b)     |                          (32b)                            |
+------+--------------+-----------------------------------------------------------+
 \_________ _________/ \____________________________ ____________________________/
           V                                        V
     %%Q-TAG (8b)                             %%Q-POINTER (32b)
  (byte 8 32.) <39:32>                      (byte 32 0) <31:0>
```

### 2.1 Canonical Byte Specifiers (`sysdef.lisp:120-137`)

In Symbolics Lisp notation, `(byte size position)` denotes a bitfield of width `size` starting at bit `position` (where bit `0` is the least significant bit):

| Symbolic Name | Lisp `(byte size pos)` | Bit Range | Width | Description |
| :--- | :--- | :--- | :--- | :--- |
| `%%Q-POINTER` | `(byte 32. 0)` | `<31:0>` | 32 bits | Virtual memory address (VMA), physical address (PMA), or immediate value |
| `%%Q-FIXNUM` | `(byte 32. 0)` | `<31:0>` | 32 bits | Signed 32-bit two's-complement integer (`-2,147,483,648` .. `+2,147,483,647`) |
| `%%Q-FLONUM` | `(byte 32. 0)` | `<31:0>` | 32 bits | IEEE-754 32-bit single-precision floating-point number |
| `%%Q-DATA-TYPE` | `(byte 6 32.)` | `<37:32>` | 6 bits | Primary hardware data-type tag (`#o00` .. `#o77`, 64 values) |
| `%%Q-CDR-CODE` | `(byte 2 38.)` | `<39:38>` | 2 bits | List CDR code, instruction sequencing code, or structure header type |
| `%%Q-TAG` | `(byte 8 32.)` | `<39:32>` | 8 bits | Combined 8-bit tag byte (`CDR << 6 \| DATA-TYPE`) |
| `%%Q-TYPE-WITHIN-TAG` | `(byte 6 0)` | `<5:0>` of tag | 6 bits | Data type within the extracted 8-bit tag byte |
| `%%Q-CDR-CODE-WITHIN-TAG` | `(byte 2 6)` | `<7:6>` of tag | 2 bits | CDR code within the extracted 8-bit tag byte |
| `%%Q-POINTER-WITHIN-PAGE` | `(byte 8 0)` | `<7:0>` | 8 bits | Word offset (`0..255`) within a 256-word virtual/physical page |
| `%%Q-PAGE-NUMBER` | `(byte 24. 8)` | `<31:8>` | 24 bits | Virtual Page Number (VPN) of a 32-bit VMA |

### 2.2 Physical Storage & Bus Encodings of 40-Bit Words

1. **Merlin-II ECC Main Memory**: Stored in 40-bit data + 7-bit SEC-DED ECC syndromes (47 bits physical DRAM width per word), addressed on a **word-granular** physical bus where each increment of `PMA` (`+1`) advances by one 40-bit word.
2. **FEP Boot PROMs (`115988` Lower 64 KiB + `115989` Upper 64 KiB)**: Mapped at physical addresses `#o777400000`–`#o777577777` (`0x07F80000`–`0x07F9FFFF`). Each 40-bit word is stored across **5 consecutive EPROM bytes**:
   - `Byte 0`: `Data<31:24>`
   - `Byte 1`: `Data<23:16>`
   - `Byte 2`: `Tag<7:0>` (`CDR<1:0>` in `<7:6>`, `DTP<5:0>` in `<5:0>`)
   - `Byte 3`: `Data<15:8>`
   - `Byte 4`: `Data<7:0>`
   - *Hardware Reset Vector Bus Note*: On physical EPROM dumps (`rom.dump`), the low 16 bits of the reset vector word at `#o777400100` (`0x07F80040`, word offset `64`) are byte-swapped across the 16-bit PROM data bus (`0x622B` $\leftrightarrow$ `0x2B62`).
3. **VMEbus Slave Window (UX1200S / XL1200 Dual-Map View)**: Since VMEbus is a 32-bit byte-addressed bus (`A32/D32`), the Merlin-II VME slave interface exposes each 16 MegaWord (64 MB) window of Ivory memory as **two consecutive 64 MB VME regions** (`genera-original/sun/sun-ux-support/src/life.h:61-65`, `vme-defs.lisp:190-245`):
   - **Data Area** (`VME_Base + 0x00000000 + (ivory_word_addr * 4)`): Reads/writes the 32-bit `%%Q-POINTER` (`<31:0>`).
   - **Tag Area** (`VME_Base + 0x04000000 + (ivory_word_addr * 4)`): Reads/writes the 8-bit `%%Q-TAG` (`<39:32>`) in the low byte `<7:0>` of the 32-bit VME word.

---

## 3. CDR Codes, Instruction Sequencing & Header Types (`<39:38>`)

Bits `<39:38>` of an Ivory word have four distinct interpretations depending on the context and the 6-bit `%%Q-DATA-TYPE`:

| Bits `<39:38>` | 1. List CDR Code (`*CDR-CODES*`, `sysdef.lisp:496-500`) | 2. Instruction Stream (`*INSTRUCTION-SEQUENCE-CODES*`, `sysdef.lisp:740-746`) | 3. `DTP-HEADER-P` (`#o02`) (`*HEADER-P-TYPES*`, `sysdef.lisp:502-505`) | 4. `DTP-HEADER-I` (`#o03`) (`*HEADER-I-TYPES*`, `sysdef.lisp:507-511`) |
| :---: | :--- | :--- | :--- | :--- |
| **`0` (`00_2`)** | **`CDR-NEXT`**: The `CDR` of this list cell is the cell at the immediately following address (`VMA + 1`). | **`SEQUENCING-PC+1`**: Normal instruction word. If packed (`#o60..#o77`), executes Even halfword (`<17:0>`) then Odd halfword (`<35:18>`), then advances to `PC.word + 1` Even. | **`%HEADER-TYPE-SYMBOL`**: Header of a 5-word symbol object (`DTP-SYMBOL`). | **`%HEADER-TYPE-COMPILED-FUNCTION`**: First word of a compiled function (`DTP-COMPILED-FUNCTION`). |
| **`1` (`01_2`)** | **`CDR-NIL`**: The `CDR` of this list cell is `NIL` (terminates a compressed CDR-coded list in 1 word). | **`SEQUENCING-FENCE`**: Marks the end of executable instructions in a compiled function; followed by non-executable debug info/trailers. | **`%HEADER-TYPE-INSTANCE`**: Header of a Flavors/CLOS instance (`DTP-INSTANCE`), pointer points to flavor descriptor. | **`%HEADER-TYPE-ARRAY`**: Header of a short or long array without a leader (`DTP-ARRAY` / `DTP-STRING`). |
| **`2` (`10_2`)** | **`CDR-NORMAL`**: Standard 2-word cons cell. This word is the `CAR` (`VMA`); the word at `VMA + 1` holds the `CDR` (which itself normally has `CDR-NIL`). | **`SEQUENCING-PC-1`**: Decrement PC sequence code. | **`%HEADER-TYPE-LEADER`**: First word at the base of an array with a leader; bits `<29:0>` (`%%ARRAY-LEADER-HEADER-OFFSET`) hold the word offset forward to the array header. | **`%HEADER-TYPE-NUMBER`**: Header of an extended number (e.g., Bignum when `%%HEADER-SUBTYPE-FIELD <31:28> == 0`). |
| **`3` (`11_2`)** | **`CDR-ERROR` / Illegal**: Causes an error trap if read as a list `CDR` via `cdr-read`. Used on stack frame header words (`continuation` and `control`). | **`CDR-JUMP` (`SEQUENCING-PC-EVEN+2-ODD+3`)**: Single-instruction word. Contains **only** an Even halfword instruction or a single fullword instruction/constant. After executing the Even/fullword instruction, the CPU skips the Odd halfword and advances directly to `PC.word + 1`, `Phase::Even`. | *(Spare / Unused)* | **`%HEADER-TYPE-NAMED-STRUCTURE`**: Used only on Rev 0 prototype chips for arrays. |

---

## 4. Complete Catalog of All 64 Ivory Data Types (`DTP`, `#o00`–`#o77`)

The 6-bit `%%Q-DATA-TYPE` field (`<37:32>`) encodes 64 hardware data types (`sysdef.lisp:153-215`).

### 4.1 Complete Data Type Master Table

| Octal | Hex | Decimal | Symbolic Name | Category | Pointer? (`pointer-type?`) | Payload `<31:0>` Semantics |
| :---: | :---: | :---: | :--- | :--- | :---: | :--- |
| `#o00` | `0x00` | 0 | `DTP-NULL` | Unbound / Marker | Yes* | VMA of the symbol or cell that is unbound (`trap` on `data-read`). |
| `#o01` | `0x01` | 1 | `DTP-MONITOR-FORWARD` | Forwarding | Yes | VMA of monitored cell; triggers `monitor-trap` on normal read/write. |
| `#o02` | `0x02` | 2 | `DTP-HEADER-P` | Header (Pointer) | Yes* | VMA of symbol name string, instance flavor, or leader offset (`*HEADER-P-TYPES*` in `<39:38>`). |
| `#o03` | `0x03` | 3 | `DTP-HEADER-I` | Header (Immediate) | No | Immediate structure header bitfields (`*HEADER-I-TYPES*` in `<39:38>`). |
| `#o04` | `0x04` | 4 | `DTP-EXTERNAL-VALUE-CELL-POINTER` | Forwarding (`EVCP`) | Yes | VMA of external value cell; followed by `data-read`/`data-write`, **not** followed by `bind-read`/`bind-write`. |
| `#o05` | `0x05` | 5 | `DTP-ONE-Q-FORWARD` | Forwarding (`1FWD`) | Yes | VMA of forwarded cell; forwards `<37:0>` (`DTP` + `POINTER`), **not** `CDR` (`cdr-read` stops here). |
| `#o06` | `0x06` | 6 | `DTP-HEADER-FORWARD` | Forwarding (`HFWD`) | Yes | VMA of forwarded structure header or list cell; followed by all cycles including `header-rd` and `cdr-read`. |
| `#o07` | `0x07` | 7 | `DTP-ELEMENT-FORWARD` | Forwarding (`EFWD`) | Yes | VMA of forwarded list/array element; followed by `data-read`, `data-write`, `cdr-read`. |
| `#o10` | `0x08` | 8 | `DTP-FIXNUM` | Numeric (Immediate) | No | Signed 32-bit two's-complement integer (`%%Q-FIXNUM`). |
| `#o11` | `0x09` | 9 | `DTP-SMALL-RATIO` | Numeric (Immediate) | No | Signed 16-bit numerator in `<31:16>`, unsigned 16-bit denominator in `<15:0>`. |
| `#o12` | `0x0A` | 10 | `DTP-SINGLE-FLOAT` | Numeric (Immediate) | No | IEEE-754 32-bit single-precision float (`%%Q-FLONUM`). |
| `#o13` | `0x0B` | 11 | `DTP-DOUBLE-FLOAT` | Numeric (Pointer) | Yes | VMA of 2-word structure holding 64-bit IEEE-754 double float. |
| `#o14` | `0x0C` | 12 | `DTP-BIGNUM` | Numeric (Pointer) | Yes | VMA of `DTP-HEADER-I` bignum header followed by `length` 32-bit magnitude words. |
| `#o15` | `0x0D` | 13 | `DTP-BIG-RATIO` | Numeric (Pointer) | Yes | VMA of 2-word structure: `[numerator, denominator]`. |
| `#o16` | `0x0E` | 14 | `DTP-COMPLEX` | Numeric (Pointer) | Yes | VMA of 2-word structure: `[realpart, imagpart]`. |
| `#o17` | `0x0F` | 15 | `DTP-SPARE-NUMBER` | Numeric | Yes/No | Spare numeric tag; accepted as numeric but triggers instruction exception post-trap. |
| `#o20` | `0x10` | 16 | `DTP-INSTANCE` | Instance (Pointer) | Yes | VMA of `DTP-HEADER-P` (`%HEADER-TYPE-INSTANCE`) followed by instance variable slots. |
| `#o21` | `0x11` | 17 | `DTP-LIST-INSTANCE` | Instance (Pointer) | Yes | VMA of instance that traps to software on list operations (`car`, `cdr`, `rplaca`, etc.). |
| `#o22` | `0x12` | 18 | `DTP-ARRAY-INSTANCE` | Instance (Pointer) | Yes | VMA of instance that traps to software on array operations (`aref-1`, `aset-1`, etc.). |
| `#o23` | `0x13` | 19 | `DTP-STRING-INSTANCE` | Instance (Pointer) | Yes | VMA of instance that traps to software on string/array operations. |
| `#o24` | `0x14` | 20 | `DTP-NIL` | Constant / List | No* | Distinguished `NIL` object (`pointer` field is `0` or self-VMA; treated as immediate by GC). |
| `#o25` | `0x15` | 21 | `DTP-LIST` | Pointer | Yes | VMA of first cons cell of a list. |
| `#o26` | `0x16` | 22 | `DTP-ARRAY` | Pointer | Yes | VMA of `DTP-HEADER-I` (`%HEADER-TYPE-ARRAY`) word. |
| `#o27` | `0x17` | 23 | `DTP-STRING` | Pointer | Yes | VMA of `DTP-HEADER-I` (`%HEADER-TYPE-ARRAY`) word with character element type (`ART-STRING` or `ART-FAT-STRING`). |
| `#o30` | `0x18` | 24 | `DTP-SYMBOL` | Pointer | Yes | VMA of 5-word symbol block starting with `DTP-HEADER-P` (`%HEADER-TYPE-SYMBOL`). |
| `#o31` | `0x19` | 25 | `DTP-LOCATIVE` | Pointer | Yes | Direct VMA of any memory cell (dereferenced by `car`, `cdr`, `rplaca`, `%memory-read`, etc.). |
| `#o32` | `0x1A` | 26 | `DTP-LEXICAL-CLOSURE` | Callable Pointer | Yes | VMA of 2-word pair: `[environment, callable_function]`. |
| `#o33` | `0x1B` | 27 | `DTP-DYNAMIC-CLOSURE` | Callable Pointer | Yes | VMA of dynamic closure; traps to software on `FinishCall`. |
| `#o34` | `0x1C` | 28 | `DTP-COMPILED-FUNCTION` | Callable Pointer | Yes | VMA of `DTP-HEADER-I` (`%HEADER-TYPE-COMPILED-FUNCTION`) at function entry (`word 0`). |
| `#o35` | `0x1D` | 29 | `DTP-GENERIC-FUNCTION` | Callable Pointer | Yes | VMA of generic function object. |
| `#o36` | `0x1E` | 30 | `DTP-SPARE-POINTER-1` | Pointer | Yes | Spare pointer data type 1 (participates in GC transport/ephemeral checks). |
| `#o37` | `0x1F` | 31 | `DTP-SPARE-POINTER-2` | Pointer | Yes | Spare pointer data type 2 (participates in GC transport/ephemeral checks). |
| `#o40` | `0x20` | 32 | `DTP-PHYSICAL-ADDRESS` | System Immediate | No | Unmapped 32-bit physical memory address (`PMA`); bypasses PHT and map cache. |
| `#o41` | `0x21` | 33 | `DTP-SPARE-IMMEDIATE-1` | Immediate | No | Spare immediate data type 1. |
| `#o42` | `0x22` | 34 | `DTP-BOUND-LOCATION` | Binding Stack | Yes | Stored on binding stack; VMA points to the bound value cell in memory. |
| `#o43` | `0x23` | 35 | `DTP-CHARACTER` | Immediate | No | 32-bit character payload: `subindex<7:0>`, `char-set<15:8>`, `style<27:16>`, `bits<31:28>`. |
| `#o44` | `0x24` | 36 | `DTP-LOGIC-VARIABLE` | Logic Programming | Yes | Unbound Prolog/Joshua logic variable self-pointer. |
| `#o45` | `0x25` | 37 | `DTP-GC-FORWARD` | GC Marker | No* | Oldspace broken-heart forwarding pointer to newspace copy; traps on `scavenge`/`gc-copy`/`data-read`. |
| `#o46` | `0x26` | 38 | `DTP-EVEN-PC` | Program Counter | Yes | Code VMA of instruction word, selecting **Even** 18-bit halfword (`<17:0>`). |
| `#o47` | `0x27` | 39 | `DTP-ODD-PC` | Program Counter | Yes | Code VMA of instruction word, selecting **Odd** 18-bit halfword (`<35:18>`). |
| `#o50` | `0x28` | 40 | `DTP-CALL-COMPILED-EVEN` | Fullword Instruction | Yes | `StartCall` to compiled function at VMA (Even PC), no prefetch. |
| `#o51` | `0x29` | 41 | `DTP-CALL-COMPILED-ODD` | Fullword Instruction | Yes | `StartCall` to compiled function at VMA (Odd PC), no prefetch. |
| `#o52` | `0x2A` | 42 | `DTP-CALL-INDIRECT` | Fullword Instruction | Yes | `StartCall` indirect through memory cell at VMA (e.g. symbol function cell). |
| `#o53` | `0x2B` | 43 | `DTP-CALL-GENERIC` | Fullword Instruction | Yes | `StartCall` generic function using VMA. |
| `#o54` | `0x2C` | 44 | `DTP-CALL-COMPILED-EVEN-PREFETCH` | Fullword Instruction | Yes | `StartCall` to compiled function at VMA (Even PC) + instruction prefetcher hint. |
| `#o55` | `0x2D` | 45 | `DTP-CALL-COMPILED-ODD-PREFETCH` | Fullword Instruction | Yes | `StartCall` to compiled function at VMA (Odd PC) + instruction prefetcher hint. |
| `#o56` | `0x2E` | 46 | `DTP-CALL-INDIRECT-PREFETCH` | Fullword Instruction | Yes | `StartCall` indirect through VMA + instruction prefetcher hint. |
| `#o57` | `0x2F` | 47 | `DTP-CALL-GENERIC-PREFETCH` | Fullword Instruction | Yes | `StartCall` generic function + instruction prefetcher hint. |
| `#o60`..`#o77` | `0x30`..`0x3F` | 48..63 | `DTP-PACKED-INSTRUCTION-60` .. `77` | Packed Instructions | No | Two 18-bit instructions: Even in `<17:0>`, Odd in `<35:18>`. Bits `<35:32>` are the top 4 bits of the Odd opcode! |

> **Critical Hardware Rule on `DTP-PACKED-INSTRUCTION-60..77`:**  
> Any word whose `%%Q-DATA-TYPE` has its top two bits `<37:36> == 11_2` (octal `#o60` through `#o77`) is a **Packed Instruction Word**. The low 4 bits of the data-type field (`<35:32>`) are **not** a distinct tag—they are bits `<17:14>` (the upper 4 opcode bits) of the **Odd** 18-bit instruction halfword!

---

## 5. Detailed Memory Layouts of Structured & Immediate Data Types

### 5.1 Immediate Character (`DTP-CHARACTER`, `#o43`, `sysdef.lisp:690-698`)

```
 39  38 37    32 31    28 27            16 15         8 7          0
+------+--------+--------+----------------+------------+------------+
| CDR  | #o43   |  BITS  |     STYLE      |  CHAR-SET  |  SUBINDEX  |
+------+--------+--------+----------------+------------+------------+
```
- `%%CHAR-SUBINDEX` (`(byte 8 0)`, `<7:0>`): Character code within character set (standard ASCII for set 0).
- `%%CHAR-CHAR-SET` (`(byte 8 8)`, `<15:8>`): Character set number (`0` = standard Symbolics/ASCII).
- `%%CHAR-STYLE` (`(byte 12. 16.)`, `<27:16>`): Font family, face, and size code (`0` = default style).
- `%%CHAR-BITS` (`(byte 4 28.)`, `<31:28>`): Modifier bits (`Bit 0` = Control, `Bit 1` = Meta, `Bit 2` = Super, `Bit 3` = Hyper).

### 5.2 Small Ratio (`DTP-SMALL-RATIO`, `#o11`, `sysdef.lisp:770-772`)
- `%%SMALL-RATIO-DENOMINATOR` (`(byte 16. 0)`, `<15:0>`): Unsigned 16-bit integer denominator (`> 1`).
- `%%SMALL-RATIO-NUMERATOR` (`(byte 16. 16.)`, `<31:16>`): Signed 16-bit two's-complement numerator.

### 5.3 Bignum (`DTP-BIGNUM`, `#o14`, `sysdef.lisp:765-769`)
A `DTP-BIGNUM` pointer points to a header word at `VMA`:
- **Word 0 (`VMA`)**: `DTP-HEADER-I` (`#o03`), `%%HEADER-TYPE-FIELD <39:38> = %HEADER-TYPE-NUMBER` (`2`), `%%HEADER-SUBTYPE-FIELD <31:28> = %HEADER-SUBTYPE-BIGNUM` (`0`), `%%BIGNUM-SIGN <27>` (`0` = positive, `1` = negative), `%%BIGNUM-LENGTH <26:0>` (number of 32-bit magnitude words $N$).
- **Words $1 \dots N$ (`VMA + 1` .. `VMA + N`)**: Unsigned 32-bit magnitude words (least-significant word first at `VMA + 1`), each tagged as `DTP-FIXNUM` (`#o10`) with `CDR-NEXT` (or `CDR-NIL` on the final word).

### 5.4 Symbol (`DTP-SYMBOL`, `#o30`, `sysdef.lisp:660-688`)
Every symbol is a contiguous 5-word CDR-coded structure in memory pointed to by `DTP-SYMBOL`:

| Word Offset | Field Name | CDR Code | Tag & Payload |
| :---: | :--- | :---: | :--- |
| **`VMA + 0`** | **Print Name (Header)** | `0` (`%HEADER-TYPE-SYMBOL`) | `DTP-HEADER-P` (`#o02`), pointer = VMA of the symbol's print-name `DTP-STRING` |
| **`VMA + 1`** | **Value Cell** | `CDR-NEXT` (`0`) | Initial `DTP-NULL` (`#o00`) with pointer = `VMA` (if unbound), or any Lisp value |
| **`VMA + 2`** | **Function Cell** | `CDR-NEXT` (`0`) | Initial `DTP-NULL` (`#o00`) with pointer = `VMA`, or callable (`DTP-COMPILED-FUNCTION`, etc.) |
| **`VMA + 3`** | **Property List** | `CDR-NEXT` (`0`) | `DTP-NIL` or `DTP-LIST` |
| **`VMA + 4`** | **Package Cell** | `CDR-NIL` (`1`) | `DTP-NIL` or `DTP-INSTANCE` (Package object) |

### 5.5 Arrays & Strings (`DTP-ARRAY` `#o26`, `DTP-STRING` `#o27`, `sysdef.lisp:512-659`)

An array pointer (`DTP-ARRAY` or `DTP-STRING`) always points directly to the **Array Header Word** (`DTP-HEADER-I` `#o03`, `%%HEADER-TYPE-FIELD <39:38> = %HEADER-TYPE-ARRAY` = `1`). If the array has a **Leader** of $L$ elements, the leader elements reside at negative offsets `VMA - 1` down to `VMA - L`, preceded at `VMA - L - 1` by a `DTP-HEADER-P` (`%HEADER-TYPE-LEADER` = `2`) word whose `<29:0>` field holds $L + 1$.

#### Short Array Header (`ARRAY-LONG-PREFIX-BIT <23> == 0`):
```
 39  38 37    32 31  30 29  27 26   25    24   23   22          15 14                  0
+------+--------+------+------+----+-----+----+----+--------------+---------------------+
| 01_2 | #o03   | ELMT | PACK |LIST|NAMED|SPR1| 0  | LEADER-LEN   |    SHORT-LENGTH     |
| (ARR)| HDR-I  | (2b) | (3b) |(1b)| (1b)|(1b)|(1b)|     (8b)     |       (15b)         |
+------+--------+------+------+----+-----+----+----+--------------+---------------------+
                 \_______ _______/
                         V
                 ARRAY-TYPE-FIELD (6b) <31:26>
```
- `ARRAY-SHORT-LENGTH-FIELD` (`(byte 15. 0)`, `<14:0>`): 1D element count (`0 .. 32,767`).
- `ARRAY-LEADER-LENGTH-FIELD` (`(byte 8 15.)`, `<22:15>`): Number of leader elements (`0 .. 255`).
- `ARRAY-LONG-PREFIX-BIT` (`(byte 1 23.)`, `<23>`): `0` for short 1D arrays, `1` for long/multi-dimensional/displaced arrays.
- `ARRAY-NAMED-STRUCTURE-BIT` (`(byte 1 25.)`, `<25>`): `1` if the array represents a named structure (`defstruct`).
- `ARRAY-TYPE-FIELD` (`(byte 6 26.)`, `<31:26>`):
  - `ARRAY-LIST-BIT` (`(byte 1 26.)`, `<26>`): `1` for `ART-Q-LIST`.
  - `ARRAY-BYTE-PACKING` (`(byte 3 27.)`, `<29:27>`): Packing exponent $P \in \{0..5\}$, where elements per 32-bit word $= 2^P$, and bits per element $= 32 / 2^P$:
    - $P = 0$: 1 element/word (40-bit Q or 32-bit fixnum)
    - $P = 1$: 2 elements/word (16-bit halfwords, `<15:0>` then `<31:16>`)
    - $P = 2$: 4 elements/word (8-bit bytes, little-endian `<7:0>`, `<15:8>`, `<23:16>`, `<31:24>`)
    - $P = 3$: 8 elements/word (4-bit nibbles)
    - $P = 4$: 16 elements/word (2-bit crumbs)
    - $P = 5$: 32 elements/word (1-bit booleans/bits)
  - `ARRAY-ELEMENT-TYPE-FIELD` (`(byte 2 30.)`, `<31:30>`):
    - `0` (`ARRAY-ELEMENT-TYPE-FIXNUM`): Unsigned integer (or signed 32-bit when $P=0$).
    - `1` (`ARRAY-ELEMENT-TYPE-CHARACTER`): Unboxed `DTP-CHARACTER` ($P=2$ -> 8-bit `ART-STRING`; $P=1$ -> 16-bit `ART-FAT-STRING`).
    - `2` (`ARRAY-ELEMENT-TYPE-BOOLEAN`): Unboxed `T` (`1`) / `NIL` (`0`) ($P=5$ -> `ART-BOOLEAN`).
    - `3` (`ARRAY-ELEMENT-TYPE-OBJECT`): Full 40-bit tagged Lisp words ($P=0$ -> `ART-Q` or `ART-Q-LIST`).

---

## 6. Complete Hardware Memory Cycle Matrix

When an instruction accesses main memory (outside the stack cache or on a stack-cache miss), it specifies one of **12 hardware memory cycle types** (`sysdef.lisp:876-889`, `I-Machine_Architecture_Specification.pdf` p. 109 Table 13). The hardware automatically inspects the tag of the read word and performs indirection, error trapping, monitor trapping, or GC oldspace transport trapping:

| Cycle Code | Cycle Name | Data | `DTP-NULL` (`#o00`) | Header (`#o02,#o03`) | `HFWD` (`#o06`) | `EFWD` (`#o07`) | `1FWD` (`#o05`) | `EVCP` (`#o04`) | `GC-FWD` (`#o45`) | `MON-FWD` (`#o01`) | Pointer to Oldspace |
| :---: | :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **`0`** | `data-read` | ok | **trap** | **trap** | `ind` | `ind` | `ind` | `ind` | **trap** | `mtrp` | `trnspt` |
| **`1`** | `data-write` | ok | ok | **trap** | `ind` | `ind` | `ind` | `ind` | **trap** | `mtrp` | — |
| **`9`** | `cdr-read` | ok | ok | **trap** | `ind` | `ind` | ok | ok | **trap** | ok | — |
| **`4`** | `bind-read` | ok | ok | **trap** | `ind` | `ind` | `ind` | ok | **trap** | `mtrp` | `trnspt` |
| **`2`** | `bind-read-no-monitor` | ok | ok | **trap** | `ind` | `ind` | `ind` | ok | **trap** | `ind` | `trnspt` |
| **`5`** | `bind-write` | ok | ok | **trap** | `ind` | `ind` | `ind` | ok | **trap** | `mtrp` | — |
| **`3`** | `bind-write-no-monitor` | ok | ok | **trap** | `ind` | `ind` | `ind` | ok | **trap** | `ind` | — |
| **`6`** | `header-read` | **trap** | **trap** | ok | `ind` | **trap** | **trap** | **trap** | **trap** | **trap** | `trnspt` |
| **`7`** | `structure-offset` | ok | ok | ok | `ind` | ok | ok | ok | **trap** | ok | — |
| **`8`** | `scavenge` | ok | ok | ok | ok | ok | ok | ok | **trap** | ok | `trnspt` |
| **`10`** | `gc-copy` | ok | ok | ok | ok | ok | ok | ok | **trap** | ok | — |
| **`11`** | `raw-read` | ok | ok | ok | ok | ok | ok | ok | ok | ok | — |

- **`ind`**: Replace `VMA` with `word.pointer` (`<31:0>`) and repeat the memory read (checking oldspace transport first if the forwarding pointer itself points into oldspace). Sequence breaks are permitted between indirection hops to prevent infinite loops from hanging the processor.
- **`trap`**: Abort the instruction and take an **Error Pre-Trap** passing `(microstate, VMA)` to the trap handler.
- **`mtrp`**: Take a **Monitor Trap** (`%TRAP-VECTOR-MONITOR-TRAP`) before completing the access.
- **`trnspt`**: If the read word is a pointer data type (`pointer-type?`), its target address falls in an oldspace zone (`%REGISTER-ZONE-OLDSPACE-REGISTER`) or oldspace ephemeral level (`%REGISTER-EPHEMERAL-OLDSPACE-REGISTER`), **and** the page containing `VMA` has `%%PHT1-TRANSPORT-TRAP == 1` (not in `VMA=PMA` or `DTP-PHYSICAL-ADDRESS`), invoke the **Transport Trap** handler.
- **CDR-Code Preservation on `data-write` / `bind-write`**: When `data-write` or `bind-write` reaches its final target location, the hardware writes the new 38-bit `DTP + POINTER` (`<37:0>`) while **preserving the existing 2-bit `%%Q-CDR-CODE` (`<39:38>`)** already stored in that memory word.

---

## 7. Internal Processor Registers (`#o000`–`#o1041`)

The `READ-INTERNAL-REGISTER` (`#o154`) and `WRITE-INTERNAL-REGISTER` (`#o155`) instructions take a 10-bit immediate register number (`sysdf1.lisp:504-627`, `i-sysdef-support.lisp:380-409`). Registers are divided into two hardware spaces:
1. **External Bus Registers (`#o0000`–`#o0652`)**: Datapath, pipeline, BAR, map-cache, and hardware control registers.
2. **Scratchpad Registers (`#o1000`–`#o1041`, base `512`)**: Fast on-chip 40-bit register file locations.

### 7.1 External Bus Registers (`#o000`–`#o652`)

For BAR-indexed registers (`BAR`, `PHT-HASH`, `INVALIDATE-MAP`, `LOAD-MAP`, `LOAD-MATCHING-MAP`), bits `<8:7>` of the 10-bit register number select `BAR0` (`+#o000`), `BAR1` (`+#o200`), `BAR2` (`+#o400`), or `BAR3` (`+#o600`):

| Octal | Dec | Symbolic Name (Read / Write) | R/W | Tag & Bitfield Semantics |
| :---: | :---: | :--- | :---: | :--- |
| `#o000` | 0 | `%REGISTER-EA` / `%REGISTER-EA-REG` | R/W | Effective Address register. |
| `#o001` | 1 | `%REGISTER-FP` | R/W | Frame Pointer (`DTP-LOCATIVE` into control stack). |
| `#o002` | 2 | `%REGISTER-LP` | R/W | Local Pointer (`DTP-LOCATIVE` into control stack). |
| `#o003` | 3 | `%REGISTER-E.SP` / `%REGISTER-D.SP` | R/W | Stack Pointer (`DTP-LOCATIVE` to top of control stack). |
| `#o004` | 4 | `%REGISTER-C.MACRO-SP` | R | Macroinstruction-boundary Stack Pointer. |
| `#o005` | 5 | `%REGISTER-STACK-CACHE-LOWER-BOUND` | R/W | Lowest VMA currently shadowed by the 128-word stack cache (`DTP-LOCATIVE`). |
| `#o006` | 6 | `%REGISTER-BAR-0` (`#o206`=1, `#o406`=2, `#o606`=3) | R/W | Block Address Register $0\dots3$ (40-bit tagged VMA). |
| `#o007` | 7 | `%REGISTER-PHT-HASH-0` (`#o207`=1, `#o407`=2, `#o607`=3) | R | Hardware PHT hash offset (`HASH<25:3>`, bits `<2:0>=0`) of `BAR-0..3`. |
| `#o010` | 8 | `%REGISTER-E.PC` / `%REGISTER-I.PC` | R/W | Program Counter (`DTP-EVEN-PC` `#o46` or `DTP-ODD-PC` `#o47`). |
| `#o011` | 9 | `%REGISTER-D.PC` | R | Decode-stage Program Counter. |
| `#o012` | 10 | `%REGISTER-CONTINUATION` | R/W | Continuation register (`DTP-EVEN-PC`, `DTP-ODD-PC`, or callable target during `StartCall`). |
| `#o013` | 11 | `%REGISTER-ALU-AND-ROTATE-CONTROL` | R/W | 32-bit ALU function, condition, and barrel-shifter control (`DTP-FIXNUM`). |
| `#o014` | 12 | `%REGISTER-CONTROL-REGISTER` | R/W | 32-bit processor Control Register `CR` (`DTP-FIXNUM`). |
| `#o015` | 13 | `%REGISTER-CR.ARGUMENT-SIZE` | R | Low 8 bits (`<7:0>`) of `CR` (`DTP-FIXNUM`). |
| `#o016` | 14 | `%REGISTER-EPHEMERAL-OLDSPACE-REGISTER` | R/W | 32-bit bitmask of ephemeral half-levels currently in oldspace (`DTP-FIXNUM`). |
| `#o017` | 15 | `%REGISTER-ZONE-OLDSPACE-REGISTER` | R/W | 32-bit bitmask of virtual memory zones (`0..31`) currently in oldspace (`DTP-FIXNUM`). |
| `#o020` | 16 | `%REGISTER-CHIP-REVISION` | R | Ivory chip silicon revision (`1..4` on physical XL/UX hardware). |
| `#o021` | 17 | `%REGISTER-FP-COPROCESSOR-PRESENT` | R/W | Bit 0 = `1` if Weitek floating-point coprocessor is enabled. |
| `#o022` | 18 | `%REGISTER-MICROCODE-RETURN-ADDRESS` | R | Microcode subroutine return address. |
| `#o023` | 19 | `%REGISTER-PREEMPT-REGISTER` | R/W | Sequence-break/interrupt request and atomic-region flags (`<3:0>`). |
| `#o024` | 20 | `%REGISTER-ICACHE-CONTROL` | R/W | Instruction cache enable/invalidate control. |
| `#o025` | 21 | `%REGISTER-PREFETCHER-CONTROL` | R/W | Instruction stream prefetcher control. |
| `#o026` | 22 | `%REGISTER-MAP-CACHE-CONTROL` | R/W | 1,024-entry virtual address map cache control. |
| `#o027` | 23 | `%REGISTER-MEMORY-CONTROL` | R/W | Memory interface & bus state control (`%%MEMORY-CONTROL-BUS-STATE <23:20>`, `SUSPEND <24>`, `CLEAR-DONE <25>`, `BOOT-MODE <26>`). |
| `#o030` | 24 | `%REGISTER-ECC-LOG` | R | On-chip ECC error syndrome log. |
| `#o031` | 25 | `%REGISTER-ECC-LOG-ADDRESS` | R | Physical address of last ECC error. |
| `#o032` | 26 | `%REGISTER-INVALIDATE-MAP-0` (`#o232`, `#o432`, `#o632`) | W | Invalidates the map-cache entry corresponding to `BAR-0..3`. |
| `#o033` | 27 | `%REGISTER-LOAD-MAP-0` (`#o233`, `#o433`, `#o633`) | W | Loads map-cache entry for `BAR-0..3` from the written `PHT1`-format word. |
| `#o034` | 28 | `%REGISTER-STACK-CACHE-OVERFLOW-LIMIT` | R/W | Highest VMA before a stack-cache overflow dump is triggered (`LowerBound + 112`). |
| `#o035` | 29 | `%REGISTER-UCODE-ROM-CONTENTS` | R | Diagnostic readback of on-chip microcode ROM. |
| `#o036` | 30 | `%REGISTER-LOOP-COUNTER` | W | Hardware microcode loop counter. |
| `#o037` | 31 | `%REGISTER-ADDRESS-MASK` | R/W | **Rev 4 only**: Address mask register. |
| `#o040` | 32 | `%REGISTER-ENTRY-MAXIMUM-ARGUMENTS` | R | Extracted `max-args` field from function entry instruction. |
| `#o041` | 33 | `%REGISTER-LEXICAL-VARIABLE` | R | Offset helper for lexical variable instructions. |
| `#o042` | 34 | `%REGISTER-INSTRUCTION` | R | Currently executing instruction word. |
| `#o043` | 35 | `%REGISTER-IMMEDIATE` | W | Immediate operand staging register. |
| `#o044` | 36 | `%REGISTER-MEMORY-DATA` | R | Last 40-bit word read from memory (`MD`). |
| `#o045` | 37 | `%REGISTER-DATA-PINS` | R/W | Direct diagnostic access to chip data pins. |
| `#o046` | 38 | `%REGISTER-EXTENSION-REGISTER` | R/W | Processor extension register. |
| `#o047` | 39 | `%REGISTER-MICROSECOND-CLOCK` | R/W | **Rev 4 only**: On-chip 32-bit free-running 1 MHz microsecond counter (`i-clocks.lisp:18-45`). |
| `#o050` | 40 | `%REGISTER-ARRAY-HEADER-LENGTH` | R | Extracts element length from an array header word. |
| `#o052` | 42 | `%REGISTER-LOAD-MATCHING-MAP-0` (`#o252`, `#o452`, `#o652`) | W | Conditionally updates map-cache entry for `BAR-0..3` only if VPN already matches. |

### 7.2 Scratchpad Registers (`#o1000`–`#o1041`, all Read/Write)

| Octal | Dec | Symbolic Name | Purpose |
| :---: | :---: | :--- | :--- |
| `#o1000` | 512 | `%REGISTER-TOS` | Top-of-Stack scratchpad shadow register. |
| `#o1001` | 513 | `%REGISTER-EVENT-COUNT` | Event counter. |
| `#o1002` | 514 | `%REGISTER-BINDING-STACK-POINTER` | Current top of special-variable binding stack (`DTP-LOCATIVE`). |
| `#o1003` | 515 | `%REGISTER-CATCH-BLOCK-LIST` | Pointer to innermost active `catch` / `unwind-protect` frame on stack. |
| `#o1004` | 516 | `%REGISTER-CONTROL-STACK-LIMIT` | Normal yellow-zone limit for the control stack (`SP` overflow traps if exceeded). |
| `#o1005` | 517 | `%REGISTER-CONTROL-STACK-EXTRA-LIMIT` | Hard limit when `CR.TRAP-MODE >= TRAP-MODE-EXTRA-STACK`. |
| `#o1006` | 518 | `%REGISTER-BINDING-STACK-LIMIT` | Upper limit VMA for the binding stack. |
| `#o1007` | 519 | `%REGISTER-PHT-BASE` | Base VMA (in Zone 31 `VMA=PMA` space) of the Page Hash Table. |
| `#o1010` | 520 | `%REGISTER-PHT-MASK` | Bitmask (`(pht_size_in_words - 8)`) applied to `PHT-HASH` output (`<2:0>` = 0). |
| `#o1011` | 521 | `%REGISTER-COUNT-MAP-RELOADS` | Counter incremented on hardware/microcode map-cache reloads. |
| `#o1012` | 522 | `%REGISTER-LIST-CACHE-AREA` | Area number owning the current list allocation cache (`%allocate-list-block`). |
| `#o1013` | 523 | `%REGISTER-LIST-CACHE-ADDRESS` | Next free `DTP-LOCATIVE` in the list allocation cache. |
| `#o1014` | 524 | `%REGISTER-LIST-CACHE-LENGTH` | Remaining free words (`DTP-FIXNUM`) in the list allocation cache. |
| `#o1015` | 525 | `%REGISTER-STRUCTURE-CACHE-AREA` | Area number owning the current structure allocation cache (`%allocate-structure-block`). |
| `#o1016` | 526 | `%REGISTER-STRUCTURE-CACHE-ADDRESS` | Next free `DTP-LOCATIVE` in the structure allocation cache. |
| `#o1017` | 527 | `%REGISTER-STRUCTURE-CACHE-LENGTH` | Remaining free words (`DTP-FIXNUM`) in the structure allocation cache. |
| `#o1020` | 528 | `%REGISTER-DYNAMIC-BINDING-CACHE-BASE` | Base VMA of deep-binding cache table. |
| `#o1021` | 529 | `%REGISTER-DYNAMIC-BINDING-CACHE-MASK` | Hash mask for deep-binding cache table. |
| `#o1022` | 530 | `%REGISTER-CHOICE-POINTER` | Logic programming trail/choice-point pointer. |
| `#o1023` | 531 | `%REGISTER-STRUCTURE-STACK-CHOICE-POINTER` | Logic programming structure-stack choice pointer. |
| `#o1024` | 532 | `%REGISTER-FEP-MODE-TRAP-VECTOR-ADDRESS` | Base VMA of the trap vector when `CR.TRAP-MODE == TRAP-MODE-FEP` (`3`). |
| `#o1026` | 534 | `%REGISTER-MAPPING-TABLE-CACHE` | Cached generic-function / flavor mapping table pointer. |
| `#o1027` | 535 | `%REGISTER-MAPPING-TABLE-LENGTH` | Cached mapping table length. |
| `#o1030` | 536 | `%REGISTER-STACK-FRAME-MAXIMUM-SIZE` | Maximum allowed stack frame size (`128` words). |
| `#o1031` | 537 | `%REGISTER-STACK-CACHE-DUMP-QUANTUM` | Number of words (`16`..`64`) scrolled to/from memory on stack-cache overflow/underflow. |
| `#o1040` | 544 | `%REGISTER-CONSTANT-NIL` | Hardware scratchpad holding canonical `DTP-NIL` (`#o24`). |
| `#o1041` | 545 | `%REGISTER-CONSTANT-T` | Hardware scratchpad holding canonical `DTP-SYMBOL` `T`. |

### 7.3 Control Register (`%REGISTER-CONTROL-REGISTER`, `#o14`) Bitfields (`sysdef.lisp:893-933`)

```
 31  30 29 28 27 26 25 24 23  22  21 20 19  18  17   16               9   8   7                0
+------+--+--+--+--+--+--+---+---+-----+------+----+-------------------+-----+------------------+
| TRAP |IT|CT|TP|CC|CB|TE|CIP|CST| 00  | DISP |APLY| CALLER-FRAME-SIZE |EXTRA|  ARGUMENT-SIZE   |
| MODE |  |  |  |  |  |  |   |   |     | (2b) |(1b)|       (8b)        | ARG |       (8b)       |
+------+--+--+--+--+--+--+---+---+-----+------+----+-------------------+-----+------------------+
```

| Bit Range | Symbolic Name | Description |
| :--- | :--- | :--- |
| `<7:0>` | `%%CR.ARGUMENT-SIZE` | Number of arguments + 2 frame header words (`N + 2`) in the current stack frame (`FP + CR.ARGUMENT-SIZE == LP`). |
| `<8>` | `%%CR.EXTRA-ARGUMENT` | `1` if an implicit extra argument (such as a lexical closure environment or generic-dispatch datum) was pushed onto the frame. |
| `<16:9>` | `%%CR.CALLER-FRAME-SIZE` | Distance in words (`FP - caller_FP`) from the current Frame Pointer back to the caller's Frame Pointer. |
| `<17>` | `%%CR.APPLY` | `1` if the current frame was invoked via `FINISH-CALL-N-APPLY` or `FINISH-CALL-TOS-APPLY` (last argument on stack was a spread list). |
| `<19:18>` | `%%CR.VALUE-DISPOSITION` | How the caller expects return values from this frame: `0 = EFFECT` (discard), `1 = VALUE` (push 1 value), `2 = RETURN` (tail-return to caller's caller), `3 = MULTIPLE` (push $K$ values + fixnum $K$). |
| `<21:20>` | *(Reserved)* | Always `0`. |
| `<22>` | `%%CR.CALL-STARTED` | `1` between a `StartCall` instruction (`#o010` or fullword `#o50..#o57`) and the matching `FinishCall` (`#o134..#o137`). Inhibits sequence breaks. |
| `<23>` | `%%CR.CLEANUP-IN-PROGRESS` | `1` while executing an `unwind-protect`, binding cleanup, or exit-trap handler triggered during frame return. |
| `<24>` | `%%CR.TRAP-ON-EXIT-BIT` | Part of `%%CR.CLEANUP-BITS <26:24>`: triggers `%TRAP-VECTOR-TRACE` when exiting this frame. |
| `<25>` | `%%CR.CLEANUP-BINDINGS` | Part of `%%CR.CLEANUP-BITS <26:24>`: `1` if special variables were bound (`bind-locative`) in this frame and must be unbound on return. |
| `<26>` | `%%CR.CLEANUP-CATCH` | Part of `%%CR.CLEANUP-BITS <26:24>`: `1` if a `catch-open` block is active inside this frame and must be unwound on return. |
| `<27>` | `%%CR.TRACE-PENDING` | Part of `%%CR.TRACE-BITS <29:27>`: trace trap pending. |
| `<28>` | `%%CR.CALL-TRACE` | Part of `%%CR.TRACE-BITS <29:27>`: trap on function call entry. |
| `<29>` | `%%CR.INSTRUCTION-TRACE` | Part of `%%CR.TRACE-BITS <29:27>`: trap after every macroinstruction. |
| `<31:30>` | `%%CR.TRAP-MODE` | Current privilege/trap mode: `0 = TRAP-MODE-EMULATOR` (normal Lisp), `1 = TRAP-MODE-EXTRA-STACK` (uses `%REGISTER-CONTROL-STACK-EXTRA-LIMIT`), `2 = TRAP-MODE-IO` (inhibits sequence breaks & stack overflow), `3 = TRAP-MODE-FEP` (dispatches traps through `%REGISTER-FEP-MODE-TRAP-VECTOR-ADDRESS`). |

### 7.4 Preempt Register (`%REGISTER-PREEMPT-REGISTER`, `#o23`, `sysdef.lisp:935-942`)

- **Bit 0 (`%%PREEMPT-REGISTER-PREEMPT-REQUEST`)**: Set by software to request a sequence break at the next `check-preempt-request` (`#o054`) instruction.
- **Bit 1 (`%%PREEMPT-REGISTER-INTERRUPT-PENDING`)**: Set by hardware (`IRQ*` pin) when an external device interrupt is asserted; causes `check-preempt-request` or trap entry to vector to `%TRAP-VECTOR-INTERRUPT` (`#o53`).
- **Bit 2 (`%%PREEMPT-REGISTER-ATOMIC`)**: Atomic lock bit.
- **Bit 3 (`%%PREEMPT-REGISTER-CLEANUP-IN-PROGRESS`)**: Cleanup lock bit.
