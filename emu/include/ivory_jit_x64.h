/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_jit_x64.h — Stage 3 Basic-Block x86-64 JIT Contract, W^X Arena & Emitter
 *
 * From-scratch C11 interface shared by:
 *   - emu/src/cpu_jit_x64_stubs.c (pure leaf TU: W^X arena + shared 16 KiB stubs)
 *   - emu/src/cpu_jit_x64.c       (3-pass whole-page basic-block compiler & driver)
 *   - emu/src/cpu_decode.c        (IvoryDcache lifecycle hooks)
 *   - emu/src/cpu_v3_avx2.c       (ivory_host_select_tier W^X probe)
 *   - emu/src/cpu.c               (ivory_cpu_run dispatch & hot-reload guard)
 *
 * Strict W^X invariant: NO memory page is ever simultaneously writable and executable.
 * Zero mutable static globals (.data == 0, .bss == 0).
 * Zero layout impact on ABI v5 frozen structs (IvoryCpu, IvoryMem, MerlinBoard,
 * IvoryDecodedPage, IvoryAsmLoopCtx).
 */

#ifndef IVORY_JIT_X64_H
#define IVORY_JIT_X64_H

#include "ivory_asm_offsets.h"
#include "ivory_emu.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================== *
 * 1. ARENA, L0 & EXIT CONSTANTS                                              *
 * ========================================================================== */

#define IVORY_JIT_ARENA_SIZE     (UINT32_C(128) * 1024U * 1024U) /* 128 MiB contiguous VA */
#define IVORY_JIT_STUB_BYTES     (UINT32_C(64) * 1024U)          /* 64 KiB shared stubs   */
#define IVORY_JIT_PAGE_ALIGN     UINT32_C(4096)                  /* 4 KiB OS page unit    */
#if defined(__linux__)
#  define IVORY_JIT_CHUNK_ALIGN    (UINT32_C(2) * 1024U * 1024U) /* 2 MiB THP W^X slab    */
#  define IVORY_JIT_CODE_START_OFF IVORY_JIT_CHUNK_ALIGN         /* Slab 0 = stubs (2 MiB)*/
#else
#  define IVORY_JIT_CHUNK_ALIGN    UINT32_C(65536)               /* 64 KiB W^X pack chunk */
#  define IVORY_JIT_CODE_START_OFF IVORY_JIT_STUB_BYTES          /* Stubs at [0..64 KiB)  */
#endif
#define IVORY_JIT_CODE_ALIGN     UINT32_C(16)                    /* 16 B intra-chunk align*/
#define IVORY_JIT_SCRATCH_CAP    UINT32_C(65536)                 /* 64 KiB max/page       */
#define IVORY_JIT_MAX_RELOCS     UINT32_C(2048)
#define IVORY_JIT_L0_COUNT       UINT32_C(2048)
#define IVORY_JIT_L0_MASK        (IVORY_JIT_L0_COUNT - 1U)
#define IVORY_JIT_COMPILE_THRESH UINT16_C(4)

/* Extended IvoryAsmLoopCtx::exit_reason codes for JIT driver handoffs */
#define ASM_EXIT_LOW_BUDGET      UINT32_C(4)
#define ASM_EXIT_NEW_LEADER      UINT32_C(5)

/*
 * Pinned callee-saved GPR convention inside JIT code (identical on Linux SysV & Win64):
 *   %rbx  (JREG_RBX) : IvoryCpu *cpu
 *   %rbp  (JREG_RBP) : IvoryJitLoopCtx *jctx (prefix at offset 0 is IvoryAsmLoopCtx!)
 *   %r12  (JREG_R12) : write-through TOS IvoryWord (mirrored in cpu->stack_cache[sp & 127])
 *   %r13d (JREG_R13) : sp_vma (uint32_t)
 *   %r14d (JREG_R14) : fp_vma (uint32_t)
 *   %r15  (JREG_R15) : rem_budget (uint64_t)
 *
 * Caller-saved scratch GPRs (after Win64 prologue in jit_enter saves %rdi/%rsi):
 *   %rax, %rcx, %rdx, %rsi, %rdi, %r8, %r9, %r10, %r11 (ZERO XMM/YMM/ZMM used!)
 *
 * Bailout packing in %r8d (used by BOTH inline bailouts and out-of-line stub calls):
 *   %r8d = (completed_in_block << 16) | (slot_idx & 0xFFFF)
 *   jit_slow_bail subtracts (r8d >> 16) from %r15 before flushing counters and calling
 *   ivory_cpu_slow_trampoline(&jctx->asm_ctx, r8d & 0xFFFF).
 */

/* ========================================================================== *
 * 2. DATA STRUCTURES & STATIC OFFSET GUARDS                                  *
 * ========================================================================== */

typedef struct IvoryJitPage {
    uint8_t *code_base;          /* RX start in arena (NULL if uncompiled) */
    uint32_t code_bytes;         /* 16 B-aligned span in active chunk      */
    uint32_t ppn_tag;            /* Matching IvoryDecodedPage::ppn_tag     */
    uint16_t hit_count;          /* Demand-compile threshold counter       */
    uint8_t  compiled;           /* 1 if slot_entries[] hold live RX ptrs  */
    uint8_t  compile_failed;     /* 1 if page exceeded scratch/reloc cap   */
    uint8_t  new_leader_pending; /* 1 if a genuinely new ext_leader bit set*/
    uint8_t  _pad[3];
    uint64_t code_epoch;         /* Snapshot of code_map_epoch^inval_epoch */
    uint64_t ext_leaders[8];     /* 512-bit dynamic external leader mask   */
    void    *slot_entries[512];  /* RX entry pointer for every slot 0..511 */
} IvoryJitPage;

typedef struct IvoryJitL0Entry {
    uint32_t                vpn;
    uint32_t                gen;
    const IvoryDecodedPage *dpage;
    void * const           *slot_entries; /* -> IvoryJitPage::slot_entries[0] */
    uint64_t                _pad;         /* Pad to 32 bytes for shift-by-5   */
} IvoryJitL0Entry;

#define JIT_L0_OFF_VPN   0
#define JIT_L0_OFF_GEN   4
#define JIT_L0_OFF_DPAGE 8
#define JIT_L0_OFF_SLOTS 16
#define JIT_L0_ENTRY_SZ  32

_Static_assert(sizeof(IvoryJitL0Entry) == JIT_L0_ENTRY_SZ, "IvoryJitL0Entry size");
_Static_assert(offsetof(IvoryJitL0Entry, vpn) == JIT_L0_OFF_VPN, "jit_l0.vpn");
_Static_assert(offsetof(IvoryJitL0Entry, gen) == JIT_L0_OFF_GEN, "jit_l0.gen");
_Static_assert(offsetof(IvoryJitL0Entry, dpage) == JIT_L0_OFF_DPAGE, "jit_l0.dpage");
_Static_assert(offsetof(IvoryJitL0Entry, slot_entries) == JIT_L0_OFF_SLOTS, "jit_l0.slot_entries");

typedef struct IvoryJitLoopCtx {
    IvoryAsmLoopCtx        asm_ctx;          /* offset   0..111: shared with ASM & slow_trampoline */
    const IvoryJitL0Entry *jit_l0;           /* offset 112: 2048-entry JIT L0 table                */
    void * const          *cur_slot_entries; /* offset 120: current page's slot_entries[512]       */
    uint32_t               jit_l0_gen;       /* offset 128: current JIT L0 generation              */
    uint32_t               low_budget_slot;  /* offset 132: slot_idx for ASM_EXIT_LOW_BUDGET       */
} IvoryJitLoopCtx;

#define JCTX_OFF_JIT_L0          112
#define JCTX_OFF_CUR_SLOTS       120
#define JCTX_OFF_JIT_L0_GEN      128
#define JCTX_OFF_LOW_BUDGET_SLOT 132
#define JCTX_SIZE                136

