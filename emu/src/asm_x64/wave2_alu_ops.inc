/* ========================================================================== *
 * WAVE 2.3: EQL, BITWISE/SHIFTS, LOOPS, BITFIELDS, PUSH-N-NILS, JUMP, PTRDIFF*
 * ========================================================================== */

    .p2align 4
.L_op_eql:
    shrq    $32, %rdx
    LOAD_BIN_ARGS 1
    movq    %r9, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    movq    %r10, %rcx
    shrq    $32, %rcx
    andl    $0x3F, %ecx
    cmpl    %ecx, %eax
    jne     .L_eql_false
    cmpl    %r10d, %r9d
    je      .L_eql_true
    subl    $ASM_DTP_DOUBLE_FLOAT, %eax
    cmpl    $4, %eax                /* DOUBLE_FLOAT(11)..SPARE_NUMBER(15) -> C */
    jbe     .L_slow_trampoline
.L_eql_false:
    movabsq $ASM_WORD_NIL, %rax
    COMMIT_BIN_POP %rax
    NEXT_STRIDE
.L_eql_true:
    movabsq $ASM_WORD_T, %rax
    COMMIT_BIN_POP %rax
    NEXT_STRIDE

    .p2align 4
.L_op_eql_no_pop:
    shrq    $32, %rdx
    LOAD_BIN_ARGS 1
    movq    %r9, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    movq    %r10, %rcx
    shrq    $32, %rcx
    andl    $0x3F, %ecx
    cmpl    %ecx, %eax
    jne     .L_eqlnp_false
    cmpl    %r10d, %r9d
    je      .L_eqlnp_true
    subl    $ASM_DTP_DOUBLE_FLOAT, %eax
    cmpl    $4, %eax
    jbe     .L_slow_trampoline
.L_eqlnp_false:
    movabsq $ASM_WORD_NIL, %rax
    UNARY_COMMIT_AND_NEXT %rax
.L_eqlnp_true:
    movabsq $ASM_WORD_T, %rax
    UNARY_COMMIT_AND_NEXT %rax

    .p2align 4
.L_op_logand:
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
    movl    %r9d, %eax
    andl    %r10d, %eax
    movabsq $ASM_TAG_FIXNUM_HI, %r8
    orq     %r8, %rax
    COMMIT_BIN_POP %rax
    NEXT_STRIDE

    .p2align 4
.L_op_logxor:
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
    movl    %r9d, %eax
    xorl    %r10d, %eax
    movabsq $ASM_TAG_FIXNUM_HI, %r8
    orq     %r8, %rax
    COMMIT_BIN_POP %rax
    NEXT_STRIDE

    .p2align 4
.L_op_logior:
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
    movl    %r9d, %eax
    orl     %r10d, %eax
    movabsq $ASM_TAG_FIXNUM_HI, %r8
    orq     %r8, %rax
    COMMIT_BIN_POP %rax
    NEXT_STRIDE

    .p2align 4
.L_op_logtest:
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
    testl   %r10d, %r9d
    cmovneq %r8, %rax
    COMMIT_BIN_POP %rax
    NEXT_STRIDE

    .p2align 4
.L_op_logtest_no_pop:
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
    testl   %r10d, %r9d
    cmovneq %r8, %rax
    UNARY_COMMIT_AND_NEXT %rax

    .p2align 4
.L_op_lsh:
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
    testl   %r10d, %r10d
    js      .L_lsh_right
    cmpl    $32, %r10d
    jae     .L_lsh_zero
    shlxl   %r10d, %r9d, %eax
    jmp     .L_lsh_done
.L_lsh_right:
    negl    %r10d
    cmpl    $32, %r10d
    jae     .L_lsh_zero
    shrxl   %r10d, %r9d, %eax
    jmp     .L_lsh_done
.L_lsh_zero:
    xorl    %eax, %eax
.L_lsh_done:
    movabsq $ASM_TAG_FIXNUM_HI, %r8
    orq     %r8, %rax
    COMMIT_BIN_POP %rax
    NEXT_STRIDE

    .p2align 4
.L_op_ash:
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
    movl    %r9d, %eax              /* default result = a (covers a==0 || b==0) */
    testl   %r9d, %r9d
    jz      .L_ash_done
    testl   %r10d, %r10d
    jz      .L_ash_done
    js      .L_ash_right
    cmpl    $32, %r10d
    jae     .L_slow_trampoline      /* overflow -> bignum arith trap */
    movslq  %r9d, %rax
    movl    %r10d, %ecx
    shlxq   %rcx, %rax, %rax
    movslq  %eax, %rcx
    cmpq    %rcx, %rax
    jne     .L_slow_trampoline      /* shifted outside [INT32_MIN..INT32_MAX] */
    movl    %eax, %eax              /* zero-extend 32-bit payload */
    jmp     .L_ash_done
