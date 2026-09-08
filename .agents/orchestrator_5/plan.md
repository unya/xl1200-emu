# Execution Plan: Symbolics UX1200 Coprocessor Boot and FEP Interaction

## Milestone 1: Authentic UX1200 Firmware Loading & Life Support Architecture
- Scope:
  - Add/extend `HostPersonality::UX1200` (`SystemTypeUX1200S = 0o1012`) in `crates/xl1200-emu/src/life_support/mod.rs` and `comm_area.rs`.
  - Fix `LifeSupportManager::init` dynamic PROM sizing: `rom_base = bus.rom.word_count()` (18,464 words for Solstice UX, 17,120 for MacIvory).
  - Add slot definition and polling increment for `device_prom_reset_request_count` upon `BootReset` and `DevicePROMReset`.
  - Update `crates/xl1200-emu/src/main.rs` to default `--ux1200` to `genera-original/sun/sun-ux-support/ifep/solstice-device.prom`.
  - Verify clean boot from reset vector `0o777400100` into `IFEP-Kernel` at word 17,952.
- Worker: `worker_m1`
- Reviewers: `reviewer_m1_1`, `reviewer_m1_2`
- Challengers: `challenger_m1_1`, `challenger_m1_2`
- Auditor: `auditor_m1_1`

## Milestone 2: FEP Diagnostic & Status Probing Harness (Phase 1 Priority)
- Scope:
  - Implement automated diagnostic test harness modeled on Sun-UX `test.c` / `test-ivory`:
    - Communication area validation: `'EMBD'`, `version == 1`, `system_type == 0o1012`.
    - `device_prom_reset_request_count` transitions: confirms counter increments across simulated reset requests.
    - `fep_status` state transitions: senses `HaltedFEPStatus` -> `RunningFEPStatus` and verifies `fep_busy` and `fep_error` flags.
    - Zero regressions in existing workspace test suite.
- Worker: `worker_m2`
- Reviewers: `reviewer_m2_1`, `reviewer_m2_2`
- Challengers: `challenger_m2_1`, `challenger_m2_2`
- Auditor: `auditor_m2_1`

## Milestone 3: Autoboot Cold Load Command Execution (Phase 2 Priority)
- Scope:
  - Implement scripted interaction matching `autoboot.c` and `cold_x.c`:
    - Display output queue decoding (`clsoDrawChar`, `clsoSetCursorpos`, `clsoClearRestOfLine`, `clsoClearRestOfWindow`, `clsoLozengedChar`).
    - Keystroke injection via `clsoInputChar` (0200L) with `ASCIItoLispM` translation (`\n` -> `SK_Return` 0215, `\r` -> `SK_Line` 0212, DEL -> `SK_Rubout` 0207).
    - Flow control respecting `fep_status == RunningFEPStatus && !fep_busy && !fep_error`.
    - Automated runner executing resident FEP commands (`Show Status`, `Help`, `Hello`) and verifying genuine response text and return to `FEP> `.
- Worker: `worker_m3`
- Reviewers: `reviewer_m3_1`, `reviewer_m3_2`
- Challengers: `challenger_m3_1`, `challenger_m3_2`
- Auditor: `auditor_m3_1`

## Milestone 4: Interactive Terminal Streaming & Acceptance Suite (Phase 3 Priority)
- Scope:
  - Connect host stdin and stdout to Cold Load queues in headless CLI mode (`--ux1200 --no-gui`).
  - Terminal formatting / ANSI control integration.
  - End-to-end regression validation: `nix develop --command cargo test --workspace`.
  - Comprehensive acceptance tests validating requirements R1-R5.
- Worker: `worker_m4`
- Reviewers: `reviewer_m4_1`, `reviewer_m4_2`
- Challengers: `challenger_m4_1`, `challenger_m4_2`
- Auditor: `auditor_m4_1`
