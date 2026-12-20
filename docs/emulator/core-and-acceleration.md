# Emulator Core Architecture, Hot-Reload ABI & Multi-Tier Acceleration

This document is the engineering reference for the from-scratch C11 Ivory CPU core, memory subsystem, Weitek W3x64 FPA, hot-reloadable `libivory_core` shared-library boundary, and multi-architecture acceleration stack (x86-64-v3 AVX2/ASM + strict-W^X basic-block JIT, ARMv8.0-A + NEON ASM, and portable C11) under `emu/`.

For peripheral hardware models (Merlin-II motherboard, VMEbus & Univision/FrameThrower/`IVPV`/`IVFB` expansion cards, WD33C93A SCSI, SCN68562 DUSCC, MK48T02 NVRAM, Intel 82586 Ethernet, console beeper) see [Peripherals & Backends](peripherals-and-backends.md); for the SDL3 console, `s7` scripting, and debug IPC see [GUI, Scripting & Debug](gui-scripting-and-debug.md). For the empirical postmortem on retiring the former Zen 4 AVX-512 tier, see [AVX-512 Historical Note](../avx512.md).

---

## 1. Core Module Map (`emu/`)

Every file in `libivory_core` (`42` C11 `CORE_SRCS` — 16 CPU + 7 Merlin + 4 VME + 14 FrameThrower + `core_api.c` — plus `1` x86-64 ASM unit when `ASM_ENABLED=1` = **`43` `CORE_OBJS`**, or `+2` ARM64 ASM units when `ARM64_ASM_ENABLED=1` = **`44` `CORE_OBJS`**) compiles cleanly with `-std=c11 -Wall -Wextra -Werror` and carries **zero bytes** of writable `.data` or `.bss`:

| File | Responsibility |
| :--- | :--- |
| `emu/include/ivory_hw.h` | Architectural 40-bit `IvoryWord`, opcodes, trap vectors, Rev 4 microstates, `IvoryPhtEntry`, grouped bit-run `ivory_pht_hash()`, Merlin-II PMA constants (synced 1:1 with [docs/hardware-reference/ivory_hw.h](../hardware-reference/ivory_hw.h)) |
| `emu/include/ivory_emu.h` | Frozen page-aligned state structs (`IvoryCpu`, `IvoryMem`, `MerlinBoard`), `IvoryDcache` (`512×4` pages + split I-TLB), `IvoryDecodedSlot`, `IvoryAccelTier`, `IvoryHandlerId` (`0..295`), and internal APIs |
| `emu/include/ivory_core_api.h` | Hot-reload function-table contract (`IVORY_CORE_ABI_VERSION = 6`) |
| `emu/include/ivory_asm_offsets.h` | Single source of truth for struct field offsets shared by C (`_Static_assert` verified in `cpu.c`), `cpu_zen4_loop.S`, and `cpu_jit_x64*.c` |
| `emu/include/ivory_jit_x64.h` | Stage 3 / Wave 2 strict-W^X x86-64 JIT contract (`128 MiB` arena, `64 KiB` stubs, `jit_l0[2048]`, `IvoryJitPage`, `IvoryJitLoopCtx`, GPR ABI, and x86-64 emitter helpers) |
| `emu/src/cpu/asm_abi.h` | OS-independent x86-64 GAS macros (`ABI_FUNC_BEGIN`, SysV CFI + Win64 `.seh_*` `.xdata`/`.pdata`, universal callee-saved GPR mapping) |
| `emu/src/cpu/core_api.c` | Exports read-only `k_ivory_core_api` via sole dynamic symbol `ivory_core_get_api()` |
| `emu/src/shell/core_loader.c` | Host shell `dlopen`/`LoadLibraryA` loader with temp-copy hot reload and ABI validation |
| `emu/src/cpu/mem.c` | Sparse multi-bank RAM (`IvoryMemBanks`, up to 776 MW across Main + Mem0..2), Zone 31 / PHT / `DTP_PHYSICAL_ADDRESS` translation, inlined scalar `ivory_pht_hash()` & 4-lane `pht_probe_bucket()`, Table-13 cycle LUTs, split I/D Map Cache (`code_map_epoch`, `used_for_icache`), resident `mc_miss` / `TT_FLAG` I-cache page resolution, single-translation `ivory_mem_cycle_write()`, `ivory_mem_is_ram_pma()`, dirty bitmaps, hardware watchpoints |
| `emu/src/cpu/cpu.c` | Reset/init, 128-word stack cache, internal registers `#o000..#o1077`, pre/post-trap dispatcher, persistent 512-entry `ic_l0`/`asm_l0`, `inval_epoch`/`code_map_epoch` & non-MMIO `SYS`/`LISP` sync gating, selective `0016`/`0017` oldspace invalidation, Mode-0 event-horizon timer batching (`cpu_compute_horizon_us()`), direct-threaded C loop (`cpu_run_threaded`), slow-path trampoline, and `AVX2_ASM` / `JIT_X64` dispatch |
| `emu/src/cpu/cpu_decode.c` | Pure leaf decoded instruction page cache (`IvoryDcache`: 2,048 pages, `512×4`-way 3-bit tree-PLRU, `8 KiB` tag directory, `tt_fw_flags`, embedded split `ic_map_cache`), scalar 256-word decoder, `TT_FLAG` oldspace fullword classification (`HANDLER_TRAP_FETCH_TRANSPORT`), Wave 3.2 addressing-mode specialization (`272..282`), 13 Option B superinstructions (`283..295`), and 2-way decode dispatch (`avx2 -> scalar`) |
| `emu/src/cpu/cpu_v3_avx2.c` | Isolated `-mavx2 -mbmi -mbmi2 -mlzcnt -mpopcnt -mmovbe` (`-fno-lto` on ELF) leaf TU: baseline-pinned (`IVORY_BASELINE_X64`) `CPUID`/`XGETBV` `cpu_detect_x64_v3()` / `ivory_host_select_tier()` / `ivory_host_select_decode_tier()` and zero-gather 2-half `vpshufb` `ivory_decode_page_avx2()` (2.8× faster than scalar; pure C11 fallback under `-DIVORY_FORCE_PORTABLE=1`) |
| `emu/src/cpu/cpu_zen4_loop.S` | OS-independent pure x86-64-v3 GPR + BMI1/BMI2 threaded assembly hot loop (zero XMM/YMM/ZMM/AVX-512), Map-Cache-aware `READ_DATA_FAST` / `WRITE_RAW_FAST` / `WRITE_DATA_FAST`, 512-entry persistent L0 page switcher, 16-way split conditional branches, Wave 3.2 specialized handlers (`272..282`), and 13 Option B superinstructions (`283..295`) |
| `emu/src/cpu/cpu_jit_x64.c` (+ `_arena.c`, `_stubs.c`, `_analysis.c`, `_emit.c`) | Pure baseline-compiled C11 3-pass whole-page basic-block x86-64-v3 JIT compiler, strict-W^X `128 MiB` THP arena, `64 KiB` shared RX stub table, `jit_l0[2048]`, and execution driver |
| `emu/src/cpu/cpu_arm64_neon.c`, `cpu_arm64_loop.S`, `asm_abi_arm64.h` | ARMv8.0-A + NEON page decoder (`neon_c`) and 64-bit ARM assembly hot loop (`arm64_asm`) |
| `emu/src/cpu/isa_call.c` | Fullword & packed `StartCall`, `FinishCall`, `Entry` (`#o176/#o177`), `Return*`, `Catch*`, `BindLocative*` |
| `emu/src/cpu/isa_stack.c` | Stack ops, branches, loops, `TYPE-MEMBER`, predicates (incl. `-NO-POP` trap pop rule), `STACK-BLT` |
| `emu/src/cpu/isa_arith.c` | Fixnum, single-float FPA fast path, bignum step, ALU & rotator, `LDB`/`DPB` |
| `emu/src/cpu/isa_lisp.c` | `CAR`/`CDR`/`ENDP`, `RPLACA`/`RPLACD`, `MEMBER`/`ASSOC`/`RGETF` (with single-read cons helpers `ivory_fast_cdr_read()`, `lisp_fast_cons_peek_cell()`, `compute_car_and_cdr()`), arrays, lexical/instance vars, logic ops, generic/message dispatch |
| `emu/src/cpu/isa_sys.c` | `BLOCK-0..3-*`, `READ/WRITE-INTERNAL-REGISTER`, `MEMORY-READ/WRITE`, `STORE-CONDITIONAL`, `COPROCESSOR-READ/WRITE`, `HALT` |
| `emu/src/cpu/fpa_w3x64.c` | Complete Weitek W3164/W3364 IEEE-754 single/double FPA coprocessor (`SR0..SR11`, rounding modes, status nibbles, wrapped underflow) |

