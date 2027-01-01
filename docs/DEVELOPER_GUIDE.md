# Symbolics Ivory / XL1200 Architecture & Developer Master Guide

> **Notice for Developers & AI Agents**:
> Read this guide before modifying `emu/` or writing hardware documentation. It captures the verified low-level architectural invariants, `"IFEP prom"` container loading format, Merlin-II XL1200 physical memory map, Ivory Rev 4/4A trap semantics, and build/test workflows.
>
> - **Emulator Component Docs**: [`docs/emulator/README.md`](emulator/README.md) (`core-and-acceleration.md`, `peripherals-and-backends.md`, `gui-scripting-and-debug.md`)
> - **Hardware Reference (Volumes 1–7)**: [`docs/hardware-reference/README.md`](hardware-reference/README.md) + [`ivory_hw.h`](hardware-reference/ivory_hw.h)
> - **Source-Provenance Rules**: [`emu/AGENTS.md`](../emu/AGENTS.md)
> - **Campaign Chronicle & Anti-Patterns**: [`.agents/ATTEMPT_HISTORY.md`](../.agents/ATTEMPT_HISTORY.md)
>
> **Local-only material**: `genera-original/`, `og2/`, `linux-vlm/`, `I_Machine/`, `bitsavers/`, `macivory/`, `ivory-fep-roms/`, and `docs/reference/{macivory,extracted}/` are git-ignored and not part of the repository. Fetch public references with `scripts/fetch-assets.sh` / `scripts/fetch-linux-vlm.sh`; Boot PROMs and Genera media are user-supplied.

---

## 1. System Architecture (`emu/` — C11 XL1200 Emulator)

`emu/` implements a standalone, hardware-level **Symbolics XL1200** emulator split cleanly into a **2-thread host shell** (`ivory-xl1200`) and a **stateless, hot-reloadable core library** (`libivory_core.so` / `libivory_core.dll`, ABI v8):

```mermaid
graph TD
    subgraph "Host Shell (ivory-xl1200 — 2 Threads)"
        MAIN["Main Thread: SDL3 Window + microui 4-Window Workbench<br/>s7 Scheme Engine (prelude.scm) + debug_ctl IPC + libslirp / serial_host"]
        EMU["CPU Thread (emu_thread): Execution Slices<br/>Mode-0 Event-Horizon Timers + DMA Service"]
        MAIN <-->|"state_mu + lock-free SPSC rings"| EMU
    end

    subgraph "Hot-Reloadable Core (libivory_core.so / .dll — ABI v8, 41 C11 / 43 ARM64 CORE_OBJS)"
        API["ivory_core_get_api() — sole dynamic export<br/>0 bytes writable .data / .bss"]
        CPU["Ivory Rev 4/4A CPU + Weitek W3x64 FPA<br/>Portable C11 / strict-W^X x86-64 JIT / ARMv8.0-A ASM"]
        MEM["IvoryMem: 8+ MW RAM, Inlined Scalar PHT + 2048-page IvoryDcache<br/>Split I/D Map Cache + Zone 31 VMA=PMA + Boot Comm Area (0xFFFE0000)"]
        MERLIN["Merlin-II Motherboard (MerlinBoard = 278528 B)<br/>82C54 PIT, MK48T02 NVRAM, WD33C93A SCSI, DP8466 ESDI, 1–3 I/O Boards,<br/>Intel 82586 Ethernet, SCN68562 DUSCC + 8237A DMAC, VRAM"]
        API --> CPU
        CPU <--> MEM
        MEM <--> MERLIN
    end

    EMU --> API
```

### Key Architectural Invariants
- **Strict ABI v8 Separation**: `sizeof(IvoryCpu) == 4096U`, `sizeof(IvoryMem) == 32768U`, `sizeof(MerlinBoard) == 278528U`, `sizeof(IvoryDecodedSlot) == 8U`, `sizeof(IvoryAsmLoopCtx) == 112U`, `sizeof(IvoryJitLoopCtx) == 136U`, zero writable `.data`/`.bss` across all `core/*.o` objects (`41` C11 on x86-64/portable, or `43` on ARM64 with `cpu_arm64_loop.o` + `ft_asq_arm64.o`), sole dynamic export `ivory_core_get_api`, and non-executable `GNU_STACK RW`. Core objects never link SDL3 or `libslirp`.
- **Powered-Off GUI Startup**: Launching `ivory-xl1200` in GUI mode starts **powered off** (`POWER OFF` on the passive LED bezel). Configure the Boot PROM in **Machine → Machine Setup...** (**Firmware & Memory** tab) and click **Save & Power On** (or pass `--autostart` / `:autostart #t`). Headless, `--cmd`, and `--script` invocations power on immediately.
- **Multi-Architecture Runtime Acceleration (`ISA_MODE=runtime|portable`)**: Selectable via `IVORY_ACCEL=auto|jit|arm64_asm|portable` (with legacy aliases; `IvoryAccelTier` enum values `PORTABLE64=0`, `1..4` reserved, `JIT_X64=5`, `6` reserved, `ARM64_ASM=7`). Combines a `512×4` `IvoryDcache`, split I/D map cache, addressing-mode specialization (`272..282`), inlined scalar PHT probing, ARMv8.0-A ASM (`cpu_arm64_loop.S`), and a strict-W^X basic-block x86-64 JIT (`128 MiB` `2 MiB`-THP arena, `jit_l0[2048]`, `0` RWX mappings), verified with 100% bit-exact lockstep across `test_diff_lockstep` (see [`docs/emulator/core-and-acceleration.md`](emulator/core-and-acceleration.md) and [`docs/avx512.md`](avx512.md)).

