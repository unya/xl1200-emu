# Volume 5: Symbolics XL1200 / XL1201 Workstation Peripherals & Native I/O

**Target Platform:** Symbolics XL1200 & XL1201 Standalone VMEbus Workstations  
**Primary Ground-Truth Sources:**
- `genera-original/sys.sct/i-sys/wired-screen.lisp`, `console.lisp`, `wired-console.lisp`, `audio.lisp`
- `genera-original/sys.sct/i-sys/merlin-scsi-hardware.lisp` (WD33C93A & AIC-6250 SCSI)
- `genera-original/sys.sct/storage/merlin-esdi-disk-driver.lisp` & `disk-definitions.lisp` (Ciprico Rimfire 3220 ESDI)
- `genera-original/sys.sct/network/82586-ethernet-driver.lisp` (Intel 82586 LAN Coprocessor)
- `genera-original/sys.sct/serial/channel-defs.lisp` & `merlin-interface.lisp` (Serial, Keyboard, Mouse DMA)
- `genera-original/sys.sct/i-sys/io-register-definitions.lisp` & `i-clocks.lisp` (MK48T02 NVRAM & TOD Clock)
- `docs/reference/extracted/xl_users_guide.txt`

---

## 1. Monochrome Console Framebuffer & Video Subsystem

On the standalone **XL1200** and **XL1201**, the Merlin-II motherboard includes an on-board dual-ported 1-bit-per-pixel monochrome video framebuffer connected directly to the B-Bus (`wired-screen.lisp:1-169`, `console.lisp:1-250`):

- **Physical Base Address (`PMA`)**: **`0x00880000`** (octal `#o0042000000`, immediately above the 0.5 MW guard gap following the 8 MW main DRAM boundary at `0x00800000`).
- **Zone 31 Unmapped Virtual Address (`VMA`)**: **`0xF8880000`** (octal `#o37042000000`).
- **Presence Detection**: Bit `<16>` (`%%PROCESSOR-CONFIG-CONSOLE-PRESENT-L`) of `%PROCESSOR-CONFIGURATION-REGISTER` (`#xFFFE0000`) is **`0`** (active low) when the console video hardware is present.
- **Monitor Geometry Register (`%CONSOLE-SHAPE-REGISTER`, `#xFFFF0120` / `#o37777600440`)**:
  Identifies the attached monitor orientation (`wired-screen.lisp:35-85`):
  - **Landscape Monitor**: **$1152 \times 896$ pixels** (`36` words per scanline $\times 896$ scanlines $= 32,256$ words).
  - **Portrait Monitor**: **$800 \times 1120$ pixels** (`25` active words per scanline, stored on a `32`-word/scanline power-of-two stride $= 35,840$ words).
- **Pixel Bit Ordering within Each 40-Bit Word**:
  - Each memory word in VRAM stores **32 horizontal pixels** in its pointer field `<31:0>` (`DTP-FIXNUM` tag `<39:32>` is ignored by the CRT video shift register).
  - **Bit `0` (`LSB`) is the leftmost pixel** on screen; **Bit `31` (`MSB`) is the rightmost pixel** of the 32-pixel group:
    $$\text{Word Address}(x, y) = \text{0x00880000} + (y \times \text{words\_per\_row}) + (x \gg 5)$$
    $$\text{Bit Position}(x) = x \ \& \ 31$$

---

## 2. Keyboard, Mouse, Audio & Serial DMA Subsystem

### 2.1 Console Audio Speaker (`#x0A000003`, `audio.lisp:1-58`)
- Physical C-Bus address **`0x0A000003`** (`%CBUS-AUDIO-REGISTER`) controls the console speaker.
- Toggling **Bit `0`** (`0` $\leftrightarrow$ `1`) in a tight software timing loop (calibrated via `%REGISTER-MICROSECOND-CLOCK` `#o047` on Rev 4 or `%CBUS-INTERVAL-TIMER-COUNTER` `#x0A000001` on Rev 3) generates square-wave audio tones (`beep`).

