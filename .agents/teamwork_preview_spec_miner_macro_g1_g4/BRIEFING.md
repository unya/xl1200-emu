# BRIEFING — 2026-09-06T10:12:21Z

## Mission
Specification Mining for Ivory Macroinstruction Groups 1 through 4 (Logic/Bitwise/Field, BAR/Streaming/Alloc, Type Predicates/Loop, List/Search/Logic Variables).

## 🔒 My Identity
- Archetype: Specification Miner
- Roles: Specification Mining Specialist, Reverse Engineering Analyst
- Working directory: /home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_macro_g1_g4
- Original parent: 4c9ff890-1e5a-4a5f-92cd-cb13b11f2d7a
- Milestone: Macroinstruction Specification Mining (Groups 1-4)

## 🔒 Key Constraints
- Specification miner: discover and document features by probing authoritative specification. Do NOT implement anything.
- Ground truth sources: og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~, linux-vlm/alpha-emulator/, crates/ivory-core/src/instruction.rs, crates/xl1200-emu/src/cpu.rs.
- Enumerate every opcode in Groups 1-4 with exact opcode values (octal/hex/decimal), instruction format, operand modes, stack effects, trap/fault conditions.
- Probe ALL discovered features in the assigned groups and any related features discovered.
- Cross-reference with instruction.rs and cpu.rs.
- Write report.md and handoff.md in working directory.
- Send results back to orchestrator via send_message.

## Current Parent
- Conversation ID: 4c9ff890-1e5a-4a5f-92cd-cb13b11f2d7a
- Updated: 2026-09-06T10:12:21Z

## Task Summary
- **What to build**: Comprehensive specification mining report for Macroinstruction Groups 1 through 4.
- **Success criteria**: All opcodes in Groups 1-4 documented with exact values, formats, stack effects, traps, gap analysis against instruction.rs and cpu.rs, and Rust implementation contracts.
- **Interface contracts**: opdef.lisp.~103~, linux-vlm/alpha-emulator/, instruction.rs, cpu.rs
- **Code layout**: .agents/teamwork_preview_spec_miner_macro_g1_g4/

## Key Decisions Made
- Discovered and fully documented all 53 opcode variations across Groups 1-4 from authoritative Symbolics Genera and VLM emulator sources.
- Verified that `instruction.rs` has opcode constants, but `cpu.rs` is missing 50 of them and has bogus stubs for `BLOCK_READ`/`BLOCK_WRITE` that ignore `IvoryCpu.bar` registers.
- Synthesized full report in `report.md`.

## Artifact Index
- DISPATCH.md — Assignment dispatch record
- BRIEFING.md — Situational awareness
- progress.md — Liveness heartbeat and step tracking
- report.md — Comprehensive specification mining report
- handoff.md — 5-component handoff report
