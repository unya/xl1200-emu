/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_framethrower.h — Symbolics FrameThrower (Photon + AVP) VMEbus Card API
 *
 * Pure ISO C11 public interface for the Symbolics FrameThrower color graphics
 * card (Milestones 4a, 4b, and 4c: CCU console, BIT scanout + 5-opcode ASQ
 * handshake, and *MAIN-QUEUE* Command-Queue HLE).
 *
 * Zero OS/POSIX/Win32/SDL headers. Included by core (vme_bus.c, core_api.c,
 * snapshot.c, vme_framethrower.c), shell (main.c, debug_ctl.c, etc.), and tests.
 */

#ifndef IVORY_FRAMETHROWER_H
#define IVORY_FRAMETHROWER_H

#include "ivory_emu.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================== *
 * 1. VMEbus Window, Base Addresses, IRQ & Snapshot Constants                 *
 * ========================================================================== */

/* Full 512 MiB (128 MW = 8 x 64 MiB mode segments 0..7) FrameThrower window */
#define VME_FRAMETHROWER_WINDOW_SIZE        UINT32_C(0x20000000)

/* Default Color System base (system 8: 0x20000000..0x3FFFFFFF, disjoint from
 * IVPV 0xFE000000, IVFB 0xF8000000, and Univision 0x90000000). */
#define VME_FRAMETHROWER_DEFAULT_BASE       UINT32_C(0x20000000)

/* Primary CCU console base (system 0: required by stock i-sys/console.lisp
 * hardcoded #o41001000 / #o41001540 offsets when --color-primary is active). */
#define VME_FRAMETHROWER_CCU_BASE           UINT32_C(0x00000000)

/* Sentinel for vme_framethrower_attach() so 0x00000000U can be passed explicitly.
 * Optional board-count override can be encoded in low bits <2:0> of vme_base
 * (valid 512 MiB-aligned A32 bases always have bits <28:0> == 0).
 * Auto selects 4-board (:FOUR-BOARD) for secondary monitor and 1-board
 * (:SINGLE-BOARD) for CCU primary console (Genera 8.3 framethrower-ccu-console
 * hardcodes 8bpp, which Genera's FT driver only permits on 1-board systems). */
#define VME_FRAMETHROWER_BASE_DEFAULT       UINT32_C(0xFFFFFFFF)
#define VME_FRAMETHROWER_BOARDS_AUTO        0U
#define VME_FRAMETHROWER_BOARDS_1           1U
#define VME_FRAMETHROWER_BOARDS_4           4U
#define VME_FRAMETHROWER_BASE_BOARDS_MASK   UINT32_C(0x00000007)
#define VME_FRAMETHROWER_BASE_BOARDS_1      UINT32_C(0x00000001)
#define VME_FRAMETHROWER_BASE_BOARDS_4      UINT32_C(0x00000004)
#define VME_FRAMETHROWER_BASE_DEFAULT_1B    UINT32_C(0xFFFFFFF9)
#define VME_FRAMETHROWER_BASE_DEFAULT_4B    UINT32_C(0xFFFFFFFC)

#define VME_FRAMETHROWER_DEFAULT_WIDTH      1280U
#define VME_FRAMETHROWER_DEFAULT_HEIGHT     1024U
#define VME_FRAMETHROWER_DEFAULT_IRQ_LEVEL  4U
#define VME_FRAMETHROWER_DEFAULT_IRQ_VECTOR UINT8_C(0x91) /* Never 0x5F */

/* VME0 snapshot payload magic ("VFT0" LE) */
#define VME_FRAMETHROWER_SNAP_MAGIC         UINT32_C(0x30544656)

/* ========================================================================== *
 * 2. Photon Hardware Word Offsets & Bitfields (relative to VME base)         *
 * ========================================================================== */

/* Segment-0 Local Device Space (Slots 0..3 = 4 Photon Rev 2 boards: R, G, B, A) */
#define FT_NUM_PHOTONS               4U
#define FT_WORD_GLOBAL_BASE          UINT32_C(0x00700000)
#define FT_WORD_LOCAL_SLOT0_BASE     UINT32_C(0x00800000)
#define FT_WORD_LOCAL_SLOT_STRIDE    UINT32_C(0x00100000)
#define FT_WORD_SCRATCHPAD_SIZE      UINT32_C(0x00008000) /* 32 KW */

/* Scratchpad well-known word indices (0x0000..0x7FFF) */
#define FT_SPAD_FPU_SCRATCH          UINT32_C(0x0000)
#define FT_SPAD_BIT_QUEUE            UINT32_C(0x1000)
#define FT_SPAD_VERTICAL_QUEUE       UINT32_C(0x1800)
#define FT_SPAD_MAIN_QUEUE           UINT32_C(0x2000)
#define FT_SPAD_MAIN_QUEUE_END       UINT32_C(0x401B)
#define FT_SPAD_REG_SAVE             UINT32_C(0x401C)
#define FT_SPAD_RETURN_VALUE_PTR     UINT32_C(0x403C)
#define FT_SPAD_FRAME_POINTER        UINT32_C(0x403D)
#define FT_SPAD_VERTICAL_FP          UINT32_C(0x403E)
#define FT_SPAD_BIT_FRAME_POINTER    UINT32_C(0x403F)
#define FT_SPAD_FRAMEGRAB_ABORT      UINT32_C(0x4053)
#define FT_SPAD_DIAGNOSTIC_0         UINT32_C(0x4054)
#define FT_SPAD_DIAGNOSTIC_1         UINT32_C(0x4055)
#define FT_SPAD_ERROR_FLAG           UINT32_C(0x405A)
#define FT_SPAD_ERROR_PC             UINT32_C(0x405B)

