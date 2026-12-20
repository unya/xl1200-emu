/*
 * SPDX-License-Identifier: MIT
 *
 * cpu_zen4_loop.S — OS-Independent x86-64 Zen 4 Assembly Hot Loop (SysV + Win64)
 *
 * From-scratch assembly implementation documented from:
 *   - emu/include/{ivory_hw.h,ivory_emu.h,ivory_asm_offsets.h}
 *   - emu/src/asm_abi.h
 *   - docs/cpu-acceleration-plan.md
 *
 * Universal non-volatile GPR assignment (identical on Linux SysV & Windows x64):
 *   %rbx  : IvoryCpu *cpu
 *   %rbp  : const IvoryDecodedSlot *ip
 *   %r12  : write-through TOS IvoryWord (mirrored in cpu->stack_cache[sp & 127])
 *   %r13d : sp_vma (uint32_t)
 *   %r14d : fp_vma (uint32_t)
 *   %r15  : .L_disp_tbl (512 x 32-bit signed offsets in .rodata/.rdata, 0 relocs)
 *
 * Scratch GPRs (all caller-saved after Win64 prologue pushes %rdi/%rsi):
 *   %rax, %rcx, %rdx, %rsi, %rdi, %r8, %r9, %r10, %r11 (ZERO XMM registers used!)
 */

#include "ivory_asm_offsets.h"
#include "asm_abi.h"

#if defined(__x86_64__) && !defined(IVORY_FORCE_PORTABLE)


#include "asm_x64/macros.inc"

/* ========================================================================== *
 * ENTRY POINT: IvoryStatus ivory_cpu_run_zen4_asm(IvoryAsmLoopCtx *ctx)      *
 * ========================================================================== */

ABI_FUNC_BEGIN ivory_cpu_run_zen4_asm
    movq    ABI_ARG0, ASM_STK_CTX
    movq    CTX_OFF_CPU(ABI_ARG0), %rbx
    movq    CTX_OFF_IP(ABI_ARG0), %rbp
    movq    CTX_OFF_REM_BUDGET(ABI_ARG0), %rax
    movq    %rax, ASM_STK_BUDGET
    movq    CTX_OFF_SLOTS_BASE(ABI_ARG0), %rax
    movq    %rax, ASM_STK_SLOTS

    movl    CPU_OFF_SP(%rbx), %r13d
    movl    CPU_OFF_FP(%rbx), %r14d
    movq    CPU_OFF_SCRATCHPAD(%rbx), %r12
    leaq    .L_disp_tbl(%rip), %r15

    cmpq    $0, ASM_STK_BUDGET
    je      .L_exit_budget

    /* Initial dispatch */
    movq    (%rbp), %rdx
    movzwl  %dx, %eax
    movslq  (%r15,%rax,4), %rcx
    addq    %r15, %rcx
    jmp     *%rcx


#include "asm_x64/hot_ops.inc"
#include "asm_x64/phase4_ops.inc"
#include "asm_x64/wave2_mem_ops.inc"
#include "asm_x64/wave2_alu_ops.inc"
#include "asm_x64/stage1_ops.inc"
#include "asm_x64/super_ops.inc"

/* ========================================================================== *
 * IN-ASM 64-ENTRY L0 DECODED PAGE SWITCHER (eliminates cross-page C exits)   *
 * ========================================================================== */

    .p2align 4
.L_jump_target_pc_step_chk_irq:
    /* Input: %eax = target_vma, %ecx = target_phase (0 or 1) */
    decq    ASM_STK_BUDGET
    jz      .L_l0_miss_budget
    movl    CPU_OFF_CR(%rbx), %r8d
    testl   $0x00400000, %r8d       /* CR.call_started */
    jnz     .L_switch_page_or_dispatch
    testl   $0x38000000, %r8d       /* trace_pending | call_trace | instr_trace */
    jnz     .L_l0_miss_branch
    testl   $1, CPU_OFF_PREEMPT_REG(%rbx)
    jnz     .L_l0_miss_branch
    movq    ASM_STK_CTX, %rdi
    movq    CTX_OFF_IRQ_ACTIVE_PTR(%rdi), %r8
    cmpl    $0, (%r8)
    jne     .L_l0_miss_branch
    jmp     .L_switch_page_or_dispatch

    .p2align 4
.L_jump_target_pc_step:
    decq    ASM_STK_BUDGET
    jz      .L_l0_miss_budget

.L_switch_page_or_dispatch:
    /* Input: %eax = target_vma, %ecx = target_phase (0 or 1); budget already updated */
    movq    ASM_STK_CTX, %rdi
    movl    %eax, %r8d
    andl    $-256, %r8d
    cmpl    CTX_OFF_PAGE_BASE_VMA(%rdi), %r8d
    jne     .L_switch_page_l0
    andl    $0xFF, %eax
    leal    (%ecx,%eax,2), %eax
    movq    ASM_STK_SLOTS, %r10
    leaq    (%r10,%rax,8), %rbp
    movq    (%rbp), %rdx
    movzwl  %dx, %eax
    movslq  (%r15,%rax,4), %rcx
    addq    %r15, %rcx
    jmp     *%rcx

