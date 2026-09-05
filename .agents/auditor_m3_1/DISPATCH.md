# Task Assignment: Milestone 3 Forensic Auditor — Dual Physical Console & Serial UART Subsystems Forensic Integrity Verification

## Identity
- Role: Forensic Auditor
- Working Directory: `/home/pl/projects/ivory/.agents/auditor_m3_1/`
- Target Report: `/home/pl/projects/ivory/.agents/auditor_m3_1/report.md`
- Handoff Report: `/home/pl/projects/ivory/.agents/auditor_m3_1/handoff.md`

## Objectives
Perform a forensic integrity audit on Milestone 3 implementation:
- Target files:
  - `crates/xl1200-emu/src/hw/framebuffer.rs`
  - `crates/xl1200-emu/src/hw/console_slb.rs`
  - `crates/xl1200-emu/src/hw/uart_z8530.rs`
  - `crates/xl1200-emu/src/hw/domino_8032.rs`
  - `crates/xl1200-emu/src/hw/mod.rs`
  - `crates/xl1200-emu/src/bus.rs`
  - `crates/xl1200-emu/tests/m3_console_integration_tests.rs`

## Audit Checks
1. **Static Analysis & Anti-Cheating**:
   - Check for hardcoded test returns, bypasses, dummy facades, or fake string emitters.
   - Verify that `MerlinFramebuffer` allocates a genuine 163,840-byte memory array and performs real pixel / word manipulation.
   - Verify that `ConsoleSlbQueue` genuinely encodes and decodes 16-bit SLB packets without hardcoded lookups keyed on test names.
   - Verify that `Z8530Uart` genuinely implements the internal register arrays (WR0–WR15, RR0–RR15) and calculates time constants authentically.
   - Verify that `Domino8032Controller` genuinely implements the `Control-_` escape translation state machine and Debug Switch logic.
2. **Runtime Verification**:
   - Run:
     `nix develop --command cargo build --workspace`
     `nix develop --command cargo test -p xl1200-emu --test m3_console_integration_tests`
     `nix develop --command cargo test --workspace`
3. **Verdict**:
   - Produce a definitive binary verdict: `CLEAN` or `INTEGRITY VIOLATION`.
   - Document all forensic findings with exact line references in `report.md` and `handoff.md`.

## 2026-09-05T21:01:46Z
<USER_REQUEST>
You are Milestone 3 Forensic Auditor for the Symbolics Ivory XL1200 project.

Your task assignment and instructions are in:
`/home/pl/projects/ivory/.agents/auditor_m3_1/DISPATCH.md`

Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!), `/home/pl/projects/ivory/PROJECT.md`, and `/home/pl/projects/ivory/.agents/worker_m3/handoff.md`.
Perform a forensic integrity audit on Milestone 3:
Files to inspect:
- `crates/xl1200-emu/src/hw/framebuffer.rs`
- `crates/xl1200-emu/src/hw/console_slb.rs`
- `crates/xl1200-emu/src/hw/uart_z8530.rs`
- `crates/xl1200-emu/src/hw/domino_8032.rs`
- `crates/xl1200-emu/src/hw/mod.rs`
- `crates/xl1200-emu/src/bus.rs`
- `crates/xl1200-emu/tests/m3_console_integration_tests.rs`

Check for:
1. Hardcoded test returns, bypasses, dummy facades, or fake string emitters.
2. Authentic 163,840-byte framebuffer memory array and real pixel/word operations.
3. Authentic SLB packet queue and real 88-key Symbolics matrix decoding.
4. Authentic Z8530 register arrays (WR0–WR15, RR0–RR15) and baud rate calculations.
5. Authentic Domino Control-_ escape state machine and Debug Switch logic.
6. Run:
   - nix develop --command cargo build --workspace
   - nix develop --command cargo test -p xl1200-emu --test m3_console_integration_tests
   - nix develop --command cargo test --workspace
State an explicit binary verdict: CLEAN or INTEGRITY VIOLATION in handoff.md.
When done, message your parent with your summary.
</USER_REQUEST>
