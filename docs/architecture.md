# Symbolics XL1200 / Ivory Architecture & Documentation Index

## Overview

The **Symbolics XL1200** is a standalone Lisp workstation built around the **Symbolics Ivory** processor — a 40-bit tagged-architecture VLSI CPU paired with the **Merlin-II** motherboard and I/O subsystem. This repository implements a from-scratch C11 hardware-level emulator (`emu/`) capable of running unmodified Symbolics firmware starting from the physical Front End Processor (FEP) Boot PROM (`"IFEP prom"` container) through full **Genera 8.3** interactive execution.

The emulator models the Ivory Rev 4/4A CPU and Weitek W3x64 FPA, 256-word physical paging (Page Hash Table + map cache + coherent decoded-page cache), sparse Merlin-II expansion RAM (up to 776 MW), the Merlin-II bus, 1–3 I/O boards, Cypress VIC068 VMEbus bridge (incl. slave buffer), WD33C93A SCSI, DP8466 ESDI, Intel 82586 Ethernet (`libslirp`, TAP, PCAP/Npcap, `CHUDP`/`eth_mux`), SCN68562 DUSCC dual-channel serial (incl. sync HDLC/modem) + Intel 8237A DMAC, Mostek MK48T02 NVRAM/TOD clock, Intel 82C54 PIT timers, the 1152×880 monochrome console + authentic console beeper, simultaneous multi-head VME color graphics (**Univision UDC-3400** and **Symbolics FrameThrower** Photon + AVP + `--color-primary` CCU console), and optional Genera paravirtualization (**`IVPV`** + **`IVFB`**).

---

## 40-Bit Tagged Word & Packed Instruction Format

Every memory word and CPU register in Ivory is 40 bits wide:

```text
+-------------------+-----------------+----------------------------------------+
| CDR Code (2 bits) | Tag / DTP (6b)  | Data / Address / Immediate (32 bits)   |
|     <39:38>       |     <37:32>     |                 <31:0>                 |
+-------------------+-----------------+----------------------------------------+
```

- **CDR Codes (`<39:38>`)**: `0` = `CDR-NEXT` (adjacent word), `1` = `CDR-NIL` (list end / function trailer fence), `2` = `CDR-NORMAL` (explicit CDR word follows), `3` = `CDR-JUMP` (indirect CDR / single Even-only halfword instruction).
- **Data Types (`<37:32>`)**: `0o00` `DTP-NULL`, `0o10` `DTP-FIXNUM`, `0o24` `DTP-NIL`, `0o25` `DTP-LIST`, `0o30` `DTP-SYMBOL`, `0o34` `DTP-COMPILED-FUNCTION`, `0o40` `DTP-PHYSICAL-ADDRESS`, `0o46` `DTP-EVEN-PC`, `0o47` `DTP-ODD-PC`, `0o50..=0o57` Fullword Call Starters, `0o60..=0o77` Packed Halfword Pairs.
- **Packed Halfwords**: Two 18-bit instructions per word — **Even** in `<17:0>`, **Odd** in `{tag<3:0>, data<31:18>}` (10-bit opcode `<17:8>`, 8-bit operand `<7:0>`).

---

## XL1200 Merlin-II Physical Memory Map & `IFEP prom` Boot Sequence

Peripherals are addressed via `DTP-PHYSICAL-ADDRESS`; Zone 31 (`0xF8000000`–`0xFFFFFFFF`) maps unmapped virtual addresses directly to a 27-bit physical window (`VMA & 0x07FFFFFF`).

