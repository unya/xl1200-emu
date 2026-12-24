# Symbolics XL1200 Emulator (`emu/`)

The `emu/` subsystem is a from-scratch C11 (plus optional x86-64-v3 AVX2/ASM/JIT and ARMv8.0-A + NEON assembly) implementation of the Symbolics XL1200 Lisp Machine workstation: 40-bit tagged Ivory Rev 4 CPU, W3x64 floating-point accelerator, sparse multi-bank RAM expansion up to 776 MW, Merlin-II VMEbus/memory controller with 1–3 I/O boards, monochrome console framebuffer & SDL3 console beeper, simultaneous VMEbus color & paravirtual cards (Univision UDC-3400, Symbolics FrameThrower + AVP, `IVPV`, `IVFB`), WD33C93A SCSI-2, DP8466 ESDI, Intel 82586 Ethernet (`libslirp`/TAP/PCAP/`CHUDP`/`eth_mux`), MK48T02 NVRAM/RTC, Signetics SCN68562 DUSCC dual serial UARTs (+ Intel 8237A DMAC & sync HDLC/modem), and an SDL3 + `microui` + `s7` Scheme workstation shell.

---

## Architecture Overview

`ivory-xl1200` strictly separates the **Host Shell** (OS threads, SDL3 display, `microui` workbench, `s7` Scheme runtime, file/socket/named-pipe I/O, snapshots, SLIRP/TAP networking) from the **Hardware Core** (`libivory_core.so` / `libivory_core.dll`) across the versioned C ABI (`IVORY_CORE_ABI_VERSION = 6` in [ivory_core_api.h](../../emu/include/ivory_core_api.h)). Core object files (`core/*.o`) carry zero writable static `.data`/`.bss` state so the hardware engine is hot-reloadable live via `--core-so`, the `Debug -> Hot-Reload Core` menu action, or the `reload` debug command.

In continuous interactive and `--puppet` execution, the Host Shell runs a strict **2-thread runtime** (`emu/src/shell/main.c`):

- **Main Thread**: owns SDL3 window/renderer, keyboard/mouse events, `microui` UI workbench overlays, native SDL3 file dialogs, `s7` Scheme config/REPL/action coroutine scheduler, `debug_ctl` IPC polling, and host serial polling.
- **Emulation Thread (`emu_thread`)**: holds `EmuRuntime.state_mu` while stepping the CPU in bounded slices (`IvoryCoreApi`), wakes on `EmuRuntime.wake_cv` on input/debug events, and pauses cleanly when `ctl_waiters > 0` or `dbg->paused` is set.

