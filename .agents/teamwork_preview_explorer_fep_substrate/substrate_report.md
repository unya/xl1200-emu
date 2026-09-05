# MacIvory Substrate C Code, Boot Architecture & FEP Kernel Entry Report

**Author**: Explorer 2 (`teamwork_preview_explorer_fep_substrate`)  
**Parent**: Sentinel / Orchestrator (`50416c9b-bc18-4f33-9caa-f0ad14bfa549`)  
**Target Repository**: `/home/pl/projects/ivory`  
**Date**: 2026-09-05  

---

## 1. Executive Summary

MacIvory operates as a NuBus coprocessor hosted by a Motorola 68k Macintosh, communicating via the Embedded Life-Support protocol (`embCommunicationArea` at `0o001011000`). In coprocessor mode, `Device-PROM` (17,120 words at `0o777400000`) acts as a specialized hardware driver overlay, while `IFEP-Kernel` (49,019 words at `0o777441340`) contains the complete Ivory FEP operating system.

The Victory Auditor rejected completion because the emulator halted at cycle 116 at `0o0777435553` inside `Device-PROM`. Our investigation has uncovered the exact mechanism:
1. At cycle 115 (`PC=0o0777435552`), `Device-PROM` executes `[CALL IndirectPrefetch cdr=Jump] target=0o0076001000 (0x00f80200)`.
2. In `crates/xl1200-emu/src/cpu.rs` (lines 268–277), `CallIndirect` pushes a call frame header, but unconditionally increments `self.state.pc = Pc::new(current_pc.address + 1, Phase::Even)` instead of branching to the callee entry point (`0o777401000`).
3. Because `word.cdr() == CdrCode::Jump`, this instruction is a zero-argument jump/tail call that has no subsequent argument pushes in the caller stream. By falling through to `current_pc.address + 1`, the CPU executed the adjacent data word at `0o0777435553` (`[PACKED cdr=Next] Even: Halt SP[-179]`).
4. Once `CallIndirect` and all fullword Call instructions properly branch to `entry_addr` when `word.cdr() == CdrCode::Jump`, execution jumps to `0o777401000`, continues to `0o777401400`, and at `0o777401414` executes `[CALL IndirectPrefetch cdr=Jump] target=0o0076144002 (0x00f8c802)`, which directly enters **`IFEP-Kernel` at address `0o777544002`** (word 51,202 from base, 34,082 words into `IFEP-Kernel`).

---

## 2. MacIvory Boot Architecture & Handshake Protocol

### 2.1 Hardware Boot Flow (from Substrate C Sources)
Analysis of recovered Symbolics MacIvory host substrate C sources in `docs/reference/macivory/substrate/` reveals the authentic hardware startup sequence:

```text
+-------------------------------------------------------------------------------+
| Macintosh Host Application (Ivory.c, MacIvory-init.c, Hardware-Init.c)         |
| 1. Discovers MacIvory NuBus board in slot (IvoryBoardID = 0x014F).             |
| 2. Allocates and initializes embCommunicationArea at physical 0o001011000:    |
|    - identifier = 'DBME' (0x454D4244 in big-endian ASCII)                    |
|    - version = 1, system_type = SystemTypeMacIvory3 (01014 octal = 524)       |
|    - guest_status = InitializingGuestStatus (1)                              |
| 3. M1LoadBootROM / M3LoadBootROM (Ivory.c:1182-1293):                         |
|    - Asserts Ivory CPU Reset (HaltIvory).                                     |
|    - Writes pseudo BootROM resource ('ivBR') to BootROMBaseAddress            |
|      (0o777400000).                                                           |
|    - Writes physical pointer to embCommunicationArea into                      |
|      brcEmbCommAreaAddress (0o777400000 + 0) with DataType::PhysicalAddress.  |
| 4. DoStartIFEP (Ivory.c:1315-1358):                                           |
|    - Calls StartIvory(): asserts micrc3Boot register to release CPU reset.   |
|    - Polls guest_status until guest sets InitializedGuestStatus (2).          |
+---------------------------------------+---------------------------------------+
                                        |
                                        v
+-------------------------------------------------------------------------------+
| Ivory CPU Boot Sequence (reset.c, IFEP.c)                                      |
| 1. Starts execution at reset vector 0o777400100.                              |
| 2. Reads BootROM comm area (0o777400000) to find embCommunicationArea.       |
| 3. Issues ResetRequest::BootReset (-3) into embCommunicationArea.reset_request|
|    -> Host calls CloseDevicePROM() and prepares file stream (reset.c:266).    |
| 4. Issues ResetRequest::DevicePROMReset (-2) in chunks:                       |
|    -> Host calls ReadDevicePROMChunk() (IFEP.c:172) to stream :Ivory:IFEP:    |
|       Device-PROM into fep_buffer_start (0o001030000).                        |
| 5. Transfers execution to Device-PROM overlay routines.                       |
| 6. Once IFEP kernel is entered, guest issues ResetRequest::FEPReset (-1):     |
|    -> Host calls CloseDevicePROM() and ResetCommArea(FALSE) (reset.c:279).    |
|    -> Host transitions FEP status to RunningFEPStatus (0) and guest_status    |
|       to RunningGuestStatus (5).                                              |
+-------------------------------------------------------------------------------+
```

