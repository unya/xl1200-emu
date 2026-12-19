/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_asm_offsets.h — Shared C / Assembly Struct Offsets & Loop Context
 *
 * Included by cpu.c (with C11 _Static_assert offsetof verification across
 * Linux LP64, Windows LLP64, Android/ARM64 ELF, and Apple Silicon Mach-O),
 * cpu_zen4_loop.S, and cpu_arm64_loop.S (under __ASSEMBLER__).
 *
 * From-scratch header derived from emu/include/{ivory_hw.h,ivory_emu.h}.
 */

#ifndef IVORY_ASM_OFFSETS_H
#define IVORY_ASM_OFFSETS_H

/* IvoryAsmL0Page 512-entry decoded-page cache entry (16 bytes, 8 KiB total) */
#define ASM_L0_PAGES_COUNT     512
#define ASM_L0_PAGES_MASK      511
#define ASM_L0_ENTRY_OFF_VPN   0
#define ASM_L0_ENTRY_OFF_GEN   4
#define ASM_L0_ENTRY_OFF_DPAGE 8
#define ASM_L0_ENTRY_SIZE      16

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
#define CTX_OFF_L0_GEN         76
#define CTX_OFF_FLUSHED_US     80
#define CTX_OFF_HORIZON_US     88
#define CTX_OFF_CUR_SET        96
#define CTX_OFF_CUR_PPN_TAG    100
#define CTX_OFF_L0_PAGES       104
#define CTX_SIZE               112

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
#define CPU_OFF_BAR0           64
#define CPU_OFF_CR             96
#define CPU_OFF_ALU_CTRL       100
#define CPU_OFF_EPH_OLDSPACE   104
#define CPU_OFF_ZONE_OLDSPACE  108
#define CPU_OFF_PREEMPT_REG    120
#define CPU_OFF_US_CLOCK       152
#define CPU_OFF_EXTENSION_REG  156
#define CPU_OFF_MEMORY_DATA    168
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
#define CPU_OFF_EXTERNAL_CLOCK 2052

/* IvoryDecodedSlot & IvoryDecodedPage byte offsets */
#define SLOT_OFF_HANDLER_ID    0
#define SLOT_OFF_STRIDE        2
#define SLOT_OFF_AUX           3
#define SLOT_OFF_IMM           4
#define SLOT_SIZE              8

#define DPAGE_OFF_RAW_PAGE     0
#define DPAGE_OFF_SLOTS        24

/* IvoryMem, IvoryMapCacheEntry, IvoryMemBank, IvoryDcache & MerlinBoard offsets */
#define MEM_OFF_RAM            0
#define MEM_OFF_RAM_WORDS      8
#define MEM_OFF_VRAM           16
#define MEM_OFF_VRAM_WORDS     24
#define MEM_OFF_BOOT_PROM      32
#define MEM_OFF_BOOT_PROM_WORDS 40
#define MEM_OFF_IO_SRAM        560
#define MEM_OFF_MAP_CACHE      576
#define MEM_OFF_BOARD          25152
#define MEM_OFF_RAM_DIRTY_BM   25160
#define MEM_OFF_RAM_DIRTY_WORDS 25168
#define MEM_OFF_MAP_EPOCH      25188
#define MEM_OFF_NUM_WATCHPOINTS 25224
#define MEM_OFF_DCACHE         25264
#define MEM_OFF_BANKS          25272

#define MC_OFF_VPN             0
#define MC_OFF_PPN             4
#define MC_OFF_EPH_REF         8
#define MC_OFF_CACHE_INHIBIT   9
#define MC_OFF_MODIFIED        10
#define MC_OFF_WRITE_PROTECT   11
#define MC_OFF_TRANSPORT_TRAP  12
#define MC_OFF_VALID           13
#define MC_OFF_USED_FOR_ICACHE 14
#define MC_OFF_HOST_PAGE       16
#define MC_ENTRY_SIZE          24

#define BANK_OFF_BASE_PMA      0
#define BANK_OFF_WORD_COUNT    4
#define BANK_OFF_WORDS         8
#define BANK_OFF_DIRTY_BM      16
#define BANK_OFF_DIRTY_WORDS   24
#define BANK_SIZE              32

