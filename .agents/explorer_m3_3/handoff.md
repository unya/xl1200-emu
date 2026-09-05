# Handoff Report: Milestone 3 Explorer 3 — Z8530 SCC UART & Domino 8032 Headless Console

**Target Subsystems**:
- `crates/xl1200-emu/src/hw/uart_z8530.rs`
- `crates/xl1200-emu/src/hw/domino_8032.rs`
**Working Directory**: `/home/pl/projects/ivory/.agents/explorer_m3_3/`  
**Date**: September 5, 2026  

---

## 1. Observation

1. **Motherboard Register Base PMA**:
   - `crates/xl1200-emu/tests/standalone_harness/mod.rs` line 922 establishes:
     `pub const Z8530_UART_BASE: u32 = 0x00880200;`
   - `survey_rom_explorer/report.md` line 113 verifies from authentic ROM disassembly:
     `0x00880200 | 0o0042001000 | MERLIN_UART_CSR | R/W | Merlin Keyboard / Console UART Register`
   - `ivory-fep-roms/fep330/115988-E.HEX` lines 591, 631, 799 contain packed word references `00 00 88 02` (`0x00880200`).
2. **Baud Rate Calculation**:
   - `crates/xl1200-emu/tests/standalone_harness/mod.rs` lines 995–1004:
     ```rust
     pub fn calculate_baud_time_constant(clock_hz: u32, baud: u32, clock_mode: u32) -> Option<u16> {
         if baud == 0 || clock_mode == 0 { return None; }
         let denom = 2 * baud * clock_mode;
         if clock_hz < denom * 2 { return None; }
         Some(((clock_hz / denom) - 2) as u16)
     }
     ```
   - `crates/xl1200-emu/tests/standalone_tier1_tests.rs` line 645 verifies that for `clock_hz = 4_915_200`, `baud = 9600`, and `clock_mode = 16`, `tc == Some(14)`.
3. **NXP1000 Headless Architecture & Debug Switch**:
   - `og2/combined-release/sys.sct/embedding/keyboards/keyboards.lisp.~95~` line 180 documents:
     `(sys:system-case ((Embedded Domino) t))` with comment `";Domino's can't have Symbolics keyboards."`
   - `survey_console_explorer/report.md` §6.2 documents the chassis 2-position toggle:
     `Normal` (auto-reboot on crash/condition) vs `Debug` (interactive serial FEP prompt `FEP> `).
4. **ASCII `Ctrl-_` Symbolics Escape Sequence Mapping**:
   - `survey_console_explorer/report.md` §6.3 documents prefix `Control-_` (`0x1F`) translating ASCII keys:
     `A` -> `ABORT` (`0x05`), `B` -> `BREAK` (`0x06`), `C` -> `COMPLETE` (`0x27`), `E` -> `END` (`0x0F`), `F` -> `FUNCTION` (`0x03`), `H` -> `HELP` (`0x3F`), `I` -> `CLEAR-INPUT` (`0x08`), `L` -> `LINE` (`0x2F`), `N` -> `NETWORK` (`0x02`), `P` -> `PAGE` (`0x37`), `R` -> `REFRESH` (`0x04`), `S` -> `SELECT` (`0x01`), `U` -> `RESUME` (`0x07`), `X` -> `ESCAPE` (`0x50`), `1` -> `SQUARE` (`0x52`), `2` -> `CIRCLE` (`0x53`), `3` -> `TRIANGLE` (`0x54`), `0` -> `NULL` (`0x00`), `Space` -> `SCROLL` (`0x06`).
   - `crates/xl1200-emu/tests/standalone_tier1_tests.rs` lines 662–691 verify `feed_char` behavior for `CTRL_UNDERSCORE`, `ABORT`, `BREAK`, and normal passthrough.
5. **Existing Standalone Hardware Test Suite Status**:
   - `cargo test --workspace` passed 100% across all 115 tests in `standalone_tier1_tests.rs` (85 tests), `standalone_tier3_combinations_tests.rs` (20 tests), and `standalone_tier4_scenarios_tests.rs` (10 tests).

---

## 2. Logic Chain

1. **Address Space Routing (Observation 1)**:  
   Because the Merlin motherboard places the UART at `0x00880200` and `HardwareManager` dispatches physical addresses in Zone 31, assigning `Z8530_CHA_CTL_ADDR = 0x00880200`, `Z8530_CHA_DAT_ADDR = 0x00880201`, `Z8530_CHB_CTL_ADDR = 0x00880202`, and `Z8530_CHB_DAT_ADDR = 0x00880203` provides clean, non-conflicting channel mapping for both the console (Channel A) and bulkhead serial port (Channel B).
2. **Clock & Baud Rate Parity (Observation 2)**:  
   The mathematical calculation $(4,915,200 / (2 \times 16 \times 9600)) - 2 = 16 - 2 = 14$ confirms that `WR12 = 0x0E` and `WR13 = 0x00` yield exactly 9600 Baud with 0.00% error. Preserving this formula guarantees that the guest firmware's baud configuration loop executes identically to physical hardware.
