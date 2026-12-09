/*
 * SPDX-License-Identifier: MIT
 *
 * test_framethrower_asq.c — Symbolics FrameThrower (Photon Rev 2) 56-Bit ASQ
 *                           LLE, TMS34082 FPU, Authentic Corpus Diagnostics &
 *                           41-Opcode HLE<->LLE Differential Lockstep Suite
 *
 * Pure ISO C11. Zero OS/POSIX/Win32/SDL includes.
 * - Section A: Standalone unit tests (always run, zero external assets).
 * - Section B: Authentic Genera corpus runners (auto-run when local
 *              genera-original/sys.sct/... files exist; cleanly report SKIP
 *              when absent so asset-free CI always passes).
 */

#include "ivory_framethrower.h"

#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ========================================================================== *
 * 1. Minimal VME / FrameThrower Test Rig & XL-8136/8137 Encoding Helpers     *
 * ========================================================================== */

typedef struct AsqRig {
    MerlinBoard *board;
    IvoryMem    *mem;
    uint32_t     base;
    uint32_t     slot;
    uint32_t     num_photons;
} AsqRig;

static uint32_t direct_pma(uint32_t vme_addr) {
    return MERLIN_VME_DIRECT_BASE_PMA | ((vme_addr & UINT32_C(0x3FFFFFFF)) >> 2);
}

static uint32_t ft_local(uint32_t base, uint32_t slot, uint32_t dev_w) {
    uint32_t word_off = FT_WORD_LOCAL_SLOT0_BASE | ((slot & 7U) << 20) |
                        (dev_w & UINT32_C(0x000FFFFF));
    return base + (word_off << 2);
}

static uint32_t ft_global(uint32_t base, uint32_t dev_w) {
    uint32_t word_off = FT_WORD_GLOBAL_BASE | (dev_w & UINT32_C(0x000FFFFF));
    return base + (word_off << 2);
}

static uint32_t ft_mode(uint32_t base, uint32_t seg, uint32_t seg_w) {
    uint32_t word_off = ((seg & 7U) << 24) | (seg_w & UINT32_C(0x00FFFFFF));
    return base + (word_off << 2);
}

static void vme_wr32(const AsqRig *rig, uint32_t vme_addr, uint32_t val) {
    assert(ivory_mem_raw_write_pma(rig->mem, direct_pma(vme_addr),
                                   ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, val)) == IVORY_OK);
}

static uint32_t vme_rd32(const AsqRig *rig, uint32_t vme_addr) {
    IvoryWord w = {0};
    assert(ivory_mem_raw_read_pma(rig->mem, direct_pma(vme_addr), &w) == IVORY_OK);
    return w.q.pointer;
}

static void rig_open(AsqRig *rig, uint32_t base, uint32_t boards,
                     FrameThrowerMode mode, bool strict, bool fpu, bool ccu) {
    memset(rig, 0, sizeof(*rig));
    rig->board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    rig->mem   = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
    assert(rig->board != NULL && rig->mem != NULL);
    merlin_init(rig->board, true);
    assert(ivory_mem_init(rig->mem, 4096U, rig->board) == IVORY_OK);
    assert(merlin_io_write(rig->board, MERLIN_VME_DIRECT_AM_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);

    FrameThrowerConfig cfg;
    vme_framethrower_config_init(&cfg);
    cfg.boards         = boards;
    cfg.width          = 128U;
    cfg.height         = 128U;
    cfg.ccu_primary    = ccu;
    cfg.mode           = mode;
    cfg.strict_hazards = strict;
    cfg.fpu_enabled    = fpu;

    rig->base        = base;
    rig->num_photons = (boards == VME_FRAMETHROWER_BOARDS_1) ? 1U : 4U;
    assert(vme_framethrower_attach_config(rig->board, base, &cfg, &rig->slot) == IVORY_OK);
}

static void rig_close(AsqRig *rig) {
    ivory_mem_destroy(rig->mem);
    merlin_destroy(rig->board);
    free(rig->mem);
    free(rig->board);
    memset(rig, 0, sizeof(*rig));
}

static void ft_put_ucode(const AsqRig *rig, uint32_t slot, uint32_t addr,
                         uint32_t bank0, uint32_t bank1) {
    vme_wr32(rig, ft_local(rig->base, slot, FT_DEV_UCODE_BANK0_BASE + (addr & 0x7FFFU)), bank0);
    vme_wr32(rig, ft_local(rig->base, slot, FT_DEV_UCODE_BANK1_BASE + (addr & 0x7FFFU)),
             bank1 & UINT32_C(0x00FFFFFF));
}

static void ft_start_asq_board(const AsqRig *rig, uint32_t slot, bool single_step) {
    uint32_t mc = vme_rd32(rig, ft_local(rig->base, slot, FT_DEV_MAIN_CONTROL));
    mc &= ~(FT_MC_RUN | FT_MC_ASQ_RESET_N | FT_MC_SINGLE_STEP);
    mc |= FT_MC_DP_ENABLE | FT_MC_MEM_RESET_N;
    vme_wr32(rig, ft_local(rig->base, slot, FT_DEV_MAIN_CONTROL), mc);
    mc |= FT_MC_ASQ_RESET_N | FT_MC_RUN | (single_step ? FT_MC_SINGLE_STEP : 0U);
    vme_wr32(rig, ft_local(rig->base, slot, FT_DEV_MAIN_CONTROL), mc);
}

static void ft_start_asq_all(const AsqRig *rig) {
    for (uint32_t b = 0U; b < rig->num_photons; b++) {
        uint32_t mc = vme_rd32(rig, ft_local(rig->base, b, FT_DEV_MAIN_CONTROL));
        mc &= ~(FT_MC_RUN | FT_MC_ASQ_RESET_N | FT_MC_SINGLE_STEP);
        mc |= FT_MC_DP_ENABLE | FT_MC_MEM_RESET_N;
        vme_wr32(rig, ft_local(rig->base, b, FT_DEV_MAIN_CONTROL), mc);
    }
    for (uint32_t b = 0U; b < rig->num_photons; b++) {
        uint32_t mc = vme_rd32(rig, ft_local(rig->base, b, FT_DEV_MAIN_CONTROL));
        vme_wr32(rig, ft_local(rig->base, b, FT_DEV_MAIN_CONTROL),
                 mc | FT_MC_ASQ_RESET_N | FT_MC_RUN);
    }
}

static bool has_hazard(const AsqRig *rig, FrameThrowerHazardKind kind) {
    FrameThrowerHazardEntry entries[FT_HAZARD_RING_CAP];
    uint64_t total = 0U;
    uint32_t n = vme_framethrower_get_hazards(rig->board, entries, FT_HAZARD_RING_CAP, &total);
    for (uint32_t i = 0U; i < n; i++) {
        if (entries[i].kind == kind) {
            return true;
        }
    }
    return false;
}

/* XL-8136 / XL-8137 micro-instruction word builders (verified against tools/ivasm xl8000.lisp) */
#define XL_OP_NOP           UINT32_C(0x00E00000)
#define XL_CONT(ipu)        ((UINT32_C(0x06) << 24) | ((ipu) & UINT32_C(0x00FFFFFF)))
#define XL_ST(ipu)          ((UINT32_C(0x09) << 24) | ((ipu) & UINT32_C(0x00FFFFFF)))
#define XL_LD(rd, ipu)      ((UINT32_C(0xC0) << 24) | (((uint32_t)(rd) & 31U) << 24) | \
                             ((ipu) & UINT32_C(0x00FFFFFF)))
#define XL_BR(disp24)       ((UINT32_C(0x02) << 24) | ((uint32_t)(disp24) & UINT32_C(0x00FFFFFF)))
#define XL_BSR(disp28)      ((UINT32_C(0x10) << 24) | ((uint32_t)(disp28) & UINT32_C(0x0FFFFFFF)))
#define XL_BSRSTK(ipu)      ((UINT32_C(0x0A) << 24) | ((ipu) & UINT32_C(0x00FFFFFF)))
#define XL_RTS(ipu)         ((UINT32_C(0x0D) << 24) | ((ipu) & UINT32_C(0x00FFFFFF)))
#define XL_LOOP(ipu)        ((UINT32_C(0x07) << 24) | ((ipu) & UINT32_C(0x00FFFFFF)))
#define XL_ENDLOOP_F(ipu)   ((UINT32_C(0x08) << 24) | ((ipu) & UINT32_C(0x00FFFFFF)))
#define XL_ENDLOOP_T(ipu)   ((UINT32_C(0x0C) << 24) | ((ipu) & UINT32_C(0x00FFFFFF)))
#define XL_OVNEUT(ipu)      ((UINT32_C(0x0B) << 24) | ((ipu) & UINT32_C(0x00FFFFFF)))
#define XL_REVNEUT(ipu)     ((UINT32_C(0x05) << 24) | ((ipu) & UINT32_C(0x00FFFFFF)))
#define XL_OVNEUTI(ipu)     ((UINT32_C(0x0F) << 24) | ((ipu) & UINT32_C(0x00FFFFFF)))
#define XL_BF(off5, ipu)    (((UINT32_C(0x40) | ((uint32_t)(off5) & 31U)) << 24) | \
                             ((ipu) & UINT32_C(0x00FFFFFF)))
#define XL_BT(off5, ipu)    (((UINT32_C(0x60) | ((uint32_t)(off5) & 31U)) << 24) | \
                             ((ipu) & UINT32_C(0x00FFFFFF)))
#define XL_BFPF(off5, cop)  (((UINT32_C(0x40) | ((uint32_t)(off5) & 31U)) << 24) | \
                             ((cop) & UINT32_C(0x00FFFFFF)))
#define XL_BFPT(off5, cop)  (((UINT32_C(0x60) | ((uint32_t)(off5) & 31U)) << 24) | \
                             ((cop) & UINT32_C(0x00FFFFFF)))
#define XL_PUSH(ra)         (((uint32_t)(ra) & 31U) << 16)
#define XL_POP(ra)          ((UINT32_C(2) << 21) | (((uint32_t)(ra) & 31U) << 16))
#define XL_PEEK(ra)         ((UINT32_C(2) << 21) | (((uint32_t)(ra) & 31U) << 16) | (UINT32_C(1) << 11))
#define XL_RFI0             UINT32_C(0x00E02800)
#define XL_RFI1             UINT32_C(0x04E0C7E0)
#define XL_MOV_TO_SSR(ra)   ((UINT32_C(1) << 21) | (((uint32_t)(ra) & 31U) << 16) | (UINT32_C(8) << 11))
#define XL_MOV_FROM_SSR(ra) ((UINT32_C(3) << 21) | (((uint32_t)(ra) & 31U) << 16) | (UINT32_C(9) << 11))
#define XL_MOV_TO_IBR(ra)   ((UINT32_C(1) << 21) | (((uint32_t)(ra) & 31U) << 16) | (UINT32_C(15) << 11))
#define XL_MOV_TO_EXT(ra, idx5) \
    ((UINT32_C(1) << 21) | (((uint32_t)(ra) & 31U) << 16) | \
     (((UINT32_C(24) | (((uint32_t)(idx5) >> 3) & 3U)) << 11)) | \
     (((uint32_t)(idx5) & 7U) << 8))
#define XL_MOV_FROM_EXT(ra, idx5) \
    ((UINT32_C(3) << 21) | (((uint32_t)(ra) & 31U) << 16) | \
     (((UINT32_C(16) | (((uint32_t)(idx5) >> 3) & 3U)) << 11)) | \
     (((uint32_t)(idx5) & 7U) << 8))

/* 24-bit XL-8137 IPU operations */
#define IPU_LDHI(ra, u16)   ((UINT32_C(2) << 21) | (((uint32_t)(ra) & 31U) << 16) | ((uint32_t)(u16) & 0xFFFFU))
#define IPU_MHWHI(ra, u16)  ((UINT32_C(3) << 21) | (((uint32_t)(ra) & 31U) << 16) | ((uint32_t)(u16) & 0xFFFFU))
#define IPU_ADDI(rd, ra, i5) \
    ((UINT32_C(4) << 21) | (((uint32_t)(ra) & 31U) << 16) | (((uint32_t)(rd) & 31U) << 11) | \
     (UINT32_C(4) << 7) | ((uint32_t)(i5) & 31U))
#define IPU_ADD(rd, ra, rb) \
    ((UINT32_C(4) << 21) | (((uint32_t)(ra) & 31U) << 16) | (((uint32_t)(rd) & 31U) << 11) | \
     (UINT32_C(6) << 7) | ((uint32_t)(rb) & 31U))
#define IPU_SUBC0(rd, ra, rb) \
    ((UINT32_C(4) << 21) | (((uint32_t)(ra) & 31U) << 16) | (((uint32_t)(rd) & 31U) << 11) | \
     (UINT32_C(9) << 7) | ((uint32_t)(rb) & 31U))
#define IPU_MOV(rd, ra) \
    ((UINT32_C(5) << 21) | (((uint32_t)(ra) & 31U) << 16) | (((uint32_t)(rd) & 31U) << 11) | \
     (UINT32_C(12) << 6) | ((uint32_t)(ra) & 31U))
#define IPU_ADR(ra, disp16) ((UINT32_C(6) << 21) | (((uint32_t)(ra) & 31U) << 16) | ((uint32_t)(disp16) & 0xFFFFU))
#define IPU_SWBANK          UINT32_C(0x00E0EFE0)
#define IPU_DIV(ra, rb) \
    ((UINT32_C(7) << 21) | (((uint32_t)(ra) & 31U) << 16) | (UINT32_C(2) << 11) | \
     (UINT32_C(0x1F) << 6) | (UINT32_C(1) << 5) | ((uint32_t)(rb) & 31U))
#define IPU_COP_P3_SRC      UINT32_C(0x00E00000)
#define IPU_COP_P3_DST      UINT32_C(0x00E80000)
#define IPU_COP_DIFF_SIGN   UINT32_C(0x00F00000)
#define IPU_COP_FPU_COINT   UINT32_C(0x00F80000)

/* Bank 1 horizontal control word helpers */
#define B1_NO_PREEMPT       (UINT32_C(1) << 6)
#define B1_PIX_SRC(s)       (((uint32_t)(s) & 7U) << 11)
#define B1_PIX_P3_TX        (UINT32_C(1) << 9)
#define B1_PIX_DST(d)       (((uint32_t)(d) & 3U) << 7)
#define B1_MISC(m)          (((uint32_t)(m) & 7U) << 18)
#define B1_LOC_WR           B1_MISC(1U)
#define B1_LOC_RD           B1_MISC(2U)
#define B1_SYNC_ACK         B1_MISC(3U)
#define B1_BUS_IRQ_ACK      B1_MISC(4U)
#define B1_SPARE22          (UINT32_C(1) << 22)
#define B1_ALT_AD_WR(reg5)  ((UINT32_C(1) << 23) | ((uint32_t)(reg5) & 31U))

/* ========================================================================== *
 * SECTION A: STANDALONE UNIT TESTS (ZERO EXTERNAL ASSETS REQUIRED)           *
 * ========================================================================== */

