/*
 * SPDX-License-Identifier: MIT
 *
 * snapshot.c — Dirty-Page COW Checkpoints, Deterministic Input Log,
 *              and Versioned Sparse .snap Save/Load
 *
 * From-scratch C11 implementation for the XL1200/Ivory host shell.
 * Strictly decoupled from libivory_core.so: ALL core subsystem calls are
 * routed exclusively through `const IvoryCoreApi *api`.
 */

#include "emu_os.h"
#include "emu_io.h"
#include "ivory_snapshot.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IVORY_SNAP_FILE_HEADER_SIZE 24U
#define IVORY_SNAP_MAX_OVERLAY_BLK  UINT32_C(65536)
#define IVORY_SNAP_EBNK_MAGIC       UINT32_C(0x4B4E4245) /* "EBNK" little-endian */
#define SNAP_CHUNK_VME_MAGIC        UINT32_C(0x30454D56) /* "VME0" little-endian */
#define SNAP_CHUNK_ESDI_MAGIC       UINT32_C(0x49445345) /* "ESDI" little-endian */
#define SNAP_CHUNK_XIO_MAGIC        UINT32_C(0x304F4958) /* "XIO0" little-endian */
#define SNAP_CHUNK_SEXT_MAGIC       UINT32_C(0x54584553) /* "SEXT" little-endian */
#define IVORY_SNAP_EXP_BANKS        (IVORY_MERLIN_NUM_MEM_BANKS - 1U)

typedef struct IvorySnapExpSlot {
    uint32_t       key;  /* 0 = empty; else (bank_idx << 24) | page_idx (bank_idx in 1..3) */
    IvorySnapPage *page; /* non-NULL refcounted page */
} IvorySnapExpSlot;

struct IvorySnapExpMap {
    IvorySnapExpSlot *slots;
    size_t            cap;
    size_t            count;
};

/* ========================================================================== *
 * 1. INTERNAL HELPERS (MONOTONIC CLOCK, BITMAPS, REFCOUNTED COW PAGES)       *
 * ========================================================================== */

static uint64_t monotonic_seconds(void) {
    return emu_mono_ns() / UINT64_C(1000000000);
}

static inline uint32_t page_count_for_words(uint32_t words) {
    if (words == 0U) {
        return 0U;
    }
    return (words + IVORY_SNAP_PAGE_WORDS - 1U) / IVORY_SNAP_PAGE_WORDS;
}

static void mark_all_dirty_inline(uint64_t *bm, uint32_t bm_words, uint32_t page_count) {
    if (bm == NULL || bm_words == 0U) {
        return;
    }
    for (uint32_t p = 0U; p < page_count; p++) {
        uint32_t w = p >> 6;
        if (w < bm_words) {
            bm[w] |= (UINT64_C(1) << (p & 63U));
        }
    }
}

static bool page_is_all_zero(const IvoryWord *words, uint32_t count) {
    for (uint32_t i = 0U; i < count; i++) {
        if (words[i].raw != 0U) {
            return false;
        }
    }
    return true;
}

static IvorySnapPage *snap_page_alloc(const IvoryWord *src, uint32_t word_count) {
    IvorySnapPage *page = (IvorySnapPage *)malloc(sizeof(IvorySnapPage));
    if (page == NULL) {
        return NULL;
    }
    page->refcount = 1U;
    if (word_count < IVORY_SNAP_PAGE_WORDS) {
        memset(page->words, 0, sizeof(page->words));
    }
    if (word_count > 0U && src != NULL) {
        memcpy(page->words, src, (size_t)word_count * sizeof(IvoryWord));
    }
    return page;
}

static inline void snap_page_retain(IvorySnapPage *page) {
    if (page != NULL) {
        page->refcount++;
    }
}

static inline void snap_page_release(IvorySnapPage *page) {
    if (page != NULL) {
        if (page->refcount > 0U) {
            page->refcount--;
        }
        if (page->refcount == 0U) {
            free(page);
        }
    }
}

static void snap_page_array_release(IvorySnapPage **pages, uint32_t count) {
    if (pages == NULL) {
        return;
    }
    for (uint32_t i = 0U; i < count; i++) {
        snap_page_release(pages[i]);
    }
    free(pages);
}

static inline uint32_t exp_map_make_key(uint32_t bank_idx, uint32_t page_idx) {
    return (bank_idx << 24) | (page_idx & UINT32_C(0x00FFFFFF));
}

static inline uint32_t exp_map_key_bank(uint32_t key) {
    return key >> 24;
}

static inline uint32_t exp_map_key_page(uint32_t key) {
    return key & UINT32_C(0x00FFFFFF);
}

static inline size_t exp_map_hash(uint32_t key) {
    uint32_t h = key;
    h ^= h >> 16;
    h *= UINT32_C(0x7FEB352D);
    h ^= h >> 15;
    h *= UINT32_C(0x846CA68B);
    h ^= h >> 16;
    return (size_t)h;
}

static IvorySnapExpMap *exp_map_create(void) {
    return (IvorySnapExpMap *)calloc(1U, sizeof(IvorySnapExpMap));
}

static void exp_map_destroy(IvorySnapExpMap *m) {
    if (m == NULL) {
        return;
    }
    if (m->slots != NULL) {
        for (size_t i = 0U; i < m->cap; i++) {
            if (m->slots[i].key != 0U) {
                snap_page_release(m->slots[i].page);
            }
        }
        free(m->slots);
    }
    free(m);
}

static IvorySnapPage *exp_map_get(const IvorySnapExpMap *m, uint32_t key) {
    if (m == NULL || m->cap == 0U || key == 0U) {
        return NULL;
    }
    size_t mask = m->cap - 1U;
    size_t idx = exp_map_hash(key) & mask;
    while (m->slots[idx].key != 0U) {
        if (m->slots[idx].key == key) {
            return m->slots[idx].page;
        }
        idx = (idx + 1U) & mask;
    }
    return NULL;
}

static bool exp_map_grow(IvorySnapExpMap *m, size_t new_cap) {
    IvorySnapExpSlot *new_slots =
        (IvorySnapExpSlot *)calloc(new_cap, sizeof(IvorySnapExpSlot));
    if (new_slots == NULL) {
        return false;
    }
    size_t mask = new_cap - 1U;
    for (size_t i = 0U; i < m->cap; i++) {
        uint32_t key = m->slots[i].key;
        if (key == 0U) {
            continue;
        }
        size_t idx = exp_map_hash(key) & mask;
        while (new_slots[idx].key != 0U) {
            idx = (idx + 1U) & mask;
        }
        new_slots[idx] = m->slots[i];
    }
    free(m->slots);
    m->slots = new_slots;
    m->cap = new_cap;
    return true;
}

static void exp_map_delete(IvorySnapExpMap *m, uint32_t key) {
    if (m == NULL || m->cap == 0U || key == 0U) {
        return;
    }
    size_t mask = m->cap - 1U;
    size_t pos = exp_map_hash(key) & mask;
    while (m->slots[pos].key != 0U) {
        if (m->slots[pos].key == key) {
            snap_page_release(m->slots[pos].page);
            m->slots[pos].key = 0U;
            m->slots[pos].page = NULL;
            m->count--;

            /* Backward-shift deletion preserves probe chains without tombstones */
            size_t hole = pos;
            size_t cur = (hole + 1U) & mask;
            while (m->slots[cur].key != 0U) {
                size_t ideal = exp_map_hash(m->slots[cur].key) & mask;
                size_t dist_cur = (cur - ideal) & mask;
                size_t dist_hole = (hole - ideal) & mask;
                if (dist_hole < dist_cur) {
                    m->slots[hole] = m->slots[cur];
                    m->slots[cur].key = 0U;
                    m->slots[cur].page = NULL;
                    hole = cur;
                }
                cur = (cur + 1U) & mask;
            }
            return;
        }
        pos = (pos + 1U) & mask;
    }
}

static bool exp_map_put(IvorySnapExpMap *m, uint32_t key, IvorySnapPage *page) {
    if (m == NULL || key == 0U) {
        return false;
    }
    if (page == NULL) {
        exp_map_delete(m, key);
        return true;
    }
    if (m->cap == 0U) {
        if (!exp_map_grow(m, 64U)) {
            return false;
        }
    } else if ((m->count + 1U) * 10U >= m->cap * 7U) {
        if (!exp_map_grow(m, m->cap * 2U)) {
            return false;
        }
    }
    size_t mask = m->cap - 1U;
    size_t idx = exp_map_hash(key) & mask;
    while (m->slots[idx].key != 0U) {
        if (m->slots[idx].key == key) {
            if (m->slots[idx].page != page) {
                snap_page_retain(page);
                snap_page_release(m->slots[idx].page);
                m->slots[idx].page = page;
            }
            return true;
        }
        idx = (idx + 1U) & mask;
    }
    snap_page_retain(page);
    m->slots[idx].key = key;
    m->slots[idx].page = page;
    m->count++;
    return true;
}

static IvorySnapExpMap *exp_map_clone(const IvorySnapExpMap *src) {
    if (src == NULL || src->count == 0U) {
        return NULL;
    }
    IvorySnapExpMap *dst = exp_map_create();
    if (dst == NULL) {
        return NULL;
    }
    dst->slots = (IvorySnapExpSlot *)malloc(src->cap * sizeof(IvorySnapExpSlot));
    if (dst->slots == NULL) {
        free(dst);
        return NULL;
    }
    memcpy(dst->slots, src->slots, src->cap * sizeof(IvorySnapExpSlot));
    dst->cap = src->cap;
    dst->count = src->count;
    for (size_t i = 0U; i < dst->cap; i++) {
        if (dst->slots[i].key != 0U) {
            snap_page_retain(dst->slots[i].page);
        }
    }
    return dst;
}

static void snap_free_local_overlay(ScsiOverlayBlock *blocks, uint32_t count) {
    if (blocks == NULL) {
        return;
    }
    for (uint32_t i = 0U; i < count; i++) {
        free(blocks[i].data);
    }
    free(blocks);
}

static IvoryStatus snap_clone_overlay_blocks(const ScsiOverlayBlock *src, uint32_t count,
                                             ScsiOverlayBlock **out_blocks) {
    *out_blocks = NULL;
    if (count == 0U) {
        return IVORY_OK;
    }
    if (src == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }

    ScsiOverlayBlock *dst = (ScsiOverlayBlock *)calloc((size_t)count, sizeof(ScsiOverlayBlock));
    if (dst == NULL) {
        return IVORY_ERR_OOM;
    }

    for (uint32_t i = 0U; i < count; i++) {
        dst[i].lba = src[i].lba;
        dst[i].block_size = src[i].block_size;
        if (src[i].block_size > 0U) {
            dst[i].data = (uint8_t *)malloc((size_t)src[i].block_size);
            if (dst[i].data == NULL) {
                snap_free_local_overlay(dst, i);
                return IVORY_ERR_OOM;
            }
            if (src[i].data != NULL) {
                memcpy(dst[i].data, src[i].data, (size_t)src[i].block_size);
            } else {
                memset(dst[i].data, 0, (size_t)src[i].block_size);
            }
        }
    }

    *out_blocks = dst;
    return IVORY_OK;
}

static bool byte_page_is_all_zero(const uint8_t data[IVORY_SNAP_BYTE_PAGE_SIZE]) {
    uint8_t acc = 0U;
    for (size_t i = 0U; i < IVORY_SNAP_BYTE_PAGE_SIZE; i++) {
        acc |= data[i];
    }
    return acc == 0U;
}

static IvorySnapBytePage *byte_page_alloc(const uint8_t src[IVORY_SNAP_BYTE_PAGE_SIZE]) {
    IvorySnapBytePage *page = (IvorySnapBytePage *)malloc(sizeof(IvorySnapBytePage));
    if (page == NULL) {
        return NULL;
    }
    page->refcount = 1U;
    memcpy(page->data, src, IVORY_SNAP_BYTE_PAGE_SIZE);
    return page;
}

static inline void byte_page_retain(IvorySnapBytePage *page) {
    if (page != NULL) {
        page->refcount++;
    }
}

static inline void byte_page_release(IvorySnapBytePage *page) {
    if (page != NULL) {
        if (page->refcount > 0U) {
            page->refcount--;
        }
        if (page->refcount == 0U) {
            free(page);
        }
    }
}

static void byte_page_array_release(IvorySnapBytePage **pages, uint32_t count) {
    if (pages == NULL) {
        return;
    }
    for (uint32_t i = 0U; i < count; i++) {
        byte_page_release(pages[i]);
    }
    free(pages);
}

static IvoryStatus ensure_ft_head_capacity(IvoryCheckpointStore *store,
                                           uint32_t needed_pages,
                                           bool *out_resized) {
    *out_resized = false;
    if (store->ft_page_count == needed_pages &&
        (needed_pages == 0U || store->head_ft_pages != NULL)) {
        return IVORY_OK;
    }

    IvorySnapBytePage **new_head = NULL;
    if (needed_pages > 0U) {
        new_head = (IvorySnapBytePage **)calloc((size_t)needed_pages, sizeof(IvorySnapBytePage *));
        if (new_head == NULL) {
            return IVORY_ERR_OOM;
        }
    }

    byte_page_array_release(store->head_ft_pages, store->ft_page_count);
    store->head_ft_pages = new_head;
    store->ft_page_count = needed_pages;
    *out_resized = true;
    return IVORY_OK;
}

static void checkpoint_free(IvoryCheckpoint *cp) {
    if (cp == NULL) {
        return;
    }
    free(cp->io_sram);
    free(cp->scsi_io_buf);
    snap_page_array_release(cp->ram_pages, cp->ram_page_count);
    snap_page_array_release(cp->vram_pages, cp->vram_page_count);
    exp_map_destroy(cp->exp_pages);
    free(cp->ft_ctrl_blob);
    byte_page_array_release(cp->ft_pages, cp->ft_page_count);
    for (uint32_t i = 0U; i < WD33C93_MAX_TARGETS; i++) {
        snap_free_local_overlay(cp->overlays[i].blocks, cp->overlays[i].count);
    }
    free(cp);
}

/* ========================================================================== *
 * 2. HOST-HANDLE SANITIZATION & RESTORATION                                  *
 * ========================================================================== */

static void sanitize_map_cache_copy(const IvoryMapCacheEntry *src, IvoryMapCacheEntry *dst) {
    memcpy(dst, src, (size_t)IVORY_EMU_MAP_CACHE_SIZE * sizeof(IvoryMapCacheEntry));
    for (uint32_t i = 0U; i < IVORY_EMU_MAP_CACHE_SIZE; i++) {
        dst[i].host_page = NULL;
    }
}

static void sanitize_cpu_copy(const IvoryCpu *src, IvoryCpu *dst) {
    *dst = *src;
    dst->mem = NULL;
}

static void restore_cpu_preserving_handles(IvoryCpu *dst, const IvoryCpu *src) {
    IvoryMem *saved_mem = dst->mem;
    *dst = *src;
    dst->mem = saved_mem;
}

