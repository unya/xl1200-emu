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

#include "emu_os.h"
#include "ivory_framethrower.h"

#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void ft_asq_test_set_exec_flags(MerlinBoard *board,
                                       bool disable_jit, bool disable_lockstep);
extern void ft_asq_test_get_jit_stats(const MerlinBoard *board,
                                      uint64_t *out_jit_cycles,
                                      uint64_t *out_lockstep_cycles,
                                      uint32_t *out_blocks_compiled);
extern void ft_asq_test_set_jit_avx512(MerlinBoard *board, bool enable_avx512);
extern void ft_asq_test_get_jit_caps(const MerlinBoard *board,
                                     bool *out_avx512vl, bool *out_avx512vbmi2);

#if defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE)
static bool is_ivory_accel_portable(void) {
    const char *env = getenv("IVORY_ACCEL");
    return (env != NULL && strcmp(env, "portable") == 0);
}
#endif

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

    /* 1. Verify stock FNV-1a manifest match in FT_MODE_AUTO -> latches LLE (HLE partially retired) */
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
        assert(st.latched_mode == FT_EXEC_LLE && st.lle_active);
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
    /* 1. Verify authentic Rev-2 stock Main+Sync hash match in FT_MODE_AUTO -> LLE (HLE partially retired) */
    {
        AsqRig rig_auto;
        init_stock_photon_rig(&rig_auto, VME_FRAMETHROWER_BOARDS_4, FT_MODE_AUTO,
                              main_r2, sync_sony_r2);
        FrameThrowerStatus st;
        assert(vme_framethrower_get_status(rig_auto.board, &st));
        assert(st.main_hash == UINT64_C(0x3DF3381607B06BC9));
        assert(st.sync_hash == UINT64_C(0x0BFC5208B0E881A2));
        assert(st.latched_mode == FT_EXEC_LLE && st.lle_active);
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

static void run_corpus_photon_jit_lockstep_differential(const MicroloadRec *main_r2) {
    AsqRig rig_jit, rig_base, rig_interp;
    init_stock_photon_rig(&rig_jit, VME_FRAMETHROWER_BOARDS_4, FT_MODE_LLE, main_r2, NULL);
    init_stock_photon_rig(&rig_base, VME_FRAMETHROWER_BOARDS_4, FT_MODE_LLE, main_r2, NULL);
    /* Build interpreter rig with JIT & 4B lockstep disabled before running commands */
    init_stock_photon_rig(&rig_interp, VME_FRAMETHROWER_BOARDS_4, FT_MODE_LLE, main_r2, NULL);
    ft_asq_test_set_exec_flags(rig_jit.board, false, false);
    ft_asq_test_set_exec_flags(rig_base.board, false, false);
    ft_asq_test_set_jit_avx512(rig_base.board, false);
    ft_asq_test_set_exec_flags(rig_interp.board, true, true);

    const uint32_t span = 128U;
    uint32_t qfp = FT_SPAD_MAIN_QUEUE;
    uint32_t rect[8] = { 64U, 16U, 0U, 0U, UINT32_C(0xFF336699), span, 0x55U, UINT32_C(0xFFFFFFFF) };
    qfp = enqueue_q_cmd(&rig_jit, qfp, FT_OP_DRAW_RECTANGLE, rect, 8U);
    (void)enqueue_q_cmd(&rig_base, FT_SPAD_MAIN_QUEUE, FT_OP_DRAW_RECTANGLE, rect, 8U);
    (void)enqueue_q_cmd(&rig_interp, FT_SPAD_MAIN_QUEUE, FT_OP_DRAW_RECTANGLE, rect, 8U);

    uint32_t rect2[8] = { 48U, 12U, 3U, 2U, UINT32_C(0xFFAA55CC), span, 0x66U, UINT32_C(0x0F0F0F0F) };
    uint32_t qfp0 = enqueue_q_cmd(&rig_jit, qfp, FT_OP_DRAW_RECTANGLE, rect2, 8U);
    (void)enqueue_q_cmd(&rig_base, qfp, FT_OP_DRAW_RECTANGLE, rect2, 8U);
    (void)enqueue_q_cmd(&rig_interp, qfp, FT_OP_DRAW_RECTANGLE, rect2, 8U);
    qfp = qfp0;

    uint32_t blt[17] = {
        0x55U, 32U, 8U, 0U, 0U, 0U, 32U, 16U, 0U, span, UINT32_C(0xFFFFFFFF),
        32U, 8U, 0U, 0U, 0U, span
    };
    uint32_t qfp1 = enqueue_q_cmd(&rig_jit, qfp, FT_OP_BITBLT, blt, 17U);
    (void)enqueue_q_cmd(&rig_base, qfp, FT_OP_BITBLT, blt, 17U);
    (void)enqueue_q_cmd(&rig_interp, qfp, FT_OP_BITBLT, blt, 17U);
    qfp = qfp1;

    uint32_t line[9] = { 2U, 26U, 60U, 30U, UINT32_C(0xFFAA5511), span, 0x55U, UINT32_C(0xFFFFFFFF), 1U };
    uint32_t qfp2 = enqueue_q_cmd(&rig_jit, qfp, FT_OP_DRAW_LINE_UNFOLDED, line, 9U);
    (void)enqueue_q_cmd(&rig_base, qfp, FT_OP_DRAW_LINE_UNFOLDED, line, 9U);
    (void)enqueue_q_cmd(&rig_interp, qfp, FT_OP_DRAW_LINE_UNFOLDED, line, 9U);
    qfp = qfp2;

    uint32_t ib[10] = { 2U * span + 4U, 34U * span + 4U, 16U, 8U, span, span, 1U, 1U, 0U, UINT32_C(0x00FF0000) };
    uint32_t qfp3 = enqueue_q_cmd(&rig_jit, qfp, FT_OP_INTERBOARD_MOVE, ib, 10U);
    (void)enqueue_q_cmd(&rig_base, qfp, FT_OP_INTERBOARD_MOVE, ib, 10U);
    (void)enqueue_q_cmd(&rig_interp, qfp, FT_OP_INTERBOARD_MOVE, ib, 10U);
    qfp = qfp3;

    step_lle_until_fp(&rig_jit, qfp, 800000U);
    step_lle_until_fp(&rig_base, qfp, 800000U);
    step_lle_until_fp(&rig_interp, qfp, 800000U);

    assert_lockstep_vram_eq(&rig_jit,  &rig_interp, span, 64U, 44U, "4B-PHOTON-MAIN-AVX512-vs-Interp");
    assert_lockstep_vram_eq(&rig_base, &rig_interp, span, 64U, 44U, "4B-PHOTON-MAIN-BaseJIT-vs-Interp");

    uint64_t j_cyc = 0U, ls_cyc = 0U;
    uint32_t blks  = 0U;
    ft_asq_test_get_jit_stats(rig_jit.board, &j_cyc, &ls_cyc, &blks);
#if defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE)
    if (is_ivory_accel_portable()) {
        assert(j_cyc == 0U && blks == 0U);
    } else {
        assert(j_cyc > 0U && blks > 0U);
    }
#endif
    assert(ls_cyc > 0U);

    rig_close(&rig_jit);
    rig_close(&rig_base);
    rig_close(&rig_interp);
    printf("  [PASS] test_corpus_photon_jit_lockstep_differential (4B PHOTON-MAIN 3-way AVX512/BaseJIT/Interp bit-exact)\n");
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
    run_corpus_photon_jit_lockstep_differential(&recs[75]);

    for (uint32_t i = 0U; i < payload->len; i++) {
        free_microload_rec(&recs[i]);
    }
    free(recs);
    arena_destroy(&arena);
    free(raw);
}

/* Direct leaf-TU prototypes for SIMD parity verification (ft_dp_simd.c) */
extern bool ft_dp_detect_avx2(void);
extern void ft_dp_alu_merge_8planes_scalar(uint32_t dst_vram[8],
                                           const uint32_t src_planes[8],
                                           const uint32_t dst_operand[8],
                                           const uint32_t msk_planes[8],
                                           const uint32_t plane_pix_mask[8],
                                           uint32_t pix_mask, uint8_t alu8, bool overwrite_all);
extern void ft_dp_alu_merge_8planes_avx2(uint32_t dst_vram[8],
                                         const uint32_t src_planes[8],
                                         const uint32_t dst_operand[8],
                                         const uint32_t msk_planes[8],
                                         const uint32_t plane_pix_mask[8],
                                         uint32_t pix_mask, uint8_t alu8, bool overwrite_all);
extern void ft_dp_funnel_shift_8planes_scalar(uint32_t out_planes[8],
                                              const uint32_t prev_planes[8],
                                              const uint32_t cur_planes[8],
                                              uint32_t rot_left6);
extern void ft_dp_funnel_shift_8planes_avx2(uint32_t out_planes[8],
                                            const uint32_t prev_planes[8],
                                            const uint32_t cur_planes[8],
                                            uint32_t rot_left6);
extern void ft_dp_chunky_to_planar_word_scalar(const uint8_t chunky_px[32], uint32_t out_planes[8]);
extern void ft_dp_chunky_to_planar_word_avx2(const uint8_t chunky_px[32], uint32_t out_planes[8]);
extern void ft_dp_planar_to_chunky_word_scalar(const uint32_t planes[8], uint8_t out_chunky_px[32]);
extern void ft_dp_planar_to_chunky_word_avx2(const uint32_t planes[8], uint8_t out_chunky_px[32]);

static uint32_t ref_alu3_32(uint8_t alu8, uint32_t s, uint32_t d, uint32_t m) {
    uint32_t m1 = 0U, m0 = 0U;
    if (alu8 & 0x01U) m1 |= (s & d);
    if (alu8 & 0x02U) m1 |= ((~s) & d);
    if (alu8 & 0x04U) m1 |= (s & (~d));
    if (alu8 & 0x08U) m1 |= ((~s) & (~d));
    if (alu8 & 0x10U) m0 |= (s & d);
    if (alu8 & 0x20U) m0 |= ((~s) & d);
    if (alu8 & 0x40U) m0 |= (s & (~d));
    if (alu8 & 0x80U) m0 |= ((~s) & (~d));
    return (m1 & m) | (m0 & (~m));
}

static void test_dp_simd_alu_funnel_and_transpose(void) {
    bool has_avx2 = ft_dp_detect_avx2();

    /* 1. Exhaustive 256-value alu8 parity: AVX2 vs scalar vs reference truth table */
    uint32_t src[8] = {
        UINT32_C(0xA5A55A5A), UINT32_C(0x12345678), UINT32_C(0xF0F00F0F), UINT32_C(0xDEADBEEF),
        UINT32_C(0x0000FFFF), UINT32_C(0xFFFF0000), UINT32_C(0xCAFEBABE), UINT32_C(0x55AA33CC)
    };
    uint32_t d_op[8] = {
        UINT32_C(0x3C3CC3C3), UINT32_C(0x87654321), UINT32_C(0x0F0FF0F0), UINT32_C(0x01234567),
        UINT32_C(0xAA55AA55), UINT32_C(0x13579BDF), UINT32_C(0x2468ACE0), UINT32_C(0xFFFFFFFF)
    };
    uint32_t msk[8] = {
        UINT32_C(0xFF00FF00), UINT32_C(0x00FF00FF), UINT32_C(0xF0F0F0F0), UINT32_C(0x0F0F0F0F),
        UINT32_C(0xCCCCCCCC), UINT32_C(0x33333333), UINT32_C(0xAAAAAAAA), UINT32_C(0x55555555)
    };
    uint32_t pl_mask[8] = {
        UINT32_C(0xFFFFFFFF), UINT32_C(0x00000000), UINT32_C(0x11111111), UINT32_C(0x22222222),
        UINT32_C(0x55555555), UINT32_C(0xAAAAAAAA), UINT32_C(0xF0F0F0F0), UINT32_C(0x0F0F0F0F)
    };
    const uint32_t pix_mask = UINT32_C(0x3FFFE01E);

    for (uint32_t alu = 0U; alu < 256U; alu++) {
        for (uint32_t ow = 0U; ow < 2U; ow++) {
            for (uint32_t alias_d = 0U; alias_d < 2U; alias_d++) {
                uint32_t v_sc[8], v_vx[8], v_ref[8];
                for (uint32_t d = 0U; d < 8U; d++) {
                    v_sc[d] = d_op[d] ^ UINT32_C(0x13572468);
                    v_vx[d] = v_sc[d];
                    uint32_t dv = alias_d ? v_sc[d] : d_op[d];
                    uint32_t out = ref_alu3_32((uint8_t)alu, src[d], dv, msk[d]);
                    if (ow != 0U) {
                        v_ref[d] = out;
                    } else {
                        uint32_t wm = pix_mask & pl_mask[d];
                        v_ref[d] = (v_sc[d] & ~wm) | (out & wm);
                    }
                }
                ft_dp_alu_merge_8planes_scalar(v_sc, src, alias_d ? v_sc : d_op,
                                               msk, pl_mask, pix_mask, (uint8_t)alu, ow != 0U);
                assert(memcmp(v_sc, v_ref, sizeof(v_sc)) == 0);
                if (has_avx2) {
                    ft_dp_alu_merge_8planes_avx2(v_vx, src, alias_d ? v_vx : d_op,
                                                 msk, pl_mask, pix_mask, (uint8_t)alu, ow != 0U);
                    assert(memcmp(v_vx, v_ref, sizeof(v_vx)) == 0);
                }
            }
        }
    }

    /* 2. Exhaustive 64-shift funnel barrel shifter parity */
    for (uint32_t sh = 0U; sh < 64U; sh++) {
        uint32_t out_sc[8], out_vx[8], out_ref[8];
        for (uint32_t d = 0U; d < 8U; d++) {
            uint64_t op64 = ((uint64_t)src[d] << 32) | (uint64_t)d_op[d];
            uint64_t rot  = (sh == 0U) ? op64 : ((op64 << sh) | (op64 >> (64U - sh)));
            out_ref[d] = (uint32_t)(rot >> 32);
        }
        ft_dp_funnel_shift_8planes_scalar(out_sc, d_op, src, sh);
        assert(memcmp(out_sc, out_ref, sizeof(out_sc)) == 0);
        if (has_avx2) {
            ft_dp_funnel_shift_8planes_avx2(out_vx, d_op, src, sh);
            assert(memcmp(out_vx, out_ref, sizeof(out_vx)) == 0);
        }
    }

    /* 3. Exhaustive single-bit impulse & random planar <-> chunky transpose parity */
    for (uint32_t pix = 0U; pix < 32U; pix++) {
        for (uint32_t plane = 0U; plane < 8U; plane++) {
            uint8_t  chunky[32];
            uint32_t pl_sc[8], pl_vx[8];
            uint8_t  rt_sc[32], rt_vx[32];
            memset(chunky, 0, sizeof(chunky));
            chunky[pix] = (uint8_t)(1U << plane);

            ft_dp_chunky_to_planar_word_scalar(chunky, pl_sc);
            for (uint32_t d = 0U; d < 8U; d++) {
                assert(pl_sc[d] == ((d == plane) ? (UINT32_C(1) << pix) : 0U));
            }
            ft_dp_planar_to_chunky_word_scalar(pl_sc, rt_sc);
            assert(memcmp(rt_sc, chunky, 32U) == 0);

            if (has_avx2) {
                ft_dp_chunky_to_planar_word_avx2(chunky, pl_vx);
                assert(memcmp(pl_vx, pl_sc, sizeof(pl_sc)) == 0);
                ft_dp_planar_to_chunky_word_avx2(pl_vx, rt_vx);
                assert(memcmp(rt_vx, chunky, 32U) == 0);
            }
        }
    }

    uint32_t rng = UINT32_C(0x12345679);
    for (uint32_t iter = 0U; iter < 64U; iter++) {
        uint8_t  chunky[32], inpl_c[32], out_sc[32], out_vx[32];
        uint32_t pl_sc[8], pl_vx[8];
        for (uint32_t i = 0U; i < 32U; i++) {
            rng = rng * UINT32_C(1664525) + UINT32_C(1013904223);
            chunky[i] = (uint8_t)(rng >> 24);
        }
        ft_dp_chunky_to_planar_word_scalar(chunky, pl_sc);
        ft_dp_planar_to_chunky_word_scalar(pl_sc, out_sc);
        assert(memcmp(out_sc, chunky, 32U) == 0);

        /* Verify in-place aliasing safety */
        memcpy(inpl_c, chunky, 32U);
        ft_dp_chunky_to_planar_word_scalar(inpl_c, (uint32_t *)(void *)inpl_c);
        assert(memcmp(inpl_c, pl_sc, 32U) == 0);
        ft_dp_planar_to_chunky_word_scalar((const uint32_t *)(const void *)inpl_c, inpl_c);
        assert(memcmp(inpl_c, chunky, 32U) == 0);

        if (has_avx2) {
            ft_dp_chunky_to_planar_word_avx2(chunky, pl_vx);
            assert(memcmp(pl_vx, pl_sc, 32U) == 0);
            ft_dp_planar_to_chunky_word_avx2(pl_vx, out_vx);
            assert(memcmp(out_vx, chunky, 32U) == 0);

            memcpy(inpl_c, chunky, 32U);
            ft_dp_chunky_to_planar_word_avx2(inpl_c, (uint32_t *)(void *)inpl_c);
            assert(memcmp(inpl_c, pl_sc, 32U) == 0);
            ft_dp_planar_to_chunky_word_avx2((const uint32_t *)(const void *)inpl_c, inpl_c);
            assert(memcmp(inpl_c, chunky, 32U) == 0);
        }
    }

    printf("  [PASS] test_dp_simd_alu_funnel_and_transpose (256 alu8 x 64 shifts x 8x8 transpose, avx2=%d)\n",
           has_avx2 ? 1 : 0);
}

static void test_planar_vram_host_vme_scanout_and_ckpt(void) {
    /* 1. 4-board planar VRAM: host VME modes, direct planar scanout, VFT0 & FTCK COW rewind */
    {
        AsqRig rig_p, rig_c;
        rig_open(&rig_p, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_4,
                 FT_MODE_LLE, false, false, false);
        rig_open(&rig_c, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_4,
                 FT_MODE_HLE, false, false, false);

        /* Enable display memory modes on both rigs:
         * seg 1 = PIXEL, seg 2 = 8BIT, seg 3 = PLANE, seg 4 = 16BIT, seg 5 = 4BIT, seg 6 = 2BIT,
         * seg 0 = MODE-0 DP/Fill */
        const uint32_t dmm[7] = {
            FT_DMM_FILL_DP_ACCESS_BIT,
            FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PIXEL,
            FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_8BIT,
            FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PLANE,
            FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_16BIT,
            FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_4BIT,
            FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_2BIT
        };
        for (uint32_t s = 0U; s < 7U; s++) {
            vme_wr32(&rig_p, ft_global(rig_p.base, FT_DEV_DISP_MEM_MODE_0 + s), dmm[s]);
            vme_wr32(&rig_c, ft_global(rig_c.base, FT_DEV_DISP_MEM_MODE_0 + s), dmm[s]);
        }

        /* Write identical patterns across all addressing modes & MODE-0 fills */
        for (uint32_t i = 0U; i < 96U; i++) {
            uint32_t px = UINT32_C(0x11223344) + i * UINT32_C(0x01030507);
            vme_wr32(&rig_p, ft_mode(rig_p.base, 1U, i), px);
            vme_wr32(&rig_c, ft_mode(rig_c.base, 1U, i), px);
        }
        /* PLANE mode writes across planes 0, 7, 13, 27 */
        const uint32_t planes[4] = { 0U, 7U, 13U, 27U };
        for (uint32_t k = 0U; k < 4U; k++) {
            uint32_t seg_w = (planes[k] << 19) | (4U + k);
            uint32_t pat   = UINT32_C(0xA55A1234) ^ (k * UINT32_C(0x11111111));
            vme_wr32(&rig_p, ft_mode(rig_p.base, 3U, seg_w), pat);
            vme_wr32(&rig_c, ft_mode(rig_c.base, 3U, seg_w), pat);
        }
        /* 8BIT, 16BIT, 4BIT, 2BIT writes */
        vme_wr32(&rig_p, ft_mode(rig_p.base, 2U, (1U << 22) | 33U), UINT32_C(0x99887766));
        vme_wr32(&rig_c, ft_mode(rig_c.base, 2U, (1U << 22) | 33U), UINT32_C(0x99887766));
        vme_wr32(&rig_p, ft_mode(rig_p.base, 4U, (1U << 23) | 65U), UINT32_C(0xCAFEBABE));
        vme_wr32(&rig_c, ft_mode(rig_c.base, 4U, (1U << 23) | 65U), UINT32_C(0xCAFEBABE));
        vme_wr32(&rig_p, ft_mode(rig_p.base, 5U, (3U << 21) | 20U), UINT32_C(0x76543210));
        vme_wr32(&rig_c, ft_mode(rig_c.base, 5U, (3U << 21) | 20U), UINT32_C(0x76543210));
        vme_wr32(&rig_p, ft_mode(rig_p.base, 6U, (5U << 20) | 12U), UINT32_C(0xE4E41B1B));
        vme_wr32(&rig_c, ft_mode(rig_c.base, 6U, (5U << 20) | 12U), UINT32_C(0xE4E41B1B));

        /* MODE-0 Fill Expand / Mask / Inverse */
        vme_wr32(&rig_p, ft_mode(rig_p.base, 0U, 2U), UINT32_C(0xAA55CC33));
        vme_wr32(&rig_c, ft_mode(rig_c.base, 0U, 2U), UINT32_C(0xAA55CC33));
        vme_wr32(&rig_p, ft_mode(rig_p.base, 0U, 3U), UINT32_C(0x11223344));
        vme_wr32(&rig_c, ft_mode(rig_c.base, 0U, 3U), UINT32_C(0x11223344));
        vme_wr32(&rig_p, ft_mode(rig_p.base, 0U, 0x080000U + 10U), UINT32_C(0xF0F055AA));
        vme_wr32(&rig_c, ft_mode(rig_c.base, 0U, 0x080000U + 10U), UINT32_C(0xF0F055AA));
        vme_wr32(&rig_p, ft_mode(rig_p.base, 0U, 0x100000U + 11U), UINT32_C(0x0F0F00FF));
        vme_wr32(&rig_c, ft_mode(rig_c.base, 0U, 0x100000U + 11U), UINT32_C(0x0F0F00FF));
        vme_wr32(&rig_p, ft_mode(rig_p.base, 0U, 0x180000U + 12U), UINT32_C(0x00FF00FF));
        vme_wr32(&rig_c, ft_mode(rig_c.base, 0U, 0x180000U + 12U), UINT32_C(0x00FF00FF));

        /* Verify every single pixel & plane word matches between planar LLE and chunky HLE */
        for (uint32_t i = 0U; i < 448U; i++) {
            uint32_t vp = vme_rd32(&rig_p, ft_mode(rig_p.base, 1U, i));
            uint32_t vc = vme_rd32(&rig_c, ft_mode(rig_c.base, 1U, i));
            assert(vp == vc);
        }
        for (uint32_t k = 0U; k < 4U; k++) {
            uint32_t seg_w = (planes[k] << 19) | (4U + k);
            assert(vme_rd32(&rig_p, ft_mode(rig_p.base, 3U, seg_w)) ==
                   vme_rd32(&rig_c, ft_mode(rig_c.base, 3U, seg_w)));
        }

        /* Verify direct planar scanout == chunky scanout (zoom=1 & zoom=2, pan_x=5) */
        uint32_t rgba_p[128 * 128];
        uint32_t rgba_c[128 * 128];
        for (uint32_t pass = 0U; pass < 2U; pass++) {
            if (pass == 1U) {
                vme_wr32(&rig_p, ft_global(rig_p.base, FT_DEV_PAN), 5U);
                vme_wr32(&rig_c, ft_global(rig_c.base, FT_DEV_PAN), 5U);
                vme_wr32(&rig_p, ft_global(rig_p.base, FT_DEV_ZOOM), 1U);
                vme_wr32(&rig_c, ft_global(rig_c.base, FT_DEV_ZOOM), 1U);
            }
            assert(vme_bus_render_rgba(rig_p.board->vme, rig_p.slot, 0U, rgba_p, 128U * 128U));
            assert(vme_bus_render_rgba(rig_c.board->vme, rig_c.slot, 0U, rgba_c, 128U * 128U));
            assert(memcmp(rgba_p, rgba_c, sizeof(rgba_p)) == 0);
        }

        /* Verify VFT0 v3 serialize from planar -> deserialize into fresh rig matches chunky */
        size_t need = vme_framethrower_serialize(rig_p.board, NULL, 0U);
        assert(need > 0U);
        uint8_t *snap = (uint8_t *)malloc(need);
        assert(snap != NULL);
        assert(vme_framethrower_serialize(rig_p.board, snap, need) == need);

        AsqRig rig_restored;
        rig_open(&rig_restored, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_4,
                 FT_MODE_HLE, false, false, false);
        assert(vme_framethrower_deserialize(rig_restored.board, snap, need) == IVORY_OK);
        for (uint32_t i = 0U; i < 448U; i++) {
            assert(vme_rd32(&rig_restored, ft_mode(rig_restored.base, 1U, i)) ==
                   vme_rd32(&rig_c, ft_mode(rig_c.base, 1U, i)));
        }
        free(snap);
        rig_close(&rig_restored);

        /* Verify FTCK COW checkpoint save/mutate/rewind preserves planar orientation */
        size_t csz = vme_framethrower_ckpt_ctrl_size(rig_p.board);
        uint8_t *ctrl = (uint8_t *)malloc(csz);
        assert(ctrl != NULL);
        assert(vme_framethrower_ckpt_save_ctrl(rig_p.board, ctrl, csz) == csz);
        uint32_t n_pages = vme_framethrower_ckpt_page_count(rig_p.board);
        uint8_t saved_p0[4][4096];
        for (uint32_t b = 0U; b < 4U; b++) {
            uint32_t pidx = b * (n_pages / 4U);
            assert(vme_framethrower_ckpt_read_page(rig_p.board, pidx, saved_p0[b]));
        }
        /* Mutate pixel 5 */
        vme_wr32(&rig_p, ft_mode(rig_p.base, 1U, 5U), UINT32_C(0xDEADC0DE));
        assert(vme_rd32(&rig_p, ft_mode(rig_p.base, 1U, 5U)) == UINT32_C(0xDEADC0DE));
        /* Rewind ctrl + page 0 of each board */
        assert(vme_framethrower_ckpt_restore_ctrl(rig_p.board, ctrl, csz) == IVORY_OK);
        for (uint32_t b = 0U; b < 4U; b++) {
            uint32_t pidx = b * (n_pages / 4U);
            assert(vme_framethrower_ckpt_write_page(rig_p.board, pidx, saved_p0[b]));
        }
        vme_framethrower_ckpt_post_restore(rig_p.board);
        assert(vme_rd32(&rig_p, ft_mode(rig_p.base, 1U, 5U)) ==
               vme_rd32(&rig_c, ft_mode(rig_c.base, 1U, 5U)));
        free(ctrl);

        rig_close(&rig_p);
        rig_close(&rig_c);
    }

    /* 2. 1-board planar VRAM (8bpp unfolded & 32bpp folded): host VME & direct planar scanout */
    {
        AsqRig rig_p, rig_c;
        rig_open(&rig_p, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_1,
                 FT_MODE_LLE, false, false, false);
        rig_open(&rig_c, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_1,
                 FT_MODE_HLE, false, false, false);

        vme_wr32(&rig_p, ft_local(rig_p.base, 0U, FT_DEV_DISP_MEM_MODE_0), FT_DMM_FILL_DP_ACCESS_BIT);
        vme_wr32(&rig_c, ft_local(rig_c.base, 0U, FT_DEV_DISP_MEM_MODE_0), FT_DMM_FILL_DP_ACCESS_BIT);
        vme_wr32(&rig_p, ft_local(rig_p.base, 0U, FT_DEV_DISP_MEM_MODE_0 + 1U),
                 FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PIXEL);
        vme_wr32(&rig_c, ft_local(rig_c.base, 0U, FT_DEV_DISP_MEM_MODE_0 + 1U),
                 FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PIXEL);

        /* 8bpp unfolded writes + scanout */
        for (uint32_t i = 0U; i < 256U; i++) {
            vme_wr32(&rig_p, ft_mode(rig_p.base, 1U, i), i & 0xFFU);
            vme_wr32(&rig_c, ft_mode(rig_c.base, 1U, i), i & 0xFFU);
        }
        uint32_t rgba_p[128 * 128];
        uint32_t rgba_c[128 * 128];
        assert(vme_bus_render_rgba(rig_p.board->vme, rig_p.slot, 0U, rgba_p, 128U * 128U));
        assert(vme_bus_render_rgba(rig_c.board->vme, rig_c.slot, 0U, rgba_c, 128U * 128U));
        assert(memcmp(rgba_p, rgba_c, sizeof(rgba_p)) == 0);

        /* Switch to 1-board folded 32bpp, write via MODE-0 folded Fill & PIXEL, check scanout */
        vme_wr32(&rig_p, ft_local(rig_p.base, 0U, FT_DEV_VDP_CONTROL_2), FT_VDP2_FOLDED_MODE);
        vme_wr32(&rig_c, ft_local(rig_c.base, 0U, FT_DEV_VDP_CONTROL_2), FT_VDP2_FOLDED_MODE);
        vme_wr32(&rig_p, ft_mode(rig_p.base, 0U, 2U), UINT32_C(0xFF4488CC));
        vme_wr32(&rig_c, ft_mode(rig_c.base, 0U, 2U), UINT32_C(0xFF4488CC));
        vme_wr32(&rig_p, ft_mode(rig_p.base, 0U, 3U), UINT32_C(0xFF112233));
        vme_wr32(&rig_c, ft_mode(rig_c.base, 0U, 3U), UINT32_C(0xFF112233));
        vme_wr32(&rig_p, ft_mode(rig_p.base, 0U, 0x080000U + 1U), UINT32_C(0x0000A500));
        vme_wr32(&rig_c, ft_mode(rig_c.base, 0U, 0x080000U + 1U), UINT32_C(0x0000A500));

        for (uint32_t i = 0U; i < 64U; i++) {
            assert(vme_rd32(&rig_p, ft_mode(rig_p.base, 1U, i)) ==
                   vme_rd32(&rig_c, ft_mode(rig_c.base, 1U, i)));
        }
        assert(vme_bus_render_rgba(rig_p.board->vme, rig_p.slot, 0U, rgba_p, 128U * 128U));
        assert(vme_bus_render_rgba(rig_c.board->vme, rig_c.slot, 0U, rgba_c, 128U * 128U));
        assert(memcmp(rgba_p, rgba_c, sizeof(rgba_p)) == 0);

        rig_close(&rig_p);
        rig_close(&rig_c);
    }

    printf("  [PASS] test_planar_vram_host_vme_scanout_and_ckpt (1B/4B VME, scanout, VFT0, FTCK COW)\n");
}

static void assert_board_regs_and_mem_bit_exact(const AsqRig *a, const AsqRig *b,
                                                uint32_t slot, uint32_t spad_words,
                                                uint32_t vram_pixels, const char *tag) {
    FrameThrowerBoardStatus sta, stb;
    FrameThrowerBoardRegs   ra, rb;
    assert(vme_framethrower_get_board_status(a->board, slot, &sta));
    assert(vme_framethrower_get_board_status(b->board, slot, &stb));
    assert(vme_framethrower_get_board_regs(a->board, slot, &ra));
    assert(vme_framethrower_get_board_regs(b->board, slot, &rb));

    if (sta.cycle_count != stb.cycle_count ||
        ra.ca != rb.ca || ra.next_ca != rb.next_ca ||
        ra.intr_level != rb.intr_level || ra.sp != rb.sp ||
        ra.ssr != rb.ssr || ra.tim != rb.tim || ra.psr != rb.psr ||
        ra.adr != rb.adr || ra.bank_sel != rb.bank_sel ||
        ra.am != rb.am || ra.al != rb.al || ra.flr != rb.flr || ra.sar != rb.sar ||
        ra.diff_acc != rb.diff_acc || ra.addr_gen_acc != rb.addr_gen_acc ||
        ra.addr_gen_ctrl != rb.addr_gen_ctrl || ra.dp_addr_acc != rb.dp_addr_acc ||
        memcmp(ra.r, rb.r, sizeof(ra.r)) != 0 ||
        memcmp(ra.rp, rb.rp, sizeof(ra.rp)) != 0) {
        fprintf(stderr,
                "FATAL [%s] board %u state mismatch: "
                "cyc=(%llu,%llu) ca=(0x%04X,0x%04X) next=(0x%04X,0x%04X) "
                "ssr=(0x%08X,0x%08X) psr=(0x%08X,0x%08X) sp=(%u,%u)\n",
                tag, slot,
                (unsigned long long)sta.cycle_count, (unsigned long long)stb.cycle_count,
                ra.ca, rb.ca, ra.next_ca, rb.next_ca,
                ra.ssr, rb.ssr, ra.psr, rb.psr, ra.sp, rb.sp);
        abort();
    }
    for (uint32_t w = 0U; w < spad_words; w++) {
        uint32_t va = vme_rd32(a, ft_local(a->base, slot, w));
        uint32_t vb = vme_rd32(b, ft_local(b->base, slot, w));
        if (va != vb) {
            fprintf(stderr, "FATAL [%s] board %u spad[0x%04X] mismatch: 0x%08X vs 0x%08X\n",
                    tag, slot, w, va, vb);
            abort();
        }
    }
    if (vram_pixels > 0U) {
        uint32_t seg = (a->num_photons == 1U) ? 1U : 2U;
        for (uint32_t px = 0U; px < vram_pixels; px++) {
            uint32_t va = vme_rd32(a, ft_mode(a->base, seg, px));
            uint32_t vb = vme_rd32(b, ft_mode(b->base, seg, px));
            if (va != vb) {
                fprintf(stderr, "FATAL [%s] vram[%u] mismatch: 0x%08X vs 0x%08X\n",
                        tag, px, va, vb);
                abort();
            }
        }
    }
}

static void load_jit_diff_prog_1b(const AsqRig *rig) {
    /* Configure MODE-0 (DP access), MODE-1 (8-bit pixels) & DP Process 2 SETA+FILL_B */
    vme_wr32(rig, ft_local(rig->base, 0U, FT_DEV_DISP_MEM_MODE_0), FT_DMM_FILL_DP_ACCESS_BIT);
    vme_wr32(rig, ft_local(rig->base, 0U, FT_DEV_DISP_MEM_MODE_0 + 1U),
             FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PIXEL);
    vme_wr32(rig, ft_mode(rig->base, 0U, 8U + 0U), UINT32_C(0xFFFFFFFF)); /* PLANE-MASK-2 */
    vme_wr32(rig, ft_mode(rig->base, 0U, 8U + 1U),
             UINT32_C(0x00000055) | FT_DP_ALU_BUS_FROM_FILL_B); /* DP-ALU-2: SETA + BUS_FILL_B */
    vme_wr32(rig, ft_mode(rig->base, 0U, 8U + 3U), UINT32_C(0x000000A5)); /* FILL-DATA-B-2 */

    /* Program exercises:
     * - IPU arith (add/sub/addu/subu/addc/subb/addi/ldhi/mhwhi), logical (xor/and/or),
     *   field dep/ext, swbank (r28..r31 <-> rp[0..3]), adr/addx
     * - Mid-block bf/bt fall-through + taken delay slot (ovneut / revneut / neut)
     * - Hardware loop (loop/endloop.f, bsr/rts, shsob)
     * - Bank 1: inline uDIFF-ENG, uADDR-GEN, uALT-AD inline 1-cycle ad_pipe drain,
     *   fast-path STRIP+SETA+fill_b cas-wr(), local Scratchpad write+read+ld
     * - Self-modifying microcode via local write to 0x080000+pc! */
    uint32_t pc = 0U;
    /* Init registers & bank switch */
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_LDHI(1U, 0x1234U)), 0U);
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_MHWHI(1U, 0xABCDU)), 0U);
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_LDHI(2U, 0x0055U)), 0U);
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_ADD(3U, 1U, 2U)), 0U);
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_SUBC0(4U, 2U, 3U)), 0U);
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_LDHI(28U, 0x1111U)), 0U);
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_SWBANK), 0U);
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_LDHI(28U, 0x2222U)), 0U);
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_SWBANK), 0U);

    /* Configure addr_gen: op0 = 32, ctrl = 0x00110007 (adv=1 cas-wr, auto-stop=1, cnt=7),
     * acc = 0x50000000 (FT_ADDR_MODE_STRIP, proc 2, word 0) using inline alt-ad writes! */
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_LDHI(5U, 32U)), B1_ALT_AD_WR(0x09U)); /* addr_gen_op0 */
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_LDHI(6U, 0x0007U)), 0U);
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_MHWHI(6U, 0x0011U)), B1_ALT_AD_WR(0x0AU)); /* addr_gen_ctrl */
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_LDHI(7U, 0x0000U)), 0U);
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_MHWHI(7U, 0x5000U)), B1_ALT_AD_WR(0x0CU)); /* addr_gen_acc */
    ft_put_ucode(rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U); /* drains ad_pipe */

    /* Configure diff_eng: op0 = 3, op1 = 5, acc = 0x7FFE */
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_LDHI(8U, 3U)), B1_ALT_AD_WR(0x05U));
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_LDHI(8U, 5U)), B1_ALT_AD_WR(0x07U));
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_LDHI(8U, 0x7FFEU)), B1_ALT_AD_WR(0x06U));
    ft_put_ucode(rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);

    /* Tight superblock loop with mid-block bt + inline cas-wr() + addr-gen + diff-eng! */
    uint32_t loop_pc = pc;
    /* Bank1: cas-wr() = 0x30 << 9 = 0x006000, addr-gen = 1<<21 = 0x200000, diff-eng = 1<<20?
     * Verify exact Bank-1 bit positions from ft_asq_decode_one_uop:
     *   b1_mem_dp = b1<5:0> (0x30 = cas-wr()), uADDR-GEN = bit 21 (0x200000), uDIFF-ENG = bit 16 (0x010000) */
    const uint32_t b1_cas_ag = UINT32_C(0x200030);
    const uint32_t b1_diff   = UINT32_C(0x020000);
    ft_put_ucode(rig, 0U, pc++, XL_MOV_FROM_EXT(9U, 0x0AU), b1_cas_ag | b1_diff); /* read addr_gen_ctrl */
    /* ext r9, r9[15,1]: top3=1, ra=9, f2=1, shf=15, imm=0, rb=9 */
    uint32_t ext_sign_r9 = (UINT32_C(1) << 21) | (9U << 16) | (1U << 11) | (15U << 6) | 9U;
    ft_put_ucode(rig, 0U, pc++, XL_BT(3U, ext_sign_r9), b1_cas_ag); /* mid-block bt to after_loop */
    /* shbr loop_pc (disp = loop_pc - cur_pc) + ovneut cas-wr() */
    uint32_t shbr_pc = pc;
    uint32_t shbr_w  = (UINT32_C(4) << 29) | (((uint32_t)(loop_pc - shbr_pc) & 31U) << 24) | XL_OP_NOP;
    ft_put_ucode(rig, 0U, pc++, shbr_w, b1_cas_ag);
    ft_put_ucode(rig, 0U, pc++, XL_OVNEUT(IPU_ADDI(10U, 10U, 1U)), b1_cas_ag);

    /* after_loop (pc == shbr_pc + 2): call subroutine via bsr, test revneut */
    uint32_t sub_call_pc = pc;
    ft_put_ucode(rig, 0U, pc++, XL_BSR(0U), 0U); /* patched below */
    ft_put_ucode(rig, 0U, pc++, XL_REVNEUT(IPU_ADDI(11U, 11U, 7U)), 0U);

    /* Write results to Scratchpad[0x10..0x13] and read back Scratchpad[0x10] via loc-rd + ld */
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_LDHI(12U, 0x0010U)), 0U);
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_ADR(12U, 0U)), 0U);
    ft_put_ucode(rig, 0U, pc++, XL_ST(IPU_MOV(13U, 3U)), B1_LOC_WR);
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_ADR(12U, 1U)), 0U);
    ft_put_ucode(rig, 0U, pc++, XL_ST(IPU_MOV(13U, 10U)), B1_LOC_WR);
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_ADR(12U, 2U)), 0U);
    ft_put_ucode(rig, 0U, pc++, XL_ST(IPU_MOV(13U, 11U)), B1_LOC_WR);
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_ADR(12U, 0U)), B1_LOC_RD);
    ft_put_ucode(rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);
    ft_put_ucode(rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);
    ft_put_ucode(rig, 0U, pc++, XL_LD(14U, XL_OP_NOP), 0U);

    /* Self-modifying microcode test: overwrite target_pc below with LDHI(15, 0x7777), then execute it! */
    uint32_t selfmod_target_pc = pc + 10U;
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_LDHI(16U, (uint16_t)selfmod_target_pc)), 0U);
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_MHWHI(16U, 0x0008U)), 0U); /* 0x00080000 + target */
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_ADR(16U, 0U)), 0U);
    uint32_t patched_word = XL_CONT(IPU_LDHI(15U, 0x7777U));
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_LDHI(17U, (uint16_t)(patched_word & 0xFFFFU))), 0U);
    ft_put_ucode(rig, 0U, pc++, XL_ST(IPU_MHWHI(17U, (uint16_t)(patched_word >> 16))), B1_LOC_WR);
    /* Run a tiny loop first, then fall into selfmod_target_pc */
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_LDHI(18U, 4U)), 0U);
    ft_put_ucode(rig, 0U, pc++, XL_LOOP(XL_OP_NOP), 0U);
    ft_put_ucode(rig, 0U, pc++, XL_ENDLOOP_F(IPU_ADDI(18U, 18U, -1)), 0U);
    ft_put_ucode(rig, 0U, pc++, XL_OVNEUT(IPU_ADDI(19U, 19U, 3U)), 0U);
    ft_put_ucode(rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);
    assert(pc == selfmod_target_pc);
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_LDHI(15U, 0x1111U)), 0U); /* gets overwritten to 0x7777! */
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_ADR(12U, 3U)), 0U);
    ft_put_ucode(rig, 0U, pc++, XL_ST(IPU_MOV(13U, 15U)), B1_LOC_WR);

    /* Halt via br . */
    ft_put_ucode(rig, 0U, pc++, XL_BR(0U), 0U);
    ft_put_ucode(rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);

    /* Subroutine at pc */
    uint32_t sub_pc = pc;
    ft_put_ucode(rig, 0U, sub_call_pc, XL_BSR(sub_pc - sub_call_pc), 0U);
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_ADDI(20U, 20U, 9U)), 0U);
    ft_put_ucode(rig, 0U, pc++, XL_RTS(XL_OP_NOP), 0U);
    ft_put_ucode(rig, 0U, pc++, XL_OVNEUT(IPU_ADDI(21U, 21U, 5U)), 0U);
}

