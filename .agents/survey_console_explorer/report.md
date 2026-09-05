# Architectural Survey & Hardware Specification: Symbolics XL1200 / NXP1000 Physical Video Framebuffer & Serial UART Subsystems

**Author**: Survey Explorer 3  
**Date**: September 5, 2026  
**Status**: Authoritative Architectural Survey & Integration Blueprint  
**Target Repository**: `crates/xl1200-emu` (Symbolics Ivory XL1200 Standalone Hardware Emulator)  

---

## 1. Executive Summary

This document establishes the authoritative hardware specification for the physical video console (1-bit monochrome bitmapped framebuffer), keyboard/mouse routing, and serial UART communications controllers of the standalone Symbolics XL1200 and NXP1000 computer families.

Unlike the MacIvory coprocessor (which routes console graphics and serial I/O through Motorola 680x0 host memory queues via `embCommunicationArea`), physical standalone Ivory machines incorporate dedicated bus-mapped video memory, custom raster and system control registers, a Synchronous Line Board (SLB) console packet stream, and hardware UART controllers.

### Core Architectural Findings Summary

| Subsystem Component | XL1200 / XL400 ("Merlin" Architecture) | NXP1000 ("Domino" Architecture) |
|:---|:---|:---|
| **System Role** | High-performance interactive workstation | Headless rackmount departmental compute server |
| **System Type Code** | `%SYSTEM-TYPE-MERLIN-II` / `Merlin` (`0o1007`–`0o1010`) | `%SYSTEM-TYPE-NXP1000` (`0o1015` / `0x20D`) |
| **Primary Video Display** | Physical 1-bit B/W bitmapped framebuffer (1280 × 1024) | Headless (No physical framebuffer; remote X11 / serial) |
| **Video Memory Range** | Physical `0x0088_0000`–`0x008A_7FFF` (`#o0042000000`) | Not present in standard configuration |
| **Display Stride & Size** | 40 32-bit words/line (160 bytes/line); 163,840 bytes total | N/A |
| **Polarity / BOW Mode** | Black-on-White (`0 = White`, `1 = Black ink`); invertible | N/A |
| **Display Connectors** | Phase-encoded (Hirose cable, 80 MHz) & Direct-Drive (100 MHz) | None |
| **Console Protocol** | SLB (Synchronous Line Board) multiplexed packet stream | RS-232 ASCII Serial Terminal or X-Remote-Screen |
| **Keyboard Subsystem** | 88-key Symbolics hardware keyboard (`#x00010004`) | ASCII terminal with `Ctrl-_` Symbolics escape prefixes |
| **Mouse Subsystem** | Hawley-compatible 3-button optical/mechanical mouse (50 dpi) | Remote X11 mouse events or none |
| **Serial Controller** | Zilog Z8530 SCC (Channel A: Console, Channel B: Bulkhead) | On-board UART + Intel 8032 supervisory microcontroller |
| **Serial Parameters** | 9600 baud, 8 data bits, 1 stop bit, no parity (8N1) | 9600 baud, 8 data bits, 1 stop bit, no parity (8N1) |
| **Firmware Console I/O** | Polled non-blocking `cold-load-stream-read-hardware-character` | Polled serial character stream with Debug Switch trap |
| **Hardware Debug Switch** | Motherboard DIP switches / NMI push button | Chassis 2-position toggle (`Normal` vs `Debug`) |

---

## 2. Hardware Taxonomy: Merlin vs. Domino

Reverse engineering of the OpenGenera 2.0 system sources (`og2/combined-release/sys.sct/`), official hardware user guides (`XL_User_s_Guide.pdf`, `NXP1000_User_s_Guide.pdf`), and the physical FEP 3.30 Boot ROM (`ivory-fep-roms/fep330/rom.dump`) reveals two primary physical motherboard architectures for standalone Ivory systems:

```text
                               +--------------------------------------------+
                               |         Standalone Ivory CPU Motherboards   |
                               +---------------------+----------------------+
                                                     |
                         +---------------------------+---------------------------+
                         |                                                       |
                         v                                                       v
         +-------------------------------+                       +-------------------------------+
         |    "Merlin" Motherboard       |                       |    "Domino" Motherboard       |
         |  (XL1200, XL400, XL1201, UX)  |                       |       (NXP1000 Server)        |
         +-------------------------------+                       +-------------------------------+
         | - Full bitmapped workstation  |                       | - Headless departmental server|
         | - 1280x1024 1-bit Framebuffer |                       | - No on-board video hardware  |
         | - Hirose 80 MHz / Direct 100M |                       | - Genera serves remote X11    |
         | - Symbolics 88-key keyboard   |                       | - Intel 8032 microcontroller  |
         | - Hawley 3-button mouse       |                       | - RS-232 FEP Serial Console   |
         | - Zilog Z8530 SCC (2 channels)|                       | - Chassis 2-pos Debug Switch  |
         | - Motherboard Reg: 0x0A000000 |                       | - Domino Reset Reg: %domino-..|
         +-------------------------------+                       +-------------------------------+
```

