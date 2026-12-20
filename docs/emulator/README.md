# Symbolics XL1200 Emulator (`emu/`)

The `emu/` subsystem is a from-scratch C11 (plus optional x86-64-v3 AVX2/ASM and strict-W^X basic-block JIT) implementation of the Symbolics XL1200 Lisp Machine workstation: 40-bit tagged Ivory Rev 4 CPU, W3x64 floating-point accelerator, sparse multi-bank RAM expansion up to 776 MW, Merlin-II VMEbus/memory controller, monochrome console framebuffer & SDL3 console beeper, VMEbus expansion cards (Univision UDC-3400, Symbolics FrameThrower, `IVPV` paravirtual board, `IVFB` linear color card), WD33C93A SCSI-2 host adapter, Intel 82586 Ethernet, MK48T02 NVRAM/RTC, Signetics SCN68562 DUSCC dual serial UARTs (+ Intel 8237A DMAC), and an SDL3 + `microui` + `s7` Scheme workstation shell.

---

## Architecture Overview

`ivory-xl1200` strictly separates the **Host Shell** (OS threads, SDL3 display, `microui` workbench, `s7` Scheme runtime, file/socket/named-pipe I/O, snapshots, SLIRP/TAP networking) from the **Hardware Core** (`libivory_core.so` / `libivory_core.dll`) across the versioned C ABI (`IVORY_CORE_ABI_VERSION = 6` in [ivory_core_api.h](../../emu/include/ivory_core_api.h)). Core object files (`core/*.o`) carry zero writable static `.data`/`.bss` state so the hardware engine is hot-reloadable live via `--core-so`, the `Debug -> Hot-Reload Core` menu action, or the `reload` debug command.

In continuous interactive and `--puppet` execution, the Host Shell runs a strict **2-thread runtime** (`emu/src/shell/main.c`):

- **Main Thread**: owns SDL3 window/renderer, keyboard/mouse events, `microui` UI workbench overlays, native SDL3 file dialogs, `s7` Scheme config/REPL/action coroutine scheduler, `debug_ctl` IPC polling, and host serial polling.
- **Emulation Thread (`emu_thread`)**: holds `EmuRuntime.state_mu` while stepping the CPU in bounded slices (`IvoryCoreApi`), wakes on `EmuRuntime.wake_cv` on input/debug events, and pauses cleanly when `ctl_waiters > 0` or `dbg->paused` is set.

```mermaid
flowchart TD
    subgraph Host["Host Shell Binary (ivory-xl1200 / ivory-xl1200.exe)"]
        MAIN["main.c (CLI, 2-Thread EmuRuntime, Lifecycle)"]
        SDL["sdl_console.c + sdl_audio.c + keymap.c (SDL3 Multi-Head, LED Bezel, Beeper, Y4M/WAV)"]
        UI["ui_workbench.c + vendor/microui (Top Menu Bar, 6 Floating Windows)"]
        S7["emu_script.c + vendor/s7 (define-machine, Actions, call/cc Scheduler)"]
        DBG["debug_ctl.c + emu_ipc.c + ivory_disasm.c + ivory_sym_walk.c + bug_report.c"]
        SNAP["snapshot.c (COW Checkpoints, Input Replay, Sparse .snap v2)"]
        NETSER["eth_slirp.c / eth_tap_linux.c + serial_host.c + pv_rpc_host.c (Host Backends)"]
        LOAD["loader.c + fep_convert.c + core_loader.c (PROM/IFEP Load, ABI v6 Loader)"]
    end

    ABI["Versioned ABI v6 Boundary (ivory_core_get_api -> IvoryCoreApi)"]

    subgraph Core["Hot-Reloadable Hardware Core (libivory_core.so / libivory_core.dll — 31 CORE_OBJS)"]
        CPU["cpu.c + cpu_decode.c (Ivory Rev 4 Loop, 512x4 Dcache, Split I-TLB, Superinsns)"]
        ACCEL["cpu_v3_avx2.c + cpu_zen4_loop.S + cpu_jit_x64*.c (x86-64-v3 AVX2/ASM + W^X JIT)"]
        ISA["isa_stack.c, isa_arith.c, isa_lisp.c, isa_call.c, isa_sys.c, fpa_w3x64.c"]
        MEM["mem.c (Sparse RAM <= 776 MW, Boot PROM, VRAM, Zone 31, Inlined Scalar PHT, Watchpoints)"]
        MERLIN["merlin.c + nvram_mk48t02.c + console_hw.c (Merlin-II Bus, RTC, VRAM/SLB)"]
        VME["vme_bus.c + vme_univision.c + vme_framethrower.c / ft_*.c + vme_ivpv.c + vme_ivfb.c"]
        SCSI["scsi_wd33c93.c + eth_82586.c (WD33C93A SCSI-2, Intel 82586 NIC)"]
    end

    MAIN --> SDL
    MAIN --> UI
    MAIN --> S7
    MAIN --> DBG
    MAIN --> SNAP
    MAIN --> NETSER
    MAIN --> LOAD
    LOAD -->|dlopen / LoadLibrary| ABI
    MAIN -->|IvoryCoreApi calls| ABI
    ABI --> CPU
    ABI --> MERLIN
    CPU --> ACCEL
    CPU --> ISA
    CPU --> MEM
    MERLIN --> VME
    MERLIN --> SCSI
    MERLIN --> MEM
```

