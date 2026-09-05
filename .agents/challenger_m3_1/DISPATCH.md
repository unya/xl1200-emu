# Task Assignment: Milestone 3 Challenger 1 — Framebuffer & SLB Stress Testing

## Identity
- Role: Adversarial Verifier / Challenger
- Working Directory: `/home/pl/projects/ivory/.agents/challenger_m3_1/`
- Target Report: `/home/pl/projects/ivory/.agents/challenger_m3_1/report.md`
- Handoff Report: `/home/pl/projects/ivory/.agents/challenger_m3_1/handoff.md`

## Objectives
Adversarially challenge `crates/xl1200-emu/src/hw/framebuffer.rs` and `crates/xl1200-emu/src/hw/console_slb.rs`:
1. Framebuffer stress:
   - Out-of-bounds scanlines and word addresses (verify clean `false` return or clamping, no panics or heap overruns).
   - Test bitwise integrity of `set_pixel` and `get_pixel` across scanline boundaries and word transitions (x=31 vs x=32, x=63 vs x=64).
   - Verify `dump_pbm` outputs valid Netpbm P4 binary headers (`P4\n1280 1024\n`) and exact byte count (163,855 bytes).
   - Verify dirty line and page tracking under intense random write patterns.
2. Console SLB stress:
   - Queue saturation: fill ring buffer beyond capacity; verify overrun handling without memory leaks or corrupt reads.
   - Sweep all 88 Symbolics scan codes: verify bijectivity and shift key membership.
   - Verify Hawley mouse bit reversal rotation across all 8 button bit patterns against `#o73516240`.
3. Verify with:
   - `nix develop --command cargo build --workspace`
   - `nix develop --command cargo test -p xl1200-emu --test m3_console_integration_tests`
   - `nix develop --command cargo test -p xl1200-emu --test standalone_tier1_tests`
4. State explicit verdict: `CONFIRMED` or `DISPROVED` with empirical test evidence in `handoff.md`.

## 2026-09-05T21:01:46Z
You are Milestone 3 Challenger 1 for the Symbolics Ivory XL1200 project.

Your task assignment and instructions are in:
`/home/pl/projects/ivory/.agents/challenger_m3_1/DISPATCH.md`

Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!), `/home/pl/projects/ivory/PROJECT.md`, and `/home/pl/projects/ivory/.agents/worker_m3/handoff.md`.
Adversarially challenge and stress-test `crates/xl1200-emu/src/hw/framebuffer.rs` and `crates/xl1200-emu/src/hw/console_slb.rs`:
1. Framebuffer stress: out-of-bounds addresses, pixel bit boundaries (x=31 vs 32, 63 vs 64), P4 Netpbm dump exact size, dirty line/page isolation under random writes.
2. Console SLB stress: queue saturation/overrun, sweep of all 88 Symbolics scan codes for bijectivity and shift keys, Hawley mouse bit reversal rotation across all 8 button bit patterns against #o73516240.
3. Verify with:
   - nix develop --command cargo build --workspace
   - nix develop --command cargo test -p xl1200-emu --test m3_console_integration_tests
   - nix develop --command cargo test -p xl1200-emu --test standalone_tier1_tests
Write your empirical results to `/home/pl/projects/ivory/.agents/challenger_m3_1/report.md` and handoff to `/home/pl/projects/ivory/.agents/challenger_m3_1/handoff.md` with explicit verdict: CONFIRMED or DISPROVED.
When done, message your parent with your summary.
