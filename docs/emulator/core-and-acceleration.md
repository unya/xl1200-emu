# Emulator Core Architecture, Hot-Reload ABI & 3-Tier Acceleration

This document is the engineering reference for the from-scratch C11 Ivory CPU core, memory subsystem, Weitek W3x64 FPA, hot-reloadable `libivory_core` shared-library boundary, and three-tier execution engine (`portable`, `avx512_c`, `avx512`) under `emu/`.

For peripheral hardware models (Merlin-II motherboard, VMEbus & Univision/FrameThrower/`IVPV`/`IVFB` expansion cards, WD33C93A SCSI, SCN68562 DUSCC, MK48T02 NVRAM, Intel 82586 Ethernet, console beeper) see [Peripherals & Backends](peripherals-and-backends.md); for the SDL3 console, `s7` scripting, and debug IPC see [GUI, Scripting & Debug](gui-scripting-and-debug.md).

---

## 1. Core Module Map (`emu/`)

Every file in `libivory_core` is portable C11 (or OS-independent x86-64 GAS assembly) compiled with `-std=c11 -Wall -Wextra -Werror`:

| File | Responsibility |
| :--- | :--- |
| `emu/include/ivory_hw.h` | Architectural 40-bit `IvoryWord`, opcodes, trap vectors, Rev 4 microstates, `IvoryPhtEntry`, `ivory_pht_hash()`, Merlin-II PMA constants (synced 1:1 with [docs/hardware-reference/ivory_hw.h](../hardware-reference/ivory_hw.h)) |
| `emu/include/ivory_emu.h` | Frozen page-aligned state structs (`IvoryCpu`, `IvoryMem`, `MerlinBoard`, `IvoryDcache`, `IvoryDecodedSlot`) and internal APIs |
| `emu/include/ivory_core_api.h` | Hot-reload function-table contract (`IVORY_CORE_ABI_VERSION = 5`) |
| `emu/include/ivory_asm_offsets.h` | Single source of truth for struct field offsets shared by C (`_Static_assert` verified in `cpu.c`) and `cpu_zen4_loop.S` |
| `emu/src/asm_abi.h` | OS-independent x86-64 GAS macros (`ABI_FUNC_BEGIN`, SysV CFI + Win64 `.seh_*` `.xdata`/`.pdata`, universal callee-saved GPR mapping) |
| `emu/src/core_api.c` | Exports read-only `k_ivory_core_api` via sole dynamic symbol `ivory_core_get_api()` |
| `emu/src/core_loader.c` | Host shell `dlopen`/`LoadLibrary` loader with temp-copy hot reload and ABI validation |
| `emu/src/mem.c` | Sparse multi-bank RAM (`IvoryMemBanks`, up to 776 MW across Main + Mem0..2), Zone 31 / PHT / `DTP_PHYSICAL_ADDRESS` translation, Table-13 cycle LUTs, Map Cache, `map_epoch`, dirty bitmaps, hardware watchpoints |
| `emu/src/cpu.c` | Reset/init, 128-word stack cache, internal registers `#o000..#o1077`, pre/post-trap dispatcher, 64-entry L0 I-cache, 256-µs timer batching, direct-threaded Tier 0 runner (`cpu_run_threaded`), Tier 2 slow-path trampoline |
| `emu/src/cpu_decode.c` | Pure leaf decoded instruction page cache (`IvoryDcache`: 256 pages, 128×2-way, 1 KiB tag directory) and scalar 256-word page decoder |
| `emu/src/isa_call.c` | Fullword & packed `StartCall`, `FinishCall`, `Entry` (`#o176/#o177`), `Return*`, `Catch*`, `BindLocative*` |
| `emu/src/isa_stack.c` | Stack ops, branches, loops, `TYPE-MEMBER`, predicates (incl. `-NO-POP` trap pop rule), `STACK-BLT` |
| `emu/src/isa_arith.c` | Fixnum, single-float FPA fast path, bignum step, ALU & rotator, `LDB`/`DPB` |
| `emu/src/isa_lisp.c` | `CAR`/`CDR`/`ENDP`, `RPLACA`/`RPLACD`, `MEMBER`/`ASSOC`/`RGETF`, arrays, lexical/instance vars, logic ops, generic/message dispatch |
| `emu/src/isa_sys.c` | `BLOCK-0..3-*`, `READ/WRITE-INTERNAL-REGISTER`, `MEMORY-READ/WRITE`, `STORE-CONDITIONAL`, `COPROCESSOR-READ/WRITE`, `HALT` |
| `emu/src/fpa_w3x64.c` | Complete Weitek W3164/W3364 IEEE-754 single/double FPA coprocessor (`SR0..SR11`, rounding modes, status nibbles, wrapped underflow) |
| `emu/src/cpu_zen4_avx512.c` | Isolated `-march=znver4 -fno-lto` TU: stateless `CPUID`/`XGETBV` `ivory_host_select_tier()`, 4-ZMM VBMI page decoder, 4-insn `vpshufbitqmb` PHT hash, 64B 4-way PHT bucket probe |
| `emu/src/cpu_zen4_loop.S` | OS-independent Zen 4 x86-64 threaded hot execution loop (~45 inlined opcodes, 64-entry L0 decoded-page switcher, single C slow-path trampoline) |

