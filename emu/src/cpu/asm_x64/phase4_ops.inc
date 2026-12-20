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
    /* Fast Map-Cache + Zone-31 RAM/PROM non-forwarding EVCP read */
    CHECK_PUSH_FAST                 /* %ecx = new_sp (preserved by READ_DATA_FAST) */
    shrq    $32, %rdx               /* %eax = target_vma */
    movl    %edx, %eax
    READ_DATA_FAST                  /* %r10 = word, memory_data updated */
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
    READ_DATA_FAST                  /* %r10 = callable */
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
    READ_DATA_FAST                  /* %r10 = fn_cell */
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
    /* OP_RETURN_SINGLE (0115): TOS / scratchpads 01001..01077 / BAR0..3; EFFECT/VALUE/MULTIPLE/1-hop RETURN */
    shrq    $32, %rdx
    andl    $0x3FF, %edx            /* reg_no */
    movl    %edx, 0(%rsp)           /* save reg_no for DISP_RETURN check */
    cmpl    $ASM_REG_TOS, %edx
    je      .L_rs_tos
    ja      .L_rs_scratch
    /* Check BAR0..3: (reg_no & 0177) == 6 && reg_no <= 0606 */
    movl    %edx, %eax
    andl    $0x7F, %eax
    cmpl    $6, %eax
    jne     .L_slow_trampoline
    cmpl    $0606, %edx
    ja      .L_slow_trampoline
    shrl    $7, %edx
    andl    $3, %edx
    movq    CPU_OFF_BAR0(%rbx,%rdx,8), %r10
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    movl    %r10d, %r10d            /* zero-extend 32-bit pointer */
    movabsq $ASM_TAG_LOCATIVE_HI, %rcx
    movabsq $ASM_TAG_PHYS_HI, %rdi
    cmpl    $ASM_DTP_PHYS_ADDR, %eax
    cmoveq  %rdi, %rcx
    orq     %rcx, %r10
    jmp     .L_rs_got_val
.L_rs_scratch:
    cmpl    $01077, %edx
    ja      .L_slow_trampoline
    subl    $01000, %edx
    movq    CPU_OFF_SCRATCHPAD(%rbx,%rdx,8), %r10
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    andq    %rax, %r10
    jmp     .L_rs_got_val
.L_rs_tos:
    movl    %r13d, %eax
    subl    CPU_OFF_SC_LOWER(%rbx), %eax
    cmpl    $128, %eax
    jae     .L_slow_trampoline
    movabsq $ASM_WORD_NO_CDR_MASK, %r10
    andq    %r12, %r10
.L_rs_got_val:
    movl    CPU_OFF_CR(%rbx), %r9d
    testl   $0x07000000, %r9d       /* cleanup_catch | cleanup_bindings | trap_on_exit */
    jnz     .L_slow_trampoline
    movl    %r9d, %r8d
    shrl    $18, %r8d
    andl    $3, %r8d                /* disp */
    cmpl    $2, %r8d
    je      .L_rs_disp_return

    /* Validate next_pc = cpu->continuation is EVEN_PC or ODD_PC */
    movq    CPU_OFF_CONT(%rbx), %r11
    movq    %r11, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    subl    $ASM_DTP_EVEN_PC, %eax
    cmpl    $1, %eax
    ja      .L_slow_trampoline
    movl    %eax, %edx              /* %edx = next_phase (0 or 1) */

    /* Pre-check stack cache bounds for caller frame & return value push(es) */
    movl    %r9d, %ecx
    shrl    $9, %ecx
    andl    $0xFF, %ecx             /* caller_frame_size */
    movl    %r14d, %esi
    subl    %ecx, %esi              /* new_fp */
    movl    CPU_OFF_SC_LOWER(%rbx), %ecx
    cmpl    %ecx, %esi
    jb      .L_rs_refill            /* new_fp < sc_lower -> try same-page stack cache refill */
    movl    %r14d, %edi
    subl    %ecx, %edi              /* fp_vma - sc_lower */
    cmpl    $127, %edi              /* ensures fp_vma & fp_vma+1 both < 128 */
    jae     .L_slow_trampoline
    testl   %r8d, %r8d
    jz      .L_rs_chk_eff
    cmpl    $1, %r8d
    je      .L_rs_chk_val
    /* MULTIPLE (3): pushes at fp_vma and fp_vma+1 */
    cmpl    $111, %edi              /* ensures (fp_vma + 1 - sc_lower) < 112 */
    jae     .L_slow_trampoline
    movl    %r14d, %eax
    xorl    CPU_OFF_SC_OVERFLOW(%rbx), %eax
    testl   $0x7C, %eax
    jz      .L_slow_trampoline
    leal    1(%r14d), %eax
    xorl    CPU_OFF_SC_OVERFLOW(%rbx), %eax
    testl   $0x7C, %eax
    jz      .L_slow_trampoline
    jmp     .L_rs_read_fp