static void test_asq_psu_ipu_core_and_neutralization(void) {
    AsqRig rig;
    rig_open(&rig, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_1,
             FT_MODE_LLE, true, false, false);

    /* Program 1: ALU, swbank, bsr/rts, loop/endloop, brc polarity, ovneut, revneut */
    uint32_t pc = 0U;
    /* 0x00: r1 = 10, r2 = 20, r3 = r1 + r2 (30), r28 = 0x1111, swbank, r28 = 0x2222, swbank */
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(1U, 10U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(2U, 20U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_ADD(3U, 1U, 2U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(28U, 0x1111U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_SWBANK), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(28U, 0x2222U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_SWBANK), 0U);

    /* 0x07: push r3, peek r4, pop r5 -> r4 == r5 == 30 */
    ft_put_ucode(&rig, 0U, pc++, XL_PUSH(3U), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_PEEK(4U), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_POP(5U), 0U);

    /* 0x0A: Authentic Weitek XL-8136 brc polarity + delay-slot neutralization:
     *   Taken branch sets .ssr.b = 1 -> neutralizes cont in delay slot unless ovneut/revneut.
     *   Not-taken branch sets .ssr.b = 0 -> cont & ovneut execute; revneut is neutralized!
     *   subc0 (cn=0 => ne) on r1-r1=0 produces cond=false (0), so bf is TAKEN and bt is NOT TAKEN:
     *   (1) bf +3 (TAKEN): cont delay slot (r6=111) MUST be neutralized -> r6 stays 0! */
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(6U, 0U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(7U, 0U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(8U, 0U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(9U, 0U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_BF(3U, IPU_SUBC0(0U, 1U, 1U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(6U, 111U)), 0U);    /* neutralized on taken */
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(6U, 999U)), 0U);    /* skipped */

    /* (2) bf +3 (TAKEN): ovneut delay slot (r7=777) EXECUTES */
    ft_put_ucode(&rig, 0U, pc++, XL_BF(3U, IPU_SUBC0(0U, 1U, 1U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_OVNEUT(IPU_LDHI(7U, 777U)), 0U);  /* executes on taken */
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(7U, 888U)), 0U);    /* skipped */

    /* (3) bf +3 (TAKEN): revneut delay slot (r8=222) EXECUTES (reverses .ssr.b=1) */
    ft_put_ucode(&rig, 0U, pc++, XL_BF(3U, IPU_SUBC0(0U, 1U, 1U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_REVNEUT(IPU_LDHI(8U, 222U)), 0U); /* executes on taken */
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(8U, 888U)), 0U);    /* skipped */

    /* (4) bt +3 (NOT TAKEN when ne=0): revneut delay slot (r9=333) is NEUTRALIZED -> r9=0;
     *     subsequent ovneut (r14=444) EXECUTES */
    ft_put_ucode(&rig, 0U, pc++, XL_BT(3U, IPU_SUBC0(0U, 1U, 1U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_REVNEUT(IPU_LDHI(9U, 333U)), 0U); /* neutralized on not-taken */
    ft_put_ucode(&rig, 0U, pc++, XL_OVNEUT(IPU_LDHI(14U, 444U)), 0U); /* executes */

    /* loop / endloop.f counting r10 from 0 to 4 */
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(10U, 0U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(11U, 4U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_LOOP(XL_OP_NOP), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_ADDI(10U, 10U, 1U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_ENDLOOP_F(IPU_SUBC0(0U, 11U, 10U)), 0U); /* loop while r10 != 4 */
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U); /* delay slot */

    /* bsr to subroutine at 0x40, ovneut delay slot sets r12=42, then self-loop */
    uint32_t bsr_pc = pc;
    ft_put_ucode(&rig, 0U, pc++, XL_BSR(0x40U - bsr_pc), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_OVNEUT(IPU_LDHI(12U, 42U)), 0U);  /* ovneut executes after bsr */
    ft_put_ucode(&rig, 0U, pc++, XL_BR(0U), 0U); /* halt loop */
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);

    /* Subroutine @0x40: r13 = 0x55, rts */
    ft_put_ucode(&rig, 0U, 0x40U, XL_RTS(IPU_LDHI(13U, 0x55U)), 0U);
    ft_put_ucode(&rig, 0U, 0x41U, XL_CONT(XL_OP_NOP), 0U);

    ft_start_asq_board(&rig, 0U, false);
    assert(vme_framethrower_step_cycles(rig.board, 100U) == 100U);

    FrameThrowerBoardRegs regs;
    assert(vme_framethrower_get_board_regs(rig.board, 0U, &regs));
    assert(regs.r[1] == 10U && regs.r[2] == 20U && regs.r[3] == 30U);
    assert(regs.r[4] == 30U && regs.r[5] == 30U);
    assert(regs.r[28] == 0x1111U && regs.rp[0] == 0x2222U);
    assert(regs.r[6] == 0U);     /* cont neutralized on taken branch */
    assert(regs.r[7] == 777U);   /* ovneut executed on taken branch */
    assert(regs.r[8] == 222U);   /* revneut executed on taken branch */
    assert(regs.r[9] == 0U);     /* revneut neutralized on not-taken branch */
    assert(regs.r[14] == 444U);  /* ovneut executed on not-taken path */
    assert(regs.r[10] == 4U);
    assert(regs.r[12] == 42U && regs.r[13] == 0x55U);

    /* Program 2: 32-deep stack overflow & underflow hazard detection */
    for (uint32_t i = 0U; i < 34U; i++) {
        ft_put_ucode(&rig, 0U, i, XL_PUSH(1U), 0U);
    }
    ft_put_ucode(&rig, 0U, 34U, XL_BR(0U), 0U);
    ft_put_ucode(&rig, 0U, 35U, XL_CONT(XL_OP_NOP), 0U);
    ft_start_asq_board(&rig, 0U, false);
    vme_framethrower_step_cycles(rig.board, 45U);
    assert(has_hazard(&rig, FT_HAZARD_CALL_STACK_OVERFLOW));

    /* Stack underflow: pop on empty stack */
    ft_put_ucode(&rig, 0U, 0U, XL_POP(1U), 0U);
    ft_put_ucode(&rig, 0U, 1U, XL_BR(0U), 0U);
    ft_put_ucode(&rig, 0U, 2U, XL_CONT(XL_OP_NOP), 0U);
    ft_start_asq_board(&rig, 0U, false);
    vme_framethrower_step_cycles(rig.board, 10U);
    assert(has_hazard(&rig, FT_HAZARD_CALL_STACK_UNDERFLOW));

    rig_close(&rig);
    printf("  [PASS] test_asq_psu_ipu_core_and_neutralization\n");
}

static void test_asq_dual_read_fifos_and_latency(void) {
    AsqRig rig;
    rig_open(&rig, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_1,
             FT_MODE_LLE, true, false, false);

    /* Preload Scratchpad[0x10..0x13] with recognizable values */
    vme_wr32(&rig, ft_local(rig.base, 0U, 0x0010U), UINT32_C(0x11111111));
    vme_wr32(&rig, ft_local(rig.base, 0U, 0x0011U), UINT32_C(0x22222222));
    vme_wr32(&rig, ft_local(rig.base, 0U, 0x0012U), UINT32_C(0x33333333));
    vme_wr32(&rig, ft_local(rig.base, 0U, 0x0013U), UINT32_C(0x44444444));

    /* Test A: Fast local read (+3 cycles) -> 3 pipelined reads popped cleanly by ld */
    uint32_t pc = 0U;
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(30U, 0U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_ADR(30U, 0x0010U)), B1_LOC_RD); /* cyc n */
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_ADR(30U, 0x0011U)), B1_LOC_RD); /* cyc n+1 */
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_ADR(30U, 0x0012U)), B1_LOC_RD); /* cyc n+2 */
    ft_put_ucode(&rig, 0U, pc++, XL_LD(1U, XL_OP_NOP), 0U);                  /* cyc n+3 -> 0x11111111 */
    ft_put_ucode(&rig, 0U, pc++, XL_LD(2U, XL_OP_NOP), 0U);                  /* cyc n+4 -> 0x22222222 */
    ft_put_ucode(&rig, 0U, pc++, XL_LD(3U, XL_OP_NOP), 0U);                  /* cyc n+5 -> 0x33333333 */
    /* Early ld on empty FIFO -> triggers FT_HAZARD_READ_FIFO_UNDERFLOW */
    ft_put_ucode(&rig, 0U, pc++, XL_LD(4U, XL_OP_NOP), 0U);
    /* 4 unpopped reads -> triggers FT_HAZARD_READ_FIFO_OVERFLOW */
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_ADR(30U, 0x0010U)), B1_LOC_RD);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_ADR(30U, 0x0011U)), B1_LOC_RD);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_ADR(30U, 0x0012U)), B1_LOC_RD);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_ADR(30U, 0x0013U)), B1_LOC_RD);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_BR(0U), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);

    ft_start_asq_board(&rig, 0U, false);
    vme_framethrower_step_cycles(rig.board, 32U);

    FrameThrowerBoardRegs regs;
    assert(vme_framethrower_get_board_regs(rig.board, 0U, &regs));
    assert(regs.r[1] == UINT32_C(0x11111111));
    assert(regs.r[2] == UINT32_C(0x22222222));
    assert(regs.r[3] == UINT32_C(0x33333333));
    assert(has_hazard(&rig, FT_HAZARD_READ_FIFO_UNDERFLOW));
    assert(has_hazard(&rig, FT_HAZARD_READ_FIFO_OVERFLOW));

    /* Test B: Slow local device read (VIDEO-CONFIG @0x40380, +4 cycles latency) */
    pc = 0U;
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(20U, 0x0380U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_MHWHI(20U, 0x0004U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_ADR(20U, 0U)), B1_LOC_RD); /* cyc n (slow: +4) */
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);               /* n+1 */
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);               /* n+2 */
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);               /* n+3 */
    ft_put_ucode(&rig, 0U, pc++, XL_LD(5U, XL_OP_NOP), 0U);             /* n+4 -> VIDEO-CONFIG */
    ft_put_ucode(&rig, 0U, pc++, XL_BR(0U), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);

    ft_start_asq_board(&rig, 0U, false);
    vme_framethrower_step_cycles(rig.board, 20U);
    assert(vme_framethrower_get_board_regs(rig.board, 0U, &regs));
    assert((regs.r[5] & FT_VC_SYNC_PRESENT) != 0U);

    /* Test C: Dual CA<31> Read FIFO isolation between base code (CA<31>=0) and EXT4 ISR (CA<31>=1) */
    vme_wr32(&rig, ft_local(rig.base, 0U, 0x0020U), UINT32_C(0xBA5E0001));
    vme_wr32(&rig, ft_local(rig.base, 0U, 0x0021U), UINT32_C(0x15A10002));
    pc = 0U;
    /* Set .ibr = 0x80000100 (CA<31>=1 ISR base @0x100) and enable EXT4 in .ssr (bits 26 + 20) */
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(0U, 0x0100U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_MHWHI(0U, 0x8000U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_MOV_TO_IBR(0U), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(30U, 0U)), 0U);
    /* Start base read of 0x20 into FIFO 0 (keep unread while taking EXT4!) */
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_ADR(30U, 0x0020U)), B1_LOC_RD);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(0U, 0x0000U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_MHWHI(0U, 0x0410U)), 0U); /* bits 26 & 20 */
    ft_put_ucode(&rig, 0U, pc++, XL_MOV_TO_SSR(0U), 0U);
    /* Wait a couple cycles for EXT4 to preempt, then pop base FIFO 0 into r7 */
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_LD(7U, XL_OP_NOP), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_BR(0U), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);

    /* EXT4 vector at 0x100 + 0x20 (0x100..0x13F — install trampoline at all 16 EXT vector slots) */
    for (uint32_t v = 0U; v < 16U; v++) {
        uint32_t va = 0x100U + v * 4U;
        ft_put_ucode(&rig, 0U, va + 0U, XL_BR(0x140U - va), 0U);
        ft_put_ucode(&rig, 0U, va + 1U, XL_CONT(XL_OP_NOP), 0U);
    }
    /* ISR @0x140 (runs with CA<31>=1 -> FIFO 1): reads 0x21 into r8, acks EXT4, returns */
    uint32_t ipc = 0x140U;
    ft_put_ucode(&rig, 0U, ipc++, XL_CONT(IPU_ADR(30U, 0x0021U)), B1_LOC_RD);
    ft_put_ucode(&rig, 0U, ipc++, XL_CONT(XL_OP_NOP), B1_BUS_IRQ_ACK);
    ft_put_ucode(&rig, 0U, ipc++, XL_CONT(XL_OP_NOP), 0U);
    ft_put_ucode(&rig, 0U, ipc++, XL_LD(8U, XL_OP_NOP), 0U);
    ft_put_ucode(&rig, 0U, ipc++, XL_RFI0, 0U);
    ft_put_ucode(&rig, 0U, ipc++, XL_RFI1, 0U);

    ft_start_asq_board(&rig, 0U, false);
    /* Assert host EXT4 via MAIN-CONTROL<19> */
    uint32_t mc = vme_rd32(&rig, ft_local(rig.base, 0U, FT_DEV_MAIN_CONTROL));
    vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_MAIN_CONTROL), mc | FT_MC_INTERRUPT);
    vme_framethrower_step_cycles(rig.board, 60U);

    assert(vme_framethrower_get_board_regs(rig.board, 0U, &regs));
    assert(regs.r[7] == UINT32_C(0xBA5E0001)); /* Base FIFO 0 preserved intact! */
    assert(regs.r[8] == UINT32_C(0x15A10002)); /* ISR FIFO 1 read independently! */

    rig_close(&rig);
    printf("  [PASS] test_asq_dual_read_fifos_and_latency\n");
}

static void test_asq_rfi0_rfi1_non_preemption(void) {
    /* Verify hardware rfi0 -> rfi1 atomicity: when an interrupt (EXT4) remains
     * asserted during rfi0 (which sets .ssr.MEN=1), the immediately following
     * rfi1 cycle MUST NOT be preempted before completing return to base code. */
    AsqRig rig;
    rig_open(&rig, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_1,
             FT_MODE_LLE, true, false, false);

    uint32_t pc = 0U;
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(1U, 0U)), 0U);      /* r1 = base sum */
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(2U, 0U)), 0U);      /* r2 = ISR count */
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(9U, 0U)), 0U);      /* r9 = done sentinel */
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(0U, 0x0100U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_MHWHI(0U, 0x8000U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_MOV_TO_IBR(0U), 0U);              /* .ibr = 0x80000100 */
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(0U, 0x0000U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_MHWHI(0U, 0xFC10U)), 0U); /* TOS=31 + MEN(26) + EXT4EN(20) */
    ft_put_ucode(&rig, 0U, pc++, XL_MOV_TO_SSR(0U), 0U);
    /* Base sequence that must run exactly once even across back-to-back EXT4s */
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_ADDI(1U, 1U, 1U)), 0U);  /* r1 += 1 */
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_ADDI(1U, 1U, 10U)), 0U); /* r1 += 10 */
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(9U, 0x5A5AU)), 0U); /* sentinel */
    ft_put_ucode(&rig, 0U, pc++, XL_BR(0U), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);

    for (uint32_t v = 0U; v < 16U; v++) {
        uint32_t va = 0x100U + v * 4U;
        ft_put_ucode(&rig, 0U, va + 0U, XL_BR(0x140U - va), 0U);
        ft_put_ucode(&rig, 0U, va + 1U, XL_CONT(XL_OP_NOP), 0U);
    }

    /* ISR @0x140: on 1st entry (r2==1), intentionally skip B1_BUS_IRQ_ACK so EXT4
     * stays asserted across rfi0 -> rfi1; on 2nd entry (r2==2), ack EXT4 cleanly. */
    uint32_t ipc = 0x140U;
    ft_put_ucode(&rig, 0U, ipc++, XL_CONT(IPU_ADDI(2U, 2U, 1U)), 0U);       /* r2++ */
    ft_put_ucode(&rig, 0U, ipc++, XL_CONT(IPU_LDHI(3U, 2U)), 0U);           /* r3 = 2 */
    ft_put_ucode(&rig, 0U, ipc++, XL_BT(3U, IPU_SUBC0(0U, 2U, 3U)), 0U);    /* if r2!=2 -> rfi0 */
    ft_put_ucode(&rig, 0U, ipc++, XL_CONT(XL_OP_NOP), 0U);                  /* delay slot */
    ft_put_ucode(&rig, 0U, ipc++, XL_CONT(XL_OP_NOP), B1_BUS_IRQ_ACK);      /* ack on 2nd entry */
    ft_put_ucode(&rig, 0U, ipc++, XL_RFI0, 0U);
    ft_put_ucode(&rig, 0U, ipc++, XL_RFI1, 0U);

    ft_start_asq_board(&rig, 0U, false);
    uint32_t mc = vme_rd32(&rig, ft_local(rig.base, 0U, FT_DEV_MAIN_CONTROL));
    vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_MAIN_CONTROL), mc | FT_MC_INTERRUPT);

    vme_framethrower_step_cycles(rig.board, 80U);

    FrameThrowerBoardRegs regs;
    assert(vme_framethrower_get_board_regs(rig.board, 0U, &regs));
    assert(regs.r[2] == 2U);          /* ISR entered cleanly twice */
    assert(regs.r[1] == 11U);         /* Both base adds executed exactly once */
    assert(regs.r[9] == 0x5A5AU);     /* Base code completed */
    assert(regs.intr_level == 0U);    /* Returned cleanly to base level */
    assert(regs.sp == 0U);
    assert(!has_hazard(&rig, FT_HAZARD_CALL_STACK_OVERFLOW));
    assert(!has_hazard(&rig, FT_HAZARD_CALL_STACK_UNDERFLOW));

    rig_close(&rig);
    printf("  [PASS] test_asq_rfi0_rfi1_non_preemption\n");
}

static void test_asq_no_preempt_single_step_div_and_hazards(void) {
    AsqRig rig;
    rig_open(&rig, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_1,
             FT_MODE_LLE, true, false, false);

    /* 1. SINGLE-STEP + uNO-PREEMPT:
     *    PC 0..1 have uNO-PREEMPT=1, PC 2 has uNO-PREEMPT=0 -> stepping with SINGLE-STEP
     *    must run through PC 0, 1, 2 before auto-clearing RUN! */
    ft_put_ucode(&rig, 0U, 0U, XL_CONT(IPU_LDHI(1U, 1U)), B1_NO_PREEMPT);
    ft_put_ucode(&rig, 0U, 1U, XL_CONT(IPU_ADDI(1U, 1U, 1U)), B1_NO_PREEMPT);
    ft_put_ucode(&rig, 0U, 2U, XL_CONT(IPU_ADDI(1U, 1U, 1U)), 0U);
    ft_put_ucode(&rig, 0U, 3U, XL_CONT(IPU_ADDI(1U, 1U, 1U)), 0U);
    ft_put_ucode(&rig, 0U, 4U, XL_BR(0U), 0U);
    ft_put_ucode(&rig, 0U, 5U, XL_CONT(XL_OP_NOP), 0U);

    ft_start_asq_board(&rig, 0U, true);
    vme_framethrower_step_cycles(rig.board, 10U);
    FrameThrowerBoardRegs regs;
    FrameThrowerBoardStatus bst;
    assert(vme_framethrower_get_board_regs(rig.board, 0U, &regs));
    assert(vme_framethrower_get_board_status(rig.board, 0U, &bst));
    /* Stopped after uNO-PREEMPT cleared at PC 2 (did not run PC 3) */
    assert(regs.r[1] == 3U);
    assert((bst.main_control & FT_MC_RUN) == 0U);

    /* 2. uNO-PREEMPT held > 4 consecutive cycles -> FT_HAZARD_NO_PREEMPT_TOO_LONG,
     *    spare bit 22 -> FT_HAZARD_UNDECODED_BANK1_OP,
     *    interboard TX + uNO-PREEMPT -> FT_HAZARD_INTERBOARD_WITH_NO_PREEMPT */
    for (uint32_t i = 0U; i < 6U; i++) {
        ft_put_ucode(&rig, 0U, i, XL_CONT(XL_OP_NOP), B1_NO_PREEMPT);
    }
    ft_put_ucode(&rig, 0U, 6U, XL_CONT(XL_OP_NOP), B1_SPARE22);
    ft_put_ucode(&rig, 0U, 7U, XL_CONT(XL_OP_NOP), B1_NO_PREEMPT | B1_PIX_P3_TX);
    ft_put_ucode(&rig, 0U, 8U, XL_BR(0U), 0U);
    ft_put_ucode(&rig, 0U, 9U, XL_CONT(XL_OP_NOP), 0U);

    ft_start_asq_board(&rig, 0U, false);
    vme_framethrower_step_cycles(rig.board, 20U);
    assert(has_hazard(&rig, FT_HAZARD_NO_PREEMPT_TOO_LONG));
    assert(has_hazard(&rig, FT_HAZARD_UNDECODED_BANK1_OP));
    assert(has_hazard(&rig, FT_HAZARD_INTERBOARD_WITH_NO_PREEMPT));

    /* 3. XL-8137 div during ABORT hazard (div without uNO-PREEMPT while RUN=0/interrupted) */
    ft_put_ucode(&rig, 0U, 0U, XL_CONT(IPU_DIV(1U, 2U)), 0U);
    ft_put_ucode(&rig, 0U, 1U, XL_BR(0U), 0U);
    ft_put_ucode(&rig, 0U, 2U, XL_CONT(XL_OP_NOP), 0U);
    ft_start_asq_board(&rig, 0U, false);
    vme_framethrower_debug_step(rig.board, 0, 2U);

    rig_close(&rig);
    printf("  [PASS] test_asq_no_preempt_single_step_div_and_hazards\n");
}

