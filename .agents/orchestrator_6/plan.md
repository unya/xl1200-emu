# Orchestration Plan — Debugger on Halt, UX1200 Early Halt Resolution, and World Loading

## Overview
Implement "debugger on halt" behavior in `xl1200-emu`, diagnose and fix the early halt at cycle 19-20 (`0o777553163`), and achieve authentic progression through FEP autoboot to Genera world loading from disk.

## Phased Approach
1. **Phase 0: Survey & Codebase Investigation**:
   - Spawn 3 Explorers in parallel to investigate:
     - Explorer 1: Debugger REPL architecture, CPU halt/exception propagation, `--debugger-on-halt` CLI flag design, batch mode capture.
     - Explorer 2: Cycle 19-20 early halt root cause, address `0o777553140`, entry point resolution in `solstice-device.prom` / `IFEP-Kernel`, Sun-UX boot sources.
     - Explorer 3: Disk/SCSI life-support channel integration, `MacIvory_Virginal_9GB.img` partition & filesystem interaction, autoboot command flow to world loading.
2. **Phase 1: Milestone 1 — Debugger on Halt Facility**:
   - Intercept unhandled halt conditions (sequencer errors, %halt, unsupported macroinstructions, unhandled traps, uninitialized memory fetches).
   - Add `--debugger-on-halt` CLI flag, display diagnostic summary, drop into REPL in interactive mode, clean error/state capture in batch mode.
   - Worker implementation -> Reviewers -> Challengers -> Auditor -> Gate check.
3. **Phase 2: Milestone 2 — Diagnose & Resolve UX1200 Early Halt**:
   - Resolve why PC was executing into data table at `0o777553140` (check entry points, calling conventions, or dispatch tables).
   - Ensure clean execution through authentic FEP initialization without hitting halt barriers.
   - Worker implementation -> Reviewers -> Challengers -> Auditor -> Gate check.
4. **Phase 3: Milestone 3 — Autoboot & Disk/SCSI World Loading**:
   - Enable Disk and SCSI channels with `macivory/MacIvory_Virginal_9GB.img`.
   - Drive FEP through Cold Load console prompt (`FEP> `) and autoboot sequence to locate FEP files and attempt world loading.
   - Worker implementation -> Reviewers -> Challengers -> Auditor -> Gate check.
5. **Phase 4: Milestone 4 — Final Acceptance, Anti-Cheating & Regression Suite**:
   - Verify full test suite under `./scripts/test_1gb.sh` within 1GB memory ceiling.
   - Forensic audit to guarantee AGENTS.md § 6 adherence (no synthetic guest code, real binary execution).
   - Final handoff and completion report.
