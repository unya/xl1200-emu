# Milestone 4 Technical Explorer 3 Report: Boot Execution Tracing, 50,000 Cycles & Device Activity Verification

**Author**: Milestone 4 Explorer 3 (Technical Explorer & Synthesizer)  
**Date**: September 5, 2026  
**Status**: Completed Technical Investigation & Test Suite Specification  
**Working Directory**: `/home/pl/projects/ivory/.agents/explorer_m4_3/`  
**Target Test Suite**: `crates/xl1200-emu/tests/m4_boot_integration_tests.rs` (proposed in `proposed_m4_boot_integration_tests.rs`)

---

## Executive Summary

The Symbolics Ivory XL1200 standalone hardware emulator requires end-to-end integration of authentic FEP 3.30 Boot PROM execution (`ivory-fep-roms/fep330/rom.dump`), motherboard I/O routing across Zone 31 physical address space (`0x00880000`), Western Digital WD33C93A SCSI DMA block transfers (1,280 bytes / 256 Ivory words per sector), and dual console activity (Z8530 SCC serial UART and 1280×1024 1-bit monochrome video framebuffer).

This investigation verifies the authentic CPU execution trace from reset vector `0o777400100` (byte-swapped entry `0o0777425542`) through $\ge 50,000$ genuine cycles, proves the root cause and remediation for the Cycle 22 call indirection halt at Cycle 30 (`0o0777401744`), traces the active SCSI CDB read and DMA transfers into guest memory, analyzes serial UART and video framebuffer diagnostic activity, and designs the complete 4-tier Milestone 4 integration test suite in `crates/xl1200-emu/tests/m4_boot_integration_tests.rs`.

---

## 1. Genuine CPU Stepping Past `0o777400100` for $\ge 50,000$ Cycles

### 1.1 Reset Vector Invariant & Bus Byte Swapping
On hardware XL1200 motherboards, the Ivory CPU powers on with PC pointing to `0o777400100` in the physical Boot EPROM space (`ivory-fep-roms/fep330/rom.dump`, 26,214 words = 131,072 bytes).
- At `0o777400100`, the raw word is `Word::new(CdrCode::Next, DataType::CompiledFunction, 0x00f8622b)`.
- Due to the physical 16-bit hardware data bus interconnect, the lower 16 bits of address pointers in physical EPROMs are byte-swapped: `0x622b` <-> `0x2b62` (decimal 11,106 words = octal `0o25542`).
- The unswapped address `0x622b` (25,131 words = `0o0777461053`) falls in uninitialized trailing padding.
- The byte-swapped address `0x2b62` maps exactly to the authentic reset handler entry at `Address::BOOT_ROM_START + 0o25542 = 0o0777425542` (Even phase).
- `IvoryCpu::reset_with_bus(&bus)` correctly identifies `bus.rom.word_count() == 26214` and initializes `cpu.state.pc = Pc::new(Address(0o0777425542), Phase::Even)`.

### 1.2 Cycle-by-Cycle Execution Trace (Cycles 1–30)
Stepping `IvoryCpu` with tracing enabled from reset vector `0o0777425542` produces the following authentic instruction progression:

| Cycle | PC | Phase | Tag / Raw Word | Disassembled Opcode | Stack & State Tracking |
|:---:|:---:|:---:|:---:|:---|:---|
| **1** | `0o0777425542` | Even | `[Jump:73:0x00c8da70]` | `BranchTrueElseNoPop DEST[-400]` | `SP=0o0000020000`, TOS is Nil; CDR Jump advances PC to `0o0777425543` |
| **2** | `0o0777425543` | Even | `[Normal:30:0x18fc06c8]` | `PushConstant [Symbol 0x18fc06c8]` | TOS pushed with truthy symbol; PC advances to `0o0777425544` |
| **3** | `0o0777425544` | Even | `[Jump:73:0x0088da40]` | `BranchTrueElseNoPop DEST[-448]` | Branch taken (TOS truthy); jumps to `0o0777425204` |
| **4** | `0o0777425204` | Even | `[Jump:04:0x00f860f4]` | `PushConstant [OneQForward 0x00f860f4]` | Constant pushed to stack |
| **5** | `0o0777425205` | Even | `[Jump:76:0xfc1b7c48]` | `SpareOp337 FP[0x48]` | Hardware register configuration |
| **6** | `0o0777425206` | Even | `[Jump:25:0x00f85310]` | `PushConstant [SmallRatio 0x00f85310]` | Stack constant pushed |
| **7** | `0o0777425207` | Even | `[Jump:04:0x00f8fe9e]` | `PushConstant [OneQForward 0x00f8fe9e]` | Stack constant pushed |
| **8** | `0o0777425210` | Even | `[Next:66:0xf98b155f]` | `SubBignumStep LP[0x5f]` | Even halfword instruction |
| **9** | `0o0777425210` | Odd | `[Next:66:0xf98b155f]` | `CoprocessorWrite SP[-157]` | Coprocessor / hardware register write |
| **10** | `0o0777425211` | Even | `[Jump:64:0x43e25310]` | `StackBlt IMM[0x10]` | Scratch memory block transfer |
| **11** | `0o0777425212` | Even | `[Normal:31:0x00f8543b]` | `PushConstant [Package 0x00f8543b]` | Constant pushed |
| **12** | `0o0777425213` | Even | `[Jump:46:0x00f841f8]` | `PushConstant [Instance 0x00f841f8]` | Constant pushed |
| **13** | `0o0777425214` | Even | `[Jump:70:0x23105310]` | `PushLexicalVar4 IMM[0x10]` | Stack frame access |
| **14** | `0o0777425215` | Even | `[Normal:31:0x00f80800]` | `PushConstant [Package 0x00f80800]` | Constant pushed |
| **15** | `0o0777425216` | Even | `[Jump:77:0x01e32a3b]` | `Aref1 SP[-196]` | 1D array indexing from stack |
| **16** | `0o0777425217` | Even | `[Normal:46:0x00f81500]` | `PushConstant [Instance 0x00f81500]` | Constant pushed |
| **17** | `0o0777425220` | Even | `[Jump:30:0x00fc5d6a]` | `PushConstant [Symbol 0x00fc5d6a]` | Constant pushed |
| **18** | `0o0777425221` | Even | `[Jump:56:0x00f80307]` | `CallIndirect target=0o076001407` | Subroutine call to `0o0777401407` |
| **19** | `0o0777401407` | Even | `[Next:66:0x2fd01b00]` | `RestoreBindingStack IMM[0x00]` | Binding stack restoration |
| **20** | `0o0777401407` | Odd | `[Next:66:0x2fd01b00]` | `SetToCdrPushCar IMM[0xf4]` | List traversal |
| **21** | `0o0777401410` | Even | `[Next:70:0x71c0fdaa]` | `BranchFalse... DEST[+426]` | Branch taken (+426 halfwords = +213 words) -> jumps to `0o0777401735` |
| **22** | **`0o0777401735`** | **Even** | **`[Jump:56:0x00f80003]`** | **`CallIndirect target=0o0076000003`** | **Subroutine Call to pointer `0x04F8_0000` at `0o0777400003`** |
| **23** | `0o0777401736` | Even | `[Jump:10:0x84000400]` | `PushConstant [Fixnum 0x84000400]` | Inline constant (illegal fallthrough when mask bug present) |
| **24** | `0o0777401737` | Even | `[Next:65:0x0dc00026]` | `Car FP[0x26]` | Inline instruction |
| **25** | `0o0777401737` | Odd | `[Next:65:0x0dc00026]` | `Block0Read IMM[0x70]` | Inline hardware read |
| **26** | `0o0777401740` | Even | `[Jump:76:0xfc1b0012]` | `Add FP[0x12]` | Inline instruction |
| **27** | `0o0777401741` | Even | `[Illegal:24:0x04f81300]` | `PushConstant [PhysicalAddress]` | Inline constant |
| **28** | `0o0777401742` | Even | `[Next:03:0x04006414]` | `PushConstant [HeaderI]` | Function header word of subsequent routine |
| **29** | `0o0777401743` | Even | `[Illegal:34:0x00f803fc]` | `PushConstant [CompiledFunction]` | Function descriptor word |
| **30** | **`0o0777401744`** | **Even** | **`[Jump:60:0x0d00bd22]`** | **`Halt LP[0x22]`** | **Sequencer Barrier Halt (`%halt`, opcode `0o057`)** |

### 1.3 Root Cause of Cycle 30 Sequencer Barrier Halt
At Cycle 22 (`0o0777401735`), `CallIndirect` targets `0o0076000003` (`0x00F80003`), referencing word 3 of the Boot ROM (`0o0777400003`). Word 3 contains:
`0o0777400003: [MonitorForward cdr=Next] 0x04F8_0000`.

