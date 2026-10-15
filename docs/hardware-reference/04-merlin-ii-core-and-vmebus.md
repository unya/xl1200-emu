# Volume 4: Merlin-II Motherboard Core, Timers, Interrupts & VMEbus Architecture

**Target Platforms:** Symbolics XL1200 / XL1201 Workstation & UX1200S VMEbus Coprocessor  
**Primary Ground-Truth Sources:**
- `genera-original/sys.sct/i-sys/io-register-definitions.lisp` (Merlin-II I-Bus & C-Bus register bitfields)
- `genera-original/sys.sct/i-sys/vme-defs.lisp` & `genera-original/sys.sct/i-sys/vme-bus.lisp` (VMEbus master/slave maps)
- `genera-original/sys.sct/i-sys/i-clocks.lisp` & `genera-original/sys.sct/i-sys/audio.lisp` (Clocks, timers, speaker)
- `genera-original/sys.sct/i-sys/interrupts.lisp` & `genera-original/sys.sct/i-sys/configuration.lisp`
- `genera-original/sun/sun-ux-support/src/ivory_reset.c` & `life.h`
- `docs/reference/extracted/xl_users_guide.txt`

---

## 1. The Merlin-II Hardware Platform (`XL1200` vs. `UX1200S`)

Both the **Symbolics XL1200 / XL1201** standalone workstation and the **Symbolics UX1200S** Sun-3/Sun-4 embedded coprocessor are built on the **Merlin-II** 6U VMEbus processor architecture powered by Revision 3 / Revision 4 Ivory VLSI processors (`configuration.lisp:20-185`, `xl_users_guide.txt:25-120`):

| Characteristic | Symbolics XL1200 / XL1201 | Symbolics UX1200S |
| :--- | :--- | :--- |
| **System Role** | Standalone VMEbus Workstation (`vme_syscon = 1`, Slot 1 System Controller) | Embedded VMEbus Coprocessor Card inside a Sun-3 or Sun-4 VME chassis (`vme_syscon = 0`) |
| **Chassis** | XL1200: 11-slot 6U VMEbus deskside cardcage<br>XL1201: 4-slot 6U VMEbus desktop cardcage | Occupies 1 processor slot (+ optional memory expansion slot) in host Sun VME backplane |
| **Boot Mechanism** | Physical on-board FEP Boot PROMs (`115988` + `115989` at `#o777400000`) -> loads FEP kernel from local SCSI/ESDI disk | Host SunOS `ivory_reset` halts/resets Ivory via VME; Boot PROM initializes board and enters shared-memory Embedded Life Support (`EmbCommArea` at `#xF8000100`) |
| **On-Board Peripherals Populated** | Full workstation I/O suite: Monochrome console VRAM (`#x00880000`), Keyboard/Mouse/Serial DMA, WD33C93A / AIC-6250 SCSI, Intel 82586 Ethernet, MK48T02 NVRAM/TOD | Core Merlin-II CPU, FPA, Interval Timer, Interrupt Controller, and VMEbus Master/Slave bridge (all disk, network, console, and X11 window I/O is mediated by the Sun host via shared memory) |

### 1.1 Internal Bus Hierarchy (I-Bus, B-Bus, C-Bus)

The Merlin-II board is organized around three internal buses (`io-register-definitions.lisp:15-165`):
1. **I-Bus (Ivory Local Bus — 40-bit)**: Connects the Ivory VLSI processor, optional Weitek floating-point coprocessor, 64 KWord FEP Boot PROM (`#o777400000`–`#o777577777`), and the core I-Bus processor control registers (`#xFFFE0000`–`#xFFFE0002`, `#xFFFF0120`).
2. **B-Bus (Memory / Block Bus — 40-bit + 7-bit ECC)**: High-speed synchronous memory bus connecting 40-bit ECC DRAM modules (`0x00000000`–`0x007FFFFF`), the monochrome video framebuffer (`0x00880000`), and the 4-word B-Bus $\leftrightarrow$ C-Bus DMA transceivers.
3. **C-Bus (Control & Peripheral Bus — 32-bit)**: Connects the Interval Timer, Interrupt Controller, VMEbus Master/Slave interface (`#x0A000000`–`#x0A00000F`), and on-board XL1200 peripherals (`#x09000000`–`#x0F000000`).

---

## 2. Complete Physical Memory Address Map (`XL1200` & `UX1200S`)

