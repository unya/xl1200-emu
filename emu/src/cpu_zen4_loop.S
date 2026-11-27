/*
 * SPDX-License-Identifier: MIT
 *
 * cpu_zen4_loop.S — OS-Independent x86-64 Zen 4 Assembly Hot Loop (SysV + Win64)
 *
 * Clean-room assembly implementation derived strictly from:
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

/*
 * Fast sequential dispatch: advance ip by current slot.stride, decrement budget,
 * fetch next 8-byte IvoryDecodedSlot into %rdx, jump via relative 32-bit table.
 */
.macro NEXT_STRIDE
    movsbq  SLOT_OFF_STRIDE(%rbp), %rcx
    leaq    (%rbp,%rcx,8), %rbp
    decq    ASM_STK_BUDGET
    jz      .L_exit_budget
    movq    (%rbp), %rdx
    movzwl  %dx, %eax
    movslq  (%r15,%rax,4), %rcx
    addq    %r15, %rcx
    jmp     *%rcx
.endm

/*
 * Verify new_sp = %r13d + 1 fits in stack cache without spilling:
 *   (new_sp - stack_cache_lower_bound) < 112
 *   ((new_sp ^ stack_cache_overflow_limit) & 0x7C) != 0
 * On success: %ecx = new_sp. On slow path: jumps to .L_slow_trampoline untouched.
 */
.macro CHECK_PUSH_FAST
    leal    1(%r13d), %ecx
    movl    %ecx, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $112, %r8d
    jae     .L_slow_trampoline
    movl    %ecx, %r9d
    xorl    CPU_OFF_SC_OVERFLOW(%rbx), %r9d
    testl   $0x7C, %r9d
    jz      .L_slow_trampoline
.endm

.macro COMMIT_PUSH val_reg
    movl    %ecx, %r13d
    andl    $127, %ecx
    movq    \val_reg, %r12
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%rcx,8)
.endm

/* Write %r12 to stack_cache[%r13d & 127] (caller verified %r13d in stack cache) */
.macro WRITE_THROUGH_TOS
    movl    %r13d, %ecx
    andl    $127, %ecx
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%rcx,8)
.endm

/*
 * Resolve Format-1 address operand (FP/LP/SP-idx; rejects IMM & SP|0 -> slow path).
 * Input: %edx = 18-bit halfword (slot.imm).
 * Output: %eax = ea_vma (verified inside stack cache!).
 * Clobbers: %ecx, %edi, %r8d.
 */
.macro RESOLVE_EA_IN_SC
    movl    %edx, %ecx
    shrl    $8, %ecx
    andl    $3, %ecx
    movzbl  %dl, %edi
    cmpl    $0, %ecx
    je      1f
    cmpl    $1, %ecx
    je      2f
    cmpl    $2, %ecx
    jne     .L_slow_trampoline
    testl   %edi, %edi
    jz      .L_slow_trampoline
    leal    -255(%r13d,%edi), %eax
    jmp     3f
1:
    leal    (%r14d,%edi), %eax
    jmp     3f
2:
    movl    CPU_OFF_LP(%rbx), %eax
    addl    %edi, %eax
3:
    movl    %eax, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_slow_trampoline
.endm

/*
 * Resolve Format-1 value operand (FP/LP/SP-idx/SP-pop/IMM).
 * Input: %edx = 18-bit halfword (slot.imm).
 * Output:
 *   %r10  = operand IvoryWord
 *   %r11d = 1 if SP-pop (mode==2 && off==0), else 0
 * Never mutates %r13d or stack_cache. Clobbers: %eax, %ecx, %edi, %r8.
 */
.macro RESOLVE_VAL_OP signed_imm
    movl    %edx, %ecx
    shrl    $8, %ecx
    andl    $3, %ecx
    movzbl  %dl, %edi
    xorl    %r11d, %r11d
    cmpl    $3, %ecx
    je      4f
    cmpl    $0, %ecx
    je      1f
    cmpl    $1, %ecx
    je      2f
    /* mode == 2 (SP) */
    testl   %edi, %edi
    jnz     3f
    /* SP-pop: verify cur_sp in stack cache, operand = %r12 */
    movl    %r13d, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_slow_trampoline
    movq    %r12, %r10
    movl    $1, %r11d
    jmp     5f
3:
    leal    -255(%r13d,%edi), %eax
    jmp     6f
1:
    leal    (%r14d,%edi), %eax
    jmp     6f
2:
    movl    CPU_OFF_LP(%rbx), %eax
    addl    %edi, %eax
6:
    movl    %eax, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_slow_trampoline
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %r10
    jmp     5f
4:
.if \signed_imm
    movsbl  %dl, %eax
    movl    %eax, %eax          /* zero-extend 32-bit two's complement payload */
.else
    movl    %edi, %eax
.endif
    movabsq $ASM_TAG_FIXNUM_HI, %r8
    leaq    (%rax,%r8), %r10
5:
.endm

/*
 * Common binary popping result commit:
 *   If %r11d == 0 (non-SP-pop): replace TOS at %r13d with \res_reg.
 *   If %r11d != 0 (SP-pop):     decrement %r13d by 1 and write \res_reg at new %r13d.
 * Caller already verified cur_sp (and cur_sp - 1 when %r11d != 0) are in stack cache!
 */
.macro COMMIT_BIN_POP res_reg
    subl    %r11d, %r13d
    movq    \res_reg, %r12
    WRITE_THROUGH_TOS
.endm

/*
 * Load binary operands (arg1 in %r9, arg2 in %r10) for binary popping op:
 *   Verifies cur_sp in stack cache, and (cur_sp - 1) in stack cache if SP-pop!
 */
.macro LOAD_BIN_ARGS signed_imm
    RESOLVE_VAL_OP \signed_imm
    movl    %r13d, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_slow_trampoline
    testl   %r11d, %r11d
    jnz     7f
    movq    %r12, %r9
    jmp     8f
7:
    cmpl    $1, %r8d
    jb      .L_slow_trampoline
    leal    -1(%r13d), %eax
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %r9
8:
.endm

/*
 * Fast Zone-31 RAM / Boot PROM non-forwarding IVORY_MEM_DATA_READ:
 *   Input:  %eax = vma (uint32_t)
 *   Output: %r10 = 40-bit word (original CDR preserved), updates cpu->memory_data.
 *   Preserves: %rcx, %rdx, %rsi, %rdi, %r11. Clobbers: %rax, %r8, %r9.
 *   Bails to .L_slow_trampoline on non-Zone-31, stack-cache overlap, out-of-range,
 *   or DTP < 8 || DTP == DTP_GC_FORWARD (37).
 */
.macro READ_Z31_DATA_FAST
    cmpl    $0xF8000000, %eax
    jb      .L_slow_trampoline
    movl    %eax, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jb      .L_slow_trampoline
    andl    $0x07FFFFFF, %eax
    movq    CPU_OFF_MEM(%rbx), %r8
    testq   %r8, %r8
    jz      .L_slow_trampoline
    cmpl    MEM_OFF_RAM_WORDS(%r8), %eax
    jae     .L_z31_prom_\@
    movq    MEM_OFF_RAM(%r8), %r9
    testq   %r9, %r9
    jz      .L_slow_trampoline
    movq    (%r9,%rax,8), %r10
    jmp     .L_z31_check_\@
.L_z31_prom_\@:
    subl    $0x07FE0000, %eax
    cmpl    $0x40, %eax
    jb      .L_slow_trampoline
    cmpl    MEM_OFF_BOOT_PROM_WORDS(%r8), %eax
    jae     .L_slow_trampoline
    movq    MEM_OFF_BOOT_PROM(%r8), %r9
    testq   %r9, %r9
    jz      .L_slow_trampoline
    movq    (%r9,%rax,8), %r10
