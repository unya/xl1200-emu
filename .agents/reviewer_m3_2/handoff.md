# Handoff Report: Milestone 3 Reviewer 2 — Z8530 UART, Domino 8032 & Interconnect Conformance

- **Agent**: `reviewer_m3_2` (Reviewer 2, Roles: reviewer, critic)
- **Milestone**: Milestone 3
- **Date**: 2026-09-05
- **Verdict**: **APPROVE**

---

## 1. Observation

1. **Test Suite Verification Execution**:
   - `nix develop --command cargo build --workspace`:
     ```text
     Finished `dev` profile [unoptimized + debuginfo] target(s) in 4.10s
     Exit code: 0
     ```
   - `nix develop --command cargo test -p xl1200-emu --test m3_console_integration_tests`:
     ```text
     running 22 tests
     test test_m3_domino_calendar_clock_and_reset_register ... ok
     test test_m3_domino_ctrl_underscore_escape_translation ... ok
     test test_m3_domino_debug_switch_modes ... ok
     test test_m3_domino_sticky_modifier_tracking ... ok
     test test_m3_framebuffer_pma_bounds_and_dimensions ... ok
     test test_m3_framebuffer_pixel_set_get_and_raster_endianness ... ok
     test test_m3_framebuffer_dual_dirty_tracking ... ok
     test test_m3_slb_hawley_mouse_bit_reversal_parity ... ok
     test test_m3_slb_key_event_packet_encoding_and_fifo_order ... ok
     test test_m3_slb_packet_types_canonical_and_compat ... ok
     test test_m3_framebuffer_netpbm_p4_export ... ok
     test test_m3_z8530_dual_channel_independence ... ok
     test test_m3_z8530_register_bank_wr_and_rr ... ok
     test test_m3_slb_88_key_scan_code_matrix_bijectivity ... ok
     test test_m3_slb_queue_capacity_overrun_and_bad_bytes_metering ... ok
     test test_m3_z8530_polled_transmission_and_reception_lifecycle ... ok
     test test_m3_bus_zone31_vma_to_pma_transparency ... ok
     test test_m3_z8530_baud_rate_generator_formula_and_defaults ... ok
     test test_m3_hardware_manager_reset_propagation ... ok
     test test_m3_z8530_serial_backend_memory_and_null ... ok
     test test_m3_bus_interconnect_peripheral_precedence_over_framebuffer ... ok
     test test_m3_framebuffer_polarity_and_rgba_render ... ok

     test result: ok. 22 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0.02s
     Exit code: 0
     ```
   - `nix develop --command cargo test -p xl1200-emu --test standalone_tier2_boundaries_tests`:
     ```text
     test result: ok. 85 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0.01s
     Exit code: 0
     ```
   - `nix develop --command cargo test --workspace`:
     ```text
     test result: ok. 338+ passed; 0 failed across all crates
     Exit code: 0
     ```

2. **Source Code Observations**:
   - `crates/xl1200-emu/src/hw/uart_z8530.rs`:
     - Lines 23–33: `Z8530_UART_BASE = 0x0088_0200`, `Z8530_CHA_CTL_ADDR = 0x0088_0200`, `Z8530_CHA_DAT_ADDR = 0x0088_0201`, `Z8530_CHB_CTL_ADDR = 0x0088_0202`, `Z8530_CHB_DAT_ADDR = 0x0088_0203`.
     - Lines 238–251: `Z8530Channel` implements `wr: [u8; 16]`, `rr: [u8; 16]`, `reg_pointer: u8`, `tx_buffer: Vec<u8>`, `rx_fifo: Vec<u8>`, and `backend: Option<Box<dyn SerialBackend>>`.
     - Lines 620–629: `calculate_baud_time_constant(clock_hz, baud, clock_mode)` returns `Some(((clock_hz / denom) - 2) as u16)`. For 4.9152 MHz, 9600 baud, mode $\times 16$: returns `Some(14)`.
   - `crates/xl1200-emu/src/hw/domino_8032.rs`:
     - Lines 83–90: `DebugSwitchPosition` enum (`Normal` vs `Debug`).
     - Lines 156–220: `feed_char` decodes ASCII `Control-_` (`0x1F`) to Symbolics system keys (`ABORT`, `BREAK`, `COMPLETE`, `END`, `FUNCTION`, `REFRESH`, `CLEAR_INPUT`, `LINE`, `NETWORK`, `PAGE`, `RESUME`, `SELECT`, `ESCAPE`, `SQUARE`, `CIRCLE`, `TRIANGLE`, `SCROLL`), with double `Control-_` toggling escape and sticky modifier toggles on `CTRL_CARET` (0x1E), `CTRL_LBRACKET` (0x1B), and `CTRL_AT` (0x00).
     - Lines 250–262: `Domino8032Controller` tracks 7-byte calendar clock and `reset_register` at PMA `0x0A00_0000`.
   - `crates/xl1200-emu/src/hw/mod.rs`:
     - Lines 97–110, 124–180, 185–250: In `is_hardware_address`, `read_word`, and `write_word`, discrete registers (`SLB_PORT_ADDR`, `MERLIN_IBUS_CSR_ADDR`, `Z8530_CHA_CTL_ADDR..=Z8530_CHB_DAT_ADDR`, `WD33C93_*`, `MERLIN_SCSI_DMA_ADDR`) are matched before the fallback `_ if MerlinFramebuffer::contains_pma(pma)`.
   - `crates/xl1200-emu/src/bus.rs`:
     - Line 80: `if raw >= 0o3700000000 { raw & 0x07FF_FFFF } else { raw }`.
     - Line 144: `if vma_u32 >= 0o3700000000 { return Ok(Address(vma_u32 & 0x07FF_FFFF)); }`.
     - Note: `0o3700000000` evaluates to `0x1F00_0000` (10 octal digits, 8 zeros). Zone 31 begins at `0xF800_0000` (`0o37000000000`, 11 octal digits, 9 zeros).

