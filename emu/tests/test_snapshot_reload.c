/*
 * SPDX-License-Identifier: MIT
 *
 * test_snapshot_reload.c — End-to-End Tests for COW Checkpoints, Input Log Replay,
 *                          Watchpoints, Sparse .snap Files, and Core Hot-Reload
 *
 * Strictly exercises libivory_core (.so / .dll) dynamically through IvoryCoreLoader + IvoryCoreApi
 * (zero direct core symbol links).
 */

#include "emu_os.h"
#include "emu_io.h"
#include "ivory_core_api.h"
#include "ivory_shell.h"
#include "ivory_framethrower.h"
#include "ivory_snapshot.h"
#include "test_rom_fixture.h"

_Static_assert(IVORY_CORE_ABI_VERSION == 7U,
               "test_snapshot_reload requires IvoryCoreApi ABI v7");

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ========================================================================== *
 * HELPERS                                                                    *
 * ========================================================================== */

static void *alloc_page_aligned(size_t size) {
    void *ptr = emu_aligned_alloc(4096U, size);
    assert(ptr != NULL);
    memset(ptr, 0, size);
    return ptr;
}

static const char *resolve_core_so_path(void) {
    static const char *const candidates[] = {
        "emu/build/" IVORY_CORE_FILENAME,
        "emu/build-win/" IVORY_CORE_FILENAME,
        "build/" IVORY_CORE_FILENAME,
        "build-win/" IVORY_CORE_FILENAME,
        "./" IVORY_CORE_FILENAME
    };
    for (size_t i = 0U; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
        FILE *fp = fopen(candidates[i], "rb");
        if (fp) {
            fclose(fp);
            return candidates[i];
        }
    }
    return NULL; /* let ivory_core_loader_open resolve relative to executable dir */
}

static void wd_write_reg(const IvoryCoreApi *api, MerlinBoard *board, uint32_t reg, uint8_t val) {
    IvoryWord w = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val);
    assert(api->merlin_io_write(board, MERLIN_SCSI_POLL_WRITE_PMA + reg, w) == IVORY_OK);
}

static uint8_t wd_read_reg(const IvoryCoreApi *api, MerlinBoard *board, uint32_t reg) {
    IvoryWord w = {0};
    assert(api->merlin_io_read(board, MERLIN_SCSI_POLL_READ_PMA + reg, &w) == IVORY_OK);
    return (uint8_t)(w.q.pointer & 0xFFU);
}

static void scsi_pio_write_sector(const IvoryCoreApi *api, MerlinBoard *board,
                                  uint8_t target_id, uint32_t lba,
                                  const uint8_t *buf, uint32_t blk_sz) {
    /* PIO mode: DMA_DISABLE=1 (0xB7) */
    assert(api->merlin_io_write(board, MERLIN_SCSI_CTRL_PMA,
                                ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xB7U)) == IVORY_OK);
    for (uint32_t i = 0U; i < blk_sz; i++) {
        wd_write_reg(api, board, 0x19U, buf[i]);
    }
    wd_write_reg(api, board, 0x15U, target_id & 0x07U); /* out/write */
    wd_write_reg(api, board, 0x12U, (uint8_t)((blk_sz >> 16) & 0xFFU));
    wd_write_reg(api, board, 0x13U, (uint8_t)((blk_sz >> 8) & 0xFFU));
    wd_write_reg(api, board, 0x14U, (uint8_t)(blk_sz & 0xFFU));
    wd_write_reg(api, board, 0x03U, 0x2AU); /* WRITE_10 */
    wd_write_reg(api, board, 0x04U, 0U);
    wd_write_reg(api, board, 0x05U, (uint8_t)((lba >> 24) & 0xFFU));
    wd_write_reg(api, board, 0x06U, (uint8_t)((lba >> 16) & 0xFFU));
    wd_write_reg(api, board, 0x07U, (uint8_t)((lba >> 8) & 0xFFU));
    wd_write_reg(api, board, 0x08U, (uint8_t)(lba & 0xFFU));
    wd_write_reg(api, board, 0x09U, 0U);
    wd_write_reg(api, board, 0x0AU, 0U);
    wd_write_reg(api, board, 0x0BU, 1U); /* 1 sector */
    wd_write_reg(api, board, 0x18U, 0x08U); /* SELECT_AND_TRANSFER */
    assert(wd_read_reg(api, board, 0x17U) == 0x16U);
    assert(wd_read_reg(api, board, 0x0FU) == 0x00U);
}

static void scsi_pio_read_sector(const IvoryCoreApi *api, MerlinBoard *board,
                                 uint8_t target_id, uint32_t lba,
                                 uint8_t *out_buf, uint32_t blk_sz) {
    assert(api->merlin_io_write(board, MERLIN_SCSI_CTRL_PMA,
                                ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xB7U)) == IVORY_OK);
    wd_write_reg(api, board, 0x15U, (uint8_t)(0x40U | (target_id & 0x07U))); /* in/read */
    wd_write_reg(api, board, 0x12U, (uint8_t)((blk_sz >> 16) & 0xFFU));
    wd_write_reg(api, board, 0x13U, (uint8_t)((blk_sz >> 8) & 0xFFU));
    wd_write_reg(api, board, 0x14U, (uint8_t)(blk_sz & 0xFFU));
    wd_write_reg(api, board, 0x03U, 0x28U); /* READ_10 */
    wd_write_reg(api, board, 0x04U, 0U);
    wd_write_reg(api, board, 0x05U, (uint8_t)((lba >> 24) & 0xFFU));
    wd_write_reg(api, board, 0x06U, (uint8_t)((lba >> 16) & 0xFFU));
    wd_write_reg(api, board, 0x07U, (uint8_t)((lba >> 8) & 0xFFU));
    wd_write_reg(api, board, 0x08U, (uint8_t)(lba & 0xFFU));
    wd_write_reg(api, board, 0x09U, 0U);
    wd_write_reg(api, board, 0x0AU, 0U);
    wd_write_reg(api, board, 0x0BU, 1U);
    wd_write_reg(api, board, 0x18U, 0x08U);
    assert(wd_read_reg(api, board, 0x17U) == 0x16U);
    assert(wd_read_reg(api, board, 0x0FU) == 0x00U);
    for (uint32_t i = 0U; i < blk_sz; i++) {
        out_buf[i] = wd_read_reg(api, board, 0x19U);
    }
}

static void create_temp_base_disk(const char *path, uint32_t num_sectors, uint32_t blk_sz) {
    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    uint8_t *sec = (uint8_t *)malloc(blk_sz);
    assert(sec != NULL);
    for (uint32_t s = 0U; s < num_sectors; s++) {
        for (uint32_t i = 0U; i < blk_sz; i++) {
            sec[i] = (uint8_t)((s * 31U + i) & 0xFFU);
        }
        assert(fwrite(sec, 1U, blk_sz, fp) == blk_sz);
    }
    free(sec);
    assert(fclose(fp) == 0);
}

typedef struct SnapDummyVmeCard {
    uint32_t base_addr;
    uint32_t reg0;
    uint32_t reads;
    uint32_t writes;
    uint8_t  irq_mask;
} SnapDummyVmeCard;

static bool snap_dummy_vme_read(void *ctx, uint32_t vme_addr, uint8_t size, uint8_t amod,
                                uint32_t *out) {
    (void)size;
    (void)amod;
    SnapDummyVmeCard *card = (SnapDummyVmeCard *)ctx;
    if (!card || !out || vme_addr != card->base_addr) {
        return false;
    }
    card->reads++;
    *out = card->reg0;
    return true;
}

static bool snap_dummy_vme_write(void *ctx, uint32_t vme_addr, uint8_t size, uint8_t amod,
                                 uint32_t val) {
    (void)size;
    (void)amod;
    SnapDummyVmeCard *card = (SnapDummyVmeCard *)ctx;
    if (!card || vme_addr != card->base_addr) {
        return false;
    }
    card->writes++;
    card->reg0 = val;
    return true;
}

static uint8_t snap_dummy_vme_irq_mask(const void *ctx) {
    const SnapDummyVmeCard *card = (const SnapDummyVmeCard *)ctx;
    return card ? card->irq_mask : 0U;
}

static const VmeDeviceOps k_snap_dummy_vme_ops = {
    .kind             = VME_CARD_NONE,
    .name             = "SnapDummyVME",
    .read             = snap_dummy_vme_read,
    .write            = snap_dummy_vme_write,
    .tick             = NULL,
    .reset            = NULL,
    .destroy          = NULL,
    .pending_irq_mask = snap_dummy_vme_irq_mask,
    .ack_irq          = NULL,
    .get_display_info = NULL,
    .render_rgba      = NULL
};

/* ========================================================================== *
 * TEST 1: COW DIRTY-PAGE SHARING                                             *
 * ========================================================================== */

static void test_cow_dirty_page_sharing(const IvoryCoreApi *api) {
    MerlinBoard *board = (MerlinBoard *)alloc_page_aligned(sizeof(MerlinBoard));
    IvoryMem *mem = (IvoryMem *)alloc_page_aligned(sizeof(IvoryMem));
    IvoryCpu *cpu = (IvoryCpu *)alloc_page_aligned(sizeof(IvoryCpu));
    IvoryCheckpointStore store;
    assert(board != NULL && mem != NULL && cpu != NULL);

    api->merlin_init(board, true);
    assert(api->ivory_mem_init(mem, 0U, board) == IVORY_OK); /* 8 MW = 32,768 pages */
    api->ivory_cpu_init(cpu, mem);
    assert(ivory_ckpt_init(&store, mem->ram_words, mem->vram_words) == IVORY_OK);

    /* Write baseline unmodified RAM page 10 and VRAM page 2 */
    IvoryWord base_ram_w = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x10101010U);
    IvoryWord base_vram_w = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xAAAAAAAAU);
    assert(api->ivory_mem_raw_write_pma(mem, 10U * IVORY_SNAP_PAGE_WORDS + 3U, base_ram_w) == IVORY_OK);
    assert(api->ivory_mem_raw_write_pma(mem, MERLIN_VRAM_BASE_PMA + 2U * IVORY_SNAP_PAGE_WORDS + 7U,
                                        base_vram_w) == IVORY_OK);

    uint32_t ids[5] = {0};
    for (uint32_t k = 0U; k < 5U; k++) {
        uint32_t pa = 100U + k * 2U;
        uint32_t pb = 100U + k * 2U + 1U;
        IvoryWord wa = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xA0000000U + k);
        IvoryWord wb = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 0xB0000000U + k);
        assert(api->ivory_mem_raw_write_pma(mem, pa * IVORY_SNAP_PAGE_WORDS + 1U, wa) == IVORY_OK);
        assert(api->ivory_mem_raw_write_pma(mem, pb * IVORY_SNAP_PAGE_WORDS + 2U, wb) == IVORY_OK);
        cpu->instr_count = (uint64_t)(k + 1U) * 100U;

        char lbl[32];
        snprintf(lbl, sizeof(lbl), "step-%u", k);
        assert(ivory_ckpt_take(&store, cpu, mem, board, api, lbl, false, &ids[k]) == IVORY_OK);
    }

    assert(store.count == 5U);
    /* Only 1 baseline RAM page + 1 VRAM page + 10 distinct modified RAM pages = 12 unique pages */
    uint64_t uniq = ivory_ckpt_unique_pages(&store);
    assert(uniq > 0U && uniq < 64U);
    assert(ivory_ckpt_memory_bytes(&store) > 0U);

    /* Unmodified baseline page must share identical IvorySnapPage pointer across all 5 checkpoints */
    const IvoryCheckpoint *c0 = ivory_ckpt_find_by_id(&store, ids[0]);
    const IvoryCheckpoint *c4 = ivory_ckpt_find_by_id(&store, ids[4]);
    assert(c0 != NULL && c4 != NULL);
    assert(c0->ram_pages[10] != NULL);
    assert(c0->ram_pages[10] == c4->ram_pages[10]);
    assert(c0->ram_pages[10]->refcount >= 5U);
    assert(c0->vram_pages[2] != NULL);
    assert(c0->vram_pages[2] == c4->vram_pages[2]);

    /* Overwrite baseline page temporarily to ensure dirty differential restore fixes it too */
    assert(api->ivory_mem_raw_write_pma(mem, 10U * IVORY_SNAP_PAGE_WORDS + 3U,
                                        ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x99999999U)) == IVORY_OK);

    /* Restore checkpoints 0, 2, 4 and check exact page state */
    const uint32_t check_idxs[3] = { 0U, 2U, 4U };
    for (size_t ci = 0U; ci < 3U; ci++) {
        uint32_t k = check_idxs[ci];
        assert(ivory_ckpt_restore(&store, ids[k], cpu, mem, board, api) == IVORY_OK);
        assert(cpu->instr_count == (uint64_t)(k + 1U) * 100U);

        IvoryWord got = {0};
        assert(api->ivory_mem_raw_read_pma(mem, 10U * IVORY_SNAP_PAGE_WORDS + 3U, &got) == IVORY_OK);
        assert(got.raw == base_ram_w.raw);
        assert(api->ivory_mem_raw_read_pma(mem, MERLIN_VRAM_BASE_PMA + 2U * IVORY_SNAP_PAGE_WORDS + 7U,
                                           &got) == IVORY_OK);
        assert(got.raw == base_vram_w.raw);

        for (uint32_t j = 0U; j < 5U; j++) {
            uint32_t pa = 100U + j * 2U;
            uint32_t pb = 100U + j * 2U + 1U;
            IvoryWord ga = {0}, gb = {0};
            assert(api->ivory_mem_raw_read_pma(mem, pa * IVORY_SNAP_PAGE_WORDS + 1U, &ga) == IVORY_OK);
            assert(api->ivory_mem_raw_read_pma(mem, pb * IVORY_SNAP_PAGE_WORDS + 2U, &gb) == IVORY_OK);
            if (j <= k) {
                assert(ga.raw == ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xA0000000U + j).raw);
                assert(gb.raw == ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 0xB0000000U + j).raw);
            } else {
                assert(ga.raw == 0U);
                assert(gb.raw == 0U);
            }
        }
    }

    ivory_ckpt_destroy(&store);
    api->ivory_mem_destroy(mem);
    emu_aligned_free(cpu);
    emu_aligned_free(mem);
    emu_aligned_free(board);
    printf("PASS: test_cow_dirty_page_sharing\n");
}

/* ========================================================================== *
 * TEST 2: CIRCULAR BUFFER EVICTION & PINNING                                 *
 * ========================================================================== */

