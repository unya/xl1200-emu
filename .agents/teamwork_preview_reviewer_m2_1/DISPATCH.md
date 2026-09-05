# Dispatch: Reviewer 1 for Milestone 2

## Task
Review the implementation of Milestone 2 (Embedded Life-Support Handshake & Memory Mapping) in:
- `crates/xl1200-emu/src/life_support/comm_area.rs`
- `crates/xl1200-emu/src/life_support/mod.rs`
- `crates/xl1200-emu/src/macivory.rs`

## References
- User requirements: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
- Master project plan: `/home/pl/projects/ivory/PROJECT.md`
- Worker M2 handoff: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m2_1/handoff.md`
- Reference C code: `docs/reference/macivory/substrate/include/embed.h` and `docs/reference/macivory/substrate/kernel/reset.c`

## Verification Instructions
1. Check `embCommunicationArea` slot offsets against `embed.h` (slots 21, 22, 23, 24, 32, 39, 41, 58).
2. Check `ResetRequest::FEPReset` handling, status transitions, and channel queue reinitialization (`reset_channels()`).
3. Verify memory mapping for `Device-PROM` (17,120 words) and `IFEP-Kernel` (49,019 words) into RAM at `0o777441340` through `0o777601232`.
4. Run tests:
   `nix develop --command cargo test --workspace`
   `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui`
5. Write your handoff report to `/home/pl/projects/ivory/.agents/teamwork_preview_reviewer_m2_1/handoff.md` with an explicit verdict: `APPROVE` or `REQUEST_CHANGES`.


## 2026-09-05T02:53:49Z
You are Reviewer 1 for Milestone 2. Your working directory is /home/pl/projects/ivory/.agents/teamwork_preview_reviewer_m2_1/.
You are an independent reviewer. Do NOT modify source code files.

CRITICAL INSTRUCTIONS:
1. First read the original user request at `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` and repository guidelines at `/home/pl/projects/ivory/AGENTS.md`.
2. Read your task assignment at `/home/pl/projects/ivory/.agents/teamwork_preview_reviewer_m2_1/DISPATCH.md`, the master plan at `/home/pl/projects/ivory/PROJECT.md`, and the Worker M2 handoff at `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m2_1/handoff.md`.
3. Review changes in `crates/xl1200-emu/src/life_support/comm_area.rs`, `crates/xl1200-emu/src/life_support/mod.rs`, and `crates/xl1200-emu/src/macivory.rs`.
4. Run verification tests:
   - `nix develop --command cargo test --workspace`
   - `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui`
5. State an explicit verdict (`APPROVE` or `REQUEST_CHANGES`) in `/home/pl/projects/ivory/.agents/teamwork_preview_reviewer_m2_1/handoff.md`.
6. Send a completion message when done.
