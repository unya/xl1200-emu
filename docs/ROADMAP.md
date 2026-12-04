# Engineering Roadmap

> **Purpose**: Master index of completed and proposed architectural plans under [`docs/`](./), ordered by priority and dependency tier, together with the shared **Core ABI v5 & `_reserved` Slot Allocation Registry** so independent workstreams never collide on frozen struct sizes or VMEbus address windows.

---

## 1. Status & Priority Dashboard

> [!NOTE]
> **Roadmap Evolution**: Completing the **Symbolic Debugger & Profiler** (`debugger-profiler-plan.md`), the **Portable CL Assembler/Disassembler** (`assembler-disassembler-plan.md`), the **Clean-Room Boot PROM v1.1 + IFEP Overlays** (`custom-boot-prom-plan.md`), **Memory Expansion** (`memory-expansion-plan.md`), the **Shared Merlin-II VMEbus & VIC068 Bridge (`ABI v5`)** (`vme-bus-plan.md`), **`IVPV` Idle Yield (Wave 1B)** (`genera-pv.md`), **XL1200 Console Audio & Beeper** (`audio-plan.md`), **Univision UDC-3400 Milestones 3a & 3b (Full Intel 82786 GP + DP)** (`color-graphics-plan.md`), and **FrameThrower Static Disassembly** ([`docs/hardware-reference/07-vme-color-graphics.md`](hardware-reference/07-vme-color-graphics.md)) delivered the bus, expansion RAM, paravirtual idle, authentic audio, complete Univision 82786 color acceleration, and unblocked FrameThrower C11 milestones 4a/4b/4c on Core ABI v5. Remaining work centers on **Chaosnet/PCAP Networking**, full `IVPV` mouse/RPC/`HOST:` (Waves 2–3), and **FrameThrower C11 Emulation (Milestones 4a–4c)**.

