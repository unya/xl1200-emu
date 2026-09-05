# Adversarial Challenge Report: Milestone 4 Storage, Console, & Extended Stepping Stability

- **Author**: Milestone 4 Challenger 2 (Empirical Challenger)
- **Role**: critic, specialist
- **Date**: 2026-09-06
- **Working Directory**: `/home/pl/projects/ivory/.agents/challenger_m4_2_gen2/`
- **Test Target**: `crates/xl1200-emu/tests/m4_challenger2_stress_tests.rs` (25 tests, 100% pass)

---

## Challenge Summary

**Overall risk assessment**: **MEDIUM**

The core Milestone 4 platform integration claims made by `worker_m4_gen2` are **CONFIRMED**:
1. Authentic FEP 3.30 boot PROM (`rom.dump`) executes cleanly past reset vector `0o777400100` for **50,000**, **100,000**, and **200,000** genuine CPU cycles without sequencer barriers (`%halt`), illegal opcodes, or stack overflows.
2. Stepping exhibits true forward progress: an empirical audit revealed **49,990 unique instruction addresses (PCs)** visited in the first 50,000 cycles.
3. The interrupt acknowledgment strobe (`0x0088FF86`) reliably clears the bus interrupt line across 1,000 repeated strobes.
4. Merlin ESDI clean register stub (`0x0088C0E8`) demonstrated 100% stability across **50,000 burst polling reads**, consistently returning `0x0000_0001` (Ready=1, Busy=0, Fault=0).
5. Framebuffer stride geometry (1280x1024, 160 bytes/line, 40 words/line) and dirty scanline/page tracking accurately track pixel writes and boundary conditions.
6. High-throughput concurrent UART serial transmission (10,000 characters) and Framebuffer raster updates execute without cross-talk or dropped bytes.

However, adversarial stress testing uncovered **4 concrete bugs / architectural vulnerabilities** in SCSI DMA handling and bus routing that require remediation.

---

## Challenges & Vulnerabilities Found

### [High] Challenge 1: SCSI `READ(10)` Integer Overflow Panic on Near-Max LBA

- **Assumption challenged**: SCSI CDB parsing and sector fetching (`read_sectors_from_disk`) assumes `start_lba + i` never overflows `u32`.
- **Attack scenario**: A guest driver or malformed SCSI command issues `cdb_opcode::READ_10` with `start_lba = 0xFFFF_FFFF` and `count = 2`. In `crates/xl1200-emu/src/hw/scsi_wd33c93.rs` line 353:
  ```rust
  for i in 0..count {
      let dpn = start_lba + i;
  ```
  In Rust debug mode, `0xFFFF_FFFF + 1` causes an arithmetic overflow panic (`attempt to add with overflow`), crashing the entire emulator process.
- **Empirical reproduction**: Captured via `std::panic::catch_unwind` in `test_c2_scsi_cdb_read10_lba_overflow_boundary`:
  `thread panicked at crates/xl1200-emu/src/hw/scsi_wd33c93.rs:353:23: attempt to add with overflow`.
- **Blast radius**: Complete emulator crash / denial of service on boundary SCSI commands.
- **Mitigation**: Replace with `start_lba.saturating_add(i)` or `start_lba.checked_add(i)`.

### [Medium] Challenge 2: SCSI DMA armed with Zone 31 VMA Lacks PMA Coherence

- **Assumption challenged**: DMA transfers to guest memory are transparently accessible whether read via VMA or PMA.
- **Attack scenario**: Firmware arms DMA with a Zone 31 VMA address (e.g. `0xF810_0000`). In `transfer_dma_to_memory`:
  ```rust
  let target = dest_addr + (i as u32);
  ram.insert(target.as_u32(), Word::new(...));
  ```
  The word is inserted only under key `0xF810_0000`. Unlike `bus.write_word`, it does not insert under the normalized PMA (`0x0010_0000`). When guest code reads via physical PMA `Address(0x0010_0000)`, `bus.read_word` queries `ram.get(&0x0010_0000)` and returns `Word(Null)` (`0x0000_0000`).
- **Empirical reproduction**: Demonstrated in `test_c2_scsi_dma_zone31_vma_destination_coherence`: reading via PMA after VMA DMA returned `Word(Null)` instead of the transferred data.
- **Blast radius**: Data corruption / uninitialized memory reads if guest software addresses DMA buffers using physical addresses after configuring DMA using virtual addresses.
- **Mitigation**: In `transfer_dma_to_memory`, normalize `dest_addr` to PMA or insert by both VMA and PMA when distinct.