| Physical Address (PMA) | Size / Width | Subsystem |
|---|---|---|
| `0x00000000` – `0x007FFFFF` | 8 MW (default) | Main RAM Bank 0 (Zone 31 VMA `0xF8000000`–`0xF87FFFFF`; sparse Expansion Boards `#0`–`#2` at `0x10/0x20/0x30_000000` up to `776 MW` via `--ram-mw`) |
| `0x07FE0000` – `0x07FEFFFF` | 64 KW (`#o777400000`) | Wired Boot Comm Area (`0xFFFE0000`, 64 words; `*BOOT-SPY-PC*` halt at `+0x10..+0x12`) & Boot PROM window |
| `0x08000000` | 16 words | Intel 82C54 Programmable Interval Timer (Timers 0, 1, 2) |
| `0x09000000` – `0x090007FF` | 2 KiB | Mostek MK48T02 NVRAM & Time-of-Day clock (`0x090007F8`–`0x090007FF`) |
| `0x0A000000` – `0x0A00000C` | 4 regs | Merlin-II LEDs (`+0`), Cache Control (`+4`), ECO / VME Timeout (`+8`, `MERLIN_VME_TIMEOUT_PMA`, default `0xFFF5FFF1`), Interrupt Status/Control (`+C`) |
| `0x40000000` – `0x4000FFFF` | 64 KW | IO0 Shared SRAM (Ethernet rings, Serial DMA `+0x4200`, SCSI DMA `+0x5000`) |
| `0x44014000` – `0x4402D001` | IO0 MMIO | ESDI status, Serial/SCSI Ctrl, IO0 ID ROM / Intel 82586 Ethernet Ctrl `<7:5>` (`0x44016000`), SCN68562 DUSCC, Intel 8237A DMAC, WD33C93A SCSI, DP8466 ESDI, Video VPOS / Video-Audio Ctrl `<4:0>` (`0x4402C000`) & Signetics SCN2674 AVDC |
| `0x48000000` – `0x4807FFFF` | 64 KW real / 512 KW backing | 1bpp Monochrome VRAM (`1152×880`, 64 words/row, LSB = leftmost pixel) |
| `0x80000000` / `0x88000000..0x880002FF` / `0xC0000000..0xFFFFFFFF` | VMEbus | Slave Buffer (`0x80000000`, BERR when absent), Polled VME & VIC068 (`0x88000000..0x880002FF` + shuffled `0x98/A8/B8_000080`), Direct VME Master Window (`0xC0000000..0xFFFFFFFF`; `vme_bus.c`: Univision, FrameThrower, `IVPV` `0xFE000000`, `IVFB` `0xF8000000`) |

### `IFEP prom` Cold-Boot Sequence
1. Two 64 KiB physical EPROM dumps (`115988` low ‖ `115989` high = 128 KiB `rom.dump`) form a single **`IFEP prom`** sectioned container (30-byte header: 9-byte `"IFEP prom"` magic + LE `u32@9` version such as `330 = 0x0000014A` whose LSB `0x4A` renders as `'J'` + 17-byte tail, checksummed LE 5-byte word sections `[b0..b3, (cdr<<6)|dtp]`, and footer `{entry_vma, 0xFFFFFFFF}`).
2. `emu/src/shell/loader.c` unpacks sections directly into Zone 31 RAM (`0xF8001000`–`0xF80071F2` for FEP 3.30) and seeds the Wired Boot Comm Area at `0xFFFE0000` (including Main Board ID ROM bytes at `+0x20`/`+0x30` and `*BOOT-SPY-PC*` halt traps at `+0x10..+0x12`).
3. Ivory Rev 4/4A begins execution at the footer entry point (`0xF8007162` Even for FEP 3.30), initializes Merlin-II peripherals, mounts FEP0 via WD33C93A SCSI, loads the FEP kernel overlay, and boots Genera.

---

## Master Documentation Index

