/* ========================================================================== *
 * STAGE 2 (OPTION B): 13 DECODE-TIME SUPERINSTRUCTIONS (283..295)            *
 * ========================================================================== */

    .p2align 4
.L_super_push_fp_push_fp:
    /* 283: HANDLER_PUSH_FP -> HANDLER_PUSH_FP */
    cmpq    $2, ASM_STK_BUDGET
    jb      .L_op_push_fp
    movsbq  SLOT_OFF_STRIDE(%rbp), %rcx
    leaq    (%rbp,%rcx,8), %rsi     /* slot2 ptr */
    movl    SLOT_OFF_IMM(%rbp), %eax
    movzbl  %al, %eax
    addl    %r14d, %eax             /* ea1 */
    movl    %eax, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_op_push_fp
    movl    SLOT_OFF_IMM(%rsi), %edi
    movzbl  %dil, %edi
    addl    %r14d, %edi             /* ea2 */
    movl    %edi, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_op_push_fp
    /* Pre-check 2-word push (sp+1, sp+2) without spilling (sp1 - sc_lower < 111 covers both) */
    leal    1(%r13d), %ecx          /* sp1 */
    leal    2(%r13d), %r10d         /* sp2 */
    movl    %ecx, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $111, %r8d
    jae     .L_op_push_fp
    movl    CPU_OFF_SC_OVERFLOW(%rbx), %r9d
    movl    %ecx, %r8d
    xorl    %r9d, %r8d
    testl   $0x7C, %r8d
    jz      .L_op_push_fp
    movl    %r10d, %r8d
    xorl    %r9d, %r8d
    testl   $0x7C, %r8d
    jz      .L_op_push_fp
    /* Commit store1 BEFORE load2 so ea2 == sp1 sees newly-pushed val1! */
    movabsq $ASM_WORD_NO_CDR_MASK, %r8
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %r9
    andq    %r8, %r9
    andl    $127, %ecx
    movq    %r9, CPU_OFF_STACK_CACHE(%rbx,%rcx,8)
    andl    $127, %edi
    movq    CPU_OFF_STACK_CACHE(%rbx,%rdi,8), %r12
    andq    %r8, %r12
    movl    %r10d, %r13d
    andl    $127, %r10d
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%r10,8)
    NEXT_STRIDE_PAIR %rsi

    .p2align 4
.L_super_push_fp_ldb:
    /* 284: HANDLER_PUSH_FP -> OP_LDB */
    cmpq    $2, ASM_STK_BUDGET
    jb      .L_op_push_fp
    movsbq  SLOT_OFF_STRIDE(%rbp), %rcx
    leaq    (%rbp,%rcx,8), %rsi     /* slot2 ptr */
    movl    SLOT_OFF_IMM(%rbp), %eax
    movzbl  %al, %eax
    addl    %r14d, %eax             /* ea1 */
    movl    %eax, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_op_push_fp
    /* Pre-check sp1 push without spilling (preserves exact C spill!) */
    leal    1(%r13d), %ecx          /* sp1 */
    movl    %ecx, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $112, %r8d
    jae     .L_op_push_fp
    movl    %ecx, %r9d
    xorl    CPU_OFF_SC_OVERFLOW(%rbx), %r9d
    testl   $0x7C, %r9d
    jz      .L_op_push_fp
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %r10
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_op_push_fp           /* non-fixnum -> op1 pushes, op2 traps in C */
    /* Extract LDB field directly and commit at sp1 */
    movl    SLOT_OFF_IMM(%rsi), %edi
    movl    %ecx, %r8d              /* save sp1 (clobbering %ecx for roll %cl) */
    movl    %edi, %ecx
    andl    $31, %ecx               /* rot */
    shrl    $5, %edi
    andl    $31, %edi
    incl    %edi                    /* size (1..32) */
    movl    %r10d, %eax
    roll    %cl, %eax
    bzhil   %edi, %eax, %eax
    movabsq $ASM_TAG_FIXNUM_HI, %r9
    orq     %r9, %rax
    movl    %r8d, %r13d
    andl    $127, %r8d
    movq    %rax, %r12
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%r8,8)
    NEXT_STRIDE_PAIR %rsi

    .p2align 4
