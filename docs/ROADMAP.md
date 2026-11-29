# Symbolics XL1200 Clean-Room Emulator (`emu/`) — Engineering Roadmap

> **Purpose**: Master index of completed and proposed architectural plans under [`docs/`](./), ordered by priority and dependency tier, together with the shared **Core ABI v5 & `_reserved` Slot Allocation Registry** so independent workstreams never collide on frozen struct sizes or VMEbus address windows.

---

## 1. Status & Priority Dashboard

### Completed Architectural Milestones
| Plan | Status | Summary & Live Documentation |
| :--- | :---: | :--- |
| [`docs/cpu-acceleration-plan.md`](cpu-acceleration-plan.md) | `[DONE]` | 3-tier execution (`portable` / `avx512_c` / `avx512`), 256-page 4-GW-ready `IvoryDcache`, OS-independent SysV/Win64 Zen 4 hot assembly (~150 MIPS, 2.31× vs portable). Live ref: [`docs/emulator/core-and-acceleration.md`](emulator/core-and-acceleration.md). |
| [`docs/gui-scripting-windows-plan.md`](gui-scripting-windows-plan.md) | `[DONE]` | SDL3 + `microui` workbench (15/18 px antialiased Inter font, 6 floating windows incl. `Video Recording`, single-button `Bug Dump` `.zip`), `s7` Scheme `(define-machine ...)` & `call/cc` scheduler, portable 2-channel serial host, Windows MinGW-w64 + Wine 11 CI. Live ref: [`docs/emulator/gui-scripting-and-debug.md`](emulator/gui-scripting-and-debug.md). |

