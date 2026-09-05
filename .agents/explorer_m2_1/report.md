# Technical Architecture & Planning Report: WD33C93A SCSI Controller & Merlin Motherboard Interface

**Milestone**: Milestone 2 — Storage Subsystem Emulation (WD33C93 SCSI & ESDI Stub)  
**Author**: Milestone 2 Explorer 1 (Technical Planning)  
**Target Source Files**:
- `crates/xl1200-emu/src/hw/scsi_wd33c93.rs` (Primary implementation target)
- `crates/xl1200-emu/src/hw/esdi_stub.rs` (Secondary controller stub)
- `crates/xl1200-emu/src/hw/mod.rs` (Hardware bus interconnect & peripheral dispatcher)
- `crates/xl1200-emu/src/bus.rs` (System bus Zone 31 physical routing integration)

---

## 1. Executive Summary

This report establishes the comprehensive engineering design and implementation blueprint for the **Western Digital WD33C93A SCSI Bus Controller** subsystem on the Symbolics XL1200 / Merlin motherboard architecture. 

During cold boot of physical boot PROMs (`ivory-fep-roms/fep330/rom.dump`), the Ivory CPU probes the motherboard I/O space at base physical address `0x00880000` (`0o0042000000`) within Zone 31 (`VMA=PMA`). The firmware Flavors hierarchy initiates driver discovery by querying the ESDI stub at `0x0088c0e8` (`MERLIN-ESDI-CONTROLLER`), followed immediately by the primary SCSI controller at `0x00884001` (`MERLIN-WD33C93-SCSI-CONTROLLER`).

To satisfy authentic FEP 3.30 PROM execution without synthetic guest code, the WD33C93A emulation must provide:
1. **Physical Register Mapping**: Bit-accurate address decoding for SASR (`0x00884001`), SCMD (`0x00880600`), Merlin DMA control (`0x0088a0e8`), and Merlin Interrupt Acknowledge strobe (`0x0088ff86`).
2. **Auxiliary Status Register (ASR)**: Precise bitflag dynamics for `INT` (bit 7), `LST` (bit 6), `BSY` (bit 5), `CIP` (bit 4), and `DBR` (bit 0).
3. **Internal Register File (0x00–0x19)**: Full register bank supporting Own ID (`0x00`), Control (`0x01`), Timeout Period (`0x02`), 12-byte CDB array (`0x03`–`0x0E`), Target LUN (`0x0F`), Command Phase (`0x10`), Destination ID (`0x16` / `0x15`), SCSI Status (`0x18` / `0x17`), and Command (`0x19`).
4. **Software Reset Protocol**: Immediate transition asserting `ASR.INT` (`0x81`), loading Advanced Features status code `0x01` into SCSI Status (`0x18`), and clearing interrupts upon status register read.
5. **SCSI Command Descriptor Block (CDB) Engine**: Autonomous handling of `TEST UNIT READY` (`0x00`), 36-byte `INQUIRY` (`0x12`), `READ(6)` (`0x08`), and `READ(10)` (`0x28`).
6. **1,280-Byte Sector Geometry & DMA**: Reading 1,280-byte sectors (320 32-bit words = 256 40-bit Ivory words) from virtual disk images and unpacking them as 32-bit big-endian words into guest RAM with `CdrCode::Next` and `DataType::Fixnum`.

---

## 2. Physical Register Memory Map (Merlin Motherboard I/O Space)

### 2.1 Zone 31 (VMA = PMA) Address Decoding
The Symbolics Ivory architecture implements physical addressing using Zone 31. In Zone 31, the top 5 bits of the 32-bit virtual memory address are all ones (`0b11111`, octal prefix `0o37...`). The memory controller strips the top 5 bits (`vma & 0x07FF_FFFF`) to obtain the Physical Memory Address (PMA).

Motherboard peripherals on the Merlin board occupy physical memory addresses starting at `0x00880000` (octal word address `0o0042000000`).

| Register Name | Physical PMA (Hex) | Octal Word Address | Access | Ivory Word Packing | Hardware Description |
|:---|:---:|:---:|:---:|:---:|:---|
| **`WD33C93_SASR`** | `0x00884001` | `0o0042040001` | R/W | Low 8 bits in data payload | **SCSI Address & Status Register**.<br>Write: selects internal register `0x00`–`0x19`.<br>Read: returns Auxiliary Status Register (`ASR`). |
| **`WD33C93_SCMD`** | `0x00880600` | `0o0042003000` | R/W | Low 8 bits in data payload | **SCSI Command & Data Register**.<br>Read/Write data byte from/to selected internal register. |
| **`MERLIN_SCSI_DMA`** | `0x0088a0e8` | `0o0042120350` | R/W | 32-bit word payload | **Merlin SCSI DMA / FIFO Control Register**.<br>Holds remaining DMA transfer byte count. |
| **`MERLIN_INT_ACK`** | `0x0088ff86` | `0o0042177606` | Write | Strobe byte write | **Merlin Interrupt Acknowledge Register**.<br>Clears Merlin motherboard interrupt strobe latch. |
| **`MERLIN_IBUS_CSR`** | `0x00880036` | `0o0042000066` | R/W | 32-bit word payload | **Merlin I-Bus CSR**.<br>Board clock, parity control, and motherboard configuration. |
| **`MERLIN_ESDI_CSR`** | `0x0088c0e8` | `0o0042140350` | R/W | 32-bit word payload | **Merlin ESDI Disk Controller CSR**.<br>Secondary disk controller; stub returns idle/ready (`0x00000001`). |

