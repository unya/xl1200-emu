# Engineering Roadmap

> **Purpose**: Master index of completed and proposed architectural plans under [`docs/`](./), ordered by priority and dependency tier, together with the shared **Core ABI v6 (Shipped) & `_reserved` Slot Allocation Registry** so independent workstreams never collide on frozen struct sizes or VMEbus address windows.

---

## 1. Status & Priority Dashboard

> [!NOTE]
> **Roadmap Evolution**: Completing the **CPU Acceleration Stack (`cpu-acceleration-plan.md`, Waves 1–3 → Options A/B/C strict-W^X x86-64 JIT → Wave 2 THP arena & empirical AVX-512 retirement)**, the **Symbolic Debugger & Profiler** (`debugger-profiler-plan.md`), the **Portable CL Assembler/Disassembler** (`assembler-disassembler-plan.md`), the **Clean-Room Boot PROM v1.1 + IFEP Overlays** (`custom-boot-prom-plan.md`), **Memory Expansion** (`memory-expansion-plan.md`), the **Shared Merlin-II VMEbus & VIC068 Bridge** (`vme-bus-plan.md`), **XL1200 Console Audio & Beeper** (`audio-plan.md`), **Genera Paravirtualization (`IVPV` Waves 1B–3 + External RPC Sidecar Proxy + `HOST:` DMA + decoupled `IVFB`)** (`genera-pv.md`), **VME Color Graphics (Univision UDC-3400 3a/3b + Symbolics FrameThrower 4a–4c + `--color-primary` CCU Console)** (`color-graphics-plan.md`), **Full-Fidelity FrameThrower 56-Bit ASQ LLE & Optional TI `TMS34082` FPU (`ABI v6`)** (`designs/framethrower-lle-design.md`), and the **1.2G Complete Patched + All-Layered-Products Genera 8.3 Auto-Installer** (`genera-autoinstall-plan.md`) delivered the complete x86-64-v3 JIT, VME expansion, full-fidelity LLE+FPU color graphics, host paravirtualization, and unattended layered-products installation stack on Core ABI v6. Remaining work centers on **Chaosnet/PCAP Networking** (`networking-chaosnet-plan.md`), **Baseline x86-64 / ARM64 Portability & Release CI** (`platforms-and-ci-plan.md`), and optional **Multithreaded Host-Shell I/O** (`multithreaded-io-plan.md`).

