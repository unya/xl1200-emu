## 2026-09-05T15:32:41Z
You are a Worker agent.
Your working directory is: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m1_r3/`
Authoritative requirements file: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (You MUST read this file first before starting work).
Reviewer handoff with exact issue: `/home/pl/projects/ivory/.agents/teamwork_preview_reviewer_m1_r2_1/handoff.md`
Project root: `/home/pl/projects/ivory/`

## Exclusive Write Ownership
- `crates/xl1200-emu/src/cpu.rs`
- `crates/xl1200-emu/tests/m1_macroinstruction_adversarial_tests.rs`

## Objective
Fix the operand evaluation order bug in `op::QUOTIENT` identified by `reviewer_m1_r2_1`:
In `crates/xl1200-emu/src/cpu.rs` lines 631–634:
Currently:
```rust
op::QUOTIENT => {
    let arg1 = self.pop_stack(bus);
    let arg2 = self.read_operand(inst, bus);
```
Change to:
```rust
op::QUOTIENT => {
    let arg2 = self.read_operand(inst, bus);
    let arg1 = self.pop_stack(bus);
```
This ensures `arg2` (the divisor on top of stack in SP-pop mode) is read first, and `arg1` (the dividend beneath it) is popped second, exactly matching `FLOOR`, `CEILING`, `TRUNCATE`, `ROUND`, and `RATIONAL_QUOTIENT`.

## MANDATORY INTEGRITY WARNING
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

## Verification
- Run `nix develop --command cargo test -p xl1200-emu --test m1_macroinstruction_adversarial_tests`
- Run `nix develop --command cargo test --workspace`
- Ensure 100% tests pass (201/201 tests passing).
- Commit changes via `jj commit -m "Fix QUOTIENT operand evaluation order in SP-pop mode" --no-pager`.
- Write `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m1_r3/handoff.md` and notify parent.