### Proposed Next-Phase Plans (Ordered by Priority)
| Tier | Priority | Status | Plan | Scope | Core ABI Impact | Depends On |
| :---: | :---: | :---: | :--- | :--- | :---: | :--- |
| **Tier 1** | **1** | `[DONE]` | [`docs/debugger-profiler-plan.md`](debugger-profiler-plan.md) | Clean-room 40-bit Ivory disassembler (Lisp S-expr compatible), read-only Genera symbol/stack/register viewer, symbolic `Bug Dump` traces, lean on-demand `sample-sym`, plus cross-agent / Unix+Windows troubleshooting handbook & portable skill | **None** (Host shell only) | — |
| **Tier 1** | **2** | `[DONE]` | [`docs/assembler-disassembler-plan.md`](assembler-disassembler-plan.md) | Standalone portable ANSI Common Lisp multi-arch assembler/disassembler (`tools/ivasm/`, SBCL primary + ECL & CLISP portability gates), canonical Lisp S-expr syntax shared with `ivory_disasm.c`, Ivory Rev 4/4A + FrameThrower skeleton, `IFEP prom`/`.fep`/`.flod`/`.ibin` container parsers & emitters | **None** (Standalone CL tool) | — |
| **Tier 1** | **3** | `[TODO]` | [`docs/audio-plan.md`](audio-plan.md) | Authentic XL1200 console beeper (`VIDEO_CTRL` `0x4402C000` `<3:4>` + SLB beep/volume) via SDL3 audio streams, UI mute/volume, optional `.wav` sidecar for `.y4m` | **None** (`Xl1200Console` event ring) | — |
| **Tier 1** | **4** | `[PARTIAL]` | [`docs/networking-chaosnet-plan.md`](networking-chaosnet-plan.md) | Lean real-world networking: `cbridge`/`CHUDP` Chaosnet (`0x0804`) + `libslirp` EtherType mux, Linux persistent/pre-existing TAP & PCAP/`AF_PACKET` (`veth`), Windows Npcap / TAP-Windows, macOS notes (lowest priority). *(Base 82586 + `libslirp` + Linux TAP already work.)* | **None** (`EthHostCallbacks` only) | — |
| **Tier 1** | **5** | `[TODO]` | [`docs/memory-expansion-plan.md`](memory-expansion-plan.md) | Sparse host RAM backing (`mmap`/`VirtualAlloc`), safe Zone-31 ceiling (`<= 127.875 MW`), Merlin-II expansion boards 0–2 (`0x10000000`..`0x30000000`, up to `895.875 MW`), multi-region `.snap`/COW scaling | **1 ptr slot** in `IvoryMem::_reserved` | — |
| **Tier 1.5** | **6** | `[DONE]` | [`docs/custom-boot-prom-plan.md`](custom-boot-prom-plan.md) | Clean-room open-source XL1200 Boot PROM (`prom/`, SCSI-only WD33C93A + Merlin-II cache mode 2 + FEPFS `FEP7:` & ISO-9660 `CART11:` CD-ROM IFEP kernel boot) → Phase 2 deep IFEP analysis ([`docs/fep-internals-and-overlays.md`](fep-internals-and-overlays.md)), custom `.flod` overlays & live new FEP command | **None** (Genuine guest firmware) | `assembler-disassembler-plan.md` |
| **Tier 1.5** | **7** | `[TODO]` | [`docs/vme-bus-plan.md`](vme-bus-plan.md) | Shared Merlin-II VMEbus & VIC068 bridge (`vme_bus.c`, `VmeDeviceOps`, direct `0xC0000000+` & polled `0x88000040..0x88000140`, 4 shuffle modes, BERR/IRQ/IACK, disjoint A32 slot registry) | **ABI v5** (`1 ptr slot` in `MerlinBoard::_reserved`) | — |
| **Tier 1.5** | **8** | `[TODO]` | [`docs/genera-pv.md`](genera-pv.md) *(Wave 1B)* | **Standalone `IVPV` Idle Yield Device** — 1-register VME idle hint (`PV_REG_IDLE_YIELD`), condvar sleep in `main.c`, ~20-line Genera scheduler hook for ~0% idle host CPU | Uses `vme-bus-plan.md` | `vme-bus-plan.md` |
| **Tier 2** | **9** | `[TODO]` | [`docs/genera-pv.md`](genera-pv.md) *(Waves 2–3)* | Full Host–Guest Paravirtualization: seamless uncaptured mouse, bidirectional Solstice/UX-style RPC + **External RPC Sidecar Proxy**, zero-copy `HOST:` DMA filesystem, host clipboard | Uses `vme-bus-plan.md` | `vme-bus-plan.md` |
| **Tier 2** | **10** | `[TODO]` | [`docs/color-graphics-plan.md`](color-graphics-plan.md) | Authentic VMEbus color hardware: Univision UDC-3400 (3× Bt458 RAMDACs + Intel 82786 GP) → Symbolics FrameThrower (Photon + AVP), dual-head SDL3 + `microui` | Uses `vme-bus-plan.md` | `vme-bus-plan.md` |
| **Tier 3** | **11** | `[PARTIAL]` | [`docs/platforms-and-ci-plan.md`](platforms-and-ci-plan.md) | Generic x86-64 fast assembly loop + Linux/Windows Release CI (Primary) → **ARM64 (`aarch64`) Linux & NEON/ASM** (Second Tier) → **macOS portability notes** (Lowest Priority). *(Linux/Win64 Nix & Wine builds already work.)* | **None** (runtime tier table) | — |
| **Tier 3** | **12** | `[TODO]` | [`docs/genera-pv.md`](genera-pv.md) *(Separate `IVFB` Card)* | Optional separate VME Linear Color Framebuffer card (`IVFB` at `0x1400_0000`, `screen_id = 1..4`) decoupled from `IVPV` | Uses `vme-bus-plan.md` | `vme-bus-plan.md`, `genera-pv.md` |
| **Tier 3** | **13** | `[PARTIAL]` | [`docs/genera-autoinstall-plan.md`](genera-autoinstall-plan.md) | Optional unattended Genera 8.3 layered-products installer (extending working base `install-genera-8.3-from-cdrom.sh` for C/Fortran/Pascal/Color/CLIM/Statice/Joshua + incremental world save) | **None** (Automation scripts only) | — |

