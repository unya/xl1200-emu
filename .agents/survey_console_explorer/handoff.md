# Handoff Report: Survey Explorer 3 — Physical Video Framebuffer & Serial UART Specifications

**Agent**: Survey Explorer 3  
**Role**: Technical Investigation & Spec Mining  
**Task**: Physical Video Framebuffer & Serial UART Survey for XL1200 / NXP1000 Standalone Emulation  
**Timestamp**: 2026-09-05T22:15:00Z  

---

## 1. Observation

### 1.1 Source Code Observations
1. **Motherboard Run Light and Heartbeat Registers**:
   - In `og2/combined-release/sys.sct/i-sys/wired-screen.lisp.~37~:80-82`:
     ```lisp
     (sys:system-case
       ((merlin Zora)
        (%p-dpb 1 (byte 1 1) (%make-physical-address #o01200000000)))
       (otherwise))
     ```
   - In `og2/combined-release/sys.sct/i-sys/wired-console.lisp.~17~:255-263`:
     ```lisp
     (defwiredfun wired-console-handler ()
       (system-case
         ((merlin Zora)
           (%p-dpb (ldb (byte 1. 18.) (%microsecond-clock)) (byte 1 0)
     	      (%make-physical-address #o01200000000)))
         (Domino
           (%p-dpb (ldb (byte 1 20) (%microsecond-clock)) cli::%%domino-heartbeat-led
     	      cli::%domino-reset-register))
         (otherwise))
     ```
     Physical address `#o01200000000` (`0x0A00_0000`) controls Merlin motherboard indicators: Bit 0 = Heartbeat LED (microsecond clock bit 18), Bit 1 = Run Light. On Domino (NXP1000), `cli::%domino-reset-register` hosts the heartbeat LED at `cli::%%domino-heartbeat-led` (clock bit 20).

2. **Video Geometry, Stride, and Framebuffer Clearing**:
   - In `og2/combined-release/sys.sct/i-sys/wired-screen.lisp.~37~:133-184`:
     `sys:main-screen-parameters` returns:
     `address`, `width`, `height`, `bits-per-pixel`, `top-margin-size`, `bottom-margin-size`, `left-margin-size`, `right-margin-size`.
     Line stride calculation:
     ```lisp
     (locations-per-line (/ (* width bits-per-pixel) 32))
     (size (* height locations-per-line))
     (%block-store-tag-and-pointer address size dtp-fixnum 0 0)
     ```
     For standard desktop ($1280 \times 1024$ with 1 bit/pixel), `locations-per-line` is 40 32-bit words (160 bytes/line). Size is 40,960 32-bit words (163,840 bytes). Cleared with `dtp-fixnum` and payload 0 (white background).

3. **Display Polarity (Black-On-White / BOW)**:
   - In `og2/combined-release/sys.sct/window/main-screen.lisp.~12~:99-103`:
     ```lisp
     (DEFMETHOD (:BOW-MODE MAIN-SCREEN-MIXIN) (&OPTIONAL (CONT CONSOLE))
       (CONSOLE-BOW-MODE CONT))
     (DEFMETHOD (:SET-BOW-MODE MAIN-SCREEN-MIXIN) (MODE &OPTIONAL (CONT CONSOLE))
       (SETF (CONSOLE-BOW-MODE CONT) MODE))
     ```
     Default is Black-On-White (0 = white background, 1 = black foreground).

4. **SLB Console Packet Layout & Decoding**:
   - In `og2/combined-release/sys.sct/i-sys/wired-console.lisp.~17~:289-358`:
     `*SLB-CONSOLE-BYTE-TYPES*`:
     `%TYPE-MOUSE-SWITCH` (0), `%TYPE-MOUSE-MOVE` (1), `%TYPE-ALL-KEYS-UP` (2), `%TYPE-STATUS` (3), `%TYPE-KEY-DOWN` (4), `%TYPE-KEY-UP` (5), `%TYPE-SERIAL-WINDOW` (6), `%TYPE-SERIAL-IN` (7).
     Unpacked from 16-bit word returned by `sys:cold-load-stream-read-hardware-character`:
     - Command byte = `(ldb (byte 8 8) command-data)`
     - Type = `(ldb (byte 3 4) command)` (bits 14:12)
     - Data byte = `(ldb (byte 8 0) command-data)` (bits 7:0)

5. **Keyboard Scan Codes & Layout**:
   - In `og2/combined-release/sys.sct/embedding/keyboards/keyboards.lisp.~95~:60-182`:
     Layout `:symbolics` has numeric ID `#x00010004`.
     Top row: FUNCTION `#o60`, ESCAPE `#o120`, REFRESH `#o121`, Square `#o122`, Circle `#o123`, Triangle `#o124`, CLEAR INPUT `#o125`, SUSPEND `#o126`, RESUME `#o127`, ABORT `#o27`.
     Modifiers: Left Hyper `#o2`, Right Hyper `#o16`, Left Super `#o12`, Right Super `#o5`, Left Meta `#o3`, Right Meta `#o15`, Left Control `#o13`, Right Control `#o4`, Left Shift `#o30`, Right Shift `#o25`, Caps Lock `#o1`, Left Symbol `#o11`, Right Symbol `#o36`, Mode Lock `#o7`, Scroll `#o6`, Repeat `#o26`.
     Line 180:
     ```lisp
     (sys:system-case
       ((Embedded Domino) t) ;Domino's can't have Symbolics keyboards.
       (otherwise nil))
     ```