.L_z31_check_\@:
    movabsq $ASM_WORD_MASK, %r9
    andq    %r9, %r10
    movq    %r10, %r9
    shrq    $32, %r9
    andl    $0x3F, %r9d
    cmpl    $8, %r9d
    jb      .L_slow_trampoline
    cmpl    $ASM_DTP_GC_FORWARD, %r9d
    je      .L_slow_trampoline
    movq    %r10, CPU_OFF_MEMORY_DATA(%rbx)
.endm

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

/* ========================================================================== *
 * HOT INLINED OPCODE HANDLERS                                                *
 * ========================================================================== */

    .p2align 4
.L_op_noop:
    NEXT_STRIDE

    .p2align 4
.L_fw_push_const:
    /* Fullword inline constant: CDR=0, DTP=slot.aux (bits 31:24 of %rdx), ptr=slot.imm (%rdx>>32) */
    CHECK_PUSH_FAST
    movzbl  SLOT_OFF_AUX(%rbp), %eax
    shlq    $32, %rax
    shrq    $32, %rdx
    orq     %rdx, %rax
    COMMIT_PUSH %rax
    NEXT_STRIDE

    .p2align 4
.L_op_push:
    shrq    $32, %rdx               /* %edx = 18-bit halfword */
    RESOLVE_VAL_OP 0                /* OP_PUSH uses UNSIGNED immediate */
    movabsq $0x0000003FFFFFFFFF, %rax
    andq    %rax, %r10              /* clear CDR code to IVORY_CDR_NEXT (0) */
    testl   %r11d, %r11d
    jnz     .L_op_push_sp_pop
    CHECK_PUSH_FAST
    COMMIT_PUSH %r10
    NEXT_STRIDE
.L_op_push_sp_pop:
    /* SP-pop then push: net effect updates TOS with CDR=0 */
    movq    %r10, %r12
    WRITE_THROUGH_TOS
    NEXT_STRIDE

    .p2align 4
.L_op_pop:
    shrq    $32, %rdx
    RESOLVE_EA_IN_SC                /* %eax = ea (verified in stack cache) */
    movl    %r13d, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_slow_trampoline
    cmpl    $1, %r8d                /* ensure next_sp = cur_sp - 1 is also in stack cache */
    jb      .L_slow_trampoline
    decl    %r13d
    andl    $127, %eax
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%rax,8)
    /* Reload %r12 from new TOS (handles ea == new_sp cleanly!) */
    movl    %r13d, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r12
    NEXT_STRIDE

    .p2align 4
.L_op_movem:
    shrq    $32, %rdx
    RESOLVE_EA_IN_SC                /* %eax = ea (verified in stack cache) */
    movl    %r13d, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_slow_trampoline
    andl    $127, %eax
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%rax,8)
    NEXT_STRIDE

    .p2align 4
.L_op_push_address:
    shrq    $32, %rdx
    RESOLVE_EA_IN_SC                /* %eax = ea */
    CHECK_PUSH_FAST                 /* %ecx = new_sp */
    movabsq $ASM_TAG_LOCATIVE_HI, %r8
    leaq    (%rax,%r8), %rax
    COMMIT_PUSH %rax
    NEXT_STRIDE

    .p2align 4
.L_op_push_address_sp_rel:
    shrq    $32, %rdx
    RESOLVE_VAL_OP 0                /* UNSIGNED imm; operand in %r10, is_sp_pop in %r11d */
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    /* addr = sp_initial - arg.pointer - 1 */
    movl    %r13d, %eax
    subl    %r10d, %eax
    decl    %eax
    movabsq $ASM_TAG_LOCATIVE_HI, %r8
    leaq    (%rax,%r8), %rax
    testl   %r11d, %r11d
    jnz     .L_op_push_addr_sp_pop
    CHECK_PUSH_FAST
    COMMIT_PUSH %rax
    NEXT_STRIDE
.L_op_push_addr_sp_pop:
    movq    %rax, %r12
    WRITE_THROUGH_TOS
    NEXT_STRIDE

    .p2align 4
.L_op_set_sp_to_addr:
    shrq    $32, %rdx
    RESOLVE_EA_IN_SC                /* %eax = ea (verified in stack cache) */
    movl    %eax, %r13d
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %r12
    NEXT_STRIDE

    .p2align 4
.L_op_set_sp_to_addr_save_tos:
    shrq    $32, %rdx
    RESOLVE_EA_IN_SC                /* %eax = ea (verified in stack cache) */
    movl    %r13d, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_slow_trampoline
    movl    %eax, %r13d
    andl    $127, %eax
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%rax,8)
    NEXT_STRIDE

/* --- Branches (Unconditional & 16 Conditional Variants 0060..0077) --- */

    .p2align 4
.L_op_branch:
    shrq    $32, %rdx
    sall    $22, %edx
    sarl    $22, %edx               /* signed 10-bit delta in %edx */
    movq    %rbp, %rax
    subq    ASM_STK_SLOTS, %rax
    sarq    $3, %rax                /* cur_slot in %eax */
    addl    %edx, %eax              /* next_slot in %eax */
    cmpl    $512, %eax              /* unsigned check: 0 <= next_slot < 512 */
    jae     .L_branch_out_of_page
    movq    ASM_STK_SLOTS, %rcx
    leaq    (%rcx,%rax,8), %rbp
    decq    ASM_STK_BUDGET
    jz      .L_exit_budget
    /* Backward branch: check deferred async interrupts / preempt / trace */
    testl   %edx, %edx
    js      .L_check_back_irq
.L_dispatch_after_branch:
    movq    (%rbp), %rdx
    movzwl  %dx, %eax
    movslq  (%r15,%rax,4), %rcx
    addq    %r15, %rcx
    jmp     *%rcx

.L_check_back_irq:
    movl    CPU_OFF_CR(%rbx), %ecx
    testl   $0x00400000, %ecx       /* CR.call_started */
    jnz     .L_dispatch_after_branch
    testl   $0x08000000, %ecx       /* CR.trace_pending */
    jnz     .L_exit_budget
    testl   $1, CPU_OFF_PREEMPT_REG(%rbx)
    jnz     .L_exit_budget
    movq    ASM_STK_CTX, %rcx
    movq    CTX_OFF_IRQ_ACTIVE_PTR(%rcx), %rcx
    cmpl    $0, (%rcx)
    jne     .L_exit_budget
    jmp     .L_dispatch_after_branch

.L_branch_out_of_page:
    /* Target PC from signed next_slot (%eax); switch via L0 page cache without leaving ASM */
    movslq  %eax, %rcx              /* signed next_slot */
    movq    ASM_STK_CTX, %rdi
    movl    CTX_OFF_PAGE_BASE_VMA(%rdi), %eax
    shlq    $1, %rax
    addq    %rcx, %rax              /* target_hw_pc */
    movl    %eax, %ecx
    andl    $1, %ecx                /* target_phase (0 or 1) */
    shrq    $1, %rax
    movl    %eax, %eax              /* target_vma */
    testl   %edx, %edx
    js      .L_jump_target_pc_step_chk_irq
    jmp     .L_jump_target_pc_step

    .p2align 4