static void load_lockstep_diff_prog_4b(const AsqRig *rig) {
    /* Identical microcode on all 4 boards:
     * 1. Convergent 4-board loop (20 iterations) -> exercises 4B lockstep!
     * 2. Reads MAIN-CONTROL (0x040300) and branches on COMPONENT<4:3> -> diverges board 0 vs 1..3!
     * 3. Board 0 transmits 4 P3 bytes to boards 1..3 (interboard P3 traffic!) -> exercises P3 lockstep!
     * 4. Reconverges all 4 boards into a shared post-P3 loop + Scratchpad store! */
    vme_wr32(rig, ft_local(rig->base, 0U, FT_DEV_INTERBOARD_CTRL),
             FT_IB_ENABLE | FT_IB_BROADCAST);
    for (uint32_t s = 1U; s < 4U; s++) {
        vme_wr32(rig, ft_local(rig->base, s, FT_DEV_INTERBOARD_CTRL), FT_IB_ENABLE);
    }
    for (uint32_t s = 0U; s < 4U; s++) {
        uint32_t pc = 0U;
        /* Phase 1: Convergent loop (r1 = 20 -> 0, r2 += 7) */
        ft_put_ucode(rig, s, pc++, XL_CONT(IPU_LDHI(1U, 20U)), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(IPU_LDHI(2U, 0U)), 0U);
        ft_put_ucode(rig, s, pc++, XL_LOOP(XL_OP_NOP), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(IPU_ADDI(2U, 2U, 7U)), 0U);
        ft_put_ucode(rig, s, pc++, XL_ENDLOOP_F(IPU_ADDI(1U, 1U, -1)), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);

        /* Phase 2: Read MAIN-CONTROL (0x040300) -> r3 = COMPONENT<4:3> */
        ft_put_ucode(rig, s, pc++, XL_CONT(IPU_LDHI(4U, 0x0300U)), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(IPU_MHWHI(4U, 0x0004U)), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(IPU_ADR(4U, 0U)), B1_LOC_RD);
        ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);
        ft_put_ucode(rig, s, pc++, XL_LD(3U, XL_OP_NOP), 0U);
        /* ext r3, r3[3,2] */
        uint32_t ext_comp = (UINT32_C(1) << 21) | (3U << 16) | (2U << 11) | (3U << 6) | 3U;
        uint32_t div_br_pc = pc;
        ft_put_ucode(rig, s, pc++, XL_BT(0U, ext_comp), 0U); /* patched to rx_pc */
        ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);

        /* Board 0 TX path: transmit 4 bytes over P3 (SRC=5 constant/pipe + P3_TX) */
        ft_put_ucode(rig, s, pc++, XL_CONT(IPU_LDHI(5U, 4U)), 0U);
        ft_put_ucode(rig, s, pc++, XL_LOOP(XL_OP_NOP), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(IPU_ADDI(6U, 6U, 11U)), B1_PIX_SRC(0U) | B1_PIX_P3_TX);
        ft_put_ucode(rig, s, pc++, XL_ENDLOOP_F(IPU_ADDI(5U, 5U, -1)), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);
        uint32_t tx_done_br = pc;
        ft_put_ucode(rig, s, pc++, XL_BR(0U), 0U); /* patched to reconv_pc */
        ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);

        /* Boards 1..3 RX path: receive 4 bytes from P3 (SRC=7 P3_RX) */
        uint32_t rx_pc = pc;
        ft_put_ucode(rig, s, div_br_pc, XL_BT(rx_pc - div_br_pc, ext_comp), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(IPU_LDHI(5U, 4U)), 0U);
        ft_put_ucode(rig, s, pc++, XL_LOOP(XL_OP_NOP), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(IPU_ADDI(6U, 6U, 3U)), B1_PIX_SRC(7U));
        ft_put_ucode(rig, s, pc++, XL_ENDLOOP_F(IPU_ADDI(5U, 5U, -1)), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);

        /* Phase 3: Reconverged loop + Scratchpad write */
        uint32_t reconv_pc = pc;
        ft_put_ucode(rig, s, tx_done_br, XL_BR(reconv_pc - tx_done_br), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(IPU_LDHI(7U, 16U)), 0U);
        ft_put_ucode(rig, s, pc++, XL_LOOP(XL_OP_NOP), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(IPU_ADD(6U, 6U, 3U)), 0U);
        ft_put_ucode(rig, s, pc++, XL_ENDLOOP_F(IPU_ADDI(7U, 7U, -1)), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);

        ft_put_ucode(rig, s, pc++, XL_CONT(IPU_LDHI(8U, 0x0020U)), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(IPU_ADR(8U, 0U)), 0U);
        ft_put_ucode(rig, s, pc++, XL_ST(IPU_MOV(9U, 2U)), B1_LOC_WR);
        ft_put_ucode(rig, s, pc++, XL_CONT(IPU_ADR(8U, 1U)), 0U);
        ft_put_ucode(rig, s, pc++, XL_ST(IPU_MOV(9U, 6U)), B1_LOC_WR);
        ft_put_ucode(rig, s, pc++, XL_BR(0U), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);
    }
}

