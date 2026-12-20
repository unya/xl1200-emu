/*
 * SPDX-License-Identifier: MIT
 *
 * cpu_jit_x64_arena.c — W^X probe, 2 MiB THP slab arena & page publishing
 */

#include "cpu_jit_x64_stubs_internal.h"

#if defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE)

/* ========================================================================== *
 * 1. W^X PROBE & ARENA LIFECYCLE                                             *
 * ========================================================================== */

bool ivory_jit_probe_wx(void) {
    void *p = emu_os_jit_reserve(IVORY_JIT_PAGE_ALIGN);
    if (!p) {
        return false;
    }
    if (!emu_os_jit_commit_rw(p, IVORY_JIT_PAGE_ALIGN)) {
        emu_os_jit_release(p, IVORY_JIT_PAGE_ALIGN);
        return false;
    }
    /* Minimal test function: mov eax, 0x5A; ret */
    static const uint8_t k_probe_code[6] = { 0xB8U, 0x5AU, 0x00U, 0x00U, 0x00U, 0xC3U };
    memcpy(p, k_probe_code, sizeof(k_probe_code));
    if (!emu_os_jit_protect_rx(p, IVORY_JIT_PAGE_ALIGN)) {
        emu_os_jit_release(p, IVORY_JIT_PAGE_ALIGN);
        return false;
    }
    typedef uint32_t (*ProbeFn)(void);
    ProbeFn fn = NULL;
    memcpy(&fn, &p, sizeof(fn));
    uint32_t res = fn();
    emu_os_jit_release(p, IVORY_JIT_PAGE_ALIGN);
    return res == 0x5AU;
}

void ivory_jit_bump_l0_gen(IvoryJitState *jit) {
    if (!jit) {
        return;
    }
    jit->jit_l0_gen++;
    if (jit->jit_l0_gen == 0U) {
        for (uint32_t i = 0U; i < IVORY_JIT_L0_COUNT; i++) {
            jit->jit_l0[i].vpn = UINT32_MAX;
            jit->jit_l0[i].gen = 0U;
            jit->jit_l0[i].dpage = NULL;
            jit->jit_l0[i].slot_entries = NULL;
        }
        jit->jit_l0_gen = 1U;
    }
}

IvoryJitState *ivory_jit_create(void) {
#if defined(__linux__)
    size_t raw_sz = (size_t)IVORY_JIT_ARENA_SIZE + (size_t)IVORY_JIT_CHUNK_ALIGN;
#else
    size_t raw_sz = (size_t)IVORY_JIT_ARENA_SIZE;
#endif
    uint8_t *raw = (uint8_t *)emu_os_jit_reserve(raw_sz);
    if (!raw) {
        return NULL;
    }
#if defined(__linux__)
    uintptr_t mask = (uintptr_t)(IVORY_JIT_CHUNK_ALIGN - 1U);
    uint8_t *arena = (uint8_t *)(((uintptr_t)raw + mask) & ~mask);
#else
    uint8_t *arena = raw;
#endif
    emu_os_jit_advise_hugepage(arena, IVORY_JIT_ARENA_SIZE);
    IvoryJitState *jit = (IvoryJitState *)emu_aligned_alloc(64U, sizeof(IvoryJitState));
    if (!jit) {
        emu_os_jit_release(raw, raw_sz);
        return NULL;
    }
    jit->arena_raw_base = raw;
    jit->arena_raw_size = raw_sz;
    jit->arena_base = arena;
    jit->arena_cap = IVORY_JIT_ARENA_SIZE;
    jit->arena_used = IVORY_JIT_CODE_START_OFF;
    jit->arena_committed = 0U;
    jit->chunk_base_off = 0U;
    jit->chunk_end_off = 0U;
    jit->chunk_cursor = 0U;
    jit->jit_l0_gen = 1U;
    jit->jit_l0_inval_ep = UINT64_MAX;
    jit->jit_l0_cmap_ep = UINT64_MAX;
    jit->tramp_bound = 0U;
    for (uint32_t i = 0U; i < IVORY_JIT_L0_COUNT; i++) {
        jit->jit_l0[i].vpn = UINT32_MAX;
        jit->jit_l0[i].gen = 0U;
    }
    for (uint32_t s = 0U; s < IVORY_DCACHE_SETS; s++) {
        for (uint32_t w = 0U; w < IVORY_DCACHE_WAYS; w++) {
            jit->pages[s][w].ppn_tag = IVORY_DCACHE_EMPTY_PPN;
        }
    }
    return jit;
}

void ivory_jit_destroy(IvoryJitState *jit) {
    if (!jit) {
        return;
    }
    if (jit->arena_raw_base) {
        emu_os_jit_release(jit->arena_raw_base, jit->arena_raw_size);
        jit->arena_raw_base = NULL;
        jit->arena_raw_size = 0U;
        jit->arena_base = NULL;
    }
    emu_aligned_free(jit);
}

