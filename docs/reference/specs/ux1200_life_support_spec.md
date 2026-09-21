# Technical Survey: Life Support & Cold Load Console Infrastructure for UX1200 Coprocessor Emulation

**Author:** `teamwork_preview_explorer`  
**Working Directory:** `.agents/survey_ux_emu_life_support`  
**Date:** 2026-09-08  
**Scope:** `crates/xl1200-emu` (`life_support/`, `cpu.rs`, `main.rs`, `tests/e2e_fep_tests.rs`), Sun-UX life-support sources (`genera-original/sun/sun-ux-support/src/`), and UX1200 hardware specifications (`docs/reference/ux1200-hardware-memory-map.md`, `AGENTS.md`).

---

## 1. Executive Summary

This survey analyzes the current life-support and cold load console infrastructure in `crates/xl1200-emu` to determine the exact requirements, architectural differences, and code modifications needed to support authentic **Symbolics UX1200** coprocessor boot and bidirectional Front End Processor (FEP) interaction.

### Key Discoveries
1. **Dynamic PROM Size Gap**: `LifeSupportManager::init` currently hardcodes the Device-PROM size to 17,120 words (`Self::DEVICE_PROM_WORDS`). While this matches MacIvory `Device-PROM` (85,602 bytes / 17,120 words), the authentic Sun-UX `solstice-device.prom` contains **18,464 words** (92,322 bytes). Loading the kernel at the hardcoded 17,120 boundary clobbers the top 1,344 words of `solstice-device.prom` and corrupts the kernel image alignment.
2. **Missing `device_prom_reset_request_count`**: In SunOS life support (`genera-original/sun/sun-ux-support/src/embed.h`, `boot.c`, `ivory_life.c`), `device_prom_reset_request_count` (slot offset 328 in `EmbCommArea`) is the canonical counter incremented on `BootResetRequest` and `DevicePROMResetRequest` transitions. It is currently missing from `comm_area.rs::slot` and `LifeSupportManager::poll`.
3. **Reset Vector Duality in `solstice-device.prom`**: Word 64 (`0o777400100`) of `solstice-device.prom` contains `0x00f88e40`. Word index `0x8e40` (36,416) is exactly `18,464 + 17,952` (the PROM size plus offset 17,952 in `IFEP-Kernel`). Furthermore, `0x8e40` in `IFEP-Kernel` is the start of the UX1200 kernel data table (words 36,416–36,442, immediately preceding the MacIvory table at 36,443).
4. **Cold Load Console Stream Fidelity**: `ColdLoadChannel` (type 6) has an intact command decoder in `cold_load.rs`, but keyboard character translation has discrepancies with `symbolics_characters.h` (e.g. Rubout `0o207` vs `0o177`, Return `0o215` vs newline `0o212`).
5. **CLI Integration**: `main.rs` supports `--macivory` and has `--ux1200`, but currently defaults the ROM path to MacIvory's `Device-PROM`. Setting the default ROM for `--ux1200` to `genera-original/sun/sun-ux-support/ifep/solstice-device.prom` and establishing dynamic PROM base sizing enables clean UX1200 coprocessor boot.

---

## 2. Life-Support Architecture in `crates/xl1200-emu`

### 2.1 Subsystem Layout
The life-support subsystem in `crates/xl1200-emu/src/life_support/` manages shared memory and communication channels between the host and the Ivory guest CPU:

| File | Module / Struct | Architectural Function |
|---|---|---|
| `life_support/mod.rs` | `LifeSupportManager` | Master coordinator. Initializes comm area, channels, kernel RAM mapping; executes single-cycle `poll()`; manages channel reset upon `FEPReset`. |
| `life_support/comm_area.rs` | `slot`, `signal`, `FepCommStatus`, `GuestStatus`, `ResetRequest`, `SystemType` | Memory layouts, constants, and bitfield conversions for `embCommunicationArea` (`0o001011000`) and `FEPCommArea` (`0o001010000`). |
| `life_support/cold_load.rs` | `ColdLoadChannel`, `ColdLoadOpcode` | Implements channel type 6. Manages `keyboard_queue` and `display_queue`, decodes drawing opcodes, updates 80x24 `TerminalState`, and injects keystrokes. |
| `life_support/queue.rs` | `EmbQueue` | Circular FIFO queue primitive (5-word header: `element_size`, `queue_size`, `put_index`, `take_index`, `signal`, plus data elements). |
| `life_support/console.rs` | `ConsoleChannel` | Channel type 1: Host X11 / SunView graphical console and input event routing. |
| `life_support/disk.rs` | `DiskChannel` | Channel type 2: Virtual disk block I/O. |
| `life_support/host_file.rs` | `HostFileChannel` | Channel type 3: Host filesystem bridging (POSIX path translation for UX, HFS for Mac). |
| `life_support/network.rs` | `NetworkChannel` | Channel type 4: Ethernet packet transmission/reception. |
| `life_support/scsi.rs` | `SCSIChannel` | Channel type 5: Host SCSI protocol bridging. |
| `life_support/command.rs` | `CommandChannel` | Channel type 7: Remote procedure call (RPC) channel. |
| `life_support/xephyr.rs` | `XephyrServer` | Spawns nested X11 Xephyr server on `:DISPLAY` for X11 console isolation. |

