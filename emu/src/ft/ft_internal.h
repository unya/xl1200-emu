/*
 * SPDX-License-Identifier: MIT
 *
 * ft_internal.h — Core-Private Internal Header for Symbolics FrameThrower
 *                 (Photon Rev 2 HLE, 56-Bit ASQ LLE, Optional TMS34082 FPU,
 *                  and VFT0 v3/v2 Snapshot & COW Checkpoint Bridge)
 *
 * Pure ISO C11: ZERO OS/POSIX/Win32/SDL headers; ZERO mutable globals.
 * Shared exclusively by libivory_core translation units:
 *   - vme_framethrower.c (VMEbus decode, local regs, RAMDAC, BIT scanout, scheduler)
 *   - ft_hle.c           (41-opcode *MAIN-QUEUE* HLE + Option 1B fault contract)
 *   - ft_asq_lle.c       (XL-8136 PSU, XL-8137 IPU, PHOTON ASQ ASIC, 8x DP, P3, disasm)
 *   - ft_asq_jit_x64.c   (Strict-W^X x86-64 ASQ superblock/trace JIT + portable fallback)
 *   - ft_dp_simd.c       (Isolated x86-64-v3 AVX2 DP ALU/funnel/transpose leaf + C11 fallback)
 *   - ft_fpu_34082.c     (Phase 2 optional TI TMS34082 FPU behind PhotonFpu*)
 *   - ft_snapshot.c      (VFT0 v3 TLV codec, read-only v2 upgrader, validator, COW bridge)
 */

#ifndef IVORY_FT_INTERNAL_H
#define IVORY_FT_INTERNAL_H

/* ========================================================================== *
 * 0. Explicit ABI Struct Offsets for ARM64 Assembly (ft_asq_arm64.S)         *
 *    Verified at compile time by _Static_assert(offsetof(...)) in            *
 *    ft_asq_lle.c and ft_fpu_34082.c.                                        *
 * ========================================================================== */

/* PhotonAsq field offsets (zero pointer/long fields -> identical on all 64-bit ABIs) */
#define FT_ASQ_OFF_CA                0
#define FT_ASQ_OFF_NEXT_CA           4
#define FT_ASQ_OFF_INTR_LEVEL        8
#define FT_ASQ_OFF_STACK             12
#define FT_ASQ_OFF_SP                140
#define FT_ASQ_OFF_SSR               144
#define FT_ASQ_OFF_TIM               148
#define FT_ASQ_OFF_NEUT_NEXT         172
#define FT_ASQ_OFF_DELAY_SLOT        173
#define FT_ASQ_OFF_EXT_PENDING       181
#define FT_ASQ_OFF_IN_ABORT          182
#define FT_ASQ_OFF_NO_PREEMPT_RUN    188
#define FT_ASQ_OFF_IDLE_PARKED       193
#define FT_ASQ_OFF_P3_STALLED        194
#define FT_ASQ_OFF_RFI0_GUARD        195
#define FT_ASQ_OFF_R                 216
#define FT_ASQ_OFF_BANK_SEL          360
#define FT_ASQ_OFF_PSR               364
#define FT_ASQ_OFF_ADR               368
#define FT_ASQ_OFF_MUL_STATE         388
#define FT_ASQ_OFF_DIV_STATE         392
#define FT_ASQ_OFF_READ_PIPE_COUNT   568
#define FT_ASQ_OFF_AD_PIPE0_VALID    592
#define FT_ASQ_OFF_AD_PIPE1_VALID    600
#define FT_ASQ_OFF_SYNC_COUNTER      636
#define FT_ASQ_OFF_SYNC_COUNTDOWN    644
#define FT_ASQ_OFF_AD_REG            660
#define FT_ASQ_OFF_CYCLE_COUNT       752

/* PhotonBoard.main_control offset (all preceding fields are uint32_t) */
#define FT_PB_OFF_MAIN_CONTROL       56

/* FtMicroOp (16 bytes) field offsets */
#define FT_UOP_SIZE                  16
#define FT_UOP_OFF_BANK0             0
#define FT_UOP_OFF_BANK1             4
#define FT_UOP_OFF_KIND              8
#define FT_UOP_OFF_PSU_OP            9
#define FT_UOP_OFF_IPU_OP            10
#define FT_UOP_OFF_B1_FLAGS          14
#define FT_UOP_OFF_VALID             15

/* FtFpuArm64Ctx (64 bytes) field offsets */
#define FT_FPU_CTX_OFF_REG_HI        0
#define FT_FPU_CTX_OFF_SCRATCHPAD    8
#define FT_FPU_CTX_OFF_BULK_DIRTY    16
#define FT_FPU_CTX_OFF_UOP_CACHE     24
#define FT_FPU_CTX_OFF_NORM_MASK     32
#define FT_FPU_CTX_OFF_PC            40
#define FT_FPU_CTX_OFF_SPENT         44
#define FT_FPU_CTX_OFF_CYCLES        48
#define FT_FPU_CTX_OFF_ST_ARITH      52
#define FT_FPU_CTX_OFF_ST_LAZY_U32   56
#define FT_FPU_CTX_OFF_ST_LAZY       60

/* FpuMicroOp (16 bytes) field offsets */
#define FT_FPU_UOP_OFF_RAW           0
#define FT_FPU_UOP_OFF_KIND          4
#define FT_FPU_UOP_OFF_RD            5
#define FT_FPU_UOP_OFF_SRC_A         6
#define FT_FPU_UOP_OFF_SRC_B         7
#define FT_FPU_UOP_OFF_SRC_C         8
#define FT_FPU_UOP_OFF_SRC_D         9
#define FT_FPU_UOP_OFF_IMM16         10
#define FT_FPU_UOP_OFF_FLAGS         12
#define FT_FPU_UOP_OFF_AUX           13
#define FT_FPU_UOP_OFF_EXTRA         14

#if !defined(__ASSEMBLER__)

#include "ivory_framethrower.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__GNUC__) || defined(__clang__)
#define FT_LIKELY(x)   __builtin_expect(!!(x), 1)
#define FT_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#define FT_LIKELY(x)   (x)
#define FT_UNLIKELY(x) (x)
#endif

/* Internal VME bus lookup implemented in vme_bus.c */
extern void *vme_bus_find_card_ctx_internal(VmeBus *bus, VmeCardKind kind);

/* ========================================================================== *
 * 1. Core Constants, Bulk Memory Geometry & Snapshot TLV Tags                *
 * ========================================================================== */

#define FT_CTX_MAGIC                 UINT32_C(0x50485432) /* "PHT2" */
#define FT_CTX_VERSION               UINT32_C(1)

#define FT_BOARD_VRAM_BYTES          (8U * 1024U * 1024U) /* 8 MiB planar VRAM per board */
#define FT_VRAM_BYTES_PER_BOARD      FT_BOARD_VRAM_BYTES
#define FT_VRAM_PIXELS               UINT32_C(0x00800000) /* 8M pixels (4K x 2K) */
#define FT_VRAM_PIXELS_1B_FOLDED     UINT32_C(0x00200000) /* 2M folded 32bpp pixels */
#define FT_SPAD_WORDS                UINT32_C(0x8000)     /* 32,768 x 32-bit (128 KiB) */
#define FT_UCODE_WORDS               UINT32_C(0x8000)     /* 32,768 x 56-bit (Bank 0 + Bank 1) */
#define FT_UCODE_MAIN_START          UINT32_C(0x0000)
#define FT_UCODE_MAIN_END            UINT32_C(0x7BFF)
#define FT_UCODE_SYNC_START          UINT32_C(0x7C00)
#define FT_UCODE_SYNC_END            UINT32_C(0x7FFF)

/* Logical 4 KiB COW page layout per board (2,144 pages/board):
 *   [0    .. 2047] = 2048 VRAM pages       (8 MiB)
 *   [2048 .. 2079] =   32 Scratchpad pages (128 KiB)
 *   [2080 .. 2111] =   32 Bank 0 pages     (128 KiB)
 *   [2112 .. 2143] =   32 Bank 1 pages     (128 KiB)
 */
#define FT_PAGE_BYTES                4096U
#define FT_PAGE_WORDS                1024U
#define FT_VRAM_PAGES_PER_BOARD      2048U
#define FT_SPAD_PAGES_PER_BOARD      32U
#define FT_UCODE0_PAGES_PER_BOARD    32U
#define FT_UCODE1_PAGES_PER_BOARD    32U
#define FT_PAGE_OFF_VRAM             0U
#define FT_PAGE_OFF_SPAD             (FT_PAGE_OFF_VRAM + FT_VRAM_PAGES_PER_BOARD)
#define FT_PAGE_OFF_UCODE0           (FT_PAGE_OFF_SPAD + FT_SPAD_PAGES_PER_BOARD)
#define FT_PAGE_OFF_UCODE1           (FT_PAGE_OFF_UCODE0 + FT_UCODE0_PAGES_PER_BOARD)
#define FT_LOGICAL_PAGES_PER_BOARD   (FT_PAGE_OFF_UCODE1 + FT_UCODE1_PAGES_PER_BOARD) /* 2144 */
#define FT_BULK_DIRTY_WORDS          ((FT_LOGICAL_PAGES_PER_BOARD + 63U) / 64U)       /* 34 */
#define FT_UOP_DIRTY_WORDS           (FT_UCODE_WORDS / 64U)                           /* 512 */