---

## 2. Low-Level Ivory Rev 4/4A Invariants

### 2.1 40-Bit Tagged Word Format
```text
+-------------------+-----------------+----------------------------------------+
| CDR Code (2 bits) | Tag / DTP (6b)  | Data / Address / Immediate (32 bits)   |
|     <39:38>       |     <37:32>     |                 <31:0>                 |
+-------------------+-----------------+----------------------------------------+
```
- **CDR Codes (`<39:38>`)**: `0` (`CDR-NEXT`), `1` (`CDR-NIL` — list end / non-executable function trailer), `2` (`CDR-NORMAL`), `3` (`CDR-JUMP` — indirect CDR; in instruction streams, single Even-only halfword).
- **Key DTP Tags (`<37:32>`)**: `0o00` `DTP-NULL`, `0o10` `DTP-FIXNUM`, `0o24` `DTP-NIL`, `0o25` `DTP-LIST`, `0o30` `DTP-SYMBOL`, `0o34` `DTP-COMPILED-FUNCTION`, `0o40` `DTP-PHYSICAL-ADDRESS`, `0o46` `DTP-EVEN-PC`, `0o47` `DTP-ODD-PC`, `0o50..=0o57` Fullword Call Starters, `0o60..=0o77` Packed Halfword Pairs.

### 2.2 Authentic `"IFEP prom"` Container & 5-Byte Word Packing (`emu/src/shell/loader.c`)
Physical XL1200 Boot PROMs consist of two 64 KiB EPROM chips concatenated in order — **`115988` (low half)** followed by **`115989` (high half)** (= 128 KiB `rom.dump`) — forming a single sectioned **`IFEP prom`** container (not a flat raw word dump and **never** bus byte-swapped):

- **30-byte Header**: Bytes `[0..9)` = ASCII `"IFEP prom"` + bytes `[9..13)` = little-endian `uint32_t` version number (e.g., `330` = `0x0000014A` for FEP 3.30, whose LSB `0x4A` is ASCII `'J'`, giving the `"IFEP promJ"` prefix; `328` → `'H'` for `IFEP-Kernel`; `325` → `'E'` for `Device-PROM`; `318` → `'>'` for FEP 3.20) + 17 trailing metadata/pad bytes `[13..30)`.
- **Repeated Checksummed Sections**:
  - `uint32_t vma_base` (LE)
  - `uint32_t word_count` (LE; `0xFFFFFFFF` signals the footer where `entry_vma = vma_base`)
  - `word_count × 5` bytes in canonical **little-endian** word layout:
    ```text
    Byte Offset:   +0           +1            +2             +3             +4
    Field:      Data<7:0>   Data<15:8>   Data<23:16>   Data<31:24>   (CDR<<6) | DTP
    ```
  - `uint32_t checksum` (LE 32-bit unsigned byte sum over the `word_count × 5` section bytes).
- **FEP 3.30 (`"IFEP prom"` v330) Placement & Entry**: Unpacks into Zone 31 RAM at `0xF8001000..0xF80071F2` and enters at footer **`0xF8007162` (Even)** (no `0o777400100`/`0x622b` byte-swap — that was an early misreading of raw unparsed container bytes).
- **`.fep` / `.flod` Files on Disk**: Disk-resident FEP files pack 4 words per 20-byte chunk (`4 tag bytes` followed by `4 little-endian 32-bit payload words`).

### 2.3 Instruction Stream Decoding: Packed Halfwords vs. Fullwords
```text
Tag 0o60..=0o77:  PACKED HALFWORD PAIR  Even = data<17:0>, Odd = (tag<3:0> << 14) | data<31:18>
Tag 0o50..=0o57:  FULLWORD CALL STARTER (StartCall -> sets CONTINUATION, advances sequentially)
Tag < 0o50:       INLINE LITERAL PUSH   (pushes full 40-bit word to TOS, advances PC + 1 Even)
```
- **Halfword Layout**: 18-bit instruction = 8-bit opcode `<17:10>`, 2-bit addressing mode `<9:8>` (`00`=FP, `01`=LP, `10`=SP where offset 0 pops TOS, `11`=Immediate), 8-bit operand `<7:0>`. Branches use 10-bit signed displacement `<9:0>`.
- **Fullword Call Starters (`0o50..=0o57`)**: `CallCompiledEven`, `CallCompiledOdd`, `CallIndirect`, `CallGeneric`, and prefetch variants push the 2-word frame header (`continuation`, `control`), write the callee entry into `CONTINUATION`, set `cr.call_started = 1`, and advance **sequentially** to `PC + 1` (Even) so arguments are pushed before `FinishCallN` (`imm8 = 1 + nargs`) or `FinishCallTos` transfers control.
- **`CdrCode::Jump` (`3`)**: Marks a single Even-only instruction word (or fullword); sequential execution skips the Odd halfword and advances directly to `PC + 1` (Even).

