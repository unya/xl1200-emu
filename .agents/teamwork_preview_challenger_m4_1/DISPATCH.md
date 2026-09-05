1: # Dispatch: Challenger 1 for Milestone 4 (Phase 2: Tier 5 White-Box Adversarial Coverage Hardening)
2: 
3: ## 2026-09-05T03:11:26Z
4: You are Challenger 1 for Milestone 4 (Phase 2: Tier 5 White-Box Adversarial Coverage Hardening). Your working directory is `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m4_1/`.
5: 
6: CRITICAL INSTRUCTIONS:
7: 1. First read the original user request at `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` and repository guidelines at `/home/pl/projects/ivory/AGENTS.md`.
8: 2. Read your task assignment at `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m4_1/DISPATCH.md`, the master plan at `/home/pl/projects/ivory/PROJECT.md`, and previous milestone reports.
9: 3. Perform white-box analysis across `crates/xl1200-emu/src/` and author Tier 5 adversarial tests in `crates/xl1200-emu/tests/m4_adversarial_tests.rs`.
10: 4. Run tests:
11:    `nix develop --command cargo test --workspace`
12:    `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui`
13:    `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui`
14: 5. Report findings, gaps, and verdicts in `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m4_1/handoff.md`. Send a message when complete.
15: 
16: ## Task
17: Perform white-box code analysis on the entire Ivory emulator codebase (`crates/xl1200-emu/src/cpu.rs`, `crates/xl1200-emu/src/life_support/`, `crates/xl1200-emu/src/macivory.rs`, `crates/xl1200-emu/src/gui/terminal.rs`, and `crates/xl1200-emu/src/main.rs`) and all test suites (`e2e_fep_tests.rs`, `m1_adversarial_tests.rs`, `m2_adversarial_tests.rs`, `m2_challenger2_tests.rs`, `m3_adversarial_tests.rs`, `m3_challenger2_tests.rs`).
18: 
19: ## Objectives
20: 1. Identify any remaining untested code paths, edge cases, or potential architectural regressions across CPU instruction stepping, life-support channel handling, memory mapping, and console/keyboard interaction.
21: 2. Produce a concrete gap analysis report.
22: 3. Write empirical Tier 5 adversarial integration tests in `crates/xl1200-emu/tests/m4_adversarial_tests.rs` targeting any identified gaps.
23: 4. Run all tests:
24:    `nix develop --command cargo test --workspace`
25:    `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui`
26:    `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui`
27: 5. Report findings and write your handoff report to `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m4_1/handoff.md`.