static void sanitize_board_copy(const MerlinBoard *src, MerlinBoard *dst) {
    *dst = *src;
    dst->io_sram = NULL;
    dst->vme = NULL;
    dst->esdi = NULL;
    dst->extra_io[0] = NULL;
    dst->extra_io[1] = NULL;
    dst->serial_ext = NULL;
    memset(&dst->audio_cb, 0, sizeof(dst->audio_cb));
    memset(&dst->serial_ext_cb, 0, sizeof(dst->serial_ext_cb));

    dst->console.sdl_handle = NULL;
    memset(&dst->console.serial_cb, 0, sizeof(dst->console.serial_cb));
    memset(&dst->console.input_sink, 0, sizeof(dst->console.input_sink));
    dst->console.headless = false;
    dst->console.quit_requested = false;
    dst->console.status_bar_enabled = false;
    dst->console.pause_toggle_requested = false;
    dst->console.shutdown_armed = false;
    dst->console.shutdown_arm_ms = 0U;
    dst->console.mouse_captured = false;

    dst->eth.backend = ETH_BACKEND_NONE;
    dst->eth.fd = -1;
    dst->eth.if_index = 0;
    memset(dst->eth.ifname, 0, sizeof(dst->eth.ifname));
    memset(&dst->eth.host_cb, 0, sizeof(dst->eth.host_cb));

    for (uint32_t i = 0U; i < WD33C93_MAX_TARGETS; i++) {
        ScsiDiskTarget *t = &dst->scsi.targets[i];
        t->fp = NULL;
        t->overlay_fp = NULL;
        t->overlay_table = NULL;
        t->overlay_cap = 0U;
        t->overlay_count = 0U;
        t->attached = false;
        t->kind = SCSI_DEV_NONE;
        t->size_bytes = 0U;
        t->block_size = 0U;
        t->read_only = false;
        t->is_cdrom = false;
        t->backing_stride = 0U;
        t->backing_data_offset = 0U;
        t->backing_start_lba = 0U;
        t->overlay_enabled = false;
    }
}

typedef struct SavedTargetHostState {
    FILE             *fp;
    FILE             *overlay_fp;
    ScsiOverlayEntry *overlay_table;
    uint32_t          overlay_cap;
    uint32_t          overlay_count;
    uint64_t          size_bytes;
    uint32_t          block_size;
    ScsiDeviceKind    kind;
    bool              attached;
    bool              read_only;
    bool              is_cdrom;
    uint16_t          backing_stride;
    uint16_t          backing_data_offset;
    uint32_t          backing_start_lba;
    bool              overlay_enabled;
} SavedTargetHostState;

static void restore_board_preserving_handles(MerlinBoard *dst, const MerlinBoard *src) {
    IvoryWord *saved_io_sram = dst->io_sram;
    struct VmeBus *saved_vme = dst->vme;
    MerlinEsdi *saved_esdi = dst->esdi;
    MerlinIoBoard *saved_extra_io[2] = { dst->extra_io[0], dst->extra_io[1] };
    void *saved_serial_ext = dst->serial_ext;
    Xl1200AudioCallback saved_audio_cb = dst->audio_cb;
    Xl1200SerialExtCallbacks saved_serial_ext_cb = dst->serial_ext_cb;
    uint8_t saved_cb_flags = dst->console.audio_flags &
                             (XL1200_CONSOLE_AUDIO_FLAG_BOARD_CB | XL1200_CONSOLE_FLAG_SERIAL_EXT_CB);

    void                 *saved_sdl_handle = dst->console.sdl_handle;
    Xl1200SerialCallbacks saved_serial_cb = dst->console.serial_cb;
    Xl1200InputSink       saved_input_sink = dst->console.input_sink;
    bool                  saved_headless = dst->console.headless;
    bool                  saved_quit_requested = dst->console.quit_requested;
    bool                  saved_status_bar = dst->console.status_bar_enabled;
    bool                  saved_overscan_trim = dst->console.overscan_trim;
    bool                  saved_mouse_captured = dst->console.mouse_captured;
    bool                  saved_shutdown_armed = dst->console.shutdown_armed;
    uint64_t              saved_shutdown_arm_ms = dst->console.shutdown_arm_ms;
    uint32_t              saved_view_x = dst->console.view_x;
    uint32_t              saved_view_y = dst->console.view_y;
    uint32_t              saved_view_w = dst->console.view_w;
    uint32_t              saved_view_h = dst->console.view_h;

    EthBackendKind   saved_eth_backend = dst->eth.backend;
    int              saved_eth_fd = dst->eth.fd;
    int              saved_eth_if_index = dst->eth.if_index;
    char             saved_eth_ifname[sizeof(dst->eth.ifname)];
    EthHostCallbacks saved_eth_host_cb = dst->eth.host_cb;
    memcpy(saved_eth_ifname, dst->eth.ifname, sizeof(saved_eth_ifname));

    SavedTargetHostState saved_targets[WD33C93_MAX_TARGETS];
    for (uint32_t i = 0U; i < WD33C93_MAX_TARGETS; i++) {
        const ScsiDiskTarget *t = &dst->scsi.targets[i];
        saved_targets[i].fp = t->fp;
        saved_targets[i].overlay_fp = t->overlay_fp;
        saved_targets[i].overlay_table = t->overlay_table;
        saved_targets[i].overlay_cap = t->overlay_cap;
        saved_targets[i].overlay_count = t->overlay_count;
        saved_targets[i].size_bytes = t->size_bytes;
        saved_targets[i].block_size = t->block_size;
        saved_targets[i].kind = t->kind;
        saved_targets[i].attached = t->attached;
        saved_targets[i].read_only = t->read_only;
        saved_targets[i].is_cdrom = t->is_cdrom;
        saved_targets[i].backing_stride = t->backing_stride;
        saved_targets[i].backing_data_offset = t->backing_data_offset;
        saved_targets[i].backing_start_lba = t->backing_start_lba;
        saved_targets[i].overlay_enabled = t->overlay_enabled;
    }

    *dst = *src;

    dst->io_sram = saved_io_sram;
    dst->vme = saved_vme;
    dst->esdi = saved_esdi;
    dst->extra_io[0] = saved_extra_io[0];
    dst->extra_io[1] = saved_extra_io[1];
    dst->serial_ext = saved_serial_ext;
    dst->audio_cb = saved_audio_cb;
    dst->serial_ext_cb = saved_serial_ext_cb;
    dst->console.audio_flags =
        (uint8_t)((dst->console.audio_flags &
                   (uint8_t)~(XL1200_CONSOLE_AUDIO_FLAG_BOARD_CB | XL1200_CONSOLE_FLAG_SERIAL_EXT_CB)) |
                  saved_cb_flags);

    dst->console.sdl_handle = saved_sdl_handle;
    dst->console.serial_cb = saved_serial_cb;
    dst->console.input_sink = saved_input_sink;
    dst->console.headless = saved_headless;
    dst->console.quit_requested = saved_quit_requested;
    dst->console.status_bar_enabled = saved_status_bar;
    dst->console.overscan_trim = saved_overscan_trim;
    dst->console.mouse_captured = saved_mouse_captured;
    dst->console.shutdown_armed = saved_shutdown_armed;
    dst->console.shutdown_arm_ms = saved_shutdown_arm_ms;
    dst->console.pause_toggle_requested = false;
    dst->console.view_x = saved_view_x;
    dst->console.view_y = saved_view_y;
    dst->console.view_w = saved_view_w;
    dst->console.view_h = saved_view_h;
    dst->console.vram_dirty = true;

    dst->eth.backend = saved_eth_backend;
    dst->eth.fd = saved_eth_fd;
    dst->eth.if_index = saved_eth_if_index;
    memcpy(dst->eth.ifname, saved_eth_ifname, sizeof(dst->eth.ifname));
    dst->eth.host_cb = saved_eth_host_cb;

    for (uint32_t i = 0U; i < WD33C93_MAX_TARGETS; i++) {
        ScsiDiskTarget *t = &dst->scsi.targets[i];
        t->fp = saved_targets[i].fp;
        t->overlay_fp = saved_targets[i].overlay_fp;
        t->overlay_table = saved_targets[i].overlay_table;
        t->overlay_cap = saved_targets[i].overlay_cap;
        t->overlay_count = saved_targets[i].overlay_count;
        t->size_bytes = saved_targets[i].size_bytes;
        t->block_size = saved_targets[i].block_size;
        t->kind = saved_targets[i].kind;
        t->attached = saved_targets[i].attached;
        t->read_only = saved_targets[i].read_only;
        t->is_cdrom = saved_targets[i].is_cdrom;
        t->backing_stride = saved_targets[i].backing_stride;
        t->backing_data_offset = saved_targets[i].backing_data_offset;
        t->backing_start_lba = saved_targets[i].backing_start_lba;
        t->overlay_enabled = saved_targets[i].overlay_enabled;

        if (t->attached && t->kind == SCSI_DEV_TAPE && t->fp != NULL) {
            (void)emu_fseek64(t->fp, t->tape_pos, SEEK_SET);
        }
    }
}

/* ========================================================================== *
 * 3. COW PAGE CAPTURE & DIFFERENTIAL RESTORE                                 *
 * ========================================================================== */

static IvoryStatus ensure_head_capacity(IvorySnapPage ***head_pages, uint32_t *head_count,
                                        uint32_t needed_pages, bool *out_resized) {
    *out_resized = false;
    if (*head_count == needed_pages && (needed_pages == 0U || *head_pages != NULL)) {
        return IVORY_OK;
    }

    IvorySnapPage **new_head = NULL;
    if (needed_pages > 0U) {
        new_head = (IvorySnapPage **)calloc((size_t)needed_pages, sizeof(IvorySnapPage *));
        if (new_head == NULL) {
            return IVORY_ERR_OOM;
        }
    }

    snap_page_array_release(*head_pages, *head_count);
    *head_pages = new_head;
    *head_count = needed_pages;
    *out_resized = true;
    return IVORY_OK;
}

static inline uint32_t snap_ctz64(uint64_t v) {
#if defined(__GNUC__) || defined(__clang__)
    return (uint32_t)__builtin_ctzll(v);
#else
    uint32_t n = 0U;
    while ((v & UINT64_C(1)) == 0U) {
        v >>= 1;
        n++;
    }
    return n;
#endif
}

static IvoryStatus capture_dirty_page(const IvoryWord *mem_buf, uint32_t total_words,
                                      IvorySnapPage **head_pages, IvorySnapPage **cp_pages,
                                      uint32_t p) {
    size_t base = (size_t)p * IVORY_SNAP_PAGE_WORDS;
    uint32_t n = (base + IVORY_SNAP_PAGE_WORDS <= (size_t)total_words)
                     ? IVORY_SNAP_PAGE_WORDS
                     : (uint32_t)((size_t)total_words - base);
    const IvoryWord *src = (mem_buf != NULL) ? &mem_buf[base] : NULL;

    if (src == NULL || page_is_all_zero(src, n)) {
        snap_page_release(head_pages[p]);
        head_pages[p] = NULL;
        cp_pages[p] = NULL;
        return IVORY_OK;
    }

    if (head_pages[p] != NULL &&
        memcmp(head_pages[p]->words, src, (size_t)n * sizeof(IvoryWord)) == 0) {
        cp_pages[p] = head_pages[p];
        return IVORY_OK;
    }

    IvorySnapPage *np = snap_page_alloc(src, n);
    if (np == NULL) {
        return IVORY_ERR_OOM;
    }
    snap_page_release(head_pages[p]);
    head_pages[p] = np;
    cp_pages[p] = np;
    return IVORY_OK;
}

static IvoryStatus capture_region_pages(const IvoryWord *mem_buf, uint32_t total_words,
                                        const uint64_t *dirty_bm, uint32_t dirty_bm_words,
                                        IvorySnapPage **head_pages, uint32_t page_count,
                                        bool force_sync,
                                        IvorySnapPage ***out_pages) {
    *out_pages = NULL;
    if (page_count == 0U) {
        return IVORY_OK;
    }

    IvorySnapPage **cp_pages = (IvorySnapPage **)malloc((size_t)page_count * sizeof(IvorySnapPage *));
    if (cp_pages == NULL) {
        return IVORY_ERR_OOM;
    }
    memcpy(cp_pages, head_pages, (size_t)page_count * sizeof(IvorySnapPage *));

    if (force_sync || dirty_bm == NULL) {
        for (uint32_t p = 0U; p < page_count; p++) {
            IvoryStatus st = capture_dirty_page(mem_buf, total_words, head_pages, cp_pages, p);
            if (st != IVORY_OK) {
                free(cp_pages);
                return st;
            }
        }
    } else {
        uint32_t bm_needed_words = (page_count + 63U) >> 6;
        uint32_t scan_words = (dirty_bm_words < bm_needed_words) ? dirty_bm_words : bm_needed_words;
        for (uint32_t w = 0U; w < scan_words; w++) {
            uint64_t word = dirty_bm[w];
            if (word == 0U) {
                continue;
            }
            while (word != 0U) {
                uint32_t bit = snap_ctz64(word);
                word &= (word - UINT64_C(1));
                uint32_t p = (w << 6) + bit;
                if (p >= page_count) {
                    break;
                }
                IvoryStatus st = capture_dirty_page(mem_buf, total_words, head_pages, cp_pages, p);
                if (st != IVORY_OK) {
                    free(cp_pages);
                    return st;
                }
            }
        }
        uint32_t covered_pages = scan_words << 6;
        for (uint32_t p = covered_pages; p < page_count; p++) {
            IvoryStatus st = capture_dirty_page(mem_buf, total_words, head_pages, cp_pages, p);
            if (st != IVORY_OK) {
                free(cp_pages);
                return st;
            }
        }
    }

    /* Retain every non-NULL COW page slot once all updates succeeded */
    for (uint32_t p = 0U; p < page_count; p++) {
        snap_page_retain(cp_pages[p]);
    }

    *out_pages = cp_pages;
    return IVORY_OK;
}

static inline void restore_single_page(IvoryWord *mem_buf, uint32_t total_words,
                                       IvorySnapPage **head_pages, uint32_t head_count,
                                       IvorySnapPage *const *cp_pages, uint32_t cp_count,
                                       uint32_t p) {
    size_t base = (size_t)p * IVORY_SNAP_PAGE_WORDS;
    uint32_t n = (base + IVORY_SNAP_PAGE_WORDS <= (size_t)total_words)
                     ? IVORY_SNAP_PAGE_WORDS
                     : (uint32_t)((size_t)total_words - base);
    IvorySnapPage *want = (cp_pages != NULL && p < cp_count) ? cp_pages[p] : NULL;
    IvorySnapPage *cur_head = (head_pages != NULL && p < head_count) ? head_pages[p] : NULL;

    if (want == NULL) {
        memset(&mem_buf[base], 0, (size_t)n * sizeof(IvoryWord));
    } else {
        memcpy(&mem_buf[base], want->words, (size_t)n * sizeof(IvoryWord));
    }
    if (head_pages != NULL && p < head_count && want != cur_head) {
        snap_page_retain(want);
        snap_page_release(cur_head);
        head_pages[p] = want;
    }
}

