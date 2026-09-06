# Symbolics Ivory / XL1200 Architecture & Developer Master Guide

> **Notice for Future AI Agents & Developers**:  
> Read this document first before inspecting or modifying code. It contains the authoritative low-level architectural invariants, hardware quirks, instruction dispatch rules, memory maps, and life-support protocols discovered across the codebase and official Symbolics documentation. Adhering to this guide prevents rediscovering solved problems or introducing subtle regressions.

---

## 1. System Overview & Dual Emulation Architecture

The goal of this project is to provide a cycle-accurate hardware emulator for the **Symbolics Ivory processor** (a 40-bit tagged architecture VLSI CPU) capable of executing unmodified Symbolics software (Genera 8.3 / 8.5 and the Front End Processor / FEP).

The emulator supports two complementary execution architectures:

```mermaid
graph TD
    subgraph "Ivory CPU Core & Memory"
        CPU["Ivory CPU (40-bit Tagged Words)"]
        BUS["SystemBus (Wired Memory & PHT Translation)"]
        CPU <--> BUS
    end

    subgraph "Mode 1: Physical XL1200 Hardware Mode"
        BUS --> FEP_ROM["Physical Boot ROM (FEP 3.30 / 128 KiB)<br/>0o777400000 - 0o777577777"]
        BUS --> WD33C93["WD33C93 SCSI Controller<br/>(1280 bytes/sector disks)"]
        BUS --> MERLIN["Merlin Framebuffer / ESDI"]
    end

    subgraph "Mode 2: Coprocessor Life-Support Mode"
        BUS --> COMM_AREA["embCommunicationArea ('DBME')<br/>0o001011000"]
        COMM_AREA --> CH_COLD["ColdLoadChannel (Type 6) -> SDL3 / Headless"]
        COMM_AREA --> CH_CONSOLE["EmbConsoleChannel (Type 2) -> X11 / Xephyr"]
        COMM_AREA --> CH_DISK["DiskChannel (Type 1) -> Virtual Disk"]
        COMM_AREA --> CH_HOST["HostFileChannel (Type 7) -> ./hostfs"]
        COMM_AREA --> CH_NET["NetworkChannel (Type 3) -> Ethernet / TAP"]
        COMM_AREA --> CH_SCSI["SCSIChannel (Type 5)"]
        COMM_AREA --> CH_CMD["CommandChannel (Type 4)"]
        BUS --> OVERLAY["IFEP-Kernel Overlay in RAM<br/>(Words 17120..49019)"]
    end
```

### The Two Execution Modes
1. **Physical XL1200 Standalone Hardware Mode (`--model xl1200`)**:
   - Models the standalone Symbolics XL1200 workstation.
   - Loads the physical dual-EPROM FEP 3.30 boot image (`ivory-fep-roms/fep330/rom.dump`, 128 KiB).
   - Bootstraps from hardware reset vector `0o777400100`.
   - Relies on physical disk controllers (Western Digital WD33C93 SCSI, Merlin ESDI) and hardware framebuffers (Merlin/Photon).
2. **Coprocessor Life-Support Mode (`--model macivory` or `--model ux1200`)**:
   - Models embedded Ivory coprocessor cards:
     - **MacIvory** (Model 1/2/3, NuBus card inside an Apple Macintosh): `SystemTypeMacIvory3` (`0o1014`), Mac HFS colon (`:`) path syntax.
     - **UX1200 / Solstice** (VMEbus card inside a Sun-3/Sun-4 running SunOS): `SystemTypeUX1200S` (`0o1012`), Unix POSIX slash (`/`) path syntax.
   - Boots using `Device-PROM` (`docs/reference/macivory/fep/Device-PROM`, 17,120 words) and overlays `IFEP-Kernel` (`docs/reference/macivory/fep/IFEP-Kernel`, 49,019 words) into RAM above the PROM boundary.
   - Interacts with the host environment via shared memory (`embCommunicationArea` at `0o001011000`) and 7 chained virtual device channels.

---

## 2. Low-Level Ivory Invariants (The "Gotchas")

### 2.1 40-Bit Tagged Word Format
Every storage location and register in Ivory is a 40-bit tagged word:
```text
+-------------------+-----------------+----------------------------------------+
| CDR Code (2 bits) | Tag / DTP (6b)  | Data / Address / Immediate (32 bits)   |
|     <39:38>       |     <37:32>     |                 <31:0>                 |
+-------------------+-----------------+----------------------------------------+
```
- **CDR Codes**:
  - `0` (`CdrNext`): Cons cell CDR is in the adjacent memory word.
  - `1` (`CdrNil`): End of list, or non-executable function trailer metadata.
  - `2` (`CdrNormal`): Normal full pointer to CDR follows in next word.
  - `3` (`CdrJump`): Cons cell CDR pointer is elsewhere; in instruction streams, marks single Even-only instruction words.
