/* ========================================================================== *
 * WAVE 2.3: BAR BLOCK OPS, INTERNAL REGS, MEMORY R/W, ARRAYS                 *
 * ========================================================================== */

    .p2align 4
.L_op_block_write:
    /* OP_BLOCK_0..3_WRITE (0030..0033): SIGNED imm, RAW_READ write, BAR[n]++ */
    shrq    $32, %rdx
    RESOLVE_VAL_OP 1                /* %r10 = val, %r11d = is_sp_pop */
    testl   %r11d, %r11d
    jz      1f
    leal    -1(%r13d), %eax
    subl    CPU_OFF_SC_LOWER(%rbx), %eax
    cmpl    $127, %eax
    jae     .L_slow_trampoline
1:
    movabsq $ASM_WORD_MASK, %rax
    andq    %rax, %r10
    movl    SLOT_OFF_IMM(%rbp), %ecx
    shrl    $10, %ecx
    andl    $3, %ecx
    movq    CPU_OFF_BAR0(%rbx,%rcx,8), %r9
    RESOLVE_WRITABLE_RAM_SLOT       /* %r8=mem, %rdx=slot, %esi=pma (dcache pre-checked!) */
    movq    %r10, (%rdx)
    MARK_RAM_DIRTY_PMA
    movl    SLOT_OFF_IMM(%rbp), %ecx
    shrl    $10, %ecx
    andl    $3, %ecx
    incl    CPU_OFF_BAR0(%rbx,%rcx,8)
    testl   %r11d, %r11d
    jz      2f
    decl    %r13d
    movl    %r13d, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r12
2:
    NEXT_STRIDE

    .p2align 4
.L_op_block_read:
    /* OP_BLOCK_0..3_READ (0120..0123): %eax = opcode, %rdx = slot */
    shrq    $32, %rdx
    movl    %edx, %esi
    andl    $0x3FF, %esi            /* imm10 (preserved by READ_CYCLE_FAST) */
    movl    %esi, %edi
    shrl    $6, %edi                /* cycle (0..15) */
    andl    $3, %eax
    movq    CPU_OFF_BAR0(%rbx,%rax,8), %r9
    READ_CYCLE_FAST                 /* %r10 = word (original CDR) */
    testl   $32, %esi               /* fixnum_only? */
    jz      1f
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
1:
    CHECK_PUSH_FAST                 /* %ecx = new_sp */
    movq    %r10, CPU_OFF_MEMORY_DATA(%rbx)
    testl   $4, %esi                /* no_increment? */
    jnz     2f
    movzwl  SLOT_OFF_HANDLER_ID(%rbp), %eax
    andl    $3, %eax
    incl    CPU_OFF_BAR0(%rbx,%rax,8)
2:
    testl   $16, %esi               /* set_cdr_next? */
    jz      3f
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    andq    %rax, %r10
3:
    COMMIT_PUSH %r10
    NEXT_STRIDE

    .p2align 4
.L_op_block_read_test:
    /* OP_BLOCK_0..3_READ_TEST (0130..0133): %eax = opcode, %rdx = slot */
    movl    %r13d, %ecx
    subl    CPU_OFF_SC_LOWER(%rbx), %ecx
    cmpl    $128, %ecx
    jae     .L_slow_trampoline
    /* Pre-check ALU function_class: Boolean (0) or Adder (2) with enable_load_cin==0 */
    movl    CPU_OFF_ALU_CTRL(%rbx), %ecx
    movl    %ecx, %edi
    shrl    $14, %edi
    andl    $3, %edi
    testl   %edi, %edi
    jz      1f
    cmpl    $2, %edi
    jne     .L_slow_trampoline
    testl   $0x01000000, %ecx       /* enable_load_cin (bit 24) -> C */
    jnz     .L_slow_trampoline
