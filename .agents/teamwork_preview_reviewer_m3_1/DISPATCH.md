# Dispatch: Reviewer 1 for Milestone 3

## Task
Review the implementation of Milestone 3 (Cold Load Console Drawing & Keyboard Queue Interaction) in:
- `crates/xl1200-emu/src/life_support/cold_load.rs`
- `crates/xl1200-emu/src/gui/terminal.rs` (or `terminal.rs`)
- `crates/xl1200-emu/src/macivory.rs`
- `crates/xl1200-emu/src/main.rs`

## References
- User requirements: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
- Master project plan: `/home/pl/projects/ivory/PROJECT.md`
- Worker M3 handoff: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m3_1/handoff.md`

## Verification Instructions
1. Check opcode extraction (`(word >> 24) & 0xFF`), coordinate unpacking (`raw_x = arg & 0xFFF`, `raw_y = (arg >> 12) & 0xFFF`, font 8x16 scaling), and canonical geometry (640x384, 80x24 cells).
2. Check queue offsets: `base + 80` (kbd) and `base + 200` (dsp), avoiding `progress_note` (words 9..=76).
3. Check Symbolics Return `0o215` newline handling, `has_prompt("FEP> ")`, and `screen_text`.
4. Check CLI `--send-command` prompt synchronization in `main.rs`.
5. Run tests:
   `nix develop --command cargo test --workspace`
   `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui`
   `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui`
6. State an explicit verdict (`APPROVE` or `REQUEST_CHANGES`) in `/home/pl/projects/ivory/.agents/teamwork_preview_reviewer_m3_1/handoff.md`.

## 2026-09-05T03:07:07Z
You are Reviewer 1 for Milestone 3. Your working directory is /home/pl/projects/ivory/.agents/teamwork_preview_reviewer_m3_1/.
You are an independent reviewer. Do NOT modify source code files.

CRITICAL INSTRUCTIONS:
1. First read the original user request at `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` and repository guidelines at `/home/pl/projects/ivory/AGENTS.md`.
2. Read your task assignment at `/home/pl/projects/ivory/.agents/teamwork_preview_reviewer_m3_1/DISPATCH.md`, the master plan at `/home/pl/projects/ivory/PROJECT.md`, and Worker M3 handoff at `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m3_1/handoff.md`.
3. Review changes in `crates/xl1200-emu/src/life_support/cold_load.rs`, `crates/xl1200-emu/src/gui/terminal.rs`, `crates/xl1200-emu/src/macivory.rs`, and `crates/xl1200-emu/src/main.rs`.
4. Run verification tests:
   - `nix develop --command cargo test --workspace`
   - `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui`
   - `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui`
5. State an explicit verdict (`APPROVE` or `REQUEST_CHANGES`) in `/home/pl/projects/ivory/.agents/teamwork_preview_reviewer_m3_1/handoff.md`.
6. Send a completion message when done.
