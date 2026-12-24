/*
 * SPDX-License-Identifier: MIT
 *
 * test_vme_ivpv.c — Comprehensive Unit Test Suite for IVPV (Waves 1B–3),
 *                   Host RPC / Sandboxed HOST: DMA / Sidecar Proxy, and
 *                   Decoupled IVFB Linear Color Framebuffer Card
 *
 * Covers:
 *   1. IVPV Wave 1B Idle Yield, CPU early slice exit, atomic host mono & wall clock
 *   2. IVPV Wave 2 Multi-Head uncaptured absolute mouse (screen_id 0..4), wheel
 *      clear-on-read, VME IRQ4 + IACK vector readback (incl. 0x5F rejection)
 *   3. IVPV Wave 3 Bidirectional RPC rings (wraparound, raw PMA & non-contiguous
 *      multi-page VMA translation), GetHostInfo, GetHostTime, inline & deferred
 *      Main-Thread Clipboard (RPC + MMIO), Host -> Guest PV-GUEST-CONTROL Ping
 *   4. Zero-copy HOST: DMA filesystem (RAW/BIN16/LISP_TEXT/LISP_CHARS exactness,
 *      sorted paginated FsListDir, rename/delete/mkdir) & strict path-traversal /
 *      symlink-escape sandbox rejection
 *   5. External RPC Sidecar Proxy (TCP + POSIX AF_UNIX): module registration,
 *      Guest -> Sidecar RPC, Sidecar -> Guest RPC, clean disconnect returning
 *      PV_RPC_ERR_MODULE_UNAVAILABLE
 *   6. Decoupled IVFB Linear Color Card: 8-bpp CLUT, 32-bpp truecolor, 32x32
 *      ARGB32 hardware cursor sprite with hotspot & alpha blend, multi-head
 *      VmeDisplayInfo scanout, and VME0 snapshot save/load round-trips
 */

#include "emu_os.h"
#include "emu_ipc.h"
#include "ivory_framethrower.h"
#include "ivory_pv_host.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#  include <direct.h>
#else
#  include <sys/stat.h>
#  include <unistd.h>
#endif

/* ========================================================================== *
 * Local VME, Wire & Test Helpers                                             *
 * ========================================================================== */

static inline void t_put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static inline uint32_t t_get_le32(const uint8_t *p) {
    return ((uint32_t)p[0]) |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint32_t io_read32(MerlinBoard *board, uint32_t pma) {
    IvoryWord w = {0};
    assert(merlin_io_read(board, pma, &w) == IVORY_OK);
    assert(w.q.data_type == DTP_FIXNUM);
    return w.q.pointer;
}

static void io_write32(MerlinBoard *board, uint32_t pma, uint32_t val) {
    assert(merlin_io_write(board, pma,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val)) == IVORY_OK);
}

static uint32_t make_polled_am(uint8_t size, bool ia_data, bool mwb) {
    uint32_t siz = (size == 4U) ? 0U : ((uint32_t)size & 3U);
    return (siz << 14) | (ia_data ? (1U << 13) : 0U) | (mwb ? (1U << 12) : 0U);
}

static uint32_t vme_direct_pma(uint32_t vme_addr, uint32_t shuffle_mode) {
    return MERLIN_VME_DIRECT_BASE_PMA |
           ((shuffle_mode & 3U) << 28) |
           ((vme_addr & UINT32_C(0x3FFFFFFF)) >> 2);
}

static uint32_t direct_read32(IvoryMem *mem, uint32_t vme_addr, uint32_t shuffle_mode) {
    IvoryWord w = {0};
    assert(ivory_mem_raw_read_pma(mem, vme_direct_pma(vme_addr, shuffle_mode), &w) == IVORY_OK);
    assert(w.q.data_type == DTP_FIXNUM);
    return w.q.pointer;
}

static void direct_write32(IvoryMem *mem, uint32_t vme_addr, uint32_t shuffle_mode, uint32_t val) {
    assert(ivory_mem_raw_write_pma(mem, vme_direct_pma(vme_addr, shuffle_mode),
                                   ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val)) == IVORY_OK);
}

static IvoryWord pack_pair(IvoryCdrCode seq, uint32_t even_hw, uint32_t odd_hw) {
    IvoryWord w;
    w.raw = ((uint64_t)(seq & 3U) << 38) |
            (UINT64_C(0x30) << 32) |
            ((uint64_t)(odd_hw & 0x3FFFFU) << 18) |
            (uint64_t)(even_hw & 0x3FFFFU);
    return w;
}

static uint32_t hw_enc(uint8_t op, uint8_t mode, uint8_t off) {
    return ((uint32_t)op << 10) | ((uint32_t)(mode & 3U) << 8) | (uint32_t)off;
}

static void t_mkdir(const char *path) {
#if defined(_WIN32)
    (void)_mkdir(path);
#else
    (void)mkdir(path, 0755);
#endif
}

static void t_rmdir(const char *path) {
#if defined(_WIN32)
    (void)_rmdir(path);
#else
    (void)rmdir(path);
#endif
}

/* ========================================================================== *
 * Test Harness Context (Mock VMA Page Table, Clipboard & Callbacks)          *
 * ========================================================================== */

#define TEST_RAM_WORDS       65536U /* 256 pages of 256 words */
#define TEST_VMA_BASE        UINT32_C(0x20000000)
#define TEST_VMA_PAGES       64U

typedef struct TestPvEnv {
    MerlinBoard *board;
    IvoryMem    *mem;
    PvRpcHost   *rpc_host;

    /* Non-contiguous VMA -> PMA page mapping (TEST_VMA_BASE + p*256 -> page_pma[p]) */
    uint32_t     page_pma[TEST_VMA_PAGES];
    bool         use_vma;

    /* Mock clipboard & diagnostic counters */
    char         clipboard[4096];
    size_t       clipboard_len;
    uint32_t     wake_count;
    uint32_t     dirty_calls;
    uint32_t     ctrl_changes;
    uint32_t     last_ctrl;

    /* Mock wall-clock for deterministic register test */
    uint64_t     mock_mono_us;
    uint64_t     mock_wall_sec;
    uint32_t     mock_wall_nsec;
    int32_t      mock_wall_tz_min;

    /* Host->Guest reply capture */
    bool         h2g_got_reply;
    uint32_t     h2g_reply_call_id;
    uint32_t     h2g_reply_status;
    uint8_t      h2g_reply_payload[1024];
    uint32_t     h2g_reply_len;
} TestPvEnv;

static bool env_resolve_vma(void *ctx, uint32_t vma, uint32_t *out_pma) {
    TestPvEnv *e = (TestPvEnv *)ctx;
    if (vma >= TEST_VMA_BASE) {
        uint32_t off  = vma - TEST_VMA_BASE;
        uint32_t page = off >> IVORY_PAGE_OFFSET_BITS;
        uint32_t in_p = off & (IVORY_PAGE_SIZE_WORDS - 1U);
        if (page < TEST_VMA_PAGES) {
            *out_pma = e->page_pma[page] + in_p;
            return true;
        }
    }
    if (((vma >> 27) & 0x1FU) == IVORY_WIRED_VMA_EQUALS_PMA_ZONE) {
        *out_pma = vma & IVORY_VMA_EQUALS_PMA_MASK;
        return true;
    }
    return false;
}

static bool env_raw_read_pma(void *ctx, uint32_t pma, IvoryWord *out) {
    TestPvEnv *e = (TestPvEnv *)ctx;
    return ivory_mem_raw_read_pma(e->mem, pma, out) == IVORY_OK;
}

static bool env_raw_write_pma(void *ctx, uint32_t pma, IvoryWord val) {
    TestPvEnv *e = (TestPvEnv *)ctx;
    return ivory_mem_raw_write_pma(e->mem, pma, val) == IVORY_OK;
}

static void env_mark_ram_dirty(void *ctx, uint32_t pma_start, uint32_t word_count) {
    TestPvEnv *e = (TestPvEnv *)ctx;
    e->dirty_calls++;
    ivory_mem_mark_ram_dirty(e->mem, pma_start, word_count);
}

static void env_raise_pv_irq(void *ctx, uint32_t irq_bits) {
    TestPvEnv *e = (TestPvEnv *)ctx;
    vme_ivpv_raise_irq(e->board, irq_bits);
}

static void env_set_rpc_status(void *ctx, uint32_t status_bits) {
    TestPvEnv *e = (TestPvEnv *)ctx;
    vme_ivpv_set_rpc_status(e->board, status_bits);
}

static void env_complete_clip_op(void *ctx, uint32_t actual_len, bool ok, bool bump_seq) {
    TestPvEnv *e = (TestPvEnv *)ctx;
    vme_ivpv_complete_clip_op(e->board, actual_len, ok, bump_seq);
}

static void env_wake_emu(void *ctx) {
    TestPvEnv *e = (TestPvEnv *)ctx;
    e->wake_count++;
}

static bool env_get_clipboard(void *ctx, char *buf, size_t cap, size_t *out_len) {
    TestPvEnv *e = (TestPvEnv *)ctx;
    size_t n = (e->clipboard_len < cap) ? e->clipboard_len : cap;
    if (n > 0U) {
        memcpy(buf, e->clipboard, n);
    }
    *out_len = n;
    return true;
}

static bool env_set_clipboard(void *ctx, const char *utf8, size_t len) {
    TestPvEnv *e = (TestPvEnv *)ctx;
    if (len >= sizeof(e->clipboard)) {
        len = sizeof(e->clipboard) - 1U;
    }
    if (len > 0U) {
        memcpy(e->clipboard, utf8, len);
    }
    e->clipboard[len] = '\0';
    e->clipboard_len = len;
    return true;
}

static void env_h2g_reply_cb(void *user_ctx, uint32_t call_id, uint32_t status,
                             const uint8_t *payload, uint32_t payload_len) {
    TestPvEnv *e = (TestPvEnv *)user_ctx;
    e->h2g_got_reply     = true;
    e->h2g_reply_call_id = call_id;
    e->h2g_reply_status  = status;
    e->h2g_reply_len     = (payload_len < sizeof(e->h2g_reply_payload))
                               ? payload_len
                               : (uint32_t)sizeof(e->h2g_reply_payload);
    if (e->h2g_reply_len > 0U && payload != NULL) {
        memcpy(e->h2g_reply_payload, payload, e->h2g_reply_len);
    }
}

/* Guest-side helpers writing/reading through either raw PMA or non-contiguous VMA */
static void guest_w32(TestPvEnv *e, uint32_t addr, uint32_t val) {
    uint32_t pma = addr;
    if (e->use_vma) {
        assert(env_resolve_vma(e, addr, &pma));
    }
    assert(pma < e->mem->ram_words);
    e->mem->ram[pma] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val);
}

static uint32_t guest_r32(TestPvEnv *e, uint32_t addr) {
    uint32_t pma = addr;
    if (e->use_vma) {
        assert(env_resolve_vma(e, addr, &pma));
    }
    assert(pma < e->mem->ram_words);
    return e->mem->ram[pma].q.pointer;
}

static void guest_write_bytes(TestPvEnv *e, uint32_t addr, const uint8_t *src, uint32_t len) {
    uint32_t nwords = (len + 3U) >> 2;
    for (uint32_t w = 0U; w < nwords; w++) {
        uint32_t v = 0U;
        for (uint32_t b = 0U; b < 4U && w * 4U + b < len; b++) {
            v |= ((uint32_t)src[w * 4U + b]) << (b * 8U);
        }
        guest_w32(e, addr + w, v);
    }
}

static void guest_read_bytes(TestPvEnv *e, uint32_t addr, uint8_t *dst, uint32_t len) {
    uint32_t nwords = (len + 3U) >> 2;
    for (uint32_t w = 0U; w < nwords; w++) {
        uint32_t v = guest_r32(e, addr + w);
        for (uint32_t b = 0U; b < 4U && w * 4U + b < len; b++) {
            dst[w * 4U + b] = (uint8_t)((v >> (b * 8U)) & 0xFFU);
        }
    }
}

/* Simple wire append helpers for tests */
typedef struct TWire {
    uint8_t  buf[2048];
    uint32_t len;
} TWire;

static void tw_u32(TWire *w, uint32_t v) {
    assert(w->len + 4U <= sizeof(w->buf));
    t_put_le32(w->buf + w->len, v);
    w->len += 4U;
}

static void tw_str(TWire *w, const char *s) {
    uint32_t slen = (uint32_t)strlen(s);
    uint32_t pad  = (slen + 3U) & ~3U;
    assert(w->len + 4U + pad <= sizeof(w->buf));
    tw_u32(w, slen);
    memcpy(w->buf + w->len, s, slen);
    for (uint32_t i = slen; i < pad; i++) {
        w->buf[w->len + i] = 0U;
    }
    w->len += pad;
}

typedef struct TChanLayout {
    uint32_t hdr_addr;
    uint32_t g2h_call_q;
    uint32_t h2g_reply_q;
    uint32_t h2g_call_q;
    uint32_t g2h_reply_q;
    uint32_t pool_base;
    uint32_t buf_words;
    uint32_t pool_count;
    uint32_t h2g_start;
    uint32_t dma_buf_addr;
} TChanLayout;

