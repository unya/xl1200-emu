# Merlin-II VMEbus & VIC068 Bridge Plan (`vme_bus.c`)

> **Status: `[DONE]` — Implemented and verified (Core ABI v5, `emu/src/vme/vme_bus.c`, `emu/tests/test_vme_bus.c`)** — Shared hardware-bus foundation for [`docs/genera-pv.md`](../genera-pv.md) (starting with the standalone `IVPV` Idle Yield Device) and [`docs/plans/color-graphics-plan.md`](color-graphics-plan.md) (Univision UDC-3400 & Symbolics FrameThrower). See [`docs/ROADMAP.md`](../ROADMAP.md) for overall sequencing.

**Target Emulator:** C11 XL1200 Emulator (`emu/`)  
**Reference Sources (local-only developer assets):** `genera-original/sys.sct/i-sys/{vme-defs.lisp,vme-bus.lisp,interrupts.lisp,io-register-definitions.lisp}`, [`docs/hardware-reference/04-merlin-ii-core-and-vmebus.md`](../hardware-reference/04-merlin-ii-core-and-vmebus.md)

---

## 1. Executive Summary & Goals

Prior to this implementation, [`emu/src/merlin/merlin.c`](../../emu/src/merlin/merlin.c) backed VIC068 and VMEbus control registers (`0x88000000..0x880002FF`) with a passive `uint32_t vic068[0x100]` array and routed no VMEbus transactions. Every expansion card on the XL1200 — whether authentic hardware (Univision UDC-3400, Symbolics FrameThrower) or paravirtual (`IVPV` idle/mouse/RPC, optional separate `IVFB` linear color card) — relies on the **exact same** Merlin-II VMEbus master/interrupt plumbing.

Extracting the VMEbus bridge into its own module (`emu/src/vme/vme_bus.c`) and plan delivers:
1. **One canonical `VmeDeviceOps` device registry** supporting up to `VME_MAX_DEVICES = 8` plugged cards simultaneously with non-overlapping A32/A24 byte-address apertures.
2. **Both Merlin-II VMEbus access paths**:
   - **Polled VMEbus & VIC068** (`0x88000000..0x880002FF`, plus shuffled polled-data aliases `0x98/0xA8/0xB8_000080`): used by `sys:bus-read` / `sys:bus-write`, `tv:vme-read-32`, board probing (`find-univision-controllers`, `ft::probe-system-slots`, `pv-probe-board-p`), and VME Interrupt Acknowledge (`IACK`, `IA = 0`). Note that `0x80000000..0x8003FFFF` is the **Merlin-II VME Slave Buffer** (raises BERR when unpopulated), while `0x8FF80000` is **Merlin-I (XL400) only** and does not exist on Merlin-II.
   - **Direct VMEbus Master Window** (`PMA 0xC0000000..0xFFFFFFFF`): used by `sys:make-bus-address` / `sys:make-bus-array` for low-latency MMIO and bulk framebuffer transfers with all 4 Merlin-II shuffle modes (`:none`, `:byte`, `:nibble`, `:bit`).
3. **Authentic VIC068 VME-BERR & IRQ1–7 routing**: Unpopulated slot probes latch `vic-bus-error-status.VME-BERR` (`0x20` at `0x8800022E`, tested against `#x6F`) instead of returning silent zeros, and VME IRQ lines (masked via active-low bit 7 in VIC068 ICRs `0x88000201..0x88000207`) route cleanly to Merlin-II `vme_hp` (`<3>`) / `vme_lp` (`<2>`) with authentic IACK vector readback.
4. **Unified `IVORY_CORE_ABI_VERSION = 5U`** and strict preservation of all frozen hot-reload struct sizes.

```mermaid
flowchart LR
    subgraph Core["libivory_core.so / .dll (Pure ISO C11)"]
        MEM["mem.c<br/>PMA 0xC0000000..0xFFFFFFFF<br/>(Direct VME Window)"]
        MERLIN["merlin.c<br/>PMA 0x80000000 (Slave BERR)<br/>0x88000000..0x880002FF &amp; 0x98/A8/B8_000080"]
        VME["vme_bus.c<br/>VmeBus Registry (up to 8 cards)<br/>Shuffle Engine, BERR, IRQ1..7, IACK"]
        C_PV["vme_ivpv.c<br/>IVPV (0xFE00_0000)"]
        C_UNI["vme_univision.c<br/>UDC-3400 (0x9000_0000)"]
        C_FT["vme_framethrower.c<br/>FrameThrower (0x2000_0000 / 0x0000_0000)"]
        C_FB["vme_ivfb.c<br/>Linear Color (0xF800_0000)"]
    end

    MEM -->|"Direct A32/A24 + Shuffle"| VME
    MERLIN -->|"Polled R/W + IACK + VIC068"| VME
    VME -->|"vme_hp / vme_lp IRQ"| MERLIN
    VME --> C_PV
    VME --> C_UNI
    VME --> C_FT
    VME --> C_FB
```