/* Device-local register word offsets (dev_w = word_off & 0x000FFFFF) */
#define FT_DEV_ID_PROM_BASE          UINT32_C(0x40000) /* 32 words (0..31) */
#define FT_DEV_VMEBUS_INTERRUPT      UINT32_C(0x40100)
#define FT_DEV_DISP_MEM_MODE_0       UINT32_C(0x40200) /* 8 regs: 0x40200..0x40207 */
#define FT_DEV_DISP_MEM_CONFIG       UINT32_C(0x40208)
#define FT_DEV_REFRESH_PERIOD        UINT32_C(0x4020A)
#define FT_DEV_REFRESH_COUNT         UINT32_C(0x4020B)
#define FT_DEV_ASQ_COMM              UINT32_C(0x4020C)
#define FT_DEV_ASQ_REVISION          UINT32_C(0x4020F)
#define FT_DEV_MAIN_CONTROL          UINT32_C(0x40300)
#define FT_DEV_FRAMEGRABBER_CTRL     UINT32_C(0x40320)
#define FT_DEV_INTERBOARD_CTRL       UINT32_C(0x40340)
#define FT_DEV_RAMDAC_CTRL_0         UINT32_C(0x40360)
#define FT_DEV_RAMDAC_CTRL_1         UINT32_C(0x40361)
#define FT_DEV_RAMDAC_CTRL_2         UINT32_C(0x40362)
#define FT_DEV_RAMDAC_CTRL_3         UINT32_C(0x40363)
#define FT_DEV_PAN                   UINT32_C(0x40368)
#define FT_DEV_ZOOM                  UINT32_C(0x40369)
#define FT_DEV_VDP_CONTROL_2         UINT32_C(0x4036A)
#define FT_DEV_VDP_CONTROL_3         UINT32_C(0x4036B)
#define FT_DEV_LINE_START_0          UINT32_C(0x4036C)
#define FT_DEV_LINE_START_1          UINT32_C(0x4036D)
#define FT_DEV_LINE_LENGTH_0         UINT32_C(0x4036E)
#define FT_DEV_LINE_LENGTH_1         UINT32_C(0x4036F)
#define FT_DEV_VIDEO_BACKTIMING      UINT32_C(0x40370)
#define FT_DEV_VIDEO_CONFIG          UINT32_C(0x40380)
#define FT_DEV_DEBUG_MEMORY          UINT32_C(0x403A0)
#define FT_DEV_FPU_CONTROL           UINT32_C(0x403C0)
#define FT_DEV_UCODE_BANK0_BASE      UINT32_C(0x80000) /* 32 KW (<31:0>) */
#define FT_DEV_UCODE_BANK1_BASE      UINT32_C(0xC0000) /* 32 KW (<23:0>) */

/* DISPLAY-MEMORY-MODE-n bitfields */
#define FT_DMM_ADDR_MODE_MASK        UINT32_C(0x0000000F)
#define FT_DMM_DP_PROCESS_BIT        UINT32_C(0x00000010)
#define FT_DMM_FILL_DP_ACCESS_BIT    UINT32_C(0x00000020) /* MODE-0 only */
#define FT_DMM_MODE_ENABLE_BIT       UINT32_C(0x00000100)

/* DISPLAY-MEMORY-MODE address modes */
#define FT_ADDR_MODE_16BIT           0U
#define FT_ADDR_MODE_8BIT            1U
#define FT_ADDR_MODE_4BIT            2U
#define FT_ADDR_MODE_2BIT            3U
#define FT_ADDR_MODE_PIXEL           4U
#define FT_ADDR_MODE_STRIP           5U  /* ASQ & Framegrabber only */
#define FT_ADDR_MODE_8BIT_COMP       6U
#define FT_ADDR_MODE_16BIT_COMP      7U
#define FT_ADDR_MODE_PLANE           11U /* 0xB */
#define FT_ADDR_MODE_FILL_EXPAND     13U /* 0xD (via MODE-0 +0x080000) */
#define FT_ADDR_MODE_FILL_MASK       14U /* 0xE (via MODE-0 +0x100000) */
#define FT_ADDR_MODE_FILL_INVERSE    15U /* 0xF (via MODE-0 +0x180000) */

