# Task Assignment: Worker M1 Remediation — CPU Return Continuation, ValueDisposition, Entry Args & Setup1DArray

## Identity & Scope
- Working directory: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m1_2`
- Original Request path: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
- Master Plan: `/home/pl/projects/ivory/PROJECT.md`
- Remediation Report 1: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_m1_rem_1/remediation_report.md`
- Remediation Report 2: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_m1_rem_2/remediation_report.md`
- Remediation Report 3: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_m1_rem_3/remediation_report.md`
- Exclusive Write Ownership: `/home/pl/projects/ivory/crates/xl1200-emu/src/cpu.rs`, `/home/pl/projects/ivory/crates/xl1200-emu/src/main.rs`, `/home/pl/projects/ivory/crates/xl1200-emu/tests/m1_adversarial_tests.rs`

## Integrity Warning
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

## Detailed Implementation Tasks
1. **`RETURN_SINGLE` & `RETURN_MULTIPLE` Continuation Fix**:
   - In `crates/xl1200-emu/src/cpu.rs`:
     Set `self.state.pc` directly from `ret_cont` (`bus.read_word(self.state.fp)`).
     Compute `caller_fp = if self.state.fp.as_u32() >= caller_frame_size { self.state.fp - caller_frame_size } else { Address(0) }`.
     If `caller_fp.as_u32() > 0`, restore `reg::CONTINUATION` from `bus.read_word(caller_fp)`, else restore from `ret_cont`.
2. **`ValueDisposition::Effect` Handling**:
   - Extract `val_disp = (self.state.control >> 18) & 0x3`.
   - Only call `self.push_stack(bus, return_val)` if `val_disp != 0`.
3. **`ENTRY_REST_*` Supplied Argument Count**:
   - In `cpu.rs`: Compute `supplied = ((self.state.control & 0xFF) as i32).saturating_sub(2)` instead of hardcoding `0`.
4. **`Setup1DArray` 4-Word Push**:
   - In `cpu.rs`: Genuine Ivory `Setup1DArray` pushes 4 values: `array`, `control_word`, `locative`, and `limit` (see `remediation_report.md` from Explorer 2 and 3).
5. **Batch Stepping Graceful Halt**:
   - In `crates/xl1200-emu/src/main.rs`: Handle `Err("CPU is halted")` in the batch stepping loop cleanly, printing halt status and breaking with exit code 0.
6. **Adversarial Test Assertion Update**:
   - In `crates/xl1200-emu/tests/m1_adversarial_tests.rs`: Update `test_challenger2_return_single_fp_underflow_wrapping` assertion to check for underflow protection (`fp == Address(0)`).
7. **Verification**:
   - Run `nix develop --command cargo test --workspace` (verify all tests pass including `m1_adversarial_tests`).
   - Run `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui`.
   - Write handoff report to `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m1_2/handoff.md`.

## 2026-09-05T02:36:31Z
You are Worker M1 Remediation. Your working directory is /home/pl/projects/ivory/.agents/teamwork_preview_worker_m1_2/.
You exclusively own: `crates/xl1200-emu/src/cpu.rs`, `crates/xl1200-emu/src/main.rs`, and `crates/xl1200-emu/tests/m1_adversarial_tests.rs`.

MANDATORY INTEGRITY WARNING:
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

CRITICAL INSTRUCTIONS:
1. First read the original user request at `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` and repository guidelines at `/home/pl/projects/ivory/AGENTS.md`.
2. Read your task assignment at `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m1_2/DISPATCH.md` and the master plan at `/home/pl/projects/ivory/PROJECT.md`.
3. Read the remediation reports:
   - `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_m1_rem_1/remediation_report.md`
   - `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_m1_rem_2/remediation_report.md`
   - `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_m1_rem_3/remediation_report.md`
4. Implement the fixes:
   - Nested return continuation in `RETURN_SINGLE` and `RETURN_MULTIPLE`: derive `pc` directly from `ret_cont`, restore `reg::CONTINUATION` from `bus.read_word(caller_fp)`.
   - Discard return values when `val_disp == 0` (`ValueDisposition::Effect`).
   - Dynamic `supplied` argument calculation in `ENTRY_REST_*`.
   - Authentic 4-word push in `Setup1DArray`.
   - Stack bounds underflow protection on `caller_fp`.
   - In `main.rs`, handle `Err("CPU is halted")` cleanly during batch stepping.
   - Update `test_challenger2_return_single_fp_underflow_wrapping` assertion in `m1_adversarial_tests.rs`.
5. Run tests: `nix develop --command cargo test --workspace`.
6. Run stepping verification: `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui`.
7. Write your handoff report to `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m1_2/handoff.md` and send a message when complete.

## 2026-09-05T02:37:57Z
From: 50416c9b-bc18-4f33-9caa-f0ad14bfa549 (parent)
**Context**: Architectural Note on Endianness from Parent
**Content**: Note that the Macintosh host (Motorola 68020/68030/68040) is strictly Big-Endian, while Ivory has little-endian quirks:
1. Instruction sequencing: Even halfword (<17:0>) first, Odd halfword (<35:18>) second.
2. Physical Boot EPROMs: 16-bit reset vector at word 0o100 has low 16 bits byte-swapped on physical bus (0x622b -> 0x2b62 in FEP 3.30).
3. Life support (embCommunicationArea) & queues: written by Mac 68k host as big-endian 32-bit words (opcodes in bits 31:24).
Keep this distinction in mind for your implementation.
**Action**: Integrate this context into your remediation work.