.L_ash_right:
    negl    %r10d
    cmpl    $32, %r10d
    jae     .L_ash_rsat
    sarxl   %r10d, %r9d, %eax
    jmp     .L_ash_done
.L_ash_rsat:
    sarl    $31, %eax               /* a < 0 ? -1 : 0 */
.L_ash_done:
    movabsq $ASM_TAG_FIXNUM_HI, %r8
    orq     %r8, %rax
    COMMIT_BIN_POP %rax
    NEXT_STRIDE

    .p2align 4
.L_op_loop_dec_tos:
    /* OP_LOOP_DECREMENT_TOS (0175): decrements TOS fixnum, branches if next_val > 0 */
    movl    %r13d, %ecx
    subl    CPU_OFF_SC_LOWER(%rbx), %ecx
    cmpl    $128, %ecx
    jae     .L_slow_trampoline
    movq    %r12, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movl    %r12d, %eax
    subl    $1, %eax
    jo      .L_slow_trampoline      /* INT32_MIN -> C trap */
    movl    %eax, %r8d              /* save signed next_val */
    movabsq $ASM_TAG_FIXNUM_HI, %rcx
    orq     %rcx, %rax
    movq    %rax, %r12
    WRITE_THROUGH_TOS
    testl   %r8d, %r8d
    jle     .L_ldt_fallthrough
    shrq    $32, %rdx
    sall    $22, %edx
    sarl    $22, %edx               /* signed 10-bit delta (0 is legal self-loop!) */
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
    jle     .L_check_back_irq       /* delta <= 0 checks async IRQs */
    movq    (%rbp), %rdx
    movzwl  %dx, %eax
    movslq  (%r15,%rax,4), %rcx
    addq    %r15, %rcx
    jmp     *%rcx
.L_ldt_fallthrough:
    NEXT_STRIDE

    .p2align 4
.L_op_loop_inc_tos_lt:
    /* OP_LOOP_INCREMENT_TOS_LESS_THAN (0375): compares pre-inc idx < bound, writes idx+1 */
    leal    -1(%r13d), %ecx
    subl    CPU_OFF_SC_LOWER(%rbx), %ecx
    cmpl    $127, %ecx
    jae     .L_slow_trampoline
    movq    %r12, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    leal    -1(%r13d), %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r9 /* nos = bound */
    movq    %r9, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movl    %r12d, %eax
    addl    $1, %eax
    jo      .L_slow_trampoline      /* INT32_MAX -> C trap */
    cmpl    %r9d, %r12d             /* pre-increment idx < bound? */
    setl    %r8b
    movabsq $ASM_TAG_FIXNUM_HI, %rcx
    orq     %rcx, %rax
    movq    %rax, %r12
    WRITE_THROUGH_TOS
    testb   %r8b, %r8b
    jz      .L_lit_fallthrough
    shrq    $32, %rdx
    sall    $22, %edx
    sarl    $22, %edx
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
    jle     .L_check_back_irq
    movq    (%rbp), %rdx
    movzwl  %dx, %eax
    movslq  (%r15,%rax,4), %rcx
    addq    %r15, %rcx
    jmp     *%rcx
.L_lit_fallthrough:
    NEXT_STRIDE

    .p2align 4
.L_op_char_ldb:
    movl    %r13d, %r8d
    subl    CPU_OFF_SC_LOWER(%rbx), %r8d
    cmpl    $128, %r8d
    jae     .L_slow_trampoline
    movq    %r12, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_CHARACTER, %eax
    jne     .L_slow_trampoline
    shrq    $32, %rdx
    movl    %edx, %ecx
    andl    $31, %ecx               /* rot */
    shrl    $5, %edx
    andl    $31, %edx
    incl    %edx                    /* size (1..32) */
    movl    %r12d, %eax
    roll    %cl, %eax
    bzhil   %edx, %eax, %eax
    movabsq $ASM_TAG_FIXNUM_HI, %r8
    orq     %r8, %rax
    movq    %rax, %r12
    WRITE_THROUGH_TOS
    NEXT_STRIDE

    .p2align 4