/* MAIN-CONTROL bitfields */
#define FT_MC_DP_ENABLE              (UINT32_C(1) << 0)
#define FT_MC_MEM_RESET_N            (UINT32_C(1) << 1)
#define FT_MC_COMPONENT_SHIFT        3U
#define FT_MC_COMPONENT_MASK         (UINT32_C(3) << 3)
#define FT_MC_SYSTEM_SIZE_SHIFT      5U
#define FT_MC_SYSTEM_SIZE_MASK       (UINT32_C(7) << 5)
#define FT_MC_ASQ_RESET_N            (UINT32_C(1) << 8)
#define FT_MC_SINGLE_STEP            (UINT32_C(1) << 9)
#define FT_MC_RAMDAC_READ_ENA        (UINT32_C(1) << 11)
#define FT_MC_GLOBAL_ACCESS_ENA      (UINT32_C(1) << 12)
#define FT_MC_GLOBAL_READ_ENA        (UINT32_C(1) << 13)
#define FT_MC_DVC_OUT                (UINT32_C(1) << 14)
#define FT_MC_LOCAL_SYNC_N           (UINT32_C(1) << 15)
#define FT_MC_DVC_IN                 (UINT32_C(1) << 16)
#define FT_MC_BABY_BACKPLANE         (UINT32_C(1) << 17)
#define FT_MC_RUN                    (UINT32_C(1) << 18)
#define FT_MC_INTERRUPT              (UINT32_C(1) << 19)
#define FT_MC_INTERBOARD_FIFO_FULL_N (UINT32_C(1) << 20)

/* VIDEO-CONFIGURATION bitfields */
#define FT_VC_GENLOCK_ENA            (UINT32_C(1) << 0)
#define FT_VC_SYNC_SRC_BACKPLANE     (UINT32_C(1) << 1)
#define FT_VC_BP_SYNC_OUT_ENA        (UINT32_C(1) << 2)
#define FT_VC_XSYNC_OUT              (UINT32_C(1) << 6)
#define FT_VC_RESET_VIDEO_N          (UINT32_C(1) << 7)
#define FT_VC_SOFT_SPARE             (UINT32_C(1) << 14)
#define FT_VC_CLEAR_CLOCK_ERROR      (UINT32_C(1) << 15)
#define FT_VC_EVEN_FIELD             (UINT32_C(1) << 24)
#define FT_VC_VERTICAL               (UINT32_C(1) << 25)
#define FT_VC_FRAME_RESET            (UINT32_C(1) << 26)
#define FT_VC_SYNC_PRESENT           (UINT32_C(1) << 27)
#define FT_VC_BACKPLANE_XSYNC        (UINT32_C(1) << 28)
#define FT_VC_CLOCK_ERROR            (UINT32_C(1) << 29)

/* VDP-CONTROL-2 bitfields */
#define FT_VDP2_COLOR_MAP_MASK       UINT32_C(0x03)
#define FT_VDP2_OVERLAY_SHIFT        2U
#define FT_VDP2_OVERLAY_MASK         UINT32_C(0x0C)
#define FT_VDP2_ALT_REPLACEMENT      (UINT32_C(1) << 4)
#define FT_VDP2_ALT_MAP              (UINT32_C(1) << 5)
#define FT_VDP2_STENCIL_VIS          (UINT32_C(1) << 6)
#define FT_VDP2_FOLDED_MODE          (UINT32_C(1) << 7)

/* VDP-CONTROL-3 bitfields */
#define FT_VDP3_OVL_RED              (UINT32_C(1) << 0)
#define FT_VDP3_OVL_GREEN            (UINT32_C(1) << 1)
#define FT_VDP3_OVL_BLUE             (UINT32_C(1) << 2)
#define FT_VDP3_REPLACE_NONZERO      (UINT32_C(1) << 3)
#define FT_VDP3_ZERO_COUNT           (UINT32_C(1) << 4)
#define FT_VDP3_UPDATE_ON_BLANK      (UINT32_C(1) << 5)
#define FT_VDP3_UPDATE_ON_VSYNC      (UINT32_C(1) << 6)
#define FT_VDP3_UPDATE_NOW           (UINT32_C(1) << 7)

/* FRAMEGRABBER-CONTROL (+0x40320), INTERBOARD-CONTROL (+0x40340), FPU-CONTROL (+0x403C0) */
#define FT_FG_CTRL_TRIGGER           (UINT32_C(1) << 18)
#define FT_FG_CTRL_SOF               (UINT32_C(1) << 19)
#define FT_FG_CTRL_ENABLE            (UINT32_C(1) << 20)
#define FT_IB_WRITE_ADDR_SHIFT       16U
#define FT_IB_WRITE_ADDR_MASK        (UINT32_C(7) << 16)
#define FT_IB_BROADCAST              (UINT32_C(1) << 19)
#define FT_IB_ENABLE                 (UINT32_C(1) << 20)
#define FT_FPU_CTRL_RESET            (UINT32_C(1) << 20)