### Completed Architectural Milestones
| Plan | Status | Summary & Live Documentation |
| :--- | :---: | :--- |
| [`docs/plans/cpu-acceleration-plan.md`](plans/cpu-acceleration-plan.md) | `[DONE]` | 4-tier execution unified on x86-64-v3 + strict-W^X basic-block x86-64 JIT (`portable` / `avx2_c` / `avx2` / `jit`, with `avx512`/`avx512_c` legacy aliases), 2,048-page (`512×4` tree-PLRU) `IvoryDcache`, split I/D map cache (`ic_map_cache` + `code_map_epoch`), 13 decode-time superinstructions (`283..295`), `128 MiB` 2 MiB-aligned THP hugepage JIT arena (`jit_l0[2048]`, selective `0016`/`0017` oldspace invalidation, coalesced `BLOCK-WRITE` pairs, hot stubs) reaching `111–122 MIPS` on full Genera 8.3 Boot+Load and Full GC (`5.8×–6.0×` vs pre-campaign baseline, 4-pair `test_diff_lockstep` bit-exact). Live ref: [`docs/emulator/core-and-acceleration.md`](emulator/core-and-acceleration.md). |
| [`docs/avx512.md`](avx512.md) | `[DONE]` | Original Zen 4 AVX-512 page-decode/PHT exploration — implemented and subsequently retired empirically (`2377e377`) after Zen 4 `perf` showed `0.48%–0.53%` total JIT cycle share and inlined scalar PHT beat cross-TU SIMD probes by `2.4×–3.7×`. Retained as an empirical postmortem; x86-64-v3 AVX2 page decode (`cpu_v3_avx2.c`) + `JIT_X64` supersedes it. |
| [`docs/plans/gui-scripting-windows-plan.md`](plans/gui-scripting-windows-plan.md) | `[DONE]` | SDL3 + `microui` workbench (15/18 px antialiased Inter font, 6 floating windows incl. `Video Recording`, single-button `Bug Dump` `.zip`), `s7` Scheme `(define-machine ...)` & `call/cc` scheduler, portable 2-channel serial host, Windows MinGW-w64 + Wine 11 CI. Live ref: [`docs/emulator/gui-scripting-and-debug.md`](emulator/gui-scripting-and-debug.md). |
| [`docs/plans/debugger-profiler-plan.md`](plans/debugger-profiler-plan.md) | `[DONE]` | From-scratch 40-bit Ivory disassembler (`ivory_disasm.c`, canonical Lisp S-expr compatible with `ivasm`), read-only Genera symbol/stack/trap walker (`ivory_sym_walk.c`), symbolic `Bug Dump` traces, on-demand `sample-sym` `.folded` profiler, 4-tab `Debug & Snapshots` UI, cross-platform `scripts/xl1200-ctl.py`, and troubleshooting playbook. Live ref: [`docs/TROUBLESHOOTING.md`](TROUBLESHOOTING.md), [`docs/emulator/gui-scripting-and-debug.md`](emulator/gui-scripting-and-debug.md). |
| [`docs/plans/assembler-disassembler-plan.md`](plans/assembler-disassembler-plan.md) | `[DONE]` | Standalone portable ANSI Common Lisp multi-arch assembler/disassembler (`tools/ivasm/`, verified across SBCL, ECL, CLISP & native **Symbolics Genera 8.3** with `defsystem.lisp` + `genera-helper.lisp` live Photon loaders; `31/31` SBCL unit tests, `34/34` CLI tests, `304/304` C↔CL golden checks, 0-diff real-media round-trips), Ivory Rev 4/4A + 100%-coverage 56-bit FrameThrower Weitek `XL-8136`/`XL-8137` + Bank 1 ASQ, TI `TMS34082` FPU, and AMD `Am2910A` AVP microcode assemblers/disassemblers (`ivasm asm-asq`/`disasm-asq`, `153,198/153,198` words + `418/418` sync words + records `[62..73]`), and `:raw-words`/`:ifep-prom`/`:ifep-fep`/`:ifep-flod`/`:ibin-fasl` (`unbin` CLI) containers. Live ref: [`docs/ivory-assembler.md`](ivory-assembler.md). |
| [`docs/plans/custom-boot-prom-plan.md`](plans/custom-boot-prom-plan.md) | `[DONE]` | Clean-room open-source XL1200 Boot PROM v1.1 (`prom/`, `1,985` words / `9,975 B`: Merlin-II cache mode 2, dual 1bpp VRAM 8×8 font + Serial Ch.B console, SLB keyboard + serial input, 3s interruptible countdown, SCSI `0..6` discovery & interactive menu, FEPFS `FEP7..13:` & ISO-9660 `CART7..13:` CD-ROM boot, `labl-color-startup-dpn` propagation for FrameThrower CCU, split `115988`/`115989` EPROMs) + IFEP 328 overlay SDK (`custom-diag.flod`, `509 B` / `76` words) + clean-room Diagnostic PROM (`prom/diag/` → `emu/tests/fixtures/diag-prom.dump`, `5,410 B`) for `test_diff_lockstep`. Live ref: [`docs/custom-boot-prom.md`](custom-boot-prom.md), [`docs/fep-internals-and-overlays.md`](fep-internals-and-overlays.md). |
| [`docs/plans/memory-expansion-plan.md`](plans/memory-expansion-plan.md) | `[DONE]` | Portable sparse demand-zero RAM backing (POSIX `mmap(MAP_NORESERVE)` + `madvise(MADV_DONTNEED)` / Win32 `VirtualAlloc`), authentic `8 MW` genuine-IFEP Bank 0 ceiling (`0x00000000..0x007FFFFF`), Merlin-II Expansion Memory Boards `#0`–`#2` (`0x10/0x20/0x30_000000`, 4 MW steps, up to `776 MW`), automatic read-only ECO nibble synthesis (`0xFFF5FFF1` → `0xFFF51111`), expansion-bank 24-bit PPN `IvoryDcache` coherence, O(touched) multi-bank COW checkpoints, sparse `.snap` v2 (`EBNK`) with v1 compatibility, and `Machine Setup` RAM presets & live bank split telemetry. |
| [`docs/plans/vme-bus-plan.md`](plans/vme-bus-plan.md) | `[DONE]` | Shared Merlin-II VMEbus & Cypress VIC068 bridge (`emu/src/vme_bus.c`, Core ABI v5): 8-slot `VmeDeviceOps` registry with A32/A24/A16 overlap & reserved vector `#x5F` rejection, direct master window (`0xC0000000..0xFFFFFFFF` + `0x88000040` `A31:30`/ASIZ/FC) and polled VME (`0x88000000..0x880002FF` + shuffled `0x88/98/A8/B8_000080`) with all 4 shuffle modes and big-endian lane placement (`lane 0 = D31:24`), authentic `VIC_BESR_VME_BERR` (`0x20` under `#x6F`) & Slave Buffer (`0x80000000`) faults, active-low VIC ICR1..7 IRQ aggregation + `IA=0` `val=8` IACK, hot-reload `vme_bus_rebind_ops()`, `vme-list` IPC command, and forward-compatible `VME0` `.snap` chunk. |
| [`docs/plans/audio-plan.md`](plans/audio-plan.md) | `[DONE]` | Authentic XL1200 console beeper (`VIDEO_CTRL` `0x4402C000<3:4>` + SLB `0x92` inverted 6-bit attenuation) via SDL3 48 kHz audio streams (`emu/src/sdl_audio.c`, 880/1320 Hz soft-clipped oscillator, 2 ms raised-cosine envelope, `-12 dBFS` cap, pause/halt silence), CLI/Scheme/IPC/`microui` controls, and virtual-clock `.wav` sidecar for `.y4m` recordings — zero Core ABI bump (`IVORY_CORE_ABI_VERSION == 5U`). |
| [`docs/genera-pv.md`](genera-pv.md) | `[DONE]` | Complete `IVPV` paravirtualization (Waves 1B–3: `emu/src/vme_ivpv.c`, `emu/src/pv_rpc_host.c`, `emu/include/ivory_pv_host.h`) + decoupled `IVFB` multi-head linear color card (`emu/src/vme_ivfb.c`, heads `1..4`, 8/32 bpp + ARGB32 cursor) + Genera `XL1200-EMU` system (`lisp/xl1200-emu/`, 10 files, 124 exports): zero-overhead idle yield, uncaptured multi-head host mouse with VME ROAK IRQ4, bidirectional VMA-page RPC with External RPC Sidecar Proxy (`--pv-rpc-socket`), path-jailed zero-copy `HOST:` DMA filesystem (`--pv-host-dir`), host clipboard/time, `debug_ctl` `pv-status`/`rpc-ping`/`rpc-eval`, and `test_vme_ivpv`. |
| [`docs/plans/color-graphics-plan.md`](plans/color-graphics-plan.md) | `[DONE]` | Authentic VMEbus color hardware on Core ABI v5: **Univision UDC-3400** (`emu/src/vme_univision.c`: 3× Bt458 RAMDACs, 8/24/32-bit + overlays, Intel 82786 GP + DP, dual-head SDL3) + **Symbolics FrameThrower** (`emu/src/vme_framethrower.c`, `emu/include/ivory_framethrower.h`, Milestones 4a–4c: 512 MiB Photon mode segments, configurable 4-board 32 MiB secondary / 1-board 8 MiB `--color-primary` CCU console with auto-selection and `--framethrower-boards` / `:framethrower-boards` / UI overrides, BIT 8/16/32bpp scanout + 41-opcode `*MAIN-QUEUE*` Command-Queue HLE incl. P3 `INTERBOARD-TEST*`/`INTERBOARD-MOVE` and Photon ASQ microcode BITBLT/triangle/circle parity, v2 sparse `VME0` snapshots, `color-screen.ppm` Bug Dump, `test_vme_framethrower` + `scripts/test-framethrower-color-demos.py`). |
| [`docs/designs/framethrower-lle-design.md`](designs/framethrower-lle-design.md) | `[DONE]` | **Phases 1 & 2 + Waves 1–5 Acceleration + Full AVP/DVC & Live Capture on Core ABI v6** (`ft_asq_lle.c`, `ft_asq_jit_x64.c`, `ft_dp_simd.c`, `ft_fpu_34082.c`, `ft_fpu_jit_x64.inc`, `ft_avp.c`, `ft_video_in.c`, `ft_hle.c`, `ft_snapshot.c`, `tools/ivasm/src/arch/framethrower/{asq-asm,tms34082-asm,avp2910}.lisp`): independent per-board 56-bit `XL-8136`/`XL-8137` + `PHOTON ASQ` ASIC + 8× `L1A3686` DPs + 170 MHz Bt461 RAMDAC IDs + native planar 8 MiB/board VRAM + fused AVX2 DP/scanout leaf TU + zero-copy SDL3 present + P3 interboard FIFOs + per-scanline `EXT1` sync + opt-in **TI `TMS34082`** FPU (`--framethrower-fpu`) + all 3 AVP boards (`NTSC/PAL-AVP`, `601-AVP`, `UNIVERSAL-AVP`, live Am2910A sync sequencers, `DVC-LOOP` + `601-AVP` RGB→601/`601-LUT`/`STATIC-K`, DP context-3 plane-masked & interlaced field capture, live SDL3 `camera[:idx]` + TCP Y4M `--framethrower-video-in`/`--framethrower-video-out` + UI source picker), `--framethrower-mode auto\|lle\|hle` (`auto` defaults to LLE), `--framethrower-strict`, `VFT0` v3 / `AVP0` v2 snapshots, `IvoryCheckpoint` COW rewind, `debug_ctl ft`, opportunistic 4-board lockstep, and strict-W^X x86-64 ASQ & FPU JITs with runtime-gated inline `AVX-512VL` (`131.4 Mcyc/s` 1B draw / `10.9×` RT, `32.1 Mcyc/s`/b 4B draw / `2.67×` RT, `18.2 Mcyc/s`/b 4B Draw+IB / `1.51×` RT, `7.06 µs/call` 8×8 FPU; `86/86` strict Rev-2 `PHOTON-DIAGNOSTICS:*`, `9/9 PHOTON-FPU:*`, `39/39` HLE↔LLE lockstep, 3-way `AVX-512VL`/`avx2`/`portable` differential tests, `7/7` live Genera 8.3 Color LLE checks, 100% live Genera 8.1.1 `Run AVP Diagnostics`, `24/24` unit suites across GCC/Clang/MinGW-w64+Wine). |
| [`docs/plans/genera-autoinstall-plan.md`](plans/genera-autoinstall-plan.md) | `[DONE]` | Unattended `s7` Scheme Genera 8.3 installer (`scripts/genera-autoinstall.scm`, `scripts/run-genera-autoinstall.sh`, `scripts/build-complete-genera-image.sh`) building standalone 1.2G (`1200 MiB`) FEPFS images with local LMFS, `XL1200-EMU` + `XL1200-PATCHES` (`scripts/build-xl1200-patch-tape.sh`), all 4 layered-product CD-ROMs (Color/FrameThrower, C/Fortran/Pascal, Concordia/DNA/Joshua/KEE, Statice, CLIM 2.1 — 34 systems verified on standalone cold boot), and structured DUSCC Ch.B serial telemetry. |

