# Milestone 2 Investigation Report: Coprocessor Control Registers & Signal Synchronization

## Executive Summary
This report presents an architectural investigation of **Milestone 2: Coprocessor Control Registers & Signal Synchronization** for the Symbolics Ivory CPU emulator (`xl1200-emu`). It synthesizes findings from:
1. Canonical OpenGenera 2.0 system sources (`og2/combined-release/sys.sct/i-sys/opdef.lisp`, `interrupts.lisp`, `sysdf1.lisp`, `macro.lisp`, `i-storage-defs.lisp`).
2. MacIvory C substrate sources (`docs/reference/macivory/substrate/embed.h`, `embed.c`, `Ivory.h`, `macivory-life.c`, `Cold-Load.c`).
3. OpenGenera VLM emulator substrate (`linux-vlm/emulator/externals.c`, `interfac.c`, `life-support/signals.c`).
4. The current Rust codebase (`crates/xl1200-emu/src/cpu.rs`, `crates/xl1200-emu/src/life_support/`, `crates/xl1200-emu/src/macivory.rs`, `crates/ivory-core/src/instruction.rs`).

---

## 1. Coprocessor Instruction Opcodes & Operands

### 1.1 Opcode Disambiguation: `0o156` / `0o157` vs `0o170` / `0o171`
The prompt referenced `%coprocessor-read` (0o170) and `%coprocessor-write` (0o171). Investigation across the primary sources reveals a critical opcode distinction:
- **Canonical Architecture Definition** (`og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~` lines 374–375, `Base: 8`):
  ```lisp
  (defopcode %coprocessor-read 156 (1 1 (10-bit-immediate)))
  (defopcode %coprocessor-write 157 (2 0 (10-bit-immediate)) :clobbers-tos)
  ```
- **VLM C Emulator** (`linux-vlm/emulator/ivory.h` lines 299–300):
  ```c
  OpcodeCoprocessorRead = 0156,
  OpcodeCoprocessorWrite = 0157,
  ```
- **Rust Core Definition** (`crates/ivory-core/src/instruction.rs` lines 138–145):
  ```rust
  pub const COPROCESSOR_READ: u8 = 0o0156;
  pub const COPROCESSOR_WRITE: u8 = 0o0157;
  pub const LDB: u8 = 0o0170;
  pub const CHAR_LDB: u8 = 0o0171;
  ```
- **Conclusion**: `0o170` and `0o171` are `LDB` and `CHAR_LDB`. The architectural opcodes for `%coprocessor-read` and `%coprocessor-write` are strictly **`0o156`** and **`0o157`**. `crates/xl1200-emu/src/cpu.rs` (lines 1046, 1060) already dispatches on `op::COPROCESSOR_READ` (`0o156`) and `op::COPROCESSOR_WRITE` (`0o157`).

### 1.2 Operand Decoding & Stack Contracts
Ivory instructions are packed into 18-bit halfwords:
- Bits `<17:10>`: 8-bit opcode (`COPROCESSOR_READ = 0o156`, `COPROCESSOR_WRITE = 0o157`).
- Bits `<9:0>`: 10-bit operand field. For immediate-mode coprocessor instructions (`10-bit-immediate`), bits `<9:0>` specify the **10-bit coprocessor register number** (`inst.operand_10` or `inst.raw & 0x3FF`).

#### `%coprocessor-read` (opcode `0o156`):
- **Stack Contract**: `(1 1 (10-bit-immediate))` -> Takes no arguments from TOS.
- **Operation**: Reads the value of coprocessor register `reg_num = inst.raw & 0x3FF`.
- **Result**: Pushes 1 word to the stack (`self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, val))` or appropriate tag).

#### `%coprocessor-write` (opcode `0o157`):
- **Stack Contract**: `(2 0 (10-bit-immediate)) :clobbers-tos` -> Takes 1 argument popped from TOS (`let val = self.pop_stack(bus);`).
- **Operation**: Writes `val` into the coprocessor register designated by `reg_num = inst.raw & 0x3FF`.
- **Result**: Returns no value on stack (pops TOS).