/* RAMDAC capacities */
#define FT_RAMDAC_PRIMARY_ENTRIES    1024U
#define FT_RAMDAC_ALT_ENTRIES        256U
#define FT_RAMDAC_OVL_ENTRIES        32U
#define FT_RAMDAC_CTRL_ENTRIES       16U

/* Timing & cooperative scheduling limits (12 MHz production Photon ASQ clock) */
#define FT_ASQ_CLOCK_HZ              UINT64_C(12000000)
#define FT_ASQ_CYCLES_PER_US         12U
#define FT_VBLANK_PERIOD_US          UINT64_C(16667)      /* ~60 Hz */
#define FT_VBLANK_ACTIVE_US          UINT64_C(1200)       /* ~1.2 ms */
#define FT_MAX_WIDTH                 2048U
#define FT_MAX_HEIGHT                2048U
#define FT_MAX_HLE_STEPS_PER_DRAIN   65536U
#define FT_MAX_TICK_CYCLES           48000U               /* 4 ms @ 12 MHz slice cap */
#define FT_POLL_CATCHUP_CYCLES       128U                 /* Deterministic host-poll burst */

/* MODE-0 Fill windows & DMM component masks */
#define FT_MODE0_FILL_EXPAND_BASE    UINT32_C(0x00080000)
#define FT_MODE0_FILL_MASK_BASE      UINT32_C(0x00100000)
#define FT_MODE0_FILL_INVERSE_BASE   UINT32_C(0x00180000)
#define FT_MODE0_FILL_SIZE           UINT32_C(0x00080000) /* 512 KW */
#define FT_DMM_COMPONENT_SHIFT       6U
#define FT_DMM_COMPONENT_MASK        (UINT32_C(3) << 6)

/* Hardware pipeline, DP, P3 & Debug Memory sizing */
#define FT_DP_PER_BOARD              8U
#define FT_DP_FIFO_DEPTH             8U
#define FT_ASQ_STACK_SIZE            32U
#define FT_ASQ_READ_FIFO_CAP         3U
#define FT_ASQ_READ_PIPE_SLOTS       8U
#define FT_ASQ_DEBUG_MEM_DEPTH       8192U
#define FT_P3_RX_FIFO_CAP            64U

/* External IRQ pending bits in PhotonAsq.ext_pending */
#define FT_ASQ_EXT1_SYNC             UINT8_C(0x01) /* Sync Engine -> EXT1 (ack: uMISC=3) */
#define FT_ASQ_EXT2_FG               UINT8_C(0x02) /* Framegrabber -> EXT2 (ack: uMISC=7) */
#define FT_ASQ_EXT4_BUS              UINT8_C(0x04) /* MAIN-CONTROL<19> -> EXT4 (ack: uMISC=4) */

/* Packed sync-separator & active-video line tracker in PhotonAsq.sync_clk_frac
 * (ABI-preserving: reuses existing serialized 32-bit field with zero struct growth). */
#define FT_SCF_VIS_CUR_MASK          UINT32_C(0x00000FFF) /* Active unblanked lines in current field */
#define FT_SCF_VIS_LAST_SHIFT        12U
#define FT_SCF_VIS_LAST_MASK         UINT32_C(0x00FFF000) /* Latched visible lines of last field */
#define FT_SCF_FRESET_SHIFT          24U
#define FT_SCF_FRESET_MASK           UINT32_C(0x0F000000) /* Post-serration hsync counter (FRAME_RESET) */
#define FT_SCF_PREV_BROAD            (UINT32_C(1) << 28)  /* Prev line had broad V-sync (>50% duty) */
#define FT_SCF_PREV_UNBLANK          (UINT32_C(1) << 29)  /* Prev line had blank_on != blank_off */
#define FT_SCF_PREV_VS_ANY           (UINT32_C(1) << 30)  /* Prev line had broad V-sync or VERT flag */

/* Packed last two completed visible field heights in FrameThrowerCard.scanline_accum
 * (bits <15:0> = latest field visible lines, bits <31:16> = previous field visible lines). */
#define FT_SLA_VIS_LAST_MASK         UINT64_C(0x0000FFFF)
#define FT_SLA_VIS_PREV_SHIFT        16U
#define FT_SLA_VIS_PREV_MASK         UINT64_C(0xFFFF0000)

/* VFT0 snapshot versions & TLV sub-chunk tags */
#define FT_SNAP_VERSION_V2           UINT32_C(2)
#define FT_SNAP_VERSION_V3           UINT32_C(3)
#define FT_SNAP_CHUNK_BYTES          FT_PAGE_BYTES
#define FT_SNAP_CHUNK_WORDS          FT_PAGE_WORDS
#define FT_SNAP_SPAD_CHUNKS          (FT_SPAD_WORDS / FT_SNAP_CHUNK_WORDS)
#define FT_SNAP_UCODE_CHUNKS         (FT_UCODE_WORDS / FT_SNAP_CHUNK_WORDS)
#define FT_SNAP_VRAM_CHUNKS_PER_BD   (FT_BOARD_VRAM_BYTES / FT_SNAP_CHUNK_BYTES)
#define FT_SNAP_FLAG_SINGLE_BOARD    UINT32_C(16)
#define FT_SNAP_TLV_CRITICAL_BIT     UINT32_C(0x80000000)

#define FT_TLV_TAG_MOD0              UINT32_C(0x30444F4D) /* "MOD0" */
#define FT_TLV_TAG_DPB0              UINT32_C(0x30425044) /* "DPB0" */
#define FT_TLV_TAG_ASQ0              UINT32_C(0x30515341) /* "ASQ0" */
#define FT_TLV_TAG_P3F0              UINT32_C(0x30463350) /* "P3F0" */
#define FT_TLV_TAG_FPU0              UINT32_C(0x30555046) /* "FPU0" (critical) */

/* ========================================================================== *
 * 2. Decoded Micro-Op Cache Entry (<= 16 B, Value-Only, Zero Fn Pointers)    *
 * ========================================================================== */

typedef enum FtMicroOpKind {
    FT_UOP_INVALID  = 0,
    FT_UOP_SHORT    = 1, /* Short XL-8136 PSU (<31:24>) + 24-bit XL-8137 IPU (<23:0>) */
    FT_UOP_LONG_BSR = 2, /* 0001: bsr imm28 */
    FT_UOP_LONG_SOB = 3, /* 0x01: sob imm24 */
    FT_UOP_LONG_BR  = 4, /* 0x02: br imm24 */
    FT_UOP_LONG_BRP = 5, /* 0x03: brp imm24 */
    FT_UOP_INTRA    = 6  /* 0x00: intrasystem transfer (push/pop/peek/rfi0/trap/mov) */
} FtMicroOpKind;

/* Bitflags in FtMicroOp.b1_flags */
#define FT_B1F_NO_PREEMPT            UINT8_C(0x01) /* Bank 1 <6> */
#define FT_B1F_DP_ADDR_GEN           UINT8_C(0x02) /* Bank 1 <16> */
#define FT_B1F_DIFF_ENG              UINT8_C(0x04) /* Bank 1 <17> */
#define FT_B1F_ADDR_GEN              UINT8_C(0x08) /* Bank 1 <21> */
#define FT_B1F_SPARE22               UINT8_C(0x10) /* Bank 1 <22> (hazard if set) */
#define FT_B1F_ALT_AD_BUS_ADDR       UINT8_C(0x20) /* Bank 1 <23> */
#define FT_B1F_CTRL_TRANSFER         UINT8_C(0x40) /* Branch/call/return/loop instruction */
#define FT_B1F_HAS_SIDE_EFFECT       UINT8_C(0x80) /* Any non-zero Bank 1 operation */

typedef struct FtMicroOp {
    uint32_t bank0;       /* Raw Bank 0 <31:0> (uCBUS) */
    uint32_t bank1;       /* Raw Bank 1 <23:0> (uInstruction<55:32>) */
    uint8_t  kind;        /* FtMicroOpKind */
    uint8_t  psu_op;      /* Decoded XL-8136 PSU opcode / subop */
    uint8_t  ipu_op;      /* Decoded XL-8137 IPU major opcode / cop mux */
    uint8_t  b1_mem_dp;   /* Bank 1 <5:0> uMEM/DP (or alt AD-bus reg <4:0> if ALT_AD) */
    uint8_t  b1_pix_path; /* Bank 1 <13:7> uPIXEL-PATH<6:0> */
    uint8_t  b1_misc;     /* <2:0> = uMISC<2:0>, <5:4> = uPIXEL-PIPE<1:0> */
    uint8_t  b1_flags;    /* FT_B1F_* bitmask */
    uint8_t  valid;       /* 1 if decoded and clean, 0 if dirty */
} FtMicroOp;

