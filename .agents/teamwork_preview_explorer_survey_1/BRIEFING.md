# BRIEFING — 2026-09-05T02:00:00Z

## Mission
Survey R1: Ivory CPU Instruction Execution & Function Dispatch from reset vector through FEP kernel.

## 🔒 My Identity
- Archetype: explorer
- Roles: survey, analysis, synthesis
- Working directory: /home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_1
- Original parent: 50416c9b-bc18-4f33-9caa-f0ad14bfa549
- Milestone: Survey R1 - CPU Instruction Execution

## 🔒 Key Constraints
- Read-only investigation — do NOT implement / modify source code
- Files for content delivery, Messages for coordination
- Handoff report in handoff.md with 5 components
- Use native tooling where possible, jj with --no-pager

## Current Parent
- Conversation ID: 50416c9b-bc18-4f33-9caa-f0ad14bfa549
- Updated: not yet

## Investigation State
- **Explored paths**:
  - `crates/xl1200-emu/src/cpu.rs` (instruction fetch, decode, call, return, branch, LDB, DPB, coprocessor)
  - `crates/xl1200-emu/src/instruction.rs`, `crates/xl1200-emu/src/life_support/mod.rs`
  - `linux-vlm/alpha-emulator/` (`fcallmac.lisp`, `ifuncom1.as`, `ifuncom2.as`, `ifunloop.as`, `imacloop.lisp`)
  - `docs/function-calling-and-stacks.md`, `docs/DEVELOPER_GUIDE.md`
  - `docs/reference/macivory/substrate/Ivory.c`
  - `og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~`, `og2/combined-release/sys.sct/i-compiler/disassemble.lisp.~60~`
  - `ivory-fep-roms/fep330/rom.dump`, `docs/reference/macivory/fep/Device-PROM`
- **Key findings**:
  1. Fullword call tags (`0o50..=0o57`) are `START-CALL` operations, not immediate branch jumps.
  2. Authentic Ivory stack frames require 2 words (`Continuation` + `Control Register`), not 3 words.
  3. Frame restoration uses `FP - caller_frame_size` and `FP + arg_size` from `Control Register`.
  4. Only `DataType::Nil` (`0o24`) is false; `DataType::Null` (`0o00`) is uninitialized storage.
  5. 16 branch opcodes follow `ibranchcond` pop specifications.
  6. Extended instructions `LDB`, `DPB`, `CoprocessorRead`, `CoprocessorWrite` verified against spec.
  7. Reset vector byte-swapping logic in `cpu.rs` applies only to dual-EPROM XL1200, not MacIvory.
- **Unexplored areas**: PHT address translation edge cases during virtual memory paging, synthetic MacIvory `'ivBR'` bootloader injection.

## Key Decisions Made
- Concluded investigation of R1 with complete evidence chain and wrote comprehensive `survey_report.md` and `handoff.md`.

## Artifact Index
- `DISPATCH.md` — Assignment instructions
- `BRIEFING.md` — Situational awareness
- `progress.md` — Liveness heartbeat
- `survey_report.md` — Comprehensive findings and gap analysis
- `handoff.md` — 5-component handoff report