/* DP-ALU-n bitfields */
#define FT_DP_ALU_FUNC_MASK          UINT32_C(0x00FF)
#define FT_DP_ALU_SRC_SEL_SHIFT      8U
#define FT_DP_ALU_SRC_SEL_MASK       (UINT32_C(3) << 8)
#define FT_DP_ALU_BUS_FROM_FILL_B    (UINT32_C(1) << 10)
#define FT_DP_ALU_MASK_SEL           (UINT32_C(1) << 11)
#define FT_DP_ALU_DST_SEL            (UINT32_C(1) << 12)
#define FT_DP_ALU_FOLDED             (UINT32_C(1) << 13)

/* DP-CONFIGURATION (+22) bitfields */
#define FT_DP_CFG_BITPLANE_MASK      UINT32_C(0x0000001F)
#define FT_DP_CFG_REG_READ_ENA       (UINT32_C(1) << 5)
#define FT_DP_CFG_DPS_PER_BOARD_MASK UINT32_C(0x000007C0)
#define FT_DP_CFG_DPS_8              UINT32_C(0x00000100) /* One-hot 4 << 6 = 8 DPs/board */
#define FT_DP_CFG_REV_MASK           UINT32_C(0x00001800)
#define FT_DP_CFG_WR_ENA_SHIFT       24U
#define FT_DP_CFG_WR_ENA_MASK        UINT32_C(0xFF000000)

/* DRAW-DATA-CONTROL (+23) bitfields */
#define FT_DP_DRAW_RAM_MODE          (UINT32_C(1) << 0)
#define FT_DP_DRAW_INC_ENA           (UINT32_C(1) << 1)
#define FT_DP_DRAW_16BIT_ENA         (UINT32_C(1) << 2)

/* *MAIN-QUEUE* Command-Queue Opcodes (verified from command-queue.ibin) */
#define FT_OP_EXECUTE_WAIT               1U
#define FT_OP_EXECUTE_INDIRECT           2U
#define FT_OP_SYNC_INTR_INIT             3U
#define FT_OP_INTERBOARD_TEST            4U
#define FT_OP_INTERBOARD_TEST_SLOW_SRC   5U
#define FT_OP_INTERBOARD_TEST_SLOW_DST   6U
#define FT_OP_WAIT_VSYNC_RISING          7U
#define FT_OP_WAIT_VSYNC_ON              8U
#define FT_OP_DRAW_LINE_UNFOLDED         9U
#define FT_OP_DRAW_LINE_FOLDED           10U
#define FT_OP_DRAW_RECTANGLE             11U
#define FT_OP_DRAW_TRIANGLE              12U
#define FT_OP_BITBLT                     13U
#define FT_OP_INTERBOARD_MOVE            14U
#define FT_OP_BITBLT_CHAR                15U
#define FT_OP_BITBLT_CHAR_4B             16U
#define FT_OP_BITBLT_STIPPLE             17U
#define FT_OP_BITBLT_STIPPLE_4B          18U
#define FT_OP_DRAW_STRING                19U
#define FT_OP_DRAW_STRING_4B             20U
#define FT_OP_DRAW_CIRCLE_OUTLINE_FOLDED   251U
#define FT_OP_DRAW_CIRCLE_OUTLINE_UNFOLDED 252U
#define FT_OP_DRAW_CIRCLE_FOLDED           253U
#define FT_OP_DRAW_CIRCLE_UNFOLDED         254U
#define FT_OP_ADD_TRIANGLE_FOLDED          255U
#define FT_OP_ADD_TRIANGLE_UNFOLDED        256U
#define FT_OP_ADD_RECTANGLE_FOLDED         257U
#define FT_OP_ADD_RECTANGLE_UNFOLDED       258U
#define FT_OP_ADD_LINE_FOLDED              259U
#define FT_OP_ADD_LINE_UNFOLDED            260U
#define FT_OP_ADD_CHAR                     261U
#define FT_OP_ADD_CHAR_4B                  262U
#define FT_OP_ADD_STIPPLE                  263U
#define FT_OP_ADD_STIPPLE_4B               264U
#define FT_OP_ADD_STRING                   265U
#define FT_OP_ADD_STRING_4B                266U
#define FT_OP_ADD_BITBLT                   267U
#define FT_OP_ADD_CIRCLE_FOLDED            275U
#define FT_OP_ADD_CIRCLE_UNFOLDED          276U
#define FT_OP_ADD_CIRCLE_OUTLINE_FOLDED    277U
#define FT_OP_ADD_CIRCLE_OUTLINE_UNFOLDED  278U

/* ========================================================================== *
 * 3. Execution Mode, Config, Hazards, Diagnostics & Status Structures        *
 * ========================================================================== */

#define FT_HAZARD_RING_CAP 64U
#define FT_SWITCH_LOG_CAP  16U

typedef enum FrameThrowerMode {
    FT_MODE_AUTO = 0, /* Default: 56-bit ASQ LLE (HLE partially retired to explicit FT_MODE_HLE) */
    FT_MODE_HLE  = 1, /* Legacy 41-opcode HLE unconditionally (explicit rollback escape hatch) */
    FT_MODE_LLE  = 2  /* Pure 56-bit ASQ LLE unconditionally */
} FrameThrowerMode;

typedef enum FrameThrowerExecMode {
    FT_EXEC_HLE = 0,
    FT_EXEC_LLE = 1
} FrameThrowerExecMode;