_Static_assert(sizeof(FtMicroOp) <= 16U, "FtMicroOp must be <= 16 bytes");

/* ========================================================================== *
 * 3. Per-Board 8x L1A3686 Drawing Processor State (32-Reg MODE-0 Map)        *
 * ========================================================================== */

/* Derived non-serialized per-process DP context descriptor (precomputed once per reg write) */
typedef struct FtDpCachedCtx {
    _Alignas(32) uint32_t folded_plane_pix_mask[FT_DP_PER_BOARD];
    _Alignas(32) uint32_t fill_a_planes[FT_DP_PER_BOARD];
    _Alignas(32) uint32_t fill_b_planes[FT_DP_PER_BOARD];
    uint8_t               alu8;
    uint8_t               plane_ena;
    uint8_t               src_sel;
    bool                  folded;
    bool                  bus_fill_b;
    bool                  mask_sel;
    bool                  dst_sel;
    bool                  alu_indep_of_d;
    bool                  valid;
} FtDpCachedCtx;

typedef struct PhotonDpState {
    /* 4 DP process contexts: 0..1 = VMEbus (no RMW), 2..3 = ASQ & Framegrabber */
    uint32_t plane_mask[4];
    uint32_t dp_alu[4];
    uint32_t fill_data_a[4];
    uint32_t fill_data_b[4];

    /* 8x per-DP registers (MODE-0 +16..+29) */
    uint32_t dp_config[FT_DP_PER_BOARD];     /* <4:0> bitplane, <5> rd-ena, <10:6> 0x100=8-DPs */
    uint16_t draw_data[FT_DP_PER_BOARD];     /* 16-bit per DP (+24..+29) */
    uint16_t draw_data_inc[FT_DP_PER_BOARD]; /* 16-bit per DP (+16..+21) */

    /* Board-wide full-copy DP control registers (+23, +30, +31) */
    uint32_t draw_ctrl;                      /* <0> RAM/FIFO, <1> INC-ENA, <2> 16-BIT-DRAW */
    uint32_t src_shift;                      /* <5:0> rot-left, <6> IGNORE-FIRST-SOURCE-PUSH */
    uint32_t mask_shift;                     /* <5:0> rot-left, <6> IGNORE-FIRST-MASK-PUSH */

    /* 3x 8-word x 8-plane RAM/FIFOs (transposed [slot][plane] for 32-byte SIMD vector ops) */
    _Alignas(32) uint32_t src_fifo[FT_DP_FIFO_DEPTH][FT_DP_PER_BOARD];
    _Alignas(32) uint32_t mask_fifo[FT_DP_FIFO_DEPTH][FT_DP_PER_BOARD];
    _Alignas(32) uint32_t dst_fifo[FT_DP_FIFO_DEPTH][FT_DP_PER_BOARD];

    /* 64->32 funnel barrel shifter saved-word regs & prev memory-read regs */
    _Alignas(32) uint32_t src_saved[FT_DP_PER_BOARD];
    _Alignas(32) uint32_t mask_saved[FT_DP_PER_BOARD];
    _Alignas(32) uint32_t prev_read[FT_DP_PER_BOARD];

    /* FIFO pointers & ignore-first-push latches */
    uint8_t  src_wr_ptr;
    uint8_t  src_rd_ptr;
    uint8_t  src_count;
    uint8_t  mask_wr_ptr;
    uint8_t  mask_rd_ptr;
    uint8_t  mask_count;
    uint8_t  dst_wr_ptr;
    uint8_t  dst_rd_ptr;
    uint8_t  dst_count;
    bool     src_ignore_first;
    bool     mask_ignore_first;

    /* Elastic Pixel Path Buffer FIFOs & external mask latch */
    uint8_t  pix_buf_src[4];
    uint8_t  pix_buf_mask[4];
    uint8_t  pix_buf_dst[4];
    uint8_t  pix_buf_src_rd;
    uint8_t  pix_buf_src_wr;
    uint8_t  pix_buf_src_cnt;
    uint8_t  pix_buf_mask_rd;
    uint8_t  pix_buf_mask_wr;
    uint8_t  pix_buf_mask_cnt;
    uint8_t  pix_buf_dst_rd;
    uint8_t  pix_buf_dst_wr;
    uint8_t  pix_buf_dst_cnt;
    uint8_t  pix_out_src;
    uint8_t  pix_out_mask;
    uint8_t  pix_out_dst;
    uint8_t  ext_mask_reg;

    /* Cycle timestamps for < 3 cycle push-to-pop/reset/write hazard checks */
    uint64_t last_src_push_cycle;
    uint64_t last_mask_push_cycle;
    uint64_t last_dst_push_cycle;
    uint64_t src_push_cyc[FT_DP_FIFO_DEPTH];
    uint64_t mask_push_cyc[FT_DP_FIFO_DEPTH];
    uint64_t dst_push_cyc[FT_DP_FIFO_DEPTH];
    uint8_t  src_push_valid;
    uint8_t  mask_push_valid;
    uint8_t  dst_push_valid;

    /* Open VDRAM page-mode tracking (for authentic 2-cycle breakout) */
    uint32_t open_row_addr;
    uint8_t  open_row_mode;
    uint8_t  open_row_proc;
    bool     row_open;

    /* Derived non-serialized per-process DP context cache (invalidated on reg/component writes) */
    FtDpCachedCtx cached_ctx[4];
} PhotonDpState;

/* ========================================================================== *
 * 4. Per-Board ASQ State (XL-8136 PSU, XL-8137 IPU, PHOTON ASQ ASIC)         *
 * ========================================================================== */

typedef struct FtReadFifo {
    uint32_t data[FT_ASQ_READ_FIFO_CAP];
    uint8_t  head;
    uint8_t  tail;
    uint8_t  count;
    uint32_t last_popped; /* Returned on underflow */
} FtReadFifo;

typedef struct FtReadPipeEntry {
    uint64_t ready_cycle; /* Cycle when result pushes into read_fifo[intr_lvl] */
    uint32_t value;
    uint8_t  intr_lvl;    /* CA<31> at issue time (0 or 1) */
    bool     valid;
    bool     is_slow;     /* +4 cyc slow local vs +3 cyc fast */
} FtReadPipeEntry;

typedef struct FtAdPendingWrite {
    bool     valid;
    uint8_t  reg_idx;     /* 0x00..0x1F AD-bus register index */
    uint32_t value;
} FtAdPendingWrite;