static void test_circular_eviction_and_pinning(const IvoryCoreApi *api) {
    MerlinBoard *board = (MerlinBoard *)alloc_page_aligned(sizeof(MerlinBoard));
    IvoryMem *mem = (IvoryMem *)alloc_page_aligned(sizeof(IvoryMem));
    IvoryCpu *cpu = (IvoryCpu *)alloc_page_aligned(sizeof(IvoryCpu));
    IvoryCheckpointStore store;
    assert(board != NULL && mem != NULL && cpu != NULL);

    api->merlin_init(board, true);
    assert(api->ivory_mem_init(mem, 4096U, board) == IVORY_OK);
    api->ivory_cpu_init(cpu, mem);
    assert(ivory_ckpt_init(&store, mem->ram_words, mem->vram_words) == IVORY_OK);

    /* Part A: max_checkpoints = 3, 5 unpinned checkpoints -> oldest 2 evicted */
    ivory_ckpt_configure(&store, 3U, 0U, 0U);
    uint32_t ids[5] = {0};
    for (uint32_t i = 0U; i < 5U; i++) {
        assert(api->ivory_mem_raw_write_pma(
                   mem, i * IVORY_SNAP_PAGE_WORDS,
                   ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x100U + i)) == IVORY_OK);
        cpu->instr_count = (uint64_t)(i + 1U) * 10U;
        assert(ivory_ckpt_take(&store, cpu, mem, board, api, "ring", false, &ids[i]) == IVORY_OK);
    }

    assert(store.count == 3U);
    assert(ivory_ckpt_find_by_id(&store, ids[0]) == NULL);
    assert(ivory_ckpt_find_by_id(&store, ids[1]) == NULL);
    assert(ivory_ckpt_find_by_id(&store, ids[2]) != NULL);
    assert(ivory_ckpt_find_by_id(&store, ids[3]) != NULL);
    assert(ivory_ckpt_find_by_id(&store, ids[4]) != NULL);

    /* Part B: pin first checkpoint -> survives while oldest UNPINNED are evicted */
    assert(ivory_ckpt_clear(&store, true) == 3U);
    assert(store.count == 0U);
    assert(ivory_ckpt_unique_pages(&store) == 0U);

    ivory_ckpt_configure(&store, 3U, 0U, 0U);
    uint32_t pids[5] = {0};
    for (uint32_t i = 0U; i < 5U; i++) {
        assert(api->ivory_mem_raw_write_pma(
                   mem, (5U + i) * IVORY_SNAP_PAGE_WORDS,
                   ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x200U + i)) == IVORY_OK);
        cpu->instr_count = (uint64_t)(i + 1U) * 50U;
        assert(ivory_ckpt_take(&store, cpu, mem, board, api, "pin-test", false, &pids[i]) == IVORY_OK);
        if (i == 0U) {
            assert(ivory_ckpt_pin(&store, pids[0], true));
        }
    }

    assert(store.count == 3U);
    const IvoryCheckpoint *pinned_cp = ivory_ckpt_find_by_id(&store, pids[0]);
    assert(pinned_cp != NULL && pinned_cp->pinned);
    assert(ivory_ckpt_find_by_id(&store, pids[1]) == NULL);
    assert(ivory_ckpt_find_by_id(&store, pids[2]) == NULL);
    assert(ivory_ckpt_find_by_id(&store, pids[3]) != NULL);
    assert(ivory_ckpt_find_by_id(&store, pids[4]) != NULL);

    /* Clear unpinned only -> pinned survives */
    assert(ivory_ckpt_clear(&store, false) == 2U);
    assert(store.count == 1U);
    assert(ivory_ckpt_find_by_id(&store, pids[0]) != NULL);
    assert(ivory_ckpt_delete(&store, pids[0]));
    assert(store.count == 0U);

    ivory_ckpt_destroy(&store);
    api->ivory_mem_destroy(mem);
    emu_aligned_free(cpu);
    emu_aligned_free(mem);
    emu_aligned_free(board);
    printf("PASS: test_circular_eviction_and_pinning\n");
}

/* ========================================================================== *
 * TEST 3: TTL / AGE PURGE                                                    *
 * ========================================================================== */

static void test_ttl_age_purge(const IvoryCoreApi *api) {
    MerlinBoard *board = (MerlinBoard *)alloc_page_aligned(sizeof(MerlinBoard));
    IvoryMem *mem = (IvoryMem *)alloc_page_aligned(sizeof(IvoryMem));
    IvoryCpu *cpu = (IvoryCpu *)alloc_page_aligned(sizeof(IvoryCpu));
    IvoryCheckpointStore store;
    assert(board != NULL && mem != NULL && cpu != NULL);

    api->merlin_init(board, true);
    assert(api->ivory_mem_init(mem, 4096U, board) == IVORY_OK);
    api->ivory_cpu_init(cpu, mem);
    assert(ivory_ckpt_init(&store, mem->ram_words, mem->vram_words) == IVORY_OK);

    uint32_t ids[4] = {0};
    for (uint32_t i = 0U; i < 4U; i++) {
        /* Give each checkpoint its own distinct modified page(s) */
        assert(api->ivory_mem_raw_write_pma(
                   mem, i * IVORY_SNAP_PAGE_WORDS,
                   ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x300U + i)) == IVORY_OK);
        /* Zero out previous page so each checkpoint owns unique page(s) */
        if (i > 0U) {
            assert(api->ivory_mem_raw_write_pma(
                       mem, (i - 1U) * IVORY_SNAP_PAGE_WORDS,
                       ivory_make_word(IVORY_CDR_NEXT, DTP_NULL, 0U)) == IVORY_OK);
        }
        cpu->instr_count = (uint64_t)(i + 1U) * 100U;
        assert(ivory_ckpt_take(&store, cpu, mem, board, api, "ttl", (i == 1U), &ids[i]) == IVORY_OK);
    }

    uint64_t uniq_before = ivory_ckpt_unique_pages(&store);
    assert(uniq_before >= 4U);

    /* Backdate items 0 (unpinned), 1 (pinned), 2 (unpinned) beyond 60s threshold */
    uint64_t now_sec = store.items[3]->created_mono_sec;
    uint64_t max_age = (now_sec >= 120U) ? 60U : (now_sec > 1U ? (now_sec / 2U) : 0U);
    for (uint32_t i = 0U; i < 3U; i++) {
        store.items[i]->created_mono_sec = (now_sec >= 120U) ? (now_sec - 120U) : 0U;
    }

    if (max_age > 0U) {
        uint32_t purged = ivory_ckpt_purge_older_than(&store, max_age);
        assert(purged == 2U);
        assert(store.count == 2U);
        assert(ivory_ckpt_find_by_id(&store, ids[0]) == NULL);
        assert(ivory_ckpt_find_by_id(&store, ids[1]) != NULL); /* pinned survived */
        assert(ivory_ckpt_find_by_id(&store, ids[2]) == NULL);
        assert(ivory_ckpt_find_by_id(&store, ids[3]) != NULL); /* fresh survived */
        assert(ivory_ckpt_unique_pages(&store) < uniq_before);
    }

    ivory_ckpt_destroy(&store);
    api->ivory_mem_destroy(mem);
    emu_aligned_free(cpu);
    emu_aligned_free(mem);
    emu_aligned_free(board);
    printf("PASS: test_ttl_age_purge\n");
}

/* ========================================================================== *
 * TEST 4: REWIND + SCSI OVERLAY & HOST HANDLE PRESERVATION                   *
 * ========================================================================== */

static void test_rewind_scsi_overlay_and_host_handles(const IvoryCoreApi *api) {
    char tmp_dir[256];
    emu_temp_dir(tmp_dir, sizeof(tmp_dir));
    char disk_path[320];
    snprintf(disk_path, sizeof(disk_path), "%s/test_snap_disk_%u.img", tmp_dir, emu_pid());
    create_temp_base_disk(disk_path, 4U, 1280U);

    MerlinBoard *board = (MerlinBoard *)alloc_page_aligned(sizeof(MerlinBoard));
    IvoryMem *mem = (IvoryMem *)alloc_page_aligned(sizeof(IvoryMem));
    IvoryCpu *cpu = (IvoryCpu *)alloc_page_aligned(sizeof(IvoryCpu));
    IvoryCheckpointStore store;
    assert(board != NULL && mem != NULL && cpu != NULL);

    api->merlin_init(board, true);
    assert(api->ivory_mem_init(mem, 8192U, board) == IVORY_OK);
    api->ivory_cpu_init(cpu, mem);
    assert(ivory_ckpt_init(&store, mem->ram_words, mem->vram_words) == IVORY_OK);
    assert(api->scsi_wd33c93_attach_disk_overlay(&board->scsi, 0U, disk_path, NULL) == IVORY_OK);

    uint32_t blk_sz = board->scsi.targets[0].block_size;
    assert(blk_sz == 1280U);

    /* Record live host handles (including sentinel SDL/eth handles to verify preservation) */
    void *sentinel_sdl = (void *)(uintptr_t)0xDEADBEEFU;
    board->console.sdl_handle = sentinel_sdl;
    board->console.status_bar_enabled = true;
    board->eth.fd = 42;
    board->eth.backend = ETH_BACKEND_TAP;
    snprintf(board->eth.ifname, sizeof(board->eth.ifname), "tap-test0");

    IvoryWord *orig_ram = mem->ram;
    IvoryWord *orig_io_sram = board->io_sram;
    VmeBus *orig_vme = board->vme;
    FILE *orig_fp = board->scsi.targets[0].fp;
    assert(orig_ram != NULL && orig_io_sram == mem->io_sram && orig_vme != NULL && orig_fp != NULL);

    SnapDummyVmeCard vme_card;
    memset(&vme_card, 0, sizeof(vme_card));
    vme_card.base_addr = UINT32_C(0x10000000);
    vme_card.reg0 = UINT32_C(0xA5A55A5A);
    assert(api->vme_bus_register(board->vme, vme_card.base_addr, 256U, VME_ASPACE_A32, 0x60U,
                                 &vme_card, &k_snap_dummy_vme_ops, NULL) == IVORY_OK);
    assert(api->vme_bus_slot_count(board->vme) == 1U);

    uint8_t sec_a[1280], sec_b[1280], sec_c[1280], sec_rd[1280];
    for (uint32_t i = 0U; i < blk_sz; i++) {
        sec_a[i] = (uint8_t)(0xA0U ^ (i & 0xFFU));
        sec_b[i] = (uint8_t)(0x55U ^ (i & 0xFFU));
        sec_c[i] = (uint8_t)(0xC3U ^ (i & 0xFFU));
    }

    /* Write sector 1 = A, populate RAM, VRAM, IO SRAM, CPU regs */
    scsi_pio_write_sector(api, board, 0U, 1U, sec_a, blk_sz);
    IvoryWord ram_a = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x11223344U);
    IvoryWord vram_a = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x55667788U);
    IvoryWord sram_a = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x77665544U);
    assert(api->ivory_mem_raw_write_pma(mem, 512U, ram_a) == IVORY_OK);
    assert(api->ivory_mem_raw_write_pma(mem, MERLIN_VRAM_BASE_PMA + 32U, vram_a) == IVORY_OK);
    assert(api->ivory_mem_raw_write_pma(mem, MERLIN_IO_BOARD0_BASE_PMA + 16U, sram_a) == IVORY_OK);
    cpu->instr_count = 500U;
    cpu->ea = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, 0xF8001234U);
    cpu->scratchpad[5] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xCAFEBABEU);

    uint32_t cp_id = 0U;
    assert(ivory_ckpt_take(&store, cpu, mem, board, api, "before-mutate", true, &cp_id) == IVORY_OK);

    /* Mutate sector 1 -> B, sector 2 -> C, RAM, VRAM, IO SRAM, CPU */
    scsi_pio_write_sector(api, board, 0U, 1U, sec_b, blk_sz);
    scsi_pio_write_sector(api, board, 0U, 2U, sec_c, blk_sz);
    assert(api->ivory_mem_raw_write_pma(mem, 512U,
                                        ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x99999999U)) == IVORY_OK);
    assert(api->ivory_mem_raw_write_pma(mem, MERLIN_VRAM_BASE_PMA + 32U,
                                        ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x12345678U)) == IVORY_OK);
    assert(api->ivory_mem_raw_write_pma(mem, MERLIN_IO_BOARD0_BASE_PMA + 16U,
                                        ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x0U)) == IVORY_OK);
    cpu->instr_count = 999U;
    cpu->ea = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);
    cpu->scratchpad[5] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);

    scsi_pio_read_sector(api, board, 0U, 1U, sec_rd, blk_sz);
    assert(memcmp(sec_rd, sec_b, blk_sz) == 0);

    /* Restore checkpoint */
    assert(ivory_ckpt_restore(&store, cp_id, cpu, mem, board, api) == IVORY_OK);

    /* Verify CPU, RAM, VRAM, IO SRAM, and SCSI overlay all reverted */
    assert(cpu->instr_count == 500U);
    assert(cpu->ea.raw == ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, 0xF8001234U).raw);
    assert(cpu->scratchpad[5].raw == ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xCAFEBABEU).raw);

    IvoryWord got = {0};
    assert(api->ivory_mem_raw_read_pma(mem, 512U, &got) == IVORY_OK && got.raw == ram_a.raw);
    assert(api->ivory_mem_raw_read_pma(mem, MERLIN_VRAM_BASE_PMA + 32U, &got) == IVORY_OK &&
           got.raw == vram_a.raw);
    assert(api->ivory_mem_raw_read_pma(mem, MERLIN_IO_BOARD0_BASE_PMA + 16U, &got) == IVORY_OK &&
           got.raw == sram_a.raw);

    scsi_pio_read_sector(api, board, 0U, 1U, sec_rd, blk_sz);
    assert(memcmp(sec_rd, sec_a, blk_sz) == 0);

    /* Sector 2 must revert to original base disk content */
    scsi_pio_read_sector(api, board, 0U, 2U, sec_rd, blk_sz);
    for (uint32_t i = 0U; i < blk_sz; i++) {
        assert(sec_rd[i] == (uint8_t)((2U * 31U + i) & 0xFFU));
    }

    /* Verify host handles remained completely intact (including board->vme!) */
    assert(mem->ram == orig_ram);
    assert(cpu->mem == mem);
    assert(board->io_sram == orig_io_sram);
    assert(board->vme == orig_vme);
    assert(api->vme_bus_slot_count(board->vme) == 1U);
    {
        IvoryWord vme_got = {0};
        uint32_t direct_pma = MERLIN_VME_DIRECT_BASE_PMA | (vme_card.base_addr >> 2);
        assert(api->ivory_mem_raw_read_pma(mem, direct_pma, &vme_got) == IVORY_OK);
        assert(vme_got.q.pointer == UINT32_C(0xA5A55A5A));
    }
    assert(board->scsi.targets[0].fp == orig_fp);
    assert(board->scsi.targets[0].attached == true);
    assert(board->scsi.targets[0].overlay_enabled == true);
    assert(board->console.sdl_handle == sentinel_sdl);
    assert(board->console.status_bar_enabled == true);
    assert(board->console.headless == true);
    assert(board->eth.fd == 42);
    assert(board->eth.backend == ETH_BACKEND_TAP);
    assert(strcmp(board->eth.ifname, "tap-test0") == 0);

    /* Clean up fake sentinel handles before destroy */
    board->console.sdl_handle = NULL;
    board->eth.fd = -1;
    board->eth.backend = ETH_BACKEND_NONE;

    api->scsi_wd33c93_detach_all(&board->scsi);
    ivory_ckpt_destroy(&store);
    api->ivory_mem_destroy(mem);
    api->merlin_destroy(board);
    emu_aligned_free(cpu);
    emu_aligned_free(mem);
    emu_aligned_free(board);
    emu_unlink_file(disk_path);
    printf("PASS: test_rewind_scsi_overlay_and_host_handles\n");
}

/* ========================================================================== *
 * TEST 5: DETERMINISTIC INPUT LOG, REPLAY, TRUNCATION & AUTO-CHECKPOINTS     *
 * ========================================================================== */

