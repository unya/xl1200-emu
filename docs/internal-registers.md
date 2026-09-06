# Symbolics Ivory Internal & Board Register Specification

This document provides a comprehensive technical reference for the internal hardware registers of the Symbolics Ivory processor (I-Machine) and the platform-level hardware registers across the **Merlin** (XL400, XL1200, XL1201, UX400, UX1200) and **Domino** (NXP1000, Minima) architectures.

All definitions and bitfield offsets are derived from canonical Genera 8.3 system sources:
- [`genera-original/sys.sct/i-sys/sysdef.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/i-sys/sysdef.lisp) (processor word formats, control registers, ALU, memory, map cache, crash states)
- [`genera-original/sys.sct/i-sys/sysdf1.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/i-sys/sysdf1.lisp) (scratchpad and external bus register partitioning, BAR selects, communication areas)
- [`genera-original/sys.sct/i-sys/io-register-definitions.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/i-sys/io-register-definitions.lisp) (Merlin ECO & interrupt registers; Domino control, reset, interrupt, and DS1286 NVRAM registers)
- [`genera-original/sys.sct/i-sys/configuration.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/i-sys/configuration.lisp) (machine model identification, board flavors, ECO registers)

---

## 1. Architectural Address Partitioning

The Ivory processor provisions **2,000 internal register addresses** (in octal), partitioned as defined in `sysdf1.lisp`:

```text
Bits:    9           0
         1 --- --- ---   Scratchpad locations (0o1000 .. 0o1037)
         0 BB- --- ---   External-bus registers (0o0000 .. 0o0777)
```

Where `BB` is the 2-bit **BAR select field** (bits `<8:7>`), selecting Block Address Register 0, 1, 2, or 3 for registers that are replicated per BAR:
- `BB = 00`: BAR 0 (offset `0o0000`)
- `BB = 01`: BAR 1 (offset `0o0200`)
- `BB = 10`: BAR 2 (offset `0o0400`)
- `BB = 11`: BAR 3 (offset `0o0600`)

---

## 2. Scratchpad Registers (`0o1000` .. `0o1037`)

Scratchpad registers reside on-chip and hold processor execution contexts, stack limits, memory mapping pointers, and hardwired constants:

| Octal | Hex | R/W | Type | Name in `sysdf1.lisp` | Description |
|:---|:---|:---:|:---:|:---|:---|
| `0o1000` | `0x200` | RW | `locative` | `%REGISTER-TOS` | Direct access to top-of-stack cached data word without altering SP. |
| `0o1001` | `0x201` | RW | `fixnum` | `%REGISTER-EVENT-COUNT` | Global generation counter incremented on array/structure reallocation. |
| `0o1002` | `0x202` | RW | `locative` | `%REGISTER-BINDING-STACK-POINTER` | Pointer to top of dynamic binding stack (`sys:binding-stack-pointer`). |
| `0o1003` | `0x203` | RW | `locative` | `%REGISTER-CATCH-BLOCK-LIST` | Pointer to innermost active catch / `unwind-protect` frame header list. |
| `0o1004` | `0x204` | RW | `locative` | `%REGISTER-CONTROL-STACK-LIMIT` | Soft threshold boundary for control stack overflow trap. |
| `0o1005` | `0x205` | RW | `locative` | `%REGISTER-CONTROL-STACK-EXTRA-LIMIT` | Hard limit for emergency overflow handling (execution margin on extra stack). |
| `0o1006` | `0x206` | RW | `locative` | `%REGISTER-BINDING-STACK-LIMIT` | Upper boundary for dynamic binding stack overflow detection. |
| `0o1007` | `0x207` | RW | `locative` | `%REGISTER-PHT-BASE` | Physical memory address of the first word (`PHT0`) of the Page Hash Table. |
| `0o1010` | `0x208` | RW | `fixnum` | `%REGISTER-PHT-MASK` | Bitmask equal to `((pht_buckets - 1) << 3)` used in hash index calculation. |
| `0o1011` | `0x209` | RW | `fixnum` | `%REGISTER-COUNT-MAP-RELOADS` | Performance counter tracking total hardware map cache reload cycles. |
| `0o1012` | `0x20A` | RW | `locative` | `%REGISTER-LIST-CACHE-AREA` | Allocation area currently associated with the cons/list allocation cache. |
| `0o1013` | `0x20B` | RW | `locative` | `%REGISTER-LIST-CACHE-ADDRESS` | Current free pointer within the list allocation cache buffer. |
| `0o1014` | `0x20C` | RW | `fixnum` | `%REGISTER-LIST-CACHE-LENGTH` | Remaining free word capacity within active list cache buffer. |
| `0o1015` | `0x20D` | RW | `locative` | `%REGISTER-STRUCTURE-CACHE-AREA` | Allocation area associated with structure/instance allocation cache. |
| `0o1016` | `0x20E` | RW | `locative` | `%REGISTER-STRUCTURE-CACHE-ADDRESS` | Free pointer within structure cache allocation buffer. |
| `0o1017` | `0x20F` | RW | `fixnum` | `%REGISTER-STRUCTURE-CACHE-LENGTH` | Remaining word capacity within structure cache allocation buffer. |
| `0o1020` | `0x210` | RW | `locative` | `%REGISTER-DYNAMIC-BINDING-CACHE-BASE` | Base address of on-chip table accelerating special variable lookups. |
| `0o1021` | `0x211` | RW | `fixnum` | `%REGISTER-DYNAMIC-BINDING-CACHE-MASK` | Mask for hash index into dynamic binding cache table. |
| `0o1022` | `0x212` | RW | `locative` | `%REGISTER-CHOICE-POINTER` | Prolog/logic programming choice point pointer. |
| `0o1023` | `0x213` | RW | `locative` | `%REGISTER-STRUCTURE-STACK-CHOICE-POINTER` | Choice point pointer for logic variable structure stack. |
| `0o1024` | `0x214` | RW | `locative` | `%REGISTER-FEP-MODE-TRAP-VECTOR-ADDRESS`| Base vector address for traps executing under Front End Processor mode. |
| `0o1026` | `0x216` | RW | `locative` | `%REGISTER-MAPPING-TABLE-CACHE` | Pointer to system virtual-to-storage mapping table descriptor. |
| `0o1027` | `0x217` | RW | `fixnum` | `%REGISTER-MAPPING-TABLE-LENGTH` | Number of entries in the mapping table cache. |
| `0o1030` | `0x218` | RW | `fixnum` | `%REGISTER-STACK-FRAME-MAXIMUM-SIZE` | Maximum allowed single stack frame size before triggering frame overflow. |
| `0o1031` | `0x219` | RW | `fixnum` | `%REGISTER-STACK-CACHE-DUMP-QUANTUM` | Number of words flushed per burst during stack cache spill scrolling. |
| `0o1036` | `0x21E` | R | `symbol` | `%REGISTER-CONSTANT-NIL` | Hardwired reference to canonical `NIL` symbol (`0o001011000`). |
| `0o1037` | `0x21F` | R | `symbol` | `%REGISTER-CONSTANT-T` | Hardwired reference to canonical `T` symbol (`0o001011005`). |

---

## 3. External-Bus Registers (`0o0000` .. `0o0052`)

External-bus registers are decoded by the processor's bus interface. Some registers have distinct meanings when read versus written:

| Octal Addr | Hex Addr | Mode | Name in `sysdf1.lisp` | Description |
|:---|:---|:---:|:---|:---|
| `0o0000` | `0x00` | R | `%REGISTER-EA` | Effective address register (read). |
| `0o0000` | `0x00` | W | `%REGISTER-EA-REG` | Effective address register (write). |
| `0o0001` | `0x01` | RW | `%REGISTER-FP` | **Frame Pointer**: base of current active stack frame. |
| `0o0002` | `0x02` | RW | `%REGISTER-LP` | **Local Pointer**: base of locals in current stack frame. |
| `0o0003` | `0x03` | R | `%REGISTER-E.SP` | **Stack Pointer (Execution)**: top of valid stack data. |
| `0o0003` | `0x03` | W | `%REGISTER-D.SP` | **Stack Pointer (Destination)**: write new SP value. |
| `0o0004` | `0x04` | R | `%REGISTER-C.MACRO-SP` | Macroinstruction stack pointer tracking. |
| `0o0005` | `0x05` | RW | `%REGISTER-STACK-CACHE-LOWER-BOUND` | Lowest virtual address currently held in on-chip stack cache. |
| `0o0006` | `0x06` | RW | `%REGISTER-BAR-0` | **Block Address Register 0** (offset `0o0206`=BAR1, `0o0406`=BAR2, `0o0606`=BAR3). |
| `0o0007` | `0x07` | R | `%REGISTER-PHT-HASH-0` | Hardware PHT hash offset for virtual address in BAR0 (`0o0207`=BAR1, `0o0407`=BAR2, `0o0607`=BAR3). |
| `0o0010` | `0x08` | R | `%REGISTER-E.PC` | Execution Program Counter (current instruction PC). |
| `0o0010` | `0x08` | W | `%REGISTER-I.PC` | Instruction Program Counter (write branch/jump destination). |
| `0o0011` | `0x09` | R | `%REGISTER-D.PC` | Destination Program Counter (next instruction PC). |
| `0o0012` | `0x0A` | RW | `%REGISTER-CONTINUATION` | Saved return continuation (PC + tag/cdr) for call/return. |
| `0o0013` | `0x0B` | RW | `%REGISTER-ALU-AND-ROTATE-CONTROL`| ALU function, byte rotator positions, and condition flags. |
| `0o0014` | `0x0C` | RW | `%REGISTER-CONTROL-REGISTER` | Central processor control register (trap mode, trace, frame sizes). |
| `0o0015` | `0x0D` | R | `%REGISTER-CR.ARGUMENT-SIZE` | Argument size subfield of control register. |
| `0o0016` | `0x0E` | RW | `%REGISTER-EPHEMERAL-OLDSPACE-REGISTER` | Bitmask selecting oldspace generation for 32 ephemeral levels. |
| `0o0017` | `0x0F` | RW | `%REGISTER-ZONE-OLDSPACE-REGISTER` | 32-bit vector marking condemned oldspace zones (triggers transport trap). |
| `0o0020` | `0x10` | R | `%REGISTER-CHIP-REVISION` | Hardware Ivory chip revision identifier (Rev 1, 2, 3, 4). |
| `0o0021` | `0x11` | RW | `%REGISTER-FP-COPROCESSOR-PRESENT`| FPA hardware presence and enable/disable flag. |
| `0o0022` | `0x12` | R | `%REGISTER-MICROCODE-RETURN-ADDRESS`| Microcode sequencer return link. |
| `0o0023` | `0x13` | RW | `%REGISTER-PREEMPT-REGISTER` | Preempt request and pending flags. |
| `0o0024` | `0x14` | RW | `%REGISTER-ICACHE-CONTROL` | Instruction cache enable and control bit. |
| `0o0025` | `0x15` | RW | `%REGISTER-PREFETCHER-CONTROL` | Instruction prefetcher enable and low/high water marks. |
| `0o0026` | `0x16` | RW | `%REGISTER-MAP-CACHE-CONTROL` | Hardware address translation map cache control. |
| `0o0027` | `0x17` | RW | `%REGISTER-MEMORY-CONTROL` | Memory controller ECC enable, check bits, interleave masks. |
| `0o0030` | `0x18` | R | `%REGISTER-ECC-LOG` | ECC error status, lost error bit, syndrome byte, and access mask. |
| `0o0031` | `0x19` | R | `%REGISTER-ECC-LOG-ADDRESS` | Physical bus address that triggered the most recent ECC error. |
| `0o0032` | `0x1A` | W | `%REGISTER-INVALIDATE-MAP-0` | Invalidate map cache entry for address in BAR0 (`0o0232`=BAR1, `0o0432`=BAR2, `0o0632`=BAR3). |
| `0o0033` | `0x1B` | W | `%REGISTER-LOAD-MAP-0` | Force-load translation map entry for address in BAR0 (`0o0233`=BAR1, `0o0433`=BAR2, `0o0633`=BAR3). |
| `0o0034` | `0x1C` | RW | `%REGISTER-STACK-CACHE-OVERFLOW-LIMIT`| Upper bound virtual address before stack cache triggers spill trap. |
| `0o0035` | `0x1D` | R | `%REGISTER-UCODE-ROM-CONTENTS` | Diagnostic read of internal microcode ROM word. |
| `0o0036` | `0x1E` | W | `%REGISTER-LOOP-COUNTER` | Hardware loop iteration counter for block instructions. |
| `0o0037` | `0x1F` | RW | `%REGISTER-ADDRESS-MASK` | Hardware physical address masking register (**Rev 4**). |
| `0o0040` | `0x20` | R | `%REGISTER-ENTRY-MAXIMUM-ARGUMENTS`| Function entry parameter maximum arguments check. |
| `0o0041` | `0x21` | R | `%REGISTER-LEXICAL-VARIABLE` | Lexical environment lookup acceleration register. |
| `0o0042` | `0x22` | R | `%REGISTER-INSTRUCTION` | Last decoded macroinstruction register. |
| `0o0043` | `0x23` | W | `%REGISTER-IMMEDIATE` | Immediate operand feed to ALU. |
| `0o0044` | `0x24` | R | `%REGISTER-MEMORY-DATA` | Raw data word read from external memory bus. |
| `0o0045` | `0x25` | RW | `%REGISTER-DATA-PINS` | Direct diagnostic state of 40 physical processor data pins. |
| `0o0046` | `0x26` | RW | `%REGISTER-EXTENSION-REGISTER` | Quotient/remainder extension register for 64-bit multiply/divide. |
| `0o0047` | `0x27` | RW | `%REGISTER-MICROSECOND-CLOCK` | Free-running hardware real-time clock counter (**Rev 4**). |
| `0o0050` | `0x28` | R | `%REGISTER-ARRAY-HEADER-LENGTH` | Array header word parser register. |
| `0o0052` | `0x2A` | W | `%REGISTER-LOAD-MATCHING-MAP-0`| Prefetch and translate entry for BAR0 (`0o0252`=BAR1, `0o0452`=BAR2, `0o0652`=BAR3). |

