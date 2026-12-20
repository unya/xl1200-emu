# Full-Fidelity Symbolics FrameThrower (Photon Rev 2) Emulation

*   **Author:** Paweł Lasek
*   **Status:** Implemented & Verified (`[DONE]` — Phases 1 & 2, Core ABI v6, Wave 1–5 Optimizations incl. Planar AVX2 DP, Strict-W^X ASQ & FPU JITs, 4B Lockstep, Runtime AVX-512VL)
*   **Date:** 2026-12-09 (Implemented 2026-12-13)

> [!NOTE]
> **Implementation Status (2026-12-13)**: Both **Phase 1** (strict 4-board 56-bit ASQ LLE, ABI v6, `VFT0` v3 snapshots, `IvoryCheckpoint` COW rewind, `debug_ctl ft`, `--framethrower-mode auto|hle|lle`, `--framethrower-strict`) and **Phase 2** (opt-in TI `TMS34082` FPU behind `--framethrower-fpu` + `tools/ivasm/src/arch/framethrower/tms34082.lisp`) plus **Waves 1–5 acceleration** (native planar VRAM, isolated AVX2 DP leaf TU `ft_dp_simd.c`, strict-W^X x86-64 ASQ superblock/trace JIT `ft_asq_jit_x64.c`, opportunistic 4-board lockstep, strict-W^X SSE2/EVEX 22-reg `TMS34082` FPU JIT `ft_fpu_jit_x64.inc`, and runtime-gated inline 256-bit EVEX `AVX-512VL`/`DQ`/`BW`/`VBMI2` DP/funnel-shift/P3 stubs) are implemented in `emu/src/{vme_framethrower,ft_hle,ft_asq_lle,ft_asq_jit_x64,ft_dp_simd,ft_fpu_34082,ft_snapshot}.c` and verified (`23/23` unit suites across GCC, Clang 21 `-Werror` portable, and Windows MinGW-w64+Wine; `86/86` strict zero-error Rev-2 `PHOTON-DIAGNOSTICS:*`; `CHECK-FOR-FPU` + `9/9 PHOTON-FPU:*` + ASQ `Fpu-Routine [86]`; `39/39` non-VSYNC HLE↔LLE lockstep; 3-way `AVX-512VL`/`avx2`/`portable` bit-exact differential tests; `7/7` live Genera 8.3 Color LLE checks; `6/6` Puppet E2E; `0` live RWX VMAs; `0` writable `.data`/`.bss` across `core/*.o`; `131.4 Mcyc/s` 1B draw / `32.1 Mcyc/s`/b 4B draw / `18.2 Mcyc/s`/b 4B Draw+IB / `7.06 µs/call` 8×8 FPU). All 4 Open Questions below are resolved.

--------------------------------------------------------------------------------

## Overview

This design expands the C11 Symbolics FrameThrower (Photon Rev 2) VMEbus color graphics card emulator ([`emu/src/ft/vme_framethrower.c`](../../emu/src/ft/vme_framethrower.c)) from a 41-opcode High-Level Emulation (HLE) command-queue accelerator to a strict, cycle-accurate Low-Level Emulation (LLE) engine capable of executing unmodified and custom 56-bit Address Sequencer (ASQ) microcode across 1-board (`:SINGLE-BOARD`) and 4-board (`:FOUR-BOARD`) Photon Rev 2 topologies.

The work is structured in two phases:

*   **Phase 1 — Strict 4-Board ASQ LLE, Structural Refactor & Checkpoint Coherency**: Emulate independent per-board Weitek `XL-8136` (PSU) + `XL-8137` (IPU) cores, Symbolics' custom Iguana-family `PHOTON ASQ` companion ASIC, per-board 8× `L1A3686` Drawing Processors (DPs), P3 interboard FIFOs, and per-scanline LLE video sync/BIT interrupts in portable ISO C11. Preserve the existing 41-opcode HLE as the default path under `--framethrower-mode auto` when unmodified stock microcode is loaded, automatically switch to pure LLE when modified or custom microcode is detected, and extend `IvoryCheckpoint` (`Ctrl+F5`) and `VFT0` snapshots so host and FrameThrower state stay synchronized.
*   **Phase 2 — Optional Texas Instruments `TMS34082` FPU**: Decode the 20 `PHOTON-FPU:*` records (`[76..95]` in `microload-74.ibin`, which load standalone 32-bit `TMS34082` programs into Scratchpad `0x0000..0x0FFF`) and add opt-in (`--framethrower-fpu`, off by default) `TMS34082` host-independent execution to the Phase 1 LLE core.

Hardware register definitions, microcode layouts, and pipeline diagrams are documented in [`docs/framethrower-architecture-and-pipelines.md`](../framethrower-architecture-and-pipelines.md) and [`docs/hardware-reference/07-vme-color-graphics.md`](../hardware-reference/07-vme-color-graphics.md).

## The Problem

The shipped FrameThrower implementation (`emu/src/ft/vme_framethrower.c`, Milestones 4a–4c) intercepts 41 of the 289 `*MAIN-QUEUE*` command opcodes defined by Genera 8.3 (`command-queue.ibin`) and never executes the 56-bit ASQ microinstructions stored in `MICROCODE-BANK-0` (`<31:0>`) and `MICROCODE-BANK-1` (`<23:0>`). This creates four concrete user-facing gaps:

1.  **Incomplete Genera 8.3 & S-Graphics Coverage**: The remaining 248 official `*MAIN-QUEUE*` opcodes — including S-Paint soft-matte compositing and dithering (`51..83`), image filters and 2D transforms (`36..50, 236..250`), color-space conversions and lookup tables (`21..35`), 3D geometry and Z-buffering (`84..90, 233, 269`), shading (`227..235`), RLE/RLD (`285..286`), and 136 internal ASQ register accessors and self-tests (`91..226`) — fail with `FT_SPAD_ERROR_FLAG` (`0x405A`). Writing and maintaining hand-coded C HLE for all 248 opcodes duplicates the authentic microcode, requires mocking 136 hardware-internal register/diagnostic routines, and has no bit-exact hardware oracle.
2.  **No Support for Modified or Custom Microcode**: Developers and preservationists cannot run patched stock microcode, Symbolics' 248 `PHOTON-DIAGNOSTICS:*` self-test routines, or custom homebrew microcode (such as a FrameThrower port of Doom intended to transfer to physical Photon Rev 2 hardware). Because the current emulator ignores `MICROCODE-BANK-0/1` contents and executes HLE synchronously inside VME doorbell writes, custom microcode never runs and continuous microcode render loops cannot coexist with the host CPU.
3.  **Single-Board State Assumptions in 4-Board Mode**: Primary-source disassembly of `INTERBOARD-MOVE` (`#x24EE`) and `INTERBOARD-TEST` (`#x4C6A`) in `microload-74.ibin` shows that the 4 Photon boards do not run in pure SIMD lockstep; each board reads `MAIN-CONTROL.COMPONENT<4:3>` and diverges into independent sender/receiver paths over the P3 interboard bus. Current emulator state still stores Drawing Processor registers globally on `FrameThrowerCard` and interleaves 4-board VRAM as 32-bit RGBA rather than modeling per-board 8× DP ownership over per-board 8 MiB VRAM.
4.  **Rewind & Inspection Blind Spots**: In-memory COW checkpoints (`IvoryCheckpoint`, `Ctrl+F5`) omit VMEbus cards, so rewinding while FrameThrower is active desynchronizes Ivory RAM/PC from FrameThrower scratchpad, `*FRAME-POINTER*`, and VRAM. Furthermore, `debug_ctl` has no FrameThrower ASQ inspection, disassembly, or hardware-hazard diagnostics, and `bug_report.c` dumps only `boards[0]` summary registers.

## Goals

### Phase 1 — Strict 4-Board ASQ LLE & Infrastructure
*   **Full Stock Microcode Execution**: Pass all 248 `PHOTON-DIAGNOSTICS:*` self-tests from `microload-74.ibin` in LLE, and boot and run Genera 8.3 Color and S-Graphics (all non-FPU, non-AVP opcodes across `0..288`, plus `*VERTICAL-QUEUE*` and sync/BIT interrupts) end-to-end under `--framethrower-mode lle` on both 1-board and 4-board topologies.
*   **Hardware-Transferable Custom Microcode**: Enforce real Photon Rev 2 pipeline and timing constraints (dual `CA<31>`-indexed 3-word read FIFOs with +3-cycle fast and +4-cycle slow local latency before `ld`, `XL-8136` branch delay slots and `ovneut`/`revneut` neutralization, 32-deep hardware call/loop stack, iterative `XL-8137` `mul`/`div` `.am`/`.al` steps and `div`+`ABORT` erratum, `uNO-PREEMPT` 4-cycle bound, P3/DP FIFO backpressure, and per-scanline `EXT1` sync-interrupt execution) so custom microcode written on the emulator (e.g., FrameThrower Doom) runs unmodified on physical Photon Rev 2 silicon.
*   **Preserved Default HLE & Automatic Checksum Switchover**: Default `--framethrower-mode auto` to current behavior (existing 41-opcode HLE on checksum-matched stock Main+Sync microcode and all-zero unit-test banks), automatically switch to pure LLE at `ASQ-RESET_N` / `RUN` `0→1` boundaries whenever any board's microcode is modified or custom, fault/log with a non-hanging error and explicit `--framethrower-mode lle` recovery hint on unimplemented stock opcodes (> 41) in HLE, and keep `--framethrower-mode hle` bypassing hash checks unconditionally as a legacy rollback escape hatch.
*   **Verified Parity Between Existing HLE and LLE**: Pass a dual-instance differential lockstep test suite across all 41 existing HLE opcodes on stock `Photon-Main-Microcode`, asserting bit-exact architectural outputs (per-board VRAM, return values, final `*FRAME-POINTER*`, RAMDAC, VME IRQs, error flags) with LLE treated as authoritative.
*   **Deterministic Single-Threaded Execution & Rewind Safety**: Run 1–4 independent Photon boards deterministically inside `libivory_core` (zero OS/POSIX/Win32 headers, zero host threads, zero mutable `.data`/`.bss` globals, bounded `< 4 ms` per-tick hold on `rt->state_mu`, active-LLE suppression of Ivory `slice_idle` stalls, and bit-exact `IvoryCheckpoint` + input-log replay). Extend `IvoryCheckpoint` (`Ctrl+F5`) via an opaque cross-DLL COW bridge so rewind restores VRAM, scratchpad, microcode, and ASQ state coherently.
*   **Safe Upgrades & Live Diagnostics**: Deliver ABI v5→v6 with pre-unload hot-reload validation, tagged `VFT0` v3 snapshots with read-only v2 de-interleaving upgrade and Pass-1 core dry-run validation, non-invasive hardware-hazard reporting (`--framethrower-strict`), side-effect-free `VmeDeviceOps.peek`, `debug_ctl ft` live debugging commands, and 4-board ASQ/hazard dumps in `bug_report.c`.

