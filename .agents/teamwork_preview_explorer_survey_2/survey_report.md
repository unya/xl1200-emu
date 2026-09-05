# Technical Survey Report: Embedded Life-Support Handshake & Memory Mapping (R2)

**Author:** Survey Explorer 2  
**Date:** 2026-09-05  
**Mission Area:** R2 — Embedded Life-Support Handshake & Memory Mapping  
**Workspace:** `/home/pl/projects/ivory`

---

## 1. Executive Summary

This report delivers an exhaustive architectural survey of the **Symbolics Embedded Life-Support Protocol** (`embCommunicationArea`), FEP reset handshake state machine, virtual device channel subsystem, and ROM/RAM memory mapping for the Symbolics Ivory coprocessor mode (MacIvory Model 3 and UX1200 Solstice).

### Key Survey Findings:
1. **Shared Memory Protocol (`embCommunicationArea` at `0o001011000` / `0x41200`)**:
   - The master control block begins with magic `'DBME'` (`0x454D4244`) and version 1.
   - Pointers within communication memory are `EmbPtr` values (32-bit unsigned word offsets from `EMB_COMM_AREA_ADDRESS`, with `-1` / `0xFFFF_FFFF` as `NULL`).
   - Slot layout divergence: `crates/xl1200-emu/src/life_support/comm_area.rs` defines `CONSOLE_CHANNEL` at slot 41, whereas in the authoritative reference (`docs/reference/macivory/substrate/embed.h`), slot 41 is `signal_interrupt_vector`, and the console is discovered via the linked list from `channel_table` (slot 21).
   - `guest_status` is mapped at slot 46 in `xl1200-emu`, which corresponds to `pad0` in `embed.h` (the reference placed host-private `guest_status` at offset 58).

2. **FEP Reset Handshake Protocol**:
   - The handshake is governed by two fields: `reset_request` (slot 32, guest-to-host) and `fep.status` / `guest_status` (slot 39 / slot 46).
   - Upon completing initial driver registration, the FEP issues `ResetRequest::FEPReset` (`-1`).
   - The host must acknowledge by:
     1. Clearing `reset_request = NoResetRequest (0)`.
     2. Closing any active `Device-PROM` file chunks.
     3. Partially resetting device queues (`ResetCommArea(FullReset = FALSE)`: flushing ColdLoad keyboard queue, resetting SCSI, HostFile, and Disk command/status queues).
     4. Setting `guest_status = RunningGuestStatus (5)`.

3. **Virtual Device Channel Linked List (`channel_table`)**:
   - Chained via `channel.next` (`EmbPtr` at word offset 2 of every channel structure).
   - Standard chain: `ColdLoad` (Type 6) $\rightarrow$ `Console` (Type 2) $\rightarrow$ `Disk` (Type 1) $\rightarrow$ `HostFile` (Type 7) $\rightarrow$ `Network` (Type 3) $\rightarrow$ `SCSI` (Type 5) $\rightarrow$ `Command` (Type 4) $\rightarrow$ `NULL_EMB_PTR`.
   - **Critical Bug in `ColdLoadChannel`**: `display_width` and `display_height` are specified in **pixels** ($640 \times 384$), but `cold_load.rs` initialized them to $80 \times 24$ (character cells). This causes guest drawing routines to miscalculate line wrapping and screen geometry.
   - **Critical Bug in Opcode Parsing**: `cold_load.rs` extracts opcodes via `(word >> 16) & 0xFFFF`, whereas `Cold-Load.c` packs opcodes into the high 8 bits: `((word >> 24) & 0xFF)`. Furthermore, `SetCursorpos` encodes 12-bit X and 12-bit Y coordinates: `x = data & 0xFFF; y = (data >> 12) & 0xFFF`.

4. **Device-PROM & IFEP-Kernel Memory Mapping**:
   - `Device-PROM` (`IFEP promE`, 17,120 words) maps at `0o777400000` to `0o777441337`.
   - `IFEP-Kernel` (`IFEP promH`, 49,019 words) maps directly into RAM starting immediately above `Device-PROM` at `0o777441340` through `0o777601232` (total 66,139 words).
   - **Root Cause of Cycle 470 Failure**: The emulator halts / executes zeroes at cycle 470 because `cpu.rs` erroneously treats `CdrCode::Jump` on fullword call instructions (`CallCompiledEven/Odd`, `CallIndirect`) as an immediate branch! In Ivory architecture, `CallCompiled*` instructions are `StartCall` operations that push a call frame header, set the `CONTINUATION` register to the callee, and advance sequentially to push arguments. Control is transferred only when `FinishCall` is encountered. Branching prematurely causes the CPU to enter data tables and read unmapped memory.