.L_super_push_fp_ptr_plus:
    /* 285: HANDLER_PUSH_FP -> OP_POINTER_PLUS (SIGNED imm, all 5 addressing modes) */
    cmpq    $2, ASM_STK_BUDGET
    jb      .L_op_push_fp
    movsbq  SLOT_OFF_STRIDE(%rbp), %rcx
    leaq    (%rbp,%rcx,8), %rsi     /* slot2 ptr */
    movl    SLOT_OFF_IMM(%rbp), %eax
    movzbl  %al, %eax
    addl    %r14d, %eax             /* ea1 */
    movl    %eax, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_op_push_fp
    leal    1(%r13d), %r11d         /* sp1 */
    movl    %r11d, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $112, %r8d
    jae     .L_op_push_fp
    movl    %r11d, %r9d
    xorl    CPU_OFF_SC_OVERFLOW(%rbx), %r9d
    testl   $0x7C, %r9d
    jz      .L_op_push_fp
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %r9 /* v1 */
    movl    SLOT_OFF_IMM(%rsi), %edi
    movl    %edi, %ecx
    shrl    $8, %ecx
    andl    $3, %ecx                /* mode2 */
    cmpl    $3, %ecx                /* IMM (signed 8-bit, hottest case!) */
    jne     .L_s285_non_imm
    movsbl  %dil, %r10d
.L_s285_commit_push:
    /* arg1 = v1 (%r9), arg2_ptr = %r10d, push result at sp1 (%r11d) */
    leal    (%r9d,%r10d), %eax
    movabsq $0x0000003F00000000, %r8
    andq    %r8, %r9
    orq     %r9, %rax
    movl    %r11d, %r13d
    andl    $127, %r11d
    movq    %rax, %r12
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%r11,8)
    NEXT_STRIDE_PAIR %rsi
.L_s285_non_imm:
    movzbl  %dil, %edi              /* off2 */
    testl   %ecx, %ecx
    jz      1f                      /* FP */
    cmpl    $1, %ecx
    je      2f                      /* LP */
    /* mode2 == 2 (SP): check SP-pop vs SP-idx relative to sp1 (%r11d) */
    testl   %edi, %edi
    jnz     3f
    /* SP-pop: arg2 = v1 (%r9), arg1 = original TOS (%r12), replace TOS at cur_sp */
    movl    %r13d, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_op_push_fp
    leal    (%r12d,%r9d), %eax
    movabsq $0x0000003F00000000, %r8
    andq    %r8, %r12
    orq     %rax, %r12
    WRITE_THROUGH_TOS
    NEXT_STRIDE_PAIR %rsi
3:
    leal    -255(%r11d,%edi), %eax  /* ea2 = sp1 + off2 - 255 */
    jmp     4f
1:
    leal    (%r14d,%edi), %eax      /* ea2 = fp + off2 */
    jmp     4f
2:
    movl    CPU_OFF_LP(%rbx), %eax
    addl    %edi, %eax              /* ea2 = lp + off2 */
4:
    cmpl    %r11d, %eax             /* ea2 == sp1 -> arg2 = v1! */
    je      5f
    movl    %eax, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_op_push_fp
    andl    $127, %eax
    movl    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %r10d
    jmp     .L_s285_commit_push
5:
    movl    %r9d, %r10d
    jmp     .L_s285_commit_push

    .p2align 4
.L_super_push_fp_type_member:
    /* 286: HANDLER_PUSH_FP -> OP_TYPE_MEMBER_0..3 (bank from (slot2.imm >> 10) & 3) */
    cmpq    $2, ASM_STK_BUDGET
    jb      .L_op_push_fp
    movsbq  SLOT_OFF_STRIDE(%rbp), %rcx
    leaq    (%rbp,%rcx,8), %rsi     /* slot2 ptr */
    movl    SLOT_OFF_IMM(%rbp), %eax
    movzbl  %al, %eax
    addl    %r14d, %eax             /* ea1 */
    movl    %eax, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_op_push_fp
    leal    1(%r13d), %r11d         /* sp1 */
    movl    %r11d, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $112, %r8d
    jae     .L_op_push_fp
    movl    %r11d, %r9d
    xorl    CPU_OFF_SC_OVERFLOW(%rbx), %r9d
    testl   $0x7C, %r9d
    jz      .L_op_push_fp
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %rcx
    shrq    $32, %rcx
    andl    $0x3F, %ecx             /* dtp (0..63) */
    movl    SLOT_OFF_IMM(%rsi), %edi
    movl    %edi, %r9d
    shrl    $8, %r9d
    andl    $0x0F, %r9d             /* field = ((imm2 >> 10) & 3)<<2 | ((imm2 >> 8) & 3) */
    shll    $2, %r9d                /* bit_base = field * 4 */
    movzbl  %dil, %edi              /* mask */
    subl    %r9d, %ecx
    andl    $0x3F, %ecx
    movabsq $ASM_WORD_NIL, %r10
    cmpl    $8, %ecx
    jae     1f
    btl     %ecx, %edi
    jnc     1f
    movabsq $ASM_WORD_T, %r10
