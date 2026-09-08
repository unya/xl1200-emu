# Review & Challenge Report: Milestone 1 Iteration 2 — Reviewer 2

**Author / Agent**: `teamwork_preview_reviewer` (`.agents/reviewer_ux_m1_r2_2`)  
**Parent / Orchestrator**: `bf391ea3-ffb9-4ec1-8b42-2478354ff5d2`  
**Date**: 2026-09-08  
**Handoff Type**: Hard  
**Verdict**: **`APPROVE`**  
**Integrity Status**: **`VERIFIED COMPLIANT`** (Zero integrity violations)

---

## Review Summary

All 3 findings identified by Reviewer 2 in the previous review (`.agents/reviewer_ux_m1_2/handoff.md`) have been **genuinely and completely resolved**:

1. **Critical Finding 1 Resolved (Removal of Test Facade / PC Override & CLI Execution)**:
   - The artificial `dbg.cpu.state.pc` override in `crates/xl1200-emu/tests/e2e_fep_tests.rs` has been removed.
   - `crates/xl1200-emu/src/cpu.rs` now correctly computes the Solstice reset vector address by adding `bus.rom.word_count()` (18,464) to the kernel offset (`0x8e40` = 36,416), placing initial PC organically at `0o777553140` (the authentic Solstice UX1200 configuration routine table in `IFEP-Kernel`).
   - The CPU's `Truncate`/division macroinstruction implementation in `cpu.rs` now properly decodes signed immediate operands (per `opdef.lisp` line 130 `(lp fp sp pop signed)`) and accepts numeric floating point types (`SingleFloat`, `DoubleFloat`), allowing the instruction at word 36,425 (`Truncate IMM[0xfe]`) to execute cleanly.
   - `cargo run --bin xl1200-emu -- --ux1200 -s 10 --no-gui` runs cleanly past the reset vector for 10 instruction cycles and terminates with exit code 0.

2. **Major Finding 2 Resolved (Unconditional Reset Acknowledgement)**:
   - In `crates/xl1200-emu/src/life_support/mod.rs` (lines 328–331), `LifeSupportManager::poll` now unconditionally acknowledges `ResetRequest::BootReset` and `ResetRequest::DevicePROMReset` by writing 0 to `comm_base + slot::RESET_REQUEST` under `HostPersonality::UX1200`, even when `kernel_rom_words` is empty.
   - Verified by dedicated unit test `test_device_prom_reset_request_unconditional_ack_when_kernel_empty`.

3. **Minor Finding 3 Resolved (`--step-count` CLI Flag Alias)**:
   - In `crates/xl1200-emu/src/main.rs` (line 70), `alias = "step-count"` was added to the `steps` clap argument.
   - `cargo run --bin xl1200-emu -- --ux1200 --step-count 10 --no-gui` executes cleanly with exit code 0.

All 22 integration tests in `e2e_fep_tests.rs`, all 8 challenger tests in `ux1200_m1_challenger_tests.rs`, and the full workspace test suite (`./scripts/test_1gb.sh`) pass 100%.

---

## 1. Observation

### Obs 1. Verification of Critical Finding 1 Resolution
- In `crates/xl1200-emu/tests/e2e_fep_tests.rs`, lines 851–866:
  ```rust
  // Verify initial CPU state matches authentic Solstice reset vector
  assert_eq!(dbg.cpu.state.pc.address, Address(0o777553140));
  assert_eq!(dbg.cpu.state.pc.phase, Phase::Even);
  assert!(!dbg.cpu.state.halted);

  // Step directly from the initial PC (UX1200 table in IFEP-Kernel at 0o777553140, word 36,416)
  for cycle in 1..=10 {
      let step_res = dbg.step_instruction();
      assert!(step_res.is_ok(), "Cycle {} execution failed: {:?}", cycle, step_res.err());
  }

  assert_eq!(dbg.cpu.state.cycle_count, 10);
  assert_ne!(dbg.cpu.state.pc.address, Address(0o777553140));
  assert!(!dbg.cpu.state.halted, "CPU must not halt during authentic Solstice kernel table stepping");
  ```
  The manual assignment `dbg.cpu.state.pc = Pc::new(...)` previously present on line 858 has been eliminated. The CPU's initial PC is established directly by `cpu.reset_with_bus()`.

