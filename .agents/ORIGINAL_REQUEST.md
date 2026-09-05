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
