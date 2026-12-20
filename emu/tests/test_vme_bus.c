/*
 * SPDX-License-Identifier: MIT
 *
 * test_vme_bus.c — Unit tests for Merlin-II VMEbus & Cypress VIC068 Bridge
 *
 * Verifies:
 *   - Direct VME master window (0xC0000000..0xFFFFFFFF) with 0x88000040 A31:30
 *     upper bits, ASIZ/FC AMOD encoding, and all 4 shuffle modes (:none, :byte,
 *     :nibble, :bit) on both reads and writes (+ side-effect-free peek).
 *   - Polled VMEbus R/W (0x88000080, 0x98/0xA8/0xB8_000080, 0x880000C0,
 *     0x88000100, 0x88000140, 0x8800022D AMOD) for 1-, 2-, 3-, and 4-byte
 *     transfers across byte offsets 0..3 verifying big-endian VME lane placement
 *     (lane 0 = D31:24) and non-aliasing of 0x88000000 vs 0x88000200.
 *   - Unmapped slot probes (polled & direct) latching VIC_BESR_VME_BERR (0x20)
 *     in 0x8800022E (visible under Genera's #x6F mask, cleared on write 0), plus
 *     0x80000000 Slave Buffer returning IVORY_ERR_BUS_FAULT.
 *   - Overlap rejection (IVORY_ERR_INVALID_ARG), capacity bounds, and reserved
 *     vector #x5F rejection.
 *   - VME IRQ1..7 aggregation respecting VIC068 active-low ICR1..7 bit 7
 *     (0 = enabled, 1 = disabled) -> Merlin-II vme_hp / vme_lp, and Merlin-II
 *     IACK (IA=0, val=8) returning the highest-priority pending card's 8-bit
 *     vector in polled_data.
 */

#include "ivory_emu.h"
#include "ivory_jit_x64.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ========================================================================== *
 * Independent Reference Shuffle Helpers                                      *
 * ========================================================================== */

static uint32_t ref_shuffle_bytes(uint32_t v) {
    return ((v & 0x000000FFU) << 24) |
           ((v & 0x0000FF00U) << 8)  |
           ((v & 0x00FF0000U) >> 8)  |
           ((v & 0xFF000000U) >> 24);
}

static uint32_t ref_shuffle_nibbles(uint32_t v) {
    uint32_t out = 0U;
    for (uint32_t i = 0U; i < 8U; i++) {
        uint32_t nib = (v >> (i * 4U)) & 0xFU;
        out |= nib << ((7U - i) * 4U);
    }
    return out;
}

static uint32_t ref_shuffle_bits(uint32_t v) {
    uint32_t out = 0U;
    for (uint32_t i = 0U; i < 32U; i++) {
        if ((v & (1U << i)) != 0U) {
            out |= 1U << (31U - i);
        }
    }
    return out;
}

/* ========================================================================== *
 * Dummy Test VME Card                                                        *
 * ========================================================================== */

#define DUMMY_CARD_MEM_SIZE 256U

typedef struct DummyVmeCard {
    uint32_t base_addr;
    uint8_t  mem[DUMMY_CARD_MEM_SIZE]; /* Big-endian byte array */
    uint32_t last_addr;
    uint8_t  last_size;
    uint8_t  last_amod;
    uint32_t last_val;
    uint32_t read_count;
    uint32_t write_count;
    uint32_t reset_count;
    uint32_t tick_count;
    uint64_t tick_us;
    uint32_t destroy_count;
    uint8_t  irq_mask;
    uint8_t  irq_vector;
    bool     auto_clear_irq_on_ack;
    uint32_t ack_count;
    uint8_t  last_ack_level;
} DummyVmeCard;

static bool dummy_read(void *ctx, uint32_t vme_addr, uint8_t size, uint8_t amod, uint32_t *out) {
    DummyVmeCard *card = (DummyVmeCard *)ctx;
    if (!card || !out || size == 0U || size > 4U) {
        return false;
    }
    if (vme_addr < card->base_addr) {
        return false;
    }
    uint32_t off = vme_addr - card->base_addr;
    if (off + (uint32_t)size > DUMMY_CARD_MEM_SIZE) {
        return false;
    }
    uint32_t val = 0U;
    for (uint8_t i = 0U; i < size; i++) {
        val = (val << 8) | (uint32_t)card->mem[off + i];
    }
    card->last_addr = vme_addr;
    card->last_size = size;
    card->last_amod = amod;
    card->last_val  = val;
    card->read_count++;
    *out = val;
    return true;
}

static bool dummy_write(void *ctx, uint32_t vme_addr, uint8_t size, uint8_t amod, uint32_t val) {
    DummyVmeCard *card = (DummyVmeCard *)ctx;
    if (!card || size == 0U || size > 4U) {
        return false;
    }
    if (vme_addr < card->base_addr) {
        return false;
    }
    uint32_t off = vme_addr - card->base_addr;
    if (off + (uint32_t)size > DUMMY_CARD_MEM_SIZE) {
        return false;
    }
    for (uint8_t i = 0U; i < size; i++) {
        uint32_t shift = 8U * (uint32_t)(size - 1U - i);
        card->mem[off + i] = (uint8_t)((val >> shift) & 0xFFU);
    }
    card->last_addr = vme_addr;
    card->last_size = size;
    card->last_amod = amod;
    card->last_val  = val;
    card->write_count++;
    return true;
}

static void dummy_tick(void *ctx, uint64_t delta_us) {
    DummyVmeCard *card = (DummyVmeCard *)ctx;
    if (card) {
        card->tick_count++;
        card->tick_us += delta_us;
    }
}

static void dummy_reset(void *ctx) {
    DummyVmeCard *card = (DummyVmeCard *)ctx;
    if (card) {
        card->reset_count++;
        card->irq_mask = 0U;
    }
}

static void dummy_destroy(void *ctx) {
    DummyVmeCard *card = (DummyVmeCard *)ctx;
    if (card) {
        card->destroy_count++;
    }
}

static uint8_t dummy_pending_irq_mask(const void *ctx) {
    const DummyVmeCard *card = (const DummyVmeCard *)ctx;
    return card ? card->irq_mask : 0U;
}

static bool dummy_ack_irq(void *ctx, uint8_t level, uint8_t *out_vector) {
    DummyVmeCard *card = (DummyVmeCard *)ctx;
    if (!card || !out_vector || level < 1U || level > 7U) {
        return false;
    }
    uint8_t bit = (uint8_t)(1U << (level - 1U));
    if ((card->irq_mask & bit) == 0U) {
        return false;
    }
    card->ack_count++;
    card->last_ack_level = level;
    *out_vector = card->irq_vector;
    if (card->auto_clear_irq_on_ack) {
        card->irq_mask &= (uint8_t)~bit;
    }
    return true;
}

static bool dummy_get_display_info(const void *ctx, uint32_t head_idx, VmeDisplayInfo *out) {
    (void)ctx;
    if (!out || head_idx != 0U) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->active = true;
    out->width  = 640U;
    out->height = 480U;
    out->bpp    = 8U;
    out->dirty_seq = 7U;
    snprintf(out->label, sizeof(out->label), "DummyColor");
    return true;
}

static bool dummy_render_rgba(const void *ctx, uint32_t head_idx, uint32_t *rgba_out,
                              uint32_t max_pixels) {
    (void)ctx;
    if (!rgba_out || head_idx != 0U || max_pixels < 4U) {
        return false;
    }
    rgba_out[0] = UINT32_C(0xFF112233);
    rgba_out[1] = UINT32_C(0xFF445566);
    rgba_out[2] = UINT32_C(0xFF778899);
    rgba_out[3] = UINT32_C(0xFFAABBCC);
    return true;
}

static const VmeDeviceOps k_dummy_ops = {
    .kind             = VME_CARD_NONE,
    .name             = "DummyVME",
    .read             = dummy_read,
    .write            = dummy_write,
    .tick             = dummy_tick,
    .reset            = dummy_reset,
    .destroy          = dummy_destroy,
    .pending_irq_mask = dummy_pending_irq_mask,
    .ack_irq          = dummy_ack_irq,
    .get_display_info = dummy_get_display_info,
    .render_rgba      = dummy_render_rgba
};

static const VmeDeviceOps k_dummy_static_vec_ops = {
    .kind             = VME_CARD_IVPV,
    .name             = "StaticVecCard",
    .read             = dummy_read,
    .write            = dummy_write,
    .tick             = NULL,
    .reset            = dummy_reset,
    .destroy          = dummy_destroy,
    .pending_irq_mask = dummy_pending_irq_mask,
    .ack_irq          = NULL, /* uses static slot->irq_vector */
    .get_display_info = NULL,
    .render_rgba      = NULL
};

/* ========================================================================== *
 * Test Helpers                                                               *
 * ========================================================================== */

static uint32_t io_read32(MerlinBoard *board, uint32_t pma) {
    IvoryWord w = {0};
    assert(merlin_io_read(board, pma, &w) == IVORY_OK);
    assert(w.q.data_type == DTP_FIXNUM);
    return w.q.pointer;
}

static void io_write32(MerlinBoard *board, uint32_t pma, uint32_t val) {
    assert(merlin_io_write(board, pma, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val)) == IVORY_OK);
}

static uint32_t make_polled_am(uint8_t size, bool ia_data, bool mwb) {
    uint32_t siz = (size == 4U) ? 0U : ((uint32_t)size & 3U);
    return (siz << 14) | (ia_data ? (1U << 13) : 0U) | (mwb ? (1U << 12) : 0U);
}

/* ========================================================================== *
 * 1. Direct VME Master Window & All 4 Shuffle Modes                          *
 * ========================================================================== */

static void test_direct_window_and_shuffle_modes(void) {
    /* Verify standalone shuffle32 against independent reference implementations */
    static const uint32_t k_samples[] = {
        UINT32_C(0x00000000),
        UINT32_C(0xFFFFFFFF),
        UINT32_C(0x12345678),
        UINT32_C(0xA1B2C3D4),
        UINT32_C(0x80000001),
        UINT32_C(0x0F1E2D3C)
    };
    for (size_t i = 0U; i < sizeof(k_samples) / sizeof(k_samples[0]); i++) {
        uint32_t x = k_samples[i];
        assert(vme_bus_shuffle32(x, VME_SHUFFLE_NONE)    == x);
        assert(vme_bus_shuffle32(x, VME_SHUFFLE_BYTES)   == ref_shuffle_bytes(x));
        assert(vme_bus_shuffle32(x, VME_SHUFFLE_NIBBLES) == ref_shuffle_nibbles(x));
        assert(vme_bus_shuffle32(x, VME_SHUFFLE_BITS)    == ref_shuffle_bits(x));
        /* Every shuffle mode is an involution */
        for (uint32_t m = 0U; m < 4U; m++) {
            assert(vme_bus_shuffle32(vme_bus_shuffle32(x, m), m) == x);
        }
    }

    MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    IvoryMem *mem = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
    assert(board != NULL && mem != NULL);

    merlin_init(board, true);
    assert(board->vme != NULL);
    assert(ivory_mem_init(mem, 4096U, board) == IVORY_OK);

    /* Card A in window 0 (A31:30 = 0): VME A32 0x1000_0000..0x1000_00FF */
    DummyVmeCard card_a;
    memset(&card_a, 0, sizeof(card_a));
    card_a.base_addr = UINT32_C(0x10000000);
    uint32_t slot_a = 99U;
    assert(vme_bus_register(board->vme, card_a.base_addr, DUMMY_CARD_MEM_SIZE,
                            VME_ASPACE_A32, 0x60U, &card_a, &k_dummy_ops, &slot_a) == IVORY_OK);
    assert(slot_a == 0U);

    /* Card B in window 2 (A31:30 = 2): VME A32 0x9000_0000..0x9000_00FF */
    DummyVmeCard card_b;
    memset(&card_b, 0, sizeof(card_b));
    card_b.base_addr = UINT32_C(0x90000000);
    uint32_t slot_b = 99U;
    assert(vme_bus_register(board->vme, card_b.base_addr, DUMMY_CARD_MEM_SIZE,
                            VME_ASPACE_A32, 0x61U, &card_b, &k_dummy_ops, &slot_b) == IVORY_OK);
    assert(slot_b == 1U);

    /* Select window 0 (A31:30 = 0, ASIZ=1 -> A32, FC=0 -> AMOD 0x09) via 0x88000040 */
    io_write32(board, MERLIN_VME_DIRECT_AM_PMA, 0x04U);
    assert(io_read32(board, MERLIN_VME_DIRECT_AM_PMA) == 0x04U);

    /* Direct PMA for VME byte addr 0x10000010 is 0xC0000000 | (0x10000010 >> 2) = 0xC4000004 */
    const uint32_t word_off_a = (UINT32_C(0x10000010) & UINT32_C(0x3FFFFFFF)) >> 2;
    const uint32_t raw_val    = UINT32_C(0x12345678);

    /* Test all 4 shuffle modes on direct WRITE -> verify raw card backing memory -> direct READ */
    for (uint32_t mode = 0U; mode < 4U; mode++) {
        uint32_t pma_direct = MERLIN_VME_DIRECT_BASE_PMA | (mode << 28) | word_off_a;
        uint32_t expected_on_bus = vme_bus_shuffle32(raw_val, mode);

        assert(ivory_mem_raw_write_pma(mem, pma_direct,
                                       ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, raw_val)) == IVORY_OK);
        assert(card_a.last_addr == UINT32_C(0x10000010));
        assert(card_a.last_size == 4U);
        assert(card_a.last_amod == 0x09U);
        assert(card_a.last_val  == expected_on_bus);

        /* Verify raw big-endian bytes landed in card_a.mem[0x10..0x13] */
        uint32_t stored = ((uint32_t)card_a.mem[0x10] << 24) |
                          ((uint32_t)card_a.mem[0x11] << 16) |
                          ((uint32_t)card_a.mem[0x12] << 8)  |
                          (uint32_t)card_a.mem[0x13];
        assert(stored == expected_on_bus);

        /* Reading back with the SAME shuffle mode recovers raw_val */
        IvoryWord got = {0};
        assert(ivory_mem_raw_read_pma(mem, pma_direct, &got) == IVORY_OK);
        assert(got.q.data_type == DTP_FIXNUM && got.q.pointer == raw_val);

        /* Reading back with :none returns the shuffled bus value directly */
        uint32_t pma_none = MERLIN_VME_DIRECT_BASE_PMA | word_off_a;
        assert(ivory_mem_raw_read_pma(mem, pma_none, &got) == IVORY_OK);
        assert(got.q.pointer == expected_on_bus);

        /* Side-effect-free peek matches direct read */
        IvoryWord peeked = {0};
        assert(ivory_mem_peek_pma(mem, pma_direct, &peeked));
        assert(peeked.q.data_type == DTP_FIXNUM && peeked.q.pointer == raw_val);
    }

    /* Switch direct window upper bits A31:30 = 2 (0x80000000..0xBFFFFFFF), ASIZ=1, FC=2 (AMOD 0x0D) */
    io_write32(board, MERLIN_VME_DIRECT_AM_PMA, 0x26U);
    assert(io_read32(board, MERLIN_VME_DIRECT_AM_PMA) == 0x26U);

    const uint32_t word_off_b = (UINT32_C(0x90000024) & UINT32_C(0x3FFFFFFF)) >> 2;
    const uint32_t pma_b_byte = MERLIN_VME_DIRECT_BASE_PMA | (VME_SHUFFLE_BYTES << 28) | word_off_b;
    const uint32_t val_b      = UINT32_C(0xCAFEBABE);
    assert(ivory_mem_raw_write_pma(mem, pma_b_byte,
                                   ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val_b)) == IVORY_OK);
    assert(card_b.last_addr == UINT32_C(0x90000024));
    assert(card_b.last_amod == 0x0DU);
    assert(card_b.last_val  == ref_shuffle_bytes(val_b));

    IvoryWord out_b = {0};
    assert(ivory_mem_raw_read_pma(mem, pma_b_byte, &out_b) == IVORY_OK);
    assert(out_b.q.pointer == val_b);

    /* Ensure BESR stayed clean throughout valid direct transfers */
    assert((io_read32(board, MERLIN_VME_VIC_BESR_PMA) & VIC_BESR_MASK_GENERA) == 0U);

    ivory_mem_destroy(mem);
    merlin_destroy(board);
    assert(card_a.destroy_count == 1U && card_b.destroy_count == 1U);
    free(mem);
    free(board);
    printf("PASS: test_direct_window_and_shuffle_modes\n");
}

/* ========================================================================== *
 * 2. Polled VMEbus R/W, Big-Endian Lanes, Shuffled Data, AMOD & Non-Aliasing *
 * ========================================================================== */

