/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_pv_host.h — XL1200 Paravirtual Board (IVPV Waves 1B–3), Linear Color
 *                   Framebuffer Card (IVFB), Shared-Memory RPC Wire Protocol,
 *                   and Host RPC/HOST:/Sidecar Engine Interface
 *
 * Pure ISO C11 header with ZERO OS/POSIX/Win32/SDL/socket/pthread headers so
 * it may be safely included by both CORE_SRCS (vme_ivpv.c, vme_ivfb.c,
 * vme_bus.c, core_api.c) and SHELL_SRCS (pv_rpc_host.c, main.c, sdl_console.c,
 * debug_ctl.c, snapshot.c).
 *
 * Reference: docs/genera-pv.md, docs/vme-bus-plan.md
 */

#ifndef IVORY_PV_HOST_H
#define IVORY_PV_HOST_H

#include "ivory_core_api.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================== *
 * 1. IVPV PARAVIRTUAL BOARD CONSTANTS & REGISTER MAP (VME A32 0xFE000000)    *
 *    Register offsets are VME byte offsets (= Ivory word_offset * 4).        *
 *    All registers read by wired Genera Lisp (si:defwiredfun) obey the       *
 *    29-bit positive fixnum rule (0 .. 0x1FFFFFFF).                          *
 * ========================================================================== */

#define IVPV_IRQ_LEVEL                   4U

/* Feature flags (PV_REG_FEATURES, +0x0008) */
#ifndef PV_FEAT_IDLE_YIELD
#  define PV_FEAT_IDLE_YIELD             (UINT32_C(1) << 0)
#endif
#define PV_FEAT_ABS_MOUSE                (UINT32_C(1) << 1)
#define PV_FEAT_RPC                      (UINT32_C(1) << 2)
#define PV_FEAT_HOST_DMA                 (UINT32_C(1) << 3)
#define PV_FEAT_COLOR_FB                 (UINT32_C(1) << 4)
#define PV_FEAT_HW_CURSOR                (UINT32_C(1) << 5)
#define PV_FEAT_CLIPBOARD                (UINT32_C(1) << 6)
#define PV_FEAT_HOST_TIME                (UINT32_C(1) << 7)

#define IVPV_DEFAULT_FEATURES            (PV_FEAT_IDLE_YIELD | PV_FEAT_ABS_MOUSE | \
                                          PV_FEAT_RPC | PV_FEAT_HOST_DMA | \
                                          PV_FEAT_CLIPBOARD | PV_FEAT_HOST_TIME)

/* Control register bits (PV_REG_CTRL, +0x000C) */
#ifndef PV_CTRL_ENABLE
#  define PV_CTRL_ENABLE                 (UINT32_C(1) << 0)
#endif
#define PV_CTRL_ABS_MOUSE_EN             (UINT32_C(1) << 1)
#ifndef PV_CTRL_IDLE_EN
#  define PV_CTRL_IDLE_EN                (UINT32_C(1) << 2)
#endif
#define PV_CTRL_RPC_EN                   (UINT32_C(1) << 3)
#define PV_CTRL_IRQ_EN                   (UINT32_C(1) << 4)
#define PV_CTRL_RPC_VMA_MODE             (UINT32_C(1) << 5) /* 1=wired VMA, 0=raw PMA */
#define PV_CTRL_MASK                     UINT32_C(0x3F)

/* IRQ status (RW1C, +0x0010) & mask (RW, +0x0014) bits */
#define PV_IRQ_MOUSE_MOVE                (UINT32_C(1) << 0)
#define PV_IRQ_MOUSE_BTN                 (UINT32_C(1) << 1)
#define PV_IRQ_RPC_RX                    (UINT32_C(1) << 2)
#define PV_IRQ_DISPLAY_CFG               (UINT32_C(1) << 3)
#define PV_IRQ_CLIPBOARD                 (UINT32_C(1) << 4)
#define PV_IRQ_MASK_ALL                  UINT32_C(0x1F)