---

## 2. Core ABI v5 & Hot-Reload Invariants

All changes must preserve [`emu/AGENTS.md`](../../emu/AGENTS.md) and [`.agents/rules/ivory-cpu-isa.md`](../../.agents/rules/ivory-cpu-isa.md):
- **Frozen struct sizes**:
  - `sizeof(IvoryCpu) == 4096U`
  - `sizeof(IvoryMem) == 32768U`
  - `sizeof(MerlinBoard) == 278528U`
- **`MerlinBoard` slot carving** ([`emu/include/ivory_emu.h`](../../emu/include/ivory_emu.h)):
  - Carved **2 `uint64_t` slots** from `MerlinBoard::_reserved` (with `io0_polled_latch` using 1 slot and `Xl1200AudioCallback` using 4 slots, leaving **`_reserved[1047]`** = `8,376 B` in v0.9):
    1. `struct VmeBus *vme;` (opaque heap-allocated bus container owned by `merlin_init`/`merlin_destroy`; `NULL` when no VME cards are attached or in minimal unit tests).
    2. `uint32_t pv_idle_yield_us; uint32_t _vme_pad;` (inline hot-path flag checked at `L_outer_reload` in `cpu.c` with zero extra pointer dereference when `IVPV` idle yield is active).
- **Zero writable `.data`/`.bss`** in `emu/build/obj/core/*.o` (verified via `readelf -WS`).
- **Zero OS/SDL headers** inside `vme_bus.c` or any VME device file compiled into `CORE_SRCS`. Host callbacks (display scanout, RPC doorbell, host monotonic clock) are wired from `main.c` through `IvoryCoreApi` v5.
- **Hot-reload & snapshot safety**: Never store DSO-internal function pointers inside `MerlinBoard`; `VmeBus` rebuilds its `const VmeDeviceOps *` pointers on `vme_bus_rebind_ops()` after a `dlopen`/`LoadLibraryA` reload (keyed by integer `VmeCardKind` enum + `core_cookie`, identical to `IvoryDcache`).

---

## 3. Hardware & Register Specification

### 3.1 `VmeDeviceOps` & Device Registry (`emu/src/vme/vme_bus.c`)

```c
#define VME_MAX_DEVICES 8U

typedef enum VmeCardKind {
    VME_CARD_NONE         = 0,
    VME_CARD_IVPV         = 1, /* Paravirtual idle / mouse / RPC (docs/genera-pv.md) */
    VME_CARD_UNIVISION    = 2, /* Univision UDC-3400 (docs/plans/color-graphics-plan.md) */
    VME_CARD_FRAMETHROWER = 3, /* Symbolics FrameThrower (docs/plans/color-graphics-plan.md) */
    VME_CARD_IVFB         = 4  /* Optional separate linear color card (low priority) */
} VmeCardKind;

typedef struct VmeDisplayInfo {
    bool     active;
    uint32_t width;
    uint32_t height;
    uint32_t bpp;
    uint32_t dirty_seq;
    char     label[32];
} VmeDisplayInfo;

typedef struct VmeDeviceOps {
    VmeCardKind kind;
    const char *name;
    bool (*read)(void *ctx, uint32_t vme_addr, uint8_t size, uint8_t amod, uint32_t *out);
    bool (*write)(void *ctx, uint32_t vme_addr, uint8_t size, uint8_t amod, uint32_t val);
    void (*tick)(void *ctx, uint64_t delta_us);
    void (*reset)(void *ctx);
    void (*destroy)(void *ctx);
    /* Optional interrupt interface (VME IRQ levels 1..7) */
    uint8_t (*pending_irq_mask)(const void *ctx); /* bit (level-1) for IRQ1..7 */
    bool    (*ack_irq)(void *ctx, uint8_t level, uint8_t *out_vector);
    /* Optional display scanout for color cards */
    bool (*get_display_info)(const void *ctx, uint32_t head_idx, VmeDisplayInfo *out);
    bool (*render_rgba)(void *ctx, uint32_t head_idx, uint32_t *rgba_out, uint32_t max_pixels);
} VmeDeviceOps;
```

