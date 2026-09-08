# Symbolics Ivory Hardware Memory Maps & I/O Information Spaces

## 1. Overview & Architectural Foundations

The Symbolics Ivory processor is a 40-bit tagged architecture. Every memory word consists of:
- **Bits <39:38>**: CDR code (2 bits: `Normal` = 0, `Error` = 1, `Nil` = 2, `Next` = 3 / `Jump`).
- **Bits <37:32>**: Data Type tag (DTP, 6 bits, values `0o00` through `0o77`).
- **Bits <31:0>**: Payload (32 bits, containing pointers, fixnums, immediate instructions, or raw data).

All physical memory addressing on Ivory is **word-addressed** (address increments refer to 40-bit words, not 8-bit bytes).

### A. Physical Address Bus vs Virtual Address Space

```
+-------------------------------------------------------------------------------+
|                      Ivory Physical Bus Space (28-bit, 256 MW)                |
+---------------------------------------+---------------------------------------+
|  Zone 31 VMA=PMA Window (0x0000_0000  |  Extended Physical Memory (Bit 27=1)  |
|      to 0x07FF_FFFF / 128 MW)         |      (0x0800_0000 to 0x0FFF_FFFF)     |
+---------------------------------------+---------------------------------------+
| - Main RAM (up to 127.875 MW)         | - Demanded Paged via PHT / Zones 1-30 |
| - Framebuffers & Memory-Mapped I/O    | - Not accessible via Zone 31          |
| - Boot ROM (0o777400000, 64 KW)       |                                       |
| - I-Bus Registers (0o777600000, 64 KW)|                                       |
+---------------------------------------+---------------------------------------+
```

1. **28-Bit Physical Address Bus**:
   - Hardware Ivory implementations support up to 28 bits of physical word addressing ($2^{28} = 268,435,456$ words = 256 MegaWords / 1,280 MB raw tagged storage).
2. **Zone 31 VMA=PMA Window (`%WIRED-ZONE` / `%VMA-EQUALS-PMA`)**:
   - Virtual addresses in Zone 31 (`0xF800_0000`–`0xFFFF_FFFF`, octal `0o37000000000`–`0o37777777777`) bypass the Page Hash Table (PHT) translation.
   - The top 5 virtual address bits `<31:27>` are stripped to 0, providing a 27-bit unmapped physical address window ($2^{27} = 128\text{ MegaWords}$).
   - **Critical Architectural Boundary**: Physical memory residing at or above 128 MW (bit 27 = 1) cannot be accessed through Zone 31 because `VMA & 0x07FF_FFFF` truncates bit 27. Such memory must be mapped through virtual demand paging via the Page Hash Table in Zones 1..30.
3. **Paging Metrics**:
   - **Page Size**: 256 words per page (bits `<7:0>` represent offset within page).
   - **Quantum Size**: 65,536 words per quantum (256 pages).

---

## 2. Platform Comparison Matrix

| Architectural Feature | XL1200 / Merlin Standalone | UX1200 / Merlin Coprocessor | NXP1000 / Domino ("Minima") | MacIvory (Model 1, 2, 3) |
|---|---|---|---|---|
| **Form Factor** | Standalone workstation motherboard | VMEbus slave board in Sun-3 / Sun-4 | 19" rackmount headless server | Apple NuBus coprocessor card |
| **Main RAM Boundary** | **8 MegaWords** (`0x0080_0000`) | Allocated from host / onboard | Up to 8 MW onboard | Model 1/2: host RAM; Model 3: 8 MW |
| **Guard Band** | `0x0080_0000`–`0x0087_FFFF` (0.5 MW) | Platform dependent | N/A (Dedicated SRAM buffer) | Guarded NuBus window |
| **Console / Display** | 1280x1024 monochrome FB (`0x0088_0000`) | Headless; Life Support SunView/X11 | Headless; Serial / 8032 Mailbox | Headless; Mac window blit / Cold Load |
| **I/O & DMA Buffer** | 8 KW SCSI buffer (`#o10000050000`) | Host-side shared memory buffers | 32 KW SRAM (`#x4A000000`) | Host-side NuBus buffers |
| **SCSI Subsystem** | WD33C93 at `#o10400250000` | Host SCSI RPC via life-support | WD33C93 on Domino I/O bus | Host SCSI RPC via life-support |
| **Ethernet** | Intel 82586 / 82596 on motherboard | Bridged via Sun `le0`/`ie0` | Dual Intel 82596 (`#x48000000/80`) | Bridged via Mac OpenTransport/MacTCP |
| **Auxiliary Processor / RTC** | Merlin ECO & standard timers | VME interrupt generator | Intel 8032 MCU (`#x41000000`), DS1286 RTC | Mac Toolbox handshake |
| **Life Support Protocol** | Native hardware drivers & FEP | `EMB-COMMUNICATION-AREA` ('EMBD') | Native FEP & 8032 Mailbox | `EMB-COMMUNICATION-AREA` ('EMBD') |