---

## 4. Key Register Bitfields (from `sysdef.lisp`)

### 4.1 Processor Control Register (`0o0014`)

Defined by `%%CR.*` in `sysdef.lisp`:

```text
 31 30 29 28 27 26 25 24 23 22 21 20 19 18 17 16 15 14 13 12 11 10  9  8  7        0
+-----+--+--+--+--+--+--+--+--+-----+-----+--+-----------------------+--+--------+
| TM  |IT|CT|TP|CC|CB|TE|CP|CS|     |     |VD|AP|   Caller Frame Size   |EA| Arg Size|
+-----+--+--+--+--+--+--+--+--+-----+-----+--+-----------------------+--+--------+
```

| Field Name | Bits | Position | Description |
|:---|:---:|:---:|:---|
| `%%CR.ARGUMENT-SIZE` | 8 | `<7:0>` | Number of spread arguments supplied by caller to current frame. |
| `%%CR.EXTRA-ARGUMENT` | 1 | `<8>` | `1` if call instruction supplied an extra argument. |
| `%%CR.CALLER-FRAME-SIZE` | 8 | `<16:9>` | Control stack frame size of caller (restored upon return). |
| `%%CR.APPLY` | 1 | `<17>` | `1` if call was performed via `APPLY`. |
| `%%CR.VALUE-DISPOSITION` | 2 | `<19:18>` | Caller expected return values: `0`=Effect (ignore), `1`=Value (single), `2`=Return (pass through), `3`=Multiple. |
| `%%CR.CALL-STARTED` | 1 | `<22>` | Asserted between `start-call` and `finish-call`. |
| `%%CR.CLEANUP-IN-PROGRESS` | 1 | `<23>` | Set while executing frame unwinding / catch cleanup code. |
| `%%CR.TRAP-ON-EXIT-BIT` | 1 | `<24>` | Triggers software trap before exiting current stack frame. |
| `%%CR.CLEANUP-BINDINGS` | 1 | `<25>` | Asserted if dynamic variable bindings are active in current frame. |
| `%%CR.CLEANUP-CATCH` | 1 | `<26>` | Asserted if active `catch` / `unwind-protect` blocks exist in frame. |
| `%%CR.TRACE-PENDING` | 1 | `<27>` | Asserted when a hardware instruction trace trap is pending. |
| `%%CR.CALL-TRACE` | 1 | `<28>` | Traps on every function call instruction. |
| `%%CR.INSTRUCTION-TRACE` | 1 | `<29>` | Traps on every executed macroinstruction. |
| `%%CR.TRAP-MODE` | 2 | `<31:30>` | Operational mode: `0`=Emulator, `1`=Extra Stack, `2`=High Priority I/O, `3`=FEP Mode. |

