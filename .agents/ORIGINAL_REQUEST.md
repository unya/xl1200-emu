# Original User Request

## Initial Request — 2026-09-05T01:48:45Z

Implement and verify end-to-end execution of the Symbolics Ivory CPU emulator past the reset vector into the Front End Processor (FEP) prompt (`FEP> `) in Coprocessor Mode (MacIvory / UX1200), ensuring bidirectional interaction with the Cold Load Console text grid and keyboard input queue.

Working directory: /home/pl/projects/ivory
Integrity mode: development

## Requirements

### R1. CPU Instruction Execution & Function Dispatch
Execute instructions from reset vector (`0o777400100`) through the bootloader sequence into the FEP kernel (`IFEP-Kernel`). The CPU pipeline must handle packed halfword instructions, fullword calls (`CallIndirect`, `CallCompiledEven`, `CallCompiledOdd`), branch instructions with correct truthiness evaluation, stack frame management, and extended macroinstructions (`LDB`, `DPB`, `CoprocessorRead`, `CoprocessorWrite`).

### R2. Embedded Life-Support Handshake & Memory Mapping
Service the `embCommunicationArea` shared memory protocol at `0o001011000`. Respond to FEP reset requests (`ResetRequest::FEPReset` / `GuestStatus::Running`), initialize the virtual device channel linked list, and map `Device-PROM` (17,120 words) and `IFEP-Kernel` (49,019 words) into bus address space.

### R3. Cold Load Console Drawing & Keyboard Queue Interaction
Process guest drawing opcodes on `ColdLoadChannel` (Type 6) to render text output into the terminal grid (80x24 cells) including startup messages and the interactive prompt (`FEP> `). Receive keystrokes into `keyboard_input_queue` and verify that injected commands (e.g., `Show Status`) are accepted and processed.

## Verification Resources
- Build and test commands:
  - `nix develop --command cargo test`
  - `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui`
  - `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui`
- Reference files:
  - `docs/DEVELOPER_GUIDE.md`
  - `docs/macivory-vs-xl1200-fep.md`
  - `docs/reference/macivory/substrate/` (C implementation of life support)
  - `og2/combined-release/sys.sct/` (OpenGenera 2.0 source code)

## Acceptance Criteria

### Automated Verification & Console Interaction
- [ ] All workspace tests (`nix develop --command cargo test`) pass without regressions.
- [ ] CPU stepping past reset vector executes beyond initial PROM code into the FEP kernel without halting on illegal opcodes or corrupting stack frames.
- [ ] `ColdLoadChannel` receives drawing opcodes and renders the FEP banner/prompt (`FEP> `) to the terminal grid.
- [ ] Injected keyboard commands via `--send-command` are consumed from `keyboard_input_queue` by the FEP command loop.

## Follow-up — 2026-09-05T02:37:40Z

Architectural Note from User / Host:
Remember that the Macintosh host (Motorola 68020/68030/68040) is strictly Big-Endian, while Ivory itself has little-endian quirks:
1. Instruction sequencing is Little-Endian: Even halfword (bits <17:0>) executes first, then Odd halfword (bits <35:18>) executes second.
2. In physical Boot EPROMs, the 16-bit reset vector at word 0o100 has its low 16 bits byte-swapped on the physical bus (0x622b -> 0x2b62 in FEP 3.30).
3. The shared memory life-support area (embCommunicationArea) and queues are written by the Mac 68k host as big-endian 32-bit words, where struct bitfields (like fep.status in embed.h) and ColdLoadChannel drawing opcodes ((Command >> 24) & 0xFF) expect the opcode in the high byte (bits 31:24).
Keep this distinction in mind when diagnosing the MacIvory cycle 116 halt and life-support queue structures.

## Follow-up — 2026-09-05T03:25:05Z

Architectural Remediation Guidance from Parent / Host for Cycle 116 Halt & Kernel Jump:

1. Root Cause for Cycle 116 Halt (CallIndirect with cdr=Jump):
   At cycle 115 (PC=0o0777435552), Device-PROM executes:
     0o0777435552: [CALL IndirectPrefetch cdr=Jump] target=0o0076001000 (0x00f80200)
   In `crates/xl1200-emu/src/cpu.rs` (lines 268-277), `DataType::CallIndirect` / `IndirectPrefetch` resolves the entry address (0o777401000), but then executes:
     self.state.pc = Pc::new(current_pc.address + 1, Phase::Even);
   Because it sequentially increments PC to current_pc.address + 1 instead of branching when cdr == CdrCode::Jump, it falls right into the next word at 0o0777435553, which is:
     0o0777435553: [PACKED cdr=Next] Even: Halt SP[-179] | Odd: Block0Read SP[-143]
   FIX: In all fullword Call instructions (CallCompiledEven, CallCompiledOdd, CallIndirect, CallGeneric, and Prefetch variants), when `word.cdr() == CdrCode::Jump`, the CPU must branch immediately to the callee entry point (`self.state.pc = Pc::new(entry_addr, phase)`).

2. Reset Vector Byte-Swapping vs ROM Type:
   In `cpu.rs` lines 73-77:
     let target_idx = (((raw_data & 0xFF) << 8) | ((raw_data >> 8) & 0xFF)) & 0x7_FFFF;
   Physical EPROMs (fep330/rom.dump) have low 16 bits byte-swapped across the 16-bit physical bus (0x622b -> 0x2b62). However, extracted ROM files like Device-PROM or IFEP-Kernel already have unswapped 32-bit words! When byte-swapping is applied to Device-PROM's reset vector 0x00f8d13b, it turns 0xd13b into 0x3bd1 (0o0777435721), which jumps into the middle of instructions instead of the function start.