_Static_assert(offsetof(IvoryJitLoopCtx, asm_ctx) == 0U, "jctx.asm_ctx at 0");
_Static_assert(offsetof(IvoryJitLoopCtx, jit_l0) == JCTX_OFF_JIT_L0, "jctx.jit_l0");
_Static_assert(offsetof(IvoryJitLoopCtx, cur_slot_entries) == JCTX_OFF_CUR_SLOTS, "jctx.cur_slot_entries");
_Static_assert(offsetof(IvoryJitLoopCtx, jit_l0_gen) == JCTX_OFF_JIT_L0_GEN, "jctx.jit_l0_gen");
_Static_assert(offsetof(IvoryJitLoopCtx, low_budget_slot) == JCTX_OFF_LOW_BUDGET_SLOT, "jctx.low_budget_slot");
_Static_assert(sizeof(IvoryJitLoopCtx) == JCTX_SIZE, "IvoryJitLoopCtx size");

typedef IvoryStatus (*IvoryJitEnterFn)(IvoryJitLoopCtx *jctx, const void *entry_code);
typedef int (*IvoryJitSlowTrampFn)(IvoryAsmLoopCtx *ctx, uint32_t slot_idx);

/*
 * Shared 64 KiB RX stub table (resident at arena_base[0..65535], reachable via
 * 5-byte rel32 call/jmp from every compiled page in the 128 MiB arena).
 *
 * Control-transfer stubs (tail-JMP, NOT CALL):
 *   - slow_bail:
 *       IN: %r8d = (k << 16) | slot_idx (%r15 has NOT subtracted k yet).
 *       Subtracts k from %r15, flushes state, calls ivory_cpu_slow_trampoline.
 *       Resumes into cur_slot_entries[next_slot] on ASM_TRAMP_CONTINUE.
 *   - cross_page:
 *       IN: %eax = target_vma, %ecx = target_phase (0|1), %r15 ALREADY decremented!
 *       If %r15 == 0 -> exit_budget_pc; else intra-page or jit_l0[vpn&2047] chain;
 *       on miss -> ASM_EXIT_BRANCH_OUT with cpu->pc = target.
 *   - cross_page_chk_irq:
 *       IN: %eax = target_vma, %ecx = target_phase (0|1), %r15 ALREADY decremented!
 *       Same as cross_page, plus exits ASM_EXIT_BRANCH_OUT if !CR.call_started
 *       and (trace/preempt/irq_active != 0).
 *   - exit_budget_slot:
 *       IN: %eax = signed slot_idx (-1..514), %r15 ALREADY decremented!
 *       Materializes cpu->pc from slot_idx, exits ASM_EXIT_BUDGET.
 *   - exit_budget_pc:
 *       IN: %eax = target_vma, %ecx = target_phase (0|1), %r15 ALREADY decremented!
 *       Stores cpu->pc = (EVEN/ODD_PC, target_vma), exits ASM_EXIT_BUDGET.
 *   - exit_low_budget:
 *       IN: %r8d = slot_idx (0..511), %r15 UNMODIFIED (< block_len)!
 *       Stores jctx->low_budget_slot = %r8d, materializes cpu->pc, exits ASM_EXIT_LOW_BUDGET.
 *   - exit_new_leader:
 *       IN: %r8d = slot_idx (0..511), %r15 UNMODIFIED!
 *       Stores jctx->low_budget_slot = %r8d, materializes cpu->pc, exits ASM_EXIT_NEW_LEADER
 *       so the driver marks ext_leaders[slot_idx] and recompiles the page ONCE.
 *
 * Out-of-line fast-path stubs (CALL-invoked except finish_call_n/return_single/
 * return_multiple which are tail-JMP block terminators):
 *   All CALL-invoked stubs expect %r8d = (k << 16) | slot_idx. On bailout they
 *   discard the 8-byte return address (`addq $8, %rsp`) and jump directly to
 *   `slow_bail` with %r8d intact and ZERO architectural state mutated.
 *
 *   1. stub_read_data (CALL):
 *        IN : %eax = vma (virtual, non-physical), %r8d = bail_info
 *        OUT: %r10 = 40-bit word (CDR preserved), cpu->memory_data updated
 *        PRESERVES: %rcx, %rdx, %r8, %r11. CLOBBERS: %rax, %rsi, %rdi, %r9.
 *
 *   2. stub_write_ram (CALL):
 *        IN : %r9 = addr_word (DTP+ptr), %r10 = val_word (40-bit), %r8d = bail_info
 *        OUT: writes RAM / exp bank / io_sram, marks dirty bitmap, checks dcache
 *             PPN tags & ephemeral_ref & watchpoints & stack-cache shadow!
 *             Does NOT touch cpu->memory_data or SP.
 *        PRESERVES: %r8, %r10, %r11. CLOBBERS: %rax, %rcx, %rdx, %rsi, %rdi, %r9.
 *
 *   3. stub_aref_1 (CALL):
 *        IN : %r9 = array_word, %r10 = idx_word, %r11d = is_sp_pop (0|1), %r8d = bail_info
 *        OUT: commits element to TOS (adjusting %r13d by -%r11d), updates memory_data!
 *        PRESERVES: %r8. CLOBBERS: %rax, %rcx, %rdx, %rsi, %rdi, %r9, %r10, %r11.
 *
 *   4. stub_block_write (CALL):
 *        IN : %edi = bar_idx (0..3), %esi = no_inc (0|1), %r10 = val_word,
 *             %r11d = is_sp_pop (0|1), %r8d = bail_info
 *        OUT: writes word to BAR[edi], bumps BAR if !no_inc, pops SP if is_sp_pop
 *             (leaves cpu->memory_data unchanged, matching isa_sys.c!).
 *        PRESERVES: %r8. CLOBBERS: %rax, %rcx, %rdx, %rsi, %rdi, %r9, %r10, %r11.
 *
 *   5. stub_block_read (CALL):
 *        IN : %edi = bar_idx (0..3), %esi = imm10 (cycle/opts), %r8d = bail_info
 *        OUT: reads BAR[edi] via Table-13 fast path, pushes word to TOS, updates
 *             BAR & memory_data!
 *        PRESERVES: %r8. CLOBBERS: %rax, %rcx, %rdx, %rsi, %rdi, %r9, %r10, %r11.
 *
 *   6. stub_block_read_test (CALL — returns on not-taken, tail-chains on taken!):
 *        IN : %edi = bar_idx (0..3), %esi = imm10 (cycle/opts),
 *             %r8d = (k << 16) | slot_idx (where L = k + 1 is total block length!)
 *        OUT (not taken): updates memory_data, bumps BAR if !no_inc, returns via RET
 *             with SP/TOS/NOS untouched (caller falls straight into nt_slot!).
 *        OUT (taken): discards return address, updates memory_data (BAR unchanged),
 *             decrements %r15 by (k+1), checks budget & CR.trap_mode/IRQ, and chains
 *             directly to intra-page cur_slot_entries[target_slot] or cross_page L0!
 *        PRESERVES: %r8 (on not-taken). CLOBBERS: %rax, %rcx, %rdx, %rsi, %rdi, %r9, %r10, %r11.
 *
 *   7. stub_car (CALL):
 *        IN : %r10 = arg_word, %r11d = is_sp_pop (0|1), %r8d = bail_info
 *        OUT: handles NIL / LIST / LOCATIVE, updates memory_data (if read), commits
 *             result to TOS (replaces TOS if is_sp_pop==1; checks SC & pushes if 0).
 *        PRESERVES: %r8. CLOBBERS: %rax, %rcx, %rdx, %rsi, %rdi, %r9, %r10, %r11.
 *
 *   8. stub_cdr (CALL):
 *        IN : %r10 = arg_word, %r11d = is_sp_pop (0|1), %r8d = bail_info
 *        OUT: handles NIL / LOCATIVE / LIST (CDR_NEXT/NIL/NORMAL), updates memory_data,
 *             commits result to TOS (replaces TOS if is_sp_pop==1; checks SC & pushes if 0).
 *        PRESERVES: %r8. CLOBBERS: %rax, %rcx, %rdx, %rsi, %rdi, %r9, %r10, %r11.
 *
 *   9. stub_memory_read (CALL):
 *        IN : %esi = imm10 (cycle=<9:6>, fixnum_only=<5>, set_cdr_next=<4>), %r8d = bail_info
 *             (reads addr from TOS %r12).
 *        OUT: checks SC bounds, reads via Table-13 fast path (virtual + physical),
 *             checks fixnum_only, commits memory_data, writes result to TOS!
 *        PRESERVES: %r8. CLOBBERS: %rax, %rcx, %rdx, %rsi, %rdi, %r9, %r10, %r11.
 *
 *  10. stub_fast_aref_1 (CALL):
 *        IN : %eax = ea (resolved SC VMA of ctrl), %r8d = bail_info (index in TOS %r12).
 *        OUT: verifies SC bounds & ctrl/event_count/index/len/base, reads element,
 *             updates memory_data, commits element to TOS!
 *        PRESERVES: %r8. CLOBBERS: %rax, %rcx, %rdx, %rsi, %rdi, %r9, %r10, %r11.
 *
 *  11. stub_fw_call_indirect (CALL):
 *        IN : %eax = target_vma, %r8d = bail_info
 *        OUT: reads callable + 1-hop SYMBOL, pre-checks 2-word push, updates memory_data,
 *             pushes saved_cont & saved_cr, sets CR.call_started=1/extra_arg=0 & continuation.
 *        PRESERVES: %r8. CLOBBERS: %rax, %rcx, %rdx, %rsi, %rdi, %r9, %r10, %r11.
 *
 *  12. stub_start_call (CALL):
 *        IN : %r10 = callable_word, %r11d = is_sp_pop (0|1), %r8d = bail_info
 *        OUT: handles COMPILED_FN/EVEN_PC/ODD_PC/1-hop SYMBOL/LEXICAL_CLOSURE/GENERIC_FN/
 *             INSTANCE, pre-checks 2- or 3-word push, updates memory_data, pushes header
 *             (+ optional extra arg), updates CR & continuation!
 *        PRESERVES: %r8. CLOBBERS: %rax, %rcx, %rdx, %rsi, %rdi, %r9, %r10, %r11.
 *
 *  13. stub_rplaca (CALL):
 *        IN : %r9 = list_or_loc_word, %r10 = new_car_word, %r11d = is_sp_pop (0|1), %r8d = bail_info
 *        OUT: checks pop bounds, Table-13 DATA_WRITE at vma (preserving CDR), marks dirty,
 *             pops (1 + is_sp_pop), reloads TOS (leaves memory_data unchanged).
 *        PRESERVES: %r8. CLOBBERS: %rax, %rcx, %rdx, %rsi, %rdi, %r9, %r10, %r11.
 *
 *  14. stub_rplacd (CALL):
 *        IN : %r9 = list_or_loc_word, %r10 = new_cdr_word, %r11d = is_sp_pop (0|1), %r8d = bail_info
 *        OUT: checks pop bounds, LOCATIVE DATA_WRITE or LIST CDR_READ(CDR_NORMAL) +
 *             DATA_WRITE(vma+1) + memory_data commit, marks dirty, pops (1 + is_sp_pop), reloads TOS.
 *        PRESERVES: %r8. CLOBBERS: %rax, %rcx, %rdx, %rsi, %rdi, %r9, %r10, %r11.
 *
 *  15. stub_rgetf (CALL):
 *        IN : %r9 = ind_word, %r10 = plist_word, %r11d = is_sp_pop (0|1), %r8d = bail_info
 *        OUT: walks plist atomically (up to 64 pairs), updates memory_data (if non-NIL),
 *             writes (prop_val, tail) or (NIL, NIL) at p1=cur_sp-is_sp_pop, p2=p1+1, updates SP/TOS.
 *        PRESERVES: %r8. CLOBBERS: %rax, %rcx, %rdx, %rsi, %rdi, %r9, %r10, %r11.
 *
 *  16. stub_aset_1 (CALL):
 *        IN : %r10 = idx_word, %r11d = is_sp_pop (0|1), %r8d = bail_info
 *             (reads array_w at cur_sp - is_sp_pop, val_w at cur_sp - is_sp_pop - 1).
 *        OUT: writes short array element (OBJECT/FIXNUM/CHAR/BOOLEAN, packing 0..5),
 *             updates memory_data, marks dirty, pops (2 + is_sp_pop), reloads TOS.
 *        PRESERVES: %r8. CLOBBERS: %rax, %rcx, %rdx, %rsi, %rdi, %r9, %r10, %r11.
 *
 *  17. stub_store_conditional (CALL):
 *        IN : %r10 = new_val_word, %r11d = is_sp_pop (0|1), %r8d = bail_info
 *             (reads old_val at p_res+1, addr at p_res = cur_sp - is_sp_pop - 1).
 *        OUT: single-lookup CAS, updates memory_data, writes merged word on match,
 *             sets %r13d = p_res, %r12 = T/NIL + write-through TOS.
 *        PRESERVES: %r8. CLOBBERS: %rax, %rcx, %rdx, %rsi, %rdi, %r9, %r10, %r11.
 *
 *  18. stub_push_instance_var (CALL):
 *        IN : %esi = raw 8-bit slot index (0..255), %r8d = bail_info
 *        OUT: reads mt=[fp+2], self=[fp+3], mapping table + instance slot, commits
 *             memory_data (+ self.cdr = CDR_NIL if needed), pushes value (CDR=0) to TOS.
 *        PRESERVES: %r8. CLOBBERS: %rax, %rcx, %rdx, %rsi, %rdi, %r9, %r10, %r11.
 *
 *  19. stub_take_values (CALL):
 *        IN : %edi = wanted (0..255), %r8d = bail_info (reads fixnum actual count from TOS %r12).
 *        OUT: pops count word, trims excess or pads NILs to match wanted, updates SP/TOS.
 *        PRESERVES: %r8. CLOBBERS: %rax, %rcx, %rdx, %rsi, %rdi, %r9, %r10, %r11.
 *
 *  20. stub_finish_call_n (TAIL-JMP, block terminator):
 *        IN : %edx = 18-bit hw (disp<<8 | (1+nargs)), %esi = signed next_slot_idx (-1..514),
 *             %r8d = (k << 16) | slot_idx (where block executed k+1 insns total!)
 *        OUT: updates FP/LP/CR/CONTINUATION, decrements %r15 by (k+1), and
 *             chains directly to cross_page_chk_irq (or exit_budget_pc).
 *             On bailout: jumps to slow_bail with %r8d intact!
 *
 *  21. stub_return_single (TAIL-JMP, block terminator):
 *        IN : %edx = 18-bit hw (imm10 = reg), %r8d = (k << 16) | slot_idx
 *        OUT: pops frame (incl. same-page underflow refill & up to 4-hop DISP_RETURN),
 *             delivers single value (EFFECT/VALUE/MULTIPLE), decrements %r15 by (k+1),
 *             chains to cross_page_chk_irq. On bailout: jumps to slow_bail with %r8d intact!
 *
 *  22. stub_return_multiple (TAIL-JMP, block terminator):
 *        IN : %edx = 18-bit hw (mode=<9:8>, offset=<7:0>), %r8d = (k << 16) | slot_idx
 *        OUT: handles IMM or SP-pop count 0..16, EFFECT/VALUE/MULTIPLE + 1-hop DISP_RETURN,
 *             decrements %r15 by (k+1), chains to cross_page_chk_irq.
 *             On bailout: jumps to slow_bail with %r8d intact!
 *
 *  23. stub_block_write_pair (CALL):
 *        IN : %edi = bar_idx (0..3), %esi = bar_inc (0..2, normally 2),
 *             %r9 = val1, %r10 = val2, %r11d = total_pops (0..2),
 *             %r8d = (k1 << 16) | slot1 (bailout for FIRST write!)
 *        OUT: writes val1 to BAR[edi] & val2 to BAR[edi]+1 sharing 1 lookup,
 *             1 dcache check & 1 dirty-bitmap mark (bails if (bar&0xFF)==255 or
 *             either word fails ephemeral_ref/shadow/bounds), adds %esi to BAR,
 *             pops total_pops & reloads TOS if total_pops!=0 (memory_data unchanged).
 *        PRESERVES: %r8. CLOBBERS: %rax, %rcx, %rdx, %rsi, %rdi, %r9, %r10, %r11.
 *
 *  24. stub_p_dpb (CALL, OP_P_DPB 0372):
 *        IN : %esi = imm10 (pos=<4:0>, size-1=<9:5>), %r8d = bail_info
 *             (reads ptr from TOS %r12, new_byte from stack_cache[(sp-1)&127]).
 *        OUT: RAW_READ + bitfield deposit (preserving tag) + RAW write (ephemeral_ref
 *             on modified word + dcache + dirty), memory_data=old_word, sp-=2, reload TOS.
 *        PRESERVES: %r8. CLOBBERS: %rax, %rcx, %rdx, %rsi, %rdi, %r9, %r10, %r11.
 *
 *  25. stub_memory_read_address (CALL, OP_MEMORY_READ_ADDRESS 0117):
 *        IN : %esi = imm10 (cycle=<9:6>, fixnum_only=<5>, set_cdr_next=<4>), %r8d = bail_info
 *             (reads addr from TOS %r12).
 *        OUT: checks SC bounds, reads via Table-13 fast path (incl. cycles 1/3/5),
 *             checks fixnum_only, commits memory_data=word, writes addr with
 *             cdr=(set_cdr_next ? 0 : word.cdr) to TOS!
 *        PRESERVES: %r8. CLOBBERS: %rax, %rcx, %rdx, %rsi, %rdi, %r9, %r10, %r11.
 *
 *  26. stub_memory_write (CALL, OP_MEMORY_WRITE 0234 & OP_P_STORE_CONTENTS 0235):
 *        IN : %r9 = addr_word, %r10 = val_word, %r11d = is_sp_pop (0|1),
 *             %edi = preserve_cdr (0=OP_MEMORY_WRITE, 1=OP_P_STORE_CONTENTS),
 *             %r8d = bail_info
 *        OUT: checks pop bounds, writes via RAW (or RAW_READ+CDR-merge+RAW for
 *             OP_P_STORE_CONTENTS, updating memory_data=cur), pops (1+is_sp_pop), reloads TOS.
 *        PRESERVES: %r8. CLOBBERS: %rax, %rcx, %rdx, %rsi, %rdi, %r9, %r10, %r11.
 *
 *  27. stub_block_read_alu (CALL, OP_BLOCK_0..3_READ_ALU 0160..0163):
 *        IN : %edi = bar_idx (0..3), %eax = ea_vma (resolved stack address), %r8d = bail_info
 *        OUT: checks ea in SC, op2 FIXNUM, reads op1 via DATA_READ(BAR[edi]), checks op1 FIXNUM,
 *             evaluates ALU (Boolean/Byte/Adder with enable_load_cin==0) & optional cond,
 *             commits memory_data=op1, writes result preserving op2.cdr to stack[ea] (and
 *             %r12 if ea==sp), updates extension_reg if Byte set_latch, increments BAR!
 *        PRESERVES: %r8. CLOBBERS: %rax, %rcx, %rdx, %rsi, %rdi, %r9, %r10, %r11.
 *
 *  28. stub_block_read_shift (CALL, OP_BLOCK_0..3_READ_SHIFT 0124..0127):
 *        IN : %edi = bar_idx (0..3), %esi = imm10 (0..0x3FF), %r8d = bail_info
 *        OUT: reads BAR[edi] via Table-13 fast path, checks fixnum_only & push bounds,
 *             commits memory_data, bumps BAR if !no_inc, rotates/latches via alu_ctrl &
 *             extension_reg, applies set_cdr_next, pushes result to TOS!
 *        PRESERVES: %r8. CLOBBERS: %rax, %rcx, %rdx, %rsi, %rdi, %r9, %r10, %r11.
 *
 *  29. stub_push_lexical_var (CALL, OP_PUSH_LEXICAL_VAR_0..7 0020..0027):
 *        IN : %edi = slot (0..7), %r10 = env_word, %r11d = is_sp_pop (0|1), %r8d = bail_info
 *        OUT: checks push bounds if !is_sp_pop, checks env_word DTP_LIST|DTP_LOCATIVE,
 *             reads [env.ptr + slot] via DATA_READ, updates memory_data, commits
 *             value (CDR=0) to TOS (replaces TOS if is_sp_pop else pushes)!
 *        PRESERVES: %r8. CLOBBERS: %rax, %rcx, %rdx, %rsi, %rdi, %r9, %r10, %r11.
 *
 *  30. stub_stack_blt_address (CALL, OP_STACK_BLT_ADDRESS 0352 — block terminator!):
 *        IN : %eax = from_vma (resolved pre-pop), %r8d = bail_info (to_w in TOS %r12)
 *        OUT: validates to_w DTP_LOCATIVE, from_vma <= cur_sp-1, 1 <= count <= 64,
 *             both [from..cur_sp-1] and [to..to+count-1] strictly inside 128-word SC,
 *             copies with overlap-safe direction, sets %r13d = to+count-1 & reloads %r12!
 *        PRESERVES: %r8. CLOBBERS: %rax, %rcx, %rdx, %rsi, %rdi, %r9, %r10, %r11.
 */