static void init_guest_channel(TestPvEnv *e, TChanLayout *L, bool use_vma, uint32_t ring_cap) {
    e->use_vma = use_vma;
    /* Map virtual pages in scrambled non-contiguous physical order! */
    for (uint32_t p = 0U; p < TEST_VMA_PAGES; p++) {
        uint32_t phys_page = 16U + (TEST_VMA_PAGES - 1U - p) * 2U;
        e->page_pma[p] = phys_page * IVORY_PAGE_SIZE_WORDS;
    }

    uint32_t base   = use_vma ? TEST_VMA_BASE : UINT32_C(0x00001000);
    L->hdr_addr     = base + 0U;
    L->g2h_call_q   = base + 32U;
    L->h2g_reply_q  = base + 128U;
    L->h2g_call_q   = base + 224U;
    L->g2h_reply_q  = base + 320U; /* crosses page boundary at +256! */
    L->pool_base    = base + 512U;
    L->buf_words    = 256U;
    L->pool_count   = 16U;
    L->h2g_start    = 8U;
    L->dma_buf_addr = base + 512U + 16U * 256U; /* starts at +4608, spans multiple pages */

    guest_w32(e, L->hdr_addr + PV_RPC_HDR_MAGIC,          PV_RPC_CHAN_MAGIC);
    guest_w32(e, L->hdr_addr + PV_RPC_HDR_VERSION,        PV_RPC_CHAN_VERSION);
    guest_w32(e, L->hdr_addr + PV_RPC_HDR_G2H_CALL_Q,     L->g2h_call_q);
    guest_w32(e, L->hdr_addr + PV_RPC_HDR_H2G_REPLY_Q,    L->h2g_reply_q);
    guest_w32(e, L->hdr_addr + PV_RPC_HDR_H2G_CALL_Q,     L->h2g_call_q);
    guest_w32(e, L->hdr_addr + PV_RPC_HDR_G2H_REPLY_Q,    L->g2h_reply_q);
    guest_w32(e, L->hdr_addr + PV_RPC_HDR_POOL_BASE,      L->pool_base);
    guest_w32(e, L->hdr_addr + PV_RPC_HDR_POOL_BUF_WORDS, L->buf_words);
    guest_w32(e, L->hdr_addr + PV_RPC_HDR_POOL_COUNT,     L->pool_count);
    guest_w32(e, L->hdr_addr + PV_RPC_HDR_H2G_POOL_START, L->h2g_start);
    guest_w32(e, L->hdr_addr + PV_RPC_HDR_ADDR_MODE,      use_vma ? 1U : 0U);

    uint32_t qs[4] = { L->g2h_call_q, L->h2g_reply_q, L->h2g_call_q, L->g2h_reply_q };
    for (int i = 0; i < 4; i++) {
        guest_w32(e, qs[i] + PV_RPC_RING_CAPACITY,   ring_cap);
        guest_w32(e, qs[i] + PV_RPC_RING_PUT_INDEX,  0U);
        guest_w32(e, qs[i] + PV_RPC_RING_TAKE_INDEX, 0U);
        guest_w32(e, qs[i] + PV_RPC_RING_FLAGS,      0U);
    }

    uint32_t ctrl = PV_CTRL_ENABLE | PV_CTRL_RPC_EN | PV_CTRL_IRQ_EN |
                    (use_vma ? PV_CTRL_RPC_VMA_MODE : 0U);
    direct_write32(e->mem, VME_IVPV_DEFAULT_BASE + PV_REG_CTRL, VME_SHUFFLE_NONE, ctrl);
    direct_write32(e->mem, VME_IVPV_DEFAULT_BASE + PV_REG_IRQ_MASK, VME_SHUFFLE_NONE, PV_IRQ_MASK_ALL);
    direct_write32(e->mem, VME_IVPV_DEFAULT_BASE + PV_REG_RPC_CHAN_PMA, VME_SHUFFLE_NONE, L->hdr_addr);

    uint32_t st = direct_read32(e->mem, VME_IVPV_DEFAULT_BASE + PV_REG_RPC_STATUS, VME_SHUFFLE_NONE);
    assert((st & PV_RPC_STATUS_HOST_READY) != 0U);
    assert((st & PV_RPC_STATUS_CHAN_VALID) != 0U);
    assert(((st >> PV_RPC_STATUS_VER_SHIFT) & 0xFFU) == PV_RPC_PROTO_VERSION);
}

static void guest_push_call(TestPvEnv *e, const TChanLayout *L, uint32_t buf_idx,
                            uint32_t call_id, uint32_t mod_id, uint32_t proc_id,
                            const uint8_t *payload, uint32_t payload_len) {
    uint32_t paddr = L->pool_base + buf_idx * L->buf_words;
    guest_w32(e, paddr + PV_RPC_PKT_MSG_TYPE,      PV_RPC_MSG_CALL);
    guest_w32(e, paddr + PV_RPC_PKT_CALL_ID,       call_id);
    guest_w32(e, paddr + PV_RPC_PKT_MODULE_ID,     mod_id);
    guest_w32(e, paddr + PV_RPC_PKT_PROC_ID,       proc_id);
    guest_w32(e, paddr + PV_RPC_PKT_STATUS,        0U);
    guest_w32(e, paddr + PV_RPC_PKT_PAYLOAD_BYTES, payload_len);
    guest_w32(e, paddr + PV_RPC_PKT_FLAGS,         0U);
    guest_w32(e, paddr + PV_RPC_PKT_RESERVED,      0U);
    if (payload_len > 0U && payload != NULL) {
        guest_write_bytes(e, paddr + PV_RPC_PKT_PAYLOAD_WORDS, payload, payload_len);
    }

    uint32_t cap = guest_r32(e, L->g2h_call_q + PV_RPC_RING_CAPACITY);
    uint32_t put = guest_r32(e, L->g2h_call_q + PV_RPC_RING_PUT_INDEX);
    guest_w32(e, L->g2h_call_q + PV_RPC_RING_SLOTS + put, buf_idx);
    guest_w32(e, L->g2h_call_q + PV_RPC_RING_PUT_INDEX, (put + 1U) % cap);

    direct_write32(e->mem, VME_IVPV_DEFAULT_BASE + PV_REG_RPC_DOORBELL,
                   VME_SHUFFLE_NONE, PV_RPC_DB_G2H_TX);
}

static bool guest_pop_reply(TestPvEnv *e, const TChanLayout *L,
                            uint32_t *out_call_id, uint32_t *out_status,
                            uint8_t *out_payload, uint32_t *out_len) {
    uint32_t cap  = guest_r32(e, L->h2g_reply_q + PV_RPC_RING_CAPACITY);
    uint32_t put  = guest_r32(e, L->h2g_reply_q + PV_RPC_RING_PUT_INDEX);
    uint32_t take = guest_r32(e, L->h2g_reply_q + PV_RPC_RING_TAKE_INDEX);
    if (put == take) {
        return false;
    }
    uint32_t buf_idx = guest_r32(e, L->h2g_reply_q + PV_RPC_RING_SLOTS + take);
    guest_w32(e, L->h2g_reply_q + PV_RPC_RING_TAKE_INDEX, (take + 1U) % cap);

    uint32_t paddr = L->pool_base + buf_idx * L->buf_words;
    assert(guest_r32(e, paddr + PV_RPC_PKT_MSG_TYPE) == PV_RPC_MSG_REPLY);
    if (out_call_id != NULL) {
        *out_call_id = guest_r32(e, paddr + PV_RPC_PKT_CALL_ID);
    }
    if (out_status != NULL) {
        *out_status = guest_r32(e, paddr + PV_RPC_PKT_STATUS);
    }
    uint32_t plen = guest_r32(e, paddr + PV_RPC_PKT_PAYLOAD_BYTES);
    if (out_len != NULL) {
        *out_len = plen;
    }
    if (plen > 0U && out_payload != NULL) {
        guest_read_bytes(e, paddr + PV_RPC_PKT_PAYLOAD_WORDS, out_payload, plen);
    }
    return true;
}

static void setup_env(TestPvEnv *e, const char *fs_root, const char *sidecar_listen,
                      bool main_thread_clip) {
    memset(e, 0, sizeof(*e));
    e->board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    e->mem   = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
    assert(e->board != NULL && e->mem != NULL);
    merlin_init(e->board, true);
    assert(ivory_mem_init(e->mem, TEST_RAM_WORDS, e->board) == IVORY_OK);
    assert(vme_ivpv_attach(e->board, VME_IVPV_DEFAULT_BASE, NULL) == IVORY_OK);
    io_write32(e->board, MERLIN_VME_DIRECT_AM_PMA, VME_IVPV_DEFAULT_BASE >> 30);

    PvRpcHostConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.mem                        = e->mem;
    cfg.host_fs_root               = fs_root;
    cfg.sidecar_listen             = sidecar_listen;
    cfg.clipboard_main_thread_only = main_thread_clip;
    cfg.cb.ctx                     = e;
    cfg.cb.resolve_vma             = env_resolve_vma;
    cfg.cb.raw_read_pma            = env_raw_read_pma;
    cfg.cb.raw_write_pma           = env_raw_write_pma;
    cfg.cb.mark_ram_dirty          = env_mark_ram_dirty;
    cfg.cb.raise_pv_irq            = env_raise_pv_irq;
    cfg.cb.set_rpc_status          = env_set_rpc_status;
    cfg.cb.complete_clip_op        = env_complete_clip_op;
    cfg.cb.wake_emu                = env_wake_emu;
    cfg.cb.get_clipboard           = env_get_clipboard;
    cfg.cb.set_clipboard           = env_set_clipboard;

    char err[256] = "";
    e->rpc_host = pv_rpc_host_create(&cfg, err, sizeof(err));
    if (e->rpc_host == NULL) {
        fprintf(stderr, "pv_rpc_host_create failed: %s\n", err);
    }
    assert(e->rpc_host != NULL);

    IvpvHostCallbacks icb;
    pv_rpc_host_fill_ivpv_callbacks(e->rpc_host, &icb);
    vme_ivpv_set_callbacks(e->board, &icb);
}

static void teardown_env(TestPvEnv *e) {
    pv_rpc_host_destroy(e->rpc_host);
    ivory_mem_destroy(e->mem);
    merlin_destroy(e->board);
    free(e->mem);
    free(e->board);
    memset(e, 0, sizeof(*e));
}

/* ========================================================================== *
 * 1. Idle Yield, CPU Early Slice Exit & Atomic Host Time Registers           *
 * ========================================================================== */

static uint64_t mock_mono_cb(void *ctx) {
    return ((TestPvEnv *)ctx)->mock_mono_us;
}

static bool mock_wall_cb(void *ctx, uint64_t *sec, uint32_t *nsec, int32_t *tz_min) {
    TestPvEnv *e = (TestPvEnv *)ctx;
    *sec    = e->mock_wall_sec;
    *nsec   = e->mock_wall_nsec;
    *tz_min = e->mock_wall_tz_min;
    return true;
}

static void mock_ctrl_cb(void *ctx, uint32_t new_ctrl) {
    TestPvEnv *e = (TestPvEnv *)ctx;
    e->ctrl_changes++;
    e->last_ctrl = new_ctrl;
}