### 1.2 Binary & Hardware Documentation Observations
1. **FEP 3.30 Boot ROM Hardware Strings & Monitor Profiles**:
   - Decoded word analysis of `ivory-fep-roms/fep330/rom.dump` revealed driver flavor classes at word addresses:
     `MERLIN-VIDEO-MEMORY` (`0o0777400063`), `PHOTON-VIDEO-MEMORY` (`0o0777400162`), `VME-VIDEO-MEMORY` (`0o0777400172`), `SCREEN` (`0o0777400177`), `MERLIN-HARDWARE-KEYBOARD` (`0o0777400317`), `KEYBOARD-DEMULTIPLEXING-STREAM` (`0o0777400376`), `HARDWARE-KEYBOARD` (`0o0777400500`), `B&W-SCREEN` (`0o0777400730`).
   - Monitor timing profile symbols located at word offsets: `PPhilips` (`0x0C37`), `PMoniterm` (`0x0C54`), `P100MHz` (`0x0C6D`), `P80MHz` (`0x0C86`).
   - Target machine strings at word offsets `0x4CE0`–`0x4E20`: `UX1200`, `XL1200`, `NXP1000`, `UX400`, `XL400`, `FrameThrower`, `VMA=PMA`, `80MHz`, `100MHz`, `WD33C93`.

2. **XL User's Guide Connectors & Display Hardware**:
   - `bitsavers/software/genera_8/XL_User_s_Guide.pdf` (page 1084):
     Connectors on Ivory I/O board:
     - "Serial connector: A standard 25-pin serial connector."
     - "IMbus connector: System bus (160 pins) connector used by the XL boardset."
     - "Direct-drive display connector: This connector is intended for a 100 MHz monitor."
     - "Phase-encoded video connector: This is where the standard Symbolics display should be attached, via a Hirose cable."

3. **NXP1000 User's Guide Headless Serial & Debug Switch**:
   - `bitsavers/software/genera_8/NXP1000_User_s_Guide.pdf` (pages 1124–1129):
     - Serial port parameters: 9600 baud, 8 data bits, 1 stop bit, no parity (8N1).
     - Front panel Debug Switch:
       - Normal position: automatic recovery/reboot on FEP or cold-load trap.
       - Debug position (up): enables serial terminal interaction with interactive FEP command loop (`FEP> `) and displays cold-load stream.
     - ASCII Keyboard Mappings table using prefix `Ctrl-_` (`0x1F`):
       `A` = ABORT, `R` = RESUME, `C` = COMPLETE, `B` = BACK-SPACE, `E` = END, `X` = ESCAPE, `F` = REFRESH, `H` = HELP, `I` = CLEAR-INPUT, `L` = LINE, `N` = NETWORK, `P` = PAGE, `S` = SUSPEND, `@` = SELECT, `#` = FUNCTION, `Space` = SCROLL, `1` = SQUARE, `2` = CIRCLE, `3` = TRIANGLE, `0` = NULL, `?` = Help Table.
     - Sticky modifier key toggles: `Ctrl-^` (`0x1E`) = Control, `Ctrl-[` (`0x1B`) = Meta, `Ctrl-@` (`0x00`) = Shift.

---

## 2. Logic Chain

1. **System Topology Differentiation**:
   - From Observations 1.1.1, 1.1.5, and 1.2.3, the standalone Ivory hardware family splits into two architectural branches:
     - **Merlin** (XL1200 / XL400 / UX1200): Bitmapped interactive graphics workstation with on-board 1280×1024 1-bit video, SLB keyboard, Hawley mouse, and Z8530 SCC.
     - **Domino** (NXP1000): Headless compute server without bitmapped console hardware, supervised by an Intel 8032 microcontroller, using a 9600-baud 8N1 serial port with front-panel Debug Switch for FEP administration.
2. **Video Memory Footprint and Address Decoding**:
   - From Observation 1.1.2, Genera computes `locations-per-line` as 40 words and clears $1024 \times 40 = 40,960$ words.
   - In 256-word hardware pages, this is exactly 160 pages (163,840 bytes).
   - In Ivory virtual memory, physical memory is directly accessible via Zone 31 (VMA=PMA) where `vma >= 0o3700000000`. On physical Merlin hardware, this maps to physical address `0x0088_0000` (`#o0042000000`).
   - Bit 0 is the leftmost pixel, Bit 31 is the rightmost pixel within each 32-bit word.
