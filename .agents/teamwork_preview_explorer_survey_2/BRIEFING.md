# BRIEFING — 2026-09-05T01:57:00Z

## Mission
Survey R2: Embedded Life-Support Handshake & Memory Mapping (embCommunicationArea, FEP reset handling, virtual device channels, Device-PROM and IFEP-Kernel memory mapping).

## 🔒 My Identity
- Archetype: Explorer
- Roles: read-only investigation, analysis, synthesis
- Working directory: /home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_2
- Original parent: 50416c9b-bc18-4f33-9caa-f0ad14bfa549
- Milestone: Survey R2 (Life-Support & Memory Mapping)

## 🔒 Key Constraints
- Read-only investigation — do NOT implement / modify source code
- Files for content delivery; messages for coordination
- Document full findings in survey_report.md and completion handoff in handoff.md
- Adhere to Jujutsu --no-pager rule

## Current Parent
- Conversation ID: 50416c9b-bc18-4f33-9caa-f0ad14bfa549
- Updated: 2026-09-05T01:50:00Z

## Investigation State
- **Explored paths**:
  - `crates/xl1200-emu/src/macivory.rs`, `src/bus.rs`, `src/cpu.rs`, `src/main.rs`, `src/debugger.rs`, `src/trace.rs`
  - `crates/xl1200-emu/src/life_support/` (`mod.rs`, `comm_area.rs`, `cold_load.rs`, `queue.rs`, `console.rs`, `disk.rs`, `host_file.rs`)
  - `crates/ivory-core/src/types.rs`, `instruction.rs`, `address.rs`
  - `docs/DEVELOPER_GUIDE.md`, `docs/macivory-vs-xl1200-fep.md`, `docs/boot-rom.md`, `docs/fep-rom-structure.md`, `docs/function-calling-and-stacks.md`
  - `docs/reference/macivory/substrate/` (`embed.h`, `IFEP.c`, `Ivory.c`, `Ivory.h`, `reset.c`, `Cold-Load.c`, `Hardware-Init.c`)
  - `linux-vlm/life-support/embed.h`, `linux-vlm/c-emulator/emulator.c`, `linux-vlm/alpha-emulator/ifunfull.as`, `ifuncom1.s`
  - `og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~`, `og2/combined-release/sys.sct/embedding/`
- **Key findings**:
  1. `embCommunicationArea` shared memory protocol is located at octal `0o001011000` (`0x41200`). Slot layout in `comm_area.rs` mostly matches `embed.h`, but contains deviations: slot 41 (`CONSOLE_CHANNEL`) overwrites `signal_interrupt_vector`; `guest_status` is at slot 46 in emulator instead of private host offset 58.
  2. In `ColdLoadChannel`: `display_width` and `display_height` are defined in PIXELS ($640 \times 384$ for 80x24), but `cold_load.rs` sets them to 80 and 24 (cells). Also `cold_load.rs` parses display queue opcodes as `(word >> 16) & 0xFFFF` instead of `(word >> 24) & 0xFF`, and cursor coordinates as 8-bit instead of 12-bit x, y.
  3. Reset handshake: `ResetRequest::FEPReset` (-1) requires resetting channel queues (`ResetColdLoadChannel`, etc.) and acknowledging with `reset_request = 0` and `guest_status = RunningGuestStatus`.
  4. Memory mapping: `Device-PROM` (17,120 words) is mapped at `0o777400000`..`0o777441337`. `IFEP-Kernel` (49,019 words) is overlaid in RAM immediately above `Device-PROM` at `0o0777441340`.
  5. Critical CPU execution bug causing zero execution at cycle 470: `CallCompiled*` instructions (`0o50..=0o57`) are `StartCall` instructions that open a stack frame and set `CONTINUATION`, but DO NOT jump immediately on `CdrCode::Jump`! Immediate jumping branched into data tables and caused the CPU to run into unmapped zeroes.
- **Unexplored areas**: None for R2.

## Key Decisions Made
- Fully documented the memory map, channel structures, reset handshake state machine, and discrepancy inventory.
- Preparing comprehensive `survey_report.md` and 5-component `handoff.md`.

## Artifact Index
- `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_2/DISPATCH.md` — Task assignment
- `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_2/BRIEFING.md` — Situational awareness
- `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_2/progress.md` — Progress tracker
- `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_2/survey_report.md` — Comprehensive survey report
- `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_2/handoff.md` — Final handoff
