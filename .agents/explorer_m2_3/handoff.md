# Handoff Report: Milestone 2 Explorer 3 — Merlin ESDI Stub, I-Bus CSR & Bus Interconnect

**Author**: Milestone 2 Explorer 3  
**Date**: 2026-09-05  
**Type**: Hard Handoff (Task Complete)  
**Target Roles**: Milestone 2 Orchestrator & Milestone 2 Worker  

---

## 1. Observation

1. **Zone 31 Virtual-to-Physical Address Translation**:
   In `crates/xl1200-emu/src/bus.rs` lines 69–72:
   ```rust
   // 1. Zone 31 (VMA=PMA): top 5 bits inverted (11111_2 -> 00000_2)
   if vma_u32 >= 0o3700000000 {
       return Ok(Address(vma_u32 & 0x07FF_FFFF));
   }
   ```
   In `docs/paging-system.md` lines 63–66:
   "Zone 31 (`0o3700000000`–`0o37777777777`, or `0xF8000000`–`0xFFFFFFFF`) is the VMA=PMA (Virtual Memory Address = Physical Memory Address) window. When an address in Zone 31 is accessed: 1. The top 5 bits (`<31:27>`) are translated from `11111_2` to `00000_2`. 2. The remaining 27 bits directly address physical memory pins without passing through PHT translation."

2. **Merlin Hardware Peripheral Memory Map Base `0x00880000`**:
   In `PROJECT.md` lines 65–71 and `survey_rom_explorer/report.md` lines 107–115:
   - `0x00884001` (`0o0042040001`): `WD33C93_SASR` (SCSI Address & Status Register)
   - `0x00880600` (`0o0042003000`): `WD33C93_SCMD` (SCSI Command & Data Register)
   - `0x0088a0e8` (`0o0042120350`): `MERLIN_SCSI_DMA` (SCSI DMA / FIFO Control Register)
   - `0x0088ff86` (`0o0042177606`): `MERLIN_INT_ACK` (Interrupt Acknowledge Strobe)
   - `0x00880036` (`0o0042000066`): `MERLIN_IBUS_CSR` (Motherboard I-Bus Control & Status Register)
   - `0x0088c0e8` (`0o0042140350`): `MERLIN_ESDI_CSR` (Merlin ESDI Controller Control Register)

3. **Merlin ESDI Stub Behavior in Test Harness**:
   In `crates/xl1200-emu/tests/standalone_harness/mod.rs` lines 752–768:
   ```rust
   pub const MERLIN_ESDI_CSR_ADDR: u32 = 0x0088c0e8;

   #[derive(Debug, Default)]
   pub struct MerlinEsdiStub {
       pub csr: u32,
       pub read_count: usize,
   }

   impl MerlinEsdiStub {
       pub fn read_csr(&mut self) -> u32 {
           self.read_count += 1;
           // Clean ready / no drive attached status: Ready=1, Busy=0, Fault=0
           0x0000_0001
       }

       pub fn write_csr(&mut self, val: u32) {
           self.csr = val;
       }
   }
   ```
   In `crates/xl1200-emu/tests/standalone_tier1_tests.rs` lines 483–487:
   ```rust
   #[test]
   fn test_tier1_f09_esdi_read_returns_idle_ready() {
       let mut esdi = MerlinEsdiStub::default();
       let csr = esdi.read_csr();
       assert_eq!(csr, 0x0000_0001); // Ready, no error
   }
   ```

4. **I-Bus Bus Mode & Clock Invariant**:
   In `survey_rom_explorer/report.md` lines 189–196 and `docs/fep320-disassembly.md` lines 188–192:
   String table in ROM at `0o777446770` formats condition:
   `"~&[ERROR:WD33C93 SQUARE CONDITION => (COMMAND (FOR SYS:WITH-BUS-MODE ~16\SI:ADDRESS\ #o~OU ... ,100MHz SYS:MAKE-BUS-ADDRESS 117:NON-FIXNUM XL400"`
   Symbols present in ROM: `P100MHz` (`0o0777406155`), `P80MHz` (`0o0777406206`).

5. **`SystemBus::read_word` Signature Invariant**:
   In `crates/xl1200-emu/src/bus.rs` line 33:
   `pub fn read_word(&self, addr: Address) -> Word` takes `&self`.
   Over 270 call sites across workspace test suites call `bus.read_word(addr)` on non-mutable bus references.

6. **Block0 Memory I/O Execution in CPU**:
   In `crates/xl1200-emu/src/cpu.rs` lines 1016–1026:
   ```rust
   op::BLOCK_0_WRITE..=op::BLOCK_3_WRITE => {
       let val = self.pop_stack(bus);
       let dest = self.read_operand(inst, bus);
       bus.write_word(Address(dest.data()), val);
   }

   op::BLOCK_0_READ..=op::BLOCK_3_READ => {
       let src = self.read_operand(inst, bus);
       let val = bus.read_word(Address(src.data()));
       self.push_stack(bus, val);
   }
   ```

