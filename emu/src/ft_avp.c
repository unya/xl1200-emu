/*
 * SPDX-License-Identifier: MIT
 *
 * ft_avp.c — Symbolics FrameThrower Analog/Digital Video Processor (AVP) Boards
 *            & Photon DVC Framegrabber Engine (EXT2 + Strip-Mode VRAM DMA)
 *
 * Implements all three optional FrameThrower AVP VME slot boards probed by
 * Genera 8.3 (genera-original/sys.sct/color/framethrower/{probe,avp-hardware,
 * avp-operations,diagnostics/avp-access}.ibin):
 *   - Slot 4: NTSC/PAL-AVP   (PN 0x00029B83, Am2910 sync sequencer, 4x256 LUTs)
 *   - Slot 5: 601-AVP        (PN 0x00029B9F, CCIR-601 4:2:2, 32KW 601/RGB LUTs)
 *   - Slot 6: UNIVERSAL-AVP  (PN 0x00029BA5, HDTV/RGB Am2910 4-bank, 256W LUT)
 *
 * Pure ISO C11: ZERO OS/POSIX/Win32/SDL headers; ZERO writable .data/.bss.
 */

#include "ft_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define FT_AVP_NTSC_SEQ_WORDS    16384U /* 16 KW flat sync RAM (bank0@0x0000, bank1@0x1000, 8KW walk) */
#define FT_AVP_UNIV_SEQ_WORDS    32768U /* 32 KW flat sync RAM (4 banks@0x0000..0x3000 + 8KW walk) */
#define FT_AVP_601_LUT_WORDS     65536U /* 64 KW for 601-LUT (<23:0>) */
#define FT_AVP_RGB_LUT_WORDS     32768U /* 32 KW for RGB-LUT (<23:0>) */
#define FT_AVP_601_HI_PAGES      8U     /* 8 pages x 256B for <31:24> banked LUTs */
#define FT_AVP_601_CONST_WORDS   32U
#define FT_AVP_LUT_ENTRIES       256U

/* Shared AVP MAIN-CONTROL bits */
#define FT_AVP_MC_SYS_SIZE_MASK  UINT32_C(0x000000E0)
#define FT_AVP_MC_GLOBAL_ENA     (UINT32_C(1) << 12)
#define FT_AVP_MC_DVC_OUT        (UINT32_C(1) << 14)
#define FT_AVP_MC_DVC_IN         (UINT32_C(1) << 16)

/* Shared AVP-CONTROL bits */
#define FT_AVP_CTRL_RUN_SYNC     (UINT32_C(1) << 0)
#define FT_AVP_CTRL_DVC_LOOP     (UINT32_C(1) << 2)
#define FT_AVP_CTRL_GRAB_TRIG    (UINT32_C(1) << 7)
#define FT_AVP_CTRL_RGB_LUM      (UINT32_C(1) << 8)
#define FT_AVP_CTRL_DVC_OUT_ENA  (UINT32_C(1) << 10)
#define FT_AVP_CTRL_601_SYNC_OK  (UINT32_C(1) << 27)
#define FT_AVP_CTRL_NEW_FRAME    (UINT32_C(1) << 28)
#define FT_AVP_CTRL_FIELD_ID     (UINT32_C(1) << 29)
#define FT_AVP_CTRL_EXT_SYNC_OK  (UINT32_C(1) << 31)

/* NTSC/PAL-AVP VIDEO-PROCESSOR-COMMAND bits */
#define FT_AVP_VPCMD_CHROMA_KILL (UINT32_C(1) << 0) /* Force monochrome luma-only decode */
#define FT_AVP_VPCMD_SYNC_LOSS   (UINT32_C(1) << 1) /* Diagnostic sync-loss override */

/* 601-AVP VIDEO-CONTROL bits */
#define FT_AVP_601_VCTRL_SYNC_LOSS (UINT32_C(1) << 23) /* Diagnostic sync-loss override */

/* AMD Am2910A Microprogram Sequencer State (NTSC/PAL-AVP & UNIVERSAL-AVP) */
#define FT_AM2910_STACK_DEPTH    9U

typedef struct FtAm2910State {
    uint16_t pc;
    uint16_t reg_r;
    uint16_t stack[FT_AM2910_STACK_DEPTH];
    uint8_t  sp;
    uint16_t last_ctrl;
    uint32_t steps;
} FtAm2910State;

typedef struct FtAvpNtscState {
    uint32_t      main_control;
    uint32_t      avp_control;
    uint32_t      video_backtiming;
    uint32_t      vp_address;
    uint32_t      vp_command;
    bool          new_frame_latched;
    uint8_t       lut[4][FT_AVP_LUT_ENTRIES]; /* 0=R, 1=G, 2=B, 3=A */
    uint32_t      seq_ram[FT_AVP_NTSC_SEQ_WORDS];
    FtAm2910State seq;
} FtAvpNtscState;

typedef struct FtAvp601State {
    uint32_t main_control;
    uint32_t avp_control;
    uint32_t rgb_static_page;
    uint32_t s601_static_page;
    uint32_t lut_page_pointer;
    uint32_t static_k;
    uint32_t video_control;
    uint32_t pseudo_returned_k;
    bool     new_frame_latched;
    bool     lut_rgb_dirty;
    bool     lut_601_dirty;
    bool     rgb_to_601_dirty;
    uint32_t rgb_to_601_const[FT_AVP_601_CONST_WORDS];
    uint32_t s601_to_rgb_const[FT_AVP_601_CONST_WORDS];
    uint8_t  lut_601_hi[FT_AVP_601_HI_PAGES][FT_AVP_LUT_ENTRIES]; /* <31:24> paged by LUT-PAGE-POINTER<18:16> */
    uint8_t  lut_rgb_hi[FT_AVP_601_HI_PAGES][FT_AVP_LUT_ENTRIES]; /* <31:24> paged by RGB-STATIC-PAGE<30:28> */
    uint32_t *lut_601; /* 64 KW heap-allocated (<23:0>) */
    uint32_t *lut_rgb; /* 32 KW heap-allocated (<23:0>) */
} FtAvp601State;

typedef struct FtAvpUnivState {
    uint32_t      main_control;
    uint32_t      avp_control;
    uint32_t      video_backtiming;
    uint32_t      vp_control;
    bool          new_frame_latched;
    uint32_t      lut[FT_AVP_LUT_ENTRIES]; /* <7:0>R, <15:8>G, <23:16>B, <31:24>A */
    uint32_t      seq_ram[FT_AVP_UNIV_SEQ_WORDS];
    FtAm2910State seq;
} FtAvpUnivState;

typedef struct FtAvpUnit {
    uint8_t         avp_mask;
    uint8_t         video_pattern;
    uint32_t        field_id;       /* 0=even, 1=odd */
    uint32_t        scanline_y;     /* Current video input line within field */
    uint32_t        frame_seq;      /* Monotonic video frame counter */
    uint32_t        sof_hold_lines; /* Lines to keep SOF/TRIGGER high at start of field */
    bool            fg_was_enabled; /* Rising-edge tracker to sync scanline_y=0 on grab start */

    FtAvpNtscState *ntsc;
    FtAvp601State  *avp601;
    FtAvpUnivState *univ;

    /* Optional host-supplied RGBA video frame (.ppm / .y4m) */
    uint32_t       *host_rgba;
    uint32_t        host_w;
    uint32_t        host_h;
    uint32_t        host_cap_px;
    uint32_t        host_frame_seq;
} FtAvpUnit;

/* ========================================================================== *
 * 1. Lifecycle & Reset                                                       *
 * ========================================================================== */

static void ft_avp_init_ntsc(FtAvpNtscState *s) {
    memset(s, 0, sizeof(*s));
    s->main_control = UINT32_C(0x000000E0); /* 128 MW default system size */
    s->avp_control  = FT_AVP_CTRL_GRAB_TRIG;
    for (uint32_t c = 0U; c < 4U; c++) {
        for (uint32_t i = 0U; i < FT_AVP_LUT_ENTRIES; i++) {
            s->lut[c][i] = (uint8_t)i;
        }
    }
}

static void ft_avp_init_601(FtAvp601State *s) {
    uint32_t *l601 = s->lut_601;
    uint32_t *lrgb = s->lut_rgb;
    memset(s, 0, sizeof(*s));
    s->lut_601      = l601;
    s->lut_rgb      = lrgb;
    s->main_control = UINT32_C(0x000000E0);
    s->avp_control  = FT_AVP_CTRL_GRAB_TRIG;
    if (s->lut_601 != NULL) {
        memset(s->lut_601, 0, FT_AVP_601_LUT_WORDS * sizeof(uint32_t));
    }
    if (s->lut_rgb != NULL) {
        memset(s->lut_rgb, 0, FT_AVP_RGB_LUT_WORDS * sizeof(uint32_t));
    }
}

static void ft_avp_init_univ(FtAvpUnivState *s) {
    memset(s, 0, sizeof(*s));
    s->main_control = UINT32_C(0x000000E0);
    s->avp_control  = FT_AVP_CTRL_GRAB_TRIG;
    for (uint32_t i = 0U; i < FT_AVP_LUT_ENTRIES; i++) {
        s->lut[i] = i | (i << 8) | (i << 16) | (i << 24);
    }
}

