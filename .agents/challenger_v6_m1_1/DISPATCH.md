# Dispatch: Challenger 1 for Milestone 1

- Working Directory: `/home/pl/projects/ivory/.agents/challenger_v6_m1_1`
- Scope Document: `/home/pl/projects/ivory/PROJECT.md`
- Original Request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`

Tasks:
1. Empirically verify `--debugger-on-halt` under adversarial conditions:
   - Test halts under various simulated conditions: `%halt`, uninitialized `DataType::Null`, invalid memory access, non-callable indirect calls.
   - Test non-interactive stdin: piping empty input, closing stdin, providing mock commands.
   - Verify diagnostic summary contains all expected fields (fault PC, registers, disassembly context, stack dump).
   - Verify that batch tests do not block or hang.
2. Write stress / adversarial tests in `crates/xl1200-emu/tests/` (e.g. `crates/xl1200-emu/tests/m1_debugger_challenger_tests.rs`).
3. Run tests under `./scripts/test_1gb.sh`.
4. Issue verdict (APPROVE or REQUEST_CHANGES) in `/home/pl/projects/ivory/.agents/challenger_v6_m1_1/handoff.md`.

## 2026-09-08T15:31:30Z

<USER_REQUEST>
You are Challenger 1 for Milestone 1 (`teamwork_preview_challenger`).
Your assigned working directory is: `/home/pl/projects/ivory/.agents/challenger_v6_m1_1`

Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` and `/home/pl/projects/ivory/PROJECT.md`.
Read `/home/pl/projects/ivory/.agents/challenger_v6_m1_1/DISPATCH.md`.

Empirically challenge the `--debugger-on-halt` facility under adverse conditions:
- Test various halt conditions (%halt, Null fetch, bus fault, non-callable call).
- Test stdin edge cases (piped empty input, closed stdin, batch execution).
- Verify diagnostic summary contains all expected fields.
- Write adversarial tests in `crates/xl1200-emu/tests/` (e.g. `crates/xl1200-emu/tests/m1_debugger_challenger_tests.rs`).
- Run `./scripts/test_1gb.sh`.

Issue your verdict (APPROVE or REQUEST_CHANGES) in `/home/pl/projects/ivory/.agents/challenger_v6_m1_1/handoff.md`. Send a completion message.
</USER_REQUEST>
