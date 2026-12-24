/*
 * SPDX-License-Identifier: MIT
 *
 * cpu_jit_x64.c — Whole-page JIT compiler entrypoint & Stage 3.1 execution driver
 */

#include "cpu_jit_x64_internal.h"

#if defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE)

/* ========================================================================== *
 * 10. WHOLE-PAGE COMPILER ENTRYPOINT                                         *
 * ========================================================================== */

static void jit_flush_push_chunk(IvoryJitBuf *b, const uint32_t *rel8_patches,
                                 uint32_t cnt, JitReg dst_reg, int32_t base,
                                 uint32_t island_off) {
    if (cnt == 0U) {
        return;
    }
    uint32_t tgt = b->pos;
    for (uint32_t j = 0U; j < cnt; j++) {
        jit_patch_rel8(b, rel8_patches[j], tgt);
    }
    jit_pop(b, dst_reg);
    if (base == 128) {
        jit_sub_ri32(b, dst_reg, -128);
    } else if (base != 0) {
        jit_add_ri32(b, dst_reg, base);
    }
    jit_jmp_to(b, island_off);
}

static bool jit_compile_page_pass(IvoryJitState *jit, IvoryJitPage *jp,
                                  const IvoryDecodedPage *dp, JitPageCtx *pc,
                                  uint32_t ppn_tag, uint64_t code_epoch,
                                  uint32_t page_base_vma, bool seed_entries) {
    pc->slots = DPAGE_SLOTS(dp);
    pc->stubs = &jit->stubs;
    pc->num_relocs = 0U;
    pc->num_intra  = 0U;
    pc->num_bails  = 0U;
    pc->num_lb     = 0U;
    pc->num_bexit  = 0U;
    pc->overflowed = false;
    jb_init(&pc->jb, jit->scratch, IVORY_JIT_SCRATCH_CAP);
    for (uint32_t i = 0U; i < 512U; i++) {
        pc->slot_offs[i] = -1;
    }

    /* Emit only the 7 core islands at offset 0 (35 B vs 185 B); all 30 shared stubs
     * are called/jumped directly via rel32 relocs (max 2048/page, avg ~60/page)! */
    pc->isl_slow_bail               = jit_emit_island_jmp(pc, jit->stubs.slow_bail);
    pc->isl_cross_page              = jit_emit_island_jmp(pc, jit->stubs.cross_page);
    pc->isl_cross_page_chk_irq      = jit_emit_island_jmp(pc, jit->stubs.cross_page_chk_irq);
    pc->isl_exit_budget_slot        = jit_emit_island_jmp(pc, jit->stubs.exit_budget_slot);
    pc->isl_exit_budget_pc          = jit_emit_island_jmp(pc, jit->stubs.exit_budget_pc);
    pc->isl_exit_low_budget         = jit_emit_island_jmp(pc, jit->stubs.exit_low_budget);
    pc->isl_exit_new_leader         = jit_emit_island_jmp(pc, jit->stubs.exit_new_leader);
    pc->isl_stub_read_data          = UINT32_MAX;
    pc->isl_stub_write_ram          = UINT32_MAX;
    pc->isl_stub_aref_1             = UINT32_MAX;
    pc->isl_stub_block_write        = UINT32_MAX;
    pc->isl_stub_block_write_pair   = UINT32_MAX;
    pc->isl_stub_block_read         = UINT32_MAX;
    pc->isl_stub_block_read_test    = UINT32_MAX;
    pc->isl_stub_block_read_alu     = UINT32_MAX;
    pc->isl_stub_block_read_shift   = UINT32_MAX;
    pc->isl_stub_car                = UINT32_MAX;
    pc->isl_stub_cdr                = UINT32_MAX;
    pc->isl_stub_memory_read        = UINT32_MAX;
    pc->isl_stub_memory_read_address = UINT32_MAX;
    pc->isl_stub_memory_write       = UINT32_MAX;
    pc->isl_stub_p_dpb              = UINT32_MAX;
    pc->isl_stub_push_lexical_var   = UINT32_MAX;
    pc->isl_stub_stack_blt_address  = UINT32_MAX;
    pc->isl_stub_fast_aref_1        = UINT32_MAX;
    pc->isl_stub_fw_call_indirect   = UINT32_MAX;
    pc->isl_stub_start_call         = UINT32_MAX;
    pc->isl_stub_rplaca             = UINT32_MAX;
    pc->isl_stub_rplacd             = UINT32_MAX;
    pc->isl_stub_rgetf              = UINT32_MAX;
    pc->isl_stub_aset_1             = UINT32_MAX;
    pc->isl_stub_store_conditional  = UINT32_MAX;
    pc->isl_stub_push_instance_var  = UINT32_MAX;
    pc->isl_stub_take_values        = UINT32_MAX;
    pc->isl_stub_finish_call_n      = UINT32_MAX;
    pc->isl_stub_return_single      = UINT32_MAX;
    pc->isl_stub_return_multiple    = UINT32_MAX;

    /* Pass 1: identify all leaders (ext_leaders + optional OP_ENTRY_REST_* seeds) */
    jit_find_leaders(pc, jp->ext_leaders, seed_entries, page_base_vma);

    /* Pass 2 + Pass 3 (Hot Region): compile all leader basic blocks contiguously,
     * eliding fall-through jumps when a block ends by jumping to the next leader! */
    uint16_t leader_list[512];
    uint32_t num_leaders = 0U;
    for (uint32_t s = 0U; s < 512U; s++) {
        if (pc->is_leader[s]) {
            leader_list[num_leaders++] = (uint16_t)s;
        }
    }
    JitBlock blk;
    for (uint32_t i = 0U; i < num_leaders; i++) {
        int32_t next_ldr = (i + 1U < num_leaders) ? (int32_t)leader_list[i + 1U] : -1;
        jit_build_block(pc, leader_list[i], &blk);
        jit_emit_block(pc, &blk, next_ldr);
        if (pc->jb.oom || pc->overflowed) {
            break;
        }
    }

    /* Cold Tail 1: ultra-compact 4-byte non-leader stubs (push imm8 + jmp rel8, 31/chunk!) */
    if (!pc->jb.oom && !pc->overflowed) {
        uint32_t rel8_patches[31];
        uint32_t chunk_cnt = 0U;
        for (uint32_t s = 0U; s < 256U; s++) {
            if (pc->slot_offs[s] < 0) {
                pc->slot_offs[s] = (int32_t)pc->jb.pos;
                jit_push_i8(&pc->jb, (int8_t)((int32_t)s - 128));
                rel8_patches[chunk_cnt++] = jit_jmp_rel8_ph(&pc->jb);
                if (chunk_cnt == 31U) {
                    jit_flush_push_chunk(&pc->jb, rel8_patches, chunk_cnt,
                                         JREG_R8, 128, pc->isl_exit_new_leader);
                    chunk_cnt = 0U;
                }
            }
        }
        jit_flush_push_chunk(&pc->jb, rel8_patches, chunk_cnt,
                             JREG_R8, 128, pc->isl_exit_new_leader);
        chunk_cnt = 0U;
        for (uint32_t s = 256U; s < 512U; s++) {
            if (pc->slot_offs[s] < 0) {
                pc->slot_offs[s] = (int32_t)pc->jb.pos;
                jit_push_i8(&pc->jb, (int8_t)((int32_t)s - 384));
                rel8_patches[chunk_cnt++] = jit_jmp_rel8_ph(&pc->jb);
                if (chunk_cnt == 31U) {
                    jit_flush_push_chunk(&pc->jb, rel8_patches, chunk_cnt,
                                         JREG_R8, 384, pc->isl_exit_new_leader);
                    chunk_cnt = 0U;
                }
            }
        }
        jit_flush_push_chunk(&pc->jb, rel8_patches, chunk_cnt,
                             JREG_R8, 384, pc->isl_exit_new_leader);
    }

    /* Cold Tail 2: O(1) hash-deduplicated mid-block bailout stubs (4B for k==0, 8B chunked for k>0) */
    if (!pc->jb.oom && !pc->overflowed && pc->num_bails > 0U) {
        uint32_t ht_key[2048];
        uint16_t ht_uid[2048];
        uint32_t uniq_bi[2048];
        uint32_t uniq_off[2048];
        uint16_t bail_uid[JIT_MAX_BAIL_FIXUPS];
        uint32_t num_uniq = 0U;
        memset(ht_key, 0xFF, sizeof(ht_key));
        for (uint32_t i = 0U; i < pc->num_bails; i++) {
            uint32_t bi = pc->bails[i].bail_info;
            uint32_t h = (bi ^ (bi >> 11) ^ (bi >> 16)) & 2047U;
            uint16_t uid = UINT16_MAX;
            for (uint32_t probe = 0U; probe < 2048U; probe++) {
                uint32_t idx = (h + probe) & 2047U;
                if (ht_key[idx] == bi) {
                    uid = ht_uid[idx];
                    break;
                }
                if (ht_key[idx] == UINT32_MAX) {
                    if (num_uniq < 2048U) {
                        uid = (uint16_t)num_uniq++;
                        uniq_bi[uid] = bi;
                        ht_key[idx] = bi;
                        ht_uid[idx] = uid;
                    }
                    break;
                }
            }
            bail_uid[i] = uid;
        }

        uint32_t rel8_patches[31];
        uint32_t chunk_cnt = 0U;
        /* Pass 2a: k == 0, slot 0..255 (4B/entry) */
        for (uint32_t u = 0U; u < num_uniq; u++) {
            if (uniq_bi[u] < 256U) {
                uniq_off[u] = pc->jb.pos;
                jit_push_i8(&pc->jb, (int8_t)((int32_t)uniq_bi[u] - 128));
                rel8_patches[chunk_cnt++] = jit_jmp_rel8_ph(&pc->jb);
                if (chunk_cnt == 31U) {
                    jit_flush_push_chunk(&pc->jb, rel8_patches, chunk_cnt,
                                         JREG_R8, 128, pc->isl_slow_bail);
                    chunk_cnt = 0U;
                }
            }
        }
        jit_flush_push_chunk(&pc->jb, rel8_patches, chunk_cnt,
                             JREG_R8, 128, pc->isl_slow_bail);

        /* Pass 2b: k == 0, slot 256..511 (4B/entry) */
        chunk_cnt = 0U;
        for (uint32_t u = 0U; u < num_uniq; u++) {
            if (uniq_bi[u] >= 256U && uniq_bi[u] < 512U) {
                uniq_off[u] = pc->jb.pos;
                jit_push_i8(&pc->jb, (int8_t)((int32_t)uniq_bi[u] - 384));
                rel8_patches[chunk_cnt++] = jit_jmp_rel8_ph(&pc->jb);
                if (chunk_cnt == 31U) {
                    jit_flush_push_chunk(&pc->jb, rel8_patches, chunk_cnt,
                                         JREG_R8, 384, pc->isl_slow_bail);
                    chunk_cnt = 0U;
                }
            }
        }
        jit_flush_push_chunk(&pc->jb, rel8_patches, chunk_cnt,
                             JREG_R8, 384, pc->isl_slow_bail);

        /* Pass 2c: k > 0 (8B/entry, 14/chunk -> jmp isl_slow_bail) */
        chunk_cnt = 0U;
        for (uint32_t u = 0U; u < num_uniq; u++) {
            if (uniq_bi[u] >= 512U) {
                uniq_off[u] = pc->jb.pos;
                jit_mov_ri32(&pc->jb, JREG_R8, uniq_bi[u]);
                rel8_patches[chunk_cnt++] = jit_jmp_rel8_ph(&pc->jb);
                if (chunk_cnt == 14U) {
                    uint32_t tgt = pc->jb.pos;
                    for (uint32_t j = 0U; j < chunk_cnt; j++) {
                        jit_patch_rel8(&pc->jb, rel8_patches[j], tgt);
                    }
                    jit_jmp_to(&pc->jb, pc->isl_slow_bail);
                    chunk_cnt = 0U;
                }
            }
        }
        if (chunk_cnt > 0U) {
            uint32_t tgt = pc->jb.pos;
            for (uint32_t j = 0U; j < chunk_cnt; j++) {
                jit_patch_rel8(&pc->jb, rel8_patches[j], tgt);
            }
            jit_jmp_to(&pc->jb, pc->isl_slow_bail);
        }

        for (uint32_t i = 0U; i < pc->num_bails; i++) {
            uint32_t stub_pos;
            if (bail_uid[i] != UINT16_MAX) {
                stub_pos = uniq_off[bail_uid[i]];
            } else {
                stub_pos = pc->jb.pos;
                jit_mov_ri32(&pc->jb, JREG_R8, pc->bails[i].bail_info);
                jit_jmp_to(&pc->jb, pc->isl_slow_bail);
            }
            jit_patch_rel32(&pc->jb, pc->bails[i].patch_off, stub_pos);
        }
    }

    /* Cold Tail 3: compact 4-byte low-budget handoff stubs (31/chunk) */
    if (!pc->jb.oom && !pc->overflowed && pc->num_lb > 0U) {
        uint32_t rel8_patches[31];
        uint32_t chunk_cnt = 0U;
        for (uint32_t i = 0U; i < pc->num_lb; i++) {
            uint32_t s = (uint32_t)pc->lb_fixups[i].slot;
            if (s < 256U) {
                uint32_t stub_pos = pc->jb.pos;
                jit_push_i8(&pc->jb, (int8_t)((int32_t)s - 128));
                rel8_patches[chunk_cnt++] = jit_jmp_rel8_ph(&pc->jb);
                jit_patch_rel32(&pc->jb, pc->lb_fixups[i].patch_off, stub_pos);
                if (chunk_cnt == 31U) {
                    jit_flush_push_chunk(&pc->jb, rel8_patches, chunk_cnt,
                                         JREG_R8, 128, pc->isl_exit_low_budget);
                    chunk_cnt = 0U;
                }
            }
        }
        jit_flush_push_chunk(&pc->jb, rel8_patches, chunk_cnt,
                             JREG_R8, 128, pc->isl_exit_low_budget);
        chunk_cnt = 0U;
        for (uint32_t i = 0U; i < pc->num_lb; i++) {
            uint32_t s = (uint32_t)pc->lb_fixups[i].slot;
            if (s >= 256U) {
                uint32_t stub_pos = pc->jb.pos;
                jit_push_i8(&pc->jb, (int8_t)((int32_t)s - 384));
                rel8_patches[chunk_cnt++] = jit_jmp_rel8_ph(&pc->jb);
                jit_patch_rel32(&pc->jb, pc->lb_fixups[i].patch_off, stub_pos);
                if (chunk_cnt == 31U) {
                    jit_flush_push_chunk(&pc->jb, rel8_patches, chunk_cnt,
                                         JREG_R8, 384, pc->isl_exit_low_budget);
                    chunk_cnt = 0U;
                }
            }
        }
        jit_flush_push_chunk(&pc->jb, rel8_patches, chunk_cnt,
                             JREG_R8, 384, pc->isl_exit_low_budget);
    }

    /* Cold Tail 4: O(1) hash-deduplicated 4-byte budget-exit-slot stubs */
    if (!pc->jb.oom && !pc->overflowed && pc->num_bexit > 0U) {
        int32_t  ht_key[512];
        uint16_t ht_uid[512];
        int32_t  uniq_ns[512];
        uint32_t uniq_off[512];
        uint16_t bexit_uid[JIT_MAX_BEXIT_FIXUPS];
        uint32_t num_uniq = 0U;
        for (uint32_t k = 0U; k < 512U; k++) {
            ht_key[k] = INT32_MIN;
        }
        for (uint32_t i = 0U; i < pc->num_bexit; i++) {
            int32_t ns = pc->bexit[i].next_slot;
            uint32_t h = ((uint32_t)ns) & 511U;
            uint16_t uid = UINT16_MAX;
            for (uint32_t probe = 0U; probe < 512U; probe++) {
                uint32_t idx = (h + probe) & 511U;
                if (ht_key[idx] == ns) {
                    uid = ht_uid[idx];
                    break;
                }
                if (ht_key[idx] == INT32_MIN) {
                    if (num_uniq < 512U) {
                        uid = (uint16_t)num_uniq++;
                        uniq_ns[uid] = ns;
                        ht_key[idx] = ns;
                        ht_uid[idx] = uid;
                    }
                    break;
                }
            }
            bexit_uid[i] = uid;
        }

        uint32_t rel8_patches[31];
        uint32_t chunk_cnt = 0U;
        for (uint32_t u = 0U; u < num_uniq; u++) {
            if (uniq_ns[u] >= -1 && uniq_ns[u] <= 254) {
                uniq_off[u] = pc->jb.pos;
                jit_push_i8(&pc->jb, (int8_t)(uniq_ns[u] - 127));
                rel8_patches[chunk_cnt++] = jit_jmp_rel8_ph(&pc->jb);
                if (chunk_cnt == 31U) {
                    jit_flush_push_chunk(&pc->jb, rel8_patches, chunk_cnt,
                                         JREG_RAX, 127, pc->isl_exit_budget_slot);
                    chunk_cnt = 0U;
                }
            }
        }
        jit_flush_push_chunk(&pc->jb, rel8_patches, chunk_cnt,
                             JREG_RAX, 127, pc->isl_exit_budget_slot);

        chunk_cnt = 0U;
        for (uint32_t u = 0U; u < num_uniq; u++) {
            if (uniq_ns[u] >= 255 && uniq_ns[u] <= 510) {
                uniq_off[u] = pc->jb.pos;
                jit_push_i8(&pc->jb, (int8_t)(uniq_ns[u] - 383));
                rel8_patches[chunk_cnt++] = jit_jmp_rel8_ph(&pc->jb);
                if (chunk_cnt == 31U) {
                    jit_flush_push_chunk(&pc->jb, rel8_patches, chunk_cnt,
                                         JREG_RAX, 383, pc->isl_exit_budget_slot);
                    chunk_cnt = 0U;
                }
            }
        }
        jit_flush_push_chunk(&pc->jb, rel8_patches, chunk_cnt,
                             JREG_RAX, 383, pc->isl_exit_budget_slot);

        for (uint32_t u = 0U; u < num_uniq; u++) {
            if (uniq_ns[u] < -1 || uniq_ns[u] > 510) {
                uniq_off[u] = pc->jb.pos;
                jit_mov_ri32(&pc->jb, JREG_RAX, (uint32_t)uniq_ns[u]);
                jit_jmp_to(&pc->jb, pc->isl_exit_budget_slot);
            }
        }

        for (uint32_t i = 0U; i < pc->num_bexit; i++) {
            uint32_t stub_pos;
            if (bexit_uid[i] != UINT16_MAX) {
                stub_pos = uniq_off[bexit_uid[i]];
            } else {
                stub_pos = pc->jb.pos;
                jit_mov_ri32(&pc->jb, JREG_RAX, (uint32_t)pc->bexit[i].next_slot);
                jit_jmp_to(&pc->jb, pc->isl_exit_budget_slot);
            }
            jit_patch_rel32(&pc->jb, pc->bexit[i].patch_off, stub_pos);
        }
    }

    /* Patch all intra-page leader branch fixups */
    if (!pc->jb.oom && !pc->overflowed) {
        for (uint32_t i = 0U; i < pc->num_intra; i++) {
            int32_t tgt_off = pc->slot_offs[pc->intra[i].target_slot];
            if (tgt_off < 0) {
                pc->overflowed = true;
                break;
            }
            jit_patch_rel32(&pc->jb, pc->intra[i].patch_off, (uint32_t)tgt_off);
        }
    }

    if (pc->jb.oom || pc->overflowed) {
        return false;
    }
    return ivory_jit_publish_page(jit, jp, pc->jb.buf, pc->jb.pos, pc->slot_offs,
                                  pc->relocs, pc->num_relocs, ppn_tag, code_epoch);
}