/* Extended IVPV register VME byte offsets (Wave 1B regs live in ivory_hw.h) */
#define PV_REG_HOST_TIME_SEC_LO          UINT32_C(0x0024) /* word 0x09 (RO) <27:0>; latches HI/USEC/TZ */
#define PV_REG_HOST_TIME_SEC_HI          UINT32_C(0x0028) /* word 0x0A (RO) <55:28> latched */
#define PV_REG_HOST_TIME_USEC            UINT32_C(0x002C) /* word 0x0B (RO) 0..999999 latched */
#define PV_REG_HOST_TIME_TZ              UINT32_C(0x0030) /* word 0x0C (RO) <11:0> tz+720, <16> valid */

#define PV_REG_MOUSE_XY                  UINT32_C(0x0060) /* word 0x18 (RO) <28>in|<27:24>sid|<23:12>y|<11:0>x */
#define PV_REG_MOUSE_BTN                 UINT32_C(0x0064) /* word 0x19 (RO) <27:16>seq|<10:3>wheel+128|<2:0>btn */

#define PV_REG_RPC_CHAN_PMA              UINT32_C(0x0080) /* word 0x20 (RW) wired VMA or PMA of PvRpcChannelHeader */
#define PV_REG_RPC_DOORBELL              UINT32_C(0x0084) /* word 0x21 (WO) <0>G2H_TX, <1>H2G_ACK */
#define PV_REG_RPC_STATUS                UINT32_C(0x0088) /* word 0x22 (RO) ready/valid/proto/seq */
#define PV_REG_RPC_DMA_PMA               UINT32_C(0x008C) /* word 0x23 (RW) auxiliary DMA buffer addr */
#define PV_REG_RPC_DMA_LEN               UINT32_C(0x0090) /* word 0x24 (RW) auxiliary DMA byte length */

#define PV_REG_CLIP_CTRL                 UINT32_C(0x00A0) /* word 0x28 (WO) <3:0>op, <4>char_per_word */
#define PV_REG_CLIP_STATUS               UINT32_C(0x00A4) /* word 0x29 (RO) <0>RDY|<1>DONE|<2>ERR|<27:16>gen */
#define PV_REG_CLIP_PMA                  UINT32_C(0x00A8) /* word 0x2A (RW) wired VMA/PMA of clipboard buf */
#define PV_REG_CLIP_LEN                  UINT32_C(0x00AC) /* word 0x2B (RW) capacity (GET) / len (SET/result) */

/* Host time timezone bias (UTC+0 == 720; strictly non-negative positive fixnum) */
#define PV_TIME_TZ_BIAS                  720
#define PV_TIME_TZ_VALID_BIT             (UINT32_C(1) << 16)

/* Mouse bitfield helpers (strictly 29-bit unsigned fixnum <= 0x1FFFFFFF) */
#define PV_MOUSE_X_MASK                  UINT32_C(0x00000FFF)
#define PV_MOUSE_Y_SHIFT                 12U
#define PV_MOUSE_Y_MASK                  UINT32_C(0x00FFF000)
#define PV_MOUSE_SCREEN_SHIFT            24U
#define PV_MOUSE_SCREEN_MASK             UINT32_C(0x0F000000)
#define PV_MOUSE_IN_WINDOW_BIT           (UINT32_C(1) << 28)

#define PV_MOUSE_BTN_MASK                UINT32_C(0x00000007)
#define PV_MOUSE_WHEEL_SHIFT             3U
#define PV_MOUSE_WHEEL_BIAS              128
#define PV_MOUSE_SEQ_SHIFT               16U
#define PV_MOUSE_SEQ_MASK                UINT32_C(0x0FFF0000)

/* RPC doorbell & status bits */
#define PV_RPC_DB_G2H_TX                 (UINT32_C(1) << 0)
#define PV_RPC_DB_H2G_ACK                (UINT32_C(1) << 1)

