# Memory Expansion Plan: Sparse RAM Backing & Merlin-II Expansion Memory Boards (`> 8 MW` via Boards `#0`–`#2`)

> **Status: `[DONE]` — Implemented and Verified (Zero ABI Bump; Current Core ABI v5)** — Sparse demand-zero RAM backing (`mmap`/`VirtualAlloc`), authentic `8 MW` Bank 0 ceiling, Merlin-II Expansion Memory Boards `#0`–`#2` (`0x10/0x20/0x30_000000`, up to `776 MW`), automatic RO ECO synthesis, expansion-bank `IvoryDcache` 24-bit PPN coherence, O(touched) multi-bank COW checkpoints, sparse `.snap` v2 (`EBNK`) with v1 compatibility, and `Machine Setup` UI presets are implemented and verified across Linux, Windows MinGW-w64/Wine, and genuine `fep330/rom.dump` E2E boots. See [`docs/ROADMAP.md`](../ROADMAP.md) for overall sequencing, [`docs/emulator/core-and-acceleration.md`](../emulator/core-and-acceleration.md) for the 4-GW-ready `IvoryDcache`, and [`docs/hardware-reference/03-virtual-memory-paging-and-gc.md`](../hardware-reference/03-virtual-memory-paging-and-gc.md) for PHT/Zone 31 rules.

**Target Emulator:** C11 XL1200 Emulator (`emu/`)  
**Reference Sources (local-only developer assets):** `genera-original/sys.sct/i-sys/{configuration.lisp,io-register-definitions.lisp,sysdef.lisp,sysdf1.lisp}`, [`emu/src/cpu/mem.c`](../../emu/src/cpu/mem.c), [`emu/src/merlin/merlin.c`](../../emu/src/merlin/merlin.c), [`emu/src/shell/snapshot.c`](../../emu/src/shell/snapshot.c)

---

## 1. Executive Summary & Authentic Hardware Model

The default XL1200 configuration boots with **8 MW** (`0x00000000..0x007FFFFF`, 64 MiB of host `IvoryWord`s). Prior to this implementation, while `Machine Setup` exposed `8 / 16 / 32 / 64 MW` presets and `IvoryDcache` ([`emu/src/cpu/cpu_decode.c`](../../emu/src/cpu/cpu_decode.c)) already used an O(1) 1 KiB 24-bit PPN tag directory capable of scaling up to **4 GigaWords**, three concrete gaps limited large-memory operation in [`emu/src/cpu/mem.c`](../../emu/src/cpu/mem.c) and [`emu/src/merlin/merlin.c`](../../emu/src/merlin/merlin.c) (all three are now resolved):

1. **Eager Allocation (`calloc`)**: `ivory_mem_init()` eagerly zeroes and commits all `ram_words * 8` bytes upfront (64 MW immediately consumes 512 MiB RSS; 256 MW consumes 2 GiB even when mostly untouched).
2. **Genuine IFEP Bank 0 Ceiling (`8 MW`) & Zone-31 Boundary**: Authentic XL1200 IFEP probes mainboard DRAM (Bank 0) in **4 × 2 MW increments** (`0 MW`, `2 MW`, `4 MW`, `6 MW`) and stops at **`8 MW` (`0x00000000..0x007FFFFF`)**. Placing contiguous RAM above `0x007FFFFF` is invisible to genuine IFEP's mainboard prober, and Zone 31 maps `VMA 0xF8000000..0xFFFFFFFF` → `PMA 0x00000000..0x07FFFFFF` (where `PMA 0x07FE0000..0x07FEFFFF` is the read-only Wired Boot Comm Area & Stage-1 Boot ROM and `0x08000000` is the Intel 82C54 PIT). Contiguous Bank 0 RAM **must** stop at **`0x007FFFFF` (`8 MW`)** so `0x00800000..0x07FDFFFF` bus-faults cleanly during probes and never collides with Boot ROM or PIT MMIO.
3. **Missing Merlin-II Expansion Memory Boards (`0x10000000`, `0x20000000`, `0x30000000`)**: Per `genera-original/sys.sct/i-sys/configuration.lisp:195-232` (`find-merlin-boards`), RAM above **8 MW** MUST route into Merlin-II's **three dedicated expansion memory boards**, gated by the read-only ECO register (`PMA 0x0A000008`, `MERLIN_VME_TIMEOUT_PMA`) nibbles `<15:4>` and probed by IFEP in **4 MW steps**:

| Board | Physical Address Aperture | Probe / Max Capacity | ECO Register Nibble (`0x0A000008`, RO) |
| :--- | :--- | :---: | :--- |
| **Merlin Main Board** | `0x00000000 .. 0x007FFFFF` | **`8 MW`** (4 × 2 MW IFEP probes: `0, 2, 4, 6 MW`) | `<3:0>` `%%merlin-eco-register-main` (`0x1`, owns mainboard DRAM) |
| **Merlin Memory Board #0** | `0x10000000 .. 0x1FFFFFFF` | 4 MW steps (up to **`256 MW`** aperture) | `<7:4>` `%%merlin-eco-register-memory-0` (`0x1` present, `0xF` absent) |
| **Merlin Memory Board #1** | `0x20000000 .. 0x2FFFFFFF` | 4 MW steps (up to **`256 MW`** aperture) | `<11:8>` `%%merlin-eco-register-memory-1` (`0x1` present, `0xF` absent) |
| **Merlin Memory Board #2** | `0x30000000 .. 0x3FFFFFFF` | 4 MW steps (up to **`256 MW`** aperture) | `<15:12>` `%%merlin-eco-register-memory-2` (`0x1` present, `0xF` absent) |
| **Combined Merlin-II Max** | 4 disjoint banks below `IO_BOARD0` (`0x40000000`) | **`20 MW`** (4 MW boards) / **`776 MW`** (full 256 MW slots) | `0xFFF5FFF1` (<= 8 MW main-only) → **`0xFFF51111`** (all 3 boards, e.g. 16 MW = 4+4+4+4 MW or 20 MW = 8+4+4+4 MW) |

---

## 2. Core ABI & Hot-Reload Invariants

- **Frozen Struct Sizes Preserved**: `sizeof(IvoryCpu) == 4096U`, `sizeof(IvoryMem) == 32768U`, `sizeof(MerlinBoard) == 278528U`.
- **`IvoryMem` Slot Carving**: Carved **1 `uint64_t` slot** from `IvoryMem::_reserved` (leaving `_reserved[936]` = `7,488 B`) for `struct IvoryMemBanks *banks;` (heap-allocated 4-bank descriptor owned by `ivory_mem_init` / `ivory_mem_destroy`).
- **64-Bit Host Offset Safety**: Every host pointer offset `bank->base + (size_t)offset_words` MUST cast indices to `size_t` so banks `>= 512 MW` (`>= 4 GiB` byte offset) never truncate under LP64 (Linux) or LLP64 (Windows x64).
- **Zero Static Globals**: All bank state lives inside `IvoryMemBanks` (heap-owned per `IvoryMem`), keeping `emu/build/obj/core/*.o` at `0` writable `.data`/`.bss`.

```mermaid
flowchart TD
    PMA["32-bit Ivory PMA<br/>(from Zone 31, PHT, or DTP-PHYSICAL-ADDRESS)"]
    B0["Bank 0: Main Board<br/>0x0000_0000 .. min(main_words, 0x0080_0000)<br/>Up to 8 MW (4 x 2 MW); Fast Path: mem->ram[pma]"]
    EXP["Banks 1..3: Expansion Boards 0..2<br/>slot = (pma >> 28) - 1 (0x1000..0x3FFF, 4 MW steps)<br/>Sparse mmap / VirtualAlloc"]
    MMIO["Unmapped Gap (0x0080_0000..0x07FD_FFFF) / Boot ROM / PIT / NVRAM / IO0 / VME"]

    PMA -->|"pma &lt; mem->ram_words"| B0
    PMA -->|"0x1000_0000 &lt;= pma &lt; 0x4000_0000"| EXP
    PMA -->|"Otherwise"| MMIO
```

---

## 3. Phase-by-Phase Technical Design

### Phase 1: Sparse Host Reservation & 8 MW Mainboard Ceiling (`emu/include/emu_os.h`, `emu/src/cpu/mem.c`)
1. **Portable Sparse Zero-Memory Allocator (`emu_os.h`)**:
   - POSIX: `emu_sparse_alloc(size_t bytes)` → `mmap(NULL, bytes, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_NORESERVE, -1, 0)`; `emu_sparse_zero()` → `madvise(MADV_DONTNEED)` on reset so cold `power-reset` immediately returns untouched pages to the OS.
   - Windows (`_WIN32`): `VirtualAlloc(NULL, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)` (commits anonymous zero pages lazily on first fault without consuming physical RAM until touched) and `VirtualAlloc(..., MEM_RESET, ...)` / re-reserve on cold reset.
