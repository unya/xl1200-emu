/*
 * SPDX-License-Identifier: MIT
 *
 * vme_framethrower.c — Symbolics FrameThrower (4-Board Photon Rev 2) VMEbus Card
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
 *   - Maximum 4-board Photon Rev 2 configuration (:FOUR-BOARD, P3 baby backplane
 *     installed: slots 0..3 = Red, Green, Blue, Alpha Photons; 4 x 8 MiB = 32 MiB
 *     unified RGBA VRAM, 4 x 32 KW Scratchpad, 4 x 2 x 32 KW microcode banks,
 *     4 x independent 10-bit RAMDAC banks, 32 Drawing Processors across 32
 *     bitplanes, global broadcast at +0x00700000, VDP/BIT scanout, and
 *     *MAIN-QUEUE* Command-Queue HLE including authentic P3 interboard bus tests).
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

#define FT_VRAM_BYTES_PER_BOARD    (8U * 1024U * 1024U)       /* 8 MiB/board */
#define FT_VRAM_PIXELS             UINT32_C(0x00800000)       /* 8M pixels (4B 32bpp or 1B 8bpp) */
#define FT_VRAM_PIXELS_1B_FOLDED   UINT32_C(0x00200000)       /* 2M folded 32bpp pixels (1B) */
#define FT_SPAD_WORDS              UINT32_C(0x8000)           /* 32 KW/board */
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
#define FT_DMM_COMPONENT_SHIFT     6U
#define FT_DMM_COMPONENT_MASK      (UINT32_C(3) << 6)

/* Snapshot format constants (v2 = 1-board or 4-board Photon configuration) */
#define FT_SNAP_VERSION            UINT32_C(2)
#define FT_SNAP_CHUNK_BYTES        4096U
#define FT_SNAP_CHUNK_WORDS        1024U
#define FT_SNAP_SPAD_CHUNKS        (FT_SPAD_WORDS / FT_SNAP_CHUNK_WORDS)
#define FT_SNAP_UCODE_CHUNKS       (FT_UCODE_WORDS / FT_SNAP_CHUNK_WORDS)
#define FT_SNAP_VRAM_CHUNKS_PER_BD (FT_VRAM_BYTES_PER_BOARD / FT_SNAP_CHUNK_BYTES)

/* ========================================================================== *
 * 2. 4-Board Photon Rev 2 Card State (Heap-Allocated, Zero Static Mutables)  *
 * ========================================================================== */

typedef struct PhotonBoard {
    /* Local Device Registers */
    uint32_t  vme_interrupt;
    uint32_t  display_mem_mode[8];
    uint32_t  display_mem_config;
    uint32_t  refresh_period;
    uint32_t  refresh_count;
    uint32_t  asq_comm;
    uint32_t  main_control;
    uint32_t  framegrabber_ctrl;
    uint32_t  interboard_ctrl;
    uint32_t  ramdac_addr;         /* 10-bit indirect address <9:0> */
    uint32_t  pan;
    uint32_t  zoom;
    uint32_t  vdp_ctrl2;
    uint32_t  vdp_ctrl3;
    uint32_t  line_start_0;
    uint32_t  line_start_1;
    uint32_t  line_length_0;
    uint32_t  line_length_1;
    uint32_t  video_backtiming;
    uint32_t  video_config;
    uint32_t  debug_memory;
    uint32_t  fpu_control;

    /* Per-board RAMDAC palettes & control regs (4 parallel 8-bit lanes) */
    uint32_t  ramdac_primary[FT_RAMDAC_PRIMARY_ENTRIES];
    uint32_t  ramdac_alt[FT_RAMDAC_ALT_ENTRIES];
    uint32_t  ramdac_ovl[FT_RAMDAC_OVL_ENTRIES];
    uint32_t  ramdac_ctrl[FT_RAMDAC_CTRL_ENTRIES];

    /* Per-board IRQ state */
    uint8_t   irq_level;           /* 1..7 (0 = disabled) */
    uint8_t   irq_vector;          /* Default 0x91; never 0x5F */
    bool      irq_pending;

    /* Per-board On-Board Memories (Heap-Allocated) */
    uint32_t *scratchpad;          /* 32 KW (128 KiB) */
    uint32_t *ucode_bank0;         /* 32 KW (128 KiB, <31:0>) */
    uint32_t *ucode_bank1;         /* 32 KW (128 KiB, <23:0>) */
} PhotonBoard;

typedef struct FrameThrowerCard {
    MerlinBoard *board;
    uint32_t     base_addr;
    uint32_t     width;
    uint32_t     height;
    uint32_t     num_photons;      /* 1 (:SINGLE-BOARD, 8 MiB) or 4 (:FOUR-BOARD, 32 MiB) */
    size_t       vram_bytes;       /* num_photons * 8 MiB */
    bool         ccu_primary;

    /* Up to 4 Photon Rev 2 boards in slots 0..num_photons-1 (Red, Green, Blue, Alpha) */
    PhotonBoard  boards[FT_NUM_PHOTONS];

    /* MODE-0 Drawing Processor Registers (4 DP processes 0..3 across 32 planes) */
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

    /* Shared VBLANK, Counters & Sync State */
    uint64_t     vblank_accum_us;
    uint64_t     vblank_count;
    uint64_t     vram_writes;
    uint64_t     hle_cmds_executed;
    uint32_t     dirty_seq;
    bool         vsync_wait_pending;
    bool         prev_vertical;

    /* Unified 32 MiB VRAM (4 boards x 8 MiB = 8M pixels x {R, G, B, A}) */
    uint8_t     *vram;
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
 *   [7..10]  = 0xB0+slot, 0x04, 0x00, 0x00 (Serial 1200..1203 >= 400 -> Rev 2)
 *   [11]     = 0x02  (Manufacturing revision 2)
 *   [12]     = 0x02  (Functional revision 2)
 *   [13]     = 0x00  (Minor revision 0)
 *   [14..15] = 0x60, 0x0E (Manufacturing date: 3680 days since 1982-01-01)
 *   [26]     = 0x02  (Memory configuration: 8 MiB per board)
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

static inline uint32_t ft_id_prom_byte(uint32_t slot, uint32_t idx) {
    if (idx >= 32U) {
        return 0U;
    }
    uint32_t b = (uint32_t)k_photon_id_prom[idx];
    if (idx == 7U) {
        b = (b + (slot & 3U)) & 0xFFU; /* Serial 1200..1203 */
    }
    return b;
}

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
    if (card == NULL || card->board == NULL || card->board->vme == NULL) {
        return;
    }
    vme_bus_refresh_irqs(card->board);
    uint32_t vme_bits = vme_bus_pending_merlin_irqs(card->board->vme);
    if ((card->board->vme_int_req_vec & UINT32_C(0x80000000)) != 0U) {
        vme_bits |= UINT32_C(0x08);
    }
    card->board->irq_active_cached =
        (card->board->irq_active_cached & ~UINT32_C(0x0C)) |
        (vme_bits & card->board->irq_ctrl.raw & UINT32_C(0x0C));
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

static inline bool ft_board_asq_is_running(const PhotonBoard *pb) {
    return ((pb->main_control & FT_MC_RUN) != 0U) &&
           ((pb->main_control & FT_MC_ASQ_RESET_N) != 0U);
}

static inline bool ft_is_multiboard(const FrameThrowerCard *card) {
    return card->num_photons > 1U;
}

static inline bool ft_asq_is_running(const FrameThrowerCard *card) {
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        if (ft_board_asq_is_running(&card->boards[b])) {
            return true;
        }
    }
    return false;
}

static inline bool ft_is_folded(const FrameThrowerCard *card, uint32_t proc) {
    if (ft_is_multiboard(card)) {
        return false; /* 4-board systems never fold: each board holds 1 full 8-bit component */
    }
    if ((card->boards[0].vdp_ctrl2 & FT_VDP2_FOLDED_MODE) != 0U) {
        return true;
    }
    if ((card->dp_alu[proc & 3U] & FT_DP_ALU_FOLDED) != 0U) {
        return true;
    }
    return false;
}

/* Pixel access supporting both 4-board (8M x 32-bit RGBA = 32 MiB) and
 * 1-board (8M x 8-bit unfolded or 2M x 32-bit folded = 8 MiB). */
static inline uint32_t ft_vram_read_pix32(const FrameThrowerCard *card, uint32_t pix_idx) {
    uint32_t mask = ft_is_multiboard(card) ? (FT_VRAM_PIXELS - 1U)
                                           : (FT_VRAM_PIXELS_1B_FOLDED - 1U);
    uint32_t off  = (pix_idx & mask) * 4U;
    return ft_le32_read(&card->vram[off]);
}

static inline void ft_vram_write_pix32(FrameThrowerCard *card, uint32_t pix_idx, uint32_t val) {
    uint32_t mask = ft_is_multiboard(card) ? (FT_VRAM_PIXELS - 1U)
                                           : (FT_VRAM_PIXELS_1B_FOLDED - 1U);
    uint32_t off  = (pix_idx & mask) * 4U;
    ft_le32_write(&card->vram[off], val);
}

static inline uint8_t ft_vram_read_comp(const FrameThrowerCard *card, uint32_t pix_idx,
                                        uint32_t comp) {
    if (ft_is_multiboard(card)) {
        uint32_t off = (pix_idx & (FT_VRAM_PIXELS - 1U)) * 4U + (comp & 3U);
        return card->vram[off];
    }
    return card->vram[pix_idx & (FT_VRAM_BYTES_PER_BOARD - 1U)];
}

static inline void ft_vram_write_comp(FrameThrowerCard *card, uint32_t pix_idx,
                                      uint32_t comp, uint8_t val) {
    if (ft_is_multiboard(card)) {
        uint32_t off = (pix_idx & (FT_VRAM_PIXELS - 1U)) * 4U + (comp & 3U);
        card->vram[off] = val;
    } else {
        card->vram[pix_idx & (FT_VRAM_BYTES_PER_BOARD - 1U)] = val;
    }
}

/* Find the Photon board currently configured for color component c (0=R,1=G,2=B,3=A) */
static inline const PhotonBoard *ft_board_for_component(const FrameThrowerCard *card,
                                                        uint32_t comp) {
    if (!ft_is_multiboard(card)) {
        return &card->boards[0];
    }
    comp &= 3U;
    if (((card->boards[comp].main_control & FT_MC_COMPONENT_MASK) >> FT_MC_COMPONENT_SHIFT) == comp) {
        return &card->boards[comp];
    }
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        if (((card->boards[b].main_control & FT_MC_COMPONENT_MASK) >> FT_MC_COMPONENT_SHIFT) == comp) {
            return &card->boards[b];
        }
    }
    return &card->boards[comp];
}

static void ft_init_board_ramdac(PhotonBoard *pb, bool ccu_primary) {
    /* Primary 1024-entry palette: identity ramp across all 4 segments,
     * with entry 0 = black (0x000000) and entry 1 = white (0xFFFFFF) when in
     * CCU primary mode so 1-bit console text is immediately legible. */
    for (uint32_t seg = 0U; seg < 4U; seg++) {
        for (uint32_t i = 0U; i < 256U; i++) {
            uint32_t idx = seg * 256U + i;
            uint32_t v = i;
            if (ccu_primary && i == 1U) {
                v = 0xFFU;
            }
            pb->ramdac_primary[idx] = (UINT32_C(0xFF) << 24) | (v << 16) | (v << 8) | v;
        }
    }
    for (uint32_t i = 0U; i < FT_RAMDAC_ALT_ENTRIES; i++) {
        pb->ramdac_alt[i] = (UINT32_C(0xFF) << 24) | (i << 16) | (i << 8) | i;
    }
    for (uint32_t i = 0U; i < FT_RAMDAC_OVL_ENTRIES; i++) {
        uint32_t v = (i == 0U) ? 0U : 0xFFU;
        pb->ramdac_ovl[i] = (UINT32_C(0xFF) << 24) | (v << 16) | (v << 8) | v;
    }

    memset(pb->ramdac_ctrl, 0, sizeof(pb->ramdac_ctrl));
    /* Indirect control registers 0x200..0x20F (4 parallel Bt459-class DACs) */
    pb->ramdac_ctrl[0] = UINT32_C(0x4A4A4A4A); /* 0x200 ID-REG */
    pb->ramdac_ctrl[1] = UINT32_C(0x50505050); /* 0x201 CR0 */
    pb->ramdac_ctrl[2] = UINT32_C(0x00000000); /* 0x202 CR1 */
    pb->ramdac_ctrl[3] = UINT32_C(0xC8C8C8C8); /* 0x203 CR2 */
    if (ccu_primary) {
        pb->ramdac_ctrl[4] = UINT32_C(0x01010101); /* 0x204 PIXEL-READ-MASK-LOW */
        pb->ramdac_ctrl[5] = UINT32_C(0x00000000); /* 0x205 PIXEL-READ-MASK-HIGH */
    } else {
        pb->ramdac_ctrl[4] = UINT32_C(0xFFFFFFFF); /* 0x204 PIXEL-READ-MASK-LOW */
        pb->ramdac_ctrl[5] = UINT32_C(0x03030303); /* 0x205 PIXEL-READ-MASK-HIGH */
    }
    pb->ramdac_ctrl[8] = UINT32_C(0x1F1F1F1F); /* 0x208 OVERLAY-READ-MASK */
}

/* ========================================================================== *
 * 4. Milestone 4c: *MAIN-QUEUE* Command-Queue HLE Execution Engine           *
 * ========================================================================== */

static inline uint32_t ft_spad_get(const FrameThrowerCard *card, uint32_t idx) {
    return card->boards[0].scratchpad[idx & (FT_SPAD_WORDS - 1U)];
}

static inline void ft_spad_set_all(FrameThrowerCard *card, uint32_t idx, uint32_t val) {
    uint32_t w = idx & (FT_SPAD_WORDS - 1U);
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        if (card->boards[b].scratchpad != NULL) {
            card->boards[b].scratchpad[w] = val;
        }
    }
}

static inline bool ft_hle_is_32bit(const FrameThrowerCard *card, uint32_t alu_word,
                                   bool force_folded) {
    if (ft_is_multiboard(card)) {
        return true;
    }
    return force_folded || ((alu_word & FT_DP_ALU_FOLDED) != 0U);
}

static inline uint32_t ft_hle_read_pix(const FrameThrowerCard *card, uint32_t loc, bool pix32) {
    if (pix32) {
        return ft_vram_read_pix32(card, loc);
    }
    return (uint32_t)ft_vram_read_comp(card, loc, 0U);
}

static inline void ft_hle_write_pix(FrameThrowerCard *card, uint32_t loc,
                                    uint32_t color, uint8_t alu4, uint32_t mask,
                                    bool pix32, bool additive) {
    if (pix32) {
        uint32_t lim = ft_is_multiboard(card) ? FT_VRAM_PIXELS : FT_VRAM_PIXELS_1B_FOLDED;
        if (loc >= lim) {
            return;
        }
        uint32_t dst = ft_vram_read_pix32(card, loc);
        uint32_t out = additive
                           ? ft_add_sat8_lanes(dst, color, mask)
                           : ((dst & ~mask) | (ft_alu4_eval(alu4, color, dst) & mask));
        ft_vram_write_pix32(card, loc, out);
    } else {
        if (loc >= FT_VRAM_BYTES_PER_BOARD) {
            return;
        }
        uint32_t m8  = mask & 0xFFU;
        uint32_t c8  = color & 0xFFU;
        uint32_t dst = (uint32_t)card->vram[loc];
        uint32_t out = additive
                           ? ft_add_sat8_lanes(dst, c8, m8)
                           : ((dst & ~m8) | (ft_alu4_eval(alu4, c8, dst) & m8));
        card->vram[loc] = (uint8_t)(out & 0xFFU);
    }
}

static inline void ft_hle_plot_xy(FrameThrowerCard *card,
                                  int32_t x, int32_t y, uint32_t span,
                                  uint32_t color, uint8_t alu4, uint32_t mask,
                                  bool pix32, bool additive) {
    if (x < 0 || y < 0 || span == 0U) {
        return;
    }
    uint64_t loc = (uint64_t)(uint32_t)y * (uint64_t)span + (uint64_t)(uint32_t)x;
    uint64_t lim = (pix32 && !ft_is_multiboard(card)) ? (uint64_t)FT_VRAM_PIXELS_1B_FOLDED
                                                      : (uint64_t)FT_VRAM_PIXELS;
    if (loc >= lim) {
        return;
    }
    ft_hle_write_pix(card, (uint32_t)loc, color, alu4, mask, pix32, additive);
}