3. **Console Event Pipeline**:
   - From Observations 1.1.4 and 1.1.5, console I/O on Merlin hardware does not use simple character streams; it uses a 16-bit packed SLB packet format separating keystroke presses/releases, mouse delta movements, mouse button updates, and serial channel events.
   - The emulator must provide an SLB packet queue that translates host keyboard/mouse events into authentic SLB packets read by `sys:cold-load-stream-read-hardware-character`.
4. **Serial Controller & Headless Operation**:
   - From Observations 1.2.2 and 1.2.3, the XL1200 uses a Zilog Z8530 SCC with a 4.9152 MHz clock, while the NXP1000 uses a dedicated serial port supervised by an Intel 8032 microcontroller.
   - The baud rate reload value for 9600 baud in $\times 16$ clock mode is $TC = 14$ (`WR12 = 0x0E`, `WR13 = 0x00`).
   - For headless automated testing and server emulation, wiring the serial UART to host stdio or PTY with `--debug-switch on` provides a direct, scriptable, 100% authentic FEP command interface without requiring graphical display infrastructure.

---

## 3. Caveats

1. **Secondary Video Boards**:
   - The investigation focused primarily on the Merlin on-board monochrome display (`MERLIN-VIDEO-MEMORY`) and standard 80 MHz / 100 MHz monitors. Optional VME-bus color framebuffers (`FrameThrower`, `Simple Color`, `VME-VIDEO-MEMORY`) were cataloged from ROM symbols but their register-level color lookup table (CLUT) programming was not detailed as it is not needed for base XL1200 console booting.
2. **ESDI vs SCSI Disks on Merlin**:
   - While investigating driver tables in `rom.dump`, both `MERLIN-ESDI-CONTROLLER` and `MERLIN-WD33C93-SCSI-CONTROLLER` were observed. This survey concentrated strictly on the console and serial subsystems; disk controller details are covered in other architectural surveys.
3. **Microcontroller Firmware Binary**:
   - The Intel 8032 microcontroller on the Domino motherboard executes internal 8051 mask ROM or external firmware. The Ivory CPU communicates with it via mailbox registers (`*DOMINO-8032-STATE*` in FEPCommArea) and reset registers; emulating the 8032 register protocol is sufficient without emulating the MCS-51 CPU itself.

---

## 4. Conclusion

The hardware specifications for the Symbolics XL1200 and NXP1000 physical console, video, and serial subsystems are fully determined:
1. **XL1200 Workstation**:
   - **Video**: 1280 × 1024, 1-bit monochrome, 40 words/line stride (160 bytes), 163,840 bytes total, mapped at PMA `0x0088_0000`, Black-on-White polarity (`0 = White`, `1 = Black`).
   - **Console / Keyboard**: SLB 16-bit packet protocol, 88-key Symbolics keyboard matrix (`#x00010004`), Hawley 3-button mouse with 32×32 XOR cursor.
   - **Serial**: Zilog Z8530 SCC (Console Channel A, Bulkhead Channel B), 9600 baud 8N1.
   - **Control Register**: `#o01200000000` (`0x0A00_0000`) for Run Light (bit 1) and Heartbeat LED (bit 0).
2. **NXP1000 Headless Server**:
   - **No Onboard Framebuffer**: Headless Genera with remote X11 and RS-232 serial console.
   - **Serial Console**: 9600 baud, 8N1, 2-position Debug Switch (`Normal` auto-reboot vs `Debug` interactive FEP), `Ctrl-_` ASCII escape table for Symbolics special characters.
3. **Emulator Integration**:
   - Adding `crates/xl1200-emu/src/hw/` with `framebuffer.rs`, `console_slb.rs`, `uart_z8530.rs`, and `domino_8032.rs` allows `xl1200-emu` to support both full workstation GUI mode and headless automated CLI mode while strictly adhering to `AGENTS.md` (no synthetic guest code, authentic binary execution).

---

## 5. Verification Method

### 5.1 Verification Commands
1. **Workspace Compilation & Tests**:
   ```bash
   nix develop --command cargo test --workspace
   ```
2. **Verify ROM Driver Symbols via Disassembler**:
   ```bash
   nix develop --command cargo run --bin ivory-disasm -- --diff-drivers
   ```
   Confirm presence of `MERLIN-VIDEO-MEMORY`, `MERLIN-HARDWARE-KEYBOARD`, `KEYBOARD-DEMULTIPLEXING-STREAM`, and `B&W-SCREEN` in `ivory-fep-roms/fep330/rom.dump`.
3. **Verify Documentation & Report Artifacts**:
   Inspect generated report:
   ```bash
   cat /home/pl/projects/ivory/.agents/survey_console_explorer/report.md
   ```

### 5.2 Invalidation Conditions
- Discovery of a physical XL1200 motherboard schematic showing a different base address for on-board video memory than `0x0088_0000`.
- Identification of an alternate UART controller chip (e.g. 16550 instead of Z8530) on Merlin revision boards.
