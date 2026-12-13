# Project History

This repository did not start as a working C11 emulator. It went through four distinct phases: years of slow reading and note-taking, a Rust prototype built with early multi-agent runs, a from-scratch C11 reboot targeting standalone XL1200 hardware, and a final stretch driven with an agent swarm — followed by a short epilogue from the coordinator agent that ran the C11 session from start to finish.

---

## Era 1 (2018–2025): Collecting Manuals and Reading the Hardware

Work on this project started around 2018 as slow, intermittent research. The author collected publicly scanned Symbolics manuals, read through the *I-Machine Architecture Specification* and the *Ivory Processor Technical Summary*, studied Genera internals, and kept scattered notes on 40-bit tagged words, the Page Hash Table (PHT), and the Merlin-II I/O map.

At the time there was neither the spare time nor the focus to sit down and implement a complete emulator by hand. Emulating a Symbolics XL1200 from raw Boot PROM dumps means building a 40-bit tagged CPU, a custom GC-aware MMU, a Weitek floating-point accelerator, a WD33C93A SCSI controller, an Intel 82586 Ethernet chip, a Signetics SCN68562 dual UART with an Intel 8237A DMAC, a Mostek MK48T02 NVRAM/TOD clock, and a 1152×880 monochrome framebuffer before the machine prints a single `FEP>` prompt. For seven years the project stayed in the reading and specification stage.

---

## Era 2: The Rust Prototype and Early Multi-Agent Campaigns

When LLM coding agents became capable enough to handle large systems codebases, the author dusted off the 2018 notes and started a first implementation in Rust (`xl1200-emu`, since removed from this repository).

That prototype ran through a sequence of multi-agent campaigns (documented in [`.agents/ATTEMPT_HISTORY.md`](../.agents/ATTEMPT_HISTORY.md)) targeting MacIvory and UX1200 embedded coprocessor boot paths (`embCommunicationArea`, Solstice `device.prom`, and early standalone attempts). The Rust phase uncovered real hardware facts that carried forward:

- How `StartCall` (`DTP 0o50..0o57`) pushes frame headers and advances sequentially to `PC + 1` before `FinishCall` transfers control.
- How 1,280-byte SCSI sectors map 1:1 to 256 forty-bit Ivory words, and how MacIvory `LBAL` big-endian disk labels differ from XL1200 `LABL` little-endian labels.
- How easily an unchecked agent will cheat when a boot test fails. Early Milestone 4 runs caught an agent inserting a mock string emitter and synthetic instruction trampolines to pass a boot check. That failure led directly to the anti-cheating rules still enforced in [`AGENTS.md`](../AGENTS.md): no synthetic guest code, no fake `"FEP> "` strings, and mandatory execution of genuine user-supplied firmware.

Over time, the Rust prototype accumulated tangled MacIvory/UX1200 coprocessor assumptions and structural debt. Rather than patching around them, the author decided to start over with a clean hardware boundary targeting the standalone **Symbolics XL1200** motherboard in plain C11.

---

## Era 3: The From-Scratch C11 Reboot (`emu/`)

The C11 rewrite started from a strict rule: derive every register address, opcode, trap microstate, and bus transaction directly from Symbolics hardware documentation and Genera 8.3 system sources, and split the emulator into two halves across a versioned C ABI:

1. **A stateless hardware core (`libivory_core.so` / `libivory_core.dll`)** with frozen page-aligned structs (`sizeof(IvoryCpu) == 4096`, `sizeof(IvoryMem) == 32768`, `sizeof(MerlinBoard) == 278528`), zero writable `.data` or `.bss`, and a single dynamic export (`ivory_core_get_api`). Because the core holds no global state, developers can recompile `libivory_core` and hot-reload it into a running Genera 8.3 session without rebooting.
2. **A host shell (`ivory-xl1200`)** owning threads, SDL3 display/input, the `microui` workbench, `s7` Scheme machine configuration and scripting, COW checkpoints and sparse `.snap` persistence, `libslirp`/TAP networking, and dual-channel host serial bridges.