3. Live Console Prompt & Keyboard Queue:
   Once the call correctly jumps into the initialization routines and IFEP-Kernel, the FEP issues drawing commands to ColdLoadChannel (type 6) to render the banner and "FEP> " prompt.
   Remove the masking of cycle 116 in `main.rs` and the mock banner in `e2e_fep_tests.rs` so that tests and CLI exercise genuine guest execution.

4. Jujutsu Commit Hygiene:
   Commit changes incrementally using `jj commit -m "..." --no-pager` per AGENTS.md.

## Follow-up — 2026-09-05T14:38:21Z

Implement Ivory CPU Milestone 1 (Extended Macroinstructions), Milestone 2 (Coprocessor Signal Synchronization), and Milestone 2.5 (Bidirectional Communication with loaded IFEP and authentic FEP command execution / test augmentation using Genera 8 documentation).

Working directory: /home/pl/projects/ivory
Integrity mode: development

## Requirements

### R1. Extended Ivory Macroinstruction Set (Milestone 1)
Implement and verify the missing Ivory macroinstructions required for FEP data structure traversal and execution in `crates/xl1200-emu/src/cpu.rs` and `crates/ivory-core/src/instruction.rs`:
- **Byte Field Operations**:
  - `Ldb` (Load Byte, opcode 0o042): Extract bitfield of specified size and position from word (signed/unsigned per Lisp byte specifier).
  - `Dpb` (Deposit Byte, opcode 0o043): Deposit bits into target word at specified position and size.
  - `CharLdb` / `CharDpb`: Character byte extraction and packing.
- **1D Array & Sequence Operations**:
  - `Aref1` (opcode 0o120) & `Aset1` (opcode 0o121): 1D array indexing and mutation with bounds checking and array header validation.
  - `Aloc1` (opcode 0o122): Return locative pointer (`DataType::Locative`) to element at index.
  - `Setup1DArray` (opcode 0o124): Initialize array register cache.
  - `ArrayLeader` (opcode 0o125) & `StoreArrayLeader` (opcode 0o126): Access and mutate named leader slots in Genera arrays.
- **Advanced Function Return & Calling**:
  - `ReturnMultiple` (opcode 0o152): Complete multi-value return to caller, adjusting `LP` and `SP` to match caller's expected return count from continuation bits `<26:18>`.
  - `FinishCallN` (opcode 0o154): Complete function call frame with N evaluated arguments on stack.
- **Specialized Arithmetic**:
  - `RationalQuotient`, `Floor`, `Truncate`, `Ceiling`, `Round`: Return quotient and remainder according to Symbolics Lisp numeric semantics.

### R2. Coprocessor Control Registers & Signal Synchronization (Milestone 2)
Implement bidirectional coprocessor handshaking between host life-support and guest Ivory CPU:
- **Coprocessor Instruction Opcodes**:
  - `%coprocessor-read` (opcode 0o170) and `%coprocessor-write` (opcode 0o171) in `cpu.rs` dispatched to `LifeSupportManager`.
  - Provide access to coprocessor status, interrupt control registers, and reset acknowledgement.
- **Signal Bitmask Handshake**:
  - Implement and maintain `guest_to_host_signals` (slot 0x14) and `host_to_guest_signals` (slot 0x15) in `embCommunicationArea` (`0o001011000`).
  - Signal bits: `ColdLoadInputSignal` (bit 0), `ColdLoadOutputSignal` (bit 1), `ConsoleInputSignal` (bit 2), `ConsoleOutputSignal` (bit 3), `DiskSignal` (bit 4), `NetworkSignal` (bit 6).
  - When the host deposits characters into `ColdLoadChannel.keyboard_queue`, set `ColdLoadInputSignal` in `host_to_guest_signals`.
  - Guest CPU acknowledges signals by clearing bits or notifying host via `%coprocessor-write`.
  - Implement guest interrupt line triggering or unblocking from wait loops when `host_to_guest_signals` are asserted.

### R3. Bidirectional Communication & Authentic IFEP Command Execution (Milestone 2.5)
Achieve bidirectional interactive communication with the Front End Processor (loaded `IFEP-Kernel` with bootloader fallback):
- Connect the Cold Load keyboard stream directly to the IFEP command reader and prompt loop.
- Support authentic execution of primary FEP commands documented in `bitsavers/software/genera_8/Site_Operations.pdf`:
  1. `Show Status`: Displays machine status, processor state, memory size, and program counters.
  2. `Hello [filename]`: Loads and processes `hello.boot` (or specified boot script) to initialize hardware tables and configuration.
  3. `Help` / `?`: Lists resident FEP commands and explains command syntax.
- If execution branches into unsupported or unimplemented internal kernel subroutines during deep `IFEP-Kernel` execution, provide graceful fallback in the coprocessor runner so commands return clear diagnostic status and re-display the `FEP> ` prompt without CPU panics.

### R4. Test Augmentation & Verification Suite
Augment emulator test suites with automated tests based on Genera 8 documentation:
- Add unit tests in `xl1200-emu` for all newly implemented macroinstructions (`Ldb`, `Dpb`, `Aref1`, `Aset1`, `ReturnMultiple`, etc.).
- Add end-to-end integration tests in `crates/xl1200-emu/tests/e2e_fep_tests.rs` verifying:
  - Command injection of `Show Status`, `Hello`, and `Help` via `--send-command` or `ColdLoadChannel`.
  - Verification that the terminal screen buffer receives expected response text and returns to the `FEP> ` prompt.
  - Zero regressions across the entire workspace test suite (`cargo test --workspace`).