1:
    shrq    $32, %rdx
    movl    %edx, %esi
    andl    $0x3FF, %esi            /* imm10 */
    movl    %esi, %edi
    shrl    $6, %edi                /* cycle */
    andl    $3, %eax
    movq    CPU_OFF_BAR0(%rbx,%rax,8), %r9
    READ_CYCLE_FAST                 /* %r10 = word (original CDR) */
    testl   $32, %esi               /* fixnum_only? */
    jz      2f
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
2:
    movq    %r10, 0(%rsp)           /* save original word for memory_data */
    testl   $16, %esi               /* set_cdr_next BEFORE ALU cond! */
    jz      3f
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    andq    %rax, %r10
3:
    /* Evaluate ALU op on op1=%r10, op2=%r12 -> res=%eax, ovf=%r8d, u_lt=%r9d */
    movl    CPU_OFF_ALU_CTRL(%rbx), %r11d
    movl    %r11d, %ecx
    shrl    $10, %ecx
    andl    $0xF, %ecx              /* fn_bits */
    testl   $0xC000, %r11d          /* fn_class == 0 (Boolean)? */
    jnz     .L_brt_adder
    /* Branchless 16-function Boolean evaluator */
    xorl    %r8d, %r8d              /* signed_ovf = 0 */
    xorl    %r9d, %r9d              /* op2_inv ^ cout = 0 */
    btl     $0, %ecx
    sbbl    %edx, %edx              /* m0 */
    btl     $2, %ecx
    sbbl    %edi, %edi              /* m2 */
    xorl    %edi, %edx
    andl    %r12d, %edx
    xorl    %edi, %edx              /* t_x1 */
    btl     $1, %ecx
    sbbl    %eax, %eax              /* m1 */
    btl     $3, %ecx
    sbbl    %edi, %edi              /* m3 */
    xorl    %edi, %eax
    andl    %r12d, %eax
    xorl    %edi, %eax              /* t_x0 */
    xorl    %eax, %edx
    andl    %r10d, %edx
    xorl    %edx, %eax              /* %eax = res */
    jmp     .L_brt_cond
.L_brt_adder:
    /* Adder evaluator (fn_class == 2, enable_load_cin == 0) */
    xorl    %edx, %edx
    testl   $2, %ecx                /* op2_zero? */
    cmovzl  %r12d, %edx
    testl   $4, %ecx                /* op2_invert? */
    jz      4f
    notl    %edx
4:
    movl    %r10d, %eax             /* zero-extended a */
    movl    %edx, %edx              /* zero-extended b */
    movl    %ecx, %edi
    andl    $1, %edi                /* cin */
    addq    %rdx, %rax
    addq    %rdi, %rax              /* sum64 */
    movq    %rax, %r9
    shrq    $32, %r9
    andl    $1, %r9d                /* carry_out */
    shrl    $2, %ecx
    andl    $1, %ecx                /* op2_invert */
    xorl    %ecx, %r9d              /* %r9d = op2_invert ^ carry_out */
    movl    %r10d, %r8d
    xorl    %eax, %r8d
    xorl    %eax, %edx
    andl    %edx, %r8d
    shrl    $31, %r8d               /* %r8d = signed_overflow */