static inline uint32_t ft_hle_read_plane_bit(const FrameThrowerCard *card, uint32_t bit_offset) {
    if (bit_offset >= FT_VRAM_PIXELS) {
        return 0U;
    }
    return (uint32_t)(ft_vram_read_comp(card, bit_offset, 0U) & 1U);
}

/*
 * HLE: INTERBOARD-TEST / SLOW-SOURCE / SLOW-DESTINATION (opcodes 4, 5, 6 — 2 words)
 * Verified against initialization.ibin (TEST-INTERBOARD & CHECK-EXPECTED-INTERBOARD-TEST-DATA):
 *   Host writes 256 words (0..255) into :PIXEL VRAM[0..255] with byte `src_comp` = addr,
 *   then queues [opcode, src_comp]. The P3 interboard bus replicates byte `src_comp` to
 *   all 4 Photon boards (R, G, B, A) for pixels 0..255.
 */
static void ft_hle_interboard_test(FrameThrowerCard *card, uint32_t fp) {
    if (!ft_is_multiboard(card)) {
        return;
    }
    uint32_t src_comp = ft_spad_get(card, fp + 1U) & 3U;
    for (uint32_t addr = 0U; addr < 256U; addr++) {
        uint8_t v = card->vram[addr * 4U + src_comp];
        card->vram[addr * 4U + 0U] = v;
        card->vram[addr * 4U + 1U] = v;
        card->vram[addr * 4U + 2U] = v;
        card->vram[addr * 4U + 3U] = v;
    }
    card->vram_writes++;
    card->dirty_seq++;
}

/* HLE: DRAW-LINE / ADD-LINE (opcodes 9, 10, 259, 260 — 10 words) */
static void ft_hle_draw_line(FrameThrowerCard *card, uint32_t fp, bool force_folded,
                             bool additive) {
    int32_t  x1       = (int32_t)ft_spad_get(card, fp + 1U);
    int32_t  y1       = (int32_t)ft_spad_get(card, fp + 2U);
    int32_t  x2       = (int32_t)ft_spad_get(card, fp + 3U);
    int32_t  y2       = (int32_t)ft_spad_get(card, fp + 4U);
    uint32_t color    = ft_spad_get(card, fp + 5U);
    uint32_t span     = ft_spad_get(card, fp + 6U);
    uint32_t alu_word = ft_spad_get(card, fp + 7U);
    uint32_t mask     = ft_spad_get(card, fp + 8U);
    uint32_t draw_end = ft_spad_get(card, fp + 9U);

    uint8_t alu4  = (uint8_t)(alu_word & 0xFU);
    bool    pix32 = ft_hle_is_32bit(card, alu_word, force_folded);

    int32_t dx = (x2 >= x1) ? (x2 - x1) : (x1 - x2);
    int32_t dy = (y2 >= y1) ? (y2 - y1) : (y1 - y2);
    int32_t sx = (x1 < x2) ? 1 : -1;
    int32_t sy = (y1 < y2) ? 1 : -1;
    int32_t err = dx - dy;

    int32_t x = x1;
    int32_t y = y1;
    const uint32_t max_steps = 65536U;

    for (uint32_t guard = 0U; guard < max_steps; guard++) {
        bool at_end = (x == x2 && y == y2);
        if (!at_end || draw_end != 0U) {
            ft_hle_plot_xy(card, x, y, span, color, alu4, mask, pix32, additive);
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
    int32_t  w_s      = (int32_t)ft_spad_get(card, fp + 1U);
    int32_t  h_s      = (int32_t)ft_spad_get(card, fp + 2U);
    int32_t  rx       = (int32_t)ft_spad_get(card, fp + 3U);
    int32_t  ry       = (int32_t)ft_spad_get(card, fp + 4U);
    uint32_t color    = ft_spad_get(card, fp + 5U);
    uint32_t span     = ft_spad_get(card, fp + 6U);
    uint32_t alu_word = ft_spad_get(card, fp + 7U);
    uint32_t mask     = ft_spad_get(card, fp + 8U);

    if (w_s <= 0 || h_s <= 0 || span == 0U) {
        return;
    }
    uint32_t w = (uint32_t)w_s;
    uint32_t h = (uint32_t)h_s;
    if (w > 4096U) {
        w = 4096U;
    }
    if (h > 4096U) {
        h = 4096U;
    }

    uint8_t alu4  = (uint8_t)(alu_word & 0xFU);
    bool    pix32 = ft_hle_is_32bit(card, alu_word, force_folded);
    uint64_t lim  = (pix32 && !ft_is_multiboard(card)) ? (uint64_t)FT_VRAM_PIXELS_1B_FOLDED
                                                       : (uint64_t)FT_VRAM_PIXELS;

    /* Fast path: solid opaque fill with TV:ALU-SETA (5) and full plane mask */
    bool fast_seta = (!additive) && (alu4 == 5U) &&
                     (pix32 ? (mask == UINT32_C(0xFFFFFFFF)) : ((mask & 0xFFU) == 0xFFU));

    for (uint32_t row = 0U; row < h; row++) {
        int32_t y = ry + (int32_t)row;
        if (y < 0) {
            continue;
        }
        uint64_t row_base = (uint64_t)(uint32_t)y * (uint64_t)span;
        if (fast_seta && rx >= 0) {
            uint64_t start = row_base + (uint64_t)(uint32_t)rx;
            if (start < lim) {
                uint32_t count = w;
                if (start + count > lim) {
                    count = (uint32_t)(lim - start);
                }
                if (pix32) {
                    for (uint32_t col = 0U; col < count; col++) {
                        ft_vram_write_pix32(card, (uint32_t)(start + col), color);
                    }
                } else {
                    memset(&card->vram[(size_t)start], (int)(color & 0xFFU), count);
                }
            }
            continue;
        }
        for (uint32_t col = 0U; col < w; col++) {
            ft_hle_plot_xy(card, rx + (int32_t)col, y, span, color, alu4, mask, pix32, additive);
        }
    }
    card->vram_writes++;
    card->dirty_seq++;
}

/*
 * HLE: DRAW-TRIANGLE / ADD-TRIANGLE (opcodes 12, 255, 256 — 28 words)
 * Verified against Photon ASQ microcode (DRAW-TRIANGLE @#x67BC..#x6850,
 * ADD-TRIANGLE-UNFOLDED @#x35E9..#x3673):
 *   Two-pass top-down integer DDA scanline rasterizer (y = y_top - 1 down to y_bot):
 *     fp+1..5   : Edge L  {denom_l, x_l, dx_int_l, dx_rem_l, err_l}
 *     fp+6..10  : Edge R  {denom_r, x_r, dx_int_r, dx_rem_r, err_r}
 *     fp+11..14 : {color, alu_word, mask, span}
 *     fp+15     : which_edge (>0: replace Edge L for pass 2; <0: replace Edge R; 0: 1-pass)
 *     fp+16..18 : {y_top, y_mid, y_bot}
 *     fp+19..22 : {clip_xmin, clip_xmax, clip_ymin, clip_ymax} (exclusive upper bounds)
 *     fp+23..27 : Edge 3  {denom_3, x_3, dx_int_3, dx_rem_3, err_3}
 */
static void ft_hle_draw_triangle(FrameThrowerCard *card, uint32_t fp, bool force_folded,
                                 bool additive) {
    int32_t  denom_l   = (int32_t)ft_spad_get(card, fp + 1U);
    int32_t  x_l       = (int32_t)ft_spad_get(card, fp + 2U);
    int32_t  dx_i_l    = (int32_t)ft_spad_get(card, fp + 3U);
    int32_t  dx_r_l    = (int32_t)ft_spad_get(card, fp + 4U);
    int32_t  err_l     = (int32_t)ft_spad_get(card, fp + 5U);
    int32_t  denom_r   = (int32_t)ft_spad_get(card, fp + 6U);
    int32_t  x_r       = (int32_t)ft_spad_get(card, fp + 7U);
    int32_t  dx_i_r    = (int32_t)ft_spad_get(card, fp + 8U);
    int32_t  dx_r_r    = (int32_t)ft_spad_get(card, fp + 9U);
    int32_t  err_r     = (int32_t)ft_spad_get(card, fp + 10U);
    uint32_t color     = ft_spad_get(card, fp + 11U);
    uint32_t alu_word  = ft_spad_get(card, fp + 12U);
    uint32_t mask      = ft_spad_get(card, fp + 13U);
    uint32_t span      = ft_spad_get(card, fp + 14U);
    int32_t  which     = (int32_t)ft_spad_get(card, fp + 15U);
    int32_t  y_top     = (int32_t)ft_spad_get(card, fp + 16U);
    int32_t  y_mid     = (int32_t)ft_spad_get(card, fp + 17U);
    int32_t  y_bot     = (int32_t)ft_spad_get(card, fp + 18U);
    int32_t  clip_xmin = (int32_t)ft_spad_get(card, fp + 19U);
    int32_t  clip_xmax = (int32_t)ft_spad_get(card, fp + 20U);
    int32_t  clip_ymin = (int32_t)ft_spad_get(card, fp + 21U);
    int32_t  clip_ymax = (int32_t)ft_spad_get(card, fp + 22U);

    if (span == 0U || clip_xmax <= clip_xmin || clip_ymax <= clip_ymin) {
        return;
    }
    uint8_t alu4  = (uint8_t)(alu_word & 0xFU);
    bool    pix32 = ft_hle_is_32bit(card, alu_word, force_folded);

    int32_t  y          = y_top - 1;
    int32_t  y_target   = y_mid;
    uint32_t total_rows = 0U;

    for (int pass = 0; pass < 2; pass++) {
        if (y < y_bot) {
            break;
        }
        while (y >= y_target && total_rows < 4096U) {
            if (y >= clip_ymin && y < clip_ymax && y >= 0) {
                int32_t xs = (x_l >= clip_xmin) ? x_l : clip_xmin;
                int32_t xe = (x_r <= clip_xmax) ? x_r : clip_xmax;
                if (xs < 0) {
                    xs = 0;
                }
                if (xe > 4096) {
                    xe = 4096;
                }
                for (int32_t x = xs; x < xe; x++) {
                    ft_hle_plot_xy(card, x, y, span, color, alu4, mask, pix32, additive);
                }
            }

            y--;
            total_rows++;

            x_l -= dx_i_l;
            err_l -= dx_r_l;
            if (denom_l > 0) {
                if (err_l < 0) {
                    err_l += denom_l;
                    x_l -= 1;
                } else if (err_l >= denom_l) {
                    err_l -= denom_l;
                    x_l += 1;
                }
            }

            x_r -= dx_i_r;
            err_r -= dx_r_r;
            if (denom_r > 0) {
                if (err_r < 0) {
                    err_r += denom_r;
                    x_r -= 1;
                } else if (err_r >= denom_r) {
                    err_r -= denom_r;
                    x_r += 1;
                }
            }
        }

        y_target = y_bot;
        if (which == 0) {
            break;
        }
        if (which > 0) {
            denom_l = (int32_t)ft_spad_get(card, fp + 23U);
            x_l     = (int32_t)ft_spad_get(card, fp + 24U);
            dx_i_l  = (int32_t)ft_spad_get(card, fp + 25U);
            dx_r_l  = (int32_t)ft_spad_get(card, fp + 26U);
            err_l   = (int32_t)ft_spad_get(card, fp + 27U);
        } else {
            denom_r = (int32_t)ft_spad_get(card, fp + 23U);
            x_r     = (int32_t)ft_spad_get(card, fp + 24U);
            dx_i_r  = (int32_t)ft_spad_get(card, fp + 25U);
            dx_r_r  = (int32_t)ft_spad_get(card, fp + 26U);
            err_r   = (int32_t)ft_spad_get(card, fp + 27U);
        }
        which = 0;
    }
    card->vram_writes++;
    card->dirty_seq++;
}

/*
 * HLE: BITBLT / ADD-BITBLT (opcodes 13, 267 — 18 words)
 * Verified against Photon ASQ microcode (BITBLT @#x6DBC, BITBLT-NO-WRAP-FOLDED @#x6E86..#x6E9C):
 *   w (fp+2), h (fp+9), s_w (fp+12), s_h (fp+13) are signed integers:
 *     (sx, sy) and (dx, dy) always specify the top-left corner;
 *     h < 0 copies |h| rows bottom-to-top, and w < 0 copies |w| columns right-to-left.
 */
static void ft_hle_bitblt(FrameThrowerCard *card, uint32_t fp, bool additive) {
    uint32_t alu_word  = ft_spad_get(card, fp + 1U);
    int32_t  w_s       = (int32_t)ft_spad_get(card, fp + 2U);
    int32_t  sx        = (int32_t)ft_spad_get(card, fp + 3U);
    int32_t  sy        = (int32_t)ft_spad_get(card, fp + 4U);
    int32_t  mx        = (int32_t)ft_spad_get(card, fp + 5U);
    int32_t  my        = (int32_t)ft_spad_get(card, fp + 6U);
    int32_t  dx        = (int32_t)ft_spad_get(card, fp + 7U);
    int32_t  dy        = (int32_t)ft_spad_get(card, fp + 8U);
    int32_t  h_s       = (int32_t)ft_spad_get(card, fp + 9U);
    uint32_t d_span    = ft_spad_get(card, fp + 10U);
    uint32_t mask      = ft_spad_get(card, fp + 11U);
    int32_t  sw_s      = (int32_t)ft_spad_get(card, fp + 12U);
    int32_t  sh_s      = (int32_t)ft_spad_get(card, fp + 13U);
    uint32_t s_phase_x = ft_spad_get(card, fp + 14U);
    uint32_t s_phase_y = ft_spad_get(card, fp + 15U);
    uint32_t m_span    = ft_spad_get(card, fp + 16U);
    uint32_t s_span    = ft_spad_get(card, fp + 17U);

    if (w_s == 0 || h_s == 0 || d_span == 0U || s_span == 0U) {
        return;
    }
    uint32_t w   = (w_s < 0) ? (uint32_t)(-(int64_t)w_s) : (uint32_t)w_s;
    uint32_t h   = (h_s < 0) ? (uint32_t)(-(int64_t)h_s) : (uint32_t)h_s;
    uint32_t s_w = (sw_s < 0) ? (uint32_t)(-(int64_t)sw_s) : (uint32_t)sw_s;
    uint32_t s_h = (sh_s < 0) ? (uint32_t)(-(int64_t)sh_s) : (uint32_t)sh_s;
    if (w > 4096U) {
        w = 4096U;
    }
    if (h > 4096U) {
        h = 4096U;
    }

    uint8_t alu_m1   = (uint8_t)(alu_word & 0xFU);
    uint8_t alu_m0   = (uint8_t)((alu_word >> 4) & 0xFU);
    bool    pix32    = ft_hle_is_32bit(card, alu_word, false);
    uint64_t lim     = (pix32 && !ft_is_multiboard(card)) ? (uint64_t)FT_VRAM_PIXELS_1B_FOLDED
                                                          : (uint64_t)FT_VRAM_PIXELS;
    bool    use_mask = (alu_m1 != alu_m0) && (m_span != 0U);
    bool    tile_x   = (s_w > 0U) && (s_w < w || s_phase_x != 0U);
    bool    tile_y   = (s_h > 0U) && (s_h < h || s_phase_y != 0U);

    /* Authentic Photon ASQ / TV:BITBLT direction semantics (BITBLT-NO-WRAP-FOLDED @#x6E86..#x6E9C):
     *   h_s < 0 copies bottom-to-top; h_s > 0 copies top-to-bottom (even when dy > sy,
     *   which Genera's color:reverse-ramps uses for 1-row downward fill propagation!).
     *   w_s < 0 copies right-to-left; w_s > 0 copies left-to-right. */
    bool rev_y = (h_s < 0);
    bool rev_x = (w_s < 0);

    for (uint32_t yi = 0U; yi < h; yi++) {
        uint32_t row = rev_y ? (h - 1U - yi) : yi;
        int32_t  dst_y = dy + (int32_t)row;
        if (dst_y < 0) {
            continue;
        }
        uint32_t src_row = tile_y ? ((row + s_phase_y) % s_h) : row;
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
            uint32_t src_col = tile_x ? ((col + s_phase_x) % s_w) : col;
            int32_t  src_x = sx + (int32_t)src_col;
            if (src_x < 0) {
                continue;
            }

            uint64_t s_loc = (uint64_t)(uint32_t)src_y * (uint64_t)s_span + (uint64_t)(uint32_t)src_x;
            uint64_t d_loc = (uint64_t)(uint32_t)dst_y * (uint64_t)d_span + (uint64_t)(uint32_t)dst_x;
            if (s_loc >= lim || d_loc >= lim) {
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
                    if (m_loc < (uint64_t)FT_VRAM_PIXELS) {
                        mbit = ft_hle_read_plane_bit(card, (uint32_t)m_loc);
                    }
                }
                eff_alu = (mbit != 0U) ? alu_m1 : alu_m0;
            }

            uint32_t spix = ft_hle_read_pix(card, (uint32_t)s_loc, pix32);
            ft_hle_write_pix(card, (uint32_t)d_loc, spix, eff_alu, mask, pix32, additive);
        }
    }
    card->vram_writes++;
    card->dirty_seq++;
}