typedef struct IvoryJitStubs {
    IvoryJitEnterFn enter;
    uint8_t *slow_bail;
    uint8_t *cross_page;
    uint8_t *cross_page_chk_irq;
    uint8_t *exit_budget_slot;
    uint8_t *exit_budget_pc;
    uint8_t *exit_low_budget;
    uint8_t *exit_new_leader;
    uint8_t *stub_read_data;
    uint8_t *stub_write_ram;
    uint8_t *stub_aref_1;
    uint8_t *stub_block_write;
    uint8_t *stub_block_write_pair;
    uint8_t *stub_block_read;
    uint8_t *stub_block_read_test;
    uint8_t *stub_block_read_alu;
    uint8_t *stub_block_read_shift;
    uint8_t *stub_car;
    uint8_t *stub_cdr;
    uint8_t *stub_memory_read;
    uint8_t *stub_memory_read_address;
    uint8_t *stub_memory_write;
    uint8_t *stub_p_dpb;
    uint8_t *stub_push_lexical_var;
    uint8_t *stub_stack_blt_address;
    uint8_t *stub_fast_aref_1;
    uint8_t *stub_fw_call_indirect;
    uint8_t *stub_start_call;
    uint8_t *stub_rplaca;
    uint8_t *stub_rplacd;
    uint8_t *stub_rgetf;
    uint8_t *stub_aset_1;
    uint8_t *stub_store_conditional;
    uint8_t *stub_push_instance_var;
    uint8_t *stub_take_values;
    uint8_t *stub_finish_call_n;
    uint8_t *stub_return_single;
    uint8_t *stub_return_multiple;
} IvoryJitStubs;