Peripheral and VMEbus core modules (`merlin.c`, `vme_bus.c`, `vme_univision.c`, `vme_framethrower.c`, `vme_ivpv.c`, `vme_ivfb.c`, `nvram_mk48t02.c`, `scsi_wd33c93.c`, `eth_82586.c`, `console_hw.c`) are also compiled into `libivory_core` with zero writable static state; see [Peripherals & Backends](peripherals-and-backends.md).

---

## 2. Hot-Reloadable `libivory_core` ABI (v5)

The thin host shell (`ivory-xl1200`: SDL3 console, `s7` scripting, debug IPC, snapshot persistence, media loaders) owns all guest state in heap/mmap buffers and invokes the core exclusively through `const IvoryCoreApi *api` returned by `ivory_core_get_api()`. This allows live rebuilding and hot-reloading of `libivory_core.so` (Linux) or `libivory_core.dll` (Windows) mid-session without rebooting Genera.

### ABI Invariants (`_Static_assert` Enforced)
- **ABI Version**: `IVORY_CORE_ABI_VERSION == 5U` (includes the VMEbus, Univision, `IVPV`, `IVFB`, and FrameThrower entry points in [ivory_core_api.h](../../emu/include/ivory_core_api.h)).
- **Frozen Page-Aligned & ASM-Shared State Sizes**:
  - `sizeof(IvoryCpu) == 4096U` (4 KiB)
  - `sizeof(IvoryMem) == 32768U` (32 KiB)
  - `sizeof(MerlinBoard) == 278528U` (272 KiB)
  - `sizeof(IvoryDecodedSlot) == 8U`
  - `sizeof(IvoryAsmLoopCtx) == 112U`
- **Stateless Core DSO**: Zero writable `.data` and zero `.bss` inside `libivory_core.so`, sole dynamic export `ivory_core_get_api` (`-fvisibility=hidden`), and non-executable stack (`GNU_STACK RW`, `.section .note.GNU-stack,"",@progbits` in `cpu_zen4_loop.S`).
- **Automatic Reload Coherence (`core_cookie` & `vme_bus_rebind_ops`)**: `IvoryDcache` stores `core_cookie = (uintptr_t)&ivory_dcache_flush` (a function pointer inside the active DSO). On the first execution after a `dlopen`/`LoadLibraryA` hot reload, the address mismatch automatically flushes `IvoryDcache` and re-selects `accel_tier`; `vme_bus_rebind_ops()` simultaneously rebinds all attached VMEbus card `VmeDeviceOps` pointers to the newly loaded core.

### Sparse Multi-Bank RAM Expansion (Up to 776 MW)
`IvoryMem` supports authentic XL1200/Merlin-II memory expansion across four banks (`IvoryMemBanks` in [ivory_emu.h](../../emu/include/ivory_emu.h), `--ram-mw 1..776`):
- **Bank 0 (Main Motherboard RAM)**: `0x00000000`, up to `8 MW` (4× 2 MW IFEP probes).
- **Banks 1–3 (`Mem0`–`Mem2` Expansion Boards)**: `0x10000000`, `0x20000000`, and `0x30000000`, up to `256 MW` per slot (`8 + 3 × 256 = 776 MW` maximum), backed by demand-paged OS virtual memory (`emu_sparse_alloc` via `mmap` / `VirtualAlloc`) so unreferenced expansion pages consume zero host RSS.
- **ECO Presence Reporting**: `MERLIN_VME_TIMEOUT_PMA` (`0x0A000008`, default `MERLIN_ECO_DEFAULT = 0xFFF5FFF1`) advertises populated expansion boards (`0x1` present vs `0xF` absent in `Mem0..2` nibbles `<7:4>`, `<11:8>`, `<15:12>`), and sparse `.snap` v2 archives persist touched expansion pages in `EBNK` chunks.

---

## 3. Fast-Path Execution Primitives

