# Technical Investigation & Architectural Specification: Z8530 SCC UART & Domino 8032 Headless Console

**Author**: Milestone 3 Explorer 3  
**Date**: September 5, 2026  
**Target Subsystems**:
- `crates/xl1200-emu/src/hw/uart_z8530.rs` (Zilog Z8530 SCC Serial Communications Controller)
- `crates/xl1200-emu/src/hw/domino_8032.rs` (Intel 8032 Microcontroller & NXP1000 Headless Serial Console)
**Related Architecture**: Symbolics Ivory XL1200 ("Merlin") & NXP1000 ("Domino") Motherboards  
**Reference Sources**:
- Authentic FEP 3.30 Boot ROM (`ivory-fep-roms/fep330/rom.dump`, Part 115988/115989)
- OpenGenera 2.0 System Tree (`og2/combined-release/sys.sct/` in `i-sys/`, `sys/`, `window/`, `io1/`)
- Architectural Survey Report: `survey_console_explorer/report.md`
- Standalone Test Suite Harness: `crates/xl1200-emu/tests/standalone_harness/mod.rs`

---

## 1. Executive Summary

This investigation delivers the complete architectural design and specification for the serial communications and supervisory microcontroller subsystems of standalone Symbolics Ivory systems:
1. **Zilog Z8530 SCC UART (`uart_z8530.rs`)**:
   - Resides at base physical memory address **`0x00880200`** (`0o0042001000`) on the Merlin motherboard.
   - Implements two full-duplex asynchronous channels: Channel A (primary console port) and Channel B (rear bulkhead D-sub 25-pin port).
   - Features complete register sets: Write Registers WR0–WR15 (command, receiver, clock modes, transmitter, baud time constants, miscellaneous control) and Read Registers RR0–RR15 (buffer status, special conditions, interrupt vectors, receive data).
   - Includes a baud rate generator conforming to the hardware formula:
     $$\text{TC} = \left\lfloor \frac{\text{Clock Frequency}}{2 \times \text{Clock Mode} \times \text{Baud Rate}} \right\rfloor - 2$$
     Yielding exactly **$\text{TC} = 14$ (`0x000E`)** for 9600 Baud 8N1 at 4.9152 MHz with clock mode $\times 16$.
   - Models polled, non-blocking transmission and reception lifecycle matching early FEP boot firmware.
2. **Host Serial Backend Abstraction**:
   - A modular `SerialBackend` trait supporting:
     - `MemorySerialBackend`: In-memory FIFO queues enabling deterministic testing without OS I/O side effects.
     - `StdioSerialBackend`: Direct wiring to host `stdin`/`stdout` for interactive CLI operation (`--serial stdio`).
     - `NullSerialBackend`: Discards output and provides EOF for headless benchmark runs.
3. **Domino Intel 8032 Microcontroller & NXP1000 Headless Console (`domino_8032.rs`)**:
   - Simulates the supervisory Intel 8032 (MCS-51) microcontroller on the headless NXP1000 motherboard (`%SYSTEM-TYPE-NXP1000 = 0o1015`).
   - Implements the front-panel **2-position Debug Switch**:
     - `Normal`: Unattended server mode. Auto-reboots on conditions or traps, bypassing the interactive prompt.
     - `Debug`: Maintenance & triage mode. Routes interactive FEP command loop (`FEP> `) and cold load streams to the serial port.
   - Implements the authentic **ASCII `Control-_` (`0x1F`) Symbolics escape sequence translator**, mapping standard ASCII terminal keys to Symbolics workstation keys (`ABORT`, `RESUME`, `COMPLETE`, `SELECT`, `FUNCTION`, `REFRESH`, `HELP`, `CLEAR-INPUT`, etc.).
   - Tracks sticky modifier states (`Control`, `Meta`, `Shift`).
   - Emulates the 8032 battery-backed real-time calendar clock (`DOMINO-READ-CALENDAR-CLOCK-INTERNAL`) and reset register (`%domino-reset-register`).
4. **Motherboard Bus Interconnect & HardwareManager Integration**:
   - Integrates cleanly into `HardwareManager` with interior mutability (`RefCell`), routing Zone 31 physical reads and writes seamlessly to guest memory.

---