---

## Documentation Index

### Emulator Subsystem Guides
- **[Core CPU, ISA & Acceleration](core-and-acceleration.md)** — `IvoryCpu`, `IvoryMem` (incl. sparse RAM expansion up to 776 MW), 512×4 `IvoryDcache` & split I/D Map Cache, 13 decode-time superinstructions, W3x64 FPA, inlined scalar PHT/Zone 31 paging, runtime x86-64-v3 AVX2/ASM & strict-W^X basic-block JIT (`IVORY_ACCEL`), and the versioned `libivory_core` ABI v6 (`CORE_OBJS = 31`).
- **[Peripherals, Buses & Host Backends](peripherals-and-backends.md)** — Merlin-II bus & interrupts, MK48T02 NVRAM/RTC, monochrome console hardware & SDL3 console beeper (`sdl_audio.c`), shared VMEbus (`vme_bus.c`) & expansion cards (Univision UDC-3400, Symbolics FrameThrower, `IVPV` + `pv_rpc_host.c`, `IVFB`), WD33C93A SCSI-2 (disk/CD-ROM/tape + QCOW-style sparse overlay), Intel 82586 NIC + SLIRP/TAP/packet backends, Signetics SCN68562 DUSCC dual serial UARTs (+ Intel 8237A DMAC) & host `script`/`tcp-listen`/`tcp`/`pipe`/`file` bridges, and IFEP/EPROM image conversion.
- **[GUI, Scripting, Debug IPC & Snapshots](gui-scripting-and-debug.md)** — 2-thread host runtime (`emu_os.h`, `emu_io.h`, `emu_ipc.h`), SDL3 multi-head console, Wayland→X11 fallback & LED strip, `microui` workbench windows & file dialogs, `s7` Scheme machine config & cooperative `call/cc` scheduler, live `debug_ctl` IPC, `Bug Dump`, COW checkpoints, time-travel rewind/replay, and sparse `.snap` v2 (`EBNK`/`VME0`) persistence.

### Related Repository References
- **[Engineering Roadmap](../ROADMAP.md)** — Completed milestones (`cpu-acceleration-plan.md`, `gui-scripting-windows-plan.md`, `debugger-profiler-plan.md`, `assembler-disassembler-plan.md`, `custom-boot-prom-plan.md`, `memory-expansion-plan.md`, `vme-bus-plan.md`, `audio-plan.md`, `genera-pv.md`, `color-graphics-plan.md`, `genera-autoinstall-plan.md`) and remaining next-phase plans (`networking-chaosnet-plan.md`, `platforms-and-ci-plan.md`, `multithreaded-io-plan.md`).
- **[Clean-Room XL1200 Boot PROM & Overlays](../custom-boot-prom.md)** — Open-source `"IFEP prom"` (`v330`) firmware (`prom/`, 3s interruptible SCSI `0..6` boot menu, framebuffer console) and `custom-diag.flod`.
- **[Ivory Assembler & Disassembler](../ivory-assembler.md)** — Portable ANSI CL `tools/ivasm/` (`SBCL`/`ECL`/`CLISP`), canonical S-expression syntax shared with `ivory_disasm.c`, and container formats.
- **[Troubleshooting & Live Debug Guide](../TROUBLESHOOTING.md)** — Beta-tester `Bug Dump` workflow, `scripts/xl1200-ctl.py`, `sample-sym` flamegraphs, and triage playbook.
- **[Developer Guide](../DEVELOPER_GUIDE.md)** — Master hardware/Genera bringup reference and reverse-engineering invariants.
- **[Hardware Reference](../hardware-reference/README.md)** — Hardware specification (`01` through `07` + `ivory_hw.h`) and **[FrameThrower Architecture & Pipelines](../framethrower-architecture-and-pipelines.md)**.
- **[Genera Chaosnet Wire Protocols & Site Bootstrap](../chaosnet-protocols-and-site-bootstrap.md)** — Wire-level Chaosnet packet/routing/NFILE protocol reference and Genera site bringup.
- **[Keyboard Reference](../KEYBOARD_REFERENCE.md)** — Symbolics SLB scancodes and host keymap profiles.
- **[GUI, Scripting & Windows Plan](../plans/gui-scripting-windows-plan.md)** — Completed implementation specification (Phase 1–4).

---

## Module Inventory