All physical addresses (`PMA`) below `0x08000000` (128 MW) can be accessed either via unmapped **Zone 31** (`VMA = 0xF8000000 | PMA`) or via `DTP-PHYSICAL-ADDRESS` (`#o40`). Physical addresses $\ge \text{0x08000000}$ must be accessed via **`DTP-PHYSICAL-ADDRESS` (`#o40`)** (or mapped through the PHT):

| Physical Address (`PMA` Hex) | Zone 31 VMA (Hex / Octal) | Size | Target Subsystem | Platform |
| :--- | :--- | :--- | :--- | :--- |
| `0x00000000` – `0x007FFFFF` | `0xF8000000` – `0xF87FFFFF`<br>(`#o37000000000`..`#o37037777777`) | 8 MegaWords (40 MB) | **Contiguous Main ECC DRAM** (Wired low memory: `0x00000100` `EmbCommArea`, `0x00040000` Trap Vector, `0x00041200` FEP Comm Area) | XL1200 & UX1200S |
| `0x00800000` – `0x0087FFFF` | `0xF8800000` – `0xF887FFFF` | 0.5 MegaWords | **Unmapped Guard Gap** (Main RAM never crosses `0x00800000` on Merlin-II) | XL1200 & UX1200S |
| `0x00880000` – `0x008FFFFF` | `0xF8880000` – `0xF88FFFFF`<br>(`#o37042000000`..`#o37043777777`) | 512 KWords | **Monochrome Console Video Framebuffer (VRAM)** (`1152x896` or `800x1120` 1-bpp, 32 pixels/word) | XL1200 |
| `0x07F80000` – `0x07F9FFFF` | `0xFFF80000` – `0xFFF9FFFF`<br>(`#o37777400000`..`#o37777577777`) | 64 KWords (128 KiB) | **FEP Boot PROM (`115988` + `115989`)** (Reset vector at `0x07F80040` / `#o777400100`) | XL1200 & UX1200S |
| `0x07FE0000` – `0x07FE0002` | `0xFFFE0000` – `0xFFFE0002`<br>(`#o37777400000`..`2` in I-Bus) | 3 Words | **Merlin-II I-Bus Processor Config, Control & Memory Control Registers** | XL1200 & UX1200S |
| `0x07FF0120` | `0xFFFF0120` (`#o37777600440`) | 1 Word | **Merlin-II Console Monitor Shape Register** | XL1200 |
| `0x09000000` – `0x09000001` | *(Use `DTP-PHYSICAL-ADDRESS`)* | 2 Words | **Adaptec AIC-6250 SCSI Protocol Chip** (`+0` Addr/Status, `+1` Reg Data) | XL1200 (Early) |
| `0x0A000000` – `0x0A00000F` | *(Use `DTP-PHYSICAL-ADDRESS`)* | 16 Words | **Merlin-II C-Bus Core Registers** (Timers, Audio, B/C Transceivers, VME Control, Interrupt Controller) | XL1200 & UX1200S |
| `0x0B000000` – `0x0B000001` | *(Use `DTP-PHYSICAL-ADDRESS`)* | 2 Words | **Western Digital WD33C93A SCSI Controller** (`+0` AuxStatus/Addr, `+1` Data) | XL1200 |
| `0x0C000000` – `0x0DFFFFFF` | *(Use `DTP-PHYSICAL-ADDRESS`)* | — | **On-Board Serial / Keyboard / Mouse / Console DMA Channels** | XL1200 |
| `0x0E000000` – `0x0E0007FF` | *(Use `DTP-PHYSICAL-ADDRESS`)* | 2,048 Words | **Mostek MK48T02 2KB NVRAM & Time-of-Day (TOD) Clock** (1 byte per word in `<7:0>`; TOD at `#x0E0007F8`–`#x0E0007FF`) | XL1200 |
| `0x0F000000` | *(Use `DTP-PHYSICAL-ADDRESS`)* | 1 Word | **Intel 82586 Ethernet Channel Attention (`CA`) Port** | XL1200 |
| `0x20000000` – `0x3FFFFFFF` | *(Use `DTP-PHYSICAL-ADDRESS`)* | 512 MW Window | **VMEbus Master Access Windows** (`A32`, `A24`, `A16` / `D32`, `D16`, `D8` encoded in address bits) | XL1200 & UX1200S |

---

## 3. Merlin-II I-Bus Core Registers (`#xFFFE0000`–`#xFFFE0002`, `#xFFFF0120`)