static void test_deterministic_input_log_and_replay(const IvoryCoreApi *api) {
    MerlinBoard *board = (MerlinBoard *)alloc_page_aligned(sizeof(MerlinBoard));
    IvoryMem *mem = (IvoryMem *)alloc_page_aligned(sizeof(IvoryMem));
    IvoryCpu *cpu = (IvoryCpu *)alloc_page_aligned(sizeof(IvoryCpu));
    IvoryCheckpointStore store;
    assert(board != NULL && mem != NULL && cpu != NULL);

    api->merlin_init(board, true);
    assert(api->ivory_mem_init(mem, 16384U, board) == IVORY_OK);
    api->ivory_cpu_init(cpu, mem);
    assert(ivory_ckpt_init(&store, mem->ram_words, mem->vram_words) == IVORY_OK);

    /* Place 8 fullword fixnum constant pushes at 0xF8001000..0xF8001007 */
    for (uint32_t i = 0U; i < 8U; i++) {
        assert(api->ivory_mem_raw_write_pma(
                   mem, 0x00001000U + i,
                   ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x10U + i)) == IVORY_OK);
    }
    api->ivory_cpu_reset(cpu, 0xF8001000U);
    assert(cpu->instr_count == 0U);

    /* Arm 82C54 Counter 2 (Mode 0, 5000 ticks = 500 us at 10 MHz) to verify TIMER_TICK replay */
    assert(api->merlin_io_write(board, MERLIN_TIMER_BASE_PMA + 3U,
                                ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xB0U)) == IVORY_OK);
    assert(api->merlin_io_write(board, MERLIN_TIMER_BASE_PMA + 2U,
                                ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 5000U & 0xFFU)) == IVORY_OK);
    assert(api->merlin_io_write(board, MERLIN_TIMER_BASE_PMA + 2U,
                                ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, (5000U >> 8) & 0xFFU)) == IVORY_OK);
    assert(board->pit.ch[2].armed && board->pit.ch[2].count == 5000U);

    uint32_t cp0 = 0U;
    assert(ivory_ckpt_take(&store, cpu, mem, board, api, "t0", true, &cp0) == IVORY_OK);

    /* Record all 6 event types at distinct instruction counts (delta_us=0 must be ignored) */
    ivory_ckpt_record_key(&store, 1U, 0x0123U);
    ivory_ckpt_record_mouse(&store, 2U, 7, -4, 0x05U);
    ivory_ckpt_record_serial_rx(&store, 3U, 0U, (uint8_t)'Z');
    ivory_ckpt_record_nmi(&store, 4U);
    ivory_ckpt_record_reset(&store, 5U);
    ivory_ckpt_record_timer_tick(&store, 6U, 0U);
    ivory_ckpt_record_timer_tick(&store, 6U, 125U);
    assert(store.input_count == 6U);

    /* Restore t0 and deterministically step + replay */
    assert(ivory_ckpt_restore(&store, cp0, cpu, mem, board, api) == IVORY_OK);
    size_t cursor = 0U;
    assert(ivory_ckpt_replay_events_at(&store, cpu->instr_count, &cursor, cpu, board, api) == 0U);
    assert(board->console.kbd_head == board->console.kbd_tail);
    assert(board->console.mouse_dx == 0 && board->console.mouse_dy == 0);
    assert(board->console.rx_head == board->console.rx_tail);
    assert(!board->console.nmi_requested);
    assert(!board->console.reset_requested);

    /* Step to instr 1 -> KEY */
    assert(api->ivory_cpu_step(cpu) == IVORY_OK);
    assert(cpu->instr_count == 1U);
    assert(ivory_ckpt_replay_events_at(&store, cpu->instr_count, &cursor, cpu, board, api) == 1U);
    assert(board->console.kbd_head != board->console.kbd_tail);
    assert(board->console.kbd_queue[board->console.kbd_tail] == 0x0123U);

    /* Step to instr 2 -> MOUSE */
    assert(api->ivory_cpu_step(cpu) == IVORY_OK);
    assert(cpu->instr_count == 2U);
    assert(ivory_ckpt_replay_events_at(&store, cpu->instr_count, &cursor, cpu, board, api) == 1U);
    assert(board->console.mouse_dx == 7);
    assert(board->console.mouse_dy == -4);
    assert(board->console.mouse_buttons == 0x05U);

    /* Step to instr 3 -> SERIAL RX */
    uint64_t rx_before = board->console.serial_rx_count[0];
    assert(api->ivory_cpu_step(cpu) == IVORY_OK);
    assert(cpu->instr_count == 3U);
    assert(ivory_ckpt_replay_events_at(&store, cpu->instr_count, &cursor, cpu, board, api) == 1U);
    assert(board->console.serial_rx_count[0] == rx_before + 1U);
    assert(board->console.rx_head != board->console.rx_tail);
    assert(board->console.rx_fifo[(board->console.rx_head + XL1200_RX_FIFO_CAP - 1U) %
                                  XL1200_RX_FIFO_CAP] == (uint8_t)'Z');

    /* Step to instr 4 -> NMI */
    assert(api->ivory_cpu_step(cpu) == IVORY_OK);
    assert(cpu->instr_count == 4U);
    assert(ivory_ckpt_replay_events_at(&store, cpu->instr_count, &cursor, cpu, board, api) == 1U);
    assert(board->console.nmi_requested == true);

    /* Step to instr 5 -> RESET */
    assert(api->ivory_cpu_step(cpu) == IVORY_OK);
    assert(cpu->instr_count == 5U);
    assert(ivory_ckpt_replay_events_at(&store, cpu->instr_count, &cursor, cpu, board, api) == 1U);
    assert(board->console.reset_requested == true);

    /* Step to instr 6 -> TIMER_TICK (125 us -> microsecond_clock += 125, PIT ch[2] -= 1250) */
    assert(api->ivory_cpu_step(cpu) == IVORY_OK);
    assert(cpu->instr_count == 6U);
    uint32_t us_before = cpu->microsecond_clock;
    uint16_t c2_before = board->pit.ch[2].count;
    assert(ivory_ckpt_replay_events_at(&store, cpu->instr_count, &cursor, cpu, board, api) == 1U);
    assert(cpu->microsecond_clock == us_before + 125U);
    assert(board->pit.ch[2].count == (uint16_t)(c2_before - 1250U));
    assert(cursor == 6U);

    /* Verify auto-checkpoint & find_nearest */
    ivory_ckpt_configure(&store, 10U, 0U, 2U);
    assert(ivory_ckpt_maybe_auto(&store, cpu, mem, board, api) == true);
    const IvoryCheckpoint *nearest = ivory_ckpt_find_nearest(&store, 4U);
    assert(nearest != NULL && nearest->id == cp0);
    nearest = ivory_ckpt_find_nearest(&store, 6U);
    assert(nearest != NULL && nearest->instr_count == 6U);

    /* Verify truncate_log_after */
    ivory_ckpt_truncate_log_after(&store, 2U);
    assert(store.input_count == 2U);
    assert(store.input_log[0].instr_count == 1U && store.input_log[0].kind == IVORY_INPUT_KEY_PKT);
    assert(store.input_log[1].instr_count == 2U && store.input_log[1].kind == IVORY_INPUT_MOUSE);

    ivory_ckpt_destroy(&store);
    api->ivory_mem_destroy(mem);
    emu_aligned_free(cpu);
    emu_aligned_free(mem);
    emu_aligned_free(board);
    printf("PASS: test_deterministic_input_log_and_replay\n");
}

/* ========================================================================== *
 * TEST 6: PMA & VMA WRITE WATCHPOINTS                                        *
 * ========================================================================== */

static void test_pma_and_vma_watchpoints(const IvoryCoreApi *api) {
    MerlinBoard *board = (MerlinBoard *)alloc_page_aligned(sizeof(MerlinBoard));
    IvoryMem *mem = (IvoryMem *)alloc_page_aligned(sizeof(IvoryMem));
    IvoryCpu *cpu = (IvoryCpu *)alloc_page_aligned(sizeof(IvoryCpu));
    assert(board != NULL && mem != NULL && cpu != NULL);

    api->merlin_init(board, true);
    assert(api->ivory_mem_init(mem, 16384U, board) == IVORY_OK);
    api->ivory_cpu_init(cpu, mem);

    const uint32_t pma_addr = 0x00001234U;
    const uint32_t vma_addr = 0xF8002345U;
    const uint32_t vma_pma = 0x00002345U;

    IvoryWord old_pma = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x00000011U);
    IvoryWord new_pma = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x00000022U);
    IvoryWord old_vma = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 0x00000033U);
    IvoryWord new_vma_req = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x00000044U);
    IvoryWord new_vma_expected = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 0x00000044U);

    assert(api->ivory_mem_raw_write_pma(mem, pma_addr, old_pma) == IVORY_OK);
    assert(api->ivory_mem_raw_write_pma(mem, vma_pma, old_vma) == IVORY_OK);

    uint32_t idx_pma = 99U, idx_vma = 99U;
    assert(api->ivory_mem_watch_add(mem, false, pma_addr, &idx_pma));
    assert(api->ivory_mem_watch_add(mem, true, vma_addr, &idx_vma));
    assert(mem->num_watchpoints == 2U);
    assert(!mem->watch_hit);

    /* Trigger PMA watchpoint */
    assert(api->ivory_mem_raw_write_pma(mem, pma_addr, new_pma) == IVORY_OK);
    assert(mem->watch_hit == true);
    assert(mem->watch_hit_idx == idx_pma);
    assert(mem->watch_hit_pma == pma_addr);
    assert(mem->watch_hit_vma == UINT32_C(0xFFFFFFFF));
    assert(mem->watch_hit_old.raw == old_pma.raw);
    assert(mem->watch_hit_new.raw == new_pma.raw);

    api->ivory_mem_watch_clear_hit(mem);
    assert(!mem->watch_hit);

    /* Trigger VMA watchpoint via Table-13 DATA_WRITE (preserving destination CDR_NIL) */
    assert(api->ivory_mem_cycle_write(cpu, vma_addr, DTP_LOCATIVE,
                                      IVORY_MEM_DATA_WRITE, new_vma_req, NULL) == IVORY_OK);
    assert(mem->watch_hit == true);
    assert(mem->watch_hit_idx == idx_vma);
    assert(mem->watch_hit_vma == vma_addr);
    assert(mem->watch_hit_pma == vma_pma);
    assert(mem->watch_hit_old.raw == old_vma.raw);
    assert(mem->watch_hit_new.raw == new_vma_expected.raw);

    /* Clear single watchpoint and verify no hit */
    api->ivory_mem_watch_clear_hit(mem);
    assert(api->ivory_mem_watch_clear(mem, (int)idx_pma));
    assert(mem->num_watchpoints == 1U);
    assert(api->ivory_mem_raw_write_pma(mem, pma_addr,
                                        ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x77U)) == IVORY_OK);
    assert(!mem->watch_hit);

    /* Clear all watchpoints */
    assert(api->ivory_mem_watch_clear(mem, -1));
    assert(mem->num_watchpoints == 0U);

    api->ivory_mem_destroy(mem);
    emu_aligned_free(cpu);
    emu_aligned_free(mem);
    emu_aligned_free(board);
    printf("PASS: test_pma_and_vma_watchpoints\n");
}

/* ========================================================================== *
 * TEST 7: VERSIONED SPARSE .snap FILE SAVE / LOAD & CORRUPTION DETECTION     *
 * ========================================================================== */