.L_switch_page_l0:
    movl    %eax, %r8d
    shrl    $8, %r8d                /* vpn */
    movl    %r8d, %r9d
    andl    $ASM_L0_PAGES_MASK, %r9d
    shlq    $4, %r9
    addq    CTX_OFF_L0_PAGES(%rdi), %r9
    cmpl    %r8d, ASM_L0_ENTRY_OFF_VPN(%r9)
    jne     .L_l0_miss_branch
    movl    CTX_OFF_L0_GEN(%rdi), %r10d
    cmpl    %r10d, ASM_L0_ENTRY_OFF_GEN(%r9)
    jne     .L_l0_miss_branch
    /* L0 HIT: switch dpage/slots_base/page_base_vma directly inside ASM! */
    movq    ASM_L0_ENTRY_OFF_DPAGE(%r9), %r10
    movq    %r10, CTX_OFF_DPAGE(%rdi)
    leaq    DPAGE_OFF_SLOTS(%r10), %r10
    movq    %r10, CTX_OFF_SLOTS_BASE(%rdi)
    movq    %r10, ASM_STK_SLOTS
    shll    $8, %r8d
    movl    %r8d, CTX_OFF_PAGE_BASE_VMA(%rdi)
    andl    $0xFF, %eax
    leal    (%ecx,%eax,2), %eax
    leaq    (%r10,%rax,8), %rbp
    movq    (%rbp), %rdx
    movzwl  %dx, %eax
    movslq  (%r15,%rax,4), %rcx
    addq    %r15, %rcx
    jmp     *%rcx

.L_l0_miss_budget:
    movl    $ASM_EXIT_BUDGET, %esi
    jmp     .L_l0_miss_store_pc
.L_l0_miss_branch:
    movl    $ASM_EXIT_BRANCH_OUT, %esi
.L_l0_miss_store_pc:
    addl    $ASM_DTP_EVEN_PC, %ecx
    shlq    $32, %rcx
    movl    %eax, %eax
    orq     %rcx, %rax
    movq    %rax, CPU_OFF_PC(%rbx)
    jmp     .L_exit_with_pc_set

/* ========================================================================== *
 * SLOW-PATH C TRAMPOLINE & LOOP EXITS                                        *
 * ========================================================================== */

    .p2align 4
.L_slow_trampoline:
    /* Flush executed steps + pinned regs + exact PC/current_instruction to C */
    movq    ASM_STK_CTX, %rdi
    movq    CTX_OFF_REM_BUDGET(%rdi), %rax
    movq    ASM_STK_BUDGET, %rcx
    subq    %rcx, %rax              /* done = old_rem_budget - cur_rem_budget */
    addq    %rax, CTX_OFF_EXECUTED(%rdi)
    addq    %rax, CPU_OFF_INSTR_COUNT(%rbx)
    addq    %rax, CPU_OFF_CYCLE_COUNT(%rbx)
    movq    %rcx, CTX_OFF_REM_BUDGET(%rdi)

    /* Compute slot_idx = (ip - slots_base) >> 3 */
    movq    %rbp, %rax
    subq    ASM_STK_SLOTS, %rax
    shrq    $3, %rax                /* slot_idx in %eax (0..511) */
    movl    %eax, %r8d              /* save slot_idx */

    /* Materialize cpu->pc & cpu->d_pc */
    movl    %eax, %ecx
    shrl    $1, %ecx                /* word_off = slot_idx >> 1 */
    movl    CTX_OFF_PAGE_BASE_VMA(%rdi), %r9d
    addl    %ecx, %r9d              /* vma = page_base_vma + word_off */
    movl    %eax, %r10d
    andl    $1, %r10d
    addl    $ASM_DTP_EVEN_PC, %r10d
    shlq    $32, %r10
    orq     %r10, %r9
    movq    %r9, CPU_OFF_PC(%rbx)
    movq    %r9, CPU_OFF_D_PC(%rbx)

    /* Materialize cpu->current_instruction = dpage->raw_page[word_off] & IVORY_WORD_MASK */
    movq    CTX_OFF_DPAGE(%rdi), %r9
    movq    DPAGE_OFF_RAW_PAGE(%r9), %r9
    movq    (%r9,%rcx,8), %r9
    movabsq $ASM_WORD_MASK, %r10
    andq    %r10, %r9
    movq    %r9, CPU_OFF_CUR_INSTR(%rbx)

    /* Flush SP, macro_sp (pre-insn!), FP, TOS scratchpad, ctx->ip */
    movabsq $ASM_TAG_LOCATIVE_HI, %r10
    movl    %r13d, %r9d
    orq     %r10, %r9
    movq    %r9, CPU_OFF_SP(%rbx)
    movq    %r9, CPU_OFF_MACRO_SP(%rbx)
    movq    %r9, CTX_OFF_PRE_INSN_SP(%rdi)
    movl    %r14d, %r9d
    orq     %r10, %r9
    movq    %r9, CPU_OFF_FP(%rbx)
    movq    %r12, CPU_OFF_SCRATCHPAD(%rbx)
    movq    %rbp, CTX_OFF_IP(%rdi)

    /* Call ivory_cpu_slow_trampoline(ctx, slot_idx) using pre-reserved 32B shadow space */
    movq    %rdi, ABI_ARG0
    movl    %r8d, ABI_ARG1_32
    call    ivory_cpu_slow_trampoline

    /* Check return code: ASM_TRAMP_CONTINUE (0) resumes right back in ASM */
    testl   %eax, %eax
    jnz     .L_exit_from_tramp

    movq    ASM_STK_CTX, %rdi
    movq    CTX_OFF_IP(%rdi), %rbp
    movq    CTX_OFF_REM_BUDGET(%rdi), %rax
    movq    %rax, ASM_STK_BUDGET
    movq    CTX_OFF_SLOTS_BASE(%rdi), %rax
    movq    %rax, ASM_STK_SLOTS
    movl    CPU_OFF_SP(%rbx), %r13d
    movl    CPU_OFF_FP(%rbx), %r14d
    movq    CPU_OFF_SCRATCHPAD(%rbx), %r12
    movq    (%rbp), %rdx
    movzwl  %dx, %eax
    movslq  (%r15,%rax,4), %rcx
    addq    %r15, %rcx
    jmp     *%rcx

