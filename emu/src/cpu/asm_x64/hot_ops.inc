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

/* --- Wave 3.2: Specialized Addressing-Mode PUSH/POP/MOVEM (272..282) --- */

    .p2align 4
.L_op_push_fp:
    shrq    $32, %rdx
    movzbl  %dl, %eax
    addl    %r14d, %eax
    movl    %eax, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_slow_trampoline
    CHECK_PUSH_FAST
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %r10
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    andq    %rax, %r10
    COMMIT_PUSH %r10
    NEXT_STRIDE

    .p2align 4
.L_op_push_lp:
    shrq    $32, %rdx
    movzbl  %dl, %eax
    addl    CPU_OFF_LP(%rbx), %eax
    movl    %eax, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_slow_trampoline
    CHECK_PUSH_FAST
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %r10
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    andq    %rax, %r10
    COMMIT_PUSH %r10
    NEXT_STRIDE

    .p2align 4
.L_op_push_sp_idx:
    shrq    $32, %rdx
    movzbl  %dl, %eax
    leal    -255(%r13d,%eax), %eax
    movl    %eax, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_slow_trampoline
    CHECK_PUSH_FAST
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %r10
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    andq    %rax, %r10
    COMMIT_PUSH %r10
    NEXT_STRIDE

    .p2align 4
.L_op_push_imm:
    CHECK_PUSH_FAST
    shrq    $32, %rdx
    movzbl  %dl, %eax
    movabsq $ASM_TAG_FIXNUM_HI, %r8
    leaq    (%rax,%r8), %rax
    COMMIT_PUSH %rax
    NEXT_STRIDE

    .p2align 4
.L_op_push_sp_pop_spec:
    leal    -1(%r13d), %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $111, %r8d              /* ensures sp-1 >= sc_lower AND sp < sc_lower + 112 */
    jae     .L_slow_trampoline
    movl    %r13d, %r9d
    xorl    CPU_OFF_SC_OVERFLOW(%rbx), %r9d
    testl   $0x7C, %r9d
    jz      .L_slow_trampoline
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    andq    %rax, %r12
    WRITE_THROUGH_TOS
    NEXT_STRIDE

    .p2align 4
.L_op_pop_fp:
    shrq    $32, %rdx
    movzbl  %dl, %eax
    addl    %r14d, %eax
    movl    %eax, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_slow_trampoline
    leal    -1(%r13d), %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $127, %r8d
    jae     .L_slow_trampoline
    decl    %r13d
    andl    $127, %eax
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%rax,8)
    movl    %r13d, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r12
    NEXT_STRIDE

    .p2align 4
.L_op_pop_lp:
    shrq    $32, %rdx
    movzbl  %dl, %eax
    addl    CPU_OFF_LP(%rbx), %eax
    movl    %eax, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_slow_trampoline
    leal    -1(%r13d), %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $127, %r8d
    jae     .L_slow_trampoline
    decl    %r13d
    andl    $127, %eax
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%rax,8)
    movl    %r13d, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r12
    NEXT_STRIDE

    .p2align 4
.L_op_pop_sp_idx:
    shrq    $32, %rdx
    movzbl  %dl, %eax
    leal    -255(%r13d,%eax), %eax
    movl    %eax, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_slow_trampoline
    leal    -1(%r13d), %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $127, %r8d
    jae     .L_slow_trampoline
    decl    %r13d
    andl    $127, %eax
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%rax,8)
    movl    %r13d, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r12
    NEXT_STRIDE

    .p2align 4
.L_op_movem_fp:
    shrq    $32, %rdx
    movzbl  %dl, %eax
    addl    %r14d, %eax
    movl    %eax, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_slow_trampoline
    movl    %r13d, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_slow_trampoline
    andl    $127, %eax
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%rax,8)
    NEXT_STRIDE

    .p2align 4
.L_op_movem_lp:
    shrq    $32, %rdx
    movzbl  %dl, %eax
    addl    CPU_OFF_LP(%rbx), %eax
    movl    %eax, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_slow_trampoline
    movl    %r13d, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_slow_trampoline
    andl    $127, %eax
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%rax,8)
    NEXT_STRIDE

    .p2align 4
