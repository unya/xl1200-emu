# Progress — Macroinstruction Groups 5-8 Spec Mining

Last visited: 2026-09-06T10:17:25Z

- [x] Initialized DISPATCH.md, BRIEFING.md, and progress.md
- [x] Investigate ground truth sources:
  - [x] Opcode definitions in `og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~`
  - [x] Implementation details in `linux-vlm/alpha-emulator/` (`ifuninst.as`, `imacinst.lisp`, `ifunbnum.as`, `idouble.as`, `ifunmath.as`, `ifunfcal.as`, `imacgene.lisp`, `ifunfext.as`, `c-emulator/emulator.c`)
  - [x] Current emulator state in `crates/ivory-core/src/instruction.rs`, `crates/xl1200-emu/src/cpu.rs`, and `crates/xl1200-emu/src/subprimitives/`
- [x] Analyze Group 5: Instance variables & Flavors/CLOS (11 opcodes: PUSH/POP/MOVEM_IV, PUSH_ADDR_IV, ORDERED variants, INSTANCE_REF/SET/LOC)
- [x] Analyze Group 6: Bignum & extended arithmetic (7 opcodes: ADD/SUB/MUL/DIV_BIGNUM_STEP, LSHC_BIGNUM_STEP, MULTIPLY_DOUBLE, DOUBLE_FLOAT_OP)
- [x] Analyze Group 7: Function calling & non-local exits (9 primary opcodes: TAKE_VALUES, LOCATE_LOCALS, CATCH_OPEN/CLOSE, GENERIC/MESSAGE_DISPATCH, plus call/return cross-references)
- [x] Analyze Group 8: Physical word bitfield ops (4 opcodes: P_LDB, P_TAG_LDB, P_DPB, P_TAG_DPB, plus LDB/DPB cross-references)
- [x] Discovered and fully probed all 31 opcodes across the 4 groups
- [x] Compile comprehensive report (`report.md`)
- [x] Write 5-component handoff report (`handoff.md`)
- [x] Send completion message to parent