---

## 3. Universal Firmware & System Spaces

All Ivory systems share identical top-of-Zone-31 structures mandated by the Ivory CPU architecture and FEP boot roms:

```
Address Range (Octal)     Size     Description
--------------------------------------------------------------------------------
0o777400000 - 0o777577777  64 KW    Boot ROM (FEP EPROMs, chips 115988/115989)
0o777400100                         Ivory CPU Cold Reset Vector (Even Phase)
0o777600000 - 0o777777777  64 KW    I-Bus Device & Control Registers
0o001011000 - 0o001011004   5 W     FEP Communication Area (Wired Scratchpad)
```

### A. Boot ROM Diagnostic Entry Vectors
When bootstrapping or diagnosing Ivory hardware, the FEP boot ROM employs dispatch entry vectors prefixed with `0x00F80000` (representing unmapped Zone 31 physical offsets):
- `0x00f80003`: Memory test entry point.
- `0x00f80300`: Console UART test.
- `0x00f80500`: Cold boot dispatch routine.
- `0x00f86003`, `0x00f86103`, `0x00f86203`, `0x00f86303`: Hardware subsystem self-test vectors.
- `0x00f8a320`, `0x00f8d404`: Diagnostic exception and register dumping vectors.

When the target word in ROM has tag `Fixnum` (`0o01`), it is an authentic diagnostic entry point and must not be rejected by instruction dispatchers.

### B. FEP Communication Area (`0o001011000`–`0o001011004`)
Wired physical words 266,752 through 266,756 are used for passing cold-boot state between the FEP ROM and Genera:
- Word 0 (`0o001011000`): FEP Magic & Operating State.
- Word 1 (`0o001011001`): Pointer to Boot Arguments / Configuration Block.
- Word 2 (`0o001011002`): Physical Memory Size in Quanta.
- Word 3 (`0o001011003`): Cold Load Stream Descriptor.
- Word 4 (`0o001011004`): Error code or trap mailbox.

---

## 4. Endianness & Coprocessor Shared Memory (`EMB-COMMUNICATION-AREA`)

In coprocessor systems (MacIvory and Sun UX1200), the host CPU is Big-Endian (Motorola 680x0 or Sun SPARC), while the Ivory processor is Little-Endian:

### A. Magic Identifier
- Host C header definition (`embed.h`): `#define EMB_IDENTIFIER 'DBME'`.
- In Big-Endian host memory, the four bytes are `[0x44, 0x42, 0x4D, 0x45]`.
- When the Little-Endian Ivory processor reads this 32-bit word, it interprets the bytes as `"EMBD"` (`0x44424D45`).
- Firmware checks `(eq (%memory-read area) #x44424D45)` to verify that life support has initialized.

### B. Bitfield Allocation Duality
- In 68k MPW C / GCC Big-Endian struct layouts, bitfields are packed MSB-first:
  ```c
  struct {
      unsigned long reserved : 24;
      unsigned long status   : 8;
  } fep;
  ```
- On Ivory, bit `<7:0>` contains `status`. Software accessing host bitfields must adjust for MSB-first versus LSB-first bit numbering.

### C. String & Buffer Byte Swapping
When ASCII text streams (such as console output) or raw network packets are transmitted between Ivory and the host, 32-bit word byte swapping is mandatory (`bswap32_block`).

---

## 5. Detailed Platform Specifications

For full register maps, bitfield definitions, and hardware interface diagrams for specific platforms, consult the dedicated reference documents:

- [XL1200 Hardware Memory Map](file:///home/pl/projects/ivory/docs/reference/xl1200-hardware-memory-map.md)
- [UX1200 Hardware Memory Map](file:///home/pl/projects/ivory/docs/reference/ux1200-hardware-memory-map.md)
- [NXP1000 (Domino) Hardware Memory Map](file:///home/pl/projects/ivory/docs/reference/nxp1000-domino-hardware-memory-map.md)
- [MacIvory Hardware Memory Map](file:///home/pl/projects/ivory/docs/reference/macivory-hardware-memory-map.md)
