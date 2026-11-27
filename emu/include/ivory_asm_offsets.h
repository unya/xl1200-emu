/*
 * ivory_asm_offsets.h — Shared C / x86-64 Assembly Struct Offsets & Loop Context
 *
 * Included by both cpu.c (with C11 _Static_assert offsetof verification across
 * Linux LP64 and Windows LLP64) and cpu_zen4_loop.S (under __ASSEMBLER__).
 *
 * Clean-room header derived strictly from emu/include/{ivory_hw.h,ivory_emu.h}.
 */

#ifndef IVORY_ASM_OFFSETS_H
#define IVORY_ASM_OFFSETS_H

/* IvoryAsmLoopCtx byte offsets */
#define CTX_OFF_CPU            0
#define CTX_OFF_IP             8
#define CTX_OFF_DPAGE          16
#define CTX_OFF_SLOTS_BASE     24
#define CTX_OFF_IRQ_ACTIVE_PTR 32
#define CTX_OFF_REM_BUDGET     40
#define CTX_OFF_EXECUTED       48
#define CTX_OFF_PAGE_BASE_VMA  56
#define CTX_OFF_EXIT_STATUS    60
#define CTX_OFF_PRE_INSN_SP    64
#define CTX_OFF_EXIT_REASON    72
#define CTX_SIZE               104

/* IvoryAsmLoopCtx.exit_reason codes */
#define ASM_EXIT_BUDGET        0
#define ASM_EXIT_PAGE          1
#define ASM_EXIT_BRANCH_OUT    2
#define ASM_EXIT_TRAMP         3

/* ivory_cpu_slow_trampoline() return codes */
#define ASM_TRAMP_CONTINUE     0
#define ASM_TRAMP_EXIT         1

/* IvoryCpu byte offsets */
#define CPU_OFF_PC             0
#define CPU_OFF_D_PC           8
#define CPU_OFF_CONT           16
#define CPU_OFF_FP             24
#define CPU_OFF_LP             32
#define CPU_OFF_SP             40
#define CPU_OFF_MACRO_SP       48
#define CPU_OFF_CR             96
#define CPU_OFF_PREEMPT_REG    120
#define CPU_OFF_CUR_INSTR      176
#define CPU_OFF_SCRATCHPAD     208
#define CPU_OFF_STACK_CACHE    720
#define CPU_OFF_SC_LOWER       1744
#define CPU_OFF_SC_OVERFLOW    1748
#define CPU_OFF_CYCLE_COUNT    1752
#define CPU_OFF_INSTR_COUNT    1760
#define CPU_OFF_HALTED         1768
#define CPU_OFF_LAST_STATUS    1772
#define CPU_OFF_MEM            2040

/* IvoryDecodedSlot & IvoryDecodedPage byte offsets */
#define SLOT_OFF_HANDLER_ID    0
#define SLOT_OFF_STRIDE        2
#define SLOT_OFF_AUX           3
#define SLOT_OFF_IMM           4
#define SLOT_SIZE              8

#define DPAGE_OFF_RAW_PAGE     0
#define DPAGE_OFF_SLOTS        24

/* IvoryMem & MerlinBoard byte offsets */
#define MEM_OFF_BOARD          25152
#define MEM_OFF_MAP_EPOCH      25188
#define BOARD_OFF_DMA_PENDING  270064
#define BOARD_OFF_IRQ_CACHED   270068

/* Architectural 40-bit tagged word constants (CDR=IVORY_CDR_NEXT=0) */
#define ASM_WORD_NIL           0x00000014F8041200
#define ASM_WORD_T             0x00000018F8041208
#define ASM_TAG_FIXNUM_HI      0x0000000800000000
#define ASM_TAG_LOCATIVE_HI    0x0000001900000000
#define ASM_WORD_MASK          0x000000FFFFFFFFFF

#define ASM_DTP_FIXNUM         8   /* 010 */
#define ASM_DTP_LIST_INSTANCE  17  /* 021 */
#define ASM_DTP_NIL            20  /* 024 */
#define ASM_DTP_LIST           21  /* 025 */
#define ASM_DTP_EVEN_PC        38  /* 046 */

#define ASM_HANDLER_FW_PUSH_CONST 256
#define ASM_HANDLER_PAGE_EXIT     270
#define ASM_HANDLER_TABLE_SIZE    512

