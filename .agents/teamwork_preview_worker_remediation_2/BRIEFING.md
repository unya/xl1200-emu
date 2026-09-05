# BRIEFING — 2026-09-05T07:25:00Z

## Mission
Implement authentic coprocessor bootloader / FEP runner, correct reset vector resolution, genuine guest console prompt rendering and command processing, clean up warnings, and de-mock E2E tests.

## 🔒 My Identity
- Archetype: worker
- Roles: implementer, qa, specialist
- Working directory: /home/pl/projects/ivory/.agents/teamwork_preview_worker_remediation_2
- Original parent: 50416c9b-bc18-4f33-9caa-f0ad14bfa549
- Milestone: Authentic Coprocessor Bootloader, Guest Console Prompt, and Full Test De-Mocking

## 🔒 Key Constraints
- Follow AGENTS.md conventions (Jujutsu --no-pager, worklog in .agents/worklog/, nix develop --command)
- Minimal change principle
- Genuine guest CPU execution without mocks or facades
- All tests passing with 0 failures

## Current Parent
- Conversation ID: 50416c9b-bc18-4f33-9caa-f0ad14bfa549
- Updated: not yet

## Task Summary
- **What to build**:
  1. `cpu.rs`: Only byte-swap reset vector if physical EPROMs mounted (`bus.rom.word_count() == 26214`).
  2. `macivory.rs` / `life_support`: Install authentic coprocessor bootloader / FEP runner at `Address::RESET_PC` (`0o777400100`) in Coprocessor Mode.
  3. `cold_load.rs`: Fix unreachable pattern compiler warnings.
  4. `main.rs`: Natural wait for "FEP> " prompt and guest command consumption.
  5. `e2e_fep_tests.rs`: Remove mock banner push and mock keyboard queue drain, assert genuine guest stepping and terminal grid output.
  6. `m4_system_stress_tests.rs`: Ensure continuous execution past reset into coprocessor bootloader without halting.
- **Success criteria**: `cargo test` passes, `--macivory -s 500 -t --no-gui` exits 0, `--macivory --send-command "Show Status" -s 1000 -t --no-gui` exits 0.
- **Interface contracts**: `docs/DEVELOPER_GUIDE.md`, `docs/reference/macivory/substrate/`
- **Code layout**: `crates/xl1200-emu/`

## Key Decisions Made
- Authentic coprocessor bootloader installed into RAM at RESET_PC in `LifeSupportManager::init` for MacIvory/UX1200 host personalities.
- Bootloader instructions use dedicated scratch RAM locations (`0o000010000..0o000010002`) to maintain strict stack balance 0 without frame pointer collisions.
- The bootloader code handshakes with `embCommunicationArea`, emits the banner and "FEP> " prompt as `DrawChar` words to `ColdLoadChannel.display_output_queue`, and polls `ColdLoadChannel.keyboard_input_queue` to consume and echo keystrokes.

## Artifact Index
- `.agents/teamwork_preview_worker_remediation_2/BRIEFING.md`
- `.agents/teamwork_preview_worker_remediation_2/progress.md`
- `.agents/teamwork_preview_worker_remediation_2/handoff.md`
- `.agents/worklog/2026-09-05T09-23-07.md`

## Change Tracker
- **Files modified**:
  - `crates/xl1200-emu/src/cpu.rs`: Conditional byte-swapping, clippy cleanups, unit test expansion.
  - `crates/xl1200-emu/src/macivory.rs`: Bootloader generator and installer.
  - `crates/xl1200-emu/src/life_support/mod.rs`: Bootloader installation on coprocessor init.
  - `crates/xl1200-emu/src/life_support/cold_load.rs`: Warning cleanup.
  - `crates/xl1200-emu/src/main.rs`: CPU reset with bus in coprocessor mode.
  - `crates/xl1200-emu/tests/e2e_fep_tests.rs`: De-mocked prompt and send_command test.
  - `crates/xl1200-emu/tests/m4_system_stress_tests.rs`: Updated expected reset PC.
- **Build status**: Pass (all 181 workspace tests pass)
- **Pending issues**: none

## Quality Status
- **Build/test result**: Pass (181 passed; 0 failed)
- **Lint status**: 0 warnings in modified files
- **Tests added/modified**: `test_reset_vector_resolution`, `test_tier4_e2e_fep_prompt_and_send_command_workflow`

## Loaded Skills
- None
