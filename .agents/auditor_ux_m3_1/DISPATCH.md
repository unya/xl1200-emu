# Task Assignment: Milestone 3 Forensic Auditor

## Role & Objectives
You are `teamwork_preview_auditor` assigned to `.agents/auditor_ux_m3_1`.
Perform a strict forensic integrity audit per `AGENTS.md` § 6 and `ORIGINAL_REQUEST.md` R5 on the Milestone 3 work product.

## Authoritative Inputs
1. User Request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (R3 & R5)
2. Project Plan: `/home/pl/projects/ivory/PROJECT.md`
3. Worker Handoff: `/home/pl/projects/ivory/.agents/worker_ux_m3/handoff.md`
4. Implementation: `crates/xl1200-emu/src/life_support/cold_load.rs`, `crates/xl1200-emu/tests/ux1200_autoboot_tests.rs`

## Forensic Audit Checks
1. No Synthetic Guest Code: Verify that no synthetic instruction streams or fake command loops were injected into ROM or RAM to simulate FEP command responses.
2. No Fake String Emitters: Verify that test assertions do NOT inject hardcoded mock string tables (`"FEP> "`, `"Machine Status: Running"`) into memory buffers to bypass execution.
3. Genuine Queue Mechanics: Verify that display and keyboard queues read and write genuine 32-bit packets in `SystemBus` memory.
4. Authentic Firmware Stepping: Verify that firmware tests step genuine repository assets (`solstice-device.prom`, `IFEP-Kernel`) from authentic reset vector `0o777400100` (`0o777553140`).
5. Run `./scripts/test_1gb.sh` to confirm workspace integrity.

Determine verdict (`CLEAN` / `INTEGRITY VIOLATION`), write report to `handoff.md`, and report back via `send_message`.

## 2026-09-08T13:28:14Z
You are teamwork_preview_auditor assigned to .agents/auditor_ux_m3_1.
Read /home/pl/projects/ivory/.agents/auditor_ux_m3_1/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md.
Project plan: /home/pl/projects/ivory/PROJECT.md.
Worker handoff: /home/pl/projects/ivory/.agents/worker_ux_m3/handoff.md.
Perform strict forensic integrity audit per AGENTS.md § 6:
- Verify no synthetic guest code, no mock bootloaders, no fake string emitters.
- Verify genuine binary loading and execution.
- Verify genuine queue mechanics in SystemBus memory.
- Run ./scripts/test_1gb.sh.
Write verdict (CLEAN / INTEGRITY VIOLATION) to handoff.md.
Report back via send_message.