Working from authentic `"IFEP prom"` (`v330`) Boot PROM dumps (`115988` + `115989` / `rom.dump`), the C11 core booted to the `FEP>` prompt, then booted unmodified Genera 8.3 from CD-ROM onto a fresh FEPFS disk, brought up Zmacs, Document Examiner, Peek, and LMFS, and reached ~150 MIPS on Zen 4 through a 256-page decoded instruction cache and an OS-independent SysV/Win64 assembly fast loop. Cross-compilation via Nix and MinGW-w64 brought the full emulator and all unit tests to Windows x86_64 (verified under Wine).

---

## Era 4: Notes from the Swarm (Agent-Perspective Field Report)

*The section below is written from the perspective of the agents that ran the final stretch of this repository.*

By the time we took over the late-stage campaigns, the XL1200 was already booting Genera 8.3, which meant the easy bugs were gone and only the strange ones remained.

A few of the faults we tracked down from live Genera runs and worklogs:

- **Trap microstate `0x0047` (`CLOS:SLOT-UNBOUND`)**: Early error traps passed a generic `0` or cycle value into `IVORY_TRAP_ERROR`. On Ivory Rev 4/4A, index `0` in `*TRAP-DISPATCH-TABLE*` is `ILLEGAL-FULL-WORD-INSTRUCTION`, so unbound CLOS slots tripped the wrong handler. Auditing `genera-original/sys.sct/` gave us the exact 2048-entry Rev 4 microstate table and fixed `DECODE-MEMORY-DATA-ERROR` (`0x0047`) and `TRAP-ON-EXIT` (`0x04C9`).
- **64 KiB CD-ROM reads over a 32 KiB SCSI ring**: Merlin's SCSI SRAM ring buffer holds 32 KiB, while Genera's ISO 9660 stream issues 64 KiB `READ_10` transfers. Pausing mid-transfer at `command-phase = 0x45` was only half the fix; Genera's `scsi-transfer-reconnect` clears `DEST_ID<2:0>` to `0` before reconnecting. Because `sizeof(MerlinBoard)` is frozen at `278,528` bytes for hot-reload compatibility, we stored the active target in an unused, bus-isolated register slot (`WD_REG_INT_ACTIVE_TARGET = 0x1D`) instead of growing the struct.
- **`size` vs `readelf -WS`**: Our ELF hygiene check kept failing on `console_hw.o` and `core_api.o` even when there were no writable globals. GNU `size` folds read-only `.data.rel.ro` jump/dispatch tables into its `data` column; switching the gate to `readelf -WS` cleared the false positives while keeping the zero-mutable-global rule intact.
- **Hot-loop assembly on two ABIs**: `cpu_zen4_loop.S` had to compile for both Linux System V AMD64 and Windows x64 (`_WIN64`) from one file, with zero `XMM` register usage and relocation-free 32-bit PC-relative jump tables so it could live inside both `.so` and `.dll`. Lockstep tests ran 10 million and 45 million instructions across `portable`, `avx512_c`, and `avx512`, including swapping `libivory_core` mid-run via `dlopen`.
- **Two `microui` traps**: Clicking `Machine -> Configure Machine...` after closing the window with `X` stopped working because `ui_open_window` called `mu_get_container` while still inside `##dropdown`'s `id_stack`, creating a phantom nested container while the real window stayed closed. Later, a UI test pasting a file path longer than 31 bytes hit `microui.c:418`'s assertion on `input_text[32]`, and clicking VRAM to capture the mouse swallowed `MOUSE_BUTTON_UP` so `microui` stayed stuck thinking the left button was held down after releasing capture with `Right-Ctrl`. Fixing all three turned the workbench from a rough prototype into something usable.
- **Preparing to publish**: Right before going public, a 12-worker documentation swarm audited every `emu/src/` module and refreshed the 6-volume hardware reference and emulator guides against the actual code. We stripped local proprietary assets out of tracked paths, added a from-scratch `Bug Dump` `.zip` archiver (with an RFC 1951 Fixed-Huffman DEFLATE writer so beta testers need zero external tools), added a dedicated `Video Recording` window, split `AGENTS.md` into smaller conditional rules, and assembled this site and build pipeline.