## 2. Zilog Z8530 SCC Register Mapping & Hardware Architecture

### 2.1 Physical Address Space Layout
On the Symbolics Merlin motherboard, peripheral I/O registers are mapped directly into physical address space (Zone 31, VMA=PMA) starting at base `0x00880000`. The Zilog Z8530 SCC is assigned the 4-word block starting at `0x00880200`:

| Physical Address (Hex) | Octal Address | Port Designation | Access Type | Function / Register |
|:---|:---:|:---|:---:|:---|
| **`0x0088_0200`** | `0o0042001000` | `Z8530_CHA_CTL` | R/W | **Channel A Control / Status Port** (WR0–WR15 write, RR0–RR15 read) |
| **`0x0088_0201`** | `0o0042001001` | `Z8530_CHA_DAT` | R/W | **Channel A Data Port** (WR8 transmit buffer write, RR8 receive FIFO read) |
| **`0x0088_0202`** | `0o0042001002` | `Z8530_CHB_CTL` | R/W | **Channel B Control / Status Port** (WR0–WR15 write, RR0–RR15 read) |
| **`0x0088_0203`** | `0o0042001003` | `Z8530_CHB_DAT` | R/W | **Channel B Data Port** (WR8 transmit buffer write, RR8 receive FIFO read) |

> **Architectural Note on Indirect Port Access**:  
> In addition to direct data port addressing at `0x00880201` / `0x00880203`, standard Z8530 programming allows data transfers through the Control ports (`0x00880200` / `0x00880202`) when the register pointer is set to 8 (WR8 for transmit, RR8 for receive). The emulator design transparently supports both access mechanisms.

---

### 2.2 Write Register Bank (WR0–WR15)

Internal registers are selected by writing an index pointer to WR0, followed by the register payload. If the command in WR0 is `001_2` ("Point High"), 8 is added to the pointer.