1:
    movl    %r11d, %r13d
    andl    $127, %r11d
    movq    %r10, %r12
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%r11,8)
    NEXT_STRIDE_PAIR %rsi

    .p2align 4
.L_super_push_fp_br_false:
    /* 287: HANDLER_PUSH_FP -> OP_BRANCH_FALSE (net SP change = 0!) */
    cmpq    $2, ASM_STK_BUDGET
    jb      .L_op_push_fp
    movsbq  SLOT_OFF_STRIDE(%rbp), %rcx
    leaq    (%rbp,%rcx,8), %rsi     /* slot2 ptr */
    movl    SLOT_OFF_IMM(%rbp), %eax
    movzbl  %al, %eax
    addl    %r14d, %eax             /* ea1 */
    movl    %eax, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_op_push_fp
    /* Pre-check intermediate push at sp1 would not spill (exact C sc_lower/sc_ovf parity!) */
    leal    1(%r13d), %ecx
    movl    %ecx, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $112, %r8d
    jae     .L_op_push_fp
    xorl    CPU_OFF_SC_OVERFLOW(%rbx), %ecx
    testl   $0x7C, %ecx
    jz      .L_op_push_fp
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %rcx
    shrq    $32, %rcx
    andl    $0x3F, %ecx
    cmpl    $ASM_DTP_NIL, %ecx
    jne     .L_s287_nt
    /* Taken: delta = signed 10-bit imm from slot2 */
    movl    SLOT_OFF_IMM(%rsi), %edx
    sall    $22, %edx
    sarl    $22, %edx
    testl   %edx, %edx
    jz      .L_s287_bail            /* delta == 0 -> BRANCH_DOT_ERROR */
    BRANCH_PAIR_TAKEN %rsi
.L_s287_nt:
    NEXT_STRIDE_PAIR %rsi
.L_s287_bail:
    movq    (%rbp), %rdx
    jmp     .L_op_push_fp

    .p2align 4
.L_super_push_fp_set_tag:
    /* 288: HANDLER_PUSH_FP -> OP_SET_TAG (UNSIGNED imm, all 5 modes) */
    cmpq    $2, ASM_STK_BUDGET
    jb      .L_op_push_fp
    movsbq  SLOT_OFF_STRIDE(%rbp), %rcx
    leaq    (%rbp,%rcx,8), %rsi     /* slot2 ptr */
    movl    SLOT_OFF_IMM(%rbp), %eax
    movzbl  %al, %eax
    addl    %r14d, %eax             /* ea1 */
    movl    %eax, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_op_push_fp
    leal    1(%r13d), %r11d         /* sp1 */
    movl    %r11d, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $112, %r8d
    jae     .L_op_push_fp
    movl    %r11d, %r9d
    xorl    CPU_OFF_SC_OVERFLOW(%rbx), %r9d
    testl   $0x7C, %r9d
    jz      .L_op_push_fp
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %r9 /* v1 */
    movl    SLOT_OFF_IMM(%rsi), %edi
    movl    %edi, %ecx
    shrl    $8, %ecx
    andl    $3, %ecx                /* mode2 */
    movzbl  %dil, %edi              /* off2 / unsigned imm */
    cmpl    $3, %ecx                /* IMM (unsigned 8-bit, always DTP_FIXNUM!) */
    jne     .L_s288_non_imm
.L_s288_commit_push:
    /* %edi = new 8-bit tag (0..255), %r9d = arg1 ptr, push at sp1 (%r11d) */
    movzbl  %dil, %eax
    shlq    $32, %rax
    movl    %r9d, %r9d
    orq     %r9, %rax
    movl    %r11d, %r13d
    andl    $127, %r11d
    movq    %rax, %r12
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%r11,8)
    NEXT_STRIDE_PAIR %rsi
.L_s288_non_imm:
    testl   %ecx, %ecx
    jz      1f                      /* FP */
    cmpl    $1, %ecx
    je      2f                      /* LP */
    /* mode2 == 2 (SP) */
    testl   %edi, %edi
    jnz     3f
    /* SP-pop: arg2 = v1 (%r9, must be FIXNUM), arg1 = original TOS (%r12) */
    movl    %r13d, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_op_push_fp
    movq    %r9, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_op_push_fp
    movzbl  %r9b, %eax
    shlq    $32, %rax
    movl    %r12d, %r12d
    orq     %rax, %r12
    WRITE_THROUGH_TOS
    NEXT_STRIDE_PAIR %rsi