static void test_asq_jit_and_4b_lockstep_differential(void) {
    /* 1. 1-Board JIT vs Forced-Interpreter differential check (incl. self-mod ucode!) */
    {
        AsqRig rig_jit, rig_interp;
        rig_open(&rig_jit, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_1,
                 FT_MODE_LLE, false, false, false);
        rig_open(&rig_interp, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_1,
                 FT_MODE_LLE, false, false, false);

        ft_asq_test_set_exec_flags(rig_jit.board, false, false);
        ft_asq_test_set_exec_flags(rig_interp.board, true, true);

        load_jit_diff_prog_1b(&rig_jit);
        load_jit_diff_prog_1b(&rig_interp);

        ft_start_asq_board(&rig_jit, 0U, false);
        ft_start_asq_board(&rig_interp, 0U, false);

        for (uint32_t step = 0U; step < 8U; step++) {
            vme_framethrower_step_cycles(rig_jit.board, 64U);
            vme_framethrower_step_cycles(rig_interp.board, 64U);
        }

        /* Verify self-modified instruction actually executed LDHI(15, 0x7777) -> spad[0x13] */
        assert(vme_rd32(&rig_jit, ft_local(rig_jit.base, 0U, 0x0013U)) == 0x7777U);
        assert(vme_rd32(&rig_interp, ft_local(rig_interp.base, 0U, 0x0013U)) == 0x7777U);
        /* Verify inline fast-path cas-wr wrote VRAM pixel 0..255 with 0xA5 */
        assert((vme_rd32(&rig_jit, ft_mode(rig_jit.base, 1U, 0U)) & 0xFFU) == 0xA5U);

        assert_board_regs_and_mem_bit_exact(&rig_jit, &rig_interp, 0U, 32U, 256U, "1B-JIT-vs-Interp");

        uint64_t j_cyc = 0U, ls_cyc = 0U;
        uint32_t blks  = 0U;
        ft_asq_test_get_jit_stats(rig_jit.board, &j_cyc, &ls_cyc, &blks);
#if defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE)
        if (is_ivory_accel_portable()) {
            assert(j_cyc == 0U && blks == 0U);
        } else {
            assert(j_cyc > 0U && blks > 0U);
        }
#endif
        uint64_t ij_cyc = 99U, ils_cyc = 99U;
        uint32_t iblks  = 99U;
        ft_asq_test_get_jit_stats(rig_interp.board, &ij_cyc, &ils_cyc, &iblks);
        assert(ij_cyc == 0U && ils_cyc == 0U && iblks == 0U);

        /* Verify strict W^X on Linux: ZERO rwx VMAs while JIT arena is live! */
#if defined(__linux__)
        FILE *mf = fopen("/proc/self/maps", "r");
        assert(mf != NULL);
        char line[512];
        while (fgets(line, sizeof(line), mf) != NULL) {
            /* Format: addr-addr perms ... */
            char *sp = strchr(line, ' ');
            if (sp != NULL && sp[1] == 'r' && sp[2] == 'w' && sp[3] == 'x') {
                fprintf(stderr, "FATAL: Found forbidden RWX VMA in /proc/self/maps: %s", line);
                fclose(mf);
                abort();
            }
        }
        fclose(mf);
#endif

        rig_close(&rig_jit);
        rig_close(&rig_interp);
    }

    /* 2. 4-Board Lockstep (JIT+LS & C+LS) vs Forced-Independent differential check */
    {
        AsqRig rig_jit_ls, rig_c_ls, rig_indep;
        rig_open(&rig_jit_ls, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_4,
                 FT_MODE_LLE, false, false, false);
        rig_open(&rig_c_ls, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_4,
                 FT_MODE_LLE, false, false, false);
        rig_open(&rig_indep, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_4,
                 FT_MODE_LLE, false, false, false);

        ft_asq_test_set_exec_flags(rig_jit_ls.board, false, false);
        ft_asq_test_set_exec_flags(rig_c_ls.board,   true,  false);
        ft_asq_test_set_exec_flags(rig_indep.board,  true,  true);

        load_lockstep_diff_prog_4b(&rig_jit_ls);
        load_lockstep_diff_prog_4b(&rig_c_ls);
        load_lockstep_diff_prog_4b(&rig_indep);

        ft_start_asq_all(&rig_jit_ls);
        ft_start_asq_all(&rig_c_ls);
        ft_start_asq_all(&rig_indep);

        for (uint32_t step = 0U; step < 12U; step++) {
            vme_framethrower_step_cycles(rig_jit_ls.board, 64U);
            vme_framethrower_step_cycles(rig_c_ls.board,   64U);
            for (uint32_t c = 0U; c < 64U; c++) {
                vme_framethrower_step_cycles(rig_indep.board, 1U);
            }
        }

        for (uint32_t b = 0U; b < 4U; b++) {
            assert(vme_rd32(&rig_indep, ft_local(rig_indep.base, b, 0x0020U)) == 140U);
            assert_board_regs_and_mem_bit_exact(&rig_jit_ls, &rig_indep, b, 40U, 0U, "4B-JIT+LS-vs-Indep");
            assert_board_regs_and_mem_bit_exact(&rig_c_ls,   &rig_indep, b, 40U, 0U, "4B-C+LS-vs-Indep");
        }

        uint64_t j1 = 0U, l1 = 0U, j2 = 0U, l2 = 0U, j3 = 0U, l3 = 0U;
        uint32_t b1 = 0U, b2 = 0U, b3 = 0U;
        ft_asq_test_get_jit_stats(rig_jit_ls.board, &j1, &l1, &b1);
        ft_asq_test_get_jit_stats(rig_c_ls.board,   &j2, &l2, &b2);
        ft_asq_test_get_jit_stats(rig_indep.board,  &j3, &l3, &b3);
#if defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE)
        if (is_ivory_accel_portable()) {
            assert(j1 == 0U && b1 == 0U);
        } else {
            assert(j1 > 0U && b1 > 0U);
        }
#endif
        assert(l1 > 0U && l2 > 0U && j2 == 0U && j3 == 0U && l3 == 0U);

        rig_close(&rig_jit_ls);
        rig_close(&rig_c_ls);
        rig_close(&rig_indep);
    }

    printf("  [PASS] test_asq_jit_and_4b_lockstep_differential (1B JIT, self-mod, 4B LS+diverge+P3, 0 RWX VMAs)\n");
}