| Register | Name / Function | Bitfield Specifications & Emulator Behavior |
|:---:|:---|:---|
| **`WR0`** | **Command & Register Pointer** | - Bits `<2:0>`: Register Pointer (0–7).<br>- Bits `<5:3>`: Command Code:<br>  - `000`: Null command.<br>  - `001`: Point High (selects registers 8–15 on next cycle).<br>  - `010`: Reset External/Status Interrupts (clears Break/Abort in RR0).<br>  - `011`: Channel Reset (restores channel to power-on defaults).<br>  - `100`: Enable Interrupt on Next Rx Character.<br>  - `101`: Reset Tx Interrupt Pending.<br>  - `110`: Error Reset (clears parity, framing, overrun in RR1).<br>  - `111`: Reset Highest IUS.<br>- Bits `<7:6>`: CRC Reset Code. |
| **`WR1`** | **Tx/Rx Interrupt & DMA Enable** | - Bit 0: External/Status Interrupt Enable.<br>- Bit 1: Tx Interrupt Enable.<br>- Bit 2: Parity Is Special Condition.<br>- Bits `<4:3>`: Rx Interrupt Mode (`00`=Disabled, `01`=First Char, `10`=All Chars, `11`=Special Only).<br>- Bit 5: Wait/DMA on Rx/Tx.<br>- Bits `<7:6>`: Wait/DMA Request Control. |
| **`WR2`** | **Interrupt Vector** | - Bits `<7:0>`: Base interrupt vector returned during interrupt acknowledge. |
| **`WR3`** | **Receiver Parameters** | - Bit 0: Rx Enable (`1` = active receiver).<br>- Bit 1: Sync Character Load Inhibit.<br>- Bit 2: Address Search Mode.<br>- Bit 3: Rx CRC Enable.<br>- Bit 4: Enter Hunt Phase.<br>- Bit 5: Auto Enables (`1` = hardware CTS/DCD pin control).<br>- Bits `<7:6>`: Rx Bits/Character (`00`=5, `01`=7, `10`=6, `11`=8 bits). |
| **`WR4`** | **Clock & Framing Modes** | - Bit 0: Parity Enable.<br>- Bit 1: Even Parity (`1` = Even, `0` = Odd).<br>- Bits `<3:2>`: Stop Bits (`01` = 1 Stop Bit, `10` = 1.5 Stop Bits, `11` = 2 Stop Bits).<br>- Bits `<5:4>`: Sync Mode select.<br>- Bits `<7:6>`: Clock Rate Mode (`00`=x1, `01`=x16 standard async, `10`=x32, `11`=x64). |
| **`WR5`** | **Transmitter Parameters** | - Bit 0: Tx CRC Enable.<br>- Bit 1: RTS line assertion (`1` = active).<br>- Bit 2: SDLC CRC-16 polynomial select.<br>- Bit 3: Tx Enable (`1` = active transmitter).<br>- Bit 4: Send Break.<br>- Bits `<6:5>`: Tx Bits/Character (`00`=5, `01`=7, `10`=6, `11`=8 bits).<br>- Bit 7: DTR line assertion (`1` = active). |
| **`WR6`** | **Sync Characters / SDLC Address** | - Bits `<7:0>`: Sync character low byte or SDLC station address. |
| **`WR7`** | **Sync Characters / SDLC Flag** | - Bits `<7:0>`: Sync character high byte or SDLC flag (`0x7E`). |
| **`WR8`** | **Transmit Data Buffer** | - Bits `<7:0>`: Writing a byte here directly queues it into `tx_buffer` and forwards to the host backend sink. |
| **`WR9`** | **Master Interrupt & Reset Control** | - Bits `<7:6>`: Reset Command (`00`=None, `01`=Channel B Reset, `10`=Channel A Reset, `11`=Hardware Reset).<br>- Bit 3: Status High/Low.<br>- Bit 2: Master Interrupt Enable (MIE).<br>- Bit 1: Disable Lower Chain.<br>- Bit 0: No Vector (NV). |
| **`WR10`** | **Miscellaneous Tx/Rx Control** | - Encoding modes: NRZ, NRZI, FM0, FM1; CRC presets. |
| **`WR11`** | **Clock Mode Control** | - Bits `<1:0>`: TRxC pin direction.<br>- Bits `<4:3>`: Transmitter Clock Source (`10` = Baud Rate Generator output).<br>- Bits `<6:5>`: Receiver Clock Source (`10` = Baud Rate Generator output).<br>- Bit 7: TRxC Output source. |
| **`WR12`** | **Baud Rate Generator Time Constant Lower** | - Bits `<7:0>`: Lower 8 bits of time constant (`TC<7:0>`). |
| **`WR13`** | **Baud Rate Generator Time Constant Upper** | - Bits `<7:0>`: Upper 8 bits of time constant (`TC<15:8>`). |
| **`WR14`** | **Miscellaneous Control** | - Bit 0: Baud Rate Generator Enable (`1` = running).<br>- Bit 1: BRG Clock Source (`0` = RTxC pin, `1` = PCLK peripheral bus clock).<br>- Bits `<7:5>`: DPLL commands. |
| **`WR15`** | **External/Status Interrupt Control** | - Interrupt mask bits for Zero Count, DCD, CTS, Break/Abort. |

---

### 2.3 Read Register Bank (RR0–RR15)

| Register | Name / Function | Bitfield Specifications & Dynamic Semantics |
|:---:|:---|:---|
| **`RR0`** | **Buffer & Line Status** | - **Bit 0: `Rx Character Available` (`RxCA`)** (`1` = byte waiting in `rx_fifo`).<br>- Bit 1: `Zero Count` (`ZC`) (`1` = BRG timer expired).<br>- **Bit 2: `Tx Buffer Empty` (`TxBE`)** (`1` = transmitter ready to accept byte; asserted on reset).<br>- Bit 3: `DCD` (Data Carrier Detect line status; default `1`).<br>- Bit 4: `Sync / Hunt`.<br>- Bit 5: `CTS` (Clear To Send line status; default `1`).<br>- Bit 6: `Tx Underrun / EOM`.<br>- Bit 7: `Break / Abort` detected. |
| **`RR1`** | **Special Receive Conditions** | - Bit 0: `All Sent` (`1` = shift register empty).<br>- Bit 4: `Parity Error`.<br>- Bit 5: `Rx Overrun`.<br>- Bit 6: `CRC / Framing Error`.<br>- Bit 7: `End of Frame (SDLC)`. |
| **`RR2`** | **Interrupt Vector** | - Channel A: returns WR2 unmodified.<br>- Channel B: returns vector modified by highest-priority pending interrupt source. |
| **`RR3`** | **Interrupt Pending Flags** | - Channel A bits `<5:3>` indicate Channel A pending interrupts.<br>- Channel A bits `<2:0>` indicate Channel B pending interrupts. |
| **`RR8`** | **Receive Data Register** | - Bits `<7:0>`: Reading RR8 returns the oldest byte from `rx_fifo` and pops it from the queue.<br>- If the queue becomes empty, RR0 bit 0 (`RxCA`) clears to `0`. |
| **`RR10`** | **Miscellaneous Status** | - Loop mode and DPLL status flags. |
| **`RR12`** | **Baud Rate Time Constant Lower Readback** | - Returns lower byte of time constant (`TC<7:0>`). |
| **`RR13`** | **Baud Rate Time Constant Upper Readback** | - Returns upper byte of time constant (`TC<15:8>`). |
| **`RR15`** | **External/Status Interrupt Flag Copy** | - Returns state of external status interrupt flags. |