### 1.3 Complete Inventory of Coprocessor Registers

Two distinct layers of coprocessor registers exist in the architecture:

#### A. MacIvory Hardware Registers (Revision 1, 2, 3)
In `og2/combined-release/sys.sct/sys2/macro.lisp.~126~` (lines 1746–1753), MacIvory hardware register access is macro-expanded:
```lisp
#+IMACH
(DEFMACRO WRITE-MACIVORY-REGISTER (REGISTER VALUE)
  `(SYS:SYSTEM-CASE
     (MacIvory-1&2
       (%COPROCESSOR-WRITE ,VALUE ,(+ #O1000 REGISTER)))
     (MacIvory-3
       (%MEMORY-WRITE ,(%MAKE-PHYSICAL-ADDRESS (%LOGDPB 2 (BYTE 2 30.) REGISTER)) ,VALUE))
     (OTHERWISE NIL)))
```
When running in coprocessor mode, register numbers are biased by `0o1000`:

| Register No. (Octal) | MacIvory Index | Name in `Ivory.h` | Semantic Purpose |
|:---:|:---:|:---|:---|
| `0o1000` | 0 | `micrAssertReset` | Reset assertion / cache disable (`write-MacIvory-register 0 0`) |
| `0o1001` | 1 | `micrLPSequenceBreak` | Low-priority sequence break / cache enable |
| `0o1002` | 2 | `micrHPSequenceBreak` | High-priority sequence break (NuBus offset `0xF0000008`) |
| `0o1003` | 3 | `micrResetInterrupt` | Clear interrupt condition |
| `0o1004` | 4 | `micrControl` | Control register (board enable, boot, test mode) |
| `0o1005` | 5 | `micrBaseRegister` | NuBus base register |
| `0o1006` | 6 | `micrData` | Re-enable memory writes |
| `0o1007` | 7 | `micrECCorTag` | Disable memory writes / write buffer purge |
| `0o1010` | 8 | `micrDiagnosticAddress` | **Host Interrupt Request**: In `interrupts.lisp` line 711, `(write-MacIvory-register 8 0)` signals host life-support! |
| `0o1011` | 9 | `micrRequestAddress` | Memory request address latch |
| `0o1012` | 10 (`#xA`) | `micrCacheFlush` | Assert cache flush |
| `0o1013` | 11 (`#xB`) | `micrClearCacheFlush` | Clear cache flush |
| `0o1014`–`0o1017` | 12–15 | Shuffling Registers | `%FIXNUM-`, `%BYTE-`, `%NIBBLE-`, `%BIT-SHUFFLING-MODE` |

#### B. Extended Coprocessor Registers (Revision 5 / VLM / Solstice)
Defined in `og2/combined-release/sys.sct/i-sys/sysdf1.lisp.~156~` lines 646–665 and `linux-vlm/emulator/externals.c` lines 34–158:

| Register No. (Octal) | Decimal | Constant Name | Read Behavior | Write Behavior |
|:---:|:---:|:---|:---|:---|
| `0o1002` | 514 | `%COPROCESSOR-REGISTER-MICROSECOND-CLOCK` | Returns 32-bit microsecond counter | No-op / ignored |
| `0o1010` | 520 | `%COPROCESSOR-REGISTER-HOST-INTERRUPT` | Invalid (-1) | **Dispatches host life-support interrupt** |
| `0o1200` | 640 | `%COPROCESSOR-REGISTER-STACK-SWITCH` | Invalid (-1) | Stack cache switch and frame reset |
| `0o1201` | 641 | `%COPROCESSOR-REGISTER-FLUSH-STACK-CACHE` | Invalid (-1) | Flushes stack cache frames to memory |
| `0o1202` | 642 | `%COPROCESSOR-REGISTER-FLUSH-ID-CACHES` | Invalid (-1) | Flushes instruction and data caches |
| `0o1203` | 643 | `%COPROCESSOR-REGISTER-CALENDAR-CLOCK` | Returns bit-packed calendar clock | Read-only |
| `0o1204` | 644 | `%COPROCESSOR-REGISTER-FLUSH-CACHES-FOR-VMA` | Invalid (-1) | Flushes cache entry for given VMA |
| `0o1205` | 645 | `%COPROCESSOR-REGISTER-FLIP-TO-STACK` | Invalid (-1) | Switch to FEP stack cache |
| `0o1206` | 646 | `%COPROCESSOR-REGISTER-UNWIND-STACK-FOR-RESTART-OR-APPLY` | Invalid (-1) | Frame unwinding helper |
| `0o1207` | 647 | `%COPROCESSOR-REGISTER-SAVE-WORLD` | Invalid (-1) | Trigger world image serialization |
| `0o1210` | 648 | `%COPROCESSOR-REGISTER-CONSOLE-INPUT-AVAILABLE-P` | Returns `T` if console/keyboard input ready, `NIL` otherwise | Read-only |
| `0o1211` | 649 | `%COPROCESSOR-REGISTER-WAIT-FOR-EVENT` | Unblocks on event, returns `T` | Sets interval timer or event wait duration |
| `0o1212` | 650 | `%COPROCESSOR-REGISTER-FLUSH-HIDDEN-ARRAY-REGISTERS` | Invalid (-1) | Clears hidden array pointer registers |
| `0o1213` | 651 | `%COPROCESSOR-REGISTER-CONSOLE-IO` | Invalid (-1) | Synchronous console buffer I/O |
| `0o1214` | 652 | `%COPROCESSOR-REGISTER-ATTACH-DISK-CHANNEL` | Invalid (-1) | Dynamically attaches virtual disk channel |
| `0o1215` | 653 | `%COPROCESSOR-REGISTER-GROW-DISK-PARTITION` | Invalid (-1) | Extends disk partition geometry |
| `0o1216` | 654 | `%COPROCESSOR-REGISTER-DETACH-DISK-CHANNEL` | Invalid (-1) | Detaches virtual disk channel |

---

## 2. Signal Bitmask Handshake

### 2.1 Communication Area Slot Offsets: Resolving the 17/19 vs 20/21 Discrepancy
The prompt specified:
> `guest_to_host_signals (slot 0x14 / 20) and host_to_guest_signals (slot 0x15 / 21) in embCommunicationArea (0o001011000)`

Investigation of the C headers and codebase confirms an important index mapping discrepancy:
1. **Authoritative C Definition** (`docs/reference/macivory/substrate/embed.h` lines 98–130 and `linux-vlm/life-support/embed.h` lines 45–100):
   ```c
   /* Overall Information (5 words) */
   long identifier;               // Word 0 (0x00)
   long version;                  // Word 1 (0x01)
   long system_type;              // Word 2 (0x02)
   long number_of_slots;          // Word 3 (0x03)
   long comm_memory_size;         // Word 4 (0x04)

   /* Version Numbers (6 words) */
   long life_support_version;     // Word 5 (0x05)
   long support_library_version;  // Word 6 (0x06)
   long guest_major_version;      // Word 7 (0x07)
   long guest_minor_version;      // Word 8 (0x08)
   long fep_major_version;        // Word 9 (0x09)
   long fep_minor_version;        // Word 10 (0x0A)

   /* Memory Allocation (6 words) */
   EmbPtr guest_buffer_start;     // Word 11 (0x0B)
   long guest_buffer_size;        // Word 12 (0x0C)
   EmbPtr host_buffer_start;      // Word 13 (0x0D)
   long host_buffer_size;         // Word 14 (0x0E)
   EmbPtr fep_buffer_start;       // Word 15 (0x0F)
   long fep_buffer_size;          // Word 16 (0x10)

   /* Signals (4 words) */
   SignalMask guest_to_host_signals;      // Word 17 (0x11)
   SignalMask live_guest_to_host_signals; // Word 18 (0x12)
   SignalMask host_to_guest_signals;      // Word 19 (0x13)
   SignalMask live_host_to_guest_signals; // Word 20 (0x14)

   /* Channels */
   EmbPtr channel_table;          // Word 21 (0x15)
   ```
2. **Current Codebase Constants** (`crates/xl1200-emu/src/life_support/comm_area.rs` lines 56–61):
   ```rust
   pub const GUEST_TO_HOST_SIGNALS: u32 = 17;
   pub const LIVE_GUEST_TO_HOST_SIGNALS: u32 = 18;
   pub const HOST_TO_GUEST_SIGNALS: u32 = 19;
   pub const LIVE_HOST_TO_GUEST_SIGNALS: u32 = 20;
   pub const CHANNEL_TABLE: u32 = 21;
   ```
3. **Audit Assertion in Existing Tests** (`tests/m2_adversarial_tests.rs` lines 365–370):
   ```rust
   assert_eq!(slot::GUEST_TO_HOST_SIGNALS, 17);
   assert_eq!(slot::LIVE_GUEST_TO_HOST_SIGNALS, 18);
   assert_eq!(slot::HOST_TO_GUEST_SIGNALS, 19);
   assert_eq!(slot::LIVE_HOST_TO_GUEST_SIGNALS, 20);
   assert_eq!(slot::CHANNEL_TABLE, 21);
   ```
4. **Discrepancy Analysis**:
   - In hexadecimal: decimal `20` is `0x14` (which is `LIVE_HOST_TO_GUEST_SIGNALS`), and decimal `21` is `0x15` (which is `CHANNEL_TABLE`).
   - If software writes to slot `21` (`0x15`) expecting `host_to_guest_signals`, it **corrupts `channel_table`**, breaking the virtual channel linked list!
   - Therefore, the actual active signal slots are:
     - **`GUEST_TO_HOST_SIGNALS` = Slot 17 (`0x11`)**
     - **`HOST_TO_GUEST_SIGNALS` = Slot 19 (`0x13`)**
   - For backwards compatibility with any tooling that uses `0x14`/`0x15`, aliases should be documented, but memory accesses must strictly target slot 17 and slot 19.

### 2.2 Signal Bit Definitions
Signals in `embCommunicationArea` are 32-bit masks where each bit represents a subsystem channel attention request:

| Bit Position | Mask | Signal Constant | Direction | Meaning |
|:---:|:---:|:---|:---:|:---|
| **Bit 0** | `0x0000_0001` | `ColdLoadInputSignal` | Host -> Guest | Keystroke(s) deposited into `ColdLoadChannel.keyboard_input_queue` |
| **Bit 1** | `0x0000_0002` | `ColdLoadOutputSignal` | Guest -> Host | Drawing command(s) deposited into `ColdLoadChannel.display_output_queue` |
| **Bit 2** | `0x0000_0004` | `ConsoleInputSignal` | Host -> Guest | X11/terminal input events queued in `ConsoleChannel.input_reply_queue` |
| **Bit 3** | `0x0000_0008` | `ConsoleOutputSignal` | Guest -> Host | Terminal draw requests queued in `ConsoleChannel.output_request_queue` |
| **Bit 4** | `0x0000_0010` | `DiskSignal` | Bidirectional | Guest commands queued / Host I/O completion status posted |
| **Bit 5** | `0x0000_0020` | `HostFileSignal` / `SCSISignal` | Bidirectional | File system or SCSI command/reply queued |
| **Bit 6** | `0x0000_0040` | `NetworkSignal` | Bidirectional | Packet transmit (`xmit_guest_to_host`) / Packet receive (`recv_host_to_guest`) |
| **Bit 7** | `0x0000_0080` | `CommandSignal` | Bidirectional | RPC command channel request/reply queued |

### 2.3 Keystroke Insertion & `ColdLoadInputSignal` Assertion
In `crates/xl1200-emu/src/life_support/cold_load.rs` (lines 152–166):
```rust
pub fn send_key(&mut self, bus: &mut SystemBus, lispm_char: u32) -> bool {
    let command = (ColdLoadOpcode::InputChar.to_u32() << 24) | (lispm_char & 0xFF_FFFF);
    let was_empty = self.keyboard_queue.filled(bus) == 0;
    let ok = self.keyboard_queue.put_word(bus, command);
    if ok && was_empty {
        // Assert host-to-guest signal (bit 0 for cold load input)
        let comm_base = Address(crate::life_support::comm_area::EMB_COMM_AREA_ADDRESS);
        let cur = bus.read_word(comm_base + crate::life_support::comm_area::slot::HOST_TO_GUEST_SIGNALS).data();
        bus.write_word(
            comm_base + crate::life_support::comm_area::slot::HOST_TO_GUEST_SIGNALS,
            Word::new(CdrCode::Next, DataType::Fixnum, cur | 1),
        );
    }
    ok
}
```
Matches `embed.c` line 150:
`if ( original_put == qp->take_index ) EmbSendSignal(qp->signal);`

### 2.4 Guest Signal Acknowledgment & Clearing
From `og2/combined-release/sys.sct/i-sys/interrupts.lisp.~187~` lines 740–772 (`poll-emb-signals`):
1. Guest binds block register 1 to `(emb-host-to-guest-signals)`.
2. Guest reads `signal-mask` with `%block-read`.
3. Guest **clears `emb-host-to-guest-signals` to 0** with `(%block-write 1 0)`.
4. Guest iterates over asserted bits (`loop for signal-number from 0 until (= signal-mask 0)`) and calls the corresponding registered handler `(enqueue-interrupt-task (aref handler signal-number) ...)`.
5. For single-character consumption in the FEP bootloader (`macivory.rs`), the guest must clear bit 0 (`HOST_TO_GUEST_SIGNALS &= ~0x01`).

### 2.5 Guest-to-Host Notification via `%coprocessor-write`
From `og2/combined-release/sys.sct/i-sys/interrupts.lisp.~187~` lines 724–738 (`send-emb-signal`):
```lisp
(defwiredfun send-emb-signal (signal-number)
  (when (>= signal-number 0)
    ;; 1. Assert signal bit in GUEST_TO_HOST_SIGNALS
    (%block-write 1 (logior (%block-read 1 :no-increment t :fixnum-only t) (rot 1 signal-number)))
    ;; 2. Interrupt host life-support
    (send-emb-host-interrupt)))
```
On MacIvory: `send-emb-host-interrupt` calls `(write-MacIvory-register 8 0)`, which expands to `(%COPROCESSOR-WRITE 0 0o1010)`.
On VLM: `(%coprocessor-write -1 sys:%coprocessor-register-host-interrupt)` (`0o1010`).

### 2.6 Interrupt Triggering and Wait-Loop Unblocking
1. **Hardware Interrupt Mechanism**:
   - On physical MacIvory NuBus, `EmbSendSignal` (`embed.c` lines 73–75) writes 0 to register 2 (`micrHPSequenceBreak`, offset `0xF0000008 + slot*0x1100000 + 0xC0000`). This raises the high-priority sequence break trap line on Ivory (trap vector `0o5111`).
   - In `linux-vlm/emulator/interfac.c` line 764:
     ```c
     void SendInterruptToEmulator (void) {
       if (Runningp()) {
         processor->please_trap = TrapReason_HighPrioritySequenceBreak;
         processor->stop_interpreter = 1;
       }
     }
     ```
2. **Idle Wait Loop Unblocking**:
   - In `linux-vlm/life-support/signals.c` lines 115–160 (`WaitForLifeSupport()`):
     When Genera's idle scheduler thread executes `(%coprocessor-read %coprocessor-register-wait-for-event)` or `(%coprocessor-write %coprocessor-register-wait-for-event)`, if `host_to_guest_signals != 0`, it returns immediately or fires an interrupt. If zero, it sleeps on a conditional variable until `EmbSendSignal` sets `host_to_guest_signals` and signals `wakeupSignal`.
   - In `xl1200-emu`: When `host_to_guest_signals != 0`, the CPU's wait loop must immediately unblock.

---

## 3. Current Codebase State & Gaps

### 3.1 Gaps in `crates/xl1200-emu/src/cpu.rs`
1. **`COPROCESSOR_READ` (line 1046)**:
   - Only handles `0o1002` (MicrosecondClock).
   - Missing:
     - `0o1203` (`%COPROCESSOR-REGISTER-CALENDAR-CLOCK`): Should return bitfield-packed Gregorian date/time `(year - 1990) << 26 | month << 22 | day << 17 | hour << 12 | minute << 6 | second`.
     - `0o1210` (`%COPROCESSOR-REGISTER-CONSOLE-INPUT-AVAILABLE-P`): Should return Symbol `T` (`0o001011005`) when keyboard queue has data or `host_to_guest_signals & 1 != 0`, else Symbol `NIL` (`0o001011000`).
     - `0o1211` (`%COPROCESSOR-REGISTER-WAIT-FOR-EVENT`): Should return `T` after checking signals.
     - `0o1000`–`0o1017` (MacIvory registers): Return 0 or cached register value.
2. **`COPROCESSOR_WRITE` (line 1060)**:
   - Lines 1063–1071:
     ```rust
     if reg_num == 0o1010 {
         let comm_base = Address(crate::life_support::comm_area::EMB_COMM_AREA_ADDRESS);
         let cur = bus.read_word(comm_base + crate::life_support::comm_area::slot::GUEST_TO_HOST_SIGNALS).data();
         bus.write_word(
             comm_base + crate::life_support::comm_area::slot::GUEST_TO_HOST_SIGNALS,
             Word::new(CdrCode::Next, DataType::Fixnum, cur | 1),
         );
     }
     ```
     **Defect**: Hardcodes `cur | 1` (forcing `ColdLoadInputSignal`), which incorrectly corrupts the guest's signal mask when the guest is sending Disk (`0x10`), Console (`0x08`), or Network (`0x40`) signals.
   - It should either preserve `cur` as set by the guest, or OR `_val.data()` if non-zero, and latch an interrupt flag for `LifeSupportManager`.
   - Missing handling of `0o1201` (FlushStackCache), `0o1202` (FlushIDCaches), `0o1211` (WaitForEvent).
3. **Interrupt & Sequence Break Pipeline**:
   - `op::CHECK_PREEMPT_REQUEST` (`0o054`, line 364) is an empty stub.
   - `IvoryCpu` has no `interrupt_pending` or `high_priority_sequence_break` flag. When `host_to_guest_signals != 0`, the CPU does not trigger a sequence break or unblock idle loops.

### 3.2 Gaps in `crates/xl1200-emu/src/life_support/mod.rs`
1. **`LifeSupportManager::poll` (lines 289–338)**:
   - Does **NOT** inspect or clear `comm_base + slot::GUEST_TO_HOST_SIGNALS`.
   - In authentic life-support (`macivory-life.c` line 167), each poll cycle checks:
     ```rust
     let signals = bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data();
     if signals != 0 {
         bus.write_word(comm_base + slot::GUEST_TO_HOST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, 0));
         // Dispatch according to bitmask:
         if signals & 0x02 != 0 { self.cold_load.poll(bus); }
         if signals & 0x08 != 0 { self.console.poll(bus); }
         if signals & 0x10 != 0 { self.disk.poll(bus); }
         if signals & 0x40 != 0 { self.network.poll(bus); }
     }
     ```
2. **Channel Signal Assertion**:
   - Currently, only `cold_load.rs` sets `HOST_TO_GUEST_SIGNALS` (bit 0).
   - `disk.rs`, `console.rs`, and `network.rs` should assert their respective bits in `HOST_TO_GUEST_SIGNALS` when placing replies/packets into guest queues.

### 3.3 Gaps in `crates/xl1200-emu/src/macivory.rs`
1. **`generate_coprocessor_bootloader` (lines 458–565)**:
   - The interactive FEP polling loop checks `kbd_take_index == kbd_put_index` via raw memory reads.
   - It **does not clear** `ColdLoadInputSignal` (bit 0) in `HOST_TO_GUEST_SIGNALS` when consuming keystrokes.
   - When writing to `display_output_queue`, it **does not assert** `ColdLoadOutputSignal` (bit 1) in `GUEST_TO_HOST_SIGNALS` and **does not execute** `%coprocessor-write 0o1010` to notify life-support.

---

## 4. Proposed Implementation Architecture

```
+-------------------------------------------------------------------------------+
|                                 Ivory CPU                                     |
|                                                                               |
|  %coprocessor-read (0o156) <---+         +---> %coprocessor-write (0o157)     |
|   - 0o1002 (UsecClock)         |         |      - 0o1010 (HostInterrupt)      |
|   - 0o1203 (CalendarClock)     |         |      - 0o1000..0o1017 (MacIvory)   |
|   - 0o1210 (ConsoleInputAvail) |         |      - 0o1201..0o1211 (VLM Cache/  |
|   - 0o1211 (WaitForEvent)      |         |                        WaitEvent)  |
+--------------------------------|---------|------------------------------------+
                                 |         |
                                 v         v
+-------------------------------------------------------------------------------+
|                       embCommunicationArea (0o001011000)                      |
|                                                                               |
|  Slot 17 (0x11): GUEST_TO_HOST_SIGNALS                                        |
|    Bit 1 (0x02): ColdLoadOutputSignal                                         |
|    Bit 3 (0x08): ConsoleOutputSignal                                          |
|    Bit 4 (0x10): DiskSignal                                                   |
|    Bit 6 (0x40): NetworkSignal                                                |
|                                                                               |
|  Slot 19 (0x13): HOST_TO_GUEST_SIGNALS                                        |
|    Bit 0 (0x01): ColdLoadInputSignal (set by cold_load::send_key)             |
|    Bit 2 (0x04): ConsoleInputSignal                                           |
|    Bit 4 (0x10): DiskSignal                                                   |
|    Bit 6 (0x40): NetworkSignal                                                |
+-------------------------------------------------------------------------------+
                                 ^         |
                                 |         |
+--------------------------------|---------v------------------------------------+
|                             LifeSupportManager                                |
|                                                                               |
|  - poll():                                                                    |
|      Reads and clears GUEST_TO_HOST_SIGNALS (slot 17)                          |
|      Dispatches to ColdLoad, Console, Disk, Network handlers                   |
|  - send_key / I/O replies:                                                    |
|      Sets HOST_TO_GUEST_SIGNALS (slot 19)                                     |
|      Asserts CPU sequence break / unblocks CPU wait loop                      |
+-------------------------------------------------------------------------------+
```

### Proposed Design Patches (Non-destructive Specifications)

#### Patch Sketch 1: `cpu.rs` Coprocessor Instruction Extension
```rust
// In cpu.rs: execute_instruction
op::COPROCESSOR_READ => {
    let reg_num = inst.raw & 0x3FF;
    let word = match reg_num {
        0o1002 => { // CoprocessorRegisterMicrosecondClock
            let now = std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap_or_default();
            Word::new(CdrCode::Next, DataType::Fixnum, now.as_micros() as u32)
        }
        0o1203 => { // CoprocessorRegisterCalendarClock
            let now = chrono::Utc::now();
            let encoded = (now.second() & 0x3F)
                | ((now.minute() & 0x3F) << 6)
                | ((now.hour() & 0x1F) << 12)
                | ((now.day() & 0x1F) << 17)
                | ((now.month() & 0x0F) << 22)
                | (((now.year() - 1990).max(0) as u32 & 0x3F) << 26);
            Word::new(CdrCode::Next, DataType::Fixnum, encoded)
        }
        0o1210 => { // CoprocessorRegisterConsoleInputAvailableP
            let comm_base = Address(crate::life_support::comm_area::EMB_COMM_AREA_ADDRESS);
            let sigs = bus.read_word(comm_base + crate::life_support::comm_area::slot::HOST_TO_GUEST_SIGNALS).data();
            if sigs & 1 != 0 {
                Word::new(CdrCode::Next, DataType::Symbol, 0o001011005) // T
            } else {
                Word::new(CdrCode::Next, DataType::Symbol, 0o001011000) // NIL
            }
        }
        0o1211 => { // CoprocessorRegisterWaitForEvent
            Word::new(CdrCode::Next, DataType::Symbol, 0o001011005) // T
        }
        _ => Word::new(CdrCode::Next, DataType::Fixnum, 0),
    };
    self.push_stack(bus, word);
}

op::COPROCESSOR_WRITE => {
    let val = self.pop_stack(bus);
    let reg_num = inst.raw & 0x3FF;
    match reg_num {
        0o1010 => { // Host Interrupt
            // Notify life support of guest-to-host signal request
            // Note: Guest already writes to GUEST_TO_HOST_SIGNALS via (send-emb-signal)
        }
        0o1201 | 0o1202 | 0o1204 => {
            // Cache flushes: emulated host memory is coherent, no-op
        }
        0o1211 => {
            // WaitForEvent interval
        }
        _ => {}
    }
}
```

#### Patch Sketch 2: `life_support/mod.rs` Signal Handshake in `poll()`
```rust
// In life_support/mod.rs: LifeSupportManager::poll
let comm_base = Address(EMB_COMM_AREA_ADDRESS);
let g2h = bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data();
if g2h != 0 {
    // Clear acknowledged guest signals
    bus.write_word(comm_base + slot::GUEST_TO_HOST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    if g2h & 0x02 != 0 {
        self.cold_load.poll(bus);
    }
    if g2h & 0x08 != 0 {
        self.console.poll(bus);
    }
    if g2h & 0x10 != 0 {
        self.disk.poll(bus);
    }
    if g2h & 0x40 != 0 {
        self.network.poll(bus);
    }
}
```

#### Patch Sketch 3: Bootloader Signal Acknowledgment in `macivory.rs`
In `generate_coprocessor_bootloader`:
- When consuming a key: Clear bit 0 in `HOST_TO_GUEST_SIGNALS` at `0o001011000 + 19`.
- When emitting a display character: Set bit 1 in `GUEST_TO_HOST_SIGNALS` at `0o001011000 + 17` and execute `%coprocessor-write 0o1010`.

---

## 5. Summary of Recommended Implementation Plan
1. **Step 1 (Instruction Decoding & Dispatch)**:
   - Enhance `op::COPROCESSOR_READ` in `cpu.rs` to support `0o1002`, `0o1203`, `0o1210`, `0o1211`, returning appropriate types (`Fixnum` or `Symbol`).
   - Clean up `op::COPROCESSOR_WRITE` in `cpu.rs` to handle `0o1010` without clobbering other signal bits, and support cache flush register no-ops.
2. **Step 2 (Signal Bitmask Synchronization in Life Support)**:
   - Add signal bitmask polling and clearing in `LifeSupportManager::poll`.
   - Audit and ensure `HOST_TO_GUEST_SIGNALS` (slot 19) and `GUEST_TO_HOST_SIGNALS` (slot 17) use canonical constants.
3. **Step 3 (Bootloader & CPU Signal Interactivity)**:
   - Update `macivory.rs` bootloader generator to read/clear `ColdLoadInputSignal` and assert `ColdLoadOutputSignal`.
4. **Step 4 (Verification & Unit Testing)**:
   - Add unit tests for `%coprocessor-read` and `%coprocessor-write` across all defined registers.
   - Add end-to-end signal handshake integration tests asserting bidirectional signal bit transitions and queue drainage.