### 2.2 Emulator Architecture (`xl1200-emu --macivory`)
Because `xl1200-emu` is an emulator running on a host OS without NuBus physical slots:
- `Device-PROM` (17,120 words) is directly preloaded into `SystemBus.rom` at `0o777400000`–`0o777441337`.
- `IFEP-Kernel` (49,019 words) is directly preloaded into `SystemBus.ram` at `0o777441340`–`0o777601132`.
- `LifeSupportManager::init` directly sets up `brcEmbCommAreaAddress` (`0o777400000`) pointing to `0o001011000`.
- The virtual device channel table is threaded: `ColdLoad` -> `Console` -> `Disk` -> `HostFile` -> `Network` -> `SCSI` -> `Command` -> `NULL`.

---

## 3. Memory Mapping & Seam Between `Device-PROM` and `IFEP-Kernel`

### 3.1 Address Map Summary

| Region | Physical Octal Address | Word Count | Data Format / Source |
|:---|:---:|:---:|:---|
| **BootROM Comm Area** | `0o777400000` .. `0o777400007` | 8 words | Shared vectors: `brcEmbCommAreaAddress` (0), `brcSystemType` (1), `brcStackBase` (2), `brcStackSize` (3) |
| **CPU Reset Vector** | `0o777400100` | 1 word | `[COMPILED-FUNCTION cdr=Next] entry=0o0076150473 (0x00f8d13b)` |
| **Device-PROM (promE)** | `0o777400000` .. `0o777441337` | 17,120 words | MacIvory device drivers, cold-load hooks, host queue interfaces |
| **Device-PROM / Kernel Seam** | `0o777441337` / `0o777441340` | — | Boundary between `promE` and `promH` |
| **IFEP-Kernel (promH)** | `0o777441340` .. `0o777601132` | 49,019 words | Universal Ivory FEP Operating System kernel (`.flod` binary) |
| **Kernel Spillover into RAM** | `0o777600000` .. `0o777601132` | 603 words | Physical boot ROM window ends at `0o777577777`; last 603 words reside in RAM |
| **embCommunicationArea** | `0o001011000` .. `0o001011177` | 128 words | Master shared memory (`'DBME'`, guest/host status, queues) |
| **FEP Communication Area** | `0o001010000` .. `0o001010377` | 256 words | FEP legacy comm area (`FEPComm.h`) |
| **ColdLoadChannel** | `0o001012000` | — | Virtual console channel (Type 6), output/input circular FIFOs |

### 3.2 Seam Contiguity Verification
- Word `0o777441337` is the last word of `Device-PROM` (index 17,119).
- Word `0o777441340` is the first word of `IFEP-Kernel` (index 0).
- Word `0o777601132` is the last word of `IFEP-Kernel` (index 49,018).
- `17,120 + 49,019 = 66,139` words contiguous from `0o777400000` to `0o777601132`.

---

## 4. Execution Flow & Transition into `IFEP-Kernel`

### 4.1 Step-by-Step Call Trace from Reset Vector

