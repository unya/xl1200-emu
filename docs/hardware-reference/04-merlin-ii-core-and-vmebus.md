# Volume 4 — Merlin-II Motherboard Core, Timers, Interrupts & VMEbus Architecture

This volume specifies the **Merlin-II** system bus and motherboard core that hosts the **Symbolics Ivory Rev 4 / 4A** microprocessor in both the **Symbolics XL1200 / XL1201** standalone workstation and the **Symbolics UX1200S** Sun VMEbus coprocessor. Every physical memory address (PMA), bitfield, and interrupt mask in this document is derived from canonical Genera 8.3 hardware definitions (`genera-original/sys.sct/i-sys/io-register-definitions.lisp`, `i-clocks.lisp`, `interrupts.lisp`, `vme-defs.lisp`, `vme-bus.lisp`, `merlin-scsi-hardware.lisp`, `configuration.lisp`) and cross-verified against live-booted XL1200 FEP 3.30 (`IFEP promJ`) and Genera 8.3 execution in [`emu/include/ivory_hw.h`](../../emu/include/ivory_hw.h) and [`emu/src/merlin.c`](../../emu/src/merlin.c).

---

## 1. Merlin-II Internal Bus Hierarchy

The Merlin-II main board links the Ivory microprocessor, ECC main memory, C-Bus core logic, Merlin I/O Board(s), and the 6U VMEbus backplane through three internal buses:

```text
+-------------------------------------------------------------------------+
|                    Symbolics Ivory VLSI Processor                       |
|        (40-bit Tagged Data Path, 32-bit VMA, 28/32-bit PMA Bus)         |
+------------------------------------+------------------------------------+
                                     | I-Bus (40-bit tagged word bus)
          +--------------------------+--------------------------+
          |                          |                          |
+---------v----------+     +---------v----------+     +---------v---------+
|  Main ECC DRAM     |     |  C-Bus Core Logic  |     |  B-Bus / I/O Bus  |
|  0x00000000..      |     |  0x08000000 PIT    |     |  IO Board 0:      |
|  0x007FFFFF (8 MW) |     |  0x09000000 NVRAM  |     |   0x40000000 SRAM |
|  Wired Low Memory  |     |  0x0A000000 Core   |     |   0x44014000 MMIO |
|  Boot PROM / Comm  |     |   LEDs, Cache, ECO |     |   0x48000000 VRAM |
|  0x07FE0000..FFFF  |     |   %merlin-ii-int   |     |  IO Board 1:      |
+--------------------+     +--------------------+     |   0x50000000..    |
                                     |                +-------------------+
                                     v
                         +----------------------+
                         |  VIC068 VMEbus Bridge|
                         |  0x80000000 Master   |
                         |  0x88000000 VIC068   |
                         |  0x8FF80000 Slave    |
                         +----------------------+
```

- **I-Bus**: Full 40-bit tagged word bus connecting the Ivory CPU to on-board ECC DRAM, the wired Zone 31 Boot PROM / Boot Communication Area (`0x07FE0000..0x07FEFFFF`), and the C-Bus / B-Bus bridges.
- **C-Bus**: 32-bit motherboard control and timing bus hosting the Intel 82C54 Programmable Interval Timer (`0x08000000`), Mostek MK48T02 NVRAM & BCD TOD clock (`0x09000000`), and Merlin-II Core Registers (`0x0A000000..0x0A00000F`, including LEDs, C-Bus interval timer, audio, on-board memory cache control, B/C quad latches, ECO register, VME arbitration, and the 32-bit master interrupt controller).
- **B-Bus (Merlin I/O Bus)**: Connects up to two Merlin I/O Boards (`IO Board 0` at `0x40000000..0x4FFFFFFF`, `IO Board 1` at `0x50000000..0x5FFFFFFF`) carrying shared 64-KWord DMA SRAM, Signetics DUSCC serial/console + Intel 8237A DMAC, WD33C93A SCSI, DP8466 ESDI, Intel 82586 Ethernet, I/O Board ID ROM, and the 512-KWord monochrome console framebuffer.
- **VMEbus Bridge (VIC068)**: Connects the Merlin-II motherboard to the 6U VMEbus backplane (`0x80000000..0x8FF8000F`). In a standalone XL1200/XL1201, the VMEbus supports expansion cards; in a UX1200S, the VMEbus exposes dual Data/Tag slave windows into Ivory RAM to the host Sun workstation (see [Volume 6](./06-ux1200s-embedded-life-support.md)).