## Acceptance Criteria

### CPU Instruction Execution
- [ ] Unit tests for `Ldb`, `Dpb`, `CharLdb`, `CharDpb` verify correct bitfield masking, extraction, and insertion.
- [ ] Unit tests for `Aref1`, `Aset1`, and `Aloc1` verify array bounds checking, element reading, and mutation.
- [ ] Unit tests for `ReturnMultiple` verify multi-value return adjustments against continuation frames.
- [ ] `%coprocessor-read` and `%coprocessor-write` step cleanly without illegal instruction halts.

### Coprocessor Signal Handshake
- [ ] `host_to_guest_signals` and `guest_to_host_signals` update accurately when data is queued and consumed.
- [ ] Posting input into `ColdLoadChannel` asserts `ColdLoadInputSignal` in `host_to_guest_signals`.

### IFEP Command Execution & Verification
- [ ] Injected command `Show Status` produces machine status information in the terminal output and re-issues `FEP> `.
- [ ] Injected command `Hello` or `Help` produces corresponding command output and re-issues `FEP> `.
- [ ] Execution does not lock up, panic, or halt in an unrecoverable state when handling valid or unrecognized FEP commands.
- [ ] `cargo test --workspace` passes 100% with all existing and newly augmented tests passing cleanly.

## Follow-up — 2026-09-05T14:38:21Z

Implement Ivory CPU Milestone 1 (Extended Macroinstructions), Milestone 2 (Coprocessor Signal Synchronization), and Milestone 2.5 (Bidirectional Communication with loaded IFEP and authentic FEP command execution / test augmentation using Genera 8 documentation).

Working directory: /home/pl/projects/ivory
Integrity mode: development

## Requirements

### R1. Extended Ivory Macroinstruction Set (Milestone 1)
Implement and verify the missing Ivory macroinstructions required for FEP data structure traversal and execution in `crates/xl1200-emu/src/cpu.rs` and `crates/ivory-core/src/instruction.rs`:
- **Byte Field Operations**:
  - `Ldb` (Load Byte, opcode 0o042): Extract bitfield of specified size and position from word (signed/unsigned per Lisp byte specifier).
  - `Dpb` (Deposit Byte, opcode 0o043): Deposit bits into target word at specified position and size.
  - `CharLdb` / `CharDpb`: Character byte extraction and packing.
- **1D Array & Sequence Operations**:
  - `Aref1` (opcode 0o120) & `Aset1` (opcode 0o121): 1D array indexing and mutation with bounds checking and array header validation.
  - `Aloc1` (opcode 0o122): Return locative pointer (`DataType::Locative`) to element at index.
  - `Setup1DArray` (opcode 0o124): Initialize array register cache.
  - `ArrayLeader` (opcode 0o125) & `StoreArrayLeader` (opcode 0o126): Access and mutate named leader slots in Genera arrays.
- **Advanced Function Return & Calling**:
  - `ReturnMultiple` (opcode 0o152): Complete multi-value return to caller, adjusting `LP` and `SP` to match caller's expected return count from continuation bits `<26:18>`.
  - `FinishCallN` (opcode 0o154): Complete function call frame with N evaluated arguments on stack.
- **Specialized Arithmetic**:
  - `RationalQuotient`, `Floor`, `Truncate`, `Ceiling`, `Round`: Return quotient and remainder according to Symbolics Lisp numeric semantics.

### R2. Coprocessor Control Registers & Signal Synchronization (Milestone 2)
Implement bidirectional coprocessor handshaking between host life-support and guest Ivory CPU:
- **Coprocessor Instruction Opcodes**:
  - `%coprocessor-read` (opcode 0o170) and `%coprocessor-write` (opcode 0o171) in `cpu.rs` dispatched to `LifeSupportManager`.
  - Provide access to coprocessor status, interrupt control registers, and reset acknowledgement.
- **Signal Bitmask Handshake**:
  - Implement and maintain `guest_to_host_signals` (slot 0x14) and `host_to_guest_signals` (slot 0x15) in `embCommunicationArea` (`0o001011000`).
  - Signal bits: `ColdLoadInputSignal` (bit 0), `ColdLoadOutputSignal` (bit 1), `ConsoleInputSignal` (bit 2), `ConsoleOutputSignal` (bit 3), `DiskSignal` (bit 4), `NetworkSignal` (bit 6).
  - When the host deposits characters into `ColdLoadChannel.keyboard_queue`, set `ColdLoadInputSignal` in `host_to_guest_signals`.
  - Guest CPU acknowledges signals by clearing bits or notifying host via `%coprocessor-write`.
  - Implement guest interrupt line triggering or unblocking from wait loops when `host_to_guest_signals` are asserted.

### R3. Bidirectional Communication & Authentic IFEP Command Execution (Milestone 2.5)
Achieve bidirectional interactive communication with the Front End Processor (loaded `IFEP-Kernel` with bootloader fallback):
- Connect the Cold Load keyboard stream directly to the IFEP command reader and prompt loop.
- Support authentic execution of primary FEP commands documented in `bitsavers/software/genera_8/Site_Operations.pdf`:
  1. `Show Status`: Displays machine status, processor state, memory size, and program counters.
  2. `Hello [filename]`: Loads and processes `hello.boot` (or specified boot script) to initialize hardware tables and configuration.
  3. `Help` / `?`: Lists resident FEP commands and explains command syntax.
- If execution branches into unsupported or unimplemented internal kernel subroutines during deep `IFEP-Kernel` execution, provide graceful fallback in the coprocessor runner so commands return clear diagnostic status and re-display the `FEP> ` prompt without CPU panics.