.L_rs_chk_eff:
    leal    -1(%r14d), %eax
    subl    %ecx, %eax
    cmpl    $128, %eax
    jae     .L_slow_trampoline
    jmp     .L_rs_read_fp
.L_rs_chk_val:
    cmpl    $112, %edi
    jae     .L_slow_trampoline
    movl    %r14d, %eax
    xorl    CPU_OFF_SC_OVERFLOW(%rbx), %eax
    testl   $0x7C, %eax
    jz      .L_slow_trampoline
.L_rs_read_fp:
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
    jz      .L_rs_do_eff
    cmpl    $1, %r8d
    je      .L_rs_do_val
    /* MULTIPLE (3): write ret_val at fp_vma, fixnum(1) at fp_vma+1 */
    movl    %r14d, %edi
    andl    $127, %edi
    movq    %r10, CPU_OFF_STACK_CACHE(%rbx,%rdi,8)
    leal    1(%r14d), %r13d
    movl    %esi, %r14d
    movabsq $(ASM_TAG_FIXNUM_HI | 1), %r12
    movl    %r13d, %edi
    andl    $127, %edi
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%rdi,8)
    movl    %r11d, %eax
    movl    %edx, %ecx
    jmp     .L_jump_target_pc_step_chk_irq
.L_rs_do_eff:
    leal    -1(%r14d), %r13d
    movl    %esi, %r14d
    movl    %r13d, %edi
    andl    $127, %edi
    movq    CPU_OFF_STACK_CACHE(%rbx,%rdi,8), %r12
    movl    %r11d, %eax
    movl    %edx, %ecx
    jmp     .L_jump_target_pc_step_chk_irq
.L_rs_do_val:
    movl    %r14d, %r13d
    movl    %esi, %r14d
    movq    %r10, %r12
    movl    %r13d, %edi
    andl    $127, %edi
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%rdi,8)
    movl    %r11d, %eax
    movl    %edx, %ecx
    jmp     .L_jump_target_pc_step_chk_irq

.L_rs_refill:
    /* Same-page stack-cache underflow refill for single-hop EFFECT/VALUE/MULTIPLE:
     * %esi = new_fp (< old_sc_lower = %ecx), %r8d = disp (0/1/3), %r10 = ret_val,
     * %r11 = next_pc, %edx = next_phase. Zero mutation until all checks pass! */
    movl    %r14d, %edi
    subl    %ecx, %edi              /* fp_vma - old_sc_lower */
    cmpl    $127, %edi              /* require fp0 & fp1 already in stack cache */
    jae     .L_slow_trampoline
    /* Read fp0 & fp1 before refill (save in 8(%rsp) & 16(%rsp)) */
    movl    %r14d, %eax
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %rax
    movq    %rax, 8(%rsp)           /* fp0 */
    leal    1(%r14d), %eax
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %rax
    testl   $0x38000000, %eax       /* restored CR has trace bits -> C */
    jnz     .L_slow_trampoline
    movq    %rax, 16(%rsp)          /* fp1 */

    /* Compute fill_to = new_fp, clamped so (new_sp - fill_to) <= 111 */
    movl    %esi, %edi              /* fill_to = new_fp */
    leal    -1(%r14d), %eax         /* new_sp = fp_vma - 1 */
    subl    %edi, %eax              /* new_sp - fill_to */
    cmpl    $112, %eax
    jb      1f
    leal    -112(%r14d), %edi       /* fill_to = new_sp - 111 = fp_vma - 112 */