3:
    leal    -255(%r11d,%edi), %eax
    jmp     4f
1:
    leal    (%r14d,%edi), %eax
    jmp     4f
2:
    movl    CPU_OFF_LP(%rbx), %eax
    addl    %edi, %eax
4:
    cmpl    %r11d, %eax
    je      5f
    movl    %eax, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_op_push_fp
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %r10
    jmp     6f
5:
    movq    %r9, %r10
6:
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_op_push_fp
    movl    %r10d, %edi
    jmp     .L_s288_commit_push

    .p2align 4
.L_super_type_member_br_false:
    /* 289: OP_TYPE_MEMBER_0..3 -> OP_BRANCH_FALSE (net pop 1 on both taken & not-taken) */
    cmpq    $2, ASM_STK_BUDGET
    jb      .L_s289_bail
    leal    -1(%r13d), %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $127, %r8d              /* ensures cur_sp & cur_sp - 1 are both in SC */
    jae     .L_s289_bail
    movsbq  SLOT_OFF_STRIDE(%rbp), %rcx
    leaq    (%rbp,%rcx,8), %rsi     /* slot2 ptr */
    movl    SLOT_OFF_IMM(%rbp), %edi
    movl    %edi, %r9d
    shrl    $8, %r9d
    andl    $0x0F, %r9d             /* field = ((imm1 >> 10) & 3)<<2 | ((imm1 >> 8) & 3) */
    shll    $2, %r9d                /* bit_base = field * 4 */
    movzbl  %dil, %edi              /* mask */
    movq    %r12, %rcx
    shrq    $32, %rcx
    andl    $0x3F, %ecx             /* dtp */
    subl    %r9d, %ecx
    andl    $0x3F, %ecx
    cmpl    $8, %ecx
    jae     .L_s289_taken           /* bit_idx >= 8 -> NIL -> branch TAKEN */
    btl     %ecx, %edi
    jnc     .L_s289_taken           /* bit == 0 -> NIL -> branch TAKEN */
    /* Matched (T) -> NOT taken: pop 1 and advance past slot2 */
    decl    %r13d
    movl    %r13d, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r12
    NEXT_STRIDE_PAIR %rsi
.L_s289_taken:
    movl    SLOT_OFF_IMM(%rsi), %edx
    sall    $22, %edx
    sarl    $22, %edx
    testl   %edx, %edx
    jz      .L_s289_bail            /* delta == 0 -> BRANCH_DOT_ERROR */
    decl    %r13d
    movl    %r13d, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r12
    BRANCH_PAIR_TAKEN %rsi
.L_s289_bail:
    movq    (%rbp), %rdx
    movq    %rdx, %rax
    shrq    $42, %rax
    andl    $0xFF, %eax             /* restore exact op1 opcode 0040..0043 in %eax! */
    jmp     .L_op_type_member

    .p2align 4
.L_super_eq_br_false:
    /* 290: OP_EQ -> OP_BRANCH_FALSE (net pop 1 + is_sp_pop on both taken & not-taken) */
    cmpq    $2, ASM_STK_BUDGET
    jb      .L_op_eq
    shrq    $32, %rdx
    LOAD_BIN_ARGS 1
    leal    1(%r11d), %eax          /* pops = 1 or 2 */
    movl    %r13d, %ecx
    subl    CPU_OFF_SC_LOWER(%rbx), %ecx
    cmpl    %eax, %ecx
    jb      .L_slow_trampoline
    movsbq  SLOT_OFF_STRIDE(%rbp), %rcx
    leaq    (%rbp,%rcx,8), %rsi     /* slot2 ptr */
    xorq    %r10, %r9
    shlq    $26, %r9
    jnz     .L_s290_taken           /* NEQ -> NIL -> branch TAKEN */
    subl    %eax, %r13d
    movl    %r13d, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r12
    NEXT_STRIDE_PAIR %rsi
.L_s290_taken:
    movl    SLOT_OFF_IMM(%rsi), %edx
    sall    $22, %edx
    sarl    $22, %edx
    testl   %edx, %edx
    jz      .L_slow_trampoline
    subl    %eax, %r13d
    movl    %r13d, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r12
    BRANCH_PAIR_TAKEN %rsi

    .p2align 4