### Completed Architectural Milestones
| Plan | Status | Summary & Live Documentation |
| :--- | :---: | :--- |
| [`docs/cpu-acceleration-plan.md`](cpu-acceleration-plan.md) | `[DONE]` | 3-tier execution (`portable` / `avx512_c` / `avx512`), 256-page 4-GW-ready `IvoryDcache`, OS-independent SysV/Win64 Zen 4 hot assembly (~150 MIPS, 2.31× vs portable). Live ref: [`docs/emulator/core-and-acceleration.md`](emulator/core-and-acceleration.md). |
| [`docs/gui-scripting-windows-plan.md`](gui-scripting-windows-plan.md) | `[DONE]` | SDL3 + `microui` workbench (15/18 px antialiased Inter font, 6 floating windows incl. `Video Recording`, single-button `Bug Dump` `.zip`), `s7` Scheme `(define-machine ...)` & `call/cc` scheduler, portable 2-channel serial host, Windows MinGW-w64 + Wine 11 CI. Live ref: [`docs/emulator/gui-scripting-and-debug.md`](emulator/gui-scripting-and-debug.md). |
| [`docs/debugger-profiler-plan.md`](debugger-profiler-plan.md) | `[DONE]` | From-scratch 40-bit Ivory disassembler (`ivory_disasm.c`, canonical Lisp S-expr compatible with `ivasm`), read-only Genera symbol/stack/trap walker (`ivory_sym_walk.c`), symbolic `Bug Dump` traces, on-demand `sample-sym` `.folded` profiler, 4-tab `Debug & Snapshots` UI, cross-platform `scripts/xl1200-ctl.py`, and troubleshooting playbook. Live ref: [`docs/TROUBLESHOOTING.md`](TROUBLESHOOTING.md), [`docs/emulator/gui-scripting-and-debug.md`](emulator/gui-scripting-and-debug.md). |
| [`docs/assembler-disassembler-plan.md`](assembler-disassembler-plan.md) | `[DONE]` | Standalone portable ANSI Common Lisp multi-arch assembler/disassembler (`tools/ivasm/`, verified across SBCL, ECL & CLISP, 304/304 C↔CL golden checks, 0-diff real-media round-trips), Ivory Rev 4/4A + FrameThrower AVP/ASQ skeletons, and `:raw-words`/`:ifep-prom`/`:ifep-fep`/`:ifep-flod`/`:ibin-fasl` containers. Live ref: [`docs/ivory-assembler.md`](ivory-assembler.md). |
| [`docs/custom-boot-prom-plan.md`](custom-boot-prom-plan.md) | `[DONE]` | Clean-room open-source XL1200 Boot PROM v1.1 (`prom/`, `1,808` words: Merlin-II cache mode 2, dual 1bpp VRAM 8×8 font + Serial Ch.B console, SLB keyboard + serial input, 3s interruptible countdown, SCSI `0..6` discovery & interactive menu, FEPFS `FEP7..13:` & ISO-9660 `CART7..13:` CD-ROM boot, split `115988`/`115989` EPROMs) + IFEP 328 overlay SDK & live `custom-diag.flod` (`Show Emulator Info`). Live ref: [`docs/custom-boot-prom.md`](custom-boot-prom.md), [`docs/fep-internals-and-overlays.md`](fep-internals-and-overlays.md). |
| [`docs/memory-expansion-plan.md`](memory-expansion-plan.md) | `[DONE]` | Portable sparse demand-zero RAM backing (POSIX `mmap(MAP_NORESERVE)` + `madvise(MADV_DONTNEED)` / Win32 `VirtualAlloc`), authentic `8 MW` genuine-IFEP Bank 0 ceiling (`0x00000000..0x007FFFFF`), Merlin-II Expansion Memory Boards `#0`–`#2` (`0x10/0x20/0x30_000000`, 4 MW steps, up to `776 MW`), automatic read-only ECO nibble synthesis (`0xFFF5FFF1` → `0xFFF51111`), expansion-bank 24-bit PPN `IvoryDcache` coherence, O(touched) multi-bank COW checkpoints, sparse `.snap` v2 (`EBNK`) with v1 compatibility, and `Machine Setup` RAM presets & live bank split telemetry. |
| [`docs/vme-bus-plan.md`](vme-bus-plan.md) | `[DONE]` | Shared Merlin-II VMEbus & Cypress VIC068 bridge (`emu/src/vme_bus.c`, Core ABI v5): 8-slot `VmeDeviceOps` registry with A32/A24/A16 overlap & reserved vector `#x5F` rejection, direct master window (`0xC0000000..0xFFFFFFFF` + `0x88000040` `A31:30`/ASIZ/FC) and polled VME (`0x88000000..0x880002FF` + shuffled `0x88/98/A8/B8_000080`) with all 4 shuffle modes and big-endian lane placement (`lane 0 = D31:24`), authentic `VIC_BESR_VME_BERR` (`0x20` under `#x6F`) & Slave Buffer (`0x80000000`) faults, active-low VIC ICR1..7 IRQ aggregation + `IA=0` `val=8` IACK, hot-reload `vme_bus_rebind_ops()`, `vme-list` IPC command, and forward-compatible `VME0` `.snap` chunk. |
| [`docs/audio-plan.md`](audio-plan.md) | `[DONE]` | Authentic XL1200 console beeper (`VIDEO_CTRL` `0x4402C000<3:4>` + SLB `0x92` inverted 6-bit attenuation) via SDL3 48 kHz audio streams (`emu/src/sdl_audio.c`, 880/1320 Hz soft-clipped oscillator, 2 ms raised-cosine envelope, `-12 dBFS` cap, pause/halt silence), CLI/Scheme/IPC/`microui` controls, and virtual-clock `.wav` sidecar for `.y4m` recordings — zero Core ABI bump (`IVORY_CORE_ABI_VERSION == 5U`). |