/* Dispatch a single microcode DP command on a running 1-board test harness.
 * spad[0] = token (incremented), spad[1] = mem_addr (with mode<31:28>),
 * spad[2] = bus_data, spad[3] = op_kind (0..9), spad[4] = done ack. */
static void drive_dp_micro_op(const AsqRig *rig, uint32_t token, uint32_t mem_addr,
                              uint32_t bus_data, uint32_t op_kind) {
    vme_wr32(rig, ft_local(rig->base, 0U, 1U), mem_addr);
    vme_wr32(rig, ft_local(rig->base, 0U, 2U), bus_data);
    vme_wr32(rig, ft_local(rig->base, 0U, 3U), op_kind);
    vme_wr32(rig, ft_local(rig->base, 0U, 0U), token);
    for (uint32_t tries = 0U; tries < 64U; tries++) {
        vme_framethrower_step_cycles(rig->board, 32U);
        if (vme_rd32(rig, ft_local(rig->base, 0U, 4U)) == token) {
            return;
        }
    }
    fprintf(stderr, "FATAL: drive_dp_micro_op timeout (token=%u op=%u addr=0x%08X)\n",
            token, op_kind, mem_addr);
    abort();
}

static void load_avx512_dp_micro_harness(const AsqRig *rig) {
    /* Configure MODE-0 (DP regs) and MODE-1 (8-bit PIXEL VRAM access) */
    vme_wr32(rig, ft_local(rig->base, 0U, FT_DEV_DISP_MEM_MODE_0), FT_DMM_FILL_DP_ACCESS_BIT);
    vme_wr32(rig, ft_local(rig->base, 0U, FT_DEV_DISP_MEM_MODE_0 + 1U),
             FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PIXEL);
    vme_wr32(rig, ft_mode(rig->base, 0U, 0U), UINT32_C(0xFFFFFFFF)); /* PLANE-MASK-0 (VME) */
    vme_wr32(rig, ft_mode(rig->base, 0U, 1U), UINT32_C(0x00000055)); /* DP-ALU-0: SETA (VME) */

    /* Seed VRAM words 0..383 (12288 pixels) with rich non-trivial per-plane bit patterns */
    for (uint32_t px = 0U; px < 384U * 32U; px++) {
        uint32_t v = ((px * 37U) ^ (px >> 3) ^ ((px & 31U) * 11U) ^ 0x5AU) & 0xFFU;
        vme_wr32(rig, ft_mode(rig->base, 1U, px), v);
    }
    assert((vme_rd32(rig, ft_mode(rig->base, 1U, 1U)) & 0xFFU) != 0U);

    /* Seed ext_mask_reg = 0xA5 and addr_gen_last_edge = 23 via ASQ prologue, then
     * run command dispatch loop driven by host spad[0..3]:
     *   op_kind:
     *     0: cas-wr()               (0x30)
     *     1: cas-wr(first)          (0x31)
     *     2: cas-wr(last)           (0x32)
     *     3: cas-wr(first+last)     (0x33)
     *     4: cas-rd:push-src        (0x21)
     *     5: cas-rd:push-msk        (0x22)
     *     6: cas-rd:push-dst        (0x23)
     *     7: cas-wr(pop-sd|pop-msk) (0x3C) + pipe-all
     *     8: set addr_gen_ctrl      (B1_ALT_AD_WR(0x0A)) from spad[2]
     *     9: set ext_mask_reg       (pix_mult_in -> dp_msk) from spad[2] */
    uint32_t pc = 0U;
    /* r20 = 0 (last token), r21 = 0 (base spad addr) */
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_LDHI(20U, 0U)), 0U);
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_LDHI(21U, 0U)), 0U);
    /* addr_gen_last_edge = 23 */
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_LDHI(1U, 23U)), B1_ALT_AD_WR(0x0EU));
    /* pix_mult_in = 0xA5, then dp_msk = pix_mult_in */
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_LDHI(1U, 0x00A5U)), B1_ALT_AD_WR(0x19U));
    ft_put_ucode(rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U); /* drain ad_pipe */
    ft_put_ucode(rig, 0U, pc++, XL_CONT(XL_OP_NOP), B1_PIX_SRC(0U) | (UINT32_C(1) << 10));

    uint32_t poll_pc = pc;
    /* Read spad[0] (token) -> r1; if r1 == r20 loop */
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_ADR(21U, 0U)), B1_LOC_RD);
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_ADR(21U, 1U)), B1_LOC_RD);
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_ADR(21U, 2U)), B1_LOC_RD);
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_ADR(21U, 3U)), B1_LOC_RD);
    ft_put_ucode(rig, 0U, pc++, XL_LD(1U, XL_OP_NOP), 0U); /* r1 = token */
    ft_put_ucode(rig, 0U, pc++, XL_LD(2U, XL_OP_NOP), 0U); /* r2 = mem_addr */
    ft_put_ucode(rig, 0U, pc++, XL_LD(3U, XL_OP_NOP), 0U); /* r3 = bus_data */
    ft_put_ucode(rig, 0U, pc++, XL_LD(4U, XL_OP_NOP), 0U); /* r4 = op_kind */
    /* IPU_SUB(r5, r1, r20): cond = (r1 != r20); bf -> poll_pc */
    uint32_t sub_cmp = (UINT32_C(4) << 21) | (1U << 16) | (5U << 11) | (UINT32_C(9) << 7) | 20U;
    uint32_t bf_pc = pc++;
    ft_put_ucode(rig, 0U, bf_pc, XL_BF((uint32_t)(poll_pc - bf_pc), sub_cmp), 0U);
    ft_put_ucode(rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);

    /* Update r20 = r1; put mem_addr in ad_reg via adr r2, 0 */
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_MOV(20U, 1U)), 0U);

    /* Dispatch op_kind (r4 = 0..9) via sequential compare chain */
    uint32_t br_to_ack[10];
    uint32_t case_b1[8] = {
        UINT32_C(0x30), /* 0: cas-wr() */
        UINT32_C(0x31), /* 1: cas-wr(first) */
        UINT32_C(0x32), /* 2: cas-wr(last) */
        UINT32_C(0x33), /* 3: cas-wr(first+last) */
        UINT32_C(0x21), /* 4: cas-rd:push-src */
        UINT32_C(0x22), /* 5: cas-rd:push-msk */
        UINT32_C(0x23), /* 6: cas-rd:push-dst */
        UINT32_C(0x3C) | (UINT32_C(3) << 14), /* 7: cas-wr(pop-sd|pop-msk) + pipe-all */
    };
    for (uint32_t k = 0U; k < 10U; k++) {
        ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_LDHI(6U, (uint16_t)k)), 0U);
        uint32_t cmp_k = (UINT32_C(4) << 21) | (4U << 16) | (7U << 11) | (UINT32_C(9) << 7) | 6U;
        uint32_t j_skip = pc;
        ft_put_ucode(rig, 0U, pc++, XL_BT(0U, cmp_k), 0U); /* patched to next case */
        ft_put_ucode(rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);
        if (k < 8U) {
            ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_ADR(2U, 0U)), 0U);
            ft_put_ucode(rig, 0U, pc++, XL_ST(IPU_MOV(8U, 3U)), case_b1[k]);
        } else if (k == 8U) {
            ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_MOV(8U, 3U)), B1_ALT_AD_WR(0x0AU));
            ft_put_ucode(rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);
        } else {
            ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_MOV(8U, 3U)), B1_ALT_AD_WR(0x19U));
            ft_put_ucode(rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);
            ft_put_ucode(rig, 0U, pc++, XL_CONT(XL_OP_NOP), B1_PIX_SRC(0U) | (UINT32_C(1) << 10));
        }
        br_to_ack[k] = pc;
        ft_put_ucode(rig, 0U, pc++, XL_BR(0U), 0U); /* patched to ack_pc */
        ft_put_ucode(rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);
        ft_put_ucode(rig, 0U, j_skip, XL_BT(pc - j_skip, cmp_k), 0U);
    }

    uint32_t ack_pc = pc;
    for (uint32_t k = 0U; k < 10U; k++) {
        ft_put_ucode(rig, 0U, br_to_ack[k], XL_BR(ack_pc - br_to_ack[k]), 0U);
    }
    /* Write spad[4] = r20 (done ack) and jump back to poll_pc */
    ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_ADR(21U, 4U)), 0U);
    ft_put_ucode(rig, 0U, pc++, XL_ST(IPU_MOV(9U, 20U)), B1_LOC_WR);
    uint32_t back_pc = pc++;
    ft_put_ucode(rig, 0U, back_pc, XL_BR((uint32_t)(poll_pc - back_pc)), 0U);
    ft_put_ucode(rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);
}

static void load_p3_pix_mult_4b_prog(const AsqRig *rig) {
    /* 4-board P3 broadcast + pixel ring + 3-stage pixel multiplier (fg/bg/matte -> soft-matte)
     * Exercises inline P3 TX/RX, pop-sd, pipe-sd, stub_pix_mult_advance (positive & negative
     * (fg-bg)*matte products!), uMISC=6 soft-matte-dbus, and AVX-512VL PIXEL cas-wr! */
    for (uint32_t s = 0U; s < 4U; s++) {
        vme_wr32(rig, ft_local(rig->base, s, FT_DEV_DISP_MEM_MODE_0), FT_DMM_FILL_DP_ACCESS_BIT);
        vme_wr32(rig, ft_local(rig->base, s, FT_DEV_DISP_MEM_MODE_0 + 1U),
                 FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PIXEL);
        vme_wr32(rig, ft_local(rig->base, s, FT_DEV_DISP_MEM_MODE_0 + 2U),
                 FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PIXEL);
        vme_wr32(rig, ft_local(rig->base, s, FT_DEV_INTERBOARD_CTRL),
                 (s == 0U) ? (FT_IB_ENABLE | FT_IB_BROADCAST) : FT_IB_ENABLE);
    }
    vme_wr32(rig, ft_mode(rig->base, 0U, 0U), UINT32_C(0xFFFFFFFF));     /* PLANE-MASK-0 (VME) */
    vme_wr32(rig, ft_mode(rig->base, 0U, 1U), UINT32_C(0x00000055));     /* DP-ALU-0: SETA (VME) */
    vme_wr32(rig, ft_mode(rig->base, 0U, 8U + 0U), UINT32_C(0xFFFFFFFF)); /* PLANE-MASK-2 */
    vme_wr32(rig, ft_mode(rig->base, 0U, 8U + 1U), UINT32_C(0x00000055)); /* DP-ALU-2: SETA bus */
    vme_wr32(rig, ft_mode(rig->base, 0U, 23U), FT_DP_DRAW_RAM_MODE);      /* RAM mode: pop pixels 0..31 from word 0 */

    /* Seed board 0 VRAM pixels 0..31 with diverse values (low & high for +/- fg-bg) */
    for (uint32_t px = 0U; px < 32U; px++) {
        uint32_t rgb = ((px * 19U + 7U) & 0xFFU) |
                       ((((255U - px * 11U) & 0xFFU)) << 8) |
                       ((((px * 31U + 5U) & 0xFFU)) << 16) |
                       (UINT32_C(0x80) << 24);
        vme_wr32(rig, ft_mode(rig->base, 1U, px), rgb);
    }
    assert(vme_rd32(rig, ft_mode(rig->base, 1U, 1U)) != 0U);

    for (uint32_t s = 0U; s < 4U; s++) {
        uint32_t pc = 0U;
        /* Read MAIN-CONTROL (0x040300) -> r3 = COMPONENT<4:3> */
        ft_put_ucode(rig, s, pc++, XL_CONT(IPU_LDHI(4U, 0x0300U)), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(IPU_MHWHI(4U, 0x0004U)), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(IPU_ADR(4U, 0U)), B1_LOC_RD);
        ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);
        ft_put_ucode(rig, s, pc++, XL_LD(3U, XL_OP_NOP), 0U);
        uint32_t ext_comp = (UINT32_C(1) << 21) | (3U << 16) | (2U << 11) | (3U << 6) | 3U;
        uint32_t div_br   = pc;
        ft_put_ucode(rig, s, pc++, XL_BT(0U, ext_comp), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);

        /* Board 0 (sender): push VRAM word 0 to src_fifo, pop 16 pixels through pix ring, P3 TX */
        ft_put_ucode(rig, s, pc++, XL_CONT(IPU_LDHI(5U, 0U)), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(IPU_MHWHI(5U, 0x5000U)), 0U); /* STRIP word 0 */
        ft_put_ucode(rig, s, pc++, XL_CONT(IPU_ADR(5U, 0U)), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), UINT32_C(0x21)); /* cas-rd:push-src */
        ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);
        /* Set dp_addr_inc = 1, dp_addr_acc = 0 */
        ft_put_ucode(rig, s, pc++, XL_CONT(IPU_LDHI(6U, 1U)), B1_ALT_AD_WR(0x0FU));
        ft_put_ucode(rig, s, pc++, XL_CONT(IPU_LDHI(6U, 0U)), B1_ALT_AD_WR(0x10U));
        ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);
        /* Prime 2-entry pixel ring: pop-sd (0x0A) + dp-agen, then pipe-sd */
        ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), UINT32_C(0x0A) | (UINT32_C(1) << 16));
        ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), UINT32_C(0x0A) | (UINT32_C(1) << 16) | (UINT32_C(1) << 14));
        /* Transmit 18 bytes (6 triplets of fg/bg/matte!) over P3 broadcast */
        ft_put_ucode(rig, s, pc++, XL_CONT(IPU_LDHI(7U, 18U)), 0U);
        ft_put_ucode(rig, s, pc++, XL_LOOP(XL_OP_NOP), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP),
                     B1_PIX_SRC(1U) | B1_PIX_P3_TX | (UINT32_C(1) << 14) | UINT32_C(0x0A) | (UINT32_C(1) << 16));
        ft_put_ucode(rig, s, pc++, XL_ENDLOOP_F(IPU_ADDI(7U, 7U, -1)), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);
        uint32_t tx_done = pc;
        ft_put_ucode(rig, s, pc++, XL_BR(0U), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);

        /* Boards 1..3 (receivers): receive 6 triplets (fg, bg, matte), emit soft-matte to PIXEL VRAM! */
        uint32_t rx_pc = pc;
        ft_put_ucode(rig, s, div_br, XL_BT(rx_pc - div_br, ext_comp), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(IPU_LDHI(8U, 32U)), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(IPU_MHWHI(8U, 0x6000U)), 0U); /* 8BIT_COMP addr 32..37 */
        ft_put_ucode(rig, s, pc++, XL_CONT(IPU_LDHI(7U, 6U)), 0U);
        ft_put_ucode(rig, s, pc++, XL_LOOP(XL_OP_NOP), 0U);
        /* RX -> fg (mult_dst=1), RX -> bg (mult_dst=2), RX -> matte (mult_dst=3) */
        ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), B1_PIX_SRC(7U) | B1_PIX_DST(1U));
        ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), B1_PIX_SRC(7U) | B1_PIX_DST(2U));
        ft_put_ucode(rig, s, pc++, XL_CONT(IPU_ADR(8U, 0U)), B1_PIX_SRC(7U) | B1_PIX_DST(3U));
        /* Write soft-matte-dbus (uMISC=6) via PIXEL cas-wr() and bump pixel addr */
        ft_put_ucode(rig, s, pc++, XL_ST(IPU_ADDI(8U, 8U, 1)), B1_MISC(6U) | UINT32_C(0x30));
        ft_put_ucode(rig, s, pc++, XL_ENDLOOP_F(IPU_ADDI(7U, 7U, -1)), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);

        /* Store pix_mult_prod (0x1C) and soft_matte_sum (0x18) into Scratchpad[0x10..0x11] */
        ft_put_ucode(rig, s, pc++, XL_MOV_FROM_EXT(10U, 0x1CU), 0U);
        ft_put_ucode(rig, s, pc++, XL_MOV_FROM_EXT(11U, 0x18U), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(IPU_LDHI(12U, 0x0010U)), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(IPU_ADR(12U, 0U)), 0U);
        ft_put_ucode(rig, s, pc++, XL_ST(IPU_MOV(13U, 10U)), B1_LOC_WR);
        ft_put_ucode(rig, s, pc++, XL_CONT(IPU_ADR(12U, 1U)), 0U);
        ft_put_ucode(rig, s, pc++, XL_ST(IPU_MOV(13U, 11U)), B1_LOC_WR);

        uint32_t end_pc = pc;
        ft_put_ucode(rig, s, tx_done, XL_BR(end_pc - tx_done), 0U);
        ft_put_ucode(rig, s, pc++, XL_BR(0U), 0U);
        ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);
    }
}

