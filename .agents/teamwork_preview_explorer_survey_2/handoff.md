# Completion Handoff Report: Survey Explorer 2 (R2)

**Author:** Survey Explorer 2  
**Date:** 2026-09-05  
**Mission Area:** R2 — Embedded Life-Support Handshake & Memory Mapping  
**Working Directory:** `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_2`  
**Handoff Type:** Hard (Task complete)

---

## 1. Observation

1. **`embCommunicationArea` Protocol & Slot Offsets**:
   - Location: Physical address `0o001011000` (`0x41200`).
   - Magic and Version: `identifier` (`0x454D4244`, 'DBME') at word offset 0; `version` (`1`) at word offset 1.
   - Reference source `docs/reference/macivory/substrate/embed.h` lines 98–170 defines slots 0 to 45:
     - Slot 21: `channel_table` (head of threaded channel list).
     - Slot 22: `boot_disk_channel`.
     - Slot 23: `cold_load_channel`.
     - Slot 24: `command_channel`.
     - Slot 32: `reset_request`.
     - Slot 39: `fep` status bitfield.
     - Slot 41: `signal_interrupt_vector`.
     - Slot 46 (`pad0`) to 55 (`pad1[9]`): Host padding.
     - Slot 58: `guest_status`.
   - Current implementation in `crates/xl1200-emu/src/life_support/comm_area.rs` lines 35–87 diverges:
     - Slot 41 is defined as `CONSOLE_CHANNEL` (line 83: `pub const CONSOLE_CHANNEL: u32 = 41;`).
     - Slot 46 is defined as `GUEST_STATUS` (line 86: `pub const GUEST_STATUS: u32 = 46;`).
   - Another duplicate implementation exists in `crates/xl1200-emu/src/macivory.rs` lines 125–139.

2. **FEP Reset Handshake (`ResetRequest` & `GuestStatus`)**:
   - In `docs/reference/macivory/substrate/embed.h` lines 303–325:
     - `ResetRequest`: `ReadNVRAM (-6)`, `WriteNVRAM (-5)`, `AreYouThere (-4)`, `BootReset (-3)`, `DevicePROMReset (-2)`, `FEPReset (-1)`, `NoReset (0)`, `LispReset (1)`.
     - `GuestStatus`: `Nonexistent (-2)`, `Broken (-1)`, `Uninitialized (0)`, `Initializing (1)`, `Initialized (2)`, `Started (3)`, `Crashed (4)`, `Running (5)`.
   - In `docs/reference/macivory/substrate/reset.c` lines 279–284:
     ```c
     case FEPResetRequest:
       /* The IFEP has started running and needs a partial reset of the communications area */
       CloseDevicePROM ();
       EmbCommAreaPtr->devicePROM_application_ID = 0;
       ResetCommArea (FALSE);
       break;
     ```
   - In `crates/xl1200-emu/src/life_support/mod.rs` lines 218–221:
     ```rust
     ResetRequest::FEPReset => {
         bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, 0));
         bus.write_word(comm_base + slot::GUEST_STATUS, Word::new(CdrCode::Next, DataType::Fixnum, GuestStatus::Running as u32));
     }
     ```
     Queues are not reset on `FEPReset` in `mod.rs`.

