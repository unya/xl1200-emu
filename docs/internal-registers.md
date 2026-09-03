# Symbolics Ivory Internal Hardware Registers

This document provides a comprehensive technical reference for the internal hardware registers of the Symbolics Ivory processor (I-Machine), derived from the official *I-Machine Architecture Specification* (Table 11, Section 3.1.2) and confirmed against OpenGenera VLM implementation sources (`linux-vlm/c-emulator/ivory.h`, `initialization.c`).

---

## 1. Overview & Register Access

Internal hardware registers control the processor's execution pipeline, memory architecture, stack caching, paging/address translation, and garbage collection mechanisms.

Registers are accessed via two subprimitive macroinstructions:
- **`%read-internal-register`** (Opcode `0o0154` / `108`):
  Reads the contents of the specified internal register and pushes the result onto the control stack. The returned object always has its CDR code forced to `cdr-next` (`00_2`). Any internal CDR bits held by the physical register cannot be read by this instruction.
- **`%write-internal-register`** (Opcode `0o0155` / `109`):
  Pops a word from the control stack (or takes an operand) and writes it into the addressed internal register.

> [!NOTE]
> **Rotate-Latch Register**: The internal barrel shifter/rotate latch does not have an address in the register table and cannot be accessed via `%read-internal-register` or `%write-internal-register`.

---

## 2. Complete Internal Register Map

Addresses are given in **octal**, which is the canonical notation used by Symbolics hardware documentation and assembler definitions.