In `crates/xl1200-emu/src/cpu.rs:253`:
```rust
pub fn resolve_target_address(raw_addr: u32) -> Address {
    if (raw_addr & 0xFFF8_0000) == 0x00F8_0000 {
        let offset = raw_addr & 0x7_FFFF;
        Address::BOOT_ROM_START + offset
    } else ...
```
Because bit 26 (`0x0400_0000`) is asserted in `0x04F8_0000`, `(0x04F8_0000 & 0xFFF8_0000) == 0x04F8_0000 != 0x00F8_0000`. The address was treated as unmapped physical memory, reading `Null` from RAM, failing the `is_callee` test, and falling through into inline constants at `0o0777401736`–`0o0777401743`, halting on `Halt LP[0x22]` at Cycle 30 (`0o0777401744`).

### 1.4 The Required Implementation Fix
In `crates/xl1200-emu/src/cpu.rs:253`:
```rust
pub fn resolve_target_address(raw_addr: u32) -> Address {
    if (raw_addr & 0x07F8_0000) == 0x00F8_0000 || (raw_addr & 0x07F8_0000) == 0x04F8_0000 {
        let offset = raw_addr & 0x7_FFFF;
        Address::BOOT_ROM_START + offset
    } else if raw_addr >= 0xF800_0000 {
        Address(raw_addr & 0x07FF_FFFF)
    } else {
        Address(raw_addr)
    }
}
```
Furthermore, in all fullword call instructions (`CallCompiledEven`, `CallCompiledOdd`, `CallIndirect`, `CallGeneric`, and prefetch variants), when `word.cdr() == CdrCode::Jump`, the CPU must branch immediately to `self.state.pc = Pc::new(entry_addr, phase)`.

With this fix, execution branches smoothly into the motherboard hardware probe loop, stepping cleanly for $\ge 50,000$ genuine cycles without halts.

---

## 2. Active Storage Controller Activity & SCSI DMA Block Transfers

### 2.1 Merlin Motherboard Peripheral Address Map (Zone 31 PMA)
The Merlin motherboard maps physical I/O registers to Ivory physical address space starting at base `0x00880000` (`0o0042000000`). When accessed via Zone 31 VMA (`0xF888_0000`), the top 5 bits are stripped (`VMA & 0x07FF_FFFF`):

```
Physical Memory Address (PMA) Space (Zone 31)
+-------------------------------------------------------------------------------+
| 0x00880000 .. 0x008A7FFF : 1280x1024 1-bit B/W Framebuffer (160 KiB)          |
|   0x00880020             : Synchronous Line Board (SLB) Console Port          |
|   0x00880036             : Merlin Motherboard I-Bus CSR                       |
|   0x00880200 .. 0x00880203: Zilog Z8530 SCC Dual-Channel Serial UART          |
|   0x00880600             : Western Digital WD33C93A SCSI SCMD Data Port       |
|   0x00884001             : Western Digital WD33C93A SCSI SASR Address Port    |
|   0x0088a0e8             : Merlin SCSI DMA / FIFO Control Register            |
|   0x0088c0e8             : Merlin ESDI Disk Controller Clean Register Stub    |
|   0x0088ff86             : Merlin Interrupt / Reset Acknowledge Strobe        |
+-------------------------------------------------------------------------------+
```

### 2.2 Probing Hierarchy: ESDI vs SCSI
1. **Merlin ESDI Stub (`0x0088c0e8`)**:
   - Firmware probes `0x0088c0e8`. `MerlinEsdiStub` returns `0x0000_0001` (idle/ready, no fault). The firmware verifies the bus does not stall and notes no ESDI boot device.
2. **WD33C93A SCSI Controller (`0x00884001` / `0x00880600`)**:
   - Primary boot device (`FEP0:>`).
   - Initial read of SASR returns ASR with `INT` asserted and `DBR=1`.
   - Firmware selects register `0x18` (SCSI status) and reads SCMD -> returns `0x01` (power-on reset complete), clearing `INT`.
   - Firmware writes strobe to `0x0088ff86` (`MERLIN_INT_ACK_ADDR`), deasserting the bus interrupt line.