static void test_polled_rw_lanes_shuffle_and_amod(void) {
    MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    assert(board != NULL);
    merlin_init(board, true);

    /* Non-aliasing check: 0x88000000 (slave trigger <11:0>) vs 0x88000200 (VIC reg 0) */
    io_write32(board, MERLIN_VME_SLAVE_TRIGGER_PMA, 0xABCU);
    io_write32(board, MERLIN_VME_VIC_BASE_PMA, 0x55U);
    assert(io_read32(board, MERLIN_VME_SLAVE_TRIGGER_PMA) == 0xABCU);
    assert(io_read32(board, MERLIN_VME_VIC_BASE_PMA) == 0x55U);
    /* Slave trigger masks to <11:0> */
    io_write32(board, MERLIN_VME_SLAVE_TRIGGER_PMA, 0xFFFFFFFFU);
    assert(io_read32(board, MERLIN_VME_SLAVE_TRIGGER_PMA) == 0xFFFU);

    /* Register an A32 card at 0x1000_0000 and an A24 card at 0x0012_0000 */
    DummyVmeCard card_a32;
    memset(&card_a32, 0, sizeof(card_a32));
    card_a32.base_addr = UINT32_C(0x10000000);
    assert(vme_bus_register(board->vme, card_a32.base_addr, DUMMY_CARD_MEM_SIZE,
                            VME_ASPACE_A32, 0x62U, &card_a32, &k_dummy_ops, NULL) == IVORY_OK);

    DummyVmeCard card_a24;
    memset(&card_a24, 0, sizeof(card_a24));
    card_a24.base_addr = UINT32_C(0x00120000);
    assert(vme_bus_register(board->vme, card_a24.base_addr, DUMMY_CARD_MEM_SIZE,
                            VME_ASPACE_A24, 0x63U, &card_a24, &k_dummy_ops, NULL) == IVORY_OK);

    /* Set AMOD = 0x09 (A32 non-privileged data) */
    io_write32(board, MERLIN_VME_VIC_AMOD_PMA, 0x09U);
    assert(io_read32(board, MERLIN_VME_VIC_AMOD_PMA) == 0x09U);

    /*
     * Exhaustively test 1-, 2-, 3-, and 4-byte polled writes & reads across all
     * valid byte offsets 0..3 (offset + size <= 4) verifying exact big-endian
     * VME lane placement: lane 0 = D31:24, lane 3 = D7:0, shift = 8*(4-size-offset).
     */
    static const struct {
        uint8_t  size;
        uint8_t  offset;
        uint32_t value;
    } k_cases[] = {
        { 4U, 0U, UINT32_C(0x11223344) },
        { 3U, 0U, UINT32_C(0x00AABBCC) },
        { 3U, 1U, UINT32_C(0x00DDEEFF) },
        { 2U, 0U, UINT32_C(0x0000CAFE) },
        { 2U, 1U, UINT32_C(0x0000BABE) },
        { 2U, 2U, UINT32_C(0x0000BEEF) },
        { 1U, 0U, UINT32_C(0x000000A1) },
        { 1U, 1U, UINT32_C(0x000000B2) },
        { 1U, 2U, UINT32_C(0x000000C3) },
        { 1U, 3U, UINT32_C(0x000000D4) }
    };

    for (size_t i = 0U; i < sizeof(k_cases) / sizeof(k_cases[0]); i++) {
        uint8_t  sz   = k_cases[i].size;
        uint8_t  off  = k_cases[i].offset;
        uint32_t val  = k_cases[i].value;
        uint32_t word_base = (uint32_t)(i * 8U);
        uint32_t vme_addr  = card_a32.base_addr + word_base + (uint32_t)off;
        uint32_t shift     = 8U * (4U - (uint32_t)sz - (uint32_t)off);
        uint32_t shifted   = val << shift;

        /* Clear backing word first */
        memset(&card_a32.mem[word_base], 0xEE, 4U);

        /* Polled write: SIZ, IA=1, pre-shifted data -> polled_data, addr -> polled_write */
        io_write32(board, MERLIN_VME_POLLED_AM_PMA, make_polled_am(sz, true, false));
        io_write32(board, MERLIN_VME_POLLED_DATA_PMA, shifted);
        io_write32(board, MERLIN_VME_POLLED_WRITE_PMA, vme_addr);

        assert(card_a32.last_addr == vme_addr);
        assert(card_a32.last_size == sz);
        assert(card_a32.last_amod == 0x09U);
        assert(card_a32.last_val  == val);

        /* Verify exact big-endian bytes written without touching neighbor bytes */
        for (uint8_t b = 0U; b < 4U; b++) {
            if (b >= off && b < off + sz) {
                uint8_t exp_b = (uint8_t)((val >> (8U * (sz - 1U - (b - off)))) & 0xFFU);
                assert(card_a32.mem[word_base + b] == exp_b);
            } else {
                assert(card_a32.mem[word_base + b] == 0xEEU);
            }
        }

        /* Clobber polled_data before reading back */
        io_write32(board, MERLIN_VME_POLLED_DATA_PMA, UINT32_C(0x55555555));

        /* Polled read: addr -> polled_read, then read polled_data */
        io_write32(board, MERLIN_VME_POLLED_READ_PMA, vme_addr);
        uint32_t got_raw = io_read32(board, MERLIN_VME_POLLED_DATA_PMA);
        assert(got_raw == shifted);

        /* Also verify shuffled polled_data aliases (0x98/0xA8/0xB8_000080) on read */
        assert(io_read32(board, UINT32_C(0x98000080)) == ref_shuffle_bytes(shifted));
        assert(io_read32(board, UINT32_C(0xA8000080)) == ref_shuffle_nibbles(shifted));
        assert(io_read32(board, UINT32_C(0xB8000080)) == ref_shuffle_bits(shifted));
    }

    /* Verify shuffled polled_data aliases on WRITE (0x98/0xA8/0xB8_000080) */
    static const uint32_t k_poll_aliases[4] = {
        UINT32_C(0x88000080),
        UINT32_C(0x98000080),
        UINT32_C(0xA8000080),
        UINT32_C(0xB8000080)
    };
    io_write32(board, MERLIN_VME_POLLED_AM_PMA, make_polled_am(4U, true, false));
    for (uint32_t m = 0U; m < 4U; m++) {
        uint32_t guest_w = UINT32_C(0x13579BDF);
        uint32_t addr = card_a32.base_addr + 0x80U + m * 4U;
        io_write32(board, k_poll_aliases[m], guest_w);
        io_write32(board, MERLIN_VME_POLLED_WRITE_PMA, addr);
        assert(card_a32.last_val == vme_bus_shuffle32(guest_w, m));

        io_write32(board, MERLIN_VME_POLLED_DATA_PMA, 0U);
        io_write32(board, MERLIN_VME_POLLED_READ_PMA, addr);
        assert(io_read32(board, k_poll_aliases[m]) == guest_w);
    }

    /* Verify AMOD 0x39 (A24) routes to card_a24 (ignoring top 8 bits of 32-bit addr) */
    io_write32(board, MERLIN_VME_VIC_AMOD_PMA, 0x39U);
    io_write32(board, MERLIN_VME_POLLED_AM_PMA, make_polled_am(2U, true, false));
    io_write32(board, MERLIN_VME_POLLED_DATA_PMA, UINT32_C(0xABCD0000));
    io_write32(board, MERLIN_VME_POLLED_WRITE_PMA, UINT32_C(0xFF120004));
    assert(card_a24.last_addr == UINT32_C(0x00120004));
    assert(card_a24.last_size == 2U);
    assert(card_a24.last_amod == 0x39U);
    assert(card_a24.last_val  == 0xABCDU);

    io_write32(board, MERLIN_VME_POLLED_DATA_PMA, 0U);
    io_write32(board, MERLIN_VME_POLLED_READ_PMA, UINT32_C(0xAA120004));
    assert(io_read32(board, MERLIN_VME_POLLED_DATA_PMA) == UINT32_C(0xABCD0000));

    /* Verify AMOD 0x0D (A32 supervisory) reaches A32 card with exact amod=0x0D */
    io_write32(board, MERLIN_VME_VIC_AMOD_PMA, 0x0DU);
    io_write32(board, MERLIN_VME_POLLED_AM_PMA, make_polled_am(4U, true, false));
    io_write32(board, MERLIN_VME_POLLED_DATA_PMA, UINT32_C(0xDEADBEEF));
    io_write32(board, MERLIN_VME_POLLED_WRITE_PMA, card_a32.base_addr + 0xC0U);
    assert(card_a32.last_amod == 0x0DU && card_a32.last_val == UINT32_C(0xDEADBEEF));

    /* No bus error latched on any valid transfer */
    assert((io_read32(board, MERLIN_VME_VIC_BESR_PMA) & VIC_BESR_MASK_GENERA) == 0U);

    merlin_destroy(board);
    free(board);
    printf("PASS: test_polled_rw_lanes_shuffle_and_amod\n");
}

/* ========================================================================== *
 * 3. Unmapped Slot Probes (VME_BERR) & 0x80000000 Slave Buffer Bus Fault     *
 * ========================================================================== */

static void test_unmapped_berr_and_slave_buffer_fault(void) {
    MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    IvoryMem *mem = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
    assert(board != NULL && mem != NULL);

    merlin_init(board, true);
    assert(ivory_mem_init(mem, 4096U, board) == IVORY_OK);

    /* Initially BESR is 0 */
    assert((io_read32(board, MERLIN_VME_VIC_BESR_PMA) & VIC_BESR_MASK_GENERA) == 0U);

    /* 1. Unmapped POLLED read latches VIC_BESR_VME_BERR (0x20), visible under #x6F */
    io_write32(board, MERLIN_VME_VIC_AMOD_PMA, 0x09U);
    io_write32(board, MERLIN_VME_POLLED_AM_PMA, make_polled_am(4U, true, false));
    io_write32(board, MERLIN_VME_POLLED_READ_PMA, UINT32_C(0x90000000));
    uint32_t besr = io_read32(board, MERLIN_VME_VIC_BESR_PMA);
    assert((besr & VIC_BESR_VME_BERR) == VIC_BESR_VME_BERR);
    assert((besr & VIC_BESR_MASK_GENERA) == VIC_BESR_VME_BERR);
    assert(io_read32(board, MERLIN_VME_POLLED_DATA_PMA) == 0U);

    /* VIC068A write-0-to-clear: writing 0x20 leaves 0x20 set; writing 0 clears it */
    io_write32(board, MERLIN_VME_VIC_BESR_PMA, VIC_BESR_VME_BERR);
    assert((io_read32(board, MERLIN_VME_VIC_BESR_PMA) & VIC_BESR_VME_BERR) == VIC_BESR_VME_BERR);
    /* Genera clear pattern: (logand #x10 error-status) clears bit 5 (0x20) */
    io_write32(board, MERLIN_VME_VIC_BESR_PMA, besr & VIC_BESR_VME_TIMEOUT);
    assert((io_read32(board, MERLIN_VME_VIC_BESR_PMA) & VIC_BESR_MASK_GENERA) == 0U);

    /* 2. Unmapped POLLED write latches VIC_BESR_VME_BERR (0x20) */
    io_write32(board, MERLIN_VME_POLLED_DATA_PMA, UINT32_C(0x12345678));
    io_write32(board, MERLIN_VME_POLLED_WRITE_PMA, UINT32_C(0x90000004));
    assert((io_read32(board, MERLIN_VME_VIC_BESR_PMA) & VIC_BESR_MASK_GENERA) == VIC_BESR_VME_BERR);
    io_write32(board, MERLIN_VME_VIC_BESR_PMA, 0U);
    assert((io_read32(board, MERLIN_VME_VIC_BESR_PMA) & VIC_BESR_MASK_GENERA) == 0U);

    /* 3. Unmapped DIRECT read & write return IVORY_ERR_BUS_FAULT and latch VME_BERR */
    IvoryWord w = {0};
    assert(ivory_mem_raw_read_pma(mem, MERLIN_VME_DIRECT_BASE_PMA + 0x100U, &w) == IVORY_ERR_BUS_FAULT);
    assert((io_read32(board, MERLIN_VME_VIC_BESR_PMA) & VIC_BESR_MASK_GENERA) == VIC_BESR_VME_BERR);
    io_write32(board, MERLIN_VME_VIC_BESR_PMA, 0U);

    assert(ivory_mem_raw_write_pma(mem, MERLIN_VME_DIRECT_BASE_PMA + 0x200U,
                                   ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xAAU)) == IVORY_ERR_BUS_FAULT);
    assert((io_read32(board, MERLIN_VME_VIC_BESR_PMA) & VIC_BESR_MASK_GENERA) == VIC_BESR_VME_BERR);
    io_write32(board, MERLIN_VME_VIC_BESR_PMA, 0U);

    /* Side-effect-free peek on unmapped direct PMA must NOT latch VME_BERR */
    assert(!ivory_mem_peek_pma(mem, MERLIN_VME_DIRECT_BASE_PMA + 0x100U, &w));
    assert((io_read32(board, MERLIN_VME_VIC_BESR_PMA) & VIC_BESR_MASK_GENERA) == 0U);

    /* 4. Out-of-range addresses past Merlin-II Slave Buffer (0x80040000+) bus-fault */
    static const uint32_t k_oob_slave_addrs[] = {
        MERLIN_VME_SLAVE_BUF_BASE_PMA + MERLIN_VME_SLAVE_BUF_WORDS,
        MERLIN_VME_SLAVE_BUF_BASE_PMA + MERLIN_VME_SLAVE_BUF_WORDS + 0x100U
    };
    for (size_t i = 0U; i < sizeof(k_oob_slave_addrs) / sizeof(k_oob_slave_addrs[0]); i++) {
        assert(merlin_io_read(board, k_oob_slave_addrs[i], &w) == IVORY_ERR_BUS_FAULT);
        assert(merlin_io_write(board, k_oob_slave_addrs[i],
                               ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 1U)) == IVORY_ERR_BUS_FAULT);
        assert(ivory_mem_raw_read_pma(mem, k_oob_slave_addrs[i], &w) == IVORY_ERR_BUS_FAULT);
        assert(ivory_mem_raw_write_pma(mem, k_oob_slave_addrs[i],
                                       ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 1U)) == IVORY_ERR_BUS_FAULT);
    }

    ivory_mem_destroy(mem);
    merlin_destroy(board);
    free(mem);
    free(board);
    printf("PASS: test_unmapped_berr_and_slave_buffer_fault\n");
}

/* ========================================================================== *
 * 4. Overlap Rejection, Reserved Vector #x5F, Capacity, Lifecycle & Scanout  *
 * ========================================================================== */

