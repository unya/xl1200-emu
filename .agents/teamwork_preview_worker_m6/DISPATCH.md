## 2026-09-06T10:19:28Z

You are teamwork_preview_worker_m6.
Working directory: /home/pl/projects/ivory/.agents/teamwork_preview_worker_m6/

Read the authoritative user request at:
/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md
specifically the latest request under `## Follow-up — 2026-09-06T10:10:35Z`.

MANDATORY INTEGRITY WARNING:
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

MANDATORY SPECIFICATION REPORTS:
Carefully read the survey reports:
- /home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_macro_g1_g4/report.md
- /home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_macro_g5_g8/report.md
These files contain the exact opcode numbers, operand modes, stack transitions, and bitfield mechanics.

TASK: Milestone M6 (Macroinstructions Part 1: Groups 1, 3, 4, 8)
Implement full, authentic execution in `crates/xl1200-emu/src/cpu.rs` and `crates/xl1200-emu/src/subprimitives/`:
1. Group 1: Logic, bitwise, and field manipulation:
   - `ROT` (0o220): 32-bit circular left rotation by (count & 0x1F) bits. Both operands must be Fixnum. Pushes Fixnum result.
   - `LSH` (0o221): 32-bit logical shift. Positive shifts left, negative shifts right (zero-filled). Magnitude >= 32 returns 0. Both operands must be Fixnum. Pushes Fixnum result.
   - `ALU` (0o214): Internal register `0o0013` (`ALU_AND_ROTATE_CONTROL`) controls operation (16 boolean ops, byte rotate/mask, adder).
   - `STORE_CONDITIONAL` (0o233): Atomic test-and-set. Reads memory at locative address, checks if tag & data match old value (ignoring CDR). If matched, stores new value (preserving existing memory CDR code) and pushes Symbol T. If mismatched, pushes Symbol NIL.
   - `TAG` (0o12): Pushes Fixnum of the DTP tag of the operand.
   - `SET_TAG` (0o327): Replaces the DTP tag of the word with tag specified by second operand (Fixnum).
   - `DEREFERENCE` (0o13): Follows pointer indirection (`OneQForward`, `HeaderForward`, etc.) until reaching non-forwarded word.
   - `MERGE_CDR_NO_POP` (0o342): Overwrites CDR code of TOS with CDR code of operand without popping stack.
   - `SET_CDR_CODE_1` (0o146), `SET_CDR_CODE_2` (0o147): Sets CDR code of target/TOS to 1 or 2.
2. Group 3: Type predicates and loop conditionals:
   - `TYPE_MEMBER_0..7` (0o40..0o47): 64-bit type mask checking. Extracts DTP tag, shifts immediate 8-bit slice across 64-bit mask, testing `((mask >> tag) & 1) != 0`. Pushes Symbol T or NIL (or no-pop variants).
   - `UNSIGNED_LESSP` (0o331) & `UNSIGNED_LESSP_NO_POP` (0o335): Unsigned 32-bit integer comparison.
   - `LOOP_INCREMENT_TOS_LESS_THAN` (0o375): Increments TOS Fixnum by 1. If < operand Fixnum, branches to target offset. Otherwise falls through.
   - `LOOP_DECREMENT_TOS` (0o175): Validates TOS is Fixnum. Decrements by 1. If > 0, branches to target offset. Otherwise falls through.
3. Group 4: List, search, and logic variables:
   - `RGETF` (0o225): Searches property list in reverse/standard order for indicator key, returns value.
   - `MEMBER` (0o226): Searches list for element using `eq` / `eql`.
   - `ASSOC` (0o227): Searches alist for pair matching key.
   - `UNIFY` (0o237): Unification step / Robinson unification or clean exception trap per Genera contract.
   - `LOGIC_TAIL_TEST` (0o14): Tests if tail of list is unbound logic variable.
   - `PUSH_GLOBAL_LOGIC_VARIABLE` (0o55), `PUSH_LOCAL_LOGIC_VARIABLES` (0o103): Creates logic variable bindings.
4. Group 8: Physical word bitfield ops:
   - `P_LDB` (0o172): Reads word from memory at pointer address, extracts bitfield specified by byte specifier operand (position and size), pushes Fixnum.
   - `P_TAG_LDB` (0o173): Reads word from memory, extracts bitfield from 8-bit tag byte, pushes Fixnum.
   - `P_DPB` (0o372): Deposits Fixnum newbyte into memory word data payload according to byte specifier.
   - `P_TAG_DPB` (0o373): Deposits Fixnum into memory word tag byte.

VERIFICATION:
- Add or run unit tests verifying these instructions.
- Run: `nix develop --command cargo test --workspace`
- Verify that all existing tests pass and new instruction unit tests pass.
- Write your completion report to `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m6/report.md` and complete your handoff to `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m6/handoff.md`.
Use `send_message` to notify the orchestrator when done.

## 2026-09-06T10:30:07Z
**Context**: Milestone M6 implementation
**Content**: Heartbeat check: please update your progress.md with your current progress.
**Action**: Update progress.md and report current status.

