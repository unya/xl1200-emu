/* ========================================================================== *
 * STAGE 1 OPTION A HOT HANDLERS (START-CALL, RETURN-MULTIPLE, INST-VAR,      *
 * RPLACA/RPLACD, RGETF, STORE-CONDITIONAL, ASET-1)                           *
 * ========================================================================== */

    .p2align 4
.L_op_start_call:
    /* OP_START_CALL (0010): SIGNED imm; COMPILED_FN, EVEN/ODD_PC, 1-hop SYMBOL,
     * compiled LEXICAL_CLOSURE, GENERIC_FUNCTION, INSTANCE. */
    shrq    $32, %rdx
    RESOLVE_VAL_OP 1                /* %r10 = callable, %r11d = is_sp_pop */
    movq    CPU_OFF_MEMORY_DATA(%rbx), %rax
    movq    %rax, 0(%rsp)           /* tentative memory_data (unchanged if 0 mem reads) */
    xorl    %esi, %esi              /* %esi = has_extra (0 or 1) */
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_COMPILED_FN, %eax
    je      .L_sc_make_even
    cmpl    $ASM_DTP_EVEN_PC, %eax
    je      .L_sc_clear_cdr
    cmpl    $ASM_DTP_ODD_PC, %eax
    je      .L_sc_clear_cdr
    cmpl    $ASM_DTP_SYMBOL, %eax
    je      .L_sc_symbol
    cmpl    $ASM_DTP_LEXICAL_CLOS, %eax
    je      .L_sc_closure
    cmpl    $ASM_DTP_GENERIC_FN, %eax
    je      .L_sc_generic
    cmpl    $ASM_DTP_INSTANCE, %eax
    jne     .L_slow_trampoline
    /* DTP_INSTANCE: extra = callable (CDR=0), cont = EVEN_PC(MESSAGE_DISPATCH) */
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    movq    %r10, %rdi
    andq    %rax, %rdi
    movl    $1, %esi
    movabsq $(ASM_TAG_EVEN_PC_HI | ASM_MESSAGE_DISPATCH_VMA), %r10
    jmp     .L_sc_commit
.L_sc_generic:
    /* DTP_GENERIC_FUNCTION: extra = callable (CDR=0), cont = EVEN_PC(GENERIC_DISPATCH) */
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    movq    %r10, %rdi
    andq    %rax, %rdi
    movl    $1, %esi
    movabsq $(ASM_TAG_EVEN_PC_HI | ASM_GENERIC_DISPATCH_VMA), %r10
    jmp     .L_sc_commit
.L_sc_symbol:
    /* 1-hop symbol function cell at symbol_vma + 2 (DATA_READ, atomic memory_data) */
    leal    2(%r10d), %r9d
    movabsq $ASM_TAG_LOCATIVE_HI, %rax
    orq     %rax, %r9
    xorl    %edi, %edi              /* IVORY_MEM_DATA_READ */
    READ_CYCLE_FAST                 /* %r10 = fn_cell */
    movq    %r10, 0(%rsp)           /* tentative memory_data */
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_COMPILED_FN, %eax
    je      .L_sc_make_even
    cmpl    $ASM_DTP_EVEN_PC, %eax
    je      .L_sc_clear_cdr
    cmpl    $ASM_DTP_ODD_PC, %eax
    je      .L_sc_clear_cdr
    cmpl    $ASM_DTP_LEXICAL_CLOS, %eax
    jne     .L_slow_trampoline
.L_sc_closure:
    /* DTP_LEXICAL_CLOSURE: [clos_vma] = env, [clos_vma+1] = inner_fn */
    movl    %r10d, 8(%rsp)
    movl    %r10d, %r9d
    movabsq $ASM_TAG_LOCATIVE_HI, %rax
    orq     %rax, %r9
    xorl    %edi, %edi              /* IVORY_MEM_DATA_READ */
    READ_CYCLE_FAST                 /* %r10 = env_word */
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    andq    %rax, %r10
    movq    %r10, 16(%rsp)          /* save extra_word = env_word (CDR=0) */
    movl    8(%rsp), %r9d
    incl    %r9d
    movabsq $ASM_TAG_LOCATIVE_HI, %rax
    orq     %rax, %r9
    xorl    %edi, %edi              /* IVORY_MEM_DATA_READ */
    READ_CYCLE_FAST                 /* %r10 = inner_fn */
    movq    %r10, 0(%rsp)           /* tentative memory_data = inner_fn */
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_COMPILED_FN, %eax
    jne     .L_slow_trampoline
    movq    16(%rsp), %rdi          /* extra_word */
    movl    $1, %esi                /* has_extra = 1 */
.L_sc_make_even:
    movl    %r10d, %r10d
    movabsq $ASM_TAG_EVEN_PC_HI, %rax
    orq     %rax, %r10
    jmp     .L_sc_commit
.L_sc_clear_cdr:
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    andq    %rax, %r10
.L_sc_commit:
    /* Pre-check 2-word (or 3-word if has_extra) push from s0 = cur_sp - is_sp_pop */
    movl    %r13d, %eax
    subl    %r11d, %eax             /* s0 */
    leal    1(%eax), %ecx           /* s1 */
    leal    2(%eax), %edx           /* s2 */
    leal    (%edx,%esi), %r8d       /* s_last = s2 + has_extra */
    movl    %r8d, %r9d
    subl    CPU_OFF_SC_LOWER(%rbx), %r9d
    cmpl    $112, %r9d
    jae     .L_slow_trampoline
    movl    CPU_OFF_SC_OVERFLOW(%rbx), %r9d
    movl    %ecx, %eax
    xorl    %r9d, %eax
    testl   $0x7C, %eax
    jz      .L_slow_trampoline
    movl    %edx, %eax
    xorl    %r9d, %eax
    testl   $0x7C, %eax
    jz      .L_slow_trampoline
    testl   %esi, %esi
    jz      1f
    movl    %r8d, %eax
    xorl    %r9d, %eax
    testl   $0x7C, %eax
    jz      .L_slow_trampoline
1:
    /* Commit atomically! */
    movq    0(%rsp), %rax
    movq    %rax, CPU_OFF_MEMORY_DATA(%rbx)
    movq    CPU_OFF_CONT(%rbx), %rax
    movabsq $ASM_WORD_NO_CDR_MASK, %r9
    andq    %r9, %rax
    movabsq $ASM_CDR_JUMP_HI, %r9
    orq     %r9, %rax
    andl    $127, %ecx
    movq    %rax, CPU_OFF_STACK_CACHE(%rbx,%rcx,8)

    movl    CPU_OFF_CR(%rbx), %eax
    movabsq $(ASM_CDR_JUMP_HI | ASM_TAG_FIXNUM_HI), %r9
    orq     %r9, %rax
    movl    %edx, %ecx
    andl    $127, %ecx
    movq    %rax, CPU_OFF_STACK_CACHE(%rbx,%rcx,8)

    movl    %r8d, %r13d
    testl   %esi, %esi
    jz      2f
    andl    $127, %r8d
    movq    %rdi, %r12
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%r8,8)
    movl    CPU_OFF_CR(%rbx), %ecx
    orl     $0x00400100, %ecx       /* call_started=1, extra_argument=1 */
    movl    %ecx, CPU_OFF_CR(%rbx)
    movq    %r10, CPU_OFF_CONT(%rbx)
    NEXT_STRIDE