static void test_asq_jit_avx512_3way_differential(void) {
    /* 1. 1-Board 3-Way Differential Test (AVX-512VL JIT vs Baseline GPR JIT vs C Interp):
     *    - ALL 256 L1A3686 alu8 truth tables (0x00..0xFF) via 2 KiB vpternlogd stub table
     *    - ALL fast CAS-write modes (PIXEL, 8BIT_COMP, STRIP interior/edges/x_back,
     *      FILL_EXPAND, FILL_MASK, FILL_INVERSE) and src_sel 0/1/3, dst_sel 0/1, mask_sel 0/1
     *    - ALL 64 funnel shifts (rot 0..63) + ignore_first via vpshldvd / fallback
     *    - Post-write pop-sd/pop-msk + pixel pipe advance */
    {
        AsqRig rig_avx, rig_base, rig_c;
        rig_open(&rig_avx,  VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_1,
                 FT_MODE_LLE, false, false, false);
        rig_open(&rig_base, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_1,
                 FT_MODE_LLE, false, false, false);
        rig_open(&rig_c,    VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_1,
                 FT_MODE_LLE, false, false, false);

        ft_asq_test_set_exec_flags(rig_avx.board,  false, false);
        ft_asq_test_set_exec_flags(rig_base.board, false, false);
        ft_asq_test_set_jit_avx512(rig_base.board, false);
        ft_asq_test_set_exec_flags(rig_c.board,    true,  true);

        AsqRig *rigs[3] = { &rig_avx, &rig_base, &rig_c };
        for (uint32_t r = 0U; r < 3U; r++) {
            load_avx512_dp_micro_harness(rigs[r]);
            ft_start_asq_board(rigs[r], 0U, false);
        }

        uint32_t tok = 1U;

        /* Pre-load src_fifo[0], mask_fifo[0], dst_fifo[0] from seeded VRAM words 0, 1, 2 (RAM mode) */
        for (uint32_t r = 0U; r < 3U; r++) {
            vme_wr32(rigs[r], ft_mode(rigs[r]->base, 0U, 23U), FT_DP_DRAW_RAM_MODE);
            vme_wr32(rigs[r], ft_mode(rigs[r]->base, 0U, 30U), 7U);  /* src_shift = 7 */
            vme_wr32(rigs[r], ft_mode(rigs[r]->base, 0U, 31U), 19U); /* mask_shift = 19 */
            vme_wr32(rigs[r], ft_mode(rigs[r]->base, 0U, 8U + 2U), UINT32_C(0x55AA33CC)); /* FILL_A */
            vme_wr32(rigs[r], ft_mode(rigs[r]->base, 0U, 8U + 3U), UINT32_C(0xA5C35A3C)); /* FILL_B */
        }
        /* Push word 0, word 1 into src_fifo (for non-zero saved); word 2, 3 into mask_fifo; word 4 into dst_fifo */
        for (uint32_t r = 0U; r < 3U; r++) {
            drive_dp_micro_op(rigs[r], tok + 0U, UINT32_C(0x50000000) | (0U << 5), 0U, 4U);
            drive_dp_micro_op(rigs[r], tok + 1U, UINT32_C(0x50000000) | (1U << 5), 0U, 4U);
            drive_dp_micro_op(rigs[r], tok + 2U, UINT32_C(0x50000000) | (2U << 5), 0U, 5U);
            drive_dp_micro_op(rigs[r], tok + 3U, UINT32_C(0x50000000) | (3U << 5), 0U, 5U);
            drive_dp_micro_op(rigs[r], tok + 4U, UINT32_C(0x50000000) | (4U << 5), 0U, 6U);
        }
        tok += 5U;

        /* A. Exhaustive ALL 256 alu8 truth tables (0x00..0xFF) written to VRAM words 16..271!
         *    Cycle across src_sel={0+fill_b, 0+bus, 3(src_fifo), 1(zero)},
         *    dst_sel={0(VRAM), 1(dst_fifo)}, mask_sel={0(ext_mask_reg), 1(mask_fifo)},
         *    and plane_mask={0xFF, 0xDB}. */
        for (uint32_t alu8 = 0U; alu8 < 256U; alu8++) {
            uint32_t src_variant = alu8 & 3U;
            uint32_t alu_reg = alu8;
            if (src_variant == 0U) {
                alu_reg |= FT_DP_ALU_BUS_FROM_FILL_B;
            } else if (src_variant == 2U) {
                alu_reg |= (3U << FT_DP_ALU_SRC_SEL_SHIFT);
            } else if (src_variant == 3U) {
                alu_reg |= (1U << FT_DP_ALU_SRC_SEL_SHIFT);
            }
            if ((alu8 & 4U) != 0U) {
                alu_reg |= FT_DP_ALU_DST_SEL;
            }
            if ((alu8 & 8U) != 0U) {
                alu_reg |= FT_DP_ALU_MASK_SEL;
            }
            uint32_t pmask    = ((alu8 & 16U) != 0U) ? UINT32_C(0x000000DB) : UINT32_C(0xFFFFFFFF);
            uint32_t word_idx = 16U + alu8;
            uint32_t mem_addr = ((uint32_t)FT_ADDR_MODE_STRIP << 28) | (word_idx << 5) | 5U;
            uint32_t bus_data = (alu8 * 0x01010101U) ^ UINT32_C(0x13579BDF);
            uint32_t op_kind  = ((alu8 & 32U) != 0U) ? (alu8 & 3U) : 0U;
            for (uint32_t r = 0U; r < 3U; r++) {
                vme_wr32(rigs[r], ft_mode(rigs[r]->base, 0U, 8U + 0U), pmask);
                vme_wr32(rigs[r], ft_mode(rigs[r]->base, 0U, 8U + 1U), alu_reg);
                drive_dp_micro_op(rigs[r], tok, mem_addr, bus_data, op_kind);
            }
            tok++;
        }

        /* B. All fast CAS-write modes: PIXEL, 8BIT_COMP (all 4 comp lanes), STRIP (x_back=0/1 + edges
         *    + SETA interior fast-paths for fill_b/bus/src_fifo), FILL_EXPAND, FILL_MASK, FILL_INVERSE,
         *    plus post-write pop-sd|pop-msk (op_kind=7). Written to VRAM words 272..319. */
        for (uint32_t r = 0U; r < 3U; r++) {
            vme_wr32(rigs[r], ft_mode(rigs[r]->base, 0U, 8U + 0U), UINT32_C(0x000000ED));
            vme_wr32(rigs[r], ft_mode(rigs[r]->base, 0U, 8U + 1U), 0x66U); /* XOR bus */
        }
        for (uint32_t pix = 0U; pix < 32U; pix++) {
            uint32_t widx = 272U + (pix & 3U);
            uint32_t addr = ((uint32_t)FT_ADDR_MODE_PIXEL << 28) | (widx << 5) | pix;
            for (uint32_t r = 0U; r < 3U; r++) {
                drive_dp_micro_op(rigs[r], tok, addr, (pix * 17U + 3U) & 0xFFU, 0U);
            }
            tok++;
        }
        /* 8BIT_COMP across all 4 byte-lane selects in addr_gen_ctrl<23:22> */
        for (uint32_t lane = 0U; lane < 4U; lane++) {
            uint32_t addr = ((uint32_t)FT_ADDR_MODE_8BIT_COMP << 28) | ((276U + lane) << 5) | (lane * 7U);
            for (uint32_t r = 0U; r < 3U; r++) {
                drive_dp_micro_op(rigs[r], tok, 0U, lane << 22, 8U);
                drive_dp_micro_op(rigs[r], tok + 1U, addr, UINT32_C(0xA1B2C3D4), 0U);
            }
            tok += 2U;
        }
        /* STRIP x_back=1 with first/last edges (op_kind 1, 2, 3) */
        for (uint32_t sub = 1U; sub <= 3U; sub++) {
            uint32_t addr = ((uint32_t)FT_ADDR_MODE_STRIP << 28) | ((280U + sub) << 5) | 27U;
            for (uint32_t r = 0U; r < 3U; r++) {
                drive_dp_micro_op(rigs[r], tok, 0U, UINT32_C(1) << 18, 8U); /* x_back=1 */
                drive_dp_micro_op(rigs[r], tok + 1U, addr, 0x7EU, sub);
            }
            tok += 2U;
        }
        /* Reset addr_gen_ctrl = 0; test STRIP+SETA interior fast-paths (fill_b, !fill_b bus, src_fifo) */
        static const uint32_t k_seta_alus[3] = {
            0x55U | FT_DP_ALU_BUS_FROM_FILL_B,
            0x55U,
            0x55U | (3U << FT_DP_ALU_SRC_SEL_SHIFT)
        };
        for (uint32_t i = 0U; i < 3U; i++) {
            uint32_t addr = ((uint32_t)FT_ADDR_MODE_STRIP << 28) | ((284U + i) << 5);
            for (uint32_t r = 0U; r < 3U; r++) {
                drive_dp_micro_op(rigs[r], tok, 0U, 0U, 8U);
                vme_wr32(rigs[r], ft_mode(rigs[r]->base, 0U, 8U + 0U), UINT32_C(0xFFFFFFFF));
                vme_wr32(rigs[r], ft_mode(rigs[r]->base, 0U, 8U + 1U), k_seta_alus[i]);
                drive_dp_micro_op(rigs[r], tok + 1U, addr, 0x3DU, 0U);
            }
            tok += 2U;
        }
        /* FILL_EXPAND (13), FILL_MASK (14), FILL_INVERSE (15) + post-write pop (op_kind=7) */
        static const uint32_t k_fill_modes[3] = {
            FT_ADDR_MODE_FILL_EXPAND, FT_ADDR_MODE_FILL_MASK, FT_ADDR_MODE_FILL_INVERSE
        };
        for (uint32_t i = 0U; i < 3U; i++) {
            uint32_t addr = (k_fill_modes[i] << 28) | (288U + i);
            for (uint32_t r = 0U; r < 3U; r++) {
                vme_wr32(rigs[r], ft_mode(rigs[r]->base, 0U, 8U + 0U), UINT32_C(0x000000F5));
                vme_wr32(rigs[r], ft_mode(rigs[r]->base, 0U, 8U + 1U), 0x3AU); /* non-SETA ALU */
                drive_dp_micro_op(rigs[r], tok, addr, UINT32_C(0xC3A5F00F), (i == 2U) ? 7U : 0U);
            }
            tok++;
        }

        /* C. Exhaustive ALL 64 funnel shifts (rot 0..63) + ignore_first via cas-rd:push-src (vpshldvd!)
         *    Read seeded words 0 & 1 with rot=0..63, then BITBLT (src_sel=3, SETA) to words 320..383! */
        for (uint32_t r = 0U; r < 3U; r++) {
            vme_wr32(rigs[r], ft_mode(rigs[r]->base, 0U, 23U), 0U); /* FIFO mode */
            vme_wr32(rigs[r], ft_mode(rigs[r]->base, 0U, 8U + 0U), UINT32_C(0xFFFFFFFF));
            vme_wr32(rigs[r], ft_mode(rigs[r]->base, 0U, 8U + 1U),
                     0x55U | (3U << FT_DP_ALU_SRC_SEL_SHIFT));
        }
        for (uint32_t rot = 0U; rot < 64U; rot++) {
            uint32_t shift_reg = rot | 0x40U; /* ignore_first=1 on first push -> primes saved! */
            uint32_t wr_addr   = ((uint32_t)FT_ADDR_MODE_STRIP << 28) | ((320U + rot) << 5);
            for (uint32_t r = 0U; r < 3U; r++) {
                vme_wr32(rigs[r], ft_mode(rigs[r]->base, 0U, 30U), shift_reg);
                drive_dp_micro_op(rigs[r], tok + 0U, ((uint32_t)FT_ADDR_MODE_STRIP << 28) | (0U << 5), 0U, 4U);
                drive_dp_micro_op(rigs[r], tok + 1U, ((uint32_t)FT_ADDR_MODE_STRIP << 28) | (1U << 5), 0U, 4U);
                /* cas-wr(pop-sd) so src_rd_ptr advances cleanly after BITBLT read */
                drive_dp_micro_op(rigs[r], tok + 2U, wr_addr, 0U, 7U);
            }
            tok += 3U;
        }

        /* Compare ALL 384 VRAM words (12,288 pixels), scratchpad, and ASQ regs bit-exactly! */
        assert_board_regs_and_mem_bit_exact(&rig_avx,  &rig_c, 0U, 16U, 384U * 32U, "AVX512-DP-vs-C");
        assert_board_regs_and_mem_bit_exact(&rig_base, &rig_c, 0U, 16U, 384U * 32U, "BaseJIT-DP-vs-C");

        /* Verify capability gating & strict W^X */
        bool avx_vl = false, avx_vbmi2 = false, base_vl = true, base_vbmi2 = true;
        ft_asq_test_get_jit_caps(rig_avx.board,  &avx_vl,  &avx_vbmi2);
        ft_asq_test_get_jit_caps(rig_base.board, &base_vl, &base_vbmi2);
        assert(!base_vl && !base_vbmi2);
        const char *accel = getenv("IVORY_ACCEL");
        if (accel != NULL && (strcmp(accel, "portable") == 0 ||
                              strcmp(accel, "avx2") == 0 ||
                              strcmp(accel, "baseline") == 0)) {
            assert(!avx_vl && !avx_vbmi2);
        }
#if defined(__linux__)
        FILE *mf = fopen("/proc/self/maps", "r");
        assert(mf != NULL);
        char line[512];
        while (fgets(line, sizeof(line), mf) != NULL) {
            char *sp = strchr(line, ' ');
            if (sp != NULL && sp[1] == 'r' && sp[2] == 'w' && sp[3] == 'x') {
                fprintf(stderr, "FATAL: Found forbidden RWX VMA in /proc/self/maps: %s", line);
                fclose(mf);
                abort();
            }
        }
        fclose(mf);
#endif
        rig_close(&rig_avx);
        rig_close(&rig_base);
        rig_close(&rig_c);
    }

    /* 2. 4-Board P3 Broadcast + Pixel Ring + 3-Stage Pixel Multiplier (Soft-Matte) 3-Way Check */
    {
        AsqRig rig_avx, rig_base, rig_c;
        rig_open(&rig_avx,  VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_4,
                 FT_MODE_LLE, false, false, false);
        rig_open(&rig_base, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_4,
                 FT_MODE_LLE, false, false, false);
        rig_open(&rig_c,    VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_4,
                 FT_MODE_LLE, false, false, false);

        ft_asq_test_set_exec_flags(rig_avx.board,  false, false);
        ft_asq_test_set_exec_flags(rig_base.board, false, false);
        ft_asq_test_set_jit_avx512(rig_base.board, false);
        ft_asq_test_set_exec_flags(rig_c.board,    true,  true);

        load_p3_pix_mult_4b_prog(&rig_avx);
        load_p3_pix_mult_4b_prog(&rig_base);
        load_p3_pix_mult_4b_prog(&rig_c);

        ft_start_asq_all(&rig_avx);
        ft_start_asq_all(&rig_base);
        ft_start_asq_all(&rig_c);

        for (uint32_t step = 0U; step < 8U; step++) {
            vme_framethrower_step_cycles(rig_avx.board,  64U);
            vme_framethrower_step_cycles(rig_base.board, 64U);
            for (uint32_t c = 0U; c < 64U; c++) {
                vme_framethrower_step_cycles(rig_c.board, 1U);
            }
        }

        /* Confirm non-trivial soft-matte results were actually computed & written */
        assert(vme_rd32(&rig_c, ft_local(rig_c.base, 1U, 0x0010U)) != 0U ||
               vme_rd32(&rig_c, ft_local(rig_c.base, 1U, 0x0011U)) != 0U);
        for (uint32_t b = 0U; b < 4U; b++) {
            assert_board_regs_and_mem_bit_exact(&rig_avx,  &rig_c, b, 32U, 64U, "4B-P3-PixMult-AVX512-vs-C");
            assert_board_regs_and_mem_bit_exact(&rig_base, &rig_c, b, 32U, 64U, "4B-P3-PixMult-BaseJIT-vs-C");
        }

        rig_close(&rig_avx);
        rig_close(&rig_base);
        rig_close(&rig_c);
    }

    printf("  [PASS] test_asq_jit_avx512_3way_differential (256 alu8, all CAS modes, 64 funnel shifts, 4B P3+SoftMatte, 0 RWX)\n");
}