---

## 2. Memory Architecture & Shared Structures

### 2.1 Memory Map Overview

```text
Physical Address Space:
0o000000000 - 0o000017777 : Low Scratch RAM & Hardware Vectors
0o000020000 - 0o000027777 : Default Control Stack (SP/FP/LP initial: 0o000020000)
0o000030000 - 0o000037777 : Binding Stack (BAR0: 0o000030000, BAR1: 0o000040000)
0o001010000 - 0o001010377 : FEP Communications Area (FEPCommArea, 256 words)
0o001010400 - 0o001010777 : System Communications Area (SysCommArea, 256 words)
0o001011000 - 0o001011777 : Embedded Communication Area (embCommunicationArea, 512 words)
0o001012000 - 0o001012777 : ColdLoadChannel (Type 6, unit 0)
0o001013000 - 0o001013777 : EmbConsoleChannel (Type 2, unit 0, X11 protocol)
0o001014000 - 0o001015777 : DiskChannel (Type 1, unit 0, virtual disk)
0o001016000 - 0o001017777 : HostFileChannel (Type 7, unit 0, host filesystem)
0o001020000 - 0o001021777 : NetworkChannel (Type 3, unit 0, packet queues)
0o001022000 - 0o001023777 : SCSIChannel (Type 5, unit 0, IFEP SCSI)
0o001024000 - 0o001027777 : CommandChannel (Type 4, master RPC)
0o001030000 - 0o001047777 : FEP Chunk Transfer Buffer (8192 words / 32 KiB)

Boot ROM & Coprocessor Execution Window:
0o777400000 - 0o777400077 : BootROM Communications Area (brc* slots 0..7)
0o777400100               : CPU Reset Vector (DTP-COMPILED-FUNCTION -> 0o777435721)
0o777400000 - 0o777441337 : Device-PROM (17,120 words / 85,602 bytes)
0o777441340 - 0o777601232 : IFEP-Kernel Overlay in RAM (49,019 words / 245,099 bytes)
```

### 2.2 BootROM Communications Area (`0o777400000`)

Located at the very base of the Boot ROM window (`0o777400000`). Pre-initialized by host before releasing the CPU run line:

| Word Offset | Ivory Address | Constant Name | Type / Tag | Value / Semantics |
|:---:|:---:|:---|:---:|:---|
| `+0` | `0o777400000` | `brcEmbCommAreaAddress` | `Locative` / `PhysicalAddress` | `0o001011000` (points to `embCommunicationArea`) |
| `+1` | `0o777400001` | `brcSystemType` | `Fixnum` | `0o1014` (MacIvory3) or `0o1012` (UX1200S) |
| `+2` | `0o777400002` | `brcStackBase` | `PhysicalAddress` | `0o000100000` (initial scratch stack base) |
| `+3` | `0o777400003` | `brcStackSize` | `Fixnum` | `0o10000` (4096 words stack size) |
| `+4` | `0o777400004` | `brcSpyPC` | `Fixnum` | `0` (debugging spy entry PC) |
| `+5` | `0o777400005` | `brcSpyCommandAddress` | `Locative` | `0` (spy command mailbox) |
| `+6` | `0o777400006` | `brcSpyStatusAddress` | `Locative` | `0` (spy status mailbox) |
| `+7` | `0o777400007` | `brcSpyBlockAddress` | `Locative` | `0` (spy parameter block pointer) |

*Implementation Status*: `crates/xl1200-emu/src/life_support/mod.rs` currently initializes only slots `+0` and `+1`. Slots `+2` and `+3` must also be populated to conform to `Ivory.h`.

---

### 2.3 `embCommunicationArea` Master Slot Map

Base address: `0o001011000` (`0x41200`). Every slot is a 32-bit word (`DTP-FIXNUM` or `DTP-LOCATIVE`).