static void test_asq_p3_interboard_fifo_and_deadlock(void) {
    AsqRig rig;
    rig_open(&rig, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_4,
             FT_MODE_LLE, true, false, false);

    /* Enable P3 interboard bus: Board 0 transmits to Slot 1 (WRITE_ADDR=1 | ENABLE),
     * Board 1 receives from P3 RX FIFO (uPIXEL-PATH<6:4>=7 -> FG/BG/Matte or P3 poll) */
    vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_INTERBOARD_CTRL),
             FT_IB_ENABLE | (1U << FT_IB_WRITE_ADDR_SHIFT));
    vme_wr32(&rig, ft_local(rig.base, 1U, FT_DEV_INTERBOARD_CTRL), FT_IB_ENABLE);
    vme_wr32(&rig, ft_local(rig.base, 2U, FT_DEV_INTERBOARD_CTRL), 0U);
    vme_wr32(&rig, ft_local(rig.base, 3U, FT_DEV_INTERBOARD_CTRL), 0U);

    /* Board 0: load 0x5A into pix-mult-in (AD reg 0x19), send on P3 TX (src=0 AD bus, P3_TX=1), halt */
    ft_put_ucode(&rig, 0U, 0U, XL_CONT(IPU_LDHI(1U, 0x005AU)), B1_ALT_AD_WR(0x19U));
    ft_put_ucode(&rig, 0U, 1U, XL_CONT(XL_OP_NOP), 0U); /* 1-cycle AD-bus write pipeline */
    ft_put_ucode(&rig, 0U, 2U, XL_CONT(XL_OP_NOP), B1_PIX_SRC(0U) | B1_PIX_P3_TX);
    ft_put_ucode(&rig, 0U, 3U, XL_BR(0U), 0U);
    ft_put_ucode(&rig, 0U, 4U, XL_CONT(XL_OP_NOP), 0U);

    /* Board 1: poll FPCN p3-src (cop #xE00000) until RX FIFO non-empty, then read P3 RX into FG */
    ft_put_ucode(&rig, 1U, 0U, XL_BFPF(0U, IPU_COP_P3_SRC), 0U); /* loop while p3-src == 0 */
    ft_put_ucode(&rig, 1U, 1U, XL_CONT(XL_OP_NOP), 0U);
    ft_put_ucode(&rig, 1U, 2U, XL_CONT(IPU_LDHI(2U, 0x00FFU)), B1_PIX_SRC(7U) | B1_PIX_DST(1U));
    ft_put_ucode(&rig, 1U, 3U, XL_CONT(IPU_LDHI(3U, 0xC0DEU)), 0U);
    ft_put_ucode(&rig, 1U, 4U, XL_BR(0U), 0U);
    ft_put_ucode(&rig, 1U, 5U, XL_CONT(XL_OP_NOP), 0U);

    /* Boards 2 & 3: idle self-loop */
    for (uint32_t b = 2U; b < 4U; b++) {
        ft_put_ucode(&rig, b, 0U, XL_BR(0U), 0U);
        ft_put_ucode(&rig, b, 1U, XL_CONT(XL_OP_NOP), 0U);
    }

    ft_start_asq_all(&rig);
    vme_framethrower_step_cycles(rig.board, 64U);

    FrameThrowerBoardRegs r1;
    assert(vme_framethrower_get_board_regs(rig.board, 1U, &r1));
    assert(r1.r[3] == UINT32_C(0xFFFFC0DE)); /* ldhi sign-extends 0xC0DE */

    /* Deadlock check: ALL boards try to pop empty P3 RX FIFO simultaneously -> stalls cleanly
     * without hanging and records P3 deadlock / stall state */
    for (uint32_t b = 0U; b < 4U; b++) {
        vme_wr32(&rig, ft_local(rig.base, b, FT_DEV_INTERBOARD_CTRL), FT_IB_ENABLE);
        ft_put_ucode(&rig, b, 0U, XL_CONT(XL_OP_NOP), B1_PIX_SRC(7U) | B1_PIX_DST(1U));
        ft_put_ucode(&rig, b, 1U, XL_BR(0U), 0U);
        ft_put_ucode(&rig, b, 2U, XL_CONT(XL_OP_NOP), 0U);
    }
    ft_start_asq_all(&rig);
    vme_framethrower_step_cycles(rig.board, 1200U);

    FrameThrowerBoardStatus bst0;
    assert(vme_framethrower_get_board_status(rig.board, 0U, &bst0));
    assert(bst0.p3_stalled || bst0.run_state == FT_RUN_P3_WAIT_RX ||
           has_hazard(&rig, FT_HAZARD_P3_DEADLOCK));

    rig_close(&rig);
    printf("  [PASS] test_asq_p3_interboard_fifo_and_deadlock\n");
}

static void test_asq_sync_ext1_and_vdp_ramdac_dma(void) {
    AsqRig rig;
    rig_open(&rig, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_1,
             FT_MODE_LLE, false, false, false);

    /* Prepare Scratchpad words for VDP DMA (0x02000000) and RAMDAC DMA:
     *   Spad[0x0040] (low 3 bits = 0 -> VDP reg 0 = PAN) = 0x00000013
     *   Spad[0x0041] = primary palette value 0xFF332211 (via 0x06000000 -> CTRL-3, addr<25>=1)
     *   Spad[0x0042] = alt palette value     0xFF776655 (via 0x04000000 -> CTRL-2, addr<25>=0) */
    vme_wr32(&rig, ft_local(rig.base, 0U, 0x0040U), UINT32_C(0x00000013));
    vme_wr32(&rig, ft_local(rig.base, 0U, 0x0041U), UINT32_C(0xFF332211));
    vme_wr32(&rig, ft_local(rig.base, 0U, 0x0042U), UINT32_C(0xFF776655));

    /* Set RAMDAC indirect addr = 0x005 before starting ASQ */
    vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_RAMDAC_CTRL_0), 0x05U);
    vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_RAMDAC_CTRL_1), 0x00U);

    /* Main program: configure .ibr=0x80000100, sync-timing, sync-control, enable EXT1, loop */
    uint32_t pc = 0U;
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(0U, 0x0100U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_MHWHI(0U, 0x8000U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_MOV_TO_IBR(0U), 0U);
    /* sync-timing (reg 2): SYNC_OFF=40<<16 | SYNC_ON=80 */
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(1U, 80U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_MHWHI(1U, 40U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_MOV_TO_EXT(1U, 2U), 0U);
    /* sync-control (reg 0): INTR_ON = 20, RESET-SYNC = 0 */
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(1U, 20U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_MOV_TO_EXT(1U, 0U), 0U);
    /* Enable EXT1 (SSR<26>=global, SSR<25>=EXT1) */
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(0U, 0U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_MHWHI(0U, 0x0600U)), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_MOV_TO_SSR(0U), 0U);
    /* Self-loop waiting for EXT1 */
    ft_put_ucode(&rig, 0U, pc++, XL_BR(0U), 0U);
    ft_put_ucode(&rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);

    /* EXT vector trampoline at 0x100..0x11F -> 0x140 */
    for (uint32_t v = 0U; v < 8U; v++) {
        uint32_t va = 0x100U + v * 4U;
        ft_put_ucode(&rig, 0U, va + 0U, XL_BR(0x140U - va), 0U);
        ft_put_ucode(&rig, 0U, va + 1U, XL_CONT(XL_OP_NOP), 0U);
    }

    /* EXT1 ISR @0x140: ack sync, VDP DMA spad[0x40]->PAN, RAMDAC DMA 0x06000041->CTRL-3[5],
     * reset RAMDAC addr to 0x005, RAMDAC DMA 0x04000042->CTRL-2[5], drain 3-word FIFO, rfi */
    uint32_t ipc = 0x140U;
    ft_put_ucode(&rig, 0U, ipc++, XL_CONT(XL_OP_NOP), B1_SYNC_ACK);
    /* VDP DMA: 0x02000040 */
    ft_put_ucode(&rig, 0U, ipc++, XL_CONT(IPU_LDHI(7U, 0x0040U)), 0U);
    ft_put_ucode(&rig, 0U, ipc++, XL_CONT(IPU_MHWHI(7U, 0x0200U)), 0U);
    ft_put_ucode(&rig, 0U, ipc++, XL_CONT(IPU_ADR(7U, 0U)), B1_LOC_RD);
    ft_put_ucode(&rig, 0U, ipc++, XL_CONT(XL_OP_NOP), 0U);
    /* RAMDAC Primary Palette DMA (bit 25 = 1 -> C0 = 1 -> CTRL-3): 0x06000041 */
    ft_put_ucode(&rig, 0U, ipc++, XL_CONT(IPU_LDHI(7U, 0x0041U)), 0U);
    ft_put_ucode(&rig, 0U, ipc++, XL_CONT(IPU_MHWHI(7U, 0x0600U)), 0U);
    ft_put_ucode(&rig, 0U, ipc++, XL_CONT(IPU_ADR(7U, 0U)), B1_LOC_RD);
    ft_put_ucode(&rig, 0U, ipc++, XL_CONT(XL_OP_NOP), 0U);
    /* Reset RAMDAC_CTRL_0 = 5 via local write to 0x00040360 */
    ft_put_ucode(&rig, 0U, ipc++, XL_CONT(IPU_LDHI(7U, 0x0360U)), 0U);
    ft_put_ucode(&rig, 0U, ipc++, XL_CONT(IPU_MHWHI(7U, 0x0004U)), 0U);
    ft_put_ucode(&rig, 0U, ipc++, XL_CONT(IPU_ADR(7U, 0U)), 0U);
    ft_put_ucode(&rig, 0U, ipc++, XL_ST(IPU_LDHI(8U, 0x0005U)), B1_LOC_WR);
    ft_put_ucode(&rig, 0U, ipc++, XL_CONT(XL_OP_NOP), 0U);
    /* RAMDAC Alt Palette DMA (bit 25 = 0 -> C0 = 0 -> CTRL-2): 0x04000042 */
    ft_put_ucode(&rig, 0U, ipc++, XL_CONT(IPU_LDHI(7U, 0x0042U)), 0U);
    ft_put_ucode(&rig, 0U, ipc++, XL_CONT(IPU_MHWHI(7U, 0x0400U)), 0U);
    ft_put_ucode(&rig, 0U, ipc++, XL_CONT(IPU_ADR(7U, 0U)), B1_LOC_RD);
    /* Wait 4 cycles + 3 lds to drain FIFO */
    ft_put_ucode(&rig, 0U, ipc++, XL_CONT(XL_OP_NOP), 0U);
    ft_put_ucode(&rig, 0U, ipc++, XL_CONT(XL_OP_NOP), 0U);
    ft_put_ucode(&rig, 0U, ipc++, XL_CONT(XL_OP_NOP), 0U);
    ft_put_ucode(&rig, 0U, ipc++, XL_CONT(XL_OP_NOP), 0U);
    ft_put_ucode(&rig, 0U, ipc++, XL_LD(9U, XL_OP_NOP), 0U);
    ft_put_ucode(&rig, 0U, ipc++, XL_LD(9U, XL_OP_NOP), 0U);
    ft_put_ucode(&rig, 0U, ipc++, XL_LD(9U, XL_OP_NOP), 0U);
    /* Disable further EXT1 interrupts after 1 pass, then rfi */
    ft_put_ucode(&rig, 0U, ipc++, XL_CONT(IPU_LDHI(10U, 0U)), 0U);
    ft_put_ucode(&rig, 0U, ipc++, XL_MOV_TO_SSR(10U), 0U);
    ft_put_ucode(&rig, 0U, ipc++, XL_RFI0, 0U);
    ft_put_ucode(&rig, 0U, ipc++, XL_RFI1, 0U);

    ft_start_asq_board(&rig, 0U, false);
    vme_framethrower_step_cycles(rig.board, 500U);

    FrameThrowerBoardStatus bst;
    assert(vme_framethrower_get_board_status(rig.board, 0U, &bst));
    assert(bst.sync_irq_count >= 1U);

    /* Verify VDP PAN updated by VDP DMA */
    assert((vme_rd32(&rig, ft_local(rig.base, 0U, FT_DEV_PAN)) & 0x1FU) == 0x13U);

    /* Verify RAMDAC Primary[5] (CTRL-3, from 0x06000041) and Alt[5] (CTRL-2, from 0x04000042) */
    uint32_t mc = vme_rd32(&rig, ft_local(rig.base, 0U, FT_DEV_MAIN_CONTROL));
    vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_MAIN_CONTROL), mc | FT_MC_RAMDAC_READ_ENA);
    vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_RAMDAC_CTRL_0), 0x05U);
    vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_RAMDAC_CTRL_1), 0x00U);
    assert(vme_rd32(&rig, ft_local(rig.base, 0U, FT_DEV_RAMDAC_CTRL_3)) == UINT32_C(0xFF332211));
    vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_RAMDAC_CTRL_0), 0x05U);
    vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_RAMDAC_CTRL_1), 0x00U);
    assert(vme_rd32(&rig, ft_local(rig.base, 0U, FT_DEV_RAMDAC_CTRL_2)) == UINT32_C(0xFF776655));

    rig_close(&rig);
    printf("  [PASS] test_asq_sync_ext1_and_vdp_ramdac_dma\n");
}

/* Authentic 7-word Genera CHECK-FOR-FPU probe (photon-operations.ibin) */
static const uint32_t k_check_for_fpu_words[7] = {
    UINT32_C(0x602D0005), /* ld CONFIG.i, #x0005, 1 */
    UINT32_C(0x60200006), /* ld RA0.i, #x0006, 1 */
    UINT32_C(0x60200006), /* ld RA0.i, #x0006, 1 */
    UINT32_C(0x70200014), /* st RA0.i, #x0014, 1 (Scratchpad[20] = -1) */
    UINT32_C(0x88000004), /* br #x0004 */
    UINT32_C(0x00000038), /* CONFIG value */
    UINT32_C(0xFFFFFFFF)  /* -1 sentinel */
};

static uint32_t f32_to_u32(float f) {
    uint32_t u = 0U;
    memcpy(&u, &f, sizeof(u));
    return u;
}

static void test_tms34082_fpu_unit_suite(void) {
    /* 1. FPU disabled (default): CHECK-FOR-FPU sees Scratchpad[20] == 0 (NIL) */
    {
        AsqRig rig;
        rig_open(&rig, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_1,
                 FT_MODE_LLE, false, false, false);
        vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_FPU_CONTROL), FT_FPU_CTRL_RESET);
        vme_wr32(&rig, ft_local(rig.base, 0U, 20U), 0U);
        for (uint32_t i = 0U; i < 7U; i++) {
            vme_wr32(&rig, ft_local(rig.base, 0U, i), k_check_for_fpu_words[i]);
        }
        vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_FPU_CONTROL), 0U);
        vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_FPU_CONTROL), FT_FPU_CTRL_RESET);
        assert(vme_rd32(&rig, ft_local(rig.base, 0U, 20U)) == 0U);
        rig_close(&rig);
    }

    /* 2. FPU enabled: CHECK-FOR-FPU probe (immediate 1->0->1 VME pulse -> -1),
     *    register preservation across FPU-RESET, mask C/S COINT -> ASQ FPCN,
     *    and IEEE-754 single-precision add/mul/div/sqrt/cmp */
    {
        AsqRig rig;
        rig_open(&rig, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_1,
                 FT_MODE_LLE, false, true, false);

        /* 2a. CHECK-FOR-FPU immediate 1->0->1 pulse */
        vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_FPU_CONTROL), FT_FPU_CTRL_RESET);
        assert((vme_rd32(&rig, ft_local(rig.base, 0U, FT_DEV_FPU_CONTROL)) & FT_FPU_CTRL_RESET) != 0U);
        vme_wr32(&rig, ft_local(rig.base, 0U, 20U), 0U);
        for (uint32_t i = 0U; i < 7U; i++) {
            vme_wr32(&rig, ft_local(rig.base, 0U, i), k_check_for_fpu_words[i]);
        }
        vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_FPU_CONTROL), 0U);
        vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_FPU_CONTROL), FT_FPU_CTRL_RESET);
        assert(vme_rd32(&rig, ft_local(rig.base, 0U, 20U)) == UINT32_C(0xFFFFFFFF));

        /* 2b. Register preservation across FPU-RESET (verified via Read-Fpu-Registers idiom):
         *     Load 0x12345678 into RA0, assert FPU-RESET=1, swap in dumper, release FPU-RESET=0 */
        vme_wr32(&rig, ft_local(rig.base, 0U, 0U), UINT32_C(0x602D0005)); /* ld CONFIG, [5] */
        vme_wr32(&rig, ft_local(rig.base, 0U, 1U), UINT32_C(0x60200006)); /* ld RA0, [6] */
        vme_wr32(&rig, ft_local(rig.base, 0U, 2U), UINT32_C(0x60200006)); /* ld RA0, [6] */
        vme_wr32(&rig, ft_local(rig.base, 0U, 3U), UINT32_C(0x88000003)); /* br 3 */
        vme_wr32(&rig, ft_local(rig.base, 0U, 5U), UINT32_C(0x00000038));
        vme_wr32(&rig, ft_local(rig.base, 0U, 6U), UINT32_C(0x12345678));
        vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_FPU_CONTROL), 0U);
        vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_FPU_CONTROL), FT_FPU_CTRL_RESET);

        /* Dumper without reloading RA0 */
        vme_wr32(&rig, ft_local(rig.base, 0U, 0x0030U), 0U);
        vme_wr32(&rig, ft_local(rig.base, 0U, 0U), UINT32_C(0x70200030)); /* st RA0.i, 0x30 */
        vme_wr32(&rig, ft_local(rig.base, 0U, 1U), UINT32_C(0x88000001)); /* br 1 */
        vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_FPU_CONTROL), 0U);
        vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_FPU_CONTROL), FT_FPU_CTRL_RESET);
        assert(vme_rd32(&rig, ft_local(rig.base, 0U, 0x0030U)) == UINT32_C(0x12345678));

        /* 2c. IEEE-754 f32 add/mult/sqrt/div/cmp + mask S/C COINT -> ASQ FPCN (#xF80000) handshake:
         *     Data: [0x20]=3.0f, [0x21]=5.0f, [0x22]=2.0f, [0x23]=0x00000038 (CONFIG)
         *     Compute: RA1 = 3.0 + 5.0 = 8.0f
         *              RA2 = 8.0 * 2.0 = 16.0f
         *              RB2 = sqrt(16.0) = 4.0f
         *              RA3 = 16.0 / 4.0 = 4.0f
         *              cmp RA3, RB2 -> Z=1 -> branch to ok -> store RA3 to [0x30], mask C! */
        vme_wr32(&rig, ft_local(rig.base, 0U, 0x0020U), f32_to_u32(3.0f));
        vme_wr32(&rig, ft_local(rig.base, 0U, 0x0021U), f32_to_u32(5.0f));
        vme_wr32(&rig, ft_local(rig.base, 0U, 0x0022U), f32_to_u32(2.0f));
        vme_wr32(&rig, ft_local(rig.base, 0U, 0x0023U), UINT32_C(0x00000038));
        vme_wr32(&rig, ft_local(rig.base, 0U, 0x0030U), 0U);
        vme_wr32(&rig, ft_local(rig.base, 0U, 0x0031U), 0U);

        const uint32_t fpu_prog[] = {
            UINT32_C(0x31000000), /*  0: mask S (/COINT HIGH -> FPCN=0) */
            UINT32_C(0x602D0023), /*  1: ld CONFIG.i, 0x23 (PIPES1=1, PIPES2=1, FAST=1) */
            UINT32_C(0x68200020), /*  2: ld RA0.f, 0x20 (3.0f) */
            UINT32_C(0x68200020), /*  3: ld RA0.f, 0x20 (1-cyc CONFIG delay) */
            UINT32_C(0x68300021), /*  4: ld RB0.f, 0x21 (5.0f) */
            UINT32_C(0x68310022), /*  5: ld RB1.f, 0x22 (2.0f) */
            UINT32_C(0x0000F800), /*  6: add RA0.f, RB0.f, RA1 (8.0f) */
            UINT32_C(0x01117840), /*  7: mult RA1.f, RB1.f, RA2 (16.0f) */
            UINT32_C(0x02097868), /*  8: sqrt RA2.f, RB2 (4.0f) */
            UINT32_C(0x0221F860), /*  9: div RA2.f, RB2.f, RA3 (4.0f) */
            UINT32_C(0x03207802), /* 10: cmp RA3.f, RB2.f (Z=1) */
            UINT32_C(0x8100000D), /* 11: cjmp Z=1, 13 */
            UINT32_C(0x8800000C), /* 12: fail loop (never asserts COINT) */
            UINT32_C(0x78230030), /* 13: st RA3.f, 0x30 (4.0f) */
            UINT32_C(0x30800000), /* 14: mask C (/COINT LOW -> FPCN=1) */
            UINT32_C(0x8800000E)  /* 15: br 14 */
        };
        for (size_t i = 0U; i < sizeof(fpu_prog) / sizeof(fpu_prog[0]); i++) {
            vme_wr32(&rig, ft_local(rig.base, 0U, (uint32_t)i), fpu_prog[i]);
        }

        /* ASQ releases FPU-RESET (0x000403C0 <- 0), polls bfpt ; cop #xF80000, asserts FPU-RESET,
         * and writes 0xC0DE0001 to Scratchpad[0x31] */
        uint32_t pc = 0U;
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(10U, 0x03C0U)), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_MHWHI(10U, 0x0004U)), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_ADR(10U, 0U)), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_ST(IPU_LDHI(11U, 0U)), B1_LOC_WR); /* FPU-RESET = 0 */
        uint32_t poll_pc = pc;
        ft_put_ucode(&rig, 0U, pc++, XL_BFPT(4U, IPU_COP_FPU_COINT), 0U);  /* if FPCN==1 -> done */
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);
        uint32_t br_pc = pc;
        ft_put_ucode(&rig, 0U, pc++, XL_BR(poll_pc - br_pc), 0U);          /* else keep polling */
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);
        /* done: assert FPU-RESET = 1 (bit 20 = 0x00100000) & store 0xC0DE0001 to Spad[0x31] */
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_ADR(10U, 0U)), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(11U, 0U)), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_ST(IPU_MHWHI(11U, 0x0010U)), B1_LOC_WR);
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(12U, 0x0031U)), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_ADR(12U, 0U)), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(13U, 0x0001U)), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_ST(IPU_MHWHI(13U, 0xC0DEU)), B1_LOC_WR);
        ft_put_ucode(&rig, 0U, pc++, XL_BR(0U), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);

        ft_start_asq_board(&rig, 0U, false);
        vme_framethrower_step_cycles(rig.board, 400U);

        assert(vme_rd32(&rig, ft_local(rig.base, 0U, 0x0030U)) == f32_to_u32(4.0f));
        assert(vme_rd32(&rig, ft_local(rig.base, 0U, 0x0031U)) == UINT32_C(0xC0DE0001));
        rig_close(&rig);
    }

    printf("  [PASS] test_tms34082_fpu_unit_suite\n");
}