#define PV_RPC_PROTO_VERSION             UINT32_C(1)
#define PV_RPC_STATUS_HOST_READY         (UINT32_C(1) << 0)
#define PV_RPC_STATUS_CHAN_VALID         (UINT32_C(1) << 1)
#define PV_RPC_STATUS_FS_READY           (UINT32_C(1) << 2)
#define PV_RPC_STATUS_SIDECAR_READY      (UINT32_C(1) << 3)
#define PV_RPC_STATUS_VER_SHIFT          8U
#define PV_RPC_STATUS_SEQ_SHIFT          16U

/* Clipboard MMIO ops & status */
#define PV_CLIP_OP_MASK                  UINT32_C(0x0F)
#define PV_CLIP_OP_GET                   UINT32_C(1)
#define PV_CLIP_OP_SET                   UINT32_C(2)
#define PV_CLIP_FLAG_CHAR_PER_WORD       (UINT32_C(1) << 4)
#define PV_CLIP_MAX_BYTES                UINT32_C(65536)

#define PV_CLIP_STATUS_READY             (UINT32_C(1) << 0)
#define PV_CLIP_STATUS_DONE              (UINT32_C(1) << 1)
#define PV_CLIP_STATUS_ERROR             (UINT32_C(1) << 2)
#define PV_CLIP_STATUS_GEN_SHIFT         16U

/* ========================================================================== *
 * 2. DECOUPLED IVFB LINEAR COLOR CARD (VME A32 0xF8000000, size 0x02010000)  *
 *    VRAM: 0xF8000000..0xF9FFFFFF (4 x 8 MiB), Ctrl: 0xFA000000..0xFA00FFFF  *
 *    Cleanly below System 62 FrameThrower probe (0xFA100000) and XL1200      *
 *    VME slave buffer (0xFAC00000..0xFACFFFFF).                              *
 * ========================================================================== */

#define VME_IVFB_DEFAULT_BASE            UINT32_C(0xF8000000)
#define VME_IVFB_MAX_HEADS               4U
#define VME_IVFB_HEAD_VRAM_SIZE          UINT32_C(0x00800000) /* 8 MiB (2 MW) per head */
#define VME_IVFB_VRAM_TOTAL_SIZE         UINT32_C(0x02000000) /* 32 MiB (4 x 8 MiB)    */
#define VME_IVFB_CTRL_OFFSET             UINT32_C(0x02000000) /* Default VME 0xFA000000 */
#define VME_IVFB_CTRL_SIZE               UINT32_C(0x00010000) /* 64 KiB control + cursor */
#define VME_IVFB_WINDOW_SIZE             (VME_IVFB_VRAM_TOTAL_SIZE + VME_IVFB_CTRL_SIZE)

#define IVFB_MAGIC                       UINT32_C(0x19564642) /* 29-bit pos fixnum ('VFB') */
#define IVFB_VERSION                     UINT32_C(0x00010000) /* Major 1, Minor 0 */

#define IVFB_MIN_WIDTH                   64U
#define IVFB_MAX_WIDTH                   2048U
#define IVFB_MIN_HEIGHT                  64U
#define IVFB_MAX_HEIGHT                  2048U
#define IVFB_DEFAULT_WIDTH               1152U
#define IVFB_DEFAULT_HEIGHT              900U
#define IVFB_CURSOR_DIM                  32U
#define IVFB_CURSOR_WORDS                (IVFB_CURSOR_DIM * IVFB_CURSOR_DIM) /* 1024 words = 4 KiB */

/* IVFB control offsets relative to VME_IVFB_CTRL_OFFSET (default 0xFA000000) */
#define IVFB_REG_MAGIC                   UINT32_C(0x0000) /* RO */
#define IVFB_REG_VERSION                 UINT32_C(0x0004) /* RO */
#define IVFB_REG_HEAD_COUNT              UINT32_C(0x0008) /* RO: 1..4 */
#define IVFB_REG_HEAD_SELECT             UINT32_C(0x000C) /* RW: 1..4 (1-based screen_id) */