### 1. C11 Emulator Architecture (`docs/emulator/`)
- **[Emulator Overview (`docs/emulator/README.md`)](emulator/README.md)**: High-level architecture, build/test matrix, and component map for `emu/`.
- **[CPU Core, ABI v8 & Acceleration (`docs/emulator/core-and-acceleration.md`)](emulator/core-and-acceleration.md)**: `libivory_core` hot-reload ABI v8 (`41` C11 `CORE_OBJS`, `43` on ARM64 with `+2` ASM), `512×4` `IvoryDcache` & split I/D Map Cache, addressing-mode specialization (`272..282`), inlined scalar PHT, strict-W^X x86-64 `jit`, `arm64_asm` (`cpu_arm64_loop.S`), and `portable` C11 execution engines, and `27` unit suites.
- **[Merlin-II Peripherals & Host Backends (`docs/emulator/peripherals-and-backends.md`)](emulator/peripherals-and-backends.md)**: WD33C93A SCSI & sparse overlays, DP8466 ESDI, 1–3 multi-IO boards (with IO1/IO2 serial & Ethernet), `ivory-fep-convert`, Intel 82586 + `libslirp`/TAP/PCAP/`CHUDP`/`eth_mux`, SCN68562 DUSCC (async + sync COP/BOP/Loop + SLB Console Ch. 2) + 8237A DMAC + 7-channel `serial_host` (`dev:`, `pty:`, TCP/pipe/HDLC), MK48T02 NVRAM, monochrome console + console beeper, shared VMEbus/VIC068, simultaneous multi-head Univision UDC-3400 & FrameThrower (56-bit ASQ LLE + TI `TMS34082` FPU + 3 AVP boards), and `IVPV`/`IVFB` paravirtualization.
- **[GUI Workbench, `s7` Scripting & Debug IPC (`docs/emulator/gui-scripting-and-debug.md`)](emulator/gui-scripting-and-debug.md)**: 2-thread SDL3 shell with tabbed display docking (`Dock as Tab` / `Pop Out`), PackBits-RLE 2× HiDPI `microui` top menu bar, 4 floating windows (`Machine Setup` with `Net & Serial` tab, `Serial Console`, `Keyboard Reference`, `s7 Listener`), Emacs-style `s7` API ownership (`prelude.scm` + `$CONFIG_DIR/action-scripts/*.scm`), `--cmd` command mode, directory bug reports, snapshots/COW checkpoints (`VME0`/`ESDI`/`XIO0`/`SEXT`), `debug_ctl` IPC (with `s7` eval), and the multi-instance MCP server ([`docs/MCP_SERVER.md`](MCP_SERVER.md)).

### 2. Ivory & Merlin-II Hardware Reference (`docs/hardware-reference/`)
- **[Hardware Reference Index (`docs/hardware-reference/README.md`)](hardware-reference/README.md)**: Complete 7-volume hardware specification derived from Symbolics manuals and Genera sources.
- **[Vol. 1: CPU Data Types & Registers](hardware-reference/01-cpu-data-types-and-registers.md)** — 40-bit words, internal registers, Weitek W3x64 FPA, Wired Boot Comm Area, and `IFEP prom` packing.
- **[Vol. 2: ISA & Execution Semantics](hardware-reference/02-isa-and-execution-semantics.md)** — Halfword/fullword decoding, addressing modes, Rev 4/4A `*TRAP-DISPATCH-TABLE*` microstates, and FPA instructions.
- **[Vol. 3: Virtual Memory, Paging & GC](hardware-reference/03-virtual-memory-paging-and-gc.md)** — 256-word paging, `ivory_pht_hash()`, Table-13 memory cycles, map cache coherence, and ephemeral GC barriers.
- **[Vol. 4: Merlin-II Core & VMEbus](hardware-reference/04-merlin-ii-core-and-vmebus.md)** — Motherboard registers, 82C54 PIT, MK48T02 NVRAM/TOD, LEDs/Cache/IRQ, IO0 SRAM, and VIC068 VMEbus.
- **[Vol. 5: XL1200 Workstation Peripherals](hardware-reference/05-xl1200-workstation-peripherals.md)** — WD33C93A SCSI, Intel 82586 Ethernet, SCN68562 DUSCC + 8237A DMAC, SLB keyboard/mouse, and 1152×880 monochrome video.
- **[Vol. 6: UX1200S Embedded Life Support](hardware-reference/06-ux1200s-embedded-life-support.md)** — Historical coprocessor shared-memory channel protocol (`embCommunicationArea`).
- **[Vol. 7: VME Color Graphics & FrameThrower](hardware-reference/07-vme-color-graphics.md)** — Univision UDC-3400 (Bt458 RAMDACs + Intel 82786 GP/DP) and Symbolics FrameThrower (Photon `PCBA 170857` Weitek `XL-8136`/`XL-8137` + `PHOTON ASQ` ASIC + optional TI `TMS34082` FPU + decoded 56-bit ASQ ISA) hardware specification.
- **[`emu/include/ivory_hw.h`](../emu/include/ivory_hw.h)**: Canonical C11 hardware register, opcode, trap, and microstate header.