static void test_registry_overlaps_reserved_vector_and_lifecycle(void) {
    MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    assert(board != NULL);
    merlin_init(board, true);

    DummyVmeCard cards[VME_MAX_DEVICES + 1U];
    memset(cards, 0, sizeof(cards));

    /* Basic invalid args */
    assert(vme_bus_register(NULL, 0x10000000U, 256U, VME_ASPACE_A32, 0x60U,
                            &cards[0], &k_dummy_ops, NULL) == IVORY_ERR_INVALID_ARG);
    assert(vme_bus_register(board->vme, 0x10000000U, 256U, VME_ASPACE_A32, 0x60U,
                            &cards[0], NULL, NULL) == IVORY_ERR_INVALID_ARG);
    assert(vme_bus_register(board->vme, 0x10000000U, 0U, VME_ASPACE_A32, 0x60U,
                            &cards[0], &k_dummy_ops, NULL) == IVORY_ERR_INVALID_ARG);
    /* Wrap past 4 GiB rejected */
    assert(vme_bus_register(board->vme, UINT32_C(0xFFFFFF00), 512U, VME_ASPACE_A32, 0x60U,
                            &cards[0], &k_dummy_ops, NULL) == IVORY_ERR_INVALID_ARG);

    /* Reserved Solstice slave trigger vector 0x5F MUST be rejected */
    assert(vme_bus_register(board->vme, UINT32_C(0x10000000), 0x1000U, VME_ASPACE_A32,
                            (uint8_t)VME_RESERVED_SLAVE_VECTOR,
                            &cards[0], &k_dummy_ops, NULL) == IVORY_ERR_INVALID_ARG);
    assert(vme_bus_slot_count(board->vme) == 0U);

    /* Register slot 0 at [0x2000_1000 .. 0x2000_2000) */
    uint32_t s0 = 99U;
    assert(vme_bus_register(board->vme, UINT32_C(0x20001000), 0x1000U, VME_ASPACE_A32, 0x60U,
                            &cards[0], &k_dummy_ops, &s0) == IVORY_OK);
    assert(s0 == 0U && vme_bus_slot_count(board->vme) == 1U);

    /* Overlap rejection: exact, partial-low, partial-high, enclosed, enclosing */
    assert(vme_bus_register(board->vme, UINT32_C(0x20001000), 0x1000U, VME_ASPACE_A32, 0x61U,
                            &cards[1], &k_dummy_ops, NULL) == IVORY_ERR_INVALID_ARG);
    assert(vme_bus_register(board->vme, UINT32_C(0x20000800), 0x1000U, VME_ASPACE_A32, 0x61U,
                            &cards[1], &k_dummy_ops, NULL) == IVORY_ERR_INVALID_ARG);
    assert(vme_bus_register(board->vme, UINT32_C(0x20001FFF), 0x0100U, VME_ASPACE_A32, 0x61U,
                            &cards[1], &k_dummy_ops, NULL) == IVORY_ERR_INVALID_ARG);
    assert(vme_bus_register(board->vme, UINT32_C(0x20001200), 0x0200U, VME_ASPACE_A32, 0x61U,
                            &cards[1], &k_dummy_ops, NULL) == IVORY_ERR_INVALID_ARG);
    assert(vme_bus_register(board->vme, UINT32_C(0x20000000), 0x4000U, VME_ASPACE_A32, 0x61U,
                            &cards[1], &k_dummy_ops, NULL) == IVORY_ERR_INVALID_ARG);

    /* Adjacent non-overlapping ranges succeed */
    uint32_t s1 = 99U, s2 = 99U;
    assert(vme_bus_register(board->vme, UINT32_C(0x20000000), 0x1000U, VME_ASPACE_A32, 0x61U,
                            &cards[1], &k_dummy_ops, &s1) == IVORY_OK);
    assert(vme_bus_register(board->vme, UINT32_C(0x20002000), 0x1000U, VME_ASPACE_A32, 0x62U,
                            &cards[2], &k_dummy_ops, &s2) == IVORY_OK);

    /* Fill remaining slots up to VME_MAX_DEVICES (8) */
    for (uint32_t i = 3U; i < VME_MAX_DEVICES; i++) {
        uint32_t si = 99U;
        assert(vme_bus_register(board->vme, UINT32_C(0x30000000) + i * 0x1000U, 0x1000U,
                                VME_ASPACE_A32, (uint8_t)(0x70U + i),
                                &cards[i], &k_dummy_ops, &si) == IVORY_OK);
        assert(si == i);
    }
    assert(vme_bus_slot_count(board->vme) == VME_MAX_DEVICES);

    /* 9th registration fails */
    assert(vme_bus_register(board->vme, UINT32_C(0x40000000), 0x1000U, VME_ASPACE_A32, 0x7FU,
                            &cards[VME_MAX_DEVICES], &k_dummy_ops, NULL) == IVORY_ERR_INVALID_ARG);

    /* Slot info, display info, render_rgba, tick, reset */
    VmeSlotInfo info;
    assert(vme_bus_get_slot_info(board->vme, 0U, &info));
    assert(info.occupied && info.slot_index == 0U && info.base_addr == UINT32_C(0x20001000) &&
           info.size_bytes == 0x1000U && info.irq_vector == 0x60U &&
           strcmp(info.name, "DummyVME") == 0);

    VmeDisplayInfo dinfo;
    assert(vme_bus_get_display_info(board->vme, 0U, 0U, &dinfo));
    assert(dinfo.active && dinfo.width == 640U && dinfo.height == 480U && dinfo.bpp == 8U &&
           strcmp(dinfo.label, "DummyColor") == 0);
    assert(!vme_bus_get_display_info(board->vme, 0U, 1U, &dinfo));

    uint32_t pixels[4] = {0};
    assert(vme_bus_render_rgba(board->vme, 0U, 0U, pixels, 4U));
    assert(pixels[0] == UINT32_C(0xFF112233) && pixels[3] == UINT32_C(0xFFAABBCC));

    merlin_tick(board, NULL, 250U);
    assert(cards[0].tick_count == 1U && cards[0].tick_us == 250U);

    merlin_warm_reset(board);
    assert(cards[0].reset_count == 1U && vme_bus_slot_count(board->vme) == VME_MAX_DEVICES);

    /* Unregister slot 1 -> calls destroy and frees slot for reuse */
    assert(vme_bus_unregister(board->vme, s1) == IVORY_OK);
    assert(cards[1].destroy_count == 1U);
    assert(vme_bus_slot_count(board->vme) == VME_MAX_DEVICES - 1U);
    assert(!vme_bus_get_slot_info(board->vme, s1, &info));
    assert(vme_bus_unregister(board->vme, s1) == IVORY_ERR_INVALID_ARG);

    uint32_t reused = 99U;
    assert(vme_bus_register(board->vme, UINT32_C(0x40000000), 0x1000U, VME_ASPACE_A32, 0x7FU,
                            &cards[VME_MAX_DEVICES], &k_dummy_ops, &reused) == IVORY_OK);
    assert(reused == s1);

    merlin_destroy(board);
    assert(board->vme == NULL);
    assert(cards[0].destroy_count == 1U && cards[VME_MAX_DEVICES].destroy_count == 1U);
    free(board);
    printf("PASS: test_registry_overlaps_reserved_vector_and_lifecycle\n");
}

/* ========================================================================== *
 * 5. VME IRQ1..7 Active-Low VIC ICRs, Merlin vme_hp/vme_lp & IACK (val=8)    *
 * ========================================================================== */

static void test_vme_irq_aggregation_and_iack(void) {
    MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    assert(board != NULL);
    merlin_init(board, true);

    /* Power-on defaults: VIC068 ICR1..7 have bit 7 = 1 (active-low disabled/masked) */
    for (uint32_t lvl = 1U; lvl <= 7U; lvl++) {
        assert((io_read32(board, MERLIN_VME_VIC_BASE_PMA + lvl) & 0x80U) == 0x80U);
    }

    DummyVmeCard card_lo, card_hi, card_badvec;
    memset(&card_lo, 0, sizeof(card_lo));
    memset(&card_hi, 0, sizeof(card_hi));
    memset(&card_badvec, 0, sizeof(card_badvec));
    card_lo.base_addr = UINT32_C(0x10000000);
    card_lo.irq_vector = 0x63U;
    card_lo.auto_clear_irq_on_ack = true;

    card_hi.base_addr = UINT32_C(0x10010000);
    card_hi.irq_vector = 0x66U;
    card_hi.auto_clear_irq_on_ack = true;

    card_badvec.base_addr = UINT32_C(0x10020000);
    card_badvec.irq_vector = (uint8_t)VME_RESERVED_SLAVE_VECTOR; /* attempts dynamic #x5F */
    card_badvec.auto_clear_irq_on_ack = true;

    assert(vme_bus_register(board->vme, card_lo.base_addr, DUMMY_CARD_MEM_SIZE,
                            VME_ASPACE_A32, 0U, &card_lo, &k_dummy_ops, NULL) == IVORY_OK);
    assert(vme_bus_register(board->vme, card_hi.base_addr, DUMMY_CARD_MEM_SIZE,
                            VME_ASPACE_A32, 0U, &card_hi, &k_dummy_ops, NULL) == IVORY_OK);
    assert(vme_bus_register(board->vme, card_badvec.base_addr, DUMMY_CARD_MEM_SIZE,
                            VME_ASPACE_A32, 0U, &card_badvec, &k_dummy_ops, NULL) == IVORY_OK);

    /* Enable Merlin-II vme_lp (<2>) and vme_hp (<3>) in 0x0A00000C */
    io_write32(board, MERLIN_IRQ_REG_PMA, UINT32_C(0x0C));

    /* Card Lo asserts IRQ3 (bit 2), Card Hi asserts IRQ6 (bit 5) */
    card_lo.irq_mask = (uint8_t)(1U << (3U - 1U));
    card_hi.irq_mask = (uint8_t)(1U << (6U - 1U));
    merlin_refresh_irq_cache(board);

    /* Both ICR3 & ICR6 still have bit 7 = 1 (masked) -> neither vme_lp nor vme_hp asserted */
    assert((io_read32(board, MERLIN_IRQ_REG_PMA) & UINT32_C(0x0C)) == 0U);
    assert(!merlin_irq_asserted(board));

    /* Enable IRQ3 with local IPL 2 (bit 7 = 0 -> 0x02) -> routes to Merlin-II vme_lp (<2>) */
    io_write32(board, MERLIN_VME_VIC_ICR3_PMA, 0x02U);
    assert((io_read32(board, MERLIN_IRQ_REG_PMA) & UINT32_C(0x0C)) == UINT32_C(0x04));
    assert(merlin_irq_asserted(board));
    assert(merlin_high_prio_irq_asserted(board));

    /* Enable IRQ6 with local IPL 4 (bit 7 = 0 -> 0x04) -> routes to Merlin-II vme_hp (<3>) too */
    io_write32(board, MERLIN_VME_VIC_ICR6_PMA, 0x04U);
    assert((io_read32(board, MERLIN_IRQ_REG_PMA) & UINT32_C(0x0C)) == UINT32_C(0x0C));

    /* Mask IRQ6 again (bit 7 = 1 -> 0x84) -> vme_hp drops, vme_lp stays up */
    io_write32(board, MERLIN_VME_VIC_ICR6_PMA, 0x84U);
    assert((io_read32(board, MERLIN_IRQ_REG_PMA) & UINT32_C(0x0C)) == UINT32_C(0x04));

    /* Re-enable both IRQ3 & IRQ6 at local IPL 4 (Genera standard Merlin-II VME IPL 4) */
    io_write32(board, MERLIN_VME_VIC_ICR3_PMA, 0x04U);
    io_write32(board, MERLIN_VME_VIC_ICR6_PMA, 0x04U);
    assert((io_read32(board, MERLIN_IRQ_REG_PMA) & UINT32_C(0x0C)) == UINT32_C(0x08));

    /* Merlin-II IACK cycle: polled_am IA=0 (bit 13 = 0), write val=8 to 0x88000100 */
    io_write32(board, MERLIN_VME_POLLED_AM_PMA, make_polled_am(1U, false, false));

    /* 1st IACK: highest-priority pending enabled IRQ is level 6 -> Card Hi (vector 0x66) */
    io_write32(board, MERLIN_VME_POLLED_READ_PMA, 8U);
    assert(io_read32(board, MERLIN_VME_POLLED_DATA_PMA) == 0x66U);
    assert(card_hi.ack_count == 1U && card_hi.last_ack_level == 6U);
    assert(card_hi.irq_mask == 0U);
    assert((io_read32(board, MERLIN_VME_VIC_BESR_PMA) & VIC_BESR_MASK_GENERA) == 0U);
    /* IRQ3 is still pending */
    assert((io_read32(board, MERLIN_IRQ_REG_PMA) & UINT32_C(0x08)) == UINT32_C(0x08));

    /* 2nd IACK: next highest pending enabled IRQ is level 3 -> Card Lo (vector 0x63) */
    io_write32(board, MERLIN_VME_POLLED_READ_PMA, 8U);
    assert(io_read32(board, MERLIN_VME_POLLED_DATA_PMA) == 0x63U);
    assert(card_lo.ack_count == 1U && card_lo.last_ack_level == 3U);
    assert(card_lo.irq_mask == 0U);
    assert((io_read32(board, MERLIN_IRQ_REG_PMA) & UINT32_C(0x0C)) == 0U);
    assert(!merlin_irq_asserted(board));

    /* Dynamic #x5F vector returned by ack_irq MUST be rejected (latches VME_BERR) */
    card_badvec.irq_mask = (uint8_t)(1U << (5U - 1U));
    io_write32(board, MERLIN_VME_VIC_ICR5_PMA, 0x04U);
    io_write32(board, MERLIN_VME_POLLED_READ_PMA, 8U);
    assert((io_read32(board, MERLIN_VME_VIC_BESR_PMA) & VIC_BESR_VME_BERR) == VIC_BESR_VME_BERR);
    assert(io_read32(board, MERLIN_VME_POLLED_DATA_PMA) == 0U);
    io_write32(board, MERLIN_VME_VIC_BESR_PMA, 0U);
    card_badvec.irq_mask = 0U;

    /* Static irq_vector fallback (ack_irq == NULL) */
    DummyVmeCard card_static;
    memset(&card_static, 0, sizeof(card_static));
    card_static.base_addr = UINT32_C(0x10030000);
    card_static.irq_mask  = (uint8_t)(1U << (4U - 1U));
    assert(vme_bus_register(board->vme, card_static.base_addr, DUMMY_CARD_MEM_SIZE,
                            VME_ASPACE_A32, 0x64U, &card_static, &k_dummy_static_vec_ops,
                            NULL) == IVORY_OK);
    io_write32(board, MERLIN_VME_VIC_ICR4_PMA, 0x04U);
    io_write32(board, MERLIN_VME_POLLED_READ_PMA, 8U);
    assert(io_read32(board, MERLIN_VME_POLLED_DATA_PMA) == 0x64U);
    assert((io_read32(board, MERLIN_VME_VIC_BESR_PMA) & VIC_BESR_MASK_GENERA) == 0U);

    /* Unclaimed IACK (all pending cleared) latches VME_BERR */
    card_static.irq_mask = 0U;
    io_write32(board, MERLIN_VME_POLLED_READ_PMA, 8U);
    assert((io_read32(board, MERLIN_VME_VIC_BESR_PMA) & VIC_BESR_VME_BERR) == VIC_BESR_VME_BERR);
    assert(io_read32(board, MERLIN_VME_POLLED_DATA_PMA) == 0U);

    merlin_destroy(board);
    free(board);
    printf("PASS: test_vme_irq_aggregation_and_iack\n");
}

static IvoryWord vme_test_pack_pair(IvoryCdrCode seq, uint32_t even_hw, uint32_t odd_hw) {
    IvoryWord w;
    w.raw = ((uint64_t)(seq & 3U) << 38) |
            (UINT64_C(0x30) << 32) |
            ((uint64_t)(odd_hw & 0x3FFFFU) << 18) |
            (uint64_t)(even_hw & 0x3FFFFU);
    return w;
}

static uint32_t vme_test_hw_enc(uint8_t op, uint8_t mode, uint8_t off) {
    return ((uint32_t)op << 10) | ((uint32_t)(mode & 3U) << 8) | (uint32_t)off;
}

static uint32_t vme_test_hw_imm10(uint8_t op, uint16_t imm10) {
    return ((uint32_t)op << 10) | (uint32_t)(imm10 & 0x3FFU);
}