/* Banked mirror of HEAD_SELECT (relative to VME_IVFB_CTRL_OFFSET) */
#define IVFB_REG_BANK_MODE               UINT32_C(0x0010)
#define IVFB_REG_BANK_STRIDE             UINT32_C(0x0014)
#define IVFB_REG_BANK_VRAM_PMA           UINT32_C(0x0018)
#define IVFB_REG_BANK_CLUT_IDX           UINT32_C(0x001C)
#define IVFB_REG_BANK_CLUT_RGB           UINT32_C(0x0020)
#define IVFB_REG_BANK_CUR_CTL            UINT32_C(0x0024)
#define IVFB_REG_BANK_CUR_HOTSPOT        UINT32_C(0x0028)
#define IVFB_REG_BANK_CUR_PMA            UINT32_C(0x002C)

/* Direct per-head register banks: VME_IVFB_CTRL_OFFSET + 0x0100 + h * 0x0100 (h=0..3) */
#define IVFB_HEAD_BANK_BASE              UINT32_C(0x0100)
#define IVFB_HEAD_BANK_STRIDE            UINT32_C(0x0100)
#define IVFB_HREG_MODE                   UINT32_C(0x00)
#define IVFB_HREG_STRIDE                 UINT32_C(0x04)
#define IVFB_HREG_VRAM_PMA               UINT32_C(0x08)
#define IVFB_HREG_CLUT_IDX               UINT32_C(0x0C)
#define IVFB_HREG_CLUT_RGB               UINT32_C(0x10)
#define IVFB_HREG_CUR_CTL                UINT32_C(0x14)
#define IVFB_HREG_CUR_HOTSPOT            UINT32_C(0x18)
#define IVFB_HREG_CUR_PMA                UINT32_C(0x1C)

/* Per-head 32x32 ARGB32 hardware cursor sprite SRAM: VME_IVFB_CTRL_OFFSET + 0x1000 + h * 0x1000 */
#define IVFB_CURSOR_RAM_BASE             UINT32_C(0x1000)
#define IVFB_CURSOR_RAM_STRIDE           UINT32_C(0x1000) /* 4 KiB per head */

/* IVFB_HREG_MODE bitfields */
#define IVFB_MODE_ENABLE                 (UINT32_C(1) << 0)
#define IVFB_MODE_FMT_SHIFT              1U
#define IVFB_MODE_FMT_MASK               UINT32_C(0x0000000E)
#define IVFB_FMT_OFF                     0U
#define IVFB_FMT_8BPP                    1U
#define IVFB_FMT_32BPP                   2U
#define IVFB_MODE_WIDTH_SHIFT            4U
#define IVFB_MODE_WIDTH_MASK             UINT32_C(0x0000FFF0)
#define IVFB_MODE_HEIGHT_SHIFT           16U
#define IVFB_MODE_HEIGHT_MASK            UINT32_C(0x0FFF0000)

/* IVFB_HREG_CUR_CTL & CUR_HOTSPOT bitfields */
#define IVFB_CUR_VISIBLE                 (UINT32_C(1) << 0)
#define IVFB_CUR_X_SHIFT                 1U
#define IVFB_CUR_X_MASK                  UINT32_C(0x00001FFE)
#define IVFB_CUR_Y_SHIFT                 13U
#define IVFB_CUR_Y_MASK                  UINT32_C(0x01FFE000)
#define IVFB_CUR_HOTX_MASK               UINT32_C(0x0000001F)
#define IVFB_CUR_HOTY_SHIFT              8U
#define IVFB_CUR_HOTY_MASK               UINT32_C(0x00001F00)

/* ========================================================================== *
 * 3. BIDIRECTIONAL SHARED-MEMORY RPC WIRE PROTOCOL & SIDECAR PROXY           *
 * ========================================================================== */