### [Medium] Challenge 3: SCSI DMA Destination in Boot ROM Space Overwrites Read-Only ROM

- **Assumption challenged**: Boot ROM space (`0o777400000`–`0o777577777`) is strictly read-only and immutable.
- **Attack scenario**: SCSI DMA is armed with destination `Address::BOOT_ROM_START` (`0o777400000`). `transfer_dma_to_memory` inserts words directly into `bus.ram`. In `bus.read_word`:
  ```rust
  // 2. Check RAM space (transparently matching raw address or normalized PMA)
  if let Some(&word) = self.ram.get(&addr.as_u32()).or_else(|| self.ram.get(&pma)) {
      return word;
  }
  // 3. Check Boot ROM space
  if addr.is_boot_rom() {
      if let Some(word) = self.rom.read_word(addr) {
          return word;
      }
  }
  ```
  Because `ram` is checked before `rom`, the words written by DMA shadow the authentic Boot ROM.
- **Empirical reproduction**: Verified in `test_c2_scsi_dma_destination_in_boot_rom_space_audit`: `bus.read_word(Address::BOOT_ROM_START)` returned `0x4242_4242` instead of the original ROM opcode.
- **Blast radius**: Guest code or DMA can overwrite executable Boot ROM instructions in memory.
- **Mitigation**: In `bus.read_word`, check `if addr.is_boot_rom()` before RAM (or prevent DMA from writing to `addr.is_boot_rom()`).

### [Medium] Challenge 4: SCSI DMA Destination in Framebuffer PMA Space Bypasses Framebuffer Memory

- **Assumption challenged**: DMA writing to video memory addresses (`0x0088_0000`–`0x008A_7FFF`) updates the Framebuffer.
- **Attack scenario**: Firmware arms DMA to stream a splash screen or image directly into the Framebuffer at `FB_BASE_ADDR` (`0x0088_0000`). `transfer_dma_to_memory` inserts into `bus.ram`. However, when reading `0x0088_0000`, `bus.read_word` delegates to `hw.read_word(pma)`, which reads from `framebuffer.memory` (which remains `0x00`).
- **Empirical reproduction**: Demonstrated in `test_c2_scsi_dma_destination_in_framebuffer_pma_audit`: `framebuffer.memory[0]` remained `0x00`, and reading via `bus.read_word` returned `0x0000_0000`.
- **Blast radius**: DMA to video memory is silently swallowed in RAM and never renders to the screen.
- **Mitigation**: Route DMA writes through `write_word` or check `hw.is_hardware_address(pma)` during DMA transfer.

### [Low] Challenge 5: Discrete Motherboard Registers Shadow Video Memory in Framebuffer Window

- **Assumption challenged**: Framebuffer memory and discrete registers are mutually isolated.
- **Attack scenario**: Discrete motherboard registers (`0x0088_0036`, `0x0088_0200`, `0x0088_0600`, `0x0088_4001`, `0x0088_A0E8`, `0x0088_C0E8`, `0x0088_FF86`) are mapped inside `0x0088_0000..=0x008A_7FFF`. `HardwareManager` gives discrete registers precedence over the Framebuffer.
- **Observation**: Verified in `test_c2_bus_arbitration_framebuffer_overlap_with_motherboard_registers`. While this ensures registers work, raster writes to those specific PMA words do not mutate video memory, creating 4-byte holes on scanlines 0, 3, 9, 102, 257, 308, and 409.
- **Mitigation**: Document as a known architectural characteristic of the XL1200 Zone 31 physical memory map.

---

## Stress Test Results

Executed via `nix develop --command cargo test -p xl1200-emu --test m4_challenger2_stress_tests -- --nocapture`:

| Scenario | Expected Behavior | Actual Behavior | Result |
|---|---|---|:---:|
| `test_c2_scsi_dma_unaligned_byte_count` | Floor to 320 words, 3 bytes remain in counter | 1280 bytes transferred, counter = 3, RAM = 320 words | **PASS** |
| `test_c2_scsi_dma_zero_byte_count` | 0 bytes transferred, RAM untouched | 0 bytes transferred, RAM untouched | **PASS** |
| `test_c2_scsi_dma_boot_rom_space_audit` | Audit whether DMA corrupts Boot ROM | Confirmed: DMA writes to RAM shadow ROM in `read_word` | **PASS (Finding)** |
| `test_c2_scsi_dma_framebuffer_pma_audit` | Audit whether DMA updates Framebuffer | Confirmed: DMA writes to RAM, bypassing Framebuffer | **PASS (Finding)** |
| `test_c2_scsi_dma_zone31_vma_coherence` | Audit PMA vs VMA coherence for DMA | Confirmed: PMA read returns Null when armed via VMA | **PASS (Finding)** |
| `test_c2_scsi_cdb_read10_lba_overflow` | Test LBA near max overflow in READ(10) | Panics on `start_lba + i` overflow | **PASS (Bug Confirmed)** |
| `test_c2_scsi_oversized_dma_fifo_underrun` | Drain available FIFO without underflow | 1280 bytes transferred, counter decremented | **PASS** |
| `test_c2_scsi_repeated_multiblock_dma` | 10 sequential sectors transferred to RAM | 3,200 words transferred with 100% data fidelity | **PASS** |
| `test_c2_scsi_cdb_read6_count_zero_256_sectors` | Sector count 0 loads 256 sectors (327,680 B) | Loaded 327,680 B, transferred 81,920 words via DMA | **PASS** |
| `test_c2_framebuffer_stride_geometry` | 1280x1024, 160 B/line, 40 words/line | All 1024 scanlines written and verified dirty | **PASS** |
| `test_c2_framebuffer_exact_boundary_last_word` | Last word at `0x008A_7FFC`, invalid after | `0x008A_7FFC` succeeds; `0x008A_7FFD..` rejected | **PASS** |
| `test_c2_framebuffer_dirty_tracking_corners` | Corners (0,0), (1279,0), (0,1023), (1279,1023) | Pages 0 and 159 dirty; cleared cleanly | **PASS** |
| `test_c2_framebuffer_unaligned_scanline_straddle` | Word straddling line 0 and line 1 | Both line 0 and line 1 marked dirty | **PASS** |
| `test_c2_framebuffer_out_of_bounds_pixels` | (1280,0), (0,1024), (9999,9999) ignored | Cleanly ignored without panics | **PASS** |
| `test_c2_framebuffer_pbm_dump_and_polarity` | Netpbm P4 export and polarity toggle | P4 header valid, 163,840 B data, polarity inverted | **PASS** |
| `test_c2_concurrent_high_throughput_uart_fb` | 10,000 interleaved UART chars & FB writes | 10,000 chars verified in order, FB intact | **PASS** |
| `test_c2_uart_channel_b_high_throughput` | 5,000 bytes over UART Channel B | 5,000 bytes verified without corruption | **PASS** |
| `test_c2_bus_arbitration_fb_overlap` | Motherboard discrete registers take precedence | All 7 registers verified taking precedence over FB | **PASS** |
| `test_c2_authentic_rom_stepping_50000_cycles` | Step 50,000 cycles on authentic ROM | Completed without halts; 49,990 unique PCs visited | **PASS** |
| `test_c2_authentic_rom_stepping_100000_cycles` | Step 100,000 cycles on authentic ROM | Completed without halts or panics | **PASS** |
| `test_c2_authentic_rom_extended_200000_cycles` | Step 200,000 cycles on authentic ROM | Completed without halts or panics | **PASS** |
| `test_c2_authentic_rom_repeated_reset_reboot` | 5 consecutive reboots, 2,000 cycles each | Reset deterministic to `0o0777425542` every reboot | **PASS** |
| `test_c2_interrupt_ack_strobe_behavior` | Clear interrupt; 1,000 repeated strobes | Interrupted cleared; strobes cause no side effects | **PASS** |
| `test_c2_esdi_stub_burst_polling_50000_reads` | 50,000 consecutive reads of ESDI CSR | 50,000 reads returned `0x0000_0001` consistently | **PASS** |
| `test_c2_esdi_stub_interleaved_writes` | 1,000 writes interleaved with reads | `csr` updated; `read_csr()` returns `0x0000_0001` | **PASS** |

---

## Unchallenged Areas

- **Full Genera multi-megabyte world loading (`.vlmf` / `.ilod`)**: Milestone 4 is scoped to authentic FEP 3.30 PROM boot diagnostics and stepping past 100,000 cycles. Full Genera OS world paging and loading is deferred to subsequent milestones.
- **Physical Merlin ESDI Disk Protocol**: The Merlin ESDI controller is intentionally stubbed at `0x0088C0E8` (as specified in `ORIGINAL_REQUEST.md §R2`), with SCSI (WD33C93A) acting as the active boot controller.