### 4.2 ALU & Rotate Control (`0o0013`)

Defined by `%%ALU-*` in `sysdef.lisp`:
- `%%ALU-BYTE-R` (5 bits, `<4:0>`): Byte rotator right-hand position $R$.
- `%%ALU-BYTE-S` (5 bits, `<9:5>`): Byte rotator size $S$.
- `%%ALU-FUNCTION-BITS` (4 bits, `<13:10>`): ALU sub-operation code.
- `%%ALU-FUNCTION-CLASS` (2 bits, `<15:14>`): `0`=Boolean, `1`=Byte, `2`=Adder, `3`=Multiply/Divide.
- `%%ALU-CONDITION` (5 bits, `<20:16>`): ALU condition selector (`*ALU-CONDITIONS*`):
  - `00`: Signed $\le 0$
  - `01`: Signed $< 0$
  - `02`: Negative
  - `03`: Signed Overflow
  - `04`: Unsigned $\le 0$
  - `05`: Unsigned $< 0$
  - `06`: Zero
  - `07`: High-25 Zero
  - `10`: EQ
  - `11`: Op1 Ephemeral
  - `12`: Op1 Type Acceptable
  - `13`: Op1 Type Condition
  - `14`: Result Type NIL
  - `15`: Op2 Fixnum
  - `16`: False
  - `17`: Result CDR Low
  - `20`: Cleanup Bits Set
  - `21`: Address in Stack Cache
  - `22`: Pending Sequence Break Enabled
  - `23`: Extra Stack Mode
  - `24`: FEP Mode
  - `25`: FP Coprocessor Present
  - `26`: Op1 Oldspace
  - `27`: Stack Cache Overflow
  - `30`: OR Logic Variable
- `%%ALU-CONDITION-SENSE` (1 bit, `<21>`): `0`=True, `1`=False.
- `%%ALU-OUTPUT-CONDITION` (1 bit, `<22>`): (**Rev 3+**).
- `%%ALU-ENABLE-CONDITION-EXCEPTION` (1 bit, `<23>`): (**Rev 3+**).
- `%%ALU-ENABLE-LOAD-CIN` (1 bit, `<24>`): Carry-in load control (**Rev 3+**).

### 4.3 Memory Control & Map Cache Control (`0o0026`, `0o0027`, `0o0030`)

- **Memory Control Register (`0o0027`)**:
  - `%%MEMORY-CONTROL-ECC-ENABLE` (`<0>`): `1`=Enable ECC checking and correction.
  - `%%MEMORY-CONTROL-INTERLEAVE-MASK` (`<2:1>`): `0`=1-way, `1`=2-way, `2`=Infinite, `3`=4-way interleaving.
  - `%%MEMORY-CONTROL-CHECK-BIT-TEST-MODE-ENABLE` (`<3>`): Diagnostic test mode for ECC check bits.
- **ECC Log Register (`0o0030`)**:
  - `%%ECC-LOG-SYNDROME` (`<7:0>`): 8-bit ECC syndrome byte identifying faulted bit.
  - `%%ECC-LOG-ACCESS-MASK` (`<29:27>`): Access type active when error occurred.
  - `%%ECC-LOG-ERROR-LOST` (`<30>`): `1` if subsequent error arrived before previous was cleared.
  - `%%ECC-LOG-ERROR-OCCURRED` (`<31>`): `1` if memory parity/ECC error occurred.