static void jit_reset_code_pages(IvoryJitState *jit) {
    if (!jit) {
        return;
    }
    if (jit->arena_used > IVORY_JIT_CODE_START_OFF && jit->arena_base != NULL) {
        uint32_t span = jit->arena_used - IVORY_JIT_CODE_START_OFF;
        (void)emu_os_jit_protect_rw(jit->arena_base + IVORY_JIT_CODE_START_OFF, span);
    }
    jit->arena_used = IVORY_JIT_CODE_START_OFF;
    jit->chunk_base_off = 0U;
    jit->chunk_end_off = 0U;
    jit->chunk_cursor = 0U;
    for (uint32_t s = 0U; s < IVORY_DCACHE_SETS; s++) {
        for (uint32_t w = 0U; w < IVORY_DCACHE_WAYS; w++) {
            IvoryJitPage *jp = &jit->pages[s][w];
            jp->code_base = NULL;
            jp->code_bytes = 0U;
            jp->ppn_tag = IVORY_DCACHE_EMPTY_PPN;
            jp->hit_count = 0U;
            jp->compiled = 0U;
            jp->compile_failed = 0U;
            jp->new_leader_pending = 0U;
            jp->code_epoch = 0U;
            memset(jp->ext_leaders, 0, sizeof(jp->ext_leaders));
        }
    }
    ivory_jit_bump_l0_gen(jit);
    jit->jit_l0_inval_ep = UINT64_MAX;
    jit->jit_l0_cmap_ep = UINT64_MAX;
}

void ivory_jit_flush(IvoryJitState *jit) {
    if (!jit) {
        return;
    }
    jit_reset_code_pages(jit);
    jit->arena_resets++;
}

void ivory_jit_invalidate_slot(IvoryJitState *jit, uint32_t set, uint32_t way) {
    if (!jit || set >= IVORY_DCACHE_SETS || way >= IVORY_DCACHE_WAYS) {
        return;
    }
    IvoryJitPage *jp = &jit->pages[set][way];
    if (jp->compiled || jp->hit_count != 0U || jp->compile_failed ||
        jp->new_leader_pending != 0U || jp->ppn_tag != IVORY_DCACHE_EMPTY_PPN) {
        void *const *entries = jp->slot_entries;
        jp->code_base = NULL;
        jp->code_bytes = 0U;
        jp->ppn_tag = IVORY_DCACHE_EMPTY_PPN;
        jp->hit_count = 0U;
        jp->compiled = 0U;
        jp->compile_failed = 0U;
        jp->new_leader_pending = 0U;
        jp->code_epoch = 0U;
        memset(jp->ext_leaders, 0, sizeof(jp->ext_leaders));
        for (uint32_t i = 0U; i < IVORY_JIT_L0_COUNT; i++) {
            if (jit->jit_l0[i].slot_entries == entries) {
                jit->jit_l0[i].gen = 0U;
                jit->jit_l0[i].dpage = NULL;
                jit->jit_l0[i].slot_entries = NULL;
            }
        }
    }
}