static void test_snap_file_save_load_and_corruption(const IvoryCoreApi *api) {
    char tmp_dir[256];
    emu_temp_dir(tmp_dir, sizeof(tmp_dir));
    uint32_t pid = emu_pid();
    char disk_path[320], snap_path[320], bad_path[320];
    snprintf(disk_path, sizeof(disk_path), "%s/test_snap_disk2_%u.img", tmp_dir, pid);
    snprintf(snap_path, sizeof(snap_path), "%s/test_snap_reload_%u.snap", tmp_dir, pid);
    snprintf(bad_path, sizeof(bad_path), "%s/test_snap_reload_bad_%u.snap", tmp_dir, pid);
    create_temp_base_disk(disk_path, 4U, 1280U);

    MerlinBoard *board = (MerlinBoard *)alloc_page_aligned(sizeof(MerlinBoard));
    IvoryMem *mem = (IvoryMem *)alloc_page_aligned(sizeof(IvoryMem));
    IvoryCpu *cpu = (IvoryCpu *)alloc_page_aligned(sizeof(IvoryCpu));
    IvoryCheckpointStore store;
    assert(board != NULL && mem != NULL && cpu != NULL);

    api->merlin_init(board, true);
    assert(api->ivory_mem_init(mem, 16384U, board) == IVORY_OK);
    api->ivory_cpu_init(cpu, mem);
    assert(ivory_ckpt_init(&store, mem->ram_words, mem->vram_words) == IVORY_OK);
    assert(api->scsi_wd33c93_attach_disk_overlay(&board->scsi, 0U, disk_path, NULL) == IVORY_OK);

    uint32_t blk_sz = board->scsi.targets[0].block_size;
    uint8_t sec_x[1280], sec_y[1280], sec_rd[1280];
    for (uint32_t i = 0U; i < blk_sz; i++) {
        sec_x[i] = (uint8_t)(0x3CU ^ (i & 0xFFU));
        sec_y[i] = (uint8_t)(0xE1U ^ (i & 0xFFU));
    }
    scsi_pio_write_sector(api, board, 0U, 0U, sec_x, blk_sz);

    IvoryWord w_ram = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x13579BDFU);
    IvoryWord w_vram = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x2468ACE0U);
    IvoryWord w_prom = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xFEDCBA98U);
    IvoryWord w_sram = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x0F1E2D3CU);
    assert(api->ivory_mem_raw_write_pma(mem, 1024U, w_ram) == IVORY_OK);
    assert(api->ivory_mem_raw_write_pma(mem, MERLIN_VRAM_BASE_PMA + 64U, w_vram) == IVORY_OK);
    assert(api->ivory_mem_raw_write_pma(mem, MERLIN_IO_BOARD0_BASE_PMA + 8U, w_sram) == IVORY_OK);
    mem->boot_prom[42] = w_prom;
    cpu->instr_count = 7777U;
    cpu->scratchpad[3] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x42424242U);

    ivory_ckpt_record_key(&store, 100U, 0x0041U);
    ivory_ckpt_record_mouse(&store, 200U, -3, 9, 0x02U);
    ivory_ckpt_record_serial_rx(&store, 300U, 1U, (uint8_t)'K');

    assert(ivory_snap_save_file(snap_path, cpu, mem, board, &store, api) == IVORY_OK);

    /* Mutate live state */
    IvoryWord w_mut = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xBAD0BEEFU);
    assert(api->ivory_mem_raw_write_pma(mem, 1024U, w_mut) == IVORY_OK);
    assert(api->ivory_mem_raw_write_pma(mem, MERLIN_VRAM_BASE_PMA + 64U, w_mut) == IVORY_OK);
    mem->boot_prom[42] = w_mut;
    cpu->instr_count = 99999U;
    cpu->scratchpad[3] = w_mut;
    scsi_pio_write_sector(api, board, 0U, 0U, sec_y, blk_sz);
    ivory_ckpt_truncate_log_after(&store, 0U);
    assert(store.input_count == 0U);

    /* Copy snap_path -> bad_path and flip 1 byte in payload -> IVORY_ERR_BAD_CHECKSUM */
    FILE *src = fopen(snap_path, "rb");
    FILE *dst = fopen(bad_path, "wb");
    assert(src != NULL && dst != NULL);
    assert(emu_fseek64(src, 0, SEEK_END) == 0);
    int64_t sz = emu_ftell64(src);
    if (sz <= 64 || (uint64_t)sz > (uint64_t)SIZE_MAX / 2U) {
        abort();
    }
    assert(emu_fseek64(src, 0, SEEK_SET) == 0);
    uint8_t *raw = (uint8_t *)malloc((size_t)sz);
    assert(raw != NULL);
    assert(fread(raw, 1U, (size_t)sz, src) == (size_t)sz);
    fclose(src);
    raw[sz - 1] ^= 0xFFU; /* corrupt payload byte */
    assert(fwrite(raw, 1U, (size_t)sz, dst) == (size_t)sz);
    fclose(dst);

    assert(ivory_snap_load_file(bad_path, cpu, mem, board, &store, api) == IVORY_ERR_BAD_CHECKSUM);
    /* Live mutated state must be completely untouched */
    assert(cpu->instr_count == 99999U);
    IvoryWord check_mut = {0};
    assert(api->ivory_mem_raw_read_pma(mem, 1024U, &check_mut) == IVORY_OK &&
           check_mut.raw == w_mut.raw);
    scsi_pio_read_sector(api, board, 0U, 0U, sec_rd, blk_sz);
    assert(memcmp(sec_rd, sec_y, blk_sz) == 0);

    /* Corrupt magic byte -> IVORY_ERR_BAD_FORMAT */
    raw[sz - 1] ^= 0xFFU;
    raw[0] ^= 0x01U;
    dst = fopen(bad_path, "wb");
    assert(dst != NULL);
    assert(fwrite(raw, 1U, (size_t)sz, dst) == (size_t)sz);
    fclose(dst);
    free(raw);
    assert(ivory_snap_load_file(bad_path, cpu, mem, board, &store, api) == IVORY_ERR_BAD_FORMAT);
    assert(cpu->instr_count == 99999U);

    /* Restore valid snapshot (must preserve live board->vme pointer & registered slot) */
    FILE *saved_fp = board->scsi.targets[0].fp;
    VmeBus *saved_vme = board->vme;
    assert(saved_vme != NULL);
    SnapDummyVmeCard snap_vme_card;
    memset(&snap_vme_card, 0, sizeof(snap_vme_card));
    snap_vme_card.base_addr = UINT32_C(0x10000000);
    snap_vme_card.reg0 = UINT32_C(0xCAFE1234);
    assert(api->vme_bus_register(board->vme, snap_vme_card.base_addr, 256U, VME_ASPACE_A32, 0x62U,
                                 &snap_vme_card, &k_snap_dummy_vme_ops, NULL) == IVORY_OK);

    assert(ivory_snap_load_file(snap_path, cpu, mem, board, &store, api) == IVORY_OK);

    assert(cpu->instr_count == 7777U);
    assert(cpu->mem == mem);
    assert(cpu->scratchpad[3].raw == ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x42424242U).raw);
    assert(board->io_sram == mem->io_sram);
    assert(board->vme == saved_vme);
    assert(api->vme_bus_slot_count(board->vme) == 1U);
    {
        IvoryWord vme_got = {0};
        uint32_t direct_pma = MERLIN_VME_DIRECT_BASE_PMA | (snap_vme_card.base_addr >> 2);
        assert(api->ivory_mem_raw_read_pma(mem, direct_pma, &vme_got) == IVORY_OK);
        assert(vme_got.q.pointer == UINT32_C(0xCAFE1234));
    }
    assert(board->scsi.targets[0].fp == saved_fp);

    IvoryWord got = {0};
    assert(api->ivory_mem_raw_read_pma(mem, 1024U, &got) == IVORY_OK && got.raw == w_ram.raw);
    assert(api->ivory_mem_raw_read_pma(mem, MERLIN_VRAM_BASE_PMA + 64U, &got) == IVORY_OK &&
           got.raw == w_vram.raw);
    assert(api->ivory_mem_raw_read_pma(mem, MERLIN_IO_BOARD0_BASE_PMA + 8U, &got) == IVORY_OK &&
           got.raw == w_sram.raw);
    assert(mem->boot_prom[42].raw == w_prom.raw);

    scsi_pio_read_sector(api, board, 0U, 0U, sec_rd, blk_sz);
    assert(memcmp(sec_rd, sec_x, blk_sz) == 0);

    assert(store.input_count == 3U);
    assert(store.input_log[0].instr_count == 100U && store.input_log[0].kind == IVORY_INPUT_KEY_PKT &&
           store.input_log[0].arg0 == 0x0041);
    assert(store.input_log[1].instr_count == 200U && store.input_log[1].kind == IVORY_INPUT_MOUSE &&
           store.input_log[1].arg0 == -3 && store.input_log[1].arg1 == 9 &&
           store.input_log[1].arg2 == 0x02U);
    assert(store.input_log[2].instr_count == 300U && store.input_log[2].kind == IVORY_INPUT_SERIAL_RX &&
           store.input_log[2].arg0 == 1 && store.input_log[2].arg1 == (int32_t)'K');

    api->scsi_wd33c93_detach_all(&board->scsi);
    ivory_ckpt_destroy(&store);
    api->ivory_mem_destroy(mem);
    api->merlin_destroy(board);
    emu_aligned_free(cpu);
    emu_aligned_free(mem);
    emu_aligned_free(board);
    emu_unlink_file(disk_path);
    emu_unlink_file(snap_path);
    emu_unlink_file(bad_path);
    printf("PASS: test_snap_file_save_load_and_corruption\n");
}

/* ========================================================================== *
 * TEST 7B: MULTI-BANK COW CHECKPOINTS, SPARSE .snap v2 & v1 COMPATIBILITY    *
 * ========================================================================== */

static uint64_t snap_test_fnv1a_64(const uint8_t *data, size_t len) {
    uint64_t h = UINT64_C(14695981039346656037);
    for (size_t i = 0U; i < len; i++) {
        h ^= (uint64_t)data[i];
        h *= UINT64_C(1099511628211);
    }
    return h;
}

static void snap_test_put_le32(uint8_t *dst, uint32_t v) {
    dst[0] = (uint8_t)(v & 0xFFU);
    dst[1] = (uint8_t)((v >> 8) & 0xFFU);
    dst[2] = (uint8_t)((v >> 16) & 0xFFU);
    dst[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static void snap_test_put_le64(uint8_t *dst, uint64_t v) {
    for (uint32_t i = 0U; i < 8U; i++) {
        dst[i] = (uint8_t)((v >> (i * 8U)) & 0xFFU);
    }
}

static void test_multibank_cow_and_snap_v2_and_v1_compat(const IvoryCoreApi *api) {
    const uint32_t MW = UINT32_C(1048576);
    char tmp_dir[256];
    emu_temp_dir(tmp_dir, sizeof(tmp_dir));
    uint32_t pid = emu_pid();
    char snap_v2_path[320], snap_v1_path[320];
    snprintf(snap_v2_path, sizeof(snap_v2_path), "%s/test_snap_mb_v2_%u.snap", tmp_dir, pid);
    snprintf(snap_v1_path, sizeof(snap_v1_path), "%s/test_snap_mb_v1_%u.snap", tmp_dir, pid);

    /* Part A: 20 MW machine (Main 8 MW + Mem0 4 MW + Mem1 4 MW + Mem2 4 MW) */
    MerlinBoard *board = (MerlinBoard *)alloc_page_aligned(sizeof(MerlinBoard));
    IvoryMem *mem = (IvoryMem *)alloc_page_aligned(sizeof(IvoryMem));
    IvoryCpu *cpu = (IvoryCpu *)alloc_page_aligned(sizeof(IvoryCpu));
    IvoryCheckpointStore store;
    assert(board != NULL && mem != NULL && cpu != NULL);

    api->merlin_init(board, true);
    assert(api->ivory_mem_init(mem, 20U * MW, board) == IVORY_OK);
    api->ivory_cpu_init(cpu, mem);
    assert(ivory_ckpt_init(&store, mem->ram_words, mem->vram_words) == IVORY_OK);

    /* Confirm synthesized ECO register reports all 3 expansion memory boards */
    IvoryWord eco_w = { 0 };
    assert(api->merlin_io_read(board, MERLIN_VME_TIMEOUT_PMA, &eco_w) == IVORY_OK);
    assert(eco_w.q.pointer == UINT32_C(0xFFF51111));

    const uint32_t pma_b0 = 0x00001005U;
    const uint32_t pma_b1 = MERLIN_MEM_BOARD0_BASE_PMA + 0x00000203U;
    const uint32_t pma_b2 = MERLIN_MEM_BOARD1_BASE_PMA + 0x00001407U;
    const uint32_t pma_b3 = MERLIN_MEM_BOARD2_BASE_PMA + 0x00002809U;
    const uint32_t pma_b1_new = MERLIN_MEM_BOARD0_BASE_PMA + 0x00100011U;
    const uint32_t pma_b3_zero = MERLIN_MEM_BOARD2_BASE_PMA + 0x00200022U;

    const IvoryWord v0_b0 = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xB0000001U);
    const IvoryWord v0_b1 = ivory_make_word(IVORY_CDR_NIL,  DTP_FIXNUM, 0xB1000001U);
    const IvoryWord v0_b2 = ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 0xB2000001U);
    const IvoryWord v0_b3 = ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, 0xB3000001U);
    const IvoryWord v0_b3z = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xB37E0001U);

    assert(api->ivory_mem_raw_write_pma(mem, pma_b0, v0_b0) == IVORY_OK);
    assert(api->ivory_mem_raw_write_pma(mem, pma_b1, v0_b1) == IVORY_OK);
    assert(api->ivory_mem_raw_write_pma(mem, pma_b2, v0_b2) == IVORY_OK);
    assert(api->ivory_mem_raw_write_pma(mem, pma_b3, v0_b3) == IVORY_OK);
    assert(api->ivory_mem_raw_write_pma(mem, pma_b3_zero, v0_b3z) == IVORY_OK);
    cpu->instr_count = 1000U;

    uint32_t cp0 = 0U, cp1 = 0U;
    assert(ivory_ckpt_take(&store, cpu, mem, board, api, "mb-cp0", false, &cp0) == IVORY_OK);

    /* Mutate all 4 banks, add a new page in Mem0, and zero out pma_b3_zero in Mem2 */
    const IvoryWord v1_b0 = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xB0000002U);
    const IvoryWord v1_b1 = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xB1000002U);
    const IvoryWord v1_b2 = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xB2000002U);
    const IvoryWord v1_b3 = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xB3000002U);
    const IvoryWord v1_b1_new = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 0xB1999999U);
    const IvoryWord zero_w = { 0 };

    assert(api->ivory_mem_raw_write_pma(mem, pma_b0, v1_b0) == IVORY_OK);
    assert(api->ivory_mem_raw_write_pma(mem, pma_b1, v1_b1) == IVORY_OK);
    assert(api->ivory_mem_raw_write_pma(mem, pma_b2, v1_b2) == IVORY_OK);
    assert(api->ivory_mem_raw_write_pma(mem, pma_b3, v1_b3) == IVORY_OK);
    assert(api->ivory_mem_raw_write_pma(mem, pma_b1_new, v1_b1_new) == IVORY_OK);
    assert(api->ivory_mem_raw_write_pma(mem, pma_b3_zero, zero_w) == IVORY_OK);
    cpu->instr_count = 2000U;

    assert(ivory_ckpt_take(&store, cpu, mem, board, api, "mb-cp1", false, &cp1) == IVORY_OK);
    /* Sparse COW: 20 MW = 81,920 total pages, but unique stored pages must stay tiny */
    uint64_t uniq = ivory_ckpt_unique_pages(&store);
    assert(uniq > 0U && uniq < 64U);

    /* Mutate live memory after cp1 before rewinding */
    const IvoryWord v_trash = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xDEAD0000U);
    assert(api->ivory_mem_raw_write_pma(mem, pma_b0, v_trash) == IVORY_OK);
    assert(api->ivory_mem_raw_write_pma(mem, pma_b1, v_trash) == IVORY_OK);
    assert(api->ivory_mem_raw_write_pma(mem, pma_b2, v_trash) == IVORY_OK);
    assert(api->ivory_mem_raw_write_pma(mem, pma_b3, v_trash) == IVORY_OK);

    /* Rewind to cp0 -> all 4 banks revert, pma_b1_new reverts to 0, pma_b3_zero restored */
    assert(ivory_ckpt_restore(&store, cp0, cpu, mem, board, api) == IVORY_OK);
    assert(cpu->instr_count == 1000U);
    IvoryWord got = { 0 };
    assert(api->ivory_mem_raw_read_pma(mem, pma_b0, &got) == IVORY_OK && got.raw == v0_b0.raw);
    assert(api->ivory_mem_raw_read_pma(mem, pma_b1, &got) == IVORY_OK && got.raw == v0_b1.raw);
    assert(api->ivory_mem_raw_read_pma(mem, pma_b2, &got) == IVORY_OK && got.raw == v0_b2.raw);
    assert(api->ivory_mem_raw_read_pma(mem, pma_b3, &got) == IVORY_OK && got.raw == v0_b3.raw);
    assert(api->ivory_mem_raw_read_pma(mem, pma_b1_new, &got) == IVORY_OK && got.raw == 0U);
    assert(api->ivory_mem_raw_read_pma(mem, pma_b3_zero, &got) == IVORY_OK && got.raw == v0_b3z.raw);

    /* Forward restore to cp1 -> all 4 banks & sparse deletion match cp1 */
    assert(ivory_ckpt_restore(&store, cp1, cpu, mem, board, api) == IVORY_OK);
    assert(cpu->instr_count == 2000U);
    assert(api->ivory_mem_raw_read_pma(mem, pma_b0, &got) == IVORY_OK && got.raw == v1_b0.raw);
    assert(api->ivory_mem_raw_read_pma(mem, pma_b1, &got) == IVORY_OK && got.raw == v1_b1.raw);
    assert(api->ivory_mem_raw_read_pma(mem, pma_b2, &got) == IVORY_OK && got.raw == v1_b2.raw);
    assert(api->ivory_mem_raw_read_pma(mem, pma_b3, &got) == IVORY_OK && got.raw == v1_b3.raw);
    assert(api->ivory_mem_raw_read_pma(mem, pma_b1_new, &got) == IVORY_OK && got.raw == v1_b1_new.raw);
    assert(api->ivory_mem_raw_read_pma(mem, pma_b3_zero, &got) == IVORY_OK && got.raw == 0U);

    /* Part B: Sparse .snap v2 save/load across Bank 0 + Expansion Banks 1..3 */
    assert(ivory_snap_save_file(snap_v2_path, cpu, mem, board, &store, api) == IVORY_OK);
    {
        FILE *sf = fopen(snap_v2_path, "rb");
        assert(sf != NULL);
        assert(emu_fseek64(sf, 0, SEEK_END) == 0);
        int64_t snap_sz = emu_ftell64(sf);
        fclose(sf);
        /* 20 MW = 160 MiB virtual RAM, yet sparse .snap must stay compact (< 2 MiB) */
        assert(snap_sz > 64 && snap_sz < (2 * 1024 * 1024));
    }

    /* Clobber all 4 banks + extra expansion page, then load v2 .snap */
    const uint32_t pma_b2_extra = MERLIN_MEM_BOARD1_BASE_PMA + 0x00180004U;
    assert(api->ivory_mem_raw_write_pma(mem, pma_b0, v_trash) == IVORY_OK);
    assert(api->ivory_mem_raw_write_pma(mem, pma_b1, v_trash) == IVORY_OK);
    assert(api->ivory_mem_raw_write_pma(mem, pma_b2, v_trash) == IVORY_OK);
    assert(api->ivory_mem_raw_write_pma(mem, pma_b3, v_trash) == IVORY_OK);
    assert(api->ivory_mem_raw_write_pma(mem, pma_b2_extra, v_trash) == IVORY_OK);
    cpu->instr_count = 9999U;

    assert(ivory_snap_load_file(snap_v2_path, cpu, mem, board, &store, api) == IVORY_OK);
    assert(cpu->instr_count == 2000U);
    assert(api->ivory_mem_raw_read_pma(mem, pma_b0, &got) == IVORY_OK && got.raw == v1_b0.raw);
    assert(api->ivory_mem_raw_read_pma(mem, pma_b1, &got) == IVORY_OK && got.raw == v1_b1.raw);
    assert(api->ivory_mem_raw_read_pma(mem, pma_b2, &got) == IVORY_OK && got.raw == v1_b2.raw);
    assert(api->ivory_mem_raw_read_pma(mem, pma_b3, &got) == IVORY_OK && got.raw == v1_b3.raw);
    assert(api->ivory_mem_raw_read_pma(mem, pma_b1_new, &got) == IVORY_OK && got.raw == v1_b1_new.raw);
    assert(api->ivory_mem_raw_read_pma(mem, pma_b2_extra, &got) == IVORY_OK && got.raw == 0U);

    /* Taking a COW checkpoint right after snap_load must capture loaded expansion banks too */
    uint32_t cp_post_load = 0U;
    assert(ivory_ckpt_take(&store, cpu, mem, board, api, "post-load", false, &cp_post_load) == IVORY_OK);
    assert(api->ivory_mem_raw_write_pma(mem, pma_b2, v_trash) == IVORY_OK);
    assert(ivory_ckpt_restore(&store, cp_post_load, cpu, mem, board, api) == IVORY_OK);
    assert(api->ivory_mem_raw_read_pma(mem, pma_b2, &got) == IVORY_OK && got.raw == v1_b2.raw);

    /* Part C: Legacy .snap v1 backward compatibility (Bank 0 restored, Expansion Banks zeroed) */
    {
        MerlinBoard *b8 = (MerlinBoard *)alloc_page_aligned(sizeof(MerlinBoard));
        IvoryMem *m8 = (IvoryMem *)alloc_page_aligned(sizeof(IvoryMem));
        IvoryCpu *c8 = (IvoryCpu *)alloc_page_aligned(sizeof(IvoryCpu));
        api->merlin_init(b8, true);
        assert(api->ivory_mem_init(m8, 8U * MW, b8) == IVORY_OK);
        api->ivory_cpu_init(c8, m8);

        const IvoryWord v1_legacy_w = ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 0x01010101U);
        assert(api->ivory_mem_raw_write_pma(m8, pma_b0, v1_legacy_w) == IVORY_OK);
        c8->instr_count = 4321U;
        assert(ivory_snap_save_file(snap_v1_path, c8, m8, b8, NULL, api) == IVORY_OK);

        /* Convert saved 8 MW v2 .snap to genuine v1 .snap by stripping trailing 44-byte EBNK section */
        FILE *fp = fopen(snap_v1_path, "rb");
        assert(fp != NULL);
        assert(emu_fseek64(fp, 0, SEEK_END) == 0);
        int64_t fsz = emu_ftell64(fp);
        if (fsz <= 68 || (uint64_t)fsz > (uint64_t)SIZE_MAX / 2U) {
            abort();
        }
        assert(emu_fseek64(fp, 0, SEEK_SET) == 0);
        uint8_t *buf = (uint8_t *)malloc((size_t)fsz);
        assert(buf != NULL);
        assert(fread(buf, 1U, (size_t)fsz, fp) == (size_t)fsz);
        fclose(fp);

        const size_t ebnk_empty_bytes = 44U; /* EBNK(4) + count(4) + 3*(base+words+0pages)(36) */
        const size_t vme0_empty_bytes = 8U;  /* VME0(4) + len(4) */
        assert(memcmp(buf + (size_t)fsz - vme0_empty_bytes, "VME0", 4U) == 0);
        assert(memcmp(buf + (size_t)fsz - ebnk_empty_bytes - vme0_empty_bytes, "EBNK", 4U) == 0);

        /* Also verify a v2 .snap WITHOUT trailing VME0 chunk loads cleanly (pre-ABI-v5 compat) */
        {
            char snap_v2_novme_path[320];
            snprintf(snap_v2_novme_path, sizeof(snap_v2_novme_path), "%s/test_snap_mb_v2_novme_%u.snap",
                     tmp_dir, pid);
            size_t novme_payload_len = (size_t)fsz - 24U - vme0_empty_bytes;
            snap_test_put_le32(&buf[4], IVORY_SNAP_VERSION);
            snap_test_put_le64(&buf[8], (uint64_t)novme_payload_len);
            snap_test_put_le64(&buf[16], snap_test_fnv1a_64(&buf[24], novme_payload_len));
            FILE *nfp = fopen(snap_v2_novme_path, "wb");
            assert(nfp != NULL);
            assert(fwrite(buf, 1U, 24U + novme_payload_len, nfp) == 24U + novme_payload_len);
            fclose(nfp);
            assert(ivory_snap_load_file(snap_v2_novme_path, cpu, mem, board, &store, api) == IVORY_OK);
            assert(cpu->instr_count == 4321U);
            emu_unlink_file(snap_v2_novme_path);
        }

        size_t v1_payload_len = (size_t)fsz - 24U - ebnk_empty_bytes - vme0_empty_bytes;
        snap_test_put_le32(&buf[4], IVORY_SNAP_VERSION_V1);
        snap_test_put_le64(&buf[8], (uint64_t)v1_payload_len);
        snap_test_put_le64(&buf[16], snap_test_fnv1a_64(&buf[24], v1_payload_len));

        fp = fopen(snap_v1_path, "wb");
        assert(fp != NULL);
        assert(fwrite(buf, 1U, 24U + v1_payload_len, fp) == 24U + v1_payload_len);
        fclose(fp);
        free(buf);

        api->ivory_mem_destroy(m8);
        api->merlin_destroy(b8);
        emu_aligned_free(c8);
        emu_aligned_free(m8);
        emu_aligned_free(b8);

        /* Load v1 .snap onto the live 20 MW machine (with dirty expansion banks) */
        assert(api->ivory_mem_raw_write_pma(mem, pma_b1, v_trash) == IVORY_OK);
        assert(api->ivory_mem_raw_write_pma(mem, pma_b2, v_trash) == IVORY_OK);
        assert(api->ivory_mem_raw_write_pma(mem, pma_b3, v_trash) == IVORY_OK);

        assert(ivory_snap_load_file(snap_v1_path, cpu, mem, board, &store, api) == IVORY_OK);
        assert(cpu->instr_count == 4321U);
        assert(api->ivory_mem_raw_read_pma(mem, pma_b0, &got) == IVORY_OK && got.raw == v1_legacy_w.raw);
        assert(api->ivory_mem_raw_read_pma(mem, pma_b1, &got) == IVORY_OK && got.raw == 0U);
        assert(api->ivory_mem_raw_read_pma(mem, pma_b2, &got) == IVORY_OK && got.raw == 0U);
        assert(api->ivory_mem_raw_read_pma(mem, pma_b3, &got) == IVORY_OK && got.raw == 0U);
    }

    ivory_ckpt_destroy(&store);
    api->ivory_mem_destroy(mem);
    emu_aligned_free(cpu);
    emu_aligned_free(mem);
    emu_aligned_free(board);
    emu_unlink_file(snap_v2_path);
    emu_unlink_file(snap_v1_path);
    printf("PASS: test_multibank_cow_and_snap_v2_and_v1_compat\n");
}