static void test_ivpv_idle_yield_and_time(void) {
    TestPvEnv e;
    memset(&e, 0, sizeof(e));
    e.board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    e.mem   = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
    IvoryCpu *cpu = (IvoryCpu *)calloc(1U, sizeof(IvoryCpu));
    assert(e.board != NULL && e.mem != NULL && cpu != NULL);

    merlin_init(e.board, true);
    assert(ivory_mem_init(e.mem, 8192U, e.board) == IVORY_OK);
    assert(vme_ivpv_attach(e.board, VME_IVPV_DEFAULT_BASE, NULL) == IVORY_OK);
    io_write32(e.board, MERLIN_VME_DIRECT_AM_PMA, VME_IVPV_DEFAULT_BASE >> 30);

    IvpvHostCallbacks cb;
    memset(&cb, 0, sizeof(cb));
    cb.ctx                 = &e;
    cb.read_host_mono_us   = mock_mono_cb;
    cb.read_host_wall_time = mock_wall_cb;
    cb.on_ctrl_change      = mock_ctrl_cb;
    vme_ivpv_set_callbacks(e.board, &cb);

    const uint32_t base = VME_IVPV_DEFAULT_BASE;
    assert(direct_read32(e.mem, base + PV_REG_MAGIC, VME_SHUFFLE_NONE) == IVPV_MAGIC);
    assert(direct_read32(e.mem, base + PV_REG_VERSION, VME_SHUFFLE_NONE) == IVPV_VERSION);
    uint32_t feats = direct_read32(e.mem, base + PV_REG_FEATURES, VME_SHUFFLE_NONE);
    assert((feats & IVPV_DEFAULT_FEATURES) == IVPV_DEFAULT_FEATURES);
    assert(feats <= UINT32_C(0x1FFFFFFF));

    /* Atomic host monotonic clock latch (56-bit split into two 28-bit positive fixnums) */
    e.mock_mono_us = (UINT64_C(0x0123456) << 28) | UINT64_C(0x0ABCDEF);
    uint32_t m_lo = direct_read32(e.mem, base + PV_REG_HOST_MONO_LO, VME_SHUFFLE_NONE);
    e.mock_mono_us = UINT64_C(0x9999999999); /* mutate after LO read; HI must return latched */
    uint32_t m_hi = direct_read32(e.mem, base + PV_REG_HOST_MONO_HI, VME_SHUFFLE_NONE);
    assert(m_lo == UINT32_C(0x0ABCDEF) && m_hi == UINT32_C(0x0123456));

    /* Atomic host wall-clock UTC time + negative TZ (-300 min = UTC-5 -> 420 biased) */
    e.mock_wall_sec    = UINT64_C(1760000123);
    e.mock_wall_nsec   = UINT32_C(654321987);
    e.mock_wall_tz_min = -300;
    uint32_t t_lo   = direct_read32(e.mem, base + PV_REG_HOST_TIME_SEC_LO, VME_SHUFFLE_NONE);
    e.mock_wall_sec = UINT64_C(9999999999);
    uint32_t t_hi   = direct_read32(e.mem, base + PV_REG_HOST_TIME_SEC_HI, VME_SHUFFLE_NONE);
    uint32_t t_usec = direct_read32(e.mem, base + PV_REG_HOST_TIME_USEC,   VME_SHUFFLE_NONE);
    uint32_t t_tz   = direct_read32(e.mem, base + PV_REG_HOST_TIME_TZ,     VME_SHUFFLE_NONE);
    uint64_t recon  = (uint64_t)t_lo | ((uint64_t)t_hi << 28);
    assert(recon == UINT64_C(1760000123));
    assert(t_usec == 654321U);
    assert((t_tz & PV_TIME_TZ_VALID_BIT) != 0U);
    assert((int32_t)(t_tz & 0x0FFFU) - PV_TIME_TZ_BIAS == -300);
    assert(t_lo <= UINT32_C(0x1FFFFFFF) && t_hi <= UINT32_C(0x1FFFFFFF) &&
           t_usec <= UINT32_C(0x1FFFFFFF) && t_tz <= UINT32_C(0x1FFFFFFF));

    /* Idle yield CPU early slice exit */
    const uint32_t code_pma  = UINT32_C(0x00001000);
    const uint32_t code_vma  = IVORY_VMA_EQUALS_PMA_BASE + code_pma;
    const uint32_t yield_pma = vme_direct_pma(base + PV_REG_IDLE_YIELD, VME_SHUFFLE_NONE);
    e.mem->ram[code_pma + 0U] = ivory_make_word(IVORY_CDR_NEXT, DTP_PHYSICAL_ADDRESS, yield_pma);
    e.mem->ram[code_pma + 1U] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 16000U);
    e.mem->ram[code_pma + 2U] = pack_pair(IVORY_CDR_NEXT,
                                          hw_enc(OP_MEMORY_WRITE, IVORY_ADDR_SP, 0U),
                                          hw_enc(OP_NO_OP, 0U, 0U));
    e.mem->ram[code_pma + 3U] = pack_pair(IVORY_CDR_NEXT,
                                          hw_enc(OP_NO_OP, 0U, 0U),
                                          hw_enc(OP_NO_OP, 0U, 0U));
    ivory_cpu_init(cpu, e.mem);
    ivory_cpu_reset(cpu, code_vma);
    assert(ivory_cpu_run(cpu, 500U, 0U, false) == IVORY_OK);
    assert(e.board->pv_idle_yield_us == 16000U);
    assert(cpu->instr_count == 3U);
    assert(direct_read32(e.mem, base + PV_REG_IDLE_COUNT, VME_SHUFFLE_NONE) == 1U);

    /* Control register zeroing clears pv_idle_yield_us & invokes callback */
    direct_write32(e.mem, base + PV_REG_CTRL, VME_SHUFFLE_NONE, PV_CTRL_ENABLE | PV_CTRL_IDLE_EN);
    assert(e.ctrl_changes == 1U && e.last_ctrl == (PV_CTRL_ENABLE | PV_CTRL_IDLE_EN));
    direct_write32(e.mem, base + PV_REG_CTRL, VME_SHUFFLE_NONE, 0U);
    assert(e.board->pv_idle_yield_us == 0U && e.last_ctrl == 0U);

    ivory_mem_destroy(e.mem);
    merlin_destroy(e.board);
    free(cpu);
    free(e.mem);
    free(e.board);
    printf("PASS: test_ivpv_idle_yield_and_time\n");
}

/* ========================================================================== *
 * 2. Multi-Head Absolute Mouse & VME IRQ4 / IACK Vector Delivery             *
 * ========================================================================== */

static void test_ivpv_multihead_mouse_and_irq_iack(void) {
    MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    IvoryMem    *mem   = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
    assert(board != NULL && mem != NULL);

    merlin_init(board, true);
    assert(ivory_mem_init(mem, 4096U, board) == IVORY_OK);
    assert(vme_ivpv_attach(board, VME_IVPV_DEFAULT_BASE, NULL) == IVORY_OK);
    io_write32(board, MERLIN_VME_DIRECT_AM_PMA, VME_IVPV_DEFAULT_BASE >> 30);

    const uint32_t base = VME_IVPV_DEFAULT_BASE;

    /* Enable VIC068 VME IRQ4 (local IPL 4) and Merlin-II vme_hp (bit 3) */
    io_write32(board, MERLIN_VME_VIC_ICR4_PMA, 0x04U);
    io_write32(board, MERLIN_IRQ_REG_PMA, UINT32_C(0x08));

    /* Reject reserved vector 0x5F; accept custom vector 0x68 */
    assert(direct_read32(mem, base + PV_REG_IRQ_VECTOR, VME_SHUFFLE_NONE) == IVPV_DEFAULT_IRQ_VECTOR);
    direct_write32(mem, base + PV_REG_IRQ_VECTOR, VME_SHUFFLE_NONE, VME_RESERVED_SLAVE_VECTOR);
    assert(direct_read32(mem, base + PV_REG_IRQ_VECTOR, VME_SHUFFLE_NONE) == IVPV_DEFAULT_IRQ_VECTOR);
    direct_write32(mem, base + PV_REG_IRQ_VECTOR, VME_SHUFFLE_NONE, 0x68U);
    assert(direct_read32(mem, base + PV_REG_IRQ_VECTOR, VME_SHUFFLE_NONE) == 0x68U);

    /* Enable IVPV + ABS_MOUSE + IRQ + unmask MOUSE_MOVE & MOUSE_BTN */
    direct_write32(mem, base + PV_REG_IRQ_MASK, VME_SHUFFLE_NONE,
                   PV_IRQ_MOUSE_MOVE | PV_IRQ_MOUSE_BTN);
    direct_write32(mem, base + PV_REG_CTRL, VME_SHUFFLE_NONE,
                   PV_CTRL_ENABLE | PV_CTRL_ABS_MOUSE_EN | PV_CTRL_IRQ_EN);
    assert(!merlin_irq_asserted(board));

    /* Push absolute mouse on head 2 (screen_id=2), x=1024, y=768, in_window=true, btns=5, wheel=-3 */
    vme_ivpv_push_mouse_abs(board, 2U, 1024U, 768U, true, 5U, -3);
    assert(merlin_irq_asserted(board));
    assert((io_read32(board, MERLIN_IRQ_REG_PMA) & UINT32_C(0x08)) == UINT32_C(0x08));

    /* Execute Merlin-II VME IACK cycle (IA=0, val=8) -> returns vector 0x68 AND releases IRQ4 (ROAK) */
    io_write32(board, MERLIN_VME_POLLED_AM_PMA, make_polled_am(1U, false, false));
    io_write32(board, MERLIN_VME_POLLED_READ_PMA, 8U);
    assert(io_read32(board, MERLIN_VME_POLLED_DATA_PMA) == 0x68U);
    assert((io_read32(board, MERLIN_VME_VIC_BESR_PMA) & VIC_BESR_MASK_GENERA) == 0U);
    /* ROAK: vme_hp MUST drop to 0 immediately after IACK so trap-mode-2 loop exits! */
    assert(!merlin_irq_asserted(board));
    assert((io_read32(board, MERLIN_IRQ_REG_PMA) & UINT32_C(0x08)) == 0U);

    /* Verify mouse registers obey 29-bit positive fixnum rule & exact bitfields */
    uint32_t xy  = direct_read32(mem, base + PV_REG_MOUSE_XY,  VME_SHUFFLE_NONE);
    uint32_t btn = direct_read32(mem, base + PV_REG_MOUSE_BTN, VME_SHUFFLE_NONE);
    assert(xy  <= UINT32_C(0x1FFFFFFF));
    assert(btn <= UINT32_C(0x1FFFFFFF));
    assert((xy & 0xFFFU) == 1024U);
    assert(((xy >> PV_MOUSE_Y_SHIFT) & 0xFFFU) == 768U);
    assert(((xy >> PV_MOUSE_SCREEN_SHIFT) & 0x0FU) == 2U);
    assert((xy & PV_MOUSE_IN_WINDOW_BIT) != 0U);
    assert((btn & PV_MOUSE_BTN_MASK) == 5U);
    assert((int32_t)((btn >> PV_MOUSE_WHEEL_SHIFT) & 0xFFU) - PV_MOUSE_WHEEL_BIAS == -3);
    assert(((btn >> PV_MOUSE_SEQ_SHIFT) & 0xFFFU) == 1U);

    /* Second read of PV_REG_MOUSE_BTN must show wheel reset to 0 (128 biased) */
    uint32_t btn2 = direct_read32(mem, base + PV_REG_MOUSE_BTN, VME_SHUFFLE_NONE);
    assert((int32_t)((btn2 >> PV_MOUSE_WHEEL_SHIFT) & 0xFFU) - PV_MOUSE_WHEEL_BIAS == 0);

    /* irq_status bits remain intact after ROAK IACK so guest handler sees them */
    uint32_t ist = direct_read32(mem, base + PV_REG_IRQ_STATUS, VME_SHUFFLE_NONE);
    assert(ist == (PV_IRQ_MOUSE_MOVE | PV_IRQ_MOUSE_BTN));

    /* Partial RW1C clearing only MOUSE_MOVE re-arms ROAK for remaining MOUSE_BTN */
    direct_write32(mem, base + PV_REG_IRQ_STATUS, VME_SHUFFLE_NONE, PV_IRQ_MOUSE_MOVE);
    assert(direct_read32(mem, base + PV_REG_IRQ_STATUS, VME_SHUFFLE_NONE) == PV_IRQ_MOUSE_BTN);
    assert(merlin_irq_asserted(board));
    io_write32(board, MERLIN_VME_POLLED_READ_PMA, 8U);
    assert(io_read32(board, MERLIN_VME_POLLED_DATA_PMA) == 0x68U);
    assert(!merlin_irq_asserted(board));

    /* Clearing remaining MOUSE_BTN keeps IRQ4 deasserted */
    direct_write32(mem, base + PV_REG_IRQ_STATUS, VME_SHUFFLE_NONE, PV_IRQ_MOUSE_BTN);
    assert(direct_read32(mem, base + PV_REG_IRQ_STATUS, VME_SHUFFLE_NONE) == 0U);
    assert(!merlin_irq_asserted(board));

    /* Subsequent new IRQ (RPC_RX) re-asserts IRQ4 and releases on IACK cleanly */
    direct_write32(mem, base + PV_REG_IRQ_MASK, VME_SHUFFLE_NONE,
                   PV_IRQ_MOUSE_MOVE | PV_IRQ_MOUSE_BTN | PV_IRQ_RPC_RX);
    vme_ivpv_raise_irq(board, PV_IRQ_RPC_RX);
    assert(merlin_irq_asserted(board));
    io_write32(board, MERLIN_VME_POLLED_READ_PMA, 8U);
    assert(io_read32(board, MERLIN_VME_POLLED_DATA_PMA) == 0x68U);
    assert(!merlin_irq_asserted(board));
    assert(direct_read32(mem, base + PV_REG_IRQ_STATUS, VME_SHUFFLE_NONE) == PV_IRQ_RPC_RX);
    direct_write32(mem, base + PV_REG_IRQ_STATUS, VME_SHUFFLE_NONE, PV_IRQ_RPC_RX);
    assert(!merlin_irq_asserted(board));

    /* Switch to B&W head 0 (screen_id=0), verify hot-reload vme_bus_rebind_ops preserves state */
    vme_ivpv_push_mouse_abs(board, 0U, 321U, 456U, false, 0U, 0);
    vme_bus_rebind_ops(board->vme);
    uint32_t xy0 = direct_read32(mem, base + PV_REG_MOUSE_XY, VME_SHUFFLE_NONE);
    assert((xy0 & 0xFFFU) == 321U && ((xy0 >> 12) & 0xFFFU) == 456U &&
           ((xy0 >> 24) & 0x0FU) == 0U && (xy0 & PV_MOUSE_IN_WINDOW_BIT) == 0U);

    ivory_mem_destroy(mem);
    merlin_destroy(board);
    free(mem);
    free(board);
    printf("PASS: test_ivpv_multihead_mouse_and_irq_iack\n");
}