```mermaid
flowchart TD
    subgraph Host["Host Shell Binary (ivory-xl1200 / ivory-xl1200.exe)"]
        MAIN["shell/main*.c (CLI, Machine Setup, 2-Thread EmuRuntime)"]
        SDL["ui/sdl_console.c + sdl_audio.c + keymap.c (Multi-Head SDL3, Beeper, Y4M/WAV)"]
        UI["ui/ui_*.c + vendor/microui (2x HiDPI Menu Bar, 6 Windows, Wizard, Serial Term, AVP Panel)"]
        S7["shell/emu_script*.c + vendor/s7 (define-machine, Actions, call/cc Scheduler)"]
        DBG["shell/debug_ctl*.c + emu_ipc.c + cpu/ivory_{disasm,sym_walk}.c + shell/bug_report.c"]
        SNAP["shell/snapshot.c (COW Checkpoints, Input Replay, Sparse .snap v2)"]
        NETSER["net/eth_{slirp,tap_*,chaos_udp,mux,pcap}.c + shell/{serial,pv_rpc}_host.c"]
        LOAD["shell/loader.c + fep_convert.c + core_loader.c (PROM/IFEP Load, ABI v6 Loader)"]
    end

    ABI["Versioned ABI v6 Boundary (ivory_core_get_api -> IvoryCoreApi)"]

    subgraph Core["Hot-Reloadable Hardware Core (libivory_core.so / .dll — 43 x86-64 / 44 ARM64 CORE_OBJS)"]
        CPU["cpu/cpu.c + cpu_decode.c (Ivory Rev 4 Loop, 512x4 Dcache, Split I-TLB, Superinsns)"]
        ACCEL["cpu/cpu_v3_avx2.c + cpu_zen4_loop.S + cpu_jit_x64*.c + cpu_arm64_*"]
        ISA["cpu/isa_{stack,arith,lisp,call,sys}.c + fpa_w3x64.c"]
        MEM["cpu/mem.c (Sparse RAM <= 776 MW, Boot PROM, VRAM, Zone 31, Inlined Scalar PHT)"]
        MERLIN["merlin/merlin.c + merlin_io_board.c + nvram_mk48t02.c + console_hw.c"]
        VME["vme/vme_{bus,univision,ivpv,ivfb}.c + ft/{vme_framethrower,ft_*}.c"]
        SCSI["merlin/scsi_wd33c93.c + esdi_dp8466.c + eth_82586.c (SCSI-2, ESDI, 82586 NIC)"]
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
- **[Core CPU, ISA & Acceleration](core-and-acceleration.md)** — `IvoryCpu`, `IvoryMem` (sparse RAM expansion up to 776 MW), 512×4 `IvoryDcache` & split I/D Map Cache, 13 decode-time superinstructions, W3x64 FPA, inlined scalar PHT/Zone 31 paging, runtime x86-64-v3 AVX2/ASM/JIT & ARMv8.0-A NEON/ASM (`IVORY_ACCEL`), and the versioned `libivory_core` ABI v6 (`43` x86-64 / `44` ARM64 `CORE_OBJS`).
- **[Peripherals, Buses & Host Backends](peripherals-and-backends.md)** — Merlin-II bus & 1–3 I/O boards, MK48T02 NVRAM/RTC, monochrome console hardware & SDL3 console beeper (`sdl_audio.c`), shared VMEbus (`vme_bus.c`) & simultaneous multi-head expansion cards (Univision UDC-3400, Symbolics FrameThrower + AVP, `IVPV` + `pv_rpc_host.c`, `IVFB`), WD33C93A SCSI-2 (disk/CD-ROM/tape + sparse overlay), DP8466 ESDI, Intel 82586 NIC + SLIRP/TAP/PCAP/`CHUDP`/`eth_mux`, Signetics SCN68562 DUSCC (incl. sync HDLC/modem) + 8237A DMAC + `serial_host`, and IFEP/EPROM image conversion.
- **[GUI, Scripting, Debug IPC & Snapshots](gui-scripting-and-debug.md)** — 2-thread host runtime (`emu_os.h`, `emu_io.h`, `emu_ipc.h`), SDL3 multi-head console, 2× HiDPI `microui` workbench windows, setup wizard, keymap pad, serial terminal, AVP panel, `s7` Scheme machine config & cooperative `call/cc` scheduler, live `debug_ctl` IPC, `Bug Dump`, COW checkpoints, time-travel rewind/replay, and sparse `.snap` v2 (`EBNK`/`VME0`) persistence.

### Related Repository References
- **[Engineering Roadmap](../ROADMAP.md)** — Completed milestones (including Chaosnet/PCAP/TAP networking & `tools/gns/`) and remaining next-phase plans (`platforms-and-ci-plan.md`, `multithreaded-io-plan.md`).
- **[Clean-Room XL1200 Boot PROM & Overlays](../custom-boot-prom.md)** — Open-source `"IFEP prom"` (`v330`, Boot PROM v1.2) firmware (`prom/`, ESDI + SCSI `0..6` + ISO-9660 CD-ROM boot, interactive FEPFS formatter, full 88-key SLB decode) and `custom-diag.flod`.
- **[Ivory Assembler & Disassembler](../ivory-assembler.md)** — Portable ANSI CL `tools/ivasm/` (`SBCL`/`ECL`/`CLISP`), canonical S-expression syntax shared with `ivory_disasm.c`, and container formats.
- **[Troubleshooting & Live Debug Guide](../TROUBLESHOOTING.md)** — Beta-tester `Bug Dump` workflow, `scripts/xl1200-ctl.py`, `sample-sym` flamegraphs, and triage playbook.
- **[Developer Guide](../DEVELOPER_GUIDE.md)** — Master hardware/Genera bringup reference and reverse-engineering invariants.
- **[Hardware Reference](../hardware-reference/README.md)** — Hardware specification (`01` through `07` + `ivory_hw.h`) and **[FrameThrower Architecture & Pipelines](../framethrower-architecture-and-pipelines.md)**.
- **[Genera Chaosnet Wire Protocols & Site Bootstrap](../chaosnet-protocols-and-site-bootstrap.md)** — Wire-level Chaosnet packet/routing/NFILE protocol reference and Genera site bringup.
- **[Keyboard Reference](../KEYBOARD_REFERENCE.md)** — Symbolics SLB scancodes and host keymap profiles.
- **[GUI, Scripting & Windows Plan](../plans/gui-scripting-windows-plan.md)** — Completed implementation specification (Phase 1–4).

---

## Module Inventory

### Hardware Core (`emu/src/` -> `42` C11 `CORE_SRCS` + `1` x86-64 ASM = `43` `CORE_OBJS`, or `+2` ARM64 ASM = `44` `CORE_OBJS`)
| Directory / File | Role |
| :--- | :--- |
| `cpu/` — [cpu.c](../../emu/src/cpu/cpu.c), [cpu_decode.c](../../emu/src/cpu/cpu_decode.c), [mem.c](../../emu/src/cpu/mem.c), [core_api.c](../../emu/src/cpu/core_api.c) | CPU reset & threaded loop (`sizeof(IvoryCpu) == 4096`), `512×4` `IvoryDcache` & 13 superinstructions, sparse multi-bank RAM (up to 776 MW) & inlined scalar PHT, and `ivory_core_get_api()` ABI v6 export |
| `cpu/` — [cpu_v3_avx2.c](../../emu/src/cpu/cpu_v3_avx2.c), [cpu_zen4_loop.S](../../emu/src/cpu/cpu_zen4_loop.S), [cpu_jit_x64.c](../../emu/src/cpu/cpu_jit_x64.c) (+ `_arena.c`, `_stubs.c`, `_analysis.c`, `_emit.c`), [asm_abi.h](../../emu/src/cpu/asm_abi.h) | x86-64-v3 AVX2 page decode, SysV/Win64 pure-GPR threaded ASM loop, and strict-W^X basic-block x86-64 JIT (`128 MiB` THP arena, `jit_l0[2048]`) |
| `cpu/` — [cpu_arm64_neon.c](../../emu/src/cpu/cpu_arm64_neon.c), [cpu_arm64_loop.S](../../emu/src/cpu/cpu_arm64_loop.S), [asm_abi_arm64.h](../../emu/src/cpu/asm_abi_arm64.h) | ARMv8.0-A + NEON page decoder (`neon_c`) and 64-bit ARM assembly hot loop (`arm64_asm`) |
| `cpu/` — [isa_stack.c](../../emu/src/cpu/isa_stack.c), [isa_arith.c](../../emu/src/cpu/isa_arith.c), [isa_lisp.c](../../emu/src/cpu/isa_lisp.c), [isa_call.c](../../emu/src/cpu/isa_call.c), [isa_sys.c](../../emu/src/cpu/isa_sys.c), [fpa_w3x64.c](../../emu/src/cpu/fpa_w3x64.c) | Full Ivory Rev 4/4A macroinstruction set and Weitek W3x64 IEEE-754 FPA |
| `merlin/` — [merlin.c](../../emu/src/merlin/merlin.c), [merlin_io_board.c](../../emu/src/merlin/merlin_io_board.c), [nvram_mk48t02.c](../../emu/src/merlin/nvram_mk48t02.c), [scsi_wd33c93.c](../../emu/src/merlin/scsi_wd33c93.c), [esdi_dp8466.c](../../emu/src/merlin/esdi_dp8466.c), [eth_82586.c](../../emu/src/merlin/eth_82586.c), [console_hw.c](../../emu/src/merlin/console_hw.c) | Merlin-II motherboard (`sizeof(MerlinBoard) == 278528`), 1–3 I/O boards, MK48T02 NVRAM/RTC, WD33C93A SCSI-2, DP8466 ESDI, Intel 82586 NIC, monochrome VRAM/SLB/DUSCC/8237A |
| `vme/` — [vme_bus.c](../../emu/src/vme/vme_bus.c), [vme_univision.c](../../emu/src/vme/vme_univision.c), [vme_ivpv.c](../../emu/src/vme/vme_ivpv.c), [vme_ivfb.c](../../emu/src/vme/vme_ivfb.c) | Shared VMEbus/VIC068 bridge (incl. slave buffer), Univision UDC-3400, paravirtual `IVPV`, and decoupled `IVFB` multi-head linear color card |
| `ft/` — [vme_framethrower.c](../../emu/src/ft/vme_framethrower.c), [ft_vme_regs.c](../../emu/src/ft/ft_vme_regs.c), [ft_scanout.c](../../emu/src/ft/ft_scanout.c), [ft_hle.c](../../emu/src/ft/ft_hle.c), [ft_asq_lle.c](../../emu/src/ft/ft_asq_lle.c) (+ `_dp.c`, `_ipu.c`, `_jit_*.c`, `_arm64.S`), [ft_dp_simd.c](../../emu/src/ft/ft_dp_simd.c), [ft_fpu_34082.c](../../emu/src/ft/ft_fpu_34082.c) (+ `ft_fpu_jit_x64.inc`), [ft_avp.c](../../emu/src/ft/ft_avp.c), [ft_snapshot.c](../../emu/src/ft/ft_snapshot.c) | Symbolics FrameThrower Photon Rev 2: VME decode, BIT scanout, 56-bit ASQ LLE (AVX2/NEON DP, x86-64/AVX-512VL & ARM64 acceleration), TI `TMS34082` FPU, all 3 AVP boards + DVC framegrabber, legacy HLE, and `VFT0`/`AVP0` snapshots |

### Host Shell & Utilities (`emu/src/` -> `SHELL_SRCS` & CLI tools)
| Directory / File | Role |
| :--- | :--- |
| `shell/` — [main.c](../../emu/src/shell/main.c) (+ `main_cli.c`, `main_machine.c`), [core_loader.c](../../emu/src/shell/core_loader.c), [loader.c](../../emu/src/shell/loader.c), [fep_convert.c](../../emu/src/shell/fep_convert.c) | CLI parser, machine builder, 2-thread `EmuRuntime` coordinator, ABI v6 dynamic core loader, `"IFEP prom"` loader, and `ivory-fep-convert` toolkit |
| `shell/` — [debug_ctl.c](../../emu/src/shell/debug_ctl.c) (+ `_inspect.c`, `_devices.c`), [emu_ipc.c](../../emu/src/shell/emu_ipc.c), [emu_script.c](../../emu/src/shell/emu_script.c) (+ `_bindings.c`), [snapshot.c](../../emu/src/shell/snapshot.c), [bug_report.c](../../emu/src/shell/bug_report.c), [serial_host.c](../../emu/src/shell/serial_host.c), [pv_rpc_host.c](../../emu/src/shell/pv_rpc_host.c) | Live debug/puppet IPC (`AF_UNIX`/Named Pipe/TCP), `s7` Scheme runtime & `call/cc` scheduler, COW checkpoints & `.snap` v2, one-click `Bug Dump` `.zip`, 2-channel serial host (incl. sync HDLC/modem), and `IVPV` host RPC/`HOST:` DMA engine |
| `cpu/` (shell-linked) — [ivory_disasm.c](../../emu/src/cpu/ivory_disasm.c), [ivory_sym_walk.c](../../emu/src/cpu/ivory_sym_walk.c) | 40-bit Ivory Rev 4/4A disassembler (`human` & `ivasm` S-expr) and read-only Genera symbol/backtrace/trap walker |
| `ui/` — [sdl_console.c](../../emu/src/ui/sdl_console.c), [sdl_audio.c](../../emu/src/ui/sdl_audio.c), [keymap.c](../../emu/src/ui/keymap.c), [ui_workbench.c](../../emu/src/ui/ui_workbench.c) (+ `ui_wb_{menus,render,windows}.c`), [ui_font_atlas.c](../../emu/src/ui/ui_font_atlas.c), [ui_prefs.c](../../emu/src/ui/ui_prefs.c), [ui_machine_wizard.c](../../emu/src/ui/ui_machine_wizard.c), [ui_kbd_sheet.c](../../emu/src/ui/ui_kbd_sheet.c), [ui_serial_term.c](../../emu/src/ui/ui_serial_term.c), [ui_ft_panel.c](../../emu/src/ui/ui_ft_panel.c) | Simultaneous multi-head SDL3 console, B&W CRT & scaling modes, 48 kHz console beeper + `.wav` sidecar, 9 keyboard profiles, 2× HiDPI `microui` workbench, setup wizard, interactive keymap pad, built-in serial terminal, and FrameThrower/AVP control panel |
| `net/` — [eth_slirp.c](../../emu/src/net/eth_slirp.c), [eth_tap_linux.c](../../emu/src/net/eth_tap_linux.c), [eth_tap_win.c](../../emu/src/net/eth_tap_win.c), [eth_chaos_udp.c](../../emu/src/net/eth_chaos_udp.c), [eth_mux.c](../../emu/src/net/eth_mux.c), [eth_pcap.c](../../emu/src/net/eth_pcap.c) | `libslirp` NAT, Linux TAP/`AF_PACKET`, Windows TAP, Chaosnet UDP (`CHUDP`/`cbridge`), EtherType mux, and dynamic `libpcap`/Npcap |
| `ft/` (shell-linked) — [ft_video_in.c](../../emu/src/ft/ft_video_in.c) | Live SDL3 camera, TCP Y4M, PPM, and SMPTE bars video input/output streaming for FrameThrower AVP/DVC |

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

# Run all 27 Windows unit test executables under Wine
nix develop .#mingw --command make -C emu test-win TARGET_OS=windows

# Run the portable s7 Scheme E2E suite against build-win/ivory-xl1200.exe under Wine
nix develop .#mingw --command make -C emu test-e2e-win TARGET_OS=windows
```

