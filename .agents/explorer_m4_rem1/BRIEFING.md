# BRIEFING — 2026-09-06T00:20:00Z

## Mission
Investigate the authentic Cycle 22 call indirection in `rom.dump`, determine the true dispatch target of Word 3 (`[MonitorForward] 0x04F8_0000`), establish exact hardware CallIndirect semantics, stack frame management, and provide code blueprints for `cpu.rs`.

## 🔒 My Identity
- Archetype: explorer
- Roles: investigator, synthesizer
- Working directory: /home/pl/projects/ivory/.agents/explorer_m4_rem1
- Original parent: ce1dbf96-c38f-492e-ac31-e7ef06be792d
- Milestone: Milestone 4 Remediation

## 🔒 Key Constraints
- Read-only investigation — do NOT implement / modify source code directly
- Adhere strictly to AGENTS.md §6 (anti-cheating, ground truth, no synthetic code or mock strings)
- Produce comprehensive technical analysis and handoff report in assigned directory
- Communicate with parent via send_message

## Current Parent
- Conversation ID: ce1dbf96-c38f-492e-ac31-e7ef06be792d
- Updated: 2026-09-06T00:20:00Z

## Investigation State
- **Explored paths**:
  - `ivory-fep-roms/fep330/rom.dump`, `Device-PROM`, `IFEP-Kernel`
  - `og2/combined-release/sys.sct/i-sys/sysdf1.lisp.~156~`
  - `og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~`
  - `linux-vlm/c-emulator/emulator.c`, `emulator.h`, `alpha-emulator/ifuncom1.s`
  - `crates/xl1200-emu/src/cpu.rs`, `crates/ivory-core/src/types.rs`
  - `crates/xl1200-emu/tests/m4_adversarial_challenger1_tests.rs`
- **Key findings**:
  1. Word 3 (`0o0777400003`) is definitively `*BOOT-STACK-SIZE*` (size `0x04F8_0000` = 83,361,792 words) defined in `BOOT-COMMUNICATION-AREA`.
  2. `TypeMonitorForward` (`0o01`) triggers `MonitorTrap` on `DataRead` and NEVER dereferences.
  3. `CallIndirect` requires positive callee validation (`CompiledFunction`, `EvenPC`, `OddPC`, `GenericFunction`, or packed instruction tag `>= 0o60`).
  4. Stack frame (`push_call_frame`) and `cr.call-started` must be deferred until AFTER callee verification.
  5. The Iteration 1 sequence was an artifact of premature stack frame allocation, illegal `MonitorForward` dereferencing, masking `0x04F8_0000 & 0x7FFFF = 0`, and inverted callee blacklisting.
- **Unexplored areas**: None for this objective; complete blueprints and validation methods delivered.

## Key Decisions Made
- Reconciled all forensic audit evidence across auditor, reviewers, and challenger into a unified architectural model.
- Designed complete Rust blueprints for `cpu.rs`: deferred `push_call_frame`, strict positive callee classification (`is_callable_entry`), non-callable trap triggering (`take_instruction_exception` / `IllegalOperand`), and `resolve_target_address` cleanup.
- Added missing `ExternalValueCellPointer = 0o04` to `crates/ivory-core/src/types.rs` enumeration blueprint.

## Artifact Index
- `BRIEFING.md` — persistent working memory
- `DISPATCH.md` — assigned task and objectives
- `progress.md` — liveness heartbeat and progress log
- `report.md` — comprehensive technical blueprint and investigation report
- `handoff.md` — self-contained 5-component hard handoff report