#if !defined(__ASSEMBLER__)

#include "ivory_emu.h"
#include <stddef.h>
#include <stdint.h>

typedef struct IvoryAsmLoopCtx {
    IvoryCpu               *cpu;
    const IvoryDecodedSlot *ip;
    const IvoryDecodedPage *dpage;
    const IvoryDecodedSlot *slots_base;
    const uint32_t         *irq_active_ptr;
    uint64_t                rem_budget;
    uint64_t                executed;
    uint32_t                page_base_vma;
    int32_t                 exit_status;
    uint64_t                pre_insn_sp;
    uint32_t                exit_reason;
    uint32_t                _pad;
    /* C-only driver state (not read by cpu_zen4_loop.S) */
    uint64_t                flushed_us;
    uint64_t                horizon_target_us;
    uint32_t                cur_set;
    uint32_t                cur_ppn_tag;
} IvoryAsmLoopCtx;

/* Compile-time LP64 & LLP64 layout guards */
_Static_assert(sizeof(IvoryAsmLoopCtx) == CTX_SIZE, "IvoryAsmLoopCtx size mismatch");
_Static_assert(offsetof(IvoryAsmLoopCtx, cpu)            == CTX_OFF_CPU, "ctx.cpu offset");
_Static_assert(offsetof(IvoryAsmLoopCtx, ip)             == CTX_OFF_IP, "ctx.ip offset");
_Static_assert(offsetof(IvoryAsmLoopCtx, dpage)          == CTX_OFF_DPAGE, "ctx.dpage offset");
_Static_assert(offsetof(IvoryAsmLoopCtx, slots_base)     == CTX_OFF_SLOTS_BASE, "ctx.slots_base offset");
_Static_assert(offsetof(IvoryAsmLoopCtx, irq_active_ptr) == CTX_OFF_IRQ_ACTIVE_PTR, "ctx.irq_active_ptr offset");
_Static_assert(offsetof(IvoryAsmLoopCtx, rem_budget)     == CTX_OFF_REM_BUDGET, "ctx.rem_budget offset");
_Static_assert(offsetof(IvoryAsmLoopCtx, executed)       == CTX_OFF_EXECUTED, "ctx.executed offset");
_Static_assert(offsetof(IvoryAsmLoopCtx, page_base_vma)  == CTX_OFF_PAGE_BASE_VMA, "ctx.page_base_vma offset");
_Static_assert(offsetof(IvoryAsmLoopCtx, exit_status)    == CTX_OFF_EXIT_STATUS, "ctx.exit_status offset");
_Static_assert(offsetof(IvoryAsmLoopCtx, pre_insn_sp)    == CTX_OFF_PRE_INSN_SP, "ctx.pre_insn_sp offset");
_Static_assert(offsetof(IvoryAsmLoopCtx, exit_reason)    == CTX_OFF_EXIT_REASON, "ctx.exit_reason offset");

_Static_assert(offsetof(IvoryCpu, pc)                         == CPU_OFF_PC, "cpu.pc offset");
_Static_assert(offsetof(IvoryCpu, d_pc)                       == CPU_OFF_D_PC, "cpu.d_pc offset");
_Static_assert(offsetof(IvoryCpu, continuation)               == CPU_OFF_CONT, "cpu.continuation offset");
_Static_assert(offsetof(IvoryCpu, fp)                         == CPU_OFF_FP, "cpu.fp offset");
_Static_assert(offsetof(IvoryCpu, lp)                         == CPU_OFF_LP, "cpu.lp offset");
_Static_assert(offsetof(IvoryCpu, sp)                         == CPU_OFF_SP, "cpu.sp offset");
_Static_assert(offsetof(IvoryCpu, macro_sp)                   == CPU_OFF_MACRO_SP, "cpu.macro_sp offset");
_Static_assert(offsetof(IvoryCpu, cr)                         == CPU_OFF_CR, "cpu.cr offset");
_Static_assert(offsetof(IvoryCpu, preempt_reg)                == CPU_OFF_PREEMPT_REG, "cpu.preempt_reg offset");
_Static_assert(offsetof(IvoryCpu, current_instruction)        == CPU_OFF_CUR_INSTR, "cpu.current_instruction offset");
_Static_assert(offsetof(IvoryCpu, scratchpad)                 == CPU_OFF_SCRATCHPAD, "cpu.scratchpad offset");
_Static_assert(offsetof(IvoryCpu, stack_cache)                == CPU_OFF_STACK_CACHE, "cpu.stack_cache offset");
_Static_assert(offsetof(IvoryCpu, stack_cache_lower_bound)    == CPU_OFF_SC_LOWER, "cpu.sc_lower offset");
_Static_assert(offsetof(IvoryCpu, stack_cache_overflow_limit) == CPU_OFF_SC_OVERFLOW, "cpu.sc_overflow offset");
_Static_assert(offsetof(IvoryCpu, cycle_count)                == CPU_OFF_CYCLE_COUNT, "cpu.cycle_count offset");
_Static_assert(offsetof(IvoryCpu, instr_count)                == CPU_OFF_INSTR_COUNT, "cpu.instr_count offset");
_Static_assert(offsetof(IvoryCpu, halted)                     == CPU_OFF_HALTED, "cpu.halted offset");
_Static_assert(offsetof(IvoryCpu, last_status)                == CPU_OFF_LAST_STATUS, "cpu.last_status offset");
_Static_assert(offsetof(IvoryCpu, mem)                        == CPU_OFF_MEM, "cpu.mem offset");