typedef struct IvoryJitReloc {
    uint32_t patch_off;   /* byte offset of 4-byte rel32 inside scratch */
    uint8_t *target_addr; /* absolute RX target inside arena            */
} IvoryJitReloc;

typedef struct IvoryJitState IvoryJitState;

struct IvoryJitState {
    uint8_t        *arena_raw_base;   /* Unaligned OS reservation base       */
    size_t          arena_raw_size;   /* OS reservation byte span            */
    uint8_t        *arena_base;       /* 2 MiB-aligned 128 MiB W^X VA base   */
    uint32_t        arena_cap;        /* IVORY_JIT_ARENA_SIZE                */
    uint32_t        arena_used;       /* Next free slab offset               */
    uint32_t        arena_committed;  /* High-water committed byte offset    */
    uint32_t        chunk_base_off;   /* Active W^X slab start               */
    uint32_t        chunk_end_off;    /* Active W^X slab end                 */
    uint32_t        chunk_cursor;     /* Next 16 B-aligned offset in slab    */
    uint32_t        jit_l0_gen;       /* Current valid generation in jit_l0  */
    uint64_t        jit_l0_inval_ep;  /* Last dcache->inval_epoch synced     */
    uint64_t        jit_l0_cmap_ep;   /* Last mem->code_map_epoch synced     */
    uint32_t        pages_compiled;   /* Diagnostic counter                  */
    uint32_t        arena_resets;     /* Diagnostic counter                  */
    uintptr_t       tramp_bound;      /* Bound ivory_cpu_slow_trampoline     */
    IvoryJitStubs   stubs;
    IvoryJitL0Entry jit_l0[IVORY_JIT_L0_COUNT];
    IvoryJitPage    pages[IVORY_DCACHE_SETS][IVORY_DCACHE_WAYS];
    uint8_t         scratch[IVORY_JIT_SCRATCH_CAP];
};