| Slot (Word) | Field Name in `embed.h` | Reference Semantics | Current `xl1200-emu` Status | Discrepancy Note |
|:---:|:---|:---|:---|:---|
| **0** | `identifier` | `0x454D4244` ('DBME' / ASCII "EMBD") | Initialized (`MAGIC_IDENTIFIER_DBME`) | Match |
| **1** | `version` | Communication architecture version (`1`) | Initialized (`1`) | Match |
| **2** | `system_type` | `0o1014` (MacIvory3) / `0o1012` (UX1200S) | Initialized from personality | Match |
| **3** | `number_of_slots` | Number of guest-visible slots (64 or 128) | Set to 64 | Match |
| **4** | `comm_memory_size` | Total size of comm memory (`0x10000`) | Set to `0x10000` (64K words) | Match |
| **5** | `life_support_version` | Host life-support version | Set to 1 | Match |
| **6** | `support_library_version`| Support library version | Set to 1 | Match |
| **7** | `guest_major_version` | Guest major version | Set to 0 | Match |
| **8** | `guest_minor_version` | Guest minor version | Set to 0 | Match |
| **9** | `fep_major_version` | FEP major version (330) | Set to 0 | Should be 330 |
| **10** | `fep_minor_version` | FEP minor version (0) | Set to 0 | Match |
| **11** | `guest_buffer_start` | Guest-allocated communication buffer | Initially `NULL_EMB_PTR` | Match |
| **12** | `guest_buffer_size` | Size of guest buffer in words | 0 | Match |
| **13** | `host_buffer_start` | Host-allocated communication buffer | Initially `NULL_EMB_PTR` | Match |
| **14** | `host_buffer_size` | Size of host buffer in words | 0 | Match |
| **15** | `fep_buffer_start` | Buffer for FEP kernel chunks | Points to `0o001030000` (`to_emb_ptr`) | Match |
| **16** | `fep_buffer_size` | Size of FEP buffer (8192 words / 32 KiB) | `0x2000` words | Match |
| **17** | `guest_to_host_signals` | Bitmask of asserted guest signals | Initialized to 0 | Match |
| **18** | `live_guest_to_host_signals` | Bitmask of active guest signals | Initialized to 0 | Match |
| **19** | `host_to_guest_signals` | Bitmask of asserted host signals | Initialized to 0 | Match |
| **20** | `live_host_to_guest_signals` | Bitmask of active host signals | Initialized to 0 | Match |
| **21** | `channel_table` | Head of linked channel list | Points to `ColdLoadChannel` (`0o001012000`)| Match |
| **22** | `boot_disk_channel` | Boot disk channel pointer | Points to `DiskChannel` (`0o001014000`) | Match |
| **23** | `cold_load_channel` | Cold load stream channel pointer | Points to `ColdLoadChannel` | Match |
| **24** | `command_channel` | Master RPC command channel pointer | Points to `CommandChannel` | Match |
| **25** | `main_memory_map` | Pointer to memory region array | Points to map table at base+128 | Match |
| **26** | `main_memory_map_size` | Number of 64-bit entries in map | 1 | Match |
| **27** | `bad_memory_map` | Pointer to bad memory hole table | `NULL_EMB_PTR` | Match |
| **28** | `bad_memory_map_size` | Number of bad memory entries | 0 | Match |
| **29** | `clock_signal` | Simulated clock interrupt signal (-1) | `0xFFFF_FFFF` | Match |
| **30** | `clock_interval` | Microseconds per tick (16,667 µs = 60Hz)| 16,667 | Match |
| **31** | `run_lights` | Bitmask of run lights indicators | Initialized to 0, read in poll | Match |
| **32** | `reset_request` | Guest reset mailbox (cleared by host) | Polled in `poll()` | Match |
| **33** | `board_serial_number` | Board hardware serial number | 42001 | Match |
| **34** | `board_major_version` | Board hardware major revision | 3 | Match |
| **35** | `board_minor_version` | Board hardware minor revision | 0 | Match |
| **36** | `spy_command` | Remote debug spy command | 0 | Match |
| **37** | `spy_status` | Remote debug spy status | 0 | Match |
| **38** | `stop_request` | Force guest CPU halt flag | 0 | Match |
| **39** | `fep` status word | Bitfield: status, cursor, busy, error | Read in poll | Match |
| **40** | `restart_applications`| Request host restart applications | 0 | Match |
| **41** | `signal_interrupt_vector`| (Unused in reference) | **Mapped to `CONSOLE_CHANNEL` in `xl1200-emu`** | **Discrepancy** |
| **42** | `base_register` | MacIvory NuBus base register | 0 | Match |
| **43** | `MacOS_version` | Host OS version (e.g. `0x0710_0000`) | Set based on personality | Match |
| **44** | `Symbolics_keyboard_version`| Keyboard driver revision | 0 | Match |
| **45** | `MacIvory_NVRAM_settings`| NVRAM settings record | 0 | Match |
| **46** | `pad0` (ref) / `guest_status`| Host-private padding in ref | **Used as `GUEST_STATUS` in `xl1200-emu`** | **Discrepancy** |

