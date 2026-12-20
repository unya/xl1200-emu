/*
 * SPDX-License-Identifier: MIT
 *
 * cpu_jit_x64_stubs.c — Shared 32 KiB RX runtime stubs for x86-64-v3 JIT
 */

#include "cpu_jit_x64_stubs_internal.h"

#if defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE)

/* ========================================================================== *
 * 2. SHARED 32 KiB RX RUNTIME STUBS                                          *
 * ========================================================================== */

#define JIT_DATA_READ_BAD_DTP_MASK \
    (UINT64_C(0xFF) | (UINT64_C(1) << ASM_DTP_LOGIC_VAR) | (UINT64_C(1) << ASM_DTP_GC_FORWARD))

_Static_assert(MC_OFF_MODIFIED == 10 && MC_OFF_WRITE_PROTECT == 11 &&
               MC_OFF_TRANSPORT_TRAP == 12 && MC_OFF_VALID == 13,
               "MapCache byte flags must pack at offset 10..13 for fused 32-bit check");

/*
 * Emit inline READ_CYCLE_FAST body (jumps to `bails` on miss/trap; falls through
 * with %r10 = 40-bit word, CDR preserved). Does NOT write cpu->memory_data.
 * Caller invariant (enforced by ivory_cpu_run_jit_x64_driver):
 *   cpu->mem != NULL && cpu->mem->num_watchpoints == 0.
 *   IN : %r9 = addr_word (DTP + ptr), %edi = IvoryMemoryCycleType (0..11)
 *   OUT: %r10 = 40-bit word (CDR preserved)
 *   PRESERVES: %rdx, %rsi, %r8, %r11. CLOBBERS: %rax, %rcx, %rdi, %r9, %r10.
 */
static void emit_rcf_body(IvoryJitBuf *b, JbFixList *bails) {
    JbFixList gots  = { {0}, 0U, false };
    JbFixList dones = { {0}, 0U, false };
    JbFixList tts   = { {0}, 0U, false };

    jit_mov_rm64(b, JREG_RCX, JREG_RBX, CPU_OFF_MEM);

    jit_mov_rr64(b, JREG_RAX, JREG_R9);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_PHYS_ADDR);
    uint32_t j_phys = jit_jcc_rel32_ph(b, JCC_E);

    /* Virtual address: check stack-cache shadow */
    jit_mov_rr32(b, JREG_RAX, JREG_R9);
    jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RAX, 128);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_B));
    jit_cmp_ri32(b, JREG_R9, (int32_t)0xF8000000U);
    uint32_t j_z31 = jit_jcc_rel32_ph(b, JCC_AE);

    /* Zones 0..30: Map-Cache probe (%rcx = mem) */
    jit_mov_rr32(b, JREG_R10, JREG_R9);
    jit_shr_ri32(b, JREG_R10, 8U);               /* vpn */
    jit_mov_rr32(b, JREG_RAX, JREG_R10);
    jit_and_ri32(b, JREG_RAX, 1023);
    jit_lea_sib64(b, JREG_RAX, JREG_RAX, JREG_RAX, 1U, 0); /* idx * 3 */
    jit_shl_ri64(b, JREG_RAX, 3U);                         /* idx * 24 */
    jit_lea_sib64(b, JREG_RAX, JREG_RCX, JREG_RAX, 0U, MEM_OFF_MAP_CACHE); /* mc */
    jit_cmp_mi8(b, JREG_RAX, MC_OFF_VALID, 0U);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_E));
    jit_cmp_rm32(b, JREG_R10, JREG_RAX, MC_OFF_VPN);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_NE));
    jit_mov_rm64(b, JREG_RCX, JREG_RAX, MC_OFF_HOST_PAGE);
    jit_test_rr64(b, JREG_RCX, JREG_RCX);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_E));
    jit_movzx_rm8(b, JREG_RAX, JREG_RAX, MC_OFF_TRANSPORT_TRAP);
    jit_shl_ri32(b, JREG_RAX, 8U);
    jit_or_rr32(b, JREG_RDI, JREG_RAX);          /* bit 8 of %edi = transport_trap */
    jit_mov_rr32(b, JREG_RAX, JREG_R9);
    jit_and_ri32(b, JREG_RAX, 0xFF);
    jit_mov_rm64_sib(b, JREG_R10, JREG_RCX, JREG_RAX, 3U, 0);
    jbf_add(&gots, jit_jmp_rel32_ph(b));

    /* Zone 31: RAM / Boot PROM (%rcx = mem) */
    jit_patch_rel32(b, j_z31, b->pos);
    jit_mov_rr32(b, JREG_RAX, JREG_R9);
    jit_and_ri32(b, JREG_RAX, 0x07FFFFFF);
    jit_cmp_rm32(b, JREG_RAX, JREG_RCX, MEM_OFF_RAM_WORDS);
    uint32_t j_prom = jit_jcc_rel32_ph(b, JCC_AE);
    jit_mov_rm64(b, JREG_RCX, JREG_RCX, MEM_OFF_RAM);
    jit_test_rr64(b, JREG_RCX, JREG_RCX);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_E));
    jit_mov_rm64_sib(b, JREG_R10, JREG_RCX, JREG_RAX, 3U, 0);
    jbf_add(&gots, jit_jmp_rel32_ph(b));

    jit_patch_rel32(b, j_prom, b->pos);
    jit_sub_ri32(b, JREG_RAX, 0x07FE0000);
    jit_cmp_ri32(b, JREG_RAX, 0x40);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_B));
    jit_cmp_rm32(b, JREG_RAX, JREG_RCX, MEM_OFF_BOOT_PROM_WORDS);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rm64(b, JREG_RCX, JREG_RCX, MEM_OFF_BOOT_PROM);
    jit_test_rr64(b, JREG_RCX, JREG_RCX);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_E));
    jit_mov_rm64_sib(b, JREG_R10, JREG_RCX, JREG_RAX, 3U, 0);
    jbf_add(&gots, jit_jmp_rel32_ph(b));

    /* Physical address: Main RAM, Exp Banks 1..3, IO_SRAM, VRAM (%rcx = mem) */
    jit_patch_rel32(b, j_phys, b->pos);
    jit_mov_rr32(b, JREG_RAX, JREG_R9);
    jit_cmp_rm32(b, JREG_RAX, JREG_RCX, MEM_OFF_RAM_WORDS);
    uint32_t j_pexp = jit_jcc_rel32_ph(b, JCC_AE);
    jit_mov_rm64(b, JREG_RCX, JREG_RCX, MEM_OFF_RAM);
    jit_test_rr64(b, JREG_RCX, JREG_RCX);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_E));
    jit_mov_rm64_sib(b, JREG_R10, JREG_RCX, JREG_RAX, 3U, 0);
    jbf_add(&gots, jit_jmp_rel32_ph(b));

    jit_patch_rel32(b, j_pexp, b->pos);
    jit_lea_disp32(b, JREG_R10, JREG_RAX, -0x10000000);
    jit_cmp_ri32(b, JREG_R10, 0x30000000);
    uint32_t j_pio = jit_jcc_rel32_ph(b, JCC_AE);
    jit_mov_rm64(b, JREG_RCX, JREG_RCX, MEM_OFF_BANKS);
    jit_test_rr64(b, JREG_RCX, JREG_RCX);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_E));
    jit_mov_rr32(b, JREG_R9, JREG_RAX);
    jit_shr_ri32(b, JREG_R9, 28U);
    jit_shl_ri64(b, JREG_R9, 5U);
    jit_add_rr64(b, JREG_RCX, JREG_R9);
    jit_and_ri32(b, JREG_RAX, 0x0FFFFFFF);
    jit_cmp_rm32(b, JREG_RAX, JREG_RCX, BANK_OFF_WORD_COUNT);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rm64(b, JREG_RCX, JREG_RCX, BANK_OFF_WORDS);
    jit_test_rr64(b, JREG_RCX, JREG_RCX);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_E));
    jit_mov_rm64_sib(b, JREG_R10, JREG_RCX, JREG_RAX, 3U, 0);
    jbf_add(&gots, jit_jmp_rel32_ph(b));

    jit_patch_rel32(b, j_pio, b->pos);
    jit_lea_disp32(b, JREG_R9, JREG_RAX, -0x40000000);
    jit_cmp_ri32(b, JREG_R9, 0x10000);
    uint32_t j_pvram = jit_jcc_rel32_ph(b, JCC_AE);
    jit_mov_rm64(b, JREG_RCX, JREG_RCX, MEM_OFF_IO_SRAM);
    jit_test_rr64(b, JREG_RCX, JREG_RCX);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_E));
    jit_mov_rm64_sib(b, JREG_R10, JREG_RCX, JREG_R9, 3U, 0);
    jbf_add(&gots, jit_jmp_rel32_ph(b));

    jit_patch_rel32(b, j_pvram, b->pos);
    jit_sub_ri32(b, JREG_RAX, 0x48000000);
    jit_cmp_rm32(b, JREG_RAX, JREG_RCX, MEM_OFF_VRAM_WORDS);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rm64(b, JREG_RCX, JREG_RCX, MEM_OFF_VRAM);
    jit_test_rr64(b, JREG_RCX, JREG_RCX);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_E));
    jit_mov_rm64_sib(b, JREG_R10, JREG_RCX, JREG_RAX, 3U, 0);

    /* Got word in %r10; %edi<3:0>=cycle, %edi<8>=transport_trap */
    jbf_patch_all(b, &gots, b->pos);
    jit_mov_ri64(b, JREG_RAX, ASM_WORD_MASK);
    jit_and_rr64(b, JREG_R10, JREG_RAX);
    jit_mov_rr32(b, JREG_RCX, JREG_RDI);
    jit_and_ri32(b, JREG_RCX, 0x0F);

    /* Hot fall-through: DATA_READ (0) -> single btq DTP check! */
    jit_test_rr32(b, JREG_RCX, JREG_RCX);
    uint32_t j_other_cyc = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_mov_ri64(b, JREG_RCX, JIT_DATA_READ_BAD_DTP_MASK);
    jit_bt_rr64(b, JREG_RCX, JREG_RAX);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_B));  /* JC -> bail */
    uint32_t j_c0_tt = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_other_cyc, b->pos);
    jit_cmp_ri32(b, JREG_RCX, 11);               /* RAW_READ */
    jbf_add(&dones, jit_jcc_rel32_ph(b, JCC_E));

    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);             /* %eax = word.dtp */

    jit_cmp_ri32(b, JREG_RCX, 8);                /* SCAVENGE */
    uint32_t j_c8 = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RCX, 1);                /* DATA_WRITE (0-hop fwd check) */
    uint32_t j_c1 = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RCX, 10);               /* GC_COPY */
    uint32_t j_c10 = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RCX, 9);                /* CDR_READ */
    uint32_t j_c9 = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RCX, 6);                /* HEADER_READ */
    uint32_t j_c6 = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RCX, 4);                /* BIND_READ_NO_MONITOR */
    uint32_t j_c4 = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RCX, 2);                /* BIND_READ */
    uint32_t j_c2 = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RCX, 3);                /* BIND_WRITE (0-hop fwd check) */
    uint32_t j_c3 = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RCX, 5);                /* BIND_WRITE_NO_MONITOR (0-hop) */
    uint32_t j_c5 = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RCX, 7);                /* STRUCTURE_OFFSET */
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_NE));
    /* STRUCTURE_OFFSET (7) */
    jit_cmp_ri32(b, JREG_RAX, 6);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_E));
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_GC_FORWARD);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_E));
    jbf_add(&dones, jit_jmp_rel32_ph(b));

    /* DATA_WRITE (1): 0-hop non-forwarded read (no DTP_NULL/transport trap) */
    jit_patch_rel32(b, j_c1, b->pos);
    jit_mov_ri64(b, JREG_RCX, UINT64_C(0x00000020000000FE));
    jit_bt_rr64(b, JREG_RCX, JREG_RAX);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_B));  /* JC */
    jbf_add(&dones, jit_jmp_rel32_ph(b));

    /* BIND_WRITE (3) / BIND_WRITE_NO_MONITOR (5): 0-hop non-forwarded read (EVCP OK) */
    jit_patch_rel32(b, j_c3, b->pos);
    jit_patch_rel32(b, j_c5, b->pos);
    jit_mov_ri64(b, JREG_RCX, UINT64_C(0x00000020000000EE));
    jit_bt_rr64(b, JREG_RCX, JREG_RAX);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_B));  /* JC */
    jbf_add(&dones, jit_jmp_rel32_ph(b));

    /* BIND_READ (2) / BIND_READ_NO_MONITOR (4) */
    jit_patch_rel32(b, j_c4, b->pos);
    jit_patch_rel32(b, j_c2, b->pos);
    jit_mov_ri64(b, JREG_RCX, UINT64_C(0x00000020000000EE));
    jit_bt_rr64(b, JREG_RCX, JREG_RAX);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_B));  /* JC */
    jbf_add(&tts, jit_jmp_rel32_ph(b));

    /* GC_COPY (10) */
    jit_patch_rel32(b, j_c10, b->pos);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_GC_FORWARD);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_E));
    jbf_add(&dones, jit_jmp_rel32_ph(b));

    /* SCAVENGE (8) */
    jit_patch_rel32(b, j_c8, b->pos);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_GC_FORWARD);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_E));
    jbf_add(&tts, jit_jmp_rel32_ph(b));

    /* CDR_READ (9) */
    jit_patch_rel32(b, j_c9, b->pos);
    jit_mov_ri64(b, JREG_RCX, UINT64_C(0x00000020000000CC));
    jit_bt_rr64(b, JREG_RCX, JREG_RAX);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_B));
    jbf_add(&dones, jit_jmp_rel32_ph(b));

    /* HEADER_READ (6) */
    jit_patch_rel32(b, j_c6, b->pos);
    jit_cmp_ri32(b, JREG_RAX, 2);                /* DTP_HEADER_P */
    jbf_add(&tts, jit_jcc_rel32_ph(b, JCC_E));
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_HEADER_I); /* DTP_HEADER_I */
    jbf_add(&dones, jit_jcc_rel32_ph(b, JCC_E));
    jbf_add(bails, jit_jmp_rel32_ph(b));

    /* Transport-trap oldspace check */
    jit_patch_rel32(b, j_c0_tt, b->pos);
    jbf_patch_all(b, &tts, b->pos);
    jit_test_ri32(b, JREG_RDI, 0x100U);
    jbf_add(&dones, jit_jcc_rel32_ph(b, JCC_E));
    jit_mov_ri64(b, JREG_RCX, ASM_POINTER_DTP_MASK);
    jit_bt_rr64(b, JREG_RCX, JREG_RAX);
    jbf_add(&dones, jit_jcc_rel32_ph(b, JCC_AE)); /* JNC */
    jit_mov_rr32(b, JREG_RCX, JREG_R10);
    jit_shr_ri32(b, JREG_RCX, 27U);
    jit_cmp_ri32(b, JREG_RCX, 31);
    jbf_add(&dones, jit_jcc_rel32_ph(b, JCC_E));
    jit_test_rr32(b, JREG_RCX, JREG_RCX);
    uint32_t j_eph = jit_jcc_rel32_ph(b, JCC_E);
    jit_bt_mr32(b, JREG_RBX, CPU_OFF_ZONE_OLDSPACE, JREG_RCX);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_B));
    jbf_add(&dones, jit_jmp_rel32_ph(b));

    jit_patch_rel32(b, j_eph, b->pos);
    jit_test_mi32(b, JREG_RBX, CPU_OFF_ZONE_OLDSPACE, 1U);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_NE));
    jit_mov_rr32(b, JREG_RCX, JREG_R10);
    jit_shr_ri32(b, JREG_RCX, 21U);
    jit_and_ri32(b, JREG_RCX, 31);
    jit_mov_rm32(b, JREG_R9, JREG_RBX, CPU_OFF_EPH_OLDSPACE);
    jit_shrx32(b, JREG_R9, JREG_R9, JREG_RCX);
    jit_and_ri32(b, JREG_R9, 1);
    jit_mov_rr32(b, JREG_RCX, JREG_R10);
    jit_shr_ri32(b, JREG_RCX, 26U);
    jit_and_ri32(b, JREG_RCX, 1);
    jit_cmp_rr32(b, JREG_R9, JREG_RCX);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_E));

    jbf_patch_all(b, &dones, b->pos);
}

static uint32_t emit_rcf_helper(IvoryJitBuf *b) {
    jb_align16(b);
    uint32_t entry = b->pos;
    JbFixList bails = { {0}, 0U, false };

    emit_rcf_body(b, &bails);
    jb_clc(b);
    jit_ret(b);

    jbf_patch_all(b, &bails, b->pos);
    jb_stc(b);
    jit_ret(b);

    return entry;
}

/*
 * Emit dedicated internal virtual DATA_READ (0) subroutine (NO PHYS_ADDR check,
 * NO cycle dispatch, single btq DTP check, zero tt bit-packing on Map-Cache hit!).
 *   IN : %r9d = virtual VMA (non-physical)
 *   OUT: CF=0 -> %r10 = 40-bit word (CDR preserved); CF=1 -> bailout
 *   PRESERVES: %rdx, %rsi, %r8, %r11. CLOBBERS: %rax, %rcx, %rdi, %r9, %r10.
 */
static uint32_t emit_rdf_helper(IvoryJitBuf *b) {
    jb_align16(b);
    uint32_t entry = b->pos;
    JbFixList bails = { {0}, 0U, false };
    JbFixList dones = { {0}, 0U, false };

    jit_mov_rm64(b, JREG_RCX, JREG_RBX, CPU_OFF_MEM);
    jit_mov_rr32(b, JREG_RAX, JREG_R9);
    jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RAX, 128);
    jbf_add(&bails, jit_jcc_rel32_ph(b, JCC_B));
    jit_cmp_ri32(b, JREG_R9, (int32_t)0xF8000000U);
    uint32_t j_z31 = jit_jcc_rel32_ph(b, JCC_AE);

    /* Zones 0..30: Map-Cache probe (%rcx = mem, %rdi = mc) */
    jit_mov_rr32(b, JREG_R10, JREG_R9);
    jit_shr_ri32(b, JREG_R10, 8U);               /* vpn */
    jit_mov_rr32(b, JREG_RAX, JREG_R10);
    jit_and_ri32(b, JREG_RAX, 1023);
    jit_lea_sib64(b, JREG_RAX, JREG_RAX, JREG_RAX, 1U, 0);
    jit_shl_ri64(b, JREG_RAX, 3U);
    jit_lea_sib64(b, JREG_RDI, JREG_RCX, JREG_RAX, 0U, MEM_OFF_MAP_CACHE); /* mc */
    jit_cmp_mi8(b, JREG_RDI, MC_OFF_VALID, 0U);
    jbf_add(&bails, jit_jcc_rel32_ph(b, JCC_E));
    jit_cmp_rm32(b, JREG_R10, JREG_RDI, MC_OFF_VPN);
    jbf_add(&bails, jit_jcc_rel32_ph(b, JCC_NE));
    jit_mov_rm64(b, JREG_RCX, JREG_RDI, MC_OFF_HOST_PAGE);
    jit_test_rr64(b, JREG_RCX, JREG_RCX);
    jbf_add(&bails, jit_jcc_rel32_ph(b, JCC_E));
    jit_mov_rr32(b, JREG_RAX, JREG_R9);
    jit_and_ri32(b, JREG_RAX, 0xFF);
    jit_mov_rm64_sib(b, JREG_R10, JREG_RCX, JREG_RAX, 3U, 0);
    jit_mov_ri64(b, JREG_RAX, ASM_WORD_MASK);
    jit_and_rr64(b, JREG_R10, JREG_RAX);
    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_mov_ri64(b, JREG_RCX, JIT_DATA_READ_BAD_DTP_MASK);
    jit_bt_rr64(b, JREG_RCX, JREG_RAX);
    jbf_add(&bails, jit_jcc_rel32_ph(b, JCC_B));

    jit_cmp_mi8(b, JREG_RDI, MC_OFF_TRANSPORT_TRAP, 0U);
    jbf_add(&dones, jit_jcc_rel32_ph(b, JCC_E));
    jit_mov_ri64(b, JREG_RCX, ASM_POINTER_DTP_MASK);
    jit_bt_rr64(b, JREG_RCX, JREG_RAX);
    jbf_add(&dones, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rr32(b, JREG_RCX, JREG_R10);
    jit_shr_ri32(b, JREG_RCX, 27U);
    jit_cmp_ri32(b, JREG_RCX, 31);
    jbf_add(&dones, jit_jcc_rel32_ph(b, JCC_E));
    jit_test_rr32(b, JREG_RCX, JREG_RCX);
    uint32_t j_eph = jit_jcc_rel32_ph(b, JCC_E);
    jit_bt_mr32(b, JREG_RBX, CPU_OFF_ZONE_OLDSPACE, JREG_RCX);
    jbf_add(&bails, jit_jcc_rel32_ph(b, JCC_B));
    jbf_add(&dones, jit_jmp_rel32_ph(b));

    jit_patch_rel32(b, j_eph, b->pos);
    jit_test_mi32(b, JREG_RBX, CPU_OFF_ZONE_OLDSPACE, 1U);
    jbf_add(&bails, jit_jcc_rel32_ph(b, JCC_NE));
    jit_mov_rr32(b, JREG_RCX, JREG_R10);
    jit_shr_ri32(b, JREG_RCX, 21U);
    jit_and_ri32(b, JREG_RCX, 31);
    jit_mov_rm32(b, JREG_R9, JREG_RBX, CPU_OFF_EPH_OLDSPACE);
    jit_shrx32(b, JREG_R9, JREG_R9, JREG_RCX);
    jit_and_ri32(b, JREG_R9, 1);
    jit_mov_rr32(b, JREG_RCX, JREG_R10);
    jit_shr_ri32(b, JREG_RCX, 26U);
    jit_and_ri32(b, JREG_RCX, 1);
    jit_cmp_rr32(b, JREG_R9, JREG_RCX);
    jbf_add(&bails, jit_jcc_rel32_ph(b, JCC_E));
    jbf_add(&dones, jit_jmp_rel32_ph(b));

    /* Zone 31 RAM / PROM */
    jit_patch_rel32(b, j_z31, b->pos);
    jit_mov_rr32(b, JREG_RAX, JREG_R9);
    jit_and_ri32(b, JREG_RAX, 0x07FFFFFF);
    jit_cmp_rm32(b, JREG_RAX, JREG_RCX, MEM_OFF_RAM_WORDS);
    uint32_t j_prom = jit_jcc_rel32_ph(b, JCC_AE);
    jit_mov_rm64(b, JREG_RCX, JREG_RCX, MEM_OFF_RAM);
    jit_test_rr64(b, JREG_RCX, JREG_RCX);
    jbf_add(&bails, jit_jcc_rel32_ph(b, JCC_E));
    jit_mov_rm64_sib(b, JREG_R10, JREG_RCX, JREG_RAX, 3U, 0);
    uint32_t j_zchk = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_prom, b->pos);
    jit_sub_ri32(b, JREG_RAX, 0x07FE0000);
    jit_cmp_ri32(b, JREG_RAX, 0x40);
    jbf_add(&bails, jit_jcc_rel32_ph(b, JCC_B));
    jit_cmp_rm32(b, JREG_RAX, JREG_RCX, MEM_OFF_BOOT_PROM_WORDS);
    jbf_add(&bails, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rm64(b, JREG_RCX, JREG_RCX, MEM_OFF_BOOT_PROM);
    jit_test_rr64(b, JREG_RCX, JREG_RCX);
    jbf_add(&bails, jit_jcc_rel32_ph(b, JCC_E));
    jit_mov_rm64_sib(b, JREG_R10, JREG_RCX, JREG_RAX, 3U, 0);

    jit_patch_rel32(b, j_zchk, b->pos);
    jit_mov_ri64(b, JREG_RAX, ASM_WORD_MASK);
    jit_and_rr64(b, JREG_R10, JREG_RAX);
    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_mov_ri64(b, JREG_RCX, JIT_DATA_READ_BAD_DTP_MASK);
    jit_bt_rr64(b, JREG_RCX, JREG_RAX);
    jbf_add(&bails, jit_jcc_rel32_ph(b, JCC_B));

    jbf_patch_all(b, &dones, b->pos);
    jb_clc(b);
    jit_ret(b);

    jbf_patch_all(b, &bails, b->pos);
    jb_stc(b);
    jit_ret(b);

    return entry;
}

/*
 * Emit inline RESOLVE_WRITABLE_RAM_SLOT + store + MARK_RAM_DIRTY_PMA body.
 * Caller invariant: cpu->mem != NULL && mem->dcache != NULL && mem->num_watchpoints == 0.
 *   IN : %r9 = addr_word (DTP + ptr), %r10 = val_word (40-bit masked)
 *   PRESERVES: %r8, %r10, %r11. CLOBBERS: %rax, %rcx, %rdx, %rsi, %rdi, %r9.
 */
static void emit_wrs_body(IvoryJitBuf *b, JbFixList *bails) {
    JbFixList dchks  = { {0}, 0U, false };
    JbFixList dones  = { {0}, 0U, false };

    jit_mov_rm64(b, JREG_RCX, JREG_RBX, CPU_OFF_MEM);

    jit_mov_rr64(b, JREG_RAX, JREG_R9);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_mov_rr32(b, JREG_RSI, JREG_R9);          /* %esi = vma/pma */
    jit_mov_rr64(b, JREG_R9, JREG_RCX);          /* %r9  = IvoryMem *mem */
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_PHYS_ADDR);
    uint32_t j_phys = jit_jcc_rel32_ph(b, JCC_E);

    /* Virtual address: check stack-cache shadow */
    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RAX, 128);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_B));
    jit_cmp_ri32(b, JREG_RSI, (int32_t)0xF8000000U);
    uint32_t j_z31 = jit_jcc_rel32_ph(b, JCC_AE);

    /* Zones 0..30: Map-Cache hit (fused 32-bit modified/write_protect/valid check) */
    jit_mov_rr32(b, JREG_RCX, JREG_RSI);
    jit_shr_ri32(b, JREG_RCX, 8U);               /* vpn */
    jit_mov_rr32(b, JREG_RAX, JREG_RCX);
    jit_and_ri32(b, JREG_RAX, 1023);
    jit_lea_sib64(b, JREG_RAX, JREG_RAX, JREG_RAX, 1U, 0);
    jit_shl_ri64(b, JREG_RAX, 3U);
    jit_lea_sib64(b, JREG_RDI, JREG_R9, JREG_RAX, 0U, MEM_OFF_MAP_CACHE); /* mc */
    jit_cmp_rm32(b, JREG_RCX, JREG_RDI, MC_OFF_VPN);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_NE));
    jit_mov_rm32(b, JREG_RAX, JREG_RDI, MC_OFF_MODIFIED);
    jit_and_ri32(b, JREG_RAX, (int32_t)0xFF00FFFFU);
    jit_cmp_ri32(b, JREG_RAX, (int32_t)0x01000001U); /* valid=1, wp=0, modified=1 */
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_NE));
    jit_mov_rm64(b, JREG_RDX, JREG_RDI, MC_OFF_HOST_PAGE);
    jit_test_rr64(b, JREG_RDX, JREG_RDX);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_E));

    /* Check ephemeral_group_bit(val) against mc->ephemeral_ref */
    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_mov_ri64(b, JREG_RCX, ASM_POINTER_DTP_MASK);
    jit_bt_rr64(b, JREG_RCX, JREG_RAX);
    uint32_t j_mc_ok1 = jit_jcc_rel32_ph(b, JCC_AE); /* JNC */
    jit_mov_rr32(b, JREG_RAX, JREG_R10);
    jit_shr_ri32(b, JREG_RAX, 27U);
    jit_test_rr32(b, JREG_RAX, JREG_RAX);
    uint32_t j_mc_ok2 = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_rr32(b, JREG_RAX, JREG_R10);
    jit_shr_ri32(b, JREG_RAX, 24U);
    jit_and_ri32(b, JREG_RAX, 3);
    jit_movzx_rm8(b, JREG_RCX, JREG_RDI, MC_OFF_EPH_REF);
    jit_bt_rr32(b, JREG_RCX, JREG_RAX);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_AE)); /* JNC -> bail */

    jit_patch_rel32(b, j_mc_ok1, b->pos);
    jit_patch_rel32(b, j_mc_ok2, b->pos);
    jit_and_ri32(b, JREG_RSI, 0xFF);
    jit_lea_sib64(b, JREG_RDX, JREG_RDX, JREG_RSI, 3U, 0); /* host_slot */
    jit_mov_rm32(b, JREG_RAX, JREG_RDI, MC_OFF_PPN);
    jit_shl_ri32(b, JREG_RAX, 8U);
    jit_or_rr32(b, JREG_RSI, JREG_RAX);          /* %esi = pma */
    jbf_add(&dchks, jit_jmp_rel32_ph(b));

    /* Zone 31 RAM */
    jit_patch_rel32(b, j_z31, b->pos);
    jit_and_ri32(b, JREG_RSI, 0x07FFFFFF);
    jit_cmp_rm32(b, JREG_RSI, JREG_R9, MEM_OFF_RAM_WORDS);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rm64(b, JREG_RDX, JREG_R9, MEM_OFF_RAM);
    jit_test_rr64(b, JREG_RDX, JREG_RDX);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_E));
    jit_lea_sib64(b, JREG_RDX, JREG_RDX, JREG_RSI, 3U, 0);
    jbf_add(&dchks, jit_jmp_rel32_ph(b));

    /* Physical RAM / Exp Banks 1..3 / IO_SRAM */
    jit_patch_rel32(b, j_phys, b->pos);
    jit_cmp_rm32(b, JREG_RSI, JREG_R9, MEM_OFF_RAM_WORDS);
    uint32_t j_pexp = jit_jcc_rel32_ph(b, JCC_AE);
    jit_mov_rm64(b, JREG_RDX, JREG_R9, MEM_OFF_RAM);
    jit_test_rr64(b, JREG_RDX, JREG_RDX);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_E));
    jit_lea_sib64(b, JREG_RDX, JREG_RDX, JREG_RSI, 3U, 0);
    jbf_add(&dchks, jit_jmp_rel32_ph(b));

    jit_patch_rel32(b, j_pexp, b->pos);
    jit_lea_disp32(b, JREG_RAX, JREG_RSI, -0x10000000);
    jit_cmp_ri32(b, JREG_RAX, 0x30000000);
    uint32_t j_pio = jit_jcc_rel32_ph(b, JCC_AE);
    jit_mov_rm64(b, JREG_RDI, JREG_R9, MEM_OFF_BANKS);
    jit_test_rr64(b, JREG_RDI, JREG_RDI);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_E));
    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_shr_ri32(b, JREG_RAX, 28U);
    jit_shl_ri64(b, JREG_RAX, 5U);
    jit_add_rr64(b, JREG_RDI, JREG_RAX);
    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_and_ri32(b, JREG_RAX, 0x0FFFFFFF);
    jit_cmp_rm32(b, JREG_RAX, JREG_RDI, BANK_OFF_WORD_COUNT);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rm64(b, JREG_RDX, JREG_RDI, BANK_OFF_WORDS);
    jit_test_rr64(b, JREG_RDX, JREG_RDX);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_E));
    jit_lea_sib64(b, JREG_RDX, JREG_RDX, JREG_RAX, 3U, 0);
    jbf_add(&dchks, jit_jmp_rel32_ph(b));

    jit_patch_rel32(b, j_pio, b->pos);
    jit_lea_disp32(b, JREG_RAX, JREG_RSI, -0x40000000);
    jit_cmp_ri32(b, JREG_RAX, 0x10000);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rm64(b, JREG_RDX, JREG_R9, MEM_OFF_IO_SRAM);
    jit_test_rr64(b, JREG_RDX, JREG_RDX);
    jbf_add(bails, jit_jcc_rel32_ph(b, JCC_E));
    jit_mov_mr64_sib(b, JREG_RDX, JREG_RAX, 3U, 0, JREG_R10);
    jbf_add(&dones, jit_jmp_rel32_ph(b)); /* io_sram: no dcache, no dirty bitmap */

    /* PRECHECK_DCACHE_PPN_NO_HIT (%r9 = mem, %esi = pma, %rdx = host_slot) */
    jbf_patch_all(b, &dchks, b->pos);
    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_shr_ri32(b, JREG_RAX, 8U);               /* ppn */
    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_shr_ri32(b, JREG_RCX, 9U);
    jit_xor_rr32(b, JREG_RCX, JREG_RAX);
    jit_mov_rr32(b, JREG_RDI, JREG_RAX);
    jit_shr_ri32(b, JREG_RDI, 18U);
    jit_xor_rr32(b, JREG_RCX, JREG_RDI);
    jit_and_ri32(b, JREG_RCX, DCACHE_SETS_MASK);
    jit_mov_rm64(b, JREG_RDI, JREG_R9, MEM_OFF_DCACHE);
    jit_shl_ri64(b, JREG_RCX, 4U);
    jit_add_rr64(b, JREG_RDI, JREG_RCX);
    for (int32_t w = 0; w < 4; w++) {
        jit_mov_rm32(b, JREG_RCX, JREG_RDI, w * 4);
        jit_and_ri32(b, JREG_RCX, (int32_t)(~DCACHE_TT_FLAG));
        jit_cmp_rr32(b, JREG_RCX, JREG_RAX);
        jbf_add(bails, jit_jcc_rel32_ph(b, JCC_E));
    }

    /* Commit write to RAM & mark dirty bitmap */
    jit_mov_mr64(b, JREG_RDX, 0, JREG_R10);

    jit_cmp_rm32(b, JREG_RSI, JREG_R9, MEM_OFF_RAM_WORDS);
    uint32_t j_mrd_exp = jit_jcc_rel32_ph(b, JCC_AE);
    jit_mov_rm64(b, JREG_RDI, JREG_R9, MEM_OFF_RAM_DIRTY_BM);
    jit_test_rr64(b, JREG_RDI, JREG_RDI);
    jbf_add(&dones, jit_jcc_rel32_ph(b, JCC_E));
    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_shr_ri32(b, JREG_RAX, 8U);
    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_shr_ri32(b, JREG_RCX, 6U);
    jit_cmp_rm32(b, JREG_RCX, JREG_R9, MEM_OFF_RAM_DIRTY_WORDS);
    jbf_add(&dones, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_ri32(b, JREG_RSI, 1U);
    jb_shlx64(b, JREG_RSI, JREG_RSI, JREG_RAX);
    jb_or_mr64_sib(b, JREG_RDI, JREG_RCX, 3U, 0, JREG_RSI);
    jbf_add(&dones, jit_jmp_rel32_ph(b));

    jit_patch_rel32(b, j_mrd_exp, b->pos);
    jit_mov_rm64(b, JREG_RDI, JREG_R9, MEM_OFF_BANKS);
    jit_test_rr64(b, JREG_RDI, JREG_RDI);
    jbf_add(&dones, jit_jcc_rel32_ph(b, JCC_E));
    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_shr_ri32(b, JREG_RAX, 28U);
    jit_shl_ri64(b, JREG_RAX, 5U);
    jit_add_rr64(b, JREG_RDI, JREG_RAX);
    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_and_ri32(b, JREG_RAX, 0x0FFFFFFF);
    jit_cmp_rm32(b, JREG_RAX, JREG_RDI, BANK_OFF_WORD_COUNT);
    jbf_add(&dones, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rm64(b, JREG_RCX, JREG_RDI, BANK_OFF_DIRTY_BM);
    jit_test_rr64(b, JREG_RCX, JREG_RCX);
    jbf_add(&dones, jit_jcc_rel32_ph(b, JCC_E));
    jit_shr_ri32(b, JREG_RAX, 8U);
    jit_mov_rr32(b, JREG_RSI, JREG_RAX);
    jit_shr_ri32(b, JREG_RSI, 6U);
    jit_cmp_rm32(b, JREG_RSI, JREG_RDI, BANK_OFF_DIRTY_WORDS);
    jbf_add(&dones, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_ri32(b, JREG_RDI, 1U);
    jb_shlx64(b, JREG_RDI, JREG_RDI, JREG_RAX);
    jb_or_mr64_sib(b, JREG_RCX, JREG_RSI, 3U, 0, JREG_RDI);

    jbf_patch_all(b, &dones, b->pos);
}

static uint32_t emit_wrs_helper(IvoryJitBuf *b) {
    jb_align16(b);
    uint32_t entry = b->pos;
    JbFixList bails = { {0}, 0U, false };

    emit_wrs_body(b, &bails);
    jb_clc(b);
    jit_ret(b);

    jbf_patch_all(b, &bails, b->pos);
    jb_stc(b);
    jit_ret(b);

    return entry;
}

/*
 * Emit internal RESOLVE_DATA_WRITE_RAM_SLOT + store + MARK_RAM_DIRTY_PMA subroutine.
 * Mirrors Table-13 IVORY_MEM_DATA_WRITE (preserves existing cell's CDR code).
 *   IN : %eax = vma (virtual, non-physical), %r10 = val_word (40-bit)
 *   OUT: CF=0 on success (RAM/exp written & dirty bitmap set); CF=1 on bailout
 *   PRESERVES: %r8, %r11. CLOBBERS: %rax, %rcx, %rdx, %rsi, %rdi, %r9, %r10.
 */
static uint32_t emit_dws_helper(IvoryJitBuf *b) {
    jb_align16(b);
    uint32_t entry = b->pos;
    JbFixList bails = { {0}, 0U, false };
    JbFixList dones = { {0}, 0U, false };

    jit_mov_rm64(b, JREG_R9, JREG_RBX, CPU_OFF_MEM);

    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_sub_rm32(b, JREG_RCX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RCX, 128);
    jbf_add(&bails, jit_jcc_rel32_ph(b, JCC_B));

    jit_cmp_ri32(b, JREG_RAX, (int32_t)0xF8000000U);
    uint32_t j_z31 = jit_jcc_rel32_ph(b, JCC_AE);

    /* Zones 0..30: Map-Cache hit (fused 32-bit modified/write_protect/valid check) */
    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_shr_ri32(b, JREG_RCX, 8U);               /* vpn */
    jit_mov_rr32(b, JREG_RDI, JREG_RCX);
    jit_and_ri32(b, JREG_RDI, 1023);
    jit_lea_sib64(b, JREG_RDI, JREG_RDI, JREG_RDI, 1U, 0);
    jit_shl_ri64(b, JREG_RDI, 3U);
    jit_lea_sib64(b, JREG_RDI, JREG_R9, JREG_RDI, 0U, MEM_OFF_MAP_CACHE); /* mc */
    jit_cmp_rm32(b, JREG_RCX, JREG_RDI, MC_OFF_VPN);
    jbf_add(&bails, jit_jcc_rel32_ph(b, JCC_NE));
    jit_mov_rm32(b, JREG_RCX, JREG_RDI, MC_OFF_MODIFIED);
    jit_and_ri32(b, JREG_RCX, (int32_t)0xFF00FFFFU);
    jit_cmp_ri32(b, JREG_RCX, (int32_t)0x01000001U);
    jbf_add(&bails, jit_jcc_rel32_ph(b, JCC_NE));
    jit_mov_rm64(b, JREG_RDX, JREG_RDI, MC_OFF_HOST_PAGE);
    jit_test_rr64(b, JREG_RDX, JREG_RDX);
    jbf_add(&bails, jit_jcc_rel32_ph(b, JCC_E));

    /* Check ephemeral_group_bit(val) against mc->ephemeral_ref */
    jit_mov_rr64(b, JREG_RCX, JREG_R10);
    jit_shr_ri64(b, JREG_RCX, 32U);
    jit_and_ri32(b, JREG_RCX, 0x3F);
    jit_mov_ri64(b, JREG_RSI, ASM_POINTER_DTP_MASK);
    jit_bt_rr64(b, JREG_RSI, JREG_RCX);
    uint32_t j_eph_ok1 = jit_jcc_rel32_ph(b, JCC_AE); /* JNC */
    jit_mov_rr32(b, JREG_RCX, JREG_R10);
    jit_shr_ri32(b, JREG_RCX, 27U);
    jit_test_rr32(b, JREG_RCX, JREG_RCX);
    uint32_t j_eph_ok2 = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_rr32(b, JREG_RCX, JREG_R10);
    jit_shr_ri32(b, JREG_RCX, 24U);
    jit_and_ri32(b, JREG_RCX, 3);
    jit_movzx_rm8(b, JREG_RSI, JREG_RDI, MC_OFF_EPH_REF);
    jit_bt_rr32(b, JREG_RSI, JREG_RCX);
    jbf_add(&bails, jit_jcc_rel32_ph(b, JCC_AE)); /* JNC -> bail */

    jit_patch_rel32(b, j_eph_ok1, b->pos);
    jit_patch_rel32(b, j_eph_ok2, b->pos);
    jit_and_ri32(b, JREG_RAX, 0xFF);
    jit_lea_sib64(b, JREG_RDX, JREG_RDX, JREG_RAX, 3U, 0); /* host_slot */
    jit_mov_rm32(b, JREG_RSI, JREG_RDI, MC_OFF_PPN);
    jit_shl_ri32(b, JREG_RSI, 8U);
    jit_or_rr32(b, JREG_RSI, JREG_RAX);          /* %esi = pma */
    uint32_t j_chk_ex = jit_jmp_rel32_ph(b);

    /* Zone 31 RAM */
    jit_patch_rel32(b, j_z31, b->pos);
    jit_mov_rr32(b, JREG_RSI, JREG_RAX);
    jit_and_ri32(b, JREG_RSI, 0x07FFFFFF);       /* pma */
    jit_cmp_rm32(b, JREG_RSI, JREG_R9, MEM_OFF_RAM_WORDS);
    jbf_add(&bails, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rm64(b, JREG_RDX, JREG_R9, MEM_OFF_RAM);
    jit_test_rr64(b, JREG_RDX, JREG_RDX);
    jbf_add(&bails, jit_jcc_rel32_ph(b, JCC_E));
    jit_lea_sib64(b, JREG_RDX, JREG_RDX, JREG_RSI, 3U, 0);

    /* Check existing DTP & merge CDR code */
    jit_patch_rel32(b, j_chk_ex, b->pos);
    jit_mov_rm64(b, JREG_RAX, JREG_RDX, 0);      /* existing */
    jit_mov_rr64(b, JREG_RCX, JREG_RAX);
    jit_shr_ri64(b, JREG_RCX, 32U);
    jit_and_ri32(b, JREG_RCX, 0x3F);
    jit_mov_ri64(b, JREG_RDI, UINT64_C(0x00000020000000FE)); /* MON_FWD..ELEM_FWD | GC_FWD */
    jit_bt_rr64(b, JREG_RDI, JREG_RCX);
    jbf_add(&bails, jit_jcc_rel32_ph(b, JCC_B)); /* JC -> bail */

    jit_mov_ri64(b, JREG_RCX, ASM_CDR_JUMP_HI);
    jit_and_rr64(b, JREG_RAX, JREG_RCX);
    jit_mov_ri64(b, JREG_RCX, ASM_WORD_NO_CDR_MASK);
    jit_and_rr64(b, JREG_R10, JREG_RCX);
    jit_or_rr64(b, JREG_R10, JREG_RAX);

    /* PRECHECK_DCACHE_PPN_NO_HIT (%r9 = mem, %esi = pma) */
    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_shr_ri32(b, JREG_RAX, 8U);               /* ppn */
    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_shr_ri32(b, JREG_RCX, 9U);
    jit_xor_rr32(b, JREG_RCX, JREG_RAX);
    jit_mov_rr32(b, JREG_RDI, JREG_RAX);
    jit_shr_ri32(b, JREG_RDI, 18U);
    jit_xor_rr32(b, JREG_RCX, JREG_RDI);
    jit_and_ri32(b, JREG_RCX, DCACHE_SETS_MASK);
    jit_mov_rm64(b, JREG_RDI, JREG_R9, MEM_OFF_DCACHE);
    jit_shl_ri64(b, JREG_RCX, 4U);
    jit_add_rr64(b, JREG_RDI, JREG_RCX);
    for (int32_t w = 0; w < 4; w++) {
        jit_mov_rm32(b, JREG_RCX, JREG_RDI, w * 4);
        jit_and_ri32(b, JREG_RCX, (int32_t)(~DCACHE_TT_FLAG));
        jit_cmp_rr32(b, JREG_RCX, JREG_RAX);
        jbf_add(&bails, jit_jcc_rel32_ph(b, JCC_E));
    }

    /* Commit write to RAM & mark dirty bitmap */
    jit_mov_mr64(b, JREG_RDX, 0, JREG_R10);

    jit_cmp_rm32(b, JREG_RSI, JREG_R9, MEM_OFF_RAM_WORDS);
    uint32_t j_mrd_exp = jit_jcc_rel32_ph(b, JCC_AE);
    jit_mov_rm64(b, JREG_RDI, JREG_R9, MEM_OFF_RAM_DIRTY_BM);
    jit_test_rr64(b, JREG_RDI, JREG_RDI);
    jbf_add(&dones, jit_jcc_rel32_ph(b, JCC_E));
    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_shr_ri32(b, JREG_RAX, 8U);
    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_shr_ri32(b, JREG_RCX, 6U);
    jit_cmp_rm32(b, JREG_RCX, JREG_R9, MEM_OFF_RAM_DIRTY_WORDS);
    jbf_add(&dones, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_ri32(b, JREG_RSI, 1U);
    jb_shlx64(b, JREG_RSI, JREG_RSI, JREG_RAX);
    jb_or_mr64_sib(b, JREG_RDI, JREG_RCX, 3U, 0, JREG_RSI);
    jbf_add(&dones, jit_jmp_rel32_ph(b));

    jit_patch_rel32(b, j_mrd_exp, b->pos);
    jit_mov_rm64(b, JREG_RDI, JREG_R9, MEM_OFF_BANKS);
    jit_test_rr64(b, JREG_RDI, JREG_RDI);
    jbf_add(&dones, jit_jcc_rel32_ph(b, JCC_E));
    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_shr_ri32(b, JREG_RAX, 28U);
    jit_shl_ri64(b, JREG_RAX, 5U);
    jit_add_rr64(b, JREG_RDI, JREG_RAX);
    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_and_ri32(b, JREG_RAX, 0x0FFFFFFF);
    jit_cmp_rm32(b, JREG_RAX, JREG_RDI, BANK_OFF_WORD_COUNT);
    jbf_add(&dones, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rm64(b, JREG_RCX, JREG_RDI, BANK_OFF_DIRTY_BM);
    jit_test_rr64(b, JREG_RCX, JREG_RCX);
    jbf_add(&dones, jit_jcc_rel32_ph(b, JCC_E));
    jit_shr_ri32(b, JREG_RAX, 8U);
    jit_mov_rr32(b, JREG_RSI, JREG_RAX);
    jit_shr_ri32(b, JREG_RSI, 6U);
    jit_cmp_rm32(b, JREG_RSI, JREG_RDI, BANK_OFF_DIRTY_WORDS);
    jbf_add(&dones, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_ri32(b, JREG_RDI, 1U);
    jb_shlx64(b, JREG_RDI, JREG_RDI, JREG_RAX);
    jb_or_mr64_sib(b, JREG_RCX, JREG_RSI, 3U, 0, JREG_RDI);

    jbf_patch_all(b, &dones, b->pos);
    jb_clc(b);
    jit_ret(b);

    jbf_patch_all(b, &bails, b->pos);
    jb_stc(b);
    jit_ret(b);

    return entry;
}

/*
 * stub_car (CALL): %r10=arg_word, %r11d=is_sp_pop (0|1), %r8d=bail_info
 * Preserves %r8. Atomic bailout via off_call_bail.
 */
static uint32_t emit_stub_car(IvoryJitBuf *b, uint32_t off_rdf_helper, uint32_t off_call_bail) {
    jb_align16(b);
    uint32_t entry = b->pos;
    JbFixList lb = { {0}, 0U, false };

    /* Pre-check push bounds when !is_sp_pop so memory_data is never mutated on spill */
    jit_test_rr32(b, JREG_R11, JREG_R11);
    uint32_t j_sp_pop = jit_jcc_rel32_ph(b, JCC_NE);
    jit_lea_disp32(b, JREG_RCX, JREG_R13, 1);
    jit_mov_rr32(b, JREG_RAX, JREG_RCX);
    jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RAX, 112);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_xor_rm32(b, JREG_RCX, JREG_RBX, CPU_OFF_SC_OVERFLOW);
    jit_test_ri32(b, JREG_RCX, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));

    jit_patch_rel32(b, j_sp_pop, b->pos);
    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_NIL);
    uint32_t j_nil = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_LIST);
    uint32_t j_read = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_LOCATIVE);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

    jit_patch_rel32(b, j_read, b->pos);
    jit_mov_rr32(b, JREG_R9, JREG_R10);
    uint32_t c_rdf = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_rdf, off_rdf_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));    /* JC -> bail */
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_MEMORY_DATA, JREG_R10);
    jit_mov_ri64(b, JREG_RAX, ASM_WORD_NO_CDR_MASK);
    jit_and_rr64(b, JREG_R10, JREG_RAX);
    uint32_t j_commit = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_nil, b->pos);
    jit_mov_ri64(b, JREG_R10, ASM_WORD_NIL);

    jit_patch_rel32(b, j_commit, b->pos);
    jit_test_rr32(b, JREG_R11, JREG_R11);
    uint32_t j_repl = jit_jcc_rel32_ph(b, JCC_NE);
    jit_add_ri32(b, JREG_R13, 1);
    jit_patch_rel32(b, j_repl, b->pos);
    jit_mov_rr64(b, JREG_R12, JREG_R10);
    jit_mov_rr32(b, JREG_RAX, JREG_R13);
    jit_and_ri32(b, JREG_RAX, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
    jit_ret(b);

    jbf_patch_all(b, &lb, off_call_bail);
    return entry;
}

