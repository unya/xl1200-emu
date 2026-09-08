# BRIEFING — 2026-09-08T15:39:00Z

## Mission
Diagnose and resolve the UX1200 early halt (cycle 19-20 / 0o777553163) by fixing the reset vector calculation in `cpu.rs` and creating a comprehensive test suite.

## 🔒 My Identity
- Archetype: implementer
- Roles: implementer, qa, specialist
- Working directory: /home/pl/projects/ivory/.agents/teamwork_preview_worker_v6_m2
- Original parent: 42270162-9396-4973-a9e7-dde6e0be069e
- Milestone: M2 - UX1200 Early Halt Resolution

## 🔒 Key Constraints
- Exclusive write ownership: `crates/xl1200-emu/src/cpu.rs` and `crates/xl1200-emu/tests/ux1200_early_halt_tests.rs` (plus agent metadata files in working dir).
- No cheating: genuine implementations only, no hardcoded results or mock trampolines.
- Run tests under Nix devshell: `nix develop --command cargo test` / `./scripts/test_1gb.sh`.
- Use `--no-pager` for all jujutsu commands.

## Current Parent
- Conversation ID: 42270162-9396-4973-a9e7-dde6e0be069e
- Updated: 2026-09-08T15:39:00Z

## Task Summary
- **What to build**: Fix the reset vector calculation in `crates/xl1200-emu/src/cpu.rs` by removing the double-offset addition `+ (bus.rom.word_count() as u32)`. Ensure UX1200 steps past cycle 20 without hitting the static type descriptor table or halting on uninitialized `Null`. Create comprehensive integration test suite `crates/xl1200-emu/tests/ux1200_early_halt_tests.rs`.
- **Success criteria**: Stepping `xl1200-emu --ux1200` executes past cycle 20 cleanly; all tests pass under `test_1gb.sh` within 1GB host memory ceiling.
- **Interface contracts**: `PROJECT.md`
- **Code layout**: `PROJECT.md`

## Key Decisions Made
- Use authentic Boot ROM virtual address resolution (`Address::BOOT_ROM_START + target_idx`) without adding ROM word count.

## Artifact Index
- `.agents/teamwork_preview_worker_v6_m2/DISPATCH.md` — Assignment and dispatch instructions
- `.agents/teamwork_preview_worker_v6_m2/BRIEFING.md` — Agent state and situational awareness
- `.agents/teamwork_preview_worker_v6_m2/progress.md` — Progress tracker and heartbeat
- `.agents/teamwork_preview_worker_v6_m2/changes.md` — Change log for M2
- `.agents/teamwork_preview_worker_v6_m2/handoff.md` — Final handoff report

## Change Tracker
- **Files modified**: none yet
- **Build status**: not yet run
- **Pending issues**: none

## Quality Status
- **Build/test result**: pending
- **Lint status**: pending
- **Tests added/modified**: pending

## Loaded Skills
- None