### Remaining Next-Phase Plans (Ordered by Priority)
| Tier | Priority | Status | Plan | Scope | Core ABI Impact | Depends On |
| :---: | :---: | :---: | :--- | :--- | :---: | :--- |
| **Tier 1** | **1** | `[PARTIAL]` | [`docs/networking-chaosnet-plan.md`](networking-chaosnet-plan.md) | Lean real-world networking: `cbridge`/`CHUDP` Chaosnet (`0x0804`) + `libslirp` EtherType mux, Linux persistent/pre-existing TAP & PCAP/`AF_PACKET` (`veth`), Windows Npcap / TAP-Windows, macOS notes (lowest priority). *(Base 82586 + `libslirp` + Linux TAP already work.)* | **None** (`EthHostCallbacks` only) | — |
| **Tier 1.5** | **2** | `[DONE]` | [`docs/genera-pv.md`](genera-pv.md) *(Wave 1B)* | **Standalone `IVPV` Idle Yield Device** — VME A32 `0x10000000` (`emu/src/vme_ivpv.c`, `PV_REG_IDLE_YIELD`), zero-inner-loop-cost `cpu.c` slice exit, bounded condvar sleep in `main.c`, `--vme-ivpv` / `:vme-ivpv` & Machine Setup toggle *(host + core done; Genera scheduler hook in Waves 2–3)* | **None** (uses ABI v5 `vme_bus.c` + `pv_idle_yield_us`) | `vme-bus-plan.md` `[DONE]` |
| **Tier 2** | **3** | `[TODO]` | [`docs/genera-pv.md`](genera-pv.md) *(Waves 2–3)* | Full Host–Guest Paravirtualization: uncaptured mouse, bidirectional Solstice/UX-style RPC + **External RPC Sidecar Proxy**, zero-copy `HOST:` DMA filesystem, host clipboard, Genera `emulator-pv` system | **None** (uses ABI v5 `vme_bus.c`) | `vme-bus-plan.md` `[DONE]`, Wave 1B `[DONE]` |
| **Tier 2** | **4** | `[PARTIAL]` | [`docs/color-graphics-plan.md`](color-graphics-plan.md) | Authentic VMEbus color hardware: **Univision UDC-3400 Milestones 3a & 3b** (`emu/src/vme_univision.c`: 3× Bt458 RAMDACs, 8/24/32-bit + overlays, full Intel 82786 GP command-list interpreter & DP pan/zoom/wraparound, 60 Hz VBLANK/IRQ/IACK) + **dual-head SDL3** `[DONE]`; **FrameThrower static disassembly** ([`docs/hardware-reference/07-vme-color-graphics.md`](hardware-reference/07-vme-color-graphics.md)) `[DONE]` (Milestones 4a/4b/4c unblocked); **Symbolics FrameThrower C11 emulation (4a CCU / 4b BIT+ASQ stub / 4c Command-Queue HLE)** `[TODO]` | **None** (uses ABI v5 `vme_bus.c`) | `vme-bus-plan.md` `[DONE]` |
| **Tier 3** | **5** | `[PARTIAL]` | [`docs/platforms-and-ci-plan.md`](platforms-and-ci-plan.md) | Generic x86-64 fast assembly loop + Linux/Windows Release CI (Primary) → **ARM64 (`aarch64`) Linux & NEON/ASM** (Second Tier) → **macOS portability notes** (Lowest Priority). *(Linux/Win64 Nix & Wine builds already work.)* | **None** (runtime tier table) | — |
| **Tier 3** | **6** | `[TODO]` | [`docs/genera-pv.md`](genera-pv.md) *(Separate `IVFB` Card)* | Optional separate VME Linear Color Framebuffer card (`IVFB` at `0x1400_0000`, `screen_id = 1..4`) decoupled from `IVPV` | **None** (uses ABI v5 `vme_bus.c`) | `vme-bus-plan.md` `[DONE]`, `genera-pv.md` |
| **Tier 3** | **7** | `[PARTIAL]` | [`docs/genera-autoinstall-plan.md`](genera-autoinstall-plan.md) | Optional unattended Genera 8.3 layered-products installer (extending working base `install-genera-8.3-from-cdrom.sh` for C/Fortran/Pascal/Color/CLIM/Statice/Joshua + incremental world save) | **None** (Automation scripts only) | — |
| **Tier 3** | **8** | `[TODO]` | [`docs/multithreaded-io-plan.md`](multithreaded-io-plan.md) | **Optional / Hypothetical**: Multithreaded host-shell I/O (SPSC network/serial thread, async SCSI disk worker, quiescence barriers, deterministic fallback, profile-gated VME GPU offload) | **None** (Host-shell threads & SPSC rings) | — |