*(Note: `emu/src/cpu_zen4_avx512.c` was retired after empirical Zen 4 profiling showed AVX-512 accounted for only `0.48%–0.53%` of total JIT cycles and regressed `-0.7%` to `-0.83%` vs x86-64-v3; see [AVX-512 Historical Note](../avx512.md).)*

Peripheral, VMEbus, and FrameThrower core modules (`merlin/*.c`, `vme/*.c`, `ft/*.c`) are also compiled into `libivory_core` (bringing `CORE_OBJS` to `43` on x86-64 / `44` on ARM64 / `42` portable) with zero writable static state; see [Peripherals & Backends](peripherals-and-backends.md).

---

## 2. Hot-Reloadable `libivory_core` ABI (v6)

The thin host shell (`ivory-xl1200`: SDL3 console, `s7` scripting, debug IPC, snapshot persistence, media loaders) owns all guest state in heap/mmap buffers and invokes the core exclusively through `const IvoryCoreApi *api` returned by `ivory_core_get_api()`. This allows live rebuilding and hot-reloading of `libivory_core.so` (Linux) or `libivory_core.dll` (Windows) mid-session without rebooting Genera.

### ABI Invariants (`_Static_assert` Enforced)
- **ABI Version**: `IVORY_CORE_ABI_VERSION == 6U` (extends v5 with FrameThrower LLE/FPU `FrameThrowerConfig`, `ft_ctx_version`/`ft_ctx_size` pre-unload guard, `VmeDeviceOps.peek`/`.on_rebind`, and opaque `IvoryCheckpoint` COW rewind hooks in [ivory_core_api.h](../../emu/include/ivory_core_api.h), with `0` `_reserved` slots carved).
- **Frozen Page-Aligned & ASM/JIT-Shared State Sizes**:
  - `sizeof(IvoryCpu) == 4096U` (4 KiB)
  - `sizeof(IvoryMem) == 32768U` (32 KiB)
  - `sizeof(MerlinBoard) == 278528U` (272 KiB)
  - `sizeof(IvoryDecodedSlot) == 8U`
  - `sizeof(IvoryAsmLoopCtx) == 112U`
  - `sizeof(IvoryJitLoopCtx) == 136U` (prefix at offset `0` is `IvoryAsmLoopCtx`), `sizeof(IvoryJitL0Entry) == 32U`
- **Stateless Core DSO**: Zero writable `.data` and zero `.bss` across all `core/*.o` objects (`readelf -WS` / `make -C emu check-core-hygiene`), sole dynamic export `ivory_core_get_api` (`-fvisibility=hidden`), zero SDL/libslirp dependencies, and non-executable stack (`GNU_STACK RW`, `.section .note.GNU-stack,"",@progbits` in assembly units).
- **ISA Hygiene**: Baseline `CORE_OBJS` (including `cpu_jit_x64*.o`, `ft_asq_jit_x64.o`, and `ft_fpu_34082.o`) contain zero AVX/AVX2/AVX-512 instructions; `cpu_zen4_loop.o` uses only GPR + BMI1/BMI2 (zero SIMD); `cpu_v3_avx2.o` and `ft_dp_simd.o` isolate AVX2 (`ymm`) with zero AVX-512 (`zmm`/`k0..k7`) and pin CPUID/XGETBV dispatch functions to baseline x86-64. FrameThrower's strict-W^X ASQ and FPU JITs emit runtime-gated 128/256-bit EVEX (`AVX-512VL`) opcodes purely as byte sequences into RX slabs when host CPUID + `XGETBV(0)` confirm OS support (`XCR0 & 0xE6 == 0xE6`).
- **Automatic Reload Coherence (`core_cookie` & `vme_bus_rebind_ops`)**: `IvoryDcache` stores `core_cookie = (uintptr_t)&ivory_dcache_flush` (a function pointer inside the active DSO). On the first execution after a `dlopen`/`LoadLibraryA` hot reload, the address mismatch automatically destroys/rebuilds `dcache->jit` (releasing any compiled code referencing old DSO trampoline addresses), flushes `IvoryDcache` and L0 tables, and re-selects `accel_tier`/`decode_tier`; `vme_bus_rebind_ops()` simultaneously rebinds all attached VMEbus card `VmeDeviceOps` pointers to the newly loaded core.

