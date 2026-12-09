/*
 * SPDX-License-Identifier: MIT
 *
 * cpu_jit_x64.c — Stage 3.1 Whole-Page Basic-Block x86-64 JIT Compiler & Driver
 *
 * From-scratch C11 implementation derived from emu/include/{ivory_hw.h,
 * ivory_emu.h, ivory_asm_offsets.h, ivory_jit_x64.h} and emu/src/cpu_zen4_loop.S.
 *
 * Architecture:
 *   - Pure baseline x86-64 C compilation (ZERO AVX/AVX-512 instructions in .o;
 *     ZERO writable .data or .bss sections).
 *   - Emits pure x86-64-v3 GPR + BMI1/BMI2 machine code (ZERO SIMD/XMM/YMM/ZMM).
 *   - Strict W^X: emits into heap scratch buffer, publishes via
 *     ivory_jit_publish_page() (RW -> copy/patch -> RX).
 *   - 3-Pass Whole-Page Compiler (L1i-compact, zero non-leader cascade):
 *       Pass 1: Unmask Stage-2 superinstructions & Wave 3.2 specialized handlers;
 *               seed leaders from slot 0, ext_leaders[8], ENTRY_*, branches,
 *               calls, uncompiled-op fall-throughs, and block-length splits.
 *       Pass 2: Coalesce straight-line basic blocks (1 <= L <= 32), detect
 *               fusable (Predicate -> CondBranch) pairs, compute coalesced
 *               stack-cache SP/push/FP/LP residency bounds.
 *       Pass 3: Emit compact hot straight-line x86-64-v3 code + shared fast
 *               stub calls + hot/cold-split bailout/budget-exit stubs +
 *               dynamic ext_leader discovery (ASM_EXIT_NEW_LEADER) + rel32 fixups.
 */

#include "ivory_jit_x64.h"

#if !defined(__x86_64__) || defined(IVORY_FORCE_PORTABLE)

IvoryStatus ivory_cpu_run_jit_x64_driver(IvoryCpu *cpu, uint64_t max_steps) {
    return ivory_cpu_run_asm_fallback(cpu, max_steps);
}

#else /* __x86_64__ && !IVORY_FORCE_PORTABLE */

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