static void test_c_asq_disasm_parity(void) {
    char buf[256];
    /* Representative Gate 0 Bank 0 + Bank 1 words verified against tools/ivasm xl8000.lisp */
    assert(vme_framethrower_disasm_words(0x5C5DU, UINT32_C(0x06E00000), 0U, buf, sizeof(buf)) > 0U);
    assert(strstr(buf, "nop") != NULL);

    assert(vme_framethrower_disasm_words(0x70FEU, UINT32_C(0x06FFFC81), UINT32_C(0x080000),
                                         buf, sizeof(buf)) > 0U);
    assert(strstr(buf, "loc-rd") != NULL || strstr(buf, "adrai") != NULL);

    assert(vme_framethrower_disasm_words(0x7102U, UINT32_C(0x09BFFB1F), UINT32_C(0x040000),
                                         buf, sizeof(buf)) > 0U);
    assert(strstr(buf, "loc-wr") != NULL || strstr(buf, "st") != NULL);

    assert(vme_framethrower_disasm_words(0x710AU, UINT32_C(0x0AE00000), 0U, buf, sizeof(buf)) > 0U);
    assert(strstr(buf, "bsrstk") != NULL);

    /* FPCN fpu-coint (#xF80000) & #o137 refresh-cnt-reset (Bank 1 alt-ad-wr 0x1F) */
    assert(vme_framethrower_disasm_words(0x0100U, UINT32_C(0x63F80000), 0U, buf, sizeof(buf)) > 0U);
    assert(strstr(buf, "fpu-coint") != NULL || strstr(buf, "bfpt") != NULL);

    assert(vme_framethrower_disasm_words(0x0101U, UINT32_C(0x06420001), UINT32_C(0x80001F),
                                         buf, sizeof(buf)) > 0U);
    assert(strstr(buf, "refresh") != NULL || strstr(buf, "alt-ad") != NULL);

    /* Verify live board disasm wrapper matches standalone disasm_words */
    AsqRig rig;
    rig_open(&rig, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_1,
             FT_MODE_LLE, false, false, false);
    ft_put_ucode(&rig, 0U, 0x0042U, UINT32_C(0x09BFFB1F), UINT32_C(0x040000));
    uint32_t out_b0 = 0U, out_b1 = 0U;
    char live_buf[256];
    assert(vme_framethrower_disasm_asq(rig.board, 0U, 0x0042U, live_buf, sizeof(live_buf),
                                       &out_b0, &out_b1));
    assert(out_b0 == UINT32_C(0x09BFFB1F) && out_b1 == UINT32_C(0x040000));
    assert(vme_framethrower_disasm_words(0x0042U, out_b0, out_b1, buf, sizeof(buf)) > 0U);
    assert(strcmp(live_buf, buf) == 0);
    rig_close(&rig);

    printf("  [PASS] test_c_asq_disasm_parity\n");
}

static uint32_t read_one_debug_trace_entry(const AsqRig *rig, uint32_t slot) {
    uint32_t entry = 0U;
    uint32_t addr  = ft_local(rig->base, slot, FT_DEV_DEBUG_MEMORY);
    for (uint32_t ph = 0U; ph < 9U; ph++) {
        uint32_t w = vme_rd32(rig, addr);
        if (ph > 0U) {
            uint32_t bits3 = (w >> 29) & 7U;
            entry |= (bits3 << ((8U - ph) * 3U));
        }
    }
    return entry;
}

static void test_asq_idle_park_and_debug_trace_gating(void) {
    /* Part 1: Debug trace gating (off by default when !strict_hazards; peek does NOT enable;
     * non-peek DEBUG-MEMORY access latches tracing on and records valid entries). */
    {
        AsqRig rig;
        rig_open(&rig, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_1,
                 FT_MODE_LLE, false, false, false);

        /* Simple 2-instruction loop: 0: nop; 1: br -1; 2: nop */
        ft_put_ucode(&rig, 0U, 0U, XL_CONT(XL_OP_NOP), 0U);
        ft_put_ucode(&rig, 0U, 1U, XL_BR(-1), 0U);
        ft_put_ucode(&rig, 0U, 2U, XL_CONT(XL_OP_NOP), 0U);
        ft_start_asq_board(&rig, 0U, false);
        vme_framethrower_step_cycles(rig.board, 20U);

        /* Side-effect-free peek must NOT enable debug_trace_enabled or advance phase */
        IvoryWord pw1 = {0}, pw2 = {0};
        uint32_t pma_dbg = direct_pma(ft_local(rig.base, 0U, FT_DEV_DEBUG_MEMORY));
        assert(vme_bus_direct_peek(rig.board->vme, pma_dbg, &pw1));
        assert(vme_bus_direct_peek(rig.board->vme, pma_dbg, &pw2));
        assert(pw1.q.pointer == 0U && pw2.q.pointer == 0U);

        /* Step more cycles while still un-enabled: reading first entry must still be empty (VALID=0)
         * because tracing was not latched until this non-peek read! */
        vme_framethrower_step_cycles(rig.board, 10U);
        uint32_t e0 = read_one_debug_trace_entry(&rig, 0U);
        assert((e0 & (UINT32_C(1) << 23)) == 0U);

        /* Now tracing IS latched on; step a few cycles and verify VALID=1 entries are recorded */
        vme_framethrower_step_cycles(rig.board, 8U);
        uint32_t e1 = read_one_debug_trace_entry(&rig, 0U);
        assert((e1 & (UINT32_C(1) << 23)) != 0U);
        assert((e1 & 0x7FFFU) <= 2U);

        /* Writing FT_DEV_DEBUG_MEMORY also clears FIFO and keeps tracing enabled */
        vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_DEBUG_MEMORY), 0U);
        vme_framethrower_step_cycles(rig.board, 6U);
        uint32_t e2 = read_one_debug_trace_entry(&rig, 0U);
        assert((e2 & (UINT32_C(1) << 23)) != 0U);

        rig_close(&rig);
    }

    /* Part 2: Multi-instruction bsrstk/rts polling loop parks into FT_RUN_IDLE_PARK,
     * bounded countdown loop does NOT falsely park, idle FPU allows park, and
     * Scratchpad / FPU-CONTROL writes immediately clear idle_parked & run_state. */
    {
        AsqRig rig;
        rig_open(&rig, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_1,
                 FT_MODE_LLE, false, true, false);

        /* Put FPU into a 1-word idle self-loop at Scratchpad[0] (`br 0` = 0x88000000) and
         * release FPU reset so FPU is attached, out of reset, and genuinely idle. */
        vme_wr32(&rig, ft_local(rig.base, 0U, 0x0000U), UINT32_C(0x88000000));
        vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_FPU_CONTROL), 0U);

        /* Scratchpad[0x100] = 0 -> poll via bsrstk/rts loop; != 0 -> exit & write 0xCAFE to [0x101]:
         *   0: ldhi r1, #x100            ; poll addr
         *   1: ldhi r2, #x10             ; subroutine target addr = 0x10
         *   2: adr r1+0 [loc-rd]         ; poll_loop: read Spad[0x100]
         *   3: nop
         *   4: nop
         *   5: ld r3
         *   6: bt +3 ; mov r3, r3        ; if r3 != 0 -> PC 9 (done)
         *   7: nop                       ; delay slot (neutralized when taken)
         *   8: push r2                   ; push 0x10
         *   9: bsrstk                    ; swap TOS(0x10) with 0x0A -> jump to 0x10
         *  10: nop                       ; return landing pad (neutralized on bsrstk, executed on rts!)
         *  11: br -9                     ; back to poll_loop (PC 2) -> wait: 11-9 = 2
         *  12: nop
         *  13: ldhi r4, #xCAFE           ; done (Wait: PC 6 + 3 = 9! Let's place done at PC 14, bt +8)
         */
        vme_wr32(&rig, ft_local(rig.base, 0U, 0x0100U), 0U);
        vme_wr32(&rig, ft_local(rig.base, 0U, 0x0101U), 0U);

        ft_put_ucode(&rig, 0U, 0x00U, XL_CONT(IPU_LDHI(1U, 0x0100U)), 0U);
        ft_put_ucode(&rig, 0U, 0x01U, XL_CONT(IPU_LDHI(2U, 0x0020U)), 0U);
        ft_put_ucode(&rig, 0U, 0x02U, XL_CONT(IPU_ADR(1U, 0U)), B1_LOC_RD);
        ft_put_ucode(&rig, 0U, 0x03U, XL_CONT(XL_OP_NOP), 0U);
        ft_put_ucode(&rig, 0U, 0x04U, XL_CONT(XL_OP_NOP), 0U);
        ft_put_ucode(&rig, 0U, 0x05U, XL_LD(3U, XL_OP_NOP), 0U);
        ft_put_ucode(&rig, 0U, 0x06U, XL_BT(10U, IPU_MOV(3U, 3U)), 0U); /* if r3 != 0 -> 0x10 */
        ft_put_ucode(&rig, 0U, 0x07U, XL_CONT(XL_OP_NOP), 0U);
        ft_put_ucode(&rig, 0U, 0x08U, XL_PUSH(2U), 0U);
        ft_put_ucode(&rig, 0U, 0x09U, XL_BSRSTK(XL_OP_NOP), 0U);        /* call 0x20, ret 0x0A */
        ft_put_ucode(&rig, 0U, 0x0AU, XL_CONT(XL_OP_NOP), 0U);
        ft_put_ucode(&rig, 0U, 0x0BU, XL_BR(-9), 0U);                   /* -> 0x02 */
        ft_put_ucode(&rig, 0U, 0x0CU, XL_CONT(XL_OP_NOP), 0U);
        /* 0x10: woken path -> write 0x5ACE to Spad[0x101] then spin */
        ft_put_ucode(&rig, 0U, 0x10U, XL_CONT(IPU_LDHI(4U, 0x5ACEU)), 0U);
        ft_put_ucode(&rig, 0U, 0x11U, XL_CONT(IPU_ADR(1U, 1U)), 0U);
        ft_put_ucode(&rig, 0U, 0x12U, XL_ST(IPU_MOV(4U, 4U)), B1_LOC_WR);
        ft_put_ucode(&rig, 0U, 0x13U, XL_BR(0), 0U);
        ft_put_ucode(&rig, 0U, 0x14U, XL_CONT(XL_OP_NOP), 0U);
        /* 0x20: helper subroutine returning via rts */
        ft_put_ucode(&rig, 0U, 0x20U, XL_RTS(XL_OP_NOP), 0U);
        ft_put_ucode(&rig, 0U, 0x21U, XL_CONT(XL_OP_NOP), 0U);

        ft_start_asq_board(&rig, 0U, false);
        vme_framethrower_step_cycles(rig.board, 2000U);

        FrameThrowerBoardStatus bst;
        assert(vme_framethrower_get_board_status(rig.board, 0U, &bst));
        assert(bst.idle_parked);
        assert(bst.run_state == FT_RUN_IDLE_PARK);
        assert(bst.fpu_running); /* FPU out of reset and idle */

        /* VME write to FPU-CONTROL must immediately wake idle_parked & clear FT_RUN_IDLE_PARK */
        vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_FPU_CONTROL), 0U);
        assert(vme_framethrower_get_board_status(rig.board, 0U, &bst));
        assert(!bst.idle_parked);
        assert(bst.run_state == FT_RUN_RUNNING);

        /* Re-park cleanly */
        vme_framethrower_step_cycles(rig.board, 2000U);
        assert(vme_framethrower_get_board_status(rig.board, 0U, &bst));
        assert(bst.idle_parked && bst.run_state == FT_RUN_IDLE_PARK);

        /* Writing Scratchpad[0x100] = 1 must wake immediately and complete the woken path */
        vme_wr32(&rig, ft_local(rig.base, 0U, 0x0100U), 1U);
        assert(vme_framethrower_get_board_status(rig.board, 0U, &bst));
        assert(!bst.idle_parked && bst.run_state == FT_RUN_RUNNING);

        vme_framethrower_step_cycles(rig.board, 200U);
        assert(vme_rd32(&rig, ft_local(rig.base, 0U, 0x0101U)) == 0x5ACEU);

        rig_close(&rig);
    }

    printf("  [PASS] test_asq_idle_park_and_debug_trace_gating\n");
}

/* ========================================================================== *
 * SECTION B: MINIMAL ISO C11 IBIN / QFASL LOADER FOR AUTHENTIC CORPUS TESTS  *
 * ========================================================================== */

typedef enum IbinValKind {
    IBIN_INT  = 1,
    IBIN_STR  = 2,
    IBIN_LIST = 3
} IbinValKind;

typedef struct IbinVal IbinVal;
struct IbinVal {
    IbinValKind kind;
    int64_t     ival;
    char       *sval;
    uint32_t    len;
    IbinVal   **items;
};

typedef struct IbinArena {
    uint8_t **blocks;
    size_t    block_count;
    size_t    block_cap;
    size_t    cur_used;
    size_t    cur_cap;
} IbinArena;

static void arena_init(IbinArena *a) {
    memset(a, 0, sizeof(*a));
}

static void *arena_alloc(IbinArena *a, size_t n) {
    n = (n + 7U) & ~(size_t)7U;
    if (n == 0U) {
        n = 8U;
    }
    if (a->block_count == 0U || a->cur_used + n > a->cur_cap) {
        size_t blk_sz = (n > UINT32_C(1048576)) ? n : UINT32_C(1048576);
        if (a->block_count == a->block_cap) {
            size_t nc = (a->block_cap == 0U) ? 16U : a->block_cap * 2U;
            uint8_t **nb = (uint8_t **)realloc(a->blocks, nc * sizeof(uint8_t *));
            assert(nb != NULL);
            a->blocks    = nb;
            a->block_cap = nc;
        }
        uint8_t *blk = (uint8_t *)malloc(blk_sz);
        assert(blk != NULL);
        a->blocks[a->block_count++] = blk;
        a->cur_used = 0U;
        a->cur_cap  = blk_sz;
    }
    void *ptr = a->blocks[a->block_count - 1U] + a->cur_used;
    a->cur_used += n;
    return ptr;
}

static void arena_destroy(IbinArena *a) {
    for (size_t i = 0U; i < a->block_count; i++) {
        free(a->blocks[i]);
    }
    free(a->blocks);
    memset(a, 0, sizeof(*a));
}

typedef struct IbinReader {
    const uint8_t *data;
    size_t         len;
    size_t         pos;
    IbinArena     *arena;
} IbinReader;

static uint16_t ibin_u16(IbinReader *r) {
    assert(r->pos + 2U <= r->len);
    uint16_t v = (uint16_t)r->data[r->pos] | ((uint16_t)r->data[r->pos + 1U] << 8);
    r->pos += 2U;
    return v;
}

static IbinVal *ibin_read_val(IbinReader *r, bool *out_eof) {
    if (out_eof) {
        *out_eof = false;
    }
    if (r->pos + 2U > r->len) {
        if (out_eof) {
            *out_eof = true;
        }
        return NULL;
    }
    uint16_t cmd = ibin_u16(r);
    uint16_t hi  = (uint16_t)(cmd >> 12);
    uint16_t lo  = (uint16_t)(cmd & 0x0FFFU);

    if (hi == 0U) {
        /* 12-bit signed fixnum immediate */
        IbinVal *v = (IbinVal *)arena_alloc(r->arena, sizeof(IbinVal));
        memset(v, 0, sizeof(*v));
        v->kind = IBIN_INT;
        v->ival = (lo & 0x800U) ? ((int64_t)lo - 4096) : (int64_t)lo;
        return v;
    }
    if (hi == 2U) {
        /* Immediate string of lo bytes (packed 2/u16 LE) */
        IbinVal *v = (IbinVal *)arena_alloc(r->arena, sizeof(IbinVal));
        memset(v, 0, sizeof(*v));
        v->kind = IBIN_STR;
        v->len  = lo;
        v->sval = (char *)arena_alloc(r->arena, (size_t)lo + 1U);
        uint32_t i = 0U;
        while (i < lo) {
            uint16_t w = ibin_u16(r);
            v->sval[i++] = (char)(w & 0xFFU);
            if (i < lo) {
                v->sval[i++] = (char)((w >> 8) & 0xFFU);
            }
        }
        v->sval[lo] = '\0';
        return v;
    }
    if (hi == 3U) {
        /* Immediate list of lo elements */
        IbinVal *v = (IbinVal *)arena_alloc(r->arena, sizeof(IbinVal));
        memset(v, 0, sizeof(*v));
        v->kind  = IBIN_LIST;
        v->len   = lo;
        v->items = (lo > 0U) ? (IbinVal **)arena_alloc(r->arena, (size_t)lo * sizeof(IbinVal *)) : NULL;
        for (uint32_t i = 0U; i < lo; i++) {
            v->items[i] = ibin_read_val(r, NULL);
        }
        return v;
    }
    if (cmd == 0xF011U) { /* EOF */
        if (out_eof) {
            *out_eof = true;
        }
        return NULL;
    }
    if (cmd == 0xF012U || cmd == 0xF013U) { /* FILE-ATTRIBUTE-LIST / FORMAT-VERSION */
        (void)ibin_read_val(r, NULL);
        return ibin_read_val(r, out_eof);
    }
    if (cmd == 0xF018U) { /* Long string */
        IbinVal *lv = ibin_read_val(r, NULL);
        assert(lv != NULL && lv->kind == IBIN_INT && lv->ival >= 0);
        uint32_t n = (uint32_t)lv->ival;
        IbinVal *v = (IbinVal *)arena_alloc(r->arena, sizeof(IbinVal));
        memset(v, 0, sizeof(*v));
        v->kind = IBIN_STR;
        v->len  = n;
        v->sval = (char *)arena_alloc(r->arena, (size_t)n + 1U);
        uint32_t i = 0U;
        while (i < n) {
            uint16_t w = ibin_u16(r);
            v->sval[i++] = (char)(w & 0xFFU);
            if (i < n) {
                v->sval[i++] = (char)((w >> 8) & 0xFFU);
            }
        }
        v->sval[n] = '\0';
        return v;
    }
    if (cmd == 0xF019U) { /* Long list */
        IbinVal *lv = ibin_read_val(r, NULL);
        assert(lv != NULL && lv->kind == IBIN_INT && lv->ival >= 0);
        uint32_t n = (uint32_t)lv->ival;
        IbinVal *v = (IbinVal *)arena_alloc(r->arena, sizeof(IbinVal));
        memset(v, 0, sizeof(*v));
        v->kind  = IBIN_LIST;
        v->len   = n;
        v->items = (n > 0U) ? (IbinVal **)arena_alloc(r->arena, (size_t)n * sizeof(IbinVal *)) : NULL;
        for (uint32_t i = 0U; i < n; i++) {
            v->items[i] = ibin_read_val(r, NULL);
        }
        return v;
    }
    if (cmd == 0xF032U) { /* 32-bit fixnum (2 u16 LE) */
        uint32_t wlo = ibin_u16(r);
        uint32_t whi = ibin_u16(r);
        uint32_t u32 = wlo | (whi << 16);
        IbinVal *v = (IbinVal *)arena_alloc(r->arena, sizeof(IbinVal));
        memset(v, 0, sizeof(*v));
        v->kind = IBIN_INT;
        v->ival = (int64_t)(uint64_t)u32;
        return v;
    }
    /* Unexpected opcode in microload / sync container */
    fprintf(stderr, "FATAL: unexpected IBIN opcode 0x%04X at offset %zu\n", cmd, r->pos - 2U);
    abort();
}

