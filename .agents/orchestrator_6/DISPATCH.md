## 2026-09-08T15:09:06Z

You are the Project Orchestrator (teamwork_preview_orchestrator) for the Ivory emulator project.
Your working directory is `/home/pl/projects/ivory/.agents/orchestrator_6`.
The authoritative user request is recorded in `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (and mirrored at `/home/pl/projects/ivory/ORIGINAL_REQUEST.md`).

Key Objectives:
1. Implement "debugger on halt" behavior in `xl1200-emu`:
   - Intercept unhandled halt conditions (sequencer errors, %halt, unsupported macroinstructions, unhandled traps, uninitialized memory fetches) and drop into interactive debugger REPL rather than abruptly exiting.
   - Add a `--debugger-on-halt` CLI flag (and default behavior in interactive/terminal modes) that prints a diagnostic summary (faulting PC, instruction, stack pointer, frame pointer, TOS) and hands control to the REPL.
   - Ensure batch test execution without interactive input handles halts cleanly with descriptive error messages or post-mortem state capture.
2. Diagnose and resolve UX1200 early halt:
   - Investigate root cause of early halt at cycle 19-20 (0o777553163, where instruction fetch hits uninitialized DataType::Null).
   - Determine why PC executes sequentially through data table at 0o777553140: analyze whether table contains dispatch addresses/function pointers/data constants, check reset vector or entry point offset in solstice-device.prom / IFEP-Kernel, and cross-reference Genera 8.3 sources (`genera-original/sun/sun-ux-support/src/` and `genera-original/sys.sct/`).
   - Resolve execution path so CPU cleanly executes through authentic FEP initialization without hitting sequencer halt barriers.
3. Progression Through Autoboot & World Loading:
   - Verify that with life-support channels active (ColdLoad, Disk, HostFile, SCSI), FEP progresses to cold load console prompt (`FEP> `) and executes autoboot command sequence.
   - Ensure disk channel and SCSI interface properly serve requests from MacIvory disk image (`macivory/MacIvory_Virginal_9GB.img`) so FEP can read FEP files / overlays and attempt loading the Genera world (`.vlmf` or `.ilod`).
4. Strict Architectural & Anti-Cheating Invariants:
   - Strictly follow AGENTS.md § 6: NO synthetic guest code, NO mock bootloaders, NO fake prompt emitters. Real binary stepping only (`solstice-device.prom`, `IFEP-Kernel`, `rom.dump`).
   - Tests must run within 1GB host memory ceiling via `./scripts/test_1gb.sh`.

## 2026-09-08T15:23:26Z

User Guidance from Parent:
Note that "l-system", "l-sys", "l-compiler" refer to 3600-series machines (36-bit L-machine), NOT Ivory. For Ivory architecture (40-bit tagged), always use the "i-" subsystems such as "i-sys", "i-compiler", "i-system", etc. Do not reference or confuse 3600/L-machine files for Ivory hardware behavior.

Please ensure all subagents follow this directive.

## 2026-09-08T15:48:30Z

USER DIRECTIVE: PAUSE EXECUTION IMMEDIATELY at the closest clean opportunity.
The user needs the subscription quota for other tasks. Finish and commit any in-flight changes for Milestone 2, terminate background cron jobs and subagents, write a clear soft handoff report in the workspace, and pause all activities until resumed.
