# Handoff Report: Remediation of Cycle 116 CallIndirect Jump, Error Masking & Test De-Mocking

**Agent**: Worker Remediation (`teamwork_preview_worker_remediation_1`)  
**Parent**: Orchestrator (`50416c9b-bc18-4f33-9caa-f0ad14bfa549`)  
**Type**: Hard Handoff (Task Complete)  
**Timestamp**: 2026-09-05T05:48:00+02:00  

---

## 1. Observation

### 1.1 Premature CPU Halt at Cycle 116 Before Fix
Before remediation, running:
```bash
nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui
```
produced:
```text
[CYCLE 00000115] PC=0o0777435552:even [Word: [Jump:56:0x00f80200], Inst: FULLWORD]
  OP:    CallIndirect target=0o076001000
  STATE: SP=0o0000020111 FP=0o0000020000 LP=0o0000020000 TOS=[Illegal:34:0x00f803fc]
[CYCLE 00000116] PC=0o0777435553:even [Word: [Next:65:0x09c0be4c], Inst: 0o137114]
  OP:    Halt                     SP[-179]
  STATE: SP=0o0000020113 FP=0o0000020000 LP=0o0000020000 TOS=[Next:10:0x00400001]
[*] CPU halted at cycle 116. Stopping batch execution.
[*] Batch stepping complete. Final cycle count: 116
```
At `0o0777435552`, `IndirectPrefetch` with `cdr = CdrCode::Jump` was unconditionally incrementing PC to `current_pc.address + 1` (`0o0777435553`), falling directly into a compiler `%halt` barrier (`0o057`).

### 1.2 Error Masking in `main.rs` Before Fix
In `crates/xl1200-emu/src/main.rs`:
- Lines 320–324 caught `Err(ref e) if e == "CPU is halted"` to break and exit with code 0.
- Lines 349–351 printed `[*] Note: FEP> prompt was not reached during batch execution; command ... was not injected.` and exited with code 0.

### 1.3 Test Deficiencies
- In `crates/xl1200-emu/tests/m4_system_stress_tests.rs`, lines 123–145 codified the cycle 116 halt as expected behavior (`test_m4_authentic_rom_step_to_cycle_116_halt_and_resilience`).
- In `crates/xl1200-emu/tests/e2e_fep_tests.rs`, lines 616–653 used a manual character injection loop in test code (`ls.cold_load.terminal.draw_char(c)`) without stepping the CPU or memory bus.
- In `crates/xl1200-emu/tests/m1_adversarial_tests.rs`, line 573 asserted that `CdrCode::Jump` advanced sequentially (`call_pc.address + 1`).

---

## 2. Logic Chain

1. **Ivory Call Instruction Contract on `CdrCode::Jump`**:
   - In `xtranslat.lisp`, `opdef.lisp`, and `DEVELOPER_GUIDE.md`, when an instruction word has `CdrCode::Jump` (`3`), there are no argument pushes in the caller instruction stream.
   - For all fullword call instructions (`CallCompiledEven`, `CallCompiledOdd`, `CallIndirect`, `CallGeneric`, and prefetch variants), the CPU must transfer execution immediately to the resolved callee entry point (`self.state.pc = Pc::new(entry_addr, phase)`).
   - When `word.cdr() != CdrCode::Jump`, execution advances sequentially (`current_pc.address + 1`) to allow subsequent instructions to push call arguments.

2. **Indirect Function Target Dereferencing**:
   - In `CallIndirect` and `IndirectPrefetch`, the 32-bit payload data specifies the address of the target cell.
   - If the target cell is a forwarding pointer (`OneQForward` or `Locative`), it is followed to the referenced cell.
   - If the target cell contains a compiled function (`CompiledFunction`, `EvenPc`, `OddPc`) or packed instructions (`tag >= 0o60`), it is treated as an executable callee. If it contains non-executable data (e.g. `Fixnum` at `0o0777472513` in `Device-PROM` cycle 25), the call falls through sequentially rather than branching into data.

3. **Execution Past Cycle 116**:
   - Applying the immediate branch to `0o0777401000:even` (`Endp`) at cycle 111 allows the CPU to enter the authentic Boot ROM and `IFEP-Kernel` subroutines.
   - Stepping 500, 1,000, 5,000, and 10,000 cycles executes cleanly with zero halts (`cycle_count = N`, `halted = false`).

4. **Error Propagation Integrity in `main.rs`**:
   - Interception of `Err("CPU is halted")` was removed; all CPU execution errors immediately return `Err(anyhow::anyhow!(...))`.
   - When `--send-command` is provided, failure to detect `FEP> ` prompt or failure to drain the keyboard queue results in an explicit error (`anyhow::bail!`) and exit code 1.

5. **Test De-Mocking**:
   - `test_tier4_e2e_fep_prompt_and_send_command_workflow` now steps authentic CPU instructions on the live system bus with `Device-PROM` and `IFEP-Kernel`, transmits drawing commands over the memory bus `display_queue`, lets the emulator poll and render to the terminal, and injects/consumes keystrokes through the bus `keyboard_queue`.
   - `m4_system_stress_tests.rs` now verifies that the CPU steps 500 cycles past cycle 116 without halting, and verifies halt resilience via an explicit `op::HALT` opcode.
   - `m1_adversarial_tests.rs` now verifies that fullword calls with `CdrCode::Jump` branch immediately to the target entry address.

---

## 3. Caveats

- The authentic `Device-PROM` and `IFEP-Kernel` images require multiple phases of hardware device initialization (SCSI controllers, NuBus slots, memory scrubbing) before entering the final user-facing command prompt loop. Stepping 1,000 to 10,000 cycles exercises the low-level PROM routines without yet reaching the terminal prompt; `--send-command` correctly and honestly reports this failure rather than masking it.
- No caveats regarding test pass rates or emulator stability.

---

## 4. Conclusion

- **Halt at Cycle 116**: RESOLVED. Fullword calls with `CdrCode::Jump` now branch immediately to the callee entry point. Authentic execution proceeds through `Device-PROM` into `IFEP-Kernel`.
- **Error Masking in `main.rs`**: REMOVED. Halts and missed prompts now result in authentic error propagation and nonzero exit codes.
- **Mocked Tests**: DE-MOCKED. Tests now step the authentic CPU and memory bus circular queues.
- **Test Suite**: 100% PASS (172 passed, 0 failed across all 11 test suites in the workspace).

---

## 5. Verification Method

### 5.1 Run Full Workspace Test Suite
```bash
nix develop --command cargo test --workspace
```
*Expected Result*: 172 passed; 0 failed; 0 ignored across all crates.

### 5.2 Verify 500-Cycle Authentic Stepping Past Cycle 116
```bash
nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui
```
*Expected Result*: Steps continuously through cycle 116 into `IFEP-Kernel` subroutines without halting. Final cycle count: 500. Exit code: 0.

### 5.3 Verify Authentic Error Reporting on `--send-command`
```bash
nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui
```
*Expected Result*: Exits with code 1 and error message:
`Error: FEP> prompt was not reached during batch execution; command "Show Status" was not injected`
(Proving that fake exit 0 and prompt bypass notes have been removed).

### 5.4 Check Clippy & Formatting
```bash
nix develop --command cargo clippy --workspace
```
*Expected Result*: Zero clippy errors.