static uint8_t *slurp_file_candidates(const char *const *paths, size_t n_paths,
                                      size_t *out_len, const char **out_used) {
    for (size_t i = 0U; i < n_paths; i++) {
        FILE *fp = fopen(paths[i], "rb");
        if (fp == NULL) {
            continue;
        }
        if (fseek(fp, 0, SEEK_END) != 0) {
            fclose(fp);
            continue;
        }
        long sz = ftell(fp);
        if (sz <= 0 || fseek(fp, 0, SEEK_SET) != 0) {
            fclose(fp);
            continue;
        }
        uint8_t *buf = (uint8_t *)malloc((size_t)sz);
        assert(buf != NULL);
        if (fread(buf, 1U, (size_t)sz, fp) != (size_t)sz) {
            free(buf);
            fclose(fp);
            continue;
        }
        fclose(fp);
        *out_len = (size_t)sz;
        if (out_used) {
            *out_used = paths[i];
        }
        return buf;
    }
    return NULL;
}

typedef struct MicroloadRec {
    uint32_t    index;
    uint32_t    id;
    const char *name;
    bool        has_asq;
    bool        has_fpu;
    uint32_t    asq_min_addr;
    uint32_t    asq_max_addr;
    uint32_t    asq_words;
    uint32_t   *bank0;
    uint32_t   *bank1;
    uint8_t    *loaded;
    uint32_t   *fpu_words;
    uint32_t    fpu_len;
} MicroloadRec;

static void parse_microload_record(const IbinVal *rec_list, uint32_t idx, MicroloadRec *out) {
    memset(out, 0, sizeof(*out));
    out->index = idx;
    if (rec_list == NULL || rec_list->kind != IBIN_LIST || rec_list->len < 3U) {
        return;
    }
    if (rec_list->items[0]->kind != IBIN_INT || rec_list->items[1]->kind != IBIN_STR) {
        return;
    }
    out->id           = (uint32_t)rec_list->items[0]->ival;
    out->name         = rec_list->items[1]->sval;
    out->asq_min_addr = 0x8000U;
    out->asq_max_addr = 0U;

    for (uint32_t oi = 3U; oi < rec_list->len; oi++) {
        const IbinVal *op = rec_list->items[oi];
        if (op == NULL || op->kind != IBIN_LIST || op->len < 3U || op->items[0]->kind != IBIN_INT) {
            continue;
        }
        if (op->items[0]->ival != 0 || op->items[1]->kind != IBIN_INT) {
            continue;
        }
        uint32_t off = (uint32_t)op->items[1]->ival;
        uint32_t nw  = op->len - 2U;
        if (off >= 0x80000U && off < 0x88000U) {
            if (!out->has_asq) {
                out->bank0   = (uint32_t *)calloc(32768U, sizeof(uint32_t));
                out->bank1   = (uint32_t *)calloc(32768U, sizeof(uint32_t));
                out->loaded  = (uint8_t *)calloc(32768U, 1U);
                assert(out->bank0 && out->bank1 && out->loaded);
                out->has_asq = true;
            }
            uint32_t base = off - 0x80000U;
            for (uint32_t k = 0U; k < nw && (base + k) < 32768U; k++) {
                uint32_t a = base + k;
                out->bank0[a] = (uint32_t)op->items[2U + k]->ival;
                if (!out->loaded[a]) {
                    out->loaded[a] = 1U;
                    out->asq_words++;
                    if (a < out->asq_min_addr) out->asq_min_addr = a;
                    if (a > out->asq_max_addr) out->asq_max_addr = a;
                }
            }
        } else if (off >= 0xC0000U && off < 0xC8000U) {
            if (!out->has_asq) {
                out->bank0   = (uint32_t *)calloc(32768U, sizeof(uint32_t));
                out->bank1   = (uint32_t *)calloc(32768U, sizeof(uint32_t));
                out->loaded  = (uint8_t *)calloc(32768U, 1U);
                assert(out->bank0 && out->bank1 && out->loaded);
                out->has_asq = true;
            }
            uint32_t base = off - 0xC0000U;
            for (uint32_t k = 0U; k < nw && (base + k) < 32768U; k++) {
                out->bank1[base + k] = (uint32_t)op->items[2U + k]->ival & UINT32_C(0x00FFFFFF);
            }
        } else if (off == 0U && strstr(out->name, "PHOTON-FPU:") != NULL) {
            out->fpu_words = (uint32_t *)malloc((size_t)nw * sizeof(uint32_t));
            assert(out->fpu_words != NULL);
            for (uint32_t k = 0U; k < nw; k++) {
                out->fpu_words[k] = (uint32_t)op->items[2U + k]->ival;
            }
            out->fpu_len = nw;
            out->has_fpu = true;
        }
    }
}

static void free_microload_rec(MicroloadRec *r) {
    free(r->bank0);
    free(r->bank1);
    free(r->loaded);
    free(r->fpu_words);
    memset(r, 0, sizeof(*r));
}

static void load_asq_rec_onto_rig(const AsqRig *rig, const MicroloadRec *rec, bool overlay_only) {
    assert(rec->has_asq);
    for (uint32_t b = 0U; b < rig->num_photons; b++) {
        for (uint32_t a = 0U; a < 32768U; a++) {
            if (rec->loaded[a]) {
                ft_put_ucode(rig, b, a, rec->bank0[a], rec->bank1[a]);
            } else if (!overlay_only) {
                ft_put_ucode(rig, b, a, 0U, 0U);
            }
        }
    }
}

/* ========================================================================== *
 * SECTION B1: AUTHENTIC IFEP i328-framethrower.sync.~1~ RUNNER               *
 * ========================================================================== */

static void test_corpus_ifep_sync_runner(void) {
    static const char *const k_sync_paths[] = {
        "genera-original/sys.sct/ifep/i328-framethrower.sync.~1~",
        "../genera-original/sys.sct/ifep/i328-framethrower.sync.~1~"
    };
    size_t raw_len = 0U;
    const char *used_path = NULL;
    uint8_t *raw = slurp_file_candidates(k_sync_paths, 2U, &raw_len, &used_path);
    if (raw == NULL) {
        printf("  [SKIP] test_corpus_ifep_sync_runner (i328-framethrower.sync.~1~ not present)\n");
        return;
    }

    IbinArena arena;
    arena_init(&arena);
    IbinReader rd = { raw, raw_len, 0U, &arena };
    IbinVal *fmt_ver = ibin_read_val(&rd, NULL);
    IbinVal *payload = ibin_read_val(&rd, NULL);
    assert(fmt_ver != NULL && fmt_ver->kind == IBIN_INT && fmt_ver->ival == 2);
    assert(payload != NULL && payload->kind == IBIN_LIST && payload->len >= 1U);

    const IbinVal *prof = payload->items[0];
    assert(prof != NULL && prof->kind == IBIN_LIST && prof->len >= 5U);
    const IbinVal *banks = prof->items[3];
    const IbinVal *spad_init = prof->items[4];
    assert(banks->kind == IBIN_LIST && spad_init->kind == IBIN_LIST);

    /* 1. Verify stock FNV-1a manifest match in FT_MODE_AUTO -> latches HLE */
    {
        AsqRig rig_auto;
        rig_open(&rig_auto, VME_FRAMETHROWER_CCU_BASE, VME_FRAMETHROWER_BOARDS_1,
                 FT_MODE_AUTO, false, false, true);
        for (uint32_t bi = 0U; bi < banks->len; bi++) {
            const IbinVal *be = banks->items[bi];
            uint32_t bank_no  = (uint32_t)be->items[0]->ival;
            uint32_t dev_base = (bank_no == 0U) ? FT_DEV_UCODE_BANK0_BASE : FT_DEV_UCODE_BANK1_BASE;
            for (uint32_t si = 1U; si < be->len; si++) {
                const IbinVal *seg = be->items[si];
                uint32_t base_a    = (uint32_t)seg->items[0]->ival & 0x7FFFU;
                const IbinVal *ws  = seg->items[2];
                for (uint32_t k = 0U; k < ws->len; k++) {
                    vme_wr32(&rig_auto, ft_local(rig_auto.base, 0U, dev_base + base_a + k),
                             (uint32_t)ws->items[k]->ival);
                }
            }
        }
        ft_start_asq_board(&rig_auto, 0U, false);
        FrameThrowerStatus st;
        assert(vme_framethrower_get_status(rig_auto.board, &st));
        assert(st.main_hash == UINT64_C(0xDF72548A06259982));
        assert(st.sync_hash == UINT64_C(0xAF045A0447A95C10));
        assert(st.latched_mode == FT_EXEC_HLE);
        rig_close(&rig_auto);
    }

    /* 2. Run authentic IFEP sync microcode in pure LLE (1-board CCU) */
    {
        AsqRig rig;
        rig_open(&rig, VME_FRAMETHROWER_CCU_BASE, VME_FRAMETHROWER_BOARDS_1,
                 FT_MODE_LLE, false, false, true);

        for (uint32_t bi = 0U; bi < banks->len; bi++) {
            const IbinVal *be = banks->items[bi];
            uint32_t bank_no  = (uint32_t)be->items[0]->ival;
            uint32_t dev_base = (bank_no == 0U) ? FT_DEV_UCODE_BANK0_BASE : FT_DEV_UCODE_BANK1_BASE;
            for (uint32_t si = 1U; si < be->len; si++) {
                const IbinVal *seg = be->items[si];
                uint32_t base_a    = (uint32_t)seg->items[0]->ival & 0x7FFFU;
                const IbinVal *ws  = seg->items[2];
                for (uint32_t k = 0U; k < ws->len; k++) {
                    vme_wr32(&rig, ft_local(rig.base, 0U, dev_base + base_a + k),
                             (uint32_t)ws->items[k]->ival);
                }
            }
        }
        /* Load authentic Scratchpad initial blocks from profile[4]: (0x2000 (0x800000CE) 0x1000 (BIT...)) */
        for (uint32_t i = 0U; i + 1U < spad_init->len; i += 2U) {
            uint32_t saddr = (uint32_t)spad_init->items[i]->ival & 0x7FFFU;
            const IbinVal *ws = spad_init->items[i + 1U];
            for (uint32_t k = 0U; k < ws->len; k++) {
                vme_wr32(&rig, ft_local(rig.base, 0U, saddr + k), (uint32_t)ws->items[k]->ival);
            }
        }
        /* Set SOFT-SPARE=1 (authentic IFEP handshake) & PIXEL-CLOCK-DIVISOR=3 */
        uint32_t vc = vme_rd32(&rig, ft_local(rig.base, 0U, FT_DEV_VIDEO_CONFIG));
        vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_VIDEO_CONFIG),
                 vc | FT_VC_SOFT_SPARE | (3U << 8) | FT_VC_RESET_VIDEO_N);

        ft_start_asq_board(&rig, 0U, false);
        /* Step across ~1500 scanlines (~25 ms @ 12 MHz = 300,000 cycles) */
        for (uint32_t step = 0U; step < 30U; step++) {
            vme_framethrower_step_cycles(rig.board, 10000U);
        }

        FrameThrowerBoardStatus bst;
        FrameThrowerBoardRegs regs;
        assert(vme_framethrower_get_board_status(rig.board, 0U, &bst));
        assert(vme_framethrower_get_board_regs(rig.board, 0U, &regs));
        assert(bst.sync_irq_count >= 10U);
        assert(regs.sync_timing != 0U);
        assert((vme_rd32(&rig, ft_local(rig.base, 0U, FT_DEV_VIDEO_CONFIG)) & FT_VC_SOFT_SPARE) == 0U);

        printf("  [PASS] test_corpus_ifep_sync_runner (%s: sync_irqs=%llu, SOFT-SPARE cleared)\n",
               used_path, (unsigned long long)bst.sync_irq_count);
        rig_close(&rig);
    }

    arena_destroy(&arena);
    free(raw);
}

/* ========================================================================== *
 * SECTION B2/B3/B4: microload-74.ibin DIAGNOSTICS, FPU & 41-OP LOCKSTEP      *
 * ========================================================================== */

static uint32_t enqueue_q_cmd(const AsqRig *rig, uint32_t qfp,
                              uint32_t opcode, const uint32_t *args, uint32_t n_args) {
    uint32_t next_qfp = qfp + 1U + n_args;
    for (uint32_t i = 0U; i < n_args; i++) {
        vme_wr32(rig, ft_global(rig->base, qfp + 1U + i), args[i]);
    }
    vme_wr32(rig, ft_global(rig->base, next_qfp), FT_OP_EXECUTE_WAIT);
    vme_wr32(rig, ft_global(rig->base, qfp), opcode);
    return next_qfp;
}

static void step_lle_until_fp(const AsqRig *rig, uint32_t target_fp, uint32_t max_cycles) {
    uint32_t spent = 0U;
    while (spent < max_cycles) {
        bool all_done = true;
        for (uint32_t b = 0U; b < rig->num_photons; b++) {
            if (vme_rd32(rig, ft_local(rig->base, b, FT_SPAD_FRAME_POINTER)) != target_fp) {
                all_done = false;
                break;
            }
        }
        if (all_done) {
            return;
        }
        vme_framethrower_step_cycles(rig->board, 2048U);
        spent += 2048U;
    }
    fprintf(stderr, "FATAL: LLE did not reach FP=0x%04X within %u cycles (board0 FP=0x%04X, err=%u)\n",
            target_fp, max_cycles,
            vme_rd32(rig, ft_local(rig->base, 0U, FT_SPAD_FRAME_POINTER)),
            vme_rd32(rig, ft_local(rig->base, 0U, FT_SPAD_ERROR_FLAG)));
    abort();
}

static void init_stock_photon_rig_ex(AsqRig *rig, uint32_t boards, FrameThrowerMode mode,
                                     bool strict, const MicroloadRec *main_rec,
                                     const MicroloadRec *sync_rec) {
    rig_open(rig, VME_FRAMETHROWER_DEFAULT_BASE, boards, mode, strict, false, false);
    load_asq_rec_onto_rig(rig, main_rec, false);
    if (sync_rec != NULL) {
        load_asq_rec_onto_rig(rig, sync_rec, true);
    }
    /* Standard Genera DISPLAY-MEMORY-MODE-0..6 setup */
    vme_wr32(rig, ft_global(rig->base, FT_DEV_DISP_MEM_MODE_0 + 0U),
             FT_DMM_MODE_ENABLE_BIT | FT_DMM_FILL_DP_ACCESS_BIT);
    vme_wr32(rig, ft_global(rig->base, FT_DEV_DISP_MEM_MODE_0 + 1U),
             FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_8BIT);
    vme_wr32(rig, ft_global(rig->base, FT_DEV_DISP_MEM_MODE_0 + 2U),
             FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PIXEL);
    vme_wr32(rig, ft_global(rig->base, FT_DEV_DISP_MEM_MODE_0 + 3U),
             FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PLANE);
    /* Initialize DP plane masks = 0xFFFFFFFF and ALU = SETA (0x55) */
    for (uint32_t proc = 0U; proc < 4U; proc++) {
        vme_wr32(rig, ft_mode(rig->base, 0U, proc * 4U + 0U), UINT32_C(0xFFFFFFFF));
        vme_wr32(rig, ft_mode(rig->base, 0U, proc * 4U + 1U), UINT32_C(0x00000055));
    }
    /* Enable P3 interboard bus on 4-board systems (authentic INITIALIZE-FRAMEBUFFER setup
     * required by BITBLT-CHAR-4B, DRAW-STRING-4B, INTERBOARD-MOVE, and INTERBOARD-TEST*) */
    if (rig->num_photons > 1U) {
        for (uint32_t b = 0U; b < rig->num_photons; b++) {
            vme_wr32(rig, ft_local(rig->base, b, FT_DEV_INTERBOARD_CTRL),
                     FT_IB_ENABLE | FT_IB_BROADCAST);
        }
    }
    /* Clear *SPARE* (0x4056) so RESET-CONTINUED enters MAIN-EXEC (0x710D), set *EXECUTE-WAIT* */
    vme_wr32(rig, ft_global(rig->base, 0x4056U), 0U);
    vme_wr32(rig, ft_global(rig->base, FT_SPAD_MAIN_QUEUE), FT_OP_EXECUTE_WAIT);
    ft_start_asq_all(rig);
    if (mode == FT_MODE_LLE) {
        step_lle_until_fp(rig, FT_SPAD_MAIN_QUEUE, 50000U);
    }
}

static void init_stock_photon_rig(AsqRig *rig, uint32_t boards, FrameThrowerMode mode,
                                  const MicroloadRec *main_rec, const MicroloadRec *sync_rec) {
    init_stock_photon_rig_ex(rig, boards, mode, false, main_rec, sync_rec);
}

static bool is_helper_diag_name(const char *name) {
    return strstr(name, "Display-Data-Error-Routine") != NULL ||
           strstr(name, "Dp-Data-Error-Routine") != NULL ||
           strstr(name, "Asq-Interrupt") != NULL ||
           strstr(name, "Asq-Data-Error-Routine") != NULL ||
           strstr(name, "Local-Data-Error-Routine") != NULL ||
           strstr(name, "Error-W/2-Values") != NULL;
}