---

## 3. FEP Reset Handshake Protocol & State Transitions

### 3.1 Handshake Sequence Diagram

```mermaid
sequenceDiagram
    autonumber
    participant Host as Life-Support Host (Rust Emulator)
    participant FEP as Ivory CPU / IFEP Kernel

    Note over Host, FEP: Power-on / Cold Boot
    Host->>FEP: Assert Reset, set PC = 0o777400100
    Host->>Host: Write EmbCommArea (0o001011000) & BootROM Area (0o777400000)
    Host->>Host: Set guest_status = InitializingGuestStatus (1)
    Host->>FEP: Release Reset / Start Clock

    Note over FEP: Execution begins in Device-PROM
    FEP->>Host: Write reset_request = AreYouThereResetRequest (-4)
    Host->>FEP: Acknowledge: reset_request = NoResetRequest (0)

    opt If loading kernel via chunk feeder
        FEP->>Host: Write reset_request = DevicePROMResetRequest (-2)
        Host->>Host: Copy 8192 words to fep_buffer_start (0o001030000)
        Host->>FEP: Acknowledge: reset_request = NoResetRequest (0)
    end

    Note over FEP: IFEP Kernel initializes object tables & drivers
    FEP->>Host: Write reset_request = FEPResetRequest (-1)
    Note over Host: Handle FEPResetRequest
    Host->>Host: ResetColdLoadChannel(ch) (flush keyboard, reset blinker)
    Host->>Host: ResetSCSIChannel, ResetDiskChannel, ResetHostFileChannel
    Host->>Host: Set guest_status = RunningGuestStatus (5)
    Host->>FEP: Acknowledge: reset_request = NoResetRequest (0)

    Note over FEP, Host: Interactive FEP Prompt Active (FEP> )
```

### 3.2 Detailed Reset Request Specification

```rust
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(i32)]
pub enum ResetRequest {
    ReadNVRAM       = -6, // Read NVRAM into EmbCommAreaPtr->MacIvory_NVRAM_settings.data
    WriteNVRAM      = -5, // Write NVRAM from EmbCommAreaPtr->MacIvory_NVRAM_settings.data
    AreYouThere     = -4, // Guest probes for host presence; host clears to 0
    BootReset       = -3, // Boot ROM restarts; host rewinds kernel feeder offset to 0
    DevicePROMReset = -2, // Request next chunk of Device-PROM into fep_buffer_start
    FEPReset        = -1, // FEP kernel ready; host resets queues & sets RunningGuestStatus
    NoReset         =  0, // Idle state
    LispReset       =  1, // Lisp environment cold boot; full reset of all channels & zones
}
```

### 3.3 State Transition Matrix (`GuestStatus`)

```rust
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(i32)]
pub enum GuestStatus {
    Nonexistent   = -2, // Board missing
    Broken        = -1, // Fatal initialization failure
    Uninitialized =  0, // Communication area clear; guest halted
    Initializing  =  1, // Running in BootROM or Device-PROM
    Initialized   =  2, // IFEP kernel running; Hello command pending
    Started       =  3, // IFEP kernel running; Hello command completed
    Crashed       =  4, // IFEP running; Lisp crashed
    Running       =  5, // Actively executing FEP prompt or Lisp world
}
```

---

## 4. Virtual Device Channel Linked List & Queue Formats

### 4.1 Channel List Threading

The channel linked list starts at `EmbCommArea.channel_table` (offset 21) and traverses the `next` pointer (offset 2) of each channel:

```text
EmbCommArea.channel_table (0o001011000 + 21)
  │
  ▼
[ColdLoadChannel] (0o001012000, Type 6, Unit 0)
  │ next = to_emb_ptr(0o001013000)
  ▼
[EmbConsoleChannel] (0o001013000, Type 2, Unit 0)
  │ next = to_emb_ptr(0o001014000)
  ▼
[DiskChannel] (0o001014000, Type 1, Unit 0)
  │ next = to_emb_ptr(0o001016000)
  ▼
[HostFileChannel] (0o001016000, Type 7, Unit 0)
  │ next = to_emb_ptr(0o001020000)
  ▼
[NetworkChannel] (0o001020000, Type 3, Unit 0)
  │ next = to_emb_ptr(0o001022000)
  ▼
[SCSIChannel] (0o001022000, Type 5, Unit 0)
  │ next = to_emb_ptr(0o001024000)
  ▼
[CommandChannel] (0o001024000, Type 4, Unit 0)
  │ next = NULL_EMB_PTR (0xFFFF_FFFF)
  ▼
(End of list)
```

### 4.2 `EmbQueue` Circular Buffer Layout

Every FIFO queue between guest and host conforms to the `EmbQueue` struct (offsets in 32-bit words):

```text
+-------------------+---------------------------------------------------------+
| Word Offset       | Field Name       | Semantics                            |
+-------------------+---------------------------------------------------------+
| Base + 0          | element_size     | Element size in bytes (4 = 1 word)   |
| Base + 1          | queue_size       | Capacity in elements (e.g. 128, 1024)|
| Base + 2          | put_index        | Index of next slot to write          |
| Base + 3          | take_index       | Index of next slot to read           |
| Base + 4          | signal           | Signal number to raise (-1 if none)  |
| Base + 5 .. End   | first_element[]  | Data element array                   |
+-------------------+---------------------------------------------------------+
```

- **Empty Condition**: `put_index == take_index`
- **Full Condition**: `(put_index + 1) % queue_size == take_index`
- **Index Wrap**: `index = (index + 1) % queue_size`

### 4.3 `ColdLoadChannel` Deep Dive

Structure mapped at `0o001012000`:

```c
typedef struct {
  long type;                 // Offset 0: EmbColdLoadChannelType = 6
  long unit;                 // Offset 1: 0
  EmbPtr next;               // Offset 2: Pointer to ConsoleChannel (0o001013000)
  EmbPtr keyboard_input_queue;// Offset 3: Pointer to keyboard queue
  EmbPtr display_output_queue;// Offset 4: Pointer to display queue
  long display_width;        // Offset 5: Window width in pixels (640)
  long display_height;       // Offset 6: Window height in pixels (384)
  long character_width;      // Offset 7: Character cell width (8)
  long line_height;          // Offset 8: Character cell height (16)
  struct {                   // Offset 9..76: Progress Note struct
    long numerator;
    long denominator;
    long string_total_size;
    long string_length;
    char string[256];
  } progress_note;
} EmbColdLoadChannel;
```

#### Cold-Load Command Word Format:
Every element in `display_output_queue` is a 32-bit word:
$$\text{Command} = (\text{Opcode} \ll 24) \mid (\text{Data} \ \& \ \text{0x00FF\_FFFF})$$

| Opcode (Octal) | Name | Data Bits `<23:0>` Payload | Semantics |
|:---:|:---|:---|:---|
| `0o0000` | `DrawChar` | `Data<7:0>` = ASCII / Lisp character | Draw character at current cursor position and advance cursor |
| `0o0001` | `SetCursorpos` | `Data<11:0>` = X (pixels)<br/>`Data<23:12>` = Y (pixels) | Reposition text cursor: `x = data & 0xFFF; y = (data >> 12) & 0xFFF;` |
| `0o0002` | `ClearRestOfLine` | 0 | Erase from cursor to right window edge |
| `0o0003` | `ClearRestOfWindow`| 0 | Erase from current line to bottom of window |
| `0o0004` | `DisplayLozengedString`| `Data<15:0>` = character count | Next N characters rendered inside lozenge boxes |
| `0o0005` | `LozengedChar` | `Data<7:0>` = character | Single boxed lozenge character (e.g., `[Return]`, `[Abort]`) |
| `0o0012` | `Beep` | 0 | Terminal bell sound (`\x07`) |
| `0o0013` | `Select` | 0 | Console window gained input focus |
| `0o0014` | `Deselect` | 0 | Console window lost input focus |
| `0o0200` | `InputChar` | Keystroke character in `keyboard_input_queue` | Injected character code |
| `0o0201` | `SetSize` | Resized geometry notification | Sent to guest to trigger re-reading of width/height |

---