/* ========================================================================== *
 * TEST 8: REAL DYNAMIC HOT-RELOAD OF libivory_core (.so / .dll)              *
 * ========================================================================== */

static void test_dlopen_hot_reload(const char *so_path) {
    IvoryCoreLoader loader;
    memset(&loader, 0, sizeof(loader));
    char err[256] = {0};

    assert(ivory_core_loader_open(&loader, so_path, err, sizeof(err)) == IVORY_OK);
    assert(loader.api != NULL);
    assert(loader.api->abi_version == IVORY_CORE_ABI_VERSION);
    assert(loader.api->abi_version == 7U);
    assert(loader.api->struct_size == sizeof(IvoryCoreApi));
    assert(loader.api->cpu_size == sizeof(IvoryCpu));
    assert(loader.api->mem_size == sizeof(IvoryMem));
    assert(loader.api->board_size == sizeof(MerlinBoard));
    assert(loader.api->ft_ctx_version >= 1U);
    assert(loader.api->ft_ctx_size > 0U);
    assert(loader.api->vme_framethrower_attach_config != NULL);
    assert(loader.api->vme_framethrower_validate != NULL);
    assert(loader.api->vme_framethrower_has_active_lle != NULL);
    assert(loader.api->vme_framethrower_ctx_meta != NULL);
    assert(loader.api->vme_framethrower_ckpt_ctrl_size != NULL);
    assert(loader.api->vme_framethrower_step_cycles != NULL);
    assert(loader.reload_count == 0U);

    MerlinBoard *board = (MerlinBoard *)alloc_page_aligned(sizeof(MerlinBoard));
    IvoryMem *mem = (IvoryMem *)alloc_page_aligned(sizeof(IvoryMem));
    IvoryCpu *cpu = (IvoryCpu *)alloc_page_aligned(sizeof(IvoryCpu));
    assert(board != NULL && mem != NULL && cpu != NULL);

    loader.api->merlin_init(board, true);
    assert(board->vme != NULL);
    assert(loader.api->ivory_mem_init(mem, 16384U, board) == IVORY_OK);
    loader.api->ivory_cpu_init(cpu, mem);

    /* Attach a dummy VME card to verify VmeBus survival & vme_bus_rebind_ops across hot-reload */
    SnapDummyVmeCard reload_vme_card;
    memset(&reload_vme_card, 0, sizeof(reload_vme_card));
    reload_vme_card.base_addr = UINT32_C(0x10000000);
    reload_vme_card.reg0 = UINT32_C(0x11223344);
    reload_vme_card.irq_mask = (uint8_t)(1U << 3); /* IRQ4 */
    assert(loader.api->vme_bus_register(board->vme, reload_vme_card.base_addr, 256U,
                                        VME_ASPACE_A32, 0x64U, &reload_vme_card,
                                        &k_snap_dummy_vme_ops, NULL) == IVORY_OK);
    VmeBus *orig_vme = board->vme;
    const uint32_t vme_direct_pma = MERLIN_VME_DIRECT_BASE_PMA | (reload_vme_card.base_addr >> 2);
    {
        IvoryWord vme_pre = {0};
        assert(loader.api->ivory_mem_raw_read_pma(mem, vme_direct_pma, &vme_pre) == IVORY_OK);
        assert(vme_pre.q.pointer == UINT32_C(0x11223344));
    }

    /* Place 4 fullword fixnum constant pushes at 0xF8001000..0xF8001003 */
    for (uint32_t i = 0U; i < 4U; i++) {
        assert(loader.api->ivory_mem_raw_write_pma(
                   mem, 0x00001000U + i,
                   ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x50U + i)) == IVORY_OK);
    }
    IvoryWord sentinel = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x12345678U);
    assert(loader.api->ivory_mem_raw_write_pma(mem, 0x00000500U, sentinel) == IVORY_OK);

    loader.api->ivory_cpu_reset(cpu, 0xF8001000U);
    assert(loader.api->ivory_cpu_step(cpu) == IVORY_OK);
    assert(loader.api->ivory_cpu_step(cpu) == IVORY_OK);
    assert(cpu->instr_count == 2U);

    /* Hot-reload libivory_core in-place while guest state stays live */
    assert(ivory_core_loader_reload(&loader, NULL, err, sizeof(err)) == IVORY_OK);
    assert(loader.reload_count == 1U);
    assert(loader.api != NULL);
    assert(loader.api->abi_version == IVORY_CORE_ABI_VERSION);
    assert(board->vme == orig_vme);
    loader.api->vme_bus_rebind_ops(board->vme);
    assert(loader.api->vme_bus_slot_count(board->vme) == 1U);
    {
        VmeSlotInfo sinfo;
        assert(loader.api->vme_bus_get_slot_info(board->vme, 0U, &sinfo));
        assert(sinfo.occupied && sinfo.base_addr == reload_vme_card.base_addr &&
               sinfo.irq_vector == 0x64U && sinfo.pending_irq_mask == (1U << 3));
        assert(loader.api->ivory_mem_raw_write_pma(
                   mem, vme_direct_pma,
                   ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x55667788))) == IVORY_OK);
        IvoryWord vme_post = {0};
        assert(loader.api->ivory_mem_raw_read_pma(mem, vme_direct_pma, &vme_post) == IVORY_OK);
        assert(vme_post.q.pointer == UINT32_C(0x55667788));
    }

    /* Continue executing and reading live RAM with reloaded core */
    IvoryWord got = {0};
    assert(loader.api->ivory_mem_raw_read_pma(mem, 0x00000500U, &got) == IVORY_OK);
    assert(got.raw == sentinel.raw);

    assert(loader.api->ivory_cpu_step(cpu) == IVORY_OK);
    assert(loader.api->ivory_cpu_step(cpu) == IVORY_OK);
    assert(cpu->instr_count == 4U);

    IvoryWord tos = {0};
    assert(loader.api->ivory_cpu_read_stack(cpu, (uint32_t)cpu->sp.q.pointer, &tos) == IVORY_OK);
    assert(tos.q.data_type == DTP_FIXNUM && tos.q.pointer == 0x53U);

    /* Reloading a missing/invalid library must fail gracefully and keep previous working core */
    char missing_path[320];
    char tmp_dir[256];
    emu_temp_dir(tmp_dir, sizeof(tmp_dir));
    snprintf(missing_path, sizeof(missing_path), "%s/nonexistent_ivory_core_missing_%u%s",
             tmp_dir, emu_pid(), IVORY_CORE_EXT);
    assert(ivory_core_loader_reload(&loader, missing_path, err, sizeof(err)) != IVORY_OK);
    assert(loader.reload_count == 1U);
    assert(loader.api != NULL);
    got.raw = 0U;
    assert(loader.api->ivory_mem_raw_read_pma(mem, 0x00000500U, &got) == IVORY_OK);
    assert(got.raw == sentinel.raw);

    loader.api->ivory_mem_destroy(mem);
    loader.api->merlin_destroy(board);
    ivory_core_loader_close(&loader);
    emu_aligned_free(cpu);
    emu_aligned_free(mem);
    emu_aligned_free(board);
    printf("PASS: test_dlopen_hot_reload\n");
}

/* ========================================================================== *
 * TEST 7C: FRAMETHROWER COW REWIND, MEMORY ACCOUNTING & .snap HEAD RESET     *
 * ========================================================================== */

static uint32_t snap_ft_direct_pma(uint32_t vme_addr) {
    return MERLIN_VME_DIRECT_BASE_PMA | ((vme_addr & UINT32_C(0x3FFFFFFF)) >> 2);
}