/* ========================================================================== *
 * 3. RPC Ring Wraparound, Non-Contiguous VMA Mode, Clipboard & Host->Guest   *
 * ========================================================================== */

static void test_ivpv_rpc_ring_clipboard_and_vma_mode(void) {
    /* Test both raw PMA mode (0) and non-contiguous multi-page VMA mode (1) */
    for (int mode = 0; mode < 2; mode++) {
        bool use_vma = (mode == 1);
        TestPvEnv e;
        setup_env(&e, NULL, NULL, true /* test deferred Main-Thread clipboard! */);

        TChanLayout L;
        init_guest_channel(&e, &L, use_vma, 4U /* tiny cap=4 to force ring wraparound */);

        /* Ring wraparound: 10 consecutive GetHostInfo + GetHostTime calls on cap=4 ring */
        for (uint32_t i = 0U; i < 10U; i++) {
            uint32_t proc = (i & 1U) ? PV_PROC_HOST_GET_TIME : PV_PROC_HOST_GET_INFO;
            guest_push_call(&e, &L, i % 8U, 100U + i, PV_RPC_MOD_HOST_SERVICES, proc, NULL, 0U);
            uint32_t cid = 0U, st = 99U, plen = 0U;
            uint8_t rep[512];
            assert(guest_pop_reply(&e, &L, &cid, &st, rep, &plen));
            assert(cid == 100U + i && st == PV_RPC_OK && plen >= 16U);
            if (proc == PV_PROC_HOST_GET_TIME) {
                uint64_t sec = (uint64_t)t_get_le32(rep) | ((uint64_t)t_get_le32(rep + 4U) << 32);
                assert(sec > UINT64_C(1577836800)); /* > 2020-01-01 */
            }
        }

        /* Deferred Main-Thread Clipboard RPC: SetClipboard -> poll_main_thread -> GetClipboard */
        TWire tw = { .len = 0U };
        tw_str(&tw, "Hello Genera Clipboard!");
        guest_push_call(&e, &L, 0U, 201U, PV_RPC_MOD_HOST_SERVICES,
                        PV_PROC_HOST_SET_CLIPBOARD, tw.buf, tw.len);
        /* Must NOT be answered yet until Main Thread polls */
        uint32_t cid = 0U, st = 99U, plen = 0U;
        uint8_t rep[256];
        assert(!guest_pop_reply(&e, &L, &cid, &st, rep, &plen));
        assert(pv_rpc_host_poll_main_thread(e.rpc_host) == 1U);
        assert(guest_pop_reply(&e, &L, &cid, &st, rep, &plen));
        assert(cid == 201U && st == PV_RPC_OK && t_get_le32(rep) == 1U);
        assert(strcmp(e.clipboard, "Hello Genera Clipboard!") == 0);

        guest_push_call(&e, &L, 1U, 202U, PV_RPC_MOD_HOST_SERVICES,
                        PV_PROC_HOST_GET_CLIPBOARD, NULL, 0U);
        assert(pv_rpc_host_poll_main_thread(e.rpc_host) == 1U);
        assert(guest_pop_reply(&e, &L, &cid, &st, rep, &plen));
        assert(cid == 202U && st == PV_RPC_OK);
        uint32_t clen = t_get_le32(rep);
        assert(clen == 23U && memcmp(rep + 4U, "Hello Genera Clipboard!", 23U) == 0);

        /* MMIO Clipboard fast-path: OP_SET (packed 4B/word) + OP_GET (CHAR_PER_WORD) */
        const char *mmio_txt = "MMIO-Clip-Test";
        guest_write_bytes(&e, L.dma_buf_addr, (const uint8_t *)mmio_txt, (uint32_t)strlen(mmio_txt));
        direct_write32(e.mem, VME_IVPV_DEFAULT_BASE + PV_REG_CLIP_PMA, VME_SHUFFLE_NONE, L.dma_buf_addr);
        direct_write32(e.mem, VME_IVPV_DEFAULT_BASE + PV_REG_CLIP_LEN, VME_SHUFFLE_NONE, (uint32_t)strlen(mmio_txt));
        direct_write32(e.mem, VME_IVPV_DEFAULT_BASE + PV_REG_CLIP_CTRL, VME_SHUFFLE_NONE, PV_CLIP_OP_SET);
        assert(pv_rpc_host_poll_main_thread(e.rpc_host) == 1U);
        assert(strcmp(e.clipboard, mmio_txt) == 0);
        uint32_t cst = direct_read32(e.mem, VME_IVPV_DEFAULT_BASE + PV_REG_CLIP_STATUS, VME_SHUFFLE_NONE);
        assert((cst & (PV_CLIP_STATUS_READY | PV_CLIP_STATUS_DONE)) ==
               (PV_CLIP_STATUS_READY | PV_CLIP_STATUS_DONE));
        assert((cst & PV_CLIP_STATUS_ERROR) == 0U);

        uint32_t get_buf = L.dma_buf_addr + 64U;
        direct_write32(e.mem, VME_IVPV_DEFAULT_BASE + PV_REG_CLIP_PMA, VME_SHUFFLE_NONE, get_buf);
        direct_write32(e.mem, VME_IVPV_DEFAULT_BASE + PV_REG_CLIP_LEN, VME_SHUFFLE_NONE, 64U);
        direct_write32(e.mem, VME_IVPV_DEFAULT_BASE + PV_REG_CLIP_CTRL, VME_SHUFFLE_NONE,
                       PV_CLIP_OP_GET | PV_CLIP_FLAG_CHAR_PER_WORD);
        assert(pv_rpc_host_poll_main_thread(e.rpc_host) == 1U);
        assert(direct_read32(e.mem, VME_IVPV_DEFAULT_BASE + PV_REG_CLIP_LEN, VME_SHUFFLE_NONE) == 14U);
        for (uint32_t k = 0U; k < 14U; k++) {
            assert((char)guest_r32(&e, get_buf + k) == mmio_txt[k]);
        }

        /* Host -> Guest RPC call (PV_RPC_MOD_GUEST_CONTROL / PV_GPROC_PING) */
        uint32_t hcid = pv_rpc_host_call_guest(e.rpc_host, PV_RPC_MOD_GUEST_CONTROL,
                                               PV_GPROC_PING, NULL, 0U,
                                               env_h2g_reply_cb, &e);
        assert(hcid > 0U);
        /* Guest pops from h2g_call_q and replies via g2h_reply_q */
        uint32_t hcap  = guest_r32(&e, L.h2g_call_q + PV_RPC_RING_CAPACITY);
        uint32_t hput  = guest_r32(&e, L.h2g_call_q + PV_RPC_RING_PUT_INDEX);
        uint32_t htake = guest_r32(&e, L.h2g_call_q + PV_RPC_RING_TAKE_INDEX);
        assert(hput != htake);
        uint32_t hbuf = guest_r32(&e, L.h2g_call_q + PV_RPC_RING_SLOTS + htake);
        guest_w32(&e, L.h2g_call_q + PV_RPC_RING_TAKE_INDEX, (htake + 1U) % hcap);
        uint32_t hpaddr = L.pool_base + hbuf * L.buf_words;
        assert(guest_r32(&e, hpaddr + PV_RPC_PKT_CALL_ID) == hcid);
        assert(guest_r32(&e, hpaddr + PV_RPC_PKT_MODULE_ID) == PV_RPC_MOD_GUEST_CONTROL);
        assert(guest_r32(&e, hpaddr + PV_RPC_PKT_PROC_ID) == PV_GPROC_PING);

        TWire pong = { .len = 0U };
        tw_str(&pong, "Genera 8.3");
        tw_str(&pong, "XL1200-PV");
        tw_u32(&pong, 42U);
        tw_u32(&pong, 65536U);
        guest_w32(&e, hpaddr + PV_RPC_PKT_MSG_TYPE,      PV_RPC_MSG_REPLY);
        guest_w32(&e, hpaddr + PV_RPC_PKT_STATUS,        PV_RPC_OK);
        guest_w32(&e, hpaddr + PV_RPC_PKT_PAYLOAD_BYTES, pong.len);
        guest_write_bytes(&e, hpaddr + PV_RPC_PKT_PAYLOAD_WORDS, pong.buf, pong.len);

        uint32_t rcap = guest_r32(&e, L.g2h_reply_q + PV_RPC_RING_CAPACITY);
        uint32_t rput = guest_r32(&e, L.g2h_reply_q + PV_RPC_RING_PUT_INDEX);
        guest_w32(&e, L.g2h_reply_q + PV_RPC_RING_SLOTS + rput, hbuf);
        guest_w32(&e, L.g2h_reply_q + PV_RPC_RING_PUT_INDEX, (rput + 1U) % rcap);
        direct_write32(e.mem, VME_IVPV_DEFAULT_BASE + PV_REG_RPC_DOORBELL,
                       VME_SHUFFLE_NONE, PV_RPC_DB_G2H_TX);

        assert(e.h2g_got_reply);
        assert(e.h2g_reply_call_id == hcid && e.h2g_reply_status == PV_RPC_OK);
        assert(t_get_le32(e.h2g_reply_payload) == 10U &&
               memcmp(e.h2g_reply_payload + 4U, "Genera 8.3", 10U) == 0);

        teardown_env(&e);
    }
    printf("PASS: test_ivpv_rpc_ring_clipboard_and_vma_mode\n");
}

/* ========================================================================== *
 * 4. Zero-Copy HOST: DMA Filesystem & Strict Path-Traversal Sandbox          *
 * ========================================================================== */

