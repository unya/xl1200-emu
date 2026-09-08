# Handoff Report: Milestone 1 Challenger 2 (`teamwork_preview_challenger`)

**Verdict**: **APPROVE**  
**Agent Profile**: Challenger 2 (Critic & Specialist)  
**Assigned Working Directory**: `/home/pl/projects/ivory/.agents/challenger_v6_m1_2`  
**Date**: 2026-09-08  

---

## 1. Observation

1. **CLI Flag Combinations & Halt Interception**:
   - Running `xl1200-emu --ux1200 --no-gui --debugger-on-halt -s 50` with piped stdin:
     - Cycle 19 halt is intercepted cleanly at `PC=0o0777553163` (`DataType::Null` sequencer error).
     - Diagnostic report emitted:
       ```
       ================================================================================
                        IVORY CPU HALT / EXCEPTION INTERCEPTED
       ================================================================================
         Fault Reason:   Sequencer error: instruction fetch encountered uninitialized DataType::Null at PC 0o0777553163:even
         Cycle Count:    19
         Faulting PC:    0o0777553163 (0x07fed673) [Phase: Even]
         Memory Word:    [Next:00:0x1106f9d8] (Tag: Null / 0o00, CDR: Next, Data: 0x1106f9d8)
         Disassembly:    => 0o0777553163: [Null cdr=Next] 0x1106f9d8
       --- Register State ---
         SP:             0o0000020022
         FP:             0o0000020000
         LP:             0o0000020000
         TOS:            [Next:15:0x0001c035] (Tag: BigRatio)
         Continuation:   [Next:46:0x07fe0040]
         Control:        0x00000000
       --- Disassembly Context ---
       --- Control Stack (Top Words) ---
       ```
     - Non-interactive notice emitted: `[*] Non-interactive environment detected (stdin is not a TTY). Post-mortem state captured above.`
     - Process exits cleanly with return code `0`.
   - Running `xl1200-emu --macivory --no-gui --debugger-on-halt -s 50` with piped stdin:
     - Bus fault intercepted at cycle 13 (`0o0000000000`), full post-mortem captured, exits cleanly with code `0`.
   - Running `-H` (short flag) behaves identically to `--debugger-on-halt` across both platforms.

2. **Step Count Boundary Dynamics**:
   - `xl1200-emu --ux1200 --no-gui -H -s 18`: Completes 18 steps without halt, exits `0`.
   - `xl1200-emu --ux1200 --no-gui -H -s 19`: Completes 19 steps at cycle 19 without attempting instruction 20 fetch, exits `0`.
   - `xl1200-emu --ux1200 --no-gui -H -s 20`: Instruction 20 fetch encounters `DataType::Null`, intercepts halt at cycle 19, emits post-mortem summary, exits `0`.
   - `xl1200-emu --ux1200 --no-gui -H -s 100`: Intercepts halt at cycle 19 within budget, does not overrun, exits `0`.
   - Continuous mode `xl1200-emu --ux1200 --no-gui --debugger-on-halt` (no `-s`): Runs continuously until cycle 19 halt, intercepts, exits `0` in < 5 seconds without infinite loops or hanging.

3. **Interactions with `--send-command`, Tracing, Breakpoints, and Snapshots**:
   - `xl1200-emu --ux1200 --no-gui --debugger-on-halt --send-command "Show Status" -s 50`:
     - Command queued to FEP console.
     - Halt intercepted at cycle 19.
     - Subsequent command evaluation loop in `main.rs:589-616` is bypassed because `dbg.cpu.state.halted == true`, preventing false panics or error bailouts. Exits code `0`.
   - `xl1200-emu --ux1200 --no-gui -H -t 1 -s 30`:
     - Emits `[CYCLE ...]` instruction trace lines up to cycle 19, followed by diagnostic summary, exits code `0`.
   - `xl1200-emu --ux1200 --no-gui -H -b 0o0777553145 -s 50`:
     - Stops execution at cycle 5 upon hitting breakpoint at `0o0777553145`, outputs `Breakpoint hit at: 0o0777553145`, does NOT emit halt exception report, exits code `0`.
   - `xl1200-emu --ux1200 --no-gui -H --max-cycles 10`:
     - Pauses at cycle 10, does NOT trigger halt exception report, exits code `0`.
   - `xl1200-emu --ux1200 --no-gui -H -s 50 --save-on-exit <file.json>`:
     - Successfully writes valid JSON snapshot containing `cycle_count: 19` and `pc.address: 0o0777553163`.
   - Standalone `-m xl1200` and `-m nxp1000`:
     - Batch execution steps 50 instructions cleanly without spurious halts, exits code `0`.

4. **REPL Disassembly Alias Parity (`u` vs `d` vs `disasm`)**:
   - In `crates/xl1200-emu/src/debugger.rs:464`:
     ```rust
     "disasm" | "d" | "u" => {
         let addr = parts.get(1)
             .and_then(|s| Self::parse_address(s).ok())
             .unwrap_or(self.cpu.state.pc.address);
         let count = parts.get(2).and_then(|s| s.parse::<usize>().ok()).unwrap_or(8);
         self.print_disassembly(addr, count);
     }
     ```
   - Empirically verified across all combinations:
     - Default PC disassembly: verbatim identical line by line.
     - Explicit octal address (`0o777400100`): verbatim identical.
     - Explicit count (16 words): exactly 16 disassembled instructions matching verbatim.
     - Hex address (`0x00f80000 4`): 4 disassembled instructions matching verbatim.
     - Invalid address fallback (`not_an_address`): falls back to current PC identically across all three aliases.
     - Post-stepping tracking (`s 5`, then `u` vs `d`): both correctly mark updated PC with `=>` at identical addresses.
     - Case-insensitivity (`U` vs `u` vs `D` vs `d`): identical output.
     - Command reference (`help`): line 662 explicitly documents `disasm [addr] [count] / d / u Disassemble memory/ROM`.