- Each registered slot stores `(VmeCardKind kind, uint32_t base_addr, uint32_t size_bytes, uint8_t addr_space_mask, void *ctx, const VmeDeviceOps *ops)`.
- `vme_bus_register()` rejects overlapping byte ranges with `IVORY_ERR_INVALID_ARG`.
- Unmapped reads/writes return `false` → `vme_bus` latches `VME_BERR` (`0x20`) in VIC068 `BESR`!
- **Planned Core ABI v6 Extensions ([`docs/designs/framethrower-lle-design.md`](../designs/framethrower-lle-design.md))**:
  - Optional `bool (*peek)(const void *ctx, uint32_t vme_addr, uint8_t size, uint8_t amod, uint32_t *out)` for side-effect-free `vme_bus_direct_peek()`, `debug_ctl`, and `bug_report.c` inspection — specifically motivated by Photon hardware where reading RAMDAC ports (when `MAIN-CONTROL.RAMDAC-READ-ENA=1`) auto-increments the internal RAMDAC address and reading `DEBUG-MEMORY` (`+0x008403A0`) advances its 9-read trace pointer.
  - Optional `void (*on_rebind)(void *ctx, uintptr_t core_cookie)` invoked by `vme_bus_rebind_ops()` after a `libivory_core` hot-reload so cards refresh `core_cookie` and rebuild derived non-serialized caches.

### 3.2 Polled VMEbus, Slave Window & VIC068 Registers (`vme-defs.lisp`, `vme-bus.lisp:521-577, 662-688`, `interrupts.lisp:546, 1321-1339`)

| Merlin-II PMA | Register | Behavior |
| :--- | :--- | :--- |
| `0x80000000..0x8003FFFF` | **Merlin-II VME Slave Buffer** | 256 KW slave RAM window (shuffle in `<29:28>`); raises **BERR** (`IVORY_ERR_BUS_FAULT`) when no slave buffer is present. *(Do not confuse with `0x8FF80000`, which is Merlin-I / XL400 only and absent on Merlin-II.)* |
| `0x88000000` | `merlin-ii-vme-slave-buffer-trigger-register` | `<11:0>` slave trigger register (cleared by writing `-1` in `interrupts.lisp:546`). Must NOT alias onto VIC068 `0x88000200`. |
| `0x88000040` | `merlin-ii-vme-direct-am-register` | `<1:0>` = Direct window A32 `<31:30>`, `<3:2>` = `ASIZ`, `<5:4>` = `FC` |
| `0x88/0x98/0xA8/0xB8_000080` | `merlin-ii-vme-polled-data-register` | Matched by **`(pma & 0xCFFFF000) == 0x88000000`** with offset `0x80` (`vme-bus.lisp:544-549, 678-681`): `<29:28>` selects shuffle (`0`=none, `1`=byte-swap, `2`=nibble-swap, `3`=bit-reverse). Latches 32-bit VME data. |
| `0x880000C0` | `merlin-ii-vme-polled-write-request-register` | Initiates VME write to byte address `val` using latched data, `SIZ`, and VIC `AMOD` (`0x8800022D`) |
| `0x88000100` | `merlin-ii-vme-polled-read-request-register` | If `IA = 1`: initiates VME read at byte address `val` and latches result into `polled_data`. If `IA = 0`: executes **Merlin-II VME IACK cycle** — Genera writes constant **`val == 8`** (`interrupts.lisp:1327`) and VIC068 acknowledges the **highest-priority pending enabled VME IRQ** (or local slave trigger `#x5F`), latching its 8-bit vector into `polled_data<7:0>` |
| `0x88000140` | `merlin-ii-vme-polled-am-register` | `<15:14>` = `SIZ` (`0`=4B, `1`=1B, `2`=2B, `3`=3B), `<13>` = `IA` (`1`=data, `0`=IACK), `<12>` = `MWB` |
| `0x88000201..0x88000207` | `vic-vme-icr` (`IRQ1..IRQ7`) | VIC068 VMEbus Interrupt Control Registers (`0x88000200 + (vic_byte >> 2)` per `vme-defs.lisp:489-515`): `<2:0>` = local IPL, **bit `<7>` = active-low enable (`0` = enabled, `1` = masked)** |
| `0x8800022D` (VIC `#xB7`) | `vic-amod-source` (`AMOD`) | 6-bit VME Address Modifier (`0x09` = A32 non-privileged data, `0x0D` = A32 supervisory, `0x39` = A24) |
| `0x8800022E` (VIC `#xBB`) | `vic-bus-error-status` (`BESR`) | Genera tests **`#x6F`** (`vme-bus.lisp:553`: bits `<6,5,3,2,1,0>`, where bit `<5>` `0x20` = `VME_BERR`, bit `<4>` `0x10` = `VME-timeout`); cleared when guest writes `0` (or `logand #x10 error-status`) |