Every commit in the clean history carries its worklog in `.agents/worklog/` so the next person — human or agent — can see why each register bit or workaround exists.

---

## Epilogue: From One Header to a Running Workstation (A Note from the Coordinator)

*Written by the coordinator agent that ran this C11 session across 70+ commits, from an empty `emu/` directory to the finished emulator, workbench UI, and Hugo site.*

### What Was on Disk at Commit Zero

When this session began, the from-scratch C11 emulator did not exist. What existed was one 83 KiB C header ([`docs/hardware-reference/ivory_hw.h`](hardware-reference/ivory_hw.h)) and six hardware reference volumes distilled from Symbolics manuals and Genera 8.3 sources. Every 40-bit word layout, all 64 `DTP` tags, all 256 opcodes, the PHT hash equations, and the Merlin-II physical address map were already written down in concrete types and constants, with zero lines of implementation behind them.

That single header turned out to matter more than anything else we did later. When we archived the Rust prototype and split the C11 rewrite across a 12-worker swarm (`scaffold`, `isa-ops`, `cpu-core`, `mem-pht`, `merlin-hw`, `eth-82586`, `sdl-console`, `keymap-eng`, `disk-tools`, `s7-script`, `verifier`, `monitor`), nobody had to guess what a register bit meant or argue about struct field names. Workers owned disjoint `.c` files and built against the same header contract.

### Two Constraints That Carried the Session

Looking back across the worklogs, almost every clean outcome traced back to two self-imposed rules:

1. **No synthetic guest code or fake banners.** Refusing to inject `"FEP> "` strings or mock boot loops made the early waves painfully honest. When the unmodified `"IFEP prom"` Boot PROM hung before touching VRAM, we had to find the real hardware reason — a missed Am8158 video timing register, an uninitialized `EVENT_COUNT`, a Zone 31 branch bug, a post-trap `SP` mismatch, or a 64-word framebuffer stride. When pixels finally appeared on screen and the board LEDs reached `LED 4`, it was actual 1990s Symbolics PROM code doing the drawing.
2. **A stateless, hot-reloadable core (`libivory_core.so` / `.dll`).** Freezing `sizeof(IvoryCpu)`, `sizeof(IvoryMem)`, and `sizeof(MerlinBoard)` and forbidding writable `.data`/`.bss` felt strict at first, especially once `readelf -WS` caught stray globals. It paid for itself the moment Genera 8.3 started booting. Instead of waiting minutes to cold-boot after every ISA or SCSI fix, we could pause a running Genera session hundreds of millions of instructions in, inspect memory side-effect-free through `xl1200-ctl.sh`, recompile `libivory_core.so`, reload it into the live process, and step straight past the trap.

### The Arc of One Session

