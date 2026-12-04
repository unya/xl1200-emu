---
title: "XL1200 Hardware Alignment: SCN2674 1152×880 Video, Soft-Float WTL3164 FPA, GC/CLOS/Joshua Fixes & Boot PROM Upgrades"
date: 2026-12-04
summary: "Five-wave hardware fidelity update across docs, ivasm/prom, Ivory CPU/GC/FPA, and Merlin-II I/O peripherals—preserving hot-reload ABI v4 and passing all Linux and Windows/Wine test suites."
---

We completed a five-wave hardware alignment pass across the documentation, portable Common Lisp assembler (`tools/ivasm/`), open Stage-2 Device PROM (`prom/`), and C11 XL1200 emulator (`emu/`).

Several of these discrepancies surfaced through cross-pollination with the Symbolics XL1200 MiSTer FPGA project—which adopted our MIT-licensed `prom/` and `tools/ivasm/`—and were independently verified against Genera 8.3 system sources, off-the-shelf IC datasheets, and genuine `fep330/rom.dump` before being implemented from scratch in `emu/` under MIT without copying any GPL code. All changes preserve frozen hot-reload ABI v4 struct sizes (`sizeof(IvoryCpu) == 4096`, `sizeof(IvoryMem) == 32768`, `sizeof(MerlinBoard) == 278528`) and zero writable `.data`/`.bss` in `libivory_core.so`.

### Console Video, Keyboard & RTC (`console_hw.c`, `sdl_console.c`, `keymap.c`, `nvram_mk48t02.c`)

- **Signetics SCN2674 AVDC (`1152×880`, 64 KW B&W VRAM)**: Corrected the monochrome timing controller at `0x4402D000`/`0x4402D001` from Am8158/Bt8158 to the Signetics SCN2674 AVDC, decoding `IR0..IR7` (`:80MHZ` and `:MONITERM` sync programs produce a `1152×880` visible raster) and dynamically resizing the SDL3 display texture. `MERLIN_VIDEO_CTRL_PMA` (`0x4402C000`) now reports vertical retrace in bit `<31>`.
- **Shared Two-Step 8-Bit I/O Polled Read Latch**: Writes to `0x44017100+r` (DUSCC), `0x44017300+r` (8237A DMAC), or `0x44017900+r` (WD33C93) now trigger the underlying chip read once into `MerlinBoard::io0_polled_latch`, eliminating double-reads that previously toggled the 8237A byte flip-flop twice or double-popped `RXFIFO`.
- **SLB Console Replies & Authentic Keyboard Semantics**: Added DUSCC Ch.A responders for switchpack (`0x80` → `0x06` 80 MHz monitor), brightness (`0x90`/`0x91`), and volume (`0x92`), wired live active-low DSR/RI into `0x44014800<9:8>`, suppressed host OS typematic `KEY-DOWN` repeats by default (with a `Host Key Repeat` toggle in Machine Setup), and auto-emitted `ALL-KEYS-UP` (`0xA0 0x00`) when the final held key is released.
- **MK48T02 Y2K Shift Preset**: Added `--rtc-y2k-shift`, Scheme `(emu/rtc-shift-28y)`, and a `-28y Y2K shift (Genera 8.3)` checkbox (`-883,612,800 s` = 1,461 weeks, preserving weekday and leap years for unpatched Genera 8.3 worlds while keeping host UTC as the default).

### Two-Stage Boot, `tools/ivasm/` & Open Device PROM (`prom/`)

- **Stage-1 Boot ROM vs. Stage-2 Device PROM**: Separated the Cypress `CY7C291` Stage-1 Boot ROM (owning read-only `BOOT-COMMUNICATION-AREA` at `0xFFFE0000..0xFFFE003F`, `*BOOT-PROM-VERSION* = 316`) from the `115988`/`115989` Stage-2 Device PROM (`"IFEP prom"` 9-byte magic + little-endian `u32@9 = 330`, whose LSB `0x4A` is ASCII `'J'`).
- **Boot Data Area Relocation (`0xF8000F00`)**: Moved `*BOOT-SPY-BLOCK-ADDRESS*` from `0xF8040940` to `0xF8000F00` (with boot stack `0xF8000100..0xF8000EFF`). `GENERA_8_3.ILOD` wired loadmap entry 0 loads `0x10C00` words at `0xF8040000`, which previously overwrote `BOOT-FEP-KERNEL-DPN` and `BOOT-DEVICE-PROM-VERSION` (`0xF8000F36`).
- **Assembler & `prom/` Upgrades**: Fixed `push-fixnum` short-immediate encoding in `tools/ivasm/` to unsigned `0..255` (fixing `(ret-fixnum -1)`), defaulted call starters and fullword constants to `+cdr-jump+` (`CDR = 3`), synced `ivory_disasm.c` (`304/304` C↔CL golden checks), and updated `prom/` with SCN2674 `1152×880` init, `SERIAL_CTRL 0x00→0x80→0xA0` (`NMI_DISABLE_L = 0`), DUSCC Ch.A + AM9517 Ch.0 1 KiB DMA ring (while keeping Serial Ch.B polling), two-step `io-read`, WD33C93 `OWN_ID = 0x87` + Reset, Unit Attention retry on `READ CAPACITY`, and interactive menu target re-probing.

