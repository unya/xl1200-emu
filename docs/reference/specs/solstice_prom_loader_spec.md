# Comprehensive Survey Report: Solstice Device PROM & Firmware Loader Architecture

**Author**: `teamwork_preview_explorer`  
**Workspace Path**: `/home/pl/projects/ivory/.agents/survey_ux_prom_loader/prom_loader_report.md`  
**Target Platform**: Symbolics UX1200 Coprocessor (Sun-3 / Sun-4 Solstice Personality)  
**Date**: 2026-09-08  

---

## 1. Executive Summary

This investigation analyzes the authentic Sun-UX firmware asset `genera-original/sun/sun-ux-support/ifep/solstice-device.prom`, its relationship to the Genera 8.3 FEP Operating Kernel (`docs/reference/macivory/fep/IFEP-Kernel`), the reset vector execution mechanism, and the VME life-support memory mapping requirements across `ivory-rom` and `xl1200-emu`.

### Core Discoveries:
1. **Container & Word Format**: `solstice-device.prom` (92,322 bytes) is an authentic `IFEP promE` container packing **18,464 40-bit Ivory words** (92,320 bytes) using the canonical 5-byte big-endian physical packing followed by 2 padding bytes (`0xFF 0xFF`). It does not use 4-byte/tag format or custom padding.
2. **Harmonized Kernel Entry Points in `IFEP-Kernel`**:
   - `IFEP-Kernel` (49,019 words) contains distinct cold-boot entry points for both coprocessor platforms.
   - **MacIvory**: `Device-PROM` (17,120 words) reset vector points to `0x00f8d13b` (word offset 53,563 from `0o777400000`), which maps to **word 36,443** in `IFEP-Kernel` ($53,563 - 17,120 = 36,443$).
   - **Sun-UX Solstice**: `solstice-device.prom` (18,464 words) reset vector points to `0x00f88e40` (word offset 36,416 from `0o777400000`), which maps to **word 17,952** in `IFEP-Kernel` ($36,416 - 18,464 = 17,952$).
   - Word 17,952 in `IFEP-Kernel` begins with compiled function entry sequence `[PACKED cdr=Jump] Even: Truncate IMM[0xfe] | Odd: Add FP[0x09]`, followed by `Even: EntryRestAccepted LP[0x18]`. Both platforms boot from the *exact same* authentic `IFEP-Kernel` binary without synthetic trampolines.
3. **Loader Misalignment Bug in `LifeSupportManager::init`**:
   - `LifeSupportManager::init` currently hardcodes the PROM boundary to `DEVICE_PROM_WORDS = 17120`. When loaded with `solstice-device.prom` (18,464 words), `IFEP-Kernel` is mapped 1,344 words too low in RAM (`0o777441340` instead of `0o777444040`).
   - Consequently, the reset vector `0o777507100` lands on index 19,296 of `IFEP-Kernel` instead of index 17,952, causing an uninitialized `DataType::Null` sequencer fault at cycle 8.
   - Fixing `rom_base` to dynamically use `bus.rom.word_count()` (18,464 words for Solstice) aligns `0o777507100` with word 17,952.
4. **No Byte-Swapping Required**: Like MacIvory `Device-PROM`, `solstice-device.prom` is an extracted coprocessor PROM with canonical 32-bit payloads (`0x00f88e40`). Physical bus 16-bit byte-swapping (`0x622b` <-> `0x2b62`) applies exclusively to physical standalone EPROM dumps (`fep330/rom.dump`, 26,214 words).
5. **Life-Support Progression Handshake (`device_prom_reset_request_count`)**:
   - In Sun-UX life support (`life.h`, `embed.h`, `ivory_life.c`, `boot.c`), `device_prom_reset_request_count` (offset 195 / `0x30c` in `EmbCommArea`) tracks PROM streaming progression across `BootResetRequest` and `DevicePROMResetRequest`.
   - `LifeSupportManager::poll` must increment this counter upon servicing reset requests so client tools (`test-ivory`, `autoboot`) observe progression.

---

## 2. Binary Inspection & Format Analysis

### 2.1 File Dimensions and Byte Layout