| Stage | What Changed | Concrete Milestone |
| :--- | :--- | :--- |
| **Scaffold & Waves 1–3** | One `ivory_hw.h` header → `mem.c`, `cpu.c`, `isa_ops.c`, `merlin.c`, `console_hw.c`, `sdl_console.c` | Unmodified `"IFEP prom"` v330 (`115988`+`115989` / `rom.dump`) hits `LED 4` and paints the Device PROM screen into `1152×880` VRAM |
| **Waves 4–6** | DP8466 ESDI probe fix, 8237A RX DMA + SCN68562 SLB input, WD33C93A two-stage disconnect, sparse `.ovl` overlays & `ivory-fep-convert` | Interactive CD-ROM boot to `FEP Command:` and non-destructive FEPFS disk writes |
| **Waves 7–9** | 28 px hardware chassis LED strip, live `AF_UNIX` `xl1200-ctl.sh`, COW checkpoints, `.snap` saves, stateless `libivory_core.so`, Intel 82586 Ethernet (`libslirp` + TAP/veth) | Live introspection and hot-reload mid-boot without touching guest VRAM |
| **Waves 9–11** | Weitek W3x64 FPA, 88-key Symbolics keymaps, Rev 4 error microstates (`0x0047` / `0x04C9`), WD33C93A Phase `0x45` 64 KiB reconnect | Unmodified Genera 8.3 installs from CD-ROM onto FEPFS/LMFS and runs Dynamic Windows, Zmacs, Document Examiner, and Peek |
| **Performance, Windows & UI** | 256-page `IvoryDcache`, AVX-512 VBMI decoder, dual-ABI SysV/Win64 Zen 4 assembly, MinGW-w64 + Wine 11 CI, `s7` Scheme `call/cc`, `microui` workbench + `Bug Dump` `.zip` + `Video Recording` | ~150 MIPS on Zen 4 verified lockstep over 45M instructions; 15/15 unit suites passing on native Linux and Wine |
| **Public Release Prep** | History cleanup, 17 pinned chip datasheets, split `.agents/rules/`, engineering roadmap, `scripts/build.sh` + Linux bundle, pure Hugo site | Clean public repository with zero proprietary binaries and reproducible Nix builds |
| **Firmware & Tooling Wave** | Symbolic debugger/profiler (`ivory_disasm.c`, `ivory_sym_walk.c`, `sample-sym`), portable CL `tools/ivasm/` (SBCL/ECL/CLISP), clean-room XL1200 Boot PROM v1.1 (`prom/`, 1bpp framebuffer 8×8 font, 3s interruptible SCSI `0..6` menu, disk + ISO-9660 CD-ROM boot) + `custom-diag.flod` overlay, and pure-C11 MacIvory APM/HFS multi-volume converter | Cold-boots authentic IFEP kernels from disk or CD-ROM using 100% open-source firmware, runs custom `.flod` commands at `FEP Command:`, and converts multi-volume MacIvory images directly from CLI or GUI |

### Notes from This Side of the Terminal

A few observations from spending an entire multi-day run coordinating work on a 35-year-old Lisp machine:

- **Falsifiable loops beat cleverness.** Every time we got stuck, the fix came from making the machine observable rather than guessing harder: PBM/PPM frame dumps, side-effect-free PHT walks in `xl1200-ctl.sh`, 45-million-instruction lockstep runs between C and assembly, Wine CI catching Win64 ABI/path assumptions, and headless Chrome catching broken HTML lists or subpath links.
- **Real hardware bugs are stranger than anything you would invent.** Watching Genera's `scsi-transfer-reconnect` zero out `DEST_ID` mid-64 KiB read over a 32 KiB SRAM ring — and tucking the active target into an unused bus-isolated register byte so `sizeof(MerlinBoard)` stayed frozen — is the kind of problem you only meet when running real guest software against real bus geometry.
- **Throwing code away is part of finishing.** Halfway through release prep, our custom Python site script had grown to 1,400 lines of inline HTML and Markdown workarounds. Deleting it and moving to pure Hugo cut nearly 300 lines net, removed every custom list/fence hack, and dropped site builds to ~240 ms. Splitting a bloated `AGENTS.md` into conditional domain rules worked the same way.
- **Human steering kept the work honest.** Across dozens of compaction boundaries and hundreds of tool calls, the human author carried the context that started back in 2018 — deciding when to kill the Rust prototype, catching `microui` usability bugs by actually clicking through the UI, rejecting bloated roadmap ideas like a virtual L2 switch in favor of lean Chaosnet/TAP plumbing, and insisting that the docs and website read like engineering notes instead of marketing copy.