### Hardware Core (`emu/src/` -> `CORE_SRCS` (22 C) + `FT_CORE_SRCS` (8 C) + `CORE_ASM_OBJS` (1 ASM) = 31 `CORE_OBJS`)
| File | Role |
| :--- | :--- |
| [cpu.c](../../emu/src/cpu/cpu.c) | CPU reset (`ivory_cpu_reset` to `entry_vma`, e.g., `0xF8007162` for `"IFEP prom"` v330), C threaded loop, stack cache, traps, non-MMIO sync gating, selective `0016`/`0017` oldspace invalidation, Mode-0 timer horizon, `AVX2_ASM` / `JIT_X64` dispatch (`sizeof(IvoryCpu) == 4096`) |
| [cpu_decode.c](../../emu/src/cpu/cpu_decode.c) | 512×4-way (2,048-page) `IvoryDcache`, embedded split `ic_map_cache`, 40-bit/18-bit scalar decode, `TT_FLAG` oldspace fullwords, Wave 3.2 specialized handlers (`272..282`), 13 decode-time superinstructions (`283..295`) |
| [cpu_v3_avx2.c](../../emu/src/cpu/cpu_v3_avx2.c) | Isolated x86-64-v3 leaf TU (`-mavx2 -mbmi -mbmi2 -mlzcnt -mpopcnt -mmovbe`, `-fno-lto` on ELF): baseline-pinned `CPUID`/`XGETBV` dispatch (`ivory_host_select_tier()`, `IVORY_ACCEL`) and 2.8× AVX2 `vpshufb` page decoder |
| [cpu_zen4_loop.S](../../emu/src/cpu/cpu_zen4_loop.S) | OS-independent SysV/Win64 pure-GPR x86-64-v3 (`BMI1`/`BMI2`, zero SIMD) threaded fast-path dispatch loop (`ISA_MODE=runtime\|native`, compiled when `ASM_ENABLED=1`) |
| [cpu_jit_x64_stubs.c](../../emu/src/cpu/cpu_jit_x64_stubs.c) | Baseline-compiled strict-W^X `128 MiB` JIT arena (`2 MiB` THP slabs on Linux / `64 KiB` chunks on Windows), `64 KiB` shared RX stub table, `jit_l0[2048]`, and out-of-line pure-GPR stubs |
| [cpu_jit_x64.c](../../emu/src/cpu/cpu_jit_x64.c) | Baseline-compiled 3-pass whole-page basic-block x86-64-v3 JIT compiler and execution driver (`IVORY_ACCEL_JIT_X64 = 5`, demand compile at `hit_count == 32`, dynamic leaders, block/pair fusion) |
| [asm_abi.h](../../emu/src/cpu/asm_abi.h) | Portable SysV AMD64 vs Windows x64 register calling-convention macros for `cpu_zen4_loop.S` |
| [isa_stack.c](../../emu/src/cpu/isa_stack.c) | Stack/FP/LP/TOS push-pop, `%instance-ref`, car/cdr/rplaca/rplacd, block & array helpers |
| [isa_arith.c](../../emu/src/cpu/isa_arith.c) | Fixnum/double arithmetic, ALU condition evaluations, bitfields (`ldb`/`dpb`), logical shifts |
| [isa_lisp.c](../../emu/src/cpu/isa_lisp.c) | Type predicates, equality (`eq`/`eql`), GC/forwarding checks, `%allocate-*` primitives |
| [isa_call.c](../../emu/src/cpu/isa_call.c) | `StartCall` (`0o50..0o57`), `FinishCall*`, `Return*`, lexical closures, generic/message dispatch |
| [isa_sys.c](../../emu/src/cpu/isa_sys.c) | Internal register R/W (`%register-*`), PHT & map-cache instructions, `%halt`, traps, NMI (`0o5101`) |
| [fpa_w3x64.c](../../emu/src/cpu/fpa_w3x64.c) | Weitek W3x64 floating-point accelerator model & IEEE-754 single/double execution |
| [mem.c](../../emu/src/cpu/mem.c) | Sparse multi-bank physical RAM (up to 776 MW across Main + Mem0..2), Boot PROM (`64 KW`), Boot Comm Area, I/O SRAM, VRAM, PHT lookup, write watchpoints |
| [merlin.c](../../emu/src/merlin/merlin.c) | Merlin-II motherboard registers, VMEbus I/O map, PIT/microsecond timers, interrupt controller, LEDs, idle detection |
| [vme_bus.c](../../emu/src/vme/vme_bus.c) | Shared Merlin-II VMEbus & Cypress VIC068 bridge (8-slot `VmeDeviceOps`, direct/polled windows, 4 shuffle modes, BERR, IRQ/IACK, `VME0` snapshots) |
| [vme_ivpv.c](../../emu/src/vme/vme_ivpv.c) | Paravirtual `IVPV` VME A32 card (`0xFE000000`): idle yield, uncaptured multi-head mouse + IRQ4, VMA-page RPC, `HOST:` DMA, clipboard/time |
| [vme_ivfb.c](../../emu/src/vme/vme_ivfb.c) | Decoupled `IVFB` linear color VME A32 card (`0xF8000000`, heads `1..4`, 8-bpp CLUT & 32-bpp truecolor, 32×32 ARGB32 cursor) |
| [vme_univision.c](../../emu/src/vme/vme_univision.c) | Univision UDC-3400 VME color graphics board (3× Bt458 RAMDACs, full Intel 82786 GP/DP, 60 Hz VBLANK/IRQ/IACK) |
| [vme_framethrower.c](../../emu/src/ft/vme_framethrower.c) | Symbolics FrameThrower VMEbus bus decode, 512 MiB Photon Rev 2 mode segments, 1/4-board topology (`--framethrower-boards`), BIT scanout, mode latch (`auto`/`hle`/`lle`), side-effect-free `.peek`, and `.on_rebind` |
| [ft_hle.c](../../emu/src/ft/ft_hle.c) | FrameThrower 41-opcode `*MAIN-QUEUE*` Command-Queue HLE (incl. P3 `INTERBOARD-TEST*`/`INTERBOARD-MOVE`, stock microcode checksum fast path) |
| [ft_asq_lle.c](../../emu/src/ft/ft_asq_lle.c) | FrameThrower 56-bit ASQ LLE engine (independent per-board Weitek `XL-8136`/`XL-8137` + `PHOTON ASQ` ASIC + 8× `L1A3686` DPs + native planar 8 MiB/board VRAM + transposed `[slot][8]` DP FIFOs + pre-cached DP contexts + P3 interboard FIFOs + per-scanline `EXT1` sync + idle-park fast-forward + opportunistic 4-board lockstep + `--framethrower-strict` hazard reporting) |
| [ft_asq_jit_x64.c](../../emu/src/ft/ft_asq_jit_x64.c) | Baseline-compiled strict-W^X x86-64 superblock/trace JIT for 56-bit ASQ microcode (4 MiB per-card arena, shared across identical-hash boards, SysV & Win64 ABI, portable no-op fallback) with runtime-gated inline 256-bit EVEX (`AVX-512VL`/`DQ`/`BW`/`VBMI2`) DP CAS-write, 2 KiB 256-entry `vpternlogd` ALU stub table, `vpshldvd` funnel shift, and P3 pixel-path stubs |
| [ft_dp_simd.c](../../emu/src/ft/ft_dp_simd.c) | Isolated x86-64-v3 AVX2 leaf TU (`-mavx2 ... -fno-lto`) + baseline CPUID/XGETBV probe (`ft_dp_detect_avx2`) and portable C11 fallbacks for 8-plane DP ALU+mask merge, 64→32 funnel shift, and 32-pixel 8×8 planar↔chunky transpose |
| [ft_fpu_34082.c](../../emu/src/ft/ft_fpu_34082.c) | Opt-in Texas Instruments `TMS34082` 64-bit Floating-Point Graphics Processor (`--framethrower-fpu`, 4096-entry decoded uop cache, flat register file, normal/zero IEEE fast path, plus included [ft_fpu_jit_x64.inc](../../emu/src/ft/ft_fpu_jit_x64.inc) strict-W^X baseline SSE2 + runtime-gated 22-register volatile EVEX `AVX-512VL`/`DQ` + `vfpclassss`/`sd` JIT) |
| [ft_snapshot.c](../../emu/src/ft/ft_snapshot.c) | FrameThrower `VFT0` v3 tagged snapshots (with read-only v2 de-interleaving upgrade + Pass-1 dry-run validation) and opaque `IvoryCheckpoint` (`Ctrl+F5`) COW rewind bridge |
| [ft_internal.h](../../emu/src/ft/ft_internal.h) | Internal FrameThrower LLE/HLE/FPU/snapshot shared state structs and helpers (`PhotonBoard`, `PhotonAsq`, `PhotonDp`, `PhotonFpu`) |
| [nvram_mk48t02.c](../../emu/src/merlin/nvram_mk48t02.c) | SGS-Thomson MK48T02 2 KiB battery-backed NVRAM/RTC, serial/ID EEPROM formatting, historical RTC offset |
| [scsi_wd33c93.c](../../emu/src/merlin/scsi_wd33c93.c) | WD33C93 SBIC SCSI-2 controller, target backing (disk, ISO/raw CD-ROM, QIC/DAT tape), sparse COW write overlay |
| [eth_82586.c](../../emu/src/merlin/eth_82586.c) | Intel 82586 LAN coprocessor DMA ring (`SCP`/`ISCP`/`SCB`/`CB`/`RFA`), TX/RX callbacks |
| [console_hw.c](../../emu/src/merlin/console_hw.c) | XL1200 `1152x880` 1-bit VRAM, mouse/cursor registers, SLB keyboard FIFO, dual serial UART TX/RX rings, console audio transition hooks |
| [core_api.c](../../emu/src/cpu/core_api.c) | `ivory_core_get_api()` table export (`IVORY_CORE_ABI_VERSION = 6`), zero static globals in core objects |