### 2.2 Channel Table Linked List
In `LifeSupportManager::init`, the channels are linked as a singly linked list in shared memory via word offset 2 in each channel header:
```
CommArea.channel_table (slot 21)
       │
       ▼
ColdLoadChannel (0o001012000, Type 6)
       │ next (offset 2)
       ▼
ConsoleChannel  (0o001013000, Type 1)
       │ next (offset 2)
       ▼
DiskChannel     (0o001014000, Type 2)
       │ next (offset 2)
       ▼
HostFileChannel (0o001016000, Type 3)
       │ next (offset 2)
       ▼
NetworkChannel  (0o001020000, Type 4)
       │ next (offset 2)
       ▼
SCSIChannel     (0o001022000, Type 5)
       │ next (offset 2)
       ▼
CommandChannel  (0o001024000, Type 7)
       │ next (offset 2) = NULL_EMB_PTR (0xFFFF_FFFF)
```

---

## 3. HostPersonality: MacIvory vs UX1200

### 3.1 Personality Definitions
Currently defined in `crates/xl1200-emu/src/life_support/mod.rs`:
```rust
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum HostPersonality {
    /// Apple Macintosh NuBus coprocessor (MacIvory Model 3, 65ns)
    MacIvory,
    /// Sun-3/Sun-4 VME coprocessor board (Solstice / UX1200S)
    UX1200,
}
```

### 3.2 Platform Parameter Comparison

| Dimension | MacIvory | UX1200 / Solstice | Ground Truth Source |
|---|---|---|---|
| **System Type Constant** | `SystemType::MacIvory3` = `0o1014` (524) | `SystemType::UX1200S` = `0o1012` (522) | `embed.h`, `comm_area.rs` |
| **Alternative System Types** | `MacIvory1` = `0o1005`, `MacIvory2` = `0o1006` | `UX400S` = `0o1007`, `UX400G` = `0o1003`, `UX1200G` = `0o1013` | `sysdef.lisp`, `embed.h` |
| **Filesystem Path Style** | `PathStyle::MacHFS` (`:dir:file`) | `PathStyle::UnixPosix` (`/dir/file`) | `host_file.rs` |
| **Host Operating System** | MacOS 7.1.0 (`0x0710_0000`) | SunOS 4.1.3 (`0x0401_0300`) | `initialize_comm_area()` |
| **Virtual Ethernet MAC OUI** | `08:00:07` (Apple Computer) | `08:00:20` (Sun Microsystems) | `NetworkChannel::init()` |
| **Firmware Device PROM** | `docs/reference/macivory/fep/Device-PROM` | `genera-original/sun/sun-ux-support/ifep/solstice-device.prom` | Distribution assets |
| **Device PROM Size** | 17,120 words (`0o41340`, 85,602 bytes) | 18,464 words (`0o44040`, 92,322 bytes) | Binary container analysis |
| **Kernel RAM Mapping Base** | `0o777441340` (`BOOT_ROM_START + 17,120`) | `0o777444040` (`BOOT_ROM_START + 18,464`) | `BOOT_ROM_START + prom_words` |
| **Kernel End Address** | `0o777601132` (49,019 words) | `0o777603632` (49,019 words) | `kernel_base + 49,019 - 1` |
| **Reset Vector in PROM (Word 64)** | `0x00f8d13b` (Target: `0xd13b` = 53,563) | `0x00f88e40` (Target: `0x8e40` = 36,416) | Word 64 inspection |
| **Host Interrupt Mechanism** | NuBus pseudo-interrupt / polled | VME IRQ line via Merlin-II register `#x0A00000C` & SIV (Slot 41) | `docs/reference/ux1200-hardware-memory-map.md` |