| Asset | Path | File Size | Word Count | Word Packing | Trailing Padding |
|---|---|---|---|---|---|
| **Solstice Device PROM** | `genera-original/sun/sun-ux-support/ifep/solstice-device.prom` | 92,322 bytes | 18,464 words | 5 bytes / word | 2 bytes (`0xFF 0xFF`) |
| **MacIvory Device PROM** | `docs/reference/macivory/fep/Device-PROM` | 85,602 bytes | 17,120 words | 5 bytes / word | 2 bytes (`0xFF 0xFF`) |
| **Genera FEP Kernel** | `docs/reference/macivory/fep/IFEP-Kernel` | 245,099 bytes | 49,019 words | 5 bytes / word | 4 bytes (`0xFF 0xFF 0xFF 0xFF`) |

### 2.2 5-Byte Physical Packing Invariant

All three binary images strictly obey the canonical Symbolics 5-byte EPROM packing:

$$\text{Word}_i = \text{Bytes}[5i \dots 5i+4]$$

- **Byte 0**: $\text{Data}\langle 31:24 \rangle$
- **Byte 1**: $\text{Data}\langle 23:16 \rangle$
- **Byte 2**: Tag & CDR Code:
  - $\text{Bits } \langle 7:6 \rangle = \text{CDR Code}$ (`CdrCode::from_bits((tag_byte >> 6) & 0x3)`)
  - $\text{Bits } \langle 5:0 \rangle = \text{Data Type Tag}$ (`DataType::from_bits(tag_byte & 0x3F)`)
- **Byte 3**: $\text{Data}\langle 15:8 \rangle$
- **Byte 4**: $\text{Data}\langle 7:0 \rangle$

$$\text{Data} = (\text{Byte}_0 \ll 24) \mid (\text{Byte}_1 \ll 16) \mid (\text{Byte}_3 \ll 8) \mid \text{Byte}_4$$

The 2 padding bytes at the end ($92,322 \pmod 5 = 2$) are naturally discarded by integer division ($92,322 / 5 = 18,464$).

### 2.3 Container Signature & Header Analysis

Disassembly of words 0 through 1 in `solstice-device.prom`:

```
0o0777400000: [HeaderForward cdr=Illegal] 0x49465020  ("IFP ")
0o0777400001: [CALL GenericPrefetch cdr=Illegal] target=0o16034466505 (0x70726d45 = "prmE")
```

Raw bytes at offset 0: `49 46 45 50 20 70 72 6f 6d 45` $\rightarrow$ ASCII `"IFEP promE"`.
- `Device-PROM` (MacIvory) also starts with `"IFEP promE"`.
- `IFEP-Kernel` starts with `"IFEP promH"`.
- `diagnostic_prom` (in `test.c`) starts with `"IFEP prom;"`.

Words `0o0777400010` through `0o0777400024` store embedded ASCII metadata:
- String table: `,.0:ABCDEFGHIKLMNOPRSTUVWXYZ~`
- Subsystem identifiers: `SCSI-TAPE`, `COLD-LOAD-CONSOLE`, `SCSI-DISK`, `EMBEDDED-CONSOLE`, `ESDI-DISK`, `CHARACTER-CONSOLE`, `ESDI-CONTROLLER`, `SIMPLE-DISK`, `WD33C93-SCSI-CONTROLLER`, `MERLIN-WD33C93-SCSI-CONTROLLER`, `MERLIN-ESDI-CONTROLLER`, `CONSTANT-GEOMETRY-DISK`.

### 2.4 Driver Flavor Comparison (Solstice vs MacIvory)

Running `ivory-disasm --diff-drivers` between `solstice-device.prom` and `Device-PROM` reveals why Solstice is 1,344 words larger (18,464 vs 17,120 words):