/*
 * stub_cdr (CALL): %r10=arg_word, %r11d=is_sp_pop (0|1), %r8d=bail_info
 * Preserves %r8. Atomic bailout via off_call_bail.
 */
static uint32_t emit_stub_cdr(IvoryJitBuf *b, uint32_t off_rdf_helper, uint32_t off_call_bail) {
    jb_align16(b);
    uint32_t entry = b->pos;
    JbFixList lb = { {0}, 0U, false };

    jit_test_rr32(b, JREG_R11, JREG_R11);
    uint32_t j_sp_pop = jit_jcc_rel32_ph(b, JCC_NE);
    jit_lea_disp32(b, JREG_RCX, JREG_R13, 1);
    jit_mov_rr32(b, JREG_RAX, JREG_RCX);
    jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RAX, 112);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_xor_rm32(b, JREG_RCX, JREG_RBX, CPU_OFF_SC_OVERFLOW);
    jit_test_ri32(b, JREG_RCX, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));

    jit_patch_rel32(b, j_sp_pop, b->pos);
    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_NIL);
    uint32_t j_nil = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_LOCATIVE);
    uint32_t j_loc = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_LIST);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

    /* DTP_LIST: save cell_vma in %esi (preserved by rdf_helper) */
    jit_mov_rr32(b, JREG_RSI, JREG_R10);
    jit_mov_rr32(b, JREG_R9, JREG_R10);
    uint32_t c_rdf1 = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_rdf1, off_rdf_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 38U);
    jit_and_ri32(b, JREG_RAX, 3);                /* cdr_code */
    jit_test_rr32(b, JREG_RAX, JREG_RAX);        /* IVORY_CDR_NEXT (0) */
    uint32_t j_cnext = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RAX, 1);                /* IVORY_CDR_NIL (1) */
    uint32_t j_cnil = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RAX, 2);                /* IVORY_CDR_NORMAL (2) */
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));   /* CDR_JUMP -> bail untouched */

    /* CDR_NORMAL: DATA_READ(vma + 1) */
    jit_lea_disp32(b, JREG_R9, JREG_RSI, 1);
    uint32_t c_rdf2 = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_rdf2, off_rdf_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_MEMORY_DATA, JREG_R10);
    jit_mov_ri64(b, JREG_RAX, ASM_WORD_NO_CDR_MASK);
    jit_and_rr64(b, JREG_R10, JREG_RAX);
    uint32_t j_done1 = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_cnext, b->pos);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_MEMORY_DATA, JREG_R10);
    jit_lea_disp32(b, JREG_R10, JREG_RSI, 1);    /* zero-extended vma + 1 */
    jit_mov_ri64(b, JREG_RAX, ASM_TAG_LIST_HI);
    jit_or_rr64(b, JREG_R10, JREG_RAX);
    uint32_t j_done2 = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_cnil, b->pos);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_MEMORY_DATA, JREG_R10);
    jit_mov_ri64(b, JREG_R10, ASM_WORD_NIL);
    uint32_t j_done3 = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_loc, b->pos);
    jit_mov_rr32(b, JREG_R9, JREG_R10);
    uint32_t c_rdf3 = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_rdf3, off_rdf_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_MEMORY_DATA, JREG_R10);
    jit_mov_ri64(b, JREG_RAX, ASM_WORD_NO_CDR_MASK);
    jit_and_rr64(b, JREG_R10, JREG_RAX);
    uint32_t j_done4 = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_nil, b->pos);
    jit_mov_ri64(b, JREG_R10, ASM_WORD_NIL);

    jit_patch_rel32(b, j_done1, b->pos);
    jit_patch_rel32(b, j_done2, b->pos);
    jit_patch_rel32(b, j_done3, b->pos);
    jit_patch_rel32(b, j_done4, b->pos);
    jit_test_rr32(b, JREG_R11, JREG_R11);
    uint32_t j_repl = jit_jcc_rel32_ph(b, JCC_NE);
    jit_add_ri32(b, JREG_R13, 1);
    jit_patch_rel32(b, j_repl, b->pos);
    jit_mov_rr64(b, JREG_R12, JREG_R10);
    jit_mov_rr32(b, JREG_RAX, JREG_R13);
    jit_and_ri32(b, JREG_RAX, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
    jit_ret(b);

    jbf_patch_all(b, &lb, off_call_bail);
    return entry;
}

/*
 * stub_memory_read (CALL): %esi=imm10, %r8d=bail_info (addr in TOS %r12)
 * Handles all Table-13 cycles + physical addresses + fixnum_only + set_cdr_next.
 */
static uint32_t emit_stub_memory_read(IvoryJitBuf *b, uint32_t off_call_bail) {
    jb_align16(b);
    uint32_t entry = b->pos;
    JbFixList lb = { {0}, 0U, false };

    jit_lea_disp32(b, JREG_RCX, JREG_R13, -1);
    jit_sub_rm32(b, JREG_RCX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RCX, 111);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rr32(b, JREG_RAX, JREG_R13);
    jit_xor_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_OVERFLOW);
    jit_test_ri32(b, JREG_RAX, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));

    jit_and_ri32(b, JREG_RSI, 0x3FF);
    jit_mov_rr32(b, JREG_RDI, JREG_RSI);
    jit_shr_ri32(b, JREG_RDI, 6U);               /* cycle */
    jit_mov_rr64(b, JREG_R9, JREG_R12);          /* addr word */
    emit_rcf_body(b, &lb);

    jit_test_ri32(b, JREG_RSI, 32U);             /* fixnum_only? */
    uint32_t j_nf = jit_jcc_rel32_ph(b, JCC_E);
    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_FIXNUM);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

    jit_patch_rel32(b, j_nf, b->pos);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_MEMORY_DATA, JREG_R10);
    jit_test_ri32(b, JREG_RSI, 16U);             /* set_cdr_next? */
    uint32_t j_nc = jit_jcc_rel32_ph(b, JCC_E);
    jit_mov_ri64(b, JREG_RAX, ASM_WORD_NO_CDR_MASK);
    jit_and_rr64(b, JREG_R10, JREG_RAX);

    jit_patch_rel32(b, j_nc, b->pos);
    jit_mov_rr64(b, JREG_R12, JREG_R10);
    jit_mov_rr32(b, JREG_RAX, JREG_R13);
    jit_and_ri32(b, JREG_RAX, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
    jit_ret(b);

    jbf_patch_all(b, &lb, off_call_bail);
    return entry;
}

/*
 * stub_fast_aref_1 (CALL): %eax=ea (SC VMA of ctrl), %r8d=bail_info (index in %r12)
 */
static uint32_t emit_stub_fast_aref_1(IvoryJitBuf *b, uint32_t off_rdf_helper,
                                      uint32_t off_call_bail) {
    jb_align16(b);
    uint32_t entry = b->pos;
    JbFixList lb = { {0}, 0U, false };

    jit_lea_disp32(b, JREG_RCX, JREG_R13, -1);
    jit_sub_rm32(b, JREG_RCX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RCX, 111);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rr32(b, JREG_RCX, JREG_R13);
    jit_xor_rm32(b, JREG_RCX, JREG_RBX, CPU_OFF_SC_OVERFLOW);
    jit_test_ri32(b, JREG_RCX, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));

    /* Verify ea and ea+2 are both inside stack cache */
    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_sub_rm32(b, JREG_RCX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RCX, 128);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_lea_disp32(b, JREG_RCX, JREG_RAX, 2);
    jit_sub_rm32(b, JREG_RCX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RCX, 128);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));

    jit_mov_rr32(b, JREG_RDI, JREG_RAX);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_rm64_sib(b, JREG_R9, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE);  /* ctrl */
    jit_lea_disp32(b, JREG_RDI, JREG_RAX, 1);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_rm64_sib(b, JREG_R10, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE); /* base */
    jit_lea_disp32(b, JREG_RDI, JREG_RAX, 2);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_rm64_sib(b, JREG_R11, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE); /* len */

    /* Validate ctrl (FIXNUM + event_count), index (FIXNUM), len (FIXNUM, idx < len), base (!PHYS) */
    jit_mov_rr64(b, JREG_RAX, JREG_R9);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_FIXNUM);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
    jit_mov_rr32(b, JREG_RAX, JREG_R9);
    jit_xor_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SCRATCHPAD + 8);
    jit_test_ri32(b, JREG_RAX, 0x003FFFFFU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

    jit_mov_rr64(b, JREG_RAX, JREG_R12);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_FIXNUM);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

    jit_mov_rr64(b, JREG_RAX, JREG_R11);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_FIXNUM);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
    jit_cmp_rr32(b, JREG_R12, JREG_R11);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));

    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_PHYS_ADDR);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));

    /* Extract packing, byte_offset, elt_type from ctrl (%r9d) */
    jit_mov_rr32(b, JREG_RCX, JREG_R9);
    jit_shr_ri32(b, JREG_RCX, 27U);
    jit_and_ri32(b, JREG_RCX, 7);                /* packing */
    jit_cmp_ri32(b, JREG_RCX, 5);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_A));
    jit_mov_rr32(b, JREG_RSI, JREG_R9);
    jit_shr_ri32(b, JREG_RSI, 22U);
    jit_and_ri32(b, JREG_RSI, 31);               /* byte_offset */
    jit_add_rr32(b, JREG_RSI, JREG_R12);         /* eff_idx (preserved by rcf_helper) */
    jit_mov_rr32(b, JREG_RDX, JREG_R9);
    jit_shr_ri32(b, JREG_RDX, 30U);              /* elt_type */
    jit_mov_mr32(b, JREG_RSP, 16, JREG_RDX);
    jit_mov_mr32(b, JREG_RSP, 20, JREG_RCX);

    jit_shrx32(b, JREG_R9, JREG_RSI, JREG_RCX);
    jit_add_rr32(b, JREG_R9, JREG_R10);          /* word_vma */
    uint32_t c_rdf = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_rdf, off_rdf_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));

    jit_mov_mr64(b, JREG_RSP, 8, JREG_R10);      /* tentative memory_data */
    jit_mov_rm32(b, JREG_RDX, JREG_RSP, 16);     /* elt_type */
    jit_mov_rm32(b, JREG_RCX, JREG_RSP, 20);     /* packing */
    jit_cmp_ri32(b, JREG_RDX, 3);                /* OBJECT? */
    uint32_t j_packed = jit_jcc_rel32_ph(b, JCC_NE);
    jit_test_rr32(b, JREG_RCX, JREG_RCX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_MEMORY_DATA, JREG_R10);
    jit_mov_ri64(b, JREG_RAX, ASM_WORD_NO_CDR_MASK);
    jit_and_rr64(b, JREG_R10, JREG_RAX);
    jit_mov_rr64(b, JREG_R12, JREG_R10);
    uint32_t j_wt1 = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_packed, b->pos);
    jit_test_rr32(b, JREG_RCX, JREG_RCX);
    uint32_t j_p0 = jit_jcc_rel32_ph(b, JCC_E);
    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_FIXNUM);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

    jit_patch_rel32(b, j_p0, b->pos);
    jit_mov_rm64(b, JREG_RAX, JREG_RSP, 8);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_MEMORY_DATA, JREG_RAX);
    jit_bzhi32(b, JREG_RDI, JREG_RSI, JREG_RCX);
    jit_mov_ri32(b, JREG_RAX, 5U);
    jit_sub_rr32(b, JREG_RAX, JREG_RCX);
    jit_shlx32(b, JREG_RDI, JREG_RDI, JREG_RAX);
    jit_shrx32(b, JREG_R10, JREG_R10, JREG_RDI);
    jit_mov_ri32(b, JREG_RAX, 32U);
    jit_shrx32(b, JREG_RAX, JREG_RAX, JREG_RCX);
    jit_bzhi32(b, JREG_R10, JREG_R10, JREG_RAX);

    jit_test_rr32(b, JREG_RDX, JREG_RDX);
    uint32_t j_efix = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RDX, 1);
    uint32_t j_echr = jit_jcc_rel32_ph(b, JCC_E);
    /* BOOLEAN (2) */
    jit_mov_ri64(b, JREG_R12, ASM_WORD_NIL);
    jit_mov_ri64(b, JREG_RAX, ASM_WORD_T);
    jit_test_rr32(b, JREG_R10, JREG_R10);
    jit_cmov_rr64(b, JCC_NE, JREG_R12, JREG_RAX);
    uint32_t j_wt2 = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_efix, b->pos);
    jit_mov_ri64(b, JREG_RAX, ASM_TAG_FIXNUM_HI);
    jit_or_rr64(b, JREG_R10, JREG_RAX);
    jit_mov_rr64(b, JREG_R12, JREG_R10);
    uint32_t j_wt3 = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_echr, b->pos);
    jit_mov_ri64(b, JREG_RAX, ASM_TAG_CHAR_HI);
    jit_or_rr64(b, JREG_R10, JREG_RAX);
    jit_mov_rr64(b, JREG_R12, JREG_R10);

    jit_patch_rel32(b, j_wt1, b->pos);
    jit_patch_rel32(b, j_wt2, b->pos);
    jit_patch_rel32(b, j_wt3, b->pos);
    jit_mov_rr32(b, JREG_RAX, JREG_R13);
    jit_and_ri32(b, JREG_RAX, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
    jit_ret(b);

    jbf_patch_all(b, &lb, off_call_bail);
    return entry;
}

/*
 * stub_fw_call_indirect (CALL): %eax=target_vma, %r8d=bail_info
 */
static uint32_t emit_stub_fw_call_indirect(IvoryJitBuf *b, uint32_t off_rdf_helper,
                                           uint32_t off_call_bail) {
    jb_align16(b);
    uint32_t entry = b->pos;
    JbFixList lb = { {0}, 0U, false };

    jit_mov_rr32(b, JREG_R9, JREG_RAX);
    uint32_t c_rdf1 = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_rdf1, off_rdf_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    jit_mov_mr64(b, JREG_RSP, 8, JREG_R10);      /* tentative memory_data */

    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_COMPILED_FN);
    uint32_t j_me1 = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_EVEN_PC);
    uint32_t j_cc1 = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_ODD_PC);
    uint32_t j_cc2 = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_SYMBOL);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

    /* 1-hop DTP_SYMBOL: read [symbol_vma + 2] */
    jit_lea_disp32(b, JREG_R9, JREG_R10, 2);
    uint32_t c_rdf2 = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_rdf2, off_rdf_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    jit_mov_mr64(b, JREG_RSP, 8, JREG_R10);

    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_COMPILED_FN);
    uint32_t j_me2 = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_EVEN_PC);
    uint32_t j_cc3 = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_ODD_PC);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

    jit_patch_rel32(b, j_cc1, b->pos);
    jit_patch_rel32(b, j_cc2, b->pos);
    jit_patch_rel32(b, j_cc3, b->pos);
    jit_mov_ri64(b, JREG_RAX, ASM_WORD_NO_CDR_MASK);
    jit_and_rr64(b, JREG_R10, JREG_RAX);
    uint32_t j_com = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_me1, b->pos);
    jit_patch_rel32(b, j_me2, b->pos);
    jit_mov_rr32(b, JREG_R10, JREG_R10);
    jit_mov_ri64(b, JREG_RAX, ASM_TAG_EVEN_PC_HI);
    jit_or_rr64(b, JREG_R10, JREG_RAX);

    /* Pre-check 2-word push (sp+1, sp+2) */
    jit_patch_rel32(b, j_com, b->pos);
    jit_lea_disp32(b, JREG_RCX, JREG_R13, 1);    /* sp1 */
    jit_lea_disp32(b, JREG_RDX, JREG_R13, 2);    /* sp2 */
    jit_mov_rr32(b, JREG_RAX, JREG_RDX);
    jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RAX, 112);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rm32(b, JREG_R9, JREG_RBX, CPU_OFF_SC_OVERFLOW);
    jit_mov_rr32(b, JREG_RAX, JREG_RCX);
    jit_xor_rr32(b, JREG_RAX, JREG_R9);
    jit_test_ri32(b, JREG_RAX, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
    jit_mov_rr32(b, JREG_RAX, JREG_RDX);
    jit_xor_rr32(b, JREG_RAX, JREG_R9);
    jit_test_ri32(b, JREG_RAX, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));

    /* Commit atomically! */
    jit_mov_rm64(b, JREG_RAX, JREG_RSP, 8);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_MEMORY_DATA, JREG_RAX);

    jit_mov_rm64(b, JREG_RAX, JREG_RBX, CPU_OFF_CONT);
    jit_mov_ri64(b, JREG_R9, ASM_WORD_NO_CDR_MASK);
    jit_and_rr64(b, JREG_RAX, JREG_R9);
    jit_mov_ri64(b, JREG_R9, ASM_CDR_JUMP_HI);
    jit_or_rr64(b, JREG_RAX, JREG_R9);
    jit_and_ri32(b, JREG_RCX, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE, JREG_RAX);

    jit_mov_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_CR);
    jit_mov_ri64(b, JREG_R9, ASM_CDR_JUMP_HI | ASM_TAG_FIXNUM_HI);
    jit_or_rr64(b, JREG_RAX, JREG_R9);
    jit_mov_rr32(b, JREG_R13, JREG_RDX);
    jit_and_ri32(b, JREG_RDX, 127);
    jit_mov_rr64(b, JREG_R12, JREG_RAX);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RDX, 3U, CPU_OFF_STACK_CACHE, JREG_R12);

    jit_mov_rm32(b, JREG_RCX, JREG_RBX, CPU_OFF_CR);
    jit_and_ri32(b, JREG_RCX, (int32_t)(~0x00000100U));
    jit_or_ri32(b, JREG_RCX, 0x00400000);
    jit_mov_mr32(b, JREG_RBX, CPU_OFF_CR, JREG_RCX);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_CONT, JREG_R10);
    jit_ret(b);

    jbf_patch_all(b, &lb, off_call_bail);
    return entry;
}

/*
 * stub_start_call (CALL): %r10=callable_word, %r11d=is_sp_pop (0|1), %r8d=bail_info
 * Mirrors .L_op_start_call (COMPILED_FN, EVEN/ODD_PC, 1-hop SYMBOL, LEXICAL_CLOSURE,
 * GENERIC_FN, INSTANCE). Preserves %r8!
 */
static uint32_t emit_stub_start_call(IvoryJitBuf *b, uint32_t off_rdf_helper,
                                     uint32_t off_call_bail) {
    jb_align16(b);
    uint32_t entry = b->pos;
    JbFixList lb = { {0}, 0U, false };

    jit_mov_rm64(b, JREG_RAX, JREG_RBX, CPU_OFF_MEMORY_DATA);
    jit_mov_mr64(b, JREG_RSP, 8, JREG_RAX);      /* tentative memory_data */
    jit_mov_ri32(b, JREG_RSI, 0U);               /* has_extra = 0 */

    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_COMPILED_FN);
    uint32_t j_me1 = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_EVEN_PC);
    uint32_t j_cc1 = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_ODD_PC);
    uint32_t j_cc2 = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_SYMBOL);
    uint32_t j_sym = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_LEXICAL_CLOS);
    uint32_t j_clos1 = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_GENERIC_FN);
    uint32_t j_gen = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_INSTANCE);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

    /* DTP_INSTANCE */
    jit_mov_ri64(b, JREG_RAX, ASM_WORD_NO_CDR_MASK);
    jit_mov_rr64(b, JREG_RDI, JREG_R10);
    jit_and_rr64(b, JREG_RDI, JREG_RAX);
    jit_mov_ri32(b, JREG_RSI, 1U);
    jit_mov_ri64(b, JREG_R10, ASM_TAG_EVEN_PC_HI | ASM_MESSAGE_DISPATCH_VMA);
    uint32_t j_com1 = jit_jmp_rel32_ph(b);

    /* DTP_GENERIC_FN */
    jit_patch_rel32(b, j_gen, b->pos);
    jit_mov_ri64(b, JREG_RAX, ASM_WORD_NO_CDR_MASK);
    jit_mov_rr64(b, JREG_RDI, JREG_R10);
    jit_and_rr64(b, JREG_RDI, JREG_RAX);
    jit_mov_ri32(b, JREG_RSI, 1U);
    jit_mov_ri64(b, JREG_R10, ASM_TAG_EVEN_PC_HI | ASM_GENERIC_DISPATCH_VMA);
    uint32_t j_com2 = jit_jmp_rel32_ph(b);

    /* DTP_SYMBOL (1-hop function cell at symbol_vma + 2) */
    jit_patch_rel32(b, j_sym, b->pos);
    jit_lea_disp32(b, JREG_R9, JREG_R10, 2);
    uint32_t c_rdf1 = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_rdf1, off_rdf_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    jit_mov_mr64(b, JREG_RSP, 8, JREG_R10);
    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_COMPILED_FN);
    uint32_t j_me2 = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_EVEN_PC);
    uint32_t j_cc3 = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_ODD_PC);
    uint32_t j_cc4 = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_LEXICAL_CLOS);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

    /* DTP_LEXICAL_CLOSURE: [clos]=env, [clos+1]=inner_fn */
    jit_patch_rel32(b, j_clos1, b->pos);
    jit_mov_mr32(b, JREG_RSP, 16, JREG_R10);     /* clos_vma */
    jit_mov_rr32(b, JREG_R9, JREG_R10);
    uint32_t c_rdf2 = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_rdf2, off_rdf_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    jit_mov_ri64(b, JREG_RAX, ASM_WORD_NO_CDR_MASK);
    jit_and_rr64(b, JREG_R10, JREG_RAX);
    jit_mov_mr64(b, JREG_RSP, 24, JREG_R10);     /* extra_word = env (CDR=0) */
    jit_mov_rm32(b, JREG_R9, JREG_RSP, 16);
    jit_add_ri32(b, JREG_R9, 1);
    uint32_t c_rdf3 = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_rdf3, off_rdf_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    jit_mov_mr64(b, JREG_RSP, 8, JREG_R10);
    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_COMPILED_FN);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
    jit_mov_rm64(b, JREG_RDI, JREG_RSP, 24);
    jit_mov_ri32(b, JREG_RSI, 1U);

    jit_patch_rel32(b, j_me1, b->pos);
    jit_patch_rel32(b, j_me2, b->pos);
    jit_mov_rr32(b, JREG_R10, JREG_R10);
    jit_mov_ri64(b, JREG_RAX, ASM_TAG_EVEN_PC_HI);
    jit_or_rr64(b, JREG_R10, JREG_RAX);
    uint32_t j_com3 = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_cc1, b->pos);
    jit_patch_rel32(b, j_cc2, b->pos);
    jit_patch_rel32(b, j_cc3, b->pos);
    jit_patch_rel32(b, j_cc4, b->pos);
    jit_mov_ri64(b, JREG_RAX, ASM_WORD_NO_CDR_MASK);
    jit_and_rr64(b, JREG_R10, JREG_RAX);

    /* Pre-check 2-word (or 3-word) push from s0 = cur_sp - is_sp_pop (%r11d) */
    jit_patch_rel32(b, j_com1, b->pos);
    jit_patch_rel32(b, j_com2, b->pos);
    jit_patch_rel32(b, j_com3, b->pos);
    jit_mov_rr32(b, JREG_RAX, JREG_R13);
    jit_sub_rr32(b, JREG_RAX, JREG_R11);         /* s0 */
    jit_lea_disp32(b, JREG_RCX, JREG_RAX, 1);    /* s1 */
    jit_lea_disp32(b, JREG_RDX, JREG_RAX, 2);    /* s2 */
    jit_lea_sib32(b, JREG_R11, JREG_RDX, JREG_RSI, 0U, 0); /* %r11d = s_last = s2 + has_extra */
    jit_mov_rr32(b, JREG_R9, JREG_R11);
    jit_sub_rm32(b, JREG_R9, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_R9, 112);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rm32(b, JREG_R9, JREG_RBX, CPU_OFF_SC_OVERFLOW);
    jit_mov_rr32(b, JREG_RAX, JREG_RCX);
    jit_xor_rr32(b, JREG_RAX, JREG_R9);
    jit_test_ri32(b, JREG_RAX, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
    jit_mov_rr32(b, JREG_RAX, JREG_RDX);
    jit_xor_rr32(b, JREG_RAX, JREG_R9);
    jit_test_ri32(b, JREG_RAX, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
    jit_test_rr32(b, JREG_RSI, JREG_RSI);
    uint32_t j_noex_chk = jit_jcc_rel32_ph(b, JCC_E);
    jit_mov_rr32(b, JREG_RAX, JREG_R11);
    jit_xor_rr32(b, JREG_RAX, JREG_R9);
    jit_test_ri32(b, JREG_RAX, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));

    /* Commit atomically! */
    jit_patch_rel32(b, j_noex_chk, b->pos);
    jit_mov_rm64(b, JREG_RAX, JREG_RSP, 8);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_MEMORY_DATA, JREG_RAX);

    jit_mov_rm64(b, JREG_RAX, JREG_RBX, CPU_OFF_CONT);
    jit_mov_ri64(b, JREG_R9, ASM_WORD_NO_CDR_MASK);
    jit_and_rr64(b, JREG_RAX, JREG_R9);
    jit_mov_ri64(b, JREG_R9, ASM_CDR_JUMP_HI);
    jit_or_rr64(b, JREG_RAX, JREG_R9);
    jit_and_ri32(b, JREG_RCX, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE, JREG_RAX);

    jit_mov_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_CR);
    jit_mov_ri64(b, JREG_R9, ASM_CDR_JUMP_HI | ASM_TAG_FIXNUM_HI);
    jit_or_rr64(b, JREG_RAX, JREG_R9);
    jit_mov_rr32(b, JREG_RCX, JREG_RDX);
    jit_and_ri32(b, JREG_RCX, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE, JREG_RAX);

    jit_mov_rr32(b, JREG_R13, JREG_R11);         /* SP = s_last */
    jit_test_rr32(b, JREG_RSI, JREG_RSI);
    uint32_t j_noex = jit_jcc_rel32_ph(b, JCC_E);
    jit_and_ri32(b, JREG_R11, 127);
    jit_mov_rr64(b, JREG_R12, JREG_RDI);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_R11, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
    jit_mov_rm32(b, JREG_RCX, JREG_RBX, CPU_OFF_CR);
    jit_or_ri32(b, JREG_RCX, 0x00400100);
    jit_mov_mr32(b, JREG_RBX, CPU_OFF_CR, JREG_RCX);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_CONT, JREG_R10);
    jit_ret(b);

    jit_patch_rel32(b, j_noex, b->pos);
    jit_mov_rr64(b, JREG_R12, JREG_RAX);
    jit_mov_rm32(b, JREG_RCX, JREG_RBX, CPU_OFF_CR);
    jit_and_ri32(b, JREG_RCX, (int32_t)(~0x00000100U));
    jit_or_ri32(b, JREG_RCX, 0x00400000);
    jit_mov_mr32(b, JREG_RBX, CPU_OFF_CR, JREG_RCX);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_CONT, JREG_R10);
    jit_ret(b);

    jbf_patch_all(b, &lb, off_call_bail);
    return entry;
}

/*
 * stub_rplaca (CALL): %r9=list/loc, %r10=new_car, %r11d=is_sp_pop, %r8d=bail_info
 */
static uint32_t emit_stub_rplaca(IvoryJitBuf *b, uint32_t off_dws_helper,
                                 uint32_t off_call_bail) {
    jb_align16(b);
    uint32_t entry = b->pos;
    JbFixList lb = { {0}, 0U, false };

    jit_lea_disp32(b, JREG_RAX, JREG_R11, 1);    /* pops = 1 or 2 */
    jit_mov_rr32(b, JREG_RCX, JREG_R13);
    jit_sub_rm32(b, JREG_RCX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_rr32(b, JREG_RCX, JREG_RAX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));

    jit_mov_rr64(b, JREG_RAX, JREG_R9);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_LIST);
    uint32_t j_ok = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_LOCATIVE);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

    jit_patch_rel32(b, j_ok, b->pos);
    jit_mov_rr32(b, JREG_RAX, JREG_R9);
    uint32_t c_dws = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_dws, off_dws_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));

    jit_lea_disp32(b, JREG_RAX, JREG_R11, 1);
    jit_sub_rr32(b, JREG_R13, JREG_RAX);
    jit_mov_rr32(b, JREG_RCX, JREG_R13);
    jit_and_ri32(b, JREG_RCX, 127);
    jit_mov_rm64_sib(b, JREG_R12, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE);
    jit_ret(b);

    jbf_patch_all(b, &lb, off_call_bail);
    return entry;
}

/*
 * stub_rplacd (CALL): %r9=list/loc, %r10=new_cdr, %r11d=is_sp_pop, %r8d=bail_info
 */
