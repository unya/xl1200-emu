# Task Assignment: E2E Testing Track — Test Suite Creation

## Identity
- Role: E2E Test Writer (Opaque-Box Requirement-Driven Test Design)
- Working Directory: `/home/pl/projects/ivory/.agents/e2e_test_writer_1/`
- Target Artifact: Tests in `crates/xl1200-emu/tests/` and `/home/pl/projects/ivory/TEST_READY.md`
- Handoff Report: `/home/pl/projects/ivory/.agents/e2e_test_writer_1/handoff.md`

## Objectives
Design and implement the comprehensive, opaque-box E2E test suite for the standalone Symbolics Ivory XL1200 / NXP1000 hardware platform emulation per `TEST_INFRA.md`:
1. **Tier 1 — Feature Coverage**: Create unit and integration test cases covering each of the 17 inventoried features in isolation (disk label, block headers, root directory, kernel packaging, CLI commands, WD33C93 SASR/SCMD, SCSI CDBs, 1280-byte sector transfer, ESDI stub, 1280x1024 framebuffer, SLB packet queue, Z8530 UART, NXP1000 serial console, EPROM bus swapping, authentic reset past `0o777400100`, storage transfer to RAM, and prompt emission).
2. **Tier 2 — Boundary & Corner Cases**: Edge cases including max path length (32 char name, 4 char type), unaligned disk reads, SASR busy/interrupt flags, full SLB queue, UART baud time-constants, and address mask boundaries.
3. **Tier 3 — Cross-Feature Combinations**: Pairwise tests (e.g. disk image generation + SCSI read; SLB keyboard + framebuffer rendering; serial UART + headless boot).
4. **Tier 4 — Real-World Application Scenarios**: Real-world boot tests with authentic `ivory-fep-roms/fep330/rom.dump` asserting genuine cycle count increments past 50,000 cycles.
5. Publish `/home/pl/projects/ivory/TEST_READY.md` at project root with complete coverage table, test runner command (`cargo test --workspace`), and verification steps.

## Authoritative Inputs
- `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!)
- `/home/pl/projects/ivory/PROJECT.md`
- `/home/pl/projects/ivory/TEST_INFRA.md`
- `docs/DEVELOPER_GUIDE.md`
- `ivory-fep-roms/fep330/rom.dump`
- `.agents/survey_rom_explorer/report.md`
- `.agents/survey_fs_explorer/report.md`
- `.agents/survey_console_explorer/report.md`

## Constraints
- Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` completely.
- Strictly adhere to AGENTS.md (no synthetic guest code, no mock string emitters; tests must verify genuine guest execution).
- Do not modify implementation source code (`crates/xl1200-emu/src/` or `crates/ivory-core/src/`); write tests to `crates/xl1200-emu/tests/` and test crates.
- Update `progress.md` and write a full `handoff.md`.

## 2026-09-05T20:15:54Z
You are the E2E Test Writer for the Standalone Symbolics Ivory XL1200 / NXP1000 project.

Your task assignment and instructions are in:
`/home/pl/projects/ivory/.agents/e2e_test_writer_1/DISPATCH.md`

Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!), `/home/pl/projects/ivory/PROJECT.md`, and `/home/pl/projects/ivory/TEST_INFRA.md`.
Design and create comprehensive opaque-box tests covering Tiers 1-4 for all 17 inventoried features in `crates/xl1200-emu/tests/` and test modules.
When the test suite is complete, publish `/home/pl/projects/ivory/TEST_READY.md` at project root with full coverage tables and test runner commands.
Write your handoff to `/home/pl/projects/ivory/.agents/e2e_test_writer_1/handoff.md` and keep `/home/pl/projects/ivory/.agents/e2e_test_writer_1/progress.md` updated.
When done, message your parent with your summary.

