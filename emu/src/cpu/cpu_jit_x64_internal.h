/*
 * SPDX-License-Identifier: MIT
 *
 * cpu_jit_x64_internal.h — Compiler context, inline encoders & cross-TU helpers
 */

#ifndef IVORY_CPU_JIT_X64_INTERNAL_H
#define IVORY_CPU_JIT_X64_INTERNAL_H

#include "ivory_jit_x64.h"

#if defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE)

#include <stdlib.h>

#if defined(__GNUC__)
#define IVORY_LIKELY(x)   __builtin_expect(!!(x), 1)
#define IVORY_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#define IVORY_LIKELY(x)   (x)
#define IVORY_UNLIKELY(x) (x)
#endif

#define IVORY_SC_MASK (IVORY_EMU_STACK_CACHE_SIZE - 1U)

/* ========================================================================== *
 * 1. EXTRA COMPACT x86-64-v3 EMITTER HELPERS (LOCAL TO COMPILER)             *
 * ========================================================================== */

static inline void jit_shlx64(IvoryJitBuf *b, JitReg dst, JitReg src, JitReg cnt) {
    jb_vex3(b, true, dst, 0U, src, 2U, cnt, 1U);
    jb_u8(b, 0xF7U);
    jb_modrm_rr(b, dst, src);
}

static inline void jit_add_rm64(IvoryJitBuf *b, JitReg dst, JitReg base, int32_t disp) {
    jit_alu_rm(b, true, 0x03U, dst, base, disp);
}

static inline void jit_sub_rm64(IvoryJitBuf *b, JitReg dst, JitReg base, int32_t disp) {
    jit_alu_rm(b, true, 0x2BU, dst, base, disp);
}

/* 5-byte BTS r64, imm8 (sets bit 35 = ASM_TAG_FIXNUM_HI in 5B vs 13B movabs+or!) */
static inline void jit_bts_ri64(IvoryJitBuf *b, JitReg r, uint8_t bit) {
    jb_rex(b, true, 0U, 0U, r);
    jb_u8(b, 0x0FU);
    jb_u8(b, 0xBAU);
    jb_modrm_rr(b, 5U, r);
    jb_u8(b, bit);
}

static inline void jit_tag_fixnum64(IvoryJitBuf *b, JitReg r) {
    jit_bts_ri64(b, r, 35U); /* 1ULL << 35 == ASM_TAG_FIXNUM_HI */
}

/* 8-byte clear bits <63:38> (CDR + padding) with zero extra scratch registers */
static inline void jit_clear_cdr64(IvoryJitBuf *b, JitReg r) {
    jit_shl_ri64(b, r, 26U);
    jit_shr_ri64(b, r, 26U);
}

static inline void jit_jmp_to(IvoryJitBuf *b, uint32_t target_pos) {
    uint32_t p = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, p, target_pos);
}

static inline void jit_jcc_to(IvoryJitBuf *b, JitCC cc, uint32_t target_pos) {
    uint32_t p = jit_jcc_rel32_ph(b, cc);
    jit_patch_rel32(b, p, target_pos);
}

static inline void jit_call_to(IvoryJitBuf *b, uint32_t target_pos) {
    uint32_t p = jit_call_rel32_ph(b);
    jit_patch_rel32(b, p, target_pos);
}

static inline uint32_t jit_jmp_rel8_ph(IvoryJitBuf *b) {
    jb_u8(b, 0xEBU);
    uint32_t p = b->pos;
    jb_u8(b, 0U);
    return p;
}

static inline uint32_t jit_jcc_rel8_ph(IvoryJitBuf *b, JitCC cc) {
    jb_u8(b, (uint8_t)(0x70U + (uint32_t)cc));
    uint32_t p = b->pos;
    jb_u8(b, 0U);
    return p;
}

/* 2-byte push imm8 (sign-extended to 64-bit) for compact 4-byte cold-tail stubs */
static inline void jit_push_i8(IvoryJitBuf *b, int8_t imm) {
    jb_u8(b, 0x6AU);
    jb_u8(b, (uint8_t)imm);
}