.L_op_dpb:
    /* OP_DPB (0370): pops target (TOS), pops new_byte (SP-1), pushes fixnum at SP-1 */
    leal    -2(%r13d), %ecx
    subl    CPU_OFF_SC_LOWER(%rbx), %ecx
    cmpl    $110, %ecx              /* avoids pop refill AND push spill at cur_sp-1 */
    jae     .L_slow_trampoline
    leal    -1(%r13d), %eax
    xorl    CPU_OFF_SC_OVERFLOW(%rbx), %eax
    testl   $0x7C, %eax
    jz      .L_slow_trampoline
    movq    %r12, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    leal    -1(%r13d), %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r9 /* new_byte */
    movq    %r9, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    shrq    $32, %rdx
    movl    %edx, %ecx
    andl    $31, %ecx               /* pos */
    shrl    $5, %edx
    andl    $31, %edx
    incl    %edx                    /* size (1..32) */
    movl    $-1, %eax
    bzhil   %edx, %eax, %eax        /* mask32 */
    movl    %r9d, %r8d
    andl    %eax, %r8d              /* new_byte & mask */
    shlxl   %ecx, %eax, %eax        /* shifted_mask */
    shlxl   %ecx, %r8d, %r8d        /* bits */
    notl    %eax
    andl    %r12d, %eax
    orl     %r8d, %eax              /* res (zero-extended in %rax) */
    movabsq $ASM_TAG_FIXNUM_HI, %r8
    orq     %r8, %rax
    decl    %r13d
    movq    %rax, %r12
    WRITE_THROUGH_TOS
    NEXT_STRIDE

    .p2align 4
.L_op_p_ldb:
    /* OP_P_LDB (0172): pops ptr (TOS), RAW_READ, extracts field, pushes fixnum (in-place) */
    leal    -1(%r13d), %ecx
    subl    CPU_OFF_SC_LOWER(%rbx), %ecx
    cmpl    $111, %ecx
    jae     .L_slow_trampoline
    movl    %r13d, %eax
    xorl    CPU_OFF_SC_OVERFLOW(%rbx), %eax
    testl   $0x7C, %eax
    jz      .L_slow_trampoline
    shrq    $32, %rdx
    movl    %edx, %esi
    andl    $0x3FF, %esi            /* imm10 */
    movq    %r12, %r9
    movl    $11, %edi               /* IVORY_MEM_RAW_READ */
    READ_CYCLE_FAST                 /* %r10 = word */
    movq    %r10, CPU_OFF_MEMORY_DATA(%rbx)
    movl    %esi, %ecx
    andl    $31, %ecx               /* rot */
    shrl    $5, %esi
    andl    $31, %esi
    incl    %esi                    /* size (1..32) */
    movl    %r10d, %eax
    roll    %cl, %eax
    bzhil   %esi, %eax, %eax
    movabsq $ASM_TAG_FIXNUM_HI, %r8
    orq     %r8, %rax
    movq    %rax, %r12
    WRITE_THROUGH_TOS
    NEXT_STRIDE

    .p2align 4
.L_op_p_dpb:
    /* OP_P_DPB (0372): pops ptr (TOS) & new_byte (SP-1), RAW_READ, deposit, RAW_READ write */
    leal    -2(%r13d), %ecx
    subl    CPU_OFF_SC_LOWER(%rbx), %ecx
    cmpl    $126, %ecx
    jae     .L_slow_trampoline
    leal    -1(%r13d), %eax
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %r11 /* new_byte */
    movq    %r11, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    shrq    $32, %rdx
    movl    %edx, %esi
    andl    $0x3FF, %esi            /* imm10 */
    movq    %r12, %r9               /* ptr */
    movl    $11, %edi               /* IVORY_MEM_RAW_READ */
    READ_CYCLE_FAST                 /* %r10 = old_word */
    movq    %r10, 0(%rsp)           /* save old_word for memory_data */
    movl    %esi, %ecx
    andl    $31, %ecx               /* pos */
    shrl    $5, %esi
    andl    $31, %esi
    incl    %esi                    /* size (1..32) */
    movl    $-1, %eax
    bzhil   %esi, %eax, %eax        /* mask */
    movl    %r11d, %r8d
    andl    %eax, %r8d
    shlxl   %ecx, %eax, %eax        /* shifted_mask */
    shlxl   %ecx, %r8d, %r8d        /* field */
    notl    %eax
    andl    %r10d, %eax
    orl     %r8d, %eax              /* new_ptr (zero-extended in %rax) */
    movabsq $0x000000FF00000000, %rcx
    andq    %rcx, %r10
    orq     %rax, %r10              /* %r10 = modified new_word (with original tag!) */
    movq    %r12, %r9               /* ptr */
    RESOLVE_WRITABLE_RAM_SLOT       /* checks ephemeral_ref on MODIFIED new_word + dcache! */
    movq    0(%rsp), %rax
    movq    %rax, CPU_OFF_MEMORY_DATA(%rbx)
    movq    %r10, (%rdx)
    MARK_RAM_DIRTY_PMA
    subl    $2, %r13d
    movl    %r13d, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r12
    NEXT_STRIDE

    .p2align 4
