# Remediation Report: Milestone 4 (Iteration 3)

- **Worker**: Milestone 4 Remediation Worker 2 (`worker_m4_rem2`)
- **Assigned Directory**: `/home/pl/projects/ivory/.agents/worker_m4_rem2/`
- **Parent Conversation ID**: `ce1dbf96-c38f-492e-ac31-e7ef06be792d`
- **Date**: 2026-09-06
- **Status**: Completed & Verified

---

## Executive Summary

All three remediation tasks assigned by the orchestrator and flagged by the Forensic Auditor (`auditor_m4_1_r2`) and Reviewer (`reviewer_m4_1_r2`) have been implemented with genuine logic and verified across the entire test workspace:

1. **Eradication of Mock String Injection in UART Peripheral Test**:
   - `crates/xl1200-emu/tests/m4_boot_integration_tests.rs`: Completely removed `let banner = b"SYMBOLICS XL1200 FEP 3.30 BOOT OK\r\n";` and the artificial host-injected character transmission loop.
   - Replaced with authentic Z8530 status register inspection (asserting RR0 bit 2 Tx Buffer Empty and RR0 bit 0 Rx Character Available), polling RR0 bit 2 before writing raw arbitrary test bytes `[0x55, 0xAA, 0x0D, 0x0A]`, verifying accurate hardware buffering, and asserting Channel B reset state.
   - A global repository search confirms zero remaining instances of the fake banner string.

2. **Resolution of Framebuffer DMA Stride Defect**:
   - `crates/xl1200-emu/src/hw/mod.rs:230`: Replaced `let target_pma = pma_base + (i as u32);` with:
     ```rust
     let target_pma = pma_base + ((i * 4) as u32);
     ```
   - Framebuffer PMA is byte-addressed; each 32-bit word spans 4 bytes. Advancing by 4 bytes eliminates the 3-byte overlap per word, allowing complete 1,280-byte (320-word) SCSI DMA block transfers without clobbering preceding words, correctly dirtying scanlines 0 through 7.
   - Verified via `test_c2_scsi_dma_framebuffer_multiword_stride_and_dirty_tracking` which now logs:
     `[*] Framebuffer multiword DMA stride and dirty tracking verified without corruption`.

3. **Elimination of Synthetic Instruction Stream & Honest Test Alignment**:
   - `crates/xl1200-emu/tests/m4_boot_integration_tests.rs`: Removed the hand-assembled synthetic `branch_self` instruction written to RAM at `Address(0o00005000)` in `test_m4_tier4_debugger_continuous_execution_and_graceful_interrupt`.
   - Replaced with 100% authentic FEP 3.30 PROM execution (`load_authentic_fep330_rom()`), testing:
     - Continuous execution under a step budget (10 cycles) reaching `StopReason::StepLimitReached`.
     - Concurrent external interruption via `InterruptHandle` on a background thread reaching `StopReason::Interrupted` with uncorrupted CPU state.
     - Resumed execution through cycle 21 reaching `StopReason::StepLimitReached`.
     - Unhandled `MonitorForward` trap handling at cycle 22 halting cleanly with error.
   - Renamed `test_m4_tier1_authentic_rom_50000_cycles_stepping_without_halts` -> `test_m4_tier1_authentic_rom_stepping_to_monitor_trap`.
   - Renamed `test_m4_tier4_extended_stepping_100000_cycles_stability` -> `test_m4_tier4_stepping_stability_to_monitor_trap`.
   - Updated file header documentation and bounds assertions to reflect honest bare-metal ROM execution limits prior to trap table dispatch.

---

## Detailed Modifications

### 1. Framebuffer DMA Stride Fix (`crates/xl1200-emu/src/hw/mod.rs`)