3. **Virtual Device Channel Linked List & `ColdLoadChannel`**:
   - In `docs/reference/macivory/substrate/embed.h` lines 569–586:
     ```c
     typedef struct {
       long type;                               /* EmbColdLoadChannelType = 6 */
       long unit;                               /* 0 (not used) */
       EmbPtr next;                             /* link to next channel */
       EmbPtr keyboard_input_queue;             /* words containing keystrokes */
       EmbPtr display_output_queue;             /* words containing display commands */
       long display_width;                      /* width in pixels of window */
       long display_height;                     /* height in pixels of window */
       long character_width;                    /* width in pixels of a character */
       long line_height;                        /* height in pixels of a line */
       ...
     ```
   - In `docs/reference/macivory/substrate/Cold-Load.c` lines 717–734:
     ```c
     op_code = (Command >> 24) & 0xFFL;
     data = Command & 0xFFFFFFL;
     ...
     case clsoSetCursorpos:
       EraseColdLoadBlinker ();
       { short x, y;
         x = (data & 0x000FFFL) + 3;
         y = ((data & 0xFFF000L) >> 12) + ColdLoadChannelPtr->base_line_offset;
         MoveTo (x, y);
       }
     ```
   - In `crates/xl1200-emu/src/life_support/cold_load.rs` lines 110–113:
     ```rust
     bus.write_word(base_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 80));
     bus.write_word(base_addr + 6, Word::new(CdrCode::Next, DataType::Fixnum, 24));
     bus.write_word(base_addr + 7, Word::new(CdrCode::Next, DataType::Fixnum, 8));
     bus.write_word(base_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, 16));
     ```
     `display_width` is set to 80 (cells) rather than 640 (pixels); `display_height` is set to 24 (lines) rather than 384 (pixels).
   - In `crates/xl1200-emu/src/life_support/cold_load.rs` lines 176–194:
     ```rust
     let opcode_val = (word_val >> 16) & 0xFFFF;
     let arg = word_val & 0xFFFF;
     ...
     ColdLoadOpcode::SetCursorpos => {
         let x = ((arg >> 8) & 0xFF) as usize;
         let y = (arg & 0xFF) as usize;
         self.terminal.set_cursor(x, y);
     }
     ```
     Opcode extraction shifts by 16 instead of 24; cursor coordinates are decoded as 8-bit instead of 12-bit.

4. **Memory Mapping for `Device-PROM` and `IFEP-Kernel`**:
   - `Device-PROM` (`docs/reference/macivory/fep/Device-PROM`): 17,120 words (`0o41340`), mapped at `0o777400000` to `0o777441337`.
   - `IFEP-Kernel` (`docs/reference/macivory/fep/IFEP-Kernel`): 49,019 words, loaded in RAM at `Address::BOOT_ROM_START + 17120` = `0o777441340` to `0o777601232`.
   - `crates/xl1200-emu/src/life_support/mod.rs` lines 164–174 correctly loads `IFEP-Kernel` into `bus.ram`.

5. **Cycle 470 Jump Failure in `cpu.rs`**:
   - Trace at cycle 470:
     ```text
     [CYCLE 00000470] PC=0o0777473610:even [Word: [Jump:55:0xfca69b36], Inst: FULLWORD]
       OP:    CallCompiledOdd target=0o37451515466
     [CYCLE 00000471] PC=0o0451515466:odd [Word: [Next:00:0x00000000], Inst: FULLWORD]
       OP:    PushConstant [Next:00:0x00000000]
     ```
   - In `crates/xl1200-emu/src/cpu.rs` lines 261–271:
     ```rust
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
     ```
   - In `linux-vlm/c-emulator/emulator.c` lines 2840–2847 and `linux-vlm/alpha-emulator/ifunfull.as` lines 54–60:
     `CallCompiledOdd` sets `continuation` and advances to `current_pc.address + 1` sequentially. It does NOT branch on `CdrCode::Jump`. Branching occurs only upon `FinishCallN` / `FinishCallTos`.

---

## 2. Logic Chain

1. **Premature Branching Causes Execution Failure**:
   - `cpu.rs` treats `CdrCode::Jump` on fullword instructions (`0o50..=0o57`) as an immediate unconditional jump (Obs 5).
   - In Ivory instruction streams, fullword `CallCompiled*` instructions represent `StartCall`, which prepares frame headers and sets `continuation`, while the following sequential words push arguments. Execution branches only when `FinishCall` is executed (Obs 5).
   - In cycle 470, word `0o0777473610` had `CdrCode::Jump` and data `0xfca69b36`. The CPU prematurely branched into unmapped space (`0o0451515466`), encountering zeroes (Obs 5).
   - Removing the immediate branch condition on `CdrCode::Jump` for fullword calls allows sequential execution of argument setup and proper branching via `FinishCall`.