### 3.1 Decoded Instruction Page Cache (`IvoryDcache`, `cpu_decode.c`)
Instead of decoding 40-bit instruction words (CDR sequence codes, Even/Odd halfword extraction, fullword classification, opcode validation) on every instruction:
- **Geometry**: **256 decoded pages** (~1.06 MiB total, fitting in L2/L3 cache) organized as **128 sets × 2 ways** with 2-way LRU replacement.
- **Full 4 GW Scaling in 1 KiB**: Rather than an 8 MW-only bitmap, `IvoryDcache` maintains a **fixed 1 KiB L1d-resident tag directory** (`uint64_t ppn_pair[128]`), folding all 24 PPN bits (`(ppn ^ (ppn >> 7) ^ (ppn >> 14) ^ (ppn >> 21)) & 127`). Both physical RAM PPNs (`0..2^24-1`) and Boot PROM pages (`IVORY_DCACHE_PROM_SENTINEL | page`) share the same O(1) lookup with zero resizing up to 4 GigaWords.
- **516-Slot Strided Page Mirror**: Each 256-word page decodes into 512 halfword slots (`slot = ((vma & 0xFF) << 1) | is_odd`) bracketed by **`HANDLER_PAGE_EXIT` sentinels** at slot `-1` (`raw_slots[0]`) and slots `512..514` (`raw_slots[513..515]`). Every 8-byte `IvoryDecodedSlot` holds `{ uint16_t handler_id, int8_t stride, uint8_t aux, uint32_t imm }` — using reload-safe integer IDs (`0..511`) rather than raw code pointers.
- **O(1) Write Coherence**: Every RAM write invokes `ivory_mem_note_ram_write_pma()` -> `ivory_dcache_invalidate_ppn()` in a single cache-line check of `ppn_pair[set]`, keeping self-modifying code, world loads, and Lisp compiler output bit-exact.

### 3.2 64-Entry L0 I-Cache, Table-13 LUTs & Event-Horizon Timer Batching
- **64-Entry L0 Decoded-Page Cache**: Direct-mapped by `vpn & 63`, caching `(vpn, map_epoch, decoded_page *)` so inter-page branches, calls, and returns stay inside the hot loop without re-entering `mem.c`. Any Map Cache mutation bumps `mem->map_epoch` for instant O(1) invalidation.
- **Table-13 LUTs & `ivory_fast_data_read`**: Compile-time lookup tables in `mem.c` classify forwarding/trap behavior by `(cycle, dtp)` in one load; `ivory_fast_data_read()` inlines non-forwarding, non-oldspace Zone 31 RAM reads directly.
- **Capped 256-µs Event-Horizon Timer Batching**: Rather than calling `merlin_tick()` every 4 instructions, `ivory_cpu_run()` queries `merlin_us_until_next_timer_irq()` and computes a capped batch budget (at most 256 µs = 1,024 instructions in deterministic mode), ticking timers cleanly before the next scheduled interrupt or on any clock/I/O-register access (`%REGISTER-MICROSECOND-CLOCK`, `COPROCESSOR-READ #o1002`). Interrupt delivery remains **100% instruction-exact**.

---

## 4. Three-Tier Runtime Acceleration (`ISA_MODE` & `IVORY_ACCEL`)

### Build-Time (`ISA_MODE`) and Runtime (`IVORY_ACCEL`) Controls
| Knob | Values | Behavior |
| :--- | :--- | :--- |
| `make -C emu ISA_MODE=...` | **`runtime`** (default), `portable`, `native` | `runtime` compiles baseline portable C11 plus isolated Zen 4 AVX-512 C & ASM units selected dynamically via `CPUID`/`XGETBV`; `portable` builds pure C11 only (any 64-bit LE arch); `native` adds `-march=native` |
| `IVORY_ACCEL=...` (env var) | **`auto`** (default), `portable`, `avx512_c`, `avx512` | Overrides runtime tier selection at startup (useful for lockstep A/B verification and benchmarking) |

### Tier Breakdown
1. **Tier 0 — `IVORY_ACCEL_PORTABLE64` (`cpu.c`, `cpu_decode.c`)**:
   - Pure C11/GNU C direct-threaded loop (`cpu_run_threaded()`, `goto *k_dispatch[slot->handler_id]`) with `IVORY_NOINLINE` cold helpers to preserve register allocation across hot handlers.
   - Runs on every 64-bit little-endian CPU & OS (`x86_64`, `aarch64`, `riscv64`, Linux, Windows, macOS/BSD).
2. **Tier 1 — `IVORY_ACCEL_AVX512_C` (`cpu_zen4_avx512.c`)**:
   - Compiled in an isolated `-march=znver4 -fno-lto` translation unit (preventing AVX-512 codegen from leaking into baseline startup code).
   - `ivory_host_select_tier()` checks `CPUID` + `XGETBV` (`OSXSAVE`, ZMM state `0xE6`, `AVX512F/DQ/BW/VL/VBMI/VBMI2/BITALG`, `BMI1/2`) strictly inside baseline code.
   - Provides 4-ZMM VBMI 256-word page decoding (`ivory_decode_page_avx512()`), 4-instruction `vpshufbitqmb` PHT hashing (`ivory_pht_hash_avx512()`), and 64-byte single-ZMM 4-way PHT bucket probing (`ivory_pht_probe_bucket_avx512()`).