`dist-win` assembles `emu/build-win/dist/` containing `ivory-xl1200.exe`, `libivory_core.dll`, `ivory-fep-convert.exe`, `xl1200.scm.example`, and transitive runtime DLLs resolved via `x86_64-w64-mingw32-objdump` (`SDL3.dll`, `libslirp*.dll`, `libglib-2.0*.dll`, `libwinpthread-1.dll`, `libgcc_s_seh-1.dll`, etc.).

### Nix Packages (`flake.nix`, v0.12.3 / `0.12.3`) & GitHub Actions CI
`flake.nix` scopes `emuSrc` to `./emu` so documentation edits do not needlessly invalidate C builds (use `./scripts/build.sh linux|windows|linux-bundle|site` locally when working with uncommitted changes):
- `nix build .#default` — builds native Linux `ivory-xl1200`, `libivory_core.so`, and `ivory-fep-convert`.
- `nix build .#boot-prom` — assembles the clean-room Boot PROM v1.2 (`custom-rom.dump`, split `115988`/`115989`, `custom-diag.flod`).
- `nix build .#windows` — builds the unpack-and-run Windows x86_64 distribution bundle (`*.exe`, DLLs, `prom/`, ready-to-run `xl1200.scm` with Actions-menu `genera-autoinstall.scm`, scripts, `lisp/xl1200-emu/`, and `skills/`).
- `nix build .#linux-bundle` — builds the self-contained Linux `.tar.gz` and `.run` unpack-and-run bundles (zero FUSE, same staged extras via `scripts/stage-release-extras.sh`).
- `nix build .#site` — builds the pure Hugo static website (`site/`).

