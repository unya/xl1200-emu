# NXP1000 (Domino / "Minima") Hardware Memory Map & Architecture

The **NXP1000** was commercialized by Symbolics from the unreleased **"Minima"** project — an embedded, headless, fault-tolerant realtime Lisp machine designed for mission-critical server environments. Internally designated the **Domino** platform, it replaces traditional workstation video hardware with an **Intel 8032 microcontroller**, dual **Intel 82596 Ethernet** ports, a **Dallas DS1286 RTC/Watchdog/NVRAM**, and a high-speed **32 KWord dedicated I/O SRAM buffer**.

Ground truth sources:
- [`genera-original/sys.sct/i-sys/io-register-definitions.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/i-sys/io-register-definitions.lisp)
- [`genera-original/sys.sct/i-sys/domino-scsi-hardware.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/i-sys/domino-scsi-hardware.lisp)
- [`genera-original/sys.sct/i-sys/8032-driver.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/i-sys/8032-driver.lisp)

---

## 1. Physical Memory Map

The Domino physical memory architecture maps peripheral controllers, microcontroller mailboxes, and dedicated I/O buffers across distinct physical address ranges:

```
Physical Address Range        Size       Description
--------------------------------------------------------------------------------
0x0000_0000 - 0x007F_FFFF     8 MW       Main Onboard RAM (Standard Config)
0x0900_0000 - 0x0900_003F    64 W        Dallas DS1286 RTC, Watchdog & 50B NVRAM
0x4100_0000 - 0x4100_6002    ~25 KW      Domino Control, Reset & Interrupt Space
  0x4100_0000                   1 W      Intel 8032 Microcontroller Mailbox Register
  0x4100_1000                   1 W      Flags & Debug Switch Register
  0x4100_2000                   1 W      Hardware Reset Register
  0x4100_3000                   1 W      No-Op / Bus Flush Register
  0x4100_4000                   1 W      ECO & Configuration Register
  0x4100_5000                   1 W      Control & Attention Register
  0x4100_6000                   1 W      Interrupt Status Register
  0x4100_6001                   1 W      Interrupt Enable Register (Mask)
  0x4100_6002                   1 W      Interrupt Poll Register
0x4400_0000                  --          Expansion Slot #0 Register Base
0x4800_0000                  --          Intel 82596 Ethernet Port #0
0x4880_0000                  --          Intel 82596 Ethernet Port #1
0x4A00_0000 - 0x4A00_7FFF    32 KW       Dedicated I/O Buffer SRAM
0x4C00_0000                  --          Expansion Slot #1 Register Base
0x07F8_0000 (0o777400000)    64 KW       Boot ROM (FEP EPROM)
```

---

## 2. Domino Control, Reset & Interrupt Registers (`#x41000000`..`#x41006002`)

### A. Intel 8032 Microcontroller Mailbox (`#x41000000`)
- **`%domino-mailbox-register`**: `#x41000000`.
- The onboard Intel 8032 microcontroller operates as a service processor responsible for:
  - System power supply status and temperature sensing.
  - Front-panel key switches and status LED displays.
  - Auxiliary serial diagnostic console.
  - Watchdog heartbeat supervision.
- Handshake protocol in [`8032-driver.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/i-sys/8032-driver.lisp):
  - Ivory writes command packets and reads status responses through the mailbox register with hardware attention strobes.

### B. Flags & Debug Switch Register (`#x41001000`)
- **`%domino-flags-register`**: `#x41001000`.
  - **Bit 0**: Ivory Attention (asserted when 8032 signals Ivory).
  - **Bit 1**: Serial Attention (asserted on serial console UART activity).
  - **Bit 2**: Debug Switch (physical hardware debugging dip-switch status).

### C. Reset Register (`#x41002000`)
- **`%domino-reset-register`**: `#x41002000`.
  - Independent software reset lines for Ethernet 0, Ethernet 1, Expansion Board 0, Expansion Board 1, processor cache enable, loopback testing, and diagnostic LEDs.

### D. No-Op / Pipeline Flush Register (`#x41003000`)
- **`%domino-noop-register`**: `#x41003000`.
  - Reading or writing this register flushes pending pipeline cycles, clears stale bus reflections, and resets internal mailbox latching.

### E. ECO & Configuration Register (`#x41004000`)
- **`%domino-eco/config-register`**: `#x41004000`.
  - Senses motherboard ECO revision.
  - Detects installation of the secondary 82596 Ethernet controller.
  - Reads 3-bit expansion board identifier codes (`%domino-expansion-board-none = #x7`).

### F. Control Register (`#x41005000`)
- **`%domino-control-register`**: `#x41005000`.
  - Holds 8032 in reset, triggers cache invalidation, and issues channel attention signals to Ethernet 0 and 1.

### G. Interrupt Registers (`#x41006000`..`#x41006002`)
- `%domino-interrupt-status-register`: `#x41006000` (Pending interrupt lines).
- `%domino-interrupt-enable-register`: `#x41006001` (Readable and writable interrupt mask).
- `%domino-interrupt-poll-register`: `#x41006002` (High-speed poll vector).

#### Interrupt Bitfields (`D0` through `D11`):
```
Bit   Source / Signal
--------------------------------------------------------------------------------
D0    Ivory Attention (from 8032 Microcontroller)
D1    System Interval Timer 0
D2    Expansion Board 1 Low Priority Interrupt
D3    Expansion Board 0 Low Priority Interrupt
D4    Ethernet Controller 0 (Intel 82596 CA / Interrupt)
D5    Ethernet Controller 1 (Intel 82596 CA / Interrupt)
D6    Expansion Board 1 High Priority Interrupt
D7    Expansion Board 0 High Priority Interrupt
D8    System Interval Timer 1
D9    NMI Switch (Front-Panel Abort Button)
D10   Serial NMI
D11   Watchdog Timer (DS1286 Expiration Warning)
```

---

## 3. Dedicated I/O Buffer SRAM (`#x4A000000`, 32 KWords)

To ensure deterministic realtime performance without bus contention against Ivory CPU memory cycles, the Domino platform features 32 KWords (`#x8000` words = 128 KiB) of dedicated dual-ported SRAM buffer at physical address `#x4A000000`:

```
Offset Range          Size       Buffer Partition
--------------------------------------------------------------------------------
+#x0000 - +#x1FFF     8 KW       Ethernet DMA Buffer (Rings for dual 82596 ports)
+#x2000 - +#x3FFF     8 KW       Reserved / Expansion Slot Buffer
+#x4000 - +#x5FFF     8 KW       SCSI DMA Buffer (WD33C93 disk/tape block staging)
+#x6000 - +#x7FFF     8 KW       FEP Boot & Diagnostic Scratchpad Buffer
```

Ground truth constants from `io-register-definitions.lisp`:
```lisp
(defconstant %domino-io-buffer-memory (%make-physical-address #x4A000000))
(defconstant %domino-io-buffer-memory-size #x8000)
(defconstant %domino-io-buffer-ethernet-offset #x0000)
(defconstant %domino-io-buffer-ethernet-size #x2000)
(defconstant %domino-io-buffer-scsi-offset #x4000)
(defconstant %domino-io-buffer-scsi-size #x2000)
(defconstant %domino-io-buffer-fep-offset #x6000)
(defconstant %domino-io-buffer-fep-size #x2000)
```

---

## 4. Dallas DS1286 RTC, Watchdog & NVRAM (`#x09000000`)

The Dallas Semiconductor DS1286 Real-Time Clock is mapped at physical address `#x09000000`:

1. **Timekeeping Registers (Offsets 0–7)**:
   - Hundredths of seconds, Seconds, Minutes, Hours (24-hour BCD format), Day of Week, Day of Month, Month, Year.
2. **Watchdog Timer Register (Offset 9)**:
   - Configurable watchdog timeout (hundredths of seconds to seconds).
   - Generates interrupt `D11` if not kicked by the Ivory scheduler before expiration; triggers complete system hardware reset on failure.
3. **50-Byte Non-Volatile Battery-Backed SRAM (Offsets 10–59)**:
   - Retains FEP boot parameters, default network IP/Chaos addresses, boot drive IDs, and machine identity.
   - **NVRAM Integrity Guard Pattern**: Checked during FEP cold boot using alternating magic bytes `#o125` (`0x55`) and `#o252` (`0xAA`). If corrupt, FEP re-initializes NVRAM to factory defaults.
