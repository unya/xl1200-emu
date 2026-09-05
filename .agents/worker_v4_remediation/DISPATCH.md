## 2026-09-05T23:32:53Z

You are the Victory Audit Remediation Worker for the Symbolics Ivory XL1200 project.
Your assigned working directory is: `/home/pl/projects/ivory/.agents/worker_v4_remediation/`.
Your parent conversation ID is: `ce1dbf96-c38f-492e-ac31-e7ef06be792d`.

Read:
- `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (MANDATORY: read section ## Follow-up — 2026-09-05T19:59:42Z)
- `/home/pl/projects/ivory/PROJECT.md`
- `/home/pl/projects/ivory/AGENTS.md` (Section 6: Strict anti-cheating, no synthetic guest code, jj --no-pager)
- Sentinel Notice in `/home/pl/projects/ivory/.agents/orchestrator_3_gen2/DISPATCH.md` (under section ## 2026-09-05T23:17:31Z)
- Victory Auditor Report: `/home/pl/projects/ivory/.agents/victory_auditor_4/report.md`
- Explorer Reports & Blueprints:
  - `/home/pl/projects/ivory/.agents/explorer_v4_1/report.md` & `handoff.md` (Cycle 22 CallIndirect & MonitorForward)
  - `/home/pl/projects/ivory/.agents/explorer_v4_2/report.md` & `handoff.md` (50k cycles, diagnostic probe calling convention, 0x8400xxxx peripheral PMA mapping)
  - `/home/pl/projects/ivory/.agents/explorer_v4_3/report.md` & `handoff.md` (Continuous 50k cycle test specification, Scenario 10 rewrite, CLI telemetry)

Objectives:
1. In `crates/xl1200-emu/src/bus.rs`:
   - Update `normalize_pma` to map `0x8400xxxx` motherboard peripheral addresses used by the diagnostic ROM to `0x0088xxxx`:
     ```rust
     if raw >= Address::ZONE31_VMA_BASE {
         raw & 0x07FF_FFFF
     } else if (raw & 0xFFFF_0000) == 0x8400_0000 {
         0x0088_0000 | (raw & 0xFFFF)
     } else {
         raw
     }
     ```
   - Verify `HardwareManager::is_hardware_address` covers the peripheral register addresses.

2. In `crates/xl1200-emu/src/cpu.rs`:
   - Support `DataType::MonitorForward` in forwarding pointer resolution.
   - Implement the FEP Boot ROM diagnostic probe dispatch in `CallIndirect` / `IndirectPrefetch`:
     When a call targets a diagnostic vector entry (e.g. Word 3 `0x00f80003` / `0o0777400003`, or vectors `0x00f86003`, `0x00f86103`, `0x00f86203`, `0x00f86303` with non-executable tag or `MonitorForward`):
     - Read the inline parameter word at `current_pc.address + 1`.
     - Normalize the PMA (e.g. `0x84000400` -> `0x00880400`).
     - Execute the probe read via `bus.read_word(pma)`.
     - Push the probe result to stack TOS (`Word::new(CdrCode::Next, DataType::Fixnum, val)`).
     - Advance `current_pc.address` past the inline parameter word(s) (e.g. `+ 2` words) in `Phase::Even`.
   - Ensure the CPU steps continuously past Cycle 22 through the hardware self-tests, Z8530 UART transmission, Framebuffer VRAM clearing, and SCSI probing for >= 50,000 cycles without halts.

3. In `crates/xl1200-emu/src/main.rs`:
   - Implement cycle progress reporting every 10,000 cycles during standalone execution.
   - Print SCSI command/DMA transfer statistics upon exit.
   - Drain and print serial UART Channel A transmitted bytes upon exit.

4. In test suites:
   - `crates/xl1200-emu/tests/m4_challenger2_stress_tests.rs`:
     Replace the 2,500-reboot loop test `test_c2_authentic_rom_stepping_50000_cycles_reset_loop_stress` (and any other 21-cycle loop tests) with a genuine continuous stepping test: `test_c2_authentic_rom_continuous_50000_cycles_stepping`, executing 50,000 continuous cycles from reset vector `0o777400100` without resetting or reloading the ROM.
   - `crates/xl1200-emu/tests/m4_boot_integration_tests.rs`:
     Update tests to assert continuous execution for >= 50,000 cycles with active peripheral probing and console activity.
   - `crates/xl1200-emu/tests/standalone_tier4_scenarios_tests.rs`:
     Rewrite Scenario 10 to execute the CPU continuously, driving the hardware pipeline genuinely.

5. Verify:
   - `nix develop --command cargo build --workspace`
   - `nix develop --command cargo test --test m4_boot_integration_tests`
   - `nix develop --command cargo test --test m4_challenger2_stress_tests`
   - `nix develop --command cargo test --test standalone_tier4_scenarios_tests`
   - `nix develop --command cargo test --test anti_cheating_audit_tests`
   - `nix develop --command cargo test --workspace`
   - Run the mandated CLI command:
     `nix develop --command cargo run --bin xl1200-emu -- --machine xl1200 --disk /tmp/test_disk.img --rom ivory-fep-roms/fep330/rom.dump --max-cycles 50000 --no-gui`
   - `nix develop --command cargo clippy --workspace`

6. Commit & Report:
   - Commit via `jj commit -m "fix(cpu): implement diagnostic probe dispatch and continuous 50k boot execution" --no-pager`.
   - Deliver report to `/home/pl/projects/ivory/.agents/worker_v4_remediation/report.md` and handoff to `/home/pl/projects/ivory/.agents/worker_v4_remediation/handoff.md`. Notify parent via `send_message`.