### 3.3 Dynamic PROM Base Remediation
In `LifeSupportManager::init` (`crates/xl1200-emu/src/life_support/mod.rs`, lines 182–188):
```rust
// CURRENT DEFECT:
let rom_base = if bus.rom.word_count() == Self::DEVICE_PROM_WORDS as usize || personality == HostPersonality::MacIvory {
    Self::DEVICE_PROM_WORDS
} else if bus.rom.word_count() > 0 && bus.rom.word_count() < Self::DEVICE_PROM_WORDS as usize {
    bus.rom.word_count() as u32
} else {
    Self::DEVICE_PROM_WORDS // <-- For solstice (18,464 words), falls into here!
};
```
**Fix:**
```rust
let rom_base = if bus.rom.word_count() > 0 {
    bus.rom.word_count() as u32
} else {
    match personality {
        HostPersonality::MacIvory => 17120,
        HostPersonality::UX1200 => 18464,
    }
};
```

---

## 4. `embCommunicationArea` Structure & Signal Management

### 4.1 Master Shared Memory Address
Located at physical octal address **`0o001011000`** (`EMB_COMM_AREA_ADDRESS`). Zeroed to 512 words on initialization.

### 4.2 Comprehensive Slot Allocation Map

| Slot Index | Hex Offset | Constant in `comm_area.rs` | C Field in Sun-UX `embed.h` | Description |
|---|---|---|---|---|
| 0 | `0x00` | `slot::IDENTIFIER` | `identifier` | Magic `'DBME'` (`0x454D4244`, reads `'EMBD'`). |
| 1 | `0x01` | `slot::VERSION` | `version` | Comm area architecture version (1). |
| 2 | `0x02` | `slot::SYSTEM_TYPE` | `system_type` | `0o1012` (`UX1200S`) or `0o1014` (`MacIvory3`). |
| 3 | `0x03` | `slot::NUMBER_OF_SLOTS` | `number_of_slots` | Size of shared header in words (64). |
| 4 | `0x04` | `slot::COMM_MEMORY_SIZE` | `comm_memory_size` | Total comm area window size (65,536 words = 64 KW). |
| 5 | `0x05` | `slot::LIFE_SUPPORT_VERSION` | `life_support_version` | Host daemon protocol version (1). |
| 6 | `0x06` | `slot::SUPPORT_LIBRARY_VERSION` | `support_library_version` | Support library version (1). |
| 7–10 | `0x07–0x0A`| `GUEST/FEP_VERSIONS` | `guest/fep_versions` | Version negotiation slots. |
| 11–14 | `0x0B–0x0E`| `GUEST/HOST_BUFFERS` | `guest/host_buffers` | Data buffer pointers and sizes. |
| 15 | `0x0F` | `slot::FEP_BUFFER_START` | `fep_buffer_start` | Pointer to FEP chunk buffer (`0o001030000`). |
| 16 | `0x10` | `slot::FEP_BUFFER_SIZE` | `fep_buffer_size` | Size of FEP buffer (8,192 words = 32 KiB). |
| 17 | `0x11` | `slot::GUEST_TO_HOST_SIGNALS` | `guest_to_host_signals` | Bitmask of pending signals from guest to host. |
| 18 | `0x12` | `slot::LIVE_GUEST_TO_HOST_SIGNALS` | `live_guest_to_host_signals` | Bitmask of enabled guest-to-host signals. |
| 19 | `0x13` | `slot::HOST_TO_GUEST_SIGNALS` | `host_to_guest_signals` | Bitmask of pending signals from host to guest. |
| 20 | `0x14` | `slot::LIVE_HOST_TO_GUEST_SIGNALS` | `live_host_to_guest_signals` | Bitmask of enabled host-to-guest signals. |
| 21 | `0x15` | `slot::CHANNEL_TABLE` | `channel_table` | Pointer to head of channel linked list (`ColdLoadChannel`). |
| 22 | `0x16` | `slot::BOOT_DISK_CHANNEL` | `boot_disk_channel` | Pointer to boot disk channel (`DiskChannel`). |
| 23 | `0x17` | `slot::COLD_LOAD_CHANNEL` | `cold_load_channel` | Pointer to cold load console channel (`ColdLoadChannel`). |
| 24 | `0x18` | `slot::COMMAND_CHANNEL` | `command_channel` | Pointer to master RPC channel (`CommandChannel`). |
| 25–28 | `0x19–0x1C`| `MEMORY_MAPS` | `main/bad_memory_map` | Host physical memory descriptors. |
| 29 | `0x1D` | `slot::CLOCK_SIGNAL` | `clock_signal` | Signal number for clock interrupt simulation (`0xFFFF_FFFF`). |
| 30 | `0x1E` | `slot::CLOCK_INTERVAL` | `clock_interval` | Clock tick interval in microseconds (16,667 µs = 60 Hz). |
| 31 | `0x1F` | `slot::RUN_LIGHTS` | `run_lights` | 32-bit run lights bitmask mirrored to console. |
| 32 | `0x20` | `slot::RESET_REQUEST` | `reset_request` | Reset request code set by guest, acknowledged by host. |
| 33–35 | `0x21–0x23`| `BOARD_INFO` | `board_serial/versions` | Hardware revision levels (Serial: 42001, Major: 3, Minor: 0). |
| 36–37 | `0x24–0x25`| `SPY_COMMAND/STATUS` | `spy_command/status` | Hardware in-circuit emulator debugging registers. |
| 38 | `0x26` | `slot::STOP_REQUEST` | `stop_request` | Host-commanded stop request. |
| 39 | `0x27` | `slot::FEP_STATUS` | `fepstat` | Bitfield: status (7:0), cursor (8), busy (9), error (10), lisp (11). |
| 40 | `0x28` | `slot::RESTART_APPLICATIONS` | `restart_applications` | Flag requesting host application restart. |
| 41 | `0x29` | `slot::SIGNAL_INTERRUPT_VECTOR` | `siv` | Solstice VME interrupt level and vector. |
| 42 | `0x2A` | `slot::BASE_REGISTER` | `base_register` | Base register configuration. |
| 43 | `0x2B` | `slot::HOST_OS_VERSION` | `host_os_version` | Host OS version (`0x0401_0300` for SunOS 4.1.3). |
| 44 | `0x2C` | `slot::BOOT_VERSION` | `boot_version` | Version of host loader program. |
| 45 | `0x2D` | `slot::PAD0` | `pad0` | Alignment delimiter for shared area (64 words). |
| 56 | `0x38` | `slot::GUEST_STATUS` | `guest_status` | Guest lifecycle state (`Initializing` = 1, `Running` = 5). |
| 317 | `0x13D` | `slot::RESET_REQUEST_COUNT` | `reset_request_count` | Counter of Lisp-requested resets. |
| 328 | `0x148` | `slot::DEVICE_PROM_RESET_REQUEST_COUNT` | `device_prom_reset_request_count` | **Count of Boot and DevicePROM resets** (used by `boot.c` & `test.c`). |