### 3.1 Processor Configuration Register (`#xFFFE0000`, Read-Only, `io-register-definitions.lisp:18-45`)

| Bit Range | Symbolic Name | Description |
| :--- | :--- | :--- |
| `<3:0>` | *(Unused)* | Reserved |
| `<7:4>` | `%%PROCESSOR-CONFIG-ECO-JUMPER` | 4-bit board ECO level jumper ID |
| `<11:8>` | `%%PROCESSOR-CONFIG-BOARD-REV` | 4-bit Merlin-II PCB hardware revision |
| `<15:12>` | `%%PROCESSOR-CONFIG-CLOCK-RATE` | Processor oscillator period code |
| `<16>` | `%%PROCESSOR-CONFIG-CONSOLE-PRESENT-L` | Active-low (`0` = on-board monochrome framebuffer & console present [XL1200]; `1` = headless/embedded [UX1200S]) |
| `<17>` | `%%PROCESSOR-CONFIG-VME-SYSCON` | `1` if board is jumped as VMEbus Slot 1 System Controller (XL1200); `0` if slave/non-syscon (UX1200S) |

### 3.2 Processor Control Register (`#xFFFE0001`, Read/Write, `io-register-definitions.lisp:47-105`)

| Bit Range | Symbolic Name | Description |
| :--- | :--- | :--- |
| `<0>` | `%%PROCESSOR-CONTROL-IVORY-HALT` | `1` = Halt Ivory processor clock/sequencer; `0` = Run |
| `<1>` | `%%PROCESSOR-CONTROL-IVORY-RESET` | `1` = Assert hardware reset to Ivory CPU (forces PC to `#o777400100` Even when released) |
| `<2>` | `%%PROCESSOR-CONTROL-CBUS-RESET` | `1` = Reset all on-board C-Bus peripherals |
| `<3>` | `%%PROCESSOR-CONTROL-VME-SYSRESET` | `1` = Drive `SYSRESET*` onto VMEbus backplane (when `vme_syscon == 1`) |
| `<4>` | `%%PROCESSOR-CONTROL-BUS-LOCK` | `1` = Lock B-Bus / VME arbitration |
| `<5>` | `%%PROCESSOR-CONTROL-STEP-CLOCK` | Toggle to single-step Ivory clock while `IVORY-HALT == 1` |
| `<7:6>` | `%%PROCESSOR-CONTROL-QUAD-LATCH` | 2-bit word selector (`0..3`) for the 4-word B-Bus $\leftrightarrow$ C-Bus block transceivers (`#x0A000004`–`#x0A000007`) |
| `<8>` | `%%PROCESSOR-CONTROL-RUN-LIGHT` | `1` = Illuminate board/chassis Run LED |
| `<9>` | `%%PROCESSOR-CONTROL-DISABLE-CACHE` | `1` = Disable external board cache |
| `<10>` | `%%PROCESSOR-CONTROL-FAST-CLOCK` | `1` = Switch Ivory from boot/diagnostic slow clock to full-speed operational clock |
| `<18:11>` | `%%PROCESSOR-CONTROL-LED-SEGMENTS` | 8-bit diagnostic 7-segment + decimal-point LED display on PCB edge |

### 3.3 Memory Control Register (`#xFFFE0002`, Read/Write, `io-register-definitions.lisp:107-130`)
Controls main DRAM ECC single-bit error correction enable, double-bit uncorrectable ECC trap enable, syndrome latch clear, and DRAM refresh timer parameters.

---

## 4. Merlin-II C-Bus Registers, Timers & Interrupt Controller (`#x0A000000`–`#x0A00000F`)

### 4.1 Complete C-Bus Register Map (`io-register-definitions.lisp:132-343`)