### 2.4 Ivory Rev 4/4A Error-Trap Microstates & Weitek W3x64 FPA
- **2048-Entry `*TRAP-DISPATCH-TABLE*`**: On `IVORY_TRAP_ERROR`, the CPU pushes a 11-bit Rev 4/4A microstate (`IVORY_REV4_USTATE_*` in `emu/include/ivory_hw.h`) onto the trap frame. Genera's `ERROR-TRAP-HANDLER` decodes this microstate to signal exact Lisp conditions — for example:
  - `0x0047` (`IVORY_REV4_USTATE_MEMORY_DATA_ERROR`) → `CLOS:SLOT-UNBOUND` / unbound variable
  - `0x04C9` (`IVORY_REV4_TRAP_ON_EXIT_MICROSTATE`) → debugger step/exit trap
  - `0x011E` (`I_STAGE_ERROR`), `0x0613` (`TOO_MANY_ARGUMENTS`), `0x00B5` (`FRAME_OVERFLOW`), `0x07CD`/`0x07D7` (binding stack underflow/overflow).
- **Weitek W3164/W3364 FPA (`emu/src/cpu/fpa_w3x64.c`)**: Handles IEEE-754 double-float arithmetic (`DoubleFloatOp`), exposing status/control registers (`SR0`, `SR2`, `SR3`, `SR11`) via coprocessor read/write.

---

## 3. Verified Merlin-II XL1200 Physical Memory Map & Paging

### 3.1 256-Word Paging, Zone 31 & `DTP-PHYSICAL-ADDRESS`
- **Page & Disk Sector Size**: **256 words per page** = **1,280 bytes** (`256 × 5` bytes). Each SCSI disk sector stores exactly one 40-bit memory page.
- **Address Translation**: Virtual addresses in Zones 1..30 translate via the Page Hash Table (PHT) using inlined grouped bit-run `ivory_pht_hash()` and an inlined 4-lane scalar `pht_probe_bucket()`, backed by a split I/D map cache (`ic_map_cache` + `code_map_epoch`) and a coherent `512×4` (2,048-page) `IvoryDcache` with selective `0016`/`0017` oldspace invalidation (`emu/src/cpu/mem.c`, `emu/src/cpu/cpu_decode.c`).
- **Zone 31 (`0xF8000000`–`0xFFFFFFFF`, VMA=PMA)**: Strips bits `<31:27>` to form a 27-bit physical address (`VMA & 0x07FFFFFF`, 128 MW window).
- **`DTP-PHYSICAL-ADDRESS` (`0o40`)**: Direct physical bus access used by FEP and Genera drivers to reach Merlin-II peripherals at `0x08000000`–`0x8FF80000` and VRAM at `0x48000000`.

### 3.2 Proven XL1200 Merlin-II Physical Map (`emu/include/ivory_hw.h`)