### Host Shell & Utilities (`emu/src/` -> `SHELL_SRCS` & CLI tools)
| File | Role |
| :--- | :--- |
| [main.c](../../emu/src/shell/main.c) | CLI parser (`EmuCliConfig`), 2-thread `EmuRuntime` coordinator, headless/step/puppet/GUI startup |
| [core_loader.c](../../emu/src/shell/core_loader.c) | Dynamic shared-library loader (`dlopen` / `LoadLibraryA`) & ABI v6 validation (incl. `ft_ctx_version`/`ft_ctx_size` pre-unload guard) for `libivory_core` |
| [loader.c](../../emu/src/shell/loader.c) | 5-byte EPROM split/combined loader (`115988` + `115989` or `rom.dump`), IFEP `.fep`/`.flod` installer |
| [fep_convert.c](../../emu/src/shell/fep_convert.c) | Dual-use IFEP/EPROM toolkit (`fep_convert_lib.o` + standalone `ivory-fep-convert` CLI): unpack, inspect, create, `--extract`/`--inject`, MacIvory raw/APM/HFS multi-volume conversion |
| [sdl_console.c](../../emu/src/ui/sdl_console.c) | SDL3 multi-head windows/renderers (with Wayland→X11 & software fallback), VRAM overscan crop (`:trim` / `:full`), passive LED bezel, `--color-primary` CCU, mouse capture, async `.y4m` recorder |
| [sdl_audio.c](../../emu/src/ui/sdl_audio.c) | Authentic XL1200 console beeper (`VIDEO_CTRL<3:4>` + SLB `0x92` attenuation) via SDL3 48 kHz audio + virtual-clock `.wav` sidecar |
| [pv_rpc_host.c](../../emu/src/shell/pv_rpc_host.c) | Host-side `IVPV` RPC dispatcher, `--pv-rpc-socket` external sidecar proxy, path-jailed `HOST:` DMA filesystem, and SDL3 clipboard bridge |
| [keymap.c](../../emu/src/ui/keymap.c) | Multi-profile host-to-Symbolics SLB translator (`9` built-in keyboard profiles, oneshot ASCII modifiers) |
| [ui_workbench.c](../../emu/src/ui/ui_workbench.c) | `microui` top menu bar (`28 px`), 6 floating workbench windows (incl. 4-tab symbolic `Debug & Snapshots` & `Video Recording`), SDL3 native file dialogs, focus/capture arbitration |
| [ivory_disasm.c](../../emu/src/cpu/ivory_disasm.c) | 40-bit Ivory Rev 4/4A disassembler (`human` and canonical Lisp S-expression output shared with `tools/ivasm/`) |
| [ivory_sym_walk.c](../../emu/src/cpu/ivory_sym_walk.c) | Read-only Genera symbol, function-header, stack-backtrace, object-summary, and trap-context walker |
| [bug_report.c](../../emu/src/shell/bug_report.c) | PKZIP + RFC 1951 DEFLATE single-button beta-tester diagnostic archiver (`Bug Dump`) with symbolic PC disasm, backtraces, `screen.ppm`, and `color-screen.ppm` |
| [emu_script.c](../../emu/src/shell/emu_script.c) | Embedded `s7` Scheme runtime: `(define-machine ...)` parser, surgical config saver, `(define-action ...)`, `call/cc` scheduler |
| [debug_ctl.c](../../emu/src/shell/debug_ctl.c) | Line-oriented debug/puppet protocol (`AF_UNIX` / Named Pipe / TCP / `--puppet`), breakpoints, `disasm`/`bt-sym`/`inspect`/`trap-info`/`sample-sym`, screenshot dump |
| [emu_ipc.c](../../emu/src/shell/emu_ipc.c) | Portable non-blocking local socket / Win32 Named Pipe (`CreateNamedPipeA`) / dual-stack TCP server |
| [snapshot.c](../../emu/src/shell/snapshot.c) | COW 256-word dirty-page checkpoints (`IvoryCheckpointStore`), deterministic input log/replay, sparse `.snap` v2 I/O (`EBNK` expansion banks + `VME0` card state) |
| [serial_host.c](../../emu/src/shell/serial_host.c) | Non-blocking host serial backends (`none`, `script`, `tcp-listen:<[a]:port>`, `tcp:<[a]:port>`, `pipe:<name_or_path>`, `file:<path>`) |
| [eth_slirp.c](../../emu/src/net/eth_slirp.c) | Userspace NAT networking backend (`libslirp`) with guest CIDR & host port-forwarding |
| [eth_tap_linux.c](../../emu/src/net/eth_tap_linux.c) | Linux TAP (`IFF_TAP`) / AF_PACKET (`--eth-veth`) raw L2 bridge (stubbed cleanly on non-Linux hosts) |

