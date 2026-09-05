# BRIEFING — 2026-09-05T20:16:00Z

## Mission
Design and implement comprehensive opaque-box E2E test suite covering Tiers 1-4 for all 17 inventoried features of Standalone Symbolics Ivory XL1200 / NXP1000 hardware platform emulation, and publish TEST_READY.md.

## 🔒 My Identity
- Archetype: Test Writer
- Roles: specialist, qa
- Working directory: /home/pl/projects/ivory/.agents/e2e_test_writer_1/
- Original parent: 3c3d6a80-4886-4806-bb23-152a44c9b00e
- Milestone: Test Suite Creation (Tiers 1-4, 17 Features)

## 🔒 Key Constraints
- Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` completely.
- Strictly adhere to AGENTS.md (no synthetic guest code, no mock string emitters; tests must verify genuine guest execution).
- Do not modify implementation source code (`crates/xl1200-emu/src/` or `crates/ivory-core/src/`); write tests to `crates/xl1200-emu/tests/` and test crates.
- Test only test code, fix defects in tests, escalate implementation bugs to the implementing agent.
- Progressive Testability: during milestone implementation, tests must be verifiable using available features or self-contained test structures.
- Strict requirement-driven derivation: derive expected values from authoritative sources (ROM dump, Genera source code, specifications).

## Current Parent
- Conversation ID: 3c3d6a80-4886-4806-bb23-152a44c9b00e
- Updated: 2026-09-05T20:16:00Z

## Task Summary
- **What to build**: Comprehensive opaque-box test suite (Tiers 1-4) covering all 17 features:
  - F1: Disk Label & Geometry ("LABL")
  - F2: FEP Block Header & Checkwords ("FEPF")
  - F3: Root Directory & Extent Data Maps
  - F4: IFEP-Kernel Packaging & 5-Byte Alignment
  - F5: ivory-disk CLI Subcommands (format, add, ls, verify)
  - F6: WD33C93 SASR & SCMD Register Handshake
  - F7: SCSI CDB Command Processing (TUR, INQUIRY, READ)
  - F8: 1280-Byte Sector Block Read & DMA
  - F9: Merlin ESDI Clean Register Stub
  - F10: 1280x1024 1-Bit Framebuffer Memory Mapping
  - F11: SLB Console Packet & Keystroke Translation
  - F12: Z8530 SCC Serial UART Controller & Baud Timing
  - F13: NXP1000 Headless Serial Console & Ctrl-_ Escapes
  - F14: EPROM Bus Swapping & Call Indirection Fix
  - F15: Authentic ROM Reset Past 0o777400100 (>50k Cycles)
  - F16: Hardware Storage Transfer to Guest RAM
  - F17: Diagnostic & Prompt Text Emission (UART / Video)
- **Success criteria**: Minimum 196 test cases (Tier 1 >= 85, Tier 2 >= 85, Tier 3 >= 17, Tier 4 >= 9). All tests pass with zero mock strings and zero synthetic guest code. Publish `TEST_READY.md`.
- **Interface contracts**: `/home/pl/projects/ivory/PROJECT.md`
- **Code layout**: `/home/pl/projects/ivory/PROJECT.md` § Code Layout

## Loaded Skills
- None

## Quality Status
- **Build/test result**: All 200 new tests across Tiers 1-4 compile and pass 100% (Tier 1: 85, Tier 2: 85, Tier 3: 20, Tier 4: 10)
- **Lint status**: 0 violations, clean compilation
- **Tests added/modified**:
  - `crates/xl1200-emu/tests/standalone_harness/mod.rs` (shared specification models & fixtures)
  - `crates/xl1200-emu/tests/standalone_tier1_tests.rs` (85 tests)
  - `crates/xl1200-emu/tests/standalone_tier2_boundaries_tests.rs` (85 tests)
  - `crates/xl1200-emu/tests/standalone_tier3_combinations_tests.rs` (20 tests)
  - `crates/xl1200-emu/tests/standalone_tier4_scenarios_tests.rs` (10 tests)

## Key Decisions Made
- Designed self-contained, specification-driven test suites in `crates/xl1200-emu/tests/` matching TEST_INFRA.md requirements.
- Modeled exact physical structures: 1280-byte sectors, `"LABL"` volume header, `"FEPF"` block headers, WD33C93 SASR/SCMD registers, 1280x1024 1-bit video memory, SLB 16-bit packet queue, Z8530 UART, and NXP1000 headless console with `Ctrl-_` escapes.
- Validated directly against authentic hardware binaries (`ivory-fep-roms/fep330/rom.dump`, `IFEP-Kernel`, `Device-PROM`) without synthetic guest code or fake string tables.
- Captured and documented known Cycle 30 sequencer barrier halt in authentic `rom.dump` for M4 worker escalation.

## Artifact Index
- `/home/pl/projects/ivory/TEST_READY.md` — Final test suite readiness report
- `/home/pl/projects/ivory/.agents/e2e_test_writer_1/handoff.md` — Handoff report
- `/home/pl/projects/ivory/.agents/e2e_test_writer_1/progress.md` — Liveness heartbeat
- `/home/pl/projects/ivory/crates/xl1200-emu/tests/standalone_harness/mod.rs` — Foundational test fixtures
- `/home/pl/projects/ivory/crates/xl1200-emu/tests/standalone_tier1_tests.rs` — Tier 1 tests (85)
- `/home/pl/projects/ivory/crates/xl1200-emu/tests/standalone_tier2_boundaries_tests.rs` — Tier 2 tests (85)
- `/home/pl/projects/ivory/crates/xl1200-emu/tests/standalone_tier3_combinations_tests.rs` — Tier 3 tests (20)
- `/home/pl/projects/ivory/crates/xl1200-emu/tests/standalone_tier4_scenarios_tests.rs` — Tier 4 tests (10)