---

### 2.4 Baud Rate Generator Time Constant Proof

In the Zilog Z8530 SCC, the Baud Rate Generator uses a 16-bit down-counter driven by the peripheral clock ($f_{\text{PCLK}}$) or the external RTxC pin:

$$\text{TC} = \left\lfloor \frac{f_{\text{clock}}}{2 \times M_{\text{clock}} \times B} \right\rfloor - 2$$

Where:
- $f_{\text{clock}} = 4,915,200\text{ Hz}$ (4.9152 MHz master crystal oscillator on Merlin).
- $B = 9600\text{ Baud}$ (Standard Symbolics FEP console speed).
- $M_{\text{clock}} = 16$ ($\times 16$ clock multiplier configured via `WR4` bits `<7:6> = 01_2`).

Substituting the parameters:
$$\text{Denominator} = 2 \times 16 \times 9600 = 32 \times 9600 = 307,200\text{ Hz}$$
$$\frac{f_{\text{clock}}}{\text{Denominator}} = \frac{4,915,200}{307,200} = 16$$
$$\text{TC} = 16 - 2 = 14 = \text{`0x000E`}$$

Therefore:
- **`WR12`** (`TC<7:0>`) = `0x0E` (14)
- **`WR13`** (`TC<15:8>`) = `0x00` (0)

Conversely, computing the effective baud rate from $\text{TC} = 14$:
$$B = \frac{4,915,200}{2 \times 16 \times (14 + 2)} = \frac{4,915,200}{32 \times 16} = \frac{4,915,200}{512} = 9600\text{ Baud}$$
The error is identically **0.00%**, providing a crystal-accurate serial framing clock.

---

### 2.5 Polled Non-Blocking Transmission & Reception Lifecycle

During early cold-boot execution (`ivory-fep-roms/fep330/rom.dump`), interrupts are disabled. Firmware interacts with the UART strictly via polling:
1. **Transmit Lifecycle**:
   - Firmware reads RR0 via Control Port `0x00880200`.
   - Tests bit 2 (`rr0::TX_BUFFER_EMPTY`).
   - When set, writes character byte to Data Port `0x00880201` (or Control Port with pointer 8).
   - The emulator appends the byte to `tx_buffer`, dispatches to the host backend, and keeps `TX_BUFFER_EMPTY` asserted to prevent CPU spin stalling.
2. **Receive Lifecycle**:
   - Firmware reads RR0 via Control Port `0x00880200`.
   - Tests bit 0 (`rr0::RX_CHAR_AVAILABLE`).
   - If `0`, returns immediately (`None`) without stalling.
   - If `1`, reads Data Port `0x00880201` (or RR8).
   - The emulator pops the front byte from `rx_fifo`. If the queue is now empty, it clears bit 0 of RR0.

---

## 3. Host Serial Backend Abstraction

To decouple guest UART simulation from host operating system I/O primitives, the emulator defines a clean trait interface:

```rust
pub trait SerialBackend: Send + std::fmt::Debug {
    /// Transmit a byte to the host sink.
    fn write_byte(&mut self, byte: u8);
    /// Receive a byte from the host source (non-blocking).
    fn read_byte(&mut self) -> Option<u8>;
    /// Flush pending host buffers.
    fn flush(&mut self) {}
}
```