3. **Tier 2 — `IVORY_ACCEL_AVX512_ASM` (`cpu_zen4_loop.S` + `asm_abi.h` + `ivory_asm_offsets.h`)**:
   - OS-independent x86-64 GAS assembly targeting **both Linux System V AMD64 (`.cfi_*`) and Microsoft Windows x64 (`_WIN64` `.seh_*` `.xdata`/`.pdata`)** from a single source file.
   - Uses universal callee-saved GPRs (`%rbx`, `%rbp`, `%r12..%r15`) and zero `XMM` registers (no Win64 XMM6–XMM15 save/restore overhead).
   - Uses a relocation-free 2 KiB 32-bit PC-relative jump table (`512 × int32_t`, PIC-safe inside `libivory_core.so`/`.dll`).
   - Maintains an in-loop 64-entry L0 decoded-page switcher with O(1) generation-counter (`l0_gen`) invalidation so cross-page branches, calls, and returns stay in assembly.
   - Inlines ~45 hottest opcodes (stack movement, branches, loops, `CAR`/`CDR`, Zone-31 `EVCP`, `ADD`/`SUB`/`LOG*`, `TYPE-MEMBER`, `EQ`/`EQL`/`EQUAL-NUMBER`/`LESSP`/`GREATERP`, `LDB`, `PUSH/POP/MOVEM`, the full Call/Entry/Return quartet, and exact pre-instruction `OP_COPROCESSOR_READ` `#o1002` clock reads), falling back to a single C slow-path trampoline for complex/trapping ops.

---

## 5. Verified Benchmarks & Bit-Exact Lockstep

Measured on AMD Ryzen 9 7940HS (Zen 4) booting genuine 128 KiB `fep330/rom.dump` deterministically for **45,000,000 instructions** (reaching `FEP>` prompt):

| Tier (`IVORY_ACCEL`) | Throughput (45M `fep330` Boot) | Relative Speedup | Lockstep vs `portable` |
| :--- | :---: | :---: | :---: |
| `portable` (Tier 0, GNU C threaded) | ~64.9 – 73.5 MIPS | 1.00× | Baseline |
| `avx512_c` (Tier 1, C threaded + AVX-512 decode/PHT) | ~62.2 – 70.5 MIPS | ~0.96× *(decode-cold workload)* | **100% bit-exact** |
| **`avx512` (Tier 2, Zen 4 ASM + AVX-512 decode/PHT)** | **149.7 – 151.4 MIPS** | **2.31×** | **100% bit-exact** |

- **Lockstep Verification**:
  - `emu/tests/test_cpu_core.c`: Verifies scalar vs. AVX-512 page decode, PHT hash, PHT bucket probe, and exact Tier 0 vs. Tier 1 vs. Tier 2 execution parity.
  - `emu/tests/test_diff_lockstep.c` + `prom/diag/` (`emu/tests/fixtures/diag-prom.dump`): Runs a 6-suite clean-room Ivory Rev 4/4A diagnostic PROM in parallel across all available host engine tiers (`step-oracle`, `portable64-c`, `avx512-c`, and `avx512-asm` + mid-run `libivory_core` hot-reload) with automatic COW-checkpoint rewind divergence bisection and 40-bit disassembly. Also accepts `--rom <path> [--rom-hi <path>] --steps <N>` to lockstep arbitrary PROM images (`custom-rom.dump`, `fep330/rom.dump`) on Linux, macOS, and Windows/Wine without requiring SBCL at test time.
  - `emu/tests/test_snapshot_reload.c`: Verifies 10M-step + 45M-step bit-exact register/memory/cycle parity across all tiers **including mid-run `dlopen` hot-reload of `libivory_core.so`** (passing natively on Linux and via MinGW-w64 cross-compile under Wine 11).

---

## 6. Build, Override & Test Commands

```bash
# Default build (ISA_MODE=runtime: portable baseline + dynamic Zen 4 AVX-512)
nix develop --command make -C emu -j all

# Pure portable C11 build (zero x86 intrinsics/assembly)
nix develop --command make -C emu -j ISA_MODE=portable all

# Run unit tests (exit 77 = SKIP for ROM-dependent checks when ROMs are absent)
nix develop --command make -C emu test

# Force a specific execution tier at runtime
IVORY_ACCEL=portable ./emu/build/ivory-xl1200 --headless --rom 115988-e.bin --rom-hi 115989-e.bin
IVORY_ACCEL=avx512   ./emu/build/ivory-xl1200 --headless --rom 115988-e.bin --rom-hi 115989-e.bin
```
