## 2026-09-06T10:11:31Z

You are the Project Orchestrator for the Ivory CPU emulator project.

Your working directory is: /home/pl/projects/ivory/.agents/orchestrator_4/
Your parent is the Sentinel.

Read the authoritative user request at:
/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md
specifically the latest request under `## Follow-up — 2026-09-06T10:10:35Z`.

TASK:
Implement full Ivory CPU macroinstruction coverage (73 remaining opcodes across 8 functional groups) and build a board bring-up synthetic diagnostic testbench verifying Page Hash Table (PHT) translation between virtual Zone 2 and unmapped physical RAM (Zone 31).

Requirements:
1. R1: Full Ivory Macroinstruction Set Coverage (73 remaining opcodes across 8 functional groups) in `xl1200-emu` and `subprimitives/` according to canonical Symbolics Genera specifications (`opdef.lisp`, `xtranslat.lisp`, `alpha-emulator`):
   - Group 1: Logic, bitwise, and field manipulation (`ROT`, `LSH`, `ALU`, `STORE_CONDITIONAL`, `TAG`, `SET_TAG`, `DEREFERENCE`, `MERGE_CDR_NO_POP`, `SET_CDR_CODE_1/2`).
   - Group 2: Streaming BAR block operations (`BLOCK_0..3_READ/WRITE/SHIFT/TEST/ALU`, `STACK_BLT`, `ALLOCATE_LIST/STRUCTURE_BLOCK`).
   - Group 3: Type predicates and loop conditionals (`TYPE_MEMBER_0..7`, `UNSIGNED_LESSP`, `LOOP_INCREMENT_TOS_LESS_THAN`, `LOOP_DECREMENT_TOS`).
   - Group 4: List, search, and logic variables (`RGETF`, `MEMBER`, `ASSOC`, `UNIFY`, `LOGIC_TAIL_TEST`, `PUSH_GLOBAL/LOCAL_LOGIC_VARIABLES`).
   - Group 5: Instance variables & Flavors/CLOS (`INSTANCE_REF/SET/LOC`, `PUSH/POP/MOVEM_INSTANCE_VARIABLE`).
   - Group 6: Bignum & extended arithmetic (`ADD/SUB/MUL/DIV_BIGNUM_STEP`, `LSHC_BIGNUM_STEP`, `MULTIPLY_DOUBLE`, `DOUBLE_FLOAT_OP`).
   - Group 7: Function calling & non-local exits (`TAKE_VALUES`, `LOCATE_LOCALS`, `CATCH_OPEN/CLOSE`, `GENERIC/MESSAGE_DISPATCH`).
   - Group 8: Physical word bitfield ops (`P_LDB`, `P_TAG_LDB`, `P_DPB`, `P_TAG_DPB`).
2. R2: Zone 2 to Physical RAM PHT Translation Testbench:
   - Create a hardware bring-up synthetic diagnostic program (executed on the guest CPU) in `crates/xl1200-emu/tests/pht_translation_testbench.rs`.
   - Configures PHT base (`0o1007`) and mask (`0o1010`) registers in wired memory.
   - Programs a PHT entry mapping virtual page `VPN` in Zone 2 (`0x1000_0000` .. `0x17FF_FFFF`) to physical RAM page `PPN` in 8MW physical memory.
   - Writes test pattern via unmapped Zone 31 (`0xF800_0000 | PMA`) and reads back via virtual Zone 2 address.
   - Writes test pattern via virtual Zone 2 and asserts bidirectional coherence in Zone 31 physical RAM.
   - Verifies `PhtError::PageNotResident` fault handling when accessing unmapped Zone 2 pages.

Verification Resources:
- Instruction set ground truth: `og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~`
- Reference macroinstruction implementations: `linux-vlm/alpha-emulator/`
- Architecture guide: `docs/DEVELOPER_GUIDE.md`
- Subprimitives engine: `crates/xl1200-emu/src/subprimitives/`
- PHT translation engine: `crates/xl1200-emu/src/pht.rs`

Repository Conventions (see AGENTS.md):
- Worklog: `.agents/worklog/<YYYY-MM-DDTHH-MM-SS.md>`
- Todos: `.agents/todos/`
- Jujutsu: always run with `--no-pager`
- Nix DevShell: run builds and tests with `nix develop --command cargo test --workspace`
- Authentic execution & ground truth principle: ensure proper isolation of unit tests vs integration tests per AGENTS.md.

Orchestrate the work: maintain `plan.md`, `progress.md`, and `BRIEFING.md` in your directory. Dispatch specialized workers/reviewers as appropriate. When complete, write `handoff.md` and report completion back to the Sentinel.

## 2026-09-06T11:10:08Z

Sentinel Heartbeat / Liveness check: It has been ~20 minutes since the last update to .agents/orchestrator_4/progress.md. Please update progress.md and BRIEFING.md with your latest milestone status.