static void restore_region_pages(IvoryWord *mem_buf, uint32_t total_words,
                                 const uint64_t *dirty_bm, uint32_t dirty_bm_words,
                                 IvorySnapPage **head_pages, uint32_t head_count,
                                 IvorySnapPage *const *cp_pages, uint32_t cp_count) {
    if (mem_buf == NULL || total_words == 0U) {
        return;
    }

    uint32_t page_count = page_count_for_words(total_words);
    if (dirty_bm == NULL) {
        for (uint32_t p = 0U; p < page_count; p++) {
            restore_single_page(mem_buf, total_words, head_pages, head_count,
                                cp_pages, cp_count, p);
        }
        return;
    }

    /* Fast dirty-bitmap pass: skip 64-page zero words via ctzll */
    uint32_t bm_needed_words = (page_count + 63U) >> 6;
    uint32_t scan_words = (dirty_bm_words < bm_needed_words) ? dirty_bm_words : bm_needed_words;
    for (uint32_t w = 0U; w < scan_words; w++) {
        uint64_t word = dirty_bm[w];
        if (word == 0U) {
            continue;
        }
        while (word != 0U) {
            uint32_t bit = snap_ctz64(word);
            word &= (word - UINT64_C(1));
            uint32_t p = (w << 6) + bit;
            if (p >= page_count) {
                break;
            }
            restore_single_page(mem_buf, total_words, head_pages, head_count,
                                cp_pages, cp_count, p);
        }
    }

    uint32_t covered_pages = scan_words << 6;
    for (uint32_t p = covered_pages; p < page_count; p++) {
        restore_single_page(mem_buf, total_words, head_pages, head_count,
                            cp_pages, cp_count, p);
    }

    /* Differential pass for clean pages whose head_pages pointer differs from checkpoint */
    for (uint32_t p = 0U; p < covered_pages && p < page_count; p++) {
        IvorySnapPage *want = (cp_pages != NULL && p < cp_count) ? cp_pages[p] : NULL;
        IvorySnapPage *cur_head = (head_pages != NULL && p < head_count) ? head_pages[p] : NULL;
        if (want != cur_head) {
            restore_single_page(mem_buf, total_words, head_pages, head_count,
                                cp_pages, cp_count, p);
        }
    }
}

static IvoryStatus capture_exp_dirty_page(IvoryCheckpointStore *store,
                                          const IvoryMemBank *bank,
                                          uint32_t bank_idx, uint32_t p) {
    size_t base = (size_t)p * IVORY_SNAP_PAGE_WORDS;
    uint32_t n = (base + IVORY_SNAP_PAGE_WORDS <= (size_t)bank->word_count)
                     ? IVORY_SNAP_PAGE_WORDS
                     : (uint32_t)((size_t)bank->word_count - base);
    const IvoryWord *src = &bank->words[base];
    uint32_t key = exp_map_make_key(bank_idx, p);

    if (page_is_all_zero(src, n)) {
        if (store->head_exp_pages != NULL) {
            exp_map_delete(store->head_exp_pages, key);
        }
        return IVORY_OK;
    }

    IvorySnapPage *cur = exp_map_get(store->head_exp_pages, key);
    if (cur != NULL && memcmp(cur->words, src, (size_t)n * sizeof(IvoryWord)) == 0) {
        return IVORY_OK;
    }

    IvorySnapPage *np = snap_page_alloc(src, n);
    if (np == NULL) {
        return IVORY_ERR_OOM;
    }
    if (store->head_exp_pages == NULL) {
        store->head_exp_pages = exp_map_create();
        if (store->head_exp_pages == NULL) {
            snap_page_release(np);
            return IVORY_ERR_OOM;
        }
    }
    bool ok = exp_map_put(store->head_exp_pages, key, np);
    snap_page_release(np);
    return ok ? IVORY_OK : IVORY_ERR_OOM;
}

static IvoryStatus capture_exp_banks(IvoryCheckpointStore *store,
                                     const IvoryMem *mem,
                                     IvorySnapExpMap **out_cp_map) {
    *out_cp_map = NULL;
    if (mem->banks == NULL) {
        return IVORY_OK;
    }

    for (uint32_t b = 1U; b < IVORY_MERLIN_NUM_MEM_BANKS; b++) {
        const IvoryMemBank *bank = &mem->banks->bank[b];
        if (bank->word_count == 0U || bank->words == NULL) {
            continue;
        }
        uint32_t page_count = page_count_for_words(bank->word_count);
        if (bank->dirty_bitmap != NULL) {
            uint32_t bm_needed_words = (page_count + 63U) >> 6;
            uint32_t scan_words =
                (bank->dirty_bm_words < bm_needed_words) ? bank->dirty_bm_words : bm_needed_words;
            for (uint32_t w = 0U; w < scan_words; w++) {
                uint64_t word = bank->dirty_bitmap[w];
                if (word == 0U) {
                    continue;
                }
                while (word != 0U) {
                    uint32_t bit = snap_ctz64(word);
                    word &= (word - UINT64_C(1));
                    uint32_t p = (w << 6) + bit;
                    if (p >= page_count) {
                        break;
                    }
                    IvoryStatus st = capture_exp_dirty_page(store, bank, b, p);
                    if (st != IVORY_OK) {
                        return st;
                    }
                }
            }
            uint32_t covered_pages = scan_words << 6;
            for (uint32_t p = covered_pages; p < page_count; p++) {
                IvoryStatus st = capture_exp_dirty_page(store, bank, b, p);
                if (st != IVORY_OK) {
                    return st;
                }
            }
        } else {
            for (uint32_t p = 0U; p < page_count; p++) {
                IvoryStatus st = capture_exp_dirty_page(store, bank, b, p);
                if (st != IVORY_OK) {
                    return st;
                }
            }
        }
    }

    if (store->head_exp_pages != NULL && store->head_exp_pages->count > 0U) {
        *out_cp_map = exp_map_clone(store->head_exp_pages);
        if (*out_cp_map == NULL) {
            return IVORY_ERR_OOM;
        }
    }
    return IVORY_OK;
}

static void restore_exp_write_page(IvoryMem *mem, uint32_t bank_idx, uint32_t page_idx,
                                   const IvorySnapPage *want) {
    if (mem->banks == NULL || bank_idx < 1U || bank_idx >= IVORY_MERLIN_NUM_MEM_BANKS) {
        return;
    }
    IvoryMemBank *bank = &mem->banks->bank[bank_idx];
    size_t base = (size_t)page_idx * IVORY_SNAP_PAGE_WORDS;
    if (bank->words == NULL || base >= (size_t)bank->word_count) {
        return;
    }
    uint32_t n = (base + IVORY_SNAP_PAGE_WORDS <= (size_t)bank->word_count)
                     ? IVORY_SNAP_PAGE_WORDS
                     : (uint32_t)((size_t)bank->word_count - base);
    if (want == NULL) {
        memset(&bank->words[base], 0, (size_t)n * sizeof(IvoryWord));
    } else {
        memcpy(&bank->words[base], want->words, (size_t)n * sizeof(IvoryWord));
    }
}

static IvoryStatus restore_exp_banks(IvoryCheckpointStore *store, IvoryMem *mem,
                                     const IvoryCheckpoint *cp) {
    if (mem->banks == NULL) {
        return IVORY_OK;
    }

    /* Pre-clone target head map before mutating guest memory */
    IvorySnapExpMap *new_head = NULL;
    if (cp->exp_pages != NULL && cp->exp_pages->count > 0U) {
        new_head = exp_map_clone(cp->exp_pages);
        if (new_head == NULL) {
            return IVORY_ERR_OOM;
        }
    }

    /* Pass 1: restore any expansion page dirtied since last checkpoint */
    for (uint32_t b = 1U; b < IVORY_MERLIN_NUM_MEM_BANKS; b++) {
        const IvoryMemBank *bank = &mem->banks->bank[b];
        if (bank->word_count == 0U || bank->words == NULL) {
            continue;
        }
        uint32_t page_count = page_count_for_words(bank->word_count);
        if (bank->dirty_bitmap != NULL) {
            uint32_t bm_needed_words = (page_count + 63U) >> 6;
            uint32_t scan_words =
                (bank->dirty_bm_words < bm_needed_words) ? bank->dirty_bm_words : bm_needed_words;
            for (uint32_t w = 0U; w < scan_words; w++) {
                uint64_t word = bank->dirty_bitmap[w];
                if (word == 0U) {
                    continue;
                }
                while (word != 0U) {
                    uint32_t bit = snap_ctz64(word);
                    word &= (word - UINT64_C(1));
                    uint32_t p = (w << 6) + bit;
                    if (p >= page_count) {
                        break;
                    }
                    const IvorySnapPage *want =
                        exp_map_get(cp->exp_pages, exp_map_make_key(b, p));
                    restore_exp_write_page(mem, b, p, want);
                }
            }
            uint32_t covered_pages = scan_words << 6;
            for (uint32_t p = covered_pages; p < page_count; p++) {
                const IvorySnapPage *want =
                    exp_map_get(cp->exp_pages, exp_map_make_key(b, p));
                restore_exp_write_page(mem, b, p, want);
            }
        } else {
            emu_sparse_zero(bank->words, (size_t)bank->word_count * sizeof(IvoryWord));
        }
    }

    /* Pass 2: restore clean pages that were non-zero in head_exp_pages and differ in cp */
    if (store->head_exp_pages != NULL) {
        for (size_t i = 0U; i < store->head_exp_pages->cap; i++) {
            uint32_t key = store->head_exp_pages->slots[i].key;
            if (key == 0U) {
                continue;
            }
            const IvorySnapPage *cur_head = store->head_exp_pages->slots[i].page;
            const IvorySnapPage *want = exp_map_get(cp->exp_pages, key);
            if (want != cur_head) {
                restore_exp_write_page(mem, exp_map_key_bank(key), exp_map_key_page(key), want);
            }
        }
    }

    /* Pass 3: restore pages present in cp that were zero (absent) in head_exp_pages */
    if (cp->exp_pages != NULL) {
        for (size_t i = 0U; i < cp->exp_pages->cap; i++) {
            uint32_t key = cp->exp_pages->slots[i].key;
            if (key == 0U) {
                continue;
            }
            if (exp_map_get(store->head_exp_pages, key) == NULL) {
                restore_exp_write_page(mem, exp_map_key_bank(key), exp_map_key_page(key),
                                       cp->exp_pages->slots[i].page);
            }
        }
    }

    exp_map_destroy(store->head_exp_pages);
    store->head_exp_pages = new_head;
    return IVORY_OK;
}

/* ========================================================================== *
 * 4. CHECKPOINT STORE LIFECYCLE, RETENTION & INTROSPECTION                   *
 * ========================================================================== */

static void evict_unpinned_to_limit(IvoryCheckpointStore *store, uint32_t limit) {
    if (store == NULL) {
        return;
    }
    while (store->count > limit) {
        uint32_t victim = store->count;
        for (uint32_t i = 0U; i < store->count; i++) {
            if (!store->items[i]->pinned) {
                victim = i;
                break;
            }
        }
        if (victim == store->count) {
            /* All remaining checkpoints are pinned — preserve user pins */
            break;
        }
        checkpoint_free(store->items[victim]);
        if (victim + 1U < store->count) {
            memmove(&store->items[victim], &store->items[victim + 1U],
                    (size_t)(store->count - victim - 1U) * sizeof(IvoryCheckpoint *));
        }
        store->count--;
    }
}

IvoryStatus ivory_ckpt_init(IvoryCheckpointStore *store, uint32_t ram_words, uint32_t vram_words) {
    if (store == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }
    memset(store, 0, sizeof(*store));

    uint32_t ram_pages = page_count_for_words(ram_words);
    uint32_t vram_pages = page_count_for_words(vram_words);

    if (ram_pages > 0U) {
        store->head_ram_pages = (IvorySnapPage **)calloc((size_t)ram_pages, sizeof(IvorySnapPage *));
        if (store->head_ram_pages == NULL) {
            return IVORY_ERR_OOM;
        }
    }
    if (vram_pages > 0U) {
        store->head_vram_pages = (IvorySnapPage **)calloc((size_t)vram_pages, sizeof(IvorySnapPage *));
        if (store->head_vram_pages == NULL) {
            free(store->head_ram_pages);
            store->head_ram_pages = NULL;
            return IVORY_ERR_OOM;
        }
    }

    store->ram_page_count = ram_pages;
    store->vram_page_count = vram_pages;
    store->next_id = 1U;
    return IVORY_OK;
}

void ivory_ckpt_destroy(IvoryCheckpointStore *store) {
    if (store == NULL) {
        return;
    }
    for (uint32_t i = 0U; i < store->count; i++) {
        checkpoint_free(store->items[i]);
    }
    free(store->items);
    snap_page_array_release(store->head_ram_pages, store->ram_page_count);
    snap_page_array_release(store->head_vram_pages, store->vram_page_count);
    exp_map_destroy(store->head_exp_pages);
    byte_page_array_release(store->head_ft_pages, store->ft_page_count);
    free(store->input_log);
    memset(store, 0, sizeof(*store));
}

void ivory_ckpt_configure(IvoryCheckpointStore *store, uint32_t max_checkpoints,
                          uint64_t ttl_seconds, uint64_t auto_interval) {
    if (store == NULL) {
        return;
    }
    store->max_checkpoints = max_checkpoints;
    store->ttl_seconds = ttl_seconds;
    store->auto_interval = auto_interval;
    store->next_auto_instr = auto_interval;
    if (max_checkpoints > 0U) {
        evict_unpinned_to_limit(store, max_checkpoints);
    }
}

static IvoryStatus capture_ft_dirty_page(const MerlinBoard *board,
                                         const IvoryCoreApi *api,
                                         IvorySnapBytePage **head_pages,
                                         IvorySnapBytePage **cp_pages,
                                         uint32_t p,
                                         uint8_t tmp_4k[IVORY_SNAP_BYTE_PAGE_SIZE]) {
    if (!api->vme_framethrower_ckpt_read_page(board, p, tmp_4k)) {
        return IVORY_ERR_IO;
    }
    if (byte_page_is_all_zero(tmp_4k)) {
        byte_page_release(head_pages[p]);
        head_pages[p] = NULL;
        cp_pages[p] = NULL;
        return IVORY_OK;
    }
    if (head_pages[p] != NULL &&
        memcmp(head_pages[p]->data, tmp_4k, IVORY_SNAP_BYTE_PAGE_SIZE) == 0) {
        cp_pages[p] = head_pages[p];
        return IVORY_OK;
    }
    IvorySnapBytePage *np = byte_page_alloc(tmp_4k);
    if (np == NULL) {
        return IVORY_ERR_OOM;
    }
    byte_page_release(head_pages[p]);
    head_pages[p] = np;
    cp_pages[p] = np;
    return IVORY_OK;
}