### Headers (`emu/include/`) & Vendored Libraries (`emu/vendor/`)
| Path | Purpose |
| :--- | :--- |
| [ivory_core_api.h](../../emu/include/ivory_core_api.h) | Versioned `IvoryCoreApi` function table (`IVORY_CORE_ABI_VERSION = 6U`) & `IvoryCoreLoader` |
| [ivory_emu.h](../../emu/include/ivory_emu.h) | Core struct definitions (`IvoryCpu`, `IvoryMem`, `MerlinBoard`, `Xl1200Console`, `Wd33c93Scsi`, `Eth82586`) |
| [ivory_asm_offsets.h](../../emu/include/ivory_asm_offsets.h) | Shared C / x86-64 ASM & JIT offsets verified via `_Static_assert` in `cpu.c` (`IvoryCpu == 4096`, `MerlinBoard == 278528`, `IvoryAsmLoopCtx == 112`) |
| [ivory_jit_x64.h](../../emu/include/ivory_jit_x64.h) | W^X basic-block x86-64 JIT contract (`128 MiB` arena, `64 KiB` stubs, `jit_l0[2048]`, `IvoryJitLoopCtx == 136`, x86-64 emitter helpers) |
| [ivory_hw.h](../../emu/include/ivory_hw.h) | Shared XL1200/Merlin-II address, register, CSR, opcode, and DTP tag constants |
| [ivory_fep_tools.h](../../emu/include/ivory_fep_tools.h) | Programmatic IFEP inspection/creation/extraction API consumed by `fep_convert.c` and `emu_script.c` |
| [ivory_keymap.h](../../emu/include/ivory_keymap.h) | `IvoryKeymapId` enum (`IVORY_KEYMAP_COUNT = 9`), `IvoryKeymapInfo`, SLB key event emitter types |
| [ivory_serial_host.h](../../emu/include/ivory_serial_host.h) | `Xl1200SerialHost` backend configuration and polling API |
| [ivory_script.h](../../emu/include/ivory_script.h) | `EmuMachineConfig`, `EmuScriptAction`, `EmuScriptHost`, and `emu_script_*` lifecycle/API |
| [ivory_ui.h](../../emu/include/ivory_ui.h) | `XL1200_TOP_MENUBAR_HEIGHT` (`28`), `Xl1200UiOverlay` hook struct, `Xl1200PvMouseSink`, `UiWorkbenchHost`, `UiWorkbenchTestState` |
| [ui_font_atlas.h](../../emu/include/ui_font_atlas.h) | Embedded antialiased proportional bitmap font atlas (`15 px` Normal and `18 px` Large UI Font) for `microui` |
| [ivory_disasm.h](../../emu/include/ivory_disasm.h) | 40-bit Ivory Rev 4/4A disassembler API (`IVORY_DISASM_HUMAN`, `IVORY_DISASM_LISP`) |
| [ivory_sym_walk.h](../../emu/include/ivory_sym_walk.h) | Read-only Genera symbol/function/backtrace/object/trap inspection API |
| [ivory_bug_report.h](../../emu/include/ivory_bug_report.h) | `IvoryBugReportParams`, `ivory_bug_report_default_filename()`, `ivory_bug_report_save_zip()` |
| [ivory_audio.h](../../emu/include/ivory_audio.h) | XL1200 console beeper SDL3 audio & `.wav` sidecar API |
| [ivory_framethrower.h](../../emu/include/ivory_framethrower.h) | Symbolics FrameThrower Photon Rev 2 VME device, `FrameThrowerConfig` (`auto`/`hle`/`lle`, `--framethrower-fpu`, `--framethrower-strict`), ASQ LLE/HLE/FPU, and COW snapshot interface |
| [ivory_pv_host.h](../../emu/include/ivory_pv_host.h) | Host-side `IVPV` RPC sidecar proxy, `HOST:` DMA filesystem & clipboard interface |
| [ivory_snapshot.h](../../emu/include/ivory_snapshot.h) | `IVORY_SNAP_MAGIC` (`"IVRY"`), `IvoryInputEvent`, `IvoryCheckpoint`, `IvoryCheckpointStore` |
| [emu_os.h](../../emu/include/emu_os.h) | Cross-platform mutex, condvar, thread, monotonic ns timer, aligned alloc, mlock, `dlopen`/`LoadLibraryA` helpers |
| [emu_io.h](../../emu/include/emu_io.h) | Portable 64-bit `fopen`/`fseek64`/`ftell64`/`ftruncate64`, `pread`/`pwrite` (`OVERLAPPED` on Win32), atomic replace |
| [emu_ipc.h](../../emu/include/emu_ipc.h) | `EmuEndpoint`, `EmuLocalServer`, `EmuTcpListener` portable non-blocking server/client primitives |
| [emu/vendor/s7/](../../emu/vendor/s7/README.md) | Embedded `s7` Scheme 11.9 (`0-BSD`, MIT-compatible), compiled with `-DWITH_MAIN=0 -DWITH_C_LOADER=0 -DDISABLE_DEPRECATED=1` + Win32 MinGW patch |
| [emu/vendor/microui/](../../emu/vendor/microui/README.md) | Embedded `rxi/microui` v2.02 (`MIT`), immediate-mode UI rendered via SDL3 texture atlas |