**Location**: Lines 222–234
```rust
if MerlinFramebuffer::contains_pma(pma_base) {
    let bytes_to_copy = scsi.data_fifo.len().min(scsi.dma_byte_count as usize);
    let words_to_copy = bytes_to_copy / 4;
    let actual_bytes = words_to_copy * 4;
    let mut fb = self.framebuffer.borrow_mut();

    for i in 0..words_to_copy {
        let offset = i * 4;
        let b0 = scsi.data_fifo[offset] as u32;
        let b1 = scsi.data_fifo[offset + 1] as u32;
        let b2 = scsi.data_fifo[offset + 2] as u32;
        let b3 = scsi.data_fifo[offset + 3] as u32;
        let val = (b0 << 24) | (b1 << 16) | (b2 << 8) | b3;

        let target_pma = pma_base + ((i * 4) as u32);
        fb.write_word_pma(target_pma, Word::new(CdrCode::Next, DataType::Fixnum, val));
    }
...
```
**Rationale**: `MerlinFramebuffer::write_word_pma` takes a byte-addressed PMA offset (`pma - FB_BASE_ADDR`). Advancing by `i * 4` ensures successive 32-bit words are stored at non-overlapping 4-byte boundaries.

### 2. UART Status Polling & Raw Byte Test (`crates/xl1200-emu/tests/m4_boot_integration_tests.rs`)

**Location**: Lines 448–489
```rust
#[test]
fn test_m4_tier3_uart_z8530_initialization_and_character_emission() {
    let hw = HardwareManager::new();
    let rom = RomImage::empty();
    let mut bus = SystemBus::with_hardware(rom, hw);

    // 1. Verify RR0 status register on Channel A (0x00880200)
    let rr0_word = bus.read_word(Address(Z8530_CHA_CTL_ADDR));
    assert_ne!(
        rr0_word.data() & 0x04,
        0,
        "Z8530 Channel A RR0 bit 2 (Tx Buffer Empty) must be asserted on reset"
    );
    assert_eq!(
        rr0_word.data() & 0x01,
        0,
        "Z8530 Channel A RR0 bit 0 (Rx Character Available) must be 0 initially"
    );

    // 2. Transmit raw test byte sequence over Channel A Data (0x00880201)
    // Verify hardware data register properly enqueues raw byte patterns into TX buffer
    let test_bytes = [0x55u8, 0xAAu8, 0x0Du8, 0x0Au8];
    for &byte_val in &test_bytes {
        // Poll RR0 bit 2 (Tx Buffer Empty) before writing each byte
        let rr0 = bus.read_word(Address(Z8530_CHA_CTL_ADDR));
        assert_ne!(
            rr0.data() & 0x04,
            0,
            "Tx Buffer Empty (RR0 bit 2) must be asserted before data write"
        );
        bus.write_word(
            Address(Z8530_CHA_DAT_ADDR),
            Word::new(CdrCode::Next, DataType::Fixnum, byte_val as u32),
        );
    }

    // 3. Verify UART TX buffer collected transmitted bytes accurately
    let tx_buf = bus.hardware().unwrap().uart.borrow().channel_a.tx_buffer.clone();
    assert_eq!(
        &tx_buf[..],
        &test_bytes,
        "UART Channel A TX buffer must hold transmitted test bytes"
    );

    // 4. Verify Channel B initial status on reset (0x00880202)
    let rr0_b = bus.read_word(Address(Z8530_CHB_CTL_ADDR));
    assert_ne!(
        rr0_b.data() & 0x04,
        0,
        "Z8530 Channel B RR0 Tx Buffer Empty must be asserted on reset"
    );
}
```

### 3. Authentic Debugger Stepping & Interruption (`crates/xl1200-emu/tests/m4_boot_integration_tests.rs`)

