# Milestone 2 Reviewer 2 Handoff Report: ESDI Stub, I-Bus CSR, & Bus Interconnect Conformance

## 1. Observation
- **Merlin ESDI Stub (`crates/xl1200-emu/src/hw/esdi_stub.rs`)**:
  - Line 9: `pub const MERLIN_ESDI_CSR_ADDR: u32 = 0x0088_C0E8;` matches physical octal `0o0042140350`.
  - Lines 44–47: `read_csr(&mut self) -> u32` increments `self.read_count += 1;` and returns `0x0000_0001` (Ready=1, Busy=0, Fault=0).
  - Lines 51–54: `write_csr(&mut self, val: u32)` increments `self.write_count += 1;` and latches `self.csr = val;`.
  - Lines 56–64: `read_word` and `write_word` convert to/from Ivory `Word` tagged as `DataType::Fixnum` with `CdrCode::Next`.
- **Merlin Motherboard I-Bus CSR (`crates/xl1200-emu/src/hw/ibus.rs`)**:
  - Line 8: `pub const MERLIN_IBUS_CSR_ADDR: u32 = 0x0088_0036;` matches physical octal `0o0042000066`.
  - Lines 10–15: Defines `PARITY_ENABLE = 1 << 0`, `CLOCK_100MHZ = 1 << 1`, `BUS_ERROR = 1 << 2`, `REFRESH_ENABLE = 1 << 3`.
  - Lines 24–31: Default CSR initialization sets `ibus_bits::PARITY_ENABLE | ibus_bits::CLOCK_100MHZ` (`0x0000_0003`).
  - Lines 53–59: Helper methods `is_100mhz(&self)` and `is_parity_enabled(&self)` report clock and parity configuration.
- **Hardware Manager Interior Mutability & Panic Safety (`crates/xl1200-emu/src/hw/mod.rs`)**:
  - Lines 25–34: `HardwareManager` wraps controllers in interior mutability containers:
    ```rust
    pub scsi: RefCell<Wd33c93Controller>,
    pub esdi: RefCell<MerlinEsdiStub>,
    pub ibus: RefCell<MerlinIBusCsr>,
    pub interrupt_pending: Cell<bool>,
    ```
  - Lines 78–110: `read_word(&self, pma: u32) -> Option<Word>` takes immutable `&self`, borrowing individual controllers briefly without overlapping borrows.
  - Lines 113–150: `write_word(&self, pma: u32, word: Word, ram: &mut HashMap<u32, Word>) -> bool` dispatches register writes across `scsi`, `ibus`, `esdi`, and `MERLIN_INT_ACK_ADDR` (`0x0088ff86`), deasserting interrupts on ACK.
  - Lines 161–162:
    ```rust
    impl std::panic::RefUnwindSafe for HardwareManager {}
    impl std::panic::UnwindSafe for HardwareManager {}
    ```
- **SystemBus Interconnect & PMA Normalization (`crates/xl1200-emu/src/bus.rs`)**:
  - Lines 68–75: `normalize_pma(&self, addr: Address) -> u32`:
    ```rust
    let raw = addr.as_u32();
    if raw >= 0o3700000000 {
        raw & 0x07FF_FFFF
    } else {
        raw
    }
    ```
  - Lines 78–102: `read_word(&self, addr: Address) -> Word` normalizes `addr` via `normalize_pma(addr)` and routes physical peripheral reads to `hw.read_word(pma)`.
  - Lines 105–122: `write_word(&mut self, addr: Address, word: Word)` normalizes `addr` and routes writes to `hw.write_word(pma, word, &mut self.ram)`.
  - Lines 169–170:
    ```rust
    impl std::panic::RefUnwindSafe for SystemBus {}
    impl std::panic::UnwindSafe for SystemBus {}
    ```