---

## 2. Proven XL1200 Merlin-II Physical Memory Map

All addresses are **40-bit word addresses** (physical memory addresses, PMAs). Virtual addresses in **Zone 31** (`VMA 0xF8000000..0xFFFFFFFF`, `#o37000000000..#o37777777777`) map directly via `PMA = VMA & 0x07FFFFFF` (27-bit unmapped window, 128 MegaWords). Physical addresses with bits `<31:27>` non-zero (motherboard C-Bus peripherals, I/O Boards, and VMEbus windows) are accessed via `DTP-PHYSICAL-ADDRESS` (`#o22`) or wired PHT entries.

| Physical Word Range (Hex) | Octal / Zone 31 Alias | Size | Subsystem & Access Behavior |
| :--- | :--- | :--- | :--- |
| `0x00000000..0x007FFFFF` | `VMA 0xF8000000..0xF87FFFFF` | 8 MW (40 MB) | **Contiguous Main ECC DRAM** (`IVORY_MERLIN_MAX_CONTIG_RAM_WORDS`). Standard XL1200 / Merlin-II main RAM boundary. |
| `0x00000100..0x00000132` | `VMA 0xF8000100` | 51 words | UX1200S `EmbCommArea` (when booted as an embedded coprocessor; normal RAM on XL1200). |
| `0x00040000..0x00040FFF` | `#o001000000`, `VMA 0xF8040000` | 4 KW | **Hardware Trap Vector Table** (`IVORY_TRAP_VECTOR_BASE`). |
| `0x00041000..0x000410FF` | `#o001010000`, `VMA 0xF8041000` | 256 words | **FEP Communication Area** (`IVORY_FEP_COMM_AREA_VMA`). |
| `0x00041100..0x000411FF` | `#o001010400`, `VMA 0xF8041100` | 256 words | **System Communication Area (`Syscom`)** (`IVORY_SYSCOM_AREA_VMA`). |
| `0x00041200` / `0x00041208` | `#o001011000` / `#o001011010` | 2 symbols | **Wired `NIL` (`0xF8041200`) and `T` (`0xF8041208`)** symbol cells. |
| `0x00800000..0x07FDFFFF` | — | Unmapped | Unpopulated DRAM expansion gap (`IVORY_ERR_BUS_FAULT` on XL1200 8 MW config unless expanded RAM is installed). |
| `0x07FE0000..0x07FE003F` | `#o777400000..#o777400077`, `VMA 0xFFFE0000` | 64 words | **Wired Boot Communication Area** (`IVORY_BOOT_COMM_AREA_WORDS`): `*BOOT-SPY-PC*` halt vectors and Main Board ID ROM shadow bytes. |
| `0x07FE0040..0x07FEFFFF` | `#o777400100..#o777577777`, `VMA 0xFFFE0040` | 64 KW − 64 W | **FEP Boot PROM Space** (`IVORY_BOOT_ROM_BASE_PMA`, CPU cold reset vector at `+0x40` = `#o777400100`, Even phase). |
| `0x07FF0000..0x07FFFFFF` | `#o777600000..#o777777777`, `VMA 0xFFFF0000` | 64 KW | Reserved I-Bus / Spy diagnostic address range. |
| `0x08000000..0x0800000F` | `#o01000000000` | 16 words | **Intel 82C54 Programmable Interval Timer** (`MERLIN_TIMER_BASE_PMA`). |
| `0x09000000..0x090007FF` | `#o01100000000` | 2,048 words | **Mostek MK48T02 2 KB NVRAM & BCD TOD Clock** (`MERLIN_NVRAM_BASE_PMA`, `<7:0>` valid). |
| `0x0A000000..0x0A00000F` | `#o01200000000` | 16 words | **Merlin-II C-Bus Core Registers** (LEDs, C-Bus timer, audio, cache control, B/C latches, ECO, VME, `%merlin-ii-interrupt`). |
| `0x40000000..0x4000FFFF` | `#o10000000000` | 64 KW (256 KiB) | **Merlin I/O Board 0 Shared DMA SRAM** (`MERLIN_IO_BOARD0_BASE_PMA`): Serial 8237A DMA (`0x40004200`), SCSI ring (`0x40005000`), Intel 82586 Ethernet structures (`SCP` at byte offset `0x01FFF4`). |
| `0x44014000..0x4402D001` | `#o10400240000`..`#o10400550001` | Sparse MMIO | **Merlin I/O Board 0 Device Registers** (ESDI cable status, Serial ctrl, SCSI ctrl, ID ROM + 82586 Ethernet ctrl, DUSCC, 8237A DMAC, WD33C93A SCSI & DMA regs, DP8466 ESDI, Video VPOS/CTRL, Am8158). |
| `0x48000000..0x4807FFFF` | `#o11000000000` | 512 KW (2 MiB) | **Merlin I/O Board 0 Monochrome Console VRAM** (`MERLIN_VRAM_BASE_PMA`, `1152x896` visible, 64-word stride). |
| `0x50000000..0x5FFFFFFF` | `#o12000000000` | 256 MW window | **Merlin I/O Board 1 Window** (`MERLIN_IO_BOARD1_BASE_PMA`). Raises `IVORY_ERR_BUS_FAULT` when unpopulated (used by `find-merlin-boards` during hardware probe). |
| `0x80000000..0x8000000F` | `#o20000000000` | 16 words | **VMEbus Master Control / Mapping Window** (`MERLIN_VME_CTL0_BASE_PMA`). |
| `0x88000000..0x880002FF` | `#o21000000000` | 768 words | **VIC068 VMEbus Interface Controller Registers** (`MERLIN_VIC068_BASE_PMA`). |
| `0x8FF80000..0x8FF8000F` | `#o21776000000` | 16 words | **VMEbus Slave Interface Window** (`MERLIN_VME_CTL1_BASE_PMA`). |

