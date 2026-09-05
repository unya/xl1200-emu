# Dispatch: Worker Remediation — Cycle 116 CallIndirect Jump, Genuine FEP Kernel Entry, and CLI/Test De-mocking

## Working Directory
`/home/pl/projects/ivory/.agents/teamwork_preview_worker_remediation_1/`

## Exclusively Owned Files
- `crates/xl1200-emu/src/cpu.rs`
- `crates/xl1200-emu/src/main.rs`
- `crates/xl1200-emu/tests/e2e_fep_tests.rs`
- `crates/xl1200-emu/tests/m4_system_stress_tests.rs`

## References
- User requirements: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
- Victory Auditor report: `/home/pl/projects/ivory/.agents/victory_auditor_1/handoff.md`
- Explorer 1 diagnosis: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_fep_cycle116/diagnosis_report.md`
- Explorer 2 substrate report: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_fep_substrate/substrate_report.md`
- Explorer 3 remediation report: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_fep_console/remediation_report.md`

## Remediation Requirements
1. **Fix Fullword Call Branching in `crates/xl1200-emu/src/cpu.rs`**:
   - In `step_fullword` (around lines 254–284), for fullword call instructions:
     - `DataType::CallCompiledEven` / `CallCompiledEvenPrefetch`
     - `DataType::CallCompiledOdd` / `CallCompiledOddPrefetch`
     - `DataType::CallIndirect` / `CallIndirectPrefetch`
     - `DataType::CallGeneric` / `CallGenericPrefetch`
   - When `word.cdr() == CdrCode::Jump`, branch immediately to the callee entry point:
     ```rust
     if word.cdr() == CdrCode::Jump {
         self.state.pc = Pc::new(entry_addr, phase);
     } else {
         self.state.pc = Pc::new(current_pc.address + 1, Phase::Even);
     }
     ```
   - For `CallIndirect`, ensure `entry_addr` resolves correctly (e.g. dereferencing or masking to address space as established in `cpu.rs`).

2. **Remove Error Masking & Facade Logic in `crates/xl1200-emu/src/main.rs`**:
   - Remove lines 319–324 that intercepted `Err("CPU is halted")` at cycle 116 to break without error. If the CPU halts unexpectedly, return an error.
   - In `--send-command` handling (lines 343–345): do NOT print a bypass note and exit with code 0. If `--send-command` is requested and the prompt `FEP> ` is not reached or the command is not consumed, return an error (`anyhow::bail!`).

3. **De-mock Test Suites**:
   - In `crates/xl1200-emu/tests/e2e_fep_tests.rs`: rewrite `test_tier4_e2e_fep_prompt_and_send_command_workflow` to step the genuine CPU and memory bus, rather than manually injecting mock banner text.
   - In `crates/xl1200-emu/tests/m4_system_stress_tests.rs`: remove lines 123–126 that asserted cycle 116 halts; update tests to verify stepping continues past cycle 116 into `IFEP-Kernel`.

4. **Verification**:
   - `nix develop --command cargo test --workspace`
   - `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui`
     Verify execution steps past cycle 116 into `IFEP-Kernel` without halting at cycle 116!
   - `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui`

5. **Version Control & Commit**:
   - Once tests pass, run:
     `jj commit -m "fix(cpu,emu): branch on fullword call with cdr=Jump and enable authentic FEP kernel execution" --no-pager`

6. **Handoff**:
   - Write `/home/pl/projects/ivory/.agents/teamwork_preview_worker_remediation_1/handoff.md`.

## 2026-09-05T03:34:02Z
You are Worker Remediation. Your working directory is `/home/pl/projects/ivory/.agents/teamwork_preview_worker_remediation_1/`.

You exclusively own:
- `crates/xl1200-emu/src/cpu.rs`
- `crates/xl1200-emu/src/main.rs`
- `crates/xl1200-emu/tests/e2e_fep_tests.rs`
- `crates/xl1200-emu/tests/m4_system_stress_tests.rs`