### Sparse Multi-Bank RAM Expansion (Up to 776 MW)
`IvoryMem` supports authentic XL1200/Merlin-II memory expansion across four banks (`IvoryMemBanks` in [ivory_emu.h](../../emu/include/ivory_emu.h), `--ram-mw 1..776`):
- **Bank 0 (Main Motherboard RAM)**: `0x00000000`, up to `8 MW` (4× 2 MW IFEP probes).
- **Banks 1–3 (`Mem0`–`Mem2` Expansion Boards)**: `0x10000000`, `0x20000000`, and `0x30000000`, up to `256 MW` per slot (`8 + 3 × 256 = 776 MW` maximum), backed by demand-paged OS virtual memory (`emu_sparse_alloc` via `mmap` / `VirtualAlloc`) so unreferenced expansion pages consume zero host RSS.
- **ECO Presence Reporting**: `MERLIN_VME_TIMEOUT_PMA` (`0x0A000008`, default `MERLIN_ECO_DEFAULT = 0xFFF5FFF1`) advertises populated expansion boards (`0x1` present vs `0xF` absent in `Mem0..2` nibbles `<7:4>`, `<11:8>`, `<15:12>`), and sparse `.snap` v2 archives persist touched expansion pages in `EBNK` chunks.

---

## 3. Fast-Path Execution Primitives

### 3.1 Decoded Instruction Page Cache (`IvoryDcache`, `cpu_decode.c`)
Instead of decoding 40-bit instruction words (CDR sequence codes, Even/Odd halfword extraction, fullword classification, opcode validation) on every instruction:
- **Geometry**: **2,048 decoded pages** organized as **512 sets × 4 ways** with **3-bit tree-PLRU** replacement (`plru[512]`), holding persistent 512-entry `asm_l0` (`8 KiB`), persistent 512-entry `ic_l0` (`12 KiB`), and the split 512×4-way instruction map cache (`ic_map_cache`, `32 KiB`).
- **Full 4 GW Scaling in 8 KiB**: `IvoryDcache` maintains an **8 KiB 4-way tag directory** (`uint32_t ppn_tags[512][4]`), folding all 24 PPN bits (`(k ^ (k >> 9) ^ (k >> 18)) & 511`). Both physical RAM PPNs (`0..2^24-1`) and Boot PROM pages (`IVORY_DCACHE_PROM_SENTINEL | page`) share the same O(1) lookup with zero resizing up to 4 GigaWords.
- **Caching `PHT1.transport_trap == 1` Code Pages**: Packed instructions (`DTP 0o60..0o77`) are non-pointers and can never trigger instruction-fetch transport traps; only fullword oldspace pointers can. `ppn_tag` encodes `IVORY_DCACHE_TT_FLAG` (`1U << 25`), decode-time oldspace fullwords emit `HANDLER_TRAP_FETCH_TRANSPORT` (`271`), and `tt_fw_flags[512][4]` records `IVORY_DCACHE_FW_EPH_PTR` (`0x01`) / `IVORY_DCACHE_FW_ZONE_PTR` (`0x02`) so writes to internal registers `0016` (`ephemeral_oldspace`) or `0017` (`zone_oldspace`) invoke **selective oldspace invalidation** (`ivory_dcache_invalidate_oldspace()`) — invalidating only matching `(set, way)` dcache/JIT/L0 entries instead of flushing all decoded and JIT-compiled pages.
- **516-Slot Strided Page Mirror**: Each 256-word page decodes into 512 halfword slots (`slot = ((vma & 0xFF) << 1) | is_odd`) bracketed by **`HANDLER_PAGE_EXIT` sentinels** at slot `-1` (`raw_slots[0]`) and slots `512..514` (`raw_slots[513..515]`). Every 8-byte `IvoryDecodedSlot` holds `{ uint16_t handler_id, int8_t stride, uint8_t aux, uint32_t imm }` — using reload-safe integer IDs (`0..511`) rather than raw code pointers.
- **O(1) Write Coherence**: Every RAM write invokes `ivory_mem_note_ram_write_pma()` -> `ivory_dcache_invalidate_ppn()` checking `ppn_tags[set][0..3]`, bumping `dcache->inval_epoch` only on matching hits and clearing only affected `asm_l0`/`jit_l0` slots.