```
Driver Flavor Class                  | Solstice PROM (18464)  | MacIvory PROM (17120)  | Status
-----------------------------------------------------------------------------------------------
BASIC-DISK                           | 0o0777400573           | 0o0777400461           | Common
BASIC-TAPE                           | 0o0777400653           | 0o0777400551           | Common
CHARACTER-CONSOLE                    | 0o0777400247           | 0o0777400232           | Common
COLD-LOAD-CONSOLE                    | 0o0777400131           | 0o0777400131           | Common
CONDITION                            | 0o0777400523           | 0o0777400413           | Common
CONSTANT-GEOMETRY-DISK               | 0o0777400476           | -                      | Solstice Only
DISK-BUFFER                          | 0o0777400664           | 0o0777400371           | Common
DISK-CONFIGURATION                   | 0o0777400612           | 0o0777400500           | Common
DISK-CONTROLLER                      | 0o0777400633           | 0o0777400521           | Common
DISK-STREAM                          | 0o0777400444           | 0o0777400353           | Common
EMB-SCSI-CONTROLLER                  | -                      | 0o0777400267           | MacIvory Only
EMBEDDED-CONSOLEN                    | -                      | 0o0777400221           | MacIvory Only
ESDI-CONTROLLER                      | 0o0777400276           | -                      | Solstice Only
ESDI-DISK                            | 0o0777400237           | -                      | Solstice Only
FLAVOR                               | 0o0777400554           | 0o0777400444           | Common
MACIVORY-PSEUDO-DISK-CONTROLLER      | 0o0777400420           | 0o0777400327           | Common
MERLIN-ESDI-CONTROLLER               | 0o0777400456           | -                      | Solstice Only
SCSI-CDROM                           | 0o0777400645           | 0o0777400533           | Common
SCSI-CONTROLLER                      | 0o0777400467           | 0o0777400361           | Common
SCSI-DISK                            | 0o0777400162           | 0o0777400160           | Common
SCSI-TAPE                            | 0o0777400021           | 0o0777400021           | Common
SIMPLE-DISK                          | 0o0777400305           | 0o0777400541           | Common
STREAM                               | 0o0777400566           | 0o0777400456           | Common
STRING-OUTPUT-STREAMD                | 0o0777400540           | -                      | Solstice Only
VANILLA                              | 0o0777400561           | 0o0777400451           | Common
-----------------------------------------------------------------------------------------------
```

Solstice adds physical Merlin storage drivers (`MERLIN-ESDI-CONTROLLER`, `ESDI-DISK`, `ESDI-CONTROLLER`, `CONSTANT-GEOMETRY-DISK`) and output stream extensions necessary for SunOS life-support interaction.

---

## 3. Parsing Requirements in `ivory-rom`

### 3.1 Existing `RomImage` Capabilities

In `crates/ivory-rom/src/image.rs`:
- `RomImage::from_bytes(bytes)` calculates `word_count = bytes.len() / 5`. For `solstice-device.prom`, this cleanly decodes 18,464 words.
- `words` vector holds all 18,464 words; `RomImage::bytes()` holds the raw bytes.
- `read_word(Address)` verifies `addr.boot_rom_offset()` ($0 \le \text{offset} < 65,536$) and indexes into `words`. Offsets $\ge 18,464$ return `None`.

### 3.2 Recommended Enhancements to `ivory-rom`

To support clean classification of ROM images without heuristic size matching:

```rust
/// Container type identified from initial header words.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum RomContainerType {
    IfepPromE,       // MacIvory (17,120 words) or Solstice (18,464 words)
    IfepPromH,       // IFEP Kernel (49,019 words)
    IfepDiagnostic,  // Diagnostic PROM (IFEP prom;)
    PhysicalEpairs,  // Standalone Hardware (26,214 words / 65,536 words)
    Unknown,
}

impl RomImage {
    /// Identify container type from word 0 and word 1 signatures.
    pub fn container_type(&self) -> RomContainerType {
        if self.words.len() < 2 {
            return RomContainerType::Unknown;
        }
        let w0_data = self.words[0].data();
        let w1_data = self.words[1].data();
        if w0_data == 0x49465020 && (w1_data & 0xFFFF_0000) == 0x70720000 {
            let sub = w1_data & 0xFF;
            match sub as u8 {
                b'E' => RomContainerType::IfepPromE,
                b'H' => RomContainerType::IfepPromH,
                b';' => RomContainerType::IfepDiagnostic,
                _ => RomContainerType::Unknown,
            }
        } else if self.words.len() == 26214 || self.words.len() == 65536 {
            RomContainerType::PhysicalEpairs
        } else {
            RomContainerType::Unknown
        }
    }

    /// Whether this ROM is the Solstice Device PROM (18,464 words).
    pub fn is_solstice(&self) -> bool {
        self.words.len() == 18464 && self.container_type() == RomContainerType::IfepPromE
    }

    /// Whether this ROM is the MacIvory Device PROM (17,120 words).
    pub fn is_macivory_prom(&self) -> bool {
        self.words.len() == 17120 && self.container_type() == RomContainerType::IfepPromE
    }
}
```

