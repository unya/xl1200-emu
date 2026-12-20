/*
 * SPDX-License-Identifier: MIT
 *
 * cpu_jit_x64_stubs_internal.h — Local inline encoders & helpers for JIT arena/stubs
 */

#ifndef IVORY_CPU_JIT_X64_STUBS_INTERNAL_H
#define IVORY_CPU_JIT_X64_STUBS_INTERNAL_H

#include "emu_os.h"
#include "ivory_jit_x64.h"

#include <string.h>

#if defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE)

/* Local x86-64 helper encodings needed only inside the stub emitter */
static inline void jb_stc(IvoryJitBuf *b) { jb_u8(b, 0xF9U); }
static inline void jb_clc(IvoryJitBuf *b) { jb_u8(b, 0xF8U); }

static inline void jb_shlx64(IvoryJitBuf *b, JitReg dst, JitReg src, JitReg cnt) {
    jb_vex3(b, true, dst, 0U, src, 2U, cnt, 1U); jb_u8(b, 0xF7U); jb_modrm_rr(b, dst, src);
}
static inline void jb_sbb_rr32(IvoryJitBuf *b, JitReg d, JitReg s) {
    jit_alu_rr(b, false, 0x19U, d, s);
}
static inline void jb_cmov_rr32(IvoryJitBuf *b, JitCC cc, JitReg dst, JitReg src) {
    jb_rex(b, false, dst, 0U, src); jb_u8(b, 0x0FU); jb_u8(b, (uint8_t)(0x40U | cc));
    jb_modrm_rr(b, dst, src);
}
static inline void jb_setcc_r8(IvoryJitBuf *b, JitCC cc, JitReg dst) {
    if (dst >= JREG_RSP && dst <= JREG_RDI) {
        jb_rex_force(b, false, 0U, 0U, dst);
    } else {
        jb_rex(b, false, 0U, 0U, dst);
    }
    jb_u8(b, 0x0FU); jb_u8(b, (uint8_t)(0x90U | cc)); jb_modrm_rr(b, 0U, dst);
}
static inline void jb_bt_ri32(IvoryJitBuf *b, JitReg val, uint8_t bit) {
    jb_rex(b, false, 0U, 0U, val); jb_u8(b, 0x0FU); jb_u8(b, 0xBAU);
    jb_modrm_rr(b, 4U, val); jb_u8(b, bit);
}
static inline void jb_or_mr64_sib(IvoryJitBuf *b, JitReg base, JitReg idx,
                                  unsigned scale_shift, int32_t disp, JitReg src) {
    jb_rex(b, true, src, idx, base); jb_u8(b, 0x09U);
    jb_modrm_sib(b, src, base, idx, scale_shift, disp);
}
static inline void jb_inc_mr32_sib(IvoryJitBuf *b, JitReg base, JitReg idx,
                                   unsigned scale_shift, int32_t disp) {
    jb_rex(b, false, 0U, idx, base); jb_u8(b, 0xFFU);
    jb_modrm_sib(b, 0U, base, idx, scale_shift, disp);
}
static inline void jb_sub_mr32(IvoryJitBuf *b, JitReg base, int32_t disp, JitReg src) {
    jit_alu_mr(b, false, 0x29U, base, disp, src);
}
static inline void jb_dec_m32(IvoryJitBuf *b, JitReg base, int32_t disp) {
    jb_rex(b, false, 0U, 0U, base); jb_u8(b, 0xFFU); jb_modrm_disp(b, 1U, base, disp);
}
static inline void jb_xor_rm64(IvoryJitBuf *b, JitReg dst, JitReg base, int32_t disp) {
    jit_alu_rm(b, true, 0x33U, dst, base, disp);
}
static inline void jb_cmp_rm64(IvoryJitBuf *b, JitReg dst, JitReg base, int32_t disp) {
    jit_alu_rm(b, true, 0x3BU, dst, base, disp);
}
static inline void jb_mov_mr32_sib(IvoryJitBuf *b, JitReg base, JitReg idx,
                                   unsigned scale_shift, int32_t disp, JitReg src) {
    jb_rex(b, false, src, idx, base); jb_u8(b, 0x89U);
    jb_modrm_sib(b, src, base, idx, scale_shift, disp);
}
static inline void jb_add_mr32_sib(IvoryJitBuf *b, JitReg base, JitReg idx,
                                   unsigned scale_shift, int32_t disp, JitReg src) {
    jb_rex(b, false, src, idx, base); jb_u8(b, 0x01U);
    jb_modrm_sib(b, src, base, idx, scale_shift, disp);
}
static inline void jb_align16(IvoryJitBuf *b) {
    while ((b->pos & 15U) != 0U) {
        jit_nop(b);
    }
}

/* Bailout jump list helper for concise, bug-free rel32 patching inside stubs */
typedef struct JbFixList {
    uint32_t offs[96];
    uint32_t count;
    bool     overflow;
} JbFixList;

static inline void jbf_add(JbFixList *fl, uint32_t ph) {
    if (fl->count < 96U) {
        fl->offs[fl->count++] = ph;
    } else {
        fl->overflow = true;
    }
}
static inline void jbf_patch_all(IvoryJitBuf *b, const JbFixList *fl, uint32_t target) {
    if (fl->overflow) {
        b->oom = true;
    }
    for (uint32_t i = 0U; i < fl->count; i++) {
        jit_patch_rel32(b, fl->offs[i], target);
    }
}



#endif /* defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE) */

#endif /* IVORY_CPU_JIT_X64_STUBS_INTERNAL_H */
