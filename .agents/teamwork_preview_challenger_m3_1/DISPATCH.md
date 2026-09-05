# Dispatch: Challenger 1 for Milestone 3

## Task
Adversarially test the Milestone 3 implementation (Cold Load Console Drawing & Keyboard Queue Interaction) in:
- `crates/xl1200-emu/src/life_support/cold_load.rs`
- `crates/xl1200-emu/src/gui/terminal.rs`
- `crates/xl1200-emu/src/macivory.rs`
- `crates/xl1200-emu/src/main.rs`

## References
- User requirements: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
- Master project plan: `/home/pl/projects/ivory/PROJECT.md`
- Worker M3 handoff: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m3_1/handoff.md`

## Testing Instructions
1. Test corner cases: cursor positioning at edges (e.g. `raw_x = 640`, `raw_y = 384`), coordinates beyond window bounds, negative/overflowing arguments.
2. Test character handling: rapid newlines (`0o215`), screen scrolling with more than 24 lines, backspace at line start (`x = 0`).
3. Test prompt detection: `has_prompt` with partial matches, prompt split across lines or cells, prompt with trailing spaces.
4. Run tests:
   `nix develop --command cargo test --workspace`
   `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui`
   `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui`
5. State an explicit verdict (`APPROVE` or `REJECT`) in `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m3_1/handoff.md`.

## 2026-09-05T03:07:07Z
You are Challenger 1 for Milestone 3. Your working directory is /home/pl/projects/ivory/.agents/teamwork_preview_challenger_m3_1/.

CRITICAL INSTRUCTIONS:
1. First read the original user request at `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` and repository guidelines at `/home/pl/projects/ivory/AGENTS.md`.
2. Read your task assignment at `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m3_1/DISPATCH.md`, the master plan at `/home/pl/projects/ivory/PROJECT.md`, and Worker M3 handoff at `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m3_1/handoff.md`.
3. Adversarially verify coordinate bounds, opcode shifts, character code translation, and prompt detection edge cases.
4. Run tests and oracles:
   - `nix develop --command cargo test --workspace`
   - `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui`
   - `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui`
5. State an explicit verdict (`APPROVE` or `REJECT`) in `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m3_1/handoff.md`.
6. Send a completion message when done.