### 2.1 The "Merlin" Motherboard Architecture (XL1200 / XL400 / XL1201)
- **Role**: High-end Lisp workstation.
- **Physical Video**: Drives standard Symbolics monochrome monitors (Philips or Moniterm 19"–21" CRT at 80 MHz pixel clock) via a Hirose phase-encoded video connector, or ultra-high-resolution displays via a 100 MHz direct-drive connector.
- **Console Interface**: Features an SLB (Synchronous Line Board) console architecture that multiplexes keyboard matrix scan codes, mouse quadrature motion, mouse button transitions, screen brightness/volume control, and serial channel events into unified 16-bit packet streams.
- **Serial Communications**: Driven by a **Zilog Z8530 SCC** (Serial Communications Controller). Channel A connects to the internal console subsystem (Unit 0, DCE), while Channel B connects to the standard 25-pin D-sub bulkhead connector (Unit 1, DTE).
- **System Control Register**: Mapped at physical address `#o01200000000` (`0x0A00_0000`):
  - Bit 0 (`byte 1 0`): System Heartbeat LED (driven by bit 18 of the Ivory microsecond clock).
  - Bit 1 (`byte 1 1`): Run Light LED (indicates Lisp scheduler execution state).

### 2.2 The "Domino" Motherboard Architecture (NXP1000)
- **Role**: Headless enterprise compute server designed for rackmount or departmental server deployments (`SystemTypeNXP1000 = 01015`).
- **No Physical Bitmapped Console**: As explicitly documented in Genera system configuration sources:
  > *"Domino systems normally do not have a hardware console."* (`og2/combined-release/sys.sct/embedding/keyboards/keyboards.lisp.~95~:180`)
  Genera runs headlessly, serving Dynamic Windows desktop sessions to remote workstations or X-Terminals via the Genera X11 Server/Client subsystem.
- **Supervisory Microcontroller (Intel 8032)**: An onboard 8-bit Intel 8032 microcontroller (MCS-51 architecture) handles auxiliary board functions:
  - Real-time battery-backed calendar clock (`DOMINO-READ-CALENDAR-CLOCK-INTERNAL`).
  - Interval / watchdog timers (`start-8032-interval-timer`).
  - Board environmental and status reporting (`*DOMINO-8032-STATE*` in `FEPCommArea`).
- **Hardware Debug Switch**: A physical 2-position toggle switch on the NXP1000 front panel:
  - **`Normal` Position (Down)**: If the system drops into the FEP or encounters an unhandled fatal condition during cold load, firmware automatically reloads the boot world from disk and restarts without user intervention.
  - **`Debug` Position (Up)**: Routes the interactive FEP command loop (`FEP> ` prompt) and cold-load character stream directly to the RS-232 serial port. This enables full headless administration over a standard VT100 / ASCII serial terminal.
- **NMI Push Button**: A recessed front-panel button that asserts an Ivory Non-Maskable Interrupt, dropping execution into the serial FEP prompt (substituting for the `Hold-Control-FUNCTION` sequence on physical Symbolics keyboards).
- **Control Registers**:
  - `cli::%domino-reset-register`: System reset and control flags.
  - `cli::%%domino-heartbeat-led`: Heartbeat indicator driven by bit 20 of the Ivory microsecond clock.
  - `#x4100_800C`: Board electronic serial number and hardware revision register.

---

## 3. Physical B/W Video Framebuffer Subsystem (XL1200)

### 3.1 Memory Architecture & Physical Address Mapping
On Merlin hardware, the monochrome framebuffer resides directly in the Ivory physical address space:
- **VMA=PMA Window (Zone 31)**: The Ivory CPU accesses physical memory and hardware device registers via Zone 31 virtual memory addresses (`0o3700000000`–`0o3777777777`). Virtual addresses in this zone bypass page hash table (PHT) lookup; the CPU strips the top 5 bits (`vma & 0x07FF_FFFF`) to form the Physical Memory Address (PMA).
- **Video Memory Base Address**:
  - Base address is exported dynamically by the FEP Boot ROM via `(sys:main-screen-parameters)` (stored in `FEPCommArea.mainScreenParameters`).
  - On physical Merlin motherboards, the monochrome buffer is located at physical address **`0x0088_0000`** (octal `#o0042000000`).
  - When optional VME or secondary display boards are present, the address maps into the VME slave window (`sys:make-bus-address`).