#define DCACHE_OFF_PPN_TAGS    0
#define DCACHE_SETS_MASK       511
#define DCACHE_TT_FLAG         0x02000000

#define BOARD_OFF_DMA_PENDING  270064
#define BOARD_OFF_IRQ_CACHED   270068

/* Architectural 40-bit tagged word constants (CDR=IVORY_CDR_NEXT=0) */
#define ASM_WORD_NIL           0x00000014F8041200
#define ASM_WORD_T             0x00000018F8041208
#define ASM_TAG_FIXNUM_HI      0x0000000800000000
#define ASM_TAG_LIST_HI        0x0000001500000000
#define ASM_TAG_LOCATIVE_HI    0x0000001900000000
#define ASM_TAG_PHYS_HI        0x0000002000000000
#define ASM_TAG_CHAR_HI        0x0000002300000000
#define ASM_TAG_EVEN_PC_HI     0x0000002600000000
#define ASM_TAG_ODD_PC_HI      0x0000002700000000
#define ASM_WORD_MASK          0x000000FFFFFFFFFF
#define ASM_WORD_NO_CDR_MASK   0x0000003FFFFFFFFF
#define ASM_CDR_JUMP_HI        0x000000C000000000
#define ASM_POINTER_DTP_MASK   0x0000FFD4FFFFF8F7

#define ASM_DTP_HEADER_I       3   /* 003 */
#define ASM_DTP_FIXNUM         8   /* 010 */
#define ASM_DTP_DOUBLE_FLOAT   11  /* 013 */
#define ASM_DTP_SPARE_NUMBER   15  /* 017 */
#define ASM_DTP_INSTANCE       16  /* 020 */
#define ASM_DTP_LIST_INSTANCE  17  /* 021 */
#define ASM_DTP_NIL            20  /* 024 */
#define ASM_DTP_LIST           21  /* 025 */
#define ASM_DTP_ARRAY          22  /* 026 */
#define ASM_DTP_STRING         23  /* 027 */
#define ASM_DTP_SYMBOL         24  /* 030 */
#define ASM_DTP_LOCATIVE       25  /* 031 */
#define ASM_DTP_LEXICAL_CLOS   26  /* 032 */
#define ASM_DTP_COMPILED_FN    28  /* 034 */
#define ASM_DTP_GENERIC_FN     29  /* 035 */
#define ASM_DTP_PHYS_ADDR      32  /* 040 */
#define ASM_DTP_CHARACTER      35  /* 043 */
#define ASM_DTP_LOGIC_VAR      36  /* 044 */
#define ASM_DTP_GC_FORWARD     37  /* 045 */
#define ASM_DTP_EVEN_PC        38  /* 046 */
#define ASM_DTP_ODD_PC         39  /* 047 */

#define ASM_GENERIC_DISPATCH_VMA 0xF8040A4C
#define ASM_MESSAGE_DISPATCH_VMA 0xF8040A4E

#define ASM_COPROC_CLOCK_REG   514 /* 01002 */
#define ASM_REG_TOS            512 /* 01000 */
#define ASM_REG_EVENT_COUNT    513 /* 01001 */
#define ASM_REG_PHT_BASE       519 /* 01007 */
#define ASM_REG_PHT_MASK       520 /* 01010 */
#define ASM_REG_CONSTANT_NIL   544 /* 01040 */
#define ASM_REG_CONSTANT_T     545 /* 01041 */