2. **Display Stream Corruption**:
   - `ColdLoadChannel` receives drawing commands from the FEP command loop (Obs 3).
   - `cold_load.rs` unpacks opcodes using `(word >> 16) & 0xFFFF` and cursor positions with 8-bit masks (Obs 3).
   - Reference `Cold-Load.c` and `embed.h` pack opcodes into the high 8 bits `(word >> 24) & 0xFF` and cursor coordinates into 12-bit X and 12-bit Y fields (Obs 3).
   - As a result, all display commands sent by the guest are misidentified or corrupted, preventing the FEP banner/prompt from rendering correctly.

3. **Window Geometry Mismatch**:
   - `cold_load.rs` sets `display_width = 80` and `display_height = 24` (Obs 3).
   - Reference `embed.h` explicitly defines these fields as pixel dimensions (`display_width = 640`, `display_height = 384` for an 80x24 grid with 8x16 font) (Obs 3).
   - Guest FEP division by `character_width` (8) results in an erroneous grid calculation ($80 / 8 = 10$ columns).

4. **Reset Handshake Incompleteness**:
   - `reset.c` demonstrates that `FEPResetRequest` signals the transition from firmware to running FEP and requires partial queue reset (Obs 2).
   - `life_support/mod.rs` only clears `reset_request` and sets `guest_status = Running`, omitting queue re-initialization (Obs 2).

---

## 3. Caveats

- **No Source Modifications Made**: This investigation was strictly read-only. No crate source files were modified.
- **BootROM Resource vs Direct Loading**: Real MacIvory hardware used an 'ivBR' Macintosh resource to copy `Device-PROM` in chunks from host files via `DevicePROMResetRequest`. In this emulator, `Device-PROM` is loaded directly at `0o777400000` via `RomImage::from_dump_file`, and `IFEP-Kernel` is mapped into RAM above it. This architecture is valid and matches the coprocessor model documented in `docs/macivory-vs-xl1200-fep.md`.
- **Standalone Mode vs Coprocessor Mode**: Standalone XL1200 hardware mode (`fep330/rom.dump`) requires physical WD33C93 SCSI and Merlin framebuffer emulation, which is outside the scope of R2 (Coprocessor Mode).

---

## 4. Conclusion

1. The shared memory architecture (`embCommunicationArea` at `0o001011000`) and virtual device channel linked list are sound in principle, but contain three high-priority bugs:
   - Pixel dimensions vs cell dimensions in `ColdLoadChannel`.
   - 24-bit vs 16-bit opcode shift and 12-bit cursor coordinate unpacking in `cold_load.rs`.
   - Omission of queue flushing upon `ResetRequest::FEPReset`.
2. The failure of the emulator to step past cycle 470 into the FEP prompt is directly caused by `cpu.rs` branching immediately on `CallCompiled*` when `word.cdr() == CdrCode::Jump`, instead of advancing sequentially to argument setup and letting `FinishCall` perform the branch.
3. Once the call dispatch sequencing and `ColdLoadChannel` geometry/opcode unpacking are corrected, the CPU will execute through `Device-PROM` and `IFEP-Kernel` to reach the interactive `FEP> ` prompt.

---

## 5. Verification Method

To independently verify these findings:

1. **Run Unit Tests**:
   ```bash
   nix develop --command cargo test
   ```
   Confirms all existing unit tests currently pass.

2. **Reproduce Cycle 470 Premature Branching**:
   ```bash
   nix develop --command cargo run --bin xl1200-emu -- --macivory -s 480 -t --no-gui
   ```
   Inspect cycles 465–475: observe `CallCompiledOdd` at `0o0777473610` jumping to `0o0451515466`, followed by repeated `0x00000000` execution.

3. **Verify Reference Disassembly**:
   ```bash
   nix develop --command cargo run --bin ivory-disasm -- --rom docs/reference/macivory/fep/IFEP-Kernel -a 0o0777432240 -n 15
   ```
   Confirms that words `0o0777432241` through `0o0777432247` contain function arguments and metadata, not instructions to be executed directly.

4. **Invalidation Conditions**:
   - If Symbolics Ivory hardware documentation proves that `CallCompiled*` instructions branch immediately without executing following words prior to `FinishCall`, this logic chain would be invalidated. (Refuted by `linux-vlm/c-emulator/emulator.c` and `alpha-emulator/ifuncom1.s`).