#define PV_RPC_CHAN_MAGIC                UINT32_C(0x12504331) /* 'RPC1' 29-bit pos fixnum */
#define PV_RPC_CHAN_VERSION              UINT32_C(1)
#define PV_RPC_CHAN_HDR_WORDS            16U
#define PV_RPC_RING_HDR_WORDS            4U
#define PV_RPC_RING_MIN_CAP              2U
#define PV_RPC_RING_MAX_CAP              256U
#define PV_RPC_PKT_HDR_WORDS             8U
#define PV_RPC_POOL_MIN_BUF_WORDS        64U
#define PV_RPC_POOL_MAX_BUF_WORDS        16384U
#define PV_RPC_POOL_MAX_COUNT            256U

/* PvRpcChannelHeader word offsets */
#define PV_RPC_HDR_MAGIC                 0U
#define PV_RPC_HDR_VERSION               1U
#define PV_RPC_HDR_G2H_CALL_Q            2U
#define PV_RPC_HDR_H2G_REPLY_Q           3U
#define PV_RPC_HDR_H2G_CALL_Q            4U
#define PV_RPC_HDR_G2H_REPLY_Q           5U
#define PV_RPC_HDR_POOL_BASE             6U
#define PV_RPC_HDR_POOL_BUF_WORDS        7U
#define PV_RPC_HDR_POOL_COUNT            8U
#define PV_RPC_HDR_H2G_POOL_START        9U
#define PV_RPC_HDR_ADDR_MODE             10U /* 0=follow CTRL.RPC_VMA_MODE, 1=force VMA */

/* PvRpcRing word offsets */
#define PV_RPC_RING_CAPACITY             0U
#define PV_RPC_RING_PUT_INDEX            1U
#define PV_RPC_RING_TAKE_INDEX           2U
#define PV_RPC_RING_FLAGS                3U
#define PV_RPC_RING_SLOTS                4U

/* PvRpcPacketHeader word offsets */
#define PV_RPC_PKT_MSG_TYPE              0U
#define PV_RPC_PKT_CALL_ID               1U
#define PV_RPC_PKT_MODULE_ID             2U
#define PV_RPC_PKT_PROC_ID               3U
#define PV_RPC_PKT_STATUS                4U
#define PV_RPC_PKT_PAYLOAD_BYTES         5U
#define PV_RPC_PKT_FLAGS                 6U
#define PV_RPC_PKT_RESERVED              7U
#define PV_RPC_PKT_PAYLOAD_WORDS         8U

/* RPC message types */
#define PV_RPC_MSG_CALL                  UINT32_C(1)
#define PV_RPC_MSG_REPLY                 UINT32_C(2)

/* RPC status / error codes */
typedef enum PvRpcErrorCode {
    PV_RPC_OK                     = 0,
    PV_RPC_ERR_UNKNOWN_MODULE     = 1,
    PV_RPC_ERR_UNKNOWN_PROC       = 2,
    PV_RPC_ERR_INVALID_ARGS       = 3,
    PV_RPC_ERR_ACCESS_DENIED      = 4,
    PV_RPC_ERR_NOT_FOUND          = 5,
    PV_RPC_ERR_IO                 = 6,
    PV_RPC_ERR_EXISTS             = 7,
    PV_RPC_ERR_IS_DIR             = 8,
    PV_RPC_ERR_NOT_DIR            = 9,
    PV_RPC_ERR_BAD_HANDLE         = 10,
    PV_RPC_ERR_TOO_MANY_FILES     = 11,
    PV_RPC_ERR_MODULE_UNAVAILABLE = 12,
    PV_RPC_ERR_DMA_BOUNDS         = 13,
    PV_RPC_ERR_TIMEOUT            = 14
} PvRpcErrorCode;

/* Built-in & External Module IDs (positive 32-bit Ivory fixnums) */
#define PV_RPC_MOD_HOST_SERVICES         UINT32_C(0x50560001)
#define PV_RPC_MOD_GUEST_CONTROL         UINT32_C(0x50560002)
#define PV_RPC_MOD_SIDECAR_MIN           UINT32_C(0x50561000)
#define PV_RPC_MOD_SIDECAR_MAX           UINT32_C(0x5056FFFF)