typedef struct PhotonAsq {
    /* Weitek XL-8136 Program Sequencing Unit (PSU) */
    uint32_t             ca;               /* CA<14:0> current microaddress */
    uint32_t             next_ca;          /* Next fetch microaddress */
    uint32_t             intr_level;       /* CA<31> (0 = base, 1 = ISR) */
    uint32_t             stack[FT_ASQ_STACK_SIZE];
    uint32_t             sp;               /* 0..32 */
    uint32_t             ssr;              /* System Status Register */
    uint32_t             tim;              /* Internal Timer Register */
    uint32_t             iea;              /* Interrupt Enable/Address */
    uint32_t             ifa;              /* Interrupt Flag/Address */
    uint32_t             brk;              /* Breakpoint Register */
    uint32_t             ibr;              /* Interrupt Base Register */
    uint32_t             ila;              /* Interrupt Load Address (ext=31) */
    bool                 neut_next;        /* Delay-slot neutralization latch */
    bool                 delay_slot;       /* Currently executing delay slot */
    uint32_t             delay_target;     /* Branch target committed after delay slot */
    bool                 delay_target_valid;
    uint8_t              ext_pending;      /* FT_ASQ_EXT1_SYNC | EXT2_FG | EXT4_BUS */
    bool                 in_abort;
    uint32_t             abort_wait_cycles;
    uint32_t             no_preempt_run;   /* Consecutive cycles with uNO-PREEMPT=1 */
    bool                 single_step_armed;
    bool                 idle_parked;
    bool                 p3_stalled;
    uint8_t              rfi0_guard;       /* Suppresses IRQ for 1 cycle between rfi0 & rfi1 */
    uint32_t             idle_poll_hits;   /* Consecutive write-free idle-poll loop iterations */
    uint32_t             idle_poll_pc;     /* Branch target PC of tracked idle-poll loop */
    uint32_t             idle_poll_fp;     /* Scratchpad head pointer / poll address */
    bool                 idle_poll_had_write; /* True if current iteration wrote VRAM/DP/P3/local */
    uint8_t              idle_poll_miss;   /* Non-anchor candidate branches since last anchor hit */
    bool                 idle_poll_refresh_fp; /* Re-latch post-ISR fp_sig on first level-0 hit */
    FrameThrowerRunState run_state;

    /* Weitek XL-8137 Integer Processing Unit (IPU) */
    uint32_t             r[32];            /* R0..R31 */
    uint32_t             rp[4];            /* Shadow registers R28P..R31P */
    bool                 bank_sel;         /* swbank selector */
    uint32_t             psr;              /* Processor Status Register (cn=0..3, flags) */
    uint32_t             adr;              /* Address Register */
    uint32_t             am;               /* Multiply/Divide High */
    uint32_t             al;               /* Multiply/Divide Low */
    uint32_t             flr;              /* Field Length Register */
    uint32_t             sar;              /* Shift Amount Register */
    uint32_t             mul_state;        /* Iterative multiply state */
    uint32_t             div_state;        /* Iterative divide state */
    bool                 div_active;       /* Tracks active div for XL-8137 erratum */

    /* Dual CA<31>-indexed 3-word read FIFOs + +3/+4 latency pipeline */
    FtReadFifo           read_fifo[2];
    FtReadPipeEntry      read_pipe[FT_ASQ_READ_PIPE_SLOTS];
    uint32_t             read_pipe_count;
    uint64_t             last_slow_local_cycle;
    uint64_t             last_mem_dp_read_cycle;

    /* 1-cycle AD-bus write pipeline */
    FtAdPendingWrite     ad_pipe[2];

    /* PHOTON ASQ Companion ASIC: Sync / Blank Timing Engine (0x00..0x04) */
    uint32_t             sync_control;      /* 0x00: INTR ON<9:0>, VERT<10>, RST<11>, TEST<12> */
    uint32_t             sync_control_next;
    uint32_t             sync_test;         /* 0x01: <9:0> */
    uint32_t             sync_timing;       /* 0x02: SYNC ON<9:0>, SYNC OFF<25:16> */
    uint32_t             sync_timing_next;
    uint32_t             blank_timing;      /* 0x04: BLANK ON<9:0>, BLANK OFF<25:16> */
    uint32_t             blank_timing_next;
    uint32_t             sync_counter;      /* 10-bit counter clocked at Pixel Clock / 4 */
    uint32_t             sync_clk_frac;     /* Fractional divider accumulator */
    uint32_t             sync_countdown;    /* Cycles until next sync/blank/intr event */
    bool                 sync_out;
    bool                 blank_out;
    bool                 intr_out;

    /* PHOTON ASQ: Difference Engine (0x05..0x07) */
    uint16_t             diff_op0;
    uint16_t             diff_acc;          /* <15> feeds FPCN mux 2 and DP DrawData carry */
    uint16_t             diff_op1;

    /* PHOTON ASQ: Memory Address Generator (0x08..0x0C, 0x0E) */
    uint32_t             ad_reg;            /* 0x08: asq:ad */
    uint32_t             addr_gen_op0;      /* 0x09 */
    uint32_t             addr_gen_ctrl;     /* 0x0A */
    uint32_t             addr_gen_op1;      /* 0x0B */
    uint32_t             addr_gen_acc;      /* 0x0C */
    uint32_t             addr_gen_last_edge;/* 0x0E: <4:0> */

    /* PHOTON ASQ: DP Address Generator (0x10..0x11) */
    uint8_t              dp_addr_acc;
    uint8_t              dp_addr_inc;

    /* PHOTON ASQ: Framegrabber Counters (0x12, 0x14..0x17, double-buffered) */
    uint32_t             fg_inc;            /* 0x12: <4:0> */
    uint32_t             fg_curr_addr;      /* 0x14: <26:0> */
    uint32_t             fg_next_addr;      /* 0x15: <31:28> mode, <27> proc, <26:0> addr */
    uint32_t             fg_curr_count;     /* 0x16: <5:0> */
    uint32_t             fg_next_count;     /* 0x17: <5:0> */

    /* PHOTON ASQ: Pixel Path Multiplier & Soft-Matte Pipeline (0x18..0x1A, 0x1C) */
    uint8_t              pix_fg;
    uint8_t              pix_bg;
    uint8_t              pix_bg_d1;
    uint8_t              pix_bg_d2;
    uint8_t              pix_matte;
    int32_t              pix_prod_s1;       /* Stage 1: (FG - BG) * MATTE (17-bit signed) */
    int32_t              pix_prod_s2;       /* Stage 2: delayed product for /254 rounding */
    uint32_t             pix_mult_in;       /* 0x19 */
    bool                 pix_mult_prod_to_in_active; /* 0x1A early 1-stage tap */
    uint8_t              pix_mult_prod_to_in_val;
    uint32_t             pix_mult_prod;     /* 0x1C: <15:0> + sign <31> */
    uint32_t             pix_mult_prod_fudged; /* /254 rounded <7:0> + sign <31> */
    uint32_t             soft_matte_sum;    /* 0x18: <7:0> (rounded + bg_d2) & 0xFF */

    /* VDP/RAMDAC DMA state & per-board execution counters */
    uint32_t             last_ad_bus_val;
    uint64_t             cycle_count;
    uint64_t             sync_irq_count;
    uint64_t             ext2_irq_count;
    uint64_t             ext4_irq_count;
    uint64_t             hazard_count;
} PhotonAsq;

/* ========================================================================== *
 * 5. Phase 2 Optional TI TMS34082 FPU Socket (Opaque in ft_internal.h)       *
 * ========================================================================== */

typedef struct PhotonFpu PhotonFpu;

PhotonFpu  *ft_fpu_create(void);
void        ft_fpu_destroy(PhotonFpu *fpu);
void        ft_fpu_invalidate_jit(PhotonFpu *fpu);
void        ft_fpu_reset(PhotonFpu *fpu, bool asserted);
void        ft_fpu_step(PhotonFpu *fpu, uint32_t *scratchpad,
                        uint64_t *bulk_dirty, uint32_t cycles);
bool        ft_fpu_coint(const PhotonFpu *fpu);
void        ft_fpu_get_status(const PhotonFpu *fpu,
                              bool *out_running, bool *out_coint,
                              uint32_t *out_pc, uint32_t *out_cr, uint32_t *out_st);
size_t      ft_fpu_save_tlv(const PhotonFpu *fpu, uint8_t *dst, size_t cap);
IvoryStatus ft_fpu_load_tlv(PhotonFpu *fpu, const uint8_t *src, size_t len);

/* ========================================================================== *
 * 6. Per-Board PhotonBoard, P3 Fabric & Card Context (FrameThrowerCard)      *
 * ========================================================================== */

typedef struct PhotonBoard {
    uint32_t      slot;              /* Physical slot 0..3 (R, G, B, A) */

    /* Local Device Registers */
    uint32_t      vme_interrupt;
    uint32_t      display_mem_mode[8];
    uint32_t      display_mem_config;
    uint32_t      refresh_period;
    uint32_t      refresh_count;
    uint32_t      asq_comm;          /* <3:0> ASQ-STATUS, <7:4> BUS-STATUS */
    uint32_t      main_control;
    uint32_t      framegrabber_ctrl;
    uint32_t      interboard_ctrl;
    uint32_t      ramdac_addr;       /* 10-bit indirect address <9:0> (lane 0 mirror) */
    uint32_t      ramdac_addr_lo;    /* 4x 8-bit Bt461 CTRL-0 low-addr lanes */
    uint32_t      ramdac_addr_hi;    /* 4x 2-bit Bt461 CTRL-1 high-addr lanes (mask 0x03030303) */
    uint32_t      pan;
    uint32_t      zoom;
    uint32_t      vdp_ctrl2;
    uint32_t      vdp_ctrl3;
    uint32_t      line_start_0;
    uint32_t      line_start_1;
    uint32_t      line_length_0;
    uint32_t      line_length_1;
    uint32_t      video_backtiming;
    uint32_t      video_config;
    uint32_t      debug_memory;
    uint32_t      fpu_control;
    uint32_t      vdp_line_count;    /* Readback when LINE-START-1<7> == 1 */

    /* Per-board RAMDAC palettes & control registers (4 parallel 8-bit lanes) */
    uint32_t      ramdac_primary[FT_RAMDAC_PRIMARY_ENTRIES];
    uint32_t      ramdac_alt[FT_RAMDAC_ALT_ENTRIES];
    uint32_t      ramdac_ovl[FT_RAMDAC_OVL_ENTRIES];
    uint32_t      ramdac_ctrl[FT_RAMDAC_CTRL_ENTRIES];

    /* Per-board RORA VME IRQ state */
    uint8_t       irq_level;         /* 1..7 (0 = disabled) */
    uint8_t       irq_vector;        /* {LEVEL<2:0>, ID<4:0>} */
    bool          irq_pending;

    /* Per-board 8x L1A3686 Drawing Processors */
    PhotonDpState dp;

    /* Per-board Contiguous Bulk Memories (Heap-Allocated; vram is 32-byte aligned) */
    uint8_t      *vram_raw;          /* Unaligned base pointer for ISO C11 32B over-allocation */
    uint8_t      *vram;              /* 8 MiB contiguous VRAM (32-byte aligned; chunky or planar) */
    uint32_t     *scratchpad;        /* 32 KW (128 KiB) */
    uint32_t     *ucode_bank0;       /* 32 KW (128 KiB, <31:0>) */
    uint32_t     *ucode_bank1;       /* 32 KW (128 KiB, <23:0>) */
    bool          vram_is_planar;    /* True when word w holds uint32_t planes[8] contiguously */
    bool          has_avx2;          /* Mirrored runtime AVX2 capability from FrameThrowerCard */

    /* Derived Non-Serialized Caches (rebuilt by ft_rebuild_derived_state()) */
    FtMicroOp    *uop_cache;         /* Lazy-allocated 32K entries (512 KiB/board) */
    uint64_t      uop_dirty[FT_UOP_DIRTY_WORDS];
    uint64_t      bulk_dirty[FT_BULK_DIRTY_WORDS];
    bool          uop_any_dirty;     /* Fast-skip flag for ft_asq_decode_dirty_uops() */
    bool          ucode_hash_dirty;  /* Fast-skip flag for microcode FNV-1a re-hashing */
    uint32_t      ucode_gen;         /* Monotonic generation bumped on every ucode write */

    /* Per-board ASQ Core, Optional Phase 2 FPU & Optional 8K Debug Trace FIFO */
    PhotonAsq     asq;
    PhotonFpu    *fpu;               /* NULL when !cfg.fpu_enabled */
    uint32_t     *debug_trace;       /* Optional 8K-word ASQ trace FIFO */
    uint32_t      debug_trace_wr;
    uint32_t      debug_trace_rd;
    uint32_t      debug_trace_count;
    uint8_t       debug_trace_phase; /* 0..8 for 9-read entry extraction on <31:29> */
    bool          debug_trace_enabled; /* Latched true on strict_hazards or DEBUG-MEMORY access */

    /* Per-board latched microcode region hashes */
    uint64_t      main_hash;         /* FNV-1a over 0x0000..0x7BFF */
    uint64_t      sync_hash;         /* FNV-1a over 0x7C00..0x7FFF */
} PhotonBoard;