> **Unpopulated Board Probing:** During cold boot and Genera's `find-merlin-boards`, the system deliberately probes `0x50000000..0x5FFFFFFF` (I/O Board 1) and unmapped MMIO addresses while catching bus errors. Any unpopulated slot **must** signal `IVORY_ERR_BUS_FAULT` (Bus Error trap) rather than returning zero.

---

## 3. Wired Boot Communication Area (`0x07FE0000..0x07FE003F`)

The bottom 64 words of the Boot PROM window (`PMA 0x07FE0000..0x07FE003F`, Zone 31 `VMA 0xFFFE0000..0xFFFE003F`, `#o777400000..#o777400077`) are wired scratchpad / boot communication cells shared between the cold-boot loader, FEP firmware (`IFEP promJ`), and Genera:

| PMA | Zone 31 VMA | Octal | Purpose |
| :--- | :--- | :--- | :--- |
| `0x07FE0010` | `0xFFFE0010` | `#o777400020` | **`*BOOT-SPY-PC*` + 0 (Shutdown Halt Vector)**: `IVORY_BOOT_SPY_PC_PMA`. When FEP or Genera halts cleanly (e.g., `Halt Machine`), it jumps here. |
| `0x07FE0011` | `0xFFFE0011` | `#o777400021` | `*BOOT-SPY-PC*` + 1 |
| `0x07FE0012` | `0xFFFE0012` | `#o777400022` | **`*BOOT-SPY-PC*` + 2 (Fatal Halt Vector)**: Target for unrecoverable firmware/kernel halts. |
| `0x07FE0020..0x07FE0025` | `0xFFFE0020..0xFFFE0025` | `#o777400040..45` | **Main Board ID ROM Bytes `0..5`**: 4-byte little-endian board serial number (`[0..3]`, default `1200`) + 2-byte little-endian manufacturing days since `1982-01-01` (`[4..5]`, default `3650`). |
| `0x07FE0030..0x07FE0035` | `0xFFFE0030..0xFFFE0035` | `#o777400060..65` | **Main Board ID ROM Fallback Copy** (`bytes 0..5`), queried by some FEP diagnostic routines. |
| `0x07FE0040` | `0xFFFE0040` | `#o777400100` | **CPU Hardware Cold Reset Vector** (`IVORY_RESET_VECTOR_PMA`, `DTP-EVEN-PC`, `CR.TRAP-MODE = 3`). |