## 5. Memory Mapping for Device-PROM & IFEP-Kernel

### 5.1 Physical Binary Characteristics

| Image | Header Identification | Word Count | Byte Count | Address Space Mapping |
|:---|:---:|:---:|:---:|:---|
| **`Device-PROM`** | `"IFEP promE"` (Rev E) | 17,120 | 85,602 | `0o777400000` to `0o777441337` |
| **`IFEP-Kernel`** | `"IFEP promH"` (Rev H) | 49,019 | 245,099 | `0o777441340` to `0o777601232` |
| **Combined** | — | 66,139 | 330,701 | Contiguous bus space |

### 5.2 Virtual Boot ROM Addressing Invariant

In both `Device-PROM` and `IFEP-Kernel`:
- Pointers to Boot ROM routines use high bits `0x00F8` or `0x0500`.
- The lower 19 bits (`& 0x7FFFF`) represent the word offset relative to `BOOT_ROM_START` (`0o777400000`).
- The CPU mapping logic in `cpu.rs` resolves these offsets:
  ```rust
  if (raw_addr & 0xFFF8_0000) == 0x00F8_0000 {
      Address::BOOT_ROM_START + (raw_addr & 0x7_FFFF)
  }
  ```
- Because 19 bits allows addressing up to 524,288 words, the entire combined image (66,139 words) is reachable through this mechanism.

### 5.3 Root Cause of Cycle 470 Jump Failure

During trace testing (`cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui`), the CPU halts at cycle 470 and executes zeroes starting from cycle 471:
```text
[CYCLE 00000470] PC=0o0777473610:even [Word: [Jump:55:0xfca69b36], Inst: FULLWORD]
  OP:    CallCompiledOdd target=0o37451515466
[CYCLE 00000471] PC=0o0451515466:odd [Word: [Next:00:0x00000000], Inst: FULLWORD]
  OP:    PushConstant [Next:00:0x00000000]
```

#### Detailed Forensic Analysis:
1. **Instruction Semantics**:
   - Word `0o0777473610` has tag `0o55` (`DataType::CallCompiledOddPrefetch`), CDR `CdrCode::Jump`, and data `0xfca69b36`.
   - In the Ivory architecture (confirmed by `linux-vlm/c-emulator/emulator.c` lines 2831–2847 and `linux-vlm/alpha-emulator/ifunfull.as` lines 54–60):
     `CallCompiled*` instructions are **fullword `StartCall` instructions**. They:
     - Push the current continuation (`ret_pc`) and control register to the stack (opening a new call frame header).
     - Save the target function address into `self.registers.continuation`.
     - **Advance sequentially to the next instruction (`current_pc.address + 1`) to push arguments!**
2. **The Emulator Bug in `cpu.rs`**:
   - `crates/xl1200-emu/src/cpu.rs` lines 255–259, 266–270, and 280–284 currently contain:
     ```rust
     if word.cdr() == CdrCode::Jump {
         self.state.pc = Pc::new(target_addr, Phase::Even);
     } else {
         self.state.pc = Pc::new(current_pc.address + 1, Phase::Even);
     }
     ```
   - Because `word.cdr() == CdrCode::Jump`, `cpu.rs` **prematurely branched** to `target_addr`!
   - In compiled Ivory code, the word immediately following `CallCompiled*` pushes function arguments. Only when `FinishCallN` or `FinishCallTos` is executed does the CPU actually transfer execution to `continuation`!
   - By jumping immediately, `cpu.rs` branched into the middle of literal constant tables, sequentially executed data words as `PushConstant`, and eventually interpreted a float/pointer constant as a call target (`0o37451515466`), jumping into unmapped RAM.

---

## 6. Discrepancy & Gap Inventory