### 3.2 Split I/D Map Cache, Inlined Scalar PHT & Event-Horizon Sync Gating
- **Split I/D Map Cache (`ic_map_cache` & `code_map_epoch`)**: Instruction fetches use a dedicated 512×4-way `ic_map_cache` inside `IvoryDcache` paired with `IvoryMem::code_map_epoch` and `IvoryMapCacheEntry::used_for_icache`. Heavy data Map-Cache churn (1,024-entry data cache) never evicts decoded instruction pages, `ic_l0`, `asm_l0`, or `jit_l0`; explicit `invalidate_map_entry` / `load_map_entry` on code VPNs and full `invalidate_map_cache` maintain exact coherence. Resident `mc_miss` PHT reloads execute trap-free inside `ivory_mem_resolve_icache_page()`.
- **Inlined Scalar PHT Hash & 4-Lane Probe (`mem.c`)**: Both `ivory_pht_hash()` (15-op grouped bit-run) and `pht_probe_bucket()` (4-lane scalar loop) are inlined directly into `mem.c`. Empirical Zen 4 microbenchmarks showed the inlined scalar probe (`2.95–3.32 ns/call`) beats cross-TU `-fno-lto` SIMD probes (`8.10–10.90 ns/call`) by `2.4×–3.7×`.
- **Single-Translation Writes & Single-Read Cons Ops**: `ivory_mem_cycle_write()` fast-paths Map-Cache/Zone-31 writes back to the resolved `IvoryWord *slot`; `isa_lisp.c` eliminates double cons-cell reads in `OP_RGETF`, `OP_MEMBER`, `OP_ASSOC`, `OP_SET_TO_CDR_PUSH_CAR`, `compute_cdr`, and `OP_RPLACD`.
- **Non-MMIO `SYS`/`LISP` Sync Gating & Mode-0 Timer Horizon**: `cpu_sys_op_needs_sync()` and `cpu_pma_needs_mmio_sync()` skip timer flushes and ASM/JIT exits for RAM, `io_sram`, monochrome VRAM, and VME `is_nosync_vram` apertures unless `inval_epoch` or `code_map_epoch` changed. `cpu_compute_horizon_us()` caps deterministic batches up to `1024 µs` (`256 µs` when VME/Ethernet polling is active) and honors 82C54 Mode-0/1/4/5 latch semantics (an already-asserted Mode-0 `OUT` stays HIGH until reprogrammed via MMIO, so only still-counting channels bound the horizon while periodic Modes 2/3 keep a 1 µs bound).

### 3.3 Addressing-Mode Specialization & 13 Decode-Time Superinstructions
During page decode (`cpu_decode.c` and `cpu_v3_avx2.c`), the decoder runs two safe peephole passes shared across portable C, AVX2, ASM, and JIT (JIT unmasks them back to base ops before basic-block codegen):
- **Wave 3.2 Addressing-Mode Specialization (`272..282`)**: Pre-specializes hot `OP_PUSH`, `OP_POP`, and `OP_MOVEM` addressing modes (`FP`, `LP`, `SP_IDX`, `IMM`, `SP_POP`) to eliminate runtime mode switches.
- **Stage 2 (Option B) Superinstructions (`283..295`)**: Fuses 13 high-frequency consecutive pairs (`PUSH_FP+PUSH_FP`, `PUSH_FP+LDB`, `PUSH_FP+PTR_PLUS`, `PUSH_FP+TYPE_MEMBER`, `PUSH_FP+BR_FALSE`, `PUSH_FP+SET_TAG`, `TYPE_MEMBER+BR_FALSE`, `EQ+BR_FALSE`, `LESSP+BR_FALSE`, `LESSP+BR_TRUE`, `EQ_NP+BR_TRUE_XPOP`, `ZEROP+BR_FALSE`, `BLOCK1_WRITE_PAIR`) with exact mid-pair bailout and branch-target unmasking.