.L_op_branch_cond:
    /* %eax = opcode (0060..0077), %rdx = slot */
    movl    %r13d, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_slow_trampoline

    /* is_true = (tos.dtp != DTP_NIL) */
    movq    %r12, %rcx
    shrq    $32, %rcx
    andl    $0x3F, %ecx
    cmpl    $ASM_DTP_NIL, %ecx
    setne   %r9b                    /* %r9b = is_true (0 or 1) */
    movl    %eax, %ecx
    shrl    $3, %ecx
    andl    $1, %ecx                /* 0 = BRANCH_TRUE, 1 = BRANCH_FALSE */
    xorb    %cl, %r9b               /* %r9b = taken (1 if taken, 0 if fallthrough) */

    shrq    $32, %rdx
    sall    $22, %edx
    sarl    $22, %edx               /* signed 10-bit delta in %edx */

    /* If taken && delta == 0 -> BRANCH_DOT_ERROR trap via C slow path */
    testb   %r9b, %r9b
    jz      .L_bc_not_taken
    testl   %edx, %edx
    jz      .L_slow_trampoline

    /* Compute taken_pops = 1 + ((op >> 1) & 1) - ((op >> 2) & 1) */
    movl    %eax, %ecx
    shrl    $1, %ecx
    andl    $1, %ecx
    incl    %ecx
    shrl    $2, %eax
    andl    $1, %eax
    subl    %eax, %ecx              /* pops in %ecx (0, 1, or 2) */
    jz      .L_bc_do_jump
    cmpl    %ecx, %r8d              /* ensure (cur_sp - sc_lower) >= pops */
    jb      .L_slow_trampoline
    subl    %ecx, %r13d
    movl    %r13d, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r12

.L_bc_do_jump:
    movq    %rbp, %rax
    subq    ASM_STK_SLOTS, %rax
    sarq    $3, %rax
    addl    %edx, %eax
    cmpl    $512, %eax
    jae     .L_branch_out_of_page
    movq    ASM_STK_SLOTS, %rcx
    leaq    (%rcx,%rax,8), %rbp
    decq    ASM_STK_BUDGET
    jz      .L_exit_budget
    testl   %edx, %edx
    js      .L_check_back_irq
    jmp     .L_dispatch_after_branch

.L_bc_not_taken:
    /* Compute else_pops = 1 + (op & 1) - ((op >> 2) & 1) */
    movl    %eax, %ecx
    andl    $1, %ecx
    incl    %ecx
    shrl    $2, %eax
    andl    $1, %eax
    subl    %eax, %ecx              /* pops in %ecx (0, 1, or 2) */
    jz      .L_bc_fallthrough
    cmpl    %ecx, %r8d
    jb      .L_slow_trampoline
    subl    %ecx, %r13d
    movl    %r13d, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r12
.L_bc_fallthrough:
    NEXT_STRIDE

/* --- Fast Unary Predicates & Tag Ops --- */

    .p2align 4
.L_op_zerop:
    shrq    $32, %rdx
    RESOLVE_VAL_OP 1
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movabsq $ASM_WORD_NIL, %rax
    movabsq $ASM_WORD_T, %r8
    testl   %r10d, %r10d
    cmoveq  %r8, %rax
.L_unary_commit:
    testl   %r11d, %r11d
    jnz     .L_unary_commit_sp_pop
    CHECK_PUSH_FAST
    COMMIT_PUSH %rax
    NEXT_STRIDE
.L_unary_commit_sp_pop:
    movq    %rax, %r12
    WRITE_THROUGH_TOS
    NEXT_STRIDE

    .p2align 4
.L_op_minusp:
    shrq    $32, %rdx
    RESOLVE_VAL_OP 1
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movabsq $ASM_WORD_NIL, %rax
    movabsq $ASM_WORD_T, %r8
    testl   %r10d, %r10d
    cmovsq  %r8, %rax
    jmp     .L_unary_commit

    .p2align 4
.L_op_plusp:
    shrq    $32, %rdx
    RESOLVE_VAL_OP 1
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movabsq $ASM_WORD_NIL, %rax
    movabsq $ASM_WORD_T, %r8
    cmpl    $0, %r10d
    cmovgq  %r8, %rax
    jmp     .L_unary_commit

    .p2align 4
.L_op_endp:
    shrq    $32, %rdx
    RESOLVE_VAL_OP 1
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_NIL, %eax
    je      .L_endp_true
    cmpl    $ASM_DTP_LIST, %eax
    je      .L_endp_false
    cmpl    $ASM_DTP_LIST_INSTANCE, %eax
    jne     .L_slow_trampoline
.L_endp_false:
    movabsq $ASM_WORD_NIL, %rax
    jmp     .L_unary_commit
.L_endp_true:
    movabsq $ASM_WORD_T, %rax
    jmp     .L_unary_commit

    .p2align 4
.L_op_tag:
    shrq    $32, %rdx
    RESOLVE_VAL_OP 1
    shrq    $32, %r10
    andl    $0xFF, %r10d            /* 8-bit tag (CDR + DTP) */
    movabsq $ASM_TAG_FIXNUM_HI, %r8
    leaq    (%r10,%r8), %rax
    jmp     .L_unary_commit

    .p2align 4
.L_op_type_member:
    /* %eax = opcode 0040..0047 (bit 2 = no_pop), %rdx = slot */
    movl    %r13d, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_slow_trampoline
    shrq    $32, %rdx               /* %edx = 18-bit halfword; imm10 = %edx & 0x3FF */
    movl    %eax, %r9d
    andl    $3, %r9d
    shll    $2, %r9d
    movl    %edx, %ecx
    shrl    $8, %ecx
    andl    $3, %ecx
    orl     %ecx, %r9d              /* field = 0..15 */
    shll    $2, %r9d                /* bit_base = field * 4 (0..60) */
    movzbl  %dl, %edx               /* mask = imm10 & 0xFF */

    movq    %r12, %rcx
    shrq    $32, %rcx
    andl    $0x3F, %ecx             /* dtp = 0..63 */
    subl    %r9d, %ecx              /* dtp - bit_base */
    andl    $0x3F, %ecx             /* wrap modulo 64 per isa_stack.c */
    movabsq $ASM_WORD_NIL, %r10
    cmpl    $8, %ecx
    jae     .L_tm_done
    btl     %ecx, %edx
    jnc     .L_tm_done
    movabsq $ASM_WORD_T, %r10
.L_tm_done:
    testl   $4, %eax                /* bit 2 == 1 -> NO_POP (push result) */
    jnz     .L_tm_no_pop
    /* Popping variant: replaces TOS in-place */
    movq    %r10, %r12
    WRITE_THROUGH_TOS
    NEXT_STRIDE
.L_tm_no_pop:
    CHECK_PUSH_FAST
    COMMIT_PUSH %r10
    NEXT_STRIDE

/* --- Fast Binary Predicates (EQ, LESSP, GREATERP, EQUAL_NUMBER) --- */

    .p2align 4
.L_op_eq:
    shrq    $32, %rdx
    LOAD_BIN_ARGS 1
    xorq    %r10, %r9
    shlq    $26, %r9                /* ignore CDR<39:38> & pad<63:40> */
    movabsq $ASM_WORD_NIL, %rax
    movabsq $ASM_WORD_T, %r8
    testq   %r9, %r9
    cmoveq  %r8, %rax
    COMMIT_BIN_POP %rax
    NEXT_STRIDE

    .p2align 4
.L_op_eq_no_pop:
    shrq    $32, %rdx
    LOAD_BIN_ARGS 1
    xorq    %r10, %r9
    shlq    $26, %r9
    movabsq $ASM_WORD_NIL, %rax
    movabsq $ASM_WORD_T, %r8
    testq   %r9, %r9
    cmoveq  %r8, %rax
    jmp     .L_unary_commit         /* SP-pop replaces TOS; non-SP-pop pushes */

    .p2align 4