### 3. Guides & Topic Deep-Dives
- **[Developer Master Guide (`docs/DEVELOPER_GUIDE.md`)](DEVELOPER_GUIDE.md)**: Low-level invariants, codebase map, Nix/Linux/Windows+Wine workflow, and anti-cheating verification standards.
- **[Keyboard & Mouse Reference (`docs/KEYBOARD_REFERENCE.md`)](KEYBOARD_REFERENCE.md)**: Complete 88-key SLB mapping, 9 switchable keymap profiles, and SDL3/workbench controls ([printable HTML](keyboard-reference.html)).
- **[Genera 8.3 CD-ROM Installation Guide (`docs/genera-8.3-cdrom-install.md`)](genera-8.3-cdrom-install.md)**: Step-by-step manual setup plus unattended `s7` Scheme auto-install (`scripts/run-genera-autoinstall.sh`), 1.2G complete patched + all-layered-products builder (`scripts/build-complete-genera-image.sh`), and patch tape tooling (`scripts/build-xl1200-patch-tape.sh`).
- **[Clean-Room Boot PROM & Overlays (`docs/custom-boot-prom.md`)](custom-boot-prom.md)** · **[Ivory Assembler & Disassembler (`docs/ivory-assembler.md`)](ivory-assembler.md)** · **[Multi-Instance MCP Server (`docs/MCP_SERVER.md`)](MCP_SERVER.md)** · **[IFEP Internals & Overlays (`docs/fep-internals-and-overlays.md`)](fep-internals-and-overlays.md)** · **[FrameThrower Pipelines (`docs/framethrower-architecture-and-pipelines.md`)](framethrower-architecture-and-pipelines.md)** · **[Genera Chaosnet Wire Protocols & Site Bootstrap (`docs/chaosnet-protocols-and-site-bootstrap.md`)](chaosnet-protocols-and-site-bootstrap.md)** · **[Gabriel Lisp Benchmarks (`docs/gabriel-benchmarks.md`)](gabriel-benchmarks.md)** · **[Troubleshooting (`docs/TROUBLESHOOTING.md`)](TROUBLESHOOTING.md)**
- **[Internal Hardware Registers](internal-registers.md)** · **[Paging System](paging-system.md)** · **[Traps & Exceptions](traps-and-exceptions.md)** · **[Macroinstruction Set Lexicon](instruction-set-lexicon.md)** · **[Function Calling & Stacks](function-calling-and-stacks.md)** · **[Hardware Revisions](ivory-revisions.md)** · **[Memory Maps & I/O Spaces](memory-maps-and-io-spaces.md)**
- **[FEP Architecture & Boot Lifecycle](fep-architecture-and-boot-lifecycle.md)** · **[FEP Netboot Analysis](fep-netboot-analysis.md)** · **[IFEP File Formats](ifep-file-formats-and-decompilation.md)** · **[Genera Distribution Media](genera-distribution-media.md)** · **[Genera 8.3 Distribution Tape Guide](genera-distribution-tape-guide.md)** · **[S-Graphics Media Handoff](s-graphics-media-handoff.md)** · **[MacIvory vs. XL1200 FEP](macivory-vs-xl1200-fep.md)**