static void test_phase_a_fullcore_lisp_fast_cons_lockstep(void) {
    /*
     * Full-core lockstep test (real mem.o + cpu.o + isa_lisp.o across all 4 tiers)
     * verifying OP_RGETF, OP_MEMBER, OP_ASSOC, OP_SET_TO_CDR_PUSH_CAR on REAL
     * Map-Cache mapped pages (including transport_trap=1 and page-boundary CDR_NORMAL)
     * and Zone 31 RAM, ensuring lisp_fast_cons_peek_cell() & ivory_fast_cdr_read()
     * match step-oracle bit-for-bit.
     */
    const uint8_t max_tier = ivory_host_select_tier();
    const uint8_t dec_tier = ivory_host_select_decode_tier();
    const uint8_t tiers[5] = {
        255U, /* step oracle */
        (uint8_t)IVORY_ACCEL_PORTABLE64,
        (dec_tier >= (uint8_t)IVORY_ACCEL_AVX2_C)   ? (uint8_t)IVORY_ACCEL_AVX2_C   : (uint8_t)IVORY_ACCEL_PORTABLE64,
        (dec_tier >= (uint8_t)IVORY_ACCEL_AVX2_C)   ? (uint8_t)IVORY_ACCEL_AVX2_ASM : (uint8_t)IVORY_ACCEL_PORTABLE64,
        max_tier
    };

    IvoryWord ref_results[5];
    uint64_t  ref_insns = 0U;
    memset(ref_results, 0, sizeof(ref_results));

    for (size_t ti = 0U; ti < 5U; ti++) {
        MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
        IvoryMem    *mem   = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
        IvoryCpu    *cpu   = (IvoryCpu *)calloc(1U, sizeof(IvoryCpu));
        assert(board != NULL && mem != NULL && cpu != NULL);

        merlin_init(board, true);
        assert(ivory_mem_init(mem, 1024U * 256U, board) == IVORY_OK);
        if (tiers[ti] != 255U) {
            mem->dcache->accel_tier = tiers[ti];
        }
        ivory_cpu_init(cpu, mem);
        ivory_cpu_reset(cpu, UINT32_C(0xF8002000));
        cpu->cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
        cpu->zone_oldspace = (1U << 6); /* Zone 6 oldspace (lists live in Zone 2) */

        /* Map virtual pages 0x10004000 -> ppn 0x40 (transport_trap=1) and 0x10004100 -> ppn 0x41 */
        IvoryPhtEntry e0, e1;
        memset(&e0, 0, sizeof(e0));
        e0.pht1.bits.ppn = 0x40U;
        e0.pht1.bits.modified = 1U;
        e0.pht1.bits.transport_trap = 1U;
        memset(&e1, 0, sizeof(e1));
        e1.pht1.bits.ppn = 0x41U;
        e1.pht1.bits.modified = 1U;
        ivory_mem_load_map_entry(mem, UINT32_C(0x10004000), (uint32_t)e0.pht1.raw, false);
        ivory_mem_load_map_entry(mem, UINT32_C(0x10004100), (uint32_t)e1.pht1.raw, false);

        /* Plist on mapped page 0x10004000 crossing page boundary at 0x100040FF -> 0x10004100:
         * (10 100 20 200) where 0x40FE=10(CDR_NEXT), 0x40FF=100(CDR_NORMAL -> 0x4100=LIST 0x4104),
         * 0x4104=20(CDR_NEXT), 0x4105=200(CDR_NIL) */
        mem->ram[0x40FE] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 10U);
        mem->ram[0x40FF] = ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 100U);
        mem->ram[0x4100] = ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, UINT32_C(0x10004104));
        mem->ram[0x4104] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 20U);
        mem->ram[0x4105] = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 200U);

        /* Alist on mapped page 0x10004010: ((30 . 300) (40 . 400)) */
        mem->ram[0x4010] = ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, UINT32_C(0x10004020));
        mem->ram[0x4011] = ivory_make_word(IVORY_CDR_NIL, DTP_LIST, UINT32_C(0x10004024));
        mem->ram[0x4020] = ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 30U);
        mem->ram[0x4021] = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 300U);
        mem->ram[0x4024] = ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 40U);
        mem->ram[0x4025] = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 400U);

        /* Push FP+2 = plist, FP+3 = alist, FP+4 = plist copy for SET-TO-CDR-PUSH-CAR */
        assert(ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, UINT32_C(0x100040FE))) == IVORY_OK);
        assert(ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, UINT32_C(0x10004010))) == IVORY_OK);
        assert(ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NORMAL, DTP_LIST, UINT32_C(0x100040FE))) == IVORY_OK);

        /* Program at 0xF8002000:
         *  0x2000: PUSH imm 20 | RGETF FP|2       -> pushes 200, (200)
         *  0x2001: PUSH imm 200 | MEMBER FP|2     -> pushes LIST 0x10004105
         *  0x2002: PUSH imm 40 | ASSOC FP|3       -> pushes LIST 0x10004024
         *  0x2003: SET-TO-CDR-PUSH-CAR FP|4 | HALT -> pushes 10, FP|4 becomes LIST 0x100040FF (CDR_NORMAL)
         */
        mem->ram[0x2000] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                              vme_test_hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 20U),
                                              vme_test_hw_enc(OP_RGETF, IVORY_ADDR_FP, 2U));
        mem->ram[0x2001] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                              vme_test_hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 200U),
                                              vme_test_hw_enc(OP_MEMBER, IVORY_ADDR_FP, 2U));
        mem->ram[0x2002] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                              vme_test_hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 40U),
                                              vme_test_hw_enc(OP_ASSOC, IVORY_ADDR_FP, 3U));
        mem->ram[0x2003] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                              vme_test_hw_enc(OP_SET_TO_CDR_PUSH_CAR, IVORY_ADDR_FP, 4U),
                                              vme_test_hw_imm10(OP_HALT, 0U));

        if (tiers[ti] == 255U) {
            for (uint32_t s = 0U; s < 50U && !cpu->halted; s++) {
                (void)ivory_cpu_step(cpu);
            }
            assert(cpu->halted);
        } else {
            assert(ivory_cpu_run(cpu, 50U, 0U, false) == IVORY_HALTED);
        }

        IvoryWord got[5];
        for (int k = 4; k >= 0; k--) {
            assert(ivory_cpu_pop(cpu, &got[k]) == IVORY_OK);
        }
        /* got[0]=200 (rgetf val), got[1]=LIST 0x10004105 (rgetf tail),
         * got[2]=LIST 0x10004105 (member), got[3]=LIST 0x10004024 (assoc), got[4]=10 (car) */
        assert(got[0].q.data_type == DTP_FIXNUM && got[0].q.pointer == 200U);
        assert(got[1].q.data_type == DTP_LIST && got[1].q.pointer == UINT32_C(0x10004105));
        assert(got[2].q.data_type == DTP_LIST && got[2].q.pointer == UINT32_C(0x10004105));
        assert(got[3].q.data_type == DTP_LIST && got[3].q.pointer == UINT32_C(0x10004024));
        assert(got[4].q.data_type == DTP_FIXNUM && got[4].q.pointer == 10U);
        IvoryWord fp4 = {0};
        assert(ivory_cpu_read_stack(cpu, (uint32_t)cpu->fp.q.pointer + 4U, &fp4) == IVORY_OK);
        assert(fp4.q.cdr_code == IVORY_CDR_NORMAL && fp4.q.data_type == DTP_LIST &&
               fp4.q.pointer == UINT32_C(0x100040FF));

        if (ti == 0U) {
            memcpy(ref_results, got, sizeof(got));
            ref_insns = cpu->instr_count;
        } else {
            assert(memcmp(ref_results, got, sizeof(got)) == 0);
            assert(cpu->instr_count == ref_insns);
        }

        ivory_mem_destroy(mem);
        merlin_destroy(board);
        free(cpu);
        free(mem);
        free(board);
    }

    printf("PASS: test_phase_a_fullcore_lisp_fast_cons_lockstep\n");
}

static IvoryWord vme_make_array_hdr(IvoryArrayElementType elt_type, uint32_t packing,
                                    uint32_t length, uint32_t leader_len) {
    IvoryWord w;
    w.raw = 0U;
    w.q.cdr_code = IVORY_CDR_NEXT;
    w.q.data_type = DTP_HEADER_I;
    w.array_header.header_type = IVORY_HEADER_I_ARRAY;
    w.array_header.element_type = elt_type;
    w.array_header.byte_packing = packing;
    w.array_header.short_length = length;
    w.array_header.leader_length = leader_len;
    w.array_header.long_prefix_bit = 0U;
    return w;
}

static void test_phase_b_fullcore_mem_array_asm_lockstep(void) {
    /*
     * Full-core 5-tier lockstep (step, portable, avx2_c, avx2, jit)
     * verifying Wave 2.1 READ_DATA_FAST (Zones 0..30 Map-Cache + transport_trap=1),
     * SET-TO-CAR / SET-TO-CDR / SET-TO-CDR-PUSH-CAR, and Wave 2.3 AREF-1 / FAST-AREF-1
     * (ART-Q, ART-8B, ART-16B, ART-STRING, stale EVENT-COUNT) + P-DPB ephemeral barrier!
     */
    const uint8_t max_tier = ivory_host_select_tier();
    const uint8_t dec_tier = ivory_host_select_decode_tier();
    const uint8_t tiers[5] = {
        255U,
        (uint8_t)IVORY_ACCEL_PORTABLE64,
        (dec_tier >= (uint8_t)IVORY_ACCEL_AVX2_C)   ? (uint8_t)IVORY_ACCEL_AVX2_C   : (uint8_t)IVORY_ACCEL_PORTABLE64,
        (dec_tier >= (uint8_t)IVORY_ACCEL_AVX2_C)   ? (uint8_t)IVORY_ACCEL_AVX2_ASM : (uint8_t)IVORY_ACCEL_PORTABLE64,
        max_tier
    };

    IvoryWord ref_out[7];
    uint64_t  ref_insns = 0U;
    memset(ref_out, 0, sizeof(ref_out));

    for (size_t ti = 0U; ti < 5U; ti++) {
        MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
        IvoryMem    *mem   = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
        IvoryCpu    *cpu   = (IvoryCpu *)calloc(1U, sizeof(IvoryCpu));
        assert(board != NULL && mem != NULL && cpu != NULL);

        merlin_init(board, true);
        assert(ivory_mem_init(mem, 1024U * 256U, board) == IVORY_OK);
        if (tiers[ti] != 255U) {
            mem->dcache->accel_tier = tiers[ti];
        }
        ivory_cpu_init(cpu, mem);
        ivory_cpu_reset(cpu, UINT32_C(0xF8002100));
        cpu->cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
        cpu->zone_oldspace = (1U << 7);
        cpu->ephemeral_oldspace = UINT32_C(0xFFFFFFFF); /* upper half=1 oldspace, lower half=0 newspace */ /* Zone 7 oldspace; data in Zone 2 */
        cpu->scratchpad[IVORY_REG_EVENT_COUNT - 01000U] =
            ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 5U);

        /* Map virtual page 0x10004200 -> ppn 0x42 (transport_trap=1, modified=1, eph_ref=0x0F) */
        IvoryPhtEntry e0;
        memset(&e0, 0, sizeof(e0));
        e0.pht1.bits.ppn = 0x42U;
        e0.pht1.bits.modified = 1U;
        e0.pht1.bits.transport_trap = 1U;
        e0.pht1.bits.ephemeral_reference = 0x0FU;
        ivory_mem_load_map_entry(mem, UINT32_C(0x10004200), (uint32_t)e0.pht1.raw, false);

        /* Cons list at 0x10004200: (111 222 . 333) */
        mem->ram[0x4200] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 111U);
        mem->ram[0x4201] = ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 222U);
        mem->ram[0x4202] = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 333U);

        /* 1D ART-Q array at 0x10004210 (length 4) */
        mem->ram[0x4210] = vme_make_array_hdr(IVORY_ARRAY_ELT_OBJECT, 0U, 4U, 0U);
        mem->ram[0x4211] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 1001U);
        mem->ram[0x4212] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 1002U);
        mem->ram[0x4213] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 1003U);
        mem->ram[0x4214] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 1004U);

        /* 1D ART-8B fixnum array at 0x10004220 (packing=2 -> 4 bytes/word, length 8) */
        mem->ram[0x4220] = vme_make_array_hdr(IVORY_ARRAY_ELT_FIXNUM, 2U, 8U, 0U);
        mem->ram[0x4221] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x44332211));
        mem->ram[0x4222] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x88776655));

        /* 1D ART-16B fixnum array at 0x10004230 (packing=1 -> 2 halfwords/word, length 4) */
        mem->ram[0x4230] = vme_make_array_hdr(IVORY_ARRAY_ELT_FIXNUM, 1U, 4U, 0U);
        mem->ram[0x4231] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0xBEEFCAFE));

        /* 1D ART-STRING (8-bit char, packing=2) at 0x10004240 ("ABCD") */
        mem->ram[0x4240] = vme_make_array_hdr(IVORY_ARRAY_ELT_CHARACTER, 2U, 4U, 0U);
        mem->ram[0x4241] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x44434241));

        /* Frame locals: FP+2=list_a, FP+3=list_b, FP+4=list_c */
        assert(ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NORMAL, DTP_LIST, UINT32_C(0x10004200))) == IVORY_OK);
        assert(ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NIL, DTP_LIST, UINT32_C(0x10004200))) == IVORY_OK);
        assert(ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, UINT32_C(0x10004200))) == IVORY_OK);

        uint32_t pc = 0x2100U;
        /* SET-TO-CAR FP|2 -> FP|2 becomes 111 (preserving CDR_NORMAL); SET-TO-CDR FP|3 -> 0x10004201 (CDR_NIL) */
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_SET_TO_CAR, IVORY_ADDR_FP, 2U),
                                            vme_test_hw_enc(OP_SET_TO_CDR, IVORY_ADDR_FP, 3U));
        /* SET-TO-CDR-PUSH-CAR FP|4 -> pushes 111, FP|4 becomes 0x10004201; CAR FP|4 -> pushes 222 */
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_SET_TO_CDR_PUSH_CAR, IVORY_ADDR_FP, 4U),
                                            vme_test_hw_enc(OP_CAR, IVORY_ADDR_FP, 4U));
        /* AREF-1 ART-Q [2] -> 1003 */
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_ARRAY, UINT32_C(0x10004210));
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_AREF_1, IVORY_ADDR_IMMEDIATE, 2U),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        /* AREF-1 ART-8B [5] -> 0x66 */
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_ARRAY, UINT32_C(0x10004220));
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_AREF_1, IVORY_ADDR_IMMEDIATE, 5U),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        /* AREF-1 ART-16B [1] -> 0xBEEF */
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_ARRAY, UINT32_C(0x10004230));
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_AREF_1, IVORY_ADDR_IMMEDIATE, 1U),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        /* AREF-1 ART-STRING [2] -> CHAR 'C' (0x43) */
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_STRING, UINT32_C(0x10004240));
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_AREF_1, IVORY_ADDR_IMMEDIATE, 2U),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        /* SETUP-1D-ARRAY on ART-Q (pushes 4-word array reg at FP+11..FP+14; ctrl at FP+12) + FAST-AREF-1 [3] -> 1004 */
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_ARRAY, UINT32_C(0x10004210));
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_SETUP_1D_ARRAY, IVORY_ADDR_SP, 0U),
                                            vme_test_hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 3U));
        /* Stack right before SETUP-1D-ARRAY: FP+2..4 (3 locals) + 6 pushed results = FP+10 -> reg_base = FP+11 -> ctrl = FP+12! */
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_FAST_AREF_1, IVORY_ADDR_FP, 12U),
                                            vme_test_hw_imm10(OP_HALT, 0U));

        if (tiers[ti] == 255U) {
            for (uint32_t s = 0U; s < 100U && !cpu->halted; s++) {
                (void)ivory_cpu_step(cpu);
            }
            assert(cpu->halted);
        } else {
            assert(ivory_cpu_run(cpu, 100U, 0U, false) == IVORY_HALTED);
        }

        /* Collect 7 results: FAST-AREF-1(1004), ART-STRING('C'), ART-16B(0xBEEF), ART-8B(0x66), ART-Q(1003), CAR(222), PUSH-CAR(111) */
        IvoryWord got[7];
        assert(ivory_cpu_pop(cpu, &got[6]) == IVORY_OK); /* 1004 */
        /* Skip 4-word array register block */
        IvoryWord tmp = {0};
        for (int k = 0; k < 4; k++) {
            assert(ivory_cpu_pop(cpu, &tmp) == IVORY_OK);
        }
        for (int k = 5; k >= 0; k--) {
            assert(ivory_cpu_pop(cpu, &got[k]) == IVORY_OK);
        }
        assert(got[0].q.data_type == DTP_FIXNUM && got[0].q.pointer == 111U);
        assert(got[1].q.data_type == DTP_FIXNUM && got[1].q.pointer == 222U);
        assert(got[2].q.data_type == DTP_FIXNUM && got[2].q.pointer == 1003U);
        assert(got[3].q.data_type == DTP_FIXNUM && got[3].q.pointer == 0x66U);
        assert(got[4].q.data_type == DTP_FIXNUM && got[4].q.pointer == 0xBEEFU);
        assert(got[5].q.data_type == DTP_CHARACTER && got[5].q.pointer == 0x43U);
        assert(got[6].q.data_type == DTP_FIXNUM && got[6].q.pointer == 1004U);

        /* Verify FP+2 and FP+3 mutated with preserved CDR codes */
        IvoryWord fp2 = {0}, fp3 = {0};
        assert(ivory_cpu_read_stack(cpu, (uint32_t)cpu->fp.q.pointer + 2U, &fp2) == IVORY_OK);
        assert(ivory_cpu_read_stack(cpu, (uint32_t)cpu->fp.q.pointer + 3U, &fp3) == IVORY_OK);
        assert(fp2.q.cdr_code == IVORY_CDR_NORMAL && fp2.q.data_type == DTP_FIXNUM && fp2.q.pointer == 111U);
        assert(fp3.q.cdr_code == IVORY_CDR_NIL && fp3.q.data_type == DTP_LIST && fp3.q.pointer == UINT32_C(0x10004201));

        if (ti == 0U) {
            memcpy(ref_out, got, sizeof(got));
            ref_insns = cpu->instr_count;
        } else {
            assert(memcmp(ref_out, got, sizeof(got)) == 0);
            assert(cpu->instr_count == ref_insns);
        }

        ivory_mem_destroy(mem);
        merlin_destroy(board);
        free(cpu);
        free(mem);
        free(board);
    }

    printf("PASS: test_phase_b_fullcore_mem_array_asm_lockstep\n");
}