/* 2-byte AL immediate ops (AND AL, imm8 / CMP AL, imm8) for compact DTP checks */
static inline void jit_and_al_i8(IvoryJitBuf *b, uint8_t imm) {
    jb_u8(b, 0x24U);
    jb_u8(b, imm);
}

static inline void jit_cmp_al_i8(IvoryJitBuf *b, uint8_t imm) {
    jb_u8(b, 0x3CU);
    jb_u8(b, imm);
}

/* 4-byte TEST byte ptr [base + disp8], imm8 (vs 7-byte test_mi32) */
static inline void jit_test_mi8(IvoryJitBuf *b, JitReg base, int32_t disp, uint8_t imm) {
    jb_rex(b, false, 0U, 0U, base);
    jb_u8(b, 0xF6U);
    jb_modrm_disp(b, 0U, base, disp);
    jb_u8(b, imm);
}

static inline void jit_patch_rel8(IvoryJitBuf *b, uint32_t patch_pos, uint32_t target_pos) {
    if (patch_pos < b->cap) {
        int32_t rel = (int32_t)target_pos - (int32_t)(patch_pos + 1U);
        if (rel < -128 || rel > 127) {
            b->oom = true;
            return;
        }
        b->buf[patch_pos] = (uint8_t)(int8_t)rel;
    }
}

/* ========================================================================== *
 * 2. COMPILER CONTEXT, HOT/COLD FIXUP TABLES & UNMASKING                     *
 * ========================================================================== */

#define JIT_MAX_BLOCK_LEN    32U
#define JIT_MAX_INTRA_FIXUPS 2048U
#define JIT_MAX_BAIL_FIXUPS  4096U
#define JIT_MAX_LB_FIXUPS    512U
#define JIT_MAX_BEXIT_FIXUPS 2048U

typedef struct JitIntraFixup {
    uint32_t patch_off;
    uint16_t target_slot;
} JitIntraFixup;

typedef struct JitBailFixup {
    uint32_t patch_off;
    uint32_t bail_info; /* (k << 16) | slot_idx */
} JitBailFixup;

typedef struct JitLowBudgetFixup {
    uint32_t patch_off;
    uint16_t slot;
} JitLowBudgetFixup;

typedef struct JitBudgetExitFixup {
    uint32_t patch_off;
    int32_t  next_slot; /* signed -1..514 */
} JitBudgetExitFixup;

typedef struct JitPageCtx {
    const IvoryDecodedSlot *slots;
    const IvoryJitStubs    *stubs;
    IvoryJitBuf             jb;
    IvoryJitReloc           relocs[IVORY_JIT_MAX_RELOCS];
    uint32_t                num_relocs;
    bool                    overflowed;

    int32_t  slot_offs[512];
    uint8_t  is_leader[512];

    /* Page-local 5-byte trampoline islands (7 core islands always emitted;
     * 30 stub islands lazily allocated only if a page nears IVORY_JIT_MAX_RELOCS) */
    uint32_t isl_slow_bail;
    uint32_t isl_cross_page;
    uint32_t isl_cross_page_chk_irq;
    uint32_t isl_exit_budget_slot;
    uint32_t isl_exit_budget_pc;
    uint32_t isl_exit_low_budget;
    uint32_t isl_exit_new_leader;
    uint32_t isl_stub_read_data;
    uint32_t isl_stub_write_ram;
    uint32_t isl_stub_aref_1;
    uint32_t isl_stub_block_write;
    uint32_t isl_stub_block_write_pair;
    uint32_t isl_stub_block_read;
    uint32_t isl_stub_block_read_test;
    uint32_t isl_stub_block_read_alu;
    uint32_t isl_stub_block_read_shift;
    uint32_t isl_stub_car;
    uint32_t isl_stub_cdr;
    uint32_t isl_stub_memory_read;
    uint32_t isl_stub_memory_read_address;
    uint32_t isl_stub_memory_write;
    uint32_t isl_stub_p_dpb;
    uint32_t isl_stub_push_lexical_var;
    uint32_t isl_stub_stack_blt_address;
    uint32_t isl_stub_fast_aref_1;
    uint32_t isl_stub_fw_call_indirect;
    uint32_t isl_stub_start_call;
    uint32_t isl_stub_rplaca;
    uint32_t isl_stub_rplacd;
    uint32_t isl_stub_rgetf;
    uint32_t isl_stub_aset_1;
    uint32_t isl_stub_store_conditional;
    uint32_t isl_stub_push_instance_var;
    uint32_t isl_stub_take_values;
    uint32_t isl_stub_finish_call_n;
    uint32_t isl_stub_return_single;
    uint32_t isl_stub_return_multiple;

    JitIntraFixup      intra[JIT_MAX_INTRA_FIXUPS];
    uint32_t           num_intra;
    JitBailFixup       bails[JIT_MAX_BAIL_FIXUPS];
    uint32_t           num_bails;
    JitLowBudgetFixup  lb_fixups[JIT_MAX_LB_FIXUPS];
    uint32_t           num_lb;
    JitBudgetExitFixup bexit[JIT_MAX_BEXIT_FIXUPS];
    uint32_t           num_bexit;
} JitPageCtx;

