/*
 * SPDX-License-Identifier: MIT
 *
 * vme_bus.c — Merlin-II VMEbus & Cypress VIC068 Bridge
 *
 * From-scratch C11 implementation documented from:
 *   - docs/vme-bus-plan.md
 *   - docs/hardware-reference/04-merlin-ii-core-and-vmebus.md
 *   - genera-original/sys.sct/i-sys/{vme-defs.lisp,vme-bus.lisp,
 *     interrupts.lisp,io-register-definitions.lisp}
 *   - Cypress VIC068A / VAC068A User's Guide
 *
 * Zero writable .data/.bss globals; zero OS/SDL headers.
 */

#include "ivory_emu.h"
#include "ivory_framethrower.h"
#include "ivory_pv_host.h"

#include <stdlib.h>
#include <string.h>

/* VIC068 internal register indices (0x88000200 + idx) */
#define VIC_REG_VME_ICR1 0x01U
#define VIC_REG_VME_ICR7 0x07U
#define VIC_REG_LIVBR    0x15U
#define VIC_REG_AMOD     0x2DU
#define VIC_REG_BESR     0x2EU

#define VIC_ICR_MASK_BIT UINT8_C(0x80) /* Active-low enable: 0 = enabled, 1 = masked */
#define VIC_AMOD_DEFAULT UINT8_C(0x09) /* A32 non-privileged data access */

struct VmeBus {
    VmeSlot   slots[VME_MAX_DEVICES];
    uint32_t  slave_trigger;
    uint32_t  direct_am;
    uint32_t  polled_data;
    uint32_t  polled_write_addr;
    uint32_t  polled_read_addr;
    uint32_t  polled_am;
    uint8_t   vic_regs[0x100];
    bool      irq_hp;
    bool      irq_lp;
    uint8_t   irq_slot_mask;  /* Bitmask of occupied slots with ops->pending_irq_mask != NULL */
    uint8_t   tick_slot_mask; /* Bitmask of occupied slots with ops->tick != NULL */
    bool      slave_irq_pending; /* Merlin-II VME slave trigger IRQ (reserved vector #x5F) */
    uint32_t *slave_buf;      /* 256K x 32-bit (1 MiB) Merlin-II VME slave buffer */
    uintptr_t core_cookie;
};

/* ========================================================================== *
 * 1. Merlin-II 32-Bit VMEbus Shuffle Engine (vme-defs.lisp:423-426)          *
 * ========================================================================== */

uint32_t vme_bus_shuffle32(uint32_t val, uint32_t mode) {
    switch (mode & 3U) {
    case VME_SHUFFLE_NONE:
        return val;

    case VME_SHUFFLE_BYTES:
        return ((val & UINT32_C(0x000000FF)) << 24) |
               ((val & UINT32_C(0x0000FF00)) << 8)  |
               ((val & UINT32_C(0x00FF0000)) >> 8)  |
               ((val & UINT32_C(0xFF000000)) >> 24);

    case VME_SHUFFLE_NIBBLES: {
        uint32_t bs = ((val & UINT32_C(0x000000FF)) << 24) |
                      ((val & UINT32_C(0x0000FF00)) << 8)  |
                      ((val & UINT32_C(0x00FF0000)) >> 8)  |
                      ((val & UINT32_C(0xFF000000)) >> 24);
        return ((bs & UINT32_C(0x0F0F0F0F)) << 4) |
               ((bs >> 4) & UINT32_C(0x0F0F0F0F));
    }

    case VME_SHUFFLE_BITS: {
        uint32_t x = val;
        x = ((x & UINT32_C(0x55555555)) << 1) | ((x >> 1) & UINT32_C(0x55555555));
        x = ((x & UINT32_C(0x33333333)) << 2) | ((x >> 2) & UINT32_C(0x33333333));
        x = ((x & UINT32_C(0x0F0F0F0F)) << 4) | ((x >> 4) & UINT32_C(0x0F0F0F0F));
        x = ((x & UINT32_C(0x00FF00FF)) << 8) | ((x >> 8) & UINT32_C(0x00FF00FF));
        return (x << 16) | (x >> 16);
    }

    default:
        return val;
    }
}

/* ========================================================================== *
 * 2. Address Space & Slot Matching Helpers                                   *
 * ========================================================================== */

static uint8_t vme_amod_to_aspace(uint8_t amod) {
    uint8_t hi = (uint8_t)(amod & 0x30U);
    if (hi == 0x20U) {
        return VME_ASPACE_A16;
    }
    if (hi == 0x30U) {
        return VME_ASPACE_A24;
    }
    return VME_ASPACE_A32;
}

static uint8_t vme_direct_amod(const VmeBus *bus) {
    uint32_t asiz = (bus->direct_am >> 2) & 3U;
    uint32_t fc   = (bus->direct_am >> 4) & 3U;
    switch (asiz) {
    case 1U:
        return (uint8_t)((fc << 1) | 0x09U); /* A32 */
    case 2U:
        return (uint8_t)((fc << 1) | 0x29U); /* A16 */
    case 3U:
        return (uint8_t)((fc << 1) | 0x39U); /* A24 */
    case 0U:
    default: {
        uint8_t vic_amod = (uint8_t)(bus->vic_regs[VIC_REG_AMOD] & 0x3FU);
        return (vic_amod != 0U) ? vic_amod : VIC_AMOD_DEFAULT;
    }
    }
}

