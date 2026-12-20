/*
 * SPDX-License-Identifier: MIT
 *
 * vme_univision.c — Univision UDC-3400 VMEbus Color Graphics Board
 *                   (Milestone 3a + Milestone 3b Intel 82786 GP & DP)
 *
 * From-scratch C11 implementation cross-checked against:
 *   - docs/color-graphics-plan.md (Section 5, Milestones 3a & 3b)
 *   - genera-original/sys.sct/color/univision.lisp.~249~
 *   - genera-original/sys.sct/color/univision-82786.lisp.~194~
 *   - genera-original/sys.sct/color/imach-common-color.lisp.~32~
 *   - genera-original/sys.sct/color/vme-color.lisp.~130~
 *   - Intel 82786 Graphics Coprocessor User's Manual (1988)
 *
 * Zero writable .data/.bss globals; zero OS/SDL headers.
 */

#include "ivory_emu.h"

#include <stdlib.h>
#include <string.h>

extern void *vme_bus_find_card_ctx_internal(VmeBus *bus, VmeCardKind kind);

/* ========================================================================== *
 * Private Hardware & Intel 82786 GP/DP Constants                             *
 * ========================================================================== */

#define UNIVISION_VBLANK_PERIOD_US UINT64_C(16667) /* ~60 Hz vertical sync   */
#define UNIVISION_OVL_STRIDE_BYTES 256U            /* 2048 px / 8 bits       */

/* Full Intel 82786 internal register space: BIU (0x00..0x1F), GP (0x20..0x3F), DP (0x40..0x7F) */
#define U82786_REG_SPACE_SIZE      UINT32_C(0x80)
#define U82786_REG_BIU_CTRL        UINT32_C(0x04)
#define U82786_REG_GP_OPCODE       UINT32_C(0x20)
#define U82786_REG_GP_LINK_L       UINT32_C(0x22)
#define U82786_REG_GP_LINK_H       UINT32_C(0x24)
#define U82786_REG_GP_STATUS       UINT32_C(0x26)
#define U82786_REG_GP_PC_L         UINT32_C(0x28)
#define U82786_REG_GP_PC_H         UINT32_C(0x2A)
#define U82786_REG_DP_OPCODE       UINT32_C(0x40)
#define U82786_REG_DP_ADDR_L       UINT32_C(0x42)
#define U82786_REG_DP_ADDR_H       UINT32_C(0x44)
#define U82786_REG_DP_REG_ID       UINT32_C(0x46)
#define U82786_REG_DP_STATUS       UINT32_C(0x48)
#define U82786_REG_DP_DEF_VIDEO    UINT32_C(0x4A)

/* Intel 82786 internal 22-bit memory map on Univision UDC-3400 */
#define U82786_ADDR_MASK           UINT32_C(0x003FFFFE) /* 22-bit even byte  */
#define U82786_MEM_FB_BASE         UINT32_C(0x000000)   /* 2 MiB (8bpp view) */
#define U82786_MEM_FB_SIZE         UINT32_C(0x200000)
#define U82786_MEM_OVL0_BASE       UINT32_C(0x200000)   /* 256 KiB           */
#define U82786_MEM_OVL1_BASE       UINT32_C(0x240000)   /* 256 KiB           */
#define U82786_MEM_DLIST_BASE      UINT32_C(0x280000)   /* 512 KiB           */

/* Intel 82786 GP Status Register (GSTAT, +0x226) bits */
#define U82786_GSTAT_GPOLL         UINT16_C(0x0080) /* #o200: Poll/Halted    */
#define U82786_GSTAT_GRCD          UINT16_C(0x0040) /* #o100: Illegal opcode */
#define U82786_GSTAT_GINT          UINT16_C(0x0020) /* #o040: INTR_GEN       */
#define U82786_GSTAT_GPSC          UINT16_C(0x0010) /* #o020: Pick success   */
#define U82786_GSTAT_GBCOV         UINT16_C(0x0008) /* #o010: Blt/Char clip  */
#define U82786_GSTAT_GBMOV         UINT16_C(0x0004) /* #o004: Geom clip      */
#define U82786_GSTAT_GCTP          UINT16_C(0x0002) /* #o002: Char trap      */
#define U82786_GSTAT_GIBMD         UINT16_C(0x0001) /* #o001: Illegal bitmap */

/* Intel 82786 GP Opcodes (high byte of command word; bit 0 = GECL/HALT) */
#define U82786_OP_GOTO             0x02U
#define U82786_OP_NOOP             0x03U
#define U82786_OP_DEF_TEX_OPAQUE   0x06U
#define U82786_OP_DEF_TEX_TRANSP   0x07U
#define U82786_OP_DEF_CHAR_WORD    0x0AU
#define U82786_OP_DEF_CHAR_BYTE    0x0BU
#define U82786_OP_GEN_INT          0x0EU
#define U82786_OP_CALL             0x0FU
#define U82786_OP_RETURN           0x17U
#define U82786_OP_DEF_BITMAP       0x1AU
#define U82786_OP_DUMP_REG         0x29U
#define U82786_OP_LOAD_REG         0x34U
#define U82786_OP_DEF_COLORS       0x3DU
#define U82786_OP_DEF_LOGICAL_OP   0x41U
#define U82786_OP_ENTER_PICK       0x44U
#define U82786_OP_EXIT_PICK        0x45U
#define U82786_OP_DEF_CLIP_RECT    0x46U
#define U82786_OP_DEF_CHAR_SPACE   0x4DU
#define U82786_OP_DEF_CHAR_ORIENT  0x4EU
#define U82786_OP_MOVE             0x4FU
#define U82786_OP_REL_MOVE         0x52U
#define U82786_OP_DRAW_POINT       0x53U
#define U82786_OP_DRAW_LINE        0x54U
#define U82786_OP_DRAW_LINE_NOEND  0x55U
#define U82786_OP_DRAW_RECT        0x58U
#define U82786_OP_BITBLT           0x64U
#define U82786_OP_ARC_EXCL         0x68U
#define U82786_OP_ARC_INCL         0x69U
#define U82786_OP_DRAW_POLYGON     0x73U
#define U82786_OP_DRAW_POLYLINE    0x74U
#define U82786_OP_DRAW_CIRCLE      0x8EU
#define U82786_OP_CHAR_OPAQUE      0xA6U
#define U82786_OP_CHAR_TRANSP      0xA7U
#define U82786_OP_CHAR_RV_OPAQUE   0xA8U
#define U82786_OP_CHAR_RV_TRANSP   0xA9U
#define U82786_OP_BITBLT_M         0xAEU
#define U82786_OP_INCR_POINTS      0xB4U
#define U82786_OP_SCAN_LINES       0xBAU
#define U82786_OP_EBITBLT_EO       0xD4U
#define U82786_OP_EBITBLT_ET       0xD5U
#define U82786_OP_EBITBLT_ERO      0xD6U
#define U82786_OP_EBITBLT_ERT      0xD7U
/* Symbolics custom halt opcodes (univision-82786.lisp:320-325) */
#define U82786_OP_SYM_UNDERFLOW    0xFDU
#define U82786_OP_SYM_DATA_BLOCK   0xFEU
#define U82786_OP_SYM_PLANE_ENABLE 0xFFU

/* Intel 82786 GP Control & Context Register IDs (C-step + D-step) */
#define U82786_RID_GCOMM           0x0002U
#define U82786_RID_GPOEM           0x0003U
#define U82786_RID_GIMR            0x0004U
#define U82786_RID_GCHOR           0x0007U
#define U82786_RID_GBPP_WO         0x0008U
#define U82786_RID_GCX             0x0010U
#define U82786_RID_GCY             0x0011U
#define U82786_RID_GPAT            0x0012U
#define U82786_RID_GSPAC           0x0013U
#define U82786_RID_GCNT_D          0x0014U
#define U82786_RID_GCNT_C          0x0015U
#define U82786_RID_GN              0x0016U
#define U82786_RID_GVERS           0x0017U
#define U82786_RID_TEMP            0x0019U
#define U82786_RID_GFCODE_C        0x001CU
#define U82786_RID_GXMAX           0x0090U
#define U82786_RID_GYMAX           0x0091U
#define U82786_RID_GXMIN_D         0x0094U
#define U82786_RID_GYMIN_D         0x0095U
#define U82786_RID_GXMIN_C         0x0096U
#define U82786_RID_GYMIN_C         0x0097U
#define U82786_RID_GMASK           0x0099U
#define U82786_RID_GBGC            0x009BU
#define U82786_RID_GFGC            0x009CU
#define U82786_RID_GFCODE_D        0x009EU
#define U82786_RID_GBPP_RO         0x009FU
#define U82786_RID_GCHA            0x010BU
#define U82786_RID_GSP             0x010CU
#define U82786_RID_GCA             0x010DU
#define U82786_RID_GBORG           0x010FU
#define U82786_RID_GCIP            0x01ACU

/* Intel 82786 DP Command Opcodes (+0x240) */
#define U82786_DP_OP_LD_RG         0x04U
#define U82786_DP_OP_LD_ALL        0x05U
#define U82786_DP_OP_DMP_RG        0x06U
#define U82786_DP_OP_DMP_ALL       0x07U
#define U82786_DP_NUM_REGS         42U
#define U82786_DP_STAT_ECL         UINT16_C(0x0001)

/* Safety step cap against infinite GP command loops */
#define U82786_MAX_GP_STEPS        UINT32_C(262144)
#define U82786_MAX_PRIM_COUNT      UINT32_C(32768)

/* ========================================================================== *
 * Device State Structs                                                       *
 * ========================================================================== */

typedef struct Bt458Dac {
    uint8_t addr;         /* 8-bit auto-incrementing address register         */
    uint8_t sub_idx;      /* 0=R, 1=G, 2=B sub-cycle counter                  */
    uint8_t rmask;        /* CR 0x04 Read Mask (default 0xFF)                 */
    uint8_t bmask;        /* CR 0x05 Blink Mask (default 0x00)                */
    uint8_t cmd;          /* CR 0x06 Command Reg (default 0x40: RAM_ENABLE=1) */
    uint8_t test;         /* CR 0x07 Test Reg (default 0x00)                  */
    uint8_t pal[256][3];  /* 256 x RGB main color palette                     */
    uint8_t ovl[4][3];    /* 4 x RGB overlay color palette                    */
} Bt458Dac;

typedef struct Intel82786Gp {
    uint32_t pc;              /* GCIP: 22-bit even byte address               */
    uint32_t stack_ptr;       /* GSP (0x10C): 22-bit even byte address        */
    uint16_t poll_mask;       /* GPOEM (0x003): 6-bit active-low poll mask    */
    uint16_t int_mask;        /* GIMR (0x004): 8-bit active-low IRQ mask      */
    uint16_t status;          /* GSTAT (+0x26): 8-bit GP status flags         */
    uint16_t char_count;      /* GCNT (0x014/0x015): remaining char count     */

    uint32_t bm_origin;       /* GBORG (0x10F): active bitmap origin address  */
    uint16_t bm_xmax;         /* Width - 1 (pixels)                           */
    uint16_t bm_ymax;         /* Height - 1 (pixels)                          */
    uint16_t bm_words_line;   /* GN (0x016): 16-bit words per scanline        */
    uint8_t  bm_bpp;          /* GBPP: 1, 2, 4, or 8                          */
    bool     bm_valid;

    int16_t  clip_xmin;       /* GXMIN                                        */
    int16_t  clip_ymin;       /* GYMIN                                        */
    int16_t  clip_xmax;       /* GXMAX                                        */
    int16_t  clip_ymax;       /* GYMAX                                        */

    int16_t  cx;              /* GCX: current X position (GCPP)               */
    int16_t  cy;              /* GCY: current Y position (GCPP)               */

    uint16_t fg_color;        /* GFGC (0x09C): replicated foreground color    */
    uint16_t bg_color;        /* GBGC (0x09B): replicated background color    */
    uint16_t pixel_mask;      /* GMASK (0x099): replicated pixel bit mask     */
    uint16_t texture;         /* GPAT (0x012): 16-bit line/pattern texture    */
    uint8_t  fcode;           /* GFCODE (0x01C/0x09E): 4-bit ROP (0..15)      */
    bool     tex_transparent; /* true = 0x07 transparent, false = 0x06 opaque */

    uint32_t font_base;       /* GCHA (0x10B): 22-bit font table base         */
    uint16_t char_orient;     /* GCHOR (0x007): <9:8>=path, <1:0>=rotation    */
    int16_t  char_space;      /* GSPAC (0x013): intercharacter/bitblt space   */
    bool     font_byte_mode;  /* true = 0x0B byte mode, false = 0x0A word     */

    bool     pick_mode;       /* Pick mode enabled (ENTER_PICK/EXIT_PICK)     */
    bool     gstat_read_ack;  /* GSTAT read; next BIU_CTRL read acks GP IRQ   */
    uint16_t reg_gcomm;       /* GCOMM (0x002)                                */
    uint16_t reg_temp;        /* TEMP (0x019)                                 */
} Intel82786Gp;

typedef struct Intel82786Dp {
    uint16_t regs[U82786_DP_NUM_REGS]; /* 42-word Display Control Block       */
    bool     loaded;                   /* True after DP LD_ALL / LD_RG        */
} Intel82786Dp;

typedef struct UnivisionCard {
    MerlinBoard  *board;       /* Parent board for immediate IRQ cache refresh */
    uint32_t      base_addr;
    uint32_t      width;
    uint32_t      height;
    uint8_t       default_bpp;
    uint8_t       irq_level;
    uint8_t       irq_vector;
    uint8_t       _pad;
    uint32_t      status;      /* Low 16 bits; <31:16> always reads 0xC000    */
    uint32_t      control;
    uint32_t      plane_mask;
    uint32_t      dirty_seq;
    uint64_t      vblank_accum_us;
    Bt458Dac      dacs[3];     /* 0=Red (+0x100), 1=Green (+0x110), 2=Blue (+0x120) */
    uint8_t       regs_82786[U82786_REG_SPACE_SIZE];
    Intel82786Gp  gp;
    Intel82786Dp  dp;
    uint8_t      *ovl0;        /* 256 KiB (+0x100000, big-endian bytes)       */
    uint8_t      *ovl1;        /* 256 KiB (+0x140000, big-endian bytes)       */
    uint8_t      *dlist;       /* 512 KiB (+0x180000, big-endian bytes)       */
    uint8_t      *fb;          /* 8 MiB   (+0x800000, big-endian bytes)       */
} UnivisionCard;

/* ========================================================================== *
 * Brooktree Bt458 RAMDAC                                                     *
 * ========================================================================== */

static void bt458_reset(Bt458Dac *dac) {
    memset(dac, 0, sizeof(*dac));
    dac->rmask = 0xFFU;
    dac->cmd   = UNIVISION_BT458_CMD_RAM_ENABLE;
    for (uint32_t i = 0U; i < 256U; i++) {
        dac->pal[i][0] = (uint8_t)i;
        dac->pal[i][1] = (uint8_t)i;
        dac->pal[i][2] = (uint8_t)i;
    }
}

static uint8_t bt458_read_reg(Bt458Dac *dac, uint32_t reg) {
    switch (reg) {
    case 0U: /* Address register */
        return dac->addr;
    case 1U: { /* Color palette data (auto-increments every 3 RGB reads) */
        uint8_t v = dac->pal[dac->addr][dac->sub_idx];
        dac->sub_idx++;
        if (dac->sub_idx >= 3U) {
            dac->sub_idx = 0U;
            dac->addr = (uint8_t)(dac->addr + 1U);
        }
        return v;
    }
    case 2U: /* Control registers indexed by addr */
        switch (dac->addr) {
        case UNIVISION_BT458_CR_READ_MASK:
            return dac->rmask;
        case UNIVISION_BT458_CR_BLINK_MASK:
            return dac->bmask;
        case UNIVISION_BT458_CR_COMMAND:
            return dac->cmd;
        case UNIVISION_BT458_CR_TEST:
            return dac->test;
        default:
            return 0xFFU;
        }
    case 3U: { /* Overlay palette data (4 entries x 3 RGB) */
        uint8_t v = dac->ovl[dac->addr & 3U][dac->sub_idx];
        dac->sub_idx++;
        if (dac->sub_idx >= 3U) {
            dac->sub_idx = 0U;
            dac->addr = (uint8_t)(dac->addr + 1U);
        }
        return v;
    }
    default:
        return 0xFFU;
    }
}