static inline uint32_t jit_emit_island_jmp(JitPageCtx *pc, uint8_t *target) {
    uint32_t off = pc->jb.pos;
    uint32_t p = jit_jmp_rel32_ph(&pc->jb);
    if (pc->num_relocs < IVORY_JIT_MAX_RELOCS) {
        pc->relocs[pc->num_relocs].patch_off = p;
        pc->relocs[pc->num_relocs].target_addr = target;
        pc->num_relocs++;
    } else {
        pc->overflowed = true;
    }
    return off;
}

static inline void jit_emit_call_stub(JitPageCtx *pc, uint8_t *target, uint32_t island_off) {
    if (pc->num_relocs + 8U < IVORY_JIT_MAX_RELOCS) {
        uint32_t p = jit_call_rel32_ph(&pc->jb);
        pc->relocs[pc->num_relocs].patch_off = p;
        pc->relocs[pc->num_relocs].target_addr = target;
        pc->num_relocs++;
    } else if (island_off != UINT32_MAX) {
        jit_call_to(&pc->jb, island_off);
    } else {
        pc->overflowed = true;
    }
}

static inline void jit_emit_jmp_stub(JitPageCtx *pc, uint8_t *target, uint32_t island_off) {
    if (pc->num_relocs + 8U < IVORY_JIT_MAX_RELOCS) {
        uint32_t p = jit_jmp_rel32_ph(&pc->jb);
        pc->relocs[pc->num_relocs].patch_off = p;
        pc->relocs[pc->num_relocs].target_addr = target;
        pc->num_relocs++;
    } else if (island_off != UINT32_MAX) {
        jit_jmp_to(&pc->jb, island_off);
    } else {
        pc->overflowed = true;
    }
}

static inline void jit_emit_jcc_bail(JitPageCtx *pc, JitCC cc, uint32_t k, uint32_t slot) {
    uint32_t p = jit_jcc_rel32_ph(&pc->jb, cc);
    if (pc->num_bails < JIT_MAX_BAIL_FIXUPS) {
        pc->bails[pc->num_bails].patch_off = p;
        pc->bails[pc->num_bails].bail_info = (k << 16) | (slot & 0xFFFFU);
        pc->num_bails++;
    } else {
        pc->overflowed = true;
    }
}

static inline void jit_emit_jmp_bail(JitPageCtx *pc, uint32_t k, uint32_t slot) {
    uint32_t p = jit_jmp_rel32_ph(&pc->jb);
    if (pc->num_bails < JIT_MAX_BAIL_FIXUPS) {
        pc->bails[pc->num_bails].patch_off = p;
        pc->bails[pc->num_bails].bail_info = (k << 16) | (slot & 0xFFFFU);
        pc->num_bails++;
    } else {
        pc->overflowed = true;
    }
}

static inline void jit_emit_jb_low_budget(JitPageCtx *pc, uint16_t slot) {
    uint32_t p = jit_jcc_rel32_ph(&pc->jb, JCC_B);
    if (pc->num_lb < JIT_MAX_LB_FIXUPS) {
        pc->lb_fixups[pc->num_lb].patch_off = p;
        pc->lb_fixups[pc->num_lb].slot = slot;
        pc->num_lb++;
    } else {
        pc->overflowed = true;
    }
}