### 2.2 Z8530 SCC & C-Bus Serial/Console DMA (`#x0C000000`–`#x0DFFFFFF`)
The Merlin-II board uses Zilog Z8530 Serial Communications Controllers coupled with C-Bus DMA state machines (`serial/channel-defs.lisp`, `serial/merlin-interface.lisp`, `wired-console.lisp`) to service:
1. **Symbolics Console Keyboard**: Sends up/down keystroke transitions encoded as 16-bit key-code packets into a wired ring buffer in main memory, asserting `SERIAL` interrupt (`Bit 1` enable / `Bit 17` pending in `#x0A00000C`).
2. **3-Button Mouse**: Hardware quadrature counters and button-state latches (Left, Middle, Right) sampled and delivered via the console serial/DMA interface.
3. **RS-232 Asynchronous/Synchronous Serial Ports (`Serial A` / `Serial B`)**: Programmable baud rate, character size, parity, and modem control signals (`DTR`, `RTS`, `CTS`, `DCD`).

---

## 3. On-Board SCSI Bus Controllers (`merlin-scsi-hardware.lisp`)

The XL1200 motherboard provides an internal/external single-ended 50-pin SCSI-1 bus used for system hard disks, QIC cartridge tape drives, and CD-ROM drives. Depending on board revision, one of two C-Bus SCSI controllers is populated (`merlin-scsi-hardware.lisp:1-300`):

### 3.1 Western Digital WD33C93A SCSI Controller (`#x0B000000`–`#x0B000001`)

Standard on production XL1200 / XL1201 boards. Accessed via two physical C-Bus ports (using `DTP-PHYSICAL-ADDRESS`):

| Physical Address | Read Operation | Write Operation |
| :--- | :--- | :--- |
| **`0x0B000000`** | **Auxiliary Status Register (`AUX-STATUS`)**:<br>• `Bit 0` (`DBR`): Data Buffer Ready<br>• `Bit 1` (`PE`): Parity Error<br>• `Bit 4` (`CIP`): Command in Progress<br>• `Bit 5` (`BSY`): Busy<br>• `Bit 6` (`LCI`): Last Command Ignored<br>• `Bit 7` (`INT`): WD33C93A Interrupt Pending | **Address Pointer Register (`REG-ADDR`)**:<br>Selects internal WD33C93A register `#x00`..`#x1F` for subsequent access at `0x0B000001`. |
| **`0x0B000001`** | Reads selected internal register `#x00`..`#x1F` (auto-increments address pointer except for `#x19` Data). | Writes selected internal register `#x00`..`#x1F` (auto-increments address pointer except for `#x19` Data). |

#### Internal WD33C93A Register Map:
- `#x00`: **Own ID / CDB Size** (Host SCSI ID = `7`, clock divisor)
- `#x01`: **Control Register** (DMA mode, parity enable, halt on parity error)
- `#x02`: **Timeout Period**
- `#x03`..`#x0E`: **CDB Bytes 1..12** (SCSI Command Descriptor Block)
- `#x0F`: **Target LUN**
- `#x10`: **Command Phase**
- `#x11`: **Synchronous Transfer Register**
- `#x12`, `#x13`, `#x14`: **Transfer Count MSB (`<23:16>`), Mid (`<15:8>`), LSB (`<7:0>`)**
- `#x15`: **Destination SCSI ID** (`0..6`)
- `#x16`: **Source ID**
- `#x17`: **SCSI Status Register** (Reading clears the `INT` pin and returns the completion/phase code, e.g. `#x16` Select-and-Transfer completed, `#x85` Disconnected)
- `#x18`: **Command Register** (`#x00` Reset, `#x02` Assert ATN, `#x08` Select-with-ATN-and-Transfer, `#x09` Select-without-ATN-and-Transfer, `#x18` Translate Address)
- `#x19`: **Data Register** (Programmed I/O byte transfer port)

### 3.2 Adaptec AIC-6250 SCSI Protocol Chip (`#x09000000`–`#x09000001`)
Populated on early Merlin revisions:
- **`0x09000000`**: Write = Internal Register Address; Read = Status Register.
- **`0x09000001`**: Read/Write = Selected AIC-6250 Register / FIFO Data Port.
- Both SCSI controllers share the `SCSI` interrupt line (`Bit 2` enable / `Bit 18` pending in `#x0A00000C`).

---

## 4. VMEbus ESDI Disk Controller (`merlin-esdi-disk-driver.lisp`)