### 3.1 Backend Implementations
1. **`MemorySerialBackend`**:
   - Stores transmitted bytes in `Vec<u8>` and incoming bytes in `VecDeque<u8>`.
   - Methods `inject_input(&[u8])`, `take_output() -> Vec<u8>`, and `output() -> &[u8]`.
   - Essential for unit tests, Tier 1–4 boundary testing, and headless CI pipelines.
2. **`StdioSerialBackend`**:
   - Transmits guest bytes directly to host `std::io::stdout()`.
   - Reads incoming keystrokes from host `std::io::stdin()`.
   - Enables running interactive FEP sessions in standard Linux/macOS shell terminals (`--serial stdio`).
3. **`NullSerialBackend`**:
   - Silently drops all written bytes and returns `None` on read.
   - Used for headless batch tests where serial output is unneeded.

---

## 4. Domino Intel 8032 Microcontroller & NXP1000 Headless Serial Console

### 4.1 System Role & Hardware Taxonomy
The Symbolics NXP1000 ("Domino") is an enterprise departmental server. Unlike the Merlin workstation family:
- It contains **no physical video hardware or bitmapped CRT framebuffer**.
- The primary administrative interface is an RS-232 serial terminal.
- An onboard **Intel 8032 microcontroller** (8-bit MCS-51 core) manages board supervisory functions, real-time clock, interval timing, and reset flags.

```text
                  +----------------------------------------------+
                  |         Symbolics NXP1000 Front Panel        |
                  +----------------------------------------------+
                                  |              |
                         [DEBUG SWITCH]     [RS-232 PORT]
                         /            \          |
             [Normal Pos]      [Debug Pos]       |
                  |                   |          v
          Auto-reboot on      Routes FEP prompt  VT100 Terminal
          crash/trap; bypasses & cold load to    (9600 8N1 with
          serial prompt       RS-232 serial      Ctrl-_ escapes)
```

---

### 4.2 Hardware 2-Position Debug Switch
The chassis front panel features a physical 2-position toggle switch:
- **`Normal` Position (Down)**:
  - Intended for production rackmount installations.
  - If Genera encounters a fatal condition or the CPU drops into the FEP during boot, firmware automatically reloads the boot world from disk and restarts without waiting for human intervention.
- **`Debug` Position (Up)**:
  - Intended for maintenance, software upgrades, and hardware diagnostics.
  - Firmware attaches the interactive FEP command loop (`FEP> `) and cold load stream to the RS-232 serial port.
  - Enables full interactive console triage over an ASCII serial terminal.

In code:
```rust
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum DebugSwitchPosition {
    Normal,
    Debug,
}
```

---

### 4.3 ASCII `Control-_` Symbolics Genera Escape Sequence Translator
Because standard ASCII terminals (VT100, xterm) lack Symbolics workstation keys (`ABORT`, `RESUME`, `SELECT`, `FUNCTION`, `COMPLETE`, `HELP`), the NXP1000 firmware defines an escape protocol prefixed by **`Control-_` (`0x1F`, ASCII 31 Unit Separator)**.

#### Authoritative Escape Translation Table