### 3.4 Strict-W^X Basic-Block x86-64 JIT (`cpu_jit_x64.c`, `cpu_jit_x64_stubs.c`)
`IVORY_ACCEL_JIT_X64` (`5`) is a whole-page basic-block x86-64-v3 compiler written in pure baseline-compiled C11 emitting pure GPR + BMI1/BMI2 machine code (zero SIMD, zero dynamic relocations):
- **Strict W^X Memory Protection**: No memory mapping is ever simultaneously writable and executable (`0` `PROT_READ|PROT_WRITE|PROT_EXEC` or `PAGE_EXECUTE_READWRITE` pages). Pages transition strictly `RW -> RX` (`mmap`/`mprotect` on Linux; `VirtualAlloc`/`VirtualProtect` + `FlushInstructionCache` on Windows).
- **Wave 2 `128 MiB` THP Arena & `64 KiB` Shared Stubs**: On Linux, the `128 MiB` arena is aligned to `2 MiB` boundaries (`IVORY_JIT_CHUNK_ALIGN = 2 MiB`, `64 KiB` on Windows) and advised with `madvise(MADV_HUGEPAGE)` (`emu_os_jit_advise_hugepage()`). Slab 0 holds the permanently-RX `64 KiB` shared stub table (`~21 KiB` used), reachable via 5-byte `rel32` calls/jumps from all compiled pages; compiled pages pack at `16 B` alignment inside `2 MiB` W^X slabs (`10.95 KiB` average per compiled page, `64 KiB` compile scratch, `2048` max relocs). Live `/proc/<pid>/smaps` inspection during Genera 8.3 Boot + 4 Systems confirms `34 MiB` of 2 MiB `AnonHugePages`, `1` anonymous RX VMA, and `0` RWX mappings, cutting iTLB misses by **`8.6×–9.1×`**.
- **Demand Compilation & Dynamic Leaders**: Pages compile on their 32nd entry (`hit_count >= 32`) after collecting warm entry slots into `ext_leaders[8]`. Subsequent uncompiled entry points trigger `ASM_EXIT_NEW_LEADER`, recording the slot in `ext_leaders`, setting `new_leader_pending = 1`, and coalescing recompilations at power-of-two milestones (`64, 128, 256, ...`) — never recompiling when `!new_leader_pending`.
- **Basic-Block Optimizations & Out-of-Line Hot Stubs**: Coalesces up to `32` straight-line instructions (`JIT_MAX_BLOCK_LEN`) with unified stack-cache bounds checks, `(Predicate -> CondBranch)` tail fusion, `OP_PUSH+OP_PUSH` fusion, coalesced same-BAR `OP_BLOCK_0..3_WRITE` pair fusion (`stub_block_write_pair`), intra-block `tos_is_fixnum` propagation, dead write-through elision (`skip_wt`), `mode==3` immediate specialization, widened `OP_ENTRY_REST_ACCEPTED` (handling spread and exact-max apply rest args natively), tightened zero-spill `stub_block_read_test`, `jit_l0[2048]` direct cross-page chaining, and out-of-line pure-GPR stubs including `stub_p_dpb`, `stub_memory_read_address`, `stub_memory_write`, `stub_block_read_alu`, `stub_block_read_shift`, `stub_push_lexical_var`, and `stub_stack_blt_address`.

---

## 4. Runtime Acceleration Tiers (`ISA_MODE` & `IVORY_ACCEL`)

### Build-Time (`ISA_MODE`) and Runtime (`IVORY_ACCEL`) Controls
| Knob | Values | Behavior |
| :--- | :--- | :--- |
| `make -C emu ISA_MODE=...` | **`runtime`** (default), `portable`, `native` | `runtime` compiles baseline portable C11 plus isolated x86-64-v3 (`cpu_v3_avx2.c`, `cpu_zen4_loop.S`) and W^X JIT (`cpu_jit_x64*.c`) units selected dynamically via `CPUID`/`XGETBV`; `portable` builds pure C11 only (any 64-bit LE arch); `native` adds `-march=native` |
| `IVORY_ACCEL=...` (env var) | **`auto`** / **`jit`** (default on x86-64-v3+), `avx2` / `v3`, `avx2_c` / `v3_c`, `arm64_asm` / `neon_c` (on `aarch64`), `portable`, legacy aliases `avx512` (-> `avx2`) & `avx512_c` (-> `avx2_c`) | Overrides runtime tier selection at startup (useful for lockstep A/B verification and benchmarking) |