static inline void jit_emit_jcc_intra(JitPageCtx *pc, JitCC cc, uint16_t target_slot) {
    uint32_t p = jit_jcc_rel32_ph(&pc->jb, cc);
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

/* ========================================================================== *
 * 3. OPCODE CLASSIFICATION & PASS 2 STACK-CACHE BOUNDS ANALYSIS              *
 * ========================================================================== */

static inline bool jit_is_supported_rir(uint32_t reg_no) {
    if (reg_no >= 01000U && reg_no <= 01077U) {
        return true;
    }
    if ((reg_no & 0x7FU) == 6U && reg_no <= 0606U) {
        return true; /* BAR0..3 */
    }
    switch (reg_no) {
    case 0001U: case 0002U: case 0003U: case 0005U:
    case 0012U: case 0013U: case 0014U: case 0015U:
    case 0016U: case 0017U: case 0034U: case 0044U:
    case 0046U: case 0050U:
        return true;
    default:
        return false;
    }
}

static inline bool jit_is_supported_wir(uint32_t reg_no) {
    if (reg_no >= 01001U && reg_no <= 01077U) {
        return (reg_no != ASM_REG_PHT_BASE && reg_no != ASM_REG_PHT_MASK);
    }
    if ((reg_no & 0x7FU) == 6U && reg_no <= 0606U) {
        return true; /* BAR0..3 */
    }
    return (reg_no == 0012U || reg_no == 0013U || reg_no == 0046U);
}

static inline bool jit_can_compile_slot(const IvoryDecodedSlot *s, uint16_t hid) {
    uint32_t mode = (s->imm >> 8) & 3U;
    uint32_t off  = s->imm & 0xFFU;
    bool is_ea_valid = (mode <= 1U) || (mode == 2U && off != 0U);

    if (hid >= 256U) {
        switch (hid) {
        case HANDLER_FW_PUSH_CONST:
        case HANDLER_FW_PUSH_EVCP:
        case HANDLER_FW_CALL_COMPILED_EVEN:
        case HANDLER_FW_CALL_COMPILED_ODD:
        case HANDLER_FW_CALL_INDIRECT:
        case HANDLER_FW_CALL_COMPILED_EVEN_PREFETCH:
        case HANDLER_FW_CALL_COMPILED_ODD_PREFETCH:
        case HANDLER_FW_CALL_INDIRECT_PREFETCH:
            return true;
        default:
            return false;
        }
    }

    switch (hid) {
    /* Stack & Constants */
    case OP_PUSH:
    case OP_PUSH_ADDRESS_SP_RELATIVE:
    case OP_PUSH_INSTANCE_VARIABLE:
    case OP_PUSH_LEXICAL_VAR_0: case OP_PUSH_LEXICAL_VAR_1:
    case OP_PUSH_LEXICAL_VAR_2: case OP_PUSH_LEXICAL_VAR_3:
    case OP_PUSH_LEXICAL_VAR_4: case OP_PUSH_LEXICAL_VAR_5:
    case OP_PUSH_LEXICAL_VAR_6: case OP_PUSH_LEXICAL_VAR_7:
    case OP_TAKE_VALUES:
    case OP_NO_OP:
        return true;
    case OP_PUSH_N_NILS:
        return (mode == 3U && off <= 16U);
    case OP_POP:
    case OP_MOVEM:
    case OP_PUSH_ADDRESS:
    case OP_SET_SP_TO_ADDRESS:
    case OP_SET_SP_TO_ADDRESS_SAVE_TOS:
    case OP_STACK_BLT_ADDRESS:
    case OP_INCREMENT:
    case OP_DECREMENT:
    case OP_POINTER_INCREMENT:
    case OP_SET_TO_CAR:
    case OP_SET_TO_CDR:
    case OP_SET_TO_CDR_PUSH_CAR:
    case OP_FAST_AREF_1:
    case OP_BLOCK_0_READ_ALU: case OP_BLOCK_1_READ_ALU:
    case OP_BLOCK_2_READ_ALU: case OP_BLOCK_3_READ_ALU:
        return is_ea_valid;

    /* Control Flow & Calls */
    case OP_START_CALL:
    case OP_BRANCH:
    case OP_LOOP_DECREMENT_TOS:
    case OP_LOOP_INCREMENT_TOS_LESS_THAN:
    case OP_JUMP:
    case OP_FINISH_CALL_N:
    case OP_RETURN_SINGLE:
    case OP_RETURN_MULTIPLE:
    case OP_ENTRY_REST_ACCEPTED:
    case OP_ENTRY_REST_NOT_ACCEPTED:
        return true;
    case 0060U: case 0061U: case 0062U: case 0063U:
    case 0064U: case 0065U: case 0066U: case 0067U:
    case 0070U: case 0071U: case 0072U: case 0073U:
    case 0074U: case 0075U: case 0076U: case 0077U:
        return true;

    /* Predicates */
    case OP_ZEROP:
    case OP_MINUSP:
    case OP_PLUSP:
    case OP_ENDP:
    case OP_TAG:
    case OP_TYPE_MEMBER_0: case OP_TYPE_MEMBER_1:
    case OP_TYPE_MEMBER_2: case OP_TYPE_MEMBER_3:
    case OP_TYPE_MEMBER_NO_POP_0: case OP_TYPE_MEMBER_NO_POP_1:
    case OP_TYPE_MEMBER_NO_POP_2: case OP_TYPE_MEMBER_NO_POP_3:
    case OP_EQ: case OP_EQ_NO_POP:
    case OP_EQL: case OP_EQL_NO_POP:
    case OP_LESSP: case OP_LESSP_NO_POP:
    case OP_GREATERP: case OP_GREATERP_NO_POP:
    case OP_EQUAL_NUMBER: case OP_EQUAL_NUMBER_NO_POP:
    case OP_LOGTEST: case OP_LOGTEST_NO_POP:
        return true;

    /* Arith & Bitfields */
    case OP_ADD:
    case OP_SUB:
    case OP_UNARY_MINUS:
    case OP_32_BIT_PLUS:
    case OP_32_BIT_DIFFERENCE:
    case OP_POINTER_PLUS:
    case OP_POINTER_DIFFERENCE:
    case OP_SET_TAG:
    case OP_LDB:
    case OP_CHAR_LDB:
    case OP_P_LDB:
    case OP_DPB:
    case OP_P_DPB:
    case OP_LOGAND:
    case OP_LOGXOR:
    case OP_LOGIOR:
    case OP_LSH:
    case OP_ASH:
        return true;

    /* Memory / List / Array / Internal Regs / Block Ops */
    case OP_CAR:
    case OP_CDR:
    case OP_RPLACA:
    case OP_RPLACD:
    case OP_RGETF:
    case OP_MEMORY_READ:
    case OP_MEMORY_READ_ADDRESS:
    case OP_MEMORY_WRITE:
    case OP_P_STORE_CONTENTS:
    case OP_STORE_CONDITIONAL:
    case OP_AREF_1:
    case OP_ASET_1:
    case OP_BLOCK_0_WRITE: case OP_BLOCK_1_WRITE:
    case OP_BLOCK_2_WRITE: case OP_BLOCK_3_WRITE:
    case OP_BLOCK_0_READ:  case OP_BLOCK_1_READ:
    case OP_BLOCK_2_READ:  case OP_BLOCK_3_READ:
    case OP_BLOCK_0_READ_SHIFT: case OP_BLOCK_1_READ_SHIFT:
    case OP_BLOCK_2_READ_SHIFT: case OP_BLOCK_3_READ_SHIFT:
    case OP_BLOCK_0_READ_TEST: case OP_BLOCK_1_READ_TEST:
    case OP_BLOCK_2_READ_TEST: case OP_BLOCK_3_READ_TEST:
        return true;
    case OP_READ_INTERNAL_REGISTER:
        return jit_is_supported_rir(s->imm & 0x3FFU);
    case OP_WRITE_INTERNAL_REGISTER:
        return jit_is_supported_wir(s->imm & 0x3FFU);
    case OP_COPROCESSOR_READ:
        return ((s->imm & 0x3FFU) == ASM_COPROC_CLOCK_REG);

    default:
        return false;
    }
}

static inline bool jit_is_terminator(uint16_t hid) {
    if (jit_is_cond_branch(hid)) {
        return true;
    }
    switch (hid) {
    case OP_BRANCH:
    case OP_LOOP_DECREMENT_TOS:
    case OP_LOOP_INCREMENT_TOS_LESS_THAN:
    case OP_JUMP:
    case OP_FINISH_CALL_N:
    case OP_RETURN_SINGLE:
    case OP_RETURN_MULTIPLE:
    case OP_ENTRY_REST_ACCEPTED:
    case OP_ENTRY_REST_NOT_ACCEPTED:
    case OP_BLOCK_0_READ_TEST:
    case OP_BLOCK_1_READ_TEST:
    case OP_BLOCK_2_READ_TEST:
    case OP_BLOCK_3_READ_TEST:
    /* Ops with variable/arbitrary SP deltas terminate the block so SC delta stays exact */
    case OP_START_CALL:
    case OP_TAKE_VALUES:
    case OP_SET_SP_TO_ADDRESS:
    case OP_SET_SP_TO_ADDRESS_SAVE_TOS:
    case OP_STACK_BLT_ADDRESS:
        return true;
    default:
        return false;
    }
}

static inline bool jit_is_fusable_pred(uint16_t hid, const IvoryDecodedSlot *s) {
    uint32_t mode = (s->imm >> 8) & 3U;
    uint32_t off  = s->imm & 0xFFU;
    switch (hid) {
    case OP_PUSH:
        return (mode <= 1U) || (mode == 2U && off != 0U);
    case OP_TYPE_MEMBER_0: case OP_TYPE_MEMBER_1:
    case OP_TYPE_MEMBER_2: case OP_TYPE_MEMBER_3:
    case OP_TYPE_MEMBER_NO_POP_0: case OP_TYPE_MEMBER_NO_POP_1:
    case OP_TYPE_MEMBER_NO_POP_2: case OP_TYPE_MEMBER_NO_POP_3:
    case OP_ZEROP:
    case OP_MINUSP:
    case OP_PLUSP:
    case OP_ENDP:
    case OP_EQ: case OP_EQ_NO_POP:
    case OP_EQL: case OP_EQL_NO_POP:
    case OP_LESSP: case OP_LESSP_NO_POP:
    case OP_GREATERP: case OP_GREATERP_NO_POP:
    case OP_EQUAL_NUMBER: case OP_EQUAL_NUMBER_NO_POP:
    case OP_LOGTEST: case OP_LOGTEST_NO_POP:
        return true;
    default:
        return false;
    }
}

/* ========================================================================== *
 * 4. PASS 1: REACHABILITY-BFS LEADER IDENTIFICATION (COMPACT & ZERO CASCADE) *
 * ========================================================================== */

static inline void jit_enqueue_leader(JitPageCtx *pc, uint16_t *queue,
                                      uint32_t *q_tail, int32_t slot) {
    if (slot >= 0 && slot < 512 && pc->is_leader[slot] == 0U) {
        pc->is_leader[slot] = 1U;
        queue[(*q_tail)++] = (uint16_t)slot;
    }
}

static void jit_find_leaders(JitPageCtx *pc, const uint64_t ext_leaders[8],
                             bool seed_entries, uint32_t page_base_vma) {
    uint16_t queue[512];
    uint32_t q_head = 0U;
    uint32_t q_tail = 0U;

    memset(pc->is_leader, 0, sizeof(pc->is_leader));

    /* Seed from dynamically discovered external entry leaders */
    for (uint32_t w = 0U; w < 8U; w++) {
        uint64_t mask = ext_leaders[w];
        while (mask != 0U) {
            uint32_t bit = (uint32_t)__builtin_ctzll(mask);
            jit_enqueue_leader(pc, queue, &q_tail, (int32_t)((w << 6) | bit));
            mask &= mask - 1U;
        }
    }

    /* Also seed all Lisp function entry headers (OP_ENTRY_REST_*) on the page so
     * sibling functions sharing a 256-word code page compile in ONE pass instead
     * of triggering repeated NEW_LEADER recompiles & bump-arena resets! */
    if (seed_entries) {
        for (uint32_t s = 0U; s < 512U; s++) {
            const IvoryDecodedSlot *cur = &pc->slots[s];
            uint16_t hid = jit_unmask_hid(cur);
            if ((hid == OP_ENTRY_REST_ACCEPTED || hid == OP_ENTRY_REST_NOT_ACCEPTED) &&
                (cur->imm & 0xFFU) <= (uint32_t)cur->aux) {
                jit_enqueue_leader(pc, queue, &q_tail, (int32_t)s);
            }
        }
    }

    if (q_tail == 0U) {
        jit_enqueue_leader(pc, queue, &q_tail, 0);
    }

    /* BFS over reachable basic blocks ONLY — skips dead data/fence/odd-fullword slots! */
    while (q_head < q_tail) {
        uint16_t start = queue[q_head++];
        uint16_t s = start;
        uint32_t len = 0U;
        uint16_t seen_slots[JIT_MAX_BLOCK_LEN];

        while (len < JIT_MAX_BLOCK_LEN) {
            const IvoryDecodedSlot *cur = &pc->slots[s];
            uint16_t hid = jit_unmask_hid(cur);
            int32_t next_s = (int32_t)s + (int32_t)cur->stride;

            if (!jit_can_compile_slot(cur, hid)) {
                /* Mark s itself as a leader so the preceding block falls through to
                 * its 1-op slow_bail stub instead of Cold Tail 1 (exit_new_leader)! */
                jit_enqueue_leader(pc, queue, &q_tail, (int32_t)s);
                /* Valid fall-through after slow_bail (packed op or FW_CALL_GENERIC with stride > 0) */
                if (cur->stride > 0 &&
                    (hid < 256U || hid == HANDLER_FW_CALL_GENERIC ||
                     hid == HANDLER_FW_CALL_GENERIC_PREFETCH)) {
                    jit_enqueue_leader(pc, queue, &q_tail, next_s);
                }
                break;
            }

            seen_slots[len++] = s;

            if (hid == OP_BRANCH) {
                int32_t delta = jit_sign_ext10(cur->imm);
                if (delta != 0) {
                    jit_enqueue_leader(pc, queue, &q_tail, (int32_t)s + delta);
                }
                break;
            }
            if (jit_is_cond_branch(hid) ||
                hid == OP_LOOP_DECREMENT_TOS || hid == OP_LOOP_INCREMENT_TOS_LESS_THAN) {
                int32_t delta = jit_sign_ext10(cur->imm);
                jit_enqueue_leader(pc, queue, &q_tail, (int32_t)s + delta);
                if (cur->stride != 0) {
                    jit_enqueue_leader(pc, queue, &q_tail, next_s);
                }
                break;
            }
            if (hid == OP_ENTRY_REST_ACCEPTED || hid == OP_ENTRY_REST_NOT_ACCEPTED) {
                uint32_t min_b = cur->imm & 0xFFU;
                uint32_t max_b = (uint32_t)cur->aux;
                uint32_t even_s = (uint32_t)s & ~UINT32_C(1);
                if (max_b >= min_b) {
                    uint32_t span = (max_b - min_b) + ((hid == OP_ENTRY_REST_ACCEPTED) ? 1U : 0U);
                    for (uint32_t d = 0U; d <= span; d++) {
                        jit_enqueue_leader(pc, queue, &q_tail, (int32_t)(even_s + 2U * (1U + d)));
                    }
                }
                break;
            }
            if (hid == OP_FINISH_CALL_N || hid == OP_START_CALL || hid == OP_TAKE_VALUES ||
                (hid >= OP_BLOCK_0_READ_TEST && hid <= OP_BLOCK_3_READ_TEST) ||
                hid == OP_SET_SP_TO_ADDRESS || hid == OP_SET_SP_TO_ADDRESS_SAVE_TOS ||
                hid == OP_STACK_BLT_ADDRESS) {
                if (cur->stride != 0) {
                    jit_enqueue_leader(pc, queue, &q_tail, next_s);
                }
                break;
            }
            if (hid == OP_RETURN_SINGLE || hid == OP_RETURN_MULTIPLE || hid == OP_JUMP) {
                break;
            }
            if (hid == HANDLER_FW_PUSH_CONST) {
                uint32_t dtp = (uint32_t)cur->aux & 0x3FU;
                if ((dtp == DTP_EVEN_PC || dtp == DTP_ODD_PC) &&
                    (cur->imm & ~UINT32_C(0xFF)) == page_base_vma) {
                    int32_t tgt = (int32_t)(((cur->imm & 0xFFU) << 1) | ((dtp == DTP_ODD_PC) ? 1U : 0U));
                    jit_enqueue_leader(pc, queue, &q_tail, tgt);
                }
            }

            if (cur->stride == 0 || next_s < 0 || next_s >= 512) {
                break;
            }
            if (pc->is_leader[next_s]) {
                /* If next_s is a same-BAR OP_BLOCK_N_WRITE leader (e.g. from a mid-pair
                 * page-boundary bailout), ensure its successor is a leader so jit_build_block
                 * can still pair (s, next_s) without bouncing to Cold Tail 1! */
                if (hid >= OP_BLOCK_0_WRITE && hid <= OP_BLOCK_3_WRITE &&
                    jit_unmask_hid(&pc->slots[next_s]) == hid &&
                    pc->slots[next_s].stride != 0) {
                    jit_enqueue_leader(pc, queue, &q_tail,
                                       next_s + (int32_t)pc->slots[next_s].stride);
                }
                break;
            }
            bool cycle = false;
            for (uint32_t i = 0U; i < len; i++) {
                if (seen_slots[i] == (uint16_t)next_s) {
                    cycle = true;
                    break;
                }
            }
            if (cycle) {
                jit_enqueue_leader(pc, queue, &q_tail, next_s);
                break;
            }
            if (len == JIT_MAX_BLOCK_LEN) {
                jit_enqueue_leader(pc, queue, &q_tail, next_s);
                break;
            }
            s = (uint16_t)next_s;
        }
    }
}

/* ========================================================================== *
 * 5. PASS 2: BASIC-BLOCK FORMATION & COALESCED BOUNDS                        *
 * ========================================================================== */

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

static inline void blk_touch_sp(JitBlock *blk, int32_t d) {
    if (!blk->has_sp_ref) {
        blk->has_sp_ref = true;
        blk->min_sp_ref = d;
        blk->max_sp_ref = d;
    } else {
        if (d < blk->min_sp_ref) { blk->min_sp_ref = d; }
        if (d > blk->max_sp_ref) { blk->max_sp_ref = d; }
    }
}

static inline void blk_touch_push(JitBlock *blk, int32_t d) {
    blk_touch_sp(blk, d);
    if (!blk->has_push) {
        blk->has_push = true;
        blk->min_push_d = d;
        blk->max_push_d = d;
    } else {
        if (d < blk->min_push_d) { blk->min_push_d = d; }
        if (d > blk->max_push_d) { blk->max_push_d = d; }
    }
}

static inline void blk_touch_fp(JitBlock *blk, int32_t off) {
    if (!blk->has_fp_ref) {
        blk->has_fp_ref = true;
        blk->min_fp_off = off;
        blk->max_fp_off = off;
    } else {
        if (off < blk->min_fp_off) { blk->min_fp_off = off; }
        if (off > blk->max_fp_off) { blk->max_fp_off = off; }
    }
}

static inline void blk_touch_lp(JitBlock *blk, int32_t off) {
    if (!blk->has_lp_ref) {
        blk->has_lp_ref = true;
        blk->min_lp_off = off;
        blk->max_lp_off = off;
    } else {
        if (off < blk->min_lp_off) { blk->min_lp_off = off; }
        if (off > blk->max_lp_off) { blk->max_lp_off = off; }
    }
}

static inline void blk_touch_val_op(JitBlock *blk, int32_t cur_d, uint32_t imm,
                                    bool *out_sp_pop) {
    uint32_t mode = (imm >> 8) & 3U;
    uint32_t off  = imm & 0xFFU;
    *out_sp_pop = false;
    if (mode == 0U) {
        blk_touch_fp(blk, (int32_t)off);
    } else if (mode == 1U) {
        blk_touch_lp(blk, (int32_t)off);
    } else if (mode == 2U) {
        if (off == 0U) {
            blk_touch_sp(blk, cur_d);
            *out_sp_pop = true;
        } else {
            blk_touch_sp(blk, cur_d + (int32_t)off - 255);
        }
    }
}

static inline void blk_touch_ea(JitBlock *blk, int32_t cur_d, uint32_t imm, int32_t extra_words) {
    uint32_t mode = (imm >> 8) & 3U;
    uint32_t off  = imm & 0xFFU;
    if (mode == 0U) {
        blk_touch_fp(blk, (int32_t)off);
        if (extra_words > 0) {
            blk_touch_fp(blk, (int32_t)off + extra_words);
        }
    } else if (mode == 1U) {
        blk_touch_lp(blk, (int32_t)off);
        if (extra_words > 0) {
            blk_touch_lp(blk, (int32_t)off + extra_words);
        }
    } else if (mode == 2U) {
        int32_t base_d = cur_d + (int32_t)off - 255;
        blk_touch_sp(blk, base_d);
        if (extra_words > 0) {
            blk_touch_sp(blk, base_d + extra_words);
        }
    }
}

static int32_t blk_analyze_op(JitBlock *blk, const IvoryDecodedSlot *s, uint16_t hid,
                              int32_t cur_d) {
    bool sp_pop = false;

    if (hid >= 256U) {
        switch (hid) {
        case HANDLER_FW_PUSH_CONST:
        case HANDLER_FW_PUSH_EVCP:
            blk_touch_push(blk, cur_d + 1);
            return 1;
        case HANDLER_FW_CALL_COMPILED_EVEN:
        case HANDLER_FW_CALL_COMPILED_ODD:
        case HANDLER_FW_CALL_INDIRECT:
        case HANDLER_FW_CALL_COMPILED_EVEN_PREFETCH:
        case HANDLER_FW_CALL_COMPILED_ODD_PREFETCH:
        case HANDLER_FW_CALL_INDIRECT_PREFETCH:
            blk_touch_push(blk, cur_d + 1);
            blk_touch_push(blk, cur_d + 2);
            return 2;
        default:
            return 0;
        }
    }

    switch (hid) {
    case OP_NO_OP:
    case OP_BRANCH:
    case OP_FINISH_CALL_N:
    case OP_RETURN_SINGLE:
    case OP_RETURN_MULTIPLE:
    case OP_ENTRY_REST_ACCEPTED:
    case OP_ENTRY_REST_NOT_ACCEPTED:
        return 0;

    case OP_START_CALL:
        blk_touch_val_op(blk, cur_d, s->imm, &sp_pop);
        /* stub_start_call itself validates 2- or 3-word push & terminates block */
        return 0;

    case OP_TAKE_VALUES:
        blk_touch_sp(blk, cur_d);
        /* stub_take_values itself validates trim/pad bounds & terminates block */
        return 0;

    case OP_PUSH:
    case OP_PUSH_ADDRESS_SP_RELATIVE:
    case OP_UNARY_MINUS:
    case OP_ZEROP:
    case OP_MINUSP:
    case OP_PLUSP:
    case OP_ENDP:
    case OP_TAG:
    case OP_CAR:
    case OP_CDR:
    case OP_PUSH_LEXICAL_VAR_0: case OP_PUSH_LEXICAL_VAR_1:
    case OP_PUSH_LEXICAL_VAR_2: case OP_PUSH_LEXICAL_VAR_3:
    case OP_PUSH_LEXICAL_VAR_4: case OP_PUSH_LEXICAL_VAR_5:
    case OP_PUSH_LEXICAL_VAR_6: case OP_PUSH_LEXICAL_VAR_7:
        blk_touch_val_op(blk, cur_d, s->imm, &sp_pop);
        if (sp_pop) {
            blk_touch_sp(blk, cur_d);
            return 0;
        }
        blk_touch_push(blk, cur_d + 1);
        return 1;

    case OP_PUSH_INSTANCE_VARIABLE:
        blk_touch_fp(blk, 2);
        blk_touch_fp(blk, 3);
        blk_touch_push(blk, cur_d + 1);
        return 1;

    case OP_PUSH_N_NILS: {
        uint32_t n = s->imm & 0xFFU;
        for (uint32_t i = 1U; i <= n; i++) {
            blk_touch_push(blk, cur_d + (int32_t)i);
        }
        return (int32_t)n;
    }

    case OP_PUSH_ADDRESS:
        blk_touch_push(blk, cur_d + 1);
        return 1;

    case OP_POP:
        blk_touch_ea(blk, cur_d, s->imm, 0);
        blk_touch_sp(blk, cur_d);
        blk_touch_sp(blk, cur_d - 1);
        return -1;

    case OP_MOVEM:
        blk_touch_ea(blk, cur_d, s->imm, 0);
        blk_touch_sp(blk, cur_d);
        return 0;

    case OP_SET_SP_TO_ADDRESS:
        blk_touch_ea(blk, cur_d, s->imm, 0);
        return 0;

    case OP_SET_SP_TO_ADDRESS_SAVE_TOS:
    case OP_STACK_BLT_ADDRESS:
        blk_touch_ea(blk, cur_d, s->imm, 0);
        blk_touch_sp(blk, cur_d);
        return 0;

    case OP_INCREMENT:
    case OP_DECREMENT:
    case OP_POINTER_INCREMENT:
    case OP_SET_TO_CAR:
    case OP_SET_TO_CDR:
    case OP_BLOCK_0_READ_ALU: case OP_BLOCK_1_READ_ALU:
    case OP_BLOCK_2_READ_ALU: case OP_BLOCK_3_READ_ALU:
        blk_touch_ea(blk, cur_d, s->imm, 0);
        return 0;

    case OP_SET_TO_CDR_PUSH_CAR:
        blk_touch_ea(blk, cur_d, s->imm, 0);
        blk_touch_push(blk, cur_d + 1);
        return 1;

    case OP_TYPE_MEMBER_0: case OP_TYPE_MEMBER_1:
    case OP_TYPE_MEMBER_2: case OP_TYPE_MEMBER_3:
    case OP_LDB:
    case OP_CHAR_LDB:
    case OP_LOOP_DECREMENT_TOS:
        blk_touch_sp(blk, cur_d);
        return 0;

    case OP_TYPE_MEMBER_NO_POP_0: case OP_TYPE_MEMBER_NO_POP_1:
    case OP_TYPE_MEMBER_NO_POP_2: case OP_TYPE_MEMBER_NO_POP_3:
        blk_touch_sp(blk, cur_d);
        blk_touch_push(blk, cur_d + 1);
        return 1;

    case OP_LOOP_INCREMENT_TOS_LESS_THAN:
        blk_touch_sp(blk, cur_d);
        blk_touch_sp(blk, cur_d - 1);
        return 0;

    case OP_DPB:
        blk_touch_sp(blk, cur_d);
        blk_touch_sp(blk, cur_d - 1);
        blk_touch_sp(blk, cur_d - 2);
        blk_touch_push(blk, cur_d - 1);
        return -1;

    case OP_MEMORY_READ:
    case OP_MEMORY_READ_ADDRESS:
    case OP_P_LDB:
        blk_touch_sp(blk, cur_d);
        return 0;

    case OP_P_DPB:
        blk_touch_sp(blk, cur_d);
        blk_touch_sp(blk, cur_d - 1);
        blk_touch_sp(blk, cur_d - 2);
        return -2;

    case OP_FAST_AREF_1:
        blk_touch_sp(blk, cur_d);
        blk_touch_ea(blk, cur_d, s->imm, 2);
        return 0;

    case OP_MEMORY_WRITE:
    case OP_P_STORE_CONTENTS:
    case OP_RPLACA:
    case OP_RPLACD:
        blk_touch_val_op(blk, cur_d, s->imm, &sp_pop);
        blk_touch_sp(blk, cur_d);
        blk_touch_sp(blk, cur_d - 1);
        if (sp_pop) {
            blk_touch_sp(blk, cur_d - 2);
            return -2;
        }
        return -1;

    case OP_RGETF:
        blk_touch_val_op(blk, cur_d, s->imm, &sp_pop);
        blk_touch_sp(blk, cur_d);
        if (sp_pop) {
            blk_touch_sp(blk, cur_d - 1);
            blk_touch_push(blk, cur_d);
            return 0;
        }
        blk_touch_push(blk, cur_d + 1);
        return 1;

    case OP_STORE_CONDITIONAL:
        blk_touch_val_op(blk, cur_d, s->imm, &sp_pop);
        blk_touch_sp(blk, cur_d);
        blk_touch_sp(blk, cur_d - 1);
        if (sp_pop) {
            blk_touch_sp(blk, cur_d - 2);
            return -2;
        }
        return -1;

    case OP_ASET_1:
        blk_touch_val_op(blk, cur_d, s->imm, &sp_pop);
        blk_touch_sp(blk, cur_d);
        blk_touch_sp(blk, cur_d - (sp_pop ? 3 : 2));
        return sp_pop ? -3 : -2;

    /* Binary popping ops */
    case OP_EQ: case OP_EQL: case OP_LESSP: case OP_GREATERP:
    case OP_EQUAL_NUMBER: case OP_LOGTEST:
    case OP_ADD: case OP_SUB: case OP_32_BIT_PLUS: case OP_32_BIT_DIFFERENCE:
    case OP_POINTER_PLUS: case OP_POINTER_DIFFERENCE: case OP_SET_TAG:
    case OP_LOGAND: case OP_LOGXOR: case OP_LOGIOR: case OP_LSH: case OP_ASH:
    case OP_AREF_1:
        blk_touch_val_op(blk, cur_d, s->imm, &sp_pop);
        blk_touch_sp(blk, cur_d);
        if (sp_pop) {
            blk_touch_sp(blk, cur_d - 1);
            return -1;
        }
        return 0;

    /* Binary no-pop ops */
    case OP_EQ_NO_POP: case OP_EQL_NO_POP: case OP_LESSP_NO_POP:
    case OP_GREATERP_NO_POP: case OP_EQUAL_NUMBER_NO_POP: case OP_LOGTEST_NO_POP:
        blk_touch_val_op(blk, cur_d, s->imm, &sp_pop);
        blk_touch_sp(blk, cur_d);
        if (sp_pop) {
            blk_touch_sp(blk, cur_d - 1);
            blk_touch_push(blk, cur_d);
            return 0;
        }
        blk_touch_push(blk, cur_d + 1);
        return 1;

    case OP_READ_INTERNAL_REGISTER:
        if ((s->imm & 0x3FFU) == ASM_REG_TOS) {
            blk_touch_sp(blk, cur_d);
        }
        blk_touch_push(blk, cur_d + 1);
        return 1;

    case OP_WRITE_INTERNAL_REGISTER:
        blk_touch_sp(blk, cur_d);
        blk_touch_sp(blk, cur_d - 1);
        return -1;

    case OP_COPROCESSOR_READ:
        blk_touch_push(blk, cur_d + 1);
        return 1;

    case OP_BLOCK_0_WRITE: case OP_BLOCK_1_WRITE:
    case OP_BLOCK_2_WRITE: case OP_BLOCK_3_WRITE:
        blk_touch_val_op(blk, cur_d, s->imm, &sp_pop);
        if (sp_pop) {
            blk_touch_sp(blk, cur_d - 1);
            return -1;
        }
        return 0;

    case OP_BLOCK_0_READ: case OP_BLOCK_1_READ:
    case OP_BLOCK_2_READ: case OP_BLOCK_3_READ:
    case OP_BLOCK_0_READ_SHIFT: case OP_BLOCK_1_READ_SHIFT:
    case OP_BLOCK_2_READ_SHIFT: case OP_BLOCK_3_READ_SHIFT:
        blk_touch_push(blk, cur_d + 1);
        return 1;

    case OP_BLOCK_0_READ_TEST: case OP_BLOCK_1_READ_TEST:
    case OP_BLOCK_2_READ_TEST: case OP_BLOCK_3_READ_TEST:
        blk_touch_sp(blk, cur_d);
        return 0;

    case OP_JUMP:
        blk_touch_val_op(blk, cur_d, s->imm, &sp_pop);
        if (sp_pop) {
            blk_touch_sp(blk, cur_d - 1);
            return -1;
        }
        return 0;

    default:
        if (jit_is_cond_branch(hid)) {
            bool on_true;
            uint32_t tp, ep;
            jit_cond_branch_info(hid, &on_true, &tp, &ep);
            blk_touch_sp(blk, cur_d);
            uint32_t maxp = (tp > ep) ? tp : ep;
            if (maxp > 0U) {
                blk_touch_sp(blk, cur_d - (int32_t)maxp);
            }
        }
        return 0;
    }
}

static void jit_build_block(const JitPageCtx *pc, uint16_t start_slot, JitBlock *blk) {
    memset(blk, 0, sizeof(*blk));

    uint16_t s = start_slot;
    int32_t cur_d = 0;

    while (blk->len < JIT_MAX_BLOCK_LEN) {
        const IvoryDecodedSlot *cur = &pc->slots[s];
        uint16_t hid = jit_unmask_hid(cur);

        if (!jit_can_compile_slot(cur, hid)) {
            if (blk->len == 0U) {
                blk->slots[0] = s;
                blk->hids[0] = hid;
                blk->len = 1U;
                blk->first_uncompiled = true;
            }
            break;
        }

        blk->slots[blk->len] = s;
        blk->hids[blk->len] = hid;
        cur_d += blk_analyze_op(blk, cur, hid, cur_d);
        blk->len++;

        if (jit_is_terminator(hid)) {
            break;
        }

        int32_t next_s = (int32_t)s + (int32_t)cur->stride;
        if (next_s < 0 || next_s >= 512) {
            break;
        }
        if (pc->is_leader[next_s]) {
            /* Keep an unpaired trailing OP_BLOCK_N_WRITE fused with a matching next_s
             * even if next_s became a leader from a mid-pair bailout. */
            if (hid >= OP_BLOCK_0_WRITE && hid <= OP_BLOCK_3_WRITE &&
                blk->len < JIT_MAX_BLOCK_LEN &&
                jit_unmask_hid(&pc->slots[next_s]) == hid &&
                jit_can_compile_slot(&pc->slots[next_s], hid)) {
                uint32_t run = 0U;
                while (run < blk->len && blk->hids[blk->len - 1U - run] == hid) {
                    run++;
                }
                int32_t after2 = next_s + (int32_t)pc->slots[next_s].stride;
                bool ok_after = (after2 < 0 || after2 >= 512 || pc->is_leader[after2]);
                bool seen2 = false;
                for (uint32_t i = 0U; i < blk->len; i++) {
                    if (blk->slots[i] == (uint16_t)next_s) {
                        seen2 = true;
                        break;
                    }
                }
                if ((run & 1U) != 0U && ok_after && !seen2) {
                    const IvoryDecodedSlot *nxt = &pc->slots[next_s];
                    blk->slots[blk->len] = (uint16_t)next_s;
                    blk->hids[blk->len] = hid;
                    cur_d += blk_analyze_op(blk, nxt, hid, cur_d);
                    blk->len++;
                }
            }
            break;
        }
        bool seen = false;
        for (uint32_t i = 0U; i < blk->len; i++) {
            if (blk->slots[i] == (uint16_t)next_s) {
                seen = true;
                break;
            }
        }
        if (seen) {
            break;
        }
        s = (uint16_t)next_s;
    }

    if (!blk->first_uncompiled && blk->len >= 2U) {
        uint16_t h_pred = blk->hids[blk->len - 2U];
        uint16_t h_br   = blk->hids[blk->len - 1U];
        if (jit_is_cond_branch(h_br) &&
            jit_is_fusable_pred(h_pred, &pc->slots[blk->slots[blk->len - 2U]])) {
            bool on_true;
            uint32_t tp, ep;
            jit_cond_branch_info(h_br, &on_true, &tp, &ep);
            if (tp >= 1U && ep >= 1U) {
                blk->fused_tail = true;
            }
        }
    }

    if (blk->has_sp_ref && (blk->max_sp_ref - blk->min_sp_ref) >= 128) {
        blk->impossible_bounds = true;
    }
    if (blk->has_push && (blk->max_push_d - blk->min_push_d) >= 112) {
        blk->impossible_bounds = true;
    }
    if (blk->has_fp_ref && (blk->max_fp_off - blk->min_fp_off) >= 128) {
        blk->impossible_bounds = true;
    }
    if (blk->has_lp_ref && (blk->max_lp_off - blk->min_lp_off) >= 128) {
        blk->impossible_bounds = true;
    }
}

/* ========================================================================== *
 * 6. PASS 3: LOW-LEVEL EMITTER BUILDING BLOCKS                               *
 * ========================================================================== */

static inline void emit_write_through_tos(IvoryJitBuf *b) {
    jit_mov_rr32(b, JREG_RCX, JREG_R13);
    jit_and_ri32(b, JREG_RCX, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
}

static inline void emit_reload_tos(IvoryJitBuf *b) {
    jit_mov_rr32(b, JREG_RCX, JREG_R13);
    jit_and_ri32(b, JREG_RCX, 127);
    jit_mov_rm64_sib(b, JREG_R12, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE);
}

static inline void emit_commit_push(IvoryJitBuf *b, JitReg val_reg, bool do_wt) {
    jit_add_ri32(b, JREG_R13, 1);
    if (val_reg != JREG_R12) {
        jit_mov_rr64(b, JREG_R12, val_reg);
    }
    if (do_wt) {
        emit_write_through_tos(b);
    }
}

static inline void emit_adjust_sp_and_reload(IvoryJitBuf *b, int32_t delta) {
    if (delta != 0) {
        jit_add_ri32(b, JREG_R13, delta);
        emit_reload_tos(b);
    }
}

static inline void emit_compute_ea(IvoryJitBuf *b, JitReg dst, uint32_t imm) {
    uint32_t mode = (imm >> 8) & 3U;
    uint32_t off  = imm & 0xFFU;
    if (mode == 0U) {
        if (off == 0U) {
            jit_mov_rr32(b, dst, JREG_R14);
        } else {
            jit_lea_disp32(b, dst, JREG_R14, (int32_t)off);
        }
    } else if (mode == 1U) {
        jit_mov_rm32(b, dst, JREG_RBX, CPU_OFF_LP);
        if (off != 0U) {
            jit_add_ri32(b, dst, (int32_t)off);
        }
    } else {
        int32_t sp_off = (int32_t)off - 255;
        if (sp_off == 0) {
            jit_mov_rr32(b, dst, JREG_R13);
        } else {
            jit_lea_disp32(b, dst, JREG_R13, sp_off);
        }
    }
}

static inline void emit_load_ea_word(IvoryJitBuf *b, JitReg dst, JitReg tmp, uint32_t imm) {
    uint32_t mode = (imm >> 8) & 3U;
    uint32_t off  = imm & 0xFFU;
    if (mode == 2U && off == 255U) {
        jit_mov_rr64(b, dst, JREG_R12);
        return;
    }
    emit_compute_ea(b, tmp, imm);
    jit_and_ri32(b, tmp, 127);
    jit_mov_rm64_sib(b, dst, JREG_RBX, tmp, 3U, CPU_OFF_STACK_CACHE);
}

static inline void emit_load_val_op(IvoryJitBuf *b, JitReg dst, JitReg tmp,
                                    uint32_t imm, bool signed_imm, bool *out_sp_pop) {
    uint32_t mode = (imm >> 8) & 3U;
    uint32_t off  = imm & 0xFFU;
    *out_sp_pop = false;

    if (mode == 3U) {
        uint32_t payload = signed_imm ? (uint32_t)(int32_t)(int8_t)off : off;
        uint64_t word = (uint64_t)(ASM_TAG_FIXNUM_HI) | (uint64_t)payload;
        jit_mov_ri64(b, dst, word);
    } else if (mode == 2U && off == 0U) {
        *out_sp_pop = true;
        jit_mov_rr64(b, dst, JREG_R12);
    } else {
        emit_load_ea_word(b, dst, tmp, imm);
    }
}

static inline void emit_load_bin_args(IvoryJitBuf *b, uint32_t imm, bool signed_imm,
                                      bool *out_sp_pop) {
    uint32_t mode = (imm >> 8) & 3U;
    uint32_t off  = imm & 0xFFU;
    if (mode == 2U && off == 0U) {
        *out_sp_pop = true;
        jit_mov_rr64(b, JREG_R10, JREG_R12);
        jit_lea_disp32(b, JREG_RAX, JREG_R13, -1);
        jit_and_ri32(b, JREG_RAX, 127);
        jit_mov_rm64_sib(b, JREG_R9, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE);
    } else {
        *out_sp_pop = false;
        jit_mov_rr64(b, JREG_R9, JREG_R12);
        emit_load_val_op(b, JREG_R10, JREG_RAX, imm, signed_imm, out_sp_pop);
    }
}

static inline void emit_commit_bin_pop(IvoryJitBuf *b, JitReg res_reg, bool sp_pop, bool do_wt) {
    if (sp_pop) {
        jit_sub_ri32(b, JREG_R13, 1);
    }
    if (res_reg != JREG_R12) {
        jit_mov_rr64(b, JREG_R12, res_reg);
    }
    if (do_wt) {
        emit_write_through_tos(b);
    }
}

static inline void emit_commit_unary(IvoryJitBuf *b, JitReg res_reg, bool sp_pop, bool do_wt) {
    if (!sp_pop) {
        jit_add_ri32(b, JREG_R13, 1);
    }
    if (res_reg != JREG_R12) {
        jit_mov_rr64(b, JREG_R12, res_reg);
    }
    if (do_wt) {
        emit_write_through_tos(b);
    }
}

static inline void emit_check_dtp(JitPageCtx *pc, JitReg reg, uint32_t dtp,
                                  uint32_t k, uint32_t slot) {
    IvoryJitBuf *b = &pc->jb;
    jit_mov_rr64(b, JREG_RAX, reg);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_al_i8(b, 0x3FU);
    jit_cmp_al_i8(b, (uint8_t)dtp);
    jit_emit_jcc_bail(pc, JCC_NE, k, slot);
}

/* Single-branch check that BOTH %r9 and %r10 have DTP_FIXNUM (8), skipping
 * any operand already statically proven to be DTP_FIXNUM! */
static inline void emit_check_bin_fixnum(JitPageCtx *pc, uint32_t imm, bool sp_pop,
                                         bool tos_is_fixnum, uint32_t k, uint32_t slot) {
    bool arg1_known = (!sp_pop && tos_is_fixnum);
    bool arg2_known = (((imm >> 8) & 3U) == 3U) || (sp_pop && tos_is_fixnum);
    if (arg1_known && arg2_known) {
        return;
    }
    if (arg1_known) {
        emit_check_dtp(pc, JREG_R10, ASM_DTP_FIXNUM, k, slot);
        return;
    }
    if (arg2_known) {
        emit_check_dtp(pc, JREG_R9, ASM_DTP_FIXNUM, k, slot);
        return;
    }
    /* Combined 1-branch check: (((r9>>32)^8) | ((r10>>32)^8)) & 0x3F == 0 */
    IvoryJitBuf *b = &pc->jb;
    jit_mov_rr64(b, JREG_RAX, JREG_R9);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_xor_ri32(b, JREG_RAX, ASM_DTP_FIXNUM);
    jit_mov_rr64(b, JREG_RCX, JREG_R10);
    jit_shr_ri64(b, JREG_RCX, 32U);
    jit_xor_ri32(b, JREG_RCX, ASM_DTP_FIXNUM);
    jit_or_rr32(b, JREG_RAX, JREG_RCX);
    jit_test_ri32(b, JREG_RAX, 0x3FU);
    jit_emit_jcc_bail(pc, JCC_NE, k, slot);
}

static void emit_branch_to_slot(JitPageCtx *pc, int32_t target_slot, uint32_t L,
                                bool check_back_irq, int32_t fallthrough_slot) {
    IvoryJitBuf *b = &pc->jb;
    jit_sub_ri64(b, JREG_R15, (int32_t)L);

    if (target_slot >= 0 && target_slot < 512) {
        jit_emit_jcc_bexit(pc, JCC_E, target_slot);
        if (check_back_irq) {
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_CR);
            jit_test_ri32(b, JREG_RAX, UINT32_C(0x00400000)); /* CR.call_started */
            uint32_t j_cs = jit_jcc_rel8_ph(b, JCC_NE);
            jit_test_ri32(b, JREG_RAX, UINT32_C(0x38000000)); /* trace bits */
            jit_emit_jcc_bexit(pc, JCC_NE, target_slot);
            /* CR.trap_mode >= 2 (TRAP/FEP): neither IRQ nor preempt_reg can fire */
            jit_test_ri32(b, JREG_RAX, UINT32_C(0x80000000));
            uint32_t j_tm2 = jit_jcc_rel8_ph(b, JCC_NE);
            /* CR.trap_mode == 1 (EXTRA_STACK): skip preempt & low-prio IRQ, check HP IRQ only */
            jit_mov_rm64(b, JREG_RCX, JREG_RBP, CTX_OFF_IRQ_ACTIVE_PTR);
            jit_test_ri32(b, JREG_RAX, UINT32_C(0x40000000));
            uint32_t j_extra = jit_jcc_rel8_ph(b, JCC_NE);
            /* EMULATOR mode (trap_mode == 0): check preempt_reg & any IRQ */
            jit_test_mi8(b, JREG_RBX, CPU_OFF_PREEMPT_REG, 1U);
            jit_emit_jcc_bexit(pc, JCC_NE, target_slot);
            jit_cmp_mi32(b, JREG_RCX, 0, 0);
            jit_emit_jcc_bexit(pc, JCC_NE, target_slot);
            uint32_t j_done = jit_jmp_rel8_ph(b);
            jit_patch_rel8(b, j_extra, b->pos);
            jit_test_mi32(b, JREG_RCX, 0, UINT32_C(0x4FF7FF0D)); /* MERLIN_IRQ_HP_MASK */
            jit_emit_jcc_bexit(pc, JCC_NE, target_slot);
            jit_patch_rel8(b, j_cs, b->pos);
            jit_patch_rel8(b, j_tm2, b->pos);
            jit_patch_rel8(b, j_done, b->pos);
        }
        if (target_slot != fallthrough_slot) {
            jit_emit_jmp_intra(pc, (uint16_t)target_slot);
        }
    } else {
        int32_t word_off = 0;
        uint32_t phase = 0U;
        jit_slot_to_word_phase(target_slot, &word_off, &phase);
        jit_mov_rm32(b, JREG_RAX, JREG_RBP, CTX_OFF_PAGE_BASE_VMA);
        if (word_off != 0) {
            jit_add_ri32(b, JREG_RAX, word_off);
        }
        jit_mov_ri32(b, JREG_RCX, phase);
        jit_emit_jmp_stub(pc,
                          check_back_irq ? pc->stubs->cross_page_chk_irq : pc->stubs->cross_page,
                          check_back_irq ? pc->isl_cross_page_chk_irq : pc->isl_cross_page);
    }
}

/* ========================================================================== *
 * 7. PASS 3: PREDICATE CONDITION EVALUATOR (SHARED BY STANDALONE & FUSED)    *
 * ========================================================================== */

static JitCC emit_pred_cond(JitPageCtx *pc, const IvoryDecodedSlot *s, uint16_t hid,
                            uint32_t k, uint32_t slot, bool tos_is_fixnum,
                            int32_t *out_pred_delta) {
    IvoryJitBuf *b = &pc->jb;
    bool sp_pop = false;

    switch (hid) {
    case OP_PUSH: {
        emit_load_ea_word(b, JREG_RAX, JREG_RAX, s->imm);
        jit_shr_ri64(b, JREG_RAX, 32U);
        jit_and_al_i8(b, 0x3FU);
        jit_cmp_al_i8(b, ASM_DTP_NIL);
        *out_pred_delta = 1;
        return JCC_NE;
    }

    case OP_TYPE_MEMBER_0: case OP_TYPE_MEMBER_1:
    case OP_TYPE_MEMBER_2: case OP_TYPE_MEMBER_3:
    case OP_TYPE_MEMBER_NO_POP_0: case OP_TYPE_MEMBER_NO_POP_1:
    case OP_TYPE_MEMBER_NO_POP_2: case OP_TYPE_MEMBER_NO_POP_3: {
        uint32_t imm10 = s->imm & 0x3FFU;
        uint32_t field = ((hid & 3U) << 2) | ((imm10 >> 8) & 3U);
        uint32_t bit_base = field * 4U;
        uint32_t mask = imm10 & 0xFFU;
        uint64_t dtp_mask64 = 0ULL;
        for (uint32_t dtp = 0U; dtp < 64U; dtp++) {
            uint32_t bi = (dtp - bit_base) & 63U;
            if (bi < 8U && ((mask >> bi) & 1U) != 0U) {
                dtp_mask64 |= (UINT64_C(1) << dtp);
            }
        }
        jit_mov_rr64(b, JREG_RAX, JREG_R12);
        jit_shr_ri64(b, JREG_RAX, 32U);
        jit_and_ri32(b, JREG_RAX, 0x3F);
        jit_mov_ri64(b, JREG_RCX, dtp_mask64);
        jit_bt_rr64(b, JREG_RCX, JREG_RAX);
        *out_pred_delta = ((hid & 4U) != 0U) ? 1 : 0;
        return JCC_B;
    }

    case OP_ZEROP:
    case OP_MINUSP:
    case OP_PLUSP: {
        uint32_t mode = (s->imm >> 8) & 3U;
        uint32_t off  = s->imm & 0xFFU;
        if (mode == 2U && off == 0U) {
            if (!tos_is_fixnum) {
                emit_check_dtp(pc, JREG_R12, ASM_DTP_FIXNUM, k, slot);
            }
            jit_test_rr32(b, JREG_R12, JREG_R12);
            *out_pred_delta = 0;
        } else {
            emit_load_val_op(b, JREG_R10, JREG_RAX, s->imm, true, &sp_pop);
            if (mode != 3U) {
                emit_check_dtp(pc, JREG_R10, ASM_DTP_FIXNUM, k, slot);
            }
            jit_test_rr32(b, JREG_R10, JREG_R10);
            *out_pred_delta = 1;
        }
        if (hid == OP_ZEROP)  { return JCC_E; }
        if (hid == OP_MINUSP) { return JCC_S; }
        return JCC_G;
    }

    case OP_ENDP: {
        emit_load_val_op(b, JREG_R10, JREG_RAX, s->imm, true, &sp_pop);
        jit_mov_rr64(b, JREG_RAX, JREG_R10);
        jit_shr_ri64(b, JREG_RAX, 32U);
        jit_and_ri32(b, JREG_RAX, 0x3F);
        jit_sub_ri32(b, JREG_RAX, ASM_DTP_NIL);
        jit_cmp_ri32(b, JREG_RAX, 1);
        jit_emit_jcc_bail(pc, JCC_A, k, slot);
        jit_test_rr32(b, JREG_RAX, JREG_RAX);
        *out_pred_delta = sp_pop ? 0 : 1;
        return JCC_E;
    }

    case OP_EQ:
    case OP_EQ_NO_POP: {
        if (((s->imm >> 8) & 3U) == 3U) {
            int32_t imm8 = (int32_t)(int8_t)(s->imm & 0xFFU);
            *out_pred_delta = (hid == OP_EQ_NO_POP) ? 1 : 0;
            if (tos_is_fixnum) {
                jit_cmp_ri32(b, JREG_R12, imm8);
                return JCC_E;
            }
            uint64_t word = (uint64_t)(ASM_TAG_FIXNUM_HI) | (uint64_t)(uint32_t)imm8;
            jit_mov_ri64(b, JREG_RAX, word);
            jit_xor_rr64(b, JREG_RAX, JREG_R12);
            jit_shl_ri64(b, JREG_RAX, 26U);
            return JCC_E;
        }
        emit_load_bin_args(b, s->imm, true, &sp_pop);
        jit_xor_rr64(b, JREG_R9, JREG_R10);
        jit_shl_ri64(b, JREG_R9, 26U);
        *out_pred_delta = (hid == OP_EQ_NO_POP) ? (sp_pop ? 0 : 1) : (sp_pop ? -1 : 0);
        return JCC_E;
    }

    case OP_EQL:
    case OP_EQL_NO_POP: {
        emit_load_bin_args(b, s->imm, true, &sp_pop);
        jit_mov_rr64(b, JREG_RAX, JREG_R9);
        jit_shr_ri64(b, JREG_RAX, 32U);
        jit_and_ri32(b, JREG_RAX, 0x3F);
        jit_mov_rr64(b, JREG_RCX, JREG_R10);
        jit_shr_ri64(b, JREG_RCX, 32U);
        jit_and_ri32(b, JREG_RCX, 0x3F);
        jit_cmp_rr32(b, JREG_RAX, JREG_RCX);
        uint32_t j_diff_dtp = jit_jcc_rel8_ph(b, JCC_NE);
        jit_cmp_rr32(b, JREG_R9, JREG_R10);
        uint32_t j_eq_ptr = jit_jcc_rel8_ph(b, JCC_E);
        jit_sub_ri32(b, JREG_RAX, ASM_DTP_DOUBLE_FLOAT);
        jit_cmp_ri32(b, JREG_RAX, 4);
        jit_emit_jcc_bail(pc, JCC_BE, k, slot);
        jit_patch_rel8(b, j_diff_dtp, b->pos);
        jit_mov_ri32(b, JREG_RAX, 1U);
        jit_test_rr32(b, JREG_RAX, JREG_RAX);
        uint32_t j_done = jit_jmp_rel8_ph(b);
        jit_patch_rel8(b, j_eq_ptr, b->pos);
        jit_xor_rr32(b, JREG_RAX, JREG_RAX);
        jit_patch_rel8(b, j_done, b->pos);
        *out_pred_delta = (hid == OP_EQL_NO_POP) ? (sp_pop ? 0 : 1) : (sp_pop ? -1 : 0);
        return JCC_E;
    }

    case OP_LESSP:
    case OP_LESSP_NO_POP:
    case OP_GREATERP:
    case OP_GREATERP_NO_POP:
    case OP_EQUAL_NUMBER:
    case OP_EQUAL_NUMBER_NO_POP:
    case OP_LOGTEST:
    case OP_LOGTEST_NO_POP: {
        bool is_np = (hid == OP_LESSP_NO_POP || hid == OP_GREATERP_NO_POP ||
                      hid == OP_EQUAL_NUMBER_NO_POP || hid == OP_LOGTEST_NO_POP);
        if (((s->imm >> 8) & 3U) == 3U) {
            int32_t imm8 = (int32_t)(int8_t)(s->imm & 0xFFU);
            if (!tos_is_fixnum) {
                emit_check_dtp(pc, JREG_R12, ASM_DTP_FIXNUM, k, slot);
            }
            *out_pred_delta = is_np ? 1 : 0;
            if (hid == OP_LOGTEST || hid == OP_LOGTEST_NO_POP) {
                jit_test_ri32(b, JREG_R12, (uint32_t)imm8);
                return JCC_NE;
            }
            jit_cmp_ri32(b, JREG_R12, imm8);
            if (hid == OP_LESSP || hid == OP_LESSP_NO_POP)       { return JCC_L; }
            if (hid == OP_GREATERP || hid == OP_GREATERP_NO_POP) { return JCC_G; }
            return JCC_E;
        }
        emit_load_bin_args(b, s->imm, true, &sp_pop);
        emit_check_bin_fixnum(pc, s->imm, sp_pop, tos_is_fixnum, k, slot);
        *out_pred_delta = is_np ? (sp_pop ? 0 : 1) : (sp_pop ? -1 : 0);
        if (hid == OP_LOGTEST || hid == OP_LOGTEST_NO_POP) {
            jit_test_rr32(b, JREG_R9, JREG_R10);
            return JCC_NE;
        }
        jit_cmp_rr32(b, JREG_R9, JREG_R10);
        if (hid == OP_LESSP || hid == OP_LESSP_NO_POP)       { return JCC_L; }
        if (hid == OP_GREATERP || hid == OP_GREATERP_NO_POP) { return JCC_G; }
        return JCC_E;
    }

    default:
        *out_pred_delta = 0;
        return JCC_E;
    }
}

/* ========================================================================== *
 * 8. PASS 3: COMPACT SINGLE-INSTRUCTION EMITTER                              *
 * ========================================================================== */

/* True iff op (next_slot, next_hid) CANNOT bail, reads ONLY %r12/IMM (never stack_cache
 * via FP/LP/SP-idx), and overwrites stack_cache[sp] at the exact same sp — allowing the
 * immediately preceding op to safely elide its dead emit_write_through_tos()! */
static inline bool jit_next_overwrites_tos_safely(const IvoryDecodedSlot *ns, uint16_t nhid,
                                                  bool next_tos_is_fixnum) {
    uint32_t mode = (ns->imm >> 8) & 3U;
    uint32_t off  = ns->imm & 0xFFU;
    switch (nhid) {
    case OP_TYPE_MEMBER_0: case OP_TYPE_MEMBER_1:
    case OP_TYPE_MEMBER_2: case OP_TYPE_MEMBER_3:
        return true;
    case OP_SET_TAG:
    case OP_POINTER_PLUS:
    case OP_POINTER_DIFFERENCE:
    case OP_EQ:
        return (mode == 3U);
    case OP_TAG:
        return (mode == 2U && off == 0U);
    case OP_LDB:
        return next_tos_is_fixnum;
    case OP_32_BIT_PLUS:
    case OP_32_BIT_DIFFERENCE:
    case OP_LOGAND:
    case OP_LOGIOR:
    case OP_LOGXOR:
    case OP_LESSP:
    case OP_GREATERP:
    case OP_EQUAL_NUMBER:
    case OP_LOGTEST:
        return next_tos_is_fixnum && (mode == 3U);
    case OP_ZEROP:
    case OP_MINUSP:
    case OP_PLUSP:
        return next_tos_is_fixnum && (mode == 2U && off == 0U);
    default:
        return false;
    }
}

/* Predict statically whether emitting (s, hid) with tos_is_fixnum produces a DTP_FIXNUM TOS */
static inline bool jit_op_produces_fixnum(const IvoryDecodedSlot *s, uint16_t hid,
                                          bool tos_is_fixnum) {
    uint32_t mode = (s->imm >> 8) & 3U;
    uint32_t off  = s->imm & 0xFFU;
    bool sp_pop = (mode == 2U && off == 0U);
    if (hid >= 256U) {
        if (hid == HANDLER_FW_PUSH_CONST) {
            return ((s->aux & 0x3FU) == ASM_DTP_FIXNUM);
        }
        return (hid == HANDLER_FW_CALL_COMPILED_EVEN ||
                hid == HANDLER_FW_CALL_COMPILED_EVEN_PREFETCH ||
                hid == HANDLER_FW_CALL_COMPILED_ODD ||
                hid == HANDLER_FW_CALL_COMPILED_ODD_PREFETCH);
    }
    switch (hid) {
    case OP_NO_OP:
    case OP_MOVEM:
    case OP_INCREMENT:
    case OP_DECREMENT:
    case OP_POINTER_INCREMENT:
        return tos_is_fixnum;
    case OP_PUSH:
        return (mode == 3U) || (sp_pop && tos_is_fixnum);
    case OP_TAG:
    case OP_ADD:
    case OP_SUB:
    case OP_UNARY_MINUS:
    case OP_32_BIT_PLUS:
    case OP_32_BIT_DIFFERENCE:
    case OP_POINTER_DIFFERENCE:
    case OP_LDB:
    case OP_CHAR_LDB:
    case OP_P_LDB:
    case OP_DPB:
    case OP_LOGAND:
    case OP_LOGIOR:
    case OP_LOGXOR:
    case OP_LSH:
    case OP_ASH:
        return true;
    case OP_POINTER_PLUS:
        return (!sp_pop && tos_is_fixnum);
    case OP_SET_TAG:
        return (mode == 3U) && ((s->imm & 0x3FU) == ASM_DTP_FIXNUM);
    case OP_MEMORY_READ:
    case OP_BLOCK_0_READ: case OP_BLOCK_1_READ:
    case OP_BLOCK_2_READ: case OP_BLOCK_3_READ:
    case OP_BLOCK_0_READ_SHIFT: case OP_BLOCK_1_READ_SHIFT:
    case OP_BLOCK_2_READ_SHIFT: case OP_BLOCK_3_READ_SHIFT:
        return (((s->imm >> 5) & 1U) != 0U);
    default:
        return false;
    }
}

static bool emit_single_op(JitPageCtx *pc, const IvoryDecodedSlot *s, uint16_t hid,
                           uint32_t k, uint32_t slot, uint32_t L,
                           bool tos_is_fixnum, int32_t fallthrough_slot, bool do_wt) {
    IvoryJitBuf *b = &pc->jb;
    bool sp_pop = false;

    if (hid >= 256U) {
        switch (hid) {
        case HANDLER_FW_PUSH_CONST: {
            uint64_t w = ((uint64_t)s->aux << 32) | (uint64_t)s->imm;
            jit_mov_ri64(b, JREG_R12, w);
            emit_commit_push(b, JREG_R12, do_wt);
            return ((s->aux & 0x3FU) == ASM_DTP_FIXNUM);
        }
        case HANDLER_FW_PUSH_EVCP: {
            jit_mov_ri32(b, JREG_RAX, s->imm);
            jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
            jit_emit_call_stub(pc, pc->stubs->stub_read_data, pc->isl_stub_read_data);
            jit_clear_cdr64(b, JREG_R10);
            emit_commit_push(b, JREG_R10, do_wt);
            return false;
        }
        case HANDLER_FW_CALL_INDIRECT:
        case HANDLER_FW_CALL_INDIRECT_PREFETCH: {
            jit_mov_ri32(b, JREG_RAX, s->imm);
            jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
            jit_emit_call_stub(pc, pc->stubs->stub_fw_call_indirect, pc->isl_stub_fw_call_indirect);
            return false;
        }
        case HANDLER_FW_CALL_COMPILED_EVEN:
        case HANDLER_FW_CALL_COMPILED_EVEN_PREFETCH:
        case HANDLER_FW_CALL_COMPILED_ODD:
        case HANDLER_FW_CALL_COMPILED_ODD_PREFETCH: {
            uint64_t tag = (hid == HANDLER_FW_CALL_COMPILED_EVEN ||
                            hid == HANDLER_FW_CALL_COMPILED_EVEN_PREFETCH)
                               ? (uint64_t)(ASM_TAG_EVEN_PC_HI)
                               : (uint64_t)(ASM_TAG_ODD_PC_HI);
            jit_mov_ri64(b, JREG_R10, tag | (uint64_t)s->imm);
            /* saved_cont = (continuation & NO_CDR) | CDR_JUMP */
            jit_mov_rm64(b, JREG_RAX, JREG_RBX, CPU_OFF_CONT);
            jit_clear_cdr64(b, JREG_RAX);
            jit_bts_ri64(b, JREG_RAX, 38U);
            jit_bts_ri64(b, JREG_RAX, 39U);
            jit_lea_disp32(b, JREG_RDX, JREG_R13, 1);
            jit_and_ri32(b, JREG_RDX, 127);
            jit_mov_mr64_sib(b, JREG_RBX, JREG_RDX, 3U, CPU_OFF_STACK_CACHE, JREG_RAX);
            /* saved_cr = CDR_JUMP | DTP_FIXNUM | cr.raw */
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_CR);
            jit_mov_ri64(b, JREG_RCX, (uint64_t)(ASM_CDR_JUMP_HI) | (uint64_t)(ASM_TAG_FIXNUM_HI));
            jit_or_rr64(b, JREG_RAX, JREG_RCX);
            jit_add_ri32(b, JREG_R13, 2);
            jit_mov_rr64(b, JREG_R12, JREG_RAX);
            emit_write_through_tos(b);
            /* CR.call_started = 1 (bit 22), CR.extra_argument = 0 (bit 8); continuation = %r10 */
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_CR);
            jit_and_ri32(b, JREG_RAX, (int32_t)~UINT32_C(0x00000100));
            jit_or_ri32(b, JREG_RAX, (int32_t)UINT32_C(0x00400000));
            jit_mov_mr32(b, JREG_RBX, CPU_OFF_CR, JREG_RAX);
            jit_mov_mr64(b, JREG_RBX, CPU_OFF_CONT, JREG_R10);
            return true; /* saved_cr is DTP_FIXNUM */
        }
        default:
            return false;
        }
    }

    switch (hid) {
    case OP_NO_OP:
        return tos_is_fixnum;

    case OP_PUSH: {
        bool is_imm = (((s->imm >> 8) & 3U) == 3U);
        emit_load_val_op(b, JREG_R12, JREG_RAX, s->imm, false, &sp_pop);
        if (!is_imm) {
            jit_clear_cdr64(b, JREG_R12);
        }
        emit_commit_unary(b, JREG_R12, sp_pop, do_wt);
        return is_imm || (sp_pop && tos_is_fixnum);
    }

    case OP_PUSH_N_NILS: {
        uint32_t n = s->imm & 0xFFU;
        if (n == 0U) {
            return tos_is_fixnum;
        }
        jit_mov_ri64(b, JREG_R12, (uint64_t)(ASM_WORD_NIL));
        for (uint32_t i = 1U; i <= n; i++) {
            jit_lea_disp32(b, JREG_RAX, JREG_R13, (int32_t)i);
            jit_and_ri32(b, JREG_RAX, 127);
            jit_mov_mr64_sib(b, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
        }
        jit_add_ri32(b, JREG_R13, (int32_t)n);
        return false;
    }

    case OP_PUSH_ADDRESS: {
        emit_compute_ea(b, JREG_R12, s->imm);
        jit_mov_ri64(b, JREG_RCX, (uint64_t)(ASM_TAG_LOCATIVE_HI));
        jit_or_rr64(b, JREG_R12, JREG_RCX);
        emit_commit_push(b, JREG_R12, do_wt);
        return false;
    }

    case OP_PUSH_ADDRESS_SP_RELATIVE: {
        emit_load_val_op(b, JREG_R10, JREG_RAX, s->imm, false, &sp_pop);
        if (((s->imm >> 8) & 3U) != 3U && !(sp_pop && tos_is_fixnum)) {
            emit_check_dtp(pc, JREG_R10, ASM_DTP_FIXNUM, k, slot);
        }
        jit_mov_rr32(b, JREG_RAX, JREG_R13);
        jit_sub_rr32(b, JREG_RAX, JREG_R10);
        jit_sub_ri32(b, JREG_RAX, 1);
        jit_mov_ri64(b, JREG_RCX, (uint64_t)(ASM_TAG_LOCATIVE_HI));
        jit_or_rr64(b, JREG_RAX, JREG_RCX);
        emit_commit_unary(b, JREG_RAX, sp_pop, do_wt);
        return false;
    }

    case OP_PUSH_INSTANCE_VARIABLE: {
        jit_mov_ri32(b, JREG_RSI, s->imm & 0xFFU);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_push_instance_var, pc->isl_stub_push_instance_var);
        return false;
    }

    case OP_PUSH_LEXICAL_VAR_0: case OP_PUSH_LEXICAL_VAR_1:
    case OP_PUSH_LEXICAL_VAR_2: case OP_PUSH_LEXICAL_VAR_3:
    case OP_PUSH_LEXICAL_VAR_4: case OP_PUSH_LEXICAL_VAR_5:
    case OP_PUSH_LEXICAL_VAR_6: case OP_PUSH_LEXICAL_VAR_7: {
        emit_load_val_op(b, JREG_R10, JREG_RAX, s->imm, true, &sp_pop);
        jit_mov_ri32(b, JREG_RDI, (uint32_t)(hid & 7U));
        jit_mov_ri32(b, JREG_R11, sp_pop ? 1U : 0U);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_push_lexical_var, pc->isl_stub_push_lexical_var);
        return false;
    }

    case OP_TAKE_VALUES: {
        jit_mov_ri32(b, JREG_RDI, s->imm & 0xFFU);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_take_values, pc->isl_stub_take_values);
        emit_branch_to_slot(pc, (int32_t)slot + (int32_t)s->stride, L, false, fallthrough_slot);
        return false;
    }

    case OP_POP: {
        emit_compute_ea(b, JREG_RAX, s->imm);
        jit_sub_ri32(b, JREG_R13, 1);
        jit_and_ri32(b, JREG_RAX, 127);
        jit_mov_mr64_sib(b, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
        emit_reload_tos(b);
        return false;
    }

    case OP_MOVEM: {
        emit_compute_ea(b, JREG_RAX, s->imm);
        jit_and_ri32(b, JREG_RAX, 127);
        jit_mov_mr64_sib(b, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
        return tos_is_fixnum;
    }

    case OP_SET_SP_TO_ADDRESS: {
        emit_compute_ea(b, JREG_R13, s->imm);
        emit_reload_tos(b);
        emit_branch_to_slot(pc, (int32_t)slot + (int32_t)s->stride, L, false, fallthrough_slot);
        return false;
    }

    case OP_SET_SP_TO_ADDRESS_SAVE_TOS: {
        emit_compute_ea(b, JREG_R13, s->imm);
        emit_write_through_tos(b);
        emit_branch_to_slot(pc, (int32_t)slot + (int32_t)s->stride, L, false, fallthrough_slot);
        return false;
    }

    case OP_STACK_BLT_ADDRESS: {
        emit_compute_ea(b, JREG_RAX, s->imm);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_stack_blt_address, pc->isl_stub_stack_blt_address);
        emit_branch_to_slot(pc, (int32_t)slot + (int32_t)s->stride, L, false, fallthrough_slot);
        return false;
    }

    /* --- Control Flow & Call Terminators --- */
    case OP_START_CALL: {
        emit_load_val_op(b, JREG_R10, JREG_RAX, s->imm, true, &sp_pop);
        jit_mov_ri32(b, JREG_R11, sp_pop ? 1U : 0U);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_start_call, pc->isl_stub_start_call);
        emit_branch_to_slot(pc, (int32_t)slot + (int32_t)s->stride, L, false, fallthrough_slot);
        return false;
    }

    case OP_BRANCH: {
        int32_t delta = jit_sign_ext10(s->imm);
        if (delta == 0) {
            jit_emit_jmp_bail(pc, k, slot);
            return false;
        }
        emit_branch_to_slot(pc, (int32_t)slot + delta, L, delta <= 0, fallthrough_slot);
        return false;
    }

    case 0060U: case 0061U: case 0062U: case 0063U:
    case 0064U: case 0065U: case 0066U: case 0067U:
    case 0070U: case 0071U: case 0072U: case 0073U:
    case 0074U: case 0075U: case 0076U: case 0077U: {
        bool on_true;
        uint32_t tp, ep;
        jit_cond_branch_info(hid, &on_true, &tp, &ep);
        int32_t delta = jit_sign_ext10(s->imm);
        int32_t nt_slot = (int32_t)slot + (int32_t)s->stride;

        jit_mov_rr64(b, JREG_RAX, JREG_R12);
        jit_shr_ri64(b, JREG_RAX, 32U);
        jit_and_al_i8(b, 0x3FU);
        jit_cmp_al_i8(b, ASM_DTP_NIL);
        uint32_t j_nt = jit_jcc_rel8_ph(b, on_true ? JCC_E : JCC_NE);

        if (delta == 0) {
            jit_emit_jmp_bail(pc, k, slot);
        } else {
            emit_adjust_sp_and_reload(b, -(int32_t)tp);
            emit_branch_to_slot(pc, (int32_t)slot + delta, L, delta <= 0, -1);
        }

        jit_patch_rel8(b, j_nt, b->pos);
        emit_adjust_sp_and_reload(b, -(int32_t)ep);
        emit_branch_to_slot(pc, nt_slot, L, false, fallthrough_slot);
        return false;
    }

    case OP_LOOP_DECREMENT_TOS: {
        int32_t delta = jit_sign_ext10(s->imm);
        int32_t nt_slot = (int32_t)slot + (int32_t)s->stride;
        if (!tos_is_fixnum) {
            emit_check_dtp(pc, JREG_R12, ASM_DTP_FIXNUM, k, slot);
        }
        jit_mov_rr32(b, JREG_RAX, JREG_R12);
        jit_sub_ri32(b, JREG_RAX, 1);
        jit_emit_jcc_bail(pc, JCC_O, k, slot);
        jit_mov_rr32(b, JREG_R8, JREG_RAX);
        jit_tag_fixnum64(b, JREG_RAX);
        jit_mov_rr64(b, JREG_R12, JREG_RAX);
        emit_write_through_tos(b);
        jit_test_rr32(b, JREG_R8, JREG_R8);
        uint32_t j_nt = jit_jcc_rel8_ph(b, JCC_LE);
        emit_branch_to_slot(pc, (int32_t)slot + delta, L, delta <= 0, -1);
        jit_patch_rel8(b, j_nt, b->pos);
        emit_branch_to_slot(pc, nt_slot, L, false, fallthrough_slot);
        return false;
    }

    case OP_LOOP_INCREMENT_TOS_LESS_THAN: {
        int32_t delta = jit_sign_ext10(s->imm);
        int32_t nt_slot = (int32_t)slot + (int32_t)s->stride;
        if (!tos_is_fixnum) {
            emit_check_dtp(pc, JREG_R12, ASM_DTP_FIXNUM, k, slot);
        }
        jit_lea_disp32(b, JREG_RCX, JREG_R13, -1);
        jit_and_ri32(b, JREG_RCX, 127);
        jit_mov_rm64_sib(b, JREG_R9, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE);
        emit_check_dtp(pc, JREG_R9, ASM_DTP_FIXNUM, k, slot);
        jit_mov_rr32(b, JREG_RAX, JREG_R12);
        jit_add_ri32(b, JREG_RAX, 1);
        jit_emit_jcc_bail(pc, JCC_O, k, slot);
        jit_mov_rr32(b, JREG_R8, JREG_R12);
        jit_tag_fixnum64(b, JREG_RAX);
        jit_mov_rr64(b, JREG_R12, JREG_RAX);
        emit_write_through_tos(b);
        jit_cmp_rr32(b, JREG_R8, JREG_R9);
        uint32_t j_nt = jit_jcc_rel8_ph(b, JCC_GE);
        emit_branch_to_slot(pc, (int32_t)slot + delta, L, delta <= 0, -1);
        jit_patch_rel8(b, j_nt, b->pos);
        emit_branch_to_slot(pc, nt_slot, L, false, fallthrough_slot);
        return false;
    }

    case OP_JUMP: {
        emit_load_val_op(b, JREG_R10, JREG_RAX, s->imm, true, &sp_pop);
        jit_mov_rr64(b, JREG_RCX, JREG_R10);
        jit_shr_ri64(b, JREG_RCX, 32U);
        jit_and_ri32(b, JREG_RCX, 0x3F);
        jit_sub_ri32(b, JREG_RCX, ASM_DTP_EVEN_PC);
        jit_cmp_ri32(b, JREG_RCX, 1);
        jit_emit_jcc_bail(pc, JCC_A, k, slot);
        if (sp_pop) {
            emit_adjust_sp_and_reload(b, -1);
        }
        jit_bt_ri64(b, JREG_R10, 39U);
        uint32_t j_no_cdr = jit_jcc_rel8_ph(b, JCC_AE);
        jit_mov_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_CR);
        jit_and_ri32(b, JREG_RAX, (int32_t)~UINT32_C(0x00800000));
        jit_bt_ri64(b, JREG_R10, 38U);
        uint32_t j_no_b38 = jit_jcc_rel8_ph(b, JCC_AE);
        jit_or_ri32(b, JREG_RAX, (int32_t)UINT32_C(0x00800000));
        jit_patch_rel8(b, j_no_b38, b->pos);
        jit_mov_mr32(b, JREG_RBX, CPU_OFF_CR, JREG_RAX);
        jit_patch_rel8(b, j_no_cdr, b->pos);
        jit_mov_rr64(b, JREG_RCX, JREG_R10);
        jit_shr_ri64(b, JREG_RCX, 32U);
        jit_and_ri32(b, JREG_RCX, 0x3F);
        jit_sub_ri32(b, JREG_RCX, ASM_DTP_EVEN_PC);
        jit_mov_rr32(b, JREG_RAX, JREG_R10);
        jit_sub_ri64(b, JREG_R15, (int32_t)L);
        jit_emit_jmp_stub(pc, pc->stubs->cross_page_chk_irq, pc->isl_cross_page_chk_irq);
        return false;
    }

    case OP_FINISH_CALL_N: {
        int32_t next_slot = (int32_t)slot + (int32_t)s->stride;
        jit_mov_ri32(b, JREG_RDX, s->imm);
        jit_mov_ri32(b, JREG_RSI, (uint32_t)next_slot);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_jmp_stub(pc, pc->stubs->stub_finish_call_n, pc->isl_stub_finish_call_n);
        return false;
    }

    case OP_RETURN_SINGLE: {
        jit_mov_ri32(b, JREG_RDX, s->imm);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_jmp_stub(pc, pc->stubs->stub_return_single, pc->isl_stub_return_single);
        return false;
    }

    case OP_RETURN_MULTIPLE: {
        jit_mov_ri32(b, JREG_RDX, s->imm);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_jmp_stub(pc, pc->stubs->stub_return_multiple, pc->isl_stub_return_multiple);
        return false;
    }

    case OP_ENTRY_REST_ACCEPTED:
    case OP_ENTRY_REST_NOT_ACCEPTED: {
        bool rest_acc = (hid == OP_ENTRY_REST_ACCEPTED);
        uint32_t min_b = s->imm & 0xFFU;
        uint32_t max_b = (uint32_t)s->aux;
        uint32_t even_slot = slot & ~UINT32_C(1);
        if (max_b < min_b) {
            jit_emit_jmp_bail(pc, k, slot);
            return false;
        }
        jit_mov_rm32(b, JREG_RCX, JREG_RBX, CPU_OFF_CR);
        jit_test_ri32(b, JREG_RCX, UINT32_C(0x00020000));
        uint32_t j_apply = 0U;
        if (rest_acc) {
            j_apply = jit_jcc_rel32_ph(b, JCC_NE);
        } else {
            jit_emit_jcc_bail(pc, JCC_NE, k, slot);
        }
        jit_and_ri32(b, JREG_RCX, 0xFF);
        if (!rest_acc && min_b == max_b) {
            /* Fixed-arity non-rest fast path (>75% of Lisp functions): direct branch/fall-through */
            jit_cmp_ri32(b, JREG_RCX, (int32_t)min_b);
            jit_emit_jcc_bail(pc, JCC_NE, k, slot);
            emit_branch_to_slot(pc, (int32_t)even_slot + 2, L, false, fallthrough_slot);
            return false;
        }
        if (min_b > 0U) {
            jit_cmp_ri32(b, JREG_RCX, (int32_t)min_b);
            jit_emit_jcc_bail(pc, JCC_B, k, slot);
        }
        jit_cmp_ri32(b, JREG_RCX, (int32_t)max_b);
        uint32_t j_rest_no_apply = 0U;
        if (rest_acc) {
            j_rest_no_apply = jit_jcc_rel32_ph(b, JCC_A);
        } else {
            jit_emit_jcc_bail(pc, JCC_A, k, slot);
        }

        if (min_b == max_b) {
            /* OP_ENTRY_REST_ACCEPTED with nargs == min_b == max_b (no rest args passed) */
            emit_branch_to_slot(pc, (int32_t)even_slot + 2, L, false, -1);
        } else {
            int32_t base_slot = (int32_t)even_slot + 2 - 2 * (int32_t)min_b;
            jit_lea_sib32(b, JREG_RAX, JREG_RCX, JREG_RCX, 0U, base_slot);
            jit_sub_ri64(b, JREG_R15, (int32_t)L);
            jit_cmp_ri32(b, JREG_RAX, 512);
            uint32_t j_oob = jit_jcc_rel8_ph(b, JCC_AE);
            jit_test_rr64(b, JREG_R15, JREG_R15);
            jit_jcc_to(b, JCC_E, pc->isl_exit_budget_slot);
            jit_mov_rm64(b, JREG_RCX, JREG_RBP, JCTX_OFF_CUR_SLOTS);
            jit_mov_rm64_sib(b, JREG_RCX, JREG_RCX, JREG_RAX, 3U, 0);
            jit_jmp_r(b, JREG_RCX);
            jit_patch_rel8(b, j_oob, b->pos);
            jit_shr_ri32(b, JREG_RAX, 1U);
            jit_add_rm32(b, JREG_RAX, JREG_RBP, CTX_OFF_PAGE_BASE_VMA);
            jit_mov_ri32(b, JREG_RCX, 0U);
            jit_emit_jmp_stub(pc, pc->stubs->cross_page, pc->isl_cross_page);
        }

        if (rest_acc) {
            int32_t rest_slot = (int32_t)even_slot + 2 * ((int32_t)(max_b - min_b) + 2);

            /* !apply && nargs > max_b (isa_call.c:954-973): set TOS.cdr=CDR_NIL,
             * push DTP_LIST(fp + max_b), branch to rest_slot */
            jit_patch_rel32(b, j_rest_no_apply, b->pos);
            jit_mov_rr32(b, JREG_RAX, JREG_R13);
            jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
            jit_cmp_ri32(b, JREG_RAX, 111); /* checks BOTH sp in SC and (sp+1)-sc_lower < 112 */
            jit_emit_jcc_bail(pc, JCC_AE, k, slot);
            jit_lea_disp32(b, JREG_RAX, JREG_R13, 1);
            jit_xor_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_OVERFLOW);
            jit_test_ri32(b, JREG_RAX, 0x7CU);
            jit_emit_jcc_bail(pc, JCC_E, k, slot);
            jit_clear_cdr64(b, JREG_R12);
            jit_bts_ri64(b, JREG_R12, 38U); /* IVORY_CDR_NIL (1) */
            emit_write_through_tos(b);
            if (max_b == 0U) {
                jit_mov_rr32(b, JREG_R12, JREG_R14);
            } else {
                jit_lea_disp32(b, JREG_R12, JREG_R14, (int32_t)max_b);
            }
            jit_mov_ri64(b, JREG_RAX, (uint64_t)(ASM_TAG_LIST_HI));
            jit_or_rr64(b, JREG_R12, JREG_RAX);
            jit_add_ri32(b, JREG_R13, 1);
            emit_write_through_tos(b);
            emit_branch_to_slot(pc, rest_slot, L, false, -1);

            /* apply && nargs == max_b (isa_call.c:981-996): set TOS.cdr=CDR_NIL, branch to rest_slot */
            jit_patch_rel32(b, j_apply, b->pos);
            jit_and_ri32(b, JREG_RCX, 0xFF);
            jit_cmp_ri32(b, JREG_RCX, (int32_t)max_b);
            jit_emit_jcc_bail(pc, JCC_NE, k, slot);
            jit_mov_rr32(b, JREG_RAX, JREG_R13);
            jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
            jit_cmp_ri32(b, JREG_RAX, 128);
            jit_emit_jcc_bail(pc, JCC_AE, k, slot);
            jit_clear_cdr64(b, JREG_R12);
            jit_bts_ri64(b, JREG_R12, 38U); /* IVORY_CDR_NIL (1) */
            emit_write_through_tos(b);
            emit_branch_to_slot(pc, rest_slot, L, false, fallthrough_slot);
        }
        return false;
    }

    /* --- Standalone Predicates --- */
    case OP_ZEROP:
    case OP_MINUSP:
    case OP_PLUSP:
    case OP_ENDP:
    case OP_TYPE_MEMBER_0: case OP_TYPE_MEMBER_1:
    case OP_TYPE_MEMBER_2: case OP_TYPE_MEMBER_3:
    case OP_TYPE_MEMBER_NO_POP_0: case OP_TYPE_MEMBER_NO_POP_1:
    case OP_TYPE_MEMBER_NO_POP_2: case OP_TYPE_MEMBER_NO_POP_3:
    case OP_EQ: case OP_EQ_NO_POP:
    case OP_EQL: case OP_EQL_NO_POP:
    case OP_LESSP: case OP_LESSP_NO_POP:
    case OP_GREATERP: case OP_GREATERP_NO_POP:
    case OP_EQUAL_NUMBER: case OP_EQUAL_NUMBER_NO_POP:
    case OP_LOGTEST: case OP_LOGTEST_NO_POP: {
        int32_t p_delta = 0;
        JitCC cc_true = emit_pred_cond(pc, s, hid, k, slot, tos_is_fixnum, &p_delta);
        jit_mov_ri64(b, JREG_RAX, (uint64_t)(ASM_WORD_NIL));
        jit_mov_ri64(b, JREG_R8,  (uint64_t)(ASM_WORD_T));
        jit_cmov_rr64(b, cc_true, JREG_RAX, JREG_R8);
        if (p_delta != 0) {
            jit_add_ri32(b, JREG_R13, p_delta);
        }
        jit_mov_rr64(b, JREG_R12, JREG_RAX);
        if (do_wt) {
            emit_write_through_tos(b);
        }
        return false;
    }

    case OP_TAG: {
        emit_load_val_op(b, JREG_R10, JREG_RAX, s->imm, true, &sp_pop);
        jit_shr_ri64(b, JREG_R10, 32U);
        jit_and_ri32(b, JREG_R10, 0xFF);
        jit_tag_fixnum64(b, JREG_R10);
        emit_commit_unary(b, JREG_R10, sp_pop, do_wt);
        return true;
    }

    /* --- Arithmetic & Bitfields --- */
    case OP_ADD:
    case OP_SUB:
    case OP_32_BIT_PLUS:
    case OP_32_BIT_DIFFERENCE: {
        if (((s->imm >> 8) & 3U) == 3U) {
            uint32_t imm8 = s->imm & 0xFFU; /* UNSIGNED imm (isa_arith.c:705/792) */
            if (!tos_is_fixnum) {
                emit_check_dtp(pc, JREG_R12, ASM_DTP_FIXNUM, k, slot);
            }
            if (hid == OP_ADD || hid == OP_SUB) {
                jit_mov_rr32(b, JREG_RAX, JREG_R12);
                if (imm8 != 0U) {
                    if (hid == OP_ADD) { jit_add_ri32(b, JREG_RAX, (int32_t)imm8); }
                    else               { jit_sub_ri32(b, JREG_RAX, (int32_t)imm8); }
                    jit_emit_jcc_bail(pc, JCC_O, k, slot);
                }
                jit_tag_fixnum64(b, JREG_RAX);
                jit_mov_rr64(b, JREG_R12, JREG_RAX);
            } else {
                if (imm8 != 0U) {
                    if (hid == OP_32_BIT_PLUS) { jit_add_ri32(b, JREG_R12, (int32_t)imm8); }
                    else                       { jit_sub_ri32(b, JREG_R12, (int32_t)imm8); }
                } else {
                    jit_mov_rr32(b, JREG_R12, JREG_R12);
                }
                jit_tag_fixnum64(b, JREG_R12);
            }
            if (do_wt) {
                emit_write_through_tos(b);
            }
            return true;
        }
        emit_load_bin_args(b, s->imm, false, &sp_pop); /* UNSIGNED imm (isa_arith.c:705/792) */
        emit_check_bin_fixnum(pc, s->imm, sp_pop, tos_is_fixnum, k, slot);
        jit_mov_rr32(b, JREG_RAX, JREG_R9);
        if (hid == OP_ADD || hid == OP_32_BIT_PLUS) {
            jit_add_rr32(b, JREG_RAX, JREG_R10);
        } else {
            jit_sub_rr32(b, JREG_RAX, JREG_R10);
        }
        if (hid == OP_ADD || hid == OP_SUB) {
            jit_emit_jcc_bail(pc, JCC_O, k, slot);
        }
        jit_tag_fixnum64(b, JREG_RAX);
        emit_commit_bin_pop(b, JREG_RAX, sp_pop, do_wt);
        return true;
    }

    case OP_UNARY_MINUS: {
        emit_load_val_op(b, JREG_R10, JREG_RAX, s->imm, false, &sp_pop); /* UNSIGNED imm */
        if (((s->imm >> 8) & 3U) != 3U && !(sp_pop && tos_is_fixnum)) {
            emit_check_dtp(pc, JREG_R10, ASM_DTP_FIXNUM, k, slot);
        }
        jit_mov_rr32(b, JREG_RAX, JREG_R10);
        jit_neg_r32(b, JREG_RAX);
        jit_emit_jcc_bail(pc, JCC_O, k, slot);
        jit_tag_fixnum64(b, JREG_RAX);
        emit_commit_unary(b, JREG_RAX, sp_pop, do_wt);
        return true;
    }

    case OP_LOGAND:
    case OP_LOGXOR:
    case OP_LOGIOR: {
        if (((s->imm >> 8) & 3U) == 3U) {
            int32_t imm8 = (int32_t)(int8_t)(s->imm & 0xFFU);
            if (!tos_is_fixnum) {
                emit_check_dtp(pc, JREG_R12, ASM_DTP_FIXNUM, k, slot);
            }
            if (hid == OP_LOGAND)      { jit_and_ri32(b, JREG_R12, imm8); }
            else if (hid == OP_LOGXOR) { jit_xor_ri32(b, JREG_R12, imm8); }
            else                       { jit_or_ri32(b, JREG_R12, imm8); }
            jit_tag_fixnum64(b, JREG_R12);
            if (do_wt) {
                emit_write_through_tos(b);
            }
            return true;
        }
        emit_load_bin_args(b, s->imm, true, &sp_pop);
        emit_check_bin_fixnum(pc, s->imm, sp_pop, tos_is_fixnum, k, slot);
        jit_mov_rr32(b, JREG_RAX, JREG_R9);
        if (hid == OP_LOGAND)      { jit_and_rr32(b, JREG_RAX, JREG_R10); }
        else if (hid == OP_LOGXOR) { jit_xor_rr32(b, JREG_RAX, JREG_R10); }
        else                       { jit_or_rr32(b, JREG_RAX, JREG_R10); }
        jit_tag_fixnum64(b, JREG_RAX);
        emit_commit_bin_pop(b, JREG_RAX, sp_pop, do_wt);
        return true;
    }

    case OP_LSH: {
        if (((s->imm >> 8) & 3U) == 3U) {
            int32_t sh = (int32_t)(int8_t)(s->imm & 0xFFU);
            if (!tos_is_fixnum) {
                emit_check_dtp(pc, JREG_R12, ASM_DTP_FIXNUM, k, slot);
            }
            if (sh >= 32 || sh <= -32) {
                jit_mov_ri64(b, JREG_R12, (uint64_t)(ASM_TAG_FIXNUM_HI));
            } else {
                if (sh > 0)      { jit_shl_ri32(b, JREG_R12, (uint8_t)sh); }
                else if (sh < 0) { jit_shr_ri32(b, JREG_R12, (uint8_t)(-sh)); }
                else             { jit_mov_rr32(b, JREG_R12, JREG_R12); }
                jit_tag_fixnum64(b, JREG_R12);
            }
            if (do_wt) {
                emit_write_through_tos(b);
            }
            return true;
        }
        emit_load_bin_args(b, s->imm, true, &sp_pop);
        emit_check_bin_fixnum(pc, s->imm, sp_pop, tos_is_fixnum, k, slot);
        jit_test_rr32(b, JREG_R10, JREG_R10);
        uint32_t j_right = jit_jcc_rel8_ph(b, JCC_S);
        jit_cmp_ri32(b, JREG_R10, 32);
        uint32_t j_z1 = jit_jcc_rel8_ph(b, JCC_AE);
        jit_shlx32(b, JREG_RAX, JREG_R9, JREG_R10);
        uint32_t j_d1 = jit_jmp_rel8_ph(b);
        jit_patch_rel8(b, j_right, b->pos);
        jit_neg_r32(b, JREG_R10);
        jit_cmp_ri32(b, JREG_R10, 32);
        uint32_t j_z2 = jit_jcc_rel8_ph(b, JCC_AE);
        jit_shrx32(b, JREG_RAX, JREG_R9, JREG_R10);
        uint32_t j_d2 = jit_jmp_rel8_ph(b);
        jit_patch_rel8(b, j_z1, b->pos);
        jit_patch_rel8(b, j_z2, b->pos);
        jit_mov_ri32(b, JREG_RAX, 0U);
        jit_patch_rel8(b, j_d1, b->pos);
        jit_patch_rel8(b, j_d2, b->pos);
        jit_tag_fixnum64(b, JREG_RAX);
        emit_commit_bin_pop(b, JREG_RAX, sp_pop, do_wt);
        return true;
    }

    case OP_ASH: {
        if (((s->imm >> 8) & 3U) == 3U) {
            int32_t sh = (int32_t)(int8_t)(s->imm & 0xFFU);
            if (!tos_is_fixnum) {
                emit_check_dtp(pc, JREG_R12, ASM_DTP_FIXNUM, k, slot);
            }
            if (sh <= 0) {
                if (sh == 0) {
                    jit_mov_rr32(b, JREG_R12, JREG_R12);
                } else {
                    jit_sar_ri32(b, JREG_R12, (sh <= -32) ? 31U : (uint8_t)(-sh));
                }
                jit_tag_fixnum64(b, JREG_R12);
            } else if (sh < 32) {
                jit_movsx_r64_r32(b, JREG_RAX, JREG_R12);
                jit_shl_ri64(b, JREG_RAX, (uint8_t)sh);
                jit_movsx_r64_r32(b, JREG_RCX, JREG_RAX);
                jit_cmp_rr64(b, JREG_RAX, JREG_RCX);
                jit_emit_jcc_bail(pc, JCC_NE, k, slot);
                jit_mov_rr32(b, JREG_R12, JREG_RAX);
                jit_tag_fixnum64(b, JREG_R12);
            } else {
                jit_test_rr32(b, JREG_R12, JREG_R12);
                jit_emit_jcc_bail(pc, JCC_NE, k, slot);
                jit_mov_ri64(b, JREG_R12, (uint64_t)(ASM_TAG_FIXNUM_HI));
            }
            if (do_wt) {
                emit_write_through_tos(b);
            }
            return true;
        }
        emit_load_bin_args(b, s->imm, true, &sp_pop);
        emit_check_bin_fixnum(pc, s->imm, sp_pop, tos_is_fixnum, k, slot);
        jit_mov_rr32(b, JREG_RAX, JREG_R9);
        jit_test_rr32(b, JREG_R9, JREG_R9);
        uint32_t j_d1 = jit_jcc_rel8_ph(b, JCC_E);
        jit_test_rr32(b, JREG_R10, JREG_R10);
        uint32_t j_d2 = jit_jcc_rel8_ph(b, JCC_E);
        uint32_t j_right = jit_jcc_rel8_ph(b, JCC_S);
        jit_cmp_ri32(b, JREG_R10, 32);
        jit_emit_jcc_bail(pc, JCC_AE, k, slot);
        jit_movsx_r64_r32(b, JREG_RAX, JREG_R9);
        jit_mov_rr32(b, JREG_RCX, JREG_R10);
        jit_shlx64(b, JREG_RAX, JREG_RAX, JREG_RCX);
        jit_movsx_r64_r32(b, JREG_RCX, JREG_RAX);
        jit_cmp_rr64(b, JREG_RAX, JREG_RCX);
        jit_emit_jcc_bail(pc, JCC_NE, k, slot);
        jit_mov_rr32(b, JREG_RAX, JREG_RAX);
        uint32_t j_d3 = jit_jmp_rel8_ph(b);
        jit_patch_rel8(b, j_right, b->pos);
        jit_neg_r32(b, JREG_R10);
        jit_cmp_ri32(b, JREG_R10, 32);
        uint32_t j_rsat = jit_jcc_rel8_ph(b, JCC_AE);
        jit_sarx32(b, JREG_RAX, JREG_R9, JREG_R10);
        uint32_t j_d4 = jit_jmp_rel8_ph(b);
        jit_patch_rel8(b, j_rsat, b->pos);
        jit_sar_ri32(b, JREG_RAX, 31U);
        jit_patch_rel8(b, j_d1, b->pos);
        jit_patch_rel8(b, j_d2, b->pos);
        jit_patch_rel8(b, j_d3, b->pos);
        jit_patch_rel8(b, j_d4, b->pos);
        jit_tag_fixnum64(b, JREG_RAX);
        emit_commit_bin_pop(b, JREG_RAX, sp_pop, do_wt);
        return true;
    }

    case OP_INCREMENT:
    case OP_DECREMENT:
    case OP_POINTER_INCREMENT: {
        emit_compute_ea(b, JREG_RDI, s->imm);
        jit_mov_rr32(b, JREG_RCX, JREG_RDI);
        jit_and_ri32(b, JREG_RCX, 127);
        jit_mov_rm64_sib(b, JREG_R9, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE);
        if (hid != OP_POINTER_INCREMENT) {
            emit_check_dtp(pc, JREG_R9, ASM_DTP_FIXNUM, k, slot);
        }
        jit_mov_rr32(b, JREG_RAX, JREG_R9);
        if (hid == OP_DECREMENT) {
            jit_sub_ri32(b, JREG_RAX, 1);
        } else {
            jit_add_ri32(b, JREG_RAX, 1);
        }
        if (hid != OP_POINTER_INCREMENT) {
            jit_emit_jcc_bail(pc, JCC_O, k, slot);
        }
        jit_shr_ri64(b, JREG_R9, 32U);
        jit_shl_ri64(b, JREG_R9, 32U);
        jit_or_rr64(b, JREG_R9, JREG_RAX);
        jit_mov_mr64_sib(b, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE, JREG_R9);
        jit_cmp_rr32(b, JREG_RDI, JREG_R13);
        jit_cmov_rr64(b, JCC_E, JREG_R12, JREG_R9);
        return tos_is_fixnum; /* DTP of TOS unchanged */
    }

    case OP_POINTER_PLUS: {
        if (((s->imm >> 8) & 3U) == 3U) {
            int32_t imm8 = (int32_t)(int8_t)(s->imm & 0xFFU);
            if (imm8 == 0) {
                jit_clear_cdr64(b, JREG_R12);
            } else {
                jit_lea_disp32(b, JREG_RAX, JREG_R12, imm8);
                jit_mov_ri64(b, JREG_RCX, UINT64_C(0x0000003F00000000));
                jit_and_rr64(b, JREG_R12, JREG_RCX);
                jit_or_rr64(b, JREG_R12, JREG_RAX);
            }
            if (do_wt) {
                emit_write_through_tos(b);
            }
            return tos_is_fixnum;
        }
        emit_load_bin_args(b, s->imm, true, &sp_pop);
        jit_lea_sib32(b, JREG_RAX, JREG_R9, JREG_R10, 0U, 0);
        jit_mov_ri64(b, JREG_RCX, UINT64_C(0x0000003F00000000));
        jit_and_rr64(b, JREG_R9, JREG_RCX);
        jit_or_rr64(b, JREG_RAX, JREG_R9);
        emit_commit_bin_pop(b, JREG_RAX, sp_pop, do_wt);
        return (!sp_pop && tos_is_fixnum);
    }

    case OP_POINTER_DIFFERENCE: {
        if (((s->imm >> 8) & 3U) == 3U) {
            int32_t imm8 = (int32_t)(int8_t)(s->imm & 0xFFU);
            if (imm8 != 0) {
                jit_sub_ri32(b, JREG_R12, imm8);
            } else {
                jit_mov_rr32(b, JREG_R12, JREG_R12);
            }
            jit_tag_fixnum64(b, JREG_R12);
            if (do_wt) {
                emit_write_through_tos(b);
            }
            return true;
        }
        emit_load_bin_args(b, s->imm, true, &sp_pop);
        jit_mov_rr32(b, JREG_RAX, JREG_R9);
        jit_sub_rr32(b, JREG_RAX, JREG_R10);
        jit_tag_fixnum64(b, JREG_RAX);
        emit_commit_bin_pop(b, JREG_RAX, sp_pop, do_wt);
        return true;
    }

    case OP_SET_TAG: {
        if (((s->imm >> 8) & 3U) == 3U) {
            uint64_t tag_byte = (uint64_t)(s->imm & 0xFFU);
            jit_mov_rr32(b, JREG_R12, JREG_R12); /* zero-extend low 32-bit ptr */
            if (tag_byte != 0U) {
                jit_mov_ri64(b, JREG_RAX, tag_byte << 32);
                jit_or_rr64(b, JREG_R12, JREG_RAX);
            }
            if (do_wt) {
                emit_write_through_tos(b);
            }
            return ((tag_byte & 0x3FU) == ASM_DTP_FIXNUM);
        }
        emit_load_bin_args(b, s->imm, false, &sp_pop);
        if (!(sp_pop && tos_is_fixnum)) {
            emit_check_dtp(pc, JREG_R10, ASM_DTP_FIXNUM, k, slot);
        }
        jit_movzx_r32_r8(b, JREG_RAX, JREG_R10);
        jit_shl_ri64(b, JREG_RAX, 32U);
        jit_mov_rr32(b, JREG_R9, JREG_R9);
        jit_or_rr64(b, JREG_RAX, JREG_R9);
        emit_commit_bin_pop(b, JREG_RAX, sp_pop, do_wt);
        return false;
    }

    case OP_LDB:
    case OP_CHAR_LDB: {
        uint32_t imm10 = s->imm & 0x3FFU;
        uint32_t rot   = imm10 & 31U;
        uint32_t size  = ((imm10 >> 5) & 31U) + 1U;
        if (!(hid == OP_LDB && tos_is_fixnum)) {
            emit_check_dtp(pc, JREG_R12,
                           (hid == OP_LDB) ? ASM_DTP_FIXNUM : ASM_DTP_CHARACTER, k, slot);
        }
        if (rot != 0U) {
            jit_rorx32(b, JREG_R12, JREG_R12, (uint8_t)((32U - rot) & 31U));
        } else {
            jit_mov_rr32(b, JREG_R12, JREG_R12);
        }
        if (size < 32U) {
            jit_and_ri32(b, JREG_R12, (int32_t)((UINT32_C(1) << size) - 1U));
        }
        jit_tag_fixnum64(b, JREG_R12);
        if (do_wt) {
            emit_write_through_tos(b);
        }
        return true;
    }

    case OP_P_LDB: {
        uint32_t imm10 = s->imm & 0x3FFU;
        uint32_t rot   = imm10 & 31U;
        uint32_t size  = ((imm10 >> 5) & 31U) + 1U;
        jit_mov_ri32(b, JREG_RSI, UINT32_C(11) << 6); /* IVORY_MEM_RAW_READ */
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_memory_read, pc->isl_stub_memory_read);
        if (rot != 0U) {
            jit_rorx32(b, JREG_R12, JREG_R12, (uint8_t)((32U - rot) & 31U));
        } else {
            jit_mov_rr32(b, JREG_R12, JREG_R12);
        }
        if (size < 32U) {
            jit_and_ri32(b, JREG_R12, (int32_t)((UINT32_C(1) << size) - 1U));
        }
        jit_tag_fixnum64(b, JREG_R12);
        if (do_wt) {
            emit_write_through_tos(b);
        }
        return true;
    }

    case OP_DPB: {
        uint32_t imm10 = s->imm & 0x3FFU;
        uint32_t pos   = imm10 & 31U;
        uint32_t size  = ((imm10 >> 5) & 31U) + 1U;
        uint32_t mask32 = (size == 32U) ? UINT32_MAX : ((UINT32_C(1) << size) - 1U);
        uint32_t shifted_mask = mask32 << pos;

        if (!tos_is_fixnum) {
            emit_check_dtp(pc, JREG_R12, ASM_DTP_FIXNUM, k, slot);
        }
        jit_lea_disp32(b, JREG_RCX, JREG_R13, -1);
        jit_and_ri32(b, JREG_RCX, 127);
        jit_mov_rm64_sib(b, JREG_R9, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE);
        emit_check_dtp(pc, JREG_R9, ASM_DTP_FIXNUM, k, slot);

        jit_mov_rr32(b, JREG_RAX, JREG_R9);
        if (size < 32U) {
            jit_and_ri32(b, JREG_RAX, (int32_t)mask32);
        }
        if (pos > 0U) {
            jit_shl_ri32(b, JREG_RAX, (uint8_t)pos);
        }
        jit_mov_rr32(b, JREG_RCX, JREG_R12);
        jit_and_ri32(b, JREG_RCX, (int32_t)~shifted_mask);
        jit_or_rr32(b, JREG_RAX, JREG_RCX);
        jit_tag_fixnum64(b, JREG_RAX);
        jit_sub_ri32(b, JREG_R13, 1);
        jit_mov_rr64(b, JREG_R12, JREG_RAX);
        if (do_wt) {
            emit_write_through_tos(b);
        }
        return true;
    }

    case OP_P_DPB: {
        jit_mov_ri32(b, JREG_RSI, s->imm & 0x3FFU);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_p_dpb, pc->isl_stub_p_dpb);
        return false;
    }

    /* --- Compact Shared-Stub Memory, List, Array & Block Operations --- */
    case OP_CAR: {
        emit_load_val_op(b, JREG_R10, JREG_RAX, s->imm, true, &sp_pop);
        jit_mov_ri32(b, JREG_R11, sp_pop ? 1U : 0U);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_car, pc->isl_stub_car);
        return false;
    }

    case OP_CDR: {
        emit_load_val_op(b, JREG_R10, JREG_RAX, s->imm, true, &sp_pop);
        jit_mov_ri32(b, JREG_R11, sp_pop ? 1U : 0U);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_cdr, pc->isl_stub_cdr);
        return false;
    }

    case OP_RPLACA: {
        emit_load_bin_args(b, s->imm, true, &sp_pop);
        jit_mov_ri32(b, JREG_R11, sp_pop ? 1U : 0U);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_rplaca, pc->isl_stub_rplaca);
        return false;
    }

    case OP_RPLACD: {
        emit_load_bin_args(b, s->imm, true, &sp_pop);
        jit_mov_ri32(b, JREG_R11, sp_pop ? 1U : 0U);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_rplacd, pc->isl_stub_rplacd);
        return false;
    }

    case OP_RGETF: {
        emit_load_bin_args(b, s->imm, true, &sp_pop);
        jit_mov_ri32(b, JREG_R11, sp_pop ? 1U : 0U);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_rgetf, pc->isl_stub_rgetf);
        return false;
    }

    case OP_SET_TO_CAR: {
        emit_compute_ea(b, JREG_RCX, s->imm);
        jit_mov_rr32(b, JREG_RAX, JREG_RCX);
        jit_and_ri32(b, JREG_RAX, 127);
        jit_mov_rm64_sib(b, JREG_R11, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE);
        jit_mov_rr64(b, JREG_RAX, JREG_R11);
        jit_shr_ri64(b, JREG_RAX, 32U);
        jit_and_al_i8(b, 0x3FU);
        jit_cmp_al_i8(b, ASM_DTP_NIL);
        uint32_t j_nil = jit_jcc_rel8_ph(b, JCC_E);
        jit_cmp_al_i8(b, ASM_DTP_LIST);
        uint32_t j_rd = jit_jcc_rel8_ph(b, JCC_E);
        jit_cmp_al_i8(b, ASM_DTP_LOCATIVE);
        jit_emit_jcc_bail(pc, JCC_NE, k, slot);
        jit_patch_rel8(b, j_rd, b->pos);
        jit_mov_rr32(b, JREG_RAX, JREG_R11);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_read_data, pc->isl_stub_read_data);
        jit_mov_rr64(b, JREG_RAX, JREG_R10);
        jit_clear_cdr64(b, JREG_RAX);
        uint32_t j_done = jit_jmp_rel8_ph(b);
        jit_patch_rel8(b, j_nil, b->pos);
        jit_mov_ri64(b, JREG_RAX, (uint64_t)(ASM_WORD_NIL));
        jit_patch_rel8(b, j_done, b->pos);
        jit_mov_ri64(b, JREG_RDX, (uint64_t)(ASM_CDR_JUMP_HI));
        jit_and_rr64(b, JREG_R11, JREG_RDX);
        jit_or_rr64(b, JREG_RAX, JREG_R11);
        jit_mov_rr32(b, JREG_RDX, JREG_RCX);
        jit_and_ri32(b, JREG_RDX, 127);
        jit_mov_mr64_sib(b, JREG_RBX, JREG_RDX, 3U, CPU_OFF_STACK_CACHE, JREG_RAX);
        jit_cmp_rr32(b, JREG_RCX, JREG_R13);
        jit_cmov_rr64(b, JCC_E, JREG_R12, JREG_RAX);
        return false;
    }

    case OP_SET_TO_CDR:
    case OP_SET_TO_CDR_PUSH_CAR: {
        bool push_car = (hid == OP_SET_TO_CDR_PUSH_CAR);
        emit_compute_ea(b, JREG_RCX, s->imm);
        jit_mov_rr32(b, JREG_RAX, JREG_RCX);
        jit_and_ri32(b, JREG_RAX, 127);
        jit_mov_rm64_sib(b, JREG_RDX, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE);
        jit_mov_rr64(b, JREG_RAX, JREG_RDX);
        jit_shr_ri64(b, JREG_RAX, 32U);
        jit_and_ri32(b, JREG_RAX, 0x3F);
        jit_cmp_ri32(b, JREG_RAX, ASM_DTP_NIL);
        uint32_t j_nil1 = jit_jcc_rel32_ph(b, JCC_E);
        uint32_t j_loc = 0U;
        if (!push_car) {
            jit_cmp_ri32(b, JREG_RAX, ASM_DTP_LOCATIVE);
            j_loc = jit_jcc_rel32_ph(b, JCC_E);
        }
        jit_cmp_ri32(b, JREG_RAX, ASM_DTP_LIST);
        jit_emit_jcc_bail(pc, JCC_NE, k, slot);
        jit_mov_rr32(b, JREG_RAX, JREG_RDX);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_read_data, pc->isl_stub_read_data);
        if (push_car) {
            jit_mov_rr64(b, JREG_R11, JREG_R10);
            jit_clear_cdr64(b, JREG_R11);
        }
        jit_shr_ri64(b, JREG_R10, 38U);
        jit_and_ri32(b, JREG_R10, 3);
        jit_test_rr32(b, JREG_R10, JREG_R10);
        uint32_t j_cnext = jit_jcc_rel32_ph(b, JCC_E);
        jit_cmp_ri32(b, JREG_R10, 1);
        uint32_t j_nil2 = jit_jcc_rel32_ph(b, JCC_E);
        jit_cmp_ri32(b, JREG_R10, 2);
        jit_emit_jcc_bail(pc, JCC_NE, k, slot);
        jit_lea_disp32(b, JREG_RAX, JREG_RDX, 1);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_read_data, pc->isl_stub_read_data);
        jit_mov_rr64(b, JREG_RAX, JREG_R10);
        jit_clear_cdr64(b, JREG_RAX);
        uint32_t j_d1 = jit_jmp_rel32_ph(b);
        jit_patch_rel32(b, j_cnext, b->pos);
        jit_lea_disp32(b, JREG_RAX, JREG_RDX, 1);
        jit_mov_ri64(b, JREG_R9, (uint64_t)(ASM_TAG_LIST_HI));
        jit_or_rr64(b, JREG_RAX, JREG_R9);
        uint32_t j_d2 = jit_jmp_rel32_ph(b);
        uint32_t j_d3 = 0U;
        if (!push_car) {
            jit_patch_rel32(b, j_loc, b->pos);
            jit_mov_rr32(b, JREG_RAX, JREG_RDX);
            jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
            jit_emit_call_stub(pc, pc->stubs->stub_read_data, pc->isl_stub_read_data);
            jit_mov_rr64(b, JREG_RAX, JREG_R10);
            jit_clear_cdr64(b, JREG_RAX);
            j_d3 = jit_jmp_rel32_ph(b);
        }
        jit_patch_rel32(b, j_nil1, b->pos);
        if (push_car) {
            jit_mov_ri64(b, JREG_R11, (uint64_t)(ASM_WORD_NIL));
        }
        jit_patch_rel32(b, j_nil2, b->pos);
        jit_mov_ri64(b, JREG_RAX, (uint64_t)(ASM_WORD_NIL));
        jit_patch_rel32(b, j_d1, b->pos);
        jit_patch_rel32(b, j_d2, b->pos);
        if (!push_car) {
            jit_patch_rel32(b, j_d3, b->pos);
        }
        jit_mov_ri64(b, JREG_R9, (uint64_t)(ASM_CDR_JUMP_HI));
        jit_and_rr64(b, JREG_RDX, JREG_R9);
        jit_or_rr64(b, JREG_RAX, JREG_RDX);
        jit_mov_rr32(b, JREG_RDX, JREG_RCX);
        jit_and_ri32(b, JREG_RDX, 127);
        jit_mov_mr64_sib(b, JREG_RBX, JREG_RDX, 3U, CPU_OFF_STACK_CACHE, JREG_RAX);
        if (push_car) {
            emit_commit_push(b, JREG_R11, do_wt);
        } else {
            jit_cmp_rr32(b, JREG_RCX, JREG_R13);
            jit_cmov_rr64(b, JCC_E, JREG_R12, JREG_RAX);
        }
        return false;
    }

    case OP_MEMORY_READ: {
        jit_mov_ri32(b, JREG_RSI, s->imm & 0x3FFU);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_memory_read, pc->isl_stub_memory_read);
        return (((s->imm >> 5) & 1U) != 0U); /* fixnum_only => TOS is DTP_FIXNUM */
    }

    case OP_MEMORY_READ_ADDRESS: {
        jit_mov_ri32(b, JREG_RSI, s->imm & 0x3FFU);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_memory_read_address, pc->isl_stub_memory_read_address);
        return false;
    }

    case OP_MEMORY_WRITE:
    case OP_P_STORE_CONTENTS: {
        emit_load_bin_args(b, s->imm, true, &sp_pop);
        jit_mov_ri32(b, JREG_R11, sp_pop ? 1U : 0U);
        jit_mov_ri32(b, JREG_RDI, (hid == OP_P_STORE_CONTENTS) ? 1U : 0U);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_memory_write, pc->isl_stub_memory_write);
        return false;
    }

    case OP_STORE_CONDITIONAL: {
        emit_load_val_op(b, JREG_R10, JREG_RAX, s->imm, true, &sp_pop);
        jit_mov_ri32(b, JREG_R11, sp_pop ? 1U : 0U);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_store_conditional, pc->isl_stub_store_conditional);
        return false;
    }

    case OP_AREF_1: {
        emit_load_bin_args(b, s->imm, false, &sp_pop);
        jit_mov_ri32(b, JREG_R11, sp_pop ? 1U : 0U);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_aref_1, pc->isl_stub_aref_1);
        return false;
    }

    case OP_ASET_1: {
        emit_load_val_op(b, JREG_R10, JREG_RAX, s->imm, false, &sp_pop);
        jit_mov_ri32(b, JREG_R11, sp_pop ? 1U : 0U);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_aset_1, pc->isl_stub_aset_1);
        return false;
    }

    case OP_FAST_AREF_1: {
        emit_compute_ea(b, JREG_RAX, s->imm);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_fast_aref_1, pc->isl_stub_fast_aref_1);
        return false;
    }

    case OP_READ_INTERNAL_REGISTER: {
        uint32_t reg_no = s->imm & 0x3FFU;
        bool ret_fix = false;
        if (reg_no == ASM_REG_TOS) {
            jit_mov_rr64(b, JREG_R10, JREG_R12);
            jit_clear_cdr64(b, JREG_R10);
            ret_fix = tos_is_fixnum;
        } else if (reg_no >= 01001U && reg_no <= 01077U) {
            int32_t off = CPU_OFF_SCRATCHPAD + (int32_t)(reg_no - 01000U) * 8;
            jit_mov_rm64(b, JREG_R10, JREG_RBX, off);
            jit_clear_cdr64(b, JREG_R10);
        } else if ((reg_no & 0x7FU) == 6U && reg_no <= 0606U) {
            uint32_t bar_idx = (reg_no >> 7) & 3U;
            jit_mov_rm64(b, JREG_R10, JREG_RBX, CPU_OFF_BAR0 + (int32_t)bar_idx * 8);
            jit_mov_rr64(b, JREG_RAX, JREG_R10);
            jit_shr_ri64(b, JREG_RAX, 32U);
            jit_and_ri32(b, JREG_RAX, 0x3F);
            jit_mov_rr32(b, JREG_R10, JREG_R10);
            jit_mov_ri64(b, JREG_RCX, (uint64_t)(ASM_TAG_LOCATIVE_HI));
            jit_mov_ri64(b, JREG_RDI, (uint64_t)(ASM_TAG_PHYS_HI));
            jit_cmp_ri32(b, JREG_RAX, ASM_DTP_PHYS_ADDR);
            jit_cmov_rr64(b, JCC_E, JREG_RCX, JREG_RDI);
            jit_or_rr64(b, JREG_R10, JREG_RCX);
        } else {
            bool is_loc = false;
            bool is_fix = false;
            switch (reg_no) {
            case 0001U: jit_mov_rr32(b, JREG_R10, JREG_R14); is_loc = true; break;
            case 0002U: jit_mov_rm32(b, JREG_R10, JREG_RBX, CPU_OFF_LP); is_loc = true; break;
            case 0003U: jit_mov_rr32(b, JREG_R10, JREG_R13); is_loc = true; break;
            case 0005U: jit_mov_rm32(b, JREG_R10, JREG_RBX, CPU_OFF_SC_LOWER); is_loc = true; break;
            case 0034U: jit_mov_rm32(b, JREG_R10, JREG_RBX, CPU_OFF_SC_OVERFLOW); is_loc = true; break;
            case 0012U:
                jit_mov_rm64(b, JREG_R10, JREG_RBX, CPU_OFF_CONT);
                jit_clear_cdr64(b, JREG_R10);
                break;
            case 0013U: jit_mov_rm32(b, JREG_R10, JREG_RBX, CPU_OFF_ALU_CTRL); is_fix = true; break;
            case 0014U: jit_mov_rm32(b, JREG_R10, JREG_RBX, CPU_OFF_CR); is_fix = true; break;
            case 0015U:
                jit_mov_rm32(b, JREG_R10, JREG_RBX, CPU_OFF_CR);
                jit_and_ri32(b, JREG_R10, 0xFF);
                is_fix = true;
                break;
            case 0016U: jit_mov_rm32(b, JREG_R10, JREG_RBX, CPU_OFF_EPH_OLDSPACE); is_fix = true; break;
            case 0017U: jit_mov_rm32(b, JREG_R10, JREG_RBX, CPU_OFF_ZONE_OLDSPACE); is_fix = true; break;
            case 0044U:
                jit_mov_rm64(b, JREG_R10, JREG_RBX, CPU_OFF_MEMORY_DATA);
                jit_clear_cdr64(b, JREG_R10);
                break;
            case 0046U: jit_mov_rm32(b, JREG_R10, JREG_RBX, CPU_OFF_EXTENSION_REG); is_fix = true; break;
            case 0050U:
                jit_mov_rm32(b, JREG_R10, JREG_RBX, CPU_OFF_MEMORY_DATA);
                jit_and_ri32(b, JREG_R10, 0x7FFF);
                is_fix = true;
                break;
            default:
                jit_emit_jmp_bail(pc, k, slot);
                return false;
            }
            if (is_loc) {
                jit_mov_ri64(b, JREG_RCX, (uint64_t)(ASM_TAG_LOCATIVE_HI));
                jit_or_rr64(b, JREG_R10, JREG_RCX);
            } else if (is_fix) {
                jit_tag_fixnum64(b, JREG_R10);
                ret_fix = true;
            }
        }
        emit_commit_push(b, JREG_R10, do_wt);
        return ret_fix;
    }

    case OP_WRITE_INTERNAL_REGISTER: {
        uint32_t reg_no = s->imm & 0x3FFU;
        if (reg_no >= 01001U && reg_no <= 01077U) {
            int32_t off = CPU_OFF_SCRATCHPAD + (int32_t)(reg_no - 01000U) * 8;
            jit_mov_mr64(b, JREG_RBX, off, JREG_R12);
        } else if ((reg_no & 0x7FU) == 6U && reg_no <= 0606U) {
            uint32_t bar_idx = (reg_no >> 7) & 3U;
            jit_mov_rr64(b, JREG_RAX, JREG_R12);
            jit_shr_ri64(b, JREG_RAX, 32U);
            jit_and_ri32(b, JREG_RAX, 0x3F);
            jit_mov_rr32(b, JREG_R10, JREG_R12);
            jit_mov_ri64(b, JREG_RCX, (uint64_t)(ASM_TAG_LOCATIVE_HI));
            jit_mov_ri64(b, JREG_RDI, (uint64_t)(ASM_TAG_PHYS_HI));
            jit_cmp_ri32(b, JREG_RAX, ASM_DTP_PHYS_ADDR);
            jit_cmov_rr64(b, JCC_E, JREG_RCX, JREG_RDI);
            jit_or_rr64(b, JREG_R10, JREG_RCX);
            jit_mov_mr64(b, JREG_RBX, CPU_OFF_BAR0 + (int32_t)bar_idx * 8, JREG_R10);
        } else if (reg_no == 0013U) {
            jit_mov_mr32(b, JREG_RBX, CPU_OFF_ALU_CTRL, JREG_R12);
        } else if (reg_no == 0012U) {
            jit_mov_mr64(b, JREG_RBX, CPU_OFF_CONT, JREG_R12);
        } else if (reg_no == 0046U) {
            jit_mov_mr32(b, JREG_RBX, CPU_OFF_EXTENSION_REG, JREG_R12);
        } else {
            jit_emit_jmp_bail(pc, k, slot);
            return false;
        }
        emit_adjust_sp_and_reload(b, -1);
        return false;
    }

    case OP_COPROCESSOR_READ: {
        jit_cmp_mi8(b, JREG_RBX, CPU_OFF_EXTERNAL_CLOCK, 0U);
        jit_emit_jcc_bail(pc, JCC_NE, k, slot);
        jit_mov_rm64(b, JREG_RAX, JREG_RBP, CTX_OFF_REM_BUDGET);
        jit_sub_rr64(b, JREG_RAX, JREG_R15);
        if (k > 0U) {
            jit_add_ri64(b, JREG_RAX, (int32_t)k);
        }
        jit_add_rm64(b, JREG_RAX, JREG_RBX, CPU_OFF_CYCLE_COUNT);
        jit_shr_ri64(b, JREG_RAX, 2U);
        jit_sub_rm64(b, JREG_RAX, JREG_RBP, CTX_OFF_FLUSHED_US);
        jit_add_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_US_CLOCK);
        jit_tag_fixnum64(b, JREG_RAX);
        emit_commit_push(b, JREG_RAX, do_wt);
        return true;
    }

    case OP_BLOCK_0_WRITE: case OP_BLOCK_1_WRITE:
    case OP_BLOCK_2_WRITE: case OP_BLOCK_3_WRITE: {
        emit_load_val_op(b, JREG_R10, JREG_RAX, s->imm, true, &sp_pop);
        jit_mov_ri32(b, JREG_RDI, (uint32_t)(hid & 3U));
        jit_mov_ri32(b, JREG_RSI, 0U);
        jit_mov_ri32(b, JREG_R11, sp_pop ? 1U : 0U);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_block_write, pc->isl_stub_block_write);
        return (!sp_pop && tos_is_fixnum);
    }

    case OP_BLOCK_0_READ: case OP_BLOCK_1_READ:
    case OP_BLOCK_2_READ: case OP_BLOCK_3_READ: {
        jit_mov_ri32(b, JREG_RDI, (uint32_t)(hid & 3U));
        jit_mov_ri32(b, JREG_RSI, s->imm & 0x3FFU);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_block_read, pc->isl_stub_block_read);
        return (((s->imm >> 5) & 1U) != 0U);
    }

    case OP_BLOCK_0_READ_SHIFT: case OP_BLOCK_1_READ_SHIFT:
    case OP_BLOCK_2_READ_SHIFT: case OP_BLOCK_3_READ_SHIFT: {
        jit_mov_ri32(b, JREG_RDI, (uint32_t)(hid & 3U));
        jit_mov_ri32(b, JREG_RSI, s->imm & 0x3FFU);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_block_read_shift, pc->isl_stub_block_read_shift);
        return (((s->imm >> 5) & 1U) != 0U);
    }

    case OP_BLOCK_0_READ_ALU: case OP_BLOCK_1_READ_ALU:
    case OP_BLOCK_2_READ_ALU: case OP_BLOCK_3_READ_ALU: {
        emit_compute_ea(b, JREG_RAX, s->imm);
        jit_mov_ri32(b, JREG_RDI, (uint32_t)(hid & 3U));
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_block_read_alu, pc->isl_stub_block_read_alu);
        return false;
    }

    case OP_BLOCK_0_READ_TEST: case OP_BLOCK_1_READ_TEST:
    case OP_BLOCK_2_READ_TEST: case OP_BLOCK_3_READ_TEST: {
        int32_t nt_slot = (int32_t)slot + (int32_t)s->stride;
        jit_mov_ri32(b, JREG_RDI, (uint32_t)(hid & 3U));
        jit_mov_ri32(b, JREG_RSI, s->imm & 0x3FFU);
        jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
        jit_emit_call_stub(pc, pc->stubs->stub_block_read_test, pc->isl_stub_block_read_test);
        /* Stub returns via RET only on not-taken (taken tail-chains directly inside stub!) */
        emit_branch_to_slot(pc, nt_slot, L, false, fallthrough_slot);
        return false;
    }

    default:
        jit_emit_jmp_bail(pc, k, slot);
        return false;
    }
}

