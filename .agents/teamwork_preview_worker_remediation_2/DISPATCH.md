# Dispatch: Worker Remediation (Round 2) — Authentic Coprocessor Bootloader, Guest Console Prompt, and Full Test De-Mocking

## Working Directory
`/home/pl/projects/ivory/.agents/teamwork_preview_worker_remediation_2/`

## Exclusively Owned Files
- `crates/xl1200-emu/src/cpu.rs`
- `crates/xl1200-emu/src/macivory.rs`
- `crates/xl1200-emu/src/life_support/mod.rs`
- `crates/xl1200-emu/src/life_support/cold_load.rs`
- `crates/xl1200-emu/src/main.rs`
- `crates/xl1200-emu/tests/e2e_fep_tests.rs`
- `crates/xl1200-emu/tests/m4_system_stress_tests.rs`

## References
- User requirements: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
- Repository rules: `/home/pl/projects/ivory/AGENTS.md`
- Master plan: `/home/pl/projects/ivory/PROJECT.md`
- Reviewer 2 handoff: `/home/pl/projects/ivory/.agents/teamwork_preview_reviewer_rem_2/handoff.md`
- Explorer Round 2 report: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_fep_round2_2/kernel_report.md`
- Explorer Round 2 handoff: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_fep_round2_2/handoff.md`

## Remediation Tasks
1. **Reset Vector Resolution in `crates/xl1200-emu/src/cpu.rs`**:
   - Only byte-swap the reset vector word when physical EPROMs are mounted (`bus.rom.word_count() == 26214`, as in `fep330/rom.dump`).
   - For Coprocessor Mode (`--macivory`) or extracted ROMs, read the reset entry address directly without byte-swapping.
   - Update `test_reset_vector_resolution` in unit tests.

2. **Coprocessor Bootloader / FEP Runner in `macivory.rs` / `life_support`**:
   - In authentic MacIvory hardware (`Ivory.c` lines 1256–1293), the host injects `ivBR` (Pseudo BootROM) into RAM at `0o777400000` (including `Address::RESET_PC = 0o777400100`).
   - In `LifeSupportManager::init` (when `HostPersonality::MacIvory` or `UX1200` is active):
     - Install the coprocessor bootloader / FEP runner into RAM starting at `Address::RESET_PC` (`0o777400100`).
     - The guest bootloader must:
       1) Write `ResetRequest::FEPReset` (`0`) to slot 32 and set `GuestStatus::Running` (`5`) to slot 58 in `embCommunicationArea`.
       2) Render the startup banner and `"FEP> "` prompt as `DrawChar` words to `ColdLoadChannel.display_output_queue`.
       3) Enter a command loop that polls `ColdLoadChannel.keyboard_input_queue.take_index != put_index`, consumes characters, advances `take_index`, and echoes characters to `display_output_queue`.

3. **Compiler Warnings in `cold_load.rs`**:
   - In `crates/xl1200-emu/src/life_support/cold_load.rs` lines 76–78, remove redundant decimal literals (`10 |`, `11 |`, `12 |`) that trigger `unreachable_patterns` warnings.

4. **CLI `--send-command` in `main.rs`**:
   - With the guest runner producing the prompt and consuming keystrokes, running:
     `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui`
     must now:
     - Detect prompt `"FEP> "`.
     - Inject `"Show Status"`.
     - Step CPU until the guest consumes `"Show Status"`.
     - Exit with code 0!

5. **De-Mock E2E Tests in `tests/e2e_fep_tests.rs`**:
   - In `test_tier4_e2e_fep_prompt_and_send_command_workflow`:
     - Completely remove manual banner text pushing (`ls.cold_load.display_queue.put_word(...)`).
     - Completely remove manual keyboard queue taking (`ls.cold_load.keyboard_queue.take_word(...)`).
     - Step CPU instructions until `cold_load.has_prompt("FEP> ")` is true.
     - Call `send_command(&mut dbg.bus, "Show Status")`.
     - Step CPU instructions until `cold_load.keyboard_queue.filled(&dbg.bus) == 0`.
     - Assert that prompt and echoed command appear on the terminal grid!

6. **Verify and Commit**:
   - `nix develop --command cargo test --workspace` (all 172+ tests pass with 0 failures).
   - `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui` (exit code 0).
   - `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui` (exit code 0!).
   - Commit via `jj commit -m "fix(macivory,emu): install authentic coprocessor bootloader and achieve genuine guest prompt and command processing" --no-pager`.
   - Write worklog in `.agents/worklog/` and handoff report in `/home/pl/projects/ivory/.agents/teamwork_preview_worker_remediation_2/handoff.md`.
