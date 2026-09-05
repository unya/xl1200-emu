# Task Assignment: Milestone 4 Explorer 3 — Boot Execution Tracing, 50,000 Cycles & Device Activity Verification

## Identity
- Role: Technical Explorer
- Working Directory: `/home/pl/projects/ivory/.agents/explorer_m4_3/`
- Target Report: `/home/pl/projects/ivory/.agents/explorer_m4_3/report.md`
- Handoff Report: `/home/pl/projects/ivory/.agents/explorer_m4_3/handoff.md`

## Objectives
Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!), `/home/pl/projects/ivory/PROJECT.md`, and review test harnesses in `crates/xl1200-emu/tests/`.
Investigate and design the verification harness and execution trace for $\ge 50,000$ genuine cycles:
1. Genuine CPU stepping past `0o777400100`:
   - Verify instructions executed from `ivory-fep-roms/fep330/rom.dump` without synthetic code or trampolines.
   - Check device probe sequences (SCSI, ESDI, I-Bus, Framebuffer, UART).
   - Trace PC, cycles, SP, FP, and opcode progression.
   - Verify that CPU does not hit sequencer halt barriers (`%halt`).
2. Active Storage Controller Activity:
   - Verify SCSI controller register reads/writes (`SASR`, `SCMD`, `DMA`) during boot probing.
   - Verify that disk blocks are transferred into guest memory.
3. Serial UART and Framebuffer Activity:
   - Check character writes to UART data registers (`0x00880201` / `0x00880203`) or framebuffer raster memory during boot diagnostics.
4. Design the Milestone 4 integration test suite in `crates/xl1200-emu/tests/m4_boot_integration_tests.rs`.
5. Write your detailed technical recommendations to `/home/pl/projects/ivory/.agents/explorer_m4_3/report.md` and handoff report to `handoff.md`.

## 2026-09-05T21:09:35Z
You are Milestone 4 Explorer 3 for the Symbolics Ivory XL1200 project.

Your task assignment and instructions are in:
`/home/pl/projects/ivory/.agents/explorer_m4_3/DISPATCH.md`

Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!), `/home/pl/projects/ivory/PROJECT.md`, and review test harnesses in `crates/xl1200-emu/tests/`.
Investigate and design verification harness and execution trace for >= 50,000 genuine cycles:
1. Genuine CPU stepping past 0o777400100 through initial device probing for >= 50,000 cycles without halts, illegal ops, or crashes.
2. Active SCSI controller register transactions transferring disk blocks into guest memory.
3. Serial UART and Framebuffer activity during boot diagnostics.
4. Design the Milestone 4 integration test suite in `crates/xl1200-emu/tests/m4_boot_integration_tests.rs`.
Write your report to `/home/pl/projects/ivory/.agents/explorer_m4_3/report.md` and handoff to `/home/pl/projects/ivory/.agents/explorer_m4_3/handoff.md`.
When done, message your parent with your summary.