/*
 * HLE: INTERBOARD-MOVE (opcode 14 — 11 words, authentic P3 inter-board copy)
 * Verified against interface-routines.ibin (INTERBOARD-BITBLT-STEP):
 *   fp+1  = s_addr      (source pixel start address)
 *   fp+2  = d_addr      (destination pixel start address)
 *   fp+3  = width       (pixels per row)
 *   fp+4  = height      (rows)
 *   fp+5  = s_span      (source row stride in pixels)
 *   fp+6  = d_span      (dest row stride in pixels)
 *   fp+7  = s_inc       (source pixel step: 1 or 4)
 *   fp+8  = d_inc       (dest pixel step: 1 or 4)
 *   fp+9  = src_board   (source component 0..3 broadcast onto P3 interboard bus)
 *   fp+10 = plane_mask  (32-bit plane mask selecting destination board/bits)
 */
static void ft_hle_interboard_move(FrameThrowerCard *card, uint32_t fp) {
    if (!ft_is_multiboard(card)) {
        return;
    }
    uint32_t s_addr    = ft_spad_get(card, fp + 1U);
    uint32_t d_addr    = ft_spad_get(card, fp + 2U);
    uint32_t width     = ft_spad_get(card, fp + 3U);
    uint32_t height    = ft_spad_get(card, fp + 4U);
    uint32_t s_span    = ft_spad_get(card, fp + 5U);
    uint32_t d_span    = ft_spad_get(card, fp + 6U);
    uint32_t s_inc     = ft_spad_get(card, fp + 7U);
    uint32_t d_inc     = ft_spad_get(card, fp + 8U);
    uint32_t src_board = ft_spad_get(card, fp + 9U) & 3U;
    uint32_t mask      = ft_spad_get(card, fp + 10U);

    if (width == 0U || height == 0U || s_span == 0U || d_span == 0U || mask == 0U) {
        return;
    }
    if (s_inc == 0U) {
        s_inc = 1U;
    }
    if (d_inc == 0U) {
        d_inc = 1U;
    }
    if (width > 4096U) {
        width = 4096U;
    }
    if (height > 4096U) {
        height = 4096U;
    }

    for (uint32_t row = 0U; row < height; row++) {
        uint64_t sr = (uint64_t)s_addr + (uint64_t)row * (uint64_t)s_span;
        uint64_t dr = (uint64_t)d_addr + (uint64_t)row * (uint64_t)d_span;
        for (uint32_t col = 0U; col < width; col++) {
            uint64_t sp = sr + (uint64_t)col * (uint64_t)s_inc;
            uint64_t dp = dr + (uint64_t)col * (uint64_t)d_inc;
            if (sp >= (uint64_t)FT_VRAM_PIXELS || dp >= (uint64_t)FT_VRAM_PIXELS) {
                continue;
            }
            uint32_t b    = (uint32_t)ft_vram_read_comp(card, (uint32_t)sp, src_board);
            uint32_t bcast = b | (b << 8) | (b << 16) | (b << 24);
            uint32_t dval = ft_vram_read_pix32(card, (uint32_t)dp);
            ft_vram_write_pix32(card, (uint32_t)dp, (dval & ~mask) | (bcast & mask));
        }
    }
    card->vram_writes++;
    card->dirty_seq++;
}

/*
 * Read a 32-bit Photon font word from VRAM:
 *   - 1-board (:SINGLE-BOARD, opcodes 15/19/261/265): 32-bit word index
 *     (s_origin + row * s_span + col) directly in 8 MiB VRAM.
 *   - 4-board (:FOUR-BOARD, opcodes 16/20/262/266): 4 consecutive 8-bit bytes
 *     in the Alpha channel (component 3) of %extra-alpha-buffer at
 *     (s_origin + row * (s_span * 4) + col * 4).
 */
static inline uint32_t ft_hle_read_font_word(const FrameThrowerCard *card,
                                             uint32_t s_origin, uint32_t s_span,
                                             uint32_t row, uint32_t col,
                                             bool four_board) {
    if (four_board && ft_is_multiboard(card)) {
        uint64_t p = (uint64_t)s_origin +
                     (uint64_t)row * (uint64_t)s_span * 4U +
                     (uint64_t)col * 4U;
        if (p + 3U >= (uint64_t)FT_VRAM_PIXELS) {
            return 0U;
        }
        uint32_t b0 = (uint32_t)ft_vram_read_comp(card, (uint32_t)p + 0U, 3U);
        uint32_t b1 = (uint32_t)ft_vram_read_comp(card, (uint32_t)p + 1U, 3U);
        uint32_t b2 = (uint32_t)ft_vram_read_comp(card, (uint32_t)p + 2U, 3U);
        uint32_t b3 = (uint32_t)ft_vram_read_comp(card, (uint32_t)p + 3U, 3U);
        return b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
    }
    uint64_t widx = (uint64_t)s_origin + (uint64_t)row * (uint64_t)s_span + (uint64_t)col;
    uint64_t lim  = ft_is_multiboard(card) ? (uint64_t)FT_VRAM_PIXELS
                                           : (uint64_t)FT_VRAM_PIXELS_1B_FOLDED;
    if (widx >= lim) {
        return 0U;
    }
    return ft_vram_read_pix32(card, (uint32_t)widx);
}

/*
 * HLE: BITBLT-CHAR / ADD-CHAR (opcodes 15, 16, 261, 262 — 8 words)
 * Verified against photon.lisp.~119~ and interface-routines.ibin.~16~:
 *   Each glyph consists of `height` consecutive 32-bit scanline bitmask words
 *   at word index `s_loc` (1B) or Alpha-channel pixel base `s_loc << 2` (4B),
 *   LSB = leftmost pixel (bit 0 = col 0 .. bit 31 = col 31).
 */