2:
    movq    %rax, %r12
    movl    CPU_OFF_CR(%rbx), %ecx
    andl    $~0x00000100, %ecx      /* extra_argument=0 */
    orl     $0x00400000, %ecx       /* call_started=1 */
    movl    %ecx, CPU_OFF_CR(%rbx)
    movq    %r10, CPU_OFF_CONT(%rbx)
    NEXT_STRIDE

    .p2align 4
.L_op_return_multiple:
    /* OP_RETURN_MULTIPLE (0104): imm or SP-pop count 0..16; EFFECT/VALUE/MULTIPLE + 1-hop RETURN */
    shrq    $32, %rdx
    movl    %edx, %eax
    shrl    $8, %eax
    andl    $3, %eax                /* mode */
    movzbl  %dl, %ecx               /* offset */
    xorl    %edi, %edi              /* is_sp_pop = 0 */
    cmpl    $3, %eax                /* IVORY_ADDR_IMMEDIATE */
    je      1f
    cmpl    $2, %eax                /* IVORY_ADDR_SP */
    jne     .L_slow_trampoline
    testl   %ecx, %ecx
    jnz     .L_slow_trampoline
    /* SP-pop: peek TOS fixnum count */
    movl    %r13d, %eax
    subl    CPU_OFF_SC_LOWER(%rbx), %eax
    cmpl    $128, %eax
    jae     .L_slow_trampoline
    movq    %r12, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movl    %r12d, %ecx             /* count */
    movl    $1, %edi                /* is_sp_pop = 1 */
1:
    cmpl    $16, %ecx
    ja      .L_slow_trampoline      /* > 16 or negative -> C */
    movl    %ecx, 0(%rsp)           /* count (0..16) */
    movl    %edi, 4(%rsp)           /* is_sp_pop (0..1) */
    /* Compute src_base = cur_sp - is_sp_pop - count + 1; validate if count > 0 */
    movl    %r13d, %eax
    subl    %edi, %eax
    subl    %ecx, %eax
    incl    %eax                    /* src_base */
    movl    %eax, 8(%rsp)
    testl   %ecx, %ecx
    jz      2f
    movl    %r13d, %edx
    subl    CPU_OFF_SC_LOWER(%rbx), %edx
    cmpl    $128, %edx
    jae     .L_slow_trampoline
    subl    %r14d, %eax             /* src_base - fp_vma */
    cmpl    $128, %eax              /* guarantees src_base >= fp_vma & all srcs in SC! */
    jae     .L_slow_trampoline
2:
    movl    CPU_OFF_CR(%rbx), %r9d
    testl   $0x07000000, %r9d       /* cleanup_catch | cleanup_bindings | trap_on_exit */
    jnz     .L_slow_trampoline
    movl    %r9d, %r8d
    shrl    $18, %r8d
    andl    $3, %r8d                /* disp */
    cmpl    $2, %r8d
    je      .L_rm_disp_return

    /* Single-hop EFFECT(0) / VALUE(1) / MULTIPLE(3) */
    movq    CPU_OFF_CONT(%rbx), %r11
    movq    %r11, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    subl    $ASM_DTP_EVEN_PC, %eax
    cmpl    $1, %eax
    ja      .L_slow_trampoline
    movl    %eax, %edx              /* %edx = next_phase */

    movl    %r9d, %eax
    shrl    $9, %eax
    andl    $0xFF, %eax             /* caller_frame_size */
    movl    %r14d, %esi
    subl    %eax, %esi              /* new_fp */
    movl    CPU_OFF_SC_LOWER(%rbx), %eax
    cmpl    %eax, %esi
    jb      .L_slow_trampoline      /* new_fp < sc_lower -> C refill */
    movl    %r14d, %edi
    subl    %eax, %edi              /* fp_vma - sc_lower */
    cmpl    $127, %edi
    jae     .L_slow_trampoline

    testl   %r8d, %r8d
    jz      .L_rm_chk_eff
    cmpl    $1, %r8d
    je      .L_rm_chk_val
    /* MULTIPLE (3): pushes count + 1 words at fp_vma .. fp_vma + count */
    leal    (%edi,%ecx), %r9d       /* fp_vma + count - sc_lower */
    cmpl    $112, %r9d
    jae     .L_slow_trampoline
    movl    CPU_OFF_SC_OVERFLOW(%rbx), %r9d
    movl    %r14d, %eax
    xorl    %r9d, %eax
    testl   $0x7C, %eax
    jz      .L_slow_trampoline
    andl    $0x7C, %r9d
    subl    %r14d, %r9d
    andl    $0x7F, %r9d             /* dist to overflow block */
    leal    1(%ecx), %eax           /* n_pushes = count + 1 */
    cmpl    %eax, %r9d
    jb      .L_slow_trampoline
    jmp     .L_rm_read_fp
.L_rm_chk_eff:
    leal    -1(%r14d), %r9d
    subl    %eax, %r9d
    cmpl    $128, %r9d
    jae     .L_slow_trampoline
    jmp     .L_rm_read_fp
.L_rm_chk_val:
    cmpl    $112, %edi
    jae     .L_slow_trampoline
    movl    %r14d, %eax
    xorl    CPU_OFF_SC_OVERFLOW(%rbx), %eax
    testl   $0x7C, %eax
    jz      .L_slow_trampoline
.L_rm_read_fp:
    movl    %r14d, %edi
    andl    $127, %edi
    movq    CPU_OFF_STACK_CACHE(%rbx,%rdi,8), %r9  /* fp0 */
    leal    1(%r14d), %edi
    andl    $127, %edi
    movq    CPU_OFF_STACK_CACHE(%rbx,%rdi,8), %rax /* fp1 */
    testl   $0x38000000, %eax       /* restored CR has trace bits -> C */
    jnz     .L_slow_trampoline

    /* Commit caller frame */
    movabsq $ASM_WORD_NO_CDR_MASK, %rdi
    andq    %rdi, %r9
    movq    %r9, CPU_OFF_CONT(%rbx)
    movl    %eax, CPU_OFF_CR(%rbx)
    andl    $0xFF, %eax
    addl    %esi, %eax
    movabsq $ASM_TAG_LOCATIVE_HI, %rdi
    orq     %rdi, %rax
    movq    %rax, CPU_OFF_LP(%rbx)

    testl   %r8d, %r8d
    jz      .L_rm_do_eff
    cmpl    $1, %r8d
    je      .L_rm_do_val
    /* MULTIPLE (3): forward copy count words from src_base -> fp_vma, then push FIXNUM(count) */
    movl    %r14d, %edi             /* dst = fp_vma */
    testl   %ecx, %ecx
    jz      3f
    movl    8(%rsp), %r9d           /* src = src_base */
    movabsq $ASM_WORD_NO_CDR_MASK, %r10
4:
    movl    %r9d, %eax
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %rax
    andq    %r10, %rax
    movl    %edi, %r8d
    andl    $127, %r8d
    movq    %rax, CPU_OFF_STACK_CACHE(%rbx,%r8,8)
    incl    %r9d
    incl    %edi
    decl    %ecx
    jnz     4b
3:
    movl    0(%rsp), %eax           /* zero-extended count */
    movabsq $ASM_TAG_FIXNUM_HI, %r10
    leaq    (%rax,%r10), %r12
    movl    %edi, %r13d             /* SP = fp_vma + count */
    andl    $127, %edi
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%rdi,8)
    movl    %esi, %r14d             /* FP = new_fp */
    movl    %r11d, %eax
    movl    %edx, %ecx
    jmp     .L_jump_target_pc_step_chk_irq
.L_rm_do_eff:
    leal    -1(%r14d), %r13d
    movl    %esi, %r14d
    movl    %r13d, %edi
    andl    $127, %edi
    movq    CPU_OFF_STACK_CACHE(%rbx,%rdi,8), %r12
    movl    %r11d, %eax
    movl    %edx, %ecx
    jmp     .L_jump_target_pc_step_chk_irq
