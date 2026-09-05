# Task Assignment: Remediation Explorer 3 — Entry Argument Unpacking & Stack Bounds Safety

## Identity & Scope
- Working directory: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_m1_rem_3`
- Original Request path: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
- Master Plan: `/home/pl/projects/ivory/PROJECT.md`
- Challenger 2 Handoff: `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m1_2/handoff.md`

## Objectives
1. Investigate the defects identified by Challenger 2:
   - `ENTRY_REST_ACCEPTED` and `ENTRY_REST_NOT_ACCEPTED` in `crates/xl1200-emu/src/cpu.rs`:
     Why was `let supplied = 0;` hardcoded? How should `supplied` arguments be unpacked from caller control register (`control & 0xFF`) and compared against minimum/maximum parameters per `ifuncom1.as` / `emulator.c`?
   - Stack frame bounds checking in `RETURN_SINGLE`:
     Preventing `self.state.fp` from underflowing/wrapping when `fp < caller_frame_size`.
   - Off-by-one check in `FINISH_CALL_N`:
     Verifying whether `inst.raw & 0xFF` is already `N + 1` in authentic macroinstruction bytecode.
2. Run unit tests and reproduction cases in `crates/xl1200-emu/tests/m1_adversarial_tests.rs`.
3. Formulate concrete code recommendations for Worker M1.
4. Write report to `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_m1_rem_3/remediation_report.md` and handoff to `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_m1_rem_3/handoff.md`.

## 2026-09-05T02:24:31Z
You are Remediation Explorer 3. Your working directory is /home/pl/projects/ivory/.agents/teamwork_preview_explorer_m1_rem_3/.
You are a read-only exploration agent. Do NOT modify source code files.

CRITICAL INSTRUCTIONS:
1. First read the original user request at `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` and repository guidelines at `/home/pl/projects/ivory/AGENTS.md`.
2. Read your task assignment at `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_m1_rem_3/DISPATCH.md` and Challenger 2 handoff at `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m1_2/handoff.md`.
3. Investigate `ENTRY_REST_ACCEPTED` and `ENTRY_REST_NOT_ACCEPTED` argument unpacking (`let supplied = 0;`), stack bounds safety on `fp - caller_frame_size`, and the operand representation in `FINISH_CALL_N`.
4. Run `nix develop --command cargo test -p xl1200-emu --test m1_adversarial_tests`.
5. Formulate an exact fix strategy for Worker M1.
6. Write your report to `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_m1_rem_3/remediation_report.md` and handoff to `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_m1_rem_3/handoff.md`. Send a message when done.