---

## 4. Intel 82C54 Programmable Interval Timer (`0x08000000..0x0800000F`)

The Merlin-II motherboard houses an **Intel 82C54** three-counter Programmable Interval Timer at `MERLIN_TIMER_BASE_PMA = 0x08000000` (register select on address bits `<1:0>`, byte payload in `<7:0>`):

| Offset | PMA | Register | Clock Input & Interrupt Routing |
| :--- | :--- | :--- | :--- |
| `+0` | `0x08000000` | **Counter 0** (16-bit) | Cascaded from `OUT1` (`CLK0 = OUT1`, typically Mode 0 one-shot/terminal count). Terminal count asserts **`timer1_2`** (LP interrupt bit `<1>` in `0x0A00000C`). |
| `+1` | `0x08000001` | **Counter 1** (16-bit) | Clocked at **1 MHz** (1 tick per microsecond, typically Mode 2 rate generator). Output `OUT1` drives `CLK0` to form a 32-bit microsecond-resolution interval timer (`timer1_2`). |
| `+2` | `0x08000002` | **Counter 2** (16-bit) | Clocked at **10 MHz** (10 ticks per microsecond). Terminal count / periodic wrap asserts **`timer0`** (HP interrupt bit `<0>` in `0x0A00000C`), driving Genera's preemptive scheduler and high-precision clock. |
| `+3` | `0x08000003` | **Control Word** (WO) | Standard Intel 82C54 control byte: `<7:6>` counter select (`0..2`, or `3` = Read-Back command), `<5:4>` RW mode (`0` = latch count, `1` = LSB only, `2` = MSB only, `3` = LSB then MSB), `<3:1>` operating mode (`0..5`), `<0>` BCD (`1`) vs. binary (`0`). |

- **16-bit Reload Value `0`**: Per Intel 82C54 rules, writing `0` reloads `65536` (`0x10000`) in binary mode or `10000` in BCD mode.
- **Read-Back (`SC = 3`)**: Supports latching count (`<5> = 0`) and/or status (`<4> = 0`: `<7>` OUT pin, `<6>` NULL COUNT, `<5:0>` mode/RW/BCD) across any combination of counters `<3:1>`.
- **Interrupt Clearing**: Timer IRQ latches in `0x0A00000C` bits `<1:0>` are cleared by writing the corresponding mask bits to `0x0A00000D` (Timer IRQ Clear).

---

## 5. Merlin-II C-Bus Core Registers (`0x0A000000..0x0A00000F`)

The 16-word C-Bus core register block at `0x0A000000` (`#o01200000000`) controls motherboard LEDs, C-Bus interval timing, audio, on-board cache control, B/C-bus transceivers, VME timeout / board ECO identification, VMEbus arbitration, and the 32-bit interrupt controller:

| Offset | PMA | Symbol / Function | R/W | Bit Layout & Semantics |
| :--- | :--- | :--- | :---: | :--- |
| `+0x0` | `0x0A000000` | `MERLIN_LEDS_PMA` | R/W | Front-panel status LEDs: bit `<0>` (`0x01`) = `U0` (~2 Hz FEP/Genera heartbeat), bit `<1>` (`0x02`) = `U1` (process active / run-light), bit `<2>` (`0x04`) = `RUN`. |
| `+0x1` | `0x0A000001` | C-Bus Interval Timer Count | R/W | C-Bus auxiliary interval timer counter (1 MHz down-counter when enabled). |
| `+0x2` | `0x0A000002` | C-Bus Interval Timer Control | R/W | C-Bus auxiliary timer control: bit `<0>` enables down-counting; underflow asserts `timer1_2` (bit `<1>` of `0x0A00000C`). |
| `+0x3` | `0x0A000003` | C-Bus Audio Register | R/W | C-Bus audio register (auxiliary speaker/tone control). |
| `+0x4` | `0x0A000004` | **`MERLIN_CACHE_CTRL_PMA`** | R/W | **On-Board Memory Cache Control Register** (see Section 5.1). Resets to `0x2` (cache enabled). |
| `+0x5` | `0x0A000005` | B-to-C Quad Latch | R/W | B-Bus to C-Bus 4-word transceiver latch. |
| `+0x6` | `0x0A000006` | C-to-B Quad Latch | R/W | C-Bus to B-Bus 4-word transceiver latch. |
| `+0x7` | `0x0A000007` | Quad Transceiver Status | R/W | B/C transceiver status / diagnostic scratch latch. |
| `+0x8` | `0x0A000008` | **`MERLIN_VME_TIMEOUT_PMA`** | R/W | **VME Timeout & Board ECO Register** (`board->vme_timeout`, default `MERLIN_ECO_DEFAULT = 0x0FF4FF11`; see Section 5.2). |
| `+0x9` | `0x0A000009` | VME Int Req Vector | R/W | VMEbus interrupt request vector (`<31>` is the host doorbell bit toggled by `+0xE`/`+0xF`). |
| `+0xA` | `0x0A00000A` | VME Ownership | R/W | VMEbus ownership / master grant register. |
| `+0xB` | `0x0A00000B` | B-Bus Lock | R/W | B-Bus interlock / semaphore register. |
| `+0xC` | `0x0A00000C` | **`MERLIN_IRQ_REG_PMA`** | R/W | **32-bit `%merlin-ii-interrupt` Control / Status Register** (write = enable mask, read = pending status; see Section 5.3). |
| `+0xD` | `0x0A00000D` | Timer IRQ Clear | WO | Clears latched timer interrupt bits `<1:0>` (`timer0` and `timer1_2`) in `0x0A00000C`. |
| `+0xE` | `0x0A00000E` | VME Doorbell Clear | WO | Clears VMEbus host doorbell (`vme_int_req_vec<31> = 0`). |
| `+0xF` | `0x0A00000F` | VME Doorbell Assert | WO | Asserts VMEbus host doorbell (`vme_int_req_vec<31> = 1`, waking a UX1200S Sun host). |

### 5.1 On-Board Memory Cache Control Register (`0x0A000004`)

Derived from `genera-original/sys.sct/i-sys/io-register-definitions.lisp` (`%merlin-ii-memory-cache-control`) and verified by FEP/Genera memory diagnostics:

| Bits | Field | Access | Meaning |
| :--- | :--- | :---: | :--- |
| `<1:0>` | `CACHE-MODE` | R/W | `0` = reserved, `1` = instruction-only, `2` = enabled (reset default), `3` = disabled. |
| `<2>` | `DIAGNOSTIC-MODE` | R/W | Enables cache tag diagnostic access. |
| `<3>` | `CLEAR-TAGS` | WO | Write `1` to invalidate all cache tags; self-clears to `0` on read-back. |
| `<31:4>` | Reserved | RO | Reads as `0`. |

### 5.2 Board ECO & VME Timeout Register (`0x0A000008`)

Genera's `configuration.lisp` (`find-merlin-boards` and `si:machine-model`) reads nibbles of `0x0A000008` to discover the Merlin board population and hardware revision. A nibble value of `0xF` indicates an absent board slot.

The standard upgraded XL1200 default is **`MERLIN_ECO_DEFAULT = 0x0FF4FF11`**:

| Bits | Field | Default (`0x0FF4FF11`) | Meaning |
| :--- | :--- | :---: | :--- |
| `<3:0>` | `main` | `0x1` | Merlin-II Main Board revision (bit `<3>` = `%%XL1201-eco-subfield-main` distinguishes XL1201 from XL1200). |
| `<7:4>` | `mem0` | `0x1` | Memory Board 0 revision (8 MW ECC DRAM). |
| `<15:8>` | `mem1..2` | `0xFF` | Memory Boards 1 and 2 absent. |
| `<19:16>` | `io0` | `0x4` | I/O Board 0 revision (`4` = upgraded XL1200 I/O board with WD33C93A SCSI & DUSCC serial). |
| `<27:20>` | `io1..2` | `0xFF` | I/O Boards 1 and 2 absent (`0x50000000..0x5FFFFFFF` triggers bus fault). |
| `<31:28>` | Reserved / VME timeout | `0x0` | VMEbus timeout flags. |

### 5.3 Master Interrupt Control & Status Register (`0x0A00000C`)

At `MERLIN_IRQ_REG_PMA = 0x0A00000C` (`%merlin-ii-interrupt` in `io-register-definitions.lisp:92-112` and `interrupts.lisp`):
- **Writes** update the 32-bit **interrupt enable mask** (`int_enable`, `1` = enabled).
- **Reads** return the 32-bit **interrupt pending status** (`int_pending`, `1` = active).

An active interrupt exists whenever `(int_pending & int_enable) != 0`. Merlin-II partitions sources into **High-Priority (HP)** and **Low-Priority (LP)** lines delivered to the Ivory CPU's `Preempt-Pending` / sequence-break interrupt pins:
- **High-Priority Mask (`MERLIN_IRQ_HP_MASK`)**: `0x4FF7FF0D` (all active sources except `timer1_2`, `vme_lp`, and reserved spare bits).
- **Low-Priority Mask (`MERLIN_IRQ_LP_MASK`)**: `0x00000002` (`timer1_2` — plus `vme_lp` `<2>` when used as low-priority VME).

| Bit | Mask | Field Name (`MerlinInterruptControlReg`) | Priority | Source |
| :---: | :--- | :--- | :---: | :--- |
| `0` | `0x00000001` | `timer0` | HP | 82C54 Counter 2 (10 MHz scheduler / clock tick) |
| `1` | `0x00000002` | `timer1_2` | LP | 82C54 cascaded Counter 1→0 (1 MHz) or C-Bus interval timer |
| `2` | `0x00000004` | `vme_lp` | HP/LP | VMEbus Low-Priority interrupt |
| `3` | `0x00000008` | `vme_hp` | HP | VMEbus High-Priority interrupt |
| `4` | `0x00000010` | `vme_bus` | HP | VMEbus general / SYSFAIL / ACFAIL interrupt |
| `5` | `0x00000020` | `vme_slave_trigger` | HP | VMEbus slave trigger / host doorbell (`UX1200S`) |
| `6` | `0x00000040` | `vme_bus_error` | HP | VMEbus BERR / timeout fault |
| `7` | `0x00000080` | `spare0` | — | Reserved |
| `8` | `0x00000100` | `scsi_controller` | HP | I/O Board 0 WD33C93A SCSI controller IRQ (`AUX_STATUS<7>`) |
| `9` | `0x00000200` | `scsi_trigger` | HP | I/O Board 0 SCSI DMA ring trigger threshold reached |
| `10` | `0x00000400` | `scsi_overrun` | HP | I/O Board 0 SCSI DMA ring overrun threshold reached |
| `11` | `0x00000800` | `scsi_reset` | HP | I/O Board 0 SCSI bus reset detected |
| `12` | `0x00001000` | `esdi_controller` | HP | I/O Board 0 DP8466 ESDI controller IRQ |
| `13` | `0x00002000` | `esdi_trigger` | HP | I/O Board 0 ESDI DMA trigger |
| `14` | `0x00004000` | `esdi_overrun` | HP | I/O Board 0 ESDI DMA overrun |
| `15` | `0x00008000` | `esdi_cable` | HP | I/O Board 0 ESDI cable status change |
| `16` | `0x00010000` | `serial_scc` | HP | I/O Board 0 Signetics SCN26562/68562 DUSCC IRQ |
| `17` | `0x00020000` | `serial_dmac` | HP | I/O Board 0 Intel 8237A DMAC terminal count IRQ |
| `18` | `0x00040000` | `net_controller` | HP | I/O Board 0 Intel 82586 Ethernet SCB IRQ (`CX`/`FR`/`CNA`/`RNR`) |
| `19` | `0x00080000` | `spare1` | — | Reserved |
| `20..31` | `0xFFF00000` | `io1_*` | HP | **I/O Board 1 mirror** of bits `<8:19>` (`scsi_*`, `esdi_*`, `serial_*`, `net_controller`, `spare2`) |