static inline void jit_emit_jcc_bexit(JitPageCtx *pc, JitCC cc, int32_t next_slot) {
    uint32_t p = jit_jcc_rel32_ph(&pc->jb, cc);
    if (pc->num_bexit < JIT_MAX_BEXIT_FIXUPS) {
        pc->bexit[pc->num_bexit].patch_off = p;
        pc->bexit[pc->num_bexit].next_slot = next_slot;
        pc->num_bexit++;
    } else {
        pc->overflowed = true;
    }
}

static inline void jit_emit_jmp_intra(JitPageCtx *pc, uint16_t target_slot) {
    uint32_t p = jit_jmp_rel32_ph(&pc->jb);
    if (pc->num_intra < JIT_MAX_INTRA_FIXUPS) {
        pc->intra[pc->num_intra].patch_off = p;
        pc->intra[pc->num_intra].target_slot = target_slot;
        pc->num_intra++;
    } else {
        pc->overflowed = true;
    }
}

/* Unmask Stage 2 superinstructions (283..295) & Wave 3.2 specialized handlers (272..282) */
static inline uint16_t jit_unmask_hid(const IvoryDecodedSlot *s) {
    uint16_t hid = s->handler_id;
    if ((hid >= HANDLER_SPEC_START && hid <= HANDLER_SPEC_END) ||
        (hid >= HANDLER_SUPER_START && hid <= HANDLER_SUPER_END)) {
        return (uint16_t)((s->imm >> 10) & 0xFFU);
    }
    return hid;
}

static inline int32_t jit_sign_ext10(uint32_t imm) {
    int32_t v = (int32_t)(imm & 0x3FFU);
    if (v & 0x200) {
        v -= 1024;
    }
    return v;
}

static inline void jit_slot_to_word_phase(int32_t signed_slot, int32_t *word_off, uint32_t *phase) {
    if (signed_slot >= 0) {
        *word_off = signed_slot >> 1;
        *phase = (uint32_t)signed_slot & 1U;
    } else {
        *word_off = -((-signed_slot + 1) >> 1);
        *phase = (uint32_t)signed_slot & 1U;
    }
}

static inline bool jit_is_cond_branch(uint16_t hid) {
    return (hid >= 0060U && hid <= 0077U);
}

static inline void jit_cond_branch_info(uint16_t hid, bool *on_true,
                                        uint32_t *taken_pops, uint32_t *else_pops) {
    static const uint8_t k_taken[8] = { 1, 1, 2, 2, 0, 0, 1, 1 };
    static const uint8_t k_else[8]  = { 1, 2, 1, 2, 0, 1, 0, 1 };
    *on_true = ((hid & 8U) == 0U);
    *taken_pops = k_taken[hid & 7U];
    *else_pops = k_else[hid & 7U];
}


typedef struct JitBlock {
    uint16_t slots[JIT_MAX_BLOCK_LEN];
    uint16_t hids[JIT_MAX_BLOCK_LEN];
    uint32_t len;
    bool     fused_tail;
    bool     first_uncompiled;

    bool     has_sp_ref;
    int32_t  min_sp_ref;
    int32_t  max_sp_ref;
    bool     has_push;
    int32_t  min_push_d;
    int32_t  max_push_d;
    bool     has_fp_ref;
    int32_t  min_fp_off;
    int32_t  max_fp_off;
    bool     has_lp_ref;
    int32_t  min_lp_off;
    int32_t  max_lp_off;
    bool     impossible_bounds;
} JitBlock;

/* Cross-TU internal helpers */
void jit_build_block(const JitPageCtx *pc, uint16_t start_slot, JitBlock *blk);
void jit_emit_block(JitPageCtx *pc, const JitBlock *blk, int32_t fallthrough_slot);
void jit_find_leaders(JitPageCtx *pc, const uint64_t ext_leaders[8], bool seed_entries, uint32_t page_base_vma);
bool jit_is_terminator(uint16_t hid);

#endif /* defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE) */

#endif /* IVORY_CPU_JIT_X64_INTERNAL_H */