| ASCII Sequence | Target Symbolics Key | Hex Code | Octal Scan Code | Function in Genera / FEP |
|:---|:---|:---:|:---:|:---|
| `Ctrl-_` `A` / `a` | **`ABORT`** | `0x05` | `#o027` | Abort current command or condition; return to top-level prompt |
| `Ctrl-_` `B` / `b` | **`BREAK`** / `RUBOUT` | `0x06` | `#o040` | Break / backward character rubout |
| `Ctrl-_` `C` / `c` | **`COMPLETE`** | `0x27` | `#o047` | Complete current command name or pathname |
| `Ctrl-_` `D` / `E` | **`END`** | `0x0F` | `#o017` | Move cursor to end of buffer or commit line |
| `Ctrl-_` `F` / `f` | **`FUNCTION`** | `0x03` | `#o060` | Invoke FEP function menu or system diagnostics |
| `Ctrl-_` `H` / `h` | **`HELP`** (`?`) | `0x3F` | `#o037` | Display context-sensitive help or resident FEP commands |
| `Ctrl-_` `I` / `i` | **`CLEAR-INPUT`** | `0x08` | `#o125` | Flush keyboard typeahead buffer |
| `Ctrl-_` `L` / `l` | **`LINE`** | `0x2F` | `#o057` | Insert newline without submitting expression |
| `Ctrl-_` `N` / `n` | **`NETWORK`** | `0x02` | `#o050` | Access network configuration and Chaosnet diagnostics |
| `Ctrl-_` `P` / `p` | **`PAGE`** | `0x37` | `#o067` | Scroll forward one full page |
| `Ctrl-_` `R` / `r` | **`REFRESH`** | `0x04` | `#o121` | Clear and redraw terminal screen |
| `Ctrl-_` `S` / `@` | **`SELECT`** | `0x01` | `#o010` | Open Activity Select menu |
| `Ctrl-_` `U` / `u` | **`RESUME`** | `0x07` | `#o127` | Resume from breakpoint or continue paused process |
| `Ctrl-_` `X` / `x` | **`ESCAPE`** | `0x50` | `#o120` | Command completion / meta-escape |
| `Ctrl-_` `Space` | **`SCROLL`** | `0x06` | `#o006` | Advance window scroll |
| `Ctrl-_` `1` | **`SQUARE`** | `0x52` | `#o122` | Symbolics glyph (Square) |
| `Ctrl-_` `2` | **`CIRCLE`** | `0x53` | `#o123` | Symbolics glyph (Circle) |
| `Ctrl-_` `3` | **`TRIANGLE`**| `0x54` | `#o124` | Symbolics glyph (Triangle) |
| `Ctrl-_` `0` | **`NULL`** | `0x00` | `#o000` | Send raw null byte |
| `Ctrl-_` `Ctrl-_` | **Toggle Escape** | `0x1F` | — | Cancels escape mode; sends literal `0x1F` |

---

### 4.4 Sticky Modifier Key Tracking
To type chords involving `Control`, `Meta`, or `Shift` from an ASCII terminal:
- **`Ctrl-^` (`0x1E`)**: Toggles sticky **`Control`** modifier bit (`modifier_mask::CONTROL = 0x0200`).
- **`Ctrl-[` (`0x1B` / ESC)**: Toggles sticky **`Meta`** modifier bit (`modifier_mask::META = 0x0400`).
- **`Ctrl-@` (`0x00` / NUL)**: Toggles sticky **`Shift`** modifier bit (`modifier_mask::SHIFT = 0x0100`).

The `Nxp1000SerialConsole::feed_char_tagged` method merges active sticky modifier bits into the high byte of the returned 16-bit character word.

---

### 4.5 Intel 8032 Real-Time Calendar Clock & Reset Register
- **Calendar Clock**:
  - Maintained as a 7-byte register sequence: `[sec, min, hour, day, month, year, day_of_week]`.
  - Accessible via `read_calendar_clock()` and `set_calendar_clock()`.
  - Directly satisfies Genera's `(CLI::DOMINO-READ-CALENDAR-CLOCK-INTERNAL)` without requiring host clock interrupts.
- **Domino Reset Register (`%domino-reset-register`)**:
  - Mapped at PMA `0x0A00_0000` (`#o01200000000`).
  - Bit 0: Heartbeat LED (updated by bit 20 of microsecond clock).
  - Bit 1: Cache Enable (`%%domino-cache-enable`).
  - Bit 2: System Run Light.
  - Bit 3: Software Reset request.

---

## 5. Motherboard Bus Interconnect & HardwareManager Integration

### 5.1 Bus Routing Architecture
In `crates/xl1200-emu/src/hw/mod.rs`, `HardwareManager` coordinates all peripheral devices:
1. `Z8530Uart` is added as `pub uart: RefCell<Z8530Uart>`.
2. `Domino8032Controller` is added as `pub domino: RefCell<Domino8032Controller>`.
3. `is_hardware_address(pma)` is expanded to include `Z8530_CHA_CTL_ADDR..=Z8530_CHB_DAT_ADDR` (`0x00880200`–`0x00880203`) and `DOMINO_RESET_REG_ADDR` (`0x0A000000`).
4. `read_word(pma)` routes:
   - `0x00880200`: reads Channel A Control (`read_channel_control(0)`).
   - `0x00880201`: reads Channel A Data (`read_channel_data(0)`).
   - `0x00880202`: reads Channel B Control (`read_channel_control(1)`).
   - `0x00880203`: reads Channel B Data (`read_channel_data(1)`).
   - `0x0A000000`: reads `domino.read_reset_register()`.
   Values are returned as `Word::new(CdrCode::Next, DataType::Fixnum, val)`.