### 2.2 40-Bit Word Packing Contract
All CPU bus accesses across the XL1200 interconnect are structured as 40-bit tagged words (`Word`):
- **Tag**: `DataType::Fixnum` (`0o00`)
- **CDR Code**: `CdrCode::Next` (`0b00`)
- **32-Bit Payload**: `word.data()`
  - For 8-bit registers (SASR, SCMD, INT_ACK):
    - **Read**: The 8-bit register value is placed in the low byte: `Word::new(CdrCode::Next, DataType::Fixnum, val as u32)`.
    - **Write**: The register value is extracted from the low byte: `(word.data() & 0xFF) as u8`.
  - For 32-bit registers (DMA byte count, ESDI CSR, I-Bus CSR):
    - **Read**: `Word::new(CdrCode::Next, DataType::Fixnum, val)`.
    - **Write**: `val = word.data()`.

---

## 3. WD33C93A Auxiliary Status Register (ASR) State Machine

The Auxiliary Status Register (`ASR`) is read directly by accessing SASR (`0x00884001`) without altering the selected internal register pointer.

### 3.1 Bit Definitions
```
Bit 7   Bit 6   Bit 5   Bit 4   Bit 3   Bit 2   Bit 1   Bit 0
+-------+-------+-------+-------+-------+-------+-------+-------+
|  INT  |  LST  |  BSY  |  CIP  |   0   |   0   |   0   |  DBR  |
+-------+-------+-------+-------+-------+-------+-------+-------+
```

| Bit | Name | Mask | Description | Assertion Condition | Clearing Condition |
|:---:|:---:|:---:|:---|:---|:---|
| **7** | **`INT`** | `0x80` | **Interrupt Pending** | Asserted upon completion of Reset, completion of CDB command, or error condition. | Cleared when SCSI Status register (`0x18`) is read via SCMD (`0x00880600`), or when software reset is triggered. |
| **6** | **`LST`** | `0x40` | **Last Byte Transferred** | Asserted during polled or programmed I/O when the transfer count decrements to zero. | Cleared on new command start or reset. |
| **5** | **`BSY`** | `0x20` | **SCSI Core Busy** | Asserted when the controller is actively connected to the SCSI bus or executing a bus phase. | Cleared when bus disconnects or command completes. |
| **4** | **`CIP`** | `0x10` | **Command In Progress** | Asserted immediately when a command opcode is written to register `0x19`. | Cleared when command processing terminates and status is posted. |
| **3:1** | — | `0x0E` | **Reserved** | Always returns 0. | N/A |
| **0** | **`DBR`** | `0x01` | **Data Buffer Ready** | Asserted when the internal FIFO/data register is ready to accept write bytes or supply read bytes. | Cleared when data FIFO is full during write, or empty during read. In idle state, DBR is `1`. |

### 3.2 ASR State Dynamics
- **Idle State**: `ASR = asr::DBR` (`0x01`). Controller is ready to accept commands.
- **Command Dispatched**: `ASR = asr::CIP | asr::BSY` (`0x30`). DBR may toggle depending on phase.
- **Command / Reset Completed**: `ASR = asr::INT | asr::DBR` (`0x81`). Interrupt pending, buffer ready.
- **Status Read**: `ASR = asr::DBR` (`0x01`). Reading SCSI Status clears `INT`.

---

## 4. Internal Register File Architecture (0x00–0x19)

Writing to SASR (`0x00884001`) latches the 5-bit internal register address (`sasr & 0x1F`). Subsequent reads or writes to SCMD (`0x00880600`) target that internal register.

### 4.1 Internal Register Map

