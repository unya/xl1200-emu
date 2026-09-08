# Dispatch: Explorer v6 UX1200 Early Halt Resolution

- Working Directory: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_v6_ux_halt`
- Scope Document: `/home/pl/projects/ivory/PROJECT.md`
- Original Request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`


Investigate root cause of early halt at cycle 19-20 (0o777553163):
1. Analyze CPU execution leading to cycle 19-20 in `xl1200-emu --ux1200`.
2. Inspect memory at `0o777553140` and why PC is executing words sequentially through this area.
3. Determine if `0o777553140` is a data table, vector table, or function pointers.
4. Cross-reference Sun-UX sources in `genera-original/sun/sun-ux-support/src/` (`boot.c`, `ivory_reset.c`, `ivory_embed.c`, etc.) and `genera-original/sys.sct/` (`i-sys/`, `sys/`).
5. Determine authentic entry point and reset vector protocol in `solstice-device.prom` (18,464 words) and `IFEP-Kernel` (49,019 words).
6. Recommend precise, authentic fix so CPU executes through FEP initialization without hitting halt barriers.
7. Produce `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_v6_ux_halt/analysis.md` and `handoff.md`.

## 2026-09-08T15:09:57Z
TASK:
Investigate and diagnose the root cause of the early halt at cycle 19-20 (0o777553163) when running UX1200 emulation:
1. Trace the CPU execution in `xl1200-emu --ux1200` from reset vector `0o777400100` up to cycle 19-20. What instruction is at cycle 19, what address is fetched at cycle 20, and why does it encounter uninitialized DataType::Null at `0o777553163`?
2. Inspect the memory table starting at `0o777553140` in `solstice-device.prom` (18,464 words) and `IFEP-Kernel` (49,019 words). What data or code is stored at `0o777553140`? Is it a data table, jump table, dispatch table, function pointers, or data constants? Why is the PC executing sequentially into it?
3. Cross-reference Sun-UX sources in `genera-original/sun/sun-ux-support/src/` (e.g. `boot.c`, `ivory_reset.c`, `ivory_embed.c`, `autoboot.c`, etc.) and Genera 8.3 sources in `genera-original/sys.sct/` (`i-sys/sysdef.lisp`, `i-sys/sysdf1.lisp`, etc.). How does the authentic Sun-UX host initialize the Ivory board, configure reset vectors, and branch into Solstice / IFEP?
4. In `orchestrator_5`, the reset vector at `0o777400100` was noted as pointing to word 17,952 or `0o777507100` or `0x00f88e40`. Analyze whether this pointer or entry point was correctly interpreted or if there is an indirection, offset adjustment, or entry point convention that was missed.
5. Provide the exact root cause and a detailed, authentic technical fix plan so the CPU cleanly executes through authentic FEP initialization without hitting sequencer halt barriers.


## 2026-09-08T15:23:40Z
Directive from Parent/User:
Note that "l-system", "l-sys", "l-compiler" refer to 3600-series machines (36-bit L-machine), NOT Ivory. For Ivory architecture (40-bit tagged), always use the "i-" subsystems such as "i-sys", "i-compiler", "i-system", etc. Do not reference or confuse 3600/L-machine files for Ivory hardware behavior. Adhere strictly to this distinction in your investigation and findings.
