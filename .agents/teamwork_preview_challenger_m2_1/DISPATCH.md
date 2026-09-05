# Dispatch: Challenger 1 for Milestone 2

## Task
Adversarially test the Milestone 2 implementation (Embedded Life-Support Handshake & Memory Mapping) in:
- `crates/xl1200-emu/src/life_support/comm_area.rs`
- `crates/xl1200-emu/src/life_support/mod.rs`
- `crates/xl1200-emu/src/macivory.rs`

## References
- User requirements: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
- Master project plan: `/home/pl/projects/ivory/PROJECT.md`
- Worker M2 handoff: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m2_1/handoff.md`

## Testing Instructions
1. Test `FEPReset` handshake edge cases: What happens if `ResetRequest` is set to values other than -1 (e.g. 0, 1)? What happens if multiple resets occur? Are all queue indices (`put_index`, `take_index`) properly zeroed?
2. Test memory boundary conditions across the Device-PROM (17,120 words) and IFEP-Kernel (49,019 words) boundary: can RAM at `0o777441340` be written and read without ROM interception?
3. Run tests:
   `nix develop --command cargo test --workspace`
   `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui`
4. State an explicit verdict: `APPROVE` or `REJECT` in `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m2_1/handoff.md`.

## 2026-09-05T02:53:49Z
You are Challenger 1 for Milestone 2. Your working directory is /home/pl/projects/ivory/.agents/teamwork_preview_challenger_m2_1/.

CRITICAL INSTRUCTIONS:
1. First read the original user request at `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` and repository guidelines at `/home/pl/projects/ivory/AGENTS.md`.
2. Read your task assignment at `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m2_1/DISPATCH.md`, the master plan at `/home/pl/projects/ivory/PROJECT.md`, and the Worker M2 handoff at `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m2_1/handoff.md`.
3. Adversarially test the life-support handshake, slot constants, queue reinitialization, and memory mapping in `crates/xl1200-emu/src/life_support/comm_area.rs`, `crates/xl1200-emu/src/life_support/mod.rs`, and `crates/xl1200-emu/src/macivory.rs`.
4. Run tests and oracles:
   - `nix develop --command cargo test --workspace`
   - `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui`
5. State an explicit verdict (`APPROVE` or `REJECT`) in `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m2_1/handoff.md`.
6. Send a completion message when done.

