/*
 * SPDX-License-Identifier: MIT
 *
 * vme_ivpv.c — XL1200 VMEbus Paravirtual Board (IVPV) — Waves 1B, 2 & 3
 *
 * Pure ISO C11 implementation (CORE_SRCS) of the IVPV VME A32 device
 * specified in docs/genera-pv.md (1 KiB window at default base 0xFE000000):
 *   - Wave 1B: Deterministic guest idle yield (PV_REG_IDLE_YIELD / COUNT)
 *   - Wave 2:  Multi-head uncaptured absolute mouse (PV_REG_MOUSE_XY / BTN)
 *              with VME IRQ4 delivery + IACK vector readback (default 0x60)
 *   - Wave 3:  Bidirectional RPC channel/doorbell/status/DMA descriptors,
 *              host wall-clock UTC time atomic latch, host clipboard MMIO
 *   - VME0 snapshot save/load & hot-reload vme_bus_rebind_ops() parity
 *
 * Zero writable .data/.bss globals; zero OS/POSIX/Win32/SDL/socket headers.
 */

#include "ivory_pv_host.h"

#include <stdlib.h>
#include <string.h>

extern void *vme_bus_find_card_ctx_internal(VmeBus *bus, VmeCardKind kind);

#define IVPV_SNAP_MAGIC   UINT32_C(0x56505649) /* "IVPV" LE */
#define IVPV_SNAP_VERSION UINT32_C(2)
#define IVPV_SNAP_BYTES   104U

typedef struct IvpvCard {
    MerlinBoard       *board;          /* Parent MerlinBoard for pv_idle_yield_us & IRQ */
    uint32_t           base_addr;
    uint32_t           features;
    uint32_t           ctrl;
    uint32_t           irq_status;
    uint32_t           irq_mask;
    uint8_t            irq_vector;     /* Default 0x60; 0x5F forbidden */
    bool               irq_line_asserted; /* VMEbus ROAK latch: cleared on IACK */
    uint8_t            _pad0[2];
    uint32_t           idle_count;     /* 29-bit monotonic counter of guest idle yields */
    uint64_t           mono_us;        /* Fallback monotonic virtual microseconds */
    uint32_t           mono_hi_latch;
    uint32_t           time_sec_hi_latch;
    uint32_t           time_usec_latch;
    uint32_t           time_tz_latch;

    /* Multi-head uncaptured absolute mouse state */
    uint32_t           mouse_xy;       /* <28>in | <27:24>sid | <23:12>y | <11:0>x */
    uint32_t           mouse_btn;      /* <27:16>seq | <10:3>wheel+128 | <2:0>btns */
    int32_t            mouse_wheel;    /* Accumulated signed wheel delta (-127..+127) */
    uint16_t           mouse_seq;      /* 12-bit monotonic event sequence */
    uint8_t            mouse_last_btns;
    uint8_t            _pad1;

    /* Bidirectional RPC channel registers */
    uint32_t           rpc_chan_pma;   /* 32-bit guest VMA (if VMA_MODE) or PMA */
    uint32_t           rpc_dma_pma;
    uint32_t           rpc_dma_len;
    uint32_t           rpc_status_bits;/* Low 8 bits set by host shell */
    uint16_t           rpc_h2g_seq;    /* 12-bit Host->Guest doorbell counter */
    uint16_t           clip_gen;       /* 12-bit host clipboard generation */

    /* Host clipboard MMIO fast-path registers */
    uint32_t           clip_status_bits;
    uint32_t           clip_pma;
    uint32_t           clip_len;

    /* Host shell callbacks (pointers live in host shell, preserved across reload/snapshot) */
    IvpvHostCallbacks  host_cb;
} IvpvCard;

/* ========================================================================== *
 * Little-Endian Snapshot Encoding Helpers                                    *
 * ========================================================================== */

static inline void ivpv_put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static inline void ivpv_put_le64(uint8_t *p, uint64_t v) {
    ivpv_put_le32(p, (uint32_t)(v & UINT64_C(0xFFFFFFFF)));
    ivpv_put_le32(p + 4, (uint32_t)(v >> 32));
}

