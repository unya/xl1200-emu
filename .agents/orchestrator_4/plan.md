# Plan: Full Ivory Macroinstruction Set Coverage & PHT Translation Testbench

## Objective
Implement full Ivory CPU macroinstruction coverage (73 remaining opcodes across 8 functional groups) in `xl1200-emu` and `subprimitives/` according to canonical Symbolics Genera specifications, and build a board bring-up synthetic diagnostic testbench verifying PHT translation between virtual Zone 2 and unmapped physical RAM (Zone 31).

## Phases & Milestones

### Phase 0: Survey & Technical Exploration (Current)
- Spawn 3 parallel Survey Explorers / Spec Miners:
  1. `teamwork_preview_spec_miner_macro_g1_g4`: Specification mining for Groups 1-4 opcodes (`opdef.lisp`, `alpha-emulator`, `instruction.rs`, `cpu.rs`).
  2. `teamwork_preview_spec_miner_macro_g5_g8`: Specification mining for Groups 5-8 opcodes (`opdef.lisp`, `alpha-emulator`, `subprimitives/`, `cpu.rs`).
  3. `teamwork_preview_explorer_pht_testbench`: PHT engine analysis, wired memory registers `0o1007`/`0o1010`, Zone 2 MMU mapping, synthetic bring-up testbench design in guest instructions, and test harness architecture.
- Aggregate reports, compile Feature Inventory in `PROJECT.md`, define milestones and interface contracts.

### Phase 1: Dual Track Execution
- **Track A (Implementation Track)**:
  - Milestone M6: Core Logic, Field Ops & Predicates (Groups 1, 3, 8: `ROT`, `LSH`, `ALU`, `STORE_CONDITIONAL`, `TAG`, `SET_TAG`, `DEREFERENCE`, `MERGE_CDR_NO_POP`, `SET_CDR_CODE_1/2`, `TYPE_MEMBER_0..7`, `UNSIGNED_LESSP`, `LOOP_INCREMENT_TOS_LESS_THAN`, `LOOP_DECREMENT_TOS`, `P_LDB`, `P_TAG_LDB`, `P_DPB`, `P_TAG_DPB`).
  - Milestone M7: Streaming BAR Block Ops & List/Search/Logic (Groups 2, 4: `BLOCK_0..3_READ/WRITE/SHIFT/TEST/ALU`, `STACK_BLT`, `ALLOCATE_LIST/STRUCTURE_BLOCK`, `RGETF`, `MEMBER`, `ASSOC`, `UNIFY`, `LOGIC_TAIL_TEST`, `PUSH_GLOBAL/LOCAL_LOGIC_VARIABLES`).
  - Milestone M8: Instance Variables, Bignum & Function Calling (Groups 5, 6, 7: `INSTANCE_REF/SET/LOC`, `PUSH/POP/MOVEM_INSTANCE_VARIABLE`, `ADD/SUB/MUL/DIV_BIGNUM_STEP`, `LSHC_BIGNUM_STEP`, `MULTIPLY_DOUBLE`, `DOUBLE_FLOAT_OP`, `TAKE_VALUES`, `LOCATE_LOCALS`, `CATCH_OPEN/CLOSE`, `GENERIC/MESSAGE_DISPATCH`).
  - Milestone M9: Zone 2 to Physical RAM PHT Translation Bring-up Testbench (`crates/xl1200-emu/tests/pht_translation_testbench.rs`).
- **Track B (Testing & Verification Track)**:
  - E2E Test Writer: Create comprehensive unit test suite in `crates/xl1200-emu/tests/extended_instruction_tests.rs` covering all 8 groups with positive/negative operand handling, stack semantics, and edge cases.
  - Publish `TEST_READY.md`.

### Phase 2: Final Verification, Review, Adversarial Hardening & Audit
- Reviewers (2x) and Challengers (2x) per milestone.
- Forensic Integrity Audit (`teamwork_preview_auditor`).
- Full workspace test pass `nix develop --command cargo test --workspace`.
- Documentation: worklog in `.agents/worklog/`, todo updates, jj commit.