| Physical Address (PMA) | Size / Region | Hardware Function |
|---|---|---|
| `0x00000000` – `0x007FFFFF` | 8 MW (default) | Main RAM Bank 0 (`--ram-mw 8` default; `0x00800000` Merlin hardware boundary; sparse Expansion Boards `#0`–`#2` at `0x10/0x20/0x30_000000` up to `776 MW`) |
| `0x07FE0000` – `0x07FEFFFF` | 64 KW (`#o777400000`) | Wired Boot Comm Area (`0xFFFE0000`, 64 words; `*BOOT-SPY-PC*` halt at `+0x10..+0x12`, Main Board ID ROM at `+0x20`/`+0x30`) & Boot PROM window |
| `0x08000000` | 16 words | Intel 82C54 Programmable Interval Timer (Timers 0, 1, 2) |
| `0x09000000` – `0x090007FF` | 2 KiB | Mostek MK48T02 NVRAM & TOD clock (`0x090007F8`–`0x090007FF`) |
| `0x0A000000` – `0x0A00000C` | 4 regs | Diagnostic LEDs (`+0`), Cache Control (`+4`), ECO / VME Timeout (`+8`, `MERLIN_VME_TIMEOUT_PMA`, default `0xFFF5FFF1`), Interrupt Status/Control (`+C`) |
| `0x40000000` – `0x4000FFFF` | 64 KW | IO0 Shared SRAM (Ethernet rings, Serial DMA `+0x4200`, SCSI DMA `+0x5000`) |
| `0x44014000` – `0x4401601F` | IO0 Ctrl | ESDI Cable Status (`0x44014000`), Serial Ctrl (`0x44014800`), SCSI Ctrl (`0x44015000`), IO0 ID ROM read / Intel 82586 Ethernet Ctrl `<7:5>` write (`0x44016000`, `MERLIN_IO0_ID_ROM_BASE_PMA`) |
| `0x44017000` – `0x440173FF` | Serial/DMA | SCN68562 DUSCC Write/Read (`0x44017000`/`0x44017100`), Intel 8237A DMAC (`0x44017200`/`0x44017300`) |
| `0x44017800` – `0x4401B800` | SCSI | WD33C93A Polled Write/Read (`0x44017800`/`0x44017900`), Start/Wrap (`0x4401A000`), Overrun (`0x4401A800`), Trigger (`0x4401B000`), DMA Counter (`0x4401B800`) |
| `0x44020000` – `0x4402003F` | ESDI | DP8466 ESDI Disk Controller |
| `0x44024000` – `0x4402D001` | Console | Video VPOS (`0x44024000`), Video/Audio Ctrl `<4:0>` (`0x4402C000`), Signetics SCN2674 AVDC (`0x4402D000`/`0x4402D001`) |
| `0x48000000` – `0x4807FFFF` | 64 KW real / 512 KW backing | 1bpp Monochrome VRAM (`1152×880`, stride 64 words/row, LSB = leftmost pixel) |
| `0x80000000` / `0x88000000..0x880002FF` / `0xC0000000..0xFFFFFFFF` | VMEbus | Slave Buffer (`0x80000000`, BERR when absent), Polled VME & VIC068 (`0x88000000..0x880002FF` + shuffled `0x98/A8/B8_000080`), Direct VME Master Window (`0xC0000000..0xFFFFFFFF`; `vme_bus.c`: Univision, FrameThrower, `IVPV` `0xFE000000`, `IVFB` `0xF8000000`) |

For cross-platform platform maps (UX1200, NXP1000 Domino, MacIvory), see [`docs/memory-maps-and-io-spaces.md`](memory-maps-and-io-spaces.md) and [`docs/hardware-reference/04-merlin-ii-core-and-vmebus.md`](hardware-reference/04-merlin-ii-core-and-vmebus.md).

---

## 4. Two-Stage FEP Boot & Disk Architecture

1. **Stage 1 (`"IFEP prom"` v330, 128 KiB Boot PROM)**: Contains minimal hardware drivers (Merlin-II, WD33C93A SCSI, monochrome console, SLB keyboard) to mount `FEP0` and load Stage 2. There is **no netboot code** in the Boot PROM — networking lives in `FEP0:>I330-loaders.flod`.
2. **Stage 2 (FEP Kernel & `.flod` Overlays)**: Loaded from FEPFS (`LABL` little-endian 1,280-byte sectors on XL1200; MacIvory uses big-endian `LBAL`, convertible in-place via `ivory-fep-convert`).
3. **Genera 8.3 World Load (`.ilod` / `.vlod`)**: Loaded from FEPFS into virtual memory via PHT mapping. See [`docs/genera-8.3-cdrom-install.md`](genera-8.3-cdrom-install.md) for a full walkthrough.

---

## 5. GUI, `s7` Scripting & Host Backends

- **SDL3 Console & `microui` Workbench** (`emu/src/ui/sdl_console.c`, `emu/src/ui/ui_workbench.c`):
  - Pure hardware capture framebuffer (`1024×874` overscan-trimmed or `1152×908` full) combining 1bpp VRAM + passive 28px XL1200 LED bezel (`PWR`, `FAULT`, `RUN`, `U1`, `U0`, `+12V`, `RCV`, `CD`, `XMT`, `SCSI`, plus passive `POWER OFF` / `PAUSED` / `HALT` / `CAP` / `KM` / `DISK` / `CD` / `TAPE` / `NET` pills).
  - Window-space 28px `microui` top menu bar (`Machine`, `Actions`, `View`, right-side task spinner, `Stop REC`, `Bug Dump`, `Power On`/`Pause`/`Resume`, `KM:<TAG>`, capture hint; auto-hidden in fullscreen via `F11`).
  - 4 floating windows: **Machine Setup** (Identity & NVRAM, Firmware & Memory w/ split PROM pickers, Disks & Storage with 4-bus ESDI/multi-IO tabs, Net & Serial for IO0–IO2 Ethernet + all 7 serial channels, `Clone / Save As...`), **Serial Console** (with `DEV`/`PTY` badges and live line params), **Keyboard Reference** (interactive 88-key pad + `s7` soft-keys), and **`s7` Listener** (Tab completion via `(emu/complete ...)`, history, paren-balance pill, copy/clear, discoverability chips), plus optional tabbed display docking (`View -> Dock ... as Tab` / `Pop Out`) for extra color/B&W windows.
- **9 Switchable Keymap Profiles** (`emu/src/ui/keymap.c`): See [`docs/KEYBOARD_REFERENCE.md`](KEYBOARD_REFERENCE.md).
- **Historical Coprocessor Life-Support Protocol**: Described for reference in [`docs/hardware-reference/06-ux1200s-embedded-life-support.md`](hardware-reference/06-ux1200s-embedded-life-support.md) (`embCommunicationArea` and its 7 virtual channels); not used by standalone XL1200 `emu/`.