typedef struct FtP3SlotFifo {
    uint8_t  data[FT_P3_RX_FIFO_CAP];
    uint16_t head;
    uint16_t tail;
    uint16_t count;
    uint32_t tx_stalls;
    uint32_t rx_stalls;
} FtP3SlotFifo;

typedef struct FtP3Fabric {
    FtP3SlotFifo rx[FT_NUM_PHOTONS];
    uint8_t      bus_data;           /* Last 8-bit value driven on P3 data bus */
    uint8_t      handshake_wired;    /* 4-bit open-collector wired-OR lines <3:0> */
    uint8_t      rx_nonempty_mask;   /* Bit b set iff rx[b].count > 0 */
    uint8_t      rx_full_mask;       /* Bit b set iff rx[b].count >= FT_P3_RX_FIFO_CAP */
    uint8_t      tx_ready_mask;      /* Bit b set iff board b can TX without stalling */
    uint32_t     active_traffic;     /* Non-zero while 1-cycle P3 lockstep is needed */
    uint32_t     deadlock_cycles;    /* Consecutive cycles all enabled boards stalled on P3 */
} FtP3Fabric;

typedef struct FtAsqJit FtAsqJit;

typedef struct FrameThrowerCard {
    /* Leading hot-reload guard header (checked before unloading old libivory_core) */
    uint32_t                ctx_magic;
    uint32_t                ctx_version;
    uint32_t                ctx_size;
    uintptr_t               core_cookie;

    /* Host / VME backrefs & topology */
    void                   *self_raw;        /* Unaligned base pointer for ISO C11 32B card align */
    MerlinBoard            *board;
    VmeBus                 *vme_bus;
    uint32_t                base_addr;
    uint32_t                width;
    uint32_t                height;
    uint32_t                num_photons;     /* 1 (:SINGLE-BOARD) or 4 (:FOUR-BOARD) */
    bool                    ccu_primary;
    bool                    has_avx2;        /* Cached runtime AVX2/x86-64-v3 capability */
    bool                    fixed_size;      /* Explicit non-default size (disables BIT auto-size) */
    FrameThrowerConfig      cfg;

    /* Active mode latch & switchover history */
    FrameThrowerExecMode    latched_mode;
    bool                    lle_active;
    bool                    ucode_dirty_since_latch;
    bool                    ucode_dirty_warned;
    char                    matched_profile[32];
    FrameThrowerSwitchEvent switchover_log[FT_SWITCH_LOG_CAP];
    uint32_t                switchover_head;
    uint32_t                switchover_count;
    uint64_t                switchover_seq;

    /* Non-invasive hardware-transferability hazard ring */
    FrameThrowerHazardEntry hazards[FT_HAZARD_RING_CAP];
    uint32_t                hazard_head;
    uint32_t                hazard_count;
    uint64_t                total_hazards;

    /* Shared P3 interboard fabric, timing & telemetry */
    FtP3Fabric              p3;
    uint64_t                virtual_cycle_credit;
    uint64_t                total_asq_cycles;
    uint64_t                vblank_accum_us;
    uint64_t                vblank_count;
    uint64_t                scanline_accum;
    uint64_t                frame_counter;
    uint64_t                vram_writes;
    uint64_t                hle_cmds_executed;
    uint64_t                hle_unimpl_count;
    uint32_t                hle_last_unimpl_op;
    uint32_t                hle_last_unimpl_fp;
    uint32_t                dirty_seq;
    bool                    vram_dirty;
    bool                    vsync_wait_pending;
    bool                    prev_vertical;

    /* Strict-W^X x86-64 ASQ Superblock/Trace JIT (non-serialized, lazy-allocated) */
    FtAsqJit               *asq_jit;
    uint64_t                lockstep_4b_cycles;
    uint32_t                ucode_sync_gen[FT_NUM_PHOTONS];
    bool                    all_ucode_identical;
    bool                    jit_disabled;
    bool                    lockstep_disabled;

    /* Up to 4 independent Photon Rev 2 boards (slots 0..num_photons-1) */
    PhotonBoard             boards[FT_NUM_PHOTONS];

    /* Optional Analog/Digital Video Processor (AVP) subsystem (slots 4..6) */
    struct FtAvpUnit       *avp;
} FrameThrowerCard;

/* ========================================================================== *
 * 7. Inline Endian, Choke-Point Dirty Tracking, ALU & Hash Helpers           *
 * ========================================================================== */

static inline FrameThrowerCard *ft_find_card(MerlinBoard *board) {
    if (board == NULL || board->vme == NULL) {
        return NULL;
    }
    return (FrameThrowerCard *)vme_bus_find_card_ctx_internal(
        board->vme, VME_CARD_FRAMETHROWER);
}

static inline const FrameThrowerCard *ft_find_card_const(const MerlinBoard *board) {
    if (board == NULL || board->vme == NULL) {
        return NULL;
    }
    return (const FrameThrowerCard *)vme_bus_find_card_ctx_internal(
        board->vme, VME_CARD_FRAMETHROWER);
}