.L_rm_do_val:
    movabsq $ASM_WORD_NIL, %r12
    testl   %ecx, %ecx
    jz      5f
    movl    8(%rsp), %edi           /* src_base */
    andl    $127, %edi
    movq    CPU_OFF_STACK_CACHE(%rbx,%rdi,8), %r12
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    andq    %rax, %r12
5:
    movl    %r14d, %r13d
    movl    %esi, %r14d
    movl    %r13d, %edi
    andl    $127, %edi
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%rdi,8)
    movl    %r11d, %eax
    movl    %edx, %ecx
    jmp     .L_jump_target_pc_step_chk_irq

.L_rm_disp_return:
    /* Atomic 1-hop IVORY_DISP_RETURN (2) -> caller EFFECT(0)/VALUE(1)/MULTIPLE(3) */
    movl    %r9d, %eax
    shrl    $9, %eax
    andl    $0xFF, %eax             /* caller_frame_size */
    cmpl    $2, %eax
    jb      .L_slow_trampoline
    movl    %r14d, %esi
    subl    %eax, %esi              /* %esi = caller_fp */
    movl    CPU_OFF_SC_LOWER(%rbx), %eax
    cmpl    %eax, %esi
    jb      .L_slow_trampoline
    movl    %r14d, %edi
    subl    %eax, %edi              /* fp_vma - sc_lower */
    cmpl    $127, %edi
    jae     .L_slow_trampoline
    /* Pre-check intermediate staging pushes (stage_pushes = count + is_sp_pop) at fp_vma */
    movl    0(%rsp), %r8d
    addl    4(%rsp), %r8d           /* stage_pushes */
    testl   %r8d, %r8d
    jz      1f
    leal    -1(%edi,%r8d), %r9d     /* (fp_vma + stage_pushes - 1) - sc_lower */
    cmpl    $112, %r9d
    jae     .L_slow_trampoline
    movl    CPU_OFF_SC_OVERFLOW(%rbx), %r9d
    movl    %r14d, %ecx
    xorl    %r9d, %ecx
    testl   $0x7C, %ecx
    jz      .L_slow_trampoline
    andl    $0x7C, %r9d
    subl    %r14d, %r9d
    andl    $0x7F, %r9d
    cmpl    %r8d, %r9d
    jb      .L_slow_trampoline
1:
    /* Read callee's fp0 (final_next_pc) & fp1 (caller_cr) */
    movl    %r14d, %edi
    andl    $127, %edi
    movq    CPU_OFF_STACK_CACHE(%rbx,%rdi,8), %r11 /* final_next_pc */
    leal    1(%r14d), %edi
    andl    $127, %edi
    movq    CPU_OFF_STACK_CACHE(%rbx,%rdi,8), %r9  /* caller_cr */
    testl   $0x3F000000, %r9d       /* caller cleanup | trace bits -> C */
    jnz     .L_slow_trampoline
    movl    %r9d, %r8d
    shrl    $18, %r8d
    andl    $3, %r8d                /* caller_disp */
    cmpl    $2, %r8d
    je      .L_slow_trampoline      /* 2-hop RETURN_MULTIPLE -> C */
    /* Validate final_next_pc is EVEN_PC or ODD_PC */
    movq    %r11, %rcx
    shrq    $32, %rcx
    andl    $0x3F, %ecx
    subl    $ASM_DTP_EVEN_PC, %ecx
    cmpl    $1, %ecx
    ja      .L_slow_trampoline
    movl    %ecx, %edx              /* %edx = final_phase */
    /* Pre-check grand_fp and caller_fp bounds */
    movl    %r9d, %ecx
    shrl    $9, %ecx
    andl    $0xFF, %ecx
    movl    %esi, %edi
    subl    %ecx, %edi              /* grand_fp */
    cmpl    %eax, %edi
    jb      .L_slow_trampoline
    movl    %edi, 12(%rsp)          /* save grand_fp */
    movl    %esi, %edi
    subl    %eax, %edi              /* caller_fp - sc_lower */
    cmpl    $127, %edi
    jae     .L_slow_trampoline
    testl   %r8d, %r8d
    jz      2f
    cmpl    $1, %r8d
    je      3f
    /* Caller MULTIPLE (3): pushes count + 1 words at caller_fp .. caller_fp + count */
    movl    0(%rsp), %ecx           /* count */
    leal    (%edi,%ecx), %r9d
    cmpl    $112, %r9d
    jae     .L_slow_trampoline
    movl    CPU_OFF_SC_OVERFLOW(%rbx), %r9d
    movl    %esi, %eax
    xorl    %r9d, %eax
    testl   $0x7C, %eax
    jz      .L_slow_trampoline
    andl    $0x7C, %r9d
    subl    %esi, %r9d
    andl    $0x7F, %r9d
    incl    %ecx                    /* count + 1 */
    cmpl    %ecx, %r9d
    jb      .L_slow_trampoline
    jmp     4f
2:
    leal    -1(%esi), %r9d
    subl    %eax, %r9d
    cmpl    $128, %r9d
    jae     .L_slow_trampoline
    jmp     4f
3:
    cmpl    $112, %edi
    jae     .L_slow_trampoline
    movl    %esi, %eax
    xorl    CPU_OFF_SC_OVERFLOW(%rbx), %eax
    testl   $0x7C, %eax
    jz      .L_slow_trampoline
4:
    movl    %esi, %edi
    andl    $127, %edi
    movq    CPU_OFF_STACK_CACHE(%rbx,%rdi,8), %rax /* g_fp0 */
    movq    %rax, 24(%rsp)
    leal    1(%esi), %edi
    andl    $127, %edi
    movq    CPU_OFF_STACK_CACHE(%rbx,%rdi,8), %rax /* g_fp1 */
    testl   $0x38000000, %eax       /* grandparent trace bits -> C */
    jnz     .L_slow_trampoline
    movl    %eax, 16(%rsp)          /* save g_fp1 (32-bit CR) */

    /* Commit atomically! Step 1: stage values at fp_vma (mirrors C dead stack_cache) */
    movl    0(%rsp), %ecx           /* count */
    movl    %r14d, %edi             /* dst = fp_vma */
    testl   %ecx, %ecx
    jz      5f
    movl    8(%rsp), %r9d           /* src = src_base */
    movabsq $ASM_WORD_NO_CDR_MASK, %r10
6:
    movl    %r9d, %eax
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %rax
    andq    %r10, %rax
    movl    %edi, 20(%rsp)
    andl    $127, %edi
    movq    %rax, CPU_OFF_STACK_CACHE(%rbx,%rdi,8)
    movl    20(%rsp), %edi
    incl    %r9d
    incl    %edi
    decl    %ecx
    jnz     6b
5:
    cmpl    $0, 4(%rsp)             /* is_sp_pop? */
    je      7f
    movl    0(%rsp), %eax
    movabsq $ASM_TAG_FIXNUM_HI, %r10
    orq     %r10, %rax
    andl    $127, %edi
    movq    %rax, CPU_OFF_STACK_CACHE(%rbx,%rdi,8)