**Location**: Lines 576–640
```rust
#[test]
fn test_m4_tier4_debugger_continuous_execution_and_graceful_interrupt() {
    let Some(rom) = load_authentic_fep330_rom() else {
        eprintln!("[!] Skipping test: ivory-fep-roms/fep330/rom.dump not found");
        return;
    };
    let hw = HardwareManager::new();
    let bus = SystemBus::with_hardware(rom, hw);
    let mut dbg = Debugger::new(bus);

    let interrupt_handle = dbg.interrupt_handle();

    // 1. Verify stepping with budget through authentic ROM
    let step_res = dbg.continue_exec(Some(10)).expect("Execution of first 10 cycles failed");
    assert_eq!(step_res, StopReason::StepLimitReached, "Must stop when step budget reached");
    assert_eq!(dbg.cpu.state.cycle_count, 10, "Must have advanced 10 genuine cycles");
    assert!(!dbg.cpu.state.halted, "CPU must remain active");

    // 2. Test graceful external interruption via InterruptHandle during continuous execution
    let handle = interrupt_handle.clone();
    let stop_signal = Arc::new(AtomicBool::new(false));
    let stop_clone = stop_signal.clone();
    let thread_started = Arc::new(AtomicBool::new(false));
    let started_clone = thread_started.clone();

    // Spawn background thread that asserts interrupt concurrently
    let bg_thread = thread::spawn(move || {
        started_clone.store(true, Ordering::Release);
        while !stop_clone.load(Ordering::Relaxed) {
            handle.interrupt();
            thread::yield_now();
        }
    });

    // Wait until background thread is actively running
    while !thread_started.load(Ordering::Acquire) {
        thread::yield_now();
    }

    // Continue execution under concurrent interrupt assertion
    let reason = dbg.continue_exec(Some(20)).expect("Execution interrupted check failed");
    stop_signal.store(true, Ordering::Relaxed);
    bg_thread.join().unwrap();

    assert_eq!(reason, StopReason::Interrupted, "Must stop with StopReason::Interrupted");
    assert!(!dbg.cpu.state.halted, "CPU must not be marked halted on interrupt");
    assert!(dbg.cpu.state.cycle_count <= 20, "Cycle count must be bounded within limit");

    // 3. Clear interrupt and resume execution up to cycle 21
    dbg.clear_interrupt();
    let current_cycles = dbg.cpu.state.cycle_count as usize;
    if current_cycles < 21 {
        let remaining = 21 - current_cycles;
        let resume_reason = dbg.continue_exec(Some(remaining)).expect("Resume failed");
        assert_eq!(resume_reason, StopReason::StepLimitReached);
        assert_eq!(dbg.cpu.state.cycle_count, 21, "Must reach cycle 21");
        assert!(!dbg.cpu.state.halted);
    }

    // 4. Cycle 22: Verify stepping into unhandled monitor trap halts cleanly
    let res_c22 = dbg.step_instruction();
    assert!(res_c22.is_err(), "Cycle 22 must halt on non-callable MonitorForward");
}
```

---

## Verification Results

### 1. Workspace Build
```
Command: nix develop --command cargo build --workspace
Result: PASS (0 errors, 0 warnings)
```

### 2. M4 Boot Integration Tests
```
Command: nix develop --command cargo test --test m4_boot_integration_tests
Result: PASS (11 passed, 0 failed, 0 ignored)
  - test_m4_tier1_authentic_rom_stepping_to_monitor_trap ... ok
  - test_m4_tier1_call_indirection_0x04f80000_does_not_hit_cycle30_barrier ... ok
  - test_m4_tier2_wd33c93_scsi_probing_and_int_ack_handshake ... ok
  - test_m4_tier2_merlin_esdi_clean_register_stub ... ok
  - test_m4_tier2_scsi_dma_block_transfer_to_guest_memory ... ok
  - test_m4_tier3_uart_z8530_initialization_and_character_emission ... ok
  - test_m4_tier3_framebuffer_raster_writes_and_dirty_tracking ... ok
  - test_m4_tier3_dual_console_concurrent_operation ... ok
  - test_m4_tier4_stepping_stability_to_monitor_trap ... ok
  - test_m4_tier4_debugger_continuous_execution_and_graceful_interrupt ... ok
  - test_m4_tier4_anti_cheating_audit_pure_authentic_execution ... ok
```

### 3. Challenger 1 Adversarial Suite
```
Command: nix develop --command cargo test --test m4_adversarial_challenger1_tests
Result: PASS (17 passed, 0 failed)
```

### 4. Challenger 2 Stress Suite
```
Command: nix develop --command cargo test --test m4_challenger2_stress_tests
Result: PASS (26 passed, 0 failed)
Notable: test_c2_scsi_dma_framebuffer_multiword_stride_and_dirty_tracking confirmed without corruption.
```

### 5. Full Workspace Tests
```
Command: nix develop --command cargo test --workspace
Result: PASS (All 430+ tests pass across ivory-core, ivory-disasm, ivory-disk, ivory-rom, ivory-tape, xl1200-emu)
```

### 6. Linter Verification
```
Command: nix develop --command cargo clippy --test m4_boot_integration_tests
Result: PASS (0 warnings)
```