---

## 4. Reset Vector Execution & Cold Boot Entry Analysis

### 4.1 Reset Vector Comparison

Disassembly of reset vector word `0o0777400100` (`Address(0o777400100)`):

| Platform | PROM Asset | Reset Vector Word | Raw Data | Lower 19-Bit Offset | Target Boot Address |
|---|---|---|---|---|---|
| **MacIvory** | `Device-PROM` | `[COMPILED-FUNCTION cdr=Next]` | `0x00f8d13b` | `0xd13b` (53,563) | `0o0777550473` |
| **UX1200** | `solstice-device.prom` | `[COMPILED-FUNCTION cdr=Next]` | `0x00f88e40` | `0x8e40` (36,416) | `0o0777507100` |
| **XL1200 / Merlin** | `fep330/rom.dump` | `[COMPILED-FUNCTION cdr=Next]` | `0x00f8622b` (bus swapped) | `0x2b62` (11,106) | `0o0777425542` |

### 4.2 Invariant: No Byte-Swapping for Extracted PROMs

In `crates/xl1200-emu/src/cpu.rs` lines 112-116:
```rust
let target_idx = if bus.rom.word_count() == 26214 {
    (((raw_data & 0xFF) << 8) | ((raw_data >> 8) & 0xFF)) & 0x7_FFFF
} else {
    raw_data & 0x7_FFFF
};
```
Because `solstice-device.prom` has 18,464 words, `bus.rom.word_count() != 26214`, so it correctly evaluates `raw_data & 0x7_FFFF = 0x8e40 = 36416`.
If byte-swapping were incorrectly applied, `0x8e40` would become `0x408e = 16526`, jumping into random data within the device PROM instead of the kernel cold boot entry point.

### 4.3 Cold Boot Instruction Sequences in `IFEP-Kernel`

Both coprocessor platforms jump from their respective device PROM reset vectors into `IFEP-Kernel`:

#### MacIvory Path:
- Device PROM size: 17,120 words (`0o41340`).
- Target address: `0o777550473` = `0o777400000 + 17120 + 36443`.
- Offset in `IFEP-Kernel`: **36,443**.
- Word at offset 36,443: `[Locative cdr=Next] 0x02010033` (function parameter block and literal table).

#### Sun-UX Solstice Path:
- Device PROM size: 18,464 words (`0o44040`).
- Target address: `0o777507100` = `0o777400000 + 18464 + 17952`.
- Offset in `IFEP-Kernel`: **17,952**.
- Word at offset 17,952: `[PACKED cdr=Jump] Even: Truncate IMM[0xfe] | Odd: Add FP[0x09]`.
- Word at offset 17,955: `[PACKED cdr=Next] Even: EntryRestAccepted LP[0x18] | Odd: PopInstanceVar FP[0xf9]`.

This confirms that word 17,952 is the authentic entry routine for the Solstice / Sun-UX personality in `IFEP-Kernel`.

---

## 5. Memory Map & Firmware Loader Boundary Specification

### 5.1 Address Space Layout: MacIvory vs UX1200