### Tier Breakdown (`IvoryAccelTier`)
| Enum Value | Name | `IVORY_ACCEL` | Page Decode | Execution Loop | Host Requirement |
| :---: | :--- | :--- | :--- | :--- | :--- |
| `0` | `IVORY_ACCEL_PORTABLE64` | `portable` | Scalar C11 | C11 computed-goto (`cpu_run_threaded`) | Any 64-bit LE CPU & OS (`x86_64`, `aarch64`, `riscv64`) |
| `1` | `IVORY_ACCEL_AVX2_C` | `avx2_c`, `v3_c` *(alias: `avx512_c`)* | AVX2 (`cpu_v3_avx2.c`) | C11 computed-goto (`cpu_run_threaded`) | x86-64-v3 (`AVX2`, `BMI1/2`, `LZCNT`, `POPCNT`, `MOVBE`, OS `XMM`/`YMM`) |
| `2` | `IVORY_ACCEL_AVX2_ASM` | `avx2`, `v3` *(alias: `avx512`)* | AVX2 (`cpu_v3_avx2.c`) | Pure-GPR x86-64-v3 ASM (`cpu_zen4_loop.S`) | x86-64-v3 (Linux SysV & Windows x64) |
| `3..4` | *(reserved)* | — | — | Retired AVX-512 tiers (enum values preserved for ABI compatibility) | — |
| `5` | `IVORY_ACCEL_JIT_X64` | `auto`, `jit` | AVX2 (`cpu_v3_avx2.c`) | Strict-W^X basic-block x86-64-v3 JIT (`cpu_jit_x64*.c`) | x86-64-v3 + W^X `ivory_jit_probe_wx()` pass |
| `6` | `IVORY_ACCEL_ARM64_NEON_C` | `neon_c` | NEON (`cpu_arm64_neon.c`) | C11 computed-goto (`cpu_run_threaded`) | ARMv8.0-A (`aarch64`) |
| `7` | `IVORY_ACCEL_ARM64_ASM` | `auto`, `arm64_asm` | NEON (`cpu_arm64_neon.c`) | ARM64 ASM hot loop (`cpu_arm64_loop.S`) | ARMv8.0-A (`aarch64` Linux & macOS) |

All active tiers use the inlined scalar `ivory_pht_hash()` and 4-lane `pht_probe_bucket()` in `mem.c`. When `IVORY_ACCEL` is unset or `auto`, `ivory_host_select_tier()` picks `JIT_X64` on x86-64-v3 hosts where `ivory_jit_probe_wx()` succeeds (falling back to `AVX2_ASM`, then `PORTABLE64`), or `ARM64_ASM` on `aarch64` hosts (falling back to `PORTABLE64`).

---

## 5. Verified Benchmarks & Bit-Exact Lockstep

Measured on an AMD Ryzen 9 7940HS (Zen 4) running genuine **Genera 8.3** workloads (`--headless --no-audio --no-idle-yield --ram-mw 16 --rtc-y2k-shift --disk-overlay`, `fep330/rom.dump`):