5. `write_word(pma, word, ram)` routes writes with byte truncation (`(word.data() & 0xFF) as u8`) to the corresponding channel registers or reset register.
6. `reset()` invokes `self.uart.borrow_mut().reset()` and `self.domino.borrow_mut().reset()`.

A full unified patch is prepared in `.agents/explorer_m3_3/proposed_hw_integration.patch`.

---

## 6. Verification & Test Plan

### 6.1 Compatibility with Standalone Test Suites
The proposed modules maintain bitwise and API parity with the mock structures in `crates/xl1200-emu/tests/standalone_harness/mod.rs`:
- `Z8530Uart`: Exposes identical public fields `wr`, `rr`, `tx_buffer`, `rx_fifo`, `reg_pointer`, and identical methods `write_control`, `read_status`, `write_data`, `read_data`, `calculate_baud_time_constant`.
- `Nxp1000SerialConsole`: Exposes identical public fields `debug_switch`, `escape_active`, `output_stream`, `input_stream`, and identical method `feed_char`.

### 6.2 Existing Passing Test Baseline
All 115 tests in the standalone hardware test suite pass:
- `standalone_tier1_tests.rs`: Tests 608–648 (F12 UART base address, reset RR0, write_data buffer, read_data FIFO, baud generator TC=14) and 650–692 (F13 Debug Switch, Ctrl-_ prefix, Abort/Break mapping, ASCII passthrough).
- `standalone_tier2_boundaries_tests.rs`: Tests 587–620 (zero baud, zero clock mode, clock too low, empty FIFO, indirect pointer) and 622–668 (consecutive Ctrl-_, unmapped escapes, case-insensitivity, null byte passthrough).
- `standalone_tier3_combinations_tests.rs`: Tests 226–263 (UART Tx + NXP1000 headless console, Debug switch + UART prompt) and 376–395 (Baud rate + Ctrl-_ escape stream).
- `standalone_tier4_scenarios_tests.rs`: Scenario 4 (Headless NXP1000 serial console lifecycle) and Scenario 8 (Domino headless server boot sequence).

### 6.3 Independent Verification Commands
```bash
# 1. Compile proposed modules in isolation
nix develop --command rustc --edition 2021 --crate-type lib .agents/explorer_m3_3/proposed_uart_z8530.rs -o /tmp/test_uart.rlib
nix develop --command rustc --edition 2021 --crate-type lib .agents/explorer_m3_3/proposed_domino_8032.rs -o /tmp/test_domino.rlib
rm -f /tmp/test_uart.rlib /tmp/test_domino.rlib

# 2. Run existing standalone test suites
nix develop --command cargo test --test standalone_tier1_tests
nix develop --command cargo test --test standalone_tier2_boundaries_tests
nix develop --command cargo test --test standalone_tier3_combinations_tests
nix develop --command cargo test --test standalone_tier4_scenarios_tests
```

---

## 7. Artifact Manifest

| Artifact File | Purpose / Contents |
|:---|:---|
| `.agents/explorer_m3_3/proposed_uart_z8530.rs` | Complete, fully compilable production Rust implementation of Zilog Z8530 SCC UART with dual channels, baud generator, and backend traits. |
| `.agents/explorer_m3_3/proposed_domino_8032.rs` | Complete, fully compilable production Rust implementation of Intel 8032 microcontroller, Debug Switch, ASCII Ctrl-_ escape translator, and calendar clock. |
| `.agents/explorer_m3_3/proposed_hw_integration.patch` | Clean unified diff patching `crates/xl1200-emu/src/hw/mod.rs` to integrate both modules into `HardwareManager`. |
| `.agents/explorer_m3_3/report.md` | Comprehensive architectural report (this document). |
| `.agents/explorer_m3_3/handoff.md` | 5-Component self-contained handoff report for Milestone 3 workers and parent orchestrator. |