static bool bt458_write_reg(Bt458Dac *dac, uint32_t reg, uint8_t val) {
    switch (reg) {
    case 0U: /* Address register */
        dac->addr    = val;
        dac->sub_idx = 0U;
        return false;
    case 1U: /* Color palette data */
        dac->pal[dac->addr][dac->sub_idx] = val;
        dac->sub_idx++;
        if (dac->sub_idx >= 3U) {
            dac->sub_idx = 0U;
            dac->addr = (uint8_t)(dac->addr + 1U);
        }
        return true;
    case 2U: /* Control registers (does not auto-increment addr) */
        switch (dac->addr) {
        case UNIVISION_BT458_CR_READ_MASK:
            dac->rmask = val;
            return true;
        case UNIVISION_BT458_CR_BLINK_MASK:
            dac->bmask = val;
            return true;
        case UNIVISION_BT458_CR_COMMAND:
            dac->cmd = val;
            return true;
        case UNIVISION_BT458_CR_TEST:
            dac->test = val;
            return false;
        default:
            return false;
        }
    case 3U: /* Overlay palette data */
        dac->ovl[dac->addr & 3U][dac->sub_idx] = val;
        dac->sub_idx++;
        if (dac->sub_idx >= 3U) {
            dac->sub_idx = 0U;
            dac->addr = (uint8_t)(dac->addr + 1U);
        }
        return true;
    default:
        return false;
    }
}

/* ========================================================================== *
 * Intel 82786 Internal Register & Memory Space Helpers                       *
 * ========================================================================== */

static uint16_t u82786_reg_get16(const UnivisionCard *card, uint32_t reg_off) {
    if (reg_off + 1U >= U82786_REG_SPACE_SIZE) {
        return 0U;
    }
    return (uint16_t)(((uint16_t)card->regs_82786[reg_off] << 8) |
                      (uint16_t)card->regs_82786[reg_off + 1U]);
}

static void u82786_reg_set16(UnivisionCard *card, uint32_t reg_off, uint16_t val) {
    if (reg_off + 1U >= U82786_REG_SPACE_SIZE) {
        return;
    }
    card->regs_82786[reg_off]      = (uint8_t)((val >> 8) & 0xFFU);
    card->regs_82786[reg_off + 1U] = (uint8_t)(val & 0xFFU);
}

