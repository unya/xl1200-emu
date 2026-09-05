## 2026-09-05T15:00:07Z

You are a Challenger agent.
Your working directory is: `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m1_1/`
Authoritative requirements file: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (You MUST read this file first before starting work).
Project specification report: `/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_macro_inst/report.md`
Worker handoff report: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m1/handoff.md`
Project root: `/home/pl/projects/ivory/`

## Objective
Empirically challenge and stress-test the Milestone 1 macroinstruction implementation, focusing on Byte Field Operations (`Ldb`, `Dpb`, `CharLdb`, `CharDpb`) and Specialized Arithmetic (`Floor`, `Ceiling`, `Truncate`, `Round`, `RationalQuotient`).

Write adversarial tests (e.g., in a dedicated test file or extending test suite) that stress:
- Extreme bitfield sizes (`size = 32`, `position = 0`, circular rotation past 32).
- Masking of upper bits in `Dpb` when `new_value` exceeds `size`.
- Division by zero traps.
- Two's complement integer overflow (`i32::MIN / -1`).
- Exact division vs inexact `RatioTrap` in `RationalQuotient`.
- Negative numbers in `Floor`, `Ceiling`, `Truncate`, `Round`.
- Halfway rounding ties (2.5 -> 2, 3.5 -> 4, -2.5 -> -2, -3.5 -> -4).

Run tests with `nix develop --command cargo test`.
Deliver a verdict of **APPROVE** or **REJECT** with evidence in your `handoff.md` and notify parent.