static uint32_t emit_stub_rplacd(IvoryJitBuf *b, uint32_t off_rcf_helper,
                                 uint32_t off_dws_helper, uint32_t off_call_bail) {
    jb_align16(b);
    uint32_t entry = b->pos;
    JbFixList lb = { {0}, 0U, false };

    jit_lea_disp32(b, JREG_RAX, JREG_R11, 1);
    jit_mov_rr32(b, JREG_RCX, JREG_R13);
    jit_sub_rm32(b, JREG_RCX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_rr32(b, JREG_RCX, JREG_RAX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));

    jit_mov_rr64(b, JREG_RAX, JREG_R9);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_LIST);
    uint32_t j_list = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_LOCATIVE);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

    /* DTP_LOCATIVE: DATA_WRITE at vma, memory_data unchanged */
    jit_mov_rr32(b, JREG_RAX, JREG_R9);
    uint32_t c_dws1 = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_dws1, off_dws_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    uint32_t j_pop = jit_jmp_rel32_ph(b);

    /* DTP_LIST: CDR_READ -> must be CDR_NORMAL (2) -> DATA_WRITE(vma+1) -> commit memory_data */
    jit_patch_rel32(b, j_list, b->pos);
    jit_mov_mr64(b, JREG_RSP, 8, JREG_R10);      /* new_cdr */
    jit_mov_mr32(b, JREG_RSP, 16, JREG_R9);      /* list_vma */
    jit_mov_ri32(b, JREG_RDI, 9U);               /* IVORY_MEM_CDR_READ */
    uint32_t c_rcf = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_rcf, off_rcf_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));

    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 38U);
    jit_and_ri32(b, JREG_RAX, 3);
    jit_cmp_ri32(b, JREG_RAX, 2);                /* IVORY_CDR_NORMAL */
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
    jit_mov_mr64(b, JREG_RSP, 24, JREG_R10);     /* cell for memory_data commit */

    jit_mov_rm32(b, JREG_RAX, JREG_RSP, 16);
    jit_add_ri32(b, JREG_RAX, 1);                /* vma + 1 */
    jit_mov_rm64(b, JREG_R10, JREG_RSP, 8);      /* new_cdr */
    uint32_t c_dws2 = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_dws2, off_dws_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    jit_mov_rm64(b, JREG_RAX, JREG_RSP, 24);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_MEMORY_DATA, JREG_RAX);

    jit_patch_rel32(b, j_pop, b->pos);
    jit_lea_disp32(b, JREG_RAX, JREG_R11, 1);
    jit_sub_rr32(b, JREG_R13, JREG_RAX);
    jit_mov_rr32(b, JREG_RCX, JREG_R13);
    jit_and_ri32(b, JREG_RCX, 127);
    jit_mov_rm64_sib(b, JREG_R12, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE);
    jit_ret(b);

    jbf_patch_all(b, &lb, off_call_bail);
    return entry;
}

/*
 * stub_rgetf (CALL): %r9=ind, %r10=plist, %r11d=is_sp_pop, %r8d=bail_info
 * Mirrors .L_op_rgetf atomically using rcf_helper (DATA_READ=0, CDR_READ=9).
 */
static uint32_t emit_stub_rgetf(IvoryJitBuf *b, uint32_t off_rdf_helper,
                                uint32_t off_rcf_helper, uint32_t off_call_bail) {
    jb_align16(b);
    uint32_t entry = b->pos;
    JbFixList lb = { {0}, 0U, false };

    /* Extended numeric indicator traps to C */
    jit_mov_rr64(b, JREG_RAX, JREG_R9);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_sub_ri32(b, JREG_RAX, ASM_DTP_DOUBLE_FLOAT);
    jit_cmp_ri32(b, JREG_RAX, 4);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_BE));

    /* Pre-check 2-word result push at p1 = cur_sp - is_sp_pop, p2 = p1 + 1 */
    jit_mov_rr32(b, JREG_RCX, JREG_R13);
    jit_sub_rr32(b, JREG_RCX, JREG_R11);         /* p1 */
    jit_lea_disp32(b, JREG_RDI, JREG_RCX, 1);    /* p2 */
    jit_mov_rr32(b, JREG_RAX, JREG_RDI);
    jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RAX, 112);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rm32(b, JREG_RDX, JREG_RBX, CPU_OFF_SC_OVERFLOW);
    jit_mov_rr32(b, JREG_RAX, JREG_RCX);
    jit_xor_rr32(b, JREG_RAX, JREG_RDX);
    jit_test_ri32(b, JREG_RAX, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
    jit_mov_rr32(b, JREG_RAX, JREG_RDI);
    jit_xor_rr32(b, JREG_RAX, JREG_RDX);
    jit_test_ri32(b, JREG_RAX, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));

    /* Fast exit for empty plist (DTP_NIL): memory_data unchanged */
    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_NIL);
    uint32_t j_walk = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_ri64(b, JREG_R12, ASM_WORD_NIL);
    jit_mov_rr32(b, JREG_R13, JREG_RDI);
    jit_and_ri32(b, JREG_RCX, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
    jit_ret(b);

    jit_patch_rel32(b, j_walk, b->pos);
    jit_mov_ri64(b, JREG_RAX, ASM_WORD_NO_CDR_MASK);
    jit_and_rr64(b, JREG_R9, JREG_RAX);
    jit_mov_mr64(b, JREG_RSP, 8, JREG_R9);       /* ind_w (CDR=0) */
    jit_mov_mi32(b, JREG_RSP, 24, 64U);          /* hop cap */

    uint32_t off_loop = b->pos;
    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_NIL);
    uint32_t j_nf1 = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_LIST);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
    jb_dec_m32(b, JREG_RSP, 24);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_S));

    /* Read key cell (DATA_READ = 0) */
    jit_mov_rr32(b, JREG_RSI, JREG_R10);         /* cell_vma */
    jit_mov_rr32(b, JREG_R9, JREG_R10);
    uint32_t c_rdf1 = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_rdf1, off_rdf_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    jit_mov_mr64(b, JREG_RSP, 16, JREG_R10);     /* last_mem_data */

    jit_mov_ri64(b, JREG_RDX, ASM_WORD_NO_CDR_MASK);
    jit_and_rr64(b, JREG_RDX, JREG_R10);         /* car_ind (CDR=0) */
    jit_shr_ri64(b, JREG_R10, 38U);
    jit_and_ri32(b, JREG_R10, 3);
    jit_test_rr32(b, JREG_R10, JREG_R10);
    uint32_t j_knext = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_R10, 1);
    uint32_t j_knil = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_R10, 2);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

    jit_lea_disp32(b, JREG_R9, JREG_RSI, 1);
    uint32_t c_rdf2 = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_rdf2, off_rdf_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    jit_mov_mr64(b, JREG_RSP, 16, JREG_R10);
    jit_mov_ri64(b, JREG_RAX, ASM_WORD_NO_CDR_MASK);
    jit_and_rr64(b, JREG_R10, JREG_RAX);
    uint32_t j_cmp1 = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_knext, b->pos);
    jit_lea_disp32(b, JREG_R10, JREG_RSI, 1);
    jit_mov_ri64(b, JREG_RAX, ASM_TAG_LIST_HI);
    jit_or_rr64(b, JREG_R10, JREG_RAX);
    uint32_t j_cmp2 = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_knil, b->pos);
    jit_mov_ri64(b, JREG_R10, ASM_WORD_NIL);

    jit_patch_rel32(b, j_cmp1, b->pos);
    jit_patch_rel32(b, j_cmp2, b->pos);
    jb_cmp_rm64(b, JREG_RDX, JREG_RSP, 8);
    uint32_t j_found = jit_jcc_rel32_ph(b, JCC_E);

    /* Mismatch: check tail is NIL or LIST, then CDR_READ past value cell */
    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_NIL);
    uint32_t j_nf2 = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_LIST);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

    jit_mov_rr32(b, JREG_RSI, JREG_R10);
    jit_mov_rr64(b, JREG_R9, JREG_R10);
    jit_mov_ri32(b, JREG_RDI, 9U);               /* IVORY_MEM_CDR_READ */
    uint32_t c_rcf3 = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_rcf3, off_rcf_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    jit_mov_mr64(b, JREG_RSP, 16, JREG_R10);

    jit_shr_ri64(b, JREG_R10, 38U);
    jit_and_ri32(b, JREG_R10, 3);
    jit_test_rr32(b, JREG_R10, JREG_R10);
    uint32_t j_vnext = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_R10, 1);
    uint32_t j_nf3 = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_R10, 2);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

    jit_lea_disp32(b, JREG_R9, JREG_RSI, 1);
    uint32_t c_rdf4 = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_rdf4, off_rdf_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    jit_mov_mr64(b, JREG_RSP, 16, JREG_R10);
    uint32_t j_back1 = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_back1, off_loop);

    jit_patch_rel32(b, j_vnext, b->pos);
    jit_lea_disp32(b, JREG_R10, JREG_RSI, 1);
    jit_mov_ri64(b, JREG_RAX, ASM_TAG_LIST_HI);
    jit_or_rr64(b, JREG_R10, JREG_RAX);
    uint32_t j_back2 = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_back2, off_loop);

    /* Found! Require tail (%r10, CDR=0) to be DTP_LIST */
    jit_patch_rel32(b, j_found, b->pos);
    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_LIST);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
    jit_mov_rr64(b, JREG_RDX, JREG_R10);         /* save tail (preserved by rdf_helper) */
    jit_mov_rr32(b, JREG_R9, JREG_R10);
    uint32_t c_rdf5 = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_rdf5, off_rdf_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));

    jit_mov_mr64(b, JREG_RBX, CPU_OFF_MEMORY_DATA, JREG_R10);
    jit_mov_ri64(b, JREG_RAX, ASM_WORD_NO_CDR_MASK);
    jit_and_rr64(b, JREG_R10, JREG_RAX);
    jit_mov_rr32(b, JREG_RCX, JREG_R13);
    jit_sub_rr32(b, JREG_RCX, JREG_R11);         /* p1 */
    jit_lea_disp32(b, JREG_R13, JREG_RCX, 1);    /* p2 */
    jit_and_ri32(b, JREG_RCX, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE, JREG_R10);
    jit_mov_rr64(b, JREG_R12, JREG_RDX);
    jit_mov_rr32(b, JREG_RDI, JREG_R13);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
    jit_ret(b);

    /* Not found */
    jit_patch_rel32(b, j_nf1, b->pos);
    jit_patch_rel32(b, j_nf2, b->pos);
    jit_patch_rel32(b, j_nf3, b->pos);
    jit_mov_rm64(b, JREG_RAX, JREG_RSP, 16);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_MEMORY_DATA, JREG_RAX);
    jit_mov_rr32(b, JREG_RCX, JREG_R13);
    jit_sub_rr32(b, JREG_RCX, JREG_R11);         /* p1 */
    jit_lea_disp32(b, JREG_R13, JREG_RCX, 1);    /* p2 */
    jit_mov_ri64(b, JREG_R12, ASM_WORD_NIL);
    jit_and_ri32(b, JREG_RCX, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
    jit_mov_rr32(b, JREG_RDI, JREG_R13);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
    jit_ret(b);

    jbf_patch_all(b, &lb, off_call_bail);
    return entry;
}

/*
 * stub_aset_1 (CALL): %r10=idx_word, %r11d=is_sp_pop (0|1), %r8d=bail_info
 * Reads array_w at cur_sp-is_sp_pop, val_w at cur_sp-is_sp_pop-1. Preserves %r8!
 */
static uint32_t emit_stub_aset_1(IvoryJitBuf *b, uint32_t off_rdf_helper,
                                 uint32_t off_rcf_helper, uint32_t off_dws_helper,
                                 uint32_t off_call_bail) {
    jb_align16(b);
    uint32_t entry = b->pos;
    JbFixList lb = { {0}, 0U, false };

    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_FIXNUM);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

    jit_mov_rr32(b, JREG_RAX, JREG_R13);
    jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RAX, 128);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_lea_disp32(b, JREG_RCX, JREG_R11, 2);    /* total pops = 2 or 3 */
    jit_cmp_rr32(b, JREG_RAX, JREG_RCX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));

    /* Load array_w (cur_sp - is_sp_pop) & val_w (cur_sp - is_sp_pop - 1) */
    jit_mov_rr32(b, JREG_RAX, JREG_R13);
    jit_sub_rr32(b, JREG_RAX, JREG_R11);
    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_and_ri32(b, JREG_RCX, 127);
    jit_mov_rm64_sib(b, JREG_R9, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE); /* array_w */
    jit_sub_ri32(b, JREG_RAX, 1);
    jit_and_ri32(b, JREG_RAX, 127);
    jit_mov_rm64_sib(b, JREG_RAX, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE);
    jit_mov_mr64(b, JREG_RSP, 24, JREG_RAX);     /* val_w */

    jit_mov_rr64(b, JREG_RAX, JREG_R9);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_ARRAY);
    uint32_t j_aok = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_STRING);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

    jit_patch_rel32(b, j_aok, b->pos);
    jit_mov_rr32(b, JREG_RSI, JREG_R10);         /* index (preserved by rcf_helper) */
    jit_mov_mr32(b, JREG_RSP, 20, JREG_R9);      /* hdr_vma */
    jit_mov_ri32(b, JREG_RDI, 6U);               /* IVORY_MEM_HEADER_READ */
    uint32_t c_rcf1 = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_rcf1, off_rcf_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));

    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_cmp_ri32(b, JREG_RAX, 0x43);             /* DTP_HEADER_I | ARRAY */
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
    jit_test_ri32(b, JREG_R10, 0x00800000U);     /* long_prefix_bit */
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
    jit_mov_rr32(b, JREG_RAX, JREG_R10);
    jit_and_ri32(b, JREG_RAX, 0x7FFF);
    jit_cmp_rr32(b, JREG_RSI, JREG_RAX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));

    jit_mov_rr32(b, JREG_RCX, JREG_R10);
    jit_shr_ri32(b, JREG_RCX, 27U);
    jit_and_ri32(b, JREG_RCX, 7);                /* packing */
    jit_cmp_ri32(b, JREG_RCX, 5);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_A));
    jit_mov_rr32(b, JREG_RDX, JREG_R10);
    jit_shr_ri32(b, JREG_RDX, 30U);              /* elt_type */
    jit_mov_mr64(b, JREG_RSP, 8, JREG_R10);      /* tentative memory_data = hdr */

    jit_shrx32(b, JREG_RAX, JREG_RSI, JREG_RCX);
    jit_add_rm32(b, JREG_RAX, JREG_RSP, 20);
    jit_add_ri32(b, JREG_RAX, 1);                /* word_vma */
    jit_mov_mr32(b, JREG_RSP, 16, JREG_RAX);

    jit_cmp_ri32(b, JREG_RDX, 3);                /* OBJECT? */
    uint32_t j_packed = jit_jcc_rel32_ph(b, JCC_NE);
    jit_test_rr32(b, JREG_RCX, JREG_RCX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
    jit_mov_rm64(b, JREG_R10, JREG_RSP, 24);     /* val_w */
    uint32_t c_dws1 = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_dws1, off_dws_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    uint32_t j_com1 = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_packed, b->pos);
    jit_mov_ri32(b, JREG_RAX, 32U);
    jit_shrx32(b, JREG_RAX, JREG_RAX, JREG_RCX); /* bits_per_elt */
    jit_mov_ri32(b, JREG_RDI, UINT32_MAX);
    jit_bzhi32(b, JREG_RDI, JREG_RDI, JREG_RAX); /* mask */
    jit_mov_rm64(b, JREG_R9, JREG_RSP, 24);      /* val_w */
    jit_mov_rr64(b, JREG_RAX, JREG_R9);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_test_rr32(b, JREG_RDX, JREG_RDX);
    uint32_t j_fix = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RDX, 1);
    uint32_t j_chr = jit_jcc_rel32_ph(b, JCC_E);
    /* BOOLEAN (2) */
    jit_mov_ri32(b, JREG_RDX, 0U);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_NIL);
    jb_setcc_r8(b, JCC_NE, JREG_RDX);
    uint32_t j_pay1 = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_fix, b->pos);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_FIXNUM);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
    jit_mov_rr32(b, JREG_RDX, JREG_R9);
    jit_and_rr32(b, JREG_RDX, JREG_RDI);
    uint32_t j_pay2 = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_chr, b->pos);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_CHARACTER);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
    jit_mov_rr32(b, JREG_RAX, JREG_RDI);
    jit_not_r32(b, JREG_RAX);
    jit_test_rr32(b, JREG_R9, JREG_RAX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
    jit_mov_rr32(b, JREG_RDX, JREG_R9);
    jit_and_rr32(b, JREG_RDX, JREG_RDI);

    jit_patch_rel32(b, j_pay1, b->pos);
    jit_patch_rel32(b, j_pay2, b->pos);
    jit_test_rr32(b, JREG_RCX, JREG_RCX);
    uint32_t j_rmw = jit_jcc_rel32_ph(b, JCC_NE);
    /* packing == 0: write DTP_FIXNUM | payload */
    jit_mov_ri64(b, JREG_R10, ASM_TAG_FIXNUM_HI);
    jit_or_rr64(b, JREG_R10, JREG_RDX);
    jit_mov_rm32(b, JREG_RAX, JREG_RSP, 16);
    uint32_t c_dws2 = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_dws2, off_dws_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    uint32_t j_com2 = jit_jmp_rel32_ph(b);

    /* packing > 0: RMW using %r9d (NEVER %r8d!) */
    jit_patch_rel32(b, j_rmw, b->pos);
    jit_bzhi32(b, JREG_R9, JREG_RSI, JREG_RCX);  /* sub_idx */
    jit_mov_ri32(b, JREG_RAX, 5U);
    jit_sub_rr32(b, JREG_RAX, JREG_RCX);
    jit_shlx32(b, JREG_R9, JREG_R9, JREG_RAX);   /* shift */
    jit_shlx32(b, JREG_RDI, JREG_RDI, JREG_R9);  /* shifted_mask */
    jit_shlx32(b, JREG_RDX, JREG_RDX, JREG_R9);  /* shifted_payload */
    jit_mov_mr32(b, JREG_RSP, 32, JREG_RDI);
    jit_mov_mr32(b, JREG_RSP, 36, JREG_RDX);

    jit_mov_rm32(b, JREG_R9, JREG_RSP, 16);
    uint32_t c_rdf2 = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_rdf2, off_rdf_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    jit_mov_mr64(b, JREG_RSP, 8, JREG_R10);      /* memory_data = old word */

    jit_mov_rm32(b, JREG_RCX, JREG_RSP, 32);
    jit_not_r32(b, JREG_RCX);
    jit_and_rr32(b, JREG_RCX, JREG_R10);
    jit_mov_rm32(b, JREG_RAX, JREG_RSP, 36);
    jit_or_rr32(b, JREG_RCX, JREG_RAX);          /* new_ptr (zero-extended in %rcx) */
    jit_mov_ri64(b, JREG_RAX, UINT64_C(0x000000FF00000000));
    jit_and_rr64(b, JREG_R10, JREG_RAX);
    jit_or_rr64(b, JREG_R10, JREG_RCX);
    jit_mov_rm32(b, JREG_RAX, JREG_RSP, 16);
    uint32_t c_dws3 = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_dws3, off_dws_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));

    jit_patch_rel32(b, j_com1, b->pos);
    jit_patch_rel32(b, j_com2, b->pos);
    jit_mov_rm64(b, JREG_RAX, JREG_RSP, 8);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_MEMORY_DATA, JREG_RAX);
    jit_lea_disp32(b, JREG_RAX, JREG_R11, 2);
    jit_sub_rr32(b, JREG_R13, JREG_RAX);
    jit_mov_rr32(b, JREG_RCX, JREG_R13);
    jit_and_ri32(b, JREG_RCX, 127);
    jit_mov_rm64_sib(b, JREG_R12, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE);
    jit_ret(b);

    jbf_patch_all(b, &lb, off_call_bail);
    return entry;
}

/*
 * stub_store_conditional (CALL): %r10=new_val, %r11d=is_sp_pop, %r8d=bail_info
 * Reads old_val at p_res+1, addr at p_res = cur_sp-is_sp_pop-1. Preserves %r8!
 */
static uint32_t emit_stub_store_conditional(IvoryJitBuf *b, uint32_t off_call_bail) {
    jb_align16(b);
    uint32_t entry = b->pos;
    JbFixList lb = { {0}, 0U, false };
    JbFixList dirty_done = { {0}, 0U, false };

    jit_mov_rr32(b, JREG_RAX, JREG_R13);
    jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RAX, 128);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));

    jit_mov_rr32(b, JREG_RCX, JREG_R13);
    jit_sub_rr32(b, JREG_RCX, JREG_R11);
    jit_sub_ri32(b, JREG_RCX, 1);                /* p_res */
    jit_mov_rr32(b, JREG_RAX, JREG_RCX);
    jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RAX, 112);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rr32(b, JREG_RAX, JREG_RCX);
    jit_xor_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_OVERFLOW);
    jit_test_ri32(b, JREG_RAX, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));

    /* Load old_val (p_res + 1) & addr (p_res) */
    jit_lea_disp32(b, JREG_RAX, JREG_RCX, 1);
    jit_and_ri32(b, JREG_RAX, 127);
    jit_mov_rm64_sib(b, JREG_RAX, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE);
    jit_mov_mr64(b, JREG_RSP, 8, JREG_RAX);      /* old_val */
    jit_mov_mr64(b, JREG_RSP, 16, JREG_R10);     /* new_val */
    jit_mov_mr32(b, JREG_RSP, 24, JREG_RCX);     /* p_res */
    jit_and_ri32(b, JREG_RCX, 127);
    jit_mov_rm64_sib(b, JREG_R9, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE); /* addr */

    jit_mov_rr64(b, JREG_RAX, JREG_R9);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_PHYS_ADDR);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));

    /* %r11 is now free for IvoryMem *mem! (Driver guarantees mem!=NULL & watchpoints==0) */
    jit_mov_rm64(b, JREG_R11, JREG_RBX, CPU_OFF_MEM);

    jit_mov_rr32(b, JREG_RAX, JREG_R9);
    jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RAX, 128);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));

    jit_cmp_ri32(b, JREG_R9, (int32_t)0xF8000000U);
    uint32_t j_z31 = jit_jcc_rel32_ph(b, JCC_AE);

    /* Zones 0..30: Map-Cache hit */
    jit_mov_rr32(b, JREG_RCX, JREG_R9);
    jit_shr_ri32(b, JREG_RCX, 8U);
    jit_mov_rr32(b, JREG_RAX, JREG_RCX);
    jit_and_ri32(b, JREG_RAX, 1023);
    jit_lea_sib64(b, JREG_RAX, JREG_RAX, JREG_RAX, 1U, 0);
    jit_shl_ri64(b, JREG_RAX, 3U);
    jit_lea_sib64(b, JREG_RDI, JREG_R11, JREG_RAX, 0U, MEM_OFF_MAP_CACHE); /* mc */
    jit_cmp_mi8(b, JREG_RDI, MC_OFF_VALID, 0U);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
    jit_cmp_rm32(b, JREG_RCX, JREG_RDI, MC_OFF_VPN);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
    jit_mov_rm64(b, JREG_RDX, JREG_RDI, MC_OFF_HOST_PAGE);
    jit_test_rr64(b, JREG_RDX, JREG_RDX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
    jit_movzx_rm8(b, JREG_RAX, JREG_RDI, MC_OFF_TRANSPORT_TRAP);
    jit_mov_mr32(b, JREG_RSP, 28, JREG_RAX);     /* tt */
    jit_mov_rr32(b, JREG_RAX, JREG_R9);
    jit_and_ri32(b, JREG_RAX, 0xFF);
    jit_lea_sib64(b, JREG_RDX, JREG_RDX, JREG_RAX, 3U, 0);
    jit_mov_rm32(b, JREG_RSI, JREG_RDI, MC_OFF_PPN);
    jit_shl_ri32(b, JREG_RSI, 8U);
    jit_or_rr32(b, JREG_RSI, JREG_RAX);          /* pma */
    uint32_t j_read = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_z31, b->pos);
    jit_mov_rr32(b, JREG_RSI, JREG_R9);
    jit_and_ri32(b, JREG_RSI, 0x07FFFFFF);
    jit_cmp_rm32(b, JREG_RSI, JREG_R11, MEM_OFF_RAM_WORDS);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rm64(b, JREG_RDX, JREG_R11, MEM_OFF_RAM);
    jit_test_rr64(b, JREG_RDX, JREG_RDX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
    jit_lea_sib64(b, JREG_RDX, JREG_RDX, JREG_RSI, 3U, 0);
    jit_mov_ri32(b, JREG_RDI, 0U);               /* mc = NULL */
    jit_mov_mi32(b, JREG_RSP, 28, 0U);           /* tt = 0 */

    jit_patch_rel32(b, j_read, b->pos);
    jit_mov_rm64(b, JREG_R10, JREG_RDX, 0);
    jit_mov_ri64(b, JREG_RAX, ASM_WORD_MASK);
    jit_and_rr64(b, JREG_R10, JREG_RAX);         /* cur */
    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_mov_ri64(b, JREG_RCX, JIT_DATA_READ_BAD_DTP_MASK);
    jit_bt_rr64(b, JREG_RCX, JREG_RAX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));

    jit_cmp_mi32(b, JREG_RSP, 28, 0);
    uint32_t j_cmp1 = jit_jcc_rel32_ph(b, JCC_E);
    jit_mov_ri64(b, JREG_RCX, ASM_POINTER_DTP_MASK);
    jit_bt_rr64(b, JREG_RCX, JREG_RAX);
    uint32_t j_cmp2 = jit_jcc_rel32_ph(b, JCC_AE); /* JNC */
    jit_mov_rr32(b, JREG_RCX, JREG_R10);
    jit_shr_ri32(b, JREG_RCX, 27U);
    jit_cmp_ri32(b, JREG_RCX, 31);
    uint32_t j_cmp3 = jit_jcc_rel32_ph(b, JCC_E);
    jit_test_rr32(b, JREG_RCX, JREG_RCX);
    uint32_t j_eph = jit_jcc_rel32_ph(b, JCC_E);
    jit_bt_mr32(b, JREG_RBX, CPU_OFF_ZONE_OLDSPACE, JREG_RCX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    uint32_t j_cmp4 = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_eph, b->pos);
    jit_test_mi32(b, JREG_RBX, CPU_OFF_ZONE_OLDSPACE, 1U);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
    jit_mov_rr32(b, JREG_RCX, JREG_R10);
    jit_shr_ri32(b, JREG_RCX, 21U);
    jit_and_ri32(b, JREG_RCX, 31);
    jit_mov_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_EPH_OLDSPACE);
    jit_shrx32(b, JREG_RAX, JREG_RAX, JREG_RCX);
    jit_and_ri32(b, JREG_RAX, 1);
    jit_mov_rr32(b, JREG_RCX, JREG_R10);
    jit_shr_ri32(b, JREG_RCX, 26U);
    jit_and_ri32(b, JREG_RCX, 1);
    jit_cmp_rr32(b, JREG_RAX, JREG_RCX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));

    jit_patch_rel32(b, j_cmp1, b->pos);
    jit_patch_rel32(b, j_cmp2, b->pos);
    jit_patch_rel32(b, j_cmp3, b->pos);
    jit_patch_rel32(b, j_cmp4, b->pos);
    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jb_xor_rm64(b, JREG_RAX, JREG_RSP, 8);       /* cur ^ old_val */
    jit_shl_ri64(b, JREG_RAX, 26U);              /* ignore CDR<39:38> */
    uint32_t j_fail = jit_jcc_rel32_ph(b, JCC_NE);

    /* Match! Verify write permissions + ephemeral_ref + dcache before mutating */
    jit_test_rr64(b, JREG_RDI, JREG_RDI);
    uint32_t j_dc1 = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_mi8(b, JREG_RDI, MC_OFF_WRITE_PROTECT, 0U);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
    jit_cmp_mi8(b, JREG_RDI, MC_OFF_MODIFIED, 0U);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
    jit_mov_rm64(b, JREG_R9, JREG_RSP, 16);      /* new_val */
    jit_mov_rr64(b, JREG_RAX, JREG_R9);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_mov_ri64(b, JREG_RCX, ASM_POINTER_DTP_MASK);
    jit_bt_rr64(b, JREG_RCX, JREG_RAX);
    uint32_t j_dc2 = jit_jcc_rel32_ph(b, JCC_AE);
    jit_mov_rr32(b, JREG_RAX, JREG_R9);
    jit_shr_ri32(b, JREG_RAX, 27U);
    jit_test_rr32(b, JREG_RAX, JREG_RAX);
    uint32_t j_dc3 = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_rr32(b, JREG_RAX, JREG_R9);
    jit_shr_ri32(b, JREG_RAX, 24U);
    jit_and_ri32(b, JREG_RAX, 3);
    jit_movzx_rm8(b, JREG_RCX, JREG_RDI, MC_OFF_EPH_REF);
    jit_bt_rr32(b, JREG_RCX, JREG_RAX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));

    jit_patch_rel32(b, j_dc1, b->pos);
    jit_patch_rel32(b, j_dc2, b->pos);
    jit_patch_rel32(b, j_dc3, b->pos);
    /* PRECHECK_DCACHE_PPN_NO_HIT (%r11 = mem, %esi = pma; dcache != NULL guaranteed) */
    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_shr_ri32(b, JREG_RAX, 8U);
    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_shr_ri32(b, JREG_RCX, 9U);
    jit_xor_rr32(b, JREG_RCX, JREG_RAX);
    jit_mov_rr32(b, JREG_RDI, JREG_RAX);
    jit_shr_ri32(b, JREG_RDI, 18U);
    jit_xor_rr32(b, JREG_RCX, JREG_RDI);
    jit_and_ri32(b, JREG_RCX, DCACHE_SETS_MASK);
    jit_mov_rm64(b, JREG_RDI, JREG_R11, MEM_OFF_DCACHE);
    jit_shl_ri64(b, JREG_RCX, 4U);
    jit_add_rr64(b, JREG_RDI, JREG_RCX);
    for (int32_t w = 0; w < 4; w++) {
        jit_mov_rm32(b, JREG_RCX, JREG_RDI, w * 4);
        jit_and_ri32(b, JREG_RCX, (int32_t)(~DCACHE_TT_FLAG));
        jit_cmp_rr32(b, JREG_RCX, JREG_RAX);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
    }

    /* Commit CAS write atomically! */
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_MEMORY_DATA, JREG_R10);
    jit_mov_ri64(b, JREG_RAX, ASM_CDR_JUMP_HI);
    jit_and_rr64(b, JREG_R10, JREG_RAX);
    jit_mov_rm64(b, JREG_RCX, JREG_RSP, 16);     /* new_val */
    jit_mov_ri64(b, JREG_RAX, ASM_WORD_NO_CDR_MASK);
    jit_and_rr64(b, JREG_RCX, JREG_RAX);
    jit_or_rr64(b, JREG_R10, JREG_RCX);
    jit_mov_mr64(b, JREG_RDX, 0, JREG_R10);

    /* Mark dirty bitmap (main RAM + expansion banks) */
    jit_cmp_rm32(b, JREG_RSI, JREG_R11, MEM_OFF_RAM_WORDS);
    uint32_t j_mrd_exp = jit_jcc_rel32_ph(b, JCC_AE);
    jit_mov_rm64(b, JREG_RDI, JREG_R11, MEM_OFF_RAM_DIRTY_BM);
    jit_test_rr64(b, JREG_RDI, JREG_RDI);
    jbf_add(&dirty_done, jit_jcc_rel32_ph(b, JCC_E));
    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_shr_ri32(b, JREG_RAX, 8U);
    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_shr_ri32(b, JREG_RCX, 6U);
    jit_cmp_rm32(b, JREG_RCX, JREG_R11, MEM_OFF_RAM_DIRTY_WORDS);
    jbf_add(&dirty_done, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_ri32(b, JREG_RSI, 1U);
    jb_shlx64(b, JREG_RSI, JREG_RSI, JREG_RAX);
    jb_or_mr64_sib(b, JREG_RDI, JREG_RCX, 3U, 0, JREG_RSI);
    jbf_add(&dirty_done, jit_jmp_rel32_ph(b));

    jit_patch_rel32(b, j_mrd_exp, b->pos);
    jit_mov_rm64(b, JREG_RDI, JREG_R11, MEM_OFF_BANKS);
    jit_test_rr64(b, JREG_RDI, JREG_RDI);
    jbf_add(&dirty_done, jit_jcc_rel32_ph(b, JCC_E));
    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_shr_ri32(b, JREG_RAX, 28U);
    jit_shl_ri64(b, JREG_RAX, 5U);
    jit_add_rr64(b, JREG_RDI, JREG_RAX);
    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_and_ri32(b, JREG_RAX, 0x0FFFFFFF);
    jit_cmp_rm32(b, JREG_RAX, JREG_RDI, BANK_OFF_WORD_COUNT);
    jbf_add(&dirty_done, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rm64(b, JREG_RCX, JREG_RDI, BANK_OFF_DIRTY_BM);
    jit_test_rr64(b, JREG_RCX, JREG_RCX);
    jbf_add(&dirty_done, jit_jcc_rel32_ph(b, JCC_E));
    jit_shr_ri32(b, JREG_RAX, 8U);
    jit_mov_rr32(b, JREG_RSI, JREG_RAX);
    jit_shr_ri32(b, JREG_RSI, 6U);
    jit_cmp_rm32(b, JREG_RSI, JREG_RDI, BANK_OFF_DIRTY_WORDS);
    jbf_add(&dirty_done, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_ri32(b, JREG_RDI, 1U);
    jb_shlx64(b, JREG_RDI, JREG_RDI, JREG_RAX);
    jb_or_mr64_sib(b, JREG_RCX, JREG_RSI, 3U, 0, JREG_RDI);

    jbf_patch_all(b, &dirty_done, b->pos);
    jit_mov_rm32(b, JREG_R13, JREG_RSP, 24);     /* p_res */
    jit_mov_ri64(b, JREG_R12, ASM_WORD_T);
    jit_mov_rr32(b, JREG_RAX, JREG_R13);
    jit_and_ri32(b, JREG_RAX, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
    jit_ret(b);

    jit_patch_rel32(b, j_fail, b->pos);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_MEMORY_DATA, JREG_R10);
    jit_mov_rm32(b, JREG_R13, JREG_RSP, 24);     /* p_res */
    jit_mov_ri64(b, JREG_R12, ASM_WORD_NIL);
    jit_mov_rr32(b, JREG_RAX, JREG_R13);
    jit_and_ri32(b, JREG_RAX, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
    jit_ret(b);

    jbf_patch_all(b, &lb, off_call_bail);
    return entry;
}

/*
 * stub_push_instance_var (CALL): %esi=raw 8-bit slot index (0..255), %r8d=bail_info
 */
static uint32_t emit_stub_push_instance_var(IvoryJitBuf *b, uint32_t off_rdf_helper,
                                            uint32_t off_rcf_helper, uint32_t off_call_bail) {
    jb_align16(b);
    uint32_t entry = b->pos;
    JbFixList lb = { {0}, 0U, false };

    jit_and_ri32(b, JREG_RSI, 0xFF);
    /* CHECK_PUSH_FAST */
    jit_lea_disp32(b, JREG_RCX, JREG_R13, 1);
    jit_mov_rr32(b, JREG_RAX, JREG_RCX);
    jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RAX, 112);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rr32(b, JREG_RAX, JREG_RCX);
    jit_xor_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_OVERFLOW);
    jit_test_ri32(b, JREG_RAX, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
    jit_mov_mr32(b, JREG_RSP, 8, JREG_RCX);      /* new_sp */

    jit_lea_disp32(b, JREG_RAX, JREG_R14, 2);
    jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RAX, 127);              /* ensures fp+2 and fp+3 in SC */
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));

    jit_lea_disp32(b, JREG_RAX, JREG_R14, 2);
    jit_and_ri32(b, JREG_RAX, 127);
    jit_mov_rm64_sib(b, JREG_R9, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE);  /* mt */
    jit_lea_disp32(b, JREG_RAX, JREG_R14, 3);
    jit_and_ri32(b, JREG_RAX, 127);
    jit_mov_rm64_sib(b, JREG_R10, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE); /* self */

    jit_mov_rr64(b, JREG_RAX, JREG_R9);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_ARRAY);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_sub_ri32(b, JREG_RAX, ASM_DTP_INSTANCE);
    jit_cmp_ri32(b, JREG_RAX, 3);                /* DTP_INSTANCE..DTP_STRING_INSTANCE */
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_A));

    jit_mov_mr32(b, JREG_RSP, 12, JREG_R9);      /* mt_vma */
    jit_mov_mr64(b, JREG_RSP, 16, JREG_R10);     /* self */

    /* Read mapping-table header (HEADER_READ = 6) */
    jit_mov_ri32(b, JREG_RDI, 6U);
    uint32_t c_rcf1 = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_rcf1, off_rcf_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));

    jit_mov_rr32(b, JREG_RAX, JREG_R10);
    jit_and_ri32(b, JREG_RAX, 0x7FFF);
    jit_cmp_rr32(b, JREG_RSI, JREG_RAX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));

    /* Read mapping-table entry at mt_vma + 1 + idx (DATA_READ = 0) */
    jit_mov_rm32(b, JREG_R9, JREG_RSP, 12);
    jit_lea_sib32(b, JREG_R9, JREG_R9, JREG_RSI, 0U, 1);
    uint32_t c_rdf2 = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_rdf2, off_rdf_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));

    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_FIXNUM);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
    jit_mov_mr32(b, JREG_RSP, 24, JREG_R10);     /* slot_offset */

    /* If self.cdr_code == IVORY_CDR_NEXT (0), validate via STRUCTURE_OFFSET (7) */
    jit_mov_rm64(b, JREG_R9, JREG_RSP, 16);
    jit_mov_rr64(b, JREG_RAX, JREG_R9);
    jit_shr_ri64(b, JREG_RAX, 38U);
    jit_and_ri32(b, JREG_RAX, 3);
    jit_mov_mi32(b, JREG_RSP, 28, 0U);           /* need_cdr_nil = 0 */
    jit_test_rr32(b, JREG_RAX, JREG_RAX);
    uint32_t j_cdr_ok = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_ri32(b, JREG_RDI, 7U);               /* STRUCTURE_OFFSET */
    uint32_t c_rcf3 = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_rcf3, off_rcf_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    jit_mov_mi32(b, JREG_RSP, 28, 1U);

    /* Read instance slot at self.pointer + slot_offset (DATA_READ = 0) */
    jit_patch_rel32(b, j_cdr_ok, b->pos);
    jit_mov_rm32(b, JREG_R9, JREG_RSP, 16);
    jit_add_rm32(b, JREG_R9, JREG_RSP, 24);
    uint32_t c_rdf4 = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_rdf4, off_rdf_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));

    /* Commit atomically! */
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_MEMORY_DATA, JREG_R10);
    jit_cmp_mi32(b, JREG_RSP, 28, 0);
    uint32_t j_no_cdr = jit_jcc_rel32_ph(b, JCC_E);
    jit_mov_rm64(b, JREG_RAX, JREG_RSP, 16);
    jit_mov_ri64(b, JREG_RCX, UINT64_C(0x0000004000000000)); /* IVORY_CDR_NIL << 38 */
    jit_or_rr64(b, JREG_RAX, JREG_RCX);
    jit_lea_disp32(b, JREG_RCX, JREG_R14, 3);
    jit_and_ri32(b, JREG_RCX, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE, JREG_RAX);

    jit_patch_rel32(b, j_no_cdr, b->pos);
    jit_mov_ri64(b, JREG_RAX, ASM_WORD_NO_CDR_MASK);
    jit_and_rr64(b, JREG_R10, JREG_RAX);
    jit_mov_rm32(b, JREG_R13, JREG_RSP, 8);      /* new_sp */
    jit_mov_rr64(b, JREG_R12, JREG_R10);
    jit_mov_rr32(b, JREG_RCX, JREG_R13);
    jit_and_ri32(b, JREG_RCX, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
    jit_ret(b);

    jbf_patch_all(b, &lb, off_call_bail);
    return entry;
}

/*
 * stub_take_values (CALL): %edi=wanted (0..255), %r8d=bail_info (actual in TOS %r12)
 */