7:
    /* Step 2: commit grandparent frame */
    movq    24(%rsp), %rcx          /* g_fp0 */
    movabsq $ASM_WORD_NO_CDR_MASK, %r10
    andq    %r10, %rcx
    movq    %rcx, CPU_OFF_CONT(%rbx)
    movl    16(%rsp), %eax          /* g_fp1 */
    movl    %eax, CPU_OFF_CR(%rbx)
    andl    $0xFF, %eax
    movl    12(%rsp), %edi          /* grand_fp */
    addl    %edi, %eax
    movabsq $ASM_TAG_LOCATIVE_HI, %r10
    orq     %r10, %rax
    movq    %rax, CPU_OFF_LP(%rbx)

    /* Step 3: deliver values at caller_fp (%esi) from staged fp_vma (%r14d) */
    testl   %r8d, %r8d
    jz      .L_rm_dr_eff
    cmpl    $1, %r8d
    je      .L_rm_dr_val
    /* MULTIPLE (3): copy count staged words from fp_vma -> caller_fp, push FIXNUM(count) */
    movl    0(%rsp), %ecx           /* count */
    movl    %r14d, %r9d             /* src = fp_vma (already CDR=0!) */
    movl    %edi, %r14d             /* FP = grand_fp */
    movl    %esi, %edi              /* dst = caller_fp */
    testl   %ecx, %ecx
    jz      8f
9:
    movl    %r9d, %eax
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %r10
    movl    %edi, %eax
    andl    $127, %eax
    movq    %r10, CPU_OFF_STACK_CACHE(%rbx,%rax,8)
    incl    %r9d
    incl    %edi
    decl    %ecx
    jnz     9b
8:
    movl    0(%rsp), %eax
    movabsq $ASM_TAG_FIXNUM_HI, %r10
    leaq    (%rax,%r10), %r12
    movl    %edi, %r13d             /* SP = caller_fp + count */
    andl    $127, %edi
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%rdi,8)
    movl    %r11d, %eax
    movl    %edx, %ecx
    jmp     .L_jump_target_pc_step_chk_irq
.L_rm_dr_eff:
    movl    %edi, %r14d             /* FP = grand_fp */
    leal    -1(%esi), %r13d
    movl    %r13d, %edi
    andl    $127, %edi
    movq    CPU_OFF_STACK_CACHE(%rbx,%rdi,8), %r12
    movl    %r11d, %eax
    movl    %edx, %ecx
    jmp     .L_jump_target_pc_step_chk_irq
.L_rm_dr_val:
    movabsq $ASM_WORD_NIL, %r12
    cmpl    $0, 0(%rsp)
    je      10f
    movl    %r14d, %eax
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %r12
10:
    movl    %edi, %r14d             /* FP = grand_fp */
    movl    %esi, %r13d
    movl    %r13d, %edi
    andl    $127, %edi
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%rdi,8)
    movl    %r11d, %eax
    movl    %edx, %ecx
    jmp     .L_jump_target_pc_step_chk_irq

    .p2align 4
.L_op_push_instance_var:
    /* OP_PUSH_INSTANCE_VARIABLE (0110): raw 8-bit slot index in <7:0> (ignores mode <9:8>) */
    shrq    $32, %rdx
    movzbl  %dl, %esi               /* idx (0..255, preserved by READ_CYCLE_FAST!) */
    CHECK_PUSH_FAST                 /* %ecx = new_sp */
    movl    %ecx, 0(%rsp)           /* save new_sp */
    leal    2(%r14d), %eax
    subl    CPU_OFF_SC_LOWER(%rbx), %eax
    cmpl    $127, %eax              /* ensures fp+2 and fp+3 are in SC */
    jae     .L_slow_trampoline
    leal    2(%r14d), %eax
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %r9  /* mt */
    leal    3(%r14d), %eax
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %r10 /* self */
    movq    %r9, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_ARRAY, %eax
    jne     .L_slow_trampoline
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    subl    $ASM_DTP_INSTANCE, %eax
    cmpl    $3, %eax                /* DTP_INSTANCE..DTP_STRING_INSTANCE (16..19) */
    ja      .L_slow_trampoline
    movl    %r9d, 4(%rsp)           /* save mt_vma */
    movq    %r10, 8(%rsp)           /* save self */
    /* Read mapping-table header (HEADER_READ = 6) */
    movl    $6, %edi
    READ_CYCLE_FAST                 /* %r10 = mt_hdr */
    movl    %r10d, %eax
    andl    $0x7FFF, %eax           /* short_length */
    cmpl    %eax, %esi
    jae     .L_slow_trampoline
    /* Read mapping-table entry at mt_vma + 1 + idx (DATA_READ = 0) */
    movl    4(%rsp), %r9d
    leal    1(%r9d,%esi), %r9d
    movabsq $ASM_TAG_LOCATIVE_HI, %rax
    orq     %rax, %r9
    xorl    %edi, %edi
    READ_CYCLE_FAST                 /* %r10 = entry */
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movl    %r10d, 16(%rsp)         /* save slot_offset */
    /* If self.cdr_code == IVORY_CDR_NEXT (0), validate via STRUCTURE_OFFSET (7) */
    movq    8(%rsp), %r9
    movq    %r9, %rax
    shrq    $38, %rax
    andl    $3, %eax
    movl    $0, 20(%rsp)            /* need_cdr_nil = 0 */
    testl   %eax, %eax
    jnz     1f
    movl    $7, %edi                /* IVORY_MEM_STRUCTURE_OFFSET */
    READ_CYCLE_FAST                 /* bails on HFWD / GC_FORWARD */
    movl    $1, 20(%rsp)            /* need_cdr_nil = 1 */
1:
    /* Read instance slot at self.pointer + slot_offset (DATA_READ = 0) */
    movl    8(%rsp), %r9d
    addl    16(%rsp), %r9d
    movabsq $ASM_TAG_LOCATIVE_HI, %rax
    orq     %rax, %r9
    xorl    %edi, %edi
    READ_CYCLE_FAST                 /* %r10 = val (original CDR) */
    /* Commit atomically! */
    movq    %r10, CPU_OFF_MEMORY_DATA(%rbx)
    cmpl    $0, 20(%rsp)
    je      2f
    movq    8(%rsp), %rax
    movabsq $0x0000004000000000, %rcx /* IVORY_CDR_NIL (1) << 38 */
    orq     %rcx, %rax
    leal    3(%r14d), %ecx
    andl    $127, %ecx
    movq    %rax, CPU_OFF_STACK_CACHE(%rbx,%rcx,8)
2:
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    andq    %rax, %r10
    movl    0(%rsp), %ecx           /* new_sp */
    COMMIT_PUSH %r10
    NEXT_STRIDE

    .p2align 4
.L_op_rplaca:
    /* OP_RPLACA (0200): SIGNED imm; arg1=list/locative (%r9), arg2=new_car (%r10) */
    shrq    $32, %rdx
    LOAD_BIN_ARGS 1
    leal    1(%r11d), %eax          /* pops = 1 or 2 */
    movl    %r13d, %ecx
    subl    CPU_OFF_SC_LOWER(%rbx), %ecx
    cmpl    %eax, %ecx
    jb      .L_slow_trampoline
    movq    %r9, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_LIST, %eax
    je      1f
    cmpl    $ASM_DTP_LOCATIVE, %eax
    jne     .L_slow_trampoline
1:
    movl    %r9d, %eax
    RESOLVE_DATA_WRITE_RAM_SLOT     /* %r8=mem, %rdx=slot, %esi=pma, %r10=merged word */
    movq    %r10, (%rdx)
    MARK_RAM_DIRTY_PMA
    leal    1(%r11d), %eax
    subl    %eax, %r13d
    movl    %r13d, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r12
    NEXT_STRIDE

    .p2align 4