#define ASM_HANDLER_FW_PUSH_CONST     256
#define ASM_HANDLER_FW_PUSH_EVCP      257
#define ASM_HANDLER_FW_CALL_EVEN      258
#define ASM_HANDLER_FW_CALL_ODD       259
#define ASM_HANDLER_FW_CALL_IND       260
#define ASM_HANDLER_FW_CALL_EVEN_PREF 262
#define ASM_HANDLER_FW_CALL_ODD_PREF  263
#define ASM_HANDLER_FW_CALL_IND_PREF  264
#define ASM_HANDLER_PAGE_EXIT         270
#define ASM_HANDLER_TRAP_FETCH_TT     271
#define ASM_HANDLER_PUSH_FP           272
#define ASM_HANDLER_PUSH_LP           273
#define ASM_HANDLER_PUSH_SP_IDX       274
#define ASM_HANDLER_PUSH_IMM          275
#define ASM_HANDLER_PUSH_SP_POP       276
#define ASM_HANDLER_POP_FP            277
#define ASM_HANDLER_POP_LP            278
#define ASM_HANDLER_POP_SP_IDX        279
#define ASM_HANDLER_MOVEM_FP          280
#define ASM_HANDLER_MOVEM_LP          281
#define ASM_HANDLER_MOVEM_SP_IDX      282
#define ASM_HANDLER_SUPER_START       283
#define ASM_HANDLER_SUPER_PUSH_FP_PUSH_FP     283
#define ASM_HANDLER_SUPER_PUSH_FP_LDB         284
#define ASM_HANDLER_SUPER_PUSH_FP_PTR_PLUS    285
#define ASM_HANDLER_SUPER_PUSH_FP_TYPE_MEMBER 286
#define ASM_HANDLER_SUPER_PUSH_FP_BR_FALSE    287
#define ASM_HANDLER_SUPER_PUSH_FP_SET_TAG     288
#define ASM_HANDLER_SUPER_TYPE_MEMBER_BR_FALSE 289
#define ASM_HANDLER_SUPER_EQ_BR_FALSE         290
#define ASM_HANDLER_SUPER_LESSP_BR_FALSE      291
#define ASM_HANDLER_SUPER_LESSP_BR_TRUE       292
#define ASM_HANDLER_SUPER_EQ_NP_BR_TRUE_XPOP  293
#define ASM_HANDLER_SUPER_ZEROP_BR_FALSE      294
#define ASM_HANDLER_SUPER_BLOCK1_WRITE_PAIR   295
#define ASM_HANDLER_SUPER_END         295
#define ASM_HANDLER_TABLE_SIZE        512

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
    uint32_t                l0_gen;
    /* Timer & page-switch context */
    uint64_t                flushed_us;
    uint64_t                horizon_target_us;
    uint32_t                cur_set;
    uint32_t                cur_ppn_tag;
    const IvoryAsmL0Page   *l0_pages;
} IvoryAsmLoopCtx;

/* Compile-time LP64 & LLP64 layout guards */
_Static_assert(IVORY_ASM_L0_PAGES_COUNT == ASM_L0_PAGES_COUNT, "ASM_L0_PAGES_COUNT mismatch");
_Static_assert(IVORY_ASM_L0_PAGES_MASK == ASM_L0_PAGES_MASK, "ASM_L0_PAGES_MASK mismatch");
_Static_assert(sizeof(IvoryAsmL0Page) == ASM_L0_ENTRY_SIZE, "IvoryAsmL0Page size mismatch");
_Static_assert(offsetof(IvoryAsmL0Page, vpn)   == ASM_L0_ENTRY_OFF_VPN, "l0.vpn offset");
_Static_assert(offsetof(IvoryAsmL0Page, gen)   == ASM_L0_ENTRY_OFF_GEN, "l0.gen offset");
_Static_assert(offsetof(IvoryAsmL0Page, dpage) == ASM_L0_ENTRY_OFF_DPAGE, "l0.dpage offset");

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
_Static_assert(offsetof(IvoryAsmLoopCtx, l0_gen)         == CTX_OFF_L0_GEN, "ctx.l0_gen offset");
_Static_assert(offsetof(IvoryAsmLoopCtx, flushed_us)     == CTX_OFF_FLUSHED_US, "ctx.flushed_us offset");
_Static_assert(offsetof(IvoryAsmLoopCtx, horizon_target_us) == CTX_OFF_HORIZON_US, "ctx.horizon_us offset");
_Static_assert(offsetof(IvoryAsmLoopCtx, cur_set)        == CTX_OFF_CUR_SET, "ctx.cur_set offset");
_Static_assert(offsetof(IvoryAsmLoopCtx, cur_ppn_tag)    == CTX_OFF_CUR_PPN_TAG, "ctx.cur_ppn_tag offset");
_Static_assert(offsetof(IvoryAsmLoopCtx, l0_pages)       == CTX_OFF_L0_PAGES, "ctx.l0_pages offset");