static void test_option_a_fullcore_asm_lockstep(void) {
    /*
     * Full-core 6-tier lockstep (step, portable, avx2_c, avx2, avx512_c, avx512)
     * verifying Stage 1 Option A ASM handlers on real IvoryMem + Map-Cache + dcache:
     *   - OP_BLOCK_1_READ / OP_BLOCK_1_WRITE on Merlin io_sram (0x40000000..) &
     *     monochrome VRAM (0x48000000..), preserving vram_dirty_bitmap & console.vram_dirty
     *   - OP_BLOCK_1_READ BIND_READ (cyc=2) & BIND_READ_NO_MONITOR (cyc=4) on mapped page
     *     (DTP_NULL, EVCP, DTP_LOGIC_VARIABLE, transport_trap=1)
     *   - OP_RPLACA & OP_RPLACD (CDR_NORMAL, CDR_NEXT instruction-exception trap, forwarding,
     *     dcache-hit invalidation, ephemeral_ref barrier, DTP_LOCATIVE)
     *   - OP_RGETF (found CDR_NEXT & CDR_NORMAL, not-found CDR_NIL, NIL plist, forwarding)
     *   - OP_STORE_CONDITIONAL (mapped-page CAS match + mismatch, ephemeral_ref, dcache hit)
     *   - OP_ASET_1 (ART-Q + ephemeral_ref, ART-FIXNUM, ART-16B/8B/4B/2B/1B, ART-STRING,
     *     ART-FAT-STRING, ART-BOOLEAN)
     *   - OP_PUSH_INSTANCE_VARIABLE (self.cdr==0 STRUCTURE_OFFSET writeback & self.cdr!=0,
     *     non-3 addressing mode bits)
     */
    const uint8_t max_tier = ivory_host_select_tier();
    const uint8_t dec_tier = ivory_host_select_decode_tier();
    const uint8_t tiers[5] = {
        255U,
        (uint8_t)IVORY_ACCEL_PORTABLE64,
        (dec_tier >= (uint8_t)IVORY_ACCEL_AVX2_C)   ? (uint8_t)IVORY_ACCEL_AVX2_C   : (uint8_t)IVORY_ACCEL_PORTABLE64,
        (dec_tier >= (uint8_t)IVORY_ACCEL_AVX2_C)   ? (uint8_t)IVORY_ACCEL_AVX2_ASM : (uint8_t)IVORY_ACCEL_PORTABLE64,
        max_tier
    };

    IvoryCpu  ref_cpu;
    IvoryWord ref_page44[256];
    IvoryWord ref_stk[48];
    uint32_t  ref_stk_n = 0U;
    memset(&ref_cpu, 0, sizeof(ref_cpu));
    memset(ref_page44, 0, sizeof(ref_page44));
    memset(ref_stk, 0, sizeof(ref_stk));

    for (size_t ti = 0U; ti < 5U; ti++) {
        MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
        IvoryMem    *mem   = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
        IvoryCpu    *cpu   = (IvoryCpu *)calloc(1U, sizeof(IvoryCpu));
        assert(board != NULL && mem != NULL && cpu != NULL);

        merlin_init(board, true);
        assert(ivory_mem_init(mem, 1024U * 512U, board) == IVORY_OK);
        if (tiers[ti] != 255U) {
            mem->dcache->accel_tier = tiers[ti];
        }
        ivory_cpu_init(cpu, mem);
        ivory_cpu_reset(cpu, UINT32_C(0xF8002200));
        cpu->cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
        cpu->zone_oldspace = (1U << 7);
        cpu->ephemeral_oldspace = UINT32_C(0xFFFFFFFF); /* upper half=1 oldspace, lower half=0 newspace */

        /* Setup a small PHT so ephemeral_ref write barriers can sync back to PHT1 */
        uint32_t pht_pma = 0x00010000U;
        uint32_t num_buckets = 16U;
        uint32_t bucket_mask = (num_buckets - 1U) << 3;
        cpu->scratchpad[IVORY_REG_PHT_BASE - 01000U] =
            ivory_make_word(IVORY_CDR_NEXT, DTP_PHYSICAL_ADDRESS, pht_pma);
        cpu->scratchpad[IVORY_REG_PHT_MASK - 01000U] =
            ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (num_buckets - 1U) << 3);
        for (uint32_t i = 0U; i < num_buckets * 4U; i++) {
            IvoryPhtEntry inv;
            inv.pht0.raw = 0U;
            inv.pht0.bits.vpn = IVORY_PHT_INVALID_VPN;
            inv.pht0.bits.fault_request = 1U;
            inv.pht0.bits.data_type = DTP_FIXNUM;
            inv.pht0.bits.end_collision_chain = 1U;
            inv.pht1.raw = 0U;
            inv.pht1.bits.data_type = DTP_FIXNUM;
            mem->ram[pht_pma + i * 2U].raw = inv.pht0.raw;
            mem->ram[pht_pma + i * 2U + 1U].raw = inv.pht1.raw;
        }

        /* Map virtual page 0x10004400 -> ppn 0x44 (transport_trap=1, modified=1, eph_ref=0x01)
         * and populate its PHT entry so ephemeral_ref updates on group 2 (0x04) succeed cleanly! */
        uint32_t vpage = UINT32_C(0x10004400);
        uint32_t ppn44 = 0x44U;
        IvoryPhtEntry e44;
        memset(&e44, 0, sizeof(e44));
        e44.pht0.bits.vpn = vpage >> 8;
        e44.pht0.bits.data_type = DTP_FIXNUM;
        e44.pht0.bits.end_collision_chain = 1U;
        e44.pht1.bits.ppn = ppn44;
        e44.pht1.bits.modified = 1U;
        e44.pht1.bits.transport_trap = 1U;
        e44.pht1.bits.ephemeral_reference = 0x01U;
        e44.pht1.bits.data_type = DTP_FIXNUM;
        uint32_t bkt = ivory_pht_hash(vpage) & bucket_mask;
        mem->ram[pht_pma + bkt].raw = e44.pht0.raw;
        mem->ram[pht_pma + bkt + 1U].raw = e44.pht1.raw;
        ivory_mem_load_map_entry(mem, vpage, (uint32_t)e44.pht1.raw, false);

        /* Pre-seed io_sram & monochrome VRAM */
        mem->io_sram[0x0010] = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, UINT32_C(0x5CA1AB1E));
        mem->vram[0x0100]    = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x0F0F55AA));

        /* Mapped page 0x10004400 (ppn 0x44) test data:
         *  +0x00..0x02: BIND_READ / BIND_READ_NO_MONITOR cells (NULL, EVCP, LOGIC_VAR)
         *  +0x10..0x11: cons cell (CDR_NORMAL) for RPLACA + RPLACD + ephemeral_ref
         *  +0x12..0x13: forwarded cons cell (0x12 = ONE_Q_FWD -> 0x14; 0x14 = CDR_NORMAL, 0x15 = old_cdr)
         *  +0x16:       locative cell for RPLACD(DTP_LOCATIVE)
         *  +0x20..0x29: plist for RGETF (10->100 via CDR_NEXT; 20->200 via CDR_NORMAL -> 0x26; 30->300 via ONE_Q_FWD)
         *  +0x30:       CAS cell for STORE_CONDITIONAL (initial 777, CDR_NORMAL)
         *  +0x40..0x44: ART-Q (len 4)
         *  +0x48..0x4B: ART-FIXNUM (packing=0, len 3)
         *  +0x50..0x51: ART-16B (packing=1, len 4)
         *  +0x54..0x55: ART-8B (packing=2, len 8)
         *  +0x58..0x59: ART-4B (packing=3, len 8)
         *  +0x5C..0x5D: ART-2B (packing=4, len 16)
         *  +0x60..0x61: ART-1B (packing=5, len 32)
         *  +0x64..0x65: ART-STRING (8-bit char, packing=2, len 4)
         *  +0x68..0x69: ART-FAT-STRING (16-bit char, packing=1, len 4)
         *  +0x6C..0x6D: ART-BOOLEAN (1-bit bool, packing=5, len 32)
         *  +0x80..0x83: Instance object (0x80=HEADER_P, +1=slot1=1111, +2=slot2=2222)
         *  +0x90..0x92: Mapping table (0x90=FIXNUM 1, 0x91=FIXNUM 2)
         */
        mem->ram[0x4400] = ivory_make_word(IVORY_CDR_NORMAL, DTP_NULL, vpage + 0x00U);
        mem->ram[0x4401] = ivory_make_word(IVORY_CDR_NIL, DTP_EXTERNAL_VALUE_CELL_POINTER, vpage + 0x10U);
        mem->ram[0x4402] = ivory_make_word(IVORY_CDR_NEXT, DTP_LOGIC_VARIABLE, vpage + 0x02U);

        mem->ram[0x4410] = ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 11U);
        mem->ram[0x4411] = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 22U);
        mem->ram[0x4412] = ivory_make_word(IVORY_CDR_NORMAL, DTP_ELEMENT_FORWARD, vpage + 0x14U);
        mem->ram[0x4413] = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 999U);
        mem->ram[0x4414] = ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 33U);
        mem->ram[0x4415] = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 44U);
        mem->ram[0x4416] = ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 55U);
        /* 0x4418: CDR_NEXT cons cell to test RPLACD trap fallback */
        mem->ram[0x4418] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 66U);
        mem->ram[0x4419] = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 77U);

        /* Plist at 0x10004420: (10 100 20 200 30 300) with CDR_NEXT, CDR_NORMAL, and ONE_Q_FWD! */
        mem->ram[0x4420] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 10U);
        mem->ram[0x4421] = ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 100U);
        mem->ram[0x4422] = ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, vpage + 0x24U);
        mem->ram[0x4424] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 20U);
        mem->ram[0x4425] = ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 200U);
        mem->ram[0x4426] = ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, vpage + 0x28U);
        mem->ram[0x4428] = ivory_make_word(IVORY_CDR_NEXT, DTP_ONE_Q_FORWARD, vpage + 0x2CU);
        mem->ram[0x4429] = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 300U);
        mem->ram[0x442C] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 30U);

        /* CAS cell at 0x10004430 */
        mem->ram[0x4430] = ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 777U);

        /* Arrays for OP_ASET_1 */
        mem->ram[0x4440] = vme_make_array_hdr(IVORY_ARRAY_ELT_OBJECT, 0U, 4U, 0U);
        mem->ram[0x4441] = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 1U);
        mem->ram[0x4442] = ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 2U);
        mem->ram[0x4448] = vme_make_array_hdr(IVORY_ARRAY_ELT_FIXNUM, 0U, 3U, 0U);
        mem->ram[0x4449] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 10U);
        mem->ram[0x4450] = vme_make_array_hdr(IVORY_ARRAY_ELT_FIXNUM, 1U, 4U, 0U);
        mem->ram[0x4451] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x11112222));
        mem->ram[0x4454] = vme_make_array_hdr(IVORY_ARRAY_ELT_FIXNUM, 2U, 8U, 0U);
        mem->ram[0x4455] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x44332211));
        mem->ram[0x4458] = vme_make_array_hdr(IVORY_ARRAY_ELT_FIXNUM, 3U, 8U, 0U);
        mem->ram[0x4459] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x76543210));
        mem->ram[0x445C] = vme_make_array_hdr(IVORY_ARRAY_ELT_FIXNUM, 4U, 16U, 0U);
        mem->ram[0x445D] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);
        mem->ram[0x4460] = vme_make_array_hdr(IVORY_ARRAY_ELT_FIXNUM, 5U, 32U, 0U);
        mem->ram[0x4461] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);
        mem->ram[0x4464] = vme_make_array_hdr(IVORY_ARRAY_ELT_CHARACTER, 2U, 4U, 0U);
        mem->ram[0x4465] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x44434241));
        mem->ram[0x4468] = vme_make_array_hdr(IVORY_ARRAY_ELT_CHARACTER, 1U, 4U, 0U);
        mem->ram[0x4469] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x00420041));
        mem->ram[0x446C] = vme_make_array_hdr(IVORY_ARRAY_ELT_BOOLEAN, 5U, 32U, 0U);
        mem->ram[0x446D] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);

        /* Instance at 0x10004480 + 1D ART-Q mapping table at 0x10004490 */
        mem->ram[0x4480] = ivory_make_word(IVORY_CDR_NEXT, DTP_HEADER_P, 0U);
        mem->ram[0x4481] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 1111U);
        mem->ram[0x4482] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 2222U);
        mem->ram[0x4490] = vme_make_array_hdr(IVORY_ARRAY_ELT_OBJECT, 0U, 2U, 0U);
        mem->ram[0x4491] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 1U);
        mem->ram[0x4492] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 2U);

        /* Frame locals: FP+2 = mapping-table (DTP_ARRAY), FP+3 = self (CDR_NEXT=0 -> triggers
         * STRUCTURE_OFFSET + CDR_NIL writeback!), FP+4 = plist, FP+5 = NIL */
        assert(ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_ARRAY, vpage + 0x90U)) == IVORY_OK);
        assert(ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_INSTANCE, vpage + 0x80U)) == IVORY_OK);
        assert(ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, vpage + 0x20U)) == IVORY_OK);
        assert(ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_NIL, UINT32_C(0xF8041200))) == IVORY_OK);
        cpu->cr.bits.argument_size = 4U;
        cpu->lp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, (uint32_t)cpu->fp.q.pointer + 4U);

        /* Plant a fake dcache tag for ppn44 so writes must invalidate it cleanly! */
        uint32_t dc_set = ivory_dcache_set_idx(ppn44);
        mem->dcache->ppn_tags[dc_set][1] = ppn44 | IVORY_DCACHE_TT_FLAG;

        /* Trap handler for OP_RPLACD on CDR_NEXT (instruction exception vector 0o4000 + OP_RPLACD) */
        uint32_t rplacd_vec = IVORY_TRAP_INSTR_EXCEPTION_BASE + (uint32_t)OP_RPLACD;
        mem->ram[0x40000U + rplacd_vec] =
            ivory_make_word((IvoryCdrCode)IVORY_TRAP_MODE_EMULATOR, DTP_EVEN_PC, UINT32_C(0xF8002380));
        mem->ram[0x2380] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                              vme_test_hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 0x5AU),
                                              vme_test_hw_imm10(OP_HALT, 0U));

        /* Clear VRAM dirty tracking right before execution */
        ivory_mem_clear_dirty_bitmaps(mem);
        board->console.vram_dirty = false;
        board->vram_write_count = 0U;
        board->mmio_activity_count = 0U;

        uint32_t pc = 0x2200U;
        /* 1. BLOCK_1_READ io_sram & BLOCK_1_WRITE io_sram */
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_PHYSICAL_ADDRESS, MERLIN_IO_BOARD0_BASE_PMA + 0x0010U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_BAR_1),
                                            vme_test_hw_imm10(OP_BLOCK_1_READ, (uint16_t)(IVORY_MEM_RAW_READ << 6)));
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_BLOCK_1_WRITE, IVORY_ADDR_IMMEDIATE, 0x33U),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        /* 2. BLOCK_1_READ VRAM & BLOCK_1_WRITE VRAM (verifies dirty bitmap + console.vram_dirty!) */
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_PHYSICAL_ADDRESS, MERLIN_VRAM_BASE_PMA + 0x0100U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_BAR_1),
                                            vme_test_hw_imm10(OP_BLOCK_1_READ, (uint16_t)(IVORY_MEM_RAW_READ << 6)));
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_BLOCK_1_WRITE, IVORY_ADDR_IMMEDIATE, 0x77U),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        /* 3. BLOCK_1_READ BIND_READ (cyc=2) on NULL & EVCP, BIND_READ_NO_MONITOR (cyc=4) on LOGIC_VAR */
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, vpage + 0x00U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_BAR_1),
                                            vme_test_hw_imm10(OP_BLOCK_1_READ, (uint16_t)(IVORY_MEM_BIND_READ << 6)));
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_imm10(OP_BLOCK_1_READ, (uint16_t)(IVORY_MEM_BIND_READ << 6)),
                                            vme_test_hw_imm10(OP_BLOCK_1_READ, (uint16_t)(IVORY_MEM_BIND_READ_NO_MONITOR << 6)));
        /* 4. RPLACA on CDR_NORMAL cons + RPLACD on CDR_NORMAL cons with ephemeral group 2 ptr +
         *    RPLACD on forwarded cons + RPLACD on DTP_LOCATIVE */
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LIST, vpage + 0x10U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_RPLACA, IVORY_ADDR_IMMEDIATE, 12U),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LIST, vpage + 0x10U);
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LIST, (2U << 24) | 0x44U); /* ephemeral group 2! */
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_RPLACD, IVORY_ADDR_SP, 0U),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LIST, vpage + 0x12U); /* forwarded! */
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_RPLACD, IVORY_ADDR_IMMEDIATE, 45U),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, vpage + 0x16U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_RPLACD, IVORY_ADDR_IMMEDIATE, 56U),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        /* 5. RGETF: key=20 (CDR_NORMAL), key=30 (forwarding), key=99 (not-found), NIL plist */
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 20U),
                                            vme_test_hw_enc(OP_RGETF, IVORY_ADDR_FP, 4U));
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 30U),
                                            vme_test_hw_enc(OP_RGETF, IVORY_ADDR_FP, 4U));
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 99U),
                                            vme_test_hw_enc(OP_RGETF, IVORY_ADDR_FP, 4U));
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 10U),
                                            vme_test_hw_enc(OP_RGETF, IVORY_ADDR_FP, 5U));
        /* 6. STORE_CONDITIONAL on mapped page 0x10004430 (match -> ephemeral group 3 ptr, then mismatch) */
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, vpage + 0x30U);
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, 777U);
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LIST, (3U << 24) | 0x88U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_STORE_CONDITIONAL, IVORY_ADDR_SP, 0U),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, vpage + 0x30U);
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, 777U);
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, 888U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_STORE_CONDITIONAL, IVORY_ADDR_SP, 0U),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        /* 7. OP_ASET_1 across all element types / packings (stack: [val, array], operand=index) */
        /* ART-Q [1] = fixnum 901 */
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, 901U);
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_ARRAY, vpage + 0x40U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_ASET_1, IVORY_ADDR_IMMEDIATE, 1U),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        /* ART-FIXNUM [0] = 0x1234 */
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, 0x1234U);
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_ARRAY, vpage + 0x48U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_ASET_1, IVORY_ADDR_IMMEDIATE, 0U),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        /* ART-16B [1] = 0xBEEF */
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, 0xBEEFU);
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_ARRAY, vpage + 0x50U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_ASET_1, IVORY_ADDR_IMMEDIATE, 1U),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        /* ART-8B [2] = 0xAB */
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, 0xABU);
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_ARRAY, vpage + 0x54U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_ASET_1, IVORY_ADDR_IMMEDIATE, 2U),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        /* ART-4B [3] = 0xE */
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, 0x0EU);
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_ARRAY, vpage + 0x58U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_ASET_1, IVORY_ADDR_IMMEDIATE, 3U),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        /* ART-2B [5] = 3 */
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, 3U);
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_ARRAY, vpage + 0x5CU);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_ASET_1, IVORY_ADDR_IMMEDIATE, 5U),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        /* ART-1B [7] = 1 */
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, 1U);
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_ARRAY, vpage + 0x60U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_ASET_1, IVORY_ADDR_IMMEDIATE, 7U),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        /* ART-STRING [1] = CHAR 'Z' (0x5A) */
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_CHARACTER, 0x5AU);
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_STRING, vpage + 0x64U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_ASET_1, IVORY_ADDR_IMMEDIATE, 1U),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        /* ART-FAT-STRING [1] = CHAR 0x1234 */
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_CHARACTER, 0x1234U);
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_STRING, vpage + 0x68U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_ASET_1, IVORY_ADDR_IMMEDIATE, 1U),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        /* ART-BOOLEAN [3] = T (non-NIL -> bit 3 = 1) */
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_SYMBOL, UINT32_C(0xF8041208));
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_ARRAY, vpage + 0x6CU);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_ASET_1, IVORY_ADDR_IMMEDIATE, 3U),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        /* 8. OP_PUSH_INSTANCE_VARIABLE: first with self.cdr==0 (mode=1, idx=0 -> 1111 + CDR_NIL writeback),
         *    second with self.cdr==CDR_NIL (mode=2, idx=1 -> 2222) */
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_PUSH_INSTANCE_VARIABLE, 1U, 0U),
                                            vme_test_hw_enc(OP_PUSH_INSTANCE_VARIABLE, 2U, 1U));
        /* 9. OP_RPLACD on CDR_NEXT cons cell (0x10004418) -> bails to C and takes instr-exception trap -> 0x2380 HALT! */
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LIST, vpage + 0x18U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_RPLACD, IVORY_ADDR_IMMEDIATE, 88U),
                                            vme_test_hw_imm10(OP_HALT, 0U));

        if (tiers[ti] == 255U) {
            for (uint32_t s = 0U; s < 300U && !cpu->halted; s++) {
                (void)ivory_cpu_step(cpu);
            }
            assert(cpu->halted);
        } else {
            assert(ivory_cpu_run(cpu, 300U, 0U, false) == IVORY_HALTED);
        }

        /* Verify VRAM dirty tracking & io_sram writes */
        assert(mem->io_sram[0x0011].q.pointer == 0x33U);
        assert(mem->vram[0x0101].q.pointer == 0x77U);
        assert((mem->vram_dirty_bitmap[0] & (UINT64_C(1) << 1)) != 0U);
        assert(__atomic_load_n(&board->console.vram_dirty, __ATOMIC_ACQUIRE) == true);
        assert(board->vram_write_count == 1U);
        assert(board->mmio_activity_count == 0U);

        /* Verify dcache tag for ppn44 was invalidated by writes! */
        assert(mem->dcache->ppn_tags[dc_set][1] == IVORY_DCACHE_EMPTY_PPN);
        /* Verify ephemeral_ref updated for group 2 (0x04) & group 3 (0x08) in map_cache + PHT1 */
        assert((mem->map_cache[(vpage >> 8) & (IVORY_EMU_MAP_CACHE_SIZE - 1U)].ephemeral_ref & 0x0CU) == 0x0CU);
        assert((mem->ram[pht_pma + bkt + 1U].raw & 0x0CU) == 0x0CU);

        /* Verify memory mutations */
        assert(mem->ram[0x4410].q.cdr_code == IVORY_CDR_NORMAL && mem->ram[0x4410].q.pointer == 12U);
        assert(mem->ram[0x4411].q.cdr_code == IVORY_CDR_NIL && mem->ram[0x4411].q.data_type == DTP_LIST &&
               mem->ram[0x4411].q.pointer == ((2U << 24) | 0x44U));
        assert(mem->ram[0x4415].q.cdr_code == IVORY_CDR_NIL && mem->ram[0x4415].q.pointer == 45U);
        assert(mem->ram[0x4416].q.cdr_code == IVORY_CDR_NORMAL && mem->ram[0x4416].q.pointer == 56U);
        assert(mem->ram[0x4430].q.cdr_code == IVORY_CDR_NORMAL && mem->ram[0x4430].q.data_type == DTP_LIST &&
               mem->ram[0x4430].q.pointer == ((3U << 24) | 0x88U));
        assert(mem->ram[0x4442].q.cdr_code == IVORY_CDR_NORMAL && mem->ram[0x4442].q.pointer == 901U);
        assert(mem->ram[0x4449].q.pointer == 0x1234U);
        assert(mem->ram[0x4451].q.pointer == UINT32_C(0xBEEF2222));
        assert(mem->ram[0x4455].q.pointer == UINT32_C(0x44AB2211));
        assert(mem->ram[0x4459].q.pointer == UINT32_C(0x7654E210));
        assert(mem->ram[0x445D].q.pointer == (3U << 10));
        assert(mem->ram[0x4461].q.pointer == (1U << 7));
        assert(mem->ram[0x4465].q.pointer == UINT32_C(0x44435A41));
        assert(mem->ram[0x4469].q.pointer == UINT32_C(0x12340041));
        assert(mem->ram[0x446D].q.pointer == (1U << 3));

        /* Verify trap ran at 0x2380 and pushed sentinel 0x5A */
        assert(cpu->last_trap == (IvoryTrapVector)rplacd_vec);
        assert(ivory_cpu_tos(cpu).q.pointer == 0x5AU);

        /* Verify full 6-tier bit-exactness across registers, stack, and page 0x44! */
        uint32_t sp_v = (uint32_t)cpu->sp.q.pointer;
        uint32_t base_v = UINT32_C(0xF8000100);
        uint32_t nstk = (sp_v >= base_v) ? (sp_v - base_v + 1U) : 0U;
        assert(nstk <= 48U);
        IvoryWord stk[48];
        for (uint32_t k = 0U; k < nstk; k++) {
            assert(ivory_cpu_read_stack(cpu, base_v + k, &stk[k]) == IVORY_OK);
        }
        /* Verify self at FP_orig+3 had its CDR updated to CDR_NIL by OP_PUSH_INSTANCE_VARIABLE */
        assert(stk[3].q.data_type == DTP_INSTANCE && stk[3].q.cdr_code == IVORY_CDR_NIL);

        if (ti == 0U) {
            ref_cpu = *cpu;
            ref_stk_n = nstk;
            memcpy(ref_stk, stk, nstk * sizeof(IvoryWord));
            memcpy(ref_page44, &mem->ram[0x4400], sizeof(ref_page44));
        } else {
            assert(cpu->instr_count == ref_cpu.instr_count);
            assert(cpu->cycle_count == ref_cpu.cycle_count);
            assert(cpu->pc.raw == ref_cpu.pc.raw);
            assert(cpu->sp.raw == ref_cpu.sp.raw);
            assert(cpu->fp.raw == ref_cpu.fp.raw);
            assert(cpu->lp.raw == ref_cpu.lp.raw);
            assert(cpu->cr.raw == ref_cpu.cr.raw);
            assert(cpu->bar[1].raw == ref_cpu.bar[1].raw);
            assert(cpu->last_trap == ref_cpu.last_trap);
            assert(nstk == ref_stk_n);
            assert(memcmp(ref_stk, stk, nstk * sizeof(IvoryWord)) == 0);
            assert(memcmp(ref_page44, &mem->ram[0x4400], sizeof(ref_page44)) == 0);
        }

        ivory_mem_destroy(mem);
        merlin_destroy(board);
        free(cpu);
        free(mem);
        free(board);
    }

    printf("PASS: test_option_a_fullcore_asm_lockstep\n");
}

