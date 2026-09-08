# BRIEFING — 2026-09-08T12:05:00Z

## Mission
Investigate Genera / Ivory reset vector entry semantics into CompiledFunction (CCA header vs EntryRestAccepted at +3 words), compare MacIvory vs UX1200 reset vector resolution, and formulate exact remediation strategy for cpu.rs reset_with_bus.

## 🔒 My Identity
- Archetype: explorer
- Roles: investigation, synthesis
- Working directory: /home/pl/projects/ivory/.agents/explorer_ux_m1_r2_1
- Original parent: bf391ea3-ffb9-4ec1-8b42-2478354ff5d2
- Milestone: Milestone 1 Iteration 2 — Reset Vector & Entry Resolution

## 🔒 Key Constraints
- Read-only investigation — do NOT implement
- Base findings strictly on authentic Genera sources and ROM binaries (no synthetic execution)
- Files for content delivery, Messages for coordination

## Current Parent
- Conversation ID: bf391ea3-ffb9-4ec1-8b42-2478354ff5d2
- Updated: 2026-09-08T11:53:38Z

## Investigation State
- **Explored paths**:
  - `genera-original/sys.sct/i-sys/sysdef.lisp`, `sys/lcode.lisp`, `sys/objects.lisp`, `i-compiler/i-sysdef-support.lisp`
  - `linux-vlm/alpha-emulator/instruction-decoding.c`
  - `docs/reference/macivory/fep/Device-PROM`, `genera-original/sun/sun-ux-support/ifep/solstice-device.prom`
  - `docs/reference/macivory/fep/IFEP-Kernel`, `ivory-fep-roms/fep330/rom.dump`
  - `crates/cpu/src/cpu.rs`, `crates/emulator/src/main.rs`, `crates/emulator/tests/coprocessor_execution_tests.rs`
- **Key findings**:
  1. Ivory `CompiledFunction` leader size is 2 words. `DTP-COMPILED-FUNCTION` pointers already point directly to instruction 0. Execution starts directly at pointer address; adding +3 is an architectural error.
  2. Challenger 1's +3 hypothesis was an artifact of landing on offset 17,952 in `IFEP-Kernel` due to a vector calculation bug. Offset 17,952 is a Jump Truncate instruction, not a CCA header.
  3. `solstice-device.prom` vector `0x00f88e40` contains raw kernel offset 36,416. Because `IFEP-Kernel` is loaded above PROM (18,464 words), authentic UX1200 entry point is `BOOT_ROM_START + 18,464 + 36,416 = 0o777553140`.
  4. Offsets 36,416..36,425 in `IFEP-Kernel` contain the genuine Sun-UX Coprocessor Table (matching MacIvory's table at 36,443..36,452).
  5. Cycle 10 at word 36,425 executes `Truncate IMM[0xfe]`, which failed due to `cpu.rs` rejecting non-Fixnum tag on `arg1` (`DoubleFloat`) and treating immediate `0xfe` as unsigned 254 rather than signed -2.
- **Unexplored areas**: None for this investigation scope.

## Key Decisions Made
- Confirmed organic resolution of reset vector in `cpu.rs::reset_with_bus` by accounting for PROM size when vector target is kernel-relative.
- Provided complete remediation strategy and patch designs in `remediation_report.md` and `handoff.md` without editing source code.

## Artifact Index
- DISPATCH.md — Assignment instructions
- BRIEFING.md — Persistent working memory
- progress.md — Liveness heartbeat
- remediation_report.md — Comprehensive technical analysis and patch specifications
- handoff.md — 5-component handoff report for implementer
