# Architectural Analysis: MacIvory Device-PROM & IFEP-Kernel vs. XL1200 FEP 3.30

This document presents a comparative reverse-engineering analysis between the recovered MacIvory FEP binaries ([`docs/reference/macivory/fep/`](file:///home/pl/projects/ivory/docs/reference/macivory/fep/)) and the physical XL1200 boot firmware (`ivory-fep-roms/fep330/rom.dump`), analyzing their driver hierarchies, memory architectures, and applicability to `xl1200-emu`.

---

## 1. Executive Summary & Binary Identification

| Binary Image | Header Magic | Revision | Physical Byte Size | Decoded Words | Target Platform | Role in Architecture |
|:---|:---:|:---:|:---:|:---:|:---|:---|
| **XL1200 Boot EPROM** (`fep330/rom.dump`) | `IFEP promJ` | Rev J (330.0) | 131,072 (128 KiB) | 26,214 | Standalone XL1200 / XL400 | Motherboard physical EPROMs (`115988` + `115989`) |
| **XL1200 Boot EPROM (Older)** (`fep320`) | `IFEP promB` | Rev B (320.0) | 131,072 (128 KiB) | 26,214 | Standalone XL1200 / XL400 | Motherboard physical EPROMs (`115988` + `115989`) |
| **MacIvory Device-PROM** | `IFEP promE` | Rev E (330.0) | 85,602 (~84 KiB) | 17,120 | MacIvory NuBus Coprocessor | Host-loaded FEP Device Driver Overlay |
| **MacIvory IFEP-Kernel** | `IFEP promH` | Rev H (330.0) | 245,099 (~240 KiB) | 49,019 | Ivory FEP Common Kernel | FEP Core Operating System (`.flod` binary) |

### Key Takeaways:
1. **Physical Storage Packaging**: All three binaries use the identical **5-byte physical packing format** (`[Data<31:16>, Tag+CDR, Data<15:0>]`).
2. **Device-PROM is NOT a drop-in replacement for the XL1200 Boot EPROM**:
   `Device-PROM` was compiled specifically for NuBus coprocessor boards. It contains **no physical Western Digital WD33C93 SCSI chip driver, no ESDI driver, and no Merlin/Photon framebuffer drivers**. Instead, it routes I/O through host Macintosh memory queues.
3. **IFEP-Kernel is universally applicable**:
   `IFEP-Kernel` is the actual compiled FEP operating system kernel (`I330-kernel.fep`). In a standalone XL1200, the Boot EPROM loads this kernel from the `FEP0:>` disk partition into RAM. In coprocessor mode, the host injects it directly into memory.

---

## 2. Driver Hierarchy Comparison

Using our native tool (`ivory-disasm --diff-drivers`), we extracted and compared all Flavors driver classes registered in the ROM dispatch tables:

```mermaid
graph TD
    subgraph "Standalone Hardware Driver Stack (FEP 3.30 - promJ)"
        XL_SCSI["MERLIN-WD33C93-SCSI-CONTROLLER<br/>(Physical Western Digital Chip)"]
        XL_ESDI["MERLIN-ESDI-CONTROLLER<br/>(Physical ESDI Controller)"]
        XL_VID["MERLIN-VIDEO-MEMORY / PHOTON / VME<br/>(Physical Hardware Framebuffers)"]
        XL_KBD["MERLIN-HARDWARE-KEYBOARD<br/>(Physical UART Keyboard)"]
        XL_TAPE["BOL-QIC-100-TAPE<br/>(Direct Hardware Tape)"]
    end

    subgraph "Host Life-Support Driver Stack (Device-PROM - promE)"
        MAC_SCSI["EMB-SCSI-CONTROLLER<br/>(Host Macintosh SCSI Queues)"]
        MAC_DISK["MACIVORY-PSEUDO-DISK-CONTROLLER<br/>(Virtual Disks on Host Files)"]
        MAC_CONSOLE["EMBEDDED-CONSOLE / COLD-LOAD<br/>(Host QuickDraw Window Stream)"]
    end

    subgraph "Common Object-Oriented Framework (Both)"
        COMMON_DISK["SCSI-DISK, BASIC-DISK, SIMPLE-DISK"]
        COMMON_TAPE["SCSI-TAPE, BASIC-TAPE"]
        COMMON_STREAM["DISK-STREAM, DISK-BUFFER, STREAM"]
        COMMON_FLAVORS["FLAVOR, VANILLA, CONDITION"]
    end
```

### 2.1 Comparative Driver Class Table

| Driver Flavor Class | FEP 3.30 (`promJ`) | Device-PROM (`promE`) | Classification | Architectural Function |
|:---|:---:|:---:|:---:|:---|
| **`MERLIN-WD33C93-SCSI-CONTROLLER`** | `0o0777400542` | — | **Hardware Only** | Drives physical Western Digital WD33C93 SCSI chip |
| **`WD33C93-SCSI-CONTROLLER`** | `0o0777400735` | — | **Hardware Only** | WD33C93 base class and register operations |
| **`EMB-SCSI-CONTROLLER`** | — | `0o0777400267` | **Coprocessor Only** | Delegates SCSI commands to host `embCommunicationArea` |
| **`MERLIN-ESDI-CONTROLLER`** | `0o0777400637` | — | **Hardware Only** | Drives physical Merlin ESDI disk controller |
| **`ESDI-CONTROLLER`** | `0o0777400447` | — | **Hardware Only** | Base ESDI controller class |
| **`ESDI-DISK`** | `0o0777400231` | — | **Hardware Only** | ESDI disk block geometry |
| **`MACIVORY-PSEUDO-DISK-CONTROLLER`** | — | `0o0777400327` | **Coprocessor Only** | Drives virtual disk partitions hosted on Macintosh |
| **`MACIVORY-PSEUDO-DISK`** | — | `0o0777400300` | **Coprocessor Only** | Virtual sector mapping over host file streams |
| **`CONSTANT-GEOMETRY-DISK`** | `0o0777400411` | — | **Hardware Only** | Fixed physical geometry disk driver |
| **`MERLIN-VIDEO-MEMORY`** | `0o0777400063` | — | **Hardware Only** | Merlin on-board color/mono framebuffer |
| **`PHOTON-VIDEO-MEMORY`** | `0o0777400162` | — | **Hardware Only** | Photon high-resolution video framebuffer |
| **`VME-VIDEO-MEMORY`** | `0o0777400172` | — | **Hardware Only** | VME video board memory |
| **`SCREEN` / `WINDOW` / `SHEET`** | `0o0777400177` | — | **Hardware Only** | Direct hardware bitmapped graphics window system |
| **`EMBEDDED-CONSOLE`** | — | `0o0777400221` | **Coprocessor Only** | Streams console characters to host application |
| **`COLD-LOAD-CONSOLE`** | — | `0o0777400131` | **Coprocessor Only** | Primitive cold-load stream (opcodes `0000`–`0201`) |
| **`CHARACTER-CONSOLE`** | — | `0o0777400232` | **Coprocessor Only** | Host character terminal stream |
| **`MERLIN-HARDWARE-KEYBOARD`** | `0o0777400317` | — | **Hardware Only** | Physical keyboard UART controller |
| **`HARDWARE-KEYBOARD`** | `0o0777400500` | — | **Hardware Only** | Keyboard matrix scanner & modifier keys |
| **`KEYBOARD-DEMULTIPLEXING-STREAM`** | `0o0777400376` | — | **Hardware Only** | Raw keystroke demuxing into Lisp characters |
| **`BOL-QIC-100-TAPE`** | `0o0777401046` | — | **Hardware Only** | Physical QIC-100 cartridge tape controller |
| **`SCSI-DISK`** | `0o0777400250` | `0o0777400160` | **Common** | Standard SCSI disk driver |
| **`SCSI-CDROM`** | `0o0777400751` | `0o0777400533` | **Common** | SCSI CD-ROM driver with ISO9660 support |
| **`SCSI-TAPE`** | `0o0777400202` | `0o0777400021` | **Common** | SCSI sequential tape drive driver |
| **`BASIC-DISK` / `SIMPLE-DISK`** | `0o0777401002` | `0o0777400461` | **Common** | Abstract block-device disk layer |
| **`DISK-CONTROLLER` / `STREAM`** | `0o0777400674` | `0o0777400521` | **Common** | Abstract controller & buffer management |
| **`FLAVOR` / `VANILLA` / `CONDITION`**| `0o0777401122` | `0o0777400444` | **Common** | Object system runtime and condition handlers |

---

## 3. Host Life-Support Handshake Protocol

Analysis of the recovered C sources ([`docs/reference/macivory/substrate/`](file:///home/pl/projects/ivory/docs/reference/macivory/substrate/)) explains how MacIvory boots without physical EPROMs:

```text
+---------------------------------------------------------------------------------------+
| MACINTOSH HOST (MacIvory Support Application)                                         |
| 1. Configures NuBus base register: (BootROM_base >> 16) - 027764 octal                |
|    -> Maps NuBus RAM at Ivory reset vector: 0o777400000 (BOOT_ROM_START)              |
| 2. Injects Pseudo BootROM ('ivBR' resource) into mapped RAM                           |
| 3. Allocates and clears embCommunicationArea at physical 0o001011000                  |
| 4. Asserts Ivory CPU Reset line, sets PC to 0o777400100, and releases Run line       |
+-------------------------------------------+-------------------------------------------+
                                            |
                                            v
+---------------------------------------------------------------------------------------+
| IVORY PROCESSOR EXECUTION (Pseudo BootROM)                                            |
| 1. Starts execution at 0o777400100                                                    |
| 2. Reads embCommunicationArea at 0o001011000                                          |
| 3. Sets guest_status = InitializingGuestStatus                                        |
| 4. Requests Device-PROM chunks via HostPointer(EmbCommAreaPtr->fep_buffer_start)       |
+-------------------------------------------+-------------------------------------------+
                                            |
                                            v
+---------------------------------------------------------------------------------------+
| MACINTOSH HOST RESPONDS (IFEP.c)                                                      |
| 1. ReadDevicePROMChunk(): Copies Device-PROM into shared buffer                       |
| 2. Copies IFEP-Kernel into memory                                                     |
| 3. Sets guest_status = RunningGuestStatus                                             |
| 4. Hands over execution to IFEP-Kernel listener                                       |
+---------------------------------------------------------------------------------------+
```

### 3.1 Memory Mapping Constants
- **`BootROMBaseAddress`**: Physical address `0o777400000` (octal `027764` $\times 2^{16}$).
- **`EmbCommArea`**: Physical memory octal `001011000`–`001011004`.
- **`BaseRegisterChunkSize`**: 64 KiB ($2^{16}$ bytes).
- **`guest_status` values** (`embed.h`):
  - `UninitializedGuestStatus (0)`: Guest halted / awaiting bootloader.
  - `BrokenGuestStatus (1)`: Initialization error / alert.
  - `InitializingGuestStatus (2)`: Running in BootROM or Device-PROM.
  - `RunningGuestStatus (3)`: FEP kernel actively executing.

---

## 4. Applicability to XL1200 Emulation

### 4.1 Can `Device-PROM` Replace `FEP 3.30` for Physical XL1200 Emulation?
**NO.**
- `Device-PROM` cannot cold-boot an emulated physical XL1200 motherboard.
- If executed on physical XL1200 hardware, it will immediately poll `embCommunicationArea` (`0o001011000`) for host queues that do not exist on a standalone motherboard, and will never initialize the hardware WD33C93 SCSI chip or Merlin video framebuffer.

### 4.2 Can `Device-PROM` Be Used for Coprocessor Emulation in `xl1200-emu`?
**YES (Highly Recommended Alternative Path)!**
- Implementing full physical emulation of the Western Digital WD33C93 SCSI chip, ESDI controller, and Merlin framebuffer is a massive undertaking.
- By implementing the **Embedded Life-Support Protocol** (`embed.c`, `embed.h`, `Cold-Load.c`) in Rust within `xl1200-emu`, we can load `Device-PROM` at `0o777400000` and `IFEP-Kernel` into RAM.
- In this mode, the Rust emulator serves as the life-support host:
  - Terminal I/O is piped through standard console/pty channels.
  - Disk I/O is piped to virtual raw files (`.ilod`).
  - No complex WD33C93 state machine is needed to achieve a running FEP prompt!

### 4.3 Can `IFEP-Kernel` Be Used for XL1200 Emulation?
**YES.**
- `IFEP-Kernel` (`IFEP promH`, 245 KiB, 49,019 words) is the **complete, universal Ivory FEP operating system**.
- Once a bootloader (either `FEP 3.30` via SCSI or `Device-PROM` via life-support) initializes the memory map, it transfers execution to `IFEP-Kernel`.
- It can be stored on a virtual `FEP0:>` disk partition as `>I330-kernel.fep` or injected directly into memory at cold boot.

---

## 5. Dual-Mode Architecture for `xl1200-emu`

Based on this analysis, the emulator should support two distinct execution profiles:

```text
================================================================================
Profile A: Standalone XL1200 Hardware (Default)
================================================================================
- Boot ROM:         ivory-fep-roms/fep330/rom.dump (IFEP promJ, 128 KiB)
- Storage:          Emulated WD33C93 SCSI Controller (1280 bytes/sector)
- Console:          Emulated Merlin Video Framebuffer & Keyboard UART
- FEP Kernel:       Loaded by promJ from FEP0:>I330-kernel.fep

================================================================================
Profile B: Coprocessor / Life-Support Host (Rapid Bring-up Mode)
================================================================================
- Boot ROM:         docs/reference/macivory/fep/Device-PROM (IFEP promE, 85 KiB)
- Storage:          Host Life-Support SCSI & Pseudo-Disk Queues (embCommunicationArea)
- Console:          Host Life-Support Cold-Load Stream (Terminal window)
- FEP Kernel:       docs/reference/macivory/fep/IFEP-Kernel (Injected into RAM)
```