static bool jit_compile_page(IvoryJitState *jit, IvoryJitPage *jp,
                             const IvoryDecodedPage *dp, uint32_t ppn_tag,
                             uint64_t code_epoch, uint32_t page_base_vma) {
    JitPageCtx *pc = (JitPageCtx *)malloc(sizeof(JitPageCtx));
    if (pc == NULL) {
        return false;
    }
    bool ok = jit_compile_page_pass(jit, jp, dp, pc, ppn_tag, code_epoch, page_base_vma, false);
    if (ok) {
        jp->new_leader_pending = 0U;
    } else {
        jp->compile_failed = 1U;
    }

    free(pc);
    return ok;
}

/* ========================================================================== *
 * 11. STAGE 3.1 JIT EXECUTION DRIVER                                         *
 * ========================================================================== */

static inline void jit_ctx_flush_timers(IvoryAsmLoopCtx *ctx, IvoryCpu *cpu, MerlinBoard *board) {
    uint64_t now_us = cpu->cycle_count >> 2;
    if (now_us > ctx->flushed_us) {
        uint64_t delta_us = now_us - ctx->flushed_us;
        ctx->flushed_us = now_us;
        if (!cpu->external_clock) {
            if (board != NULL) {
                merlin_tick(board, cpu, delta_us);
            } else {
                cpu->microsecond_clock += (uint32_t)delta_us;
            }
        }
    }
}

