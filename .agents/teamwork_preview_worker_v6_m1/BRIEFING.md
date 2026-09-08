# BRIEFING — 2026-09-08T15:25:12Z

## Mission
Implement Milestone 1: Debugger on Halt Facility in xl1200-emu with rich diagnostic post-mortem summary, CLI flag, safe terminal teardown, non-interactive batch safety, disasm alias "u", CallIndirect halt flag, and automated integration tests.

## 🔒 My Identity
- Archetype: teamwork_preview_worker
- Roles: implementer, qa, specialist
- Working directory: /home/pl/projects/ivory/.agents/teamwork_preview_worker_v6_m1
- Original parent: 42270162-9396-4973-a9e7-dde6e0be069e
- Milestone: M1 (Debugger on Halt Facility)

## 🔒 Key Constraints
- Exclusive write ownership:
  - crates/xl1200-emu/src/debugger.rs
  - crates/xl1200-emu/src/main.rs
  - crates/xl1200-emu/src/cpu.rs
  - crates/xl1200-emu/tests/debugger_on_halt_tests.rs
- Do NOT edit other files.
- Anti-cheating: No fake instructions, mock prompts, or synthetic bootloaders. Genuine CPU progression and state formatting.
- Memory ceiling: Host test memory limit 1GB. Always verify via ./scripts/test_1gb.sh.
- VCS: Jujutsu with --no-pager.

## Current Parent
- Conversation ID: 42270162-9396-4973-a9e7-dde6e0be069e
- Updated: not yet

## Task Summary
- **What to build**:
  1. Add "u" alias to "disasm" | "d" in crates/xl1200-emu/src/debugger.rs.
  2. Implement format_diagnostic_summary(&self, reason: &str) -> String and print_diagnostic_summary(&self, reason: &str) on Debugger in crates/xl1200-emu/src/debugger.rs.
  3. Add --debugger-on-halt CLI flag to Args in crates/xl1200-emu/src/main.rs.
  4. Unified halt interception in execution loop in main.rs:
     - Active if --debugger-on-halt or interactive terminal streaming.
     - Safely teardown raw_guard and stdin_reader before dropping into REPL.
     - Print diagnostic summary.
     - If stdin.is_terminal(), drop into dbg.run_interactive()?.
     - If non-interactive, print notice and exit stepping cleanly.
     - Guard subsequent --send-command stepping against running on halted CPU.
  5. In crates/xl1200-emu/src/cpu.rs:549, set self.state.halted = true; when indirect call target is non-callable.
  6. Comprehensive integration tests in crates/xl1200-emu/tests/debugger_on_halt_tests.rs.
- **Success criteria**:
  - All tests in debugger_on_halt_tests pass.
  - ./scripts/test_1gb.sh passes with zero regressions.
- **Interface contracts**: /home/pl/projects/ivory/PROJECT.md
- **Code layout**: /home/pl/projects/ivory/PROJECT.md § Code Layout

## Key Decisions Made
- Followed design in explorer_v6_debugger analysis.md for diagnostic formatting, terminal guard teardown, and non-interactive detection.
- Formatted 7-word instruction window (3 before, faulting PC, 3 after) and top 8 control stack elements with relative SP offsets.
- Implemented short flag `-H` alongside `--debugger-on-halt`.
- Guarded `--send-command` stepping loops against `dbg.cpu.state.halted`.

## Change Tracker
- **Files modified**:
  - `crates/xl1200-emu/src/debugger.rs`: Added `"u"` alias to disasm, implemented `format_diagnostic_summary` and `print_diagnostic_summary`.
  - `crates/xl1200-emu/src/cpu.rs`: Set `self.state.halted = true;` on non-callable `CallIndirect` target.
  - `crates/xl1200-emu/src/main.rs`: Added `-H, --debugger-on-halt` CLI flag, unified halt interception, RAII terminal teardown, batch TTY safety, guarded `--send-command`.
  - `crates/xl1200-emu/tests/debugger_on_halt_tests.rs`: Comprehensive 9-test integration test suite.
- **Build status**: Pass (cargo test --test debugger_on_halt_tests: 9 passed; ./scripts/test_1gb.sh: 100% passed)
- **Pending issues**: None

## Quality Status
- **Build/test result**: Pass (all workspace tests passing under 1GB memory limit)
- **Lint status**: 0 violations, 0 warnings
- **Tests added/modified**: `crates/xl1200-emu/tests/debugger_on_halt_tests.rs` (9 integration tests)

## Loaded Skills
- None

## Artifact Index
- .agents/teamwork_preview_worker_v6_m1/DISPATCH.md — Assignment instructions
- .agents/teamwork_preview_worker_v6_m1/BRIEFING.md — Working memory index
- .agents/teamwork_preview_worker_v6_m1/progress.md — Liveness heartbeat
- .agents/teamwork_preview_worker_v6_m1/changes.md — Change log
- .agents/teamwork_preview_worker_v6_m1/handoff.md — Handoff report