.L_brt_cond:
    /* Evaluate cond = (%r11d >> 16) & 31 -> %edx (0 or 1) */
    movl    %r11d, %ecx
    shrl    $16, %ecx
    andl    $31, %ecx
    cmpl    $006, %ecx              /* ZERO (very common) */
    je      .L_brt_c_zero
    cmpl    $010, %ecx              /* EQ */
    je      .L_brt_c_eq
    cmpl    $017, %ecx              /* RESULT_CDR_LOW */
    je      .L_brt_c_cdr_lo
    cmpl    $026, %ecx              /* OP1_OLDSPACEP */
    je      .L_brt_c_oldsp
    cmpl    $011, %ecx              /* OP1_EPHEMERALP */
    je      .L_brt_c_eph
    cmpl    $000, %ecx              /* SLE */
    je      .L_brt_c_sle
    cmpl    $001, %ecx              /* SLT */
    je      .L_brt_c_slt
    cmpl    $002, %ecx              /* NEG */
    je      .L_brt_c_neg
    cmpl    $003, %ecx              /* OVF */
    je      .L_brt_c_ovf
    cmpl    $004, %ecx              /* ULE */
    je      .L_brt_c_ule
    cmpl    $005, %ecx              /* ULT */
    je      .L_brt_c_ult
    cmpl    $007, %ecx              /* HI25_ZERO */
    je      .L_brt_c_hi25
    cmpl    $014, %ecx              /* RESULT_TYPE_NIL */
    je      .L_brt_c_nil
    cmpl    $015, %ecx              /* OP2_FIXNUM */
    je      .L_brt_c_op2fix
    cmpl    $016, %ecx              /* FALSE */
    jne     .L_slow_trampoline
    xorl    %edx, %edx
    jmp     .L_brt_sense
.L_brt_c_zero:
    xorl    %edx, %edx
    testl   %eax, %eax
    sete    %dl
    jmp     .L_brt_sense
.L_brt_c_eq:
    xorl    %edx, %edx
    testl   %eax, %eax
    jnz     .L_brt_sense
    movq    %r10, %rax
    xorq    %r12, %rax
    shrq    $32, %rax
    testl   $0x3F, %eax
    sete    %dl
    jmp     .L_brt_sense
.L_brt_c_cdr_lo:
    movq    %r10, %rdx
    shrq    $38, %rdx
    andl    $1, %edx
    jmp     .L_brt_sense
.L_brt_c_eph:
    xorl    %edx, %edx
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    movabsq $ASM_POINTER_DTP_MASK, %rcx
    btq     %rax, %rcx
    jnc     .L_brt_sense
    movl    %r10d, %eax
    shrl    $27, %eax
    testl   %eax, %eax
    sete    %dl
    jmp     .L_brt_sense
.L_brt_c_oldsp:
    xorl    %edx, %edx
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    movabsq $ASM_POINTER_DTP_MASK, %rcx
    btq     %rax, %rcx
    jnc     .L_brt_sense
    movl    %r10d, %eax
    shrl    $27, %eax
    cmpl    $31, %eax
    je      .L_brt_sense
    testl   %eax, %eax
    jz      5f
    btl     %eax, CPU_OFF_ZONE_OLDSPACE(%rbx)
    setc    %dl
    jmp     .L_brt_sense
5:
    testl   $1, CPU_OFF_ZONE_OLDSPACE(%rbx)
    jnz     6f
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
    sete    %dl
    jmp     .L_brt_sense
6:
    movl    $1, %edx
    jmp     .L_brt_sense
.L_brt_c_sle:
    movl    %eax, %edx
    shrl    $31, %edx
    xorl    %r8d, %edx
    testl   %eax, %eax
    sete    %al
    movzbl  %al, %eax
    orl     %eax, %edx
    jmp     .L_brt_sense
.L_brt_c_slt:
    movl    %eax, %edx
    shrl    $31, %edx
    xorl    %r8d, %edx
    jmp     .L_brt_sense
.L_brt_c_neg:
    movl    %eax, %edx
    shrl    $31, %edx
    jmp     .L_brt_sense
.L_brt_c_ovf:
    movl    %r8d, %edx
    jmp     .L_brt_sense
.L_brt_c_ule:
    xorl    %edx, %edx
    testl   %eax, %eax
    sete    %dl
    orl     %r9d, %edx
    jmp     .L_brt_sense
.L_brt_c_ult:
    movl    %r9d, %edx
    jmp     .L_brt_sense
.L_brt_c_hi25:
    xorl    %edx, %edx
    shrl    $7, %eax
    sete    %dl
    jmp     .L_brt_sense
.L_brt_c_nil:
    xorl    %edx, %edx
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_NIL, %eax
    sete    %dl
    jmp     .L_brt_sense
.L_brt_c_op2fix:
    xorl    %edx, %edx
    movq    %r12, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    sete    %dl