.L_op_lessp:
    shrq    $32, %rdx
    LOAD_BIN_ARGS 1
    movq    %r9, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movabsq $ASM_WORD_NIL, %rax
    movabsq $ASM_WORD_T, %r8
    cmpl    %r10d, %r9d
    cmovlq  %r8, %rax
    COMMIT_BIN_POP %rax
    NEXT_STRIDE

    .p2align 4
.L_op_lessp_no_pop:
    shrq    $32, %rdx
    LOAD_BIN_ARGS 1
    movq    %r9, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movabsq $ASM_WORD_NIL, %rax
    movabsq $ASM_WORD_T, %r8
    cmpl    %r10d, %r9d
    cmovlq  %r8, %rax
    jmp     .L_unary_commit

    .p2align 4
.L_op_greaterp:
    shrq    $32, %rdx
    LOAD_BIN_ARGS 1
    movq    %r9, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movabsq $ASM_WORD_NIL, %rax
    movabsq $ASM_WORD_T, %r8
    cmpl    %r10d, %r9d
    cmovgq  %r8, %rax
    COMMIT_BIN_POP %rax
    NEXT_STRIDE

    .p2align 4
.L_op_greaterp_no_pop:
    shrq    $32, %rdx
    LOAD_BIN_ARGS 1
    movq    %r9, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movabsq $ASM_WORD_NIL, %rax
    movabsq $ASM_WORD_T, %r8
    cmpl    %r10d, %r9d
    cmovgq  %r8, %rax
    jmp     .L_unary_commit

    .p2align 4
.L_op_equal_number:
    shrq    $32, %rdx
    LOAD_BIN_ARGS 1
    movq    %r9, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movabsq $ASM_WORD_NIL, %rax
    movabsq $ASM_WORD_T, %r8
    cmpl    %r10d, %r9d
    cmoveq  %r8, %rax
    COMMIT_BIN_POP %rax
    NEXT_STRIDE

    .p2align 4
.L_op_equal_number_no_pop:
    shrq    $32, %rdx
    LOAD_BIN_ARGS 1
    movq    %r9, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movabsq $ASM_WORD_NIL, %rax
    movabsq $ASM_WORD_T, %r8
    cmpl    %r10d, %r9d
    cmoveq  %r8, %rax
    jmp     .L_unary_commit

/* --- Fast Fixnum Arithmetic, Bitfields & Pointer Ops --- */

    .p2align 4
.L_op_add:
    shrq    $32, %rdx
    LOAD_BIN_ARGS 0                 /* OP_ADD uses UNSIGNED imm (isa_arith.c:705) */
    movq    %r9, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movl    %r9d, %eax
    addl    %r10d, %eax
    jo      .L_slow_trampoline      /* signed 32-bit overflow -> C arith trap */
    movabsq $ASM_TAG_FIXNUM_HI, %r8
    orq     %r8, %rax
    COMMIT_BIN_POP %rax
    NEXT_STRIDE

    .p2align 4
.L_op_sub:
    shrq    $32, %rdx
    LOAD_BIN_ARGS 0                 /* OP_SUB uses UNSIGNED imm (isa_arith.c:705) */
    movq    %r9, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movl    %r9d, %eax
    subl    %r10d, %eax
    jo      .L_slow_trampoline      /* signed 32-bit overflow -> C arith trap */
    movabsq $ASM_TAG_FIXNUM_HI, %r8
    orq     %r8, %rax
    COMMIT_BIN_POP %rax
    NEXT_STRIDE

    .p2align 4
.L_op_32bit_plus:
    shrq    $32, %rdx
    LOAD_BIN_ARGS 0                 /* UNSIGNED imm (isa_arith.c:792) */
    movq    %r9, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movl    %r9d, %eax
    addl    %r10d, %eax             /* modular 32-bit wrap (no overflow trap) */
    movabsq $ASM_TAG_FIXNUM_HI, %r8
    orq     %r8, %rax
    COMMIT_BIN_POP %rax
    NEXT_STRIDE

    .p2align 4
.L_op_32bit_diff:
    shrq    $32, %rdx
    LOAD_BIN_ARGS 0                 /* UNSIGNED imm (isa_arith.c:792) */
    movq    %r9, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movl    %r9d, %eax
    subl    %r10d, %eax             /* modular 32-bit wrap (no overflow trap) */
    movabsq $ASM_TAG_FIXNUM_HI, %r8
    orq     %r8, %rax
    COMMIT_BIN_POP %rax
    NEXT_STRIDE

    .p2align 4
.L_op_increment:
    shrq    $32, %rdx
    RESOLVE_EA_IN_SC                /* %eax = ea */
    movl    %eax, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r9
    movq    %r9, %r10
    shrq    $32, %r10
    andl    $0x3F, %r10d
    cmpl    $ASM_DTP_FIXNUM, %r10d
    jne     .L_slow_trampoline
    movl    %r9d, %r8d
    addl    $1, %r8d
    jo      .L_slow_trampoline      /* INT32_MAX overflow -> C trap */
    /* Preserve existing CDR+DTP high 32 bits of word in stack slot */
    movabsq $0xFFFFFFFF00000000, %r10
    andq    %r10, %r9
    orq     %r8, %r9
    movq    %r9, CPU_OFF_STACK_CACHE(%rbx,%rcx,8)
    cmpl    %r13d, %eax
    jne     1f
    movq    %r9, %r12               /* refresh write-through TOS if ea == sp */
1:
    NEXT_STRIDE

    .p2align 4
.L_op_decrement:
    shrq    $32, %rdx
    RESOLVE_EA_IN_SC                /* %eax = ea */
    movl    %eax, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r9
    movq    %r9, %r10
    shrq    $32, %r10
    andl    $0x3F, %r10d
    cmpl    $ASM_DTP_FIXNUM, %r10d
    jne     .L_slow_trampoline
    movl    %r9d, %r8d
    subl    $1, %r8d
    jo      .L_slow_trampoline      /* INT32_MIN overflow -> C trap */
    movabsq $0xFFFFFFFF00000000, %r10
    andq    %r10, %r9
    orq     %r8, %r9
    movq    %r9, CPU_OFF_STACK_CACHE(%rbx,%rcx,8)
    cmpl    %r13d, %eax
    jne     1f
    movq    %r9, %r12
1:
    NEXT_STRIDE

    .p2align 4
.L_op_ldb:
    movl    %r13d, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_slow_trampoline
    movq    %r12, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    shrq    $32, %rdx               /* %edx = 18-bit halfword */
    movl    %edx, %ecx
    andl    $31, %ecx               /* rot = imm10 & 31 */
    shrl    $5, %edx
    andl    $31, %edx
    incl    %edx                    /* size = ((imm10 >> 5) & 31) + 1 (1..32) */
    movl    %r12d, %eax             /* 32-bit payload */
    roll    %cl, %eax               /* rotl32(payload, rot) */
    bzhil   %edx, %eax, %eax        /* mask low size bits (BMI2: 32 keeps all 32 bits) */
    movabsq $ASM_TAG_FIXNUM_HI, %r8
    orq     %r8, %rax
    movq    %rax, %r12
    WRITE_THROUGH_TOS
    NEXT_STRIDE

    .p2align 4
.L_op_set_tag:
    shrq    $32, %rdx
    LOAD_BIN_ARGS 0                 /* OP_SET_TAG uses UNSIGNED imm (isa_lisp.c:1746) */
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    /* Set full 8-bit tag (CDR+DTP) from arg2<7:0>, preserving arg1<31:0> */
    movzbl  %r10b, %eax
    shlq    $32, %rax
    movl    %r9d, %r9d              /* zero-extend low 32 bits of arg1 */
    orq     %r9, %rax
    COMMIT_BIN_POP %rax
    NEXT_STRIDE

    .p2align 4