static uint32_t vme_mask_addr_for_aspace(uint32_t addr, uint8_t aspace) {
    if (aspace == VME_ASPACE_A16) {
        return addr & UINT32_C(0x0000FFFF);
    }
    if (aspace == VME_ASPACE_A24) {
        return addr & UINT32_C(0x00FFFFFF);
    }
    return addr;
}

static const VmeSlot *vme_find_slot_const(const VmeBus *bus, uint32_t vme_addr,
                                          uint8_t size, uint8_t amod,
                                          uint32_t *out_eff_addr) {
    uint8_t aspace = vme_amod_to_aspace(amod);
    uint32_t eff_addr = vme_mask_addr_for_aspace(vme_addr, aspace);
    uint64_t req_start = (uint64_t)eff_addr;
    uint64_t req_end   = req_start + (uint64_t)size;

    for (uint32_t i = 0U; i < VME_MAX_DEVICES; i++) {
        const VmeSlot *slot = &bus->slots[i];
        if (!slot->occupied || slot->ops == NULL) {
            continue;
        }
        uint8_t slot_mask = (slot->addr_space_mask != 0U)
                                ? slot->addr_space_mask
                                : VME_ASPACE_ANY;
        if ((slot_mask & aspace) == 0U) {
            continue;
        }
        uint64_t slot_start = (uint64_t)slot->base_addr;
        uint64_t slot_end   = slot_start + (uint64_t)slot->size_bytes;
        if (req_start >= slot_start && req_end <= slot_end) {
            if (out_eff_addr != NULL) {
                *out_eff_addr = eff_addr;
            }
            return slot;
        }
    }
    return NULL;
}

static const VmeDeviceOps *vme_lookup_builtin_ops(VmeCardKind kind) {
    switch (kind) {
    case VME_CARD_IVPV:
        return vme_ivpv_get_ops();
    case VME_CARD_UNIVISION:
        return vme_univision_get_ops();
    case VME_CARD_FRAMETHROWER:
        return vme_framethrower_get_ops();
    case VME_CARD_IVFB:
        return vme_ivfb_get_ops();
    case VME_CARD_NONE:
    default:
        return NULL;
    }
}

void *vme_bus_find_card_ctx_internal(VmeBus *bus, VmeCardKind kind) {
    if (bus == NULL) {
        return NULL;
    }
    for (uint32_t i = 0U; i < VME_MAX_DEVICES; i++) {
        if (bus->slots[i].occupied && bus->slots[i].kind == kind) {
            return bus->slots[i].ctx;
        }
    }
    return NULL;
}

static void vme_copy_slot_name(char dst[32], const char *src, VmeCardKind kind) {
    const char *label = src;
    if (label == NULL || label[0] == '\0') {
        switch (kind) {
        case VME_CARD_IVPV:
            label = "IVPV";
            break;
        case VME_CARD_UNIVISION:
            label = "Univision UDC-3400";
            break;
        case VME_CARD_FRAMETHROWER:
            label = "FrameThrower";
            break;
        case VME_CARD_IVFB:
            label = "IVFB";
            break;
        case VME_CARD_NONE:
        default:
            label = "VME Card";
            break;
        }
    }
    size_t len = strlen(label);
    if (len >= 32U) {
        len = 31U;
    }
    memcpy(dst, label, len);
    dst[len] = '\0';
}

/* ========================================================================== *
 * 3. Lifecycle & Device Registry                                             *
 * ========================================================================== */

static void vme_reset_registers(VmeBus *bus) {
    bus->slave_trigger     = 0U;
    bus->direct_am         = 0U;
    bus->polled_data       = 0U;
    bus->polled_write_addr = 0U;
    bus->polled_read_addr  = 0U;
    bus->polled_am         = 0U;
    memset(bus->vic_regs, 0, sizeof(bus->vic_regs));

    /* VIC068A power-on defaults: VME IRQ1..7 masked (bit 7 = 1), AMOD = 0x09 */
    for (uint32_t lvl = VIC_REG_VME_ICR1; lvl <= VIC_REG_VME_ICR7; lvl++) {
        bus->vic_regs[lvl] = VIC_ICR_MASK_BIT;
    }
    bus->vic_regs[VIC_REG_AMOD] = VIC_AMOD_DEFAULT;
    bus->irq_hp = false;
    bus->irq_lp = false;
    bus->slave_irq_pending = false;
}

VmeBus *vme_bus_create(void) {
    VmeBus *bus = (VmeBus *)calloc(1U, sizeof(VmeBus));
    if (bus == NULL) {
        return NULL;
    }
    bus->slave_buf = (uint32_t *)calloc(MERLIN_VME_SLAVE_BUF_WORDS, sizeof(uint32_t));
    if (bus->slave_buf == NULL) {
        free(bus);
        return NULL;
    }
    bus->core_cookie = (uintptr_t)&vme_bus_rebind_ops;
    vme_reset_registers(bus);
    return bus;
}

void vme_bus_destroy(VmeBus *bus) {
    if (bus == NULL) {
        return;
    }
    for (uint32_t i = 0U; i < VME_MAX_DEVICES; i++) {
        VmeSlot *slot = &bus->slots[i];
        if (slot->occupied) {
            if (slot->ops != NULL && slot->ops->destroy != NULL) {
                slot->ops->destroy(slot->ctx);
            }
            memset(slot, 0, sizeof(*slot));
        }
    }
    bus->irq_slot_mask = 0U;
    bus->tick_slot_mask = 0U;
    free(bus->slave_buf);
    bus->slave_buf = NULL;
    free(bus);
}