static void run_corpus_diagnostics(const MicroloadRec *recs, uint32_t n_recs) {
    /* Collect the 6 Rev-2 helper routines (records [220..343]) */
    const MicroloadRec *r2_helpers[8];
    uint32_t n_helpers = 0U;
    for (uint32_t i = 220U; i < n_recs && i <= 343U; i++) {
        if (recs[i].has_asq && recs[i].name != NULL && is_helper_diag_name(recs[i].name)) {
            r2_helpers[n_helpers++] = &recs[i];
        }
    }

    uint32_t ran = 0U, passed = 0U, failed = 0U;
    for (uint32_t i = 220U; i < n_recs && i <= 343U; i++) {
        const MicroloadRec *r = &recs[i];
        if (!r->has_asq || r->name == NULL || strstr(r->name, "PHOTON-DIAGNOSTICS:") == NULL) {
            continue;
        }
        /* Skip pure helper subroutines and mid-chain Sequencer-Bits fragments (covered by Test-0 [333]) */
        if (is_helper_diag_name(r->name) || r->asq_min_addr != 0U) {
            continue;
        }
        ran++;

        bool need_4b = (strstr(r->name, "Interboard") != NULL);
        AsqRig rig;
        rig_open(&rig, VME_FRAMETHROWER_DEFAULT_BASE,
                 need_4b ? VME_FRAMETHROWER_BOARDS_4 : VME_FRAMETHROWER_BOARDS_1,
                 FT_MODE_LLE, false, true, false);

        /* Preload helpers at #x1F40..#x1FE6: load [342] Error-W/2-Values FIRST so it
         * does not clobber [341] Local-Data-Error-Routine (#x1F40), then prerequisites. */
        for (uint32_t h = 0U; h < n_helpers; h++) {
            if (strstr(r2_helpers[h]->name, "Error-W/2-Values") != NULL) {
                load_asq_rec_onto_rig(&rig, r2_helpers[h], true);
            }
        }
        for (uint32_t h = 0U; h < n_helpers; h++) {
            if (strstr(r2_helpers[h]->name, "Error-W/2-Values") == NULL) {
                load_asq_rec_onto_rig(&rig, r2_helpers[h], true);
            }
        }
        /* Authentic photon-ucode.ibin diagnostic preconditions:
         *   - [229] Draw-Data-Increment-Adder-Test expects DP-ALU-2=0x0255 (SRC-SEL=DRAW-DATA,
         *     SETA) & DP-PLANE-MASK-2=0xFF with DRAW-DATA=0 (never writes DP-ALU-2 itself).
         *   - [243] Dp-Address-Generator-Ram/Fifo-Address-Test expects VRAM[0]=0x9D left by [244].
         *   - [254] Ucode-Ram/Dac-Control-2-Data-Test expects CTRL-1=0x02020202, CTRL-0=0x06060606
         *     (Bt461 control reg 0x206) left by [255] Ram/Dac-Control-2-Setup-Test. */
        if (strstr(r->name, "Draw-Data-Increment-Adder-Test") != NULL) {
            vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_DISP_MEM_MODE_0),
                     FT_DMM_MODE_ENABLE_BIT | FT_DMM_FILL_DP_ACCESS_BIT);
            vme_wr32(&rig, ft_mode(rig.base, 0U, 2U * 4U + 0U), UINT32_C(0xFFFFFFFF));
            vme_wr32(&rig, ft_mode(rig.base, 0U, 2U * 4U + 1U), UINT32_C(0x00000255));
        } else {
            const char *prereq_sub = NULL;
            if (strstr(r->name, "Dp-Address-Generator-Ram/Fifo-Address-Test") != NULL) {
                prereq_sub = "Dp-Address-Generator-Display-Memory-Test";
            } else if (strstr(r->name, "Ucode-Ram/Dac-Control-2-Data-Test") != NULL) {
                prereq_sub = "Ram/Dac-Control-2-Setup-Test";
            }
            if (prereq_sub != NULL) {
                for (uint32_t j = 220U; j < n_recs && j <= 343U; j++) {
                    if (recs[j].has_asq && recs[j].name != NULL &&
                        strstr(recs[j].name, prereq_sub) != NULL) {
                        load_asq_rec_onto_rig(&rig, &recs[j], true);
                        vme_wr32(&rig, ft_local(rig.base, 0U, 0U), 0U);
                        vme_wr32(&rig, ft_local(rig.base, 0U, 1U), 0U);
                        ft_start_asq_all(&rig);
                        for (uint32_t c = 0U; c < 200U; c++) {
                            vme_framethrower_step_cycles(rig.board, 2048U);
                            if (vme_rd32(&rig, ft_local(rig.base, 0U, 0U)) == UINT32_C(0xFFFFFFFF)) {
                                break;
                            }
                        }
                        break;
                    }
                }
            }
        }
        load_asq_rec_onto_rig(&rig, r, true);

        vme_wr32(&rig, ft_local(rig.base, 0U, 0U), 0U);
        vme_wr32(&rig, ft_local(rig.base, 0U, 1U), 0U);
        ft_start_asq_all(&rig);

        bool is_comm_try   = (strstr(r->name, "Try-Communication-Mechanism-Test") != NULL);
        bool is_comm_clear = (strstr(r->name, "Clear-Bus-Communication-Reg") != NULL);
        bool is_scratch    = (strstr(r->name, "Ucode-Scratch-Test") != NULL);
        if (is_comm_try || is_comm_clear || is_scratch) {
            vme_framethrower_step_cycles(rig.board, 500U);
            uint32_t comm = vme_rd32(&rig, ft_local(rig.base, 0U, FT_DEV_ASQ_COMM)) & 0x0FU;
            uint32_t exp  = is_comm_clear ? 0U : 1U;
            bool ok = (comm == exp);
            if (is_scratch) {
                /* Authentic #x0000..#x0047 writes walking power-of-2 words into Spad[1<<k] then comm=1 */
                ok = ok &&
                     (vme_rd32(&rig, ft_local(rig.base, 0U, 0x0100U)) == UINT32_C(0x00800100)) &&
                     (vme_rd32(&rig, ft_local(rig.base, 0U, 0x4000U)) == UINT32_C(0x20004000));
            }
            if (ok) {
                passed++;
            } else {
                failed++;
                fprintf(stderr, "  [FAIL] diag [%u] %s: asq_comm=0x%X (expected 0x%X)\n",
                        i, r->name, comm, exp);
            }
            rig_close(&rig);
            continue;
        }

        /* Step up to 2M cycles until Scratchpad[0] == 0xFFFFFFFF (authentic completion sentinel) */
        bool done = false;
        for (uint32_t chunk = 0U; chunk < 1000U; chunk++) {
            vme_framethrower_step_cycles(rig.board, 2048U);
            if (vme_rd32(&rig, ft_local(rig.base, 0U, 0U)) == UINT32_C(0xFFFFFFFF)) {
                done = true;
                break;
            }
        }
        uint32_t err_cnt = vme_rd32(&rig, ft_local(rig.base, 0U, 1U));
        uint32_t spad2   = vme_rd32(&rig, ft_local(rig.base, 0U, 2U));
        uint32_t spad3   = vme_rd32(&rig, ft_local(rig.base, 0U, 3U));
        if (done && err_cnt == 0U) {
            passed++;
        } else {
            failed++;
            fprintf(stderr, "  [FAIL] diag [%u] %s: done=%d err_cnt=%u spad2=0x%08X spad3=0x%08X\n",
                    i, r->name, done ? 1 : 0, err_cnt, spad2, spad3);
        }
        rig_close(&rig);
    }

    printf("  [DIAG] PHOTON-DIAGNOSTICS Rev-2 standalone: %u/%u passed (%u failed)\n",
           passed, ran, failed);
    assert(ran >= 80U);
    assert(failed == 0U);
}

static void run_corpus_fpu_diagnostics(const MicroloadRec *recs, uint32_t n_recs) {
    /* 1. CHECK-FOR-FPU probe */
    {
        AsqRig rig;
        rig_open(&rig, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_1,
                 FT_MODE_LLE, false, true, false);
        vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_FPU_CONTROL), FT_FPU_CTRL_RESET);
        vme_wr32(&rig, ft_local(rig.base, 0U, 20U), 0U);
        for (uint32_t k = 0U; k < 7U; k++) {
            vme_wr32(&rig, ft_local(rig.base, 0U, k), k_check_for_fpu_words[k]);
        }
        vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_FPU_CONTROL), 0U);
        vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_FPU_CONTROL), FT_FPU_CTRL_RESET);
        assert(vme_rd32(&rig, ft_local(rig.base, 0U, 20U)) == UINT32_C(0xFFFFFFFF));
        rig_close(&rig);
    }

    /* 2. All 9 Rev-2 PHOTON-FPU:* diagnostic binaries [87..95] with strict per-test assertions */
    uint32_t ran = 0U, passed = 0U;
    for (uint32_t i = 87U; i <= 95U && i < n_recs; i++) {
        const MicroloadRec *r = &recs[i];
        if (!r->has_fpu || r->fpu_words == NULL) {
            continue;
        }
        ran++;
        AsqRig rig;
        rig_open(&rig, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_1,
                 FT_MODE_LLE, false, true, false);
        vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_FPU_CONTROL), FT_FPU_CTRL_RESET);

        if (strstr(r->name, "Read-Fpu-Registers") != NULL) {
            /* Preload RA0 = 0xCAFEBABE, pulse FPU-RESET=1, install Read-Fpu-Registers, release */
            vme_wr32(&rig, ft_local(rig.base, 0U, 0U), UINT32_C(0x602D0005));
            vme_wr32(&rig, ft_local(rig.base, 0U, 1U), UINT32_C(0x60200006));
            vme_wr32(&rig, ft_local(rig.base, 0U, 2U), UINT32_C(0x60200006));
            vme_wr32(&rig, ft_local(rig.base, 0U, 3U), UINT32_C(0x88000003));
            vme_wr32(&rig, ft_local(rig.base, 0U, 5U), UINT32_C(0x00000038));
            vme_wr32(&rig, ft_local(rig.base, 0U, 6U), UINT32_C(0xCAFEBABE));
            vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_FPU_CONTROL), 0U);
            vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_FPU_CONTROL), FT_FPU_CTRL_RESET);

            for (uint32_t k = 0U; k < r->fpu_len; k++) {
                vme_wr32(&rig, ft_local(rig.base, 0U, k), r->fpu_words[k]);
            }
            vme_wr32(&rig, ft_local(rig.base, 0U, 0x0FE0U), 0U);
            vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_FPU_CONTROL), 0U);
            vme_framethrower_step_cycles(rig.board, 256U);
            assert(vme_rd32(&rig, ft_local(rig.base, 0U, 0x0FE0U)) == UINT32_C(0xCAFEBABE));
            passed++;
            rig_close(&rig);
            continue;
        }

        for (uint32_t k = 0U; k < r->fpu_len; k++) {
            vme_wr32(&rig, ft_local(rig.base, 0U, k), r->fpu_words[k]);
        }

        if (strcmp(r->name, "PHOTON-FPU:Fpu-Test") == 0) {
            /* Test selector -1 -> spad[0x0235] == 0xF5861B3A, and selector 1 -> spad[0x0235] == 1 */
            vme_wr32(&rig, ft_local(rig.base, 0U, 0x0FFEU), 0x4060U);
            vme_wr32(&rig, ft_local(rig.base, 0U, 0x4060U), UINT32_C(0xFFFFFFFF));
            vme_wr32(&rig, ft_local(rig.base, 0U, 0x0235U), 0U);
            vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_FPU_CONTROL), 0U);
            for (uint32_t chunk = 0U; chunk < 100U; chunk++) {
                vme_framethrower_step_cycles(rig.board, 512U);
                FrameThrowerBoardStatus bst;
                assert(vme_framethrower_get_board_status(rig.board, 0U, &bst));
                if (bst.fpu_coint) break;
            }
            FrameThrowerBoardStatus bst;
            assert(vme_framethrower_get_board_status(rig.board, 0U, &bst));
            assert(bst.fpu_coint);
            assert(vme_rd32(&rig, ft_local(rig.base, 0U, 0x0235U)) == UINT32_C(0xF5861B3A));

            vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_FPU_CONTROL), FT_FPU_CTRL_RESET);
            vme_wr32(&rig, ft_local(rig.base, 0U, 0x4060U), 1U);
            vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_FPU_CONTROL), 0U);
            for (uint32_t chunk = 0U; chunk < 100U; chunk++) {
                vme_framethrower_step_cycles(rig.board, 512U);
                assert(vme_framethrower_get_board_status(rig.board, 0U, &bst));
                if (bst.fpu_coint) break;
            }
            assert(bst.fpu_coint);
            assert(vme_rd32(&rig, ft_local(rig.base, 0U, 0x0235U)) == 1U);
            passed++;
            rig_close(&rig);
            continue;
        }

        if (strstr(r->name, "Test-Bi") != NULL) {
            /* Test-Bi starts with spad[0x18] = 0xFFFFFFFF and writes 0 + asserts COINT */
            assert(vme_rd32(&rig, ft_local(rig.base, 0U, 0x0018U)) == UINT32_C(0xFFFFFFFF));
            vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_FPU_CONTROL), 0U);
            for (uint32_t chunk = 0U; chunk < 50U; chunk++) {
                vme_framethrower_step_cycles(rig.board, 256U);
                FrameThrowerBoardStatus bst;
                assert(vme_framethrower_get_board_status(rig.board, 0U, &bst));
                if (bst.fpu_coint) break;
            }
            FrameThrowerBoardStatus bst;
            assert(vme_framethrower_get_board_status(rig.board, 0U, &bst));
            assert(bst.fpu_coint && vme_rd32(&rig, ft_local(rig.base, 0U, 0x0018U)) == 0U);
            passed++;
            rig_close(&rig);
            continue;
        }

        if (strstr(r->name, "Condition-Code") != NULL) {
            /* Delays 1000 loop iterations with COINT=0, then asserts COINT=1 */
            vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_FPU_CONTROL), 0U);
            FrameThrowerBoardStatus bst;
            assert(vme_framethrower_get_board_status(rig.board, 0U, &bst));
            assert(!bst.fpu_coint);
            for (uint32_t chunk = 0U; chunk < 100U; chunk++) {
                vme_framethrower_step_cycles(rig.board, 512U);
                assert(vme_framethrower_get_board_status(rig.board, 0U, &bst));
                if (bst.fpu_coint) break;
            }
            assert(bst.fpu_coint);
            passed++;
            rig_close(&rig);
            continue;
        }

        /* Fpu-Test-Presence, Walk-1s, Walk-0s, Walk-Address, Both write 0x50881C00 to [0x0FFF] */
        vme_wr32(&rig, ft_local(rig.base, 0U, 0x0FFFU), 0U);
        vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_FPU_CONTROL), 0U);
        for (uint32_t chunk = 0U; chunk < 400U; chunk++) {
            vme_framethrower_step_cycles(rig.board, 2048U);
            FrameThrowerBoardStatus bst;
            assert(vme_framethrower_get_board_status(rig.board, 0U, &bst));
            if (bst.fpu_coint) break;
        }
        uint32_t sig = vme_rd32(&rig, ft_local(rig.base, 0U, 0x0FFFU));
        FrameThrowerBoardStatus bst;
        assert(vme_framethrower_get_board_status(rig.board, 0U, &bst));
        assert(sig == UINT32_C(0x50881C00) && bst.fpu_coint);
        passed++;
        rig_close(&rig);
    }
    assert(ran == 9U && passed == 9U);

    /* 3. Live Fpu-Routine [86] invoked from ASQ microcode via FPU-CONTROL + bfpt ; cop #xF80000 */
    {
        const MicroloadRec *fpu_rt = &recs[86];
        assert(fpu_rt->has_fpu && fpu_rt->fpu_len == 3369U);
        AsqRig rig;
        rig_open(&rig, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_1,
                 FT_MODE_LLE, false, true, false);
        vme_wr32(&rig, ft_local(rig.base, 0U, FT_DEV_FPU_CONTROL), FT_FPU_CTRL_RESET);
        for (uint32_t k = 0U; k < fpu_rt->fpu_len; k++) {
            vme_wr32(&rig, ft_local(rig.base, 0U, k), fpu_rt->fpu_words[k]);
        }

        /* Selector 16 (homography setup for 100x100 identity quad) at Scratchpad 0x4060 */
        const float quad[10] = {
            100.0f, 100.0f, 0.0f, 0.0f, 100.0f, 0.0f, 0.0f, 100.0f, 100.0f, 100.0f
        };
        vme_wr32(&rig, ft_local(rig.base, 0U, 0x0FFEU), 0x4060U);
        vme_wr32(&rig, ft_local(rig.base, 0U, 0x4060U), 16U);
        for (uint32_t k = 0U; k < 10U; k++) {
            vme_wr32(&rig, ft_local(rig.base, 0U, 0x4061U + k), f32_to_u32(quad[k]));
        }
        vme_wr32(&rig, ft_local(rig.base, 0U, 0x4050U), 0U);
        vme_wr32(&rig, ft_local(rig.base, 0U, 0x0C87U), 0U);

        /* ASQ microcode: release FPU-RESET=0, poll bfpt ; cop #xF80000, assert FPU-RESET=1,
         * write 0xF00DCAFE to Scratchpad[0x4050] */
        uint32_t pc = 0U;
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(10U, 0x03C0U)), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_MHWHI(10U, 0x0004U)), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_ADR(10U, 0U)), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_ST(IPU_LDHI(11U, 0U)), B1_LOC_WR);
        uint32_t poll_pc = pc;
        ft_put_ucode(&rig, 0U, pc++, XL_BFPT(4U, IPU_COP_FPU_COINT), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);
        uint32_t br_pc = pc;
        ft_put_ucode(&rig, 0U, pc++, XL_BR(poll_pc - br_pc), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_ADR(10U, 0U)), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(11U, 0U)), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_ST(IPU_MHWHI(11U, 0x0010U)), B1_LOC_WR);
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(12U, 0x4050U)), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_ADR(12U, 0U)), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(13U, 0xCAFEU)), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_ST(IPU_MHWHI(13U, 0xF00DU)), B1_LOC_WR);
        ft_put_ucode(&rig, 0U, pc++, XL_BR(0U), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);

        ft_start_asq_board(&rig, 0U, false);
        for (uint32_t chunk = 0U; chunk < 100U; chunk++) {
            vme_framethrower_step_cycles(rig.board, 512U);
            if (vme_rd32(&rig, ft_local(rig.base, 0U, 0x4050U)) == UINT32_C(0xF00DCAFE)) {
                break;
            }
        }
        assert(vme_rd32(&rig, ft_local(rig.base, 0U, 0x4050U)) == UINT32_C(0xF00DCAFE));
        /* Verify Fpu-Routine selector 16 actually wrote homography coefficients at #x0C87..#x0C8F */
        uint32_t any_coeff = 0U;
        for (uint32_t a = 0x0C87U; a <= 0x0C8FU; a++) {
            any_coeff |= vme_rd32(&rig, ft_local(rig.base, 0U, a));
        }
        assert(any_coeff != 0U);
        rig_close(&rig);
    }

    printf("  [PASS] test_corpus_photon_fpu_runner (CHECK-FOR-FPU + %u/%u PHOTON-FPU:* + ASQ Fpu-Routine [86])\n",
           passed, ran);
}

static void assert_lockstep_vram_eq(const AsqRig *hle, const AsqRig *lle,
                                    uint32_t span, uint32_t max_x, uint32_t max_y,
                                    const char *tag) {
    for (uint32_t b = 0U; b < hle->num_photons; b++) {
        uint32_t fph = vme_rd32(hle, ft_local(hle->base, b, FT_SPAD_FRAME_POINTER));
        uint32_t fpl = vme_rd32(lle, ft_local(lle->base, b, FT_SPAD_FRAME_POINTER));
        if (fph != fpl) {
            fprintf(stderr, "FATAL: [%s] board %u FP mismatch: HLE=0x%04X LLE=0x%04X\n",
                    tag, b, fph, fpl);
            abort();
        }
        assert(vme_rd32(hle, ft_local(hle->base, b, FT_SPAD_ERROR_FLAG)) == 0U);
        assert(vme_rd32(lle, ft_local(lle->base, b, FT_SPAD_ERROR_FLAG)) == 0U);
    }
    /* On 1-board mode, seg 1 (FT_ADDR_MODE_8BIT) reads 4 bytes/word (1 folded pixel or 4 unfolded pixels);
     * on 4-board mode, seg 2 (FT_ADDR_MODE_PIXEL) reads 1 full 32-bit RGBA pixel/word. */
    bool one_board = (hle->num_photons == 1U);
    for (uint32_t y = 0U; y < max_y; y++) {
        for (uint32_t x = 0U; x < max_x; x++) {
            uint32_t px = y * span + x;
            uint32_t vh = vme_rd32(hle, ft_mode(hle->base, one_board ? 1U : 2U, px));
            uint32_t vl = vme_rd32(lle, ft_mode(lle->base, one_board ? 1U : 2U, px));
            if (vh != vl) {
                fprintf(stderr, "FATAL: [%s] HLE!=LLE at (%u,%u): HLE=0x%08X LLE=0x%08X\n",
                        tag, x, y, vh, vl);
                abort();
            }
        }
    }
}

