# BRIEFING — 2026-09-05T03:33:30Z

## Mission
Investigate MacIvory host substrate C code, bootloader, memory mapping, and FEP kernel entry mechanisms to enable authentic execution past Device-PROM into IFEP-Kernel.

## 🔒 My Identity
- Archetype: explorer
- Roles: [explorer, reverse-engineering, substrate-investigation]
- Working directory: /home/pl/projects/ivory/.agents/teamwork_preview_explorer_fep_substrate
- Original parent: 50416c9b-bc18-4f33-9caa-f0ad14bfa549
- Milestone: MacIvory Substrate C Code & FEP Kernel Entry Investigation

## 🔒 Key Constraints
- Read-only investigation — do NOT implement
- Do NOT modify source code files (only agent files in our directory)
- Rigorous evidence chain with file paths and line numbers
- Follow 5-component handoff report structure

## Current Parent
- Conversation ID: 50416c9b-bc18-4f33-9caa-f0ad14bfa549
- Updated: 2026-09-05T03:33:30Z

## Investigation State
- **Explored paths**:
  - `docs/reference/macivory/substrate/` (`embed.h`, `embed.c`, `reset.c`, `Cold-Load.c`, `IFEP.c`, `Ivory.c`, `Ivory.h`, `Hardware-Init.c`, `Basic-Support.c`)
  - `docs/reference/macivory/fep/Device-PROM` and `IFEP-Kernel`
  - `crates/xl1200-emu/src/cpu.rs`, `bus.rs`, `macivory.rs`, `life_support/`
- **Key findings**:
  - `Device-PROM` (17,120 words at `0o777400000`) and `IFEP-Kernel` (49,019 words at `0o777441340`) form a contiguous 66,139-word memory map ending at `0o777601132`.
  - Cause of Cycle 116 Halt: `CallIndirect` / `IndirectPrefetch` at cycle 115 (`0o0777435552`) has `word.cdr() == CdrCode::Jump`, signifying a zero-argument jump/tail call. In `cpu.rs`, it erroneously advanced PC to `current_pc.address + 1` (`0o0777435553`), falling into `Halt`.
  - Fixing `cpu.rs` to branch to `entry_addr` (`0o777401000`) allows execution to continue into `0o777401400` and reach `0o777401414` (`[CALL IndirectPrefetch cdr=Jump] target=0o0076144002 (0x00f8c802)`), which directly enters `IFEP-Kernel` at `0o777544002` (34,082 words into the kernel).
  - Life-support structures (`brcEmbCommAreaAddress` at `0o777400000`, `embCommunicationArea` at `0o001011000`, `ColdLoadChannel` at `0o001012000`) and handshake (`FEPResetRequest` resetting channels) verified.
- **Unexplored areas**: None within the scope of this investigation.

## Key Decisions Made
- Fully documented the exact root cause, call chains, memory layouts, and remediation patch in `substrate_report.md` and `handoff.md`.

## Artifact Index
- `.agents/teamwork_preview_explorer_fep_substrate/DISPATCH.md` — Assignment and parent guidance
- `.agents/teamwork_preview_explorer_fep_substrate/BRIEFING.md` — Persistent memory
- `.agents/teamwork_preview_explorer_fep_substrate/progress.md` — Heartbeat log
- `.agents/teamwork_preview_explorer_fep_substrate/substrate_report.md` — Comprehensive investigation report
- `.agents/teamwork_preview_explorer_fep_substrate/handoff.md` — 5-component handoff report