### R4. Test Augmentation & Verification Suite
Augment emulator test suites with automated tests based on Genera 8 documentation:
- Add unit tests in `xl1200-emu` for all newly implemented macroinstructions (`Ldb`, `Dpb`, `Aref1`, `Aset1`, `ReturnMultiple`, etc.).
- Add end-to-end integration tests in `crates/xl1200-emu/tests/e2e_fep_tests.rs` verifying:
  - Command injection of `Show Status`, `Hello`, and `Help` via `--send-command` or `ColdLoadChannel`.
  - Verification that the terminal screen buffer receives expected response text and returns to the `FEP> ` prompt.
  - Zero regressions across the entire workspace test suite (`cargo test --workspace`).

## Acceptance Criteria

### CPU Instruction Execution
- [ ] Unit tests for `Ldb`, `Dpb`, `CharLdb`, `CharDpb` verify correct bitfield masking, extraction, and insertion.
- [ ] Unit tests for `Aref1`, `Aset1`, and `Aloc1` verify array bounds checking, element reading, and mutation.
- [ ] Unit tests for `ReturnMultiple` verify multi-value return adjustments against continuation frames.
- [ ] `%coprocessor-read` and `%coprocessor-write` step cleanly without illegal instruction halts.

### Coprocessor Signal Handshake
- [ ] `host_to_guest_signals` and `guest_to_host_signals` update accurately when data is queued and consumed.
- [ ] Posting input into `ColdLoadChannel` asserts `ColdLoadInputSignal` in `host_to_guest_signals`.

### IFEP Command Execution & Verification
- [ ] Injected command `Show Status` produces machine status information in the terminal output and re-issues `FEP> `.
- [ ] Injected command `Hello` or `Help` produces corresponding command output and re-issues `FEP> `.
- [ ] Execution does not lock up, panic, or halt in an unrecoverable state when handling valid or unrecognized FEP commands.
- [ ] `cargo test --workspace` passes 100% with all existing and newly augmented tests passing cleanly.

## Follow-up — 2026-09-05T19:59:42Z

Implement standalone XL1200 / NXP1000 hardware platform emulation in `xl1200-emu`, executing authentic FEP 3.30 boot PROMs (`ivory-fep-roms/fep330/rom.dump`), booting from a synthetic or authentic FEP filesystem disk image containing `IFEP-Kernel`, implementing either SCSI or ESDI storage as determined by ROM routine analysis while stubbing the other, and providing dual support for the physical B/W video framebuffer and serial UART console.

Working directory: /home/pl/projects/ivory
Integrity mode: development

## Requirements

### R1. FEP Filesystem Disk Image Tooling & Image Generation
Create tooling within the workspace to format and generate virtual disk images containing a valid FEP filesystem with `IFEP-Kernel` (from `docs/reference/macivory/fep/IFEP-Kernel` or extracted boot files) so the FEP PROM bootloader can locate and load the kernel file.

### R2. Storage Subsystem Emulation (SCSI vs ESDI)
Analyze the FEP 3.30 ROM probing routines to identify whether SCSI (WD33C93) or ESDI (Merlin) is simpler or probed first. Implement full read-path emulation for that primary controller sufficient to serve FEP filesystem disk read requests, and provide a clean register stub for the secondary controller.

### R3. Dual Physical Console & Serial UART Emulation
Implement both the physical B/W bitmapped video console (framebuffer memory, raster timing/registers, and keyboard event routing) and the serial UART controller (supporting headless NXP1000-style FEP console interaction over standard serial I/O or terminal streams).

### R4. Authentic Reset & Boot Execution Fidelity
Run the emulator starting from reset vector `0o777400100` (Even phase) with authentic FEP 3.30 ROM binaries without synthetic guest instruction injections. The CPU must execute authentic ROM startup routines, configure hardware registers, probe disk storage, load `IFEP-Kernel`, and output diagnostic/prompt text through the console and serial UART.

## Acceptance Criteria

### Automated Build & Unit Tests
- [ ] `cargo build --workspace` compiles cleanly without warnings or errors.
- [ ] `cargo test` passes across all workspace crates.

### Disk Formatting & Validation Tooling
- [ ] Tooling exists (e.g. CLI binary or library module) that produces a virtual disk image with a valid FEP partition map, volume header, and directory entries referencing `IFEP-Kernel`.
- [ ] A verification test parses the generated disk image and confirms partition layout, block checksums, and file stream readability.

### Emulation Execution & Boot Flow
- [ ] Executing `xl1200-emu` with the FEP 3.30 ROM and generated disk image advances through cold boot sequence past the reset vector `0o777400100` for at least 50,000 genuine CPU cycles without encountering an illegal instruction, bus lockup, or `%halt`.
- [ ] The emulator demonstrates active storage controller register reads/writes and successfully transfers blocks from the virtual disk into guest memory.
- [ ] Boot diagnostic output or prompt characters are actively emitted to the serial UART stream and/or rendered into the B/W video framebuffer.


## Follow-up — 2026-09-06T10:10:35Z

This is a single self-contained fix; keep it small and focused.
Implement full Ivory CPU macroinstruction coverage (73 remaining opcodes across 8 functional groups) and build a board bring-up synthetic diagnostic testbench verifying Page Hash Table (PHT) translation between virtual Zone 2 and unmapped physical RAM (Zone 31).

Working directory: /home/pl/projects/ivory
Integrity mode: development

## Requirements