/* ========================================================================== *
 * 9. PASS 3: BASIC-BLOCK EMITTER (PROLOGUE + BODY + FUSED TAIL)              *
 * ========================================================================== */

static void jit_emit_block(JitPageCtx *pc, const JitBlock *blk, int32_t fallthrough_slot) {
    IvoryJitBuf *b = &pc->jb;
    uint16_t s0 = blk->slots[0];

    pc->slot_offs[s0] = (int32_t)b->pos;

    if (blk->first_uncompiled || blk->impossible_bounds) {
        jit_mov_ri32(b, JREG_R8, (uint32_t)s0);
        jit_jmp_to(b, pc->isl_slow_bail);
        return;
    }

    if (blk->len > 1U) {
        jit_cmp_ri64(b, JREG_R15, (int32_t)blk->len);
        jit_emit_jb_low_budget(pc, s0);
    }

    /* Skip redundant entry SC checks on 1-op blocks whose shared stub checks ALL its own SC bounds */
    bool skip_sc_checks = false;
    if (blk->len == 1U) {
        uint16_t h0 = blk->hids[0];
        if (h0 == OP_MEMORY_READ || h0 == OP_MEMORY_READ_ADDRESS ||
            h0 == OP_P_LDB || h0 == OP_P_DPB || h0 == OP_TAKE_VALUES ||
            h0 == OP_PUSH_INSTANCE_VARIABLE || h0 == OP_STACK_BLT_ADDRESS ||
            (h0 >= OP_BLOCK_0_READ && h0 <= OP_BLOCK_3_READ) ||
            (h0 >= OP_BLOCK_0_READ_SHIFT && h0 <= OP_BLOCK_3_READ_SHIFT) ||
            (h0 >= OP_BLOCK_0_READ_ALU && h0 <= OP_BLOCK_3_READ_ALU) ||
            (h0 >= OP_BLOCK_0_READ_TEST && h0 <= OP_BLOCK_3_READ_TEST) ||
            h0 == HANDLER_FW_CALL_INDIRECT || h0 == HANDLER_FW_CALL_INDIRECT_PREFETCH) {
            skip_sc_checks = true;
        }
    }

    bool coalesce_sp_push = (!skip_sc_checks && blk->has_sp_ref && blk->has_push &&
                             blk->min_sp_ref <= blk->min_push_d &&
                             blk->max_sp_ref <= blk->max_push_d &&
                             (blk->max_push_d - blk->min_sp_ref) < 112);

    bool need_sp_chk   = (!skip_sc_checks && blk->has_sp_ref && !coalesce_sp_push &&
                          !(blk->has_push && blk->min_sp_ref >= blk->min_push_d &&
                            blk->max_sp_ref <= blk->max_push_d));
    bool need_push_chk = (!skip_sc_checks && blk->has_push);
    bool need_fp_chk   = (!skip_sc_checks && blk->has_fp_ref);
    bool need_lp_chk   = (!skip_sc_checks && blk->has_lp_ref);
    uint32_t sc_chk_cnt = (need_sp_chk ? 1U : 0U) + (need_push_chk ? 1U : 0U) +
                          (need_fp_chk ? 1U : 0U) + (need_lp_chk ? 1U : 0U);
    bool cached_sc_lower = (sc_chk_cnt >= 2U);
    if (cached_sc_lower) {
        jit_mov_rm32(b, JREG_RDX, JREG_RBX, CPU_OFF_SC_LOWER);
    }

    if (need_sp_chk) {
        int32_t span = blk->max_sp_ref - blk->min_sp_ref;
        if (blk->min_sp_ref == 0) {
            jit_mov_rr32(b, JREG_RAX, JREG_R13);
        } else {
            jit_lea_disp32(b, JREG_RAX, JREG_R13, blk->min_sp_ref);
        }
        if (cached_sc_lower) {
            jit_sub_rr32(b, JREG_RAX, JREG_RDX);
        } else {
            jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
        }
        jit_cmp_ri32(b, JREG_RAX, 128 - span);
        jit_emit_jcc_bail(pc, JCC_AE, 0U, s0);
    }
    if (need_push_chk) {
        int32_t pspan = blk->max_push_d - blk->min_push_d;
        int32_t rbase = coalesce_sp_push ? blk->min_sp_ref : blk->min_push_d;
        int32_t rspan = blk->max_push_d - rbase;
        if (rbase == 0) {
            jit_mov_rr32(b, JREG_RAX, JREG_R13);
        } else {
            jit_lea_disp32(b, JREG_RAX, JREG_R13, rbase);
        }
        if (cached_sc_lower) {
            jit_sub_rr32(b, JREG_RAX, JREG_RDX);
        } else {
            jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
        }
        jit_cmp_ri32(b, JREG_RAX, 112 - rspan);
        jit_emit_jcc_bail(pc, JCC_AE, 0U, s0);

        if (pspan == 0) {
            /* Compact 4-instruction single-watermark overflow check (85% of pushing blocks!) */
            if (blk->max_push_d == 0) {
                jit_mov_rr32(b, JREG_RAX, JREG_R13);
            } else {
                jit_lea_disp32(b, JREG_RAX, JREG_R13, blk->max_push_d);
            }
            jit_xor_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_OVERFLOW);
            jit_test_ri32(b, JREG_RAX, 0x7CU);
            jit_emit_jcc_bail(pc, JCC_E, 0U, s0);
        } else {
            jit_mov_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_OVERFLOW);
            jit_and_ri32(b, JREG_RAX, 0x7C);
            if (blk->max_push_d == 0) {
                jit_mov_rr32(b, JREG_RCX, JREG_R13);
            } else {
                jit_lea_disp32(b, JREG_RCX, JREG_R13, blk->max_push_d);
            }
            jit_sub_rr32(b, JREG_RCX, JREG_RAX);
            jit_and_ri32(b, JREG_RCX, 0x7F);
            jit_cmp_ri32(b, JREG_RCX, 4 + pspan);
            jit_emit_jcc_bail(pc, JCC_B, 0U, s0);
        }
    }
    if (need_fp_chk) {
        int32_t fspan = blk->max_fp_off - blk->min_fp_off;
        if (blk->min_fp_off == 0) {
            jit_mov_rr32(b, JREG_RAX, JREG_R14);
        } else {
            jit_lea_disp32(b, JREG_RAX, JREG_R14, blk->min_fp_off);
        }
        if (cached_sc_lower) {
            jit_sub_rr32(b, JREG_RAX, JREG_RDX);
        } else {
            jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
        }
        jit_cmp_ri32(b, JREG_RAX, 128 - fspan);
        jit_emit_jcc_bail(pc, JCC_AE, 0U, s0);
    }
    if (need_lp_chk) {
        int32_t lspan = blk->max_lp_off - blk->min_lp_off;
        jit_mov_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_LP);
        if (blk->min_lp_off != 0) {
            jit_add_ri32(b, JREG_RAX, blk->min_lp_off);
        }
        if (cached_sc_lower) {
            jit_sub_rr32(b, JREG_RAX, JREG_RDX);
        } else {
            jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
        }
        jit_cmp_ri32(b, JREG_RAX, 128 - lspan);
        jit_emit_jcc_bail(pc, JCC_AE, 0U, s0);
    }

    uint32_t body_end = blk->fused_tail ? (blk->len - 2U) : blk->len;
    bool tos_is_fixnum = false;
    for (uint32_t k = 0U; k < body_end; k++) {
        uint16_t slot = blk->slots[k];
        uint16_t hid  = blk->hids[k];
        const IvoryDecodedSlot *s1 = &pc->slots[slot];

        /* Peephole fusion: consecutive same-BAR OP_BLOCK_N_WRITE pair -> stub_block_write_pair
         * (shares 1 Map-Cache/Z31/Bank/io_sram lookup, 1 dcache check, 1 dirty mark!) */
        if (hid >= OP_BLOCK_0_WRITE && hid <= OP_BLOCK_3_WRITE &&
            k + 1U < body_end && blk->hids[k + 1U] == hid) {
            const IvoryDecodedSlot *s2 = &pc->slots[blk->slots[k + 1U]];
            uint32_t m1 = (s1->imm >> 8) & 3U, o1 = s1->imm & 0xFFU;
            uint32_t m2 = (s2->imm >> 8) & 3U, o2 = s2->imm & 0xFFU;
            bool pop1 = (m1 == 2U && o1 == 0U);
            bool pop2 = (m2 == 2U && o2 == 0U);
            bool dummy_pop = false;

            /* Load val1 into %r9 (SIGNED imm) */
            emit_load_val_op(b, JREG_R9, JREG_RAX, s1->imm, true, &dummy_pop);

            /* Load val2 into %r10 (SIGNED imm, seeing sp_after_1 = cur_sp - pop1) */
            if (m2 == 3U) {
                uint32_t payload = (uint32_t)(int32_t)(int8_t)o2;
                jit_mov_ri64(b, JREG_R10, (uint64_t)(ASM_TAG_FIXNUM_HI) | (uint64_t)payload);
            } else if (m2 <= 1U) {
                emit_load_ea_word(b, JREG_R10, JREG_RAX, s2->imm);
            } else if (pop2) {
                if (!pop1) {
                    jit_mov_rr64(b, JREG_R10, JREG_R12);
                } else {
                    jit_lea_disp32(b, JREG_RAX, JREG_R13, -1);
                    jit_and_ri32(b, JREG_RAX, 127);
                    jit_mov_rm64_sib(b, JREG_R10, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE);
                }
            } else {
                int32_t sp_off = (int32_t)o2 - 255 - (pop1 ? 1 : 0);
                if (sp_off == 0) {
                    jit_mov_rr64(b, JREG_R10, JREG_R12);
                } else {
                    jit_lea_disp32(b, JREG_RAX, JREG_R13, sp_off);
                    jit_and_ri32(b, JREG_RAX, 127);
                    jit_mov_rm64_sib(b, JREG_R10, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE);
                }
            }

            uint32_t total_pops = (pop1 ? 1U : 0U) + (pop2 ? 1U : 0U);
            jit_mov_ri32(b, JREG_RDI, (uint32_t)(hid & 3U));
            jit_mov_ri32(b, JREG_RSI, 2U); /* bar_inc = 2 */
            jit_mov_ri32(b, JREG_R11, total_pops);
            jit_mov_ri32(b, JREG_R8, (k << 16) | slot);
            jit_emit_call_stub(pc, pc->stubs->stub_block_write_pair, pc->isl_stub_block_write_pair);
            if (total_pops != 0U) {
                tos_is_fixnum = false;
            }
            k++;
            continue;
        }

        /* Peephole fusion: OP_PUSH (non-SP-pop) + OP_PUSH (FP/LP/IMM) -> single SP += 2 */
        if (hid == OP_PUSH && k + 1U < body_end && blk->hids[k + 1U] == OP_PUSH) {
            const IvoryDecodedSlot *s2 = &pc->slots[blk->slots[k + 1U]];
            uint32_t m1 = (s1->imm >> 8) & 3U, o1 = s1->imm & 0xFFU;
            uint32_t m2 = (s2->imm >> 8) & 3U;
            if (!(m1 == 2U && o1 == 0U) && (m2 <= 1U || m2 == 3U)) {
                bool dummy_pop = false;
                emit_load_val_op(b, JREG_R10, JREG_RAX, s1->imm, false, &dummy_pop);
                if (m1 != 3U) {
                    jit_clear_cdr64(b, JREG_R10);
                }
                jit_lea_disp32(b, JREG_RCX, JREG_R13, 1);
                jit_and_ri32(b, JREG_RCX, 127);
                jit_mov_mr64_sib(b, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE, JREG_R10);

                emit_load_val_op(b, JREG_R12, JREG_RAX, s2->imm, false, &dummy_pop);
                if (m2 != 3U) {
                    jit_clear_cdr64(b, JREG_R12);
                }
                jit_add_ri32(b, JREG_R13, 2);
                bool next_fix = (m2 == 3U);
                bool do_wt2 = true;
                if (k + 2U < body_end &&
                    jit_next_overwrites_tos_safely(&pc->slots[blk->slots[k + 2U]],
                                                   blk->hids[k + 2U], next_fix)) {
                    do_wt2 = false;
                }
                if (do_wt2) {
                    emit_write_through_tos(b);
                }
                tos_is_fixnum = next_fix;
                k++;
                continue;
            }
        }

        bool next_fix = jit_op_produces_fixnum(s1, hid, tos_is_fixnum);
        bool do_wt = true;
        if (k + 1U < body_end) {
            if (jit_next_overwrites_tos_safely(&pc->slots[blk->slots[k + 1U]],
                                               blk->hids[k + 1U], next_fix)) {
                do_wt = false;
            }
        } else if (blk->fused_tail &&
                   jit_sign_ext10(pc->slots[blk->slots[blk->len - 1U]].imm) != 0 &&
                   jit_next_overwrites_tos_safely(&pc->slots[blk->slots[blk->len - 2U]],
                                                  blk->hids[blk->len - 2U], next_fix)) {
            do_wt = false;
        }
        int32_t ft = (k + 1U == blk->len) ? fallthrough_slot : -1;
        tos_is_fixnum = emit_single_op(pc, s1, hid, k, slot, blk->len,
                                       tos_is_fixnum, ft, do_wt);
    }

    if (blk->fused_tail) {
        uint32_t k_pred  = blk->len - 2U;
        uint16_t s_pred  = blk->slots[k_pred];
        uint16_t h_pred  = blk->hids[k_pred];
        uint16_t s_br    = blk->slots[blk->len - 1U];
        uint16_t h_br    = blk->hids[blk->len - 1U];
        const IvoryDecodedSlot *br_slot = &pc->slots[s_br];

        bool on_true;
        uint32_t tp, ep;
        jit_cond_branch_info(h_br, &on_true, &tp, &ep);
        int32_t delta = jit_sign_ext10(br_slot->imm);
        int32_t nt_slot = (int32_t)s_br + (int32_t)br_slot->stride;

        int32_t p_delta = 0;
        JitCC cc_true = emit_pred_cond(pc, &pc->slots[s_pred], h_pred, k_pred, s_pred,
                                       tos_is_fixnum, &p_delta);
        JitCC cc_nt = on_true ? (JitCC)(cc_true ^ 1U) : cc_true;
        uint32_t j_nt = jit_jcc_rel8_ph(b, cc_nt);

        if (delta == 0) {
            jit_emit_jmp_bail(pc, k_pred, s_pred);
        } else {
            emit_adjust_sp_and_reload(b, p_delta - (int32_t)tp);
            emit_branch_to_slot(pc, (int32_t)s_br + delta, blk->len, delta <= 0, -1);
        }

        jit_patch_rel8(b, j_nt, b->pos);
        emit_adjust_sp_and_reload(b, p_delta - (int32_t)ep);
        emit_branch_to_slot(pc, nt_slot, blk->len, false, fallthrough_slot);
        return;
    }

    uint16_t last_slot = blk->slots[blk->len - 1U];
    uint16_t last_hid  = blk->hids[blk->len - 1U];
    if (!jit_is_terminator(last_hid)) {
        int32_t next_slot = (int32_t)last_slot + (int32_t)pc->slots[last_slot].stride;
        emit_branch_to_slot(pc, next_slot, blk->len, false, fallthrough_slot);
    }
}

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
                    /* Run remaining slice at full Zen 4 ASM speed while batching new leaders! */
                    uint32_t tail_vpn = jctx.asm_ctx.page_base_vma >> IVORY_PAGE_OFFSET_BITS;
                    asm_l0[tail_vpn & ASM_L0_PAGES_MASK].vpn = tail_vpn;
                    asm_l0[tail_vpn & ASM_L0_PAGES_MASK].gen = dcache->asm_l0_gen;
                    asm_l0[tail_vpn & ASM_L0_PAGES_MASK].dpage = jctx.asm_ctx.dpage;
                    jctx.asm_ctx.l0_gen = dcache->asm_l0_gen;
                    jctx.asm_ctx.ip = &jctx.asm_ctx.slots_base[ns];
                    jctx.asm_ctx.executed = 0U;
                    jctx.asm_ctx.exit_status = (int32_t)IVORY_OK;
                    jctx.asm_ctx.exit_reason = ASM_EXIT_BUDGET;
                    run_st = ivory_cpu_run_zen4_asm(&jctx.asm_ctx);
                    steps += jctx.asm_ctx.executed;
                    if (IVORY_UNLIKELY(run_st != IVORY_OK)) {
                        return run_st;
                    }
                }
            } else if (jctx.asm_ctx.exit_reason == ASM_EXIT_LOW_BUDGET &&
                       jctx.asm_ctx.rem_budget > 0U) {
                /* Exact single-instruction handoff when remaining budget < next block length */
                uint32_t tail_vpn = jctx.asm_ctx.page_base_vma >> IVORY_PAGE_OFFSET_BITS;
                asm_l0[tail_vpn & ASM_L0_PAGES_MASK].vpn = tail_vpn;
                asm_l0[tail_vpn & ASM_L0_PAGES_MASK].gen = dcache->asm_l0_gen;
                asm_l0[tail_vpn & ASM_L0_PAGES_MASK].dpage = jctx.asm_ctx.dpage;
                jctx.asm_ctx.l0_gen = dcache->asm_l0_gen;
                jctx.asm_ctx.ip = &jctx.asm_ctx.slots_base[jctx.low_budget_slot & 511U];
                jctx.asm_ctx.executed = 0U;
                jctx.asm_ctx.exit_status = (int32_t)IVORY_OK;
                jctx.asm_ctx.exit_reason = ASM_EXIT_BUDGET;

                run_st = ivory_cpu_run_zen4_asm(&jctx.asm_ctx);
                steps += jctx.asm_ctx.executed;
                if (IVORY_UNLIKELY(run_st != IVORY_OK)) {
                    return run_st;
                }
            }
        } else {
            run_st = ivory_cpu_run_zen4_asm(&jctx.asm_ctx);
            steps += jctx.asm_ctx.executed;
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

#endif /* __x86_64__ && !IVORY_FORCE_PORTABLE */