typedef enum FrameThrowerRunState {
    FT_RUN_HALTED      = 0,
    FT_RUN_RUNNING     = 1,
    FT_RUN_IDLE_PARK   = 2,
    FT_RUN_P3_WAIT_RX  = 3,
    FT_RUN_P3_WAIT_TX  = 4,
    FT_RUN_VSYNC_WAIT  = 5,
    FT_RUN_SINGLE_STEP = 6,
    FT_RUN_STALLED     = 7
} FrameThrowerRunState;

/* AVP board enable bitmask for FrameThrowerConfig.avp_mask */
#define FT_AVP_MASK_NONE             UINT8_C(0x00)
#define FT_AVP_MASK_NTSC             UINT8_C(0x01) /* Slot 4: NTSC/PAL-AVP (PN 0x00029B83) */
#define FT_AVP_MASK_601              UINT8_C(0x02) /* Slot 5: 601-AVP      (PN 0x00029B9F) */
#define FT_AVP_MASK_UNIVERSAL        UINT8_C(0x04) /* Slot 6: UNIVERSAL-AVP(PN 0x00029BA5) */
#define FT_AVP_MASK_ALL              UINT8_C(0x07)

/* Built-in virtual video input patterns for AVP framegrabber */
#define FT_VIDEO_PATTERN_BARS        UINT8_C(0) /* Animated SMPTE color bars */
#define FT_VIDEO_PATTERN_GRADIENT    UINT8_C(1) /* Animated RGB gradient + checker */
#define FT_VIDEO_PATTERN_HOST        UINT8_C(2) /* Host-supplied RGBA frame (.ppm/.y4m) */

/* AVP board part numbers (ID PROM bytes 3..6 LE) */
#define FT_PN_NTSC_PAL_AVP           UINT32_C(0x00029B83)
#define FT_PN_601_AVP                UINT32_C(0x00029B9F)
#define FT_PN_UNIVERSAL_AVP          UINT32_C(0x00029BA5)

typedef struct FrameThrowerConfig {
    uint32_t         struct_size;    /* Must be sizeof(FrameThrowerConfig) */
    uint32_t         boards;         /* 0=auto (4B sec / 1B CCU), 1=1-board, 4=4-board */
    uint32_t         width;          /* Initial display sync width (0 -> 1280) */
    uint32_t         height;         /* Initial display sync height (0 -> 1024) */
    bool             ccu_primary;    /* Primary XL1200 CCU console (--color-primary) */
    FrameThrowerMode mode;           /* FT_MODE_AUTO / FT_MODE_HLE / FT_MODE_LLE */
    bool             strict_hazards; /* --framethrower-strict hardware hazard auditing */
    bool             fpu_enabled;    /* Phase 2: --framethrower-fpu (TI TMS34082) */
    uint8_t          avp_mask;       /* Bitmask of FT_AVP_MASK_{NTSC,601,UNIVERSAL} */
    uint8_t          video_pattern;  /* FT_VIDEO_PATTERN_{BARS,GRADIENT,HOST} */
} FrameThrowerConfig;

static inline void vme_framethrower_config_init(FrameThrowerConfig *cfg) {
    if (cfg == NULL) {
        return;
    }
    cfg->struct_size    = (uint32_t)sizeof(FrameThrowerConfig);
    cfg->boards         = VME_FRAMETHROWER_BOARDS_AUTO;
    cfg->width          = 0U;
    cfg->height         = 0U;
    cfg->ccu_primary    = false;
    cfg->mode           = FT_MODE_AUTO;
    cfg->strict_hazards = false;
    cfg->fpu_enabled    = false;
    cfg->avp_mask       = FT_AVP_MASK_NONE;
    cfg->video_pattern  = FT_VIDEO_PATTERN_BARS;
}