.L_op_pointer_plus:
    shrq    $32, %rdx
    LOAD_BIN_ARGS 1                 /* OP_POINTER_PLUS uses SIGNED imm (isa_sys.c:687) */
    leal    (%r9d,%r10d), %eax      /* 32-bit wrapped sum (zero-extended into %rax) */
    movabsq $0x0000003F00000000, %r8
    andq    %r8, %r9                /* keep arg1 DTP, clear CDR to IVORY_CDR_NEXT */
    orq     %r9, %rax
    COMMIT_BIN_POP %rax
    NEXT_STRIDE

    .p2align 4
.L_op_pointer_increment:
    shrq    $32, %rdx
    RESOLVE_EA_IN_SC                /* %eax = ea */
    movl    %eax, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r9
    leal    1(%r9d), %r8d           /* 32-bit wrapped ptr + 1 (zero-extended) */
    movabsq $0xFFFFFFFF00000000, %r10
    andq    %r10, %r9
    orq     %r8, %r9
    movq    %r9, CPU_OFF_STACK_CACHE(%rbx,%rcx,8)
    cmpl    %r13d, %eax
    jne     1f
    movq    %r9, %r12
1:
    NEXT_STRIDE

/* ========================================================================== *
 * PHASE 4 PROFILE-GUIDED HOT HANDLERS (Call/Entry/Return, EVCP, Clock, List) *
 * ========================================================================== */

    .p2align 4
.L_op_coproc_read:
    /* Fast path for IVORY_COPROC_CLOCK_REG (01002 = 514) when external_clock == 0 */
    shrq    $32, %rdx
    andl    $0x3FF, %edx
    cmpl    $ASM_COPROC_CLOCK_REG, %edx
    jne     .L_slow_trampoline
    cmpb    $0, CPU_OFF_EXTERNAL_CLOCK(%rbx)
    jne     .L_slow_trampoline
    CHECK_PUSH_FAST                 /* %ecx = new_sp */
    movq    ASM_STK_CTX, %rdi
    movq    CTX_OFF_REM_BUDGET(%rdi), %rax
    subq    ASM_STK_BUDGET, %rax    /* pre-insn done steps */
    addq    CPU_OFF_CYCLE_COUNT(%rbx), %rax
    shrq    $2, %rax                /* pre-insn now_us */
    subq    CTX_OFF_FLUSHED_US(%rdi), %rax
    addl    CPU_OFF_US_CLOCK(%rbx), %eax /* 32-bit wrapped exact microsecond_clock */
    movabsq $ASM_TAG_FIXNUM_HI, %r8
    orq     %r8, %rax
    COMMIT_PUSH %rax
    NEXT_STRIDE

    .p2align 4
.L_fw_push_evcp:
    /* Fast Zone-31 RAM/PROM non-forwarding EVCP read */
    CHECK_PUSH_FAST                 /* %ecx = new_sp (preserved by READ_Z31_DATA_FAST) */
    shrq    $32, %rdx               /* %eax = target_vma */
    movl    %edx, %eax
    READ_Z31_DATA_FAST              /* %r10 = word, memory_data updated */
    movabsq $ASM_WORD_NO_CDR_MASK, %r8
    andq    %r8, %r10               /* CDR = IVORY_CDR_NEXT */
    COMMIT_PUSH %r10
    NEXT_STRIDE

    .p2align 4
.L_fw_call_even:
    shrq    $32, %rdx
    movabsq $ASM_TAG_EVEN_PC_HI, %r8
    leaq    (%rdx,%r8), %r10
    jmp     .L_fw_call_commit

    .p2align 4
.L_fw_call_odd:
    shrq    $32, %rdx
    movabsq $ASM_TAG_ODD_PC_HI, %r8
    leaq    (%rdx,%r8), %r10
    jmp     .L_fw_call_commit

    .p2align 4
.L_fw_call_indirect:
    shrq    $32, %rdx
    movl    %edx, %eax              /* target_vma */
    READ_Z31_DATA_FAST              /* %r10 = callable */
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_COMPILED_FN, %eax
    je      .L_fw_call_make_even
    cmpl    $ASM_DTP_EVEN_PC, %eax
    je      .L_fw_call_clear_cdr
    cmpl    $ASM_DTP_ODD_PC, %eax
    je      .L_fw_call_clear_cdr
    cmpl    $ASM_DTP_SYMBOL, %eax
    jne     .L_slow_trampoline
    /* Symbol function cell at symbol_vma + 2 */
    leal    2(%r10d), %eax
    READ_Z31_DATA_FAST              /* %r10 = fn_cell */
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_COMPILED_FN, %eax
    je      .L_fw_call_make_even
    cmpl    $ASM_DTP_EVEN_PC, %eax
    je      .L_fw_call_clear_cdr
    cmpl    $ASM_DTP_ODD_PC, %eax
    jne     .L_slow_trampoline
.L_fw_call_clear_cdr:
    movabsq $ASM_WORD_NO_CDR_MASK, %r8
    andq    %r8, %r10
    jmp     .L_fw_call_commit
.L_fw_call_make_even:
    movl    %r10d, %r10d
    movabsq $ASM_TAG_EVEN_PC_HI, %r8
    orq     %r8, %r10
.L_fw_call_commit:
    /* Verify 2-word push (sp+1, sp+2) fits in stack cache without spilling */
    leal    1(%r13d), %ecx          /* sp1 */
    leal    2(%r13d), %edx          /* sp2 */
    movl    %edx, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $112, %r8d
    jae     .L_slow_trampoline
    movl    CPU_OFF_SC_OVERFLOW(%rbx), %r9d
    movl    %ecx, %r8d
    xorl    %r9d, %r8d
    testl   $0x7C, %r8d
    jz      .L_slow_trampoline
    movl    %edx, %r8d
    xorl    %r9d, %r8d
    testl   $0x7C, %r8d
    jz      .L_slow_trampoline

    /* saved_cont = (continuation & NO_CDR) | CDR_JUMP */
    movq    CPU_OFF_CONT(%rbx), %rax
    movabsq $ASM_WORD_NO_CDR_MASK, %r8
    andq    %r8, %rax
    movabsq $ASM_CDR_JUMP_HI, %r9
    orq     %r9, %rax
    andl    $127, %ecx
    movq    %rax, CPU_OFF_STACK_CACHE(%rbx,%rcx,8)

    /* saved_cr = CDR_JUMP | DTP_FIXNUM | cr.raw */
    movl    CPU_OFF_CR(%rbx), %eax  /* zero-extended cr.raw */
    movabsq $(ASM_CDR_JUMP_HI | ASM_TAG_FIXNUM_HI), %r8
    orq     %r8, %rax
    movl    %edx, %r13d
    andl    $127, %edx
    movq    %rax, %r12
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%rdx,8)

    /* cr.call_started = 1 (bit 22), cr.extra_argument = 0 (bit 8) */
    movl    CPU_OFF_CR(%rbx), %ecx
    andl    $~0x00000100, %ecx
    orl     $0x00400000, %ecx
    movl    %ecx, CPU_OFF_CR(%rbx)
    movq    %r10, CPU_OFF_CONT(%rbx)
    NEXT_STRIDE

    .p2align 4
