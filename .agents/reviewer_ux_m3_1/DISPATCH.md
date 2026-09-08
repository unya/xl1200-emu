# Task Assignment: Milestone 3 Reviewer 1

## Role & Objectives
You are `teamwork_preview_reviewer` assigned to `.agents/reviewer_ux_m3_1`.
Review the Milestone 3 implementation against authoritative Sun-UX specifications (`autoboot.c`, `cold_x.c`, `symbolics_characters.h`, `life.h`, `embed.h`).

## Authoritative Inputs
1. User Request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (specifically R3 & Phase 2 Priority)
2. Project Plan: `/home/pl/projects/ivory/PROJECT.md`
3. Worker Handoff: `/home/pl/projects/ivory/.agents/worker_ux_m3/handoff.md`
4. Codebase: `crates/xl1200-emu/src/life_support/cold_load.rs`, `crates/xl1200-emu/src/life_support/mod.rs`, `crates/xl1200-emu/tests/ux1200_autoboot_tests.rs`

## Review Criteria
1. Display Packet Decoding: Verify `DisplayPacket` decodes opcodes 0, 1, 2, 3, 4, 5, 10, 11, 12, handling both 24-bit and 16-bit shift formats.
2. Keyboard Injection & Translation: Verify `make_input_char_packet` (0200L) with modifier bitmasks, and verify the Sun-UX `ASCIItoLispM` translation table (`\n` -> 0215 Return, `\r` -> 0212 Line, DEL -> 0207 Rubout, Tab, Esc).
3. Flow Control: Verify `can_inject_input` strictly evaluates `fep_status == Running && !fep_busy && !fep_error && space > 0`.
4. Command Runner: Verify `AutobootRunner` command execution, prompt detection, and rubout editing.
5. Verification Commands: Run `cargo test --test ux1200_autoboot_tests` and `./scripts/test_1gb.sh`.

Write your review, findings, and verdict (`APPROVE` / `REQUEST_CHANGES`) to `handoff.md` and report back via `send_message`.

## 2026-09-08T13:28:14Z
You are teamwork_preview_reviewer assigned to .agents/reviewer_ux_m3_1.
Read /home/pl/projects/ivory/.agents/reviewer_ux_m3_1/DISPATCH.md first.
Authoritative user request: /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md.
Project plan: /home/pl/projects/ivory/PROJECT.md.
Worker handoff: /home/pl/projects/ivory/.agents/worker_ux_m3/handoff.md.
Review Milestone 3 implementation against Sun-UX specs (autoboot.c, cold_x.c, symbolics_characters.h, life.h, embed.h).
Verify display packet decoding (opcodes 0, 1, 2, 3, 4, 5, 10, 11, 12), keyboard packet construction (clsoInputChar 0200L, modifiers), ASCIItoLispM translation table, flow control gating, and AutobootRunner.
Run tests and write verdict (APPROVE / REQUEST_CHANGES) to handoff.md.
Report back via send_message.

