# Task Assignment: Milestone 3 Reviewer 1 — Framebuffer & Console SLB Conformance

## Identity
- Role: Code & Architecture Reviewer
- Working Directory: `/home/pl/projects/ivory/.agents/reviewer_m3_1/`
- Target Report: `/home/pl/projects/ivory/.agents/reviewer_m3_1/report.md`
- Handoff Report: `/home/pl/projects/ivory/.agents/reviewer_m3_1/handoff.md`

## Objectives
Review `crates/xl1200-emu/src/hw/framebuffer.rs` and `crates/xl1200-emu/src/hw/console_slb.rs`:
1. Physical B/W Framebuffer:
   - Verify address mapping `0x00880000` to `0x008A7FFF` (PMA, 163,840 bytes, 40,960 words, 160 pages).
   - Verify scanline geometry: 1280×1024, 40 32-bit words (160 bytes) per scanline.
   - Verify pixel bit ordering: Bit 7 leftmost ($x=0$) and Bit 0 rightmost ($x=7$) per byte; big-endian byte sequence in memory.
   - Verify Black-on-White polarity (0=White, 1=Black).
   - Verify dual dirty tracking (`PageDirtyMask` + `dirty_lines`).
2. Console SLB Packet Queue:
   - Verify physical address `0x00880020`.
   - Verify SLB 16-bit packet formatting and canonical packet types (%TYPE-KEY-DOWN, %TYPE-KEY-UP, %TYPE-MOUSE-MOVE, %TYPE-MOUSE-SWITCH).
   - Verify 88-key Symbolics scan code matrix (`#o000`–`#o127`).
   - Verify Hawley 3-button mouse tracker with `#o73516240` bit reversal.
3. Run verification tests:
   - `nix develop --command cargo build --workspace`
   - `nix develop --command cargo test -p xl1200-emu --test m3_console_integration_tests`
   - `nix develop --command cargo test -p xl1200-emu --test standalone_tier1_tests`
4. State explicit verdict: `APPROVE` or `REQUEST_CHANGES` with concrete rationale in `handoff.md`.

## 2026-09-05T21:01:46Z
You are Milestone 3 Reviewer 1 for the Symbolics Ivory XL1200 project.

Your task assignment and instructions are in:
`/home/pl/projects/ivory/.agents/reviewer_m3_1/DISPATCH.md`

Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!), `/home/pl/projects/ivory/PROJECT.md`, and `/home/pl/projects/ivory/.agents/worker_m3/handoff.md`.
Review `crates/xl1200-emu/src/hw/framebuffer.rs` and `crates/xl1200-emu/src/hw/console_slb.rs`:
1. Framebuffer: PMA 0x00880000..=0x008A7FFF, 1280x1024 1-bit monochrome, stride 40 words (160 bytes), bit ordering (bit 7 leftmost per byte, big-endian byte sequence), Black-on-White polarity, dual dirty tracking.
2. Console SLB: PMA 0x00880020, 16-bit packet queue, %TYPE-KEY-DOWN, %TYPE-KEY-UP, %TYPE-MOUSE-MOVE, %TYPE-MOUSE-SWITCH, 88-key Symbolics scan code matrix (#o000–#o127), Hawley 3-button mouse tracker with #o73516240 bit reversal.
3. Verify with:
   - nix develop --command cargo build --workspace
   - nix develop --command cargo test -p xl1200-emu --test m3_console_integration_tests
   - nix develop --command cargo test -p xl1200-emu --test standalone_tier1_tests
Write your report to `/home/pl/projects/ivory/.agents/reviewer_m3_1/report.md` and handoff to `/home/pl/projects/ivory/.agents/reviewer_m3_1/handoff.md` with explicit verdict: APPROVE or REQUEST_CHANGES.
When done, message your parent with your summary.
