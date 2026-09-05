# Dispatch Log

## 2026-09-05T01:49:07Z

You are the Project Orchestrator for the following mission.

Your working directory is: /home/pl/projects/ivory/.agents/orchestrator_1
Project root: /home/pl/projects/ivory
Original user request file: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md

Please review /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md and /home/pl/projects/ivory/AGENTS.md.
Follow all repository rules, worklog conventions (.agents/worklog/), task tracking (.agents/todos/), and Jujutsu version control conventions (always --no-pager).

Mission:
Implement and verify end-to-end execution of the Symbolics Ivory CPU emulator past the reset vector into the Front End Processor (FEP) prompt (`FEP> `) in Coprocessor Mode (MacIvory / UX1200), ensuring bidirectional interaction with the Cold Load Console text grid and keyboard input queue.

Requirements:
- R1. CPU Instruction Execution & Function Dispatch: Execute instructions from reset vector (`0o777400100`) through the bootloader sequence into the FEP kernel (`IFEP-Kernel`). Handle packed halfword instructions, fullword calls, branch instructions with correct truthiness evaluation, stack frame management, and extended macroinstructions (`LDB`, `DPB`, `CoprocessorRead`, `CoprocessorWrite`).
- R2. Embedded Life-Support Handshake & Memory Mapping: Service `embCommunicationArea` shared memory protocol at `0o001011000`. Respond to FEP reset requests (`ResetRequest::FEPReset` / `GuestStatus::Running`), initialize virtual device channel linked list, and map `Device-PROM` (17,120 words) and `IFEP-Kernel` (49,019 words) into bus address space.
- R3. Cold Load Console Drawing & Keyboard Queue Interaction: Process guest drawing opcodes on `ColdLoadChannel` (Type 6) to render text output into terminal grid (80x24 cells) including startup messages and interactive prompt (`FEP> `). Receive keystrokes into `keyboard_input_queue` and verify that injected commands (e.g. `Show Status`) are accepted and processed.

Verification Resources:
- `nix develop --command cargo test`
- `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui`
- `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui`
- Reference files: `docs/DEVELOPER_GUIDE.md`, `docs/macivory-vs-xl1200-fep.md`, `docs/reference/macivory/substrate/`, `og2/combined-release/sys.sct/`

Acceptance Criteria:
- All workspace tests pass without regressions.
- CPU stepping past reset vector executes beyond initial PROM code into FEP kernel without halting on illegal opcodes or corrupting stack frames.
- ColdLoadChannel receives drawing opcodes and renders FEP banner/prompt (`FEP> `) to the terminal grid.
- Injected keyboard commands via `--send-command` are consumed from `keyboard_input_queue` by FEP command loop.

Maintain your BRIEFING.md and progress.md in your working directory (/home/pl/projects/ivory/.agents/orchestrator_1/).
When your work is complete and verified, report completion back to the Sentinel.

## 2026-09-05T02:37:47Z

Architectural Note from User / Host (appended to ORIGINAL_REQUEST.md):
Remember that the Macintosh host (Motorola 68020/68030/68040) is strictly Big-Endian, while Ivory itself has little-endian quirks:
1. Instruction sequencing is Little-Endian: Even halfword (bits <17:0>) executes first, then Odd halfword (bits <35:18>) executes second.
2. In physical Boot EPROMs, the 16-bit reset vector at word 0o100 has its low 16 bits byte-swapped on the physical bus (0x622b -> 0x2b62 in FEP 3.30).
3. The shared memory life-support area (embCommunicationArea) and queues are written by the Mac 68k host as big-endian 32-bit words, where struct bitfields (like fep.status in embed.h) and ColdLoadChannel drawing opcodes ((Command >> 24) & 0xFF) expect the opcode in the high byte (bits 31:24).
Keep this distinction in mind when diagnosing the MacIvory cycle 116 halt and life-support queue structures.

## 2026-09-05T06:56:13Z

Quota has reset. Resume execution on Remediation Round 2 (FEP Kernel reset vector & genuine guest-driven console prompt). Report current state.