| Octal Addr | Hex Addr | R/W | Type | Register Name | Description & Functional Purpose |
|:---|:---|:---:|:---:|:---|:---|
| `0o0000` | `0x00` | — | — | **EA** | Reserved for processor microcode / internal effective address. |
| `0o0001` | `0x01` | RW | `locative` | **Frame Pointer (FP)** | Points to the base of the current active control stack frame. |
| `0o0002` | `0x02` | RW | `locative` | **Local Pointer (LP)** | Points to the start of locals in the current stack frame. |
| `0o0003` | `0x03` | RW | `locative` | **Stack Pointer (SP)** | Points to the top valid word on the control stack (TOS is at `SP[0]`). |
| `0o0004` | `0x04` | — | — | **MacroSP** | Reserved for microcode internal stack pointer tracking. |
| `0o0005` | `0x05` | RW | `locative` | **Stack Cache Lower Bound** | Base virtual address currently encached in on-chip stack cache. |
| `0o0006` | `0x06` | RW | `loc/pa` | **BAR0 Contents** | Block Address Register 0: base pointer for block stream 0. |
| `0o0206` | `0x86` | RW | `loc/pa` | **BAR1 Contents** | Block Address Register 1: base pointer for block stream 1. |
| `0o0406` | `0x106`| RW | `loc/pa` | **BAR2 Contents** | Block Address Register 2: base pointer for block stream 2. |
| `0o0606` | `0x186`| RW | `loc/pa` | **BAR3 Contents** | Block Address Register 3: base pointer for block stream 3. |
| `0o0007` | `0x07` | R | `fixnum` | **BAR0 Hashed** | PHT hash offset generated from virtual address currently in BAR0. |
| `0o0207` | `0x87` | R | `fixnum` | **BAR1 Hashed** | PHT hash offset generated from virtual address currently in BAR1. |
| `0o0407` | `0x107`| R | `fixnum` | **BAR2 Hashed** | PHT hash offset generated from virtual address currently in BAR2. |
| `0o0607` | `0x187`| R | `fixnum` | **BAR3 Hashed** | PHT hash offset generated from virtual address currently in BAR3. |
| `0o0010` | `0x08` | — | — | **EPC** | Emulation PC (internal microcode instruction pointer). |
| `0o0011` | `0x09` | — | — | **DPC** | Decoded PC (internal pipeline decode stage pointer). |
| `0o0012` | `0x0A` | RW | `pc` | **Continuation (PC)** | Program Counter for resume/return; points to halfword instruction. |
| `0o0013` | `0x0B` | RW | `fixnum` | **DP Op / ALU Rotate Control** | Controls ALU mode, barrel rotator shift counts, and deposit/extract fields. |
| `0o0014` | `0x0C` | RW | `fixnum` | **Control Register (CR)** | Global processor operating mode, trap masks, trace, and stack status. |
| `0o0015` | `0x0D` | RW | `fixnum` | **CR Argument Size** | Shadow/argument count sizing register associated with control status. |
| `0o0016` | `0x0E` | RW | `fixnum` | **Ephemeral Oldspace** | Bitmask (32 bits) designating which half of each ephemeral level is oldspace. |
| `0o0017` | `0x0F` | RW | `fixnum` | **Zone Oldspace** | Bitmask (32 bits) designating which 128 MW zones are currently condemned oldspace. |
| `0o0020` | `0x10` | R | `fixnum` | **Chip Revision** | Hardware silicon revision number (Rev 0 through Rev 5+). |
| `0o0021` | `0x11` | RW | `fixnum` | **FP Coprocessor Present** | Flag/configuration indicating attached floating-point unit coprocessor. |
| `0o0022` | `0x12` | — | — | *(Reserved)* | Reserved for future implementation extensions. |
| `0o0023` | `0x13` | RW | `fixnum` | **Preempt Register** | Timer and preempt request interrupt register (rescheduling signal). |
| `0o0024` | `0x14` | RW | `fixnum` | **I-Cache Control** | Enables, flushes, or disables the on-chip instruction cache. |
| `0o0025` | `0x15` | RW | `fixnum` | **Prefetcher Control** | Configuration for instruction stream prefetch buffer and branch predictor. |
| `0o0026` | `0x16` | RW | `fixnum` | **Map Cache Control** | Controls the on-chip hardware address translation map cache. |
| `0o0027` | `0x17` | RW | `fixnum` | **Memory Control** | Bus cycle timings, parity/ECC enable, and memory system options. |
| `0o0030` | `0x18` | R | `fixnum` | **ECC Log** | Syndrome and status log for detected ECC single/double-bit memory errors. |
| `0o0031` | `0x19` | R | `fixnum` | **ECC Log Address** | Physical memory address that triggered the most recent ECC error. |
| `0o0032` | `0x1A` | W | — | **Invalidate Map BAR0** | Invalidates map cache entry matching the virtual address in BAR0. |
| `0o0232` | `0x9A` | W | — | **Invalidate Map BAR1** | Invalidates map cache entry matching the virtual address in BAR1. |
| `0o0432` | `0x11A`| W | — | **Invalidate Map BAR2** | Invalidates map cache entry matching the virtual address in BAR2. |
| `0o0632` | `0x19A`| W | — | **Invalidate Map BAR3** | Invalidates map cache entry matching the virtual address in BAR3. |
| `0o0033` | `0x1B` | W | — | **Load Map BAR0** | Forces map cache reload for virtual address held in BAR0. |
| `0o0233` | `0x9B` | W | — | **Load Map BAR1** | Forces map cache reload for virtual address held in BAR1. |
| `0o0433` | `0x11B`| W | — | **Load Map BAR2** | Forces map cache reload for virtual address held in BAR2. |
| `0o0633` | `0x19B`| W | — | **Load Map BAR3** | Forces map cache reload for virtual address held in BAR3. |
| `0o0034` | `0x1C` | RW | `fixnum` | **Stack Cache Overflow Limit** | Upper bound for stack cache before triggering automatic spill to main memory. |
| `0o0035` | `0x1D` | R | `fixnum` | **Ucode ROM Contents** | Microcode PROM readback interface for chip diagnostics. |
| `0o0037` | `0x1F` | RW | `fixnum` | **Address Mask** | Physical/virtual address width masking register. |
| `0o0040` | `0x20` | RW | `fixnum` | **Entry Max Arguments** | Function entry instruction argument checking limit. |
| `0o0041` | `0x21` | RW | `locative` | **Lexical Variable Pointer** | Pointer to lexical environment frame during closure calls. |
| `0o0042` | `0x22` | RW | `fixnum` | **Instruction Register** | Latch holding current executing halfword or fullword instruction. |
| `0o0044` | `0x24` | RW | `fixnum` | **Memory Data (MD)** | Memory bus data buffer register. |
| `0o0045` | `0x25` | RW | `fixnum` | **Data Pins** | Direct diagnostic access to external processor data bus pins. |
| `0o0046` | `0x26` | RW | `fixnum` | **Extension Register** | High-order bits / quotient extension for 64-bit multiply/divide operations. |
| `0o0047` | `0x27` | RW | `fixnum` | **Microsecond Clock** | Free-running hardware real-time clock counter (1 MHz resolution). |
| `0o0050` | `0x28` | RW | `fixnum` | **Array Header Length** | Internal register used during array header parsing and instantiation. |
| `0o0052` | `0x2A` | W | `loc/pa` | **Load BAR0** | Loads BAR0 and initiates address translation and prefetch cycle. |
| `0o0252` | `0xAA` | W | `loc/pa` | **Load BAR1** | Loads BAR1 and initiates address translation and prefetch cycle. |
| `0o0452` | `0x12A`| W | `loc/pa` | **Load BAR2** | Loads BAR2 and initiates address translation and prefetch cycle. |
| `0o0652` | `0x1AA`| W | `loc/pa` | **Load BAR3** | Loads BAR3 and initiates address translation and prefetch cycle. |
| `0o1000` | `0x200`| RW | `locative` | **Top of Stack (TOS)** | Direct access to top-of-stack cached data word without adjusting SP. |
| `0o1001` | `0x201`| RW | `fixnum` | **Array Event Count** | Global generation counter incremented on array modifications/reallocations. |
| `0o1002` | `0x202`| RW | `locative` | **Binding Stack Pointer** | Pointer to top of dynamic binding stack (`sys:binding-stack-pointer`). |
| `0o1003` | `0x203`| RW | `locative` | **Catch Block Pointer** | Pointer to innermost active catch / `unwind-protect` frame list. |
| `0o1004` | `0x204`| RW | `locative` | **Control Stack Limit** | Soft threshold boundary for control stack overflow trap. |
| `0o1005` | `0x205`| RW | `locative` | **Control Stack Extra Limit** | Hard limit for emergency overflow handling (handler execution margin). |
| `0o1006` | `0x206`| RW | `locative` | **Binding Stack Limit** | Upper boundary for dynamic binding stack overflow detection. |
| `0o1007` | `0x207`| RW | `locative` | **PHT Base** | Physical memory address of the first word (`PHT0`) of the Page Hash Table. |
| `0o1010` | `0x208`| RW | `fixnum` | **PHT Mask** | Bitmask equal to `((pht_buckets - 1) << 3)` used in hash index masking. |
| `0o1011` | `0x209`| RW | `fixnum` | **Count Map Reloads** | Performance monitoring counter tracking total hardware map cache reloads. |
| `0o1012` | `0x20A`| RW | `locative` | **List Cache Area** | Allocation area associated with list structure cache. |
| `0o1013` | `0x20B`| RW | `locative` | **List Cache Address** | Current free pointer within the list allocation cache buffer. |
| `0o1014` | `0x20C`| RW | `fixnum` | **List Cache Length** | Remaining free word capacity within active list cache buffer. |
| `0o1015` | `0x20D`| RW | `locative` | **Structure Cache Area** | Allocation area associated with structure/instance cache. |
| `0o1016` | `0x20E`| RW | `locative` | **Structure Cache Address**| Free pointer within the structure cache allocation buffer. |
| `0o1017` | `0x20F`| RW | `fixnum` | **Structure Cache Length** | Remaining capacity within structure cache allocation buffer. |
| `0o1020` | `0x210`| RW | `locative` | **Dynamic Binding Cache Base**| Base address of table accelerating dynamic variable lookups. |
| `0o1021` | `0x211`| RW | `fixnum` | **Dynamic Binding Cache Mask**| Mask for hash lookup within dynamic binding cache table. |
| `0o1022` | `0x212`| RW | `locative` | **Choice Pointer** | Prolog/logic programming choice point pointer. |
| `0o1023` | `0x213`| RW | `locative` | **Structure Stack Choice Pointer** | Choice point marker for logic variable structure stack. |
| `0o1024` | `0x214`| RW | `locative` | **FEP Mode Trap Vector** | Base vector address for traps executing under Front End Processor mode. |
| `0o1026` | `0x216`| RW | `locative` | **Mapping Table Cache** | Pointer to system virtual-to-storage mapping table descriptor. |
| `0o1027` | `0x217`| RW | `fixnum` | **Mapping Table Length** | Size of virtual memory mapping table. |
| `0o1030` | `0x218`| RW | `fixnum` | **Maximum Frame Size** | Maximum allowed single stack frame size before triggering frame overflow. |
| `0o1031` | `0x219`| RW | `fixnum` | **Stack Cache Dump Quantum** | Number of words written out per burst during cache scrolling. |
| `0o1040` | `0x220`| R | `symbol` | **Constant NIL** | Read-only hardwired reference to the canonical `NIL` symbol (`0o001011000`). |
| `0o1041` | `0x221`| R | `symbol` | **Constant T** | Read-only hardwired reference to the canonical `T` symbol (`0o001011005`). |

