# BRIEFING — 2026-09-06T01:24:30Z

## Mission
Investigate Cycle 22 CallIndirect forwarding pointer handling (MonitorForward/OneLvlForward), BOOT_ROM_START instruction semantics, and trace cycles 22..=100.

## 🔒 My Identity
- Archetype: explorer
- Roles: investigation, synthesis
- Working directory: /home/pl/projects/ivory/.agents/explorer_v4_1
- Original parent: ce1dbf96-c38f-492e-ac31-e7ef06be792d
- Milestone: victory_audit_remediation_explorer_1

## 🔒 Key Constraints
- Read-only investigation — do NOT implement
- No synthetic guest code or mock execution (Anti-Cheating & Ground-Truth Principle)
- Output to .agents/explorer_v4_1/report.md and .agents/explorer_v4_1/handoff.md
- Use send_message to report back to parent ce1dbf96-c38f-492e-ac31-e7ef06be792d

## Current Parent
- Conversation ID: ce1dbf96-c38f-492e-ac31-e7ef06be792d
- Updated: 2026-09-06T01:24:30Z

## Investigation State
- **Explored paths**:
  - `ivory-fep-roms/fep330/rom.dump` (ROM header words 0..7, reset routine entry 0o777425542, diagnostic caller function 0o777401407..0o777401750)
  - `docs/reference/macivory/fep/Device-PROM` (Word 0..7 comparison)
  - `crates/xl1200-emu/src/cpu.rs` (`CallIndirect`, `resolve_target_address`, `resolve_function_entry`, `push_call_frame`, branch evaluation)
  - `crates/xl1200-emu/src/bus.rs` (`fetch_instruction_word`, `read_word`, ROM protection and Null handling)
  - `linux-vlm/c-emulator/emulator.c` & `alpha-emulator/ifuncom1.s` (`CallIndirect` and `MemoryReadData` forwarding actions)
- **Key findings**:
  1. Instruction at Cycle 22 (`0o0777401735`) is `[CALL IndirectPrefetch cdr=Jump] target=0o0076000003` (`0x00F80003`).
  2. Word 3 in `rom.dump` is `[MonitorForward cdr=Next] 0x04F8_0000`.
  3. `resolve_target_address(0x04F8_0000)` resolves to `Address::BOOT_ROM_START` (`0o777400000`).
  4. Word 0 at `Address::BOOT_ROM_START` is `Word(cdr=Illegal, tag=HeaderForward (05), data=0x49465020)` (ASCII `"IFP "`). It is a Fullword, not packed instructions. Opcode is `dtp-header-forward` (:illegal-instruction in Lisp, literal push in emulator).
  5. In `cpu.rs`, `MonitorForward` was previously rejected by callee validation because `cpu.rs:353` explicitly excluded `MonitorForward` from pointer forwarding.
  6. Per Sentinel's specification, dereferencing `MonitorForward` pushes a call frame (`ret_pc = 0o0777401736:even`, control register saved) and branches to `Address::BOOT_ROM_START`.
  7. When executed from `BOOT_ROM_START`, Cycle 23 pushes `"IFP "` constant, Cycle 24 (`GenericPrefetch "promJ"`) pushes a second call frame, and Cycle 25 hits Word 2 (`DataType::Null`), failing with a bus fault.
  8. Word 3 is the ROM's diagnostic monitor trap vector called with error code `0x84000400` in the subsequent word.
- **Unexplored areas**: Downstream implementation worker (`worker_v4_1`) will implement the fix in `cpu.rs`.

## Key Decisions Made
- Confirmed full evidence chain for all 6 prompt objectives.
- Writing comprehensive report to `report.md` and 5-component handoff to `handoff.md`.

## Artifact Index
- /home/pl/projects/ivory/.agents/explorer_v4_1/DISPATCH.md — Dispatch log
- /home/pl/projects/ivory/.agents/explorer_v4_1/BRIEFING.md — Situational awareness
- /home/pl/projects/ivory/.agents/explorer_v4_1/progress.md — Liveness heartbeat
- /home/pl/projects/ivory/.agents/explorer_v4_1/report.md — Comprehensive findings
- /home/pl/projects/ivory/.agents/explorer_v4_1/handoff.md — 5-component handoff
- /home/pl/projects/ivory/.agents/explorer_v4_1/trace_experiment.rs — Simulation testbed
- /home/pl/projects/ivory/.agents/explorer_v4_1/stack_trace.rs — Cycle 1..21 stack trace