/* ========================================================================== *
 * 3. PUBLIC LIFECYCLE, ARENA & DRIVER API                                    *
 * ========================================================================== */

bool           ivory_jit_probe_wx(void);
IvoryJitState *ivory_jit_create(void);
void           ivory_jit_destroy(IvoryJitState *jit);
void           ivory_jit_flush(IvoryJitState *jit);
void           ivory_jit_invalidate_slot(IvoryJitState *jit, uint32_t set, uint32_t way);
bool           ivory_jit_emit_stubs(IvoryJitState *jit, IvoryJitSlowTrampFn slow_trampoline_fn);
bool           ivory_jit_publish_page(IvoryJitState *jit, IvoryJitPage *jp,
                                      const uint8_t *scratch, uint32_t code_len,
                                      const int32_t slot_offs[512],
                                      const IvoryJitReloc *relocs, uint32_t num_relocs,
                                      uint32_t ppn_tag, uint64_t code_epoch);
void           ivory_jit_bump_l0_gen(IvoryJitState *jit);

/* Implemented in emu/src/cpu_jit_x64.c */
IvoryStatus    ivory_cpu_run_jit_x64_driver(IvoryCpu *cpu, uint64_t max_steps);

/* Helper exported by cpu.c for cpu_jit_x64.c driver timer/NMI parity */
uint64_t       ivory_cpu_compute_horizon_us(const IvoryCpu *cpu, const MerlinBoard *board,
                                            uint64_t flushed_us);
void           ivory_cpu_service_kbd_nmi(IvoryCpu *cpu, MerlinBoard *board);
IvoryStatus    ivory_cpu_run_threaded_slice(IvoryCpu *cpu, uint64_t max_steps,
                                            uint64_t *flushed_us_io,
                                            uint64_t *horizon_target_us_io);
IvoryStatus    ivory_cpu_run_asm_fallback(IvoryCpu *cpu, uint64_t max_steps);

/* ========================================================================== *
 * 4. ZERO-DEPENDENCY x86-64-v3 (GPR + BMI1/BMI2) BYTE EMITTER                *
 * ========================================================================== */

typedef enum JitReg {
    JREG_RAX = 0,  JREG_RCX = 1,  JREG_RDX = 2,  JREG_RBX = 3,
    JREG_RSP = 4,  JREG_RBP = 5,  JREG_RSI = 6,  JREG_RDI = 7,
    JREG_R8  = 8,  JREG_R9  = 9,  JREG_R10 = 10, JREG_R11 = 11,
    JREG_R12 = 12, JREG_R13 = 13, JREG_R14 = 14, JREG_R15 = 15
} JitReg;

typedef enum JitCC {
    JCC_O  = 0x0, JCC_NO = 0x1, JCC_B  = 0x2, JCC_AE = 0x3,
    JCC_E  = 0x4, JCC_NE = 0x5, JCC_BE = 0x6, JCC_A  = 0x7,
    JCC_S  = 0x8, JCC_NS = 0x9, JCC_L  = 0xC, JCC_GE = 0xD,
    JCC_LE = 0xE, JCC_G  = 0xF
} JitCC;

typedef struct IvoryJitBuf {
    uint8_t *buf;
    uint32_t pos;
    uint32_t cap;
    bool     oom;
} IvoryJitBuf;

static inline void jb_init(IvoryJitBuf *b, uint8_t *buf, uint32_t cap) {
    b->buf = buf;
    b->pos = 0U;
    b->cap = cap;
    b->oom = false;
}

static inline void jb_u8(IvoryJitBuf *b, uint8_t v) {
    if (b->pos < b->cap) {
        b->buf[b->pos++] = v;
    } else {
        b->oom = true;
    }
}

static inline void jb_u16(IvoryJitBuf *b, uint16_t v) {
    if (b->pos + 2U <= b->cap) {
        b->buf[b->pos++] = (uint8_t)(v & 0xFFU);
        b->buf[b->pos++] = (uint8_t)((v >> 8) & 0xFFU);
    } else {
        b->oom = true;
    }
}

static inline void jb_u32(IvoryJitBuf *b, uint32_t v) {
    if (b->pos + 4U <= b->cap) {
        memcpy(&b->buf[b->pos], &v, 4U);
        b->pos += 4U;
    } else {
        b->oom = true;
    }
}

static inline void jb_u64(IvoryJitBuf *b, uint64_t v) {
    if (b->pos + 8U <= b->cap) {
        memcpy(&b->buf[b->pos], &v, 8U);
        b->pos += 8U;
    } else {
        b->oom = true;
    }
}

static inline void jb_rex(IvoryJitBuf *b, bool w, unsigned r, unsigned x, unsigned base) {
    uint8_t rex = 0x40U | (w ? 8U : 0U) | ((r & 8U) ? 4U : 0U) |
                  ((x & 8U) ? 2U : 0U) | ((base & 8U) ? 1U : 0U);
    if (rex != 0x40U) {
        jb_u8(b, rex);
    }
}

static inline void jb_rex_force(IvoryJitBuf *b, bool w, unsigned r, unsigned x, unsigned base) {
    uint8_t rex = 0x40U | (w ? 8U : 0U) | ((r & 8U) ? 4U : 0U) |
                  ((x & 8U) ? 2U : 0U) | ((base & 8U) ? 1U : 0U);
    jb_u8(b, rex);
}

static inline void jb_modrm_rr(IvoryJitBuf *b, unsigned reg, unsigned rm) {
    jb_u8(b, (uint8_t)(0xC0U | ((reg & 7U) << 3) | (rm & 7U)));
}

/* [base + disp] (handles RSP/R12 SIB escape and RBP/R13 disp0->disp8 automatically) */
static inline void jb_modrm_disp(IvoryJitBuf *b, unsigned reg, JitReg base, int32_t disp) {
    unsigned b3 = (unsigned)base & 7U;
    unsigned r3 = (reg & 7U) << 3;
    if (disp == 0 && b3 != 5U) {
        jb_u8(b, (uint8_t)(r3 | b3));
        if (b3 == 4U) {
            jb_u8(b, 0x24U);
        }
    } else if (disp >= -128 && disp <= 127) {
        jb_u8(b, (uint8_t)(0x40U | r3 | b3));
        if (b3 == 4U) {
            jb_u8(b, 0x24U);
        }
        jb_u8(b, (uint8_t)(int8_t)disp);
    } else {
        jb_u8(b, (uint8_t)(0x80U | r3 | b3));
        if (b3 == 4U) {
            jb_u8(b, 0x24U);
        }
        jb_u32(b, (uint32_t)disp);
    }
}

/* [base + idx * (1 << scale_shift) + disp] (idx MUST NOT be JREG_RSP!) */
static inline void jb_modrm_sib(IvoryJitBuf *b, unsigned reg, JitReg base,
                                JitReg idx, unsigned scale_shift, int32_t disp) {
    unsigned b3 = (unsigned)base & 7U;
    unsigned i3 = (unsigned)idx & 7U;
    unsigned r3 = (reg & 7U) << 3;
    uint8_t sib = (uint8_t)(((scale_shift & 3U) << 6) | (i3 << 3) | b3);
    if (disp == 0 && b3 != 5U) {
        jb_u8(b, (uint8_t)(r3 | 4U));
        jb_u8(b, sib);
    } else if (disp >= -128 && disp <= 127) {
        jb_u8(b, (uint8_t)(0x40U | r3 | 4U));
        jb_u8(b, sib);
        jb_u8(b, (uint8_t)(int8_t)disp);
    } else {
        jb_u8(b, (uint8_t)(0x80U | r3 | 4U));
        jb_u8(b, sib);
        jb_u32(b, (uint32_t)disp);
    }
}