static void test_option_b_fullcore_superinsns_lockstep(void) {
    /*
     * Full-core 6-tier lockstep (real mem.o + isa_lisp.o + cpu_zen4_loop.o)
     * verifying Stage 2 [288] PUSH_FP -> OP_SET_TAG (fast + non-fixnum tag trap)
     * and [295] OP_BLOCK_1_WRITE -> OP_BLOCK_1_WRITE on Map-Cache mapped pages
     * (with ephemeral_ref barrier + dcache PPN invalidation + page boundary).
     */
    const uint8_t max_tier = ivory_host_select_tier();
    const uint8_t dec_tier = ivory_host_select_decode_tier();
    const uint8_t tiers[5] = {
        255U,
        (uint8_t)IVORY_ACCEL_PORTABLE64,
        (dec_tier >= (uint8_t)IVORY_ACCEL_AVX2_C)   ? (uint8_t)IVORY_ACCEL_AVX2_C   : (uint8_t)IVORY_ACCEL_PORTABLE64,
        (dec_tier >= (uint8_t)IVORY_ACCEL_AVX2_C)   ? (uint8_t)IVORY_ACCEL_AVX2_ASM : (uint8_t)IVORY_ACCEL_PORTABLE64,
        max_tier
    };

    IvoryCpu  ref_cpu;
    IvoryWord ref_page[16];
    memset(&ref_cpu, 0, sizeof(ref_cpu));
    memset(ref_page, 0, sizeof(ref_page));

    for (size_t ti = 0U; ti < 5U; ti++) {
        MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
        IvoryMem    *mem   = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
        IvoryCpu    *cpu   = (IvoryCpu *)calloc(1U, sizeof(IvoryCpu));
        assert(board != NULL && mem != NULL && cpu != NULL);

        merlin_init(board, true);
        assert(ivory_mem_init(mem, 1024U * 512U, board) == IVORY_OK);
        if (tiers[ti] != 255U) {
            mem->dcache->accel_tier = tiers[ti];
        }
        ivory_cpu_init(cpu, mem);
        ivory_cpu_reset(cpu, UINT32_C(0xF8002400));
        cpu->cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
        cpu->zone_oldspace = (1U << 7);
        cpu->ephemeral_oldspace = UINT32_C(0xFFFFFFFF);

        /* Setup PHT + mapped page 0x10004600 -> ppn 0x46 (modified=1, eph_ref=0x01) */
        uint32_t pht_pma = 0x00010000U;
        uint32_t bucket_mask = 15U << 3;
        cpu->scratchpad[IVORY_REG_PHT_BASE - 01000U] =
            ivory_make_word(IVORY_CDR_NEXT, DTP_PHYSICAL_ADDRESS, pht_pma);
        cpu->scratchpad[IVORY_REG_PHT_MASK - 01000U] =
            ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, bucket_mask);
        uint32_t vpage = UINT32_C(0x10004600);
        uint32_t ppn46 = 0x46U;
        IvoryPhtEntry e46;
        memset(&e46, 0, sizeof(e46));
        e46.pht0.bits.vpn = vpage >> 8;
        e46.pht0.bits.data_type = DTP_FIXNUM;
        e46.pht0.bits.end_collision_chain = 1U;
        e46.pht1.bits.ppn = ppn46;
        e46.pht1.bits.modified = 1U;
        e46.pht1.bits.ephemeral_reference = 0x01U;
        e46.pht1.bits.data_type = DTP_FIXNUM;
        uint32_t bkt = ivory_pht_hash(vpage) & bucket_mask;
        mem->ram[pht_pma + bkt].raw = e46.pht0.raw;
        mem->ram[pht_pma + bkt + 1U].raw = e46.pht1.raw;
        ivory_mem_load_map_entry(mem, vpage, (uint32_t)e46.pht1.raw, false);

        /* FP+2 = fixnum 0x1234, FP+3 = ephemeral group 2 list ptr */
        assert(ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x1234U)) == IVORY_OK);
        assert(ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, (2U << 24) | 0x55U)) == IVORY_OK);

        uint32_t pc = 0x2400U;
        /* [288] PUSH_FP 2 -> OP_SET_TAG imm DTP_CHARACTER (012) -> pushes CHAR 0x1234 */
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                            vme_test_hw_enc(OP_SET_TAG, IVORY_ADDR_IMMEDIATE, DTP_CHARACTER));
        /* [288] PUSH_FP 2 -> OP_SET_TAG imm DTP_LOCATIVE -> pushes LOCATIVE 0x1234 */
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U),
                                            vme_test_hw_enc(OP_SET_TAG, IVORY_ADDR_IMMEDIATE, DTP_LOCATIVE));
        /* [295] BLOCK_1_WRITE -> BLOCK_1_WRITE on mapped page 0x10004600:
         * first pair: non-ephemeral writes (fast path!); second pair: ephemeral group 2 (bails -> updates PHT1!) */
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, vpage + 0x00U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_BAR_1),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_BLOCK_1_WRITE, IVORY_ADDR_IMMEDIATE, 0x11U),
                                            vme_test_hw_enc(OP_BLOCK_1_WRITE, IVORY_ADDR_IMMEDIATE, 0x22U));
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_BLOCK_1_WRITE, IVORY_ADDR_FP, 2U),
                                            vme_test_hw_enc(OP_BLOCK_1_WRITE, IVORY_ADDR_FP, 3U)); /* ephemeral group 2! */
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_JUMP, vme_test_hw_imm10(OP_HALT, 0U), 0U);

        if (tiers[ti] == 255U) {
            for (uint32_t s = 0U; s < 100U && !cpu->halted; s++) {
                (void)ivory_cpu_step(cpu);
            }
            assert(cpu->halted);
        } else {
            assert(ivory_cpu_run(cpu, 100U, 0U, false) == IVORY_HALTED);
        }

        IvoryWord w_loc = {0}, w_chr = {0};
        assert(ivory_cpu_pop(cpu, &w_loc) == IVORY_OK);
        assert(ivory_cpu_pop(cpu, &w_chr) == IVORY_OK);
        assert(w_chr.q.data_type == DTP_CHARACTER && w_chr.q.pointer == 0x1234U);
        assert(w_loc.q.data_type == DTP_LOCATIVE && w_loc.q.pointer == 0x1234U);
        assert(mem->ram[0x4600].q.pointer == 0x11U);
        assert(mem->ram[0x4601].q.pointer == 0x22U);
        assert(mem->ram[0x4602].q.pointer == 0x1234U);
        assert(mem->ram[0x4603].q.data_type == DTP_LIST && mem->ram[0x4603].q.pointer == ((2U << 24) | 0x55U));
        assert((mem->map_cache[(vpage >> 8) & (IVORY_EMU_MAP_CACHE_SIZE - 1U)].ephemeral_ref & 0x04U) != 0U);
        assert((mem->ram[pht_pma + bkt + 1U].raw & 0x04U) != 0U);

        if (ti == 0U) {
            ref_cpu = *cpu;
            memcpy(ref_page, &mem->ram[0x4600], sizeof(ref_page));
        } else {
            assert(cpu->instr_count == ref_cpu.instr_count);
            assert(cpu->cycle_count == ref_cpu.cycle_count);
            assert(cpu->pc.raw == ref_cpu.pc.raw);
            assert(cpu->sp.raw == ref_cpu.sp.raw);
            assert(cpu->bar[1].raw == ref_cpu.bar[1].raw);
            assert(memcmp(ref_page, &mem->ram[0x4600], sizeof(ref_page)) == 0);
        }

        ivory_mem_destroy(mem);
        merlin_destroy(board);
        free(cpu);
        free(mem);
        free(board);
    }

    printf("PASS: test_option_b_fullcore_superinsns_lockstep\n");
}

