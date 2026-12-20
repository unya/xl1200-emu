# Volume 4 — Merlin-II Motherboard Core, Timers, Interrupts & VMEbus Architecture

This volume specifies the **Merlin-II** system bus and motherboard core that hosts the **Symbolics Ivory Rev 4 / 4A** microprocessor in both the **Symbolics XL1200 / XL1201** standalone workstation and the **Symbolics UX1200S** Sun VMEbus coprocessor. Every physical memory address (PMA), bitfield, and interrupt mask in this document is derived from canonical Genera 8.3 hardware definitions (`genera-original/sys.sct/i-sys/io-register-definitions.lisp`, `i-clocks.lisp`, `interrupts.lisp`, `vme-defs.lisp`, `vme-bus.lisp`, `merlin-scsi-hardware.lisp`, `configuration.lisp`) and cross-verified against live-booted XL1200 FEP 3.30 (`"IFEP prom"` `v330`) and Genera 8.3 execution in [`emu/include/ivory_hw.h`](../../emu/include/ivory_hw.h) and [`emu/src/merlin/merlin.c`](../../emu/src/merlin/merlin.c).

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
- **C-Bus**: 32-bit motherboard control and timing bus hosting the Intel 82C54 Programmable Interval Timer (`0x08000000..0x08000003`), Mostek MK48T02 NVRAM & BCD TOD clock (`0x09000000..0x090007FF`), and Merlin-II Core Registers (`0x0A000000`, `0x0A000004`, `0x0A000008`, `0x0A00000C`: control/run-light, memory cache control, read-only ECO register, and the 32-bit master interrupt controller).
- **B-Bus (Merlin I/O Bus)**: Connects up to three Merlin I/O Boards (`IO Board 0` at `0x40000000..0x4FFFFFFF`, `IO Board 1` at `0x50000000..0x5FFFFFFF`, `IO Board 2` at `0x60000000..0x6FFFFFFF`; ID ROMs at `0x44/0x54/0x64_016000`) carrying shared 64-KWord DMA SRAM, Signetics DUSCC serial/console + Intel 8237A DMAC, WD33C93/WD33C93A SCSI, DP8466 ESDI, Intel 82586 Ethernet, I/O Board ID ROM, and the 64-KWord monochrome console framebuffer.
- **VMEbus Bridge (VIC068)**: Connects the Merlin-II motherboard to the 6U VMEbus backplane via the direct master window (`0xC0000000..0xFFFFFFFF`), polled access & VIC068 window (`0x88000000..0x880002FF`, plus shuffled polled-data aliases `0x98/0xA8/0xB8_000080`), and slave buffer (`0x80000000`). In a standalone XL1200/XL1201, the VMEbus hosts expansion cards (such as the Univision UDC-3400 or FrameThrower); in a UX1200S, it exposes dual Data/Tag slave windows to the host Sun workstation (see [Volume 6](./06-ux1200s-embedded-life-support.md)).