.L_op_finish_call_n:
    /* OP_FINISH_CALL_N (0134): imm8 = n_args + 1, bits<9:8> = value_disposition */
    shrq    $32, %rdx
    movzbl  %dl, %edi               /* imm8 */
    testl   %edi, %edi
    jz      .L_slow_trampoline      /* imm8==0 -> I_STAGE_ERROR trap */
    decl    %edi                    /* n_args */
    movl    %edx, %r8d
    shrl    $8, %r8d
    andl    $3, %r8d                /* disp */

    movl    CPU_OFF_CR(%rbx), %r9d
    testl   $0x38000000, %r9d       /* call_trace | instr_trace | trace_pending -> C */
    jnz     .L_slow_trampoline

    /* Pre-check control stack overflow BEFORE mutating state */
    movl    %r9d, %eax
    shrl    $30, %eax               /* trap_mode */
    cmpl    $2, %eax
    jae     1f                      /* IO/FEP mode: no stack overflow trap */
    cmpl    $0, %eax
    jne     2f
    movl    (CPU_OFF_SCRATCHPAD + 32)(%rbx), %ecx /* CONTROL_STACK_LIMIT */
    testl   %ecx, %ecx
    jz      1f
    cmpl    %ecx, %r13d
    ja      .L_slow_trampoline
    jmp     1f
2:
    movl    (CPU_OFF_SCRATCHPAD + 40)(%rbx), %ecx /* CONTROL_STACK_EXTRA_LIMIT */
    testl   %ecx, %ecx
    jz      1f
    cmpl    %ecx, %r13d
    ja      .L_slow_trampoline
1:
    /* Validate callee_pc = cpu->continuation */
    movq    CPU_OFF_CONT(%rbx), %r10
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    xorl    %esi, %esi              /* callee_phase = 0 (EVEN) */
    cmpl    $ASM_DTP_COMPILED_FN, %eax
    je      3f
    cmpl    $ASM_DTP_EVEN_PC, %eax
    je      3f
    cmpl    $ASM_DTP_ODD_PC, %eax
    jne     .L_slow_trampoline
    movl    $1, %esi                /* callee_phase = 1 (ODD) */
3:
    /* Compute caller return PC = current_slot + slot.stride -> cpu->continuation */
    movsbq  SLOT_OFF_STRIDE(%rbp), %r11
    movq    %rbp, %rax
    subq    ASM_STK_SLOTS, %rax
    sarq    $3, %rax
    addq    %r11, %rax              /* signed next_slot (-1..514) */
    movq    ASM_STK_CTX, %rcx
    movl    CTX_OFF_PAGE_BASE_VMA(%rcx), %ecx
    shlq    $1, %rcx
    addq    %rcx, %rax              /* ret_hw_pc */
    movq    %rax, %rcx
    andl    $1, %ecx
    addl    $ASM_DTP_EVEN_PC, %ecx
    shlq    $32, %rcx
    shrq    $1, %rax
    movl    %eax, %eax              /* ret_vma */
    orq     %rcx, %rax
    movq    %rax, CPU_OFF_CONT(%rbx)

    /* Commit new_fp, new_lp, new_cr */
    movl    %r9d, %ecx
    shrl    $8, %ecx
    andl    $1, %ecx                /* extra_argument */
    movl    %r13d, %eax
    subl    %edi, %eax
    subl    %ecx, %eax
    decl    %eax                    /* new_fp */
    leal    1(%r13d), %edx          /* new_lp (zero-extended) */
    movl    %eax, %ecx
    subl    %r14d, %ecx
    andl    $0xFF, %ecx
    shll    $9, %ecx                /* caller_frame_size << 9 */
    movl    %edx, %edi
    subl    %eax, %edi
    andl    $0xFF, %edi             /* argument_size */
    shll    $18, %r8d               /* disp << 18 */
    andl    $0xF8300000, %r9d
    orl     %r8d, %r9d
    orl     %ecx, %r9d
    orl     %edi, %r9d
    movl    %r9d, CPU_OFF_CR(%rbx)
    movl    %eax, %r14d             /* FP = new_fp */
    movabsq $ASM_TAG_LOCATIVE_HI, %rcx
    orq     %rdx, %rcx
    movq    %rcx, CPU_OFF_LP(%rbx)

    /* Jump to callee_pc (%r10d, phase %esi), checking async IRQs (call_started 1->0) */
    movl    %r10d, %eax
    movl    %esi, %ecx
    jmp     .L_jump_target_pc_step_chk_irq

    .p2align 4
.L_op_entry_common:
    /* Fast path for OP_ENTRY_REST_ACCEPTED (0176) & OP_ENTRY_REST_NOT_ACCEPTED (0177):
     * when !cr.apply && min_args <= cr.argument_size <= max_args. */
    movl    CPU_OFF_CR(%rbx), %ecx
    testl   $0x00020000, %ecx       /* cr.apply != 0 -> C */
    jnz     .L_slow_trampoline
    andl    $0xFF, %ecx             /* nargs_biased */
    movzbl  SLOT_OFF_AUX(%rbp), %r9d /* pre-paired max_biased */
    shrq    $32, %rdx
    movzbl  %dl, %r8d               /* min_biased */
    cmpl    %r8d, %ecx
    jb      .L_slow_trampoline      /* TOO_FEW_ARGUMENTS */
    cmpl    %r9d, %ecx
    ja      .L_slow_trampoline      /* TOO_MANY_ARGUMENTS or rest-list push */

    /* target_vma = entry_vma + 1 + (nargs_biased - min_biased), DTP_EVEN_PC */
    subl    %r8d, %ecx
    incl    %ecx                    /* word_delta >= 1 */
    shll    $1, %ecx                /* slot_delta = word_delta * 2 */
    movq    %rbp, %rax
    subq    ASM_STK_SLOTS, %rax
    sarq    $3, %rax                /* entry_slot (0..510, even) */
    addl    %ecx, %eax              /* next_slot */
    cmpl    $512, %eax
    jae     1f
    movq    ASM_STK_SLOTS, %rcx
    leaq    (%rcx,%rax,8), %rbp
    decq    ASM_STK_BUDGET
    jz      .L_exit_budget
    movq    (%rbp), %rdx
    movzwl  %dx, %eax
    movslq  (%r15,%rax,4), %rcx
    addq    %r15, %rcx
    jmp     *%rcx
1:
    shrl    $1, %eax
    movq    ASM_STK_CTX, %rdi
    addl    CTX_OFF_PAGE_BASE_VMA(%rdi), %eax
    xorl    %ecx, %ecx              /* DTP_EVEN_PC */
    jmp     .L_jump_target_pc_step

    .p2align 4
.L_op_return_single:
    /* OP_RETURN_SINGLE (0115): fast path for TOS / NIL / T, no frame cleanup, EFFECT or VALUE */
    shrq    $32, %rdx
    andl    $0x3FF, %edx            /* reg_no */
    cmpl    $ASM_REG_TOS, %edx
    je      1f
    cmpl    $ASM_REG_CONSTANT_NIL, %edx
    je      2f
    cmpl    $ASM_REG_CONSTANT_T, %edx
    jne     .L_slow_trampoline
    movabsq $ASM_WORD_T, %r10
    jmp     3f
2:
    movabsq $ASM_WORD_NIL, %r10
    jmp     3f
1:
    movl    %r13d, %eax
    subl    CPU_OFF_SC_LOWER(%rbx), %eax
    cmpl    $128, %eax
    jae     .L_slow_trampoline
    movabsq $ASM_WORD_NO_CDR_MASK, %r10
    andq    %r12, %r10