### 4.3 FEP Status Bitfield (`slot::FEP_STATUS`, Word 39)
Encapsulated by `FepCommStatus` in `crates/xl1200-emu/src/life_support/comm_area.rs`:
```
Bits 31:12  Bits 11      Bit 10    Bit 9     Bit 8      Bits 7:0
┌──────────┬────────────┬─────────┬─────────┬──────────┬────────────────┐
│ Reserved │ lisp_loaded│ error   │ busy    │ cursor   │ fep_status     │
│ (zero)   │ (1 = yes)  │ (1 = err│(1 = busy│(blink tog│(-1=Halt,0=Run) │
└──────────┴────────────┴─────────┴─────────┴──────────┴────────────────┘
```
- **`fep_status`** (`bits 7:0`): Initialized to `Halted` (`-1` = `0xFF`). Transitions to `Running` (`0`) upon `ResetRequest::FEPReset`.
- **`cursor`** (`bit 8`): Toggled periodically by FEP to blink the console cursor.
- **`busy`** (`bit 9`): Set to 1 while FEP is evaluating a command; cleared to 0 when returning to the `FEP> ` prompt. Keystrokes must only be injected when `!busy`.
- **`error`** (`bit 10`): Set to 1 if a FEP command errors out.
- **`lisp_is_loaded`** (`bit 11`): Set to 1 when Genera world is loaded.