High-capacity XL1200 configurations use a **Ciprico Rimfire 3220 VMEbus ESDI Disk Controller** installed in a VME backplane slot (`merlin-esdi-disk-driver.lisp:1-250, 1650-1953`):
- **VME `A16` Short I/O Base Address**: `#xFFFFB400` (accessed through Ivory's VME master `A16/D16` window).
- **VME Interrupt**: Asserts `VME-IRQ4` (`Bit 7` enable / `Bit 23` pending in `#x0A00000C`).
- **Disk Page Formatting (256 Ivory Words per Sector)**:
  - Each Ivory virtual memory page is **256 words of 40 bits = 1,280 bytes** (`5 bytes/word` storing both the 32-bit pointer and the 8-bit tag/CDR).
  - The ESDI controller transfers 1,280-byte sectors via VMEbus master DMA into Ivory's dual-mapped VME Slave Data (`+0x00000000`) and Tag (`+0x04000000`) windows, or packs 5-byte words into a staging buffer in wired physical RAM.

---

## 5. On-Board Intel 82586 Ethernet Controller (`82586-ethernet-driver.lisp`)

The XL1200 motherboard includes an **Intel 82586 IEEE 802.3 Ethernet LAN Coprocessor** (`10BASE5` AUI / `10BASE2` BNC) that communicates with the Ivory CPU via shared physical memory and a single Channel Attention port (`82586-ethernet-driver.lisp:1-250, 750-1348`):

- **Channel Attention (`CA`) Port**: Writing any value to physical address **`0x0F000000`** (`DTP-PHYSICAL-ADDRESS`) pulses the 82586 `CA` pin.
- **Interrupt Line**: Asserts `ETHERNET` interrupt (`Bit 3` enable / `Bit 19` pending in `#x0A00000C`).
- **Shared Memory Window & 16-Bit Little-Endian Packing**:
  - The 82586 views a wired region of Ivory B-Bus physical memory as a flat 16-bit little-endian byte array (2 sixteen-bit words per 32-bit Ivory pointer field `<31:0>`).
  - On reset/initialization (`CA` after reset), the 82586 reads its fixed **System Configuration Pointer (`SCP`)** at the top of its 24-bit address space (`#xFFFFF4` / `#xFFFFF6`), which points to the **Intermediate System Configuration Pointer (`ISCP`)**, which in turn points to the **System Control Block (`SCB`)**.
  - **SCB Status & Command Words**:
    - `SCB Status`: `CX <15>` (Command completed with interrupt), `FR <14>` (Frame received), `CNA <13>` (Command unit not active), `RNR <12>` (Receive unit not ready), `CUS <10:8>` (Command Unit status), `RUS <6:4>` (Receive Unit status).
    - `SCB Command`: `ACK-CX <15>`, `ACK-FR <14>`, `ACK-CNA <13>`, `ACK-RNR <12>`, `CUC <10:8>` (Command Unit command: `1=Start`, `2=Resume`, `3=Suspend`, `4=Abort`), `RUC <6:4>` (Receive Unit command), `RESET <7>`.
  - **Command Blocks (`CB`)**: Configure (`#x02`), Individual Address Setup (`#x01`, loads the 48-bit station MAC address read from MK48T02 NVRAM), Multicast Setup (`#x03`), and Transmit (`#x04`, linked to a Transmit Buffer Descriptor `TBD`).
  - **Receive Frame Area (`RFA`)**: Circular linked list of Frame Descriptors (`FD`) and Receive Buffer Descriptors (`RBD`).

---

## 6. Mostek MK48T02 2KB NVRAM & Time-of-Day Clock (`#x0E000000`–`#x0E0007FF`)

The Merlin-II board incorporates a **Mostek (SGS-Thomson) MK48T02 Timekeeper RAM** containing 2,048 bytes of battery-backed CMOS SRAM and an integrated quartz Real-Time Clock (`io-register-definitions.lisp:286-343`, `i-clocks.lisp:46-199`):

- **Physical Address Range**: **`0x0E000000` – `0x0E0007FF`** (`2,048` consecutive physical word addresses).
- **Data Bus Width**: 8-bit device wired to bits **`<7:0>`** of the 32-bit C-Bus data word (upper bits `<31:8>` are ignored on write and masked to `0` on read).
- **NVRAM Storage (`0x0E000000` – `0x0E0007F7`, 2,040 bytes)**:
  Stores the station's 48-bit IEEE Ethernet MAC address, machine serial number, FEP boot command configuration, default world load path, and diagnostic crash logs.
- **Time-of-Day (TOD) Clock Registers (`0x0E0007F8` – `0x0E0007FF`, Top 8 Bytes)**:
  All time/calendar fields are stored in **8-bit Binary-Coded Decimal (BCD)**:

| Physical Address | Register Name | Bit `<7>` | Bit `<6>` | Bit `<5>` | Bit `<4>` | Bits `<3:0>` | Range (BCD) |
| :--- | :--- | :---: | :---: | :---: | :---: | :---: | :--- |
| **`0x0E0007F8`** | **Control / Calibration** | **`W` (Write)** | **`R` (Read)** | `S` (Sign) | `<4:0>` Calibration | | — |
| **`0x0E0007F9`** | **Seconds** | **`ST` (Stop)** | `<6:4>` 10-Seconds (`0..5`) | | | 1-Seconds (`0..9`) | `00`–`59` |
| **`0x0E0007FA`** | **Minutes** | `0` | `<6:4>` 10-Minutes (`0..5`) | | | 1-Minutes (`0..9`) | `00`–`59` |
| **`0x0E0007FB`** | **Hours (24-hr)** | `0` | `0` | `<5:4>` 10-Hours (`0..2`) | | 1-Hours (`0..9`) | `00`–`23` |
| **`0x0E0007FC`** | **Day of Week** | `0` | `FT` (Freq Test) | `0` | `0` | Day (`1..7`) | `01`–`07` |
| **`0x0E0007FD`** | **Date (Day of Month)** | `0` | `0` | `<5:4>` 10-Date (`0..3`) | | 1-Date (`0..9`) | `01`–`31` |
| **`0x0E0007FE`** | **Month** | `0` | `0` | `0` | 10-Month (`0..1`) | 1-Month (`0..9`) | `01`–`12` |
| **`0x0E0007FF`** | **Year** | `<7:4>` 10-Year (`0..9`) | | | | 1-Year (`0..9`) | `00`–`99` |

> **Hardware Locking Protocol for Reading/Writing the MK48T02 Clock (`i-clocks.lisp`)**:
> - **To Read the Clock**: Write `0x40` (`Bit 6 = READ = 1`) to `0x0E0007F8` to freeze the latches against rollover, read `0x0E0007F9`–`0x0E0007FF`, then write `0x00` to `0x0E0007F8` to resume normal register updates.
> - **To Set the Clock**: Write `0x80` (`Bit 7 = WRITE = 1`) to `0x0E0007F8`, write the new BCD values to `0x0E0007F9`–`0x0E0007FF`, then write `0x00` to `0x0E0007F8` to transfer the latches to the hardware counters.

---

## 7. FEP Boot PROM & Cold-Boot Sequence on XL1200

1. **Power-On Reset (`#o777400100`)**:
   - Asserting and releasing `%PROCESSOR-CONTROL-IVORY-RESET` sets `CR.TRAP-MODE = TRAP-MODE-FEP` (`3`) and vectors `PC` to **`DTP-EVEN-PC` `#o777400100`** (`PMA 0x07F80040`, VMA `0xFFF80040` in Zone 31).
2. **PROM Self-Test & RAM Sizing**:
   - The 64 KWord Boot PROM (`115988` + `115989`) executes processor register diagnostics, sizes main B-Bus ECC RAM (`0x00000000`–`0x007FFFFF`), initializes the on-chip stack cache and FEP trap vector (`%REGISTER-FEP-MODE-TRAP-VECTOR-ADDRESS`), and probes `%PROCESSOR-CONFIGURATION-REGISTER` (`#xFFFE0000`).
3. **Console Initialization & FEP Kernel Load**:
   - On an **XL1200** (`console_present_l == 0`), the Boot PROM clears the monochrome VRAM at `#x00880000`, renders the initial FEP banner using its built-in font, initializes the WD33C93A SCSI (`#x0B000000`) or ESDI disk controller, and loads the **IFEP Kernel** (`i328-kernel.fep` and `.flod` overlays) from the disk's FEP partition into wired RAM.
4. **FEP Communication Area (`#o001011000`–`#o001011004`, `PMA 0x00041200`) & World Boot**:
   - The FEP command loop (`FEP Command:`) parses `hello.boot` / `boot.boot`, builds the initial Page Hash Table (PHT) at `%REGISTER-PHT-BASE`, maps the Genera `.ilod` world load pages from disk, populates the 5-word **FEP Communication Area** at physical address `#o001011000` (`0x00041200`), switches `CR.TRAP-MODE` to `TRAP-MODE-EMULATOR` (`0`), and jumps into Genera's cold-boot entry point.