- **Big-Endian VME Sub-Word Lane Placement (`vme-bus.lisp:561-575, 684`)**: Polled transfers of `size` ∈ `{1, 2, 3}` bytes at byte lane `offset = vme_addr & 3` place data in **big-endian VME byte lanes where lane 0 = `D31:24`**, lane 1 = `D23:16`, lane 2 = `D15:8`, and lane 3 = `D7:0`. On polled writes, Genera pre-shifts the value left by `8 * (4 - size - offset)` into the target VME lanes before writing `polled_data`; on polled reads, `vme_bus.c` must deposit the returned bytes into those exact VME lanes (before applying the shuffle selected by `polled_data` PMA `<29:28>`) so Genera's post-read shift recovers the right byte/halfword.

> [!IMPORTANT]
> **Critical Probing & Vector Contracts**:
> - `find-univision-controllers`, `ft::probe-system-slots`, and `pv-probe-board-p` probe VME slots inside `condition-case`. Unpopulated addresses **must** latch `BESR.VME_BERR` (`0x20` at `0x8800022E`) so Genera's `#x6F` check signals `vme-bus-error` rather than misdetecting empty slots as hardware.
> - Vector **`0x5F`** is reserved by Genera (`interrupts.lisp:1332`) for the Solstice slave trigger; `vme_bus` rejects card registration or vector writes selecting `0x5F`.

### 3.3 Direct VMEbus Master Window (`PMA 0xC0000000 .. 0xFFFFFFFF`)
- Bits `<31:30> == 2'b11`: Direct VME master aperture (`genera-original/sys.sct/i-sys/vme-bus.lisp:314-343`).
- Bits `<29:28>`: Shuffle mode (`00` none, `01` 32-bit byte-swap, `10` nibble-swap, `11` bit-reverse per `vme-defs.lisp:423-426`).
- Bits `<27:0>`: 28-bit longword offset within active 1 GiB window:
  `vme_byte_addr = ((direct_am.addr & 0x3U) << 30) | ((pma & 0x0FFFFFFFU) << 2)`.
- Route `PMA >= 0xC0000000` in [`emu/src/cpu/mem.c`](../../emu/src/cpu/mem.c) directly to `vme_bus_direct_read/write()` so future framebuffer bulk copies bypass generic MMIO switch overhead.

### 3.4 VME Interrupt Aggregation & IACK
- `vme_bus_refresh_irqs(MerlinBoard *board)` ORs `ops->pending_irq_mask(ctx)` across all registered devices, checks each IRQ level `1..7` against VIC068 ICR enable bit `<7>` at `0x88000201..0x88000207` (**active-low**: enabled when `(icr & 0x80) == 0`, per `vme-defs.lisp:511-515`), and updates Merlin-II `MERLIN_IRQ_MII_VME_HIGH` (`bit 3`) and `MERLIN_IRQ_MII_VME_LOW` (`bit 2`) inside `merlin_refresh_irq_cache()`.
- During `IACK` (`0x88000100` write with `IA = 0` and `val == 8`), `vme_bus` scans pending enabled VME IRQ levels from **7 down to 1** (or returns local slave trigger `#x5F` when active), queries registered cards claiming the highest pending level in slot order, and latches the winning card's 8-bit status/vector ID into `polled_data<7:0>`.
- **ROAK vs. RORA Per-Card Semantics**: `vme_bus` delegates IRQ release semantics to each card's `ack_irq()` implementation — `IVPV` uses **ROAK** (clearing its pending IRQ on IACK), whereas **Symbolics FrameThrower (Photon)** uses **RORA (Release on Register Access)**: Photon's `VMEBUS-INTERRUPT` register (`+0x00840100`) asserts the VME IRQ at `LEVEL<7:5>` (`1..7`) whenever non-zero and returns the full 8-bit Status/ID `{LEVEL<2:0>, ID<4:0>}` on IACK **without** clearing the interrupt (the IRQ remains asserted until software/ASQ clears `LEVEL<7:5>` to `0` or VME `SYSRESET` asserts `SOFT-RESET`).

---

## 4. Disjoint VME A32 Slot Map

