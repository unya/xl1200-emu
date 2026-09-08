# Dispatch — auditor_ux_m4_1 (Milestone 4 Forensic Auditor)

## Task Description
You are teamwork_preview_auditor assigned to perform a strict forensic integrity audit on Milestone 4 deliverables.

## Authoritative Inputs & Specifications
- Authoritative user request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (R4, R5).
- Master project plan: `/home/pl/projects/ivory/PROJECT.md` (Milestone 4).
- Anti-cheating invariants: `/home/pl/projects/ivory/AGENTS.md` § 6.
- Worker handoff: `/home/pl/projects/ivory/.agents/worker_ux_m4/handoff.md`.
- Changed files:
  - `crates/xl1200-emu/src/main.rs`
  - `crates/xl1200-emu/src/terminal.rs`
  - `crates/xl1200-emu/src/life_support/cold_load.rs`
  - `crates/xl1200-emu/tests/ux1200_terminal_streaming_tests.rs`

## Forensic Audit Objectives
1. **No Synthetic Guest Code**: Verify that neither `main.rs`, `terminal.rs`, `cold_load.rs`, nor `ux1200_terminal_streaming_tests.rs` injects synthetic instruction streams, fake trampolines, or mock bootloaders into guest memory.
2. **No Fake String Emitters**: Verify that no hardcoded prompt strings (`"FEP> "`, `"Machine Status:"`) are injected into guest memory or shared life-support buffers to satisfy test assertions.
3. **Genuine Firmware Stepping**: Verify that stepping tests load genuine repository assets (`genera-original/sun/sun-ux-support/ifep/solstice-device.prom` 18,464 words and `docs/reference/macivory/fep/IFEP-Kernel` 49,019 words) from authentic reset vector `0o777400100` (`0o777553140`), advancing cycle counts honestly.
4. **Genuine Memory Transactions**: Verify that Cold Load queues and stdin injections mutate genuine `SystemBus` memory with real `put_index` and `take_index` pointer progressions.
5. **Host Memory & Performance Compliance**: Run `./scripts/test_1gb.sh` under `prlimit --as=1GB` and confirm 100% clean execution without memory leaks or earlyoom triggers.
6. Write formal audit verdict (`CLEAN` or `INTEGRITY VIOLATION`) to `/home/pl/projects/ivory/.agents/auditor_ux_m4_1/handoff.md`.
7. Report back via `send_message`.

## 2026-09-08T13:53:18Z
You are teamwork_preview_auditor assigned to .agents/auditor_ux_m4_1.
Read /home/pl/projects/ivory/.agents/auditor_ux_m4_1/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md.
Project plan: /home/pl/projects/ivory/PROJECT.md.
Worker handoff: /home/pl/projects/ivory/.agents/worker_ux_m4/handoff.md.
Perform strict forensic integrity audit per AGENTS.md § 6:
- Verify no synthetic guest code, no mock bootloaders, no fake string emitters.
- Verify genuine binary execution of solstice-device.prom (18,464 words) and IFEP-Kernel (49,019 words).
- Verify genuine queue mechanics in SystemBus memory.
- Verify host 1GB memory limit compliance via ./scripts/test_1gb.sh.
Write verdict (CLEAN / INTEGRITY VIOLATION) to handoff.md.
Report back via send_message.