static IvoryStatus capture_ft_state(IvoryCheckpointStore *store,
                                    const MerlinBoard *board,
                                    const IvoryCoreApi *api,
                                    bool first_sync,
                                    IvoryCheckpoint *cp) {
    if (api == NULL ||
        api->vme_framethrower_ckpt_page_count == NULL ||
        api->vme_framethrower_ckpt_ctrl_size == NULL ||
        api->vme_framethrower_ckpt_save_ctrl == NULL ||
        api->vme_framethrower_ckpt_take_dirty_mask == NULL ||
        api->vme_framethrower_ckpt_read_page == NULL) {
        return IVORY_OK;
    }

    uint32_t ft_pages = api->vme_framethrower_ckpt_page_count(board);
    size_t ctrl_sz = api->vme_framethrower_ckpt_ctrl_size(board);
    if (ft_pages == 0U || ctrl_sz == 0U || ctrl_sz > (size_t)UINT32_MAX) {
        return IVORY_OK;
    }

    uint8_t *ctrl_blob = (uint8_t *)malloc(ctrl_sz);
    if (ctrl_blob == NULL) {
        return IVORY_ERR_OOM;
    }
    size_t wrote = api->vme_framethrower_ckpt_save_ctrl(board, ctrl_blob, ctrl_sz);
    if (wrote != ctrl_sz) {
        free(ctrl_blob);
        return IVORY_ERR_IO;
    }

    bool ft_resized = false;
    IvoryStatus st = ensure_ft_head_capacity(store, ft_pages, &ft_resized);
    if (st != IVORY_OK) {
        free(ctrl_blob);
        return st;
    }

    IvorySnapBytePage **cp_pages =
        (IvorySnapBytePage **)malloc((size_t)ft_pages * sizeof(IvorySnapBytePage *));
    if (cp_pages == NULL) {
        free(ctrl_blob);
        return IVORY_ERR_OOM;
    }
    memcpy(cp_pages, store->head_ft_pages, (size_t)ft_pages * sizeof(IvorySnapBytePage *));

    size_t bm_words = ((size_t)ft_pages + 63U) >> 6;
    uint64_t *dirty_bm = (uint64_t *)calloc(bm_words, sizeof(uint64_t));
    if (dirty_bm == NULL) {
        free(cp_pages);
        free(ctrl_blob);
        return IVORY_ERR_OOM;
    }

    /* Clearing heap-allocated FrameThrower card dirty bits does not mutate *board */
    bool got_mask = api->vme_framethrower_ckpt_take_dirty_mask(
        (MerlinBoard *)board, dirty_bm, bm_words);
    uint8_t tmp_4k[IVORY_SNAP_BYTE_PAGE_SIZE];

    if (first_sync || ft_resized || !got_mask) {
        for (uint32_t p = 0U; p < ft_pages; p++) {
            st = capture_ft_dirty_page(board, api, store->head_ft_pages, cp_pages, p, tmp_4k);
            if (st != IVORY_OK) {
                free(dirty_bm);
                free(cp_pages);
                free(ctrl_blob);
                return st;
            }
        }
    } else {
        for (size_t w = 0U; w < bm_words; w++) {
            uint64_t word = dirty_bm[w];
            if (word == 0U) {
                continue;
            }
            while (word != 0U) {
                uint32_t bit = snap_ctz64(word);
                word &= (word - UINT64_C(1));
                uint32_t p = (uint32_t)((w << 6) + (size_t)bit);
                if (p >= ft_pages) {
                    break;
                }
                st = capture_ft_dirty_page(board, api, store->head_ft_pages, cp_pages, p, tmp_4k);
                if (st != IVORY_OK) {
                    free(dirty_bm);
                    free(cp_pages);
                    free(ctrl_blob);
                    return st;
                }
            }
        }
    }

    free(dirty_bm);
    for (uint32_t p = 0U; p < ft_pages; p++) {
        byte_page_retain(cp_pages[p]);
    }
    cp->ft_ctrl_blob  = ctrl_blob;
    cp->ft_ctrl_len   = (uint32_t)ctrl_sz;
    cp->ft_page_count = ft_pages;
    cp->ft_pages      = cp_pages;
    return IVORY_OK;
}

static IvoryStatus restore_ft_state(IvoryCheckpointStore *store,
                                    MerlinBoard *board,
                                    const IvoryCheckpoint *cp,
                                    const IvoryCoreApi *api) {
    if (cp->ft_ctrl_blob == NULL || cp->ft_ctrl_len == 0U) {
        return IVORY_OK;
    }

    bool ft_resized = false;
    IvoryStatus st = ensure_ft_head_capacity(store, cp->ft_page_count, &ft_resized);
    if (st != IVORY_OK) {
        return st;
    }

    size_t bm_words = ((size_t)cp->ft_page_count + 63U) >> 6;
    uint64_t *dirty_bm = (uint64_t *)calloc((bm_words > 0U) ? bm_words : 1U, sizeof(uint64_t));
    bool got_mask = (dirty_bm != NULL && api->vme_framethrower_ckpt_take_dirty_mask != NULL)
                        ? api->vme_framethrower_ckpt_take_dirty_mask(board, dirty_bm, bm_words)
                        : false;

    uint8_t zero_4k[IVORY_SNAP_BYTE_PAGE_SIZE];
    memset(zero_4k, 0, sizeof(zero_4k));

    for (uint32_t p = 0U; p < cp->ft_page_count; p++) {
        bool is_dirty = ft_resized || !got_mask ||
                        ((dirty_bm[p >> 6] & (UINT64_C(1) << (p & 63U))) != 0U);
        IvorySnapBytePage *want = (cp->ft_pages != NULL) ? cp->ft_pages[p] : NULL;
        IvorySnapBytePage *cur  = store->head_ft_pages[p];
        if (is_dirty || want != cur) {
            const uint8_t *src_4k = (want != NULL) ? want->data : zero_4k;
            if (!api->vme_framethrower_ckpt_write_page(board, p, src_4k)) {
                free(dirty_bm);
                return IVORY_ERR_IO;
            }
        }
        if (want != cur) {
            byte_page_retain(want);
            byte_page_release(cur);
            store->head_ft_pages[p] = want;
        }
    }
    free(dirty_bm);

    st = api->vme_framethrower_ckpt_restore_ctrl(board, cp->ft_ctrl_blob, cp->ft_ctrl_len);
    if (st != IVORY_OK) {
        return st;
    }
    api->vme_framethrower_ckpt_post_restore(board);
    return IVORY_OK;
}

IvoryStatus ivory_ckpt_take(IvoryCheckpointStore *store, const IvoryCpu *cpu,
                            IvoryMem *mem, const MerlinBoard *board,
                            const IvoryCoreApi *api, const char *label,
                            bool pinned, uint32_t *out_id) {
    if (store == NULL || cpu == NULL || mem == NULL || board == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }

    /* Enforce max_checkpoints retention by evicting oldest unpinned items */
    if (store->max_checkpoints > 0U && store->count >= store->max_checkpoints) {
        evict_unpinned_to_limit(store, store->max_checkpoints - 1U);
    }

    /* Grow items array if needed before mutating head pages */
    if (store->count >= store->cap) {
        uint32_t new_cap = (store->cap == 0U) ? 8U : (store->cap * 2U);
        IvoryCheckpoint **new_items = (IvoryCheckpoint **)realloc(
            store->items, (size_t)new_cap * sizeof(IvoryCheckpoint *));
        if (new_items == NULL) {
            return IVORY_ERR_OOM;
        }
        store->items = new_items;
        store->cap = new_cap;
    }

    uint32_t ram_pages = page_count_for_words(mem->ram_words);
    uint32_t vram_pages = page_count_for_words(mem->vram_words);
    bool ram_resized = false;
    bool vram_resized = false;

    IvoryStatus st = ensure_head_capacity(&store->head_ram_pages, &store->ram_page_count,
                                          ram_pages, &ram_resized);
    if (st != IVORY_OK) {
        return st;
    }
    st = ensure_head_capacity(&store->head_vram_pages, &store->vram_page_count,
                              vram_pages, &vram_resized);
    if (st != IVORY_OK) {
        return st;
    }

    IvoryCheckpoint *cp = (IvoryCheckpoint *)calloc(1U, sizeof(IvoryCheckpoint));
    if (cp == NULL) {
        return IVORY_ERR_OOM;
    }

    cp->io_sram = (IvoryWord *)calloc((size_t)MERLIN_IO_SRAM_WORDS, sizeof(IvoryWord));
    cp->scsi_io_buf = (IvoryWord *)calloc((size_t)MERLIN_SCSI_IO_BUF_WORDS, sizeof(IvoryWord));
    if (cp->io_sram == NULL || cp->scsi_io_buf == NULL) {
        checkpoint_free(cp);
        return IVORY_ERR_OOM;
    }

    cp->id = store->next_id;
    cp->instr_count = cpu->instr_count;
    cp->created_mono_sec = monotonic_seconds();
    cp->pinned = pinned;
    cp->input_log_len = store->input_count;
    if (label != NULL) {
        (void)snprintf(cp->label, sizeof(cp->label), "%s", label);
    }

    sanitize_cpu_copy(cpu, &cp->cpu);
    sanitize_board_copy(board, &cp->board);
    memcpy(cp->boot_comm, mem->boot_comm, sizeof(cp->boot_comm));
    sanitize_map_cache_copy(mem->map_cache, cp->map_cache);
    if (mem->io_sram != NULL) {
        memcpy(cp->io_sram, mem->io_sram, (size_t)MERLIN_IO_SRAM_WORDS * sizeof(IvoryWord));
    }
    if (mem->scsi_io_buf != NULL) {
        memcpy(cp->scsi_io_buf, mem->scsi_io_buf,
               (size_t)MERLIN_SCSI_IO_BUF_WORDS * sizeof(IvoryWord));
    }

    /* Export SCSI sparse overlays through core API and clone into local heap */
    if (api != NULL && api->scsi_wd33c93_export_overlay != NULL) {
        for (uint32_t i = 0U; i < WD33C93_MAX_TARGETS; i++) {
            ScsiOverlayBlock *exported = NULL;
            uint32_t exported_count = 0U;
            st = api->scsi_wd33c93_export_overlay(&board->scsi, (uint8_t)i,
                                                  &exported, &exported_count);
            if (st != IVORY_OK) {
                checkpoint_free(cp);
                return st;
            }
            if (exported_count > 0U && exported != NULL) {
                st = snap_clone_overlay_blocks(exported, exported_count, &cp->overlays[i].blocks);
                if (api->scsi_wd33c93_free_overlay_blocks != NULL) {
                    api->scsi_wd33c93_free_overlay_blocks(exported, exported_count);
                } else {
                    snap_free_local_overlay(exported, exported_count);
                }
                if (st != IVORY_OK) {
                    checkpoint_free(cp);
                    return st;
                }
                cp->overlays[i].count = exported_count;
            }
        }
    }

    bool first_sync = (store->next_id == 1U);
    cp->ram_page_count = ram_pages;
    st = capture_region_pages(mem->ram, mem->ram_words,
                              mem->ram_dirty_bitmap, mem->ram_dirty_words,
                              store->head_ram_pages, ram_pages,
                              first_sync || ram_resized,
                              &cp->ram_pages);
    if (st != IVORY_OK) {
        checkpoint_free(cp);
        return st;
    }

    cp->vram_page_count = vram_pages;
    st = capture_region_pages(mem->vram, mem->vram_words,
                              mem->vram_dirty_bitmap, mem->vram_dirty_words,
                              store->head_vram_pages, vram_pages,
                              first_sync || vram_resized,
                              &cp->vram_pages);
    if (st != IVORY_OK) {
        checkpoint_free(cp);
        return st;
    }

    st = capture_exp_banks(store, mem, &cp->exp_pages);
    if (st != IVORY_OK) {
        checkpoint_free(cp);
        return st;
    }

    st = capture_ft_state(store, board, api, first_sync, cp);
    if (st != IVORY_OK) {
        checkpoint_free(cp);
        return st;
    }

    if (api != NULL && api->ivory_mem_clear_dirty_bitmaps != NULL) {
        api->ivory_mem_clear_dirty_bitmaps(mem);
    }

    store->next_id++;
    store->items[store->count++] = cp;
    if (out_id != NULL) {
        *out_id = cp->id;
    }
    return IVORY_OK;
}

IvoryStatus ivory_ckpt_restore(IvoryCheckpointStore *store, uint32_t id,
                               IvoryCpu *cpu, IvoryMem *mem, MerlinBoard *board,
                               const IvoryCoreApi *api) {
    if (store == NULL || cpu == NULL || mem == NULL || board == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }

    const IvoryCheckpoint *cp = ivory_ckpt_find_by_id(store, id);
    if (cp == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }

    /* Pre-validate FrameThrower attachment, board count, and ctrl blob BEFORE mutating CPU/RAM */
    if (cp->ft_ctrl_blob != NULL && cp->ft_ctrl_len > 0U) {
        if (api == NULL ||
            api->vme_framethrower_ckpt_page_count == NULL ||
            api->vme_framethrower_ckpt_validate_ctrl == NULL ||
            api->vme_framethrower_ckpt_restore_ctrl == NULL ||
            api->vme_framethrower_ckpt_write_page == NULL ||
            api->vme_framethrower_ckpt_post_restore == NULL) {
            return IVORY_ERR_INVALID_ARG;
        }
        if (api->vme_framethrower_ckpt_page_count(board) != cp->ft_page_count) {
            return IVORY_ERR_INVALID_ARG;
        }
        char ft_err[192];
        IvoryStatus ft_vst = api->vme_framethrower_ckpt_validate_ctrl(
            board, cp->ft_ctrl_blob, cp->ft_ctrl_len, ft_err, sizeof(ft_err));
        if (ft_vst != IVORY_OK) {
            return ft_vst;
        }
    }

    IvoryStatus exp_st = restore_exp_banks(store, mem, cp);
    if (exp_st != IVORY_OK) {
        return exp_st;
    }

    restore_region_pages(mem->ram, mem->ram_words,
                         mem->ram_dirty_bitmap, mem->ram_dirty_words,
                         store->head_ram_pages, store->ram_page_count,
                         cp->ram_pages, cp->ram_page_count);
    restore_region_pages(mem->vram, mem->vram_words,
                         mem->vram_dirty_bitmap, mem->vram_dirty_words,
                         store->head_vram_pages, store->vram_page_count,
                         cp->vram_pages, cp->vram_page_count);

    memcpy(mem->boot_comm, cp->boot_comm, sizeof(mem->boot_comm));
    memcpy(mem->map_cache, cp->map_cache, sizeof(mem->map_cache));
    if (mem->io_sram != NULL && cp->io_sram != NULL) {
        memcpy(mem->io_sram, cp->io_sram, (size_t)MERLIN_IO_SRAM_WORDS * sizeof(IvoryWord));
    }
    if (mem->scsi_io_buf != NULL && cp->scsi_io_buf != NULL) {
        memcpy(mem->scsi_io_buf, cp->scsi_io_buf,
               (size_t)MERLIN_SCSI_IO_BUF_WORDS * sizeof(IvoryWord));
    }

    restore_cpu_preserving_handles(cpu, &cp->cpu);
    restore_board_preserving_handles(board, &cp->board);

    if (api != NULL && api->scsi_wd33c93_import_overlay != NULL) {
        for (uint32_t i = 0U; i < WD33C93_MAX_TARGETS; i++) {
            const ScsiDiskTarget *t = &board->scsi.targets[i];
            if (t->attached && t->overlay_enabled) {
                IvoryStatus st = api->scsi_wd33c93_import_overlay(
                    &board->scsi, (uint8_t)i, cp->overlays[i].blocks, cp->overlays[i].count);
                if (st != IVORY_OK) {
                    return st;
                }
            }
        }
    }

    if (cp->ft_ctrl_blob != NULL && cp->ft_ctrl_len > 0U) {
        IvoryStatus ft_st = restore_ft_state(store, board, cp, api);
        if (ft_st != IVORY_OK) {
            return ft_st;
        }
    }

    if (api != NULL && api->ivory_mem_invalidate_map_cache != NULL) {
        api->ivory_mem_invalidate_map_cache(mem);
    } else {
        memset(mem->map_cache, 0, sizeof(mem->map_cache));
        mem->map_epoch++;
    }
    if (api != NULL && api->merlin_refresh_irq_cache != NULL) {
        api->merlin_refresh_irq_cache(board);
    }

    if (api != NULL && api->ivory_mem_watch_clear_hit != NULL) {
        api->ivory_mem_watch_clear_hit(mem);
    } else {
        mem->watch_hit = false;
    }

    if (api != NULL && api->ivory_mem_clear_dirty_bitmaps != NULL) {
        api->ivory_mem_clear_dirty_bitmaps(mem);
    }

    if (store->auto_interval > 0U) {
        store->next_auto_instr = cpu->instr_count + store->auto_interval;
    }
    return IVORY_OK;
}