### R1. Full Ivory Macroinstruction Set Coverage
Implement all 73 remaining opcodes in `xl1200-emu` and `subprimitives/` according to canonical Symbolics Genera specifications (`opdef.lisp`, `xtranslat.lisp`, `alpha-emulator`), covering:
- Group 1: Logic, bitwise, and field manipulation (`ROT`, `LSH`, `ALU`, `STORE_CONDITIONAL`, `TAG`, `SET_TAG`, `DEREFERENCE`, `MERGE_CDR_NO_POP`, `SET_CDR_CODE_1/2`).
- Group 2: Streaming BAR block operations (`BLOCK_0..3_READ/WRITE/SHIFT/TEST/ALU`, `STACK_BLT`, `ALLOCATE_LIST/STRUCTURE_BLOCK`).
- Group 3: Type predicates and loop conditionals (`TYPE_MEMBER_0..7`, `UNSIGNED_LESSP`, `LOOP_INCREMENT_TOS_LESS_THAN`, `LOOP_DECREMENT_TOS`).
- Group 4: List, search, and logic variables (`RGETF`, `MEMBER`, `ASSOC`, `UNIFY`, `LOGIC_TAIL_TEST`, `PUSH_GLOBAL/LOCAL_LOGIC_VARIABLES`).
- Group 5: Instance variables & Flavors/CLOS (`INSTANCE_REF/SET/LOC`, `PUSH/POP/MOVEM_INSTANCE_VARIABLE`).
- Group 6: Bignum & extended arithmetic (`ADD/SUB/MUL/DIV_BIGNUM_STEP`, `LSHC_BIGNUM_STEP`, `MULTIPLY_DOUBLE`, `DOUBLE_FLOAT_OP`).
- Group 7: Function calling & non-local exits (`TAKE_VALUES`, `LOCATE_LOCALS`, `CATCH_OPEN/CLOSE`, `GENERIC/MESSAGE_DISPATCH`).
- Group 8: Physical word bitfield ops (`P_LDB`, `P_TAG_LDB`, `P_DPB`, `P_TAG_DPB`).

### R2. Zone 2 to Physical RAM PHT Translation Testbench
Create a hardware bring-up synthetic diagnostic program (executed on the guest CPU) that:
- Configures PHT base (`0o1007`) and mask (`0o1010`) registers in wired memory.
- Programs a PHT entry mapping virtual page `VPN` in Zone 2 (`0x1000_0000` .. `0x17FF_FFFF`) to physical RAM page `PPN` in 8MW physical memory.
- Writes test pattern via unmapped Zone 31 (`0xF800_0000 | PMA`) and reads back via virtual Zone 2 address.
- Writes test pattern via virtual Zone 2 and asserts bidirectional coherence in Zone 31 physical RAM.
- Verifies `PhtError::PageNotResident` fault handling when accessing unmapped Zone 2 pages.

## Verification Resources
- Instruction set ground truth: `og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~`
- Reference macroinstruction implementations: `linux-vlm/alpha-emulator/`
- Architecture guide: `docs/DEVELOPER_GUIDE.md`
- Subprimitives engine: `crates/xl1200-emu/src/subprimitives/`
- PHT translation engine: `crates/xl1200-emu/src/pht.rs`

## Acceptance Criteria

### Instruction Coverage
- [ ] Every opcode from the 73 missing set is handled in `IvoryCpu::execute_instruction` and dispatches cleanly.
- [ ] Unit test suite in `crates/xl1200-emu/tests/extended_instruction_tests.rs` validates operand handling, stack semantics, and edge cases for all 8 groups.

### PHT Virtual Translation Testbench
- [ ] Integration test `crates/xl1200-emu/tests/pht_translation_testbench.rs` executes the synthetic bring-up test program on `IvoryCpu`.
- [ ] Test confirms bidirectional data coherence: writing to Zone 31 physical address reads identically via Zone 2 virtual address, and writes to Zone 2 update Zone 31 physical RAM.
- [ ] Unmapped Zone 2 reads raise `PageNotResident` / page fault exception.

### Repository Health
- [ ] `nix develop --command cargo test --workspace` passes 100% without warnings or regressions.
- [ ] Worklog created and committed with `jj commit`.


## Follow-up — 2026-09-08T11:02:27Z

Implement authentic Symbolics UX1200 coprocessor boot in the Ivory emulator to achieve working bidirectional interaction with the Front End Processor (FEP). Support firmware loading for the Sun-UX solstice device PROM and FEP kernel, establish the VME life-support communication area, and build a phased FEP testing and interaction suite combining diagnostic probing (modeled on SunOS test.c / test-ivory), automated scripted command execution (modeled on autoboot.c), and interactive terminal streaming.

Working directory: /home/pl/projects/ivory
Integrity mode: development

## Reference Sources & Evidence Base
- Sun-UX life support implementation: genera-original/sun/sun-ux-support/src/ (boot.c, test.c, autoboot.c, cold_x.c, ivory_reset.c, ivory_embed.c, symbolics_characters.h)
- Authentic UX device PROM: genera-original/sun/sun-ux-support/ifep/solstice-device.prom (18,464 words / 92,322 bytes, IFEP promE container)
- Genera 8.3 FEP Operating Kernel: docs/reference/macivory/fep/IFEP-Kernel (49,019 words)
- Genera 8.3 UX Documentation: bitsavers/software/genera_8/Genera_8.3_Software_Installation_Guide_for_UX_Family_Machines.pdf
- Memory Map & Register Specifications: docs/reference/ux1200-hardware-memory-map.md and docs/memory-maps-and-io-spaces.md

## Requirements