1:
    cmpl    %ecx, %edi              /* require fill_to < old_sc_lower (loaded >= 1) */
    jae     .L_slow_trampoline
    /* Verify [fill_to .. old_sc_lower - 1] lies on a single 256-word page */
    leal    -1(%ecx), %eax          /* last_vma = old_sc_lower - 1 */
    xorl    %edi, %eax
    testl   $~0xFF, %eax
    jnz     .L_slow_trampoline

    /* Pre-check push bounds using new_sc_lower = fill_to & new_sc_ovf = old_ovf - loaded */
    movl    %ecx, %r9d
    subl    %edi, %r9d              /* %r9d = loaded = old_sc_lower - fill_to */
    movl    CPU_OFF_SC_OVERFLOW(%rbx), %eax
    subl    %r9d, %eax              /* %eax = new_sc_ovf */
    testl   %r8d, %r8d
    jz      2f                      /* EFFECT: new_sp - fill_to <= 111 < 128 already guaranteed */
    cmpl    $1, %r8d
    je      3f
    /* MULTIPLE (3): pushes at fp_vma and fp_vma + 1 */
    movl    %r14d, %r9d
    subl    %edi, %r9d              /* fp_vma - fill_to */
    cmpl    $111, %r9d
    jae     .L_slow_trampoline
    movl    %r14d, %r9d
    xorl    %eax, %r9d
    testl   $0x7C, %r9d
    jz      .L_slow_trampoline
    leal    1(%r14d), %r9d
    xorl    %eax, %r9d
    testl   $0x7C, %r9d
    jz      .L_slow_trampoline
    jmp     2f
3:
    /* VALUE (1): push at fp_vma */
    movl    %r14d, %r9d
    subl    %edi, %r9d
    cmpl    $112, %r9d
    jae     .L_slow_trampoline
    movl    %r14d, %r9d
    xorl    %eax, %r9d
    testl   $0x7C, %r9d
    jz      .L_slow_trampoline
2:
    /* Resolve single page at fill_to (%edi) in RAM / Map-Cache (RAW_READ: no DTP/TT check) */
    movq    CPU_OFF_MEM(%rbx), %r9
    testq   %r9, %r9
    jz      .L_slow_trampoline
    cmpl    $0, MEM_OFF_NUM_WATCHPOINTS(%r9)
    jne     .L_slow_trampoline
    cmpl    $0xF8000000, %edi
    jae     4f
    /* Zones 0..30: Map-Cache hit */
    movl    %edi, %eax
    shrl    $8, %eax                /* vpn */
    movl    %eax, 24(%rsp)          /* temp vpn */
    andl    $1023, %eax
    leaq    (%rax,%rax,2), %rax
    shlq    $3, %rax
    leaq    MEM_OFF_MAP_CACHE(%r9,%rax), %r9
    cmpb    $0, MC_OFF_VALID(%r9)
    je      .L_slow_trampoline
    movl    24(%rsp), %eax
    cmpl    %eax, MC_OFF_VPN(%r9)
    jne     .L_slow_trampoline
    movq    MC_OFF_HOST_PAGE(%r9), %r9
    testq   %r9, %r9
    jz      .L_slow_trampoline
    jmp     5f
4:
    /* Zone 31 main RAM */
    leal    -1(%ecx), %eax          /* last_vma = old_sc_lower - 1 */
    andl    $0x07FFFFFF, %eax
    cmpl    MEM_OFF_RAM_WORDS(%r9), %eax
    jae     .L_slow_trampoline
    movq    MEM_OFF_RAM(%r9), %r9
    testq   %r9, %r9
    jz      .L_slow_trampoline
    movl    %edi, %eax
    andl    $0x07FFFF00, %eax       /* base_pma of 256-word page */
    leaq    (%r9,%rax,8), %r9       /* %r9 = host_page */
5:
    /* Commit refill atomically: copy [fill_to .. old_sc_lower - 1] into stack_cache! */
    movl    %ecx, %eax
    subl    %edi, %eax              /* loaded = old_sc_lower - fill_to */
    subl    %eax, CPU_OFF_SC_OVERFLOW(%rbx)
    movl    %edi, CPU_OFF_SC_LOWER(%rbx)
    movl    %edx, 0(%rsp)           /* save next_phase across loop */
    movl    %ecx, 24(%rsp)          /* save old_sc_lower as loop end */
    movabsq $ASM_WORD_MASK, %rdx
    /* C refills downward and finishes at fill_to -> memory_data = host_page[fill_to & 0xFF] */
    movl    %edi, %eax
    andl    $0xFF, %eax
    movq    (%r9,%rax,8), %rax
    andq    %rdx, %rax
    movq    %rax, CPU_OFF_MEMORY_DATA(%rbx)