static uint32_t emit_stub_take_values(IvoryJitBuf *b, uint32_t off_call_bail) {
    jb_align16(b);
    uint32_t entry = b->pos;
    JbFixList lb = { {0}, 0U, false };

    /* Require cur_sp - 1 in SC so initial pop cannot underflow-refill */
    jit_lea_disp32(b, JREG_RAX, JREG_R13, -1);
    jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RAX, 128);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));

    jit_mov_rr64(b, JREG_RAX, JREG_R12);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_FIXNUM);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

    jit_and_ri32(b, JREG_RDI, 0xFF);             /* wanted */
    jit_mov_rr32(b, JREG_RAX, JREG_R12);         /* actual */
    jit_cmp_rr32(b, JREG_RAX, JREG_RDI);
    uint32_t j_pad = jit_jcc_rel32_ph(b, JCC_B);

    /* actual >= wanted: drop (actual - wanted + 1) words */
    jit_sub_rr32(b, JREG_RAX, JREG_RDI);         /* excess = actual - wanted */
    jit_cmp_ri32(b, JREG_RAX, 128);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_lea_disp32(b, JREG_RDX, JREG_R13, -1);
    jit_sub_rr32(b, JREG_RDX, JREG_RAX);         /* new_sp = cur_sp - 1 - excess */
    jit_mov_rr32(b, JREG_RCX, JREG_RDX);
    jit_sub_rm32(b, JREG_RCX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RCX, 128);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rr32(b, JREG_R13, JREG_RDX);
    jit_and_ri32(b, JREG_RDX, 127);
    jit_mov_rm64_sib(b, JREG_R12, JREG_RBX, JREG_RDX, 3U, CPU_OFF_STACK_CACHE);
    jit_ret(b);

    /* actual < wanted: pad (wanted - actual) NILs at cur_sp .. cur_sp + pad - 1 */
    jit_patch_rel32(b, j_pad, b->pos);
    jit_mov_rr32(b, JREG_RCX, JREG_RDI);
    jit_sub_rr32(b, JREG_RCX, JREG_RAX);         /* pad (1..255) */
    jit_lea_sib32(b, JREG_RDX, JREG_R13, JREG_RCX, 0U, -1); /* new_sp = cur_sp - 1 + pad */
    jit_mov_rr32(b, JREG_RAX, JREG_RDX);
    jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RAX, 112);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));

    jit_mov_rm32(b, JREG_R9, JREG_RBX, CPU_OFF_SC_OVERFLOW);
    jit_mov_rr32(b, JREG_RAX, JREG_R13);
    jit_xor_rr32(b, JREG_RAX, JREG_R9);
    jit_test_ri32(b, JREG_RAX, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
    jit_and_ri32(b, JREG_R9, 0x7C);
    jit_sub_rr32(b, JREG_R9, JREG_R13);
    jit_and_ri32(b, JREG_R9, 0x7F);
    jit_cmp_rr32(b, JREG_R9, JREG_RCX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));

    jit_mov_ri64(b, JREG_R10, ASM_WORD_NIL);
    jit_mov_rr32(b, JREG_RSI, JREG_R13);
    uint32_t off_fill = b->pos;
    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_and_ri32(b, JREG_RAX, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE, JREG_R10);
    jit_add_ri32(b, JREG_RSI, 1);
    jit_sub_ri32(b, JREG_RCX, 1);
    uint32_t j_fill = jit_jcc_rel32_ph(b, JCC_NE);
    jit_patch_rel32(b, j_fill, off_fill);

    jit_mov_rr32(b, JREG_R13, JREG_RDX);
    jit_mov_rr64(b, JREG_R12, JREG_R10);
    jit_ret(b);

    jbf_patch_all(b, &lb, off_call_bail);
    return entry;
}

/*
 * stub_return_single (TAIL-JMP): %edx=18-bit hw (imm10=reg), %r8d=(k<<16)|slot_idx
 * Full parity with cpu_zen4_loop.S: EFFECT/VALUE/MULTIPLE, same-page stack-cache
 * underflow refill (.L_rs_refill), and multi-hop DISP_RETURN up to 4 hops!
 * Preserves %r8 until final commit!
 */
static uint32_t emit_stub_return_single(IvoryJitBuf *b, uint32_t off_cross_page_chk_irq,
                                        uint32_t off_slow_bail) {
    jb_align16(b);
    uint32_t entry = b->pos;
    JbFixList lb = { {0}, 0U, false };

    jit_and_ri32(b, JREG_RDX, 0x3FF);            /* reg_no */
    jit_mov_mr32(b, JREG_RSP, 0, JREG_RDX);      /* save reg_no for DISP_RETURN check */
    jit_cmp_ri32(b, JREG_RDX, ASM_REG_TOS);
    uint32_t j_tos = jit_jcc_rel32_ph(b, JCC_E);
    uint32_t j_scr = jit_jcc_rel32_ph(b, JCC_A);
    /* BAR0..3 */
    jit_mov_rr32(b, JREG_RAX, JREG_RDX);
    jit_and_ri32(b, JREG_RAX, 0x7F);
    jit_cmp_ri32(b, JREG_RAX, 6);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
    jit_cmp_ri32(b, JREG_RDX, 0606);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_A));
    jit_shr_ri32(b, JREG_RDX, 7U);
    jit_and_ri32(b, JREG_RDX, 3);
    jit_mov_rm64_sib(b, JREG_R10, JREG_RBX, JREG_RDX, 3U, CPU_OFF_BAR0);
    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_mov_rr32(b, JREG_R10, JREG_R10);
    jit_mov_ri64(b, JREG_RCX, ASM_TAG_LOCATIVE_HI);
    jit_mov_ri64(b, JREG_RDI, ASM_TAG_PHYS_HI);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_PHYS_ADDR);
    jit_cmov_rr64(b, JCC_E, JREG_RCX, JREG_RDI);
    jit_or_rr64(b, JREG_R10, JREG_RCX);
    uint32_t j_got1 = jit_jmp_rel32_ph(b);

    /* Scratchpad 01001..01077 */
    jit_patch_rel32(b, j_scr, b->pos);
    jit_cmp_ri32(b, JREG_RDX, 01077);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_A));
    jit_sub_ri32(b, JREG_RDX, 01000);
    jit_mov_rm64_sib(b, JREG_R10, JREG_RBX, JREG_RDX, 3U, CPU_OFF_SCRATCHPAD);
    jit_mov_ri64(b, JREG_RAX, ASM_WORD_NO_CDR_MASK);
    jit_and_rr64(b, JREG_R10, JREG_RAX);
    uint32_t j_got2 = jit_jmp_rel32_ph(b);

    /* TOS (01000) */
    jit_patch_rel32(b, j_tos, b->pos);
    jit_mov_rr32(b, JREG_RAX, JREG_R13);
    jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RAX, 128);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_ri64(b, JREG_R10, ASM_WORD_NO_CDR_MASK);
    jit_and_rr64(b, JREG_R10, JREG_R12);

    jit_patch_rel32(b, j_got1, b->pos);
    jit_patch_rel32(b, j_got2, b->pos);

    /* Check CR cleanup/trap/disp */
    jit_mov_rm32(b, JREG_R9, JREG_RBX, CPU_OFF_CR);
    jit_test_ri32(b, JREG_R9, 0x07000000U);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
    jit_mov_rr32(b, JREG_RAX, JREG_R9);
    jit_shr_ri32(b, JREG_RAX, 18U);
    jit_and_ri32(b, JREG_RAX, 3);                /* disp */
    jit_cmp_ri32(b, JREG_RAX, 2);
    uint32_t j_disp_ret = jit_jcc_rel32_ph(b, JCC_E);
    jit_mov_mr32(b, JREG_RSP, 32, JREG_RAX);     /* save disp (0/1/3) */

    /* Validate next_pc = cpu->continuation is EVEN/ODD PC */
    jit_mov_rm64(b, JREG_R11, JREG_RBX, CPU_OFF_CONT);
    jit_mov_rr64(b, JREG_RAX, JREG_R11);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_sub_ri32(b, JREG_RAX, ASM_DTP_EVEN_PC);
    jit_cmp_ri32(b, JREG_RAX, 1);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_A));
    jit_mov_rr32(b, JREG_RDX, JREG_RAX);         /* %edx = next_phase */

    /* Compute new_fp & check stack-cache lower bound */
    jit_mov_rr32(b, JREG_RCX, JREG_R9);
    jit_shr_ri32(b, JREG_RCX, 9U);
    jit_and_ri32(b, JREG_RCX, 0xFF);
    jit_mov_rr32(b, JREG_RSI, JREG_R14);
    jit_sub_rr32(b, JREG_RSI, JREG_RCX);         /* new_fp */
    jit_mov_rm32(b, JREG_RCX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_rr32(b, JREG_RSI, JREG_RCX);
    uint32_t j_refill = jit_jcc_rel32_ph(b, JCC_B);
    jit_mov_rr32(b, JREG_RDI, JREG_R14);
    jit_sub_rr32(b, JREG_RDI, JREG_RCX);         /* fp - sc_lower */
    jit_cmp_ri32(b, JREG_RDI, 127);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));

    jit_mov_rm32(b, JREG_R9, JREG_RSP, 32);      /* disp (0/1/3) */
    jit_test_rr32(b, JREG_R9, JREG_R9);
    uint32_t j_chk_eff = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_R9, 1);
    uint32_t j_chk_val = jit_jcc_rel32_ph(b, JCC_E);
    /* MULTIPLE (3) */
    jit_cmp_ri32(b, JREG_RDI, 111);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rr32(b, JREG_RAX, JREG_R14);
    jit_xor_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_OVERFLOW);
    jit_test_ri32(b, JREG_RAX, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
    jit_lea_disp32(b, JREG_RAX, JREG_R14, 1);
    jit_xor_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_OVERFLOW);
    jit_test_ri32(b, JREG_RAX, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
    uint32_t j_rf1 = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_chk_eff, b->pos);
    jit_lea_disp32(b, JREG_RAX, JREG_R14, -1);
    jit_sub_rr32(b, JREG_RAX, JREG_RCX);
    jit_cmp_ri32(b, JREG_RAX, 128);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    uint32_t j_rf2 = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_chk_val, b->pos);
    jit_cmp_ri32(b, JREG_RDI, 112);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rr32(b, JREG_RAX, JREG_R14);
    jit_xor_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_OVERFLOW);
    jit_test_ri32(b, JREG_RAX, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));

    /* Read saved continuation (fp0) & saved CR (fp1) */
    jit_patch_rel32(b, j_rf1, b->pos);
    jit_patch_rel32(b, j_rf2, b->pos);
    jit_mov_rr32(b, JREG_RDI, JREG_R14);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_rm64_sib(b, JREG_RCX, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE);
    jit_lea_disp32(b, JREG_RDI, JREG_R14, 1);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_rm64_sib(b, JREG_RAX, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE);
    jit_test_ri32(b, JREG_RAX, 0x38000000U);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

    /* Commit caller frame (shared label off_commit_single_frame) */
    uint32_t off_commit_single_frame = b->pos;
    jit_mov_ri64(b, JREG_RDI, ASM_WORD_NO_CDR_MASK);
    jit_and_rr64(b, JREG_RCX, JREG_RDI);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_CONT, JREG_RCX);
    jit_mov_mr32(b, JREG_RBX, CPU_OFF_CR, JREG_RAX);
    jit_and_ri32(b, JREG_RAX, 0xFF);
    jit_add_rr32(b, JREG_RAX, JREG_RSI);
    jit_mov_ri64(b, JREG_RDI, ASM_TAG_LOCATIVE_HI);
    jit_or_rr64(b, JREG_RAX, JREG_RDI);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_LP, JREG_RAX);

    jit_test_rr32(b, JREG_R9, JREG_R9);
    uint32_t j_do_eff = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_R9, 1);
    uint32_t j_do_val = jit_jcc_rel32_ph(b, JCC_E);

    /* MULTIPLE (3) */
    jit_mov_rr32(b, JREG_RDI, JREG_R14);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE, JREG_R10);
    jit_lea_disp32(b, JREG_R13, JREG_R14, 1);
    jit_mov_rr32(b, JREG_R14, JREG_RSI);
    jit_mov_ri64(b, JREG_R12, ASM_TAG_FIXNUM_HI | 1ULL);
    jit_mov_rr32(b, JREG_RDI, JREG_R13);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
    uint32_t j_done1 = jit_jmp_rel32_ph(b);

    /* EFFECT (0) */
    jit_patch_rel32(b, j_do_eff, b->pos);
    jit_lea_disp32(b, JREG_R13, JREG_R14, -1);
    jit_mov_rr32(b, JREG_R14, JREG_RSI);
    jit_mov_rr32(b, JREG_RDI, JREG_R13);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_rm64_sib(b, JREG_R12, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE);
    uint32_t j_done2 = jit_jmp_rel32_ph(b);

    /* VALUE (1) */
    jit_patch_rel32(b, j_do_val, b->pos);
    jit_mov_rr32(b, JREG_R13, JREG_R14);
    jit_mov_rr32(b, JREG_R14, JREG_RSI);
    jit_mov_rr64(b, JREG_R12, JREG_R10);
    jit_mov_rr32(b, JREG_RDI, JREG_R13);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE, JREG_R12);

    /* Shared commit & chain tail (%r11d=next_vma, %edx=next_phase, %r8d=bail_info) */
    uint32_t off_chain_tail = b->pos;
    jit_patch_rel32(b, j_done1, off_chain_tail);
    jit_patch_rel32(b, j_done2, off_chain_tail);
    jit_shr_ri32(b, JREG_R8, 16U);
    jit_add_ri32(b, JREG_R8, 1);
    jit_sub_rr64(b, JREG_R15, JREG_R8);
    jit_mov_rr32(b, JREG_RAX, JREG_R11);
    jit_mov_rr32(b, JREG_RCX, JREG_RDX);
    uint32_t j_cp = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_cp, off_cross_page_chk_irq);

    /* ---- Same-page stack-cache underflow refill (.L_rs_refill) ---- *
     * IN: %esi=new_fp (< old_sc_lower=%ecx), 32(%rsp)=disp, %r10=ret_val,
     *     %r11=next_pc, %edx=next_phase, %r8d=bail_info intact!         */
    jit_patch_rel32(b, j_refill, b->pos);
    jit_mov_rr32(b, JREG_RDI, JREG_R14);
    jit_sub_rr32(b, JREG_RDI, JREG_RCX);
    jit_cmp_ri32(b, JREG_RDI, 127);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rr32(b, JREG_RAX, JREG_R14);
    jit_and_ri32(b, JREG_RAX, 127);
    jit_mov_rm64_sib(b, JREG_RAX, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE);
    jit_mov_mr64(b, JREG_RSP, 8, JREG_RAX);      /* fp0 */
    jit_lea_disp32(b, JREG_RAX, JREG_R14, 1);
    jit_and_ri32(b, JREG_RAX, 127);
    jit_mov_rm64_sib(b, JREG_RAX, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE);
    jit_test_ri32(b, JREG_RAX, 0x38000000U);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
    jit_mov_mr64(b, JREG_RSP, 16, JREG_RAX);     /* fp1 */

    jit_mov_rr32(b, JREG_RDI, JREG_RSI);         /* fill_to = new_fp */
    jit_lea_disp32(b, JREG_RAX, JREG_R14, -1);
    jit_sub_rr32(b, JREG_RAX, JREG_RDI);
    jit_cmp_ri32(b, JREG_RAX, 112);
    uint32_t j_clamp_ok = jit_jcc_rel32_ph(b, JCC_B);
    jit_lea_disp32(b, JREG_RDI, JREG_R14, -112); /* fill_to = fp_vma - 112 */
    jit_patch_rel32(b, j_clamp_ok, b->pos);
    jit_cmp_rr32(b, JREG_RDI, JREG_RCX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_lea_disp32(b, JREG_RAX, JREG_RCX, -1);
    jit_xor_rr32(b, JREG_RAX, JREG_RDI);
    jit_test_ri32(b, JREG_RAX, ~0xFFU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

    jit_mov_rr32(b, JREG_R9, JREG_RCX);
    jit_sub_rr32(b, JREG_R9, JREG_RDI);          /* loaded */
    jit_mov_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_OVERFLOW);
    jit_sub_rr32(b, JREG_RAX, JREG_R9);          /* new_sc_ovf */
    jit_mov_rm32(b, JREG_R9, JREG_RSP, 32);      /* disp */
    jit_test_rr32(b, JREG_R9, JREG_R9);
    uint32_t j_rchk_ok1 = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_R9, 1);
    uint32_t j_rchk_val = jit_jcc_rel32_ph(b, JCC_E);
    /* MULTIPLE (3) */
    jit_mov_rr32(b, JREG_R9, JREG_R14);
    jit_sub_rr32(b, JREG_R9, JREG_RDI);
    jit_cmp_ri32(b, JREG_R9, 111);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rr32(b, JREG_R9, JREG_R14);
    jit_xor_rr32(b, JREG_R9, JREG_RAX);
    jit_test_ri32(b, JREG_R9, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
    jit_lea_disp32(b, JREG_R9, JREG_R14, 1);
    jit_xor_rr32(b, JREG_R9, JREG_RAX);
    jit_test_ri32(b, JREG_R9, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
    uint32_t j_rchk_ok2 = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_rchk_val, b->pos);
    jit_mov_rr32(b, JREG_R9, JREG_R14);
    jit_sub_rr32(b, JREG_R9, JREG_RDI);
    jit_cmp_ri32(b, JREG_R9, 112);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rr32(b, JREG_R9, JREG_R14);
    jit_xor_rr32(b, JREG_R9, JREG_RAX);
    jit_test_ri32(b, JREG_R9, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));

    jit_patch_rel32(b, j_rchk_ok1, b->pos);
    jit_patch_rel32(b, j_rchk_ok2, b->pos);
    jit_mov_rm64(b, JREG_R9, JREG_RBX, CPU_OFF_MEM);
    jit_cmp_ri32(b, JREG_RDI, (int32_t)0xF8000000U);
    uint32_t j_rz31 = jit_jcc_rel32_ph(b, JCC_AE);

    /* Zones 0..30 Map-Cache */
    jit_mov_rr32(b, JREG_RAX, JREG_RDI);
    jit_shr_ri32(b, JREG_RAX, 8U);
    jit_mov_mr32(b, JREG_RSP, 24, JREG_RAX);     /* temp vpn */
    jit_and_ri32(b, JREG_RAX, 1023);
    jit_lea_sib64(b, JREG_RAX, JREG_RAX, JREG_RAX, 1U, 0);
    jit_shl_ri64(b, JREG_RAX, 3U);
    jit_lea_sib64(b, JREG_R9, JREG_R9, JREG_RAX, 0U, MEM_OFF_MAP_CACHE);
    jit_cmp_mi8(b, JREG_R9, MC_OFF_VALID, 0U);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
    jit_mov_rm32(b, JREG_RAX, JREG_RSP, 24);
    jit_cmp_rm32(b, JREG_RAX, JREG_R9, MC_OFF_VPN);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
    jit_mov_rm64(b, JREG_R9, JREG_R9, MC_OFF_HOST_PAGE);
    jit_test_rr64(b, JREG_R9, JREG_R9);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
    uint32_t j_rgot = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_rz31, b->pos);
    jit_lea_disp32(b, JREG_RAX, JREG_RCX, -1);
    jit_and_ri32(b, JREG_RAX, 0x07FFFFFF);
    jit_cmp_rm32(b, JREG_RAX, JREG_R9, MEM_OFF_RAM_WORDS);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rm64(b, JREG_R9, JREG_R9, MEM_OFF_RAM);
    jit_test_rr64(b, JREG_R9, JREG_R9);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
    jit_mov_rr32(b, JREG_RAX, JREG_RDI);
    jit_and_ri32(b, JREG_RAX, 0x07FFFF00);
    jit_lea_sib64(b, JREG_R9, JREG_R9, JREG_RAX, 3U, 0);

    /* Commit refill atomically! */
    jit_patch_rel32(b, j_rgot, b->pos);
    jit_mov_rr32(b, JREG_RAX, JREG_RCX);
    jit_sub_rr32(b, JREG_RAX, JREG_RDI);         /* loaded */
    jb_sub_mr32(b, JREG_RBX, CPU_OFF_SC_OVERFLOW, JREG_RAX);
    jit_mov_mr32(b, JREG_RBX, CPU_OFF_SC_LOWER, JREG_RDI);
    jit_mov_mr32(b, JREG_RSP, 28, JREG_RDX);     /* save next_phase */
    jit_mov_mr32(b, JREG_RSP, 24, JREG_RCX);     /* save old_sc_lower */
    jit_mov_ri64(b, JREG_RDX, ASM_WORD_MASK);
    jit_mov_rr32(b, JREG_RAX, JREG_RDI);
    jit_and_ri32(b, JREG_RAX, 0xFF);
    jit_mov_rm64_sib(b, JREG_RAX, JREG_R9, JREG_RAX, 3U, 0);
    jit_and_rr64(b, JREG_RAX, JREG_RDX);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_MEMORY_DATA, JREG_RAX);

    uint32_t off_ref_loop = b->pos;
    jit_mov_rr32(b, JREG_RAX, JREG_RDI);
    jit_and_ri32(b, JREG_RAX, 0xFF);
    jit_mov_rm64_sib(b, JREG_RAX, JREG_R9, JREG_RAX, 3U, 0);
    jit_and_rr64(b, JREG_RAX, JREG_RDX);
    jit_mov_rr32(b, JREG_RCX, JREG_RDI);
    jit_and_ri32(b, JREG_RCX, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE, JREG_RAX);
    jit_add_ri32(b, JREG_RDI, 1);
    jit_cmp_rm32(b, JREG_RDI, JREG_RSP, 24);
    uint32_t j_ref_b = jit_jcc_rel32_ph(b, JCC_B);
    jit_patch_rel32(b, j_ref_b, off_ref_loop);

    jit_mov_rm32(b, JREG_RDX, JREG_RSP, 28);     /* restore next_phase */
    jit_mov_rm64(b, JREG_RCX, JREG_RSP, 8);      /* fp0 */
    jit_mov_rm64(b, JREG_RAX, JREG_RSP, 16);     /* fp1 */
    jit_mov_rm32(b, JREG_R9, JREG_RSP, 32);      /* disp */
    uint32_t j_ref_done = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_ref_done, off_commit_single_frame);

    /* ---- Atomic multi-hop IVORY_DISP_RETURN (up to 4 hops) ---- *
     * IN: %r9d=cr, %r10=ret_val, 0(%rsp)=reg_no, %r8d=bail_info!  */
    jit_patch_rel32(b, j_disp_ret, b->pos);
    jit_mov_mi32(b, JREG_RSP, 4, 0U);            /* nhops = 0 */
    jit_mov_rr32(b, JREG_RSI, JREG_R14);         /* cur_fp */
    jit_mov_rm32(b, JREG_RCX, JREG_RBX, CPU_OFF_SC_LOWER);

    uint32_t off_dr_hop = b->pos;
    jit_mov_rm32(b, JREG_RAX, JREG_RSP, 4);      /* nhops */
    jit_cmp_ri32(b, JREG_RAX, 4);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rr32(b, JREG_RDX, JREG_R9);
    jit_shr_ri32(b, JREG_RDX, 9U);
    jit_and_ri32(b, JREG_RDX, 0xFF);             /* caller_frame_size */
    jit_cmp_ri32(b, JREG_RDX, 2);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    jit_mov_rr32(b, JREG_RDI, JREG_RSI);
    jit_sub_rr32(b, JREG_RDI, JREG_RCX);         /* cur_fp - sc_lower */
    jit_cmp_ri32(b, JREG_RDI, 127);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));

    jit_cmp_mi32(b, JREG_RSP, 0, ASM_REG_TOS);
    uint32_t j_dr_ntos = jit_jcc_rel32_ph(b, JCC_NE);
    jit_cmp_ri32(b, JREG_RDI, 112);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rr32(b, JREG_RDI, JREG_RSI);
    jit_xor_rm32(b, JREG_RDI, JREG_RBX, CPU_OFF_SC_OVERFLOW);
    jit_test_ri32(b, JREG_RDI, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));

    jit_patch_rel32(b, j_dr_ntos, b->pos);
    jb_mov_mr32_sib(b, JREG_RSP, JREG_RAX, 2U, 8, JREG_RSI); /* saved_fp[nhops] */
    jit_add_ri32(b, JREG_RAX, 1);
    jit_mov_mr32(b, JREG_RSP, 4, JREG_RAX);

    jit_mov_rr32(b, JREG_RDI, JREG_RSI);
    jit_sub_rr32(b, JREG_RDI, JREG_RDX);         /* next_fp */
    jit_cmp_rr32(b, JREG_RDI, JREG_RCX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));

    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_and_ri32(b, JREG_RAX, 127);
    jit_mov_rm64_sib(b, JREG_R11, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE); /* next_cont */
    jit_lea_disp32(b, JREG_RAX, JREG_RSI, 1);
    jit_and_ri32(b, JREG_RAX, 127);
    jit_mov_rm64_sib(b, JREG_R9, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE);  /* next_cr */
    jit_test_ri32(b, JREG_R9, 0x3F000000U);      /* cleanup | trace */
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

    jit_mov_rr32(b, JREG_RSI, JREG_RDI);         /* cur_fp = next_fp */
    jit_mov_rr32(b, JREG_RAX, JREG_R9);
    jit_shr_ri32(b, JREG_RAX, 18U);
    jit_and_ri32(b, JREG_RAX, 3);                /* caller_disp */
    jit_cmp_ri32(b, JREG_RAX, 2);
    uint32_t j_dr_more = jit_jcc_rel32_ph(b, JCC_E);
    jit_patch_rel32(b, j_dr_more, off_dr_hop);
    jit_mov_mr32(b, JREG_RSP, 32, JREG_RAX);     /* save final disp (0/1/3) */

    /* Validate final_next_pc (%r11) */
    jit_mov_rr64(b, JREG_RAX, JREG_R11);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_sub_ri32(b, JREG_RAX, ASM_DTP_EVEN_PC);
    jit_cmp_ri32(b, JREG_RAX, 1);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_A));
    jit_mov_rr32(b, JREG_RDX, JREG_RAX);         /* final_phase */

    jit_mov_rr32(b, JREG_RAX, JREG_R9);
    jit_shr_ri32(b, JREG_RAX, 9U);
    jit_and_ri32(b, JREG_RAX, 0xFF);
    jit_mov_rr32(b, JREG_RDI, JREG_RSI);
    jit_sub_rr32(b, JREG_RDI, JREG_RAX);         /* final_fp */
    jit_cmp_rr32(b, JREG_RDI, JREG_RCX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    jit_mov_mr32(b, JREG_RSP, 24, JREG_RDI);     /* save final_fp */

    jit_mov_rr32(b, JREG_RDI, JREG_RSI);
    jit_sub_rr32(b, JREG_RDI, JREG_RCX);         /* cur_fp - sc_lower */
    jit_cmp_ri32(b, JREG_RDI, 127);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));

    jit_mov_rm32(b, JREG_R9, JREG_RSP, 32);      /* final disp */
    jit_test_rr32(b, JREG_R9, JREG_R9);
    uint32_t j_dr_eff = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_R9, 1);
    uint32_t j_dr_val = jit_jcc_rel32_ph(b, JCC_E);
    /* Final MULTIPLE (3) */
    jit_cmp_ri32(b, JREG_RDI, 111);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_xor_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_OVERFLOW);
    jit_test_ri32(b, JREG_RAX, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
    jit_lea_disp32(b, JREG_RAX, JREG_RSI, 1);
    jit_xor_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_OVERFLOW);
    jit_test_ri32(b, JREG_RAX, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
    uint32_t j_dr_gfp1 = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_dr_eff, b->pos);
    jit_lea_disp32(b, JREG_RAX, JREG_RSI, -1);
    jit_sub_rr32(b, JREG_RAX, JREG_RCX);
    jit_cmp_ri32(b, JREG_RAX, 128);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    uint32_t j_dr_gfp2 = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_dr_val, b->pos);
    jit_cmp_ri32(b, JREG_RDI, 112);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_xor_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_OVERFLOW);
    jit_test_ri32(b, JREG_RAX, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));

    jit_patch_rel32(b, j_dr_gfp1, b->pos);
    jit_patch_rel32(b, j_dr_gfp2, b->pos);
    jit_mov_rr32(b, JREG_RDI, JREG_RSI);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_rm64_sib(b, JREG_RCX, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE); /* g_fp0 */
    jit_lea_disp32(b, JREG_RDI, JREG_RSI, 1);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_rm64_sib(b, JREG_RAX, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE); /* g_fp1 */
    jit_test_ri32(b, JREG_RAX, 0x38000000U);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

    /* Commit atomically! Mirror intermediate TOS writes if reg_no == ASM_REG_TOS */
    jit_cmp_mi32(b, JREG_RSP, 0, ASM_REG_TOS);
    uint32_t j_dr_com = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_rm32(b, JREG_R9, JREG_RSP, 4);       /* nhops (1..4) */
    uint32_t off_mir = b->pos;
    jit_sub_ri32(b, JREG_R9, 1);
    jit_mov_rm32_sib(b, JREG_RDI, JREG_RSP, JREG_R9, 2U, 8);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE, JREG_R10);
    jit_test_rr32(b, JREG_R9, JREG_R9);
    uint32_t j_mir = jit_jcc_rel32_ph(b, JCC_NE);
    jit_patch_rel32(b, j_mir, off_mir);

    jit_patch_rel32(b, j_dr_com, b->pos);
    jit_mov_rm32(b, JREG_RDI, JREG_RSP, 24);     /* final_fp */
    jit_mov_ri64(b, JREG_R9, ASM_WORD_NO_CDR_MASK);
    jit_and_rr64(b, JREG_RCX, JREG_R9);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_CONT, JREG_RCX);
    jit_mov_mr32(b, JREG_RBX, CPU_OFF_CR, JREG_RAX);
    jit_and_ri32(b, JREG_RAX, 0xFF);
    jit_add_rr32(b, JREG_RAX, JREG_RDI);
    jit_mov_ri64(b, JREG_R9, ASM_TAG_LOCATIVE_HI);
    jit_or_rr64(b, JREG_RAX, JREG_R9);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_LP, JREG_RAX);
    jit_mov_rr32(b, JREG_R14, JREG_RDI);         /* FP = final_fp */

    jit_mov_rm32(b, JREG_R9, JREG_RSP, 32);      /* final disp */
    jit_test_rr32(b, JREG_R9, JREG_R9);
    uint32_t j_dr_deff = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_R9, 1);
    uint32_t j_dr_dval = jit_jcc_rel32_ph(b, JCC_E);
    /* Final MULTIPLE (3) */
    jit_mov_rr32(b, JREG_RDI, JREG_RSI);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE, JREG_R10);
    jit_lea_disp32(b, JREG_R13, JREG_RSI, 1);
    jit_mov_ri64(b, JREG_R12, ASM_TAG_FIXNUM_HI | 1ULL);
    jit_mov_rr32(b, JREG_RDI, JREG_R13);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
    uint32_t j_dr_end1 = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_dr_end1, off_chain_tail);

    jit_patch_rel32(b, j_dr_deff, b->pos);
    jit_lea_disp32(b, JREG_R13, JREG_RSI, -1);
    jit_mov_rr32(b, JREG_RDI, JREG_R13);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_rm64_sib(b, JREG_R12, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE);
    uint32_t j_dr_end2 = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_dr_end2, off_chain_tail);

    jit_patch_rel32(b, j_dr_dval, b->pos);
    jit_mov_rr32(b, JREG_R13, JREG_RSI);
    jit_mov_rr64(b, JREG_R12, JREG_R10);
    jit_mov_rr32(b, JREG_RDI, JREG_R13);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
    uint32_t j_dr_end3 = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_dr_end3, off_chain_tail);

    jbf_patch_all(b, &lb, off_slow_bail);
    return entry;
}

/*
 * stub_return_multiple (TAIL-JMP): %edx=18-bit hw, %r8d=(k<<16)|slot_idx
 * Mirrors .L_op_return_multiple (IMM/SP-pop 0..16, EFFECT/VALUE/MULTIPLE + 1-hop RETURN).
 * Preserves %r8 until final commit!
 */
