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
 * IVPV 0x10000000, IVFB 0x14000000, and Univision 0x90000000). */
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
#define FT_ADDR_MODE_8BIT_COMP       6U
#define FT_ADDR_MODE_16BIT_COMP      7U
#define FT_ADDR_MODE_PLANE           11U /* 0xB */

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

/* DP-ALU-n bitfields */
#define FT_DP_ALU_FUNC_MASK          UINT32_C(0x00FF)
#define FT_DP_ALU_FOLDED             (UINT32_C(1) << 13)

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
 * 3. Status Snapshot & Public C11 API                                        *
 * ========================================================================== */

typedef struct FrameThrowerStatus {
    bool     attached;
    bool     ccu_primary;
    bool     asq_running;
    bool     folded_mode;
    uint32_t base_addr;
    uint32_t width;
    uint32_t height;
    uint32_t bpp;
    uint32_t frame_pointer;
    uint32_t bit_frame_pointer;
    uint32_t main_control;
    uint32_t video_config;
    uint32_t mode0;
    uint32_t dirty_seq;
    uint64_t vram_writes;
    uint64_t hle_cmds_executed;
    uint64_t vblank_count;
} FrameThrowerStatus;

/*
 * Attach a Symbolics FrameThrower (1-board or 4-board Photon Rev 2) to board->vme.
 *   vme_base:    512 MiB-aligned A32 byte base, optionally OR'd with
 *                VME_FRAMETHROWER_BASE_BOARDS_1 or VME_FRAMETHROWER_BASE_BOARDS_4
 *                (VME_FRAMETHROWER_BASE_DEFAULT selects default base and auto
 *                board count: 4-board secondary, 1-board CCU primary).
 *   width/height: Initial display sync size (0 defaults to 1280x1024).
 *   ccu_primary: true when acting as primary XL1200 CCU console (--color-primary).
 *   out_slot:    Optional slot index output.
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
 *   dst != NULL writes the full state payload (starts with VME_FRAMETHROWER_SNAP_MAGIC)
 *   and returns bytes written (or 0 on insufficient dst_cap / unattached).
 */
size_t              vme_framethrower_serialize(const MerlinBoard *board,
                                               uint8_t *dst, size_t dst_cap);

/*
 * Restore FrameThrower state from a VME0 snapshot payload.
 * Validates magic/version/bounds before mutating card state; auto-attaches card
 * at the saved base address if none is currently attached on board->vme.
 */
IvoryStatus         vme_framethrower_deserialize(MerlinBoard *board,
                                                 const uint8_t *src, size_t src_len);

/* Inspect live FrameThrower diagnostics (for debug_ctl / bug_report / UI) */
bool                vme_framethrower_get_status(const MerlinBoard *board,
                                                FrameThrowerStatus *out);

#ifdef __cplusplus
}
#endif

#endif /* IVORY_FRAMETHROWER_H */