/* PV_RPC_MOD_HOST_SERVICES procedure IDs (Guest -> Host) */
#define PV_PROC_HOST_GET_INFO            UINT32_C(1)
#define PV_PROC_HOST_GET_TIME            UINT32_C(2)
#define PV_PROC_HOST_GET_CLIPBOARD       UINT32_C(3)
#define PV_PROC_HOST_SET_CLIPBOARD       UINT32_C(4)
#define PV_PROC_FS_STAT                  UINT32_C(10)
#define PV_PROC_FS_LIST_DIR              UINT32_C(11)
#define PV_PROC_FS_OPEN                  UINT32_C(12)
#define PV_PROC_FS_CLOSE                 UINT32_C(13)
#define PV_PROC_FS_READ_DMA              UINT32_C(14)
#define PV_PROC_FS_WRITE_DMA             UINT32_C(15)
#define PV_PROC_FS_RENAME                UINT32_C(16)
#define PV_PROC_FS_DELETE                UINT32_C(17)
#define PV_PROC_FS_MKDIR                 UINT32_C(18)

/* PV_RPC_MOD_GUEST_CONTROL procedure IDs (Host -> Guest) */
#define PV_GPROC_PING                    UINT32_C(1)
#define PV_GPROC_EVAL_STRING             UINT32_C(2)
#define PV_GPROC_COMPILE_LOAD_HOST       UINT32_C(3)
#define PV_GPROC_SAVE_WORLD              UINT32_C(4)

/* HOST: FS open flags, file kinds, and DMA translation modes */
#define PV_FS_O_READ                     (UINT32_C(1) << 0)
#define PV_FS_O_WRITE                    (UINT32_C(1) << 1)
#define PV_FS_O_CREATE                   (UINT32_C(1) << 2)
#define PV_FS_O_TRUNC                    (UINT32_C(1) << 3)
#define PV_FS_O_APPEND                   (UINT32_C(1) << 4)

#define PV_FS_KIND_NONE                  UINT32_C(0)
#define PV_FS_KIND_FILE                  UINT32_C(1)
#define PV_FS_KIND_DIR                   UINT32_C(2)
#define PV_FS_KIND_OTHER                 UINT32_C(3)

#define PV_FS_XLATE_MASK                 UINT32_C(0xFF)
#define PV_FS_XLATE_RAW_BYTES            UINT32_C(0) /* 4 bytes/word LE in DTP_FIXNUM */
#define PV_FS_XLATE_BIN16                UINT32_C(1) /* 2x16-bit LE halfwords/word    */
#define PV_FS_XLATE_LISP_TEXT            UINT32_C(2) /* 4B/word LE + si:*unix-translation-table* */
#define PV_FS_XLATE_LISP_CHARS           UINT32_C(3) /* 1 DTP_CHARACTER/word + unix xlate */
#define PV_FS_XLATE_FLAG_VMA             (UINT32_C(1) << 8) /* force VMA translation on buf_addr */

/* External RPC Sidecar Proxy framed binary protocol (docs/genera-pv.md §3.4b) */
#define PV_SIDECAR_FRAME_MAGIC           UINT32_C(0x50565250) /* "PVRP" LE */
#define PV_SIDECAR_HEADER_BYTES          16U
#define PV_SIDECAR_MAX_PAYLOAD_BYTES     UINT32_C(65536)

#define PV_SIDECAR_FRAME_REGISTER_MOD    UINT32_C(1) /* payload: u32 module_id + string name */
#define PV_SIDECAR_FRAME_UNREGISTER_MOD  UINT32_C(2) /* payload: u32 module_id */
#define PV_SIDECAR_FRAME_RPC_CALL        UINT32_C(3) /* payload: u32 mod, u32 proc, u32 status, raw... */
#define PV_SIDECAR_FRAME_RPC_REPLY       UINT32_C(4) /* payload: u32 mod, u32 proc, u32 status, raw... */
#define PV_SIDECAR_FRAME_CTRL_ACK        UINT32_C(5) /* payload: u32 status, u32 detail */