void vme_bus_reset(VmeBus *bus) {
    if (bus == NULL) {
        return;
    }
    vme_reset_registers(bus);
    if (bus->slave_buf != NULL) {
        memset(bus->slave_buf, 0, (size_t)MERLIN_VME_SLAVE_BUF_WORDS * sizeof(uint32_t));
    }
    for (uint32_t i = 0U; i < VME_MAX_DEVICES; i++) {
        VmeSlot *slot = &bus->slots[i];
        if (slot->occupied && slot->ops != NULL && slot->ops->reset != NULL) {
            slot->ops->reset(slot->ctx);
        }
    }
}

IvoryStatus vme_bus_register(VmeBus *bus, uint32_t base_addr, uint32_t size_bytes,
                             uint8_t addr_space_mask, uint8_t irq_vector,
                             void *ctx, const VmeDeviceOps *ops, uint32_t *out_slot) {
    if (bus == NULL || ops == NULL || size_bytes == 0U) {
        return IVORY_ERR_INVALID_ARG;
    }
    if (irq_vector == (uint8_t)VME_RESERVED_SLAVE_VECTOR) {
        return IVORY_ERR_INVALID_ARG;
    }

    uint64_t new_start = (uint64_t)base_addr;
    uint64_t new_end   = new_start + (uint64_t)size_bytes;
    if (new_end > (UINT64_C(1) << 32)) {
        return IVORY_ERR_INVALID_ARG;
    }

    uint8_t eff_mask = (addr_space_mask != 0U) ? addr_space_mask : VME_ASPACE_A32;
    uint32_t free_idx = VME_MAX_DEVICES;

    for (uint32_t i = 0U; i < VME_MAX_DEVICES; i++) {
        const VmeSlot *slot = &bus->slots[i];
        if (!slot->occupied) {
            if (free_idx == VME_MAX_DEVICES) {
                free_idx = i;
            }
            continue;
        }
        uint8_t slot_mask = (slot->addr_space_mask != 0U)
                                ? slot->addr_space_mask
                                : VME_ASPACE_A32;
        if ((slot_mask & eff_mask) == 0U) {
            continue;
        }
        uint64_t slot_start = (uint64_t)slot->base_addr;
        uint64_t slot_end   = slot_start + (uint64_t)slot->size_bytes;
        if (new_start < slot_end && slot_start < new_end) {
            return IVORY_ERR_INVALID_ARG;
        }
    }

    if (free_idx >= VME_MAX_DEVICES) {
        return IVORY_ERR_INVALID_ARG;
    }

    VmeSlot *dst = &bus->slots[free_idx];
    memset(dst, 0, sizeof(*dst));
    dst->occupied        = true;
    dst->kind            = ops->kind;
    dst->base_addr       = base_addr;
    dst->size_bytes      = size_bytes;
    dst->addr_space_mask = eff_mask;
    dst->irq_vector      = irq_vector;
    dst->ctx             = ctx;
    dst->ops             = ops;
    vme_copy_slot_name(dst->name, ops->name, ops->kind);

    uint8_t slot_bit = (uint8_t)(1U << free_idx);
    if (ops->pending_irq_mask != NULL) {
        bus->irq_slot_mask |= slot_bit;
    } else {
        bus->irq_slot_mask &= (uint8_t)~slot_bit;
    }
    if (ops->tick != NULL) {
        bus->tick_slot_mask |= slot_bit;
    } else {
        bus->tick_slot_mask &= (uint8_t)~slot_bit;
    }

    if (out_slot != NULL) {
        *out_slot = free_idx;
    }
    return IVORY_OK;
}

IvoryStatus vme_bus_unregister(VmeBus *bus, uint32_t slot_index) {
    if (bus == NULL || slot_index >= VME_MAX_DEVICES) {
        return IVORY_ERR_INVALID_ARG;
    }
    VmeSlot *slot = &bus->slots[slot_index];
    if (!slot->occupied) {
        return IVORY_ERR_INVALID_ARG;
    }
    if (slot->ops != NULL && slot->ops->destroy != NULL) {
        slot->ops->destroy(slot->ctx);
    }
    memset(slot, 0, sizeof(*slot));
    uint8_t slot_bit = (uint8_t)(1U << slot_index);
    bus->irq_slot_mask &= (uint8_t)~slot_bit;
    bus->tick_slot_mask &= (uint8_t)~slot_bit;
    return IVORY_OK;
}

uint32_t vme_bus_slot_count(const VmeBus *bus) {
    if (bus == NULL) {
        return 0U;
    }
    uint32_t count = 0U;
    for (uint32_t i = 0U; i < VME_MAX_DEVICES; i++) {
        if (bus->slots[i].occupied) {
            count++;
        }
    }
    return count;
}