---

## 2. Architecture & Dependency Graph

```mermaid
flowchart TD
    subgraph DONE["Completed Foundations [DONE]"]
        DBG["debugger-profiler-plan.md\nDisasm, Symbol Walker, Bug Dump,\nsample-sym, Cross-Agent Skill"]
        ASM["assembler-disassembler-plan.md\nCL Multi-Arch Asm/Disasm (tools/ivasm/)\nLisp S-Expr, PROM/FEP/FLOD/IBIN"]
        PROM["custom-boot-prom-plan.md\nClean-Room Boot PROM v1.1 (3s Menu)\n+ IFEP 328 Overlays (.flod)"]
        MEM["memory-expansion-plan.md\nSparse RAM + Merlin Boards 0..2\n(8 MW Main + 0x10/20/30_000000)"]
        VME["vme-bus-plan.md\nvme_bus.c, VIC068 BERR/IRQ/IACK,\nDirect/Polled VME, ABI v5"]
        AUD["audio-plan.md\nVIDEO_CTRL + SLB Beep via SDL3\n+ Virtual-Clock .wav Sidecar"]
    end

    subgraph T1["Tier 1 — Zero Core ABI Break (Networking)"]
        NET["1. networking-chaosnet-plan.md\ncbridge/CHUDP + SLIRP Mux,\nTAP/PCAP (veth), Win Npcap"]
    end

    subgraph T15["Tier 1.5 — Early Paravirtual Idle Yield [DONE]"]
        IDLE["2. IVPV Idle Yield Device [DONE]\n(genera-pv.md Wave 1B)\nvme_ivpv.c + cpu.c exit + host sleep"]
    end

    subgraph T2["Tier 2 — Full Host-Guest PV & Authentic Color Hardware"]
        PV["3. genera-pv.md (Waves 2-3)\nUncaptured Mouse, HOST: FS, Clipboard,\nExternal RPC Sidecar Proxy"]
        CLR["4. color-graphics-plan.md [PARTIAL]\nUnivision 3a/3b (82786 GP+DP) [DONE]\nFT Disasm 07-vme [DONE] -> FT 4a-4c [TODO]"]
    end

    subgraph T3["Tier 3 — Portability, CI & Stretch Cards"]
        PLAT["5. platforms-and-ci-plan.md\nGeneric x86-64 ASM + CI -> ARM64 -> macOS"]
        IVFB["6. Separate VME Linear Color Card (IVFB)\n(Low Priority, Decoupled from IVPV)"]
    end

    DBG <-->|"Shared Lisp S-Expr"| ASM
    ASM --> PROM
    ASM -.->|"IBIN & Microcode Analysis"| CLR
    VME --> IDLE
    IDLE --> PV
    VME --> CLR
    PV --> IVFB
```

---

## 3. Shared Core ABI v5 & `_reserved` Slot Allocation Registry

All future plans MUST obey the frozen hot-reload struct sizes enforced by C11 `_Static_assert` in [`emu/src/cpu.c`](../emu/src/cpu.c) and [`emu/AGENTS.md`](../emu/AGENTS.md):