---

## 6. VMEbus Master, VIC068 & UX1200S Slave Windows

### 6.1 Merlin-II VMEbus Control Windows (XL1200 / UX1200S)

| Physical Word Range | Size | Controller / Window |
| :--- | :--- | :--- |
| `0x80000000..0x8000000F` | 16 words | VMEbus Master Control & address-modifier configuration (`MERLIN_VME_CTL0_BASE_PMA`). |
| `0x88000000..0x880002FF` | 768 words | **Cypress VIC068** VMEbus Interface Controller register file (`MERLIN_VIC068_BASE_PMA`: ICGS/ICMS interprocessor flags, VIICR/LICR interrupt vectors, VME arbiter/requester config). |
| `0x8FF80000..0x8FF8000F` | 16 words | VMEbus Slave Mapping Window (`MERLIN_VME_CTL1_BASE_PMA`). |

### 6.2 UX1200S Host-Side VMEbus Slave Windows (Sun-3 / Sun-4 Perspective)

When a Merlin-II board is configured as a **Symbolics UX1200S** coprocessor inside a Sun-3 (`68020`/`68030`) or Sun-4 (`SPARC`) VME chassis, the Sun host maps the board's memory through three byte-addressed VMEbus windows (see [Volume 6](./06-ux1200s-embedded-life-support.md) for the complete `EmbCommArea` and `EmbQueue` protocol):

| Sun VME Byte Offset | Size | Mapping into Ivory 40-Bit Word Space |
| :--- | :--- | :--- |
| `+0x00000000` | 64 MB | **Data Window**: Each 32-bit VME word at byte offset `4 * PMA` accesses bits `<31:0>` of Ivory word `PMA`. |
| `+0x04000000` | 64 MB | **Tag Window**: Each byte/word accesses bits `<39:32>` (`CDR` + `DTP` tag) of Ivory word `PMA`. |
| `+0x05000000` | Control | **VME Control / Doorbell Window**: Allows the Sun host to reset/halt Ivory, trigger `vme_slave_trigger` (`0x0A00000C` bit `<5>`), and receive Ivory doorbells asserted via `0x0A00000F`. |

---

## 7. Related Documentation

- [Volume 5 — Symbolics XL1200 / XL1201 Workstation Peripherals & Native I/O](./05-xl1200-workstation-peripherals.md) — Detailed register specs for I/O Board 0 VRAM, DUSCC/8237A serial & SLB console, WD33C93A SCSI, DP8466 ESDI, Intel 82586 Ethernet, ID ROMs, MK48T02 NVRAM/TOD, and IFEP promJ cold boot.
- [Volume 6 — Symbolics UX1200S Embedded Architecture & SunOS Life-Support Protocol](./06-ux1200s-embedded-life-support.md) — Shared-memory `EmbCommArea` and VMEbus coprocessor channels.
- [C11 Emulator Peripherals & Host Backends](../emulator/peripherals-and-backends.md) — Implementation architecture of `merlin.c`, `nvram_mk48t02.c`, `scsi_wd33c93.c`, `eth_82586.c`, `console_hw.c`, and host backends in `emu/src/`.