static void test_host_fs_dma_and_sandbox(void) {
    char tmp_base[256];
    assert(emu_temp_dir(tmp_base, sizeof(tmp_base)));
    uint32_t pid = emu_pid();

    char root_dir[512];
    char outside_file[512];
    snprintf(root_dir, sizeof(root_dir), "%s/ivpv_fs_root_%u", tmp_base, pid);
    snprintf(outside_file, sizeof(outside_file), "%s/ivpv_outside_%u.txt", tmp_base, pid);
    t_mkdir(root_dir);

    FILE *ofp = fopen(outside_file, "wb");
    assert(ofp != NULL);
    const char *secret = "OUTSIDE_SANDBOX_SECRET";
    assert(fwrite(secret, 1U, strlen(secret), ofp) == strlen(secret));
    assert(fclose(ofp) == 0);

    TestPvEnv e;
    setup_env(&e, root_dir, NULL, false);
    TChanLayout L;
    /* Use non-contiguous VMA mode so multi-page DMA crosses reversed physical pages! */
    init_guest_channel(&e, &L, true, 16U);

    uint32_t cid = 0U, st = 99U, plen = 0U;
    uint8_t rep[1024];

    /* 1. FsMkdir("sub") */
    TWire tw = { .len = 0U };
    tw_str(&tw, "sub");
    guest_push_call(&e, &L, 0U, 301U, PV_RPC_MOD_HOST_SERVICES, PV_PROC_FS_MKDIR, tw.buf, tw.len);
    assert(guest_pop_reply(&e, &L, &cid, &st, rep, &plen) && st == PV_RPC_OK);

    /* 2. FsOpen + multi-page binary FsWriteDma + FsReadDma (2048 bytes = 512 words > 2 pages) */
    tw.len = 0U;
    tw_str(&tw, "sub/test.ibin");
    tw_u32(&tw, PV_FS_O_READ | PV_FS_O_WRITE | PV_FS_O_CREATE | PV_FS_O_TRUNC);
    tw_u32(&tw, 0644U);
    guest_push_call(&e, &L, 0U, 302U, PV_RPC_MOD_HOST_SERVICES, PV_PROC_FS_OPEN, tw.buf, tw.len);
    assert(guest_pop_reply(&e, &L, &cid, &st, rep, &plen) && st == PV_RPC_OK);
    uint32_t handle = t_get_le32(rep);
    assert(handle > 0U);

    uint8_t bin_src[2048];
    uint8_t bin_dst[2048];
    for (uint32_t i = 0U; i < sizeof(bin_src); i++) {
        bin_src[i] = (uint8_t)((i * 37U + 13U) & 0xFFU);
    }
    guest_write_bytes(&e, L.dma_buf_addr, bin_src, (uint32_t)sizeof(bin_src));

    tw.len = 0U;
    tw_u32(&tw, handle);
    tw_u32(&tw, 0U); /* off_lo */
    tw_u32(&tw, 0U); /* off_hi */
    tw_u32(&tw, L.dma_buf_addr);
    tw_u32(&tw, (uint32_t)sizeof(bin_src));
    tw_u32(&tw, PV_FS_XLATE_BIN16);
    guest_push_call(&e, &L, 1U, 303U, PV_RPC_MOD_HOST_SERVICES, PV_PROC_FS_WRITE_DMA, tw.buf, tw.len);
    assert(guest_pop_reply(&e, &L, &cid, &st, rep, &plen) && st == PV_RPC_OK);
    assert(t_get_le32(rep) == sizeof(bin_src));

    uint32_t rx_vma = L.dma_buf_addr + 1024U;
    tw.len = 0U;
    tw_u32(&tw, handle);
    tw_u32(&tw, 0U);
    tw_u32(&tw, 0U);
    tw_u32(&tw, rx_vma);
    tw_u32(&tw, (uint32_t)sizeof(bin_dst));
    tw_u32(&tw, PV_FS_XLATE_BIN16);
    guest_push_call(&e, &L, 2U, 304U, PV_RPC_MOD_HOST_SERVICES, PV_PROC_FS_READ_DMA, tw.buf, tw.len);
    assert(guest_pop_reply(&e, &L, &cid, &st, rep, &plen) && st == PV_RPC_OK);
    assert(t_get_le32(rep) == sizeof(bin_dst) && t_get_le32(rep + 4U) == 0U);
    guest_read_bytes(&e, rx_vma, bin_dst, (uint32_t)sizeof(bin_dst));
    assert(memcmp(bin_src, bin_dst, sizeof(bin_src)) == 0);

    tw.len = 0U;
    tw_u32(&tw, handle);
    guest_push_call(&e, &L, 3U, 305U, PV_RPC_MOD_HOST_SERVICES, PV_PROC_FS_CLOSE, tw.buf, tw.len);
    assert(guest_pop_reply(&e, &L, &cid, &st, rep, &plen) && st == PV_RPC_OK);

    /* 3. Lisp text translation (si:*unix-translation-table* 6 bytes + verbatim LispM 0x1C/0x1D) */
    const uint8_t lispm_in[] = { '(', 'a', 0x89U, 0x1CU, 'b', 0x8DU, 0x88U, 0x8CU, 0x8AU, 0x87U, 0x1DU, ')' };
    const uint8_t unix_exp[] = { '(', 'a', '\t',  0x1CU, 'b', '\n',  '\b',  '\f',  '\r',  0x7FU, 0x1DU, ')' };
    tw.len = 0U;
    tw_str(&tw, "hello.lisp");
    tw_u32(&tw, PV_FS_O_READ | PV_FS_O_WRITE | PV_FS_O_CREATE | PV_FS_O_TRUNC);
    tw_u32(&tw, 0644U);
    guest_push_call(&e, &L, 0U, 306U, PV_RPC_MOD_HOST_SERVICES, PV_PROC_FS_OPEN, tw.buf, tw.len);
    assert(guest_pop_reply(&e, &L, &cid, &st, rep, &plen) && st == PV_RPC_OK);
    uint32_t h_lisp = t_get_le32(rep);

    guest_write_bytes(&e, L.dma_buf_addr, lispm_in, (uint32_t)sizeof(lispm_in));
    tw.len = 0U;
    tw_u32(&tw, h_lisp); tw_u32(&tw, 0U); tw_u32(&tw, 0U);
    tw_u32(&tw, L.dma_buf_addr); tw_u32(&tw, (uint32_t)sizeof(lispm_in));
    tw_u32(&tw, PV_FS_XLATE_LISP_TEXT);
    guest_push_call(&e, &L, 1U, 307U, PV_RPC_MOD_HOST_SERVICES, PV_PROC_FS_WRITE_DMA, tw.buf, tw.len);
    assert(guest_pop_reply(&e, &L, &cid, &st, rep, &plen) && st == PV_RPC_OK);

    /* Verify raw bytes on host disk match unix_exp! */
    char disk_lisp[600];
    snprintf(disk_lisp, sizeof(disk_lisp), "%s/hello.lisp", root_dir);
    FILE *chk = fopen(disk_lisp, "rb");
    assert(chk != NULL);
    uint8_t on_disk[32] = {0};
    assert(fread(on_disk, 1U, sizeof(unix_exp), chk) == sizeof(unix_exp));
    assert(fclose(chk) == 0);
    assert(memcmp(on_disk, unix_exp, sizeof(unix_exp)) == 0);

    /* Read back via PV_FS_XLATE_LISP_CHARS -> verify DTP_CHARACTER + exact LispM bytes */
    tw.len = 0U;
    tw_u32(&tw, h_lisp); tw_u32(&tw, 0U); tw_u32(&tw, 0U);
    tw_u32(&tw, rx_vma); tw_u32(&tw, (uint32_t)sizeof(lispm_in));
    tw_u32(&tw, PV_FS_XLATE_LISP_CHARS);
    guest_push_call(&e, &L, 2U, 308U, PV_RPC_MOD_HOST_SERVICES, PV_PROC_FS_READ_DMA, tw.buf, tw.len);
    assert(guest_pop_reply(&e, &L, &cid, &st, rep, &plen) && st == PV_RPC_OK);
    for (uint32_t i = 0U; i < sizeof(lispm_in); i++) {
        uint32_t pma = 0U;
        assert(env_resolve_vma(&e, rx_vma + i, &pma));
        assert(e.mem->ram[pma].q.data_type == DTP_CHARACTER);
        assert(e.mem->ram[pma].q.pointer == (uint32_t)lispm_in[i]);
    }
    tw.len = 0U; tw_u32(&tw, h_lisp);
    guest_push_call(&e, &L, 3U, 309U, PV_RPC_MOD_HOST_SERVICES, PV_PROC_FS_CLOSE, tw.buf, tw.len);
    assert(guest_pop_reply(&e, &L, &cid, &st, rep, &plen) && st == PV_RPC_OK);

    /* 4. FsListDir sorted order + pagination */
    tw.len = 0U;
    tw_str(&tw, "");
    tw_u32(&tw, 0U);
    tw_u32(&tw, 1U);
    guest_push_call(&e, &L, 0U, 310U, PV_RPC_MOD_HOST_SERVICES, PV_PROC_FS_LIST_DIR, tw.buf, tw.len);
    assert(guest_pop_reply(&e, &L, &cid, &st, rep, &plen) && st == PV_RPC_OK);
    assert(t_get_le32(rep + 0U) == 2U); /* total: hello.lisp, sub */
    assert(t_get_le32(rep + 4U) == 1U); /* returned */
    assert(t_get_le32(rep + 8U) == 1U); /* has_more */
    assert(t_get_le32(rep + 12U) == 10U && memcmp(rep + 16U, "hello.lisp", 10U) == 0);

    /* 5. FsStat + FsRename + FsDelete */
    tw.len = 0U; tw_str(&tw, "hello.lisp"); tw_str(&tw, "renamed.lisp");
    guest_push_call(&e, &L, 0U, 311U, PV_RPC_MOD_HOST_SERVICES, PV_PROC_FS_RENAME, tw.buf, tw.len);
    assert(guest_pop_reply(&e, &L, &cid, &st, rep, &plen) && st == PV_RPC_OK);

    tw.len = 0U; tw_str(&tw, "renamed.lisp");
    guest_push_call(&e, &L, 0U, 312U, PV_RPC_MOD_HOST_SERVICES, PV_PROC_FS_STAT, tw.buf, tw.len);
    assert(guest_pop_reply(&e, &L, &cid, &st, rep, &plen) && st == PV_RPC_OK);
    assert(t_get_le32(rep + 0U) == 1U && t_get_le32(rep + 4U) == PV_FS_KIND_FILE &&
           t_get_le32(rep + 8U) == sizeof(unix_exp));

    /* 6. Strict Sandbox Traversal & Symlink Escape Rejection */
    char escape1[128], escape2[128];
    snprintf(escape1, sizeof(escape1), "../ivpv_outside_%u.txt", pid);
    snprintf(escape2, sizeof(escape2), "sub/../../ivpv_outside_%u.txt", pid);
    const char *bad_paths[] = {
        escape1,
        escape2,
        "/../etc/passwd",
        "C:\\Windows\\win.ini",
        "sub\\..\\secret"
    };
    for (size_t i = 0U; i < sizeof(bad_paths) / sizeof(bad_paths[0]); i++) {
        tw.len = 0U;
        tw_str(&tw, bad_paths[i]);
        guest_push_call(&e, &L, (uint32_t)(i % 4U), 400U + (uint32_t)i,
                        PV_RPC_MOD_HOST_SERVICES, PV_PROC_FS_STAT, tw.buf, tw.len);
        assert(guest_pop_reply(&e, &L, &cid, &st, rep, &plen));
        assert(st == PV_RPC_ERR_ACCESS_DENIED);
    }

#if !defined(_WIN32)
    char link_path[600];
    snprintf(link_path, sizeof(link_path), "%s/escape_link", root_dir);
    assert(symlink(outside_file, link_path) == 0);

    tw.len = 0U;
    tw_str(&tw, "escape_link");
    guest_push_call(&e, &L, 0U, 410U, PV_RPC_MOD_HOST_SERVICES, PV_PROC_FS_STAT, tw.buf, tw.len);
    assert(guest_pop_reply(&e, &L, &cid, &st, rep, &plen));
    assert(st == PV_RPC_ERR_ACCESS_DENIED);

    tw.len = 0U;
    tw_str(&tw, "escape_link");
    tw_u32(&tw, PV_FS_O_READ);
    tw_u32(&tw, 0U);
    guest_push_call(&e, &L, 1U, 411U, PV_RPC_MOD_HOST_SERVICES, PV_PROC_FS_OPEN, tw.buf, tw.len);
    assert(guest_pop_reply(&e, &L, &cid, &st, rep, &plen));
    assert(st == PV_RPC_ERR_ACCESS_DENIED);

    assert(emu_unlink_file(link_path));
#endif

    PvRpcHostStats stats;
    pv_rpc_host_get_stats(e.rpc_host, &stats);
    assert(stats.host_fs_enabled && stats.sandbox_rejections >= 5U);
    assert(stats.dma_bytes_read >= sizeof(bin_dst) && stats.dma_bytes_written >= sizeof(bin_src));

    /* Clean up sandbox files via RPC FsDelete */
    tw.len = 0U; tw_str(&tw, "renamed.lisp");
    guest_push_call(&e, &L, 0U, 420U, PV_RPC_MOD_HOST_SERVICES, PV_PROC_FS_DELETE, tw.buf, tw.len);
    assert(guest_pop_reply(&e, &L, &cid, &st, rep, &plen) && st == PV_RPC_OK);
    tw.len = 0U; tw_str(&tw, "sub/test.ibin");
    guest_push_call(&e, &L, 1U, 421U, PV_RPC_MOD_HOST_SERVICES, PV_PROC_FS_DELETE, tw.buf, tw.len);
    assert(guest_pop_reply(&e, &L, &cid, &st, rep, &plen) && st == PV_RPC_OK);
    tw.len = 0U; tw_str(&tw, "sub");
    guest_push_call(&e, &L, 2U, 422U, PV_RPC_MOD_HOST_SERVICES, PV_PROC_FS_DELETE, tw.buf, tw.len);
    assert(guest_pop_reply(&e, &L, &cid, &st, rep, &plen) && st == PV_RPC_OK);

    teardown_env(&e);
    t_rmdir(root_dir);
    (void)emu_unlink_file(outside_file);
    printf("PASS: test_host_fs_dma_and_sandbox\n");
}

/* ========================================================================== *
 * 5. External RPC Sidecar Proxy (Two-Way + Clean Disconnect Safety)          *
 * ========================================================================== */

static bool sidecar_read_exact(EmuEndpoint *ep, uint8_t *dst, size_t n, PvRpcHost *host) {
    size_t got = 0U;
    for (int iter = 0; iter < 500 && got < n; iter++) {
        if (host != NULL) {
            (void)pv_rpc_host_poll(host);
        }
        int64_t r = emu_ipc_read_nonblock(ep, dst + got, n - got);
        if (r < 0) {
            return false;
        }
        if (r > 0) {
            got += (size_t)r;
        } else {
            emu_sleep_us(1000U);
        }
    }
    return got == n;
}

static void sidecar_send_frame(EmuEndpoint *ep, uint32_t ftype, uint32_t call_id,
                               const uint8_t *payload, uint32_t plen) {
    uint8_t hdr[PV_SIDECAR_HEADER_BYTES];
    t_put_le32(hdr + 0U, PV_SIDECAR_FRAME_MAGIC);
    t_put_le32(hdr + 4U, ftype);
    t_put_le32(hdr + 8U, call_id);
    t_put_le32(hdr + 12U, plen);
    assert(emu_ipc_write_all(ep, hdr, sizeof(hdr)));
    if (plen > 0U && payload != NULL) {
        assert(emu_ipc_write_all(ep, payload, plen));
    }
}