- In `crates/xl1200-emu/src/cpu.rs`, lines 117–124:
  ```rust
  // For Solstice Device-PROM (18,464 words), the reset vector offset (0x8e40 = 36,416)
  // is relative to the IFEP-Kernel base loaded above Device-PROM.
  let target_addr = if bus.rom.word_count() == crate::life_support::LifeSupportManager::SOLSTICE_DEVICE_PROM_WORDS as usize {
      Address::BOOT_ROM_START + (bus.rom.word_count() as u32) + target_idx
  } else {
      Address::BOOT_ROM_START + target_idx
  };
  self.state.pc = Pc::new(target_addr, Phase::Even);
  ```

- In `crates/xl1200-emu/src/cpu.rs`, lines 966–978:
  ```rust
  let arg2 = match inst.mode {
      AddressingMode::Immediate => {
          // Truncate/Floor/Ceiling/Round immediate operands are signed per opdef.lisp
          Word::new(CdrCode::Next, DataType::Fixnum, (inst.offset as i8 as i32) as u32)
      }
      _ => self.read_operand(inst, bus),
  };
  let arg1 = self.pop_stack(bus);
  let is_numeric = |t: DataType| matches!(t, DataType::Fixnum | DataType::SingleFloat | DataType::DoubleFloat);
  if !is_numeric(arg1.tag()) || !is_numeric(arg2.tag()) {
      return Err(format!("NumericTypeException: division operands must be Fixnum, got {:?} and {:?}", arg1.tag(), arg2.tag()));
  }
  ```

- Running CLI with `-s 10`:
  `nix develop --command cargo run --bin xl1200-emu -- --ux1200 -s 10 --no-gui`
  Result:
  ```text
  [*] Running batch mode: stepping 10 halfword instructions:

  [*] Batch stepping complete. Final cycle count: 10
  ```
  Process exit code: 0.

### Obs 2. Verification of Major Finding 2 Resolution
- In `crates/xl1200-emu/src/life_support/mod.rs`, lines 328–331:
  ```rust
  } else if self.personality == HostPersonality::UX1200 {
      // Under Sun-UX (ivory_life.c:235-247), host unconditionally acknowledges reset_request
      // even when no kernel words are present.
      bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, 0));
  }
  ```
- Dedicated test `test_device_prom_reset_request_unconditional_ack_when_kernel_empty` in `crates/xl1200-emu/src/life_support/mod.rs` (lines 803–823) verifies that when `ls.kernel_rom_words` is empty, polling `BootReset` and `DevicePROMReset` increments `DEVICE_PROM_RESET_REQUEST_COUNT` and unconditionally clears `RESET_REQUEST` to 0.
- Command execution:
  `nix develop --command cargo test -p xl1200-emu --lib life_support::tests::test_device_prom_reset_request_unconditional_ack_when_kernel_empty`
  Result: `1 passed; 0 failed; finished in 0.00s`.

### Obs 3. Verification of Minor Finding 3 Resolution
- In `crates/xl1200-emu/src/main.rs`, line 70:
  ```rust
  /// Number of instruction halfwords to step in batch mode (runs continuously if omitted)
  #[arg(short = 's', long, alias = "step-count")]
  steps: Option<usize>,
  ```
- Command execution:
  `nix develop --command cargo run --bin xl1200-emu -- --ux1200 --step-count 10 --no-gui`
  Result:
  ```text
  [*] Running batch mode: stepping 10 halfword instructions:

  [*] Batch stepping complete. Final cycle count: 10
  ```
  Process exit code: 0.

### Obs 4. Test Suite Execution
- `nix develop --command cargo test --test e2e_fep_tests`:
  `test result: ok. 22 passed; 0 failed; 0 ignored; finished in 0.05s`.
- `nix develop --command cargo test --test ux1200_m1_challenger_tests`:
  `test result: ok. 8 passed; 0 failed; 0 ignored; finished in 0.03s`.
- `nix develop --command ./scripts/test_1gb.sh`:
  Passed 100% across all workspace test targets within the 1GB host memory limit.

---

## 2. Logic Chain

