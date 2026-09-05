# BRIEFING — 2026-09-05T04:17:30Z

## Mission
Implement Milestone 1 CPU fixes in xl1200-emu: Call sequencing (START-CALL), 2-word stack frame, strict NIL truthiness, branch pop count alignment, and CAR/CDR list semantics.

## 🔒 My Identity
- Archetype: implementer
- Roles: implementer, qa, specialist
- Working directory: /home/pl/projects/ivory/.agents/teamwork_preview_worker_m1_1
- Original parent: 50416c9b-bc18-4f33-9caa-f0ad14bfa549
- Milestone: M1 (CPU Pipeline & Function Dispatch)

## 🔒 Key Constraints
- Exclusively own `/home/pl/projects/ivory/crates/xl1200-emu/src/cpu.rs`
- Do not cheat, no hardcoding test results or dummy implementations
- Follow minimal change principle
- Build/test with `nix develop --command cargo test`
- Always add `--no-pager` to jj commands
- Write handoff.md with 5 components when done

## Current Parent
- Conversation ID: 50416c9b-bc18-4f33-9caa-f0ad14bfa549
- Updated: not yet

## Task Summary
- **What to build**: Fix `cpu.rs`:
  1. Fullword call sequential advancing (`StartCall`: `CallIndirect`, `CallCompiledEven`, `CallCompiledOdd`, and prefetch variants) without immediate jump on `CdrCode::Jump`
  2. Authentic 2-word stack frame header (`FP+0`: Continuation, `FP+1`: Control Register) and dynamic computation of caller FP and LP from Control Register bitfields on `ReturnSingle` and `ReturnMultiple`
  3. Strict NIL truthiness: only `DataType::Nil` (`0o24`) evaluates as false; `DataType::Null` and uninitialized words do not evaluate as false
  4. Pop count alignment for branch opcodes according to authentic `ibranchcond` microcode matrix
  5. Authentic CAR / CDR list semantics returning `DataType::Nil` on nil/null pointers and empty lists
- **Success criteria**:
  - `nix develop --command cargo test` passes (all 59 tests pass)
  - CPU steps past Cycle 470 without jumping to unmapped memory (verified up to 1000 cycles)
- **Interface contracts**: PROJECT.md § CPU ↔ Memory Bus
- **Code layout**: `crates/xl1200-emu/src/cpu.rs`

## Key Decisions Made
- `is_nil(word)` strictly verifies `word.tag() == DataType::Nil`.
- Fullword calls (`0o50..=0o57`) push an authentic 2-word frame header, record callee target in `reg::CONTINUATION`, and advance sequentially to `current_pc.address + 1, Phase::Even`, ignoring `CdrCode::Jump`.
- `FINISH_CALL_*` computes `new_fp = sp - (n_args + 1 + extra_arg)`, updates `new_fp` continuation with caller return PC, packs caller frame size and arg size into the control register, and branches to `reg::CONTINUATION`.
- `RETURN_SINGLE` and `RETURN_MULTIPLE` dynamically restore `sp = fp - 1`, `fp = fp - caller_frame_size`, `lp = fp + arg_size`, `pc = continuation`, and `control = control_register`.
- `CAR`, `CDR`, `SET_TO_CAR`, `SET_TO_CDR` return `DataType::Nil` when given a Nil or Null cell pointer, reading uninitialized Null cells, or reading CDR of a cell with `CdrCode::Jump`.

## Artifact Index
- `/home/pl/projects/ivory/crates/xl1200-emu/src/cpu.rs` — CPU implementation & tests
- `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m1_1/handoff.md` — Handoff report

## Change Tracker
- **Files modified**: `crates/xl1200-emu/src/cpu.rs`
- **Build status**: PASS (all 59 tests across workspace pass)
- **Pending issues**: none

## Quality Status
- **Build/test result**: PASS (ivory-core: 0, ivory-disasm: 2, ivory-rom: 0, ivory-tape: 5, xl1200-emu unit: 36, e2e_fep_tests: 16)
- **Lint status**: 0 violations in `cpu.rs`
- **Tests added/modified**: 4 new comprehensive unit tests in `cpu.rs` (`test_strict_nil_truthiness`, `test_fullword_call_sequential_advancing`, `test_two_word_stack_frame_finish_and_return`, `test_branch_pop_matrix`)

## Loaded Skills
- none