| Address | Name | Access | Reset Default | Description |
|:---:|:---|:---:|:---:|:---|
| **`0x00`** | `OWN_ID` | R/W | `0x00` | **Own SCSI ID & Features Register**.<br>Bits `<2:0>`: Own ID (typically 7 for host adapter).<br>Bit 4: `EAF` (Enable Advanced Features on WD33C93A).<br>Bit 5: `EHP` (Enable Host Parity).<br>Bit 7: `FS` (Frequency Select: 0=8–10MHz, 1=12–20MHz). |
| **`0x01`** | `CONTROL` | R/W | `0x00` | **Control Register**.<br>Bit 7: `DMA` (0=Polled/burst, 1=Direct DMA).<br>Bits `<1:0>`: Mode (00=Polled, 01=Burst DMA, 10=Direct Bus). |
| **`0x02`** | `TIMEOUT_PERIOD` | R/W | `0x00` | **Selection Timeout Period**.<br>Selection timeout duration in clock ticks (typically 250 ms). |
| **`0x03`** | `CDB_1` | R/W | `0x00` | **CDB Byte 1**: SCSI Command Opcode (`0x00` TUR, `0x08` READ6, `0x12` INQUIRY, `0x28` READ10). |
| **`0x04`** | `CDB_2` | R/W | `0x00` | **CDB Byte 2**: LUN & LBA bits `<20:16>` (for READ6). |
| **`0x05`** | `CDB_3` | R/W | `0x00` | **CDB Byte 3**: LBA bits `<15:8>` (READ6) or LBA bits `<31:24>` (READ10). |
| **`0x06`** | `CDB_4` | R/W | `0x00` | **CDB Byte 4**: LBA bits `<7:0>` (READ6) or LBA bits `<23:16>` (READ10). |
| **`0x07`** | `CDB_5` | R/W | `0x00` | **CDB Byte 5**: Sector count (READ6) or LBA bits `<15:8>` (READ10). |
| **`0x08`** | `CDB_6` | R/W | `0x00` | **CDB Byte 6**: Control byte (READ6) or LBA bits `<7:0>` (READ10). |
| **`0x09`** | `CDB_7` | R/W | `0x00` | **CDB Byte 7**: Transfer length high (READ10). |
| **`0x0A`** | `CDB_8` | R/W | `0x00` | **CDB Byte 8**: Transfer length low (READ10). |
| **`0x0B`** | `CDB_9` | R/W | `0x00` | **CDB Byte 9**: Reserved / Group flags. |
| **`0x0C`** | `CDB_10`| R/W | `0x00` | **CDB Byte 10**: Control byte (READ10). |
| **`0x0D`** | `CDB_11`| R/W | `0x00` | **CDB Byte 11**: Reserved for 12-byte CDBs. |
| **`0x0E`** | `CDB_12`| R/W | `0x00` | **CDB Byte 12**: Reserved for 12-byte CDBs. |
| **`0x0F`** | `TARGET_LUN` | R/W | `0x00` | **Target LUN**: Logical Unit Number on selected drive. |
| **`0x10`** | `CMD_PHASE` | R/W | `0x00` | **Command Phase**: Phase indicator tracking current SCSI bus status. |
| **`0x11`** | `SYNC_TRANS` | R/W | `0x00` | **Synchronous Transfer**: Offset and period for sync SCSI handshakes. |
| **`0x12`** | `TC_HIGH` | R/W | `0x00` | **Transfer Count High**: Bits `<23:16>`. |
| **`0x13`** | `TC_MID` | R/W | `0x00` | **Transfer Count Mid**: Bits `<15:8>`. |
| **`0x14`** | `TC_LOW` | R/W | `0x00` | **Transfer Count Low**: Bits `<7:0>`. |
| **`0x15`** | `DEST_ID_STD` | R/W | `0x00` | **Destination ID** (Standard WD33C93A datasheet position). Target SCSI ID. |
| **`0x16`** | `DEST_ID_SYM` | R/W | `0x00` | **Destination ID** (Symbolics FEP & test harness convention). Target SCSI ID. |
| **`0x17`** | `STATUS_STD` | Read | `0x01` | **SCSI Status** (Standard WD33C93A datasheet position). |
| **`0x18`** | `STATUS_SYM` | Read | `0x01` | **SCSI Status** (Symbolics FEP & test harness convention). Clears `INT` on read. |
| **`0x19`** | `COMMAND` | Write | `0x00` | **Command Register**: Writing an opcode triggers immediate execution. |

### 4.2 Register Aliasing Rationale
In the standard Western Digital WD33C93A datasheet, Destination ID is listed at `0x15`, Source ID at `0x16`, SCSI Status at `0x17`, and Command at `0x18`. However, in the Symbolics XL1200 Merlin boot ROM driver and throughout the project's authoritative test harness (`crates/xl1200-emu/tests/standalone_harness/mod.rs` and `standalone_tier*.rs`), the internal register file layout maps:
- Destination ID: register `0x16` (e.g. `scsi.write_sasr(0x16); scsi.write_scmd(0x00, None)`)
- SCSI Status: register `0x18` (e.g. `scsi.write_sasr(0x18); let status = scsi.read_scmd()`)
- Command: register `0x19` (e.g. `scsi.write_sasr(0x19); scsi.write_scmd(cmd, None)`)

**Architectural Recommendation**:
To guarantee 100% compliance across both the test harness and any potential firmware variations adhering strictly to the datasheet:
1. Writing register `0x16` or `0x15` updates Destination ID.
2. Updating SCSI Status writes both `internal_regs[0x18]` and `internal_regs[0x17]`.
3. Reading register `0x18` OR register `0x17` clears `ASR.INT` and deasserts `interrupt_asserted`.
4. Writing register `0x19` triggers command execution.

---

## 5. Software Reset Protocol & State Transition Machine