2. **Authentic 8 MW Bank 0 Cap**:
   - Clamp Bank 0 (`mem->ram_words`) strictly to `IVORY_MERLIN_MAX_MAIN_RAM_WORDS = 0x00800000U` (`8 MW`, matching genuine IFEP's 4 × 2 MW probe ceiling at `0, 2, 4, 6 MW`).
   - Any requested `--ram-mw` above `8 MW` keeps Bank 0 at `<= 8 MW` (leaving `0x00800000..0x07FDFFFF` cleanly unmapped for bus-error probing, and `0x07FE0000..0x07FEFFFF` Boot Comm/ROM + `0x08000000` PIT untouched) and routes the remaining RAM in **4 MW steps** into Expansion Boards #0–#2 (`0x10000000`, `0x20000000`, `0x30000000`).
   - Keep `mem->ram[pma]` as the zero-overhead Bank 0 fast path (`pma < mem->ram_words`) so Tier 0 / Tier 2 (`cpu_zen4_loop.S`) 4–8 MW hot-loop performance has **0% regression**.

### Phase 2: Merlin-II Expansion Memory Boards 0–2 (`0x10000000..0x3FFFFFFF`)
1. **`IvoryMemBanks` Descriptor**:
   ```c
   typedef struct IvoryMemBank {
       uint32_t   base_pma;        /* 0x00000000, 0x10000000, 0x20000000, 0x30000000 */
       uint32_t   word_count;      /* 0 if unpopulated; <= 0x00800000 (b0) or 0x10000000 */
       IvoryWord *words;           /* Sparse host backing */
       uint64_t  *dirty_bitmap;    /* 1 bit per 256-word page (for COW & .snap) */
       uint32_t   dirty_bm_words;
   } IvoryMemBank;

   typedef struct IvoryMemBanks {
       IvoryMemBank bank[4];       /* 0=Main (<=8 MW), 1=Mem0, 2=Mem1, 3=Mem2 */
       uint64_t     total_words;
   } IvoryMemBanks;
   ```
2. **Routing in `mem.c` (`ivory_mem_raw_read_pma`, `ivory_mem_raw_write_pma`, `ivory_mem_peek_pma`, `ivory_mem_resolve_pma_page`)**:
   - Bank 0 (`pma < mem->ram_words`): existing fast path unchanged (`<= 8 MW`).
   - Expansion banks (`pma >= 0x10000000U && pma < 0x40000000U`): `uint32_t idx = pma >> 28;` (`1..3`), `uint32_t off = pma & 0x0FFFFFFFU;`, bounds-check `off < bank[idx].word_count` (sized in 4 MW multiples). Unpopulated slots or offsets beyond a board's size return `IVORY_ERR_BUS_FAULT` so IFEP's 4 MW physical memory prober sizes each board accurately and writes the exact `(start-ppn, n-pages)` pairs into `sys:main-memory-map`.
   - `ivory_mem_note_ram_write_pma()` marks both `bank[idx].dirty_bitmap` and invalidates `IvoryDcache` via the full 24-bit `ppn = pma >> 8` (already supported by `ivory_dcache_set_idx()`).
   - Map-Cache (`mc->host_page`) caches direct pointers to `bank[idx].words + page_off`, so once translated via PHT, **Zone 0–30 accesses to expansion RAM run at full native speed**.
3. **Automatic Read-Only ECO Nibble Synthesis (`emu/src/merlin/merlin.c`)**:
   - Populate read-only `MERLIN_VME_TIMEOUT_PMA` (`0x0A000008`) ECO nibbles `<7:4>` (`mem0`), `<11:8>` (`mem1`), and `<15:12>` (`mem2`) automatically from the populated expansion banks (`0x1` when populated, `0xF` when absent) unless overridden by `:eco`:
     - Mainboard-only (`4` or `8 MW`): `0xFFF5FFF1` (`mem0..2 = 0xF`, zero phantom expansion boards).
     - `12 MW` (`8 MW` main + `4 MW` Mem0): `0xFFF5FF11`.
     - `16 MW` (`4 MW` main + `3 × 4 MW` Mem0..2, or `8 MW` main + `2 × 4 MW` Mem0..1): `0xFFF51111` (all 3 boards) or `0xFFF5F111` (2 boards).
     - `20 MW` (`8 MW` main + `3 × 4 MW` Mem0..2) and higher 3-board splits (`32 / 64 / 256 / 776 MW`): `0xFFF51111`.
   - Genera's `(si:find-merlin-boards)` (`configuration.lisp:195-232`) then reports each `Merlin Memory Board #0..#2` and its exact probed size with no phantom `0.0MW` boards.

### Phase 3: Multi-Region `.snap` Persistence, COW Checkpoints & UI Presets
- **Sparse `.snap` v2 (`emu/src/shell/snapshot.c`)**:
  - Maintain backward compatibility loading `.snap` v1 (`ram_words` Bank 0 only).
  - Write Bank 1–3 sparse non-zero `256`-word pages in tagged sections (only non-zero touched pages are serialized, so a 256 MW machine with 20 MW active still produces a compact `.snap`).
- **COW Checkpoints (`IvoryCheckpointStore`)**:
  - Track dirty-page bitmaps per populated bank (`bank_id << 24 | page_idx` hash key) using the existing `__builtin_ctzll` clean-page skip loop.
- **CLI, Config & `Machine Setup` UI**:
  - Allow `--ram-mw` / `:ram-mw` in 4 MW increments above 8 MW up to `776` MW (`8 MW` Main + `3 × 256 MW` Expansion; presets `4`, `8`, `12`, `16`, `20`, `32`, `64`, `128`, `256`, `512` MW in `Machine Setup` → `Firmware & Memory`), displaying the automatic bank split (e.g. `16 MW = 4 MW Main + 4/4/4 MW Mem0..2 [ECO 0xFFF51111]`, `64 MW = 8 MW Main + 20/20/16 MW Mem0..2`).

---

## 4. Verification & Acceptance Criteria

| Phase | Automated Tests | End-to-End Verification |
| :--- | :--- | :--- |
| **Phase 1: Sparse Backing & 8 MW Cap** | `emu/tests/test_mem.c`: verify Bank 0 caps at `0x00800000` (`8 MW`), leaving `0x00800000..0x07FDFFFF` bus-faulting and Boot ROM (`0x07FE0000`) & PIT (`0x08000000`) fault-free; verify sparse allocation does not spike RSS. | Boot genuine `fep330/rom.dump` with `--ram-mw 8`; verify `Show Configuration` reports 8 MW mainboard with zero phantom memory boards and clean `power-reset`. |
| **Phase 2: Expansion Boards 0–2** | `test_mem.c`: verify read/write/PHT translation/Map-Cache/watchpoints/`IvoryDcache` invalidation across `0x10000000`, `0x20000000`, `0x30000000` in 4 MW steps, and `IVORY_ERR_BUS_FAULT` on unpopulated slots; `test_merlin.c`: verify read-only ECO nibbles `<15:4>` (`0xFFF5FFF1` vs `0xFFF51111`). | Boot genuine Genera 8.3 with `--ram-mw 16` and `--ram-mw 64`; evaluate `(si:find-merlin-boards)` and `(room)` to confirm Genera discovers `Merlin Memory Board #0..#2` and reports the full expanded physical memory pool. |
| **Phase 3: `.snap`, COW & UI** | `test_snapshot_reload.c`: verify sparse `.snap` save/load + COW checkpoint rewind with data in both Bank 0 and Bank 1 (`0x10000000+`), plus `.snap` v1 backward-compatibility check. | Linux (`make -C emu all test`) + Windows MinGW-w64/Wine (`test-win`) pass 100%; `sizeof(IvoryMem) == 32768U` and `readelf -WS` `0` `.data`/`.bss` verified. |

---

## 5. File Impact Summary

| File | Action | Purpose |
| :--- | :---: | :--- |
| `emu/include/emu_os.h` | Done | Portable `emu_sparse_alloc` / `emu_sparse_free` / `emu_sparse_zero` (POSIX `mmap` + Win32 `VirtualAlloc`) |
| `emu/include/ivory_emu.h`, `emu/include/ivory_hw.h` | Done | `IvoryMemBanks *banks` in `IvoryMem` (`_reserved[936]` remaining), `IVORY_MERLIN_MAX_MAIN_RAM_WORDS` (`0x00800000U`) |
| `emu/src/cpu/mem.c`, `emu/src/merlin/merlin.c` | Done | Multi-bank PMA routing (`0x10000000..0x3FFFFFFF`, 4 MW steps), PHT/dcache coherence, read-only ECO nibble synthesis |
| `emu/src/shell/snapshot.c`, `emu/src/shell/bug_report.c` | Done | Multi-bank COW dirty bitmaps, sparse `.snap` v2 sections, bank summary in `report.txt` |
| `emu/src/shell/main.c`, `emu/src/ui/ui_workbench.c` | Done | `--ram-mw` up to `776`, `Machine Setup` RAM presets & bank split readout |
| `emu/tests/test_mem.c`, `test_merlin.c`, `test_snapshot_reload.c` | Done | Multi-bank memory, ECO probe, and multi-region `.snap`/COW tests |
