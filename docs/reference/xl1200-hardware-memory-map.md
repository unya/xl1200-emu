# XL1200 Hardware Memory Map & Register Reference

The Symbolics XL1200 (and XL1201, XL400) is built upon the **Merlin** standalone workstation motherboard architecture. It features native hardware controllers for monochrome video, SCSI, ESDI, serial communication, and Ethernet, integrated directly into Ivory's physical address bus.

---

## 1. Physical Memory Architecture

The Merlin architecture implements a 28-bit physical word bus ($2^{28} = 256\text{ MegaWords}$). Onboard RAM, framebuffer memory, and peripheral controllers are assigned strictly defined address windows:

```
Physical Address Range        Size       Description
--------------------------------------------------------------------------------
0x0000_0000 - 0x007F_FFFF     8 MW       Main Motherboard RAM (Standard Config)
0x0080_0000 - 0x0087_FFFF   0.5 MW       Guard Gap (Unmapped Guard Band)
0x0088_0000 - 0x0088_FFFF    64 KW       Monochrome Video Framebuffer (1280x1024)
0x0088_0000 - 0x0088_0010    16 W        Motherboard Peripheral Control Registers
0x0A00_000C                    1 W        Merlin-II Interrupt Status Register
0x00F8_0000 - 0x00FF_FFFF   512 KW       Zone 31 Mirror / Boot ROM Alias Window
0x07F8_0000 - 0x07FF_FFFF   512 KW       Top of Zone 31 (Boot ROM & I-Bus Devices)
  0x07F8_0000 (0o777400000)  64 KW       FEP Boot EPROMs (Chips 115988 & 115989)
  0x07F8_0100 (0o777400100)    1 W       Ivory CPU Cold Reset Vector
  0x07FC_0000 (0o777600000)  64 KW       I-Bus Device & Control Registers
```

### A. The 8 MegaWord RAM Boundary & Guard Gap
On physical XL1200 hardware:
- Main RAM is configured to **8 MegaWords (8,388,608 words / 32 MB tagged memory)** spanning `0x0000_0000` to `0x007F_FFFF`.
- The 0.5 MW guard gap from `0x0080_0000` to `0x0087_FFFF` protects video framebuffer timing and memory bus arbitration from RAM wrap-around or unaligned burst access.
- Contiguous RAM expansion above 8 MW requires daughterboards mapped above the peripheral window or addressed via virtual paging in Zones 1..30.

### B. Monochrome Framebuffer (`0x0088_0000` / `0o0042000000`)
- Standard resolution: 1280 pixels wide by 1024 scanlines high.
- Pixel format: 1 bit per pixel (monochrome), 32 pixels per 32-bit word payload.
- Scanline pitch: 40 words per line ($40 \times 32 = 1280$ pixels).
- Total screen memory: $1024 \times 40 = 40,960$ words (~40 KWords), fitting comfortably in the 64 KW video window.
- Directly accessible by the Ivory CPU without life-support proxying.

---

## 2. Motherboard Control & Interrupt Registers