FtAvpUnit *ft_avp_create(uint8_t avp_mask, uint8_t video_pattern) {
    if (avp_mask == FT_AVP_MASK_NONE) {
        return NULL;
    }
    FtAvpUnit *avp = (FtAvpUnit *)calloc(1U, sizeof(FtAvpUnit));
    if (avp == NULL) {
        return NULL;
    }
    avp->avp_mask      = avp_mask & FT_AVP_MASK_ALL;
    avp->video_pattern = video_pattern;

    if ((avp->avp_mask & FT_AVP_MASK_NTSC) != 0U) {
        avp->ntsc = (FtAvpNtscState *)calloc(1U, sizeof(FtAvpNtscState));
        if (avp->ntsc == NULL) {
            ft_avp_destroy(avp);
            return NULL;
        }
        ft_avp_init_ntsc(avp->ntsc);
    }
    if ((avp->avp_mask & FT_AVP_MASK_601) != 0U) {
        avp->avp601 = (FtAvp601State *)calloc(1U, sizeof(FtAvp601State));
        if (avp->avp601 == NULL) {
            ft_avp_destroy(avp);
            return NULL;
        }
        avp->avp601->lut_601 = (uint32_t *)calloc(FT_AVP_601_LUT_WORDS, sizeof(uint32_t));
        avp->avp601->lut_rgb = (uint32_t *)calloc(FT_AVP_RGB_LUT_WORDS, sizeof(uint32_t));
        if (avp->avp601->lut_601 == NULL || avp->avp601->lut_rgb == NULL) {
            ft_avp_destroy(avp);
            return NULL;
        }
        ft_avp_init_601(avp->avp601);
    }
    if ((avp->avp_mask & FT_AVP_MASK_UNIVERSAL) != 0U) {
        avp->univ = (FtAvpUnivState *)calloc(1U, sizeof(FtAvpUnivState));
        if (avp->univ == NULL) {
            ft_avp_destroy(avp);
            return NULL;
        }
        ft_avp_init_univ(avp->univ);
    }
    return avp;
}

void ft_avp_destroy(FtAvpUnit *avp) {
    if (avp == NULL) {
        return;
    }
    if (avp->ntsc != NULL) {
        free(avp->ntsc);
    }
    if (avp->avp601 != NULL) {
        free(avp->avp601->lut_601);
        free(avp->avp601->lut_rgb);
        free(avp->avp601);
    }
    if (avp->univ != NULL) {
        free(avp->univ);
    }
    free(avp->host_rgba);
    free(avp);
}

void ft_avp_reset(FtAvpUnit *avp) {
    if (avp == NULL) {
        return;
    }
    avp->field_id       = 0U;
    avp->scanline_y     = 0U;
    avp->sof_hold_lines = 2U;
    if (avp->ntsc != NULL) {
        ft_avp_init_ntsc(avp->ntsc);
    }
    if (avp->avp601 != NULL) {
        ft_avp_init_601(avp->avp601);
    }
    if (avp->univ != NULL) {
        ft_avp_init_univ(avp->univ);
    }
}

bool ft_avp_slot_present(const FrameThrowerCard *card, uint32_t slot) {
    if (card == NULL || card->avp == NULL) {
        return false;
    }
    switch (slot) {
    case FT_AVP_SLOT_NTSC:      return (card->avp->ntsc != NULL);
    case FT_AVP_SLOT_601:       return (card->avp->avp601 != NULL);
    case FT_AVP_SLOT_UNIVERSAL: return (card->avp->univ != NULL);
    default:                    return false;
    }
}

/* ========================================================================== *
 * 2. Authentic 32-Byte Board ID PROMs (Matching probe.ibin)                  *
 * ========================================================================== */

static uint32_t ft_avp_id_prom_byte(uint32_t slot, uint32_t idx) {
    uint32_t pn   = 0U;
    uint32_t sn   = 0U;
    uint32_t type = 0U;
    switch (slot) {
    case FT_AVP_SLOT_NTSC:
        pn   = FT_PN_NTSC_PAL_AVP;
        sn   = 2001U;
        type = 0x21U;
        break;
    case FT_AVP_SLOT_601:
        pn   = FT_PN_601_AVP;
        sn   = 2002U;
        type = 0x31U;
        break;
    case FT_AVP_SLOT_UNIVERSAL:
        pn   = FT_PN_UNIVERSAL_AVP;
        sn   = 2003U;
        type = 0x41U;
        break;
    default:
        return 0U;
    }

    switch (idx) {
    case 0U:  return 0xAAU;                  /* Checkword 0 */
    case 1U:  return 0x55U;                  /* Checkword 1 */
    case 2U:  return type;                   /* Board type / subtype */
    case 3U:  return (pn >> 0) & 0xFFU;      /* PN byte 0 */
    case 4U:  return (pn >> 8) & 0xFFU;      /* PN byte 1 */
    case 5U:  return (pn >> 16) & 0xFFU;     /* PN byte 2 */
    case 6U:  return (pn >> 24) & 0xFFU;     /* PN byte 3 */
    case 7U:  return (sn >> 0) & 0xFFU;      /* SN byte 0 */
    case 8U:  return (sn >> 8) & 0xFFU;      /* SN byte 1 */
    case 9U:  return (sn >> 16) & 0xFFU;     /* SN byte 2 */
    case 10U: return (sn >> 24) & 0xFFU;     /* SN byte 3 */
    case 11U: return 2U;                     /* Rev manufactured */
    case 12U: return 2U;                     /* Rev major */
    case 13U: return 0U;                     /* Rev minor ('A') */
    case 14U: return 0x0DU;                  /* Date lo (1992-01-01) */
    case 15U: return 0x0EU;                  /* Date hi */
    case 30U: return 0x00U;                  /* Checkword 30 */
    case 31U: return 0xFFU;                  /* Checkword 31 */
    default:  return 0U;
    }
}

/* ========================================================================== *
 * 3. Per-Board VME Local Device Read / Write (Slots 4, 5, 6)                 *
 * ========================================================================== */

static bool ft_avp_ntsc_read(FtAvpUnit *avp, uint32_t dev_w, uint32_t *out, bool is_peek) {
    FtAvpNtscState *s = avp->ntsc;
    if (dev_w < FT_AVP_NTSC_SEQ_WORDS) {
        *out = s->seq_ram[dev_w];
        return true;
    }
    if (dev_w >= FT_DEV_ID_PROM_BASE && dev_w < (FT_DEV_ID_PROM_BASE + 32U)) {
        *out = ft_avp_id_prom_byte(FT_AVP_SLOT_NTSC, dev_w - FT_DEV_ID_PROM_BASE);
        return true;
    }
    switch (dev_w) {
    case FT_DEV_MAIN_CONTROL: {
        uint32_t v = s->main_control & ~FT_AVP_MC_DVC_IN;
        if ((s->main_control & FT_AVP_MC_DVC_OUT) != 0U) {
            v |= FT_AVP_MC_DVC_IN;
        }
        *out = v;
        return true;
    }
    case 0x40320U: { /* AVP-CONTROL */
        uint32_t v = s->avp_control & UINT32_C(0x00000FFF);
        if (s->new_frame_latched) {
            v |= FT_AVP_CTRL_NEW_FRAME;
            if (!is_peek) {
                s->new_frame_latched = false;
            }
        }
        if ((avp->field_id & 1U) != 0U) {
            v |= FT_AVP_CTRL_FIELD_ID;
        }
        if ((s->vp_command & FT_AVP_VPCMD_SYNC_LOSS) == 0U) {
            v |= FT_AVP_CTRL_EXT_SYNC_OK;
        }
        *out = v;
        return true;
    }
    case 0x40340U: /* VIDEO-BACKTIMING */
        *out = s->video_backtiming & 0xFFFFU;
        return true;
    case 0x40360U: /* VIDEO-PROCESSOR-ADDRESS */
        *out = s->vp_address;
        return true;
    case 0x40361U: { /* VIDEO-PROCESSOR-DATA (4x8b LUT lanes) */
        uint32_t r = s->lut[0][(s->vp_address >> 0) & 0xFFU];
        uint32_t g = s->lut[1][(s->vp_address >> 8) & 0xFFU];
        uint32_t b = s->lut[2][(s->vp_address >> 16) & 0xFFU];
        uint32_t a = s->lut[3][(s->vp_address >> 24) & 0xFFU];
        *out = r | (g << 8) | (b << 16) | (a << 24);
        return true;
    }
    case 0x40362U: /* VIDEO-PROCESSOR-COMMAND */
        *out = s->vp_command;
        return true;
    default:
        return false;
    }
}

static bool ft_avp_ntsc_write(FtAvpUnit *avp, uint32_t dev_w, uint32_t val) {
    FtAvpNtscState *s = avp->ntsc;
    if (dev_w < FT_AVP_NTSC_SEQ_WORDS) {
        s->seq_ram[dev_w] = val;
        return true;
    }
    switch (dev_w) {
    case FT_DEV_MAIN_CONTROL:
        s->main_control = val & (FT_AVP_MC_SYS_SIZE_MASK | FT_AVP_MC_GLOBAL_ENA | FT_AVP_MC_DVC_OUT);
        return true;
    case 0x40320U: /* AVP-CONTROL */
        s->avp_control = val & UINT32_C(0x00000FFF);
        if ((s->avp_control & FT_AVP_CTRL_RUN_SYNC) == 0U) {
            s->seq.pc = 0U;
            s->seq.sp = 0U;
        }
        return true;
    case 0x40340U: /* VIDEO-BACKTIMING */
        s->video_backtiming = val & 0xFFFFU;
        return true;
    case 0x40360U: /* VIDEO-PROCESSOR-ADDRESS */
        s->vp_address = val;
        return true;
    case 0x40361U: /* VIDEO-PROCESSOR-DATA */
        s->lut[0][(s->vp_address >> 0) & 0xFFU]  = (uint8_t)((val >> 0) & 0xFFU);
        s->lut[1][(s->vp_address >> 8) & 0xFFU]  = (uint8_t)((val >> 8) & 0xFFU);
        s->lut[2][(s->vp_address >> 16) & 0xFFU] = (uint8_t)((val >> 16) & 0xFFU);
        s->lut[3][(s->vp_address >> 24) & 0xFFU] = (uint8_t)((val >> 24) & 0xFFU);
        return true;
    case 0x40362U: /* VIDEO-PROCESSOR-COMMAND */
        s->vp_command = val;
        return true;
    default:
        return false;
    }
}