| Struct | Frozen Size | Currently Available `_reserved` | Planned Slot Allocations | Remaining Headroom |
| :--- | :---: | :--- | :--- | :---: |
| **`IvoryCpu`** | `4096U` | `_reserved[248]` (`1,984 B`) | None required by Tier 1–3 plans | `248` slots (`1,984 B`) |
| **`IvoryMem`** | `32768U` | `_reserved[936]` (`7,488 B`, 1 slot used by `IvoryMemBanks *banks`) | None remaining for Tier 1–3 plans | `936` slots (`7,488 B`) |
| **`MerlinBoard`** | `278528U` | `_reserved[1047]` (`8,376 B`; 1 slot used by `io0_polled_latch`, 2 slots by `VmeBus *vme` + `pv_idle_yield_us`/`_vme_pad`, 4 slots by `Xl1200AudioCallback`) | None remaining for Tier 1–3 plans | `1047` slots (`8,376 B`) |

> [!IMPORTANT]
> **Heap-Pointer Indirection Rule for VME Boards**: Rather than embedding large board state (such as `IvoryPvBoard`'s 4 KiB CLUTs, Univision's 8 MiB VRAM, or FrameThrower's microcode banks) directly inside `MerlinBoard`, **all** VME boards attach via `VmeBus *vme` (1 pointer slot in `MerlinBoard::_reserved`) using `VmeDeviceOps` defined in [`docs/vme-bus-plan.md`](vme-bus-plan.md). Only the single hot-loop `idle_yield_us` word (checked at `L_outer_reload` in `cpu.c`) sits inline on `MerlinBoard` for zero-pointer-chase slice exit.

### Disjoint VMEbus A32 Address Window Registry
| VME A32 Byte Range | Direct Ivory PMA (`:shuffle :none`) | Owner Card | Plan |
| :--- | :--- | :--- | :--- |
| `0x1000_0000 .. 0x1000_03FF` (`1 KiB`) | `0xC400_0000 .. 0xC400_00FF` | `IVPV` Paravirtual Control / Idle / Mouse / RPC | [`docs/genera-pv.md`](genera-pv.md) |
| `0x1400_0000 .. 0x15FF_FFFF` (`32 MiB`) | `0xC500_0000 .. 0xC57F_FFFF` | Optional separate `IVFB` Linear Color Card (Heads 1–4) | [`docs/genera-pv.md`](genera-pv.md) (Low Priority) |
| `0x9000_0000 .. 0x90FF_FFFF` (`16 MiB`) | Direct window (`direct_am.addr = 2`) | Univision UDC-3400 Color Board | [`docs/color-graphics-plan.md`](color-graphics-plan.md) |
| Probed slot (per `probe.ibin`) | Direct window | Symbolics FrameThrower (Photon + AVP) | [`docs/color-graphics-plan.md`](color-graphics-plan.md) |

---

## 4. Lightweight Utility Backlog (Non-PV Complements)

Small, self-contained improvements that fit naturally into existing shell tools without requiring a standalone plan:
- **`[DONE]` FEPFS file extract / inject (`ivory-fep-convert`)**: Added `--extract <file>` and `--inject <file>` commands to `emu/src/fep_convert.c` for moving individual Lisp/text/kernel/`.flod` files into or out of FEPFS disk images offline.
- **`[DONE]` Pure-C11 MacIvory APM / Classic HFS multi-volume converter (`ivory-fep-convert` + GUI)**: Extended `emu/src/fep_convert.c` and the `Disk & Image Tools` workbench to parse Apple Partition Maps and Classic HFS Catalog + Extents Overflow B-trees (including hidden `fInvisible=0x4000` `'IVRY'` files) and automatically convert and save all discovered FEPFS volumes as `<base>_<vol><ext>` with zero Rust or external dependencies.
- **Serial Ch.B / TCP PostScript Spooler**: Extend `serial_host.c` `file:` capture or a small helper script to auto-split Genera `Hardcopy` PostScript jobs (`%!PS` .. `^D`) into timestamped `.ps` files on the host.
- **SDL3 Desktop Polish**: Drag-and-drop (`SDL_EVENT_DROP_FILE`) to attach `.iso`/`.tap`/`.scm` files, HiDPI (`SDL_WINDOW_HIGH_PIXEL_DENSITY`) scaling polish, and an interactive Symbolics bucky-key cheat-sheet popup inside `View`.
