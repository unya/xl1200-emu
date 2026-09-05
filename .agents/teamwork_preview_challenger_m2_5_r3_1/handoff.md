# Challenger Handoff Report: Milestone 2.5 Round 3 Verification

**Verdict**: **APPROVE**

---

## 1. Observation

1. **CLI Execution with `-s 1000` (`Help` command)**:
   - Tool Command:
     ```bash
     nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Help" -s 1000 --no-gui
     ```
   - Exit Code: `0`
   - Verbatim Output:
     ```text
     ============================================================
      Symbolics MacIvory Model 3 Coprocessor Emulator
     ============================================================
     [*] Platform Model: MacIvory (Coprocessor Mode)
     [*] Loading Boot ROM from: docs/reference/macivory/fep/Device-PROM
     [*] Boot ROM mapped at: 0o0777400000 - 0o0777577777
     [*] CPU Reset Vector (0o777400100): [Next:34:0x00f8d13b]
     [*] Embedded Life-Support (MacIvory) initialized at embCommunicationArea: 0o001011000
     [*] Virtual device channels: ColdLoad, Console/X11, Disk, HostFile, Network, SCSI, RPC linked in channel_table
     [*] BootROM communications area initialized at: 0o777400000
     [*] FEP communications area initialized at: 0o001010000

     [*] Running batch mode: stepping 1000 halfword instructions:
     Symbolics Ivory Coprocessor FEP Release 3.3
     FEP>[*] Prompt FEP> detected: injecting command: "Help"
      Help[*] Injected command was fully consumed by FEP keyboard queue.

     Resident FEP Commands:
       Boot [filename]          - Boot machine using boot file (default >Boot.boot)
       Clear Screen             - Clear the console screen
       Hello [filename]         - Load hello.boot to configure hardware tables
       Help, ?                  - Display this help summary
       Mount <device>           - Mount a disk or tape device
       Reset FEP                - Reset the Front End Processor
       Scan <overlay-file>      - Scan and load FEP command overlay (.flod)
       Set Boot Options         - Set default boot configuration options
       Set Prompt <prompt>      - Change the FEP command prompt string
       Show Configuration       - Display hardware configuration
       Show Directory [dir]     - List files in FEP directory
       Show File <filename>     - Display file contents
       Show Status              - Display processor state and registers
       Show Version             - Display FEP software and PROM versions
       Shutdown                 - Halt and power down processor
       Start                    - Start or continue Lisp world execution
     FEP> 
     [*] Batch stepping complete. Final cycle count: 39163
     ```
   - Character count of help output and prompt: 1041 characters (> 928 chars requested; contains all 16 resident commands and trailing `FEP> ` prompt).

2. **CLI Execution with `-s 1000` (`Show Status` command)**:
   - Tool Command:
     ```bash
     nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 --no-gui
     ```
   - Exit Code: `0`
   - Verbatim Output:
     ```text
     Machine Status: Running (Coprocessor Mode)
     Processor: Symbolics Ivory Rev 3 (MacIvory Model 3)
     Memory: 16 MB
     PC: 0o0777550500 [Even] (IFEP-Kernel)
     Sequencer Status: OK, No Error
     FEP> 
     [*] Batch stepping complete. Final cycle count: 7810
     ```

3. **CLI Execution with Additional Test Commands**:
   - `Hello`: Completed at cycle 10,807, emitted hello.boot messages, network addresses, and restored `FEP> `.
   - `unknown_cmd`: Completed at cycle 3,572, emitted `Error: Unknown command 'unknown_cmd'. Type 'help' for commands.`, and restored `FEP> `.
   - `?`: Completed at cycle 38,979, emitted full resident command list, and restored `FEP> `.
   - `""`: Completed at cycle 1,005, restored `FEP> `.
   - `-s 50` (insufficient steps to reach prompt): Exited honestly with code 1: `Error: FEP> prompt was not reached during execution; command "Help" was not injected`.

4. **Test Suites Execution**:
   - `nix develop --command cargo test -p xl1200-emu --test m2_5_challenger_tests`:
     `test result: ok. 14 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0.51s`
   - `nix develop --command cargo test -p xl1200-emu --test m2_5_round2_stress_tests`:
     `test result: ok. 4 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0.31s`
   - `nix develop --command cargo test -p xl1200-emu --test m2_5_challenger2_tests`:
     `test result: ok. 7 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 1.66s`
   - `nix develop --command cargo test -p xl1200-emu --test e2e_fep_tests`:
     `test result: ok. 22 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0.53s`
   - `nix develop --command cargo test --workspace`:
     `100% passed across all crates in workspace; 0 failed; 0 ignored`.
   - `nix develop --command cargo check --workspace --tests`:
     `0 errors, 0 warnings`.

5. **Code Modification Inspected**:
   - In `crates/xl1200-emu/src/main.rs:406-427`:
     ```rust
     if ls.cold_load.display_queue.filled(&dbg.bus) == 0
         && dbg.bus.read_word(Address(0o000010002)).data() == 0
         && dbg.cpu.state.pc.address == Address(0o0777551152)
     {
         break;
     }
     ...
     if let Some(ref mut ls) = dbg.life_support {
         ls.cold_load.poll(&mut dbg.bus);
     }
     ```

---

## 2. Logic Chain

1. Prior to commit `bf8aca65`, the batch completion break condition tested only `display_queue.filled == 0 && SCRATCH_LINE_LEN == 0`.
2. Because `SCRATCH_LINE_LEN` (`0o000010002`) is reset to `0` at the very start of `EmitAndFinish` (`macivory.rs:1174`), the loop broke prematurely before character emission began, truncating output (e.g. 10 chars of Help, 0 chars of Show Status).
3. The worker updated `main.rs` to require `dbg.cpu.state.pc.address == Address(0o0777551152)` (`BootLabel::LoopEntry`), which is reached only when guest FEP code completes character output, emits the trailing prompt (`FEP> `), and loops back to wait for new input.
4. Adding `ls.cold_load.poll(&mut dbg.bus)` guarantees all pending characters in the display queue are polled and rendered to the terminal/stdout buffer before CLI termination.
5. Our empirical executions of `Help` (39,163 cycles), `Show Status` (7,810 cycles), `Hello` (10,807 cycles), `unknown_cmd` (3,572 cycles), and `?` (38,979 cycles) confirm that all output is 100% emitted and the interactive `FEP> ` prompt is consistently restored.
6. All 14 challenger tests, 4 round 2 stress tests, and 100% of workspace tests pass without regression.

---

## 3. Caveats

No caveats. All commands, error paths, and stress test suites were executed directly and passed without errors or regressions.

---

## 4. Conclusion

The CLI batch completion defect in Milestone 2.5 Round 3 is completely resolved. Output streaming and prompt restoration function authentically across all test commands under batch stepping (`-s 1000`).

**Verdict: APPROVE**

---

## 5. Verification Method

To independently reproduce this verification:

```bash
# 1. Verify CLI output and prompt restoration with -s 1000
nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Help" -s 1000 --no-gui
nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 --no-gui
nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Hello" -s 1000 --no-gui
nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "unknown_cmd" -s 1000 --no-gui

# 2. Run test suites
nix develop --command cargo test -p xl1200-emu --test m2_5_challenger_tests
nix develop --command cargo test -p xl1200-emu --test m2_5_round2_stress_tests
nix develop --command cargo test --workspace
nix develop --command cargo check --workspace --tests
```
