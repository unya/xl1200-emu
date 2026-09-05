# Project: Standalone Symbolics Ivory XL1200 / NXP1000 Hardware Platform Emulation

## Architecture
The Symbolics Ivory XL1200 / NXP1000 standalone hardware platform emulator simulates the bare-metal physical architecture of the Symbolics Merlin and Domino motherboards, executing authentic FEP 3.30 boot PROMs (`ivory-fep-roms/fep330/rom.dump`) from reset vector `0o777400100` without synthetic guest code injections:
- **CPU Execution Pipeline (`crates/xl1200-emu/src/cpu.rs`, `crates/ivory-core/src/instruction.rs`)**:
  Executes authentic Ivory macroinstructions, handles packed halfwords and fullwords, evaluates branch truthiness, resolves subroutine pointers (including `0x04F8_0000` and `0x00F8_0000` call indirection targets), and tracks execution cycles, SP, FP, LP, and registers.
- **Physical Motherboard Bus Interconnect (`crates/xl1200-emu/src/bus.rs`, `crates/xl1200-emu/src/hw/`)**:
  Decodes physical memory and I/O addresses in Zone 31 (VMA=PMA) starting at base `0x00880000` (`0o0042000000`), routing reads and writes across motherboard peripheral devices.
- **Storage Subsystem (`crates/xl1200-emu/src/hw/scsi_wd33c93.rs`, `crates/xl1200-emu/src/hw/esdi_stub.rs`)**:
  Implements the Western Digital WD33C93A SCSI controller at SASR `0x00884001` and SCMD `0x00880600` with ASR status polling, reset acknowledgment, SCSI CDB processing (`TEST UNIT READY`, `INQUIRY`, `READ(6)`, `READ(10)`), DMA/FIFO control at `0x0088a0e8`, and interrupt acknowledgment at `0x0088ff86`. Reads 1,280-byte sectors (256 Ivory words) from virtual disk images into guest memory. Provides a clean register stub for Merlin ESDI at `0x0088c0e8`.
- **Physical Console & Framebuffer (`crates/xl1200-emu/src/hw/framebuffer.rs`, `crates/xl1200-emu/src/hw/console_slb.rs`)**:
  Simulates the 1280×1024 1-bit monochrome video framebuffer at physical `0x00880000`–`0x008A7FFF` (40 words/line stride, 163,840 bytes, 160 pages), SLB 16-bit packet queue (`%TYPE-KEY-DOWN`, `%TYPE-KEY-UP`, `%TYPE-MOUSE-MOVE`, `%TYPE-MOUSE-SWITCH`), and 88-key Symbolics scan code translator.
- **Serial Communications Controller (`crates/xl1200-emu/src/hw/uart_z8530.rs`, `crates/xl1200-emu/src/hw/domino_8032.rs`)**:
  Simulates the Zilog Z8530 SCC at `0x00880200` (9600 8N1, WR0–WR15, RR0–RR15) with stdio/stream backend, supporting headless NXP1000 console operation with `Ctrl-_` ASCII escape translation.
- **FEP Filesystem & Disk Tooling (`crates/ivory-disk`)**:
  Provides a standalone library and CLI tool (`ivory-disk`) to format virtual disk images, write Volume Headers (`DISK-LABEL.FEP.1`, `"LABL"`), manage FEP Block Headers (`"FEPF"`), construct `>ROOT-DIRECTORY.DIR.1` with extent data maps, package `IFEP-Kernel` (49,019 words in 5-byte packing), and verify filesystem integrity.

