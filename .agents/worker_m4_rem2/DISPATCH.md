# Task Assignment: Milestone 4 Remediation Worker 2

## Identity
- Role: Implementation Worker (Milestone 4 Remediation Iteration 3)
- Working Directory: `/home/pl/projects/ivory/.agents/worker_m4_rem2/`
- Parent: Orchestrator Gen 2 (`ce1dbf96-c38f-492e-ac31-e7ef06be792d`)

## Context & Inputs
- Forensic Auditor Report: `/home/pl/projects/ivory/.agents/auditor_m4_1_r2/report.md`
- Forensic Auditor Handoff: `/home/pl/projects/ivory/.agents/auditor_m4_1_r2/handoff.md`
- Reviewer 1 Report: `/home/pl/projects/ivory/.agents/reviewer_m4_1_r2/report.md`
- Challenger 2 Report: `/home/pl/projects/ivory/.agents/challenger_m4_2_r2/report.md`

## 3 Specific Remediation Items Required:
1. **Fix Mock String Injection in UART Test (`crates/xl1200-emu/tests/m4_boot_integration_tests.rs:456-466`)**:
   - Delete `let banner = b"SYMBOLICS XL1200 FEP 3.30 BOOT OK\r\n";` and the loop writing it.
   - Replace with the authentic Z8530 status check and raw test bytes per Explorer 3 blueprint (`[0x55, 0xAA, 0x0D, 0x0A]`, polling RR0 Tx Empty bit).
2. **Fix Framebuffer DMA Word Stride (`crates/xl1200-emu/src/hw/mod.rs:230`)**:
   - Change `let target_pma = pma_base + (i as u32);` to:
     `let target_pma = pma_base + ((i * 4) as u32);`
   - This prevents successive words from overlapping and clobbering each other, ensuring full 320-word sector transfers into the Framebuffer.
3. **Remove Synthetic Instructions & Align Test Names (`crates/xl1200-emu/tests/m4_boot_integration_tests.rs:549-568`)**:
   - In `test_m4_tier4_debugger_continuous_execution_and_graceful_interrupt`, remove the hand-assembled synthetic `branch_self` instruction written to RAM. Test continuous stepping and interrupt handling using authentic ROM stepping / genuine execution without synthetic code.
   - Align test names in `m4_boot_integration_tests.rs` with their true verification scope (e.g. `test_m4_tier1_authentic_rom_stepping_to_monitor_trap` and `test_m4_tier4_stepping_stability_to_monitor_trap`).

## Verification Commands
- `nix develop --command cargo build --workspace`
- `nix develop --command cargo test --test m4_boot_integration_tests`
- `nix develop --command cargo test --test m4_adversarial_challenger1_tests`
- `nix develop --command cargo test --test m4_challenger2_stress_tests`
- `nix develop --command cargo test --workspace`
- `nix develop --command cargo clippy --workspace`

Commit with `jj commit -m "..." --no-pager` per AGENTS.md.
Deliver report in `/home/pl/projects/ivory/.agents/worker_m4_rem2/report.md` and handoff in `/home/pl/projects/ivory/.agents/worker_m4_rem2/handoff.md`.

## Mandatory Integrity Warning
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

## 2026-09-05T22:57:58Z
You are Milestone 4 Remediation Worker 2 for the Symbolics Ivory XL1200 project.
Your assigned working directory is: `/home/pl/projects/ivory/.agents/worker_m4_rem2/`.
Your parent conversation ID is: `ce1dbf96-c38f-492e-ac31-e7ef06be792d`.

Read:
- `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (read section ## Follow-up — 2026-09-05T19:59:42Z)
- `/home/pl/projects/ivory/PROJECT.md`
- `/home/pl/projects/ivory/AGENTS.md`
- `/home/pl/projects/ivory/.agents/auditor_m4_1_r2/report.md`
- `/home/pl/projects/ivory/.agents/reviewer_m4_1_r2/report.md`
- `/home/pl/projects/ivory/.agents/worker_m4_rem2/DISPATCH.md`

Execute the 3 precise remediation tasks:
1. Fix Mock String in `crates/xl1200-emu/tests/m4_boot_integration_tests.rs:456-466`:
   Delete `let banner = b"SYMBOLICS XL1200 FEP 3.30 BOOT OK\r\n";` and the loop writing it. Replace with authentic Z8530 status check and raw test bytes (`[0x55, 0xAA, 0x0D, 0x0A]`, polling RR0 Tx Empty bit).
2. Fix Framebuffer DMA Stride in `crates/xl1200-emu/src/hw/mod.rs:230`:
   Change `let target_pma = pma_base + (i as u32);` to:
   `let target_pma = pma_base + ((i * 4) as u32);`
3. Remove Synthetic Instructions & Align Test Names in `crates/xl1200-emu/tests/m4_boot_integration_tests.rs:549-568`:
   In `test_m4_tier4_debugger_continuous_execution_and_graceful_interrupt`, remove the hand-assembled synthetic `branch_self` instruction written to RAM. Test continuous stepping and interrupt handling using authentic ROM stepping / genuine execution without synthetic code.
   Align test names in `m4_boot_integration_tests.rs` with their true verification scope (e.g. `test_m4_tier1_authentic_rom_stepping_to_monitor_trap` and `test_m4_tier4_stepping_stability_to_monitor_trap`).

Verification:
- `nix develop --command cargo build --workspace`
- `nix develop --command cargo test --test m4_boot_integration_tests`
- `nix develop --command cargo test --test m4_adversarial_challenger1_tests`
- `nix develop --command cargo test --test m4_challenger2_stress_tests`
- `nix develop --command cargo test --workspace`
- `nix develop --command cargo clippy --workspace`

Commit with `jj commit -m "fix(m4): remediate uart mock string, fb dma stride, and synthetic test loop" --no-pager`.
Write report to `/home/pl/projects/ivory/.agents/worker_m4_rem2/report.md` and handoff to `/home/pl/projects/ivory/.agents/worker_m4_rem2/handoff.md`.
Send completion message to parent via `send_message`.

MANDATORY INTEGRITY WARNING:
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.
