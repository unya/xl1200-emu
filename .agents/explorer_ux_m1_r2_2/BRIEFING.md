# BRIEFING — 2026-09-08T12:04:00Z

## Mission
Disassemble and inspect words 17,950..17,970 and 36,410..36,430 of IFEP-Kernel to verify whether word 17,952 is a CCA and word 17,955 is EntryRestAccepted, investigate word 36,416, verify how CompiledFunction entry works in Genera 8.3 / Ivory architecture, and formulate disassembly evidence for the correct entry PC.

## 🔒 My Identity
- Archetype: explorer
- Roles: teamwork_preview_explorer
- Working directory: /home/pl/projects/ivory/.agents/explorer_ux_m1_r2_2
- Original parent: bf391ea3-ffb9-4ec1-8b42-2478354ff5d2
- Milestone: Milestone 1 Iteration 2

## 🔒 Key Constraints
- Read-only investigation — do NOT implement
- Analyze words 17,950..17,970 and 36,410..36,430 of IFEP-Kernel
- Verify whether word 17,952 is a Compiled Code Addressor (CCA) and word 17,955 is EntryRestAccepted
- Formulate disassembly evidence for the correct entry PC
- Write report to /home/pl/projects/ivory/.agents/explorer_ux_m1_r2_2/disasm_report.md and handoff to handoff.md
- Report back via send_message to bf391ea3-ffb9-4ec1-8b42-2478354ff5d2

## Current Parent
- Conversation ID: bf391ea3-ffb9-4ec1-8b42-2478354ff5d2
- Updated: 2026-09-08T12:04:00Z

## Investigation State
- **Explored paths**: `docs/reference/macivory/fep/IFEP-Kernel`, `genera-original/sun/sun-ux-support/ifep/solstice-device.prom`, Genera 8.3 sources (`sys/objects.lisp`, `sys/lcode.lisp`, `sys2/macro.lisp`, `sys2/storage-categories.lisp`, `gc/full-gc.lisp`, `i-compiler/disassemble.lisp`, `i-sys/opdef.lisp`), `linux-vlm/c-emulator/emulator.c`, `linux-vlm/alpha-emulator/fcallmac.lisp`, `crates/xl1200-emu/src/cpu.rs`.
- **Key findings**:
  1. `solstice-device.prom` reset vector is `0x00f88e40` (offset 36,416 in Boot ROM space).
  2. Mapped above `solstice-device.prom` (18,464 words), offset 36,416 lands at word 17,952 of `IFEP-Kernel` (`0o777507100`).
  3. Word 17,952 is the Compiled Code Addressor (CCA) metadata header (`data=0x00261bfe`).
  4. Word 17,955 (`0o777507103`, `CCA + 3`) is `EntryRestAccepted LP[0x18]`. In Genera 8.3, `(defstorage-size compiled-function)` is 3 words.
  5. Word 36,416 (`0o777553140`) is a DATA TABLE of literals (`SmallRatio`, `MonitorForward`, `DoubleFloat`, etc.) that crashes at cycle 9 on `Truncate`.
  6. The correct entry PC for UX1200 is `0o777507103` (Phase Even).
- **Unexplored areas**: None for this assignment; task complete.

## Key Decisions Made
- Documented full word-by-word disassembly and architectural proof in `disasm_report.md` and `handoff.md`.
- Recommending that worker update `reset_with_bus` in `cpu.rs` to advance to `target_addr + 3` (`0o777507103`) when `reset_word` is a `CompiledFunction` pointing to a CCA base.

## Artifact Index
- `/home/pl/projects/ivory/.agents/explorer_ux_m1_r2_2/BRIEFING.md` — Persistent working memory
- `/home/pl/projects/ivory/.agents/explorer_ux_m1_r2_2/progress.md` — Progress and liveness heartbeat
- `/home/pl/projects/ivory/.agents/explorer_ux_m1_r2_2/disasm_report.md` — Detailed disassembly and code path analysis report
- `/home/pl/projects/ivory/.agents/explorer_ux_m1_r2_2/handoff.md` — 5-component handoff report