### Genera 8.3 Campaign Progression (`bench_phase1_load.scm` ~3.96B insns & Full GC ~566M–576M insns)
| Milestone | Tier | Boot + 4 Systems (`3.96B` insns) | Full GC (`566M–576M` insns) | Notes |
| :--- | :--- | :---: | :---: | :--- |
| Pre-Waves Baseline | `avx512` (retired) | `200.34 s` (`19.80 MIPS`, `1.00×`) | `27.48 s` (`21.25 MIPS`, `1.00×`) | `PHT1.TT` uncached + per-op timer sync |
| Waves 1–3 (`018afe7c`) | `avx2` / `avx512` | `47.33 s` (`83.72 MIPS`, `4.23×`) | `7.78–7.84 s` (`72.2–72.8 MIPS`, `3.4×`) | `TT_FLAG`, sync gating, `512×4` dcache, x86-64-v3 AVX2 |
| Stage 1 — Option A (`343db8dc`) | ASM | `41.33 s` (`95.81 MIPS`, `4.85×`) | `6.80 s` (`84.63 MIPS`, `4.04×`) | Split I/D map cache, VME nosync VRAM, hot ASM ops |
| Stage 2 — Option B (`ded7edb0`) | ASM | `33.60 s` (`117.73 MIPS`, `5.96×`) | `5.21 s` (`111.20 MIPS`, `5.27×`) | 13 decode-time superinstructions (`283..295`) |
| Stage 3.1 — Option C (`670af3ab`) | **`jit`** | **`33.52 s` (`118.20 MIPS`, `5.98×`)** | **`4.70 s` (`122.40 MIPS`, `5.84×`)** | Strict-W^X basic-block JIT (`+15.9%` vs same-build ASM on GC) |
| JIT Wave 2 (`cd986e80`, THP + stubs) | **`jit`** | `35.04 s` @ `3.78 GHz` (`32.52 cyc/insn`, `87.71 host insns/guest`) | `5.17 s` @ `3.8 GHz` (**`+20.0%` wall / `+24.1%` user vs same-build ASM**, `2.49×` `portable`) | `128 MiB` `2 MiB` THP slabs (`34 MiB` hugepages, **`8.6×–9.1×` fewer iTLB misses**), `jit_l0[2048]`, selective `0016`/`0017` invalidation |
| Post-AVX-512 Retirement (`2377e377`) | **`jit`** | Boot + 2 Sys (`1.054B` insns): `8.58 s` (`31.51B` cycles, `90.19B` host insns) | Shorter GC (`+341.7M` insns): `2.94 s` (`10.25B` cycles, `27.95B` host insns) | Unified x86-64-v3 + JIT + inlined scalar PHT; `avx2` used fewer host insns than retired `avx512` |

### Lockstep Verification (`27/27` Unit Suites)
- **Full-Tier Bit-Exactness**: From identical Genera 8.3 snapshots, `jit`, `avx2`, and `portable` produce **100% bit-exact** instruction counts, SCSI counts, PCs, and LED states.
- `emu/tests/test_cpu_core.c` & `emu/tests/test_vme_bus.c`: Verify `scalar == avx2` `memcmp` decode parity (including Wave 3.2 `272..282`, 13 Option B superinstructions `283..295`, and `TT_FLAG` oldspace fullwords), selective `0016`/`0017` oldspace invalidation, W^X arena packing (`0` RWX in `/proc/self/maps`), and full-core lockstep across all tiers (`step`, `portable`, `avx2_c`, `avx2`, `jit`).
- `emu/tests/test_diff_lockstep.c` + `prom/diag/` (`emu/tests/fixtures/diag-prom.dump`): Runs a 6-suite clean-room Ivory Rev 4/4A diagnostic PROM (or any `--rom` such as `fep330/rom.dump`) in parallel across **4/4 lockstep pairs** on x86-64-v3+ hosts (`step-oracle vs portable64-c`, `portable64-c vs avx2-c`, `portable64-c vs avx2-asm +hot-reload`, `portable64-c vs jit-x64 +hot-reload`) plus a built-in COW-checkpoint rewind divergence bisector self-test with 40-bit disassembly.
- `emu/tests/test_snapshot_reload.c`: Verifies 10M-step bit-exact register/memory/cycle parity across tiers **including mid-run `dlopen`/`LoadLibraryA` hot-reload of `libivory_core`** on Linux and Windows/Wine.

---

## 6. Build, Override & Test Commands

```bash
# Default build (ISA_MODE=runtime: portable baseline + dynamic x86-64-v3 AVX2 + W^X JIT)
nix develop --command make -C emu -j all

# Pure portable C11 build (zero x86 intrinsics/assembly/JIT)
nix develop --command make -C emu -j ISA_MODE=portable all

# Run all 27 unit test suites (exit 77 = SKIP for ROM-dependent checks when ROMs are absent)
nix develop --command make -C emu test

# Force a specific execution tier at runtime
IVORY_ACCEL=portable ./emu/build/ivory-xl1200 --headless --rom 115988-e.bin --rom-hi 115989-e.bin
IVORY_ACCEL=avx2_c   ./emu/build/ivory-xl1200 --headless --rom 115988-e.bin --rom-hi 115989-e.bin
IVORY_ACCEL=avx2     ./emu/build/ivory-xl1200 --headless --rom 115988-e.bin --rom-hi 115989-e.bin
IVORY_ACCEL=jit      ./emu/build/ivory-xl1200 --headless --rom 115988-e.bin --rom-hi 115989-e.bin
```