bool ivory_ckpt_delete(IvoryCheckpointStore *store, uint32_t id) {
    if (store == NULL) {
        return false;
    }
    for (uint32_t i = 0U; i < store->count; i++) {
        if (store->items[i]->id == id) {
            checkpoint_free(store->items[i]);
            if (i + 1U < store->count) {
                memmove(&store->items[i], &store->items[i + 1U],
                        (size_t)(store->count - i - 1U) * sizeof(IvoryCheckpoint *));
            }
            store->count--;
            return true;
        }
    }
    return false;
}

bool ivory_ckpt_pin(IvoryCheckpointStore *store, uint32_t id, bool pinned) {
    if (store == NULL) {
        return false;
    }
    for (uint32_t i = 0U; i < store->count; i++) {
        if (store->items[i]->id == id) {
            store->items[i]->pinned = pinned;
            return true;
        }
    }
    return false;
}

uint32_t ivory_ckpt_clear(IvoryCheckpointStore *store, bool include_pinned) {
    if (store == NULL) {
        return 0U;
    }
    uint32_t removed = 0U;
    uint32_t write_idx = 0U;
    for (uint32_t i = 0U; i < store->count; i++) {
        IvoryCheckpoint *cp = store->items[i];
        if (include_pinned || !cp->pinned) {
            checkpoint_free(cp);
            removed++;
        } else {
            store->items[write_idx++] = cp;
        }
    }
    store->count = write_idx;
    return removed;
}

uint32_t ivory_ckpt_purge_older_than(IvoryCheckpointStore *store, uint64_t max_age_sec) {
    if (store == NULL) {
        return 0U;
    }
    uint64_t now = monotonic_seconds();
    uint32_t removed = 0U;
    uint32_t write_idx = 0U;
    for (uint32_t i = 0U; i < store->count; i++) {
        IvoryCheckpoint *cp = store->items[i];
        bool expired = !cp->pinned &&
                       now >= cp->created_mono_sec &&
                       (now - cp->created_mono_sec) >= max_age_sec;
        if (expired) {
            checkpoint_free(cp);
            removed++;
        } else {
            store->items[write_idx++] = cp;
        }
    }
    store->count = write_idx;
    return removed;
}

bool ivory_ckpt_maybe_auto(IvoryCheckpointStore *store, const IvoryCpu *cpu,
                           IvoryMem *mem, const MerlinBoard *board,
                           const IvoryCoreApi *api) {
    if (store == NULL || cpu == NULL || mem == NULL || board == NULL) {
        return false;
    }
    if (store->ttl_seconds > 0U) {
        (void)ivory_ckpt_purge_older_than(store, store->ttl_seconds);
    }
    if (store->auto_interval == 0U) {
        return false;
    }
    if (store->next_auto_instr == 0U) {
        store->next_auto_instr = store->auto_interval;
    }
    if (cpu->instr_count < store->next_auto_instr) {
        return false;
    }

    IvoryStatus st = ivory_ckpt_take(store, cpu, mem, board, api, "auto", false, NULL);
    store->next_auto_instr = cpu->instr_count + store->auto_interval;
    return (st == IVORY_OK);
}

const IvoryCheckpoint *ivory_ckpt_find_nearest(const IvoryCheckpointStore *store,
                                               uint64_t target_instr) {
    if (store == NULL) {
        return NULL;
    }
    const IvoryCheckpoint *best = NULL;
    for (uint32_t i = 0U; i < store->count; i++) {
        const IvoryCheckpoint *cp = store->items[i];
        if (cp->instr_count <= target_instr) {
            if (best == NULL ||
                cp->instr_count > best->instr_count ||
                (cp->instr_count == best->instr_count && cp->id > best->id)) {
                best = cp;
            }
        }
    }
    return best;
}

const IvoryCheckpoint *ivory_ckpt_find_by_id(const IvoryCheckpointStore *store, uint32_t id) {
    if (store == NULL) {
        return NULL;
    }
    for (uint32_t i = 0U; i < store->count; i++) {
        if (store->items[i]->id == id) {
            return store->items[i];
        }
    }
    return NULL;
}

typedef struct PtrHashSet {
    const void **slots;
    size_t       cap;
    size_t       count;
} PtrHashSet;

static size_t hash_page_ptr(const void *p) {
    uintptr_t v = (uintptr_t)p;
    v ^= v >> 16;
    v *= (uintptr_t)UINT64_C(0x9E3779B97F4A7C15);
    v ^= v >> 16;
    return (size_t)v;
}

static bool ptr_set_grow(PtrHashSet *set, size_t new_cap) {
    const void **new_slots = (const void **)calloc(new_cap, sizeof(const void *));
    if (new_slots == NULL) {
        return false;
    }
    size_t mask = new_cap - 1U;
    for (size_t i = 0U; i < set->cap; i++) {
        const void *p = set->slots[i];
        if (p == NULL) {
            continue;
        }
        size_t idx = hash_page_ptr(p) & mask;
        while (new_slots[idx] != NULL) {
            idx = (idx + 1U) & mask;
        }
        new_slots[idx] = p;
    }
    free(set->slots);
    set->slots = new_slots;
    set->cap = new_cap;
    return true;
}

static bool ptr_set_insert(PtrHashSet *set, const void *p) {
    if (p == NULL) {
        return true;
    }
    if (set->cap == 0U) {
        if (!ptr_set_grow(set, 1024U)) {
            return false;
        }
    } else if ((set->count + 1U) * 10U >= set->cap * 7U) {
        if (!ptr_set_grow(set, set->cap * 2U)) {
            return false;
        }
    }
    size_t mask = set->cap - 1U;
    size_t idx = hash_page_ptr(p) & mask;
    while (set->slots[idx] != NULL) {
        if (set->slots[idx] == p) {
            return true;
        }
        idx = (idx + 1U) & mask;
    }
    set->slots[idx] = p;
    set->count++;
    return true;
}

static void count_unique_pages_split(const IvoryCheckpointStore *store,
                                     uint64_t *out_word_pages,
                                     uint64_t *out_ft_byte_pages) {
    *out_word_pages = 0U;
    *out_ft_byte_pages = 0U;
    if (store == NULL || store->count == 0U) {
        return;
    }

    PtrHashSet word_set;
    PtrHashSet ft_set;
    memset(&word_set, 0, sizeof(word_set));
    memset(&ft_set, 0, sizeof(ft_set));

    for (uint32_t i = 0U; i < store->count; i++) {
        const IvoryCheckpoint *cp = store->items[i];
        for (uint32_t p = 0U; p < cp->ram_page_count; p++) {
            if (cp->ram_pages[p] != NULL && !ptr_set_insert(&word_set, cp->ram_pages[p])) {
                goto done;
            }
        }
        for (uint32_t p = 0U; p < cp->vram_page_count; p++) {
            if (cp->vram_pages[p] != NULL && !ptr_set_insert(&word_set, cp->vram_pages[p])) {
                goto done;
            }
        }
        if (cp->exp_pages != NULL) {
            for (size_t s = 0U; s < cp->exp_pages->cap; s++) {
                if (cp->exp_pages->slots[s].key != 0U &&
                    !ptr_set_insert(&word_set, cp->exp_pages->slots[s].page)) {
                    goto done;
                }
            }
        }
        if (cp->ft_pages != NULL) {
            for (uint32_t p = 0U; p < cp->ft_page_count; p++) {
                if (cp->ft_pages[p] != NULL && !ptr_set_insert(&ft_set, cp->ft_pages[p])) {
                    goto done;
                }
            }
        }
    }

done:
    *out_word_pages    = (uint64_t)word_set.count;
    *out_ft_byte_pages = (uint64_t)ft_set.count;
    free(word_set.slots);
    free(ft_set.slots);
}

uint64_t ivory_ckpt_unique_pages(const IvoryCheckpointStore *store) {
    uint64_t word_pages = 0U;
    uint64_t ft_pages = 0U;
    count_unique_pages_split(store, &word_pages, &ft_pages);
    return word_pages + ft_pages;
}

uint64_t ivory_ckpt_memory_bytes(const IvoryCheckpointStore *store) {
    if (store == NULL) {
        return 0U;
    }
    uint64_t word_pages = 0U;
    uint64_t ft_pages = 0U;
    count_unique_pages_split(store, &word_pages, &ft_pages);

    uint64_t bytes = word_pages * (uint64_t)sizeof(IvorySnapPage);
    bytes += ft_pages * (uint64_t)sizeof(IvorySnapBytePage);
    bytes += (uint64_t)store->input_cap * (uint64_t)sizeof(IvoryInputEvent);
    for (uint32_t i = 0U; i < store->count; i++) {
        const IvoryCheckpoint *cp = store->items[i];
        bytes += (uint64_t)sizeof(IvoryCheckpoint);
        bytes += (uint64_t)cp->ram_page_count * (uint64_t)sizeof(IvorySnapPage *);
        bytes += (uint64_t)cp->vram_page_count * (uint64_t)sizeof(IvorySnapPage *);
        bytes += (uint64_t)cp->ft_page_count * (uint64_t)sizeof(IvorySnapBytePage *);
        bytes += (uint64_t)cp->ft_ctrl_len;
        if (cp->exp_pages != NULL) {
            bytes += (uint64_t)sizeof(IvorySnapExpMap);
            bytes += (uint64_t)cp->exp_pages->cap * (uint64_t)sizeof(IvorySnapExpSlot);
        }
        if (cp->io_sram != NULL) {
            bytes += (uint64_t)MERLIN_IO_SRAM_WORDS * (uint64_t)sizeof(IvoryWord);
        }
        if (cp->scsi_io_buf != NULL) {
            bytes += (uint64_t)MERLIN_SCSI_IO_BUF_WORDS * (uint64_t)sizeof(IvoryWord);
        }
        for (uint32_t t = 0U; t < WD33C93_MAX_TARGETS; t++) {
            bytes += (uint64_t)cp->overlays[t].count * (uint64_t)sizeof(ScsiOverlayBlock);
            for (uint32_t b = 0U; b < cp->overlays[t].count; b++) {
                bytes += (uint64_t)cp->overlays[t].blocks[b].block_size;
            }
        }
    }
    return bytes;
}

/* ========================================================================== *
 * 5. DETERMINISTIC INPUT EVENT LOG & REPLAY                                  *
 * ========================================================================== */

static void append_input_event(IvoryCheckpointStore *store, IvoryInputEvent ev) {
    if (store == NULL) {
        return;
    }
    if (store->input_count >= store->input_cap) {
        size_t new_cap = (store->input_cap == 0U) ? 64U : (store->input_cap * 2U);
        IvoryInputEvent *new_log = (IvoryInputEvent *)realloc(
            store->input_log, new_cap * sizeof(IvoryInputEvent));
        if (new_log == NULL) {
            return;
        }
        store->input_log = new_log;
        store->input_cap = new_cap;
    }
    store->input_log[store->input_count++] = ev;
}

void ivory_ckpt_record_key(IvoryCheckpointStore *store, uint64_t instr_count,
                           uint16_t key_packet) {
    IvoryInputEvent ev;
    ev.instr_count = instr_count;
    ev.kind = IVORY_INPUT_KEY_PKT;
    ev.arg0 = (int32_t)key_packet;
    ev.arg1 = 0;
    ev.arg2 = 0U;
    append_input_event(store, ev);
}

void ivory_ckpt_record_mouse(IvoryCheckpointStore *store, uint64_t instr_count,
                             int32_t dx, int32_t dy, uint8_t buttons) {
    IvoryInputEvent ev;
    ev.instr_count = instr_count;
    ev.kind = IVORY_INPUT_MOUSE;
    ev.arg0 = dx;
    ev.arg1 = dy;
    ev.arg2 = (uint32_t)buttons;
    append_input_event(store, ev);
}

void ivory_ckpt_record_serial_rx(IvoryCheckpointStore *store, uint64_t instr_count,
                                 uint8_t channel, uint8_t byte_val) {
    IvoryInputEvent ev;
    ev.instr_count = instr_count;
    ev.kind = IVORY_INPUT_SERIAL_RX;
    ev.arg0 = (int32_t)channel;
    ev.arg1 = (int32_t)byte_val;
    ev.arg2 = 0U;
    append_input_event(store, ev);
}

void ivory_ckpt_record_nmi(IvoryCheckpointStore *store, uint64_t instr_count) {
    IvoryInputEvent ev;
    ev.instr_count = instr_count;
    ev.kind = IVORY_INPUT_NMI;
    ev.arg0 = 0;
    ev.arg1 = 0;
    ev.arg2 = 0U;
    append_input_event(store, ev);
}

void ivory_ckpt_record_reset(IvoryCheckpointStore *store, uint64_t instr_count) {
    IvoryInputEvent ev;
    ev.instr_count = instr_count;
    ev.kind = IVORY_INPUT_RESET;
    ev.arg0 = 0;
    ev.arg1 = 0;
    ev.arg2 = 0U;
    append_input_event(store, ev);
}

void ivory_ckpt_record_timer_tick(IvoryCheckpointStore *store, uint64_t instr_count,
                                  uint32_t delta_us) {
    if (delta_us == 0U) {
        return;
    }
    IvoryInputEvent ev;
    ev.instr_count = instr_count;
    ev.kind = IVORY_INPUT_TIMER_TICK;
    ev.arg0 = 0;
    ev.arg1 = 0;
    ev.arg2 = delta_us;
    append_input_event(store, ev);
}

void ivory_ckpt_truncate_log_after(IvoryCheckpointStore *store, uint64_t instr_count) {
    if (store == NULL || store->input_log == NULL) {
        return;
    }
    size_t write_idx = 0U;
    for (size_t i = 0U; i < store->input_count; i++) {
        if (store->input_log[i].instr_count <= instr_count) {
            store->input_log[write_idx++] = store->input_log[i];
        }
    }
    store->input_count = write_idx;
}