| Component | Authoritative Reference (`embed.h` / `Cold-Load.c`) | Current Emulator Implementation | Severity | Impact |
|:---|:---|:---|:---:|:---|
| **Call Execution (`cpu.rs`)** | `CallCompiled*` and `CallIndirect` open call frame and advance to `PC+1`; never branch on `CdrCode::Jump` | Immediate branch when `word.cdr() == CdrCode::Jump` | **P0 (Blocker)** | Causes CPU to jump into data tables and execute zeroes at cycle 470 |
| **ColdLoad Dimensions (`cold_load.rs`)** | `display_width = 640`, `display_height = 384` (pixels) | `display_width = 80`, `display_height = 24` (cells) | **P1 (High)** | Guest FEP miscalculates screen geometry (thinks screen is 10 cols x 1 row) |
| **ColdLoad Opcode Parsing (`cold_load.rs`)** | `opcode = (word >> 24) & 0xFF`, `data = word & 0xFFFFFF` | `opcode = (word >> 16) & 0xFFFF`, `arg = word & 0xFFFF` | **P1 (High)** | Corrupts all display opcode decoding; characters and cursor positions fail to render |
| **ColdLoad Cursor Decoding (`cold_load.rs`)** | `x = data & 0xFFF; y = (data >> 12) & 0xFFF` (12-bit each) | `x = (arg >> 8) & 0xFF; y = arg & 0xFF` (8-bit) | **P1 (High)** | Breaks cursor positioning for terminals wider than 255 pixels |
| **Reset Request Handling (`life_support/mod.rs`)** | `FEPResetRequest` must call `ResetColdLoadChannel`, resetting keyboard/history queues | Only sets `reset_request = 0` and `guest_status = Running`; does not reset queues | **P2 (Medium)** | Potential stale state across multiple boots or resets |
| **Comm Area Slot 41 (`comm_area.rs`)** | Slot 41 is `signal_interrupt_vector`; console discovered via `channel_table` | Slot 41 defined as `CONSOLE_CHANNEL` | **P2 (Medium)** | Inconsistency with reference `embed.h` layout |
| **BootROM Area Slots 2 & 3 (`mod.rs`)** | Word 2 is `brcStackBase` (`0o000100000`), Word 3 is `brcStackSize` (`0o10000`) | Only words 0 and 1 are written | **P2 (Medium)** | FEP BootROM driver may read uninitialized stack base/size |
| **Architectural Duplication (`macivory.rs`)** | Single unified life-support manager | Separate `macivory.rs` and `life_support/mod.rs` with divergent offsets | **P2 (Medium)** | Dead/unmaintained code causing confusion for developers |

---

## 7. Recommended Implementation Milestones

### Milestone 1: Fix Fullword Call Dispatch & Sequencing (R1/R2 Foundation)
- Remove premature immediate branch on `CdrCode::Jump` in `CallCompiledEven`, `CallCompiledOdd`, and `CallIndirect` in `crates/xl1200-emu/src/cpu.rs`.
- Ensure `CallCompiled*` saves `ret_pc = current_pc.address + 1` to the frame header, sets `self.registers.continuation`, and advances to `PC.address + 1` in `Phase::Even`.
- Verify that `FinishCallN` / `FinishCallTos` correctly branches to the entry point in `continuation`.

### Milestone 2: Correct `ColdLoadChannel` Geometry & Command Parsing (R2/R3)
- In `crates/xl1200-emu/src/life_support/cold_load.rs`:
  - Set `display_width = 640` ($80 \times 8$) and `display_height = 384` ($24 \times 16$).
  - Correct opcode decoding: `let opcode_val = (word_val >> 24) & 0xFF; let data = word_val & 0xFF_FFFF;`.
  - Correct cursor decoding: `let x = (data & 0xFFF) as usize / 8; let y = ((data >> 12) & 0xFFF) as usize / 16;`.
  - Handle `ColdLoadOpcode::SetCursorpos`, `ClearRestOfLine`, `ClearRestOfWindow`, and `DrawChar`.

### Milestone 3: Unify Life-Support Subsystem & Complete Reset Protocol (R2)
- Deprecate or harmonize `crates/xl1200-emu/src/macivory.rs` to eliminate duplicate/divergent structs.
- Populate `BootROM Communications Area` slots 2 and 3 (`brcStackBase` and `brcStackSize`) in `LifeSupportManager::init`.
- Implement `ResetColdLoadChannel` inside `ResetRequest::FEPReset` handling to ensure queue indices are clean.
- Ensure `ResetRequest::BootReset` resets `kernel_chunk_offset` to 0.

### Milestone 4: End-to-End Verification to `FEP> ` Prompt (R2/R3 Acceptance)
- Step emulator with `--macivory -s 1000 -t --no-gui`.
- Verify execution proceeds past reset vector through `Device-PROM` initialization into `IFEP-Kernel`.
- Verify Cold Load stream emits FEP startup banner and interactive `FEP> ` prompt.
- Verify keyboard command injection via `--send-command "Show Status"`.
