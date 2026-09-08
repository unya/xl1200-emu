# BRIEFING — 2026-09-08T15:10:00Z

## Mission
Diagnose root cause of UX1200 early halt at cycle 19-20 (0o777553163) in xl1200-emu --ux1200 and produce authentic fix plan.

## 🔒 My Identity
- Archetype: explorer
- Roles: investigation, synthesis
- Working directory: /home/pl/projects/ivory/.agents/teamwork_preview_explorer_v6_ux_halt
- Original parent: 42270162-9396-4973-a9e7-dde6e0be069e
- Milestone: UX1200 Early Halt Resolution

## 🔒 Key Constraints
- Read-only investigation — do NOT implement
- Anti-cheating: Strictly adhere to AGENTS.md § 6. No synthetic guest code or fake jump trampolines.
- Ground truth from authentic sources: genera-original/sun/sun-ux-support/, genera-original/sys.sct/, solstice-device.prom, IFEP-Kernel.

## Current Parent
- Conversation ID: 42270162-9396-4973-a9e7-dde6e0be069e
- Updated: 2026-09-08T15:23:40Z

## Investigation State
- **Explored paths**:
  - `crates/xl1200-emu/src/cpu.rs` (reset_with_bus, instruction fetch loop, fullword literal execution)
  - `crates/xl1200-emu/src/life_support/mod.rs` (kernel mapping, compute_rom_base)
  - `crates/xl1200-emu/src/main.rs` (coprocessor UX1200 / MacIvory initialization)
  - `crates/xl1200-emu/tests/e2e_fep_tests.rs`, `ux1200_terminal_streaming_tests.rs`
  - `genera-original/sun/sun-ux-support/src/` (`boot.c`, `ivory_life.c`, `life.c`, `install-fep-kernel.c`)
  - `genera-original/sun/sun-ux-support/ifep/solstice-device.prom` (18,464 words)
  - `docs/reference/macivory/fep/Device-PROM` (17,120 words), `IFEP-Kernel` (49,019 words)
  - `genera-original/sys.sct/i-sys/sysdf1.lisp` (%INIT-PC, BOOT-COMMUNICATION-AREA)
  - `genera-original/sys.sct/i-sys/linker.lisp`, `i-compiler/`
- **Key findings**:
  - At cycle 1-19, CPU is executing at `0o777553140`, which is word index 36,416 of `IFEP-Kernel`.
  - Word 36,416 is a static type descriptor table of Lisp type objects (`SmallRatio`, `MonitorForward`, `GenericFunction`, ...).
  - Ivory CPU literal execution treats tags `< 0o60` as push constants, sequentially advancing PC by 1 word.
  - Cycle 19 pushes `BigRatio` at `0o777553162`; cycle 20 fetches `0o777553163` (`DataType::Null`), triggering sequencer halt.
  - Root cause: `cpu.rs:119-123` erroneously added `bus.rom.word_count()` (18,464) to `target_idx` (`0x8e40` = 36,416), landing on `54,880` (`0o777553140`), misinterpreting the pointer format.
  - Both `Device-PROM` and `solstice-device.prom` are IFEP `promE` driver PROMs containing the FEP Service Vector Table at `0o777400100`.
- **Unexplored areas**: None, all 5 dispatch questions investigated and answered.

## Key Decisions Made
- Confirmed full forensic evidence chain for cycle 1-20 execution.
- Dissected the layout difference between MacIvory (`Device-PROM`, 17,120 words) and UX1200 (`solstice-device.prom`, 18,464 words).
- Adhered strictly to Parent directive: using Ivory "i-" subsystems (`i-sys`, `i-compiler`), excluding 3600 "l-" subsystems.
- Formulated authentic remediation plan avoiding any synthetic guest code or trampolines.

## Artifact Index
- analysis.md — comprehensive technical investigation of UX1200 early halt
- handoff.md — structured 5-component handoff report