## Feature Inventory
| # | Feature | Description | Milestone | Source |
|---|---------|-------------|-----------|--------|
| 1 | EPROM Bus Swapping | Reset vector pointer byte-swapping (`0x622b` <-> `0x2b62`) for physical 16-bit bus | M4 | Survey ROM Miner |
| 2 | Call Indirection Mask Fix | `resolve_target_address` handling of `0x04F8_0000` / `0x00F8_0000` jump targets | M4 | Survey ROM Miner |
| 3 | WD33C93 SASR Port | SCSI Address & Status Register at `0x00884001` (`0o0042040001`) | M2 | Survey ROM Miner |
| 4 | WD33C93 SCMD Port | SCSI Command / Data Register at `0x00880600` (`0o0042003000`) | M2 | Survey ROM Miner |
| 5 | Merlin SCSI DMA Port | SCSI DMA / FIFO Control Register at `0x0088a0e8` (`0o0042120350`) | M2 | Survey ROM Miner |
| 6 | Merlin Interrupt Ack | Interrupt / Reset acknowledge strobe at `0x0088ff86` (`0o0042177606`) | M2 | Survey ROM Miner |
| 7 | Merlin I-Bus CSR | Motherboard I-Bus Control & Status Register at `0x00880036` (`0o0042000066`) | M2 | Survey ROM Miner |
| 8 | Merlin ESDI Stub | Clean register stub for Merlin ESDI controller at `0x0088c0e8` (`0o0042140350`) | M2 | Survey ROM Miner |
| 9 | SCSI CDB Processing | Handler for `TEST UNIT READY` (0x00), `INQUIRY` (0x12), `READ(6)` (0x08), `READ(10)` (0x28) | M2 | Survey ROM Miner |
| 10 | 1280-Byte Sector Geometry | Physical sector unit: 1280 bytes = 320 32-bit words = 256 Ivory 40-bit words | M1, M2 | Survey ROM & FS |
| 11 | Volume Header / Disk Label | Sector 0 format with `"LABL"` magic (`0x4C41424C`), geometry, and boot paths | M1 | Survey FS Miner |
| 12 | FEP Block Header & Checkwords | Header with `"FEPF"` magic (`0x46455046`), sequence number, and checkwords | M1 | Survey FS Miner |
| 13 | FEP Directory Architecture | `>ROOT-DIRECTORY.DIR.1` entry headers and extent data maps `(n_blocks, start_dpn)` | M1 | Survey FS Miner |
| 14 | FEP System Files | Allocation of `>FREE-PAGES.FEP.1`, `>BAD-BLOCKS.FEP.1`, and `>SEQUENCE-NUMBER.FEP.1` | M1 | Survey FS Miner |
| 15 | `IFEP-Kernel` Packaging | 49,019-word 5-byte packing, `"IFEP promH"` header, entry vector `0o777550473` | M1 | Survey FS Miner |
| 16 | Disk CLI Tooling (`ivory-disk`) | CLI commands: `format`, `add-kernel`, `add-file`, `ls`, `verify` | M1 | Survey FS Miner |
| 17 | Physical B/W Framebuffer | 1280×1024 1-bit video memory at `0x00880000`–`0x008A7FFF`, 40 words/line stride | M3 | Survey Console |
| 18 | Console SLB & Scan Codes | SLB 16-bit packet queue & 88-key Symbolics keyboard scan code translation | M3 | Survey Console |
| 19 | Z8530 SCC UART Controller | Zilog Z8530 at `0x00880200`, 9600 8N1, WR0–WR15, RR0–RR15, baud rate generator | M3 | Survey Console |
| 20 | NXP1000 Headless Serial Console | RS-232 serial stream, Debug Switch toggle, ASCII `Ctrl-_` Symbolics escape mappings | M3 | Survey Console |
| 21 | Motherboard Bus Interconnect | Zone 31 (VMA=PMA) address routing for physical peripherals at `0x00880000` base | M4 | Survey ROM & Console |
| 22 | Authentic Reset Stepping | CPU steps past `0o777400100` for >50,000 cycles without halts, illegal ops, or lockups | M4 | Original Request |
| 23 | Disk Block Memory Transfer | Active SCSI controller register transactions transferring virtual disk blocks to RAM | M4 | Original Request |
| 24 | Console & UART Text Emission | Authentic diagnostic and prompt text emitted to serial UART stream and framebuffer | M4 | Original Request |
| 25 | Workspace Build & Unit Tests | `cargo build --workspace` clean, `cargo test` passing across all workspace crates | M5 | Original Request |
| 26 | E2E Integration Test Suite | Comprehensive multi-tier test suite verifying end-to-end boot flow and integrity | M5 | Original Request |

## Milestones
| # | Name | Scope | Dependencies | Status |
|---|------|-------|-------------|--------|
| M1 | FEP Filesystem Disk Image Tooling & Generator | `crates/ivory-disk/` (library, CLI, unit tests, disk generator) | none | DONE (54 tests pass, 7-tier verify, 100% bitwise roundtrip, Gate passed) |
| M2 | Storage Subsystem Emulation (WD33C93 SCSI & ESDI Stub) | `crates/xl1200-emu/src/hw/scsi_wd33c93.rs`, `esdi_stub.rs`, SCSI DMA, ASR/SCMD | M1 | DONE (WD33C93 SCSI, ESDI stub, I-Bus CSR, DMA to RAM, 100% bitwise parity, Gate passed) |
| M3 | Dual Physical Console & Serial UART Emulation | `crates/xl1200-emu/src/hw/framebuffer.rs`, `console_slb.rs`, `uart_z8530.rs`, `domino_8032.rs` | none | DONE (1280x1024 Framebuffer, SLB queue, 88-key matrix, Hawley mouse, Z8530 UART, Domino 8032, Gate passed) |
| M4 | Standalone Reset & Boot Execution Integration | `crates/xl1200-emu/src/cpu.rs`, `bus.rs`, `main.rs`, integration of M1, M2, M3 | M1, M2, M3 | DONE (positive callee validation, uniform type safety, unified 27-bit PMA RAM cache coherence, clean Gate) |
| M5 | E2E Test Suite Verification & Adversarial Hardening | End-to-end boot test suite (Tiers 1-4) and Tier 5 adversarial coverage hardening | M4, TEST_READY.md | DONE (200/200 tier tests pass, anti-cheating audit pass, clippy zero warnings, Gate passed) |