| Physical Address | Symbolic Name | R/W | Description |
| :--- | :--- | :---: | :--- |
| `0x0A000001` | `%CBUS-INTERVAL-TIMER-COUNTER` | R/W | 32-bit programmable countdown/up interval timer value (1 MHz / 1 $\mu\text{s}$ tick rate). |
| `0x0A000002` | `%CBUS-INTERVAL-TIMER-CONTROL` | R/W | Bit 0: Timer enable; Bit 1: Interrupt enable; Reading/writing clears timer expiration flag. |
| `0x0A000003` | `%CBUS-AUDIO-REGISTER` | R/W | Bit 0 (`%%AUDIO-SPEAKER-BIT`): Directly drives the console piezo/speaker cone (`audio.lisp:1-58`). |
| `0x0A000004` | `%CBUS-BBUS-TO-CBUS-WRITE` | W | Latches a 4-word B-Bus memory block into the B-to-C transceiver buffer. |
| `0x0A000005` | `%CBUS-BBUS-TO-CBUS-READ` | R | Reads the word selected by `QUAD-LATCH <7:6>` from the B-to-C transceiver buffer. |
| `0x0A000006` | `%CBUS-CBUS-TO-BBUS-WRITE` | W | Writes a word into slot `QUAD-LATCH <7:6>` of the C-to-B transceiver buffer. |
| `0x0A000007` | `%CBUS-CBUS-TO-BBUS-READ` | R | Flushes the 4-word C-to-B transceiver buffer into B-Bus main memory. |
| `0x0A000008` | `%CBUS-VME-TIMEOUT-REGISTER` | R/W | Configures VMEbus master bus-error timeout period. |
| `0x0A000009` | `%CBUS-VME-INTERRUPT-REQ-VECTOR` | R/W | Bits `<7:0>`: 8-bit VME interrupt vector; Bits `<10:8>`: VME IRQ level (`1..7`) asserted by Ivory toward VME host, or read during VME `IACK` cycle. |
| `0x0A00000A` | `%CBUS-VME-OWNERSHIP-REGISTER` | R/W | VMEbus mastership arbitration and release mode (`ROR` / `RWD`). |
| `0x0A00000B` | `%CBUS-BBUS-LOCK-REGISTER` | R/W | Atomic read-modify-write lock between VME slave accesses and Ivory B-Bus accesses. |
| `0x0A00000C` | `%CBUS-INTERRUPT-CONTROL-REGISTER` | R/W | Master C-Bus interrupt enable (`<12:0>`) and pending status (`<28:16>`) register. |
| `0x0A00000D` | `%CBUS-HOST-ITIMER-RETURN` | W | Clear/acknowledge interval timer interrupt. |
| `0x0A00000E` | `%CBUS-HOST-CLEAR-INTERRUPT` | W | Clears pending VME host-to-Ivory doorbell interrupt. |
| `0x0A00000F` | `%CBUS-HOST-ASSERT-INTERRUPT` | W | Asserts a VME host-to-Ivory doorbell interrupt (written by Sun host or self-test). |

### 4.2 Merlin-II Interrupt Control & Status Register (`#x0A00000C`, `io-register-definitions.lisp:187-284`, `interrupts.lisp`)

The 32-bit register at `#x0A00000C` combines **Interrupt Mask/Enable bits (Read/Write)** in the lower half (`<12:0>`) with **Interrupt Pending Status bits (Read-Only)** in the upper half (`<28:16>`). When `enable_all` (`<0>`) is `1` and any enabled source has its corresponding pending bit set (`(reg & 0x1FFF) & ((reg >> 16) & 0x1FFF)`), the Merlin-II board asserts the Ivory processor's hardware `IRQ*` input pin, setting `%%PREEMPT-REGISTER-INTERRUPT-PENDING` (`Bit 1` of `#o023`) and vectoring the CPU to `%TRAP-VECTOR-INTERRUPT` (`#o0053`):

| Enable Bit (R/W) | Pending Bit (RO) | Source Name | Hardware Interrupt Source |
| :---: | :---: | :--- | :--- |
| `<0>` | `<16>` | `ALL / ANY` | Master Interrupt Enable (`<0>`) / Logical OR of all enabled pending interrupts (`<16>`) |
| `<1>` | `<17>` | `SERIAL` | On-board Z8530 SCC Serial / Keyboard / Mouse / Console DMA interrupt |
| `<2>` | `<18>` | `SCSI` | On-board WD33C93A (`#x0B000000`) or AIC-6250 (`#x09000000`) SCSI interrupt |
| `<3>` | `<19>` | `ETHERNET` | On-board Intel 82586 Ethernet (`#x0F000000`) completion/receive interrupt |
| `<4>` | `<20>` | `VME-IRQ1` | Backplane VMEbus `IRQ1*` |
| `<5>` | `<21>` | `VME-IRQ2` | Backplane VMEbus `IRQ2*` |
| `<6>` | `<22>` | `VME-IRQ3` | Backplane VMEbus `IRQ3*` |
| `<7>` | `<23>` | `VME-IRQ4` | Backplane VMEbus `IRQ4*` (Default ESDI VME controller IRQ) |
| `<8>` | `<24>` | `VME-IRQ5` | Backplane VMEbus `IRQ5*` |
| `<9>` | `<25>` | `VME-IRQ6` | Backplane VMEbus `IRQ6*` |
| `<10>` | `<26>` | `VME-IRQ7` | Backplane VMEbus `IRQ7*` |
| `<11>` | `<27>` | `INTERVAL-TIMER` | On-board 1 MHz Interval Timer (`#x0A000001`) expiration |
| `<12>` | `<28>` | `HOST-DOORBELL` | VME Host-to-Ivory doorbell interrupt (set by writing `#x0A00000F`, cleared by `#x0A00000E`) |