- **Key Data Types (DTP)**:
  - `0o00`: `Null` (used for Lisp `NIL` along with `0o24`)
  - `0o10`: `Fixnum` (32-bit signed two's-complement integer)
  - `0o24`: `NIL`
  - `0o25`: `List`
  - `0o30`: `Symbol`
  - `0o34`: `CompiledFunction`
  - `0o40`: `PhysicalAddress`
  - `0o46`: `EvenPC`
  - `0o47`: `OddPC`
  - `0o50..=0o57`: Fullword function calling instructions
  - `0o60..=0o77`: Packed halfword instruction streams

### 2.2 Physical EPROM 5-Byte Packing
In physical ROM dumps (`fep330/rom.dump`, `fep320/`, `Device-PROM`, `IFEP-Kernel`), 40-bit words are stored in 5-byte sequences:
```text
Byte Offset:    +0              +1              +2             +3             +4
Field:       Data<31:24>     Data<23:16>     Tag & CDR      Data<15:8>      Data<7:0>
```
- **Middle Byte (+2)**: Contains CDR in bits `<7:6>` and DTP in bits `<5:0>`.
- **Payload Bytes (+0, +1, +3, +4)**: Reconstructed as `(b0 << 24) | (b1 << 16) | (b3 << 8) | b4`.
- **EPROM Pairing**: Chip `115988` (lower 64 KiB) and chip `115989` (upper 64 KiB) concatenate into a single 128 KiB address space (`131072 / 5 = 26,214` words).
- **Pitfall**: Running standard Unix `strings` on raw EPROM dumps fails because Byte 2 (Tag) interrupts every two ASCII characters. Always use `ivory-disasm --strings <file>` which extracts clean 32-bit payloads.

### 2.3 Instruction Stream Decoding: Packed Halfwords vs Fullwords
The instruction stream contains two completely different word categories based on the tag:

```text
Tag 0o60..=0o77:  PACKED HALFWORD PAIR [Even: Bits 17:0] [Odd: Bits 35:18]
Tag 0o50..=0o57:  FULLWORD CALL INSTRUCTION (pushes call frame, jumps to target)
Tag < 0o50:       INLINE LITERAL / CONSTANT (pushed directly to stack TOS)
```

1. **Packed Halfwords (`0o60..=0o77`)**:
   - Contain two 18-bit halfwords per word.
   - **Even instruction**: Bits `<17:0>` of the 32-bit data field.
   - **Odd instruction**: `((tag & 0o17) << 14) | ((data >> 18) & 0x3FFF)`.
2. **Fullword Calls (`0o50..=0o57`)**:
   - `CallCompiledEven` (`0o50`), `CallCompiledOdd` (`0o51`), `CallIndirect` (`0o52`), `CallGeneric` (`0o53`), and prefetch variants (`0o54..=0o57`).
   - The CPU pushes a 3-word call frame header (`continuation/ret_pc`, `old_fp`, `old_lp`) and branches to the function entry point.
3. **Inline Constants / Literals (`< 0o50`)**:
   - If an execution word has tag `< 0o50` (such as `Fixnum`, `Symbol`, `Locative`, `Null`), it is an **inline constant push**.
   - The CPU pushes the full 40-bit word directly to stack TOS and advances sequentially by 1 word: `PC.address += 1`, `Phase::Even`.
   - **CRITICAL WARNING**: Never attempt to decode words with tag `< 0o60` as halfwords! Doing so interprets constant payloads as garbage opcodes and crashes the CPU.

### 2.4 Instruction Sequencing & `CdrCode::Jump`
In Symbolics Ivory instruction streams (see `linux-vlm/translator/xtranslat.lisp` lines 990–994):
- When an instruction word has **`CdrCode::Jump` (`3` / `11_2`)**, the word contains **only a single Even halfword**.
- After executing the Even instruction, sequential execution advances directly to `PC.address + 1` in `Phase::Even`, completely skipping the Odd halfword.
- The Odd halfword position in `CdrCode::Jump` words is padding or function metadata. Attempting to execute it causes illegal instruction faults.
- `CdrCode::Nil` (`1`) marks non-executable function trailers and debug info.

### 2.5 18-Bit Halfword Instruction Layout & Addressing Modes
Each 18-bit halfword instruction is structured as:
```text
Bits <17:10>: 8-bit Opcode (0..255)
Bits <9:8>:   2-bit Addressing Mode
Bits <7:0>:   8-bit Offset / Immediate
```

- **Addressing Modes**:
  - `00` (`FP`): Frame Pointer relative: `address = FP + offset`.
  - `01` (`LP`): Local Pointer relative: `address = LP + offset`.
  - `10` (`SP`): Stack Pointer relative:
    - If `offset == 0`: **Stack POP** (reads TOS and decrements `SP`).
    - If `offset != 0`: Stack indexing: `SP - (255 - offset)`.
  - `11` (`Immediate`): 8-bit signed Fixnum literal (`offset`).
- **Branch Displacements**:
  - For branch instructions (`Branch`, `BranchTrue*`, `BranchFalse*`, `Loop*`), bits `<9:0>` represent a 10-bit signed displacement relative to the current halfword PC (`apply_branch`).

### 2.6 Virtual Boot ROM Address Space & Target Resolution
In `Device-PROM` and `IFEP-Kernel`:
- Pointers to Boot ROM routines use high bits `0x00F8` (e.g. `0x00F8754B`) or `0x0500` (e.g. `0x0500B037`).
- The lower 19 bits (`& 0x7FFFF`) specify the word offset relative to `BOOT_ROM_START` (`0o777400000`).
- The CPU helper `resolve_target_address` maps these virtual addresses to bus addresses:
  ```rust
  let raw = addr.as_u32();
  if (raw >> 24) == 0x00 && ((raw >> 16) & 0xFF) == 0xF8 {
      Address::BOOT_ROM_START + (raw & 0x7FFFF)
  } else if (raw >> 24) == 0x05 && ((raw >> 16) & 0xFF) == 0x00 {
      Address::BOOT_ROM_START + (raw & 0x7FFFF)
  } else {
      addr
  }
  ```

---

## 3. Hardware Ivory vs OpenGenera VLM (Ivory Rev 5)

When referencing OpenGenera VLM (`linux-vlm/`), keep these critical divergences in mind:

| Architectural Feature | Hardware Ivory (Rev 0–4 / XL1200) | OpenGenera VLM (Rev 5 / `linux-vlm`) |
|---|---|---|
| **Page Size** | **256 words per page** (8-bit page offset) | **8,192 words per page** (matches DEC Alpha 8KB OS pages) |
| **Disk Sector Size** | **1280 bytes per sector** ($256 \times 5$ bytes) | Standard host file blocks or `.vlmd` files |
| **Address Translation** | Hardware **Page Hash Table (PHT)** with 26-bit hashbox | Host OS virtual memory (`mmap`, `mprotect`, `SIGSEGV`) |
| **Boot Process** | Front End Processor (FEP) EPROMs at `0o777400100` | Direct load of `.vlmf` memory world image; PROMs bypassed |
| **Instruction Set** | Canonical 256 macroinstructions | Identical macroinstruction opcodes (see `xtranslat.lisp`) |

---

## 4. FEP (Front End Processor) & Boot Architecture

### 4.1 Two-Stage FEP Boot Model
1. **Stage 1 (PROM FEP)**:
   - Stored in the 128 KiB Boot PROMs (`IFEP promJ` on XL1200, `IFEP promE` on MacIvory).
   - Only contains drivers necessary to mount the boot disk and load Stage 2.
   - **Netboot Myth Debunked**: There is **no netboot code** in the FEP 3.30 or 3.20 Boot PROMs! All network drivers and the `Netboot` command reside exclusively in `FEP0:>I330-loaders.flod`.
2. **Stage 2 (FEP Kernel & Overlays)**:
   - The full FEP operating system kernel (`IFEP promH` / `I330-kernel.fep`, 49,019 words).
   - Overlaid into RAM above the PROM driver boundary, providing the full command line interface and file system drivers.

### 4.2 Reset Vector
Upon hardware reset:
1. CPU registers are initialized.
2. Program counter loads address **`0o777400100`** in `Phase::Even`.
3. Word `0o777400100` stores a `DTP-COMPILED-FUNCTION` pointing to the entry routine (offset `0x2b62` in FEP 3.30).

### 4.3 Physical RAM Sizing: Active 8MW Configuration & Expansion Roadmap
`xl1200-emu` implements an active **8 MegaWord (8MW)** physical RAM configuration (`MemoryConfig::Ram8Mw`):
- **Active Range**: `0x0000_0000` .. `0x007F_FFFF` (`0o000000000` .. `0o0037777777`, 8,388,608 words = 128 quanta = 32,768 pages).
- **Host Footprint**: 64 MiB host memory / 40 MiB raw tagged data.
- **Hardware Boundary**: Accurately models physical XL1200 / Merlin hardware and MacIvory Model 3 (`MacIvoryModel3MaxMemory = 0x00800000L`), terminating contiguous RAM cleanly before the video framebuffer and motherboard I/O registers at `0x0088_0000` (`0o0042000000`).
- **Future Expansion Roadmap**:
  - **`Ram64Mw` (64 MegaWords)**: Standard power-of-two expansion (`0x0000_0000` .. `0x03FF_FFFF`, 1,024 quanta).
  - **`Ram127Mw` (127 MegaWords)**: Maximum contiguous memory within the 27-bit VMA=PMA window (Zone 31), leaving safe headroom below Boot ROM (`0o777400000`) and high I-Bus registers (`0o777600000`).
  - **`Ram256Mw` (256 MegaWords)**: Full 28-bit physical bus capacity. Addresses $\ge 128\text{ MW}$ are mapped through **Page Hash Table (PHT) demand paging** in Zones 1..30.

---

## 5. Life-Support Subsystem & Personalities

Located in [`crates/xl1200-emu/src/life_support/`](file:///home/pl/projects/ivory/crates/xl1200-emu/src/life_support/).

### 5.1 Communication Areas & Personalities
- **`EmbCommArea`**: Located at `0o001011000` with magic header `'DBME'` (`0x454D4244`).
- **`FEPCommArea`**: Located at `0o001010000`.
- **Personalities**:
  - `HostPersonality::MacIvory`: `SystemTypeMacIvory3` (`0o1014`), Apple MAC OUI `08:00:07`, MacOS 7.1, colon path separators (`:`).
  - `HostPersonality::UX1200`: `SystemTypeUX1200S` (`0o1012`), Sun MAC OUI `08:00:20`, SunOS 4.1.3, POSIX path separators (`/`).

### 5.2 The 7 Virtual Channels
Chained via `channel.next` offsets starting at `comm_area.channel_table`:
1. **`ColdLoadChannel` (Type 6)**: Console terminal grid (80x24 cells), cursor positioning, lozenged character drawing, and visual Run Lights indicators.
2. **`EmbConsoleChannel` (Type 2)**: Raw X11 protocol tunneling between Genera's built-in X11 client and host X11 servers (`OpenDisplay`, `CloseDisplay`, `Write`, `Read`, `InputWait`).
3. **`DiskChannel` (Type 1)**: Virtual disk block I/O operating on 256-word pages.
4. **`HostFileChannel` (Type 7)**: Sandboxed host filesystem access (`./hostfs`), translating guest file operations (`Open`, `Close`, `ReadData`, `WriteData`, `ReadDir`).
5. **`NetworkChannel` (Type 3)**: Ethernet transmit/receive packet queues with loopback support.
6. **`SCSIChannel` (Type 5)**: IFEP SCSI command and reply queues.
7. **`CommandChannel` (Type 4)**: Master Remote Procedure Call (RPC) queue.

### 5.3 Circular Queues (`EmbQueue`)
All channel communication uses shared circular FIFOs in guest memory:
- Header contains: `put_index`, `take_index`, `size`, and signal notification flags.
- Reading/writing uses 32-bit modulo arithmetic wrapping at queue boundaries.

### 5.4 GUI & Display Subsystem
- **Cold Load Console (SDL3)**: Located in `crates/xl1200-emu/src/gui/`. Renders an 80x24 monospace text grid, custom 8x16 font scaled to 12x24 pixels, and real-time 8-indicator Run Lights (`RUN`, `IDLE`, `TRAP`, `PAGE`, `GC`, `DISK`, `NET`, `FEP`).
- **Automated Xephyr Server**: Invoked with `--xephyr :N` to spawn an isolated nested X11 server for protocol tunneling without desktop interference.
- **Headless Mode**: Use `--no-gui` for fast CLI stepping, unit tests, and headless CI runs.

---

## 6. Codebase Map & Module Responsibilities

```text
ivory/
├── crates/
│   ├── ivory-core/           # Low-level primitives, types, and instruction decoder
│   │   ├── src/address.rs    # 32-bit physical/virtual Address with octal formatting
│   │   ├── src/cpu.rs        # CpuState, Pc (address + phase), Phase (Even/Odd)
│   │   ├── src/instruction.rs# 18-bit HalfwordInstruction, AddressingMode, op::* constants
│   │   └── src/types.rs      # 40-bit Word, DataType (DTP tags), CdrCode
│   │
│   ├── ivory-rom/            # EPROM binary unpacking and Motorola S-record loaders
│   │   ├── src/image.rs      # RomImage parser handling 5-byte physical packing
│   │   └── src/srec.rs       # S-Record parser
│   │
│   ├── ivory-disasm/         # Ivory macroinstruction disassembler & ROM auditor
│   │   ├── src/disasm.rs     # 256 instruction mnemonics, operand decoding, string search
│   │   └── src/main.rs       # CLI: --rom, --search, --strings, --diff-drivers
│   │
│   └── xl1200-emu/           # Hardware Ivory & Coprocessor Emulator
│       ├── src/bus.rs        # SystemBus: wired memory, RAM override, PHT translation
│       ├── src/cpu.rs        # IvoryCpu: pipeline, ALU, fullword & halfword execution
│       ├── src/debugger.rs   # Interactive REPL debugger (rustyline)
│       ├── src/gui/          # SDL3 GUI: font, 80x24 terminal grid, Run Lights
│       ├── src/life_support/ # Coprocessor life-support channels (ColdLoad, X11, Disk, etc.)
│       ├── src/pht.rs        # Page Hash Table: 26-bit hashbox and 17x+1 rehash
│       ├── src/registers.rs  # 80+ internal hardware registers (SP, FP, LP, BARs, Control)
│       ├── src/snapshot.rs   # JSON state save & restore engine
│       ├── src/trace.rs      # ExecutionTracer for cycle-by-cycle instruction logs
│       └── src/main.rs       # CLI entry point: --model, -s, -t, -i, --gui, --xephyr
│
├── docs/                     # In-depth architectural specifications
│   ├── internal-registers.md # Detailed 80+ register table and bitfield specifications
│   ├── paging-system.md      # PHT algorithms, hashbox bit-shuffle, memory zones
│   ├── instruction-set-lexicon.md # Exhaustive opcode reference and stack effects
│   ├── traps-and-exceptions.md    # 512-entry trap vector and pre/post-trap mechanics
│   ├── function-calling-and-stacks.md # 4-stack model, call frames, shallow binding
│   ├── fep-netboot-analysis.md    # Two-stage FEP analysis and netboot investigation
│   ├── genera-distribution-media.md # Genera CD-ROMs, 1280-byte sectors, mirror catalog
│   └── macivory-vs-xl1200-fep.md  # PROM vs Kernel diffs and driver Flavor hierarchies
│
├── I_Machine/                # Authoritative Symbolics Internal Engineering PDFs
└── linux-vlm/                # OpenGenera Virtual Lisp Machine reference source tree
```

---

## 7. Tooling & Development Workflow

### 7.1 Environment & Nix DevShell
All Rust tooling must be executed inside the Nix development environment:
```bash
nix develop --command cargo build --workspace
nix develop --command cargo test
```

### 7.2 Version Control (Jujutsu / `jj`)
- **Always pass `--no-pager`**: e.g., `jj status --no-pager`, `jj diff --no-pager`, `jj log --no-pager`.
- **Commit Behavior**: `jj commit -m "..." --no-pager` automatically creates a new empty working copy change (`@`).
- **Worklogs**: Every completed session must create a worklog in `.agents/worklog/<YYYY-MM-DDTHH-MM-SS.md>` and commit it.
- **Task Tracking (`.agents/todos/`)**: Concrete roadmap tasks, features, and multi-session todos are documented in `.agents/todos/<slug-title>.md`.

### 7.3 Emulator CLI Quickstart Reference

```bash
# 1. Run all unit tests
nix develop --command cargo test

# 2. Batch step MacIvory mode (130 cycles, execution trace, headless)
nix develop --command cargo run --bin xl1200-emu -- --macivory -s 130 -t --no-gui

# 3. Interactive REPL debugger
nix develop --command cargo run --bin xl1200-emu -- --macivory -i

# 4. SDL3 Graphical Cold Load Console with Run Lights
nix develop --command cargo run --bin xl1200-emu -- --macivory -s 130 --gui

# 5. UX1200 Solstice mode with automated nested Xephyr server on :2
nix develop --command cargo run --bin xl1200-emu -- --ux1200 --xephyr :2 -s 50 --no-gui

# 6. Disassemble Boot ROM from reset vector
nix develop --command cargo run --bin ivory-disasm -- --rom ivory-fep-roms/fep330/rom.dump -a 0o777400100 -n 32

# 7. Extract clean strings from Boot ROM (skipping tag bytes)
nix develop --command cargo run --bin ivory-disasm -- --rom ivory-fep-roms/fep330/rom.dump --strings

# 8. Save state snapshot on exit and resume later
nix develop --command cargo run --bin xl1200-emu -- --macivory -s 100 --save-on-exit state.json --no-gui
nix develop --command cargo run --bin xl1200-emu -- --macivory --restore state.json -s 50 -t --no-gui

# 9. Host Common Lisp environment (SBCL 2.6.7) for Lisp code evaluation & macro analysis
sbcl --noinform --eval '(format t "SBCL ~A ready~%" (lisp-implementation-version))' --quit
```

---

## 8. Symbolics Distribution Tape Architecture (`ivory-tape`)

Distribution tapes in Genera (such as `og2/DISTRIBUTION/OG2_SOURCE_DIST.TAPE;1` and `lispm-*.reel-1` files) use the **Embedded Length Stream** protocol designed to package multi-file distributions with full file system attributes, metadata, and optional LZW compression across tape reels.

### 8.1 Stream Framing (`stream.rs`)
The stream begins with a textual sentinel:
```text
EMBEDDED-LENGTH-STREAM VERSION 1\r
END\r
```
(Version 2 adds backspaceable bidirectional record pointers for tape drive rewinding).

The stream consists of 4-byte ASCII keywords:
- `FILE <name>\r`: Record header defining the entry name (e.g. `Files on this tape`, ` ATTRIBUTES-File <pathname>`, ` File <pathname>`).
- `BLOK<length>`: Data block. In Version 1, followed by 12 ASCII decimal digits representing block length in bytes (`BLOK000000004096`). Files can span hundreds of contiguous `BLOK` records. In Version 2, followed by 10-digit length and 10-digit back-pointer.
- `EOF `: Marks end-of-file for the current `FILE` entry.
- `EOV `: End-of-volume sentinel marking tape completion.

### 8.2 Attribute Metadata (`attribute.rs`)
For each file on tape, a pair of records is emitted:
1. `ATTRIBUTES-File <pathname>`: Contains a Lisp structure `#S(DIS:FILE-ATTRIBUTE-INFO-V-1 ...)`.
   - `:COMPRESSION`: `:SYMBOLICS`, `:UNIX`, or `NIL`.
   - `:ELEMENT-TYPE`: `CHARACTER`, `(LISP:UNSIGNED-BYTE 16)`, `(LISP:UNSIGNED-BYTE 8)`.
   - `:LENGTH-IN-BYTES`: Uncompressed byte/word count.
   - `:CREATION-DATE`: Universal time (seconds since 1900-01-01 00:00:00 GMT). Unix epoch offset is 2,208,988,800 seconds.
   - `:AUTHOR`: Author username.
2. `File <pathname>`: Contains the raw or compressed file payload.

### 8.3 Symbolics LZW Decompression (`lzw.rs`)
Compressed files begin with a 30-byte preamble:
- Magic bytes: `0x55, 0xAA, 0x54, 0xA8, 0x8D` (`U\xaaT\xa8\r`).
- Followed by major/minor versions, length, code size bounds (typically 9 to 16 bits), flags (`create-reset-code`, `flush-buffer-on-code-size-changes`), and counted strings (`checksum-algorithm`, `element-type`).
- **LZW Algorithm Invariants**:
  - Codes are packed LSB-first into 8-code blocks spanning `nbits` bytes (e.g., 9 bytes = 8 codes of 9 bits).
  - Code `256` is table reset. Next free code resets to `257`, code size resets to 9 bits.
  - When next code reaches `1 << nbits`, code size increases by 1 bit. Remaining codes in the current 8-code block are discarded to match the Unix `compress` / Symbolics buffer flush behavior.
  - Genera control characters in `CHARACTER` files are translated: `0x8D` (Return) -> `0x0A` (`\n`), `0x89` (Tab) -> `0x09` (`\t`), `0x8C` (Page) -> `0x0C` (`\f`).

### 8.4 `ivory-tape` CLI Commands
```bash
# Display tape archive info and TOC banner
nix develop --command cargo run --bin ivory-tape -- info og2/DISTRIBUTION/OG2_SOURCE_DIST.TAPE;1

# List files with detailed metadata
nix develop --command cargo run --bin ivory-tape -- list -l --filter "*MAILER*" og2/DISTRIBUTION/OG2_SOURCE_DIST.TAPE;1

# Extract files matching Genera SCT directory structure
nix develop --command cargo run --bin ivory-tape -- extract og2/DISTRIBUTION/OG2_SOURCE_DIST.TAPE;1 -o ./extracted

# Dump a single file to stdout
nix develop --command cargo run --bin ivory-tape -- cat og2/DISTRIBUTION/OG2_SOURCE_DIST.TAPE;1 "SYS:SITE;NOTICE.TEXT.119"
```

### 8.5 Canonical OpenGenera 2.0 Combined Release Sources (`og2/combined-release/sys.sct`)
The complete, merged OpenGenera 2.0 system source tree (5,299 files across 71 subsystems including `i-compiler`, `i-sys`, `compiler`, `clim`, `clos`, `mailer`, `network`, `debugger`, `storage`, `sys`, `sys2`, etc.) is extracted and available directly in the repository at:
`og2/combined-release/sys.sct/`

#### Primary Subsystems & Architecture Mapping:

| # | Subsystem Directory | Domain & Key Responsibilities | Key Files / Subdirectories |
|---|---|---|---|
| 1 | [`compiler/`](file:///home/pl/projects/ivory/og2/combined-release/sys.sct/compiler/) & [`i-compiler/`](file:///home/pl/projects/ivory/og2/combined-release/sys.sct/i-compiler/) | **Compiler & Instruction Decoding**: High-level Lisp compiler frontend (`compiler/`) and dedicated Ivory architecture code generator/disassembler (`i-compiler/`). | `i-compiler/disassemble.lisp.~60~`, `i-compiler/i-back-end.lisp.~371~`, `i-compiler/i-instruction-set.lisp.~12~`, `compiler/defs.lisp.~383~`, `compiler/byte-lap.lisp.~45~` |
| 2 | [`i-sys/`](file:///home/pl/projects/ivory/og2/combined-release/sys.sct/i-sys/) | **Virtual Ivory System Substrate**: Low-level Ivory processor definitions, opcode declarations, interrupts, linker, and wired console/screen drivers. | `opdef.lisp.~103~` (canonical opcode specifications), `interrupts.lisp.~187~`, `linker.lisp.~26~`, `float.lisp.~86~`, `wired-console.lisp.~17~` |
| 3 | [`sys/`](file:///home/pl/projects/ivory/og2/combined-release/sys.sct/sys/) & [`sys2/`](file:///home/pl/projects/ivory/og2/combined-release/sys.sct/sys2/) | **General System Substrate**: Cold-load sequencing, command processor loop, memory allocation, arithmetic primitives (bignums, complex, double floats), and character sets. | `sys/cold-load.lisp.~288~`, `sys/cold-load-stream.lisp.~6~`, `sys/command-loop.lisp.~200~`, `sys2/bignum.lisp.~130~`, `sys2/defmac.lisp.~117~`, `sys2/character-styles.lisp.~214~` |
| 4 | [`embedding/`](file:///home/pl/projects/ivory/og2/combined-release/sys.sct/embedding/) | **Coprocessor Life Support & Host Integration**: Embedded life-support protocol (`embCommunicationArea`), ring queues, buffers, and host-specific drivers for VLM, MacIvory, and UX1200/Solstice. | `emb-buffer.lisp.~54~`, `emb-queue.lisp.~35~`, `emb-message-channel.lisp.~2~`, `embedding-support.lisp.~9~`, `macivory/`, `ux/`, `rpc/` |
| 5 | [`network/`](file:///home/pl/projects/ivory/og2/combined-release/sys.sct/network/) | **Networking Substrate & Drivers**: Network protocols (Chaosnet, TCP/IP, DNA/DECnet) and low-level hardware interface drivers (emb network channel, VLM network hooks, Ivory technical details). | `chaos-ncp.lisp.~310~`, `chaos-defs.lisp.~176~`, `distribution.lisp.~348~`, `dna.lisp.~8~`, host network interface bindings |
| 6 | [`debugger/`](file:///home/pl/projects/ivory/og2/combined-release/sys.sct/debugger/) | **Genera Debugger**: Interactive debugger UI, condition system, automatic bug reporter, frame analyzer, and call stack backtrace formatting. | `debugger.lisp.~784~`, `display-debugger.lisp.~38~`, `commands.lisp.~19~`, `condition.lisp.~120~`, `analyze.lisp.~16~` |
| 7 | [`window/`](file:///home/pl/projects/ivory/og2/combined-release/sys.sct/window/) | **Window System & Graphics Substrate**: Base window classes, stream presentation graphics, bitmap screens, color map management, blinkers, dimmer, and mouse cursor handling. | `baswin.lisp.~713~`, `basstr.lisp.~645~`, `bitmap-screen.lisp.~38~`, `blinkers.lisp.~88~`, `colors.lisp.~23~`, `dimmer.lisp.~4026~`, `dynamic-windows/` |
| 8 | [`gc/`](file:///home/pl/projects/ivory/og2/combined-release/sys.sct/gc/) | **Garbage Collector Substrate**: Ivory Ephemeral Garbage Collector (IGC), full/in-place garbage collection, cold memory reorganization, and area/region allocation. | `igc.lisp.~252~`, `igc-cold.lisp.~88~`, `full-gc.lisp.~96~`, `gc-defs.lisp.~62~`, `reorder-memory.lisp.~295~` |
| 9 | [`storage/`](file:///home/pl/projects/ivory/og2/combined-release/sys.sct/storage/) | **Storage Subsystem (Memory & Disk)**: Virtual memory management (quantum mapping, area descriptions, page tables, page faults, stack wiring) and disk architecture (geometry, disk drivers, partition tables, pack labels). | `storage.lisp.~818~`, `i-storage-defs.lisp.~89~`, `stack-wiring.lisp.~30~`, `disk-definitions.lisp.~90~`, `disk-driver.lisp.~210~`, `embedded-disk-driver.lisp.~71~`, `vlm-disk-utilities.lisp.~1~` |

### 8.6 Architectural Caveat: VLM Scope of OpenGenera 2.0 Sources
> [!WARNING]
> **OpenGenera 2.0 Sources Divergence vs Physical Hardware**:
> OpenGenera 2.0 was developed as a software-emulated Virtual Lisp Machine (VLM) running on 64-bit Unix hosts (DEC Alpha OSF/1 and Linux).
>
> As a result, the source files in `og2/combined-release/sys.sct/` frequently reflect **only the software components that work on VLM** or contain conditional compilation (`#+VLM` vs `#+(and IMach (not VLM))`):
> - **Page Sizing**: VLM uses **8,192-word (8 KiB) host VM pages** (`#+VLM 2048` in 32-bit words), whereas physical Ivory hardware uses **256-word pages / 1,280-byte sectors** (`#+(and IMach (not VLM)) 320` in 32-bit words).
> - **Hardware Peripherals**: Low-level drivers for standalone physical hardware controllers (Western Digital WD33C93 SCSI controller, Merlin ESDI controller, physical PHT hardware map cache) are often stubbed, bypassed, or absent in the VLM release tree.
> - **Ground Truth Cross-Referencing**: When designing hardware emulation for physical Ivory (XL1200, MacIvory, UX1200), do not rely solely on OpenGenera 2.0 source code. Always cross-reference with:
>   1. **Recovered C Bootloader Sources**: [`docs/reference/macivory/substrate/`](file:///home/pl/projects/ivory/docs/reference/macivory/substrate/) (`Hardware-Init.c`, `Ivory.c`, `MacIvory-SCSI-Channel.c`, `embed.c`).
>   2. **Physical Boot ROM & FEP Dumps**: `ivory-fep-roms/fep330/rom.dump`, `Device-PROM`, and `IFEP-Kernel`.
>   3. **Official Hardware Architecture Specifications**: *I-Machine Architecture Specification* and *Symbolics XL1200 Hardware Architecture Guide*.

---

## 9. Status & Next Milestones

### Implemented & Verified
- [x] 40-bit tagged word operations (`Word`, `DataType`, `CdrCode`, `Address`, `Pc`).
- [x] 5-byte physical EPROM unpacking supporting arbitrary image sizes.
- [x] 256-entry macroinstruction disassembler with operand resolution and string search.
- [x] Fullword call instructions (`0o50..=0o57`) and inline literal constant pushes (`< 0o50`).
- [x] `CdrCode::Jump` single-instruction sequencing skipping Odd halfword padding.
- [x] Virtual Boot ROM target address resolution (`0x00F8xxxx`, `0x0500xxxx`).
- [x] Page Hash Table (PHT) with 26-bit hashbox and linear congruential rehash sequence.
- [x] Complete 80+ internal hardware registers with `%read-internal-register` / `%write-internal-register`.
- [x] All 7 life-support virtual channels (`ColdLoad`, `Console`, `Disk`, `HostFile`, `Network`, `SCSI`, `Command`).
- [x] MacIvory (`0o1014`) and Sun UX1200 Solstice (`0o1012`) host personalities.
- [x] SDL3 Cold Load Console GUI (80x24 terminal, phosphor palette, 8 Run Lights indicators).
- [x] Automated nested Xephyr server management with clean RAII lifecycle.
- [x] JSON state snapshot capture and restore.
- [x] Symbolics Genera distribution tape unpacking tool (`ivory-tape`) with bit-exact LZW decompression, metadata parsing, and SCT tree restoration.

### Next Implementation Milestones
1. **Interactive Cold Load Stream Interaction**: Connect terminal keyboard input queue to advance through FEP prompt commands.
2. **Additional Ivory Macroinstructions**: Add specialized Bignum/Rational arithmetic, byte field operations (`Ldb`, `Dpb`), and array operations (`Aref1`, `Aset1`) as encountered during deep FEP boot sequences.
3. **Disk Partition Parsing (`.vlmd` / FEP File System)**: Parse FEP disk pack headers and 1280-byte sector disk images.
4. **Physical XL1200 Hardware Peripheral Emulation**: Implement Western Digital WD33C93 SCSI controller for standalone XL1200 boot from `fep330/rom.dump`.

---

## 10. Platform Verification Standards: Authentic Binaries vs. Synthetic Code

### 10.1 The Anti-Cheating Invariant
In emulation development, it is tempting to bypass complex firmware initialization or command-loop processing by injecting synthetic guest instructions, stub loops, or mock string tables into host buffers or guest memory. In this project, **all such synthetic shortcuts are strictly prohibited** for any platform-level verification tasks.

Platform verification encompasses:
- Booting the Front End Processor (FEP).
- Executing FEP commands (e.g. `Show Status`, `Hello`, `Help`).
- Life-support channel negotiation and coprocessor signal handshaking.
- Boot file processing (`hello.boot`, disk pack headers).
- Lisp world loading (`.vlmf`, `.ilod`).

### 10.2 Ground Truth Requirements
1. **Authentic Binary Execution Only**:
   Platform tests and emulator runs must load and execute unmodified, genuine binary images:
   - `docs/reference/macivory/fep/Device-PROM` (17,120 words)
   - `docs/reference/macivory/fep/IFEP-Kernel` (49,019 words)
   - `ivory-fep-roms/fep330/rom.dump` (26,214 words)
   - Extracted `.vlmf` or `.ilod` world images.
2. **No Memory Trampolines or Overwriting**:
   Never overwrite authentic entry points (`0o777400100`, `0o777550473`, `KERNEL_RAM_BASE`) with synthetic code or fallback trampolines. The guest CPU must jump to the genuine entry point and execute actual guest instructions.
3. **No Fake String Emitters**:
   Never inject hardcoded string tables (`"FEP> "`, `"Machine Status: Running"`, etc.) into guest memory or life-support buffers to satisfy test assertions.
4. **Verifying Real Guest Progression**:
   Test assertions must measure real CPU state changes:
   - Advancement of the cycle counter (`cycle_count > 0`).
   - Progression through authentic instruction addresses without triggering sequencer fault barriers (`%halt`).
   - Authentic stack frame mutations (`SP`, `FP`, `LP`).
   - Authentic bus/channel transactions between the guest CPU and host life support.

### 10.3 Permitted Scope for Synthetic Code
Synthetic or hand-assembled instructions are permitted **only** in narrow, micro-level unit tests testing a single isolated instruction contract (for example, testing bitfield masking in `Ldb`/`Dpb` or bounds checking in `Aref1`/`Aset1` in `macroinstruction_tests.rs`). They are **strictly forbidden** in integration, end-to-end, stress, or platform-level test suites.
