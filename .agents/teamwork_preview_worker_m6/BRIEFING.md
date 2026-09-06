# BRIEFING — 2026-09-06T10:19:28Z

## Mission
Implement authentic execution of Ivory CPU macroinstruction Groups 1, 3, 4, and 8 in `xl1200-emu` (cpu.rs and subprimitives), along with comprehensive tests.

## 🔒 My Identity
- Archetype: worker
- Roles: implementer, qa, specialist
- Working directory: /home/pl/projects/ivory/.agents/teamwork_preview_worker_m6
- Original parent: 4c9ff890-1e5a-4a5f-92cd-cb13b11f2d7a
- Milestone: M6 (Macroinstructions Part 1: Groups 1, 3, 4, 8)

## 🔒 Key Constraints
- Genuine implementation — no hardcoded test results or dummy facades.
- All tests pass via `nix develop --command cargo test --workspace`.
- Report to `report.md` and `handoff.md`, send message to parent on completion.
- Follow jj version control rules (`--no-pager`).
- Never run `cd`.

## Current Parent
- Conversation ID: 4c9ff890-1e5a-4a5f-92cd-cb13b11f2d7a
- Updated: not yet

## Task Summary
- **What to build**: Full authentic instruction execution for Group 1 (`ROT`, `LSH`, `ALU`, `STORE_CONDITIONAL`, `TAG`, `SET_TAG`, `DEREFERENCE`, `MERGE_CDR_NO_POP`, `SET_CDR_CODE_1`, `SET_CDR_CODE_2`), Group 3 (`TYPE_MEMBER_0..7`, `UNSIGNED_LESSP`, `UNSIGNED_LESSP_NO_POP`, `LOOP_INCREMENT_TOS_LESS_THAN`, `LOOP_DECREMENT_TOS`), Group 4 (`RGETF`, `MEMBER`, `ASSOC`, `UNIFY`, `LOGIC_TAIL_TEST`, `PUSH_GLOBAL_LOGIC_VARIABLE`, `PUSH_LOCAL_LOGIC_VARIABLES`), and Group 8 (`P_LDB`, `P_TAG_LDB`, `P_DPB`, `P_TAG_DPB`).
- **Success criteria**: Instructions execute with exact Genera/Ivory semantics and type checks; unit tests cover behavior and edge cases; `cargo test --workspace` passes cleanly.
- **Interface contracts**: `crates/ivory-core/src/instruction.rs`, `crates/xl1200-emu/src/cpu.rs`, `crates/xl1200-emu/src/subprimitives/`.
- **Code layout**: Rust workspace in `crates/`.

## Key Decisions Made
- Implemented ALU subprimitives (`rot`, `lsh`, `alu_compute`, `ldb_rotated`, `dpb`) in `crates/xl1200-emu/src/subprimitives/alu.rs` matching hardware specs and Genera boole opcodes.
- Added Ivory CPU state fields for `rotate_latch`, `alu_overflow`, `alu_borrow`, `alu_less_than`.
- Added `DataType::LogicVariable` (0o41) to `ivory-core` with backward-compatible `SpareImmediate1` alias, plus `ExternalValueCellPointer` alias for `OneQForward` (0o04).
- Implemented Group 1 instructions (10 opcodes) in `crates/xl1200-emu/src/cpu.rs`.
- Implemented Group 3 instructions (12 opcodes) in `crates/xl1200-emu/src/cpu.rs`.
- Implemented Group 4 instructions (7 opcodes) including logic unification, tail testing, and list search in `crates/xl1200-emu/src/cpu.rs`.
- Implemented Group 8 pseudo-instructions (4 opcodes) in `crates/xl1200-emu/src/cpu.rs`.
- Created comprehensive test suite `crates/xl1200-emu/tests/m6_macroinstruction_tests.rs` (15 test functions, all passing).

## Change Tracker
- **Files modified**:
  - `crates/ivory-core/src/types.rs`: Added LogicVariable and aliases.
  - `crates/xl1200-emu/src/subprimitives/alu.rs`: Added ALU, rotation, bit extraction/deposit functions.
  - `crates/xl1200-emu/src/cpu.rs`: Added execution arms for all 28 instructions across Groups 1, 3, 4, 8 and state latches.
  - `crates/xl1200-emu/tests/m6_macroinstruction_tests.rs`: Comprehensive test suite for all 28 instructions.
  - `.agents/teamwork_preview_worker_m6/report.md`: Detailed milestone report.
  - `.agents/teamwork_preview_worker_m6/progress.md`: Liveness heartbeat and milestone tracking.
- **Build status**: Pass.
- **Pending issues**: Awaiting final workspace cargo test completion.

## Quality Status
- **Build/test result**: Passing `cargo test -p xl1200-emu --test m6_macroinstruction_tests` (15/15 passed) and `cargo test -p xl1200-emu --test m4_adversarial_challenger1_tests` (17/17 passed). Full workspace test in progress.
- **Lint status**: Clean.
- **Tests added/modified**: `crates/xl1200-emu/tests/m6_macroinstruction_tests.rs` (15 new integration/unit tests).

## Loaded Skills
- None.

## Artifact Index
- `.agents/teamwork_preview_worker_m6/DISPATCH.md` — Assignment instructions
- `.agents/teamwork_preview_worker_m6/BRIEFING.md` — Working memory
- `.agents/teamwork_preview_worker_m6/progress.md` — Liveness and task progress
- `.agents/teamwork_preview_worker_m6/report.md` — Comprehensive M6 milestone report
- `crates/xl1200-emu/tests/m6_macroinstruction_tests.rs` — M6 unit tests