---

## 5. VMEbus Master & Slave Bridge Architecture (`vme-defs.lisp`, `vme-bus.lisp`)

### 5.1 Ivory as VMEbus Master (`PMA 0x20000000`–`0x3FFFFFFF`)

When the Ivory CPU reads or writes a `DTP-PHYSICAL-ADDRESS` in the range `0x20000000`–`0x3FFFFFFF`, the Merlin-II C-Bus bridge initiates a VMEbus master cycle (`vme-defs.lisp:40-189`). Upper address bits select the VME Address Modifier (`AM`), data width (`D8`, `D16`, `D32`), and byte lane:
- **`A16` Short I/O Space (64 KB)**: Mapped in the `0x20000000` sub-window (`AM = #x29` non-privileged / `#x2D` supervisory). Used to control VME peripheral cards such as the Ciprico Rimfire 3220 ESDI disk controller (`#xFFFFB400`).
- **`A24` Standard Space (16 MB)**: Mapped with `AM = #x39` / `#x3D`. Used for VME color framebuffers (`Color-4` / `CMFB`), Sky Warrior array processors, and VME tape controllers.
- **`A32` Extended Space**: Mapped with `AM = #x09` / `#x0D` (or block transfer `#x0B` / `#x0F`).

### 5.2 Ivory as VMEbus Slave (Dual 64 MB Data/Tag Windows & Control Window)

External VMEbus masters (such as the Sun-3/Sun-4 host CPU in a **UX1200S** or VME bus-master DMA controllers like the Ciprico ESDI controller in an **XL1200**) access Ivory's 40-bit B-Bus memory through the Merlin-II VMEbus Slave Window (`vme-defs.lisp:190-260`, `genera-original/sun/sun-ux-support/src/life.h:61-65`, `ivory_reset.c:1-140`):

```
VMEbus Byte Offset from Board Base
0x00000000 +-------------------------------------------------------------------+
           |                        DATA AREA (64 MB)                          |
           |  Maps 16 MegaWords of Ivory B-Bus Memory (Word = Offset >> 2)     |
           |  32-bit VME Read/Write accesses Ivory bits <31:0> (%%Q-POINTER)   |
0x04000000 +-------------------------------------------------------------------+
           |                        TAG AREA (64 MB)                           |
           |  Maps 16 MegaWords of Ivory B-Bus Memory (Word = (Offset-64M)>>2) |
           |  32-bit VME Read/Write accesses Ivory bits <39:32> (%%Q-TAG)      |
           |  in bits <7:0> of the 32-bit VME data word                        |
0x08000000 +-------------------------------------------------------------------+
```

- **Endianness Preservation**: On big-endian VME hosts (Sun-3 68020/68030 and Sun-4 SPARC), a 32-bit big-endian VME longword write of value `0x454D4244` (`'EMBD'`) to the Data Area places `0x454D4244` directly into bits `<31:0>` of the 40-bit Ivory word. When transferring byte arrays or ASCII strings between a big-endian VME master and Ivory (which unpacks `ART-STRING` characters little-endian from `<7:0>` to `<31:24>`), 32-bit byte-swapping (`bswap32`) is required (`vme-defs.lisp:245-290`).
- **Host VME Control Register Window (`Offset +0x05000000`, `ivory_reset.c`)**:
  On the UX1200S, the Sun host maps the Merlin-II board's control registers at VME offset `0x05000000` (inside the upper half of the board's VME decode space) to:
  1. Assert `IVORY-HALT` and `IVORY-RESET` in `%PROCESSOR-CONTROL-REGISTER`.
  2. Assert `HOST-ASSERT-INTERRUPT` (`#x0A00000F`) whenever `host_to_guest_signals` is updated in `EmbCommArea`.
  3. Read and clear VME interrupts asserted by Ivory via `#x0A000009`.
