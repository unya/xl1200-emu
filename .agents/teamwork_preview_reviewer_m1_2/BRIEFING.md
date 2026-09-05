# BRIEFING — 2026-09-05T15:00:07Z

## Mission
Independently review the Milestone 1 macroinstruction implementation for correctness, edge cases, Common Lisp semantics, array subword packing, ReturnMultiple disposition, and test/build integrity.

## 🔒 My Identity
- Archetype: reviewer / critic
- Roles: reviewer, critic
- Working directory: /home/pl/projects/ivory/.agents/teamwork_preview_reviewer_m1_2
- Original parent: 21e1df90-4b98-4fb9-8a47-3eed6d1f3a73
- Milestone: Milestone 1 Macroinstruction Review
- Instance: 2 of 2

## 🔒 Key Constraints
- Review-only — do NOT modify implementation code
- Check for integrity violations (hardcoded test outputs, dummy implementations, facade logic, bypassed tasks)
- Do NOT write to other agents' directories or edit production code
- Always use `jj --no-pager`
- Run test commands via `nix develop --command cargo test ...`

## Current Parent
- Conversation ID: 21e1df90-4b98-4fb9-8a47-3eed6d1f3a73
- Updated: 2026-09-05T15:02:45Z

## Review Scope
- **Files to review**:
  - `crates/ivory-core/src/instruction.rs`
  - `crates/xl1200-emu/src/cpu.rs`
  - `crates/xl1200-emu/tests/macroinstruction_tests.rs`
- **Interface contracts**:
  - `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
  - `/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_macro_inst/report.md`
  - `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m1/handoff.md`
  - `linux-vlm/c-emulator/emulator.c`
  - `linux-vlm/alpha-emulator/fcallmac.lisp`
  - `linux-vlm/alpha-emulator/imacarra.lisp`
- **Review criteria**:
  - Correctness of division & rounding semantics (ROUND ties to even, FLOOR to -inf, CEILING to +inf, TRUNCATE to 0, 2 values returned)
  - Array subword packing (8-bit, 16-bit, 1-bit boolean, bit contamination, Aloc1 rejecting packed arrays)
  - ReturnMultiple handling caller Value Disposition (Effect, Value, Multiple)
  - Code quality, tests, and adversarial edge cases

## Key Decisions Made
- Completed deep-dive technical review across all 19 macroinstructions.
- Confirmed division & rounding semantics are strictly correct according to Common Lisp (ROUND ties to even, FLOOR to -inf, CEILING to +inf, TRUNCATE to 0, 2 values returned on stack).
- Confirmed array subword packing (8-bit, 16-bit, 1-bit boolean) has no bit contamination, and Aloc1 correctly rejects packed arrays.
- Discovered CRITICAL defect in `ReturnMultiple`:
  1. Under `ValueDispositionValue` (`val_disp == 1`), if $N > 1$, it pushes all $N$ values instead of 1 value ($V_0$).
  2. Under `ValueDispositionMultiple` (`val_disp == 3`), it fails to push Fixnum count $N$ to TOS as required by Ivory multiple-value calling convention (`TakeValues`).
  3. `test_return_multiple_disposition_matrix` asserted `initial_sp + 3` instead of `initial_sp + 4` (with count on top) and omitted testing $N > 1$ under `val_disp == 1`.
- Verdict: **REQUEST_CHANGES**.

## Artifact Index
- `.agents/teamwork_preview_reviewer_m1_2/DISPATCH.md` — Inbound instructions
- `.agents/teamwork_preview_reviewer_m1_2/BRIEFING.md` — Working state & memory
- `.agents/teamwork_preview_reviewer_m1_2/progress.md` — Liveness heartbeat
- `.agents/teamwork_preview_reviewer_m1_2/handoff.md` — Final Review & Adversarial Critic Report

## Review Checklist
- **Items reviewed**:
  - `crates/ivory-core/src/instruction.rs`
  - `crates/xl1200-emu/src/cpu.rs`
  - `crates/xl1200-emu/tests/macroinstruction_tests.rs`
- **Verdict**: REQUEST_CHANGES
- **Unverified claims**:
  - Worker claimed `ReturnMultiple` correctly handles all caller Value Dispositions (Refuted: fails for `val_disp = 1` with $N > 1$ and `val_disp = 3` missing count on TOS).

## Attack Surface
- **Hypotheses tested**:
  - Division edge cases: negative dividends, negative divisors, ties in round, divide by zero, overflow. (Result: Math is robust).
  - Array packing: adjacent bit contamination in 8-bit, 16-bit, 1-bit boolean, Aloc1 on packed array. (Result: Bit masking is clean, Aloc1 traps properly).
  - Calling convention / ReturnMultiple: Caller expects 1 value when callee returns 3 values; Caller expects multiple values and uses TakeValues. (Result: BROKEN).
- **Vulnerabilities found**:
  - `ReturnMultiple` stack pollution under `ValueDispositionValue` when $N > 1$.
  - `ReturnMultiple` missing Fixnum $N$ count on TOS under `ValueDispositionMultiple`.
  - `ReturnSingle` missing Fixnum 1 count on TOS under `ValueDispositionMultiple`.
  - `FinishCallN` argument count double-increment (`raw_arg.saturating_add(1)`).
- **Untested angles**:
  - Floating point division contagion (deferred / out of scope for M1).