static inline uint32_t ft_le32_read(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static inline void ft_le32_write(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static inline uint64_t ft_le64_read(const uint8_t *p) {
    return (uint64_t)ft_le32_read(p) |
           ((uint64_t)ft_le32_read(p + 4U) << 32);
}

static inline void ft_le64_write(uint8_t *p, uint64_t v) {
    ft_le32_write(p, (uint32_t)(v & UINT64_C(0xFFFFFFFF)));
    ft_le32_write(p + 4U, (uint32_t)(v >> 32));
}

/* Choke-point dirty tracking for COW checkpoints & micro-op cache */
static inline void ft_board_mark_bulk_page(PhotonBoard *pb, uint32_t logical_page) {
    if (pb != NULL && logical_page < FT_LOGICAL_PAGES_PER_BOARD) {
        pb->bulk_dirty[logical_page >> 6] |= (UINT64_C(1) << (logical_page & 63U));
    }
}

static inline void ft_board_mark_all_bulk_dirty(PhotonBoard *pb) {
    if (pb == NULL) {
        return;
    }
    for (uint32_t i = 0U; i < FT_BULK_DIRTY_WORDS; i++) {
        pb->bulk_dirty[i] = UINT64_C(0xFFFFFFFFFFFFFFFF);
    }
    /* Mask trailing unused bits beyond FT_LOGICAL_PAGES_PER_BOARD (2144) */
    uint32_t rem = FT_LOGICAL_PAGES_PER_BOARD & 63U;
    if (rem != 0U) {
        pb->bulk_dirty[FT_BULK_DIRTY_WORDS - 1U] = (UINT64_C(1) << rem) - 1U;
    }
}

static inline void ft_vram_mark_dirty_page(PhotonBoard *pb, uint32_t vram_page) {
    if (vram_page < FT_VRAM_PAGES_PER_BOARD) {
        ft_board_mark_bulk_page(pb, FT_PAGE_OFF_VRAM + vram_page);
    }
}

static inline void ft_vram_mark_dirty_byte(PhotonBoard *pb, uint32_t byte_off) {
    ft_vram_mark_dirty_page(pb, (byte_off & (FT_BOARD_VRAM_BYTES - 1U)) >> 12);
}

static inline void ft_vram_mark_dirty_range(PhotonBoard *pb, uint32_t byte_off, uint32_t byte_len) {
    if (pb == NULL || byte_len == 0U) {
        return;
    }
    uint32_t start = byte_off & (FT_BOARD_VRAM_BYTES - 1U);
    uint32_t end = start + byte_len - 1U;
    if (end >= FT_BOARD_VRAM_BYTES) {
        end = FT_BOARD_VRAM_BYTES - 1U;
    }
    uint32_t p0 = start >> 12;
    uint32_t p1 = end >> 12;
    for (uint32_t p = p0; p <= p1; p++) {
        ft_vram_mark_dirty_page(pb, p);
    }
}

static inline bool ft_board_asq_is_running(const PhotonBoard *pb) {
    return ((pb->main_control & FT_MC_RUN) != 0U) &&
           ((pb->main_control & FT_MC_ASQ_RESET_N) != 0U);
}

static inline void ft_asq_wake_idle(PhotonBoard *pb) {
    if (pb == NULL) {
        return;
    }
    pb->asq.idle_parked          = false;
    pb->asq.idle_poll_hits       = 0U;
    pb->asq.idle_poll_miss       = 0U;
    pb->asq.idle_poll_refresh_fp = false;
    if (pb->asq.run_state == FT_RUN_IDLE_PARK) {
        pb->asq.run_state = ft_board_asq_is_running(pb) ? FT_RUN_RUNNING : FT_RUN_HALTED;
    }
}

static inline void ft_spad_write_word(PhotonBoard *pb, uint32_t word_idx, uint32_t val) {
    if (pb == NULL || pb->scratchpad == NULL) {
        return;
    }
    uint32_t w = word_idx & (FT_SPAD_WORDS - 1U);
    pb->scratchpad[w] = val;
    ft_board_mark_bulk_page(pb, FT_PAGE_OFF_SPAD + (w >> 10));
    ft_asq_wake_idle(pb);
}

static inline void ft_ucode_write_word(PhotonBoard *pb, uint32_t bank,
                                       uint32_t word_idx, uint32_t val) {
    if (pb == NULL) {
        return;
    }
    uint32_t w = word_idx & (FT_UCODE_WORDS - 1U);
    if (bank == 0U) {
        if (pb->ucode_bank0 == NULL) {
            return;
        }
        pb->ucode_bank0[w] = val;
        ft_board_mark_bulk_page(pb, FT_PAGE_OFF_UCODE0 + (w >> 10));
    } else {
        if (pb->ucode_bank1 == NULL) {
            return;
        }
        pb->ucode_bank1[w] = val & UINT32_C(0x00FFFFFF);
        ft_board_mark_bulk_page(pb, FT_PAGE_OFF_UCODE1 + (w >> 10));
    }
    pb->uop_dirty[w >> 6] |= (UINT64_C(1) << (w & 63U));
    pb->uop_any_dirty = true;
    pb->ucode_hash_dirty = true;
    pb->ucode_gen++;
    if (pb->uop_cache != NULL) {
        pb->uop_cache[w].valid = 0U;
    }
    ft_asq_wake_idle(pb);
}

static inline bool ft_is_multiboard(const FrameThrowerCard *card) {
    return card->num_photons > 1U;
}

static inline bool ft_asq_is_running(const FrameThrowerCard *card) {
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        if (ft_board_asq_is_running(&card->boards[b])) {
            return true;
        }
    }
    return false;
}

static inline bool ft_board_is_folded(const FrameThrowerCard *card,
                                      const PhotonBoard *pb, uint32_t proc) {
    if (ft_is_multiboard(card)) {
        return false;
    }
    if ((pb->vdp_ctrl2 & FT_VDP2_FOLDED_MODE) != 0U) {
        return true;
    }
    if ((pb->dp.dp_alu[proc & 3U] & FT_DP_ALU_FOLDED) != 0U) {
        return true;
    }
    return false;
}

static inline const PhotonBoard *ft_board_for_component(const FrameThrowerCard *card,
                                                        uint32_t comp) {
    if (!ft_is_multiboard(card)) {
        return &card->boards[0];
    }
    comp &= 3U;
    if (((card->boards[comp].main_control & FT_MC_COMPONENT_MASK) >> FT_MC_COMPONENT_SHIFT) == comp) {
        return &card->boards[comp];
    }
    for (uint32_t b = 0U; b < card->num_photons; b++) {
        if (((card->boards[b].main_control & FT_MC_COMPONENT_MASK) >> FT_MC_COMPONENT_SHIFT) == comp) {
            return &card->boards[b];
        }
    }
    return &card->boards[comp];
}

/* 2-arg 4-bit Symbolics TV:ALU-* truth table on 32 bits */
static inline uint32_t ft_alu4_eval(uint8_t alu4, uint32_t src, uint32_t dst) {
    uint32_t out = 0U;
    if ((alu4 & 1U) != 0U) {
        out |= (src & dst);
    }
    if ((alu4 & 2U) != 0U) {
        out |= ((~src) & dst);
    }
    if ((alu4 & 4U) != 0U) {
        out |= (src & (~dst));
    }
    if ((alu4 & 8U) != 0U) {
        out |= ((~src) & (~dst));
    }
    return out;
}

/* 3-arg 8-bit L1A3686 DP boolean ALU truth table on 32 bits (S=src, D=dst, M=mask):
 *   bit index = (~(4*M + 2*D + S)) & 7  (matches 3-ARG-ALU: <3:0> for M=1, <7:4> for M=0) */
static inline uint32_t ft_alu3_eval(uint8_t alu8, uint32_t src, uint32_t dst, uint32_t mask) {
    uint32_t m1 = ft_alu4_eval((uint8_t)(alu8 & 0x0FU), src, dst);
    uint32_t m0 = ft_alu4_eval((uint8_t)((alu8 >> 4) & 0x0FU), src, dst);
    return (m1 & mask) | (m0 & (~mask));
}

static inline uint32_t ft_add_sat8_lanes(uint32_t dst, uint32_t src, uint32_t mask) {
    uint32_t res = 0U;
    for (uint32_t lane = 0U; lane < 4U; lane++) {
        uint32_t shift = lane * 8U;
        uint32_t a = (dst >> shift) & 0xFFU;
        uint32_t b = (src >> shift) & 0xFFU;
        uint32_t s = a + b;
        if (s > 0xFFU) {
            s = 0xFFU;
        }
        res |= (s << shift);
    }
    return (dst & ~mask) | (res & mask);
}

/* Deterministic 64-bit FNV-1a microcode region digest (Gate 0 spec):
 *   offset = 0xCBF29CE484222325, prime = 0x100000001B3.
 *   For each addr in [start_addr .. end_addr] inclusive:
 *     hash 4 LE bytes of ucode_bank0[addr], then 4 LE bytes of (ucode_bank1[addr] & 0x00FFFFFF). */
static inline uint64_t ft_fnv1a_ucode_region(const PhotonBoard *pb,
                                             uint32_t start_addr,
                                             uint32_t end_addr) {
    uint64_t h = UINT64_C(0xCBF29CE484222325);
    if (pb == NULL || pb->ucode_bank0 == NULL || pb->ucode_bank1 == NULL ||
        start_addr > end_addr || end_addr >= FT_UCODE_WORDS) {
        return h;
    }
    for (uint32_t addr = start_addr; addr <= end_addr; addr++) {
        uint32_t w0 = pb->ucode_bank0[addr];
        uint32_t w1 = pb->ucode_bank1[addr] & UINT32_C(0x00FFFFFF);
        h ^= (uint64_t)(w0 & 0xFFU);         h *= UINT64_C(0x100000001B3);
        h ^= (uint64_t)((w0 >> 8) & 0xFFU);  h *= UINT64_C(0x100000001B3);
        h ^= (uint64_t)((w0 >> 16) & 0xFFU); h *= UINT64_C(0x100000001B3);
        h ^= (uint64_t)((w0 >> 24) & 0xFFU); h *= UINT64_C(0x100000001B3);
        h ^= (uint64_t)(w1 & 0xFFU);         h *= UINT64_C(0x100000001B3);
        h ^= (uint64_t)((w1 >> 8) & 0xFFU);  h *= UINT64_C(0x100000001B3);
        h ^= (uint64_t)((w1 >> 16) & 0xFFU); h *= UINT64_C(0x100000001B3);
        h ^= (uint64_t)((w1 >> 24) & 0xFFU); h *= UINT64_C(0x100000001B3);
    }
    return h;
}

static inline void ft_board_ensure_ucode_hashes(const PhotonBoard *cpb) {
    if (cpb != NULL && FT_UNLIKELY(cpb->ucode_hash_dirty)) {
        PhotonBoard *pb      = (PhotonBoard *)(uintptr_t)cpb;
        pb->main_hash        = ft_fnv1a_ucode_region(cpb, FT_UCODE_MAIN_START, FT_UCODE_MAIN_END);
        pb->sync_hash        = ft_fnv1a_ucode_region(cpb, FT_UCODE_SYNC_START, FT_UCODE_SYNC_END);
        pb->ucode_hash_dirty = false;
    }
}

static inline void ft_dp_invalidate_all_ctx(PhotonBoard *pb) {
    if (pb == NULL) {
        return;
    }
    pb->dp.cached_ctx[0].valid = false;
    pb->dp.cached_ctx[1].valid = false;
    pb->dp.cached_ctx[2].valid = false;
    pb->dp.cached_ctx[3].valid = false;
}

/* ========================================================================== *
 * 8. Cross-TU Core Prototypes                                                *
 * ========================================================================== */

/* vme_framethrower.c: card lifecycle, local devices, DP regs, mode latch & hazards */
void     ft_notify_irq_change(FrameThrowerCard *card);
void     ft_init_board_ramdac(PhotonBoard *pb, bool ccu_primary);
void     ft_reset_board_state(FrameThrowerCard *card, uint32_t slot);
bool     ft_alloc_card_storage(FrameThrowerCard *card, uint32_t num_photons);
void     ft_free_card_storage(FrameThrowerCard *card);
void     ft_board_ensure_vram_planar(PhotonBoard *pb);
void     ft_board_ensure_vram_chunky(PhotonBoard *pb);
void     ft_rebuild_derived_state(FrameThrowerCard *card, bool relatch_mode);
void     ft_record_hazard(FrameThrowerCard *card, uint32_t slot, uint32_t pc,
                          FrameThrowerHazardKind kind, uint32_t detail);
void     ft_record_switchover(FrameThrowerCard *card,
                              FrameThrowerExecMode prev_mode,
                              FrameThrowerExecMode new_mode,
                              uint32_t trigger_board, uint32_t reason,
                              const char *profile);
void     ft_latch_execution_mode(FrameThrowerCard *card,
                                 uint32_t trigger_board, uint32_t reason);
uint32_t ft_p3_update_handshakes(FrameThrowerCard *card);
void     ft_p3_recompute_tx_ready(FrameThrowerCard *card);
void     ft_p3_recompute_masks(FrameThrowerCard *card);
uint32_t ft_dp_reg_read_board(const FrameThrowerCard *card, uint32_t slot, uint32_t reg_idx);
void     ft_dp_reg_write_board(FrameThrowerCard *card, uint32_t slot, uint32_t reg_idx,
                               uint32_t val, bool from_asq);
uint32_t ft_local_dev_read_asq(FrameThrowerCard *card, uint32_t slot,
                               uint32_t asq_addr, bool *out_is_slow);
void     ft_local_dev_write_asq(FrameThrowerCard *card, uint32_t slot,
                                uint32_t asq_addr, uint32_t val, bool *out_is_slow);

/* ft_dp_simd.c: Isolated x86-64-v3 AVX2 leaf TU + pure ISO C11 fallbacks */
bool     ft_dp_detect_avx2(void);
void     ft_dp_alu_merge_8planes_scalar(uint32_t dst_vram[FT_DP_PER_BOARD],
                                        const uint32_t src_planes[FT_DP_PER_BOARD],
                                        const uint32_t dst_operand[FT_DP_PER_BOARD],
                                        const uint32_t msk_planes[FT_DP_PER_BOARD],
                                        const uint32_t plane_pix_mask[FT_DP_PER_BOARD],
                                        uint32_t pix_mask, uint8_t alu8, bool overwrite_all);
void     ft_dp_alu_merge_8planes_avx2(uint32_t dst_vram[FT_DP_PER_BOARD],
                                      const uint32_t src_planes[FT_DP_PER_BOARD],
                                      const uint32_t dst_operand[FT_DP_PER_BOARD],
                                      const uint32_t msk_planes[FT_DP_PER_BOARD],
                                      const uint32_t plane_pix_mask[FT_DP_PER_BOARD],
                                      uint32_t pix_mask, uint8_t alu8, bool overwrite_all);
void     ft_dp_alu_merge_8planes(uint32_t dst_vram[FT_DP_PER_BOARD],
                                 const uint32_t src_planes[FT_DP_PER_BOARD],
                                 const uint32_t dst_operand[FT_DP_PER_BOARD],
                                 const uint32_t msk_planes[FT_DP_PER_BOARD],
                                 const uint32_t plane_pix_mask[FT_DP_PER_BOARD],
                                 uint32_t pix_mask, uint8_t alu8, bool overwrite_all,
                                 bool has_avx2);
void     ft_dp_funnel_shift_8planes_scalar(uint32_t out_planes[FT_DP_PER_BOARD],
                                           const uint32_t prev_planes[FT_DP_PER_BOARD],
                                           const uint32_t cur_planes[FT_DP_PER_BOARD],
                                           uint32_t rot_left6);
void     ft_dp_funnel_shift_8planes_avx2(uint32_t out_planes[FT_DP_PER_BOARD],
                                         const uint32_t prev_planes[FT_DP_PER_BOARD],
                                         const uint32_t cur_planes[FT_DP_PER_BOARD],
                                         uint32_t rot_left6);
void     ft_dp_funnel_shift_8planes(uint32_t out_planes[FT_DP_PER_BOARD],
                                    const uint32_t prev_planes[FT_DP_PER_BOARD],
                                    const uint32_t cur_planes[FT_DP_PER_BOARD],
                                    uint32_t rot_left6, bool has_avx2);
void     ft_dp_chunky_to_planar_word_scalar(const uint8_t chunky_px[32],
                                            uint32_t out_planes[FT_DP_PER_BOARD]);
void     ft_dp_chunky_to_planar_word_avx2(const uint8_t chunky_px[32],
                                          uint32_t out_planes[FT_DP_PER_BOARD]);
void     ft_dp_chunky_to_planar_word(const uint8_t chunky_px[32],
                                     uint32_t out_planes[FT_DP_PER_BOARD], bool has_avx2);
void     ft_dp_planar_to_chunky_word_scalar(const uint32_t planes[FT_DP_PER_BOARD],
                                            uint8_t out_chunky_px[32]);
void     ft_dp_planar_to_chunky_word_avx2(const uint32_t planes[FT_DP_PER_BOARD],
                                          uint8_t out_chunky_px[32]);
void     ft_dp_planar_to_chunky_word(const uint32_t planes[FT_DP_PER_BOARD],
                                     uint8_t out_chunky_px[32], bool has_avx2);
bool     ft_dp_vram_convert_page(uint8_t page_4k[FT_PAGE_BYTES], bool to_planar, bool has_avx2);

/* Fused AVX2 scanline renderers (baseline-safe dispatch wrappers in ft_dp_simd.c) */
bool     ft_dp_scan_row_8b_fast(const uint8_t *v0, bool is_planar,
                                const uint32_t lut8[256],
                                uint32_t row_px, uint32_t pan_x,
                                uint32_t w, uint32_t *dst_row, bool has_avx2);
bool     ft_dp_scan_row_4b_fast(const uint8_t *vr, const uint8_t *vg,
                                const uint8_t *vb, const uint8_t *va,
                                bool r_planar, bool g_planar,
                                bool b_planar, bool a_planar,
                                const uint32_t lut_r[256], const uint32_t lut_g[256],
                                const uint32_t lut_b[256], bool linear_rgb,
                                uint32_t ovl_mode, uint8_t ovl_mask,
                                const uint32_t ovl_argb[4],
                                uint32_t row_px, uint32_t pan_x,
                                uint32_t w, uint32_t *dst_row, bool has_avx2);
bool     ft_dp_scan_row_1b_folded_fast(const uint8_t *v0, bool is_planar,
                                       const uint32_t lut_r[256], const uint32_t lut_g[256],
                                       const uint32_t lut_b[256], bool linear_rgb,
                                       uint32_t row_px, uint32_t pan_x,
                                       uint32_t w, uint32_t *dst_row, bool has_avx2);

/* ft_hle.c: 41-opcode *MAIN-QUEUE* Command-Queue HLE */
void     ft_hle_drain_main_queue(FrameThrowerCard *card);

/* ft_asq_lle.c: 56-bit ASQ LLE engine, ASIC, 8x DP, P3 & C disassembler */
void     ft_asq_reset_board(FrameThrowerCard *card, uint32_t slot, bool hard_reset);
bool     ft_asq_ensure_uop_cache(PhotonBoard *pb);
void     ft_asq_decode_dirty_uops(PhotonBoard *pb);
uint32_t ft_asq_step_cycles(FrameThrowerCard *card, uint32_t max_cycles);
uint32_t ft_asq_debug_step(FrameThrowerCard *card, int32_t slot_or_neg1_all, uint32_t steps);
void     ft_asq_fill_board_status(const FrameThrowerCard *card, uint32_t slot,
                                  FrameThrowerBoardStatus *out);
void     ft_asq_fill_board_regs(const FrameThrowerCard *card, uint32_t slot,
                                FrameThrowerBoardRegs *out);
size_t   ft_asq_disasm_words(uint32_t addr, uint32_t bank0, uint32_t bank1,
                             char *out_buf, size_t out_cap);

/* ft_asq_lle.c: Fast C leaf helpers exported for ft_asq_jit_x64.c */
void     ft_asq_jit_cas_write(FrameThrowerCard *card, PhotonBoard *pb,
                              uint32_t mem_addr, uint32_t bus_data,
                              uint32_t flags_sub, uint32_t dp_addr_byte);
void     ft_asq_jit_cas_read(FrameThrowerCard *card, PhotonBoard *pb,
                             uint32_t mem_dp, uint32_t mem_addr,
                             uint32_t dp_addr_byte, uint32_t u_dp_agen);
void     ft_asq_jit_umem_dp_misc(FrameThrowerCard *card, PhotonBoard *pb,
                                 uint32_t mem_dp, uint32_t mem_addr,
                                 uint32_t dp_addr_byte, uint32_t bus_data);
void     ft_asq_jit_pix_path_pipe(FrameThrowerCard *card, PhotonBoard *pb,
                                  uint32_t pp7, uint32_t pipe_ctl,
                                  uint32_t no_preempt);
void     ft_asq_jit_diff_draw_inc(PhotonBoard *pb, uint32_t old_sign);
void     ft_asq_jit_alt_ad_write(FrameThrowerCard *card, PhotonBoard *pb,
                                 uint32_t reg5, uint32_t val);
uint32_t ft_asq_jit_ad_read(const PhotonBoard *pb, uint32_t reg5);
uint32_t ft_asq_jit_local_write(FrameThrowerCard *card, PhotonBoard *pb,
                                uint32_t exec_addr, uint32_t ipu_ad_val,
                                uint32_t st_data);
void     ft_asq_jit_local_read(FrameThrowerCard *card, PhotonBoard *pb,
                               uint32_t exec_addr, uint32_t ipu_ad_val);
uint32_t ft_asq_jit_fpu_coint(const PhotonBoard *pb);
uint32_t ft_asq_jit_ipu_align(PhotonAsq *asq, uint32_t op24, uint32_t *out_cond);
uint32_t ft_asq_jit_ipu_pexch(PhotonAsq *asq, uint32_t ra, uint32_t f2, uint32_t rb);
uint32_t ft_asq_jit_ipu_dyn_field(PhotonAsq *asq, uint32_t op24);
void     ft_asq_jit_ipu_swpsr(PhotonAsq *asq, uint32_t ra, uint32_t rb);
void     ft_asq_jit_ipu_ldpsrad(PhotonAsq *asq, uint32_t ra, uint32_t rb);
uint32_t ft_asq_jit_idle_poll_check(PhotonBoard *pb, uint32_t exec_idx,
                                    uint32_t target_pc, uint32_t kind,
                                    uint32_t bank0, uint32_t bank1);
void     ft_asq_jit_read_pipe_advance(FrameThrowerCard *card, PhotonBoard *pb);
void     ft_asq_jit_ad_pipe_advance(FrameThrowerCard *card, PhotonBoard *pb);
void     ft_asq_jit_record_hazard(FrameThrowerCard *card, PhotonBoard *pb,
                                  uint32_t exec_addr, uint32_t kind, uint32_t detail);
void     ft_asq_jit_pop_pix_buf_slow(FrameThrowerCard *card, PhotonBoard *pb,
                                     uint32_t flags);
uint32_t ft_asq_jit_p3_recv_byte(FrameThrowerCard *card, PhotonBoard *pb);
bool     ft_asq_jit_step_one_c(FrameThrowerCard *card, PhotonBoard *pb);

/* ft_asq_jit_x64.c: Strict-W^X x86-64 ASQ superblock/trace JIT (+ portable fallback) */
FtAsqJit *ft_asq_jit_create(void);
void      ft_asq_jit_destroy(FtAsqJit *jit);
void      ft_asq_jit_invalidate_all(FrameThrowerCard *card);
bool      ft_asq_jit_sync_ucode(FrameThrowerCard *card);
uint32_t  ft_asq_jit_run_board(FrameThrowerCard *card, PhotonBoard *pb,
                               uint32_t max_steps, bool p3_break);
uint32_t  ft_asq_jit_run_p3_lockstep(FrameThrowerCard *card, uint32_t max_cycles);
void      ft_asq_jit_get_stats(const FrameThrowerCard *card,
                               uint64_t *out_jit_cycles,
                               uint32_t *out_blocks_compiled);
void      ft_asq_jit_set_avx512_mode(FrameThrowerCard *card, bool enable_avx512);
void      ft_asq_jit_get_caps(const FrameThrowerCard *card,
                              bool *out_avx512vl, bool *out_avx512vbmi2);

/* ft_avp.c: NTSC/PAL-AVP (slot 4), 601-AVP (slot 5), UNIVERSAL-AVP (slot 6)
 *           and Photon DVC Framegrabber (EXT2 + strip-mode VRAM DMA) */
#define FT_AVP_SLOT_NTSC             4U
#define FT_AVP_SLOT_601              5U
#define FT_AVP_SLOT_UNIVERSAL        6U
#define FT_MAX_LOCAL_SLOTS           8U

struct FtAvpUnit *ft_avp_create(uint8_t avp_mask, uint8_t video_pattern);
void              ft_avp_destroy(struct FtAvpUnit *avp);
void              ft_avp_reset(struct FtAvpUnit *avp);
bool              ft_avp_slot_present(const FrameThrowerCard *card, uint32_t slot);
bool              ft_avp_dev_read_word(FrameThrowerCard *card, uint32_t slot,
                                       uint32_t dev_w, uint32_t *out, bool is_peek);
bool              ft_avp_dev_write_word(FrameThrowerCard *card, uint32_t slot,
                                        uint32_t dev_w, uint32_t val);
void              ft_avp_global_write_word(FrameThrowerCard *card, uint32_t dev_w,
                                           uint32_t val);
void              ft_avp_tick_scanline(FrameThrowerCard *card, uint32_t active_lines,
                                       bool interlaced);
bool              ft_avp_set_video_frame(struct FtAvpUnit *avp, const uint32_t *rgba,
                                         uint32_t width, uint32_t height,
                                         uint32_t frame_seq);
size_t            ft_avp_save_tlv(const struct FtAvpUnit *avp, uint8_t *dst, size_t dst_cap);
bool              ft_avp_validate_tlv(const uint8_t *src, size_t len);
IvoryStatus       ft_avp_load_tlv(FrameThrowerCard *card, const uint8_t *src, size_t len);
void              ft_avp_get_telemetry(const struct FtAvpUnit *avp,
                                       uint8_t *out_mask, uint8_t *out_pattern,
                                       uint32_t *out_field_id, uint32_t *out_scanline_y,
                                       uint32_t *out_frame_seq,
                                       uint32_t *out_host_w, uint32_t *out_host_h);

/* ft_asq_arm64.S / ft_asq_lle.c / ft_fpu_34082.c: ARMv8.0-A AOT hot loops */
typedef struct FtFpuArm64Ctx {
    uint32_t *reg_hi;      /* +0  */
    uint32_t *scratchpad;  /* +8  */
    uint64_t *bulk_dirty;  /* +16 */
    void     *uop_cache;   /* +24 (FpuMicroOp *) */
    uint64_t  norm_mask;   /* +32 */
    uint32_t  pc;          /* +40 */
    uint32_t  spent;       /* +44 */
    uint32_t  cycles;      /* +48 */
    uint32_t  st_arith;    /* +52 */
    uint32_t  st_lazy_u32; /* +56 */
    uint32_t  st_lazy;     /* +60 */
} FtFpuArm64Ctx;

#if (defined(__aarch64__) || defined(_M_ARM64)) && !defined(IVORY_FORCE_PORTABLE)
uint32_t ft_asq_step_burst_arm64(FrameThrowerCard *card, PhotonBoard *pb,
                                 PhotonAsq *asq, FtMicroOp *uop_cache,
                                 uint32_t max_steps, uint32_t flags);
uint32_t ft_asq_arm64_step_slow(FrameThrowerCard *card, PhotonBoard *pb,
                                uint32_t flags);
void     ft_fpu_run_arm64(FtFpuArm64Ctx *ctx);
#endif

/* Test-only execution mode toggles (declared extern in test_framethrower_asq.c) */
void      ft_asq_test_set_exec_flags(MerlinBoard *board,
                                     bool disable_jit, bool disable_lockstep);
void      ft_asq_test_set_jit_avx512(MerlinBoard *board, bool enable_avx512);
void      ft_asq_test_get_jit_caps(const MerlinBoard *board,
                                   bool *out_avx512vl, bool *out_avx512vbmi2);
void      ft_asq_test_get_jit_stats(const MerlinBoard *board,
                                    uint64_t *out_jit_cycles,
                                    uint64_t *out_lockstep_cycles,
                                    uint32_t *out_blocks_compiled);

#ifdef __cplusplus
}
#endif

#endif /* !defined(__ASSEMBLER__) */

#endif /* IVORY_FT_INTERNAL_H */