static void test_sidecar_proxy_two_way_and_disconnect(void) {
    TestPvEnv e;
    setup_env(&e, NULL, "tcp:127.0.0.1:0", false);
    TChanLayout L;
    init_guest_channel(&e, &L, false, 16U);

    PvRpcHostStats stats;
    pv_rpc_host_get_stats(e.rpc_host, &stats);
    assert(stats.sidecar_listening && stats.sidecar_tcp_port > 0U);

    char addr[64];
    snprintf(addr, sizeof(addr), "127.0.0.1:%u", (unsigned)stats.sidecar_tcp_port);
    EmuEndpoint client;
    emu_ipc_endpoint_init(&client);
    char err[256] = "";
    assert(emu_ipc_tcp_connect(addr, &client, err, sizeof(err)));

    /* Register custom external module 0x50561234 */
    TWire reg = { .len = 0U };
    tw_u32(&reg, UINT32_C(0x50561234));
    tw_str(&reg, "custom-ext");
    sidecar_send_frame(&client, PV_SIDECAR_FRAME_REGISTER_MOD, 1U, reg.buf, reg.len);

    uint8_t fhdr[PV_SIDECAR_HEADER_BYTES];
    uint8_t fbody[256];
    assert(sidecar_read_exact(&client, fhdr, sizeof(fhdr), e.rpc_host));
    assert(t_get_le32(fhdr + 0U) == PV_SIDECAR_FRAME_MAGIC);
    assert(t_get_le32(fhdr + 4U) == PV_SIDECAR_FRAME_CTRL_ACK);
    assert(t_get_le32(fhdr + 8U) == 1U);
    uint32_t ack_len = t_get_le32(fhdr + 12U);
    assert(ack_len == 8U && sidecar_read_exact(&client, fbody, ack_len, e.rpc_host));
    assert(t_get_le32(fbody + 0U) == PV_RPC_OK);

    /* Reject hijacking built-in PV_RPC_MOD_HOST_SERVICES */
    reg.len = 0U;
    tw_u32(&reg, PV_RPC_MOD_HOST_SERVICES);
    tw_str(&reg, "hijack");
    sidecar_send_frame(&client, PV_SIDECAR_FRAME_REGISTER_MOD, 2U, reg.buf, reg.len);
    assert(sidecar_read_exact(&client, fhdr, sizeof(fhdr), e.rpc_host));
    assert(sidecar_read_exact(&client, fbody, t_get_le32(fhdr + 12U), e.rpc_host));
    assert(t_get_le32(fbody + 0U) == PV_RPC_ERR_EXISTS);

    /* 1. Guest -> External Sidecar RPC call */
    TWire req = { .len = 0U };
    tw_u32(&req, 0x12345U);
    guest_push_call(&e, &L, 0U, 501U, UINT32_C(0x50561234), 7U, req.buf, req.len);

    assert(sidecar_read_exact(&client, fhdr, sizeof(fhdr), e.rpc_host));
    assert(t_get_le32(fhdr + 4U) == PV_SIDECAR_FRAME_RPC_CALL);
    assert(t_get_le32(fhdr + 8U) == 501U);
    uint32_t clen = t_get_le32(fhdr + 12U);
    assert(clen == 16U && sidecar_read_exact(&client, fbody, clen, e.rpc_host));
    assert(t_get_le32(fbody + 0U) == UINT32_C(0x50561234));
    assert(t_get_le32(fbody + 4U) == 7U);
    assert(t_get_le32(fbody + 12U) == 0x12345U);

    /* Sidecar replies with 0x54321 */
    uint8_t srep[16];
    t_put_le32(srep + 0U, UINT32_C(0x50561234));
    t_put_le32(srep + 4U, 7U);
    t_put_le32(srep + 8U, PV_RPC_OK);
    t_put_le32(srep + 12U, 0x54321U);
    sidecar_send_frame(&client, PV_SIDECAR_FRAME_RPC_REPLY, 501U, srep, sizeof(srep));

    uint32_t cid = 0U, st = 99U, plen = 0U;
    uint8_t grep[64];
    for (int iter = 0; iter < 200; iter++) {
        (void)pv_rpc_host_poll(e.rpc_host);
        if (guest_pop_reply(&e, &L, &cid, &st, grep, &plen)) {
            break;
        }
        emu_sleep_us(1000U);
    }
    assert(cid == 501U && st == PV_RPC_OK && plen == 4U && t_get_le32(grep) == 0x54321U);

    /* 2. External Sidecar -> Guest RPC call */
    uint8_t h2g_req[16];
    t_put_le32(h2g_req + 0U, PV_RPC_MOD_GUEST_CONTROL);
    t_put_le32(h2g_req + 4U, PV_GPROC_EVAL_STRING);
    t_put_le32(h2g_req + 8U, 0U);
    t_put_le32(h2g_req + 12U, 0xAABBCCU);
    sidecar_send_frame(&client, PV_SIDECAR_FRAME_RPC_CALL, 777U, h2g_req, sizeof(h2g_req));

    uint32_t hbuf = 0U;
    bool got_h2g = false;
    for (int iter = 0; iter < 200; iter++) {
        (void)pv_rpc_host_poll(e.rpc_host);
        uint32_t hput  = guest_r32(&e, L.h2g_call_q + PV_RPC_RING_PUT_INDEX);
        uint32_t htake = guest_r32(&e, L.h2g_call_q + PV_RPC_RING_TAKE_INDEX);
        if (hput != htake) {
            uint32_t hcap = guest_r32(&e, L.h2g_call_q + PV_RPC_RING_CAPACITY);
            hbuf = guest_r32(&e, L.h2g_call_q + PV_RPC_RING_SLOTS + htake);
            guest_w32(&e, L.h2g_call_q + PV_RPC_RING_TAKE_INDEX, (htake + 1U) % hcap);
            got_h2g = true;
            break;
        }
        emu_sleep_us(1000U);
    }
    assert(got_h2g);

    uint32_t hpaddr = L.pool_base + hbuf * L.buf_words;
    assert(guest_r32(&e, hpaddr + PV_RPC_PKT_MODULE_ID) == PV_RPC_MOD_GUEST_CONTROL);
    assert(guest_r32(&e, hpaddr + PV_RPC_PKT_PROC_ID) == PV_GPROC_EVAL_STRING);
    uint8_t gans[4];
    t_put_le32(gans, 0xCAFEBABEU);
    guest_w32(&e, hpaddr + PV_RPC_PKT_MSG_TYPE,      PV_RPC_MSG_REPLY);
    guest_w32(&e, hpaddr + PV_RPC_PKT_STATUS,        PV_RPC_OK);
    guest_w32(&e, hpaddr + PV_RPC_PKT_PAYLOAD_BYTES, 4U);
    guest_write_bytes(&e, hpaddr + PV_RPC_PKT_PAYLOAD_WORDS, gans, 4U);

    uint32_t rcap = guest_r32(&e, L.g2h_reply_q + PV_RPC_RING_CAPACITY);
    uint32_t rput = guest_r32(&e, L.g2h_reply_q + PV_RPC_RING_PUT_INDEX);
    guest_w32(&e, L.g2h_reply_q + PV_RPC_RING_SLOTS + rput, hbuf);
    guest_w32(&e, L.g2h_reply_q + PV_RPC_RING_PUT_INDEX, (rput + 1U) % rcap);
    direct_write32(e.mem, VME_IVPV_DEFAULT_BASE + PV_REG_RPC_DOORBELL,
                   VME_SHUFFLE_NONE, PV_RPC_DB_G2H_TX);

    assert(sidecar_read_exact(&client, fhdr, sizeof(fhdr), e.rpc_host));
    assert(t_get_le32(fhdr + 4U) == PV_SIDECAR_FRAME_RPC_REPLY);
    assert(t_get_le32(fhdr + 8U) == 777U);
    assert(sidecar_read_exact(&client, fbody, t_get_le32(fhdr + 12U), e.rpc_host));
    assert(t_get_le32(fbody + 8U) == PV_RPC_OK && t_get_le32(fbody + 12U) == 0xCAFEBABEU);

    /* 3. Clean disconnect safety: guest sends call, sidecar drops -> MODULE_UNAVAILABLE */
    guest_push_call(&e, &L, 1U, 502U, UINT32_C(0x50561234), 9U, req.buf, req.len);
    emu_ipc_endpoint_close(&client);

    cid = 0U; st = 99U; plen = 99U;
    for (int iter = 0; iter < 200; iter++) {
        (void)pv_rpc_host_poll(e.rpc_host);
        if (guest_pop_reply(&e, &L, &cid, &st, grep, &plen)) {
            break;
        }
        emu_sleep_us(1000U);
    }
    assert(cid == 502U && st == PV_RPC_ERR_MODULE_UNAVAILABLE && plen == 0U);

    teardown_env(&e);

#if !defined(_WIN32)
    /* 4. POSIX AF_UNIX local sidecar socket round-trip */
    {
        char tmp_dir[256];
        assert(emu_temp_dir(tmp_dir, sizeof(tmp_dir)));
        char sock_path[320];
        snprintf(sock_path, sizeof(sock_path), "%s/ivpv_sidecar_%u.sock", tmp_dir, emu_pid());
        (void)emu_unlink_file(sock_path);

        TestPvEnv eu;
        setup_env(&eu, NULL, sock_path, false);
        TChanLayout Lu;
        init_guest_channel(&eu, &Lu, false, 8U);

        EmuEndpoint ucl;
        emu_ipc_endpoint_init(&ucl);
        char uerr[256] = "";
        assert(emu_ipc_local_connect(sock_path, &ucl, uerr, sizeof(uerr)));

        TWire ureg = { .len = 0U };
        tw_u32(&ureg, UINT32_C(0x50562345));
        tw_str(&ureg, "unix-ext");
        sidecar_send_frame(&ucl, PV_SIDECAR_FRAME_REGISTER_MOD, 10U, ureg.buf, ureg.len);

        uint8_t uhdr[PV_SIDECAR_HEADER_BYTES];
        uint8_t ubody[64];
        assert(sidecar_read_exact(&ucl, uhdr, sizeof(uhdr), eu.rpc_host));
        assert(t_get_le32(uhdr + 4U) == PV_SIDECAR_FRAME_CTRL_ACK);
        assert(sidecar_read_exact(&ucl, ubody, t_get_le32(uhdr + 12U), eu.rpc_host));
        assert(t_get_le32(ubody + 0U) == PV_RPC_OK);

        emu_ipc_endpoint_close(&ucl);
        teardown_env(&eu);
        (void)emu_unlink_file(sock_path);
    }
#endif

    printf("PASS: test_sidecar_proxy_two_way_and_disconnect\n");
}

/* ========================================================================== *
 * 6. Decoupled IVFB 8-bpp CLUT, 32-bpp Truecolor, HW Cursor & VME0 Snapshot  *
 * ========================================================================== */