bool vme_bus_get_slot_info(const VmeBus *bus, uint32_t slot_index, VmeSlotInfo *out) {
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
        out->slot_index = slot_index;
    }
    if (bus == NULL || out == NULL || slot_index >= VME_MAX_DEVICES) {
        return false;
    }
    const VmeSlot *slot = &bus->slots[slot_index];
    if (!slot->occupied) {
        return false;
    }
    out->slot_index      = slot_index;
    out->occupied        = true;
    out->kind            = slot->kind;
    out->base_addr       = slot->base_addr;
    out->size_bytes      = slot->size_bytes;
    out->addr_space_mask = slot->addr_space_mask;
    out->irq_vector      = slot->irq_vector;
    if (slot->ops != NULL && slot->ops->pending_irq_mask != NULL) {
        out->pending_irq_mask = (uint8_t)(slot->ops->pending_irq_mask(slot->ctx) & 0x7FU);
    }
    memcpy(out->name, slot->name, sizeof(out->name));
    out->name[sizeof(out->name) - 1U] = '\0';
    return true;
}

bool vme_bus_get_display_info(const VmeBus *bus, uint32_t slot_index,
                              uint32_t head_idx, VmeDisplayInfo *out) {
    if (bus == NULL || out == NULL || slot_index >= VME_MAX_DEVICES) {
        return false;
    }
    const VmeSlot *slot = &bus->slots[slot_index];
    if (!slot->occupied || slot->ops == NULL || slot->ops->get_display_info == NULL) {
        return false;
    }
    return slot->ops->get_display_info(slot->ctx, head_idx, out);
}

bool vme_bus_render_rgba(const VmeBus *bus, uint32_t slot_index, uint32_t head_idx,
                         uint32_t *rgba_out, uint32_t max_pixels) {
    if (bus == NULL || rgba_out == NULL || slot_index >= VME_MAX_DEVICES) {
        return false;
    }
    const VmeSlot *slot = &bus->slots[slot_index];
    if (!slot->occupied || slot->ops == NULL || slot->ops->render_rgba == NULL) {
        return false;
    }
    return slot->ops->render_rgba(slot->ctx, head_idx, rgba_out, max_pixels);
}

void vme_bus_tick(VmeBus *bus, uint64_t delta_us) {
    if (bus == NULL || delta_us == 0U || bus->tick_slot_mask == 0U) {
        return;
    }
    uint8_t mask = bus->tick_slot_mask;
    for (uint32_t i = 0U; mask != 0U; i++, mask >>= 1) {
        if ((mask & 1U) == 0U) {
            continue;
        }
        VmeSlot *slot = &bus->slots[i];
        if (slot->occupied && slot->ops != NULL && slot->ops->tick != NULL) {
            slot->ops->tick(slot->ctx, delta_us);
        }
    }
}

void vme_bus_rebind_ops(VmeBus *bus) {
    if (bus == NULL) {
        return;
    }
    bus->core_cookie = (uintptr_t)&vme_bus_rebind_ops;
    uint8_t irq_mask = 0U;
    uint8_t tick_mask = 0U;
    /* Pass 1: rebind every slot->ops pointer and rebuild IRQ/tick masks BEFORE
     * calling any on_rebind hook (an on_rebind hook may refresh bus-wide IRQs
     * and dereference sibling slots' ops pointers). */
    for (uint32_t i = 0U; i < VME_MAX_DEVICES; i++) {
        VmeSlot *slot = &bus->slots[i];
        if (!slot->occupied) {
            continue;
        }
        const VmeDeviceOps *builtin = vme_lookup_builtin_ops(slot->kind);
        if (builtin != NULL) {
            slot->ops = builtin;
        }
        if (slot->ops != NULL) {
            uint8_t slot_bit = (uint8_t)(1U << i);
            if (slot->ops->pending_irq_mask != NULL) {
                irq_mask |= slot_bit;
            }
            if (slot->ops->tick != NULL) {
                tick_mask |= slot_bit;
            }
        }
    }
    bus->irq_slot_mask = irq_mask;
    bus->tick_slot_mask = tick_mask;

    /* Pass 2: notify each card that the core library has been rebound. */
    for (uint32_t i = 0U; i < VME_MAX_DEVICES; i++) {
        VmeSlot *slot = &bus->slots[i];
        if (!slot->occupied || slot->ops == NULL) {
            continue;
        }
        if (slot->ops->on_rebind != NULL) {
            slot->ops->on_rebind(slot->ctx, bus->core_cookie);
        }
    }
    uint32_t irqs = vme_bus_pending_merlin_irqs(bus);
    bus->irq_lp = ((irqs & UINT32_C(0x04)) != 0U);
    bus->irq_hp = ((irqs & UINT32_C(0x08)) != 0U);
}

/* ========================================================================== *
 * 4. Direct VMEbus Master Window (PMA 0xC0000000..0xFFFFFFFF)                *
 * ========================================================================== */

IvoryStatus vme_bus_direct_read(VmeBus *bus, uint32_t pma, IvoryWord *out) {
    if (bus == NULL || out == NULL || pma < MERLIN_VME_DIRECT_BASE_PMA) {
        return IVORY_ERR_BUS_FAULT;
    }

    uint32_t shuffle  = (pma >> 28) & 3U;
    uint32_t vme_addr = ((bus->direct_am & 3U) << 30) | ((pma & UINT32_C(0x0FFFFFFF)) << 2);
    uint8_t  amod     = vme_direct_amod(bus);

    uint32_t eff_addr = vme_addr;
    const VmeSlot *slot = vme_find_slot_const(bus, vme_addr, 4U, amod, &eff_addr);
    if (slot != NULL && slot->ops->read != NULL) {
        uint32_t val = 0U;
        if (slot->ops->read(slot->ctx, eff_addr, 4U, amod, &val)) {
            uint32_t shuffled = vme_bus_shuffle32(val, shuffle);
            *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, shuffled);
            return IVORY_OK;
        }
    }

    bus->vic_regs[VIC_REG_BESR] |= (uint8_t)VIC_BESR_VME_BERR;
    return IVORY_ERR_BUS_FAULT;
}