---

## 6. Codebase Map (`emu/`)

```text
ivory/
├── emu/
│   ├── include/
│   │   ├── ivory_hw.h             # Architectural registers, opcodes, Rev 4/4A microstates, Merlin-II PMAs
│   │   ├── ivory_emu.h            # Core state structs (4096/32768/278528 B) & shell APIs
│   │   ├── ivory_core_api.h       # Hot-reload ABI v8 function table (IvoryCoreApi)
│   │   ├── ivory_asm_offsets.h    # C11 _Static_assert verified ASM/JIT struct offsets
│   │   ├── ivory_jit_x64.h        # Strict-W^X basic-block x86-64 JIT contract, arena & emitter
│   │   ├── emu_os.h, emu_io.h, emu_ipc.h  # Portable POSIX & Win32/MinGW-w64 shims
│   │   ├── ivory_keymap.h         # 9 switchable SLB keymap profiles
│   │   ├── ivory_script.h         # s7 Scheme machine config, hooks & action scheduler
│   │   ├── ivory_fep_tools.h      # Embedded FEPFS / SIMH .tap / MacIvory APM/HFS converter API
│   │   ├── ivory_serial_host.h    # Portable 7-channel SPSC serial host adapter (dev:, pty:, TCP/pipe/HDLC)
│   │   ├── ivory_snapshot.h       # Sparse .snap & COW checkpoint store
│   │   ├── ivory_disasm.h, ivory_sym_walk.h, ivory_bug_report.h  # Disasm, symbol walker, Bug Dump dir
│   │   ├── ivory_audio.h, ivory_framethrower.h, ivory_pv_host.h  # Console audio, FrameThrower, IVPV host FS/clipboard
│   │   └── ivory_ui*.h            # SDL3 overlay bridge, 4-window microui workbench, keymap pad, serial term, s7 Listener
│   ├── src/
│   │   ├── cpu/                   # core_api.c, cpu.c, cpu_decode.c, jit_x64_arena.c, cpu_arm64_loop.S, cpu_jit_x64*.c, isa_*.c, fpa_w3x64.c, mem.c, ivory_disasm.c, ivory_sym_walk.c
│   │   ├── merlin/                # merlin.c, merlin_io_board.c, block_overlay.c, esdi_dp8466.c, nvram_mk48t02.c, scsi_wd33c93.c, eth_82586.c, console_hw.c
│   │   ├── vme/                   # vme_bus.c, vme_univision.c, vme_ivpv.c, vme_ivfb.c
│   │   ├── ft/                    # vme_framethrower.c, ft_{vme_regs,scanout,asq_lle,asq_dp,asq_ipu,asq_jit_*,asq_arm64.S,dp_simd,fpu_34082,fpu_jit_x64.inc,avp,snapshot}.c
│   │   ├── net/                   # eth_slirp.c, eth_tap_linux.c, eth_tap_win.c, eth_chaos_udp.c, eth_mux.c, eth_pcap.c
│   │   ├── ui/                    # sdl_console.c, sdl_audio.c, keymap.c, ui_workbench.c, ui_wb_{menus,render,windows}.c, ui_{font_atlas,kbd_sheet,serial_term,repl}.c
│   │   └── shell/                 # main.c, main_{cli,machine}.c, core_loader.c, loader.c, snapshot.c, debug_ctl*.c, emu_ipc.c, emu_script*.c, prelude.scm, pv_rpc_host.c, serial_host.c, bug_report.c, video_in.c, fep_convert.c
│   ├── tests/                     # 27 C11 unit suites + fixtures/diag-prom.dump + e2e_suite.scm
│   ├── vendor/                    # microui 2.02 (MIT), s7 11.9 (0BSD)
│   ├── Makefile                   # Linux/macOS native (runtime/portable) & MinGW-w64 + Wine targets (41 C11 / 43 ARM64 CORE_OBJS)
│   └── xl1200.scm.example         # Sample s7 machine profile & custom actions
├── lisp/xl1200-emu/               # MIT-licensed Genera 8.3 XL1200-EMU system (10 files, 124 exports: IVPV & IVFB)
├── prom/                          # Clean-room XL1200 Boot PROM v1.2 (src/), IFEP 328 overlay SDK (overlays/), diagnostic PROM (diag/)
├── tools/
│   ├── ivasm/                     # Portable ANSI CL multi-arch assembler/disassembler (Ivory Rev 4/VLM/Alpha AXP + FrameThrower ASQ/FPU/AVP)
│   ├── gns/                       # Portable Common Lisp Genera Network Server framework (Chaosnet NCP, NFILE, RTAPE, HARDCOPY, SMTP)
│   ├── doc-convert/               # Symbolics .sab -> Markdown/Org/PDF CLI converter
│   └── doc-examiner/              # McCLIM 6-pane Symbolics Document Examiner desktop viewer
├── docs/
│   ├── emulator/                  # C11 emulator component specifications
│   ├── hardware-reference/        # 7-volume hardware reference (canonical header: emu/include/ivory_hw.h)
│   ├── archive/plans/             # Archived completed architectural plans (Hugo aliases keep old URLs live)
│   └── *.md                       # Architecture index, Boot PROM & ivasm manuals, Chaosnet wire protocols, TROUBLESHOOTING, guides
├── scripts/                       # Build, release, auto-install, snapshot-eval (xl1200-test-eval.sh), MCP server (xl1200-mcp.py), and debug helpers (see scripts/README.md)
├── .github/workflows/             # pages.yml (Hugo site), macos-ci.yml (macOS arm64 + x86_64 CI), release.yml (tag Release CI)
├── Makefile                       # Top-level entry point for all builds, tests, and Hugo dev server (`make help`)
└── flake.nix                      # Nix packages v0.13 (.#default, .#mcp, .#boot-prom, .#windows, .#linux-bundle, .#site; version from VERSION) & devShells
```