/* --- Basic Stack & Return --- */
static inline void jit_push(IvoryJitBuf *b, JitReg r) {
    if (r >= JREG_R8) { jb_u8(b, 0x41U); }
    jb_u8(b, (uint8_t)(0x50U + (r & 7U)));
}
static inline void jit_pop(IvoryJitBuf *b, JitReg r) {
    if (r >= JREG_R8) { jb_u8(b, 0x41U); }
    jb_u8(b, (uint8_t)(0x58U + (r & 7U)));
}
static inline void jit_ret(IvoryJitBuf *b) { jb_u8(b, 0xC3U); }
static inline void jit_nop(IvoryJitBuf *b) { jb_u8(b, 0x90U); }

/* --- Moves & Loads/Stores --- */
static inline void jit_mov_rr64(IvoryJitBuf *b, JitReg dst, JitReg src) {
    if (dst == src) { return; }
    jb_rex(b, true, src, 0U, dst); jb_u8(b, 0x89U); jb_modrm_rr(b, src, dst);
}
static inline void jit_mov_rr32(IvoryJitBuf *b, JitReg dst, JitReg src) {
    jb_rex(b, false, src, 0U, dst); jb_u8(b, 0x89U); jb_modrm_rr(b, src, dst);
}
static inline void jit_mov_ri32(IvoryJitBuf *b, JitReg dst, uint32_t imm) {
    if (imm == 0U) {
        jb_rex(b, false, dst, 0U, dst); jb_u8(b, 0x31U); jb_modrm_rr(b, dst, dst);
        return;
    }
    if (dst >= JREG_R8) { jb_u8(b, 0x41U); }
    jb_u8(b, (uint8_t)(0xB8U + (dst & 7U))); jb_u32(b, imm);
}
static inline void jit_mov_ri64(IvoryJitBuf *b, JitReg dst, uint64_t imm) {
    if (imm <= UINT32_MAX) {
        jit_mov_ri32(b, dst, (uint32_t)imm);
        return;
    }
    jb_rex(b, true, 0U, 0U, dst); jb_u8(b, (uint8_t)(0xB8U + (dst & 7U))); jb_u64(b, imm);
}
static inline void jit_mov_rm64(IvoryJitBuf *b, JitReg dst, JitReg base, int32_t disp) {
    jb_rex(b, true, dst, 0U, base); jb_u8(b, 0x8BU); jb_modrm_disp(b, dst, base, disp);
}
static inline void jit_mov_rm32(IvoryJitBuf *b, JitReg dst, JitReg base, int32_t disp) {
    jb_rex(b, false, dst, 0U, base); jb_u8(b, 0x8BU); jb_modrm_disp(b, dst, base, disp);
}
static inline void jit_movzx_rm8(IvoryJitBuf *b, JitReg dst, JitReg base, int32_t disp) {
    jb_rex(b, false, dst, 0U, base); jb_u8(b, 0x0FU); jb_u8(b, 0xB6U); jb_modrm_disp(b, dst, base, disp);
}
static inline void jit_movzx_rm16(IvoryJitBuf *b, JitReg dst, JitReg base, int32_t disp) {
    jb_rex(b, false, dst, 0U, base); jb_u8(b, 0x0FU); jb_u8(b, 0xB7U); jb_modrm_disp(b, dst, base, disp);
}
static inline void jit_movsx_rm8_64(IvoryJitBuf *b, JitReg dst, JitReg base, int32_t disp) {
    jb_rex(b, true, dst, 0U, base); jb_u8(b, 0x0FU); jb_u8(b, 0xBEU); jb_modrm_disp(b, dst, base, disp);
}
static inline void jit_movzx_r32_r8(IvoryJitBuf *b, JitReg dst, JitReg src) {
    if (src >= JREG_RSP && src <= JREG_RDI) {
        jb_rex_force(b, false, dst, 0U, src);
    } else {
        jb_rex(b, false, dst, 0U, src);
    }
    jb_u8(b, 0x0FU); jb_u8(b, 0xB6U); jb_modrm_rr(b, dst, src);
}
static inline void jit_movsx_r32_r8(IvoryJitBuf *b, JitReg dst, JitReg src) {
    if (src >= JREG_RSP && src <= JREG_RDI) {
        jb_rex_force(b, false, dst, 0U, src);
    } else {
        jb_rex(b, false, dst, 0U, src);
    }
    jb_u8(b, 0x0FU); jb_u8(b, 0xBEU); jb_modrm_rr(b, dst, src);
}
static inline void jit_movzx_r32_r16(IvoryJitBuf *b, JitReg dst, JitReg src) {
    jb_rex(b, false, dst, 0U, src); jb_u8(b, 0x0FU); jb_u8(b, 0xB7U); jb_modrm_rr(b, dst, src);
}
static inline void jit_movsx_r64_r32(IvoryJitBuf *b, JitReg dst, JitReg src) {
    jb_rex(b, true, dst, 0U, src); jb_u8(b, 0x63U); jb_modrm_rr(b, dst, src);
}
static inline void jit_mov_mr64(IvoryJitBuf *b, JitReg base, int32_t disp, JitReg src) {
    jb_rex(b, true, src, 0U, base); jb_u8(b, 0x89U); jb_modrm_disp(b, src, base, disp);
}
static inline void jit_mov_mr32(IvoryJitBuf *b, JitReg base, int32_t disp, JitReg src) {
    jb_rex(b, false, src, 0U, base); jb_u8(b, 0x89U); jb_modrm_disp(b, src, base, disp);
}
static inline void jit_mov_mi32(IvoryJitBuf *b, JitReg base, int32_t disp, uint32_t imm) {
    jb_rex(b, false, 0U, 0U, base); jb_u8(b, 0xC7U); jb_modrm_disp(b, 0U, base, disp); jb_u32(b, imm);
}
static inline void jit_mov_rm64_sib(IvoryJitBuf *b, JitReg dst, JitReg base,
                                    JitReg idx, unsigned scale_shift, int32_t disp) {
    jb_rex(b, true, dst, idx, base); jb_u8(b, 0x8BU); jb_modrm_sib(b, dst, base, idx, scale_shift, disp);
}
static inline void jit_mov_rm32_sib(IvoryJitBuf *b, JitReg dst, JitReg base,
                                    JitReg idx, unsigned scale_shift, int32_t disp) {
    jb_rex(b, false, dst, idx, base); jb_u8(b, 0x8BU); jb_modrm_sib(b, dst, base, idx, scale_shift, disp);
}
static inline void jit_mov_mr64_sib(IvoryJitBuf *b, JitReg base, JitReg idx,
                                    unsigned scale_shift, int32_t disp, JitReg src) {
    jb_rex(b, true, src, idx, base); jb_u8(b, 0x89U); jb_modrm_sib(b, src, base, idx, scale_shift, disp);
}
static inline void jit_lea_disp64(IvoryJitBuf *b, JitReg dst, JitReg base, int32_t disp) {
    jb_rex(b, true, dst, 0U, base); jb_u8(b, 0x8DU); jb_modrm_disp(b, dst, base, disp);
}
static inline void jit_lea_disp32(IvoryJitBuf *b, JitReg dst, JitReg base, int32_t disp) {
    jb_rex(b, false, dst, 0U, base); jb_u8(b, 0x8DU); jb_modrm_disp(b, dst, base, disp);
}
static inline void jit_lea_sib64(IvoryJitBuf *b, JitReg dst, JitReg base,
                                 JitReg idx, unsigned scale_shift, int32_t disp) {
    jb_rex(b, true, dst, idx, base); jb_u8(b, 0x8DU); jb_modrm_sib(b, dst, base, idx, scale_shift, disp);
}
static inline void jit_lea_sib32(IvoryJitBuf *b, JitReg dst, JitReg base,
                                 JitReg idx, unsigned scale_shift, int32_t disp) {
    jb_rex(b, false, dst, idx, base); jb_u8(b, 0x8DU); jb_modrm_sib(b, dst, base, idx, scale_shift, disp);
}