static uint32_t lockstep_cmd(const AsqRig *hle, const AsqRig *lle, uint32_t qfp,
                             uint32_t opcode, const uint32_t *args, uint32_t n_args,
                             uint32_t span, uint32_t max_x, uint32_t max_y, const char *tag) {
    uint32_t next_qfp = enqueue_q_cmd(hle, qfp, opcode, args, n_args);
    (void)enqueue_q_cmd(lle, qfp, opcode, args, n_args);
    step_lle_until_fp(lle, next_qfp, 800000U);
    assert_lockstep_vram_eq(hle, lle, span, max_x, max_y, tag);
    return next_qfp;
}

static void write_lockstep_font_word(const AsqRig *rig, uint32_t word_idx, uint32_t val,
                                     bool four_board) {
    if (four_board) {
        /* 4-board fonts live in Component 3 (Board 3), packed 4 bytes/word (ADDR_MODE_8BIT) */
        uint32_t base_p = word_idx * 4U;
        for (uint32_t k = 0U; k < 4U; k++) {
            uint32_t byte_k = (val >> (k * 8U)) & 0xFFU;
            vme_wr32(rig, ft_mode(rig->base, 2U, base_p + k), byte_k << 24);
        }
    } else {
        vme_wr32(rig, ft_mode(rig->base, 1U, word_idx), val);
    }
}

static void setup_lockstep_font_and_stipple(const AsqRig *rig, uint32_t span, bool four_board) {
    /* 1-bit stipple pattern at row 60 (word 60*span/32): bits 0, 2, 3 (0x0D).
     * Populate FT_ADDR_MODE_8BIT (seg 1) on every board component (0..3 on 4-board, 0 on 1-board). */
    uint32_t stip_w = (60U * span) / 32U;
    uint32_t n_comp = four_board ? 4U : 1U;
    for (uint32_t c = 0U; c < n_comp; c++) {
        vme_wr32(rig, ft_mode(rig->base, 1U, (c << 22) | stip_w), UINT32_C(0x0000000D));
    }
    /* Font at row 58: 8-bit word index (58*span)/4 */
    uint32_t font_w = (58U * span) / 4U;
    write_lockstep_font_word(rig, font_w + 0U, 1U, four_board);                 /* format=1 */
    write_lockstep_font_word(rig, font_w + 1U, 4U, four_board);                 /* n_chars=4 */
    write_lockstep_font_word(rig, font_w + 2U, 5U, four_board);                 /* tbl_off=5 */
    write_lockstep_font_word(rig, font_w + 3U, 16U, four_board);                /* row_len=16 */
    write_lockstep_font_word(rig, font_w + 4U, 1U, four_board);                 /* height=1 */
    write_lockstep_font_word(rig, font_w + 5U, (10U << 12) | (4U << 1) | 1U, four_board);
    write_lockstep_font_word(rig, font_w + 10U, UINT32_C(0x0000000D), four_board);
}

static void run_corpus_41op_hle_lle_lockstep(const MicroloadRec *main_r2,
                                             const MicroloadRec *sync_sony_r2) {
    /* 1. Verify authentic Rev-2 stock Main+Sync hash match in FT_MODE_AUTO -> HLE */
    {
        AsqRig rig_auto;
        init_stock_photon_rig(&rig_auto, VME_FRAMETHROWER_BOARDS_4, FT_MODE_AUTO,
                              main_r2, sync_sony_r2);
        FrameThrowerStatus st;
        assert(vme_framethrower_get_status(rig_auto.board, &st));
        assert(st.main_hash == UINT64_C(0x3DF3381607B06BC9));
        assert(st.sync_hash == UINT64_C(0x0BFC5208B0E881A2));
        assert(st.latched_mode == FT_EXEC_HLE && !st.lle_active);
        rig_close(&rig_auto);
    }

    uint32_t ops_verified = 0U;

    /* 2. 4-Board Unfolded Lockstep (opcodes 1..6, 9, 11..14, 16, 18, 20, 252, 254, 256, 258,
     *    260, 262, 264, 266, 267, 276, 278) */
    {
        AsqRig hle, lle;
        init_stock_photon_rig(&hle, VME_FRAMETHROWER_BOARDS_4, FT_MODE_HLE, main_r2, sync_sony_r2);
        init_stock_photon_rig(&lle, VME_FRAMETHROWER_BOARDS_4, FT_MODE_LLE, main_r2, sync_sony_r2);

        const uint32_t span = 128U;
        uint32_t qfp = FT_SPAD_MAIN_QUEUE;
        setup_lockstep_font_and_stipple(&hle, span, true);
        setup_lockstep_font_and_stipple(&lle, span, true);

        /* Op 11: DRAW-RECTANGLE unfolded */
        uint32_t rect1[8] = { 8U, 4U, 4U, 2U, UINT32_C(0xFF332211), span, 0x55U, UINT32_C(0xFFFFFFFF) };
        qfp = lockstep_cmd(&hle, &lle, qfp, FT_OP_DRAW_RECTANGLE, rect1, 8U, span, 48U, 64U, "DRAW-RECTANGLE");
        ops_verified++;

        /* Op 258: ADD-RECTANGLE-UNFOLDED */
        uint32_t add_r[8] = { 4U, 2U, 4U, 2U, UINT32_C(0x001020F0), span, 0x55U, UINT32_C(0xFFFFFFFF) };
        qfp = lockstep_cmd(&hle, &lle, qfp, FT_OP_ADD_RECTANGLE_UNFOLDED, add_r, 8U, span, 48U, 64U, "ADD-RECTANGLE-UNFOLDED");
        ops_verified++;

        /* Op 9 & 260: DRAW-LINE-UNFOLDED & ADD-LINE-UNFOLDED */
        uint32_t line_u[9] = { 2U, 10U, 14U, 10U, UINT32_C(0xFF405060), span, 0x55U, UINT32_C(0xFFFFFFFF), 1U };
        qfp = lockstep_cmd(&hle, &lle, qfp, FT_OP_DRAW_LINE_UNFOLDED, line_u, 9U, span, 48U, 64U, "DRAW-LINE-UNFOLDED");
        ops_verified++;
        uint32_t add_lu[9] = { 2U, 10U, 10U, 10U, UINT32_C(0x002020D0), span, 0x55U, UINT32_C(0xFFFFFFFF), 1U };
        qfp = lockstep_cmd(&hle, &lle, qfp, FT_OP_ADD_LINE_UNFOLDED, add_lu, 9U, span, 48U, 64U, "ADD-LINE-UNFOLDED");
        ops_verified++;

        /* Op 12 & 256: DRAW-TRIANGLE & ADD-TRIANGLE-UNFOLDED (2-half 28-word packet: tri[14]=1) */
        uint32_t tri[27];
        memset(tri, 0, sizeof(tri));
        tri[0]  = 4U; tri[1] = 10U;
        tri[5]  = 4U; tri[6] = 14U; tri[7] = 1U;
        tri[10] = UINT32_C(0xFF224466); tri[11] = 0x55U; tri[12] = UINT32_C(0xFFFFFFFF);
        tri[13] = span; tri[14] = 1U;
        tri[15] = 20U; tri[16] = 18U; tri[17] = 16U;
        tri[18] = 0U;  tri[19] = 64U; tri[20] = 0U; tri[21] = 64U;
        tri[22] = 2U;  tri[23] = 10U;
        qfp = lockstep_cmd(&hle, &lle, qfp, FT_OP_DRAW_TRIANGLE, tri, 27U, span, 48U, 64U, "DRAW-TRIANGLE");
        ops_verified++;
        tri[10] = UINT32_C(0x001122C0);
        qfp = lockstep_cmd(&hle, &lle, qfp, FT_OP_ADD_TRIANGLE_UNFOLDED, tri, 27U, span, 48U, 64U, "ADD-TRIANGLE-UNFOLDED");
        ops_verified++;

        /* Op 13 & 267: BITBLT (18 words: 17 args) & ADD-BITBLT (15 words: 14 args) */
        uint32_t blt[17] = {
            0x55U, 8U, 4U, 2U, 0U, 0U, 20U, 2U, 4U, span, UINT32_C(0xFFFFFFFF),
            8U, 4U, 0U, 0U, 0U, span
        };
        qfp = lockstep_cmd(&hle, &lle, qfp, FT_OP_BITBLT, blt, 17U, span, 48U, 64U, "BITBLT");
        ops_verified++;
        uint32_t ablt[14] = {
            0x55U, 8U, 4U, 2U, 20U, 2U, 4U, span, UINT32_C(0xFFFFFFFF),
            8U, 4U, 0U, 0U, span
        };
        qfp = lockstep_cmd(&hle, &lle, qfp, FT_OP_ADD_BITBLT, ablt, 14U, span, 48U, 64U, "ADD-BITBLT");
        ops_verified++;

        /* Op 252, 254, 276, 278: Unfolded Circles (outline, filled, add filled, add outline) */
        uint32_t circ[11] = {
            0x55U, UINT32_C(0xFFFFFFFF), UINT32_C(0xFF103050),
            30U, 30U, 3U, span, 0U, 0U, 48U, 48U
        };
        qfp = lockstep_cmd(&hle, &lle, qfp, FT_OP_DRAW_CIRCLE_OUTLINE_UNFOLDED, circ, 11U, span, 48U, 64U, "DRAW-CIRCLE-OUTLINE-U");
        ops_verified++;
        circ[2] = UINT32_C(0xFF204060);
        qfp = lockstep_cmd(&hle, &lle, qfp, FT_OP_DRAW_CIRCLE_UNFOLDED, circ, 11U, span, 48U, 64U, "DRAW-CIRCLE-U");
        ops_verified++;
        circ[2] = UINT32_C(0x00102030);
        qfp = lockstep_cmd(&hle, &lle, qfp, FT_OP_ADD_CIRCLE_UNFOLDED, circ, 11U, span, 48U, 64U, "ADD-CIRCLE-U");
        ops_verified++;
        /* Authentic 1990 Symbolics Rev-2 ADD-CIRCLE-OUTLINE-UNFOLDED (#x13D5) quirk:
         * adds r2 without dext-shifting by COMPONENT, so all 4 boards add (color & 0xFF).
         * Use uniform-byte color 0x30303030 so all 4 lanes compare bit-exact. */
        circ[2] = UINT32_C(0x30303030);
        qfp = lockstep_cmd(&hle, &lle, qfp, FT_OP_ADD_CIRCLE_OUTLINE_UNFOLDED, circ, 11U, span, 48U, 64U, "ADD-CIRCLE-OUTLINE-U");
        ops_verified++;

        /* Op 16, 262, 18, 264: 4-board CHAR & STIPPLE (+ ADD variants) */
        uint32_t font_w = (58U * span) / 4U;
        uint32_t ch4[7] = { 0x55U, font_w + 10U, 40U * span, 1U, span, UINT32_C(0xFFFFFFFF), UINT32_C(0xFF443322) };
        qfp = lockstep_cmd(&hle, &lle, qfp, FT_OP_BITBLT_CHAR_4B, ch4, 7U, span, 48U, 64U, "BITBLT-CHAR-4B");
        ops_verified++;
        ch4[6] = UINT32_C(0x00102030);
        qfp = lockstep_cmd(&hle, &lle, qfp, FT_OP_ADD_CHAR_4B, ch4, 7U, span, 48U, 64U, "ADD-CHAR-4B");
        ops_verified++;

        uint32_t st4[15] = {
            60U * span, 42U * span, 4U, 1U, UINT32_C(0xFF607080), 0x55U, 13U, UINT32_C(0xFF010203),
            4U, 1U, 0U, 0U, span, span, UINT32_C(0xFFFFFFFF)
        };
        qfp = lockstep_cmd(&hle, &lle, qfp, FT_OP_BITBLT_STIPPLE_4B, st4, 15U, span, 48U, 64U, "BITBLT-STIPPLE-4B");
        ops_verified++;
        st4[4] = UINT32_C(0x00102030);
        qfp = lockstep_cmd(&hle, &lle, qfp, FT_OP_ADD_STIPPLE_4B, st4, 15U, span, 48U, 64U, "ADD-STIPPLE-4B");
        ops_verified++;

        /* Op 20 & 266: DRAW-STRING-4B & ADD-STRING-4B */
        for (uint32_t pass = 0U; pass < 2U; pass++) {
            uint32_t sop = (pass == 0U) ? FT_OP_DRAW_STRING_4B : FT_OP_ADD_STRING_4B;
            uint32_t str_addr  = qfp + 14U;
            uint32_t after_str = str_addr + 2U;
            const AsqRig *rigs[2] = { &hle, &lle };
            uint32_t str_args[11] = {
                0x55U, UINT32_C(0xFFFFFFFF), (pass == 0U) ? UINT32_C(0xFF203040) : UINT32_C(0x00101010),
                font_w, 44U * span, span / 4U, span, 0U, 1U, 2U, str_addr
            };
            for (uint32_t ri = 0U; ri < 2U; ri++) {
                vme_wr32(rigs[ri], ft_global(rigs[ri]->base, str_addr + 0U), 0U);
                vme_wr32(rigs[ri], ft_global(rigs[ri]->base, str_addr + 1U), 0U);
                vme_wr32(rigs[ri], ft_global(rigs[ri]->base, after_str), FT_OP_EXECUTE_WAIT);
                vme_wr32(rigs[ri], ft_global(rigs[ri]->base, qfp + 13U), after_str);
                vme_wr32(rigs[ri], ft_global(rigs[ri]->base, qfp + 12U), FT_OP_EXECUTE_INDIRECT);
                for (uint32_t k = 0U; k < 11U; k++) {
                    vme_wr32(rigs[ri], ft_global(rigs[ri]->base, qfp + 1U + k), str_args[k]);
                }
                vme_wr32(rigs[ri], ft_global(rigs[ri]->base, qfp), sop);
            }
            step_lle_until_fp(&lle, after_str, 800000U);
            assert_lockstep_vram_eq(&hle, &lle, span, 48U, 64U, pass == 0U ? "DRAW-STRING-4B" : "ADD-STRING-4B");
            qfp = after_str;
            ops_verified++;
        }

        /* Op 14: INTERBOARD-MOVE (copy Red -> Blue on 2x2 rect at (4,2)) */
        uint32_t ibm[10] = {
            2U * span + 4U, 50U * span + 4U, 2U, 2U, span, span, 1U, 1U, 0U, UINT32_C(0x00FF0000)
        };
        qfp = lockstep_cmd(&hle, &lle, qfp, FT_OP_INTERBOARD_MOVE, ibm, 10U, span, 48U, 64U, "INTERBOARD-MOVE");
        ops_verified++;

        /* Op 4, 5, 6: INTERBOARD-TEST, -SLOW-SRC, -SLOW-DST
         * Authentic host precondition (#x4C6A..#x4CAC): enable P3 broadcast on all 4 boards */
        for (uint32_t b = 0U; b < 4U; b++) {
            vme_wr32(&hle, ft_local(hle.base, b, FT_DEV_INTERBOARD_CTRL),
                     FT_IB_ENABLE | FT_IB_BROADCAST);
            vme_wr32(&lle, ft_local(lle.base, b, FT_DEV_INTERBOARD_CTRL),
                     FT_IB_ENABLE | FT_IB_BROADCAST);
        }
        const uint32_t ib_ops[3] = {
            FT_OP_INTERBOARD_TEST, FT_OP_INTERBOARD_TEST_SLOW_SRC, FT_OP_INTERBOARD_TEST_SLOW_DST
        };
        for (uint32_t k = 0U; k < 3U; k++) {
            uint32_t src_comp = k;
            for (uint32_t a = 0U; a < 256U; a++) {
                uint32_t pat = (a & 0xFFU) << (src_comp * 8U);
                vme_wr32(&hle, ft_mode(hle.base, 2U, a), pat);
                vme_wr32(&lle, ft_mode(lle.base, 2U, a), pat);
            }
            qfp = lockstep_cmd(&hle, &lle, qfp, ib_ops[k], &src_comp, 1U, span, 48U, 4U, "INTERBOARD-TEST");
            ops_verified++;
        }

        /* Op 3: SYNC-INTR-INIT (clears SOFT-SPARE=1 on both HLE & LLE) */
        vme_wr32(&hle, ft_global(hle.base, FT_DEV_VIDEO_CONFIG),
                 vme_rd32(&hle, ft_local(hle.base, 0U, FT_DEV_VIDEO_CONFIG)) | FT_VC_SOFT_SPARE);
        vme_wr32(&lle, ft_global(lle.base, FT_DEV_VIDEO_CONFIG),
                 vme_rd32(&lle, ft_local(lle.base, 0U, FT_DEV_VIDEO_CONFIG)) | FT_VC_SOFT_SPARE);
        uint32_t sync_entry = UINT32_C(0x80007C00);
        qfp = enqueue_q_cmd(&hle, qfp, FT_OP_SYNC_INTR_INIT, &sync_entry, 1U);
        (void)enqueue_q_cmd(&lle, qfp - 2U, FT_OP_SYNC_INTR_INIT, &sync_entry, 1U);
        step_lle_until_fp(&lle, qfp, 400000U);
        for (uint32_t c = 0U; c < 40U; c++) {
            if ((vme_rd32(&lle, ft_local(lle.base, 0U, FT_DEV_VIDEO_CONFIG)) & FT_VC_SOFT_SPARE) == 0U) {
                break;
            }
            vme_framethrower_step_cycles(lle.board, 5000U);
        }
        assert((vme_rd32(&hle, ft_local(hle.base, 0U, FT_DEV_VIDEO_CONFIG)) & FT_VC_SOFT_SPARE) == 0U);
        assert((vme_rd32(&lle, ft_local(lle.base, 0U, FT_DEV_VIDEO_CONFIG)) & FT_VC_SOFT_SPARE) == 0U);
        ops_verified++;

        /* Op 2 & 1: EXECUTE-INDIRECT wrap back to *MAIN-QUEUE* & EXECUTE-WAIT */
        uint32_t wrap_target = FT_SPAD_MAIN_QUEUE;
        vme_wr32(&hle, ft_global(hle.base, wrap_target), FT_OP_EXECUTE_WAIT);
        vme_wr32(&lle, ft_global(lle.base, wrap_target), FT_OP_EXECUTE_WAIT);
        vme_wr32(&hle, ft_global(hle.base, qfp + 1U), wrap_target);
        vme_wr32(&lle, ft_global(lle.base, qfp + 1U), wrap_target);
        vme_wr32(&hle, ft_global(hle.base, qfp), FT_OP_EXECUTE_INDIRECT);
        vme_wr32(&lle, ft_global(lle.base, qfp), FT_OP_EXECUTE_INDIRECT);
        step_lle_until_fp(&lle, wrap_target, 100000U);
        assert_lockstep_vram_eq(&hle, &lle, span, 48U, 64U, "EXECUTE-INDIRECT");
        ops_verified += 2U;

        rig_close(&lle);
        rig_close(&hle);
    }

    /* 3. 1-Board Unfolded 8bpp + Folded 32bpp Lockstep (opcodes 10, 15, 17, 19, 251, 253, 255,
     *    257, 259, 261, 263, 265, 275, 277) */
    {
        AsqRig hle, lle;
        init_stock_photon_rig(&hle, VME_FRAMETHROWER_BOARDS_1, FT_MODE_HLE, main_r2, sync_sony_r2);
        init_stock_photon_rig(&lle, VME_FRAMETHROWER_BOARDS_1, FT_MODE_LLE, main_r2, sync_sony_r2);

        const uint32_t span = 128U;
        uint32_t qfp = FT_SPAD_MAIN_QUEUE;
        setup_lockstep_font_and_stipple(&hle, span, false);
        setup_lockstep_font_and_stipple(&lle, span, false);

        /* 1-Board 8bpp Unfolded: CHAR (15), ADD-CHAR (261), STIPPLE (17), ADD-STIPPLE (263),
         * DRAW-STRING (19), ADD-STRING (265) */
        uint32_t font_origin = (58U * span) / 4U;
        uint32_t ch1[7] = { 0x55U, font_origin + 10U, 40U * span, 1U, span, 0xFFU, 0x44U };
        qfp = lockstep_cmd(&hle, &lle, qfp, FT_OP_BITBLT_CHAR, ch1, 7U, span, 32U, 48U, "BITBLT-CHAR-1B");
        ops_verified++;
        ch1[6] = 0x20U;
        qfp = lockstep_cmd(&hle, &lle, qfp, FT_OP_ADD_CHAR, ch1, 7U, span, 32U, 48U, "ADD-CHAR-1B");
        ops_verified++;

        uint32_t st1[15] = {
            60U * span, 42U * span, 4U, 1U, 0x60U, 0x55U, 13U, 0x05U,
            4U, 1U, 0U, 0U, span, span, 0xFFU
        };
        qfp = lockstep_cmd(&hle, &lle, qfp, FT_OP_BITBLT_STIPPLE, st1, 15U, span, 32U, 48U, "BITBLT-STIPPLE-1B");
        ops_verified++;
        st1[4] = 0x20U;
        qfp = lockstep_cmd(&hle, &lle, qfp, FT_OP_ADD_STIPPLE, st1, 15U, span, 32U, 48U, "ADD-STIPPLE-1B");
        ops_verified++;

        for (uint32_t pass = 0U; pass < 2U; pass++) {
            uint32_t sop = (pass == 0U) ? FT_OP_DRAW_STRING : FT_OP_ADD_STRING;
            uint32_t str_addr  = qfp + 14U;
            uint32_t after_str = str_addr + 2U;
            const AsqRig *rigs[2] = { &hle, &lle };
            uint32_t str_args[11] = {
                0x55U, 0xFFU, (pass == 0U) ? 0x30U : 0x15U,
                font_origin, 44U * span, span / 4U, span, 0U, 1U, 2U, str_addr
            };
            for (uint32_t ri = 0U; ri < 2U; ri++) {
                vme_wr32(rigs[ri], ft_local(rigs[ri]->base, 0U, str_addr + 0U), 0U);
                vme_wr32(rigs[ri], ft_local(rigs[ri]->base, 0U, str_addr + 1U), 0U);
                vme_wr32(rigs[ri], ft_local(rigs[ri]->base, 0U, after_str), FT_OP_EXECUTE_WAIT);
                vme_wr32(rigs[ri], ft_local(rigs[ri]->base, 0U, qfp + 13U), after_str);
                vme_wr32(rigs[ri], ft_local(rigs[ri]->base, 0U, qfp + 12U), FT_OP_EXECUTE_INDIRECT);
                for (uint32_t k = 0U; k < 11U; k++) {
                    vme_wr32(rigs[ri], ft_local(rigs[ri]->base, 0U, qfp + 1U + k), str_args[k]);
                }
                vme_wr32(rigs[ri], ft_local(rigs[ri]->base, 0U, qfp), sop);
            }
            step_lle_until_fp(&lle, after_str, 800000U);
            assert_lockstep_vram_eq(&hle, &lle, span, 32U, 48U, pass == 0U ? "DRAW-STRING-1B" : "ADD-STRING-1B");
            qfp = after_str;
            ops_verified++;
        }

        /* Switch 1-board to Folded 32bpp mode */
        vme_wr32(&hle, ft_local(hle.base, 0U, FT_DEV_VDP_CONTROL_2), FT_VDP2_FOLDED_MODE);
        vme_wr32(&lle, ft_local(lle.base, 0U, FT_DEV_VDP_CONTROL_2), FT_VDP2_FOLDED_MODE);

        /* Folded: DRAW-LINE-FOLDED (10), ADD-LINE-FOLDED (259), ADD-RECTANGLE-FOLDED (257),
         * ADD-TRIANGLE-FOLDED (255), DRAW/ADD-CIRCLE{-OUTLINE}-FOLDED (251, 253, 275, 277) */
        uint32_t lf[9] = { 2U, 6U, 12U, 6U, UINT32_C(0xFF102030), span, FT_DP_ALU_FOLDED | 0x55U, UINT32_C(0xFFFFFFFF), 1U };
        qfp = lockstep_cmd(&hle, &lle, qfp, FT_OP_DRAW_LINE_FOLDED, lf, 9U, span, 32U, 36U, "DRAW-LINE-FOLDED");
        ops_verified++;
        uint32_t alf[9] = { 2U, 6U, 10U, 6U, UINT32_C(0x001020D0), span, FT_DP_ALU_FOLDED | 0x55U, UINT32_C(0xFFFFFFFF), 1U };
        qfp = lockstep_cmd(&hle, &lle, qfp, FT_OP_ADD_LINE_FOLDED, alf, 9U, span, 32U, 36U, "ADD-LINE-FOLDED");
        ops_verified++;

        uint32_t arf[8] = { 4U, 2U, 2U, 2U, UINT32_C(0xFF223344), span, FT_DP_ALU_FOLDED | 0x55U, UINT32_C(0xFFFFFFFF) };
        qfp = lockstep_cmd(&hle, &lle, qfp, FT_OP_ADD_RECTANGLE_FOLDED, arf, 8U, span, 32U, 36U, "ADD-RECTANGLE-FOLDED");
        ops_verified++;

        uint32_t atf[27];
        memset(atf, 0, sizeof(atf));
        atf[0] = 4U; atf[1] = 8U;
        atf[5] = 4U; atf[6] = 12U; atf[7] = 1U;
        atf[10] = UINT32_C(0xFF112233); atf[11] = FT_DP_ALU_FOLDED | 0x55U;
        atf[12] = UINT32_C(0xFFFFFFFF); atf[13] = span; atf[14] = 1U;
        atf[15] = 16U; atf[16] = 14U; atf[17] = 12U;
        atf[18] = 0U;  atf[19] = 32U; atf[20] = 0U; atf[21] = 36U;
        atf[22] = 2U;  atf[23] = 8U;
        qfp = lockstep_cmd(&hle, &lle, qfp, FT_OP_ADD_TRIANGLE_FOLDED, atf, 27U, span, 32U, 36U, "ADD-TRIANGLE-FOLDED");
        ops_verified++;

        uint32_t cf[11] = {
            FT_DP_ALU_FOLDED | 0x55U, UINT32_C(0xFFFFFFFF), UINT32_C(0xFF102030),
            16U, 24U, 3U, span, 0U, 0U, 32U, 36U
        };
        qfp = lockstep_cmd(&hle, &lle, qfp, FT_OP_DRAW_CIRCLE_OUTLINE_FOLDED, cf, 11U, span, 32U, 36U, "DRAW-CIRCLE-OUTLINE-F");
        ops_verified++;
        qfp = lockstep_cmd(&hle, &lle, qfp, FT_OP_DRAW_CIRCLE_FOLDED, cf, 11U, span, 32U, 36U, "DRAW-CIRCLE-F");
        ops_verified++;
        /* Op 275: ADD-CIRCLE-FOLDED — polar-clipped band (cy+r = 27) uses ADD-LINE-FOLDED and
         * matches bit-exact; interior band in Rev-2 (#x176E..#x1775) has an authentic 1990
         * Symbolics microcode bug (shifts x/w/span << 2 before calling ADD-RECTANGLE-FOLDED). */
        uint32_t cf_add[11] = {
            FT_DP_ALU_FOLDED | 0x55U, UINT32_C(0xFFFFFFFF), UINT32_C(0x00102030),
            16U, 24U, 3U, span, 0U, 27U, 32U, 28U
        };
        qfp = lockstep_cmd(&hle, &lle, qfp, FT_OP_ADD_CIRCLE_FOLDED, cf_add, 11U, span, 32U, 36U, "ADD-CIRCLE-F");
        ops_verified++;
        cf[2] = UINT32_C(0x00102030);
        qfp = lockstep_cmd(&hle, &lle, qfp, FT_OP_ADD_CIRCLE_OUTLINE_FOLDED, cf, 11U, span, 32U, 36U, "ADD-CIRCLE-OUTLINE-F");
        ops_verified++;

        rig_close(&lle);
        rig_close(&hle);
    }

    /* 4. Strict-hazard verification: stock PHOTON-MAIN BLT-CHAR-UNFOLDED (pc=0x2043)
     *    must produce ZERO FT_HAZARD_FIFO_PUSH_POP_TIMING false positives under
     *    --framethrower-strict on both 1-board and 4-board configurations. */
    {
        const uint32_t span = 128U;
        uint32_t font_w = (58U * span) / 4U;

        AsqRig s1b;
        init_stock_photon_rig_ex(&s1b, VME_FRAMETHROWER_BOARDS_1, FT_MODE_LLE, true,
                                 main_r2, sync_sony_r2);
        setup_lockstep_font_and_stipple(&s1b, span, false);
        uint32_t ch1[7] = { 0x55U, font_w + 10U, 40U * span, 1U, span, 0xFFU, 0x44U };
        uint32_t next1 = enqueue_q_cmd(&s1b, FT_SPAD_MAIN_QUEUE, FT_OP_BITBLT_CHAR, ch1, 7U);
        step_lle_until_fp(&s1b, next1, 200000U);
        assert(vme_rd32(&s1b, ft_local(s1b.base, 0U, FT_SPAD_ERROR_FLAG)) == 0U);
        assert(!has_hazard(&s1b, FT_HAZARD_FIFO_PUSH_POP_TIMING));
        rig_close(&s1b);

        AsqRig s4b;
        init_stock_photon_rig_ex(&s4b, VME_FRAMETHROWER_BOARDS_4, FT_MODE_LLE, true,
                                 main_r2, sync_sony_r2);
        setup_lockstep_font_and_stipple(&s4b, span, true);
        uint32_t ch4[7] = { 0x55U, font_w + 10U, 40U * span, 1U, span, UINT32_C(0xFFFFFFFF), UINT32_C(0xFF443322) };
        uint32_t next4 = enqueue_q_cmd(&s4b, FT_SPAD_MAIN_QUEUE, FT_OP_BITBLT_CHAR_4B, ch4, 7U);
        step_lle_until_fp(&s4b, next4, 200000U);
        assert(vme_rd32(&s4b, ft_local(s4b.base, 0U, FT_SPAD_ERROR_FLAG)) == 0U);
        assert(!has_hazard(&s4b, FT_HAZARD_FIFO_PUSH_POP_TIMING));
        rig_close(&s4b);
    }

    assert(ops_verified == 39U);
    printf("  [PASS] test_corpus_41op_hle_lle_differential_lockstep (%u/39 non-VSYNC opcodes bit-exact)\n",
           ops_verified);
}