.L_brt_sense:
    shrl    $21, %r11d
    andl    $1, %r11d
    xorl    %r11d, %edx             /* passed (0 or 1) */
    jnz     .L_brt_taken
    /* Not taken: commit memory_data, increment BAR unless no_increment, NEXT_STRIDE */
    movq    0(%rsp), %rax
    movq    %rax, CPU_OFF_MEMORY_DATA(%rbx)
    testl   $4, %esi
    jnz     7f
    movzwl  SLOT_OFF_HANDLER_ID(%rbp), %eax
    andl    $3, %eax
    incl    CPU_OFF_BAR0(%rbx,%rax,8)
7:
    NEXT_STRIDE
.L_brt_taken:
    /* Taken: read target_pc at stack[sp-1], verify EVEN/ODD PC, commit memory_data, jump! */
    leal    -1(%r13d), %eax
    movl    %eax, %ecx
    subl    CPU_OFF_SC_LOWER(%rbx), %ecx
    cmpl    $128, %ecx
    jae     .L_slow_trampoline
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %r10
    movq    %r10, %rcx
    shrq    $32, %rcx
    andl    $0x3F, %ecx
    subl    $ASM_DTP_EVEN_PC, %ecx
    cmpl    $1, %ecx
    ja      .L_slow_trampoline
    movq    0(%rsp), %rax
    movq    %rax, CPU_OFF_MEMORY_DATA(%rbx)
    movl    %r10d, %eax
    jmp     .L_jump_target_pc_step_chk_irq

    .p2align 4
.L_op_read_int_reg:
    /* OP_READ_INTERNAL_REGISTER (0154): scratchpads, BAR0..3, common scalar regs */
    shrq    $32, %rdx
    andl    $0x3FF, %edx            /* reg_no */
    cmpl    $01000, %edx
    jae     .L_rir_scratch
    movl    %edx, %eax
    andl    $0x7F, %eax
    cmpl    $6, %eax
    je      .L_rir_bar
    cmpl    $0050, %edx
    ja      .L_slow_trampoline
    cmpl    $0001, %edx
    je      .L_rir_fp
    cmpl    $0002, %edx
    je      .L_rir_lp
    cmpl    $0003, %edx
    je      .L_rir_sp
    cmpl    $0005, %edx
    je      .L_rir_sclo
    cmpl    $0012, %edx
    je      .L_rir_cont
    cmpl    $0013, %edx
    je      .L_rir_alu
    cmpl    $0014, %edx
    je      .L_rir_cr
    cmpl    $0015, %edx
    je      .L_rir_cr_arg
    cmpl    $0016, %edx
    je      .L_rir_eph
    cmpl    $0017, %edx
    je      .L_rir_zone
    cmpl    $0034, %edx
    je      .L_rir_scovf
    cmpl    $0044, %edx
    je      .L_rir_memd
    cmpl    $0046, %edx
    je      .L_rir_ext
    cmpl    $0050, %edx
    jne     .L_slow_trampoline
    movl    CPU_OFF_MEMORY_DATA(%rbx), %eax
    andl    $0x7FFF, %eax
    jmp     .L_rir_fixnum
.L_rir_scratch:
    cmpl    $01077, %edx
    ja      .L_slow_trampoline
    cmpl    $01000, %edx
    je      .L_rir_tos
    subl    $01000, %edx
    movq    CPU_OFF_SCRATCHPAD(%rbx,%rdx,8), %r10
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    andq    %rax, %r10
    jmp     .L_rir_push
.L_rir_tos:
    movl    %r13d, %eax
    subl    CPU_OFF_SC_LOWER(%rbx), %eax
    cmpl    $128, %eax
    jae     .L_slow_trampoline
    movabsq $ASM_WORD_NO_CDR_MASK, %r10
    andq    %r12, %r10
    jmp     .L_rir_push