### Phase 2 — Optional Texas Instruments `TMS34082` FPU
*   **Opt-In FPU Emulation**: After decoding the `TMS34082` instruction subset exercised by `microload-74.ibin` records `[76..95]` in `tools/ivasm/`, emulate the optional **TI `TMS34082`** 64-bit Floating-Point Graphics Processor (running in host-independent mode out of shared 32K×32-bit Scratchpad at `0x0000`) behind `--framethrower-fpu` (off by default, so Genera's Scratchpad-execution `CHECK-FOR-FPU` probe reports absent), supporting `FPU-CONTROL.FPU-RESET<20>` (`+0x403C0`), `*FPU-SCRATCH*` (`0x0000..0x0FFF`), ASQ `COINT` polling via `FPCN` (`cop #xF80000`, `uCBUS<20:19>=3`), and FPU-accelerated transforms (`opcodes 270..271, 283..284, 287`) in LLE.

## Non-Goals

*   **Expanding HLE Beyond the Existing 41 Opcodes**: All new HLE opcode implementations are shelved until Phase 1 LLE is complete and real profiling identifies specific bottlenecks that justify differential HLE fast paths.
*   **Hybrid Per-Opcode HLE→LLE Fallthrough**: Deferred until pure LLE is proven; Phase 1 latches HLE or LLE strictly per reset epoch.
*   **HLE Emulation of Internal Register/Diagnostic Opcodes (`91..226`)**: These 136 opcodes belong exclusively to LLE and will not be mocked in HLE.
*   **x86-64 SIMD Intrinsics & `--framethrower-accel` CLI Flags**: Deferred until portable ISO C11 LLE is profiled; no placebo acceleration flags ship in Phases 1–2.
*   **Dynamic JIT Recompilation of 56-Bit ASQ Microcode**: Out of scope for Phases 1–2.
*   **AVP Broadcast Video Capture Boards**: External `NTSC/PAL-AVP`, `601-AVP`, and `UNIVERSAL-AVP` digitizers and live DVC video capture (`opcodes 88..89, 230`) remain out of scope (note: the 5 internal double-buffered `PHOTON ASQ` framegrabber AD-bus registers and `EXT2`/`uMISC=7` interrupt plumbing *are* implemented in Phase 1 LLE so `PHOTON-DIAGNOSTICS:*` and opcodes `91..226` pass).
*   **4-Board Pure SIMD Lockstep Across One PC**: Falsified by divergent `MAIN-CONTROL.COMPONENT<4:3>` paths in stock microcode.
*   **In-Emulator 56-Bit ASQ Assembler**: Authoring/assembling custom microcode belongs in `tools/ivasm/` as a separate companion task.
*   **Analog Electrical Timing**: Sub-cycle `Bt438KC` PLL/EEPOT electrical modeling and unmeasured VMEbus arbiter wait-state jitter outside diagnostic-verified behavior are out of scope.

## Open Questions

*(Primary Photon/Iguana hardware design specifications have **retired Open Questions 1, 2, and the architectural half of 4**, and narrowed Open Question 3 to software protocol only. Resolved hardware specs are captured inline in §§2–4 and §8 below.)*

*   **Question 1 — RESOLVED (`MICROCODE-BANK-1` & `PHOTON ASQ` ASIC Truth Tables)**: All 24 bits of `MICROCODE-BANK-1 <23:0>` (`uInstruction <55:32>`), `uMEM/DP <5:0>`, `uNO-PREEMPT <6>`, `uPIXEL-PATH <13:7>`, `uPIXEL-PIPE <15:14>`, `uDP-ADDR-GEN <16>`, `uDIFF-ENG <17>`, `uMISC <20:18>`, `uADDR-GEN <21>`, spare `<22>` (verified `0` across all 153,198 words of `microload-74.ibin`), `uALT-AD-BUS-ADDR <23>`, `uCBUS<20:19>` `FPCN` mux, `#o137` Refresh Count Reset, dual `CA<31>`-indexed 3-word read FIFOs (+3 fast / +4 slow), Diff Engine/Draw Data sub-cycle ordering, `pix-mult-prod-fudged` `/254` rounding, VDRAM split shift-register transfers, and the DP Addr Gen RAS quirk are now fully specified (see §3). Only two minor spec-vs-schematic checks remain in Gate 0 against `microload-74.ibin`: `uPIXEL-PATH<6:4>` values `1`/`2` (Source vs. Mask FIFO) and RAMDAC DMA bit `24`/`25` + `C0` polarity.
*   **Question 2 — RESOLVED (Sync-Interrupt Cadence & Inter-Board Coupling)**: The ASQ Sync Engine is a 10-bit counter clocked at `Pixel Clock / 4` that asserts `XL-8136 EXT1` **once per horizontal scanline** (and twice per line during 2H vertical equalization/serration pulses; ~189 ASQ cycles @ 12 MHz for 63.657 kHz Sony), cleared by `uMISC = 3` (Sync Acknowledge), NOT per BIT block or per VBLANK. BIT traversal is 100% ASQ microcode in Scratchpad. The complete P3/chassis inter-board signal set is: (1) 8-bit Interboard Data Bus + per-board RX FIFOs, (2) 4 open-collector wired-OR handshake lines (`INTERBOARD-CONTROL`), (3) bidirectional `BACKPLANE SYNC`, (4) private VME `wait`/DTACK synchronization, and (5) VMEbus Global Broadcast / DP busing (see §2 and §4).
*   **Question 3 (Phase 1 Gate 0 — Guest Lisp Error Handshake on Unimplemented HLE Opcodes)**: All hardware host↔ASQ signaling channels are now resolved (`Scratchpad` mailboxes, `ASQ-COMMUNICATION<7:4>` VME-writable `BUS STATUS`, `MAIN-CONTROL.INTERRUPT<19>` = level `EXT4` dismissed by `uMISC=4`, RORA `VMEBUS-INTERRUPT`, and `VIDEO-CONFIGURATION<15:14>`), and Photon silicon has no hardware command-opcode trap. The sole remaining question is software-level: when stock Genera in default `--framethrower-mode auto` (41-opcode HLE) submits an unimplemented stock opcode (> 41), what exact Scratchpad / `*FRAME-POINTER*` / `*ERROR-FLAG*` (`0x405A`) / IRQ sequence does `command-queue.ibin` expect so Genera reports a Lisp error cleanly rather than hanging in `WAIT-UNTIL-MICROCODE-DONE`?
*   **Question 4 — ARCHITECTURALLY RESOLVED, NARROWED TO `TMS34082` ISA SUBSET (Phase 2 Gate)**: The optional Photon FPU is a **Texas Instruments `TMS34082`** 64-bit Floating-Point Graphics Processor (NOT a Weitek `XL-3132`), operating in host-independent mode out of shared 32K×32-bit Scratchpad at `0x0000`, controlled by `FPU-CONTROL.FPU-RESET<20>`, polled by ASQ via `FPCN` (`cop #xF80000`, `uCBUS<20:19>=3`), and probed by `CHECK-FOR-FPU` via Scratchpad code execution (NOT `ID-PROM[27]`). `microload-74.ibin` records `[76..95]` are 10 Rev-1 + 10 Rev-2 `TMS34082` binaries loaded via `op 0` at Scratchpad `0x0000` (`Fpu-Routine` = 3,369 words + 9 diagnostics). The narrowed Phase 2 Gate question is strictly: what exact `TMS34082` instruction subset, internal control/status register fields (`CR`), and IEEE-754 single/double rounding/exception behaviors are exercised by records `[76..95]`?

## Critical User Journeys (CUJs)

### CUJ 1: Stock Genera 8.3 Color Desktop Under Default `--framethrower-mode auto`

*   **Given**: A user boots Genera 8.3 with `--color framethrower` (4-board or 1-board) using default `--framethrower-mode auto` and stock `microload-74.ibin`.
*   **When**: Genera loads unmodified `Photon-Main-Microcode` plus any of the 62 stock `Photon-Sync-Microcode` programs, pulses `ASQ-RESET_N` and sets `MAIN-CONTROL.RUN = 1`, and renders desktop windows, text, lines, rectangles, circles, stipples, and bitblts (the 41 supported opcodes).
*   **Then**: Region-aware per-board microcode checksums match the stock manifest; FrameThrower latches HLE mode, renders at native C speed, passes `CHECK-INTERBOARD-BUS`, and logs zero spurious switchover messages. If the user subsequently launches an S-Graphics feature that submits an unimplemented stock opcode (> 41), FrameThrower records `FT_SPAD_ERROR_FLAG`/`FT_SPAD_ERROR_PC`, emits a rate-limited diagnostic naming the opcode, board slot, and `--framethrower-mode lle` recovery flag, and avoids hanging the host emulator.

### CUJ 2: Full Genera S-Graphics & 248 Hardware Diagnostics Under `--framethrower-mode lle`

*   **Given**: A user launches `ivory-xl1200 --color framethrower --framethrower-mode lle` (1-board or 4-board) with stock `microload-74.ibin`.
*   **When**: Genera boots the Color System, runs `CHECK-INTERBOARD-BUS`, executes S-Paint soft-matte compositing, image filters, 3D Z-buffer rendering, `*VERTICAL-QUEUE*` commands, or runs the 248 `PHOTON-DIAGNOSTICS:*` microcode self-tests.
*   **Then**: All active Photon boards execute authentic 56-bit horizontal microcode (including divergent `MAIN-CONTROL.COMPONENT<4:3>` P3 interboard paths and LLE sync/BIT interrupts) deterministically without freezing SDL3 or `debug_ctl` IPC, all 248 diagnostics pass, and all 41 HLE-covered opcodes match HLE bit-for-bit on architectural outputs.

### CUJ 3: Authoring & Debugging Hardware-Transferable Custom Microcode (e.g., FrameThrower Doom)

*   **Given**: A developer launches `ivory-xl1200 --color framethrower --framethrower-strict` (in default `--framethrower-mode auto`) and uploads custom or patched 56-bit ASQ microcode to `MICROCODE-BANK-0/1` on one or more boards, then pulses `ASQ-RESET_N` and sets `MAIN-CONTROL.RUN = 1`.
*   **When**: The custom microcode executes a continuous render loop (never returning to `*EXECUTE-WAIT`), communicates across boards via P3 FIFOs, drives BIT scanout via sync interrupts, or accidentally triggers a hardware hazard (such as issuing `ld` fewer than 3 cycles after a scratchpad read strobe or misusing an `XL-8136` delay slot).
*   **Then**: Checksum verification detects the non-stock microcode on reset, logs a single transition message naming the diverging board/bank/address, and latches pure LLE. The emulator executes authentic silicon behavior (returning stale data on early `ld` rather than silently fixing it) while `--framethrower-strict` records/reports the exact board, micro-PC, and violated hardware rule. The host CPU, SDL3 UI, and `debug_ctl ft` commands (`ft status`, `ft regs`, `ft disasm`, `ft step`, `ft hazards`) remain responsive and side-effect-free via `.peek`.

### CUJ 4: Time-Travel Rewind (`Ctrl+F5`) & Legacy `VFT0` v2 Snapshot Upgrade

*   **Given**: A user has either (a) an existing `VFT0` v2 `.snap` saved from a pre-Phase-1 Genera Color session, or (b) an active Phase 1 LLE/HLE session with periodic COW auto-checkpoints enabled.
*   **When**: The user loads the legacy v2 `.snap` file (`--load`), or presses `Ctrl+F5` / runs `ckpt restore` across heavy VRAM rendering or an `ASQ-RESET_N` microcode reload.
*   **Then**: Pass-1 dry-run validation (`vme_framethrower_validate()`) checks the entire `VFT0` payload before mutating live state. A valid v2 snapshot upgrades cleanly in memory (de-interleaving 4-board VRAM into per-board planar buffers, splitting shared DP registers across boards, and staying safely in HLE if `asq_running == true` with no `ASQ0` state). On `Ctrl+F5` rewind, FrameThrower registers, ASQ state, scratchpad, microcode, and dirty 4 KiB VRAM pages restore atomically alongside Ivory RAM/CPU, derived micro-op caches and microcode hashes rebuild automatically, and `ivory_ckpt_memory_bytes()` accurately accounts for FrameThrower COW pages.

### CUJ 5: Phase 2 Opt-In Texas Instruments `TMS34082` FPU

*   **Given**: A user launches `ivory-xl1200 --color framethrower --framethrower-mode lle --framethrower-fpu` (after Phase 2 lands).
*   **When**: Genera runs `CHECK-FOR-FPU` (loading the 7-word `TMS34082` probe into Scratchpad `0..6` and pulsing `FPU-CONTROL.FPU-RESET<20>`), loads the `PHOTON-FPU:*` Scratchpad binaries (`[76..95]`), and executes FPU-accelerated 3D transforms (`opcodes 270..271, 283..284, 287`) or FPU self-tests (`PHOTON-TEST-BOTH-FPU`, `Fpu-Test-*`).
*   **Then**: `CHECK-FOR-FPU` observes `Scratchpad[20] == -1` (`FPU-EXISTS = T`), the `TMS34082` executes host-independent programs directly out of shared Scratchpad starting at `0x0000`, ASQ polls `COINT` via `FPCN` (`cop #xF80000`), FPU self-tests pass, and `VFT0` v3 snapshots persist FPU state in an `FPU0` TLV sub-chunk. When `--framethrower-fpu` is omitted (default), `CHECK-FOR-FPU` observes `Scratchpad[20] == 0` (`FPU-EXISTS = NIL`) and existing non-FPU worlds and snapshots behave unchanged.


## Technical Plan (Architecture)

### 1. Component Topology & Translation-Unit Decomposition

The current 3,608-line monolith (`emu/src/ft/vme_framethrower.c`) is split into focused translation units behind a core-private header (`emu/src/ft/ft_internal.h`) and centralized `FT_CORE_OBJS` / `FT_TEST_OBJS` lists in `emu/Makefile`. All core objects preserve pure ISO C11 (zero OS/POSIX/Win32/SDL headers) and zero writable `.data`/`.bss` globals (verified by `readelf -WS`; all decode tables and microcode checksum manifests are `static const`).

```mermaid
flowchart TD
    subgraph SHELL["Host Shell (ivory-xl1200)"]
        MAIN["main.c (emu_thread, rt->state_mu, slice_idle guard)"]
        SNAP["snapshot.c (VFT0 Pass-1/2 + IvoryCheckpoint byte-page COW pool)"]
        DBG["debug_ctl.c (ft status/regs/disasm/spad/bit/step/hazards)"]
        BUG["bug_report.c (4-board report.txt + color-screen.ppm + config.scm)"]
        CFG["emu_script.c + core_loader.c (ABI v6 pre-unload ctx validation)"]
    end

    API["IvoryCoreApi (ABI v6: FrameThrowerConfig, validate, COW bridge, ext status)"]

    subgraph CORE["libivory_core.so / .dll (Zero OS Headers, Zero Writable Globals)"]
        VME["vme_bus.c (VmeDeviceOps + optional .peek / .on_rebind)"]
        FT_TOP["vme_framethrower.c (VME decode, registers, RAMDAC, BIT scanout, mode latch, scheduler)"]
        FT_HLE["ft_hle.c (Existing 41-opcode HLE + rate-limited unimpl fault)"]
        FT_LLE["ft_asq_lle.c (XL-8136 PSU, XL-8137 IPU, PHOTON ASQ ASIC, 8x DP, P3 FIFO, hazard auditor, C disasm)"]
        FT_SNAP["ft_snapshot.c (VFT0 v3 TLV codec, read-only v2 upgrader, dry-run validator, COW helpers)"]
        FT_FPU["ft_fpu_34082.c (Phase 2: optional TI TMS34082 FPU behind PhotonFpu*)"]
    end

    MAIN --> API
    SNAP --> API
    DBG --> API
    BUG --> API
    CFG --> API
    API --> VME
    VME --> FT_TOP
    FT_TOP --> FT_HLE
    FT_TOP --> FT_LLE
    FT_TOP --> FT_SNAP
    FT_LLE -. "Phase 2 socket" .-> FT_FPU
```

*(If `vme_framethrower.c` exceeds ~2,500 lines after extracting `ft_hle.c`, `ft_asq_lle.c`, and `ft_snapshot.c`, shared VRAM/DP pixel primitives can be placed in `ft_vram_dp.c` under `FT_CORE_OBJS`.)*

### 2. Hardware-True Per-Board State Ownership & Planar VRAM

To match physical 1-board and 4-board Photon Rev 2 silicon and support divergent `MAIN-CONTROL.COMPONENT<4:3>` control flow, board-local state moves onto `PhotonBoard`, leaving only chassis-wide fabric state on `FrameThrowerCard`:

```text
FrameThrowerCard (heap-allocated VmeSlot.ctx; layout frozen across Phase 1 -> Phase 2)
├── Header: ctx_magic, ctx_version, ctx_size, core_cookie (hot-reload guard)
├── Config & Topology: base_addr, width, height, num_photons (1 or 4), ccu_primary,
│                      FrameThrowerConfig (mode_policy, strict_hazards, fpu_enabled)
├── Active Mode & Switchover State:
│   ├── latched_mode (FT_EXEC_HLE | FT_EXEC_LLE), ucode_dirty_since_latch
│   ├── region_hash_main[4], region_hash_sync[4], matched_profile_id
│   └── switchover_log[16] (ring of mode/hash transitions)
├── Shared Fabric & Timing:
│   ├── FtP3Fabric (per-slot bounded P3 TX/RX FIFOs, handshake lines, active_traffic flag)
│   ├── virtual_cycle_credit, vblank_accum_us, vblank_count, sync_cycle_accum
│   └── dirty_seq, vram_writes, hle_cmds_executed, hle_unimpl_count / last_op / last_fp
└── PhotonBoard boards[4] (slots 0..num_photons-1: R, G, B, A)
    ├── Local Device Registers, RAMDACs, RORA VME IRQ & Debug Memory (8K trace FIFO)
    ├── Per-Board 8x L1A3686 DP Registers (relocated from card-global, 32-reg MODE-0 map):
    │   └── dp_plane_mask[4], dp_alu[4], dp_fill_data_a/b[4], dp_draw_inc[8] (16b/DP),
    │       dp_draw_data[8] (16b/DP), dp_config[8] (0x100=8-DPS, <31:24> wr-ena),
    │       dp_draw_ctrl, dp_src_shift, dp_mask_shift, 3x 32x8 RAM/FIFOs
    ├── Bulk Memories (contiguous, 4 KiB-aligned):
    │   ├── uint8_t  *vram         (8 MiB contiguous planar VRAM per board)
    │   ├── uint32_t *scratchpad   (32 KW = 128 KiB, shared by VME, ASQ, and Phase 2 FPU)
    │   ├── uint32_t *ucode_bank0  (32 KW = 128 KiB, <31:0>)
    │   └── uint32_t *ucode_bank1  (32 KW = 128 KiB, <23:0>)
    ├── Derived Non-Serialized Caches (rebuilt by ft_rebuild_derived_state()):
    │   ├── FtMicroOp *uop_cache   (32K entries, <= 16 B each, value-only, zero fn ptrs)
    │   ├── uint64_t   uop_dirty[512]   (32K dirty bits for split Bank 0/1 writes)
    │   └── uint64_t   bulk_dirty[34]   (2,144 logical 4 KiB pages/board: 2048 VRAM + 32 SPAD + 64 UCODE)
    ├── PhotonAsq asq              (XL-8136 PSU + XL-8137 IPU + PHOTON ASQ ASIC + dual read FIFOs + hazard ring)
    └── struct PhotonFpu *fpu      (NULL in Phase 1; Phase 2 allocates TI TMS34082 state)
```

*   **VMEbus Slave-Only Interface, RORA IRQs & 4 Reset Domains**: Photon is strictly a **VMEbus slave** supporting **A32/D32 exclusively** (all 6 A32 AM codes including BLT plus an on-board read-ahead buffer; no VME master DMA). `VMEBUS-INTERRUPT` (`+0x40100`) uses **RORA (Release on Register Access)**: non-zero `LEVEL<7:5>` asserts the VME IRQ and IACK returns the full 8-bit `{LEVEL<2:0>, ID<4:0>}` without clearing the interrupt until `LEVEL` is cleared by register write or `SOFT-RESET`. Board reset honors the four jumper-mapped domains: `SOFT-RESET` (`SYSRESET` -> clears VME interface & `VMEBUS-INTERRUPT` only, preserving VRAM refresh), `HARD-RESET` (clears `MAIN-CONTROL` except `RUN<18>`, clears `INTERBOARD-CONTROL`, sets `FPU-CONTROL.FPU-RESET<20>=1`), `VIDEO-CONTROL-RESET` (clears `VIDEO-CONFIGURATION<23:0>`, asserting low-true `VIDEO-RESET<7>=0`), and `ASQ-RUN-ENA-RESET` (clears `RUN<18>` and `FRAMEGRABBER-ENA<20>`). `MAIN-CONTROL.MEM-RESET<1>=0` gates reads of ASQ control/AD registers; `ASQ-RESET<8>=0` resets `pc=0` without halting; `ASQ-COMMUNICATION<7:4>` (`BUS STATUS`) is VME-writable to signal the ASQ without local-bus contention.
*   **Global Broadcast (`+0x00700000`) vs. MODE-0 DP Read Ownership**: Host VME writes to global device space fan out to every active `boards[b]` with `MAIN-CONTROL.GLOBAL-ACCESS-ENA<12> = 1`. **Global reads are byte-lane-sliced**: every board with `GLOBAL-ACCESS-ENA<12> = 1` **and** `GLOBAL-READ-ENA<13> = 1` drives only the single byte lane selected by its `MAIN-CONTROL.COMPONENT<4:3>` (`0→<7:0>`, `1→<15:8>`, `2→<23:16>`, `3→<31:24>`). Separately, MODE-0 **full-copy DP register reads** (`DP-ALU`, `DP-CONFIGURATION`, `DRAW-DATA-CONTROL`, `SOURCE/MASK-SHIFT`) are driven internally by the DP with `DP-CONFIGURATION.REGISTER-READ-ENA<5> = 1` and onto the VMEbus by the board with `MAIN-CONTROL.COMPONENT<4:3> = 0`.
*   **No VMEbus RMW, DP Process Split & Folded-Mode DP Rules**: On Photon hardware, **VMEbus-initiated RMW is not supported** — DP Processes `0..1` (VMEbus only, `DP-ALU<12:8>` hardwired `0`) apply Plane Masks and Fill write-enables only (`FILL-MASK` writes `Fill Data A` on `1` and reads `0x00000000`; `FILL-INVERSE` writes `Fill Data A` on `0` and reads `0xFFFFFFFF`; `FILL-EXPAND` writes `A`/`B` and reads `0x00000000`), whereas full 3-operand boolean ALU RMW belongs strictly to DP Processes `2..3` (ASQ & framegrabber). In 1-board folded mode, each DP stores 4 stride-4 plane-mask bits and folded Fill writes consume **only 8 bits of the 32-bit VME word per cycle** (selected by `addr<1:0>`, replicated 4× to write 8 logical 32-bit pixels = 32 bytes per VME write). `DP-CONFIGURATION` (`+22`) uses `<4:0>` `BITPLANE`, `<5>` `REGISTER-READ-ENA`, `<10:6>` one-hot `DPS-PER-BOARD` (`0x100` = 8 DPs/board), `<12:11>` `DP-REV`, and `<31:24>` per-DP write-enables (active only when `MAIN-CONTROL<0> = 0`), while `DRAW-DATA` / `DRAW-DATA-INC` expose all 12 component registers (`+16..21`, `+24..29`) backed by one 16-bit Draw Data + 16-bit Increment register per DP.
*   **Planar Per-Board VRAM & Per-Board ASQ Isolation**: Each board owns a contiguous 8 MiB `boards[b].vram` buffer (`4K×2K×8` unfolded or `2K×1K×32` folded). Each ASQ sees and modifies only the bitplanes physically on its own board (multi-board Pixel/Packed merging happens on the VMEbus). Four-board pixel gathering occurs only in 60 Hz `ft_render_bit_blocks()` scanout and host VME `PIXEL`-mode (`ADDRESS-MODE = 4`) / packed accesses.
*   **Live Microcode Access & Single Mutation Choke Points**: Live VMEbus reads/writes of `ucode_bank0/1` while `RUN = 1` are hardware-legal (stealing 2 ASQ cycles via `STALL`), and the ASQ can write its own microcode via local device space (2 wait states). All bulk writes pass through `ft_ucode_write_word()`, `ft_spad_write_word()`, and `ft_vram_mark_dirty()`, updating `bulk_dirty` and `uop_dirty` consistently across VME writes, HLE, and LLE. Any reset, `.snap` deserialize, `IvoryCheckpoint` restore, or hot-reload invokes one unified `ft_rebuild_derived_state()` helper.

### 3. 56-Bit ASQ LLE Core, Companion ASIC & Hardware-Transferability Auditor

Each `PhotonAsq` executes authentic 56-bit horizontal microinstructions (`Bank 0 <31:0>` + `Bank 1 <23:0>`) in portable ISO C11 (Photon is part of Symbolics' **Iguana** 3-ASIC architecture: `PHOTON ASQ`, `L1A3686 PHOTON DP`, `L1A3707 PHOTON VDP`):

*   **Weitek `XL-8136` PSU & Interrupts**: Models `pc` (`CA<14:0>` microcode addr + **`CA<31>` `ASQ INTR LEVEL`**), `next_pc` (delay-slot tracking), 32-deep hardware call/loop stack (`stack[32]`, `sp`), `.ssr`, `.tim`, `.iea`, `.ifa`, `.brk`, `.ibr`, interrupt-pending/return (`rfi0`, `rfi1`, `asq:ila`), `bsrstk`/`brstkp`/`shbr`/`shsob`/`loop`/`endloop.{f,t}`, and exact delay-slot neutralization (`ovneut`, `revneut`, `ovneuti`). Three equal-priority external level-asserted interrupts wire to `XL-8136`: **Sync Engine → `EXT1`** (`uMISC=3` ack), **Framegrabber → `EXT2`** (`uMISC=7` ack), and **`MAIN-CONTROL.INTERRUPT<19>` → `EXT4`** (`uMISC=4` ack).
*   **Weitek `XL-8137` IPU & `FPCN` Mux**: Models `R0..R31`, 4 shadow registers (`R28P..R31P` swapped via `swbank`), `.psr` (condition bits `cn=0..3`), `.adr`, `.am`, `.al` (iterative `mul`/`div` step state), `.flr`, and `.sar`. Photon has no Weitek shared-stream coprocessor (`ldc`/`stc` are unused); the `cop` encoding (`uCBUS<23:21>=111, <10>=0`) selects one of four hardware signals onto the `8136 FPCN` pin via **`uCBUS<20:19>`**: `0` (`#xE00000`) = P3 Interboard Source Ready, `1` (`#xE80000`) = P3 Interboard Destination Ready, `2` (`#xF00000`) = Difference Engine Sign (`Acc<15>`), and `3` (`#xF80000`) = `TMS34082` FPU `COINT`.
*   **Dual `CA<31>`-Indexed 3-Word Read FIFOs**: Replaces a single fixed shift register with **two independent 3-word read FIFOs** selected by microinstruction address bit **`CA<31>` (`ASQ INTR LEVEL`)** so base code and ISRs do not clobber each other's read pipeline. Display memory reads (`uMEM/DP` CAS-read Drive Bus), DP register reads (`uMEM/DP = 2`), and fast local reads (`uMISC = 2`: Scratchpad, Control Regs, Microcode) push data into the active FIFO **3 cycles** after issue; **slow local devices** (RAMDAC/VDP Control Regs, Video Backtiming/Config, VDP/RAMDAC DMA spaces) push data **4 cycles** after issue and require ≥1 intervening cycle before another local `uMISC`. `8137 ld rd` pops the active FIFO (issuing `ld` early consumes stale/underflowed FIFO state rather than silently bypassing latency).
*   **Exact `MICROCODE-BANK-1 <23:0>` (`uInstruction <55:32>`) Horizontal Control Word**:
    *   **`<5:0>` (`uMEM/DP<5:0>`)**: 4 groups by `<5:4>`: `0` = Misc (`0` nop, `1`/`2` DP reg W/R, `3`/`4` RAS, `5` Precharge, `6..#o11` Reset Src/Mask/Dst/All FIFOs, `#o12..#o14` Pop Src&Dst/Mask/All FIFOs); `1` = Explicit-RAS (`<3>=CAS`, `<2>=WE/WB`, `<1>=DT/OE` — e.g., `#o22`/`#o32` for VDRAM shift-register & split shift-register transfers); `2` = CAS-read (`#o1..#o3` Push Src/Mask/Dst FIFO, `#o10..#o17` Drive Bus); `3` = CAS-write (`<3>` Pop Src&Dst, `<2>` Pop Mask, `<1>` Enable 1st Edge, `<0>` Enable Last Edge). Overridden as 5-bit AD Bus write register address (`0o100 | <4:0>`) when `<23>` = `1`.
    *   **`<6>` (`uNO-PREEMPT`)**: Inhibits external IRQs (`EXT1`/`EXT2`/`EXT4`), elevates ASQ to arbiter priority #3, and overrides `MAIN-CONTROL.RUN = 0` (overridden by `ASQ-RESET`); max 4 consecutive cycles.
    *   **`<13:7>` (`uPIXEL-PATH<6:0>`)** & **`<15:14>` (`uPIXEL-PIPE<1:0>`)**: `<13:11>` selects the 8-bit Multiplier Input Bus source (AD Bus/Rounded Prod, DP Src/Mask/Dst FIFOs, `0x00`, `0xFF`, DP Draw Data, P3 Interboard RX FIFO); `<10>` clocks DP external mask reg; `<9>` writes P3 Interboard Data Bus; `<8:7>` loads Multiplier `FG`/`BG`/`MATTE` (each write advances the 2-stage multiplier pipe); `<15:14>` advances popped DP FIFO data (`1`=Src&Dst, `2`=Mask, `3`=All 3).
    *   **`<16>` (`uDP-ADDR-GEN`)**: Selects 8-bit DP Addr Gen Accumulator for non-RAS DP/VRAM ops and adds DP Addr Gen Increment at end of cycle *(hardware quirk: still increments during `RAS` even though it cannot drive DP Addr during `RAS`)*.
    *   **`<17>` (`uDIFF-ENG`)**: Steps the 16-bit Difference Engine (`+Op0` if `Acc<15>=0`, else `+Op1`) and, when DP `DRAW-DATA-INC-ENA=1`, clocks `DrawData += DrawDataInc + Acc<15>` *(sub-cycle ordering: updates before direct VRAM writes, after Pixel Path reads)*.
    *   **`<20:18>` (`uMISC<2:0>`)**: 3-bit enum: `0`=nop, `1`=Local Device Write (`adr` ≥1 cyc early, `st` same cyc), `2`=Local Device Read (`adr` same cyc or earlier), `3`=Sync Ack (`EXT1`), `4`=Bus IRQ Ack (`EXT4`), `5`=Display Memory DSF (split shift-register transfer), `6`=Soft Matte to D-Bus (8-bit AD→D bypass on CAS-write), `7`=Framegrabber Ack (`EXT2`).
    *   **`<21>` (`uADDR-GEN`)**: 1-bit Memory Address Generator enable (updates Acc & decrements 16-bit `ADDR GEN COUNT` per `ADDR ADVANCE CONTROL<17:16>`; `AUTO-STOP<20> & COUNT<15>` inhibits `uMEM/DP` and Acc updates without inhibiting `uDIFF-ENG`; `AUTO-STRIP<21> & COUNT==0` ORs Last Edge enable; supports ASQ-only Strip Mode `5` and DP Processes `2`/`3`).
    *   **`<22>`**: Spare (`0` across all 153,198 words of `microload-74.ibin`).
    *   **`<23>` (`uALT-AD-BUS-ADDR`)**: Single-cycle write of `8137` ALU output to AD Bus register `0o100 | uMEM/DP<4:0>`, suppressing `uMEM/DP` memory/DP execution.
*   **`PHOTON ASQ` Companion ASIC, 27-Bit ASQ Local Map & 8× `L1A3686` DPs**: Implements all 38 external AD Bus registers (`0x00..0x1F`, including write-only `#o137` `Refresh Count Reset`, with authentic 1-cycle write-to-read pipeline latency except Sync Timing and `pix-mult-prod-to-in`), the 5 double-buffered framegrabber registers (`fg-*`, with write-triggered Next→Curr copy), exact Pixel Multiplier Stage-2 `/254` sign-aware rounding (`((prod + ((prod >> 7) & 0x1FF) + (prod < 0 ? 0xFF00 : 0)) >> 8) & 0xFF`) + `SOFT-MATTE-SUM` + `MULT-PROD-TO-INPUT-BUS` 1-stage early tap, 64→32 funnel barrel shifters with `IGNORE-FIRST-PUSH`, Fill-w/-Mask/Inverse-Mask RAS-cycle `st` timing (no page mode), and ASQ-only 27-bit local **VDP DMA (`#o200000000`)** and **RAMDAC DMA (`#o400000000`/`#o600000000`)** spaces.
*   **Dirty-Tagged Micro-Op Decode (`FtMicroOp <= 16 B`)**: Writing `ucode_bank0[addr]` or `ucode_bank1[addr]` sets `uop_dirty[addr]` without eagerly decoding a torn half-word. Dirty slots are batch-decoded in one pass at the `ASQ-RESET_N` / `RUN` `0→1` boundary (and decoded lazily on first fetch for live VME or ASQ self-writes). `FtMicroOp` stores only compact integer opcode/field enums — never raw host function pointers — preventing dangling pointers across `libivory_core.so` hot-reloads.
*   **P3 Interboard Bus (`FtP3Fabric`)**: Connects slots `0..num_photons-1` via 8-bit write-only backplane bus with bounded per-board RX FIFOs (`>=2` wait-state `ABORT` on contention/full/empty when `INTERBOARD-BUS-ENA = 1`, `0` wait states when disabled/target absent), `INTERBOARD-CONTROL` (`+0x40340`) destination/broadcast routing, 4 wired-OR `HANDSHAKE-0..3` lines, and `MAIN-CONTROL.INTERBOARD-FIFO-FULL_N`.
*   **Hardware-Transferability Hazard Auditor (`--framethrower-strict`)**: Uses FIFO validity/age tags, arbiter/pipeline state, and bounds checks to record hazards (`READ_FIFO_LATENCY_OR_OVERFLOW`, `SLOW_LOCAL_BACK_TO_BACK`, `LOCAL_READ_AFTER_MEM_READ`, `DIV_DURING_ABORT` [`8137` silicon erratum], `NO_PREEMPT_OVER_4_CYCLES`, `FIFO_PUSH_TO_POP_OR_RESET_UNDER_3`, `DP_ADDR_GEN_DURING_RAS`, `INTERBOARD_WITH_NO_PREEMPT`, `CALL_STACK_OVERFLOW/UNDERFLOW`, `ILLEGAL_DELAY_SLOT_BRANCH`, `P3_FIFO_OVERFLOW/UNDERFLOW/DEADLOCK`, `DP_CONFIG_WHILE_ENABLED`, `UNDECODED_BANK1_OP`) in a per-card ring buffer and counters without mutating guest execution semantics. Default mode logs nothing on the hot path and exposes counts via `ft hazards`; `--framethrower-strict` promotes hazard detections into immediate host diagnostics / break-traps for custom microcode development.

### 4. Deterministic Cooperative Scheduler, Per-Scanline Sync Interrupts & Host Synchronization

```mermaid
sequenceDiagram
    participant Main as main.c (emu_thread)
    participant Mer as merlin_tick(delta_us)
    participant FT as vme_framethrower (ft_tick / VME read)
    participant ASQ as 4x PhotonAsq + P3 Fabric

    Main->>Mer: Deterministic tick (logged IVORY_INPUT_TIMER_TICK)
    Mer->>FT: vme_bus_tick(delta_us)
    alt All boards parked on *EXECUTE-WAIT & steady-state scanlines (no BIT/VQ/VBLANK due)
        FT->>FT: Safe scanline-aware idle skip (advances Sync counter to next boundary)
    else Active LLE execution or per-scanline EXT1 sync due
        FT->>ASQ: Step bounded virtual-cycle budget (<= 4 ms cap)
        Note over ASQ: Burst per board when P3 idle · 1-cycle lockstep on P3/sync barriers · EXT1 fires every scanline (~189 cycles @ 12 MHz)
        ASQ-->>FT: Per-scanline shift-reg xfer, BIT/VDP DMA & VBLANK updates
    end
    Main->>FT: Host VME poll (*FRAME-POINTER* / VIDEO-CONFIG / ASQ-COMM)
    FT->>ASQ: Bounded catch-up burst (64..256 cycles, debited from virtual credit)
    FT-->>Main: Updated register / scratchpad word
```

*   **Strict Virtual-Clock Determinism (12 MHz Production Clock)**: ASQ cycles advance solely from deterministic `merlin_tick(delta_us)` at the production Photon clock (**12 MHz = 83.3 ns cycle**, 12 cycles/µs; prototypes ran at 10 MHz / 100 ns, with 12.5 MHz / 80 ns an aspirational target) and bounded deterministic host-poll catch-up bursts (64–256 cycles, debited from `virtual_cycle_credit`). No host wall-clock reads or host OS threads exist inside `libivory_core`, keeping `IvoryCheckpoint` + `IvoryInputEvent` replay bit-exact.
*   **Per-Scanline `EXT1` Sync Interrupts & Safe Idle-Park Fast-Forward**: Because the ASQ Sync Engine fires `EXT1` **once per horizontal scanline** (~189 ASQ cycles @ 12 MHz for 63.657 kHz Sony CADBuffer, and 2×/line during 2H VSYNC pulses), naive multi-millisecond idle skipping would starve sync microcode (`SOFT-SPARE` clearing, BIT traversal, `*VERTICAL-QUEUE*` dispatch, and RAMDAC/VDP DMA updates). When all boards are parked on `*EXECUTE-WAIT` with Sync enabled, the scheduler either steps the short (~20–40 cycle) per-scanline `EXT1` ISR at each scanline boundary or applies a verified scanline-skipping fast path only across steady-state active-display lines where no BIT block boundary, `*VERTICAL-QUEUE*` entry, `SOFT-SPARE` handshake, or VBLANK transition is pending.
*   **Bounded Lock Hold & `slice_idle` Guard**: Every `ft_tick()` call enforces a hard max-cycle cap so `emu_thread` releases `rt->state_mu` within `< 4 ms`, keeping SDL3 presentation and `debug_ctl` IPC responsive even under infinite custom microcode loops (e.g., Doom). `vme_framethrower_has_active_lle()` returns `true` whenever LLE is active and at least one board is running and not idle-parked; `merlin_us_until_next_timer_irq()` returns `0` (and `main.c` suppresses `slice_idle` / PV sleep) when true so host polling never stalls for `1.5–10 ms`.
*   **Direct VRAM Coherence & Side-Effect-Free `.peek`**: `ft_is_nosync_vram()` returns `false` while `lle_active && asq_running` so host direct VRAM reads synchronize before reading pixels. `VmeDeviceOps` gains an optional `bool (*peek)(const void *ctx, uint32_t vme_addr, uint8_t size, uint8_t amod, uint32_t *out)` callback used by `vme_bus_direct_peek()`, `debug_ctl`, and `bug_report.c`, guaranteeing zero ASQ stepping, zero FIFO pops, zero RAMDAC auto-increment (`RAMDAC-READ-ENA = 1`), and zero `DEBUG-MEMORY` (`+0x403A0`) 9-read trace pointer side effects.
*   **Single-Step & `uNO-PREEMPT` Semantics**: Writing `MAIN-CONTROL.SINGLE-STEP<9>` with `RUN = 1` executes one ASQ instruction and **auto-clears `RUN`** — except when the current instruction asserts `uNO-PREEMPT<6> = 1`, which overrides `RUN = 0` so stepping continues cleanly through interlocked sequences (such as shift-register transfers) until `uNO-PREEMPT` deasserts. When LLE is active, `asq:sync-timing`, `asq:blank-timing`, and `asq:sync-control` drive `EXT1` on every scanline; the sync microcode itself clears `VIDEO-CONFIGURATION.SOFT-SPARE`, services `*VERTICAL-QUEUE*`, executes VDP/RAMDAC DMA, and updates `*BIT-FRAME-POINTER*` / VDP registers consumed by `ft_render_bit_blocks()`.

### 5. Mode Truth Table, Region-Aware Microcode Checksumming & Option 1B Fault Contract

Microcode verification partitions each board's 32 KW `(Bank 0 <31:0>, Bank 1 <23:0>)` store into two regions — **Main** (`0x0000..0x7BFF`) and **Sync** (`0x7C00..0x7FFF`) — hashed with a deterministic 64-bit/128-bit digest across all `num_photons` boards against a `static const` manifest containing: (a) stock `Photon-Main-Microcode` Rev 1 and Rev 2, (b) all 62 stock `Photon-Sync-Microcode` overlays, (c) IFEP `i328-framethrower.sync.~1~` segments, and (d) all-zero unit-test banks.

Mode is evaluated and latched **only at clean reset boundaries** (`ASQ-RESET_N` `0→1` + `MAIN-CONTROL.RUN` `0→1`, card reset, and `.snap` restore) — never mid-instruction. Writes to `ucode_bank0/1` while `RUN = 1` in HLE set `ucode_dirty_since_latch`, emit a single warning, and take effect on the next reset. Switchover logs emit only when the latched mode or matched hash profile actually changes.

| CLI / Config Mode | Stock Main + Stock Sync (all boards) | All-Zero Microcode Banks (unit tests) | Any Modified / Custom Word (any board) |
| :--- | :--- | :--- | :--- |
| **`auto` (default)** | **HLE** (41 opcodes; faults > 41 with `--framethrower-mode lle` hint) | **HLE** (preserves existing Milestone 4b/4c unit tests) | **Pure LLE** (all active boards) |
| **`hle`** | **HLE** (bypasses hash check) | **HLE** (bypasses hash check) | **HLE** (legacy rollback escape hatch; bypasses hash check) |
| **`lle`** | **Pure LLE** (all 289 opcodes + sync) | **Pure LLE** | **Pure LLE** |

**Option 1B Unimplemented-Opcode Fault Contract (HLE Mode)**: When `ft_drain_main_queue()` encounters an opcode outside the 41 implemented handlers, it writes `FT_SPAD_ERROR_FLAG` (`0x405A`) and `FT_SPAD_ERROR_PC` (`0x405B`), executes the exact Genera `command-queue.ibin` error handshake confirmed under Open Question 3 so guest Lisp does not hang indefinitely, increments `hle_unimpl_count`, records `hle_last_unimpl_op`/`hle_last_unimpl_fp`, and logs a rate-limited diagnostic per `(op, fp)` stating the opcode number, board slot, and exact recovery hint (`--framethrower-mode lle`).

### 6. ABI v6 Hot-Reload, Tagged `VFT0` v3 Snapshots & Cross-DLL `IvoryCheckpoint` COW Bridge

#### A. `IvoryCoreApi` ABI v5 → v6 & Pre-Unload Hot-Reload Guard
*   Bump `IVORY_CORE_ABI_VERSION` from `5U` to `6U` while keeping `sizeof(IvoryCpu) == 4096U`, `sizeof(IvoryMem) == 32768U`, and `sizeof(MerlinBoard) == 278528U` unchanged.
*   Add `ft_ctx_version` and `ft_ctx_size` fields to `IvoryCoreApi`. `ivory_core_loader_reload()` verifies the new `.so`'s `ft_ctx_version`/`ft_ctx_size` against any live attached FrameThrower card *before* unloading the old `.so`, aborting cleanly on mismatch.
*   Replace `vme_base` low-bit packing with a `FrameThrowerConfig` attach struct (with `uint32_t struct_size`, `boards`, `mode`, `strict_hazards`, and reserved `fpu_enabled` for Phase 2 so Phase 2 requires no ABI v7 bump).
*   Extend `FrameThrowerStatus` in ABI v6 (plus a per-board `vme_framethrower_get_board_status(board, slot, out)` query) and add `VmeDeviceOps.on_rebind` so `vme_bus_rebind_ops()` updates `core_cookie` and calls `ft_rebuild_derived_state()`.

#### B. Tagged `VFT0` v3 Snapshots & Pass-1 Dry-Run Validation
*   `VFT0` v3 writes: header (`magic="VFT0"`, `version=3`, `num_photons`, `flags`, `width`, `height`, `base_addr`), v2-compatible base registers and RAMDAC tables, sparse 4 KiB bulk sections (per-board planar VRAM, scratchpad, Bank 0, Bank 1), followed by length-prefixed tagged TLV sub-chunks: `MOD0` (latched mode, hashes, config flags), `DPB0` (per-board 32-reg DP state), `ASQ0` (per-board `XL-8136`/`XL-8137`/ASIC/dual read FIFO/Debug Memory state), `P3F0` (P3 interboard FIFOs), and in Phase 2 `FPU0` (TI `TMS34082` state).
*   Each TLV header carries a **criticality bit**: unknown optional tags are skipped with a warning; unknown critical tags (such as `FPU0` loaded by a Phase 1 binary or a Phase 2 build with FPU unsupported) fail validation cleanly with the exact tag, offset, and version.
*   `snapshot.c` Pass 1 invokes `api->vme_framethrower_validate(board, src, src_len)` (read-only dry-run) before Pass 2 mutates live CPU/RAM/SCSI state, guaranteeing atomic failure on corrupt, truncated, or incompatible payloads.
*   **Read-Only `VFT0` v2 Upgrader**: De-interleaves 4-board v2 VRAM into `boards[0..3].vram` (direct copy for 1-board), splits v2's card-wide 32-bit DP plane/fill registers across per-board 8-plane DP units, logs an informational upgrade notice, and handles live v2 snapshots where `asq_running == true` (no `ASQ0` chunk): under `auto`/`hle`, latches HLE until the next `ASQ-RESET_N`/`RUN` `0→1` boundary; under forced `--framethrower-mode lle`, rejects in Pass 1 with an actionable diagnostic rather than starting ASQ from PC `0` mid-session.

#### C. Cross-DLL `IvoryCheckpoint` (`Ctrl+F5`) COW Bridge
To keep `snapshot.c` (`SHELL_SRCS`) strictly decoupled from opaque `FrameThrowerCard` internals and avoid cross-DLL `malloc`/`free` crashes on Windows MinGW-w64:

*   **Core API (`IvoryCoreApi` v6, caller-allocated buffers only)**:
    *   `vme_framethrower_ckpt_layout(board, &total_pages, &ctrl_bytes)` — returns flat logical 4 KiB bulk-page count (`num_photons × 2144`: `2048` VRAM + `32` SPAD + `64` Bank0/1 per board) and control-blob byte size.
    *   `vme_framethrower_ckpt_save_ctrl(board, dst, cap)` / `vme_framethrower_ckpt_load_ctrl(board, src, len)` — serializes/restores non-bulk registers, RAMDACs, `MOD0`/`DPB0`/`ASQ0`/`P3F0` (and Phase 2 `FPU0`) reusing the `VFT0` TLV codec.
    *   `vme_framethrower_ckpt_copy_dirty(board, bitmap_out, bitmap_bytes)` / `vme_framethrower_ckpt_clear_dirty(board)` / `vme_framethrower_ckpt_mark_all_dirty(board)`.
    *   `vme_framethrower_ckpt_read_page(board, page_idx, out_4k)` / `vme_framethrower_ckpt_write_page(board, page_idx, in_4k)`.
    *   `vme_framethrower_ckpt_post_restore(board)` — invokes `ft_rebuild_derived_state()` (rebuilding dirty micro-ops, re-latching hashes, bumping `dirty_seq`, refreshing VME IRQs).
*   **Host Shell (`ivory_snapshot.h` + `snapshot.c`)**:
    *   Adds refcounted `IvorySnapBytePage { uint32_t refcount; uint8_t data[4096]; }`, `head_ft_pages` + `ft_page_count` on `IvoryCheckpointStore`, and `ft_ctrl_blob`/`ft_ctrl_len`/`ft_pages`/`ft_page_count` on `IvoryCheckpoint`.
    *   `ivory_ckpt_take()` clones only dirty 4 KiB bulk pages (sharing clean pages by refcount), accounts all unique `IvorySnapBytePage` objects and `ft_ctrl_blob` bytes in `ivory_ckpt_unique_pages()` and `ivory_ckpt_memory_bytes()`.
    *   `ivory_ckpt_restore()` pre-validates FrameThrower attachment, board count, and `ft_ctrl_blob` *before* mutating CPU/RAM, restores pages + control blob, and calls `vme_framethrower_ckpt_post_restore()`.
    *   `ivory_snap_load_file()` and cold reset clear `head_ft_pages` and call `vme_framethrower_ckpt_mark_all_dirty()` so the next checkpoint captures all restored pages accurately.

### 7. CLI, `xl1200.scm`, `debug_ctl ft` & `bug_report.c` Surfaces

*   **Configuration Surface**:
    *   CLI: `--framethrower-boards <auto|1|4>`, `--framethrower-mode <auto|hle|lle>`, `--framethrower-strict` (Phase 2 adds `--framethrower-fpu`). No further colon-packed sub-tokens in `--color` and no `--framethrower-accel` flag in Phases 1–2.
    *   `xl1200.scm` (`(define-machine ...)` + GUI Machine Setup): matching keywords `:framethrower-mode`, `:framethrower-strict` (Phase 2 `:framethrower-fpu`), emitted by `emu_script_save_machine_config()` **only when non-default** so older binaries (which fatally reject unknown keywords at `emu_script.c:1026`) still boot cleanly on rollback.
*   **Live Debugging (`debug_ctl.c` `ft` verb family)**:
    *   `ft status` — active mode, per-board hashes, matched profile, run/stall states (`RUNNING`, `IDLE_PARK`, `P3_WAIT_RX`, `P3_WAIT_TX`, `VSYNC_WAIT`, `SINGLE_STEP`, `HALTED`), P3 FIFO depth/stalls, cycle/IRQ/unimpl counters.
    *   `ft regs [slot|all]` — full per-board `XL-8136`, `XL-8137` (incl. `R28P..R31P`), `PHOTON ASQ` ASIC, and DP register dump.
    *   `ft disasm [slot] [addr] [N]` — side-effect-free 56-bit Bank 0 + Bank 1 disassembly in C (lockstep-tested against `tools/ivasm/src/arch/framethrower/xl8000.lisp`).
    *   `ft spad [slot] <addr> [N]` & `ft bit` — scratchpad peek and decoded 10-word BIT `VIDEO-BLOCK` chain.
    *   `ft step [slot|all] [N]` — single-step via hardware `SINGLE-STEP` semantics.
    *   `ft hazards` — dump hardware-transferability hazard counts and recent violation ring.
*   **Bug Reports (`bug_report.c`)**: Reuses existing `color-screen.ppm`, extends `build_diagnostic_report()` to dump all 4 boards' ASQ/P3/hazard/hash telemetry, and emits non-default FrameThrower flags in `build_sanitized_config_scm()`.

### 8. Phase 2 Extension Socket — Texas Instruments `TMS34082` FPU

Phase 1 reserves `struct PhotonFpu *fpu` (`NULL`) on `PhotonBoard`, `fpu_enabled` (`false`) on `FrameThrowerConfig`, `FPU-CONTROL.FPU-RESET<20>` (`+0x403C0`, set to `1` on `HARD-RESET`), and the `FPCN` `cop #xF80000` (`uCBUS<20:19>=3` → `COINT`) hook in `ft_asq_lle.c` (returning deterministic `COINT = 0` when `fpu == NULL`; `CHECK-FOR-FPU` naturally detects absence when `Scratchpad[20]` stays `0`).

Unlike the `XL-8136`/`XL-8137` shared-instruction-stream coprocessor model, the optional Photon FPU is a standalone **Texas Instruments `TMS34082` 64-bit Floating-Point Graphics Processor** running in **host-independent mode** at the ASQ clock (12 MHz production / 10 MHz prototype):
*   **Shared Scratchpad Execution**: The `TMS34082` `MSA`/`MSD` buses wire directly to the board's local device bus, sharing the **32K×32-bit Scratchpad SRAM** as unified program and data memory (`*FPU-SCRATCH*` `0x0000..0x0FFF`). It cannot access any local device other than Scratchpad, and ASQ/VMEbus Scratchpad accesses take priority over FPU fetches (inserting FPU wait states).
*   **Reset, Detection & `COINT` Synchronization**: Holding `FPU-CONTROL.FPU-RESET<20> = 1` halts the `TMS34082`; clearing `FPU-RESET = 0` starts instruction execution at **Scratchpad address `0x0000`**. Genera's `CHECK-FOR-FPU` (`photon-operations.ibin.~19~`) detects FPU presence by loading a 7-word `TMS34082` probe into Scratchpad `[0..6]`, pulsing `FPU-RESET` `1→0→1`, and inspecting `Scratchpad[20]` (`0` = absent, `-1` = present, else `:UNOPERATIONAL`) — `ID-PROM[27]` is not consulted. Microcode routines (`PHOTON-MAIN:READ-FPU-REGS`, FPU transforms `opcodes 270..271, 283..284, 287`) poll the FPU's `COINT` output via `bfpt`/`bfpf` with `cop #xF80000` (`uCBUS<20:19>=3`).
*   **Phase 2 Gate & Implementation**: Phase 2 is gated on decoding the `TMS34082` instruction subset, internal control register (`CR`) fields, and IEEE-754 single/double precision rounding/exception semantics exercised by the 20 `PHOTON-FPU:*` binaries (`microload-74.ibin` records `[76..95]`: 10 Rev-1 + 10 Rev-2 programs loaded via `op 0` at Scratchpad `0x0000`, led by 3,369-word `Fpu-Routine` plus 9 FPU diagnostics). When `--framethrower-fpu` is enabled, `ft_fpu_34082.c` executes the `TMS34082` core cooperatively against `boards[b].scratchpad` inside `ft_tick()` (preserving single-threaded determinism and zero OS headers), drives `COINT` into `FPCN`, and persists state in a critical `FPU0` TLV sub-chunk of `VFT0` v3.


## Alternatives Considered

### Alternative A: HLE-First (Hand-Coding ~248 Remaining Opcodes Before Building LLE)

*   **Pros**: Could bring up selected Genera S-Paint / S-Geometry rendering paths in native C before reverse-engineering all of `MICROCODE-BANK-1 <23:0>` and `L1A3686` DP timing.
*   **Cons**: Duplicates substantial reverse-engineering and C implementation effort across ~104 complex graphics/3D/compositing opcodes without a bit-exact hardware oracle for fixed-point rounding (`pix-mult-prod-fudged`), dither PRNGs, or Z-buffer edge cases. Furthermore, 136 of the 248 remaining opcodes (`91..226`) are internal ASQ register read/write accessors and self-tests that cannot be implemented in pure HLE without fabricating throwaway shadow state that conflicts with LLE.
*   **Reason for Rejection**: Rejected by author: focus Phase 1 on strict ASQ LLE to unlock all 289 stock opcodes, all 248 diagnostics, and custom microcode from one source of truth, shelving new HLE work until LLE is complete and profiled.

### Alternative B: Capability-Gated `--framethrower-mode auto` Defaulting to LLE in Phase 1 (Option 1A)

*   **Pros**: Avoids faulting on stock Genera S-Graphics opcodes above the existing 41 under default settings once Phase 1 LLE is working, keeping 41-opcode HLE opt-in via `--framethrower-mode hle`.
*   **Cons**: Shifts default desktop 2D performance on stock Genera worlds from native C HLE to scalar C11 LLE immediately upon rollout, changing existing default runtime behavior for users running standard Genera desktop workloads.
*   **Reason for Rejection**: Rejected by author: default `--framethrower-mode auto` should preserve current 41-opcode HLE behavior on checksum-matched stock microcode while automatically switching to LLE on modified/custom microcode and guiding users to `--framethrower-mode lle` if an unimplemented stock opcode (> 41) is hit.

### Alternative C: Hybrid Per-Opcode HLE→LLE Fallthrough in Phase 1

*   **Pros**: Runs hot 2D opcodes (`1..20`, `251..267`, `275..278`) in native C HLE while falling through transparently to LLE for unaccelerated opcodes (`21..250`, `268..288`) within the same reset epoch.
*   **Cons**: Requires maintaining and synchronizing canonical ASQ architectural state (`R30`, `R31`, `.ssr`, `.tim`, hardware stack, DP state, and LLE sync-interrupt timers) across every HLE↔LLE boundary, adding state-coherence failure modes while LLE itself is still under bring-up.
*   **Reason for Rejection**: Deferred by author: fault and log cleanly on unimplemented HLE opcodes during Phase 1, and revisit hybrid HLE+LLE only after pure LLE is fully working and verified.

### Alternative D: Skip or Invalidate `IvoryCheckpoint` (`Ctrl+F5`) When FrameThrower Is Active

*   **Pros**: Avoids adding FrameThrower bulk dirty bitmaps and cross-DLL COW checkpoint hooks to `IvoryCoreApi` v6 and `snapshot.c`.
*   **Cons**: Leaves `Ctrl+F5` / `ckpt restore` broken or unavailable during FrameThrower S-Graphics and custom microcode debugging sessions, where time-travel rewind is particularly useful for isolating rendering glitches and P3 deadlocks.
*   **Reason for Rejection**: Rejected by author: extend `IvoryCheckpoint` so host CPU/RAM and FrameThrower state rewind together atomically.

### Alternative E: Flat `vme_framethrower_serialize()` Blobs Inside `IvoryCheckpoint`

*   **Pros**: Reuses existing two-pass `vme_framethrower_serialize()` / `deserialize()` with zero new `IvoryCoreApi` callbacks and zero per-write dirty-bitmap bookkeeping.
*   **Cons**: Copies up to 33.5 MiB (32 MiB VRAM + 512 KiB scratchpad + 1 MiB microcode) flat on every `--ckpt-interval` auto-checkpoint with zero COW page sharing across checkpoints, ballooning 16–32 checkpoints to 0.5–1+ GiB RAM and causing 10–40 ms latency spikes on `emu_thread`.
*   **Reason for Rejection**: Rejected on memory and latency economics in favor of an opaque caller-buffer 4 KiB COW bulk-page bridge feeding a shell-owned refcounted `IvorySnapBytePage` pool.

### Alternative F: 4-Board Pure SIMD Lockstep Emulation Across a Single PC

*   **Pros**: Could step all 4 Photon boards (R, G, B, A) simultaneously with a single instruction fetch and 4-lane vector arithmetic.
*   **Cons**: Disproved by primary-source disassembly of `microload-74.ibin`: `INTERBOARD-MOVE` (`#x24EE`) and `INTERBOARD-TEST` (`#x4C6A`) explicitly read `MAIN-CONTROL.COMPONENT<4:3>` and branch into divergent sender/receiver routines over the P3 bus; multi-board compositing and `*SYNC-MASTER-BOARD*` also diverge per board. Adding GPU-style SIMT divergence/reconvergence tracking over horizontal VLIW microcode adds major complexity compared to stepping 4 independent board contexts.
*   **Reason for Rejection**: Rejected based on primary-source hardware evidence; each Photon board owns independent ASQ/DP state scheduled with adaptive P3-barrier stepping.

### Alternative G: Multi-Threaded Host Execution (One Host Thread per Photon Board)

*   **Pros**: Could parallelize 4 boards' ASQ execution across 4 host CPU cores.
*   **Cons**: Violates `libivory_core`'s pure ISO C11 / zero-OS-header constraint, breaks deterministic execution and `IvoryCheckpoint` input-log replay, complicates atomic snapshots, and incurs severe cross-core cache-line synchronization overhead across 12 MHz P3 interboard FIFO transfers.
*   **Reason for Rejection**: Rejected on determinism, `libivory_core` purity, and synchronization overhead; LLE runs deterministically single-threaded inside `VmeDeviceOps`.

### Alternative H: Dynamic JIT Recompiler or Phase-1 x86-64 SIMD Intrinsics for ASQ LLE

*   **Pros**: Higher theoretical instruction throughput on x86-64 hosts.
*   **Cons**: Compiling a 56-bit horizontal VLIW ISA with delay slots, `ovneut`/`revneut` neutralization, dual `CA<31>`-indexed 3-word read FIFOs (+3/+4 cycle latency), Bank 1 side effects, and 4-board P3 synchronization adds major W^X, portability, and maintenance burden before portable C11 LLE is even benchmarked against 12 MHz physical silicon. Similarly, premature per-op SIMD intrinsics under `-flto=auto` risk cross-TU overhead (measured 2.4×–3.7× slower on Ivory PHT) and AVX2/BMI leaks into baseline objects.
*   **Reason for Rejection**: Rejected for Phases 1–2 in favor of portable ISO C11 with dirty-tagged micro-op decoding; isolated `-fno-lto` SIMD leaf kernels remain a future option only if profiling justifies them.

### Alternative I: Naive Whole-Bank 32 KW Single Checksum

*   **Pros**: One hash computation over all 32 KW of Bank 0/1.
*   **Cons**: Fails across the 62 stock `Photon-Sync-Microcode` programs overlaid at `0x7C00..0x7FFF`, IFEP's `i328-framethrower.sync.~1~` (`0x0000` + `0x7F84`), and existing unit tests (`test_vme_framethrower.c`) that assert `MAIN-CONTROL.RUN = 1` with all-zero microcode banks.
*   **Reason for Rejection**: Rejected in favor of region-aware per-board hashing (`Main 0x0000..0x7BFF` + `Sync 0x7C00..0x7FFF`) with an explicit manifest covering Rev 1/2 main images, all 62 sync overlays, IFEP sync, and all-zero test banks.

--------------------------------------------------------------------------------

## Non-Functional Requirements

*   **Performance & Latency**:
    *   `ft_tick()` enforces a hard per-slice cycle cap so `emu_thread` releases `rt->state_mu` within `< 4 ms`, preserving 60 Hz SDL3 presentation, audio refill, and `debug_ctl` IPC responsiveness even under continuous custom LLE loops.
    *   Scanline-aware idle-park detection skips steady-state `*EXECUTE-WAIT` periods safely without starving per-scanline `EXT1` sync interrupts; active 4-board LLE uses burst stepping when P3 is idle and drops to 1-cycle lockstep only on P3/sync barriers.
    *   Derived micro-op cache entries stay `<= 16 B` (`<= 2 MiB` across 4 boards, lazy-allocated on first LLE execution, excluded from snapshots).
    *   COW checkpoints allocate only dirty 4 KiB pages (`~1.1 KiB` dirty bitmap per board, zero 33.5 MiB flat copies) and report exact memory usage in `ivory_ckpt_memory_bytes()`.
*   **Portability & Core Binary Hygiene**:
    *   All FrameThrower core TUs (`FT_CORE_OBJS`) compile as pure ISO C11 with zero OS/POSIX/Win32/SDL headers and zero writable `.data`/`.bss` globals (enforced by `readelf -WS` CI checks).
    *   Must build warning-free and pass all tests on Linux GCC/Clang (`ISA_MODE=runtime` and `ISA_MODE=portable`), macOS ARM64/x86-64 (`Apple Clang -Werror`), and Windows MinGW-w64/Wine, with zero cross-DLL `malloc`/`free`.
*   **Determinism & Observability**:
    *   LLE cycle progression, P3 FIFO handshakes, and sync interrupts advance strictly from deterministic `merlin_tick(delta_us)` and bounded virtual-clock bursts (never host wall-clock), preserving bit-exact `IvoryCheckpoint` + `IvoryInputEvent` replay.
    *   All debugger and bug-report inspection paths use side-effect-free `VmeDeviceOps.peek`. Switchover logs emit only on actual mode/hash transitions; unimplemented HLE opcode logs are rate-limited per `(op, fp)`.
    *   Gate 0 produces a **Verification Confidence Matrix** clearly separating datasheet + diagnostic-verified silicon behavior from microcode-inferred behavior until verified on physical PCBA 170857 hardware.
*   **Rollout, Backward Compatibility & Rollback**:
    *   `IVORY_CORE_ABI_VERSION` bumps cleanly from `5U` to `6U` with pre-unload `ft_ctx_version`/`ft_ctx_size` validation in `ivory_core_loader_reload()`, freezing `FrameThrowerCard` / `PhotonBoard` layout across Phase 1 → Phase 2 via `struct PhotonFpu *fpu`.
    *   `VFT0` v3 provides read-only backward compatibility for `VFT0` v2 snapshots and Pass-1 dry-run validation (`vme_framethrower_validate()`) before Pass-2 state mutation. Because pre-Phase-1 binaries reject `version != 2`, users needing downgrade capability must keep v2 `.snap` backups.
    *   `xl1200.scm` emits new `:framethrower-*` keywords only when non-default so older binaries still boot saved machine configs cleanly.
    *   `--framethrower-mode hle` bypasses microcode-hash switching unconditionally as a legacy rollback escape hatch; Phase 2 `--framethrower-fpu` defaults to off (so `CHECK-FOR-FPU` reports no FPU present).

--------------------------------------------------------------------------------

### Additional Resources

*   [Volume 7 — VMEbus Color Graphics: Univision UDC-3400 & Symbolics FrameThrower](../hardware-reference/07-vme-color-graphics.md)
*   [Symbolics FrameThrower Execution Pipelines, Command Queues & Microcode](../framethrower-architecture-and-pipelines.md)
*   [Weitek XL-8136 / XL-8137 / Photon ASQ Disassembler (`tools/ivasm/`)](../../tools/ivasm/src/arch/framethrower/xl8000.lisp)
*   [Color Graphics Plan](../plans/color-graphics-plan.md)

### Future Improvements

*   **Demand-Driven Differential HLE Fast Paths**: After Phase 1 LLE runs S-Graphics end-to-end, profile real S-Paint / S-Geometry / S-Render sessions and selectively accelerate only genuine hot opcodes in `ft_hle.c`, differentially verified against LLE.
*   **Hybrid Per-Opcode HLE→LLE Fallthrough**: Once pure LLE is mature, add canonical `*EXECUTE-WAIT` / `#x7120` state handoff so `auto` mode can execute fast-pathed opcodes in HLE and fall through transparently to LLE for unaccelerated opcodes instead of faulting.
*   **Isolated x86-64 AVX2 Bulk Leaf Kernels**: If profiling shows portable C11 LLE or 4-board VDP scanout bottlenecked on wide 32-pixel DP ALU/fill or scanline gather operations, add an isolated `-fno-lto` SIMD TU (following `emu/src/cpu/cpu_v3_avx2.c`) with bit-exact scalar equivalence tests.
*   **56-Bit ASQ Assembler in `tools/ivasm/`**: Pair the existing 100%-coverage `ivasm disasm-asq` disassembler with an assembler emitting loadable microcode binaries for custom demos (e.g., FrameThrower Doom).
*   **AVP Broadcast Video Capture Boards**: Emulate `NTSC/PAL-AVP`, `601-AVP`, and `UNIVERSAL-AVP` DVC digitization paths and framegrabber opcodes (`88..89, 230`).


--------------------------------------------------------------------------------

## Detailed Implementation Plan

### Execution Order & Milestone Gates

1.  **Phase 1 — Gate 0 (Disassembler Alignment & OQ3 Closure)**: Update `tools/ivasm/src/arch/framethrower/xl8000.lisp` with the exact primary-spec `MICROCODE-BANK-1 <23:0>` (`uMEM/DP`, `uNO-PREEMPT`, `uPIXEL-PATH`, `uPIXEL-PIPE`, `uDP-ADDR-GEN`, `uDIFF-ENG`, `uMISC`, `uADDR-GEN`, `uALT-AD-BUS-ADDR`), `uCBUS<20:19>` `FPCN` mux, and `#o137` Refresh Count Reset decodings; cross-check `microload-74.ibin` on the two minor spec-vs-schematic discrepancies (`uPIXEL-PATH<6:4>` values `1`/`2` Source vs. Mask FIFO, and RAMDAC DMA bit `24`/`25` + `C0` polarity); emit the deterministic Main+Sync hash manifest; and retire Open Question 3 (`command-queue.ibin` HLE error handshake) before writing LLE C code.
2.  **Phase 1 — Structural Foundation (ABI v6, Planar VRAM, `VFT0` v3, `IvoryCheckpoint` COW)**: Split `vme_framethrower.c`, relocate per-board 32-reg DP state (fixing `DP-CONFIGURATION` `0x100` / `<31:24>` write-enables, all 12 Draw-Data / Increment regs, no VMEbus RMW, folded 8-bit/cycle Fill, and byte-lane-sliced Global Reads) + 8 MiB planar VRAM onto `PhotonBoard`, bump `IVORY_CORE_ABI_VERSION` 5→6 with pre-unload validation, implement `VFT0` v3 + read-only v2 upgrader + Pass-1 validation, and wire the cross-DLL `IvoryCheckpoint` COW bridge while keeping existing Milestone 4a–4c tests green.
3.  **Phase 1 — ASQ LLE Core, Scheduler, Mode Latch & Tooling**: Implement `ft_asq_lle.c` (including dual `CA<31>` read FIFOs, +3/+4 local latency, ASQ-only VDP/RAMDAC DMA, per-scanline `EXT1` sync, 5 double-buffered `fg-*` regs + `EXT2`, `DEBUG-MEMORY` 9-read trace FIFO, RORA VME IRQs, and 4 reset domains), cooperative virtual-clock scheduling at 12 MHz, region-aware Main+Sync checksumming, Option 1B fault contract, `--framethrower-strict` hazard auditor, `debug_ctl ft` commands, and 4-board `bug_report.c` telemetry; pass 248/248 `PHOTON-DIAGNOSTICS:*`, 41-opcode HLE↔LLE differential lockstep, and live Genera 8.3 Color boot under `--framethrower-mode lle`.
4.  **Phase 2 — Optional Texas Instruments `TMS34082` FPU**: Retire narrowed Open Question 4 (decode the `TMS34082` instruction subset, `CR` fields, and IEEE-754 rounding/exception rules exercised by `microload-74.ibin` `[76..95]`) in `tools/ivasm/`, implement `ft_fpu_34082.c` + critical `FPU0` TLV + opt-in `--framethrower-fpu`, and verify `CHECK-FOR-FPU`, `PHOTON-FPU:*` diagnostics, and FPU transforms.

### Target Files to Create/Modify

#### Phase 1 — Gate 0 Disassembler Alignment & OQ3 Closure

##### 1. `tools/ivasm/src/arch/framethrower/xl8000.lisp` (Modify)
*   **Type / Scope**: Common Lisp ASQ Disassembler & Manifest Generator
*   **Proposed Changes**: Replace provisional Bank 1 heuristics with exact primary-spec decodings (`uMEM/DP<5:0>`, `uNO-PREEMPT<6>`, `uPIXEL-PATH<13:7>`, `uPIXEL-PIPE<15:14>`, `uDP-ADDR-GEN<16>`, `uDIFF-ENG<17>`, `uMISC<20:18>` 3-bit enum, `uADDR-GEN<21>`, spare `<22>`, `uALT-AD-BUS-ADDR<23>`), add `uCBUS<20:19>` `FPCN` source mnemonics (`p3-src`, `p3-dst`, `diff-sign`, `fpu-coint`) and write-only AD Bus reg `#o137` (`asq:refresh-cnt-reset`), and verify across all 344 records of `microload-74.ibin` (closing the `uPIXEL-PATH<6:4>` `1`/`2` and RAMDAC DMA bit `24`/`25` checks) and `i328-framethrower.sync.~1~`. Add a deterministic manifest generator emitting the `static const` Main (`0x0000..0x7BFF`) and Sync (`0x7C00..0x7FFF`) region hashes for Rev 1/Rev 2 `Photon-Main-Microcode`, all 62 `Photon-Sync-Microcode` programs, and `i328-framethrower.sync.~1~`.

##### 2. `docs/hardware-reference/07-vme-color-graphics.md` (Modify)
*   **Type / Scope**: Authoritative Hardware Reference
*   **Proposed Changes**: Record the Gate 0 `microload-74.ibin` verification results for `uPIXEL-PATH<6:4>` `1`/`2`, RAMDAC DMA bit `24`/`25`, and Genera `command-queue.ibin` error-flag handshake (Open Question 3), and maintain a **Verification Confidence Matrix** distinguishing primary-spec + diagnostic-verified behavior from microcode-inferred behavior.

#### Phase 1 — Public Headers, ABI v6 & Build System

##### 3. `emu/include/ivory_emu.h` (Modify)
*   **Type / Scope**: Core/Shell Shared Header
*   **Proposed Changes**: Add optional `bool (*peek)(const void *ctx, uint32_t vme_addr, uint8_t size, uint8_t amod, uint32_t *out)` and `void (*on_rebind)(void *ctx, uintptr_t core_cookie)` callbacks to `VmeDeviceOps` so debugger/bug-report reads are side-effect-free and hot-reload invalidates derived caches.

##### 4. `emu/include/ivory_framethrower.h` (Modify)
*   **Type / Scope**: Public FrameThrower C11 API Header
*   **Proposed Changes**: Define `FrameThrowerMode` (`FT_MODE_AUTO`, `FT_MODE_HLE`, `FT_MODE_LLE`), `FrameThrowerConfig` (`struct_size`, `boards`, `mode`, `strict_hazards`, reserved `fpu_enabled`), `FrameThrowerBoardStatus` (per-board PC, stack depth, stall state, cycle/IRQ/hazard counts, latched hashes), `FrameThrowerHazardEntry`, extended `FrameThrowerStatus`, and prototypes for config-aware attach, `vme_framethrower_validate()`, `vme_framethrower_has_active_lle()`, COW checkpoint transfer functions (`vme_framethrower_ckpt_*`), and `debug_ctl` inspection/disassembly/single-step queries.

##### 5. `emu/include/ivory_core_api.h` (Modify)
*   **Type / Scope**: Hot-Reload ABI Header
*   **Proposed Changes**: Bump `IVORY_CORE_ABI_VERSION` from `5U` to `6U` (keeping `sizeof(IvoryCpu) == 4096U`, `sizeof(IvoryMem) == 32768U`, `sizeof(MerlinBoard) == 278528U` frozen). Add `ft_ctx_version` and `ft_ctx_size` fields for pre-unload hot-reload validation and append the new FrameThrower config, validation, active-LLE, COW checkpoint, and debug query function pointers.

##### 6. `emu/include/ivory_snapshot.h` (Modify)
*   **Type / Scope**: Snapshot & COW Checkpoint Header
*   **Proposed Changes**: Define `IvorySnapBytePage` (`uint32_t refcount; uint8_t data[4096];`), add `ft_ctrl_blob`, `ft_ctrl_len`, `ft_page_count`, and `ft_pages` to `IvoryCheckpoint`, and add `ft_page_count` and `head_ft_pages` to `IvoryCheckpointStore`.

##### 7. `emu/include/ivory_script.h` (Modify)
*   **Type / Scope**: Machine Configuration Header
*   **Proposed Changes**: Add `framethrower_mode`, `framethrower_strict`, and reserved `framethrower_fpu` fields to the machine configuration struct consumed by `main.c`, `emu_script.c`, and `ui_workbench.c`.

##### 8. `emu/Makefile` (Modify)
*   **Type / Scope**: Build System & Hygiene Gates
*   **Proposed Changes**: Define `FT_CORE_OBJS` (`vme_framethrower.o`, `ft_hle.o`, `ft_asq_lle.o`, `ft_snapshot.o`) and matching `FT_TEST_OBJS`, replacing duplicated `vme_framethrower.o` references in `CORE_SRCS` and all VME test binaries (`test_mem`, `test_merlin`, `test_vme_bus`, `test_vme_color`, `test_vme_ivpv`, `test_vme_framethrower`). Register `test_framethrower_asq` in `TEST_BINS` and ensure ELF hygiene checks verify zero writable `.data`/`.bss` across all `FT_CORE_OBJS`.

#### Phase 1 — `libivory_core` Modules (Pure ISO C11, Zero Writable Globals)

##### 9. `emu/src/ft/ft_internal.h` (Create)
*   **Type / Scope**: Core-Private Internal Header
*   **Proposed Changes**: Declare `FrameThrowerCard` (leading `ctx_magic`, `ctx_version`, `ctx_size`, `core_cookie`, `FrameThrowerConfig`, latched mode/hashes, `switchover_log[16]`, `FtP3Fabric`, virtual cycle budget), `PhotonBoard` (relocated DP registers, 8 MiB contiguous planar `vram`, `scratchpad`, `ucode_bank0/1`, `uop_cache`, `uop_dirty[512]`, `bulk_dirty[34]`, `PhotonAsq`, reserved `struct PhotonFpu *fpu`), `FtMicroOp` (`<= 16 B`, value-only enums, zero function pointers), choke-point write/dirty helpers (`ft_ucode_write_word`, `ft_spad_write_word`, `ft_vram_mark_dirty`), and unified `ft_rebuild_derived_state()`.

##### 10. `emu/src/ft/vme_framethrower.c` (Modify)
*   **Type / Scope**: Core FrameThrower Bus Shell, Scanout & Scheduler
*   **Proposed Changes**: Refactor onto per-board 32-reg DP state (fixing `DP-CONFIGURATION` `0x100` / `<31:24>` write-enables, all 12 Draw-Data / Increment regs, no VMEbus RMW, folded 8-bit/cycle Fill, and MODE-0 `COMPONENT==0` full-copy read ownership) and planar `boards[b].vram` (with global broadcast `+0x00700000` fan-out, byte-lane-sliced Global Reads, RORA `VMEBUS-INTERRUPT`, 4 reset domains, `MEM-RESET` read gating, VME-writable `ASQ-COMMUNICATION<7:4>`, `DEBUG-MEMORY` 9-read trace FIFO, and 4-board gather in `ft_render_bit_blocks()` and `PIXEL`-mode VME accesses). Implement `static const` Main+Sync checksum manifest, reset-boundary mode latch (`ASQ-RESET_N` / `RUN` `0→1`), transition-only switchover logging, deterministic cooperative 12 MHz scheduler (`ft_tick` `< 4 ms` cap, adaptive P3 1-cycle lockstep, scanline-aware idle skip, bounded host-poll catch-up, auto-clearing `SINGLE-STEP` honoring `uNO-PREEMPT`), `ft_is_nosync_vram()` returning `false` while `lle_active && asq_running`, `vme_framethrower_has_active_lle()`, side-effect-free `.peek`, and `.on_rebind` calling `ft_rebuild_derived_state()`.

##### 11. `emu/src/ft/ft_hle.c` (Create)
*   **Type / Scope**: Core 41-Opcode Command-Queue HLE
*   **Proposed Changes**: Extract the existing 41 `*MAIN-QUEUE*` HLE handlers from `vme_framethrower.c` and adapt them to per-board planar VRAM and per-board DP registers (marking `bulk_dirty` via choke-point helpers). Implement the Option 1B unimplemented-opcode fault contract (`FT_SPAD_ERROR_FLAG`, `FT_SPAD_ERROR_PC`, verified `command-queue.ibin` error handshake, `hle_unimpl_count`, and rate-limited host diagnostic per `(op, fp)` naming the opcode, board slot, and `--framethrower-mode lle` recovery flag).

##### 12. `emu/src/ft/ft_asq_lle.c` (Create)
*   **Type / Scope**: Core 56-Bit ASQ LLE Engine, ASIC, 8× DP, P3 & C Disassembler
*   **Proposed Changes**: Implement portable ISO C11 execution of `XL-8136` PSU (`CA<14:0>` + `CA<31>` `ASQ INTR LEVEL`, delay slot, 32-deep call/loop stack, `.ssr`/`.tim`/`.iea`/`.ifa`/`.brk`/`.ibr`, `ovneut`/`revneut`/`ovneuti`, equal-priority `EXT1`/`EXT2`/`EXT4` interrupts), `XL-8137` IPU (`R0..R31`, `R28P..R31P`, `.psr`/`.adr`/`.am`/`.al`/`.flr`/`.sar`, iterative `mul`/`div`, `uCBUS<20:19>` `FPCN` mux), dual `CA<31>`-indexed 3-word read FIFOs (+3 fast / +4 slow latency), dirty-tagged batch/lazy `FtMicroOp` decoding (supporting live VME/ASQ microcode writes with 2-cycle `STALL`), `PHOTON ASQ` companion ASIC units (all 38 AD Bus regs incl. `#o137` Refresh Count Reset, 1-cycle write pipeline, 5 double-buffered `fg-*` regs, exact `/254` `pix-mult-prod-fudged` + `uMISC=6` Soft Matte to D-Bus, Strip Mode `5`, VDRAM split shift-register transfers, ASQ-only VDP/RAMDAC DMA spaces) + exact `Bank 1 <23:0>` 8× `L1A3686` DP operations, `FtP3Fabric` 8-bit write-only interboard FIFOs/handshakes, per-scanline `EXT1` sync/BIT interrupt execution, non-invasive hardware hazard auditor (`--framethrower-strict`), Phase 2 `TMS34082` `COINT`/`FPU-RESET` hooks, and side-effect-free C 56-bit disassembly (`ft_asq_disasm()`).

##### 13. `emu/src/ft/ft_snapshot.c` (Create)
*   **Type / Scope**: Core `VFT0` v3/v2 Codec, Pass-1 Validator & COW Bridge
*   **Proposed Changes**: Implement `VFT0` v3 serialization/deserialization with sparse planar bulk sections and length-prefixed trailing TLVs (`MOD0`, `DPB0`, `ASQ0`, `P3F0`) honoring TLV criticality bits. Implement read-only `VFT0` v2 upgrade (4-board VRAM de-interleaving, shared DP register lane splitting, informational log, and safe `asq_running == true` handling). Implement read-only `vme_framethrower_validate()` for Pass 1 (returning detailed failing tag/offset/version) and the caller-buffer `vme_framethrower_ckpt_*` COW bridge functions.

##### 14. `emu/src/vme/vme_bus.c` (Modify)
*   **Type / Scope**: Core VMEbus Bridge
*   **Proposed Changes**: Update `vme_bus_direct_peek()` to call `slot->ops->peek` when non-NULL (falling back to `read` otherwise), and update `vme_bus_rebind_ops()` to invoke `slot->ops->on_rebind(slot->ctx, bus->core_cookie)` when non-NULL.

##### 15. `emu/src/merlin/merlin.c` (Modify)
*   **Type / Scope**: Core Merlin-II Motherboard Timers
*   **Proposed Changes**: Check `vme_framethrower_has_active_lle(board)` inside `merlin_us_until_next_timer_irq()`, returning `0` while any LLE board is actively executing (not idle-parked) so host idle-yield does not stall ASQ execution or polling handshakes.

##### 16. `emu/src/cpu/core_api.c` (Modify)
*   **Type / Scope**: Core ABI Export Table
*   **Proposed Changes**: Populate ABI v6 `ft_ctx_version`, `ft_ctx_size`, and all new FrameThrower function pointers in `static const IvoryCoreApi k_core_api`.

#### Phase 1 — Host Shell (`ivory-xl1200`), CLI, UI, Debug IPC & Bug Reports

##### 17. `emu/src/shell/core_loader.c` (Modify)
*   **Type / Scope**: Dynamic Core Loader
*   **Proposed Changes**: Update `validate_core_api()` for `IVORY_CORE_ABI_VERSION == 6U` and all new required FrameThrower pointers. Validate new `.so`'s `ft_ctx_version` and `ft_ctx_size` against any live FrameThrower card inside `ivory_core_loader_reload()` *before* calling `dlclose`/unloading the previous core handle.

##### 18. `emu/src/shell/snapshot.c` (Modify)
*   **Type / Scope**: Host Shell Snapshot & COW Checkpoint Manager
*   **Proposed Changes**: Call `api->vme_framethrower_validate()` on `VME0` `VFT0` chunks during Pass 1 before Pass 2 mutates live state. Implement the shell-owned `IvorySnapBytePage` refcounted COW pool in `ivory_ckpt_take()`, `ivory_ckpt_restore()` (pre-validating attachment, board count, and `ft_ctrl_blob` before mutating CPU/RAM, then calling `vme_framethrower_ckpt_post_restore()`), `ivory_ckpt_delete()`/`destroy()`, `ivory_ckpt_unique_pages()`, `ivory_ckpt_memory_bytes()`, and reset `head_ft_pages` + call `vme_framethrower_ckpt_mark_all_dirty()` on `ivory_snap_load_file()` and cold reset.

##### 19. `emu/src/shell/main.c` (Modify)
*   **Type / Scope**: Host Shell Main Loop & CLI
*   **Proposed Changes**: Add `--framethrower-mode <auto|hle|lle>` and `--framethrower-strict` CLI flags, pass `FrameThrowerConfig` to `vme_framethrower_attach()`, suppress `slice_idle` / PV idle sleep when `api->vme_framethrower_has_active_lle()` returns true, and pass active FrameThrower context metadata into pre-unload `ivory_core_loader_reload()`.

##### 20. `emu/src/shell/emu_script.c` (Modify)
*   **Type / Scope**: s7 Scheme Machine Config Parser/Writer
*   **Proposed Changes**: Parse `:framethrower-mode` and `:framethrower-strict` in `(define-machine ...)` and emit them in `emu_script_save_machine_config()` only when set away from defaults so older binaries do not fail on unknown keys during rollback.

##### 21. `emu/src/ui/ui_workbench.c` (Modify)
*   **Type / Scope**: SDL3 / `microui` Workbench UI
*   **Proposed Changes**: Add FrameThrower mode selector (`Auto` / `HLE` / `LLE`), strict hazard toggle, and live latched-mode / board-stall status display in Machine Setup and status bar.

##### 22. `emu/src/shell/debug_ctl.c` (Modify)
*   **Type / Scope**: Live Debug IPC Server
*   **Proposed Changes**: Add the `ft` command family (`ft status`, `ft regs [slot|all]`, `ft disasm [slot] [addr] [N]`, `ft spad [slot] <addr> [N]`, `ft bit`, `ft step [slot|all] [N]`, `ft hazards`), wired exclusively through `.peek` and core read-only query APIs.

##### 23. `emu/src/shell/bug_report.c` (Modify)
*   **Type / Scope**: Diagnostic Bug-Report Bundler
*   **Proposed Changes**: Keep existing `color-screen.ppm`, extend `build_diagnostic_report()` to dump all 4 boards' ASQ PC, stack depth, stall states, P3 FIFO telemetry, latched microcode hashes, switchover history, and hazard counts, and emit non-default FrameThrower flags in `build_sanitized_config_scm()`.

#### Phase 1 — Automated Tests & Verification Drivers

##### 24. `emu/tests/test_vme_framethrower.c` (Modify)
*   **Type / Scope**: FrameThrower Unit Test Suite
*   **Proposed Changes**: Migrate attach calls to `FrameThrowerConfig`; replace raw v2 offset mutation (`ccu_buf[208]`) with a frozen `VFT0` v2 binary fixture testing v2→v3 de-interleaving, shared DP register splitting, and `asq_running == true` handling; add Pass-1 corrupt/unknown-critical-TLV rejection, full `{auto, hle, lle} × {stock, custom, zero-bank}` truth-table tests, and rate-limited Option 1B fault tests.

##### 25. `emu/tests/test_framethrower_asq.c` (Create)
*   **Type / Scope**: ASQ LLE, Diagnostics & Differential Lockstep Suite
*   **Proposed Changes**: Add unit tests for `XL-8136`/`XL-8137` instructions, dual `CA<31>`-indexed 3-word read FIFOs (+3 fast / +4 slow local latency), delay-slot neutralization (`ovneut`/`revneut`/`ovneuti`), 32-deep stack overflow/underflow, `uNO-PREEMPT` single-step & 4-cycle limit, `8137 div+ABORT` hazard detection, P3 FIFO handshakes/deadlock detection, per-scanline `EXT1` sync/VDP+RAMDAC DMA, `--framethrower-strict` hazard ring, side-effect-free `.peek` (RAMDAC + `DEBUG-MEMORY`), C-vs-`ivasm` 56-bit disassembly parity, a 248/248 `PHOTON-DIAGNOSTICS:*` runner (exiting `77` SKIP when `microload-74.ibin` is absent), and a dual-instance 41-opcode HLE↔LLE differential lockstep suite comparing architectural outputs with VBLANK frozen.

##### 26. `emu/tests/test_snapshot_reload.c` (Modify)
*   **Type / Scope**: Snapshot, COW Checkpoint & Hot-Reload Suite
*   **Proposed Changes**: Update for `IVORY_CORE_ABI_VERSION == 6U`; add pre-unload `ft_ctx_size` mismatch rejection test, live `reload-core` round-trip while FrameThrower LLE is active (verifying derived cache rebuild), and `IvoryCheckpoint` FrameThrower COW rewind tests covering VRAM/scratchpad/ucode restoration, `ivory_ckpt_memory_bytes()` accounting, `.snap`-load head-page reset, and deterministic input-log replay.

##### 27. `scripts/test-framethrower-color-demos.py` (Modify)
*   **Type / Scope**: Live Genera 8.3 Color E2E Verification Script
*   **Proposed Changes**: Add a `--framethrower-mode lle` test pass alongside default `auto` mode verifying Genera 8.3 Color boot, `CHECK-INTERBOARD-BUS`, and 1-board/4-board drawing/S-Graphics rendering under pure LLE.

#### Phase 2 — Optional Texas Instruments `TMS34082` FPU (Gated on Narrowed Open Question 4)

##### 28. `tools/ivasm/src/arch/framethrower/tms34082.lisp` (Create) & `xl8000.lisp` (Modify)
*   **Type / Scope**: `TMS34082` Disassembler for `PHOTON-FPU:*` Scratchpad Binaries
*   **Proposed Changes**: Decode the 20 `PHOTON-FPU:*` Scratchpad binaries (`microload-74.ibin` records `[76..95]`: `Fpu-Routine` + 9 FPU diagnostics) and Genera's 7-word `CHECK-FOR-FPU` probe to enumerate the exact `TMS34082` instruction subset, `CR` fields, and IEEE-754 single/double rounding/exception behaviors required for Phase 2.

##### 29. `emu/src/ft/ft_fpu_34082.c` (Create) & Integration Touches (Modify)
*   **Type / Scope**: Phase 2 Core `TMS34082` FPU Module + Shell Config/Snapshot/Debug Wiring
*   **Proposed Changes**: Implement `PhotonFpu` (allocated behind `PhotonBoard.fpu` only when `FrameThrowerConfig.fpu_enabled` is true) emulating the TI `TMS34082` in host-independent mode executing out of `boards[b].scratchpad` starting at `0x0000` when `FPU-CONTROL.FPU-RESET<20>` (`+0x403C0`) transitions `1→0`, respecting ASQ/VME Scratchpad arbitration priority and driving `COINT` into `ft_asq_lle.c`'s `FPCN` (`cop #xF80000`) mux. Add the critical `FPU0` TLV sub-chunk in `ft_snapshot.c`, `--framethrower-fpu` / `:framethrower-fpu` across `main.c`, `emu_script.c`, `ui_workbench.c`, `bug_report.c`, `ft regs` FPU dump in `debug_ctl.c`, and `CHECK-FOR-FPU` / `PHOTON-FPU:*` / `PHOTON-TEST-BOTH-FPU` tests in `test_framethrower_asq.c` + `emu/Makefile`.

#### Documentation & Repository Rules

##### 30. Project Documentation & Agent Rules (Modify)
*   **Files**: `docs/framethrower-architecture-and-pipelines.md`, `docs/plans/color-graphics-plan.md`, `docs/emulator/peripherals-and-backends.md`, `docs/emulator/gui-scripting-and-debug.md`, `docs/ROADMAP.md`, `.agents/rules/xl1200-merlin-hw.md`, `.agents/skills/xl1200-live-debug/SKILL.md`.
*   **Type / Scope**: Technical Documentation & Operational Runbooks
*   **Proposed Changes**: Update FrameThrower milestones, ABI v6 contract, mode truth table, `--framethrower-mode` / `--framethrower-strict` / `--framethrower-fpu` options, `debug_ctl ft` commands, and snapshot v3 compatibility notes, keeping all immutable human-authored blocks untouched.

### Verification Plan

*   **Compilation & Cross-Platform Builds**:
    *   Linux GCC (`ISA_MODE=runtime` & `portable`): `nix develop --command make -C emu -j all`
    *   Linux Clang (`-Werror`, `CORE_LTO_FLAGS=`): `nix develop --command make -C emu CC=clang ISA_MODE=portable CORE_LTO_FLAGS= -j all test` and `ISA_MODE=runtime`
    *   Windows MinGW-w64 & Wine: `nix develop .#mingw --command make -C emu TARGET_OS=windows -j all dist-win test-win`
    *   Nix Packages: `nix build --no-link .#default .#windows .#linux-bundle .#site`
*   **Unit, Diagnostic & Differential Lockstep Suites**:
    *   `nix develop --command make -C emu test` — all existing suites + `test_framethrower_asq` pass (`0` failures; `test_framethrower_asq` passes 248/248 `PHOTON-DIAGNOSTICS:*` and 41/41 HLE↔LLE differential lockstep cases when `microload-74.ibin` is present, cleanly exiting `77` SKIP for ROM/microload-dependent cases in asset-free CI).
    *   `make -C tools/ivasm test` — confirms `xl8000.lisp` Bank 1 / FPU disassembler updates pass all unit and round-trip checks.
*   **Core Binary Hygiene & ABI Checks**:
    *   `readelf -WS emu/build/obj/core/vme_framethrower.o emu/build/obj/core/ft_*.o` — zero non-zero writable `.data`/`.bss` sections; `libivory_core.so` exports solely `ivory_core_get_api`; `GNU_STACK` stays `RW`.
    *   `test_snapshot_reload` verifies ABI v6 pre-unload hot-reload guard, live LLE `reload-core`, `VFT0` v2→v3 upgrade, Pass-1 dry-run rejection, and `IvoryCheckpoint` COW rewind + deterministic replay.
*   **E2E & Documentation Checks**:
    *   `nix develop --command make -C emu test-e2e` and `scripts/test-framethrower-color-demos.py` under both default `--framethrower-mode auto` and `--framethrower-mode lle` (1-board and 4-board Genera 8.3 Color + `CHECK-INTERBOARD-BUS` + S-Graphics).
    *   `./scripts/check-human-prose.sh --against master` and `hugo --noBuildLock --source site --minify` pass with zero warnings.

--------------------------------------------------------------------------------

*Drafted with EGM*