/* --- ALU Operations (32 & 64-bit) --- */
static inline void jit_alu_rr(IvoryJitBuf *b, bool w64, uint8_t op, JitReg dst, JitReg src) {
    jb_rex(b, w64, src, 0U, dst); jb_u8(b, op); jb_modrm_rr(b, src, dst);
}
static inline void jit_alu_ri(IvoryJitBuf *b, bool w64, unsigned ext, JitReg dst, int32_t imm) {
    jb_rex(b, w64, 0U, 0U, dst);
    if (imm >= -128 && imm <= 127) {
        jb_u8(b, 0x83U); jb_modrm_rr(b, ext, dst); jb_u8(b, (uint8_t)(int8_t)imm);
    } else {
        jb_u8(b, 0x81U); jb_modrm_rr(b, ext, dst); jb_u32(b, (uint32_t)imm);
    }
}
static inline void jit_alu_rm(IvoryJitBuf *b, bool w64, uint8_t op, JitReg dst, JitReg base, int32_t disp) {
    jb_rex(b, w64, dst, 0U, base); jb_u8(b, op); jb_modrm_disp(b, dst, base, disp);
}
static inline void jit_alu_mr(IvoryJitBuf *b, bool w64, uint8_t op, JitReg base, int32_t disp, JitReg src) {
    jb_rex(b, w64, src, 0U, base); jb_u8(b, op); jb_modrm_disp(b, src, base, disp);
}
static inline void jit_add_rr64(IvoryJitBuf *b, JitReg d, JitReg s) { jit_alu_rr(b, true,  0x01U, d, s); }
static inline void jit_add_rr32(IvoryJitBuf *b, JitReg d, JitReg s) { jit_alu_rr(b, false, 0x01U, d, s); }
static inline void jit_sub_rr64(IvoryJitBuf *b, JitReg d, JitReg s) { jit_alu_rr(b, true,  0x29U, d, s); }
static inline void jit_sub_rr32(IvoryJitBuf *b, JitReg d, JitReg s) { jit_alu_rr(b, false, 0x29U, d, s); }
static inline void jit_and_rr64(IvoryJitBuf *b, JitReg d, JitReg s) { jit_alu_rr(b, true,  0x21U, d, s); }
static inline void jit_and_rr32(IvoryJitBuf *b, JitReg d, JitReg s) { jit_alu_rr(b, false, 0x21U, d, s); }
static inline void jit_or_rr64(IvoryJitBuf *b, JitReg d, JitReg s)  { jit_alu_rr(b, true,  0x09U, d, s); }
static inline void jit_or_rr32(IvoryJitBuf *b, JitReg d, JitReg s)  { jit_alu_rr(b, false, 0x09U, d, s); }
static inline void jit_xor_rr64(IvoryJitBuf *b, JitReg d, JitReg s) { jit_alu_rr(b, true,  0x31U, d, s); }
static inline void jit_xor_rr32(IvoryJitBuf *b, JitReg d, JitReg s) { jit_alu_rr(b, false, 0x31U, d, s); }
static inline void jit_cmp_rr64(IvoryJitBuf *b, JitReg a, JitReg c) { jit_alu_rr(b, true,  0x39U, a, c); }
static inline void jit_cmp_rr32(IvoryJitBuf *b, JitReg a, JitReg c) { jit_alu_rr(b, false, 0x39U, a, c); }
static inline void jit_test_rr64(IvoryJitBuf *b, JitReg a, JitReg c){ jit_alu_rr(b, true,  0x85U, a, c); }
static inline void jit_test_rr32(IvoryJitBuf *b, JitReg a, JitReg c){ jit_alu_rr(b, false, 0x85U, a, c); }

static inline void jit_add_ri64(IvoryJitBuf *b, JitReg d, int32_t i) { jit_alu_ri(b, true,  0U, d, i); }
static inline void jit_add_ri32(IvoryJitBuf *b, JitReg d, int32_t i) { jit_alu_ri(b, false, 0U, d, i); }
static inline void jit_or_ri64(IvoryJitBuf *b, JitReg d, int32_t i)  { jit_alu_ri(b, true,  1U, d, i); }
static inline void jit_or_ri32(IvoryJitBuf *b, JitReg d, int32_t i)  { jit_alu_ri(b, false, 1U, d, i); }
static inline void jit_and_ri64(IvoryJitBuf *b, JitReg d, int32_t i) { jit_alu_ri(b, true,  4U, d, i); }
static inline void jit_and_ri32(IvoryJitBuf *b, JitReg d, int32_t i) { jit_alu_ri(b, false, 4U, d, i); }
static inline void jit_sub_ri64(IvoryJitBuf *b, JitReg d, int32_t i) { jit_alu_ri(b, true,  5U, d, i); }
static inline void jit_sub_ri32(IvoryJitBuf *b, JitReg d, int32_t i) { jit_alu_ri(b, false, 5U, d, i); }
static inline void jit_xor_ri32(IvoryJitBuf *b, JitReg d, int32_t i) { jit_alu_ri(b, false, 6U, d, i); }
static inline void jit_cmp_ri64(IvoryJitBuf *b, JitReg d, int32_t i) { jit_alu_ri(b, true,  7U, d, i); }
static inline void jit_cmp_ri32(IvoryJitBuf *b, JitReg d, int32_t i) { jit_alu_ri(b, false, 7U, d, i); }

static inline void jit_test_ri32(IvoryJitBuf *b, JitReg r, uint32_t imm) {
    jb_rex(b, false, 0U, 0U, r); jb_u8(b, 0xF7U); jb_modrm_rr(b, 0U, r); jb_u32(b, imm);
}
static inline void jit_not_r32(IvoryJitBuf *b, JitReg r) {
    jb_rex(b, false, 0U, 0U, r); jb_u8(b, 0xF7U); jb_modrm_rr(b, 2U, r);
}
static inline void jit_neg_r32(IvoryJitBuf *b, JitReg r) {
    jb_rex(b, false, 0U, 0U, r); jb_u8(b, 0xF7U); jb_modrm_rr(b, 3U, r);
}
static inline void jit_cmp_mi8(IvoryJitBuf *b, JitReg base, int32_t disp, uint8_t imm) {
    jb_rex(b, false, 0U, 0U, base); jb_u8(b, 0x80U); jb_modrm_disp(b, 7U, base, disp); jb_u8(b, imm);
}
static inline void jit_cmp_mi32(IvoryJitBuf *b, JitReg base, int32_t disp, int32_t imm) {
    jb_rex(b, false, 0U, 0U, base);
    if (imm >= -128 && imm <= 127) {
        jb_u8(b, 0x83U); jb_modrm_disp(b, 7U, base, disp); jb_u8(b, (uint8_t)(int8_t)imm);
    } else {
        jb_u8(b, 0x81U); jb_modrm_disp(b, 7U, base, disp); jb_u32(b, (uint32_t)imm);
    }
}
static inline void jit_test_mi32(IvoryJitBuf *b, JitReg base, int32_t disp, uint32_t imm) {
    jb_rex(b, false, 0U, 0U, base); jb_u8(b, 0xF7U); jb_modrm_disp(b, 0U, base, disp); jb_u32(b, imm);
}
static inline void jit_add_mr64(IvoryJitBuf *b, JitReg base, int32_t disp, JitReg src) {
    jit_alu_mr(b, true, 0x01U, base, disp, src);
}
static inline void jit_sub_rm32(IvoryJitBuf *b, JitReg dst, JitReg base, int32_t disp) {
    jit_alu_rm(b, false, 0x2BU, dst, base, disp);
}
static inline void jit_add_rm32(IvoryJitBuf *b, JitReg dst, JitReg base, int32_t disp) {
    jit_alu_rm(b, false, 0x03U, dst, base, disp);
}
static inline void jit_xor_rm32(IvoryJitBuf *b, JitReg dst, JitReg base, int32_t disp) {
    jit_alu_rm(b, false, 0x33U, dst, base, disp);
}
static inline void jit_cmp_rm32(IvoryJitBuf *b, JitReg r, JitReg base, int32_t disp) {
    jit_alu_rm(b, false, 0x3BU, r, base, disp);
}
static inline void jit_cmov_rr64(IvoryJitBuf *b, JitCC cc, JitReg dst, JitReg src) {
    jb_rex(b, true, dst, 0U, src); jb_u8(b, 0x0FU); jb_u8(b, (uint8_t)(0x40U | cc));
    jb_modrm_rr(b, dst, src);
}