- **Map Cache Control Register (`0o0026`)**:
  - `%%MAP-CACHE-ENABLE` (`<0>`): Enables on-chip hardware address translation map cache.
  - `%%MAP-CACHE-PAGE-MODE-ENABLE` (`<1>`): Enables page-mode DRAM accesses.
  - `%%MAP-CACHE-PAGE-MODE-BANKS` (`<3:2>`): `0`=1 Bank, `1`=2 Banks.

---

## 5. Merlin Hardware Registers (XL400, XL1200, XL1201, UX400, UX1200)

Derived from `io-register-definitions.lisp` and `configuration.lisp`.

### 5.1 Merlin ECO Register
Monitors Engineering Change Order (ECO) revisions of physical motherboard and daughtercards:
- `%%merlin-eco-register-main` (`<3:0>`): Main motherboard ECO revision level.
  - `%%XL1201-eco-subfield-main` (`<3>`): Identifies XL1201 processor boards (`(xl1200-is-xl1201-p)`).
- `%%merlin-eco-register-memory-0` (`<7:4>`): Memory board #0 ECO level.
- `%%merlin-eco-register-memory-1` (`<11:8>`): Memory board #1 ECO level.
- `%%merlin-eco-register-memory-2` (`<15:12>`): Memory board #2 ECO level.
- `%%merlin-eco-register-io-0` (`<19:16>`): I/O board #0 ECO level (forced to 0 on XL400).
- `%%merlin-eco-register-io-1` (`<23:20>`): I/O board #1 ECO level.

### 5.2 Merlin Interrupt Register
Mapped at **`#x201`** (Merlin-I coprocessor address) and **`#x0A00000C`** (Merlin-II physical memory address `%merlin-ii-interrupt-register`):

| Bit | Signal Name | Service Handler in Genera | Description |
|:---:|:---|:---|:---|
| `<0>` | `Timer2` | `merlin-high-priority-timer-interrupt` | High-priority system timer interrupt. |
| `<1>` | `Timer1&0` | `merlin-low-priority-timer-interrupt` | Low-priority system timer interrupt. |
| `<2>` | `VME Low` | `merlin-ii-low-priority-vme-interrupt` | Merlin-II low-priority VMEbus interrupt. |
| `<3>` | `VME High` | `merlin-ii-high-priority-vme-interrupt` | Merlin-II high-priority VMEbus interrupt. |
| `<4>` | `VME Bus` | `merlin-vme-bus-interrupt` | Merlin-I VMEbus interrupt. |
| `<5>` | `VME Trigger` | `merlin-vme-slave-trigger-interrupt` | Merlin-I VME slave trigger. |
| `<6>` | `VME Error` | `merlin-vme-bus-error-interrupt` | Merlin-I VME bus error. |
| `<8>` | `SCSI Controller`| `merlin-scsi-controller-interrupt` | WD33C93 SCSI controller interrupt. |
| `<9>` | `SCSI Trigger` | `merlin-scsi-trigger-interrupt` | SCSI DMA trigger event. |
| `<10>`| `SCSI Overrun` | `merlin-scsi-overrun-interrupt` | SCSI FIFO buffer overrun. |
| `<11>`| `SCSI Reset` | `merlin-scsi-reset-interrupt` | SCSI bus reset detected. |
| `<12>`| `ESDI Controller`| `merlin-esdi-controller-interrupt` | Merlin ESDI disk controller interrupt. |
| `<13>`| `ESDI Trigger` | `merlin-esdi-trigger-interrupt` | ESDI DMA trigger event. |
| `<14>`| `ESDI Overrun` | `merlin-esdi-overrun-interrupt` | ESDI FIFO buffer overrun. |
| `<15>`| `ESDI Cable` | `merlin-esdi-cable-interrupt` | ESDI disk cable disconnect/fault. |
| `<16>`| `Serial Controller`| `merlin-serial-controller-interrupt` | Serial communications controller (SCC). |
| `<17>`| `Serial DMA` | `merlin-serial-dma-interrupt` | Serial DMA transfer completion. |
| `<18>`| `Ethernet` | `825X6-ethernet-controller-interrupt` | Intel 82586 / 82596 Ethernet controller interrupt. |
| `<31:20>`| `I/O Board 1` | — | Duplicate bit assignments for second optional I/O board. |