.L_exit_from_tramp:
    movq    ASM_STK_CTX, %rdi
    movl    $ASM_EXIT_TRAMP, CTX_OFF_EXIT_REASON(%rdi)
    movl    CTX_OFF_EXIT_STATUS(%rdi), %eax
    ABI_FUNC_EPILOGUE_RET

    .p2align 4
.L_handler_page_exit:
    /* Preceding NEXT_STRIDE already decremented ASM_STK_BUDGET; switch via L0 page cache! */
    movq    %rbp, %rcx
    subq    ASM_STK_SLOTS, %rcx
    sarq    $3, %rcx                /* signed slot_idx (-1, 512, 513, or 514) */
    movq    ASM_STK_CTX, %rdi
    movl    CTX_OFF_PAGE_BASE_VMA(%rdi), %eax
    shlq    $1, %rax
    addq    %rcx, %rax              /* target_hw_pc */
    movl    %eax, %ecx
    andl    $1, %ecx                /* target_phase */
    shrq    $1, %rax
    movl    %eax, %eax              /* target_vma */
    jmp     .L_switch_page_or_dispatch

    .p2align 4
.L_exit_budget:
    movl    $ASM_EXIT_BUDGET, %esi
.L_exit_materialize_ip:
    /* Materialize cpu->pc from (page_base_vma << 1) + (ip - slots_base) / 8 (handles -1..514!) */
    movq    %rbp, %rcx
    subq    ASM_STK_SLOTS, %rcx
    sarq    $3, %rcx                /* signed slot_idx in -1..514 */
    movq    ASM_STK_CTX, %rdi
    movl    CTX_OFF_PAGE_BASE_VMA(%rdi), %eax
    shlq    $1, %rax
    addq    %rcx, %rax              /* next_hw_pc */
    movq    %rax, %rcx
    andl    $1, %ecx
    addl    $ASM_DTP_EVEN_PC, %ecx
    shlq    $32, %rcx
    shrq    $1, %rax
    movl    %eax, %eax              /* mask to exact 32-bit VMA */
    orq     %rcx, %rax
    movq    %rax, CPU_OFF_PC(%rbx)

.L_exit_with_pc_set:
    movq    ASM_STK_CTX, %rdi
    movq    CTX_OFF_REM_BUDGET(%rdi), %rax
    movq    ASM_STK_BUDGET, %rcx
    subq    %rcx, %rax
    addq    %rax, CTX_OFF_EXECUTED(%rdi)
    addq    %rax, CPU_OFF_INSTR_COUNT(%rbx)
    addq    %rax, CPU_OFF_CYCLE_COUNT(%rbx)
    movq    %rcx, CTX_OFF_REM_BUDGET(%rdi)

    movabsq $ASM_TAG_LOCATIVE_HI, %r10
    movl    %r13d, %r9d
    orq     %r10, %r9
    movq    %r9, CPU_OFF_SP(%rbx)
    movl    %r14d, %r9d
    orq     %r10, %r9
    movq    %r9, CPU_OFF_FP(%rbx)
    movq    %r12, CPU_OFF_SCRATCHPAD(%rbx)
    movq    %rbp, CTX_OFF_IP(%rdi)
    movl    %esi, CTX_OFF_EXIT_REASON(%rdi)
    movl    $0, CTX_OFF_EXIT_STATUS(%rdi)
    xorl    %eax, %eax              /* IVORY_OK = 0 */
    ABI_FUNC_EPILOGUE_RET

ABI_FUNC_END ivory_cpu_run_zen4_asm


#include "asm_x64/disp_table.inc"

#endif /* __x86_64__ && !IVORY_FORCE_PORTABLE */

ABI_GNU_STACK
