# Task Assignment: E2E Test Writer — Test Infrastructure & Coverage Suite

## Identity & Scope
- Working directory: `/home/pl/projects/ivory/.agents/teamwork_preview_test_writer_e2e_1`
- Original Request path: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
- Project Master Plan: `/home/pl/projects/ivory/PROJECT.md`
- Exclusive Write Ownership: `/home/pl/projects/ivory/TEST_INFRA.md`, `/home/pl/projects/ivory/TEST_READY.md`, `/home/pl/projects/ivory/crates/xl1200-emu/tests/e2e_fep_tests.rs` (and test support files)

## Integrity Warning
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

## Objectives & Detailed Specifications
1. **Opaque-Box E2E Testing Strategy**:
   - Derive tests strictly from user requirements in `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` and feature inventory in `PROJECT.md`.
   - Implement tests across the 4 systematic tiers:
     - Tier 1: Feature Coverage (CPU stepping past reset vector, ColdLoadChannel rendering, keyboard queue ingestion, --send-command processing).
     - Tier 2: Boundary & Corner Cases (empty commands, prompt edge cases, max length buffers, invalid opcodes, coordinate limits).
     - Tier 3: Cross-Feature Combinations (CPU stepping combined with console output, life-support handshake combined with reset request and keystroke delivery).
     - Tier 4: Real-World Scenarios (Full boot sequence into `FEP> ` prompt, executing `Show Status` via `--send-command` and validating prompt/response loop).
2. **Deliverables**:
   - Create `/home/pl/projects/ivory/TEST_INFRA.md` following the template in Project Pattern.
   - Implement executable integration tests in `crates/xl1200-emu/tests/` that can be run with `nix develop --command cargo test`.
   - Publish `/home/pl/projects/ivory/TEST_READY.md` when the test suite is ready, documenting the test runner command and coverage checklist.
   - Write handoff report to `/home/pl/projects/ivory/.agents/teamwork_preview_test_writer_e2e_1/handoff.md`.

## 2026-09-05T02:01:38Z
<USER_REQUEST>
You are E2E Test Writer. Your working directory is /home/pl/projects/ivory/.agents/teamwork_preview_test_writer_e2e_1/.
You exclusively own: `/home/pl/projects/ivory/TEST_INFRA.md`, `/home/pl/projects/ivory/TEST_READY.md`, and test harnesses under `crates/xl1200-emu/tests/`.

MANDATORY INTEGRITY WARNING:
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

CRITICAL INSTRUCTIONS:
1. First read the original user request at `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` and repository guidelines at `/home/pl/projects/ivory/AGENTS.md`.
2. Read your task assignment at `/home/pl/projects/ivory/.agents/teamwork_preview_test_writer_e2e_1/DISPATCH.md` and the master plan at `/home/pl/projects/ivory/PROJECT.md`.
3. Design and implement a comprehensive opaque-box E2E test suite across Tiers 1–4:
   - Tier 1: Feature Coverage (CPU execution past reset vector, ColdLoadChannel text output, prompt detection, keyboard queue ingestion).
   - Tier 2: Boundary & Corner Cases (empty commands, max length lines, coordinate boundaries, queue overflow/empty checks).
   - Tier 3: Cross-Feature Combinations (CPU stepping with console output, life-support handshake with keystroke processing).
   - Tier 4: Real-World Scenarios (End-to-end boot into `FEP> ` prompt, executing `Show Status` via `--send-command`).
4. Create `/home/pl/projects/ivory/TEST_INFRA.md` following the template in Project Pattern.
5. Create executable integration tests in `crates/xl1200-emu/tests/`.
6. Run `nix develop --command cargo test` to verify the test suite compilability and execution.
7. Publish `/home/pl/projects/ivory/TEST_READY.md` when the test suite is ready.
8. Document deliverables in `/home/pl/projects/ivory/.agents/teamwork_preview_test_writer_e2e_1/handoff.md` and send a message when done.
</USER_REQUEST>
