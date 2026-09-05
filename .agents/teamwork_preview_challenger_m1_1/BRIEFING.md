# BRIEFING — 2026-09-05T02:18:09Z

## Mission
Adversarially verify and stress-test Milestone 1 CPU instruction pipeline changes in crates/xl1200-emu/src/cpu.rs, run verification oracles, and issue an empirical verdict.

## 🔒 My Identity
- Archetype: EMPIRICAL CHALLENGER
- Roles: critic, specialist
- Working directory: /home/pl/projects/ivory/.agents/teamwork_preview_challenger_m1_1
- Original parent: 50416c9b-bc18-4f33-9caa-f0ad14bfa549
- Milestone: Milestone 1 (CPU Pipeline & Function Dispatch)
- Instance: 1 of 1

## 🔒 Key Constraints
- Review-only — do NOT modify implementation code
- Run verification tests and harnesses yourself
- Empirical standard: bugs count only if reproduced empirically
- State explicit verdict (APPROVE or REJECT) in handoff.md

## Current Parent
- Conversation ID: 50416c9b-bc18-4f33-9caa-f0ad14bfa549
- Updated: 2026-09-05T02:18:09Z

## Review Scope
- **Files to review**: `crates/xl1200-emu/src/cpu.rs`
- **Interface contracts**: `PROJECT.md` Section "Interface Contracts" (CPU ↔ Memory Bus)
- **Review criteria**: Correctness of fullword calls, 2-word stack frame handling, strict NIL truthiness, branch pop alignment, cycle stepping stability, absence of regressions

## Key Decisions Made
- Initialized empirical review and adversarial stress-testing plan.
- Constructed comprehensive adversarial test harness `crates/xl1200-emu/tests/m1_adversarial_tests.rs`.
- Confirmed strict NIL truthiness (`is_nil`) across all 64 data types and branch condition inverted behavior.
- Confirmed branch pop matrix alignment across all 16 branch instructions.
- Discovered and empirically reproduced Critical Defect: `ReturnSingle` and `ReturnMultiple` corrupt return PC on nested call stacks (depth >= 2) by prioritizing and failing to restore `reg::CONTINUATION`.
- Issuing explicit verdict: `REJECT` due to critical regression in nested function calls.

## Artifact Index
- `.agents/teamwork_preview_challenger_m1_1/DISPATCH.md` — Assignment instructions
- `.agents/teamwork_preview_challenger_m1_1/BRIEFING.md` — Persistent state and working memory
- `.agents/teamwork_preview_challenger_m1_1/progress.md` — Heartbeat and step tracking
- `.agents/teamwork_preview_challenger_m1_1/handoff.md` — Final handoff report with verdict
- `crates/xl1200-emu/tests/m1_adversarial_tests.rs` — Empirical test harness reproducing defects

## Attack Surface
- **Hypotheses tested**:
  - Fullword call sequential advancing: PASSED (advances `PC.address + 1, Phase::Even` regardless of `CdrCode::Jump`).
  - Strict NIL truthiness across all 64 data types: PASSED (only `DataType::Nil` is falsy).
  - Branch pop matrix (16 opcodes): PASSED (matches `ibranchcond` microcode specification).
  - Standalone cycle stepping: PASSED (500, 1000, 2000 cycles completed).
  - Single-level function calls: PASSED.
  - Nested function calls (depth >= 2): FAILED (CRITICAL: return PC is corrupted, jumping repeatedly into callee instead of caller).
  - ValueDisposition::Effect: FAILED (unconditionally pushes return value to caller stack).
- **Vulnerabilities found**:
  - `cpu.rs:936-944, 969-977`: `RETURN_SINGLE` and `RETURN_MULTIPLE` prioritize stale `reg::CONTINUATION` over stack frame header `ret_cont` and fail to restore caller's continuation, causing return address loops on nested calls.
  - `cpu.rs:953`: `RETURN_SINGLE` unconditionally pushes return value even when caller requests `ValueDisposition::Effect`.
  - `cpu.rs:495`: `ENTRY_REST_*` hardcodes `supplied = 0`.
- **Untested angles**: Full Genera GC traps, bignum arithmetic overflows.

## Loaded Skills
- None