static bool ft_avp_601_read(FtAvpUnit *avp, uint32_t dev_w, uint32_t *out, bool is_peek) {
    FtAvp601State *s = avp->avp601;
    if (dev_w >= 0x80000U && dev_w < (0x80000U + FT_AVP_601_LUT_WORDS)) {
        uint32_t idx  = dev_w - 0x80000U;
        uint32_t page = (s->lut_page_pointer >> 16) & 7U;
        *out = (s->lut_601[idx] & UINT32_C(0x00FFFFFF)) |
               ((uint32_t)s->lut_601_hi[page][idx & 0xFFU] << 24);
        return true;
    }
    if (dev_w >= 0xC0000U && dev_w < (0xC0000U + FT_AVP_RGB_LUT_WORDS)) {
        uint32_t idx  = dev_w - 0xC0000U;
        uint32_t page = (s->rgb_static_page >> 28) & 7U;
        *out = (s->lut_rgb[idx] & UINT32_C(0x00FFFFFF)) |
               ((uint32_t)s->lut_rgb_hi[page][idx & 0xFFU] << 24);
        return true;
    }
    if (dev_w >= 0x00100U && dev_w < (0x00100U + FT_AVP_601_CONST_WORDS)) {
        *out = s->rgb_to_601_const[dev_w - 0x00100U];
        return true;
    }
    if (dev_w >= 0x00120U && dev_w < (0x00120U + FT_AVP_601_CONST_WORDS)) {
        *out = s->s601_to_rgb_const[dev_w - 0x00120U];
        return true;
    }
    if (dev_w >= FT_DEV_ID_PROM_BASE && dev_w < (FT_DEV_ID_PROM_BASE + 32U)) {
        *out = ft_avp_id_prom_byte(FT_AVP_SLOT_601, dev_w - FT_DEV_ID_PROM_BASE);
        return true;
    }
    switch (dev_w) {
    case 0x00040U: *out = s->rgb_static_page; return true;
    case 0x00080U: *out = s->s601_static_page; return true;
    case 0x000C0U: *out = s->lut_page_pointer; return true;
    case FT_DEV_MAIN_CONTROL: {
        uint32_t v = s->main_control & ~FT_AVP_MC_DVC_IN;
        if ((s->main_control & FT_AVP_MC_DVC_OUT) != 0U) {
            v |= FT_AVP_MC_DVC_IN;
        }
        *out = v;
        return true;
    }
    case 0x40320U: { /* AVP-CONTROL */
        uint32_t v = s->avp_control & UINT32_C(0x00000FFF);
        if ((s->video_control & FT_AVP_601_VCTRL_SYNC_LOSS) == 0U) {
            v |= FT_AVP_CTRL_601_SYNC_OK | FT_AVP_CTRL_EXT_SYNC_OK;
        }
        if (s->new_frame_latched) {
            v |= FT_AVP_CTRL_NEW_FRAME;
            if (!is_peek) {
                s->new_frame_latched = false;
            }
        }
        if ((avp->field_id & 1U) != 0U) {
            v |= FT_AVP_CTRL_FIELD_ID;
        }
        *out = v;
        return true;
    }
    case 0x40340U: *out = s->static_k & 0xFFU; return true;
    case 0x40360U: *out = s->video_control & UINT32_C(0x00FFFFFF); return true;
    case 0x40380U:
        *out = ((s->avp_control & FT_AVP_CTRL_DVC_LOOP) != 0U)
                   ? (s->pseudo_returned_k & 0xFFU)
                   : (s->static_k & 0xFFU);
        return true; /* RETURNED-K */
    case 0x403A0U: *out = s->pseudo_returned_k; return true;
    default:
        return false;
    }
}

static bool ft_avp_601_write(FtAvpUnit *avp, uint32_t dev_w, uint32_t val) {
    FtAvp601State *s = avp->avp601;
    if (dev_w >= 0x80000U && dev_w < (0x80000U + FT_AVP_601_LUT_WORDS)) {
        uint32_t idx  = dev_w - 0x80000U;
        uint32_t page = (s->lut_page_pointer >> 16) & 7U;
        s->lut_601[idx] = val & UINT32_C(0x00FFFFFF);
        s->lut_601_hi[page][idx & 0xFFU] = (uint8_t)((val >> 24) & 0xFFU);
        s->lut_601_dirty = true;
        return true;
    }
    if (dev_w >= 0xC0000U && dev_w < (0xC0000U + FT_AVP_RGB_LUT_WORDS)) {
        uint32_t idx  = dev_w - 0xC0000U;
        uint32_t page = (s->rgb_static_page >> 28) & 7U;
        s->lut_rgb[idx] = val & UINT32_C(0x00FFFFFF);
        s->lut_rgb_hi[page][idx & 0xFFU] = (uint8_t)((val >> 24) & 0xFFU);
        s->lut_rgb_dirty = true;
        return true;
    }
    if (dev_w >= 0x00100U && dev_w < (0x00100U + FT_AVP_601_CONST_WORDS)) {
        s->rgb_to_601_const[dev_w - 0x00100U] = val;
        s->rgb_to_601_dirty = true;
        return true;
    }
    if (dev_w >= 0x00120U && dev_w < (0x00120U + FT_AVP_601_CONST_WORDS)) {
        s->s601_to_rgb_const[dev_w - 0x00120U] = val;
        return true;
    }
    switch (dev_w) {
    case 0x00040U: s->rgb_static_page = val; return true;
    case 0x00080U: s->s601_static_page = val & 0xFFFFU; return true;
    case 0x000C0U: s->lut_page_pointer = val & UINT32_C(0x00070000); return true;
    case FT_DEV_MAIN_CONTROL:
        s->main_control = val & (FT_AVP_MC_SYS_SIZE_MASK | FT_AVP_MC_GLOBAL_ENA | FT_AVP_MC_DVC_OUT);
        return true;
    case 0x40320U:
        s->avp_control = val & UINT32_C(0x00000FFF);
        return true;
    case 0x40340U: s->static_k = val & 0xFFU; return true;
    case 0x40360U: s->video_control = val & UINT32_C(0x00FFFFFF); return true;
    case 0x403A0U: s->pseudo_returned_k = val; return true;
    default:
        return false;
    }
}

static bool ft_avp_univ_read(FtAvpUnit *avp, uint32_t dev_w, uint32_t *out, bool is_peek) {
    FtAvpUnivState *s = avp->univ;
    if (dev_w < FT_AVP_UNIV_SEQ_WORDS) {
        *out = s->seq_ram[dev_w];
        return true;
    }
    if (dev_w >= FT_DEV_ID_PROM_BASE && dev_w < (FT_DEV_ID_PROM_BASE + 32U)) {
        *out = ft_avp_id_prom_byte(FT_AVP_SLOT_UNIVERSAL, dev_w - FT_DEV_ID_PROM_BASE);
        return true;
    }
    if (dev_w >= 0x40400U && dev_w < (0x40400U + FT_AVP_LUT_ENTRIES)) {
        *out = s->lut[dev_w - 0x40400U];
        return true;
    }
    switch (dev_w) {
    case FT_DEV_MAIN_CONTROL: {
        uint32_t v = s->main_control & ~FT_AVP_MC_DVC_IN;
        if ((s->main_control & FT_AVP_MC_DVC_OUT) != 0U) {
            v |= FT_AVP_MC_DVC_IN;
        }
        *out = v;
        return true;
    }
    case 0x40320U: { /* AVP-CONTROL */
        uint32_t v = s->avp_control & UINT32_C(0x000003FF);
        if (s->new_frame_latched) {
            v |= FT_AVP_CTRL_NEW_FRAME;
            if (!is_peek) {
                s->new_frame_latched = false;
            }
        }
        if ((avp->field_id & 1U) != 0U) {
            v |= FT_AVP_CTRL_FIELD_ID;
        }
        v |= FT_AVP_CTRL_EXT_SYNC_OK;
        *out = v;
        return true;
    }
    case 0x40340U: /* VIDEO-BACKTIMING (<18:0>) */
        *out = s->video_backtiming & UINT32_C(0x0007FFFF);
        return true;
    case 0x40362U: /* VIDEO-PROCESSOR-CONTROL */
        *out = s->vp_control;
        return true;
    default:
        return false;
    }
}

static bool ft_avp_univ_write(FtAvpUnit *avp, uint32_t dev_w, uint32_t val) {
    FtAvpUnivState *s = avp->univ;
    if (dev_w < FT_AVP_UNIV_SEQ_WORDS) {
        s->seq_ram[dev_w] = val;
        return true;
    }
    if (dev_w >= 0x40400U && dev_w < (0x40400U + FT_AVP_LUT_ENTRIES)) {
        s->lut[dev_w - 0x40400U] = val;
        return true;
    }
    switch (dev_w) {
    case FT_DEV_MAIN_CONTROL:
        s->main_control = val & (FT_AVP_MC_SYS_SIZE_MASK | FT_AVP_MC_GLOBAL_ENA | FT_AVP_MC_DVC_OUT);
        return true;
    case 0x40320U:
        s->avp_control = val & UINT32_C(0x000003FF);
        if ((s->avp_control & FT_AVP_CTRL_RUN_SYNC) == 0U) {
            s->seq.pc = 0U;
            s->seq.sp = 0U;
        }
        return true;
    case 0x40340U:
        s->video_backtiming = val & UINT32_C(0x0007FFFF);
        return true;
    case 0x40362U:
        s->vp_control = val;
        return true;
    default:
        return false;
    }
}

bool ft_avp_dev_read_word(FrameThrowerCard *card, uint32_t slot,
                          uint32_t dev_w, uint32_t *out, bool is_peek) {
    if (card == NULL || card->avp == NULL || out == NULL) {
        return false;
    }
    switch (slot) {
    case FT_AVP_SLOT_NTSC:
        return (card->avp->ntsc != NULL) && ft_avp_ntsc_read(card->avp, dev_w, out, is_peek);
    case FT_AVP_SLOT_601:
        return (card->avp->avp601 != NULL) && ft_avp_601_read(card->avp, dev_w, out, is_peek);
    case FT_AVP_SLOT_UNIVERSAL:
        return (card->avp->univ != NULL) && ft_avp_univ_read(card->avp, dev_w, out, is_peek);
    default:
        return false;
    }
}

bool ft_avp_dev_write_word(FrameThrowerCard *card, uint32_t slot,
                           uint32_t dev_w, uint32_t val) {
    if (card == NULL || card->avp == NULL) {
        return false;
    }
    switch (slot) {
    case FT_AVP_SLOT_NTSC:
        return (card->avp->ntsc != NULL) && ft_avp_ntsc_write(card->avp, dev_w, val);
    case FT_AVP_SLOT_601:
        return (card->avp->avp601 != NULL) && ft_avp_601_write(card->avp, dev_w, val);
    case FT_AVP_SLOT_UNIVERSAL:
        return (card->avp->univ != NULL) && ft_avp_univ_write(card->avp, dev_w, val);
    default:
        return false;
    }
}