_Static_assert(offsetof(IvoryCpu, pc)                         == CPU_OFF_PC, "cpu.pc offset");
_Static_assert(offsetof(IvoryCpu, d_pc)                       == CPU_OFF_D_PC, "cpu.d_pc offset");
_Static_assert(offsetof(IvoryCpu, continuation)               == CPU_OFF_CONT, "cpu.continuation offset");
_Static_assert(offsetof(IvoryCpu, fp)                         == CPU_OFF_FP, "cpu.fp offset");
_Static_assert(offsetof(IvoryCpu, lp)                         == CPU_OFF_LP, "cpu.lp offset");
_Static_assert(offsetof(IvoryCpu, sp)                         == CPU_OFF_SP, "cpu.sp offset");
_Static_assert(offsetof(IvoryCpu, macro_sp)                   == CPU_OFF_MACRO_SP, "cpu.macro_sp offset");
_Static_assert(offsetof(IvoryCpu, bar)                        == CPU_OFF_BAR0, "cpu.bar offset");
_Static_assert(offsetof(IvoryCpu, cr)                         == CPU_OFF_CR, "cpu.cr offset");
_Static_assert(offsetof(IvoryCpu, alu_ctrl)                   == CPU_OFF_ALU_CTRL, "cpu.alu_ctrl offset");
_Static_assert(offsetof(IvoryCpu, ephemeral_oldspace)         == CPU_OFF_EPH_OLDSPACE, "cpu.ephemeral_oldspace offset");
_Static_assert(offsetof(IvoryCpu, zone_oldspace)              == CPU_OFF_ZONE_OLDSPACE, "cpu.zone_oldspace offset");
_Static_assert(offsetof(IvoryCpu, preempt_reg)                == CPU_OFF_PREEMPT_REG, "cpu.preempt_reg offset");
_Static_assert(offsetof(IvoryCpu, microsecond_clock)          == CPU_OFF_US_CLOCK, "cpu.us_clock offset");
_Static_assert(offsetof(IvoryCpu, extension_reg)              == CPU_OFF_EXTENSION_REG, "cpu.extension_reg offset");
_Static_assert(offsetof(IvoryCpu, memory_data)                == CPU_OFF_MEMORY_DATA, "cpu.memory_data offset");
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
_Static_assert(offsetof(IvoryCpu, external_clock)             == CPU_OFF_EXTERNAL_CLOCK, "cpu.external_clock offset");

_Static_assert(sizeof(IvoryDecodedSlot) == SLOT_SIZE, "IvoryDecodedSlot size");
_Static_assert(offsetof(IvoryDecodedSlot, handler_id) == SLOT_OFF_HANDLER_ID, "slot.handler_id offset");
_Static_assert(offsetof(IvoryDecodedSlot, stride)     == SLOT_OFF_STRIDE, "slot.stride offset");
_Static_assert(offsetof(IvoryDecodedSlot, aux)        == SLOT_OFF_AUX, "slot.aux offset");
_Static_assert(offsetof(IvoryDecodedSlot, imm)        == SLOT_OFF_IMM, "slot.imm offset");
_Static_assert(offsetof(IvoryDecodedPage, raw_page)   == DPAGE_OFF_RAW_PAGE, "dpage.raw_page offset");
_Static_assert(offsetof(IvoryDecodedPage, raw_slots) + sizeof(IvoryDecodedSlot) == DPAGE_OFF_SLOTS,
               "DPAGE_SLOTS offset");