.L_op_rplacd:
    /* OP_RPLACD (0201): SIGNED imm; arg1=list/locative (%r9), arg2=new_cdr (%r10) */
    shrq    $32, %rdx
    LOAD_BIN_ARGS 1
    leal    1(%r11d), %eax          /* pops = 1 or 2 */
    movl    %r13d, %ecx
    subl    CPU_OFF_SC_LOWER(%rbx), %ecx
    cmpl    %eax, %ecx
    jb      .L_slow_trampoline
    movq    %r9, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_LIST, %eax
    je      .L_rplacd_list
    cmpl    $ASM_DTP_LOCATIVE, %eax
    jne     .L_slow_trampoline
    /* DTP_LOCATIVE: DATA_WRITE at vma, no memory_data update */
    movl    %r9d, %eax
    RESOLVE_DATA_WRITE_RAM_SLOT
    movq    %r10, (%rdx)
    MARK_RAM_DIRTY_PMA
    leal    1(%r11d), %eax
    subl    %eax, %r13d
    movl    %r13d, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r12
    NEXT_STRIDE
.L_rplacd_list:
    movq    %r10, 0(%rsp)           /* new_cdr */
    movl    %r9d, 8(%rsp)           /* list_vma */
    movl    $9, %edi                /* IVORY_MEM_CDR_READ */
    READ_CYCLE_FAST                 /* %r10 = cell (original CDR) */
    movq    %r10, %rax
    shrq    $38, %rax
    andl    $3, %eax
    cmpl    $2, %eax                /* MUST be IVORY_CDR_NORMAL (2) */
    jne     .L_slow_trampoline
    movq    %r10, 16(%rsp)          /* save cell for memory_data commit */
    movl    8(%rsp), %eax
    incl    %eax                    /* vma + 1 */
    movq    0(%rsp), %r10           /* new_cdr */
    RESOLVE_DATA_WRITE_RAM_SLOT
    /* Commit atomically! */
    movq    16(%rsp), %rax
    movq    %rax, CPU_OFF_MEMORY_DATA(%rbx)
    movq    %r10, (%rdx)
    MARK_RAM_DIRTY_PMA
    leal    1(%r11d), %eax
    subl    %eax, %r13d
    movl    %r13d, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r12
    NEXT_STRIDE

/* Helper macros for atomic plist walk in .L_op_rgetf (24(%rsp) = pre-checked mem, 8(%rsp) = last_mem_data).
 * Input: %eax = vma. Output: %r10 = word (original CDR). Preserves: %rcx, %rdx, %rsi, %rdi, %r11. */
.macro RGETF_READ_DATA
    movl    %eax, %r9d
    subl    CPU_OFF_SC_LOWER(%rbx), %r9d
    cmpl    $128, %r9d
    jb      .L_slow_trampoline
    movq    24(%rsp), %r8
    cmpl    $0xF8000000, %eax
    jae     .L_rgd_z31_\@
    movl    %eax, %r9d
    shrl    $8, %r9d
    movl    %r9d, %r10d
    andl    $1023, %r10d
    leaq    (%r10,%r10,2), %r10
    shlq    $3, %r10
    leaq    MEM_OFF_MAP_CACHE(%r8,%r10), %r8
    cmpb    $0, MC_OFF_VALID(%r8)
    je      .L_slow_trampoline
    cmpl    %r9d, MC_OFF_VPN(%r8)
    jne     .L_slow_trampoline
    movq    MC_OFF_HOST_PAGE(%r8), %r9
    testq   %r9, %r9
    jz      .L_slow_trampoline
    andl    $0xFF, %eax
    movq    (%r9,%rax,8), %r10
    movabsq $ASM_WORD_MASK, %r9
    andq    %r9, %r10
    movq    %r10, %r9
    shrq    $32, %r9
    andl    $0x3F, %r9d
    cmpl    $8, %r9d
    jb      .L_slow_trampoline
    cmpl    $ASM_DTP_LOGIC_VAR, %r9d
    je      .L_slow_trampoline
    cmpl    $ASM_DTP_GC_FORWARD, %r9d
    je      .L_slow_trampoline
    cmpb    $0, MC_OFF_TRANSPORT_TRAP(%r8)
    je      .L_rgd_done_\@
    movabsq $ASM_POINTER_DTP_MASK, %rax
    btq     %r9, %rax
    jnc     .L_rgd_done_\@
    movl    %r10d, %eax
    shrl    $27, %eax
    cmpl    $31, %eax
    je      .L_rgd_done_\@
    testl   %eax, %eax
    jz      .L_rgd_eph_\@
    btl     %eax, CPU_OFF_ZONE_OLDSPACE(%rbx)
    jc      .L_slow_trampoline
    jmp     .L_rgd_done_\@
.L_rgd_eph_\@:
    testl   $1, CPU_OFF_ZONE_OLDSPACE(%rbx)
    jnz     .L_slow_trampoline
    movl    %r10d, %eax
    shrl    $21, %eax
    andl    $31, %eax
    movl    CPU_OFF_EPH_OLDSPACE(%rbx), %r9d
    shrxl   %eax, %r9d, %r9d
    andl    $1, %r9d
    movl    %r10d, %eax
    shrl    $26, %eax
    andl    $1, %eax
    cmpl    %eax, %r9d
    je      .L_slow_trampoline
    jmp     .L_rgd_done_\@
.L_rgd_z31_\@:
    andl    $0x07FFFFFF, %eax
    cmpl    MEM_OFF_RAM_WORDS(%r8), %eax
    jae     .L_rgd_prom_\@
    movq    MEM_OFF_RAM(%r8), %r9
    testq   %r9, %r9
    jz      .L_slow_trampoline
    movq    (%r9,%rax,8), %r10
    jmp     .L_rgd_z31_chk_\@
.L_rgd_prom_\@:
    subl    $0x07FE0000, %eax
    cmpl    $0x40, %eax
    jb      .L_slow_trampoline
    cmpl    MEM_OFF_BOOT_PROM_WORDS(%r8), %eax
    jae     .L_slow_trampoline
    movq    MEM_OFF_BOOT_PROM(%r8), %r9
    testq   %r9, %r9
    jz      .L_slow_trampoline
    movq    (%r9,%rax,8), %r10
.L_rgd_z31_chk_\@:
    movabsq $ASM_WORD_MASK, %r9
    andq    %r9, %r10
    movq    %r10, %r9
    shrq    $32, %r9
    andl    $0x3F, %r9d
    cmpl    $8, %r9d
    jb      .L_slow_trampoline
    cmpl    $ASM_DTP_LOGIC_VAR, %r9d
    je      .L_slow_trampoline
    cmpl    $ASM_DTP_GC_FORWARD, %r9d
    je      .L_slow_trampoline
.L_rgd_done_\@:
    movq    %r10, 8(%rsp)
.endm

.macro RGETF_READ_CDR
    movl    %eax, %r9d
    subl    CPU_OFF_SC_LOWER(%rbx), %r9d
    cmpl    $128, %r9d
    jb      .L_slow_trampoline
    movq    24(%rsp), %r8
    cmpl    $0xF8000000, %eax
    jae     .L_rgc_z31_\@
    movl    %eax, %r9d
    shrl    $8, %r9d
    movl    %r9d, %r10d
    andl    $1023, %r10d
    leaq    (%r10,%r10,2), %r10
    shlq    $3, %r10
    leaq    MEM_OFF_MAP_CACHE(%r8,%r10), %r8
    cmpb    $0, MC_OFF_VALID(%r8)
    je      .L_slow_trampoline
    cmpl    %r9d, MC_OFF_VPN(%r8)
    jne     .L_slow_trampoline
    movq    MC_OFF_HOST_PAGE(%r8), %r9
    testq   %r9, %r9
    jz      .L_slow_trampoline
    andl    $0xFF, %eax
    movq    (%r9,%rax,8), %r10
    jmp     .L_rgc_chk_\@