| VME A32 Base | Size | Card | Default IRQ / Vector | Reference Plan |
| :--- | :--- | :--- | :--- | :--- |
| `0xFE00_0000` | `1 KiB` (`0x0000_0400`) | `IVPV` (Idle / Mouse / RPC / Clipboard / Time; direct PMA `0xCF80_0000`, Window 3) | ROAK IRQ 4 / `0x60` | [`docs/genera-pv.md`](../genera-pv.md) |
| `0xF800_0000` | `32 MiB + 64 KiB` (`0x0201_0000`) | `IVFB` (Decoupled Linear Color Card, Heads 1–4; direct PMA `0xCE00_0000..0xCE80_3FFF`, Window 3) | — | [`docs/genera-pv.md`](../genera-pv.md) |
| `0x9000_0000` | `16 MiB` (`0x0100_0000`) | Univision UDC-3400 | IRQ 4 / configurable (default `0x90`) | [`docs/plans/color-graphics-plan.md`](color-graphics-plan.md) |
| `0x2000_0000` (dual-head) or `0x0000_0000` (`--color-primary` CCU) | Up to `512 MiB` (`0x2000_0000`; dynamic `16..128 MW` = `64..512 MiB` via `MAIN-CONTROL.SYSTEM-SIZE`, slave-only A32/D32+BLT, AM `0x09..0x0F`) | Symbolics FrameThrower (Photon + AVP) | Programmable **RORA** IRQ `1..7` / 8-bit `{LEVEL<2:0>, ID<4:0>}` (e.g., IRQ 4 / `0x91`) | [`docs/plans/color-graphics-plan.md`](color-graphics-plan.md), [`docs/designs/framethrower-lle-design.md`](../designs/framethrower-lle-design.md) |

---

## 5. Phased Implementation & Verification Gates

| Phase | Deliverables | Verification & Gate Criteria |
| :--- | :--- | :--- |
| **Phase 1: Core Bus & Shuffle Engine** | New `emu/src/vme/vme_bus.c` + declarations in `ivory_hw.h` / `ivory_emu.h`; carve `VmeBus *vme` + `pv_idle_yield_us` from `MerlinBoard::_reserved`; route polled (`0x88000000..0x880002FF`, shuffled `0x98/0xA8/0xB8_000080`), Slave Buffer BERR (`0x80000000`), and direct VME (`0xC0000000+`) in `merlin.c` and `mem.c`. | New `emu/tests/test_vme_bus.c`: tests all 4 shuffle modes (`:none`/`:byte`/`:nibble`/`:bit`) on both direct and shuffled polled-data PMAs, big-endian lane placement (`lane 0 = D31:24`) for 1/2/3/4-byte polled reads/writes, `VME_BERR` (`0x20` in `#x6F`) at `0x8800022E` on unmapped probes, non-aliasing of `0x88000000` vs `0x88000200`, overlap rejection, active-low VIC ICR bit 7 + `val == 8` highest-priority IACK vector readback, `#x5F` rejection. |
| **Phase 2: Core ABI v5 & Snapshot/Reload Hooks** | Bump `IVORY_CORE_ABI_VERSION` to `5U` in `ivory_core_api.h` + `core_loader.c`; add `vme_bus_rebind_ops()` reload hook + optional tagged `VME0` (`SNAP_CHUNK_VME_MAGIC`) extensibility in `snapshot.c`; add `vme-list` command to `debug_ctl.c`. | `make -C emu clean all test test-e2e` (Linux) + `TARGET_OS=windows all dist-win test-win` (Wine); `readelf -WS emu/build/obj/core/*.o` confirms `0` `.data`/`.bss`; `test_snapshot_reload` verifies hot-reload parity with an attached dummy VME card. |

---

## 6. File Impact Summary

| File | Action | Purpose |
| :--- | :---: | :--- |
| `emu/include/ivory_hw.h` | Done | Merlin-II VME polled/direct/VIC068 register offsets & shuffle constants |
| `emu/include/ivory_emu.h` | Done | `VmeBus *vme` + `pv_idle_yield_us` in `MerlinBoard::_reserved`, `VmeDeviceOps`, `VmeDisplayInfo` |
| `emu/include/ivory_core_api.h` | Done | Bump `IVORY_CORE_ABI_VERSION` to `5U`, expose VME attach/query/scanout table entries |
| `emu/src/vme/vme_bus.c` | Done | Shared VMEbus registry, polled/direct routing, 4 shuffle modes, BERR, IRQ/IACK |
| `emu/src/merlin/merlin.c`, `mem.c`, `core_api.c`, `core_loader.c` | Done | Wire VMEbus into Merlin-II MMIO, `PMA >= 0xC0000000`, ABI v5 validation |
| `emu/src/shell/debug_ctl.c`, `snapshot.c` | Done | `vme-list` inspection command and extensible `VME0` (`SNAP_CHUNK_VME_MAGIC`) hook |
| `emu/tests/test_vme_bus.c`, `emu/Makefile` | Done | Dedicated VMEbus unit test suite |
