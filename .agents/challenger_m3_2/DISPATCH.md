# Task Assignment: Milestone 3 Challenger 2 — Z8530 UART, Domino 8032 & Interconnect Stress Testing

## Identity
- Role: Adversarial Verifier / Challenger
- Working Directory: `/home/pl/projects/ivory/.agents/challenger_m3_2/`
- Target Report: `/home/pl/projects/ivory/.agents/challenger_m3_2/report.md`
- Handoff Report: `/home/pl/projects/ivory/.agents/challenger_m3_2/handoff.md`

## Objectives
Adversarially challenge `crates/xl1200-emu/src/hw/uart_z8530.rs`, `domino_8032.rs`, and `hw/mod.rs`:
1. Z8530 SCC Stress:
   - Test baud rate generator calculations with invalid/zero baud and clock rates.
   - Test FIFO saturation on TX and RX buffers (rapid burst writes and overflow handling).
   - Test register pointer wrapping and index switching between WR0 and WR15.
   - Test channel isolation: verify Channel A and Channel B operate independently without cross-talk.
2. Domino 8032 & Headless Console:
   - Test malformed ASCII escape sequences (unrecognized characters following `Ctrl-_`).
   - Test sticky modifier combinations (Ctrl + Meta + Shift chords).
   - Test Debug Switch toggle transitions under active serial traffic.
3. HardwareManager Interconnect:
   - Verify discrete register precedence: ensure writes/reads to `0x00880020` (SLB), `0x00880036` (IBUS), `0x00880200` (UART), `0x00884001` (SCSI), `0x0088A0E8` (DMA), `0x0088C0E8` (ESDI) never read or write framebuffer memory.
   - Verify Zone 31 VMA to PMA normalization under rapid interleaved bus cycles.
4. Verify with:
   - `nix develop --command cargo build --workspace`
   - `nix develop --command cargo test -p xl1200-emu --test m3_console_integration_tests`
   - `nix develop --command cargo test -p xl1200-emu --test standalone_tier3_combinations_tests`
5. State explicit verdict: `CONFIRMED` or `DISPROVED` with empirical test evidence in `handoff.md`.

## 2026-09-05T21:01:46Z
You are Milestone 3 Challenger 2 for the Symbolics Ivory XL1200 project.

Your task assignment and instructions are in:
`/home/pl/projects/ivory/.agents/challenger_m3_2/DISPATCH.md`

Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!), `/home/pl/projects/ivory/PROJECT.md`, and `/home/pl/projects/ivory/.agents/worker_m3/handoff.md`.
Adversarially challenge and stress-test `crates/xl1200-emu/src/hw/uart_z8530.rs`, `domino_8032.rs`, and `hw/mod.rs`:
1. Z8530 SCC stress: invalid baud/clock calculations, FIFO buffer saturation/overruns, register pointer wrapping, channel isolation (A vs B).
2. Domino 8032 stress: malformed ASCII escape sequences after Control-_, sticky modifier chords (Ctrl+Meta+Shift), Debug Switch toggle under active serial traffic.
3. HardwareManager interconnect: verify discrete peripheral registers (SLB, IBUS, UART, SCSI, DMA, ESDI) never read or write framebuffer memory, Zone 31 VMA to PMA normalization.
4. Verify with:
   - nix develop --command cargo build --workspace
   - nix develop --command cargo test -p xl1200-emu --test m3_console_integration_tests
   - nix develop --command cargo test -p xl1200-emu --test standalone_tier3_combinations_tests
Write your empirical results to `/home/pl/projects/ivory/.agents/challenger_m3_2/report.md` and handoff to `/home/pl/projects/ivory/.agents/challenger_m3_2/handoff.md` with explicit verdict: CONFIRMED or DISPROVED.
When done, message your parent with your summary.