static uint32_t emit_stub_return_multiple(IvoryJitBuf *b, uint32_t off_cross_page_chk_irq,
                                          uint32_t off_slow_bail) {
    jb_align16(b);
    uint32_t entry = b->pos;
    JbFixList lb = { {0}, 0U, false };

    jit_mov_rr32(b, JREG_RAX, JREG_RDX);
    jit_shr_ri32(b, JREG_RAX, 8U);
    jit_and_ri32(b, JREG_RAX, 3);                /* mode */
    jit_movzx_r32_r8(b, JREG_RCX, JREG_RDX);     /* offset */
    jit_mov_ri32(b, JREG_RDI, 0U);               /* is_sp_pop = 0 */
    jit_cmp_ri32(b, JREG_RAX, 3);                /* IVORY_ADDR_IMMEDIATE */
    uint32_t j_got_cnt = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RAX, 2);                /* IVORY_ADDR_SP */
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
    jit_test_rr32(b, JREG_RCX, JREG_RCX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

    /* SP-pop: peek TOS fixnum count */
    jit_mov_rr32(b, JREG_RAX, JREG_R13);
    jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RAX, 128);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rr64(b, JREG_RAX, JREG_R12);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_FIXNUM);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
    jit_mov_rr32(b, JREG_RCX, JREG_R12);         /* count */
    jit_mov_ri32(b, JREG_RDI, 1U);               /* is_sp_pop = 1 */

    jit_patch_rel32(b, j_got_cnt, b->pos);
    jit_cmp_ri32(b, JREG_RCX, 16);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_A));
    jit_mov_mr32(b, JREG_RSP, 0, JREG_RCX);      /* count */
    jit_mov_mr32(b, JREG_RSP, 4, JREG_RDI);      /* is_sp_pop */

    /* src_base = cur_sp - is_sp_pop - count + 1 */
    jit_mov_rr32(b, JREG_RAX, JREG_R13);
    jit_sub_rr32(b, JREG_RAX, JREG_RDI);
    jit_sub_rr32(b, JREG_RAX, JREG_RCX);
    jit_add_ri32(b, JREG_RAX, 1);
    jit_mov_mr32(b, JREG_RSP, 8, JREG_RAX);      /* src_base */
    jit_test_rr32(b, JREG_RCX, JREG_RCX);
    uint32_t j_cnt0 = jit_jcc_rel32_ph(b, JCC_E);
    jit_mov_rr32(b, JREG_RDX, JREG_R13);
    jit_sub_rm32(b, JREG_RDX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RDX, 128);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_sub_rr32(b, JREG_RAX, JREG_R14);
    jit_cmp_ri32(b, JREG_RAX, 128);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));

    jit_patch_rel32(b, j_cnt0, b->pos);
    jit_mov_rm32(b, JREG_R9, JREG_RBX, CPU_OFF_CR);
    jit_test_ri32(b, JREG_R9, 0x07000000U);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
    jit_mov_rr32(b, JREG_RAX, JREG_R9);
    jit_shr_ri32(b, JREG_RAX, 18U);
    jit_and_ri32(b, JREG_RAX, 3);                /* disp */
    jit_cmp_ri32(b, JREG_RAX, 2);
    uint32_t j_disp_ret = jit_jcc_rel32_ph(b, JCC_E);
    jit_mov_mr32(b, JREG_RSP, 20, JREG_RAX);     /* disp (0/1/3) */

    /* Single-hop EFFECT/VALUE/MULTIPLE */
    jit_mov_rm64(b, JREG_R11, JREG_RBX, CPU_OFF_CONT);
    jit_mov_rr64(b, JREG_RAX, JREG_R11);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_sub_ri32(b, JREG_RAX, ASM_DTP_EVEN_PC);
    jit_cmp_ri32(b, JREG_RAX, 1);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_A));
    jit_mov_rr32(b, JREG_RDX, JREG_RAX);         /* next_phase */

    jit_mov_rr32(b, JREG_RAX, JREG_R9);
    jit_shr_ri32(b, JREG_RAX, 9U);
    jit_and_ri32(b, JREG_RAX, 0xFF);
    jit_mov_rr32(b, JREG_RSI, JREG_R14);
    jit_sub_rr32(b, JREG_RSI, JREG_RAX);         /* new_fp */
    jit_mov_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_rr32(b, JREG_RSI, JREG_RAX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    jit_mov_rr32(b, JREG_RDI, JREG_R14);
    jit_sub_rr32(b, JREG_RDI, JREG_RAX);         /* fp - sc_lower */
    jit_cmp_ri32(b, JREG_RDI, 127);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));

    jit_mov_rm32(b, JREG_R10, JREG_RSP, 20);     /* disp */
    jit_test_rr32(b, JREG_R10, JREG_R10);
    uint32_t j_chk_eff = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_R10, 1);
    uint32_t j_chk_val = jit_jcc_rel32_ph(b, JCC_E);
    /* MULTIPLE (3) */
    jit_lea_sib32(b, JREG_R9, JREG_RDI, JREG_RCX, 0U, 0);
    jit_cmp_ri32(b, JREG_R9, 112);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rm32(b, JREG_R9, JREG_RBX, CPU_OFF_SC_OVERFLOW);
    jit_mov_rr32(b, JREG_RAX, JREG_R14);
    jit_xor_rr32(b, JREG_RAX, JREG_R9);
    jit_test_ri32(b, JREG_RAX, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
    jit_and_ri32(b, JREG_R9, 0x7C);
    jit_sub_rr32(b, JREG_R9, JREG_R14);
    jit_and_ri32(b, JREG_R9, 0x7F);
    jit_lea_disp32(b, JREG_RAX, JREG_RCX, 1);
    jit_cmp_rr32(b, JREG_R9, JREG_RAX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    uint32_t j_rf1 = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_chk_eff, b->pos);
    jit_lea_disp32(b, JREG_R9, JREG_R14, -1);
    jit_sub_rr32(b, JREG_R9, JREG_RAX);
    jit_cmp_ri32(b, JREG_R9, 128);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    uint32_t j_rf2 = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_chk_val, b->pos);
    jit_cmp_ri32(b, JREG_RDI, 112);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rr32(b, JREG_RAX, JREG_R14);
    jit_xor_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_OVERFLOW);
    jit_test_ri32(b, JREG_RAX, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));

    jit_patch_rel32(b, j_rf1, b->pos);
    jit_patch_rel32(b, j_rf2, b->pos);
    jit_mov_rr32(b, JREG_RDI, JREG_R14);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_rm64_sib(b, JREG_R9, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE);  /* fp0 */
    jit_lea_disp32(b, JREG_RDI, JREG_R14, 1);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_rm64_sib(b, JREG_RAX, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE); /* fp1 */
    jit_test_ri32(b, JREG_RAX, 0x38000000U);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

    /* Commit caller frame */
    jit_mov_ri64(b, JREG_RDI, ASM_WORD_NO_CDR_MASK);
    jit_and_rr64(b, JREG_R9, JREG_RDI);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_CONT, JREG_R9);
    jit_mov_mr32(b, JREG_RBX, CPU_OFF_CR, JREG_RAX);
    jit_and_ri32(b, JREG_RAX, 0xFF);
    jit_add_rr32(b, JREG_RAX, JREG_RSI);
    jit_mov_ri64(b, JREG_RDI, ASM_TAG_LOCATIVE_HI);
    jit_or_rr64(b, JREG_RAX, JREG_RDI);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_LP, JREG_RAX);

    jit_test_rr32(b, JREG_R10, JREG_R10);
    uint32_t j_do_eff = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_R10, 1);
    uint32_t j_do_val = jit_jcc_rel32_ph(b, JCC_E);

    /* MULTIPLE (3): copy count words src_base -> fp_vma, push FIXNUM(count) */
    jit_mov_rr32(b, JREG_RDI, JREG_R14);
    jit_test_rr32(b, JREG_RCX, JREG_RCX);
    uint32_t j_m0 = jit_jcc_rel32_ph(b, JCC_E);
    jit_mov_rm32(b, JREG_R9, JREG_RSP, 8);       /* src = src_base */
    jit_mov_ri64(b, JREG_R10, ASM_WORD_NO_CDR_MASK);
    uint32_t off_mloop = b->pos;
    jit_mov_rr32(b, JREG_RAX, JREG_R9);
    jit_and_ri32(b, JREG_RAX, 127);
    jit_mov_rm64_sib(b, JREG_RAX, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE);
    jit_and_rr64(b, JREG_RAX, JREG_R10);
    jit_mov_mr32(b, JREG_RSP, 32, JREG_RDI);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE, JREG_RAX);
    jit_mov_rm32(b, JREG_RDI, JREG_RSP, 32);
    jit_add_ri32(b, JREG_R9, 1);
    jit_add_ri32(b, JREG_RDI, 1);
    jit_sub_ri32(b, JREG_RCX, 1);
    uint32_t j_mloop = jit_jcc_rel32_ph(b, JCC_NE);
    jit_patch_rel32(b, j_mloop, off_mloop);

    jit_patch_rel32(b, j_m0, b->pos);
    jit_mov_rm32(b, JREG_RAX, JREG_RSP, 0);      /* count */
    jit_mov_ri64(b, JREG_R12, ASM_TAG_FIXNUM_HI);
    jit_or_rr64(b, JREG_R12, JREG_RAX);
    jit_mov_rr32(b, JREG_R13, JREG_RDI);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
    jit_mov_rr32(b, JREG_R14, JREG_RSI);
    uint32_t j_end1 = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_do_eff, b->pos);
    jit_lea_disp32(b, JREG_R13, JREG_R14, -1);
    jit_mov_rr32(b, JREG_R14, JREG_RSI);
    jit_mov_rr32(b, JREG_RDI, JREG_R13);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_rm64_sib(b, JREG_R12, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE);
    uint32_t j_end2 = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_do_val, b->pos);
    jit_mov_ri64(b, JREG_R12, ASM_WORD_NIL);
    jit_test_rr32(b, JREG_RCX, JREG_RCX);
    uint32_t j_v0 = jit_jcc_rel32_ph(b, JCC_E);
    jit_mov_rm32(b, JREG_RDI, JREG_RSP, 8);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_rm64_sib(b, JREG_R12, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE);
    jit_mov_ri64(b, JREG_RAX, ASM_WORD_NO_CDR_MASK);
    jit_and_rr64(b, JREG_R12, JREG_RAX);
    jit_patch_rel32(b, j_v0, b->pos);
    jit_mov_rr32(b, JREG_R13, JREG_R14);
    jit_mov_rr32(b, JREG_R14, JREG_RSI);
    jit_mov_rr32(b, JREG_RDI, JREG_R13);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE, JREG_R12);

    uint32_t off_chain_tail = b->pos;
    jit_patch_rel32(b, j_end1, off_chain_tail);
    jit_patch_rel32(b, j_end2, off_chain_tail);
    jit_shr_ri32(b, JREG_R8, 16U);
    jit_add_ri32(b, JREG_R8, 1);
    jit_sub_rr64(b, JREG_R15, JREG_R8);
    jit_mov_rr32(b, JREG_RAX, JREG_R11);
    jit_mov_rr32(b, JREG_RCX, JREG_RDX);
    uint32_t j_cp = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_cp, off_cross_page_chk_irq);

    /* ---- Atomic 1-hop IVORY_DISP_RETURN (2) ---- */
    jit_patch_rel32(b, j_disp_ret, b->pos);
    jit_mov_rr32(b, JREG_RAX, JREG_R9);
    jit_shr_ri32(b, JREG_RAX, 9U);
    jit_and_ri32(b, JREG_RAX, 0xFF);             /* caller_frame_size */
    jit_cmp_ri32(b, JREG_RAX, 2);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    jit_mov_rr32(b, JREG_RSI, JREG_R14);
    jit_sub_rr32(b, JREG_RSI, JREG_RAX);         /* caller_fp */
    jit_mov_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_rr32(b, JREG_RSI, JREG_RAX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    jit_mov_rr32(b, JREG_RDI, JREG_R14);
    jit_sub_rr32(b, JREG_RDI, JREG_RAX);
    jit_cmp_ri32(b, JREG_RDI, 127);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));

    /* Pre-check intermediate staging pushes (stage_pushes = count + is_sp_pop) at fp_vma */
    jit_mov_rm32(b, JREG_RDX, JREG_RSP, 0);
    jit_add_rm32(b, JREG_RDX, JREG_RSP, 4);      /* stage_pushes */
    jit_test_rr32(b, JREG_RDX, JREG_RDX);
    uint32_t j_sp0 = jit_jcc_rel32_ph(b, JCC_E);
    jit_lea_sib32(b, JREG_R9, JREG_RDI, JREG_RDX, 0U, -1);
    jit_cmp_ri32(b, JREG_R9, 112);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rm32(b, JREG_R9, JREG_RBX, CPU_OFF_SC_OVERFLOW);
    jit_mov_rr32(b, JREG_RCX, JREG_R14);
    jit_xor_rr32(b, JREG_RCX, JREG_R9);
    jit_test_ri32(b, JREG_RCX, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
    jit_and_ri32(b, JREG_R9, 0x7C);
    jit_sub_rr32(b, JREG_R9, JREG_R14);
    jit_and_ri32(b, JREG_R9, 0x7F);
    jit_cmp_rr32(b, JREG_R9, JREG_RDX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));

    jit_patch_rel32(b, j_sp0, b->pos);
    jit_mov_rr32(b, JREG_RDI, JREG_R14);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_rm64_sib(b, JREG_R11, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE); /* final_next_pc */
    jit_lea_disp32(b, JREG_RDI, JREG_R14, 1);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_rm64_sib(b, JREG_R9, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE);  /* caller_cr */
    jit_test_ri32(b, JREG_R9, 0x3F000000U);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

    jit_mov_rr32(b, JREG_R10, JREG_R9);
    jit_shr_ri32(b, JREG_R10, 18U);
    jit_and_ri32(b, JREG_R10, 3);                /* caller_disp */
    jit_cmp_ri32(b, JREG_R10, 2);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));    /* 2-hop RETURN_MULTIPLE -> C */
    jit_mov_mr32(b, JREG_RSP, 20, JREG_R10);

    jit_mov_rr64(b, JREG_RCX, JREG_R11);
    jit_shr_ri64(b, JREG_RCX, 32U);
    jit_and_ri32(b, JREG_RCX, 0x3F);
    jit_sub_ri32(b, JREG_RCX, ASM_DTP_EVEN_PC);
    jit_cmp_ri32(b, JREG_RCX, 1);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_A));
    jit_mov_rr32(b, JREG_RDX, JREG_RCX);         /* final_phase */

    jit_mov_rr32(b, JREG_RCX, JREG_R9);
    jit_shr_ri32(b, JREG_RCX, 9U);
    jit_and_ri32(b, JREG_RCX, 0xFF);
    jit_mov_rr32(b, JREG_RDI, JREG_RSI);
    jit_sub_rr32(b, JREG_RDI, JREG_RCX);         /* grand_fp */
    jit_cmp_rr32(b, JREG_RDI, JREG_RAX);         /* %eax still == sc_lower! */
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    jit_mov_mr32(b, JREG_RSP, 12, JREG_RDI);     /* grand_fp */
    jit_mov_rr32(b, JREG_RDI, JREG_RSI);
    jit_sub_rr32(b, JREG_RDI, JREG_RAX);         /* caller_fp - sc_lower */
    jit_cmp_ri32(b, JREG_RDI, 127);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));

    jit_test_rr32(b, JREG_R10, JREG_R10);
    uint32_t j_dr_ce = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_R10, 1);
    uint32_t j_dr_cv = jit_jcc_rel32_ph(b, JCC_E);
    /* Caller MULTIPLE (3) */
    jit_mov_rm32(b, JREG_RCX, JREG_RSP, 0);
    jit_lea_sib32(b, JREG_R9, JREG_RDI, JREG_RCX, 0U, 0);
    jit_cmp_ri32(b, JREG_R9, 112);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rm32(b, JREG_R9, JREG_RBX, CPU_OFF_SC_OVERFLOW);
    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_xor_rr32(b, JREG_RAX, JREG_R9);
    jit_test_ri32(b, JREG_RAX, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
    jit_and_ri32(b, JREG_R9, 0x7C);
    jit_sub_rr32(b, JREG_R9, JREG_RSI);
    jit_and_ri32(b, JREG_R9, 0x7F);
    jit_add_ri32(b, JREG_RCX, 1);
    jit_cmp_rr32(b, JREG_R9, JREG_RCX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    uint32_t j_dr_g1 = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_dr_ce, b->pos);
    jit_lea_disp32(b, JREG_R9, JREG_RSI, -1);
    jit_sub_rr32(b, JREG_R9, JREG_RAX);
    jit_cmp_ri32(b, JREG_R9, 128);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    uint32_t j_dr_g2 = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_dr_cv, b->pos);
    jit_cmp_ri32(b, JREG_RDI, 112);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_xor_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_OVERFLOW);
    jit_test_ri32(b, JREG_RAX, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));

    jit_patch_rel32(b, j_dr_g1, b->pos);
    jit_patch_rel32(b, j_dr_g2, b->pos);
    jit_mov_rr32(b, JREG_RDI, JREG_RSI);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_rm64_sib(b, JREG_RAX, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE);
    jit_mov_mr64(b, JREG_RSP, 24, JREG_RAX);     /* g_fp0 */
    jit_lea_disp32(b, JREG_RDI, JREG_RSI, 1);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_rm64_sib(b, JREG_RAX, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE);
    jit_test_ri32(b, JREG_RAX, 0x38000000U);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
    jit_mov_mr32(b, JREG_RSP, 16, JREG_RAX);     /* g_fp1 */

    /* Commit atomically! Step 1: stage values at fp_vma */
    jit_mov_rm32(b, JREG_RCX, JREG_RSP, 0);      /* count */
    jit_mov_rr32(b, JREG_RDI, JREG_R14);         /* dst = fp_vma */
    jit_test_rr32(b, JREG_RCX, JREG_RCX);
    uint32_t j_st0 = jit_jcc_rel32_ph(b, JCC_E);
    jit_mov_rm32(b, JREG_R9, JREG_RSP, 8);       /* src = src_base */
    jit_mov_ri64(b, JREG_R10, ASM_WORD_NO_CDR_MASK);
    uint32_t off_sloop = b->pos;
    jit_mov_rr32(b, JREG_RAX, JREG_R9);
    jit_and_ri32(b, JREG_RAX, 127);
    jit_mov_rm64_sib(b, JREG_RAX, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE);
    jit_and_rr64(b, JREG_RAX, JREG_R10);
    jit_mov_mr32(b, JREG_RSP, 32, JREG_RDI);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE, JREG_RAX);
    jit_mov_rm32(b, JREG_RDI, JREG_RSP, 32);
    jit_add_ri32(b, JREG_R9, 1);
    jit_add_ri32(b, JREG_RDI, 1);
    jit_sub_ri32(b, JREG_RCX, 1);
    uint32_t j_sloop = jit_jcc_rel32_ph(b, JCC_NE);
    jit_patch_rel32(b, j_sloop, off_sloop);

    jit_patch_rel32(b, j_st0, b->pos);
    jit_cmp_mi32(b, JREG_RSP, 4, 0);             /* is_sp_pop? */
    uint32_t j_nst = jit_jcc_rel32_ph(b, JCC_E);
    jit_mov_rm32(b, JREG_RAX, JREG_RSP, 0);
    jit_mov_ri64(b, JREG_R10, ASM_TAG_FIXNUM_HI);
    jit_or_rr64(b, JREG_RAX, JREG_R10);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE, JREG_RAX);

    /* Step 2: commit grandparent frame */
    jit_patch_rel32(b, j_nst, b->pos);
    jit_mov_rm64(b, JREG_RCX, JREG_RSP, 24);     /* g_fp0 */
    jit_mov_ri64(b, JREG_R10, ASM_WORD_NO_CDR_MASK);
    jit_and_rr64(b, JREG_RCX, JREG_R10);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_CONT, JREG_RCX);
    jit_mov_rm32(b, JREG_RAX, JREG_RSP, 16);     /* g_fp1 */
    jit_mov_mr32(b, JREG_RBX, CPU_OFF_CR, JREG_RAX);
    jit_and_ri32(b, JREG_RAX, 0xFF);
    jit_mov_rm32(b, JREG_RDI, JREG_RSP, 12);     /* grand_fp */
    jit_add_rr32(b, JREG_RAX, JREG_RDI);
    jit_mov_ri64(b, JREG_R10, ASM_TAG_LOCATIVE_HI);
    jit_or_rr64(b, JREG_RAX, JREG_R10);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_LP, JREG_RAX);

    /* Step 3: deliver values at caller_fp (%esi) from staged fp_vma (%r14d) */
    jit_mov_rm32(b, JREG_RCX, JREG_RSP, 20);     /* caller_disp */
    jit_test_rr32(b, JREG_RCX, JREG_RCX);
    uint32_t j_dr_de = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RCX, 1);
    uint32_t j_dr_dv = jit_jcc_rel32_ph(b, JCC_E);

    /* MULTIPLE (3) */
    jit_mov_rm32(b, JREG_RCX, JREG_RSP, 0);      /* count */
    jit_mov_rr32(b, JREG_R9, JREG_R14);          /* src = fp_vma (already CDR=0) */
    jit_mov_rr32(b, JREG_R14, JREG_RDI);         /* FP = grand_fp */
    jit_mov_rr32(b, JREG_RDI, JREG_RSI);         /* dst = caller_fp */
    jit_test_rr32(b, JREG_RCX, JREG_RCX);
    uint32_t j_dm0 = jit_jcc_rel32_ph(b, JCC_E);
    uint32_t off_dmloop = b->pos;
    jit_mov_rr32(b, JREG_RAX, JREG_R9);
    jit_and_ri32(b, JREG_RAX, 127);
    jit_mov_rm64_sib(b, JREG_R10, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE);
    jit_mov_rr32(b, JREG_RAX, JREG_RDI);
    jit_and_ri32(b, JREG_RAX, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE, JREG_R10);
    jit_add_ri32(b, JREG_R9, 1);
    jit_add_ri32(b, JREG_RDI, 1);
    jit_sub_ri32(b, JREG_RCX, 1);
    uint32_t j_dmloop = jit_jcc_rel32_ph(b, JCC_NE);
    jit_patch_rel32(b, j_dmloop, off_dmloop);

    jit_patch_rel32(b, j_dm0, b->pos);
    jit_mov_rm32(b, JREG_RAX, JREG_RSP, 0);
    jit_mov_ri64(b, JREG_R12, ASM_TAG_FIXNUM_HI);
    jit_or_rr64(b, JREG_R12, JREG_RAX);
    jit_mov_rr32(b, JREG_R13, JREG_RDI);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
    uint32_t j_dr_fin1 = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_dr_fin1, off_chain_tail);

    jit_patch_rel32(b, j_dr_de, b->pos);
    jit_mov_rr32(b, JREG_R14, JREG_RDI);
    jit_lea_disp32(b, JREG_R13, JREG_RSI, -1);
    jit_mov_rr32(b, JREG_RDI, JREG_R13);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_rm64_sib(b, JREG_R12, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE);
    uint32_t j_dr_fin2 = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_dr_fin2, off_chain_tail);

    jit_patch_rel32(b, j_dr_dv, b->pos);
    jit_mov_ri64(b, JREG_R12, ASM_WORD_NIL);
    jit_cmp_mi32(b, JREG_RSP, 0, 0);
    uint32_t j_dv0 = jit_jcc_rel32_ph(b, JCC_E);
    jit_mov_rr32(b, JREG_RAX, JREG_R14);
    jit_and_ri32(b, JREG_RAX, 127);
    jit_mov_rm64_sib(b, JREG_R12, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE);
    jit_patch_rel32(b, j_dv0, b->pos);
    jit_mov_rr32(b, JREG_R14, JREG_RDI);
    jit_mov_rr32(b, JREG_R13, JREG_RSI);
    jit_mov_rr32(b, JREG_RDI, JREG_R13);
    jit_and_ri32(b, JREG_RDI, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RDI, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
    uint32_t j_dr_fin3 = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_dr_fin3, off_chain_tail);

    jbf_patch_all(b, &lb, off_slow_bail);
    return entry;
}

/*
 * stub_block_write_pair (CALL): %edi=bar_idx (0..3), %esi=bar_inc (0..2),
 *   %r9=val1, %r10=val2, %r11d=total_pops (0..2), %r8d=(k1<<16)|slot1
 * Writes val1 to BAR[edi] and val2 to BAR[edi]+1 sharing 1 Map-Cache/Z31/Bank/io_sram
 * lookup, 1 dcache PPN check & 1 dirty-bitmap mark. Leaves cpu->memory_data unchanged!
 * Preserves %r8!
 */
static uint32_t emit_stub_block_write_pair(IvoryJitBuf *b, uint32_t off_call_bail) {
    jb_align16(b);
    uint32_t entry = b->pos;
    JbFixList lb    = { {0}, 0U, false };
    JbFixList dchks = { {0}, 0U, false };
    JbFixList dones = { {0}, 0U, false };

    jit_mov_ri64(b, JREG_RAX, ASM_WORD_MASK);
    jit_and_rr64(b, JREG_R9, JREG_RAX);
    jit_and_rr64(b, JREG_R10, JREG_RAX);
    jit_mov_mr64(b, JREG_RSP, 8, JREG_R9);        /* val1 */
    jit_mov_mr64(b, JREG_RSP, 16, JREG_R10);      /* val2 */
    jit_mov_mr32(b, JREG_RSP, 24, JREG_RDI);      /* bar_idx */
    jit_mov_mr32(b, JREG_RSP, 28, JREG_RSI);      /* bar_inc */

    /* If total_pops > 0, verify cur_sp and cur_sp - total_pops are both in SC */
    jit_test_rr32(b, JREG_R11, JREG_R11);
    uint32_t j_nosp = jit_jcc_rel32_ph(b, JCC_E);
    jit_mov_rr32(b, JREG_RAX, JREG_R13);
    jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RAX, 128);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_cmp_rr32(b, JREG_RAX, JREG_R11);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    jit_patch_rel32(b, j_nosp, b->pos);

    /* Load BAR[bar_idx] & require (bar_ptr & 0xFF) < 255 (same 256-word page!) */
    jit_mov_rm64_sib(b, JREG_R9, JREG_RBX, JREG_RDI, 3U, CPU_OFF_BAR0);
    jit_mov_rr32(b, JREG_RAX, JREG_R9);
    jit_and_ri32(b, JREG_RAX, 0xFF);
    jit_cmp_ri32(b, JREG_RAX, 255);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));

    jit_mov_rm64(b, JREG_RCX, JREG_RBX, CPU_OFF_MEM);
    jit_mov_rr64(b, JREG_RAX, JREG_R9);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_mov_rr32(b, JREG_RSI, JREG_R9);           /* %esi = bar_ptr */
    jit_mov_rr64(b, JREG_R9, JREG_RCX);           /* %r9  = IvoryMem *mem */
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_PHYS_ADDR);
    uint32_t j_phys = jit_jcc_rel32_ph(b, JCC_E);

    /* Virtual BAR: check stack-cache shadow for BOTH bar and bar + 1 */
    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RAX, 128);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    jit_lea_disp32(b, JREG_RAX, JREG_RSI, 1);
    jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RAX, 128);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    jit_cmp_ri32(b, JREG_RSI, (int32_t)0xF8000000U);
    uint32_t j_z31 = jit_jcc_rel32_ph(b, JCC_AE);

    /* Zones 0..30: Map-Cache hit + ephemeral_ref check on BOTH val1 & val2 */
    jit_mov_rr32(b, JREG_RCX, JREG_RSI);
    jit_shr_ri32(b, JREG_RCX, 8U);                /* vpn */
    jit_mov_rr32(b, JREG_RAX, JREG_RCX);
    jit_and_ri32(b, JREG_RAX, 1023);
    jit_lea_sib64(b, JREG_RAX, JREG_RAX, JREG_RAX, 1U, 0);
    jit_shl_ri64(b, JREG_RAX, 3U);
    jit_lea_sib64(b, JREG_RDI, JREG_R9, JREG_RAX, 0U, MEM_OFF_MAP_CACHE); /* mc */
    jit_cmp_rm32(b, JREG_RCX, JREG_RDI, MC_OFF_VPN);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
    jit_mov_rm32(b, JREG_RAX, JREG_RDI, MC_OFF_MODIFIED);
    jit_and_ri32(b, JREG_RAX, (int32_t)0xFF00FFFFU);
    jit_cmp_ri32(b, JREG_RAX, (int32_t)0x01000001U);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
    jit_mov_rm64(b, JREG_RDX, JREG_RDI, MC_OFF_HOST_PAGE);
    jit_test_rr64(b, JREG_RDX, JREG_RDX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));

    /* Check ephemeral_group_bit(val1) & ephemeral_group_bit(val2) */
    jit_mov_ri64(b, JREG_RCX, ASM_POINTER_DTP_MASK);
    jit_mov_rm64(b, JREG_R10, JREG_RSP, 8);       /* val1 */
    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_bt_rr64(b, JREG_RCX, JREG_RAX);
    uint32_t j_v1_ok1 = jit_jcc_rel32_ph(b, JCC_AE);
    jit_mov_rr32(b, JREG_RAX, JREG_R10);
    jit_shr_ri32(b, JREG_RAX, 27U);
    jit_test_rr32(b, JREG_RAX, JREG_RAX);
    uint32_t j_v1_ok2 = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_rr32(b, JREG_RAX, JREG_R10);
    jit_shr_ri32(b, JREG_RAX, 24U);
    jit_and_ri32(b, JREG_RAX, 3);
    jit_movzx_rm8(b, JREG_R10, JREG_RDI, MC_OFF_EPH_REF);
    jit_bt_rr32(b, JREG_R10, JREG_RAX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));

    jit_patch_rel32(b, j_v1_ok1, b->pos);
    jit_patch_rel32(b, j_v1_ok2, b->pos);
    jit_mov_rm64(b, JREG_R10, JREG_RSP, 16);      /* val2 */
    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_bt_rr64(b, JREG_RCX, JREG_RAX);
    uint32_t j_v2_ok1 = jit_jcc_rel32_ph(b, JCC_AE);
    jit_mov_rr32(b, JREG_RAX, JREG_R10);
    jit_shr_ri32(b, JREG_RAX, 27U);
    jit_test_rr32(b, JREG_RAX, JREG_RAX);
    uint32_t j_v2_ok2 = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_rr32(b, JREG_RAX, JREG_R10);
    jit_shr_ri32(b, JREG_RAX, 24U);
    jit_and_ri32(b, JREG_RAX, 3);
    jit_movzx_rm8(b, JREG_R10, JREG_RDI, MC_OFF_EPH_REF);
    jit_bt_rr32(b, JREG_R10, JREG_RAX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));

    jit_patch_rel32(b, j_v2_ok1, b->pos);
    jit_patch_rel32(b, j_v2_ok2, b->pos);
    jit_and_ri32(b, JREG_RSI, 0xFF);
    jit_lea_sib64(b, JREG_RDX, JREG_RDX, JREG_RSI, 3U, 0); /* host_slot */
    jit_mov_rm32(b, JREG_RAX, JREG_RDI, MC_OFF_PPN);
    jit_shl_ri32(b, JREG_RAX, 8U);
    jit_or_rr32(b, JREG_RSI, JREG_RAX);           /* %esi = pma */
    jbf_add(&dchks, jit_jmp_rel32_ph(b));

    /* Zone 31 RAM: check pma + 1 < ram_words */
    jit_patch_rel32(b, j_z31, b->pos);
    jit_and_ri32(b, JREG_RSI, 0x07FFFFFF);
    jit_lea_disp32(b, JREG_RAX, JREG_RSI, 1);
    jit_cmp_rm32(b, JREG_RAX, JREG_R9, MEM_OFF_RAM_WORDS);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rm64(b, JREG_RDX, JREG_R9, MEM_OFF_RAM);
    jit_test_rr64(b, JREG_RDX, JREG_RDX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
    jit_lea_sib64(b, JREG_RDX, JREG_RDX, JREG_RSI, 3U, 0);
    jbf_add(&dchks, jit_jmp_rel32_ph(b));

    /* Physical RAM / Exp Banks 1..3 / IO_SRAM */
    jit_patch_rel32(b, j_phys, b->pos);
    jit_lea_disp32(b, JREG_RAX, JREG_RSI, 1);
    jit_cmp_rm32(b, JREG_RAX, JREG_R9, MEM_OFF_RAM_WORDS);
    uint32_t j_pexp = jit_jcc_rel32_ph(b, JCC_AE);
    jit_mov_rm64(b, JREG_RDX, JREG_R9, MEM_OFF_RAM);
    jit_test_rr64(b, JREG_RDX, JREG_RDX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
    jit_lea_sib64(b, JREG_RDX, JREG_RDX, JREG_RSI, 3U, 0);
    jbf_add(&dchks, jit_jmp_rel32_ph(b));

    jit_patch_rel32(b, j_pexp, b->pos);
    jit_lea_disp32(b, JREG_RAX, JREG_RSI, -0x10000000);
    jit_cmp_ri32(b, JREG_RAX, 0x30000000);
    uint32_t j_pio = jit_jcc_rel32_ph(b, JCC_AE);
    jit_mov_rm64(b, JREG_RDI, JREG_R9, MEM_OFF_BANKS);
    jit_test_rr64(b, JREG_RDI, JREG_RDI);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_shr_ri32(b, JREG_RAX, 28U);
    jit_shl_ri64(b, JREG_RAX, 5U);
    jit_add_rr64(b, JREG_RDI, JREG_RAX);
    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_and_ri32(b, JREG_RAX, 0x0FFFFFFF);
    jit_lea_disp32(b, JREG_RCX, JREG_RAX, 1);
    jit_cmp_rm32(b, JREG_RCX, JREG_RDI, BANK_OFF_WORD_COUNT);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rm64(b, JREG_RDX, JREG_RDI, BANK_OFF_WORDS);
    jit_test_rr64(b, JREG_RDX, JREG_RDX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
    jit_lea_sib64(b, JREG_RDX, JREG_RDX, JREG_RAX, 3U, 0);
    jbf_add(&dchks, jit_jmp_rel32_ph(b));

    jit_patch_rel32(b, j_pio, b->pos);
    jit_lea_disp32(b, JREG_RAX, JREG_RSI, -0x40000000);
    jit_cmp_ri32(b, JREG_RAX, 0xFFFF);            /* off and off+1 < 0x10000 */
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rm64(b, JREG_RDX, JREG_R9, MEM_OFF_IO_SRAM);
    jit_test_rr64(b, JREG_RDX, JREG_RDX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
    jit_mov_rm64(b, JREG_R10, JREG_RSP, 8);
    jit_mov_mr64_sib(b, JREG_RDX, JREG_RAX, 3U, 0, JREG_R10);
    jit_mov_rm64(b, JREG_R10, JREG_RSP, 16);
    jit_mov_mr64_sib(b, JREG_RDX, JREG_RAX, 3U, 8, JREG_R10);
    jbf_add(&dones, jit_jmp_rel32_ph(b));

    /* Single 4-way dcache PPN check for the shared 256-word page */
    jbf_patch_all(b, &dchks, b->pos);
    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_shr_ri32(b, JREG_RAX, 8U);
    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_shr_ri32(b, JREG_RCX, 9U);
    jit_xor_rr32(b, JREG_RCX, JREG_RAX);
    jit_mov_rr32(b, JREG_RDI, JREG_RAX);
    jit_shr_ri32(b, JREG_RDI, 18U);
    jit_xor_rr32(b, JREG_RCX, JREG_RDI);
    jit_and_ri32(b, JREG_RCX, DCACHE_SETS_MASK);
    jit_mov_rm64(b, JREG_RDI, JREG_R9, MEM_OFF_DCACHE);
    jit_shl_ri64(b, JREG_RCX, 4U);
    jit_add_rr64(b, JREG_RDI, JREG_RCX);
    for (int32_t w = 0; w < 4; w++) {
        jit_mov_rm32(b, JREG_RCX, JREG_RDI, w * 4);
        jit_and_ri32(b, JREG_RCX, (int32_t)(~DCACHE_TT_FLAG));
        jit_cmp_rr32(b, JREG_RCX, JREG_RAX);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
    }

    /* Commit BOTH words & single dirty-bitmap mark */
    jit_mov_rm64(b, JREG_RAX, JREG_RSP, 8);
    jit_mov_mr64(b, JREG_RDX, 0, JREG_RAX);
    jit_mov_rm64(b, JREG_RAX, JREG_RSP, 16);
    jit_mov_mr64(b, JREG_RDX, 8, JREG_RAX);

    jit_cmp_rm32(b, JREG_RSI, JREG_R9, MEM_OFF_RAM_WORDS);
    uint32_t j_mrd_exp = jit_jcc_rel32_ph(b, JCC_AE);
    jit_mov_rm64(b, JREG_RDI, JREG_R9, MEM_OFF_RAM_DIRTY_BM);
    jit_test_rr64(b, JREG_RDI, JREG_RDI);
    jbf_add(&dones, jit_jcc_rel32_ph(b, JCC_E));
    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_shr_ri32(b, JREG_RAX, 8U);
    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_shr_ri32(b, JREG_RCX, 6U);
    jit_cmp_rm32(b, JREG_RCX, JREG_R9, MEM_OFF_RAM_DIRTY_WORDS);
    jbf_add(&dones, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_ri32(b, JREG_RSI, 1U);
    jb_shlx64(b, JREG_RSI, JREG_RSI, JREG_RAX);
    jb_or_mr64_sib(b, JREG_RDI, JREG_RCX, 3U, 0, JREG_RSI);
    jbf_add(&dones, jit_jmp_rel32_ph(b));

    jit_patch_rel32(b, j_mrd_exp, b->pos);
    jit_mov_rm64(b, JREG_RDI, JREG_R9, MEM_OFF_BANKS);
    jit_test_rr64(b, JREG_RDI, JREG_RDI);
    jbf_add(&dones, jit_jcc_rel32_ph(b, JCC_E));
    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_shr_ri32(b, JREG_RAX, 28U);
    jit_shl_ri64(b, JREG_RAX, 5U);
    jit_add_rr64(b, JREG_RDI, JREG_RAX);
    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_and_ri32(b, JREG_RAX, 0x0FFFFFFF);
    jit_cmp_rm32(b, JREG_RAX, JREG_RDI, BANK_OFF_WORD_COUNT);
    jbf_add(&dones, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rm64(b, JREG_RCX, JREG_RDI, BANK_OFF_DIRTY_BM);
    jit_test_rr64(b, JREG_RCX, JREG_RCX);
    jbf_add(&dones, jit_jcc_rel32_ph(b, JCC_E));
    jit_shr_ri32(b, JREG_RAX, 8U);
    jit_mov_rr32(b, JREG_RSI, JREG_RAX);
    jit_shr_ri32(b, JREG_RSI, 6U);
    jit_cmp_rm32(b, JREG_RSI, JREG_RDI, BANK_OFF_DIRTY_WORDS);
    jbf_add(&dones, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_ri32(b, JREG_RDI, 1U);
    jb_shlx64(b, JREG_RDI, JREG_RDI, JREG_RAX);
    jb_or_mr64_sib(b, JREG_RCX, JREG_RSI, 3U, 0, JREG_RDI);

    /* Update BAR[bar_idx] += bar_inc & commit SP pops */
    jbf_patch_all(b, &dones, b->pos);
    jit_mov_rm32(b, JREG_RCX, JREG_RSP, 24);      /* bar_idx */
    jit_mov_rm32(b, JREG_RAX, JREG_RSP, 28);      /* bar_inc */
    jb_add_mr32_sib(b, JREG_RBX, JREG_RCX, 3U, CPU_OFF_BAR0, JREG_RAX);

    jit_test_rr32(b, JREG_R11, JREG_R11);
    uint32_t j_ret = jit_jcc_rel32_ph(b, JCC_E);
    jit_sub_rr32(b, JREG_R13, JREG_R11);
    jit_mov_rr32(b, JREG_RCX, JREG_R13);
    jit_and_ri32(b, JREG_RCX, 127);
    jit_mov_rm64_sib(b, JREG_R12, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE);
    jit_patch_rel32(b, j_ret, b->pos);
    jit_ret(b);

    jbf_patch_all(b, &lb, off_call_bail);
    return entry;
}

/*
 * stub_p_dpb (CALL, OP_P_DPB 0372): %esi=imm10, %r8d=bail_info
 * Reads ptr from TOS (%r12) & new_byte from stack_cache[(sp-1)&127].
 * Exact parity with isa_sys.c:500-534 & cpu_zen4_loop.S:4128-4176. Preserves %r8!
 */
static uint32_t emit_stub_p_dpb(IvoryJitBuf *b, uint32_t off_rcf_helper,
                                uint32_t off_wrs_helper, uint32_t off_call_bail) {
    jb_align16(b);
    uint32_t entry = b->pos;
    JbFixList lb = { {0}, 0U, false };

    jit_lea_disp32(b, JREG_RCX, JREG_R13, -2);
    jit_sub_rm32(b, JREG_RCX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RCX, 126);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));

    jit_lea_disp32(b, JREG_RAX, JREG_R13, -1);
    jit_and_ri32(b, JREG_RAX, 127);
    jit_mov_rm64_sib(b, JREG_R11, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE); /* new_byte */
    jit_mov_rr64(b, JREG_RAX, JREG_R11);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_FIXNUM);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

    jit_and_ri32(b, JREG_RSI, 0x3FF);             /* imm10 */
    jit_mov_rr64(b, JREG_R9, JREG_R12);           /* ptr */
    jit_mov_ri32(b, JREG_RDI, 11U);               /* IVORY_MEM_RAW_READ */
    uint32_t c_rcf = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_rcf, off_rcf_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    jit_mov_mr64(b, JREG_RSP, 8, JREG_R10);       /* save old_word for memory_data */

    /* Deposit bitfield (pos = imm10 & 31, size = ((imm10 >> 5) & 31) + 1) */
    jit_mov_rr32(b, JREG_RCX, JREG_RSI);
    jit_and_ri32(b, JREG_RCX, 31);                /* pos */
    jit_shr_ri32(b, JREG_RSI, 5U);
    jit_and_ri32(b, JREG_RSI, 31);
    jit_add_ri32(b, JREG_RSI, 1);                 /* size (1..32) */
    jit_mov_ri32(b, JREG_RAX, UINT32_MAX);
    jit_bzhi32(b, JREG_RAX, JREG_RAX, JREG_RSI);  /* mask */
    jit_mov_rr32(b, JREG_RDX, JREG_R11);
    jit_and_rr32(b, JREG_RDX, JREG_RAX);
    jit_shlx32(b, JREG_RAX, JREG_RAX, JREG_RCX);  /* shifted_mask */
    jit_shlx32(b, JREG_RDX, JREG_RDX, JREG_RCX);  /* field */
    jit_not_r32(b, JREG_RAX);
    jit_and_rr32(b, JREG_RAX, JREG_R10);
    jit_or_rr32(b, JREG_RAX, JREG_RDX);           /* new_ptr (zero-extended in %rax) */
    jit_mov_ri64(b, JREG_RCX, UINT64_C(0x000000FF00000000));
    jit_and_rr64(b, JREG_R10, JREG_RCX);
    jit_or_rr64(b, JREG_R10, JREG_RAX);           /* %r10 = modified new_word */

    /* Write modified new_word (checks ephemeral_ref on modified word + dcache + dirty) */
    jit_mov_rr64(b, JREG_R9, JREG_R12);           /* ptr */
    uint32_t c_wrs = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_wrs, off_wrs_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));

    jit_mov_rm64(b, JREG_RAX, JREG_RSP, 8);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_MEMORY_DATA, JREG_RAX);
    jit_sub_ri32(b, JREG_R13, 2);
    jit_mov_rr32(b, JREG_RCX, JREG_R13);
    jit_and_ri32(b, JREG_RCX, 127);
    jit_mov_rm64_sib(b, JREG_R12, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE);
    jit_ret(b);

    jbf_patch_all(b, &lb, off_call_bail);
    return entry;
}

/*
 * stub_memory_read_address (CALL, OP_MEMORY_READ_ADDRESS 0117):
 *   %esi=imm10 (cycle=<9:6>, fixnum_only=<5>, set_cdr_next=<4>), %r8d=bail_info
 *   Reads addr from TOS (%r12), pushes addr with resolved_vma & word.cdr (or CDR_NEXT).
 */
static uint32_t emit_stub_memory_read_address(IvoryJitBuf *b, uint32_t off_rcf_helper,
                                              uint32_t off_call_bail) {
    jb_align16(b);
    uint32_t entry = b->pos;
    JbFixList lb = { {0}, 0U, false };

    jit_lea_disp32(b, JREG_RCX, JREG_R13, -1);
    jit_sub_rm32(b, JREG_RCX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RCX, 111);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rr32(b, JREG_RAX, JREG_R13);
    jit_xor_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_OVERFLOW);
    jit_test_ri32(b, JREG_RAX, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));

    jit_and_ri32(b, JREG_RSI, 0x3FF);
    jit_mov_rr32(b, JREG_RDI, JREG_RSI);
    jit_shr_ri32(b, JREG_RDI, 6U);                /* cycle */
    jit_mov_rr64(b, JREG_R9, JREG_R12);           /* addr */
    uint32_t c_rcf = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_rcf, off_rcf_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));

    jit_test_ri32(b, JREG_RSI, 32U);              /* fixnum_only? */
    uint32_t j_nf = jit_jcc_rel32_ph(b, JCC_E);
    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_FIXNUM);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

    jit_patch_rel32(b, j_nf, b->pos);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_MEMORY_DATA, JREG_R10);
    jit_mov_ri64(b, JREG_RAX, ASM_WORD_NO_CDR_MASK);
    jit_and_rr64(b, JREG_R12, JREG_RAX);          /* keep addr.dtp & addr.pointer (0-hop) */
    jit_test_ri32(b, JREG_RSI, 16U);              /* set_cdr_next? */
    uint32_t j_nc = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_ri64(b, JREG_RAX, ASM_CDR_JUMP_HI);
    jit_and_rr64(b, JREG_R10, JREG_RAX);
    jit_or_rr64(b, JREG_R12, JREG_R10);           /* copy word.cdr_code onto res */

    jit_patch_rel32(b, j_nc, b->pos);
    jit_mov_rr32(b, JREG_RAX, JREG_R13);
    jit_and_ri32(b, JREG_RAX, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
    jit_ret(b);

    jbf_patch_all(b, &lb, off_call_bail);
    return entry;
}

/*
 * stub_memory_write (CALL, OP_MEMORY_WRITE 0234 & OP_P_STORE_CONTENTS 0235):
 *   %r9=addr_word, %r10=val_word, %r11d=is_sp_pop (0|1),
 *   %edi=preserve_cdr (0=OP_MEMORY_WRITE, 1=OP_P_STORE_CONTENTS), %r8d=bail_info
 * Pops (1 + is_sp_pop) words and reloads TOS (%r12). Preserves %r8!
 */