void ft_avp_global_write_word(FrameThrowerCard *card, uint32_t dev_w, uint32_t val) {
    if (card == NULL || card->avp == NULL || dev_w != FT_DEV_MAIN_CONTROL) {
        return;
    }
    FtAvpUnit *avp = card->avp;
    if (avp->ntsc != NULL && (avp->ntsc->main_control & FT_AVP_MC_GLOBAL_ENA) != 0U) {
        (void)ft_avp_ntsc_write(avp, dev_w, val);
    }
    if (avp->avp601 != NULL && (avp->avp601->main_control & FT_AVP_MC_GLOBAL_ENA) != 0U) {
        (void)ft_avp_601_write(avp, dev_w, val);
    }
    if (avp->univ != NULL && (avp->univ->main_control & FT_AVP_MC_GLOBAL_ENA) != 0U) {
        (void)ft_avp_univ_write(avp, dev_w, val);
    }
}

static inline uint8_t ft_avp_clamp_u8(int32_t v) {
    if (v < 0) return 0U;
    if (v > 255) return 255U;
    return (uint8_t)v;
}

/* ========================================================================== *
 * 3b. AMD Am2910A Microprogram Sync Sequencer (NTSC/PAL-AVP & UNIVERSAL-AVP) *
 * ========================================================================== */

static uint16_t ft_am2910_step(FtAm2910State *q, const uint32_t *seq_ram,
                               uint32_t ram_words, bool cc_pass) {
    if (q == NULL || seq_ram == NULL || ram_words == 0U) {
        return 0U;
    }
    uint32_t addr = (uint32_t)q->pc & 0x0FFFU;
    if (addr >= ram_words) {
        addr %= ram_words;
    }
    uint32_t word = seq_ram[addr];
    uint16_t imm  = (uint16_t)(word & 0x0FFFU);
    uint32_t op   = (word >> 12) & 0x0FU;
    uint16_t ctrl = (uint16_t)((word >> 16) & 0xFFFFU);
    uint16_t next = (uint16_t)((addr + 1U) & 0x0FFFU);

    switch (op) {
    case 0x0U: /* JZ: Jump Zero, clear stack */
        q->sp = 0U;
        q->pc = 0U;
        break;
    case 0x1U: /* CJS: Conditional Jump Subroutine */
        if (cc_pass) {
            if (q->sp < FT_AM2910_STACK_DEPTH) {
                q->stack[q->sp++] = next;
            }
            q->pc = imm;
        } else {
            q->pc = next;
        }
        break;
    case 0x2U: /* JMAP: Jump Map (direct target) */
        q->pc = imm;
        break;
    case 0x3U: /* CJP: Conditional Jump Pipeline */
        q->pc = cc_pass ? imm : next;
        break;
    case 0x4U: /* PUSH: Push uPC+1 and conditionally load counter R */
        if (q->sp < FT_AM2910_STACK_DEPTH) {
            q->stack[q->sp++] = next;
        }
        if (cc_pass) {
            q->reg_r = imm;
        }
        q->pc = next;
        break;
    case 0x5U: /* JSRP: Conditional Jump Subroutine R/Pipeline */
        if (q->sp < FT_AM2910_STACK_DEPTH) {
            q->stack[q->sp++] = next;
        }
        q->pc = cc_pass ? imm : q->reg_r;
        break;
    case 0x6U: /* CJV: Conditional Jump Vector */
        q->pc = cc_pass ? imm : next;
        break;
    case 0x7U: /* JRP: Conditional Jump R/Pipeline */
        q->pc = cc_pass ? imm : q->reg_r;
        break;
    case 0x8U: /* RFCT: Repeat Loop, Counter != 0 */
        if (q->reg_r != 0U) {
            q->reg_r = (uint16_t)((q->reg_r - 1U) & 0x0FFFU);
            q->pc = (q->sp > 0U) ? q->stack[q->sp - 1U] : 0U;
        } else {
            if (q->sp > 0U) q->sp--;
            q->pc = next;
        }
        break;
    case 0x9U: /* RPCT: Repeat Pipeline, Counter != 0 */
        if (q->reg_r != 0U) {
            q->reg_r = (uint16_t)((q->reg_r - 1U) & 0x0FFFU);
            q->pc = imm;
        } else {
            q->pc = next;
        }
        break;
    case 0xAU: /* CRTN: Conditional Return */
        if (cc_pass) {
            q->pc = (q->sp > 0U) ? q->stack[--q->sp] : 0U;
        } else {
            q->pc = next;
        }
        break;
    case 0xBU: /* CJPP: Conditional Jump Pipeline & Pop */
        if (cc_pass) {
            if (q->sp > 0U) q->sp--;
            q->pc = imm;
        } else {
            q->pc = next;
        }
        break;
    case 0xCU: /* LDCT: Load Counter R and Continue */
        q->reg_r = imm;
        q->pc = next;
        break;
    case 0xDU: /* LOOP: Test End of Loop */
        if (cc_pass) {
            if (q->sp > 0U) q->sp--;
            q->pc = next;
        } else {
            q->pc = (q->sp > 0U) ? q->stack[q->sp - 1U] : 0U;
        }
        break;
    case 0xEU: /* CONT: Continue */
        q->pc = next;
        break;
    case 0xFU: /* TWB: Three-Way Branch */
        if (cc_pass) {
            if (q->sp > 0U) q->sp--;
            q->pc = (q->reg_r != 0U) ? imm : next;
            if (q->reg_r != 0U) {
                q->reg_r = (uint16_t)((q->reg_r - 1U) & 0x0FFFU);
            }
        } else if (q->reg_r != 0U) {
            q->reg_r = (uint16_t)((q->reg_r - 1U) & 0x0FFFU);
            q->pc = (q->sp > 0U) ? q->stack[q->sp - 1U] : 0U;
        } else {
            if (q->sp > 0U) q->sp--;
            q->pc = imm;
        }
        break;
    default:
        q->pc = next;
        break;
    }

    q->last_ctrl = ctrl;
    q->steps++;
    return ctrl;
}

/* ========================================================================== *
 * 4. Virtual Video Source, DVC Loopback & AVP LUT Pipeline                   *
 * ========================================================================== */

static uint8_t ft_avp_read_board_pixel_byte(const PhotonBoard *pb, uint32_t pix_idx) {
    uint32_t wi = (pix_idx >> 5) & ((FT_BOARD_VRAM_BYTES >> 5) - 1U);
    uint32_t bi = pix_idx & 31U;
    const uint8_t *wp = pb->vram + (size_t)(wi << 5);
    if (!pb->vram_is_planar) {
        return wp[bi];
    }
    const uint32_t *planes = (const uint32_t *)(const void *)wp;
    uint32_t bit = UINT32_C(1) << (31U - bi);
    uint8_t v = 0U;
    for (uint32_t p = 0U; p < 8U; p++) {
        if ((planes[p] & bit) != 0U) {
            v |= (uint8_t)(1U << p);
        }
    }
    return v;
}

/* Sample live Photon VRAM for DVC Loopback (Photon scanout -> DVC bus -> AVP) */
static uint32_t ft_avp_sample_vram_pixel(const FrameThrowerCard *card,
                                         uint32_t x, uint32_t y,
                                         uint32_t w, uint32_t h) {
    if (card == NULL || card->num_photons == 0U) {
        return UINT32_C(0xFF000000);
    }
    uint32_t cw = (card->width > 0U) ? card->width : 1280U;
    uint32_t ch = (card->height > 0U) ? card->height : 1024U;
    uint32_t sx = (w > 0U) ? (uint32_t)(((uint64_t)x * cw) / w) : 0U;
    uint32_t sy = (h > 0U) ? (uint32_t)(((uint64_t)y * ch) / h) : 0U;
    if (sx >= cw) sx = cw - 1U;
    if (sy >= ch) sy = ch - 1U;
    uint32_t stride_px = (cw <= 1024U) ? 1024U : 2048U;
    uint32_t pix_idx   = sy * stride_px + sx;

    if (card->num_photons == 1U) {
        const PhotonBoard *pb = &card->boards[0];
        if ((pb->vdp_ctrl2 & FT_VDP2_FOLDED_MODE) != 0U) {
            uint32_t base = pix_idx * 4U;
            uint8_t r = ft_avp_read_board_pixel_byte(pb, base + 0U);
            uint8_t g = ft_avp_read_board_pixel_byte(pb, base + 1U);
            uint8_t b = ft_avp_read_board_pixel_byte(pb, base + 2U);
            uint8_t a = ft_avp_read_board_pixel_byte(pb, base + 3U);
            return (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) | ((uint32_t)a << 24);
        }
        uint8_t idx = ft_avp_read_board_pixel_byte(pb, pix_idx);
        return (uint32_t)idx | ((uint32_t)idx << 8) | ((uint32_t)idx << 16) | UINT32_C(0xFF000000);
    }

    uint8_t ch_val[4] = { 0U, 0U, 0U, 0xFFU };
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        const PhotonBoard *pb = &card->boards[b];
        uint32_t comp = (pb->main_control & FT_MC_COMPONENT_MASK) >> FT_MC_COMPONENT_SHIFT;
        if (comp < 4U) {
            ch_val[comp] = ft_avp_read_board_pixel_byte(pb, pix_idx);
        }
    }
    return (uint32_t)ch_val[0] | ((uint32_t)ch_val[1] << 8) |
           ((uint32_t)ch_val[2] << 16) | ((uint32_t)ch_val[3] << 24);
}