### 1.1 Physical Merlin-II Board IC & Clock Inventory
Verified from surviving Merlin-II XL1201 mainboard hardware inspection (`s/n 582`, manufactured 1991-02-20, ECO 1, 4 MW, Ivory Rev 4A, FPA; I/O Board #0 `s/n 1129`, manufactured 1992-04-04, ECO 5):
- **Oscillators**: **61.5 MHz** Valpey-Fisher `VF155` main oscillator (next to Ivory, with clock PAL `BC-LCLK-G_N` `115958-A` at `AA16`) plus a **1 MHz** oscillator.
- **Floating-Point Accelerator**: **Weitek `WTL3164-050-GCD`** (50 ns grade: CLK ≤ 20 MHz, DIVCLK ≤ 40 MHz) with clock PAL `FPA-CLOCK` (`115950-A` at `FF13`) and interface PALs `MII-FP0-WR`, `MII-FP0-RD`, `MII-FP1`, `MII-FPA-MISC`.
- **On-Board Cache Tag RAMs**: **`IDT6178S`**.
- **Two-Stage Boot Firmware**: Stage-1 **Boot ROM** in Cypress **`CY7C291`** PROMs (mapped at `0x07FE0000`, entry `0x07FE0040`, owns Boot Comm Area and loads Stage-2 into RAM); Stage-2 **Device PROM** in EPROM pair **`115988` / `115989`** (`"IFEP prom"` v330).

---

## 2. Proven XL1200 Merlin-II Physical Memory Map

All addresses are **40-bit word addresses** (physical memory addresses, PMAs). Virtual addresses in **Zone 31** (`VMA 0xF8000000..0xFFFFFFFF`, `#o37000000000..#o37777777777`) map directly via `PMA = VMA & 0x07FFFFFF` (27-bit unmapped window, 128 MegaWords). Physical addresses with bits `<31:27>` non-zero (motherboard C-Bus peripherals, Expansion Memory Boards, I/O Boards, and VMEbus windows) are accessed via `DTP-PHYSICAL-ADDRESS` (`#o40`) or wired PHT entries.

| Physical Word Range (Hex) | Octal / Zone 31 Alias | Size | Subsystem & Access Behavior |
| :--- | :--- | :--- | :--- |
| `0x00000000..0x007FFFFF` | `VMA 0xF8000000..0xF87FFFFF` | up to 8 MW (40 MB) | **Mainboard ECC DRAM** (`IVORY_MERLIN_MAX_CONTIG_RAM_WORDS`). Standard XL1200 shipped with 4 MW; IFEP probes mainboard RAM in **4 × 2 MW chunks** (`0x0, 0x200000, 0x400000, 0x600000`, hard 8 MW contiguous cap). |
| `0x00000100..0x00000EFF` | `VMA 0xF8000100..0xF8000EFF` | 3,584 words (`0xE00`) | **XL1200 Boot Stack** (`*BOOT-STACK-BASE*` / `*BOOT-STACK-SIZE*`); on UX1200S, `0x00000100..0x00000132` holds `EmbCommArea`. |
| `0x00000F00..0x00000FFF` | `VMA 0xF8000F00..0xF8000FFF` | 256 words | **Boot Data Area (`*BOOT-SPY-BLOCK-ADDRESS*`)**: sits cleanly between boot stack and IFEP overlays (`0xF8001000..`), avoiding `GENERA_8_3.ILOD` overwriting the trap-vector page `0xF8040000..0xF8040FFF`. |
| `0x00040000..0x00040FFF` | `#o001000000`, `VMA 0xF8040000` | 4 KW | **Hardware Trap Vector Table** (`IVORY_TRAP_VECTOR_BASE`). |
| `0x00041000..0x000410FF` | `#o001010000`, `VMA 0xF8041000` | 256 words | **FEP Communication Area** (`IVORY_FEP_COMM_AREA_VMA`). |
| `0x00041100..0x000411FF` | `#o001010400`, `VMA 0xF8041100` | 256 words | **System Communication Area (`Syscom`)** (`IVORY_SYSCOM_AREA_VMA`). |
| `0x00041200` / `0x00041208` | `#o001011000` / `#o001011010` | 2 symbols | **Wired `NIL` (`0xF8041200`) and `T` (`0xF8041208`)** symbol cells. |
| `0x00800000..0x07FDFFFF` | — | Unmapped | Unpopulated gap (`IVORY_ERR_BUS_FAULT`). |
| `0x07FE0000..0x07FE003F` | `#o777400000..#o777400077`, `VMA 0xFFFE0000` | 64 words | **Wired Boot Communication Area (Read-Only ROM)** (`IVORY_BOOT_COMM_AREA_WORDS`): system type, boot stack, `*BOOT-SPY-PC*`, `*BOOT-SPY-BLOCK-ADDRESS*`, `*BOOT-PROM-VERSION*`, and Main Board ID ROM bytes. |
| `0x07FE0040..0x07FEFFFF` | `#o777400100..#o777577777`, `VMA 0xFFFE0040` | 64 KW − 64 W | **Stage-1 Boot ROM Space (`CY7C291`)** (`IVORY_BOOT_ROM_BASE_PMA`, CPU cold reset vector at `+0x40` = `#o777400100`, Even phase). |
| `0x07FF0000..0x07FFFFFF` | `#o777600000..#o777777777`, `VMA 0xFFFF0000` | 64 KW | Reserved I-Bus / Spy diagnostic address range. |
| `0x08000000..0x08000003` | `#o01000000000` | 4 words | **Intel 82C54 Programmable Interval Timer** (`MERLIN_TIMER_BASE_PMA`, counters 0..2 + control). |
| `0x09000000..0x090007FF` | `#o01100000000` | 2,048 words | **Mostek MK48T02 2 KB NVRAM & BCD TOD Clock** (`MERLIN_NVRAM_BASE_PMA`, `<7:0>` valid). |
| `0x0A000000..0x0A00000C` | `#o01200000000` | 4 regs (stride 4) | **Merlin-II C-Bus Core Registers** (`0x0` control/run-light, `0x4` cache control, `0x8` RO ECO register, `0xC` `%merlin-ii-interrupt`). |
| `0x10000000`, `0x20000000`, `0x30000000` | — | 3 × 256 MW apertures (4 MW IFEP steps; up to 776 MW total w/ 8 MW main) | **Sparse Merlin-II Expansion Memory Boards #0–#2** (`MERLIN_MEM_BOARD{0,1,2}_BASE_PMA`). Probed in 4 MW steps (`IVORY_MERLIN_EXP_BANK_STEP_WORDS`) when ECO nibbles `<15:4>` != `0xF` (synthesized automatically from populated banks by `merlin_sync_eco_from_mem()`); `IVORY_ERR_BUS_FAULT` when absent. |
| `0x40000000..0x4000FFFF` | `#o10000000000` | 64 KW (256 KiB) | **Merlin I/O Board 0 Shared DMA SRAM** (`MERLIN_IO_BOARD0_BASE_PMA`): Serial 8237A DMA (`0x40004200`), SCSI ring (`0x40005000`), Intel 82586 Ethernet structures (`SCP` at byte offset `0x01FFF4`). |
| `0x41008000..0x41008005` | `#o10100100000` | 6 words | **I/O Board 0 Ethernet MAC Mirror** (ID ROM bytes `16..21` in `<15:8>`, probed by XL1200 IFEP). |
| `0x44014000..0x4402D001` | `#o10400240000`..`#o10400550001` | Sparse MMIO | **Merlin I/O Board 0 Device Registers** (ESDI cable status, Serial ctrl, SCSI ctrl, ID ROM + 82586 Ethernet ctrl, DUSCC, 8237A DMAC, WD33C93/A SCSI & DMA regs, DP8466 ESDI, Video VPOS/CTRL, Signetics SCN2674 AVDC). |
| `0x48000000..0x4800FFFF` | `#o11000000000` | 64 KW (256 KiB) | **Merlin I/O Board 0 Monochrome Console VRAM** (`MERLIN_VRAM_BASE_PMA`, `1152×880` visible, 64-word stride, `2048×1024×1bpp`). |
| `0x50000000..0x6FFFFFFF` | `#o12000000000`.. | 2 × 256 MW | **Merlin I/O Boards #1 & #2 Windows** (`0x50/0x60_000000`, ID ROMs `0x54/0x64_016000`). Raise `IVORY_ERR_BUS_FAULT` when unpopulated. |
| `0x80000000..0x8003FFFF` | `#o20000000000` | 256 KW | **Merlin-II VMEbus Slave Buffer** (shuffle in `<29:28>`; bus-errors when no slave buffer is present). |
| `0x88000000..0x880002FF` | `#o21000000000` | Polled + VIC068 | **Merlin-II VMEbus Polled Access & Cypress VIC068** (`0x88000000` slave trigger, `0x88000040..0x88000140` direct/polled VME, shuffled polled data `0x88/0x98/0xA8/0xB8_000080`, VIC068 regs at `0x88000200 + (byte_off >> 2)`). |
| `0x8FF80000..0x8FF8000F` | `#o21776000000` | — | **Merlin-I (XL400) VMEbus Registers Only** (not present on Merlin-II). |
| `0xC0000000..0xFFFFFFFF` | — | 1 GiB aperture | **Merlin-II Direct VMEbus Master Window** (`<29:28>` shuffle `0..3`, `<27:0>` VME `A29:2`, `A31:30` from `0x88000040<1:0>`). |

> **Unpopulated Board Probing:** During cold boot and Genera's `find-merlin-boards`, the system deliberately probes `0x50000000..0x5FFFFFFF` (I/O Board 1) and unmapped MMIO addresses while catching bus errors. Any unpopulated slot **must** signal `IVORY_ERR_BUS_FAULT` (Bus Error trap) rather than returning zero.

---

## 3. Wired Boot Communication Area (`0x07FE0000..0x07FE003F`) & Boot Data Area

The bottom 64 words of the Stage-1 Boot ROM (`PMA 0x07FE0000..0x07FE003F`, Zone 31 `VMA 0xFFFE0000..0xFFFE003F`, `#o777400000..#o777400077`) are **read-only ROM** cells (`BOOT-COMMUNICATION-AREA`, `sysdf1.lisp:146-174`):

| Word | PMA / Zone 31 VMA | Octal | Symbol / Purpose |
| :---: | :--- | :--- | :--- |
| `+0x00` | `0x07FE0000` / `0xFFFE0000` | `#o777400000` | `*BOOT-EMB-COMMUNICATION-AREA*` (`NIL` on XL1200) |
| `+0x01` | `0x07FE0001` / `0xFFFE0001` | `#o777400001` | `*BOOT-SYSTEM-TYPE*` (`FIXNUM #o1011` = `0x209` = XL1200) |
| `+0x02` | `0x07FE0002` / `0xFFFE0002` | `#o777400002` | `*BOOT-STACK-BASE*` (`LOCATIVE 0xF8000100`) |
| `+0x03` | `0x07FE0003` / `0xFFFE0003` | `#o777400003` | `*BOOT-STACK-SIZE*` (`FIXNUM 0x0E00`) |
| `+0x04` | `0x07FE0004` / `0xFFFE0004` | `#o777400004` | `*BOOT-SPY-PC*` (`EVEN-PC 0xFFFE0010` halt vector) |
| `+0x07` | `0x07FE0007` / `0xFFFE0007` | `#o777400007` | **`*BOOT-SPY-BLOCK-ADDRESS*`** (`LOCATIVE 0xF8000F00` — points to `BOOT-DATA-AREA`) |
| `+0x0A` | `0x07FE000A` / `0xFFFE000A` | `#o777400012` | **`*BOOT-PROM-VERSION*`** (Stage-1 Boot ROM version, e.g. `316` on XL1201; distinct from Device PROM version `330`) |
| `+0x10..12` | `0x07FE0010..12` | `#o777400020..22` | Shutdown (`+0`) and Fatal (`+2`) halt vectors |
| `+0x20..25` | `0x07FE0020..25` | `#o777400040..45` | **Main Board ID ROM Bytes `0..5`**: 4-byte LE serial + 2-byte LE manufacturing days since `1982-01-01` |
| `+0x30..35` | `0x07FE0030..35` | `#o777400060..65` | **Main Board ID ROM Fallback Copy** (`bytes 0..5`) |
| `+0x40` | `0x07FE0040` / `0xFFFE0040` | `#o777400100` | **CPU Hardware Cold Reset Vector** (`IVORY_RESET_VECTOR_PMA`, `DTP-EVEN-PC`, `CR.TRAP-MODE = 3`) |

- **Why `*BOOT-SPY-BLOCK-ADDRESS*` lives at `0xF8000F00` (not `0xF8040940`)**: Although `sysdf1.lisp:146` lists `%SPY-BLOCK-BASE = 0xF8040940` inside the trap-vector page gap, `GENERA_8_3.ILOD` wired loadmap entry 0 loads `0x10C00` words starting at `0xF8040000`, overwriting `0xF8040940..0xF8040978` with unused-trap-vector PCs. Placing `BOOT-DATA-AREA` at `0xF8000F00` (between boot stack `0xF8000100..0xF8000EFF` and IFEP overlays `0xF8001000..`) preserves `BOOT-FEP-KERNEL-DPN` (`+0x35`) and `BOOT-DEVICE-PROM-VERSION` (`+0x36`, saved by Stage-1 Boot ROM) across `Boot`, matching genuine `fep330/rom.dump` (which dereferences `0xFFFE0007` everywhere).

---

## 4. Intel 82C54 Programmable Interval Timer (`0x08000000..0x08000003`)

The Merlin-II motherboard houses an **Intel 82C54** three-counter Programmable Interval Timer at `MERLIN_TIMER_BASE_PMA = 0x08000000..0x08000003` (register select on address bits `<1:0>`, byte payload in `<7:0>`):

| Offset | PMA | Register | Clock Input & Interrupt Routing |
| :--- | :--- | :--- | :--- |
| `+0` | `0x08000000` | **Counter 0** (16-bit) | Cascaded from `OUT1` (`CLK0 = OUT1`, Mode 0 one-shot; `OUT1` falling edges — including control-word transitions `0x74 → 0x70` — clock Counter 0). `OUT0 = 1` drives **`timer1_2`** (LP interrupt bit `<1>` in `0x0A00000C`). |
| `+1` | `0x08000001` | **Counter 1** (16-bit) | Clocked at **1 MHz** (1 tick per microsecond, Mode 2 rate generator). Output `OUT1` drives `CLK0` to form a 32-bit microsecond-resolution interval timer (`timer1_2`). |
| `+2` | `0x08000002` | **Counter 2** (16-bit) | Periodic timer (Mode 0, reloaded in ISR every tick; `interrupts.lisp:1526` comments 10 MHz vs. single 1 MHz crystal on board). `OUT2 = 1` drives **`timer0`** (HP interrupt bit `<0>` in `0x0A00000C`). |
| `+3` | `0x08000003` | **Control Word** (WO) | Standard Intel 82C54 control byte: `<7:6>` counter select (`0..2`, or `3` = Read-Back command), `<5:4>` RW mode (`0` = latch count, `1` = LSB only, `2` = MSB only, `3` = LSB then MSB), `<3:1>` operating mode (`0..5`), `<0>` BCD (`1`) vs. binary (`0`). |

- **16-bit Reload Value `0`**: Per Intel 82C54 rules, writing `0` reloads `65536` (`0x10000`) in binary mode or `10000` in BCD mode.
- **Read-Back (`SC = 3`)**: Supports latching count (`<5> = 0`) and/or status (`<4> = 0`: `<7>` OUT pin, `<6>` NULL COUNT, `<5:0>` mode/RW/BCD) across any combination of counters `<3:1>`.
- **Interrupt Clearing**: Timer interrupts are level-wired from `OUT2` and `OUT0` and cleared at the 82C54 itself by writing a new Mode 0 control word or reloading the counter (`io-register-definitions.lisp:83-84`).

---

## 5. Merlin-II C-Bus Core Registers (`0x0A000000..0x0A00000C`)

Four word-stride-4 C-Bus core registers exist on Merlin-II (`0x0A000000`, `0x0A000004`, `0x0A000008`, `0x0A00000C`, `#o01200000000` base):

| Offset | PMA | Symbol / Function | R/W | Bit Layout & Semantics |
| :--- | :--- | :--- | :---: | :--- |
| `+0x0` | `0x0A000000` | `MERLIN_LEDS_PMA` | R/W | Merlin-II Control & Front-Panel LEDs: bit `<0>` (`0x01`) = `U0` (~2 Hz heartbeat), bit `<1>` (`0x02`) = run light (`wired-screen.lisp:67,88`), bit `<2>` (`0x04`) = `RUN`. |
| `+0x4` | `0x0A000004` | **`MERLIN_CACHE_CTRL_PMA`** | R/W | **On-Board Memory Cache Control Register** (see Section 5.1). Resets to `0x2` (cache enabled). |
| `+0x8` | `0x0A000008` | **`MERLIN_ECO_PMA`** (`MERLIN_VME_TIMEOUT_PMA`) | **RO** | **Board ECO / Population Register** (read-only; default `0xFFF5FFF1` with mainboard-only RAM, or `0xFFF51111` with 3 expansion memory boards; see Section 5.2). |
| `+0xC` | `0x0A00000C` | **`MERLIN_IRQ_REG_PMA`** | R/W | **32-bit `%merlin-ii-interrupt` Control / Status Register** (write = enable mask, read = pending status; see Section 5.3). |

### 5.1 On-Board Memory Cache Control Register (`0x0A000004`)

Derived from `genera-original/sys.sct/i-sys/io-register-definitions.lisp` (`%merlin-ii-memory-cache-control`) and verified by FEP/Genera memory diagnostics:

| Bits | Field | Access | Meaning |
| :--- | :--- | :---: | :--- |
| `<1:0>` | `CACHE-MODE` | R/W | `0` = reserved, `1` = instruction-only, `2` = enabled (reset default), `3` = disabled. |
| `<2>` | `DIAGNOSTIC-MODE` | R/W | Enables cache tag diagnostic access. |
| `<3>` | `CLEAR-TAGS` | WO | Write `1` to invalidate all cache tags; self-clears to `0` on read-back. |
| `<31:4>` | Reserved | RO | Reads as `0`. |

### 5.2 Board ECO Register (`0x0A000008`, Read-Only)

Genera's `configuration.lisp:195-232` (`find-merlin-boards` and `si:machine-model`) and `interrupts.lisp:55-85` read nibbles `<23:0>` of `0x0A000008` to discover the Merlin board population and ECO revision (`0xF` = absent slot).

> **Important**: Mainboard DRAM (`0x00000000..0x007FFFFF`) belongs to **`main` (`<3:0>`)**, NOT `mem0` (`<7:4>`). Setting `<7:4> != 0xF` without an expansion memory board at `0x10000000` causes Genera to report a phantom `Merlin Memory Board #0, 0.0MW`.

| Bits | Field | Mainboard-Only (`0xFFF5FFF1`) | 16 MW Full (`0xFFF51111`) | Meaning |
| :--- | :--- | :---: | :---: | :--- |
| `<3:0>` | `main` | `0x1` | `0x1` | Merlin-II Main Board ECO (bit `<3>` = `%%XL1201-eco-subfield-main`; owns mainboard DRAM `0x00000000..0x007FFFFF`). |
| `<7:4>` | `mem0` | `0xF` (absent) | `0x1` | **Expansion Memory Board #0** at `0x10000000` (probed in 4 MW steps, up to 256 MW; auto-synthesized when populated). |
| `<11:8>` | `mem1` | `0xF` (absent) | `0x1` | **Expansion Memory Board #1** at `0x20000000` (probed in 4 MW steps, up to 256 MW; auto-synthesized when populated). |
| `<15:12>` | `mem2` | `0xF` (absent) | `0x1` | **Expansion Memory Board #2** at `0x30000000` (probed in 4 MW steps, up to 256 MW; auto-synthesized when populated). |
| `<19:16>` | `io0` | `0x5` | `0x5` | I/O Board 0 ECO (`5` matches real XL1201 hardware; `4` also valid). |
| `<23:20>` | `io1` | `0xF` (absent) | `0xF` | I/O Board 1 at `0x50000000`. |
| `<27:24>` | `io2` | `0xF` (absent) | `0xF` | I/O Board 2 at `0x60000000` (faked by IFEP if present; `read-merlin-eco-registers` masks raw hardware reads to `<23:0>`). |
| `<31:28>` | Reserved | `0xF` | `0xF` | Unpopulated / high pull-ups. |

### 5.3 Master Interrupt Control & Status Register (`0x0A00000C`)

At `MERLIN_IRQ_REG_PMA = 0x0A00000C` (`%merlin-ii-interrupt` in `io-register-definitions.lisp:56-113` and `interrupts.lisp:1220-1291`):
- **Writes** update the 32-bit **interrupt enable mask** (`int_enable`, `1` = enabled).
- **Reads** return the 32-bit **interrupt pending status** (`int_pending`, `1` = active). Sources are cleared at the originating device.

Merlin-II partitions active sources `(int_pending & int_enable)` into **High-Priority (HP)** and **Low-Priority (LP)** sequence-break lines:
- **Low-Priority Mask (`MERLIN_IRQ_LP_MASK`)**: **`0x00000002`** — **bit `<1>` (`timer1_2`) is the sole LP source on Merlin-II** (`interrupts.lisp:1278-1291`).
- **High-Priority Mask (`MERLIN_IRQ_HP_MASK`)**: **`0x4FF7FF0D`** (`interrupts.lisp:1236`) — includes `timer0` (`<0>`), `vme_lp` (`<2>`), `vme_hp` (`<3>`), IO0 (`<8:18>`), and IO1 (`<20:27>`, `<30>`). Bits `<4:6>` (`vme_bus`, `vme_slave_trigger`, `vme_bus_error`) are **Merlin-I only** and are `0` in `#x4FF7FF0D`; bits `<7, 19, 28, 29, 31>` are also `0` in `#x4FF7FF0D`.

| Bit | Mask | Field Name (`MerlinInterruptControlReg`) | Priority | Source |
| :---: | :--- | :--- | :---: | :--- |
| `0` | `0x00000001` | `timer0` | **HP** | 82C54 Counter 2 `OUT2` (periodic scheduler tick) |
| `1` | `0x00000002` | `timer1_2` | **LP** | 82C54 cascaded Counter 1→0 `OUT0` (interval timer — sole LP source) |
| `2` | `0x00000004` | `vme_lp` | **HP** | Merlin-II VMEbus Low-Priority interrupt (serviced by HP handler in `#x4FF7FF0D`) |
| `3` | `0x00000008` | `vme_hp` | **HP** | Merlin-II VMEbus High-Priority interrupt |
| `4..6` | `0x00000070` | `vme_bus` / `slave_trig` / `berr` | Merlin-I | Merlin-I (XL400) only (`0` in Merlin-II `#x4FF7FF0D`) |
| `7` | `0x00000080` | `spare0` | — | Reserved |
| `8` | `0x00000100` | `scsi_controller` | **HP** | I/O Board 0 WD33C93/A SCSI controller IRQ (`AUX_STATUS<7>`) |
| `9` | `0x00000200` | `scsi_trigger` | **HP** | I/O Board 0 SCSI DMA ring trigger threshold |
| `10` | `0x00000400` | `scsi_overrun` | **HP** | I/O Board 0 SCSI DMA ring overrun threshold |
| `11` | `0x00000800` | `scsi_reset` | **HP** | I/O Board 0 SCSI bus reset detected |
| `12..15` | `0x0000F000` | `esdi_*` | **HP** | I/O Board 0 DP8466 ESDI (`controller`, `trigger`, `overrun`, `cable`) |
| `16` | `0x00010000` | `serial_scc` | **HP** | I/O Board 0 Signetics SCN26562/68562 DUSCC IRQ |
| `17` | `0x00020000` | `serial_dmac` | **HP** | I/O Board 0 Intel 8237A DMAC terminal count IRQ |
| `18` | `0x00040000` | `net_controller` | **HP** | I/O Board 0 Intel 82586 Ethernet SCB IRQ (`CX`/`FR`/`CNA`/`RNR`) |
| `19` | `0x00080000` | `spare1` | — | `0` in `#x4FF7FF0D` (`interrupts.lisp:1268` dispatches IO2 net if ever set) |
| `20..27` | `0x0FF00000` | `io1_scsi_*` / `io1_esdi_*` | **HP** | I/O Board 1 SCSI (`20..23`) and ESDI (`24..27`) |
| `28..29` | `0x30000000` | `io1_serial_*` | — | `0` in `#x4FF7FF0D` |
| `30` | `0x40000000` | `io1_net_controller` | **HP** | I/O Board 1 Intel 82586 Ethernet |
| `31` | `0x80000000` | `spare2` | — | `0` in `#x4FF7FF0D` |

---

## 6. VMEbus Master, VIC068 & UX1200S Slave Windows

### 6.1 Merlin-II VMEbus Windows (`i-sys/vme-defs.lisp`, `vme-bus.lisp`, `interrupts.lisp`)

| Physical Word Range | Size / Decode | Controller / Window |
| :--- | :--- | :--- |
| `0x80000000..0x8003FFFF` | `256 KW` (`<29:28>` shuffle) | **Merlin-II VME Slave Buffer** (bus-errors when absent). |
| `0x88000000` | 1 word | `merlin-ii-vme-slave-buffer-trigger-register` (`<11:0>`). |
| `0x88000040` | 1 word | `merlin-ii-vme-direct-am-register`: `<1:0>` direct window VME `A31:30`, `<3:2>` `ASIZ`, `<5:4>` `FC`. |
| `0x88000080` (+ `<29:28>`) | `0x88/0x98/0xA8/0xB8_000080` | `merlin-ii-vme-polled-data-register`: 32-bit VME data with shuffle (`0`=none, `1`=byte, `2`=nibble, `3`=bit). Sub-word transfers use big-endian VME lanes (**lane 0 = `D31:24`**). |
| `0x880000C0` / `0x88000100` | 2 words | Polled Write Request (`+0xC0`) / Polled Read or IACK Request (`+0x100`). On Merlin-II IACK (`IA=0`), Genera writes constant **`8`** (local IPL 4) and expects the VIC068 to acknowledge the highest pending VME IRQ (or local slave trigger `#x5F`). |
| `0x88000140` | 1 word | `merlin-ii-vme-polled-am-register`: `<15:14>` `SIZ` (`0`=4B, `1`=1B, `2`=2B, `3`=3B), `<13>` `IA` (`1`=data, `0`=IACK), `<12>` `MWB`. |
| `0x88000200..0x880002FF` | `0x88000200 + (vic_byte >> 2)` | **Cypress VIC068** registers: `0x8800022D` = `vic-AMOD-source` (`#xB7`), `0x8800022E` = `vic-bus-error-status` (`#xBB`, Genera tests `#x6F` where bit 5 `0x20` = `VME-BERR`), `vic-vme-icr` enable bit 7 is **active-low** (`0`=enabled). |
| `0xC0000000..0xFFFFFFFF` | 1 GiB direct aperture | **Merlin-II Direct VMEbus Master Window**: `<29:28>` shuffle `0..3`, `<27:0>` VME word `A29:2`, `A31:30` from `0x88000040<1:0>`. |
| `0x8FF80000..0x8FF8000F` | — | **Merlin-I (XL400) VMEbus Registers Only** (not present on Merlin-II). |

#### VMEbus A32 Card Windows Bridged via VIC068 (`emu/include/ivory_{hw,pv_host,framethrower}.h`)

| VME A32 Byte Range | Window Size | Card / Subsystem | Notes |
| :--- | :---: | :--- | :--- |
| `0x00000000..0x1FFFFFFF` | `512 MiB` | **Symbolics FrameThrower (`--color-primary`)** | System `0` CCU console base (`VME_FRAMETHROWER_CCU_BASE`), required by stock `i-sys/console.lisp` hardcoded `#o41001000` / `#o41001540` offsets. |
| `0x20000000..0x3FFFFFFF` | `512 MiB` | **Symbolics FrameThrower (dual-head default)** | System `8` (`VME_FRAMETHROWER_DEFAULT_BASE`), disjoint from CCU, Univision, `IVFB`, and `IVPV`. |
| `0x90000000..0x90FFFFFF` | `16 MiB` | **Univision UDC-3400 (Intel 82786)** | `VME_UNIVISION_DEFAULT_BASE` (8-bit/24-bit/32-bit VME color graphics). |
| `0xF8000000..0xFA00FFFF` | `32 MiB + 64 KiB` | **`IVFB` Linear Color Framebuffer** | `VME_IVFB_DEFAULT_BASE` (32 MiB VRAM `0xF8000000..0xF9FFFFFF` + 64 KiB Ctrl/Cursor `0xFA000000..0xFA00FFFF`; below System 62 FrameThrower probe `0xFA100000` and XL1200 VME slave buffer `0xFAC00000`). |
| `0xFE000000..0xFE0003FF` | `1 KiB` | **`IVPV` Paravirtual Device Bus** | `VME_IVPV_DEFAULT_BASE` (256 words: idle yield, abs mouse, RPC, HOST:, clipboard, host clock; above Solstice VME slave buffer `0xFD000000..0xFDFFFFFF`, below System 63 FrameThrower probe `0xFE100000` and A24/A16 `0xFF000000`). |

### 6.2 UX1200S Host-Side VMEbus Slave Windows (Sun-3 / Sun-4 Perspective)

When a Merlin-II board is configured as a **Symbolics UX1200S** coprocessor inside a Sun-3 (`68020`/`68030`) or Sun-4 (`SPARC`) VME chassis, the Sun host maps the board's memory through three byte-addressed VMEbus windows (see [Volume 6](./06-ux1200s-embedded-life-support.md) for the complete `EmbCommArea` and `EmbQueue` protocol):

| Sun VME Byte Offset | Size | Mapping into Ivory 40-Bit Word Space |
| :--- | :--- | :--- |
| `+0x00000000` | 64 MB | **Data Window**: Each 32-bit VME word at byte offset `4 * PMA` accesses bits `<31:0>` of Ivory word `PMA`. |
| `+0x04000000` | 64 MB | **Tag Window**: Each byte/word accesses bits `<39:32>` (`CDR` + `DTP` tag) of Ivory word `PMA`. |
| `+0x05000000` | Control | **VME Control / Doorbell Window**: Allows the Sun host to reset/halt Ivory, trigger `vme_slave_trigger` (`0x0A00000C` bit `<5>`), and receive Ivory doorbells asserted via `0x0A00000F`. |

---

## 7. Related Documentation

- [Volume 5 — Symbolics XL1200 / XL1201 Workstation Peripherals & Native I/O](./05-xl1200-workstation-peripherals.md) — Detailed register specs for I/O Board 0 VRAM, DUSCC/8237A serial & SLB console, WD33C93A SCSI, DP8466 ESDI, Intel 82586 Ethernet, ID ROMs, MK48T02 NVRAM/TOD, and `"IFEP prom"` (`v330`) cold boot.
- [Volume 6 — Symbolics UX1200S Embedded Architecture & SunOS Life-Support Protocol](./06-ux1200s-embedded-life-support.md) — Shared-memory `EmbCommArea` and VMEbus coprocessor channels.
- [Volume 7 — VMEbus Color Graphics: Univision UDC-3400 & Symbolics FrameThrower (Photon + AVP)](./07-vme-color-graphics.md) — VMEbus color graphics register maps, Photon silicon BOM, BIT scanout, and ASQ microcode/HLE protocol.
- [C11 Emulator Peripherals & Host Backends](../emulator/peripherals-and-backends.md) — Implementation architecture of `merlin.c`, `nvram_mk48t02.c`, `scsi_wd33c93.c`, `eth_82586.c`, `console_hw.c`, and host backends in `emu/src/`.