### Remaining Next-Phase Plans (Ordered by Priority)
| Tier | Priority | Status | Plan | Scope | Core ABI Impact | Depends On |
| :---: | :---: | :---: | :--- | :--- | :---: | :--- |
| **Tier 1** | **1** | `[PARTIAL]` | [`docs/plans/networking-chaosnet-plan.md`](plans/networking-chaosnet-plan.md) | Lean real-world networking: `cbridge`/`CHUDP` Chaosnet (`0x0804`) + `libslirp` EtherType mux, Linux persistent/pre-existing TAP & PCAP/`AF_PACKET` (`veth`), Windows Npcap / TAP-Windows, macOS notes (lowest priority). *(Completed: base 82586 + `libslirp` + Linux TAP/L2 bridge `scripts/xl1200-net-bridge.sh` verified with dual-node IPv4/TCP, Chaosnet `0x0804`, and DECnet Phase IV `0x6003`, plus complete Chaosnet wire protocol & site bootstrap specification in [`docs/chaosnet-protocols-and-site-bootstrap.md`](chaosnet-protocols-and-site-bootstrap.md).)* | **None** (`EthHostCallbacks` only) | — |
| **Tier 2** | **2** | `[PARTIAL]` | [`docs/plans/platforms-and-ci-plan.md`](plans/platforms-and-ci-plan.md) | Baseline pre-v3 x86-64 assembly (`x64_asm`) → **ARM64 (`aarch64`) Linux & NEON/ASM/JIT** (Second Tier). *(Completed: x86-64-v3 AVX2 + ASM + strict-W^X JIT unified across all x86-64-v3+ hosts without requiring AVX-512; Linux/Win64 Nix `nixos-26.11` / `mingw-msvcrt-x86_64` + Wine `24/24` unit suites; GitHub Actions macOS Apple Silicon + Intel CI `macos-ci.yml`; tag-triggered multi-platform Release CI `release.yml` publishing unpack-and-run Linux, Windows, and macOS archives.)* | **None** (runtime tier table) | — |
| **Tier 3** | **3** | `[TODO]` | [`docs/plans/multithreaded-io-plan.md`](plans/multithreaded-io-plan.md) | **Optional / Hypothetical**: Multithreaded host-shell I/O (SPSC network/serial thread, async SCSI disk worker, quiescence barriers, deterministic fallback, profile-gated VME GPU offload) | **None** (Host-shell threads & SPSC rings) | — |

