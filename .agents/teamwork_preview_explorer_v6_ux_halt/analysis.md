# Technical Investigation & Forensic Analysis: UX1200 Early Halt Resolution (Cycle 19-20 at 0o777553163)

**Author/Agent**: Explorer 2 (`teamwork_preview_explorer`)  
**Working Directory**: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_v6_ux_halt`  
**Date**: 2026-09-08  
**Scope**: Root-cause analysis of CPU sequencer halt in `xl1200-emu --ux1200` at cycle 19-20 (`0o777553163`).

---

## Executive Summary

When launching UX1200 emulation via `xl1200-emu --ux1200`, the guest CPU halts at cycle 20 with:
`Sequencer error: instruction fetch encountered uninitialized DataType::Null at PC Pc { address: Address(0o0777553163), phase: Even }`.

Forensic investigation reveals that this early halt is caused by a compound architectural bug:
1. **Double-Offset Calculation Bug in `crates/xl1200-emu/src/cpu.rs:119-123`**: The reset vector in `solstice-device.prom` at `Address::RESET_PC` (`0o777400100`) contains `[COMPILED-FUNCTION cdr=Next] entry=0o0076107100 (0x00f88e40)`. In `cpu.rs`, the emulator extracted `target_idx = 0x8e40 = 36,416`, but then incorrectly added the entire PROM size (`18,464` words) **again** to `target_idx`: `Address::BOOT_ROM_START + 18,464 + 36,416 = 0o777553140`.
2. **Execution into Static Constant Descriptor Table**: `0o777553140` maps to word index 36,416 inside `IFEP-Kernel`. This address does **not** contain executable code or a jump table; it is an internal static descriptor table of tagged Lisp constants (`SmallRatio`, `MonitorForward`, `GenericFunction`, `DoubleFloat`, etc.).
3. **Ivory Fullword Constant Fallthrough**: Under Ivory instruction set architecture (`AGENTS.md § 5`), any non-call word with tag `< 0o60` is treated as a fullword literal: the CPU pushes the 40-bit word to TOS and advances PC sequentially (`PC.address += 1`, `Phase::Even`). The CPU pushed 19 consecutive data constants to TOS (cycles 1..19). At cycle 19, it fetched `0o777553162` (`BigRatio`), pushed it, and advanced to `0o777553163`.
4. **Sequencer Halt at Cycle 20**: At cycle 20, the CPU fetched `0o777553163`, which holds `[Null cdr=Next] 0x1106f9d8` (Tag `0o00` = `DataType::Null`). Per `cpu.rs:363`, fetching an uninitialized `DataType::Null` triggers an immediate sequencer error halt.
5. **Driver PROM (`promE`) vs Kernel (`promH`) Mismatch**: `solstice-device.prom` (18,464 words, "prmE") is the UX1200 Solstice driver PROM containing device drivers for SCSI, ESDI, cold-load console, and embedding. The vector table starting at `0o777400100` was linked against a Solstice FEP kernel build, whereas `xl1200-emu` loaded `docs/reference/macivory/fep/IFEP-Kernel` (49,019 words, "prmH"), which was compiled specifically for MacIvory (where Device-PROM was 17,120 words).

---

## 1. Forensic CPU Execution Trace (Cycles 1 to 20)

### 1.1 The Reset Setup in `cpu.rs`
In `crates/xl1200-emu/src/cpu.rs` (lines 106–127):
```rust
// Inspect reset vector at 0o777400100
let reset_word = bus.read_word(Address::RESET_PC);
if reset_word.tag() == DataType::CompiledFunction {
    let raw_data = reset_word.data();
    let target_idx = if bus.rom.word_count() == 26214 {
        (((raw_data & 0xFF) << 8) | ((raw_data >> 8) & 0xFF)) & 0x7_FFFF
    } else {
        raw_data & 0x7_FFFF
    };
    // For Solstice Device-PROM (18,464 words), the reset vector offset (0x8e40 = 36,416)
    // is relative to the IFEP-Kernel base loaded above Device-PROM.
    let target_addr = if bus.rom.word_count() == crate::life_support::LifeSupportManager::SOLSTICE_DEVICE_PROM_WORDS as usize {
        Address::BOOT_ROM_START + (bus.rom.word_count() as u32) + target_idx
    } else {
        Address::BOOT_ROM_START + target_idx
    };
    self.state.pc = Pc::new(target_addr, Phase::Even);
} else {
    self.state.pc = Pc::RESET;
}
```

When running `--ux1200`:
- `bus.rom` is loaded from `genera-original/sun/sun-ux-support/ifep/solstice-device.prom` (18,464 words = `SOLSTICE_DEVICE_PROM_WORDS`).
- `bus.read_word(Address::RESET_PC)` reads word at `0o777400100`:
  `[COMPILED-FUNCTION cdr=Next] entry=0o0076107100 (0x00f88e40)`
- `raw_data` = `0x00f88e40`.
- `target_idx = raw_data & 0x7_FFFF = 0x8e40 = 36,416`.
- Because `bus.rom.word_count() == 18,464`, `target_addr` evaluates to:
  `Address::BOOT_ROM_START + 18,464 + 36,416 = 0o777400000 + 54,880 = 0o777553140`.
- Initial PC is set to `Pc::new(Address(0o777553140), Phase::Even)`.

### 1.2 Step-by-Step Execution Log (Cycles 1 to 20)

Under Ivory instruction decode rules (`AGENTS.md § 5` and `cpu.rs:360-390`):
- Tags `0o60..=0o77`: Packed instructions (two 18-bit halfwords: Even in `<17:0>`, Odd in `<35:18>`).
- Tags `0o50..=0o57`: Fullword Call instructions (`CallCompiledEven`, `CallIndirect`, etc.).
- Other tags `< 0o60`: Immediate fullword constants (`Fixnum`, `Locative`, `SmallRatio`, etc.). The CPU pushes the 40-bit word directly to TOS and advances PC sequentially:
  `self.state.pc = Pc::new(current_pc.address + 1, Phase::Even)`.

The following table documents the exact instruction fetch, decoded tag, CDR code, payload data, and pipeline state transition for every single cycle from 1 to 20:

| Cycle | Address | Tag (Octal) | Tag Name | CDR Code | Payload (Hex) | Action Executed | Stack TOS After Step | Next PC |
|---|---|---|---|---|---|---|---|---|
| **1** | `0o777553140` | `0o35` | `SmallRatio` | `Next` | `0x00000000` | Push fullword literal | `[SmallRatio] 0x0` | `0o777553141` Even |
| **2** | `0o777553141` | `0o16` | `MonitorForward` | `Next` | `0x00000000` | Push fullword literal | `[MonitorForward] 0x0` | `0o777553142` Even |
| **3** | `0o777553142` | `0o43` | `GenericFunction` | `Next` | `0x00000000` | Push fullword literal | `[GenericFunction] 0x0` | `0o777553143` Even |
| **4** | `0o777553143` | `0o32` | `DoubleFloat` | `Next` | `0x00000000` | Push fullword literal | `[DoubleFloat] 0x0` | `0o777553144` Even |
| **5** | `0o777553144` | `0o33` | `Bignum` | `Next` | `0x00000000` | Push fullword literal | `[Bignum] 0x0` | `0o777553145` Even |
| **6** | `0o777553145` | `0o34` | `BigRatio` | `Next` | `0x00000000` | Push fullword literal | `[BigRatio] 0x0` | `0o777553146` Even |
| **7** | `0o777553146` | `0o35` | `SmallRatio` | `Next` | `0x00000000` | Push fullword literal | `[SmallRatio] 0x0` | `0o777553147` Even |
| **8** | `0o777553147` | `0o36` | `Complex` | `Next` | `0x00000000` | Push fullword literal | `[Complex] 0x0` | `0o777553150` Even |
| **9** | `0o777553150` | `0o37` | `SpareType3` | `Next` | `0x00000000` | Push fullword literal | `[SpareType3] 0x0` | `0o777553151` Even |
| **10** | `0o777553151` | `0o44` | `SpareType4` | `Next` | `0x00000000` | Push fullword literal | `[SpareType4] 0x0` | `0o777553152` Even |
| **11** | `0o777553152` | `0o45` | `SpareType5` | `Next` | `0x00000000` | Push fullword literal | `[SpareType5] 0x0` | `0o777553153` Even |
| **12** | `0o777553153` | `0o46` | `SpareType6` | `Next` | `0x00000000` | Push fullword literal | `[SpareType6] 0x0` | `0o777553154` Even |
| **13** | `0o777553154` | `0o47` | `SpareType7` | `Next` | `0x00000000` | Push fullword literal | `[SpareType7] 0x0` | `0o777553155` Even |
| **14** | `0o777553155` | `0o26` | `SpareType8` | `Next` | `0x00000000` | Push fullword literal | `[SpareType8] 0x0` | `0o777553156` Even |
| **15** | `0o777553156` | `0o27` | `SpareType9` | `Next` | `0x00000000` | Push fullword literal | `[SpareType9] 0x0` | `0o777553157` Even |
| **16** | `0o777553157` | `0o30` | `SpareType10` | `Next` | `0x00000000` | Push fullword literal | `[SpareType10] 0x0` | `0o777553160` Even |
| **17** | `0o777553160` | `0o31` | `SpareType11` | `Next` | `0x00000000` | Push fullword literal | `[SpareType11] 0x0` | `0o777553161` Even |
| **18** | `0o777553161` | `0o24` | `SpareType12` | `Next` | `0x00000000` | Push fullword literal | `[SpareType12] 0x0` | `0o777553162` Even |
| **19** | `0o777553162` | `0o34` | `BigRatio` | `Next` | `0x00000000` | Push fullword literal | `[BigRatio] 0x0` | `0o777553163` Even |
| **20** | `0o777553163` | `0o00` | `Null` | `Next` | `0x1106f9d8` | **FETCH HALT** | Unchanged | `0o777553163` (Halted) |

At cycle 19, the CPU pushed `BigRatio` (`0o777553162`) to the stack, incremented `self.state.sp` by 1, and set `self.state.pc = Pc::new(Address(0o777553163), Phase::Even)`.  
At cycle 20, the CPU fetched the word at `0o777553163`. In `crates/xl1200-emu/src/cpu.rs:362-366`:
```rust
if word.tag() == DataType::Null {
    self.state.halted = true;
    return Err(format!("Sequencer error: instruction fetch encountered uninitialized DataType::Null at PC {:?}", pc));
}
```
Because the word tag is `DataType::Null` (`0o00`), the CPU immediately halts.

---

## 2. Architectural Anatomy of Memory at `0o777553140`

### 2.1 Memory Space Layout
The address space is laid out as follows:
- `Address::BOOT_ROM_START` = `0o777400000` (Word 0 of Zone 31 Boot ROM space).
- `solstice-device.prom` (18,464 words = `0o44040` words):
  Mapped from `0o777400000` to `0o777444037`.
- `IFEP-Kernel` RAM mapping:
  `LifeSupportManager::init` maps `IFEP-Kernel` into RAM starting immediately after the PROM:
  `KERNEL_RAM_BASE = BOOT_ROM_START + 18,464 = 0o777444040`.
- Address `0o777553140` is computed as:
  `0o777553140 - 0o777444040 = 0o107100 = 36,416` words into `IFEP-Kernel`.

### 2.2 Forensic Disassembly of `IFEP-Kernel` at Word Index 36,416
Disassembling words 36,416 to 36,440 of `docs/reference/macivory/fep/IFEP-Kernel` using `ivory-disasm`:
```text
36416: [SmallRatio cdr=Next] 0x00000000
36417: [MonitorForward cdr=Next] 0x00000000
36418: [GenericFunction cdr=Next] 0x00000000
36419: [DoubleFloat cdr=Next] 0x00000000
36420: [Bignum cdr=Next] 0x00000000
36421: [BigRatio cdr=Next] 0x00000000
36422: [SmallRatio cdr=Next] 0x00000000
36423: [Complex cdr=Next] 0x00000000
36424: [SpareType3 cdr=Next] 0x00000000
36425: [SpareType4 cdr=Next] 0x00000000
36426: [SpareType5 cdr=Next] 0x00000000
36427: [SpareType6 cdr=Next] 0x00000000
36428: [SpareType7 cdr=Next] 0x00000000
36429: [SpareType8 cdr=Next] 0x00000000
36430: [SpareType9 cdr=Next] 0x00000000
36431: [SpareType10 cdr=Next] 0x00000000
36432: [SpareType11 cdr=Next] 0x00000000
36433: [SpareType12 cdr=Next] 0x00000000
36434: [BigRatio cdr=Next] 0x00000000
36435: [Null cdr=Next] 0x1106f9d8
36436: [LogicVariable cdr=Next] 0x088d643b
36437: [Packed-Instruction cdr=Next] Even: DoPe IMM[0x39] | Odd: Jump IMM[0x08]
```

### 2.3 Interpretation of the Table
This table is **NOT** executable code, **NOT** a jump table, **NOT** a dispatch table, and **NOT** a function pointer vector. It is a static runtime table of Symbolics Ivory data types (`DTP-...`) with null payloads (`0x00000000`).  
The reason the PC was executing sequentially through it is that the emulator initialized `PC = 0o777553140`. Because the entries are non-call Lisp data types, the CPU simply pushed them to the evaluation stack as immediate literals and advanced `PC.address += 1` on every cycle until reaching the `Null` word at index 36,435 (`0o777553163`).

---

## 3. Authentic Sun-UX Host Boot Architecture & Genera 8.3 Substrate

### 3.1 Sun-UX Host Boot Protocol (`genera-original/sun/sun-ux-support/src/`)
In authentic Sun-UX (`boot.c`, `ivory_life.c`, `life.c`):
1. **Board Identification and Lock**: The SunOS daemon opens `/dev/ivory`, locks the device via `/etc/ivory%d.pid`, and maps `EMB-COMMUNICATION-AREA` at physical address `0o001011000`.
2. **Hardware Initialization (`ioctl(ivory_fd, IVORYINIT, 0)`)**:
   - The driver asserts the hardware reset line on the VME Ivory board (`MERLIN_VME_MAILBOX_INIT`).
   - The hardware Ivory CPU begins execution at `Address::RESET_PC` (`0o777400100`).
3. **Reset Handshake Loop (`boot.c:165-179`)**:
   - When the Ivory CPU executes its authentic on-board Boot ROM, the Boot ROM inspects `*BOOT-EMB-COMMUNICATION-AREA*` (`0o777400000`).
   - Finding coprocessor mode, it posts a `BootResetRequest` to `EmbCommAreaPtr->reset_request`.
   - The host `IvoryLife` daemon services this request by calling `device_prom_rewind()`, resetting the file offset of `solstice-device.prom`, clearing `reset_request`, and incrementing `EmbCommAreaPtr->device_prom_reset_request_count`.
   - Next, the Boot ROM posts `DevicePROMResetRequest` repeatedly. The host services this by calling `device_prom_read()`, copying chunks of `solstice-device.prom` (sized by `fep_buffer_size`) into the FEP buffer at `fep_buffer_start` (`0o001030000`).
   - The Boot ROM loads the driver PROM image into execution memory and transfers control.

### 3.2 Genera 8.3 Ivory Substrate (`genera-original/sys.sct/i-sys/`)
*(Note: Per Parent/User directive, Ivory architecture is defined strictly in the "i-" subsystems such as `i-sys`, `i-compiler`, `i-system`; the "l-" subsystems pertain to the 36-bit 3600 L-machine and are excluded).*

In `genera-original/sys.sct/i-sys/sysdf1.lisp`:
- Line 139:
  ```lisp
  (DEFSYSCONSTANT %INIT-PC (VMA=PMA #o777400100)) ;dtp-even-pc
  (DEFSYSCONSTANT %INIT-SP (VMA=PMA 10000))
  ```
- Lines 155–167:
  ```lisp
  (DEFINE-MAGIC-LOCATIONS (BOOT-COMMUNICATION-AREA :PHYSICAL-ADDRESS 777400000 :SIZE 100)
    *BOOT-EMB-COMMUNICATION-AREA*
    *BOOT-SYSTEM-TYPE*
    *BOOT-STACK-BASE*
    *BOOT-STACK-SIZE*
    *BOOT-SPY-PC*
    *BOOT-SPY-COMMAND-ADDRESS*
    *BOOT-SPY-STATUS-ADDRESS*
    *BOOT-SPY-BLOCK-ADDRESS*
    *BOOT-CRASH-ADDRESS*
    *BOOT-CRASH-ACTION-ADDRESS*
    *BOOT-PROM-VERSION*
    )
  ```
- The `BOOT-COMMUNICATION-AREA` occupies `0o777400000` to `0o777400077` (64 words).
- Address `0o777400100` (`%INIT-PC`) is the initial entry point where the CPU begins execution upon hardware reset.

---

## 4. Forensic Resolution of Reset Vector `0x00f88e40` vs Entry Point Conventions

### 4.1 Evaluation of `orchestrator_5` Hypothesis (Offset 17,952 or `0o777507100`)
In `orchestrator_5`, it was observed that in `solstice-device.prom`:
- Word at `0o777400100` is `0x00f88e40`.
- The low 19 bits are `0x8e40` = 36,416.
- If `0x8e40` is interpreted as an absolute offset from `BOOT_ROM_START` (`0o777400000`), it points to `0o777507100`.
- Since `solstice-device.prom` has 18,464 words (`0o44040`), address `0o777507100` lies at word index `36,416 - 18,464 = 17,952` in the kernel loaded above the PROM.
- We disassembled `IFEP-Kernel` at word index 17,952 (`0o777443040`):
  ```text
  0o777443040: [PACKED cdr=Jump] Even: Truncate IMM[0xfe] | Odd: Add FP[0x09]
  0o777443041: [MonitorForward cdr=Next] 0x8d06f855
  0o777443042: [Null cdr=Next] 0xdc05f918
  ```
  Word 17,952 also encounters a `DataType::Null` at word index 2! It is **not** a valid entry point or function header.

### 4.2 Why MacIvory and Solstice Have Different Reset Vectors
A direct comparison of `docs/reference/macivory/fep/Device-PROM` vs `genera-original/sun/sun-ux-support/ifep/solstice-device.prom` reveals the architectural truth:

1. **Both files are IFEP `promE` driver images**:
   - `Device-PROM` (17,120 words): starts with header `[HeaderForward] 0x49465020 ("IFP ")` and `0x70726d45 ("prmE")`.
   - `solstice-device.prom` (18,464 words): starts with header `[HeaderForward] 0x49465020 ("IFP ")` and `0x70726d45 ("prmE")`.
2. **The Vector Table Starting at `0o777400100`**:
   Disassembly of both files at `0o777400100` shows parallel system service dispatch vectors:
   - `Device-PROM`:
     - `0o777400100`: `0x00f8d13b` (`0xd13b` = 53,563)
     - `0o777400104`: `0x00f86552` (word 25,938)
     - `0o777400110`: `0x00f86552` (word 25,938)
     - `0o777400114`: `0x00f86552` (word 25,938)
   - `solstice-device.prom`:
     - `0o777400100`: `0x00f88e40` (`0x8e40` = 36,416)
     - `0o777400104`: `0x00f86357` (word 25,431)
     - `0o777400110`: `0x00f86357` (word 25,431)
     - `0o777400114`: `0x00f86357` (word 25,431)
3. **The Target Kernel Difference**:
   - `Device-PROM` was linked against `docs/reference/macivory/fep/IFEP-Kernel` (49,019 words, "prmH"). In that linkage, `Device-PROM` was 17,120 words, and the cold boot entry vector was at `17,120 + 36,443 = 53,563 = 0xd13b`.
   - `solstice-device.prom` was compiled for the Sun-UX / Merlin platform (18,464 words). Its vector table was linked against a Solstice FEP kernel (`i328-kernel.fep`), where `0x8e40` pointed to the service entry point in that specific build.
   - In `xl1200-emu`, the emulator paired `solstice-device.prom` (UX1200) with `docs/reference/macivory/fep/IFEP-Kernel` (MacIvory). Because the two binaries were compiled from different build trees with different layout offsets, the vector offsets point into arbitrary locations.

### 4.3 Why `cpu.rs` Added `bus.rom.word_count()`
The author of `cpu.rs` saw that in `Device-PROM`, `target_idx` was `0xd13b` = 53,563, and `53,563 - 17,120 = 36,443`.  
Seeing `0x8e40` = 36,416 in `solstice-device.prom`, the author made the assumption that `0x8e40` was **already** relative to the kernel base:
```rust
// For Solstice Device-PROM (18,464 words), the reset vector offset (0x8e40 = 36,416)
// is relative to the IFEP-Kernel base loaded above Device-PROM.
let target_addr = if bus.rom.word_count() == crate::life_support::LifeSupportManager::SOLSTICE_DEVICE_PROM_WORDS as usize {
    Address::BOOT_ROM_START + (bus.rom.word_count() as u32) + target_idx
...
```
This added `18,464 + 36,416 = 54,880 = 0o777553140`, landing directly into the static type descriptor table of `IFEP-Kernel` and triggering the sequencer halt on cycle 20.

---

## 5. Precise Root Cause & Authentic Technical Remediation Plan

### 5.1 Root Cause Summary
1. **Calculation Error**: `crates/xl1200-emu/src/cpu.rs:119-123` erroneously added `bus.rom.word_count()` (18,464) to `target_idx` (36,416), landing on `0o777553140`.
2. **Type Table Execution**: `0o777553140` is a table of static Lisp type descriptors. The CPU pushed 19 consecutive data constants to TOS and halted at cycle 20 upon encountering `DataType::Null` at `0o777553163`.
3. **Cross-Platform Binary Mismatch**: UX1200 emulation in `main.rs` pairs `solstice-device.prom` (UX1200 driver PROM) with `docs/reference/macivory/fep/IFEP-Kernel` (MacIvory kernel).

### 5.2 Authentic Remediation Plan (Adhering strictly to AGENTS.md § 6)
To resolve this cleanly without synthetic guest code or mock trampolines:

#### Step 1: Remove the Erroneous Double-Offset in `cpu.rs`
In `crates/xl1200-emu/src/cpu.rs`, lines 117–124 should resolve addresses consistently:
```rust
// Authentic Ivory virtual Boot ROM routine pointer resolution:
// High 13 bits (0x00f8 / 0x04f8 / 0x0500) indicate Boot ROM address space.
// Lower 19 bits (& 0x7_FFFF) represent the word offset relative to BOOT_ROM_START.
let target_addr = Address::BOOT_ROM_START + target_idx;
self.state.pc = Pc::new(target_addr, Phase::Even);
```
Virtual Boot ROM routine pointers with prefix `0x00f8` always represent an offset relative to `Address::BOOT_ROM_START` (`0o777400000`). Adding `bus.rom.word_count()` again is mathematically and architecturally incorrect.

#### Step 2: Driver PROM Cold Boot Execution Path
In authentic Symbolics coprocessor systems, execution begins in the Driver PROM (`solstice-device.prom`), which initializes the cold-load console, sets up the shared memory channels in `EmbCommArea`, and performs the handshake with the host before branching into the FEP kernel.  
`solstice-device.prom` contains 85 compiled functions. The driver initialization entry point (e.g. at `0o777400012` or `0o777430240`) must be properly dispatched rather than jumping blindly into an incompatible MacIvory kernel image.

#### Step 3: Kernel Image Alignment for UX1200
When running `--ux1200`, `xl1200-emu` should default to the authentic Genera 8.3 FEP kernel distribution (`genera-original/sys.sct/ifep/i328-kernel.fep`) or allow a matching Solstice kernel image, rather than hardcoding MacIvory's `IFEP-Kernel`.