.L_super_lessp_br_false:
    /* 291: OP_LESSP -> OP_BRANCH_FALSE */
    cmpq    $2, ASM_STK_BUDGET
    jb      .L_op_lessp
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
    leal    1(%r11d), %eax
    movl    %r13d, %ecx
    subl    CPU_OFF_SC_LOWER(%rbx), %ecx
    cmpl    %eax, %ecx
    jb      .L_slow_trampoline
    movsbq  SLOT_OFF_STRIDE(%rbp), %rcx
    leaq    (%rbp,%rcx,8), %rsi
    cmpl    %r10d, %r9d
    jge     .L_s291_taken           /* !(arg1 < arg2) -> NIL -> branch TAKEN */
    subl    %eax, %r13d
    movl    %r13d, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r12
    NEXT_STRIDE_PAIR %rsi
.L_s291_taken:
    movl    SLOT_OFF_IMM(%rsi), %edx
    sall    $22, %edx
    sarl    $22, %edx
    testl   %edx, %edx
    jz      .L_slow_trampoline
    subl    %eax, %r13d
    movl    %r13d, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r12
    BRANCH_PAIR_TAKEN %rsi

    .p2align 4
.L_super_lessp_br_true:
    /* 292: OP_LESSP -> OP_BRANCH_TRUE */
    cmpq    $2, ASM_STK_BUDGET
    jb      .L_op_lessp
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
    leal    1(%r11d), %eax
    movl    %r13d, %ecx
    subl    CPU_OFF_SC_LOWER(%rbx), %ecx
    cmpl    %eax, %ecx
    jb      .L_slow_trampoline
    movsbq  SLOT_OFF_STRIDE(%rbp), %rcx
    leaq    (%rbp,%rcx,8), %rsi
    cmpl    %r10d, %r9d
    jl      .L_s292_taken           /* arg1 < arg2 -> T -> branch TAKEN */
    subl    %eax, %r13d
    movl    %r13d, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r12
    NEXT_STRIDE_PAIR %rsi
.L_s292_taken:
    movl    SLOT_OFF_IMM(%rsi), %edx
    sall    $22, %edx
    sarl    $22, %edx
    testl   %edx, %edx
    jz      .L_slow_trampoline
    subl    %eax, %r13d
    movl    %r13d, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r12
    BRANCH_PAIR_TAKEN %rsi

    .p2align 4
.L_super_eq_np_br_true_xpop:
    /* 293: OP_EQ_NO_POP -> OP_BRANCH_TRUE_AND_EXTRA_POP (CASE dispatch idiom!)
     * Non-SP-pop: TAKEN pops 1 (arg1), NOT-TAKEN pops 0 (leaves arg1 on TOS).
     * SP-pop:     TAKEN pops 2 (arg2 & arg1), NOT-TAKEN pops 1 (arg2, leaves arg1 on TOS). */
    cmpq    $2, ASM_STK_BUDGET
    jb      .L_op_eq_no_pop
    shrq    $32, %rdx
    LOAD_BIN_ARGS 1
    /* Check intermediate push of T/NIL would not spill (MUST preserve %r9 = arg1!) */
    testl   %r11d, %r11d
    jnz     1f
    leal    1(%r13d), %ecx          /* non-SP-pop pushes at cur_sp + 1 */
    movl    %ecx, %eax
    subl    CPU_OFF_SC_LOWER(%rbx), %eax
    cmpl    $112, %eax
    jae     .L_slow_trampoline
    xorl    CPU_OFF_SC_OVERFLOW(%rbx), %ecx
    testl   $0x7C, %ecx
    jz      .L_slow_trampoline
    jmp     2f
1:
    /* SP-pop pops arg2 then pushes at cur_sp */
    movl    %r13d, %eax
    subl    CPU_OFF_SC_LOWER(%rbx), %eax
    cmpl    $112, %eax
    jae     .L_slow_trampoline
    movl    %r13d, %eax
    xorl    CPU_OFF_SC_OVERFLOW(%rbx), %eax
    testl   $0x7C, %eax
    jz      .L_slow_trampoline