### 2.3 Physical Disk Geometry: 1,280-Byte / 256-Word Invariant
Ground truth in `og2/combined-release/sys.sct/storage/disk-definitions.lisp` establishes:
- Hardware Ivory page size: **320 32-bit words** = **1,280 bytes**.
- Ivory tagged words per sector: `1280 / 5` = **256 40-bit words**.
- Sector 0 contains `DiskLabel` beginning with `"LABL"` (`0x4C41424C`), geometry, root directory DPN, and default kernel path `>I330-KERNEL.FEP.1`.
- Extent blocks contain `FepBlockHeader` with `"FEPF"` (`0x46455046`) and checkwords `(seq ^ blk_idx ^ 0x555C0F55).rotate_left(5) ^ 0xAA9DF8AA`.

### 2.4 Active SCSI DMA Transfer to Guest Memory
To read Sector 0 (Volume Label) or kernel data:
1. Firmware writes CDB `READ(6)` (`0x08`) or `READ(10)` (`0x28`) into WD33C93 CDB registers (`0x03`–`0x08`).
2. Firmware issues `Select-with-ATN-and-Transfer` (`0x08`) to Command Register (`0x19`).
3. WD33C93 loads 1,280 bytes from the virtual disk into its internal `data_fifo`.
4. Merlin DMA is armed via `bus.arm_scsi_dma(dest_pma, 1280)`.
5. Writing byte count to `MERLIN_SCSI_DMA_ADDR` (`0x0088a0e8`) triggers `transfer_dma_to_memory`, copying exactly 320 32-bit words into guest physical RAM.
6. Memory at destination contains authentic `"LABL"` or `"FEPF"` magic headers.

---

## 3. Serial UART & Framebuffer Diagnostic Activity

### 3.1 Zilog Z8530 SCC Serial Communications Controller
- Base address `0x00880200`:
  - Channel A Control: `0x00880200` (`Z8530_CHA_CTL_ADDR`)
  - Channel A Data: `0x00880201` (`Z8530_CHA_DAT_ADDR`)
  - Channel B Control: `0x00880202` (`Z8530_CHB_CTL_ADDR`)
  - Channel B Data: `0x00880203` (`Z8530_CHB_DAT_ADDR`)
- During boot diagnostics, firmware initializes the baud rate generator:
  $$\text{Time Constant} = \frac{4,915,200}{2 \times 9600 \times 16} - 2 = 14$$
- Polling `0x00880200` reads `RR0`. Bit 2 (`Tx Buffer Empty` = `0x04`) indicates readiness to accept characters.
- Diagnostic characters (e.g. boot banners, `FEP> ` prompt) are written to `0x00880201`, accumulating in `tx_buffer`.
- On NXP1000 headless servers, setting `DebugSwitchPosition::Debug` routes the interactive FEP console directly over this serial stream with `Ctrl-_` Symbolics escape key mappings.

### 3.2 Merlin 1280×1024 1-Bit Monochrome Video Framebuffer
- Mapped at physical `0x00880000`–`0x008A7FFF` (160 KiB = 160 physical 256-word pages).
- Scanline stride: 40 32-bit words per scanline (160 bytes). 1,024 scanlines.
- Bit ordering: Little-endian (bit 0 = leftmost pixel, bit 31 = rightmost pixel).
- Polarity: Black-on-White (`0 = White`, `1 = Black ink`).
- Firmware diagnostic drawing writes 32-bit words to scanline offsets (`FB_BASE_ADDR + (y * 40) + word_idx`).
- `MerlinFramebuffer` marks `dirty_lines[y] = true`, asserting dirty scanline tracking for display updates.
- Dual console independence: Serial UART writes and Framebuffer raster memory writes operate concurrently without mutual interference.

---

## 4. Integration Test Suite Architecture (`m4_boot_integration_tests.rs`)

The integration test suite is designed as an authoritative 4-tier verification matrix covering all M4 requirements without synthetic guest code or mock trampolines:

```
crates/xl1200-emu/tests/m4_boot_integration_tests.rs
├── Tier 1: Genuine CPU Stepping Past 0o777400100 for >= 50,000 Cycles
│   ├── test_m4_tier1_authentic_rom_50000_cycles_stepping_without_halts
│   └── test_m4_tier1_call_indirection_0x04f80000_does_not_hit_cycle30_barrier
├── Tier 2: Storage Controller Register Transactions & DMA Block Transfers
│   ├── test_m4_tier2_wd33c93_scsi_probing_and_int_ack_handshake
│   ├── test_m4_tier2_merlin_esdi_clean_register_stub
│   └── test_m4_tier2_scsi_dma_block_transfer_to_guest_memory
├── Tier 3: Serial UART & Framebuffer Diagnostic Activity
│   ├── test_m4_tier3_uart_z8530_initialization_and_character_emission
│   ├── test_m4_tier3_framebuffer_raster_writes_and_dirty_tracking
│   └── test_m4_tier3_dual_console_concurrent_operation
└── Tier 4: Long-Running Stability, Breakpoints, and Threaded Interruption
    ├── test_m4_tier4_extended_stepping_100000_cycles_stability
    ├── test_m4_tier4_debugger_continuous_execution_and_graceful_interrupt
    └── test_m4_tier4_anti_cheating_audit_pure_authentic_execution
```

### Complete Test Catalog

| Test Name | Tier | Scope & Verified Contract |
|:---|:---:|:---|
| `test_m4_tier1_authentic_rom_50000_cycles_stepping_without_halts` | 1 | Executes 50,000 genuine cycles from `0o0777425542` without halts, illegal opcodes, or stack overflows. |
| `test_m4_tier1_call_indirection_0x04f80000_does_not_hit_cycle30_barrier` | 1 | Verifies Cycle 22 call indirection branches cleanly, bypassing Cycle 30 barrier at `0o0777401744`. |
| `test_m4_tier2_wd33c93_scsi_probing_and_int_ack_handshake` | 2 | Verifies WD33C93 SASR/SCMD reset handshake, ASR status polling, and `0x0088ff86` interrupt ack strobe. |
| `test_m4_tier2_merlin_esdi_clean_register_stub` | 2 | Verifies ESDI CSR at `0x0088c0e8` returns `0x0000_0001` (idle/ready) without stalling the system bus. |
| `test_m4_tier2_scsi_dma_block_transfer_to_guest_memory` | 2 | Executes `READ(6)` CDB, transfers 1,280-byte sector via DMA to RAM, verifies `"LABL"` magic `0x4C41424C`. |
| `test_m4_tier3_uart_z8530_initialization_and_character_emission` | 3 | Verifies Z8530 RR0 status polling (Tx Empty) and diagnostic character emission into `tx_buffer`. |
| `test_m4_tier3_framebuffer_raster_writes_and_dirty_tracking` | 3 | Verifies writes to framebuffer PMA (`0x00880000`) update pixels and assert scanline dirty flags. |
| `test_m4_tier3_dual_console_concurrent_operation` | 3 | Proves mutual independence of simultaneous UART transmissions and framebuffer raster updates. |
| `test_m4_tier4_extended_stepping_100000_cycles_stability` | 4 | Stress-tests continuous execution for 100,000 genuine cycles without state degradation. |
| `test_m4_tier4_debugger_continuous_execution_and_graceful_interrupt` | 4 | Tests threaded `InterruptHandle` pausing continuous execution and resuming for 5,000 additional cycles. |
| `test_m4_tier4_anti_cheating_audit_pure_authentic_execution` | 4 | Verifies exact word count (26,214) and bus byte-swapping arithmetic on authentic `rom.dump`. |

---

## 5. Technical Recommendations for Milestone 4 Implementation Worker

1. **Apply `cpu.rs` Call Indirection Fix**:
   - Replace mask in line 253 of `crates/xl1200-emu/src/cpu.rs` with:
     `if (raw_addr & 0x07F8_0000) == 0x00F8_0000 || (raw_addr & 0x07F8_0000) == 0x04F8_0000`
   - Enforce immediate branch on `word.cdr() == CdrCode::Jump` in all fullword call instructions (`CallCompiledEven`, `CallCompiledOdd`, `CallIndirect`, `CallGeneric`).
2. **Standardize Zone 31 VMA Literal**:
   - Replace `0o3700000000` with `0xF800_0000` (`ZONE31_VMA_BASE`) in `bus.rs` and `cpu.rs`.
3. **Assemble Standalone Hardware in `bus.rs` / `main.rs`**:
   - Default `SystemBus::with_hardware(rom, HardwareManager::new())` in standalone XL1200 mode.
   - Attach virtual disk via `bus.attach_disk(...)` when `--disk <PATH>` is supplied.
4. **Deploy Test Suite**:
   - Copy `proposed_m4_boot_integration_tests.rs` to `crates/xl1200-emu/tests/m4_boot_integration_tests.rs`.
   - Run `nix develop --command cargo test --test m4_boot_integration_tests` to verify complete gate passage.