/* --- Shifts, Bit Tests & BMI2 (x86-64-v3) --- */
static inline void jit_shift_ri(IvoryJitBuf *b, bool w64, unsigned ext, JitReg r, uint8_t cnt) {
    jb_rex(b, w64, 0U, 0U, r);
    if (cnt == 1U) {
        jb_u8(b, 0xD1U); jb_modrm_rr(b, ext, r);
    } else {
        jb_u8(b, 0xC1U); jb_modrm_rr(b, ext, r); jb_u8(b, cnt);
    }
}
static inline void jit_shl_ri64(IvoryJitBuf *b, JitReg r, uint8_t c) { jit_shift_ri(b, true,  4U, r, c); }
static inline void jit_shr_ri64(IvoryJitBuf *b, JitReg r, uint8_t c) { jit_shift_ri(b, true,  5U, r, c); }
static inline void jit_sar_ri64(IvoryJitBuf *b, JitReg r, uint8_t c) { jit_shift_ri(b, true,  7U, r, c); }
static inline void jit_shl_ri32(IvoryJitBuf *b, JitReg r, uint8_t c) { jit_shift_ri(b, false, 4U, r, c); }
static inline void jit_shr_ri32(IvoryJitBuf *b, JitReg r, uint8_t c) { jit_shift_ri(b, false, 5U, r, c); }
static inline void jit_sar_ri32(IvoryJitBuf *b, JitReg r, uint8_t c) { jit_shift_ri(b, false, 7U, r, c); }
static inline void jit_rol_r32_cl(IvoryJitBuf *b, JitReg r) {
    jb_rex(b, false, 0U, 0U, r); jb_u8(b, 0xD3U); jb_modrm_rr(b, 0U, r);
}

static inline void jit_bt_rr64(IvoryJitBuf *b, JitReg val, JitReg bit) {
    jb_rex(b, true, bit, 0U, val); jb_u8(b, 0x0FU); jb_u8(b, 0xA3U); jb_modrm_rr(b, bit, val);
}
static inline void jit_bt_rr32(IvoryJitBuf *b, JitReg val, JitReg bit) {
    jb_rex(b, false, bit, 0U, val); jb_u8(b, 0x0FU); jb_u8(b, 0xA3U); jb_modrm_rr(b, bit, val);
}
static inline void jit_bt_ri64(IvoryJitBuf *b, JitReg val, uint8_t bit) {
    jb_rex(b, true, 0U, 0U, val); jb_u8(b, 0x0FU); jb_u8(b, 0xBAU); jb_modrm_rr(b, 4U, val); jb_u8(b, bit);
}
static inline void jit_bt_mr32(IvoryJitBuf *b, JitReg base, int32_t disp, JitReg bit) {
    jb_rex(b, false, bit, 0U, base); jb_u8(b, 0x0FU); jb_u8(b, 0xA3U); jb_modrm_disp(b, bit, base, disp);
}
static inline void jit_bts_mr64_sib(IvoryJitBuf *b, JitReg base, JitReg idx,
                                    unsigned scale_shift, int32_t disp, JitReg bit) {
    jb_rex(b, true, bit, idx, base); jb_u8(b, 0x0FU); jb_u8(b, 0xABU);
    jb_modrm_sib(b, bit, base, idx, scale_shift, disp);
}

/* VEX3 BMI2 helpers: 0xC4, [R X B mmmmm], [W vvvv L pp] */
static inline void jb_vex3(IvoryJitBuf *b, bool w, unsigned r, unsigned x, unsigned rm,
                           unsigned mmmmm, unsigned vvvv, unsigned pp) {
    uint8_t b1 = (uint8_t)((((r & 8U) ? 0U : 1U) << 7) |
                           (((x & 8U) ? 0U : 1U) << 6) |
                           (((rm & 8U) ? 0U : 1U) << 5) |
                           (mmmmm & 0x1FU));
    uint8_t b2 = (uint8_t)(((w ? 1U : 0U) << 7) |
                           (((~vvvv) & 0x0FU) << 3) |
                           (pp & 3U));
    jb_u8(b, 0xC4U); jb_u8(b, b1); jb_u8(b, b2);
}

static inline void jit_shlx32(IvoryJitBuf *b, JitReg dst, JitReg src, JitReg cnt) {
    jb_vex3(b, false, dst, 0U, src, 2U, cnt, 1U); jb_u8(b, 0xF7U); jb_modrm_rr(b, dst, src);
}
static inline void jit_shrx32(IvoryJitBuf *b, JitReg dst, JitReg src, JitReg cnt) {
    jb_vex3(b, false, dst, 0U, src, 2U, cnt, 3U); jb_u8(b, 0xF7U); jb_modrm_rr(b, dst, src);
}
static inline void jit_sarx32(IvoryJitBuf *b, JitReg dst, JitReg src, JitReg cnt) {
    jb_vex3(b, false, dst, 0U, src, 2U, cnt, 2U); jb_u8(b, 0xF7U); jb_modrm_rr(b, dst, src);
}
static inline void jit_bzhi32(IvoryJitBuf *b, JitReg dst, JitReg src, JitReg cnt) {
    jb_vex3(b, false, dst, 0U, src, 2U, cnt, 0U); jb_u8(b, 0xF5U); jb_modrm_rr(b, dst, src);
}
static inline void jit_rorx32(IvoryJitBuf *b, JitReg dst, JitReg src, uint8_t imm) {
    jb_vex3(b, false, dst, 0U, src, 3U, 0U, 3U); jb_u8(b, 0xF0U); jb_modrm_rr(b, dst, src); jb_u8(b, imm);
}

/* --- Control Flow & Patching --- */
static inline uint32_t jit_jmp_rel32_ph(IvoryJitBuf *b) {
    jb_u8(b, 0xE9U);
    uint32_t p = b->pos;
    jb_u32(b, 0U);
    return p;
}
static inline uint32_t jit_call_rel32_ph(IvoryJitBuf *b) {
    jb_u8(b, 0xE8U);
    uint32_t p = b->pos;
    jb_u32(b, 0U);
    return p;
}
static inline uint32_t jit_jcc_rel32_ph(IvoryJitBuf *b, JitCC cc) {
    jb_u8(b, 0x0FU);
    jb_u8(b, (uint8_t)(0x80U | cc));
    uint32_t p = b->pos;
    jb_u32(b, 0U);
    return p;
}
static inline void jit_patch_rel32(IvoryJitBuf *b, uint32_t patch_pos, uint32_t target_pos) {
    if (patch_pos + 4U <= b->cap) {
        int32_t rel = (int32_t)((int64_t)target_pos - (int64_t)(patch_pos + 4U));
        memcpy(&b->buf[patch_pos], &rel, 4U);
    }
}
static inline void jit_jmp_r(IvoryJitBuf *b, JitReg r) {
    jb_rex(b, false, 0U, 0U, r); jb_u8(b, 0xFFU); jb_modrm_rr(b, 4U, r);
}
static inline void jit_call_r(IvoryJitBuf *b, JitReg r) {
    jb_rex(b, false, 0U, 0U, r); jb_u8(b, 0xFFU); jb_modrm_rr(b, 2U, r);
}

#ifdef __cplusplus
}
#endif

#endif /* IVORY_JIT_X64_H */