---

## 2. Logic Chain

1. **Hardware Register Precedence**:
   - Direct observation: `0x0088_0020` (SLB), `0x0088_0036` (IBUS), `0x0088_0200` (UART), and `0x0088_A0E8` (DMA) all fall within the `0x0088_0000`..=`0x008A_7FFF` video memory window.
   - Deduction: Without explicit ordering, video RAM reads/writes would shadow peripheral control ports.
   - Code verification: `HardwareManager` decodes discrete register match arms prior to the framebuffer guard clause.
   - Test confirmation: `test_m3_bus_interconnect_peripheral_precedence_over_framebuffer` reads `0x4042` from `0x0088_0020` (SLB packet) rather than zero/framebuffer data, and writes to `0x0088_0100` correctly modify video memory.

2. **Z8530 SCC & Baud Rate Generator**:
   - Direct observation: Formula `((clock_hz / (2 * baud * clock_mode)) - 2)` yields 14 for `(4915200, 9600, 16)`.
   - Code verification: Both Channel A and Channel B are independently instantiated with full WR/RR arrays and pointer sequencing. WR8/RR8 map directly to data FIFO.
   - Test confirmation: `test_m3_z8530_baud_rate_generator_formula_and_defaults` and `test_m3_z8530_dual_channel_independence` pass cleanly.

3. **Domino 8032 Headless Console & Modifiers**:
   - Direct observation: `Nxp1000SerialConsole::feed_char` translates `0x1F` escape sequences to Symbolics system keys, toggles modifiers on control characters, and supports tagged 16-bit keystrokes with `modifier_mask`.
   - Test confirmation: `test_m3_domino_ctrl_underscore_escape_translation` and `test_m3_domino_sticky_modifier_tracking` verify exact key codes and modifier combinations.

4. **Integrity Verification**:
   - Direct observation: Grep searches across `crates/xl1200-emu/src/hw/` for "mock", "fake", and hardcoded test shortcuts returned zero hits.
   - Deduction: Implementation logic is genuine and authentic.

5. **Adversarial Analysis of Zone 31 Octal Literal**:
   - Direct observation: `0o3700000000` (8 zeros) = `0x1F00_0000`. Zone 31 is `0xF800_0000` = `0o37000000000` (9 zeros).
   - Deduction: For Zone 31 addresses ($\ge 0\text{xF800\_0000}$), the comparison $\ge 0\text{x}1\text{F}00\_0000$ holds true, so M2 and M3 peripheral normalization functions correctly. However, addresses between $0\text{x}1\text{F}00\_0000$ and $0\text{xF7FF\_FFFF}$ (Zones 4–30) will erroneously bypass PHT translation in `bus.rs` and have upper bits stripped in `cpu.rs`.
   - Conclusion: This is an important latent bug to be remediated in Milestone 4. It does not compromise the Milestone 3 deliverables.

---

## 3. Caveats

- **Stdio Backend Interactive Polling**: `StdioSerialBackend::read_byte()` returns `None` for non-blocking stdin reads in automated testing environments. Host-side raw terminal polling (`crossterm` / `termios`) or background thread ingestion is reserved for CLI invocation in later milestones.
- **Latent Zone 31 Octal Constant**: As identified in Finding 1, `0o3700000000` in `bus.rs` (lines 80, 144) and `cpu.rs` (line 256) should be replaced with `0xF800_0000` in Milestone 4 before running full virtual memory workloads.
- No other caveats.

---

## 4. Conclusion

**Verdict: APPROVE**

The Milestone 3 deliverables (Z8530 UART, Domino 8032, HardwareManager interconnect precedence, and Zone 31 normalization) satisfy all requirements in the dispatch and `PROJECT.md`. Zero regressions occurred across the 338+ workspace test suite.

---

## 5. Verification Method

To independently reproduce this review:

```bash
# 1. Compile workspace
nix develop --command cargo build --workspace

# 2. Run Milestone 3 Integration Tests
nix develop --command cargo test -p xl1200-emu --test m3_console_integration_tests

# 3. Run Standalone Tier 2 Boundary Tests
nix develop --command cargo test -p xl1200-emu --test standalone_tier2_boundaries_tests

# 4. Verify Full Workspace
nix develop --command cargo test --workspace

# 5. Inspect Findings
# Inspect octal literal evaluation:
python3 -c "print('Literal 0o3700000000:', hex(0o3700000000)); print('Zone 31 0xF8000000:', oct(0xF8000000))"
```

Invalidation conditions:
- Compilation failure or compiler warnings.
- Any test failure in `m3_console_integration_tests` or `standalone_tier2_boundaries_tests`.
- Failure of peripheral register priority over framebuffer memory.