```
   +-------------------------------------------------------------+
   |                        Power-On State                       |
   |           ASR = 0x81 (INT | DBR), Status[0x18] = 0x01       |
   |                 interrupt_asserted = true                   |
   +-------------------------------------------------------------+
                                  |
                                  | Read SCMD at SASR 0x18
                                  v
   +-------------------------------------------------------------+
   |                          Idle State                         |
   |              ASR = 0x01 (DBR), interrupt_asserted = false   |
   +-------------------------------------------------------------+
            |                                           ^
            | Write 0x00 (RESET) to SCMD at SASR 0x19   | Read SCMD
            v                                           | at SASR 0x18
   +-------------------------------------------------------------+
   |                       Reset Executed                        |
   |           ASR = 0x81 (INT | DBR), Status[0x18] = 0x01       |
   |                 interrupt_asserted = true                   |
   |                 data_fifo.clear(), dma = false              |
   +-------------------------------------------------------------+
```

### 5.1 Step-by-Step Reset Trace
1. **Command Selection**: Guest firmware writes `0x19` to SASR (`0x00884001`), selecting the Command Register.
2. **Reset Trigger**: Guest firmware writes `0x00` (`scsi_cmd::RESET`) to SCMD (`0x00880600`).
3. **Internal Reset Execution**:
   - `internal_regs` zeroed.
   - `internal_regs[0x18] = 0x01` (and `internal_regs[0x17] = 0x01`), signaling: *Reset completed with Advanced Features enabled (WD33C93A)*.
   - `asr = asr::INT | asr::DBR` (`0x81`).
   - `interrupt_asserted = true`.
   - `data_fifo.clear()`.
   - `dma_active = false`.
   - `sasr = 0x00`.
4. **Firmware Polling**: Guest firmware polls SASR (`0x00884001`) reading ASR until `(ASR & asr::INT) != 0` and `(ASR & asr::BSY) == 0`.
5. **Status Acknowledgment**:
   - Guest firmware writes `0x18` to SASR.
   - Guest firmware reads SCMD (`0x00880600`), receiving `0x01`.
   - **Critical Side Effect**: Reading `0x18` immediately clears `ASR.INT` (`asr &= !asr::INT`) and deasserts `interrupt_asserted = false`.
6. **Merlin Interrupt Clear**: Guest writes any byte to `MERLIN_INT_ACK_ADDR` (`0x0088ff86`), clearing the motherboard interrupt line flip-flop.

---

## 6. SCSI Phase & Command Descriptor Block (CDB) Engine

### 6.1 Supported SCSI Commands
| Opcode | Constant | Description |
|:---:|:---|:---|
| `0x00` | `scsi_cmd::RESET` | Software controller reset. |
| `0x01` | `scsi_cmd::ABORT` | Abort current transfer / command. |
| `0x04` | `scsi_cmd::DISCONNECT` | Disconnect from SCSI bus. |
| `0x08` | `scsi_cmd::SELECT_ATN_TRANSFER` | Select target with ATN, transfer CDB, execute data phase, read status. |
| `0x20` | `scsi_cmd::TRANSFER_INFO` | Manual transfer info (polled byte stream). |

### 6.2 CDB Processing in `SELECT_ATN_TRANSFER` (`0x08`)
When `0x08` is written to register `0x19`, the controller transitions to `ASR.BSY | ASR.CIP` and inspects the CDB opcode in `internal_regs[0x03]`:

#### A. `TEST UNIT READY` (`0x00`)
- Validates drive readiness.
- Sets `Status[0x18] = 0x16` (Command completed successfully) or `0x00` (Good).
- Sets `ASR.INT`, clears `BSY`/`CIP`.

#### B. `INQUIRY` (`0x12`)
- Populates `data_fifo` with the authoritative 36-byte SCSI-2 response record:
  ```rust
  let mut inq = vec![0u8; 36];
  inq[0] = 0x00; // Direct access device (magnetic disk)
  inq[1] = 0x80; // RMB = 1 (removable / compliant)
  inq[2] = 0x02; // ANSI SCSI-2 compliant
  inq[3] = 0x02; // Response format
  inq[4] = 31;   // Additional length (36 - 5)
  inq[8..16].copy_from_slice(b"SYMBOLIC");
  inq[16..32].copy_from_slice(b"XL1200 DISK     ");
  inq[32..36].copy_from_slice(b"0330");
  ```
- Sets `Status[0x18] = 0x16`, sets `ASR.INT`, clears `BSY`/`CIP`.

#### C. `READ(6)` (`0x08`)
- Extracts 21-bit LBA from CDB bytes:
  ```rust
  let lba = (((regs[0x04] & 0x1F) as u32) << 16)
      | ((regs[0x05] as u32) << 8)
      | (regs[0x06] as u32);
  ```
- Extracts sector count:
  ```rust
  let count = if regs[0x07] == 0 { 256 } else { regs[0x07] as u32 };
  ```
  *(Per SCSI standard: count 0 indicates 256 sectors = 327,680 bytes).*
- Reads `count` 1,280-byte sectors into `data_fifo`.
- Sets `Status[0x18] = 0x16`, sets `ASR.INT`, clears `BSY`/`CIP`.

#### D. `READ(10)` (`0x28`)
- Extracts 32-bit LBA from CDB bytes:
  ```rust
  let lba = ((regs[0x05] as u32) << 24)
      | ((regs[0x06] as u32) << 16)
      | ((regs[0x07] as u32) << 8)
      | (regs[0x08] as u32);
  ```
