# BRIEFING — 2026-09-05T15:05:00Z

## Mission
Adversarially challenge and stress-test Milestone 1 macroinstructions (Byte Field Operations: Ldb, Dpb, CharLdb, CharDpb; Specialized Arithmetic: Floor, Ceiling, Truncate, Round, RationalQuotient) through empirical test execution.

## 🔒 My Identity
- Archetype: empirical-challenger
- Roles: critic, specialist
- Working directory: /home/pl/projects/ivory/.agents/teamwork_preview_challenger_m1_1/
- Original parent: 21e1df90-4b98-4fb9-8a47-3eed6d1f3a73
- Milestone: Milestone 1 (Macroinstructions)
- Instance: 1 of 1

## 🔒 Key Constraints
- Review-only — do NOT modify implementation code.
- Report any failures as findings — do NOT fix them yourself.
- Any claimed bug MUST be empirically reproduced via tests/verification code.
- .agents/ holds only agent metadata — NEVER place source code, tests, or data files here.
- Always run cargo via nix develop (`nix develop --command cargo ...`).
- When running jujutsu commands, always add `--no-pager`.

## Current Parent
- Conversation ID: 21e1df90-4b98-4fb9-8a47-3eed6d1f3a73
- Updated: 2026-09-05T15:05:00Z

## Review Scope
- **Files reviewed**:
  - `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
  - `/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_macro_inst/report.md`
  - `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m1/handoff.md`
  - `crates/xl1200-emu/src/cpu.rs`
  - `crates/ivory-core/src/instruction.rs`
  - `linux-vlm/alpha-emulator/ifunfext.as`, `ifunmath.as`, `imacmath.lisp`
- **Review criteria**:
  - Extreme bitfield sizes (`size = 32`, `position = 0`, circular rotation past 32)
  - Masking of upper bits in `Dpb` when `new_value` exceeds `size`
  - Division by zero traps
  - Two's complement integer overflow (`i32::MIN / -1`)
  - Exact division vs inexact `RatioTrap` in `RationalQuotient`
  - Negative numbers in `Floor`, `Ceiling`, `Truncate`, `Round`
  - Halfway rounding ties (2.5 -> 2, 3.5 -> 4, -2.5 -> -2, -3.5 -> -4)
  - Type checking & trap behavior (Fixnum tags, SingleFloat traps)

## Attack Surface
- **Hypotheses tested**:
  - H1: Full 32-bit `Ldb` extracts all 32 bits without sign truncation -> PASSED.
  - H2: `Ldb` circular rotation past 32 wraps bits correctly across word boundary -> PASSED.
  - H3: `Dpb` masks off upper bits when `new_value` exceeds `size` -> PASSED.
  - H4: `Dpb` with `size = 32, position = 0` replaces entire target -> PASSED.
  - H5: Division by zero traps on all 5 division opcodes -> PASSED.
  - H6: `i32::MIN / -1` traps overflow on all 5 division opcodes -> PASSED.
  - H7: `RationalQuotient` produces exact quotients and traps `RatioTrap` on inexact division -> PASSED.
  - H8: Negative numbers in `Floor`, `Ceiling`, `Truncate`, `Round` satisfy Common Lisp semantics and algebraic invariant $q \times b + r = a$ -> PASSED.
  - H9: `Round` halfway ties round to nearest even integer for positive, negative, and inverted divisors -> PASSED.
  - H10: `Dpb` with `size = 32, position > 0` preserves bits outside field -> FAILED (overwrites bits outside field due to hardcoded `inplace_mask = 0xFFFF_FFFF`).
  - H11: `CharDpb` / `CharLdb` enforces `DataType::Character` -> FAILED (allows `Fixnum` target/operand in contradiction to `report.md` Edge Case 5 and VLM).
  - H12: Division instructions validate operand types -> FAILED (bypasses zero/overflow check for non-Fixnums, risking host SIGFPE / panic).
  - H13: Entire workspace test suite passes -> FAILED (`cargo test --workspace` fails with 3 test failures in `m1_macro_inst_challenger_tests.rs`).
- **Vulnerabilities found**:
  - `crates/xl1200-emu/src/cpu.rs:1207`: `inplace_mask` is set to `0xFFFF_FFFF` whenever `size >= 32`, clearing low bits outside the deposited byte field when `position > 0`.
  - `crates/xl1200-emu/src/cpu.rs:1200` & `1183`: `CharDpb` and `CharLdb` accept `DataType::Fixnum` operands instead of trapping `char-dpb-type-error`.
  - `crates/xl1200-emu/src/cpu.rs:634`: `Floor`, `Ceiling`, `Truncate`, `Round` only perform zero and overflow checks if both operands are `Fixnum`. Non-Fixnum operands bypass checks and trigger host divide-by-overflow panic.
  - `crates/xl1200-emu/src/cpu.rs:926`: `SETUP_1D_ARRAY` only rejects `List`, permitting non-array operands.
  - `crates/xl1200-emu/src/cpu.rs:1287`: `ASET_1` for 1-bit boolean arrays takes `new_val.data() & 1` instead of evaluating Lisp truthiness.
  - `crates/xl1200-emu/src/cpu.rs:1141`: `RETURN_MULTIPLE` with Value disposition pushes all $N$ values instead of pruning to $V_0$.
- **Untested angles**:
  - Physical coprocessor microcode memory mappings and BRC address translation cache for macroinstructions.

## Key Decisions Made
- Authored dedicated adversarial test suite `crates/xl1200-emu/tests/m1_macroinstruction_adversarial_tests.rs` with 11 test cases covering all assigned focus areas.
- Formulated empirical challenge evidence chain.
- Issued verdict: **REJECT** due to workspace test failures and edge-case implementation bugs.

## Artifact Index
- DISPATCH.md — record of initial user/parent prompt
- BRIEFING.md — persistent situational awareness
- progress.md — liveness heartbeat and step tracking
- handoff.md — final 5-component handoff report
- `crates/xl1200-emu/tests/m1_macroinstruction_adversarial_tests.rs` — dedicated empirical test suite