```
                        MacIvory Model 3 (NuBus)                                      UX1200 (VMEbus / Solstice)
Address (Octal)         Memory Mapping                                                Memory Mapping
---------------------------------------------------------------------------------------------------------------------------------
0o000000000             Main RAM Base (8 MW)                                          Main RAM Base (8 MW)
0o001010000             FEP Communications Area (0o001010000)                         FEP Communications Area (0o001010000)
0o001011000             EMB-COMMUNICATION-AREA (EMB_COMM_AREA_ADDRESS)                EMB-COMMUNICATION-AREA (EMB_COMM_AREA_ADDRESS)
0o001012000             ColdLoadChannel                                               ColdLoadChannel
0o001013000             ConsoleChannel                                                ConsoleChannel
0o001014000             DiskChannel                                                   DiskChannel
0o001016000             HostFileChannel                                               HostFileChannel
0o001020000             NetworkChannel                                                NetworkChannel
0o001022000             SCSIChannel                                                   SCSIChannel
0o001024000             CommandChannel (RPC)                                          CommandChannel (RPC)
0o001030000             FEP Buffer Area (8,192 words)                                 FEP Buffer Area (8,192 words)
...
0o777400000             BOOT_ROM_START                                                BOOT_ROM_START
                        +-----------------------------------------+                   +-----------------------------------------+
                        | Device-PROM (17,120 words)              |                   | solstice-device.prom (18,464 words)     |
0o777400100             | Reset Vector: 0x00f8d13b                | 0o777400100       | Reset Vector: 0x00f88e40                |
                        +-----------------------------------------+                   +-----------------------------------------+
0o777441337             Last Word of Device-PROM                                      | (Device PROM continues ...)             |
0o777441340             KERNEL_RAM_BASE (MacIvory: 0o777441340)                       |                                         |
                        +-----------------------------------------+ 0o777444037       Last Word of solstice-device.prom
                        | IFEP-Kernel in RAM (49,019 words)       | 0o777444040       KERNEL_RAM_BASE (UX1200: 0o777444040)
                        |                                         |                   +-----------------------------------------+
                        |                                         | 0o777507100       | Solstice Entry Point (word 17,952)      |
0o777550473             | MacIvory Entry Point (word 36,443)      |                   |                                         |
                        +-----------------------------------------+                   | IFEP-Kernel in RAM (49,019 words)       |
0o777601132             KERNEL_RAM_END (MacIvory)                                     +-----------------------------------------+
                                                                    0o777603632       KERNEL_RAM_END (UX1200)
0o777600000             I-Bus Device & Control Registers                              I-Bus Device & Control Registers
```

### 5.2 The Boundary Defect in `LifeSupportManager::init`

In `crates/xl1200-emu/src/life_support/mod.rs` (lines 182-192):
```rust
// CURRENT DEFECTIVE CODE:
let rom_base = if bus.rom.word_count() == Self::DEVICE_PROM_WORDS as usize || personality == HostPersonality::MacIvory {
    Self::DEVICE_PROM_WORDS
} else if bus.rom.word_count() > 0 && bus.rom.word_count() < Self::DEVICE_PROM_WORDS as usize {
    bus.rom.word_count() as u32
} else {
    Self::DEVICE_PROM_WORDS
};
for (i, &word) in kernel_rom_words.iter().enumerate() {
    let addr = Address::BOOT_ROM_START + rom_base + (i as u32);
    bus.write_word_ram(addr, word);
}
```

When running under `HostPersonality::UX1200`:
1. `bus.rom.word_count()` is `18464`.
2. Condition `bus.rom.word_count() == Self::DEVICE_PROM_WORDS` evaluates `18464 == 17120` $\rightarrow$ `false`.
3. Condition `personality == HostPersonality::MacIvory` evaluates $\rightarrow$ `false`.
4. Condition `bus.rom.word_count() < Self::DEVICE_PROM_WORDS` evaluates `18464 < 17120` $\rightarrow$ `false`.
5. It falls into `else { Self::DEVICE_PROM_WORDS }` = `17120`!
6. Kernel words $0 \dots 1343$ overwrite the tail of `solstice-device.prom` (`0o777441340` .. `0o777444037`).
7. Kernel words $1344 \dots 49018$ are offset by $-1344$ words relative to the Solstice reset vector target `0o777507100`, corrupting instruction execution at cycle 8.

---

## 6. Sun-UX VME Architecture & Life Support Protocol