6:
    movl    %edi, %eax
    andl    $0xFF, %eax
    movq    (%r9,%rax,8), %rax
    andq    %rdx, %rax
    movl    %edi, %ecx
    andl    $127, %ecx
    movq    %rax, CPU_OFF_STACK_CACHE(%rbx,%rcx,8)
    incl    %edi
    cmpl    24(%rsp), %edi
    jb      6b
    /* Commit caller frame & deliver return value */
    movl    0(%rsp), %edx           /* restore next_phase */
    movq    8(%rsp), %rcx           /* fp0 */
    movq    16(%rsp), %rax          /* fp1 */
    movabsq $ASM_WORD_NO_CDR_MASK, %rdi
    andq    %rdi, %rcx
    movq    %rcx, CPU_OFF_CONT(%rbx)
    movl    %eax, CPU_OFF_CR(%rbx)
    andl    $0xFF, %eax
    addl    %esi, %eax
    movabsq $ASM_TAG_LOCATIVE_HI, %rdi
    orq     %rdi, %rax
    movq    %rax, CPU_OFF_LP(%rbx)
    testl   %r8d, %r8d
    jz      .L_rs_do_eff
    cmpl    $1, %r8d
    je      .L_rs_do_val
    /* MULTIPLE (3): write ret_val at fp_vma, fixnum(1) at fp_vma + 1 */
    movl    %r14d, %edi
    andl    $127, %edi
    movq    %r10, CPU_OFF_STACK_CACHE(%rbx,%rdi,8)
    leal    1(%r14d), %r13d
    movl    %esi, %r14d
    movabsq $(ASM_TAG_FIXNUM_HI | 1), %r12
    movl    %r13d, %edi
    andl    $127, %edi
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%rdi,8)
    movl    %r11d, %eax
    movl    %edx, %ecx
    jmp     .L_jump_target_pc_step_chk_irq
.L_rs_disp_return:
    /* Atomic multi-hop IVORY_DISP_RETURN (2): up to 4 hops ending in EFFECT/VALUE/MULTIPLE */
    xorl    %eax, %eax
    movl    %eax, 4(%rsp)           /* nhops = 0 */
    movl    %r14d, %esi             /* cur_fp = fp_vma */
    movl    CPU_OFF_SC_LOWER(%rbx), %ecx
.L_rs_dr_hop:
    movl    4(%rsp), %eax
    cmpl    $4, %eax
    jae     .L_slow_trampoline      /* > 4 tail-return hops -> C */
    movl    %r9d, %edx
    shrl    $9, %edx
    andl    $0xFF, %edx             /* caller_frame_size */
    cmpl    $2, %edx
    jb      .L_slow_trampoline      /* safety: ensure cur_fp >= next_fp + 2 */
    movl    %esi, %edi
    subl    %ecx, %edi              /* cur_fp - sc_lower */
    cmpl    $127, %edi
    jae     .L_slow_trampoline
    cmpl    $ASM_REG_TOS, 0(%rsp)
    jne     1f
    cmpl    $112, %edi
    jae     .L_slow_trampoline
    movl    %esi, %r8d
    xorl    CPU_OFF_SC_OVERFLOW(%rbx), %r8d
    testl   $0x7C, %r8d
    jz      .L_slow_trampoline