/* Reverse 601-AVP DVC Output pipeline: RGB-TO-601 matrix, 601-LUT, and STATIC-K */
static uint32_t ft_avp_apply_601_dvc_out(FtAvp601State *s601, uint32_t rgba) {
    uint8_t r = (uint8_t)((rgba >> 0) & 0xFFU);
    uint8_t g = (uint8_t)((rgba >> 8) & 0xFFU);
    uint8_t b = (uint8_t)((rgba >> 16) & 0xFFU);
    uint8_t a = (uint8_t)((rgba >> 24) & 0xFFU);

    if (s601->rgb_to_601_dirty) {
        /* 3x3 fixed-point Q8.8 matrix in rgb_to_601_const[0..8] */
        int32_t m00 = (int16_t)(s601->rgb_to_601_const[0] & 0xFFFFU);
        int32_t m01 = (int16_t)(s601->rgb_to_601_const[1] & 0xFFFFU);
        int32_t m02 = (int16_t)(s601->rgb_to_601_const[2] & 0xFFFFU);
        int32_t m10 = (int16_t)(s601->rgb_to_601_const[3] & 0xFFFFU);
        int32_t m11 = (int16_t)(s601->rgb_to_601_const[4] & 0xFFFFU);
        int32_t m12 = (int16_t)(s601->rgb_to_601_const[5] & 0xFFFFU);
        int32_t m20 = (int16_t)(s601->rgb_to_601_const[6] & 0xFFFFU);
        int32_t m21 = (int16_t)(s601->rgb_to_601_const[7] & 0xFFFFU);
        int32_t m22 = (int16_t)(s601->rgb_to_601_const[8] & 0xFFFFU);
        if ((m00 | m01 | m02 | m10 | m11 | m12 | m20 | m21 | m22) != 0) {
            uint8_t nr = ft_avp_clamp_u8((m00 * (int32_t)r + m01 * (int32_t)g + m02 * (int32_t)b + 128) >> 8);
            uint8_t ng = ft_avp_clamp_u8((m10 * (int32_t)r + m11 * (int32_t)g + m12 * (int32_t)b + 128) >> 8);
            uint8_t nb = ft_avp_clamp_u8((m20 * (int32_t)r + m21 * (int32_t)g + m22 * (int32_t)b + 128) >> 8);
            r = nr; g = ng; b = nb;
        }
    }

    if (s601->lut_601_dirty && s601->lut_601 != NULL) {
        uint32_t page    = (s601->s601_static_page & 0xFFU) << 8;
        uint32_t hi_page = (s601->lut_page_pointer >> 16) & 7U;
        r = (uint8_t)((s601->lut_601[page | (uint32_t)r] >> 0) & 0xFFU);
        g = (uint8_t)((s601->lut_601[page | (uint32_t)g] >> 8) & 0xFFU);
        b = (uint8_t)((s601->lut_601[page | (uint32_t)b] >> 16) & 0xFFU);
        a = s601->lut_601_hi[hi_page][a];
    }

    if (s601->static_k != 0U) {
        a = (uint8_t)(((uint32_t)a * (s601->static_k & 0xFFU)) / 255U);
    }
    s601->pseudo_returned_k = (uint32_t)a;

    return (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) | ((uint32_t)a << 24);
}

bool ft_avp_set_video_frame(FtAvpUnit *avp, const uint32_t *rgba,
                            uint32_t width, uint32_t height, uint32_t frame_seq) {
    if (avp == NULL) {
        return false;
    }
    if (rgba == NULL || width == 0U || height == 0U || width > 4096U || height > 4096U) {
        avp->host_w = 0U;
        avp->host_h = 0U;
        return true;
    }
    uint32_t px = width * height;
    if (px > avp->host_cap_px) {
        uint32_t *nb = (uint32_t *)realloc(avp->host_rgba, (size_t)px * sizeof(uint32_t));
        if (nb == NULL) {
            return false;
        }
        avp->host_rgba   = nb;
        avp->host_cap_px = px;
    }
    memcpy(avp->host_rgba, rgba, (size_t)px * sizeof(uint32_t));
    avp->host_w         = width;
    avp->host_h         = height;
    avp->host_frame_seq = frame_seq;
    avp->video_pattern  = FT_VIDEO_PATTERN_HOST;
    return true;
}

static inline uint32_t ft_avp_sample_pixel(const FrameThrowerCard *card,
                                           FtAvpUnit *avp,
                                           uint32_t x, uint32_t y,
                                           uint32_t w, uint32_t h,
                                           bool interlaced) {
    uint8_t r = 0U, g = 0U, b = 0U, a = 0xFFU;

    /* Interlaced odd/even field splitting: map field row y -> full frame row 2*y + field_id */
    uint32_t src_y = interlaced ? (y * 2U + (avp->field_id & 1U)) : y;
    uint32_t src_h = interlaced ? (h * 2U) : h;

    /* Genlock VIDEO-BACKTIMING H/V phase offset (<7:0> H pixels, <15:8> V lines) */
    uint32_t bt = 0U;
    if (avp->ntsc != NULL && avp->ntsc->video_backtiming != 0U) {
        bt = avp->ntsc->video_backtiming;
    } else if (avp->univ != NULL && avp->univ->video_backtiming != 0U) {
        bt = avp->univ->video_backtiming;
    }
    uint32_t sx_in = x;
    uint32_t sy_in = src_y;
    if (bt != 0U) {
        uint32_t h_off = bt & 0xFFU;
        uint32_t v_off = (bt >> 8) & 0xFFU;
        if (w > 0U)     sx_in = (sx_in + h_off) % w;
        if (src_h > 0U) sy_in = (sy_in + v_off) % src_h;
    }

    /* Check DVC Loopback (AVP-CONTROL<2> DVC_LOOP): sample live Photon VRAM scanout */
    bool dvc_loop_601  = (avp->avp601 != NULL && (avp->avp601->avp_control & FT_AVP_CTRL_DVC_LOOP) != 0U);
    bool dvc_loop_any  = dvc_loop_601 ||
                         (avp->ntsc != NULL && (avp->ntsc->avp_control & FT_AVP_CTRL_DVC_LOOP) != 0U) ||
                         (avp->univ != NULL && (avp->univ->avp_control & FT_AVP_CTRL_DVC_LOOP) != 0U);

    if (dvc_loop_any) {
        uint32_t px = ft_avp_sample_vram_pixel(card, sx_in, sy_in, w, src_h);
        if (dvc_loop_601) {
            px = ft_avp_apply_601_dvc_out(avp->avp601, px);
        }
        r = (uint8_t)((px >> 0) & 0xFFU);
        g = (uint8_t)((px >> 8) & 0xFFU);
        b = (uint8_t)((px >> 16) & 0xFFU);
        a = (uint8_t)((px >> 24) & 0xFFU);
    } else if (avp->video_pattern == FT_VIDEO_PATTERN_HOST &&
               avp->host_rgba != NULL && avp->host_w > 0U && avp->host_h > 0U) {
        uint32_t sx = (uint32_t)(((uint64_t)sx_in * avp->host_w) / (w > 0U ? w : 1U));
        uint32_t sy = (uint32_t)(((uint64_t)sy_in * avp->host_h) / (src_h > 0U ? src_h : 1U));
        if (sx >= avp->host_w) sx = avp->host_w - 1U;
        if (sy >= avp->host_h) sy = avp->host_h - 1U;
        uint32_t px = avp->host_rgba[(size_t)sy * avp->host_w + sx];
        r = (uint8_t)((px >> 0) & 0xFFU);
        g = (uint8_t)((px >> 8) & 0xFFU);
        b = (uint8_t)((px >> 16) & 0xFFU);
        a = (uint8_t)((px >> 24) & 0xFFU);
    } else if (avp->video_pattern == FT_VIDEO_PATTERN_GRADIENT) {
        uint32_t phase = (avp->frame_seq * 4U) & 0xFFU;
        r = (uint8_t)((sx_in * 255U) / (w > 1U ? w - 1U : 1U));
        g = (uint8_t)((sy_in * 255U) / (src_h > 1U ? src_h - 1U : 1U));
        b = (uint8_t)(((sx_in ^ sy_in) + phase) & 0xFFU);
        a = (uint8_t)((((sx_in >> 5) ^ (sy_in >> 5)) & 1U) ? 0xFFU : 0x80U);
    } else {
        /* Default: Animated SMPTE 75% color bars + bottom grayscale ramp + moving pulse */
        uint32_t split = (src_h * 3U) / 4U;
        if (sy_in < split) {
            uint32_t bar = (sx_in * 7U) / (w > 0U ? w : 1U);
            switch (bar) {
            case 0U: r = 191U; g = 191U; b = 191U; break; /* Gray */
            case 1U: r = 191U; g = 191U; b =   0U; break; /* Yellow */
            case 2U: r =   0U; g = 191U; b = 191U; break; /* Cyan */
            case 3U: r =   0U; g = 191U; b =   0U; break; /* Green */
            case 4U: r = 191U; g =   0U; b = 191U; break; /* Magenta */
            case 5U: r = 191U; g =   0U; b =   0U; break; /* Red */
            default: r =   0U; g =   0U; b = 191U; break; /* Blue */
            }
            /* Animated vertical white marker bar showing live capture progression */
            uint32_t sweep_x = (avp->frame_seq * 8U) % (w > 0U ? w : 1U);
            if (sx_in >= sweep_x && sx_in < sweep_x + 8U) {
                r = 255U; g = 255U; b = 255U;
            }
        } else {
            uint8_t ramp = (uint8_t)((sx_in * 255U) / (w > 1U ? w - 1U : 1U));
            r = ramp; g = ramp; b = ramp;
        }
        a = 0xFFU;
    }

    /* Apply active AVP LUT (prefer NTSC/PAL if DVC enabled, else 601-AVP, else Universal) */
    if (avp->ntsc != NULL && (avp->ntsc->avp_control & FT_AVP_CTRL_DVC_OUT_ENA) != 0U) {
        if ((avp->ntsc->vp_command & FT_AVP_VPCMD_CHROMA_KILL) != 0U) {
            uint8_t luma = (uint8_t)((77U * r + 150U * g + 29U * b) >> 8);
            r = luma; g = luma; b = luma;
        }
        if ((avp->ntsc->avp_control & FT_AVP_CTRL_RGB_LUM) != 0U) {
            a = (uint8_t)((77U * r + 150U * g + 29U * b) >> 8);
        }
        r = avp->ntsc->lut[0][r];
        g = avp->ntsc->lut[1][g];
        b = avp->ntsc->lut[2][b];
        a = avp->ntsc->lut[3][a];
    } else if (avp->avp601 != NULL &&
               (avp->avp601->avp_control & FT_AVP_CTRL_DVC_OUT_ENA) != 0U &&
               avp->avp601->lut_rgb_dirty &&
               avp->avp601->lut_rgb != NULL) {
        uint32_t page    = (avp->avp601->rgb_static_page & 0x7FU) << 8;
        uint32_t hi_page = (avp->avp601->rgb_static_page >> 28) & 7U;
        r = (uint8_t)((avp->avp601->lut_rgb[page | (uint32_t)r] >> 0) & 0xFFU);
        g = (uint8_t)((avp->avp601->lut_rgb[page | (uint32_t)g] >> 8) & 0xFFU);
        b = (uint8_t)((avp->avp601->lut_rgb[page | (uint32_t)b] >> 16) & 0xFFU);
        a = avp->avp601->lut_rgb_hi[hi_page][a];
    } else if (avp->univ != NULL && (avp->univ->avp_control & FT_AVP_CTRL_RUN_SYNC) != 0U) {
        if ((avp->univ->vp_control & (UINT32_C(1) << 11)) != 0U) {
            a = (uint8_t)((77U * r + 150U * g + 29U * b) >> 8);
        }
        r = (uint8_t)((avp->univ->lut[r] >> 0) & 0xFFU);
        g = (uint8_t)((avp->univ->lut[g] >> 8) & 0xFFU);
        b = (uint8_t)((avp->univ->lut[b] >> 16) & 0xFFU);
        a = (uint8_t)((avp->univ->lut[a] >> 24) & 0xFFU);
    }

    return (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) | ((uint32_t)a << 24);
}