### 4.4 Reset Request State Machine & `device_prom_reset_request_count`
The reset request handshake in `LifeSupportManager::poll` governs cold boot:
1. **`ResetRequest::BootReset` (`-3`)**:
   - Guest requests firmware rewind.
   - Host rewinds `kernel_chunk_offset = 0`.
   - Host increments `device_prom_reset_request_count` at slot 328.
   - Host acknowledges by writing `ResetRequest::NoReset` (`0`).
2. **`ResetRequest::DevicePROMReset` (`-2`)**:
   - Guest requests next chunk of firmware into `FEP_BUFFER_ADDR` (`0o001030000`).
   - Host copies up to `FEP_BUFFER_WORDS` (8,192 words) from `kernel_rom_words` into shared RAM buffer.
   - Host increments `kernel_chunk_offset += chunk_size`.
   - Host increments `device_prom_reset_request_count` at slot 328.
   - Host acknowledges by writing `ResetRequest::NoReset` (`0`).
3. **`ResetRequest::FEPReset` (`-1`)**:
   - Firmware initialization complete; FEP operating kernel takes control.
   - Host writes `ResetRequest::NoReset` (`0`).
   - Host updates `fep_status` to `Running` (`0`) and `guest_status` to `Running` (`5`).
   - Host flushes all circular queues (`cold_load`, `disk`, `network`, `console`, `scsi`, `host_file`, `command`).

### 4.5 Signal Synchronization
- **`ColdLoadInputSignal` (`0x0000_0001`, Bit 0)**:
  - Asserted by host in `HOST_TO_GUEST_SIGNALS` (slot 19) when characters are deposited into `keyboard_input_queue`.
  - Guest inspects this via `%coprocessor-read 0o1210` (`ConsoleInputAvailableP`) or is awakened from `%coprocessor-read 0o1211` (`WaitForEvent`).
- **`ColdLoadOutputSignal` (`0x0000_0002`, Bit 1)**:
  - Asserted by guest in `GUEST_TO_HOST_SIGNALS` (slot 17) via `%coprocessor-write 0o1010` after placing drawing commands in `display_output_queue`.
  - Host clears `GUEST_TO_HOST_SIGNALS` and triggers `cold_load.poll()`.

---

## 5. Cold Load Console Channel & Drawing Stream

### 5.1 Channel Memory Structure
Initialized at `0o001012000`:
- Offset 0: `EMB_COLD_LOAD_CHANNEL_TYPE` (`6`).
- Offset 1: `unit` (`0`).
- Offset 2: `next` channel pointer (`0o001013000`, `ConsoleChannel`).
- Offset 3: `keyboard_input_queue` pointer (`0o001012120`, base + 80).
- Offset 4: `display_output_queue` pointer (`0o001012310`, base + 200).
- Offset 5: `display_width` = 80 columns.
- Offset 6: `display_height` = 24 rows.
- Offset 7: `character_width` = 8 pixels.
- Offset 8: `line_height` = 16 pixels.

### 5.2 Drawing Command Stream (`display_output_queue`)
Queued by guest FEP as 32-bit words. Decoded by `ColdLoadChannel::process_display_word`:
```
Bits 31:24      Bits 23:12      Bits 11:0
┌──────────────┬───────────────┬──────────────┐
│ Opcode       │ Argument Y    │ Argument X   │
│ (8 bits)     │ (12 bits)     │ (12 bits)    │
└──────────────┴───────────────┴──────────────┘
```

| Opcode | Octal Value | C Macro (`symbolics_characters.h`) | Action in `ColdLoadChannel` |
|---|---|---|---|
| `DrawChar` | `0o0000` (0) | `clsoDrawChar` | Draws character `arg & 0xFF` at `(cursor_x, cursor_y)`, advances cursor, wraps at column 80. |
| `SetCursorpos` | `0o0001` (1) | `clsoSetCursorpos` | Sets cursor: `x = (arg & 0xFFF) / 8`, `y = ((arg >> 12) & 0xFFF) / 16`. |
| `ClearRestOfLine` | `0o0002` (2) | `clsoClearRestOfLine` | Clears cells from `cursor_x` to column 79. Emits ANSI `\x1b[K`. |
| `ClearRestOfWindow` | `0o0003` (3) | `clsoClearRestOfWindow` | Clears from `(cursor_x, cursor_y)` to bottom-right cell. Emits ANSI `\x1b[J`. |
| `DisplayLozengedString` | `0o0004` (4) | `clsoDisplayLozengedString`| Renders lozenged string box. |
| `LozengedChar` | `0o0005` (5) | `clsoLozengedChar` | Draws lozenged glyph (e.g. `[Return]`). Emits `[{ch}]`. |
| `Beep` | `0o0012` (10) | `clsoBeep` | Triggers terminal bell (`\x07`). |
| `Select` | `0o0013` (11) | `clsoSelect` | Window focus acquisition. |
| `Deselect` | `0o0014` (12) | `clsoDeselect` | Window focus loss / iconify. |