## Interface Contracts
### Virtual Disk Format (`crates/ivory-disk`) ↔ Storage Subsystem (`crates/xl1200-emu`)
- **Block Unit**: 1 Ivory Page = 1280 bytes = 256 40-bit words = 320 32-bit words.
- **Disk File**: Raw binary image containing $N \times 1280$ bytes. LBA $K$ corresponds to byte offset $K \times 1280$.
- **Block 0 (LBA 0)**: Contains `DiskLabel` starting with ASCII `"LABL"` (`0x4C41424C`), `bytes_per_sector = 1280`, and default kernel pathname `">I330-KERNEL.FEP.1"`.
- **Kernel File**: Stored as contiguous or extent-mapped blocks with `FepBlockHeader` containing `"FEPF"` (`0x46455046`). `IFEP-Kernel` has size 245,099 bytes (49,019 5-byte words).

### WD33C93 SCSI Controller ↔ CPU Bus
- **Address Range**: Base `0x00880000` (`0o0042000000`).
  - `0x00884001`: SASR (SCSI Address & Status Register) — R/W.
  - `0x00880600`: SCMD (SCSI Command & Data Register) — R/W.
  - `0x0088a0e8`: Merlin SCSI DMA Control Register — R/W.
  - `0x0088ff86`: Merlin Interrupt Acknowledge Register — Write-only strobe.
  - `0x00880036`: Merlin Motherboard I-Bus CSR — R/W.
  - `0x0088c0e8`: Merlin ESDI CSR — Register stub returning ready/idle.
- **ASR Polling & Interrupt Protocol**:
  - Reading SASR returns ASR. `INT` bit (bit 7) asserts on reset completion or command finish.
  - Reading SCSI Status (`0x18`) via SCMD clears `INT`.
  - Writing `0x0088ff86` clears Merlin bus interrupt line.
- **DMA Transfer**: Transfers 1280-byte blocks into physical RAM addresses specified by DMA registers.

### Physical Console & UART ↔ CPU Bus
- **Framebuffer Address Range**: `0x00880000`–`0x008A7FFF` (PMA), 40 words (160 bytes) per scanline, 1024 scanlines. Bit 0 = leftmost pixel, Bit 31 = rightmost pixel. Polarity: 0 = White, 1 = Black.
- **Console SLB Port**: 16-bit packet queue returning `%TYPE-KEY-DOWN` ($0x4000 \mid \text{code}$), `%TYPE-KEY-UP` ($0x5000 \mid \text{code}$), `%TYPE-MOUSE-MOVE`, and `%TYPE-MOUSE-SWITCH`.
- **Serial UART**: Z8530 at `0x00880200` (Control/Data ports). 9600 baud 8N1. `RR0` bit 0 indicates byte available; `RR0` bit 2 indicates transmit buffer empty.

## Code Layout
- `crates/ivory-disk/`:
  - `Cargo.toml`: Package definition (`ivory-disk` library and binary).
  - `src/lib.rs`: Library entry point.
  - `src/geometry.rs`: Sector, DPN, LBA, and CHS geometry calculators.
  - `src/label.rs`: `DiskLabel` serialization and validation (`"LABL"`).
  - `src/block.rs`: `FepBlockHeader` serialization and checkwords (`"FEPF"`).
  - `src/dir.rs`: `FepDirEntry` directory records and extent maps.
  - `src/fs.rs`: High-level FEP filesystem management and allocation.
  - `src/kernel.rs`: `IFEP-Kernel` validator and packager.
  - `src/main.rs`: CLI tool `ivory-disk` (`format`, `add-kernel`, `add-file`, `ls`, `verify`).
  - `tests/disk_tests.rs`: Integration tests for disk formatting, verification, and kernel extraction.
- `crates/xl1200-emu/src/hw/`:
  - `mod.rs`: Hardware peripheral manager and bus dispatcher.
  - `scsi_wd33c93.rs`: Western Digital WD33C93A SCSI controller state machine and CDB processor.
  - `esdi_stub.rs`: Merlin ESDI controller register stub.
  - `framebuffer.rs`: 1280×1024 1-bit video memory, stride calculator, and dirty page tracking.
  - `console_slb.rs`: SLB 16-bit packet queue, mouse tracker, and Symbolics keyboard translator.
  - `uart_z8530.rs`: Zilog Z8530 SCC controller, baud generator, and stdio/stream buffers.
  - `domino_8032.rs`: NXP1000 8032 microcontroller, calendar clock, and debug switch state.
- `crates/xl1200-emu/src/bus.rs`: Zone 31 physical address decoder routing to `hw/`.
- `crates/xl1200-emu/src/cpu.rs`: CPU execution state, call indirection mask fix (`0x04F8_0000`).
- `crates/xl1200-emu/src/main.rs`: Standalone CLI arguments (`--disk`, `--machine`, `--debug-switch`, `--serial`).
- `crates/xl1200-emu/tests/`: End-to-end standalone boot and hardware integration test suites.