static inline void jit_dcache_bump_asm_l0_gen(IvoryDcache *dcache) {
    if (++dcache->asm_l0_gen == 0U) {
        for (uint32_t i = 0U; i < IVORY_ASM_L0_PAGES_COUNT; i++) {
            dcache->asm_l0[i].gen = 0U;
        }
        dcache->asm_l0_gen = 1U;
    }
}

static inline void jit_dcache_ensure_ready(const IvoryCpu *cpu, IvoryMem *mem,
                                           IvoryDcache *dcache) {
    if (IVORY_UNLIKELY(dcache->core_cookie != (uintptr_t)&ivory_dcache_flush)) {
        memset(dcache->ic_map_cache, 0, sizeof(dcache->ic_map_cache));
        memset(dcache->ic_map_plru, 0, sizeof(dcache->ic_map_plru));
        if (dcache->jit != NULL) {
            ivory_jit_destroy(dcache->jit);
            dcache->jit = NULL;
        }
        ivory_dcache_flush(dcache);
        dcache->cached_zone_oldspace = cpu->zone_oldspace;
        dcache->cached_ephemeral_oldspace = cpu->ephemeral_oldspace;
    } else if (IVORY_UNLIKELY(dcache->cached_zone_oldspace != cpu->zone_oldspace ||
                              dcache->cached_ephemeral_oldspace != cpu->ephemeral_oldspace)) {
        bool zc = (dcache->cached_zone_oldspace != cpu->zone_oldspace);
        bool ec = (dcache->cached_ephemeral_oldspace != cpu->ephemeral_oldspace);
        (void)ivory_dcache_invalidate_oldspace(dcache, zc, ec);
        dcache->cached_zone_oldspace = cpu->zone_oldspace;
        dcache->cached_ephemeral_oldspace = cpu->ephemeral_oldspace;
    }
    if (IVORY_UNLIKELY(mem->code_map_epoch == 0U)) {
        mem->code_map_epoch = ++dcache->next_zero_epoch;
    }
}