static void test_jit_wave2_fullcore_7tier_lockstep(void) {
    /*
     * Full-core 5-tier lockstep (step, portable, avx2_c, avx2, jit)
     * with real mem.o + isa_lisp.o + isa_sys.o + isa_stack.o + cpu_jit_x64*.o,
     * warming up the page so the JIT compiles natively (pages_compiled >= 1) and
     * verifying bit-exact parity across ALL Wave 2 ops:
     *   - OP_P_DPB (0372) (incl. ephemeral_ref update on modified pointer)
     *   - OP_MEMORY_READ_ADDRESS (0117) (direct, DTP_ONE_Q_FORWARD chain, set_cdr_next 0/1)
     *   - OP_MEMORY_WRITE (0234, RAW_WRITE) & OP_P_STORE_CONTENTS (0235, CDR preservation)
     *   - OP_BLOCK_0..3_READ_ALU (0160..0163, all 4 BARs, stack[ea] CDR preservation)
     *   - OP_BLOCK_0..3_READ_SHIFT (0124..0127, all 4 BARs, extension_reg latch, no_inc)
     *   - OP_PUSH_LEXICAL_VAR_0..7 (0020..0027, DTP_LIST + DTP_LOCATIVE, FP + SP-pop)
     *   - Coalesced OP_BLOCK_0..3_WRITE pairs (same BAR 0..3, IMM+IMM, SP-pop+SP-pop,
     *     SP-pop+SP-indexed, page boundary 0xFF->0x00, ephemeral_ref 1st & 2nd word,
     *     and dcache SMC hit overwriting currently executing JIT page!)
     *   - OP_BLOCK_1_READ_TEST (OP1_OLDSPACEP, OP1_EPHEMERALP, RESULT_CDR_LOW)
     */
    const uint8_t max_tier = ivory_host_select_tier();
    const uint8_t dec_tier = ivory_host_select_decode_tier();
    const uint8_t tiers[5] = {
        255U,
        (uint8_t)IVORY_ACCEL_PORTABLE64,
        (dec_tier >= (uint8_t)IVORY_ACCEL_AVX2_C)   ? (uint8_t)IVORY_ACCEL_AVX2_C   : (uint8_t)IVORY_ACCEL_PORTABLE64,
        (dec_tier >= (uint8_t)IVORY_ACCEL_AVX2_C)   ? (uint8_t)IVORY_ACCEL_AVX2_ASM : (uint8_t)IVORY_ACCEL_PORTABLE64,
        max_tier
    };

    IvoryCpu  ref_cpu;
    IvoryWord ref_stk[64];
    uint32_t  ref_stk_n = 0U;
    IvoryWord ref_p46[256];
    IvoryWord ref_p47[16];
    uint32_t  ref_pht1_46 = 0U;
    memset(&ref_cpu, 0, sizeof(ref_cpu));
    memset(ref_stk, 0, sizeof(ref_stk));
    memset(ref_p46, 0, sizeof(ref_p46));
    memset(ref_p47, 0, sizeof(ref_p47));

    for (size_t ti = 0U; ti < 5U; ti++) {
        MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
        IvoryMem    *mem   = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
        IvoryCpu    *cpu   = (IvoryCpu *)calloc(1U, sizeof(IvoryCpu));
        assert(board != NULL && mem != NULL && cpu != NULL);

        merlin_init(board, true);
        assert(ivory_mem_init(mem, 1024U * 512U, board) == IVORY_OK);
        if (tiers[ti] != 255U) {
            mem->dcache->accel_tier = tiers[ti];
        }
        ivory_cpu_init(cpu, mem);
        ivory_cpu_reset(cpu, UINT32_C(0xF8002500));
        cpu->cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
        cpu->zone_oldspace = (1U << 7);
        cpu->ephemeral_oldspace = UINT32_C(0xFFFFFFFF);

        /* Setup PHT + two consecutive mapped pages:
         *   vpage0 = 0x10004600 -> ppn 0x46 (modified=1, eph_ref=0x01)
         *   vpage1 = 0x10004700 -> ppn 0x47 (modified=1, eph_ref=0x01) */
        const uint32_t pht_pma = 0x00010000U;
        const uint32_t bucket_mask = 15U << 3;
        cpu->scratchpad[IVORY_REG_PHT_BASE - 01000U] =
            ivory_make_word(IVORY_CDR_NEXT, DTP_PHYSICAL_ADDRESS, pht_pma);
        cpu->scratchpad[IVORY_REG_PHT_MASK - 01000U] =
            ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, bucket_mask);

        const uint32_t vpage0 = UINT32_C(0x10004600);
        const uint32_t vpage1 = UINT32_C(0x10004700);
        uint32_t bkt0 = 0U;
        for (uint32_t p = 0U; p < 2U; p++) {
            uint32_t vp = (p == 0U) ? vpage0 : vpage1;
            uint32_t pp = (p == 0U) ? 0x46U : 0x47U;
            IvoryPhtEntry e;
            memset(&e, 0, sizeof(e));
            e.pht0.bits.vpn = vp >> 8;
            e.pht0.bits.data_type = DTP_FIXNUM;
            e.pht0.bits.end_collision_chain = 1U;
            e.pht1.bits.ppn = pp;
            e.pht1.bits.modified = 1U;
            e.pht1.bits.ephemeral_reference = 0x01U;
            e.pht1.bits.data_type = DTP_FIXNUM;
            uint32_t bkt = ivory_pht_hash(vp) & bucket_mask;
            /* Avoid bucket collision between 0x46 and 0x47 by picking next lane if needed */
            uint32_t lane = 0U;
            while (lane < 4U && mem->ram[pht_pma + bkt + lane * 2U].raw != 0U) {
                lane++;
            }
            assert(lane < 4U);
            if (lane > 0U) {
                IvoryPhtEntry prev;
                prev.pht0.raw = mem->ram[pht_pma + bkt + (lane - 1U) * 2U].raw;
                prev.pht0.bits.end_collision_chain = 0U;
                mem->ram[pht_pma + bkt + (lane - 1U) * 2U].raw = prev.pht0.raw;
            }
            mem->ram[pht_pma + bkt + lane * 2U].raw = e.pht0.raw;
            mem->ram[pht_pma + bkt + lane * 2U + 1U].raw = e.pht1.raw;
            if (p == 0U) {
                bkt0 = bkt + lane * 2U;
            }
            ivory_mem_load_map_entry(mem, vp, (uint32_t)e.pht1.raw, false);
        }

        /* Populate mapped page 0x46 test fixtures:
         *   0x4600: OP_P_DPB target (CDR_NORMAL, DTP_FIXNUM, 0x12345678)
         *   0x4601: OP_P_DPB ptr target (CDR_NIL, DTP_LIST, 0x20000044 -> deposit 0 into top bits -> Zone 0!)
         *   0x4602: OP_MEMORY_READ_ADDRESS direct word (CDR_NIL, DTP_FIXNUM, 0x777)
         *   0x4603: OP_MEMORY_READ_ADDRESS forwarding cell -> DTP_ONE_Q_FORWARD -> vpage0 + 0x04
         *   0x4604: forwarded target word (CDR_NORMAL, DTP_FIXNUM, 0x888)
         *   0x4605: OP_MEMORY_WRITE target (initially CDR_NORMAL, DTP_FIXNUM, 0x111)
         *   0x4606: OP_P_STORE_CONTENTS target (initially CDR_NIL, DTP_FIXNUM, 0x222 -> CDR_NIL MUST survive!)
         *   0x4610..0x4617: Lexical environment slots 0..7 (mixed CDRs -> PUSH_LEXICAL_VAR clears CDR!)
         *   0x4620..0x4627: BLOCK_0..3_READ_ALU / SHIFT source fixnums
         *   0x4630..0x4633: BLOCK_1_READ_TEST scavenger data (normal, non-oldspace, Zone-7 oldspace, ephemeral) */
        mem->ram[0x4600] = ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, UINT32_C(0x12345678));
        mem->ram[0x4601] = ivory_make_word(IVORY_CDR_NIL, DTP_LIST, UINT32_C(0x20000044));
        mem->ram[0x4602] = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 0x777U);
        mem->ram[0x4603] = ivory_make_word(IVORY_CDR_NEXT, DTP_ONE_Q_FORWARD, vpage0 + 0x04U);
        mem->ram[0x4604] = ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 0x888U);
        mem->ram[0x4605] = ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 0x111U);
        mem->ram[0x4606] = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 0x222U);
        for (uint32_t k = 0U; k < 8U; k++) {
            mem->ram[0x4610U + k] = ivory_make_word((IvoryCdrCode)(k & 3U), DTP_FIXNUM, 100U + k);
        }
        mem->ram[0x4620] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x0010U);
        mem->ram[0x4621] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x0020U);
        mem->ram[0x4622] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x0030U);
        mem->ram[0x4623] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x0040U);
        mem->ram[0x4624] = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, UINT32_C(0xAABBCCDD));
        mem->ram[0x4625] = ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, UINT32_C(0x11223344));
        mem->ram[0x4626] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x55667788));
        mem->ram[0x4627] = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, UINT32_C(0x99AABBCC));
        mem->ram[0x4630] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 1U);
        mem->ram[0x4631] = ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, (2U << 27) | 0x10U);
        mem->ram[0x4632] = ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, (7U << 27) | 0x20U); /* oldspace! */
        mem->ram[0x4633] = ivory_make_word(IVORY_CDR_NIL, DTP_LIST, (1U << 24) | 0x30U);  /* ephemeral + CDR_NIL! */

        /* Replacement instruction at 0x4710 for SMC coalesced BLOCK_1_WRITE test: PUSH imm 77 | HALT */
        mem->ram[0x4710] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                              vme_test_hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 77U),
                                              vme_test_hw_imm10(OP_HALT, 0U));

        /* Stack locals:
         *   FP+2 = loop counter (40 iterations -> compiles page 0x25 into JIT!)
         *   FP+3 = accumulator (CDR_NIL intentionally set so BLOCK_N_READ_ALU must preserve CDR_NIL!)
         *   FP+4 = DTP_LIST lexical env (vpage0 + 0x10)
         *   FP+5 = DTP_LOCATIVE lexical env (vpage0 + 0x10)
         *   FP+6 = ephemeral group-3 pointer (for ephemeral_ref barrier test on coalesced BLOCK_WRITE!) */
        assert(ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 40U)) == IVORY_OK);
        assert(ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 0U)) == IVORY_OK);
        assert(ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, vpage0 + 0x10U)) == IVORY_OK);
        assert(ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, vpage0 + 0x10U)) == IVORY_OK);
        assert(ivory_cpu_push(cpu, ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, (3U << 24) | 0x99U)) == IVORY_OK);

        uint32_t pc = 0x2500U;
        /* === Loop top (0x2500) === */
        /* 1. OP_P_DPB (0372): deposit 0xAB into bits [15:8] (size=8, pos=8 -> imm10=(7<<5)|8) of 0x4600 */
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 0xABU),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, vpage0 + 0x00U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_imm10(OP_P_DPB, (7U << 5) | 8U),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        /* 2. OP_MEMORY_READ_ADDRESS (0117):
         *   (a) direct DATA_READ (set_cdr_next=0) on 0x4602 (CDR_NIL) -> pushes LOCATIVE 0x4602 with CDR_NIL
         *   (b) forwarded DATA_READ (set_cdr_next=0) on 0x4603 -> follows ONE_Q_FORWARD -> LOCATIVE 0x4604 (CDR_NORMAL)
         *   (c) forwarded DATA_READ (set_cdr_next=1, fixnum_only=1) on 0x4603 -> LOCATIVE 0x4604 (CDR_NEXT) */
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, vpage0 + 0x02U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_imm10(OP_MEMORY_READ_ADDRESS, (uint16_t)(IVORY_MEM_DATA_READ << 6)),
                                            vme_test_hw_enc(OP_SET_SP_TO_ADDRESS, IVORY_ADDR_SP, 255U));
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, vpage0 + 0x03U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_imm10(OP_MEMORY_READ_ADDRESS, (uint16_t)(IVORY_MEM_DATA_READ << 6)),
                                            vme_test_hw_enc(OP_SET_SP_TO_ADDRESS, IVORY_ADDR_SP, 255U));
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, vpage0 + 0x03U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_imm10(OP_MEMORY_READ_ADDRESS,
                                                              (uint16_t)((IVORY_MEM_DATA_READ << 6) | (1U << 5) | (1U << 4))),
                                            vme_test_hw_enc(OP_SET_SP_TO_ADDRESS, IVORY_ADDR_SP, 255U));
        /* 3. OP_MEMORY_WRITE (0234, RAW_WRITE) -> 0x4605 (overwrites CDR to CDR_NEXT) &
         *    OP_P_STORE_CONTENTS (0235, CDR preservation) -> 0x4606 (preserves CDR_NIL!) */
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, vpage0 + 0x05U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_MEMORY_WRITE, IVORY_ADDR_IMMEDIATE, 0x55U),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, vpage0 + 0x06U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 0x66U),
                                            vme_test_hw_enc(OP_P_STORE_CONTENTS, IVORY_ADDR_SP, 0U));
        /* 4. OP_BLOCK_0..3_READ_ALU (0160..0163):
         *   ALU_CONTROL = Adder ADD (function_class=2 << 14, function_bits=0xA = OP1+OP2 -> 0xA800)
         *   Load BAR0..3 = 0x4620..0x4623, execute BLOCK_0..3_READ_ALU on FP+3 (preserving CDR_NIL!) */
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, UINT32_C(0xA800));
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_ALU_AND_ROTATE_CONTROL),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        for (uint32_t b = 0U; b < 4U; b++) {
            uint16_t bar_reg = (uint16_t)(IVORY_REG_BAR_0 + (b << 7));
            mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, vpage0 + 0x20U + b);
            mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                                vme_test_hw_imm10(OP_WRITE_INTERNAL_REGISTER, bar_reg),
                                                vme_test_hw_enc((uint8_t)(OP_BLOCK_0_READ_ALU + b), IVORY_ADDR_FP, 3U));
        }
        /* 5. OP_BLOCK_0..3_READ_SHIFT (0124..0127):
         *   ALU_CONTROL = byte_r=8, byte_s=15 ((15<<5)|8 = 0x1E8)
         *   Load BAR0..3 = 0x4624..0x4627; shift all 4 (BAR3 uses no_inc=1 + set_cdr_next=1 + fixnum_only=1!) */
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, (15U << 5) | 8U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_ALU_AND_ROTATE_CONTROL),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        for (uint32_t b = 0U; b < 4U; b++) {
            uint16_t bar_reg = (uint16_t)(IVORY_REG_BAR_0 + (b << 7));
            uint16_t imm_s = (uint16_t)((IVORY_MEM_DATA_READ << 6) |
                                        ((b == 3U) ? ((1U << 5) | (1U << 4) | (1U << 2)) : (1U << 4)));
            mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, vpage0 + 0x24U + b);
            mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                                vme_test_hw_imm10(OP_WRITE_INTERNAL_REGISTER, bar_reg),
                                                vme_test_hw_imm10((uint8_t)(OP_BLOCK_0_READ_SHIFT + b), imm_s));
            mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                                vme_test_hw_enc(OP_LOGXOR, IVORY_ADDR_FP, 3U),
                                                vme_test_hw_enc(OP_POP, IVORY_ADDR_FP, 3U));
        }
        /* Restore CDR_NIL on FP+3? Not needed (POP updates FP+3 cleanly across all 7 tiers!) */
        /* 6. OP_PUSH_LEXICAL_VAR_0..7 (0020..0027):
         *   0..3 via FP|4 (DTP_LIST), 4..6 via FP|5 (DTP_LOCATIVE), 7 via SP-pop! */
        for (uint32_t k = 0U; k < 7U; k++) {
            uint8_t fp_off = (k < 4U) ? 4U : 5U;
            mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                                vme_test_hw_enc((uint8_t)(OP_PUSH_LEXICAL_VAR_0 + k), IVORY_ADDR_FP, fp_off),
                                                vme_test_hw_enc(OP_ADD, IVORY_ADDR_FP, 3U));
            mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                                vme_test_hw_enc(OP_POP, IVORY_ADDR_FP, 3U),
                                                vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        }
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_PUSH, IVORY_ADDR_FP, 4U),
                                            vme_test_hw_enc(OP_PUSH_LEXICAL_VAR_7, IVORY_ADDR_SP, 0U));
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_ADD, IVORY_ADDR_FP, 3U),
                                            vme_test_hw_enc(OP_POP, IVORY_ADDR_FP, 3U));
        /* 7. Coalesced OP_BLOCK_0..3_WRITE pairs (stub_block_write_pair):
         *   (a) BAR0: IMM + IMM at 0x4640..0x4641
         *   (b) BAR1: SP-pop + SP-pop at 0x4642..0x4643 (push 0x82, push 0x81 -> writes 0x81, 0x82)
         *   (c) BAR2: SP-pop + SP-indexed (sp 255 -> sees cur_sp-1!) at 0x4644..0x4645
         *   (d) BAR3: page boundary 0x46FF -> 0x4700 (bails cleanly, writes both!)
         *   (e) BAR1: ephemeral_ref on 2nd word (FP+2, FP+6 -> updates PHT1 eph_ref bit 3!) */
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, vpage0 + 0x40U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_BAR_0),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_BLOCK_0_WRITE, IVORY_ADDR_IMMEDIATE, 0x31U),
                                            vme_test_hw_enc(OP_BLOCK_0_WRITE, IVORY_ADDR_IMMEDIATE, 0x32U));
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, vpage0 + 0x42U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_BAR_1),
                                            vme_test_hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 0x82U));
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 0x81U),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_BLOCK_1_WRITE, IVORY_ADDR_SP, 0U),
                                            vme_test_hw_enc(OP_BLOCK_1_WRITE, IVORY_ADDR_SP, 0U));
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, vpage0 + 0x44U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_BAR_2),
                                            vme_test_hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 0x91U));
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 0x92U),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        /* SP has [..., 0x91, 0x92(TOS)]. op1 pops 0x92 -> SP now points to 0x91!
         * op2 reads (sp 255) = new TOS = 0x91 (WITHOUT popping 0x91)! Then pop 0x91 cleanly! */
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_BLOCK_2_WRITE, IVORY_ADDR_SP, 0U),
                                            vme_test_hw_enc(OP_BLOCK_2_WRITE, IVORY_ADDR_SP, 255U));
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_SET_SP_TO_ADDRESS, IVORY_ADDR_SP, 255U),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, vpage0 + 0xFFU);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_BAR_3),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_BLOCK_3_WRITE, IVORY_ADDR_IMMEDIATE, 0x41U),
                                            vme_test_hw_enc(OP_BLOCK_3_WRITE, IVORY_ADDR_IMMEDIATE, 0x42U));
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, vpage0 + 0x46U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_BAR_1),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_BLOCK_1_WRITE, IVORY_ADDR_FP, 2U),
                                            vme_test_hw_enc(OP_BLOCK_1_WRITE, IVORY_ADDR_FP, 6U)); /* ephemeral group 3! */
        /* 8. OP_BLOCK_1_READ_TEST on mapped page 0x4630..0x4633:
         *    OP1_OLDSPACEP (026 << 16) hits 0x4632 (Zone 7); then OP1_EPHEMERALP (011 << 16) hits 0x4633! */
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, (026U << 16));
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_ALU_AND_ROTATE_CONTROL),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, vpage0 + 0x30U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_BAR_1),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        uint32_t hit1_vma = UINT32_C(0xF8000000) + pc + 4U;
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_EVEN_PC, hit1_vma);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 0U),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_imm10(OP_BLOCK_1_READ_TEST, (uint16_t)(IVORY_MEM_RAW_READ << 6)),
                                            vme_test_hw_imm10(OP_BRANCH, (uint16_t)(-1 & 0x3FF)));
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_JUMP, vme_test_hw_imm10(OP_HALT, 0U), 0U);
        assert((UINT32_C(0xF8000000) + pc) == hit1_vma);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_SET_SP_TO_ADDRESS, IVORY_ADDR_FP, 6U),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        /* Loop footer: dec FP+2; if != 0 branch back to 0x2500:EVEN! */
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_DECREMENT, IVORY_ADDR_FP, 2U),
                                            vme_test_hw_enc(OP_PUSH, IVORY_ADDR_FP, 2U));
        int32_t back_d = 0 - (int32_t)((pc - 0x2500U) * 2U + 1U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_ZEROP, IVORY_ADDR_SP, 0U),
                                            vme_test_hw_imm10(OP_BRANCH_FALSE, (uint16_t)(back_d & 0x3FF)));
        /* 9. Post-loop (page 0x25 ALREADY JIT-compiled!):
         *    (a) OP_P_DPB clearing top bits of 0x4601 (DTP_LIST 0x20000044 -> 0x00000044 = ephemeral Zone 0!)
         *    (b) Coalesced OP_BLOCK_1_WRITE SMC hit into THIS compiled page (0x2500 + smc_off)! */
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 0U),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, vpage0 + 0x01U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_imm10(OP_P_DPB, (3U << 5) | 28U), /* clear bits 31..28 */
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        /* Read replacement word from vpage1 + 0x10 (0x4710) via BAR2 -> write to smc_vma via coalesced BLOCK_1_WRITE! */
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, vpage1 + 0x10U);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_BAR_2),
                                            vme_test_hw_imm10(OP_BLOCK_2_READ, (uint16_t)(IVORY_MEM_RAW_READ << 6)));
        uint32_t smc_off = pc + 4U;
        mem->ram[pc++] = ivory_make_word(IVORY_CDR_JUMP, DTP_LOCATIVE, UINT32_C(0xF8000000) + smc_off);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_imm10(OP_WRITE_INTERNAL_REGISTER, IVORY_REG_BAR_1),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_BLOCK_1_WRITE, IVORY_ADDR_SP, 0U),
                                            vme_test_hw_enc(OP_BLOCK_1_WRITE, IVORY_ADDR_IMMEDIATE, 0x7EU));
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U),
                                            vme_test_hw_enc(OP_NO_OP, 0U, 0U));
        assert(pc == smc_off);
        mem->ram[pc++] = vme_test_pack_pair(IVORY_CDR_NEXT,
                                            vme_test_hw_enc(OP_PUSH, IVORY_ADDR_IMMEDIATE, 99U), /* overwritten with 77! */
                                            vme_test_hw_imm10(OP_HALT, 0U));
        assert(pc < 0x25FFU);

        /* Warm up with 4-step slices so page 0x25 compiles into JIT, then run to halt! */
        if (tiers[ti] == 255U) {
            for (uint32_t s = 0U; s < 50000U && !cpu->halted; s++) {
                IvoryStatus st = ivory_cpu_step(cpu);
                assert(st == IVORY_OK || st == IVORY_HALTED);
            }
            assert(cpu->halted);
        } else {
            for (uint32_t sl = 0U; sl < 60U && !cpu->halted; sl++) {
                IvoryStatus st = ivory_cpu_run(cpu, 4U, 0U, false);
                assert(st == IVORY_OK || st == IVORY_HALTED);
            }
            if (!cpu->halted) {
                assert(ivory_cpu_run(cpu, 50000U, 0U, false) == IVORY_HALTED);
            }
            if (mem->dcache->accel_tier == (uint8_t)IVORY_ACCEL_JIT_X64 && mem->dcache->jit != NULL) {
                assert(mem->dcache->jit->pages_compiled >= 1U);
            }
        }

        /* Semantic sanity assertions (all 7 tiers must satisfy!) */
        assert(ivory_cpu_tos(cpu).q.data_type == DTP_FIXNUM && ivory_cpu_tos(cpu).q.pointer == 77U);
        assert(mem->ram[0x4600].q.cdr_code == IVORY_CDR_NORMAL &&
               mem->ram[0x4600].q.pointer == UINT32_C(0x1234AB78));
        assert(mem->ram[0x4601].q.data_type == DTP_LIST &&
               mem->ram[0x4601].q.pointer == UINT32_C(0x00000044));
        assert(mem->ram[0x4605].q.cdr_code == IVORY_CDR_NEXT && mem->ram[0x4605].q.pointer == 0x55U);
        assert(mem->ram[0x4606].q.cdr_code == IVORY_CDR_NIL && mem->ram[0x4606].q.pointer == 0x66U);
        assert(mem->ram[0x4640].q.pointer == 0x31U && mem->ram[0x4641].q.pointer == 0x32U);
        assert(mem->ram[0x4642].q.pointer == 0x81U && mem->ram[0x4643].q.pointer == 0x82U);
        assert(mem->ram[0x4644].q.pointer == 0x92U && mem->ram[0x4645].q.pointer == 0x91U);
        assert(mem->ram[0x46FF].q.pointer == 0x41U && mem->ram[0x4700].q.pointer == 0x42U);
        assert((mem->map_cache[(vpage0 >> 8) & (IVORY_EMU_MAP_CACHE_SIZE - 1U)].ephemeral_ref & 0x08U) != 0U);
        assert((mem->ram[pht_pma + bkt0 + 1U].raw & 0x08U) != 0U);

        uint32_t sp_v = (uint32_t)cpu->sp.q.pointer;
        uint32_t fp_v = (uint32_t)cpu->fp.q.pointer;
        uint32_t nstk = (sp_v >= fp_v) ? (sp_v - fp_v + 1U) : 0U;
        assert(nstk <= 64U);
        IvoryWord stk[64];
        for (uint32_t k = 0U; k < nstk; k++) {
            assert(ivory_cpu_read_stack(cpu, fp_v + k, &stk[k]) == IVORY_OK);
        }

        if (ti == 0U) {
            ref_cpu = *cpu;
            ref_stk_n = nstk;
            memcpy(ref_stk, stk, nstk * sizeof(IvoryWord));
            memcpy(ref_p46, &mem->ram[0x4600], sizeof(ref_p46));
            memcpy(ref_p47, &mem->ram[0x4700], sizeof(ref_p47));
            ref_pht1_46 = (uint32_t)mem->ram[pht_pma + bkt0 + 1U].raw;
        } else {
            assert(cpu->instr_count == ref_cpu.instr_count);
            assert(cpu->cycle_count == ref_cpu.cycle_count);
            assert(cpu->pc.raw == ref_cpu.pc.raw);
            assert(cpu->sp.raw == ref_cpu.sp.raw);
            assert(cpu->fp.raw == ref_cpu.fp.raw);
            assert(cpu->lp.raw == ref_cpu.lp.raw);
            assert(cpu->cr.raw == ref_cpu.cr.raw);
            assert(cpu->alu_ctrl.raw == ref_cpu.alu_ctrl.raw);
            assert(cpu->extension_reg == ref_cpu.extension_reg);
            assert(cpu->memory_data.raw == ref_cpu.memory_data.raw);
            for (uint32_t b = 0U; b < 4U; b++) {
                assert(cpu->bar[b].raw == ref_cpu.bar[b].raw);
            }
            assert(nstk == ref_stk_n);
            assert(memcmp(ref_stk, stk, nstk * sizeof(IvoryWord)) == 0);
            assert(memcmp(ref_p46, &mem->ram[0x4600], sizeof(ref_p46)) == 0);
            assert(memcmp(ref_p47, &mem->ram[0x4700], sizeof(ref_p47)) == 0);
            assert((uint32_t)mem->ram[pht_pma + bkt0 + 1U].raw == ref_pht1_46);
        }

        ivory_mem_destroy(mem);
        merlin_destroy(board);
        free(cpu);
        free(mem);
        free(board);
    }

    printf("PASS: test_jit_wave2_fullcore_7tier_lockstep\n");
}