IvoryStatus vme_bus_direct_write(VmeBus *bus, uint32_t pma, IvoryWord val) {
    if (bus == NULL || pma < MERLIN_VME_DIRECT_BASE_PMA) {
        return IVORY_ERR_BUS_FAULT;
    }

    uint32_t shuffle  = (pma >> 28) & 3U;
    uint32_t vme_addr = ((bus->direct_am & 3U) << 30) | ((pma & UINT32_C(0x0FFFFFFF)) << 2);
    uint8_t  amod     = vme_direct_amod(bus);
    uint32_t vme_data = vme_bus_shuffle32(val.q.pointer, shuffle);

    uint32_t eff_addr = vme_addr;
    const VmeSlot *slot = vme_find_slot_const(bus, vme_addr, 4U, amod, &eff_addr);
    if (slot != NULL && slot->ops->write != NULL) {
        if (slot->ops->write(slot->ctx, eff_addr, 4U, amod, vme_data)) {
            return IVORY_OK;
        }
    }

    bus->vic_regs[VIC_REG_BESR] |= (uint8_t)VIC_BESR_VME_BERR;
    return IVORY_ERR_BUS_FAULT;
}

bool vme_bus_direct_peek(const VmeBus *bus, uint32_t pma, IvoryWord *out) {
    if (bus == NULL || out == NULL || pma < MERLIN_VME_DIRECT_BASE_PMA) {
        return false;
    }

    uint32_t shuffle  = (pma >> 28) & 3U;
    uint32_t vme_addr = ((bus->direct_am & 3U) << 30) | ((pma & UINT32_C(0x0FFFFFFF)) << 2);
    uint8_t  amod     = vme_direct_amod(bus);

    uint32_t eff_addr = vme_addr;
    const VmeSlot *slot = vme_find_slot_const(bus, vme_addr, 4U, amod, &eff_addr);
    if (slot != NULL) {
        uint32_t val = 0U;
        bool ok = false;
        if (slot->ops->peek != NULL) {
            ok = slot->ops->peek(slot->ctx, eff_addr, 4U, amod, &val);
        } else if (slot->ops->read != NULL) {
            ok = slot->ops->read(slot->ctx, eff_addr, 4U, amod, &val);
        }
        if (ok) {
            uint32_t shuffled = vme_bus_shuffle32(val, shuffle);
            *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, shuffled);
            return true;
        }
    }
    return false;
}

bool vme_bus_is_nosync_vram(const VmeBus *bus, uint32_t vme_addr) {
    if (bus == NULL) {
        return false;
    }
    uint8_t amod = vme_direct_amod(bus);
    uint32_t eff_addr = vme_addr;
    const VmeSlot *slot = vme_find_slot_const(bus, vme_addr, 1U, amod, &eff_addr);
    if (slot != NULL && slot->ops != NULL && slot->ops->is_nosync_vram != NULL) {
        return slot->ops->is_nosync_vram(slot->ctx, eff_addr);
    }
    return false;
}

bool vme_bus_direct_pma_is_nosync_vram(const VmeBus *bus, uint32_t pma) {
    if (bus == NULL || pma < MERLIN_VME_DIRECT_BASE_PMA) {
        return false;
    }
    uint32_t vme_addr = ((bus->direct_am & 3U) << 30) | ((pma & UINT32_C(0x0FFFFFFF)) << 2);
    return vme_bus_is_nosync_vram(bus, vme_addr);
}

/* ========================================================================== *
 * 4b. Merlin-II 1 MiB VME Slave Buffer (PMA 0x80000000..0x8003FFFF)          *
 * ========================================================================== */

IvoryStatus vme_bus_slave_buf_read(VmeBus *bus, uint32_t pma, IvoryWord *out) {
    if (bus == NULL || bus->slave_buf == NULL || out == NULL) {
        return IVORY_ERR_BUS_FAULT;
    }
    uint32_t unshuffled = pma & UINT32_C(0xCFFFFFFF);
    if (unshuffled < MERLIN_VME_SLAVE_BUF_BASE_PMA ||
        unshuffled >= (MERLIN_VME_SLAVE_BUF_BASE_PMA + MERLIN_VME_SLAVE_BUF_WORDS)) {
        return IVORY_ERR_BUS_FAULT;
    }
    uint32_t shuffle = (pma >> 28) & 3U;
    uint32_t idx = unshuffled - MERLIN_VME_SLAVE_BUF_BASE_PMA;
    uint32_t val = vme_bus_shuffle32(bus->slave_buf[idx], shuffle);
    *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val);
    return IVORY_OK;
}

