# Multithreaded Peripherals & Asynchronous Host I/O Plan (Optional / Hypothetical)

> **Status: Optional / Hypothetical Design Plan (`[TODO]`, Tier 3 / Stretch)** — Not currently scheduled for implementation. Recorded as an architectural reference if profiling later reveals host-I/O stalls (network polling, slow storage, or heavy VME graphics command lists) impacting CPU throughput or interactive UI/audio responsiveness. See [`docs/ROADMAP.md`](../ROADMAP.md) for overall sequencing.

**Target Emulator:** C11 XL1200 Emulator (`emu/`)  
**Key Reference Files:** [`emu/src/shell/main.c`](../../emu/src/shell/main.c), [`emu/src/merlin/merlin.c`](../../emu/src/merlin/merlin.c), [`emu/include/ivory_asm_offsets.h`](../../emu/include/ivory_asm_offsets.h), [`emu/src/ui/sdl_audio.c`](../../emu/src/ui/sdl_audio.c), [`emu/src/vme/vme_univision.c`](../../emu/src/vme/vme_univision.c)

---

## 1. Motivation & Scope

Today, `emu_thread_main` in [`emu/src/shell/main.c`](../../emu/src/shell/main.c) executes the Ivory CPU, `merlin_tick()`, SCSI/serial/console stepping, VME peripheral ticks, and `eth_82586_poll_rx()` sequentially on a single emulation thread under `rt->state_mu` (while the main thread owns SDL3 rendering, `microui`, `s7`, non-blocking Debug IPC, and `serial_host` polling, and SDL3's audio thread runs `sdl_audio.c` via a lock-free SPSC ring).

Moving additional peripherals or host I/O onto separate worker threads introduces a specific set of architectural, memory-ordering, ABI, and determinism challenges in `emu/`. This document catalogs those constraints and defines the cleanest host-shell-only offloading architecture should multithreaded I/O ever be pursued.

---

## 2. Architectural Challenges & Invariants

### 2.1 Stop-the-World Quiescence (Hot-Reload, Snapshots, Checkpoints, Reset)
Right now, `emu_thread_main` in [`emu/src/shell/main.c`](../../emu/src/shell/main.c#L1793-L1955) is the single writer holding `rt->state_mu` around CPU execution, `merlin_tick`, and `eth_82586_poll_rx`. The SDL main thread, Debug IPC, and `s7` scripts simply acquire `state_mu` to pause, reset, save/load `.snap` files, take COW checkpoints, or hot-reload `libivory_core.so`.

With async peripheral threads, every barrier operation requires a **quiescence protocol** across *all* worker threads:
- **Hot-reload (`dlclose`/`dlopen` of `libivory_core.so`)**: If any peripheral thread is still executing inside core code when `dlclose()` runs, the process crashes immediately.
- **Snapshots & COW checkpoints**: Serializing `MerlinBoard`, `io_sram`, or VRAM while a background thread is mid-DMA produces torn, unrecoverable state.
- **Pause / Reset / Rewind**: In-flight async disk, network, or GPU commands must be cleanly parked or drained so a stale completion never fires *after* a reset or rewind.

### 2.2 Shared Memory & DMA Coherency (`io_sram`, VRAM, VME SRAM)
On the XL1200, Console/Serial (AM9517), SCSI (WD33C93A), and Ethernet (i82586) all DMA directly into `mem->io_sram` (`64 KW`), and VME graphics engines (Univision 82786 GP, FrameThrower ASQ) share Display List SRAM, Scratchpad, and VRAM with the CPU:
- **Data races & release/acquire ordering**: `io_sram`, VRAM, and `MerlinBoard` fields are currently plain non-atomic C structs. An async DMA worker MUST publish payload writes with **release** semantics *before* updating status registers or raising an IRQ, and the CPU must read them with **acquire** semantics — otherwise Genera's ISR can observe stale sector or packet bytes on weakly-ordered CPUs (ARM64) or under compiler reordering.
- **40-bit `IvoryWord` atomicity & lock ordering**: Concurrent CPU MMIO and peripheral state mutation require either per-device locks or lock-free SPSC queues separating the **bus-facing register shadow** from **worker state**, carefully preventing lock-order inversions (CPU → device lock vs. worker → bus/IRQ lock).

### 2.3 Lockless IRQ Aggregation, ASM Fast Path & Idle-Yield Wakeups
- **Hot-loop IRQ polling**: [`emu/src/merlin/merlin.c`](../../emu/src/merlin/merlin.c#L685-L691) recomputes `board->irq_active_cached = merlin_pending_irqs(board) & board->irq_ctrl.raw` non-atomically, and the x86-64 Zen 4 ASM loop reads `BOARD_OFF_IRQ_CACHED` and `BOARD_OFF_DMA_PENDING` directly ([`emu/include/ivory_asm_offsets.h`](../../emu/include/ivory_asm_offsets.h#L94-L95)). With multiple writers, plain recomputation drops IRQ edges; concurrent sources require an atomic per-source `irq_pending_mask` (`atomic_fetch_or`/`atomic_fetch_and`) plus atomic recomputation of `irq_active_cached` whenever either `irq_pending_mask` or `irq_ctrl` changes.
- **Waking a yielded CPU**: Both hardware idle yield and `IVPV` idle yield park `emu_thread_main` in `emu_cond_timedwait_us(&rt->wake_cv, &rt->state_mu, wait_us)` ([`emu/src/shell/main.c`](../../emu/src/shell/main.c#L1966-L2052)). Async peripherals raising an IRQ must signal `wake_cv` without deadlocking on `state_mu`, and the activity counters inspected by `slice_idle` (`scsi.activity_count`, `eth.{tx,rx}_packets`, `mmio_activity_count`) must be atomic and block idle yielding while async work is in flight.

### 2.4 Determinism, Replay, Puppet E2E & Guest Timing Assumptions
This is typically the hardest correctness problem:
- **Non-deterministic scheduling**: Host OS thread scheduling varies how many Ivory instructions execute before a SCSI read, Ethernet RX, or GP command completes — breaking `--clock deterministic`, `--steps`, `--puppet`, `test-e2e`, and reproducible bug reports.
- **Guest timing expectations**: Some firmware and Genera paths assume tight timing relationships (e.g., Univision's `set-fast-page-p` `BITBLT` microsecond benchmark, polled IFEP timeouts, or `.y4m`+`.wav` virtual-clock synchronization).
- **Required mitigation**: Any asynchronous peripheral MUST support a **synchronous / deterministic mode** (or virtual-clock completion timestamps) automatically enforced whenever `--clock deterministic`, `--steps`, or `--puppet` is active.

### 2.5 Synchronous Register Side Effects vs. Slow Backend Work
Merlin-II's I/O Board 0 chips (DUSCC, AM9517, WD33C93A) share the **two-step polled read/write latch** (`board->io0_polled_latch`, [`emu/src/merlin/merlin.c`](../../emu/src/merlin/merlin.c#L1244-L1275)). Because the CPU reads the latched byte on the immediately following instruction, MMIO register reads and writes themselves MUST remain **synchronous** with the CPU — only slow backing operations (host socket/TAP/`libslirp` polling, disk `pread`/`pwrite`, or long VME graphics command lists) can run asynchronously behind a queue.

### 2.6 Core ABI, Frozen Struct Sizes & Cross-Platform Boundary
`libivory_core.so` currently links **only `libm` and `libc`** (zero OS threading dependencies, zero writable `.data`/`.bss` in `core/*.o`) and enforces frozen layout sizes (`sizeof(IvoryCpu) == 4096U`, `sizeof(IvoryMem) == 32768U`, `sizeof(MerlinBoard) == 278528U`) across Linux LP64 and Windows MinGW-w64 LLP64:
- Embedding `pthread_mutex_t` or Win32 `CRITICAL_SECTION` directly in `MerlinBoard` would break struct layout parity and core library purity.
- All worker threads, mutexes, condvars, and event loops MUST therefore live exclusively in the **host shell** behind opaque pointers and callbacks — following the existing pattern established by `sdl_audio.c`, `eth_slirp`, `serial_host`, and `vme`.

---

## 3. Recommended Practical Split: What Is Actually Worth Offloading

```mermaid
flowchart LR
    subgraph CORE["libivory_core.so (100% Single-Threaded, Zero OS Thread Deps)"]
        CPU["Ivory CPU + Merlin-II MMIO<br/>(PIT, NVRAM, C-Bus, Polled Latches,<br/>VIDEO_CTRL, Sync Registers)"]
    end

    subgraph SHELL["Host Shell (Opaque Callbacks & SPSC Rings)"]
        IO["High-Value Host I/O Thread<br/>eth_slirp / eth_tap / serial_host<br/>-> SPSC Rings + wake_cv"]
        DISK["Optional Async SCSI Disk Worker<br/>pread/pwrite behind queue<br/>(sync fallback in deterministic mode)"]
        GFX["Optional VME GPU Worker<br/>82786 GP / FrameThrower ASQ HLE<br/>(only if profiling shows CPU stalls)"]
        AUD["SDL3 Audio Thread [DONE]<br/>sdl_audio.c SPSC ring"]
    end

    CPU <-->|"Lock-Free SPSC / Drain"| IO
    CPU <-->|"Queue / Sync Fallback"| DISK
    CPU <-->|"Command Queue + VRAM Sync"| GFX
    CPU -->|"SPSC Transitions"| AUD
```

| Priority | Subsystem | Architecture & Trade-Offs |
| :--- | :--- | :--- |
| **High Value / Cleanest Fit** | **Ethernet (`eth_slirp` / `eth_tap`) & Serial (`serial_host`)** | Move host socket/TAP/`libslirp` polling onto a dedicated host-shell I/O thread that pushes received frames/bytes into lock-free SPSC rings and signals `wake_cv`. `emu_thread_main` drains the SPSC rings synchronously at slice boundaries — keeping **`libivory_core.so` 100% single-threaded** with zero memory-ordering risk inside `io_sram` or `MerlinBoard`, zero hot-reload hazard, and trivial quiescence! |
| **High Value (Conditional)** | **Backing Disk I/O (SCSI `pread`/`pwrite`)** | Optional host-shell async worker if slow host storage causes UI/audio hitching. Must drain before snapshot/reset/hot-reload and fall back to synchronous I/O in deterministic/puppet/step modes. |
| **Medium Value (Profile-Gated)** | **VME Graphics Coprocessors (Univision 82786 GP / FrameThrower ASQ HLE)** | Natural hardware command-queue boundary (`*MAIN-QUEUE*` / Display List SRAM), but only worth the complexity if profiling shows noticeable CPU stalls. Requires VRAM synchronization or double-buffering with SDL `render_rgba`, quiescence barriers, and synchronous fallback for deterministic tests. |
| **Keep Synchronous** | **82C54 PIT, MK48T02 NVRAM/RTC, C-Bus regs, two-step polled register latches, `VIDEO_CTRL` beeper latch** | Trivial arithmetic tightly coupled to `cpu->cycle_count` and `cpu->microsecond_clock`; offloading adds synchronization overhead with zero benefit. |

---

## 4. Hypothetical Phased Rollout (If Ever Adopted)

1. **Phase A — Host-Shell Network & Serial I/O Thread (Zero Core Changes)**:
   - Place `eth_slirp` / `eth_tap` / `serial_host` polling on a host-shell thread behind lock-free SPSC RX/TX rings.
   - Wake `rt->wake_cv` on RX arrival; drain rings on `emu_thread_main` at slice boundaries (preserving single-writer `libivory_core.so`, full hot-reload safety, and trivial snapshot quiescence).
2. **Phase B — Quiescence Barrier & Optional Async SCSI Disk Worker**:
   - Add a host-shell quiescence barrier helper (`emu_quiesce_workers()` / `emu_resume_workers()`) invoked around `save`/`load` snapshots, COW checkpoints, reset/rewind, and `libivory_core.so` hot-reload.
   - Gate async SCSI backing I/O off automatically when `--clock deterministic`, `--steps`, or `--puppet` is active.
3. **Phase C — Atomic IRQ Aggregation & Profile-Gated VME GPU Offload**:
   - Convert `irq_pending_mask` / `irq_active_cached` and `slice_idle` activity counters to C11 atomics (verifying x86-64 Zen 4 ASM offset parity in `ivory_asm_offsets.h`).
   - Offload heavy VME command queues (`*MAIN-QUEUE*` / 82786 Display List) only if real Genera Color System profiling demonstrates measurable CPU blocking.