3:
    movl    CPU_OFF_CR(%rbx), %r9d
    testl   $0x07000000, %r9d       /* cleanup_catch | cleanup_bindings | trap_on_exit */
    jnz     .L_slow_trampoline
    movl    %r9d, %r8d
    shrl    $18, %r8d
    andl    $3, %r8d                /* disp */
    cmpl    $1, %r8d                /* handle EFFECT (0) & VALUE (1) */
    ja      .L_slow_trampoline

    /* Validate next_pc = cpu->continuation is EVEN_PC or ODD_PC */
    movq    CPU_OFF_CONT(%rbx), %r11
    movq    %r11, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    subl    $ASM_DTP_EVEN_PC, %eax
    cmpl    $1, %eax
    ja      .L_slow_trampoline
    movl    %eax, %edx              /* %edx = next_phase (0 or 1) */

    /* Pre-check stack cache bounds for caller frame & return value push */
    movl    %r9d, %ecx
    shrl    $9, %ecx
    andl    $0xFF, %ecx             /* caller_frame_size */
    movl    %r14d, %esi
    subl    %ecx, %esi              /* new_fp */
    movl    CPU_OFF_SC_LOWER(%rbx), %ecx
    cmpl    %ecx, %esi
    jb      .L_slow_trampoline      /* new_fp < sc_lower -> needs stack cache refill */
    movl    %r14d, %edi
    subl    %ecx, %edi              /* fp_vma - sc_lower */
    cmpl    $127, %edi              /* ensures fp_vma & fp_vma+1 both < 128 */
    jae     .L_slow_trampoline
    testl   %r8d, %r8d
    jnz     4f
    /* EFFECT: ensure new_sp = fp_vma - 1 is in stack cache */
    leal    -1(%r14d), %eax
    subl    %ecx, %eax
    cmpl    $128, %eax
    jae     .L_slow_trampoline
    jmp     5f
4:
    /* VALUE: push at fp_vma must fit < 112 and avoid overflow limit */
    cmpl    $112, %edi
    jae     .L_slow_trampoline
    movl    %r14d, %eax
    xorl    CPU_OFF_SC_OVERFLOW(%rbx), %eax
    testl   $0x7C, %eax
    jz      .L_slow_trampoline
5:
    /* Read saved continuation (fp0) & saved CR (fp1) */
    movl    %r14d, %edi
    andl    $127, %edi
    movq    CPU_OFF_STACK_CACHE(%rbx,%rdi,8), %rcx /* fp0 */
    leal    1(%r14d), %edi
    andl    $127, %edi
    movq    CPU_OFF_STACK_CACHE(%rbx,%rdi,8), %rax /* fp1 */
    testl   $0x38000000, %eax       /* restored CR has trace bits -> C */
    jnz     .L_slow_trampoline

    /* Commit caller frame */
    movabsq $ASM_WORD_NO_CDR_MASK, %rdi
    andq    %rdi, %rcx
    movq    %rcx, CPU_OFF_CONT(%rbx)
    movl    %eax, CPU_OFF_CR(%rbx)
    andl    $0xFF, %eax             /* caller cr.argument_size */
    addl    %esi, %eax              /* new_lp (zero-extended) */
    movabsq $ASM_TAG_LOCATIVE_HI, %rdi
    orq     %rdi, %rax
    movq    %rax, CPU_OFF_LP(%rbx)

    testl   %r8d, %r8d
    jnz     6f
    /* EFFECT: sp = fp_vma - 1, reload %r12 */
    leal    -1(%r14d), %r13d
    movl    %esi, %r14d
    movl    %r13d, %edi
    andl    $127, %edi
    movq    CPU_OFF_STACK_CACHE(%rbx,%rdi,8), %r12
    movl    %r11d, %eax
    movl    %edx, %ecx
    jmp     .L_jump_target_pc_step_chk_irq
6:
    /* VALUE: sp = fp_vma, write ret_val (%r10) at stack_cache[fp_vma & 127] */
    movl    %r14d, %r13d
    movl    %esi, %r14d
    movq    %r10, %r12
    movl    %r13d, %edi
    andl    $127, %edi
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%rdi,8)
    movl    %r11d, %eax
    movl    %edx, %ecx
    jmp     .L_jump_target_pc_step_chk_irq

    .p2align 4
.L_op_car:
    shrq    $32, %rdx
    RESOLVE_VAL_OP 1                /* arg in %r10, is_sp_pop in %r11d */
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_NIL, %eax
    je      1f
    cmpl    $ASM_DTP_LIST, %eax
    je      2f
    cmpl    $ASM_DTP_LOCATIVE, %eax
    jne     .L_slow_trampoline
2:
    movl    %r10d, %eax
    READ_Z31_DATA_FAST              /* %r10 = car word, memory_data updated */
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    andq    %r10, %rax
    jmp     .L_unary_commit
1:
    movabsq $ASM_WORD_NIL, %rax
    jmp     .L_unary_commit

    .p2align 4
.L_op_cdr:
    shrq    $32, %rdx
    RESOLVE_VAL_OP 1                /* arg in %r10, is_sp_pop in %r11d */
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_NIL, %eax
    je      1f
    cmpl    $ASM_DTP_LOCATIVE, %eax
    je      2f
    cmpl    $ASM_DTP_LIST, %eax
    jne     .L_slow_trampoline
    /* DTP_LIST: save cell_vma in %esi, read cell (CDR_READ subset: non-forwarding data read) */
    movl    %r10d, %esi
    movl    %esi, %eax
    READ_Z31_DATA_FAST              /* %r10 = cell (CDR preserved in <39:38>) */
    shrq    $38, %r10
    andl    $3, %r10d               /* cdr_code */
    cmpl    $0, %r10d               /* IVORY_CDR_NEXT -> (DTP_LIST, vma + 1) */
    je      3f
    cmpl    $1, %r10d               /* IVORY_CDR_NIL -> NIL */
    je      1f
    cmpl    $2, %r10d               /* IVORY_CDR_NORMAL -> DATA_READ(vma + 1) */
    jne     .L_slow_trampoline      /* IVORY_CDR_JUMP -> BAD_CDR_CODE trap */
    leal    1(%esi), %eax
    READ_Z31_DATA_FAST
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    andq    %r10, %rax
    jmp     .L_unary_commit
3:
    leal    1(%esi), %eax           /* zero-extended vma + 1 */
    movabsq $ASM_TAG_LIST_HI, %r8
    orq     %r8, %rax
    jmp     .L_unary_commit
2:
    movl    %r10d, %eax
    READ_Z31_DATA_FAST
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    andq    %r10, %rax
    jmp     .L_unary_commit
1:
    movabsq $ASM_WORD_NIL, %rax
    jmp     .L_unary_commit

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

/* ========================================================================== *
 * RELOCATION-FREE 2 KiB RELATIVE JUMP TABLE (512 x 32-bit signed offsets)    *
 * ========================================================================== */

.macro FILL_SLOW from, to
    .rept ((\to) - (\from))
        .long .L_slow_trampoline - .L_disp_tbl
    .endr
.endm

.macro SLOT_AT idx, lbl
    .if (. - .L_disp_tbl) != ((\idx) * 4)
        .error "Jump table misalignment in cpu_zen4_loop.S"
    .endif
    .long \lbl - .L_disp_tbl
.endm

ABI_RODATA_SEC
    .p2align 6
