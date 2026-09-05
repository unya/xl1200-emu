# BRIEFING — 2026-09-05T14:46:00Z

## Mission
Investigate Milestone 2 (Coprocessor Control Registers & Signal Synchronization) across emulator CPU, life support, shared memory, and guest CPU execution.

## 🔒 My Identity
- Archetype: explorer
- Roles: investigation, synthesis
- Working directory: /home/pl/projects/ivory/.agents/teamwork_preview_explorer_coproc_signals
- Original parent: 21e1df90-4b98-4fb9-8a47-3eed6d1f3a73
- Milestone: Milestone 2 (Coprocessor Control Registers & Signal Synchronization)

## 🔒 Key Constraints
- Read-only investigation — do NOT implement or modify codebase source files
- No ArtifactMetadata on workspace files
- Output structured analysis report and handoff report in working directory

## Current Parent
- Conversation ID: 21e1df90-4b98-4fb9-8a47-3eed6d1f3a73
- Updated: 2026-09-05T14:46:00Z

## Investigation State
- **Explored paths**:
  - `crates/xl1200-emu/src/cpu.rs` (lines 1046–1072)
  - `crates/ivory-core/src/instruction.rs` (lines 138–145, 260–290)
  - `crates/xl1200-emu/src/life_support/comm_area.rs` (lines 35–95)
  - `crates/xl1200-emu/src/life_support/mod.rs` (lines 280–340)
  - `crates/xl1200-emu/src/life_support/cold_load.rs` (lines 150–170)
  - `crates/xl1200-emu/src/macivory.rs` (lines 450–570)
  - `og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~` (lines 374–375)
  - `og2/combined-release/sys.sct/i-sys/interrupts.lisp.~187~` (lines 706–775)
  - `og2/combined-release/sys.sct/i-sys/sysdf1.lisp.~156~` (lines 644–665)
  - `og2/combined-release/sys.sct/sys2/macro.lisp.~126~` (lines 1746–1753)
  - `docs/reference/macivory/substrate/embed.h` (lines 95–130)
  - `docs/reference/macivory/substrate/embed.c` (lines 67–80, 140–155)
  - `docs/reference/macivory/substrate/Ivory.h` (lines 180–238)
  - `linux-vlm/emulator/externals.c` (lines 30–160, 180–305)
  - `linux-vlm/emulator/interfac.c` (lines 760–770)
  - `linux-vlm/life-support/signals.c` (lines 100–195)
- **Key findings**:
  - Opcodes are `0o156` (COPROCESSOR_READ) and `0o157` (COPROCESSOR_WRITE); `0o170`/`0o171` are `LDB`/`CHAR_LDB`.
  - Signal slots in `embCommunicationArea` are slot 17 (`GUEST_TO_HOST_SIGNALS`) and slot 19 (`HOST_TO_GUEST_SIGNALS`); slot 20 is `LIVE_HOST_TO_GUEST_SIGNALS` and slot 21 is `CHANNEL_TABLE`.
  - Host interrupts are triggered via `%coprocessor-write 0o1010` (`0o1000 + 8`).
  - Current codebase gaps: `cpu.rs` clobbers non-ColdLoad signals with `cur | 1`; `LifeSupportManager::poll` ignores `GUEST_TO_HOST_SIGNALS`; bootloader does not acknowledge/clear `HOST_TO_GUEST_SIGNALS`.
- **Unexplored areas**: None within Milestone 2 scope.

## Key Decisions Made
- Confirmed architectural opcodes and slot offsets based on canonical Lisp and C substrate sources.
- Provided actionable patch sketches for implementers.

## Artifact Index
- DISPATCH.md — Initial dispatch instructions
- progress.md — Heartbeat progress
- report.md — Comprehensive findings
- handoff.md — 5-component handoff report