.L_rgc_z31_\@:
    andl    $0x07FFFFFF, %eax
    cmpl    MEM_OFF_RAM_WORDS(%r8), %eax
    jae     .L_rgc_prom_\@
    movq    MEM_OFF_RAM(%r8), %r9
    testq   %r9, %r9
    jz      .L_slow_trampoline
    movq    (%r9,%rax,8), %r10
    jmp     .L_rgc_chk_\@
.L_rgc_prom_\@:
    subl    $0x07FE0000, %eax
    cmpl    $0x40, %eax
    jb      .L_slow_trampoline
    cmpl    MEM_OFF_BOOT_PROM_WORDS(%r8), %eax
    jae     .L_slow_trampoline
    movq    MEM_OFF_BOOT_PROM(%r8), %r9
    testq   %r9, %r9
    jz      .L_slow_trampoline
    movq    (%r9,%rax,8), %r10
.L_rgc_chk_\@:
    movabsq $ASM_WORD_MASK, %r9
    andq    %r9, %r10
    movq    %r10, %r9
    shrq    $32, %r9
    andl    $0x3F, %r9d
    movabsq $0x00000020000000CC, %rax /* HDR_P(2)|HDR_I(3)|HFWD(6)|EFWD(7)|GCFWD(37) */
    btq     %r9, %rax
    jc      .L_slow_trampoline
    movq    %r10, 8(%rsp)
.endm

    .p2align 4
.L_op_rgetf:
    /* OP_RGETF (0225): SIGNED imm; arg1=ind (%r9), arg2=plist (%r10), %r11d=is_sp_pop */
    shrq    $32, %rdx
    LOAD_BIN_ARGS 1
    /* Extended numeric indicator traps to C */
    movq    %r9, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    subl    $ASM_DTP_DOUBLE_FLOAT, %eax
    cmpl    $4, %eax
    jbe     .L_slow_trampoline
    /* Pre-check 2-word result push at p1 = cur_sp - is_sp_pop, p2 = p1 + 1 */
    movl    %r13d, %ecx
    subl    %r11d, %ecx             /* p1 */
    leal    1(%ecx), %edi           /* p2 */
    movl    %edi, %eax
    subl    CPU_OFF_SC_LOWER(%rbx), %eax
    cmpl    $112, %eax
    jae     .L_slow_trampoline
    movl    CPU_OFF_SC_OVERFLOW(%rbx), %r8d
    movl    %ecx, %eax
    xorl    %r8d, %eax
    testl   $0x7C, %eax
    jz      .L_slow_trampoline
    movl    %edi, %eax
    xorl    %r8d, %eax
    testl   $0x7C, %eax
    jz      .L_slow_trampoline
    /* Fast exit for empty plist (DTP_NIL): 0 memory reads, memory_data unchanged */
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_NIL, %eax
    jne     1f
    movabsq $ASM_WORD_NIL, %r12
    movl    %edi, %r13d
    andl    $127, %ecx
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%rcx,8)
    andl    $127, %edi
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%rdi,8)
    NEXT_STRIDE
1:
    movq    CPU_OFF_MEM(%rbx), %r8
    testq   %r8, %r8
    jz      .L_slow_trampoline
    cmpl    $0, MEM_OFF_NUM_WATCHPOINTS(%r8)
    jne     .L_slow_trampoline
    movq    %r8, 24(%rsp)           /* pre-validated mem */
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    andq    %rax, %r9
    movq    %r9, 0(%rsp)            /* ind_w (CDR=0) for EQ compare */
    movl    $64, 16(%rsp)           /* hop cap (prevents cyclic list hang) */
.L_rgetf_loop:
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_NIL, %eax
    je      .L_rgetf_not_found
    cmpl    $ASM_DTP_LIST, %eax
    jne     .L_slow_trampoline
    decl    16(%rsp)
    js      .L_slow_trampoline
    /* Read key cell at cur.pointer (DATA_READ + CDR_CODE) */
    movl    %r10d, %esi
    movl    %esi, %eax
    RGETF_READ_DATA                 /* %r10 = cell (original CDR), 8(%rsp) = cell */
    movabsq $ASM_WORD_NO_CDR_MASK, %rdx
    andq    %r10, %rdx              /* %rdx = car_ind (CDR=0) */
    shrq    $38, %r10
    andl    $3, %r10d
    cmpl    $0, %r10d               /* IVORY_CDR_NEXT */
    je      .L_rg_k_next
    cmpl    $1, %r10d               /* IVORY_CDR_NIL */
    je      .L_rg_k_nil
    cmpl    $2, %r10d               /* IVORY_CDR_NORMAL */
    jne     .L_slow_trampoline
    leal    1(%esi), %eax
    RGETF_READ_DATA                 /* %r10 = tail, 8(%rsp) = tail */
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    andq    %rax, %r10
    jmp     .L_rg_cmp
.L_rg_k_next:
    leal    1(%esi), %eax
    movabsq $ASM_TAG_LIST_HI, %r8
    leaq    (%rax,%r8), %r10        /* tail = DTP_LIST(cur + 1) */
    jmp     .L_rg_cmp
.L_rg_k_nil:
    movabsq $ASM_WORD_NIL, %r10
.L_rg_cmp:
    cmpq    0(%rsp), %rdx           /* EQ(car_ind, ind_w)? */
    je      .L_rgetf_found
    /* Mismatch: check tail (%r10) is NIL or LIST, then CDR past value cell */
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_NIL, %eax
    je      .L_rgetf_not_found
    cmpl    $ASM_DTP_LIST, %eax
    jne     .L_slow_trampoline
    movl    %r10d, %esi
    movl    %esi, %eax
    RGETF_READ_CDR                  /* %r10 = tail_cell (CDR_READ: no TT!), 8(%rsp) = tail_cell */
    shrq    $38, %r10
    andl    $3, %r10d
    cmpl    $0, %r10d               /* IVORY_CDR_NEXT */
    je      .L_rg_v_next
    cmpl    $1, %r10d               /* IVORY_CDR_NIL -> next cur is NIL */
    je      .L_rgetf_not_found
    cmpl    $2, %r10d               /* IVORY_CDR_NORMAL */
    jne     .L_slow_trampoline
    leal    1(%esi), %eax
    RGETF_READ_DATA                 /* %r10 = next_cur, 8(%rsp) = next_cur */
    jmp     .L_rgetf_loop
.L_rg_v_next:
    leal    1(%esi), %eax
    movabsq $ASM_TAG_LIST_HI, %r8
    leaq    (%rax,%r8), %r10
    jmp     .L_rgetf_loop
.L_rgetf_found:
    /* Matched key! Require tail (%r10, CDR=0) to be DTP_LIST */
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_LIST, %eax
    jne     .L_slow_trampoline
    movq    %r10, %rdx              /* save tail (CDR=0) */
    movl    %r10d, %eax
    RGETF_READ_DATA                 /* %r10 = prop_val, 8(%rsp) = prop_val */
    movq    8(%rsp), %rax
    movq    %rax, CPU_OFF_MEMORY_DATA(%rbx)
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    andq    %rax, %r10              /* prop_val (CDR=0) */
    movl    %r13d, %ecx
    subl    %r11d, %ecx             /* p1 */
    leal    1(%ecx), %r13d          /* p2 */
    andl    $127, %ecx
    movq    %r10, CPU_OFF_STACK_CACHE(%rbx,%rcx,8)
    movq    %rdx, %r12
    movl    %r13d, %edi
    andl    $127, %edi
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%rdi,8)
    NEXT_STRIDE