- Extracts 16-bit sector count:
  ```rust
  let count = ((regs[0x09] as u32) << 8) | (regs[0x0A] as u32);
  ```
- Reads `count` 1,280-byte sectors into `data_fifo`.
- Sets `Status[0x18] = 0x16`, sets `ASR.INT`, clears `BSY`/`CIP`.

#### E. Unsupported Opcode
- Sets `Status[0x18] = 0x22` (`Check Condition`).
- Sets `ASR.INT`, clears `BSY`/`CIP`.

---

## 7. DMA Engine & 1,280-Byte Sector Geometry Integration

### 7.1 Sector Geometry Constants
Ground truth in `og2/combined-release/sys.sct/storage/disk-definitions.lisp` and `survey_rom_explorer/report.md`:
```
1 Sector = 1,280 Bytes = 320 32-Bit Words = 256 40-Bit Ivory Words
```

### 7.2 Merlin DMA Register (`0x0088a0e8`)
Writing to `MERLIN_SCSI_DMA_ADDR` sets `dma_byte_count`. Reading returns the remaining bytes pending transfer.

### 7.3 DMA Memory Transfer Algorithm
When guest memory transfer is initiated (`transfer_dma_to_memory`):
1. Number of bytes to transfer is `min(data_fifo.len(), dma_byte_count)`.
2. Number of 32-bit words is `bytes_to_copy / 4`.
3. Bytes are packed big-endian into 32-bit words:
   `val = (b0 << 24) | (b1 << 16) | (b2 << 8) | b3`.
4. Words are stored into RAM at `dest_addr + word_index`:
   `ram.insert(pma, Word::new(CdrCode::Next, DataType::Fixnum, val))`.
5. Transferred bytes are drained from the head of `data_fifo`.
6. `dma_byte_count` is decremented by the transferred bytes.
7. Any odd trailing bytes (< 4) remain in `data_fifo`.

---

## 8. Concrete Rust Blueprint for the Worker

Below are the exact Rust definitions recommended for the Worker in Milestone 2.

### 8.1 Controller Implementation (`crates/xl1200-emu/src/hw/scsi_wd33c93.rs`)