typedef enum FrameThrowerHazardKind {
    FT_HAZARD_NONE                      = 0,
    FT_HAZARD_READ_FIFO_UNDERFLOW       = 1,  /* ld issued before +3/+4 cycle latency or on empty FIFO */
    FT_HAZARD_READ_FIFO_OVERFLOW        = 2,  /* >3 unread words pushed to active CA<31> read FIFO */
    FT_HAZARD_SLOW_LOCAL_BACK_TO_BACK   = 3,  /* Local uMISC immediately after slow local device req */
    FT_HAZARD_LOCAL_READ_AFTER_MEM_READ = 4,  /* Local device read on cycle immediately after VRAM/DP read */
    FT_HAZARD_DIV_DURING_ABORT          = 5,  /* XL-8137 silicon erratum: ABORT during div corrupts quotient */
    FT_HAZARD_NO_PREEMPT_TOO_LONG       = 6,  /* uNO-PREEMPT held > 4 consecutive cycles */
    FT_HAZARD_FIFO_PUSH_POP_TIMING      = 7,  /* DP FIFO POP/RESET/CAS-write < 3 cycles after last PUSH */
    FT_HAZARD_DP_ADDR_GEN_DURING_RAS    = 8,  /* uDP-ADDR-GEN asserted during RAS (still increments Acc) */
    FT_HAZARD_INTERBOARD_WITH_NO_PREEMPT= 9,  /* Interboard bus op with uNO-PREEMPT = 1 */
    FT_HAZARD_CALL_STACK_OVERFLOW       = 10, /* XL-8136 32-deep call/loop stack overflow */
    FT_HAZARD_CALL_STACK_UNDERFLOW      = 11, /* XL-8136 32-deep call/loop stack underflow */
    FT_HAZARD_ILLEGAL_DELAY_SLOT        = 12, /* Control-transfer instruction inside branch delay slot */
    FT_HAZARD_P3_FIFO_OVERFLOW          = 13, /* Interboard P3 RX FIFO overflow */
    FT_HAZARD_P3_FIFO_UNDERFLOW         = 14, /* Interboard P3 RX FIFO underflow */
    FT_HAZARD_P3_DEADLOCK               = 15, /* Multi-board P3 interboard deadlock detected */
    FT_HAZARD_DP_CONFIG_WHILE_ENABLED   = 16, /* Write to DP-CONFIGURATION while MAIN-CONTROL<0>==1 */
    FT_HAZARD_UNDECODED_BANK1_OP        = 17, /* Spare/reserved Bank 1 bit or encoding used */
    FT_HAZARD_POP_DURING_RAS            = 18, /* DP FIFO POP during RAS cycle */
    FT_HAZARD_KIND_COUNT                = 19
} FrameThrowerHazardKind;

typedef struct FrameThrowerHazardEntry {
    uint64_t               cycle;
    uint32_t               board_slot;
    uint32_t               pc;     /* CA<14:0> | (intr_level << 31) */
    FrameThrowerHazardKind kind;
    uint32_t               detail; /* Opcode, FIFO depth, or cycle delta */
} FrameThrowerHazardEntry;

typedef struct FrameThrowerSwitchEvent {
    uint64_t             seq;
    FrameThrowerExecMode prev_mode;
    FrameThrowerExecMode new_mode;
    uint32_t             trigger_board; /* Slot 0..3 or 0xFFFFFFFFU for global */
    uint32_t             reason;        /* 0=init, 1=reset_latch, 2=custom_ucode, 3=snap, 4=forced */
    uint64_t             main_hash;
    uint64_t             sync_hash;
    char                 profile[32];
} FrameThrowerSwitchEvent;

typedef struct FrameThrowerBoardStatus {
    bool                 present;
    uint32_t             slot;
    uint32_t             component;       /* MAIN-CONTROL.COMPONENT<4:3> */
    uint32_t             pc;              /* XL-8136 CA<14:0> */
    uint32_t             intr_level;      /* XL-8136 CA<31> (0=base, 1=ISR) */
    uint32_t             stack_depth;     /* XL-8136 hardware stack pointer 0..32 */
    bool                 asq_running;
    bool                 asq_stalled;
    bool                 idle_parked;
    bool                 p3_stalled;
    FrameThrowerRunState run_state;
    uint32_t             main_control;
    uint32_t             video_config;
    uint32_t             interboard_ctrl;
    uint32_t             asq_comm;
    uint32_t             fpu_control;
    uint32_t             frame_pointer;
    uint32_t             bit_frame_pointer;
    uint32_t             p3_rx_depth;
    uint32_t             p3_tx_stalls;
    bool                 fpu_present;
    bool                 fpu_running;
    bool                 fpu_coint;
    uint32_t             fpu_pc;
    uint64_t             cycle_count;
    uint64_t             sync_irq_count;  /* EXT1 count */
    uint64_t             ext2_irq_count;  /* Framegrabber EXT2 count */
    uint64_t             ext4_irq_count;  /* Host MAIN-CONTROL.INTERRUPT EXT4 count */
    uint64_t             hazard_count;
    uint64_t             main_hash;       /* FNV-1a over 0x0000..0x7BFF */
    uint64_t             sync_hash;       /* FNV-1a over 0x7C00..0x7FFF */
    FrameThrowerExecMode latched_mode;
} FrameThrowerBoardStatus;

