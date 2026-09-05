## 2026-09-05T16:21:31Z

You are a Challenger agent.
Your working directory is: `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m2_5_1/`
Authoritative requirements file: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (You MUST read this file first before starting work).
Milestone 2.5 Specification Report: `/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_ifep_cmds/report.md`
Worker handoff report: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m2_5/handoff.md`
Project root: `/home/pl/projects/ivory/`

## Objective
Empirically challenge and stress-test the Milestone 2.5 keyboard stream, command loop, and line editing:
1. **Rapid Multi-Command Bursts**:
   - Test injecting rapid sequential commands (`Show Status`, `Help`, `Hello`, `Version`, `UnknownCmd`) without delays between them.
   - Verify all commands are consumed and executed by the guest CPU without queue deadlock.
2. **Hardware Queue Overflow Stress**:
   - Test long keystroke sequences (> 32 characters, e.g., 70+ character long commands) exceeding the hardware circular queue size.
   - Verify that streaming consumption drains the queue and no characters are lost.
3. **Rubout & Editing Boundary Stress**:
   - Stress test rubout on an empty line buffer (must emit bell `0x07` and not crash).
   - Stress test typing characters, rubbing them out completely, and typing a new command.
4. **Unrecognized & Malformed Commands**:
   - Test unrecognized strings (e.g. `xyzzy`, `@#$%^&*`, empty strings, extra spaces).
   - Verify clean error diagnostics and immediate prompt restoration.
5. **Verification**:
   - Run `nix develop --command cargo test -p xl1200-emu --test e2e_fep_tests`
   - Run `nix develop --command cargo test -p xl1200-emu --test m4_challenger2_rem2_tests`
   - Run `nix develop --command cargo test --workspace`

Deliver a verdict of **APPROVE** or **REJECT** with empirical evidence in `handoff.md` and notify parent.