### 3.2 Geometry, Stride, and Pixel Organization

```text
       <----------------------- 1280 Pixels (Width) ----------------------->
       +-------------------------------------------------------------------+  ^
Line 0 | Word 0 (Bits 0..31) | Word 1 (Bits 32..63) | ... | Word 39         |  |
       +-------------------------------------------------------------------+  |
Line 1 | Word 40             | Word 41              | ... | Word 79         |  | 1024
  ...  | ...                 | ...                  | ... | ...             |  | Lines
Line   | Word (1023 * 40)    | ...                  | ... | Word 40959      |  v
1023   +-------------------------------------------------------------------+
       <---------------- 40 Words / Line (160 Bytes) ---------------------->
```

- **Resolution**:
  - **Standard Desktop**: **1280 × 1024** pixels (standard 80 MHz Philips or Moniterm 19"–21" CRT).
  - **Supported Alt Modes**: 1024 × 1024 (square aspect), 1152 × 870 (portrait/two-page), or 1280 × 1024 at 100 MHz.
- **Pixel Depth**: **1-bit monochrome** (`bits-per-pixel = 1`).
- **Scanline Stride**:
  $$\text{locations-per-line} = \frac{\text{width} \times \text{bits-per-pixel}}{32} = \frac{1280 \times 1}{32} = 40\text{ 32-bit words (160 bytes)}$$
- **Total Memory Footprint**:
  $$\text{Total Words} = 1024 \times 40 = 40,960\text{ 32-bit words}$$
  $$\text{Total Bytes} = 40,960 \times 4 = 163,840\text{ bytes (160 KiB)}$$
  In terms of 256-word Ivory hardware pages, the framebuffer occupies exactly **160 physical pages** ($40,960 / 256 = 160$).
- **Pixel Bit Ordering within 32-Bit Words**:
  Ivory follows little-endian bit ordering for raster graphics:
  - **Bit 0** corresponds to the leftmost pixel ($x = 0$).
  - **Bit 31** corresponds to the rightmost pixel ($x = 31$).
  - Word $N$ at scanline $Y$ covers horizontal pixels $X \in [32N, 32N + 31]$.
- **Display Polarity (Black-On-White / BOW-Mode)**:
  - Default Genera polarity is **Black-On-White** (`BOW-MODE = :WHITE`):
    - **`0` = White** (display background).
    - **`1` = Black** (foreground text, lines, ink).
  - Inverted mode (`BOW-MODE = :BLACK`) reverses this convention (`0 = Black`, `1 = White`).
  - Screen initialization clears video memory using `%block-store-tag-and-pointer` with `dtp-fixnum` and payload `0`, yielding a pure white desktop.

### 3.3 Raster Timing & Video Configuration Profiles
The FEP 3.30 Boot ROM contains four preconfigured CRT timing parameter profiles:

| Profile Identifier | ROM Symbol Offset | Pixel Clock | Target CRT Hardware | Nominal Refresh Rate |
|:---|:---:|:---:|:---|:---:|
| **`PPhilips`** | `0x0C37` (`0o06067`) | 80 MHz | Philips 19" Monochrome Monitor | 68 Hz Non-Interlaced |
| **`PMoniterm`** | `0x0C54` (`0o06124`) | 80 MHz | Moniterm 19"/21" High-Res CRT | 68 Hz Non-Interlaced |
| **`P80MHz`** | `0x0C86` (`0o06206`) | 80 MHz | Generic 80 MHz Phase-Encoded Monitor | 68 Hz Non-Interlaced |
| **`P100MHz`** | `0x0C6D` (`0o06155`) | 100 MHz | Direct-Drive High-Bandwidth Display | 72 Hz Non-Interlaced |

### 3.4 Hardware Run Light & Who-Line Run Bar
The XL1200 provides dual visual execution indicators:
1. **Physical Motherboard Run Light**: Driven by bit 1 of physical register `#o01200000000` (`0x0A00_0000`). Genera toggles this bit on entry and exit of the process scheduler (`si:set-run-light`, `si:clear-run-light`).
2. **Who-Line Software Run Light Bar**: A horizontal bar rendered directly into video memory at the bottom line of the screen (`tv:who-line-run-light-loc`). Genera writes `-1` (`0xFFFF_FFFF`) to activate segments and `0` to deactivate them:
   $$\text{run-x} = \lfloor(\text{left-margin} + 480) / 32\rfloor$$
   $$\text{run-base} = (\text{height} - \max(\text{bottom-margin} - 1, 1)) \times \text{locations-per-line}$$

---

## 4. Physical Keyboard & Console Controller Subsystem