IvoryStatus vme_bus_slave_buf_write(VmeBus *bus, uint32_t pma, IvoryWord val) {
    if (bus == NULL || bus->slave_buf == NULL) {
        return IVORY_ERR_BUS_FAULT;
    }
    uint32_t unshuffled = pma & UINT32_C(0xCFFFFFFF);
    if (unshuffled < MERLIN_VME_SLAVE_BUF_BASE_PMA ||
        unshuffled >= (MERLIN_VME_SLAVE_BUF_BASE_PMA + MERLIN_VME_SLAVE_BUF_WORDS)) {
        return IVORY_ERR_BUS_FAULT;
    }
    uint32_t shuffle = (pma >> 28) & 3U;
    uint32_t idx = unshuffled - MERLIN_VME_SLAVE_BUF_BASE_PMA;
    bus->slave_buf[idx] = vme_bus_shuffle32(val.q.pointer, shuffle);
    return IVORY_OK;
}

bool vme_bus_slave_read32(const VmeBus *bus, uint32_t word_offset, uint32_t *out) {
    if (bus == NULL || bus->slave_buf == NULL || out == NULL ||
        word_offset >= MERLIN_VME_SLAVE_BUF_WORDS) {
        return false;
    }
    *out = bus->slave_buf[word_offset];
    return true;
}

bool vme_bus_slave_write32(VmeBus *bus, uint32_t word_offset, uint32_t val) {
    if (bus == NULL || bus->slave_buf == NULL ||
        word_offset >= MERLIN_VME_SLAVE_BUF_WORDS) {
        return false;
    }
    bus->slave_buf[word_offset] = val;
    return true;
}

void vme_bus_raise_slave_irq(VmeBus *bus) {
    if (bus == NULL) {
        return;
    }
    bus->slave_irq_pending = true;
    bus->irq_hp = true;
}

/* ========================================================================== *
 * 5. VME IRQ Aggregation & Merlin-II IACK Cycle                              *
 * ========================================================================== */

uint32_t vme_bus_pending_merlin_irqs(const VmeBus *bus) {
    if (bus == NULL) {
        return 0U;
    }

    uint32_t merlin_bits = bus->slave_irq_pending ? UINT32_C(0x08) : 0U;
    if (bus->irq_slot_mask == 0U) {
        return merlin_bits;
    }

    uint8_t pending_levels = 0U;
    uint8_t mask = bus->irq_slot_mask;
    for (uint32_t i = 0U; mask != 0U; i++, mask >>= 1) {
        if ((mask & 1U) == 0U) {
            continue;
        }
        const VmeSlot *slot = &bus->slots[i];
        if (slot->occupied && slot->ops != NULL && slot->ops->pending_irq_mask != NULL) {
            pending_levels |= (uint8_t)(slot->ops->pending_irq_mask(slot->ctx) & 0x7FU);
        }
    }

    if (pending_levels == 0U) {
        return merlin_bits;
    }

    for (uint32_t lvl = 1U; lvl <= 7U; lvl++) {
        if ((pending_levels & (1U << (lvl - 1U))) == 0U) {
            continue;
        }
        uint8_t icr = bus->vic_regs[lvl];
        if ((icr & VIC_ICR_MASK_BIT) != 0U) {
            continue; /* Bit 7 active-low: 1 = masked/disabled */
        }
        uint8_t ipl = (uint8_t)(icr & 0x07U);
        if (ipl >= 1U && ipl <= 3U) {
            merlin_bits |= UINT32_C(0x04); /* Merlin-II vme_lp (<2>) */
        } else {
            merlin_bits |= UINT32_C(0x08); /* Merlin-II vme_hp (<3>, default / IPL >= 4) */
        }
    }
    return merlin_bits;
}

void vme_bus_refresh_irqs(MerlinBoard *board) {
    if (board == NULL || board->vme == NULL) {
        return;
    }
    if (board->vme->irq_slot_mask == 0U && !board->vme->slave_irq_pending) {
        if (board->vme->irq_lp) {
            board->vme->irq_lp = false;
        }
        if (board->vme->irq_hp) {
            board->vme->irq_hp = false;
        }
        return;
    }
    uint32_t bits = vme_bus_pending_merlin_irqs(board->vme);
    board->vme->irq_lp = ((bits & UINT32_C(0x04)) != 0U);
    board->vme->irq_hp = ((bits & UINT32_C(0x08)) != 0U);
}

void vme_bus_notify_irq_change(MerlinBoard *board) {
    if (board == NULL || board->vme == NULL) {
        return;
    }
    vme_bus_refresh_irqs(board);
    uint32_t vme_bits = vme_bus_pending_merlin_irqs(board->vme);
    if ((board->vme_int_req_vec & UINT32_C(0x80000000)) != 0U) {
        vme_bits |= UINT32_C(0x08);
    }
    board->irq_active_cached =
        (board->irq_active_cached & ~UINT32_C(0x0C)) |
        (vme_bits & board->irq_ctrl.raw & UINT32_C(0x0C));
}

