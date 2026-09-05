# Task Assignment: Milestone 2 Worker — Implement Storage Subsystem (WD33C93 SCSI & Merlin ESDI Stub)

## Identity
- Role: Implementation Worker
- Working Directory: `/home/pl/projects/ivory/.agents/worker_m2/`
- Handoff Report: `/home/pl/projects/ivory/.agents/worker_m2/handoff.md`

## Mandatory Integrity Warning
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

## Objectives
Implement the complete Western Digital WD33C93A SCSI controller, Merlin ESDI stub, Merlin I-Bus CSR, and motherboard bus interconnect in `crates/xl1200-emu`:
1. Workspace dependencies:
   - Add `ivory-disk = { path = "../ivory-disk" }` to `crates/xl1200-emu/Cargo.toml`.
2. Implement `crates/xl1200-emu/src/hw/esdi_stub.rs`:
   - `MerlinEsdiStub`: mapped at `0x0088c0e8` (`0o0042140350`).
   - `read_csr()` returns `0x0000_0001` (Ready=1, Busy=0, Fault=0).
   - Tracks `read_count` and `write_count`.
3. Implement `crates/xl1200-emu/src/hw/ibus.rs`:
   - `MerlinIBusCsr`: mapped at `0x00880036` (`0o0042000066`).
   - `read_csr()` returns `0x0000_0003` (100MHz clock mode and parity enable).
4. Implement `crates/xl1200-emu/src/hw/scsi_wd33c93.rs`:
   - SASR port `0x00884001` (`0o0042040001`): writing selects internal register `0x00`–`0x19` (masked with `0x1F`); reading returns Auxiliary Status Register (ASR: INT bit 7, LST bit 6, BSY bit 5, CIP bit 4, DBR bit 0).
   - SCMD port `0x00880600` (`0o0042003000`): data byte transfers to/from selected internal register.
   - Internal registers: Own ID (`0x00`), Control (`0x01`), Timeout Period (`0x02`), CDB Registers (`0x03`–`0x0E`), Target LUN (`0x0F`), Command Phase (`0x10`), Destination ID (`0x15`/`0x16`), SCSI Status (`0x17`/`0x18`), Command Register (`0x19`).
   - Software Reset: Command `0x00` resets state, sets SCSI Status to `0x01`, sets ASR to `0x81` (`INT|DBR`), asserts interrupt. Reading register `0x18` via SCMD deasserts `ASR.INT` and `interrupt_asserted`.
   - Merlin Interrupt Acknowledge port `0x0088ff86`: write strobe deasserts motherboard interrupt signal.
   - Merlin SCSI DMA register `0x0088a0e8`: byte counter and DMA transfer trigger.
   - CDB Execution Engine: Command `0x08` (`SELECT_ATN_TRANSFER`) executes:
     - `TEST UNIT READY` (`0x00`): Sets Status `0x16` (Command Complete).
     - `INQUIRY` (`0x12`): 36-byte inquiry response with vendor `"SYMBOLIC"`, product `"XL1200 DISK     "`, rev `"0330"`, sets Status `0x16`.
     - `READ(6)` (`0x08`): 21-bit LBA, sector count (count 0 = 256 sectors), reads 1,280-byte sectors via `ivory-disk` into FIFO, sets Status `0x16`.
     - `READ(10)` (`0x28`): 32-bit LBA, 16-bit count, reads 1,280-byte sectors, sets Status `0x16`.
   - DMA Transfer: `transfer_dma_to_memory` transfers 1,280-byte sectors (320 32-bit words = 256 Ivory words) from FIFO into physical RAM as Big-Endian words (`Word::new(CdrCode::Next, DataType::Fixnum, val)`).
5. Implement `crates/xl1200-emu/src/hw/mod.rs` & update `bus.rs`:
   - `HardwareManager` owning `scsi: RefCell<Wd33c93Controller>`, `esdi: RefCell<MerlinEsdiStub>`, `ibus: RefCell<MerlinIBusCsr>`.
   - Interior mutability ensures `SystemBus::read_word(&self)` preserves its exact signature.
   - Address normalization: `normalize_pma` translates both Zone 31 VMA (`0xF888_xxxx`) and physical PMA (`0x0088_xxxx`) to motherboard peripherals.
6. Create `crates/xl1200-emu/tests/m2_storage_integration_tests.rs`:
   - Verify SASR/SCMD, reset handshake, ASR polling, TUR, INQUIRY, READ(6), READ(10), DMA block transfers into guest RAM, and ESDI stub coexistence.

## Exclusive Write Ownership
You exclusively own:
- `crates/xl1200-emu/Cargo.toml`
- `crates/xl1200-emu/src/hw/**`
- `crates/xl1200-emu/src/bus.rs`
- `crates/xl1200-emu/tests/m2_storage_integration_tests.rs`

## Verification Requirements
You must execute and report in `handoff.md`:
1. `nix develop --command cargo build --workspace`
2. `nix develop --command cargo test -p xl1200-emu --test m2_storage_integration_tests`
3. `nix develop --command cargo test -p xl1200-emu --test standalone_tier1_tests`
4. `nix develop --command cargo test -p xl1200-emu --test standalone_tier2_boundaries_tests`
5. `nix develop --command cargo test -p xl1200-emu --test standalone_tier3_combinations_tests`
6. `nix develop --command cargo test -p xl1200-emu --test standalone_tier4_scenarios_tests`
7. `nix develop --command cargo test --workspace`