static inline uint32_t ivpv_get_le32(const uint8_t *p) {
    return ((uint32_t)p[0]) |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static inline uint64_t ivpv_get_le64(const uint8_t *p) {
    return (uint64_t)ivpv_get_le32(p) | ((uint64_t)ivpv_get_le32(p + 4) << 32);
}

/* ========================================================================== *
 * Merlin-II VME IRQ Cache Refresh (Standalone-Link Safe)                     *
 * ========================================================================== */

static bool ivpv_irq_asserted(const IvpvCard *card) {
    if (card == NULL) {
        return false;
    }
    return card->irq_line_asserted &&
           ((card->ctrl & (PV_CTRL_ENABLE | PV_CTRL_IRQ_EN)) ==
            (PV_CTRL_ENABLE | PV_CTRL_IRQ_EN)) &&
           ((card->irq_status & card->irq_mask) != 0U);
}

static void ivpv_refresh_irq(IvpvCard *card) {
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

static void ivpv_signal_irq_bits(IvpvCard *card, uint32_t new_bits) {
    uint32_t masked = new_bits & PV_IRQ_MASK_ALL;
    if (card == NULL || masked == 0U) {
        return;
    }
    card->irq_status |= masked;
    if (((card->ctrl & (PV_CTRL_ENABLE | PV_CTRL_IRQ_EN)) ==
         (PV_CTRL_ENABLE | PV_CTRL_IRQ_EN)) &&
        ((card->irq_status & card->irq_mask) != 0U)) {
        card->irq_line_asserted = true;
    }
    ivpv_refresh_irq(card);
}

static uint32_t ivpv_pack_mouse_btn(uint8_t buttons, int32_t wheel, uint16_t seq) {
    int32_t w = wheel;
    if (w < -127) {
        w = -127;
    } else if (w > 127) {
        w = 127;
    }
    uint32_t w_enc = (uint32_t)(w + PV_MOUSE_WHEEL_BIAS) & 0xFFU;
    return (((uint32_t)(seq & 0x0FFFU)) << PV_MOUSE_SEQ_SHIFT) |
           (w_enc << PV_MOUSE_WHEEL_SHIFT) |
           ((uint32_t)buttons & PV_MOUSE_BTN_MASK);
}

/* ========================================================================== *
 * Register Read / Write Dispatch                                             *
 * ========================================================================== */

static uint32_t ivpv_read_reg32(IvpvCard *card, uint32_t reg_off, bool side_effects) {
    switch (reg_off) {
    case PV_REG_MAGIC:
        return IVPV_MAGIC;
    case PV_REG_VERSION:
        return IVPV_VERSION;
    case PV_REG_FEATURES:
        return card->features & UINT32_C(0x1FFFFFFF);
    case PV_REG_CTRL:
        return card->ctrl & PV_CTRL_MASK;
    case PV_REG_IRQ_STATUS:
        return card->irq_status & PV_IRQ_MASK_ALL;
    case PV_REG_IRQ_MASK:
        return card->irq_mask & PV_IRQ_MASK_ALL;
    case PV_REG_IRQ_VECTOR:
        return (uint32_t)card->irq_vector;
    case PV_REG_HOST_MONO_LO: {
        uint64_t now_us = (card->host_cb.read_host_mono_us != NULL)
                              ? card->host_cb.read_host_mono_us(card->host_cb.ctx)
                              : card->mono_us;
        if (side_effects) {
            card->mono_hi_latch = (uint32_t)((now_us >> 28) & UINT64_C(0x0FFFFFFF));
        }
        return (uint32_t)(now_us & UINT64_C(0x0FFFFFFF));
    }
    case PV_REG_HOST_MONO_HI:
        return card->mono_hi_latch & UINT32_C(0x0FFFFFFF);
    case PV_REG_HOST_TIME_SEC_LO: {
        uint64_t sec = 0U;
        uint32_t nsec = 0U;
        int32_t tz_min = 0;
        bool valid = false;
        if (card->host_cb.read_host_wall_time != NULL) {
            valid = card->host_cb.read_host_wall_time(card->host_cb.ctx, &sec, &nsec, &tz_min);
        }
        if (side_effects) {
            card->time_sec_hi_latch = (uint32_t)((sec >> 28) & UINT64_C(0x0FFFFFFF));
            uint32_t usec = nsec / 1000U;
            if (usec > 999999U) {
                usec = 999999U;
            }
            card->time_usec_latch = usec;
            int32_t biased = tz_min + PV_TIME_TZ_BIAS;
            if (biased < 0) {
                biased = 0;
            } else if (biased > 1440) {
                biased = 1440;
            }
            card->time_tz_latch = ((uint32_t)biased & 0x0FFFU) |
                                  (valid ? PV_TIME_TZ_VALID_BIT : 0U);
        }
        return (uint32_t)(sec & UINT64_C(0x0FFFFFFF));
    }
    case PV_REG_HOST_TIME_SEC_HI:
        return card->time_sec_hi_latch & UINT32_C(0x0FFFFFFF);
    case PV_REG_HOST_TIME_USEC:
        return card->time_usec_latch & UINT32_C(0x000FFFFF);
    case PV_REG_HOST_TIME_TZ:
        return card->time_tz_latch & UINT32_C(0x00010FFF);
    case PV_REG_IDLE_COUNT:
        return card->idle_count & UINT32_C(0x1FFFFFFF);
    case PV_REG_MOUSE_XY:
        return card->mouse_xy & UINT32_C(0x1FFFFFFF);
    case PV_REG_MOUSE_BTN: {
        uint32_t val = card->mouse_btn & UINT32_C(0x0FFFFFFF);
        if (side_effects && card->mouse_wheel != 0) {
            card->mouse_wheel = 0;
            card->mouse_btn = ivpv_pack_mouse_btn(card->mouse_last_btns, 0, card->mouse_seq);
        }
        return val;
    }
    case PV_REG_RPC_CHAN_PMA:
        return card->rpc_chan_pma;
    case PV_REG_RPC_STATUS:
        return (((uint32_t)(card->rpc_h2g_seq & 0x0FFFU)) << PV_RPC_STATUS_SEQ_SHIFT) |
               (PV_RPC_PROTO_VERSION << PV_RPC_STATUS_VER_SHIFT) |
               (card->rpc_status_bits & 0xFFU);
    case PV_REG_RPC_DMA_PMA:
        return card->rpc_dma_pma;
    case PV_REG_RPC_DMA_LEN:
        return card->rpc_dma_len & UINT32_C(0x00FFFFFF);
    case PV_REG_CLIP_STATUS:
        return (((uint32_t)(card->clip_gen & 0x0FFFU)) << PV_CLIP_STATUS_GEN_SHIFT) |
               (card->clip_status_bits & 0xFFU);
    case PV_REG_CLIP_PMA:
        return card->clip_pma;
    case PV_REG_CLIP_LEN:
        return card->clip_len & UINT32_C(0x0001FFFF);
    default:
        return 0U;
    }
}

static void ivpv_write_reg32(IvpvCard *card, uint32_t reg_off, uint32_t wval) {
    switch (reg_off) {
    case PV_REG_CTRL:
        card->ctrl = wval & PV_CTRL_MASK;
        if (card->ctrl == 0U) {
            card->irq_status = 0U;
            card->irq_line_asserted = false;
            if (card->board != NULL) {
                card->board->pv_idle_yield_us = 0U;
            }
        } else if (((card->ctrl & (PV_CTRL_ENABLE | PV_CTRL_IRQ_EN)) ==
                    (PV_CTRL_ENABLE | PV_CTRL_IRQ_EN)) &&
                   ((card->irq_status & card->irq_mask) != 0U)) {
            card->irq_line_asserted = true;
        }
        ivpv_refresh_irq(card);
        if (card->host_cb.on_ctrl_change != NULL) {
            card->host_cb.on_ctrl_change(card->host_cb.ctx, card->ctrl);
        }
        break;
    case PV_REG_IRQ_STATUS:
        card->irq_status &= ~(wval & PV_IRQ_MASK_ALL); /* RW1C */
        /* Re-arm ROAK line if any other unmasked IRQ source remains pending */
        if (((card->ctrl & (PV_CTRL_ENABLE | PV_CTRL_IRQ_EN)) ==
             (PV_CTRL_ENABLE | PV_CTRL_IRQ_EN)) &&
            ((card->irq_status & card->irq_mask) != 0U)) {
            card->irq_line_asserted = true;
        } else {
            card->irq_line_asserted = false;
        }
        ivpv_refresh_irq(card);
        break;
    case PV_REG_IRQ_MASK:
        card->irq_mask = wval & PV_IRQ_MASK_ALL;
        if (((card->ctrl & (PV_CTRL_ENABLE | PV_CTRL_IRQ_EN)) ==
             (PV_CTRL_ENABLE | PV_CTRL_IRQ_EN)) &&
            ((card->irq_status & card->irq_mask) != 0U)) {
            card->irq_line_asserted = true;
        } else if ((card->irq_status & card->irq_mask) == 0U) {
            card->irq_line_asserted = false;
        }
        ivpv_refresh_irq(card);
        break;
    case PV_REG_IRQ_VECTOR: {
        uint8_t vec = (uint8_t)(wval & 0xFFU);
        if (vec != (uint8_t)VME_RESERVED_SLAVE_VECTOR) {
            card->irq_vector = vec;
        }
        break;
    }
    case PV_REG_IDLE_YIELD: {
        uint32_t clamped = wval;
        if (clamped < IVPV_IDLE_MIN_US) {
            clamped = IVPV_IDLE_MIN_US;
        } else if (clamped > IVPV_IDLE_MAX_US) {
            clamped = IVPV_IDLE_MAX_US;
        }
        if (card->board != NULL) {
            card->board->pv_idle_yield_us = clamped;
        }
        card->idle_count = (card->idle_count + 1U) & UINT32_C(0x1FFFFFFF);
        break;
    }
    case PV_REG_RPC_CHAN_PMA:
        card->rpc_chan_pma = wval;
        if (wval == 0U) {
            card->rpc_status_bits &= ~PV_RPC_STATUS_CHAN_VALID;
        }
        if (card->host_cb.on_rpc_chan_pma != NULL) {
            card->host_cb.on_rpc_chan_pma(card->host_cb.ctx, wval);
        }
        break;
    case PV_REG_RPC_DOORBELL: {
        uint32_t bits = wval & UINT32_C(0x0F);
        if (bits != 0U && card->host_cb.on_rpc_doorbell != NULL) {
            card->host_cb.on_rpc_doorbell(card->host_cb.ctx, bits);
        }
        break;
    }
    case PV_REG_RPC_DMA_PMA:
        card->rpc_dma_pma = wval;
        break;
    case PV_REG_RPC_DMA_LEN:
        card->rpc_dma_len = wval & UINT32_C(0x00FFFFFF);
        break;
    case PV_REG_CLIP_CTRL: {
        uint32_t op_word = wval & UINT32_C(0x1F);
        card->clip_status_bits &= ~(PV_CLIP_STATUS_DONE | PV_CLIP_STATUS_ERROR);
        if (card->host_cb.on_clip_op != NULL) {
            card->host_cb.on_clip_op(card->host_cb.ctx, op_word,
                                     card->clip_pma, card->clip_len);
        } else {
            card->clip_status_bits |= (PV_CLIP_STATUS_DONE | PV_CLIP_STATUS_ERROR);
        }
        break;
    }
    case PV_REG_CLIP_PMA:
        card->clip_pma = wval;
        break;
    case PV_REG_CLIP_LEN:
        card->clip_len = (wval > PV_CLIP_MAX_BYTES) ? PV_CLIP_MAX_BYTES : wval;
        break;
    default:
        break;
    }
}

/* ========================================================================== *
 * VmeDeviceOps Implementation                                                *
 * ========================================================================== */

static bool ivpv_read(void *ctx, uint32_t vme_addr, uint8_t size,
                      uint8_t amod, uint32_t *out) {
    (void)amod;
    IvpvCard *card = (IvpvCard *)ctx;
    if (card == NULL || out == NULL || vme_addr < card->base_addr) {
        return false;
    }
    if (size != 1U && size != 2U && size != 4U) {
        return false;
    }

    uint32_t off = vme_addr - card->base_addr;
    if ((uint64_t)off + (uint64_t)size > (uint64_t)VME_IVPV_WINDOW_SIZE) {
        return false;
    }

    uint32_t reg_off = off & ~UINT32_C(3);
    uint32_t lane    = off & 3U;
    if (lane + (uint32_t)size > 4U) {
        return false;
    }

    uint32_t word  = ivpv_read_reg32(card, reg_off, true);
    uint32_t shift = 8U * (4U - (uint32_t)size - lane);
    uint32_t mask  = (size == 4U) ? UINT32_C(0xFFFFFFFF)
                                  : ((UINT32_C(1) << ((uint32_t)size * 8U)) - 1U);
    *out = (word >> shift) & mask;
    return true;
}

static bool ivpv_write(void *ctx, uint32_t vme_addr, uint8_t size,
                       uint8_t amod, uint32_t val) {
    (void)amod;
    IvpvCard *card = (IvpvCard *)ctx;
    if (card == NULL || vme_addr < card->base_addr) {
        return false;
    }
    if (size != 1U && size != 2U && size != 4U) {
        return false;
    }

    uint32_t off = vme_addr - card->base_addr;
    if ((uint64_t)off + (uint64_t)size > (uint64_t)VME_IVPV_WINDOW_SIZE) {
        return false;
    }

    uint32_t reg_off = off & ~UINT32_C(3);
    uint32_t lane    = off & 3U;
    if (lane + (uint32_t)size > 4U) {
        return false;
    }

    uint32_t wval = val;
    if (size < 4U) {
        uint32_t shift = 8U * (4U - (uint32_t)size - lane);
        uint32_t mask  = ((UINT32_C(1) << ((uint32_t)size * 8U)) - 1U) << shift;
        bool wo_reg = (reg_off == PV_REG_IRQ_STATUS ||
                       reg_off == PV_REG_IDLE_YIELD ||
                       reg_off == PV_REG_RPC_DOORBELL ||
                       reg_off == PV_REG_CLIP_CTRL);
        uint32_t cur = wo_reg ? 0U : ivpv_read_reg32(card, reg_off, false);
        wval = (cur & ~mask) | ((val << shift) & mask);
    }

    ivpv_write_reg32(card, reg_off, wval);
    return true;
}

static void ivpv_tick(void *ctx, uint64_t delta_us) {
    IvpvCard *card = (IvpvCard *)ctx;
    if (card == NULL || delta_us == 0U) {
        return;
    }
    card->mono_us += delta_us;
}

static void ivpv_reset(void *ctx) {
    IvpvCard *card = (IvpvCard *)ctx;
    if (card == NULL) {
        return;
    }
    card->features          = IVPV_DEFAULT_FEATURES;
    card->ctrl              = 0U;
    card->irq_status        = 0U;
    card->irq_mask          = 0U;
    card->irq_vector        = IVPV_DEFAULT_IRQ_VECTOR;
    card->irq_line_asserted = false;
    card->idle_count        = 0U;
    card->mono_us           = 0U;
    card->mono_hi_latch     = 0U;
    card->time_sec_hi_latch = 0U;
    card->time_usec_latch   = 0U;
    card->time_tz_latch     = (uint32_t)PV_TIME_TZ_BIAS;

    card->mouse_xy          = 0U;
    card->mouse_wheel       = 0;
    card->mouse_seq         = 0U;
    card->mouse_last_btns   = 0U;
    card->mouse_btn         = ivpv_pack_mouse_btn(0U, 0, 0U);

    card->rpc_chan_pma      = 0U;
    card->rpc_dma_pma       = 0U;
    card->rpc_dma_len       = 0U;
    card->rpc_status_bits  &= ~PV_RPC_STATUS_CHAN_VALID;
    card->rpc_h2g_seq       = 0U;

    card->clip_pma          = 0U;
    card->clip_len          = 0U;
    card->clip_status_bits &= PV_CLIP_STATUS_READY;

    if (card->board != NULL) {
        card->board->pv_idle_yield_us = 0U;
    }
    ivpv_refresh_irq(card);
    if (card->host_cb.on_ctrl_change != NULL) {
        card->host_cb.on_ctrl_change(card->host_cb.ctx, 0U);
    }
    if (card->host_cb.on_rpc_chan_pma != NULL) {
        card->host_cb.on_rpc_chan_pma(card->host_cb.ctx, 0U);
    }
}

static void ivpv_destroy(void *ctx) {
    IvpvCard *card = (IvpvCard *)ctx;
    if (card == NULL) {
        return;
    }
    if (card->board != NULL) {
        card->board->pv_idle_yield_us = 0U;
    }
    free(card);
}

static uint8_t ivpv_pending_irq_mask(const void *ctx) {
    const IvpvCard *card = (const IvpvCard *)ctx;
    if (!ivpv_irq_asserted(card)) {
        return 0U;
    }
    return (uint8_t)(1U << (IVPV_IRQ_LEVEL - 1U));
}

static bool ivpv_ack_irq(void *ctx, uint8_t level, uint8_t *out_vector) {
    IvpvCard *card = (IvpvCard *)ctx;
    if (card == NULL || out_vector == NULL || level != IVPV_IRQ_LEVEL) {
        return false;
    }
    if (!ivpv_irq_asserted(card)) {
        return false;
    }
    if (card->irq_vector == (uint8_t)VME_RESERVED_SLAVE_VECTOR) {
        return false;
    }
    /* VMEbus ROAK (Release On Acknowledge): drop IRQ line while keeping irq_status intact */
    card->irq_line_asserted = false;
    *out_vector = card->irq_vector;
    return true;
}

static const VmeDeviceOps k_ivpv_ops = {
    .kind             = VME_CARD_IVPV,
    .name             = "IVPV",
    .read             = ivpv_read,
    .write            = ivpv_write,
    .tick             = ivpv_tick,
    .reset            = ivpv_reset,
    .destroy          = ivpv_destroy,
    .pending_irq_mask = ivpv_pending_irq_mask,
    .ack_irq          = ivpv_ack_irq,
    .get_display_info = NULL,
    .render_rgba      = NULL
};

const VmeDeviceOps *vme_ivpv_get_ops(void) {
    return &k_ivpv_ops;
}

/* ========================================================================== *
 * Public Core API (vme_ivpv_*)                                               *
 * ========================================================================== */

IvoryStatus vme_ivpv_attach(MerlinBoard *board, uint32_t vme_base, uint32_t *out_slot) {
    if (board == NULL || board->vme == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }

    uint32_t base = (vme_base != 0U) ? vme_base : VME_IVPV_DEFAULT_BASE;
    IvpvCard *card = (IvpvCard *)calloc(1U, sizeof(IvpvCard));
    if (card == NULL) {
        return IVORY_ERR_OOM;
    }
    card->board     = board;
    card->base_addr = base;
    ivpv_reset(card);

    IvoryStatus st = vme_bus_register(board->vme, base, VME_IVPV_WINDOW_SIZE,
                                      VME_ASPACE_A32, IVPV_DEFAULT_IRQ_VECTOR,
                                      card, &k_ivpv_ops, out_slot);
    if (st != IVORY_OK) {
        ivpv_destroy(card);
        return st;
    }
    return IVORY_OK;
}

static IvpvCard *ivpv_find_card(const MerlinBoard *board) {
    if (board == NULL || board->vme == NULL) {
        return NULL;
    }
    return (IvpvCard *)vme_bus_find_card_ctx_internal(board->vme, VME_CARD_IVPV);
}

void vme_ivpv_set_callbacks(MerlinBoard *board, const IvpvHostCallbacks *cb) {
    IvpvCard *card = ivpv_find_card(board);
    if (card == NULL) {
        return;
    }
    if (cb != NULL) {
        card->host_cb = *cb;
        if (cb->on_clip_op != NULL) {
            card->clip_status_bits |= PV_CLIP_STATUS_READY;
        } else {
            card->clip_status_bits &= ~PV_CLIP_STATUS_READY;
        }
    } else {
        memset(&card->host_cb, 0, sizeof(card->host_cb));
        card->clip_status_bits &= ~PV_CLIP_STATUS_READY;
    }
}

void vme_ivpv_push_mouse_abs(MerlinBoard *board, uint8_t screen_id,
                             uint16_t x, uint16_t y, bool in_window,
                             uint8_t buttons, int8_t wheel_delta) {
    IvpvCard *card = ivpv_find_card(board);
    if (card == NULL) {
        return;
    }

    uint32_t new_xy = (in_window ? PV_MOUSE_IN_WINDOW_BIT : 0U) |
                      (((uint32_t)(screen_id & 0x0FU)) << PV_MOUSE_SCREEN_SHIFT) |
                      (((uint32_t)(y & 0x0FFFU)) << PV_MOUSE_Y_SHIFT) |
                      ((uint32_t)(x & 0x0FFFU));
    uint8_t new_btns = (uint8_t)(buttons & PV_MOUSE_BTN_MASK);

    bool moved = (new_xy != card->mouse_xy);
    bool btn_changed = (new_btns != card->mouse_last_btns) || (wheel_delta != 0);

    card->mouse_xy = new_xy;
    card->mouse_last_btns = new_btns;
    card->mouse_wheel += (int32_t)wheel_delta;
    if (card->mouse_wheel < -127) {
        card->mouse_wheel = -127;
    } else if (card->mouse_wheel > 127) {
        card->mouse_wheel = 127;
    }
    card->mouse_seq = (uint16_t)((card->mouse_seq + 1U) & 0x0FFFU);
    card->mouse_btn = ivpv_pack_mouse_btn(new_btns, card->mouse_wheel, card->mouse_seq);

    uint32_t irq_bits = 0U;
    if (moved) {
        irq_bits |= PV_IRQ_MOUSE_MOVE;
    }
    if (btn_changed) {
        irq_bits |= PV_IRQ_MOUSE_BTN;
    }
    if (irq_bits != 0U) {
        ivpv_signal_irq_bits(card, irq_bits);
    }
}

void vme_ivpv_raise_irq(MerlinBoard *board, uint32_t irq_bits) {
    IvpvCard *card = ivpv_find_card(board);
    if (card == NULL) {
        return;
    }
    uint32_t masked = irq_bits & PV_IRQ_MASK_ALL;
    if (masked == 0U) {
        return;
    }
    if ((masked & PV_IRQ_RPC_RX) != 0U) {
        card->rpc_h2g_seq = (uint16_t)((card->rpc_h2g_seq + 1U) & 0x0FFFU);
    }
    ivpv_signal_irq_bits(card, masked);
}

void vme_ivpv_set_rpc_status(MerlinBoard *board, uint32_t status_bits) {
    IvpvCard *card = ivpv_find_card(board);
    if (card == NULL) {
        return;
    }
    card->rpc_status_bits = status_bits & 0xFFU;
}

void vme_ivpv_complete_clip_op(MerlinBoard *board, uint32_t actual_len,
                               bool ok, bool bump_seq) {
    IvpvCard *card = ivpv_find_card(board);
    if (card == NULL) {
        return;
    }
    card->clip_len = (actual_len > PV_CLIP_MAX_BYTES) ? PV_CLIP_MAX_BYTES : actual_len;
    card->clip_status_bits |= PV_CLIP_STATUS_DONE;
    if (ok) {
        card->clip_status_bits &= ~PV_CLIP_STATUS_ERROR;
    } else {
        card->clip_status_bits |= PV_CLIP_STATUS_ERROR;
    }
    if (bump_seq) {
        card->clip_gen = (uint16_t)((card->clip_gen + 1U) & 0x0FFFU);
    }
    ivpv_signal_irq_bits(card, PV_IRQ_CLIPBOARD);
}

void vme_ivpv_notify_clip_changed(MerlinBoard *board) {
    IvpvCard *card = ivpv_find_card(board);
    if (card == NULL) {
        return;
    }
    card->clip_gen = (uint16_t)((card->clip_gen + 1U) & 0x0FFFU);
    ivpv_signal_irq_bits(card, PV_IRQ_CLIPBOARD);
}

uint32_t vme_ivpv_get_ctrl(const MerlinBoard *board) {
    const IvpvCard *card = ivpv_find_card(board);
    return (card != NULL) ? (card->ctrl & PV_CTRL_MASK) : 0U;
}

bool vme_ivpv_get_status(const MerlinBoard *board, IvpvStatusSnapshot *out) {
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
    }
    const IvpvCard *card = ivpv_find_card(board);
    if (card == NULL || out == NULL) {
        return false;
    }
    out->present      = true;
    out->base_addr    = card->base_addr;
    out->features     = card->features;
    out->ctrl         = card->ctrl;
    out->irq_status   = card->irq_status;
    out->irq_mask     = card->irq_mask;
    out->irq_vector   = card->irq_vector;
    out->idle_count   = card->idle_count;
    out->mouse_xy     = card->mouse_xy;
    out->mouse_btn    = card->mouse_btn;
    out->rpc_chan_pma = card->rpc_chan_pma;
    out->rpc_status   = (((uint32_t)(card->rpc_h2g_seq & 0x0FFFU)) << PV_RPC_STATUS_SEQ_SHIFT) |
                        (PV_RPC_PROTO_VERSION << PV_RPC_STATUS_VER_SHIFT) |
                        (card->rpc_status_bits & 0xFFU);
    out->clip_status  = (((uint32_t)(card->clip_gen & 0x0FFFU)) << PV_CLIP_STATUS_GEN_SHIFT) |
                        (card->clip_status_bits & 0xFFU);
    out->clip_pma     = card->clip_pma;
    out->clip_len     = card->clip_len;
    return true;
}

/* ========================================================================== *
 * VME0 Snapshot Save / Load (Two-Pass, Zero Cross-DLL Heap Alloc)            *
 * ========================================================================== */

size_t vme_ivpv_save_state(const MerlinBoard *board, uint8_t *buf, size_t cap) {
    const IvpvCard *card = ivpv_find_card(board);
    if (card == NULL) {
        return 0U;
    }
    if (buf == NULL) {
        return IVPV_SNAP_BYTES;
    }
    if (cap < IVPV_SNAP_BYTES) {
        return 0U;
    }

    size_t pos = 0U;
    ivpv_put_le32(buf + pos, IVPV_SNAP_MAGIC);       pos += 4U;
    ivpv_put_le32(buf + pos, IVPV_SNAP_VERSION);     pos += 4U;
    ivpv_put_le32(buf + pos, card->base_addr);       pos += 4U;
    ivpv_put_le32(buf + pos, card->features);        pos += 4U;
    ivpv_put_le32(buf + pos, card->ctrl);            pos += 4U;
    ivpv_put_le32(buf + pos, card->irq_status);      pos += 4U;
    ivpv_put_le32(buf + pos, card->irq_mask);        pos += 4U;
    ivpv_put_le32(buf + pos, (uint32_t)card->irq_vector |
                             (card->irq_line_asserted ? UINT32_C(0x100) : 0U)); pos += 4U;
    ivpv_put_le32(buf + pos, card->idle_count);      pos += 4U;
    ivpv_put_le64(buf + pos, card->mono_us);         pos += 8U;
    ivpv_put_le32(buf + pos, card->mono_hi_latch);   pos += 4U;
    ivpv_put_le32(buf + pos, card->time_sec_hi_latch); pos += 4U;
    ivpv_put_le32(buf + pos, card->time_usec_latch); pos += 4U;
    ivpv_put_le32(buf + pos, card->time_tz_latch);   pos += 4U;
    ivpv_put_le32(buf + pos, card->mouse_xy);        pos += 4U;
    ivpv_put_le32(buf + pos, card->mouse_btn);       pos += 4U;
    ivpv_put_le32(buf + pos, (uint32_t)(card->mouse_wheel + PV_MOUSE_WHEEL_BIAS)); pos += 4U;
    ivpv_put_le32(buf + pos, ((uint32_t)card->mouse_seq << 16) | (uint32_t)card->mouse_last_btns); pos += 4U;
    ivpv_put_le32(buf + pos, card->rpc_chan_pma);    pos += 4U;
    ivpv_put_le32(buf + pos, card->rpc_dma_pma);     pos += 4U;
    ivpv_put_le32(buf + pos, card->rpc_dma_len);     pos += 4U;
    ivpv_put_le32(buf + pos, ((uint32_t)card->rpc_h2g_seq << 16) | (uint32_t)card->clip_gen); pos += 4U;
    ivpv_put_le32(buf + pos, card->clip_pma);        pos += 4U;
    ivpv_put_le32(buf + pos, card->clip_len);        pos += 4U;
    ivpv_put_le32(buf + pos, (card->board != NULL) ? card->board->pv_idle_yield_us : 0U); pos += 4U;
    return pos;
}

IvoryStatus vme_ivpv_load_state(MerlinBoard *board, const uint8_t *buf, size_t len) {
    if (board == NULL || buf == NULL || len < IVPV_SNAP_BYTES) {
        return IVORY_ERR_INVALID_ARG;
    }
    uint32_t magic = ivpv_get_le32(buf + 0U);
    uint32_t ver   = ivpv_get_le32(buf + 4U);
    if (magic != IVPV_SNAP_MAGIC || ver != IVPV_SNAP_VERSION) {
        return IVORY_ERR_BAD_FORMAT;
    }

    uint32_t base_addr = ivpv_get_le32(buf + 8U);
    uint32_t eff_base  = (base_addr != 0U) ? base_addr : VME_IVPV_DEFAULT_BASE;
    IvpvCard *card = ivpv_find_card(board);
    if (card == NULL) {
        IvoryStatus st = vme_ivpv_attach(board, eff_base, NULL);
        if (st != IVORY_OK) {
            return st;
        }
        card = ivpv_find_card(board);
        if (card == NULL) {
            return IVORY_ERR_INVALID_ARG;
        }
    } else if (card->base_addr != eff_base) {
        return IVORY_ERR_INVALID_ARG;
    }

    size_t pos = 12U;
    card->features          = ivpv_get_le32(buf + pos) & UINT32_C(0x1FFFFFFF); pos += 4U;
    card->ctrl              = ivpv_get_le32(buf + pos) & PV_CTRL_MASK;         pos += 4U;
    card->irq_status        = ivpv_get_le32(buf + pos) & PV_IRQ_MASK_ALL;      pos += 4U;
    card->irq_mask          = ivpv_get_le32(buf + pos) & PV_IRQ_MASK_ALL;      pos += 4U;
    uint32_t vec_word       = ivpv_get_le32(buf + pos);                        pos += 4U;
    uint8_t vec             = (uint8_t)(vec_word & 0xFFU);
    card->irq_vector        = (vec == (uint8_t)VME_RESERVED_SLAVE_VECTOR)
                                  ? IVPV_DEFAULT_IRQ_VECTOR
                                  : vec;
    card->irq_line_asserted = ((vec_word & UINT32_C(0x100)) != 0U);
    card->idle_count        = ivpv_get_le32(buf + pos) & UINT32_C(0x1FFFFFFF); pos += 4U;
    card->mono_us           = ivpv_get_le64(buf + pos);                        pos += 8U;
    card->mono_hi_latch     = ivpv_get_le32(buf + pos) & UINT32_C(0x0FFFFFFF); pos += 4U;
    card->time_sec_hi_latch = ivpv_get_le32(buf + pos) & UINT32_C(0x0FFFFFFF); pos += 4U;
    card->time_usec_latch   = ivpv_get_le32(buf + pos) & UINT32_C(0x000FFFFF); pos += 4U;
    card->time_tz_latch     = ivpv_get_le32(buf + pos) & UINT32_C(0x00010FFF); pos += 4U;
    card->mouse_xy          = ivpv_get_le32(buf + pos) & UINT32_C(0x1FFFFFFF); pos += 4U;
    card->mouse_btn         = ivpv_get_le32(buf + pos) & UINT32_C(0x0FFFFFFF); pos += 4U;
    int32_t w_biased        = (int32_t)(ivpv_get_le32(buf + pos) & 0xFFU);     pos += 4U;
    card->mouse_wheel       = w_biased - PV_MOUSE_WHEEL_BIAS;
    uint32_t seq_btns       = ivpv_get_le32(buf + pos);                        pos += 4U;
    card->mouse_seq         = (uint16_t)((seq_btns >> 16) & 0x0FFFU);
    card->mouse_last_btns   = (uint8_t)(seq_btns & PV_MOUSE_BTN_MASK);
    card->rpc_chan_pma      = ivpv_get_le32(buf + pos);                        pos += 4U;
    card->rpc_dma_pma       = ivpv_get_le32(buf + pos);                        pos += 4U;
    card->rpc_dma_len       = ivpv_get_le32(buf + pos) & UINT32_C(0x00FFFFFF); pos += 4U;
    uint32_t seq_gen        = ivpv_get_le32(buf + pos);                        pos += 4U;
    card->rpc_h2g_seq       = (uint16_t)((seq_gen >> 16) & 0x0FFFU);
    card->clip_gen          = (uint16_t)(seq_gen & 0x0FFFU);
    card->clip_pma          = ivpv_get_le32(buf + pos);                        pos += 4U;
    card->clip_len          = ivpv_get_le32(buf + pos);                        pos += 4U;
    if (card->clip_len > PV_CLIP_MAX_BYTES) {
        card->clip_len = PV_CLIP_MAX_BYTES;
    }
    uint32_t yield_us       = ivpv_get_le32(buf + pos);
    if (card->board != NULL) {
        card->board->pv_idle_yield_us = yield_us;
    }

    ivpv_refresh_irq(card);
    if (card->host_cb.on_ctrl_change != NULL) {
        card->host_cb.on_ctrl_change(card->host_cb.ctx, card->ctrl);
    }
    if (card->host_cb.on_rpc_chan_pma != NULL) {
        card->host_cb.on_rpc_chan_pma(card->host_cb.ctx, card->rpc_chan_pma);
    }
    return IVORY_OK;
}