static bool vme_try_ack_level(VmeBus *bus, uint8_t level, uint8_t *out_vec) {
    uint8_t bit = (uint8_t)(1U << (level - 1U));
    for (uint32_t i = 0U; i < VME_MAX_DEVICES; i++) {
        VmeSlot *slot = &bus->slots[i];
        if (!slot->occupied || slot->ops == NULL || slot->ops->pending_irq_mask == NULL) {
            continue;
        }
        if ((slot->ops->pending_irq_mask(slot->ctx) & bit) == 0U) {
            continue;
        }
        uint8_t vec = 0U;
        if (slot->ops->ack_irq != NULL) {
            if (!slot->ops->ack_irq(slot->ctx, level, &vec)) {
                continue;
            }
            if (vec == (uint8_t)VME_RESERVED_SLAVE_VECTOR) {
                continue; /* Vector 0x5F is reserved for Merlin-II slave trigger */
            }
            *out_vec = vec;
            return true;
        }
        if (slot->irq_vector != 0U && slot->irq_vector != (uint8_t)VME_RESERVED_SLAVE_VECTOR) {
            *out_vec = slot->irq_vector;
            return true;
        }
    }
    return false;
}

static void vme_exec_iack(VmeBus *bus, uint32_t req_val) {
    /* Merlin-II VME slave trigger interrupt uses reserved local vector #x5F (auto-cleared) */
    if (bus->slave_irq_pending) {
        bus->slave_irq_pending = false;
        bus->polled_data = VME_RESERVED_SLAVE_VECTOR;
        return;
    }

    uint32_t req_ipl = (req_val >> 1) & 7U;
    uint8_t vec = 0U;

    /* Pass 1: highest VME level 7..1 enabled in VIC ICR matching requested local IPL */
    if (req_ipl != 0U) {
        for (uint8_t lvl = 7U; lvl >= 1U; lvl--) {
            uint8_t icr = bus->vic_regs[lvl];
            if ((icr & VIC_ICR_MASK_BIT) != 0U) {
                continue;
            }
            uint8_t icr_ipl = (uint8_t)(icr & 0x07U);
            bool ipl_match = (icr_ipl == req_ipl) || (req_ipl == 4U && icr_ipl == 0U);
            if (ipl_match && vme_try_ack_level(bus, lvl, &vec)) {
                bus->polled_data = (uint32_t)vec;
                return;
            }
        }
    }

    /* Pass 2: if req_ipl names a specific VME level 1..7 (!= 4), check that level */
    if (req_ipl >= 1U && req_ipl <= 7U && req_ipl != 4U) {
        uint8_t icr = bus->vic_regs[req_ipl];
        if ((icr & VIC_ICR_MASK_BIT) == 0U &&
            vme_try_ack_level(bus, (uint8_t)req_ipl, &vec)) {
            bus->polled_data = (uint32_t)vec;
            return;
        }
    }

    /* Pass 3: highest-priority enabled VME IRQ level 7..1 regardless of local IPL */
    for (uint8_t lvl = 7U; lvl >= 1U; lvl--) {
        uint8_t icr = bus->vic_regs[lvl];
        if ((icr & VIC_ICR_MASK_BIT) != 0U) {
            continue;
        }
        if (vme_try_ack_level(bus, lvl, &vec)) {
            bus->polled_data = (uint32_t)vec;
            return;
        }
    }

    /* Unclaimed IACK latches VME_BERR */
    bus->polled_data = 0U;
    bus->vic_regs[VIC_REG_BESR] |= (uint8_t)VIC_BESR_VME_BERR;
}

/* ========================================================================== *
 * 6. Polled VMEbus & VIC068 Register Dispatch (0x88000000..0x880002FF)       *
 * ========================================================================== */

IvoryStatus vme_bus_polled_read(VmeBus *bus, uint32_t pma, IvoryWord *out) {
    if (bus == NULL || out == NULL) {
        return IVORY_ERR_BUS_FAULT;
    }
    if ((pma & UINT32_C(0xCFFFF000)) != MERLIN_VIC068_BASE_PMA) {
        return IVORY_ERR_BUS_FAULT;
    }

    uint32_t off     = pma & UINT32_C(0x00000FFF);
    uint32_t shuffle = (pma >> 28) & 3U;

    /* Polled Data Register with shuffle selector in <29:28> (0x88/98/A8/B8_000080) */
    if (off == 0x080U) {
        uint32_t val = vme_bus_shuffle32(bus->polled_data, shuffle);
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val);
        return IVORY_OK;
    }

    if (shuffle != 0U) {
        return IVORY_ERR_BUS_FAULT;
    }

    switch (off) {
    case 0x000U: /* merlin-ii-vme-slave-buffer-trigger-register (<11:0>) */
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, bus->slave_trigger & 0xFFFU);
        return IVORY_OK;
    case 0x040U: /* merlin-ii-vme-direct-am-register (<5:0>) */
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, bus->direct_am & 0x3FU);
        return IVORY_OK;
    case 0x0C0U: /* merlin-ii-vme-polled-write-request-register */
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, bus->polled_write_addr);
        return IVORY_OK;
    case 0x100U: /* merlin-ii-vme-polled-read-request-register */
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, bus->polled_read_addr);
        return IVORY_OK;
    case 0x140U: /* merlin-ii-vme-polled-am-register */
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, bus->polled_am & 0xFFFFU);
        return IVORY_OK;
    default:
        break;
    }

    /* Cypress VIC068 register file (0x88000200..0x880002FF) */
    if (off >= 0x200U && off <= 0x2FFU) {
        uint32_t reg = off - 0x200U;
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (uint32_t)bus->vic_regs[reg]);
        return IVORY_OK;
    }

    return IVORY_ERR_BUS_FAULT;
}

