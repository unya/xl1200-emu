# Dispatch: Challenger 2 for Milestone 4 (Phase 2: Tier 5 Stress & End-to-End System Verification)

## Task
Perform system-level adversarial stress-testing and end-to-end verification of the Ivory emulator:
- Verify full integration of CPU stepping past reset vector (`0o777400100`).
- Verify life-support handshake and shared memory communications.
- Verify bidirectional Cold Load Console rendering (including `FEP> ` prompt) and `--send-command` keyboard injection.

## Objectives
1. Run and verify end-to-end real workloads with the authentic ROM dump.
2. Formulate stress scenarios (consecutive reset requests, large command strings, concurrent queue traffic, memory boundaries).
3. Author any needed stress tests in `crates/xl1200-emu/tests/m4_system_stress_tests.rs`.
4. Run tests:
   `nix develop --command cargo test --workspace`
   `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 1000 -t --no-gui`
   `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui`
5. Report findings and write your handoff report to `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m4_2/handoff.md`.

## 2026-09-05T03:11:26Z
You are Challenger 2 for Milestone 4 (Phase 2: Tier 5 System-Level Stress & Verification). Your working directory is `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m4_2/`.

CRITICAL INSTRUCTIONS:
1. First read the original user request at `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` and repository guidelines at `/home/pl/projects/ivory/AGENTS.md`.
2. Read your task assignment at `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m4_2/DISPATCH.md`, the master plan at `/home/pl/projects/ivory/PROJECT.md`, and previous milestone reports.
3. Stress test end-to-end execution, authentic ROM stepping, prompt detection, and command injection.
4. Author system stress tests if needed in `crates/xl1200-emu/tests/m4_system_stress_tests.rs`.
5. Run tests:
   `nix develop --command cargo test --workspace`
   `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 1000 -t --no-gui`
   `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui`
6. Report findings, stress test results, and verdicts in `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m4_2/handoff.md`. Send a message when complete.