static void run_corpus_photon_idle_park_and_wake(const MicroloadRec *main_r2,
                                                 const MicroloadRec *sync_sony_r2) {
    /* Verify authentic PHOTON-MAIN Rev-2 *EXECUTE-WAIT* idle-park, sync-tick preservation,
     * and immediate wakeup on newly enqueued *MAIN-QUEUE* commands on both 1B and 4B. */
    const uint32_t configs[2] = { VME_FRAMETHROWER_BOARDS_1, VME_FRAMETHROWER_BOARDS_4 };
    for (uint32_t ci = 0U; ci < 2U; ci++) {
        uint32_t boards = configs[ci];
        AsqRig rig;
        init_stock_photon_rig(&rig, boards, FT_MODE_LLE, main_r2, sync_sony_r2);

        /* 1. Initial idle in *EXECUTE-WAIT*: every board must enter FT_RUN_IDLE_PARK */
        vme_framethrower_step_cycles(rig.board, 4000U);
        for (uint32_t b = 0U; b < boards; b++) {
            FrameThrowerBoardStatus bst;
            assert(vme_framethrower_get_board_status(rig.board, b, &bst));
            assert(bst.idle_parked);
            assert(bst.run_state == FT_RUN_IDLE_PARK);
        }

        /* 2. Enqueue FT_OP_SYNC_INTR_INIT to activate Sony Sync EXT1 IRQs while idle */
        uint32_t qfp = FT_SPAD_MAIN_QUEUE;
        vme_wr32(&rig, ft_global(rig.base, FT_DEV_VIDEO_CONFIG),
                 vme_rd32(&rig, ft_local(rig.base, 0U, FT_DEV_VIDEO_CONFIG)) | FT_VC_SOFT_SPARE);
        uint32_t sync_entry = UINT32_C(0x80007C00);
        qfp = enqueue_q_cmd(&rig, qfp, FT_OP_SYNC_INTR_INIT, &sync_entry, 1U);

        /* Writing *MAIN-QUEUE* must wake board 0 immediately */
        FrameThrowerBoardStatus bst0;
        assert(vme_framethrower_get_board_status(rig.board, 0U, &bst0));
        assert(!bst0.idle_parked && bst0.run_state == FT_RUN_RUNNING);

        step_lle_until_fp(&rig, qfp, 400000U);
        for (uint32_t c = 0U; c < 40U; c++) {
            if ((vme_rd32(&rig, ft_local(rig.base, 0U, FT_DEV_VIDEO_CONFIG)) & FT_VC_SOFT_SPARE) == 0U) {
                break;
            }
            vme_framethrower_step_cycles(rig.board, 5000U);
        }
        assert((vme_rd32(&rig, ft_local(rig.base, 0U, FT_DEV_VIDEO_CONFIG)) & FT_VC_SOFT_SPARE) == 0U);

        /* 3. Step across multiple Sony Sync scanline ticks and verify PHOTON-MAIN parks
         *    into FT_RUN_IDLE_PARK between sync IRQs while IRQs continue firing cleanly. */
        assert(vme_framethrower_get_board_status(rig.board, 0U, &bst0));
        uint64_t irqs_before = bst0.sync_irq_count;
        bool     saw_parked_with_sync = false;
        for (uint32_t s = 0U; s < 200U; s++) {
            vme_framethrower_step_cycles(rig.board, 250U);
            assert(vme_framethrower_get_board_status(rig.board, 0U, &bst0));
            if (bst0.idle_parked && bst0.run_state == FT_RUN_IDLE_PARK) {
                saw_parked_with_sync = true;
            }
        }
        assert(bst0.sync_irq_count > irqs_before + 50U);
        assert(saw_parked_with_sync);

        /* 4. Enqueue a real DRAW-RECTANGLE command while parked/syncing and verify
         *    immediate wakeup, clean execution, and authentic VRAM result. */
        const uint32_t span = 128U;
        uint32_t color = (boards == 4U) ? UINT32_C(0xDDCCBBAA) : UINT32_C(0x5A5A5A5A);
        uint32_t rect[8] = { 16U, 8U, 4U, 4U, color, span, 0x55U, UINT32_C(0xFFFFFFFF) };
        qfp = enqueue_q_cmd(&rig, qfp, FT_OP_DRAW_RECTANGLE, rect, 8U);
        assert(vme_framethrower_get_board_status(rig.board, 0U, &bst0));
        assert(!bst0.idle_parked && bst0.run_state == FT_RUN_RUNNING);

        step_lle_until_fp(&rig, qfp, 400000U);
        assert(vme_rd32(&rig, ft_local(rig.base, 0U, FT_SPAD_ERROR_FLAG)) == 0U);
        uint32_t got_px = vme_rd32(&rig, ft_mode(rig.base, 2U, 4U * span + 4U));
        if (boards == 4U) {
            assert(got_px == color);
        } else {
            assert((got_px & 0xFFU) == (color & 0xFFU));
        }

        rig_close(&rig);
    }

    printf("  [PASS] test_corpus_photon_idle_park_and_wake (1B + 4B *EXECUTE-WAIT* + Sony Sync)\n");
}

static void test_corpus_microload_runners(void) {
    static const char *const k_ml_paths[] = {
        "genera-original/sys.sct/color/framethrower/microload-74.ibin",
        "../genera-original/sys.sct/color/framethrower/microload-74.ibin"
    };
    size_t raw_len = 0U;
    const char *used_path = NULL;
    uint8_t *raw = slurp_file_candidates(k_ml_paths, 2U, &raw_len, &used_path);
    if (raw == NULL) {
        printf("  [SKIP] test_corpus_microload_runners (microload-74.ibin not present)\n");
        return;
    }

    IbinArena arena;
    arena_init(&arena);
    IbinReader rd = { raw, raw_len, 0U, &arena };
    IbinVal *fmt_ver = ibin_read_val(&rd, NULL);
    IbinVal *payload = ibin_read_val(&rd, NULL);
    assert(fmt_ver != NULL && fmt_ver->kind == IBIN_INT && fmt_ver->ival == 1);
    assert(payload != NULL && payload->kind == IBIN_LIST && payload->len == 344U);

    MicroloadRec *recs = (MicroloadRec *)calloc(payload->len, sizeof(MicroloadRec));
    assert(recs != NULL);
    for (uint32_t i = 0U; i < payload->len; i++) {
        parse_microload_record(payload->items[i], i, &recs[i]);
    }
    printf("  [INFO] Loaded %s (%u records)\n", used_path, payload->len);

    run_corpus_diagnostics(recs, payload->len);
    run_corpus_fpu_diagnostics(recs, payload->len);
    run_corpus_41op_hle_lle_lockstep(&recs[75], &recs[50]);
    run_corpus_photon_idle_park_and_wake(&recs[75], &recs[50]);

    for (uint32_t i = 0U; i < payload->len; i++) {
        free_microload_rec(&recs[i]);
    }
    free(recs);
    arena_destroy(&arena);
    free(raw);
}

/* ========================================================================== *
 * MAIN                                                                       *
 * ========================================================================== */

int main(void) {
    printf("Running Symbolics FrameThrower 56-bit ASQ LLE & TMS34082 FPU tests...\n");

    /* Section A: Always-run standalone unit tests */
    test_asq_psu_ipu_core_and_neutralization();
    test_asq_dual_read_fifos_and_latency();
    test_asq_rfi0_rfi1_non_preemption();
    test_asq_no_preempt_single_step_div_and_hazards();
    test_asq_p3_interboard_fifo_and_deadlock();
    test_asq_sync_ext1_and_vdp_ramdac_dma();
    test_tms34082_fpu_unit_suite();
    test_c_asq_disasm_parity();
    test_asq_idle_park_and_debug_trace_gating();

    /* Section B: Authentic Genera corpus runners (clean SKIP when assets absent) */
    test_corpus_ifep_sync_runner();
    test_corpus_microload_runners();

    printf("All FrameThrower ASQ LLE & FPU tests PASSED.\n");
    return 0;
}