_Static_assert(sizeof(IvoryDecodedSlot) == SLOT_SIZE, "IvoryDecodedSlot size");
_Static_assert(offsetof(IvoryDecodedSlot, handler_id) == SLOT_OFF_HANDLER_ID, "slot.handler_id offset");
_Static_assert(offsetof(IvoryDecodedSlot, stride)     == SLOT_OFF_STRIDE, "slot.stride offset");
_Static_assert(offsetof(IvoryDecodedSlot, aux)        == SLOT_OFF_AUX, "slot.aux offset");
_Static_assert(offsetof(IvoryDecodedSlot, imm)        == SLOT_OFF_IMM, "slot.imm offset");
_Static_assert(offsetof(IvoryDecodedPage, raw_page)   == DPAGE_OFF_RAW_PAGE, "dpage.raw_page offset");
_Static_assert(offsetof(IvoryDecodedPage, raw_slots) + sizeof(IvoryDecodedSlot) == DPAGE_OFF_SLOTS,
               "DPAGE_SLOTS offset");

_Static_assert(offsetof(IvoryMem, board)              == MEM_OFF_BOARD, "mem.board offset");
_Static_assert(offsetof(IvoryMem, map_epoch)          == MEM_OFF_MAP_EPOCH, "mem.map_epoch offset");
_Static_assert(offsetof(MerlinBoard, dma_service_pending) == BOARD_OFF_DMA_PENDING, "board.dma_pending offset");
_Static_assert(offsetof(MerlinBoard, irq_active_cached)   == BOARD_OFF_IRQ_CACHED, "board.irq_cached offset");

_Static_assert(DTP_FIXNUM == ASM_DTP_FIXNUM, "DTP_FIXNUM");
_Static_assert(DTP_LIST_INSTANCE == ASM_DTP_LIST_INSTANCE, "DTP_LIST_INSTANCE");
_Static_assert(DTP_NIL == ASM_DTP_NIL, "DTP_NIL");
_Static_assert(DTP_LIST == ASM_DTP_LIST, "DTP_LIST");
_Static_assert(DTP_EVEN_PC == ASM_DTP_EVEN_PC, "DTP_EVEN_PC");
_Static_assert(HANDLER_FW_PUSH_CONST == ASM_HANDLER_FW_PUSH_CONST, "HANDLER_FW_PUSH_CONST");
_Static_assert(HANDLER_PAGE_EXIT == ASM_HANDLER_PAGE_EXIT, "HANDLER_PAGE_EXIT");
_Static_assert(HANDLER_TABLE_SIZE == ASM_HANDLER_TABLE_SIZE, "HANDLER_TABLE_SIZE");

#if defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE)
IvoryStatus ivory_cpu_run_zen4_asm(IvoryAsmLoopCtx *ctx);
int         ivory_cpu_slow_trampoline(IvoryAsmLoopCtx *ctx, uint32_t slot_idx);
#endif

#endif /* !__ASSEMBLER__ */
#endif /* IVORY_ASM_OFFSETS_H */