/* ========================================================================== *
 * 4. CORE VME CARD API (vme_ivpv.c & vme_ivfb.c — pure ISO C11, CORE_SRCS)   *
 * ========================================================================== */

typedef struct IvpvHostCallbacks {
    void     *ctx;
    uint64_t (*read_host_mono_us)(void *ctx);
    bool     (*read_host_wall_time)(void *ctx, uint64_t *out_sec,
                                    uint32_t *out_nsec, int32_t *out_tz_min);
    void     (*on_ctrl_change)(void *ctx, uint32_t new_ctrl);
    void     (*on_rpc_chan_pma)(void *ctx, uint32_t chan_addr);
    void     (*on_rpc_doorbell)(void *ctx, uint32_t doorbell_bits);
    void     (*on_clip_op)(void *ctx, uint32_t op_word, uint32_t buf_addr, uint32_t len_or_cap);
} IvpvHostCallbacks;

typedef struct IvpvStatusSnapshot {
    bool     present;
    uint32_t base_addr;
    uint32_t features;
    uint32_t ctrl;
    uint32_t irq_status;
    uint32_t irq_mask;
    uint8_t  irq_vector;
    uint32_t idle_count;
    uint32_t mouse_xy;
    uint32_t mouse_btn;
    uint32_t rpc_chan_pma;
    uint32_t rpc_status;
    uint32_t clip_status;
    uint32_t clip_pma;
    uint32_t clip_len;
} IvpvStatusSnapshot;

/* IVPV core functions (vme_ivpv.c; vme_ivpv_attach & vme_ivpv_get_ops in ivory_emu.h) */
void        vme_ivpv_set_callbacks(MerlinBoard *board, const IvpvHostCallbacks *cb);
void        vme_ivpv_push_mouse_abs(MerlinBoard *board, uint8_t screen_id,
                                    uint16_t x, uint16_t y, bool in_window,
                                    uint8_t buttons, int8_t wheel_delta);
void        vme_ivpv_raise_irq(MerlinBoard *board, uint32_t irq_bits);
void        vme_ivpv_set_rpc_status(MerlinBoard *board, uint32_t status_bits);
void        vme_ivpv_complete_clip_op(MerlinBoard *board, uint32_t actual_len,
                                      bool ok, bool bump_seq);
void        vme_ivpv_notify_clip_changed(MerlinBoard *board);
uint32_t    vme_ivpv_get_ctrl(const MerlinBoard *board);
bool        vme_ivpv_get_status(const MerlinBoard *board, IvpvStatusSnapshot *out);
size_t      vme_ivpv_save_state(const MerlinBoard *board, uint8_t *buf, size_t cap);
IvoryStatus vme_ivpv_load_state(MerlinBoard *board, const uint8_t *buf, size_t len);

/* IVFB core functions (vme_ivfb.c) */
IvoryStatus         vme_ivfb_attach(MerlinBoard *board, uint32_t vme_base,
                                    uint32_t num_heads, uint32_t *out_slot);
const VmeDeviceOps *vme_ivfb_get_ops(void);
uint32_t            vme_ivfb_head_count(const MerlinBoard *board);
size_t              vme_ivfb_save_state(const MerlinBoard *board, uint8_t *buf, size_t cap);
IvoryStatus         vme_ivfb_load_state(MerlinBoard *board, const uint8_t *buf, size_t len);

/* ========================================================================== *
 * 5. HOST SHELL RPC ENGINE & SIDECAR PROXY API (pv_rpc_host.c — SHELL_SRCS)  *
 * ========================================================================== */

typedef struct PvRpcHost PvRpcHost;

typedef void (*PvRpcReplyCallback)(void *user_ctx, uint32_t call_id,
                                   uint32_t status,
                                   const uint8_t *payload, uint32_t payload_len);