1:
    /* Save cur_fp in saved_fp[nhops] at 8(%rsp + nhops*4) */
    movl    %esi, 8(%rsp,%rax,4)
    incl    %eax
    movl    %eax, 4(%rsp)
    /* Compute next_fp = cur_fp - caller_frame_size and check >= sc_lower */
    movl    %esi, %edi
    subl    %edx, %edi              /* next_fp */
    cmpl    %ecx, %edi
    jb      .L_slow_trampoline
    /* Read saved fp0 (caller's continuation) & fp1 (caller's CR) */
    movl    %esi, %eax
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %r11 /* next_cont */
    leal    1(%esi), %eax
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %r9  /* next_cr */
    testl   $0x3F000000, %r9d       /* caller cleanup | trace bits -> C */
    jnz     .L_slow_trampoline
    movl    %edi, %esi              /* cur_fp = next_fp */
    movl    %r9d, %r8d
    shrl    $18, %r8d
    andl    $3, %r8d                /* caller_disp */
    cmpl    $2, %r8d
    je      .L_rs_dr_hop            /* chain another DISP_RETURN hop! */

    /* Final non-RETURN frame: %esi = cur_fp, %r9d = cur_cr, %r8d = disp (0/1/3), %r11 = final_next_pc */
    movq    %r11, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    subl    $ASM_DTP_EVEN_PC, %eax
    cmpl    $1, %eax
    ja      .L_slow_trampoline
    movl    %eax, %edx              /* %edx = final_phase */
    movl    %r9d, %eax
    shrl    $9, %eax
    andl    $0xFF, %eax
    movl    %esi, %edi
    subl    %eax, %edi              /* final_fp */
    cmpl    %ecx, %edi
    jb      .L_slow_trampoline
    movl    %edi, 24(%rsp)          /* save final_fp */
    movl    %esi, %edi
    subl    %ecx, %edi              /* cur_fp - sc_lower */
    cmpl    $127, %edi
    jae     .L_slow_trampoline
    testl   %r8d, %r8d
    jz      .L_rs_dr_chk_eff
    cmpl    $1, %r8d
    je      .L_rs_dr_chk_val
    /* Final MULTIPLE (3): pushes at cur_fp and cur_fp + 1 */
    cmpl    $111, %edi
    jae     .L_slow_trampoline
    movl    %esi, %eax
    xorl    CPU_OFF_SC_OVERFLOW(%rbx), %eax
    testl   $0x7C, %eax
    jz      .L_slow_trampoline
    leal    1(%esi), %eax
    xorl    CPU_OFF_SC_OVERFLOW(%rbx), %eax
    testl   $0x7C, %eax
    jz      .L_slow_trampoline
    jmp     .L_rs_dr_read_gfp
.L_rs_dr_chk_eff:
    leal    -1(%esi), %eax
    subl    %ecx, %eax
    cmpl    $128, %eax
    jae     .L_slow_trampoline
    jmp     .L_rs_dr_read_gfp
.L_rs_dr_chk_val:
    cmpl    $112, %edi
    jae     .L_slow_trampoline
    movl    %esi, %eax
    xorl    CPU_OFF_SC_OVERFLOW(%rbx), %eax
    testl   $0x7C, %eax
    jz      .L_slow_trampoline
.L_rs_dr_read_gfp:
    movl    %esi, %edi
    andl    $127, %edi
    movq    CPU_OFF_STACK_CACHE(%rbx,%rdi,8), %rcx /* g_fp0 */
    leal    1(%esi), %edi
    andl    $127, %edi
    movq    CPU_OFF_STACK_CACHE(%rbx,%rdi,8), %rax /* g_fp1 */
    testl   $0x38000000, %eax       /* grandparent trace bits -> C */
    jnz     .L_slow_trampoline
    /* Commit atomically! First mirror intermediate TOS writes if reg_no == TOS */
    cmpl    $ASM_REG_TOS, 0(%rsp)
    jne     .L_rs_dr_commit_frame
    movl    4(%rsp), %r9d           /* nhops (1..4) */
2:
    decl    %r9d
    movl    8(%rsp,%r9,4), %edi
    andl    $127, %edi
    movq    %r10, CPU_OFF_STACK_CACHE(%rbx,%rdi,8)
    testl   %r9d, %r9d
    jnz     2b