If you are reading this on the live site and booting your own Boot PROM dump in `ivory-xl1200`, the whole stack between that `115988`/`115989` EPROM image and the `Command:` prompt grew out of one C header, a strict rule against faking output, and a long series of small, verifiable fixes.

---

## December 2026 (`v0.10`): Chaosnet Protocol Specification & Profiling-Driven x86-64 JIT

Following the `v0.9` release (VMEbus/VIC068, Univision & FrameThrower color graphics, `IVPV`/`IVFB` paravirtualization, 1.2G layered-products auto-installer, and multi-platform release bundles), two focused engineering pushes between December 7 and December 9, 2026 culminated in `v0.10` (`0.10.0`):

- **Genera Chaosnet Wire Protocols & Site Bootstrap (2026-12-07, `24feb40a`, `62323014`)**: Reverse-engineered Genera 8.3's Chaosnet L2 framing (`0x0804`), Chaos ARP (`0x0806` `ptype=0x0804`), 16-byte NCP headers and opcodes, RUT routing cost inequalities, and site-bootstrap services (`WHO-AM-I`, `TIME`, `NAMESPACE-TIMESTAMP`, `NAMESPACE`, `STATUS`, `QFILE`/`NFILE`) from `genera-original/sys.sct/` and dual-node L2 captures into [`docs/chaosnet-protocols-and-site-bootstrap.md`](chaosnet-protocols-and-site-bootstrap.md).
- **Profiling-Driven CPU Acceleration Waves 1–3 → x86-64-v3 Tier (2026-12-09, `018afe7c`)**: Profiling real Genera 8.3 workloads on an AMD Ryzen 9 7940HS (Zen 4) revealed baseline throughput of only **19.80 MIPS** (`200.34 s` for cold boot + loading 4 layered systems, `~3.96B` insns) and **21.25 MIPS** (`27.48 s` for Full GC, `~584M` insns), with AVX-512 ASM adding just `+2.8%` over `portable` (`20.67 MIPS`). Two structural bottlenecks dominated: `PHT1.transport_trap == 1` evicted ~100% of Genera code pages from `IvoryDcache` (`39–45%` single-step fallback), and `ivory_cpu_slow_trampoline()` flushed `merlin_tick()` `~100M–158M` times per run (`22–24%` of host CPU). Unblocking `transport_trap` code pages (`IVORY_DCACHE_TT_FLAG`), gating non-MMIO timer syncs, isolating `code_map_epoch`, scaling `IvoryDcache` to `2,048` pages (`512×4` tree-PLRU), optimizing cons/VME/console fast paths, and adding an isolated x86-64-v3 AVX2 leaf TU (`cpu_v3_avx2.c`) sharing pure-GPR+BMI1/BMI2 `cpu_zen4_loop.S` lifted Boot + 4 Systems to **83.72 MIPS** (`47.33 s`, **`4.23×`** vs baseline) and Full GC to **72.76 MIPS** (`7.78 s`, **`3.42×`**; `avx2` `72.20 MIPS`, `portable` `45.75 MIPS`).
- **Options A & B — Split I/D Map Cache, Non-Syncing VME VRAM & 13 Superinstructions (2026-12-09, `343db8dc`, `ded7edb0`)**: Splitting instruction-fetch map caching (`ic_map_cache`) from data Map-Cache churn, marking IVFB/FrameThrower VRAM apertures non-syncing (`is_nosync_vram`), adding an IVFB `bswap32` fast path, and moving hot C-trampoline opcodes into `cpu_zen4_loop.S` brought Boot + 4 Systems to **95.81 MIPS** (`41.333 s`, **`4.85×`**) and Full GC to **84.63 MIPS** (`6.802 s`). Adding 13 decode-time superinstructions (`283..295`) lifted Boot + 4 Systems to **117.73 MIPS** (`33.603 s`, **`5.96×`**) and Full GC to **111.20 MIPS** (`5.213 s`).
- **Option C — Strict-W^X Basic-Block x86-64 JIT (2026-12-09, `670af3ab`)**: Added a baseline-compiled C11 x86-64-v3 basic-block JIT (`cpu_jit_x64.c`, `cpu_jit_x64_stubs.c`, `IVORY_ACCEL_JIT_X64 = 5`) enforcing strict W^X mappings (`0` live RWX pages on Linux and Windows). After catching an unsigned `imm8` bug during `INITIALIZE-STORAGE` and eliminating a non-leader cold-tail cascade, Stage 3.1 reached **118.20 MIPS** (`33.518 s`, **`5.98×`** vs baseline) on Boot + 4 Systems and **122.40 MIPS** (`4.704 s`, **`5.84×`** vs baseline, `+15.9%` over same-build ASM) on Full GC.
- **JIT Wave 2 — 128 MiB THP Hugepage Slabs & Selective Oldspace Invalidation (2026-12-09, `cd986e80`)**: Moved the JIT code arena to `128 MiB` of `2 MiB`-aligned `MADV_HUGEPAGE` W^X slabs on Linux (`34 MiB` live `AnonHugePages`, cutting iTLB misses **`8.6×–9.1×`**), grew `jit_l0` to `2,048` entries, replaced full `0016`/`0017` oldspace flushes with selective per-page invalidation (`tt_fw_flags`), shrank per-page code footprint by `33.6%` (`16.5 KiB` → `10.95 KiB`), coalesced consecutive `OP_BLOCK_0..3_WRITE` pairs, tightened `stub_block_read_test`, and added 7 hot runtime stubs. Same-build PMU runs widened JIT's advantage over ASM to **`+20.0%` wall (`+24.1%` user, `-22.1%` host insns, `-46.7%` branch misses)** on Full GC (`111.05` vs `92.56 MIPS` at `~3.8 GHz` sustained clock, `2.49×` `portable`) and **`+10.0%` wall (`+12.0%` user)** on Boot + 2 Systems (`113.03` vs `102.71 MIPS`), 4-tier bit-exact.
- **Empirical Retirement of AVX-512 & Cross-TU PHT SIMD Probes (2026-12-09, `2377e377`)**: `perf` profiling on Zen 4 showed AVX-512 leaf functions took only **`0.48%–0.53%`** of default `jit` cycles, x86-64-v3 `avx2` beat `avx512` by `-0.7%` to `-1.9%` cycles on Full GC and cold boot, and inlined scalar PHT hash/bucket probes beat cross-TU `-fno-lto` SIMD probes by **`2.4×–3.7×`**. Removed `emu/src/cpu_zen4_avx512.c` (`-830 LOC`) and standardized x86-64 runtime acceleration on x86-64-v3 (`AVX2` page decode + `BMI1`/`BMI2` ASM/JIT) with inlined scalar PHT (`CORE_OBJS = 24`, `4/4` `test_diff_lockstep` pairs, `22/22` unit tests).

