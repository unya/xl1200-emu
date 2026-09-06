# BRIEFING — 2026-09-06T11:11:00Z

## Mission
Empirically challenge and stress-test M6 macroinstruction implementations (Groups 1, 3, 4, 8) in ivory-emu.

## 🔒 My Identity
- Archetype: EMPIRICAL CHALLENGER
- Roles: critic, specialist
- Working directory: /home/pl/projects/ivory/.agents/teamwork_preview_challenger_m6_1
- Original parent: 4c9ff890-1e5a-4a5f-92cd-cb13b11f2d7a
- Milestone: M6
- Instance: 1 of 1

## 🔒 Key Constraints
- Strictly empirical: find bugs by writing and executing tests (generators, oracles, stress harnesses)
- Must run verification code via `nix develop --command cargo test`
- Do NOT trust worker's claims or logs
- If cannot reproduce a bug empirically, it does not count
- Must write challenge_report.md and handoff.md with explicit verdict (CONFIRMED or DISPROVEN)
- Send message to parent agent when done

## Current Parent
- Conversation ID: 4c9ff890-1e5a-4a5f-92cd-cb13b11f2d7a
- Updated: 2026-09-06T11:11:00Z

## Review Scope
- **Files to review**:
  - Worker M6 changes (macroinstruction implementations for Groups 1, 3, 4, 8)
  - /home/pl/projects/ivory/.agents/teamwork_preview_worker_m6/report.md
  - /home/pl/projects/ivory/.agents/teamwork_preview_worker_m6/handoff.md
- **Interface contracts**:
  - og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~
  - linux-vlm/emulator/
  - docs/DEVELOPER_GUIDE.md
- **Review criteria**:
  - Shifts: extreme shift counts (+/-31, +/-32, +/-100, etc.)
  - Rotations: circular rotations with large counts
  - StoreConditional: varying CDR codes, tag mismatches, VMA handling
  - TypeMember: boundary masks, member checks
  - LoopIncrementTosLessThan: overflow/underflow boundaries, loop termination

## Key Decisions Made
- [TBD]

## Artifact Index
- /home/pl/projects/ivory/.agents/teamwork_preview_challenger_m6_1/DISPATCH.md
- /home/pl/projects/ivory/.agents/teamwork_preview_challenger_m6_1/progress.md
- /home/pl/projects/ivory/.agents/teamwork_preview_challenger_m6_1/challenge_report.md
- /home/pl/projects/ivory/.agents/teamwork_preview_challenger_m6_1/handoff.md

## Attack Surface
- **Hypotheses tested**: TBD
- **Vulnerabilities found**: TBD
- **Untested angles**: TBD

## Loaded Skills
- None specified by orchestrator
