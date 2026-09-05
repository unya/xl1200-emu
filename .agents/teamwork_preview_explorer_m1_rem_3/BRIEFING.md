# BRIEFING — 2026-09-05T02:29:45Z

## Mission
Investigate ENTRY_REST argument unpacking, stack bounds safety on caller frame size, and FINISH_CALL_N operand representation to formulate remediation strategy for Worker M1.

## 🔒 My Identity
- Archetype: explorer
- Roles: investigator, synthesis
- Working directory: /home/pl/projects/ivory/.agents/teamwork_preview_explorer_m1_rem_3
- Original parent: 50416c9b-bc18-4f33-9caa-f0ad14bfa549
- Milestone: Milestone 1 Remediation

## 🔒 Key Constraints
- Read-only investigation — do NOT implement
- Do NOT modify source code files
- Use send_message to report to parent (id: 50416c9b-bc18-4f33-9caa-f0ad14bfa549)

## Current Parent
- Conversation ID: 50416c9b-bc18-4f33-9caa-f0ad14bfa549
- Updated: 2026-09-05T02:24:31Z

## Investigation State
- **Explored paths**: `DISPATCH.md`, `ORIGINAL_REQUEST.md`, `Challenger 2 handoff.md`, `crates/xl1200-emu/src/cpu.rs`, `tests/m1_adversarial_tests.rs`, `linux-vlm/c-emulator/emulator.c`, `linux-vlm/alpha-emulator/ifuncom1.as`, `fcallmac.lisp`, `og2/combined-release/sys.sct/i-sys/opdef.lisp`, `i-compiler/disassemble.lisp`.
- **Key findings**:
  1. `ENTRY_REST_*`: Unpack `supplied` from `(control & 0xFF).saturating_sub(2)` because `control & 0xFF` includes 2 frame header words.
  2. `RETURN_SINGLE` / `RETURN_MULTIPLE`: Discard `return_val` when `val_disp == 0` (`ValueDispositionEffect`). Restore `pc` from `ret_cont` (caller return address in frame header), and restore `reg::CONTINUATION` from `bus.read_word(new_fp)`.
  3. Stack bounds underflow: Add bounds check `self.state.fp.as_u32() >= caller_frame_size` before subtraction, clamping to `Address(0)`. Invert/update Challenger 2's vulnerability proof test accordingly.
  4. `FINISH_CALL_N`: Authentic bytecode immediate operand is `N + 1`, whereas synthetic tests constructed `N`.
  5. MacIvory Cycle 116 Halt Root Cause: `SETUP_1D_ARRAY` in `cpu.rs` pushes 1 word instead of 4 words per Ivory architecture contract (`opdef.lisp`), misaligning the stack by 3 words and causing Cycle 103 `BranchTrueExtraPop` to jump into literal data words.
- **Unexplored areas**: None for this investigation scope.

## Key Decisions Made
- Formulate complete code snippets and drop-in patches for Worker M1 to fix all 5 failing adversarial tests and the MacIvory Cycle 116 halt.

## Artifact Index
- /home/pl/projects/ivory/.agents/teamwork_preview_explorer_m1_rem_3/DISPATCH.md — Task assignment
- /home/pl/projects/ivory/.agents/teamwork_preview_explorer_m1_rem_3/BRIEFING.md — Persistent working memory
- /home/pl/projects/ivory/.agents/teamwork_preview_explorer_m1_rem_3/progress.md — Liveness heartbeat
- /home/pl/projects/ivory/.agents/teamwork_preview_explorer_m1_rem_3/remediation_report.md — Detailed technical remediation report
- /home/pl/projects/ivory/.agents/teamwork_preview_explorer_m1_rem_3/handoff.md — 5-component hard handoff report