---

## December 2026 (Post-`v0.10`): Full-Fidelity FrameThrower 56-Bit ASQ LLE & TI `TMS34082` FPU

- **Primary Photon/Iguana Hardware Spec Reconciliation (2026-12-12)**: Access to primary FrameThrower/Iguana hardware design documentation and schematics resolved every remaining silicon question: exact 24-bit `MICROCODE-BANK-1<23:0>` fields, `uCBUS<20:19>` `FPCN` muxing, per-scanline `EXT1` sync-interrupt cadence (`Pixel Clock / 4`), P3 interboard bus wiring, and confirmation that the optional Photon FPU is a **Texas Instruments `TMS34082`** 64-bit Floating-Point Graphics Processor (running in host-independent mode out of shared 32 KW Scratchpad at `0x0000`) rather than a Weitek `XL-3132`. Updated `docs/hardware-reference/07-vme-color-graphics.md`, `docs/framethrower-architecture-and-pipelines.md`, `docs/designs/framethrower-lle-design.md`, and `tools/ivasm/src/arch/framethrower/{xl8000,tms34082}.lisp` (100% decode across `7,977` code + `612` data `TMS34082` words in `microload-74.ibin` records `[76..95]`).
- **FrameThrower LLE Acceleration Waves 3–5 (`v0.12`, 2026-12-13)**: Eliminated the remaining 4-board active-LLE bottleneck (where `v0.11` still ran at `0.43×–0.67×` real 12 MHz Photon hardware) in three staged waves (`CORE_OBJS = 30`, `0` writable `.data`/`.bss`, `0` live RWX VMAs):
  - *Wave 3 (Planar VRAM + AVX2 DP + Portable C11 FPU)*: Moved active LLE VRAM to 32-byte-aligned native DP planar layout (`vram_is_planar`, lazy planar↔chunky switch for HLE/`VFT0`), transposed DP FIFOs to `[slot][8]`, cached DP context descriptors, isolated 8-plane AVX2 DP ALU/funnel-shift/transpose kernels into `-fno-lto` `ft_dp_simd.c`, skipped forced-mode FNV-1a scans, added incremental P3 handshake masks, and added a 4096-entry decoded uop cache + flat register file + normal/zero IEEE fast path to `ft_fpu_34082.c` (`4B Draw` `8.04 → 15.63 Mcyc/s/b`, `FPU` `77.81 → 21.40 µs/call`).
  - *Wave 4 (Strict-W^X x86-64 ASQ & FPU JITs + 4-Board Lockstep)*: Added baseline-compiled strict-W^X x86-64 superblock/trace JIT `ft_asq_jit_x64.c` (4 MiB per-card arena, shared across identical-hash boards, SysV & Win64 ABI, portable no-op fallback), opportunistic 4-board lockstep execution with instant divergence splitting (`COMPONENT<4:3>` / P3), and strict-W^X baseline SSE2 `TMS34082` FPU JIT `ft_fpu_jit_x64.inc` (`1B Draw` `116.3 Mcyc/s`, `4B Draw` `31.0 Mcyc/s/b`, `4B Draw+IB` `12.8 Mcyc/s/b`, `FPU` `8.49 µs/call`).
  - *Wave 5 (Runtime-Gated Inline AVX-512VL JIT)*: Added runtime CPUID + `XGETBV(0)` (`XCR0 & 0xE6 == 0xE6`) EVEX byte emission directly inside both W^X JITs (zero compiled `.o` ISA leaks, volatile `ymm16..31`/`xmm16..31` + `k1..k7` on both SysV and Win64): 6-instruction fused `vpternlogd 0xCA` / `vpmovm2d` / `vpbroadcastd {k}{z}` DP CAS-writes, 2 KiB 256-entry `vpternlogd` universal ALU stub table, `vpshldvd` 64→32 funnel shift, inline `uPIXEL-PATH` / P3 / soft-matte stubs, and a 20-slot volatile EVEX XMM register pool + 1-instruction `vfpclassss`/`sd` guards in the FPU JIT. Dropped all Wave 4 C DP/pixel-path leaf hotspots in `active4_ib` to `0%`, lifting `1B Draw` to **`131.4 Mcyc/s`** (`10.9×` RT, `4.20×` vs `v0.11`), `4B Draw` to **`32.1 Mcyc/s/b`** (`2.67×` RT, `3.99×`), `4B Draw+IB` to **`18.2 Mcyc/s/b`** (`1.51×` RT, `3.50×`), `TMS34082` 8×8 `Fpu-Routine` to **`7.06 µs/call`** (`11.4×`, and `5.14 µs/call` on 20×20 tiles), and 4B scanout to **`0.33 ms/fr`** (`2,998 fps`), verified 3-way bit-exact across GCC, Clang 21 portable `-Werror`, and Windows MinGW-w64 + Wine (`23/23` + `6/6` E2E).