### Ivory CPU, GC, CLOS & Joshua Correctness (`cpu.c`, `mem.c`, `isa_lisp.c`)

- **Instruction-Fetch Transport Traps**: `ivory_mem_resolve_icache_page()` now forces slow fetch on pages with `PHT1.transport_trap = 1`, where oldspace pointer fullwords raise `IVORY_TRAP_TRANSPORT` (`0o5106`)—preventing ephemeral-GC crashes when loading systems such as CLIM.
- **CLOS Instance Variables**: All 8 instance-variable opcodes now read raw 8-bit `operand<7:0>` ignoring mode bits `<9:8>`, and `OP_MOVEM_INSTANCE_VARIABLE` pops `VAL` before raising instruction exceptions on non-fixnum mapping entries so `debugger/itrap.lisp` no longer leaks a stack word.
- **Joshua/Jericho Logic Variables**: Added Table 13 `A_XFRM` (`DTP_LOGIC_VARIABLE` → `DTP_EXTERNAL_VALUE_CELL_POINTER` on `DATA_READ` and `RAW_TRANSLATE`, trapping on `HEADER_READ`) and fixed `DEREFERENCE`, `LOGIC-TAIL-TEST`, `PUSH-GLOBAL-LOGIC-VARIABLE` (`BAR-2` + `EVCP`), and `UNIFY`.
- **Stack Cache & `h-c-FUNCTION` NMI**: Fixed `[lb, lb+127]` stack-cache shadowing ahead of MMU translation for `INVOKE-ON-FEP-STACK` (`Halt Machine`), drained console DMA before asserting the reset pin, and checked `kbd_nmi_pending` before the halted-CPU check so `h-c-FUNCTION` wakes a halted machine.

### Pure C11 Soft-Float Weitek WTL3164 FPA (`fpa_w3x64.c`, `isa_arith.c`, `isa_stack.c`)

- Replaced host `<fenv.h>`/`long double` UNRM logic with portable 64/128-bit integer soft-float arithmetic so single/double UNRM underflow (`SR2.UNF` rounded vs. truncated, `0440` status `14`) behaves identically on Linux x86-64, Windows MinGW-w64, and ARM64.
- Packed 32-bit integers in `R0<52:21>`/`R1<52:21>` so `WITH-FLOATING-POINT-STATUS-SAVED` preserves in-flight products across interrupts, cleared `R0_LO = 0` on single-precision writes, implemented the `SR4..SR10` status queue and sticky `SR11<7>` (`FPEX_TAKEN`) tag rules, fixed `NEG`/`ABS`/denormal/NaN flags, and routed fixnum `MULTIPLY` (`0o202` → FPA `0o374`) and single-float ops through the FPA when enabled.

### Merlin-II Board, PIT, VME, SCSI & Ethernet (`merlin.c`, `scsi_wd33c93.c`, `eth_82586.c`, `nvram_mk48t02.c`)

- **Motherboard & VME**: Set read-only ECO register `0x0A000008` default to `0xFFF5FFF1` (eliminating phantom `Merlin Memory Board #0, 0.0MW`), restricted 82C54 PIT MMIO strictly to `0x08000000..0x08000003` with `OUT1` control-word edge cascading into Counter 0, separated `0x88000000..0x880001FF` (and shuffled polled-data `0x98/0xA8/0xB8_000080`) from VIC068 `0x88000200..0x8800027F`, and exposed the `0x41008000..0x41008005` Ethernet MAC mirror.
- **WD33C93/A SCSI**: Switched multi-chunk DMA pauses to authentic `CMD_PHASE = 0x46` + `0x49`/`0x48` (resumed at `0x45`), removed the 256 KiB FIFO clamp, honored `CONTROL<3>` (`EDI`) with queued `0x85` behind `0x16`, and added CD-ROM `UNIT ATTENTION` (`0x06/0x29` on bus reset, `0x06/0x28` on disc swap) and empty-tray `NOT READY` (`0x02/0x3A`).
- **Intel 82586 & MK48T02**: Tracked `ru_cur_rbd_off`/`ru_first_frame` to eliminate the 61st-frame RBD wrap hazard across `next_rfd.C == 1` and `RUC=RESUME`, aligned MK48T02 Bank 0 FEP options to offsets `0..3`, and preserved `FT` bit 6 in `0x7FC`.

### Verification

- `make -C tools/ivasm test-sbcl test-real-media test-golden-c`: `10/10` unit tests, `6/6` real-media round-trips (0 diffs), `304/304` C↔CL golden checks.
- `make -C prom clean all`: rebuilt `custom-rom.dump` (`9,860 B`, 30-byte header byte-identical to `fep330/rom.dump`), split `115988`/`115989` EPROMs, and `custom-diag.flod` (`509 B`).
- Linux (`make -C emu clean all test test-e2e` + `e2e_suite.scm`): `16/16` unit suites, `6/6` puppet E2E checks, `5/5` s7 E2E checks, and clean CD-ROM boot with `prom/build/custom-rom.dump`.
- Windows MinGW-w64 + Wine (`TARGET_OS=windows all test-win`): `16/16` suites passed, validating portable soft-float FPA UNRM on Windows.
- ELF/ABI hygiene: `0` bytes writable `.data`/`.bss` across `emu/build/obj/core/*.o`; `libivory_core.so` depends only on `libc`/`libm`.