static void univision_refresh_irq(UnivisionCard *card) {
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
 * Map an 82786 main framebuffer byte offset (0..0x1FFFFF, 2048x1024x8bpp)
 * to the UDC-3400 main framebuffer:
 *   - 8-bit board (default_bpp == 8): linear 1 byte/pixel in card->fb[off].
 *   - 32-bit board (default_bpp == 32):
 *       When CONTROL.BUFFER_SELECT (<15:12>) is nonzero (set by Genera's
 *       set-plane-enable / set-xmode-planes), bit k (k=0..3) selects lane k
 *       of the big-endian 32-bit pixel word fb[off*4 + k]:
 *         bit 3 (0x8) -> lane 3 (<7:0> Red)
 *         bit 2 (0x4) -> lane 2 (<15:8> Green)
 *         bit 1 (0x2) -> lane 1 (<23:16> Blue)
 *         bit 0 (0x1) -> lane 0 (<31:24> Alpha)
 *       When XMODE == 0 && BUFFER_SELECT == 0 (unconfigured 32-bit default),
 *       falls back to linear fb[off] so standalone GP tests work out of the box.
 */
static uint8_t u82786_fb_read_byte(const UnivisionCard *card, uint32_t off) {
    if (off >= U82786_MEM_FB_SIZE || card->fb == NULL) {
        return 0U;
    }
    if (card->default_bpp == 8U) {
        return card->fb[off];
    }
    uint32_t bufsel = (card->control & UNIVISION_CTRL_BUFSEL_MASK) >> UNIVISION_CTRL_BUFSEL_SHIFT;
    if (bufsel == 0U) {
        if ((card->control & UNIVISION_CTRL_XMODE) != 0U) {
            return 0U;
        }
        return card->fb[off];
    }
    for (uint32_t k = 4U; k > 0U; k--) {
        uint32_t lane = k - 1U;
        if ((bufsel & (1U << lane)) != 0U) {
            return card->fb[off * 4U + lane];
        }
    }
    return 0U;
}

static void u82786_fb_write_byte(UnivisionCard *card, uint32_t off, uint8_t val) {
    if (off >= U82786_MEM_FB_SIZE || card->fb == NULL) {
        return;
    }
    if (card->default_bpp == 8U) {
        card->fb[off] = val;
        card->dirty_seq++;
        return;
    }
    uint32_t bufsel = (card->control & UNIVISION_CTRL_BUFSEL_MASK) >> UNIVISION_CTRL_BUFSEL_SHIFT;
    if (bufsel == 0U) {
        if ((card->control & UNIVISION_CTRL_XMODE) == 0U) {
            card->fb[off] = val;
            card->dirty_seq++;
        }
        return;
    }
    for (uint32_t lane = 0U; lane < 4U; lane++) {
        if ((bufsel & (1U << lane)) != 0U) {
            card->fb[off * 4U + lane] = val;
        }
    }
    card->dirty_seq++;
}

static uint16_t u82786_mem_read16(const UnivisionCard *card, uint32_t addr) {
    uint32_t a = addr & U82786_ADDR_MASK;
    if (a < U82786_MEM_FB_SIZE) {
        uint8_t hi = u82786_fb_read_byte(card, a);
        uint8_t lo = u82786_fb_read_byte(card, a + 1U);
        return (uint16_t)(((uint16_t)hi << 8) | (uint16_t)lo);
    }
    if (a >= U82786_MEM_OVL0_BASE && a < (U82786_MEM_OVL0_BASE + UNIVISION_OVERLAY_SIZE)) {
        uint32_t off = a - U82786_MEM_OVL0_BASE;
        return (uint16_t)(((uint16_t)card->ovl0[off] << 8) | (uint16_t)card->ovl0[off + 1U]);
    }
    if (a >= U82786_MEM_OVL1_BASE && a < (U82786_MEM_OVL1_BASE + UNIVISION_OVERLAY_SIZE)) {
        uint32_t off = a - U82786_MEM_OVL1_BASE;
        return (uint16_t)(((uint16_t)card->ovl1[off] << 8) | (uint16_t)card->ovl1[off + 1U]);
    }
    if (a >= U82786_MEM_DLIST_BASE && a < (U82786_MEM_DLIST_BASE + UNIVISION_DLIST_SIZE)) {
        uint32_t off = a - U82786_MEM_DLIST_BASE;
        return (uint16_t)(((uint16_t)card->dlist[off] << 8) | (uint16_t)card->dlist[off + 1U]);
    }
    return 0U;
}

static void u82786_mem_write16(UnivisionCard *card, uint32_t addr, uint16_t val) {
    uint32_t a = addr & U82786_ADDR_MASK;
    uint8_t hi = (uint8_t)((val >> 8) & 0xFFU);
    uint8_t lo = (uint8_t)(val & 0xFFU);
    if (a < U82786_MEM_FB_SIZE) {
        u82786_fb_write_byte(card, a, hi);
        u82786_fb_write_byte(card, a + 1U, lo);
        return;
    }
    if (a >= U82786_MEM_OVL0_BASE && a < (U82786_MEM_OVL0_BASE + UNIVISION_OVERLAY_SIZE)) {
        uint32_t off = a - U82786_MEM_OVL0_BASE;
        card->ovl0[off]      = hi;
        card->ovl0[off + 1U] = lo;
        card->dirty_seq++;
        return;
    }
    if (a >= U82786_MEM_OVL1_BASE && a < (U82786_MEM_OVL1_BASE + UNIVISION_OVERLAY_SIZE)) {
        uint32_t off = a - U82786_MEM_OVL1_BASE;
        card->ovl1[off]      = hi;
        card->ovl1[off + 1U] = lo;
        card->dirty_seq++;
        return;
    }
    if (a >= U82786_MEM_DLIST_BASE && a < (U82786_MEM_DLIST_BASE + UNIVISION_DLIST_SIZE)) {
        uint32_t off = a - U82786_MEM_DLIST_BASE;
        card->dlist[off]      = hi;
        card->dlist[off + 1U] = lo;
        return;
    }
}

static uint32_t u82786_make_addr22(uint16_t lo, uint16_t hi) {
    return ((((uint32_t)hi & 0x3FU) << 16) | ((uint32_t)lo & 0xFFFEU)) & U82786_ADDR_MASK;
}

/* ========================================================================== *
 * Intel 82786 GP Pixel & ROP Helpers                                         *
 * ========================================================================== */

static uint8_t u82786_apply_rop(uint8_t fcode, uint8_t src, uint8_t dst, uint8_t pmask) {
    uint8_t r = 0U;
    if ((fcode & 8U) != 0U) {
        r |= (uint8_t)((uint8_t)(~src) & (uint8_t)(~dst));
    }
    if ((fcode & 4U) != 0U) {
        r |= (uint8_t)(src & (uint8_t)(~dst));
    }
    if ((fcode & 2U) != 0U) {
        r |= (uint8_t)((uint8_t)(~src) & dst);
    }
    if ((fcode & 1U) != 0U) {
        r |= (uint8_t)(src & dst);
    }
    return (uint8_t)((dst & (uint8_t)~pmask) | (r & pmask));
}

static uint8_t u82786_bm_read_pixel(const UnivisionCard *card,
                                    uint32_t origin, uint16_t words_line,
                                    uint8_t bpp, int32_t x, int32_t y) {
    if (x < 0 || y < 0 || bpp == 0U) {
        return 0U;
    }
    uint32_t bit_in_row = (uint32_t)x * (uint32_t)bpp;
    uint32_t word_off   = (uint32_t)y * (uint32_t)words_line + (bit_in_row >> 4);
    uint32_t word_addr  = (origin + (word_off << 1)) & U82786_ADDR_MASK;
    uint16_t word       = u82786_mem_read16(card, word_addr);
    uint32_t shift      = 16U - (uint32_t)bpp - (bit_in_row & 15U);
    uint8_t  mask       = (uint8_t)((1U << bpp) - 1U);
    return (uint8_t)((word >> shift) & mask);
}

static void u82786_bm_write_pixel(UnivisionCard *card,
                                  uint32_t origin, uint16_t words_line,
                                  uint8_t bpp, int32_t x, int32_t y,
                                  uint8_t src_val, uint8_t fcode, uint8_t pmask) {
    if (x < 0 || y < 0 || bpp == 0U) {
        return;
    }
    uint8_t bpp_mask = (uint8_t)((1U << bpp) - 1U);
    uint8_t eff_mask = (uint8_t)(pmask & bpp_mask);
    if (eff_mask == 0U) {
        return;
    }
    uint32_t bit_in_row = (uint32_t)x * (uint32_t)bpp;
    uint32_t word_off   = (uint32_t)y * (uint32_t)words_line + (bit_in_row >> 4);
    uint32_t word_addr  = (origin + (word_off << 1)) & U82786_ADDR_MASK;
    uint32_t shift      = 16U - (uint32_t)bpp - (bit_in_row & 15U);

    if (bpp == 8U && word_addr < U82786_MEM_FB_SIZE) {
        uint32_t byte_addr = word_addr + ((shift == 0U) ? 1U : 0U);
        uint8_t  dst = (fcode == 0x5U && eff_mask == 0xFFU)
                           ? 0U
                           : u82786_fb_read_byte(card, byte_addr);
        uint8_t  res = u82786_apply_rop(fcode, src_val, dst, eff_mask);
        u82786_fb_write_byte(card, byte_addr, res);
        return;
    }

    uint16_t word = u82786_mem_read16(card, word_addr);
    uint8_t  dst  = (uint8_t)((word >> shift) & bpp_mask);
    uint8_t  res  = u82786_apply_rop(fcode, (uint8_t)(src_val & bpp_mask), dst, eff_mask);
    uint16_t clr  = (uint16_t)~((uint16_t)bpp_mask << shift);
    uint16_t nwd  = (uint16_t)((word & clr) | ((uint16_t)(res & bpp_mask) << shift));
    u82786_mem_write16(card, word_addr, nwd);
}

static bool gp_in_clip(const Intel82786Gp *gp, int32_t x, int32_t y) {
    return x >= (int32_t)gp->clip_xmin && x <= (int32_t)gp->clip_xmax &&
           y >= (int32_t)gp->clip_ymin && y <= (int32_t)gp->clip_ymax &&
           x >= 0 && x <= (int32_t)gp->bm_xmax &&
           y >= 0 && y <= (int32_t)gp->bm_ymax;
}

static void gp_plot_geom_pixel(UnivisionCard *card, int32_t x, int32_t y,
                               bool use_texture, uint32_t tex_bit_idx, bool allow_pick) {
    Intel82786Gp *gp = &card->gp;
    if (!gp->bm_valid) {
        return;
    }
    bool inside = gp_in_clip(gp, x, y);
    if (gp->pick_mode && allow_pick) {
        if (inside) {
            gp->status |= U82786_GSTAT_GPSC;
        }
        return;
    }
    if (!inside) {
        gp->status |= U82786_GSTAT_GBMOV;
        return;
    }

    uint8_t bpp_mask = (uint8_t)((1U << gp->bm_bpp) - 1U);
    uint8_t pmask    = (uint8_t)(gp->pixel_mask & bpp_mask);
    uint8_t color    = (uint8_t)(gp->fg_color & bpp_mask);

    if (use_texture) {
        uint32_t bit_pos = 15U - (tex_bit_idx & 15U);
        bool     pat_on  = ((gp->texture >> bit_pos) & 1U) != 0U;
        if (!pat_on) {
            if (gp->tex_transparent) {
                return;
            }
            color = (uint8_t)(gp->bg_color & bpp_mask);
        }
    }

    u82786_bm_write_pixel(card, gp->bm_origin, gp->bm_words_line,
                          gp->bm_bpp, x, y, color, gp->fcode, pmask);
}

/* ========================================================================== *
 * Intel 82786 GP Drawing Primitives                                          *
 * ========================================================================== */

static void gp_draw_line_seg(UnivisionCard *card, int32_t x0, int32_t y0,
                             int32_t x1, int32_t y1, bool draw_endpoint,
                             uint32_t *tex_idx) {
    int32_t dx = x1 - x0;
    int32_t dy = y1 - y0;
    int32_t sx = (dx >= 0) ? 1 : -1;
    int32_t sy = (dy >= 0) ? 1 : -1;
    int32_t adx = (dx >= 0) ? dx : -dx;
    int32_t ady = (dy >= 0) ? dy : -dy;

    if (adx == 0 && ady == 0) {
        if (draw_endpoint) {
            gp_plot_geom_pixel(card, x0, y0, true, *tex_idx, true);
            (*tex_idx)++;
        }
        return;
    }

    int32_t x = x0;
    int32_t y = y0;
    int32_t err = adx - ady;
    uint32_t steps = 0U;
    uint32_t max_steps = (uint32_t)(adx + ady + 2);
    if (max_steps > U82786_MAX_PRIM_COUNT * 2U) {
        max_steps = U82786_MAX_PRIM_COUNT * 2U;
    }

    while (steps < max_steps) {
        bool at_end = (x == x1 && y == y1);
        if (at_end) {
            if (draw_endpoint) {
                gp_plot_geom_pixel(card, x, y, true, *tex_idx, true);
                (*tex_idx)++;
            }
            break;
        }
        gp_plot_geom_pixel(card, x, y, true, *tex_idx, true);
        (*tex_idx)++;
        int32_t e2 = err * 2;
        if (e2 > -ady) {
            err -= ady;
            x += sx;
        }
        if (e2 < adx) {
            err += adx;
            y += sy;
        }
        steps++;
    }
}

static void gp_plot_arc_candidate(UnivisionCard *card, int32_t xc, int32_t yc,
                                  int32_t rx, int32_t ry, bool is_arc,
                                  bool is_inclusion, bool rect_valid,
                                  int32_t dxmin, int32_t dymin,
                                  int32_t dxmax, int32_t dymax,
                                  uint32_t *tex_idx) {
    bool draw = true;
    if (is_arc) {
        bool in_rect = rect_valid && rx >= dxmin && rx <= dxmax &&
                       ry >= dymin && ry <= dymax;
        draw = is_inclusion ? in_rect : !in_rect;
    }
    if (draw) {
        /* Pick mode is not supported for Circle and Arc (Manual 2.10.2 & 2.10.7) */
        gp_plot_geom_pixel(card, xc + rx, yc + ry, true, *tex_idx, false);
    }
    (*tex_idx)++;
}

static void gp_draw_circle_or_arc(UnivisionCard *card, int32_t radius,
                                  bool is_arc, bool is_inclusion,
                                  int32_t dxmin, int32_t dymin,
                                  int32_t dxmax, int32_t dymax) {
    if (radius < 0) {
        return;
    }
    int32_t xc = (int32_t)card->gp.cx;
    int32_t yc = (int32_t)card->gp.cy;
    bool rect_valid = (dxmin <= dxmax) && (dymin <= dymax);
    uint32_t tex_idx = 0U;

    if (radius == 0) {
        gp_plot_arc_candidate(card, xc, yc, 0, 0, is_arc, is_inclusion,
                              rect_valid, dxmin, dymin, dxmax, dymax, &tex_idx);
        return;
    }

    if (radius <= 1400) {
        int16_t ox[1024];
        int16_t oy[1024];
        uint32_t n = 0U;
        int32_t x = radius;
        int32_t y = 0;
        int32_t d = 1 - radius;

        while (x >= y && n < 1024U) {
            ox[n] = (int16_t)x;
            oy[n] = (int16_t)y;
            n++;
            y++;
            if (d < 0) {
                d += 2 * y + 1;
            } else {
                x--;
                d += 2 * (y - x) + 1;
            }
        }

        /* 8 octants in exact CCW order from (xc + r, yc), zero duplicate pixels */
        for (uint32_t i = 0U; i < n; i++) {
            gp_plot_arc_candidate(card, xc, yc, ox[i], -oy[i], is_arc, is_inclusion,
                                  rect_valid, dxmin, dymin, dxmax, dymax, &tex_idx);
        }
        for (uint32_t i = n; i > 0U; i--) {
            uint32_t k = i - 1U;
            if (ox[k] == oy[k]) {
                continue;
            }
            gp_plot_arc_candidate(card, xc, yc, oy[k], -ox[k], is_arc, is_inclusion,
                                  rect_valid, dxmin, dymin, dxmax, dymax, &tex_idx);
        }
        for (uint32_t i = 0U; i < n; i++) {
            if (oy[i] == 0) {
                continue;
            }
            gp_plot_arc_candidate(card, xc, yc, -oy[i], -ox[i], is_arc, is_inclusion,
                                  rect_valid, dxmin, dymin, dxmax, dymax, &tex_idx);
        }
        for (uint32_t i = n; i > 0U; i--) {
            uint32_t k = i - 1U;
            if (ox[k] == oy[k]) {
                continue;
            }
            gp_plot_arc_candidate(card, xc, yc, -ox[k], -oy[k], is_arc, is_inclusion,
                                  rect_valid, dxmin, dymin, dxmax, dymax, &tex_idx);
        }
        for (uint32_t i = 0U; i < n; i++) {
            if (oy[i] == 0) {
                continue;
            }
            gp_plot_arc_candidate(card, xc, yc, -ox[i], oy[i], is_arc, is_inclusion,
                                  rect_valid, dxmin, dymin, dxmax, dymax, &tex_idx);
        }
        for (uint32_t i = n; i > 0U; i--) {
            uint32_t k = i - 1U;
            if (ox[k] == oy[k]) {
                continue;
            }
            gp_plot_arc_candidate(card, xc, yc, -oy[k], ox[k], is_arc, is_inclusion,
                                  rect_valid, dxmin, dymin, dxmax, dymax, &tex_idx);
        }
        for (uint32_t i = 0U; i < n; i++) {
            if (oy[i] == 0) {
                continue;
            }
            gp_plot_arc_candidate(card, xc, yc, oy[i], ox[i], is_arc, is_inclusion,
                                  rect_valid, dxmin, dymin, dxmax, dymax, &tex_idx);
        }
        for (uint32_t i = n; i > 0U; i--) {
            uint32_t k = i - 1U;
            if (ox[k] == oy[k] || oy[k] == 0) {
                continue;
            }
            gp_plot_arc_candidate(card, xc, yc, ox[k], oy[k], is_arc, is_inclusion,
                                  rect_valid, dxmin, dymin, dxmax, dymax, &tex_idx);
        }
        return;
    }

    /* Streaming fallback for very large radii > 1400 */
    int32_t x = radius;
    int32_t y = 0;
    int32_t d = 1 - radius;
    while (x >= y) {
        gp_plot_arc_candidate(card, xc, yc,  x, -y, is_arc, is_inclusion, rect_valid, dxmin, dymin, dxmax, dymax, &tex_idx);
        if (y != 0) {
            gp_plot_arc_candidate(card, xc, yc,  x,  y, is_arc, is_inclusion, rect_valid, dxmin, dymin, dxmax, dymax, &tex_idx);
        }
        gp_plot_arc_candidate(card, xc, yc, -x, -y, is_arc, is_inclusion, rect_valid, dxmin, dymin, dxmax, dymax, &tex_idx);
        if (y != 0) {
            gp_plot_arc_candidate(card, xc, yc, -x,  y, is_arc, is_inclusion, rect_valid, dxmin, dymin, dxmax, dymax, &tex_idx);
        }
        if (x != y) {
            gp_plot_arc_candidate(card, xc, yc,  y, -x, is_arc, is_inclusion, rect_valid, dxmin, dymin, dxmax, dymax, &tex_idx);
            if (y != 0) {
                gp_plot_arc_candidate(card, xc, yc, -y, -x, is_arc, is_inclusion, rect_valid, dxmin, dymin, dxmax, dymax, &tex_idx);
            }
            gp_plot_arc_candidate(card, xc, yc,  y,  x, is_arc, is_inclusion, rect_valid, dxmin, dymin, dxmax, dymax, &tex_idx);
            if (y != 0) {
                gp_plot_arc_candidate(card, xc, yc, -y,  x, is_arc, is_inclusion, rect_valid, dxmin, dymin, dxmax, dymax, &tex_idx);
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

static void gp_exec_bitblt(UnivisionCard *card,
                           uint32_t src_origin, uint16_t src_xmax, uint16_t src_ymax,
                           int16_t src_x, int16_t src_y, int16_t dx, int16_t dy) {
    Intel82786Gp *gp = &card->gp;
    if (!gp->bm_valid) {
        return;
    }

    int32_t dst_x = (int32_t)gp->cx;
    int32_t dst_y = (int32_t)gp->cy;

    int32_t w   = (dx >= 0) ? ((int32_t)dx + 1) : (-(int32_t)dx + 1);
    int32_t h   = (dy >= 0) ? ((int32_t)dy + 1) : (-(int32_t)dy + 1);
    int32_t sx0 = (dx >= 0) ? (int32_t)src_x : ((int32_t)src_x + (int32_t)dx);
    int32_t sy0 = (dy >= 0) ? (int32_t)src_y : ((int32_t)src_y + (int32_t)dy);
    int32_t dx0 = (dx >= 0) ? dst_x : (dst_x + (int32_t)dx);
    int32_t dy0 = (dy >= 0) ? dst_y : (dst_y + (int32_t)dy);

    /* Update GCPP: (xc + dx + space, yc) per Intel 82786 Manual 2.10.11 */
    gp->cx = (int16_t)(dst_x + (int32_t)dx + (int32_t)gp->char_space);

    if (w <= 0 || h <= 0) {
        return;
    }
    if ((uint32_t)w > U82786_MAX_PRIM_COUNT) {
        w = (int32_t)U82786_MAX_PRIM_COUNT;
    }
    if ((uint32_t)h > U82786_MAX_PRIM_COUNT) {
        h = (int32_t)U82786_MAX_PRIM_COUNT;
    }

    int32_t dx1 = dx0 + w - 1;
    int32_t dy1 = dy0 + h - 1;

    if (gp->pick_mode) {
        bool overlaps = (dx0 <= (int32_t)gp->clip_xmax && dx1 >= (int32_t)gp->clip_xmin &&
                         dy0 <= (int32_t)gp->clip_ymax && dy1 >= (int32_t)gp->clip_ymin);
        if (overlaps) {
            gp->status |= U82786_GSTAT_GPSC;
        }
        return;
    }

    bool crosses_clip = (dx0 < (int32_t)gp->clip_xmin || dx1 > (int32_t)gp->clip_xmax ||
                         dy0 < (int32_t)gp->clip_ymin || dy1 > (int32_t)gp->clip_ymax ||
                         dx0 < 0 || dx1 > (int32_t)gp->bm_xmax ||
                         dy0 < 0 || dy1 > (int32_t)gp->bm_ymax);
    if (crosses_clip) {
        gp->status |= U82786_GSTAT_GBCOV;
    }

    uint16_t src_words_line = (uint16_t)((((uint32_t)src_xmax + 1U) * (uint32_t)gp->bm_bpp + 15U) / 16U);
    uint8_t  bpp_mask       = (uint8_t)((1U << gp->bm_bpp) - 1U);
    uint8_t  pmask          = (uint8_t)(gp->pixel_mask & bpp_mask);

    /* Overlap-safe iteration order in all 4 directions */
    bool rev_y = (src_origin == gp->bm_origin) && (dy0 > sy0);
    bool rev_x = (src_origin == gp->bm_origin) && (dx0 > sx0);

    for (int32_t ry = 0; ry < h; ry++) {
        int32_t iy = rev_y ? (h - 1 - ry) : ry;
        int32_t ty = dy0 + iy;
        int32_t fy = sy0 + iy;
        if (ty < (int32_t)gp->clip_ymin || ty > (int32_t)gp->clip_ymax ||
            ty < 0 || ty > (int32_t)gp->bm_ymax) {
            continue;
        }
        for (int32_t rx = 0; rx < w; rx++) {
            int32_t ix = rev_x ? (w - 1 - rx) : rx;
            int32_t tx = dx0 + ix;
            int32_t fx = sx0 + ix;
            if (tx < (int32_t)gp->clip_xmin || tx > (int32_t)gp->clip_xmax ||
                tx < 0 || tx > (int32_t)gp->bm_xmax) {
                continue;
            }
            uint8_t spix = 0U;
            if (fx >= 0 && fx <= (int32_t)src_xmax && fy >= 0 && fy <= (int32_t)src_ymax) {
                spix = u82786_bm_read_pixel(card, src_origin, src_words_line,
                                            gp->bm_bpp, fx, fy);
            }
            u82786_bm_write_pixel(card, gp->bm_origin, gp->bm_words_line,
                                  gp->bm_bpp, tx, ty, spix, gp->fcode, pmask);
        }
    }
}

static void gp_exec_ebitblt(UnivisionCard *card, uint8_t op,
                            uint32_t src_origin, uint16_t src_xmax, uint16_t src_ymax,
                            int16_t src_x, int16_t src_y, int16_t dx, int16_t dy) {
    Intel82786Gp *gp = &card->gp;
    if (!gp->bm_valid) {
        return;
    }

    bool transparent = (op == U82786_OP_EBITBLT_ET || op == U82786_OP_EBITBLT_ERT);
    bool reverse_vid = (op == U82786_OP_EBITBLT_ERO || op == U82786_OP_EBITBLT_ERT);

    int32_t dst_x = (int32_t)gp->cx;
    int32_t dst_y = (int32_t)gp->cy;
    int32_t w     = (dx >= 0) ? ((int32_t)dx + 1) : (-(int32_t)dx + 1);
    int32_t h     = (dy >= 0) ? ((int32_t)dy + 1) : (-(int32_t)dy + 1);
    int32_t sx0   = (dx >= 0) ? (int32_t)src_x : ((int32_t)src_x + (int32_t)dx);
    int32_t sy0   = (dy >= 0) ? (int32_t)src_y : ((int32_t)src_y + (int32_t)dy);
    int32_t dx0   = (dx >= 0) ? dst_x : (dst_x + (int32_t)dx);
    int32_t dy0   = (dy >= 0) ? dst_y : (dst_y + (int32_t)dy);

    gp->cx = (int16_t)(dst_x + (int32_t)dx + (int32_t)gp->char_space);
    if (w <= 0 || h <= 0) {
        return;
    }
    if ((uint32_t)w > U82786_MAX_PRIM_COUNT) {
        w = (int32_t)U82786_MAX_PRIM_COUNT;
    }
    if ((uint32_t)h > U82786_MAX_PRIM_COUNT) {
        h = (int32_t)U82786_MAX_PRIM_COUNT;
    }

    int32_t dx1 = dx0 + w - 1;
    int32_t dy1 = dy0 + h - 1;

    if (gp->pick_mode) {
        if (dx0 <= (int32_t)gp->clip_xmax && dx1 >= (int32_t)gp->clip_xmin &&
            dy0 <= (int32_t)gp->clip_ymax && dy1 >= (int32_t)gp->clip_ymin) {
            gp->status |= U82786_GSTAT_GPSC;
        }
        return;
    }

    if (dx0 < (int32_t)gp->clip_xmin || dx1 > (int32_t)gp->clip_xmax ||
        dy0 < (int32_t)gp->clip_ymin || dy1 > (int32_t)gp->clip_ymax ||
        dx0 < 0 || dx1 > (int32_t)gp->bm_xmax ||
        dy0 < 0 || dy1 > (int32_t)gp->bm_ymax) {
        gp->status |= U82786_GSTAT_GBCOV;
    }

    uint16_t src_words_line = (uint16_t)(((uint32_t)src_xmax + 16U) / 16U);
    uint8_t  bpp_mask       = (uint8_t)((1U << gp->bm_bpp) - 1U);
    uint8_t  pmask          = (uint8_t)(gp->pixel_mask & bpp_mask);
    uint8_t  fg             = (uint8_t)(gp->fg_color & bpp_mask);
    uint8_t  bg             = (uint8_t)(gp->bg_color & bpp_mask);

    for (int32_t iy = 0; iy < h; iy++) {
        int32_t ty = dy0 + iy;
        int32_t fy = sy0 + iy;
        if (ty < (int32_t)gp->clip_ymin || ty > (int32_t)gp->clip_ymax ||
            ty < 0 || ty > (int32_t)gp->bm_ymax) {
            continue;
        }
        for (int32_t ix = 0; ix < w; ix++) {
            int32_t tx = dx0 + ix;
            int32_t fx = sx0 + ix;
            if (tx < (int32_t)gp->clip_xmin || tx > (int32_t)gp->clip_xmax ||
                tx < 0 || tx > (int32_t)gp->bm_xmax) {
                continue;
            }
            uint8_t bit = 0U;
            if (fx >= 0 && fx <= (int32_t)src_xmax && fy >= 0 && fy <= (int32_t)src_ymax) {
                bit = u82786_bm_read_pixel(card, src_origin, src_words_line, 1U, fx, fy);
            }
            if (reverse_vid) {
                bit ^= 1U;
            }
            if (bit == 0U && transparent) {
                continue;
            }
            u82786_bm_write_pixel(card, gp->bm_origin, gp->bm_words_line,
                                  gp->bm_bpp, tx, ty, (bit != 0U) ? fg : bg,
                                  gp->fcode, pmask);
        }
    }
}

static bool gp_exec_draw_string(UnivisionCard *card, uint8_t op,
                                uint32_t str_addr, uint16_t n_chars) {
    Intel82786Gp *gp = &card->gp;
    if (!gp->bm_valid || n_chars == 0U) {
        return false;
    }

    bool transparent = (op == U82786_OP_CHAR_TRANSP || op == U82786_OP_CHAR_RV_TRANSP);
    bool reverse_vid = (op == U82786_OP_CHAR_RV_OPAQUE || op == U82786_OP_CHAR_RV_TRANSP);
    uint8_t rot      = (uint8_t)(gp->char_orient & 3U);
    uint8_t path     = (uint8_t)((gp->char_orient >> 8) & 3U);
    uint8_t bpp_mask = (uint8_t)((1U << gp->bm_bpp) - 1U);
    uint8_t pmask    = (uint8_t)(gp->pixel_mask & bpp_mask);
    uint8_t fg       = (uint8_t)(gp->fg_color & bpp_mask);
    uint8_t bg       = (uint8_t)(gp->bg_color & bpp_mask);

    uint32_t count = n_chars;
    if (count > U82786_MAX_PRIM_COUNT) {
        count = U82786_MAX_PRIM_COUNT;
    }

    for (uint32_t i = 0U; i < count; i++) {
        gp->char_count = (uint16_t)(count - i);

        uint32_t cdb_addr;
        if (gp->font_byte_mode) {
            uint16_t sw = u82786_mem_read16(card, str_addr + (i & ~UINT32_C(1)));
            uint8_t  ch = (uint8_t)(((i & 1U) != 0U) ? ((sw >> 8) & 0xFFU) : (sw & 0xFFU));
            uint16_t word_off = u82786_mem_read16(card, gp->font_base + ((uint32_t)ch << 1));
            cdb_addr = (gp->font_base + ((uint32_t)word_off << 1)) & U82786_ADDR_MASK;
        } else {
            uint16_t word_off = u82786_mem_read16(card, str_addr + (i << 1));
            cdb_addr = (gp->font_base + ((uint32_t)word_off << 1)) & U82786_ADDR_MASK;
        }

        uint16_t hdr   = u82786_mem_read16(card, cdb_addr);
        bool     s_bit = (hdr & UINT16_C(0x8000)) != 0U;
        bool     t_bit = (hdr & UINT16_C(0x0080)) != 0U;
        uint32_t cw_m1 = (uint32_t)((hdr >> 8) & 0x0FU);
        uint32_t ch_m1 = (uint32_t)(hdr & 0x0FU);
        uint32_t cw    = cw_m1 + 1U;
        uint32_t ch_h  = ch_m1 + 1U;

        if (t_bit) {
            gp->status |= U82786_GSTAT_GCTP;
            return true; /* Character trap aborts string */
        }

        int32_t base_x = (int32_t)gp->cx;
        int32_t base_y = (int32_t)gp->cy;

        for (uint32_t row = 0U; row < ch_h; row++) {
            uint16_t row_bits = u82786_mem_read16(card, cdb_addr + 2U + (row << 1));
            for (uint32_t col = 0U; col < cw; col++) {
                int32_t px, py;
                switch (rot) {
                case 0U:
                    px = base_x + (int32_t)col;
                    py = base_y + (int32_t)row;
                    break;
                case 1U: /* 90 deg CCW */
                    px = base_x + (int32_t)row;
                    py = base_y - (int32_t)col;
                    break;
                case 2U: /* 180 deg */
                    px = base_x - (int32_t)col;
                    py = base_y - (int32_t)row;
                    break;
                default: /* 270 deg CCW */
                    px = base_x - (int32_t)row;
                    py = base_y + (int32_t)col;
                    break;
                }

                bool inside = gp_in_clip(gp, px, py);
                if (gp->pick_mode) {
                    if (inside) {
                        gp->status |= U82786_GSTAT_GPSC;
                    }
                    continue;
                }
                if (!inside) {
                    gp->status |= U82786_GSTAT_GBCOV;
                    continue;
                }

                uint8_t dot = (uint8_t)((row_bits >> (cw - 1U - col)) & 1U);
                if (reverse_vid) {
                    dot ^= 1U;
                }
                if (dot == 0U && transparent) {
                    continue;
                }
                u82786_bm_write_pixel(card, gp->bm_origin, gp->bm_words_line,
                                      gp->bm_bpp, px, py, (dot != 0U) ? fg : bg,
                                      gp->fcode, pmask);
            }
        }

        if (!s_bit) {
            /*
             * Intel 82786 Manual 2.10.6 + univision-82786.lisp:1630-1635:
             * GCPP advances by (dim - 1) + char_space along the character path.
             */
            int32_t adv_h = (int32_t)(((rot & 1U) != 0U) ? ch_m1 : cw_m1) + (int32_t)gp->char_space;
            int32_t adv_v = (int32_t)(((rot & 1U) != 0U) ? cw_m1 : ch_m1) + (int32_t)gp->char_space;
            switch (path) {
            case 0U: /* 0 deg: right (+X) */
                gp->cx = (int16_t)(base_x + adv_h);
                break;
            case 1U: /* 90 deg CCW: up (-Y) */
                gp->cy = (int16_t)(base_y - adv_v);
                break;
            case 2U: /* 180 deg: left (-X) */
                gp->cx = (int16_t)(base_x - adv_h);
                break;
            default: /* 270 deg CCW: down (+Y) */
                gp->cy = (int16_t)(base_y + adv_v);
                break;
            }
        }
    }

    gp->char_count = 0U;
    return false;
}

/* ========================================================================== *
 * Intel 82786 GP Control / Context Register Load & Dump                      *
 * ========================================================================== */

static uint32_t gp_compute_gca(const Intel82786Gp *gp) {
    if (!gp->bm_valid || gp->cx < 0 || gp->cy < 0) {
        return gp->bm_origin;
    }
    uint32_t bit_in_row = (uint32_t)gp->cx * (uint32_t)gp->bm_bpp;
    uint32_t word_off   = (uint32_t)gp->cy * (uint32_t)gp->bm_words_line + (bit_in_row >> 4);
    return (gp->bm_origin + (word_off << 1)) & U82786_ADDR_MASK;
}

static void gp_load_register(UnivisionCard *card, uint32_t addr, uint16_t reg_id) {
    Intel82786Gp *gp = &card->gp;
    uint16_t lo = u82786_mem_read16(card, addr);
    uint16_t hi = ((reg_id & 0x0100U) != 0U) ? u82786_mem_read16(card, addr + 2U) : 0U;
    uint32_t addr22 = u82786_make_addr22(lo, hi);

    switch (reg_id) {
    case U82786_RID_GCOMM:
        gp->reg_gcomm = lo;
        break;
    case U82786_RID_GPOEM:
        gp->poll_mask = (uint16_t)(lo & 0x003FU);
        break;
    case U82786_RID_GIMR:
        gp->int_mask = (uint16_t)(lo & 0x00FFU);
        break;
    case U82786_RID_GCHOR:
        gp->char_orient = (uint16_t)(lo & 0x0303U);
        break;
    case U82786_RID_GBPP_WO:
    case U82786_RID_GBPP_RO: {
        uint8_t b = (uint8_t)(lo & 0x0FU);
        if (b == 1U || b == 2U || b == 4U || b == 8U) {
            gp->bm_bpp = b;
        }
        break;
    }
    case U82786_RID_GCX:
        gp->cx = (int16_t)lo;
        break;
    case U82786_RID_GCY:
        gp->cy = (int16_t)lo;
        break;
    case U82786_RID_GPAT:
        gp->texture = lo;
        break;
    case U82786_RID_GSPAC:
        gp->char_space = (int16_t)lo;
        break;
    case U82786_RID_GCNT_D:
    case U82786_RID_GCNT_C:
        gp->char_count = lo;
        break;
    case U82786_RID_GN:
        gp->bm_words_line = lo;
        break;
    case U82786_RID_TEMP:
        gp->reg_temp = lo;
        break;
    case U82786_RID_GFCODE_C:
    case U82786_RID_GFCODE_D:
        gp->fcode = (uint8_t)(lo & 0x0FU);
        break;
    case U82786_RID_GXMAX:
        gp->clip_xmax = (int16_t)lo;
        break;
    case U82786_RID_GYMAX:
        gp->clip_ymax = (int16_t)lo;
        break;
    case U82786_RID_GXMIN_D:
    case U82786_RID_GXMIN_C:
        gp->clip_xmin = (int16_t)lo;
        break;
    case U82786_RID_GYMIN_D:
    case U82786_RID_GYMIN_C:
        gp->clip_ymin = (int16_t)lo;
        break;
    case U82786_RID_GMASK:
        gp->pixel_mask = lo;
        break;
    case U82786_RID_GBGC:
        gp->bg_color = lo;
        break;
    case U82786_RID_GFGC:
        gp->fg_color = lo;
        break;
    case U82786_RID_GCHA:
        gp->font_base = addr22;
        break;
    case U82786_RID_GSP:
        gp->stack_ptr = addr22;
        break;
    case U82786_RID_GBORG:
        gp->bm_origin = addr22;
        gp->bm_valid  = true;
        break;
    case U82786_RID_GCA:
    case U82786_RID_GCIP:
    case U82786_RID_GVERS:
    default:
        break;
    }
}

static void gp_dump_register(UnivisionCard *card, uint32_t addr, uint16_t reg_id) {
    const Intel82786Gp *gp = &card->gp;
    if ((reg_id & 0x0100U) != 0U) {
        uint32_t v = 0U;
        switch (reg_id) {
        case U82786_RID_GCHA:  v = gp->font_base;        break;
        case U82786_RID_GSP:   v = gp->stack_ptr;        break;
        case U82786_RID_GCA:   v = gp_compute_gca(gp);   break;
        case U82786_RID_GBORG: v = gp->bm_origin;        break;
        case U82786_RID_GCIP:  v = gp->pc;               break;
        default:               v = 0U;                   break;
        }
        u82786_mem_write16(card, addr, (uint16_t)(v & 0xFFFFU));
        u82786_mem_write16(card, addr + 2U, (uint16_t)((v >> 16) & 0x3FU));
        return;
    }

    uint16_t v = 0U;
    switch (reg_id) {
    case U82786_RID_GCOMM:    v = gp->reg_gcomm;              break;
    case U82786_RID_GPOEM:    v = gp->poll_mask;              break;
    case U82786_RID_GIMR:     v = gp->int_mask;               break;
    case U82786_RID_GCHOR:    v = gp->char_orient;            break;
    case U82786_RID_GCX:      v = (uint16_t)gp->cx;           break;
    case U82786_RID_GCY:      v = (uint16_t)gp->cy;           break;
    case U82786_RID_GPAT:     v = gp->texture;                break;
    case U82786_RID_GSPAC:    v = (uint16_t)gp->char_space;   break;
    case U82786_RID_GCNT_D:
    case U82786_RID_GCNT_C:   v = gp->char_count;             break;
    case U82786_RID_GN:       v = gp->bm_words_line;          break;
    case U82786_RID_GVERS:    v = 5U; /* D-step version */    break;
    case U82786_RID_TEMP:     v = gp->reg_temp;               break;
    case U82786_RID_GFCODE_C:
    case U82786_RID_GFCODE_D: v = (uint16_t)gp->fcode;        break;
    case U82786_RID_GXMAX:    v = (uint16_t)gp->clip_xmax;    break;
    case U82786_RID_GYMAX:    v = (uint16_t)gp->clip_ymax;    break;
    case U82786_RID_GXMIN_D:
    case U82786_RID_GXMIN_C:  v = (uint16_t)gp->clip_xmin;    break;
    case U82786_RID_GYMIN_D:
    case U82786_RID_GYMIN_C:  v = (uint16_t)gp->clip_ymin;    break;
    case U82786_RID_GMASK:    v = gp->pixel_mask;             break;
    case U82786_RID_GBGC:     v = gp->bg_color;               break;
    case U82786_RID_GFGC:     v = gp->fg_color;               break;
    case U82786_RID_GBPP_RO:
    case U82786_RID_GBPP_WO:  v = (uint16_t)gp->bm_bpp;       break;
    default:                  v = 0U;                         break;
    }
    u82786_mem_write16(card, addr, v);
}

/* ========================================================================== *
 * Intel 82786 GP Synchronous Step / Drain Interpreter                        *
 * ========================================================================== */

static void gp_sync_mmio(UnivisionCard *card, uint16_t last_opcode_word) {
    const Intel82786Gp *gp = &card->gp;
    u82786_reg_set16(card, U82786_REG_GP_OPCODE, (uint16_t)(last_opcode_word | 1U));
    u82786_reg_set16(card, U82786_REG_GP_STATUS, gp->status);
    u82786_reg_set16(card, U82786_REG_GP_PC_L, (uint16_t)(gp->pc & 0xFFFFU));
    u82786_reg_set16(card, U82786_REG_GP_PC_H, (uint16_t)((gp->pc >> 16) & 0x003FU));
}

static void gp_eval_interrupt(UnivisionCard *card) {
    uint16_t unmasked = (uint16_t)((card->gp.status & (uint16_t)(~card->gp.int_mask)) & 0x00FFU);
    if (unmasked != 0U && (card->status & UNIVISION_STATUS_INT_ENB) != 0U) {
        card->status |= UNIVISION_STATUS_INT;
        univision_refresh_irq(card);
    }
}

static bool gp_is_valid_opcode(uint8_t op) {
    switch (op) {
    case U82786_OP_GOTO:
    case U82786_OP_NOOP:
    case U82786_OP_DEF_TEX_OPAQUE:
    case U82786_OP_DEF_TEX_TRANSP:
    case U82786_OP_DEF_CHAR_WORD:
    case U82786_OP_DEF_CHAR_BYTE:
    case U82786_OP_GEN_INT:
    case U82786_OP_CALL:
    case U82786_OP_RETURN:
    case U82786_OP_DEF_BITMAP:
    case U82786_OP_DUMP_REG:
    case U82786_OP_LOAD_REG:
    case U82786_OP_DEF_COLORS:
    case U82786_OP_DEF_LOGICAL_OP:
    case U82786_OP_ENTER_PICK:
    case U82786_OP_EXIT_PICK:
    case U82786_OP_DEF_CLIP_RECT:
    case U82786_OP_DEF_CHAR_SPACE:
    case U82786_OP_DEF_CHAR_ORIENT:
    case U82786_OP_MOVE:
    case U82786_OP_REL_MOVE:
    case U82786_OP_DRAW_POINT:
    case U82786_OP_DRAW_LINE:
    case U82786_OP_DRAW_LINE_NOEND:
    case U82786_OP_DRAW_RECT:
    case U82786_OP_BITBLT:
    case U82786_OP_ARC_EXCL:
    case U82786_OP_ARC_INCL:
    case U82786_OP_DRAW_POLYGON:
    case U82786_OP_DRAW_POLYLINE:
    case U82786_OP_DRAW_CIRCLE:
    case U82786_OP_CHAR_OPAQUE:
    case U82786_OP_CHAR_TRANSP:
    case U82786_OP_CHAR_RV_OPAQUE:
    case U82786_OP_CHAR_RV_TRANSP:
    case U82786_OP_BITBLT_M:
    case U82786_OP_INCR_POINTS:
    case U82786_OP_SCAN_LINES:
    case U82786_OP_EBITBLT_EO:
    case U82786_OP_EBITBLT_ET:
    case U82786_OP_EBITBLT_ERO:
    case U82786_OP_EBITBLT_ERT:
        return true;
    default:
        return false;
    }
}

static void gp_execute_kick(UnivisionCard *card) {
    Intel82786Gp *gp = &card->gp;
    uint16_t gr0 = u82786_reg_get16(card, U82786_REG_GP_OPCODE);
    if ((gr0 & 1U) != 0U) {
        /* GECL == 1: stay in Poll State */
        gp->status |= U82786_GSTAT_GPOLL;
        gp_sync_mmio(card, gr0);
        return;
    }

    uint8_t kick_op = (uint8_t)((gr0 >> 8) & 0xFFU);

    /* Clearing GECL in GR0 clears previous POLL/exception status bits (Manual 2.3.4) */
    gp->status         = 0U;
    gp->gstat_read_ack = false;

    if (kick_op == U82786_OP_NOOP) {
        gp->status |= U82786_GSTAT_GPOLL;
        gp_sync_mmio(card, gr0);
        gp_eval_interrupt(card);
        return;
    }

    if (kick_op == U82786_OP_GEN_INT) {
        gp->status |= (uint16_t)(U82786_GSTAT_GINT | U82786_GSTAT_GPOLL);
        gp_sync_mmio(card, gr0);
        gp_eval_interrupt(card);
        return;
    }

    if (kick_op != U82786_OP_GOTO) {
        /* Illegal or unsupported direct GR0 opcode */
        if (!gp_is_valid_opcode(kick_op)) {
            gp->status |= U82786_GSTAT_GRCD;
        }
        gp->status |= U82786_GSTAT_GPOLL;
        gp_sync_mmio(card, gr0);
        gp_eval_interrupt(card);
        return;
    }

    /* LINK / GOTO kick: load PC from LINK_L / LINK_H and drain command list */
    uint16_t link_l = u82786_reg_get16(card, U82786_REG_GP_LINK_L);
    uint16_t link_h = u82786_reg_get16(card, U82786_REG_GP_LINK_H);
    gp->pc = u82786_make_addr22(link_l, link_h);

    uint16_t last_inst = gr0;

    for (uint32_t step = 0U; step < U82786_MAX_GP_STEPS; step++) {
        uint32_t cur_pc = gp->pc;
        uint16_t inst   = u82786_mem_read16(card, cur_pc);
        uint8_t  op     = (uint8_t)((inst >> 8) & 0xFFU);
        bool     gecl   = (inst & 1U) != 0U;
        last_inst       = inst;

        /*
         * Check invalid opcodes first — including Symbolics custom halt opcodes
         * 0xFF (set-plane-enable), 0xFE (data-block), 0xFD (stack-underflow)
         * which combine an illegal opcode with GECL=1 and expect POLL + ILL_OP
         * with PC pointing directly at the halting instruction word.
         */
        if (!gp_is_valid_opcode(op)) {
            gp->status |= (uint16_t)(U82786_GSTAT_GPOLL | U82786_GSTAT_GRCD);
            gp_sync_mmio(card, inst);
            gp_eval_interrupt(card);
            return;
        }

        /* Valid opcode with GECL=1 (e.g. halt-noop 0x0301, halt-goto 0x0201): halt cleanly */
        if (gecl) {
            gp->status |= U82786_GSTAT_GPOLL;
            gp_sync_mmio(card, inst);
            gp_eval_interrupt(card);
            return;
        }

        uint16_t prev_exc = (uint16_t)(gp->status & 0x003FU);
        bool     char_trapped = false;

        switch (op) {
        case U82786_OP_NOOP:
            gp->pc = (cur_pc + 2U) & U82786_ADDR_MASK;
            break;

        case U82786_OP_GOTO: {
            uint16_t lo = u82786_mem_read16(card, cur_pc + 2U);
            uint16_t hi = u82786_mem_read16(card, cur_pc + 4U);
            gp->pc = u82786_make_addr22(lo, hi);
            break;
        }

        case U82786_OP_CALL: {
            uint16_t lo = u82786_mem_read16(card, cur_pc + 2U);
            uint16_t hi = u82786_mem_read16(card, cur_pc + 4U);
            uint32_t ret_addr = (cur_pc + 6U) & U82786_ADDR_MASK;
            gp->stack_ptr = (gp->stack_ptr - 4U) & U82786_ADDR_MASK;
            u82786_mem_write16(card, gp->stack_ptr, (uint16_t)(ret_addr & 0xFFFFU));
            u82786_mem_write16(card, gp->stack_ptr + 2U, (uint16_t)((ret_addr >> 16) & 0x3FU));
            gp->pc = u82786_make_addr22(lo, hi);
            break;
        }

        case U82786_OP_RETURN: {
            uint16_t lo = u82786_mem_read16(card, gp->stack_ptr);
            uint16_t hi = u82786_mem_read16(card, gp->stack_ptr + 2U);
            gp->stack_ptr = (gp->stack_ptr + 4U) & U82786_ADDR_MASK;
            gp->pc = u82786_make_addr22(lo, hi);
            break;
        }

        case U82786_OP_GEN_INT:
            gp->status |= U82786_GSTAT_GINT;
            gp->pc = (cur_pc + 2U) & U82786_ADDR_MASK;
            gp_eval_interrupt(card);
            break;

        case U82786_OP_LOAD_REG: {
            uint16_t lo     = u82786_mem_read16(card, cur_pc + 2U);
            uint16_t hi     = u82786_mem_read16(card, cur_pc + 4U);
            uint16_t reg_id = u82786_mem_read16(card, cur_pc + 6U);
            gp_load_register(card, u82786_make_addr22(lo, hi), reg_id);
            gp->pc = (cur_pc + 8U) & U82786_ADDR_MASK;
            break;
        }

        case U82786_OP_DUMP_REG: {
            uint16_t lo     = u82786_mem_read16(card, cur_pc + 2U);
            uint16_t hi     = u82786_mem_read16(card, cur_pc + 4U);
            uint16_t reg_id = u82786_mem_read16(card, cur_pc + 6U);
            gp_dump_register(card, u82786_make_addr22(lo, hi), reg_id);
            gp->pc = (cur_pc + 8U) & U82786_ADDR_MASK;
            break;
        }

        case U82786_OP_ENTER_PICK:
            gp->pick_mode = true;
            gp->status &= (uint16_t)~U82786_GSTAT_GPSC;
            gp->pc = (cur_pc + 2U) & U82786_ADDR_MASK;
            break;

        case U82786_OP_EXIT_PICK:
            gp->pick_mode = false;
            gp->pc = (cur_pc + 2U) & U82786_ADDR_MASK;
            break;

        case U82786_OP_DEF_BITMAP: {
            uint16_t lo   = u82786_mem_read16(card, cur_pc + 2U);
            uint16_t hi   = u82786_mem_read16(card, cur_pc + 4U);
            uint16_t xmax = u82786_mem_read16(card, cur_pc + 6U);
            uint16_t ymax = u82786_mem_read16(card, cur_pc + 8U);
            uint16_t bppw = u82786_mem_read16(card, cur_pc + 10U);

            bool bad = false;
            uint8_t bpp = (uint8_t)bppw;
            if (bpp != 1U && bpp != 2U && bpp != 4U && bpp != 8U) {
                bad = true;
                bpp = 1U;
            }
            if ((xmax & 0x8000U) != 0U) {
                bad  = true;
                xmax = 0U;
            }
            if ((ymax & 0x8000U) != 0U) {
                bad  = true;
                ymax = 0U;
                bpp  = 1U;
            }
            if (((((uint32_t)xmax + 1U) * (uint32_t)bpp) & 15U) != 0U) {
                bad = true;
            }
            if (bad) {
                gp->status |= U82786_GSTAT_GIBMD;
            }

            gp->bm_origin     = u82786_make_addr22(lo, hi);
            gp->bm_xmax       = xmax;
            gp->bm_ymax       = ymax;
            gp->bm_bpp        = bpp;
            gp->bm_words_line = (uint16_t)((((uint32_t)xmax + 1U) * (uint32_t)bpp + 15U) / 16U);
            gp->bm_valid      = true;
            gp->cx            = 0;
            gp->cy            = 0;
            gp->clip_xmin     = 0;
            gp->clip_ymin     = 0;
            gp->clip_xmax     = (int16_t)xmax;
            gp->clip_ymax     = (int16_t)ymax;
            gp->pc            = (cur_pc + 12U) & U82786_ADDR_MASK;
            break;
        }

        case U82786_OP_DEF_CLIP_RECT:
            gp->clip_xmin = (int16_t)u82786_mem_read16(card, cur_pc + 2U);
            gp->clip_ymin = (int16_t)u82786_mem_read16(card, cur_pc + 4U);
            gp->clip_xmax = (int16_t)u82786_mem_read16(card, cur_pc + 6U);
            gp->clip_ymax = (int16_t)u82786_mem_read16(card, cur_pc + 8U);
            gp->pc        = (cur_pc + 10U) & U82786_ADDR_MASK;
            break;

        case U82786_OP_DEF_COLORS:
            gp->fg_color = u82786_mem_read16(card, cur_pc + 2U);
            gp->bg_color = u82786_mem_read16(card, cur_pc + 4U);
            gp->pc       = (cur_pc + 6U) & U82786_ADDR_MASK;
            break;

        case U82786_OP_DEF_LOGICAL_OP:
            gp->pixel_mask = u82786_mem_read16(card, cur_pc + 2U);
            gp->fcode      = (uint8_t)(u82786_mem_read16(card, cur_pc + 4U) & 0x0FU);
            gp->pc         = (cur_pc + 6U) & U82786_ADDR_MASK;
            break;

        case U82786_OP_DEF_TEX_OPAQUE:
        case U82786_OP_DEF_TEX_TRANSP:
            gp->texture         = u82786_mem_read16(card, cur_pc + 2U);
            gp->tex_transparent = (op == U82786_OP_DEF_TEX_TRANSP);
            gp->pc              = (cur_pc + 4U) & U82786_ADDR_MASK;
            break;

        case U82786_OP_DEF_CHAR_WORD:
        case U82786_OP_DEF_CHAR_BYTE: {
            uint16_t lo = u82786_mem_read16(card, cur_pc + 2U);
            uint16_t hi = u82786_mem_read16(card, cur_pc + 4U);
            gp->font_base      = u82786_make_addr22(lo, hi);
            gp->font_byte_mode = (op == U82786_OP_DEF_CHAR_BYTE);
            gp->pc             = (cur_pc + 6U) & U82786_ADDR_MASK;
            break;
        }

        case U82786_OP_DEF_CHAR_ORIENT:
            gp->char_orient = (uint16_t)(u82786_mem_read16(card, cur_pc + 2U) & 0x0303U);
            gp->pc          = (cur_pc + 4U) & U82786_ADDR_MASK;
            break;

        case U82786_OP_DEF_CHAR_SPACE:
            gp->char_space = (int16_t)u82786_mem_read16(card, cur_pc + 2U);
            gp->pc         = (cur_pc + 4U) & U82786_ADDR_MASK;
            break;

        case U82786_OP_MOVE:
            gp->cx = (int16_t)u82786_mem_read16(card, cur_pc + 2U);
            gp->cy = (int16_t)u82786_mem_read16(card, cur_pc + 4U);
            gp->pc = (cur_pc + 6U) & U82786_ADDR_MASK;
            break;

        case U82786_OP_REL_MOVE: {
            int16_t dx = (int16_t)u82786_mem_read16(card, cur_pc + 2U);
            int16_t dy = (int16_t)u82786_mem_read16(card, cur_pc + 4U);
            gp->cx = (int16_t)(gp->cx + dx);
            gp->cy = (int16_t)(gp->cy + dy);
            gp->pc = (cur_pc + 6U) & U82786_ADDR_MASK;
            break;
        }

        case U82786_OP_DRAW_POINT: {
            int16_t dx = (int16_t)u82786_mem_read16(card, cur_pc + 2U);
            int16_t dy = (int16_t)u82786_mem_read16(card, cur_pc + 4U);
            gp->cx = (int16_t)(gp->cx + dx);
            gp->cy = (int16_t)(gp->cy + dy);
            /* Point is always drawn in foreground color (Manual 2.10.27) */
            gp_plot_geom_pixel(card, (int32_t)gp->cx, (int32_t)gp->cy, false, 0U, true);
            gp->pc = (cur_pc + 6U) & U82786_ADDR_MASK;
            break;
        }

        case U82786_OP_INCR_POINTS: {
            uint16_t lo   = u82786_mem_read16(card, cur_pc + 2U);
            uint16_t hi   = u82786_mem_read16(card, cur_pc + 4U);
            uint16_t npts = u82786_mem_read16(card, cur_pc + 6U);
            uint32_t arr  = u82786_make_addr22(lo, hi);
            uint32_t cnt  = (npts > U82786_MAX_PRIM_COUNT) ? U82786_MAX_PRIM_COUNT : (uint32_t)npts;
            uint32_t tidx = 0U;

            for (uint32_t i = 0U; i < cnt; i++) {
                uint16_t w   = u82786_mem_read16(card, arr + ((i >> 2) << 1));
                uint8_t  nib = (uint8_t)((w >> ((i & 3U) * 4U)) & 0x0FU);
                uint8_t  xc  = (uint8_t)((nib >> 2) & 3U);
                uint8_t  yc  = (uint8_t)(nib & 3U);
                int16_t  ix  = (xc == 1U) ? 1 : ((xc == 2U) ? -1 : 0);
                int16_t  iy  = (yc == 1U) ? 1 : ((yc == 2U) ? -1 : 0);
                gp->cx = (int16_t)(gp->cx + ix);
                gp->cy = (int16_t)(gp->cy + iy);
                gp_plot_geom_pixel(card, (int32_t)gp->cx, (int32_t)gp->cy, true, tidx, true);
                tidx++;
            }
            gp->pc = (cur_pc + 8U) & U82786_ADDR_MASK;
            break;
        }

        case U82786_OP_DRAW_LINE:
        case U82786_OP_DRAW_LINE_NOEND: {
            int16_t dx = (int16_t)u82786_mem_read16(card, cur_pc + 2U);
            int16_t dy = (int16_t)u82786_mem_read16(card, cur_pc + 4U);
            int32_t x0 = (int32_t)gp->cx;
            int32_t y0 = (int32_t)gp->cy;
            int32_t x1 = x0 + (int32_t)dx;
            int32_t y1 = y0 + (int32_t)dy;
            uint32_t tidx = 0U;
            bool draw_end = (op == U82786_OP_DRAW_LINE) || (dx == 0 && dy == 0);
            gp_draw_line_seg(card, x0, y0, x1, y1, draw_end, &tidx);
            gp->cx = (int16_t)x1;
            gp->cy = (int16_t)y1;
            gp->pc = (cur_pc + 6U) & U82786_ADDR_MASK;
            break;
        }

        case U82786_OP_DRAW_RECT: {
            int16_t dx = (int16_t)u82786_mem_read16(card, cur_pc + 2U);
            int16_t dy = (int16_t)u82786_mem_read16(card, cur_pc + 4U);
            int32_t x0 = (int32_t)gp->cx;
            int32_t y0 = (int32_t)gp->cy;
            int32_t x1 = x0 + (int32_t)dx;
            int32_t y1 = y0 + (int32_t)dy;
            uint32_t tidx = 0U;

            if (dx == 0 && dy == 0) {
                gp_plot_geom_pixel(card, x0, y0, true, tidx, true);
            } else if (dy == 0) {
                gp_draw_line_seg(card, x0, y0, x1, y0, true, &tidx);
            } else if (dx == 0) {
                gp_draw_line_seg(card, x0, y0, x0, y1, true, &tidx);
            } else {
                gp_draw_line_seg(card, x0, y0, x1, y0, false, &tidx);
                gp_draw_line_seg(card, x1, y0, x1, y1, false, &tidx);
                gp_draw_line_seg(card, x1, y1, x0, y1, false, &tidx);
                gp_draw_line_seg(card, x0, y1, x0, y0, false, &tidx);
            }
            /* New GCPP is (x + dx, y) per Manual 2.10.30 */
            gp->cx = (int16_t)x1;
            gp->pc = (cur_pc + 6U) & U82786_ADDR_MASK;
            break;
        }

        case U82786_OP_DRAW_POLYGON:
        case U82786_OP_DRAW_POLYLINE: {
            uint16_t lo     = u82786_mem_read16(card, cur_pc + 2U);
            uint16_t hi     = u82786_mem_read16(card, cur_pc + 4U);
            uint16_t nlines = u82786_mem_read16(card, cur_pc + 6U);
            uint32_t arr    = u82786_make_addr22(lo, hi);
            uint32_t cnt    = (nlines > U82786_MAX_PRIM_COUNT) ? U82786_MAX_PRIM_COUNT : (uint32_t)nlines;
            int32_t  xs     = (int32_t)gp->cx;
            int32_t  ys     = (int32_t)gp->cy;
            int32_t  x      = xs;
            int32_t  y      = ys;
            uint32_t tidx   = 0U;
            bool     closed = (op == U82786_OP_DRAW_POLYGON);

            for (uint32_t i = 0U; i < cnt; i++) {
                int16_t dx = (int16_t)u82786_mem_read16(card, arr + (i << 2));
                int16_t dy = (int16_t)u82786_mem_read16(card, arr + (i << 2) + 2U);
                int32_t nx = x + (int32_t)dx;
                int32_t ny = y + (int32_t)dy;
                bool draw_end = (!closed) && (i + 1U == cnt);
                gp_draw_line_seg(card, x, y, nx, ny, draw_end, &tidx);
                x = nx;
                y = ny;
            }
            if (closed && cnt > 0U) {
                gp_draw_line_seg(card, x, y, xs, ys, false, &tidx);
                /* Polygon leaves GCPP at initial point (xs, ys) */
            } else if (!closed) {
                gp->cx = (int16_t)x;
                gp->cy = (int16_t)y;
            }
            gp->pc = (cur_pc + 8U) & U82786_ADDR_MASK;
            break;
        }

        case U82786_OP_DRAW_CIRCLE: {
            int16_t radius = (int16_t)u82786_mem_read16(card, cur_pc + 2U);
            gp_draw_circle_or_arc(card, (int32_t)radius, false, false, 0, 0, 0, 0);
            gp->pc = (cur_pc + 4U) & U82786_ADDR_MASK;
            break;
        }

        case U82786_OP_ARC_EXCL:
        case U82786_OP_ARC_INCL: {
            int16_t dxmin  = (int16_t)u82786_mem_read16(card, cur_pc + 2U);
            int16_t dymin  = (int16_t)u82786_mem_read16(card, cur_pc + 4U);
            int16_t dxmax  = (int16_t)u82786_mem_read16(card, cur_pc + 6U);
            int16_t dymax  = (int16_t)u82786_mem_read16(card, cur_pc + 8U);
            int16_t radius = (int16_t)u82786_mem_read16(card, cur_pc + 10U);
            gp_draw_circle_or_arc(card, (int32_t)radius, true,
                                  (op == U82786_OP_ARC_INCL),
                                  (int32_t)dxmin, (int32_t)dymin,
                                  (int32_t)dxmax, (int32_t)dymax);
            gp->pc = (cur_pc + 12U) & U82786_ADDR_MASK;
            break;
        }

        case U82786_OP_SCAN_LINES: {
            uint16_t lo     = u82786_mem_read16(card, cur_pc + 2U);
            uint16_t hi     = u82786_mem_read16(card, cur_pc + 4U);
            uint16_t nlines = u82786_mem_read16(card, cur_pc + 6U);
            uint32_t arr    = u82786_make_addr22(lo, hi);
            uint32_t cnt    = (nlines > U82786_MAX_PRIM_COUNT) ? U82786_MAX_PRIM_COUNT : (uint32_t)nlines;

            for (uint32_t i = 0U; i < cnt; i++) {
                uint32_t entry  = arr + i * 6U;
                int16_t  dx     = (int16_t)u82786_mem_read16(card, entry);
                int16_t  dy     = (int16_t)u82786_mem_read16(card, entry + 2U);
                int16_t  deltax = (int16_t)u82786_mem_read16(card, entry + 4U);
                gp->cx = (int16_t)(gp->cx + dx);
                gp->cy = (int16_t)(gp->cy + dy);

                int32_t y  = (int32_t)gp->cy;
                int32_t xa = (int32_t)gp->cx;
                int32_t xb = xa + (int32_t)deltax;
                int32_t x_lo = (xa <= xb) ? xa : xb;
                int32_t x_hi = (xa <= xb) ? xb : xa;

                for (int32_t x = x_lo; x <= x_hi; x++) {
                    /* Texture aligned to beginning of bitmap (Manual 2.10.33) */
                    gp_plot_geom_pixel(card, x, y, true, (uint32_t)x & 15U, true);
                }
            }
            gp->pc = (cur_pc + 8U) & U82786_ADDR_MASK;
            break;
        }

        case U82786_OP_BITBLT: {
            int16_t sx = (int16_t)u82786_mem_read16(card, cur_pc + 2U);
            int16_t sy = (int16_t)u82786_mem_read16(card, cur_pc + 4U);
            int16_t dx = (int16_t)u82786_mem_read16(card, cur_pc + 6U);
            int16_t dy = (int16_t)u82786_mem_read16(card, cur_pc + 8U);
            gp_exec_bitblt(card, gp->bm_origin, gp->bm_xmax, gp->bm_ymax, sx, sy, dx, dy);
            gp->pc = (cur_pc + 10U) & U82786_ADDR_MASK;
            break;
        }

        case U82786_OP_BITBLT_M: {
            uint16_t lo   = u82786_mem_read16(card, cur_pc + 2U);
            uint16_t hi   = u82786_mem_read16(card, cur_pc + 4U);
            uint16_t sxm  = u82786_mem_read16(card, cur_pc + 6U);
            uint16_t sym  = u82786_mem_read16(card, cur_pc + 8U);
            int16_t  sx   = (int16_t)u82786_mem_read16(card, cur_pc + 10U);
            int16_t  sy   = (int16_t)u82786_mem_read16(card, cur_pc + 12U);
            int16_t  dx   = (int16_t)u82786_mem_read16(card, cur_pc + 14U);
            int16_t  dy   = (int16_t)u82786_mem_read16(card, cur_pc + 16U);
            gp_exec_bitblt(card, u82786_make_addr22(lo, hi), sxm, sym, sx, sy, dx, dy);
            gp->pc = (cur_pc + 18U) & U82786_ADDR_MASK;
            break;
        }

        case U82786_OP_EBITBLT_EO:
        case U82786_OP_EBITBLT_ET:
        case U82786_OP_EBITBLT_ERO:
        case U82786_OP_EBITBLT_ERT: {
            uint16_t lo   = u82786_mem_read16(card, cur_pc + 2U);
            uint16_t hi   = u82786_mem_read16(card, cur_pc + 4U);
            uint16_t sxm  = u82786_mem_read16(card, cur_pc + 6U);
            uint16_t sym  = u82786_mem_read16(card, cur_pc + 8U);
            int16_t  sx   = (int16_t)u82786_mem_read16(card, cur_pc + 10U);
            int16_t  sy   = (int16_t)u82786_mem_read16(card, cur_pc + 12U);
            int16_t  dx   = (int16_t)u82786_mem_read16(card, cur_pc + 14U);
            int16_t  dy   = (int16_t)u82786_mem_read16(card, cur_pc + 16U);
            gp_exec_ebitblt(card, op, u82786_make_addr22(lo, hi), sxm, sym, sx, sy, dx, dy);
            gp->pc = (cur_pc + 18U) & U82786_ADDR_MASK;
            break;
        }

        case U82786_OP_CHAR_OPAQUE:
        case U82786_OP_CHAR_TRANSP:
        case U82786_OP_CHAR_RV_OPAQUE:
        case U82786_OP_CHAR_RV_TRANSP: {
            uint16_t lo     = u82786_mem_read16(card, cur_pc + 2U);
            uint16_t hi     = u82786_mem_read16(card, cur_pc + 4U);
            uint16_t nchars = u82786_mem_read16(card, cur_pc + 6U);
            char_trapped = gp_exec_draw_string(card, op, u82786_make_addr22(lo, hi), nchars);
            if (!char_trapped) {
                gp->pc = (cur_pc + 8U) & U82786_ADDR_MASK;
            }
            break;
        }

        default:
            gp->status |= (uint16_t)(U82786_GSTAT_GPOLL | U82786_GSTAT_GRCD);
            gp_sync_mmio(card, inst);
            gp_eval_interrupt(card);
            return;
        }

        /* Check newly set exception flags against GPOEM (Poll Mask) and GIMR (Int Mask) */
        uint16_t new_exc = (uint16_t)((gp->status & 0x003FU) & (uint16_t)~prev_exc);
        if (new_exc != 0U) {
            gp_eval_interrupt(card);
            uint16_t poll_trigger = (uint16_t)(new_exc & (uint16_t)(~gp->poll_mask) & 0x003FU);
            if (poll_trigger != 0U) {
                gp->status |= U82786_GSTAT_GPOLL;
                gp_sync_mmio(card, inst);
                gp_eval_interrupt(card);
                return;
            }
        }

        if (char_trapped) {
            /* If GCTP was masked in GPOEM, advance past CHAR command */
            gp->pc = (cur_pc + 8U) & U82786_ADDR_MASK;
        }
    }

    /* Step budget exhausted: halt cleanly in Poll State so emulator never hangs */
    gp->status |= U82786_GSTAT_GPOLL;
    gp_sync_mmio(card, last_inst);
    gp_eval_interrupt(card);
}

/* ========================================================================== *
 * Intel 82786 Display Processor (DP) Command Execution & Scanout State       *
 * ========================================================================== */

static void dp_execute_command(UnivisionCard *card) {
    uint16_t dp_op_word = u82786_reg_get16(card, U82786_REG_DP_OPCODE);
    if ((dp_op_word & 1U) != 0U) {
        return; /* ECL == 1: no command to execute */
    }

    uint8_t  op     = (uint8_t)((dp_op_word >> 8) & 0xFFU);
    uint16_t addr_l = u82786_reg_get16(card, U82786_REG_DP_ADDR_L);
    uint16_t addr_h = u82786_reg_get16(card, U82786_REG_DP_ADDR_H);
    uint16_t reg_id = u82786_reg_get16(card, U82786_REG_DP_REG_ID);
    uint32_t addr   = u82786_make_addr22(addr_l, addr_h);

    switch (op) {
    case U82786_DP_OP_LD_RG:
        if (reg_id + 1U < U82786_DP_NUM_REGS) {
            card->dp.regs[reg_id]      = u82786_mem_read16(card, addr);
            card->dp.regs[reg_id + 1U] = u82786_mem_read16(card, addr + 2U);
            card->dp.loaded = true;
            card->dirty_seq++;
        }
        break;
    case U82786_DP_OP_LD_ALL:
        for (uint32_t i = 0U; i < U82786_DP_NUM_REGS; i++) {
            card->dp.regs[i] = u82786_mem_read16(card, addr + (i << 1));
        }
        card->dp.loaded = true;
        card->dirty_seq++;
        break;
    case U82786_DP_OP_DMP_RG:
        if (reg_id + 1U < U82786_DP_NUM_REGS) {
            u82786_mem_write16(card, addr, card->dp.regs[reg_id]);
            u82786_mem_write16(card, addr + 2U, card->dp.regs[reg_id + 1U]);
        }
        break;
    case U82786_DP_OP_DMP_ALL:
        for (uint32_t i = 0U; i < U82786_DP_NUM_REGS; i++) {
            u82786_mem_write16(card, addr + (i << 1), card->dp.regs[i]);
        }
        break;
    default:
        /* Set RCD (bit 6) in DPStatus for unrecognized DP opcode */
        u82786_reg_set16(card, U82786_REG_DP_STATUS,
                         (uint16_t)(u82786_reg_get16(card, U82786_REG_DP_STATUS) | 0x0040U));
        break;
    }

    /* Mark DP command completed: set ECL in DP Opcode and DP Status */
    u82786_reg_set16(card, U82786_REG_DP_OPCODE, (uint16_t)(dp_op_word | 1U));
    u82786_reg_set16(card, U82786_REG_DP_STATUS,
                     (uint16_t)(u82786_reg_get16(card, U82786_REG_DP_STATUS) | U82786_DP_STAT_ECL));
}

typedef struct UnivisionScanParams {
    uint32_t x_pan;
    uint32_t y_pan;
    uint32_t x_zoom;
    uint32_t y_zoom;
    bool     y_wrap;
} UnivisionScanParams;

static UnivisionScanParams univision_get_scan_params(const UnivisionCard *card) {
    UnivisionScanParams sp;
    sp.x_pan  = 0U;
    sp.y_pan  = 0U;
    sp.x_zoom = 1U;
    sp.y_zoom = 1U;
    sp.y_wrap = true;

    /* UDC-3400 Control Register <7:4> horizontal zoom: 0->1x, 1->2x, 2->4x, 3->8x */
    uint32_t ctrl_zoom = (card->control & UNIVISION_CTRL_ZOOM_MASK) >> UNIVISION_CTRL_ZOOM_SHIFT;
    if (ctrl_zoom != 0U) {
        sp.x_zoom = UINT32_C(1) << (ctrl_zoom & 3U);
    }

    if (card->dp.loaded) {
        /* Word 0x11: ZoomX (<13:8>) and ZoomY (<5:0>) (0 => 1x, n => (n+1)x) */
        uint16_t zoom_reg = card->dp.regs[0x11U];
        sp.y_zoom = (uint32_t)(zoom_reg & 0x3FU) + 1U;
        if (ctrl_zoom == 0U) {
            uint32_t dp_xzoom = (uint32_t)((zoom_reg >> 8) & 0x3FU) + 1U;
            if (dp_xzoom > 1U) {
                sp.x_zoom = dp_xzoom;
            }
        }

        /* Strip 0 Descriptor pointed to by DP regs 0x0E (low) / 0x0F (high) */
        uint32_t desc_addr = u82786_make_addr22(card->dp.regs[0x0EU], card->dp.regs[0x0FU]);
        if (desc_addr >= U82786_MEM_DLIST_BASE &&
            desc_addr + 20U <= (U82786_MEM_DLIST_BASE + UNIVISION_DLIST_SIZE)) {
            uint16_t hdr3       = u82786_mem_read16(card, desc_addr + 6U);
            uint16_t bm_width   = u82786_mem_read16(card, desc_addr + 8U);
            uint16_t sa_lo      = u82786_mem_read16(card, desc_addr + 10U);
            uint16_t sa_hi      = u82786_mem_read16(card, desc_addr + 12U);
            uint32_t start_addr = (((uint32_t)sa_hi & 0x3FU) << 16) | (uint32_t)sa_lo;
            uint32_t stride     = (bm_width != 0U) ? (uint32_t)bm_width : UNIVISION_FB_STRIDE_PIXELS;

            /* Strip 0 header word 3 bit 15 (C bit): 0 = wrap to Strip 1, 1 = no wrap */
            sp.y_wrap = ((hdr3 & UINT16_C(0x8000)) == 0U);
            sp.y_pan  = (start_addr / stride) % UNIVISION_FB_MAX_HEIGHT;
            sp.x_pan  = (start_addr % stride) % UNIVISION_FB_STRIDE_PIXELS;
        }
    }
    return sp;
}

/* ========================================================================== *
 * Intel 82786 Reset & Board Control Registers                                *
 * ========================================================================== */

static void univision_reset_82786(UnivisionCard *card) {
    memset(card->regs_82786, 0, sizeof(card->regs_82786));
    memset(&card->gp, 0, sizeof(card->gp));
    memset(&card->dp, 0, sizeof(card->dp));

    card->gp.status     = U82786_GSTAT_GPOLL;
    card->gp.poll_mask  = 0x003FU; /* All 6 exception-poll bits masked on reset */
    /*
     * Unmask GINT (bit 5) by default so standalone GENERATE_INTERRUPT raises
     * VME IRQ cleanly; Genera's INIT-PROGRAM explicitly loads GIMR = #o200.
     */
    card->gp.int_mask   = (uint16_t)(0x00FFU & ~U82786_GSTAT_GINT);
    card->gp.bm_bpp     = 8U;
    card->gp.pixel_mask = 0xFFFFU;
    card->gp.texture    = 0xFFFFU;
    card->gp.fcode      = 0x5U; /* Default ROP = SRC */

    /* GR0 GECL = 1, GSTAT POLL = 1, DP ECL = 1 */
    u82786_reg_set16(card, U82786_REG_GP_OPCODE, 0x0001U);
    u82786_reg_set16(card, U82786_REG_GP_STATUS, card->gp.status);
    u82786_reg_set16(card, U82786_REG_DP_OPCODE, 0x0001U);
    u82786_reg_set16(card, U82786_REG_DP_STATUS, U82786_DP_STAT_ECL);
}

static uint32_t univision_read_ctrl_reg32(const UnivisionCard *card, uint32_t reg_off) {
    switch (reg_off) {
    case UNIVISION_REG_STATUS:
        return (UNIVISION_BOARD_ID << UNIVISION_STATUS_ID_SHIFT) |
               (card->status & UINT32_C(0x0000FFFF));
    case UNIVISION_REG_INT_VECTOR:
        return (uint32_t)card->irq_vector;
    case UNIVISION_REG_CONTROL:
        return card->control;
    case UNIVISION_REG_PLANE_MASK:
        return card->plane_mask;
    default:
        return 0U;
    }
}

static void univision_write_ctrl_reg32(UnivisionCard *card, uint32_t reg_off, uint32_t wval) {
    switch (reg_off) {
    case UNIVISION_REG_STATUS: {
        uint32_t old_status = card->status;
        uint32_t vblank = old_status & UNIVISION_STATUS_VBLANK;
        if ((wval & UNIVISION_STATUS_VBLANK) != 0U) {
            vblank = 0U; /* Sticky VBLANK: write-1-to-clear (univision.lisp:454-458) */
        }
        const uint32_t rw_mask = UNIVISION_STATUS_INT_ENB |
                                 UNIVISION_STATUS_INT |
                                 UNIVISION_STATUS_VIDEO_ENB |
                                 UNIVISION_STATUS_786_RESET;
        card->status = (wval & rw_mask) | vblank;
        if ((wval & UNIVISION_STATUS_786_RESET) != 0U) {
            univision_reset_82786(card);
        }
        if (((old_status ^ card->status) & UNIVISION_STATUS_VIDEO_ENB) != 0U) {
            card->dirty_seq++;
        }
        if (((old_status ^ card->status) & (UNIVISION_STATUS_INT | UNIVISION_STATUS_INT_ENB)) != 0U) {
            univision_refresh_irq(card);
        }
        break;
    }
    case UNIVISION_REG_INT_VECTOR: {
        /*
         * Standard 8-bit vector in <7:0>; also accept Genera's enable-interrupts
         * (univision.lisp:546) which writes tv:vme-window-origin (e.g. 0x90000000)
         * expecting vector = (ldb (byte 8 24) origin).
         */
        uint8_t vec = (uint8_t)(wval & 0xFFU);
        if (vec == 0U && (wval & UINT32_C(0x00FFFFFF)) == 0U && (wval >> 24) != 0U) {
            vec = (uint8_t)(wval >> 24);
        }
        if (vec != (uint8_t)VME_RESERVED_SLAVE_VECTOR) {
            card->irq_vector = vec;
        }
        break;
    }
    case UNIVISION_REG_CONTROL:
        card->control = wval;
        card->dirty_seq++;
        break;
    case UNIVISION_REG_PLANE_MASK:
        card->plane_mask = wval;
        break;
    default:
        break;
    }
}

/* ========================================================================== *
 * Big-Endian Buffer Access Helpers & VMEbus Read/Write                       *
 * ========================================================================== */

static bool buf_read_be(const uint8_t *buf, uint32_t buf_size,
                        uint32_t off, uint8_t size, uint32_t *out) {
    if (size != 1U && size != 2U && size != 4U) {
        return false;
    }
    if ((uint64_t)off + (uint64_t)size > (uint64_t)buf_size) {
        return false;
    }
    uint32_t v = 0U;
    for (uint8_t i = 0U; i < size; i++) {
        v = (v << 8) | (uint32_t)buf[off + i];
    }
    *out = v;
    return true;
}

static bool buf_write_be(uint8_t *buf, uint32_t buf_size,
                         uint32_t off, uint8_t size, uint32_t val) {
    if (size != 1U && size != 2U && size != 4U) {
        return false;
    }
    if ((uint64_t)off + (uint64_t)size > (uint64_t)buf_size) {
        return false;
    }
    for (uint8_t i = 0U; i < size; i++) {
        uint32_t shift = 8U * (uint32_t)(size - 1U - i);
        buf[off + i] = (uint8_t)((val >> shift) & 0xFFU);
    }
    return true;
}

static bool univision_read(void *ctx, uint32_t vme_addr, uint8_t size,
                           uint8_t amod, uint32_t *out) {
    (void)amod;
    UnivisionCard *card = (UnivisionCard *)ctx;
    if (card == NULL || out == NULL || vme_addr < card->base_addr) {
        return false;
    }
    if (size != 1U && size != 2U && size != 4U) {
        return false;
    }

    uint32_t off = vme_addr - card->base_addr;
    if ((uint64_t)off + (uint64_t)size > (uint64_t)VME_UNIVISION_WINDOW_SIZE) {
        return false;
    }

    /* Main Framebuffer (+0x800000, 8 MiB) */
    if (off >= UNIVISION_FB_OFFSET) {
        return buf_read_be(card->fb, UNIVISION_FB_SIZE, off - UNIVISION_FB_OFFSET, size, out);
    }

    /* 82786 Display List SRAM (+0x180000, 512 KiB) */
    if (off >= UNIVISION_DLIST_OFFSET && off < (UNIVISION_DLIST_OFFSET + UNIVISION_DLIST_SIZE)) {
        return buf_read_be(card->dlist, UNIVISION_DLIST_SIZE, off - UNIVISION_DLIST_OFFSET, size, out);
    }

    /* Overlay 1 (+0x140000, 256 KiB) */
    if (off >= UNIVISION_OVERLAY_1_OFFSET &&
        off < (UNIVISION_OVERLAY_1_OFFSET + UNIVISION_OVERLAY_SIZE)) {
        return buf_read_be(card->ovl1, UNIVISION_OVERLAY_SIZE,
                           off - UNIVISION_OVERLAY_1_OFFSET, size, out);
    }

    /* Overlay 0 (+0x100000, 256 KiB) */
    if (off >= UNIVISION_OVERLAY_0_OFFSET &&
        off < (UNIVISION_OVERLAY_0_OFFSET + UNIVISION_OVERLAY_SIZE)) {
        return buf_read_be(card->ovl0, UNIVISION_OVERLAY_SIZE,
                           off - UNIVISION_OVERLAY_0_OFFSET, size, out);
    }

    /* Control / Status / Vector / Plane Mask (+0x000000..+0x00000F) */
    if (off < 0x10U) {
        uint32_t reg_off = off & ~UINT32_C(3);
        uint32_t lane    = off & 3U;
        if (lane + (uint32_t)size > 4U) {
            return false;
        }
        uint32_t word  = univision_read_ctrl_reg32(card, reg_off);
        uint32_t shift = 8U * (4U - (uint32_t)size - lane);
        uint32_t mask  = (size == 4U) ? UINT32_C(0xFFFFFFFF)
                                      : ((UINT32_C(1) << ((uint32_t)size * 8U)) - 1U);
        *out = (word >> shift) & mask;
        return true;
    }

    /* Brooktree Bt458 RAMDACs: Red (+0x100), Green (+0x110), Blue (+0x120) */
    if (off >= UNIVISION_REG_RED_LUT && off < (UNIVISION_REG_BLUE_LUT + 0x10U)) {
        uint32_t dac_idx = (off - UNIVISION_REG_RED_LUT) >> 4;
        uint32_t reg     = (off & 0x0FU) >> 2;
        uint8_t  byte_v  = bt458_read_reg(&card->dacs[dac_idx], reg);
        /* Upper byte lanes float HIGH (0xFFFFFF00 | byte) for 0xF01 ramdac-type probe */
        uint32_t mask    = (size == 4U) ? UINT32_C(0xFFFFFFFF)
                                        : ((UINT32_C(1) << ((uint32_t)size * 8U)) - 1U);
        *out = (UINT32_C(0xFFFFFF00) | (uint32_t)byte_v) & mask;
        return true;
    }

    /* Intel 82786 Internal Registers (+0x000200..+0x00027F: BIU + GP + DP) */
    if (off >= UNIVISION_REG_82786_BASE &&
        off < (UNIVISION_REG_82786_BASE + U82786_REG_SPACE_SIZE)) {
        uint32_t reg_off = off - UNIVISION_REG_82786_BASE;
        /* Keep GP POLL=1 whenever GP is idle (synchronous execution) */
        card->gp.status |= U82786_GSTAT_GPOLL;
        u82786_reg_set16(card, U82786_REG_GP_STATUS, card->gp.status);

        if (!buf_read_be(card->regs_82786, U82786_REG_SPACE_SIZE, reg_off, size, out)) {
            return false;
        }

        /* Track GSTAT + BIU_CTRL interrupt-ack sequence (Manual 2.3.4) */
        if (reg_off <= (U82786_REG_GP_STATUS + 1U) && (reg_off + size) > U82786_REG_GP_STATUS) {
            card->gp.gstat_read_ack = true;
        } else if (card->gp.gstat_read_ack &&
                   reg_off <= (U82786_REG_BIU_CTRL + 1U) && (reg_off + size) > U82786_REG_BIU_CTRL) {
            /* Clear unmasked non-GPOLL status bits on BIU_CTRL ack */
            uint16_t clr = (uint16_t)((~card->gp.int_mask) & 0x007FU);
            card->gp.status = (uint16_t)((card->gp.status & (uint16_t)~clr) | U82786_GSTAT_GPOLL);
            card->gp.gstat_read_ack = false;
            u82786_reg_set16(card, U82786_REG_GP_STATUS, card->gp.status);
        }
        return true;
    }

    /* Unassigned gaps inside the 16 MiB window read 0 cleanly */
    *out = 0U;
    return true;
}

static bool univision_write(void *ctx, uint32_t vme_addr, uint8_t size,
                            uint8_t amod, uint32_t val) {
    (void)amod;
    UnivisionCard *card = (UnivisionCard *)ctx;
    if (card == NULL || vme_addr < card->base_addr) {
        return false;
    }
    if (size != 1U && size != 2U && size != 4U) {
        return false;
    }

    uint32_t off = vme_addr - card->base_addr;
    if ((uint64_t)off + (uint64_t)size > (uint64_t)VME_UNIVISION_WINDOW_SIZE) {
        return false;
    }

    /* Main Framebuffer (+0x800000, 8 MiB) with 32-bit plane-mask gating */
    if (off >= UNIVISION_FB_OFFSET) {
        uint32_t fb_off = off - UNIVISION_FB_OFFSET;
        if ((uint64_t)fb_off + (uint64_t)size > (uint64_t)UNIVISION_FB_SIZE) {
            return false;
        }
        uint32_t pm = card->plane_mask;
        for (uint8_t i = 0U; i < size; i++) {
            uint32_t vshift = 8U * (uint32_t)(size - 1U - i);
            uint8_t  new_b  = (uint8_t)((val >> vshift) & 0xFFU);
            uint32_t lane   = (fb_off + (uint32_t)i) & 3U;
            uint8_t  pm_b   = (uint8_t)((pm >> (8U * (3U - lane))) & 0xFFU);
            uint8_t  old_b  = card->fb[fb_off + i];
            card->fb[fb_off + i] = (uint8_t)((old_b & (uint8_t)~pm_b) | (new_b & pm_b));
        }
        card->dirty_seq++;
        return true;
    }

    /* 82786 Display List SRAM (+0x180000, 512 KiB) */
    if (off >= UNIVISION_DLIST_OFFSET && off < (UNIVISION_DLIST_OFFSET + UNIVISION_DLIST_SIZE)) {
        uint32_t dl_off = off - UNIVISION_DLIST_OFFSET;
        if (!buf_write_be(card->dlist, UNIVISION_DLIST_SIZE, dl_off, size, val)) {
            return false;
        }
        /* Mark display dirty if write modifies active DP Strip Descriptor (pan/wrap) */
        if (card->dp.loaded) {
            uint32_t desc_addr = u82786_make_addr22(card->dp.regs[0x0EU], card->dp.regs[0x0FU]);
            if (desc_addr >= U82786_MEM_DLIST_BASE) {
                uint32_t desc_off = desc_addr - U82786_MEM_DLIST_BASE;
                if (dl_off < desc_off + 64U && (dl_off + size) > desc_off) {
                    card->dirty_seq++;
                }
            }
        }
        return true;
    }

    /* Overlay 1 (+0x140000, 256 KiB) */
    if (off >= UNIVISION_OVERLAY_1_OFFSET &&
        off < (UNIVISION_OVERLAY_1_OFFSET + UNIVISION_OVERLAY_SIZE)) {
        if (!buf_write_be(card->ovl1, UNIVISION_OVERLAY_SIZE,
                          off - UNIVISION_OVERLAY_1_OFFSET, size, val)) {
            return false;
        }
        card->dirty_seq++;
        return true;
    }

    /* Overlay 0 (+0x100000, 256 KiB) */
    if (off >= UNIVISION_OVERLAY_0_OFFSET &&
        off < (UNIVISION_OVERLAY_0_OFFSET + UNIVISION_OVERLAY_SIZE)) {
        if (!buf_write_be(card->ovl0, UNIVISION_OVERLAY_SIZE,
                          off - UNIVISION_OVERLAY_0_OFFSET, size, val)) {
            return false;
        }
        card->dirty_seq++;
        return true;
    }

    /* Control / Status / Vector / Plane Mask (+0x000000..+0x00000F) */
    if (off < 0x10U) {
        uint32_t reg_off = off & ~UINT32_C(3);
        uint32_t lane    = off & 3U;
        if (lane + (uint32_t)size > 4U) {
            return false;
        }
        uint32_t wval = val;
        if (size < 4U) {
            uint32_t shift = 8U * (4U - (uint32_t)size - lane);
            uint32_t mask  = ((UINT32_C(1) << ((uint32_t)size * 8U)) - 1U) << shift;
            uint32_t cur   = univision_read_ctrl_reg32(card, reg_off);
            if (reg_off == UNIVISION_REG_STATUS) {
                /* Preserve W1C semantics: do not re-assert VBLANK from existing status */
                cur &= ~UNIVISION_STATUS_VBLANK;
            }
            wval = (cur & ~mask) | ((val << shift) & mask);
        }
        univision_write_ctrl_reg32(card, reg_off, wval);
        return true;
    }

    /* Brooktree Bt458 RAMDACs (+0x100..+0x12F) */
    if (off >= UNIVISION_REG_RED_LUT && off < (UNIVISION_REG_BLUE_LUT + 0x10U)) {
        uint32_t dac_idx = (off - UNIVISION_REG_RED_LUT) >> 4;
        uint32_t reg     = (off & 0x0FU) >> 2;
        if (bt458_write_reg(&card->dacs[dac_idx], reg, (uint8_t)(val & 0xFFU))) {
            card->dirty_seq++;
        }
        return true;
    }

    /* Intel 82786 Internal Registers (+0x000200..+0x00027F: BIU + GP + DP) */
    if (off >= UNIVISION_REG_82786_BASE &&
        off < (UNIVISION_REG_82786_BASE + U82786_REG_SPACE_SIZE)) {
        uint32_t reg_off = off - UNIVISION_REG_82786_BASE;
        if (!buf_write_be(card->regs_82786, U82786_REG_SPACE_SIZE, reg_off, size, val)) {
            return false;
        }

        /* Writing GSTAT or PC forces Poll State (software abort, Manual 2.3.2) */
        if ((reg_off <= (U82786_REG_GP_STATUS + 1U) && (reg_off + size) > U82786_REG_GP_STATUS) ||
            (reg_off <= (U82786_REG_GP_PC_H + 1U) && (reg_off + size) > U82786_REG_GP_PC_L)) {
            card->gp.pc = u82786_make_addr22(u82786_reg_get16(card, U82786_REG_GP_PC_L),
                                             u82786_reg_get16(card, U82786_REG_GP_PC_H));
            card->gp.status |= U82786_GSTAT_GPOLL;
            u82786_reg_set16(card, U82786_REG_GP_STATUS, card->gp.status);
            u82786_reg_set16(card, U82786_REG_GP_OPCODE,
                             (uint16_t)(u82786_reg_get16(card, U82786_REG_GP_OPCODE) | 1U));
        }

        /* GP Opcode Register (+0x220) write with GECL == 0 kicks GP execution */
        if (reg_off <= (U82786_REG_GP_OPCODE + 1U) && (reg_off + size) > U82786_REG_GP_OPCODE) {
            gp_execute_kick(card);
        }

        /* DP Opcode Register (+0x240) write with ECL == 0 executes DP command */
        if (reg_off <= (U82786_REG_DP_OPCODE + 1U) && (reg_off + size) > U82786_REG_DP_OPCODE) {
            dp_execute_command(card);
        }

        return true;
    }

    /* Unassigned gaps inside the 16 MiB window ignore writes cleanly */
    return true;
}

static void univision_tick(void *ctx, uint64_t delta_us) {
    UnivisionCard *card = (UnivisionCard *)ctx;
    if (card == NULL || delta_us == 0U) {
        return;
    }
    card->vblank_accum_us += delta_us;
    if (card->vblank_accum_us >= UNIVISION_VBLANK_PERIOD_US) {
        card->vblank_accum_us %= UNIVISION_VBLANK_PERIOD_US;
        card->status |= UNIVISION_STATUS_VBLANK;
        if ((card->status & UNIVISION_STATUS_INT_ENB) != 0U) {
            card->status |= UNIVISION_STATUS_INT;
        }
    }
}

static void univision_reset(void *ctx) {
    UnivisionCard *card = (UnivisionCard *)ctx;
    if (card == NULL) {
        return;
    }
    uint8_t def_vec = (uint8_t)((card->base_addr >> 24) & 0xFFU);
    if (def_vec == 0U || def_vec == (uint8_t)VME_RESERVED_SLAVE_VECTOR) {
        def_vec = UNIVISION_DEFAULT_IRQ_VECTOR;
    }
    card->irq_vector      = def_vec;
    card->status          = 0U;
    card->control         = (card->default_bpp == 8U)
                                ? (UNIVISION_CTRL_XMODE | (4U << UNIVISION_CTRL_BUFSEL_SHIFT))
                                : 0U;
    card->plane_mask      = UINT32_C(0xFFFFFFFF);
    card->vblank_accum_us = 0U;
    for (uint32_t i = 0U; i < 3U; i++) {
        bt458_reset(&card->dacs[i]);
    }
    univision_reset_82786(card);
    if (card->ovl0 != NULL) {
        memset(card->ovl0, 0, UNIVISION_OVERLAY_SIZE);
    }
    if (card->ovl1 != NULL) {
        memset(card->ovl1, 0, UNIVISION_OVERLAY_SIZE);
    }
    if (card->dlist != NULL) {
        memset(card->dlist, 0, UNIVISION_DLIST_SIZE);
    }
    if (card->fb != NULL) {
        memset(card->fb, 0, UNIVISION_FB_SIZE);
    }
    card->dirty_seq++;
    univision_refresh_irq(card);
}

static void univision_destroy(void *ctx) {
    UnivisionCard *card = (UnivisionCard *)ctx;
    if (card == NULL) {
        return;
    }
    free(card->ovl0);
    free(card->ovl1);
    free(card->dlist);
    free(card->fb);
    free(card);
}

static uint8_t univision_pending_irq_mask(const void *ctx) {
    const UnivisionCard *card = (const UnivisionCard *)ctx;
    if (card == NULL) {
        return 0U;
    }
    if ((card->status & (UNIVISION_STATUS_INT | UNIVISION_STATUS_INT_ENB)) ==
        (UNIVISION_STATUS_INT | UNIVISION_STATUS_INT_ENB)) {
        return (uint8_t)(1U << (card->irq_level - 1U));
    }
    return 0U;
}

static bool univision_ack_irq(void *ctx, uint8_t level, uint8_t *out_vector) {
    UnivisionCard *card = (UnivisionCard *)ctx;
    if (card == NULL || level != card->irq_level) {
        return false;
    }
    if ((card->status & (UNIVISION_STATUS_INT | UNIVISION_STATUS_INT_ENB)) !=
        (UNIVISION_STATUS_INT | UNIVISION_STATUS_INT_ENB)) {
        return false;
    }
    card->status &= ~UNIVISION_STATUS_INT;
    if (out_vector != NULL) {
        *out_vector = card->irq_vector;
    }
    return true;
}

/* ========================================================================== *
 * Display Scanout Compositor (8bpp / 24-32bpp / Overlays / Pan / Zoom / Wrap)*
 * ========================================================================== */

static bool univision_get_display_info(const void *ctx, uint32_t head_idx, VmeDisplayInfo *out) {
    const UnivisionCard *card = (const UnivisionCard *)ctx;
    if (card == NULL || out == NULL || head_idx != 0U) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->active    = (card->status & UNIVISION_STATUS_VIDEO_ENB) != 0U;
    out->width     = card->width;
    out->height    = card->height;
    out->bpp       = ((card->control & UNIVISION_CTRL_XMODE) != 0U) ? 8U : 32U;
    out->dirty_seq = card->dirty_seq;
    static const char k_label[] = "Univision UDC-3400";
    memcpy(out->label, k_label, sizeof(k_label));
    return true;
}

static uint32_t univision_xmode_lane(const UnivisionCard *card) {
    uint32_t bufsel = (card->control & UNIVISION_CTRL_BUFSEL_MASK) >> UNIVISION_CTRL_BUFSEL_SHIFT;
    for (uint32_t k = 4U; k > 0U; k--) {
        uint32_t lane = k - 1U;
        if ((bufsel & (1U << lane)) != 0U) {
            return lane;
        }
    }
    return 2U; /* Default Green byte (<15:8>) for 8-bit-on-24 */
}

static bool univision_render_rgba(const void *ctx, uint32_t head_idx,
                                  uint32_t *rgba_out, uint32_t max_pixels) {
    const UnivisionCard *card = (const UnivisionCard *)ctx;
    if (card == NULL || rgba_out == NULL || head_idx != 0U) {
        return false;
    }
    uint32_t w = card->width;
    uint32_t h = card->height;
    if (w == 0U || h == 0U || w > UNIVISION_FB_STRIDE_PIXELS || h > UNIVISION_FB_MAX_HEIGHT) {
        return false;
    }
    uint64_t total = (uint64_t)w * (uint64_t)h;
    if (total > (uint64_t)max_pixels) {
        return false;
    }

    const Bt458Dac *r_dac = &card->dacs[0];
    const Bt458Dac *g_dac = &card->dacs[1];
    const Bt458Dac *b_dac = &card->dacs[2];
    const uint8_t  *fb    = card->fb;
    const uint8_t  *ovl0  = card->ovl0;
    const uint8_t  *ovl1  = card->ovl1;

    const UnivisionScanParams sp = univision_get_scan_params(card);
    const bool identity_scan = (sp.x_pan == 0U && sp.y_pan == 0U &&
                                sp.x_zoom == 1U && sp.y_zoom == 1U && sp.y_wrap);
    const bool xmode = (card->control & UNIVISION_CTRL_XMODE) != 0U;

    if (xmode) {
        /* 8-bit indexed mode: Green Bt458 owns full 256xRGB palette + 4xRGB overlays */
        const uint8_t  g_ov_mask  = (uint8_t)(g_dac->cmd & UNIVISION_BT458_CMD_OVL_MASK);
        const bool     g_ram_en   = (g_dac->cmd & UNIVISION_BT458_CMD_RAM_ENABLE) != 0U;
        const uint8_t  g_rmask    = g_dac->rmask;
        const uint32_t opaque_px  = UINT32_C(0xFF000000) |
                                    ((uint32_t)g_dac->ovl[0][0] << 16) |
                                    ((uint32_t)g_dac->ovl[0][1] << 8)  |
                                    (uint32_t)g_dac->ovl[0][2];
        const bool     is_32b_hw  = (card->default_bpp != 8U);
        const uint32_t lane32     = is_32b_hw ? univision_xmode_lane(card) : 0U;

        if (identity_scan && !is_32b_hw) {
            /* Fast path: default 8-bit board, pan=0, zoom=1 */
            for (uint32_t y = 0U; y < h; y++) {
                const uint8_t *fb_row  = fb + (size_t)y * UNIVISION_FB_STRIDE_PIXELS;
                const uint8_t *ov0_row = ovl0 + (size_t)y * UNIVISION_OVL_STRIDE_BYTES;
                const uint8_t *ov1_row = ovl1 + (size_t)y * UNIVISION_OVL_STRIDE_BYTES;
                uint32_t      *dst_row = rgba_out + (size_t)y * (size_t)w;

                for (uint32_t x = 0U; x < w; x++) {
                    uint32_t bshift = 7U - (x & 7U);
                    uint32_t bidx   = x >> 3;
                    uint8_t  ov0    = (uint8_t)((ov0_row[bidx] >> bshift) & 1U);
                    uint8_t  ov1    = (uint8_t)((ov1_row[bidx] >> bshift) & 1U);
                    uint8_t  ov     = (uint8_t)(((ov1 << 1) | ov0) & g_ov_mask);

                    if (ov != 0U) {
                        dst_row[x] = UINT32_C(0xFF000000) |
                                     ((uint32_t)g_dac->ovl[ov][0] << 16) |
                                     ((uint32_t)g_dac->ovl[ov][1] << 8)  |
                                     (uint32_t)g_dac->ovl[ov][2];
                    } else if (!g_ram_en) {
                        dst_row[x] = opaque_px;
                    } else {
                        uint8_t pix = (uint8_t)(fb_row[x] & g_rmask);
                        dst_row[x] = UINT32_C(0xFF000000) |
                                     ((uint32_t)g_dac->pal[pix][0] << 16) |
                                     ((uint32_t)g_dac->pal[pix][1] << 8)  |
                                     (uint32_t)g_dac->pal[pix][2];
                    }
                }
            }
            return true;
        }

        /* General 8-bit / 8-bit-on-24 path with pan, zoom, and y-wrap */
        for (uint32_t y = 0U; y < h; y++) {
            uint32_t *dst_row = rgba_out + (size_t)y * (size_t)w;
            uint32_t  sy_raw  = sp.y_pan + (y / sp.y_zoom);
            if (!sp.y_wrap && sy_raw >= UNIVISION_FB_MAX_HEIGHT) {
                for (uint32_t x = 0U; x < w; x++) {
                    dst_row[x] = UINT32_C(0xFF000000);
                }
                continue;
            }
            uint32_t sy = sy_raw % UNIVISION_FB_MAX_HEIGHT;
            const uint8_t *fb_row  = is_32b_hw
                                         ? (fb + (size_t)sy * (size_t)UNIVISION_FB_STRIDE_PIXELS * 4U)
                                         : (fb + (size_t)sy * UNIVISION_FB_STRIDE_PIXELS);
            const uint8_t *ov0_row = ovl0 + (size_t)sy * UNIVISION_OVL_STRIDE_BYTES;
            const uint8_t *ov1_row = ovl1 + (size_t)sy * UNIVISION_OVL_STRIDE_BYTES;

            for (uint32_t x = 0U; x < w; x++) {
                uint32_t sx     = (sp.x_pan + (x / sp.x_zoom)) % UNIVISION_FB_STRIDE_PIXELS;
                uint32_t bshift = 7U - (sx & 7U);
                uint32_t bidx   = sx >> 3;
                uint8_t  ov0    = (uint8_t)((ov0_row[bidx] >> bshift) & 1U);
                uint8_t  ov1    = (uint8_t)((ov1_row[bidx] >> bshift) & 1U);
                uint8_t  ov     = (uint8_t)(((ov1 << 1) | ov0) & g_ov_mask);

                if (ov != 0U) {
                    dst_row[x] = UINT32_C(0xFF000000) |
                                 ((uint32_t)g_dac->ovl[ov][0] << 16) |
                                 ((uint32_t)g_dac->ovl[ov][1] << 8)  |
                                 (uint32_t)g_dac->ovl[ov][2];
                } else if (!g_ram_en) {
                    dst_row[x] = opaque_px;
                } else {
                    uint8_t raw_pix = is_32b_hw ? fb_row[(size_t)sx * 4U + lane32] : fb_row[sx];
                    uint8_t pix     = (uint8_t)(raw_pix & g_rmask);
                    dst_row[x] = UINT32_C(0xFF000000) |
                                 ((uint32_t)g_dac->pal[pix][0] << 16) |
                                 ((uint32_t)g_dac->pal[pix][1] << 8)  |
                                 (uint32_t)g_dac->pal[pix][2];
                }
            }
        }
    } else {
        /* 24/32-bit truecolor mode: pixel word <7:0>=R, <15:8>=G, <23:16>=B (BE: [3]=R,[2]=G,[1]=B) */
        const uint8_t r_ov_mask = (uint8_t)(r_dac->cmd & UNIVISION_BT458_CMD_OVL_MASK);
        const uint8_t g_ov_mask = (uint8_t)(g_dac->cmd & UNIVISION_BT458_CMD_OVL_MASK);
        const uint8_t b_ov_mask = (uint8_t)(b_dac->cmd & UNIVISION_BT458_CMD_OVL_MASK);
        const bool    r_ram_en  = (r_dac->cmd & UNIVISION_BT458_CMD_RAM_ENABLE) != 0U;
        const bool    g_ram_en  = (g_dac->cmd & UNIVISION_BT458_CMD_RAM_ENABLE) != 0U;
        const bool    b_ram_en  = (b_dac->cmd & UNIVISION_BT458_CMD_RAM_ENABLE) != 0U;
        const uint8_t r_rmask   = r_dac->rmask;
        const uint8_t g_rmask   = g_dac->rmask;
        const uint8_t b_rmask   = b_dac->rmask;

        if (identity_scan) {
            /* Fast path: default truecolor, pan=0, zoom=1 */
            for (uint32_t y = 0U; y < h; y++) {
                const uint8_t *fb_row  = fb + (size_t)y * (size_t)UNIVISION_FB_STRIDE_PIXELS * 4U;
                const uint8_t *ov0_row = ovl0 + (size_t)y * UNIVISION_OVL_STRIDE_BYTES;
                const uint8_t *ov1_row = ovl1 + (size_t)y * UNIVISION_OVL_STRIDE_BYTES;
                uint32_t      *dst_row = rgba_out + (size_t)y * (size_t)w;

                for (uint32_t x = 0U; x < w; x++) {
                    uint32_t bshift = 7U - (x & 7U);
                    uint32_t bidx   = x >> 3;
                    uint8_t  ov0    = (uint8_t)((ov0_row[bidx] >> bshift) & 1U);
                    uint8_t  ov1    = (uint8_t)((ov1_row[bidx] >> bshift) & 1U);
                    uint8_t  raw_ov = (uint8_t)((ov1 << 1) | ov0);

                    const uint8_t *px = fb_row + (size_t)x * 4U;
                    uint8_t ov_r = (uint8_t)(raw_ov & r_ov_mask);
                    uint8_t ov_g = (uint8_t)(raw_ov & g_ov_mask);
                    uint8_t ov_b = (uint8_t)(raw_ov & b_ov_mask);

                    uint8_t rr = (ov_r != 0U) ? r_dac->ovl[ov_r][0]
                                              : (r_ram_en ? r_dac->pal[px[3] & r_rmask][0]
                                                          : r_dac->ovl[0][0]);
                    uint8_t gg = (ov_g != 0U) ? g_dac->ovl[ov_g][1]
                                              : (g_ram_en ? g_dac->pal[px[2] & g_rmask][1]
                                                          : g_dac->ovl[0][1]);
                    uint8_t bb = (ov_b != 0U) ? b_dac->ovl[ov_b][2]
                                              : (b_ram_en ? b_dac->pal[px[1] & b_rmask][2]
                                                          : b_dac->ovl[0][2]);

                    dst_row[x] = UINT32_C(0xFF000000) |
                                 ((uint32_t)rr << 16) |
                                 ((uint32_t)gg << 8)  |
                                 (uint32_t)bb;
                }
            }
            return true;
        }

        /* General truecolor path with pan, zoom, and y-wrap */
        for (uint32_t y = 0U; y < h; y++) {
            uint32_t *dst_row = rgba_out + (size_t)y * (size_t)w;
            uint32_t  sy_raw  = sp.y_pan + (y / sp.y_zoom);
            if (!sp.y_wrap && sy_raw >= UNIVISION_FB_MAX_HEIGHT) {
                for (uint32_t x = 0U; x < w; x++) {
                    dst_row[x] = UINT32_C(0xFF000000);
                }
                continue;
            }
            uint32_t sy = sy_raw % UNIVISION_FB_MAX_HEIGHT;
            const uint8_t *fb_row  = fb + (size_t)sy * (size_t)UNIVISION_FB_STRIDE_PIXELS * 4U;
            const uint8_t *ov0_row = ovl0 + (size_t)sy * UNIVISION_OVL_STRIDE_BYTES;
            const uint8_t *ov1_row = ovl1 + (size_t)sy * UNIVISION_OVL_STRIDE_BYTES;

            for (uint32_t x = 0U; x < w; x++) {
                uint32_t sx     = (sp.x_pan + (x / sp.x_zoom)) % UNIVISION_FB_STRIDE_PIXELS;
                uint32_t bshift = 7U - (sx & 7U);
                uint32_t bidx   = sx >> 3;
                uint8_t  ov0    = (uint8_t)((ov0_row[bidx] >> bshift) & 1U);
                uint8_t  ov1    = (uint8_t)((ov1_row[bidx] >> bshift) & 1U);
                uint8_t  raw_ov = (uint8_t)((ov1 << 1) | ov0);

                const uint8_t *px = fb_row + (size_t)sx * 4U;
                uint8_t ov_r = (uint8_t)(raw_ov & r_ov_mask);
                uint8_t ov_g = (uint8_t)(raw_ov & g_ov_mask);
                uint8_t ov_b = (uint8_t)(raw_ov & b_ov_mask);

                uint8_t rr = (ov_r != 0U) ? r_dac->ovl[ov_r][0]
                                          : (r_ram_en ? r_dac->pal[px[3] & r_rmask][0]
                                                      : r_dac->ovl[0][0]);
                uint8_t gg = (ov_g != 0U) ? g_dac->ovl[ov_g][1]
                                          : (g_ram_en ? g_dac->pal[px[2] & g_rmask][1]
                                                      : g_dac->ovl[0][1]);
                uint8_t bb = (ov_b != 0U) ? b_dac->ovl[ov_b][2]
                                          : (b_ram_en ? b_dac->pal[px[1] & b_rmask][2]
                                                      : b_dac->ovl[0][2]);

                dst_row[x] = UINT32_C(0xFF000000) |
                             ((uint32_t)rr << 16) |
                             ((uint32_t)gg << 8)  |
                             (uint32_t)bb;
            }
        }
    }
    return true;
}

static const VmeDeviceOps k_univision_ops = {
    .kind             = VME_CARD_UNIVISION,
    .name             = "Univision UDC-3400",
    .read             = univision_read,
    .write            = univision_write,
    .tick             = univision_tick,
    .reset            = univision_reset,
    .destroy          = univision_destroy,
    .pending_irq_mask = univision_pending_irq_mask,
    .ack_irq          = univision_ack_irq,
    .get_display_info = univision_get_display_info,
    .render_rgba      = univision_render_rgba
};

const VmeDeviceOps *vme_univision_get_ops(void) {
    return &k_univision_ops;
}

IvoryStatus vme_univision_attach(MerlinBoard *board, uint32_t vme_base,
                                 uint32_t width, uint32_t height,
                                 uint8_t default_bpp, uint32_t *out_slot) {
    if (board == NULL || board->vme == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }

    uint32_t base = (vme_base != 0U) ? vme_base : VME_UNIVISION_DEFAULT_BASE;
    uint32_t w    = (width != 0U) ? width : UNIVISION_DEFAULT_WIDTH;
    uint32_t h    = (height != 0U) ? height : UNIVISION_DEFAULT_HEIGHT;
    if (w > UNIVISION_FB_STRIDE_PIXELS) {
        w = UNIVISION_FB_STRIDE_PIXELS;
    }
    if (h > UNIVISION_FB_MAX_HEIGHT) {
        h = UNIVISION_FB_MAX_HEIGHT;
    }

    UnivisionCard *card = (UnivisionCard *)calloc(1U, sizeof(UnivisionCard));
    if (card == NULL) {
        return IVORY_ERR_OOM;
    }
    card->ovl0  = (uint8_t *)calloc(1U, UNIVISION_OVERLAY_SIZE);
    card->ovl1  = (uint8_t *)calloc(1U, UNIVISION_OVERLAY_SIZE);
    card->dlist = (uint8_t *)calloc(1U, UNIVISION_DLIST_SIZE);
    card->fb    = (uint8_t *)calloc(1U, UNIVISION_FB_SIZE);
    if (card->ovl0 == NULL || card->ovl1 == NULL || card->dlist == NULL || card->fb == NULL) {
        univision_destroy(card);
        return IVORY_ERR_OOM;
    }

    card->board       = board;
    card->base_addr   = base;
    card->width       = w;
    card->height      = h;
    card->default_bpp = (default_bpp == 8U) ? 8U : 32U;
    card->irq_level   = UNIVISION_DEFAULT_IRQ_LEVEL;
    univision_reset(card);

    IvoryStatus st = vme_bus_register(board->vme, base, VME_UNIVISION_WINDOW_SIZE,
                                      VME_ASPACE_A32, 0U, card, &k_univision_ops, out_slot);
    if (st != IVORY_OK) {
        univision_destroy(card);
        return st;
    }
    return IVORY_OK;
}

uint32_t vme_univision_set_sync_size(MerlinBoard *board, uint32_t width, uint32_t height) {
    if (board == NULL || board->vme == NULL || width == 0U || height == 0U) {
        return 0U;
    }
    UnivisionCard *card = (UnivisionCard *)vme_bus_find_card_ctx_internal(
        board->vme, VME_CARD_UNIVISION);
    if (card == NULL) {
        return 0U;
    }
    if (width > UNIVISION_FB_STRIDE_PIXELS) {
        width = UNIVISION_FB_STRIDE_PIXELS;
    }
    if (height > UNIVISION_FB_MAX_HEIGHT) {
        height = UNIVISION_FB_MAX_HEIGHT;
    }
    card->width  = width;
    card->height = height;
    card->dirty_seq++;
    return 1U;
}