---

## 3. Key Register Bitfields & Functional Semantics

### 3.1 Processor Control Register (`0o0014`)

The Control Register contains flags governing instruction execution, traps, and stack states:
- **Bits <7:0>**: Current frame caller argument count / value matchup state.
- **Bit <8>**: `TrapMode`: `0` = Normal Lisp mode; `1` = FEP/micro-trap mode (uses FEP stack and trap table).
- **Bit <9>**: `SequenceBreakEnable`: Globally enables or disables asynchronous thread/scheduler interrupts.
- **Bit <10>**: `PreemptPending`: Asserted when the microsecond timer or external bus signals a context switch.
- **Bit <11>**: `ArithmeticOverflowEnable`: Controls whether integer arithmetic overflows trap or yield bignums.
- **Bit <12>**: `FloatOverflowEnable`: Controls floating-point overflow trap behavior.
- **Bit <13>**: `FloatDivideByZeroEnable`: Floating-point zero-division trap enable.
- **Bit <14>**: `FloatUnderflowEnable`: Floating-point underflow trap enable.
- **Bits <20:16>**: `TraceControls`: Instruction step, branch trace, and single-cycle tracing.
- **Bit <27>**: `TracePending`: Asserted when a hardware instruction trace trap is pending.

### 3.2 Block Address Registers (BAR0–BAR3, `0o0006`, `0o0206`, `0o0406`, `0o0606`)