typedef struct PvRpcHostCallbacks {
    void *ctx;
    /* Guest memory access (routed through IvoryCoreApi in shell, direct in tests) */
    bool (*resolve_vma)(void *ctx, uint32_t vma, uint32_t *out_pma);
    bool (*raw_read_pma)(void *ctx, uint32_t pma, IvoryWord *out);
    bool (*raw_write_pma)(void *ctx, uint32_t pma, IvoryWord val);
    void (*mark_ram_dirty)(void *ctx, uint32_t pma_start, uint32_t word_count);
    /* IVPV board control (routed through IvoryCoreApi in shell, direct in tests) */
    void (*raise_pv_irq)(void *ctx, uint32_t irq_bits);
    void (*set_rpc_status)(void *ctx, uint32_t status_bits);
    void (*complete_clip_op)(void *ctx, uint32_t actual_len, bool ok, bool bump_seq);
    void (*wake_emu)(void *ctx);
    /* Host desktop clipboard (optional; wired to SDL3 on Main Thread) */
    bool (*get_clipboard)(void *ctx, char *buf, size_t cap, size_t *out_len);
    bool (*set_clipboard)(void *ctx, const char *utf8, size_t len);
} PvRpcHostCallbacks;

typedef struct PvRpcHostConfig {
    IvoryMem           *mem;                     /* Fast-path direct main RAM pointer (optional if raw_read/write set) */
    const char         *host_fs_root;            /* Sandboxed root dir for HOST: (NULL/empty disables HOST:) */
    const char         *sidecar_listen;          /* AF_UNIX path, Win32 pipe, or "tcp:host:port" / "host:port" (NULL disables) */
    bool                clipboard_main_thread_only; /* true in SDL3 GUI: defer clipboard callbacks to pv_rpc_host_poll_main_thread */
    PvRpcHostCallbacks  cb;
} PvRpcHostConfig;

typedef struct PvRpcHostStats {
    bool     chan_valid;
    bool     vma_mode;
    bool     host_fs_enabled;
    bool     sidecar_listening;
    uint16_t sidecar_tcp_port;
    uint32_t sidecar_clients;
    uint32_t sidecar_modules;
    uint32_t open_files;
    uint64_t g2h_calls_total;
    uint64_t h2g_calls_total;
    uint64_t dma_bytes_read;
    uint64_t dma_bytes_written;
    uint64_t sandbox_rejections;
    char     host_fs_root[256];
    char     sidecar_endpoint[EMU_IPC_PATH_CAP];
} PvRpcHostStats;

PvRpcHost *pv_rpc_host_create(const PvRpcHostConfig *cfg, char *err_buf, size_t err_cap);
void       pv_rpc_host_destroy(PvRpcHost *host);
void       pv_rpc_host_reset(PvRpcHost *host);
void       pv_rpc_host_fill_ivpv_callbacks(PvRpcHost *host, IvpvHostCallbacks *out_cb);

/* Reconfigure HOST: root directory at runtime (closes open handles safely) */
bool       pv_rpc_host_set_fs_root(PvRpcHost *host, const char *root_dir,
                                   char *err_buf, size_t err_cap);

/* Service guest rings & non-blocking sidecar sockets (call under emulator state lock) */
uint32_t   pv_rpc_host_poll(PvRpcHost *host);

/* Service deferred SDL3 Main-Thread clipboard operations (call on Main Thread under state lock) */
uint32_t   pv_rpc_host_poll_main_thread(PvRpcHost *host);

/* Submit an asynchronous Host -> Guest RPC call (returns assigned call_id > 0, or 0 on error) */
uint32_t   pv_rpc_host_call_guest(PvRpcHost *host, uint32_t module_id, uint32_t proc_id,
                                  const uint8_t *payload, uint32_t payload_len,
                                  PvRpcReplyCallback on_reply, void *user_ctx);

/* Query runtime statistics for debug_ctl / bug_report */
void       pv_rpc_host_get_stats(const PvRpcHost *host, PvRpcHostStats *out);

#ifdef __cplusplus
}
#endif

#endif /* IVORY_PV_HOST_H */