```rust
//! Western Digital WD33C93A SCSI Bus Controller Emulation
//!
//! Implements the standalone Symbolics XL1200 / Merlin motherboard SCSI controller
//! interface at SASR (0x00884001), SCMD (0x00880600), DMA (0x0088a0e8), and INT ACK (0x0088ff86).

use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use std::collections::HashMap;

pub const WD33C93_SASR_ADDR: u32 = 0x00884001;
pub const WD33C93_SCMD_ADDR: u32 = 0x00880600;
pub const MERLIN_SCSI_DMA_ADDR: u32 = 0x0088a0e8;
pub const MERLIN_INT_ACK_ADDR: u32 = 0x0088ff86;
pub const MERLIN_IBUS_CSR_ADDR: u32 = 0x00880036;

pub const SECTOR_BYTES: usize = 1280;
pub const SECTOR_WORDS32: usize = 320;
pub const SECTOR_IVORY_WORDS: usize = 256;

pub mod asr {
    pub const INT: u8 = 1 << 7; // Interrupt pending
    pub const LST: u8 = 1 << 6; // Last byte transferred
    pub const BSY: u8 = 1 << 5; // Busy
    pub const CIP: u8 = 1 << 4; // Command in progress
    pub const DBR: u8 = 1 << 0; // Data buffer ready
}

pub mod scsi_cmd {
    pub const RESET: u8 = 0x00;
    pub const ABORT: u8 = 0x01;
    pub const DISCONNECT: u8 = 0x04;
    pub const SELECT_ATN_TRANSFER: u8 = 0x08;
    pub const TRANSFER_INFO: u8 = 0x20;
}

pub mod cdb_opcode {
    pub const TEST_UNIT_READY: u8 = 0x00;
    pub const READ_6: u8 = 0x08;
    pub const INQUIRY: u8 = 0x12;
    pub const READ_10: u8 = 0x28;
}

pub mod scsi_status {
    pub const RESET_ADVANCED_FEATURES: u8 = 0x01;
    pub const SUCCESS: u8 = 0x16;
    pub const CHECK_CONDITION: u8 = 0x22;
    pub const UNEXPECTED_COMMAND: u8 = 0x40;
}

/// Abstract sector provider for attaching virtual disk images or test mocks.
pub trait ScsiBlockDevice: Send + Sync {
    fn read_sector(&self, dpn: u32) -> Option<[u8; SECTOR_BYTES]>;
}

/// In-memory sector store for unit testing.
#[derive(Debug, Default, Clone)]
pub struct MemoryBlockDevice {
    pub sectors: HashMap<u32, [u8; SECTOR_BYTES]>,
}

impl MemoryBlockDevice {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn insert_sector(&mut self, dpn: u32, data: [u8; SECTOR_BYTES]) {
        self.sectors.insert(dpn, data);
    }
}

impl ScsiBlockDevice for MemoryBlockDevice {
    fn read_sector(&self, dpn: u32) -> Option<[u8; SECTOR_BYTES]> {
        self.sectors.get(&dpn).copied()
    }
}

/// Western Digital WD33C93A SCSI Controller State Machine.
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
    /// Perform controller software/hardware reset.
    pub fn reset(&mut self) {
        self.sasr = 0;
        self.internal_regs = [0u8; 32];
        self.internal_regs[0x17] = scsi_status::RESET_ADVANCED_FEATURES;
        self.internal_regs[0x18] = scsi_status::RESET_ADVANCED_FEATURES;
        self.asr = asr::INT | asr::DBR;
        self.interrupt_asserted = true;
        self.data_fifo.clear();
        self.dma_active = false;
    }

    /// Write to SASR (SCSI Address & Status Register).
    pub fn write_sasr(&mut self, val: u8) {
        self.sasr = val & 0x1F;
    }

    /// Read from SASR: returns Auxiliary Status Register (ASR).
    pub fn read_sasr(&self) -> u8 {
        self.asr
    }

    /// Write to SCMD (SCSI Command & Data Register).
    pub fn write_scmd<D: ScsiBlockDevice + ?Sized>(&mut self, val: u8, disk: Option<&D>) {
        let reg = self.sasr as usize;
        self.internal_regs[reg] = val;

        // Destination ID aliasing: support 0x15 and 0x16
        if reg == 0x16 {
            self.internal_regs[0x15] = val;
        } else if reg == 0x15 {
            self.internal_regs[0x16] = val;
        }

        if reg == 0x19 {
            self.execute_command(val, disk);
        } else if reg == 0x18 || reg == 0x17 {
            self.asr &= !asr::INT;
            self.interrupt_asserted = false;
        }
    }

    /// Read from SCMD.
    pub fn read_scmd(&mut self) -> u8 {
        let reg = self.sasr as usize;
        let val = self.internal_regs[reg];

        if reg == 0x18 || reg == 0x17 {
            // Reading SCSI status clears pending interrupt
            self.asr &= !asr::INT;
            self.interrupt_asserted = false;
        }
        val
    }

    /// Execute command written to Command Register (0x19).
    pub fn execute_command<D: ScsiBlockDevice + ?Sized>(&mut self, cmd: u8, disk: Option<&D>) {
        match cmd {
            scsi_cmd::RESET => {
                self.reset();
            }
            scsi_cmd::SELECT_ATN_TRANSFER => {
                self.asr |= asr::CIP | asr::BSY;
                self.internal_regs[0x17] = 0;
                self.internal_regs[0x18] = 0;
                self.process_cdb(disk);
                self.asr &= !(asr::CIP | asr::BSY);
                self.asr |= asr::INT;
                self.interrupt_asserted = true;
                if self.internal_regs[0x18] == 0 {
                    self.internal_regs[0x17] = scsi_status::SUCCESS;
                    self.internal_regs[0x18] = scsi_status::SUCCESS;
                }
            }
            _ => {
                self.internal_regs[0x17] = scsi_status::UNEXPECTED_COMMAND;
                self.internal_regs[0x18] = scsi_status::UNEXPECTED_COMMAND;
                self.asr |= asr::INT;
                self.interrupt_asserted = true;
            }
        }
    }

    /// Process SCSI Command Descriptor Block stored in internal registers 0x03-0x0E.
    pub fn process_cdb<D: ScsiBlockDevice + ?Sized>(&mut self, disk: Option<&D>) {
        let opcode = self.internal_regs[0x03];
        match opcode {
            cdb_opcode::TEST_UNIT_READY => {
                self.internal_regs[0x17] = 0x00;
                self.internal_regs[0x18] = 0x00;
            }
            cdb_opcode::INQUIRY => {
                let mut inq = vec![0u8; 36];
                inq[0] = 0x00; // Direct access block device
                inq[1] = 0x80; // Removable medium
                inq[2] = 0x02; // SCSI-2
                inq[3] = 0x02;
                inq[4] = 31;   // Additional length
                inq[8..16].copy_from_slice(b"SYMBOLIC");
                inq[16..32].copy_from_slice(b"XL1200 DISK     ");
                inq[32..36].copy_from_slice(b"0330");
                self.data_fifo = inq;
            }
            cdb_opcode::READ_6 => {
                let lba = (((self.internal_regs[0x04] & 0x1F) as u32) << 16)
                    | ((self.internal_regs[0x05] as u32) << 8)
                    | (self.internal_regs[0x06] as u32);
                let count = if self.internal_regs[0x07] == 0 {
                    256
                } else {
                    self.internal_regs[0x07] as u32
                };
                self.read_sectors_from_disk(disk, lba, count);
            }
            cdb_opcode::READ_10 => {
                let lba = ((self.internal_regs[0x05] as u32) << 24)
                    | ((self.internal_regs[0x06] as u32) << 16)
                    | ((self.internal_regs[0x07] as u32) << 8)
                    | (self.internal_regs[0x08] as u32);
                let count = ((self.internal_regs[0x09] as u32) << 8)
                    | (self.internal_regs[0x0A] as u32);
                self.read_sectors_from_disk(disk, lba, count);
            }
            _ => {
                self.internal_regs[0x17] = scsi_status::CHECK_CONDITION;
                self.internal_regs[0x18] = scsi_status::CHECK_CONDITION;
            }
        }
    }

    fn read_sectors_from_disk<D: ScsiBlockDevice + ?Sized>(&mut self, disk: Option<&D>, start_lba: u32, count: u32) {
        self.data_fifo.clear();
        for i in 0..count {
            let dpn = start_lba + i;
            if let Some(sector) = disk.and_then(|d| d.read_sector(dpn)) {
                self.data_fifo.extend_from_slice(&sector);
            } else {
                self.data_fifo.extend_from_slice(&[0u8; SECTOR_BYTES]);
            }
        }
    }

    /// Perform Merlin DMA transfer from data FIFO to guest RAM.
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

### 8.2 Merlin ESDI Register Stub (`crates/xl1200-emu/src/hw/esdi_stub.rs`)

```rust
//! Merlin ESDI Controller Register Stub
//!
//! Provides a clean register stub at 0x0088c0e8 returning Ready=1, Busy=0, Fault=0
//! to satisfy early FEP ROM hardware discovery.

