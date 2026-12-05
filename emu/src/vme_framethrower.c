/*
 * SPDX-License-Identifier: MIT
 *
 * vme_framethrower.c — Symbolics FrameThrower (Photon Rev 2 + AVP) VMEbus Card
 *                      (Milestones 4a, 4b, and 4c)
 *
 * Developed from scratch in pure ISO C11 cross-checked against:
 *   - docs/hardware-reference/07-vme-color-graphics.md
 *   - docs/framethrower-architecture-and-pipelines.md
 *   - docs/color-graphics-plan.md (Section 6, Milestones 4a, 4b, 4c)
 *   - genera-original/sys.sct/i-sys/console.lisp (framethrower-ccu-console)
 *   - genera-original/sys.sct/color/photon.lisp.~119~
 *   - genera-original/sys.sct/color/framethrower/ (.ibin via tools/ivasm)
 *
 * Architecture:
 *   - Single-board Photon Rev 2 (8 MiB VRAM, 32 KW Scratchpad, 2 x 32 KW
 *     microcode banks, 4 x 10-bit RAMDACs, 8 Drawing Processors, VDP/BIT
 *     scanout, and *MAIN-QUEUE* Command-Queue HLE engine).
 *   - Pure ISO C11: ZERO OS/POSIX/Win32/SDL headers; ZERO mutable .data/.bss
 *     globals; stateless static const VmeDeviceOps for hot-reload parity.
 */

#include "ivory_framethrower.h"

#include <stdlib.h>
#include <string.h>

extern void *vme_bus_find_card_ctx_internal(VmeBus *bus, VmeCardKind kind);

/* ========================================================================== *
 * 1. Private Hardware & Snapshot Constants                                   *
 * ========================================================================== */

#define FT_VRAM_BYTES              (8U * 1024U * 1024U)       /* 8 MiB       */
#define FT_VRAM_PIXELS_8B          FT_VRAM_BYTES              /* 8M x 8-bit  */
#define FT_VRAM_PIXELS_32B         (FT_VRAM_BYTES / 4U)       /* 2M x 32-bit */
#define FT_SPAD_WORDS              UINT32_C(0x8000)           /* 32 KW       */
#define FT_UCODE_WORDS             UINT32_C(0x8000)           /* 32 KW/bank  */
#define FT_RAMDAC_PRIMARY_ENTRIES  1024U
#define FT_RAMDAC_ALT_ENTRIES      256U
#define FT_RAMDAC_OVL_ENTRIES      32U
#define FT_RAMDAC_CTRL_ENTRIES     16U

#define FT_VBLANK_PERIOD_US        UINT64_C(16667)            /* ~60 Hz      */
#define FT_VBLANK_ACTIVE_US        UINT64_C(1200)             /* ~1.2 ms     */
#define FT_MAX_WIDTH               2048U
#define FT_MAX_HEIGHT              2048U
#define FT_MAX_HLE_STEPS_PER_DRAIN 65536U

/* MODE-0 DP & Fill window word offsets (when DISPLAY-MEMORY-MODE-0<5> == 1) */
#define FT_MODE0_FILL_EXPAND_BASE  UINT32_C(0x00080000)
#define FT_MODE0_FILL_MASK_BASE    UINT32_C(0x00100000)
#define FT_MODE0_FILL_INVERSE_BASE UINT32_C(0x00180000)
#define FT_MODE0_FILL_SIZE         UINT32_C(0x00080000)       /* 512 KW      */

/* Snapshot format constants */
#define FT_SNAP_VERSION            UINT32_C(1)
#define FT_SNAP_CHUNK_BYTES        4096U
#define FT_SNAP_CHUNK_WORDS        1024U
#define FT_SNAP_SPAD_CHUNKS        (FT_SPAD_WORDS / FT_SNAP_CHUNK_WORDS)
#define FT_SNAP_UCODE_CHUNKS       (FT_UCODE_WORDS / FT_SNAP_CHUNK_WORDS)
#define FT_SNAP_VRAM_CHUNKS        (FT_VRAM_BYTES / FT_SNAP_CHUNK_BYTES)

/* ========================================================================== *
 * 2. Photon Rev 2 Card State (Heap-Allocated, Zero Static Mutables)          *
 * ========================================================================== */

typedef struct FrameThrowerCard {
    MerlinBoard *board;
    uint32_t     base_addr;
    uint32_t     width;
    uint32_t     height;
    bool         ccu_primary;

    /* Local Device Registers */
    uint32_t     vme_interrupt;
    uint32_t     display_mem_mode[8];
    uint32_t     display_mem_config;
    uint32_t     refresh_period;
    uint32_t     refresh_count;
    uint32_t     asq_comm;
    uint32_t     main_control;
    uint32_t     framegrabber_ctrl;
    uint32_t     interboard_ctrl;
    uint32_t     ramdac_addr;         /* 10-bit indirect address <9:0> */
    uint32_t     pan;
    uint32_t     zoom;
    uint32_t     vdp_ctrl2;
    uint32_t     vdp_ctrl3;
    uint32_t     line_start_0;
    uint32_t     line_start_1;
    uint32_t     line_length_0;
    uint32_t     line_length_1;
    uint32_t     video_backtiming;
    uint32_t     video_config;
    uint32_t     debug_memory;
    uint32_t     fpu_control;

    /* MODE-0 Drawing Processor Registers (4 DP processes 0..3) */
    uint32_t     dp_plane_mask[4];
    uint32_t     dp_alu[4];
    uint32_t     dp_fill_data_a[4];
    uint32_t     dp_fill_data_b[4];
    uint32_t     dp_draw_inc8;
    uint32_t     dp_draw_inc16;
    uint32_t     dp_config;
    uint32_t     dp_draw_ctrl;
    uint32_t     dp_draw_data8;
    uint32_t     dp_draw_data16;
    uint32_t     dp_src_shift;
    uint32_t     dp_mask_shift;

    /* 4 x Parallel 8-bit RAMDACs packed {A<31:24>, B<23:16>, G<15:8>, R<7:0>} */
    uint32_t     ramdac_primary[FT_RAMDAC_PRIMARY_ENTRIES];
    uint32_t     ramdac_alt[FT_RAMDAC_ALT_ENTRIES];
    uint32_t     ramdac_ovl[FT_RAMDAC_OVL_ENTRIES];
    uint32_t     ramdac_ctrl[FT_RAMDAC_CTRL_ENTRIES];

    /* VBLANK & IRQ State */
    uint64_t     vblank_accum_us;
    uint64_t     vblank_count;
    uint64_t     vram_writes;
    uint64_t     hle_cmds_executed;
    uint32_t     dirty_seq;
    uint8_t      irq_level;           /* 1..7 (0 = disabled) */
    uint8_t      irq_vector;          /* Default 0x91; never 0x5F */
    bool         irq_pending;
    bool         vsync_wait_pending;
    bool         prev_vertical;

    /* Large On-Board Memories (Heap-Allocated) */
    uint32_t    *scratchpad;          /* 32 KW (128 KiB) */
    uint32_t    *ucode_bank0;         /* 32 KW (128 KiB, <31:0>) */
    uint32_t    *ucode_bank1;         /* 32 KW (128 KiB, <23:0>) */
    uint8_t     *vram;                /* 8 MiB */
} FrameThrowerCard;

/* ========================================================================== *
 * 3. Read-Only Photon Rev 2 ID-PROM & Helpers                                *
 * ========================================================================== */

/*
 * Authentic Symbolics Photon Rev 2 ID-PROM (32 bytes, read in bits <7:0>):
 *   [0]      = 0xAA  (Checkword 0)
 *   [1]      = 0x55  (Checkword 1)
 *   [2]      = 0x10  (Board type: 0x10 = Photon)
 *   [3..6]   = 0x69, 0x9B, 0x02, 0x00 (Part number 0x00029B69 LE)
 *   [7..10]  = 0xB0, 0x04, 0x00, 0x00 (Serial 1200 >= 400 -> Hardware Rev 2)
 *   [11]     = 0x02  (Manufacturing revision 2)
 *   [12]     = 0x02  (Functional revision 2)
 *   [13]     = 0x00  (Minor revision 0)
 *   [14..15] = 0x60, 0x0E (Manufacturing date: 3680 days since 1982-01-01)
 *   [26]     = 0x02  (Memory configuration: 8 MiB)
 *   [27]     = 0x00  (No FPU daughterboard)
 *   [30]     = 0x00  (Checkword 2)
 *   [31]     = 0xFF  (Checkword 3)
 */
static const uint8_t k_photon_id_prom[32] = {
    0xAAU, 0x55U, 0x10U,
    0x69U, 0x9BU, 0x02U, 0x00U,
    0xB0U, 0x04U, 0x00U, 0x00U,
    0x02U, 0x02U, 0x00U,
    0x60U, 0x0EU,
    0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
    0x00U, 0x00U, 0x02U, 0x00U, 0x00U, 0x00U, 0x00U, 0xFFU
};