### 6.1 VMEbus Windows & Host Interface

Ground truth from `genera-original/sun/sun-ux-support/src/life.h` and `ivory.c`:
- **VME Slave Buffer Base**: `0xFAC0_0000` (`MERLIN_II_VME_SLAVE_BUFFER_BASE`). Size: 256K 32-bit words (1 MB).
- **VME Mailbox Register**: `0xFAD0_0000` (`MERLIN_II_VME_MAILBOX_ADDRESS`).
  - Write `MERLIN_VME_MAILBOX_RESET (1)`: Generates hardware reset to Merlin-II Ivory board.
  - Write `MERLIN_VME_MAILBOX_INIT (2)`: Triggers boot vector initialization (`IVORYINIT` ioctl).
- **VME Interrupts**:
  - Merlin-II interrupt status register at `#x0A00000C` (bits 2 and 3 for low/high priority VME IRQ).

### 6.2 `EMB-COMMUNICATION-AREA` Structure & Slot Offsets

From `genera-original/sun/sun-ux-support/src/embed.h`:
- `IDENTIFIER` (slot 0): Host writes `'DBME'` (`0x44424D45`). Ivory reads `"EMBD"` (`0x44424D45`).
- `VERSION` (slot 1): `1` (`COMM_ARCHITECTURE_VERSION`).
- `SYSTEM_TYPE` (slot 2): `0o1012` (`SystemTypeUX1200S`).
- `RESET_REQUEST` (slot 32):
  - `NoResetRequest = 0`
  - `FEPResetRequest = 1`: Guest FEP signals it has reached prompt loop. Host sets `fep_status = RunningFEPStatus (0)`.
  - `LispResetRequest = 2`: Guest signals Lisp world reboot.
  - `AreYouThereResetRequest = -1`: Proves host daemon presence.
  - `BootResetRequest = -3`: Prepare / rewind device PROM feeder.
  - `DevicePROMResetRequest = -4`: Read next chunk of device PROM into `fep_buffer_start`.
- `FEP_STATUS` (slot 39):
  - Bits `<7:0>`: `fep_status` (`RunningFEPStatus = 0`, `IdleFEPStatus = 1`, `HaltedFEPStatus = 2`).
  - Bit `<20>`: `fep_cursor`
  - Bit `<21>`: `fep_busy` (1 while command executing, 0 when at `FEP> `)
  - Bit `<22>`: `fep_error` (1 if last command failed)
  - Bit `<23>`: `fep_lisp_is_loaded`
- `DEVICE_PROM_RESET_REQUEST_COUNT` (slot 195, byte offset `0x30c`):
  - Incremented by host life support on each `BootResetRequest` or `DevicePROMResetRequest`.
  - Polled by `boot.c` and `test.c` to confirm hardware progression past `IVORYINIT`.

---

## 7. Concrete Code Proposals

### 7.1 Fix in `crates/xl1200-emu/src/life_support/mod.rs`

Define Solstice constants and dynamically determine `rom_base`:

```rust
impl LifeSupportManager {
    /// Device-PROM size in words for MacIvory (17,120 words = 0o41340).
    pub const DEVICE_PROM_WORDS: u32 = 17120;
    /// Solstice Device-PROM size in words for UX1200 (18,464 words = 0o44040).
    pub const SOLSTICE_DEVICE_PROM_WORDS: u32 = 18464;
    /// IFEP-Kernel size in words (49,019 words).
    pub const IFEP_KERNEL_WORDS: u32 = 49019;

    /// Slot offset for device_prom_reset_request_count in EmbCommArea
    pub const DEVICE_PROM_RESET_REQUEST_COUNT_SLOT: u32 = 195;
```