Ivory contains four on-chip Block Address Registers (`BAR0` through `BAR3`) designed for high-throughput sequential data movement (array copies, vector processing, and stack BLT):
- Each BAR holds a 32-bit virtual or physical address pointer and an access mode.
- Instructions like `%block-n-read`, `%block-n-read-shift`, `%block-n-read-test`, and `%block-n-write` use memory block cycles to transfer data at full bus burst speed, auto-incrementing the address.
- Registers `0o0007`, `0o0207`, `0o0407`, and `0o0607` provide read-only hardware-accelerated PHT hash offsets for the virtual addresses loaded into the respective BARs.
- Writing to `Load BAR` (`0o0052`..`0o0652`) initiates translation hardware prefetching for the stream.

### 3.3 Garbage Collector Oldspace Registers (`0o0016`, `0o0017`)

Ivory provides architectural hardware support for generational/ephemeral garbage collection:
- **`Zone Oldspace` (`0o0017`)**:
  - Contains a 32-bit vector where each bit corresponds to one of the 32 virtual memory zones (128 Mwords each).
  - A set bit marks the entire zone as "condemned" (oldspace).
  - Reading a pointer to an oldspace zone automatically triggers a hardware **transport trap** (`TransportTrap`), allowing the garbage collector to copy the object to newspace on the fly.
  - Bit 0 (ephemeral zone 0) and Bit 31 (unmapped physical zone) are ignored.
- **`Ephemeral Oldspace` (`0o0016`)**:
  - Zone 0 is partitioned into 32 ephemeral generation levels.
  - Each level is split into two halves (Old and New).
  - The 32 bits of this register specify which half (upper vs. lower) is currently oldspace for each ephemeral generation.

### 3.4 Stack Cache Management Registers (`0o0001`–`0o0005`, `0o0034`, `0o1031`)

To eliminate memory bus traffic for stack frames, Ivory features an on-chip stack cache:
- **`FP` (`0o0001`)**, **`LP` (`0o0002`)**, **`SP` (`0o0003`)**: Locative pointers within the current execution frame.
- **`Stack Cache Lower Bound` (`0o0005`)**: Virtual address of the oldest valid stack frame residing in the on-chip SRAM.
- **`Stack Cache Overflow Limit` (`0o0034`)**: Highest virtual address that can be pushed before triggering an automatic stack dump.
- **`Stack Cache Dump Quantum` (`0o1031`)**: Number of words written out to main memory per burst cycle when the stack cache scrolls down/up.