static void test_asq_fill_mask_ras_wr_ext1_preempt(void) {
    /* Regression test for Genera 1-pixel blue cursor trail on FrameThrower LLE:
     * Genera's mouse cursor draw/erase loop (opcode 0x0F @ 0x2042..0x2043 / 0x204A..0x204B)
     * issues `st ; ddep/dext ... [ras-wr]` followed by `mov/sob [cas-wr]` in FILL-MASK
     * mode (mode 14 = 0xE) WITHOUT uNO-PREEMPT. When an EXT1 Sync ISR preempts in that
     * exact 1-cycle window and runs `st ; ... [loc-wr]` (e.g. sync program toggling
     * FT_DEV_VIDEO_CONFIG 0x40380 = 0x084073B0 / 0x084053B0), the local-device store
     * MUST NOT clobber the latched RAS-WR fill write-mask (`asq->last_ad_bus_val`). */
    const uint32_t k_words        = 32U;
    const uint32_t k_cursor_mask  = UINT32_C(0x000000FF); /* pixels 0..7 lit */
    const uint32_t k_vc_poison    = UINT32_C(0x084073B0); /* exact live VIDEO-CONFIG leak */
    const uint32_t k_done_magic   = UINT32_C(0x12345678);

    AsqRig rig_avx, rig_base, rig_c;
    rig_open(&rig_avx,  VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_1,
             FT_MODE_LLE, false, false, false);
    rig_open(&rig_base, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_1,
             FT_MODE_LLE, false, false, false);
    rig_open(&rig_c,    VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_1,
             FT_MODE_LLE, false, false, false);

    ft_asq_test_set_exec_flags(rig_avx.board,  false, false);
    ft_asq_test_set_exec_flags(rig_base.board, false, false);
    ft_asq_test_set_jit_avx512(rig_base.board, false);
    ft_asq_test_set_exec_flags(rig_c.board,    true,  true);

    AsqRig *rigs[3] = { &rig_avx, &rig_base, &rig_c };
    uint32_t cas_wr_pc = 0U;

    for (uint32_t r = 0U; r < 3U; r++) {
        AsqRig *rig = rigs[r];

        /* Configure MODE-0 (DP regs) and MODE-1 (PIXEL VRAM access) */
        vme_wr32(rig, ft_local(rig->base, 0U, FT_DEV_DISP_MEM_MODE_0),
                 FT_DMM_MODE_ENABLE_BIT | FT_DMM_FILL_DP_ACCESS_BIT);
        vme_wr32(rig, ft_local(rig->base, 0U, FT_DEV_DISP_MEM_MODE_0 + 1U),
                 FT_DMM_MODE_ENABLE_BIT | FT_ADDR_MODE_PIXEL);
        vme_wr32(rig, ft_mode(rig->base, 0U, 0U), UINT32_C(0xFFFFFFFF)); /* PLANE-MASK-0 (VME) */
        vme_wr32(rig, ft_mode(rig->base, 0U, 1U), UINT32_C(0x00000055)); /* DP-ALU-0: SETA (VME) */

        /* Configure DP Process 2: Plane Mask = 0xAF, ALU = 0x66 (XOR, Fill A), Fill A = 0xFF */
        vme_wr32(rig, ft_mode(rig->base, 0U, 8U + 0U), UINT32_C(0x000000AF));
        vme_wr32(rig, ft_mode(rig->base, 0U, 8U + 1U), UINT32_C(0x00000066));
        vme_wr32(rig, ft_mode(rig->base, 0U, 8U + 2U), UINT32_C(0xFFFFFFFF));

        /* Clear target VRAM words 0..31 and scratchpad result slots */
        for (uint32_t w = 0U; w < k_words; w++) {
            for (uint32_t p = 0U; p < 32U; p++) {
                vme_wr32(rig, ft_mode(rig->base, 1U, w * 32U + p), 0U);
            }
        }
        vme_wr32(rig, ft_local(rig->base, 0U, 0x0010U), 0U); /* done flag */
        vme_wr32(rig, ft_local(rig->base, 0U, 0x0011U), 0U); /* exact cas_wr_pc hit count */

        uint32_t pc = 0U;
        /* Set .ibr = 0x80000100 */
        ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_LDHI(0U, 0x0100U)), 0U);
        ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_MHWHI(0U, 0x8000U)), 0U);
        ft_put_ucode(rig, 0U, pc++, XL_MOV_TO_IBR(0U), 0U);

        /* Set sync-timing (reg 2): SYNC_OFF=24<<16 | SYNC_ON=46 (23 cycles/IRQ, prime > ISR len!) */
        ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_LDHI(1U, 46U)), 0U);
        ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_MHWHI(1U, 24U)), 0U);
        ft_put_ucode(rig, 0U, pc++, XL_MOV_TO_EXT(1U, 2U), 0U);
        /* Set sync-control (reg 0): INTR_ON = 12, RESET-SYNC = 0 */
        ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_LDHI(1U, 12U)), 0U);
        ft_put_ucode(rig, 0U, pc++, XL_MOV_TO_EXT(1U, 0U), 0U);

        /* r1 = 0xE0000000 (FT_ADDR_MODE_FILL_MASK, word 0), r2 = k_cursor_mask, r3 = k_words */
        ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_LDHI(1U, 0x0000U)), 0U);
        ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_MHWHI(1U, 0xE000U)), 0U);
        ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_LDHI(2U, (uint16_t)(k_cursor_mask & 0xFFFFU))), 0U);
        ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_LDHI(3U, (uint16_t)k_words)), 0U);

        /* Enable EXT1 (SSR<26>=MEN, SSR<25>=EXT1EN) */
        ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_LDHI(0U, 0U)), 0U);
        ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_MHWHI(0U, 0x0600U)), 0U);
        ft_put_ucode(rig, 0U, pc++, XL_MOV_TO_SSR(0U), 0U);

        /* 5-cycle FILL-MASK loop: adr -> st [ras-wr] -> [cas-wr] -> addi r1 -> endloop.f */
        ft_put_ucode(rig, 0U, pc++, XL_LOOP(XL_OP_NOP), 0U);
        ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_ADR(1U, 0U)), 0U);
        ft_put_ucode(rig, 0U, pc++, XL_ST(IPU_MOV(2U, 2U)), UINT32_C(0x04)); /* ras-wr */
        cas_wr_pc = pc;
        ft_put_ucode(rig, 0U, pc++, XL_CONT(XL_OP_NOP), UINT32_C(0x30));     /* cas-wr */
        ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_ADDI(1U, 1U, 1)), 0U);
        ft_put_ucode(rig, 0U, pc++, XL_ENDLOOP_F(IPU_ADDI(3U, 3U, -1)), 0U); /* loop while --r3 != 0 */
        ft_put_ucode(rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);

        /* Disable EXT1, write done flag to Spad[0x0010], park */
        ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_LDHI(0U, 0U)), 0U);
        ft_put_ucode(rig, 0U, pc++, XL_MOV_TO_SSR(0U), 0U);
        ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_LDHI(4U, 0x0010U)), 0U);
        ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_ADR(4U, 0U)), 0U);
        ft_put_ucode(rig, 0U, pc++, XL_CONT(IPU_LDHI(5U, (uint16_t)(k_done_magic & 0xFFFFU))), 0U);
        ft_put_ucode(rig, 0U, pc++, XL_ST(IPU_MHWHI(5U, (uint16_t)(k_done_magic >> 16))), B1_LOC_WR);
        ft_put_ucode(rig, 0U, pc++, XL_BR(0U), 0U);
        ft_put_ucode(rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);

        /* Vector trampoline @0x100..0x11F: br 0x140 + ovneut ; swbank r24 (like real 0x7F84..0x7F85) */
        for (uint32_t v = 0U; v < 8U; v++) {
            uint32_t va = 0x100U + v * 4U;
            ft_put_ucode(rig, 0U, va + 0U, XL_BR(0x140U - va), 0U);
            ft_put_ucode(rig, 0U, va + 1U, UINT32_C(0x0BF8E7E0), 0U); /* ovneut ; swbank r24 */
        }

        /* Level-1 EXT1 ISR @0x140 (mirrors real 0x6F88..0x6FA4 + sync program VIDEO-CONFIG write):
         *   1. Save .adr into r25 (`mov r25, .adr`), ack EXT1 + precharge
         *   2. Check if interrupted .iea == cas_wr_pc; if so increment Spad[0x0011] via r20
         *   3. Execute `st ; mov r29, r29 [loc-wr]` writing 0x084073B0 to FT_DEV_VIDEO_CONFIG (0x40380)
         *   4. Restore .adr/.psr (`ldpsrad r25, r24`), `rfi0`, `rfi1 ; ad.adr` */
        uint32_t ipc = 0x140U;
        ft_put_ucode(rig, 0U, ipc++, UINT32_C(0x06F98FE0), 0U); /* mov r25, .adr */
        ft_put_ucode(rig, 0U, ipc++, XL_CONT(XL_OP_NOP), B1_SYNC_ACK | UINT32_C(0x05)); /* precharge + sync-ack */
        /* Read .iea into r21 (`mov r21, .iea`: op3=3, ra=21, ext2=11) */
        ft_put_ucode(rig, 0U, ipc++,
                     (UINT32_C(3) << 21) | (UINT32_C(21) << 16) | (UINT32_C(11) << 11), 0U);
        ft_put_ucode(rig, 0U, ipc++, XL_CONT(IPU_LDHI(22U, (uint16_t)cas_wr_pc)), 0U);
        uint32_t skip_cnt_pc = ipc++;
        ft_put_ucode(rig, 0U, skip_cnt_pc,
                     XL_BT(6U, IPU_SUBC0(22U, 21U, 22U)), 0U); /* if iea != cas_wr_pc -> skip */
        ft_put_ucode(rig, 0U, ipc++, XL_CONT(XL_OP_NOP), 0U);
        ft_put_ucode(rig, 0U, ipc++, XL_CONT(IPU_ADDI(20U, 20U, 1)), 0U);
        ft_put_ucode(rig, 0U, ipc++, XL_CONT(IPU_LDHI(28U, 0x0011U)), 0U);
        ft_put_ucode(rig, 0U, ipc++, XL_CONT(IPU_ADR(28U, 0U)), 0U);
        ft_put_ucode(rig, 0U, ipc++, XL_ST(IPU_MOV(20U, 20U)), B1_LOC_WR);
        /* Write k_vc_poison (0x084073B0) to FT_DEV_VIDEO_CONFIG (0x00040380) via st [loc-wr] */
        ft_put_ucode(rig, 0U, ipc++, XL_CONT(IPU_LDHI(28U, 0x0380U)), 0U);
        ft_put_ucode(rig, 0U, ipc++, XL_CONT(IPU_MHWHI(28U, 0x0004U)), 0U);
        ft_put_ucode(rig, 0U, ipc++, XL_CONT(IPU_ADR(28U, 0U)), 0U);
        ft_put_ucode(rig, 0U, ipc++, XL_CONT(IPU_LDHI(29U, (uint16_t)(k_vc_poison & 0xFFFFU))), 0U);
        ft_put_ucode(rig, 0U, ipc++, XL_CONT(IPU_MHWHI(29U, (uint16_t)(k_vc_poison >> 16))), 0U);
        ft_put_ucode(rig, 0U, ipc++, XL_ST(IPU_MOV(29U, 29U)), B1_LOC_WR);
        /* Restore .adr/.psr and return from interrupt (restoring ad_reg via ad.adr) */
        ft_put_ucode(rig, 0U, ipc++, UINT32_C(0x06F99FF8), 0U); /* ldpsrad r25, r24 */
        ft_put_ucode(rig, 0U, ipc++, XL_RFI0, 0U);
        ft_put_ucode(rig, 0U, ipc++, XL_RFI1, 0U);              /* rfi1 ; ad.adr */

        ft_start_asq_board(rig, 0U, false);
    }

    for (uint32_t step = 0U; step < 30U; step++) {
        vme_framethrower_step_cycles(rig_avx.board,  64U);
        vme_framethrower_step_cycles(rig_base.board, 64U);
        for (uint32_t c = 0U; c < 64U; c++) {
            vme_framethrower_step_cycles(rig_c.board, 1U);
        }
    }

    for (uint32_t r = 0U; r < 3U; r++) {
        AsqRig *rig = rigs[r];
        assert(vme_rd32(rig, ft_local(rig->base, 0U, 0x0010U)) == k_done_magic);
        uint32_t exact_hits = vme_rd32(rig, ft_local(rig->base, 0U, 0x0011U));
        assert(exact_hits >= 1U); /* Proves EXT1 actually preempted right between ras-wr & cas-wr! */

        uint32_t vc = vme_rd32(rig, ft_local(rig->base, 0U, FT_DEV_VIDEO_CONFIG));
        assert((vc & UINT32_C(0x00FFFFFF)) == (k_vc_poison & UINT32_C(0x00FFFFFF)));

        for (uint32_t w = 0U; w < k_words; w++) {
            for (uint32_t p = 0U; p < 32U; p++) {
                uint32_t got = vme_rd32(rig, ft_mode(rig->base, 1U, w * 32U + p)) & 0xFFU;
                uint32_t exp = (p < 8U) ? 0xAFU : 0x00U;
                if (got != exp) {
                    fprintf(stderr,
                            "FAIL fill_mask_ras_wr_ext1_preempt (engine=%u word=%u pix=%u): "
                            "got=0x%02X exp=0x%02X (exact_hits=%u)\n",
                            r, w, p, got, exp, exact_hits);
                    abort();
                }
            }
        }
    }

    assert_board_regs_and_mem_bit_exact(&rig_avx,  &rig_c, 0U, 32U, k_words * 32U, "FillMask-EXT1-AVX512-vs-C");
    assert_board_regs_and_mem_bit_exact(&rig_base, &rig_c, 0U, 32U, k_words * 32U, "FillMask-EXT1-BaseJIT-vs-C");

    rig_close(&rig_avx);
    rig_close(&rig_base);
    rig_close(&rig_c);
    printf("  [PASS] test_asq_fill_mask_ras_wr_ext1_preempt (EXT1 loc-wr between st[ras-wr] & cas-wr, 3-way bit-exact)\n");
}

