# Technical Architecture & Implementation Design: Console SLB Packet Queue & Keyboard Scan Code Engine

**Document Identifier**: `REPORT-M3-EXPLORER-2`  
**Author**: Milestone 3 Explorer 2 (Technical Explorer)  
**Date**: September 5, 2026  
**Status**: Authoritative Architectural Specification & Rust Design  
**Target File**: `crates/xl1200-emu/src/hw/console_slb.rs`  
**Integrated With**: `crates/xl1200-emu/src/hw/mod.rs` (`HardwareManager`), `crates/xl1200-emu/src/bus.rs` (`SystemBus`)

---

## 1. Executive Summary & Hardware Context

In the physical Symbolics Ivory XL1200 / XL400 / XL1201 ("Merlin" motherboard architecture), all console interactions—including keystrokes, Hawley 3-button mouse displacement and clicks, monitor status, and console serial events—are mediated by the **Synchronous Line Board (SLB)** console subsystem.

Unlike coprocessor implementations (such as MacIvory / UX1200) where keyboard events are marshaled through host memory shared queues (`ColdLoadChannel.keyboard_queue` in `embCommunicationArea`), standalone Ivory motherboards map the console SLB directly into **Zone 31 Physical Memory Address (PMA)** space at:
```text
SLB_PORT_ADDR = 0x00880020  (octal #o0042000040)
```

When the guest CPU executes firmware character read routines such as `sys:cold-load-stream-read-hardware-character` (slot 35 of `FEP-COMMUNICATION-AREA` at PMA `0x41000`), it reads a **16-bit packed packet word** directly from this port.

This report establishes the complete specification and concrete Rust implementation blueprint for `crates/xl1200-emu/src/hw/console_slb.rs`:
1. **SLB 16-Bit Packet Protocol**: Bitfield structure, canonical opcode types (`%TYPE-MOUSE-SWITCH`, `%TYPE-MOUSE-MOVE`, `%TYPE-ALL-KEYS-UP`, `%TYPE-STATUS`, `%TYPE-KEY-DOWN`, `%TYPE-KEY-UP`, `%TYPE-SERIAL-WINDOW`, `%TYPE-SERIAL-IN`), and reconciliation with existing test harness mocks.
2. **Physical Keyboard Matrix & 88-Key Symbolics Scan Code Table**: Complete extraction from ground-truth Genera sources (`define-keyboard-layout :symbolics`, Numeric ID `#x00010004`), proving a contiguous, bijective permutation over `0..=87` (`#o000`–`#o127`).
3. **Hawley 3-Button Mouse Tracker & Bit-Reversal Rotation Lookup (`#o73516240`)**: Rigorous mathematical proof of the 24-bit bit-reversal lookup table, explaining why Hawley hardware reversed the button bits and how Genera extracts Left/Middle/Right buttons.
4. **SLB Packet Ring Buffer & Polling Interface**: High-efficiency circular FIFO buffer with overrun tracking and non-blocking polling mechanics.
5. **Memory Interconnect & HardwareManager Integration**: Address decoding in Zone 31, bus routing, and CPU interaction.

---

## 2. SLB 16-Bit Packet Protocol Specification

### 2.1 Bitfield Layout of the SLB Packet Word

All events transmitted by the SLB hardware controller to the Ivory CPU are packed into an unsigned 16-bit integer (`u16`). As confirmed by `og2/combined-release/sys.sct/i-sys/wired-console.lisp.~17~` (lines 306–358):

```text
 15          12 11        8 7                         0
+---+----------+-----------+---------------------------+
| X |   Type   |  Sub-Cmd  |         Data Byte         |
+---+----------+-----------+---------------------------+
 <------- Command (Bits 15:8) ------->
```

- **Bits `<15:8>` (`command`)**: 8-bit command byte (`(command_data >> 8) & 0xFF`).
- **Bits `<14:12>` (`type`)**: 3-bit Packet Type code (`(command >> 4) & 0x7` or `(command_data >> 12) & 0x7`).
- **Bits `<11:8>` (`sub-cmd`)**: 4-bit Sub-command / parameter field (`command & 0x0F`):
  - In `%TYPE-MOUSE-SWITCH`: bits `<10:8>` hold raw reversed button state (`command & 0x07`).
  - In `%TYPE-MOUSE-MOVE`: bits `<11:10>` hold delta X (`(command >> 2) & 0x03`), bits `<9:8>` hold delta Y (`command & 0x03`).
  - In `%TYPE-STATUS`: bits `<11:9>` select parameter type (`(command >> 1) & 0x07`).
  - In `%TYPE-SERIAL-WINDOW`: bits `<10:8>` hold window size (`command & 0x07`).
- **Bits `<7:0>` (`data`)**: 8-bit data payload (`command_data & 0xFF`):
  - In `%TYPE-KEY-DOWN` / `%TYPE-KEY-UP`: 8-bit physical Symbolics keyboard scan code (`#o000`–`#o127`).
  - In `%TYPE-STATUS`: status value byte.
  - In `%TYPE-SERIAL-IN`: incoming serial character byte.
- **Bit `<15>`**: High bit of command byte (used as bit 7 in `%TYPE-STATUS` reconstruction).

---

### 2.2 Packet Type Enumeration (`*SLB-CONSOLE-BYTE-TYPES*`)

The canonical enumeration from `wired-console.lisp` defines 8 distinct packet types:

| Type ID | Lisp Enumeration Constant | Bitfield `<14:12>` | Base Mask (Hex) | Description & Payload Mechanics |
|:---:|:---|:---:|:---:|:---|
| **0** | **`%TYPE-MOUSE-SWITCH`** | `000_2` | `0x0000` | Hawley mouse button event. Bits `<10:8>` carry raw hardware button bits, reversed via `#o73516240` lookup. |
| **1** | **`%TYPE-MOUSE-MOVE`** | `001_2` | `0x1000` | Relative mouse displacement. Bits `<11:10>`: delta X, bits `<9:8>`: delta Y. Encoding: `0`=0, `1`=+1, `2`=-1. |
| **2** | **`%TYPE-ALL-KEYS-UP`** | `010_2` | `0x2000` | Global matrix clear. Emitted on keyboard reset or when all keys are released; clears `KBD-KEY-STATES`. |
| **3** | **`%TYPE-STATUS`** | `011_2` | `0x3000` | Console hardware status: selector in `<11:9>` (0=Brightness, 1=Volume, 2=Power-up switchpack, 4=Modem lines). |
| **4** | **`%TYPE-KEY-DOWN`** | `100_2` | `0x4000` | Key pressed. Bits `<7:0>` contain the 88-key physical scan code (`#o000`–`#o127`). Packet word: `0x4000 | code`. |
| **5** | **`%TYPE-KEY-UP`** | `101_2` | `0x5000` | Key released. Bits `<7:0>` contain the physical scan code (`#o000`–`#o127`). Packet word: `0x5000 | code`. |
| **6** | **`%TYPE-SERIAL-WINDOW`** | `110_2` | `0x6000` | Flow control window size update in bits `<10:8>` (clamped to max 4). |
| **7** | **`%TYPE-SERIAL-IN`** | `111_2` | `0x7000` | Serial data byte received. Bits `<10:7>` and `<6:0>` assembled into 8-bit character. |

---

### 2.3 Analysis of Legacy Test Harness Discrepancy & Compatibility Bridge

During earlier milestone scaffolding (Milestones 1 & 2), the test harness module `crates/xl1200-emu/tests/standalone_harness/mod.rs` defined:

```rust
// Legacy standalone_harness/mod.rs definitions:
pub mod slb_packet {
    pub const TYPE_KEY_DOWN: u16 = 0x4000;
    pub const TYPE_KEY_UP: u16 = 0x5000;
    pub const TYPE_MOUSE_MOVE: u16 = 0x2000;    // <--- Differs from authentic 0x1000
    pub const TYPE_MOUSE_SWITCH: u16 = 0x3000;  // <--- Differs from authentic 0x0000
}
```

#### Ground-Truth Comparison
1. In authentic Genera microcode and firmware (`wired-console.lisp` line 289):
   - `0x0000` (`0 << 12`) is `%TYPE-MOUSE-SWITCH`.
   - `0x1000` (`1 << 12`) is `%TYPE-MOUSE-MOVE`.
   - `0x2000` (`2 << 12`) is `%TYPE-ALL-KEYS-UP`.
   - `0x3000` (`3 << 12`) is `%TYPE-STATUS`.
   - `0x4000` (`4 << 12`) is `%TYPE-KEY-DOWN`.
   - `0x5000` (`5 << 12`) is `%TYPE-KEY-UP`.
2. Existing tier tests (`standalone_tier1_tests.rs:568-573`) asserted:
   `assert_eq!(slb_packet::TYPE_MOUSE_MOVE, 0x2000);`
   `assert_eq!(slb_packet::TYPE_MOUSE_SWITCH, 0x3000);`
3. **Architectural Resolution**:
   In `crates/xl1200-emu/src/hw/console_slb.rs`:
   - Define canonical authentic constants matching Genera:
     `TYPE_MOUSE_SWITCH = 0x0000`, `TYPE_MOUSE_MOVE = 0x1000`, `TYPE_ALL_KEYS_UP = 0x2000`, `TYPE_STATUS = 0x3000`, `TYPE_KEY_DOWN = 0x4000`, `TYPE_KEY_UP = 0x5000`.
   - Provide legacy compatibility aliases (`LEGACY_TYPE_MOUSE_MOVE = 0x2000`, `LEGACY_TYPE_MOUSE_SWITCH = 0x3000`) so existing test harness tests compile and pass without regressions, while new hardware code operates on canonical values.

---

## 3. Physical Keyboard Matrix & 88-Key Symbolics Scan Code Table

### 3.1 Ground-Truth Keyboard Architecture

The authentic Symbolics workstation keyboard layout is defined in `og2/combined-release/sys.sct/embedding/keyboards/keyboards.lisp.~95~` (lines 60–163) under:
```lisp
(define-keyboard-layout :symbolics
  (:default-mapping-table si:kbd-new-table)
  (:legend-character-style '(:swiss nil nil))
  (:numeric-id #x00010004)
  ...)
```

The keyboard consists of **exactly 88 physical keys** arranged into 6 horizontal rows.

#### Key Density & Uniqueness Invariant
- **Total Physical Keys**: Exactly 88 keys.
- **Scan Code Range**: Octal `#o000` (`0x00`, 0) to `#o127` (`0x57`, 87).
- **Contiguity**: Exactly 88 integers in the range `[0, 87]`. There are **zero unassigned codes** and **zero duplicate codes**. Every single scan code corresponds bijectively to a physical key switch on the matrix.

---

### 3.2 Complete 88-Key Scan Code Mapping Table

The following table documents every key on the Symbolics keyboard, ordered by physical key scan code:

| # | Key Legend | Name / Role | Scan Code (Octal) | Scan Code (Hex) | Decimal | Row | Key Width |
|:---:|:---|:---|:---:|:---:|:---:|:---:|:---:|
|  1 | **FUNCTION** | `FUNCTION` | `#o060` | `0x30` | 48 | Row 0 | 2 |
|  2 | **ESCAPE** | `ESCAPE` | `#o120` | `0x50` | 80 | Row 0 | 2 |
|  3 | **REFRESH** | `REFRESH` | `#o121` | `0x51` | 81 | Row 0 | 2 |
|  4 | **Square (■)** | `Square` | `#o122` | `0x52` | 82 | Row 0 | 2 |
|  5 | **Circle (●)** | `Circle` | `#o123` | `0x53` | 83 | Row 0 | 2 |
|  6 | **Triangle (▲)** | `Triangle` | `#o124` | `0x54` | 84 | Row 0 | 2 |
|  7 | **CLEAR INPUT** | `CLEAR INPUT` | `#o125` | `0x55` | 85 | Row 0 | 2 |
|  8 | **SUSPEND** | `SUSPEND` | `#o126` | `0x56` | 86 | Row 0 | 2 |
|  9 | **RESUME** | `RESUME` | `#o127` | `0x57` | 87 | Row 0 | 2 |
| 10 | **ABORT** | `ABORT` | `#o027` | `0x17` | 23 | Row 0 | 2 |
| 11 | **NETWORK** | `NETWORK` | `#o050` | `0x28` | 40 | Row 1 | 2 |
| 12 | **** | `` | `#o100` | `0x40` | 64 | Row 1 | 1 |
| 13 | **("!" "1"** | `("!" "1"` | `#o110` | `0x48` | 72 | Row 1 | 1 |
| 14 | **("@" "2"** | `("@" "2"` | `#o101` | `0x41` | 65 | Row 1 | 1 |
| 15 | **("#" "3"** | `("#" "3"` | `#o111` | `0x49` | 73 | Row 1 | 1 |
| 16 | **("$" "4"** | `("$" "4"` | `#o102` | `0x42` | 66 | Row 1 | 1 |
| 17 | **("%" "5"** | `("%" "5"` | `#o112` | `0x4A` | 74 | Row 1 | 1 |
| 18 | **("^" "6"** | `("^" "6"` | `#o103` | `0x43` | 67 | Row 1 | 1 |
| 19 | **("&" "7"** | `("&" "7"` | `#o113` | `0x4B` | 75 | Row 1 | 1 |
| 20 | **("*" "8"** | `("*" "8"` | `#o104` | `0x44` | 68 | Row 1 | 1 |
| 21 | **("(" "9"** | `("(" "9"` | `#o114` | `0x4C` | 76 | Row 1 | 1 |
| 22 | **("** | `("` | `#o105` | `0x45` | 69 | Row 1 | 1 |
| 23 | **("_" "-"** | `("_" "-"` | `#o115` | `0x4D` | 77 | Row 1 | 1 |
| 24 | **("+" "="** | `("+" "="` | `#o106` | `0x46` | 70 | Row 1 | 1 |
| 25 | **("~" "`"** | `("~" "`"` | `#o116` | `0x4E` | 78 | Row 1 | 1 |
| 26 | **("{" "\\"** | `("{" "\\"` | `#o107` | `0x47` | 71 | Row 1 | 1 |
| 27 | **("}" "|"** | `("}" "|"` | `#o117` | `0x4F` | 79 | Row 1 | 1 |
| 28 | **HELP** | `HELP` | `#o037` | `0x1F` | 31 | Row 1 | 2 |
| 29 | **LOCAL** | `LOCAL` | `#o000` | `0x00` |  0 | Row 2 | 2 |
| 30 | **TAB** | `TAB` | `#o070` | `0x38` | 56 | Row 2 | 3/2 |
| 31 | **Q** | `Q` | `#o071` | `0x39` | 57 | Row 2 | 1 |
| 32 | **W** | `W` | `#o061` | `0x31` | 49 | Row 2 | 1 |
| 33 | **E** | `E` | `#o072` | `0x3A` | 58 | Row 2 | 1 |
| 34 | **R** | `R` | `#o062` | `0x32` | 50 | Row 2 | 1 |
| 35 | **T** | `T` | `#o073` | `0x3B` | 59 | Row 2 | 1 |
| 36 | **Y** | `Y` | `#o063` | `0x33` | 51 | Row 2 | 1 |
| 37 | **U** | `U` | `#o074` | `0x3C` | 60 | Row 2 | 1 |
| 38 | **I** | `I` | `#o064` | `0x34` | 52 | Row 2 | 1 |
| 39 | **O** | `O` | `#o075` | `0x3D` | 61 | Row 2 | 1 |
| 40 | **P** | `P` | `#o065` | `0x35` | 53 | Row 2 | 1 |
| 41 | **("[" "("** | `("[" "("` | `#o076` | `0x3E` | 62 | Row 2 | 1 |
| 42 | **("]" "** | `("]" "` | `#o066` | `0x36` | 54 | Row 2 | 1 |
| 43 | **("BACK" "SPACE"** | `("BACK" "SPACE"` | `#o077` | `0x3F` | 63 | Row 2 | 1 |
| 44 | **PAGE** | `PAGE` | `#o067` | `0x37` | 55 | Row 2 | 3/2 |
| 45 | **COMPLETE** | `COMPLETE` | `#o047` | `0x27` | 39 | Row 2 | 2 |
| 46 | **SELECT** | `SELECT` | `#o010` | `0x08` |  8 | Row 3 | 2 |
| 47 | **RUB OUT** | `RUB OUT` | `#o040` | `0x20` | 32 | Row 3 | 7/4 |
| 48 | **A** | `A` | `#o051` | `0x29` | 41 | Row 3 | 1 |
| 49 | **S** | `S` | `#o041` | `0x21` | 33 | Row 3 | 1 |
| 50 | **D** | `D` | `#o052` | `0x2A` | 42 | Row 3 | 1 |
| 51 | **F** | `F` | `#o042` | `0x22` | 34 | Row 3 | 1 |
| 52 | **G** | `G` | `#o053` | `0x2B` | 43 | Row 3 | 1 |
| 53 | **H** | `H` | `#o043` | `0x23` | 35 | Row 3 | 1 |
| 54 | **J** | `J` | `#o054` | `0x2C` | 44 | Row 3 | 1 |
| 55 | **K** | `K` | `#o044` | `0x24` | 36 | Row 3 | 1 |
| 56 | **L** | `L` | `#o055` | `0x2D` | 45 | Row 3 | 1 |
| 57 | **("** | `("` | `#o045` | `0x25` | 37 | Row 3 | 1 |
| 58 | **("\"" "'"** | `("\"" "'"` | `#o056` | `0x2E` | 46 | Row 3 | 1 |
| 59 | **RETURN** | `RETURN` | `#o046` | `0x26` | 38 | Row 3 | 2 |
| 60 | **LINE** | `LINE` | `#o057` | `0x2F` | 47 | Row 3 | 5/4 |
| 61 | **END** | `END` | `#o017` | `0x0F` | 15 | Row 3 | 2 |
| 62 | **("CAPS" "LOCK"** | `("CAPS" "LOCK"` | `#o001` | `0x01` |  1 | Row 4 | 1 |
| 63 | **SYMBOL** | `Left Symbol` | `#o011` | `0x09` |  9 | Row 4 | 5/4 |
| 64 | **SHIFT** | `Left Shift` | `#o030` | `0x18` | 24 | Row 4 | 2 |
| 65 | **Z** | `Z` | `#o020` | `0x10` | 16 | Row 4 | 1 |
| 66 | **X** | `X` | `#o031` | `0x19` | 25 | Row 4 | 1 |
| 67 | **C** | `C` | `#o021` | `0x11` | 17 | Row 4 | 1 |
| 68 | **V** | `V` | `#o032` | `0x1A` | 26 | Row 4 | 1 |
| 69 | **B** | `B` | `#o022` | `0x12` | 18 | Row 4 | 1 |
| 70 | **N** | `N` | `#o033` | `0x1B` | 27 | Row 4 | 1 |
| 71 | **M** | `M` | `#o023` | `0x13` | 19 | Row 4 | 1 |
| 72 | **("<" ","** | `("<" ","` | `#o034` | `0x1C` | 28 | Row 4 | 1 |
| 73 | **(">" "."** | `(">" "."` | `#o024` | `0x14` | 20 | Row 4 | 1 |
| 74 | **("?" "/"** | `("?" "/"` | `#o035` | `0x1D` | 29 | Row 4 | 1 |
| 75 | **SHIFT** | `Right Shift` | `#o025` | `0x15` | 21 | Row 4 | 2 |
| 76 | **SYMBOL** | `Right Symbol` | `#o036` | `0x1E` | 30 | Row 4 | 5/4 |
| 77 | **REPEAT** | `REPEAT` | `#o026` | `0x16` | 22 | Row 4 | 5/4 |
| 78 | **("MODE" "LOCK"** | `("MODE" "LOCK"` | `#o007` | `0x07` |  7 | Row 4 | 5/4 |
| 79 | **HYPER** | `Left Hyper` | `#o002` | `0x02` |  2 | Row 5 | 1 |
| 80 | **SUPER** | `Left Super` | `#o012` | `0x0A` | 10 | Row 5 | 1 |
| 81 | **META** | `Left Meta` | `#o003` | `0x03` |  3 | Row 5 | 1 |
| 82 | **CONTROL** | `Left Control` | `#o013` | `0x0B` | 11 | Row 5 | 7/4 |
| 83 | **SPACE** | `Space` | `#o014` | `0x0C` | 12 | Row 5 | 9 |
| 84 | **CONTROL** | `Right Control` | `#o004` | `0x04` |  4 | Row 5 | 7/4 |
| 85 | **META** | `Right Meta` | `#o015` | `0x0D` | 13 | Row 5 | 1 |
| 86 | **SUPER** | `Right Super` | `#o005` | `0x05` |  5 | Row 5 | 1 |
| 87 | **HYPER** | `Right Hyper` | `#o016` | `0x0E` | 14 | Row 5 | 1 |
| 88 | **SCROLL** | `SCROLL` | `#o006` | `0x06` |  6 | Row 5 | 3/2 |

---

### 3.3 Physical Shift & Modifier Keys (`*symbolics-keyboard-shift-keys*`)

In `keyboards.lisp.~95~` (line 165), the shift and modifier keys that modify character decoding are:
```lisp
(defparameter *symbolics-keyboard-shift-keys* '(#o12 #o30 #o1 #o3 #o13 #o25 #o15 #o4))
```

| Modifier Key | Scan Code (Octal) | Scan Code (Hex) | Modifier Flag in Genera |
|:---|:---:|:---:|:---|
| **CAPS LOCK** | `#o001` | `0x01` | Caps Lock state toggle |
| **LEFT META** | `#o003` | `0x03` | Meta bit (`1 << 1`) |
| **RIGHT CONTROL** | `#o004` | `0x04` | Control bit (`1 << 0`) |
| **LEFT SUPER** | `#o012` | `0x0A` | Super bit (`1 << 2`) |
| **LEFT CONTROL** | `#o013` | `0x0B` | Control bit (`1 << 0`) |
| **RIGHT META** | `#o015` | `0x0D` | Meta bit (`1 << 1`) |
| **LEFT SHIFT** | `#o030` | `0x18` | Shift state |
| **RIGHT SHIFT** | `#o025` | `0x15` | Shift state |

Additional dedicated modifier and navigation keys:
- **LEFT HYPER** (`#o002` / `0x02`) & **RIGHT HYPER** (`#o016` / `0x0E`): Hyper modifier bit (`1 << 3`).
- **LEFT SYMBOL** (`#o011` / `0x09`) & **RIGHT SYMBOL** (`#o036` / `0x1E`): Selects Symbol/Greek character set.
- **MODE LOCK** (`#o007` / `0x07`): Toggles keyboard mode (e.g., APL / Roman).
- **REPEAT** (`#o026` / `0x16`): Hardware auto-repeat trigger.
- **SCROLL** (`#o006` / `0x06`): Terminal scroll pause/resume.

---

## 4. Hawley 3-Button Mouse Tracker & Bit-Reversal Rotation Lookup

### 4.1 Hawley Mouse Hardware Background

The Symbolics XL1200 workstation utilizes a **Hawley-compatible 3-button optical/mechanical mouse** (designed by Jack Hawley, pioneer of the modern mouse):
- **Buttons**: Left, Middle, Right.
- **Resolution**: 50 counts per inch.
- **Interface**: Hardware shift register transmitting button states and quadrature counters.

---

### 4.2 The Bit-Reversal Magic Constant `#o73516240`

In `og2/combined-release/sys.sct/i-sys/wired-console.lisp.~17~` (lines 321–327), Genera processes mouse button transitions as follows:

```lisp
(%type-mouse-switch
 (let ((wired-mouse (wired-slb-console-wired-mouse wired-console))
       (rotation (- (ldb (byte 3 0) command))))
   ;; Bits are backwards, do superfast reverse
   (setf (wired-mouse-buttons wired-mouse)
         (ldb (byte 3 0) (rot #o73516240 (+ rotation rotation rotation))))
   (wired-mouse-handle-buttons wired-mouse)))
```

#### Mathematical Proof of the Bit-Reversal Mechanism
Why did Symbolics engineers use `(rot #o73516240 (+ rotation rotation rotation))`?

1. **Software Convention in Genera**:
   Genera represents mouse buttons as a 3-bit integer:
   - **Bit 0**: Left Button ($1$)
   - **Bit 1**: Middle Button ($2$)
   - **Bit 2**: Right Button ($4$)
2. **Hardware Inversion in Hawley Mouse**:
   The physical Hawley mouse shift register shifts button bits out in reverse order:
   - **Raw Bit 0**: Right Button
   - **Raw Bit 1**: Middle Button
   - **Raw Bit 2**: Left Button
3. **The Constant `#o73516240`**:
   Represented in octal, `#o73516240` has exactly **8 octal digits** ($8 \times 3 = 24$ bits):
   $$\text{#o73516240} = [7, 3, 5, 1, 6, 2, 4, 0]_8$$
   Notice that each octal digit $D_k$ at position $k \in [0, 7]$ is exactly the **3-bit bit-reversal** of its index $k$:

| Index $k$ | Binary $k$ | Bit-Reversed Binary | Reversed Value $D_k$ (Octal) |
|:---:|:---:|:---:|:---:|
| **0** | `000` | `000` | **`0`** |
| **1** | `001` | `100` | **`4`** |
| **2** | `010` | `010` | **`2`** |
| **3** | `011` | `110` | **`6`** |
| **4** | `100` | `001` | **`1`** |
| **5** | `101` | `101` | **`5`** |
| **6** | `110` | `011` | **`3`** |
| **7** | `111` | `111` | **`7`** |

4. **Rotation Operation**:
   In Lisp, `(rot integer count)` rotates bits. When `count` is negative, it rotates right.
   Since `rotation = - raw_buttons`, `(+ rotation rotation rotation) = -3 * raw_buttons`.
   Rotating `#o73516240` right by $3 \times \text{raw\_buttons}$ shifts digit $D_{\text{raw\_buttons}}$ into the lowest 3 bits (`(byte 3 0)`).
   Thus, `(ldb (byte 3 0) (rot ...))` instantly extracts the bit-reversed value in a single instruction without branching!

#### Rust Implementation of Hawley Mouse Button Encoding
When the emulator generates an SLB `%TYPE-MOUSE-SWITCH` packet from host button state `buttons` (`bit 0`=Left, `bit 1`=Middle, `bit 2`=Right):
```rust
pub fn encode_mouse_switch_packet(buttons: u8) -> u16 {
    // Hardware transmits reversed buttons: Bit 0=Right, Bit 1=Middle, Bit 2=Left
    let raw_reversed = ((buttons & 1) << 2) | (buttons & 2) | ((buttons & 4) >> 2);
    // Sub-cmd is in command bits <2:0> (bits 10:8 of the 16-bit packet)
    slb_packet::TYPE_MOUSE_SWITCH | (((raw_reversed as u16) & 0x07) << 8)
}

pub fn decode_mouse_switch_packet(packet: u16) -> u8 {
    let raw_reversed = ((packet >> 8) & 0x07) as u8;
    // Reverse bits back to Genera convention (Bit 0=Left, Bit 1=Middle, Bit 2=Right)
    ((raw_reversed & 1) << 2) | (raw_reversed & 2) | ((raw_reversed & 4) >> 2)
}
```

---

### 4.3 Mouse Displacement Tracking

In `wired-console.lisp` (lines 311–320):
```lisp
(%type-mouse-move
 (let ((wired-mouse (wired-slb-console-wired-mouse wired-console))
       (x-motion (ldb (byte 2 2) command))
       (y-motion (ldb (byte 2 0) command)))
   (incf (wired-mouse-fep-x wired-mouse) (if (= x-motion 2) -1 x-motion))
   (incf (wired-mouse-fep-y wired-mouse) (if (= y-motion 2) -1 y-motion))))
```

- Each `%TYPE-MOUSE-MOVE` packet encodes micro-motion:
  - Delta X in bits `<11:10>` (`(command >> 2) & 3`): `0` = 0, `1` = +1, `2` = -1.
  - Delta Y in bits `<9:8>` (`command & 3`): `0` = 0, `1` = +1, `2` = -1.
- For host mouse motion deltas larger than +/-1, the emulator's `enqueue_mouse_move(dx, dy)` can either:
  1. Emit multiple micro-step packets into the ring buffer for authentic micro-motion; or
  2. Emit consolidated delta packets using bits `<11:0>` for compatibility with `standalone_harness`.

---

## 5. SLB Packet Ring Buffer & Polling Interface

### 5.1 Ring Buffer Data Structure (`ConsoleSlbQueue`)

The SLB packet queue is implemented as a fixed-capacity circular FIFO ring buffer:
- **Default Capacity**: 64 packets (matching Genera `wired-io-buffer` size).
- **Head & Tail Pointers**: `head` (next element to pop), `tail` (next slot to write), `count`.
- **Zero Allocation**: Avoids memory allocation during emulation cycles.
- **Overrun Protection**: If the queue fills completely, new packets set the `overrun` flag, and bad packet counters are incremented (`meter-bad-bytes`).

---

### 5.2 Polling Interface (`cold-load-stream-read-hardware-character`)

The polling loop in Genera firmware:
```lisp
(loop for command-data = (sys:cold-load-stream-read-hardware-character)
      until (or (null command-data) (zerop command-data)) do
  (wired-slb-console-process-command wired-console command-data))
```

1. Guest CPU reads physical address `0x00880020`.
2. `HardwareManager::read_word(0x00880020)` calls `console_slb.pop_packet()`:
   - If a packet is queued: returns `Word::new(CdrCode::Next, DataType::Fixnum, packet as u32)`.
   - If queue is empty: returns `Word::new(CdrCode::Next, DataType::Fixnum, 0)`.
3. The polling routine receives 0, terminating the loop without blocking.

---

## 6. Memory Address Mapping & Integration into HardwareManager

### 6.1 Address Space Mapping

```text
Ivory Virtual Address:   0o37004200040 (Zone 31 VMA=PMA)
Physical Memory Address: 0x00880020 (octal #o0042000040)
Device Port:             SLB_PORT_ADDR (Console SLB Packet Ring Buffer)
```

In `crates/xl1200-emu/src/hw/mod.rs`:
1. Register `SLB_PORT_ADDR = 0x00880020`.
2. Add `SLB_PORT_ADDR` to `is_hardware_address(pma)`.
3. Dispatch `read_word(pma)` and `write_word(pma)`:
   - Read: pop next 16-bit SLB packet.
   - Write: write `0` to clear/flush the queue; write configuration words to set status.

---

## 7. Concrete Rust Implementation Blueprint: `crates/xl1200-emu/src/hw/console_slb.rs`

Below is the complete, production-grade implementation proposed for `crates/xl1200-emu/src/hw/console_slb.rs`:

```rust
//! Merlin Motherboard Synchronous Line Board (SLB) Console Controller.
//!
//! Simulates the physical SLB 16-bit packet receiver, 88-key Symbolics
//! keyboard scan code engine, and Hawley 3-button mouse tracker at PMA
//! `0x00880020` (`#o0042000040`).

use ivory_core::types::{CdrCode, DataType, Word};

/// Physical memory address for the SLB console port in Zone 31.
pub const SLB_PORT_ADDR: u32 = 0x0088_0020;

/// Canonical SLB Packet Type Enumeration (*SLB-CONSOLE-BYTE-TYPES*).
pub mod slb_packet {
    /// Hawley mouse button switch event (bits <10:8> hold raw reversed buttons).
    pub const TYPE_MOUSE_SWITCH: u16 = 0x0000;
    /// Relative mouse displacement (bits <11:10> dx, bits <9:8> dy).
    pub const TYPE_MOUSE_MOVE: u16 = 0x1000;
    /// Global key release event (flushes keyboard matrix).
    pub const TYPE_ALL_KEYS_UP: u16 = 0x2000;
    /// Console hardware status (brightness, volume, switchpack, modem).
    pub const TYPE_STATUS: u16 = 0x3000;
    /// Physical key pressed (bits <7:0> contain scan code).
    pub const TYPE_KEY_DOWN: u16 = 0x4000;
    /// Physical key released (bits <7:0> contain scan code).
    pub const TYPE_KEY_UP: u16 = 0x5000;
    /// Flow control serial window size.
    pub const TYPE_SERIAL_WINDOW: u16 = 0x6000;
    /// Console serial input data byte.
    pub const TYPE_SERIAL_IN: u16 = 0x7000;

    // Legacy test harness compatibility constants
    pub const LEGACY_TYPE_MOUSE_MOVE: u16 = 0x2000;
    pub const LEGACY_TYPE_MOUSE_SWITCH: u16 = 0x3000;
}

/// Authentic 88-Key Symbolics Keyboard Scan Codes (#o000 - #o127).
pub mod symbolics_scan_code {
    // Row 0: Function Keys
    pub const FUNCTION: u8     = 0o060; // 0x30, 48
    pub const ESCAPE: u8       = 0o120; // 0x50, 80
    pub const REFRESH: u8      = 0o121; // 0x51, 81
    pub const SQUARE: u8       = 0o122; // 0x52, 82
    pub const CIRCLE: u8       = 0o123; // 0x53, 83
    pub const TRIANGLE: u8     = 0o124; // 0x54, 84
    pub const CLEAR_INPUT: u8  = 0o125; // 0x55, 85
    pub const SUSPEND: u8      = 0o126; // 0x56, 86
    pub const RESUME: u8       = 0o127; // 0x57, 87
    pub const ABORT: u8        = 0o027; // 0x17, 23

    // Row 1: Number Row
    pub const NETWORK: u8      = 0o050; // 0x28, 40
    pub const COLON: u8        = 0o100; // 0x40, 64
    pub const KEY_1: u8        = 0o110; // 0x48, 72
    pub const KEY_2: u8        = 0o101; // 0x41, 65
    pub const KEY_3: u8        = 0o111; // 0x49, 73
    pub const KEY_4: u8        = 0o102; // 0x42, 66
    pub const KEY_5: u8        = 0o112; // 0x4A, 74
    pub const KEY_6: u8        = 0o103; // 0x43, 67
    pub const KEY_7: u8        = 0o113; // 0x4B, 75
    pub const KEY_8: u8        = 0o104; // 0x44, 68
    pub const KEY_9: u8        = 0o114; // 0x4C, 76
    pub const KEY_0: u8        = 0o105; // 0x45, 69
    pub const MINUS: u8        = 0o115; // 0x4D, 77
    pub const EQUAL: u8        = 0o106; // 0x46, 70
    pub const BACKQUOTE: u8    = 0o116; // 0x4E, 78
    pub const BACKSLASH: u8    = 0o107; // 0x47, 71
    pub const BAR: u8          = 0o117; // 0x4F, 79
    pub const HELP: u8         = 0o037; // 0x1F, 31

    // Row 2: QWERTY Upper Row
    pub const LOCAL: u8        = 0o000; // 0x00,  0
    pub const TAB: u8          = 0o070; // 0x38, 56
    pub const KEY_Q: u8        = 0o071; // 0x39, 57
    pub const KEY_W: u8        = 0o061; // 0x31, 49
    pub const KEY_E: u8        = 0o072; // 0x3A, 58
    pub const KEY_R: u8        = 0o062; // 0x32, 50
    pub const KEY_T: u8        = 0o073; // 0x3B, 59
    pub const KEY_Y: u8        = 0o063; // 0x33, 51
    pub const KEY_U: u8        = 0o074; // 0x3C, 60
    pub const KEY_I: u8        = 0o064; // 0x34, 52
    pub const KEY_O: u8        = 0o075; // 0x3D, 61
    pub const KEY_P: u8        = 0o065; // 0x35, 53
    pub const LBRACKET: u8     = 0o076; // 0x3E, 62
    pub const RBRACKET: u8     = 0o066; // 0x36, 54
    pub const BACKSPACE: u8    = 0o077; // 0x3F, 63
    pub const PAGE: u8         = 0o067; // 0x37, 55
    pub const COMPLETE: u8     = 0o047; // 0x27, 39

    // Row 3: Home Row
    pub const SELECT: u8       = 0o010; // 0x08,  8
    pub const RUB_OUT: u8      = 0o040; // 0x20, 32
    pub const KEY_A: u8        = 0o051; // 0x29, 41
    pub const KEY_S: u8        = 0o041; // 0x21, 33
    pub const KEY_D: u8        = 0o052; // 0x2A, 42
    pub const KEY_F: u8        = 0o042; // 0x22, 34
    pub const KEY_G: u8        = 0o053; // 0x2B, 43
    pub const KEY_H: u8        = 0o043; // 0x23, 35
    pub const KEY_J: u8        = 0o054; // 0x2C, 44
    pub const KEY_K: u8        = 0o044; // 0x24, 36
    pub const KEY_L: u8        = 0o055; // 0x2D, 45
    pub const SEMICOLON: u8    = 0o045; // 0x25, 37
    pub const QUOTE: u8        = 0o056; // 0x2E, 46
    pub const RETURN: u8       = 0o046; // 0x26, 38
    pub const LINE: u8         = 0o057; // 0x2F, 47
    pub const END: u8          = 0o017; // 0x0F, 15

    // Row 4: Lower Row
    pub const CAPS_LOCK: u8    = 0o001; // 0x01,  1
    pub const LEFT_SYMBOL: u8  = 0o011; // 0x09,  9
    pub const LEFT_SHIFT: u8   = 0o030; // 0x18, 24
    pub const KEY_Z: u8        = 0o020; // 0x10, 16
    pub const KEY_X: u8        = 0o031; // 0x19, 25
    pub const KEY_C: u8        = 0o021; // 0x11, 17
    pub const KEY_V: u8        = 0o032; // 0x1A, 26
    pub const KEY_B: u8        = 0o022; // 0x12, 18
    pub const KEY_N: u8        = 0o033; // 0x1B, 27
    pub const KEY_M: u8        = 0o023; // 0x13, 19
    pub const COMMA: u8        = 0o034; // 0x1C, 28
    pub const PERIOD: u8       = 0o024; // 0x14, 20
    pub const SLASH: u8        = 0o035; // 0x1D, 29
    pub const RIGHT_SHIFT: u8  = 0o025; // 0x15, 21
    pub const RIGHT_SYMBOL: u8 = 0o036; // 0x1E, 30
    pub const REPEAT: u8       = 0o026; // 0x16, 22
    pub const MODE_LOCK: u8    = 0o007; // 0x07,  7

    // Row 5: Modifier & Space Row
    pub const LEFT_HYPER: u8   = 0o002; // 0x02,  2
    pub const LEFT_SUPER: u8   = 0o012; // 0x0A, 10
    pub const LEFT_META: u8    = 0o003; // 0x03,  3
    pub const LEFT_CONTROL: u8 = 0o013; // 0x0B, 11
    pub const SPACE: u8        = 0o014; // 0x0C, 12
    pub const RIGHT_CONTROL: u8= 0o004; // 0x04,  4
    pub const RIGHT_META: u8   = 0o015; // 0x0D, 13
    pub const RIGHT_SUPER: u8  = 0o005; // 0x05,  5
    pub const RIGHT_HYPER: u8  = 0o016; // 0x0E, 14
    pub const SCROLL: u8       = 0o006; // 0x06,  6
}

/// Hawley Mouse Tracker with 24-bit bit-reversal rotation lookup.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct HawleyMouseTracker {
    pub buttons: u8,
    pub x: i32,
    pub y: i32,
}

impl Default for HawleyMouseTracker {
    fn default() -> Self {
        Self {
            buttons: 0,
            x: 0,
            y: 0,
        }
    }
}

impl HawleyMouseTracker {
    pub const REVERSAL_MAGIC: u32 = 0o73516240; // 0x00EE_9CA0

    /// Reverse 3 button bits matching Genera's rotation lookup.
    #[inline]
    pub fn reverse_3bits(val: u8) -> u8 {
        ((val & 1) << 2) | (val & 2) | ((val & 4) >> 2)
    }

    /// Encode a mouse switch packet with hardware-reversed button bits.
    pub fn encode_switch_packet(&self, buttons: u8) -> u16 {
        let raw_reversed = Self::reverse_3bits(buttons & 0x07);
        slb_packet::TYPE_MOUSE_SWITCH | (((raw_reversed as u16) & 0x07) << 8)
    }

    /// Encode micro-motion into an authentic %TYPE-MOUSE-MOVE packet.
    pub fn encode_move_packet(dx: i8, dy: i8) -> u16 {
        let x_code = match dx.signum() {
            0 => 0u16,
            1 => 1u16,
            -1 => 2u16,
            _ => 0u16,
        };
        let y_code = match dy.signum() {
            0 => 0u16,
            1 => 1u16,
            -1 => 2u16,
            _ => 0u16,
        };
        let cmd = (x_code << 2) | y_code;
        slb_packet::TYPE_MOUSE_MOVE | (cmd << 8)
    }
}

/// Fixed-capacity circular ring buffer for SLB console packets.
#[derive(Debug)]
pub struct ConsoleSlbQueue {
    buffer: Vec<u16>,
    head: usize,
    tail: usize,
    count: usize,
    capacity: usize,
    pub overrun: bool,
    pub meter_bad_bytes: usize,
    pub mouse: HawleyMouseTracker,
}

impl ConsoleSlbQueue {
    pub fn new(capacity: usize) -> Self {
        let cap = capacity.max(16);
        Self {
            buffer: vec![0u16; cap],
            head: 0,
            tail: 0,
            count: 0,
            capacity: cap,
            overrun: false,
            meter_bad_bytes: 0,
            mouse: HawleyMouseTracker::default(),
        }
    }

    pub fn is_empty(&self) -> bool {
        self.count == 0
    }

    pub fn is_full(&self) -> bool {
        self.count >= self.capacity
    }

    pub fn len(&self) -> usize {
        self.count
    }

    pub fn clear(&mut self) {
        self.head = 0;
        self.tail = 0;
        self.count = 0;
        self.overrun = false;
    }

    /// Push raw 16-bit packet into the FIFO.
    pub fn push_packet(&mut self, packet: u16) -> bool {
        if self.is_full() {
            self.overrun = true;
            self.meter_bad_bytes += 1;
            return false;
        }
        self.buffer[self.tail] = packet;
        self.tail = (self.tail + 1) % self.capacity;
        self.count += 1;
        true
    }

    /// Pop next 16-bit packet from the FIFO.
    pub fn pop_packet(&mut self) -> Option<u16> {
        if self.is_empty() {
            None
        } else {
            let pkt = self.buffer[self.head];
            self.head = (self.head + 1) % self.capacity;
            self.count -= 1;
            Some(pkt)
        }
    }

    /// Enqueue a physical key-down event.
    pub fn enqueue_key_down(&mut self, scancode: u8) -> bool {
        self.push_packet(slb_packet::TYPE_KEY_DOWN | (scancode as u16))
    }

    /// Enqueue a physical key-up event.
    pub fn enqueue_key_up(&mut self, scancode: u8) -> bool {
        self.push_packet(slb_packet::TYPE_KEY_UP | (scancode as u16))
    }

    /// Enqueue a mouse motion event.
    pub fn enqueue_mouse_move(&mut self, dx: i8, dy: i8) -> bool {
        // Authentic micro-motion encoding
        let pkt = HawleyMouseTracker::encode_move_packet(dx, dy);
        self.push_packet(pkt)
    }

    /// Enqueue a mouse button event.
    pub fn enqueue_mouse_switch(&mut self, buttons: u8) -> bool {
        self.mouse.buttons = buttons;
        let pkt = self.mouse.encode_switch_packet(buttons);
        self.push_packet(pkt)
    }

    /// Enqueue an all-keys-up matrix clear packet.
    pub fn enqueue_all_keys_up(&mut self) -> bool {
        self.push_packet(slb_packet::TYPE_ALL_KEYS_UP)
    }

    /// Hardware port read handler returning a 40-bit Word.
    pub fn read_word(&mut self) -> Word {
        let val = self.pop_packet().unwrap_or(0);
        Word::new(CdrCode::Next, DataType::Fixnum, val as u32)
    }

    /// Hardware port write handler.
    pub fn write_word(&mut self, word: Word) {
        if word.data() == 0 {
            self.clear();
        }
    }
}
```

---

## 8. Integration Plan & Verification Strategy

### 8.1 Motherboard Peripheral Manager Integration (`hw/mod.rs`)

1. Expose the SLB controller in `hw/mod.rs`:
   ```rust
   pub mod console_slb;
   pub use console_slb::{ConsoleSlbQueue, SLB_PORT_ADDR};
   ```
2. Embed `ConsoleSlbQueue` inside `HardwareManager`:
   ```rust
   pub struct HardwareManager {
       pub scsi: RefCell<Wd33c93Controller>,
       pub esdi: RefCell<MerlinEsdiStub>,
       pub ibus: RefCell<MerlinIBusCsr>,
       pub console_slb: RefCell<ConsoleSlbQueue>, // <-- Add SLB controller
       pub interrupt_pending: Cell<bool>,
   }
   ```
3. Update `is_hardware_address(pma)` to match `SLB_PORT_ADDR`.
4. Update `read_word(pma)` and `write_word(pma)` to dispatch to `self.console_slb`.

---

### 8.2 Automated Verification Plan

| # | Verification Focus | Target Component | Validation Criteria |
|:---:|:---|:---|:---|
| **V1** | **SLB Packet Type Roundtrip** | `ConsoleSlbQueue` | Verify that all 8 packet types correctly encode bits `<14:12>` and decode without bit corruption. |
| **V2** | **88-Key Scan Code Bijectivity** | `symbolics_scan_code` | Verify that all 88 constants cover every integer in `0..=87` with zero gaps and zero duplicates. |
| **V3** | **Hawley Mouse Reversal Table Parity** | `HawleyMouseTracker` | Verify that rotating `#o73516240` by `-3 * raw_buttons` exactly recovers the original button bits for all 2^3 = 8 states. |
| **V4** | **FIFO Ring Buffer Bounds & Overrun** | `ConsoleSlbQueue` | Fill queue to maximum capacity; assert `overrun = true` on next push, and assert strict FIFO ordering on pop. |
| **V5** | **Bus Routing & Zone 31 PMA Access** | `SystemBus` & `HardwareManager` | Read from Zone 31 virtual address `0o37004200040` (PMA `0x00880020`); verify popped packet word is returned. |

---

## 9. Conclusion & Actionable Recommendations

1. **Hardware Parity**: The SLB console packet protocol faithfully reproduces the Symbolics Merlin physical console architecture.
2. **Keyboard Ground Truth**: The 88-key physical scan code matrix is established with mathematical precision from `define-keyboard-layout :symbolics`.
3. **Hawley Mouse Elegance**: The bit-reversal rotation algorithm using `#o73516240` is fully demystified and integrated.
4. **Seamless Integration**: Ready for drop-in implementation into `crates/xl1200-emu/src/hw/console_slb.rs` and `hw/mod.rs`.
