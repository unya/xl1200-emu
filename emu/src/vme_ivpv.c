/*
 * SPDX-License-Identifier: MIT
 *
 * vme_ivpv.c — XL1200 VMEbus Paravirtual Board (IVPV) — Wave 1B Idle Yield
 *
 * From-scratch C11 implementation of the Wave 1B Idle Yield VME A32 device
 * specified in docs/genera-pv.md (1 KiB window at default base 0x10000000).
 *
 * Zero writable .data/.bss globals; zero OS/SDL headers.
 */

#include "ivory_emu.h"

#include <stdlib.h>
#include <string.h>

typedef struct IvpvCard {
    MerlinBoard *board;         /* Parent MerlinBoard for pv_idle_yield_us hot-path */
    uint32_t     base_addr;
    uint32_t     ctrl;
    uint32_t     irq_status;
    uint32_t     irq_mask;
    uint8_t      irq_vector;    /* Default 0x60; 0x5F forbidden */
    uint8_t      _pad[3];
    uint32_t     idle_count;    /* 29-bit monotonic counter of guest idle yields */
    uint64_t     mono_us;       /* Monotonic virtual microsecond counter */
    uint32_t     mono_hi_latch;
    uint32_t     _pad2;
} IvpvCard;

static uint32_t ivpv_read_reg32(IvpvCard *card, uint32_t reg_off) {
    switch (reg_off) {
    case PV_REG_MAGIC:
        return IVPV_MAGIC;
    case PV_REG_VERSION:
        return IVPV_VERSION;
    case PV_REG_FEATURES:
        return PV_FEAT_IDLE_YIELD;
    case PV_REG_CTRL:
        return card->ctrl;
    case PV_REG_IRQ_STATUS:
        return card->irq_status;
    case PV_REG_IRQ_MASK:
        return card->irq_mask;
    case PV_REG_IRQ_VECTOR:
        return (uint32_t)card->irq_vector;
    case PV_REG_HOST_MONO_LO:
        card->mono_hi_latch = (uint32_t)((card->mono_us >> 28) & UINT64_C(0x0FFFFFFF));
        return (uint32_t)(card->mono_us & UINT64_C(0x0FFFFFFF));
    case PV_REG_HOST_MONO_HI:
        return card->mono_hi_latch;
    case PV_REG_IDLE_COUNT:
        return card->idle_count;
    default:
        return 0U;
    }
}

static void ivpv_write_reg32(IvpvCard *card, uint32_t reg_off, uint32_t wval) {
    switch (reg_off) {
    case PV_REG_CTRL:
        card->ctrl = wval & UINT32_C(0x1F);
        if (card->ctrl == 0U) {
            card->irq_status = 0U;
            if (card->board != NULL) {
                card->board->pv_idle_yield_us = 0U;
            }
        }
        break;
    case PV_REG_IRQ_STATUS:
        card->irq_status &= ~wval; /* RW1C */
        break;
    case PV_REG_IRQ_MASK:
        card->irq_mask = wval & UINT32_C(0x0F);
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
    default:
        break;
    }
}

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

    uint32_t word  = ivpv_read_reg32(card, reg_off);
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
        uint32_t cur   = (reg_off == PV_REG_IRQ_STATUS || reg_off == PV_REG_IDLE_YIELD)
                             ? 0U
                             : ivpv_read_reg32(card, reg_off);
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
    card->ctrl          = 0U;
    card->irq_status    = 0U;
    card->irq_mask      = 0U;
    card->irq_vector    = IVPV_DEFAULT_IRQ_VECTOR;
    card->idle_count    = 0U;
    card->mono_us       = 0U;
    card->mono_hi_latch = 0U;
    if (card->board != NULL) {
        card->board->pv_idle_yield_us = 0U;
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

static const VmeDeviceOps k_ivpv_ops = {
    .kind             = VME_CARD_IVPV,
    .name             = "IVPV",
    .read             = ivpv_read,
    .write            = ivpv_write,
    .tick             = ivpv_tick,
    .reset            = ivpv_reset,
    .destroy          = ivpv_destroy,
    .pending_irq_mask = NULL,
    .ack_irq          = NULL,
    .get_display_info = NULL,
    .render_rgba      = NULL
};

const VmeDeviceOps *vme_ivpv_get_ops(void) {
    return &k_ivpv_ops;
}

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