.L_rgetf_not_found:
    movq    8(%rsp), %rax
    movq    %rax, CPU_OFF_MEMORY_DATA(%rbx)
    movl    %r13d, %ecx
    subl    %r11d, %ecx             /* p1 */
    leal    1(%ecx), %r13d          /* p2 */
    movabsq $ASM_WORD_NIL, %r12
    andl    $127, %ecx
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%rcx,8)
    movl    %r13d, %edi
    andl    $127, %edi
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%rdi,8)
    NEXT_STRIDE

    .p2align 4
.L_op_store_conditional:
    /* OP_STORE_CONDITIONAL (0233): SIGNED imm; pops new_val(op), old_val, addr; pushes T/NIL */
    shrq    $32, %rdx
    RESOLVE_VAL_OP 1                /* %r10 = new_val, %r11d = is_sp_pop */
    movl    %r13d, %eax
    subl    CPU_OFF_SC_LOWER(%rbx), %eax
    cmpl    $128, %eax
    jae     .L_slow_trampoline
    movl    %r13d, %ecx
    subl    %r11d, %ecx
    decl    %ecx                    /* %ecx = p_res = cur_sp - is_sp_pop - 1 (addr slot & push slot) */
    movl    %ecx, %eax
    subl    CPU_OFF_SC_LOWER(%rbx), %eax
    cmpl    $112, %eax              /* guarantees p_res >= sc_lower AND push at p_res < 112 */
    jae     .L_slow_trampoline
    movl    %ecx, %eax
    xorl    CPU_OFF_SC_OVERFLOW(%rbx), %eax
    testl   $0x7C, %eax
    jz      .L_slow_trampoline
    /* Load old_val (p_res + 1) & addr (p_res) */
    leal    1(%ecx), %eax
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %rax
    movq    %rax, 0(%rsp)           /* old_val */
    movq    %r10, 8(%rsp)           /* new_val */
    movl    %ecx, 16(%rsp)          /* p_res */
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r9 /* addr */
    movq    %r9, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_PHYS_ADDR, %eax
    je      .L_slow_trampoline
    movq    CPU_OFF_MEM(%rbx), %r8
    testq   %r8, %r8
    jz      .L_slow_trampoline
    cmpl    $0, MEM_OFF_NUM_WATCHPOINTS(%r8)
    jne     .L_slow_trampoline
    movl    %r9d, %eax
    subl    CPU_OFF_SC_LOWER(%rbx), %eax
    cmpl    $128, %eax
    jb      .L_slow_trampoline
    /* Single-lookup resolution: %rdx=host_slot, %esi=pma, %rdi=mc (or 0 for Z31), %r11b=tt */
    cmpl    $0xF8000000, %r9d
    jae     .L_scas_z31
    movl    %r9d, %ecx
    shrl    $8, %ecx                /* vpn */
    movl    %ecx, %eax
    andl    $1023, %eax
    leaq    (%rax,%rax,2), %rax
    shlq    $3, %rax
    leaq    MEM_OFF_MAP_CACHE(%r8,%rax), %rdi /* mc */
    cmpb    $0, MC_OFF_VALID(%rdi)
    je      .L_slow_trampoline
    cmpl    %ecx, MC_OFF_VPN(%rdi)
    jne     .L_slow_trampoline
    movq    MC_OFF_HOST_PAGE(%rdi), %rdx
    testq   %rdx, %rdx
    jz      .L_slow_trampoline
    movzbl  MC_OFF_TRANSPORT_TRAP(%rdi), %r11d
    movl    %r9d, %eax
    andl    $0xFF, %eax
    leaq    (%rdx,%rax,8), %rdx     /* host_slot */
    movl    MC_OFF_PPN(%rdi), %esi
    shll    $8, %esi
    orl     %eax, %esi              /* pma */
    jmp     .L_scas_read
.L_scas_z31:
    movl    %r9d, %esi
    andl    $0x07FFFFFF, %esi       /* pma */
    cmpl    MEM_OFF_RAM_WORDS(%r8), %esi
    jae     .L_slow_trampoline
    movq    MEM_OFF_RAM(%r8), %rdx
    testq   %rdx, %rdx
    jz      .L_slow_trampoline
    leaq    (%rdx,%rsi,8), %rdx
    xorl    %edi, %edi              /* mc = NULL */
    xorl    %r11d, %r11d            /* tt = 0 */
.L_scas_read:
    movq    (%rdx), %r10
    movabsq $ASM_WORD_MASK, %rax
    andq    %rax, %r10              /* cur */
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax             /* cur.dtp */
    cmpl    $8, %eax
    jb      .L_slow_trampoline
    cmpl    $ASM_DTP_LOGIC_VAR, %eax
    je      .L_slow_trampoline
    cmpl    $ASM_DTP_GC_FORWARD, %eax
    je      .L_slow_trampoline
    testl   %r11d, %r11d
    jz      .L_scas_cmp
    movabsq $ASM_POINTER_DTP_MASK, %rcx
    btq     %rax, %rcx
    jnc     .L_scas_cmp
    movl    %r10d, %ecx
    shrl    $27, %ecx
    cmpl    $31, %ecx
    je      .L_scas_cmp
    testl   %ecx, %ecx
    jz      1f
    btl     %ecx, CPU_OFF_ZONE_OLDSPACE(%rbx)
    jc      .L_slow_trampoline
    jmp     .L_scas_cmp
1:
    testl   $1, CPU_OFF_ZONE_OLDSPACE(%rbx)
    jnz     .L_slow_trampoline
    movl    %r10d, %ecx
    shrl    $21, %ecx
    andl    $31, %ecx
    movl    CPU_OFF_EPH_OLDSPACE(%rbx), %eax
    shrxl   %ecx, %eax, %eax
    andl    $1, %eax
    movl    %r10d, %ecx
    shrl    $26, %ecx
    andl    $1, %ecx
    cmpl    %ecx, %eax
    je      .L_slow_trampoline
.L_scas_cmp:
    movq    %r10, %rax
    xorq    0(%rsp), %rax           /* compare cur vs old_val ignoring CDR<39:38> */
    shlq    $26, %rax
    jnz     .L_scas_fail
    /* Match! Verify write permissions + ephemeral_ref + dcache before mutating */
    testq   %rdi, %rdi
    jz      2f
    cmpb    $0, MC_OFF_WRITE_PROTECT(%rdi)
    jne     .L_slow_trampoline
    cmpb    $0, MC_OFF_MODIFIED(%rdi)
    je      .L_slow_trampoline
    movq    8(%rsp), %r9            /* new_val */
    movq    %r9, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    movabsq $ASM_POINTER_DTP_MASK, %rcx
    btq     %rax, %rcx
    jnc     2f
    movl    %r9d, %eax
    shrl    $27, %eax
    testl   %eax, %eax
    jnz     2f
    movl    %r9d, %eax
    shrl    $24, %eax
    andl    $3, %eax
    movzbl  MC_OFF_EPH_REF(%rdi), %ecx
    btl     %eax, %ecx
    jnc     .L_slow_trampoline
2:
    PRECHECK_DCACHE_PPN_NO_HIT
    /* Commit CAS write atomically! */
    movq    %r10, CPU_OFF_MEMORY_DATA(%rbx)
    movabsq $ASM_CDR_JUMP_HI, %rax
    andq    %rax, %r10              /* preserve cur.cdr_code */
    movq    8(%rsp), %rcx
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    andq    %rax, %rcx
    orq     %rcx, %r10
    movq    %r10, (%rdx)
    MARK_RAM_DIRTY_PMA
    movl    16(%rsp), %r13d         /* p_res */
    movabsq $ASM_WORD_T, %r12
    WRITE_THROUGH_TOS
    NEXT_STRIDE
