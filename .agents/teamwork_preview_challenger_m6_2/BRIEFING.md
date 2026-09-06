# BRIEFING — 2026-09-06T11:11:00Z

## Mission
Empirically challenge worker M6's implementation of Groups 4 and 8 macroinstructions (MEMBER, ASSOC, RGETF, DEREFERENCE, LOGIC_TAIL_TEST, P_LDB, P_TAG_LDB, P_DPB, P_TAG_DPB). Stress-test forwarded/nested locatives, bitfield extractions across odd boundaries, tag byte depositions preserving word data payload, and non-linear search structures. Deliver challenge report and handoff with explicit verdict.

## 🔒 My Identity
- Archetype: empirical-challenger
- Roles: critic, specialist
- Working directory: /home/pl/projects/ivory/.agents/teamwork_preview_challenger_m6_2
- Original parent: 4c9ff890-1e5a-4a5f-92cd-cb13b11f2d7a
- Milestone: M6 (Milestone 6: Instruction Set Completion)
- Instance: 2 of 2 (Focus: Groups 4 & 8)

## 🔒 Key Constraints
- Review-only regarding worker implementation: do NOT modify production implementation code without clear authorization; report findings and failure modes.
- Never trust unverified claims; all challenges must be empirically reproduced via tests.
- Run tests using `nix develop --command cargo test`.
- All agent metadata in `.agents/teamwork_preview_challenger_m6_2/`. No tests or source in `.agents/`.
- Micro-level unit tests for isolated macroinstruction contracts are allowed in test files under `crates/xl1200-emu/tests/`.
- Coordinate via `send_message` with parent `4c9ff890-1e5a-4a5f-92cd-cb13b11f2d7a`.

## Current Parent
- Conversation ID: 4c9ff890-1e5a-4a5f-92cd-cb13b11f2d7a
- Updated: not yet

## Review Scope
- **Files to review**:
  - `crates/xl1200-emu/src/cpu/macroinstructions/mod.rs` (or wherever M6 changes were placed)
  - `crates/xl1200-emu/tests/`
  - `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m6/report.md`
  - `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m6/handoff.md`
  - `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
- **Target Instructions (Groups 4 & 8)**:
  - Group 4: `MEMBER`, `ASSOC`, `RGETF`, `DEREFERENCE`, `LOGIC_TAIL_TEST`
  - Group 8: `P_LDB`, `P_TAG_LDB`, `P_DPB`, `P_TAG_DPB`
- **Review criteria**:
  - Correctness according to Genera/Ivory specs (`opdef.lisp`, `xtranslat.lisp`, `alpha-emulator`)
  - Deeply nested or forwarded locatives
  - Bitfield extractions spanning odd boundaries
  - Tag byte depositions with preservation of word data payload
  - Non-linear search structures, CDR-coding handling, error handling, stack effects

## Key Decisions Made
- [Initial turn: Initializing workspace and reading inputs]

## Artifact Index
- `.agents/teamwork_preview_challenger_m6_2/DISPATCH.md` — Dispatch message
- `.agents/teamwork_preview_challenger_m6_2/BRIEFING.md` — Persistent state and context
- `.agents/teamwork_preview_challenger_m6_2/progress.md` — Liveness and progress tracking
- `.agents/teamwork_preview_challenger_m6_2/challenge_report.md` — Detailed challenge findings and stress tests
- `.agents/teamwork_preview_challenger_m6_2/handoff.md` — Final handoff report

## Attack Surface
- **Hypotheses tested**: [TBD]
- **Vulnerabilities found**: [TBD]
- **Untested angles**: [TBD]

## Loaded Skills
- None explicitly assigned.