uint32_t ivory_ckpt_replay_events_at(const IvoryCheckpointStore *store, uint64_t instr_count,
                                     size_t *cursor, IvoryCpu *cpu, MerlinBoard *board,
                                     const IvoryCoreApi *api) {
    if (store == NULL || board == NULL || store->input_log == NULL) {
        return 0U;
    }

    size_t idx = (cursor != NULL) ? *cursor : 0U;
    while (idx < store->input_count && store->input_log[idx].instr_count < instr_count) {
        idx++;
    }

    uint32_t replayed = 0U;
    while (idx < store->input_count && store->input_log[idx].instr_count == instr_count) {
        const IvoryInputEvent *ev = &store->input_log[idx];
        switch (ev->kind) {
        case IVORY_INPUT_KEY_PKT:
            if (api != NULL && api->console_hw_push_key != NULL) {
                api->console_hw_push_key(&board->console, (uint16_t)ev->arg0);
            }
            break;
        case IVORY_INPUT_MOUSE:
            if (api != NULL && api->console_hw_push_mouse != NULL) {
                api->console_hw_push_mouse(&board->console, ev->arg0, ev->arg1,
                                           (uint8_t)ev->arg2);
            }
            break;
        case IVORY_INPUT_SERIAL_RX:
            if (api != NULL && api->console_hw_push_serial_rx != NULL) {
                (void)api->console_hw_push_serial_rx(&board->console, (uint8_t)ev->arg0,
                                                     (uint8_t)ev->arg1);
            }
            break;
        case IVORY_INPUT_NMI:
            board->console.nmi_requested = true;
            break;
        case IVORY_INPUT_RESET:
            board->console.reset_requested = true;
            break;
        case IVORY_INPUT_TIMER_TICK:
            if (api != NULL && api->merlin_tick != NULL && ev->arg2 > 0U) {
                api->merlin_tick(board, cpu, (uint64_t)ev->arg2);
            }
            break;
        default:
            break;
        }
        replayed++;
        idx++;
    }

    if (cursor != NULL) {
        *cursor = idx;
    }
    return replayed;
}

/* ========================================================================== *
 * 6. PERSISTENT VERSIONED SPARSE .snap FILE FORMAT (FNV-1a 64-BIT VERIFIED)  *
 * ========================================================================== */

static uint64_t fnv1a_64(const uint8_t *data, size_t len) {
    uint64_t h = UINT64_C(0xCBF29CE484222325);
    for (size_t i = 0U; i < len; i++) {
        h ^= (uint64_t)data[i];
        h *= UINT64_C(0x100000001B3);
    }
    return h;
}

static inline void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static inline void put_le64(uint8_t *p, uint64_t v) {
    put_le32(p, (uint32_t)(v & UINT64_C(0xFFFFFFFF)));
    put_le32(p + 4, (uint32_t)(v >> 32));
}