static inline uint32_t ft_le32_read(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static inline void ft_le32_write(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static inline uint64_t ft_le64_read(const uint8_t *p) {
    return (uint64_t)ft_le32_read(p) |
           ((uint64_t)ft_le32_read(p + 4U) << 32);
}

static inline void ft_le64_write(uint8_t *p, uint64_t v) {
    ft_le32_write(p, (uint32_t)(v & UINT64_C(0xFFFFFFFF)));
    ft_le32_write(p + 4U, (uint32_t)(v >> 32));
}

static inline void ft_notify_irq_change(FrameThrowerCard *card) {
    if (card == NULL || card->board == NULL) {
        return;
    }
    vme_bus_refresh_irqs(card->board);
    if (card->board->vme != NULL) {
        uint32_t vme_bits = vme_bus_pending_merlin_irqs(card->board->vme);
        card->board->irq_active_cached =
            (card->board->irq_active_cached & ~UINT32_C(0x0C)) |
            (vme_bits & UINT32_C(0x0C));
    }
}

/*
 * Evaluate 4-bit Symbolics TV:ALU-* / Zetalisp BOOLE truth table on 32 bits:
 *   bit 0: A & B       (ALU-AND   = 1)
 *   bit 1: (~A) & B    (ALU-ANDCA = 2)
 *   bit 2: A & (~B)    (ALU-ANDCM = 4)
 *   bit 3: (~A) & (~B) (ALU-NOR   = 8)
 *   Examples: SETZ=0, SETM=3, SETA=5, XOR=6, IOR=7, SETO=15.
 */
static inline uint32_t ft_alu4_eval(uint8_t alu4, uint32_t src, uint32_t dst) {
    uint32_t out = 0U;
    if ((alu4 & 1U) != 0U) {
        out |= (src & dst);
    }
    if ((alu4 & 2U) != 0U) {
        out |= ((~src) & dst);
    }
    if ((alu4 & 4U) != 0U) {
        out |= (src & (~dst));
    }
    if ((alu4 & 8U) != 0U) {
        out |= ((~src) & (~dst));
    }
    return out;
}

static inline uint32_t ft_add_sat8_lanes(uint32_t dst, uint32_t src, uint32_t mask) {
    uint32_t res = 0U;
    for (uint32_t lane = 0U; lane < 4U; lane++) {
        uint32_t shift = lane * 8U;
        uint32_t a = (dst >> shift) & 0xFFU;
        uint32_t b = (src >> shift) & 0xFFU;
        uint32_t s = a + b;
        if (s > 0xFFU) {
            s = 0xFFU;
        }
        res |= (s << shift);
    }
    return (dst & ~mask) | (res & mask);
}

static inline bool ft_is_folded(const FrameThrowerCard *card, uint32_t proc) {
    if ((card->vdp_ctrl2 & FT_VDP2_FOLDED_MODE) != 0U) {
        return true;
    }
    if ((card->dp_alu[proc & 3U] & FT_DP_ALU_FOLDED) != 0U) {
        return true;
    }
    return false;
}

static inline uint32_t ft_vram_read_pix32(const FrameThrowerCard *card, uint32_t pix_idx) {
    uint32_t off = (pix_idx & (FT_VRAM_PIXELS_32B - 1U)) * 4U;
    return ft_le32_read(&card->vram[off]);
}

static inline void ft_vram_write_pix32(FrameThrowerCard *card, uint32_t pix_idx, uint32_t val) {
    uint32_t off = (pix_idx & (FT_VRAM_PIXELS_32B - 1U)) * 4U;
    ft_le32_write(&card->vram[off], val);
}

static inline uint8_t ft_vram_read_pix8(const FrameThrowerCard *card, uint32_t pix_idx) {
    return card->vram[pix_idx & (FT_VRAM_PIXELS_8B - 1U)];
}

static inline void ft_vram_write_pix8(FrameThrowerCard *card, uint32_t pix_idx, uint8_t val) {
    card->vram[pix_idx & (FT_VRAM_PIXELS_8B - 1U)] = val;
}

static inline bool ft_asq_is_running(const FrameThrowerCard *card) {
    return ((card->main_control & FT_MC_RUN) != 0U) &&
           ((card->main_control & FT_MC_ASQ_RESET_N) != 0U);
}

static void ft_init_default_ramdac(FrameThrowerCard *card) {
    /* Primary 1024-entry palette: identity grayscale ramp across all 4 segments,
     * with entry 0 = black (0x000000) and entry 1 = white (0xFFFFFF) when in
     * CCU primary mode so 1-bit console text is immediately legible. */
    for (uint32_t seg = 0U; seg < 4U; seg++) {
        for (uint32_t i = 0U; i < 256U; i++) {
            uint32_t idx = seg * 256U + i;
            uint32_t v = i;
            if (card->ccu_primary && i == 1U) {
                v = 0xFFU;
            }
            card->ramdac_primary[idx] = (UINT32_C(0xFF) << 24) | (v << 16) | (v << 8) | v;
        }
    }
    for (uint32_t i = 0U; i < FT_RAMDAC_ALT_ENTRIES; i++) {
        card->ramdac_alt[i] = (UINT32_C(0xFF) << 24) | (i << 16) | (i << 8) | i;
    }
    for (uint32_t i = 0U; i < FT_RAMDAC_OVL_ENTRIES; i++) {
        uint32_t v = (i == 0U) ? 0U : 0xFFU;
        card->ramdac_ovl[i] = (UINT32_C(0xFF) << 24) | (v << 16) | (v << 8) | v;
    }

    memset(card->ramdac_ctrl, 0, sizeof(card->ramdac_ctrl));
    /* Indirect control registers 0x200..0x20F (4 parallel Bt459-class DACs) */
    card->ramdac_ctrl[0] = UINT32_C(0x4A4A4A4A); /* 0x200 ID-REG */
    card->ramdac_ctrl[1] = UINT32_C(0x50505050); /* 0x201 CR0 */
    card->ramdac_ctrl[2] = UINT32_C(0x00000000); /* 0x202 CR1 */
    card->ramdac_ctrl[3] = UINT32_C(0xC8C8C8C8); /* 0x203 CR2 */
    if (card->ccu_primary) {
        card->ramdac_ctrl[4] = UINT32_C(0x01010101); /* 0x204 PIXEL-READ-MASK-LOW */
        card->ramdac_ctrl[5] = UINT32_C(0x00000000); /* 0x205 PIXEL-READ-MASK-HIGH */
    } else {
        card->ramdac_ctrl[4] = UINT32_C(0xFFFFFFFF); /* 0x204 PIXEL-READ-MASK-LOW */
        card->ramdac_ctrl[5] = UINT32_C(0x03030303); /* 0x205 PIXEL-READ-MASK-HIGH */
    }
    card->ramdac_ctrl[8] = UINT32_C(0x1F1F1F1F); /* 0x208 OVERLAY-READ-MASK */
}

/* ========================================================================== *
 * 4. Milestone 4c: *MAIN-QUEUE* Command-Queue HLE Execution Engine           *
 * ========================================================================== */

static inline uint32_t ft_spad_get(const FrameThrowerCard *card, uint32_t idx) {
    return card->scratchpad[idx & (FT_SPAD_WORDS - 1U)];
}

static inline void ft_spad_set(FrameThrowerCard *card, uint32_t idx, uint32_t val) {
    card->scratchpad[idx & (FT_SPAD_WORDS - 1U)] = val;
}

static inline uint32_t ft_hle_read_pix(const FrameThrowerCard *card, bool folded, uint32_t loc) {
    if (folded) {
        return ft_vram_read_pix32(card, loc);
    }
    return (uint32_t)ft_vram_read_pix8(card, loc);
}

static inline void ft_hle_write_pix(FrameThrowerCard *card, bool folded, uint32_t loc,
                                    uint32_t color, uint8_t alu4, uint32_t mask, bool additive) {
    uint32_t max_pix = folded ? FT_VRAM_PIXELS_32B : FT_VRAM_PIXELS_8B;
    if (loc >= max_pix) {
        return;
    }
    if (folded) {
        uint32_t dst = ft_vram_read_pix32(card, loc);
        uint32_t out = additive
                           ? ft_add_sat8_lanes(dst, color, mask)
                           : ((dst & ~mask) | (ft_alu4_eval(alu4, color, dst) & mask));
        ft_vram_write_pix32(card, loc, out);
    } else {
        uint32_t m8  = mask & 0xFFU;
        uint32_t dst = (uint32_t)ft_vram_read_pix8(card, loc);
        uint32_t out;
        if (additive) {
            uint32_t s = dst + (color & 0xFFU);
            if (s > 0xFFU) {
                s = 0xFFU;
            }
            out = (dst & ~m8) | (s & m8);
        } else {
            out = (dst & ~m8) | (ft_alu4_eval(alu4, color & 0xFFU, dst) & m8);
        }
        ft_vram_write_pix8(card, loc, (uint8_t)(out & 0xFFU));
    }
}

static inline void ft_hle_plot_xy(FrameThrowerCard *card, bool folded,
                                  int32_t x, int32_t y, uint32_t span,
                                  uint32_t color, uint8_t alu4, uint32_t mask, bool additive) {
    if (x < 0 || y < 0 || span == 0U) {
        return;
    }
    uint64_t loc = (uint64_t)(uint32_t)y * (uint64_t)span + (uint64_t)(uint32_t)x;
    uint64_t max_pix = folded ? (uint64_t)FT_VRAM_PIXELS_32B : (uint64_t)FT_VRAM_PIXELS_8B;
    if (loc >= max_pix) {
        return;
    }
    ft_hle_write_pix(card, folded, (uint32_t)loc, color, alu4, mask, additive);
}

static inline uint32_t ft_hle_read_plane_bit(const FrameThrowerCard *card, bool folded,
                                             uint32_t bit_offset) {
    if (folded) {
        uint32_t pix = bit_offset;
        if (pix >= FT_VRAM_PIXELS_32B) {
            return 0U;
        }
        return ft_vram_read_pix32(card, pix) & 1U;
    }
    if (bit_offset >= FT_VRAM_PIXELS_8B) {
        return 0U;
    }
    return (uint32_t)(card->vram[bit_offset] & 1U);
}

/* HLE: DRAW-LINE / ADD-LINE (opcodes 9, 10, 259, 260 — 10 words) */
static void ft_hle_draw_line(FrameThrowerCard *card, uint32_t fp, bool folded, bool additive) {
    int32_t  x1       = (int32_t)ft_spad_get(card, fp + 1U);
    int32_t  y1       = (int32_t)ft_spad_get(card, fp + 2U);
    int32_t  x2       = (int32_t)ft_spad_get(card, fp + 3U);
    int32_t  y2       = (int32_t)ft_spad_get(card, fp + 4U);
    uint32_t color    = ft_spad_get(card, fp + 5U);
    uint32_t span     = ft_spad_get(card, fp + 6U);
    uint32_t alu_word = ft_spad_get(card, fp + 7U);
    uint32_t mask     = ft_spad_get(card, fp + 8U);
    uint32_t draw_end = ft_spad_get(card, fp + 9U);

    if ((alu_word & FT_DP_ALU_FOLDED) != 0U) {
        folded = true;
    }
    uint8_t alu4 = (uint8_t)(alu_word & 0xFU);

    int32_t dx = (x2 >= x1) ? (x2 - x1) : (x1 - x2);
    int32_t dy = (y2 >= y1) ? (y2 - y1) : (y1 - y2);
    int32_t sx = (x1 < x2) ? 1 : -1;
    int32_t sy = (y1 < y2) ? 1 : -1;
    int32_t err = dx - dy;

    int32_t x = x1;
    int32_t y = y1;
    uint32_t guard = 0U;
    const uint32_t max_steps = 65536U;

    for (; guard < max_steps; guard++) {
        bool at_end = (x == x2 && y == y2);
        if (!at_end || draw_end != 0U) {
            ft_hle_plot_xy(card, folded, x, y, span, color, alu4, mask, additive);
        }
        if (at_end) {
            break;
        }
        int32_t e2 = err * 2;
        if (e2 > -dy) {
            err -= dy;
            x += sx;
        }
        if (e2 < dx) {
            err += dx;
            y += sy;
        }
    }
    card->vram_writes++;
    card->dirty_seq++;
}

/* HLE: DRAW-RECTANGLE / ADD-RECTANGLE (opcodes 11, 257, 258 — 9 words) */
static void ft_hle_draw_rect(FrameThrowerCard *card, uint32_t fp, bool force_folded,
                             bool additive) {
    uint32_t w        = ft_spad_get(card, fp + 1U);
    uint32_t h        = ft_spad_get(card, fp + 2U);
    int32_t  rx       = (int32_t)ft_spad_get(card, fp + 3U);
    int32_t  ry       = (int32_t)ft_spad_get(card, fp + 4U);
    uint32_t color    = ft_spad_get(card, fp + 5U);
    uint32_t span     = ft_spad_get(card, fp + 6U);
    uint32_t alu_word = ft_spad_get(card, fp + 7U);
    uint32_t mask     = ft_spad_get(card, fp + 8U);

    if (w == 0U || h == 0U || span == 0U) {
        return;
    }
    if (w > 4096U) {
        w = 4096U;
    }
    if (h > 4096U) {
        h = 4096U;
    }

    bool folded = force_folded || ((alu_word & FT_DP_ALU_FOLDED) != 0U);
    uint8_t alu4 = (uint8_t)(alu_word & 0xFU);

    /* Fast path: solid opaque fill with TV:ALU-SETA (5) and full plane mask */
    bool fast_seta = (!additive) && (alu4 == 5U) &&
                     (folded ? (mask == UINT32_C(0xFFFFFFFF)) : ((mask & 0xFFU) == 0xFFU));

    for (uint32_t row = 0U; row < h; row++) {
        int32_t y = ry + (int32_t)row;
        if (y < 0) {
            continue;
        }
        uint64_t row_base = (uint64_t)(uint32_t)y * (uint64_t)span;
        if (fast_seta && rx >= 0) {
            uint64_t start = row_base + (uint64_t)(uint32_t)rx;
            if (!folded) {
                if (start < FT_VRAM_PIXELS_8B) {
                    uint32_t count = w;
                    if (start + count > FT_VRAM_PIXELS_8B) {
                        count = (uint32_t)(FT_VRAM_PIXELS_8B - start);
                    }
                    memset(&card->vram[(size_t)start], (int)(color & 0xFFU), count);
                }
                continue;
            }
            if (start < FT_VRAM_PIXELS_32B) {
                uint32_t count = w;
                if (start + count > FT_VRAM_PIXELS_32B) {
                    count = (uint32_t)(FT_VRAM_PIXELS_32B - start);
                }
                for (uint32_t col = 0U; col < count; col++) {
                    ft_vram_write_pix32(card, (uint32_t)(start + col), color);
                }
            }
            continue;
        }
        for (uint32_t col = 0U; col < w; col++) {
            ft_hle_plot_xy(card, folded, rx + (int32_t)col, y, span, color, alu4, mask, additive);
        }
    }
    card->vram_writes++;
    card->dirty_seq++;
}

/* HLE: DRAW-TRIANGLE / ADD-TRIANGLE (opcodes 12, 255, 256 — 28 words) */
static void ft_hle_draw_triangle(FrameThrowerCard *card, uint32_t fp, bool force_folded,
                                 bool additive) {
    /* Vertex coordinates & clip box from interface-routines.ibin (%DRAW-TRIANGLE) */
    int32_t  x2        = (int32_t)ft_spad_get(card, fp + 4U);
    int32_t  y2        = (int32_t)ft_spad_get(card, fp + 5U);
    int32_t  x3        = (int32_t)ft_spad_get(card, fp + 9U);
    int32_t  y3        = (int32_t)ft_spad_get(card, fp + 10U);
    uint32_t color     = ft_spad_get(card, fp + 11U);
    uint32_t alu_word  = ft_spad_get(card, fp + 12U);
    uint32_t mask      = ft_spad_get(card, fp + 13U);
    uint32_t span      = ft_spad_get(card, fp + 14U);
    int32_t  x1        = (int32_t)ft_spad_get(card, fp + 15U);
    int32_t  y1        = (int32_t)ft_spad_get(card, fp + 16U);
    int32_t  clip_xmin = (int32_t)ft_spad_get(card, fp + 19U);
    int32_t  clip_xmax = (int32_t)ft_spad_get(card, fp + 20U);
    int32_t  clip_ymin = (int32_t)ft_spad_get(card, fp + 21U);
    int32_t  clip_ymax = (int32_t)ft_spad_get(card, fp + 22U);

    if (span == 0U) {
        return;
    }
    bool folded = force_folded || ((alu_word & FT_DP_ALU_FOLDED) != 0U);
    uint8_t alu4 = (uint8_t)(alu_word & 0xFU);

    /* Sort vertices by ascending Y: v0.y <= v1.y <= v2.y */
    int32_t vx[3] = { x1, x2, x3 };
    int32_t vy[3] = { y1, y2, y3 };
    for (int i = 0; i < 2; i++) {
        for (int j = i + 1; j < 3; j++) {
            if (vy[j] < vy[i]) {
                int32_t tx = vx[i]; vx[i] = vx[j]; vx[j] = tx;
                int32_t ty = vy[i]; vy[i] = vy[j]; vy[j] = ty;
            }
        }
    }

    int32_t min_y = vy[0];
    int32_t max_y = vy[2];
    if (clip_ymax >= clip_ymin && clip_xmax >= clip_xmin) {
        if (min_y < clip_ymin) { min_y = clip_ymin; }
        if (max_y > clip_ymax) { max_y = clip_ymax; }
    }
    if (min_y < 0) {
        min_y = 0;
    }
    if (max_y > 4095) {
        max_y = 4095;
    }
    if (min_y > max_y) {
        return;
    }

    for (int32_t y = min_y; y <= max_y; y++) {
        int32_t xa, xb;
        if (vy[2] == vy[0]) {
            xa = vx[0];
            xb = vx[0];
            if (vx[1] < xa) { xa = vx[1]; }
            if (vx[2] < xa) { xa = vx[2]; }
            if (vx[1] > xb) { xb = vx[1]; }
            if (vx[2] > xb) { xb = vx[2]; }
        } else {
            /* Long edge: v0 -> v2 */
            xa = vx[0] + (int32_t)(((int64_t)(vx[2] - vx[0]) * (int64_t)(y - vy[0])) /
                                   (int64_t)(vy[2] - vy[0]));
            /* Short edge: v0 -> v1 (upper half) or v1 -> v2 (lower half) */
            if (y < vy[1] || vy[1] == vy[2]) {
                if (vy[1] == vy[0]) {
                    xb = vx[1];
                } else {
                    xb = vx[0] + (int32_t)(((int64_t)(vx[1] - vx[0]) * (int64_t)(y - vy[0])) /
                                           (int64_t)(vy[1] - vy[0]));
                }
            } else {
                xb = vx[1] + (int32_t)(((int64_t)(vx[2] - vx[1]) * (int64_t)(y - vy[1])) /
                                       (int64_t)(vy[2] - vy[1]));
            }
            if (xa > xb) {
                int32_t t = xa; xa = xb; xb = t;
            }
        }
        if (clip_ymax >= clip_ymin && clip_xmax >= clip_xmin) {
            if (xa < clip_xmin) { xa = clip_xmin; }
            if (xb > clip_xmax) { xb = clip_xmax; }
        }
        if (xa < 0) {
            xa = 0;
        }
        if (xb > 4095) {
            xb = 4095;
        }
        for (int32_t x = xa; x <= xb; x++) {
            ft_hle_plot_xy(card, folded, x, y, span, color, alu4, mask, additive);
        }
    }
    card->vram_writes++;
    card->dirty_seq++;
}

/* HLE: BITBLT / ADD-BITBLT (opcodes 13, 267 — 18 words) */
static void ft_hle_bitblt(FrameThrowerCard *card, uint32_t fp, bool additive) {
    uint32_t alu_word  = ft_spad_get(card, fp + 1U);
    uint32_t w         = ft_spad_get(card, fp + 2U);
    int32_t  sx        = (int32_t)ft_spad_get(card, fp + 3U);
    int32_t  sy        = (int32_t)ft_spad_get(card, fp + 4U);
    int32_t  mx        = (int32_t)ft_spad_get(card, fp + 5U);
    int32_t  my        = (int32_t)ft_spad_get(card, fp + 6U);
    int32_t  dx        = (int32_t)ft_spad_get(card, fp + 7U);
    int32_t  dy        = (int32_t)ft_spad_get(card, fp + 8U);
    uint32_t h         = ft_spad_get(card, fp + 9U);
    uint32_t d_span    = ft_spad_get(card, fp + 10U);
    uint32_t mask      = ft_spad_get(card, fp + 11U);
    uint32_t s_w       = ft_spad_get(card, fp + 12U);
    uint32_t s_h       = ft_spad_get(card, fp + 13U);
    uint32_t s_phase_x = ft_spad_get(card, fp + 14U);
    uint32_t s_phase_y = ft_spad_get(card, fp + 15U);
    uint32_t m_span    = ft_spad_get(card, fp + 16U);
    uint32_t s_span    = ft_spad_get(card, fp + 17U);

    if (w == 0U || h == 0U || d_span == 0U || s_span == 0U) {
        return;
    }
    if (w > 4096U) {
        w = 4096U;
    }
    if (h > 4096U) {
        h = 4096U;
    }

    bool    folded   = ((alu_word & FT_DP_ALU_FOLDED) != 0U);
    uint8_t alu_m1   = (uint8_t)(alu_word & 0xFU);
    uint8_t alu_m0   = (uint8_t)((alu_word >> 4) & 0xFU);
    bool    use_mask = (alu_m1 != alu_m0) && (m_span != 0U);
    bool    tile_src = (s_w > 0U && s_h > 0U && (s_w < w || s_h < h));

    /* Overlap-safe iteration direction when copying within the same VRAM buffer */
    bool rev_y = (!tile_src) && (dy > sy);
    bool rev_x = (!tile_src) && (dy == sy) && (dx > sx);

    uint64_t max_pix = folded ? (uint64_t)FT_VRAM_PIXELS_32B : (uint64_t)FT_VRAM_PIXELS_8B;

    for (uint32_t yi = 0U; yi < h; yi++) {
        uint32_t row = rev_y ? (h - 1U - yi) : yi;
        int32_t  dst_y = dy + (int32_t)row;
        if (dst_y < 0) {
            continue;
        }
        uint32_t src_row = tile_src ? ((row + s_phase_y) % s_h) : row;
        int32_t  src_y = sy + (int32_t)src_row;
        if (src_y < 0) {
            continue;
        }

        for (uint32_t xi = 0U; xi < w; xi++) {
            uint32_t col = rev_x ? (w - 1U - xi) : xi;
            int32_t  dst_x = dx + (int32_t)col;
            if (dst_x < 0) {
                continue;
            }
            uint32_t src_col = tile_src ? ((col + s_phase_x) % s_w) : col;
            int32_t  src_x = sx + (int32_t)src_col;
            if (src_x < 0) {
                continue;
            }

            uint64_t s_loc = (uint64_t)(uint32_t)src_y * (uint64_t)s_span + (uint64_t)(uint32_t)src_x;
            uint64_t d_loc = (uint64_t)(uint32_t)dst_y * (uint64_t)d_span + (uint64_t)(uint32_t)dst_x;
            if (s_loc >= max_pix || d_loc >= max_pix) {
                continue;
            }

            uint8_t eff_alu = alu_m1;
            if (use_mask) {
                int32_t mask_x = mx + (int32_t)col;
                int32_t mask_y = my + (int32_t)row;
                uint32_t mbit = 0U;
                if (mask_x >= 0 && mask_y >= 0) {
                    uint64_t m_loc = (uint64_t)(uint32_t)mask_y * (uint64_t)m_span +
                                     (uint64_t)(uint32_t)mask_x;
                    if (m_loc < max_pix) {
                        mbit = ft_hle_read_plane_bit(card, folded, (uint32_t)m_loc);
                    }
                }
                eff_alu = (mbit != 0U) ? alu_m1 : alu_m0;
            }

            uint32_t spix = ft_hle_read_pix(card, folded, (uint32_t)s_loc);
            ft_hle_write_pix(card, folded, (uint32_t)d_loc, spix, eff_alu, mask, additive);
        }
    }
    card->vram_writes++;
    card->dirty_seq++;
}

/* HLE: BITBLT-CHAR / ADD-CHAR (opcodes 15, 16, 261, 262 — 8 words) */
static void ft_hle_bitblt_char(FrameThrowerCard *card, uint32_t fp, bool additive) {
    uint32_t alu_word = ft_spad_get(card, fp + 1U);
    uint32_t s_loc    = ft_spad_get(card, fp + 2U);
    uint32_t d_loc    = ft_spad_get(card, fp + 3U);
    uint32_t height   = ft_spad_get(card, fp + 4U);
    uint32_t span     = ft_spad_get(card, fp + 5U);
    uint32_t mask     = ft_spad_get(card, fp + 6U);
    uint32_t color    = ft_spad_get(card, fp + 7U);

    if (height == 0U || span == 0U) {
        return;
    }
    if (height > 1024U) {
        height = 1024U;
    }
    bool    folded = ((alu_word & FT_DP_ALU_FOLDED) != 0U);
    uint8_t alu4   = (uint8_t)(alu_word & 0xFU);

    /* Each glyph row is a 32-pixel 1-bit strip starting at s_loc + row * 32 */
    for (uint32_t row = 0U; row < height; row++) {
        uint64_t d_row = (uint64_t)d_loc + (uint64_t)row * (uint64_t)span;
        uint32_t s_row = s_loc + row * 32U;
        for (uint32_t col = 0U; col < 32U; col++) {
            if (ft_hle_read_plane_bit(card, folded, s_row + col) != 0U) {
                ft_hle_write_pix(card, folded, (uint32_t)(d_row + col), color, alu4, mask,
                                 additive);
            }
        }
    }
    card->vram_writes++;
    card->dirty_seq++;
}

/* HLE: BITBLT-STIPPLE / ADD-STIPPLE (opcodes 17, 18, 263, 264 — 16 words) */
static void ft_hle_bitblt_stipple(FrameThrowerCard *card, uint32_t fp, bool additive) {
    uint32_t s_loc        = ft_spad_get(card, fp + 1U);
    uint32_t d_loc        = ft_spad_get(card, fp + 2U);
    uint32_t w            = ft_spad_get(card, fp + 3U);
    uint32_t h            = ft_spad_get(card, fp + 4U);
    uint32_t color_a      = ft_spad_get(card, fp + 5U);
    uint32_t alu_word     = ft_spad_get(card, fp + 6U);
    uint32_t stipple_mode = ft_spad_get(card, fp + 7U); /* 13=EXPAND, 14=MASK, 15=INVERSE */
    uint32_t color_b      = ft_spad_get(card, fp + 8U);
    uint32_t s_w          = ft_spad_get(card, fp + 9U);
    uint32_t s_h          = ft_spad_get(card, fp + 10U);
    uint32_t s_phase_x    = ft_spad_get(card, fp + 11U);
    uint32_t s_phase_y    = ft_spad_get(card, fp + 12U);
    uint32_t s_span       = ft_spad_get(card, fp + 13U);
    uint32_t d_span       = ft_spad_get(card, fp + 14U);
    uint32_t mask         = ft_spad_get(card, fp + 15U);

    if (w == 0U || h == 0U || d_span == 0U || s_span == 0U) {
        return;
    }
    if (w > 4096U) {
        w = 4096U;
    }
    if (h > 4096U) {
        h = 4096U;
    }
    bool    folded = ((alu_word & FT_DP_ALU_FOLDED) != 0U);
    uint8_t alu4   = (uint8_t)(alu_word & 0xFU);
    bool    tile   = (s_w > 0U && s_h > 0U);

    for (uint32_t row = 0U; row < h; row++) {
        uint32_t sr = tile ? ((row + s_phase_y) % s_h) : row;
        uint64_t s_row = (uint64_t)s_loc + (uint64_t)sr * (uint64_t)s_span;
        uint64_t d_row = (uint64_t)d_loc + (uint64_t)row * (uint64_t)d_span;
        for (uint32_t col = 0U; col < w; col++) {
            uint32_t sc = tile ? ((col + s_phase_x) % s_w) : col;
            uint32_t bit = ft_hle_read_plane_bit(card, folded, (uint32_t)(s_row + sc));
            if (stipple_mode == 13U) {
                /* FILL-EXPAND: 1 -> color_a, 0 -> color_b */
                uint32_t c = (bit != 0U) ? color_a : color_b;
                ft_hle_write_pix(card, folded, (uint32_t)(d_row + col), c, alu4, mask, additive);
            } else if (stipple_mode == 15U) {
                /* FILL-INVERSE: 0 -> color_a, 1 -> unchanged */
                if (bit == 0U) {
                    ft_hle_write_pix(card, folded, (uint32_t)(d_row + col), color_a, alu4, mask,
                                     additive);
                }
            } else {
                /* FILL-MASK (14, default): 1 -> color_a, 0 -> unchanged */
                if (bit != 0U) {
                    ft_hle_write_pix(card, folded, (uint32_t)(d_row + col), color_a, alu4, mask,
                                     additive);
                }
            }
        }
    }
    card->vram_writes++;
    card->dirty_seq++;
}

/* HLE: DRAW-STRING / ADD-STRING (opcodes 19, 20, 265, 266 — 12 words + PUSH-DATA-ARRAY) */
static void ft_hle_draw_string(FrameThrowerCard *card, uint32_t fp, bool additive) {
    uint32_t alu_word    = ft_spad_get(card, fp + 1U);
    uint32_t mask        = ft_spad_get(card, fp + 2U);
    uint32_t color       = ft_spad_get(card, fp + 3U);
    uint32_t s_origin    = ft_spad_get(card, fp + 4U);
    uint32_t d_loc       = ft_spad_get(card, fp + 5U);
    uint32_t s_span      = ft_spad_get(card, fp + 6U);
    uint32_t d_span      = ft_spad_get(card, fp + 7U);
    uint32_t char_space  = ft_spad_get(card, fp + 8U);
    uint32_t char_height = ft_spad_get(card, fp + 9U);
    uint32_t n_chars     = ft_spad_get(card, fp + 10U);
    uint32_t str_ptr     = ft_spad_get(card, fp + 11U);

    if (n_chars == 0U || char_space == 0U || char_height == 0U ||
        s_span == 0U || d_span == 0U) {
        return;
    }
    if (n_chars > 4096U) {
        n_chars = 4096U;
    }
    if (char_space > 128U) {
        char_space = 128U;
    }
    if (char_height > 256U) {
        char_height = 256U;
    }

    bool     folded = ((alu_word & FT_DP_ALU_FOLDED) != 0U);
    uint8_t  alu4   = (uint8_t)(alu_word & 0xFU);
    uint32_t chars_per_row = s_span / char_space;
    if (chars_per_row == 0U) {
        chars_per_row = 1U;
    }

    for (uint32_t i = 0U; i < n_chars; i++) {
        uint32_t ch = ft_spad_get(card, str_ptr + i) & 0xFFU;
        uint32_t g_row = ch / chars_per_row;
        uint32_t g_col = ch % chars_per_row;
        uint64_t glyph_base = (uint64_t)s_origin +
                              (uint64_t)g_row * (uint64_t)char_height * (uint64_t)s_span +
                              (uint64_t)g_col * (uint64_t)char_space;
        uint64_t dst_base = (uint64_t)d_loc + (uint64_t)i * (uint64_t)char_space;

        for (uint32_t y = 0U; y < char_height; y++) {
            uint64_t s_row = glyph_base + (uint64_t)y * (uint64_t)s_span;
            uint64_t d_row = dst_base + (uint64_t)y * (uint64_t)d_span;
            for (uint32_t x = 0U; x < char_space; x++) {
                if (ft_hle_read_plane_bit(card, folded, (uint32_t)(s_row + x)) != 0U) {
                    ft_hle_write_pix(card, folded, (uint32_t)(d_row + x), color, alu4, mask,
                                     additive);
                }
            }
        }
    }
    card->vram_writes++;
    card->dirty_seq++;
}

static void ft_hle_circle_span(FrameThrowerCard *card, bool folded, int32_t x0, int32_t x1,
                               int32_t y, int32_t cl, int32_t ct, int32_t cr, int32_t cb,
                               uint32_t span, uint32_t color, uint8_t alu4, uint32_t mask,
                               bool additive) {
    if (y < ct || y > cb || y < 0) {
        return;
    }
    if (x0 < cl) {
        x0 = cl;
    }
    if (x1 > cr) {
        x1 = cr;
    }
    if (x0 < 0) {
        x0 = 0;
    }
    for (int32_t x = x0; x <= x1; x++) {
        ft_hle_plot_xy(card, folded, x, y, span, color, alu4, mask, additive);
    }
}

static void ft_hle_circle_pt(FrameThrowerCard *card, bool folded, int32_t x, int32_t y,
                             int32_t cl, int32_t ct, int32_t cr, int32_t cb,
                             uint32_t span, uint32_t color, uint8_t alu4, uint32_t mask,
                             bool additive) {
    if (x < cl || x > cr || y < ct || y > cb) {
        return;
    }
    ft_hle_plot_xy(card, folded, x, y, span, color, alu4, mask, additive);
}

/* HLE: DRAW-CIRCLE / DRAW-CIRCLE-OUTLINE / ADD-CIRCLE* (opcodes 251..254, 275..278 — 12 words) */
static void ft_hle_draw_circle(FrameThrowerCard *card, uint32_t fp, bool force_folded,
                               bool filled, bool additive) {
    uint32_t alu_word = ft_spad_get(card, fp + 1U);
    uint32_t mask     = ft_spad_get(card, fp + 2U);
    uint32_t color    = ft_spad_get(card, fp + 3U);
    int32_t  cx       = (int32_t)ft_spad_get(card, fp + 4U);
    int32_t  cy       = (int32_t)ft_spad_get(card, fp + 5U);
    int32_t  radius   = (int32_t)ft_spad_get(card, fp + 6U);
    uint32_t span     = ft_spad_get(card, fp + 7U);
    int32_t  cl       = (int32_t)ft_spad_get(card, fp + 8U);
    int32_t  ct       = (int32_t)ft_spad_get(card, fp + 9U);
    int32_t  cr       = (int32_t)ft_spad_get(card, fp + 10U);
    int32_t  cb       = (int32_t)ft_spad_get(card, fp + 11U);

    if (span == 0U || radius < 0) {
        return;
    }
    if (radius > 4096) {
        radius = 4096;
    }
    if (cr < cl || cb < ct) {
        cl = 0;
        ct = 0;
        cr = 4095;
        cb = 4095;
    }

    bool    folded = force_folded || ((alu_word & FT_DP_ALU_FOLDED) != 0U);
    uint8_t alu4   = (uint8_t)(alu_word & 0xFU);

    if (filled) {
        /* Scanline-filled disc without double-plotting (safe for ALU-XOR / ADD) */
        int64_t r2 = (int64_t)radius * (int64_t)radius;
        for (int32_t dy = -radius; dy <= radius; dy++) {
            int32_t y = cy + dy;
            if (y < ct || y > cb || y < 0) {
                continue;
            }
            int64_t rem = r2 - (int64_t)dy * (int64_t)dy;
            int32_t dx = 0;
            while (((int64_t)(dx + 1) * (int64_t)(dx + 1)) <= rem) {
                dx++;
            }
            ft_hle_circle_span(card, folded, cx - dx, cx + dx, y, cl, ct, cr, cb,
                               span, color, alu4, mask, additive);
        }
    } else {
        /* Midpoint circle outline (8-way symmetric without duplicate cardinal points) */
        int32_t x = radius;
        int32_t y = 0;
        int32_t d = 1 - radius;
        while (x >= y) {
            ft_hle_circle_pt(card, folded, cx + x, cy + y, cl, ct, cr, cb, span, color, alu4, mask, additive);
            if (x != 0) {
                ft_hle_circle_pt(card, folded, cx - x, cy + y, cl, ct, cr, cb, span, color, alu4, mask, additive);
            }
            if (y != 0) {
                ft_hle_circle_pt(card, folded, cx + x, cy - y, cl, ct, cr, cb, span, color, alu4, mask, additive);
                if (x != 0) {
                    ft_hle_circle_pt(card, folded, cx - x, cy - y, cl, ct, cr, cb, span, color, alu4, mask, additive);
                }
            }
            if (x != y) {
                ft_hle_circle_pt(card, folded, cx + y, cy + x, cl, ct, cr, cb, span, color, alu4, mask, additive);
                if (y != 0) {
                    ft_hle_circle_pt(card, folded, cx - y, cy + x, cl, ct, cr, cb, span, color, alu4, mask, additive);
                }
                if (x != 0) {
                    ft_hle_circle_pt(card, folded, cx + y, cy - x, cl, ct, cr, cb, span, color, alu4, mask, additive);
                    if (y != 0) {
                        ft_hle_circle_pt(card, folded, cx - y, cy - x, cl, ct, cr, cb, span, color, alu4, mask, additive);
                    }
                }
            }
            y++;
            if (d < 0) {
                d += 2 * y + 1;
            } else {
                x--;
                d += 2 * (y - x) + 1;
            }
        }
    }
    card->vram_writes++;
    card->dirty_seq++;
}

/*
 * Drain *MAIN-QUEUE* commands starting at scratchpad[*FRAME-POINTER* (0x403D)].
 * Executes Milestone 4b handshake opcodes {1, 2, 3, 4..6, 7, 8} and Milestone 4c
 * accelerated 2D drawing opcodes directly against card->vram.
 */
static void ft_drain_main_queue(FrameThrowerCard *card, bool from_vblank) {
    if (card == NULL || !ft_asq_is_running(card)) {
        return;
    }

    uint32_t fp = ft_spad_get(card, FT_SPAD_FRAME_POINTER) & (FT_SPAD_WORDS - 1U);
    if (fp < FT_SPAD_MAIN_QUEUE || fp > FT_SPAD_MAIN_QUEUE_END) {
        fp = FT_SPAD_MAIN_QUEUE;
        ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
    }

    for (uint32_t step = 0U; step < FT_MAX_HLE_STEPS_PER_DRAIN; step++) {
        uint32_t op = ft_spad_get(card, fp);

        switch (op) {
        case FT_OP_EXECUTE_WAIT:
            /* Idle sentinel: park without advancing *FRAME-POINTER* */
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            return;

        case FT_OP_EXECUTE_INDIRECT: {
            uint32_t target = ft_spad_get(card, fp + 1U) & (FT_SPAD_WORDS - 1U);
            fp = target;
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;
        }

        case FT_OP_SYNC_INTR_INIT: {
            /* Sync microcode initialization handshake:
             * clears VIDEO-CONFIGURATION.SOFT-SPARE (bit 14) so
             * ENSURE-SYNC-VIDEO-CLOCKS succeeds immediately, and ensures
             * *BIT-FRAME-POINTER* points to *BIT-QUEUE* if populated. */
            card->video_config &= ~FT_VC_SOFT_SPARE;
            uint32_t bfp = ft_spad_get(card, FT_SPAD_BIT_FRAME_POINTER);
            if (bfp == 0U && ft_spad_get(card, FT_SPAD_BIT_QUEUE) != 0U) {
                ft_spad_set(card, FT_SPAD_BIT_FRAME_POINTER, FT_SPAD_BIT_QUEUE);
            }
            fp = (fp + 2U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            card->dirty_seq++;
            break;
        }

        case FT_OP_INTERBOARD_TEST:
        case FT_OP_INTERBOARD_TEST_SLOW_SRC:
        case FT_OP_INTERBOARD_TEST_SLOW_DST:
            /* Single-board no-op stub */
            fp = (fp + 1U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_WAIT_VSYNC_RISING:
            if (from_vblank) {
                from_vblank = false;
                card->vsync_wait_pending = false;
                fp = (fp + 1U) & (FT_SPAD_WORDS - 1U);
                ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
                card->hle_cmds_executed++;
                break;
            }
            card->vsync_wait_pending = true;
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            return;

        case FT_OP_WAIT_VSYNC_ON:
            if (from_vblank || ((card->video_config & FT_VC_VERTICAL) != 0U)) {
                from_vblank = false;
                card->vsync_wait_pending = false;
                fp = (fp + 1U) & (FT_SPAD_WORDS - 1U);
                ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
                card->hle_cmds_executed++;
                break;
            }
            card->vsync_wait_pending = true;
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            return;

        case FT_OP_DRAW_LINE_UNFOLDED:
            ft_hle_draw_line(card, fp, false, false);
            fp = (fp + 10U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_DRAW_LINE_FOLDED:
            ft_hle_draw_line(card, fp, true, false);
            fp = (fp + 10U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_LINE_FOLDED:
            ft_hle_draw_line(card, fp, true, true);
            fp = (fp + 10U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_LINE_UNFOLDED:
            ft_hle_draw_line(card, fp, false, true);
            fp = (fp + 10U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_DRAW_RECTANGLE:
            ft_hle_draw_rect(card, fp, false, false);
            fp = (fp + 9U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_RECTANGLE_FOLDED:
            ft_hle_draw_rect(card, fp, true, true);
            fp = (fp + 9U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_RECTANGLE_UNFOLDED:
            ft_hle_draw_rect(card, fp, false, true);
            fp = (fp + 9U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_DRAW_TRIANGLE:
            ft_hle_draw_triangle(card, fp, false, false);
            fp = (fp + 28U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_TRIANGLE_FOLDED:
            ft_hle_draw_triangle(card, fp, true, true);
            fp = (fp + 28U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_TRIANGLE_UNFOLDED:
            ft_hle_draw_triangle(card, fp, false, true);
            fp = (fp + 28U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_BITBLT:
            ft_hle_bitblt(card, fp, false);
            fp = (fp + 18U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_BITBLT:
            ft_hle_bitblt(card, fp, true);
            fp = (fp + 18U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_BITBLT_CHAR:
        case FT_OP_BITBLT_CHAR_4B:
            ft_hle_bitblt_char(card, fp, false);
            fp = (fp + 8U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_CHAR:
        case FT_OP_ADD_CHAR_4B:
            ft_hle_bitblt_char(card, fp, true);
            fp = (fp + 8U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_BITBLT_STIPPLE:
        case FT_OP_BITBLT_STIPPLE_4B:
            ft_hle_bitblt_stipple(card, fp, false);
            fp = (fp + 16U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_STIPPLE:
        case FT_OP_ADD_STIPPLE_4B:
            ft_hle_bitblt_stipple(card, fp, true);
            fp = (fp + 16U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_DRAW_STRING:
        case FT_OP_DRAW_STRING_4B:
            ft_hle_draw_string(card, fp, false);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_STRING:
        case FT_OP_ADD_STRING_4B:
            ft_hle_draw_string(card, fp, true);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_DRAW_CIRCLE_OUTLINE_FOLDED:
            ft_hle_draw_circle(card, fp, true, false, false);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_DRAW_CIRCLE_OUTLINE_UNFOLDED:
            ft_hle_draw_circle(card, fp, false, false, false);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_DRAW_CIRCLE_FOLDED:
            ft_hle_draw_circle(card, fp, true, true, false);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_DRAW_CIRCLE_UNFOLDED:
            ft_hle_draw_circle(card, fp, false, true, false);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_CIRCLE_FOLDED:
            ft_hle_draw_circle(card, fp, true, true, true);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_CIRCLE_UNFOLDED:
            ft_hle_draw_circle(card, fp, false, true, true);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_CIRCLE_OUTLINE_FOLDED:
            ft_hle_draw_circle(card, fp, true, false, true);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_CIRCLE_OUTLINE_UNFOLDED:
            ft_hle_draw_circle(card, fp, false, false, true);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        default:
            /* Unhandled or uninitialized command word: flag cleanly & park */
            if (op != 0U) {
                ft_spad_set(card, FT_SPAD_ERROR_FLAG, op);
                ft_spad_set(card, FT_SPAD_ERROR_PC, fp);
            }
            ft_spad_set(card, FT_SPAD_FRAME_POINTER, fp);
            return;
        }
    }
}

/* ========================================================================== *
 * 5. VRAM Address Translation & MODE-0 DP/Fill Access                        *
 * ========================================================================== */

static uint32_t ft_vram_mode_read(const FrameThrowerCard *card, uint32_t mode_reg,
                                  uint32_t seg_w) {
    uint32_t addr_mode = mode_reg & FT_DMM_ADDR_MODE_MASK;
    uint32_t proc      = (mode_reg & FT_DMM_DP_PROCESS_BIT) ? 1U : 0U;
    bool     folded    = ft_is_folded(card, proc);

    switch (addr_mode) {
    case FT_ADDR_MODE_PIXEL:
        return ft_vram_read_pix32(card, seg_w);

    case FT_ADDR_MODE_8BIT:
    case FT_ADDR_MODE_8BIT_COMP: {
        uint32_t comp = (seg_w >> 22) & 3U;
        uint32_t widx = seg_w & UINT32_C(0x3FFFFF);
        uint32_t base = widx * 4U;
        if (folded) {
            uint32_t res = 0U;
            for (uint32_t k = 0U; k < 4U; k++) {
                uint32_t p = (base + k) & (FT_VRAM_PIXELS_32B - 1U);
                uint32_t byte = card->vram[p * 4U + comp];
                res |= (byte << (k * 8U));
            }
            return res;
        }
        /* Unfolded 8-bit: 4 consecutive pixels packed LE in a 32-bit word */
        uint32_t off = base & (FT_VRAM_PIXELS_8B - 4U);
        return ft_le32_read(&card->vram[off]);
    }

    case FT_ADDR_MODE_PLANE: {
        uint32_t plane = (seg_w >> 19) & 31U;
        uint32_t widx  = seg_w & UINT32_C(0x7FFFF);
        uint32_t base  = widx * 32U;
        uint32_t res   = 0U;
        if (folded || plane >= 8U) {
            uint32_t comp = plane >> 3;
            uint8_t  bit  = (uint8_t)(1U << (plane & 7U));
            for (uint32_t b = 0U; b < 32U; b++) {
                uint32_t p = (base + b) & (FT_VRAM_PIXELS_32B - 1U);
                if ((card->vram[p * 4U + comp] & bit) != 0U) {
                    res |= (UINT32_C(1) << b);
                }
            }
        } else {
            uint8_t bit = (uint8_t)(1U << plane);
            for (uint32_t b = 0U; b < 32U; b++) {
                uint32_t p = (base + b) & (FT_VRAM_PIXELS_8B - 1U);
                if ((card->vram[p] & bit) != 0U) {
                    res |= (UINT32_C(1) << b);
                }
            }
        }
        return res;
    }

    case FT_ADDR_MODE_16BIT:
    case FT_ADDR_MODE_16BIT_COMP: {
        uint32_t half = (seg_w >> 23) & 1U;
        uint32_t widx = seg_w & UINT32_C(0x7FFFFF);
        uint32_t base = widx * 2U;
        uint32_t res  = 0U;
        for (uint32_t k = 0U; k < 2U; k++) {
            uint32_t p = (base + k) & (FT_VRAM_PIXELS_32B - 1U);
            uint32_t lo = card->vram[p * 4U + half * 2U];
            uint32_t hi = card->vram[p * 4U + half * 2U + 1U];
            res |= ((lo | (hi << 8)) << (k * 16U));
        }
        return res;
    }

    case FT_ADDR_MODE_4BIT: {
        uint32_t grp  = (seg_w >> 21) & 7U;
        uint32_t widx = seg_w & UINT32_C(0x1FFFFF);
        uint32_t base = widx * 8U;
        uint32_t res  = 0U;
        uint32_t shift = (grp & 1U) * 4U;
        uint32_t comp  = grp >> 1;
        for (uint32_t k = 0U; k < 8U; k++) {
            uint8_t val = folded
                              ? card->vram[((base + k) & (FT_VRAM_PIXELS_32B - 1U)) * 4U + comp]
                              : card->vram[(base + k) & (FT_VRAM_PIXELS_8B - 1U)];
            res |= (((uint32_t)((val >> shift) & 0x0FU)) << (k * 4U));
        }
        return res;
    }

    case FT_ADDR_MODE_2BIT: {
        uint32_t grp   = (seg_w >> 20) & 15U;
        uint32_t widx  = seg_w & UINT32_C(0x0FFFFF);
        uint32_t base  = widx * 16U;
        uint32_t res   = 0U;
        uint32_t shift = (grp & 3U) * 2U;
        uint32_t comp  = grp >> 2;
        for (uint32_t k = 0U; k < 16U; k++) {
            uint8_t val = folded
                              ? card->vram[((base + k) & (FT_VRAM_PIXELS_32B - 1U)) * 4U + comp]
                              : card->vram[(base + k) & (FT_VRAM_PIXELS_8B - 1U)];
            res |= (((uint32_t)((val >> shift) & 0x03U)) << (k * 2U));
        }
        return res;
    }

    default:
        return 0U;
    }
}

static void ft_vram_mode_write(FrameThrowerCard *card, uint32_t mode_reg,
                               uint32_t seg_w, uint32_t val) {
    uint32_t addr_mode = mode_reg & FT_DMM_ADDR_MODE_MASK;
    uint32_t proc      = (mode_reg & FT_DMM_DP_PROCESS_BIT) ? 1U : 0U;
    bool     folded    = ft_is_folded(card, proc);
    uint8_t  alu4      = (uint8_t)(card->dp_alu[proc] & 0xFU);
    uint32_t pmask     = card->dp_plane_mask[proc];

    switch (addr_mode) {
    case FT_ADDR_MODE_PIXEL: {
        uint32_t p   = seg_w & (FT_VRAM_PIXELS_32B - 1U);
        uint32_t dst = ft_vram_read_pix32(card, p);
        uint32_t out = (dst & ~pmask) | (ft_alu4_eval(alu4, val, dst) & pmask);
        ft_vram_write_pix32(card, p, out);
        break;
    }

    case FT_ADDR_MODE_8BIT:
    case FT_ADDR_MODE_8BIT_COMP: {
        uint32_t comp  = (seg_w >> 22) & 3U;
        uint32_t widx  = seg_w & UINT32_C(0x3FFFFF);
        uint32_t base  = widx * 4U;
        uint32_t cmask = folded ? ((pmask >> (comp * 8U)) & 0xFFU) : (pmask & 0xFFU);
        for (uint32_t k = 0U; k < 4U; k++) {
            uint32_t s8 = (val >> (k * 8U)) & 0xFFU;
            if (folded) {
                uint32_t p   = (base + k) & (FT_VRAM_PIXELS_32B - 1U);
                uint32_t d8  = card->vram[p * 4U + comp];
                uint32_t out = (d8 & ~cmask) | (ft_alu4_eval(alu4, s8, d8) & cmask);
                card->vram[p * 4U + comp] = (uint8_t)out;
            } else {
                uint32_t p   = (base + k) & (FT_VRAM_PIXELS_8B - 1U);
                uint32_t d8  = card->vram[p];
                uint32_t out = (d8 & ~cmask) | (ft_alu4_eval(alu4, s8, d8) & cmask);
                card->vram[p] = (uint8_t)out;
            }
        }
        break;
    }

    case FT_ADDR_MODE_PLANE: {
        uint32_t plane = (seg_w >> 19) & 31U;
        if (((pmask >> plane) & 1U) == 0U) {
            break;
        }
        uint32_t widx = seg_w & UINT32_C(0x7FFFF);
        uint32_t base = widx * 32U;
        if (folded || plane >= 8U) {
            uint32_t comp = plane >> 3;
            uint8_t  bit  = (uint8_t)(1U << (plane & 7U));
            for (uint32_t b = 0U; b < 32U; b++) {
                uint32_t p   = (base + b) & (FT_VRAM_PIXELS_32B - 1U);
                uint32_t sb  = (val >> b) & 1U;
                uint32_t db  = (card->vram[p * 4U + comp] & bit) ? 1U : 0U;
                uint32_t ob  = ft_alu4_eval(alu4, sb, db) & 1U;
                if (ob != 0U) {
                    card->vram[p * 4U + comp] |= bit;
                } else {
                    card->vram[p * 4U + comp] &= (uint8_t)~bit;
                }
            }
        } else {
            uint8_t bit = (uint8_t)(1U << plane);
            for (uint32_t b = 0U; b < 32U; b++) {
                uint32_t p   = (base + b) & (FT_VRAM_PIXELS_8B - 1U);
                uint32_t sb  = (val >> b) & 1U;
                uint32_t db  = (card->vram[p] & bit) ? 1U : 0U;
                uint32_t ob  = ft_alu4_eval(alu4, sb, db) & 1U;
                if (ob != 0U) {
                    card->vram[p] |= bit;
                } else {
                    card->vram[p] &= (uint8_t)~bit;
                }
            }
        }
        break;
    }

    case FT_ADDR_MODE_16BIT:
    case FT_ADDR_MODE_16BIT_COMP: {
        uint32_t half  = (seg_w >> 23) & 1U;
        uint32_t widx  = seg_w & UINT32_C(0x7FFFFF);
        uint32_t base  = widx * 2U;
        uint32_t hmask = (pmask >> (half * 16U)) & 0xFFFFU;
        for (uint32_t k = 0U; k < 2U; k++) {
            uint32_t p   = (base + k) & (FT_VRAM_PIXELS_32B - 1U);
            uint32_t s16 = (val >> (k * 16U)) & 0xFFFFU;
            uint32_t d16 = (uint32_t)card->vram[p * 4U + half * 2U] |
                           ((uint32_t)card->vram[p * 4U + half * 2U + 1U] << 8);
            uint32_t out = (d16 & ~hmask) | (ft_alu4_eval(alu4, s16, d16) & hmask);
            card->vram[p * 4U + half * 2U]      = (uint8_t)(out & 0xFFU);
            card->vram[p * 4U + half * 2U + 1U] = (uint8_t)((out >> 8) & 0xFFU);
        }
        break;
    }

    case FT_ADDR_MODE_4BIT: {
        uint32_t grp   = (seg_w >> 21) & 7U;
        uint32_t widx  = seg_w & UINT32_C(0x1FFFFF);
        uint32_t base  = widx * 8U;
        uint32_t shift = (grp & 1U) * 4U;
        uint32_t comp  = grp >> 1;
        uint32_t nmask = (pmask >> (grp * 4U)) & 0x0FU;
        for (uint32_t k = 0U; k < 8U; k++) {
            uint32_t s4 = (val >> (k * 4U)) & 0x0FU;
            uint8_t *cell = folded
                                ? &card->vram[((base + k) & (FT_VRAM_PIXELS_32B - 1U)) * 4U + comp]
                                : &card->vram[(base + k) & (FT_VRAM_PIXELS_8B - 1U)];
            uint32_t d4  = (*cell >> shift) & 0x0FU;
            uint32_t out = (d4 & ~nmask) | (ft_alu4_eval(alu4, s4, d4) & nmask);
            *cell = (uint8_t)((*cell & ~(0x0FU << shift)) | (out << shift));
        }
        break;
    }

    case FT_ADDR_MODE_2BIT: {
        uint32_t grp   = (seg_w >> 20) & 15U;
        uint32_t widx  = seg_w & UINT32_C(0x0FFFFF);
        uint32_t base  = widx * 16U;
        uint32_t shift = (grp & 3U) * 2U;
        uint32_t comp  = grp >> 2;
        uint32_t gmask = (pmask >> (grp * 2U)) & 0x03U;
        for (uint32_t k = 0U; k < 16U; k++) {
            uint32_t s2 = (val >> (k * 2U)) & 0x03U;
            uint8_t *cell = folded
                                ? &card->vram[((base + k) & (FT_VRAM_PIXELS_32B - 1U)) * 4U + comp]
                                : &card->vram[(base + k) & (FT_VRAM_PIXELS_8B - 1U)];
            uint32_t d2  = (*cell >> shift) & 0x03U;
            uint32_t out = (d2 & ~gmask) | (ft_alu4_eval(alu4, s2, d2) & gmask);
            *cell = (uint8_t)((*cell & ~(0x03U << shift)) | (out << shift));
        }
        break;
    }

    default:
        return;
    }

    card->vram_writes++;
    card->dirty_seq++;
}

static bool ft_mode0_dp_read(const FrameThrowerCard *card, uint32_t seg_w, uint32_t *out) {
    if (seg_w < 16U) {
        uint32_t proc = seg_w >> 2;
        switch (seg_w & 3U) {
        case 0U: *out = card->dp_plane_mask[proc];  return true;
        case 1U: *out = card->dp_alu[proc];         return true;
        case 2U: *out = card->dp_fill_data_a[proc]; return true;
        case 3U: *out = card->dp_fill_data_b[proc]; return true;
        default: break;
        }
    }
    switch (seg_w) {
    case 16U: *out = card->dp_draw_inc8;   return true;
    case 20U: *out = card->dp_draw_inc16;  return true;
    case 22U: *out = card->dp_config;      return true;
    case 23U: *out = card->dp_draw_ctrl;   return true;
    case 24U: *out = card->dp_draw_data8;  return true;
    case 28U: *out = card->dp_draw_data16; return true;
    case 30U: *out = card->dp_src_shift;   return true;
    case 31U: *out = card->dp_mask_shift;  return true;
    default:
        if (seg_w < 64U) {
            *out = 0U;
            return true;
        }
        return false;
    }
}

static bool ft_mode0_dp_write(FrameThrowerCard *card, uint32_t seg_w, uint32_t val) {
    if (seg_w < 16U) {
        uint32_t proc = seg_w >> 2;
        switch (seg_w & 3U) {
        case 0U: card->dp_plane_mask[proc]  = val; return true;
        case 1U: card->dp_alu[proc]         = val; return true;
        case 2U: card->dp_fill_data_a[proc] = val; return true;
        case 3U: card->dp_fill_data_b[proc] = val; return true;
        default: break;
        }
    }
    switch (seg_w) {
    case 16U: card->dp_draw_inc8   = val; return true;
    case 20U: card->dp_draw_inc16  = val; return true;
    case 22U: card->dp_config      = val; return true;
    case 23U: card->dp_draw_ctrl   = val; return true;
    case 24U: card->dp_draw_data8  = val; return true;
    case 28U: card->dp_draw_data16 = val; return true;
    case 30U: card->dp_src_shift   = val; return true;
    case 31U: card->dp_mask_shift  = val; return true;
    default:
        break;
    }

    /* Hardware Fill-Mode VRAM write windows (+0x080000, +0x100000, +0x180000) */
    uint32_t fill_kind = 0U; /* 1=EXPAND, 2=MASK, 3=INVERSE */
    uint32_t widx = 0U;
    if (seg_w >= FT_MODE0_FILL_EXPAND_BASE &&
        seg_w < FT_MODE0_FILL_EXPAND_BASE + FT_MODE0_FILL_SIZE) {
        fill_kind = 1U;
        widx = seg_w - FT_MODE0_FILL_EXPAND_BASE;
    } else if (seg_w >= FT_MODE0_FILL_MASK_BASE &&
               seg_w < FT_MODE0_FILL_MASK_BASE + FT_MODE0_FILL_SIZE) {
        fill_kind = 2U;
        widx = seg_w - FT_MODE0_FILL_MASK_BASE;
    } else if (seg_w >= FT_MODE0_FILL_INVERSE_BASE &&
               seg_w < FT_MODE0_FILL_INVERSE_BASE + FT_MODE0_FILL_SIZE) {
        fill_kind = 3U;
        widx = seg_w - FT_MODE0_FILL_INVERSE_BASE;
    } else {
        return (seg_w < 64U);
    }

    uint32_t proc   = (card->display_mem_mode[0] & FT_DMM_DP_PROCESS_BIT) ? 1U : 0U;
    bool     folded = ft_is_folded(card, proc);
    uint8_t  alu4   = (uint8_t)(card->dp_alu[proc] & 0xFU);
    uint32_t pmask  = card->dp_plane_mask[proc];
    uint32_t col_a  = card->dp_fill_data_a[proc];
    uint32_t col_b  = card->dp_fill_data_b[proc];
    uint32_t base_p = widx * 32U;

    for (uint32_t b = 0U; b < 32U; b++) {
        uint32_t bit = (val >> b) & 1U;
        if (fill_kind == 2U && bit == 0U) {
            continue;
        }
        if (fill_kind == 3U && bit != 0U) {
            continue;
        }
        uint32_t src = (fill_kind == 1U) ? ((bit != 0U) ? col_a : col_b) : col_a;
        ft_hle_write_pix(card, folded, base_p + b, src, alu4, pmask, false);
    }
    card->vram_writes++;
    card->dirty_seq++;
    return true;
}

/* ========================================================================== *
 * 6. RAMDAC Indirect Protocol & Local/Global Device Register Access          *
 * ========================================================================== */

static uint32_t ft_ramdac_read_port(FrameThrowerCard *card, bool primary_port) {
    uint32_t addr = card->ramdac_addr & 0x3FFU;
    uint32_t out  = 0U;
    if ((card->main_control & FT_MC_RAMDAC_READ_ENA) != 0U) {
        if (primary_port) {
            out = card->ramdac_primary[addr];
        } else if (addr < FT_RAMDAC_ALT_ENTRIES) {
            out = card->ramdac_alt[addr];
        } else if (addr >= 0x100U && addr < 0x100U + FT_RAMDAC_OVL_ENTRIES) {
            out = card->ramdac_ovl[addr - 0x100U];
        } else if (addr >= 0x200U && addr < 0x200U + FT_RAMDAC_CTRL_ENTRIES) {
            out = card->ramdac_ctrl[addr - 0x200U];
        }
    }
    card->ramdac_addr = (addr + 1U) & 0x3FFU;
    return out;
}

static void ft_ramdac_write_port(FrameThrowerCard *card, bool primary_port, uint32_t val) {
    uint32_t addr = card->ramdac_addr & 0x3FFU;
    if (primary_port) {
        card->ramdac_primary[addr] = val;
    } else if (addr < FT_RAMDAC_ALT_ENTRIES) {
        card->ramdac_alt[addr] = val;
    } else if (addr >= 0x100U && addr < 0x100U + FT_RAMDAC_OVL_ENTRIES) {
        card->ramdac_ovl[addr - 0x100U] = val;
    } else if (addr >= 0x200U && addr < 0x200U + FT_RAMDAC_CTRL_ENTRIES) {
        uint32_t idx = addr - 0x200U;
        if (idx != 0U) { /* 0x200 ID-REG is read-only */
            card->ramdac_ctrl[idx] = val;
        }
    }
    card->ramdac_addr = (addr + 1U) & 0x3FFU;
    card->dirty_seq++;
}

static bool ft_dev_read_word(FrameThrowerCard *card, uint32_t dev_w, uint32_t *out) {
    /* 32 KW Scratchpad (0x00000..0x07FFF) */
    if (dev_w < FT_SPAD_WORDS) {
        *out = card->scratchpad[dev_w];
        return true;
    }

    /* ID-PROM (0x40000..0x4001F, 32 bytes in <7:0>) */
    if (dev_w >= FT_DEV_ID_PROM_BASE && dev_w < FT_DEV_ID_PROM_BASE + 32U) {
        *out = (uint32_t)k_photon_id_prom[dev_w - FT_DEV_ID_PROM_BASE];
        return true;
    }

    /* DISPLAY-MEMORY-MODE-0..7 (0x40200..0x40207) */
    if (dev_w >= FT_DEV_DISP_MEM_MODE_0 && dev_w < FT_DEV_DISP_MEM_MODE_0 + 8U) {
        *out = card->display_mem_mode[dev_w - FT_DEV_DISP_MEM_MODE_0];
        return true;
    }

    /* Dual-bank ASQ Microcode RAM (32 KW each) */
    if (dev_w >= FT_DEV_UCODE_BANK0_BASE &&
        dev_w < FT_DEV_UCODE_BANK0_BASE + FT_UCODE_WORDS) {
        *out = card->ucode_bank0[dev_w - FT_DEV_UCODE_BANK0_BASE];
        return true;
    }
    if (dev_w >= FT_DEV_UCODE_BANK1_BASE &&
        dev_w < FT_DEV_UCODE_BANK1_BASE + FT_UCODE_WORDS) {
        *out = card->ucode_bank1[dev_w - FT_DEV_UCODE_BANK1_BASE] & UINT32_C(0x00FFFFFF);
        return true;
    }

    switch (dev_w) {
    case FT_DEV_VMEBUS_INTERRUPT:
        *out = card->vme_interrupt;
        return true;
    case FT_DEV_DISP_MEM_CONFIG:
        *out = card->display_mem_config;
        return true;
    case FT_DEV_REFRESH_PERIOD:
        *out = card->refresh_period;
        return true;
    case FT_DEV_REFRESH_COUNT:
        *out = card->refresh_count;
        return true;
    case FT_DEV_ASQ_COMM:
        *out = card->asq_comm;
        return true;
    case FT_DEV_ASQ_REVISION:
        *out = UINT32_C(0x00000002); /* ASQ Rev 2 */
        return true;
    case FT_DEV_MAIN_CONTROL:
        /* Ensure RO status bits reflect single-board Photon Rev 2:
         * BABY-BACKPLANE=0, INTERBOARD-FIFO-FULL_N=1 (not full). */
        *out = (card->main_control & ~FT_MC_BABY_BACKPLANE) | FT_MC_INTERBOARD_FIFO_FULL_N;
        return true;
    case FT_DEV_FRAMEGRABBER_CTRL:
        *out = card->framegrabber_ctrl;
        return true;
    case FT_DEV_INTERBOARD_CTRL:
        *out = card->interboard_ctrl;
        return true;
    case FT_DEV_RAMDAC_CTRL_0: {
        uint32_t lo = card->ramdac_addr & 0xFFU;
        *out = lo | (lo << 8) | (lo << 16) | (lo << 24);
        return true;
    }
    case FT_DEV_RAMDAC_CTRL_1: {
        uint32_t hi = (card->ramdac_addr >> 8) & 0x03U;
        *out = hi | (hi << 8) | (hi << 16) | (hi << 24);
        return true;
    }
    case FT_DEV_RAMDAC_CTRL_2:
        *out = ft_ramdac_read_port(card, false);
        return true;
    case FT_DEV_RAMDAC_CTRL_3:
        *out = ft_ramdac_read_port(card, true);
        return true;
    case FT_DEV_PAN:
        *out = card->pan;
        return true;
    case FT_DEV_ZOOM:
        *out = card->zoom;
        return true;
    case FT_DEV_VDP_CONTROL_2:
        *out = card->vdp_ctrl2;
        return true;
    case FT_DEV_VDP_CONTROL_3:
        *out = card->vdp_ctrl3;
        return true;
    case FT_DEV_LINE_START_0:
        *out = card->line_start_0;
        return true;
    case FT_DEV_LINE_START_1:
        *out = card->line_start_1;
        return true;
    case FT_DEV_LINE_LENGTH_0:
        *out = card->line_length_0;
        return true;
    case FT_DEV_LINE_LENGTH_1:
        *out = card->line_length_1;
        return true;
    case FT_DEV_VIDEO_BACKTIMING:
        *out = card->video_backtiming;
        return true;
    case FT_DEV_VIDEO_CONFIG:
        /* SYNC-PRESENT=1, CLOCK-ERROR=0 */
        *out = (card->video_config | FT_VC_SYNC_PRESENT) & ~FT_VC_CLOCK_ERROR;
        return true;
    case FT_DEV_DEBUG_MEMORY:
        *out = card->debug_memory;
        return true;
    case FT_DEV_FPU_CONTROL:
        *out = card->fpu_control;
        return true;
    default:
        /* Unassigned register words inside local control block read 0 */
        if (dev_w >= FT_DEV_ID_PROM_BASE && dev_w < FT_DEV_UCODE_BANK0_BASE) {
            *out = 0U;
            return true;
        }
        return false;
    }
}

static bool ft_dev_write_word(FrameThrowerCard *card, uint32_t dev_w, uint32_t val) {
    /* 32 KW Scratchpad (0x00000..0x07FFF) */
    if (dev_w < FT_SPAD_WORDS) {
        card->scratchpad[dev_w] = val;
        if (dev_w >= FT_SPAD_BIT_QUEUE && dev_w < FT_SPAD_VERTICAL_QUEUE) {
            card->dirty_seq++;
        } else if (dev_w == FT_SPAD_BIT_FRAME_POINTER) {
            card->dirty_seq++;
        }
        /* Doorbell: host activates command by writing opcode into *FRAME-POINTER* */
        if (ft_asq_is_running(card) &&
            dev_w == (ft_spad_get(card, FT_SPAD_FRAME_POINTER) & (FT_SPAD_WORDS - 1U)) &&
            val != FT_OP_EXECUTE_WAIT) {
            ft_drain_main_queue(card, false);
        }
        return true;
    }

    /* ID-PROM is read-only */
    if (dev_w >= FT_DEV_ID_PROM_BASE && dev_w < FT_DEV_ID_PROM_BASE + 32U) {
        return true;
    }

    /* DISPLAY-MEMORY-MODE-0..7 (0x40200..0x40207) */
    if (dev_w >= FT_DEV_DISP_MEM_MODE_0 && dev_w < FT_DEV_DISP_MEM_MODE_0 + 8U) {
        card->display_mem_mode[dev_w - FT_DEV_DISP_MEM_MODE_0] = val;
        card->dirty_seq++;
        return true;
    }

    /* Dual-bank ASQ Microcode RAM (32 KW each) */
    if (dev_w >= FT_DEV_UCODE_BANK0_BASE &&
        dev_w < FT_DEV_UCODE_BANK0_BASE + FT_UCODE_WORDS) {
        card->ucode_bank0[dev_w - FT_DEV_UCODE_BANK0_BASE] = val;
        return true;
    }
    if (dev_w >= FT_DEV_UCODE_BANK1_BASE &&
        dev_w < FT_DEV_UCODE_BANK1_BASE + FT_UCODE_WORDS) {
        card->ucode_bank1[dev_w - FT_DEV_UCODE_BANK1_BASE] = val & UINT32_C(0x00FFFFFF);
        return true;
    }

    switch (dev_w) {
    case FT_DEV_VMEBUS_INTERRUPT: {
        card->vme_interrupt = val & 0xFFU;
        uint8_t lvl = (uint8_t)((val >> 5) & 0x07U);
        uint8_t vid = (uint8_t)(val & 0x1FU);
        card->irq_level = lvl;
        if (lvl != 0U) {
            uint8_t vec = (uint8_t)(0x80U | vid);
            if (vec != (uint8_t)VME_RESERVED_SLAVE_VECTOR) {
                card->irq_vector = vec;
            }
        } else {
            card->irq_pending = false;
        }
        ft_notify_irq_change(card);
        return true;
    }
    case FT_DEV_DISP_MEM_CONFIG:
        card->display_mem_config = val;
        return true;
    case FT_DEV_REFRESH_PERIOD:
        card->refresh_period = val & 0xFFFFU;
        return true;
    case FT_DEV_REFRESH_COUNT:
    case FT_DEV_ASQ_COMM:
    case FT_DEV_ASQ_REVISION:
        return true; /* Read-only */

    case FT_DEV_MAIN_CONTROL: {
        uint32_t prev = card->main_control;
        bool was_running = ft_asq_is_running(card);
        card->main_control = (val & ~FT_MC_BABY_BACKPLANE) | FT_MC_INTERBOARD_FIFO_FULL_N;

        /* Active-low ASQ-RESET pulse resets queue pointers to authentic defaults */
        if ((prev & FT_MC_ASQ_RESET_N) != 0U && (card->main_control & FT_MC_ASQ_RESET_N) == 0U) {
            card->vsync_wait_pending = false;
            ft_spad_set(card, FT_SPAD_ERROR_FLAG, 0U);
            ft_spad_set(card, FT_SPAD_ERROR_PC, 0U);
        }

        /* Software host interrupt edge (bit 19) */
        if ((prev & FT_MC_INTERRUPT) == 0U && (card->main_control & FT_MC_INTERRUPT) != 0U &&
            card->irq_level != 0U) {
            card->irq_pending = true;
            ft_notify_irq_change(card);
        }

        /* Transition into ASQ running state: initialize pointers & drain queue */
        if (!was_running && ft_asq_is_running(card)) {
            uint32_t fp = ft_spad_get(card, FT_SPAD_FRAME_POINTER);
            if (fp < FT_SPAD_MAIN_QUEUE || fp > FT_SPAD_MAIN_QUEUE_END) {
                ft_spad_set(card, FT_SPAD_FRAME_POINTER, FT_SPAD_MAIN_QUEUE);
            }
            if (ft_spad_get(card, FT_SPAD_VERTICAL_FP) == 0U) {
                ft_spad_set(card, FT_SPAD_VERTICAL_FP, FT_SPAD_VERTICAL_QUEUE);
            }
            if (ft_spad_get(card, FT_SPAD_BIT_FRAME_POINTER) == 0U &&
                ft_spad_get(card, FT_SPAD_BIT_QUEUE) != 0U) {
                ft_spad_set(card, FT_SPAD_BIT_FRAME_POINTER, FT_SPAD_BIT_QUEUE);
            }
            ft_drain_main_queue(card, false);
        }
        return true;
    }

    case FT_DEV_FRAMEGRABBER_CTRL:
        card->framegrabber_ctrl = val;
        return true;
    case FT_DEV_INTERBOARD_CTRL:
        card->interboard_ctrl = val;
        return true;
    case FT_DEV_RAMDAC_CTRL_0:
        card->ramdac_addr = (card->ramdac_addr & 0x300U) | (val & 0xFFU);
        return true;
    case FT_DEV_RAMDAC_CTRL_1:
        card->ramdac_addr = (card->ramdac_addr & 0x0FFU) | ((val & 0x03U) << 8);
        return true;
    case FT_DEV_RAMDAC_CTRL_2:
        ft_ramdac_write_port(card, false, val);
        return true;
    case FT_DEV_RAMDAC_CTRL_3:
        ft_ramdac_write_port(card, true, val);
        return true;
    case FT_DEV_PAN:
        card->pan = val & 0x1FU;
        card->dirty_seq++;
        return true;
    case FT_DEV_ZOOM:
        card->zoom = val & 0xFFU;
        card->dirty_seq++;
        return true;
    case FT_DEV_VDP_CONTROL_2:
        card->vdp_ctrl2 = val & 0xFFU;
        card->dirty_seq++;
        return true;
    case FT_DEV_VDP_CONTROL_3:
        card->vdp_ctrl3 = val & 0xFFU;
        card->dirty_seq++;
        return true;
    case FT_DEV_LINE_START_0:
        card->line_start_0 = val & 0xFFU;
        card->dirty_seq++;
        return true;
    case FT_DEV_LINE_START_1:
        card->line_start_1 = val & 0xFFU;
        card->dirty_seq++;
        return true;
    case FT_DEV_LINE_LENGTH_0:
        card->line_length_0 = val & 0xFFU;
        card->dirty_seq++;
        return true;
    case FT_DEV_LINE_LENGTH_1:
        card->line_length_1 = val & 0xFFU;
        card->dirty_seq++;
        return true;
    case FT_DEV_VIDEO_BACKTIMING:
        card->video_backtiming = val;
        return true;
    case FT_DEV_VIDEO_CONFIG: {
        /* Preserve RO status bits <29:24>, update writable control bits <23:0> */
        uint32_t ro = card->video_config & UINT32_C(0x3F000000);
        card->video_config = ro | (val & UINT32_C(0x00FFFFFF));
        card->video_config |= FT_VC_SYNC_PRESENT;
        card->video_config &= ~FT_VC_CLOCK_ERROR;
        return true;
    }
    case FT_DEV_DEBUG_MEMORY:
        card->debug_memory = val;
        return true;
    case FT_DEV_FPU_CONTROL:
        card->fpu_control = val;
        return true;
    default:
        if (dev_w >= FT_DEV_ID_PROM_BASE && dev_w < FT_DEV_UCODE_BANK0_BASE) {
            return true;
        }
        return false;
    }
}

/* ========================================================================== *
 * 7. Full 512 MiB VME Window Dispatch (Segments 0..7, Slots 0..7, Global)    *
 * ========================================================================== */

static bool ft_read_word32(FrameThrowerCard *card, uint32_t word_off, uint32_t *out) {
    uint32_t seg   = (word_off >> 24) & 7U;
    uint32_t seg_w = word_off & UINT32_C(0x00FFFFFF);

    if (seg == 0U) {
        /* Local device space: 0x00800000..0x00FFFFFF (slots 0..7) */
        if (seg_w >= FT_WORD_LOCAL_SLOT0_BASE) {
            uint32_t slot = (seg_w >> 20) & 7U;
            if (slot != 0U) {
                /* Single-board Photon: slots 1..7 return VME BERR so probe finds 1 board */
                return false;
            }
            return ft_dev_read_word(card, seg_w & UINT32_C(0x000FFFFF), out);
        }
        /* Global broadcast space: 0x00700000..0x007FFFFF */
        if (seg_w >= FT_WORD_GLOBAL_BASE) {
            if ((card->main_control & FT_MC_GLOBAL_READ_ENA) == 0U) {
                return false;
            }
            return ft_dev_read_word(card, seg_w & UINT32_C(0x000FFFFF), out);
        }
        /* Segment-0 display/DP space: 0x00000000..0x006FFFFF */
        uint32_t m0 = card->display_mem_mode[0];
        if ((m0 & FT_DMM_FILL_DP_ACCESS_BIT) != 0U) {
            return ft_mode0_dp_read(card, seg_w, out);
        }
        if ((m0 & FT_DMM_MODE_ENABLE_BIT) == 0U) {
            return false;
        }
        *out = ft_vram_mode_read(card, m0, seg_w);
        return true;
    }

    /* Segments 1..7: controlled by DISPLAY-MEMORY-MODE-1..7 */
    uint32_t m = card->display_mem_mode[seg];
    if ((m & FT_DMM_MODE_ENABLE_BIT) == 0U) {
        return false;
    }
    *out = ft_vram_mode_read(card, m, seg_w);
    return true;
}

static bool ft_write_word32(FrameThrowerCard *card, uint32_t word_off, uint32_t val) {
    uint32_t seg   = (word_off >> 24) & 7U;
    uint32_t seg_w = word_off & UINT32_C(0x00FFFFFF);

    if (seg == 0U) {
        /* Local device space: 0x00800000..0x00FFFFFF (slots 0..7) */
        if (seg_w >= FT_WORD_LOCAL_SLOT0_BASE) {
            uint32_t slot = (seg_w >> 20) & 7U;
            if (slot != 0U) {
                return false;
            }
            return ft_dev_write_word(card, seg_w & UINT32_C(0x000FFFFF), val);
        }
        /* Global broadcast space: 0x00700000..0x007FFFFF */
        if (seg_w >= FT_WORD_GLOBAL_BASE) {
            if ((card->main_control & FT_MC_GLOBAL_ACCESS_ENA) == 0U) {
                return false;
            }
            return ft_dev_write_word(card, seg_w & UINT32_C(0x000FFFFF), val);
        }
        /* Segment-0 display/DP space: 0x00000000..0x006FFFFF */
        uint32_t m0 = card->display_mem_mode[0];
        if ((m0 & FT_DMM_FILL_DP_ACCESS_BIT) != 0U) {
            return ft_mode0_dp_write(card, seg_w, val);
        }
        if ((m0 & FT_DMM_MODE_ENABLE_BIT) == 0U) {
            return false;
        }
        ft_vram_mode_write(card, m0, seg_w, val);
        return true;
    }

    /* Segments 1..7 */
    uint32_t m = card->display_mem_mode[seg];
    if ((m & FT_DMM_MODE_ENABLE_BIT) == 0U) {
        return false;
    }
    ft_vram_mode_write(card, m, seg_w, val);
    return true;
}

static bool ft_vme_read(void *ctx, uint32_t vme_addr, uint8_t size, uint8_t amod, uint32_t *out) {
    (void)amod;
    FrameThrowerCard *card = (FrameThrowerCard *)ctx;
    if (card == NULL || out == NULL) {
        return false;
    }
    if (vme_addr < card->base_addr) {
        return false;
    }
    uint32_t rel = vme_addr - card->base_addr;
    if (rel >= VME_FRAMETHROWER_WINDOW_SIZE) {
        return false;
    }

    uint32_t word_off = rel >> 2;
    uint32_t word_val = 0U;
    if (!ft_read_word32(card, word_off, &word_val)) {
        return false;
    }

    if (size == 4U) {
        *out = word_val;
        return true;
    }
    if (size == 1U || size == 2U) {
        uint32_t lane  = rel & 3U;
        uint32_t shift = ((lane + (uint32_t)size) <= 4U)
                             ? (8U * (4U - (uint32_t)size - lane))
                             : 0U;
        uint32_t mask  = (UINT32_C(1) << ((uint32_t)size * 8U)) - 1U;
        *out = (word_val >> shift) & mask;
        return true;
    }
    return false;
}

static bool ft_vme_write(void *ctx, uint32_t vme_addr, uint8_t size, uint8_t amod, uint32_t val) {
    (void)amod;
    FrameThrowerCard *card = (FrameThrowerCard *)ctx;
    if (card == NULL) {
        return false;
    }
    if (vme_addr < card->base_addr) {
        return false;
    }
    uint32_t rel = vme_addr - card->base_addr;
    if (rel >= VME_FRAMETHROWER_WINDOW_SIZE) {
        return false;
    }

    uint32_t word_off = rel >> 2;
    if (size == 4U) {
        return ft_write_word32(card, word_off, val);
    }
    if (size == 1U || size == 2U) {
        uint32_t cur = 0U;
        if (!ft_read_word32(card, word_off, &cur)) {
            return false;
        }
        uint32_t lane  = rel & 3U;
        uint32_t shift = ((lane + (uint32_t)size) <= 4U)
                             ? (8U * (4U - (uint32_t)size - lane))
                             : 0U;
        uint32_t mask  = (UINT32_C(1) << ((uint32_t)size * 8U)) - 1U;
        uint32_t merged = (cur & ~(mask << shift)) | ((val & mask) << shift);
        return ft_write_word32(card, word_off, merged);
    }
    return false;
}

/* ========================================================================== *
 * 8. 60 Hz VBLANK Timer, VME IRQ/IACK, Reset & Destroy                       *
 * ========================================================================== */

static void ft_tick(void *ctx, uint64_t delta_us) {
    FrameThrowerCard *card = (FrameThrowerCard *)ctx;
    if (card == NULL || delta_us == 0U) {
        return;
    }

    card->refresh_count = (card->refresh_count + (uint32_t)(delta_us & 0xFFFFU)) & 0xFFFFU;
    card->vblank_accum_us += delta_us;

    bool vblank_rose = false;
    while (card->vblank_accum_us >= FT_VBLANK_PERIOD_US) {
        card->vblank_accum_us -= FT_VBLANK_PERIOD_US;
        card->vblank_count++;
        vblank_rose = true;
        /* Toggle EVEN/ODD-FIELD on every vertical frame */
        card->video_config ^= FT_VC_EVEN_FIELD;
    }

    bool in_vblank = (card->vblank_accum_us < FT_VBLANK_ACTIVE_US);
    if (in_vblank) {
        card->video_config |= (FT_VC_VERTICAL | FT_VC_FRAME_RESET);
    } else {
        card->video_config &= ~(FT_VC_VERTICAL | FT_VC_FRAME_RESET);
    }

    if (vblank_rose) {
        if (card->irq_level != 0U) {
            card->irq_pending = true;
            ft_notify_irq_change(card);
        }
        if (card->vsync_wait_pending && ft_asq_is_running(card)) {
            ft_drain_main_queue(card, true);
        }
    }
    card->prev_vertical = in_vblank;
}

static uint8_t ft_pending_irq_mask(const void *ctx) {
    const FrameThrowerCard *card = (const FrameThrowerCard *)ctx;
    if (card == NULL || !card->irq_pending || card->irq_level == 0U || card->irq_level > 7U) {
        return 0U;
    }
    return (uint8_t)(1U << (card->irq_level - 1U));
}

static bool ft_ack_irq(void *ctx, uint8_t level, uint8_t *out_vector) {
    FrameThrowerCard *card = (FrameThrowerCard *)ctx;
    if (card == NULL || out_vector == NULL || !card->irq_pending) {
        return false;
    }
    if (level != card->irq_level || card->irq_vector == (uint8_t)VME_RESERVED_SLAVE_VECTOR) {
        return false;
    }
    *out_vector = card->irq_vector;
    card->irq_pending = false;
    ft_notify_irq_change(card);
    return true;
}

static void ft_reset(void *ctx) {
    FrameThrowerCard *card = (FrameThrowerCard *)ctx;
    if (card == NULL) {
        return;
    }

    card->vme_interrupt      = 0U; /* IRQ disabled until programmed by driver */
    memset(card->display_mem_mode, 0, sizeof(card->display_mem_mode));
    if (card->ccu_primary) {
        /* CCU primary console default: segment 0 enabled in 1-bit PLANE mode (0x10B) */
        card->display_mem_mode[0] = FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PLANE;
    }
    card->display_mem_config = UINT32_C(0x00000001);
    card->refresh_period     = 371U;
    card->refresh_count      = 0U;
    card->asq_comm           = 0U;
    /* Power-on MAIN-CONTROL: DP-ENABLE=1, MEM-RESET_N=1, ASQ-RESET_N=1,
     * GLOBAL-ACCESS-ENA=1, GLOBAL-READ-ENA=1, INTERBOARD-FIFO-FULL_N=1, RUN=0 */
    card->main_control       = FT_MC_DP_ENABLE | FT_MC_MEM_RESET_N |
                               FT_MC_ASQ_RESET_N | FT_MC_GLOBAL_ACCESS_ENA |
                               FT_MC_GLOBAL_READ_ENA | FT_MC_INTERBOARD_FIFO_FULL_N;
    card->framegrabber_ctrl  = 0U;
    card->interboard_ctrl    = 0U;
    card->ramdac_addr        = 0U;
    card->pan                = 0U;
    card->zoom               = 0U;
    card->vdp_ctrl2          = 0U;
    card->vdp_ctrl3          = 0U;
    card->line_start_0       = 0U;
    card->line_start_1       = 0U;
    card->line_length_0      = (uint32_t)(((card->width >> 2) - 2U) & 0xFFU);
    card->line_length_1      = (uint32_t)((((card->width >> 2) - 2U) >> 8) & 0xFFU);
    card->video_backtiming   = 0U;
    card->video_config       = FT_VC_RESET_VIDEO_N | FT_VC_SYNC_PRESENT;
    card->debug_memory       = 0U;
    card->fpu_control        = 0U;

    for (uint32_t i = 0U; i < 4U; i++) {
        card->dp_plane_mask[i]  = UINT32_C(0xFFFFFFFF);
        card->dp_alu[i]         = UINT32_C(0x00000055); /* 3-ARG-ALU(TV:ALU-SETA) */
        card->dp_fill_data_a[i] = UINT32_C(0xFFFFFFFF);
        card->dp_fill_data_b[i] = UINT32_C(0x00000000);
    }
    card->dp_draw_inc8   = 1U;
    card->dp_draw_inc16  = 1U;
    card->dp_config      = UINT32_C(0x00000040); /* 8-DPS */
    card->dp_draw_ctrl   = 0U;
    card->dp_draw_data8  = 0U;
    card->dp_draw_data16 = 0U;
    card->dp_src_shift   = 0U;
    card->dp_mask_shift  = 0U;

    ft_init_default_ramdac(card);

    card->vblank_accum_us    = 0U;
    card->vblank_count       = 0U;
    card->vram_writes        = 0U;
    card->hle_cmds_executed  = 0U;
    card->irq_level          = 0U;
    card->irq_vector         = VME_FRAMETHROWER_DEFAULT_IRQ_VECTOR;
    card->irq_pending        = false;
    card->vsync_wait_pending = false;
    card->prev_vertical      = false;

    if (card->scratchpad != NULL) {
        memset(card->scratchpad, 0, (size_t)FT_SPAD_WORDS * sizeof(uint32_t));
        card->scratchpad[FT_SPAD_FRAME_POINTER] = FT_SPAD_MAIN_QUEUE;
        card->scratchpad[FT_SPAD_VERTICAL_FP]   = FT_SPAD_VERTICAL_QUEUE;
        card->scratchpad[FT_SPAD_MAIN_QUEUE]    = FT_OP_EXECUTE_WAIT;
    }
    if (card->ucode_bank0 != NULL) {
        memset(card->ucode_bank0, 0, (size_t)FT_UCODE_WORDS * sizeof(uint32_t));
    }
    if (card->ucode_bank1 != NULL) {
        memset(card->ucode_bank1, 0, (size_t)FT_UCODE_WORDS * sizeof(uint32_t));
    }
    if (card->vram != NULL) {
        memset(card->vram, 0, FT_VRAM_BYTES);
    }

    card->dirty_seq++;
    ft_notify_irq_change(card);
}

static void ft_destroy(void *ctx) {
    FrameThrowerCard *card = (FrameThrowerCard *)ctx;
    if (card == NULL) {
        return;
    }
    free(card->scratchpad);
    free(card->ucode_bank0);
    free(card->ucode_bank1);
    free(card->vram);
    free(card);
}

/* ========================================================================== *
 * 9. Milestones 4a & 4b: BIT VIDEO-BLOCK & CCU Console Scanout (ARGB8888)    *
 * ========================================================================== */

static inline uint32_t ft_dac_pack_argb(uint32_t dac_word) {
    /* RAMDAC stores {A<31:24>, B<23:16>, G<15:8>, R<7:0>};
     * VmeDisplayInfo / SDL_PIXELFORMAT_ARGB8888 expects 0xFFRRGGBB. */
    uint32_t r = dac_word & 0xFFU;
    uint32_t g = (dac_word >> 8) & 0xFFU;
    uint32_t b = (dac_word >> 16) & 0xFFU;
    return UINT32_C(0xFF000000) | (r << 16) | (g << 8) | b;
}

static inline uint32_t ft_shade_pixel_32(const FrameThrowerCard *card, uint32_t px,
                                         uint32_t vdp2, uint32_t vdp3) {
    uint32_t cmap_seg = (vdp2 & FT_VDP2_COLOR_MAP_MASK) << 8;
    uint32_t ovl_mode = (vdp2 & FT_VDP2_OVERLAY_MASK) >> FT_VDP2_OVERLAY_SHIFT;
    bool     alt_map  = ((vdp2 & FT_VDP2_ALT_MAP) != 0U);
    bool     alt_rep  = ((vdp2 & FT_VDP2_ALT_REPLACEMENT) != 0U);
    uint8_t  rmask_r  = (uint8_t)(card->ramdac_ctrl[4] & 0xFFU);
    uint8_t  rmask_g  = (uint8_t)((card->ramdac_ctrl[4] >> 8) & 0xFFU);
    uint8_t  rmask_b  = (uint8_t)((card->ramdac_ctrl[4] >> 16) & 0xFFU);
    uint8_t  ovl_mask = (uint8_t)(card->ramdac_ctrl[8] & 0x1FU);

    uint8_t r_idx = (uint8_t)(px & rmask_r);
    uint8_t g_idx = (uint8_t)((px >> 8) & rmask_g);
    uint8_t b_idx = (uint8_t)((px >> 16) & rmask_b);
    uint8_t alpha = (uint8_t)((px >> 24) & 0xFFU);

    uint32_t rr, gg, bb;
    if (alt_map) {
        rr = card->ramdac_alt[r_idx] & 0xFFU;
        gg = (card->ramdac_alt[g_idx] >> 8) & 0xFFU;
        bb = (card->ramdac_alt[b_idx] >> 16) & 0xFFU;
    } else {
        rr = card->ramdac_primary[cmap_seg + r_idx] & 0xFFU;
        gg = (card->ramdac_primary[cmap_seg + g_idx] >> 8) & 0xFFU;
        bb = (card->ramdac_primary[cmap_seg + b_idx] >> 16) & 0xFFU;
    }

    if (ovl_mode == 1U || ovl_mode == 2U) {
        /* 24-bit transparent overlay: extract 2-bit overlay index from alpha */
        uint8_t ov = (ovl_mode == 1U) ? (uint8_t)((alpha >> 6) & 0x03U)
                                      : (uint8_t)((alpha >> 4) & 0x03U);
        ov &= ovl_mask;
        if (ov != 0U) {
            uint32_t ow = card->ramdac_ovl[ov];
            rr = ow & 0xFFU;
            gg = (ow >> 8) & 0xFFU;
            bb = (ow >> 16) & 0xFFU;
        }
    } else if (ovl_mode == 3U || alt_rep) {
        /* 24-bit replacement overlay: replace selected RGB channels using alpha
         * when alpha matches REPLACE-WHEN (NONZERO vs ZERO) */
        bool cond = ((vdp3 & FT_VDP3_REPLACE_NONZERO) != 0U) ? (alpha != 0U) : (alpha == 0U);
        if (cond) {
            uint32_t rep = alt_rep ? card->ramdac_alt[alpha]
                                   : card->ramdac_primary[cmap_seg + alpha];
            if ((vdp3 & FT_VDP3_OVL_RED) != 0U) {
                rr = rep & 0xFFU;
            }
            if ((vdp3 & FT_VDP3_OVL_GREEN) != 0U) {
                gg = (rep >> 8) & 0xFFU;
            }
            if ((vdp3 & FT_VDP3_OVL_BLUE) != 0U) {
                bb = (rep >> 16) & 0xFFU;
            }
        }
    }

    return UINT32_C(0xFF000000) | (rr << 16) | (gg << 8) | bb;
}

static inline uint32_t ft_shade_pixel_8(const FrameThrowerCard *card, uint8_t px, uint32_t vdp2) {
    uint8_t  rmask    = (uint8_t)(card->ramdac_ctrl[4] & 0xFFU);
    uint8_t  idx      = (uint8_t)(px & rmask);
    uint32_t cmap_seg = (vdp2 & FT_VDP2_COLOR_MAP_MASK) << 8;
    uint32_t dac_word = ((vdp2 & FT_VDP2_ALT_MAP) != 0U)
                            ? card->ramdac_alt[idx]
                            : card->ramdac_primary[cmap_seg + idx];
    return ft_dac_pack_argb(dac_word);
}

static bool ft_has_valid_bit(const FrameThrowerCard *card, uint32_t *out_bp) {
    uint32_t bp = ft_spad_get(card, FT_SPAD_BIT_FRAME_POINTER) & (FT_SPAD_WORDS - 1U);
    if (bp == 0U || bp + 10U > FT_SPAD_WORDS) {
        return false;
    }
    uint32_t nlines = ft_spad_get(card, bp + 8U);
    uint32_t next   = ft_spad_get(card, bp + 9U) & (FT_SPAD_WORDS - 1U);
    if (nlines == 0U || nlines > 4096U || next < FT_SPAD_BIT_QUEUE || next >= FT_SPAD_VERTICAL_QUEUE) {
        return false;
    }
    if (out_bp != NULL) {
        *out_bp = bp;
    }
    return true;
}

static bool ft_is_ccu_1bit_mode(const FrameThrowerCard *card) {
    uint32_t m0 = card->display_mem_mode[0];
    bool plane_mode0 = ((m0 & FT_DMM_MODE_ENABLE_BIT) != 0U) &&
                       ((m0 & FT_DMM_FILL_DP_ACCESS_BIT) == 0U) &&
                       ((m0 & FT_DMM_ADDR_MODE_MASK) == FT_ADDR_MODE_PLANE);
    bool mask_1bit = ((card->ramdac_ctrl[4] & 0xFFU) == 0x01U);
    return (plane_mode0 && mask_1bit);
}

static uint32_t ft_active_bpp(const FrameThrowerCard *card) {
    uint32_t bp = 0U;
    if (ft_has_valid_bit(card, &bp)) {
        uint32_t map_mode = ft_spad_get(card, bp + 7U);
        if ((map_mode & FT_VDP2_FOLDED_MODE) != 0U) {
            return 32U;
        }
        return ft_is_ccu_1bit_mode(card) ? 1U : 8U;
    }
    if (ft_is_folded(card, 0U)) {
        return 32U;
    }
    if (ft_is_ccu_1bit_mode(card)) {
        return 1U;
    }
    return 8U;
}

static bool ft_get_display_info(const void *ctx, uint32_t head_idx, VmeDisplayInfo *out) {
    const FrameThrowerCard *card = (const FrameThrowerCard *)ctx;
    if (card == NULL || out == NULL || head_idx != 0U) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->active    = true;
    out->width     = card->width;
    out->height    = card->height;
    out->bpp       = ft_active_bpp(card);
    out->dirty_seq = card->dirty_seq;
    if (card->ccu_primary) {
        memcpy(out->label, "FrameThrower (CCU)", 19U);
    } else {
        memcpy(out->label, "Symbolics FrameThrower", 23U);
    }
    return true;
}

static void ft_render_bit_blocks(const FrameThrowerCard *card, uint32_t start_bp,
                                 uint32_t *rgba_out) {
    uint32_t w = card->width;
    uint32_t h = card->height;
    uint32_t y_out = 0U;
    uint32_t bp = start_bp;
    bool     quad_px_clk = (((card->video_config >> 8) & 3U) == 3U);

    for (uint32_t blk = 0U; blk < 64U && y_out < h; blk++) {
        if (bp + 10U > FT_SPAD_WORDS) {
            break;
        }
        uint32_t vid_addr = ft_spad_get(card, bp + 0U);
        uint32_t vid_inc  = ft_spad_get(card, bp + 1U);
        int32_t  lstart   = (int32_t)ft_spad_get(card, bp + 3U);
        uint32_t pan_x    = ft_spad_get(card, bp + 4U) & 0x1FU;
        uint32_t x_zoom   = (ft_spad_get(card, bp + 5U) & 0xFFU) + 1U;
        uint32_t y_zoom_r = ft_spad_get(card, bp + 6U);
        uint32_t map_mode = ft_spad_get(card, bp + 7U);
        uint32_t nlines   = ft_spad_get(card, bp + 8U);
        uint32_t next_bp  = ft_spad_get(card, bp + 9U) & (FT_SPAD_WORDS - 1U);

        uint32_t vdp2   = map_mode & 0xFFU;
        uint32_t vdp3   = (map_mode >> 8) & 0x0FU;
        bool     folded = ((vdp2 & FT_VDP2_FOLDED_MODE) != 0U) && !ft_is_ccu_1bit_mode(card);

        /* Account for quadrupled-pixel-frequency (e.g. i328-framethrower.sync Y-ZOOM=2 -> 1x) */
        uint32_t y_zoom = y_zoom_r;
        if (quad_px_clk && y_zoom >= 2U) {
            y_zoom >>= 1;
        }
        if (y_zoom == 0U) {
            y_zoom = 1U;
        }

        /* Convert BIT pixel-group units to pixel offsets:
         * Photon vid_inc is in 32-byte (8-word) groups:
         *   folded 32-bit mode:   32 bytes =  8 pixels (<< 3; e.g. 256 -> 2048 px)
         *   unfolded 8/1-bit mode: 32 bytes = 32 pixels (<< 5; e.g. 256 -> 8192 px) */
        uint32_t grp_shift = folded ? 3U : 5U;
        uint32_t raw_base  = (vid_addr & UINT32_C(0x0003FFFF)) << grp_shift;
        uint32_t stride_px = vid_inc << grp_shift;
        if (stride_px == 0U) {
            stride_px = folded ? 2048U : 8192U;
        }

        /* Negative LINE-START denotes a black (blanked) scanline block */
        bool is_black = (lstart < 0);

        for (uint32_t ly = 0U; ly < nlines && y_out < h; ly++, y_out++) {
            uint32_t *dst_row = rgba_out + (size_t)y_out * (size_t)w;
            if (is_black) {
                for (uint32_t x = 0U; x < w; x++) {
                    dst_row[x] = UINT32_C(0xFF000000);
                }
                continue;
            }
            uint32_t sy = ly / y_zoom;
            uint32_t row_px = raw_base + sy * stride_px;
            if (folded) {
                for (uint32_t x = 0U; x < w; x++) {
                    uint32_t sx = pan_x + (x / x_zoom);
                    uint32_t px = ft_vram_read_pix32(card, row_px + sx);
                    dst_row[x] = ft_shade_pixel_32(card, px, vdp2, vdp3);
                }
            } else {
                for (uint32_t x = 0U; x < w; x++) {
                    uint32_t sx = pan_x + (x / x_zoom);
                    uint8_t  px = ft_vram_read_pix8(card, row_px + sx);
                    dst_row[x] = ft_shade_pixel_8(card, px, vdp2);
                }
            }
        }

        if (next_bp == start_bp || next_bp == bp || next_bp < FT_SPAD_BIT_QUEUE) {
            break;
        }
        bp = next_bp;
    }

    /* Fill any trailing lines below the last BIT block with opaque black */
    for (; y_out < h; y_out++) {
        uint32_t *dst_row = rgba_out + (size_t)y_out * (size_t)w;
        for (uint32_t x = 0U; x < w; x++) {
            dst_row[x] = UINT32_C(0xFF000000);
        }
    }
}

static bool ft_render_rgba(const void *ctx, uint32_t head_idx,
                           uint32_t *rgba_out, uint32_t max_pixels) {
    const FrameThrowerCard *card = (const FrameThrowerCard *)ctx;
    if (card == NULL || rgba_out == NULL || head_idx != 0U) {
        return false;
    }
    uint32_t w = card->width;
    uint32_t h = card->height;
    if ((uint64_t)w * (uint64_t)h > (uint64_t)max_pixels) {
        return false;
    }

    /* Milestone 4b: Authentic BIT circular VIDEO-BLOCK scanout when populated */
    uint32_t start_bp = 0U;
    if (ft_has_valid_bit(card, &start_bp)) {
        ft_render_bit_blocks(card, start_bp, rgba_out);
        return true;
    }

    /* Milestone 4a / Direct fallback scanout (CCU 1-bit console or direct 8/32-bit VRAM) */
    uint32_t vdp2   = card->vdp_ctrl2;
    uint32_t vdp3   = card->vdp_ctrl3;
    bool     folded = ft_is_folded(card, 0U);
    uint32_t pan_x  = card->pan & 0x1FU;
    uint32_t x_zoom = (card->zoom & 0xFFU) + 1U;
    /* Standard Photon framebuffer row stride:
     *   CCU 1-bit console (FT_ADDR_MODE_PLANE, 256 words/row): 8192 px
     *   folded 32-bit: 1024 px (<=1024w) or 2048 px
     *   unfolded 8-bit: 2048 px */
    uint32_t stride_px = ft_is_ccu_1bit_mode(card)
                             ? 8192U
                             : (folded ? ((w <= 1024U) ? 1024U : 2048U) : 2048U);

    if (folded) {
        for (uint32_t y = 0U; y < h; y++) {
            uint32_t *dst_row = rgba_out + (size_t)y * (size_t)w;
            uint32_t  row_px  = y * stride_px;
            for (uint32_t x = 0U; x < w; x++) {
                uint32_t sx = pan_x + (x / x_zoom);
                uint32_t px = ft_vram_read_pix32(card, row_px + sx);
                dst_row[x] = ft_shade_pixel_32(card, px, vdp2, vdp3);
            }
        }
    } else {
        for (uint32_t y = 0U; y < h; y++) {
            uint32_t *dst_row = rgba_out + (size_t)y * (size_t)w;
            uint32_t  row_px  = y * stride_px;
            for (uint32_t x = 0U; x < w; x++) {
                uint32_t sx = pan_x + (x / x_zoom);
                uint8_t  px = ft_vram_read_pix8(card, row_px + sx);
                dst_row[x] = ft_shade_pixel_8(card, px, vdp2);
            }
        }
    }
    return true;
}

/* ========================================================================== *
 * 10. Stateless VmeDeviceOps & Public Lifecycle / Config API                 *
 * ========================================================================== */

static const VmeDeviceOps k_framethrower_ops = {
    .kind             = VME_CARD_FRAMETHROWER,
    .name             = "Symbolics FrameThrower",
    .read             = ft_vme_read,
    .write            = ft_vme_write,
    .tick             = ft_tick,
    .reset            = ft_reset,
    .destroy          = ft_destroy,
    .pending_irq_mask = ft_pending_irq_mask,
    .ack_irq          = ft_ack_irq,
    .get_display_info = ft_get_display_info,
    .render_rgba      = ft_render_rgba
};

const VmeDeviceOps *vme_framethrower_get_ops(void) {
    return &k_framethrower_ops;
}

IvoryStatus vme_framethrower_attach(MerlinBoard *board, uint32_t vme_base,
                                    uint32_t width, uint32_t height,
                                    bool ccu_primary, uint32_t *out_slot) {
    if (board == NULL || board->vme == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }

    uint32_t base = vme_base;
    if (base == VME_FRAMETHROWER_BASE_DEFAULT) {
        base = ccu_primary ? VME_FRAMETHROWER_CCU_BASE : VME_FRAMETHROWER_DEFAULT_BASE;
    }
    /* Must be aligned to 512 MiB (128 MW = 8 x 64 MiB mode segments) */
    if ((base & (VME_FRAMETHROWER_WINDOW_SIZE - 1U)) != 0U) {
        return IVORY_ERR_INVALID_ARG;
    }

    uint32_t w = (width != 0U) ? width : VME_FRAMETHROWER_DEFAULT_WIDTH;
    uint32_t h = (height != 0U) ? height : VME_FRAMETHROWER_DEFAULT_HEIGHT;
    if (w > FT_MAX_WIDTH) {
        w = FT_MAX_WIDTH;
    }
    if (h > FT_MAX_HEIGHT) {
        h = FT_MAX_HEIGHT;
    }

    FrameThrowerCard *card = (FrameThrowerCard *)calloc(1U, sizeof(FrameThrowerCard));
    if (card == NULL) {
        return IVORY_ERR_OOM;
    }
    card->scratchpad  = (uint32_t *)calloc(FT_SPAD_WORDS, sizeof(uint32_t));
    card->ucode_bank0 = (uint32_t *)calloc(FT_UCODE_WORDS, sizeof(uint32_t));
    card->ucode_bank1 = (uint32_t *)calloc(FT_UCODE_WORDS, sizeof(uint32_t));
    card->vram        = (uint8_t *)calloc(1U, FT_VRAM_BYTES);
    if (card->scratchpad == NULL || card->ucode_bank0 == NULL ||
        card->ucode_bank1 == NULL || card->vram == NULL) {
        ft_destroy(card);
        return IVORY_ERR_OOM;
    }

    card->board       = board;
    card->base_addr   = base;
    card->width       = w;
    card->height      = h;
    card->ccu_primary = ccu_primary;
    ft_reset(card);

    IvoryStatus st = vme_bus_register(board->vme, base, VME_FRAMETHROWER_WINDOW_SIZE,
                                      VME_ASPACE_A32, 0U, card, &k_framethrower_ops, out_slot);
    if (st != IVORY_OK) {
        ft_destroy(card);
        return st;
    }
    return IVORY_OK;
}

uint32_t vme_framethrower_set_sync_size(MerlinBoard *board, uint32_t width, uint32_t height) {
    if (board == NULL || board->vme == NULL || width == 0U || height == 0U) {
        return 0U;
    }
    FrameThrowerCard *card = (FrameThrowerCard *)vme_bus_find_card_ctx_internal(
        board->vme, VME_CARD_FRAMETHROWER);
    if (card == NULL) {
        return 0U;
    }
    if (width > FT_MAX_WIDTH) {
        width = FT_MAX_WIDTH;
    }
    if (height > FT_MAX_HEIGHT) {
        height = FT_MAX_HEIGHT;
    }
    card->width  = width;
    card->height = height;
    card->dirty_seq++;
    return 1U;
}

bool vme_framethrower_get_status(const MerlinBoard *board, FrameThrowerStatus *out) {
    if (out == NULL) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    if (board == NULL || board->vme == NULL) {
        return false;
    }
    const FrameThrowerCard *card = (const FrameThrowerCard *)vme_bus_find_card_ctx_internal(
        board->vme, VME_CARD_FRAMETHROWER);
    if (card == NULL) {
        return false;
    }
    out->attached          = true;
    out->ccu_primary       = card->ccu_primary;
    out->asq_running       = ft_asq_is_running(card);
    out->folded_mode       = ft_is_folded(card, 0U);
    out->base_addr         = card->base_addr;
    out->width             = card->width;
    out->height            = card->height;
    out->bpp               = ft_active_bpp(card);
    out->frame_pointer     = ft_spad_get(card, FT_SPAD_FRAME_POINTER);
    out->bit_frame_pointer = ft_spad_get(card, FT_SPAD_BIT_FRAME_POINTER);
    out->main_control      = card->main_control;
    out->video_config      = card->video_config;
    out->mode0             = card->display_mem_mode[0];
    out->dirty_seq         = card->dirty_seq;
    out->vram_writes       = card->vram_writes;
    out->hle_cmds_executed = card->hle_cmds_executed;
    out->vblank_count      = card->vblank_count;
    return true;
}

/* ========================================================================== *
 * 11. Two-Pass VME0 Snapshot Serialization & Deserialization                 *
 * ========================================================================== */

static bool ft_mem_is_nonzero_u32(const uint32_t *words, uint32_t count) {
    for (uint32_t i = 0U; i < count; i++) {
        if (words[i] != 0U) {
            return true;
        }
    }
    return false;
}

static bool ft_mem_is_nonzero_u8(const uint8_t *bytes, uint32_t count) {
    for (uint32_t i = 0U; i < count; i++) {
        if (bytes[i] != 0U) {
            return true;
        }
    }
    return false;
}

static uint32_t ft_count_nonzero_word_chunks(const uint32_t *buf, uint32_t num_chunks) {
    uint32_t n = 0U;
    for (uint32_t c = 0U; c < num_chunks; c++) {
        if (ft_mem_is_nonzero_u32(buf + (size_t)c * FT_SNAP_CHUNK_WORDS, FT_SNAP_CHUNK_WORDS)) {
            n++;
        }
    }
    return n;
}

static uint32_t ft_count_nonzero_byte_chunks(const uint8_t *buf, uint32_t num_chunks) {
    uint32_t n = 0U;
    for (uint32_t c = 0U; c < num_chunks; c++) {
        if (ft_mem_is_nonzero_u8(buf + (size_t)c * FT_SNAP_CHUNK_BYTES, FT_SNAP_CHUNK_BYTES)) {
            n++;
        }
    }
    return n;
}

/* Fixed header + scalar registers + full RAMDAC tables + 4 section headers */
#define FT_SNAP_FIXED_U32_COUNT  (6U + 54U + 3U) /* 63 x u32 = 252 B */
#define FT_SNAP_FIXED_U64_COUNT  4U              /* 4 x u64  =  32 B */
#define FT_SNAP_RAMDAC_U32_COUNT \
    (FT_RAMDAC_PRIMARY_ENTRIES + FT_RAMDAC_ALT_ENTRIES + \
     FT_RAMDAC_OVL_ENTRIES + FT_RAMDAC_CTRL_ENTRIES) /* 1328 x u32 = 5312 B */
#define FT_SNAP_FIXED_BYTES \
    ((size_t)FT_SNAP_FIXED_U32_COUNT * 4U + \
     (size_t)FT_SNAP_FIXED_U64_COUNT * 8U + \
     (size_t)FT_SNAP_RAMDAC_U32_COUNT * 4U + \
     4U * 4U) /* 4 sparse section chunk-count headers */

static void ft_emit_u32(uint8_t **p, uint32_t v) {
    ft_le32_write(*p, v);
    *p += 4U;
}

static void ft_emit_u64(uint8_t **p, uint64_t v) {
    ft_le64_write(*p, v);
    *p += 8U;
}

static uint32_t ft_take_u32(const uint8_t **p) {
    uint32_t v = ft_le32_read(*p);
    *p += 4U;
    return v;
}

static uint64_t ft_take_u64(const uint8_t **p) {
    uint64_t v = ft_le64_read(*p);
    *p += 8U;
    return v;
}

size_t vme_framethrower_serialize(const MerlinBoard *board, uint8_t *dst, size_t dst_cap) {
    if (board == NULL || board->vme == NULL) {
        return 0U;
    }
    const FrameThrowerCard *card = (const FrameThrowerCard *)vme_bus_find_card_ctx_internal(
        board->vme, VME_CARD_FRAMETHROWER);
    if (card == NULL) {
        return 0U;
    }

    uint32_t spad_n  = ft_count_nonzero_word_chunks(card->scratchpad,  FT_SNAP_SPAD_CHUNKS);
    uint32_t u0_n    = ft_count_nonzero_word_chunks(card->ucode_bank0, FT_SNAP_UCODE_CHUNKS);
    uint32_t u1_n    = ft_count_nonzero_word_chunks(card->ucode_bank1, FT_SNAP_UCODE_CHUNKS);
    uint32_t vram_n  = ft_count_nonzero_byte_chunks(card->vram,        FT_SNAP_VRAM_CHUNKS);

    size_t chunk_stride = 4U + (size_t)FT_SNAP_CHUNK_BYTES;
    size_t total = FT_SNAP_FIXED_BYTES +
                   (size_t)(spad_n + u0_n + u1_n + vram_n) * chunk_stride;

    if (dst == NULL) {
        return total;
    }
    if (dst_cap < total) {
        return 0U;
    }

    uint8_t *p = dst;
    uint32_t flags = (card->ccu_primary ? 1U : 0U) |
                     (card->vsync_wait_pending ? 2U : 0U) |
                     (card->irq_pending ? 4U : 0U) |
                     (card->prev_vertical ? 8U : 0U);

    /* 6 header u32s */
    ft_emit_u32(&p, VME_FRAMETHROWER_SNAP_MAGIC);
    ft_emit_u32(&p, FT_SNAP_VERSION);
    ft_emit_u32(&p, flags);
    ft_emit_u32(&p, card->base_addr);
    ft_emit_u32(&p, card->width);
    ft_emit_u32(&p, card->height);

    /* 57 register u32s */
    ft_emit_u32(&p, card->vme_interrupt);
    for (uint32_t i = 0U; i < 8U; i++) {
        ft_emit_u32(&p, card->display_mem_mode[i]);
    }
    ft_emit_u32(&p, card->display_mem_config);
    ft_emit_u32(&p, card->refresh_period);
    ft_emit_u32(&p, card->refresh_count);
    ft_emit_u32(&p, card->asq_comm);
    ft_emit_u32(&p, card->main_control);
    ft_emit_u32(&p, card->framegrabber_ctrl);
    ft_emit_u32(&p, card->interboard_ctrl);
    ft_emit_u32(&p, card->ramdac_addr);
    ft_emit_u32(&p, card->pan);
    ft_emit_u32(&p, card->zoom);
    ft_emit_u32(&p, card->vdp_ctrl2);
    ft_emit_u32(&p, card->vdp_ctrl3);
    ft_emit_u32(&p, card->line_start_0);
    ft_emit_u32(&p, card->line_start_1);
    ft_emit_u32(&p, card->line_length_0);
    ft_emit_u32(&p, card->line_length_1);
    ft_emit_u32(&p, card->video_backtiming);
    ft_emit_u32(&p, card->video_config);
    ft_emit_u32(&p, card->debug_memory);
    ft_emit_u32(&p, card->fpu_control);
    for (uint32_t i = 0U; i < 4U; i++) {
        ft_emit_u32(&p, card->dp_plane_mask[i]);
        ft_emit_u32(&p, card->dp_alu[i]);
        ft_emit_u32(&p, card->dp_fill_data_a[i]);
        ft_emit_u32(&p, card->dp_fill_data_b[i]);
    }
    ft_emit_u32(&p, card->dp_draw_inc8);
    ft_emit_u32(&p, card->dp_draw_inc16);
    ft_emit_u32(&p, card->dp_config);
    ft_emit_u32(&p, card->dp_draw_ctrl);
    ft_emit_u32(&p, card->dp_draw_data8);
    ft_emit_u32(&p, card->dp_draw_data16);
    ft_emit_u32(&p, card->dp_src_shift);
    ft_emit_u32(&p, card->dp_mask_shift);
    ft_emit_u32(&p, 0U); /* reserved alignment pad (57th u32) */

    /* 3 IRQ/dirty u32s + 4 counter u64s */
    ft_emit_u32(&p, card->dirty_seq);
    ft_emit_u32(&p, (uint32_t)card->irq_level);
    ft_emit_u32(&p, (uint32_t)card->irq_vector);
    ft_emit_u64(&p, card->vblank_accum_us);
    ft_emit_u64(&p, card->vblank_count);
    ft_emit_u64(&p, card->vram_writes);
    ft_emit_u64(&p, card->hle_cmds_executed);

    /* Full RAMDAC palettes & control regs */
    for (uint32_t i = 0U; i < FT_RAMDAC_PRIMARY_ENTRIES; i++) {
        ft_emit_u32(&p, card->ramdac_primary[i]);
    }
    for (uint32_t i = 0U; i < FT_RAMDAC_ALT_ENTRIES; i++) {
        ft_emit_u32(&p, card->ramdac_alt[i]);
    }
    for (uint32_t i = 0U; i < FT_RAMDAC_OVL_ENTRIES; i++) {
        ft_emit_u32(&p, card->ramdac_ovl[i]);
    }
    for (uint32_t i = 0U; i < FT_RAMDAC_CTRL_ENTRIES; i++) {
        ft_emit_u32(&p, card->ramdac_ctrl[i]);
    }

    /* Sparse Scratchpad chunks */
    ft_emit_u32(&p, spad_n);
    for (uint32_t c = 0U; c < FT_SNAP_SPAD_CHUNKS; c++) {
        const uint32_t *chunk = card->scratchpad + (size_t)c * FT_SNAP_CHUNK_WORDS;
        if (ft_mem_is_nonzero_u32(chunk, FT_SNAP_CHUNK_WORDS)) {
            ft_emit_u32(&p, c);
            for (uint32_t k = 0U; k < FT_SNAP_CHUNK_WORDS; k++) {
                ft_emit_u32(&p, chunk[k]);
            }
        }
    }

    /* Sparse Microcode Bank 0 chunks */
    ft_emit_u32(&p, u0_n);
    for (uint32_t c = 0U; c < FT_SNAP_UCODE_CHUNKS; c++) {
        const uint32_t *chunk = card->ucode_bank0 + (size_t)c * FT_SNAP_CHUNK_WORDS;
        if (ft_mem_is_nonzero_u32(chunk, FT_SNAP_CHUNK_WORDS)) {
            ft_emit_u32(&p, c);
            for (uint32_t k = 0U; k < FT_SNAP_CHUNK_WORDS; k++) {
                ft_emit_u32(&p, chunk[k]);
            }
        }
    }

    /* Sparse Microcode Bank 1 chunks */
    ft_emit_u32(&p, u1_n);
    for (uint32_t c = 0U; c < FT_SNAP_UCODE_CHUNKS; c++) {
        const uint32_t *chunk = card->ucode_bank1 + (size_t)c * FT_SNAP_CHUNK_WORDS;
        if (ft_mem_is_nonzero_u32(chunk, FT_SNAP_CHUNK_WORDS)) {
            ft_emit_u32(&p, c);
            for (uint32_t k = 0U; k < FT_SNAP_CHUNK_WORDS; k++) {
                ft_emit_u32(&p, chunk[k]);
            }
        }
    }

    /* Sparse 8 MiB VRAM chunks */
    ft_emit_u32(&p, vram_n);
    for (uint32_t c = 0U; c < FT_SNAP_VRAM_CHUNKS; c++) {
        const uint8_t *chunk = card->vram + (size_t)c * FT_SNAP_CHUNK_BYTES;
        if (ft_mem_is_nonzero_u8(chunk, FT_SNAP_CHUNK_BYTES)) {
            ft_emit_u32(&p, c);
            memcpy(p, chunk, FT_SNAP_CHUNK_BYTES);
            p += FT_SNAP_CHUNK_BYTES;
        }
    }

    if ((size_t)(p - dst) != total) {
        return 0U;
    }
    return total;
}

static bool ft_validate_sparse_section(const uint8_t **cursor, const uint8_t *end,
                                       uint32_t max_chunks) {
    if ((size_t)(end - *cursor) < 4U) {
        return false;
    }
    uint32_t count = ft_take_u32(cursor);
    if (count > max_chunks) {
        return false;
    }
    size_t chunk_stride = 4U + (size_t)FT_SNAP_CHUNK_BYTES;
    if ((size_t)(end - *cursor) < (size_t)count * chunk_stride) {
        return false;
    }
    for (uint32_t i = 0U; i < count; i++) {
        uint32_t idx = ft_take_u32(cursor);
        if (idx >= max_chunks) {
            return false;
        }
        *cursor += FT_SNAP_CHUNK_BYTES;
    }
    return true;
}

IvoryStatus vme_framethrower_deserialize(MerlinBoard *board,
                                         const uint8_t *src, size_t src_len) {
    if (board == NULL || board->vme == NULL || src == NULL || src_len < FT_SNAP_FIXED_BYTES) {
        return IVORY_ERR_INVALID_ARG;
    }

    /* Pass 1: Strict validation before mutating any state */
    const uint8_t *end = src + src_len;
    const uint8_t *v   = src;
    uint32_t magic     = ft_take_u32(&v);
    uint32_t version   = ft_take_u32(&v);
    uint32_t flags     = ft_take_u32(&v);
    uint32_t base_addr = ft_take_u32(&v);
    uint32_t width     = ft_take_u32(&v);
    uint32_t height    = ft_take_u32(&v);

    if (magic != VME_FRAMETHROWER_SNAP_MAGIC || version != FT_SNAP_VERSION) {
        return IVORY_ERR_INVALID_ARG;
    }
    if ((base_addr & (VME_FRAMETHROWER_WINDOW_SIZE - 1U)) != 0U) {
        return IVORY_ERR_INVALID_ARG;
    }
    if (width == 0U || width > FT_MAX_WIDTH || height == 0U || height > FT_MAX_HEIGHT) {
        return IVORY_ERR_INVALID_ARG;
    }

    const uint8_t *sec_v = src + (FT_SNAP_FIXED_BYTES - 16U);
    if (!ft_validate_sparse_section(&sec_v, end, FT_SNAP_SPAD_CHUNKS) ||
        !ft_validate_sparse_section(&sec_v, end, FT_SNAP_UCODE_CHUNKS) ||
        !ft_validate_sparse_section(&sec_v, end, FT_SNAP_UCODE_CHUNKS) ||
        !ft_validate_sparse_section(&sec_v, end, FT_SNAP_VRAM_CHUNKS)) {
        return IVORY_ERR_INVALID_ARG;
    }
    if (sec_v != end) {
        return IVORY_ERR_INVALID_ARG;
    }

    /* Ensure card is attached (auto-attach at saved base if absent) */
    FrameThrowerCard *card = (FrameThrowerCard *)vme_bus_find_card_ctx_internal(
        board->vme, VME_CARD_FRAMETHROWER);
    if (card == NULL) {
        IvoryStatus st = vme_framethrower_attach(board, base_addr, width, height,
                                                 (flags & 1U) != 0U, NULL);
        if (st != IVORY_OK) {
            return st;
        }
        card = (FrameThrowerCard *)vme_bus_find_card_ctx_internal(
            board->vme, VME_CARD_FRAMETHROWER);
        if (card == NULL) {
            return IVORY_ERR_IO;
        }
    }

    /* Pass 2: Commit validated payload into card state */
    const uint8_t *p = src + 24U; /* Skip 6 header u32s already parsed */
    card->ccu_primary        = ((flags & 1U) != 0U);
    card->vsync_wait_pending = ((flags & 2U) != 0U);
    card->irq_pending        = ((flags & 4U) != 0U);
    card->prev_vertical      = ((flags & 8U) != 0U);
    card->width              = width;
    card->height             = height;

    card->vme_interrupt = ft_take_u32(&p);
    for (uint32_t i = 0U; i < 8U; i++) {
        card->display_mem_mode[i] = ft_take_u32(&p);
    }
    card->display_mem_config = ft_take_u32(&p);
    card->refresh_period     = ft_take_u32(&p);
    card->refresh_count      = ft_take_u32(&p);
    card->asq_comm           = ft_take_u32(&p);
    card->main_control       = ft_take_u32(&p);
    card->framegrabber_ctrl  = ft_take_u32(&p);
    card->interboard_ctrl    = ft_take_u32(&p);
    card->ramdac_addr        = ft_take_u32(&p) & 0x3FFU;
    card->pan                = ft_take_u32(&p) & 0x1FU;
    card->zoom               = ft_take_u32(&p) & 0xFFU;
    card->vdp_ctrl2          = ft_take_u32(&p) & 0xFFU;
    card->vdp_ctrl3          = ft_take_u32(&p) & 0xFFU;
    card->line_start_0       = ft_take_u32(&p) & 0xFFU;
    card->line_start_1       = ft_take_u32(&p) & 0xFFU;
    card->line_length_0      = ft_take_u32(&p) & 0xFFU;
    card->line_length_1      = ft_take_u32(&p) & 0xFFU;
    card->video_backtiming   = ft_take_u32(&p);
    card->video_config       = ft_take_u32(&p);
    card->debug_memory       = ft_take_u32(&p);
    card->fpu_control        = ft_take_u32(&p);
    for (uint32_t i = 0U; i < 4U; i++) {
        card->dp_plane_mask[i]  = ft_take_u32(&p);
        card->dp_alu[i]         = ft_take_u32(&p);
        card->dp_fill_data_a[i] = ft_take_u32(&p);
        card->dp_fill_data_b[i] = ft_take_u32(&p);
    }
    card->dp_draw_inc8   = ft_take_u32(&p);
    card->dp_draw_inc16  = ft_take_u32(&p);
    card->dp_config      = ft_take_u32(&p);
    card->dp_draw_ctrl   = ft_take_u32(&p);
    card->dp_draw_data8  = ft_take_u32(&p);
    card->dp_draw_data16 = ft_take_u32(&p);
    card->dp_src_shift   = ft_take_u32(&p);
    card->dp_mask_shift  = ft_take_u32(&p);
    (void)ft_take_u32(&p); /* reserved pad */

    card->dirty_seq = ft_take_u32(&p) + 1U;
    uint32_t lvl = ft_take_u32(&p);
    uint32_t vec = ft_take_u32(&p);
    card->irq_level  = (lvl <= 7U) ? (uint8_t)lvl : 0U;
    card->irq_vector = (vec != (uint32_t)VME_RESERVED_SLAVE_VECTOR)
                           ? (uint8_t)(vec & 0xFFU)
                           : VME_FRAMETHROWER_DEFAULT_IRQ_VECTOR;
    card->vblank_accum_us   = ft_take_u64(&p);
    card->vblank_count      = ft_take_u64(&p);
    card->vram_writes       = ft_take_u64(&p);
    card->hle_cmds_executed = ft_take_u64(&p);

    for (uint32_t i = 0U; i < FT_RAMDAC_PRIMARY_ENTRIES; i++) {
        card->ramdac_primary[i] = ft_take_u32(&p);
    }
    for (uint32_t i = 0U; i < FT_RAMDAC_ALT_ENTRIES; i++) {
        card->ramdac_alt[i] = ft_take_u32(&p);
    }
    for (uint32_t i = 0U; i < FT_RAMDAC_OVL_ENTRIES; i++) {
        card->ramdac_ovl[i] = ft_take_u32(&p);
    }
    for (uint32_t i = 0U; i < FT_RAMDAC_CTRL_ENTRIES; i++) {
        card->ramdac_ctrl[i] = ft_take_u32(&p);
    }

    /* Restore sparse Scratchpad */
    memset(card->scratchpad, 0, (size_t)FT_SPAD_WORDS * sizeof(uint32_t));
    uint32_t spad_n = ft_take_u32(&p);
    for (uint32_t i = 0U; i < spad_n; i++) {
        uint32_t c = ft_take_u32(&p);
        uint32_t *chunk = card->scratchpad + (size_t)c * FT_SNAP_CHUNK_WORDS;
        for (uint32_t k = 0U; k < FT_SNAP_CHUNK_WORDS; k++) {
            chunk[k] = ft_take_u32(&p);
        }
    }

    /* Restore sparse Microcode Bank 0 */
    memset(card->ucode_bank0, 0, (size_t)FT_UCODE_WORDS * sizeof(uint32_t));
    uint32_t u0_n = ft_take_u32(&p);
    for (uint32_t i = 0U; i < u0_n; i++) {
        uint32_t c = ft_take_u32(&p);
        uint32_t *chunk = card->ucode_bank0 + (size_t)c * FT_SNAP_CHUNK_WORDS;
        for (uint32_t k = 0U; k < FT_SNAP_CHUNK_WORDS; k++) {
            chunk[k] = ft_take_u32(&p);
        }
    }

    /* Restore sparse Microcode Bank 1 */
    memset(card->ucode_bank1, 0, (size_t)FT_UCODE_WORDS * sizeof(uint32_t));
    uint32_t u1_n = ft_take_u32(&p);
    for (uint32_t i = 0U; i < u1_n; i++) {
        uint32_t c = ft_take_u32(&p);
        uint32_t *chunk = card->ucode_bank1 + (size_t)c * FT_SNAP_CHUNK_WORDS;
        for (uint32_t k = 0U; k < FT_SNAP_CHUNK_WORDS; k++) {
            chunk[k] = ft_take_u32(&p);
        }
    }

    /* Restore sparse 8 MiB VRAM */
    memset(card->vram, 0, FT_VRAM_BYTES);
    uint32_t vram_n = ft_take_u32(&p);
    for (uint32_t i = 0U; i < vram_n; i++) {
        uint32_t c = ft_take_u32(&p);
        memcpy(card->vram + (size_t)c * FT_SNAP_CHUNK_BYTES, p, FT_SNAP_CHUNK_BYTES);
        p += FT_SNAP_CHUNK_BYTES;
    }

    ft_notify_irq_change(card);
    return IVORY_OK;
}
