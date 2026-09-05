# Dispatch: Challenger 2 for Milestone 3

## Task
Stress test and verify keyboard queue delivery, command injection, and terminal performance in:
- `crates/xl1200-emu/src/life_support/cold_load.rs`
- `crates/xl1200-emu/src/gui/terminal.rs`
- `crates/xl1200-emu/src/macivory.rs`
- `crates/xl1200-emu/src/main.rs`

## References
- User requirements: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
- Master project plan: `/home/pl/projects/ivory/PROJECT.md`
- Worker M3 handoff: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m3_1/handoff.md`

## Testing Instructions
1. Stress test keyboard input queue: buffer full / queue overflow, empty queue reads, queue wraparound behavior at `base + 80`.
2. Stress test display output queue: high-throughput draw commands, clear line, clear window opcodes.
3. Test CLI command injection with empty command (`--send-command ""`), very long command (>80 characters), and special characters.
4. Run verification commands:
   `nix develop --command cargo test --workspace`
   `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 1000 -t --no-gui`
   `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui`
5. State an explicit verdict (`APPROVE` or `REJECT`) in `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m3_2/handoff.md`.

## 2026-09-05T03:07:07Z
You are Challenger 2 for Milestone 3. Your working directory is /home/pl/projects/ivory/.agents/teamwork_preview_challenger_m3_2/.

CRITICAL INSTRUCTIONS:
1. First read the original user request at `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` and repository guidelines at `/home/pl/projects/ivory/AGENTS.md`.
2. Read your task assignment at `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m3_2/DISPATCH.md`, the master plan at `/home/pl/projects/ivory/PROJECT.md`, and Worker M3 handoff at `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m3_1/handoff.md`.
3. Stress test keyboard input queues, display queues, and command injection synchronization.
4. Run verification commands:
   - `nix develop --command cargo test --workspace`
   - `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 1000 -t --no-gui`
   - `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui`
5. State an explicit verdict (`APPROVE` or `REJECT`) in `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m3_2/handoff.md`.
6. Send a completion message when done.