---

## Build, Packaging & CI Matrix

All emulator targets live in [emu/Makefile](../../emu/Makefile) and [flake.nix](../../flake.nix). Build outputs go under `emu/build/` (`TARGET_OS=native`) or `emu/build-win/` (`TARGET_OS=windows`).

### Native Linux Builds (`emu/Makefile`)
```bash
# Default build: emu/build/{ivory-xl1200,libivory_core.so,ivory-fep-convert} (ISA_MODE=runtime)
nix develop --command make -C emu -j all

# Force portable C11-only core (no x86-64-v3 AVX2/ASM/JIT fast paths)
nix develop --command make -C emu -j all ISA_MODE=portable

# Force compile-time -march=native core
nix develop --command make -C emu -j all ISA_MODE=native
```

| Makefile Variable | Default | Options | Notes |
| :--- | :--- | :--- | :--- |
| `TARGET_OS` | `native` | `native`, `windows` | Auto-switches compiler (`cc`/`gcc` vs `x86_64-w64-mingw32-gcc`), `build/` vs `build-win/`, `.so`/`.dll`, Win32 libs, assembly SysV vs Win64 ABI |
| `ISA_MODE` | `runtime` (`portable` on Darwin x86_64) | `runtime`, `portable`, `native` | `runtime` compiles `cpu_v3_avx2.c` (`-mavx2 -mbmi -mbmi2 -mlzcnt -mpopcnt -mmovbe`, `-fno-lto` on ELF), `cpu_zen4_loop.S`, and `cpu_jit_x64*.c`, selecting `JIT_X64`/`AVX2_ASM`/`PORTABLE64` via `CPUID`/`XGETBV`; `portable` disables ASM/AVX2/JIT |
| `SLIRP` (`pkg-config`) | auto | `pkg-config slirp` | Auto-detected via `$(PKG_CONFIG) --libs slirp`; enables `-DHAVE_LIBSLIRP=1` when `libslirp` + `glib-2.0` are present |