In `LifeSupportManager::init`:
```rust
    // 6. Load IFEP kernel or Device-PROM image if present
    let mut kernel_rom_words = Vec::new();
    if let Some(kp) = kernel_path {
        if let Ok(rom) = ivory_rom::RomImage::from_dump_file(kp) {
            tracing::info!("Loaded {} words from kernel image {}", rom.words().len(), kp.display());
            kernel_rom_words = rom.words().to_vec();

            // Dynamically select rom_base based on active ROM or host personality:
            let rom_base = if bus.rom.word_count() > 0 {
                bus.rom.word_count() as u32
            } else {
                match personality {
                    HostPersonality::MacIvory => Self::DEVICE_PROM_WORDS,
                    HostPersonality::UX1200 => Self::SOLSTICE_DEVICE_PROM_WORDS,
                }
            };

            for (i, &word) in kernel_rom_words.iter().enumerate() {
                let addr = Address::BOOT_ROM_START + rom_base + (i as u32);
                bus.write_word_ram(addr, word);
            }
        }
    }
```

In `LifeSupportManager::poll`:
```rust
        match request {
            ResetRequest::DevicePROMReset | ResetRequest::BootReset => {
                // Increment device_prom_reset_request_count (slot 195)
                let comm_base = Address(EMB_COMM_AREA_ADDRESS);
                let count_slot = comm_base + Self::DEVICE_PROM_RESET_REQUEST_COUNT_SLOT;
                let current_count = bus.read_word(count_slot).data();
                bus.write_word(count_slot, Word::new(CdrCode::Next, DataType::Fixnum, current_count.wrapping_add(1)));

                if !self.kernel_rom_words.is_empty() {
                    let chunk_size = Self::FEP_BUFFER_WORDS.min(self.kernel_rom_words.len().saturating_sub(self.kernel_chunk_offset));
                    let buf_addr = Address(Self::FEP_BUFFER_ADDR);

                    for i in 0..chunk_size {
                        let word = self.kernel_rom_words[self.kernel_chunk_offset + i];
                        bus.write_word(buf_addr + (i as u32), word);
                    }
                    self.kernel_chunk_offset += chunk_size;

                    // Acknowledge by writing 0 to reset_request
                    bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, 0));
                }
            }
```

### 7.2 Fix in `crates/xl1200-emu/src/main.rs`

Default ROM path selection:

```rust
    let default_rom_str = if is_ux1200 {
        "genera-original/sun/sun-ux-support/ifep/solstice-device.prom"
    } else if is_macivory {
        "docs/reference/macivory/fep/Device-PROM"
    } else {
        "ivory-fep-roms/fep330/rom.dump"
    };
```

---

## 8. Verification Strategy & Diagnostic Harness Design

### 8.1 Diagnostic Probing Harness (Phase 1 Priority)
Modeled directly on `test.c` (`test-ivory`):
1. **Communication Area Integrity**:
   - Asserts `identifier == 0x454D4244` (`"EMBD"`).
   - Asserts `version == 1`.
   - Asserts `system_type == 0o1012` (`SystemTypeUX1200S`).
2. **Device PROM Reset Tracking**:
   - Inspects `device_prom_reset_request_count` transitions before and after reset servicing.
3. **FEP Status Transition**:
   - Asserts transition from `HaltedFEPStatus` (`2`) to `RunningFEPStatus` (`0`).
   - Asserts `!fep_busy` and `!fep_error` once at prompt.

### 8.2 Scripted Autoboot Runner (Phase 2 Priority)
Modeled on `autoboot.c` and `cold_x.c`:
1. **Display Stream Decoding**:
   - Reads packets from `ColdLoadChannel.display_queue`.
   - Decodes `clsoDrawChar (0o0000)` ASCII payload characters into a screen line buffer.
2. **Keyboard Stream Injection**:
   - Injects FEP command characters via `clsoInputChar (0o0200)` into `keyboard_input_queue`.
   - Injects `Show Status`, `Hello`, `Set Boot Options`.
   - Asserts expected command output text is returned to the display buffer.

### 8.3 Non-Interactive Test Suite
- Automated test in `crates/xl1200-emu/tests/ux1200_boot_tests.rs`:
  - Steps genuine `solstice-device.prom` and `IFEP-Kernel` instructions past reset vector `0o777400100` into the kernel cold boot entry `0o777507100`.
  - Asserts zero illegal instruction halts and verifies `cycle_count` progression without synthetic code injection.
  - Verifies full regression freedom: `nix develop --command cargo test --workspace`.