static void test_vme_slave_buffer_and_irq5f(void) {
    MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    IvoryMem *mem = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
    assert(board != NULL && mem != NULL);

    merlin_init(board, true);
    assert(ivory_mem_init(mem, 4096U, board) == IVORY_OK);

    /* Write via Ivory PMA across first, mid, and last words of 1 MiB slave buffer */
    static const uint32_t k_offs[] = { 0U, 0x1234U, MERLIN_VME_SLAVE_BUF_WORDS - 1U };
    static const uint32_t k_vals[] = { UINT32_C(0x11223344), UINT32_C(0xCAFEBABE), UINT32_C(0xDEADBEEF) };
    for (size_t i = 0U; i < 3U; i++) {
        uint32_t pma = MERLIN_VME_SLAVE_BUF_BASE_PMA + k_offs[i];
        assert(ivory_mem_raw_write_pma(mem, pma,
                                       ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, k_vals[i])) == IVORY_OK);
        IvoryWord out = {0};
        assert(ivory_mem_raw_read_pma(mem, pma, &out) == IVORY_OK);
        assert(out.q.pointer == k_vals[i]);

        /* Cross-check via VME slave-side API */
        uint32_t got = 0U;
        assert(vme_bus_slave_read32(board->vme, k_offs[i], &got));
        assert(got == k_vals[i]);
    }

    /* Write via VME slave-side API and read back via Ivory PMA (including byte-swap alias 0x90000000) */
    assert(vme_bus_slave_write32(board->vme, 0x42U, UINT32_C(0x01020304)));
    IvoryWord plain = {0}, bswap = {0};
    assert(ivory_mem_raw_read_pma(mem, MERLIN_VME_SLAVE_BUF_BASE_PMA + 0x42U, &plain) == IVORY_OK);
    assert(plain.q.pointer == UINT32_C(0x01020304));
    assert(ivory_mem_raw_read_pma(mem, UINT32_C(0x90000042), &bswap) == IVORY_OK);
    assert(bswap.q.pointer == ref_shuffle_bytes(UINT32_C(0x01020304)));

    /* Out-of-bounds slave API check */
    uint32_t oob = 0U;
    assert(!vme_bus_slave_read32(board->vme, MERLIN_VME_SLAVE_BUF_WORDS, &oob));
    assert(!vme_bus_slave_write32(board->vme, MERLIN_VME_SLAVE_BUF_WORDS, 1U));

    /* Slave trigger register 0x88000000 (12-bit) */
    io_write32(board, MERLIN_VME_SLAVE_TRIGGER_PMA, 0x5A5U);
    assert(io_read32(board, MERLIN_VME_SLAVE_TRIGGER_PMA) == 0x5A5U);

    /* Enable VIC068 VME IRQ1 (clear mask bit 7) and raise slave IRQ -> vector #x5F */
    io_write32(board, MERLIN_VME_VIC_ICR1_PMA, 0x01U);
    vme_bus_raise_slave_irq(board->vme);
    merlin_refresh_irq_cache(board);
    assert(vme_bus_pending_merlin_irqs(board->vme) != 0U);

    /* Perform VIC068 IACK cycle (IA=0 -> polled_am bit 13 = 0) */
    io_write32(board, MERLIN_VME_POLLED_AM_PMA, make_polled_am(1U, false, false));
    io_write32(board, MERLIN_VME_POLLED_READ_PMA, 1U);
    uint32_t vec = io_read32(board, MERLIN_VME_POLLED_DATA_PMA) & 0xFFU;
    assert(vec == VME_RESERVED_SLAVE_VECTOR);

    /* After IACK, slave IRQ is cleared */
    merlin_refresh_irq_cache(board);
    assert(vme_bus_pending_merlin_irqs(board->vme) == 0U);

    ivory_mem_destroy(mem);
    merlin_destroy(board);
    free(mem);
    free(board);
    printf("PASS: test_vme_slave_buffer_and_irq5f\n");
}

int main(void) {
    test_direct_window_and_shuffle_modes();
    test_polled_rw_lanes_shuffle_and_amod();
    test_unmapped_berr_and_slave_buffer_fault();
    test_vme_slave_buffer_and_irq5f();
    test_registry_overlaps_reserved_vector_and_lifecycle();
    test_vme_irq_aggregation_and_iack();
    test_phase_a_fullcore_lisp_fast_cons_lockstep();
    test_phase_b_fullcore_mem_array_asm_lockstep();
    test_option_a_fullcore_asm_lockstep();
    test_option_b_fullcore_superinsns_lockstep();
    test_jit_wave2_fullcore_7tier_lockstep();
    printf("ALL VME BUS TESTS PASSED\n");
    return 0;
}
