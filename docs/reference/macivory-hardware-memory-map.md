# MacIvory (Model 1, 2, 3) Hardware Memory Map & NuBus Architecture

The **MacIvory** family consists of Apple Macintosh NuBus coprocessor boards (Model 1, Model 2, and Model 3) integrating the Symbolics Ivory Lisp processor into Apple Macintosh II and Quadra systems.

Ground truth sources:
- [`genera-original/sys.sct/embedding/macivory/`](file:///home/pl/projects/ivory/genera-original/sys.sct/embedding/macivory/)
- [`genera-original/sys.sct/embedding/macivory/embed.h`](file:///home/pl/projects/ivory/genera-original/sys.sct/embedding/macivory/embed.h)
- [`genera-original/sys.sct/embedding/embCommunicationArea.h`](file:///home/pl/projects/ivory/genera-original/sys.sct/embedding/embCommunicationArea.h)
- MacIvory disk image: [`macivory/MacIvory_Virginal_9GB.img`](file:///home/pl/projects/ivory/macivory/MacIvory_Virginal_9GB.img)
- Extracted PROMs: [`docs/reference/macivory/fep/Device-PROM`](file:///home/pl/projects/ivory/docs/reference/macivory/fep/Device-PROM) and `IFEP-Kernel`

---

## 1. NuBus Address Spaces & Model Differences

Macintosh NuBus provides 32-bit physical addressing divided into **Standard Slot Space** (16 MB per slot) and **Super Slot Space** (256 MB per slot):

```
NuBus Space                   Address Range              Size       Purpose
--------------------------------------------------------------------------------
Standard Slot Space 's'       0xFs00_0000 - 0xFsFF_FFFF   16 MB      Board Control Registers & ROM
Super Slot Space 's'          0xSs00_0000 - 0xSsFF_FFFF  256 MB      Ivory Main RAM Window
```
*(where `s` is the physical NuBus slot number `0x9` through `0xE`, and `S` corresponds to super slot mapping `0x9`..`0xE`)*.

### Hardware Model Generations
| Feature | MacIvory Model 1 | MacIvory Model 2 | MacIvory Model 3 |
|---|---|---|---|
| **Ivory Silicon** | Revision 1 | Revision 2 / 3 | Revision 4 |
| **Main RAM Architecture** | Host Macintosh RAM via NuBus mapping | Host Macintosh RAM via NuBus mapping | **Dedicated Onboard RAM** |
| **Max Physical Memory** | Host memory limit (typically 8–16 MB) | Host memory limit (typically 16–32 MB) | **8 MegaWords** (`0x0080_0000`, 32 MB tagged) |
| **Host System Compatibility** | Mac II, IIx, IIcx (68020 / 68030) | Mac IIci, IIfx (68030) | Mac IIfx, Quadra 700/900/950 (68040) |
| **Boot PROM** | `Device-PROM` (17,120 words) | `Device-PROM` (17,120 words) | `Device-PROM` (17,120 words) |

On the MacIvory Model 3, memory is defined in C life support header `Ivory.h` as:
```c
#define MacIvoryModel3MaxMemory 0x00800000L  /* 8 MegaWords = 32 MB */
```

---

## 2. Endianness & Data Interchange Protocol

The host Macintosh uses Motorola 680x0 processors (**Big-Endian**), while the Ivory processor is **Little-Endian**:

### A. Identifier Handshake
- Macintosh MPW C code defines:
  ```c
  #define EMB_IDENTIFIER 'DBME'  /* Big-endian ASCII bytes: 0x44, 0x42, 0x4D, 0x45 */
  ```
- In Big-Endian memory, bytes are laid out as `0x44, 0x42, 0x4D, 0x45`.
- Little-Endian Ivory reads this 32-bit word as `"EMBD"` (`0x44424D45`).

### B. Bitfield Allocation Duality
- In MPW C / GCC Big-Endian struct definitions (`embed.h`):
  ```c
  struct {
      long reserved : 20;
      long error    : 4;
      long status   : 8;
  } fep;
  ```
- Because 68k bitfields are packed MSB-to-LSB, `status:8` occupies bits `<7:0>`. Ivory reads `status` directly from the low byte.

### C. String & Buffer Swapping
Raw ASCII strings and network packet buffers transferred between the Mac OS life-support driver and Ivory require 32-bit word swapping (`bswap32_block`).

---

## 3. EMB-COMMUNICATION-AREA Structure

The communication block acts as the shared-memory nexus between Mac OS and Ivory:

```
Field Name                Offset (Words)   Description
--------------------------------------------------------------------------------
identifier                         +0x00   Magic 'DBME' / 'EMBD' (0x44424D45)
version                            +0x01   Communication area protocol version
fep_status                         +0x02   FEP operating status & run state
host_status                        +0x03   Macintosh host life support run state
fep_to_host_queue_ptr              +0x04   Pointer to FEP console output FIFO
host_to_fep_queue_ptr              +0x05   Pointer to FEP console input FIFO
cold_load_stream_ptr               +0x06   Pointer to Cold Load drawing ring
disk_channel_ptr                   +0x07   Pointer to embDiskChannel block
network_channel_ptr                +0x08   Pointer to embNetworkChannel block
host_ram_base                      +0x09   Host physical base address for DMA
```

### A. Cold Load Drawing Stream Opcodes
During initial cold booting before full window systems start, Ivory transmits graphics commands to the Macintosh life-support window via the cold load stream.

Drawing command words pack the opcode in bits `<31:24>`:
```c
op_code = (word >> 24) & 0xFF;
payload = word & 0x00FFFFFF;
```
- Opcode `0x01`: Set Drawing Cursor X/Y position.
- Opcode `0x02`: Draw Character Glyph (`payload & 0xFF` = ASCII character).
- Opcode `0x03`: Draw Bit Block / Run-Length span.
- Opcode `0x04`: Scroll Rectangular Region.
- Opcode `0x05`: Clear Screen / Rectangle.

### B. Life Support Disk RPC (`embDiskChannel`)
Ivory delegates all disk I/O to the Macintosh host application:
- Reads/writes Ivory virtual disk partitions stored as flat Macintosh disk image files (e.g. `MacIvory_Virginal_9GB.img`) or direct SCSI disk drives.
- Asynchronous completion signaling via NuBus interrupt or poll vector.

### C. Life Support Network Channel (`embNetworkChannel`)
- Dual ring buffers (transmit and receive).
- Ivory network driver encapsulates Chaosnet or IP packets in Ethernet format and queues them to Mac OS.
- Mac OS life support driver transmits packets onto local AppleTalk/Ethernet cards via MacTCP or OpenTransport.

---

## 4. Boot ROM Firmware Split (`Device-PROM` vs `IFEP-Kernel`)

Unlike the standalone XL1200 which boots from physical 5-byte packed EPROMs (`rom.dump`), MacIvory firmware is split into two modules:

1. **`Device-PROM` (`IFEP promE`, 17,120 words)**:
   - Contains NuBus bus-master initialization, Macintosh slot detection, and NuBus communication channel drivers.
   - Resident on the MacIvory board's onboard ROM chip.
2. **`IFEP-Kernel` (`IFEP promH`, 49,019 words)**:
   - Contains the full FEP operating system kernel, command interpreter, disk pack reader, and Genera cold loader.
   - Loaded into RAM above the 17,120-word boundary (`KERNEL_RAM_BASE`), allowing seamless cross-module calls between ROM drivers and the operating system kernel.