GitHub Actions automates macOS Apple Silicon (`arm64`) + Intel (`x86_64`) builds, Mach-O hygiene checks, and `27/27` unit tests in [`.github/workflows/macos-ci.yml`](../../.github/workflows/macos-ci.yml), and builds/smoke-tests SHA-256-verified unpack-and-run release archives for Linux (`amd64`), Windows (`x86_64`), and macOS (`arm64` + `x86_64` via `scripts/bundle-macos-dylibs.sh`) on `v*` tags in [`.github/workflows/release.yml`](../../.github/workflows/release.yml).

### Unit & End-to-End Test Matrix (ROM-Optional)
| Command | Scope | ROM Behavior |
| :--- | :--- | :--- |
| `make -C emu test` | Runs all 27 C unit/integration test binaries (`test_loader`, `test_mem`, `test_cpu_core`, `test_isa_ops`, `test_disasm`, `test_merlin`, `test_esdi`, `test_multi_io`, `test_eth`, `test_console`, `test_keymap`, `test_fep_convert`, `test_debug_ctl`, `test_bug_report`, `test_snapshot_reload`, `test_s7_config`, `test_serial_host`, `test_serial_sync_and_slb`, `test_ui_workbench`, `test_audio`, `test_vme_bus`, `test_vme_color`, `test_vme_ivpv`, `test_vme_framethrower`, `test_framethrower_asq`, `test_video_in`, `test_diff_lockstep`) | Exit code `77` is counted as `SKIP` ([test_rom_fixture.h](../../emu/tests/test_rom_fixture.h)); `test_diff_lockstep` runs on the committed clean-room `emu/tests/fixtures/diag-prom.dump` with zero proprietary ROM required |
| `make -C emu test-e2e` | Runs `tests/test_e2e_puppet.sh` and portable `tests/e2e_suite.scm` (headless + GUI `--eval`/`--script`, live `AF_UNIX` + TCP IPC, `.snap`, FEP tools) | Reports `[SKIP]` and exits `0` when ROM dumps are absent |
| `make -C emu test-win TARGET_OS=windows` | Runs all 27 `.exe` unit tests under Wine (`WINEDEBUG=-all`) | Exit code `77` counted as `SKIP` |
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
python3 scripts/xl1200-ctl.py --list
python3 scripts/xl1200-ctl.py
```