.L_rir_bar:
    cmpl    $0606, %edx
    ja      .L_slow_trampoline
    shrl    $7, %edx
    andl    $3, %edx
    movq    CPU_OFF_BAR0(%rbx,%rdx,8), %r10
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    movl    %r10d, %r10d
    movabsq $ASM_TAG_LOCATIVE_HI, %rcx
    movabsq $ASM_TAG_PHYS_HI, %rdi
    cmpl    $ASM_DTP_PHYS_ADDR, %eax
    cmoveq  %rdi, %rcx
    orq     %rcx, %r10
    jmp     .L_rir_push
.L_rir_fp:
    movl    %r14d, %eax
    jmp     .L_rir_loc
.L_rir_lp:
    movl    CPU_OFF_LP(%rbx), %eax
    jmp     .L_rir_loc
.L_rir_sp:
    movl    %r13d, %eax
    jmp     .L_rir_loc
.L_rir_sclo:
    movl    CPU_OFF_SC_LOWER(%rbx), %eax
    jmp     .L_rir_loc
.L_rir_scovf:
    movl    CPU_OFF_SC_OVERFLOW(%rbx), %eax
.L_rir_loc:
    movabsq $ASM_TAG_LOCATIVE_HI, %rcx
    leaq    (%rax,%rcx), %r10
    jmp     .L_rir_push
.L_rir_cont:
    movq    CPU_OFF_CONT(%rbx), %r10
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    andq    %rax, %r10
    jmp     .L_rir_push
.L_rir_memd:
    movq    CPU_OFF_MEMORY_DATA(%rbx), %r10
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    andq    %rax, %r10
    jmp     .L_rir_push
.L_rir_alu:
    movl    CPU_OFF_ALU_CTRL(%rbx), %eax
    jmp     .L_rir_fixnum
.L_rir_cr:
    movl    CPU_OFF_CR(%rbx), %eax
    jmp     .L_rir_fixnum
.L_rir_cr_arg:
    movl    CPU_OFF_CR(%rbx), %eax
    andl    $0xFF, %eax
    jmp     .L_rir_fixnum
.L_rir_eph:
    movl    CPU_OFF_EPH_OLDSPACE(%rbx), %eax
    jmp     .L_rir_fixnum
.L_rir_zone:
    movl    CPU_OFF_ZONE_OLDSPACE(%rbx), %eax
    jmp     .L_rir_fixnum
.L_rir_ext:
    movl    CPU_OFF_EXTENSION_REG(%rbx), %eax
.L_rir_fixnum:
    movabsq $ASM_TAG_FIXNUM_HI, %rcx
    leaq    (%rax,%rcx), %r10
.L_rir_push:
    CHECK_PUSH_FAST
    COMMIT_PUSH %r10
    NEXT_STRIDE

    .p2align 4
.L_op_write_int_reg:
    /* OP_WRITE_INTERNAL_REGISTER (0155): BAR0..3, ALU_CTRL, EXT, CONT, scratchpads (excl PHT_BASE/MASK) */
    leal    -1(%r13d), %ecx
    subl    CPU_OFF_SC_LOWER(%rbx), %ecx
    cmpl    $127, %ecx              /* pop TOS: sp & sp-1 must be in SC */
    jae     .L_slow_trampoline
    shrq    $32, %rdx
    andl    $0x3FF, %edx            /* reg_no */
    cmpl    $01001, %edx
    jae     .L_wir_scratch
    movl    %edx, %eax
    andl    $0x7F, %eax
    cmpl    $6, %eax
    je      .L_wir_bar
    cmpl    $0013, %edx
    je      .L_wir_alu
    cmpl    $0012, %edx
    je      .L_wir_cont
    cmpl    $0046, %edx
    jne     .L_slow_trampoline
    movl    %r12d, CPU_OFF_EXTENSION_REG(%rbx)
    jmp     .L_wir_pop
.L_wir_alu:
    movl    %r12d, CPU_OFF_ALU_CTRL(%rbx)
    jmp     .L_wir_pop