static uint32_t emit_stub_memory_write(IvoryJitBuf *b, uint32_t off_rcf_helper,
                                       uint32_t off_wrs_helper, uint32_t off_call_bail) {
    jb_align16(b);
    uint32_t entry = b->pos;
    JbFixList lb = { {0}, 0U, false };

    jit_lea_disp32(b, JREG_RAX, JREG_R11, 1);     /* pops = 1 or 2 */
    jit_mov_rr32(b, JREG_RCX, JREG_R13);
    jit_sub_rm32(b, JREG_RCX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RCX, 128);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_cmp_rr32(b, JREG_RCX, JREG_RAX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));

    jit_mov_ri64(b, JREG_RAX, ASM_WORD_MASK);
    jit_and_rr64(b, JREG_R10, JREG_RAX);

    jit_test_rr32(b, JREG_RDI, JREG_RDI);
    uint32_t j_psc = jit_jcc_rel32_ph(b, JCC_NE);

    /* OP_MEMORY_WRITE (0234): direct RAW write, memory_data unchanged */
    uint32_t c_wrs1 = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_wrs1, off_wrs_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    uint32_t j_pop = jit_jmp_rel32_ph(b);

    /* OP_P_STORE_CONTENTS (0235): RAW_READ cur -> merge CDR -> RAW write -> memory_data=cur */
    jit_patch_rel32(b, j_psc, b->pos);
    jit_mov_mr64(b, JREG_RSP, 8, JREG_R9);        /* addr */
    jit_mov_mr64(b, JREG_RSP, 16, JREG_R10);      /* val */
    jit_mov_ri32(b, JREG_RDI, 11U);               /* IVORY_MEM_RAW_READ */
    uint32_t c_rcf = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_rcf, off_rcf_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    jit_mov_mr64(b, JREG_RSP, 24, JREG_R10);      /* cur for memory_data */
    jit_mov_ri64(b, JREG_RAX, ASM_CDR_JUMP_HI);
    jit_and_rr64(b, JREG_R10, JREG_RAX);
    jit_mov_rm64(b, JREG_RCX, JREG_RSP, 16);
    jit_mov_ri64(b, JREG_RAX, ASM_WORD_NO_CDR_MASK);
    jit_and_rr64(b, JREG_RCX, JREG_RAX);
    jit_or_rr64(b, JREG_R10, JREG_RCX);
    jit_mov_rm64(b, JREG_R9, JREG_RSP, 8);
    uint32_t c_wrs2 = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_wrs2, off_wrs_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
    jit_mov_rm64(b, JREG_RAX, JREG_RSP, 24);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_MEMORY_DATA, JREG_RAX);

    jit_patch_rel32(b, j_pop, b->pos);
    jit_lea_disp32(b, JREG_RAX, JREG_R11, 1);
    jit_sub_rr32(b, JREG_R13, JREG_RAX);
    jit_mov_rr32(b, JREG_RCX, JREG_R13);
    jit_and_ri32(b, JREG_RCX, 127);
    jit_mov_rm64_sib(b, JREG_R12, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE);
    jit_ret(b);

    jbf_patch_all(b, &lb, off_call_bail);
    return entry;
}

/*
 * stub_block_read_shift (CALL, OP_BLOCK_0..3_READ_SHIFT 0124..0127):
 *   %edi=bar_idx (0..3), %esi=imm10 (0..0x3FF), %r8d=bail_info
 * Exact parity with isa_sys.c:151-230. Preserves %r8!
 */
static uint32_t emit_stub_block_read_shift(IvoryJitBuf *b, uint32_t off_rcf_helper,
                                           uint32_t off_call_bail) {
    jb_align16(b);
    uint32_t entry = b->pos;
    JbFixList lb = { {0}, 0U, false };

    jit_mov_mr32(b, JREG_RSP, 8, JREG_RDI);       /* save bar_idx */
    jit_mov_rm64_sib(b, JREG_R9, JREG_RBX, JREG_RDI, 3U, CPU_OFF_BAR0);
    jit_and_ri32(b, JREG_RSI, 0x3FF);
    jit_mov_rr32(b, JREG_RDI, JREG_RSI);
    jit_shr_ri32(b, JREG_RDI, 6U);                /* cycle */
    uint32_t c_rcf = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_rcf, off_rcf_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));

    jit_test_ri32(b, JREG_RSI, 32U);              /* fixnum_only? */
    uint32_t j_nofix = jit_jcc_rel32_ph(b, JCC_E);
    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_FIXNUM);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
    jit_patch_rel32(b, j_nofix, b->pos);

    /* CHECK_PUSH_FAST (sp + 1) */
    jit_lea_disp32(b, JREG_R9, JREG_R13, 1);
    jit_mov_rr32(b, JREG_RAX, JREG_R9);
    jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RAX, 112);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_mov_rr32(b, JREG_RAX, JREG_R9);
    jit_xor_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_OVERFLOW);
    jit_test_ri32(b, JREG_RAX, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));

    /* Commit memory_data (original read word) & bump BAR unless no_inc */
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_MEMORY_DATA, JREG_R10);
    jit_test_ri32(b, JREG_RSI, 4U);
    uint32_t j_noinc = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_rm32(b, JREG_RAX, JREG_RSP, 8);
    jb_inc_mr32_sib(b, JREG_RBX, JREG_RAX, 3U, CPU_OFF_BAR0);
    jit_patch_rel32(b, j_noinc, b->pos);

    /* Rotate & latch using alu_ctrl (r=<4:0>, s=<9:5>) & extension_reg */
    jit_mov_rm32(b, JREG_RDI, JREG_RBX, CPU_OFF_ALU_CTRL);
    jit_mov_rr32(b, JREG_RCX, JREG_RDI);
    jit_and_ri32(b, JREG_RCX, 31);                /* r = byte_r */
    jit_mov_rr32(b, JREG_RAX, JREG_R10);          /* raw_u32 */
    jit_rol_r32_cl(b, JREG_RAX);                  /* rot = rotl32(raw_u32, r) */
    jit_shr_ri32(b, JREG_RDI, 5U);
    jit_and_ri32(b, JREG_RDI, 31);                /* s = byte_s */
    jit_mov_ri32(b, JREG_RDX, 31U);
    jit_sub_rr32(b, JREG_RDX, JREG_RDI);          /* latch_bits = 31 - s (0..31) */
    jit_mov_ri32(b, JREG_RDI, UINT32_MAX);
    jit_bzhi32(b, JREG_RDI, JREG_RDI, JREG_RDX);  /* latch_mask */
    jit_mov_rr32(b, JREG_RCX, JREG_RDI);
    jit_not_r32(b, JREG_RCX);
    jit_and_rr32(b, JREG_RCX, JREG_RAX);          /* rot & ~latch_mask */
    jit_mov_rm32(b, JREG_RDX, JREG_RBX, CPU_OFF_EXTENSION_REG);
    jit_and_rr32(b, JREG_RDI, JREG_RDX);          /* extension_reg & latch_mask */
    jit_or_rr32(b, JREG_RCX, JREG_RDI);           /* combined (zero-extended in %rcx) */
    jit_mov_mr32(b, JREG_RBX, CPU_OFF_EXTENSION_REG, JREG_RAX);

    jit_mov_ri64(b, JREG_RAX, UINT64_C(0x000000FF00000000));
    jit_and_rr64(b, JREG_R10, JREG_RAX);
    jit_or_rr64(b, JREG_R10, JREG_RCX);           /* updated word (tag preserved) */

    jit_test_ri32(b, JREG_RSI, 16U);              /* set_cdr_next? */
    uint32_t j_nocdr = jit_jcc_rel32_ph(b, JCC_E);
    jit_mov_ri64(b, JREG_RAX, ASM_WORD_NO_CDR_MASK);
    jit_and_rr64(b, JREG_R10, JREG_RAX);
    jit_patch_rel32(b, j_nocdr, b->pos);

    jit_mov_rr32(b, JREG_R13, JREG_R9);
    jit_and_ri32(b, JREG_R9, 127);
    jit_mov_rr64(b, JREG_R12, JREG_R10);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_R9, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
    jit_ret(b);

    jbf_patch_all(b, &lb, off_call_bail);
    return entry;
}

/*
 * stub_block_read_alu (CALL, OP_BLOCK_0..3_READ_ALU 0160..0163):
 *   %edi=bar_idx (0..3), %eax=ea_vma (resolved stack address), %r8d=bail_info
 * Exact parity with isa_sys.c:360-416 & isa_arith.c:169-361. Preserves %r8!
 */
static uint32_t emit_stub_block_read_alu(IvoryJitBuf *b, uint32_t off_rcf_helper,
                                         uint32_t off_call_bail) {
    jb_align16(b);
    uint32_t entry = b->pos;
    JbFixList lb = { {0}, 0U, false };
    JbFixList sense_j = { {0}, 0U, false };

    /* Verify ea_vma is inside stack cache */
    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_sub_rm32(b, JREG_RCX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RCX, 128);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));

    /* Check ALU class: Boolean(0), Byte(1), or Adder(2) with enable_load_cin==0 */
    jit_mov_rm32(b, JREG_RSI, JREG_RBX, CPU_OFF_ALU_CTRL);
    jit_mov_rr32(b, JREG_RCX, JREG_RSI);
    jit_shr_ri32(b, JREG_RCX, 14U);
    jit_and_ri32(b, JREG_RCX, 3);
    jit_cmp_ri32(b, JREG_RCX, 3);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
    jit_cmp_ri32(b, JREG_RCX, 2);
    uint32_t j_alu_ok = jit_jcc_rel32_ph(b, JCC_NE);
    jit_test_ri32(b, JREG_RSI, 0x01000000U);      /* enable_load_cin */
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
    jit_patch_rel32(b, j_alu_ok, b->pos);

    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_and_ri32(b, JREG_RCX, 127);
    jit_mov_rm64_sib(b, JREG_R11, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE); /* op2 */
    jit_mov_mr32(b, JREG_RSP, 8, JREG_RDI);       /* bar_idx */
    jit_mov_mr32(b, JREG_RSP, 12, JREG_RAX);      /* ea_vma */
    jit_mov_mr64(b, JREG_RSP, 16, JREG_R11);      /* op2 */

    /* Read op1 = DATA_READ(BAR[bar_idx]) (%rsi=alu_ctrl, %r8=bail, %r11=op2 preserved!) */
    jit_mov_rm64_sib(b, JREG_R9, JREG_RBX, JREG_RDI, 3U, CPU_OFF_BAR0);
    jit_mov_ri32(b, JREG_RDI, 0U);                /* IVORY_MEM_DATA_READ */
    uint32_t c_rcf = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_rcf, off_rcf_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));

    /* Both op1 and op2 must be DTP_FIXNUM (else bail to C for exact trap & memory_data) */
    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_FIXNUM);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
    jit_mov_rr64(b, JREG_RAX, JREG_R11);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_FIXNUM);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

    jit_mov_mr64(b, JREG_RSP, 24, JREG_R10);      /* save op1 for memory_data */
    jit_mov_mr32(b, JREG_RSP, 32, JREG_R8);       /* save bail_info */
    jit_mov_mi32(b, JREG_RSP, 36, 0U);            /* update_ext = 0 */

    /* Dispatch ALU fn_class (0=Boolean, 1=Byte, 2=Adder) */
    jit_mov_rr32(b, JREG_RCX, JREG_RSI);
    jit_shr_ri32(b, JREG_RCX, 10U);
    jit_and_ri32(b, JREG_RCX, 0x0F);              /* fn_bits */
    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_shr_ri32(b, JREG_RAX, 14U);
    jit_and_ri32(b, JREG_RAX, 3);                 /* fn_class */
    jit_cmp_ri32(b, JREG_RAX, 2);
    uint32_t j_adder = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RAX, 1);
    uint32_t j_byte = jit_jcc_rel32_ph(b, JCC_E);

    /* Class 0: Boolean evaluator (%r10d=x=op1, %r11d=y=op2) -> %eax=res, %r8d=0, %r9d=0 */
    jit_mov_ri32(b, JREG_R8, 0U);
    jit_mov_ri32(b, JREG_R9, 0U);
    jb_bt_ri32(b, JREG_RCX, 0U);
    jb_sbb_rr32(b, JREG_RDX, JREG_RDX);
    jb_bt_ri32(b, JREG_RCX, 2U);
    jb_sbb_rr32(b, JREG_RDI, JREG_RDI);
    jit_xor_rr32(b, JREG_RDX, JREG_RDI);
    jit_and_rr32(b, JREG_RDX, JREG_R11);
    jit_xor_rr32(b, JREG_RDX, JREG_RDI);
    jb_bt_ri32(b, JREG_RCX, 1U);
    jb_sbb_rr32(b, JREG_RAX, JREG_RAX);
    jb_bt_ri32(b, JREG_RCX, 3U);
    jb_sbb_rr32(b, JREG_RDI, JREG_RDI);
    jit_xor_rr32(b, JREG_RAX, JREG_RDI);
    jit_and_rr32(b, JREG_RAX, JREG_R11);
    jit_xor_rr32(b, JREG_RAX, JREG_RDI);
    jit_xor_rr32(b, JREG_RDX, JREG_RAX);
    jit_and_rr32(b, JREG_RDX, JREG_R10);
    jit_xor_rr32(b, JREG_RAX, JREG_RDX);
    uint32_t j_eval_done1 = jit_jmp_rel32_ph(b);

    /* Class 1: Byte evaluator (isa_arith.c:187-216) */
    jit_patch_rel32(b, j_byte, b->pos);
    jit_mov_ri32(b, JREG_R8, 0U);
    jit_mov_ri32(b, JREG_R9, 0U);
    jit_mov_rr32(b, JREG_RDI, JREG_RCX);          /* save fn_bits in %edi */
    /* bg = (bg_sel==0) ? op1 : (bg_sel==1) ? extension_reg : 0 -> %r9d temporarily */
    jit_mov_rr32(b, JREG_RAX, JREG_RDI);
    jit_and_ri32(b, JREG_RAX, 3);
    jit_mov_ri32(b, JREG_R9, 0U);
    jit_test_rr32(b, JREG_RAX, JREG_RAX);
    uint32_t j_bg_nz = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_rr32(b, JREG_R9, JREG_R10);
    uint32_t j_bg_ok1 = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_bg_nz, b->pos);
    jit_cmp_ri32(b, JREG_RAX, 1);
    uint32_t j_bg_ok2 = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_rm32(b, JREG_R9, JREG_RBX, CPU_OFF_EXTENSION_REG);
    jit_patch_rel32(b, j_bg_ok1, b->pos);
    jit_patch_rel32(b, j_bg_ok2, b->pos);
    /* rot_op2 = rotl32(op2, byte_r) -> %edx */
    jit_mov_rr32(b, JREG_RCX, JREG_RSI);
    jit_and_ri32(b, JREG_RCX, 31);                /* byte_r */
    jit_mov_rr32(b, JREG_RDX, JREG_R11);
    jit_rol_r32_cl(b, JREG_RDX);                  /* rot_op2 */
    jit_test_ri32(b, JREG_RDI, 4U);               /* set_latch? */
    uint32_t j_nolatch = jit_jcc_rel32_ph(b, JCC_E);
    jit_mov_mi32(b, JREG_RSP, 36, 1U);
    jit_mov_mr32(b, JREG_RSP, 40, JREG_RDX);
    jit_patch_rel32(b, j_nolatch, b->pos);
    /* base_mask = 0xFFFFFFFF >> (31 - byte_s) -> %eax */
    jit_mov_rr32(b, JREG_RAX, JREG_RSI);
    jit_shr_ri32(b, JREG_RAX, 5U);
    jit_and_ri32(b, JREG_RAX, 31);                /* byte_s */
    jit_mov_ri32(b, JREG_RCX, 31U);
    jit_sub_rr32(b, JREG_RCX, JREG_RAX);          /* 31 - byte_s */
    jit_mov_ri32(b, JREG_RAX, UINT32_MAX);
    jit_shrx32(b, JREG_RAX, JREG_RAX, JREG_RCX);  /* base_mask */
    jit_test_ri32(b, JREG_RDI, 8U);               /* is_ldb? */
    uint32_t j_is_ldb = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_rr32(b, JREG_RCX, JREG_RSI);
    jit_and_ri32(b, JREG_RCX, 31);
    jit_rol_r32_cl(b, JREG_RAX);                  /* DPB mask = rotl32(base_mask, byte_r) */
    jit_patch_rel32(b, j_is_ldb, b->pos);
    /* res = (rot_op2 & mask) | (bg & ~mask) -> %eax; %r9d = 0 */
    jit_and_rr32(b, JREG_RDX, JREG_RAX);          /* rot_op2 & mask */
    jit_not_r32(b, JREG_RAX);
    jit_and_rr32(b, JREG_RAX, JREG_R9);           /* bg & ~mask */
    jit_or_rr32(b, JREG_RAX, JREG_RDX);           /* res */
    jit_mov_ri32(b, JREG_R9, 0U);
    uint32_t j_eval_done2 = jit_jmp_rel32_ph(b);

    /* Class 2: Adder evaluator (enable_load_cin == 0) */
    jit_patch_rel32(b, j_adder, b->pos);
    jit_mov_ri32(b, JREG_RDX, 0U);
    jit_test_ri32(b, JREG_RCX, 2U);
    jb_cmov_rr32(b, JCC_E, JREG_RDX, JREG_R11);
    jit_test_ri32(b, JREG_RCX, 4U);
    uint32_t j_noinv = jit_jcc_rel32_ph(b, JCC_E);
    jit_not_r32(b, JREG_RDX);
    jit_patch_rel32(b, j_noinv, b->pos);
    jit_mov_rr32(b, JREG_RAX, JREG_R10);
    jit_mov_rr32(b, JREG_RDX, JREG_RDX);
    jit_mov_rr32(b, JREG_RDI, JREG_RCX);
    jit_and_ri32(b, JREG_RDI, 1);
    jit_add_rr64(b, JREG_RAX, JREG_RDX);
    jit_add_rr64(b, JREG_RAX, JREG_RDI);
    jit_mov_rr64(b, JREG_R9, JREG_RAX);
    jit_shr_ri64(b, JREG_R9, 32U);
    jit_and_ri32(b, JREG_R9, 1);
    jit_shr_ri32(b, JREG_RCX, 2U);
    jit_and_ri32(b, JREG_RCX, 1);
    jit_xor_rr32(b, JREG_R9, JREG_RCX);           /* %r9d = op2_inv ^ cout */
    jit_mov_rr32(b, JREG_R8, JREG_R10);
    jit_xor_rr32(b, JREG_R8, JREG_RAX);
    jit_xor_rr32(b, JREG_RDX, JREG_RAX);
    jit_and_rr32(b, JREG_R8, JREG_RDX);
    jit_shr_ri32(b, JREG_R8, 31U);                /* %r8d = signed_ovf */

    /* Fast path: if both output_condition (bit 22) & enable_condition_exception (bit 23) == 0 */
    jit_patch_rel32(b, j_eval_done1, b->pos);
    jit_patch_rel32(b, j_eval_done2, b->pos);
    jit_test_ri32(b, JREG_RSI, 0x00C00000U);
    uint32_t j_commit_res1 = jit_jcc_rel32_ph(b, JCC_E);

    /* Condition evaluation (op1 & op2 are both DTP_FIXNUM!) -> %edx (0|1) */
    jit_mov_rr32(b, JREG_RCX, JREG_RSI);
    jit_shr_ri32(b, JREG_RCX, 16U);
    jit_and_ri32(b, JREG_RCX, 31);
    jit_cmp_ri32(b, JREG_RCX, 006); uint32_t j_zero  = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RCX, 010); uint32_t j_eq    = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RCX, 000); uint32_t j_sle   = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RCX, 001); uint32_t j_slt   = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RCX, 002); uint32_t j_neg   = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RCX, 003); uint32_t j_ovf   = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RCX, 004); uint32_t j_ule   = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RCX, 005); uint32_t j_ult   = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RCX, 007); uint32_t j_hi25  = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RCX, 017); uint32_t j_cdrlo = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RCX, 015); uint32_t j_one   = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RCX, 011); uint32_t j_z1    = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RCX, 014); uint32_t j_z2    = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RCX, 016); uint32_t j_z3    = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RCX, 026); uint32_t j_z4    = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RCX, 030); uint32_t j_unh   = jit_jcc_rel32_ph(b, JCC_NE);

    /* Always-false conds for FIXNUM/FIXNUM (011, 014, 016, 026, 030) */
    jit_patch_rel32(b, j_z1, b->pos);
    jit_patch_rel32(b, j_z2, b->pos);
    jit_patch_rel32(b, j_z3, b->pos);
    jit_patch_rel32(b, j_z4, b->pos);
    jit_mov_ri32(b, JREG_RDX, 0U);
    jbf_add(&sense_j, jit_jmp_rel32_ph(b));

    uint32_t off_bail_restore = b->pos;
    jit_patch_rel32(b, j_unh, off_bail_restore);
    jit_mov_rm32(b, JREG_R8, JREG_RSP, 32);
    jbf_add(&lb, jit_jmp_rel32_ph(b));

    jit_patch_rel32(b, j_one, b->pos);
    jit_mov_ri32(b, JREG_RDX, 1U);
    jbf_add(&sense_j, jit_jmp_rel32_ph(b));

    jit_patch_rel32(b, j_zero, b->pos);
    jit_patch_rel32(b, j_eq, b->pos);             /* both FIXNUM => EQ == ZERO */
    jit_mov_ri32(b, JREG_RDX, 0U);
    jit_test_rr32(b, JREG_RAX, JREG_RAX);
    jb_setcc_r8(b, JCC_E, JREG_RDX);
    jbf_add(&sense_j, jit_jmp_rel32_ph(b));

    jit_patch_rel32(b, j_sle, b->pos);
    jit_mov_rr32(b, JREG_RDX, JREG_RAX);
    jit_shr_ri32(b, JREG_RDX, 31U);
    jit_xor_rr32(b, JREG_RDX, JREG_R8);
    jit_mov_ri32(b, JREG_RDI, 0U);
    jit_test_rr32(b, JREG_RAX, JREG_RAX);
    jb_setcc_r8(b, JCC_E, JREG_RDI);
    jit_or_rr32(b, JREG_RDX, JREG_RDI);
    jbf_add(&sense_j, jit_jmp_rel32_ph(b));

    jit_patch_rel32(b, j_slt, b->pos);
    jit_mov_rr32(b, JREG_RDX, JREG_RAX);
    jit_shr_ri32(b, JREG_RDX, 31U);
    jit_xor_rr32(b, JREG_RDX, JREG_R8);
    jbf_add(&sense_j, jit_jmp_rel32_ph(b));

    jit_patch_rel32(b, j_neg, b->pos);
    jit_mov_rr32(b, JREG_RDX, JREG_RAX);
    jit_shr_ri32(b, JREG_RDX, 31U);
    jbf_add(&sense_j, jit_jmp_rel32_ph(b));

    jit_patch_rel32(b, j_ovf, b->pos);
    jit_mov_rr32(b, JREG_RDX, JREG_R8);
    jbf_add(&sense_j, jit_jmp_rel32_ph(b));

    jit_patch_rel32(b, j_ule, b->pos);
    jit_mov_ri32(b, JREG_RDX, 0U);
    jit_test_rr32(b, JREG_RAX, JREG_RAX);
    jb_setcc_r8(b, JCC_E, JREG_RDX);
    jit_or_rr32(b, JREG_RDX, JREG_R9);
    jbf_add(&sense_j, jit_jmp_rel32_ph(b));

    jit_patch_rel32(b, j_ult, b->pos);
    jit_mov_rr32(b, JREG_RDX, JREG_R9);
    jbf_add(&sense_j, jit_jmp_rel32_ph(b));

    jit_patch_rel32(b, j_hi25, b->pos);
    jit_mov_ri32(b, JREG_RDX, 0U);
    jit_mov_rr32(b, JREG_RDI, JREG_RAX);
    jit_shr_ri32(b, JREG_RDI, 7U);
    jb_setcc_r8(b, JCC_E, JREG_RDX);
    jbf_add(&sense_j, jit_jmp_rel32_ph(b));

    jit_patch_rel32(b, j_cdrlo, b->pos);
    jit_mov_rr64(b, JREG_RDX, JREG_R10);
    jit_shr_ri64(b, JREG_RDX, 38U);
    jit_and_ri32(b, JREG_RDX, 1);

    /* Apply condition_sense & check enable_condition_exception / output_condition */
    jbf_patch_all(b, &sense_j, b->pos);
    jit_mov_rr32(b, JREG_RCX, JREG_RSI);
    jit_shr_ri32(b, JREG_RCX, 21U);
    jit_and_ri32(b, JREG_RCX, 1);
    jit_xor_rr32(b, JREG_RDX, JREG_RCX);          /* cond_met (0|1) */
    jit_test_ri32(b, JREG_RSI, 0x00800000U);      /* enable_condition_exception? */
    uint32_t j_noexc = jit_jcc_rel32_ph(b, JCC_E);
    jit_test_rr32(b, JREG_RDX, JREG_RDX);
    uint32_t j_exc = jit_jcc_rel32_ph(b, JCC_NE);
    jit_patch_rel32(b, j_exc, off_bail_restore);
    jit_patch_rel32(b, j_noexc, b->pos);

    jit_test_ri32(b, JREG_RSI, 0x00400000U);      /* output_condition? */
    uint32_t j_commit_res2 = jit_jcc_rel32_ph(b, JCC_E);
    jit_mov_ri64(b, JREG_RAX, ASM_WORD_NIL);
    jit_mov_ri64(b, JREG_RCX, ASM_WORD_T);
    jit_test_rr32(b, JREG_RDX, JREG_RDX);
    jit_cmov_rr64(b, JCC_NE, JREG_RAX, JREG_RCX);
    uint32_t j_commit_word = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_commit_res1, b->pos);
    jit_patch_rel32(b, j_commit_res2, b->pos);
    jit_mov_rr32(b, JREG_RAX, JREG_RAX);          /* zero-extend 32-bit ar.res */
    jit_mov_ri64(b, JREG_RCX, ASM_TAG_FIXNUM_HI);
    jit_or_rr64(b, JREG_RAX, JREG_RCX);

    /* Commit atomically: memory_data, stack[ea] (CDR preserved) + %r12 if ea==sp, ext_reg, BAR++ */
    jit_patch_rel32(b, j_commit_word, b->pos);
    jit_mov_rm32(b, JREG_R8, JREG_RSP, 32);       /* restore bail_info */
    jit_mov_rm64(b, JREG_RCX, JREG_RSP, 16);      /* op2 */
    jit_mov_ri64(b, JREG_RDX, ASM_CDR_JUMP_HI);
    jit_and_rr64(b, JREG_RCX, JREG_RDX);
    jit_or_rr64(b, JREG_RAX, JREG_RCX);           /* preserve op2.cdr_code */

    jit_mov_rm64(b, JREG_RCX, JREG_RSP, 24);      /* op1 */
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_MEMORY_DATA, JREG_RCX);

    jit_mov_rm32(b, JREG_RCX, JREG_RSP, 12);      /* ea_vma */
    jit_mov_rr32(b, JREG_RDX, JREG_RCX);
    jit_and_ri32(b, JREG_RDX, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RDX, 3U, CPU_OFF_STACK_CACHE, JREG_RAX);
    jit_cmp_rr32(b, JREG_RCX, JREG_R13);
    jit_cmov_rr64(b, JCC_E, JREG_R12, JREG_RAX);  /* write-through TOS if ea == sp */

    jit_cmp_mi32(b, JREG_RSP, 36, 0);
    uint32_t j_noext = jit_jcc_rel32_ph(b, JCC_E);
    jit_mov_rm32(b, JREG_RAX, JREG_RSP, 40);
    jit_mov_mr32(b, JREG_RBX, CPU_OFF_EXTENSION_REG, JREG_RAX);
    jit_patch_rel32(b, j_noext, b->pos);

    jit_mov_rm32(b, JREG_RCX, JREG_RSP, 8);       /* bar_idx */
    jb_inc_mr32_sib(b, JREG_RBX, JREG_RCX, 3U, CPU_OFF_BAR0);
    jit_ret(b);

    jbf_patch_all(b, &lb, off_call_bail);
    return entry;
}

/*
 * stub_push_lexical_var (CALL, OP_PUSH_LEXICAL_VAR_0..7 0020..0027):
 *   %edi=slot (0..7), %r10=env_word, %r11d=is_sp_pop (0|1), %r8d=bail_info
 * Exact parity with isa_lisp.c:1849-1874. Preserves %r8!
 */
static uint32_t emit_stub_push_lexical_var(IvoryJitBuf *b, uint32_t off_rdf_helper,
                                           uint32_t off_call_bail) {
    jb_align16(b);
    uint32_t entry = b->pos;
    JbFixList lb = { {0}, 0U, false };

    jit_test_rr32(b, JREG_R11, JREG_R11);
    uint32_t j_sp_pop = jit_jcc_rel32_ph(b, JCC_NE);
    jit_lea_disp32(b, JREG_RCX, JREG_R13, 1);
    jit_mov_rr32(b, JREG_RAX, JREG_RCX);
    jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_cmp_ri32(b, JREG_RAX, 112);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_xor_rm32(b, JREG_RCX, JREG_RBX, CPU_OFF_SC_OVERFLOW);
    jit_test_ri32(b, JREG_RCX, 0x7CU);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));

    jit_patch_rel32(b, j_sp_pop, b->pos);
    jit_mov_rr64(b, JREG_RAX, JREG_R10);
    jit_shr_ri64(b, JREG_RAX, 32U);
    jit_and_ri32(b, JREG_RAX, 0x3F);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_LIST);
    uint32_t j_ok = jit_jcc_rel32_ph(b, JCC_E);
    jit_cmp_ri32(b, JREG_RAX, ASM_DTP_LOCATIVE);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

    jit_patch_rel32(b, j_ok, b->pos);
    jit_lea_sib32(b, JREG_R9, JREG_R10, JREG_RDI, 0U, 0); /* env_w.pointer + slot */
    uint32_t c_rdf = jit_call_rel32_ph(b);
    jit_patch_rel32(b, c_rdf, off_rdf_helper);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));

    jit_mov_mr64(b, JREG_RBX, CPU_OFF_MEMORY_DATA, JREG_R10);
    jit_mov_ri64(b, JREG_RAX, ASM_WORD_NO_CDR_MASK);
    jit_and_rr64(b, JREG_R10, JREG_RAX);
    jit_test_rr32(b, JREG_R11, JREG_R11);
    uint32_t j_repl = jit_jcc_rel32_ph(b, JCC_NE);
    jit_add_ri32(b, JREG_R13, 1);
    jit_patch_rel32(b, j_repl, b->pos);
    jit_mov_rr64(b, JREG_R12, JREG_R10);
    jit_mov_rr32(b, JREG_RAX, JREG_R13);
    jit_and_ri32(b, JREG_RAX, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
    jit_ret(b);

    jbf_patch_all(b, &lb, off_call_bail);
    return entry;
}

/*
 * stub_stack_blt_address (CALL, OP_STACK_BLT_ADDRESS 0352):
 *   %eax=from_vma (resolved pre-pop), %r8d=bail_info (to_w in TOS %r12)
 * Fast path when 1 <= count <= 64 and BOTH [from..cur_sp-1] and [to..to+count-1]
 * lie strictly inside the 128-word stack cache. Exact parity with isa_stack.c:277-313,602-617!
 */
static uint32_t emit_stub_stack_blt_address(IvoryJitBuf *b, uint32_t off_call_bail) {
    jb_align16(b);
    uint32_t entry = b->pos;
    JbFixList lb = { {0}, 0U, false };

    jit_mov_rm32(b, JREG_RCX, JREG_RBX, CPU_OFF_SC_LOWER);
    jit_mov_rr32(b, JREG_RDX, JREG_R13);
    jit_sub_rr32(b, JREG_RDX, JREG_RCX);
    jit_cmp_ri32(b, JREG_RDX, 128);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));

    /* to_w (TOS %r12) must be DTP_LOCATIVE */
    jit_mov_rr64(b, JREG_R9, JREG_R12);
    jit_shr_ri64(b, JREG_R9, 32U);
    jit_and_ri32(b, JREG_R9, 0x3F);
    jit_cmp_ri32(b, JREG_R9, ASM_DTP_LOCATIVE);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

    /* sp_after_pop = cur_sp - 1; require from_vma <= sp_after_pop & count <= 64 */
    jit_lea_disp32(b, JREG_RDX, JREG_R13, -1);
    jit_cmp_rr32(b, JREG_RAX, JREG_RDX);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_A));
    jit_mov_rr32(b, JREG_RSI, JREG_RDX);
    jit_sub_rr32(b, JREG_RSI, JREG_RAX);
    jit_add_ri32(b, JREG_RSI, 1);                 /* count (1..64) */
    jit_cmp_ri32(b, JREG_RSI, 64);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_A));

    /* Source [from .. from+count-1] strictly inside 128-word stack cache */
    jit_mov_rr32(b, JREG_RDI, JREG_RAX);
    jit_sub_rr32(b, JREG_RDI, JREG_RCX);
    jit_cmp_ri32(b, JREG_RDI, 128);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_add_rr32(b, JREG_RDI, JREG_RSI);
    jit_cmp_ri32(b, JREG_RDI, 128);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_A));

    /* Dest [to .. to+count-1] strictly inside 128-word stack cache */
    jit_mov_rr32(b, JREG_R9, JREG_R12);           /* to_vma */
    jit_mov_rr32(b, JREG_RDI, JREG_R9);
    jit_sub_rr32(b, JREG_RDI, JREG_RCX);
    jit_cmp_ri32(b, JREG_RDI, 128);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
    jit_add_rr32(b, JREG_RDI, JREG_RSI);
    jit_cmp_ri32(b, JREG_RDI, 128);
    jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_A));

    /* new_sp = to_vma + count - 1 */
    jit_lea_sib32(b, JREG_R11, JREG_R9, JREG_RSI, 0U, -1);

    /* Overlap-safe copy: forward if to_vma <= from_vma, else backward */
    jit_cmp_rr32(b, JREG_R9, JREG_RAX);
    uint32_t j_bwd = jit_jcc_rel32_ph(b, JCC_A);

    uint32_t off_fwd = b->pos;
    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_and_ri32(b, JREG_RCX, 127);
    jit_mov_rm64_sib(b, JREG_R10, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE);
    jit_mov_rr32(b, JREG_RDX, JREG_R9);
    jit_and_ri32(b, JREG_RDX, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RDX, 3U, CPU_OFF_STACK_CACHE, JREG_R10);
    jit_add_ri32(b, JREG_RAX, 1);
    jit_add_ri32(b, JREG_R9, 1);
    jit_sub_ri32(b, JREG_RSI, 1);
    uint32_t j_fwd = jit_jcc_rel32_ph(b, JCC_NE);
    jit_patch_rel32(b, j_fwd, off_fwd);
    uint32_t j_done = jit_jmp_rel32_ph(b);

    jit_patch_rel32(b, j_bwd, b->pos);
    jit_lea_sib32(b, JREG_RAX, JREG_RAX, JREG_RSI, 0U, -1); /* from + count - 1 */
    jit_mov_rr32(b, JREG_R9, JREG_R11);                     /* to + count - 1 */
    uint32_t off_bwd = b->pos;
    jit_mov_rr32(b, JREG_RCX, JREG_RAX);
    jit_and_ri32(b, JREG_RCX, 127);
    jit_mov_rm64_sib(b, JREG_R10, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE);
    jit_mov_rr32(b, JREG_RDX, JREG_R9);
    jit_and_ri32(b, JREG_RDX, 127);
    jit_mov_mr64_sib(b, JREG_RBX, JREG_RDX, 3U, CPU_OFF_STACK_CACHE, JREG_R10);
    jit_sub_ri32(b, JREG_RAX, 1);
    jit_sub_ri32(b, JREG_R9, 1);
    jit_sub_ri32(b, JREG_RSI, 1);
    uint32_t j_bwd_loop = jit_jcc_rel32_ph(b, JCC_NE);
    jit_patch_rel32(b, j_bwd_loop, off_bwd);

    jit_patch_rel32(b, j_done, b->pos);
    jit_mov_rr32(b, JREG_R13, JREG_R11);
    jit_and_ri32(b, JREG_R11, 127);
    jit_mov_rm64_sib(b, JREG_R12, JREG_RBX, JREG_R11, 3U, CPU_OFF_STACK_CACHE);
    jit_ret(b);

    jbf_patch_all(b, &lb, off_call_bail);
    return entry;
}