2:
    movsbq  SLOT_OFF_STRIDE(%rbp), %rcx
    leaq    (%rbp,%rcx,8), %rsi     /* slot2 ptr */
    xorq    %r10, %r9
    shlq    $26, %r9
    jz      .L_s293_taken           /* EQ -> T -> branch TAKEN */
    /* NOT taken: net pop = is_sp_pop (0 or 1) */
    testl   %r11d, %r11d
    jz      3f
    movl    %r13d, %eax
    subl    CPU_OFF_SC_LOWER(%rbx), %eax
    cmpl    $1, %eax
    jb      .L_slow_trampoline
    decl    %r13d
    movl    %r13d, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r12
3:
    NEXT_STRIDE_PAIR %rsi
.L_s293_taken:
    /* TAKEN: net pop = 1 + is_sp_pop (1 or 2) */
    leal    1(%r11d), %eax
    movl    %r13d, %ecx
    subl    CPU_OFF_SC_LOWER(%rbx), %ecx
    cmpl    %eax, %ecx
    jb      .L_slow_trampoline
    movl    SLOT_OFF_IMM(%rsi), %edx
    sall    $22, %edx
    sarl    $22, %edx
    testl   %edx, %edx
    jz      .L_slow_trampoline
    subl    %eax, %r13d
    movl    %r13d, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r12
    BRANCH_PAIR_TAKEN %rsi

    .p2align 4
.L_super_zerop_br_false:
    /* 294: OP_ZEROP -> OP_BRANCH_FALSE (net pop = is_sp_pop on both taken & not-taken) */
    cmpq    $2, ASM_STK_BUDGET
    jb      .L_op_zerop
    shrq    $32, %rdx
    RESOLVE_VAL_OP 1                /* %r10 = arg, %r11d = is_sp_pop */
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    testl   %r11d, %r11d
    jnz     1f
    CHECK_PUSH_FAST                 /* non-SP-pop intermediate push at cur_sp + 1 */
    jmp     2f
1:
    leal    -1(%r13d), %eax
    subl    CPU_OFF_SC_LOWER(%rbx), %eax
    cmpl    $111, %eax              /* cur_sp - 1 >= sc_lower AND cur_sp < sc_lower + 112 */
    jae     .L_slow_trampoline
    movl    %r13d, %eax
    xorl    CPU_OFF_SC_OVERFLOW(%rbx), %eax
    testl   $0x7C, %eax
    jz      .L_slow_trampoline
2:
    movsbq  SLOT_OFF_STRIDE(%rbp), %rcx
    leaq    (%rbp,%rcx,8), %rsi     /* slot2 ptr */
    testl   %r10d, %r10d
    jnz     .L_s294_taken           /* != 0 -> NIL -> branch TAKEN */
    testl   %r11d, %r11d
    jz      3f
    decl    %r13d
    movl    %r13d, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r12
3:
    NEXT_STRIDE_PAIR %rsi
.L_s294_taken:
    movl    SLOT_OFF_IMM(%rsi), %edx
    sall    $22, %edx
    sarl    $22, %edx
    testl   %edx, %edx
    jz      .L_slow_trampoline
    testl   %r11d, %r11d
    jz      4f
    decl    %r13d
    movl    %r13d, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r12
4:
    BRANCH_PAIR_TAKEN %rsi

    .p2align 4
.L_super_block1_write_pair:
    /* 295: OP_BLOCK_1_WRITE -> OP_BLOCK_1_WRITE (hottest pair in Genera 8.3!
     * Shares 1 Map-Cache/Z31/Bank/io_sram lookup, 1 dcache PPN check, 1 dirty mark!) */
    cmpq    $2, ASM_STK_BUDGET
    jb      .L_op_block_write
    movsbq  SLOT_OFF_STRIDE(%rbp), %rcx
    leaq    (%rbp,%rcx,8), %rsi
    movq    %rsi, 16(%rsp)          /* save slot2 ptr across write resolution */
    /* Resolve op1 operand (SIGNED imm, relative to cur_sp) */
    shrq    $32, %rdx
    RESOLVE_VAL_OP 1                /* %r10 = val1, %r11d = pop1 (0 or 1) */
    movabsq $ASM_WORD_MASK, %rax
    andq    %rax, %r10
    movq    %r10, 0(%rsp)           /* val1 (40-bit masked) */
    /* Resolve op2 operand (SIGNED imm, relative to sp_after_1 = cur_sp - pop1) */
    movl    %r13d, %esi
    subl    %r11d, %esi             /* sp_after_1 */
    movq    16(%rsp), %rax
    movl    SLOT_OFF_IMM(%rax), %edx
    movl    %edx, %ecx
    shrl    $8, %ecx
    andl    $3, %ecx                /* mode2 */
    movzbl  %dl, %edi               /* off2 */
    cmpl    $3, %ecx
    je      .L_s295_op2_imm
    cmpl    $0, %ecx
    je      .L_s295_op2_fp
    cmpl    $1, %ecx
    je      .L_s295_op2_lp
    /* mode2 == 2 (SP) */
    testl   %edi, %edi
    jnz     .L_s295_op2_sp_idx
    /* op2 SP-pop: reads sp_after_1, pop2 = 1 */
    movl    %esi, %eax
    subl    CPU_OFF_SC_LOWER(%rbx), %eax
    cmpl    $128, %eax
    jae     .L_s295_bail
    andl    $127, %esi
    movq    CPU_OFF_STACK_CACHE(%rbx,%rsi,8), %r10
    incl    %r11d                   /* total_pops = pop1 + 1 */
    jmp     .L_s295_got_op2