/* ========================================================================== *
 * 5. Photon DVC Framegrabber Engine (Strip-Mode + DP Context 3 + EXT2 IRQ)   *
 * ========================================================================== */

static void ft_avp_write_board_word32(PhotonBoard *pb, uint32_t word_idx,
                                      const uint8_t px32[32], bool folded) {
    uint32_t wi = word_idx & ((FT_BOARD_VRAM_BYTES >> 5) - 1U);
    uint8_t *wp = pb->vram + (size_t)(wi << 5);

    /* Route Framegrabber writes through DP Process Context 3 (plane_mask[3], dp_alu[3]) */
    uint32_t pm3  = pb->dp.plane_mask[3];
    uint8_t  alu8 = (uint8_t)(pb->dp.dp_alu[3] & 0xFFU);
    uint32_t comp = (pb->main_control & FT_MC_COMPONENT_MASK) >> FT_MC_COMPONENT_SHIFT;
    uint8_t  pena = (uint8_t)((pm3 >> ((comp & 3U) * 8U)) & 0xFFU);

    if (pb->vram_is_planar) {
        uint32_t *vram_word = (uint32_t *)(void *)wp;
        if (alu8 == 0x55U && !folded && pena == 0xFFU) {
            ft_dp_chunky_to_planar_word(px32, vram_word, pb->has_avx2);
        } else if (alu8 == 0x55U && folded && pm3 == UINT32_C(0xFFFFFFFF)) {
            ft_dp_chunky_to_planar_word(px32, vram_word, pb->has_avx2);
        } else {
            uint32_t src_planes[FT_DP_PER_BOARD];
            uint32_t msk_planes[FT_DP_PER_BOARD];
            uint32_t plane_pix_mask[FT_DP_PER_BOARD];
            ft_dp_chunky_to_planar_word(px32, src_planes, pb->has_avx2);
            for (uint32_t p = 0U; p < FT_DP_PER_BOARD; p++) {
                msk_planes[p] = UINT32_C(0xFFFFFFFF);
                if (!folded) {
                    plane_pix_mask[p] = ((pena >> p) & 1U) ? UINT32_C(0xFFFFFFFF) : 0U;
                } else {
                    /* Folded 1-board: 8 pixels x 4 bytes (R,G,B,A) -> 4-bit repeating mask */
                    uint32_t nibble = 0U;
                    if (((pm3 >> (0U + p)) & 1U) != 0U) nibble |= 0x8U; /* byte 0 (R) */
                    if (((pm3 >> (8U + p)) & 1U) != 0U) nibble |= 0x4U; /* byte 1 (G) */
                    if (((pm3 >> (16U + p)) & 1U) != 0U) nibble |= 0x2U; /* byte 2 (B) */
                    if (((pm3 >> (24U + p)) & 1U) != 0U) nibble |= 0x1U; /* byte 3 (A) */
                    plane_pix_mask[p] = nibble * UINT32_C(0x11111111);
                }
            }
            ft_dp_alu_merge_8planes(vram_word, src_planes, vram_word, msk_planes,
                                    plane_pix_mask, UINT32_C(0xFFFFFFFF), alu8,
                                    false, pb->has_avx2);
        }
    } else {
        if (!folded && pena == 0xFFU) {
            memcpy(wp, px32, 32U);
        } else if (!folded) {
            for (uint32_t i = 0U; i < 32U; i++) {
                wp[i] = (uint8_t)((wp[i] & ~pena) | (px32[i] & pena));
            }
        } else {
            for (uint32_t i = 0U; i < 32U; i++) {
                uint8_t m = (uint8_t)((pm3 >> ((i & 3U) * 8U)) & 0xFFU);
                wp[i] = (uint8_t)((wp[i] & ~m) | (px32[i] & m));
            }
        }
    }
    ft_vram_mark_dirty_byte(pb, wi << 5);
}

void ft_avp_tick_scanline(FrameThrowerCard *card, uint32_t active_lines, bool interlaced) {
    if (card == NULL || card->avp == NULL) {
        return;
    }
    FtAvpUnit *avp = card->avp;
    uint32_t total_lines = (active_lines > 0U && active_lines <= 2048U) ? active_lines : 484U;

    /* Step Am2910A sync sequencers on NTSC/PAL-AVP & UNIVERSAL-AVP when RUN_SYNC is active */
    if (avp->ntsc != NULL && (avp->ntsc->avp_control & FT_AVP_CTRL_RUN_SYNC) != 0U &&
        avp->ntsc->seq_ram[0] != 0U) {
        bool cc_pass = (avp->scanline_y == 0U);
        (void)ft_am2910_step(&avp->ntsc->seq, avp->ntsc->seq_ram, FT_AVP_NTSC_SEQ_WORDS, cc_pass);
    }
    if (avp->univ != NULL && (avp->univ->avp_control & FT_AVP_CTRL_RUN_SYNC) != 0U &&
        avp->univ->seq_ram[0] != 0U) {
        bool cc_pass = (avp->scanline_y == 0U);
        (void)ft_am2910_step(&avp->univ->seq, avp->univ->seq_ram, FT_AVP_UNIV_SEQ_WORDS, cc_pass);
    }

    /* Detect rising edge of Photon framegrabber ENABLE to lock cleanly to Field 0, Line 0 */
    bool any_fg_en = false;
    bool fg_interlaced = interlaced;
    uint32_t fg_field_lines = total_lines;
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        const PhotonBoard *pb = &card->boards[b];
        if ((pb->framegrabber_ctrl & FT_FG_CTRL_ENABLE) != 0U) {
            any_fg_en = true;
            uint32_t writes = (pb->asq.fg_curr_count & 0x3FU) + 1U;
            bool     folded = (card->num_photons == 1U) &&
                              ((pb->vdp_ctrl2 & FT_VDP2_FOLDED_MODE) != 0U);
            uint32_t line_w = folded ? (writes * 8U) : (writes * 32U);
            uint32_t cur_a  = pb->asq.fg_curr_addr & UINT32_C(0x07FFFFFF);
            uint32_t nxt_a  = pb->asq.fg_next_addr & UINT32_C(0x07FFFFFF);
            if (nxt_a > cur_a && (nxt_a - cur_a) == (line_w * 2U)) {
                fg_interlaced = true;
                if (line_w >= 1920U) {
                    fg_field_lines = 518U; /* 240M 1920x1035 (2 x 518) */
                } else if (line_w <= 768U) {
                    fg_field_lines = 242U; /* NTSC/601 640x484 / 720x486 */
                } else {
                    fg_field_lines = (total_lines + 1U) / 2U;
                }
            }
            break;
        }
    }
    if (any_fg_en && !avp->fg_was_enabled) {
        avp->scanline_y     = 0U;
        avp->field_id       = 0U;
        avp->sof_hold_lines = 2U;
    }
    avp->fg_was_enabled = any_fg_en;
    total_lines = fg_field_lines;
    interlaced  = fg_interlaced;

    /* Advance scanline and update SOF / NEW-FRAME / FIELD-ID on field wrap */
    uint32_t y = avp->scanline_y;
    if (y == 0U) {
        avp->sof_hold_lines = 2U;
        if (avp->ntsc != NULL)   avp->ntsc->new_frame_latched = true;
        if (avp->avp601 != NULL) avp->avp601->new_frame_latched = true;
        if (avp->univ != NULL)   avp->univ->new_frame_latched = true;
    }

    bool sof_high = (avp->sof_hold_lines > 0U);
    if (avp->sof_hold_lines > 0U) {
        avp->sof_hold_lines--;
    }

    bool trig_en = (avp->ntsc != NULL && (avp->ntsc->avp_control & FT_AVP_CTRL_GRAB_TRIG) != 0U) ||
                   (avp->avp601 != NULL && (avp->avp601->avp_control & FT_AVP_CTRL_GRAB_TRIG) != 0U) ||
                   (avp->univ != NULL && (avp->univ->avp_control & FT_AVP_CTRL_GRAB_TRIG) != 0U);

    bool any_fg_pending = false;
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        const PhotonBoard *pb = &card->boards[b];
        if ((pb->framegrabber_ctrl & FT_FG_CTRL_ENABLE) != 0U &&
            card->lle_active && (pb->main_control & FT_MC_RUN) != 0U &&
            (pb->asq.ext_pending & FT_ASQ_EXT2_FG) != 0U) {
            any_fg_pending = true;
            break;
        }
    }

    bool any_grabbed = false;
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        PhotonBoard *pb = &card->boards[b];
        if (sof_high) {
            pb->framegrabber_ctrl |= FT_FG_CTRL_SOF;
            if (trig_en) {
                pb->framegrabber_ctrl |= FT_FG_CTRL_TRIGGER;
            }
        } else {
            pb->framegrabber_ctrl &= ~(FT_FG_CTRL_SOF | FT_FG_CTRL_TRIGGER);
        }

        if ((pb->framegrabber_ctrl & FT_FG_CTRL_ENABLE) == 0U) {
            continue;
        }
        /* All enabled Photon boards share the synchronous DVC clock: wait until
         * every board has acknowledged the previous scanline's EXT2 ISR. */
        if (any_fg_pending) {
            continue;
        }

        PhotonAsq *asq = &pb->asq;
        uint32_t writes = (asq->fg_curr_count & 0x3FU) + 1U;
        uint32_t inc    = (asq->fg_inc & 0x1FU) + 1U;
        uint32_t addr   = asq->fg_curr_addr & UINT32_C(0x07FFFFFF);
        uint32_t comp   = (pb->main_control & FT_MC_COMPONENT_MASK) >> FT_MC_COMPONENT_SHIFT;
        bool     folded = (card->num_photons == 1U) &&
                          ((pb->vdp_ctrl2 & FT_VDP2_FOLDED_MODE) != 0U);
        uint32_t line_w = folded ? (writes * 8U) : (writes * 32U);
        uint32_t x_base = 0U;

        for (uint32_t w_i = 0U; w_i < writes; w_i++) {
            uint8_t px32[32];
            if (folded) {
                for (uint32_t k = 0U; k < 8U; k++) {
                    uint32_t rgba = ft_avp_sample_pixel(card, avp, x_base + k, y, line_w, total_lines, interlaced);
                    px32[k * 4U + 0U] = (uint8_t)((rgba >> 0) & 0xFFU);
                    px32[k * 4U + 1U] = (uint8_t)((rgba >> 8) & 0xFFU);
                    px32[k * 4U + 2U] = (uint8_t)((rgba >> 16) & 0xFFU);
                    px32[k * 4U + 3U] = (uint8_t)((rgba >> 24) & 0xFFU);
                }
                x_base += 8U;
            } else {
                uint32_t shift = (comp & 3U) * 8U;
                for (uint32_t k = 0U; k < 32U; k++) {
                    uint32_t rgba = ft_avp_sample_pixel(card, avp, x_base + k, y, line_w, total_lines, interlaced);
                    px32[k] = (uint8_t)((rgba >> shift) & 0xFFU);
                }
                x_base += 32U;
            }
            /* Strip mode (5): pixel address -> 32-pixel word index = addr >> 5 */
            ft_avp_write_board_word32(pb, addr >> 5, px32, folded);
            addr = (addr + inc) & UINT32_C(0x07FFFFFF);
        }

        /* End of scanline: reload Current from Next and assert EXT2 per §12.2 */
        asq->fg_curr_addr  = asq->fg_next_addr & UINT32_C(0x07FFFFFF);
        asq->fg_curr_count = asq->fg_next_count & 0x3FU;
        asq->ext_pending  |= FT_ASQ_EXT2_FG;
        any_grabbed        = true;
    }

    if (any_grabbed) {
        card->vram_writes++;
        card->vram_dirty = true;
        card->dirty_seq++;
    }

    if (!any_fg_en || any_grabbed) {
        avp->scanline_y++;
        if (avp->scanline_y >= total_lines) {
            avp->scanline_y = 0U;
            avp->field_id  ^= 1U;
            avp->frame_seq++;
        }
    }
}