bool ivory_jit_emit_stubs(IvoryJitState *jit, IvoryJitSlowTrampFn slow_trampoline_fn) {
    if (!jit || !jit->arena_base || !slow_trampoline_fn) {
        return false;
    }
    uintptr_t fn_addr = (uintptr_t)slow_trampoline_fn;
    if (jit->tramp_bound == fn_addr && jit->stubs.enter != NULL) {
        return true;
    }

    IvoryJitBuf buf;
    jb_init(&buf, jit->scratch, IVORY_JIT_STUB_BYTES);
    IvoryJitBuf *b = &buf;

    /* ------------------------------------------------------------------ *
     * 1. jit_enter(IvoryJitLoopCtx *jctx, const void *entry_code)        *
     * ------------------------------------------------------------------ */
    uint32_t off_enter = b->pos;
    jit_push(b, JREG_RBX);
    jit_push(b, JREG_RBP);
    jit_push(b, JREG_R12);
    jit_push(b, JREG_R13);
    jit_push(b, JREG_R14);
    jit_push(b, JREG_R15);
#if defined(_WIN32)
    jit_push(b, JREG_RDI);
    jit_push(b, JREG_RSI);
#endif
    jit_sub_ri64(b, JREG_RSP, 56);
#if defined(_WIN32)
    jit_mov_rr64(b, JREG_RBP, JREG_RCX);         /* arg0 = jctx */
    jit_mov_rr64(b, JREG_RAX, JREG_RDX);         /* arg1 = entry_code */
#else
    jit_mov_rr64(b, JREG_RBP, JREG_RDI);         /* arg0 = jctx */
    jit_mov_rr64(b, JREG_RAX, JREG_RSI);         /* arg1 = entry_code */
#endif
    jit_mov_rm64(b, JREG_RBX, JREG_RBP, CTX_OFF_CPU);
    jit_mov_rm64(b, JREG_R15, JREG_RBP, CTX_OFF_REM_BUDGET);
    jit_mov_rm32(b, JREG_R13, JREG_RBX, CPU_OFF_SP);
    jit_mov_rm32(b, JREG_R14, JREG_RBX, CPU_OFF_FP);
    jit_mov_rm64(b, JREG_R12, JREG_RBX, CPU_OFF_SCRATCHPAD);
    jit_test_rr64(b, JREG_R15, JREG_R15);
    uint32_t j_enter_zero = jit_jcc_rel32_ph(b, JCC_E);
    jit_jmp_r(b, JREG_RAX);

    /* Zero-budget entry: exit ASM_EXIT_BUDGET with cpu->pc untouched */
    jit_patch_rel32(b, j_enter_zero, b->pos);
    jit_mov_ri32(b, JREG_RSI, ASM_EXIT_BUDGET);
    uint32_t j_enter_exit = jit_jmp_rel32_ph(b);

    /* ------------------------------------------------------------------ *
     * Shared epilogue (return value already in %eax)                     *
     * ------------------------------------------------------------------ */
    jb_align16(b);
    uint32_t off_epilogue = b->pos;
    jit_add_ri64(b, JREG_RSP, 56);
#if defined(_WIN32)
    jit_pop(b, JREG_RSI);
    jit_pop(b, JREG_RDI);
#endif
    jit_pop(b, JREG_R15);
    jit_pop(b, JREG_R14);
    jit_pop(b, JREG_R13);
    jit_pop(b, JREG_R12);
    jit_pop(b, JREG_RBP);
    jit_pop(b, JREG_RBX);
    jit_ret(b);

    /* ------------------------------------------------------------------ *
     * Shared exit_with_pc_set (%esi = exit_reason, cpu->pc already set)  *
     * ------------------------------------------------------------------ */
    jb_align16(b);
    uint32_t off_exit_pc_set = b->pos;
    jit_patch_rel32(b, j_enter_exit, off_exit_pc_set);
    jit_mov_rm64(b, JREG_RAX, JREG_RBP, CTX_OFF_REM_BUDGET);
    jit_sub_rr64(b, JREG_RAX, JREG_R15);         /* done = old_budget - cur_budget */
    jit_add_mr64(b, JREG_RBP, CTX_OFF_EXECUTED, JREG_RAX);
    jit_add_mr64(b, JREG_RBX, CPU_OFF_INSTR_COUNT, JREG_RAX);
    jit_add_mr64(b, JREG_RBX, CPU_OFF_CYCLE_COUNT, JREG_RAX);
    jit_mov_mr64(b, JREG_RBP, CTX_OFF_REM_BUDGET, JREG_R15);

    jit_mov_ri64(b, JREG_R10, ASM_TAG_LOCATIVE_HI);
    jit_mov_rr32(b, JREG_R9, JREG_R13);
    jit_or_rr64(b, JREG_R9, JREG_R10);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_SP, JREG_R9);
    jit_mov_rr32(b, JREG_R9, JREG_R14);
    jit_or_rr64(b, JREG_R9, JREG_R10);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_FP, JREG_R9);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_SCRATCHPAD, JREG_R12);
    jit_mov_mr32(b, JREG_RBP, CTX_OFF_EXIT_REASON, JREG_RSI);
    jit_mov_mi32(b, JREG_RBP, CTX_OFF_EXIT_STATUS, 0U);
    jit_mov_ri32(b, JREG_RAX, 0U);               /* IVORY_OK */
    uint32_t j_ep1 = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_ep1, off_epilogue);

    /* ------------------------------------------------------------------ *
     * 2. exit_budget_slot (%eax = signed slot_idx -1..514)               *
     * ------------------------------------------------------------------ */
    jb_align16(b);
    uint32_t off_exit_budget_slot = b->pos;
    jit_movsx_r64_r32(b, JREG_RCX, JREG_RAX);
    jit_mov_rm32(b, JREG_RAX, JREG_RBP, CTX_OFF_PAGE_BASE_VMA);
    jit_shl_ri64(b, JREG_RAX, 1U);
    jit_add_rr64(b, JREG_RAX, JREG_RCX);         /* next_hw_pc */
    jit_mov_rr64(b, JREG_RCX, JREG_RAX);
    jit_and_ri32(b, JREG_RCX, 1);
    jit_add_ri32(b, JREG_RCX, ASM_DTP_EVEN_PC);
    jit_shl_ri64(b, JREG_RCX, 32U);
    jit_shr_ri64(b, JREG_RAX, 1U);
    jit_mov_rr32(b, JREG_RAX, JREG_RAX);         /* mask 32-bit VMA */
    jit_or_rr64(b, JREG_RAX, JREG_RCX);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_PC, JREG_RAX);
    jit_mov_ri32(b, JREG_RSI, ASM_EXIT_BUDGET);
    uint32_t j_ex1 = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_ex1, off_exit_pc_set);

    /* ------------------------------------------------------------------ *
     * 3. exit_budget_pc (%eax = vma, %ecx = phase 0|1)                   *
     * ------------------------------------------------------------------ */
    jb_align16(b);
    uint32_t off_exit_budget_pc = b->pos;
    jit_mov_ri32(b, JREG_RSI, ASM_EXIT_BUDGET);
    uint32_t j_pc_pack = jit_jmp_rel32_ph(b);

    /* Shared pack_pc_and_exit (%eax=vma, %ecx=phase, %esi=exit_reason) */
    uint32_t off_l0_miss_branch = b->pos;
    jit_mov_ri32(b, JREG_RSI, ASM_EXIT_BRANCH_OUT);
    jit_patch_rel32(b, j_pc_pack, b->pos);
    jit_add_ri32(b, JREG_RCX, ASM_DTP_EVEN_PC);
    jit_shl_ri64(b, JREG_RCX, 32U);
    jit_mov_rr32(b, JREG_RAX, JREG_RAX);
    jit_or_rr64(b, JREG_RAX, JREG_RCX);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_PC, JREG_RAX);
    uint32_t j_ex2 = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_ex2, off_exit_pc_set);

    /* ------------------------------------------------------------------ *
     * 4. exit_low_budget & exit_new_leader (%r8d = slot_idx, %r15 unmod) *
     * ------------------------------------------------------------------ */
    jb_align16(b);
    uint32_t off_exit_low_budget = b->pos;
    jit_mov_ri32(b, JREG_RSI, ASM_EXIT_LOW_BUDGET);
    uint32_t j_ex_slot_common = jit_jmp_rel32_ph(b);

    jb_align16(b);
    uint32_t off_exit_new_leader = b->pos;
    jit_mov_ri32(b, JREG_RSI, ASM_EXIT_NEW_LEADER);
    jit_patch_rel32(b, j_ex_slot_common, b->pos);
    jit_mov_mr32(b, JREG_RBP, JCTX_OFF_LOW_BUDGET_SLOT, JREG_R8);
    jit_mov_rr32(b, JREG_RAX, JREG_R8);
    jit_shr_ri32(b, JREG_RAX, 1U);
    jit_add_rm32(b, JREG_RAX, JREG_RBP, CTX_OFF_PAGE_BASE_VMA);
    jit_mov_rr32(b, JREG_RCX, JREG_R8);
    jit_and_ri32(b, JREG_RCX, 1);
    jit_add_ri32(b, JREG_RCX, ASM_DTP_EVEN_PC);
    jit_shl_ri64(b, JREG_RCX, 32U);
    jit_or_rr64(b, JREG_RAX, JREG_RCX);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_PC, JREG_RAX);
    uint32_t j_ex3 = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_ex3, off_exit_pc_set);

    /* ------------------------------------------------------------------ *
     * 5. cross_page_chk_irq & cross_page (%eax=vma, %ecx=phase)          *
     *    Hot fast path falls straight through to intra-page check -> L0! *
     * ------------------------------------------------------------------ */
    jb_align16(b);
    uint32_t off_cross_page = b->pos;
    jit_test_rr64(b, JREG_R15, JREG_R15);
    uint32_t j_cp_bud2 = jit_jcc_rel32_ph(b, JCC_E);
    jit_patch_rel32(b, j_cp_bud2, off_exit_budget_pc);
    uint32_t j_cp_entry = jit_jmp_rel32_ph(b);

    jb_align16(b);
    uint32_t off_cross_page_chk_irq = b->pos;
    jit_test_rr64(b, JREG_R15, JREG_R15);
    uint32_t j_cp_bud1 = jit_jcc_rel32_ph(b, JCC_E);
    jit_patch_rel32(b, j_cp_bud1, off_exit_budget_pc);
    jit_mov_rm32(b, JREG_R8, JREG_RBX, CPU_OFF_CR);
    jit_test_ri32(b, JREG_R8, 0xF8400000U);      /* fast path: EMULATOR(0), !call_started, !trace */
    uint32_t j_cr_special = jit_jcc_rel32_ph(b, JCC_NE);
    jit_test_mi32(b, JREG_RBX, CPU_OFF_PREEMPT_REG, 1U);
    uint32_t j_irq2 = jit_jcc_rel32_ph(b, JCC_NE);
    jit_patch_rel32(b, j_irq2, off_l0_miss_branch);
    jit_mov_rm64(b, JREG_R8, JREG_RBP, CTX_OFF_IRQ_ACTIVE_PTR);
    jit_cmp_mi32(b, JREG_R8, 0, 0);
    uint32_t j_irq3 = jit_jcc_rel32_ph(b, JCC_NE);
    jit_patch_rel32(b, j_irq3, off_l0_miss_branch);

    /* Fall-through intra-page check FIRST (zero hash overhead for intra-page loops!) */
    uint32_t off_cross_page_do = b->pos;
    jit_patch_rel32(b, j_cp_entry, off_cross_page_do);
    jit_mov_rr32(b, JREG_R8, JREG_RAX);
    jit_and_ri32(b, JREG_R8, -256);
    jit_cmp_rm32(b, JREG_R8, JREG_RBP, CTX_OFF_PAGE_BASE_VMA);
    uint32_t j_cp_l0 = jit_jcc_rel32_ph(b, JCC_NE);
    jit_mov_rr32(b, JREG_R8, JREG_RAX);
    jit_and_ri32(b, JREG_R8, 0xFF);
    jit_lea_sib32(b, JREG_R8, JREG_RCX, JREG_R8, 1U, 0); /* slot = (off<<1)|phase */
    jit_mov_rm64(b, JREG_R9, JREG_RBP, JCTX_OFF_CUR_SLOTS);
    jit_mov_rm64_sib(b, JREG_R9, JREG_R9, JREG_R8, 3U, 0);
    jit_test_rr64(b, JREG_R9, JREG_R9);
    uint32_t j_cp_null1 = jit_jcc_rel32_ph(b, JCC_E);
    jit_patch_rel32(b, j_cp_null1, off_l0_miss_branch);
    jit_jmp_r(b, JREG_R9);

    /* Cross-page jit_l0[vpn & 2047] probe (fused 64-bit vpn|gen compare) */
    jit_patch_rel32(b, j_cp_l0, b->pos);
    jit_mov_rr32(b, JREG_R8, JREG_RAX);
    jit_shr_ri32(b, JREG_R8, 8U);                /* vpn (zero-extended) */
    jit_mov_rr32(b, JREG_R9, JREG_R8);
    jit_and_ri32(b, JREG_R9, (int32_t)IVORY_JIT_L0_MASK);
    jit_shl_ri64(b, JREG_R9, 5U);                /* * 32 */
    jit_mov_rm64(b, JREG_R10, JREG_RBP, JCTX_OFF_JIT_L0);
    jit_add_rr64(b, JREG_R9, JREG_R10);          /* %r9 = &jit_l0[idx] */
    jit_mov_rm32(b, JREG_R10, JREG_RBP, JCTX_OFF_JIT_L0_GEN);
    jit_shl_ri64(b, JREG_R10, 32U);
    jit_or_rr64(b, JREG_R10, JREG_R8);           /* (jit_l0_gen << 32) | vpn */
    jb_cmp_rm64(b, JREG_R10, JREG_R9, JIT_L0_OFF_VPN);
    uint32_t j_l0_m1 = jit_jcc_rel32_ph(b, JCC_NE);
    jit_patch_rel32(b, j_l0_m1, off_l0_miss_branch);
    jit_mov_rm64(b, JREG_R11, JREG_R9, JIT_L0_OFF_SLOTS);

    /* L0 HIT: switch page context & jump directly into target JIT slot! */
    jit_mov_rm64(b, JREG_R10, JREG_R9, JIT_L0_OFF_DPAGE);
    jit_mov_mr64(b, JREG_RBP, CTX_OFF_DPAGE, JREG_R10);
    jit_lea_disp64(b, JREG_R10, JREG_R10, DPAGE_OFF_SLOTS);
    jit_mov_mr64(b, JREG_RBP, CTX_OFF_SLOTS_BASE, JREG_R10);
    jit_mov_mr64(b, JREG_RBP, JCTX_OFF_CUR_SLOTS, JREG_R11);
    jit_shl_ri32(b, JREG_R8, 8U);
    jit_mov_mr32(b, JREG_RBP, CTX_OFF_PAGE_BASE_VMA, JREG_R8);
    jit_mov_rr32(b, JREG_R8, JREG_RAX);
    jit_and_ri32(b, JREG_R8, 0xFF);
    jit_lea_sib32(b, JREG_R8, JREG_RCX, JREG_R8, 1U, 0);
    jit_mov_rm64_sib(b, JREG_R9, JREG_R11, JREG_R8, 3U, 0);
    jit_test_rr64(b, JREG_R9, JREG_R9);
    uint32_t j_l0_m4 = jit_jcc_rel32_ph(b, JCC_E);
    jit_patch_rel32(b, j_l0_m4, off_l0_miss_branch);
    jit_jmp_r(b, JREG_R9);

    /* Cold out-of-line special CR bits: call_started, trace, TRAP/FEP, or EXTRA_STACK */
    jit_patch_rel32(b, j_cr_special, b->pos);
    jit_test_ri32(b, JREG_R8, 0x00400000U);      /* CR.call_started */
    uint32_t j_cp_go = jit_jcc_rel32_ph(b, JCC_NE);
    jit_patch_rel32(b, j_cp_go, off_cross_page_do);
    jit_test_ri32(b, JREG_R8, 0x38000000U);      /* trace bits (any trap_mode) */
    uint32_t j_irq1 = jit_jcc_rel32_ph(b, JCC_NE);
    jit_patch_rel32(b, j_irq1, off_l0_miss_branch);
    jit_test_ri32(b, JREG_R8, 0x80000000U);      /* TRAP(2)/FEP(3): no IRQ or preempt */
    uint32_t j_cp_go2 = jit_jcc_rel32_ph(b, JCC_NE);
    jit_patch_rel32(b, j_cp_go2, off_cross_page_do);
    /* Remaining non-zero bit in 0xF8400000 MUST be bit 30 => EXTRA_STACK(1): HP IRQ only */
    jit_mov_rm64(b, JREG_R8, JREG_RBP, CTX_OFF_IRQ_ACTIVE_PTR);
    jit_test_mi32(b, JREG_R8, 0, 0x4FF7FF0DU);
    uint32_t j_irq4 = jit_jcc_rel32_ph(b, JCC_NE);
    jit_patch_rel32(b, j_irq4, off_l0_miss_branch);
    uint32_t j_cp_fall2 = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_cp_fall2, off_cross_page_do);

    /* ------------------------------------------------------------------ *
     * 6. slow_bail (%r8d = (k << 16) | slot_idx)                         *
     * ------------------------------------------------------------------ */
    jb_align16(b);
    uint32_t off_slow_bail = b->pos;
    /* Subtract k prior completed insns in this block from %r15 */
    jit_mov_rr32(b, JREG_RAX, JREG_R8);
    jit_shr_ri32(b, JREG_RAX, 16U);
    jit_sub_rr64(b, JREG_R15, JREG_RAX);
    jit_movzx_r32_r16(b, JREG_R8, JREG_R8);      /* %r8d = slot_idx (0..511) */

    /* Flush counters */
    jit_mov_rm64(b, JREG_RAX, JREG_RBP, CTX_OFF_REM_BUDGET);
    jit_sub_rr64(b, JREG_RAX, JREG_R15);
    jit_add_mr64(b, JREG_RBP, CTX_OFF_EXECUTED, JREG_RAX);
    jit_add_mr64(b, JREG_RBX, CPU_OFF_INSTR_COUNT, JREG_RAX);
    jit_add_mr64(b, JREG_RBX, CPU_OFF_CYCLE_COUNT, JREG_RAX);
    jit_mov_mr64(b, JREG_RBP, CTX_OFF_REM_BUDGET, JREG_R15);

    /* Materialize cpu->pc & cpu->d_pc */
    jit_mov_rr32(b, JREG_RCX, JREG_R8);
    jit_shr_ri32(b, JREG_RCX, 1U);               /* word_off = slot_idx >> 1 */
    jit_mov_rm32(b, JREG_R9, JREG_RBP, CTX_OFF_PAGE_BASE_VMA);
    jit_add_rr32(b, JREG_R9, JREG_RCX);          /* vma (zero-extended) */
    jit_mov_rr32(b, JREG_R10, JREG_R8);
    jit_and_ri32(b, JREG_R10, 1);
    jit_add_ri32(b, JREG_R10, ASM_DTP_EVEN_PC);
    jit_shl_ri64(b, JREG_R10, 32U);
    jit_or_rr64(b, JREG_R9, JREG_R10);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_PC, JREG_R9);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_D_PC, JREG_R9);

    /* Materialize cpu->current_instruction = dpage->raw_page[word_off] & ASM_WORD_MASK */
    jit_mov_rm64(b, JREG_R9, JREG_RBP, CTX_OFF_DPAGE);
    jit_mov_rm64(b, JREG_R9, JREG_R9, DPAGE_OFF_RAW_PAGE);
    jit_mov_rm64_sib(b, JREG_R9, JREG_R9, JREG_RCX, 3U, 0);
    jit_mov_ri64(b, JREG_R10, ASM_WORD_MASK);
    jit_and_rr64(b, JREG_R9, JREG_R10);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_CUR_INSTR, JREG_R9);

    /* Flush SP, macro_sp, pre_insn_sp, FP, TOS, ctx->ip */
    jit_mov_ri64(b, JREG_R10, ASM_TAG_LOCATIVE_HI);
    jit_mov_rr32(b, JREG_R9, JREG_R13);
    jit_or_rr64(b, JREG_R9, JREG_R10);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_SP, JREG_R9);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_MACRO_SP, JREG_R9);
    jit_mov_mr64(b, JREG_RBP, CTX_OFF_PRE_INSN_SP, JREG_R9);
    jit_mov_rr32(b, JREG_R9, JREG_R14);
    jit_or_rr64(b, JREG_R9, JREG_R10);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_FP, JREG_R9);
    jit_mov_mr64(b, JREG_RBX, CPU_OFF_SCRATCHPAD, JREG_R12);
    jit_mov_rm64(b, JREG_R9, JREG_RBP, CTX_OFF_SLOTS_BASE);
    jit_lea_sib64(b, JREG_R9, JREG_R9, JREG_R8, 3U, 0);
    jit_mov_mr64(b, JREG_RBP, CTX_OFF_IP, JREG_R9);

    /* Call ivory_cpu_slow_trampoline(&jctx->asm_ctx, slot_idx) */
#if defined(_WIN32)
    jit_mov_rr64(b, JREG_RCX, JREG_RBP);
    jit_mov_rr32(b, JREG_RDX, JREG_R8);
#else
    jit_mov_rr64(b, JREG_RDI, JREG_RBP);
    jit_mov_rr32(b, JREG_RSI, JREG_R8);