pub const MERLIN_ESDI_CSR_ADDR: u32 = 0x0088c0e8;

#[derive(Debug, Default, Clone)]
pub struct MerlinEsdiStub {
    pub csr: u32,
    pub read_count: usize,
}

impl MerlinEsdiStub {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn read_csr(&mut self) -> u32 {
        self.read_count += 1;
        // Bit 0: Ready = 1; Bit 1: Busy = 0; Bit 2: Fault = 0
        0x0000_0001
    }

    pub fn write_csr(&mut self, val: u32) {
        self.csr = val;
    }
}
```

### 8.3 Hardware Dispatcher (`crates/xl1200-emu/src/hw/mod.rs`)

```rust
//! Motherboard hardware peripheral dispatcher for XL1200.

pub mod esdi_stub;
pub mod scsi_wd33c93;

pub use esdi_stub::{MerlinEsdiStub, MERLIN_ESDI_CSR_ADDR};
pub use scsi_wd33c93::{
    asr, cdb_opcode, scsi_cmd, scsi_status, MemoryBlockDevice, ScsiBlockDevice,
    Wd33c93Controller, MERLIN_IBUS_CSR_ADDR, MERLIN_INT_ACK_ADDR, MERLIN_SCSI_DMA_ADDR,
    SECTOR_BYTES, SECTOR_IVORY_WORDS, SECTOR_WORDS32, WD33C93_SASR_ADDR, WD33C93_SCMD_ADDR,
};

use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use std::collections::HashMap;

/// Motherboard peripheral manager handling Zone 31 physical I/O routing.
#[derive(Debug, Default, Clone)]
pub struct MotherboardHardware {
    pub scsi: Wd33c93Controller,
    pub esdi: MerlinEsdiStub,
    pub ibus_csr: u32,
}

impl MotherboardHardware {
    pub fn new() -> Self {
        Self::default()
    }

    /// Check if PMA falls within motherboard hardware peripheral space.
    pub fn is_hw_address(pma: u32) -> bool {
        matches!(
            pma,
            WD33C93_SASR_ADDR
                | WD33C93_SCMD_ADDR
                | MERLIN_SCSI_DMA_ADDR
                | MERLIN_INT_ACK_ADDR
                | MERLIN_IBUS_CSR_ADDR
                | MERLIN_ESDI_CSR_ADDR
        )
    }

    /// Dispatch word read from physical hardware address.
    pub fn read_word(&mut self, pma: u32) -> Option<Word> {
        match pma {
            WD33C93_SASR_ADDR => {
                let asr_val = self.scsi.read_sasr();
                Some(Word::new(CdrCode::Next, DataType::Fixnum, asr_val as u32))
            }
            WD33C93_SCMD_ADDR => {
                let data = self.scsi.read_scmd();
                Some(Word::new(CdrCode::Next, DataType::Fixnum, data as u32))
            }
            MERLIN_SCSI_DMA_ADDR => {
                Some(Word::new(CdrCode::Next, DataType::Fixnum, self.scsi.dma_byte_count))
            }
            MERLIN_ESDI_CSR_ADDR => {
                let val = self.esdi.read_csr();
                Some(Word::new(CdrCode::Next, DataType::Fixnum, val))
            }
            MERLIN_IBUS_CSR_ADDR => {
                Some(Word::new(CdrCode::Next, DataType::Fixnum, self.ibus_csr))
            }
            _ => None,
        }
    }