.L_s295_op2_sp_idx:
    leal    -255(%esi,%edi), %eax
    jmp     .L_s295_op2_sc
.L_s295_op2_fp:
    leal    (%r14d,%edi), %eax
    jmp     .L_s295_op2_sc
.L_s295_op2_lp:
    movl    CPU_OFF_LP(%rbx), %eax
    addl    %edi, %eax
.L_s295_op2_sc:
    movl    %eax, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_s295_bail
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %r10
    jmp     .L_s295_got_op2
.L_s295_op2_imm:
    movsbl  %dl, %eax
    movl    %eax, %eax
    movabsq $ASM_TAG_FIXNUM_HI, %r8
    leaq    (%rax,%r8), %r10
.L_s295_got_op2:
    movabsq $ASM_WORD_MASK, %rax
    andq    %rax, %r10
    movq    %r10, 8(%rsp)           /* val2 (40-bit masked) */
    /* If total_pops (%r11d) > 0, verify new_sp = cur_sp - total_pops is in SC */
    testl   %r11d, %r11d
    jz      1f
    movl    %r13d, %eax
    subl    %r11d, %eax
    subl    CPU_OFF_SC_LOWER(%rbx), %eax
    cmpl    $128, %eax
    jae     .L_s295_bail
1:
    /* Resolve BAR1 for contiguous 2-word same-page write (bar1 & 0xFF) < 255 */
    movq    CPU_OFF_MEM(%rbx), %r8
    testq   %r8, %r8
    jz      .L_s295_bail
    cmpl    $0, MEM_OFF_NUM_WATCHPOINTS(%r8)
    jne     .L_s295_bail
    movq    (CPU_OFF_BAR0 + 8)(%rbx), %r9 /* BAR1 */
    movl    %r9d, %eax
    andl    $0xFF, %eax
    cmpl    $255, %eax              /* page boundary -> bail to single op1! */
    je      .L_s295_bail
    movq    %r9, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_PHYS_ADDR, %eax
    je      .L_s295_phys
    /* Virtual BAR1: check stack-cache shadow for BOTH bar1 and bar1 + 1 */
    movl    %r9d, %eax
    subl    CPU_OFF_SC_LOWER(%rbx), %eax
    cmpl    $128, %eax
    jb      .L_s295_bail
    leal    1(%r9d), %eax
    subl    CPU_OFF_SC_LOWER(%rbx), %eax
    cmpl    $128, %eax
    jb      .L_s295_bail
    cmpl    $0xF8000000, %r9d
    jae     .L_s295_z31
    /* Zones 0..30: Map-Cache hit + ephemeral_ref check on BOTH val1 & val2 */
    movl    %r9d, %ecx
    shrl    $8, %ecx                /* vpn */
    movl    %ecx, %eax
    andl    $1023, %eax
    leaq    (%rax,%rax,2), %rax
    shlq    $3, %rax
    leaq    MEM_OFF_MAP_CACHE(%r8,%rax), %rdi /* mc */
    cmpb    $0, MC_OFF_VALID(%rdi)
    je      .L_s295_bail
    cmpl    %ecx, MC_OFF_VPN(%rdi)
    jne     .L_s295_bail
    cmpb    $0, MC_OFF_WRITE_PROTECT(%rdi)
    jne     .L_s295_bail
    cmpb    $0, MC_OFF_MODIFIED(%rdi)
    je      .L_s295_bail
    movq    MC_OFF_HOST_PAGE(%rdi), %rdx
    testq   %rdx, %rdx
    jz      .L_s295_bail
    /* Check ephemeral_group_bit(val1) */
    movq    0(%rsp), %r10
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    movabsq $ASM_POINTER_DTP_MASK, %rcx
    btq     %rax, %rcx
    jnc     2f
    movl    %r10d, %eax
    shrl    $27, %eax
    testl   %eax, %eax
    jnz     2f
    movl    %r10d, %eax
    shrl    $24, %eax
    andl    $3, %eax
    movzbl  MC_OFF_EPH_REF(%rdi), %esi
    btl     %eax, %esi
    jnc     .L_s295_bail