Ground truth definitions from [`genera-original/sys.sct/i-sys/io-register-definitions.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/i-sys/io-register-definitions.lisp).

### A. Merlin ECO Register
Tracks motherboard hardware revision and daughterboard configuration:
- `%%merlin-eco-register-main` (`(byte 4 0)`): Motherboard silicon/hardware revision.
- `%%XL1201-eco-subfield-main` (`(byte 1 3)`): Bit 3 flag indicating XL1201 variant.
- `%%merlin-eco-register-memory-0` (`(byte 4 4)`): Memory Board #0 revision.
- `%%merlin-eco-register-memory-1` (`(byte 4 8)`): Memory Board #1 revision.
- `%%merlin-eco-register-memory-2` (`(byte 4 12)`): Memory Board #2 revision.
- `%%merlin-eco-register-io-0` (`(byte 4 16)`): I/O Expansion Board #0 revision.
- `%%merlin-eco-register-io-1` (`(byte 4 20)`): I/O Expansion Board #1 revision.
- `%%merlin-eco-register-io-2` (`(byte 4 24)`): I/O Expansion Board #2 revision.

### B. Merlin Interrupt Registers
- **Merlin-I Architecture**: Interrupt status register located at I-Bus offset `#x201`.
- **Merlin-II Architecture**: Interrupt status register mapped into physical memory at `#x0A00000C` (`%merlin-ii-interrupt-register`).

#### Bitfield Assignments:
```
Bit(s)   Signal / Source
--------------------------------------------------------------------------------
0        Timer 2 Interrupt (High Priority)
1        Timer 1 & Timer 0 Interrupt (Low Priority)
2        VME Low Priority Interrupt (Merlin-II)
3        VME High Priority Interrupt (Merlin-II)
4..6     VME Bus Error / Slave Interrupts (Merlin-I)
8        SCSI Controller Interrupt (WD33C93)
9        SCSI Trigger
10       SCSI DMA Overrun
11       SCSI Reset
12       ESDI Controller Interrupt
13       ESDI Trigger
14       ESDI DMA Overrun
15       ESDI Cable Fault
16       Serial Controller Interrupt (Z8530 SCC)
17       Serial DMA Interrupt
18       Ethernet Controller Interrupt (Intel 82586 / 82596)
20..31   I/O Board #1 Mirrored Interrupt Channels
```

---

## 3. Merlin SCSI Subsystem Architecture

The XL1200 integrates a Western Digital WD33C93 SCSI controller paired with dedicated DMA sequencer logic and an 8 KWord SRAM buffer.

Ground truth definitions from [`genera-original/sys.sct/i-sys/merlin-scsi-hardware.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/i-sys/merlin-scsi-hardware.lisp):

| Constant / Register | Physical Address (Octal) | Purpose |
|---|---|---|
| `%Merlin-SCSI-control-register` | `#o10400250000` | SCSI Bus & Controller Control |
| `%Merlin-SCSI-start-wrap-register` | `#o10400320000` | DMA Transfer Initiation & Buffer Wrap |
| `%Merlin-SCSI-dma-counter` | `#o10400334000` | SCSI DMA Word Transfer Counter |
| `%Merlin-SCSI-overrun-register` | `#o10400324000` | FIFO / Buffer Overrun Detection |
| `%Merlin-SCSI-trigger-register` | `#o10400330000` | Hardware Trigger / Strobing |
| `%Merlin-SCSI-poll-register-write-base` | `#o10400274000` | Status Polling Write Base |
| `%Merlin-SCSI-poll-register-read-base` | `#o10400274400` | Status Polling Read Base |
| `%Merlin-SCSI-I/O-buffer-address` | `#o10000050000` | 8 KWord Dedicated SCSI DMA SRAM Buffer |

- **SCSI DMA Buffer Size**: Exactly `#o20000` words (8,192 words = 8 KWords). Disk and tape blocks are buffered here prior to transfer to/from main memory.

---

## 4. Ethernet, Serial & Peripheral Controllers

- **Ethernet**: Intel 82586 (Merlin-I) or Intel 82596 (Merlin-II) high-performance 10 Mbps Ethernet controller mapped into the motherboard I-Bus space. Supports native Chaosnet and TCP/IP frame encapsulation.
- **Serial Ports**: Zilog Z8530 Dual Serial Communications Controller (SCC) providing two RS-232 serial channels (FEP console and auxiliary serial stream). Supported by dedicated hardware serial DMA.
- **Timers**: Three programmable interval timers (Timers 0, 1, and 2) generating microsecond-accurate periodic interrupts for scheduler timeslicing and clock tracking.

---

## 5. Boot Lifecycle & Entry Points

1. **Power-On / Hardware Reset**:
   - Program Counter initializes to `0o777400100` (Even phase) in the Boot ROM (`fep330/rom.dump`).
2. **Diagnostic Stepping**:
   - Executes initial ROM diagnostic vector (150 cycles) testing internal registers, ALU flags, and bus integrity.
3. **FEP Kernel Handshake**:
   - Initial boot state and memory size are written to the wired FEP Communication Area at `0o001011000`–`0o001011004`.
4. **Console Initialization**:
   - Initializes monochrome video memory at `0x0088_0000` or falls back to Z8530 serial console if video hardware is absent.
