# Technical Report: SCSI CDB Execution Engine, 1280-Byte Sector Disk Reading & Merlin DMA Controller

**Author**: Milestone 2 Explorer 2 (Technical Planning & Architecture)  
**Date**: 2026-09-05  
**Target Subsystem**: `crates/xl1200-emu/src/hw/scsi_wd33c93.rs`, `crates/xl1200-emu/src/bus.rs`, `crates/ivory-disk`  
**Authoritative References**:  
- `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (§R1–§R4)  
- `/home/pl/projects/ivory/PROJECT.md` (Features 3, 4, 5, 6, 9, 10, 23)  
- `/home/pl/projects/ivory/.agents/survey_rom_explorer/report.md` (FEP 3.30 PROM hardware probing)  
- `crates/xl1200-emu/tests/standalone_harness/mod.rs` (Reference specification model)  
- `crates/xl1200-emu/tests/standalone_tier1_tests.rs`, `standalone_tier2_boundaries_tests.rs`, `standalone_tier3_combinations_tests.rs`, `standalone_tier4_scenarios_tests.rs`  
- `og2/combined-release/sys.sct/storage/disk-definitions.lisp.~90~`  

---

## 1. Executive Summary

This report establishes the complete architectural plan, protocol state machine, data layouts, and exact Rust implementation algorithms for the **SCSI Command Descriptor Block (CDB) Execution Engine**, **1,280-byte sector virtual disk interface**, and **Merlin SCSI DMA controller (`0x0088a0e8`)** for Milestone 2 of the standalone Symbolics Ivory XL1200 emulator.

In the physical XL1200 workstation architecture, the Front End Processor (FEP) boot PROM (`fep330/rom.dump`) boots autonomously from SCSI disk (`FEP0:>`). The bootloader probes the Western Digital WD33C93A controller at physical I/O registers `0x00884001` (SASR) and `0x00880600` (SCMD), issues SCSI-1/SCSI-2 CDB commands via command `0x08` (`Select-with-ATN-and-Transfer`), loads sector blocks through the Merlin motherboard DMA controller (`0x0088a0e8`) directly into guest physical memory, and acknowledges interrupts at `0x0088ff86`.

All data structures, command formats, boundary constraints, and memory transfer algorithms defined herein have been cross-verified against the authoritative reference test harness in `crates/xl1200-emu/tests/standalone_harness/mod.rs`, the 54 passing tests in `crates/ivory-disk`, and all 85+ passing tests in the standalone Tier 1–4 test suites.

---

## 2. Hardware Memory Map & Geometry Invariants

### 2.1 Merlin Motherboard Physical I/O Space (Zone 31)
Motherboard peripheral registers are mapped to physical memory (PMA) in Zone 31 (where VMA `0o3704200000` translates to PMA `0x00880000`):

| Physical Address (Hex) | Octal PMA | Register Symbol | Access | Description |
|:---|:---:|:---:|:---:|:---|
| **`0x00884001`** | `0o0042040001` | `WD33C93_SASR` | R/W | **SCSI Address & Status Register**.<br>Write: Selects internal register `0x00`–`0x1F` (masked `& 0x1F`).<br>Read: Returns Auxiliary Status Register (`ASR`). |
| **`0x00880600`** | `0o0042003000` | `WD33C93_SCMD` | R/W | **SCSI Command / Data Register**.<br>Accesses internal register selected by SASR. When reg `0x19` is written, triggers chip commands. |
| **`0x0088a0e8`** | `0o0042120350` | `MERLIN_SCSI_DMA` | R/W | **Merlin SCSI DMA Control Register**.<br>Contains DMA transfer byte count, destination RAM buffer address, and control flags. |
| **`0x0088ff86`** | `0o0042177606` | `MERLIN_INT_ACK` | Write | **Interrupt Acknowledge Strobe**.<br>Clears the Merlin external interrupt line asserted by the WD33C93. |
| **`0x00880036`** | `0o0042000066` | `MERLIN_IBUS_CSR` | R/W | **Merlin Motherboard I-Bus CSR**.<br>Bus mode, parity check enable, and 100MHz clock. |
| **`0x0088c0e8`** | `0o0042140350` | `MERLIN_ESDI_CSR` | R/W | **Merlin ESDI Stub Register**.<br>Returns clean idle/ready status (`0x0000_0001`). |

### 2.2 Sector Geometry: The 1,280-Byte / 256-Word Invariant
Ground truth in `og2/combined-release/sys.sct/storage/disk-definitions.lisp.~90~` lines 55–58 defines:
```lisp
(defconstant %page-size32 #+3600 288 #+(and IMach (not VLM)) 320 #+VLM 2048)
(defconstant si:disk-sector-data-size32 %page-size32)
(defconstant si:disk-block-length-in-bytes (* %page-size32 4))
```

For hardware Ivory workstations (`#+(and IMach (not VLM))`):
- **1 Ivory Sector = 1 Ivory Page = 1,280 bytes**.
- **In 32-bit words**: `1280 / 4` = **320 words** (`SECTOR_WORDS32`).
- **In 40-bit Ivory words**: `1280 / 5` = **256 words** (`SECTOR_IVORY_WORDS`).
- **Disk Byte Offset**: For any Logical Block Address (LBA) or Disk Page Number (DPN) $K$:
  $$\text{Byte Offset} = K \times 1280$$
- **Sector 0 (LBA 0)**: Contains the FEP Volume Header (`DiskLabel`), identified by ASCII `"LABL"` (`0x4C41424C`), geometry metadata, and default boot kernel path (e.g. `">I330-KERNEL.FEP.1"`).
- **File Sectors (LBA $\ge 1$)**: Contain 16-byte FEP Block Headers (`FepBlockHeader`), identified by ASCII `"FEPF"` (`0x46455046`), sequence numbers, block indices, checkwords, and 1,264 bytes of payload.

---

## 3. Detailed SCSI CDB Engine Specification

### 3.1 WD33C93 Command Register (`0x19`) & Command Invocation
The Western Digital WD33C93A controller operates via internal registers indexed by SASR. Internal register `0x19` is the Command Register.

When command `0x08` (`SELECT_ATN_TRANSFER`, `Select-with-ATN-and-Transfer`) is written to register `0x19`:
1. **Status Transition Phase 1 (Busy & In Progress)**:
   - Set `ASR.CIP` (`1 << 4`) and `ASR.BSY` (`1 << 5`).
   - Clear `ASR.INT` (`1 << 7`).
   - Set `interrupt_asserted = false`.
   - Clear SCSI Status register `0x18`: `internal_regs[0x18] = 0x00`.
2. **CDB Execution**:
   - Inspect target destination ID in register `0x16` (Target ID 0 for `FEP0:>`).
   - Execute the SCSI CDB stored across registers `0x03` through `0x0E`.
3. **Status Transition Phase 2 (Completion & Interrupt)**:
   - Clear `ASR.CIP` and `ASR.BSY`.
   - Set `ASR.INT` (`1 << 7`).
   - Assert interrupt: `interrupt_asserted = true`.
   - If `internal_regs[0x18] == 0`, assign completion status `0x16` (`Command completed successfully with select/transfer`).
   - If an error occurred (e.g., unsupported opcode), assign status `0x22` (`Check Condition`).

```
                    +------------------------------------+
                    | Write 0x08 to Reg 0x19 via SCMD    |
                    +------------------------------------+
                                      |
                                      v
                    +------------------------------------+
                    | ASR |= (CIP | BSY)                 |
                    | ASR &= ~INT; Reg[0x18] = 0         |
                    +------------------------------------+
                                      |
                                      v
                    +------------------------------------+
                    | Parse CDB in Regs 0x03..0x0E       |
                    | Dispatch to Opcode Handler         |
                    +------------------------------------+
                                      |
         +----------------------------+----------------------------+
         |                            |                            |
         v                            v                            v
   [0x00: TUR]                 [0x12: INQUIRY]             [0x08 / 0x28: READ]
   Status = 0x00               Fill 36-byte FIFO           Read LBA sectors
         |                            |                            |
         +----------------------------+----------------------------+
                                      |
                                      v
                    +------------------------------------+
                    | ASR &= ~(CIP | BSY)                |
                    | ASR |= INT; Reg[0x18] = 0x16       |
                    | interrupt_asserted = true          |
                    +------------------------------------+
```

### 3.2 CDB Register Allocation (`0x03`–`0x0E`)
The WD33C93 allocates 12 internal registers (`0x03` through `0x0E`) as the CDB storage area:

| Reg Index | CDB Byte | READ(6) Usage | READ(10) Usage | INQUIRY Usage |
|:---:|:---:|:---|:---|:---|
| `0x03` | Byte 0 | Opcode `0x08` | Opcode `0x28` | Opcode `0x12` |
| `0x04` | Byte 1 | LUN <7:5> \| LBA<20:16> | Flags / LUN | EVPD / CmdDt / LUN |
| `0x05` | Byte 2 | LBA<15:8> | LBA<31:24> | Page Code |
| `0x06` | Byte 3 | LBA<7:0> | LBA<23:16> | Reserved |
| `0x07` | Byte 4 | Sector Count (Transfer Length) | LBA<15:8> | Allocation Length |
| `0x08` | Byte 5 | Control byte (`0x00`) | LBA<7:0> | Control byte |
| `0x09` | Byte 6 | Unused | Transfer Length (MSB) | Unused |
| `0x0A` | Byte 7 | Unused | Transfer Length (LSB) | Unused |
| `0x0B` | Byte 8 | Unused | Reserved / Control | Unused |
| `0x0C` | Byte 9 | Unused | Control byte | Unused |
| `0x0D`–`0x0E`| Bytes 10–11 | Unused | Unused | Unused |

### 3.3 Command Descriptor Block Processing Details

#### A. `TEST UNIT READY` (`0x00`)
- **Purpose**: Verifies that the targeted drive is powered, ready, and has media loaded.
- **Contract**:
  - No data is transferred into `data_fifo`.
  - Status register `0x18` is set to `0x00` (Good status), which becomes `0x16` (Command complete).
  - Interrupt is asserted (`ASR.INT = 1`, `interrupt_asserted = true`).

#### B. `INQUIRY` (`0x12`)
- **Purpose**: Returns drive identification, device type, and revision strings to the host.
- **Payload**: Minimum 36 bytes conforming to standard SCSI-2 Direct Access Device:
  ```rust
  let mut inq = vec![0u8; 36];
  inq[0] = 0x00; // Peripheral Device Type: Direct-access magnetic disk
  inq[1] = 0x80; // RMB: Removable media pack
  inq[2] = 0x02; // Version: ANSI SCSI-2 compliant
  inq[3] = 0x02; // Response Data Format: SCSI-2
  inq[4] = 31;   // Additional Length: 31 bytes (36 total)
  inq[5..8].fill(0); // Flags & reserved
  inq[8..16].copy_from_slice(b"SYMBOLIC"); // 8-byte Vendor ID
  inq[16..32].copy_from_slice(b"XL1200 DISK     "); // 16-byte Product ID
  inq[32..36].copy_from_slice(b"0330"); // 4-byte Firmware Revision Level
  ```
  *(Note: Revision `"0330"` directly matches the FEP 3.30 release and is verified by `standalone_tier1_tests.rs` lines 361–362).*
- **Data Transfer**:
  - Copied into `self.data_fifo`.
  - Sets `ASR.DBR` (`1 << 0`, Data Buffer Ready).

#### C. `READ(6)` (`0x08`)
- **LBA Extraction**:
  $$\text{LBA} = ((\text{reg}[0x04] \ \& \ 0x1F) \ll 16) \ | \ (\text{reg}[0x05] \ll 8) \ | \ \text{reg}[0x06]$$
- **Transfer Length (Sector Count) Rule**:
  ```rust
  let count = if self.internal_regs[0x07] == 0 {
      256 // Critical SCSI-1/2 rule: 0 specifies 256 sectors
  } else {
      self.internal_regs[0x07] as u32
  };
  ```
  *Boundary Assertion*: Count of `0` MUST transfer 256 sectors ($256 \times 1280 = 327,680$ bytes). Verified by `test_tier2_f07_cdb_read_6_count_zero_means_256`.
- **Data Transfer**: Fetches `count` sectors of 1,280 bytes each, appending to `data_fifo`.

#### D. `READ(10)` (`0x28`)
- **32-Bit LBA Extraction**:
  $$\text{LBA} = (\text{reg}[0x05] \ll 24) \ | \ (\text{reg}[0x06] \ll 16) \ | \ (\text{reg}[0x07] \ll 8) \ | \ \text{reg}[0x08]$$
- **16-Bit Transfer Length Extraction**:
  $$\text{Count} = (\text{reg}[0x09] \ll 8) \ | \ \text{reg}[0x0A]$$
- **Data Transfer**: Fetches `count` sectors of 1,280 bytes each, appending to `data_fifo`.

#### E. Error Conditions & Invalid Opcodes
- **Unsupported Opcodes** (e.g. `0xFA`, `0xFE`):
  - Set `internal_regs[0x18] = 0x22` (`Check Condition / Invalid Opcode`).
  - Do NOT modify `data_fifo`.
  - Assert `ASR.INT` and `interrupt_asserted = true`.
  - Verified by `test_tier2_f07_cdb_unsupported_opcode_sets_check_condition`.
- **Unexpected Chip Command** (any value in reg `0x19` other than `0x00` Reset or `0x08` Select-Transfer):
  - Set `internal_regs[0x18] = 0x40`.
  - Assert `ASR.INT` and `interrupt_asserted = true`.
  - Verified by `test_tier2_f06_scmd_unknown_command_sets_status`.

---

## 4. Sector Reading & Virtual Disk Interface

### 4.1 Interface Contract with `ivory-disk`
Milestone 1 delivered `crates/ivory-disk` with 54 passing tests. The storage subsystem in `xl1200-emu` interfaces with disk images via:
1. **Sector Alignment**: Every sector read is strictly 1,280 bytes (`SECTOR_BYTES`).
2. **Byte Offset Calculation**: For any LBA $K$, $\text{offset} = K \times 1280$.
3. **Sector 0 Structure**: Sector 0 starts with `"LABL"`, version, geometry (`cylinders`, `heads`, `sectors_per_track`, `bytes_per_sector = 1280`), and pointers to root directory, free pages, and default kernel.
4. **File Extents**: Reading file data traverses extent maps `(start_dpn, n_blocks)` assembled by `ivory-disk`.

### 4.2 Unified Disk Backend Abstraction
To seamlessly support both CLI operation (loading raw virtual disk image files from disk via `--disk`) and automated test suites (in-memory `VirtualDisk`), the Worker should define a trait:

```rust
/// Trait for virtual disk storage backends.
pub trait DiskBackend: Send + Sync {
    /// Read a 1,280-byte sector at the specified LBA (DPN).
    /// If the sector is unallocated or past EOF, returns None.
    fn read_sector(&mut self, lba: u32) -> Option<[u8; SECTOR_BYTES]>;

    /// Write a 1,280-byte sector at the specified LBA (DPN).
    fn write_sector(&mut self, lba: u32, data: &[u8; SECTOR_BYTES]) -> Result<(), String>;

    /// Total capacity in sectors.
    fn total_sectors(&self) -> u32;
}
```

#### A. `FileDiskBackend` (for CLI `--disk <file>`)
```rust
pub struct FileDiskBackend {
    file: std::fs::File,
    total_sectors: u32,
}

impl DiskBackend for FileDiskBackend {
    fn read_sector(&mut self, lba: u32) -> Option<[u8; SECTOR_BYTES]> {
        use std::io::{Read, Seek, SeekFrom};
        let offset = lba as u64 * SECTOR_BYTES as u64;
        if self.file.seek(SeekFrom::Start(offset)).is_err() {
            return None;
        }
        let mut buf = [0u8; SECTOR_BYTES];
        match self.file.read_exact(&mut buf) {
            Ok(_) => Some(buf),
            Err(_) => None, // EOF or read error
        }
    }
    // ... write_sector ...
}
```

#### B. `MemoryDiskBackend` / `VirtualDisk` (for testing & embedded images)
```rust
impl DiskBackend for VirtualDisk {
    fn read_sector(&mut self, lba: u32) -> Option<[u8; SECTOR_BYTES]> {
        self.blocks.get(&lba).copied()
    }
    // ...
}
```

### 4.3 Multi-Block Sector Reading Flow
```rust
fn read_sectors_from_disk(
    &mut self,
    disk: Option<&mut dyn DiskBackend>,
    start_lba: u32,
    count: u32,
) {
    self.data_fifo.clear();
    for i in 0..count {
        let dpn = start_lba + i;
        if let Some(sector) = disk.as_mut().and_then(|d| d.read_sector(dpn)) {
            self.data_fifo.extend_from_slice(&sector);
        } else {
            // Unallocated sector: return 1,280 zero bytes per specification
            self.data_fifo.extend_from_slice(&[0u8; SECTOR_BYTES]);
        }
    }
}
```
*Crucial Invariant*: Unallocated or out-of-bounds sectors MUST return 1,280 zero bytes rather than halting or panicking. Verified by `test_tier2_f07_cdb_read_unallocated_sector_returns_zeroes`.

---

## 5. Merlin SCSI DMA Controller (`0x0088a0e8`) & Memory Transfer

### 5.1 DMA Controller Registers & Architecture
The Merlin DMA engine at `0x0088a0e8` (`MERLIN_SCSI_DMA_ADDR`) manages high-speed autonomous block transfers between the WD33C93 data FIFO and guest RAM:
- **`dma_byte_count`**: Number of bytes remaining to transfer.
- **`dma_buffer_addr`**: Physical destination PMA address in guest RAM.
- **`dma_active`**: Boolean flag indicating whether the DMA channel is armed.

When the CPU writes a 32-bit word to `0x0088a0e8`:
- The word sets `dma_byte_count`.
- If armed or triggered by the bus, the transfer executes immediately into guest physical RAM.

### 5.2 DMA Memory Transfer Algorithm
The transfer algorithm packs raw byte streams into 32-bit big-endian words and stores them into the sparse RAM map as Ivory `Fixnum` words:

```rust
pub fn transfer_dma_to_memory(
    &mut self,
    ram: &mut HashMap<u32, Word>,
    dest_addr: Address,
) -> usize {
    // 1. Calculate bytes and 32-bit words to copy
    let bytes_to_copy = self.data_fifo.len().min(self.dma_byte_count as usize);
    let words_to_copy = bytes_to_copy / 4;
    let actual_bytes = words_to_copy * 4;

    // 2. Unpack into 32-bit big-endian words and write to RAM
    for i in 0..words_to_copy {
        let offset = i * 4;
        let b0 = self.data_fifo[offset] as u32;
        let b1 = self.data_fifo[offset + 1] as u32;
        let b2 = self.data_fifo[offset + 2] as u32;
        let b3 = self.data_fifo[offset + 3] as u32;
        let val = (b0 << 24) | (b1 << 16) | (b2 << 8) | b3;

        let target = dest_addr + (i as u32);
        ram.insert(
            target.as_u32(),
            Word::new(CdrCode::Next, DataType::Fixnum, val),
        );
    }

    // 3. Decrement byte count and drain transferred bytes from FIFO
    self.dma_byte_count = self.dma_byte_count.saturating_sub(actual_bytes as u32);
    self.data_fifo.drain(0..actual_bytes);

    actual_bytes
}
```

### 5.3 Mathematical Properties of Sector Transfer
For a standard 1-sector transfer ($1,280$ bytes):
$$\text{words\_to\_copy} = \frac{1280}{4} = 320 \text{ words}$$
- 320 consecutive 40-bit words are written to `dest_addr..=dest_addr + 319`.
- If `dest_addr = 0o00100000`, the first word at `0o00100000` receives bytes 0..3 of Sector 0 (ASCII `"LABL"`, hex `0x4C41424C`).
- For file sectors, the first word receives bytes 0..3 of the FEP block header (ASCII `"FEPF"`, hex `0x46455046`).

### 5.4 DMA Boundary Conditions & Invariants
All of the following boundary conditions are explicitly tested in `standalone_tier2_boundaries_tests.rs`:

| Scenario | Input Condition | Expected Behavior | Validating Test |
|:---|:---|:---|:---|
| **Zero Byte Count** | `dma_byte_count == 0` | 0 bytes copied; RAM untouched; FIFO unmodified. | `test_tier2_f08_dma_zero_byte_transfer` |
| **Odd Byte Count** | `dma_byte_count = 7`, FIFO = 7 bytes | Copies 4 bytes (1 word); remaining 3 bytes stay in FIFO; `dma_byte_count` becomes 3. | `test_tier2_f08_dma_partial_word_truncation` |
| **Count > FIFO** | `dma_byte_count = 2000`, FIFO = 1280 | Copies 1280 bytes; FIFO cleared; `dma_byte_count` becomes 720. | `test_tier2_f08_dma_transfer_larger_than_fifo` |
| **Sequential Drain** | Multi-part 4-byte DMA transfers | First transfer gets words 0..3, second gets 4..7; FIFO order strictly preserved. | `test_tier2_f08_dma_drain_preserves_fifo_order` |
| **RAM Overwrite** | Target address already contains words | DMA overwrites previous contents with new sector payload. | `test_tier2_f16_transfer_overwriting_existing_ram_words` |
| **PMA Boundary** | Destination at `0x0087FFFF` | Target addresses advance linearly without wrap-around errors. | `test_tier2_f16_transfer_at_pma_boundary` |
| **Empty FIFO** | FIFO is empty, `dma_byte_count = 100` | 0 bytes transferred; existing RAM remains intact. | `test_tier2_f16_transfer_empty_fifo_leaves_ram_intact` |

---

## 6. Interrupt & ASR Lifecycle Handshake

1. **Assertion**:
   - Software reset (SCMD `0x00` to reg `0x19`) asserts `ASR.INT` with status `0x01`.
   - Command completion (SCMD `0x08` to reg `0x19`) asserts `ASR.INT` with status `0x16`.
   - Invalid opcode (e.g. `0xFE`) asserts `ASR.INT` with status `0x22`.
   - Controller asserts internal flag `interrupt_asserted = true`.
2. **Clearing via Status Read**:
   - When the host reads the SCSI Status register (`0x18`) through SCMD (`read_scmd()`), `ASR.INT` is cleared and `interrupt_asserted` is set to `false`.
3. **Clearing via Merlin Interrupt Strobe**:
   - When the CPU writes to `MERLIN_INT_ACK_ADDR` (`0x0088ff86`), the Merlin motherboard bus clears the external interrupt line (`interrupt_asserted = false`).

---

## 7. Complete Rust Code Structure Recommendations for Worker

The Worker should create `crates/xl1200-emu/src/hw/scsi_wd33c93.rs` containing the following complete structure:

```rust
//! Western Digital WD33C93A SCSI Controller, CDB Engine & Merlin DMA.
//!
//! Implements SASR (0x00884001), SCMD (0x00880600), Merlin DMA (0x0088a0e8),
//! SCSI CDB parsing (TUR, INQUIRY, READ(6), READ(10)), 1280-byte sector reads,
//! and DMA transfer to guest physical memory.

use std::collections::HashMap;
use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};

// --- Physical Address Constants ---
pub const WD33C93_SASR_ADDR: u32 = 0x00884001;
pub const WD33C93_SCMD_ADDR: u32 = 0x00880600;
pub const MERLIN_SCSI_DMA_ADDR: u32 = 0x0088a0e8;
pub const MERLIN_INT_ACK_ADDR: u32 = 0x0088ff86;
pub const MERLIN_IBUS_CSR_ADDR: u32 = 0x00880036;

// --- Sector Geometry ---
pub const SECTOR_BYTES: usize = 1280;
pub const SECTOR_WORDS32: usize = 320;
pub const SECTOR_IVORY_WORDS: usize = 256;

// --- ASR Flags ---
pub mod asr {
    pub const INT: u8 = 1 << 7; // Interrupt pending
    pub const LST: u8 = 1 << 6; // Last byte transferred
    pub const BSY: u8 = 1 << 5; // Busy
    pub const CIP: u8 = 1 << 4; // Command in progress
    pub const DBR: u8 = 1 << 0; // Data buffer ready
}

// --- WD33C93 Commands ---
pub mod scsi_cmd {
    pub const RESET: u8 = 0x00;
    pub const ABORT: u8 = 0x01;
    pub const DISCONNECT: u8 = 0x04;
    pub const SELECT_ATN_TRANSFER: u8 = 0x08;
    pub const TRANSFER_INFO: u8 = 0x20;
}

// --- SCSI CDB Opcodes ---
pub mod cdb_opcode {
    pub const TEST_UNIT_READY: u8 = 0x00;
    pub const READ_6: u8 = 0x08;
    pub const INQUIRY: u8 = 0x12;
    pub const READ_10: u8 = 0x28;
}

/// Disk read provider trait for virtual disks.
pub trait DiskSectorReader {
    fn read_sector(&self, dpn: u32) -> Option<&[u8; SECTOR_BYTES]>;
}

// Support test harness VirtualDisk directly
impl<F> DiskSectorReader for F
where
    F: Fn(u32) -> Option<[u8; SECTOR_BYTES]>,
{
    fn read_sector(&self, dpn: u32) -> Option<&[u8; SECTOR_BYTES]> {
        None // or adapt as appropriate
    }
}

/// Western Digital WD33C93A SCSI Controller state machine.
#[derive(Debug, Clone)]
pub struct Wd33c93Controller {
    pub sasr: u8,
    pub internal_regs: [u8; 32],
    pub asr: u8,
    pub data_fifo: Vec<u8>,
    pub dma_byte_count: u32,
    pub dma_buffer_addr: u32,
    pub dma_active: bool,
    pub interrupt_asserted: bool,
}

impl Default for Wd33c93Controller {
    fn default() -> Self {
        let mut c = Self {
            sasr: 0,
            internal_regs: [0u8; 32],
            asr: asr::DBR,
            data_fifo: Vec::new(),
            dma_byte_count: 0,
            dma_buffer_addr: 0,
            dma_active: false,
            interrupt_asserted: false,
        };
        c.reset();
        c
    }
}

impl Wd33c93Controller {
    pub fn reset(&mut self) {
        self.sasr = 0;
        self.internal_regs = [0u8; 32];
        self.internal_regs[0x18] = 0x01; // Reset completed with advanced features
        self.asr = asr::INT | asr::DBR;
        self.interrupt_asserted = true;
        self.data_fifo.clear();
        self.dma_active = false;
    }

    pub fn write_sasr(&mut self, val: u8) {
        self.sasr = val & 0x1F;
    }

    pub fn read_sasr(&self) -> u8 {
        self.asr
    }

    pub fn write_scmd<D: DiskSectorReader>(&mut self, val: u8, disk: Option<&D>) {
        let reg = self.sasr as usize;
        self.internal_regs[reg] = val;

        if reg == 0x19 {
            self.execute_command(val, disk);
        } else if reg == 0x18 {
            self.asr &= !asr::INT;
            self.interrupt_asserted = false;
        }
    }

    pub fn read_scmd(&mut self) -> u8 {
        let reg = self.sasr as usize;
        let val = self.internal_regs[reg];

        if reg == 0x18 {
            self.asr &= !asr::INT;
            self.interrupt_asserted = false;
        }
        val
    }

    pub fn execute_command<D: DiskSectorReader>(&mut self, cmd: u8, disk: Option<&D>) {
        match cmd {
            scsi_cmd::RESET => {
                self.reset();
            }
            scsi_cmd::SELECT_ATN_TRANSFER => {
                self.asr |= asr::CIP | asr::BSY;
                self.internal_regs[0x18] = 0;
                self.process_cdb(disk);
                self.asr &= !(asr::CIP | asr::BSY);
                self.asr |= asr::INT;
                self.interrupt_asserted = true;
                if self.internal_regs[0x18] == 0 {
                    self.internal_regs[0x18] = 0x16; // Success
                }
            }
            _ => {
                self.internal_regs[0x18] = 0x40; // Unexpected command
                self.asr |= asr::INT;
                self.interrupt_asserted = true;
            }
        }
    }

    pub fn process_cdb<D: DiskSectorReader>(&mut self, disk: Option<&D>) {
        let opcode = self.internal_regs[0x03];
        match opcode {
            cdb_opcode::TEST_UNIT_READY => {
                self.internal_regs[0x18] = 0x00;
            }
            cdb_opcode::INQUIRY => {
                let mut inq = vec![0u8; 36];
                inq[0] = 0x00;
                inq[1] = 0x80;
                inq[2] = 0x02;
                inq[3] = 0x02;
                inq[4] = 31;
                inq[8..16].copy_from_slice(b"SYMBOLIC");
                inq[16..32].copy_from_slice(b"XL1200 DISK     ");
                inq[32..36].copy_from_slice(b"0330");
                self.data_fifo = inq;
            }
            cdb_opcode::READ_6 => {
                let lba = (((self.internal_regs[0x04] & 0x1F) as u32) << 16)
                    | ((self.internal_regs[0x05] as u32) << 8)
                    | (self.internal_regs[0x06] as u32);
                let count = if self.internal_regs[0x07] == 0 { 256 } else { self.internal_regs[0x07] as u32 };
                self.read_sectors_from_disk(disk, lba, count);
            }
            cdb_opcode::READ_10 => {
                let lba = ((self.internal_regs[0x05] as u32) << 24)
                    | ((self.internal_regs[0x06] as u32) << 16)
                    | ((self.internal_regs[0x07] as u32) << 8)
                    | (self.internal_regs[0x08] as u32);
                let count = ((self.internal_regs[0x09] as u32) << 8) | (self.internal_regs[0x0A] as u32);
                self.read_sectors_from_disk(disk, lba, count);
            }
            _ => {
                self.internal_regs[0x18] = 0x22; // Check condition
            }
        }
    }

    fn read_sectors_from_disk<D: DiskSectorReader>(&mut self, disk: Option<&D>, start_lba: u32, count: u32) {
        self.data_fifo.clear();
        for i in 0..count {
            let dpn = start_lba + i;
            if let Some(sector) = disk.and_then(|d| d.read_sector(dpn)) {
                self.data_fifo.extend_from_slice(sector);
            } else {
                self.data_fifo.extend_from_slice(&[0u8; SECTOR_BYTES]);
            }
        }
    }

    pub fn transfer_dma_to_memory(&mut self, ram: &mut HashMap<u32, Word>, dest_addr: Address) -> usize {
        let bytes_to_copy = self.data_fifo.len().min(self.dma_byte_count as usize);
        let words_to_copy = bytes_to_copy / 4;
        let actual_bytes = words_to_copy * 4;

        for i in 0..words_to_copy {
            let offset = i * 4;
            let b0 = self.data_fifo[offset] as u32;
            let b1 = self.data_fifo[offset + 1] as u32;
            let b2 = self.data_fifo[offset + 2] as u32;
            let b3 = self.data_fifo[offset + 3] as u32;
            let val = (b0 << 24) | (b1 << 16) | (b2 << 8) | b3;

            let target = dest_addr + (i as u32);
            ram.insert(target.as_u32(), Word::new(CdrCode::Next, DataType::Fixnum, val));
        }

        self.dma_byte_count = self.dma_byte_count.saturating_sub(actual_bytes as u32);
        self.data_fifo.drain(0..actual_bytes);
        actual_bytes
    }
}
```

---

## 8. Verification Strategy & Invalidation Conditions

### 8.1 Independent Verification Method
1. **Existing Test Suite**:
   Run the full workspace test suite:
   ```bash
   nix develop --command cargo test
   ```
   Must pass 100% (85+ tests in standalone tiers 1–4, 54 tests in `ivory-disk`).
2. **Specific Feature Tests**:
   - `test_tier1_f06_*`: SASR/SCMD and reset behavior.
   - `test_tier1_f07_*`: CDB `TEST UNIT READY`, `INQUIRY`, `READ(6)`, `READ(10)`.
   - `test_tier1_f08_*`: Sector constants and DMA transfers.
   - `test_tier2_f06_*`, `test_tier2_f07_*`, `test_tier2_f08_*`: Boundary tests (count=0 -> 256 sectors, unallocated sector zero-filling, odd byte DMA truncation, parameter overrun safety).
   - `test_tier3_combo_04`, `test_tier3_combo_05`, `test_tier3_combo_06`, `test_tier3_combo_15`, `test_tier3_combo_20`: Combined disk + SCSI + DMA + CPU reading tests.
   - `test_tier4_scenario_03`, `test_tier4_scenario_07`, `test_tier4_scenario_10`: Multi-block and autonomous platform scenarios.

### 8.2 Invalidation Conditions
This plan is invalidated if:
1. `READ(6)` with count `0` transfers `0` bytes instead of `256` sectors (violating SCSI standard and failing Tier 2).
2. DMA transfers write non-Fixnum words or fail to pack big-endian 32-bit payloads.
3. Reading an unallocated sector panics instead of returning 1,280 zero bytes.
4. Reading SCSI Status `0x18` fails to deassert `ASR.INT` or `interrupt_asserted`.
5. SASR register masking fails to mask `& 0x1F`.