/* ========================================================================== *
 * 6. VFT0 AVP0 TLV Serialization & Telemetry                                 *
 * ========================================================================== */

#define FT_AVP_TLV_VERSION_V1    UINT32_C(1)
#define FT_AVP_TLV_VERSION       UINT32_C(2)
#define FT_AVP_TLV_HDR_BYTES     24U
#define FT_AM2910_TLV_WORDS      14U /* pc, reg_r, sp, last_ctrl, steps, stack[9] */

static inline void avp_emit_u32(uint8_t **p, uint32_t v) {
    (*p)[0] = (uint8_t)(v & 0xFFU);
    (*p)[1] = (uint8_t)((v >> 8) & 0xFFU);
    (*p)[2] = (uint8_t)((v >> 16) & 0xFFU);
    (*p)[3] = (uint8_t)((v >> 24) & 0xFFU);
    *p += 4U;
}

static inline uint32_t avp_take_u32(const uint8_t **p) {
    uint32_t v = (uint32_t)(*p)[0] |
                 ((uint32_t)(*p)[1] << 8) |
                 ((uint32_t)(*p)[2] << 16) |
                 ((uint32_t)(*p)[3] << 24);
    *p += 4U;
    return v;
}

static void avp_emit_am2910(uint8_t **p, const FtAm2910State *q) {
    avp_emit_u32(p, q->pc);
    avp_emit_u32(p, q->reg_r);
    avp_emit_u32(p, q->sp);
    avp_emit_u32(p, q->last_ctrl);
    avp_emit_u32(p, q->steps);
    for (uint32_t i = 0U; i < FT_AM2910_STACK_DEPTH; i++) {
        avp_emit_u32(p, q->stack[i]);
    }
}

static void avp_take_am2910(const uint8_t **p, FtAm2910State *q) {
    q->pc        = (uint16_t)(avp_take_u32(p) & 0x0FFFU);
    q->reg_r     = (uint16_t)(avp_take_u32(p) & 0x0FFFU);
    uint32_t sp  = avp_take_u32(p);
    q->sp        = (uint8_t)((sp <= FT_AM2910_STACK_DEPTH) ? sp : 0U);
    q->last_ctrl = (uint16_t)(avp_take_u32(p) & 0xFFFFU);
    q->steps     = avp_take_u32(p);
    for (uint32_t i = 0U; i < FT_AM2910_STACK_DEPTH; i++) {
        q->stack[i] = (uint16_t)(avp_take_u32(p) & 0x0FFFU);
    }
}

static size_t ft_avp_tlv_expected_size(uint32_t ver, uint8_t mask) {
    size_t sz = FT_AVP_TLV_HDR_BYTES;
    if ((mask & FT_AVP_MASK_NTSC) != 0U) {
        sz += 6U * 4U + (4U * FT_AVP_LUT_ENTRIES) + (FT_AVP_NTSC_SEQ_WORDS * 4U);
        if (ver >= FT_AVP_TLV_VERSION) {
            sz += FT_AM2910_TLV_WORDS * 4U;
        }
    }
    if ((mask & FT_AVP_MASK_601) != 0U) {
        sz += 10U * 4U +
              (2U * FT_AVP_601_CONST_WORDS * 4U) +
              (2U * FT_AVP_601_HI_PAGES * FT_AVP_LUT_ENTRIES) +
              (FT_AVP_601_LUT_WORDS * 4U) +
              (FT_AVP_RGB_LUT_WORDS * 4U);
    }
    if ((mask & FT_AVP_MASK_UNIVERSAL) != 0U) {
        sz += 5U * 4U + (FT_AVP_LUT_ENTRIES * 4U) + (FT_AVP_UNIV_SEQ_WORDS * 4U);
        if (ver >= FT_AVP_TLV_VERSION) {
            sz += FT_AM2910_TLV_WORDS * 4U;
        }
    }
    return sz;
}

size_t ft_avp_save_tlv(const FtAvpUnit *avp, uint8_t *dst, size_t dst_cap) {
    if (avp == NULL || avp->avp_mask == FT_AVP_MASK_NONE) {
        return 0U;
    }
    uint8_t mask = 0U;
    if (avp->ntsc != NULL)   mask |= FT_AVP_MASK_NTSC;
    if (avp->avp601 != NULL) mask |= FT_AVP_MASK_601;
    if (avp->univ != NULL)   mask |= FT_AVP_MASK_UNIVERSAL;
    if (mask == 0U) {
        return 0U;
    }
    size_t need = ft_avp_tlv_expected_size(FT_AVP_TLV_VERSION, mask);
    if (dst == NULL) {
        return need;
    }
    if (dst_cap < need) {
        return 0U;
    }

    uint8_t *p = dst;
    avp_emit_u32(&p, FT_AVP_TLV_VERSION);
    avp_emit_u32(&p, (uint32_t)mask | ((uint32_t)avp->video_pattern << 8));
    avp_emit_u32(&p, avp->field_id);
    avp_emit_u32(&p, avp->scanline_y);
    avp_emit_u32(&p, avp->frame_seq);
    avp_emit_u32(&p, avp->sof_hold_lines);

    if ((mask & FT_AVP_MASK_NTSC) != 0U) {
        const FtAvpNtscState *s = avp->ntsc;
        avp_emit_u32(&p, s->main_control);
        avp_emit_u32(&p, s->avp_control);
        avp_emit_u32(&p, s->video_backtiming);
        avp_emit_u32(&p, s->vp_address);
        avp_emit_u32(&p, s->vp_command);
        avp_emit_u32(&p, s->new_frame_latched ? 1U : 0U);
        memcpy(p, s->lut, 4U * FT_AVP_LUT_ENTRIES);
        p += 4U * FT_AVP_LUT_ENTRIES;
        for (uint32_t i = 0U; i < FT_AVP_NTSC_SEQ_WORDS; i++) {
            avp_emit_u32(&p, s->seq_ram[i]);
        }
        avp_emit_am2910(&p, &s->seq);
    }
    if ((mask & FT_AVP_MASK_601) != 0U) {
        const FtAvp601State *s = avp->avp601;
        avp_emit_u32(&p, s->main_control);
        avp_emit_u32(&p, s->avp_control);
        avp_emit_u32(&p, s->rgb_static_page);
        avp_emit_u32(&p, s->s601_static_page);
        avp_emit_u32(&p, s->lut_page_pointer);
        avp_emit_u32(&p, s->static_k);
        avp_emit_u32(&p, s->video_control);
        avp_emit_u32(&p, s->pseudo_returned_k);
        avp_emit_u32(&p, s->new_frame_latched ? 1U : 0U);
        uint32_t dirty_flags = (s->lut_rgb_dirty ? 1U : 0U) |
                               (s->lut_601_dirty ? 2U : 0U) |
                               (s->rgb_to_601_dirty ? 4U : 0U);
        avp_emit_u32(&p, dirty_flags);
        for (uint32_t i = 0U; i < FT_AVP_601_CONST_WORDS; i++) {
            avp_emit_u32(&p, s->rgb_to_601_const[i]);
        }
        for (uint32_t i = 0U; i < FT_AVP_601_CONST_WORDS; i++) {
            avp_emit_u32(&p, s->s601_to_rgb_const[i]);
        }
        memcpy(p, s->lut_601_hi, FT_AVP_601_HI_PAGES * FT_AVP_LUT_ENTRIES);
        p += FT_AVP_601_HI_PAGES * FT_AVP_LUT_ENTRIES;
        memcpy(p, s->lut_rgb_hi, FT_AVP_601_HI_PAGES * FT_AVP_LUT_ENTRIES);
        p += FT_AVP_601_HI_PAGES * FT_AVP_LUT_ENTRIES;
        for (uint32_t i = 0U; i < FT_AVP_601_LUT_WORDS; i++) {
            avp_emit_u32(&p, s->lut_601[i]);
        }
        for (uint32_t i = 0U; i < FT_AVP_RGB_LUT_WORDS; i++) {
            avp_emit_u32(&p, s->lut_rgb[i]);
        }
    }
    if ((mask & FT_AVP_MASK_UNIVERSAL) != 0U) {
        const FtAvpUnivState *s = avp->univ;
        avp_emit_u32(&p, s->main_control);
        avp_emit_u32(&p, s->avp_control);
        avp_emit_u32(&p, s->video_backtiming);
        avp_emit_u32(&p, s->vp_control);
        avp_emit_u32(&p, s->new_frame_latched ? 1U : 0U);
        for (uint32_t i = 0U; i < FT_AVP_LUT_ENTRIES; i++) {
            avp_emit_u32(&p, s->lut[i]);
        }
        for (uint32_t i = 0U; i < FT_AVP_UNIV_SEQ_WORDS; i++) {
            avp_emit_u32(&p, s->seq_ram[i]);
        }
        avp_emit_am2910(&p, &s->seq);
    }
    return (size_t)(p - dst);
}