3. **Dual Headless Server Protocol (Observations 3, 4)**:  
   Because the NXP1000 lacks physical video hardware and keyboard matrix ports, the FEP and Genera communicate exclusively over the serial channel. The front-panel Debug Switch determines whether the system auto-reboots (`Normal`) or attaches the interactive command loop to the serial stream (`Debug`). Implementing `Nxp1000SerialConsole` with `Control-_` (`0x1F`) escape sequence state decoding and sticky modifier bit generation allows headless administration from standard VT100 / Unix shell terminals without loss of Symbolics key capabilities.
4. **Implementation Synthesis & Test Isolation (Observations 1–5)**:  
   By designing `uart_z8530.rs` with the `SerialBackend` trait (`MemorySerialBackend`, `StdioSerialBackend`, `NullSerialBackend`) and preserving direct field compatibility (`wr`, `rr`, `tx_buffer`, `rx_fifo`, `reg_pointer`, `debug_switch`, `feed_char`), the implementation satisfies both production CLI demands and standalone unit test harnesses without regressions.

---

## 3. Caveats

- **Synchronous Line Board (SLB) Demuxing**: While `uart_z8530.rs` and `domino_8032.rs` provide direct RS-232 serial I/O, physical Merlin workstations multiplex some serial traffic through the SLB 16-bit packet queue (`%TYPE-SERIAL-IN`, `%TYPE-SERIAL-WINDOW`). That path is handled by `console_slb.rs` (assigned to Explorer 2) and does not conflict with the standalone UART implementation.
- **Microcontroller Internal ROM**: Emulation models the architectural register interfaces and clock behaviors of the Intel 8032 rather than cycle-stepping internal 8051 microcode instructions, which is neither necessary nor expected by Genera.
- **Hardware RTS/CTS Flow Control**: Flow control lines are currently asserted high (`CTS = 1`, `DCD = 1`) by default, consistent with polled FEP boot firmware. Full hardware flow control handshaking with host operating system termios can be added in subsequent milestones if needed.

---

## 4. Conclusion

The architectural investigation and design for Milestone 3 serial communications is complete.
Two production Rust modules and one integration patch have been created in the explorer workspace:
1. `.agents/explorer_m3_3/proposed_uart_z8530.rs`: Fully compilable, dual-channel Zilog Z8530 SCC emulator with WR0–WR15, RR0–RR15, baud rate generator (TC=14), polled non-blocking lifecycle, and pluggable `SerialBackend` trait.
2. `.agents/explorer_m3_3/proposed_domino_8032.rs`: Fully compilable Intel 8032 microcontroller model with 2-position Debug Switch, ASCII `Control-_` Symbolics escape translation state machine, sticky modifier tracking, and real-time calendar clock.
3. `.agents/explorer_m3_3/proposed_hw_integration.patch`: Unified diff integrating both modules into `HardwareManager` and bus routing.
4. `.agents/explorer_m3_3/report.md`: Complete authoritative architectural report.

These files are ready for immediate deployment by the Milestone 3 implementation worker.

---

## 5. Verification Method

To independently verify the proposed design:

1. **Verify isolated compilation of proposed modules**:
   ```bash
   nix develop --command rustc --edition 2021 --crate-type lib .agents/explorer_m3_3/proposed_uart_z8530.rs -o /tmp/test_uart.rlib
   nix develop --command rustc --edition 2021 --crate-type lib .agents/explorer_m3_3/proposed_domino_8032.rs -o /tmp/test_domino.rlib
   rm -f /tmp/test_uart.rlib /tmp/test_domino.rlib
   ```
   *Expected outcome*: Exits with code 0 and zero errors.

2. **Verify existing standalone hardware tests**:
   ```bash
   nix develop --command cargo test --test standalone_tier1_tests -- test_tier1_f12
   nix develop --command cargo test --test standalone_tier1_tests -- test_tier1_f13
   nix develop --command cargo test --test standalone_tier2_boundaries_tests -- test_tier2_f12
   nix develop --command cargo test --test standalone_tier2_boundaries_tests -- test_tier2_f13
   nix develop --command cargo test --test standalone_tier3_combinations_tests -- test_tier3_combo_10
   nix develop --command cargo test --test standalone_tier3_combinations_tests -- test_tier3_combo_11
   nix develop --command cargo test --test standalone_tier4_scenarios_tests -- test_tier4_scenario_04
   ```
   *Expected outcome*: All tests pass 100%.

3. **Invalidation Conditions**:
   - Any baud rate calculation where TC diverges from 14 for 9600 Baud 8N1 at 4.9152 MHz.
   - Any change in base address `0x00880200` or port mapping.
   - Any failure of `Control-_` (`0x1F`) to correctly decode Symbolics key codes (`ABORT = 0x05`, `RESUME = 0x07`, `BREAK = 0x06`).
