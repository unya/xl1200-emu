## 2026-09-05T14:48:04Z

<USER_REQUEST>
You are a Worker agent.
Your working directory is: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m1/`
Authoritative requirements file: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (You MUST read this file first before starting work).
Project specification report: `/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_macro_inst/report.md` (Read this file for complete opcode numbers, bitfield math, stack contracts, and edge cases).
Project plan: `/home/pl/projects/ivory/PROJECT.md`
Project root: `/home/pl/projects/ivory/`

## Exclusive File Write Ownership
You own:
- `crates/ivory-core/src/instruction.rs`
- `crates/xl1200-emu/src/cpu.rs`
- `crates/xl1200-emu/tests/macroinstruction_tests.rs` (create new test file)

DO NOT modify files outside your ownership scope.

## Objective
Implement and verify Milestone 1: Extended Ivory Macroinstruction Set according to the authoritative specifications in `/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_macro_inst/report.md`:

1. **Opcode Constants** in `crates/ivory-core/src/instruction.rs`:
   - `LDB = 0o0170`
   - `DPB = 0o0370`
   - `CHAR_LDB = 0o0171`
   - `CHAR_DPB = 0o0371`
   - `AREF_1 = 0o0312`
   - `ASET_1 = 0o0310`
   - `ALOC_1 = 0o0313`
   - `SETUP_1D_ARRAY = 0o0003`
   - `ARRAY_LEADER = 0o0316`
   - `STORE_ARRAY_LEADER = 0o0314`
   - `ALOC_LEADER = 0o0317`
   - `RETURN_MULTIPLE = 0o0104`
   - `FINISH_CALL_N = 0o0134`
   - `FINISH_CALL_N_APPLY = 0o0135`
   - `FLOOR = 0o0205`
   - `CEILING = 0o0204`
   - `TRUNCATE = 0o0206`
   - `ROUND = 0o0207`
   - `RATIONAL_QUOTIENT = 0o0211`

2. **CPU Execution Pipeline** in `crates/xl1200-emu/src/cpu.rs`:
   Implement dispatch for all the above instructions following the exact stack dynamics and algorithms detailed in Section 1, 2, 3, and 4 of `report.md`:
   - Byte field ops (`Ldb`, `Dpb`, `CharLdb`, `CharDpb`): handle 10-bit immediate operand (rotation/position in `<4:0>`, size-1 in `<9:5>`), rotation math, masking, fixnum/character typing.
   - 1D Array ops (`Aref1`, `Aset1`, `Aloc1`, `Setup1DArray`, `ArrayLeader`, `StoreArrayLeader`): header validation (`DataType::HeaderI`), bounds checking (`index < length`), element addressing (`header + 1 + index`), leader addressing (`header - 1 - index`), locative generation (`DataType::Locative`).
   - Function Calling/Return (`ReturnMultiple`, `FinishCallN`): caller Value Disposition handling (`Effect`, `Value`, `Multiple`), stack pointer and frame pointer alignment.
   - Arithmetic (`Floor`, `Ceiling`, `Truncate`, `Round`, `RationalQuotient`): return both quotient and remainder (two values pushed on stack) for Floor/Ceiling/Truncate/Round; exact division for RationalQuotient.

3. **Unit Tests** in `crates/xl1200-emu/tests/macroinstruction_tests.rs`:
   Write unit tests exercising each instruction with nominal values, boundary conditions, and edge cases listed in Section 7 of `report.md`.

4. **Verification**:
   Execute:
   - `nix develop --command cargo test -p xl1200-emu --test macroinstruction_tests`
   - `nix develop --command cargo test --workspace`
   Ensure 100% tests pass with 0 warnings/errors.

## MANDATORY INTEGRITY WARNING
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

## Completion Requirements
- Update `progress.md` with progress and timestamps.
- Ensure all workspace tests pass.
- Commit clean working copy changes via `jj commit -m "Implement Ivory Milestone 1: Extended Macroinstruction Set" --no-pager`.
- Write `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m1/handoff.md` with:
  - Observation
  - Logic Chain
  - Caveats
  - Conclusion
  - Verification Commands and Results
- Send message back to parent when done.
</USER_REQUEST>