### 5.3 Keyboard Input Stream (`keyboard_input_queue`)
- Ring buffer of 32 words located at `base + 80`.
- Injected by host as:
  ```rust
  let command = (ColdLoadOpcode::InputChar.to_u32() << 24) | (lispm_char & 0xFF_FFFF);
  ```
- **Character Encoding Truth Table (`symbolics_characters.h` vs `cold_load.rs`)**:

| Key | Unix ASCII | Symbolics Character | Hex / Octal | Notes |
|---|---|---|---|---|
| **Return** | `'\r'` (13, `0o15`) | `SK_Return` | `0o215` (141) | Command line submit in FEP. |
| **Line / Newline** | `'\n'` (10, `0o12`) | `SK_Line` | `0o212` (138) | In `autoboot.c`, Unix `'\n'` is translated to `0215` (`SK_Return`). |
| **Backspace** | `'\x08'` (8, `0o10`) | `SK_Backspace` | `0o210` (136) | Destructive backspace. |
| **Tab** | `'\t'` (9, `0o11`) | `SK_Tab` | `0o211` (137) | Completion trigger in FEP. |
| **Page / Form Feed**| `'\x0c'` (12, `0o14`) | `SK_Page` | `0o214` (140) | Page clear. |
| **Rubout / Delete** | `'\x7f'` (127, `0o177`)| `SK_Rubout` | `0o207` (135) | `symbolics_characters.h` maps `0177` to `0207`. |
| **Abort / Escape** | `'\x1b'` (27, `0o33`) | `SK_Abort` | `0o221` (145) / `0o237` | Interrupts current command. |
| **Help** | `?` | `SK_Help` | `0o206` (134) or ASCII `'?'` | FEP help command. |

---

## 6. CLI Flag Architecture & Execution Modes

### 6.1 Current Main CLI Structure
In `crates/xl1200-emu/src/main.rs`:
```rust
struct Args {
    #[arg(short = 'm', long, default_value = "xl1200")]
    machine: String,
    #[arg(long)]
    macivory: bool,
    #[arg(long)]
    ux1200: bool,
    #[arg(short, long)]
    rom: Option<PathBuf>,
    #[arg(long)]
    kernel: Option<PathBuf>,
    #[arg(short, long)]
    disk: Option<PathBuf>,
    #[arg(long)]
    hostfs: Option<PathBuf>,
    #[arg(long)]
    gui: bool,
    #[arg(long)]
    no_gui: bool,
    #[arg(long)]
    xephyr: Option<Option<String>>,
    #[arg(long)]
    x11_display: Option<u32>,
    #[arg(short = 's', long)]
    steps: Option<usize>,
    #[arg(long)]
    max_cycles: Option<u64>,
    #[arg(short = 't', long)]
    trace: Option<usize>,
    #[arg(long)]
    send_command: Option<String>,
    #[arg(short = 'i', long)]
    interactive: bool,
}
```

### 6.2 Proposed CLI Extensions for UX1200 Support

1. **Automatic UX1200 ROM Path Selection**:
   ```rust
   let default_rom_str = if is_ux1200 {
       "genera-original/sun/sun-ux-support/ifep/solstice-device.prom"
   } else if is_macivory {
       "docs/reference/macivory/fep/Device-PROM"
   } else {
       "ivory-fep-roms/fep330/rom.dump"
   };
   ```
2. **Dynamic PROM Base Calculation in `main.rs` and `life_support`**:
   Ensure `rom_base` is `rom.word_count() as u32` (18,464 words for `solstice-device.prom`, 17,120 for `Device-PROM`).
3. **FEP Autoboot Scripting Flag (`--autoboot <FILE>`)**:
   Add `--autoboot <SCRIPT_PATH>` to read a sequence of FEP commands from a file (modeled on `autoboot.c`), injecting each line into `keyboard_input_queue` only after `!fep_busy` and `has_prompt("FEP> ")`.
