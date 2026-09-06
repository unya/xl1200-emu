# BRIEFING — 2026-09-06T10:12:35Z

## Mission
Specification Mining for Ivory Macroinstruction Groups 5 through 8 (Instance Variables/CLOS, Bignum & Extended Arithmetic, Function Calling & Non-Local Exits, Physical Word Bitfields) and gap analysis against the existing emulator.

## 🔒 My Identity
- Archetype: spec-miner
- Roles: Teamwork specialist, Specification Miner
- Working directory: /home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_macro_g5_g8
- Original parent: 4c9ff890-1e5a-4a5f-92cd-cb13b11f2d7a
- Milestone: Full Ivory Macroinstruction Set Coverage (Follow-up 2026-09-06T10:10:35Z)

## 🔒 Key Constraints
- Do NOT implement anything — read-only discovery and specification mining
- Probe authoritative sources: og2 opdef.lisp, linux-vlm alpha-emulator, crates/xl1200-emu, crates/ivory-core
- Enumerate every opcode in Groups 5-8 with exact values (octal/hex/decimal), instruction formats, operand modes, stack effects, trap/fault conditions
- Deliver comprehensive report to report.md and handoff to handoff.md, communicate via send_message
- No ArtifactMetadata when writing to workspace files

## Current Parent
- Conversation ID: 4c9ff890-1e5a-4a5f-92cd-cb13b11f2d7a
- Updated: not yet

## Task Summary
- **What to build**: Comprehensive specification mining report (`report.md`) and handoff report (`handoff.md`) covering Groups 5, 6, 7, 8
- **Success criteria**: Every opcode in Groups 5-8 identified, documented with exact numbers, formats, operand modes, stack effects, faults, cross-referenced with codebase, with Rust implementation guidance
- **Interface contracts**: `og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~`, `linux-vlm/alpha-emulator/`
- **Code layout**: `crates/ivory-core/src/instruction.rs`, `crates/xl1200-emu/src/subprimitives/`, `crates/xl1200-emu/src/cpu.rs`

## Key Decisions Made
- Prioritize OpenGenera 2.0 `opdef.lisp.~103~` and VLM assembly in `linux-vlm/alpha-emulator/` as primary ground truth.
- Completed specification mining and gap analysis for Groups 5-8: identified 31 total opcodes across the 4 groups (28 missing, 3 already implemented). Detailed report written to `report.md` and handoff written to `handoff.md`.

## Artifact Index
- `/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_macro_g5_g8/DISPATCH.md` — Inbound dispatch records
- `/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_macro_g5_g8/BRIEFING.md` — Situational awareness
- `/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_macro_g5_g8/progress.md` — Liveness and progress heartbeat
- `/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_macro_g5_g8/report.md` — Comprehensive specification mining report
- `/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_macro_g5_g8/handoff.md` — 5-component handoff report