### R1. Authentic UX1200 Boot & Firmware Loading
- Configure the emulator under HostPersonality::UX1200 (SystemTypeUX1200S = 0o1012) with authentic VME bus and life support structures.
- Extend ivory-rom and emulator loader to parse and load solstice-device.prom (18,464 words, IFEP promE format) into Boot ROM space (0o777400000) and map IFEP-Kernel above the device PROM boundary.
- Establish the EMB-COMMUNICATION-AREA with magic identifier 'EMBD' (0x44424D45), guest/host status flags, and channel pointers matching Sun-UX life support specifications.

### R2. FEP Diagnostic & Status Probing Harness (Phase 1 Priority)
- Implement an automated diagnostic test harness modeled on test.c (test-ivory):
  - Validates communication area integrity (identifier == 'EMBD', version == 1).
  - Monitors device_prom_reset_request_count transitions to track device PROM progression.
  - Senses fep_status state transitions (HaltedFEPStatus -> RunningFEPStatus) and verifies error/busy flags.
  - Tests memory contention and interrupt responsiveness across simulated VME handshake cycles.

### R3. Autoboot Cold Load Command Execution (Phase 2 Priority)
- Implement scripted queue-driven interaction matching autoboot.c and cold_x.c:
  - Read and decode display output packets from display_output_queue: clsoDrawChar (0000L), clsoSetCursorpos (0001L), clsoClearRestOfLine (0002L), clsoClearRestOfWindow (0003L), clsoLozengedChar (0005L).
  - Inject character keystrokes into keyboard_input_queue via clsoInputChar (0200L) using ASCIItoLispM character translation while respecting !fep_busy and !fep_error.
  - Provide an automated runner capable of executing resident FEP commands (e.g. Show Status, Hello, Set Boot Options) and verifying guest response text.

### R4. Interactive Terminal Streaming (Phase 3 Priority)
- Provide CLI/terminal streaming mode connecting host standard input and standard output to the guest Cold Load queues, allowing live user interaction with the running FEP in terminal mode (--no-gui / PTY).

### R5. Anti-Cheating & Architectural Integrity Invariants
- Adhere strictly to the anti-cheating principles in AGENTS.md:
  - Absolutely no synthetic guest instruction streams, mock bootloaders, or fake command loops.
  - Never overwrite authentic ROM or Kernel entry addresses (0o777400100, KERNEL_RAM_BASE).
  - Absolutely no hardcoded string table injectors to fake FEP prompt output.
  - Assert genuine cycle progression, stack mutations, and authentic bus/queue memory transactions.

## Acceptance Criteria

### Firmware & Life Support Initialization
- [ ] Decodes and loads solstice-device.prom (18,464 words) and IFEP-Kernel without size or offset errors.
- [ ] Initializes EMB-COMMUNICATION-AREA with HostPersonality::UX1200 (0o1012) and 'EMBD' identifier.
- [ ] CPU advances from reset vector 0o777400100 through device PROM initialization into the FEP kernel without encountering illegal memory faults or %halt traps.

### Diagnostic & Status Validation
- [ ] Diagnostic harness successfully verifies communication area fields and monitors device_prom_reset_request_count incrementing during cold boot.
- [ ] Diagnostic harness detects and asserts fep_status == RunningFEPStatus.

### Cold Load Stream & Autoboot Interaction
- [ ] Guest CPU successfully locates cold_load_channel and populates display_output_queue and keyboard_input_queue.
- [ ] Headless runner captures output characters emitted via clsoDrawChar (0000L) and decodes ASCII text lines.
- [ ] Scripted runner injects FEP commands via clsoInputChar (0200L) and confirms expected FEP prompt feedback.

### Automated Test Suite
- [ ] All new tests run non-interactively and pass cleanly under cargo test --workspace.
- [ ] Existing MacIvory, XL1200, and instruction unit tests suffer no regressions.

## 2026-09-08T15:08:12Z

Implement "debugger on halt" behavior in xl1200-emu, and use this diagnostic facility to resolve why attempting to run UX1200 emulation halts early (at cycle 19-20 / 0o777553163), enabling the emulator to progress through FEP initialization all the way to autoboot and attempt loading the Genera world from the attached disk.

Working directory: /home/pl/projects/ivory
Integrity mode: development

## Requirements

### R1. Debugger on Halt Facility
- When the guest CPU encounters an unhandled halt condition (such as sequencer errors, %halt, unsupported macroinstructions, unhandled traps, or uninitialized memory fetches), the emulator must automatically intercept the halt and drop into the interactive debugger REPL rather than abruptly exiting.
- Add a --debugger-on-halt CLI flag (and default behavior in interactive/terminal modes) that prints a diagnostic summary (faulting PC, instruction, stack pointer, frame pointer, TOS) and hands control to the REPL.
- Ensure that batch test execution without interactive input handles halts cleanly with descriptive error messages or post-mortem state capture.

### R2. Diagnose & Resolve UX1200 Early Halt
- Investigate the root cause of the early halt at cycle 19-20 (0o777553163, where instruction fetch hits uninitialized DataType::Null).
- Determine why the PC is executing words sequentially through the data table at 0o777553140:
  - Analyze whether the table starting at 0o777553140 contains dispatch addresses, function pointers, or data constants that the reset routine or life support was expected to read rather than execute sequentially.
  - Check whether the reset vector or entry point offset in solstice-device.prom / IFEP-Kernel should branch to an authentic executable code block or whether a calling convention/dispatch mechanism was missed.
  - Cross-reference Genera 8.3 sources (genera-original/sun/sun-ux-support/src/ and genera-original/sys.sct/) for the authentic Sun-UX / Solstice boot entry point protocol.