```text
[Step 1: Reset Vector]
  0o777400100: [COMPILED-FUNCTION cdr=Next] entry=0o0076150473 (0x00f8d13b)
  - Raw 16-bit word on bus: 0xd13b.
  - In hardware EPROMs, low 16 bits are byte-swapped: 0x3bd1 (0o35721).
  - Target entry: 0o777400000 + 0o35721 = 0o0777435721.

[Step 2: Initialization Sequence (Cycles 1..114)]
  - PC=0o0777435721..0o0777435551:
    Executes BindLocative, PushConstant, Car, TypeMember, CoprocessorWrite, Dpb,
    setting up stack pointers and control registers.

[Step 3: Fatal Bottleneck at Cycle 115]
  - PC=0o0777435552:
    0o0777435552: [CALL IndirectPrefetch cdr=Jump] target=0o0076001000 (0x00f80200)
  - Target resolution:
    0x00f80200 & 0x7_FFFF = 0x200 (512 words = 0o1000 octal).
    Address::BOOT_ROM_START + 0o1000 = 0o777401000.
  - BUG in cpu.rs:
    cpu.rs sets self.state.pc = Pc::new(current_pc.address + 1, Phase::Even) = 0o0777435553.
    0o0777435553 decodes as: [PACKED cdr=Next] Even: Halt SP[-179] | Odd: Block0Read.
    CPU executes Halt at cycle 116!

[Step 4: Remediation — Correct Call Branching]
  - When word.cdr() == CdrCode::Jump, CallIndirect MUST set:
    self.state.pc = Pc::new(entry_addr, phase) -> 0o777401000:Even.

[Step 5: Continued Initialization in Device-PROM]
  - 0o777401000: [PACKED cdr=Next] Even: Endp SP[-15] | Odd: Push FP[0x43]
  - 0o777401001: [PACKED cdr=Jump] Even: PushLexicalVar0 LP[0x16] | Odd: Push SP[-191]
  - 0o777401002: [CALL IndirectPrefetch cdr=Normal] target=0o0076001400 (0x00f80300)
    -> Calls 0o777401400.

[Step 6: Cross-Boundary Jump into IFEP-Kernel]
  - At 0o777401414 inside Device-PROM:
    0o777401414: [CALL IndirectPrefetch cdr=Jump] target=0o0076144002 (0x00f8c802)
  - Target resolution:
    0x00f8c802 & 0x7_FFFF = 0xc802 = 51,202 words from BOOT_ROM_START.
    Address = 0o777400000 + 0o144002 = 0o777544002.
  - Boundary check:
    51,202 > 17,120 (Device-PROM size).
    Offset within IFEP-Kernel: 51,202 - 17,120 = 34,082 words.
  - EXECUTION DIRECTLY TRANSFERS INTO IFEP-KERNEL!
```

### 4.2 Cross-Boundary Function Dispatch Table
The dispatch table located at words `0o0777400025` through `0o0777400107` in `Device-PROM` contains 65 compiled function vectors. Many of these vectors have target offsets $\ge 17,120$, confirming that `Device-PROM` was compiled with direct external call linkages into `IFEP-Kernel`:
- `0o0777400035`: target `0x00f89912` = 39,186 words (22,066 words into `IFEP-Kernel`).
- `0o0777400044`: target `0x00f8764b` = 30,283 words (13,163 words into `IFEP-Kernel`).
- `0o0777400046`: target `0x00f8a54d` = 42,317 words (25,197 words into `IFEP-Kernel`).
- `0o0777400050`: target `0x00f8c34d` = 50,000 words (32,880 words into `IFEP-Kernel`).
- `0o0777400052`: target `0x00f8bc4e` = 48,206 words (31,086 words into `IFEP-Kernel`).
- `0o0777400057`: target `0x00f8fb1d` = 64,285 words (47,165 words into `IFEP-Kernel`).
- `0o0777400064`: target `0x00f8fe22` = 65,058 words (47,938 words into `IFEP-Kernel`).
- `0o0777400072`: target `0x00f8e022` = 57,378 words (40,258 words into `IFEP-Kernel`).
- `0o0777400076`: target `0x00f8c222` = 49,698 words (32,578 words into `IFEP-Kernel`).

---

## 5. Root Cause Analysis of Cycle 116 Halt