5. **Terminal Mode Guard & Non-Blocking Stdin Teardown**:
   - In `crates/xl1200-emu/src/main.rs:546-547`:
     ```rust
     drop(raw_guard.take());
     drop(stdin_reader.take());
     ```
     Both `raw_guard` and `stdin_reader` are explicitly dropped prior to diagnostic summary printing and REPL launch.
   - `RawTerminalGuard::enter()` handles non-TTY environments safely (`is_raw == false`, `orig_termios == None`) without error.
   - `NonBlockingStdinReader`: background reader thread safely terminates when receiver is dropped (`tx.send().is_err() -> return`).

6. **Automated Test Suite Execution**:
   - Created `crates/xl1200-emu/tests/m1_cli_terminal_challenger_tests.rs` with 21 exhaustive adversarial integration tests.
   - Executed `./scripts/test_1gb.sh`:
     - All 21 tests in `m1_cli_terminal_challenger_tests.rs` pass cleanly.
     - Entire workspace test suite passes with **zero failures** under `prlimit --as=1GB`.

---

## 2. Logic Chain

1. **Premise 1**: A robust `--debugger-on-halt` facility must intercept any CPU halt or sequencer exception across all supported hardware configurations (`--ux1200`, `--macivory`, standalone) and argument combinations without crashing, deadlocking, or entering infinite loops.
2. **Premise 2**: In non-interactive batch environments (such as CI or automated test scripts where stdin is not a TTY), the emulator must never hang waiting on `readline()` or stdin input; it must format a comprehensive post-mortem summary and terminate cleanly with status code `0`.
3. **Premise 3**: Interactive terminal raw mode (`RawTerminalGuard`) and background input polling (`NonBlockingStdinReader`) must be fully torn down before dropping into the debugger REPL or printing diagnostic summaries to prevent termios corruption and stdin stream races.
4. **Premise 4**: The REPL `"u"` alias must be an exact drop-in equivalent to `"disasm"` and `"d"`, supporting identical parameter formats (octal, hex, address, count) and error fallbacks.
5. **Deduction**:
   - Observations 1, 2, and 3 demonstrate that `--debugger-on-halt` and `-H` reliably intercept halts across all platforms, preserve exit code `0` in automated non-interactive runs, avoid hanging in continuous mode, safely guard `--send-command` loops against halted CPUs, and coexist cleanly with tracing, breakpoints, and snapshots.
   - Observation 4 confirms that `"u"` behaves identically to `"disasm"` and `"d"` across all test scenarios.
   - Observation 5 confirms that RAII termios restoration and stdin reader thread termination occur prior to REPL launch and on loop termination.
   - Observation 6 confirms full workspace regression safety and strict compliance with the 1GB host memory limit.
   - Therefore, the Milestone 1 implementation satisfies all functional, architectural, and anti-cheating requirements.

---

## 3. Caveats

- Milestone 1 purposefully focuses on the diagnostic debugger on halt and CLI/terminal infrastructure. The underlying root cause for the UX1200 cycle 19 halt (reset vector base offset and authentic ROM addressing) is scheduled for resolution in Milestone 2.
- Testing in automated environments with piped stdin validates the non-interactive path of `main.rs` (`!stdin.is_terminal()`). The interactive REPL command dispatch path was validated through subprocess stdin piping with `-i`.

---

## 4. Conclusion

**VERDICT: APPROVE**

Milestone 1 satisfies all requirements set forth in `PROJECT.md` and `ORIGINAL_REQUEST.md`:
1. `--debugger-on-halt` (and `-H`) reliably catches CPU halts and sequencer exceptions, emitting rich post-mortem diagnostic summaries.
2. Non-interactive batch runs detect non-TTY environments and terminate cleanly with code 0 without blocking.
3. Terminal mode guards and background stdin readers tear down cleanly before diagnostic output and REPL dispatch.
4. The REPL `"u"` command alias is verified to be 100% equivalent to `"d"` and `"disasm"`.
5. All 21 adversarial tests in `m1_cli_terminal_challenger_tests.rs` pass, and the full workspace test suite runs cleanly under `./scripts/test_1gb.sh`.

---

## 5. Verification Method

To independently verify these findings, run:

```bash
# 1. Run the newly added Milestone 1 adversarial challenger test suite
nix develop --command cargo test -p xl1200-emu --test m1_cli_terminal_challenger_tests

# 2. Run the original Milestone 1 test suite
nix develop --command cargo test -p xl1200-emu --test debugger_on_halt_tests

# 3. Run full workspace test suite under 1GB memory limit
./scripts/test_1gb.sh
```

**Invalidation Conditions**:
- Any hang or deadlock when executing `--ux1200 --no-gui --debugger-on-halt` with non-interactive stdin.
- Failure of REPL `"u"` to match `"disasm"` output for identical inputs.
- Unhandled panics or non-zero exit codes when `--debugger-on-halt` captures a halt in batch runs.
- Memory usage exceeding 1GB during `./scripts/test_1gb.sh`.