_Static_assert(offsetof(IvoryMem, ram)                == MEM_OFF_RAM, "mem.ram offset");
_Static_assert(offsetof(IvoryMem, ram_words)          == MEM_OFF_RAM_WORDS, "mem.ram_words offset");
_Static_assert(offsetof(IvoryMem, vram)               == MEM_OFF_VRAM, "mem.vram offset");
_Static_assert(offsetof(IvoryMem, vram_words)         == MEM_OFF_VRAM_WORDS, "mem.vram_words offset");
_Static_assert(offsetof(IvoryMem, boot_prom)          == MEM_OFF_BOOT_PROM, "mem.boot_prom offset");
_Static_assert(offsetof(IvoryMem, boot_prom_words)    == MEM_OFF_BOOT_PROM_WORDS, "mem.boot_prom_words offset");
_Static_assert(offsetof(IvoryMem, io_sram)            == MEM_OFF_IO_SRAM, "mem.io_sram offset");
_Static_assert(offsetof(IvoryMem, map_cache)          == MEM_OFF_MAP_CACHE, "mem.map_cache offset");
_Static_assert(offsetof(IvoryMem, board)              == MEM_OFF_BOARD, "mem.board offset");
_Static_assert(offsetof(IvoryMem, ram_dirty_bitmap)   == MEM_OFF_RAM_DIRTY_BM, "mem.ram_dirty_bitmap offset");
_Static_assert(offsetof(IvoryMem, ram_dirty_words)    == MEM_OFF_RAM_DIRTY_WORDS, "mem.ram_dirty_words offset");
_Static_assert(offsetof(IvoryMem, map_epoch)          == MEM_OFF_MAP_EPOCH, "mem.map_epoch offset");
_Static_assert(offsetof(IvoryMem, num_watchpoints)    == MEM_OFF_NUM_WATCHPOINTS, "mem.num_watchpoints offset");
_Static_assert(offsetof(IvoryMem, dcache)             == MEM_OFF_DCACHE, "mem.dcache offset");
_Static_assert(offsetof(IvoryMem, banks)              == MEM_OFF_BANKS, "mem.banks offset");
_Static_assert(sizeof(IvoryMapCacheEntry)             == MC_ENTRY_SIZE, "mc entry size");
_Static_assert(offsetof(IvoryMapCacheEntry, vpn)      == MC_OFF_VPN, "mc.vpn offset");
_Static_assert(offsetof(IvoryMapCacheEntry, ppn)      == MC_OFF_PPN, "mc.ppn offset");
_Static_assert(offsetof(IvoryMapCacheEntry, ephemeral_ref) == MC_OFF_EPH_REF, "mc.eph_ref offset");
_Static_assert(offsetof(IvoryMapCacheEntry, cache_inhibit) == MC_OFF_CACHE_INHIBIT, "mc.cache_inhibit offset");
_Static_assert(offsetof(IvoryMapCacheEntry, modified) == MC_OFF_MODIFIED, "mc.modified offset");
_Static_assert(offsetof(IvoryMapCacheEntry, write_protect) == MC_OFF_WRITE_PROTECT, "mc.write_protect offset");
_Static_assert(offsetof(IvoryMapCacheEntry, transport_trap) == MC_OFF_TRANSPORT_TRAP, "mc.transport_trap offset");
_Static_assert(offsetof(IvoryMapCacheEntry, valid)    == MC_OFF_VALID, "mc.valid offset");
_Static_assert(offsetof(IvoryMapCacheEntry, used_for_icache) == MC_OFF_USED_FOR_ICACHE, "mc.used_for_icache offset");
_Static_assert(offsetof(IvoryMapCacheEntry, host_page) == MC_OFF_HOST_PAGE, "mc.host_page offset");
_Static_assert(sizeof(IvoryMemBank)                   == BANK_SIZE, "bank size");
_Static_assert(offsetof(IvoryMemBank, base_pma)       == BANK_OFF_BASE_PMA, "bank.base_pma offset");
_Static_assert(offsetof(IvoryMemBank, word_count)     == BANK_OFF_WORD_COUNT, "bank.word_count offset");
_Static_assert(offsetof(IvoryMemBank, words)          == BANK_OFF_WORDS, "bank.words offset");
_Static_assert(offsetof(IvoryMemBank, dirty_bitmap)   == BANK_OFF_DIRTY_BM, "bank.dirty_bitmap offset");
_Static_assert(offsetof(IvoryMemBank, dirty_bm_words) == BANK_OFF_DIRTY_WORDS, "bank.dirty_bm_words offset");
_Static_assert(offsetof(IvoryDcache, ppn_tags)        == DCACHE_OFF_PPN_TAGS, "dcache.ppn_tags offset");
_Static_assert(IVORY_DCACHE_SETS - 1U                 == DCACHE_SETS_MASK, "dcache sets mask");
_Static_assert(IVORY_DCACHE_TT_FLAG                   == DCACHE_TT_FLAG, "dcache tt flag");
_Static_assert(offsetof(MerlinBoard, dma_service_pending) == BOARD_OFF_DMA_PENDING, "board.dma_pending offset");
_Static_assert(offsetof(MerlinBoard, irq_active_cached)   == BOARD_OFF_IRQ_CACHED, "board.irq_cached offset");