### 4.1 Synchronous Line Board (SLB) Protocol Architecture
All console input on physical Merlin machines flows through the Synchronous Line Board (SLB) packet receiver (`og2/combined-release/sys.sct/i-sys/wired-console.lisp.~17~`).
The CPU polls for input using `sys:cold-load-stream-read-hardware-character`, which returns a 16-bit packed word formatted as follows:

```text
 15          12 11        8 7                         0
+--------------+-----------+---------------------------+
| Command Type |  Sub-Cmd  |         Data Byte         |
+--------------+-----------+---------------------------+
 <------- Command (Bits 15:8) ------->
```

- **Bits `<15:8>`**: Command byte.
- **Bits `<14:12>`**: Packet Type (`(ldb (byte 3 4) command)`).
- **Bits `<7:0>`**: Data byte (`(ldb (byte 8 0) command-data)`).

### 4.2 SLB Packet Type Enumeration (`*SLB-CONSOLE-BYTE-TYPES*`)

| Type ID | Enumeration Constant | Bit 14:12 | Description & Payload Decoding |
|:---:|:---|:---:|:---|
| **0** | **`%TYPE-MOUSE-SWITCH`** | `000_2` | Mouse button transitions. Buttons packed in `command` bits `<2:0>`, rotated via `#o73516240` lookup to compensate for hardware bit reversal. |
| **1** | **`%TYPE-MOUSE-MOVE`** | `001_2` | Relative mouse displacement: $\Delta X$ in bits `<3:2>`, $\Delta Y$ in bits `<1:0>` (value `2` represents $-1$). |
| **2** | **`%TYPE-ALL-KEYS-UP`** | `010_2` | Global key release event; clears keyboard matrix state. |
| **3** | **`%TYPE-STATUS`** | `011_2` | Console hardware status: selector in bits `<3:1>` (`0` = Brightness, `1` = Volume, `2` = Power-up switchpack, `4` = Modem lines). |
| **4** | **`%TYPE-KEY-DOWN`** | `100_2` | Physical key pressed. Scan code delivered to `keystroke-buffer`. |
| **5** | **`%TYPE-KEY-UP`** | `101_2` | Physical key released. Scan code delivered to `keystroke-buffer`. |
| **6** | **`%TYPE-SERIAL-WINDOW`**| `110_2` | Flow control window size update (bits `<2:0>`, max 4). |
| **7** | **`%TYPE-SERIAL-IN`** | `111_2` | Serial data byte received. Bits `<10:7>` and `<6:0>` assembled into 8-bit character for `serial-buffer`. |

### 4.3 Symbolics Physical Keyboard Matrix & Scan Codes
The standard Symbolics workstation keyboard (`define-keyboard-layout :symbolics`, Numeric ID `#x00010004`) provides an 88-key ergonomic layout with dedicated modifier and function keys:

```text
[FUNCTION][ESCAPE][REFRESH][SQUARE][CIRCLE][TRIANGLE][CLEAR-INPUT][SUSPEND][RESUME][ABORT]
[NETWORK][ : ][ 1 ][ 2 ][ 3 ][ 4 ][ 5 ][ 6 ][ 7 ][ 8 ][ 9 ][ 0 ][ - ][ = ][ ` ][ \ ][ | ][HELP]
[LOCAL][TAB][ Q ][ W ][ E ][ R ][ T ][ Y ][ U ][ I ][ O ][ P ][ [ ][ ] ][BACKSPACE][PAGE][COMPLETE]
[SELECT][RUBOUT][ A ][ S ][ D ][ F ][ G ][ H ][ J ][ K ][ L ][ ; ][ ' ][ RETURN ][ LINE ][ END ]
[CAPS][L-SYMBOL][L-SHIFT][ Z ][ X ][ C ][ V ][ B ][ N ][ M ][ , ][ . ][ / ][R-SHIFT][R-SYMBOL][REPEAT][MODE-LOCK]
[L-HYPER][L-SUPER][L-META][L-CTRL][          SPACE          ][R-CTRL][R-META][R-SUPER][R-HYPER][SCROLL]
```

#### Physical Scan Code Mapping Table (Octal & Hexadecimal)

| Key Legend | Scan Code (Octal) | Scan Code (Hex) | Key Legend | Scan Code (Octal) | Scan Code (Hex) |
|:---|:---:|:---:|:---|:---:|:---:|
| **LOCAL** | `#o000` | `0x00` | **Q** | `#o071` | `0x39` |
| **CAPS LOCK** | `#o001` | `0x01` | **W** | `#o061` | `0x31` |
| **LEFT HYPER** | `#o002` | `0x02` | **E** | `#o072` | `0x3A` |
| **LEFT META** | `#o003` | `0x03` | **R** | `#o062` | `0x32` |
| **RIGHT CONTROL** | `#o004` | `0x04` | **T** | `#o073` | `0x3B` |
| **RIGHT SUPER** | `#o005` | `0x05` | **Y** | `#o063` | `0x33` |
| **SCROLL** | `#o006` | `0x06` | **U** | `#o074` | `0x3C` |
| **MODE LOCK** | `#o007` | `0x07` | **I** | `#o064` | `0x34` |
| **SELECT** | `#o010` | `0x08` | **O** | `#o075` | `0x3D` |
| **LEFT SYMBOL** | `#o011` | `0x09` | **P** | `#o065` | `0x35` |
| **LEFT SUPER** | `#o012` | `0x0A` | **[ / (** | `#o076` | `0x3E` |
| **LEFT CONTROL** | `#o013` | `0x0B` | **] / )** | `#o066` | `0x36` |
| **SPACE** | `#o014` | `0x0C` | **BACKSPACE** | `#o077` | `0x3F` |
| **RIGHT META** | `#o015` | `0x0D` | **PAGE** | `#o067` | `0x37` |
| **RIGHT HYPER** | `#o016` | `0x0E` | **COMPLETE** | `#o047` | `0x27` |
| **END** | `#o017` | `0x0F` | **RUB OUT** | `#o040` | `0x20` |
| **Z** | `#o020` | `0x10` | **A** | `#o051` | `0x29` |
| **C** | `#o021` | `0x11` | **S** | `#o041` | `0x21` |
| **B** | `#o022` | `0x12` | **D** | `#o052` | `0x2A` |
| **M** | `#o023` | `0x13` | **F** | `#o042` | `0x22` |
| **. / >** | `#o024` | `0x14` | **G** | `#o053` | `0x2B` |
| **RIGHT SHIFT** | `#o025` | `0x15` | **H** | `#o043` | `0x23` |
| **REPEAT** | `#o026` | `0x16` | **J** | `#o054` | `0x2C` |
| **ABORT** | `#o027` | `0x17` | **K** | `#o044` | `0x24` |
| **LEFT SHIFT** | `#o030` | `0x18` | **L** | `#o055` | `0x2D` |
| **X** | `#o031` | `0x19` | **; / :** | `#o045` | `0x25` |
| **V** | `#o032` | `0x1A` | **' / "** | `#o056` | `0x2E` |
| **N** | `#o033` | `0x1B` | **RETURN** | `#o046` | `0x26` |
| **, / <** | `#o034` | `0x1C` | **LINE** | `#o057` | `0x2F` |
| **/ / ?** | `#o035` | `0x1D` | **FUNCTION** | `#o060` | `0x30` |
| **RIGHT SYMBOL** | `#o036` | `0x1E` | **ESCAPE** | `#o120` | `0x50` |
| **HELP** | `#o037` | `0x1F` | **REFRESH** | `#o121` | `0x51` |
| **NETWORK** | `#o050` | `0x28` | **SQUARE** | `#o122` | `0x52` |
| **TAB** | `#o070` | `0x38` | **CIRCLE** | `#o123` | `0x53` |
| **CLEAR INPUT** | `#o125` | `0x55` | **TRIANGLE** | `#o124` | `0x54` |
| **SUSPEND** | `#o126` | `0x56` | **RESUME** | `#o127` | `0x57` |

### 4.4 Hardware Mouse Subsystem
- **Mouse Type**: Hawley-compatible 3-button mouse (Left, Middle, Right) operating at 50 counts per inch.
- **Polling Rate**: Polled at 60 Hz by `wired-mouse-handle-motion` (every 16.6 ms using `%microsecond-clock`).
- **Quadrature & Speed Scaling**:
  Nonlinear dynamic ballistic acceleration applied via dual piecewise lookup arrays (`wired-mouse-x-scale-array`, `wired-mouse-y-scale-array`):
  $$\text{Slow speed scale} = \frac{2}{3} \times 1024\text{ (X)}, \quad \frac{3}{5} \times 1024\text{ (Y)}$$
  $$\text{High speed scale} = \frac{4}{3} \times 1024\text{ (X)}, \quad \frac{6}{5} \times 1024\text{ (Y)}$$
- **Cursor Blitting**:
  A 32×32 1-bit cursor glyph pattern is drawn directly into the video framebuffer using bitwise XOR (`xor-mouse-cursor`). Because the pattern is exactly 32 bits wide, it spans at most two adjacent 32-bit words per scanline, allowing flicker-free, unclipped rendering without dedicated sprite hardware.

---

## 5. Serial UART Controller Subsystem

### 5.1 Architecture & Chip Identification
- **Merlin (XL1200 / XL400)**: Incorporates a **Zilog Z8530 SCC** (Serial Communications Controller) operating in asynchronous framing mode.
  - **Channel A**: Dedicated to console serial communication (Unit 0, DCE).
  - **Channel B**: Routed to the bulkhead 25-pin D-sub RS-232 connector (Unit 1, DTE).
  - **Clock Source**: Driven by a 4.9152 MHz crystal oscillator (or 5.0 MHz peripheral bus clock).
- **Domino (NXP1000)**: Features a dedicated UART channel interfaced directly with the onboard **Intel 8032 microcontroller** and system bus, presenting a simplified FIFO stream to the FEP and Genera.

### 5.2 Zilog Z8530 SCC Register Map & Programming Model
The Z8530 exposes two register ports per channel: **Control/Status (Cmd)** and **Data**. Internal registers are accessed via index pointers written to the Control register:

```text
Write Register Index -> Read/Write Data Port / Secondary Register
```

#### Key Z8530 Register Offsets & Descriptions

| Register | Direction | Purpose / Bitfield Definition |
|:---|:---:|:---|
| **`WR0`** | Write | Command Register: CRC reset, error reset, register pointer bits `<2:0>`. |
| **`WR1`** | Write | Tx/Rx Interrupt & DMA Enable: Parity as special condition, Rx Int on all characters. |
| **`WR3`** | Write | Receiver Parameters: Rx Enable (bit 0), 8 bits/char (bits 7:6 = `11_2`), Auto Enables. |
| **`WR4`** | Write | Clock & Framing Modes: $\times 16$ clock mode (bits 7:6 = `01_2`), 1 stop bit (bits 3:2 = `01_2`), No parity (bit 0 = `0`). |
| **`WR5`** | Write | Transmitter Parameters: Tx Enable (bit 3), 8 bits/char (bits 6:5 = `11_2`), DTR/RTS assertion. |
| **`WR11`**| Write | Clock Mode Control: Rx/Tx clock source selection (Baud Rate Generator output). |
| **`WR12`**| Write | Baud Rate Generator Time Constant Lower Byte (`TC<7:0>`). |
| **`WR13`**| Write | Baud Rate Generator Time Constant Upper Byte (`TC<15:8>`). |
| **`WR14`**| Write | Misc Control: Baud Rate Generator Enable (bit 0), BRG source = PCLK (bit 1). |
| **`RR0`** | Read | Transmit/Receive Buffer Status: Rx Character Available (bit 0), Tx Buffer Empty (bit 2), CTS (bit 5), DCD (bit 3). |
| **`RR1`** | Read | Special Receive Condition Status: All Sent (bit 0), Parity Error (bit 4), Rx Overrun (bit 5), Framing Error (bit 6). |
| **`RR8`** | Read | Receive Data Buffer (8-bit incoming character). |

#### Baud Rate Calculation Formula
With clock mode set to $\times 16$:
$$\text{Time Constant (TC)} = \left\lfloor \frac{\text{Clock Frequency}}{2 \times 16 \times \text{Baud Rate}} \right\rfloor - 2$$
For a **4.9152 MHz** PCLK and **9600 Baud**:
$$\text{TC} = \left\lfloor \frac{4,915,200}{32 \times 9600} \right\rfloor - 2 = \frac{4,915,200}{307,200} - 2 = 16 - 2 = 14\text{ (`0x000E`)}$$
- `WR12` = `0x0E`
- `WR13` = `0x00`

### 5.3 Firmware Communication & Cold-Load Polling
During early system initialization, the FEP 3.30 Boot ROM executes entirely in a polled, non-interrupt model:
1. When checking for incoming serial or console keystrokes, `cold-load-stream-read-hardware-character` polls `RR0` bit 0 (`Rx Character Available`).
2. If set, it reads `RR8` (Data Register) and packages the byte into the SLB stream.
3. During transmission, it spins on `RR0` bit 2 (`Tx Buffer Empty`) before writing the character to the data port.
4. Once Genera finishes loading, device drivers configure `WR1` to trigger sequence breaks or hardware interrupts on received characters.

---

## 6. Headless NXP1000 Serial Console Operation

On the NXP1000 (Domino), the serial port serves as the primary system management and emergency maintenance console.

### 6.1 Serial Port Parameters
- **Baud Rate**: **9600 Baud**
- **Word Length**: **8 Data Bits**
- **Stop Bits**: **1 Stop Bit**
- **Parity**: **None (8N1)**
- **Handshaking**: Hardware RTS/CTS supported; software XON/XOFF disabled by default in FEP.

### 6.2 The Hardware Debug Switch
The 2-position front-panel Debug Switch controls firmware trap behavior:

```text
             +-----------------------+
             | NXP1000 Debug Switch  |
             +-----------+-----------+
                         |
           +-------------+-------------+
           |                           |
           v                           v
     [NORMAL POSITION]           [DEBUG POSITION]
           |                           |
  - Unattended server mode    - Maintenance & triage mode
  - On crash/trap: auto-reboot- Interactive FEP prompt ("FEP> ")
  - Bypasses serial prompt    - Cold-load stream to serial port
                              - Full ASCII escape keybindings
```

### 6.3 ASCII Terminal Escape Sequences for Genera Character Mapping
Because an ASCII terminal lacks Symbolics-specific keys (`ABORT`, `RESUME`, `FUNCTION`, `SELECT`, `NETWORK`, `HELP`, etc.), the NXP1000 FEP and Genera serial driver provide an escape translation protocol.
The prefix character is **`Control-_` (`Ctrl-_`, ASCII code `0x1F`)**:

| ASCII Sequence | Decoded Symbolics Character | Architectural Function in FEP / Genera |
|:---|:---|:---|
| `Ctrl-_` `A` | **`ABORT`** | Abort current command or condition; return to top-level loop |
| `Ctrl-_` `R` | **`RESUME`** | Resume from breakpoint or continue paused execution |
| `Ctrl-_` `C` | **`COMPLETE`** | Auto-complete command line or file specification |
| `Ctrl-_` `B` | **`BACK-SPACE`** | Backward character rubout |
| `Ctrl-_` `E` | **`END`** | Move cursor to end of buffer or commit line |
| `Ctrl-_` `X` | **`ESCAPE`** | Command completion / meta-escape |
| `Ctrl-_` `F` | **`REFRESH`** | Clear and redraw current terminal screen |
| `Ctrl-_` `H` | **`HELP`** | Display context-sensitive help or FEP command list |
| `Ctrl-_` `I` | **`CLEAR-INPUT`** | Flush typeahead buffer |
| `Ctrl-_` `L` | **`LINE`** | Advance to next logical line without evaluation |
| `Ctrl-_` `N` | **`NETWORK`** | Access network control facilities |
| `Ctrl-_` `P` | **`PAGE`** | Scroll forward one full page |
| `Ctrl-_` `S` | **`SUSPEND`** | Suspend current process or activity |
| `Ctrl-_` `@` | **`SELECT`** | Open Select Activity menu |
| `Ctrl-_` `#` | **`FUNCTION`** | Access FEP menu or system diagnostic functions |
| `Ctrl-_` `Space` | **`SCROLL`** | Advance window scroll |
| `Ctrl-_` `1` | **`SQUARE`** | Symbolics graphics glyph (Square) |
| `Ctrl-_` `2` | **`CIRCLE`** | Symbolics graphics glyph (Circle) |
| `Ctrl-_` `3` | **`TRIANGLE`** | Symbolics graphics glyph (Triangle) |
| `Ctrl-_` `0` | **`NULL`** | Send null character (`0x00`) |
| `Ctrl-_` `?` | **`HELP-TABLE`** | Print interactive ASCII-to-Symbolics escape table |

#### Sticky Modifier Key Toggles
To input chords involving `Control`, `Meta`, or `Shift` from an ASCII terminal:
- **`Ctrl-^` (`0x1E`)**: Toggle sticky **`Control`** modifier bit.
- **`Ctrl-[` (`0x1B` / `ESC`)**: Toggle sticky **`Meta`** modifier bit.
- **`Ctrl-@` (`0x00`)**: Toggle sticky **`Shift`** modifier bit.

---

## 7. Integration Blueprint for `xl1200-emu`

To support authentic binary execution of `fep330/rom.dump` and full Genera booting across both workstation and headless server configurations, `xl1200-emu` requires a cleanly modularized hardware peripheral architecture.

```text
crates/xl1200-emu/src/
├── bus.rs                     <-- Interconnect routes reads/writes to hw modules
├── hw/
│   ├── mod.rs
│   ├── framebuffer.rs         <-- 1280x1024 1-bit video memory (163,840 bytes)
│   ├── console_slb.rs         <-- SLB packet queue, keycode scanner & mouse
│   ├── uart_z8530.rs          <-- Z8530 SCC state machine, baud gen & buffers
│   └── domino_8032.rs         <-- 8032 microcontroller, calendar clock & reset
```

### 7.1 Framebuffer Module (`hw/framebuffer.rs`)
- **Memory Storage**: Flat contiguous array of 40,960 32-bit words (`[u32; 40960]`) or 163,840 bytes (`Box<[u8; 163840]>`).
- **PMA Mapping**: Responds to reads and writes at physical addresses `0x0088_0000`–`0x008A_7FFF` (PMA).
- **Dirty Page Tracking**: 160-bit dirty page bitset (1 bit per 256-word physical page). Only pages modified during a 60 Hz frame interval are re-uploaded to the host GPU texture.
- **Renderer Backends**:
  - **Headless Mode (`--headless`)**: No rendering overhead. Dirty pages cleared each frame. Supports optional periodic PNG snapshots on signal (e.g. `SIGUSR1`) or CLI command for headless CI testing.
  - **SDL3 Workstation Window (`--gui`)**: Allocates an SDL3 streaming texture (`SDL_PIXELFORMAT_RGBA8888`, $1280 \times 1024$). During the 60 Hz vertical blanking callback:
    - Scans dirty pages.
    - Expands each 1-bit pixel to 32-bit RGBA (White `0xFFFFFFFF` vs Black `0x000000FF`, honoring `BOW-MODE`).
    - Presents texture to the canvas.

### 7.2 Console SLB & Keyboard Module (`hw/console_slb.rs`)
- **Packet Ring Buffer**: A FIFO queue holding 16-bit `command-data` words.
- **Keyboard Translation Engine**:
  - Intercepts host SDL3 key events (or terminal key sequences).
  - Converts host keycodes to authentic Symbolics octal scan codes (`#o000`–`#o127`).
  - Emits `%TYPE-KEY-DOWN` ($0x4000 \mid \text{code}$) on key press.
  - Emits `%TYPE-KEY-UP` ($0x5000 \mid \text{code}$) on key release.
- **Mouse Tracker**:
  - Tracks accumulated host mouse motion.
  - Clamps and emits `%TYPE-MOUSE-MOVE` deltas.
  - Emits `%TYPE-MOUSE-SWITCH` on button changes with reverse-bit rotation (`#o73516240`).

### 7.3 Serial UART Controller (`hw/uart_z8530.rs` & `hw/domino_8032.rs`)
- **Register State Machine**: Full register set for Channel A and B (`WR0`–`WR15`, `RR0`–`RR15`).
- **Baud Rate Generator**: Simulates time-constant down-counting to emulate realistic baud timing and overrun error flags.
- **Host Backend Abstraction**:
  - **Stdio Backend (`--serial stdio`)**: Wires UART Channel B / Domino serial port directly to the host process `stdin` / `stdout`. Allows running the headless NXP1000 FEP interactive prompt inside a standard Unix shell terminal.
  - **PTY Backend (`--serial pty`)**: Allocates a Unix pseudo-terminal (`/dev/pts/N`), allowing external terminal emulators (`picocom`, `minicom`, `xterm`) to connect to the Ivory serial console.
  - **Socket Backend (`--serial tcp:2323`)**: Exposes a raw TCP socket or Telnet endpoint for remote serial debugging.
- **Debug Switch Emulation**: CLI flag `--debug-switch` toggles between `Normal` (auto-reboot) and `Debug` (interactive serial FEP prompt).

### 7.4 Strict Conformance with `AGENTS.md`
- **Zero Synthetic Code**: The emulator does not inject fake bootloader instructions or synthesize string tables (`"FEP> "`).
- **Authentic Firmware Execution**: All initialization, register programming, and console polling execute directly from genuine binaries (`ivory-fep-roms/fep330/rom.dump` and `IFEP-Kernel`).
- **Honest Register Transactions**: The CPU truthfully halts on unhandled opcodes and propagates bus fault exceptions to the debugger.

---

## 8. Verification & Test Plan

1. **Physical Framebuffer Address Range & Stride Verification**:
   - Verify that writes to physical address `0x00880000`–`0x008A7FFF` correctly update the memory array.
   - Assert that scanline index calculation conforms to $\text{offset} = Y \times 40 + \lfloor X / 32 \rfloor$.
   - Test little-endian bit extraction: asserting bit 0 lights pixel $(0, Y)$ and bit 31 lights pixel $(31, Y)$.
2. **SLB Packet Encoding & Keystroke Pipeline**:
   - Unit test injecting Symbolics scan code `#o027` (`ABORT`) into the SLB buffer and verifying that `sys:cold-load-stream-read-hardware-character` correctly unpacks command type `%TYPE-KEY-DOWN` ($0x4000$) and data `#o027`.
3. **Z8530 Baud Rate & Time Constant Test**:
   - Verify that configuring `WR12 = 0x0E`, `WR13 = 0x00` in $\times 16$ mode with a 4.9152 MHz clock yields a calculated baud rate of 9600 baud ($\pm 0.05\%$).
4. **NXP1000 Headless Serial Automation**:
   - Run `xl1200-emu` with `--machine nxp1000 --debug-switch on --serial stdio`.
   - Boot authentic `fep330/rom.dump`.
   - Assert genuine CPU cycle progression to the serial character poll loop.
   - Inject `"Show Machine Configuration\r"` over `stdin` and assert authentic guest FEP response.