.L_disp_tbl:
    /* 0000..0002 */
    SLOT_AT   0000, .L_op_car               /* OP_CAR */
    SLOT_AT   0001, .L_op_cdr               /* OP_CDR */
    SLOT_AT   0002, .L_op_endp              /* OP_ENDP */
    FILL_SLOW 0003, 0012
    SLOT_AT   0012, .L_op_tag               /* OP_TAG */
    FILL_SLOW 0013, 0034
    SLOT_AT   0034, .L_op_zerop             /* OP_ZEROP */
    SLOT_AT   0035, .L_op_minusp            /* OP_MINUSP */
    SLOT_AT   0036, .L_op_plusp             /* OP_PLUSP */
    FILL_SLOW 0037, 0040
    SLOT_AT   0040, .L_op_type_member       /* OP_TYPE_MEMBER_0 */
    SLOT_AT   0041, .L_op_type_member       /* OP_TYPE_MEMBER_1 */
    SLOT_AT   0042, .L_op_type_member       /* OP_TYPE_MEMBER_2 */
    SLOT_AT   0043, .L_op_type_member       /* OP_TYPE_MEMBER_3 */
    SLOT_AT   0044, .L_op_type_member       /* OP_TYPE_MEMBER_NO_POP_0 */
    SLOT_AT   0045, .L_op_type_member       /* OP_TYPE_MEMBER_NO_POP_1 */
    SLOT_AT   0046, .L_op_type_member       /* OP_TYPE_MEMBER_NO_POP_2 */
    SLOT_AT   0047, .L_op_type_member       /* OP_TYPE_MEMBER_NO_POP_3 */
    FILL_SLOW 0050, 0056
    SLOT_AT   0056, .L_op_noop              /* OP_NO_OP */
    FILL_SLOW 0057, 0060
    /* 0060..0077: all 16 OP_BRANCH_TRUE* / OP_BRANCH_FALSE* variants */
    SLOT_AT   0060, .L_op_branch_cond
    SLOT_AT   0061, .L_op_branch_cond
    SLOT_AT   0062, .L_op_branch_cond
    SLOT_AT   0063, .L_op_branch_cond
    SLOT_AT   0064, .L_op_branch_cond
    SLOT_AT   0065, .L_op_branch_cond
    SLOT_AT   0066, .L_op_branch_cond
    SLOT_AT   0067, .L_op_branch_cond
    SLOT_AT   0070, .L_op_branch_cond
    SLOT_AT   0071, .L_op_branch_cond
    SLOT_AT   0072, .L_op_branch_cond
    SLOT_AT   0073, .L_op_branch_cond
    SLOT_AT   0074, .L_op_branch_cond
    SLOT_AT   0075, .L_op_branch_cond
    SLOT_AT   0076, .L_op_branch_cond
    SLOT_AT   0077, .L_op_branch_cond
    /* 0100..0177 */
    SLOT_AT   0100, .L_op_push              /* OP_PUSH */
    FILL_SLOW 0101, 0102
    SLOT_AT   0102, .L_op_push_address_sp_rel /* OP_PUSH_ADDRESS_SP_RELATIVE */
    FILL_SLOW 0103, 0115
    SLOT_AT   0115, .L_op_return_single     /* OP_RETURN_SINGLE */
    FILL_SLOW 0116, 0134
    SLOT_AT   0134, .L_op_finish_call_n     /* OP_FINISH_CALL_N */
    FILL_SLOW 0135, 0143
    SLOT_AT   0143, .L_op_increment         /* OP_INCREMENT */
    SLOT_AT   0144, .L_op_decrement         /* OP_DECREMENT */
    SLOT_AT   0145, .L_op_pointer_increment /* OP_POINTER_INCREMENT */
    FILL_SLOW 0146, 0150
    SLOT_AT   0150, .L_op_push_address      /* OP_PUSH_ADDRESS */
    SLOT_AT   0151, .L_op_set_sp_to_addr    /* OP_SET_SP_TO_ADDRESS */
    SLOT_AT   0152, .L_op_set_sp_to_addr_save_tos /* OP_SET_SP_TO_ADDRESS_SAVE_TOS */
    FILL_SLOW 0153, 0156
    SLOT_AT   0156, .L_op_coproc_read       /* OP_COPROCESSOR_READ */
    FILL_SLOW 0157, 0170
    SLOT_AT   0170, .L_op_ldb               /* OP_LDB */
    FILL_SLOW 0171, 0174
    SLOT_AT   0174, .L_op_branch            /* OP_BRANCH */
    FILL_SLOW 0175, 0176
    SLOT_AT   0176, .L_op_entry_common      /* OP_ENTRY_REST_ACCEPTED */
    SLOT_AT   0177, .L_op_entry_common      /* OP_ENTRY_REST_NOT_ACCEPTED */
    FILL_SLOW 0200, 0230
    /* 0230..0277 */
    SLOT_AT   0230, .L_op_pointer_plus      /* OP_POINTER_PLUS */
    FILL_SLOW 0231, 0260
    SLOT_AT   0260, .L_op_equal_number      /* OP_EQUAL_NUMBER */
    SLOT_AT   0261, .L_op_lessp             /* OP_LESSP */
    SLOT_AT   0262, .L_op_greaterp          /* OP_GREATERP */
    FILL_SLOW 0263, 0264
    SLOT_AT   0264, .L_op_equal_number_no_pop /* OP_EQUAL_NUMBER_NO_POP */
    SLOT_AT   0265, .L_op_lessp_no_pop      /* OP_LESSP_NO_POP */
    SLOT_AT   0266, .L_op_greaterp_no_pop   /* OP_GREATERP_NO_POP */
    FILL_SLOW 0267, 0270
    SLOT_AT   0270, .L_op_eq                /* OP_EQ */
    FILL_SLOW 0271, 0274
    SLOT_AT   0274, .L_op_eq_no_pop         /* OP_EQ_NO_POP */
    FILL_SLOW 0275, 0300
    /* 0300..0377 */
    SLOT_AT   0300, .L_op_add               /* OP_ADD */
    SLOT_AT   0301, .L_op_sub               /* OP_SUB */
    SLOT_AT   0302, .L_op_32bit_plus        /* OP_32_BIT_PLUS */
    SLOT_AT   0303, .L_op_32bit_diff        /* OP_32_BIT_DIFFERENCE */
    FILL_SLOW 0304, 0327
    SLOT_AT   0327, .L_op_set_tag           /* OP_SET_TAG */
    FILL_SLOW 0330, 0340
    SLOT_AT   0340, .L_op_pop               /* OP_POP */
    SLOT_AT   0341, .L_op_movem             /* OP_MOVEM */
    FILL_SLOW 0342, 0400
    /* 256..511: Fullword handlers, traps & boundary sentinel */
    SLOT_AT   ASM_HANDLER_FW_PUSH_CONST, .L_fw_push_const
    SLOT_AT   ASM_HANDLER_FW_PUSH_EVCP,  .L_fw_push_evcp
    SLOT_AT   ASM_HANDLER_FW_CALL_EVEN,  .L_fw_call_even
    SLOT_AT   ASM_HANDLER_FW_CALL_ODD,   .L_fw_call_odd
    SLOT_AT   ASM_HANDLER_FW_CALL_IND,   .L_fw_call_indirect
    FILL_SLOW (ASM_HANDLER_FW_CALL_IND + 1), ASM_HANDLER_FW_CALL_EVEN_PREF
    SLOT_AT   ASM_HANDLER_FW_CALL_EVEN_PREF, .L_fw_call_even
    SLOT_AT   ASM_HANDLER_FW_CALL_ODD_PREF,  .L_fw_call_odd
    SLOT_AT   ASM_HANDLER_FW_CALL_IND_PREF,  .L_fw_call_indirect
    FILL_SLOW (ASM_HANDLER_FW_CALL_IND_PREF + 1), ASM_HANDLER_PAGE_EXIT
    SLOT_AT   ASM_HANDLER_PAGE_EXIT, .L_handler_page_exit
    FILL_SLOW (ASM_HANDLER_PAGE_EXIT + 1), ASM_HANDLER_TABLE_SIZE

    .if (. - .L_disp_tbl) != (ASM_HANDLER_TABLE_SIZE * 4)
        .error "Jump table total size mismatch"
    .endif

#endif /* __x86_64__ && !IVORY_FORCE_PORTABLE */

ABI_GNU_STACK