_Static_assert(DTP_HEADER_I == ASM_DTP_HEADER_I, "DTP_HEADER_I");
_Static_assert(DTP_FIXNUM == ASM_DTP_FIXNUM, "DTP_FIXNUM");
_Static_assert(DTP_DOUBLE_FLOAT == ASM_DTP_DOUBLE_FLOAT, "DTP_DOUBLE_FLOAT");
_Static_assert(DTP_SPARE_NUMBER == ASM_DTP_SPARE_NUMBER, "DTP_SPARE_NUMBER");
_Static_assert(DTP_INSTANCE == ASM_DTP_INSTANCE, "DTP_INSTANCE");
_Static_assert(DTP_LIST_INSTANCE == ASM_DTP_LIST_INSTANCE, "DTP_LIST_INSTANCE");
_Static_assert(DTP_NIL == ASM_DTP_NIL, "DTP_NIL");
_Static_assert(DTP_LIST == ASM_DTP_LIST, "DTP_LIST");
_Static_assert(DTP_ARRAY == ASM_DTP_ARRAY, "DTP_ARRAY");
_Static_assert(DTP_STRING == ASM_DTP_STRING, "DTP_STRING");
_Static_assert(DTP_SYMBOL == ASM_DTP_SYMBOL, "DTP_SYMBOL");
_Static_assert(DTP_LOCATIVE == ASM_DTP_LOCATIVE, "DTP_LOCATIVE");
_Static_assert(DTP_LEXICAL_CLOSURE == ASM_DTP_LEXICAL_CLOS, "DTP_LEXICAL_CLOSURE");
_Static_assert(DTP_COMPILED_FUNCTION == ASM_DTP_COMPILED_FN, "DTP_COMPILED_FUNCTION");
_Static_assert(DTP_GENERIC_FUNCTION == ASM_DTP_GENERIC_FN, "DTP_GENERIC_FUNCTION");
_Static_assert((IVORY_TRAP_VECTOR_BASE_VMA + IVORY_TRAP_GENERIC_DISPATCH) == ASM_GENERIC_DISPATCH_VMA,
               "ASM_GENERIC_DISPATCH_VMA");
_Static_assert((IVORY_TRAP_VECTOR_BASE_VMA + IVORY_TRAP_MESSAGE_DISPATCH) == ASM_MESSAGE_DISPATCH_VMA,
               "ASM_MESSAGE_DISPATCH_VMA");
