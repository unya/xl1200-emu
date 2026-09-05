# BRIEFING — 2026-09-05T21:16:30Z

## Mission
Investigate the CPU execution pipeline for authentic FEP 3.30 Boot ROM execution: Reset vector sequence, Cycle 22 Call Indirection Bug on 0x04F8_0000 targets, and Zone 31 VMA literal standardization.

## 🔒 My Identity
- Archetype: Teamwork explorer
- Roles: Technical Explorer / Reverse Engineering Analyst
- Working directory: /home/pl/projects/ivory/.agents/explorer_m4_1
- Original parent: 3c3d6a80-4886-4806-bb23-152a44c9b00e
- Milestone: Milestone 4 (Standalone XL1200 / NXP1000 Hardware Platform Emulation)

## 🔒 Key Constraints
- Read-only investigation — do NOT implement directly in source files
- Adhere strictly to Ground-Truth & Anti-Cheating principles (no synthetic guest code)
- Never pass ArtifactMetadata when writing to workspace files (.agents/)
- Always use jj with --no-pager
- Write comprehensive reports to report.md and handoff.md; communicate via send_message to parent

## Current Parent
- Conversation ID: 3c3d6a80-4886-4806-bb23-152a44c9b00e
- Updated: 2026-09-05T21:16:30Z

## Investigation State
- **Explored paths**:
  - `crates/xl1200-emu/src/cpu.rs`
  - `crates/xl1200-emu/src/bus.rs`
  - `crates/xl1200-emu/src/main.rs`
  - `crates/xl1200-emu/tests/standalone_harness/mod.rs`
  - `crates/xl1200-emu/tests/standalone_tier1_tests.rs`
  - `crates/xl1200-emu/tests/standalone_tier2_boundaries_tests.rs`
  - `crates/xl1200-emu/tests/standalone_tier3_combinations_tests.rs`
  - `crates/xl1200-emu/tests/standalone_tier4_scenarios_tests.rs`
  - `crates/ivory-core/src/address.rs`
  - `crates/ivory-core/src/types.rs`
  - `crates/ivory-rom/src/image.rs`
  - `ivory-fep-roms/fep330/rom.dump`
  - `ivory-fep-roms/fep330/115988-E.HEX`
  - `docs/fep330-disassembly.md`
  - `docs/fep320-disassembly.md`
  - `docs/fep-rom-structure.md`
  - `docs/DEVELOPER_GUIDE.md`
  - `og2/combined-release/sys.sct/i-sys/sysdef.lisp.~253~`
  - `og2/combined-release/sys.sct/storage/storage.lisp.~818~`
  - `og2/combined-release/sys.sct/storage/i-storage-defs.lisp.~89~`
  - `linux-vlm/alpha-emulator/fcallmac.lisp`
  - `linux-vlm/c-emulator/emulator.c`
- **Key findings**:
  - **Reset vector bus swapping verified**: Word 64 (`0o100`) packs `[0x00, 0xF8, 0x1C, 0x62, 0x2B]`. 16-bit bus byte-swapping converts low-16 `0x622B` to `0x2B62` (word 11,106 = `0o25542`), jumping to authentic entry routine at `0o0777425542` (`BranchTrueElseNoPop`). Unswapped `0o0777461053` lands in zero-filled unprogrammed ROM padding.
  - **Cycle 22 bug diagnosed**: Instruction at `0o0777401735` executes `[CALL IndirectPrefetch cdr=Jump target=0o0076000003]`. Word 3 (`0o0777400003`) contains `[MonitorForward cdr=Next] 0x04F8_0000`. Mask `0xFFF8_0000` at `cpu.rs:253` enforces bit 26 to be 0, rejecting `0x04F8_0000`. Resolution failure causes sequential fallthrough through inline fixnum literals (Cycles 23–29) into sequencer barrier `Halt LP[0x22]` at Cycle 30 (`0o0777401744`).
  - **Exact resolve_target_address fix formulated**: `if (raw_addr & 0x07F8_0000) == 0x00F8_0000 || (raw_addr & 0x07F8_0000) == 0x04F8_0000`.
  - **Zone 31 VMA literal standardization proven**: `0o3700000000` (8 zeroes) is 30-bit `0x1F00_0000` (Zone 3). Ground truth from Genera 2.0 (`sysdef.lisp` lines 1162, 1181–1184) confirms Zone 31 occupies bits <31:27> ($31 \ll 27 = \text{0xF800\_0000} = 0o37000000000$, 9 zeroes). Established `ZONE31_VMA_BASE = 0xF800_0000`.
- **Unexplored areas**: None within the scope of this assignment.

## Key Decisions Made
- Fully documented the 3 CPU execution pipeline problems with mathematical proofs, bitfield diagrams, and disassembly extracts.
- Generated concrete `.patch` proposals for `address.rs`, `cpu.rs`, `bus.rs`, and `mod.rs`.
- Completed report in `report.md` and handoff in `handoff.md`.

## Artifact Index
- `/home/pl/projects/ivory/.agents/explorer_m4_1/report.md` — Detailed investigation report and proof
- `/home/pl/projects/ivory/.agents/explorer_m4_1/handoff.md` — 5-component handoff report
- `/home/pl/projects/ivory/.agents/explorer_m4_1/progress.md` — Progress heartbeat
- `/home/pl/projects/ivory/.agents/explorer_m4_1/DISPATCH.md` — Task assignment and message log
