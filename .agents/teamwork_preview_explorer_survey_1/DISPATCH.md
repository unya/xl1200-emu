# Task Assignment: Survey Explorer 1 — CPU Instruction Execution & Function Dispatch

## Identity & Scope
- Working directory: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_1`
- Original Request path: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
- Mission Area: R1 — CPU Instruction Execution & Function Dispatch

## Objectives
1. Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` and `/home/pl/projects/ivory/AGENTS.md` thoroughly.
2. Investigate the current CPU emulator implementation in the workspace (crates like `xl1200-emu`, `ivory-disasm`, `ivory-rom`, etc.) and reference docs:
   - `docs/DEVELOPER_GUIDE.md`
   - `docs/macivory-vs-xl1200-fep.md`
   - `og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~`
3. Survey the CPU reset vector execution (`0o777400100`), instruction decoding (packed halfwords vs fullword calls vs immediate pushes, `CdrCode::Jump`), branch instructions and truthiness evaluation, call frame stack management (`CallIndirect`, `CallCompiledEven`, `CallCompiledOdd`), and extended macroinstructions (`LDB`, `DPB`, `CoprocessorRead`, `CoprocessorWrite`).
4. Trace current execution behavior when stepping the emulator (e.g. `xl1200-emu --macivory -s 500 -t --no-gui`). Identify exact points of failure, missing opcodes, stack/frame bugs, or illegal memory access.
5. Provide a detailed report and inventory of:
   - What is currently implemented vs what is missing or incorrect in the CPU pipeline.
   - Specific opcodes, decode logic, stack conventions, and execution invariants needed for bootloader execution into `IFEP-Kernel`.
   - Concrete recommendations for the implementation plan.

## Output Requirements
Write your detailed report to `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_1/survey_report.md` and your final handoff to `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_1/handoff.md`.
Send a message when completed.

## 2026-09-05T01:49:45Z
User Request received:
Survey R1: CPU Instruction Execution & Function Dispatch:
- Execute instructions from reset vector (0o777400100) through bootloader sequence into FEP kernel (IFEP-Kernel).
- Trace instruction decode (packed halfwords vs fullword calls vs immediate tag pushes, CdrCode::Jump).
- Investigate branch instructions and truthiness evaluation.
- Investigate stack frame management (CallIndirect, CallCompiledEven, CallCompiledOdd, Return, frame headers).
- Investigate extended macroinstructions (LDB, DPB, CoprocessorRead, CoprocessorWrite).
- Examine current CPU implementation in crates (e.g. xl1200-emu), test runs with `nix develop --command cargo test` and `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui`.
- Consult reference sources: docs/DEVELOPER_GUIDE.md, docs/macivory-vs-xl1200-fep.md, og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~.