.L_wir_cont:
    movq    %r12, CPU_OFF_CONT(%rbx)
    jmp     .L_wir_pop
.L_wir_bar:
    cmpl    $0606, %edx
    ja      .L_slow_trampoline
    shrl    $7, %edx
    andl    $3, %edx
    movq    %r12, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    movl    %r12d, %r10d            /* zero-extended ptr */
    movabsq $ASM_TAG_LOCATIVE_HI, %rcx
    movabsq $ASM_TAG_PHYS_HI, %rdi
    cmpl    $ASM_DTP_PHYS_ADDR, %eax
    cmoveq  %rdi, %rcx
    orq     %rcx, %r10
    movq    %r10, CPU_OFF_BAR0(%rbx,%rdx,8)
    jmp     .L_wir_pop
.L_wir_scratch:
    cmpl    $01077, %edx
    ja      .L_slow_trampoline
    cmpl    $ASM_REG_PHT_BASE, %edx
    je      .L_slow_trampoline
    cmpl    $ASM_REG_PHT_MASK, %edx
    je      .L_slow_trampoline
    subl    $01000, %edx
    movq    %r12, CPU_OFF_SCRATCHPAD(%rbx,%rdx,8)
.L_wir_pop:
    decl    %r13d
    movl    %r13d, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r12
    NEXT_STRIDE

    .p2align 4
.L_op_memory_read:
    /* OP_MEMORY_READ (0116): pops addr (TOS), pushes word (in-place TOS replace) */
    leal    -1(%r13d), %ecx
    subl    CPU_OFF_SC_LOWER(%rbx), %ecx
    cmpl    $111, %ecx              /* avoids both pop refill & push spill */
    jae     .L_slow_trampoline
    movl    %r13d, %eax
    xorl    CPU_OFF_SC_OVERFLOW(%rbx), %eax
    testl   $0x7C, %eax
    jz      .L_slow_trampoline
    shrq    $32, %rdx
    movl    %edx, %esi
    andl    $0x3FF, %esi            /* imm10 */
    movl    %esi, %edi
    shrl    $6, %edi                /* cycle */
    movq    %r12, %r9               /* addr */
    READ_CYCLE_FAST                 /* %r10 = word (original CDR) */
    testl   $32, %esi               /* fixnum_only? */
    jz      1f
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
1:
    movq    %r10, CPU_OFF_MEMORY_DATA(%rbx)
    testl   $16, %esi               /* set_cdr_next? */
    jz      2f
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    andq    %rax, %r10
2:
    movq    %r10, %r12
    WRITE_THROUGH_TOS
    NEXT_STRIDE

    .p2align 4
.L_op_memory_write:
    /* OP_MEMORY_WRITE (0234): SIGNED imm; arg1=addr, arg2=val, RAW_READ write */
    shrq    $32, %rdx
    LOAD_BIN_ARGS 1                 /* %r9=addr, %r10=val, %r11d=is_sp_pop */
    leal    1(%r11d), %eax          /* pops = 1 or 2 */
    movl    %r13d, %ecx
    subl    CPU_OFF_SC_LOWER(%rbx), %ecx
    cmpl    %eax, %ecx              /* ensure new_sp = cur_sp - pops >= sc_lower */
    jb      .L_slow_trampoline
    movabsq $ASM_WORD_MASK, %rax
    andq    %rax, %r10
    RESOLVE_WRITABLE_RAM_SLOT       /* %r8=mem, %rdx=slot, %esi=pma */
    movq    %r10, (%rdx)
    MARK_RAM_DIRTY_PMA
    leal    1(%r11d), %eax
    subl    %eax, %r13d
    movl    %r13d, %ecx
    andl    $127, %ecx
    movq    CPU_OFF_STACK_CACHE(%rbx,%rcx,8), %r12
    NEXT_STRIDE

    .p2align 4