bool ivory_jit_publish_page(IvoryJitState *jit, IvoryJitPage *jp,
                            const uint8_t *scratch, uint32_t code_len,
                            const int32_t slot_offs[512],
                            const IvoryJitReloc *relocs, uint32_t num_relocs,
                            uint32_t ppn_tag, uint64_t code_epoch) {
    if (!jit || !jp || !scratch || !slot_offs || code_len == 0U ||
        code_len > IVORY_JIT_SCRATCH_CAP || !jit->arena_base) {
        return false;
    }
    uint32_t aligned = (code_len + (IVORY_JIT_CODE_ALIGN - 1U)) & ~(IVORY_JIT_CODE_ALIGN - 1U);
    if (aligned > (jit->arena_cap - IVORY_JIT_CODE_START_OFF)) {
        return false;
    }

    uint32_t chunk_off = 0U;
    uint32_t chunk_sz  = 0U;
    uint32_t off       = 0U;
    bool     new_chunk = false;

    if (jit->chunk_end_off > jit->chunk_base_off &&
        jit->chunk_cursor + aligned <= jit->chunk_end_off) {
        /* Pack into active W^X slab (RX -> RW -> RX; no JIT on stack) */
        chunk_off = jit->chunk_base_off;
        chunk_sz  = jit->chunk_end_off - jit->chunk_base_off;
        off       = jit->chunk_cursor;
        if (!emu_os_jit_protect_rw(jit->arena_base + chunk_off, chunk_sz)) {
            return false;
        }
    } else {
        new_chunk = true;
        chunk_sz = (aligned <= IVORY_JIT_CHUNK_ALIGN)
                       ? IVORY_JIT_CHUNK_ALIGN
                       : ((aligned + (IVORY_JIT_CHUNK_ALIGN - 1U)) &
                          ~(IVORY_JIT_CHUNK_ALIGN - 1U));
        if (chunk_sz > (jit->arena_cap - IVORY_JIT_CODE_START_OFF)) {
            return false;
        }
        if (jit->arena_used + chunk_sz > jit->arena_cap) {
            uint64_t saved_ext[8];
            memcpy(saved_ext, jp->ext_leaders, sizeof(saved_ext));
            jit_reset_code_pages(jit);
            memcpy(jp->ext_leaders, saved_ext, sizeof(saved_ext));
            jit->arena_resets++;
        }
        chunk_off = jit->arena_used;
        off       = chunk_off;
        if (chunk_off + chunk_sz > jit->arena_committed) {
            uint32_t commit_start =
                (chunk_off > jit->arena_committed) ? jit->arena_committed : chunk_off;
            uint32_t commit_len = (chunk_off + chunk_sz) - commit_start;
            if (!emu_os_jit_commit_rw(jit->arena_base + commit_start, commit_len)) {
                return false;
            }
            emu_os_jit_advise_hugepage(jit->arena_base + commit_start, commit_len);
            jit->arena_committed = chunk_off + chunk_sz;
            if (chunk_off < commit_start) {
                if (!emu_os_jit_protect_rw(jit->arena_base + chunk_off,
                                           commit_start - chunk_off)) {
                    return false;
                }
            }
        } else {
            if (!emu_os_jit_protect_rw(jit->arena_base + chunk_off, chunk_sz)) {
                return false;
            }
        }
    }

    uint8_t *chunk_ptr = jit->arena_base + chunk_off;
    uint8_t *dst       = jit->arena_base + off;
    memcpy(dst, scratch, code_len);
    if (new_chunk) {
        if (chunk_sz > code_len) {
            memset(dst + code_len, 0xCCU, chunk_sz - code_len); /* INT3 guard fill */
        }
    } else if (aligned > code_len) {
        memset(dst + code_len, 0xCCU, aligned - code_len);
    }

    for (uint32_t i = 0U; i < num_relocs; i++) {
        uint32_t poff = relocs[i].patch_off;
        if (poff + 4U > code_len || relocs[i].target_addr == NULL) {
            (void)emu_os_jit_protect_rx(chunk_ptr, chunk_sz);
            return false;
        }
        int64_t delta = (int64_t)(uintptr_t)relocs[i].target_addr -
                        (int64_t)(uintptr_t)(dst + poff + 4U);
        if (delta < INT32_MIN || delta > INT32_MAX) {
            (void)emu_os_jit_protect_rx(chunk_ptr, chunk_sz);
            return false;
        }
        int32_t rel32 = (int32_t)delta;
        memcpy(dst + poff, &rel32, 4U);
    }
    if (!emu_os_jit_protect_rx(chunk_ptr, chunk_sz)) {
        return false;
    }

    if (new_chunk) {
        jit->chunk_base_off = chunk_off;
        jit->chunk_end_off  = chunk_off + chunk_sz;
        jit->chunk_cursor   = off + aligned;
        jit->arena_used     = chunk_off + chunk_sz;
    } else {
        jit->chunk_cursor = off + aligned;
    }

    jp->code_base = dst;
    jp->code_bytes = aligned;
    jp->ppn_tag = ppn_tag;
    jp->code_epoch = code_epoch;
    jp->compiled = 1U;
    jp->compile_failed = 0U;
    jp->new_leader_pending = 0U;
    for (uint32_t s = 0U; s < 512U; s++) {
        int32_t so = slot_offs[s];
        jp->slot_entries[s] = (so >= 0 && (uint32_t)so < code_len) ? (void *)(dst + (uint32_t)so) : NULL;
    }
    jit->pages_compiled++;
    return true;
}


#else /* !defined(__x86_64__) || defined(IVORY_FORCE_PORTABLE) */

bool ivory_jit_probe_wx(void) { return false; }
IvoryJitState *ivory_jit_create(void) { return NULL; }
void ivory_jit_destroy(IvoryJitState *jit) { (void)jit; }
void ivory_jit_flush(IvoryJitState *jit) { (void)jit; }
void ivory_jit_invalidate_slot(IvoryJitState *jit, uint32_t set, uint32_t way) { (void)jit; (void)set; (void)way; }
bool ivory_jit_publish_page(IvoryJitState *jit, IvoryJitPage *jp,
                            const uint8_t *scratch, uint32_t code_len,
                            const int32_t slot_offs[512],
                            const IvoryJitReloc *relocs, uint32_t num_relocs,
                            uint32_t ppn_tag, uint64_t code_epoch) {
    (void)jit; (void)jp; (void)scratch; (void)code_len; (void)slot_offs;
    (void)relocs; (void)num_relocs; (void)ppn_tag; (void)code_epoch;
    return false;
}
void ivory_jit_bump_l0_gen(IvoryJitState *jit) { (void)jit; }

#endif /* __x86_64__ && !IVORY_FORCE_PORTABLE */