static void ft_hle_bitblt_char(FrameThrowerCard *card, uint32_t fp,
                               bool four_board, bool additive) {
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
    uint8_t  alu4  = (uint8_t)(alu_word & 0xFU);
    bool     pix32 = ft_hle_is_32bit(card, alu_word, false);
    uint64_t lim   = (pix32 && !ft_is_multiboard(card)) ? (uint64_t)FT_VRAM_PIXELS_1B_FOLDED
                                                        : (uint64_t)FT_VRAM_PIXELS;
    uint32_t base  = (four_board && ft_is_multiboard(card)) ? (s_loc << 2) : s_loc;

    for (uint32_t row = 0U; row < height; row++) {
        uint32_t bits = ft_hle_read_font_word(card, base, 1U, 0U, row, four_board);
        if (bits == 0U) {
            continue;
        }
        uint64_t d_row = (uint64_t)d_loc + (uint64_t)row * (uint64_t)span;
        for (uint32_t col = 0U; bits != 0U; col++, bits >>= 1) {
            if ((bits & 1U) != 0U) {
                uint64_t dst_p = d_row + (uint64_t)col;
                if (dst_p < lim) {
                    ft_hle_write_pix(card, (uint32_t)dst_p, color, alu4, mask, pix32, additive);
                }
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
    int32_t  w_s          = (int32_t)ft_spad_get(card, fp + 3U);
    int32_t  h_s          = (int32_t)ft_spad_get(card, fp + 4U);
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

    if (w_s <= 0 || h_s <= 0 || d_span == 0U || s_span == 0U) {
        return;
    }
    uint32_t w = (uint32_t)w_s;
    uint32_t h = (uint32_t)h_s;
    if (w > 4096U) {
        w = 4096U;
    }
    if (h > 4096U) {
        h = 4096U;
    }
    uint8_t  alu4  = (uint8_t)(alu_word & 0xFU);
    bool     pix32 = ft_hle_is_32bit(card, alu_word, false);
    uint64_t lim   = (pix32 && !ft_is_multiboard(card)) ? (uint64_t)FT_VRAM_PIXELS_1B_FOLDED
                                                        : (uint64_t)FT_VRAM_PIXELS;
    bool     tile  = (s_w > 0U && s_h > 0U);

    for (uint32_t row = 0U; row < h; row++) {
        uint32_t sr = tile ? ((row + s_phase_y) % s_h) : row;
        uint64_t s_row = (uint64_t)s_loc + (uint64_t)sr * (uint64_t)s_span;
        uint64_t d_row = (uint64_t)d_loc + (uint64_t)row * (uint64_t)d_span;
        for (uint32_t col = 0U; col < w; col++) {
            uint64_t dst_p = d_row + (uint64_t)col;
            if (dst_p >= lim) {
                continue;
            }
            uint32_t sc = tile ? ((col + s_phase_x) % s_w) : col;
            uint64_t src_p = s_row + (uint64_t)sc;
            uint32_t bit = (src_p < (uint64_t)FT_VRAM_PIXELS)
                               ? ft_hle_read_plane_bit(card, (uint32_t)src_p)
                               : 0U;
            if (stipple_mode == 13U) {
                uint32_t c = (bit != 0U) ? color_a : color_b;
                ft_hle_write_pix(card, (uint32_t)dst_p, c, alu4, mask, pix32, additive);
            } else if (stipple_mode == 15U) {
                if (bit == 0U) {
                    ft_hle_write_pix(card, (uint32_t)dst_p, color_a, alu4, mask, pix32, additive);
                }
            } else {
                if (bit != 0U) {
                    ft_hle_write_pix(card, (uint32_t)dst_p, color_a, alu4, mask, pix32, additive);
                }
            }
        }
    }
    card->vram_writes++;
    card->dirty_seq++;
}

/*
 * HLE: DRAW-STRING / ADD-STRING (opcodes 19, 20, 265, 266 — 12 words + PUSH-DATA-ARRAY)
 * Verified against photon.lisp.~119~ (%%photon-font-*) and interface-routines.ibin.~16~:
 *   Font header at s_origin:
 *     [0] format (1), [1] n_chars, [2] table_offset (5), [3] row_length, [4] char_height
 *   Per-character descriptor at linear index (table_offset + ch):
 *     bit 0       = exists?
 *     bits <6:1>  = char_width (0..63)
 *     bits <11:7> = char_kern  (5-bit signed two's complement, -16..+15)
 *     bits <31:12>= char_offset (20-bit linear word index of first scanline)
 *   fp+8 (`top_kern`) is top-clipping scanline offset (0 when unclipped).
 */
static void ft_hle_draw_string(FrameThrowerCard *card, uint32_t fp,
                               bool four_board, bool additive) {
    uint32_t alu_word    = ft_spad_get(card, fp + 1U);
    uint32_t mask        = ft_spad_get(card, fp + 2U);
    uint32_t color       = ft_spad_get(card, fp + 3U);
    uint32_t s_origin    = ft_spad_get(card, fp + 4U);
    uint32_t d_loc       = ft_spad_get(card, fp + 5U);
    uint32_t s_span      = ft_spad_get(card, fp + 6U);
    uint32_t d_span      = ft_spad_get(card, fp + 7U);
    uint32_t top_kern    = ft_spad_get(card, fp + 8U);
    uint32_t char_height = ft_spad_get(card, fp + 9U);
    uint32_t n_chars     = ft_spad_get(card, fp + 10U);
    uint32_t str_ptr     = ft_spad_get(card, fp + 11U);

    if (n_chars == 0U || char_height == 0U || s_span == 0U || d_span == 0U) {
        return;
    }
    if (n_chars > 4096U) {
        n_chars = 4096U;
    }
    if (char_height > 256U) {
        char_height = 256U;
    }

    uint32_t fmt      = ft_hle_read_font_word(card, s_origin, s_span, 0U, 0U, four_board);
    uint32_t n_font   = ft_hle_read_font_word(card, s_origin, s_span, 0U, 1U, four_board);
    uint32_t tbl_off  = ft_hle_read_font_word(card, s_origin, s_span, 0U, 2U, four_board);
    uint32_t row_len  = ft_hle_read_font_word(card, s_origin, s_span, 0U, 3U, four_board);
    if (fmt != 1U || row_len == 0U || row_len > 65536U) {
        return;
    }

    uint8_t alu4  = (uint8_t)(alu_word & 0xFU);
    bool    pix32 = ft_hle_is_32bit(card, alu_word, false);
    int64_t lim   = (pix32 && !ft_is_multiboard(card)) ? (int64_t)FT_VRAM_PIXELS_1B_FOLDED
                                                       : (int64_t)FT_VRAM_PIXELS;
    int32_t cur_x = 0;

    for (uint32_t i = 0U; i < n_chars; i++) {
        uint32_t ch = ft_spad_get(card, str_ptr + i) & 0xFFFFU;
        if (n_font > 0U && ch >= n_font) {
            continue;
        }
        uint32_t d_idx = tbl_off + ch;
        uint32_t desc  = ft_hle_read_font_word(card, s_origin, s_span,
                                               d_idx / row_len, d_idx % row_len, four_board);
        if ((desc & 1U) == 0U) {
            continue;
        }
        uint32_t char_w   = (desc >> 1) & 0x3FU;
        uint32_t kern_raw = (desc >> 7) & 0x1FU;
        int32_t  kern     = (int32_t)(kern_raw & 0x0FU) - (int32_t)(kern_raw & 0x10U);
        uint32_t g_base   = ((desc >> 12) & UINT32_C(0x000FFFFF)) + top_kern;

        for (uint32_t y = 0U; y < char_height; y++) {
            uint32_t g_idx = g_base + y;
            uint32_t bits  = ft_hle_read_font_word(card, s_origin, s_span,
                                                   g_idx / row_len, g_idx % row_len, four_board);
            if (bits == 0U) {
                continue;
            }
            int64_t row_dst = (int64_t)d_loc + (int64_t)y * (int64_t)d_span +
                              (int64_t)cur_x + (int64_t)kern;
            for (uint32_t col = 0U; bits != 0U; col++, bits >>= 1) {
                if ((bits & 1U) != 0U) {
                    int64_t dst_p = row_dst + (int64_t)col;
                    if (dst_p >= 0 && dst_p < lim) {
                        ft_hle_write_pix(card, (uint32_t)dst_p, color, alu4, mask, pix32, additive);
                    }
                }
            }
        }
        cur_x += (int32_t)char_w;
    }
    card->vram_writes++;
    card->dirty_seq++;
}

static void ft_hle_circle_span(FrameThrowerCard *card, int32_t x0, int32_t x1,
                               int32_t y, int32_t cl, int32_t ct, int32_t cr, int32_t cb,
                               uint32_t span, uint32_t color, uint8_t alu4, uint32_t mask,
                               bool pix32, bool additive) {
    if (y < ct || y >= cb || y < 0) {
        return;
    }
    if (x0 < cl) {
        x0 = cl;
    }
    if (x1 >= cr) {
        x1 = cr - 1;
    }
    if (x0 < 0) {
        x0 = 0;
    }
    for (int32_t x = x0; x <= x1; x++) {
        ft_hle_plot_xy(card, x, y, span, color, alu4, mask, pix32, additive);
    }
}

static void ft_hle_circle_pt(FrameThrowerCard *card, int32_t x, int32_t y,
                             int32_t cl, int32_t ct, int32_t cr, int32_t cb,
                             uint32_t span, uint32_t color, uint8_t alu4, uint32_t mask,
                             bool pix32, bool additive) {
    if (x < cl || x >= cr || y < ct || y >= cb) {
        return;
    }
    ft_hle_plot_xy(card, x, y, span, color, alu4, mask, pix32, additive);
}

/* HLE: DRAW-CIRCLE / DRAW-CIRCLE-OUTLINE / ADD-CIRCLE* (opcodes 251..254, 275..278 — 12 words) */
static void ft_hle_draw_circle(FrameThrowerCard *card, uint32_t fp, bool filled,
                               bool force_folded, bool additive) {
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

    if (span == 0U || radius < 0 || cr <= cl || cb <= ct) {
        return;
    }
    if (radius > 4096) {
        radius = 4096;
    }

    uint8_t alu4  = (uint8_t)(alu_word & 0xFU);
    bool    pix32 = ft_hle_is_32bit(card, alu_word, force_folded);

    if (filled) {
        int64_t r2 = (int64_t)radius * (int64_t)radius;
        for (int32_t dy = -radius; dy <= radius; dy++) {
            int32_t y = cy + dy;
            if (y < ct || y >= cb || y < 0) {
                continue;
            }
            int64_t rem = r2 - (int64_t)dy * (int64_t)dy;
            int32_t dx = 0;
            while (((int64_t)(dx + 1) * (int64_t)(dx + 1)) <= rem) {
                dx++;
            }
            ft_hle_circle_span(card, cx - dx, cx + dx, y, cl, ct, cr, cb,
                               span, color, alu4, mask, pix32, additive);
        }
    } else {
        int32_t x = radius;
        int32_t y = 0;
        int32_t d = 1 - radius;
        while (x >= y) {
            ft_hle_circle_pt(card, cx + x, cy + y, cl, ct, cr, cb, span, color, alu4, mask, pix32, additive);
            if (x != 0) {
                ft_hle_circle_pt(card, cx - x, cy + y, cl, ct, cr, cb, span, color, alu4, mask, pix32, additive);
            }
            if (y != 0) {
                ft_hle_circle_pt(card, cx + x, cy - y, cl, ct, cr, cb, span, color, alu4, mask, pix32, additive);
                if (x != 0) {
                    ft_hle_circle_pt(card, cx - x, cy - y, cl, ct, cr, cb, span, color, alu4, mask, pix32, additive);
                }
            }
            if (x != y) {
                ft_hle_circle_pt(card, cx + y, cy + x, cl, ct, cr, cb, span, color, alu4, mask, pix32, additive);
                if (y != 0) {
                    ft_hle_circle_pt(card, cx - y, cy + x, cl, ct, cr, cb, span, color, alu4, mask, pix32, additive);
                }
                if (x != 0) {
                    ft_hle_circle_pt(card, cx + y, cy - x, cl, ct, cr, cb, span, color, alu4, mask, pix32, additive);
                    if (y != 0) {
                        ft_hle_circle_pt(card, cx - y, cy - x, cl, ct, cr, cb, span, color, alu4, mask, pix32, additive);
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
 * Executes Milestone 4b handshake opcodes {1..8}, authentic 4-board interboard
 * test/move opcodes {4..6, 14}, and Milestone 4c accelerated 2D drawing opcodes
 * across all 4 Photon boards' unified 32 MiB VRAM.
 */
static void ft_drain_main_queue(FrameThrowerCard *card, bool from_vblank) {
    if (card == NULL || !ft_asq_is_running(card)) {
        return;
    }

    uint32_t fp = ft_spad_get(card, FT_SPAD_FRAME_POINTER) & (FT_SPAD_WORDS - 1U);
    if (fp < FT_SPAD_MAIN_QUEUE || fp > FT_SPAD_MAIN_QUEUE_END) {
        fp = FT_SPAD_MAIN_QUEUE;
        ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
    }

    for (uint32_t step = 0U; step < FT_MAX_HLE_STEPS_PER_DRAIN; step++) {
        uint32_t op = ft_spad_get(card, fp);

        switch (op) {
        case FT_OP_EXECUTE_WAIT:
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            return;

        case FT_OP_EXECUTE_INDIRECT: {
            uint32_t target = ft_spad_get(card, fp + 1U) & (FT_SPAD_WORDS - 1U);
            fp = target;
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;
        }

        case FT_OP_SYNC_INTR_INIT: {
            /* Clear VIDEO-CONFIGURATION.SOFT-SPARE (bit 14) on all active Photons so
             * ENSURE-SYNC-VIDEO-CLOCKS succeeds cleanly across every board. */
            for (uint32_t b = 0U; b < card->num_photons; b++) {
                card->boards[b].video_config &= ~FT_VC_SOFT_SPARE;
            }
            uint32_t bfp = ft_spad_get(card, FT_SPAD_BIT_FRAME_POINTER);
            if (bfp == 0U && ft_spad_get(card, FT_SPAD_BIT_QUEUE) != 0U) {
                ft_spad_set_all(card, FT_SPAD_BIT_FRAME_POINTER, FT_SPAD_BIT_QUEUE);
            }
            fp = (fp + 2U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            card->dirty_seq++;
            break;
        }

        case FT_OP_INTERBOARD_TEST:
        case FT_OP_INTERBOARD_TEST_SLOW_SRC:
        case FT_OP_INTERBOARD_TEST_SLOW_DST:
            ft_hle_interboard_test(card, fp);
            fp = (fp + 2U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_WAIT_VSYNC_RISING:
            if (from_vblank) {
                from_vblank = false;
                card->vsync_wait_pending = false;
                fp = (fp + 1U) & (FT_SPAD_WORDS - 1U);
                ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
                card->hle_cmds_executed++;
                break;
            }
            card->vsync_wait_pending = true;
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            return;

        case FT_OP_WAIT_VSYNC_ON:
            if (from_vblank || ((card->boards[0].video_config & FT_VC_VERTICAL) != 0U)) {
                from_vblank = false;
                card->vsync_wait_pending = false;
                fp = (fp + 1U) & (FT_SPAD_WORDS - 1U);
                ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
                card->hle_cmds_executed++;
                break;
            }
            card->vsync_wait_pending = true;
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            return;

        case FT_OP_DRAW_LINE_UNFOLDED:
            ft_hle_draw_line(card, fp, false, false);
            fp = (fp + 10U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_DRAW_LINE_FOLDED:
            ft_hle_draw_line(card, fp, true, false);
            fp = (fp + 10U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_LINE_FOLDED:
            ft_hle_draw_line(card, fp, true, true);
            fp = (fp + 10U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_LINE_UNFOLDED:
            ft_hle_draw_line(card, fp, false, true);
            fp = (fp + 10U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_DRAW_RECTANGLE:
            ft_hle_draw_rect(card, fp, false, false);
            fp = (fp + 9U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_RECTANGLE_FOLDED:
            ft_hle_draw_rect(card, fp, true, true);
            fp = (fp + 9U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_RECTANGLE_UNFOLDED:
            ft_hle_draw_rect(card, fp, false, true);
            fp = (fp + 9U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_DRAW_TRIANGLE:
            ft_hle_draw_triangle(card, fp, false, false);
            fp = (fp + 28U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_TRIANGLE_FOLDED:
            ft_hle_draw_triangle(card, fp, true, true);
            fp = (fp + 28U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_TRIANGLE_UNFOLDED:
            ft_hle_draw_triangle(card, fp, false, true);
            fp = (fp + 28U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_BITBLT:
            ft_hle_bitblt(card, fp, false);
            fp = (fp + 18U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_BITBLT:
            ft_hle_bitblt(card, fp, true);
            fp = (fp + 18U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_INTERBOARD_MOVE:
            ft_hle_interboard_move(card, fp);
            fp = (fp + 11U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_BITBLT_CHAR:
            ft_hle_bitblt_char(card, fp, false, false);
            fp = (fp + 8U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_BITBLT_CHAR_4B:
            ft_hle_bitblt_char(card, fp, true, false);
            fp = (fp + 8U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_CHAR:
            ft_hle_bitblt_char(card, fp, false, true);
            fp = (fp + 8U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_CHAR_4B:
            ft_hle_bitblt_char(card, fp, true, true);
            fp = (fp + 8U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_BITBLT_STIPPLE:
        case FT_OP_BITBLT_STIPPLE_4B:
            ft_hle_bitblt_stipple(card, fp, false);
            fp = (fp + 16U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_STIPPLE:
        case FT_OP_ADD_STIPPLE_4B:
            ft_hle_bitblt_stipple(card, fp, true);
            fp = (fp + 16U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_DRAW_STRING:
            ft_hle_draw_string(card, fp, false, false);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_DRAW_STRING_4B:
            ft_hle_draw_string(card, fp, true, false);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_STRING:
            ft_hle_draw_string(card, fp, false, true);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_STRING_4B:
            ft_hle_draw_string(card, fp, true, true);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_DRAW_CIRCLE_OUTLINE_FOLDED:
            ft_hle_draw_circle(card, fp, false, true, false);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_DRAW_CIRCLE_OUTLINE_UNFOLDED:
            ft_hle_draw_circle(card, fp, false, false, false);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_DRAW_CIRCLE_FOLDED:
            ft_hle_draw_circle(card, fp, true, true, false);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_DRAW_CIRCLE_UNFOLDED:
            ft_hle_draw_circle(card, fp, true, false, false);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_CIRCLE_FOLDED:
            ft_hle_draw_circle(card, fp, true, true, true);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_CIRCLE_UNFOLDED:
            ft_hle_draw_circle(card, fp, true, false, true);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_CIRCLE_OUTLINE_FOLDED:
            ft_hle_draw_circle(card, fp, false, true, true);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        case FT_OP_ADD_CIRCLE_OUTLINE_UNFOLDED:
            ft_hle_draw_circle(card, fp, false, false, true);
            fp = (fp + 12U) & (FT_SPAD_WORDS - 1U);
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            card->hle_cmds_executed++;
            break;

        default:
            if (op != 0U) {
                ft_spad_set_all(card, FT_SPAD_ERROR_FLAG, op);
                ft_spad_set_all(card, FT_SPAD_ERROR_PC, fp);
            }
            ft_spad_set_all(card, FT_SPAD_FRAME_POINTER, fp);
            return;
        }
    }
}

/* ========================================================================== *
 * 5. 4-Board VRAM Address Translation & MODE-0 DP/Fill Access                *
 * ========================================================================== */

static uint32_t ft_vram_mode_read(const FrameThrowerCard *card, uint32_t mode_reg,
                                  uint32_t seg_w) {
    uint32_t addr_mode = mode_reg & FT_DMM_ADDR_MODE_MASK;
    bool     mb        = ft_is_multiboard(card);

    switch (addr_mode) {
    case FT_ADDR_MODE_PIXEL:
        return ft_vram_read_pix32(card, seg_w);

    case FT_ADDR_MODE_8BIT:
    case FT_ADDR_MODE_8BIT_COMP: {
        if (!mb) {
            uint32_t off = (seg_w & UINT32_C(0x1FFFFF)) * 4U;
            return ft_le32_read(&card->vram[off]);
        }
        uint32_t comp = (addr_mode == FT_ADDR_MODE_8BIT_COMP)
                            ? ((mode_reg & FT_DMM_COMPONENT_MASK) >> FT_DMM_COMPONENT_SHIFT)
                            : ((seg_w >> 22) & 3U);
        uint32_t widx = seg_w & UINT32_C(0x3FFFFF);
        uint32_t base = widx * 4U;
        uint32_t res  = 0U;
        for (uint32_t k = 0U; k < 4U; k++) {
            uint32_t byte = ft_vram_read_comp(card, base + k, comp);
            res |= (byte << (k * 8U));
        }
        return res;
    }

    case FT_ADDR_MODE_PLANE: {
        uint32_t plane = mb ? ((seg_w >> 19) & 31U) : ((seg_w >> 19) & 7U);
        uint32_t comp  = mb ? (plane >> 3) : 0U;
        uint8_t  bit   = (uint8_t)(1U << (plane & 7U));
        uint32_t widx  = seg_w & UINT32_C(0x7FFFF);
        uint32_t base  = widx * 32U;
        uint32_t res   = 0U;
        for (uint32_t b = 0U; b < 32U; b++) {
            if ((ft_vram_read_comp(card, base + b, comp) & bit) != 0U) {
                res |= (UINT32_C(1) << b);
            }
        }
        return res;
    }

    case FT_ADDR_MODE_16BIT:
    case FT_ADDR_MODE_16BIT_COMP: {
        if (!mb) {
            uint32_t off = (seg_w & UINT32_C(0x1FFFFF)) * 4U;
            return ft_le32_read(&card->vram[off]);
        }
        uint32_t half = (addr_mode == FT_ADDR_MODE_16BIT_COMP)
                            ? ((((mode_reg & FT_DMM_COMPONENT_MASK) >> FT_DMM_COMPONENT_SHIFT) >> 1) & 1U)
                            : ((seg_w >> 23) & 1U);
        uint32_t widx = seg_w & UINT32_C(0x7FFFFF);
        uint32_t base = widx * 2U;
        uint32_t res  = 0U;
        for (uint32_t k = 0U; k < 2U; k++) {
            uint32_t p  = (base + k) & (FT_VRAM_PIXELS - 1U);
            uint32_t lo = card->vram[p * 4U + half * 2U];
            uint32_t hi = card->vram[p * 4U + half * 2U + 1U];
            res |= ((lo | (hi << 8)) << (k * 16U));
        }
        return res;
    }

    case FT_ADDR_MODE_4BIT: {
        uint32_t grp   = mb ? ((seg_w >> 21) & 7U) : ((seg_w >> 21) & 1U);
        uint32_t widx  = seg_w & UINT32_C(0x1FFFFF);
        uint32_t base  = widx * 8U;
        uint32_t shift = (grp & 1U) * 4U;
        uint32_t comp  = mb ? (grp >> 1) : 0U;
        uint32_t res   = 0U;
        for (uint32_t k = 0U; k < 8U; k++) {
            uint8_t val = ft_vram_read_comp(card, base + k, comp);
            res |= (((uint32_t)((val >> shift) & 0x0FU)) << (k * 4U));
        }
        return res;
    }

    case FT_ADDR_MODE_2BIT: {
        uint32_t grp   = mb ? ((seg_w >> 20) & 15U) : ((seg_w >> 20) & 3U);
        uint32_t widx  = seg_w & UINT32_C(0x0FFFFF);
        uint32_t base  = widx * 16U;
        uint32_t shift = (grp & 3U) * 2U;
        uint32_t comp  = mb ? (grp >> 2) : 0U;
        uint32_t res   = 0U;
        for (uint32_t k = 0U; k < 16U; k++) {
            uint8_t val = ft_vram_read_comp(card, base + k, comp);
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
    uint8_t  alu4      = (uint8_t)(card->dp_alu[proc] & 0xFU);
    uint32_t pmask     = card->dp_plane_mask[proc];
    bool     mb        = ft_is_multiboard(card);

    switch (addr_mode) {
    case FT_ADDR_MODE_PIXEL: {
        uint32_t p   = seg_w & (mb ? (FT_VRAM_PIXELS - 1U) : (FT_VRAM_PIXELS_1B_FOLDED - 1U));
        uint32_t dst = ft_vram_read_pix32(card, p);
        uint32_t out = (dst & ~pmask) | (ft_alu4_eval(alu4, val, dst) & pmask);
        ft_vram_write_pix32(card, p, out);
        break;
    }

    case FT_ADDR_MODE_8BIT:
    case FT_ADDR_MODE_8BIT_COMP: {
        uint32_t comp  = mb ? ((addr_mode == FT_ADDR_MODE_8BIT_COMP)
                                   ? ((mode_reg & FT_DMM_COMPONENT_MASK) >> FT_DMM_COMPONENT_SHIFT)
                                   : ((seg_w >> 22) & 3U))
                            : 0U;
        uint32_t widx  = mb ? (seg_w & UINT32_C(0x3FFFFF)) : (seg_w & UINT32_C(0x1FFFFF));
        uint32_t base  = widx * 4U;
        uint32_t cmask = (pmask >> (comp * 8U)) & 0xFFU;
        for (uint32_t k = 0U; k < 4U; k++) {
            uint32_t s8  = (val >> (k * 8U)) & 0xFFU;
            uint32_t d8  = ft_vram_read_comp(card, base + k, comp);
            uint32_t out = (d8 & ~cmask) | (ft_alu4_eval(alu4, s8, d8) & cmask);
            ft_vram_write_comp(card, base + k, comp, (uint8_t)out);
        }
        break;
    }

    case FT_ADDR_MODE_PLANE: {
        uint32_t plane = mb ? ((seg_w >> 19) & 31U) : ((seg_w >> 19) & 7U);
        if (((pmask >> plane) & 1U) == 0U) {
            break;
        }
        uint32_t comp = mb ? (plane >> 3) : 0U;
        uint8_t  bit  = (uint8_t)(1U << (plane & 7U));
        uint32_t widx = seg_w & UINT32_C(0x7FFFF);
        uint32_t base = widx * 32U;
        for (uint32_t b = 0U; b < 32U; b++) {
            uint32_t p  = (base + b) & (FT_VRAM_PIXELS - 1U);
            uint32_t sb = (val >> b) & 1U;
            uint8_t  cv = ft_vram_read_comp(card, p, comp);
            uint32_t db = (cv & bit) ? 1U : 0U;
            uint32_t ob = ft_alu4_eval(alu4, sb, db) & 1U;
            if (ob != 0U) {
                cv |= bit;
            } else {
                cv &= (uint8_t)~bit;
            }
            ft_vram_write_comp(card, p, comp, cv);
        }
        break;
    }

    case FT_ADDR_MODE_16BIT:
    case FT_ADDR_MODE_16BIT_COMP: {
        if (!mb) {
            uint32_t off = (seg_w & UINT32_C(0x1FFFFF)) * 4U;
            uint32_t dst = ft_le32_read(&card->vram[off]);
            uint32_t out = (dst & ~pmask) | (ft_alu4_eval(alu4, val, dst) & pmask);
            ft_le32_write(&card->vram[off], out);
            break;
        }
        uint32_t half  = (addr_mode == FT_ADDR_MODE_16BIT_COMP)
                             ? ((((mode_reg & FT_DMM_COMPONENT_MASK) >> FT_DMM_COMPONENT_SHIFT) >> 1) & 1U)
                             : ((seg_w >> 23) & 1U);
        uint32_t widx  = seg_w & UINT32_C(0x7FFFFF);
        uint32_t base  = widx * 2U;
        uint32_t hmask = (pmask >> (half * 16U)) & 0xFFFFU;
        for (uint32_t k = 0U; k < 2U; k++) {
            uint32_t p   = (base + k) & (FT_VRAM_PIXELS - 1U);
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
        uint32_t grp   = mb ? ((seg_w >> 21) & 7U) : ((seg_w >> 21) & 1U);
        uint32_t widx  = seg_w & UINT32_C(0x1FFFFF);
        uint32_t base  = widx * 8U;
        uint32_t shift = (grp & 1U) * 4U;
        uint32_t comp  = mb ? (grp >> 1) : 0U;
        uint32_t nmask = (pmask >> (grp * 4U)) & 0x0FU;
        for (uint32_t k = 0U; k < 8U; k++) {
            uint32_t s4  = (val >> (k * 4U)) & 0x0FU;
            uint32_t p   = (base + k) & (FT_VRAM_PIXELS - 1U);
            uint8_t  cv  = ft_vram_read_comp(card, p, comp);
            uint32_t d4  = (cv >> shift) & 0x0FU;
            uint32_t out = (d4 & ~nmask) | (ft_alu4_eval(alu4, s4, d4) & nmask);
            cv = (uint8_t)((cv & ~(0x0FU << shift)) | (out << shift));
            ft_vram_write_comp(card, p, comp, cv);
        }
        break;
    }

    case FT_ADDR_MODE_2BIT: {
        uint32_t grp   = mb ? ((seg_w >> 20) & 15U) : ((seg_w >> 20) & 3U);
        uint32_t widx  = seg_w & UINT32_C(0x0FFFFF);
        uint32_t base  = widx * 16U;
        uint32_t shift = (grp & 3U) * 2U;
        uint32_t comp  = mb ? (grp >> 2) : 0U;
        uint32_t gmask = (pmask >> (grp * 2U)) & 0x03U;
        for (uint32_t k = 0U; k < 16U; k++) {
            uint32_t s2  = (val >> (k * 2U)) & 0x03U;
            uint32_t p   = (base + k) & (FT_VRAM_PIXELS - 1U);
            uint8_t  cv  = ft_vram_read_comp(card, p, comp);
            uint32_t d2  = (cv >> shift) & 0x03U;
            uint32_t out = (d2 & ~gmask) | (ft_alu4_eval(alu4, s2, d2) & gmask);
            cv = (uint8_t)((cv & ~(0x03U << shift)) | (out << shift));
            ft_vram_write_comp(card, p, comp, cv);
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

    uint32_t proc   = (card->boards[0].display_mem_mode[0] & FT_DMM_DP_PROCESS_BIT) ? 1U : 0U;
    uint8_t  alu4   = (uint8_t)(card->dp_alu[proc] & 0xFU);
    uint32_t pmask  = card->dp_plane_mask[proc];
    uint32_t col_a  = card->dp_fill_data_a[proc];
    uint32_t col_b  = card->dp_fill_data_b[proc];
    bool     pix32  = ft_is_multiboard(card) || ft_is_folded(card, proc);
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
        ft_hle_write_pix(card, base_p + b, src, alu4, pmask, pix32, false);
    }
    card->vram_writes++;
    card->dirty_seq++;
    return true;
}

/* ========================================================================== *
 * 6. Per-Board RAMDAC Indirect Protocol & Local/Global Device Access         *
 * ========================================================================== */

static uint32_t ft_ramdac_read_port(PhotonBoard *pb, bool primary_port) {
    uint32_t addr = pb->ramdac_addr & 0x3FFU;
    uint32_t out  = 0U;
    if ((pb->main_control & FT_MC_RAMDAC_READ_ENA) != 0U) {
        if (primary_port) {
            out = pb->ramdac_primary[addr];
        } else if (addr < FT_RAMDAC_ALT_ENTRIES) {
            out = pb->ramdac_alt[addr];
        } else if (addr >= 0x100U && addr < 0x100U + FT_RAMDAC_OVL_ENTRIES) {
            out = pb->ramdac_ovl[addr - 0x100U];
        } else if (addr >= 0x200U && addr < 0x200U + FT_RAMDAC_CTRL_ENTRIES) {
            out = pb->ramdac_ctrl[addr - 0x200U];
        }
    }
    pb->ramdac_addr = (addr + 1U) & 0x3FFU;
    return out;
}

static void ft_ramdac_write_port(FrameThrowerCard *card, PhotonBoard *pb,
                                 bool primary_port, uint32_t val) {
    uint32_t addr = pb->ramdac_addr & 0x3FFU;
    if (primary_port) {
        pb->ramdac_primary[addr] = val;
    } else if (addr < FT_RAMDAC_ALT_ENTRIES) {
        pb->ramdac_alt[addr] = val;
    } else if (addr >= 0x100U && addr < 0x100U + FT_RAMDAC_OVL_ENTRIES) {
        pb->ramdac_ovl[addr - 0x100U] = val;
    } else if (addr >= 0x200U && addr < 0x200U + FT_RAMDAC_CTRL_ENTRIES) {
        uint32_t idx = addr - 0x200U;
        if (idx != 0U) { /* 0x200 ID-REG is read-only */
            pb->ramdac_ctrl[idx] = val;
        }
    }
    pb->ramdac_addr = (addr + 1U) & 0x3FFU;
    card->dirty_seq++;
}

static bool ft_board_dev_read_word(FrameThrowerCard *card, uint32_t slot,
                                   uint32_t dev_w, uint32_t *out) {
    PhotonBoard *pb = &card->boards[slot];

    /* 32 KW Scratchpad (0x00000..0x07FFF) */
    if (dev_w < FT_SPAD_WORDS) {
        *out = pb->scratchpad[dev_w];
        return true;
    }

    /* ID-PROM (0x40000..0x4001F, 32 bytes in <7:0>) */
    if (dev_w >= FT_DEV_ID_PROM_BASE && dev_w < FT_DEV_ID_PROM_BASE + 32U) {
        *out = ft_id_prom_byte(slot, dev_w - FT_DEV_ID_PROM_BASE);
        return true;
    }

    /* DISPLAY-MEMORY-MODE-0..7 (0x40200..0x40207) */
    if (dev_w >= FT_DEV_DISP_MEM_MODE_0 && dev_w < FT_DEV_DISP_MEM_MODE_0 + 8U) {
        *out = pb->display_mem_mode[dev_w - FT_DEV_DISP_MEM_MODE_0];
        return true;
    }

    /* Dual-bank ASQ Microcode RAM (32 KW each) */
    if (dev_w >= FT_DEV_UCODE_BANK0_BASE &&
        dev_w < FT_DEV_UCODE_BANK0_BASE + FT_UCODE_WORDS) {
        *out = pb->ucode_bank0[dev_w - FT_DEV_UCODE_BANK0_BASE];
        return true;
    }
    if (dev_w >= FT_DEV_UCODE_BANK1_BASE &&
        dev_w < FT_DEV_UCODE_BANK1_BASE + FT_UCODE_WORDS) {
        *out = pb->ucode_bank1[dev_w - FT_DEV_UCODE_BANK1_BASE] & UINT32_C(0x00FFFFFF);
        return true;
    }

    switch (dev_w) {
    case FT_DEV_VMEBUS_INTERRUPT:
        *out = pb->vme_interrupt;
        return true;
    case FT_DEV_DISP_MEM_CONFIG:
        *out = pb->display_mem_config;
        return true;
    case FT_DEV_REFRESH_PERIOD:
        *out = pb->refresh_period;
        return true;
    case FT_DEV_REFRESH_COUNT:
        *out = pb->refresh_count;
        return true;
    case FT_DEV_ASQ_COMM:
        *out = pb->asq_comm;
        return true;
    case FT_DEV_ASQ_REVISION:
        *out = UINT32_C(0x00000002); /* ASQ Rev 2 */
        return true;
    case FT_DEV_MAIN_CONTROL: {
        /* RO status bits: BABY-BACKPLANE-PRESENT=1 iff 4-board, INTERBOARD-FIFO-FULL_N=1 */
        uint32_t ro_bits = FT_MC_INTERBOARD_FIFO_FULL_N |
                           (ft_is_multiboard(card) ? FT_MC_BABY_BACKPLANE : 0U);
        *out = (pb->main_control & ~FT_MC_BABY_BACKPLANE) | ro_bits;
        return true;
    }
    case FT_DEV_FRAMEGRABBER_CTRL:
        *out = pb->framegrabber_ctrl;
        return true;
    case FT_DEV_INTERBOARD_CTRL:
        *out = pb->interboard_ctrl;
        return true;
    case FT_DEV_RAMDAC_CTRL_0: {
        uint32_t lo = pb->ramdac_addr & 0xFFU;
        *out = lo | (lo << 8) | (lo << 16) | (lo << 24);
        return true;
    }
    case FT_DEV_RAMDAC_CTRL_1: {
        uint32_t hi = (pb->ramdac_addr >> 8) & 0x03U;
        *out = hi | (hi << 8) | (hi << 16) | (hi << 24);
        return true;
    }
    case FT_DEV_RAMDAC_CTRL_2:
        *out = ft_ramdac_read_port(pb, false);
        return true;
    case FT_DEV_RAMDAC_CTRL_3:
        *out = ft_ramdac_read_port(pb, true);
        return true;
    case FT_DEV_PAN:
        *out = pb->pan;
        return true;
    case FT_DEV_ZOOM:
        *out = pb->zoom;
        return true;
    case FT_DEV_VDP_CONTROL_2:
        *out = pb->vdp_ctrl2;
        return true;
    case FT_DEV_VDP_CONTROL_3:
        *out = pb->vdp_ctrl3;
        return true;
    case FT_DEV_LINE_START_0:
        *out = pb->line_start_0;
        return true;
    case FT_DEV_LINE_START_1:
        *out = pb->line_start_1;
        return true;
    case FT_DEV_LINE_LENGTH_0:
        *out = pb->line_length_0;
        return true;
    case FT_DEV_LINE_LENGTH_1:
        *out = pb->line_length_1;
        return true;
    case FT_DEV_VIDEO_BACKTIMING:
        *out = pb->video_backtiming;
        return true;
    case FT_DEV_VIDEO_CONFIG:
        /* SYNC-PRESENT=1, CLOCK-ERROR=0 */
        *out = (pb->video_config | FT_VC_SYNC_PRESENT) & ~FT_VC_CLOCK_ERROR;
        return true;
    case FT_DEV_DEBUG_MEMORY:
        *out = pb->debug_memory;
        return true;
    case FT_DEV_FPU_CONTROL:
        *out = pb->fpu_control;
        return true;
    default:
        if (dev_w >= FT_DEV_ID_PROM_BASE && dev_w < FT_DEV_UCODE_BANK0_BASE) {
            *out = 0U;
            return true;
        }
        return false;
    }
}

static bool ft_board_dev_write_word(FrameThrowerCard *card, uint32_t slot,
                                    uint32_t dev_w, uint32_t val, bool allow_doorbell) {
    PhotonBoard *pb = &card->boards[slot];

    /* 32 KW Scratchpad (0x00000..0x07FFF) */
    if (dev_w < FT_SPAD_WORDS) {
        pb->scratchpad[dev_w] = val;
        if (dev_w >= FT_SPAD_BIT_QUEUE && dev_w < FT_SPAD_VERTICAL_QUEUE) {
            card->dirty_seq++;
        } else if (dev_w == FT_SPAD_BIT_FRAME_POINTER) {
            card->dirty_seq++;
        }
        if (allow_doorbell && slot == 0U && ft_asq_is_running(card) &&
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
        pb->display_mem_mode[dev_w - FT_DEV_DISP_MEM_MODE_0] = val;
        card->dirty_seq++;
        return true;
    }

    /* Dual-bank ASQ Microcode RAM (32 KW each) */
    if (dev_w >= FT_DEV_UCODE_BANK0_BASE &&
        dev_w < FT_DEV_UCODE_BANK0_BASE + FT_UCODE_WORDS) {
        pb->ucode_bank0[dev_w - FT_DEV_UCODE_BANK0_BASE] = val;
        return true;
    }
    if (dev_w >= FT_DEV_UCODE_BANK1_BASE &&
        dev_w < FT_DEV_UCODE_BANK1_BASE + FT_UCODE_WORDS) {
        pb->ucode_bank1[dev_w - FT_DEV_UCODE_BANK1_BASE] = val & UINT32_C(0x00FFFFFF);
        return true;
    }

    switch (dev_w) {
    case FT_DEV_VMEBUS_INTERRUPT: {
        pb->vme_interrupt = val & 0xFFU;
        uint8_t lvl = (uint8_t)((val >> 5) & 0x07U);
        uint8_t vid = (uint8_t)(val & 0x1FU);
        pb->irq_level = lvl;
        if (lvl != 0U) {
            uint8_t vec = (uint8_t)(0x80U | vid);
            if (vec != (uint8_t)VME_RESERVED_SLAVE_VECTOR) {
                pb->irq_vector = vec;
            }
        } else {
            pb->irq_pending = false;
        }
        ft_notify_irq_change(card);
        return true;
    }
    case FT_DEV_DISP_MEM_CONFIG:
        pb->display_mem_config = val;
        return true;
    case FT_DEV_REFRESH_PERIOD:
        pb->refresh_period = val & 0xFFFFU;
        return true;
    case FT_DEV_REFRESH_COUNT:
    case FT_DEV_ASQ_COMM:
    case FT_DEV_ASQ_REVISION:
        return true; /* Read-only */

    case FT_DEV_MAIN_CONTROL: {
        uint32_t prev = pb->main_control;
        bool was_running = ft_board_asq_is_running(pb);
        uint32_t ro_bits = FT_MC_INTERBOARD_FIFO_FULL_N |
                           (ft_is_multiboard(card) ? FT_MC_BABY_BACKPLANE : 0U);
        pb->main_control = (val & ~FT_MC_BABY_BACKPLANE) | ro_bits;

        /* Active-low ASQ-RESET pulse resets error flags */
        if ((prev & FT_MC_ASQ_RESET_N) != 0U && (pb->main_control & FT_MC_ASQ_RESET_N) == 0U) {
            card->vsync_wait_pending = false;
            pb->scratchpad[FT_SPAD_ERROR_FLAG] = 0U;
            pb->scratchpad[FT_SPAD_ERROR_PC] = 0U;
        }

        /* Software host interrupt edge (bit 19) */
        if ((prev & FT_MC_INTERRUPT) == 0U && (pb->main_control & FT_MC_INTERRUPT) != 0U &&
            pb->irq_level != 0U) {
            pb->irq_pending = true;
            ft_notify_irq_change(card);
        }

        /* Transition into ASQ running state: initialize pointers & drain queue */
        if (!was_running && ft_board_asq_is_running(pb)) {
            uint32_t fp = pb->scratchpad[FT_SPAD_FRAME_POINTER];
            if (fp < FT_SPAD_MAIN_QUEUE || fp > FT_SPAD_MAIN_QUEUE_END) {
                pb->scratchpad[FT_SPAD_FRAME_POINTER] = FT_SPAD_MAIN_QUEUE;
            }
            if (pb->scratchpad[FT_SPAD_VERTICAL_FP] == 0U) {
                pb->scratchpad[FT_SPAD_VERTICAL_FP] = FT_SPAD_VERTICAL_QUEUE;
            }
            if (pb->scratchpad[FT_SPAD_BIT_FRAME_POINTER] == 0U &&
                pb->scratchpad[FT_SPAD_BIT_QUEUE] != 0U) {
                pb->scratchpad[FT_SPAD_BIT_FRAME_POINTER] = FT_SPAD_BIT_QUEUE;
            }
            if (allow_doorbell && slot == 0U) {
                ft_drain_main_queue(card, false);
            }
        }
        return true;
    }

    case FT_DEV_FRAMEGRABBER_CTRL:
        pb->framegrabber_ctrl = val;
        return true;
    case FT_DEV_INTERBOARD_CTRL:
        pb->interboard_ctrl = val;
        return true;
    case FT_DEV_RAMDAC_CTRL_0:
        pb->ramdac_addr = (pb->ramdac_addr & 0x300U) | (val & 0xFFU);
        return true;
    case FT_DEV_RAMDAC_CTRL_1:
        pb->ramdac_addr = (pb->ramdac_addr & 0x0FFU) | ((val & 0x03U) << 8);
        return true;
    case FT_DEV_RAMDAC_CTRL_2:
        ft_ramdac_write_port(card, pb, false, val);
        return true;
    case FT_DEV_RAMDAC_CTRL_3:
        ft_ramdac_write_port(card, pb, true, val);
        return true;
    case FT_DEV_PAN:
        pb->pan = val & 0x1FU;
        card->dirty_seq++;
        return true;
    case FT_DEV_ZOOM:
        pb->zoom = val & 0xFFU;
        card->dirty_seq++;
        return true;
    case FT_DEV_VDP_CONTROL_2:
        pb->vdp_ctrl2 = val & 0xFFU;
        card->dirty_seq++;
        return true;
    case FT_DEV_VDP_CONTROL_3:
        pb->vdp_ctrl3 = val & 0xFFU;
        card->dirty_seq++;
        return true;
    case FT_DEV_LINE_START_0:
        pb->line_start_0 = val & 0xFFU;
        card->dirty_seq++;
        return true;
    case FT_DEV_LINE_START_1:
        pb->line_start_1 = val & 0xFFU;
        card->dirty_seq++;
        return true;
    case FT_DEV_LINE_LENGTH_0:
        pb->line_length_0 = val & 0xFFU;
        card->dirty_seq++;
        return true;
    case FT_DEV_LINE_LENGTH_1:
        pb->line_length_1 = val & 0xFFU;
        card->dirty_seq++;
        return true;
    case FT_DEV_VIDEO_BACKTIMING:
        pb->video_backtiming = val;
        return true;
    case FT_DEV_VIDEO_CONFIG: {
        uint32_t ro = pb->video_config & UINT32_C(0x3F000000);
        pb->video_config = ro | (val & UINT32_C(0x00FFFFFF));
        pb->video_config |= FT_VC_SYNC_PRESENT;
        pb->video_config &= ~FT_VC_CLOCK_ERROR;
        return true;
    }
    case FT_DEV_DEBUG_MEMORY:
        pb->debug_memory = val;
        return true;
    case FT_DEV_FPU_CONTROL:
        pb->fpu_control = val;
        return true;
    default:
        if (dev_w >= FT_DEV_ID_PROM_BASE && dev_w < FT_DEV_UCODE_BANK0_BASE) {
            return true;
        }
        return false;
    }
}

/* ========================================================================== *
 * 7. Full 512 MiB VME Window Dispatch (Segments 0..7, Slots 0..3, Global)    *
 * ========================================================================== */

static bool ft_read_word32(FrameThrowerCard *card, uint32_t word_off, uint32_t *out) {
    uint32_t seg   = (word_off >> 24) & 7U;
    uint32_t seg_w = word_off & UINT32_C(0x00FFFFFF);

    if (seg == 0U) {
        /* Local device space: 0x00800000..0x00FFFFFF (slots 0..7) */
        if (seg_w >= FT_WORD_LOCAL_SLOT0_BASE) {
            uint32_t slot = (seg_w >> 20) & 7U;
            if (slot >= card->num_photons) {
                /* Unoccupied slots raise VME BERR so probe finds exact board count */
                return false;
            }
            return ft_board_dev_read_word(card, slot, seg_w & UINT32_C(0x000FFFFF), out);
        }
        /* Global broadcast space: 0x00700000..0x007FFFFF */
        if (seg_w >= FT_WORD_GLOBAL_BASE) {
            for (uint32_t b = 0U; b < card->num_photons; b++) {
                if ((card->boards[b].main_control & FT_MC_GLOBAL_READ_ENA) != 0U) {
                    return ft_board_dev_read_word(card, b, seg_w & UINT32_C(0x000FFFFF), out);
                }
            }
            return false;
        }
        /* Segment-0 display/DP space: 0x00000000..0x006FFFFF */
        uint32_t m0 = card->boards[0].display_mem_mode[0];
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
    uint32_t m = card->boards[0].display_mem_mode[seg];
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
            if (slot >= card->num_photons) {
                return false;
            }
            return ft_board_dev_write_word(card, slot, seg_w & UINT32_C(0x000FFFFF), val, true);
        }
        /* Global broadcast space: 0x00700000..0x007FFFFF */
        if (seg_w >= FT_WORD_GLOBAL_BASE) {
            uint32_t dev_w = seg_w & UINT32_C(0x000FFFFF);
            bool any_ok = false;
            bool started_any = false;
            for (uint32_t b = 0U; b < card->num_photons; b++) {
                if ((card->boards[b].main_control & FT_MC_GLOBAL_ACCESS_ENA) != 0U) {
                    bool was_run = ft_board_asq_is_running(&card->boards[b]);
                    if (ft_board_dev_write_word(card, b, dev_w, val, false)) {
                        any_ok = true;
                    }
                    if (!was_run && ft_board_asq_is_running(&card->boards[b])) {
                        started_any = true;
                    }
                }
            }
            if (!any_ok) {
                return false;
            }
            /* Trigger *MAIN-QUEUE* doorbell once after all boards receive the write */
            if (ft_asq_is_running(card)) {
                if (started_any ||
                    (dev_w < FT_SPAD_WORDS &&
                     dev_w == (ft_spad_get(card, FT_SPAD_FRAME_POINTER) & (FT_SPAD_WORDS - 1U)) &&
                     val != FT_OP_EXECUTE_WAIT)) {
                    ft_drain_main_queue(card, false);
                }
            }
            return true;
        }
        /* Segment-0 display/DP space: 0x00000000..0x006FFFFF */
        uint32_t m0 = card->boards[0].display_mem_mode[0];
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
    uint32_t m = card->boards[0].display_mem_mode[seg];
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

    for (uint32_t b = 0U; b < card->num_photons; b++) {
        card->boards[b].refresh_count =
            (card->boards[b].refresh_count + (uint32_t)(delta_us & 0xFFFFU)) & 0xFFFFU;
    }
    card->vblank_accum_us += delta_us;

    bool vblank_rose = false;
    while (card->vblank_accum_us >= FT_VBLANK_PERIOD_US) {
        card->vblank_accum_us -= FT_VBLANK_PERIOD_US;
        card->vblank_count++;
        vblank_rose = true;
        for (uint32_t b = 0U; b < card->num_photons; b++) {
            card->boards[b].video_config ^= FT_VC_EVEN_FIELD;
        }
    }

    bool in_vblank = (card->vblank_accum_us < FT_VBLANK_ACTIVE_US);
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        if (in_vblank) {
            card->boards[b].video_config |= (FT_VC_VERTICAL | FT_VC_FRAME_RESET);
        } else {
            card->boards[b].video_config &= ~(FT_VC_VERTICAL | FT_VC_FRAME_RESET);
        }
    }

    if (vblank_rose) {
        bool irq_changed = false;
        for (uint32_t b = 0U; b < card->num_photons; b++) {
            if (card->boards[b].irq_level != 0U) {
                card->boards[b].irq_pending = true;
                irq_changed = true;
            }
        }
        if (irq_changed) {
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
    if (card == NULL) {
        return 0U;
    }
    uint8_t mask = 0U;
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        const PhotonBoard *pb = &card->boards[b];
        if (pb->irq_pending && pb->irq_level >= 1U && pb->irq_level <= 7U) {
            mask |= (uint8_t)(1U << (pb->irq_level - 1U));
        }
    }
    return mask;
}

static bool ft_ack_irq(void *ctx, uint8_t level, uint8_t *out_vector) {
    FrameThrowerCard *card = (FrameThrowerCard *)ctx;
    if (card == NULL || out_vector == NULL) {
        return false;
    }
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        PhotonBoard *pb = &card->boards[b];
        if (pb->irq_pending && pb->irq_level == level &&
            pb->irq_vector != (uint8_t)VME_RESERVED_SLAVE_VECTOR) {
            *out_vector = pb->irq_vector;
            pb->irq_pending = false;
            ft_notify_irq_change(card);
            return true;
        }
    }
    return false;
}

static void ft_reset_board(PhotonBoard *pb, uint32_t slot, uint32_t num_photons,
                           uint32_t width, bool ccu_primary) {
    pb->vme_interrupt = 0U;
    memset(pb->display_mem_mode, 0, sizeof(pb->display_mem_mode));
    if (ccu_primary) {
        /* CCU primary console default: segment 0 enabled in 1-bit PLANE mode (0x10B) */
        pb->display_mem_mode[0] = FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PLANE;
    }
    pb->display_mem_config = UINT32_C(0x00000001);
    pb->refresh_period     = 371U;
    pb->refresh_count      = 0U;
    pb->asq_comm           = 0U;
    /* Power-on MAIN-CONTROL:
     *   COMPONENT = slot (0=RED, 1=GREEN, 2=BLUE, 3=ALPHA),
     *   DP-ENABLE=1, MEM-RESET_N=1, ASQ-RESET_N=1,
     *   GLOBAL-ACCESS-ENA=1 (all boards), GLOBAL-READ-ENA=1 (board 0 only),
     *   BABY-BACKPLANE=1 iff 4-board, INTERBOARD-FIFO-FULL_N=1. */
    pb->main_control = FT_MC_DP_ENABLE | FT_MC_MEM_RESET_N |
                       ((slot & 3U) << FT_MC_COMPONENT_SHIFT) |
                       FT_MC_ASQ_RESET_N | FT_MC_GLOBAL_ACCESS_ENA |
                       ((slot == 0U) ? FT_MC_GLOBAL_READ_ENA : 0U) |
                       ((num_photons > 1U) ? FT_MC_BABY_BACKPLANE : 0U) |
                       FT_MC_INTERBOARD_FIFO_FULL_N;
    pb->framegrabber_ctrl = 0U;
    pb->interboard_ctrl   = 0U;
    pb->ramdac_addr       = 0U;
    pb->pan               = 0U;
    pb->zoom              = 0U;
    pb->vdp_ctrl2         = 0U;
    pb->vdp_ctrl3         = 0U;
    pb->line_start_0      = 0U;
    pb->line_start_1      = 0U;
    pb->line_length_0     = (uint32_t)(((width >> 2) - 2U) & 0xFFU);
    pb->line_length_1     = (uint32_t)((((width >> 2) - 2U) >> 8) & 0xFFU);
    pb->video_backtiming  = 0U;
    pb->video_config      = FT_VC_RESET_VIDEO_N | FT_VC_SYNC_PRESENT;
    pb->debug_memory      = 0U;
    pb->fpu_control       = 0U;

    ft_init_board_ramdac(pb, ccu_primary);

    pb->irq_level   = 0U;
    pb->irq_vector  = VME_FRAMETHROWER_DEFAULT_IRQ_VECTOR;
    pb->irq_pending = false;

    if (pb->scratchpad != NULL) {
        memset(pb->scratchpad, 0, (size_t)FT_SPAD_WORDS * sizeof(uint32_t));
        pb->scratchpad[FT_SPAD_FRAME_POINTER] = FT_SPAD_MAIN_QUEUE;
        pb->scratchpad[FT_SPAD_VERTICAL_FP]   = FT_SPAD_VERTICAL_QUEUE;
        pb->scratchpad[FT_SPAD_MAIN_QUEUE]    = FT_OP_EXECUTE_WAIT;
    }
    if (pb->ucode_bank0 != NULL) {
        memset(pb->ucode_bank0, 0, (size_t)FT_UCODE_WORDS * sizeof(uint32_t));
    }
    if (pb->ucode_bank1 != NULL) {
        memset(pb->ucode_bank1, 0, (size_t)FT_UCODE_WORDS * sizeof(uint32_t));
    }
}

static void ft_reset(void *ctx) {
    FrameThrowerCard *card = (FrameThrowerCard *)ctx;
    if (card == NULL) {
        return;
    }

    for (uint32_t b = 0U; b < card->num_photons; b++) {
        ft_reset_board(&card->boards[b], b, card->num_photons, card->width, card->ccu_primary);
    }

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

    card->vblank_accum_us    = 0U;
    card->vblank_count       = 0U;
    card->vram_writes        = 0U;
    card->hle_cmds_executed  = 0U;
    card->vsync_wait_pending = false;
    card->prev_vertical      = false;

    if (card->vram != NULL && card->vram_bytes > 0U) {
        memset(card->vram, 0, card->vram_bytes);
    }

    card->dirty_seq++;
    ft_notify_irq_change(card);
}

static void ft_destroy(void *ctx) {
    FrameThrowerCard *card = (FrameThrowerCard *)ctx;
    if (card == NULL) {
        return;
    }
    for (uint32_t b = 0U; b < FT_NUM_PHOTONS; b++) {
        free(card->boards[b].scratchpad);
        free(card->boards[b].ucode_bank0);
        free(card->boards[b].ucode_bank1);
    }
    free(card->vram);
    free(card);
}

/* ========================================================================== *
 * 9. 4-Board BIT VIDEO-BLOCK & CCU Console Scanout (ARGB8888)                *
 * ========================================================================== */

static inline uint32_t ft_dac_pack_argb(uint32_t dac_word) {
    /* RAMDAC stores {A<31:24>, B<23:16>, G<15:8>, R<7:0>};
     * VmeDisplayInfo / SDL_PIXELFORMAT_ARGB8888 expects 0xFFRRGGBB. */
    uint32_t r = dac_word & 0xFFU;
    uint32_t g = (dac_word >> 8) & 0xFFU;
    uint32_t b = (dac_word >> 16) & 0xFFU;
    return UINT32_C(0xFF000000) | (r << 16) | (g << 8) | b;
}

static inline uint32_t ft_shade_pixel_ccu1(const FrameThrowerCard *card, uint8_t px0,
                                           uint32_t vdp2) {
    const PhotonBoard *pb0 = &card->boards[0];
    uint8_t  rmask    = (uint8_t)(pb0->ramdac_ctrl[4] & 0xFFU);
    uint8_t  idx      = (uint8_t)(px0 & rmask);
    uint32_t cmap_seg = (vdp2 & FT_VDP2_COLOR_MAP_MASK) << 8;
    uint32_t dac_word = ((vdp2 & FT_VDP2_ALT_MAP) != 0U)
                            ? pb0->ramdac_alt[idx]
                            : pb0->ramdac_primary[cmap_seg + idx];
    return ft_dac_pack_argb(dac_word);
}

/*
 * 4-Board Photon video shading:
 *   Board[RED]   RAMDAC maps pixel byte 0 (R) -> Red gun   (bits <7:0> of DAC word)
 *   Board[GREEN] RAMDAC maps pixel byte 1 (G) -> Green gun (bits <15:8> of DAC word)
 *   Board[BLUE]  RAMDAC maps pixel byte 2 (B) -> Blue gun  (bits <23:16> of DAC word)
 *   Board[ALPHA] pixel byte 3 (A) drives transparent / replacement overlays.
 *   Note: FILL-PRIMARY-COLOR-PALETTE-FROM-ARRAY (MULTIBOARD?=T) replicates each
 *   board's component byte into all 4 lanes of its DAC word, while global RGB loads
 *   place R/G/B in lanes 0/1/2 — reading lane 0 from Red board, lane 1 from Green
 *   board, and lane 2 from Blue board handles BOTH identically.
 */
static inline uint32_t ft_shade_pixel_4b(const FrameThrowerCard *card,
                                         const PhotonBoard *pb_r,
                                         const PhotonBoard *pb_g,
                                         const PhotonBoard *pb_b,
                                         uint32_t px, uint32_t vdp2, uint32_t vdp3) {
    uint32_t cmap_seg = (vdp2 & FT_VDP2_COLOR_MAP_MASK) << 8;
    uint32_t ovl_mode = (vdp2 & FT_VDP2_OVERLAY_MASK) >> FT_VDP2_OVERLAY_SHIFT;
    bool     alt_map  = ((vdp2 & FT_VDP2_ALT_MAP) != 0U);
    bool     alt_rep  = ((vdp2 & FT_VDP2_ALT_REPLACEMENT) != 0U);

    uint8_t rmask_r  = (uint8_t)(pb_r->ramdac_ctrl[4] & 0xFFU);
    uint8_t rmask_g  = (uint8_t)((pb_g->ramdac_ctrl[4] >> 8) & 0xFFU);
    uint8_t rmask_b  = (uint8_t)((pb_b->ramdac_ctrl[4] >> 16) & 0xFFU);
    uint8_t ovl_mask = (uint8_t)(pb_r->ramdac_ctrl[8] & 0x1FU);

    uint8_t r_idx = (uint8_t)(px & rmask_r);
    uint8_t g_idx = (uint8_t)((px >> 8) & rmask_g);
    uint8_t b_idx = (uint8_t)((px >> 16) & rmask_b);
    uint8_t alpha = (uint8_t)((px >> 24) & 0xFFU);

    uint32_t rr, gg, bb;
    if (alt_map) {
        rr = pb_r->ramdac_alt[r_idx] & 0xFFU;
        gg = (pb_g->ramdac_alt[g_idx] >> 8) & 0xFFU;
        bb = (pb_b->ramdac_alt[b_idx] >> 16) & 0xFFU;
    } else {
        rr = pb_r->ramdac_primary[cmap_seg + r_idx] & 0xFFU;
        gg = (pb_g->ramdac_primary[cmap_seg + g_idx] >> 8) & 0xFFU;
        bb = (pb_b->ramdac_primary[cmap_seg + b_idx] >> 16) & 0xFFU;
    }

    if (ovl_mode == 1U || ovl_mode == 2U) {
        uint8_t ov = (ovl_mode == 1U) ? (uint8_t)((alpha >> 6) & 0x03U)
                                      : (uint8_t)((alpha >> 4) & 0x03U);
        ov &= ovl_mask;
        if (ov != 0U) {
            rr = pb_r->ramdac_ovl[ov] & 0xFFU;
            gg = (pb_g->ramdac_ovl[ov] >> 8) & 0xFFU;
            bb = (pb_b->ramdac_ovl[ov] >> 16) & 0xFFU;
        }
    } else if (ovl_mode == 3U || alt_rep) {
        bool cond = ((vdp3 & FT_VDP3_REPLACE_NONZERO) != 0U) ? (alpha != 0U) : (alpha == 0U);
        if (cond) {
            if ((vdp3 & FT_VDP3_OVL_RED) != 0U) {
                rr = (alt_rep ? pb_r->ramdac_alt[alpha]
                              : pb_r->ramdac_primary[cmap_seg + alpha]) & 0xFFU;
            }
            if ((vdp3 & FT_VDP3_OVL_GREEN) != 0U) {
                gg = ((alt_rep ? pb_g->ramdac_alt[alpha]
                               : pb_g->ramdac_primary[cmap_seg + alpha]) >> 8) & 0xFFU;
            }
            if ((vdp3 & FT_VDP3_OVL_BLUE) != 0U) {
                bb = ((alt_rep ? pb_b->ramdac_alt[alpha]
                               : pb_b->ramdac_primary[cmap_seg + alpha]) >> 16) & 0xFFU;
            }
        }
    }

    (void)card;
    return UINT32_C(0xFF000000) | (rr << 16) | (gg << 8) | bb;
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
    const PhotonBoard *pb0 = &card->boards[0];
    uint32_t m0 = pb0->display_mem_mode[0];
    bool plane_mode0 = ((m0 & FT_DMM_MODE_ENABLE_BIT) != 0U) &&
                       ((m0 & FT_DMM_FILL_DP_ACCESS_BIT) == 0U) &&
                       ((m0 & FT_DMM_ADDR_MODE_MASK) == FT_ADDR_MODE_PLANE);
    bool mask_1bit = ((pb0->ramdac_ctrl[4] & 0xFFU) == 0x01U);
    return (plane_mode0 && mask_1bit);
}

static uint32_t ft_active_bpp(const FrameThrowerCard *card) {
    if (ft_is_ccu_1bit_mode(card)) {
        return 1U;
    }
    if (ft_is_multiboard(card)) {
        return 32U;
    }
    return ft_is_folded(card, 0U) ? 32U : 8U;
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
        if (ft_is_multiboard(card)) {
            memcpy(out->label, "FrameThrower 4B (CCU)", 22U);
        } else {
            memcpy(out->label, "FrameThrower 1B (CCU)", 22U);
        }
    } else {
        if (ft_is_multiboard(card)) {
            memcpy(out->label, "FrameThrower (4-Board)", 23U);
        } else {
            memcpy(out->label, "FrameThrower (1-Board)", 23U);
        }
    }
    return true;
}

static void ft_render_bit_blocks(const FrameThrowerCard *card, uint32_t start_bp,
                                 uint32_t *rgba_out) {
    uint32_t w = card->width;
    uint32_t h = card->height;
    uint32_t y_out = 0U;
    uint32_t bp = start_bp;
    bool     quad_px_clk = (((card->boards[0].video_config >> 8) & 3U) == 3U);
    bool     ccu_1bit    = ft_is_ccu_1bit_mode(card);
    bool     mb          = ft_is_multiboard(card);

    const PhotonBoard *pb_r = ft_board_for_component(card, 0U);
    const PhotonBoard *pb_g = ft_board_for_component(card, 1U);
    const PhotonBoard *pb_b = ft_board_for_component(card, 2U);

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
        bool     folded = (!mb) && ((vdp2 & FT_VDP2_FOLDED_MODE) != 0U) && !ccu_1bit;

        uint32_t y_zoom = y_zoom_r;
        if (quad_px_clk && y_zoom >= 2U) {
            y_zoom >>= 1;
        }
        if (y_zoom == 0U) {
            y_zoom = 1U;
        }

        /* Unfolded modes (4B 32bpp, 1B 8bpp, CCU 1bpp) use 32 px/group (<< 5).
         * 1B folded 32bpp mode uses 8 px/group (<< 3). */
        uint32_t grp_shift = folded ? 3U : 5U;
        uint32_t raw_base  = (vid_addr & UINT32_C(0x0003FFFF)) << grp_shift;
        uint32_t stride_px = vid_inc << grp_shift;
        if (stride_px == 0U) {
            stride_px = folded ? 2048U : 8192U;
        }

        bool is_black = (lstart < 0);
        bool indexed_8b = ccu_1bit || (!mb && !folded);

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
            if (indexed_8b) {
                for (uint32_t x = 0U; x < w; x++) {
                    uint32_t sx = pan_x + (x / x_zoom);
                    uint8_t  px0 = ft_vram_read_comp(card, row_px + sx, 0U);
                    dst_row[x] = ft_shade_pixel_ccu1(card, px0, vdp2);
                }
            } else {
                for (uint32_t x = 0U; x < w; x++) {
                    uint32_t sx = pan_x + (x / x_zoom);
                    uint32_t px = ft_vram_read_pix32(card, row_px + sx);
                    dst_row[x] = ft_shade_pixel_4b(card, pb_r, pb_g, pb_b, px, vdp2, vdp3);
                }
            }
        }

        if (next_bp == start_bp || next_bp == bp || next_bp < FT_SPAD_BIT_QUEUE) {
            break;
        }
        bp = next_bp;
    }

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

    /* Authentic BIT circular VIDEO-BLOCK scanout when populated */
    uint32_t start_bp = 0U;
    if (ft_has_valid_bit(card, &start_bp)) {
        ft_render_bit_blocks(card, start_bp, rgba_out);
        return true;
    }

    /* Direct fallback scanout (CCU 1-bit console, 1B 8-bit/folded, or 4B 32-bit VRAM) */
    const PhotonBoard *pb0 = &card->boards[0];
    uint32_t vdp2    = pb0->vdp_ctrl2;
    uint32_t vdp3    = pb0->vdp_ctrl3;
    uint32_t pan_x   = pb0->pan & 0x1FU;
    uint32_t x_zoom  = (pb0->zoom & 0xFFU) + 1U;
    bool     ccu1    = ft_is_ccu_1bit_mode(card);
    bool     mb      = ft_is_multiboard(card);
    bool     folded  = (!mb) && ((vdp2 & FT_VDP2_FOLDED_MODE) != 0U) && !ccu1;
    bool     idx8    = ccu1 || (!mb && !folded);
    uint32_t stride_px = ccu1 ? 8192U : ((w <= 1024U) ? 1024U : 2048U);

    if (idx8) {
        for (uint32_t y = 0U; y < h; y++) {
            uint32_t *dst_row = rgba_out + (size_t)y * (size_t)w;
            uint32_t  row_px  = y * stride_px;
            for (uint32_t x = 0U; x < w; x++) {
                uint32_t sx  = pan_x + (x / x_zoom);
                uint8_t  px0 = ft_vram_read_comp(card, row_px + sx, 0U);
                dst_row[x]   = ft_shade_pixel_ccu1(card, px0, vdp2);
            }
        }
    } else {
        const PhotonBoard *pb_r = ft_board_for_component(card, 0U);
        const PhotonBoard *pb_g = ft_board_for_component(card, 1U);
        const PhotonBoard *pb_b = ft_board_for_component(card, 2U);
        for (uint32_t y = 0U; y < h; y++) {
            uint32_t *dst_row = rgba_out + (size_t)y * (size_t)w;
            uint32_t  row_px  = y * stride_px;
            for (uint32_t x = 0U; x < w; x++) {
                uint32_t sx = pan_x + (x / x_zoom);
                uint32_t px = ft_vram_read_pix32(card, row_px + sx);
                dst_row[x]  = ft_shade_pixel_4b(card, pb_r, pb_g, pb_b, px, vdp2, vdp3);
            }
        }
    }
    return true;
}

/* ========================================================================== *
 * 10. Stateless VmeDeviceOps & Public Lifecycle / Config API                 *
 * ========================================================================== */

static bool ft_is_nosync_vram(const void *ctx, uint32_t vme_addr) {
    const FrameThrowerCard *card = (const FrameThrowerCard *)ctx;
    if (card == NULL || vme_addr < card->base_addr) {
        return false;
    }
    uint32_t rel = vme_addr - card->base_addr;
    if (rel >= VME_FRAMETHROWER_WINDOW_SIZE) {
        return false;
    }
    uint32_t word_off = rel >> 2;
    uint32_t seg   = (word_off >> 24) & 7U;
    uint32_t seg_w = word_off & UINT32_C(0x00FFFFFF);
    /* Segments 1..7 and Segment 0 display/DP (<0x00700000) are pure VRAM/DP;
     * >=0x00700000 (global broadcast / local device space) stays synced for
     * *MAIN-QUEUE* doorbells and VBLANK/IRQ registers. */
    return (seg >= 1U) || (seg_w < FT_WORD_GLOBAL_BASE);
}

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
    .render_rgba      = ft_render_rgba,
    .is_nosync_vram   = ft_is_nosync_vram
};

const VmeDeviceOps *vme_framethrower_get_ops(void) {
    return &k_framethrower_ops;
}

static bool ft_alloc_card_storage(FrameThrowerCard *card, uint32_t num_photons) {
    if (card == NULL || num_photons == 0U || num_photons > FT_NUM_PHOTONS) {
        return false;
    }

    uint32_t *new_spad[FT_NUM_PHOTONS]   = { NULL, NULL, NULL, NULL };
    uint32_t *new_ucode0[FT_NUM_PHOTONS] = { NULL, NULL, NULL, NULL };
    uint32_t *new_ucode1[FT_NUM_PHOTONS] = { NULL, NULL, NULL, NULL };
    size_t    new_vram_bytes = (size_t)num_photons * (size_t)FT_VRAM_BYTES_PER_BOARD;
    uint8_t  *new_vram       = NULL;
    bool      ok             = true;

    for (uint32_t b = 0U; b < num_photons; b++) {
        new_spad[b]   = (uint32_t *)calloc(FT_SPAD_WORDS, sizeof(uint32_t));
        new_ucode0[b] = (uint32_t *)calloc(FT_UCODE_WORDS, sizeof(uint32_t));
        new_ucode1[b] = (uint32_t *)calloc(FT_UCODE_WORDS, sizeof(uint32_t));
        if (new_spad[b] == NULL || new_ucode0[b] == NULL || new_ucode1[b] == NULL) {
            ok = false;
            break;
        }
    }
    if (ok) {
        new_vram = (uint8_t *)calloc(1U, new_vram_bytes);
        if (new_vram == NULL) {
            ok = false;
        }
    }

    if (!ok) {
        for (uint32_t b = 0U; b < FT_NUM_PHOTONS; b++) {
            free(new_spad[b]);
            free(new_ucode0[b]);
            free(new_ucode1[b]);
        }
        free(new_vram);
        return false;
    }

    for (uint32_t b = 0U; b < FT_NUM_PHOTONS; b++) {
        free(card->boards[b].scratchpad);
        free(card->boards[b].ucode_bank0);
        free(card->boards[b].ucode_bank1);
        card->boards[b].scratchpad  = new_spad[b];
        card->boards[b].ucode_bank0 = new_ucode0[b];
        card->boards[b].ucode_bank1 = new_ucode1[b];
    }
    free(card->vram);
    card->vram        = new_vram;
    card->num_photons = num_photons;
    card->vram_bytes  = new_vram_bytes;
    return true;
}

IvoryStatus vme_framethrower_attach(MerlinBoard *board, uint32_t vme_base,
                                    uint32_t width, uint32_t height,
                                    bool ccu_primary, uint32_t *out_slot) {
    if (board == NULL || board->vme == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }

    uint32_t boards_sel = VME_FRAMETHROWER_BOARDS_AUTO;
    uint32_t base = vme_base;
    if (vme_base == VME_FRAMETHROWER_BASE_DEFAULT) {
        base = ccu_primary ? VME_FRAMETHROWER_CCU_BASE : VME_FRAMETHROWER_DEFAULT_BASE;
    } else if (vme_base == VME_FRAMETHROWER_BASE_DEFAULT_1B) {
        base = ccu_primary ? VME_FRAMETHROWER_CCU_BASE : VME_FRAMETHROWER_DEFAULT_BASE;
        boards_sel = VME_FRAMETHROWER_BOARDS_1;
    } else if (vme_base == VME_FRAMETHROWER_BASE_DEFAULT_4B) {
        base = ccu_primary ? VME_FRAMETHROWER_CCU_BASE : VME_FRAMETHROWER_DEFAULT_BASE;
        boards_sel = VME_FRAMETHROWER_BOARDS_4;
    } else {
        uint32_t low = vme_base & VME_FRAMETHROWER_BASE_BOARDS_MASK;
        if (low == VME_FRAMETHROWER_BASE_BOARDS_1) {
            boards_sel = VME_FRAMETHROWER_BOARDS_1;
            base = vme_base & ~VME_FRAMETHROWER_BASE_BOARDS_MASK;
        } else if (low == VME_FRAMETHROWER_BASE_BOARDS_4) {
            boards_sel = VME_FRAMETHROWER_BOARDS_4;
            base = vme_base & ~VME_FRAMETHROWER_BASE_BOARDS_MASK;
        } else if (low != 0U) {
            return IVORY_ERR_INVALID_ARG;
        }
    }
    if ((base & (VME_FRAMETHROWER_WINDOW_SIZE - 1U)) != 0U) {
        return IVORY_ERR_INVALID_ARG;
    }

    uint32_t num_photons = (boards_sel == VME_FRAMETHROWER_BOARDS_1) ? 1U :
                           (boards_sel == VME_FRAMETHROWER_BOARDS_4) ? 4U :
                           (ccu_primary ? 1U : 4U);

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
    if (!ft_alloc_card_storage(card, num_photons)) {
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
    out->main_control      = card->boards[0].main_control;
    out->video_config      = card->boards[0].video_config;
    out->mode0             = card->boards[0].display_mem_mode[0];
    out->dirty_seq         = card->dirty_seq;
    out->vram_writes       = card->vram_writes;
    out->hle_cmds_executed = card->hle_cmds_executed;
    out->vblank_count      = card->vblank_count;
    return true;
}

/* ========================================================================== *
 * 11. Two-Pass VME0 Snapshot Serialization & Deserialization (v2 = 4-Board)  *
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

#define FT_SNAP_HEADER_U32_COUNT    6U   /* magic, ver, flags, base, w, h */
#define FT_SNAP_SHARED_DP_U32_COUNT 25U  /* 16 DP proc + 8 DP global + dirty_seq */
#define FT_SNAP_SHARED_U64_COUNT    4U   /* vblank_accum, vblank_cnt, vram_wr, hle_cnt */
#define FT_SNAP_BOARD_REG_U32_COUNT 32U  /* 29 board regs + irq_level + irq_vec + irq_pend */
#define FT_SNAP_RAMDAC_U32_COUNT \
    (FT_RAMDAC_PRIMARY_ENTRIES + FT_RAMDAC_ALT_ENTRIES + \
     FT_RAMDAC_OVL_ENTRIES + FT_RAMDAC_CTRL_ENTRIES) /* 1328 x u32 */
#define FT_SNAP_BOARD_FIXED_BYTES \
    (((size_t)FT_SNAP_BOARD_REG_U32_COUNT + (size_t)FT_SNAP_RAMDAC_U32_COUNT) * 4U)
#define FT_SNAP_FLAG_SINGLE_BOARD   UINT32_C(16)

static inline size_t ft_snap_pre_sections_bytes(uint32_t num_photons) {
    return ((size_t)FT_SNAP_HEADER_U32_COUNT + (size_t)FT_SNAP_SHARED_DP_U32_COUNT) * 4U +
           (size_t)FT_SNAP_SHARED_U64_COUNT * 8U +
           (size_t)num_photons * FT_SNAP_BOARD_FIXED_BYTES;
}

static inline size_t ft_snap_min_bytes(uint32_t num_photons) {
    return ft_snap_pre_sections_bytes(num_photons) +
           ((size_t)(num_photons * 3U + 1U) * 4U);
}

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

static void ft_emit_word_chunks(uint8_t **p, const uint32_t *buf, uint32_t num_chunks,
                                uint32_t expected_nonzero) {
    ft_emit_u32(p, expected_nonzero);
    for (uint32_t c = 0U; c < num_chunks; c++) {
        const uint32_t *chunk = buf + (size_t)c * FT_SNAP_CHUNK_WORDS;
        if (ft_mem_is_nonzero_u32(chunk, FT_SNAP_CHUNK_WORDS)) {
            ft_emit_u32(p, c);
            for (uint32_t k = 0U; k < FT_SNAP_CHUNK_WORDS; k++) {
                ft_emit_u32(p, chunk[k]);
            }
        }
    }
}

static void ft_take_word_chunks(const uint8_t **p, uint32_t *buf, uint32_t total_words) {
    memset(buf, 0, (size_t)total_words * sizeof(uint32_t));
    uint32_t n = ft_take_u32(p);
    for (uint32_t i = 0U; i < n; i++) {
        uint32_t c = ft_take_u32(p);
        uint32_t *chunk = buf + (size_t)c * FT_SNAP_CHUNK_WORDS;
        for (uint32_t k = 0U; k < FT_SNAP_CHUNK_WORDS; k++) {
            chunk[k] = ft_take_u32(p);
        }
    }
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

    uint32_t n_b         = card->num_photons;
    uint32_t vram_chunks = n_b * FT_SNAP_VRAM_CHUNKS_PER_BD;
    uint32_t spad_n[FT_NUM_PHOTONS];
    uint32_t u0_n[FT_NUM_PHOTONS];
    uint32_t u1_n[FT_NUM_PHOTONS];
    uint32_t total_chunks = 0U;
    for (uint32_t b = 0U; b < n_b; b++) {
        spad_n[b] = ft_count_nonzero_word_chunks(card->boards[b].scratchpad,  FT_SNAP_SPAD_CHUNKS);
        u0_n[b]   = ft_count_nonzero_word_chunks(card->boards[b].ucode_bank0, FT_SNAP_UCODE_CHUNKS);
        u1_n[b]   = ft_count_nonzero_word_chunks(card->boards[b].ucode_bank1, FT_SNAP_UCODE_CHUNKS);
        total_chunks += spad_n[b] + u0_n[b] + u1_n[b];
    }
    uint32_t vram_n = ft_count_nonzero_byte_chunks(card->vram, vram_chunks);
    total_chunks += vram_n;

    size_t chunk_stride = 4U + (size_t)FT_SNAP_CHUNK_BYTES;
    size_t total = ft_snap_min_bytes(n_b) + (size_t)total_chunks * chunk_stride;

    if (dst == NULL) {
        return total;
    }
    if (dst_cap < total) {
        return 0U;
    }

    uint8_t *p = dst;
    uint32_t flags = (card->ccu_primary ? 1U : 0U) |
                     (card->vsync_wait_pending ? 2U : 0U) |
                     (card->prev_vertical ? 8U : 0U) |
                     ((n_b == 1U) ? FT_SNAP_FLAG_SINGLE_BOARD : 0U);

    /* 6 header u32s */
    ft_emit_u32(&p, VME_FRAMETHROWER_SNAP_MAGIC);
    ft_emit_u32(&p, FT_SNAP_VERSION);
    ft_emit_u32(&p, flags);
    ft_emit_u32(&p, card->base_addr);
    ft_emit_u32(&p, card->width);
    ft_emit_u32(&p, card->height);

    /* 25 shared DP + dirty u32s, 4 u64 counters */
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
    ft_emit_u32(&p, card->dirty_seq);
    ft_emit_u64(&p, card->vblank_accum_us);
    ft_emit_u64(&p, card->vblank_count);
    ft_emit_u64(&p, card->vram_writes);
    ft_emit_u64(&p, card->hle_cmds_executed);

    /* Per-board fixed registers + RAMDACs (n_b boards) */
    for (uint32_t b = 0U; b < n_b; b++) {
        const PhotonBoard *pb = &card->boards[b];
        ft_emit_u32(&p, pb->vme_interrupt);
        for (uint32_t i = 0U; i < 8U; i++) {
            ft_emit_u32(&p, pb->display_mem_mode[i]);
        }
        ft_emit_u32(&p, pb->display_mem_config);
        ft_emit_u32(&p, pb->refresh_period);
        ft_emit_u32(&p, pb->refresh_count);
        ft_emit_u32(&p, pb->asq_comm);
        ft_emit_u32(&p, pb->main_control);
        ft_emit_u32(&p, pb->framegrabber_ctrl);
        ft_emit_u32(&p, pb->interboard_ctrl);
        ft_emit_u32(&p, pb->ramdac_addr);
        ft_emit_u32(&p, pb->pan);
        ft_emit_u32(&p, pb->zoom);
        ft_emit_u32(&p, pb->vdp_ctrl2);
        ft_emit_u32(&p, pb->vdp_ctrl3);
        ft_emit_u32(&p, pb->line_start_0);
        ft_emit_u32(&p, pb->line_start_1);
        ft_emit_u32(&p, pb->line_length_0);
        ft_emit_u32(&p, pb->line_length_1);
        ft_emit_u32(&p, pb->video_backtiming);
        ft_emit_u32(&p, pb->video_config);
        ft_emit_u32(&p, pb->debug_memory);
        ft_emit_u32(&p, pb->fpu_control);
        ft_emit_u32(&p, (uint32_t)pb->irq_level);
        ft_emit_u32(&p, (uint32_t)pb->irq_vector);
        ft_emit_u32(&p, pb->irq_pending ? 1U : 0U);

        for (uint32_t i = 0U; i < FT_RAMDAC_PRIMARY_ENTRIES; i++) {
            ft_emit_u32(&p, pb->ramdac_primary[i]);
        }
        for (uint32_t i = 0U; i < FT_RAMDAC_ALT_ENTRIES; i++) {
            ft_emit_u32(&p, pb->ramdac_alt[i]);
        }
        for (uint32_t i = 0U; i < FT_RAMDAC_OVL_ENTRIES; i++) {
            ft_emit_u32(&p, pb->ramdac_ovl[i]);
        }
        for (uint32_t i = 0U; i < FT_RAMDAC_CTRL_ENTRIES; i++) {
            ft_emit_u32(&p, pb->ramdac_ctrl[i]);
        }
    }

    /* Sparse per-board scratchpad & microcode banks */
    for (uint32_t b = 0U; b < n_b; b++) {
        ft_emit_word_chunks(&p, card->boards[b].scratchpad,  FT_SNAP_SPAD_CHUNKS,  spad_n[b]);
        ft_emit_word_chunks(&p, card->boards[b].ucode_bank0, FT_SNAP_UCODE_CHUNKS, u0_n[b]);
        ft_emit_word_chunks(&p, card->boards[b].ucode_bank1, FT_SNAP_UCODE_CHUNKS, u1_n[b]);
    }

    /* Sparse VRAM (8 MiB for 1B, 32 MiB for 4B) */
    ft_emit_u32(&p, vram_n);
    for (uint32_t c = 0U; c < vram_chunks; c++) {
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
    if (board == NULL || board->vme == NULL || src == NULL || src_len < 24U) {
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

    uint32_t n_b         = ((flags & FT_SNAP_FLAG_SINGLE_BOARD) != 0U) ? 1U : FT_NUM_PHOTONS;
    uint32_t vram_chunks = n_b * FT_SNAP_VRAM_CHUNKS_PER_BD;
    if (src_len < ft_snap_min_bytes(n_b)) {
        return IVORY_ERR_INVALID_ARG;
    }

    const uint8_t *sec_v = src + ft_snap_pre_sections_bytes(n_b);
    for (uint32_t b = 0U; b < n_b; b++) {
        if (!ft_validate_sparse_section(&sec_v, end, FT_SNAP_SPAD_CHUNKS) ||
            !ft_validate_sparse_section(&sec_v, end, FT_SNAP_UCODE_CHUNKS) ||
            !ft_validate_sparse_section(&sec_v, end, FT_SNAP_UCODE_CHUNKS)) {
            return IVORY_ERR_INVALID_ARG;
        }
    }
    if (!ft_validate_sparse_section(&sec_v, end, vram_chunks)) {
        return IVORY_ERR_INVALID_ARG;
    }
    if (sec_v != end) {
        return IVORY_ERR_INVALID_ARG;
    }

    /* Ensure card is attached with matching board count (auto-attach if absent) */
    FrameThrowerCard *card = (FrameThrowerCard *)vme_bus_find_card_ctx_internal(
        board->vme, VME_CARD_FRAMETHROWER);
    if (card == NULL) {
        uint32_t attach_base = base_addr |
                               ((n_b == 1U) ? VME_FRAMETHROWER_BASE_BOARDS_1
                                            : VME_FRAMETHROWER_BASE_BOARDS_4);
        IvoryStatus st = vme_framethrower_attach(board, attach_base, width, height,
                                                 (flags & 1U) != 0U, NULL);
        if (st != IVORY_OK) {
            return st;
        }
        card = (FrameThrowerCard *)vme_bus_find_card_ctx_internal(
            board->vme, VME_CARD_FRAMETHROWER);
        if (card == NULL) {
            return IVORY_ERR_IO;
        }
    } else {
        if (card->base_addr != base_addr) {
            return IVORY_ERR_INVALID_ARG;
        }
        if (card->num_photons != n_b) {
            if (!ft_alloc_card_storage(card, n_b)) {
                return IVORY_ERR_OOM;
            }
        }
    }

    /* Pass 2: Commit validated payload into card state */
    const uint8_t *p = src + 24U;
    card->ccu_primary        = ((flags & 1U) != 0U);
    card->vsync_wait_pending = ((flags & 2U) != 0U);
    card->prev_vertical      = ((flags & 8U) != 0U);
    card->width              = width;
    card->height             = height;

    for (uint32_t i = 0U; i < 4U; i++) {
        card->dp_plane_mask[i]  = ft_take_u32(&p);
        card->dp_alu[i]         = ft_take_u32(&p);
        card->dp_fill_data_a[i] = ft_take_u32(&p);
        card->dp_fill_data_b[i] = ft_take_u32(&p);
    }
    card->dp_draw_inc8      = ft_take_u32(&p);
    card->dp_draw_inc16     = ft_take_u32(&p);
    card->dp_config         = ft_take_u32(&p);
    card->dp_draw_ctrl      = ft_take_u32(&p);
    card->dp_draw_data8     = ft_take_u32(&p);
    card->dp_draw_data16    = ft_take_u32(&p);
    card->dp_src_shift      = ft_take_u32(&p);
    card->dp_mask_shift     = ft_take_u32(&p);
    card->dirty_seq         = ft_take_u32(&p) + 1U;
    card->vblank_accum_us   = ft_take_u64(&p);
    card->vblank_count      = ft_take_u64(&p);
    card->vram_writes       = ft_take_u64(&p);
    card->hle_cmds_executed = ft_take_u64(&p);

    for (uint32_t b = 0U; b < n_b; b++) {
        PhotonBoard *pb = &card->boards[b];
        pb->vme_interrupt = ft_take_u32(&p);
        for (uint32_t i = 0U; i < 8U; i++) {
            pb->display_mem_mode[i] = ft_take_u32(&p);
        }
        pb->display_mem_config = ft_take_u32(&p);
        pb->refresh_period     = ft_take_u32(&p);
        pb->refresh_count      = ft_take_u32(&p);
        pb->asq_comm           = ft_take_u32(&p);
        uint32_t mc_raw        = ft_take_u32(&p);
        uint32_t ro_bits       = FT_MC_INTERBOARD_FIFO_FULL_N |
                                 ((n_b > 1U) ? FT_MC_BABY_BACKPLANE : 0U);
        pb->main_control       = (mc_raw & ~FT_MC_BABY_BACKPLANE) | ro_bits;
        pb->framegrabber_ctrl  = ft_take_u32(&p);
        pb->interboard_ctrl    = ft_take_u32(&p);
        pb->ramdac_addr        = ft_take_u32(&p) & 0x3FFU;
        pb->pan                = ft_take_u32(&p) & 0x1FU;
        pb->zoom               = ft_take_u32(&p) & 0xFFU;
        pb->vdp_ctrl2          = ft_take_u32(&p) & 0xFFU;
        pb->vdp_ctrl3          = ft_take_u32(&p) & 0xFFU;
        pb->line_start_0       = ft_take_u32(&p) & 0xFFU;
        pb->line_start_1       = ft_take_u32(&p) & 0xFFU;
        pb->line_length_0      = ft_take_u32(&p) & 0xFFU;
        pb->line_length_1      = ft_take_u32(&p) & 0xFFU;
        pb->video_backtiming   = ft_take_u32(&p);
        pb->video_config       = ft_take_u32(&p);
        pb->debug_memory       = ft_take_u32(&p);
        pb->fpu_control        = ft_take_u32(&p);
        uint32_t lvl           = ft_take_u32(&p);
        uint32_t vec           = ft_take_u32(&p);
        pb->irq_level          = (lvl <= 7U) ? (uint8_t)lvl : 0U;
        pb->irq_vector         = (vec != (uint32_t)VME_RESERVED_SLAVE_VECTOR)
                                     ? (uint8_t)(vec & 0xFFU)
                                     : VME_FRAMETHROWER_DEFAULT_IRQ_VECTOR;
        pb->irq_pending        = (ft_take_u32(&p) != 0U);

        for (uint32_t i = 0U; i < FT_RAMDAC_PRIMARY_ENTRIES; i++) {
            pb->ramdac_primary[i] = ft_take_u32(&p);
        }
        for (uint32_t i = 0U; i < FT_RAMDAC_ALT_ENTRIES; i++) {
            pb->ramdac_alt[i] = ft_take_u32(&p);
        }
        for (uint32_t i = 0U; i < FT_RAMDAC_OVL_ENTRIES; i++) {
            pb->ramdac_ovl[i] = ft_take_u32(&p);
        }
        for (uint32_t i = 0U; i < FT_RAMDAC_CTRL_ENTRIES; i++) {
            pb->ramdac_ctrl[i] = ft_take_u32(&p);
        }
    }

    for (uint32_t b = 0U; b < n_b; b++) {
        ft_take_word_chunks(&p, card->boards[b].scratchpad,  FT_SPAD_WORDS);
        ft_take_word_chunks(&p, card->boards[b].ucode_bank0, FT_UCODE_WORDS);
        ft_take_word_chunks(&p, card->boards[b].ucode_bank1, FT_UCODE_WORDS);
    }

    memset(card->vram, 0, card->vram_bytes);
    uint32_t vram_n = ft_take_u32(&p);
    for (uint32_t i = 0U; i < vram_n; i++) {
        uint32_t c = ft_take_u32(&p);
        memcpy(card->vram + (size_t)c * FT_SNAP_CHUNK_BYTES, p, FT_SNAP_CHUNK_BYTES);
        p += FT_SNAP_CHUNK_BYTES;
    }

    ft_notify_irq_change(card);
    return IVORY_OK;
}