4. **Interactive Terminal Streaming (`--terminal-stream` / PTY)**:
   In `--no-gui` mode, hook standard input directly into `cold_load.inject_keystroke()` in raw non-blocking mode, enabling live interactive session in the user's terminal without SDL3.
5. **Diagnostic Mode Flag (`--diagnostic` / `test-ivory`)**:
   Add `--diagnostic` to run automated memory, register, and life-support handshake self-tests matching SunOS `test.c`.

---

## 7. Phased Implementation Strategy for UX1200

### Phase 1: Diagnostic & Status Probing Harness (modeled on SunOS `test.c` / `test-ivory`)
- **Scope**:
  - Test communication area initialization under `HostPersonality::UX1200`: `identifier == 'EMBD'`, `version == 1`, `system_type == UX1200S` (`0o1012`), `host_os_version == 0x0401_0300`.
  - Validate slot 328 `device_prom_reset_request_count` transitions:
    - Step 1: Simulate `BootResetRequest` (`-3`) -> host acknowledges with 0 and increments counter from 0 to 1.
    - Step 2: Simulate `DevicePROMResetRequest` (`-2`) -> host loads chunk into `FEP_BUFFER_ADDR`, increments counter from 1 to 2.
    - Step 3: Simulate `FEPResetRequest` (`-1`) -> host sets `fep_status` to `Running` (0), `guest_status` to `Running` (5), and resets all channels.
  - Test memory contention and signal asserting/clearing (`ColdLoadInputSignal`, `ColdLoadOutputSignal`).

### Phase 2: Autoboot Cold Load Command Execution (modeled on `autoboot.c` / `cold_x.c`)
- **Scope**:
  - Load authentic `solstice-device.prom` (18,464 words) and `IFEP-Kernel` (49,019 words) without size truncation.
  - Step CPU from reset vector through PROM initialization.
  - Capture drawing opcodes (`clsoDrawChar`, `clsoSetCursorpos`, `clsoClearRestOfLine`, `clsoClearRestOfWindow`, `clsoLozengedChar`).
  - Verify terminal grid contains startup text and interactive prompt `FEP> `.
  - Inject commands (`Show Status`, `Hello`, `Help`) via `clsoInputChar` respecting `!fep_busy` and `!fep_error`.
  - Assert expected output in terminal buffer and clean return to `FEP> `.

### Phase 3: Interactive Terminal Streaming (PTY / `--no-gui`)
- **Scope**:
  - Implement raw terminal stdin poller in `main.rs`.
  - Convert terminal input keys to Symbolics character codes (`ASCIItoLispM`).
  - Output ANSI escape sequences and characters live to stdout.
  - Verify zero regressions against MacIvory, XL1200, and instruction unit tests.

---

## 8. Anti-Cheating & Ground-Truth Verification

In strict accordance with `AGENTS.md`:
- No synthetic guest instruction injection. All execution tests must load and run authentic binaries (`solstice-device.prom`, `IFEP-Kernel`).
- No fake string emitters: Prompt detection must inspect actual characters emitted by guest CPU drawing opcodes on `ColdLoadChannel.display_queue`.
- True cycle counts, PC progression, stack pointer (`SP`), frame pointer (`FP`), and linear pointer (`LP`) must be honestly asserted.

---

## 9. Next Steps & Recommended Actions for Implementer

1. **`comm_area.rs`**:
   - Add `slot::DEVICE_PROM_RESET_REQUEST_COUNT: u32 = 328;` and `slot::RESET_REQUEST_COUNT: u32 = 317;`.
   - Update `LifeSupportManager::poll` to increment `DEVICE_PROM_RESET_REQUEST_COUNT` on `BootReset` and `DevicePROMReset`.
2. **`life_support/mod.rs`**:
   - Make `rom_base` dynamic: `bus.rom.word_count() as u32` rather than hardcoded 17,120.
   - Adjust `KERNEL_RAM_START` / `KERNEL_RAM_END` calculations to accommodate variable PROM sizes.
3. **`main.rs`**:
   - Update default ROM path for `--ux1200` to `genera-original/sun/sun-ux-support/ifep/solstice-device.prom`.
   - Add autoboot / diagnostic flags and wire terminal streaming.
4. **`tests/`**:
   - Implement Phase 1 diagnostic test suite in `tests/ux1200_diagnostic_tests.rs`.
   - Implement Phase 2 autoboot integration tests in `tests/ux1200_fep_tests.rs`.