static uint32_t snap_ft_local_addr(uint32_t base, uint32_t slot, uint32_t dev_w) {
    uint32_t word_off = FT_WORD_LOCAL_SLOT0_BASE | ((slot & 7U) << 20) |
                        (dev_w & UINT32_C(0x000FFFFF));
    return base + (word_off << 2);
}

static uint32_t snap_ft_global_addr(uint32_t base, uint32_t dev_w) {
    uint32_t word_off = FT_WORD_GLOBAL_BASE | (dev_w & UINT32_C(0x000FFFFF));
    return base + (word_off << 2);
}

static uint32_t snap_ft_mode_addr(uint32_t base, uint32_t seg, uint32_t seg_w) {
    uint32_t word_off = ((seg & 7U) << 24) | (seg_w & UINT32_C(0x00FFFFFF));
    return base + (word_off << 2);
}

static void snap_ft_write32(const IvoryCoreApi *api, IvoryMem *mem, uint32_t vme_addr, uint32_t v) {
    assert(api->ivory_mem_raw_write_pma(
               mem, snap_ft_direct_pma(vme_addr),
               ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, v)) == IVORY_OK);
}

static uint32_t snap_ft_read32(const IvoryCoreApi *api, IvoryMem *mem, uint32_t vme_addr) {
    IvoryWord w = {0};
    assert(api->ivory_mem_raw_read_pma(mem, snap_ft_direct_pma(vme_addr), &w) == IVORY_OK);
    return w.q.pointer;
}

static void snap_ft_load_counter_loop(const IvoryCoreApi *api, IvoryMem *mem,
                                      uint32_t base, uint32_t num_photons) {
    /* Authentic 3-word XL-8136/8137 loop on every board:
     *   0x0000: 0x06810A01  cont ; addi r1, r1, 1
     *   0x0001: 0x02FFFFFF  br #x0000
     *   0x0002: 0x06E00000  nop (delay slot) */
    for (uint32_t b = 0U; b < num_photons; b++) {
        snap_ft_write32(api, mem, snap_ft_local_addr(base, b, FT_DEV_UCODE_BANK0_BASE + 0U),
                        UINT32_C(0x06810A01));
        snap_ft_write32(api, mem, snap_ft_local_addr(base, b, FT_DEV_UCODE_BANK1_BASE + 0U), 0U);
        snap_ft_write32(api, mem, snap_ft_local_addr(base, b, FT_DEV_UCODE_BANK0_BASE + 1U),
                        UINT32_C(0x02FFFFFF));
        snap_ft_write32(api, mem, snap_ft_local_addr(base, b, FT_DEV_UCODE_BANK1_BASE + 1U), 0U);
        snap_ft_write32(api, mem, snap_ft_local_addr(base, b, FT_DEV_UCODE_BANK0_BASE + 2U),
                        UINT32_C(0x06E00000));
        snap_ft_write32(api, mem, snap_ft_local_addr(base, b, FT_DEV_UCODE_BANK1_BASE + 2U), 0U);
    }
    for (uint32_t b = 0U; b < num_photons; b++) {
        uint32_t mc = snap_ft_read32(api, mem, snap_ft_local_addr(base, b, FT_DEV_MAIN_CONTROL));
        snap_ft_write32(api, mem, snap_ft_local_addr(base, b, FT_DEV_MAIN_CONTROL),
                        mc & ~(FT_MC_RUN | FT_MC_ASQ_RESET_N));
    }
    for (uint32_t b = 0U; b < num_photons; b++) {
        uint32_t mc = snap_ft_read32(api, mem, snap_ft_local_addr(base, b, FT_DEV_MAIN_CONTROL));
        snap_ft_write32(api, mem, snap_ft_local_addr(base, b, FT_DEV_MAIN_CONTROL),
                        mc | FT_MC_ASQ_RESET_N | FT_MC_RUN);
    }
}