.L_op_aref_1:
    /* OP_AREF_1 (0312): UNSIGNED imm; arg1=array, arg2=index */
    shrq    $32, %rdx
    LOAD_BIN_ARGS 0                 /* %r9=array_w, %r10=index_w, %r11d=is_sp_pop */
    movq    %r9, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_ARRAY, %eax
    je      1f
    cmpl    $ASM_DTP_STRING, %eax
    jne     .L_slow_trampoline
1:
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movl    %r10d, %esi             /* save index (preserved by READ_CYCLE_FAST!) */
    movl    %r9d, 0(%rsp)           /* save hdr_vma */
    movl    $6, %edi                /* IVORY_MEM_HEADER_READ */
    READ_CYCLE_FAST                 /* %r10 = hdr */
    /* Verify DTP_HEADER_I (3) AND header_type == IVORY_HEADER_I_ARRAY (1) => tag == 0x43 */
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
    movl    %edx, 8(%rsp)           /* save elt_type */
    movl    %ecx, 12(%rsp)          /* save packing */
    /* word_vma = hdr_vma + 1 + (index >> packing) */
    shrxl   %ecx, %esi, %eax
    addl    0(%rsp), %eax
    incl    %eax
    READ_DATA_FAST                  /* %r10 = raw data word, memory_data updated */
    movl    8(%rsp), %edx           /* elt_type */
    movl    12(%rsp), %ecx          /* packing */
    cmpl    $3, %edx                /* IVORY_ARRAY_ELT_OBJECT? */
    jne     2f
    testl   %ecx, %ecx
    jnz     .L_slow_trampoline
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    andq    %rax, %r10
    COMMIT_BIN_POP %r10
    NEXT_STRIDE
2:
    testl   %ecx, %ecx
    jz      3f
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
3:
    /* bits_per_elt = 32 >> packing; sub_idx = bzhil(packing, idx); shift = sub_idx << (5-packing) */
    bzhil   %ecx, %esi, %edi        /* sub_idx */
    movl    $5, %eax
    subl    %ecx, %eax              /* 5 - packing */
    shlxl   %eax, %edi, %edi        /* shift */
    shrxl   %edi, %r10d, %r10d
    movl    $32, %eax
    shrxl   %ecx, %eax, %eax        /* bits_per_elt (1..32) */
    bzhil   %eax, %r10d, %r10d      /* field (zero-extended in %r10) */
    testl   %edx, %edx
    jz      4f
    cmpl    $1, %edx
    je      5f
    /* IVORY_ARRAY_ELT_BOOLEAN (2) */
    movabsq $ASM_WORD_NIL, %rax
    movabsq $ASM_WORD_T, %r8
    testl   %r10d, %r10d
    cmovneq %r8, %rax
    COMMIT_BIN_POP %rax
    NEXT_STRIDE
4:
    movabsq $ASM_TAG_FIXNUM_HI, %rax
    orq     %rax, %r10
    COMMIT_BIN_POP %r10
    NEXT_STRIDE
5:
    movabsq $ASM_TAG_CHAR_HI, %rax
    orq     %rax, %r10
    COMMIT_BIN_POP %r10
    NEXT_STRIDE

    .p2align 4