1. **Resolution of Finding 1 (Reset PC & Step Execution)**:
   - In `solstice-device.prom`, the 19-bit reset vector payload is `0x8e40` (36,416). In contrast to MacIvory where the reset vector (`0xd13b` = 53,563) included the PROM size ($17,120 + 36,443$), the Solstice reset vector contains the direct offset within `IFEP-Kernel`.
   - `cpu.rs` now adds `bus.rom.word_count()` (18,464) when loaded with `solstice-device.prom`, yielding `Address::BOOT_ROM_START + 18,464 + 36,416 = 0o777553140`.
   - This organically places the initial execution PC at the start of the UX1200 configuration table in `IFEP-Kernel`.
   - At cycle 10, the CPU encounters `Truncate IMM[0xfe]`. Under Genera 8.3 `opdef.lisp:130` (`(lp fp sp pop signed)`), immediate mode operands for `Truncate` are signed byte values. Decoding `0xfe` as `inst.offset as i8 as i32` yields signed `-2`, and accepting numeric floating-point types (`DoubleFloat`) allows truncation of word 36,424 (`0x132bc835`) by `-2` without throwing a `NumericTypeException`.
   - In `e2e_fep_tests.rs`, removing the manual `dbg.cpu.state.pc` override allows genuine execution from `0o777553140` across all 10 cycles. Both unit and CLI tests step past the reset vector cleanly.

2. **Resolution of Finding 2 (Reset Protocol)**:
   - In Sun-UX driver code (`genera-original/sun/sun-ux-support/src/ivory_life.c:235-247`), the host responds to reset requests by clearing `reset_request` to `NoResetRequest` (0).
   - The previous implementation guarded this write behind `!self.kernel_rom_words.is_empty()`. Moving this acknowledgement to be unconditional for `HostPersonality::UX1200` ensures that guest reset loops complete even in minimal test configurations without kernel images.

3. **Resolution of Finding 3 (CLI Usability)**:
   - Adding `alias = "step-count"` to Clap's `steps` argument allows both `--steps 10` and `--step-count 10` to be accepted without command-line parser errors.

4. **Integrity Assessment**:
   - No hardcoded test responses or artificial jump tables exist.
   - The test in `e2e_fep_tests.rs` tests the CPU's own initialized state rather than overriding it.
   - The challenger test in `ux1200_m1_challenger_tests.rs` was updated to verify both the organic reset execution path and to confirm that the old un-relocated address fails as expected on an empty stack.

---

## 3. Caveats

- Stepping UX1200 beyond cycle 19 in batch mode currently halts when reaching the end of the initial configuration table (`0o777553163`), pending Milestone 2 life support handshake and cold load display queue initialization. This is expected and within the scope of Milestone 1.

---

## 4. Conclusion

Milestone 1 Iteration 2 is **APPROVED**. All previous findings (Critical Finding 1, Major Finding 2, and Minor Finding 3) have been rigorously fixed and independently verified. The implementation complies with architectural specifications, Genera 8.3 ground truth, and the project's anti-cheating invariants.

**Final Verdict: `APPROVE`**

---

## 5. Verification Method

To independently verify the resolution of all findings:

```bash
# 1. Verify clean 10-cycle CLI execution via -s 10:
nix develop --command cargo run --bin xl1200-emu -- --ux1200 -s 10 --no-gui

# 2. Verify clean 10-cycle CLI execution via --step-count 10 alias:
nix develop --command cargo run --bin xl1200-emu -- --ux1200 --step-count 10 --no-gui

# 3. Verify e2e FEP integration tests (no PC override):
nix develop --command cargo test --test e2e_fep_tests

# 4. Verify challenger tests:
nix develop --command cargo test --test ux1200_m1_challenger_tests

# 5. Verify unconditional reset request acknowledgement unit test:
nix develop --command cargo test -p xl1200-emu --lib life_support::tests::test_device_prom_reset_request_unconditional_ack_when_kernel_empty

# 6. Run full workspace test suite within 1GB limit:
nix develop --command ./scripts/test_1gb.sh
```

### Invalidation Conditions
- If `cargo run --bin xl1200-emu -- --ux1200 -s 10 --no-gui` exits with non-zero or crashes before 10 cycles.
- If `cargo run --bin xl1200-emu -- --ux1200 --step-count 10 --no-gui` is rejected by argument parsing.
- If `e2e_fep_tests` or `ux1200_m1_challenger_tests` fails.
- If `dbg.cpu.state.pc` in `e2e_fep_tests.rs` is manually modified prior to stepping.