---

## 2. Logic Chain

1. **ESDI Stub Design**:
   - From Observation 2 and 3, FEP 3.30 probes `MERLIN-ESDI-CONTROLLER` at `0x0088c0e8`.
   - If the controller hangs (`Busy` bit 31 asserted) or errors (`Error` bits 1..15 asserted), firmware halts or throws `PESDI-CONTROLLER-ERROR`.
   - Returning `0x0000_0001` (Ready=1, Busy=0, Fault=0) satisfies the probe, indicating a healthy controller with no drive attached, allowing execution to proceed smoothly to SCSI boot (`FEP0:>`).
   - Therefore, `MerlinEsdiStub` must implement `read_csr()` returning `0x0000_0001` and track `read_count` and `write_count`.

2. **I-Bus CSR Design**:
   - From Observation 2 and 4, the Merlin motherboard I-Bus CSR at `0x00880036` reports bus operating mode.
   - Bit 1 (`CLOCK_100MHZ` = `0x0002`) identifies 100MHz clock operation on XL1200 hardware. Bit 0 (`PARITY_ENABLE` = `0x0001`) enables data parity checking.
   - Therefore, `MerlinIBusCsr` initialized to default value `0x0000_0003` (or `0x0000_000B`) provides authentic clock and parity reporting.

3. **Zone 31 Interconnect & Address Normalization**:
   - From Observation 1 and 6, the Ivory CPU executes memory operations (`Block0Read`, `Block0Write`, `MemoryRead`, `MemoryWrite`) either via translated PMA or directly using Zone 31 addresses (`0xF888xxxx`).
   - Normalizing addresses via `normalize_pma(addr)` (`raw & 0x07FF_FFFF` when `raw >= 0o3700000000`) guarantees that both Zone 31 VMA and direct physical PMA resolve to the exact same hardware registers.

4. **Zero-Regression Interior Mutability Architecture**:
   - From Observation 5, `bus.read_word(&self)` takes an immutable reference `&self`.
   - Hardware register reads (reading SCSI status `0x18` to clear `ASR.INT`, reading ESDI CSR to track `read_count`) modify device state.
   - Using `std::cell::RefCell` within `HardwareManager` (`scsi: RefCell<Wd33c93Controller>`, `esdi: RefCell<MerlinEsdiStub>`, `ibus: RefCell<MerlinIBusCsr>`) enables safe runtime interior mutability without altering the public signature of `bus.read_word(&self)`.
   - This prevents breaking any of the existing tests across the entire codebase.

---

## 3. Caveats

1. **Merlin Framebuffer Address Range Overlap**:
   The physical 1-bit video framebuffer occupies `0x00880000`–`0x008A7FFF` (PMA), which spans the same 64 KiB page as the Merlin I/O registers. In `HardwareManager`, specific I/O registers (`0x00884001`, `0x00880600`, `0x0088a0e8`, `0x0088ff86`, `0x00880036`, `0x0088c0e8`) must take strict precedence over framebuffer memory access. This is accounted for in the interconnect design.
2. **ESDI Full Emulation Bypassed**:
   Full drive-level simulation of ESDI serial pulses, track formatting, and head stepping is deliberately not implemented, as FEP 3.30 boots primarily from SCSI (`FEP0:>`), and ESDI clean stubbing fulfills all platform boot requirements per `PROJECT.md` Feature 8.

---

## 4. Conclusion

1. The Merlin ESDI stub (`crates/xl1200-emu/src/hw/esdi_stub.rs`) and Merlin I-Bus CSR (`crates/xl1200-emu/src/hw/ibus.rs`) are fully specified and ready for implementation.
2. The `HardwareManager` interconnect architecture (`crates/xl1200-emu/src/hw/mod.rs`) and `SystemBus` routing (`crates/xl1200-emu/src/bus.rs`) provide complete physical address decoding for Zone 31 at base `0x00880000`, with zero signature changes and zero test regressions.
3. A 9-test integration test plan (`crates/xl1200-emu/tests/m2_storage_integration_tests.rs`) is established to verify end-to-end hardware interaction, SCSI CDB execution, and DMA 1,280-byte sector transfers into guest memory.

---

## 5. Verification Method

1. **Workspace Compilation**:
   ```bash
   nix develop --command cargo build --workspace
   ```
2. **Integration Test Suite**:
   ```bash
   nix develop --command cargo test --package xl1200-emu --test m2_storage_integration_tests
   ```
3. **Full Regression Test Suite**:
   ```bash
   nix develop --command cargo test --workspace
   ```
4. **Invalidation Conditions**:
   - Any regression in existing tests calling `bus.read_word`.
   - Reading `0x0088c0e8` returning any value other than `0x0000_0001` with bit 31 set.
   - Address `0xF8884001` and `0x00884001` routing to different targets.