static void test_ivfb_8bpp_32bpp_cursor_and_snapshot(void) {
    MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    IvoryMem    *mem   = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
    assert(board != NULL && mem != NULL);

    merlin_init(board, true);
    assert(ivory_mem_init(mem, 4096U, board) == IVORY_OK);

    /* Attach both IVPV and IVFB simultaneously on VmeBus (verifying zero overlap) */
    uint32_t ivpv_slot = 99U, ivfb_slot = 99U;
    assert(vme_ivpv_attach(board, VME_IVPV_DEFAULT_BASE, &ivpv_slot) == IVORY_OK);
    assert(vme_ivfb_attach(board, VME_IVFB_DEFAULT_BASE, 2U, &ivfb_slot) == IVORY_OK);
    assert(ivpv_slot != ivfb_slot);
    assert(vme_ivfb_head_count(board) == 2U);
    io_write32(board, MERLIN_VME_DIRECT_AM_PMA, VME_IVFB_DEFAULT_BASE >> 30);

    const uint32_t fb_base = VME_IVFB_DEFAULT_BASE;
    const uint32_t ctrl    = fb_base + VME_IVFB_CTRL_OFFSET;

    /* Probe IVFB magic, version, head count, VRAM PMAs */
    assert(direct_read32(mem, ctrl + IVFB_REG_MAGIC,      VME_SHUFFLE_NONE) == IVFB_MAGIC);
    assert(direct_read32(mem, ctrl + IVFB_REG_VERSION,    VME_SHUFFLE_NONE) == IVFB_VERSION);
    assert(direct_read32(mem, ctrl + IVFB_REG_HEAD_COUNT, VME_SHUFFLE_NONE) == 2U);
    assert(direct_read32(mem, ctrl + IVFB_HEAD_BANK_BASE + 0U * IVFB_HEAD_BANK_STRIDE + IVFB_HREG_VRAM_PMA,
                         VME_SHUFFLE_NONE) == UINT32_C(0xCE000000));
    assert(direct_read32(mem, ctrl + IVFB_HEAD_BANK_BASE + 1U * IVFB_HEAD_BANK_STRIDE + IVFB_HREG_VRAM_PMA,
                         VME_SHUFFLE_NONE) == UINT32_C(0xCE200000));

    /* Unconfigured Head 2 VRAM must fault (VME_BERR) */
    IvoryWord dummy;
    assert(ivory_mem_raw_read_pma(mem, vme_direct_pma(fb_base + 2U * VME_IVFB_HEAD_VRAM_SIZE,
                                                      VME_SHUFFLE_NONE), &dummy) == IVORY_ERR_BUS_FAULT);
    io_write32(board, MERLIN_VME_VIC_BESR_PMA, 0U);

    /* Head 0: 64x64 8-bpp pseudocolor CLUT via banked HEAD_SELECT=1 */
    direct_write32(mem, ctrl + IVFB_REG_HEAD_SELECT, VME_SHUFFLE_NONE, 1U);
    uint32_t mode8 = IVFB_MODE_ENABLE | (IVFB_FMT_8BPP << IVFB_MODE_FMT_SHIFT) |
                     (64U << IVFB_MODE_WIDTH_SHIFT) | (64U << IVFB_MODE_HEIGHT_SHIFT);
    direct_write32(mem, ctrl + IVFB_REG_BANK_MODE, VME_SHUFFLE_NONE, mode8);
    assert(direct_read32(mem, ctrl + IVFB_REG_BANK_STRIDE, VME_SHUFFLE_NONE) == 16U);

    direct_write32(mem, ctrl + IVFB_REG_BANK_CLUT_IDX, VME_SHUFFLE_NONE, 1U);
    direct_write32(mem, ctrl + IVFB_REG_BANK_CLUT_RGB, VME_SHUFFLE_NONE, UINT32_C(0x00AA1122));
    direct_write32(mem, ctrl + IVFB_REG_BANK_CLUT_RGB, VME_SHUFFLE_NONE, UINT32_C(0x0033BB44));
    assert(direct_read32(mem, ctrl + IVFB_REG_BANK_CLUT_IDX, VME_SHUFFLE_NONE) == 3U);

    /* Write pixels [1, 2, 1, 2] at row 0 x=0..3 via :shuffle :byte */
    uint32_t px4 = 1U | (2U << 8) | (1U << 16) | (2U << 24);
    direct_write32(mem, fb_base + 0U, VME_SHUFFLE_BYTES, px4);

    VmeDisplayInfo d0;
    assert(vme_bus_get_display_info(board->vme, ivfb_slot, 0U, &d0));
    assert(d0.active && d0.width == 64U && d0.height == 64U && d0.bpp == 8U);
    assert(strcmp(d0.label, "IVFB Head 1") == 0);

    uint32_t rgba0[64U * 64U];
    assert(vme_bus_render_rgba(board->vme, ivfb_slot, 0U, rgba0, 64U * 64U));
    assert(rgba0[0] == UINT32_C(0xFFAA1122));
    assert(rgba0[1] == UINT32_C(0xFF33BB44));
    assert(rgba0[2] == UINT32_C(0xFFAA1122));
    assert(rgba0[3] == UINT32_C(0xFF33BB44));

    /* Head 1: 64x64 32-bpp truecolor + 32x32 ARGB32 hardware cursor sprite */
    uint32_t h1_reg = ctrl + IVFB_HEAD_BANK_BASE + 1U * IVFB_HEAD_BANK_STRIDE;
    uint32_t mode32 = IVFB_MODE_ENABLE | (IVFB_FMT_32BPP << IVFB_MODE_FMT_SHIFT) |
                      (64U << IVFB_MODE_WIDTH_SHIFT) | (64U << IVFB_MODE_HEIGHT_SHIFT);
    direct_write32(mem, h1_reg + IVFB_HREG_MODE, VME_SHUFFLE_NONE, mode32);
    assert(direct_read32(mem, h1_reg + IVFB_HREG_STRIDE, VME_SHUFFLE_NONE) == 64U);

    uint32_t h1_vram = fb_base + 1U * VME_IVFB_HEAD_VRAM_SIZE;
    /* Fill row 3 pixels x=2..5 with dark blue 0x000000FF */
    for (uint32_t x = 2U; x <= 5U; x++) {
        direct_write32(mem, h1_vram + (3U * 64U + x) * 4U, VME_SHUFFLE_NONE, UINT32_C(0x000000FF));
    }

    /* Upload cursor sprite pixels for head 1 (+0x2000):
     *   (sx=0, sy=0) = transparent (0x00123456)
     *   (sx=1, sy=0) = opaque red  (0xFFFF0000)
     *   (sx=2, sy=0) = ~50% green  (0x8000FF00) over 0x000000FF -> R=0, G=128, B=127 */
    uint32_t h1_cur = ctrl + IVFB_CURSOR_RAM_BASE + 1U * IVFB_CURSOR_RAM_STRIDE;
    direct_write32(mem, h1_cur + 0U, VME_SHUFFLE_NONE, UINT32_C(0x00123456));
    direct_write32(mem, h1_cur + 4U, VME_SHUFFLE_NONE, UINT32_C(0xFFFF0000));
    direct_write32(mem, h1_cur + 8U, VME_SHUFFLE_NONE, UINT32_C(0x8000FF00));
    /* Hotspot (2, 1), cursor at (4, 4) -> sprite top-left at (2, 3) */
    direct_write32(mem, h1_reg + IVFB_HREG_CUR_HOTSPOT, VME_SHUFFLE_NONE, 2U | (1U << 8));
    direct_write32(mem, h1_reg + IVFB_HREG_CUR_CTL, VME_SHUFFLE_NONE,
                   IVFB_CUR_VISIBLE | (4U << IVFB_CUR_X_SHIFT) | (4U << IVFB_CUR_Y_SHIFT));

    uint32_t rgba1[64U * 64U];
    assert(vme_bus_render_rgba(board->vme, ivfb_slot, 1U, rgba1, 64U * 64U));
    assert(rgba1[3U * 64U + 2U] == UINT32_C(0xFF0000FF)); /* transparent cursor px -> bg preserved */
    assert(rgba1[3U * 64U + 3U] == UINT32_C(0xFFFF0000)); /* opaque red cursor px */
    assert(rgba1[3U * 64U + 4U] == UINT32_C(0xFF00807F)); /* 50% green over blue */
    assert(rgba1[3U * 64U + 5U] == UINT32_C(0xFF0000FF)); /* outside sprite pixel */

    /* Configure some IVPV state too, then verify VME0 snapshot round-trip for BOTH cards */
    direct_write32(mem, VME_IVPV_DEFAULT_BASE + PV_REG_CTRL, VME_SHUFFLE_NONE,
                   PV_CTRL_ENABLE | PV_CTRL_ABS_MOUSE_EN | PV_CTRL_RPC_EN);
    direct_write32(mem, VME_IVPV_DEFAULT_BASE + PV_REG_RPC_CHAN_PMA, VME_SHUFFLE_NONE, UINT32_C(0x20001234));
    vme_ivpv_push_mouse_abs(board, 1U, 777U, 555U, true, 3U, 0);

    size_t pv_sz = vme_ivpv_save_state(board, NULL, 0U);
    size_t fb_sz = vme_ivfb_save_state(board, NULL, 0U);
    assert(pv_sz > 0U && fb_sz > 0U);
    uint8_t *pv_buf = (uint8_t *)malloc(pv_sz);
    uint8_t *fb_buf = (uint8_t *)malloc(fb_sz);
    assert(pv_buf != NULL && fb_buf != NULL);
    assert(vme_ivpv_save_state(board, pv_buf, pv_sz) == pv_sz);
    assert(vme_ivfb_save_state(board, fb_buf, fb_sz) == fb_sz);

    /* Load into a completely fresh MerlinBoard */
    MerlinBoard *board2 = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    assert(board2 != NULL);
    merlin_init(board2, true);
    assert(vme_ivpv_load_state(board2, pv_buf, pv_sz) == IVORY_OK);
    assert(vme_ivfb_load_state(board2, fb_buf, fb_sz) == IVORY_OK);

    IvpvStatusSnapshot pv_st;
    assert(vme_ivpv_get_status(board2, &pv_st));
    assert(pv_st.present && pv_st.rpc_chan_pma == UINT32_C(0x20001234));
    assert((pv_st.mouse_xy & 0xFFFU) == 777U && ((pv_st.mouse_xy >> 12) & 0xFFFU) == 555U);

    uint32_t fb_slot2 = 99U;
    for (uint32_t s = 0U; s < VME_MAX_DEVICES; s++) {
        VmeSlotInfo si;
        if (vme_bus_get_slot_info(board2->vme, s, &si) && si.kind == VME_CARD_IVFB) {
            fb_slot2 = s;
            break;
        }
    }
    assert(fb_slot2 < VME_MAX_DEVICES);
    /* Hot-reload rebind_ops parity for IVFB + IVPV */
    vme_bus_rebind_ops(board2->vme);
    uint32_t rgba0_r[64U * 64U];
    uint32_t rgba1_r[64U * 64U];
    assert(vme_bus_render_rgba(board2->vme, fb_slot2, 0U, rgba0_r, 64U * 64U));
    assert(vme_bus_render_rgba(board2->vme, fb_slot2, 1U, rgba1_r, 64U * 64U));
    assert(memcmp(rgba0, rgba0_r, sizeof(rgba0)) == 0);
    assert(memcmp(rgba1, rgba1_r, sizeof(rgba1)) == 0);

    free(pv_buf);
    free(fb_buf);
    merlin_destroy(board2);
    free(board2);
    ivory_mem_destroy(mem);
    merlin_destroy(board);
    free(mem);
    free(board);
    printf("PASS: test_ivfb_8bpp_32bpp_cursor_and_snapshot\n");
}

static bool polled_read32_try(MerlinBoard *board, uint32_t vme_addr, uint32_t *out_val) {
    io_write32(board, MERLIN_VME_VIC_BESR_PMA, 0U);
    io_write32(board, MERLIN_VME_VIC_AMOD_PMA, 0x09U);
    io_write32(board, MERLIN_VME_POLLED_AM_PMA, make_polled_am(4U, true, false));
    io_write32(board, MERLIN_VME_POLLED_READ_PMA, vme_addr);
    uint32_t besr = io_read32(board, MERLIN_VME_VIC_BESR_PMA);
    if ((besr & VIC_BESR_VME_BERR) != 0U) {
        io_write32(board, MERLIN_VME_VIC_BESR_PMA, 0U);
        return false;
    }
    if (out_val != NULL) {
        *out_val = io_read32(board, MERLIN_VME_POLLED_DATA_PMA);
    }
    return true;
}