- **Verification Commands and Output**:
  - `nix develop --command cargo build --workspace`: Exit code 0 (clean build, 0 warnings).
  - `nix develop --command cargo test -p xl1200-emu --test m2_storage_integration_tests`: Exit code 0 (15 passed, 0 failed).
  - `nix develop --command cargo test -p xl1200-emu --test standalone_tier2_boundaries_tests`: Exit code 0 (85 passed, 0 failed).
  - `nix develop --command cargo test -p xl1200-emu --test m2_storage_challenger1_tests`: Exit code 0 (18 passed, 0 failed).
  - `nix develop --command cargo test --workspace`: Exit code 0 (all workspace tests and doc tests passed).

## 2. Logic Chain
1. *From Requirements to Register Definitions*: `PROJECT.md` mandates `MerlinEsdiStub` at `0x0088c0e8` (`0o0042140350`) returning ready/idle `0x0000_0001` and `MerlinIBusCsr` at `0x00880036` (`0o0042000066`) returning `0x0000_0003`. Inspection of `esdi_stub.rs` and `ibus.rs` confirms these exact physical addresses, bitfields, and default values.
2. *From Immutability Contract to Interior Mutability*: `SystemBus::read_word(&self)` is widely used across the codebase and cannot take `&mut self` without widespread API breakage. Reading hardware registers like SCMD (status read `0x18`) or telemetry registers alters controller state. By wrapping `Wd33c93Controller`, `MerlinEsdiStub`, and `MerlinIBusCsr` in `RefCell` and `Cell` inside `HardwareManager`, `read_word` maintains an immutable `&self` signature while safely performing internal register mutations.
3. *From Catch Unwind in Tests to Panic Safety Traits*: `std::panic::catch_unwind` closures require `RefUnwindSafe` for referenced types. `RefCell`/`Cell` stripped automatic `RefUnwindSafe` derivation. Adding explicit `RefUnwindSafe` and `UnwindSafe` implementations to `HardwareManager` and `SystemBus` preserves panic safety boundaries for tests (e.g. `m2_challenger2_tests.rs`).
4. *From Zone 31 Architecture to Address Normalization*: In Ivory 32-bit virtual memory, Zone 31 (`0xF800_0000`–`0xFFFF_FFFF`, or octal `0o3700000000`–`0o3777777777`) maps 1:1 to physical memory (VMA=PMA). `normalize_pma` masks Zone 31 addresses with `0x07FF_FFFF` to produce the 27-bit PMA. Testing demonstrates that reads and writes via Zone 31 VMAs (`0xF888_xxxx`) and PMAs (`0x0088_xxxx`) resolve identically.
5. *From Adversarial Testing to Verdict*: Running the full battery of integration, boundary, adversarial challenger, and workspace tests produces 100% pass rates without regressions or cheats.

## 3. Caveats
- No caveats. The implementation covers all required aspects of Milestone 2 peripheral stubs and bus routing.

## 4. Conclusion
Milestone 2 storage subsystem peripheral stubs and bus interconnect components are fully verified, sound, and compliant with architectural guidelines.

**Verdict: `APPROVE`**

## 5. Verification Method
To independently verify:
```bash
nix develop --command cargo build --workspace
nix develop --command cargo test -p xl1200-emu --test m2_storage_integration_tests
nix develop --command cargo test -p xl1200-emu --test standalone_tier2_boundaries_tests
nix develop --command cargo test -p xl1200-emu --test m2_storage_challenger1_tests
nix develop --command cargo test --workspace
```
Invalidation conditions:
- Any failure in `m2_storage_integration_tests`, `standalone_tier2_boundaries_tests`, or `cargo test --workspace`.
- Any modification altering the immutable `read_word(&self)` signature of `SystemBus`.
- Failure of `normalize_pma` to map Zone 31 VMA (`0xF888_xxxx`) to physical PMA (`0x0088_xxxx`).
- Failure of `MerlinEsdiStub` to return `0x0000_0001` or `MerlinIBusCsr` to return `0x0000_0003`.