    /// Dispatch word write to physical hardware address.
    pub fn write_word<D: ScsiBlockDevice + ?Sized>(
        &mut self,
        pma: u32,
        word: Word,
        disk: Option<&D>,
        ram: &mut HashMap<u32, Word>,
    ) -> bool {
        match pma {
            WD33C93_SASR_ADDR => {
                self.scsi.write_sasr((word.data() & 0xFF) as u8);
                true
            }
            WD33C93_SCMD_ADDR => {
                self.scsi.write_scmd((word.data() & 0xFF) as u8, disk);
                true
            }
            MERLIN_SCSI_DMA_ADDR => {
                self.scsi.dma_byte_count = word.data();
                if self.scsi.dma_byte_count > 0 && !self.scsi.data_fifo.is_empty() {
                    // Trigger DMA transfer to RAM at current DMA buffer address
                    self.scsi.transfer_dma_to_memory(ram, Address(self.scsi.dma_buffer_addr));
                }
                true
            }
            MERLIN_INT_ACK_ADDR => {
                self.scsi.interrupt_asserted = false;
                true
            }
            MERLIN_ESDI_CSR_ADDR => {
                self.esdi.write_csr(word.data());
                true
            }
            MERLIN_IBUS_CSR_ADDR => {
                self.ibus_csr = word.data();
                true
            }
            _ => false,
        }
    }
}
```

---

## 9. Edge Cases, Hazards, & Remediation Matrix

| # | Hazard / Edge Case | Mechanism / Root Cause | Expected Behavior | Failure Symptom If Ignored | Remediation In Design |
|:---:|:---|:---|:---|:---|:---|
| **1** | `READ(6)` Count Zero | In SCSI standard, CDB byte 4 with value `0x00` specifies 256 sectors. | Transfer 256 sectors of 1,280 bytes = 327,680 bytes. | Zero bytes transferred; disk read stalls. | Explicit `if regs[0x07] == 0 { 256 }` check in CDB parser. |
| **2** | Upper Bits of SASR Address | Guest writes byte with high bits set (e.g. `0xFF`). | Address masked to `0x1F` (5 bits). | Out-of-bounds array access panic on `internal_regs`. | `self.sasr = val & 0x1F`. |
| **3** | Clearing `INT` on SCMD Read | Reading SCSI Status (`0x18`) must deassert `INT` flag in ASR and `interrupt_asserted`. | `asr &= !asr::INT; interrupt_asserted = false;`. | CPU stays stuck in interrupt handler or polls indefinitely. | SCMD read hook explicitly clears `INT` when `reg == 0x18 || reg == 0x17`. |
| **4** | Repeated Reset Idempotency | Firmware issues back-to-back reset commands. | Controller cleanly reinitializes registers, re-posts `0x01` status, asserts `ASR.INT`. | State corruption or dropped interrupt flag. | Idempotent `reset()` logic clearing FIFO and asserting flags identically. |
| **5** | Unallocated Sector Reads | Firmware reads beyond allocated virtual disk boundaries. | Return 1,280 bytes of zeroes (`0x00`) with Good status. | Controller crash or unhandled option panic. | Fallback `.extend_from_slice(&[0u8; 1280])`. |
| **6** | Odd DMA Byte Counts | DMA transfer requested with non-multiple-of-4 byte count. | Transfer complete 4-byte words, leave remainder in FIFO, decrement count accordingly. | RAM word corruption or integer underflow. | Word-aligned loop (`bytes / 4`), `saturating_sub`, and partial drain. |
| **7** | Register Pointer Drift | SCMD writes without re-selecting SASR. | Modifies currently addressed register. | Command opcode written to wrong internal register. | SASR maintains pointer until explicitly overwritten. |

---

## 10. Verification Strategy & Step-by-Step Test Plan

The implementation in Milestone 2 must verify seamlessly across all existing standalone tier tests and platform integration suites:

### 10.1 Automated Verification Commands
```bash
# 1. Feature 6: WD33C93 SASR & SCMD Register Handshake
nix develop --command cargo test --test standalone_tier1_tests test_tier1_f06

# 2. Feature 7: SCSI CDB Processing (TUR, INQUIRY, READ)
nix develop --command cargo test --test standalone_tier1_tests test_tier1_f07

# 3. Feature 8: 1280-Byte Sector Block Read & DMA
nix develop --command cargo test --test standalone_tier1_tests test_tier1_f08

# 4. Tier 2 Boundary Tests (SASR Masking, Count Zero, Repeated Reset, Status Clears)
nix develop --command cargo test --test standalone_tier2_boundaries_tests test_tier2_f06
nix develop --command cargo test --test standalone_tier2_boundaries_tests test_tier2_f07
nix develop --command cargo test --test standalone_tier2_boundaries_tests test_tier2_f16

# 5. Tier 4 End-to-End Scenarios
nix develop --command cargo test --test standalone_tier4_scenarios_tests test_tier4_scenario_07
nix develop --command cargo test --test standalone_tier4_scenarios_tests test_tier4_scenario_09
nix develop --command cargo test --test standalone_tier4_scenarios_tests test_tier4_scenario_10

# 6. Entire Workspace Regression Suite
nix develop --command cargo test --workspace
```

### 10.2 Success Criteria
- All 15+ standalone SCSI and ESDI unit tests pass with zero failures.
- `cargo test --workspace` compiles cleanly without warnings or regressions.
- The Worker can directly implement `crates/xl1200-emu/src/hw/scsi_wd33c93.rs` and `esdi_stub.rs` using the provided blueprint.