Core ABI and hot-reload invariants are enforced at compile and load time:
- C11 `_Static_assert` checks in `cpu.c`, `test_cpu_core.c`, and `test_console.c` verify ABI struct sizes (`sizeof(IvoryCpu) == 4096U`, `sizeof(IvoryMem) == 32768U`, `sizeof(MerlinBoard) == 278528U`, `sizeof(IvoryDecodedSlot) == 8U`, `sizeof(IvoryAsmLoopCtx) == 112U`) and `offsetof` parity with [ivory_asm_offsets.h](../../emu/include/ivory_asm_offsets.h).
- `IvoryCoreApi` runtime validation in [core_loader.c](../../emu/src/shell/core_loader.c) checks `abi_version == 6U`, `struct_size`, `cpu_size`, `mem_size`, `board_size`, and FrameThrower `ft_ctx_version`/`ft_ctx_size` on `dlopen`/`LoadLibraryA` reload; core objects (`core/*.o`) must keep zero writable `.data`/`.bss` state per [emu/AGENTS.md](../../emu/AGENTS.md).

### Windows Cross-Compile & Wine 11 CI
The `.#mingw` Nix devShell (`flake.nix`) cross-compiles the full emulator (`SDL3`, `libslirp`, `glib`, `s7`, `microui`, Win64-ABI `cpu_zen4_loop.S`, Windows sockets/named pipes) and runs both unit tests and the Scheme E2E suite under Wine 11:

```bash
# Cross-compile ivory-xl1200.exe, libivory_core.dll, ivory-fep-convert.exe + bundled DLLs in emu/build-win/dist/
nix develop .#mingw --command make -C emu -j all dist-win TARGET_OS=windows

# Run all 23 Windows unit test executables under Wine
nix develop .#mingw --command make -C emu test-win TARGET_OS=windows

# Run the portable s7 Scheme E2E suite against build-win/ivory-xl1200.exe under Wine
nix develop .#mingw --command make -C emu test-e2e-win TARGET_OS=windows
```

`dist-win` assembles `emu/build-win/dist/` containing `ivory-xl1200.exe`, `libivory_core.dll`, `ivory-fep-convert.exe`, `xl1200.scm.example`, and transitive runtime DLLs resolved via `x86_64-w64-mingw32-objdump` (`SDL3.dll`, `libslirp*.dll`, `libglib-2.0*.dll`, `libwinpthread-1.dll`, `libgcc_s_seh-1.dll`, etc.).