typedef struct FrameThrowerBoardRegs {
    bool     present;
    uint32_t slot;
    /* XL-8136 PSU */
    uint32_t ca;
    uint32_t next_ca;
    uint32_t intr_level;
    uint32_t sp;
    uint32_t ssr;
    uint32_t tim;
    uint32_t iea;
    uint32_t ifa;
    uint32_t brk;
    uint32_t ibr;
    uint32_t ext_pending;
    bool     neut_next;
    bool     delay_slot;
    /* XL-8137 IPU */
    uint32_t r[32];
    uint32_t rp[4]; /* R28P..R31P */
    bool     bank_sel;
    uint32_t psr;
    uint32_t adr;
    uint32_t am;
    uint32_t al;
    uint32_t flr;
    uint32_t sar;
    /* PHOTON ASQ companion ASIC */
    uint32_t sync_control;
    uint32_t sync_timing;
    uint32_t blank_timing;
    uint32_t diff_op0;
    uint32_t diff_acc;
    uint32_t diff_op1;
    uint32_t addr_gen_op0;
    uint32_t addr_gen_ctrl;
    uint32_t addr_gen_op1;
    uint32_t addr_gen_acc;
    uint32_t addr_gen_last_edge;
    uint32_t dp_addr_acc;
    uint32_t dp_addr_inc;
    uint32_t fg_inc;
    uint32_t fg_curr_addr;
    uint32_t fg_next_addr;
    uint32_t fg_curr_count;
    uint32_t fg_next_count;
    uint32_t pix_mult_in;
    uint32_t pix_mult_prod;
    uint32_t pix_mult_prod_fudged;
    uint32_t soft_matte_sum;
    uint32_t bus_comm;
    /* Local control & DP summary */
    uint32_t main_control;
    uint32_t video_config;
    uint32_t interboard_ctrl;
    uint32_t display_mem_mode[8];
    uint32_t dp_plane_mask[4];
    uint32_t dp_alu[4];
    uint32_t dp_fill_data_a[4];
    uint32_t dp_fill_data_b[4];
    uint32_t dp_config[8];
    uint32_t dp_draw_ctrl;
    uint32_t dp_src_shift;
    uint32_t dp_mask_shift;
    /* Optional Phase 2 FPU summary */
    bool     fpu_present;
    bool     fpu_running;
    bool     fpu_coint;
    uint32_t fpu_pc;
    uint32_t fpu_cr;
    uint32_t fpu_st;
} FrameThrowerBoardRegs;

typedef struct FrameThrowerStatus {
    bool                 attached;
    bool                 ccu_primary;
    bool                 asq_running;
    bool                 folded_mode;
    uint32_t             base_addr;
    uint32_t             width;
    uint32_t             height;
    uint32_t             bpp;
    uint32_t             frame_pointer;
    uint32_t             bit_frame_pointer;
    uint32_t             main_control;
    uint32_t             video_config;
    uint32_t             mode0;
    uint32_t             dirty_seq;
    uint64_t             vram_writes;
    uint64_t             hle_cmds_executed;
    uint64_t             vblank_count;
    /* ABI v6 extensions */
    uint32_t             num_photons;
    FrameThrowerMode     mode_policy;
    FrameThrowerExecMode latched_mode;
    bool                 lle_active;
    bool                 strict_hazards;
    bool                 fpu_enabled;
    bool                 ucode_dirty_since_latch;
    uint64_t             total_asq_cycles;
    uint64_t             total_hazards;
    uint64_t             hle_unimpl_count;
    uint32_t             hle_last_unimpl_op;
    uint32_t             hle_last_unimpl_fp;
    uint32_t             switch_count;
    uint64_t             main_hash;
    uint64_t             sync_hash;
    char                 matched_profile[32];
    /* AVP & DVC framegrabber telemetry */
    uint8_t              avp_mask;
    uint8_t              video_pattern;
    uint32_t             avp_field_id;
    uint32_t             avp_scanline_y;
    uint32_t             avp_frame_seq;
    uint32_t             avp_host_w;
    uint32_t             avp_host_h;
} FrameThrowerStatus;

/* ========================================================================== *
 * 4. Public C11 API (Core & Hot-Reload ABI v6)                               *
 * ========================================================================== */

/*
 * Attach a Symbolics FrameThrower (1-board or 4-board Photon Rev 2) using an
 * explicit FrameThrowerConfig struct (no vme_base low-bit packing required).
 *   vme_base: 512 MiB-aligned A32 byte base or VME_FRAMETHROWER_BASE_DEFAULT.
 *   cfg:      Optional config (NULL uses defaults: auto boards, 1280x1024, auto mode).
 *   out_slot: Optional VME slot index output.
 */
IvoryStatus         vme_framethrower_attach_config(MerlinBoard *board, uint32_t vme_base,
                                                   const FrameThrowerConfig *cfg,
                                                   uint32_t *out_slot);

/*
 * Legacy convenience wrapper for attaching FrameThrower with default AUTO mode.
 * Preserves support for VME_FRAMETHROWER_BASE_DEFAULT_{1B,4B} and low-bit board hints.
 */
IvoryStatus         vme_framethrower_attach(MerlinBoard *board, uint32_t vme_base,
                                            uint32_t width, uint32_t height,
                                            bool ccu_primary, uint32_t *out_slot);

/* Hot-reload rebind ops table for VME_CARD_FRAMETHROWER */
const VmeDeviceOps *vme_framethrower_get_ops(void);

/* Dynamically update FrameThrower display sync dimensions (returns 1 if attached, 0 else) */
uint32_t            vme_framethrower_set_sync_size(MerlinBoard *board,
                                                   uint32_t width, uint32_t height);

/*
 * Two-pass VME0 snapshot serialization (zero cross-DLL allocation):
 *   dst == NULL returns exact required byte count (or 0 if not attached).
 *   dst != NULL writes the full VFT0 v3 payload (starts with VME_FRAMETHROWER_SNAP_MAGIC)
 *   and returns bytes written (or 0 on insufficient dst_cap / unattached).
 */