- Resolve the execution path so the CPU cleanly executes through authentic FEP initialization without hitting sequencer halt barriers.

### R3. Progression Through Autoboot & World Loading
- Verify that with life-support channels active (ColdLoad, Disk, HostFile, SCSI), the FEP progresses to the cold load console prompt (FEP> ) and executes the autoboot command sequence.
- Ensure the disk channel and SCSI interface properly serve requests from the MacIvory disk image (macivory/MacIvory_Virginal_9GB.img) so that the FEP can read FEP files / overlays and attempt loading the Genera world (.vlmf or .ilod).

## Acceptance Criteria

### Interactive Diagnostics
- [ ] Running with --debugger-on-halt intercepts any unexpected CPU halt or sequencer exception, displays the faulting instruction/PC/stack, and opens the interactive debugger REPL.
- [ ] Debugger REPL allows inspecting registers (r), stepping (s), dumping memory (m), and disassembling (u).

### UX1200 Execution Continuity
- [ ] xl1200-emu --ux1200 stepping progresses past cycle 20 without halting on uninitialized Null or unexpected data table fetches.
- [ ] Authentic FEP binary stepping demonstrates valid PC advancement, stack mutations, and communication area interaction matching Sun-UX life support protocols.

### Cold Load & Autoboot Verification
- [ ] The emulator reaches the interactive FEP Cold Load prompt (FEP> ) in terminal streaming mode (--no-gui).
- [ ] When autoboot commands (or --send-command) are executed, the FEP initiates disk reads from macivory/MacIvory_Virginal_9GB.img to locate boot files and attempt world loading.

### Test & Regression Suite
- [ ] All new tests and regression suites pass cleanly under ./scripts/test_1gb.sh within the 1GB host memory ceiling.
- [ ] No synthetic guest code, fake prompt emitters, or mock bootloaders are used (strictly adhering to AGENTS.md § 6).

## Follow-up — 2026-09-08T15:23:21Z

User Guidance: Note that "l-system", "l-sys", "l-compiler" refer to 3600-series machines (36-bit L-machine), NOT Ivory. For Ivory architecture (40-bit tagged), always use the "i-" subsystems such as "i-sys", "i-compiler", "i-system", etc. Do not reference or confuse 3600/L-machine files for Ivory hardware behavior.

## Pause Directive — 2026-09-08T15:48:21Z

User Directive: PAUSE EXECUTION IMMEDIATELY at the closest clean opportunity. The user needs the subscription quota for other tasks. Finish and commit any in-flight changes for Milestone 2, terminate background cron jobs and subagents, write a clear soft handoff report in the workspace, and pause all activities until resumed.

## 2026-10-14T00:19:16Z

Advance the Symbolics Ivory emulator (`xl1200-emu`) through Phases 1 and 2 of the roadmap toward a usable Symbolics Lisp Machine running unmodified Genera 8.3: stabilize the UX1200 Solstice (`--ux1200`, primary) and MacIvory (`--macivory`, secondary) boot and storage pipelines, execute authentic FEP `.flod` overlays from the FEP filesystem, and execute `Load World` (`.ilod`) and `Start` to transition from the Front End Processor into Genera.

Working directory: /home/pl/projects/ivory
Integrity mode: development

## Reference Material & Verification Resources

