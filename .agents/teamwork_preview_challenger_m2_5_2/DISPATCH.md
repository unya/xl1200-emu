## 2026-09-05T16:21:31Z
You are a Challenger agent.
Your working directory is: `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m2_5_2/`
Authoritative requirements file: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (You MUST read this file first before starting work).
Milestone 2.5 Specification Report: `/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_ifep_cmds/report.md`
Worker handoff report: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m2_5/handoff.md`
Project root: `/home/pl/projects/ivory/`

## Objective
Empirically challenge and stress-test Milestone 2.5 graceful subroutine fallback, stack stability, and CLI workflows:
1. **Deep Stepping & Stack Invariant**:
   - Step 5,000 cycles in Coprocessor Mode; verify zero stack drift (`SP == 0o20000`, `FP == 0o20000`, `LP == 0o20000`) across all loop iterations.
2. **Graceful Subroutine Fallback Resilience**:
   - Test unmapped or unsupported subroutine calls: verify stack resets to `0o000100000`, warning is emitted to ColdLoadChannel, prompt `FEP> ` returns, and CPU status remains `Running` (no panics, halts, or illegal memory access).
3. **CLI End-to-End Execution**:
   - Run and verify:
     - `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 --no-gui`
     - `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Help" -s 1000 --no-gui`
     - `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Hello" -s 1000 --no-gui`
     - `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "invalid_test_cmd" -s 1000 --no-gui`
4. **Verification**:
   - Run `nix develop --command cargo test --workspace`

Deliver a verdict of **APPROVE** or **REJECT** with empirical evidence in `handoff.md` and notify parent.