IvoryStatus vme_bus_polled_write(VmeBus *bus, uint32_t pma, IvoryWord val) {
    if (bus == NULL) {
        return IVORY_ERR_BUS_FAULT;
    }
    if ((pma & UINT32_C(0xCFFFF000)) != MERLIN_VIC068_BASE_PMA) {
        return IVORY_ERR_BUS_FAULT;
    }

    uint32_t data    = val.q.pointer;
    uint32_t off     = pma & UINT32_C(0x00000FFF);
    uint32_t shuffle = (pma >> 28) & 3U;

    /* Polled Data Register with shuffle selector in <29:28> (0x88/98/A8/B8_000080) */
    if (off == 0x080U) {
        bus->polled_data = vme_bus_shuffle32(data, shuffle);
        return IVORY_OK;
    }

    if (shuffle != 0U) {
        return IVORY_ERR_BUS_FAULT;
    }

    switch (off) {
    case 0x000U: /* merlin-ii-vme-slave-buffer-trigger-register (<11:0>) */
        bus->slave_trigger = data & 0xFFFU;
        return IVORY_OK;

    case 0x040U: /* merlin-ii-vme-direct-am-register (<5:0>) */
        bus->direct_am = data & 0x3FU;
        return IVORY_OK;

    case 0x0C0U: { /* merlin-ii-vme-polled-write-request-register */
        bus->polled_write_addr = data;
        uint32_t siz_code = (bus->polled_am >> 14) & 3U;
        uint8_t  size     = (uint8_t)((siz_code == 0U) ? 4U : siz_code);
        uint8_t  amod     = (uint8_t)(bus->vic_regs[VIC_REG_AMOD] & 0x3FU);
        if (amod == 0U) {
            amod = VIC_AMOD_DEFAULT;
        }

        /* Big-endian VME lane extraction (lane 0 = D31:24, lane 3 = D7:0) */
        uint32_t lane  = data & 3U;
        uint32_t shift = ((lane + (uint32_t)size) <= 4U)
                             ? (8U * (4U - (uint32_t)size - lane))
                             : 0U;
        uint32_t mask  = (size == 4U)
                             ? UINT32_C(0xFFFFFFFF)
                             : ((UINT32_C(1) << ((uint32_t)size * 8U)) - 1U);
        uint32_t vme_val = (bus->polled_data >> shift) & mask;

        uint32_t eff_addr = data;
        const VmeSlot *slot = vme_find_slot_const(bus, data, size, amod, &eff_addr);
        if (slot != NULL && slot->ops->write != NULL &&
            slot->ops->write(slot->ctx, eff_addr, size, amod, vme_val)) {
            return IVORY_OK;
        }
        bus->vic_regs[VIC_REG_BESR] |= (uint8_t)VIC_BESR_VME_BERR;
        return IVORY_OK;
    }

    case 0x100U: { /* merlin-ii-vme-polled-read-request-register (data read or IACK) */
        bus->polled_read_addr = data;
        bool is_data = ((bus->polled_am >> 13) & 1U) != 0U;
        if (!is_data) {
            vme_exec_iack(bus, data);
            return IVORY_OK;
        }

        uint32_t siz_code = (bus->polled_am >> 14) & 3U;
        uint8_t  size     = (uint8_t)((siz_code == 0U) ? 4U : siz_code);
        uint8_t  amod     = (uint8_t)(bus->vic_regs[VIC_REG_AMOD] & 0x3FU);
        if (amod == 0U) {
            amod = VIC_AMOD_DEFAULT;
        }

        uint32_t eff_addr = data;
        const VmeSlot *slot = vme_find_slot_const(bus, data, size, amod, &eff_addr);
        if (slot != NULL && slot->ops->read != NULL) {
            uint32_t vme_val = 0U;
            if (slot->ops->read(slot->ctx, eff_addr, size, amod, &vme_val)) {
                /* Big-endian VME lane placement (lane 0 = D31:24, lane 3 = D7:0) */
                uint32_t lane  = data & 3U;
                uint32_t shift = ((lane + (uint32_t)size) <= 4U)
                                     ? (8U * (4U - (uint32_t)size - lane))
                                     : 0U;
                uint32_t mask  = (size == 4U)
                                     ? UINT32_C(0xFFFFFFFF)
                                     : ((UINT32_C(1) << ((uint32_t)size * 8U)) - 1U);
                bus->polled_data = (vme_val & mask) << shift;
                return IVORY_OK;
            }
        }
        bus->polled_data = 0U;
        bus->vic_regs[VIC_REG_BESR] |= (uint8_t)VIC_BESR_VME_BERR;
        return IVORY_OK;
    }

    case 0x140U: /* merlin-ii-vme-polled-am-register */
        bus->polled_am = data & 0xFFFFU;
        return IVORY_OK;

    default:
        break;
    }

    /* Cypress VIC068 register file (0x88000200..0x880002FF) */
    if (off >= 0x200U && off <= 0x2FFU) {
        uint32_t reg = off - 0x200U;
        if (reg == VIC_REG_BESR) {
            /* Authentic VIC068A BESR: write-0-to-clear (vme-bus.lisp:531,555,669) */
            bus->vic_regs[VIC_REG_BESR] &= (uint8_t)(data & 0xFFU);
        } else {
            bus->vic_regs[reg] = (uint8_t)(data & 0xFFU);
        }
        return IVORY_OK;
    }

    return IVORY_ERR_BUS_FAULT;
}