2:
    /* Check ephemeral_group_bit(val2) */
    movq    8(%rsp), %r10
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    btq     %rax, %rcx
    jnc     3f
    movl    %r10d, %eax
    shrl    $27, %eax
    testl   %eax, %eax
    jnz     3f
    movl    %r10d, %eax
    shrl    $24, %eax
    andl    $3, %eax
    movzbl  MC_OFF_EPH_REF(%rdi), %esi
    btl     %eax, %esi
    jnc     .L_s295_bail
3:
    movl    %r9d, %eax
    andl    $0xFF, %eax
    leaq    (%rdx,%rax,8), %rdx     /* host_slot */
    movl    MC_OFF_PPN(%rdi), %esi
    shll    $8, %esi
    orl     %eax, %esi              /* pma */
    jmp     .L_s295_dcache
.L_s295_z31:
    movl    %r9d, %esi
    andl    $0x07FFFFFF, %esi       /* pma */
    leal    1(%esi), %eax
    cmpl    MEM_OFF_RAM_WORDS(%r8), %eax
    jae     .L_s295_bail
    movq    MEM_OFF_RAM(%r8), %rdx
    testq   %rdx, %rdx
    jz      .L_s295_bail
    leaq    (%rdx,%rsi,8), %rdx
    jmp     .L_s295_dcache
.L_s295_phys:
    movl    %r9d, %esi              /* pma */
    leal    1(%esi), %eax
    cmpl    MEM_OFF_RAM_WORDS(%r8), %eax
    jae     .L_s295_phys_exp
    movq    MEM_OFF_RAM(%r8), %rdx
    testq   %rdx, %rdx
    jz      .L_s295_bail
    leaq    (%rdx,%rsi,8), %rdx
    jmp     .L_s295_dcache
.L_s295_phys_exp:
    movl    %esi, %eax
    subl    $0x10000000, %eax
    cmpl    $0x30000000, %eax
    jae     .L_s295_phys_io
    movq    MEM_OFF_BANKS(%r8), %rdi
    testq   %rdi, %rdi
    jz      .L_s295_bail
    movl    %esi, %eax
    shrl    $28, %eax
    shlq    $5, %rax
    addq    %rax, %rdi
    movl    %esi, %eax
    andl    $0x0FFFFFFF, %eax
    leal    1(%eax), %ecx
    cmpl    BANK_OFF_WORD_COUNT(%rdi), %ecx
    jae     .L_s295_bail
    movq    BANK_OFF_WORDS(%rdi), %rdx
    testq   %rdx, %rdx
    jz      .L_s295_bail
    leaq    (%rdx,%rax,8), %rdx
    jmp     .L_s295_dcache
.L_s295_phys_io:
    movl    %esi, %eax
    subl    $0x40000000, %eax
    cmpl    $0xFFFF, %eax           /* need off & off+1 < 0x10000 */
    jae     .L_s295_bail
    movq    MEM_OFF_IO_SRAM(%r8), %rdx
    testq   %rdx, %rdx
    jz      .L_s295_bail
    leaq    (%rdx,%rax,8), %rdx
    jmp     .L_s295_commit          /* io_sram is never in dcache */
.L_s295_dcache:
    /* Single 4-way dcache PPN check for the shared page (bails via .L_slow_trampoline on hit!) */
    PRECHECK_DCACHE_PPN_NO_HIT
.L_s295_commit:
    movq    0(%rsp), %rax
    movq    %rax, 0(%rdx)
    movq    8(%rsp), %rax
    movq    %rax, 8(%rdx)
    MARK_RAM_DIRTY_PMA
    addl    $2, (CPU_OFF_BAR0 + 8)(%rbx)
    testl   %r11d, %r11d
    jz      4f
    subl    %r11d, %r13d
    movl    %r13d, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r12
4:
    movq    16(%rsp), %rsi          /* restore slot2 ptr */
    NEXT_STRIDE_PAIR %rsi
.L_s295_bail:
    movq    (%rbp), %rdx
    jmp     .L_op_block_write