static void test_framethrower_cow_rewind_and_snap_head_reset(const IvoryCoreApi *api) {
    char tmp_dir[256];
    emu_temp_dir(tmp_dir, sizeof(tmp_dir));
    char snap_path[320];
    snprintf(snap_path, sizeof(snap_path), "%s/test_ft_cow_%u.snap", tmp_dir, emu_pid());

    MerlinBoard *board = (MerlinBoard *)alloc_page_aligned(sizeof(MerlinBoard));
    IvoryMem    *mem   = (IvoryMem *)alloc_page_aligned(sizeof(IvoryMem));
    IvoryCpu    *cpu   = (IvoryCpu *)alloc_page_aligned(sizeof(IvoryCpu));
    IvoryCheckpointStore store;

    api->merlin_init(board, true);
    assert(api->ivory_mem_init(mem, 16384U, board) == IVORY_OK);
    api->ivory_cpu_init(cpu, mem);
    assert(ivory_ckpt_init(&store, mem->ram_words, mem->vram_words) == IVORY_OK);
    assert(api->merlin_io_write(board, MERLIN_VME_DIRECT_AM_PMA,
                                ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);

    const uint32_t base = VME_FRAMETHROWER_DEFAULT_BASE;
    FrameThrowerConfig cfg;
    vme_framethrower_config_init(&cfg);
    cfg.boards = VME_FRAMETHROWER_BOARDS_4;
    cfg.width  = 64U;
    cfg.height = 32U;
    cfg.mode   = FT_MODE_LLE;
    assert(api->vme_framethrower_attach_config(board, base, &cfg, NULL) == IVORY_OK);

    snap_ft_write32(api, mem, snap_ft_global_addr(base, FT_DEV_DISP_MEM_MODE_0 + 2U),
                    FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PIXEL);
    snap_ft_load_counter_loop(api, mem, base, 4U);

    /* Populate VRAM, Scratchpad, and step LLE ASQ 18 cycles before cp0 */
    snap_ft_write32(api, mem, snap_ft_mode_addr(base, 2U, 10U), UINT32_C(0x44332211));
    snap_ft_write32(api, mem, snap_ft_local_addr(base, 1U, 0x0050U), UINT32_C(0xCAFE0001));
    assert(api->vme_framethrower_step_cycles(board, 18U) == 18U);

    FrameThrowerBoardRegs regs_cp0;
    FrameThrowerBoardStatus bst_cp0;
    assert(api->vme_framethrower_get_board_regs(board, 0U, &regs_cp0));
    assert(api->vme_framethrower_get_board_status(board, 0U, &bst_cp0));
    assert(regs_cp0.r[1] > 0U && bst_cp0.cycle_count >= 18U);
    cpu->instr_count = 100U;

    uint32_t cp0 = 0U, cp1 = 0U;
    assert(ivory_ckpt_take(&store, cpu, mem, board, api, "ft-cp0", false, &cp0) == IVORY_OK);
    const IvoryCheckpoint *c0 = ivory_ckpt_find_by_id(&store, cp0);
    assert(c0 != NULL && c0->ft_ctrl_blob != NULL && c0->ft_ctrl_len > 0U);
    assert(c0->ft_page_count == 4U * 2144U);
    uint64_t mem_bytes_cp0 = ivory_ckpt_memory_bytes(&store);
    assert(mem_bytes_cp0 >= (uint64_t)c0->ft_ctrl_len + UINT64_C(4096));

    /* Mutate VRAM (new page), Scratchpad (new page), microcode (0x0010), and step 18 more cycles */
    snap_ft_write32(api, mem, snap_ft_mode_addr(base, 2U, 10U), UINT32_C(0x88776655));
    snap_ft_write32(api, mem, snap_ft_mode_addr(base, 2U, 8192U), UINT32_C(0xAABBCCDD));
    snap_ft_write32(api, mem, snap_ft_local_addr(base, 1U, 0x0050U), UINT32_C(0xCAFE0002));
    snap_ft_write32(api, mem, snap_ft_local_addr(base, 0U, FT_DEV_UCODE_BANK0_BASE + 0x0010U),
                    UINT32_C(0x06E00000));
    assert(api->vme_framethrower_step_cycles(board, 18U) == 18U);

    FrameThrowerBoardRegs regs_cp1;
    FrameThrowerBoardStatus bst_cp1;
    assert(api->vme_framethrower_get_board_regs(board, 0U, &regs_cp1));
    assert(api->vme_framethrower_get_board_status(board, 0U, &bst_cp1));
    assert(regs_cp1.r[1] > regs_cp0.r[1]);
    assert(bst_cp1.cycle_count > bst_cp0.cycle_count);
    cpu->instr_count = 200U;

    assert(ivory_ckpt_take(&store, cpu, mem, board, api, "ft-cp1", false, &cp1) == IVORY_OK);
    uint64_t mem_bytes_cp1 = ivory_ckpt_memory_bytes(&store);
    assert(mem_bytes_cp1 > mem_bytes_cp0);
    /* Sparse COW: total memory must stay far below 2x flat 34 MiB copy */
    assert(mem_bytes_cp1 < (UINT64_C(8) * 1024U * 1024U));

    /* Clobber live FT state and rewind to cp0 */
    snap_ft_write32(api, mem, snap_ft_mode_addr(base, 2U, 10U), UINT32_C(0xDEADBEEF));
    snap_ft_write32(api, mem, snap_ft_local_addr(base, 1U, 0x0050U), UINT32_C(0xBAD0BAD0));
    assert(api->vme_framethrower_step_cycles(board, 30U) == 30U);

    assert(ivory_ckpt_restore(&store, cp0, cpu, mem, board, api) == IVORY_OK);
    assert(cpu->instr_count == 100U);
    assert(snap_ft_read32(api, mem, snap_ft_mode_addr(base, 2U, 10U)) == UINT32_C(0x44332211));
    assert(snap_ft_read32(api, mem, snap_ft_mode_addr(base, 2U, 8192U)) == 0U);
    assert(snap_ft_read32(api, mem, snap_ft_local_addr(base, 1U, 0x0050U)) == UINT32_C(0xCAFE0001));
    assert(snap_ft_read32(api, mem, snap_ft_local_addr(base, 0U, FT_DEV_UCODE_BANK0_BASE + 0x0010U)) == 0U);

    FrameThrowerBoardRegs regs_rew;
    FrameThrowerBoardStatus bst_rew;
    assert(api->vme_framethrower_get_board_regs(board, 0U, &regs_rew));
    assert(api->vme_framethrower_get_board_status(board, 0U, &bst_rew));
    assert(regs_rew.r[1] == regs_cp0.r[1]);
    assert(bst_rew.cycle_count == bst_cp0.cycle_count);

    /* Deterministic rewind replay: stepping 18 cycles from restored cp0 must match cp1 exactly */
    assert(api->vme_framethrower_step_cycles(board, 18U) == 18U);
    assert(api->vme_framethrower_get_board_regs(board, 0U, &regs_rew));
    assert(api->vme_framethrower_get_board_status(board, 0U, &bst_rew));
    assert(regs_rew.r[1] == regs_cp1.r[1]);
    assert(bst_rew.cycle_count == bst_cp1.cycle_count);

    /* Forward restore to cp1 and save .snap (VME0 -> VFT0 v3) */
    assert(ivory_ckpt_restore(&store, cp1, cpu, mem, board, api) == IVORY_OK);
    assert(snap_ft_read32(api, mem, snap_ft_mode_addr(base, 2U, 10U)) == UINT32_C(0x88776655));
    assert(snap_ft_read32(api, mem, snap_ft_mode_addr(base, 2U, 8192U)) == UINT32_C(0xAABBCCDD));
    assert(snap_ft_read32(api, mem, snap_ft_local_addr(base, 0U, FT_DEV_UCODE_BANK0_BASE + 0x0010U)) ==
           UINT32_C(0x06E00000));
    assert(ivory_snap_save_file(snap_path, cpu, mem, board, &store, api) == IVORY_OK);

    /* Mutate live state, load .snap, then immediately take a COW checkpoint to verify
     * .snap-load head_ft_pages reset + mark_all_dirty captured the loaded FT pages cleanly */
    snap_ft_write32(api, mem, snap_ft_mode_addr(base, 2U, 10U), UINT32_C(0x11111111));
    snap_ft_write32(api, mem, snap_ft_local_addr(base, 1U, 0x0050U), UINT32_C(0x22222222));
    assert(ivory_snap_load_file(snap_path, cpu, mem, board, &store, api) == IVORY_OK);
    assert(snap_ft_read32(api, mem, snap_ft_mode_addr(base, 2U, 10U)) == UINT32_C(0x88776655));
    assert(snap_ft_read32(api, mem, snap_ft_local_addr(base, 1U, 0x0050U)) == UINT32_C(0xCAFE0002));

    uint32_t cp_post_snap = 0U;
    assert(ivory_ckpt_take(&store, cpu, mem, board, api, "post-snap", false, &cp_post_snap) == IVORY_OK);
    snap_ft_write32(api, mem, snap_ft_mode_addr(base, 2U, 10U), UINT32_C(0x99999999));
    snap_ft_write32(api, mem, snap_ft_local_addr(base, 1U, 0x0050U), UINT32_C(0x88888888));
    assert(ivory_ckpt_restore(&store, cp_post_snap, cpu, mem, board, api) == IVORY_OK);
    assert(snap_ft_read32(api, mem, snap_ft_mode_addr(base, 2U, 10U)) == UINT32_C(0x88776655));
    assert(snap_ft_read32(api, mem, snap_ft_local_addr(base, 1U, 0x0050U)) == UINT32_C(0xCAFE0002));

    ivory_ckpt_destroy(&store);
    api->ivory_mem_destroy(mem);
    api->merlin_destroy(board);
    emu_aligned_free(cpu);
    emu_aligned_free(mem);
    emu_aligned_free(board);
    emu_unlink_file(snap_path);
    printf("PASS: test_framethrower_cow_rewind_and_snap_head_reset\n");
}

static void test_framethrower_next_ca_isr_and_ramdac_lanes(const IvoryCoreApi *api) {
    /* Regression test: verify ASQ next_ca<31> (intr_level == 1 inside ISR) AND
     * all 4 per-lane Bt461 RAMDAC indirect address bytes (ramdac_addr_lo/hi[0..3])
     * survive BOTH IvoryCheckpoint COW take/restore AND VFT0 v3 serialize/deserialize
     * (plus .snap file round-trip) bit-identically. */
    char tmp_dir[256];
    emu_temp_dir(tmp_dir, sizeof(tmp_dir));
    char snap_path[320];
    snprintf(snap_path, sizeof(snap_path), "%s/test_ft_isr_ramdac_%u.snap", tmp_dir, emu_pid());

    MerlinBoard *board = (MerlinBoard *)alloc_page_aligned(sizeof(MerlinBoard));
    IvoryMem    *mem   = (IvoryMem *)alloc_page_aligned(sizeof(IvoryMem));
    IvoryCpu    *cpu   = (IvoryCpu *)alloc_page_aligned(sizeof(IvoryCpu));
    IvoryCheckpointStore store;

    api->merlin_init(board, true);
    assert(api->ivory_mem_init(mem, 16384U, board) == IVORY_OK);
    api->ivory_cpu_init(cpu, mem);
    assert(ivory_ckpt_init(&store, mem->ram_words, mem->vram_words) == IVORY_OK);
    assert(api->merlin_io_write(board, MERLIN_VME_DIRECT_AM_PMA,
                                ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);

    const uint32_t base = VME_FRAMETHROWER_DEFAULT_BASE;
    FrameThrowerConfig cfg;
    vme_framethrower_config_init(&cfg);
    cfg.boards = VME_FRAMETHROWER_BOARDS_4;
    cfg.width  = 64U;
    cfg.height = 32U;
    cfg.mode   = FT_MODE_LLE;
    assert(api->vme_framethrower_attach_config(board, base, &cfg, NULL) == IVORY_OK);

    /* Board 0 program: enable EXT4 with .ibr=0x80000100, enter ISR @0x140 (CA<31>=1)
     * and loop incrementing r1 inside ISR so intr_level==1 and next_ca<31>==1. */
    const uint32_t base_prog[] = {
        UINT32_C(0x06400100), /* cont ; ldhi r0, 0x0100 */
        UINT32_C(0x06608000), /* cont ; mhwhi r0, 0x8000 */
        UINT32_C(0x00207800), /* mov .ibr, r0 */
        UINT32_C(0x06400000), /* cont ; ldhi r0, 0x0000 */
        UINT32_C(0x0660FC10), /* cont ; mhwhi r0, 0xFC10 (TOS=31 + MEN + EXT4EN) */
        UINT32_C(0x00204000), /* mov .ssr, r0 */
        UINT32_C(0x02000000), /* br 0 */
        UINT32_C(0x06E00000)  /* cont ; nop */
    };
    for (uint32_t i = 0U; i < (uint32_t)(sizeof(base_prog) / sizeof(base_prog[0])); i++) {
        snap_ft_write32(api, mem, snap_ft_local_addr(base, 0U, FT_DEV_UCODE_BANK0_BASE + i),
                        base_prog[i]);
        snap_ft_write32(api, mem, snap_ft_local_addr(base, 0U, FT_DEV_UCODE_BANK1_BASE + i), 0U);
    }
    for (uint32_t v = 0U; v < 16U; v++) {
        uint32_t va = 0x100U + v * 4U;
        snap_ft_write32(api, mem, snap_ft_local_addr(base, 0U, FT_DEV_UCODE_BANK0_BASE + va + 0U),
                        UINT32_C(0x02000000) | ((0x140U - va) & UINT32_C(0x00FFFFFF)));
        snap_ft_write32(api, mem, snap_ft_local_addr(base, 0U, FT_DEV_UCODE_BANK1_BASE + va + 0U), 0U);
        snap_ft_write32(api, mem, snap_ft_local_addr(base, 0U, FT_DEV_UCODE_BANK0_BASE + va + 1U),
                        UINT32_C(0x06E00000));
        snap_ft_write32(api, mem, snap_ft_local_addr(base, 0U, FT_DEV_UCODE_BANK1_BASE + va + 1U), 0U);
    }
    snap_ft_write32(api, mem, snap_ft_local_addr(base, 0U, FT_DEV_UCODE_BANK0_BASE + 0x140U),
                    UINT32_C(0x06810A01)); /* cont ; addi r1, r1, 1 */
    snap_ft_write32(api, mem, snap_ft_local_addr(base, 0U, FT_DEV_UCODE_BANK1_BASE + 0x140U), 0U);
    snap_ft_write32(api, mem, snap_ft_local_addr(base, 0U, FT_DEV_UCODE_BANK0_BASE + 0x141U),
                    UINT32_C(0x02FFFFFF)); /* br -1 -> 0x140 (stays at CA<31>=1) */
    snap_ft_write32(api, mem, snap_ft_local_addr(base, 0U, FT_DEV_UCODE_BANK1_BASE + 0x141U), 0U);
    snap_ft_write32(api, mem, snap_ft_local_addr(base, 0U, FT_DEV_UCODE_BANK0_BASE + 0x142U),
                    UINT32_C(0x06E00000)); /* nop */
    snap_ft_write32(api, mem, snap_ft_local_addr(base, 0U, FT_DEV_UCODE_BANK1_BASE + 0x142U), 0U);

    /* Idle self-loop on boards 1..3 */
    for (uint32_t b = 1U; b < 4U; b++) {
        snap_ft_write32(api, mem, snap_ft_local_addr(base, b, FT_DEV_UCODE_BANK0_BASE + 0U),
                        UINT32_C(0x02000000));
        snap_ft_write32(api, mem, snap_ft_local_addr(base, b, FT_DEV_UCODE_BANK1_BASE + 0U), 0U);
        snap_ft_write32(api, mem, snap_ft_local_addr(base, b, FT_DEV_UCODE_BANK0_BASE + 1U),
                        UINT32_C(0x06E00000));
        snap_ft_write32(api, mem, snap_ft_local_addr(base, b, FT_DEV_UCODE_BANK1_BASE + 1U), 0U);
    }

    /* Reset & start all 4 boards, assert EXT4 on board 0, step into ISR loop */
    for (uint32_t b = 0U; b < 4U; b++) {
        uint32_t mc = snap_ft_read32(api, mem, snap_ft_local_addr(base, b, FT_DEV_MAIN_CONTROL));
        snap_ft_write32(api, mem, snap_ft_local_addr(base, b, FT_DEV_MAIN_CONTROL),
                        mc & ~(FT_MC_RUN | FT_MC_ASQ_RESET_N));
    }
    for (uint32_t b = 0U; b < 4U; b++) {
        uint32_t mc = snap_ft_read32(api, mem, snap_ft_local_addr(base, b, FT_DEV_MAIN_CONTROL));
        uint32_t extra = (b == 0U) ? FT_MC_INTERRUPT : 0U;
        snap_ft_write32(api, mem, snap_ft_local_addr(base, b, FT_DEV_MAIN_CONTROL),
                        mc | FT_MC_ASQ_RESET_N | FT_MC_RUN | extra);
    }
    assert(api->vme_framethrower_step_cycles(board, 24U) == 24U);

    FrameThrowerBoardRegs regs_saved;
    assert(api->vme_framethrower_get_board_regs(board, 0U, &regs_saved));
    assert(regs_saved.intr_level == 1U);
    assert((regs_saved.next_ca & UINT32_C(0x80000000)) != 0U);
    assert(regs_saved.r[1] > 0U);

    /* Program distinct per-lane RAMDAC low/high indirect addresses on all 4 boards */
    const uint32_t exp_lo[4] = {
        UINT32_C(0x11223344), UINT32_C(0x55667788),
        UINT32_C(0x99AABBCC), UINT32_C(0xDDEEFF12)
    };
    const uint32_t exp_hi[4] = {
        UINT32_C(0x03020100), UINT32_C(0x00030201),
        UINT32_C(0x01000302), UINT32_C(0x02010003)
    };
    for (uint32_t b = 0U; b < 4U; b++) {
        snap_ft_write32(api, mem, snap_ft_local_addr(base, b, FT_DEV_RAMDAC_CTRL_0), exp_lo[b]);
        snap_ft_write32(api, mem, snap_ft_local_addr(base, b, FT_DEV_RAMDAC_CTRL_1), exp_hi[b]);
        assert(snap_ft_read32(api, mem, snap_ft_local_addr(base, b, FT_DEV_RAMDAC_CTRL_0)) == exp_lo[b]);
        assert(snap_ft_read32(api, mem, snap_ft_local_addr(base, b, FT_DEV_RAMDAC_CTRL_1)) == exp_hi[b]);
    }

    /* 1. Capture BOTH COW checkpoint AND direct VFT0 v3 blob AND .snap file */
    uint32_t cp_isr = 0U;
    assert(ivory_ckpt_take(&store, cpu, mem, board, api, "ft-isr-ramdac", false, &cp_isr) == IVORY_OK);

    size_t vft_need = api->vme_framethrower_serialize(board, NULL, 0U);
    assert(vft_need > 0U);
    uint8_t *vft_buf = (uint8_t *)malloc(vft_need);
    assert(vft_buf != NULL);
    assert(api->vme_framethrower_serialize(board, vft_buf, vft_need) == vft_need);
    assert(ivory_snap_save_file(snap_path, cpu, mem, board, &store, api) == IVORY_OK);

    /* 2. Clobber live ASQ (drop intr_level=0, next_ca<31>=0) and wipe RAMDAC lanes */
    {
        uint32_t mc0 = snap_ft_read32(api, mem, snap_ft_local_addr(base, 0U, FT_DEV_MAIN_CONTROL));
        snap_ft_write32(api, mem, snap_ft_local_addr(base, 0U, FT_DEV_MAIN_CONTROL),
                        mc0 & ~(FT_MC_RUN | FT_MC_ASQ_RESET_N | FT_MC_INTERRUPT));
        for (uint32_t b = 0U; b < 4U; b++) {
            snap_ft_write32(api, mem, snap_ft_local_addr(base, b, FT_DEV_RAMDAC_CTRL_0), 0U);
            snap_ft_write32(api, mem, snap_ft_local_addr(base, b, FT_DEV_RAMDAC_CTRL_1), 0U);
        }
        FrameThrowerBoardRegs regs_clob;
        assert(api->vme_framethrower_get_board_regs(board, 0U, &regs_clob));
        assert(regs_clob.intr_level == 0U && (regs_clob.next_ca & UINT32_C(0x80000000)) == 0U);
    }

    /* 3. Verify COW restore preserves next_ca<31> AND per-lane RAMDAC addresses bit-identically */
    assert(ivory_ckpt_restore(&store, cp_isr, cpu, mem, board, api) == IVORY_OK);
    {
        FrameThrowerBoardRegs regs_cow;
        assert(api->vme_framethrower_get_board_regs(board, 0U, &regs_cow));
        assert(regs_cow.intr_level == 1U);
        assert(regs_cow.ca == regs_saved.ca);
        assert(regs_cow.next_ca == regs_saved.next_ca);
        assert((regs_cow.next_ca & UINT32_C(0x80000000)) != 0U);
        assert(regs_cow.r[1] == regs_saved.r[1]);
        for (uint32_t b = 0U; b < 4U; b++) {
            assert(snap_ft_read32(api, mem, snap_ft_local_addr(base, b, FT_DEV_RAMDAC_CTRL_0)) == exp_lo[b]);
            assert(snap_ft_read32(api, mem, snap_ft_local_addr(base, b, FT_DEV_RAMDAC_CTRL_1)) == exp_hi[b]);
        }
        /* Resumed execution must stay in ISR (intr_level==1, next_ca<31>==1) */
        assert(api->vme_framethrower_step_cycles(board, 6U) == 6U);
        assert(api->vme_framethrower_get_board_regs(board, 0U, &regs_cow));
        assert(regs_cow.intr_level == 1U);
        assert((regs_cow.next_ca & UINT32_C(0x80000000)) != 0U);
        assert(regs_cow.r[1] > regs_saved.r[1]);
    }

    /* 4. Clobber again and verify direct VFT0 v3 deserialize preserves both bit-identically */
    {
        uint32_t mc0 = snap_ft_read32(api, mem, snap_ft_local_addr(base, 0U, FT_DEV_MAIN_CONTROL));
        snap_ft_write32(api, mem, snap_ft_local_addr(base, 0U, FT_DEV_MAIN_CONTROL),
                        mc0 & ~(FT_MC_RUN | FT_MC_ASQ_RESET_N | FT_MC_INTERRUPT));
        for (uint32_t b = 0U; b < 4U; b++) {
            snap_ft_write32(api, mem, snap_ft_local_addr(base, b, FT_DEV_RAMDAC_CTRL_0), 0U);
            snap_ft_write32(api, mem, snap_ft_local_addr(base, b, FT_DEV_RAMDAC_CTRL_1), 0U);
        }
    }
    assert(api->vme_framethrower_deserialize(board, vft_buf, vft_need) == IVORY_OK);
    {
        FrameThrowerBoardRegs regs_v3;
        assert(api->vme_framethrower_get_board_regs(board, 0U, &regs_v3));
        assert(regs_v3.intr_level == 1U);
        assert(regs_v3.ca == regs_saved.ca);
        assert(regs_v3.next_ca == regs_saved.next_ca);
        assert((regs_v3.next_ca & UINT32_C(0x80000000)) != 0U);
        assert(regs_v3.r[1] == regs_saved.r[1]);
        for (uint32_t b = 0U; b < 4U; b++) {
            assert(snap_ft_read32(api, mem, snap_ft_local_addr(base, b, FT_DEV_RAMDAC_CTRL_0)) == exp_lo[b]);
            assert(snap_ft_read32(api, mem, snap_ft_local_addr(base, b, FT_DEV_RAMDAC_CTRL_1)) == exp_hi[b]);
        }
        assert(api->vme_framethrower_step_cycles(board, 6U) == 6U);
        assert(api->vme_framethrower_get_board_regs(board, 0U, &regs_v3));
        assert(regs_v3.intr_level == 1U);
        assert((regs_v3.next_ca & UINT32_C(0x80000000)) != 0U);
        assert(regs_v3.r[1] > regs_saved.r[1]);
    }

    /* 5. Clobber again and verify full .snap file load preserves both bit-identically */
    {
        uint32_t mc0 = snap_ft_read32(api, mem, snap_ft_local_addr(base, 0U, FT_DEV_MAIN_CONTROL));
        snap_ft_write32(api, mem, snap_ft_local_addr(base, 0U, FT_DEV_MAIN_CONTROL),
                        mc0 & ~(FT_MC_RUN | FT_MC_ASQ_RESET_N | FT_MC_INTERRUPT));
        for (uint32_t b = 0U; b < 4U; b++) {
            snap_ft_write32(api, mem, snap_ft_local_addr(base, b, FT_DEV_RAMDAC_CTRL_0), 0U);
            snap_ft_write32(api, mem, snap_ft_local_addr(base, b, FT_DEV_RAMDAC_CTRL_1), 0U);
        }
    }
    assert(ivory_snap_load_file(snap_path, cpu, mem, board, &store, api) == IVORY_OK);
    {
        FrameThrowerBoardRegs regs_snap;
        assert(api->vme_framethrower_get_board_regs(board, 0U, &regs_snap));
        assert(regs_snap.intr_level == 1U);
        assert(regs_snap.ca == regs_saved.ca);
        assert(regs_snap.next_ca == regs_saved.next_ca);
        assert((regs_snap.next_ca & UINT32_C(0x80000000)) != 0U);
        for (uint32_t b = 0U; b < 4U; b++) {
            assert(snap_ft_read32(api, mem, snap_ft_local_addr(base, b, FT_DEV_RAMDAC_CTRL_0)) == exp_lo[b]);
            assert(snap_ft_read32(api, mem, snap_ft_local_addr(base, b, FT_DEV_RAMDAC_CTRL_1)) == exp_hi[b]);
        }
    }

    free(vft_buf);
    ivory_ckpt_destroy(&store);
    api->ivory_mem_destroy(mem);
    api->merlin_destroy(board);
    emu_aligned_free(cpu);
    emu_aligned_free(mem);
    emu_aligned_free(board);
    emu_unlink_file(snap_path);
    printf("PASS: test_framethrower_next_ca_isr_and_ramdac_lanes\n");
}

/* ========================================================================== *
 * TEST 8B: PRE-UNLOAD ft_ctx_version/size GUARD & LIVE LLE HOT-RELOAD        *
 * ========================================================================== */

static uint32_t g_spoof_ft_ver  = 0U;
static uint32_t g_spoof_ft_size = 0U;

static bool spoof_ft_ctx_meta(const MerlinBoard *board, uint32_t *out_ver, uint32_t *out_size) {
    (void)board;
    if (out_ver) {
        *out_ver = g_spoof_ft_ver;
    }
    if (out_size) {
        *out_size = g_spoof_ft_size;
    }
    return true;
}

static void test_framethrower_abi7_reload_and_ctx_guard(const char *so_path) {
    IvoryCoreLoader loader;
    memset(&loader, 0, sizeof(loader));
    char err[256] = {0};

    assert(ivory_core_loader_open(&loader, so_path, err, sizeof(err)) == IVORY_OK);
    assert(loader.api != NULL && loader.api->abi_version == 7U);

    MerlinBoard *board = (MerlinBoard *)alloc_page_aligned(sizeof(MerlinBoard));
    IvoryMem    *mem   = (IvoryMem *)alloc_page_aligned(sizeof(IvoryMem));
    IvoryCpu    *cpu   = (IvoryCpu *)alloc_page_aligned(sizeof(IvoryCpu));

    loader.api->merlin_init(board, true);
    assert(loader.api->ivory_mem_init(mem, 16384U, board) == IVORY_OK);
    loader.api->ivory_cpu_init(cpu, mem);
    assert(loader.api->merlin_io_write(board, MERLIN_VME_DIRECT_AM_PMA,
                                       ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);

    const uint32_t base = VME_FRAMETHROWER_DEFAULT_BASE;
    FrameThrowerConfig cfg;
    vme_framethrower_config_init(&cfg);
    cfg.boards      = VME_FRAMETHROWER_BOARDS_4;
    cfg.width       = 64U;
    cfg.height      = 32U;
    cfg.mode        = FT_MODE_LLE;
    cfg.fpu_enabled = true;
    assert(loader.api->vme_framethrower_attach_config(board, base, &cfg, NULL) == IVORY_OK);
    /* Attach a sibling VME card (IVPV in slot 1) so vme_bus_rebind_ops() exercises
     * two-pass ops rebinding before slot 0's ft_on_rebind() scans bus-wide IRQs. */
    assert(loader.api->vme_ivpv_attach(board, VME_IVPV_DEFAULT_BASE, NULL) == IVORY_OK);

    uint32_t real_ver = 0U, real_size = 0U;
    assert(loader.api->vme_framethrower_ctx_meta(board, &real_ver, &real_size));
    assert(real_ver == loader.api->ft_ctx_version);
    assert(real_size == loader.api->ft_ctx_size);

    /* Load active LLE microcode loop and step enough cycles to warm the ASQ JIT before reload */
    snap_ft_load_counter_loop(loader.api, mem, base, 4U);
    assert(loader.api->vme_framethrower_has_active_lle(board));
    assert(loader.api->vme_framethrower_step_cycles(board, 256U) == 256U);

    FrameThrowerBoardRegs regs_pre;
    FrameThrowerStatus st_pre;
    assert(loader.api->vme_framethrower_get_board_regs(board, 0U, &regs_pre));
    assert(loader.api->vme_framethrower_get_status(board, &st_pre));
    assert(st_pre.lle_active && regs_pre.r[1] > 0U);

    /* 1. Pre-unload ft_ctx_version mismatch MUST abort before dlclose */
    const IvoryCoreApi *real_api = loader.api;
    IvoryCoreApi spoof_api = *real_api;
    spoof_api.vme_framethrower_ctx_meta = spoof_ft_ctx_meta;
    void *orig_dl = loader.dl_handle;

    g_spoof_ft_ver  = real_ver + 1U;
    g_spoof_ft_size = real_size;
    loader.api = &spoof_api;
    err[0] = '\0';
    assert(ivory_core_loader_reload_checked(&loader, NULL, board, err, sizeof(err)) ==
           IVORY_ERR_BAD_FORMAT);
    assert(strstr(err, "FrameThrower ctx mismatch") != NULL);
    assert(loader.dl_handle == orig_dl && loader.reload_count == 0U);

    /* 2. Pre-unload ft_ctx_size mismatch MUST abort before dlclose */
    g_spoof_ft_ver  = real_ver;
    g_spoof_ft_size = real_size + 64U;
    err[0] = '\0';
    assert(ivory_core_loader_reload_checked(&loader, NULL, board, err, sizeof(err)) ==
           IVORY_ERR_BAD_FORMAT);
    assert(strstr(err, "FrameThrower ctx mismatch") != NULL);
    assert(loader.dl_handle == orig_dl && loader.reload_count == 0U);

    /* 3. Restore real API -> live reload_checked succeeds while LLE is active,
     *    .on_rebind rebuilds derived uop_cache, and LLE keeps executing cleanly */
    loader.api = real_api;
    assert(ivory_core_loader_reload_checked(&loader, NULL, board, err, sizeof(err)) == IVORY_OK);
    assert(loader.reload_count == 1U);
    loader.api->vme_bus_rebind_ops(board->vme);

    assert(loader.api->vme_framethrower_has_active_lle(board));
    assert(loader.api->vme_framethrower_step_cycles(board, 256U) == 256U);

    FrameThrowerBoardRegs regs_post;
    FrameThrowerStatus st_post;
    assert(loader.api->vme_framethrower_get_board_regs(board, 0U, &regs_post));
    assert(loader.api->vme_framethrower_get_status(board, &st_post));
    assert(st_post.lle_active);
    assert(regs_post.r[1] > regs_pre.r[1]);
    assert(st_post.total_asq_cycles > st_pre.total_asq_cycles);

    loader.api->ivory_mem_destroy(mem);
    loader.api->merlin_destroy(board);
    ivory_core_loader_close(&loader);
    emu_aligned_free(cpu);
    emu_aligned_free(mem);
    emu_aligned_free(board);
    printf("PASS: test_framethrower_abi7_reload_and_ctx_guard\n");
}

/* ========================================================================== *
 * TEST 9: 10M GENUINE rom.dump LOCKSTEP (PORTABLE vs ZEN 4 ASM + HOT-RELOAD) *
 * ========================================================================== */

static void set_snap_env_var(const char *name, const char *val) {
#if defined(_WIN32)
    _putenv_s(name, val ? val : "");
#else
    if (val != NULL) {
        setenv(name, val, 1);
    } else {
        unsetenv(name);
    }
#endif
}

static uint64_t hash_vram_fnv1a(const IvoryMem *mem) {
    uint64_t h = UINT64_C(14695981039346656037);
    if (!mem || !mem->vram) {
        return h;
    }
    for (uint32_t i = 0U; i < mem->vram_words; i++) {
        uint64_t w = mem->vram[i].raw & IVORY_WORD_MASK;
        for (unsigned b = 0U; b < 5U; b++) {
            h ^= (w >> (b * 8U)) & 0xFFULL;
            h *= UINT64_C(1099511628211);
        }
    }
    return h;
}

static void test_zen4_asm_10m_lockstep_and_reload(const char *so_path) {
    char rom_lo[512];
    char rom_hi[512];
    if (!test_find_fep330_rom(rom_lo, sizeof(rom_lo), rom_hi, sizeof(rom_hi))) {
        TEST_SKIP_NO_ROM("test_zen4_asm_10m_lockstep_and_reload");
        return;
    }

    IfepImage rom_img;
    assert(ifep_load_rom_files(rom_lo, rom_hi[0] != '\0' ? rom_hi : NULL, &rom_img) == IVORY_OK);

    const char *orig_env = getenv("IVORY_ACCEL");
    char saved_env[64];
    bool had_env = false;
    if (orig_env != NULL) {
        size_t len = strlen(orig_env);
        if (len >= sizeof(saved_env)) {
            len = sizeof(saved_env) - 1U;
        }
        memcpy(saved_env, orig_env, len);
        saved_env[len] = '\0';
        had_env = true;
    }

    const uint64_t half_steps  = UINT64_C(5000000);
    const uint64_t total_steps = half_steps * 2U;

    /* Run A: Baseline portable64 C threaded loop for 10,000,000 instructions */
    set_snap_env_var("IVORY_ACCEL", "portable");
    IvoryCoreLoader loader_a;
    memset(&loader_a, 0, sizeof(loader_a));
    char err[256] = {0};
    assert(ivory_core_loader_open(&loader_a, so_path, err, sizeof(err)) == IVORY_OK);

    MerlinBoard *board_a = (MerlinBoard *)alloc_page_aligned(sizeof(MerlinBoard));
    IvoryMem *mem_a = (IvoryMem *)alloc_page_aligned(sizeof(IvoryMem));
    IvoryCpu *cpu_a = (IvoryCpu *)alloc_page_aligned(sizeof(IvoryCpu));

    loader_a.api->merlin_init(board_a, true);
    /* Snapshot initial NVRAM/RTC so Run B starts with identical wall-clock TOD bytes */
    Mk48t02Nvram initial_nvram = board_a->nvram;

    assert(loader_a.api->ivory_mem_init(mem_a, 0U, board_a) == IVORY_OK);
    assert(mem_a->dcache != NULL && mem_a->dcache->accel_tier == (uint8_t)IVORY_ACCEL_PORTABLE64);
    loader_a.api->ivory_boot_comm_init_xl1200(mem_a);
    assert(ifep_install(&rom_img, mem_a) == IVORY_OK);
    loader_a.api->ivory_cpu_init(cpu_a, mem_a);
    loader_a.api->ivory_cpu_reset(cpu_a, rom_img.entry_vma);

    IvoryStatus st_a = loader_a.api->ivory_cpu_run(cpu_a, total_steps, 0U, false);
    assert(st_a == IVORY_OK || st_a == IVORY_HALTED);
    assert(cpu_a->instr_count == total_steps);

    uint64_t    ref_instr = cpu_a->instr_count;
    uint64_t    ref_cycle = cpu_a->cycle_count;
    IvoryWord   ref_pc    = cpu_a->pc;
    IvoryWord   ref_sp    = cpu_a->sp;
    IvoryWord   ref_fp    = cpu_a->fp;
    IvoryWord   ref_lp    = cpu_a->lp;
    uint32_t    ref_cr    = cpu_a->cr.raw;
    IvoryStatus ref_last  = cpu_a->last_status;
    uint32_t    ref_us    = cpu_a->microsecond_clock;
    uint64_t    ref_vram  = hash_vram_fnv1a(mem_a);

    loader_a.api->ivory_mem_destroy(mem_a);
    ivory_core_loader_close(&loader_a);
    emu_aligned_free(cpu_a);
    emu_aligned_free(mem_a);
    emu_aligned_free(board_a);

    /* Run B: Optimized tier (JIT_X64 / ARM64_ASM) for 5M -> live hot-reload -> 5M (10M total) */
    set_snap_env_var("IVORY_ACCEL", "jit");
    IvoryCoreLoader loader_b;
    memset(&loader_b, 0, sizeof(loader_b));
    assert(ivory_core_loader_open(&loader_b, so_path, err, sizeof(err)) == IVORY_OK);

    MerlinBoard *board_b = (MerlinBoard *)alloc_page_aligned(sizeof(MerlinBoard));
    IvoryMem *mem_b = (IvoryMem *)alloc_page_aligned(sizeof(IvoryMem));
    IvoryCpu *cpu_b = (IvoryCpu *)alloc_page_aligned(sizeof(IvoryCpu));

    loader_b.api->merlin_init(board_b, true);
    board_b->nvram = initial_nvram;

    assert(loader_b.api->ivory_mem_init(mem_b, 0U, board_b) == IVORY_OK);
    assert(mem_b->dcache != NULL);
    uint8_t run_b_tier = mem_b->dcache->accel_tier;
    loader_b.api->ivory_boot_comm_init_xl1200(mem_b);
    assert(ifep_install(&rom_img, mem_b) == IVORY_OK);
    loader_b.api->ivory_cpu_init(cpu_b, mem_b);
    loader_b.api->ivory_cpu_reset(cpu_b, rom_img.entry_vma);

    /* First 5,000,000 instructions */
    IvoryStatus st_b1 = loader_b.api->ivory_cpu_run(cpu_b, half_steps, 0U, false);
    assert(st_b1 == IVORY_OK);
    assert(cpu_b->instr_count == half_steps);

    /* Mid-run live libivory_core hot-reload swap (must auto-flush dcache via core_cookie) */
    assert(ivory_core_loader_reload(&loader_b, NULL, err, sizeof(err)) == IVORY_OK);
    assert(loader_b.reload_count == 1U);

    /* Second 5,000,000 instructions on freshly reloaded core */
    IvoryStatus st_b2 = loader_b.api->ivory_cpu_run(cpu_b, half_steps, 0U, false);
    assert(st_b2 == st_a);

    /* Assert bit-exact parity across all architectural registers, clock & VRAM */
    assert(cpu_b->instr_count       == ref_instr);
    assert(cpu_b->cycle_count       == ref_cycle);
    assert(cpu_b->pc.raw            == ref_pc.raw);
    assert(cpu_b->sp.raw            == ref_sp.raw);
    assert(cpu_b->fp.raw            == ref_fp.raw);
    assert(cpu_b->lp.raw            == ref_lp.raw);
    assert(cpu_b->cr.raw            == ref_cr);
    assert(cpu_b->last_status       == ref_last);
    assert(cpu_b->microsecond_clock == ref_us);
    assert(hash_vram_fnv1a(mem_b)   == ref_vram);

    loader_b.api->ivory_mem_destroy(mem_b);
    ivory_core_loader_close(&loader_b);
    emu_aligned_free(cpu_b);
    emu_aligned_free(mem_b);
    emu_aligned_free(board_b);
    ifep_free(&rom_img);
    set_snap_env_var("IVORY_ACCEL", had_env ? saved_env : NULL);

    printf("PASS: test_opt_10m_lockstep_and_reload (tier=%u, 10M steps + mid-run reload exact)\n",
           (unsigned)run_b_tier);
}

/* ========================================================================== *
 * MAIN                                                                       *
 * ========================================================================== */

int main(void) {
    const char *so_path = resolve_core_so_path();

    /* Run tests 1..7 via dynamically loaded libivory_core (.so / .dll) */
    IvoryCoreLoader loader;
    memset(&loader, 0, sizeof(loader));
    char err[256] = {0};
    if (ivory_core_loader_open(&loader, so_path, err, sizeof(err)) != IVORY_OK) {
        fprintf(stderr, "FATAL: failed to load %s (%s): %s\n",
                IVORY_CORE_FILENAME, so_path ? so_path : "<auto>", err);
        return 1;
    }

    test_cow_dirty_page_sharing(loader.api);
    test_circular_eviction_and_pinning(loader.api);
    test_ttl_age_purge(loader.api);
    test_rewind_scsi_overlay_and_host_handles(loader.api);
    test_deterministic_input_log_and_replay(loader.api);
    test_pma_and_vma_watchpoints(loader.api);
    test_snap_file_save_load_and_corruption(loader.api);
    test_multibank_cow_and_snap_v2_and_v1_compat(loader.api);
    test_framethrower_cow_rewind_and_snap_head_reset(loader.api);
    test_framethrower_next_ca_isr_and_ramdac_lanes(loader.api);

    ivory_core_loader_close(&loader);

    /* Test 8 & 8B manage their own open/reload/failure/close lifecycle */
    test_dlopen_hot_reload(so_path);
    test_framethrower_abi7_reload_and_ctx_guard(so_path);

    /* Test 9: 10M genuine fep330/rom.dump lockstep (portable vs avx2 ASM + mid-run reload) */
    test_zen4_asm_10m_lockstep_and_reload(so_path);

    printf("ALL SNAPSHOT & HOT-RELOAD TESTS PASSED\n");
    return 0;
}
