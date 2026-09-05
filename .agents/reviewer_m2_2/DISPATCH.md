# Task Assignment: Milestone 2 Reviewer 2 — ESDI Stub, I-Bus CSR, & Bus Interconnect Conformance

## Identity
- Role: Code & Architecture Reviewer
- Working Directory: `/home/pl/projects/ivory/.agents/reviewer_m2_2/`
- Target Report: `/home/pl/projects/ivory/.agents/reviewer_m2_2/report.md`
- Handoff Report: `/home/pl/projects/ivory/.agents/reviewer_m2_2/handoff.md`

## Objectives
Review `crates/xl1200-emu/src/hw/esdi_stub.rs`, `ibus.rs`, `mod.rs`, and `bus.rs`:
1. Review `MerlinEsdiStub`: physical address `0x0088c0e8` (`0o0042140350`), ready/idle status `0x0000_0001`, and telemetry counters.
2. Review `MerlinIBusCsr`: physical address `0x00880036` (`0o0042000066`), 100MHz clock and parity enable (`0x0000_0003`).
3. Review `HardwareManager` and `SystemBus`:
   - Verify interior mutability architecture (`RefCell`/`Cell`) preserving `SystemBus::read_word(&self)` immutable signature.
   - Verify `RefUnwindSafe` and `UnwindSafe` panic safety implementations.
   - Verify `normalize_pma` translation of Zone 31 VMA (`0xF888_xxxx`) and PMA (`0x0088_xxxx`).
4. Run verification tests:
   - `nix develop --command cargo build --workspace`
   - `nix develop --command cargo test -p xl1200-emu --test m2_storage_integration_tests`
   - `nix develop --command cargo test -p xl1200-emu --test standalone_tier2_boundaries_tests`
5. State explicit verdict: `APPROVE` or `REQUEST_CHANGES` with concrete rationale in `handoff.md`.

## 2026-09-05T20:43:03Z
You are Milestone 2 Reviewer 2 for the Symbolics Ivory XL1200 project.

Your task assignment and instructions are in:
`/home/pl/projects/ivory/.agents/reviewer_m2_2/DISPATCH.md`

Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!), `/home/pl/projects/ivory/PROJECT.md`, and `/home/pl/projects/ivory/.agents/worker_m2/handoff.md`.
Review `crates/xl1200-emu/src/hw/esdi_stub.rs`, `ibus.rs`, `mod.rs`, and `bus.rs`:
1. MerlinEsdiStub at 0x0088c0e8 returning ready/idle 0x0000_0001.
2. MerlinIBusCsr at 0x00880036 returning 0x0000_0003 (100MHz clock and parity).
3. HardwareManager and SystemBus interior mutability architecture (RefCell/Cell) preserving SystemBus::read_word(&self) immutable signature.
4. RefUnwindSafe and UnwindSafe panic safety implementations.
5. normalize_pma translation of Zone 31 VMA (0xF888_xxxx) and PMA (0x0088_xxxx).
6. Verify with:
   - nix develop --command cargo build --workspace
   - nix develop --command cargo test -p xl1200-emu --test m2_storage_integration_tests
   - nix develop --command cargo test -p xl1200-emu --test standalone_tier2_boundaries_tests
Write your report to `/home/pl/projects/ivory/.agents/reviewer_m2_2/report.md` and handoff to `/home/pl/projects/ivory/.agents/reviewer_m2_2/handoff.md` with explicit verdict: APPROVE or REQUEST_CHANGES.
When done, message your parent with your summary.