static void test_asq_4b_barrier_race_and_p3_stall_ext1(void) {
    /* Regression test for two 4-board FrameThrower LLE multi-board issues:
     *   A) Staggered 4-board wired-OR barrier (FT_DEV_INTERBOARD_CTRL 0x40340):
     *      When boards run out of lockstep with asymmetric work between barriers,
     *      accessing FT_DEV_INTERBOARD_CTRL must immediately break multi-cycle
     *      bursts and engage 1-cycle interleaved stepping so no board can lap a
     *      wired-OR HSx-OUT/HSx-IN barrier phase and deadlock sibling boards.
     *   B) P3_WAIT_RX preemption by EXT1 Sync IRQ (pixel §13.4):
     *      A board stalled in FT_RUN_P3_WAIT_RX waiting on P3 interboard data
     *      must still take approved EXT1 Sync interrupts (uNO-PREEMPT=0) and
     *      resume cleanly to receive the P3 byte once transmitted. */
    const uint32_t k_rounds     = 8U;
    const uint32_t k_done_magic = UINT32_C(0x5A5A0008);

    /* IPU logical helpers (top3=5, bit10=0): ext=0xE AND, 0xD ANDN, 0x8 OR */
    #define FT_IPU_AND(rd, ra, rb)  ((UINT32_C(5) << 21) | (((uint32_t)(ra) & 31U) << 16) | \
                                     (((uint32_t)(rd) & 31U) << 11) | (UINT32_C(0xE) << 6) | ((uint32_t)(rb) & 31U))
    #define FT_IPU_ANDN(rd, ra, rb) ((UINT32_C(5) << 21) | (((uint32_t)(ra) & 31U) << 16) | \
                                     (((uint32_t)(rd) & 31U) << 11) | (UINT32_C(0xD) << 6) | ((uint32_t)(rb) & 31U))
    #define FT_IPU_OR(rd, ra, rb)   ((UINT32_C(5) << 21) | (((uint32_t)(ra) & 31U) << 16) | \
                                     (((uint32_t)(rd) & 31U) << 11) | (UINT32_C(0x8) << 6) | ((uint32_t)(rb) & 31U))

    /* Part A: Staggered 4-board 2-phase wired-OR barrier across AVX-512VL JIT, Base JIT & C */
    {
        AsqRig rig_avx, rig_base, rig_c;
        rig_open(&rig_avx,  VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_4,
                 FT_MODE_LLE, false, false, false);
        rig_open(&rig_base, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_4,
                 FT_MODE_LLE, false, false, false);
        rig_open(&rig_c,    VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_4,
                 FT_MODE_LLE, false, false, false);

        ft_asq_test_set_exec_flags(rig_avx.board,  false, false);
        ft_asq_test_set_exec_flags(rig_base.board, false, false);
        ft_asq_test_set_jit_avx512(rig_base.board, false);
        ft_asq_test_set_exec_flags(rig_c.board,    true,  true);

        AsqRig *rigs[3] = { &rig_avx, &rig_base, &rig_c };
        const uint16_t stagger[4] = { 10U, 35U, 70U, 115U }; /* deliberately > 64-cycle burst! */

        for (uint32_t r = 0U; r < 3U; r++) {
            AsqRig *rig = rigs[r];
            for (uint32_t s = 0U; s < 4U; s++) {
                /* Initialize IB with FT_IB_ENABLE | HS2-OUT(bit 25) | HS1-OUT(bit 23) */
                vme_wr32(rig, ft_local(rig->base, s, FT_DEV_INTERBOARD_CTRL),
                         FT_IB_ENABLE | (UINT32_C(1) << 25) | (UINT32_C(1) << 23));
                vme_wr32(rig, ft_local(rig->base, s, 0x0010U), 0U);

                uint32_t pc = 0U;
                /* r1 = 0x00040340 (FT_DEV_INTERBOARD_CTRL)
                 * r2 = 1<<25 (HS2-OUT), r3 = 1<<26 (HS2-IN)
                 * r4 = 1<<23 (HS1-OUT), r5 = 1<<24 (HS1-IN)
                 * r6 = k_rounds, r7 = base IB (FT_IB_ENABLE | HS2-OUT | HS1-OUT) */
                ft_put_ucode(rig, s, pc++, XL_CONT(IPU_LDHI(1U, 0x0340U)), 0U);
                ft_put_ucode(rig, s, pc++, XL_CONT(IPU_MHWHI(1U, 0x0004U)), 0U);
                ft_put_ucode(rig, s, pc++, XL_CONT(IPU_LDHI(2U, 0U)), 0U);
                ft_put_ucode(rig, s, pc++, XL_CONT(IPU_MHWHI(2U, 0x0200U)), 0U); /* 1<<25 */
                ft_put_ucode(rig, s, pc++, XL_CONT(IPU_LDHI(3U, 0U)), 0U);
                ft_put_ucode(rig, s, pc++, XL_CONT(IPU_MHWHI(3U, 0x0400U)), 0U); /* 1<<26 */
                ft_put_ucode(rig, s, pc++, XL_CONT(IPU_LDHI(4U, 0U)), 0U);
                ft_put_ucode(rig, s, pc++, XL_CONT(IPU_MHWHI(4U, 0x0080U)), 0U); /* 1<<23 */
                ft_put_ucode(rig, s, pc++, XL_CONT(IPU_LDHI(5U, 0U)), 0U);
                ft_put_ucode(rig, s, pc++, XL_CONT(IPU_MHWHI(5U, 0x0100U)), 0U); /* 1<<24 */
                ft_put_ucode(rig, s, pc++, XL_CONT(IPU_LDHI(6U, (uint16_t)k_rounds)), 0U);
                ft_put_ucode(rig, s, pc++, XL_CONT(IPU_LDHI(7U, 0U)), 0U);
                ft_put_ucode(rig, s, pc++, XL_CONT(IPU_MHWHI(7U, 0x0A80U)), 0U); /* EN|HS2|HS1 */

                uint32_t round_pc = pc;
                /* Asymmetric per-board spin work (forces boards out of lockstep & past 64c burst) */
                ft_put_ucode(rig, s, pc++, XL_CONT(IPU_LDHI(8U, stagger[s])), 0U);
                ft_put_ucode(rig, s, pc++, XL_LOOP(XL_OP_NOP), 0U);
                ft_put_ucode(rig, s, pc++, XL_ENDLOOP_F(IPU_ADDI(8U, 8U, -1)), 0U);
                ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);

                /* Barrier Phase 1: clear HS2-OUT (keep HS1-OUT=1), wait HS2-IN == 0 */
                ft_put_ucode(rig, s, pc++, XL_CONT(IPU_ADR(1U, 0U)), 0U);
                ft_put_ucode(rig, s, pc++, XL_ST(FT_IPU_ANDN(9U, 7U, 2U)), B1_LOC_WR);
                uint32_t wait_hs2_pc = pc;
                ft_put_ucode(rig, s, pc++, XL_CONT(IPU_ADR(1U, 0U)), B1_LOC_RD);
                ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);
                ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);
                ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);
                ft_put_ucode(rig, s, pc++, XL_LD(10U, XL_OP_NOP), 0U);
                ft_put_ucode(rig, s, pc++, XL_BF(3U, FT_IPU_AND(11U, 10U, 3U)), 0U);
                ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);
                uint32_t br_hs2 = pc++;
                ft_put_ucode(rig, s, br_hs2, XL_BR((uint32_t)(wait_hs2_pc - br_hs2)), 0U);
                ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);

                /* Barrier Phase 2: set HS2-OUT=1 & clear HS1-OUT=0, wait HS1-IN == 0 */
                ft_put_ucode(rig, s, pc++, XL_CONT(IPU_ADR(1U, 0U)), 0U);
                ft_put_ucode(rig, s, pc++, XL_ST(FT_IPU_ANDN(9U, 7U, 4U)), B1_LOC_WR);
                uint32_t wait_hs1_pc = pc;
                ft_put_ucode(rig, s, pc++, XL_CONT(IPU_ADR(1U, 0U)), B1_LOC_RD);
                ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);
                ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);
                ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);
                ft_put_ucode(rig, s, pc++, XL_LD(10U, XL_OP_NOP), 0U);
                ft_put_ucode(rig, s, pc++, XL_BF(3U, FT_IPU_AND(11U, 10U, 5U)), 0U);
                ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);
                uint32_t br_hs1 = pc++;
                ft_put_ucode(rig, s, br_hs1, XL_BR((uint32_t)(wait_hs1_pc - br_hs1)), 0U);
                ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);

                /* Restore HS1-OUT=1 & HS2-OUT=1, decrement round counter */
                ft_put_ucode(rig, s, pc++, XL_CONT(IPU_ADR(1U, 0U)), 0U);
                ft_put_ucode(rig, s, pc++, XL_ST(IPU_MOV(7U, 7U)), B1_LOC_WR);
                ft_put_ucode(rig, s, pc++, XL_BF(3U, IPU_ADDI(6U, 6U, -1)), 0U);
                ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);
                uint32_t br_rnd = pc++;
                ft_put_ucode(rig, s, br_rnd, XL_BR((uint32_t)(round_pc - br_rnd)), 0U);
                ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);

                /* Done: write k_done_magic to Spad[0x0010] and park */
                ft_put_ucode(rig, s, pc++, XL_CONT(IPU_LDHI(12U, 0x0010U)), 0U);
                ft_put_ucode(rig, s, pc++, XL_CONT(IPU_ADR(12U, 0U)), 0U);
                ft_put_ucode(rig, s, pc++, XL_CONT(IPU_LDHI(13U, (uint16_t)(k_done_magic & 0xFFFFU))), 0U);
                ft_put_ucode(rig, s, pc++, XL_ST(IPU_MHWHI(13U, (uint16_t)(k_done_magic >> 16))), B1_LOC_WR);
                ft_put_ucode(rig, s, pc++, XL_BR(0U), 0U);
                ft_put_ucode(rig, s, pc++, XL_CONT(XL_OP_NOP), 0U);
            }
            ft_start_asq_all(rig);
        }

        for (uint32_t step = 0U; step < 60U; step++) {
            vme_framethrower_step_cycles(rig_avx.board,  128U);
            vme_framethrower_step_cycles(rig_base.board, 128U);
            for (uint32_t c = 0U; c < 128U; c++) {
                vme_framethrower_step_cycles(rig_c.board, 1U);
            }
        }

        for (uint32_t r = 0U; r < 3U; r++) {
            for (uint32_t s = 0U; s < 4U; s++) {
                uint32_t done_v = vme_rd32(rigs[r], ft_local(rigs[r]->base, s, 0x0010U));
                if (done_v != k_done_magic) {
                    fprintf(stderr, "FAIL 4B barrier race (engine=%u slot=%u): Spad[0x10]=0x%08X\n",
                            r, s, done_v);
                    abort();
                }
            }
        }

        rig_close(&rig_avx);
        rig_close(&rig_base);
        rig_close(&rig_c);
    }

    /* Part B: P3_WAIT_RX board still services EXT1 Sync IRQs and resumes when data arrives */
    {
        AsqRig rig;
        rig_open(&rig, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_4,
                 FT_MODE_LLE, false, false, false);

        for (uint32_t s = 0U; s < 4U; s++) {
            vme_wr32(&rig, ft_local(rig.base, s, FT_DEV_INTERBOARD_CTRL), FT_IB_ENABLE | FT_IB_BROADCAST);
            vme_wr32(&rig, ft_local(rig.base, s, 0x0010U), 0U);
            vme_wr32(&rig, ft_local(rig.base, s, 0x0011U), 0U);
        }

        /* Board 0: arm EXT1 (period 30 cycles), then execute P3 RX stall `nop [pix(p3-rx->fg)]`,
         * then write 0xBEEF0001 to Spad[0x0010] once the P3 byte arrives. */
        uint32_t pc = 0U;
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(0U, 0x0100U)), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_MHWHI(0U, 0x8000U)), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_MOV_TO_IBR(0U), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(1U, 60U)), 0U);      /* SYNC_ON=60 (30 cyc) */
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_MHWHI(1U, 30U)), 0U);     /* SYNC_OFF=30 */
        ft_put_ucode(&rig, 0U, pc++, XL_MOV_TO_EXT(1U, 2U), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(1U, 10U)), 0U);      /* INTR_ON=10 */
        ft_put_ucode(&rig, 0U, pc++, XL_MOV_TO_EXT(1U, 0U), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(0U, 0U)), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_MHWHI(0U, 0x0600U)), 0U); /* MEN|EXT1EN */
        ft_put_ucode(&rig, 0U, pc++, XL_MOV_TO_SSR(0U), 0U);
        /* Stall here until Board 1 sends a P3 byte; EXT1 must still preempt and return here! */
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(XL_OP_NOP), B1_PIX_SRC(7U) | B1_PIX_DST(1U));
        /* Woke up from P3 RX! Disable EXT1, write done marker to Spad[0x0010], park */
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(0U, 0U)), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_MOV_TO_SSR(0U), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(4U, 0x0010U)), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_ADR(4U, 0U)), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(IPU_LDHI(5U, 0x0001U)), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_ST(IPU_MHWHI(5U, 0xBEEFU)), B1_LOC_WR);
        ft_put_ucode(&rig, 0U, pc++, XL_BR(0U), 0U);
        ft_put_ucode(&rig, 0U, pc++, XL_CONT(XL_OP_NOP), 0U);

        /* Vector trampoline @0x100..0x11F -> 0x140 */
        for (uint32_t v = 0U; v < 8U; v++) {
            uint32_t va = 0x100U + v * 4U;
            ft_put_ucode(&rig, 0U, va + 0U, XL_BR(0x140U - va), 0U);
            ft_put_ucode(&rig, 0U, va + 1U, UINT32_C(0x0BF8E7E0), 0U); /* ovneut ; swbank r24 */
        }
        /* Level-1 EXT1 ISR @0x140: ack sync, increment r20 -> Spad[0x0011], rfi0/rfi1 */
        uint32_t ipc = 0x140U;
        ft_put_ucode(&rig, 0U, ipc++, UINT32_C(0x06F98FE0), 0U); /* mov r25, .adr */
        ft_put_ucode(&rig, 0U, ipc++, XL_CONT(IPU_ADDI(20U, 20U, 1)), B1_SYNC_ACK);
        ft_put_ucode(&rig, 0U, ipc++, XL_CONT(IPU_LDHI(28U, 0x0011U)), 0U);
        ft_put_ucode(&rig, 0U, ipc++, XL_CONT(IPU_ADR(28U, 0U)), 0U);
        ft_put_ucode(&rig, 0U, ipc++, XL_ST(IPU_MOV(20U, 20U)), B1_LOC_WR);
        ft_put_ucode(&rig, 0U, ipc++, UINT32_C(0x06F99FF8), 0U); /* ldpsrad r25, r24 */
        ft_put_ucode(&rig, 0U, ipc++, XL_RFI0, 0U);
        ft_put_ucode(&rig, 0U, ipc++, XL_RFI1, 0U);

        /* Board 1: delay ~240 cycles (120 iters x 2 cyc), then broadcast one P3 byte (0xFF) */
        uint32_t pc1 = 0U;
        ft_put_ucode(&rig, 1U, pc1++, XL_CONT(IPU_LDHI(8U, 120U)), 0U);
        ft_put_ucode(&rig, 1U, pc1++, XL_LOOP(XL_OP_NOP), 0U);
        ft_put_ucode(&rig, 1U, pc1++, XL_ENDLOOP_F(IPU_ADDI(8U, 8U, -1)), 0U);
        ft_put_ucode(&rig, 1U, pc1++, XL_CONT(XL_OP_NOP), 0U);
        ft_put_ucode(&rig, 1U, pc1++, XL_CONT(XL_OP_NOP), B1_PIX_SRC(5U) | B1_PIX_P3_TX);
        ft_put_ucode(&rig, 1U, pc1++, XL_BR(0U), 0U);
        ft_put_ucode(&rig, 1U, pc1++, XL_CONT(XL_OP_NOP), 0U);

        /* Boards 2 & 3: idle park */
        for (uint32_t s = 2U; s < 4U; s++) {
            ft_put_ucode(&rig, s, 0U, XL_BR(0U), 0U);
            ft_put_ucode(&rig, s, 1U, XL_CONT(XL_OP_NOP), 0U);
        }

        ft_start_asq_all(&rig);
        vme_framethrower_step_cycles(rig.board, 200U);

        /* While still stalled in P3_WAIT_RX (before Board 1 transmits), EXT1 must have fired >= 3x! */
        assert(vme_rd32(&rig, ft_local(rig.base, 0U, 0x0010U)) == 0U);
        uint32_t isr_cnt = vme_rd32(&rig, ft_local(rig.base, 0U, 0x0011U));
        assert(isr_cnt >= 3U);

        /* Step past Board 1's P3 TX -> Board 0 must wake cleanly and finish! */
        vme_framethrower_step_cycles(rig.board, 200U);
        assert(vme_rd32(&rig, ft_local(rig.base, 0U, 0x0010U)) == UINT32_C(0xBEEF0001));

        rig_close(&rig);
    }

    #undef FT_IPU_AND
    #undef FT_IPU_ANDN
    #undef FT_IPU_OR
    printf("  [PASS] test_asq_4b_barrier_race_and_p3_stall_ext1 (staggered 4B barrier 3-way + P3_WAIT_RX EXT1 preemption)\n");
}