---

## 2. Architecture & Dependency Graph

```mermaid
flowchart TD
    subgraph DONE["Completed Foundations & Expansion Stack [DONE]"]
        DBG["debugger-profiler-plan.md\nDisasm, Symbol Walker, Bug Dump,\nsample-sym, Cross-Agent Skill"]
        ASM["assembler-disassembler-plan.md\nCL Multi-Arch Asm/Disasm (tools/ivasm/)\nLisp S-Expr, PROM/FEP/FLOD/IBIN"]
        PROM["custom-boot-prom-plan.md\nClean-Room Boot PROM v1.1 (3s Menu)\n+ IFEP 328 Overlays (.flod)"]
        MEM["memory-expansion-plan.md\nSparse RAM + Merlin Boards 0..2\n(8 MW Main + 0x10/20/30_000000)"]
        VME["vme-bus-plan.md\nvme_bus.c, VIC068 BERR/IRQ/IACK,\nDirect/Polled VME, ABI v5"]
        AUD["audio-plan.md\nVIDEO_CTRL + SLB Beep via SDL3\n+ Virtual-Clock .wav Sidecar"]
        PV["genera-pv.md [DONE]\nIVPV Idle, Uncaptured Mouse, HOST: DMA,\nRPC + Sidecar Proxy, IVFB Heads 1..4"]
        CLR["color-graphics-plan.md [DONE]\nUnivision 3a/3b (82786 GP+DP)\nFrameThrower 4a-4c + CCU Primary"]
        FTLLE["designs/framethrower-lle-design.md [DONE]\n4-Board 56-bit ASQ LLE + TI TMS34082 FPU\nABI v6 + VFT0 v3 + COW Rewind"]
        AUTO["genera-autoinstall-plan.md [DONE]\n1.2G Complete Patched + All Layered\nProducts Genera 8.3 Image Builder"]
    end

    subgraph NEXT["Remaining Next-Phase Plans"]
        NET["1. networking-chaosnet-plan.md [PARTIAL]\ncbridge/CHUDP + SLIRP Mux,\nTAP/PCAP (veth), Win Npcap"]
        PLAT["2. platforms-and-ci-plan.md [PARTIAL]\nBaseline x86-64 / ARM64 ASM & JIT"]
        MTIO["3. multithreaded-io-plan.md [TODO]\nOptional Multithreaded Host-Shell I/O"]
    end

    DBG <-->|"Shared Lisp S-Expr"| ASM
    ASM --> PROM
    ASM -.->|"IBIN & Microcode Analysis"| CLR
    ASM -.->|"Bank 1 & TMS34082 Analysis"| FTLLE
    VME --> PV
    VME --> CLR
    CLR --> FTLLE
    PV --> AUTO
    CLR --> AUTO
```