.L_op_fast_aref_1:
    /* OP_FAST_AREF_1 (0350): address operand -> ctrl/base/len on stack, index in TOS */
    leal    -1(%r13d), %ecx
    subl    CPU_OFF_SC_LOWER(%rbx), %ecx
    cmpl    $111, %ecx              /* avoids pop refill & push spill */
    jae     .L_slow_trampoline
    movl    %r13d, %eax
    xorl    CPU_OFF_SC_OVERFLOW(%rbx), %eax
    testl   $0x7C, %eax
    jz      .L_slow_trampoline
    shrq    $32, %rdx
    RESOLVE_EA_IN_SC                /* %eax = ea (verified in SC) */
    /* Verify ea+2 is also in SC */
    leal    2(%eax), %ecx
    subl    CPU_OFF_SC_LOWER(%rbx), %ecx
    cmpl    $128, %ecx
    jae     .L_slow_trampoline
    /* Load ctrl (ea), base (ea+1), len (ea+2) */
    movl    %eax, %edi
    andl    $127, %edi
    movq    CPU_OFF_STACK_CACHE(%rbx,%rdi,8), %r9  /* ctrl */
    leal    1(%eax), %edi
    andl    $127, %edi
    movq    CPU_OFF_STACK_CACHE(%rbx,%rdi,8), %r10 /* base */
    leal    2(%eax), %edi
    andl    $127, %edi
    movq    CPU_OFF_STACK_CACHE(%rbx,%rdi,8), %r11 /* len */
    /* Check ctrl.dtp == FIXNUM && (ctrl & 0x3FFFFF) == (event_count & 0x3FFFFF) */
    movq    %r9, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movl    %r9d, %eax
    xorl    (CPU_OFF_SCRATCHPAD + 8)(%rbx), %eax /* EVENT_COUNT = scratchpad[1] */
    testl   $0x003FFFFF, %eax
    jnz     .L_slow_trampoline
    /* Check index (TOS) & len are FIXNUM, index < len, base.dtp != PHYS_ADDR */
    movq    %r12, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    movq    %r11, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
    cmpl    %r11d, %r12d
    jae     .L_slow_trampoline
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_PHYS_ADDR, %eax
    je      .L_slow_trampoline
    /* Extract byte_offset, packing, elt_type from ctrl (%r9d) */
    movl    %r9d, %ecx
    shrl    $27, %ecx
    andl    $7, %ecx                /* packing */
    cmpl    $5, %ecx
    ja      .L_slow_trampoline
    movl    %r9d, %esi
    shrl    $22, %esi
    andl    $31, %esi               /* byte_offset */
    addl    %r12d, %esi             /* eff_idx = index + byte_offset */
    movl    %r9d, %edx
    shrl    $30, %edx               /* elt_type */
    movl    %edx, 8(%rsp)
    movl    %ecx, 12(%rsp)
    shrxl   %ecx, %esi, %eax
    addl    %r10d, %eax             /* word_vma = base.ptr + (eff_idx >> packing) */
    READ_DATA_FAST                  /* %r10 = raw data word */
    movl    8(%rsp), %edx           /* elt_type */
    movl    12(%rsp), %ecx          /* packing */
    cmpl    $3, %edx                /* IVORY_ARRAY_ELT_OBJECT? */
    jne     1f
    testl   %ecx, %ecx
    jnz     .L_slow_trampoline
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    andq    %rax, %r10
    movq    %r10, %r12
    WRITE_THROUGH_TOS
    NEXT_STRIDE
1:
    testl   %ecx, %ecx
    jz      2f
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_FIXNUM, %eax
    jne     .L_slow_trampoline
2:
    bzhil   %ecx, %esi, %edi
    movl    $5, %eax
    subl    %ecx, %eax
    shlxl   %eax, %edi, %edi
    shrxl   %edi, %r10d, %r10d
    movl    $32, %eax
    shrxl   %ecx, %eax, %eax
    bzhil   %eax, %r10d, %r10d
    testl   %edx, %edx
    jz      3f
    cmpl    $1, %edx
    je      4f
    movabsq $ASM_WORD_NIL, %rax
    movabsq $ASM_WORD_T, %r8
    testl   %r10d, %r10d
    cmovneq %r8, %rax
    movq    %rax, %r12
    WRITE_THROUGH_TOS
    NEXT_STRIDE
3:
    movabsq $ASM_TAG_FIXNUM_HI, %rax
    orq     %rax, %r10
    movq    %r10, %r12
    WRITE_THROUGH_TOS
    NEXT_STRIDE
4:
    movabsq $ASM_TAG_CHAR_HI, %rax
    orq     %rax, %r10
    movq    %r10, %r12
    WRITE_THROUGH_TOS
    NEXT_STRIDE

