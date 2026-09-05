# Task Assignment: Worker M1 — CPU Instruction Pipeline & Function Dispatch

## Identity & Scope
- Working directory: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m1_1`
- Original Request path: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
- Project Master Plan: `/home/pl/projects/ivory/PROJECT.md`
- Explorer 1 Survey Report: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_1/survey_report.md`
- Explorer 1 Handoff: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_1/handoff.md`
- Explorer 2 Handoff: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_2/handoff.md`
- Exclusive Write Ownership: `/home/pl/projects/ivory/crates/xl1200-emu/src/cpu.rs` (and associated CPU unit tests in the same file or `tests/`)

## Integrity Warning
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

## Objectives & Detailed Specifications
1. **Fullword Call Sequencing (`START-CALL`)**:
   - In `crates/xl1200-emu/src/cpu.rs`: `CallIndirect`, `CallCompiledEven`, `CallCompiledOdd` (and prefetch variants) represent `START-CALL`.
   - The CPU prepares the frame, sets the `reg::CONTINUATION` register to the callee target address, and MUST advance sequentially in the caller (`PC = current_pc.address + 1`, `Phase::Even`).
   - DO NOT branch immediately even if `word.cdr() == CdrCode::Jump`. In Ivory instruction streams, arguments are pushed sequentially following the call instruction. Branching to target occurs only when `FinishCall` executes.
2. **Authentic Two-Word Stack Frame Header & Dynamic Restoration**:
   - Stack frame header at `FP` consists of exactly 2 words:
     - `FP + 0`: Continuation (`ret_pc`)
     - `FP + 1`: Control Register (packing `caller_frame_size`, `arg_size`, etc.)
   - On `ReturnSingle`:
     - Dynamic calculation: `caller_frame_size = (control_register.data() >> 9) & 0xFF`, `arg_size = control_register.data() & 0xFF`.
     - Restore: `SP = FP - 1`, `FP = FP - caller_frame_size`, `LP = FP + arg_size`, `PC = continuation`.
3. **Strict NIL Truthiness**:
   - In `cpu.rs`: Only `DataType::Nil` (`0o24`) evaluates as false.
   - `DataType::Null` (`0o00`) and uninitialized memory do NOT evaluate as false.
4. **Branch Pop Counts**:
   - Align all branch opcode pop counts with the authentic `ibranchcond` microcode matrix.
5. **Validation**:
   - Run `nix develop --command cargo test`
   - Run `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui` to verify that CPU steps past Cycle 470 without branching to unmapped addresses.
   - Write completion report to `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m1_1/handoff.md`.

## 2026-09-05T02:01:38Z
You are Worker Milestone 1 CPU. Your working directory is /home/pl/projects/ivory/.agents/teamwork_preview_worker_m1_1/.
You exclusively own: `/home/pl/projects/ivory/crates/xl1200-emu/src/cpu.rs`.

MANDATORY INTEGRITY WARNING:
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

CRITICAL INSTRUCTIONS:
1. First read the original user request at `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` and repository guidelines at `/home/pl/projects/ivory/AGENTS.md`.
2. Read your task assignment at `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m1_1/DISPATCH.md`, the master plan at `/home/pl/projects/ivory/PROJECT.md`, and the survey reports:
   - `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_1/handoff.md`
   - `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_2/handoff.md`
3. Implement the fixes for Milestone 1 in `crates/xl1200-emu/src/cpu.rs`:
   - Sequential execution for `CallIndirect`, `CallCompiledEven`, `CallCompiledOdd` (`START-CALL`): advance `PC = current_pc.address + 1` in the caller without immediate jump on `CdrCode::Jump`.
   - Authentic 2-word stack frame header (`FP+0`: Continuation, `FP+1`: Control Register) and dynamic computation of caller FP and LP from Control Register bitfields on `ReturnSingle`.
   - Strict NIL truthiness: only `DataType::Nil` (`0o24`) evaluates as false.
   - Pop count alignment for branch opcodes according to `ibranchcond` matrix.
4. Run tests: `nix develop --command cargo test`
5. Verify CPU stepping: `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui` (verify execution past Cycle 470).
6. Document changes and test results in `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m1_1/handoff.md` and send a message when done.