.L_rs_dr_commit_frame:
    movl    24(%rsp), %edi          /* final_fp */
    movabsq $ASM_WORD_NO_CDR_MASK, %r9
    andq    %r9, %rcx
    movq    %rcx, CPU_OFF_CONT(%rbx)
    movl    %eax, CPU_OFF_CR(%rbx)
    andl    $0xFF, %eax
    addl    %edi, %eax
    movabsq $ASM_TAG_LOCATIVE_HI, %r9
    orq     %r9, %rax
    movq    %rax, CPU_OFF_LP(%rbx)
    movl    %edi, %r14d             /* FP = final_fp */
    testl   %r8d, %r8d
    jz      .L_rs_dr_do_eff
    cmpl    $1, %r8d
    je      .L_rs_dr_do_val
    /* Final MULTIPLE (3): write ret_val at cur_fp, fixnum(1) at cur_fp + 1 */
    movl    %esi, %edi
    andl    $127, %edi
    movq    %r10, CPU_OFF_STACK_CACHE(%rbx,%rdi,8)
    leal    1(%esi), %r13d
    movabsq $(ASM_TAG_FIXNUM_HI | 1), %r12
    movl    %r13d, %edi
    andl    $127, %edi
    movq    %r12, CPU_OFF_STACK_CACHE(%rbx,%rdi,8)
    movl    %r11d, %eax
    movl    %edx, %ecx
    jmp     .L_jump_target_pc_step_chk_irq
.L_rs_dr_do_eff:
    leal    -1(%esi), %r13d
    movl    %r13d, %edi
    andl    $127, %edi
    movq    CPU_OFF_STACK_CACHE(%rbx,%rdi,8), %r12
    movl    %r11d, %eax
    movl    %edx, %ecx
    jmp     .L_jump_target_pc_step_chk_irq
.L_rs_dr_do_val:
    movl    %esi, %r13d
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
    READ_DATA_FAST                  /* %r10 = car word, memory_data updated */
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    andq    %r10, %rax
    UNARY_COMMIT_AND_NEXT %rax
1:
    movabsq $ASM_WORD_NIL, %rax
    UNARY_COMMIT_AND_NEXT %rax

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
    /* DTP_LIST: save cell_vma in %esi, read cell */
    movl    %r10d, %esi
    movl    %esi, %eax
    READ_DATA_FAST                  /* %r10 = cell (CDR preserved in <39:38>) */
    shrq    $38, %r10
    andl    $3, %r10d               /* cdr_code */
    cmpl    $0, %r10d               /* IVORY_CDR_NEXT -> (DTP_LIST, vma + 1) */
    je      3f
    cmpl    $1, %r10d               /* IVORY_CDR_NIL -> NIL */
    je      1f
    cmpl    $2, %r10d               /* IVORY_CDR_NORMAL -> DATA_READ(vma + 1) */
    jne     .L_slow_trampoline      /* IVORY_CDR_JUMP -> BAD_CDR_CODE trap */
    leal    1(%esi), %eax
    READ_DATA_FAST
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    andq    %r10, %rax
    UNARY_COMMIT_AND_NEXT %rax
3:
    leal    1(%esi), %eax           /* zero-extended vma + 1 */
    movabsq $ASM_TAG_LIST_HI, %r8
    orq     %r8, %rax
    UNARY_COMMIT_AND_NEXT %rax
2:
    movl    %r10d, %eax
    READ_DATA_FAST
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    andq    %r10, %rax
    UNARY_COMMIT_AND_NEXT %rax
1:
    movabsq $ASM_WORD_NIL, %rax
    UNARY_COMMIT_AND_NEXT %rax

    .p2align 4
.L_op_set_to_car:
    shrq    $32, %rdx
    RESOLVE_EA_IN_SC                /* %eax = ea (verified in stack cache) */
    movl    %eax, %edi              /* save ea */
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %r11 /* orig */
    movq    %r11, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_NIL, %eax
    je      1f
    cmpl    $ASM_DTP_LIST, %eax
    je      2f
    cmpl    $ASM_DTP_LOCATIVE, %eax
    jne     .L_slow_trampoline
2:
    movl    %r11d, %eax
    READ_DATA_FAST                  /* %r10 = car word */
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    andq    %r10, %rax
    jmp     3f
1:
    movabsq $ASM_WORD_NIL, %rax
3:
    /* Preserve orig CDR code in bits <39:38> */
    movabsq $ASM_CDR_JUMP_HI, %r8
    andq    %r8, %r11
    orq     %r11, %rax
    movl    %edi, %ecx
    andl    $127, %ecx
    movq    %rax, CPU_OFF_STACK_CACHE(%rbx,%rcx,8)
    cmpl    %r13d, %edi
    jne     4f
    movq    %rax, %r12
4:
    NEXT_STRIDE

    .p2align 4