bool ft_avp_validate_tlv(const uint8_t *src, size_t len) {
    if (src == NULL || len < FT_AVP_TLV_HDR_BYTES) {
        return false;
    }
    const uint8_t *p = src;
    uint32_t ver      = avp_take_u32(&p);
    uint32_t mask_pat = avp_take_u32(&p);
    if (ver != FT_AVP_TLV_VERSION_V1 && ver != FT_AVP_TLV_VERSION) {
        return false;
    }
    uint8_t mask = (uint8_t)(mask_pat & 0xFFU);
    if (mask == 0U || (mask & (uint8_t)~FT_AVP_MASK_ALL) != 0U) {
        return false;
    }
    return len == ft_avp_tlv_expected_size(ver, mask);
}

IvoryStatus ft_avp_load_tlv(FrameThrowerCard *card, const uint8_t *src, size_t len) {
    if (card == NULL || !ft_avp_validate_tlv(src, len)) {
        return IVORY_ERR_BAD_FORMAT;
    }
    const uint8_t *p = src;
    uint32_t ver            = avp_take_u32(&p);
    uint32_t mask_pat       = avp_take_u32(&p);
    uint8_t  mask           = (uint8_t)(mask_pat & FT_AVP_MASK_ALL);
    uint8_t  pattern        = (uint8_t)((mask_pat >> 8) & 0xFFU);
    uint32_t field_id       = avp_take_u32(&p);
    uint32_t scanline_y     = avp_take_u32(&p);
    uint32_t frame_seq      = avp_take_u32(&p);
    uint32_t sof_hold_lines = avp_take_u32(&p);

    /* Preserve any host-supplied RGBA buffer across snapshot restore */
    uint32_t *saved_rgba = NULL;
    uint32_t  saved_w = 0U, saved_h = 0U, saved_cap = 0U, saved_seq = 0U;
    if (card->avp != NULL) {
        saved_rgba = card->avp->host_rgba;
        saved_w    = card->avp->host_w;
        saved_h    = card->avp->host_h;
        saved_cap  = card->avp->host_cap_px;
        saved_seq  = card->avp->host_frame_seq;
        card->avp->host_rgba = NULL;
        ft_avp_destroy(card->avp);
        card->avp = NULL;
    }

    uint8_t eff_pattern = (saved_rgba != NULL && saved_w > 0U && saved_h > 0U)
                              ? FT_VIDEO_PATTERN_HOST
                              : pattern;
    FtAvpUnit *avp = ft_avp_create(mask, eff_pattern);
    if (avp == NULL) {
        free(saved_rgba);
        return IVORY_ERR_OOM;
    }
    avp->host_rgba      = saved_rgba;
    avp->host_w         = saved_w;
    avp->host_h         = saved_h;
    avp->host_cap_px    = saved_cap;
    avp->host_frame_seq = saved_seq;
    avp->field_id       = field_id & 1U;
    avp->scanline_y     = scanline_y;
    avp->frame_seq      = frame_seq;
    avp->sof_hold_lines = sof_hold_lines;

    if ((mask & FT_AVP_MASK_NTSC) != 0U) {
        FtAvpNtscState *s = avp->ntsc;
        s->main_control      = avp_take_u32(&p);
        s->avp_control       = avp_take_u32(&p);
        s->video_backtiming  = avp_take_u32(&p);
        s->vp_address        = avp_take_u32(&p);
        s->vp_command        = avp_take_u32(&p);
        s->new_frame_latched = (avp_take_u32(&p) != 0U);
        memcpy(s->lut, p, 4U * FT_AVP_LUT_ENTRIES);
        p += 4U * FT_AVP_LUT_ENTRIES;
        for (uint32_t i = 0U; i < FT_AVP_NTSC_SEQ_WORDS; i++) {
            s->seq_ram[i] = avp_take_u32(&p);
        }
        if (ver >= FT_AVP_TLV_VERSION) {
            avp_take_am2910(&p, &s->seq);
        }
    }
    if ((mask & FT_AVP_MASK_601) != 0U) {
        FtAvp601State *s = avp->avp601;
        s->main_control      = avp_take_u32(&p);
        s->avp_control       = avp_take_u32(&p);
        s->rgb_static_page   = avp_take_u32(&p);
        s->s601_static_page  = avp_take_u32(&p);
        s->lut_page_pointer  = avp_take_u32(&p);
        s->static_k          = avp_take_u32(&p);
        s->video_control     = avp_take_u32(&p);
        s->pseudo_returned_k = avp_take_u32(&p);
        s->new_frame_latched = (avp_take_u32(&p) != 0U);
        uint32_t dirty_flags = avp_take_u32(&p);
        s->lut_rgb_dirty     = (dirty_flags & 1U) != 0U;
        s->lut_601_dirty     = (dirty_flags & 2U) != 0U;
        s->rgb_to_601_dirty  = (dirty_flags & 4U) != 0U;
        for (uint32_t i = 0U; i < FT_AVP_601_CONST_WORDS; i++) {
            s->rgb_to_601_const[i] = avp_take_u32(&p);
        }
        for (uint32_t i = 0U; i < FT_AVP_601_CONST_WORDS; i++) {
            s->s601_to_rgb_const[i] = avp_take_u32(&p);
        }
        memcpy(s->lut_601_hi, p, FT_AVP_601_HI_PAGES * FT_AVP_LUT_ENTRIES);
        p += FT_AVP_601_HI_PAGES * FT_AVP_LUT_ENTRIES;
        memcpy(s->lut_rgb_hi, p, FT_AVP_601_HI_PAGES * FT_AVP_LUT_ENTRIES);
        p += FT_AVP_601_HI_PAGES * FT_AVP_LUT_ENTRIES;
        for (uint32_t i = 0U; i < FT_AVP_601_LUT_WORDS; i++) {
            s->lut_601[i] = avp_take_u32(&p);
        }
        for (uint32_t i = 0U; i < FT_AVP_RGB_LUT_WORDS; i++) {
            s->lut_rgb[i] = avp_take_u32(&p);
        }
    }
    if ((mask & FT_AVP_MASK_UNIVERSAL) != 0U) {
        FtAvpUnivState *s = avp->univ;
        s->main_control      = avp_take_u32(&p);
        s->avp_control       = avp_take_u32(&p);
        s->video_backtiming  = avp_take_u32(&p);
        s->vp_control        = avp_take_u32(&p);
        s->new_frame_latched = (avp_take_u32(&p) != 0U);
        for (uint32_t i = 0U; i < FT_AVP_LUT_ENTRIES; i++) {
            s->lut[i] = avp_take_u32(&p);
        }
        for (uint32_t i = 0U; i < FT_AVP_UNIV_SEQ_WORDS; i++) {
            s->seq_ram[i] = avp_take_u32(&p);
        }
        if (ver >= FT_AVP_TLV_VERSION) {
            avp_take_am2910(&p, &s->seq);
        }
    }

    card->avp               = avp;
    card->cfg.avp_mask      = mask;
    card->cfg.video_pattern = pattern;
    return IVORY_OK;
}

void ft_avp_get_telemetry(const FtAvpUnit *avp,
                          uint8_t *out_mask, uint8_t *out_pattern,
                          uint32_t *out_field_id, uint32_t *out_scanline_y,
                          uint32_t *out_frame_seq,
                          uint32_t *out_host_w, uint32_t *out_host_h) {
    if (avp == NULL) {
        if (out_mask)       *out_mask       = FT_AVP_MASK_NONE;
        if (out_pattern)    *out_pattern    = FT_VIDEO_PATTERN_BARS;
        if (out_field_id)   *out_field_id   = 0U;
        if (out_scanline_y) *out_scanline_y = 0U;
        if (out_frame_seq)  *out_frame_seq  = 0U;
        if (out_host_w)     *out_host_w     = 0U;
        if (out_host_h)     *out_host_h     = 0U;
        return;
    }
    if (out_mask)       *out_mask       = avp->avp_mask;
    if (out_pattern)    *out_pattern    = avp->video_pattern;
    if (out_field_id)   *out_field_id   = avp->field_id;
    if (out_scanline_y) *out_scanline_y = avp->scanline_y;
    if (out_frame_seq)  *out_frame_seq  = avp->frame_seq;
    if (out_host_w)     *out_host_w     = avp->host_w;
    if (out_host_h)     *out_host_h     = avp->host_h;
}
