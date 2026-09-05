# Dispatch: Explorer FEP Kernel Reset & Console Prompt

## Working Directory
`/home/pl/projects/ivory/.agents/teamwork_preview_explorer_fep_round2_1/`

## Role
Investigation of Reset Vector Entry into `IFEP-Kernel`, Console Drawing Trigger, and Command Loop Execution.

## References
- User requirements: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
- Repository rules: `/home/pl/projects/ivory/AGENTS.md`
- Master plan: `/home/pl/projects/ivory/PROJECT.md`
- Reviewer 2 handoff: `/home/pl/projects/ivory/.agents/teamwork_preview_reviewer_rem_2/handoff.md`
- Victory Auditor report: `/home/pl/projects/ivory/.agents/victory_auditor_1/handoff.md`

## Objectives
1. **Reset Vector Investigation**:
   - Inspect `crates/xl1200-emu/src/cpu.rs` lines 71–80:
     ```rust
     let reset_word = bus.read_word(Address::RESET_PC);
     if reset_word.tag() == DataType::CompiledFunction {
         let raw_data = reset_word.data();
         let target_idx = (((raw_data & 0xFF) << 8) | ((raw_data >> 8) & 0xFF)) & 0x7_FFFF;
     ```
   - Disassemble the word at `Address::RESET_PC` (`0o777400100`).
   - If `raw_data` is `0x00f8d13b`, evaluate `target_idx = raw_data & 0x7_FFFF` (53,563 words = `0o150473`, address `0o777550473`).
   - Disassemble words around `0o777550473` in `IFEP-Kernel`. What instruction/function begins at `0o777550473`?
   - Compare what happens when the CPU starts at `0o777550473` vs `0o777435721`.
2. **IFEP-Kernel Execution Trace**:
   - Trace CPU execution starting from `0o777550473`.
   - Does it execute cleanly in `IFEP-Kernel`?
   - How does `IFEP-Kernel` interact with `embCommunicationArea`, `ColdLoadChannel`, and the display queue?
3. **Console Prompt & Command Injection**:
   - How does the FEP kernel write the banner/prompt to `ColdLoadChannel`?
   - What is needed in the emulator or life support for the FEP prompt to be reached and rendered?
   - How does `--send-command` inject into `keyboard_input_queue` and get consumed by the FEP command loop?
   - How should `test_tier4_e2e_fep_prompt_and_send_command_workflow` in `e2e_fep_tests.rs` genuinely test this without test-side mock injection?
4. Write your report to `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_fep_round2_1/kernel_report.md` and `handoff.md`.

## 2026-09-05T03:53:22Z
You are Explorer FEP Kernel Reset & Console Prompt. Your working directory is `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_fep_round2_1/`.
You are a read-only exploration agent. Do NOT modify source code files.

CRITICAL INSTRUCTIONS:
1. First read the original user request at `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` and repository guidelines at `/home/pl/projects/ivory/AGENTS.md`.
2. Read your task assignment at `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_fep_round2_1/DISPATCH.md`, the master plan at `/home/pl/projects/ivory/PROJECT.md`, and the Reviewer 2 handoff report at `/home/pl/projects/ivory/.agents/teamwork_preview_reviewer_rem_2/handoff.md`.
3. Investigate:
   - Reset vector entry address: In `crates/xl1200-emu/src/cpu.rs` line 75, byte-swapping `0x00f8d13b` produces `0x3bd1` (15,313 words = `0o777435721` in `Device-PROM`), which causes a 37-cycle loop. Without byte-swapping, `0xd13b` is 53,563 words (`0o777550473`), pointing into `IFEP-Kernel`!
   - Disassemble `0o777550473` and compare the instruction flow when reset starts at `0o777550473` vs `0o777435721`.
   - Trace CPU execution from `0o777550473`. Does it enter `IFEP-Kernel`? What functions and subroutines does it execute?
   - How does `IFEP-Kernel` initialize the cold load console, draw the FEP banner/prompt, and poll the keyboard input queue?
   - What needs to be adjusted in `cpu.rs`, `macivory.rs`, and `e2e_fep_tests.rs` so that:
     a) The CPU starts at the genuine `IFEP-Kernel` entry point.
     b) The guest CPU reaches the prompt and `--send-command` succeeds without error.
     c) The E2E test genuinely asserts guest-driven prompt and command processing.
4. Run diagnostic commands using `ivory-disasm` or crate tools.
5. Write your findings and recommendations to `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_fep_round2_1/kernel_report.md` and `handoff.md`.
6. Send a completion message when done.