### 5.1 The Misunderstood CDR Code Semantics
In `crates/xl1200-emu/src/cpu.rs` lines 254–284:
```rust
DataType::CallIndirect | DataType::IndirectPrefetch => {
    let ret_pc = Pc::new(current_pc.address + 1, Phase::Even);
    self.push_call_frame(bus, ret_pc);
    let phys_addr = Self::resolve_target_address(word.data());
    let target_fn = bus.read_word(phys_addr);
    let (entry_addr, phase) = Self::resolve_function_entry(target_fn, phys_addr);
    let phase_tag = if phase == Phase::Odd { DataType::OddPc } else { DataType::EvenPc };
    self.registers.write(reg::CONTINUATION, Word::new(CdrCode::Next, phase_tag, entry_addr.0));
    self.state.pc = Pc::new(current_pc.address + 1, Phase::Even); // BUG!
}
```

The author pushed `ret_pc` (`current_pc.address + 1`) to the stack frame, recorded the callee in `reg::CONTINUATION`, and then set `self.state.pc = ret_pc`.

### 5.2 Architectural Ground Truth (Fullword vs Packed CDR Codes)
1. **Packed Instructions (`tag >= 0o60`)**:
   `CdrCode::Jump (3)` indicates that only the Even halfword instruction is present; after executing Even, sequential execution advances directly to `PC.address + 1` in `Phase::Even`, skipping Odd phase padding.
2. **Fullword Call Instructions (`tag 0o50..=0o57`)**:
   `CdrCode::Jump (3)` indicates a **zero-argument jump/tail call**. There are no subsequent argument pushes in the caller instruction stream. Therefore, the CPU must branch immediately:
   `self.state.pc = Pc::new(entry_addr, phase);`
3. If `word.cdr() == CdrCode::Next (0)`, the instruction initiates a multi-word call: arguments will be pushed by subsequent instructions before a `FinishCallN` instruction executes the transfer to `reg::CONTINUATION`.

### 5.3 Codified Error in Test Suite
In `crates/xl1200-emu/src/cpu.rs` lines 1315–1317:
```rust
// 1. Must advance sequentially in caller: PC.address + 1, Phase::Even
assert_eq!(cpu.state.pc.address, call_pc.address + 1);
assert_eq!(cpu.state.pc.phase, Phase::Even);
```
This unit test codified the erroneous sequential fall-through, causing subsequent developers to believe that halting at cycle 116 was expected behavior.

---

## 6. Life-Support Data Structures & Vectors

### 6.1 `embCommunicationArea` Vector Requirements
To support execution from `Device-PROM` into `IFEP-Kernel`:
1. **`brcEmbCommAreaAddress` (`0o777400000`)**: Must contain `[Locative / PhysicalAddress] 0o001011000`.
2. **`identifier` (`0o001011000 + slot::IDENTIFIER`)**: Must be `0x454D4244` (`'DBME'`).
3. **`version` (`slot::VERSION`)**: Must be `1`.
4. **`system_type` (`slot::SYSTEM_TYPE`)**: Must be `0o1014` (MacIvory Model 3).
5. **`fep_buffer_start` / `size` (`slot::FEP_BUFFER_START/SIZE`)**: Pointer to buffer (`0o001030000`, 8192 words).
6. **`channel_table` / `cold_load_channel`**: Must point to `ColdLoadChannel` (`0o001012000`).
7. **`fep.status` Bitfield Layout (Slot 39)**:
   Per Motorola 68k big-endian C bitfield rules in `embed.h`:
   - bits 7:0: `status` (`0 = Running`, `1 = Idle`, `-1 = Halted`)
   - bit 8: `cursor` (blink toggle)
   - bit 9: `busy`
   - bit 10: `error`
   - bit 11: `lisp_is_loaded`
   - bits 31:12: padding

### 6.2 `ColdLoadChannel` Drawing Command Protocol
Once `IFEP-Kernel` executes its initialization, it writes drawing opcodes to `display_output_queue_ptr`:
- Format: `(opcode << 24) | (data & 0x00FFFFFF)`
- Character Drawing: `opcode = 0o0000`, `data = ASCII / Lisp character code`
- Set Cursor Position: `opcode = 0o0001`, `x = data & 0xFFF`, `y = (data >> 12) & 0xFFF`
- Clear Screen: `opcode = 0o0003`
- Keystrokes injected into `keyboard_input_queue_ptr` are consumed by the FEP command loop when `take_index != put_index`.

