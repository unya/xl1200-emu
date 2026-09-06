## 2026-09-06T10:12:21Z
You are teamwork_preview_spec_miner_macro_g1_g4.
Working directory: /home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_macro_g1_g4/
Read ORIGINAL_REQUEST.md at /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md (specifically follow-up ## Follow-up — 2026-09-06T10:10:35Z).

Your mission is Specification Mining for Ivory Macroinstruction Groups 1 through 4:
- Group 1: Logic, bitwise, and field manipulation (ROT, LSH, ALU, STORE_CONDITIONAL, TAG, SET_TAG, DEREFERENCE, MERGE_CDR_NO_POP, SET_CDR_CODE_1/2).
- Group 2: Streaming BAR block operations (BLOCK_0..3_READ/WRITE/SHIFT/TEST/ALU, STACK_BLT, ALLOCATE_LIST/STRUCTURE_BLOCK).
- Group 3: Type predicates and loop conditionals (TYPE_MEMBER_0..7, UNSIGNED_LESSP, LOOP_INCREMENT_TOS_LESS_THAN, LOOP_DECREMENT_TOS).
- Group 4: List, search, and logic variables (RGETF, MEMBER, ASSOC, UNIFY, LOGIC_TAIL_TEST, PUSH_GLOBAL/LOCAL_LOGIC_VARIABLES).

Consult the ground truth sources:
- og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~
- linux-vlm/alpha-emulator/
- crates/ivory-core/src/instruction.rs
- crates/xl1200-emu/src/cpu.rs

Deliverables:
1. Enumerate every opcode in Groups 1-4 with exact opcode values (octal/hex/decimal), instruction format (packed halfword vs fullword), operand modes, stack effects, and trap/fault conditions.
2. Cross-reference with existing codebase to identify what is currently missing, partial, or stubbed in `instruction.rs` and `cpu.rs`.
3. Provide precise Rust implementation guidelines and stack transition contracts for each opcode.
4. Save your comprehensive report to `/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_macro_g1_g4/report.md` and complete your handoff in `/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_macro_g1_g4/handoff.md`.
Communicate via send_message to orchestrator when done.
