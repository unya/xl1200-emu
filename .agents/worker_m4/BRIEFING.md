# BRIEFING — 2026-09-05T21:17:00Z

## Mission
Implement Milestone 4: Standalone Reset & Boot Execution Integration for Symbolics Ivory XL1200 / NXP1000 emulator, including CPU call indirection mask fix, Zone 31 VMA standardization, bus RAM address transparency, standalone CLI options and hardware assembly in main.rs, and integration test suite asserting >= 50,000 genuine cycles and peripheral activity.

## 🔒 My Identity
- Archetype: worker
- Roles: implementer, qa, specialist
- Working directory: /home/pl/projects/ivory/.agents/worker_m4
- Original parent: 3c3d6a80-4886-4806-bb23-152a44c9b00e
- Milestone: Milestone 4 (Standalone Reset & Boot Execution Integration)

## 🔒 Key Constraints
- DO NOT CHEAT: All implementations must be genuine. No hardcoding test results or creating dummy/facade implementations.
- Standalone hardware platform execution must execute genuine binary images (`rom.dump`, `IFEP-Kernel`).
- Minimal change principle: only modify what is necessary.
- Pass all tests: `cargo test --workspace` with 0 regressions.

## Current Parent
- Conversation ID: 3c3d6a80-4886-4806-bb23-152a44c9b00e
- Updated: not yet

## Task Summary
- **What to build**:
  1. `crates/xl1200-emu/src/cpu.rs`:
     - Line 253: expand mask for `0x04F8_0000` jump targets.
     - Enforce immediate jump branch on `word.cdr() == CdrCode::Jump` for fullword Call instructions.
     - Standardize `0o3700000000` to `Address::ZONE31_VMA_BASE` (`0xF800_0000`).
  2. `crates/xl1200-emu/src/bus.rs`:
     - Define `ZONE31_VMA_BASE = 0xF800_0000;`.
     - Update `normalize_pma` check.
     - Fix RAM addressing transparency in `read_word` (`self.ram.get(&addr.as_u32()).or_else(|| self.ram.get(&pma))`) and write.
  3. `crates/xl1200-emu/src/main.rs`:
     - Add standalone CLI flags (`--machine <xl1200|nxp1000>`, `--rom`, `--disk`, `--debug-switch`, `--serial`, `--max-cycles`, `--trace`).
     - Wire `HardwareManager`, `SystemBus::with_hardware`, virtual disk attachment, CPU reset, and stepping loop.
  4. `crates/xl1200-emu/tests/m4_boot_integration_tests.rs`:
     - Comprehensive tests asserting >= 50,000 genuine cycles past `0o777400100` without halts or crashes, active SCSI sector transfers to RAM, and UART/framebuffer activity.
- **Success criteria**:
  - All workspace tests pass.
  - Authentic ROM execution runs >= 50,000 cycles without halts.
  - SCSI DMA and UART/framebuffer operations function correctly.
- **Interface contracts**: `PROJECT.md § Interface Contracts`
- **Code layout**: `PROJECT.md § Code Layout`

## Key Decisions Made
- Use named constant `ZONE31_VMA_BASE = 0xF800_0000` across `ivory-core` (or `bus.rs`) and `cpu.rs`.
- Follow exact recommendations from Explorer 1, 2, and 3 reports.

## Artifact Index
- `/home/pl/projects/ivory/.agents/worker_m4/report.md` — Final implementation report
- `/home/pl/projects/ivory/.agents/worker_m4/handoff.md` — 5-component handoff report
- `/home/pl/projects/ivory/.agents/worker_m4/progress.md` — Liveness heartbeat

## Change Tracker
- **Files modified**: none yet
- **Build status**: TBD
- **Pending issues**: none

## Quality Status
- **Build/test result**: TBD
- **Lint status**: TBD
- **Tests added/modified**: `crates/xl1200-emu/tests/m4_boot_integration_tests.rs`

## Loaded Skills
- None explicitly required for Rust implementation.