### Nix Packages (`flake.nix`, v0.12.3 / `0.12.3`) & GitHub Actions CI
`flake.nix` scopes `emuSrc` to `./emu` so documentation edits do not needlessly invalidate C builds (use `./scripts/build.sh linux|windows|linux-bundle|site` locally when working with uncommitted changes):
- `nix build .#default` — builds native Linux `ivory-xl1200`, `libivory_core.so`, and `ivory-fep-convert`.
- `nix build .#boot-prom` — assembles the clean-room Boot PROM v1.1 (`custom-rom.dump`, split `115988`/`115989`, `custom-diag.flod`).
- `nix build .#windows` — builds the unpack-and-run Windows x86_64 distribution bundle (`*.exe`, DLLs, `prom/`, ready-to-run `xl1200.scm` with Actions-menu `genera-autoinstall.scm`, scripts, `lisp/xl1200-emu/`, and `skills/`).
- `nix build .#linux-bundle` — builds the self-contained Linux `.tar.gz` and `.run` unpack-and-run bundles (zero FUSE, same staged extras via `scripts/stage-release-extras.sh`).
- `nix build .#site` — builds the pure Hugo static website (`site/`).

GitHub Actions automates macOS Apple Silicon (`arm64`) + Intel (`x86_64`) builds, Mach-O hygiene checks, and `23/23` unit tests in [`.github/workflows/macos-ci.yml`](../../.github/workflows/macos-ci.yml), and builds/smoke-tests SHA-256-verified unpack-and-run release archives for Linux (`amd64`), Windows (`x86_64`), and macOS (`arm64` + `x86_64` via `scripts/bundle-macos-dylibs.sh`) on `v*` tags in [`.github/workflows/release.yml`](../../.github/workflows/release.yml).

### Unit & End-to-End Test Matrix (ROM-Optional)
| Command | Scope | ROM Behavior |
| :--- | :--- | :--- |
| `make -C emu test` | Runs all 23 C unit/integration test binaries (`test_loader`, `test_mem`, `test_cpu_core`, `test_isa_ops`, `test_disasm`, `test_merlin`, `test_eth`, `test_console`, `test_keymap`, `test_fep_convert`, `test_debug_ctl`, `test_bug_report`, `test_snapshot_reload`, `test_s7_config`, `test_serial_host`, `test_ui_workbench`, `test_audio`, `test_vme_bus`, `test_vme_color`, `test_vme_ivpv`, `test_vme_framethrower`, `test_framethrower_asq`, `test_diff_lockstep`) | Exit code `77` is counted as `SKIP` ([test_rom_fixture.h](../../emu/tests/test_rom_fixture.h)); `test_diff_lockstep` runs on the committed clean-room `emu/tests/fixtures/diag-prom.dump` with zero proprietary ROM required |
| `make -C emu test-e2e` | Runs `tests/test_e2e_puppet.sh` and portable `tests/e2e_suite.scm` (headless + GUI `--eval`/`--script`, live `AF_UNIX` + TCP IPC, `.snap`, FEP tools) | Reports `[SKIP]` and exits `0` when ROM dumps are absent |
| `make -C emu test-win TARGET_OS=windows` | Runs all 23 `.exe` unit tests under Wine (`WINEDEBUG=-all`) | Exit code `77` counted as `SKIP` |
| `make -C emu test-e2e-win TARGET_OS=windows` | Runs `tests/e2e_suite.scm` under Wine against `build-win/ivory-xl1200.exe` | Reports `SKIP` and exits `0` when ROMs are absent |

ROM discovery for stock-PROM regression tests checks `IVORY_FEP_ROM_DIR`, then `../ivory-fep-roms/fep330` and `ivory-fep-roms/fep330`, preferring the authentic chip pair `115988-e.bin` + `115989-e.bin` and falling back to combined `rom.dump` (never bundled in the repository). For interactive booting without proprietary ROM dumps, build the included clean-room Boot PROM via `make -C prom` ([`docs/custom-boot-prom.md`](../custom-boot-prom.md)).

---

## Quick Start

```bash
# 1. Build emulator, core shared library, IFEP tool, and clean-room Boot PROM
nix develop --command make -C emu -j all
nix develop --command make -C prom

# 2. Run GUI (starts powered off: select prom/build/custom-rom.dump in Machine Setup, then click Power On)
./emu/build/ivory-xl1200 --config emu/xl1200.scm.example

# 3. Boot directly with the clean-room Boot PROM (FEPFS disk or Genera 8.3 CD-ROM)
./emu/build/ivory-xl1200 --rom prom/build/custom-rom.dump --cdrom genera-8-3.iso --autostart

# 4. Optional: boot original Symbolics split FEP 3.30 ROMs if you have them
./emu/build/ivory-xl1200 --headless --rom path/to/115988-e.bin --rom-hi path/to/115989-e.bin

# 5. Attach interactively to a running emulator's live debug socket
./scripts/xl1200-ctl.sh --list
./scripts/xl1200-ctl.sh
```
