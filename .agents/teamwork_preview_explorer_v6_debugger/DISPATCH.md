# Dispatch: Explorer v6 Debugger-on-Halt

- Working Directory: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_v6_debugger`
- Scope Document: `/home/pl/projects/ivory/PROJECT.md`
- Original Request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`

Investigate debugger-on-halt facility in xl1200-emu:
1. Review CPU execution loop in `crates/xl1200-emu/src/main.rs`, `cpu.rs`, `bus.rs`, and `debugger.rs`.
2. Determine how CPU halts, sequencer errors, %halt, unsupported macroinstructions, unhandled traps, and uninitialized memory fetches are represented and propagated.
3. Determine how the interactive debugger REPL is invoked and how `--debugger-on-halt` CLI flag should be wired.
4. Determine how batch/non-interactive test runs should cleanly capture diagnostics without hanging on stdin.
5. Produce `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_v6_debugger/analysis.md` and `handoff.md`.

## 2026-09-08T15:09:57Z
You are Explorer 1 (teamwork_preview_explorer).
Your assigned working directory is: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_v6_debugger`
You must read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` before starting work. Do not summarize or skip it.
Also read `/home/pl/projects/ivory/PROJECT.md` and `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_v6_debugger/DISPATCH.md`.

TASK:
Investigate how to implement the "debugger on halt" facility in `xl1200-emu`:
1. Examine `crates/xl1200-emu/src/main.rs`, `cpu.rs`, `bus.rs`, and `debugger.rs` to see how the CPU stepping loop is structured and how halts/exceptions (sequencer errors, %halt, unsupported macroinstructions, unhandled traps, uninitialized memory fetches) are currently handled and returned.
2. Determine how the interactive debugger REPL is instantiated and invoked (`Debugger::new`, interactive command loop, inspecting registers, stepping, dumping memory, disassembling).
3. Design the `--debugger-on-halt` CLI option in `main.rs` (and default behavior in interactive/terminal modes): what diagnostic summary should be printed (faulting PC, instruction/disassembly, SP, FP, LP, TOS, memory address) before handing control to the REPL.
4. Determine how batch test execution (e.g. `cargo test`, non-interactive runs where stdin is not a TTY or is empty/closed) can handle halts cleanly without hanging, producing descriptive error messages or post-mortem state captures.
5. Provide precise file paths, function signatures, struct changes, and implementation steps.

Anti-cheating: Strictly adhere to AGENTS.md § 6. No synthetic guest instructions or fake emitters.

OUTPUT:
Write your comprehensive investigation to:
`/home/pl/projects/ivory/.agents/teamwork_preview_explorer_v6_debugger/analysis.md`
And write your handoff report to:
`/home/pl/projects/ivory/.agents/teamwork_preview_explorer_v6_debugger/handoff.md`
Send a completion message when done.

