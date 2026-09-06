## 2026-09-06T10:12:21Z

You are teamwork_preview_spec_miner_macro_g5_g8.
Working directory: /home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_macro_g5_g8/
Read ORIGINAL_REQUEST.md at /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md (specifically follow-up ## Follow-up — 2026-09-06T10:10:35Z).

Your mission is Specification Mining for Ivory Macroinstruction Groups 5 through 8:
- Group 5: Instance variables & Flavors/CLOS (INSTANCE_REF/SET/LOC, PUSH/POP/MOVEM_INSTANCE_VARIABLE).
- Group 6: Bignum & extended arithmetic (ADD/SUB/MUL/DIV_BIGNUM_STEP, LSHC_BIGNUM_STEP, MULTIPLY_DOUBLE, DOUBLE_FLOAT_OP).
- Group 7: Function calling & non-local exits (TAKE_VALUES, LOCATE_LOCALS, CATCH_OPEN/CLOSE, GENERIC/MESSAGE_DISPATCH).
- Group 8: Physical word bitfield ops (P_LDB, P_TAG_LDB, P_DPB, P_TAG_DPB).

Consult the ground truth sources:
- og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~
- linux-vlm/alpha-emulator/
- crates/xl1200-emu/src/subprimitives/
- crates/ivory-core/src/instruction.rs
- crates/xl1200-emu/src/cpu.rs

Deliverables:
1. Enumerate every opcode in Groups 5-8 with exact opcode values (octal/hex/decimal), instruction format (packed halfword vs fullword), operand modes, stack effects, and trap/fault conditions.
2. Cross-reference with existing codebase in `crates/xl1200-emu/src/subprimitives/`, `crates/ivory-core/src/instruction.rs`, and `crates/xl1200-emu/src/cpu.rs` to identify what is currently missing, partial, or stubbed.
3. Provide precise Rust implementation guidelines and stack transition contracts for each opcode.
4. Save your comprehensive report to `/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_macro_g5_g8/report.md` and complete your handoff in `/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_macro_g5_g8/handoff.md`.
Communicate via send_message to orchestrator when done.