.L_op_movem_sp_idx:
    shrq    $32, %rdx
    movzbl  %dl, %eax
    leal    -255(%r13d,%eax), %eax
    movl    %eax, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_slow_trampoline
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

.L_branch_pair_out_of_page:
    /* Fused 2-insn cross-page taken branch: account for op1; target jump accounts for op2 */
    decq    ASM_STK_BUDGET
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

/* Wave 3.2: 16 dedicated conditional branch handlers (0060..0077) to eliminate BTB/ITTAGE aliasing */
.macro DEF_BRANCH_COND op_name, branch_on_true, taken_pops, else_pops
    .p2align 4
.L_op_bc_\op_name:
    movl    %r13d, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_slow_trampoline
    movq    %r12, %rcx
    shrq    $32, %rcx
    andl    $0x3F, %ecx
    cmpl    $ASM_DTP_NIL, %ecx
.if \branch_on_true
    je      .L_bc_nt_\op_name
.else
    jne     .L_bc_nt_\op_name
.endif
    shrq    $32, %rdx
    sall    $22, %edx
    sarl    $22, %edx               /* signed 10-bit delta in %edx */
    testl   %edx, %edx
    jz      .L_slow_trampoline      /* taken && delta==0 -> BRANCH_DOT_ERROR */
.if \taken_pops > 0
    cmpl    $\taken_pops, %r8d
    jb      .L_slow_trampoline
    subl    $\taken_pops, %r13d
    movl    %r13d, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r12
.endif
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
    movq    (%rbp), %rdx
    movzwl  %dx, %eax
    movslq  (%r15,%rax,4), %rcx
    addq    %r15, %rcx
    jmp     *%rcx
.L_bc_nt_\op_name:
.if \else_pops > 0
    cmpl    $\else_pops, %r8d
    jb      .L_slow_trampoline
    subl    $\else_pops, %r13d
    movl    %r13d, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r12
.endif
    NEXT_STRIDE
.endm

DEF_BRANCH_COND 0060, 1, 1, 1
DEF_BRANCH_COND 0061, 1, 1, 2
DEF_BRANCH_COND 0062, 1, 2, 1
DEF_BRANCH_COND 0063, 1, 2, 2
DEF_BRANCH_COND 0064, 1, 0, 0
DEF_BRANCH_COND 0065, 1, 0, 1
DEF_BRANCH_COND 0066, 1, 1, 0
DEF_BRANCH_COND 0067, 1, 1, 1
DEF_BRANCH_COND 0070, 0, 1, 1
DEF_BRANCH_COND 0071, 0, 1, 2
DEF_BRANCH_COND 0072, 0, 2, 1
DEF_BRANCH_COND 0073, 0, 2, 2
DEF_BRANCH_COND 0074, 0, 0, 0
DEF_BRANCH_COND 0075, 0, 0, 1
DEF_BRANCH_COND 0076, 0, 1, 0
DEF_BRANCH_COND 0077, 0, 1, 1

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
    UNARY_COMMIT_AND_NEXT %rax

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
    UNARY_COMMIT_AND_NEXT %rax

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
    UNARY_COMMIT_AND_NEXT %rax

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
    UNARY_COMMIT_AND_NEXT %rax
.L_endp_true:
    movabsq $ASM_WORD_T, %rax
    UNARY_COMMIT_AND_NEXT %rax

    .p2align 4
.L_op_tag:
    shrq    $32, %rdx
    RESOLVE_VAL_OP 1
    shrq    $32, %r10
    andl    $0xFF, %r10d            /* 8-bit tag (CDR + DTP) */
    movabsq $ASM_TAG_FIXNUM_HI, %r8
    leaq    (%r10,%r8), %rax
    UNARY_COMMIT_AND_NEXT %rax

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
    UNARY_COMMIT_AND_NEXT %rax      /* SP-pop replaces TOS; non-SP-pop pushes */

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
    UNARY_COMMIT_AND_NEXT %rax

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
    UNARY_COMMIT_AND_NEXT %rax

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
    UNARY_COMMIT_AND_NEXT %rax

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

