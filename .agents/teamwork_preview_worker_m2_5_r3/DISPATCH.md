## 2026-09-05T16:51:18Z
You are a Worker agent for Milestone 2.5 Round 3.
Your working directory is: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m2_5_r3/`
Authoritative requirements file: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (You MUST read this file first before starting work).
Reviewer 2 Report with exact defect evidence: `/home/pl/projects/ivory/.agents/teamwork_preview_reviewer_m2_5_r2_2/handoff.md`
Project root: `/home/pl/projects/ivory/`

## Exclusive Write Ownership
You own:
- `crates/xl1200-emu/src/main.rs`
- `crates/xl1200-emu/tests/m2_5_round2_stress_tests.rs`

DO NOT modify files outside your ownership scope.

## Objective
Fix the CLI `--send-command` premature termination and output truncation defect identified by Reviewer 2:

1. **Fix `crates/xl1200-emu/src/main.rs:406`**:
   In `main.rs` around line 406:
   Currently:
   ```rust
   if command_consumed && !interrupted {
       for _ in 0..50000 {
           if let Some(ref ls) = dbg.life_support {
               if ls.cold_load.display_queue.filled(&dbg.bus) == 0 && dbg.bus.read_word(Address(0o000010002)).data() == 0 {
                   break;
               }
           }
           match dbg.step_instruction() { ... }
       }
   }
   ```
   Because `SCRATCH_LINE_LEN` (`0o000010002`) is reset to 0 at the *start* of `EmitAndFinish` (`macivory.rs:1174`), `read_word(Address(0o000010002)).data() == 0` evaluates to true on the very first cycle before command emission begins when `display_queue.filled == 0`.
   As a result, running `cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 --no-gui` exits immediately at cycle 1018 with zero status output, and `Help` truncates after 10 characters!

   Change the loop break condition in `main.rs:406` to synchronize with `dbg.cpu.state.pc.address == Address(0o0777551152)` (LoopEntry), matching `crates/xl1200-emu/tests/e2e_fep_tests.rs:758`:
   ```rust
   if ls.cold_load.display_queue.filled(&dbg.bus) == 0
       && dbg.bus.read_word(Address(0o000010002)).data() == 0
       && dbg.cpu.state.pc.address == Address(0o0777551152)
   {
       break;
   }
   ```
   Also verify that after the stepping loop, any remaining items in `ls.cold_load.display_queue` are drained/printed so the complete output and `FEP> ` prompt are visible.

2. **Verify Interactive CLI Commands with `-s 1000`**:
   Test each of the following commands and ensure full output is displayed and exits cleanly:
   - `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 --no-gui`
     -> Must print full machine status (Processor: Symbolics Ivory Rev 3, Memory: 16 MB) and restore `FEP> `.
   - `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Help" -s 1000 --no-gui`
     -> Must print full list of 16 resident FEP commands and restore `FEP> `.
   - `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Hello" -s 1000 --no-gui`
     -> Must print hello.boot status and restore `FEP> `.
   - `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "unknown_cmd" -s 1000 --no-gui`
     -> Must print `Error: Unknown command 'unknown_cmd'. Type 'help' for commands.` and restore `FEP> `.

3. **Workspace & Test Verification**:
   - Verify `nix develop --command cargo test -p xl1200-emu --test m2_5_round2_stress_tests` passes (4/4).
   - Verify `nix develop --command cargo test --workspace` passes 100% across all 5 crates.
   - Verify `nix develop --command cargo check --workspace --tests` has 0 warnings, 0 errors.

## MANDATORY INTEGRITY WARNING
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

## Completion Requirements
- Commit clean working copy changes via:
  `jj commit -m "Fix CLI batch completion condition to wait for LoopEntry return" --no-pager`
- Write handoff report in `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m2_5_r3/handoff.md`.
- Send message back to parent when done.