static IvoryStatus jit_run_threaded_fallback(IvoryAsmLoopCtx *actx, IvoryCpu *cpu,
                                             MerlinBoard *board, uint64_t budget,
                                             uint64_t *steps_io) {
    (void)board;
    uint64_t before = cpu->instr_count;
    IvoryStatus st = ivory_cpu_run_threaded_slice(cpu, budget > 0U ? budget : 1U,
                                                  &actx->flushed_us,
                                                  &actx->horizon_target_us);
    *steps_io += (cpu->instr_count - before);
    return st;
}

IvoryStatus ivory_cpu_run_jit_x64_driver(IvoryCpu *cpu, uint64_t max_steps) {
    static const uint32_t k_zero_irq = 0U; /* pure .rodata sentinel */

    if (IVORY_UNLIKELY(cpu == NULL || cpu->mem == NULL || cpu->mem->dcache == NULL)) {
        return ivory_cpu_run_asm_fallback(cpu, max_steps);
    }

    IvoryMem *mem = cpu->mem;
    IvoryDcache *dcache = mem->dcache;
    MerlinBoard *board = mem->board;

    jit_dcache_ensure_ready(cpu, mem, dcache);

    if (IVORY_UNLIKELY(dcache->jit == NULL)) {
        dcache->jit = ivory_jit_create();
        if (dcache->jit == NULL) {
            return ivory_cpu_run_asm_fallback(cpu, max_steps);
        }
    }
    IvoryJitState *jit = dcache->jit;
    if (IVORY_UNLIKELY(!ivory_jit_emit_stubs(jit, ivory_cpu_slow_trampoline))) {
        return ivory_cpu_run_asm_fallback(cpu, max_steps);
    }

    IvoryIcL0Entry *ic_l0 = dcache->ic_l0;
    IvoryAsmL0Page *asm_l0 = dcache->asm_l0;

    if (IVORY_UNLIKELY(mem->code_map_epoch != dcache->asm_l0_code_map_epoch ||
                       dcache->inval_epoch != dcache->asm_l0_inval_epoch)) {
        jit_dcache_bump_asm_l0_gen(dcache);
        dcache->asm_l0_code_map_epoch = mem->code_map_epoch;
        dcache->asm_l0_inval_epoch = dcache->inval_epoch;
    }
    if (IVORY_UNLIKELY(mem->code_map_epoch != jit->jit_l0_cmap_ep ||
                       dcache->inval_epoch != jit->jit_l0_inval_ep)) {
        ivory_jit_bump_l0_gen(jit);
        jit->jit_l0_cmap_ep = mem->code_map_epoch;
        jit->jit_l0_inval_ep = dcache->inval_epoch;
    }

    uint64_t steps = 0U;
    IvoryJitLoopCtx jctx;
    memset(&jctx, 0, sizeof(jctx));
    jctx.asm_ctx.cpu = cpu;
    jctx.asm_ctx.irq_active_ptr = (board != NULL) ? &board->irq_active_cached : &k_zero_irq;
    jctx.asm_ctx.l0_gen = dcache->asm_l0_gen;
    jctx.asm_ctx.l0_pages = asm_l0;
    jctx.asm_ctx.flushed_us = cpu->cycle_count >> 2;
    jctx.asm_ctx.horizon_target_us = ivory_cpu_compute_horizon_us(cpu, board, jctx.asm_ctx.flushed_us);
    jctx.jit_l0 = jit->jit_l0;
    jctx.jit_l0_gen = jit->jit_l0_gen;

    for (;;) {
        if (IVORY_UNLIKELY(board != NULL && board->console.kbd_nmi_pending)) {
            ivory_cpu_service_kbd_nmi(cpu, board);
        }
        if (IVORY_UNLIKELY(cpu->halted)) {
            jit_ctx_flush_timers(&jctx.asm_ctx, cpu, board);
            return (cpu->last_status == IVORY_ERR_DOUBLE_FAULT) ? IVORY_ERR_DOUBLE_FAULT : IVORY_HALTED;
        }
        if (IVORY_UNLIKELY(max_steps > 0U && steps >= max_steps)) {
            jit_ctx_flush_timers(&jctx.asm_ctx, cpu, board);
            return IVORY_OK;
        }
        if (IVORY_UNLIKELY(board != NULL && board->pv_idle_yield_us != 0U)) {
            jit_ctx_flush_timers(&jctx.asm_ctx, cpu, board);
            return IVORY_OK;
        }

        if (IVORY_UNLIKELY(!cpu->external_clock &&
                           (cpu->cycle_count >> 2) >= jctx.asm_ctx.horizon_target_us)) {
            jit_ctx_flush_timers(&jctx.asm_ctx, cpu, board);
            jctx.asm_ctx.horizon_target_us =
                ivory_cpu_compute_horizon_us(cpu, board, jctx.asm_ctx.flushed_us);
        }

        if (IVORY_UNLIKELY(board != NULL && board->dma_service_pending != 0U)) {
            merlin_service_dma(board, cpu);
        }

        /* Asynchronous interrupts / preempt / trace pending before fetch */
        if (IVORY_LIKELY(!cpu->cr.bits.call_started)) {
            if (IVORY_UNLIKELY((board != NULL && board->irq_active_cached != 0U) ||
                               (cpu->preempt_reg & 0x01U) != 0U ||
                               cpu->cr.bits.trace_pending != 0U)) {
                IvoryStatus irq_st = IVORY_OK;
                bool took_irq = false;
                cpu->macro_sp = cpu->sp;
                if (board != NULL && board->irq_active_cached != 0U) {
                    if (merlin_high_prio_irq_asserted(board) &&
                        cpu->cr.bits.trap_mode <= IVORY_TRAP_MODE_EXTRA_STACK) {
                        irq_st = ivory_cpu_take_trap(cpu, IVORY_TRAP_HIGH_PRIO_SEQ_BREAK,
                                                     (uint32_t)cpu->pc.q.pointer, 0U, false);
                        took_irq = true;
                    } else if (merlin_low_prio_irq_asserted(board) &&
                               cpu->cr.bits.trap_mode == IVORY_TRAP_MODE_EMULATOR) {
                        irq_st = ivory_cpu_take_trap(cpu, IVORY_TRAP_LOW_PRIO_SEQ_BREAK,
                                                     (uint32_t)cpu->pc.q.pointer, 0U, false);
                        took_irq = true;
                    }
                }
                if (!took_irq && (cpu->preempt_reg & 0x01U) != 0U &&
                    cpu->cr.bits.trap_mode == IVORY_TRAP_MODE_EMULATOR) {
                    irq_st = ivory_cpu_take_trap(cpu, IVORY_TRAP_PREEMPT_REQUEST,
                                                 (uint32_t)cpu->pc.q.pointer, 0U, false);
                    took_irq = true;
                }
                if (!took_irq && cpu->cr.bits.trace_pending != 0U) {
                    cpu->cr.bits.trace_pending = 0U;
                    irq_st = ivory_cpu_take_trap(cpu, IVORY_TRAP_TRACE,
                                                 (uint32_t)cpu->pc.q.pointer, 0U, false);
                    took_irq = true;
                }
                if (took_irq) {
                    steps++;
                    if (IVORY_UNLIKELY(irq_st != IVORY_OK && irq_st != IVORY_TRAP_TAKEN)) {
                        jit_ctx_flush_timers(&jctx.asm_ctx, cpu, board);
                        return irq_st;
                    }
                    continue;
                }
            }
        }

        /* Single-step fallback if trace/watchpoints active */
        if (IVORY_UNLIKELY(cpu->trace_enabled || mem->num_watchpoints != 0U ||
                           (cpu->cr.raw & UINT32_C(0x38000000)) != 0U)) {
            jit_ctx_flush_timers(&jctx.asm_ctx, cpu, board);
            IvoryStatus fb_st = ivory_cpu_step(cpu);
            jctx.asm_ctx.flushed_us = cpu->cycle_count >> 2;
            jctx.asm_ctx.horizon_target_us =
                ivory_cpu_compute_horizon_us(cpu, board, jctx.asm_ctx.flushed_us);
            steps++;
            if (IVORY_UNLIKELY(fb_st != IVORY_OK && fb_st != IVORY_TRAP_TAKEN)) {
                return fb_st;
            }
            continue;
        }

        IvoryDataType pc_dtp = (IvoryDataType)cpu->pc.q.data_type;
        if (IVORY_UNLIKELY(pc_dtp != DTP_EVEN_PC && pc_dtp != DTP_ODD_PC)) {
            cpu->macro_sp = cpu->sp;
            IvoryStatus trap_st = ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR,
                                                      (uint32_t)cpu->pc.q.pointer,
                                                      IVORY_REV4_USTATE_I_STAGE_ERROR, false);
            steps++;
            if (IVORY_UNLIKELY(trap_st != IVORY_OK && trap_st != IVORY_TRAP_TAKEN)) {
                jit_ctx_flush_timers(&jctx.asm_ctx, cpu, board);
                return trap_st;
            }
            continue;
        }

        uint32_t fetch_vma = (uint32_t)cpu->pc.q.pointer;
        uint32_t vpn = fetch_vma >> IVORY_PAGE_OFFSET_BITS;
        IvoryIcL0Entry *ic_ent = &ic_l0[vpn & IVORY_IC_L0_PAGES_MASK];
        const IvoryWord *raw_page = ic_ent->page;
        uint32_t ppn_tag = ic_ent->ppn_tag;
        if (IVORY_UNLIKELY(raw_page == NULL || ic_ent->vpn != vpn ||
                           ic_ent->epoch != mem->code_map_epoch)) {
            uint64_t resolved_epoch = 0U;
            ppn_tag = IVORY_DCACHE_EMPTY_PPN;
            raw_page = ivory_mem_resolve_icache_page(cpu, fetch_vma, &resolved_epoch, &ppn_tag);
            ic_ent->page = raw_page;
            ic_ent->vpn = (raw_page != NULL) ? vpn : UINT32_MAX;
            ic_ent->epoch = resolved_epoch;
            ic_ent->ppn_tag = ppn_tag;
        }
        if (IVORY_UNLIKELY(raw_page == NULL)) {
            jit_ctx_flush_timers(&jctx.asm_ctx, cpu, board);
            IvoryStatus fb_st = ivory_cpu_step(cpu);
            jctx.asm_ctx.flushed_us = cpu->cycle_count >> 2;
            jctx.asm_ctx.horizon_target_us =
                ivory_cpu_compute_horizon_us(cpu, board, jctx.asm_ctx.flushed_us);
            steps++;
            if (IVORY_UNLIKELY(fb_st != IVORY_OK && fb_st != IVORY_TRAP_TAKEN)) {
                return fb_st;
            }
            continue;
        }

        /* Keep both ASM L0 and JIT L0 synchronized with code_map_epoch & inval_epoch */
        if (IVORY_UNLIKELY(mem->code_map_epoch != dcache->asm_l0_code_map_epoch ||
                           dcache->inval_epoch != dcache->asm_l0_inval_epoch)) {
            jit_dcache_bump_asm_l0_gen(dcache);
            dcache->asm_l0_code_map_epoch = mem->code_map_epoch;
            dcache->asm_l0_inval_epoch = dcache->inval_epoch;
        }
        if (IVORY_UNLIKELY(mem->code_map_epoch != jit->jit_l0_cmap_ep ||
                           dcache->inval_epoch != jit->jit_l0_inval_ep)) {
            ivory_jit_bump_l0_gen(jit);
            jit->jit_l0_cmap_ep = mem->code_map_epoch;
            jit->jit_l0_inval_ep = dcache->inval_epoch;
        }

        if (IVORY_UNLIKELY(dcache->cached_zone_oldspace != cpu->zone_oldspace ||
                           dcache->cached_ephemeral_oldspace != cpu->ephemeral_oldspace)) {
            bool zc = (dcache->cached_zone_oldspace != cpu->zone_oldspace);
            bool ec = (dcache->cached_ephemeral_oldspace != cpu->ephemeral_oldspace);
            bool any = ivory_dcache_invalidate_oldspace(dcache, zc, ec);
            dcache->cached_zone_oldspace = cpu->zone_oldspace;
            dcache->cached_ephemeral_oldspace = cpu->ephemeral_oldspace;
            if (any) {
                jit_dcache_bump_asm_l0_gen(dcache);
                dcache->asm_l0_inval_epoch = dcache->inval_epoch;
                ivory_jit_bump_l0_gen(jit);
                jit->jit_l0_inval_ep = dcache->inval_epoch;
            }
        }

        IvoryDecodedPage *dp = ivory_dcache_lookup_or_decode(
            dcache, ppn_tag, raw_page, cpu->zone_oldspace, cpu->ephemeral_oldspace);
        if (IVORY_UNLIKELY(dp == NULL)) {
            jit_ctx_flush_timers(&jctx.asm_ctx, cpu, board);
            IvoryStatus fb_st = ivory_cpu_step(cpu);
            jctx.asm_ctx.flushed_us = cpu->cycle_count >> 2;
            jctx.asm_ctx.horizon_target_us =
                ivory_cpu_compute_horizon_us(cpu, board, jctx.asm_ctx.flushed_us);
            steps++;
            if (IVORY_UNLIKELY(fb_st != IVORY_OK && fb_st != IVORY_TRAP_TAKEN)) {
                return fb_st;
            }
            continue;
        }

        uintptr_t dp_idx = (uintptr_t)(dp - &dcache->pages[0]);
        uint32_t set = (uint32_t)(dp_idx / IVORY_DCACHE_WAYS);
        uint32_t way = (uint32_t)(dp_idx % IVORY_DCACHE_WAYS);
        IvoryJitPage *jp = &jit->pages[set][way];

        if (jp->ppn_tag != ppn_tag) {
            jp->ppn_tag = ppn_tag;
            jp->hit_count = 0U;
            jp->compiled = 0U;
            jp->compile_failed = 0U;
            jp->new_leader_pending = 0U;
            memset(jp->ext_leaders, 0, sizeof(jp->ext_leaders));
        }

        uint32_t slot_idx = ((fetch_vma & 0xFFU) << 1) | ((pc_dtp == DTP_ODD_PC) ? 1U : 0U);

        if (!jp->compiled && !jp->compile_failed) {
            /* Collect warm entry slots into ext_leaders BEFORE first compile so all
             * active functions on the page compile in ONE shot with zero arena churn! */
            jp->ext_leaders[slot_idx >> 6] |= (UINT64_C(1) << (slot_idx & 63U));
            if (++jp->hit_count >= 32U) {
                uint64_t code_epoch = mem->code_map_epoch ^ dcache->inval_epoch;
                (void)jit_compile_page(jit, jp, dp, ppn_tag, code_epoch,
                                       vpn << IVORY_PAGE_OFFSET_BITS);
            }
        }

        uint64_t slice_budget = (max_steps > 0U) ? (max_steps - steps) : UINT64_C(4096);
        if (!cpu->external_clock) {
            uint64_t target_cycles = jctx.asm_ctx.horizon_target_us << 2;
            uint64_t cth = (target_cycles > cpu->cycle_count)
                               ? (target_cycles - cpu->cycle_count) : 1U;
            if (cth < slice_budget) {
                slice_budget = cth;
            }
        }

        uint32_t cur_sp = (uint32_t)cpu->sp.q.pointer;
        if (IVORY_LIKELY((uint32_t)(cur_sp - cpu->stack_cache_lower_bound) < IVORY_EMU_STACK_CACHE_SIZE)) {
            cpu->scratchpad[0] = cpu->stack_cache[cur_sp & IVORY_SC_MASK];
        }

        const IvoryDecodedSlot *slots = DPAGE_SLOTS(dp);
        jctx.asm_ctx.dpage = dp;
        jctx.asm_ctx.slots_base = slots;
        jctx.asm_ctx.ip = &slots[slot_idx];
        jctx.asm_ctx.page_base_vma = vpn << IVORY_PAGE_OFFSET_BITS;
        jctx.asm_ctx.cur_ppn_tag = ppn_tag;
        jctx.asm_ctx.cur_set = set;
        jctx.asm_ctx.l0_gen = dcache->asm_l0_gen;
        jctx.asm_ctx.rem_budget = slice_budget;
        jctx.asm_ctx.executed = 0U;
        jctx.asm_ctx.exit_status = (int32_t)IVORY_OK;
        jctx.asm_ctx.exit_reason = ASM_EXIT_BUDGET;

        asm_l0[vpn & ASM_L0_PAGES_MASK].vpn = vpn;
        asm_l0[vpn & ASM_L0_PAGES_MASK].gen = dcache->asm_l0_gen;
        asm_l0[vpn & ASM_L0_PAGES_MASK].dpage = dp;

        IvoryStatus run_st;
        if (IVORY_LIKELY(jp->compiled != 0U && jp->ppn_tag == ppn_tag && slice_budget >= 2U)) {
            IvoryJitL0Entry *jl0 = &jit->jit_l0[vpn & IVORY_JIT_L0_MASK];
            jl0->vpn = vpn;
            jl0->gen = jit->jit_l0_gen;
            jl0->dpage = dp;
            jl0->slot_entries = jp->slot_entries;

            jctx.jit_l0_gen = jit->jit_l0_gen;
            jctx.cur_slot_entries = jp->slot_entries;
            jctx.low_budget_slot = slot_idx;

            run_st = jit->stubs.enter(&jctx, jp->slot_entries[slot_idx]);
            steps += jctx.asm_ctx.executed;
            if (IVORY_UNLIKELY(run_st != IVORY_OK)) {
                return run_st;
            }

            if (jctx.asm_ctx.exit_reason == ASM_EXIT_NEW_LEADER) {
                /* Dynamic external leader discovery with exponential-backoff batching:
                 * record the new leader bit immediately, hand off the current slice to
                 * fast ASM, and only recompile at hit_count powers-of-two (32, 64, 128, 256)
                 * so multiple new leaders coalesce into ONE recompile with ZERO arena thrash! */
                uintptr_t t_idx = (uintptr_t)(jctx.asm_ctx.dpage - &dcache->pages[0]);
                uint32_t t_set = (uint32_t)(t_idx / IVORY_DCACHE_WAYS);
                uint32_t t_way = (uint32_t)(t_idx % IVORY_DCACHE_WAYS);
                IvoryJitPage *t_jp = &jit->pages[t_set][t_way];
                uint32_t ns = jctx.low_budget_slot & 511U;
                uint64_t bit = UINT64_C(1) << (ns & 63U);
                bool is_new = (t_jp->ext_leaders[ns >> 6] & bit) == 0U;
                if (is_new) {
                    t_jp->ext_leaders[ns >> 6] |= bit;
                    t_jp->new_leader_pending = 1U;
                }

                if (t_jp->hit_count < UINT16_MAX) {
                    t_jp->hit_count++;
                }
                uint16_t hc = t_jp->hit_count;
                /* NEVER recompile when !new_leader_pending! Batch genuinely new leaders at
                 * sparse power-of-two milestones so sibling entries coalesce without thrash. */
                bool want_recomp = (t_jp->new_leader_pending != 0U) &&
                                   ((hc >= 64U && (hc & (hc - 1U)) == 0U) || hc == UINT16_MAX);

                uint32_t live_ppn_tag = dcache->ppn_tags[t_set][t_way];
                if (want_recomp && !t_jp->compile_failed && t_jp->ppn_tag == live_ppn_tag) {
                    uint64_t code_epoch = mem->code_map_epoch ^ dcache->inval_epoch;
                    (void)jit_compile_page(jit, t_jp, jctx.asm_ctx.dpage, live_ppn_tag,
                                           code_epoch, jctx.asm_ctx.page_base_vma);
                } else if (jctx.asm_ctx.rem_budget > 0U) {
                    /* Run remaining slice via portable C threaded loop while batching new leaders */
                    run_st = jit_run_threaded_fallback(&jctx.asm_ctx, cpu, board,
                                                       jctx.asm_ctx.rem_budget, &steps);
                    if (IVORY_UNLIKELY(run_st != IVORY_OK)) {
                        return run_st;
                    }
                }
            } else if (jctx.asm_ctx.exit_reason == ASM_EXIT_LOW_BUDGET &&
                       jctx.asm_ctx.rem_budget > 0U) {
                /* Exact single-instruction handoff when remaining budget < next block length */
                run_st = jit_run_threaded_fallback(&jctx.asm_ctx, cpu, board,
                                                   jctx.asm_ctx.rem_budget, &steps);
                if (IVORY_UNLIKELY(run_st != IVORY_OK)) {
                    return run_st;
                }
            }
        } else {
            uint64_t fb_budget = (slice_budget > 64U) ? 64U : slice_budget;
            run_st = jit_run_threaded_fallback(&jctx.asm_ctx, cpu, board, fb_budget, &steps);
            if (IVORY_UNLIKELY(run_st != IVORY_OK)) {
                return run_st;
            }
        }

        if (jctx.asm_ctx.exit_reason == ASM_EXIT_BUDGET &&
            !cpu->external_clock &&
            (cpu->cycle_count >> 2) >= jctx.asm_ctx.horizon_target_us) {
            jit_ctx_flush_timers(&jctx.asm_ctx, cpu, board);
            jctx.asm_ctx.horizon_target_us =
                ivory_cpu_compute_horizon_us(cpu, board, jctx.asm_ctx.flushed_us);
        }
    }
}


#else /* !defined(__x86_64__) || defined(IVORY_FORCE_PORTABLE) */

static IvoryStatus jit_run_threaded_fallback(IvoryAsmLoopCtx *actx, IvoryCpu *cpu,
                                             MerlinBoard *board, uint64_t budget,
                                             uint64_t *steps_io) {
    (void)board;
    uint64_t before = cpu->instr_count;
    IvoryStatus st = ivory_cpu_run_threaded_slice(cpu, budget > 0U ? budget : 1U,
                                                  &actx->flushed_us,
                                                  &actx->horizon_target_us);
    *steps_io += (cpu->instr_count - before);
    return st;
}

IvoryStatus ivory_cpu_run_jit_x64_driver(IvoryCpu *cpu, uint64_t max_steps) {
    return ivory_cpu_run_asm_fallback(cpu, max_steps);
}

#endif /* __x86_64__ && !IVORY_FORCE_PORTABLE */