---

## 3. Shared Core ABI v6 & `_reserved` Slot Allocation Registry

All future plans — building on **Core ABI v6** shipped by [`docs/designs/framethrower-lle-design.md`](designs/framethrower-lle-design.md) (`ft_ctx_version`/`ft_ctx_size` pre-unload guard, `VmeDeviceOps.peek`/`.on_rebind`, `FrameThrowerConfig`, and opaque `IvoryCheckpoint` COW bridge) — MUST obey the frozen hot-reload struct sizes enforced by C11 `_Static_assert` in [`emu/src/cpu.c`](../emu/src/cpu.c) and [`emu/AGENTS.md`](../emu/AGENTS.md):

| Struct | Frozen Size | Currently Available `_reserved` | Planned Slot Allocations | Remaining Headroom |
| :--- | :---: | :--- | :--- | :---: |
| **`IvoryCpu`** | `4096U` | `_reserved[248]` (`1,984 B`) | None required (ABI v6 & Tier 1–3 plans carve `0` slots) | `248` slots (`1,984 B`) |
| **`IvoryMem`** | `32768U` | `_reserved[935]` (`7,480 B`, 1 slot used by `IvoryMemBanks *banks`, 1 slot by `code_map_epoch`) | None required (ABI v6 & Tier 1–3 plans carve `0` slots) | `935` slots (`7,480 B`) |
| **`MerlinBoard`** | `278528U` | `_reserved[1047]` (`8,376 B`; 1 slot used by `io0_polled_latch`, 2 slots by `VmeBus *vme` + `pv_idle_yield_us`/`_vme_pad`, 4 slots by `Xl1200AudioCallback`) | None required (ABI v6 & Tier 1–3 plans carve `0` slots; FrameThrower stays behind `VmeBus *vme`) | `1047` slots (`8,376 B`) |