#endif
    jit_mov_ri64(b, JREG_RAX, (uint64_t)fn_addr);
    jit_call_r(b, JREG_RAX);

    jit_test_rr32(b, JREG_RAX, JREG_RAX);
    uint32_t j_tramp_exit = jit_jcc_rel32_ph(b, JCC_NE);

    /* ASM_TRAMP_CONTINUE (0): reload state & jump straight back into cur_slot_entries[next_slot] */
    jit_mov_rm64(b, JREG_R15, JREG_RBP, CTX_OFF_REM_BUDGET);
    jit_mov_rm32(b, JREG_R13, JREG_RBX, CPU_OFF_SP);
    jit_mov_rm32(b, JREG_R14, JREG_RBX, CPU_OFF_FP);
    jit_mov_rm64(b, JREG_R12, JREG_RBX, CPU_OFF_SCRATCHPAD);
    jit_mov_rm64(b, JREG_RAX, JREG_RBP, CTX_OFF_IP);
    jit_mov_rm64(b, JREG_RCX, JREG_RBP, CTX_OFF_SLOTS_BASE);
    jit_sub_rr64(b, JREG_RAX, JREG_RCX);
    jit_shr_ri64(b, JREG_RAX, 3U);               /* next_slot (0..511) */
    jit_mov_rm64(b, JREG_RCX, JREG_RBP, JCTX_OFF_CUR_SLOTS);
    jit_mov_rm64_sib(b, JREG_RAX, JREG_RCX, JREG_RAX, 3U, 0);
    jit_test_rr64(b, JREG_RAX, JREG_RAX);
    uint32_t j_tramp_null = jit_jcc_rel32_ph(b, JCC_E);
    jit_jmp_r(b, JREG_RAX);

    jit_patch_rel32(b, j_tramp_null, b->pos);
    jit_mov_mi32(b, JREG_RBP, CTX_OFF_EXIT_STATUS, 0U);
    jit_patch_rel32(b, j_tramp_exit, b->pos);
    jit_mov_mi32(b, JREG_RBP, CTX_OFF_EXIT_REASON, ASM_EXIT_TRAMP);
    jit_mov_rm32(b, JREG_RAX, JREG_RBP, CTX_OFF_EXIT_STATUS);
    uint32_t j_ep2 = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_ep2, off_epilogue);

    /* Shared CALL-invoked stub bailout pad: discard return address & jump to slow_bail */
    jb_align16(b);
    uint32_t off_call_bail = b->pos;
    jit_add_ri64(b, JREG_RSP, 8);
    uint32_t j_cb = jit_jmp_rel32_ph(b);
    jit_patch_rel32(b, j_cb, off_slow_bail);

    /* ------------------------------------------------------------------ *
     * Internal shared helpers: READ_DATA, READ_CYCLE_FAST, RAW_WRITE,    *
     * DATA_WRITE                                                         *
     * ------------------------------------------------------------------ */
    uint32_t off_rdf_helper = emit_rdf_helper(b);
    uint32_t off_rcf_helper = emit_rcf_helper(b);
    uint32_t off_wrs_helper = emit_wrs_helper(b);
    uint32_t off_dws_helper = emit_dws_helper(b);

    /* ------------------------------------------------------------------ *
     * 7. stub_read_data (CALL): %eax=vma (virtual) -> %r10=word,         *
     *    updates cpu->memory_data. Preserves %rcx,%rdx,%r8,%r11.         *
     * ------------------------------------------------------------------ */
    jb_align16(b);
    uint32_t off_stub_read_data = b->pos;
    {
        JbFixList lb = { {0}, 0U, false };
        JbFixList ok = { {0}, 0U, false };

        jit_mov_rm64(b, JREG_RDI, JREG_RBX, CPU_OFF_MEM);
        jit_mov_rr32(b, JREG_R9, JREG_RAX);
        jit_sub_rm32(b, JREG_R9, JREG_RBX, CPU_OFF_SC_LOWER);
        jit_cmp_ri32(b, JREG_R9, 128);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
        jit_cmp_ri32(b, JREG_RAX, (int32_t)0xF8000000U);
        uint32_t j_z31 = jit_jcc_rel32_ph(b, JCC_AE);

        /* Map-Cache probe (%rdi = mem, %eax = vma) */
        jit_mov_rr32(b, JREG_R9, JREG_RAX);
        jit_shr_ri32(b, JREG_R9, 8U);            /* vpn */
        jit_mov_rr32(b, JREG_RSI, JREG_R9);
        jit_and_ri32(b, JREG_RSI, 1023);
        jit_lea_sib64(b, JREG_RSI, JREG_RSI, JREG_RSI, 1U, 0);
        jit_shl_ri64(b, JREG_RSI, 3U);
        jit_lea_sib64(b, JREG_RDI, JREG_RDI, JREG_RSI, 0U, MEM_OFF_MAP_CACHE); /* mc */
        jit_cmp_mi8(b, JREG_RDI, MC_OFF_VALID, 0U);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
        jit_cmp_rm32(b, JREG_R9, JREG_RDI, MC_OFF_VPN);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
        jit_mov_rm64(b, JREG_R9, JREG_RDI, MC_OFF_HOST_PAGE);
        jit_test_rr64(b, JREG_R9, JREG_R9);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
        jit_and_ri32(b, JREG_RAX, 0xFF);
        jit_mov_rm64_sib(b, JREG_R10, JREG_R9, JREG_RAX, 3U, 0);
        jit_mov_ri64(b, JREG_R9, ASM_WORD_MASK);
        jit_and_rr64(b, JREG_R10, JREG_R9);
        jit_mov_rr64(b, JREG_R9, JREG_R10);
        jit_shr_ri64(b, JREG_R9, 32U);
        jit_and_ri32(b, JREG_R9, 0x3F);
        jit_mov_ri64(b, JREG_RAX, JIT_DATA_READ_BAD_DTP_MASK);
        jit_bt_rr64(b, JREG_RAX, JREG_R9);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
        jit_cmp_mi8(b, JREG_RDI, MC_OFF_TRANSPORT_TRAP, 0U);
        jbf_add(&ok, jit_jcc_rel32_ph(b, JCC_E));
        jit_mov_ri64(b, JREG_RAX, ASM_POINTER_DTP_MASK);
        jit_bt_rr64(b, JREG_RAX, JREG_R9);
        jbf_add(&ok, jit_jcc_rel32_ph(b, JCC_AE));
        jit_mov_rr32(b, JREG_RAX, JREG_R10);
        jit_shr_ri32(b, JREG_RAX, 27U);
        jit_cmp_ri32(b, JREG_RAX, 31);
        jbf_add(&ok, jit_jcc_rel32_ph(b, JCC_E));
        jit_test_rr32(b, JREG_RAX, JREG_RAX);
        uint32_t j_eph = jit_jcc_rel32_ph(b, JCC_E);
        jit_bt_mr32(b, JREG_RBX, CPU_OFF_ZONE_OLDSPACE, JREG_RAX);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
        jbf_add(&ok, jit_jmp_rel32_ph(b));

        jit_patch_rel32(b, j_eph, b->pos);
        jit_test_mi32(b, JREG_RBX, CPU_OFF_ZONE_OLDSPACE, 1U);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
        jit_mov_rr32(b, JREG_RAX, JREG_R10);
        jit_shr_ri32(b, JREG_RAX, 21U);
        jit_and_ri32(b, JREG_RAX, 31);
        jit_mov_rm32(b, JREG_R9, JREG_RBX, CPU_OFF_EPH_OLDSPACE);
        jit_shrx32(b, JREG_R9, JREG_R9, JREG_RAX);
        jit_and_ri32(b, JREG_R9, 1);
        jit_mov_rr32(b, JREG_RAX, JREG_R10);
        jit_shr_ri32(b, JREG_RAX, 26U);
        jit_and_ri32(b, JREG_RAX, 1);
        jit_cmp_rr32(b, JREG_R9, JREG_RAX);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
        jbf_add(&ok, jit_jmp_rel32_ph(b));

        /* Zone 31 RAM / PROM */
        jit_patch_rel32(b, j_z31, b->pos);
        jit_and_ri32(b, JREG_RAX, 0x07FFFFFF);
        jit_cmp_rm32(b, JREG_RAX, JREG_RDI, MEM_OFF_RAM_WORDS);
        uint32_t j_prom = jit_jcc_rel32_ph(b, JCC_AE);
        jit_mov_rm64(b, JREG_R9, JREG_RDI, MEM_OFF_RAM);
        jit_test_rr64(b, JREG_R9, JREG_R9);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
        jit_mov_rm64_sib(b, JREG_R10, JREG_R9, JREG_RAX, 3U, 0);
        uint32_t j_zchk = jit_jmp_rel32_ph(b);

        jit_patch_rel32(b, j_prom, b->pos);
        jit_sub_ri32(b, JREG_RAX, 0x07FE0000);
        jit_cmp_ri32(b, JREG_RAX, 0x40);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));
        jit_cmp_rm32(b, JREG_RAX, JREG_RDI, MEM_OFF_BOOT_PROM_WORDS);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
        jit_mov_rm64(b, JREG_R9, JREG_RDI, MEM_OFF_BOOT_PROM);
        jit_test_rr64(b, JREG_R9, JREG_R9);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
        jit_mov_rm64_sib(b, JREG_R10, JREG_R9, JREG_RAX, 3U, 0);

        jit_patch_rel32(b, j_zchk, b->pos);
        jit_mov_ri64(b, JREG_R9, ASM_WORD_MASK);
        jit_and_rr64(b, JREG_R10, JREG_R9);
        jit_mov_rr64(b, JREG_R9, JREG_R10);
        jit_shr_ri64(b, JREG_R9, 32U);
        jit_and_ri32(b, JREG_R9, 0x3F);
        jit_mov_ri64(b, JREG_RAX, JIT_DATA_READ_BAD_DTP_MASK);
        jit_bt_rr64(b, JREG_RAX, JREG_R9);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));

        jbf_patch_all(b, &ok, b->pos);
        jit_mov_mr64(b, JREG_RBX, CPU_OFF_MEMORY_DATA, JREG_R10);
        jit_ret(b);

        jbf_patch_all(b, &lb, off_call_bail);
    }

    /* ------------------------------------------------------------------ *
     * 8. stub_write_ram (CALL): %r9=addr_word, %r10=val_word             *
     * ------------------------------------------------------------------ */
    jb_align16(b);
    uint32_t off_stub_write_ram = b->pos;
    {
        uint32_t c_wrs = jit_call_rel32_ph(b);
        jit_patch_rel32(b, c_wrs, off_wrs_helper);
        uint32_t j_bail = jit_jcc_rel32_ph(b, JCC_B);
        jit_patch_rel32(b, j_bail, off_call_bail);
        jit_ret(b);
    }

    /* ------------------------------------------------------------------ *
     * 9. stub_aref_1 (CALL): %r9=array, %r10=idx, %r11d=is_sp_pop        *
     *    Uses [rsp+8..24] (caller's reserved shadow space) for locals.   *
     * ------------------------------------------------------------------ */
    jb_align16(b);
    uint32_t off_stub_aref_1 = b->pos;
    {
        JbFixList lb = { {0}, 0U, false };

        jit_mov_rr64(b, JREG_RAX, JREG_R9);
        jit_shr_ri64(b, JREG_RAX, 32U);
        jit_and_ri32(b, JREG_RAX, 0x3F);
        jit_cmp_ri32(b, JREG_RAX, ASM_DTP_ARRAY);
        uint32_t j_arr = jit_jcc_rel32_ph(b, JCC_E);
        jit_cmp_ri32(b, JREG_RAX, ASM_DTP_STRING);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
        jit_patch_rel32(b, j_arr, b->pos);

        jit_mov_rr64(b, JREG_RAX, JREG_R10);
        jit_shr_ri64(b, JREG_RAX, 32U);
        jit_and_ri32(b, JREG_RAX, 0x3F);
        jit_cmp_ri32(b, JREG_RAX, ASM_DTP_FIXNUM);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

        jit_mov_rr32(b, JREG_RSI, JREG_R10);     /* save idx (preserved by rcf_helper) */
        jit_mov_mr32(b, JREG_RSP, 8, JREG_R9);   /* save hdr_vma */
        jit_mov_ri32(b, JREG_RDI, 6U);           /* IVORY_MEM_HEADER_READ */
        uint32_t c_hdr = jit_call_rel32_ph(b);
        jit_patch_rel32(b, c_hdr, off_rcf_helper);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));

        /* Check DTP_HEADER_I + IVORY_HEADER_I_ARRAY => tag == 0x43 */
        jit_mov_rr64(b, JREG_RAX, JREG_R10);
        jit_shr_ri64(b, JREG_RAX, 32U);
        jit_cmp_ri32(b, JREG_RAX, 0x43);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
        jit_test_ri32(b, JREG_R10, 0x00800000U); /* long_prefix_bit */
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
        jit_mov_rr32(b, JREG_RAX, JREG_R10);
        jit_and_ri32(b, JREG_RAX, 0x7FFF);       /* short_length */
        jit_cmp_rr32(b, JREG_RSI, JREG_RAX);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
        jit_mov_rr32(b, JREG_RCX, JREG_R10);
        jit_shr_ri32(b, JREG_RCX, 27U);
        jit_and_ri32(b, JREG_RCX, 7);            /* packing */
        jit_cmp_ri32(b, JREG_RCX, 5);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_A));
        jit_mov_rr32(b, JREG_RDX, JREG_R10);
        jit_shr_ri32(b, JREG_RDX, 30U);          /* elt_type */
        jit_mov_mr32(b, JREG_RSP, 12, JREG_RDX);
        jit_mov_mr32(b, JREG_RSP, 16, JREG_RCX);
        jit_mov_mr32(b, JREG_RSP, 20, JREG_RSI); /* save idx (stub_read_data clobbers %rsi) */

        /* word_vma = hdr_vma + 1 + (idx >> packing) */
        jit_shrx32(b, JREG_RAX, JREG_RSI, JREG_RCX);
        jit_add_rm32(b, JREG_RAX, JREG_RSP, 8);
        jit_add_ri32(b, JREG_RAX, 1);
        jit_mov_rr32(b, JREG_R9, JREG_RAX);
        uint32_t c_dat = jit_call_rel32_ph(b);
        jit_patch_rel32(b, c_dat, off_rdf_helper);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_B));

        jit_mov_mr64(b, JREG_RBX, CPU_OFF_MEMORY_DATA, JREG_R10);
        jit_mov_rm32(b, JREG_RDX, JREG_RSP, 12); /* elt_type */
        jit_mov_rm32(b, JREG_RCX, JREG_RSP, 16); /* packing */
        jit_mov_rm32(b, JREG_RSI, JREG_RSP, 20); /* idx */

        jit_cmp_ri32(b, JREG_RDX, 3);            /* OBJECT */
        uint32_t j_not_obj = jit_jcc_rel32_ph(b, JCC_NE);
        jit_test_rr32(b, JREG_RCX, JREG_RCX);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
        jit_mov_ri64(b, JREG_RAX, ASM_WORD_NO_CDR_MASK);
        jit_and_rr64(b, JREG_R10, JREG_RAX);
        uint32_t j_commit1 = jit_jmp_rel32_ph(b);

        jit_patch_rel32(b, j_not_obj, b->pos);
        jit_test_rr32(b, JREG_RCX, JREG_RCX);
        uint32_t j_pack0 = jit_jcc_rel32_ph(b, JCC_E);
        jit_mov_rr64(b, JREG_RAX, JREG_R10);
        jit_shr_ri64(b, JREG_RAX, 32U);
        jit_and_ri32(b, JREG_RAX, 0x3F);
        jit_cmp_ri32(b, JREG_RAX, ASM_DTP_FIXNUM);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
        jit_patch_rel32(b, j_pack0, b->pos);

        jit_bzhi32(b, JREG_RDI, JREG_RSI, JREG_RCX); /* sub_idx */
        jit_mov_ri32(b, JREG_RAX, 5U);
        jit_sub_rr32(b, JREG_RAX, JREG_RCX);         /* 5 - packing */
        jit_shlx32(b, JREG_RDI, JREG_RDI, JREG_RAX); /* shift */
        jit_shrx32(b, JREG_R10, JREG_R10, JREG_RDI);
        jit_mov_ri32(b, JREG_RAX, 32U);
        jit_shrx32(b, JREG_RAX, JREG_RAX, JREG_RCX); /* bits_per_elt */
        jit_bzhi32(b, JREG_R10, JREG_R10, JREG_RAX); /* field (zero-ext in %r10) */

        jit_test_rr32(b, JREG_RDX, JREG_RDX);
        uint32_t j_fix = jit_jcc_rel32_ph(b, JCC_E);
        jit_cmp_ri32(b, JREG_RDX, 1);
        uint32_t j_chr = jit_jcc_rel32_ph(b, JCC_E);
        /* BOOLEAN (2) */
        jit_mov_ri64(b, JREG_RAX, ASM_WORD_NIL);
        jit_mov_ri64(b, JREG_RCX, ASM_WORD_T);
        jit_test_rr32(b, JREG_R10, JREG_R10);
        jit_cmov_rr64(b, JCC_NE, JREG_RAX, JREG_RCX);
        jit_mov_rr64(b, JREG_R10, JREG_RAX);
        uint32_t j_commit2 = jit_jmp_rel32_ph(b);

        jit_patch_rel32(b, j_fix, b->pos);
        jit_mov_ri64(b, JREG_RAX, ASM_TAG_FIXNUM_HI);
        jit_or_rr64(b, JREG_R10, JREG_RAX);
        uint32_t j_commit3 = jit_jmp_rel32_ph(b);

        jit_patch_rel32(b, j_chr, b->pos);
        jit_mov_ri64(b, JREG_RAX, ASM_TAG_CHAR_HI);
        jit_or_rr64(b, JREG_R10, JREG_RAX);

        /* Commit binary pop: sp -= is_sp_pop, TOS = %r10 */
        jit_patch_rel32(b, j_commit1, b->pos);
        jit_patch_rel32(b, j_commit2, b->pos);
        jit_patch_rel32(b, j_commit3, b->pos);
        jit_sub_rr32(b, JREG_R13, JREG_R11);
        jit_mov_rr64(b, JREG_R12, JREG_R10);
        jit_mov_rr32(b, JREG_RCX, JREG_R13);
        jit_and_ri32(b, JREG_RCX, 127);
        jit_mov_mr64_sib(b, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
        jit_ret(b);

        jbf_patch_all(b, &lb, off_call_bail);
    }

    /* ------------------------------------------------------------------ *
     * 10. stub_block_write (CALL): %edi=bar_idx, %esi=no_inc,            *
     *     %r10=val_word, %r11d=is_sp_pop                                 *
     * ------------------------------------------------------------------ */
    jb_align16(b);
    uint32_t off_stub_block_write = b->pos;
    {
        JbFixList lb = { {0}, 0U, false };

        jit_test_rr32(b, JREG_R11, JREG_R11);
        uint32_t j_nosp = jit_jcc_rel32_ph(b, JCC_E);
        jit_lea_disp32(b, JREG_RAX, JREG_R13, -1);
        jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
        jit_cmp_ri32(b, JREG_RAX, 127);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
        jit_patch_rel32(b, j_nosp, b->pos);

        jit_mov_ri64(b, JREG_RAX, ASM_WORD_MASK);
        jit_and_rr64(b, JREG_R10, JREG_RAX);
        jit_mov_mr32(b, JREG_RSP, 8, JREG_RDI);  /* save bar_idx */
        jit_mov_mr32(b, JREG_RSP, 12, JREG_RSI); /* save no_inc */
        jit_mov_rm64_sib(b, JREG_R9, JREG_RBX, JREG_RDI, 3U, CPU_OFF_BAR0);
        emit_wrs_body(b, &lb);

        jit_cmp_mi32(b, JREG_RSP, 12, 0);
        uint32_t j_noinc = jit_jcc_rel32_ph(b, JCC_NE);
        jit_mov_rm32(b, JREG_RCX, JREG_RSP, 8);
        jb_inc_mr32_sib(b, JREG_RBX, JREG_RCX, 3U, CPU_OFF_BAR0);
        jit_patch_rel32(b, j_noinc, b->pos);

        jit_test_rr32(b, JREG_R11, JREG_R11);
        uint32_t j_done = jit_jcc_rel32_ph(b, JCC_E);
        jit_sub_ri32(b, JREG_R13, 1);
        jit_mov_rr32(b, JREG_RCX, JREG_R13);
        jit_and_ri32(b, JREG_RCX, 127);
        jit_mov_rm64_sib(b, JREG_R12, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE);
        jit_patch_rel32(b, j_done, b->pos);
        jit_ret(b);

        jbf_patch_all(b, &lb, off_call_bail);
    }

    /* ------------------------------------------------------------------ *
     * 11. stub_block_read (CALL): %edi=bar_idx, %esi=imm10               *
     * ------------------------------------------------------------------ */
    jb_align16(b);
    uint32_t off_stub_block_read = b->pos;
    {
        JbFixList lb = { {0}, 0U, false };

        jit_mov_mr32(b, JREG_RSP, 8, JREG_RDI);  /* save bar_idx */
        jit_mov_rm64_sib(b, JREG_R9, JREG_RBX, JREG_RDI, 3U, CPU_OFF_BAR0);
        jit_mov_rr32(b, JREG_RDI, JREG_RSI);
        jit_shr_ri32(b, JREG_RDI, 6U);           /* cycle (0..15) */
        emit_rcf_body(b, &lb);

        jit_test_ri32(b, JREG_RSI, 32U);         /* fixnum_only? */
        uint32_t j_nofix = jit_jcc_rel32_ph(b, JCC_E);
        jit_mov_rr64(b, JREG_RAX, JREG_R10);
        jit_shr_ri64(b, JREG_RAX, 32U);
        jit_and_ri32(b, JREG_RAX, 0x3F);
        jit_cmp_ri32(b, JREG_RAX, ASM_DTP_FIXNUM);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
        jit_patch_rel32(b, j_nofix, b->pos);

        /* CHECK_PUSH_FAST */
        jit_lea_disp32(b, JREG_RCX, JREG_R13, 1);
        jit_mov_rr32(b, JREG_RAX, JREG_RCX);
        jit_sub_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_SC_LOWER);
        jit_cmp_ri32(b, JREG_RAX, 112);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
        jit_mov_rr32(b, JREG_R9, JREG_RCX);
        jit_xor_rm32(b, JREG_R9, JREG_RBX, CPU_OFF_SC_OVERFLOW);
        jit_test_ri32(b, JREG_R9, 0x7CU);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));

        jit_mov_mr64(b, JREG_RBX, CPU_OFF_MEMORY_DATA, JREG_R10);
        jit_test_ri32(b, JREG_RSI, 4U);          /* no_increment? */
        uint32_t j_noinc = jit_jcc_rel32_ph(b, JCC_NE);
        jit_mov_rm32(b, JREG_RAX, JREG_RSP, 8);
        jb_inc_mr32_sib(b, JREG_RBX, JREG_RAX, 3U, CPU_OFF_BAR0);
        jit_patch_rel32(b, j_noinc, b->pos);

        jit_test_ri32(b, JREG_RSI, 16U);         /* set_cdr_next? */
        uint32_t j_nocdr = jit_jcc_rel32_ph(b, JCC_E);
        jit_mov_ri64(b, JREG_RAX, ASM_WORD_NO_CDR_MASK);
        jit_and_rr64(b, JREG_R10, JREG_RAX);
        jit_patch_rel32(b, j_nocdr, b->pos);

        jit_mov_rr32(b, JREG_R13, JREG_RCX);
        jit_and_ri32(b, JREG_RCX, 127);
        jit_mov_rr64(b, JREG_R12, JREG_R10);
        jit_mov_mr64_sib(b, JREG_RBX, JREG_RCX, 3U, CPU_OFF_STACK_CACHE, JREG_R12);
        jit_ret(b);

        jbf_patch_all(b, &lb, off_call_bail);
    }

    /* ------------------------------------------------------------------ *
     * 12. stub_block_read_test (CALL — returns on not-taken, tail-chains *
     *     on taken!): %edi=bar_idx, %esi=imm10, %r8d=(k<<16)|slot_idx    *
     *     Zero stack spills & zero ALU math on hot GC scavenger conds    *
     *     (OP1_OLDSPACEP 026, OP1_EPHEMERALP 011, RESULT_CDR_LOW 017)!   *
     * ------------------------------------------------------------------ */
    jb_align16(b);
    uint32_t off_stub_block_read_test = b->pos;
    {
        JbFixList lb = { {0}, 0U, false };
        JbFixList sense_j = { {0}, 0U, false };
        JbFixList alu_sense_j = { {0}, 0U, false };

        /* Pre-check SP in stack cache & ALU class (Boolean=0 or Adder=2 w/ load_cin==0) */
        jit_mov_rr32(b, JREG_RCX, JREG_R13);
        jit_sub_rm32(b, JREG_RCX, JREG_RBX, CPU_OFF_SC_LOWER);
        jit_cmp_ri32(b, JREG_RCX, 128);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
        jit_mov_rm32(b, JREG_R11, JREG_RBX, CPU_OFF_ALU_CTRL); /* preserved across rcf! */
        jit_mov_rr32(b, JREG_RAX, JREG_R11);
        jit_shr_ri32(b, JREG_RAX, 14U);
        jit_and_ri32(b, JREG_RAX, 3);
        jit_test_rr32(b, JREG_RAX, JREG_RAX);
        uint32_t j_alu_ok = jit_jcc_rel32_ph(b, JCC_E);
        jit_cmp_ri32(b, JREG_RAX, 2);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
        jit_test_ri32(b, JREG_R11, 0x01000000U); /* enable_load_cin */
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
        jit_patch_rel32(b, j_alu_ok, b->pos);

        /* Keep bar_idx in %edx (preserved by emit_rcf_body!) — ZERO stack spills on hot path! */
        jit_mov_rr32(b, JREG_RDX, JREG_RDI);
        jit_mov_rm64_sib(b, JREG_R9, JREG_RBX, JREG_RDX, 3U, CPU_OFF_BAR0);
        jit_mov_rr32(b, JREG_RDI, JREG_RSI);
        jit_shr_ri32(b, JREG_RDI, 6U);
        emit_rcf_body(b, &lb);

        jit_test_ri32(b, JREG_RSI, 32U);         /* fixnum_only */
        uint32_t j_nofix = jit_jcc_rel32_ph(b, JCC_E);
        jit_mov_rr64(b, JREG_RAX, JREG_R10);
        jit_shr_ri64(b, JREG_RAX, 32U);
        jit_and_ri32(b, JREG_RAX, 0x3F);
        jit_cmp_ri32(b, JREG_RAX, ASM_DTP_FIXNUM);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
        jit_patch_rel32(b, j_nofix, b->pos);

        jit_mov_rr64(b, JREG_R9, JREG_R10);      /* %r9 = orig_word for memory_data */
        jit_test_ri32(b, JREG_RSI, 16U);         /* set_cdr_next BEFORE ALU cond */
        uint32_t j_nocdr = jit_jcc_rel32_ph(b, JCC_E);
        jit_mov_ri64(b, JREG_RAX, ASM_WORD_NO_CDR_MASK);
        jit_and_rr64(b, JREG_R10, JREG_RAX);
        jit_patch_rel32(b, j_nocdr, b->pos);

        /* Check ALU-free hot GC conditions FIRST (%edx=bar_idx, %r9=orig_word, %r8=bail intact!) */
        jit_mov_rr32(b, JREG_RCX, JREG_R11);
        jit_shr_ri32(b, JREG_RCX, 16U);
        jit_and_ri32(b, JREG_RCX, 31);           /* cond */

        /* 1. OP1_OLDSPACEP (026) — #1 GC scavenger condition (inline fall-through!) */
        jit_cmp_ri32(b, JREG_RCX, 026);
        uint32_t j_not_oldsp = jit_jcc_rel32_ph(b, JCC_NE);
        jit_mov_ri32(b, JREG_RDI, 0U);
        jit_mov_rr64(b, JREG_RAX, JREG_R10);
        jit_shr_ri64(b, JREG_RAX, 32U);
        jit_and_ri32(b, JREG_RAX, 0x3F);
        jit_mov_ri64(b, JREG_RCX, ASM_POINTER_DTP_MASK);
        jit_bt_rr64(b, JREG_RCX, JREG_RAX);
        jbf_add(&sense_j, jit_jcc_rel32_ph(b, JCC_AE)); /* non-pointer -> 0 */
        jit_mov_rr32(b, JREG_RAX, JREG_R10);
        jit_shr_ri32(b, JREG_RAX, 27U);
        jit_cmp_ri32(b, JREG_RAX, 31);
        jbf_add(&sense_j, jit_jcc_rel32_ph(b, JCC_E));  /* zone 31 -> 0 */
        jit_test_rr32(b, JREG_RAX, JREG_RAX);
        uint32_t j_os_eph = jit_jcc_rel32_ph(b, JCC_E);
        jit_bt_mr32(b, JREG_RBX, CPU_OFF_ZONE_OLDSPACE, JREG_RAX);
        jb_setcc_r8(b, JCC_B, JREG_RDI);
        jbf_add(&sense_j, jit_jmp_rel32_ph(b));
        jit_patch_rel32(b, j_os_eph, b->pos);
        jit_test_mi32(b, JREG_RBX, CPU_OFF_ZONE_OLDSPACE, 1U);
        uint32_t j_os_z0all = jit_jcc_rel32_ph(b, JCC_NE);
        jit_mov_rr32(b, JREG_RCX, JREG_R10);
        jit_shr_ri32(b, JREG_RCX, 21U);
        jit_and_ri32(b, JREG_RCX, 31);
        jit_mov_rm32(b, JREG_RAX, JREG_RBX, CPU_OFF_EPH_OLDSPACE);
        jit_shrx32(b, JREG_RAX, JREG_RAX, JREG_RCX);
        jit_and_ri32(b, JREG_RAX, 1);
        jit_mov_rr32(b, JREG_RCX, JREG_R10);
        jit_shr_ri32(b, JREG_RCX, 26U);
        jit_and_ri32(b, JREG_RCX, 1);
        jit_cmp_rr32(b, JREG_RAX, JREG_RCX);
        jb_setcc_r8(b, JCC_E, JREG_RDI);
        jbf_add(&sense_j, jit_jmp_rel32_ph(b));
        jit_patch_rel32(b, j_os_z0all, b->pos);
        jit_mov_ri32(b, JREG_RDI, 1U);
        jbf_add(&sense_j, jit_jmp_rel32_ph(b));

        /* 2. OP1_EPHEMERALP (011), 3. RESULT_CDR_LOW (017), 4..6. NIL/OP2_FIX/FALSE */
        jit_patch_rel32(b, j_not_oldsp, b->pos);
        jit_cmp_ri32(b, JREG_RCX, 011); uint32_t j_ephc  = jit_jcc_rel32_ph(b, JCC_E);
        jit_cmp_ri32(b, JREG_RCX, 017); uint32_t j_cdrlo = jit_jcc_rel32_ph(b, JCC_E);
        jit_cmp_ri32(b, JREG_RCX, 014); uint32_t j_nilc  = jit_jcc_rel32_ph(b, JCC_E);
        jit_cmp_ri32(b, JREG_RCX, 015); uint32_t j_op2f  = jit_jcc_rel32_ph(b, JCC_E);
        jit_cmp_ri32(b, JREG_RCX, 016); uint32_t j_need_alu = jit_jcc_rel32_ph(b, JCC_NE);
        jit_mov_ri32(b, JREG_RDI, 0U);
        jbf_add(&sense_j, jit_jmp_rel32_ph(b));

        jit_patch_rel32(b, j_ephc, b->pos);
        jit_mov_ri32(b, JREG_RDI, 0U);
        jit_mov_rr64(b, JREG_RAX, JREG_R10);
        jit_shr_ri64(b, JREG_RAX, 32U);
        jit_and_ri32(b, JREG_RAX, 0x3F);
        jit_mov_ri64(b, JREG_RCX, ASM_POINTER_DTP_MASK);
        jit_bt_rr64(b, JREG_RCX, JREG_RAX);
        jbf_add(&sense_j, jit_jcc_rel32_ph(b, JCC_AE));
        jit_mov_rr32(b, JREG_RAX, JREG_R10);
        jit_shr_ri32(b, JREG_RAX, 27U);
        jit_test_rr32(b, JREG_RAX, JREG_RAX);
        jb_setcc_r8(b, JCC_E, JREG_RDI);
        jbf_add(&sense_j, jit_jmp_rel32_ph(b));

        jit_patch_rel32(b, j_cdrlo, b->pos);
        jit_mov_rr64(b, JREG_RDI, JREG_R10);
        jit_shr_ri64(b, JREG_RDI, 38U);
        jit_and_ri32(b, JREG_RDI, 1);
        jbf_add(&sense_j, jit_jmp_rel32_ph(b));

        jit_patch_rel32(b, j_nilc, b->pos);
        jit_mov_ri32(b, JREG_RDI, 0U);
        jit_mov_rr64(b, JREG_RAX, JREG_R10);
        jit_shr_ri64(b, JREG_RAX, 32U);
        jit_and_ri32(b, JREG_RAX, 0x3F);
        jit_cmp_ri32(b, JREG_RAX, ASM_DTP_NIL);
        jb_setcc_r8(b, JCC_E, JREG_RDI);
        jbf_add(&sense_j, jit_jmp_rel32_ph(b));

        jit_patch_rel32(b, j_op2f, b->pos);
        jit_mov_ri32(b, JREG_RDI, 0U);
        jit_mov_rr64(b, JREG_RAX, JREG_R12);
        jit_shr_ri64(b, JREG_RAX, 32U);
        jit_and_ri32(b, JREG_RAX, 0x3F);
        jit_cmp_ri32(b, JREG_RAX, ASM_DTP_FIXNUM);
        jb_setcc_r8(b, JCC_E, JREG_RDI);
        jbf_add(&sense_j, jit_jmp_rel32_ph(b));

        /* ALU-dependent conditions (EQ 010, ZERO 006, 000..005, 007): spill regs & evaluate */
        jit_patch_rel32(b, j_need_alu, b->pos);
        jit_mov_mr32(b, JREG_RSP, 8, JREG_RDX);  /* bar_idx */
        jit_mov_mr64(b, JREG_RSP, 16, JREG_R9);  /* orig_word */
        jit_mov_mr32(b, JREG_RSP, 24, JREG_R8);  /* bail_info */

        jit_mov_rr32(b, JREG_RCX, JREG_R11);
        jit_shr_ri32(b, JREG_RCX, 10U);
        jit_and_ri32(b, JREG_RCX, 0x0F);         /* fn_bits */
        jit_test_ri32(b, JREG_R11, 0xC000U);     /* fn_class == 0? */
        uint32_t j_adder = jit_jcc_rel32_ph(b, JCC_NE);

        /* Boolean evaluator -> %eax=res, %r8d=0, %r9d=0 */
        jit_mov_ri32(b, JREG_R8, 0U);
        jit_mov_ri32(b, JREG_R9, 0U);
        jb_bt_ri32(b, JREG_RCX, 0U);
        jb_sbb_rr32(b, JREG_RDX, JREG_RDX);
        jb_bt_ri32(b, JREG_RCX, 2U);
        jb_sbb_rr32(b, JREG_RDI, JREG_RDI);
        jit_xor_rr32(b, JREG_RDX, JREG_RDI);
        jit_and_rr32(b, JREG_RDX, JREG_R12);
        jit_xor_rr32(b, JREG_RDX, JREG_RDI);
        jb_bt_ri32(b, JREG_RCX, 1U);
        jb_sbb_rr32(b, JREG_RAX, JREG_RAX);
        jb_bt_ri32(b, JREG_RCX, 3U);
        jb_sbb_rr32(b, JREG_RDI, JREG_RDI);
        jit_xor_rr32(b, JREG_RAX, JREG_RDI);
        jit_and_rr32(b, JREG_RAX, JREG_R12);
        jit_xor_rr32(b, JREG_RAX, JREG_RDI);
        jit_xor_rr32(b, JREG_RDX, JREG_RAX);
        jit_and_rr32(b, JREG_RDX, JREG_R10);
        jit_xor_rr32(b, JREG_RAX, JREG_RDX);
        uint32_t j_cond = jit_jmp_rel32_ph(b);

        /* Adder evaluator */
        jit_patch_rel32(b, j_adder, b->pos);
        jit_mov_ri32(b, JREG_RDX, 0U);
        jit_test_ri32(b, JREG_RCX, 2U);
        jb_cmov_rr32(b, JCC_E, JREG_RDX, JREG_R12);
        jit_test_ri32(b, JREG_RCX, 4U);
        uint32_t j_noinv = jit_jcc_rel32_ph(b, JCC_E);
        jit_not_r32(b, JREG_RDX);
        jit_patch_rel32(b, j_noinv, b->pos);
        jit_mov_rr32(b, JREG_RAX, JREG_R10);
        jit_mov_rr32(b, JREG_RDX, JREG_RDX);
        jit_mov_rr32(b, JREG_RDI, JREG_RCX);
        jit_and_ri32(b, JREG_RDI, 1);
        jit_add_rr64(b, JREG_RAX, JREG_RDX);
        jit_add_rr64(b, JREG_RAX, JREG_RDI);
        jit_mov_rr64(b, JREG_R9, JREG_RAX);
        jit_shr_ri64(b, JREG_R9, 32U);
        jit_and_ri32(b, JREG_R9, 1);
        jit_shr_ri32(b, JREG_RCX, 2U);
        jit_and_ri32(b, JREG_RCX, 1);
        jit_xor_rr32(b, JREG_R9, JREG_RCX);      /* %r9d = op2_inv ^ cout */
        jit_mov_rr32(b, JREG_R8, JREG_R10);
        jit_xor_rr32(b, JREG_R8, JREG_RAX);
        jit_xor_rr32(b, JREG_RDX, JREG_RAX);
        jit_and_rr32(b, JREG_R8, JREG_RDX);
        jit_shr_ri32(b, JREG_R8, 31U);           /* %r8d = signed_ovf */

        /* ALU condition dispatch (EQ & ZERO first!) -> %edi (0|1) */
        jit_patch_rel32(b, j_cond, b->pos);
        jit_mov_rr32(b, JREG_RCX, JREG_R11);
        jit_shr_ri32(b, JREG_RCX, 16U);
        jit_and_ri32(b, JREG_RCX, 31);
        jit_cmp_ri32(b, JREG_RCX, 010); uint32_t j_eq   = jit_jcc_rel32_ph(b, JCC_E);
        jit_cmp_ri32(b, JREG_RCX, 006); uint32_t j_zero = jit_jcc_rel32_ph(b, JCC_E);
        jit_cmp_ri32(b, JREG_RCX, 000); uint32_t j_sle  = jit_jcc_rel32_ph(b, JCC_E);
        jit_cmp_ri32(b, JREG_RCX, 001); uint32_t j_slt  = jit_jcc_rel32_ph(b, JCC_E);
        jit_cmp_ri32(b, JREG_RCX, 002); uint32_t j_neg  = jit_jcc_rel32_ph(b, JCC_E);
        jit_cmp_ri32(b, JREG_RCX, 003); uint32_t j_ovf  = jit_jcc_rel32_ph(b, JCC_E);
        jit_cmp_ri32(b, JREG_RCX, 004); uint32_t j_ule  = jit_jcc_rel32_ph(b, JCC_E);
        jit_cmp_ri32(b, JREG_RCX, 005); uint32_t j_ult  = jit_jcc_rel32_ph(b, JCC_E);
        jit_cmp_ri32(b, JREG_RCX, 007); uint32_t j_unh  = jit_jcc_rel32_ph(b, JCC_NE);
        /* 007 HIGH-25-ZERO */
        jit_mov_ri32(b, JREG_RDI, 0U);
        jit_shr_ri32(b, JREG_RAX, 7U);
        jb_setcc_r8(b, JCC_E, JREG_RDI);
        jbf_add(&alu_sense_j, jit_jmp_rel32_ph(b));

        jit_patch_rel32(b, j_unh, b->pos);
        jit_mov_rm32(b, JREG_R8, JREG_RSP, 24);
        jbf_add(&lb, jit_jmp_rel32_ph(b));

        jit_patch_rel32(b, j_eq, b->pos);
        jit_mov_ri32(b, JREG_RDI, 0U);
        jit_test_rr32(b, JREG_RAX, JREG_RAX);
        jbf_add(&alu_sense_j, jit_jcc_rel32_ph(b, JCC_NE));
        jit_mov_rr64(b, JREG_RAX, JREG_R10);
        jit_xor_rr64(b, JREG_RAX, JREG_R12);
        jit_shr_ri64(b, JREG_RAX, 32U);
        jit_test_ri32(b, JREG_RAX, 0x3FU);
        jb_setcc_r8(b, JCC_E, JREG_RDI);
        jbf_add(&alu_sense_j, jit_jmp_rel32_ph(b));

        jit_patch_rel32(b, j_zero, b->pos);
        jit_mov_ri32(b, JREG_RDI, 0U);
        jit_test_rr32(b, JREG_RAX, JREG_RAX);
        jb_setcc_r8(b, JCC_E, JREG_RDI);
        jbf_add(&alu_sense_j, jit_jmp_rel32_ph(b));

        jit_patch_rel32(b, j_sle, b->pos);
        jit_mov_rr32(b, JREG_RDI, JREG_RAX);
        jit_shr_ri32(b, JREG_RDI, 31U);
        jit_xor_rr32(b, JREG_RDI, JREG_R8);
        jit_test_rr32(b, JREG_RAX, JREG_RAX);
        jb_setcc_r8(b, JCC_E, JREG_RAX);
        jit_movzx_r32_r8(b, JREG_RAX, JREG_RAX);
        jit_or_rr32(b, JREG_RDI, JREG_RAX);
        jbf_add(&alu_sense_j, jit_jmp_rel32_ph(b));

        jit_patch_rel32(b, j_slt, b->pos);
        jit_mov_rr32(b, JREG_RDI, JREG_RAX);
        jit_shr_ri32(b, JREG_RDI, 31U);
        jit_xor_rr32(b, JREG_RDI, JREG_R8);
        jbf_add(&alu_sense_j, jit_jmp_rel32_ph(b));

        jit_patch_rel32(b, j_neg, b->pos);
        jit_mov_rr32(b, JREG_RDI, JREG_RAX);
        jit_shr_ri32(b, JREG_RDI, 31U);
        jbf_add(&alu_sense_j, jit_jmp_rel32_ph(b));

        jit_patch_rel32(b, j_ovf, b->pos);
        jit_mov_rr32(b, JREG_RDI, JREG_R8);
        jbf_add(&alu_sense_j, jit_jmp_rel32_ph(b));

        jit_patch_rel32(b, j_ule, b->pos);
        jit_mov_ri32(b, JREG_RDI, 0U);
        jit_test_rr32(b, JREG_RAX, JREG_RAX);
        jb_setcc_r8(b, JCC_E, JREG_RDI);
        jit_or_rr32(b, JREG_RDI, JREG_R9);
        jbf_add(&alu_sense_j, jit_jmp_rel32_ph(b));

        jit_patch_rel32(b, j_ult, b->pos);
        jit_mov_rr32(b, JREG_RDI, JREG_R9);

        jbf_patch_all(b, &alu_sense_j, b->pos);
        jit_mov_rm32(b, JREG_RDX, JREG_RSP, 8);  /* restore bar_idx */
        jit_mov_rm64(b, JREG_R9, JREG_RSP, 16);  /* restore orig_word */
        jit_mov_rm32(b, JREG_R8, JREG_RSP, 24);  /* restore bail_info */

        /* Sense polarity check (%edi=cond_val, %edx=bar_idx, %r9=orig_word, %r8=bail) */
        jbf_patch_all(b, &sense_j, b->pos);
        jit_shr_ri32(b, JREG_R11, 21U);
        jit_and_ri32(b, JREG_R11, 1);
        jit_xor_rr32(b, JREG_RDI, JREG_R11);
        uint32_t j_taken = jit_jcc_rel32_ph(b, JCC_NE);

        /* NOT TAKEN (hot fall-through >90%!): commit memory_data, bump BAR unless no_inc, RET! */
        jit_mov_mr64(b, JREG_RBX, CPU_OFF_MEMORY_DATA, JREG_R9);
        jit_test_ri32(b, JREG_RSI, 4U);
        uint32_t j_noinc = jit_jcc_rel32_ph(b, JCC_NE);
        jb_inc_mr32_sib(b, JREG_RBX, JREG_RDX, 3U, CPU_OFF_BAR0);
        jit_patch_rel32(b, j_noinc, b->pos);
        jit_ret(b);

        /* TAKEN (cold): validate NOS (sp-1) PC, commit memory_data, tail-chain via cross_page_chk_irq! */
        jit_patch_rel32(b, j_taken, b->pos);
        jit_lea_disp32(b, JREG_RAX, JREG_R13, -1);
        jit_mov_rr32(b, JREG_RCX, JREG_RAX);
        jit_sub_rm32(b, JREG_RCX, JREG_RBX, CPU_OFF_SC_LOWER);
        jit_cmp_ri32(b, JREG_RCX, 128);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_AE));
        jit_and_ri32(b, JREG_RAX, 127);
        jit_mov_rm64_sib(b, JREG_R10, JREG_RBX, JREG_RAX, 3U, CPU_OFF_STACK_CACHE);
        jit_mov_rr64(b, JREG_RCX, JREG_R10);
        jit_shr_ri64(b, JREG_RCX, 32U);
        jit_and_ri32(b, JREG_RCX, 0x3F);
        jit_sub_ri32(b, JREG_RCX, ASM_DTP_EVEN_PC);
        jit_cmp_ri32(b, JREG_RCX, 1);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_A));
        /* Commit memory_data (BAR NOT incremented), pop ret addr, sub (k+1) from %r15, chain! */
        jit_mov_mr64(b, JREG_RBX, CPU_OFF_MEMORY_DATA, JREG_R9);
        jit_add_ri64(b, JREG_RSP, 8);
        jit_shr_ri32(b, JREG_R8, 16U);
        jit_add_ri32(b, JREG_R8, 1);
        jit_sub_rr64(b, JREG_R15, JREG_R8);
        jit_mov_rr32(b, JREG_RAX, JREG_R10);     /* target_vma (%ecx already == target_phase!) */
        uint32_t j_cp = jit_jmp_rel32_ph(b);
        jit_patch_rel32(b, j_cp, off_cross_page_chk_irq);

        jbf_patch_all(b, &lb, off_call_bail);
    }

    /* ------------------------------------------------------------------ *
     * 13. stub_finish_call_n (TAIL-JMP): %edx=hw, %esi=next_slot (-1..514),
     *     %r8d = (k << 16) | slot_idx                                    *
     * ------------------------------------------------------------------ */
    jb_align16(b);
    uint32_t off_stub_finish_call_n = b->pos;
    {
        JbFixList lb = { {0}, 0U, false };

        jit_movzx_r32_r8(b, JREG_RDI, JREG_RDX); /* imm8 = 1 + nargs */
        jit_test_rr32(b, JREG_RDI, JREG_RDI);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_E));
        jit_sub_ri32(b, JREG_RDI, 1);            /* nargs */
        jit_mov_rr32(b, JREG_R11, JREG_RDX);
        jit_shr_ri32(b, JREG_R11, 8U);
        jit_and_ri32(b, JREG_R11, 3);            /* disp */

        jit_mov_rm32(b, JREG_R9, JREG_RBX, CPU_OFF_CR);
        jit_test_ri32(b, JREG_R9, 0x38000000U);  /* trace bits -> C */
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));

        /* Control stack overflow pre-check */
        jit_mov_rr32(b, JREG_RAX, JREG_R9);
        jit_shr_ri32(b, JREG_RAX, 30U);
        jit_cmp_ri32(b, JREG_RAX, 2);
        uint32_t j_stk_ok1 = jit_jcc_rel32_ph(b, JCC_AE);
        jit_test_rr32(b, JREG_RAX, JREG_RAX);
        uint32_t j_stk_ex = jit_jcc_rel32_ph(b, JCC_NE);
        jit_mov_rm32(b, JREG_RCX, JREG_RBX, CPU_OFF_SCRATCHPAD + 32);
        jit_test_rr32(b, JREG_RCX, JREG_RCX);
        uint32_t j_stk_ok2 = jit_jcc_rel32_ph(b, JCC_E);
        jit_cmp_rr32(b, JREG_R13, JREG_RCX);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_A));
        uint32_t j_stk_ok3 = jit_jmp_rel32_ph(b);

        jit_patch_rel32(b, j_stk_ex, b->pos);
        jit_mov_rm32(b, JREG_RCX, JREG_RBX, CPU_OFF_SCRATCHPAD + 40);
        jit_test_rr32(b, JREG_RCX, JREG_RCX);
        uint32_t j_stk_ok4 = jit_jcc_rel32_ph(b, JCC_E);
        jit_cmp_rr32(b, JREG_R13, JREG_RCX);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_A));

        jit_patch_rel32(b, j_stk_ok1, b->pos);
        jit_patch_rel32(b, j_stk_ok2, b->pos);
        jit_patch_rel32(b, j_stk_ok3, b->pos);
        jit_patch_rel32(b, j_stk_ok4, b->pos);

        /* Validate callee_pc = cpu->continuation */
        jit_mov_rm64(b, JREG_R10, JREG_RBX, CPU_OFF_CONT);
        jit_mov_rr64(b, JREG_RAX, JREG_R10);
        jit_shr_ri64(b, JREG_RAX, 32U);
        jit_and_ri32(b, JREG_RAX, 0x3F);
        jit_mov_ri32(b, JREG_RDX, 0U);           /* callee_phase = 0 */
        jit_cmp_ri32(b, JREG_RAX, ASM_DTP_COMPILED_FN);
        uint32_t j_c_ok1 = jit_jcc_rel32_ph(b, JCC_E);
        jit_cmp_ri32(b, JREG_RAX, ASM_DTP_EVEN_PC);
        uint32_t j_c_ok2 = jit_jcc_rel32_ph(b, JCC_E);
        jit_cmp_ri32(b, JREG_RAX, ASM_DTP_ODD_PC);
        jbf_add(&lb, jit_jcc_rel32_ph(b, JCC_NE));
        jit_mov_ri32(b, JREG_RDX, 1U);           /* callee_phase = 1 */
        jit_patch_rel32(b, j_c_ok1, b->pos);
        jit_patch_rel32(b, j_c_ok2, b->pos);

        /* Compute caller return PC from %esi (signed next_slot_idx) -> cpu->continuation */
        jit_movsx_r64_r32(b, JREG_RAX, JREG_RSI);
        jit_mov_rm32(b, JREG_RCX, JREG_RBP, CTX_OFF_PAGE_BASE_VMA);
        jit_shl_ri64(b, JREG_RCX, 1U);
        jit_add_rr64(b, JREG_RAX, JREG_RCX);
        jit_mov_rr64(b, JREG_RCX, JREG_RAX);
        jit_and_ri32(b, JREG_RCX, 1);
        jit_add_ri32(b, JREG_RCX, ASM_DTP_EVEN_PC);
        jit_shl_ri64(b, JREG_RCX, 32U);
        jit_shr_ri64(b, JREG_RAX, 1U);
        jit_mov_rr32(b, JREG_RAX, JREG_RAX);
        jit_or_rr64(b, JREG_RAX, JREG_RCX);
        jit_mov_mr64(b, JREG_RBX, CPU_OFF_CONT, JREG_RAX);

        /* Commit new_fp, new_lp, new_cr */
        jit_mov_rr32(b, JREG_RCX, JREG_R9);
        jit_shr_ri32(b, JREG_RCX, 8U);
        jit_and_ri32(b, JREG_RCX, 1);            /* extra_argument */
        jit_mov_rr32(b, JREG_RAX, JREG_R13);
        jit_sub_rr32(b, JREG_RAX, JREG_RDI);
        jit_sub_rr32(b, JREG_RAX, JREG_RCX);
        jit_sub_ri32(b, JREG_RAX, 1);            /* new_fp */
        jit_lea_disp32(b, JREG_RSI, JREG_R13, 1); /* new_lp (zero-extended) */
        jit_mov_rr32(b, JREG_RCX, JREG_RAX);
        jit_sub_rr32(b, JREG_RCX, JREG_R14);
        jit_and_ri32(b, JREG_RCX, 0xFF);
        jit_shl_ri32(b, JREG_RCX, 9U);           /* caller_frame_size << 9 */
        jit_mov_rr32(b, JREG_RDI, JREG_RSI);
        jit_sub_rr32(b, JREG_RDI, JREG_RAX);
        jit_and_ri32(b, JREG_RDI, 0xFF);         /* argument_size */
        jit_shl_ri32(b, JREG_R11, 18U);          /* disp << 18 */
        jit_and_ri32(b, JREG_R9, (int32_t)0xF8300000U);
        jit_or_rr32(b, JREG_R9, JREG_R11);
        jit_or_rr32(b, JREG_R9, JREG_RCX);
        jit_or_rr32(b, JREG_R9, JREG_RDI);
        jit_mov_mr32(b, JREG_RBX, CPU_OFF_CR, JREG_R9);
        jit_mov_rr32(b, JREG_R14, JREG_RAX);     /* FP = new_fp */
        jit_mov_ri64(b, JREG_RCX, ASM_TAG_LOCATIVE_HI);
        jit_or_rr64(b, JREG_RCX, JREG_RSI);
        jit_mov_mr64(b, JREG_RBX, CPU_OFF_LP, JREG_RCX);

        /* Decrement %r15 by (k + 1) and chain to cross_page_chk_irq! */
        jit_shr_ri32(b, JREG_R8, 16U);
        jit_add_ri32(b, JREG_R8, 1);
        jit_sub_rr64(b, JREG_R15, JREG_R8);
        jit_mov_rr32(b, JREG_RAX, JREG_R10);     /* callee_vma */
        jit_mov_rr32(b, JREG_RCX, JREG_RDX);     /* callee_phase */
        uint32_t j_cp = jit_jmp_rel32_ph(b);
        jit_patch_rel32(b, j_cp, off_cross_page_chk_irq);

        jbf_patch_all(b, &lb, off_slow_bail);    /* TAIL-JMP: jump directly to slow_bail! */
    }

    /* ------------------------------------------------------------------ *
     * 14..36. Stage 3.1 + Wave 2 Shared Hot-Op Stubs                     *
     * ------------------------------------------------------------------ */
    uint32_t off_stub_car                = emit_stub_car(b, off_rdf_helper, off_call_bail);
    uint32_t off_stub_cdr                = emit_stub_cdr(b, off_rdf_helper, off_call_bail);
    uint32_t off_stub_memory_read        = emit_stub_memory_read(b, off_call_bail);
    uint32_t off_stub_memory_read_addr   = emit_stub_memory_read_address(b, off_rcf_helper, off_call_bail);
    uint32_t off_stub_memory_write       = emit_stub_memory_write(b, off_rcf_helper, off_wrs_helper, off_call_bail);
    uint32_t off_stub_p_dpb              = emit_stub_p_dpb(b, off_rcf_helper, off_wrs_helper, off_call_bail);
    uint32_t off_stub_block_write_pair   = emit_stub_block_write_pair(b, off_call_bail);
    uint32_t off_stub_block_read_shift   = emit_stub_block_read_shift(b, off_rcf_helper, off_call_bail);
    uint32_t off_stub_block_read_alu     = emit_stub_block_read_alu(b, off_rcf_helper, off_call_bail);
    uint32_t off_stub_push_lexical_var   = emit_stub_push_lexical_var(b, off_rdf_helper, off_call_bail);
    uint32_t off_stub_stack_blt_address  = emit_stub_stack_blt_address(b, off_call_bail);
    uint32_t off_stub_fast_aref_1        = emit_stub_fast_aref_1(b, off_rdf_helper, off_call_bail);
    uint32_t off_stub_fw_call_indirect   = emit_stub_fw_call_indirect(b, off_rdf_helper, off_call_bail);
    uint32_t off_stub_start_call         = emit_stub_start_call(b, off_rdf_helper, off_call_bail);
    uint32_t off_stub_rplaca             = emit_stub_rplaca(b, off_dws_helper, off_call_bail);
    uint32_t off_stub_rplacd             = emit_stub_rplacd(b, off_rcf_helper, off_dws_helper, off_call_bail);
    uint32_t off_stub_rgetf              = emit_stub_rgetf(b, off_rdf_helper, off_rcf_helper, off_call_bail);
    uint32_t off_stub_aset_1             = emit_stub_aset_1(b, off_rdf_helper, off_rcf_helper, off_dws_helper, off_call_bail);
    uint32_t off_stub_store_conditional  = emit_stub_store_conditional(b, off_call_bail);
    uint32_t off_stub_push_instance_var  = emit_stub_push_instance_var(b, off_rdf_helper, off_rcf_helper, off_call_bail);
    uint32_t off_stub_take_values        = emit_stub_take_values(b, off_call_bail);
    uint32_t off_stub_return_single      = emit_stub_return_single(b, off_cross_page_chk_irq, off_slow_bail);
    uint32_t off_stub_return_multiple    = emit_stub_return_multiple(b, off_cross_page_chk_irq, off_slow_bail);

    if (b->oom || b->pos > IVORY_JIT_STUB_BYTES) {
        return false;
    }

    /* Commit/flip stub slab (2 MiB THP slab on Linux, 64 KiB on Windows) strictly RW -> RX */
    uint32_t stub_slab = IVORY_JIT_CODE_START_OFF;
    if (jit->arena_committed < stub_slab) {
        if (!emu_os_jit_commit_rw(jit->arena_base, stub_slab)) {
            return false;
        }
        emu_os_jit_advise_hugepage(jit->arena_base, stub_slab);
        jit->arena_committed = stub_slab;
    } else {
        if (!emu_os_jit_protect_rw(jit->arena_base, stub_slab)) {
            return false;
        }
    }
    memcpy(jit->arena_base, jit->scratch, b->pos);
    if (stub_slab > b->pos) {
        memset(jit->arena_base + b->pos, 0xCCU, stub_slab - b->pos);
    }
    if (!emu_os_jit_protect_rx(jit->arena_base, stub_slab)) {
        return false;
    }

    uint8_t *base = jit->arena_base;
    void *enter_ptr = (void *)(base + off_enter);
    memcpy(&jit->stubs.enter, &enter_ptr, sizeof(jit->stubs.enter));
    jit->stubs.slow_bail              = base + off_slow_bail;
    jit->stubs.cross_page             = base + off_cross_page;
    jit->stubs.cross_page_chk_irq     = base + off_cross_page_chk_irq;
    jit->stubs.exit_budget_slot       = base + off_exit_budget_slot;
    jit->stubs.exit_budget_pc         = base + off_exit_budget_pc;
    jit->stubs.exit_low_budget        = base + off_exit_low_budget;
    jit->stubs.exit_new_leader        = base + off_exit_new_leader;
    jit->stubs.stub_read_data         = base + off_stub_read_data;
    jit->stubs.stub_write_ram         = base + off_stub_write_ram;
    jit->stubs.stub_aref_1            = base + off_stub_aref_1;
    jit->stubs.stub_block_write       = base + off_stub_block_write;
    jit->stubs.stub_block_write_pair  = base + off_stub_block_write_pair;
    jit->stubs.stub_block_read        = base + off_stub_block_read;
    jit->stubs.stub_block_read_test   = base + off_stub_block_read_test;
    jit->stubs.stub_block_read_alu    = base + off_stub_block_read_alu;
    jit->stubs.stub_block_read_shift  = base + off_stub_block_read_shift;
    jit->stubs.stub_car               = base + off_stub_car;
    jit->stubs.stub_cdr               = base + off_stub_cdr;
    jit->stubs.stub_memory_read       = base + off_stub_memory_read;
    jit->stubs.stub_memory_read_address = base + off_stub_memory_read_addr;
    jit->stubs.stub_memory_write      = base + off_stub_memory_write;
    jit->stubs.stub_p_dpb             = base + off_stub_p_dpb;
    jit->stubs.stub_push_lexical_var  = base + off_stub_push_lexical_var;
    jit->stubs.stub_stack_blt_address = base + off_stub_stack_blt_address;
    jit->stubs.stub_fast_aref_1       = base + off_stub_fast_aref_1;
    jit->stubs.stub_fw_call_indirect  = base + off_stub_fw_call_indirect;
    jit->stubs.stub_start_call        = base + off_stub_start_call;
    jit->stubs.stub_rplaca            = base + off_stub_rplaca;
    jit->stubs.stub_rplacd            = base + off_stub_rplacd;
    jit->stubs.stub_rgetf             = base + off_stub_rgetf;
    jit->stubs.stub_aset_1            = base + off_stub_aset_1;
    jit->stubs.stub_store_conditional = base + off_stub_store_conditional;
    jit->stubs.stub_push_instance_var = base + off_stub_push_instance_var;
    jit->stubs.stub_take_values       = base + off_stub_take_values;
    jit->stubs.stub_finish_call_n     = base + off_stub_finish_call_n;
    jit->stubs.stub_return_single     = base + off_stub_return_single;
    jit->stubs.stub_return_multiple   = base + off_stub_return_multiple;
    jit->tramp_bound = fn_addr;
    return true;
}


#else /* !defined(__x86_64__) || defined(IVORY_FORCE_PORTABLE) */

bool ivory_jit_emit_stubs(IvoryJitState *jit, IvoryJitSlowTrampFn slow_trampoline_fn) {
    (void)jit; (void)slow_trampoline_fn;
    return false;
}

#endif /* __x86_64__ && !IVORY_FORCE_PORTABLE */
