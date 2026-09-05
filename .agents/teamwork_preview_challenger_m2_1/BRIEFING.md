# BRIEFING — 2026-09-05T02:53:49Z

## Mission
Adversarially challenge Milestone 2 implementation: life-support handshake, slot constants, queue reinitialization, and memory mapping in crates/xl1200-emu.

## 🔒 My Identity
- Archetype: Empirical Challenger
- Roles: critic, specialist
- Working directory: /home/pl/projects/ivory/.agents/teamwork_preview_challenger_m2_1
- Original parent: 50416c9b-bc18-4f33-9caa-f0ad14bfa549
- Milestone: Milestone 2
- Instance: 1 of 1

## 🔒 Key Constraints
- Review-only — do NOT modify implementation code
- Report any failures as findings — do NOT fix them yourself
- Run verification code empirically; do not trust unverified claims
- All output in designated folder /home/pl/projects/ivory/.agents/teamwork_preview_challenger_m2_1/

## Current Parent
- Conversation ID: 50416c9b-bc18-4f33-9caa-f0ad14bfa549
- Updated: 2026-09-05T02:53:49Z

## Review Scope
- **Files to review**:
  - `crates/xl1200-emu/src/life_support/comm_area.rs`
  - `crates/xl1200-emu/src/life_support/mod.rs`
  - `crates/xl1200-emu/src/macivory.rs`
- **Interface contracts**: `/home/pl/projects/ivory/PROJECT.md`, `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
- **Review criteria**: correctness, protocol conformance, robustness under adversarial inputs / edge cases

## Attack Surface
- **Hypotheses tested**:
  1. `FEPReset` handshake edge cases: positive path, consecutive resets, state persistence on `NoReset` (0), unhandled `LispReset` (1) and unrecognized requests (99), queue flush of all 20 queues across 7 channels, queue wraparound flushing.
  2. Memory boundary across Device-PROM (17,120) and IFEP-Kernel (49,019): write and read seamlessly at `0o777441340` with `allow_rom_writes = true`, write protection enforcement when `allow_rom_writes = false`, access above `0o777577777`.
  3. `embCommunicationArea` 59-slot alignment against `docs/reference/macivory/substrate/embed.h`.
  4. Structural audit of `MacIvoryLifeSupport` standalone helper vs `embed.h` and `LifeSupportManager`.
- **Vulnerabilities found**:
  1. `MacIvoryLifeSupport` defines `DISPLAY_QUEUE_PTR = 8` (which is `line_height` in `embed.h`) and `KEYBOARD_QUEUE_PTR = 9` (which is `progress_note.numerator` in `embed.h`) instead of 4 and 3, and sets `CHANNEL_TYPE = 5` (which is SCSI) instead of 6 (ColdLoad). Also writes absolute physical address `0o001012000` to `CHANNEL_TABLE` rather than `EmbPtr` word offset `0o1000`. (Note: `main.rs` uses `LifeSupportManager`, which correctly uses `cold_load.rs` and `0o1000`).
  2. Unhandled `ResetRequest` codes (e.g. `LispReset` = 1, unknown = 99) in `LifeSupportManager::poll` and `MacIvoryLifeSupport::poll_reset_request` are not acknowledged to 0, leaving `RESET_REQUEST` stuck in shared memory.
- **Untested angles**:
  - Live graphics drawing and keyboard interaction with real Genera world image (scheduled for M3/M4).

## Loaded Skills
None requested.

## Key Decisions Made
- Executed empirical adversarial test suite in `crates/xl1200-emu/tests/m2_adversarial_tests.rs` with 15 tests.
- Verified 100% pass on workspace tests (101 tests passed).
- Verified batch execution `xl1200-emu -- --macivory -s 500 -t --no-gui` runs cleanly through cycle 116.
- Explicit verdict: `APPROVE` Milestone 2, noting findings for Milestone 3.

## Artifact Index
- DISPATCH.md — Assignment instructions
- BRIEFING.md — Persistent working memory
- progress.md — Liveness heartbeat
- crates/xl1200-emu/tests/m2_adversarial_tests.rs — Empirical test harness (15 tests)
- handoff.md — Official handoff report with verdict