> [!IMPORTANT]
> **Heap-Pointer Indirection Rule for VME Boards**: Rather than embedding large board state (such as `IvoryPvBoard`'s 4 KiB CLUTs, Univision's 8 MiB VRAM, or FrameThrower's microcode banks) directly inside `MerlinBoard`, **all** VME boards attach via `VmeBus *vme` (1 pointer slot in `MerlinBoard::_reserved`) using `VmeDeviceOps` defined in [`docs/plans/vme-bus-plan.md`](plans/vme-bus-plan.md). Only the single hot-loop `idle_yield_us` word (checked at `L_outer_reload` in `cpu.c`) sits inline on `MerlinBoard` for zero-pointer-chase slice exit.

### Disjoint VMEbus A32 Address Window Registry
| VME A32 Byte Range | Direct Ivory PMA (`:shuffle :none`) | Owner Card | Plan |
| :--- | :--- | :--- | :--- |
| `0xFE00_0000 .. 0xFE00_03FF` (`1 KiB`) | `0xCF80_0000 .. 0xCF80_00FF` (`direct_am.addr = 3`) | `IVPV` Paravirtual Control / Idle / Mouse / RPC | [`docs/genera-pv.md`](genera-pv.md) |
| `0xF800_0000 .. 0xFA00_FFFF` (`32 MiB` VRAM + `64 KiB` ctrl/cursor at `0xFA00_0000`) | `0xCE00_0000 .. 0xCE80_3FFF` (`direct_am.addr = 3`) | Decoupled `IVFB` Linear Color Card (Heads 1–4) | [`docs/genera-pv.md`](genera-pv.md) |
| `0x9000_0000 .. 0x90FF_FFFF` (`16 MiB`) | Direct window (`direct_am.addr = 2`) | Univision UDC-3400 Color Board | [`docs/plans/color-graphics-plan.md`](plans/color-graphics-plan.md) |
| `0x2000_0000 .. 0x3FFF_FFFF` (dual-head, sys 8) or `0x0000_0000 .. 0x1FFF_FFFF` (`--color-primary` CCU, sys 0; dynamic `16..128 MW` = `64..512 MiB` via `MAIN-CONTROL.SYSTEM-SIZE`, resetting to `16 MW` on `HARD-RESET`) | Direct window (`direct_am.addr = 0`) | Symbolics FrameThrower (Photon + AVP, slave-only A32/D32+BLT) | [`docs/plans/color-graphics-plan.md`](plans/color-graphics-plan.md), [`docs/designs/framethrower-lle-design.md`](designs/framethrower-lle-design.md) |

---

## 4. Lightweight Utility Backlog (Non-PV Complements)

Small, self-contained improvements that fit naturally into existing shell tools without requiring a standalone plan:
- **`[DONE]` FEPFS file extract / inject (`ivory-fep-convert`)**: Added `--extract <file>` and `--inject <file>` commands to `emu/src/fep_convert.c` for moving individual Lisp/text/kernel/`.flod` files into or out of FEPFS disk images offline.
- **`[DONE]` Pure-C11 MacIvory APM / Classic HFS multi-volume converter (`ivory-fep-convert` + GUI)**: Extended `emu/src/fep_convert.c` and the `Disk & Image Tools` workbench to parse Apple Partition Maps and Classic HFS Catalog + Extents Overflow B-trees (including hidden `fInvisible=0x4000` `'IVRY'` files) and automatically convert and save all discovered FEPFS volumes as `<base>_<vol><ext>` with zero Rust or external dependencies.
- **Serial Ch.B / TCP PostScript Spooler**: Extend `serial_host.c` `file:` capture or a small helper script to auto-split Genera `Hardcopy` PostScript jobs (`%!PS` .. `^D`) into timestamped `.ps` files on the host.
- **SDL3 Desktop Polish**: Drag-and-drop (`SDL_EVENT_DROP_FILE`) to attach `.iso`/`.tap`/`.scm` files, HiDPI (`SDL_WINDOW_HIGH_PIXEL_DENSITY`) scaling polish, and an interactive Symbolics bucky-key cheat-sheet popup inside `View`.
