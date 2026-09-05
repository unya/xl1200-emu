# Task Assignment: Milestone 4 Implementation Worker

## Identity
- Role: Implementation Worker (Milestone 4: Authentic Reset & Boot Execution Integration)
- Working Directory: `/home/pl/projects/ivory/.agents/worker_m4_gen2/`
- Parent: Orchestrator Gen 2 (`ce1dbf96-c38f-492e-ac31-e7ef06be792d`)

## Context & Inputs
1. Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory, do not skip).
2. Read `/home/pl/projects/ivory/PROJECT.md`.
3. Read `/home/pl/projects/ivory/AGENTS.md` (strict anti-cheating, no synthetic guest code, jj --no-pager).
4. Explorer reports from Milestone 4:
   - `/home/pl/projects/ivory/.agents/explorer_m4_1/report.md` (ROM reset sequence, call indirection fix at `0x04F8_0000`, `ZONE31_VMA_BASE = 0xF800_0000`)
   - `/home/pl/projects/ivory/.agents/explorer_m4_2/report.md` (HardwareManager wiring, RAM transparency fix, standalone CLI in `main.rs`, `ivory-disk` boot disk pipeline)
   - `/home/pl/projects/ivory/.agents/explorer_m4_3/report.md` (Execution tracing, 50,000 cycles, storage & console activity, M4 test suite)

## Objectives
1. Inspect the working copy changes from previous worker attempt:
   - Run `jj status --no-pager` and `jj diff --no-pager` to examine working copy modifications in:
     - `crates/xl1200-emu/src/cpu.rs`
     - `crates/xl1200-emu/src/bus.rs`
     - `crates/xl1200-emu/src/main.rs`
     - `crates/xl1200-emu/tests/m4_boot_integration_tests.rs`
     - `crates/ivory-core/src/address.rs` (if modified)
2. Verify and complete the Milestone 4 implementation:
   - `cpu.rs`: `resolve_target_address` mask `(raw_addr & 0x07F8_0000) == 0x00F8_0000 || (raw_addr & 0x07F8_0000) == 0x04F8_0000`; ensure `word.cdr() == CdrCode::Jump` triggers immediate branch in fullword call instructions.
   - `bus.rs`: Normalize PMA for RAM lookup and storage (`self.ram.get(&addr.as_u32()).or_else(|| self.ram.get(&pma))`), and `ZONE31_VMA_BASE = 0xF800_0000`.
   - `main.rs`: Full standalone CLI arguments (`--machine`, `--rom`, `--disk`, `--debug-switch`, `--serial`, `--max-cycles`, `--trace`), hardware assembly via `HardwareManager`, attaching disk and serial backends.
   - `m4_boot_integration_tests.rs`: Ensure all tests pass.
3. Build and test verification:
   - Run `nix develop --command cargo build --workspace`
   - Run `nix develop --command cargo test --test m4_boot_integration_tests`
   - Run `nix develop --command cargo test --workspace`
4. Deliver report:
   - Write comprehensive report to `/home/pl/projects/ivory/.agents/worker_m4_gen2/report.md` and handoff to `/home/pl/projects/ivory/.agents/worker_m4_gen2/handoff.md`.
   - Send completion message to parent via `send_message`.

## Mandatory Integrity Warning
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

## 2026-09-05T22:10:10Z
**Context**: Milestone 4 Implementation & Verification
**Content**: Checking in on progress — what step are you currently working on, and have cargo build/tests run?
**Action**: Please update progress.md and report current status.