static void test_top_of_vme_coexistence_with_framethrower_ccu(void) {
    MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    IvoryMem    *mem   = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
    assert(board != NULL && mem != NULL);

    merlin_init(board, true);
    /* Configure 16 MW (8 MW Bank 0 + 8 MW Expansion Memory Board #0 at PMA 0x10000000) */
    assert(ivory_mem_init(mem, UINT32_C(16) * UINT32_C(1024) * UINT32_C(1024), board) == IVORY_OK);

    /* Attach FrameThrower CCU (0x00000000), Univision (0x90000000),
     * IVFB (0xF8000000), and IVPV (0xFE000000) simultaneously on VmeBus. */
    uint32_t ft_slot = 99U, uni_slot = 99U, fb_slot = 99U, pv_slot = 99U;
    FrameThrowerConfig ft_cfg;
    vme_framethrower_config_init(&ft_cfg);
    ft_cfg.ccu_primary = true;
    assert(vme_framethrower_attach_config(board, VME_FRAMETHROWER_CCU_BASE,
                                          &ft_cfg, &ft_slot) == IVORY_OK);
    assert(vme_univision_attach(board, VME_UNIVISION_DEFAULT_BASE,
                                1280U, 1024U, 32U, &uni_slot) == IVORY_OK);
    assert(vme_ivfb_attach(board, VME_IVFB_DEFAULT_BASE, 4U, &fb_slot) == IVORY_OK);
    assert(vme_ivpv_attach(board, VME_IVPV_DEFAULT_BASE, &pv_slot) == IVORY_OK);
    assert(vme_bus_slot_count(board->vme) == 4U);

    /* Verify Merlin-II Expansion Memory Board #0 (PMA 0x10000000) is unaffected */
    const IvoryWord exp_pat = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x13572468));
    assert(ivory_mem_raw_write_pma(mem, MERLIN_MEM_BOARD0_BASE_PMA + 7U, exp_pat) == IVORY_OK);
    IvoryWord exp_got = {0};
    assert(ivory_mem_raw_read_pma(mem, MERLIN_MEM_BOARD0_BASE_PMA + 7U, &exp_got) == IVORY_OK);
    assert(exp_got.q.pointer == UINT32_C(0x13572468));

    /* Keep Direct VME pinned to Quadrant 0 (FrameThrower CCU) while polling ALL 4 cards */
    io_write32(board, MERLIN_VME_DIRECT_AM_PMA, 0U);
    uint32_t v = 0U;
    /* FrameThrower CCU slot 0 ID PROM checkword 0 (+0x02100000) == 0xAA */
    assert(polled_read32_try(board, VME_FRAMETHROWER_CCU_BASE + UINT32_C(0x02100000), &v));
    assert((v & 0xFFU) == 0xAAU);
    /* Univision board ID */
    assert(polled_read32_try(board, VME_UNIVISION_DEFAULT_BASE, &v));
    assert((v >> 16) == 0xC000U);
    /* IVFB magic at 0xFA000000 */
    assert(polled_read32_try(board, VME_IVFB_DEFAULT_BASE + VME_IVFB_CTRL_OFFSET + IVFB_REG_MAGIC, &v));
    assert(v == IVFB_MAGIC);
    /* IVPV magic at 0xFE000000 */
    assert(polled_read32_try(board, VME_IVPV_DEFAULT_BASE + PV_REG_MAGIC, &v));
    assert(v == IVPV_MAGIC);

    /* Verify FrameThrower PROBE-SYSTEM-SLOTS addresses for System 62 (0xF8000000)
     * and System 63 (0xFC000000) get clean VME_BERR (no false Photon detection). */
    for (uint32_t s = 0U; s < 8U; s++) {
        uint32_t sys62_prom = UINT32_C(0xF8000000) + UINT32_C(0x02100000) + s * UINT32_C(0x00400000);
        uint32_t sys63_prom = UINT32_C(0xFC000000) + UINT32_C(0x02100000) + s * UINT32_C(0x00400000);
        assert(!polled_read32_try(board, sys62_prom, &v));
        assert(!polled_read32_try(board, sys63_prom, &v));
    }

    /* Verify XL1200 (0xFAC00000), XL400/Merlin-I (0xFA9C0000..0xFAFFFFFF),
     * Solstice Merlin-II (0xFD000000..0xFDFFFFFF), and top A24/A16 (0xFF000000)
     * VME regions remain completely free of IVPV/IVFB overlap. */
    assert(!polled_read32_try(board, UINT32_C(0xFA9C0000), &v));
    assert(!polled_read32_try(board, UINT32_C(0xFAC00000), &v));
    assert(!polled_read32_try(board, UINT32_C(0xFD000000), &v));
    assert(!polled_read32_try(board, UINT32_C(0xFDE00000), &v));
    assert(!polled_read32_try(board, UINT32_C(0xFF000000), &v));

    /* Verify IVPV & IVFB load_state reject mismatched base_addr without mutating live cards */
    {
        size_t pv_sz = vme_ivpv_save_state(board, NULL, 0U);
        assert(pv_sz > 16U);
        uint8_t *pv_buf = (uint8_t *)malloc(pv_sz);
        assert(pv_buf != NULL);
        assert(vme_ivpv_save_state(board, pv_buf, pv_sz) == pv_sz);
        /* Patch base_addr (offset 8, LE) to legacy 0x10000000 */
        pv_buf[8] = 0x00U; pv_buf[9] = 0x00U; pv_buf[10] = 0x00U; pv_buf[11] = 0x10U;
        assert(vme_ivpv_load_state(board, pv_buf, pv_sz) == IVORY_ERR_INVALID_ARG);
        IvpvStatusSnapshot pv_st;
        assert(vme_ivpv_get_status(board, &pv_st) && pv_st.base_addr == VME_IVPV_DEFAULT_BASE);
        free(pv_buf);

        size_t fb_sz = vme_ivfb_save_state(board, NULL, 0U);
        assert(fb_sz > 20U);
        uint8_t *fb_buf = (uint8_t *)malloc(fb_sz);
        assert(fb_buf != NULL);
        assert(vme_ivfb_save_state(board, fb_buf, fb_sz) == fb_sz);
        /* Patch base_addr (offset 8, LE) to legacy 0x14000000 */
        fb_buf[8] = 0x00U; fb_buf[9] = 0x00U; fb_buf[10] = 0x00U; fb_buf[11] = 0x14U;
        assert(vme_ivfb_load_state(board, fb_buf, fb_sz) == IVORY_ERR_INVALID_ARG);
        assert(vme_ivfb_head_count(board) == 4U);
        free(fb_buf);
    }

    ivory_mem_destroy(mem);
    merlin_destroy(board);
    free(mem);
    free(board);
    printf("PASS: test_top_of_vme_coexistence_with_framethrower_ccu\n");
}

static bool ivfb_polled_read_try(MerlinBoard *board, uint32_t vme_addr, uint8_t size,
                                 uint32_t *out_val) {
    io_write32(board, MERLIN_VME_VIC_BESR_PMA, 0U);
    io_write32(board, MERLIN_VME_VIC_AMOD_PMA, 0x09U);
    io_write32(board, MERLIN_VME_POLLED_AM_PMA, make_polled_am(size, true, false));
    io_write32(board, MERLIN_VME_POLLED_READ_PMA, vme_addr);
    if ((io_read32(board, MERLIN_VME_VIC_BESR_PMA) & VIC_BESR_VME_BERR) != 0U) {
        io_write32(board, MERLIN_VME_VIC_BESR_PMA, 0U);
        return false;
    }
    uint32_t lane  = vme_addr & 3U;
    uint32_t shift = (size == 4U) ? 0U : (8U * (4U - (uint32_t)size - lane));
    uint32_t mask  = (size == 4U) ? UINT32_C(0xFFFFFFFF)
                                  : ((UINT32_C(1) << ((uint32_t)size * 8U)) - 1U);
    if (out_val != NULL) {
        *out_val = (io_read32(board, MERLIN_VME_POLLED_DATA_PMA) >> shift) & mask;
    }
    return true;
}

static bool ivfb_polled_write_try(MerlinBoard *board, uint32_t vme_addr, uint8_t size,
                                  uint32_t val) {
    uint32_t lane  = vme_addr & 3U;
    uint32_t shift = (size == 4U) ? 0U : (8U * (4U - (uint32_t)size - lane));
    io_write32(board, MERLIN_VME_VIC_BESR_PMA, 0U);
    io_write32(board, MERLIN_VME_VIC_AMOD_PMA, 0x09U);
    io_write32(board, MERLIN_VME_POLLED_AM_PMA, make_polled_am(size, true, false));
    io_write32(board, MERLIN_VME_POLLED_DATA_PMA, val << shift);
    io_write32(board, MERLIN_VME_POLLED_WRITE_PMA, vme_addr);
    if ((io_read32(board, MERLIN_VME_VIC_BESR_PMA) & VIC_BESR_VME_BERR) != 0U) {
        io_write32(board, MERLIN_VME_VIC_BESR_PMA, 0U);
        return false;
    }
    return true;
}

static void test_option_a_ivfb_nosync_vram_and_bswap32(void) {
    MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    IvoryMem    *mem   = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
    assert(board != NULL && mem != NULL);

    merlin_init(board, true);
    assert(ivory_mem_init(mem, 4096U, board) == IVORY_OK);

    uint32_t ivpv_slot = 99U, ivfb_slot = 99U;
    assert(vme_ivpv_attach(board, VME_IVPV_DEFAULT_BASE, &ivpv_slot) == IVORY_OK);
    assert(vme_ivfb_attach(board, VME_IVFB_DEFAULT_BASE, 2U, &ivfb_slot) == IVORY_OK);
    io_write32(board, MERLIN_VME_DIRECT_AM_PMA, VME_IVFB_DEFAULT_BASE >> 30);

    const uint32_t fb_base = VME_IVFB_DEFAULT_BASE;
    const uint32_t ctrl    = fb_base + VME_IVFB_CTRL_OFFSET;

    /* 1. VmeDeviceOps::is_nosync_vram predicate on IVFB vs IVPV */
    assert(vme_bus_is_nosync_vram(board->vme, fb_base + 0U) == true);
    assert(vme_bus_is_nosync_vram(board->vme, fb_base + VME_IVFB_HEAD_VRAM_SIZE - 4U) == true);
    assert(vme_bus_is_nosync_vram(board->vme, fb_base + VME_IVFB_VRAM_TOTAL_SIZE - 4U) == true);
    assert(vme_bus_is_nosync_vram(board->vme, ctrl + IVFB_REG_MAGIC) == false);
    assert(vme_bus_is_nosync_vram(board->vme, ctrl + IVFB_CURSOR_RAM_BASE) == false);
    assert(vme_bus_is_nosync_vram(board->vme, VME_IVPV_DEFAULT_BASE + PV_REG_MAGIC) == false);
    /* Direct PMA wrapper */
    assert(vme_bus_direct_pma_is_nosync_vram(board->vme,
                                             vme_direct_pma(fb_base + 0x100U, VME_SHUFFLE_NONE)) == true);
    assert(vme_bus_direct_pma_is_nosync_vram(board->vme,
                                             vme_direct_pma(ctrl + IVFB_REG_MAGIC, VME_SHUFFLE_NONE)) == false);
    /* Survives vme_bus_rebind_ops() hot-reload */
    vme_bus_rebind_ops(board->vme);
    assert(vme_bus_is_nosync_vram(board->vme, fb_base + 0x100U) == true);
    assert(vme_bus_is_nosync_vram(board->vme, ctrl + IVFB_REG_MAGIC) == false);

    /* 2. IVFB 32-bit bswap32 fast path: aligned, unaligned, and head-boundary offsets */
    uint32_t h0_last4 = fb_base + VME_IVFB_HEAD_VRAM_SIZE - 4U;
    uint32_t h1_base  = fb_base + VME_IVFB_HEAD_VRAM_SIZE;

    /* Aligned 32-bit direct write -> verify exact big-endian byte layout via 1-byte and 2-byte polled reads */
    direct_write32(mem, fb_base + 0x20U, VME_SHUFFLE_NONE, UINT32_C(0x11223344));
    assert(direct_read32(mem, fb_base + 0x20U, VME_SHUFFLE_NONE) == UINT32_C(0x11223344));
    uint32_t v32 = 0U, v16 = 0U, v8 = 0U;
    assert(ivfb_polled_read_try(board, fb_base + 0x20U, 4U, &v32) && v32 == UINT32_C(0x11223344));
    assert(ivfb_polled_read_try(board, fb_base + 0x20U, 1U, &v8) && v8 == 0x11U);
    assert(ivfb_polled_read_try(board, fb_base + 0x21U, 1U, &v8) && v8 == 0x22U);
    assert(ivfb_polled_read_try(board, fb_base + 0x22U, 1U, &v8) && v8 == 0x33U);
    assert(ivfb_polled_read_try(board, fb_base + 0x23U, 1U, &v8) && v8 == 0x44U);
    assert(ivfb_polled_read_try(board, fb_base + 0x22U, 2U, &v16) && v16 == 0x3344U);

    /* Unaligned 32-bit polled write/read at +0x21 (exercises unaligned memcpy+bswap32) */
    assert(ivfb_polled_write_try(board, fb_base + 0x21U, 4U, UINT32_C(0xAABBCCDD)));
    assert(ivfb_polled_read_try(board, fb_base + 0x21U, 4U, &v32) && v32 == UINT32_C(0xAABBCCDD));
    assert(direct_read32(mem, fb_base + 0x20U, VME_SHUFFLE_NONE) == UINT32_C(0x11AABBCC));
    assert(ivfb_polled_read_try(board, fb_base + 0x24U, 1U, &v8) && v8 == 0xDDU);

    /* Head-end edge: exact last 4 bytes succeed; crossing head boundary (last 3 bytes + 4B) fails! */
    direct_write32(mem, h0_last4, VME_SHUFFLE_NONE, UINT32_C(0xDEADBEEF));
    assert(direct_read32(mem, h0_last4, VME_SHUFFLE_NONE) == UINT32_C(0xDEADBEEF));
    assert(!ivfb_polled_write_try(board, h0_last4 + 1U, 4U, UINT32_C(0xCAFEBABE)));
    assert(!ivfb_polled_read_try(board, h0_last4 + 1U, 4U, &v32));

    /* Head 1 lazy allocation on first 32-bit write + zero-read before allocation */
    assert(direct_read32(mem, h1_base + 0x10U, VME_SHUFFLE_NONE) == 0U);
    direct_write32(mem, h1_base + 0x10U, VME_SHUFFLE_NONE, UINT32_C(0xCAFEBABE));
    assert(direct_read32(mem, h1_base + 0x10U, VME_SHUFFLE_NONE) == UINT32_C(0xCAFEBABE));

    ivory_mem_destroy(mem);
    merlin_destroy(board);
    free(mem);
    free(board);
    printf("PASS: test_option_a_ivfb_nosync_vram_and_bswap32\n");
}

int main(void) {
    test_ivpv_idle_yield_and_time();
    test_ivpv_multihead_mouse_and_irq_iack();
    test_ivpv_rpc_ring_clipboard_and_vma_mode();
    test_host_fs_dma_and_sandbox();
    test_sidecar_proxy_two_way_and_disconnect();
    test_ivfb_8bpp_32bpp_cursor_and_snapshot();
    test_top_of_vme_coexistence_with_framethrower_ccu();
    test_option_a_ivfb_nosync_vram_and_bswap32();
    printf("ALL test_vme_ivpv TESTS PASSED\n");
    return 0;
}