---

## 7. Build, Test & Development Workflow

### 7.1 Top-Level `Makefile` Entry Point
Run `make` (or `make help`) from the repository root to list every target. Outside a Nix shell, targets automatically wrap commands in `nix develop --command` when Nix is available (override with `USE_NIX=0` or `USE_NIX=1`):

```bash
make all                 # build emu/ (C11 emulator), prom/ (Boot PROM), and site/ (_site/)
make emu                 # build ivory-xl1200, libivory_core.so, ivory-fep-convert
make prom                # assemble Boot PROM v1.2 (custom-rom.dump + 115988/115989) & custom-diag.flod
make site                # build minified Hugo static website into _site/
make site-serve          # live-reloading Hugo dev server at http://127.0.0.1:1313/ (aliases: serve, dev)
make dist-all            # build all distribution bundles (linux, windows, linux-bundle, site, prom)
make test                # run emulator unit tests, ivasm SBCL suite, and human-prose lint
make test-e2e            # run puppet E2E suite (skips without ROM)
make test-win            # cross-compile Windows target and run Wine unit test suite
make test-ivasm          # run SBCL/ECL/CLISP, C<->CL golden & round-trip assembler suites
make check-human-prose   # verify balanced human-prose markers (set AGAINST=master for diff check)
make clean               # clean emu/, prom/, _site/, and dist/
```

### 7.2 Direct Component & Nix Commands
```bash
# Linux native build & full verification (27 unit suites + puppet E2E + s7 E2E)
nix develop --command make -C emu -j all
nix develop --command make -C emu test          # ROM-dependent tests SKIP (exit 77) without a ROM
nix develop --command make -C emu test-e2e
nix develop --command make -C emu ISA_MODE=portable clean all test

# Clean-room Boot PROM v1.2, IFEP 328 overlay, diagnostic PROM check & portable CL assembler tests
make -C prom clean prom overlay check-diag inspect
make -C tools/ivasm test-all

# Nix packaged builds (0.13.0 on nixpkgs/nixos-26.11; Windows via pkgsCross.mingw-msvcrt-x86_64)
nix build .#default
nix build .#boot-prom
nix build .#windows
nix build .#linux-bundle
nix build .#site

# Windows x86_64 cross-compile + Wine test suite
nix develop .#mingw --command make -C emu TARGET_OS=windows dist-win test-win test-e2e-win
```

### 7.3 CLI Quickstart
```bash
# GUI (starts powered off; open Machine Setup -> Save & Power On)
./emu/build/ivory-xl1200 --config emu/xl1200.scm

# GUI auto-started with split 2-chip Boot PROM (115988 auto-pairs 115989 sibling)
./emu/build/ivory-xl1200 --rom ivory-fep-roms/fep330/115988-e.bin --autostart

# Headless portable s7 E2E suite (authentic Boot PROM + SLB + COW checkpoint + CD-ROM)
./emu/build/ivory-xl1200 --headless --no-debug-sock \
  --rom ivory-fep-roms/fep330/rom.dump --script emu/tests/e2e_suite.scm

# Inspect, disassemble, profile, or hot-reload a running instance via debug IPC
python3 scripts/xl1200-ctl.py status
python3 scripts/xl1200-ctl.py bt-sym 16
python3 scripts/xl1200-ctl.py sample-sym 300 100 /tmp/genera.folded
python3 scripts/xl1200-ctl.py reload

# FEP disk, MacIvory APM/HFS converter & offline file injection toolkit
./emu/build/ivory-fep-convert --info disks/genera83.raw
./emu/build/ivory-fep-convert macivory-disk.img xl1200.raw
./emu/build/ivory-fep-convert --inject disks/my-fep.raw prom/build/custom-diag.flod CUSTOM-DIAG FLOD 1
```

### 7.4 Version Control & Worklogs
- Always pass `--no-pager` to Jujutsu (`jj status --no-pager`, `jj diff --no-pager`, `jj log --no-pager`).
- Record completed milestones in `.agents/worklog/<YYYY-MM-DDTHH-MM-SS.md>` and commit with `jj commit -m "..." --no-pager`.