---

## 2. Architecture & Dependency Graph

```mermaid
flowchart TD
    subgraph T1["Tier 1 — Zero Core ABI Break (Tooling, Host Shell & Sparse RAM)"]
        DBG["1. debugger-profiler-plan.md<br/>Disasm, Symbol Walker, Bug Dump,<br/>sample-sym, Cross-Agent Skill"]
        ASM["2. assembler-disassembler-plan.md<br/>CL Multi-Arch Asm/Disasm (SBCL/ECL/CLISP)<br/>Lisp S-Expr, PROM/FEP/FLOD/IBIN"]
        AUD["3. audio-plan.md<br/>VIDEO_CTRL + SLB Beep via SDL3"]
        NET["4. networking-chaosnet-plan.md<br/>cbridge/CHUDP + SLIRP Mux,<br/>TAP/PCAP (veth), Win Npcap"]
        MEM["5. memory-expansion-plan.md<br/>Sparse RAM + Merlin Boards 0..2<br/>(127.875 MW / 895.875 MW)"]
    end

    subgraph T15["Tier 1.5 — Custom Firmware, VMEbus Foundation & Early Idle"]
        PROM["6. custom-boot-prom-plan.md<br/>Clean-Room SCSI/CD-ROM Boot PROM<br/>+ IFEP Deep-Dive &amp; Custom .flod Overlays"]
        VME["7. vme-bus-plan.md<br/>vme_bus.c, VIC068 BERR/IRQ/IACK,<br/>Direct/Polled VME, ABI v5"]
        IDLE["8. IVPV Idle Yield Device<br/>(genera-pv.md Wave 1B)<br/>~0% Idle Host CPU"]
    end

    subgraph T2["Tier 2 — Full Host-Guest PV & Authentic Color Hardware"]
        PV["9. genera-pv.md (Waves 2-3)<br/>Seamless Mouse, HOST: FS, Clipboard,<br/>External RPC Sidecar Proxy"]
        CLR["10. color-graphics-plan.md<br/>Univision UDC-3400 &amp; FrameThrower<br/>(SDL3 Dual-Head + microui)"]
    end

    subgraph T3["Tier 3 — Portability, CI & Stretch Cards"]
        PLAT["11. platforms-and-ci-plan.md<br/>Generic x86-64 ASM + CI -> ARM64 -> macOS"]
        IVFB["12. Separate VME Linear Color Card (IVFB)<br/>(Low Priority, Decoupled from IVPV)"]
    end

    DBG <-->|"Shared Lisp S-Expr"| ASM
    ASM --> PROM
    ASM -.->|"IBIN &amp; Microcode Analysis"| CLR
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
| **`IvoryMem`** | `32768U` | `_reserved[937]` (`7,496 B`) | `memory-expansion-plan.md`: `IvoryMemBanks *banks` (**1** `uint64_t` slot) | `936` slots (`7,488 B`) |
| **`MerlinBoard`** | `278528U` | `_reserved[1054]` (`8,432 B`) | `vme-bus-plan.md`: `VmeBus *vme` (**1** `uint64_t` slot) + `uint32_t idle_yield_us` & `uint32_t _vme_pad` (**1** `uint64_t` slot) | `1052` slots (`8,416 B`) |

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
- **Serial Ch.B / TCP PostScript Spooler**: Extend `serial_host.c` `file:` capture or a small helper script to auto-split Genera `Hardcopy` PostScript jobs (`%!PS` .. `^D`) into timestamped `.ps` files on the host.
- **SDL3 Desktop Polish**: Drag-and-drop (`SDL_EVENT_DROP_FILE`) to attach `.iso`/`.tap`/`.scm` files, HiDPI (`SDL_WINDOW_HIGH_PIXEL_DENSITY`) scaling polish, and an interactive Symbolics bucky-key cheat-sheet popup inside `View`.