static void test_asq_backplane_sync_frame_reset_and_active_height(void) {
    /* Regression test for Zenith-style 4-board backplane sync (broad composite V-sync
     * without ASQ_SYNC_VERT_FLAG, post-serration FRAME RESET IN propagation from Master
     * Board 1 to Slave Boards 0/2/3, and exact visible height clamping from blank_timing). */
    AsqRig rig;
    memset(&rig, 0, sizeof(rig));
    rig.board = (MerlinBoard *)calloc(1U, sizeof(MerlinBoard));
    rig.mem   = (IvoryMem *)calloc(1U, sizeof(IvoryMem));
    assert(rig.board != NULL && rig.mem != NULL);
    merlin_init(rig.board, true);
    assert(ivory_mem_init(rig.mem, 4096U, rig.board) == IVORY_OK);
    assert(merlin_io_write(rig.board, MERLIN_VME_DIRECT_AM_PMA,
                           ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U)) == IVORY_OK);

    FrameThrowerConfig cfg;
    vme_framethrower_config_init(&cfg);
    cfg.boards         = VME_FRAMETHROWER_BOARDS_4;
    cfg.width          = 0U; /* Auto-size from BIT + Sync Engine active lines */
    cfg.height         = 0U;
    cfg.ccu_primary    = false;
    cfg.mode           = FT_MODE_LLE;
    cfg.strict_hazards = false;
    cfg.fpu_enabled    = false;
    rig.base           = VME_FRAMETHROWER_DEFAULT_BASE;
    rig.num_photons    = 4U;
    assert(vme_framethrower_attach_config(rig.board, rig.base, &cfg, &rig.slot) == IVORY_OK);

    /* Configure Board 1 as P3 backplane sync master (<2>), Boards 0/2/3 as backplane slaves (<1>|<0>). */
    vme_wr32(&rig, ft_local(rig.base, 1U, FT_DEV_VIDEO_CONFIG),
             FT_VC_RESET_VIDEO_N | FT_VC_BP_SYNC_OUT_ENA | FT_VC_XSYNC_OUT);
    for (uint32_t b = 0U; b < 4U; b++) {
        if (b == 1U) {
            continue;
        }
        vme_wr32(&rig, ft_local(rig.base, b, FT_DEV_VIDEO_CONFIG),
                 FT_VC_RESET_VIDEO_N | FT_VC_GENLOCK_ENA | FT_VC_SYNC_SRC_BACKPLANE);
    }

    /* Program a BIT block with total lines = 90 (including vblank) while active unblanked = 70. */
    const uint32_t bit_blk[10] = {
        UINT32_C(0xB0000000), 0x28U, 0x4EU, 0U, 0U, 0U, 2U, 0x00U, 90U, FT_SPAD_BIT_QUEUE
    };
    for (uint32_t i = 0U; i < 10U; i++) {
        vme_wr32(&rig, ft_local(rig.base, 0U, FT_SPAD_BIT_QUEUE + i), bit_blk[i]);
    }
    vme_wr32(&rig, ft_local(rig.base, 0U, FT_SPAD_BIT_FRAME_POINTER), FT_SPAD_BIT_QUEUE);

    /* Board 1 microcode:
     *   - Start Sync Engine: sync_on=0x20 (16 ASQ cycles/line), intr_on=0x10, VERT=0
     *   - Run 70 unblanked active lines (blank_timing=0x00020010, sync_timing=0x00040020)
     *   - Run 4 broad V-sync lines (blank_timing=0x00010001, sync_timing=0x001C0020, VERT=0)
     *   - Return to narrow H-sync (sync_timing=0x00040020) -> post-serration FRAME_RESET pulses! */
    {
        uint32_t p = 0x0000U;
        ft_put_ucode(&rig, 1U, p++, XL_CONT(IPU_LDHI(1U, 0x0040U)), 0U);
        ft_put_ucode(&rig, 1U, p++, XL_CONT(IPU_MHWHI(1U, 0x0004U)), B1_ALT_AD_WR(0x02U));
        ft_put_ucode(&rig, 1U, p++, XL_CONT(IPU_LDHI(2U, 0x0010U)), 0U);
        ft_put_ucode(&rig, 1U, p++, XL_CONT(IPU_MHWHI(2U, 0x0002U)), B1_ALT_AD_WR(0x04U));
        ft_put_ucode(&rig, 1U, p++, XL_CONT(IPU_LDHI(3U, 0x0010U)), B1_ALT_AD_WR(0x00U));
        ft_put_ucode(&rig, 1U, p++, XL_CONT(IPU_LDHI(10U, 0U)), 0U);
        /* Set IBR = 0x80000100, SSR = TOS(31) | MEN(bit26) | EXT1EN(bit25) = 0xFE000000 */
        ft_put_ucode(&rig, 1U, p++, XL_CONT(IPU_LDHI(4U, 0x0100U)), 0U);
        ft_put_ucode(&rig, 1U, p++, XL_CONT(IPU_MHWHI(4U, 0x8000U)), 0U);
        ft_put_ucode(&rig, 1U, p++, XL_MOV_TO_IBR(4U), 0U);
        ft_put_ucode(&rig, 1U, p++, XL_CONT(IPU_LDHI(4U, 0x0000U)), 0U);
        ft_put_ucode(&rig, 1U, p++, XL_CONT(IPU_MHWHI(4U, 0xFE00U)), 0U);
        ft_put_ucode(&rig, 1U, p++, XL_MOV_TO_SSR(4U), 0U);
        ft_put_ucode(&rig, 1U, p,   XL_BR(0), 0U);
        ft_put_ucode(&rig, 1U, p + 1U, XL_CONT(XL_OP_NOP), 0U);

        /* EXT1 vector at 0x0104 (IBR=0x80000100 + 4) */
        uint32_t ip = 0x0104U;
        ft_put_ucode(&rig, 1U, ip++, XL_CONT(XL_OP_NOP), B1_SYNC_ACK);
        ft_put_ucode(&rig, 1U, ip++, XL_CONT(IPU_ADDI(10U, 10U, 1U)), 0U);
        ft_put_ucode(&rig, 1U, ip++, XL_CONT(IPU_LDHI(11U, 71U)), 0U);
        /* subc0 sets T = (res != 0): bt skips when R10 != 71; EXT1 #71 blanks SYNC ON #71 -> 70 lines */
        ft_put_ucode(&rig, 1U, ip++, XL_BT(5U, IPU_SUBC0(12U, 10U, 11U)), 0U);
        ft_put_ucode(&rig, 1U, ip++, XL_CONT(IPU_LDHI(12U, 0x0001U)), 0U);
        ft_put_ucode(&rig, 1U, ip++, XL_CONT(IPU_MHWHI(12U, 0x0001U)), B1_ALT_AD_WR(0x04U));
        ft_put_ucode(&rig, 1U, ip++, XL_CONT(IPU_LDHI(12U, 0x0040U)), 0U);
        ft_put_ucode(&rig, 1U, ip++, XL_CONT(IPU_MHWHI(12U, 0x0038U)), B1_ALT_AD_WR(0x02U));
        ft_put_ucode(&rig, 1U, ip++, XL_CONT(IPU_LDHI(11U, 75U)), 0U);
        ft_put_ucode(&rig, 1U, ip++, XL_BT(3U, IPU_SUBC0(12U, 10U, 11U)), 0U);
        ft_put_ucode(&rig, 1U, ip++, XL_CONT(IPU_LDHI(12U, 0x0040U)), 0U);
        ft_put_ucode(&rig, 1U, ip++, XL_CONT(IPU_MHWHI(12U, 0x0004U)), B1_ALT_AD_WR(0x02U));
        ft_put_ucode(&rig, 1U, ip++, XL_RFI0, 0U);
        ft_put_ucode(&rig, 1U, ip++, XL_RFI1, 0U);
    }

    /* Slave Boards 0, 2, 3: continuously read FT_DEV_VIDEO_CONFIG (0x40380),
     * accumulate OR of observed bits in R10, and store to local scratchpad 0x0031. */
    const uint32_t ipu_or_10_3 = (UINT32_C(5) << 21) | (10U << 16) | (10U << 11) |
                                 (UINT32_C(0x8) << 6) | 3U; /* OR r10, r10, r3 */
    for (uint32_t b = 0U; b < 4U; b++) {
        if (b == 1U) {
            continue;
        }
        uint32_t p = 0x0000U;
        ft_put_ucode(&rig, b, p++, XL_CONT(IPU_LDHI(1U, 0x0380U)), 0U);
        ft_put_ucode(&rig, b, p++, XL_CONT(IPU_MHWHI(1U, 0x0004U)), 0U);
        ft_put_ucode(&rig, b, p++, XL_CONT(IPU_LDHI(2U, 0x0031U)), 0U);
        ft_put_ucode(&rig, b, p++, XL_CONT(IPU_LDHI(10U, 0U)), 0U);
        uint32_t loop = p;
        ft_put_ucode(&rig, b, p++, XL_CONT(IPU_ADR(1U, 0U)), B1_LOC_RD);
        ft_put_ucode(&rig, b, p++, XL_CONT(XL_OP_NOP), 0U);
        ft_put_ucode(&rig, b, p++, XL_CONT(XL_OP_NOP), 0U);
        ft_put_ucode(&rig, b, p++, XL_CONT(XL_OP_NOP), 0U);
        ft_put_ucode(&rig, b, p++, XL_LD(3U, XL_OP_NOP), 0U);
        ft_put_ucode(&rig, b, p++, XL_CONT(ipu_or_10_3), 0U);
        ft_put_ucode(&rig, b, p++, XL_CONT(IPU_ADR(2U, 0U)), 0U);
        ft_put_ucode(&rig, b, p++, XL_ST(IPU_MOV(10U, 10U)), B1_LOC_WR);
        ft_put_ucode(&rig, b, p,   XL_BR((int32_t)loop - (int32_t)p), 0U);
        p++;
        ft_put_ucode(&rig, b, p++, XL_CONT(XL_OP_NOP), 0U);
    }

    ft_start_asq_all(&rig);
    /* 82 scanlines * 32 ASQ cycles/line = 2624 cycles; step 3500 cycles. */
    vme_framethrower_step_cycles(rig.board, 3500U);

    /* Verify Slave Board 0 observed Master Board 1's VERTICAL, FRAME_RESET, SYNC_PRESENT, XSYNC! */
    uint32_t obs_vc = vme_rd32(&rig, ft_local(rig.base, 0U, 0x0031U));
    assert((obs_vc & FT_VC_SYNC_PRESENT) != 0U);
    assert((obs_vc & FT_VC_VERTICAL) != 0U);
    assert((obs_vc & FT_VC_FRAME_RESET) != 0U);
    assert((obs_vc & FT_VC_BACKPLANE_XSYNC) != 0U);

    /* Verify active display height clamped from BIT nlines=90 to exact unblanked 70! */
    VmeDisplayInfo info;
    assert(vme_bus_get_display_info(rig.board->vme, rig.slot, 0U, &info));
    assert(info.width == 1280U && info.height == 70U);

    rig_close(&rig);
    printf("  [PASS] test_asq_backplane_sync_frame_reset_and_active_height (broad V-sync, P3 FRAME_RESET, active height=70)\n");
}

static void set_ft_asq_env(const char *name, const char *val) {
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

static void test_arm64_asq_fpu_and_simd_differential(void) {
    /* Verify XL1200_FT_SIMD toggle on ft_dp_detect_avx2() and XL1200_FT_ASQ_ASM=1 vs 0
     * bit-exact parity across 1B ASQ (self-mod), 4B ASQ (lockstep+diverge+P3), and
     * TMS34082 FPU flowthrough suite (primarily exercises ARM64 ASM + NEON on aarch64). */
    const char *orig_simd = getenv("XL1200_FT_SIMD");
    const char *orig_asm  = getenv("XL1200_FT_ASQ_ASM");
    char saved_simd[32] = {0};
    char saved_asm[32]  = {0};
    bool had_simd = (orig_simd != NULL);
    bool had_asm  = (orig_asm != NULL);
    if (had_simd) {
        size_t n = strlen(orig_simd);
        if (n >= sizeof(saved_simd)) n = sizeof(saved_simd) - 1U;
        memcpy(saved_simd, orig_simd, n);
    }
    if (had_asm) {
        size_t n = strlen(orig_asm);
        if (n >= sizeof(saved_asm)) n = sizeof(saved_asm) - 1U;
        memcpy(saved_asm, orig_asm, n);
    }

    /* 1. Verify XL1200_FT_SIMD=0 disables SIMD detection on all hosts, and =1 enables NEON on ARM64 */
    set_ft_asq_env("XL1200_FT_SIMD", "0");
    assert(!ft_dp_detect_avx2());
    set_ft_asq_env("XL1200_FT_SIMD", "1");
#if (defined(__aarch64__) || defined(_M_ARM64)) && !defined(IVORY_FORCE_PORTABLE)
    {
        const char *accel = getenv("IVORY_ACCEL");
        bool is_port = (accel != NULL && strcmp(accel, "portable") == 0);
        assert(ft_dp_detect_avx2() == !is_port);
    }
#endif
    set_ft_asq_env("XL1200_FT_SIMD", had_simd ? saved_simd : NULL);

    /* 2. 1-Board ASQ ARM64 ASM (XL1200_FT_ASQ_ASM=1) vs Portable C (XL1200_FT_ASQ_ASM=0) */
    {
        AsqRig rig_asm, rig_c;
        rig_open(&rig_asm, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_1,
                 FT_MODE_LLE, false, false, false);
        rig_open(&rig_c, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_1,
                 FT_MODE_LLE, false, false, false);
        ft_asq_test_set_exec_flags(rig_asm.board, false, false);
        ft_asq_test_set_exec_flags(rig_c.board,   true,  true);
        load_jit_diff_prog_1b(&rig_asm);
        load_jit_diff_prog_1b(&rig_c);
        ft_start_asq_board(&rig_asm, 0U, false);
        ft_start_asq_board(&rig_c,   0U, false);

        for (uint32_t step = 0U; step < 8U; step++) {
            set_ft_asq_env("XL1200_FT_ASQ_ASM", "1");
            vme_framethrower_step_cycles(rig_asm.board, 64U);
            set_ft_asq_env("XL1200_FT_ASQ_ASM", "0");
            vme_framethrower_step_cycles(rig_c.board, 64U);
        }
        assert(vme_rd32(&rig_asm, ft_local(rig_asm.base, 0U, 0x0013U)) == 0x7777U);
        assert_board_regs_and_mem_bit_exact(&rig_asm, &rig_c, 0U, 32U, 256U, "ARM64-1B-ASM-vs-C");
        rig_close(&rig_asm);
        rig_close(&rig_c);
    }

    /* 3. 4-Board ASQ ARM64 ASM (XL1200_FT_ASQ_ASM=1) vs Portable C (XL1200_FT_ASQ_ASM=0) */
    {
        AsqRig rig_asm, rig_c;
        rig_open(&rig_asm, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_4,
                 FT_MODE_LLE, false, false, false);
        rig_open(&rig_c, VME_FRAMETHROWER_DEFAULT_BASE, VME_FRAMETHROWER_BOARDS_4,
                 FT_MODE_LLE, false, false, false);
        ft_asq_test_set_exec_flags(rig_asm.board, false, false);
        ft_asq_test_set_exec_flags(rig_c.board,   true,  true);
        load_lockstep_diff_prog_4b(&rig_asm);
        load_lockstep_diff_prog_4b(&rig_c);
        ft_start_asq_all(&rig_asm);
        ft_start_asq_all(&rig_c);

        for (uint32_t step = 0U; step < 12U; step++) {
            set_ft_asq_env("XL1200_FT_ASQ_ASM", "1");
            vme_framethrower_step_cycles(rig_asm.board, 64U);
            set_ft_asq_env("XL1200_FT_ASQ_ASM", "0");
            vme_framethrower_step_cycles(rig_c.board, 64U);
        }
        for (uint32_t b = 0U; b < 4U; b++) {
            assert_board_regs_and_mem_bit_exact(&rig_asm, &rig_c, b, 40U, 0U, "ARM64-4B-ASM-vs-C");
        }
        rig_close(&rig_asm);
        rig_close(&rig_c);
    }

    /* 4. TMS34082 FPU flowthrough parity: XL1200_FT_ASQ_ASM=0 vs 1 */
    set_ft_asq_env("XL1200_FT_ASQ_ASM", "0");
    test_tms34082_fpu_unit_suite();
    set_ft_asq_env("XL1200_FT_ASQ_ASM", "1");
    test_tms34082_fpu_unit_suite();

    set_ft_asq_env("XL1200_FT_ASQ_ASM", had_asm ? saved_asm : NULL);
    printf("  [PASS] test_arm64_asq_fpu_and_simd_differential (XL1200_FT_SIMD & XL1200_FT_ASQ_ASM=0/1 parity)\n");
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
    test_dp_simd_alu_funnel_and_transpose();
    test_planar_vram_host_vme_scanout_and_ckpt();
    test_asq_jit_and_4b_lockstep_differential();
    test_asq_jit_avx512_3way_differential();
    test_asq_fill_mask_ras_wr_ext1_preempt();
    test_asq_4b_barrier_race_and_p3_stall_ext1();
    test_asq_backplane_sync_frame_reset_and_active_height();
    test_arm64_asq_fpu_and_simd_differential();

    /* Section B: Authentic Genera corpus runners (clean SKIP when assets absent) */
    test_corpus_ifep_sync_runner();
    test_corpus_microload_runners();

    printf("All FrameThrower ASQ LLE & FPU tests PASSED.\n");
    return 0;
}