---

## 8. Local-Only Reference Tree (`genera-original/`, Git-Ignored)

When a developer has local Genera 8.3 sources unpacked at `genera-original/sys.sct/`, the most frequently consulted canonical subsystems are:

| Domain | Local Path (`genera-original/sys.sct/...`) | Key Reference Files |
|---|---|---|
| Compiler & Disassembler | `i-compiler/`, `compiler/` | `disassemble.lisp`, `i-back-end.lisp`, `i-instruction-set.lisp` |
| Ivory & Merlin Hardware | `i-sys/` | `opdef.lisp`, `sysdef.lisp`, `sysdf1.lisp`, `io-register-definitions.lisp`, `configuration.lisp`, `interrupts.lisp`, `merlin-scsi-hardware.lisp`, `console.lisp`, `wired-console.lisp` |
| Traps & Debugger | `debugger/` | `itrap.lisp`, `itrap-dispatch.lisp`, `itrap-defs.lisp`, `error-table-expanders.lisp` |
| Serial & Networking | `serial/`, `network/` | `channel-defs.lisp`, `channels.lisp`, `chaos-ncp.lisp`, `distribution.lisp` |
| Storage, GC & System | `storage/`, `gc/`, `sys/`, `sys2/` | `storage.lisp`, `disk-definitions.lisp`, `disk-driver.lisp`, `igc.lisp`, `cold-load.lisp`, `istack.lisp` |
| Keyboards & Windowing | `x11/screen/`, `embedding/keyboards/`, `window/` | `keyboards.lisp`, `pc-keyboards.lisp`, `mac-kcap.lisp`, `bitmap-screen.lisp` |
| FEP Kernel & Overlays | `ifep/` | `i328-kernel.fep`, `i328-disk.flod`, `i328-loaders.flod`, `i328-lisp.flod` |

Additional local-only media (when present): `genera-original/worlds/genera_8_3.ilod`, `macivory/MacIvory_Virginal_9GB.img`, and `ivory-fep-roms/fep330/{115988-e.bin,115989-e.bin,rom.dump}`.

---

## 9. Implemented Status (`emu/`)

- [x] **Ivory Rev 4/4A CPU & FPA**: Full 40-bit tagged CPU, 256-entry macroinstruction ISA, fullword calls, `CDR-JUMP`, Rev 4/4A 2048-entry error-trap microstates, and Weitek W3x64 FPA.
- [x] **Multi-Architecture Execution & Hot-Reload Core**: Portable C11, strict-W^X basic-block x86-64 JIT (`~118–122 MIPS` on Genera 8.3 Boot+Load and Full GC), and ARMv8.0-A ASM (`arm64_asm`) inside stateless `libivory_core` (ABI v8, `41` C11 / `43` ARM64 `CORE_OBJS`, zero writable `.data`/`.bss`).
- [x] **Merlin-II Platform & Storage**: Sparse RAM expansion up to 776 MW (`Mem0..2`), `"IFEP prom"` split/combined ROM loader, 82C54 PIT, MK48T02 NVRAM/TOD, WD33C93A SCSI-2 (disks, sparse `.ovl` overlays, ISO-9660 & `.CUE`/`.BIN` CD-ROM, SIMH `.tap` tape), DP8466 ESDI controller, 1–3 multi-IO boards (with IO1/IO2 serial & Ethernet), SCN68562 DUSCC async/sync (COP/BOP/Loop) + SLB Console Ch. 2 + 7-channel `serial_host` (`dev:`, `pty:`, TCP/pipe/HDLC), 8237A DMAC, 1152×880 monochrome console, and authentic console beeper audio.
- [x] **Networking & Genera Network Server**: Intel 82586 Ethernet with `libslirp` NAT, Linux/Windows TAP, dynamic `libpcap`/Npcap, `eth_mux` EtherType splitter, and `CHUDP` (`cbridge`) Chaosnet UDP client (verified across IPv4/TCP, Chaosnet `0x0804`, and DECnet Phase IV `0x6003`), plus the portable Common Lisp Genera Network Server framework (`tools/gns/`).
- [x] **VMEbus, Multi-Head Color Graphics & Paravirtualization**: Shared VMEbus/VIC068 bridge (incl. VME slave buffer) supporting simultaneous SDL3 color windows for **Univision UDC-3400**, **Symbolics FrameThrower** (Photon Rev 2 1-board CCU / 4-board secondary, default accelerated 56-bit ASQ LLE with AVX2/NEON DP & strict-W^X ASQ/FPU JITs, opt-in TI `TMS34082` FPU, all 3 AVP boards with live SDL3 camera & TCP Y4M I/O), and **`IVPV`/`IVFB`** paravirtualization paired with `lisp/xl1200-emu/` (10 files, 124 exports).
- [x] **SDL3 + `microui` 4-Window Workbench & Tooling**: Powered-off GUI startup, PackBits-RLE 2× HiDPI antialiased Inter font & icon atlases, scaling & B&W CRT modes, tabbed display docking (`Dock as Tab` / `Pop Out`), 4 floating windows (`Machine Setup` with 4-bus ESDI/multi-IO tabs, `Net & Serial` tab & `Clone / Save As...`, `Serial Console`, `Keyboard Reference`, and upgraded `s7 Listener`), directory-based `Bug Dump`, Emacs-style `s7` API ownership (`prelude.scm` + `$CONFIG_DIR/action-scripts/*.scm`), unattended Genera 8.3 builders, fast snapshot-preload Lisp test harness (`scripts/xl1200-test-eval.sh`), sparse `.snap` v2 (`VME0`/`ESDI`/`XIO0`/`SEXT`) + COW rewind, live debug IPC (`xl1200-ctl.py`) with `s7` eval, multi-instance MCP server (`scripts/xl1200-mcp.py`), and `ivory-fep-convert`.
- [x] **Clean-Room Boot PROM v1.2, `ivasm` & Companion CL Tools**: Open-source `"IFEP prom"` (`prom/`, `19,075 B`, ESDI + SCSI `0..6` + ISO-9660 CD-ROM boot, interactive FEPFS formatter, full 88-key SLB decode, FrameThrower CCU support), IFEP 328 `.flod` overlay SDK, diagnostic PROM (`prom/diag/`), portable ANSI CL + native Genera 8.3 `tools/ivasm/` (Ivory Rev 4/VLM/Alpha AXP + `.vbin`/`.vlod`/`.ilod` + FrameThrower ASQ/TMS34082/Am2910A), `tools/doc-convert/`, and `tools/doc-examiner/`.
- [x] **Cross-Platform Builds & Verification**: Native Linux x86-64/ARM64, Windows MinGW-w64 + Wine & MSYS2 CI, macOS `arm64`/`x86_64` CI, and tag-triggered Release CI (`.github/workflows/release.yml`), with **27** unit test suites, 7-volume Hardware Reference, and 20 verified component datasheets.