.L_op_push_n_nils:
    /* OP_PUSH_N_NILS (0101): UNSIGNED imm, fast path for 0 <= n <= 16 */
    shrq    $32, %rdx
    RESOLVE_VAL_OP 0                /* %r10 = count_word, %r11d = is_sp_pop */
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    cmpl    $16, %r10d
    ja      .L_slow_trampoline      /* negative or > 16 -> C */
    movl    %r13d, %esi             /* s0 */
    testl   %r11d, %r11d
    jz      1f
    leal    -1(%r13d), %eax
    subl    CPU_OFF_SC_LOWER(%rbx), %eax
    cmpl    $127, %eax
    jae     .L_slow_trampoline
    decl    %esi                    /* s0 = cur_sp - 1 */
1:
    testl   %r10d, %r10d
    jnz     2f
    /* n == 0 */
    testl   %r11d, %r11d
    jz      3f
    movl    %esi, %r13d
    andl    $127, %esi
    movq    CPU_OFF_STACK_CACHE(%rbx,%rsi,8), %r12
3:
    NEXT_STRIDE
2:
    /* 1 <= n <= 16: pre-check (s0 + n - sc_lower) < 112 AND overflow block distance >= n */
    leal    (%esi,%r10d), %edi      /* s_end = s0 + n */
    movl    %edi, %eax
    subl    CPU_OFF_SC_LOWER(%rbx), %eax
    cmpl    $112, %eax
    jae     .L_slow_trampoline
    leal    1(%esi), %ecx           /* first = s0 + 1 */
    movl    CPU_OFF_SC_OVERFLOW(%rbx), %eax
    movl    %ecx, %r8d
    xorl    %eax, %r8d
    testl   $0x7C, %r8d
    jz      .L_slow_trampoline      /* first inside overflow 4-word block */
    andl    $0x7C, %eax
    subl    %ecx, %eax
    andl    $0x7F, %eax             /* dist = ((ovf & 0x7C) - first) & 0x7F */
    cmpl    %r10d, %eax
    jb      .L_slow_trampoline
    /* Commit n NILs */
    movabsq $ASM_WORD_NIL, %r12
    movl    %edi, %r13d
4:
    movl    %ecx, %eax
    andl    $127, %eax
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%rax,8)
    incl    %ecx
    decl    %r10d
    jnz     4b
    NEXT_STRIDE

    .p2align 4
.L_op_jump:
    /* OP_JUMP (0011): SIGNED imm, jump to EVEN/ODD PC + optional cleanup_in_progress bit */
    shrq    $32, %rdx
    RESOLVE_VAL_OP 1                /* %r10 = target, %r11d = is_sp_pop */
    testl   %r11d, %r11d
    jz      1f
    leal    -1(%r13d), %eax
    subl    CPU_OFF_SC_LOWER(%rbx), %eax
    cmpl    $127, %eax
    jae     .L_slow_trampoline
1:
    movq    %r10, %rcx
    shrq    $32, %rcx
    andl    $0x3F, %ecx
    subl    $ASM_DTP_EVEN_PC, %ecx
    cmpl    $1, %ecx
    ja      .L_slow_trampoline
    /* Commit SP pop if SP-pop */
    testl   %r11d, %r11d
    jz      2f
    decl    %r13d
    movl    %r13d, %eax
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %r12
2:
    /* If target.cdr_code & 2 (bit 39), copy bit 38 into CR.cleanup_in_progress (bit 23) */
    btq     $39, %r10
    jnc     3f
    movl    CPU_OFF_CR(%rbx), %eax
    andl    $~0x00800000, %eax
    btq     $38, %r10
    jnc     4f
    orl     $0x00800000, %eax
4:
    movl    %eax, CPU_OFF_CR(%rbx)
3:
    movl    %r10d, %eax
    jmp     .L_jump_target_pc_step_chk_irq

    .p2align 4
.L_op_pointer_diff:
    /* OP_POINTER_DIFFERENCE (0231): SIGNED imm, raw 32-bit ptr1 - ptr2 -> fixnum */
    shrq    $32, %rdx
    LOAD_BIN_ARGS 1
    movl    %r9d, %eax
    subl    %r10d, %eax
    movabsq $ASM_TAG_FIXNUM_HI, %r8
    orq     %r8, %rax
    COMMIT_BIN_POP %rax
    NEXT_STRIDE

