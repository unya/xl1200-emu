# Progress — Worker Milestone 1 CPU

Last visited: 2026-09-05T04:17:30Z

## Status
- [x] Read DISPATCH.md, ORIGINAL_REQUEST.md, AGENTS.md, PROJECT.md, survey handoffs
- [x] Baseline test suite and cycle trace verification
- [x] Implement Milestone 1 CPU changes in `crates/xl1200-emu/src/cpu.rs`:
  - [x] Strict NIL truthiness (`is_nil` evaluates only `DataType::Nil` as false)
  - [x] Branch pop count alignment with authentic `ibranchcond` microcode matrix
  - [x] Authentic 2-word stack frame header (`FP+0`: Continuation, `FP+1`: Control Register)
  - [x] Dynamic caller FP and LP computation in `ReturnSingle` and `ReturnMultiple`
  - [x] Sequential caller advancing on fullword calls (`START-CALL`: `CallIndirect`, `CallCompiledEven`, `CallCompiledOdd`, and prefetch variants) without immediate jump on `CdrCode::Jump`
  - [x] CAR / CDR list semantics returning `DataType::Nil` on nil/null pointers and empty lists
- [x] Add comprehensive unit tests in `cpu.rs`:
  - `test_strict_nil_truthiness`
  - `test_fullword_call_sequential_advancing`
  - `test_two_word_stack_frame_finish_and_return`
  - `test_branch_pop_matrix`
- [x] Run full workspace test suite (59 tests pass cleanly)
- [x] Run stepping verification past Cycle 470 (verified up to 500 and 1000 cycles without jumping to unmapped memory)
- [x] Write handoff.md and send completion message