---

## 6. Domino Hardware Registers (NXP1000 & Minima)

Derived from `io-register-definitions.lisp` and `configuration.lisp`. Domino is the hardware platform developed for the headless **Minima** system and commercialized as the **NXP1000** rackmount/embedded server:

| Physical Address | Register Name | Description |
|:---|:---|:---|
| `#x41000000` | `%domino-mailbox-register` | 8032 microcontroller bidirectional communications mailbox. |
| `#x41001000` | `%domino-flags-register` | `<0>`=Ivory attention, `<1>`=Serial attention, `<2>`=Debug switch (`domino-debug-switch-p`). |
| `#x41002000` | `%domino-reset-register` | Controls hardware subsystem resets: `<0>`=82596 Reset, `<1:2>`=Expansion 0/1 Reset, `<3>`=Cache Enable, `<4>`=Fault LED, `<5>`=Heartbeat LED, `<6:7>`=82596 Loopback. |
| `#x41003000` | `%domino-noop-register` | `<0>`=Flush mailbox state. |
| `#x41004000` | `%domino-eco/config-register`| Daughtercard ECO and config data: `<3:1>`=Exp0 config, `<4:0>`=Exp0 ECO, `<7:5>`=Exp1 config, `<8>`=Dual Ethernets, `<15:12>`=Domino main ECO level. |
| `#x41005000` | `%domino-control-register` | `<8>`=Reset 8032, `<9>`=Cache Flush, `<11:10>`=Expansion Channel Attention, `<15:13>`=82596 Channel Attention. |
| `#x41006000` | `%domino-interrupt-status-register`| Active, unmasked interrupts: `<0>`=Ivory Attention (Serial), `<1>`=Systimer 0 (Low), `<3:2>`=Exp0/1 LP, `<5:4>`=ENET0/1 (82586 High), `<7:6>`=Exp0/1 HP, `<8>`=Systimer 1 (High), `<9>`=NMI Switch, `<10>`=Serial NMI, `<11>`=Watchdog Timer (NMI). |
| `#x41006001` | `%domino-interrupt-enable-register`| Readable and writable interrupt mask register. |
| `#x41006002` | `%domino-interrupt-poll-register` | Raw interrupt polling register (shows active interrupts even if masked). |
| `#x4100800C` | Domino Serial Number Register | Physical address where 4 consecutive BCD bytes are read to form machine serial number (`si:machine-model`). |
| `#x48000000` | `%domino-82596-0-port-register` | Primary Intel 82596 Ethernet CPU port register (commands: Reset, Self-Test, Set-SCP, Dump). |
| `#x48800000` | `%domino-82596-1-port-register` | Secondary Intel 82596 Ethernet CPU port register (on dual-Ethernet configurations). |
| `#x4A000000` | `%domino-io-buffer-memory` | 32 KW buffer memory (`#x8000` words): `#x0000` (8KW)=Ethernet, `#x4000` (8KW)=SCSI, `#x6000` (8KW)=FEP. |

### 6.1 Dallas DS1286 Real-Time Clock, Watchdog & NVRAM (`#x09000000`)

Domino hardware incorporates a Dallas Semiconductor **DS1286 Watchdog Timekeeper** mapped at physical address `#x09000000` (`domino-calendar-clock`):
- **Calendar & Alarm**: Hundredths, seconds, minutes, hours (12/24 mode), day of week, day of month, month, year.
- **Watchdog Timer**: Hundredths, seconds countdown; generates Domino interrupt `<11>` (NMI).
- **NVRAM (50 bytes total, 10 bytes used by IFEP/Genera)**:
  - Magic Cookie 0: `#o125` (`%domino-nvram-fep-magic-cookie-0`)
  - Magic Cookie 1: `#o252` (`%domino-nvram-fep-magic-cookie-1`)
  - Options Version: `1`
  - FEP Checksum & Size
  - Serial Console Type, Baud Rate, and Data Bits
  - FEP Flags: `*print-errors*` (`<8>`), Device-PROM debugging (`<9>`).