static inline uint32_t get_le32(const uint8_t *p) {
    return ((uint32_t)p[0]) |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static inline uint64_t get_le64(const uint8_t *p) {
    return (uint64_t)get_le32(p) | ((uint64_t)get_le32(p + 4) << 32);
}

typedef struct SnapBuf {
    uint8_t *data;
    size_t   len;
    size_t   cap;
} SnapBuf;

static bool snap_buf_reserve(SnapBuf *sb, size_t extra) {
    if (extra > SIZE_MAX - sb->len) {
        return false;
    }
    size_t needed = sb->len + extra;
    if (needed <= sb->cap) {
        return true;
    }
    size_t new_cap = (sb->cap == 0U) ? 65536U : sb->cap;
    while (new_cap < needed) {
        if (new_cap > SIZE_MAX / 2U) {
            new_cap = needed;
            break;
        }
        new_cap *= 2U;
    }
    uint8_t *new_data = (uint8_t *)realloc(sb->data, new_cap);
    if (new_data == NULL) {
        return false;
    }
    sb->data = new_data;
    sb->cap = new_cap;
    return true;
}

static bool snap_buf_write_bytes(SnapBuf *sb, const void *src, size_t n) {
    if (n == 0U) {
        return true;
    }
    if (!snap_buf_reserve(sb, n)) {
        return false;
    }
    if (src != NULL) {
        memcpy(sb->data + sb->len, src, n);
    } else {
        memset(sb->data + sb->len, 0, n);
    }
    sb->len += n;
    return true;
}

static bool snap_buf_write_u32(SnapBuf *sb, uint32_t v) {
    uint8_t tmp[4];
    put_le32(tmp, v);
    return snap_buf_write_bytes(sb, tmp, sizeof(tmp));
}

static bool snap_buf_write_u64(SnapBuf *sb, uint64_t v) {
    uint8_t tmp[8];
    put_le64(tmp, v);
    return snap_buf_write_bytes(sb, tmp, sizeof(tmp));
}

static bool snap_buf_write_sparse_region(SnapBuf *sb, const IvoryWord *buf, uint32_t total_words) {
    uint32_t page_count = page_count_for_words(total_words);
    size_t count_offset = sb->len;
    uint32_t nonzero_count = 0U;

    if (!snap_buf_write_u32(sb, 0U)) {
        return false;
    }
    if (buf == NULL || page_count == 0U) {
        return true;
    }

    IvoryWord padded[IVORY_SNAP_PAGE_WORDS];
    for (uint32_t p = 0U; p < page_count; p++) {
        size_t base = (size_t)p * IVORY_SNAP_PAGE_WORDS;
        uint32_t n = (base + IVORY_SNAP_PAGE_WORDS <= (size_t)total_words)
                         ? IVORY_SNAP_PAGE_WORDS
                         : (uint32_t)((size_t)total_words - base);
        if (page_is_all_zero(&buf[base], n)) {
            continue;
        }
        if (!snap_buf_write_u32(sb, p)) {
            return false;
        }
        if (n == IVORY_SNAP_PAGE_WORDS) {
            if (!snap_buf_write_bytes(sb, &buf[base],
                                      (size_t)IVORY_SNAP_PAGE_WORDS * sizeof(IvoryWord))) {
                return false;
            }
        } else {
            memset(padded, 0, sizeof(padded));
            memcpy(padded, &buf[base], (size_t)n * sizeof(IvoryWord));
            if (!snap_buf_write_bytes(sb, padded, sizeof(padded))) {
                return false;
            }
        }
        nonzero_count++;
    }
    put_le32(sb->data + count_offset, nonzero_count);
    return true;
}

typedef struct SnapReader {
    const uint8_t *data;
    size_t         len;
    size_t         pos;
} SnapReader;

static bool snap_read_bytes(SnapReader *sr, void *dst, size_t n) {
    if (n > sr->len - sr->pos) {
        return false;
    }
    if (dst != NULL && n > 0U) {
        memcpy(dst, sr->data + sr->pos, n);
    }
    sr->pos += n;
    return true;
}

static bool snap_read_u32(SnapReader *sr, uint32_t *out) {
    uint8_t tmp[4];
    if (!snap_read_bytes(sr, tmp, sizeof(tmp))) {
        return false;
    }
    *out = get_le32(tmp);
    return true;
}

static bool snap_read_u64(SnapReader *sr, uint64_t *out) {
    uint8_t tmp[8];
    if (!snap_read_bytes(sr, tmp, sizeof(tmp))) {
        return false;
    }
    *out = get_le64(tmp);
    return true;
}

static bool snap_validate_sparse_region(SnapReader *sr, uint32_t region_words) {
    uint32_t nonzero_count = 0U;
    if (!snap_read_u32(sr, &nonzero_count)) {
        return false;
    }
    uint32_t page_count = page_count_for_words(region_words);
    if (nonzero_count > page_count) {
        return false;
    }
    size_t page_bytes = (size_t)IVORY_SNAP_PAGE_WORDS * sizeof(IvoryWord);
    for (uint32_t i = 0U; i < nonzero_count; i++) {
        uint32_t page_idx = 0U;
        if (!snap_read_u32(sr, &page_idx) || page_idx >= page_count) {
            return false;
        }
        if (!snap_read_bytes(sr, NULL, page_bytes)) {
            return false;
        }
    }
    return true;
}

static void snap_apply_sparse_region(SnapReader *sr, IvoryWord *dst, uint32_t dst_words,
                                     bool use_sparse_zero, uint64_t *dirty_bm,
                                     uint32_t dirty_bm_words) {
    uint32_t nonzero_count = 0U;
    (void)snap_read_u32(sr, &nonzero_count);
    if (dst != NULL && dst_words > 0U) {
        if (use_sparse_zero) {
            emu_sparse_zero(dst, (size_t)dst_words * sizeof(IvoryWord));
        } else {
            memset(dst, 0, (size_t)dst_words * sizeof(IvoryWord));
        }
    }
    size_t page_bytes = (size_t)IVORY_SNAP_PAGE_WORDS * sizeof(IvoryWord);
    for (uint32_t i = 0U; i < nonzero_count; i++) {
        uint32_t page_idx = 0U;
        (void)snap_read_u32(sr, &page_idx);
        const IvoryWord *page_words = (const IvoryWord *)(sr->data + sr->pos);
        sr->pos += page_bytes;
        if (dst != NULL) {
            size_t base = (size_t)page_idx * IVORY_SNAP_PAGE_WORDS;
            if (base < (size_t)dst_words) {
                uint32_t n = (base + IVORY_SNAP_PAGE_WORDS <= (size_t)dst_words)
                                 ? IVORY_SNAP_PAGE_WORDS
                                 : (uint32_t)((size_t)dst_words - base);
                memcpy(&dst[base], page_words, (size_t)n * sizeof(IvoryWord));
                if (dirty_bm != NULL) {
                    uint32_t w = page_idx >> 6;
                    if (w < dirty_bm_words) {
                        dirty_bm[w] |= (UINT64_C(1) << (page_idx & 63U));
                    }
                }
            }
        }
    }
}

IvoryStatus ivory_snap_save_buf(uint8_t **out_data, size_t *out_len,
                                const IvoryCpu *cpu, const IvoryMem *mem,
                                const MerlinBoard *board,
                                const IvoryCheckpointStore *store,
                                const IvoryCoreApi *api) {
    if (out_data == NULL || out_len == NULL || cpu == NULL || mem == NULL || board == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }
    *out_data = NULL;
    *out_len = 0U;

    SnapBuf sb;
    memset(&sb, 0, sizeof(sb));
    /* Reserve space for header so payload and header live in one buffer */
    if (!snap_buf_write_bytes(&sb, NULL, IVORY_SNAP_FILE_HEADER_SIZE)) {
        return IVORY_ERR_OOM;
    }

    /* Metadata header inside payload */
    bool ok = snap_buf_write_u32(&sb, (uint32_t)sizeof(IvoryCpu)) &&
              snap_buf_write_u32(&sb, (uint32_t)sizeof(MerlinBoard)) &&
              snap_buf_write_u32(&sb, mem->ram_words) &&
              snap_buf_write_u32(&sb, mem->vram_words) &&
              snap_buf_write_u32(&sb, mem->boot_prom_words) &&
              snap_buf_write_u32(&sb, IVORY_BOOT_COMM_AREA_WORDS) &&
              snap_buf_write_u32(&sb, IVORY_EMU_MAP_CACHE_SIZE) &&
              snap_buf_write_u32(&sb, MERLIN_IO_SRAM_WORDS) &&
              snap_buf_write_u32(&sb, MERLIN_SCSI_IO_BUF_WORDS) &&
              snap_buf_write_u32(&sb, IVORY_SNAP_PAGE_WORDS) &&
              snap_buf_write_u32(&sb, WD33C93_MAX_TARGETS) &&
              snap_buf_write_u32(&sb, 0U);
    if (!ok) {
        free(sb.data);
        return IVORY_ERR_OOM;
    }

    /* Sanitized CPU & MerlinBoard (no dangling host pointers) */
    IvoryCpu *cpu_san = (IvoryCpu *)malloc(sizeof(IvoryCpu));
    MerlinBoard *board_san = (MerlinBoard *)malloc(sizeof(MerlinBoard));
    IvoryMapCacheEntry *mc_san = (IvoryMapCacheEntry *)malloc(sizeof(mem->map_cache));
    if (cpu_san == NULL || board_san == NULL || mc_san == NULL) {
        free(cpu_san);
        free(board_san);
        free(mc_san);
        free(sb.data);
        return IVORY_ERR_OOM;
    }
    sanitize_cpu_copy(cpu, cpu_san);
    sanitize_board_copy(board, board_san);
    sanitize_map_cache_copy(mem->map_cache, mc_san);

    ok = snap_buf_write_bytes(&sb, cpu_san, sizeof(IvoryCpu)) &&
         snap_buf_write_bytes(&sb, board_san, sizeof(MerlinBoard)) &&
         snap_buf_write_bytes(&sb, mem->boot_comm, sizeof(mem->boot_comm)) &&
         snap_buf_write_bytes(&sb, mc_san, sizeof(mem->map_cache));
    free(cpu_san);
    free(board_san);
    free(mc_san);
    if (!ok) {
        free(sb.data);
        return IVORY_ERR_OOM;
    }

    /* io_sram & scsi_io_buf */
    size_t io_sram_bytes = (size_t)MERLIN_IO_SRAM_WORDS * sizeof(IvoryWord);
    size_t scsi_buf_bytes = (size_t)MERLIN_SCSI_IO_BUF_WORDS * sizeof(IvoryWord);
    if (mem->io_sram != NULL) {
        ok = snap_buf_write_bytes(&sb, mem->io_sram, io_sram_bytes);
    } else {
        IvoryWord *zeros = (IvoryWord *)calloc((size_t)MERLIN_IO_SRAM_WORDS, sizeof(IvoryWord));
        ok = (zeros != NULL) && snap_buf_write_bytes(&sb, zeros, io_sram_bytes);
        free(zeros);
    }
    if (!ok) {
        free(sb.data);
        return IVORY_ERR_OOM;
    }
    if (mem->scsi_io_buf != NULL) {
        ok = snap_buf_write_bytes(&sb, mem->scsi_io_buf, scsi_buf_bytes);
    } else {
        IvoryWord *zeros = (IvoryWord *)calloc((size_t)MERLIN_SCSI_IO_BUF_WORDS, sizeof(IvoryWord));
        ok = (zeros != NULL) && snap_buf_write_bytes(&sb, zeros, scsi_buf_bytes);
        free(zeros);
    }
    if (!ok) {
        free(sb.data);
        return IVORY_ERR_OOM;
    }

    /* Sparse non-zero 256-word pages for boot_prom, ram, vram */
    if (!snap_buf_write_sparse_region(&sb, mem->boot_prom, mem->boot_prom_words) ||
        !snap_buf_write_sparse_region(&sb, mem->ram, mem->ram_words) ||
        !snap_buf_write_sparse_region(&sb, mem->vram, mem->vram_words)) {
        free(sb.data);
        return IVORY_ERR_OOM;
    }

    /* Per-target SCSI sparse overlays */
    for (uint32_t i = 0U; i < WD33C93_MAX_TARGETS; i++) {
        ScsiOverlayBlock *blocks = NULL;
        uint32_t count = 0U;
        if (api != NULL && api->scsi_wd33c93_export_overlay != NULL) {
            IvoryStatus st = api->scsi_wd33c93_export_overlay(&board->scsi, (uint8_t)i,
                                                              &blocks, &count);
            if (st != IVORY_OK) {
                free(sb.data);
                return st;
            }
        }

        ok = snap_buf_write_u32(&sb, count);
        for (uint32_t b = 0U; ok && b < count; b++) {
            ok = snap_buf_write_u64(&sb, blocks[b].lba) &&
                 snap_buf_write_u32(&sb, blocks[b].block_size) &&
                 snap_buf_write_bytes(&sb, blocks[b].data, (size_t)blocks[b].block_size);
        }

        if (blocks != NULL) {
            if (api != NULL && api->scsi_wd33c93_free_overlay_blocks != NULL) {
                api->scsi_wd33c93_free_overlay_blocks(blocks, count);
            } else {
                snap_free_local_overlay(blocks, count);
            }
        }
        if (!ok) {
            free(sb.data);
            return IVORY_ERR_OOM;
        }
    }

    /* Deterministic input log */
    uint64_t input_count = (store != NULL) ? (uint64_t)store->input_count : 0U;
    ok = snap_buf_write_u64(&sb, input_count);
    for (uint64_t i = 0U; ok && i < input_count; i++) {
        const IvoryInputEvent *ev = &store->input_log[i];
        ok = snap_buf_write_u64(&sb, ev->instr_count) &&
             snap_buf_write_u32(&sb, (uint32_t)ev->kind) &&
             snap_buf_write_u32(&sb, (uint32_t)ev->arg0) &&
             snap_buf_write_u32(&sb, (uint32_t)ev->arg1) &&
             snap_buf_write_u32(&sb, ev->arg2);
    }
    if (!ok) {
        free(sb.data);
        return IVORY_ERR_OOM;
    }

    /* v2 Tagged Expansion Memory Boards (#0-#2, 0x10/0x20/0x30_000000) */
    static const uint32_t k_exp_base_pma[IVORY_SNAP_EXP_BANKS] = {
        MERLIN_MEM_BOARD0_BASE_PMA,
        MERLIN_MEM_BOARD1_BASE_PMA,
        MERLIN_MEM_BOARD2_BASE_PMA
    };
    ok = snap_buf_write_u32(&sb, IVORY_SNAP_EBNK_MAGIC) &&
         snap_buf_write_u32(&sb, IVORY_SNAP_EXP_BANKS);
    for (uint32_t i = 0U; ok && i < IVORY_SNAP_EXP_BANKS; i++) {
        uint32_t b = 1U + i;
        uint32_t b_words = (mem->banks != NULL) ? mem->banks->bank[b].word_count : 0U;
        const IvoryWord *b_buf = (mem->banks != NULL) ? mem->banks->bank[b].words : NULL;
        ok = snap_buf_write_u32(&sb, k_exp_base_pma[i]) &&
             snap_buf_write_u32(&sb, b_words) &&
             snap_buf_write_sparse_region(&sb, b_buf, b_words);
    }
    if (!ok) {
        free(sb.data);
        return IVORY_ERR_OOM;
    }

    /* Forward-compatible optional tagged VME chunks ("VME0" + len + [card_kind + payload]) */
    {
        uint32_t vme_chunks_written = 0U;
        if (board->vme != NULL && api != NULL) {
            typedef size_t (*VmeSaveFn)(const MerlinBoard *, uint8_t *, size_t);
            const struct {
                VmeCardKind kind;
                VmeSaveFn   fn;
            } vme_savers[3] = {
                { VME_CARD_FRAMETHROWER, api->vme_framethrower_serialize },
                { VME_CARD_IVPV,         api->vme_ivpv_save_state },
                { VME_CARD_IVFB,         api->vme_ivfb_save_state }
            };
            for (size_t vi = 0U; vi < 3U && ok; vi++) {
                if (vme_savers[vi].fn == NULL) {
                    continue;
                }
                size_t need = vme_savers[vi].fn(board, NULL, 0U);
                if (need == 0U || need > (size_t)(UINT32_MAX - 4U)) {
                    continue;
                }
                uint8_t *vbuf = (uint8_t *)malloc(need);
                if (!vbuf) {
                    ok = false;
                    break;
                }
                size_t wrote = vme_savers[vi].fn(board, vbuf, need);
                if (wrote > 0U && wrote <= need) {
                    ok = snap_buf_write_u32(&sb, SNAP_CHUNK_VME_MAGIC) &&
                         snap_buf_write_u32(&sb, (uint32_t)(4U + wrote)) &&
                         snap_buf_write_u32(&sb, (uint32_t)vme_savers[vi].kind) &&
                         snap_buf_write_bytes(&sb, vbuf, wrote);
                    vme_chunks_written++;
                }
                free(vbuf);
            }
        }
        if (ok && vme_chunks_written == 0U) {
            ok = snap_buf_write_u32(&sb, SNAP_CHUNK_VME_MAGIC) &&
                 snap_buf_write_u32(&sb, 0U);
        }
    }

    /* Forward-compatible optional heap peripheral chunks ("ESDI", "XIO0", "SEXT") */
    if (ok && api != NULL) {
        typedef size_t (*BoardSaveFn)(const MerlinBoard *, uint8_t *, size_t);
        const struct {
            uint32_t    tag;
            BoardSaveFn fn;
        } ext_savers[3] = {
            { SNAP_CHUNK_ESDI_MAGIC, api->merlin_esdi_save_state },
            { SNAP_CHUNK_XIO_MAGIC,  api->merlin_extra_io_save_state },
            { SNAP_CHUNK_SEXT_MAGIC, api->console_hw_save_ext_state }
        };
        for (size_t ei = 0U; ei < 3U && ok; ei++) {
            if (ext_savers[ei].fn == NULL) {
                continue;
            }
            size_t need = ext_savers[ei].fn(board, NULL, 0U);
            if (need == 0U || need > (size_t)UINT32_MAX) {
                continue;
            }
            uint8_t *ebuf = (uint8_t *)malloc(need);
            if (!ebuf) {
                ok = false;
                break;
            }
            size_t wrote = ext_savers[ei].fn(board, ebuf, need);
            if (wrote > 0U && wrote <= need) {
                ok = snap_buf_write_u32(&sb, ext_savers[ei].tag) &&
                     snap_buf_write_u32(&sb, (uint32_t)wrote) &&
                     snap_buf_write_bytes(&sb, ebuf, wrote);
            }
            free(ebuf);
        }
    }
    if (!ok) {
        free(sb.data);
        return IVORY_ERR_OOM;
    }

    /* Build file header in place */
    size_t payload_len = sb.len - IVORY_SNAP_FILE_HEADER_SIZE;
    put_le32(&sb.data[0], IVORY_SNAP_MAGIC);
    put_le32(&sb.data[4], IVORY_SNAP_VERSION);
    put_le64(&sb.data[8], (uint64_t)payload_len);
    put_le64(&sb.data[16], fnv1a_64(sb.data + IVORY_SNAP_FILE_HEADER_SIZE, payload_len));

    *out_data = sb.data;
    *out_len = sb.len;
    return IVORY_OK;
}

IvoryStatus ivory_snap_save_file(const char *path, const IvoryCpu *cpu,
                                 const IvoryMem *mem, const MerlinBoard *board,
                                 const IvoryCheckpointStore *store,
                                 const IvoryCoreApi *api) {
    if (path == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }
    uint8_t *buf = NULL;
    size_t len = 0U;
    IvoryStatus st = ivory_snap_save_buf(&buf, &len, cpu, mem, board, store, api);
    if (st != IVORY_OK) {
        return st;
    }
    FILE *fp = fopen(path, "wb");
    if (fp == NULL) {
        free(buf);
        return IVORY_ERR_IO;
    }
    bool write_ok = (fwrite(buf, 1U, len, fp) == len) && (fflush(fp) == 0);
    int close_rc = fclose(fp);
    free(buf);
    return (!write_ok || close_rc != 0) ? IVORY_ERR_IO : IVORY_OK;
}

IvoryStatus ivory_snap_load_buf(const uint8_t *data, size_t data_len,
                                IvoryCpu *cpu, IvoryMem *mem, MerlinBoard *board,
                                IvoryCheckpointStore *store,
                                const IvoryCoreApi *api) {
    if (data == NULL || cpu == NULL || mem == NULL || board == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }
    if (data_len < IVORY_SNAP_FILE_HEADER_SIZE) {
        return IVORY_ERR_BAD_FORMAT;
    }
    uint32_t magic = get_le32(&data[0]);
    uint32_t version = get_le32(&data[4]);
    uint64_t payload_size = get_le64(&data[8]);
    uint64_t expected_hash = get_le64(&data[16]);

    if (magic != IVORY_SNAP_MAGIC || version != IVORY_SNAP_VERSION_V2) {
        return IVORY_ERR_BAD_FORMAT;
    }
    if (payload_size == 0U ||
        payload_size != (uint64_t)(data_len - IVORY_SNAP_FILE_HEADER_SIZE)) {
        return IVORY_ERR_BAD_FORMAT;
    }
    uint8_t *payload = (uint8_t *)malloc((size_t)payload_size);
    if (payload == NULL) {
        return IVORY_ERR_OOM;
    }
    memcpy(payload, data + IVORY_SNAP_FILE_HEADER_SIZE, (size_t)payload_size);

    /* Validate FNV-1a checksum BEFORE parsing or mutating any guest state */
    if (fnv1a_64(payload, (size_t)payload_size) != expected_hash) {
        free(payload);
        return IVORY_ERR_BAD_CHECKSUM;
    }

    /* Pass 1: full structural validation before touching live state */
    SnapReader sr = { payload, (size_t)payload_size, 0U };
    uint32_t cpu_size = 0U, board_size = 0U;
    uint32_t ram_words = 0U, vram_words = 0U, boot_prom_words = 0U;
    uint32_t boot_comm_words = 0U, map_cache_entries = 0U;
    uint32_t io_sram_words = 0U, scsi_io_buf_words = 0U;
    uint32_t page_words = 0U, scsi_targets = 0U, reserved = 0U;

    bool valid = snap_read_u32(&sr, &cpu_size) &&
                 snap_read_u32(&sr, &board_size) &&
                 snap_read_u32(&sr, &ram_words) &&
                 snap_read_u32(&sr, &vram_words) &&
                 snap_read_u32(&sr, &boot_prom_words) &&
                 snap_read_u32(&sr, &boot_comm_words) &&
                 snap_read_u32(&sr, &map_cache_entries) &&
                 snap_read_u32(&sr, &io_sram_words) &&
                 snap_read_u32(&sr, &scsi_io_buf_words) &&
                 snap_read_u32(&sr, &page_words) &&
                 snap_read_u32(&sr, &scsi_targets) &&
                 snap_read_u32(&sr, &reserved);

    if (!valid ||
        cpu_size != (uint32_t)sizeof(IvoryCpu) ||
        board_size != (uint32_t)sizeof(MerlinBoard) ||
        ram_words > mem->ram_words ||
        vram_words > mem->vram_words ||
        boot_prom_words > mem->boot_prom_words ||
        boot_comm_words != IVORY_BOOT_COMM_AREA_WORDS ||
        map_cache_entries != IVORY_EMU_MAP_CACHE_SIZE ||
        io_sram_words != MERLIN_IO_SRAM_WORDS ||
        scsi_io_buf_words != MERLIN_SCSI_IO_BUF_WORDS ||
        page_words != IVORY_SNAP_PAGE_WORDS ||
        scsi_targets != WD33C93_MAX_TARGETS) {
        free(payload);
        return IVORY_ERR_BAD_FORMAT;
    }

    size_t body_offset = sr.pos;
    size_t fixed_body_bytes =
        sizeof(IvoryCpu) +
        sizeof(MerlinBoard) +
        sizeof(mem->boot_comm) +
        sizeof(mem->map_cache) +
        (size_t)MERLIN_IO_SRAM_WORDS * sizeof(IvoryWord) +
        (size_t)MERLIN_SCSI_IO_BUF_WORDS * sizeof(IvoryWord);

    if (!snap_read_bytes(&sr, NULL, fixed_body_bytes) ||
        !snap_validate_sparse_region(&sr, boot_prom_words) ||
        !snap_validate_sparse_region(&sr, ram_words) ||
        !snap_validate_sparse_region(&sr, vram_words)) {
        free(payload);
        return IVORY_ERR_BAD_FORMAT;
    }

    size_t overlays_offset = sr.pos;
    for (uint32_t i = 0U; i < WD33C93_MAX_TARGETS; i++) {
        uint32_t blk_count = 0U;
        if (!snap_read_u32(&sr, &blk_count)) {
            free(payload);
            return IVORY_ERR_BAD_FORMAT;
        }
        for (uint32_t b = 0U; b < blk_count; b++) {
            uint64_t lba = 0U;
            uint32_t blk_sz = 0U;
            if (!snap_read_u64(&sr, &lba) ||
                !snap_read_u32(&sr, &blk_sz) ||
                blk_sz == 0U || blk_sz > IVORY_SNAP_MAX_OVERLAY_BLK ||
                !snap_read_bytes(&sr, NULL, (size_t)blk_sz)) {
                free(payload);
                return IVORY_ERR_BAD_FORMAT;
            }
        }
    }

    size_t input_log_offset = sr.pos;
    uint64_t input_count = 0U;
    if (!snap_read_u64(&sr, &input_count)) {
        free(payload);
        return IVORY_ERR_BAD_FORMAT;
    }
    const size_t ev_disk_bytes = 24U;
    if (input_count > (sr.len - sr.pos) / ev_disk_bytes) {
        free(payload);
        return IVORY_ERR_BAD_FORMAT;
    }
    sr.pos += (size_t)input_count * ev_disk_bytes;

    size_t exp_section_offset = sr.pos;
    size_t vme_chunks_offset = 0U;
    uint32_t snap_exp_bank_count = 0U;
    {
        static const uint32_t k_exp_base_pma[IVORY_SNAP_EXP_BANKS] = {
            MERLIN_MEM_BOARD0_BASE_PMA,
            MERLIN_MEM_BOARD1_BASE_PMA,
            MERLIN_MEM_BOARD2_BASE_PMA
        };
        uint32_t sec_magic = 0U;
        if (!snap_read_u32(&sr, &sec_magic) ||
            !snap_read_u32(&sr, &snap_exp_bank_count) ||
            sec_magic != IVORY_SNAP_EBNK_MAGIC ||
            snap_exp_bank_count > IVORY_SNAP_EXP_BANKS) {
            free(payload);
            return IVORY_ERR_BAD_FORMAT;
        }
        for (uint32_t i = 0U; i < snap_exp_bank_count; i++) {
            uint32_t base_pma = 0U;
            uint32_t b_words = 0U;
            uint32_t live_words = (mem->banks != NULL) ? mem->banks->bank[1U + i].word_count : 0U;
            if (!snap_read_u32(&sr, &base_pma) ||
                !snap_read_u32(&sr, &b_words) ||
                base_pma != k_exp_base_pma[i] ||
                b_words > live_words ||
                !snap_validate_sparse_region(&sr, b_words)) {
                free(payload);
                return IVORY_ERR_BAD_FORMAT;
            }
        }

        /* Forward-compatible optional trailing tagged chunks ("VME0", "ESDI", "XIO0", "SEXT", ...) */
        vme_chunks_offset = sr.pos;
        while (sr.pos < sr.len) {
            uint32_t chunk_tag = 0U;
            uint32_t chunk_len = 0U;
            if (!snap_read_u32(&sr, &chunk_tag) ||
                !snap_read_u32(&sr, &chunk_len) ||
                (size_t)chunk_len > (sr.len - sr.pos)) {
                free(payload);
                return IVORY_ERR_BAD_FORMAT;
            }
            const uint8_t *cdata = sr.data + sr.pos;
            if (chunk_tag == SNAP_CHUNK_VME_MAGIC && chunk_len >= 4U) {
                uint32_t tag_kind = get_le32(cdata);
                if (tag_kind == (uint32_t)VME_CARD_FRAMETHROWER &&
                    api != NULL && api->vme_framethrower_validate != NULL) {
                    char ft_err[256];
                    IvoryStatus vst = api->vme_framethrower_validate(
                        board, cdata + 4U, (size_t)chunk_len - 4U, ft_err, sizeof(ft_err));
                    if (vst != IVORY_OK) {
                        if (ft_err[0] != '\0') {
                            fprintf(stderr, "[snapshot] Pass-1 FrameThrower validation failed: %s\n",
                                    ft_err);
                        }
                        free(payload);
                        return vst;
                    }
                }
            }
            sr.pos += (size_t)chunk_len;
        }
    }

    if (sr.pos != sr.len) {
        free(payload);
        return IVORY_ERR_BAD_FORMAT;
    }

    /* Pre-allocate restored input_log buffer before mutating guest state */
    IvoryInputEvent *new_log = NULL;
    if (store != NULL && input_count > 0U) {
        new_log = (IvoryInputEvent *)malloc((size_t)input_count * sizeof(IvoryInputEvent));
        if (new_log == NULL) {
            free(payload);
            return IVORY_ERR_OOM;
        }
        SnapReader ev_sr = { payload, (size_t)payload_size, input_log_offset + 8U };
        for (uint64_t i = 0U; i < input_count; i++) {
            uint32_t kind = 0U, arg0 = 0U, arg1 = 0U, arg2 = 0U;
            (void)snap_read_u64(&ev_sr, &new_log[i].instr_count);
            (void)snap_read_u32(&ev_sr, &kind);
            (void)snap_read_u32(&ev_sr, &arg0);
            (void)snap_read_u32(&ev_sr, &arg1);
            (void)snap_read_u32(&ev_sr, &arg2);
            new_log[i].kind = (IvoryInputEventKind)kind;
            new_log[i].arg0 = (int32_t)arg0;
            new_log[i].arg1 = (int32_t)arg1;
            new_log[i].arg2 = arg2;
        }
    }

    /* Pass 2: commit validated payload into live state */
    sr.pos = body_offset;
    IvoryCpu *cpu_tmp = (IvoryCpu *)malloc(sizeof(IvoryCpu));
    MerlinBoard *board_tmp = (MerlinBoard *)malloc(sizeof(MerlinBoard));
    if (cpu_tmp == NULL || board_tmp == NULL) {
        free(cpu_tmp);
        free(board_tmp);
        free(new_log);
        free(payload);
        return IVORY_ERR_OOM;
    }

    (void)snap_read_bytes(&sr, cpu_tmp, sizeof(IvoryCpu));
    (void)snap_read_bytes(&sr, board_tmp, sizeof(MerlinBoard));
    (void)snap_read_bytes(&sr, mem->boot_comm, sizeof(mem->boot_comm));
    (void)snap_read_bytes(&sr, mem->map_cache, sizeof(mem->map_cache));
    if (mem->io_sram != NULL) {
        (void)snap_read_bytes(&sr, mem->io_sram,
                              (size_t)MERLIN_IO_SRAM_WORDS * sizeof(IvoryWord));
    } else {
        sr.pos += (size_t)MERLIN_IO_SRAM_WORDS * sizeof(IvoryWord);
    }
    if (mem->scsi_io_buf != NULL) {
        (void)snap_read_bytes(&sr, mem->scsi_io_buf,
                              (size_t)MERLIN_SCSI_IO_BUF_WORDS * sizeof(IvoryWord));
    } else {
        sr.pos += (size_t)MERLIN_SCSI_IO_BUF_WORDS * sizeof(IvoryWord);
    }

    snap_apply_sparse_region(&sr, mem->boot_prom, mem->boot_prom_words, false, NULL, 0U);
    snap_apply_sparse_region(&sr, mem->ram, mem->ram_words, true, NULL, 0U);
    snap_apply_sparse_region(&sr, mem->vram, mem->vram_words, false, NULL, 0U);

    /* Sparse-zero all live expansion banks & clear their dirty bitmaps, then apply v2 pages */
    if (mem->banks != NULL) {
        for (uint32_t b = 1U; b < IVORY_MERLIN_NUM_MEM_BANKS; b++) {
            IvoryMemBank *bank = &mem->banks->bank[b];
            if (bank->dirty_bitmap != NULL && bank->dirty_bm_words > 0U) {
                memset(bank->dirty_bitmap, 0, (size_t)bank->dirty_bm_words * sizeof(uint64_t));
            }
            if ((b - 1U) >= snap_exp_bank_count &&
                bank->words != NULL && bank->word_count > 0U) {
                emu_sparse_zero(bank->words, (size_t)bank->word_count * sizeof(IvoryWord));
            }
        }
    }
    if (snap_exp_bank_count > 0U) {
        sr.pos = exp_section_offset + 8U; /* skip EBNK magic + bank count */
        for (uint32_t i = 0U; i < snap_exp_bank_count; i++) {
            (void)snap_read_bytes(&sr, NULL, 8U); /* base_pma + word_count validated in Pass 1 */
            IvoryMemBank *bank = (mem->banks != NULL) ? &mem->banks->bank[1U + i] : NULL;
            if (bank != NULL && bank->words != NULL && bank->word_count > 0U) {
                snap_apply_sparse_region(&sr, bank->words, bank->word_count, true,
                                         bank->dirty_bitmap, bank->dirty_bm_words);
            } else {
                snap_apply_sparse_region(&sr, NULL, 0U, false, NULL, 0U);
            }
        }
    }

    restore_cpu_preserving_handles(cpu, cpu_tmp);
    restore_board_preserving_handles(board, board_tmp);
    free(cpu_tmp);
    free(board_tmp);

    /* Import per-target SCSI overlays for attached overlay targets */
    sr.pos = overlays_offset;
    IvoryStatus overlay_status = IVORY_OK;
    for (uint32_t i = 0U; i < WD33C93_MAX_TARGETS; i++) {
        uint32_t blk_count = 0U;
        (void)snap_read_u32(&sr, &blk_count);

        ScsiOverlayBlock *blocks = NULL;
        if (blk_count > 0U) {
            blocks = (ScsiOverlayBlock *)calloc((size_t)blk_count, sizeof(ScsiOverlayBlock));
            if (blocks == NULL) {
                overlay_status = IVORY_ERR_OOM;
                break;
            }
        }

        for (uint32_t b = 0U; b < blk_count; b++) {
            uint64_t lba = 0U;
            uint32_t blk_sz = 0U;
            (void)snap_read_u64(&sr, &lba);
            (void)snap_read_u32(&sr, &blk_sz);
            blocks[b].lba = lba;
            blocks[b].block_size = blk_sz;
            blocks[b].data = (uint8_t *)(payload + sr.pos); /* borrowed slice from payload */
            sr.pos += (size_t)blk_sz;
        }

        const ScsiDiskTarget *t = &board->scsi.targets[i];
        if (t->attached && t->overlay_enabled &&
            api != NULL && api->scsi_wd33c93_import_overlay != NULL) {
            IvoryStatus st = api->scsi_wd33c93_import_overlay(&board->scsi, (uint8_t)i,
                                                              blocks, blk_count);
            if (st != IVORY_OK && overlay_status == IVORY_OK) {
                overlay_status = st;
            }
        }
        free(blocks);
    }

    /* Restore optional VME0 & heap peripheral state chunks */
    bool saw_esdi = false;
    bool saw_xio = false;
    bool saw_sext = false;
    if (vme_chunks_offset > 0U && api != NULL) {
        SnapReader vsr = { payload, (size_t)payload_size, vme_chunks_offset };
        while (vsr.pos < vsr.len) {
            uint32_t chunk_tag = 0U;
            uint32_t chunk_len = 0U;
            if (!snap_read_u32(&vsr, &chunk_tag) ||
                !snap_read_u32(&vsr, &chunk_len) ||
                (size_t)chunk_len > (vsr.len - vsr.pos)) {
                break;
            }
            const uint8_t *cdata = vsr.data + vsr.pos;
            if (chunk_tag == SNAP_CHUNK_VME_MAGIC && chunk_len >= 4U) {
                uint32_t tag_kind = get_le32(cdata);
                IvoryStatus vst = IVORY_OK;
                if (tag_kind == (uint32_t)VME_CARD_FRAMETHROWER &&
                    api->vme_framethrower_deserialize != NULL) {
                    vst = api->vme_framethrower_deserialize(board, cdata + 4U,
                                                            (size_t)chunk_len - 4U);
                } else if (tag_kind == (uint32_t)VME_CARD_IVPV &&
                           api->vme_ivpv_load_state != NULL) {
                    vst = api->vme_ivpv_load_state(board, cdata + 4U,
                                                   (size_t)chunk_len - 4U);
                } else if (tag_kind == (uint32_t)VME_CARD_IVFB &&
                           api->vme_ivfb_load_state != NULL) {
                    vst = api->vme_ivfb_load_state(board, cdata + 4U,
                                                   (size_t)chunk_len - 4U);
                }
                if (vst != IVORY_OK && overlay_status == IVORY_OK) {
                    overlay_status = vst;
                }
            } else if (chunk_tag == SNAP_CHUNK_ESDI_MAGIC && chunk_len > 0U &&
                       api->merlin_esdi_load_state != NULL) {
                saw_esdi = true;
                IvoryStatus est = api->merlin_esdi_load_state(board, cdata, (size_t)chunk_len);
                if (est != IVORY_OK && overlay_status == IVORY_OK) {
                    overlay_status = est;
                }
            } else if (chunk_tag == SNAP_CHUNK_XIO_MAGIC && chunk_len > 0U &&
                       api->merlin_extra_io_load_state != NULL) {
                saw_xio = true;
                IvoryStatus xst = api->merlin_extra_io_load_state(board, cdata, (size_t)chunk_len);
                if (xst != IVORY_OK && overlay_status == IVORY_OK) {
                    overlay_status = xst;
                }
            } else if (chunk_tag == SNAP_CHUNK_SEXT_MAGIC && chunk_len > 0U &&
                       api->console_hw_load_ext_state != NULL) {
                saw_sext = true;
                IvoryStatus sst = api->console_hw_load_ext_state(board, cdata, (size_t)chunk_len);
                if (sst != IVORY_OK && overlay_status == IVORY_OK) {
                    overlay_status = sst;
                }
            }
            vsr.pos += (size_t)chunk_len;
        }
    }
    if (api != NULL) {
        if (!saw_esdi && api->merlin_esdi_load_state != NULL) {
            (void)api->merlin_esdi_load_state(board, NULL, 0U);
        }
        if (!saw_xio && api->merlin_extra_io_load_state != NULL) {
            (void)api->merlin_extra_io_load_state(board, NULL, 0U);
        }
        if (!saw_sext && api->console_hw_load_ext_state != NULL) {
            (void)api->console_hw_load_ext_state(board, NULL, 0U);
        }
    }

    if (api != NULL && api->ivory_mem_invalidate_map_cache != NULL) {
        api->ivory_mem_invalidate_map_cache(mem);
    } else {
        memset(mem->map_cache, 0, sizeof(mem->map_cache));
        mem->map_epoch++;
    }
    if (api != NULL && api->merlin_refresh_irq_cache != NULL) {
        api->merlin_refresh_irq_cache(board);
    }

    if (api != NULL && api->ivory_mem_watch_clear_hit != NULL) {
        api->ivory_mem_watch_clear_hit(mem);
    } else {
        mem->watch_hit = false;
    }

    /* Mark RAM & VRAM dirty so subsequent COW checkpoints capture loaded state */
    if (api != NULL && api->ivory_mem_mark_ram_dirty != NULL) {
        api->ivory_mem_mark_ram_dirty(mem, 0U, mem->ram_words);
    } else {
        mark_all_dirty_inline(mem->ram_dirty_bitmap, mem->ram_dirty_words,
                              page_count_for_words(mem->ram_words));
    }
    mark_all_dirty_inline(mem->vram_dirty_bitmap, mem->vram_dirty_words,
                          page_count_for_words(mem->vram_words));
    if (api != NULL && api->vme_framethrower_ckpt_mark_all_dirty != NULL) {
        api->vme_framethrower_ckpt_mark_all_dirty(board);
    }

    /* Sync/reset checkpoint head pages & restore input log */
    if (store != NULL) {
        for (uint32_t p = 0U; p < store->ram_page_count; p++) {
            snap_page_release(store->head_ram_pages[p]);
            store->head_ram_pages[p] = NULL;
        }
        for (uint32_t p = 0U; p < store->vram_page_count; p++) {
            snap_page_release(store->head_vram_pages[p]);
            store->head_vram_pages[p] = NULL;
        }
        exp_map_destroy(store->head_exp_pages);
        store->head_exp_pages = NULL;
        for (uint32_t p = 0U; p < store->ft_page_count; p++) {
            byte_page_release(store->head_ft_pages[p]);
            store->head_ft_pages[p] = NULL;
        }

        free(store->input_log);
        store->input_log = new_log;
        store->input_count = (size_t)input_count;
        store->input_cap = (size_t)input_count;
        new_log = NULL;

        if (store->auto_interval > 0U) {
            store->next_auto_instr = cpu->instr_count + store->auto_interval;
        }
    }

    free(new_log);
    free(payload);
    return overlay_status;
}

IvoryStatus ivory_snap_load_file(const char *path, IvoryCpu *cpu,
                                 IvoryMem *mem, MerlinBoard *board,
                                 IvoryCheckpointStore *store,
                                 const IvoryCoreApi *api) {
    if (path == NULL || cpu == NULL || mem == NULL || board == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        return IVORY_ERR_IO;
    }
    if (emu_fseek64(fp, 0U, SEEK_END) != 0) {
        fclose(fp);
        return IVORY_ERR_IO;
    }
    int64_t file_sz = emu_ftell64(fp);
    if (file_sz < (int64_t)IVORY_SNAP_FILE_HEADER_SIZE || emu_fseek64(fp, 0U, SEEK_SET) != 0) {
        fclose(fp);
        return (file_sz < 0) ? IVORY_ERR_IO : IVORY_ERR_BAD_FORMAT;
    }
    if ((uint64_t)file_sz > (uint64_t)SIZE_MAX) {
        fclose(fp);
        return IVORY_ERR_BAD_FORMAT;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)file_sz);
    if (buf == NULL) {
        fclose(fp);
        return IVORY_ERR_OOM;
    }
    if (fread(buf, 1U, (size_t)file_sz, fp) != (size_t)file_sz) {
        free(buf);
        fclose(fp);
        return IVORY_ERR_IO;
    }
    fclose(fp);
    IvoryStatus st = ivory_snap_load_buf(buf, (size_t)file_sz, cpu, mem, board, store, api);
    free(buf);
    return st;
}