.L_scas_fail:
    movq    %r10, CPU_OFF_MEMORY_DATA(%rbx)
    movl    16(%rsp), %r13d         /* p_res */
    movabsq $ASM_WORD_NIL, %r12
    WRITE_THROUGH_TOS
    NEXT_STRIDE

    .p2align 4
.L_op_aset_1:
    /* OP_ASET_1 (0310): UNSIGNED imm; operand=index, pops array & val (total 2+is_sp_pop pops) */
    shrq    $32, %rdx
    RESOLVE_VAL_OP 0                /* %r10 = index_w, %r11d = is_sp_pop */
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movl    %r13d, %eax
    subl    CPU_OFF_SC_LOWER(%rbx), %eax
    cmpl    $128, %eax
    jae     .L_slow_trampoline
    leal    2(%r11d), %ecx          /* total pops = 2 or 3 */
    cmpl    %ecx, %eax              /* ensures cur_sp, array, val, and new_sp all in SC */
    jb      .L_slow_trampoline
    /* Load array_w (cur_sp - is_sp_pop) & val_w (cur_sp - is_sp_pop - 1) */
    movl    %r13d, %eax
    subl    %r11d, %eax
    movl    %eax, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r9 /* array_w */
    decl    %eax
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %rax
    movq    %rax, 16(%rsp)          /* val_w */
    movq    %r9, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_ARRAY, %eax
    je      1f
    cmpl    $ASM_DTP_STRING, %eax
    jne     .L_slow_trampoline
1:
    movl    %r10d, %esi             /* save index (preserved by READ_CYCLE_FAST) */
    movl    %r9d, 24(%rsp)          /* save hdr_vma */
    movl    $6, %edi                /* IVORY_MEM_HEADER_READ */
    READ_CYCLE_FAST                 /* %r10 = hdr */
    /* Verify DTP_HEADER_I (3) & header_type == IVORY_HEADER_I_ARRAY (1) => tag == 0x43 */
    movq    %r10, %rax
    shrq    $32, %rax
    cmpl    $0x43, %eax
    jne     .L_slow_trampoline
    testl   $0x00800000, %r10d      /* long_prefix_bit != 0 -> trap */
    jnz     .L_slow_trampoline
    movl    %r10d, %eax
    andl    $0x7FFF, %eax           /* short_length */
    cmpl    %eax, %esi              /* index >= short_length -> bounds trap */
    jae     .L_slow_trampoline
    movl    %r10d, %ecx
    shrl    $27, %ecx
    andl    $7, %ecx                /* packing (0..5) */
    cmpl    $5, %ecx
    ja      .L_slow_trampoline
    movl    %r10d, %edx
    shrl    $30, %edx               /* elt_type (0..3) */
    movq    %r10, 0(%rsp)           /* tentative memory_data = hdr */
    /* word_vma = hdr_vma + 1 + (index >> packing) */
    shrxl   %ecx, %esi, %eax
    addl    24(%rsp), %eax
    incl    %eax
    movl    %eax, 8(%rsp)           /* word_vma */

    cmpl    $3, %edx                /* IVORY_ARRAY_ELT_OBJECT? */
    jne     .L_aset1_packed
    testl   %ecx, %ecx
    jnz     .L_slow_trampoline
    movq    16(%rsp), %r10          /* val_w */
    RESOLVE_DATA_WRITE_RAM_SLOT     /* %eax = word_vma */
    jmp     .L_aset1_commit
.L_aset1_packed:
    /* bits_per_elt = 32 >> packing; mask = bzhil(bits_per_elt, -1) */
    movl    $32, %eax
    shrxl   %ecx, %eax, %eax        /* bits_per_elt */
    movl    $-1, %edi
    bzhil   %eax, %edi, %edi        /* %edi = mask */
    movq    16(%rsp), %r9           /* val_w */
    movq    %r9, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax             /* val_w.dtp */
    testl   %edx, %edx
    jz      .L_aset1_fixnum
    cmpl    $1, %edx
    je      .L_aset1_char
    /* IVORY_ARRAY_ELT_BOOLEAN (2): payload = (val.dtp != DTP_NIL) ? 1 : 0 */
    xorl    %edx, %edx
    cmpl    $ASM_DTP_NIL, %eax
    setne   %dl
    jmp     .L_aset1_got_pay
.L_aset1_fixnum:
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movl    %r9d, %edx
    andl    %edi, %edx              /* payload = val.ptr & mask */
    jmp     .L_aset1_got_pay
.L_aset1_char:
    cmpl    $ASM_DTP_CHARACTER, %eax
    jne     .L_slow_trampoline
    movl    %edi, %eax
    notl    %eax
    testl   %r9d, %eax              /* (val.ptr & ~mask) != 0 -> char range trap */
    jnz     .L_slow_trampoline
    movl    %r9d, %edx
    andl    %edi, %edx              /* payload */
.L_aset1_got_pay:
    /* %edx = payload (zero-extended), %edi = mask, %ecx = packing, %esi = index */
    testl   %ecx, %ecx
    jnz     .L_aset1_rmw
    /* packing == 0: write DTP_FIXNUM | payload (memory_data stays hdr!) */
    movabsq $ASM_TAG_FIXNUM_HI, %rax
    leaq    (%rdx,%rax), %r10
    movl    8(%rsp), %eax           /* word_vma */
    RESOLVE_DATA_WRITE_RAM_SLOT
    jmp     .L_aset1_commit
.L_aset1_rmw:
    /* packing > 0: shift = bzhil(packing, index) << (5 - packing) */
    bzhil   %ecx, %esi, %r8d        /* sub_idx */
    movl    $5, %eax
    subl    %ecx, %eax              /* 5 - packing */
    shlxl   %eax, %r8d, %r8d        /* shift */
    shlxl   %r8d, %edi, %edi        /* shifted_mask */
    shlxl   %r8d, %edx, %edx        /* shifted_payload */
    movl    %edi, 16(%rsp)
    movl    %edx, 20(%rsp)
    /* DATA_READ existing word at word_vma (updates tentative memory_data to old word!) */
    movl    8(%rsp), %r9d
    movabsq $ASM_TAG_LOCATIVE_HI, %rax
    orq     %rax, %r9
    xorl    %edi, %edi              /* IVORY_MEM_DATA_READ */
    READ_CYCLE_FAST                 /* %r10 = old word */
    movq    %r10, 0(%rsp)           /* memory_data = old word (original CDR) */
    movl    16(%rsp), %ecx          /* shifted_mask */
    notl    %ecx
    andl    %r10d, %ecx
    orl     20(%rsp), %ecx          /* new_ptr (zero-extended in %rcx) */
    movabsq $0x000000FF00000000, %rax
    andq    %rax, %r10
    orq     %rcx, %r10              /* modified word (original DTP+CDR preserved) */
    movl    8(%rsp), %eax           /* word_vma */
    RESOLVE_DATA_WRITE_RAM_SLOT
.L_aset1_commit:
    movq    0(%rsp), %rax
    movq    %rax, CPU_OFF_MEMORY_DATA(%rbx)
    movq    %r10, (%rdx)
    MARK_RAM_DIRTY_PMA
    leal    2(%r11d), %eax
    subl    %eax, %r13d
    movl    %r13d, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r12
    NEXT_STRIDE