_Static_assert(DTP_PHYSICAL_ADDRESS == ASM_DTP_PHYS_ADDR, "DTP_PHYSICAL_ADDRESS");
_Static_assert(DTP_CHARACTER == ASM_DTP_CHARACTER, "DTP_CHARACTER");
_Static_assert(DTP_LOGIC_VARIABLE == ASM_DTP_LOGIC_VAR, "DTP_LOGIC_VARIABLE");
_Static_assert(DTP_GC_FORWARD == ASM_DTP_GC_FORWARD, "DTP_GC_FORWARD");
_Static_assert(DTP_EVEN_PC == ASM_DTP_EVEN_PC, "DTP_EVEN_PC");
_Static_assert(DTP_ODD_PC == ASM_DTP_ODD_PC, "DTP_ODD_PC");
_Static_assert(IVORY_REG_TOS == ASM_REG_TOS, "IVORY_REG_TOS");
_Static_assert(IVORY_REG_EVENT_COUNT == ASM_REG_EVENT_COUNT, "IVORY_REG_EVENT_COUNT");
_Static_assert(IVORY_REG_PHT_BASE == ASM_REG_PHT_BASE, "IVORY_REG_PHT_BASE");
_Static_assert(IVORY_REG_PHT_MASK == ASM_REG_PHT_MASK, "IVORY_REG_PHT_MASK");
_Static_assert(IVORY_REG_CONSTANT_NIL == ASM_REG_CONSTANT_NIL, "IVORY_REG_CONSTANT_NIL");
_Static_assert(IVORY_REG_CONSTANT_T == ASM_REG_CONSTANT_T, "IVORY_REG_CONSTANT_T");
_Static_assert(HANDLER_FW_PUSH_CONST == ASM_HANDLER_FW_PUSH_CONST, "HANDLER_FW_PUSH_CONST");
_Static_assert(HANDLER_FW_PUSH_EVCP == ASM_HANDLER_FW_PUSH_EVCP, "HANDLER_FW_PUSH_EVCP");
_Static_assert(HANDLER_FW_CALL_COMPILED_EVEN == ASM_HANDLER_FW_CALL_EVEN, "HANDLER_FW_CALL_EVEN");
_Static_assert(HANDLER_FW_CALL_COMPILED_ODD == ASM_HANDLER_FW_CALL_ODD, "HANDLER_FW_CALL_ODD");
_Static_assert(HANDLER_FW_CALL_INDIRECT == ASM_HANDLER_FW_CALL_IND, "HANDLER_FW_CALL_IND");
_Static_assert(HANDLER_FW_CALL_COMPILED_EVEN_PREFETCH == ASM_HANDLER_FW_CALL_EVEN_PREF, "HANDLER_FW_CALL_EVEN_PREF");
_Static_assert(HANDLER_FW_CALL_COMPILED_ODD_PREFETCH == ASM_HANDLER_FW_CALL_ODD_PREF, "HANDLER_FW_CALL_ODD_PREF");
_Static_assert(HANDLER_FW_CALL_INDIRECT_PREFETCH == ASM_HANDLER_FW_CALL_IND_PREF, "HANDLER_FW_CALL_IND_PREF");
_Static_assert(HANDLER_PAGE_EXIT == ASM_HANDLER_PAGE_EXIT, "HANDLER_PAGE_EXIT");
_Static_assert(HANDLER_TRAP_FETCH_TRANSPORT == ASM_HANDLER_TRAP_FETCH_TT, "HANDLER_TRAP_FETCH_TRANSPORT");
_Static_assert(HANDLER_PUSH_FP == ASM_HANDLER_PUSH_FP, "HANDLER_PUSH_FP");
_Static_assert(HANDLER_PUSH_LP == ASM_HANDLER_PUSH_LP, "HANDLER_PUSH_LP");
_Static_assert(HANDLER_PUSH_SP_IDX == ASM_HANDLER_PUSH_SP_IDX, "HANDLER_PUSH_SP_IDX");
_Static_assert(HANDLER_PUSH_IMM == ASM_HANDLER_PUSH_IMM, "HANDLER_PUSH_IMM");
_Static_assert(HANDLER_PUSH_SP_POP == ASM_HANDLER_PUSH_SP_POP, "HANDLER_PUSH_SP_POP");
_Static_assert(HANDLER_POP_FP == ASM_HANDLER_POP_FP, "HANDLER_POP_FP");
_Static_assert(HANDLER_POP_LP == ASM_HANDLER_POP_LP, "HANDLER_POP_LP");
_Static_assert(HANDLER_POP_SP_IDX == ASM_HANDLER_POP_SP_IDX, "HANDLER_POP_SP_IDX");
_Static_assert(HANDLER_MOVEM_FP == ASM_HANDLER_MOVEM_FP, "HANDLER_MOVEM_FP");
_Static_assert(HANDLER_MOVEM_LP == ASM_HANDLER_MOVEM_LP, "HANDLER_MOVEM_LP");
_Static_assert(HANDLER_MOVEM_SP_IDX == ASM_HANDLER_MOVEM_SP_IDX, "HANDLER_MOVEM_SP_IDX");
_Static_assert(HANDLER_SUPER_START == ASM_HANDLER_SUPER_START, "HANDLER_SUPER_START");
_Static_assert(HANDLER_SUPER_PUSH_FP_PUSH_FP == ASM_HANDLER_SUPER_PUSH_FP_PUSH_FP, "HANDLER_SUPER_PUSH_FP_PUSH_FP");
_Static_assert(HANDLER_SUPER_PUSH_FP_LDB == ASM_HANDLER_SUPER_PUSH_FP_LDB, "HANDLER_SUPER_PUSH_FP_LDB");
_Static_assert(HANDLER_SUPER_PUSH_FP_PTR_PLUS == ASM_HANDLER_SUPER_PUSH_FP_PTR_PLUS, "HANDLER_SUPER_PUSH_FP_PTR_PLUS");
_Static_assert(HANDLER_SUPER_PUSH_FP_TYPE_MEMBER == ASM_HANDLER_SUPER_PUSH_FP_TYPE_MEMBER, "HANDLER_SUPER_PUSH_FP_TYPE_MEMBER");
_Static_assert(HANDLER_SUPER_PUSH_FP_BR_FALSE == ASM_HANDLER_SUPER_PUSH_FP_BR_FALSE, "HANDLER_SUPER_PUSH_FP_BR_FALSE");
_Static_assert(HANDLER_SUPER_PUSH_FP_SET_TAG == ASM_HANDLER_SUPER_PUSH_FP_SET_TAG, "HANDLER_SUPER_PUSH_FP_SET_TAG");
_Static_assert(HANDLER_SUPER_TYPE_MEMBER_BR_FALSE == ASM_HANDLER_SUPER_TYPE_MEMBER_BR_FALSE, "HANDLER_SUPER_TYPE_MEMBER_BR_FALSE");
_Static_assert(HANDLER_SUPER_EQ_BR_FALSE == ASM_HANDLER_SUPER_EQ_BR_FALSE, "HANDLER_SUPER_EQ_BR_FALSE");
_Static_assert(HANDLER_SUPER_LESSP_BR_FALSE == ASM_HANDLER_SUPER_LESSP_BR_FALSE, "HANDLER_SUPER_LESSP_BR_FALSE");
_Static_assert(HANDLER_SUPER_LESSP_BR_TRUE == ASM_HANDLER_SUPER_LESSP_BR_TRUE, "HANDLER_SUPER_LESSP_BR_TRUE");
_Static_assert(HANDLER_SUPER_EQ_NP_BR_TRUE_XPOP == ASM_HANDLER_SUPER_EQ_NP_BR_TRUE_XPOP, "HANDLER_SUPER_EQ_NP_BR_TRUE_XPOP");
_Static_assert(HANDLER_SUPER_ZEROP_BR_FALSE == ASM_HANDLER_SUPER_ZEROP_BR_FALSE, "HANDLER_SUPER_ZEROP_BR_FALSE");
_Static_assert(HANDLER_SUPER_BLOCK1_WRITE_PAIR == ASM_HANDLER_SUPER_BLOCK1_WRITE_PAIR, "HANDLER_SUPER_BLOCK1_WRITE_PAIR");
_Static_assert(HANDLER_SUPER_END == ASM_HANDLER_SUPER_END, "HANDLER_SUPER_END");
_Static_assert(HANDLER_TABLE_SIZE == ASM_HANDLER_TABLE_SIZE, "HANDLER_TABLE_SIZE");

#if (defined(__x86_64__) || defined(__aarch64__) || defined(_M_ARM64)) && !defined(IVORY_FORCE_PORTABLE)
int         ivory_cpu_slow_trampoline(IvoryAsmLoopCtx *ctx, uint32_t slot_idx);
#endif
#if defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE)
IvoryStatus ivory_cpu_run_zen4_asm(IvoryAsmLoopCtx *ctx);
#elif (defined(__aarch64__) || defined(_M_ARM64)) && !defined(IVORY_FORCE_PORTABLE)
IvoryStatus ivory_cpu_run_arm64_asm(IvoryAsmLoopCtx *ctx);
#endif

#endif /* !__ASSEMBLER__ */
#endif /* IVORY_ASM_OFFSETS_H */