Before modifying any code, all agents must read and adhere to:
- [`AGENTS.md`](file:///home/pl/projects/ivory/AGENTS.md): Repository rules, Nix development environment (`nix develop --command ...`), Jujutsu VCS rules (`jj --no-pager`), 1 GB host memory limit (`./scripts/test_1gb.sh`), and **Section 6 (Strict Prohibition of Synthetic Guest Code & Mock Execution)**.
- [`docs/DEVELOPER_GUIDE.md`](file:///home/pl/projects/ivory/docs/DEVELOPER_GUIDE.md): Master architectural invariants (40-bit words, 5-byte EPROM packing, fullword `:start-call` vs packed halfwords, `CdrCode::Jump` sequencing, PHT paging, and life-support channels).
- [`.agents/ATTEMPT_HISTORY.md`](file:///home/pl/projects/ivory/.agents/ATTEMPT_HISTORY.md): Master chronicle of past campaigns, gate verification logs, and the catalog of dead ends and anti-patterns to avoid.
- Forensic specifications in [`docs/reference/specs/`](file:///home/pl/projects/ivory/docs/reference/specs/):
  - [`ux1200_cycle20_halt_analysis.md`](file:///home/pl/projects/ivory/docs/reference/specs/ux1200_cycle20_halt_analysis.md)
  - [`macivory_world_load_apm_spec.md`](file:///home/pl/projects/ivory/docs/reference/specs/macivory_world_load_apm_spec.md)
  - [`fep_filesystem_spec.md`](file:///home/pl/projects/ivory/docs/reference/specs/fep_filesystem_spec.md)
  - [`ux1200_life_support_spec.md`](file:///home/pl/projects/ivory/docs/reference/specs/ux1200_life_support_spec.md)
  - [`solstice_prom_loader_spec.md`](file:///home/pl/projects/ivory/docs/reference/specs/solstice_prom_loader_spec.md)
- Primary ground truth sources:
  - Alpha VLM implementation: [`linux-vlm/alpha-emulator/`](file:///home/pl/projects/ivory/linux-vlm/alpha-emulator/) and [`linux-vlm/stub/`](file:///home/pl/projects/ivory/linux-vlm/stub/)
  - Genera 8.3 system sources: [`genera-original/sys.sct/`](file:///home/pl/projects/ivory/genera-original/sys.sct/) (`i-sys/`, `embedding/`, `storage/`, `ifep/`)
  - Sun UX life-support C sources: [`genera-original/sun/sun-ux-support/src/`](file:///home/pl/projects/ivory/genera-original/sun/sun-ux-support/src/)
  - Authentic media assets: [`genera-original/sun/sun-ux-support/ifep/solstice-device.prom`](file:///home/pl/projects/ivory/genera-original/sun/sun-ux-support/ifep/solstice-device.prom), [`genera-original/sys.sct/ifep/`](file:///home/pl/projects/ivory/genera-original/sys.sct/ifep/), [`docs/reference/macivory/fep/Device-PROM`](file:///home/pl/projects/ivory/docs/reference/macivory/fep/Device-PROM), [`docs/reference/macivory/fep/IFEP-Kernel`](file:///home/pl/projects/ivory/docs/reference/macivory/fep/IFEP-Kernel), [`macivory/MacIvory_Virginal_9GB.img`](file:///home/pl/projects/ivory/macivory/MacIvory_Virginal_9GB.img), and [`genera-original/worlds/`](file:///home/pl/projects/ivory/genera-original/worlds/).

## Requirements

### R1. UX1200 Solstice & MacIvory Boot Pipeline Stabilization
Resolve the UX1200 early sequencer halt at cycle 20 (`0o777553163`) and harmonize coprocessor reset vector and FEP kernel alignment so both `--ux1200` (primary target) and `--macivory` (secondary target) boot cleanly from their respective authentic PROM and FEP kernel binaries into the interactive FEP command loop without synthetic trampolines or PC overrides.

### R2. Authentic 1280-Byte `DiskChannel` & Partition Mounting
Fix the embedded life-support disk subsystem (`EmbDiskChannel`, Channel Type 1) to operate on authentic 1280-byte Ivory disk pages (supporting both 5-byte tagged word pages and 4-byte buffered transfers as specified by command flags), support multi-DAP scatter-gather I/O requests, assert `DiskSignal` in `host_to_guest_signals` upon completion, and support mounting FEP filesystems both from raw FEP partition images and directly from the `FEP0` partition (`0x87d4bb00`) of [`macivory/MacIvory_Virginal_9GB.img`](file:///home/pl/projects/ivory/macivory/MacIvory_Virginal_9GB.img) via streaming file I/O (never reading multi-gigabyte disk images into a flat in-memory `Vec<u8>`).

### R3. FEP Overlay Loading (`.flod`) & World Loading (`.ilod`) into Genera Entry
Enable the guest FEP to read the `FEP0:>` directory, dynamically load `.flod` overlays (such as `I328-LOADERS.FLOD`, `I328-DISK.FLOD`, `I328-DEBUG.FLOD`), and execute the boot sequence (`Hello` / `Load World` of the `.ilod` world image followed by `Start`). Resolve any unimplemented or faulty Ivory macroinstructions, sub-sub-primitives, or address resolution edge cases encountered during `.flod` loading, `.ilod` world map population, and the `Start` transition into Genera execution.

### R4. Strict Architectural Integrity & Resource Containment
Strictly enforce [`AGENTS.md § 6`](file:///home/pl/projects/ivory/AGENTS.md): never synthesize guest instruction streams, never overwrite authentic ROM/kernel entry addresses with mock trampolines, and never inject hardcoded strings (such as `"FEP>"` or file names) into guest memory or console queues. All builds and tests must run via `nix develop --command ./scripts/test_1gb.sh` within the 1 GB host address space limit, and all repository commits must use `jj --no-pager` with a session worklog in `.agents/worklog/`.

## Acceptance Criteria

### Boot & Reset Vector Verification
- [ ] `xl1200-emu --ux1200` and `xl1200-emu --macivory` both advance cleanly from hardware reset (`0o777400100`) into the authentic FEP command loop without hitting the cycle 20 `DataType::Null` sequencer halt or any `call-indirect-non-callable-target` fault.
- [ ] Automated tests verify genuine CPU cycle progression, stack/frame pointer mutations, and cold-load console prompt readiness for both `--ux1200` and `--macivory`.

### Storage & FEP Filesystem Verification
- [ ] `DiskChannel` accurately calculates 1280-byte page offsets, processes multi-DAP scatter-gather transfers, and asserts `DiskSignal` in `host_to_guest_signals`.
- [ ] Mounting [`macivory/MacIvory_Virginal_9GB.img`](file:///home/pl/projects/ivory/macivory/MacIvory_Virginal_9GB.img) (or a partition slice) via streaming file I/O locates the `FEP0` partition at `0x87d4bb00` and allows the guest FEP to read the 27-entry root directory (`FEPD` at DPN 65) and file extents without exceeding the 1 GB host memory limit.

### Overlay (`.flod`) & World Load (`.ilod`) Execution
- [ ] Driving the interactive FEP console to load `.flod` overlays (`I328-LOADERS.FLOD`) succeeds through genuine guest CPU execution and `DiskChannel` DMA transfers.
- [ ] Executing `Load World` (or `Hello.boot`) loads `.ilod` world pages into guest memory/PHT and `Start` transitions the emulator into Genera execution with zero synthetic guest instructions or mock responses.

### Test Suite & Anti-Cheating Audit
- [ ] `nix develop --command ./scripts/test_1gb.sh` passes 100% of existing and newly added unit, integration, and end-to-end tests with exit code 0 under `prlimit --as=1GB`.
- [ ] Static and dynamic anti-cheating audits confirm zero hardcoded prompt/command string emitters and zero synthetic guest code in integration/platform tests.