---

## 10. Core ABI & VMEbus A32 Address Registry

Hot-reloadable `libivory_core.{so,dll}` maintains frozen struct sizes enforced by C11 `_Static_assert` in `emu/src/cpu/cpu.c` and `emu/AGENTS.md`:

| Struct | Frozen Size | Currently Available `_reserved` | Notes |
| :--- | :---: | :--- | :--- |
| **`IvoryCpu`** | `4096U` | `_reserved[248]` (`1,984 B`) | Keep all new state out-of-line or in `_reserved`. |
| **`IvoryMem`** | `32768U` | `_reserved[935]` (`7,480 B`) | `IvoryMemBanks *banks` + `code_map_epoch` allocated. |
| **`MerlinBoard`** | `278528U` | `_reserved[1035]` (`8,280 B`) | VME boards attach via heap-allocated `VmeBus *vme`. |

### Disjoint VMEbus A32 Address Windows

| VME A32 Byte Range | Direct Ivory PMA (`:shuffle :none`) | Owner Card |
| :--- | :--- | :--- |
| `0xFE00_0000 .. 0xFE00_03FF` (`1 KiB`) | `0xCF80_0000 .. 0xCF80_00FF` (`direct_am.addr = 3`) | `IVPV` Paravirtual Control / Idle / Mouse / RPC |
| `0xF800_0000 .. 0xFA00_FFFF` (`32 MiB` + `64 KiB` ctrl) | `0xCE00_0000 .. 0xCE80_3FFF` (`direct_am.addr = 3`) | Decoupled `IVFB` Linear Color Card (Heads 1–4) |
| `0x9000_0000 .. 0x90FF_FFFF` (`16 MiB`) | Direct window (`direct_am.addr = 2`) | Univision UDC-3400 Color Board |
| `0x2000_0000 .. 0x3FFF_FFFF` (dual-head, sys 8) or `0x0000_0000 .. 0x1FFF_FFFF` (`--color-primary` CCU, sys 0) | Direct window (`direct_am.addr = 0`) | Symbolics FrameThrower (Photon + AVP, dynamic `16..128 MW` via `MAIN-CONTROL.SYSTEM-SIZE`) |

---

## 11. Platform Verification Standards (Anti-Cheating Invariant)

1. **Authentic Binaries Only**: All platform and E2E verification (`test_e2e_puppet.sh`, `e2e_suite.scm`) must load and execute genuine user-supplied firmware (`115988`+`115989` / `rom.dump`, authentic FEP kernels, `.ilod` worlds). Never inject synthetic bootloaders, fake FEP prompts, or trampoline patches.
2. **Real Guest Progression**: Assert genuine `instr_count` / `cycle_count` advancement, authentic PC/SP/FP/LP trajectories, real monochrome VRAM hashes, and authentic SCSI/serial/Ethernet DMA transactions.
3. **Unit-Test Boundary**: Hand-assembled instruction sequences are permitted strictly in narrow single-instruction / memory unit tests (`emu/tests/test_{isa_ops,cpu_core,mem}.c`), never in integration or platform suites.