---

## 7. Concrete Remediation Plan for Implementation Team

### 7.1 Proposed Code Patch for `crates/xl1200-emu/src/cpu.rs`

```rust
// In crates/xl1200-emu/src/cpu.rs, lines 254-284:
match word.tag() {
    DataType::CallCompiledEven | DataType::CallCompiledEvenPrefetch => {
        let ret_pc = Pc::new(current_pc.address + 1, Phase::Even);
        self.push_call_frame(bus, ret_pc);
        let target_addr = Self::resolve_target_address(word.data());
        self.registers.write(reg::CONTINUATION, Word::new(CdrCode::Next, DataType::EvenPc, target_addr.0));
        if word.cdr() == CdrCode::Jump {
            self.state.pc = Pc::new(target_addr, Phase::Even);
        } else {
            self.state.pc = Pc::new(current_pc.address + 1, Phase::Even);
        }
    }
    DataType::CallCompiledOdd | DataType::CallCompiledOddPrefetch => {
        let ret_pc = Pc::new(current_pc.address + 1, Phase::Even);
        self.push_call_frame(bus, ret_pc);
        let target_addr = Self::resolve_target_address(word.data());
        self.registers.write(reg::CONTINUATION, Word::new(CdrCode::Next, DataType::OddPc, target_addr.0));
        if word.cdr() == CdrCode::Jump {
            self.state.pc = Pc::new(target_addr, Phase::Odd);
        } else {
            self.state.pc = Pc::new(current_pc.address + 1, Phase::Even);
        }
    }
    DataType::CallIndirect | DataType::IndirectPrefetch => {
        let ret_pc = Pc::new(current_pc.address + 1, Phase::Even);
        self.push_call_frame(bus, ret_pc);
        let phys_addr = Self::resolve_target_address(word.data());
        let target_fn = bus.read_word(phys_addr);
        let (entry_addr, phase) = Self::resolve_function_entry(target_fn, phys_addr);
        let phase_tag = if phase == Phase::Odd { DataType::OddPc } else { DataType::EvenPc };
        self.registers.write(reg::CONTINUATION, Word::new(CdrCode::Next, phase_tag, entry_addr.0));
        if word.cdr() == CdrCode::Jump {
            self.state.pc = Pc::new(entry_addr, phase);
        } else {
            self.state.pc = Pc::new(current_pc.address + 1, Phase::Even);
        }
    }
    DataType::CallGeneric | DataType::GenericPrefetch => {
        let ret_pc = Pc::new(current_pc.address + 1, Phase::Even);
        self.push_call_frame(bus, ret_pc);
        let target_addr = Self::resolve_target_address(word.data());
        self.registers.write(reg::CONTINUATION, Word::new(CdrCode::Next, DataType::GenericFunction, target_addr.0));
        if word.cdr() == CdrCode::Jump {
            self.state.pc = Pc::new(target_addr, Phase::Even);
        } else {
            self.state.pc = Pc::new(current_pc.address + 1, Phase::Even);
        }
    }
    _ => ...
}
```

### 7.2 Main Loop & Test Remediation
1. In `crates/xl1200-emu/src/main.rs`:
   - Remove lines 319–324 that caught `Err("CPU is halted")` and exited 0.
   - Remove lines 343–345 that printed `"Note: FEP> prompt was not reached"` and exited 0.
2. In `crates/xl1200-emu/tests/e2e_fep_tests.rs`:
   - Remove mocked terminal character feeding; allow guest CPU stepping to draw the banner and prompt directly to `ColdLoadChannel`.
3. In `crates/xl1200-emu/tests/m4_system_stress_tests.rs`:
   - Remove assertions expecting a halt at cycle 116.

---

## 8. Conclusion

`Device-PROM` and `IFEP-Kernel` form a unified 66,139-word memory space. The fatal halt at cycle 116 was caused by a single defect: failure of fullword Call instructions with `word.cdr() == CdrCode::Jump` to branch to `entry_addr`. Correcting this behavior allows the CPU to advance past `0o0777435552` into `0o777401000`, reach `0o777401414`, and execute the cross-boundary jump into `IFEP-Kernel` at `0o777544002`.