size_t              vme_framethrower_serialize(const MerlinBoard *board,
                                               uint8_t *dst, size_t dst_cap);

/*
 * Read-only Pass-1 dry-run validation of a VFT0 v2/v3 payload before Pass-2 mutation.
 * Checks magic, version, bounds, sparse chunk indices, critical TLVs, and mode compatibility.
 * `board` may be NULL for pure payload-only validation.
 */
IvoryStatus         vme_framethrower_validate(const MerlinBoard *board,
                                              const uint8_t *src, size_t src_len,
                                              char *err_buf, size_t err_cap);

/*
 * Restore FrameThrower state from a VME0 VFT0 v2/v3 snapshot payload.
 * Validates magic/version/bounds before mutating card state; auto-attaches card
 * at the saved base address if none is currently attached on board->vme.
 */
IvoryStatus         vme_framethrower_deserialize(MerlinBoard *board,
                                                 const uint8_t *src, size_t src_len);

/* True when FrameThrower is attached in LLE mode and at least one board is actively
 * executing (not halted and not idle-parked). Suppresses host slice_idle stalls. */
bool                vme_framethrower_has_active_lle(const MerlinBoard *board);

/* Query live attached FrameThrowerCard context metadata (version & byte size)
 * for pre-unload hot-reload validation in core_loader.c. Returns false if unattached. */
bool                vme_framethrower_ctx_meta(const MerlinBoard *board,
                                              uint32_t *out_version,
                                              uint32_t *out_size);

/* Caller-buffer cross-DLL COW checkpoint bridge (zero cross-DLL malloc/free) */
size_t              vme_framethrower_ckpt_ctrl_size(const MerlinBoard *board);
size_t              vme_framethrower_ckpt_save_ctrl(const MerlinBoard *board,
                                                    uint8_t *dst, size_t dst_cap);
IvoryStatus         vme_framethrower_ckpt_validate_ctrl(const MerlinBoard *board,
                                                        const uint8_t *src, size_t src_len,
                                                        char *err_buf, size_t err_cap);
IvoryStatus         vme_framethrower_ckpt_restore_ctrl(MerlinBoard *board,
                                                       const uint8_t *src, size_t src_len);
uint32_t            vme_framethrower_ckpt_page_count(const MerlinBoard *board);
bool                vme_framethrower_ckpt_take_dirty_mask(MerlinBoard *board,
                                                          uint64_t *bitmap_out,
                                                          size_t bitmap_words);
bool                vme_framethrower_ckpt_read_page(const MerlinBoard *board,
                                                    uint32_t page_idx,
                                                    uint8_t out_4k[4096]);
bool                vme_framethrower_ckpt_write_page(MerlinBoard *board,
                                                     uint32_t page_idx,
                                                     const uint8_t in_4k[4096]);
void                vme_framethrower_ckpt_mark_all_dirty(MerlinBoard *board);
void                vme_framethrower_ckpt_post_restore(MerlinBoard *board);

/* Live diagnostics, register inspection, hazard & switchover queries (side-effect-free) */
bool                vme_framethrower_get_status(const MerlinBoard *board,
                                                FrameThrowerStatus *out);
bool                vme_framethrower_get_board_status(const MerlinBoard *board,
                                                      uint32_t slot,
                                                      FrameThrowerBoardStatus *out);
bool                vme_framethrower_get_board_regs(const MerlinBoard *board,
                                                    uint32_t slot,
                                                    FrameThrowerBoardRegs *out);
uint32_t            vme_framethrower_get_hazards(const MerlinBoard *board,
                                                 FrameThrowerHazardEntry *out_entries,
                                                 uint32_t max_entries,
                                                 uint64_t *out_total_count);
uint32_t            vme_framethrower_get_switch_log(const MerlinBoard *board,
                                                    FrameThrowerSwitchEvent *out_events,
                                                    uint32_t max_events);
bool                vme_framethrower_disasm_asq(const MerlinBoard *board,
                                                uint32_t slot, uint32_t addr,
                                                char *out_buf, size_t out_cap,
                                                uint32_t *out_bank0, uint32_t *out_bank1);
size_t              vme_framethrower_disasm_words(uint32_t addr,
                                                  uint32_t bank0, uint32_t bank1,
                                                  char *out_buf, size_t out_cap);
bool                vme_framethrower_read_spad(const MerlinBoard *board,
                                               uint32_t slot, uint32_t spad_addr,
                                               uint32_t *out_words, uint32_t count);
uint32_t            vme_framethrower_debug_step(MerlinBoard *board,
                                                int32_t slot_or_neg1_all,
                                                uint32_t steps);
uint32_t            vme_framethrower_step_cycles(MerlinBoard *board, uint32_t cycles);
bool                vme_framethrower_set_video_frame(MerlinBoard *board,
                                                     const uint32_t *rgba,
                                                     uint32_t width, uint32_t height,
                                                     uint32_t frame_seq);

#ifdef __cplusplus
}
#endif

#endif /* IVORY_FRAMETHROWER_H */