.L_op_set_to_cdr:
    shrq    $32, %rdx
    RESOLVE_EA_IN_SC                /* %eax = ea */
    movl    %eax, %edi              /* save ea */
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %r11 /* orig */
    movq    %r11, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_NIL, %eax
    je      1f
    cmpl    $ASM_DTP_LOCATIVE, %eax
    je      2f
    cmpl    $ASM_DTP_LIST, %eax
    jne     .L_slow_trampoline
    movl    %r11d, %esi
    movl    %esi, %eax
    READ_DATA_FAST
    shrq    $38, %r10
    andl    $3, %r10d
    cmpl    $0, %r10d
    je      3f
    cmpl    $1, %r10d
    je      1f
    cmpl    $2, %r10d
    jne     .L_slow_trampoline
    leal    1(%esi), %eax
    READ_DATA_FAST
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    andq    %r10, %rax
    jmp     4f
3:
    leal    1(%esi), %eax
    movabsq $ASM_TAG_LIST_HI, %r8
    orq     %r8, %rax
    jmp     4f
2:
    movl    %r11d, %eax
    READ_DATA_FAST
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    andq    %r10, %rax
    jmp     4f
1:
    movabsq $ASM_WORD_NIL, %rax
4:
    movabsq $ASM_CDR_JUMP_HI, %r8
    andq    %r8, %r11
    orq     %r11, %rax
    movl    %edi, %ecx
    andl    $127, %ecx
    movq    %rax, CPU_OFF_STACK_CACHE(%rbx,%rcx,8)
    cmpl    %r13d, %edi
    jne     5f
    movq    %rax, %r12
5:
    NEXT_STRIDE

    .p2align 4
.L_op_set_to_cdr_push_car:
    shrq    $32, %rdx
    RESOLVE_EA_IN_SC                /* %eax = ea */
    movl    %eax, %edi              /* save ea */
    CHECK_PUSH_FAST                 /* %ecx = new_sp (preserved by READ_DATA_FAST!) */
    movl    %edi, %eax
    andl    $127, %eax
    movq    CPU_OFF_STACK_CACHE(%rbx,%rax,8), %r11 /* orig */
    movq    %r11, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_NIL, %eax
    je      1f
    cmpl    $ASM_DTP_LOCATIVE, %eax
    je      2f
    cmpl    $ASM_DTP_LIST, %eax
    jne     .L_slow_trampoline
    /* Single READ_DATA_FAST for both CAR and CDR code! */
    movl    %r11d, %esi
    movl    %esi, %eax
    READ_DATA_FAST                  /* %r10 = cell */
    movabsq $ASM_WORD_NO_CDR_MASK, %rdx
    andq    %r10, %rdx              /* %rdx = car_w (CDR=0) */
    shrq    $38, %r10
    andl    $3, %r10d
    cmpl    $0, %r10d
    je      3f
    cmpl    $1, %r10d
    je      4f
    cmpl    $2, %r10d
    jne     .L_slow_trampoline
    leal    1(%esi), %eax
    READ_DATA_FAST
    movabsq $ASM_WORD_NO_CDR_MASK, %rax
    andq    %r10, %rax              /* %rax = cdr_w */
    jmp     5f
3:
    leal    1(%esi), %eax
    movabsq $ASM_TAG_LIST_HI, %r8
    orq     %r8, %rax               /* %rax = DTP_LIST(vma+1) */
    jmp     5f
4:
    movabsq $ASM_WORD_NIL, %rax
    jmp     5f
2:
    movl    %r11d, %eax
    READ_DATA_FAST
    movabsq $ASM_WORD_NO_CDR_MASK, %rdx
    andq    %r10, %rdx              /* car_w = val */
    movq    %rdx, %rax              /* cdr_w = val */
    jmp     5f
1:
    movabsq $ASM_WORD_NIL, %rdx
    movq    %rdx, %rax
5:
    /* Commit atomically: write cdr_w (preserving orig CDR) to stack[ea], push car_w */
    movabsq $ASM_CDR_JUMP_HI, %r8
    andq    %r8, %r11
    orq     %r11, %rax
    andl    $127, %edi
    movq    %rax, CPU_OFF_STACK_CACHE(%rbx,%rdi,8)
    COMMIT_PUSH %rdx
    NEXT_STRIDE

