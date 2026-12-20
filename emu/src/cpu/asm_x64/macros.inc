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
 * Fast sequential dispatch for fused 2-instruction superinstructions (283..295):
 *   \slot2_reg points to op2 slot (ip + s1*8, where j = i + s1 in 1..511).
 *   Advances ip to slot2 + s2*8 (slots[-1] and slots[512..514] hold HANDLER_PAGE_EXIT!),
 *   decrements ASM_STK_BUDGET by 2 (caller verified ASM_STK_BUDGET >= 2), and dispatches.
 */
.macro NEXT_STRIDE_PAIR slot2_reg
    movsbq  SLOT_OFF_STRIDE(\slot2_reg), %rcx
    leaq    (\slot2_reg,%rcx,8), %rbp
    subq    $2, ASM_STK_BUDGET
    jz      .L_exit_budget
    movq    (%rbp), %rdx
    movzwl  %dx, %eax
    movslq  (%r15,%rax,4), %rcx
    addq    %r15, %rcx
    jmp     *%rcx
.endm

/*
 * Taken branch for fused 2-instruction superinstructions (287, 289..294):
 *   \slot2_reg points to op2 slot (ip + s1*8); %edx holds signed 10-bit delta (!= 0).
 *   Computes next_slot relative to op2's PC, decrements ASM_STK_BUDGET by 2,
 *   checks back-edge IRQs if delta < 0, and handles cross-page jumps via L0!
 */
.macro BRANCH_PAIR_TAKEN slot2_reg
    movq    \slot2_reg, %rax
    subq    ASM_STK_SLOTS, %rax
    sarq    $3, %rax                /* op2_slot (j in 1..511) */
    addl    %edx, %eax              /* next_slot = j + delta */
    cmpl    $512, %eax
    jae     .L_branch_pair_out_of_page
    movq    ASM_STK_SLOTS, %rcx
    leaq    (%rcx,%rax,8), %rbp
    subq    $2, ASM_STK_BUDGET
    jz      .L_exit_budget
    testl   %edx, %edx
    js      .L_check_back_irq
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

/* Split dispatch-site unary commit (eliminates shared jmp .L_unary_commit ITTAGE alias) */
.macro UNARY_COMMIT_AND_NEXT val_reg
    testl   %r11d, %r11d
    jnz     .L_uc_sp_\@
    CHECK_PUSH_FAST
    COMMIT_PUSH \val_reg
    NEXT_STRIDE
.L_uc_sp_\@:
    movq    \val_reg, %r12
    WRITE_THROUGH_TOS
    NEXT_STRIDE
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
 * Fast Map-Cache (Zones 0..30) + Zone-31 RAM / Boot PROM non-forwarding IVORY_MEM_DATA_READ:
 *   Input:  %eax = vma (uint32_t, non-physical)
 *   Output: %r10 = 40-bit word (original CDR preserved), updates cpu->memory_data.
 *   Preserves: %rcx, %rdx, %rsi, %rdi, %r11. Clobbers: %rax, %r8, %r9.
 *   Bails to .L_slow_trampoline on watchpoints, stack-cache overlap, mc miss,
 *   out-of-range, transport trap hit, or DTP < 8 || LOGIC_VAR || GC_FORWARD.
 */
.macro READ_DATA_FAST
    movq    CPU_OFF_MEM(%rbx), %r8
    testq   %r8, %r8
    jz      .L_slow_trampoline
    cmpl    $0, MEM_OFF_NUM_WATCHPOINTS(%r8)
    jne     .L_slow_trampoline
    movl    %eax, %r9d
    subl    CPU_OFF_SC_LOWER(%rbx), %r9d
    cmpl    $128, %r9d
    jb      .L_slow_trampoline
    cmpl    $0xF8000000, %eax
    jae     .L_rd_z31_\@
    /* Zones 0..30: Map-Cache probe */
    movl    %eax, %r9d
    shrl    $8, %r9d                /* vpn */
    movl    %r9d, %r10d
    andl    $1023, %r10d
    leaq    (%r10,%r10,2), %r10
    shlq    $3, %r10                /* idx * 24 */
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
    je      .L_rd_commit_\@
    movabsq $ASM_POINTER_DTP_MASK, %rax
    btq     %r9, %rax
    jnc     .L_rd_commit_\@
    movl    %r10d, %eax
    shrl    $27, %eax
    cmpl    $31, %eax
    je      .L_rd_commit_\@
    testl   %eax, %eax
    jz      .L_rd_eph_\@
    btl     %eax, CPU_OFF_ZONE_OLDSPACE(%rbx)
    jc      .L_slow_trampoline
    jmp     .L_rd_commit_\@
.L_rd_eph_\@:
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
    jmp     .L_rd_commit_\@
.L_rd_z31_\@:
    andl    $0x07FFFFFF, %eax
    cmpl    MEM_OFF_RAM_WORDS(%r8), %eax
    jae     .L_rd_prom_\@
    movq    MEM_OFF_RAM(%r8), %r9
    testq   %r9, %r9
    jz      .L_slow_trampoline
    movq    (%r9,%rax,8), %r10
    jmp     .L_rd_z31_chk_\@
.L_rd_prom_\@:
    subl    $0x07FE0000, %eax
    cmpl    $0x40, %eax
    jb      .L_slow_trampoline
    cmpl    MEM_OFF_BOOT_PROM_WORDS(%r8), %eax
    jae     .L_slow_trampoline
    movq    MEM_OFF_BOOT_PROM(%r8), %r9
    testq   %r9, %r9
    jz      .L_slow_trampoline
    movq    (%r9,%rax,8), %r10
.L_rd_z31_chk_\@:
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
.L_rd_commit_\@:
    movq    %r10, CPU_OFF_MEMORY_DATA(%rbx)
.endm

/*
 * Check 4-way dcache->ppn_tags[set][0..3] BEFORE mutating RAM/stack/BAR.
 * Input:  %r8 = IvoryMem *mem, %esi = pma (uint32_t)
 * Clobbers: %rax, %rcx, %rdi. Preserves: %r8, %r9, %r10, %r11, %rdx, %rsi.
 * Bails to .L_slow_trampoline on the ~0.0001% hit on a cached code page.
 */
.macro PRECHECK_DCACHE_PPN_NO_HIT
    movq    MEM_OFF_DCACHE(%r8), %rdi
    testq   %rdi, %rdi
    jz      .L_dc_ok_\@
    movl    %esi, %eax
    shrl    $8, %eax                /* ppn (bits 23:0, bit 25=0) */
    movl    %eax, %ecx
    shrl    $9, %ecx
    xorl    %eax, %ecx
    movl    %eax, %edi
    shrl    $18, %edi
    xorl    %edi, %ecx
    andl    $DCACHE_SETS_MASK, %ecx /* set */
    movq    MEM_OFF_DCACHE(%r8), %rdi
    shlq    $4, %rcx                /* set * 16 */
    addq    %rcx, %rdi              /* &dcache->ppn_tags[set][0] */
    movl    0(%rdi), %ecx
    andl    $~DCACHE_TT_FLAG, %ecx
    cmpl    %eax, %ecx
    je      .L_slow_trampoline
    movl    4(%rdi), %ecx
    andl    $~DCACHE_TT_FLAG, %ecx
    cmpl    %eax, %ecx
    je      .L_slow_trampoline
    movl    8(%rdi), %ecx
    andl    $~DCACHE_TT_FLAG, %ecx
    cmpl    %eax, %ecx
    je      .L_slow_trampoline
    movl    12(%rdi), %ecx
    andl    $~DCACHE_TT_FLAG, %ecx
    cmpl    %eax, %ecx
    je      .L_slow_trampoline
.L_dc_ok_\@:
.endm

/*
 * Mark RAM dirty bitmap for all 4 memory banks (Main RAM + Expansion Banks 1..3).
 * Input:  %r8 = IvoryMem *mem, %esi = pma (uint32_t)
 * Clobbers: %rax, %rcx, %rdi.
 */
.macro MARK_RAM_DIRTY_PMA
    cmpl    MEM_OFF_RAM_WORDS(%r8), %esi
    jae     .L_mrd_exp_\@
    movq    MEM_OFF_RAM_DIRTY_BM(%r8), %rdi
    testq   %rdi, %rdi
    jz      .L_mrd_done_\@
    movl    %esi, %eax
    shrl    $8, %eax                /* ppn */
    movl    %eax, %ecx
    shrl    $6, %ecx                /* word_idx */
    cmpl    MEM_OFF_RAM_DIRTY_WORDS(%r8), %ecx
    jae     .L_mrd_done_\@
    movl    $1, %esi
    shlxq   %rax, %rsi, %rsi
    orq     %rsi, (%rdi,%rcx,8)
    jmp     .L_mrd_done_\@
.L_mrd_exp_\@:
    cmpl    $0x40000000, %esi       /* io_sram (>= 0x40000000) has no dirty bitmap */
    jae     .L_mrd_done_\@
    movq    MEM_OFF_BANKS(%r8), %rdi
    testq   %rdi, %rdi
    jz      .L_mrd_done_\@
    movl    %esi, %eax
    shrl    $28, %eax               /* bank_idx 1..3 */
    shlq    $5, %rax                /* * BANK_SIZE (32) */
    addq    %rax, %rdi
    movl    %esi, %eax
    andl    $0x0FFFFFFF, %eax       /* off */
    cmpl    BANK_OFF_WORD_COUNT(%rdi), %eax
    jae     .L_mrd_done_\@
    movq    BANK_OFF_DIRTY_BM(%rdi), %rcx
    testq   %rcx, %rcx
    jz      .L_mrd_done_\@
    shrl    $8, %eax                /* page */
    movl    %eax, %esi
    shrl    $6, %esi                /* word_idx */
    cmpl    BANK_OFF_DIRTY_WORDS(%rdi), %esi
    jae     .L_mrd_done_\@
    movl    $1, %edi
    shlxq   %rax, %rdi, %rdi
    orq     %rdi, (%rcx,%rsi,8)
.L_mrd_done_\@:
.endm

/*
 * Resolve writable RAM host slot for IVORY_MEM_RAW_READ write (BLOCK-WRITE, MEMORY-WRITE).
 * Input:  %r9  = addr IvoryWord (dtp + pointer)
 *         %r10 = val IvoryWord to write (40-bit masked)
 * Output: %r8  = IvoryMem *mem
 *         %rdx = IvoryWord *host_slot
 *         %esi = pma (uint32_t)
 * Preserves: %r10, %r11. Clobbers: %rax, %rcx, %rdi, %r9.
 * Pre-checks watchpoints, stack shadow, write_protect, modified, ephemeral_ref,
 * and 4-way dcache->ppn_tags BEFORE returning (bails to .L_slow_trampoline untouched!).
 */
.macro RESOLVE_WRITABLE_RAM_SLOT
    movq    CPU_OFF_MEM(%rbx), %r8
    testq   %r8, %r8
    jz      .L_slow_trampoline
    cmpl    $0, MEM_OFF_NUM_WATCHPOINTS(%r8)
    jne     .L_slow_trampoline
    movq    %r9, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_PHYS_ADDR, %eax
    je      .L_wrs_phys_\@
    /* Virtual address: check stack-cache shadow */
    movl    %r9d, %eax
    subl    CPU_OFF_SC_LOWER(%rbx), %eax
    cmpl    $128, %eax
    jb      .L_slow_trampoline
    cmpl    $0xF8000000, %r9d
    jae     .L_wrs_z31_\@
    /* Zones 0..30: Map-Cache hit */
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
    cmpb    $0, MC_OFF_WRITE_PROTECT(%rdi)
    jne     .L_slow_trampoline
    cmpb    $0, MC_OFF_MODIFIED(%rdi)
    je      .L_slow_trampoline
    movq    MC_OFF_HOST_PAGE(%rdi), %rdx
    testq   %rdx, %rdx
    jz      .L_slow_trampoline
    /* Check ephemeral_group_bit(val) against mc->ephemeral_ref */
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    movabsq $ASM_POINTER_DTP_MASK, %rcx
    btq     %rax, %rcx
    jnc     .L_wrs_mc_ok_\@
    movl    %r10d, %eax
    shrl    $27, %eax
    testl   %eax, %eax
    jnz     .L_wrs_mc_ok_\@
    movl    %r10d, %eax
    shrl    $24, %eax
    andl    $3, %eax                /* group 0..3 */
    movzbl  MC_OFF_EPH_REF(%rdi), %ecx
    btl     %eax, %ecx
    jnc     .L_slow_trampoline      /* needs PHT1 ephemeral_ref sync */
.L_wrs_mc_ok_\@:
    movl    %r9d, %eax
    andl    $0xFF, %eax
    leaq    (%rdx,%rax,8), %rdx     /* host_slot */
    movl    MC_OFF_PPN(%rdi), %esi
    shll    $8, %esi
    orl     %eax, %esi              /* pma */
    jmp     .L_wrs_dcache_\@
.L_wrs_z31_\@:
    movl    %r9d, %esi
    andl    $0x07FFFFFF, %esi       /* pma */
    cmpl    MEM_OFF_RAM_WORDS(%r8), %esi
    jae     .L_slow_trampoline
    movq    MEM_OFF_RAM(%r8), %rdx
    testq   %rdx, %rdx
    jz      .L_slow_trampoline
    leaq    (%rdx,%rsi,8), %rdx
    jmp     .L_wrs_dcache_\@
.L_wrs_phys_\@:
    movl    %r9d, %esi              /* pma */
    cmpl    MEM_OFF_RAM_WORDS(%r8), %esi
    jae     .L_wrs_phys_exp_\@
    movq    MEM_OFF_RAM(%r8), %rdx
    testq   %rdx, %rdx
    jz      .L_slow_trampoline
    leaq    (%rdx,%rsi,8), %rdx
    jmp     .L_wrs_dcache_\@
.L_wrs_phys_exp_\@:
    movl    %esi, %eax
    subl    $0x10000000, %eax
    cmpl    $0x30000000, %eax
    jae     .L_wrs_phys_io_\@       /* check io_sram before bailing (MMIO/VRAM) */
    movq    MEM_OFF_BANKS(%r8), %rdi
    testq   %rdi, %rdi
    jz      .L_slow_trampoline
    movl    %esi, %eax
    shrl    $28, %eax               /* bank_idx 1..3 */
    shlq    $5, %rax
    addq    %rax, %rdi
    movl    %esi, %eax
    andl    $0x0FFFFFFF, %eax       /* off */
    cmpl    BANK_OFF_WORD_COUNT(%rdi), %eax
    jae     .L_slow_trampoline
    movq    BANK_OFF_WORDS(%rdi), %rdx
    testq   %rdx, %rdx
    jz      .L_slow_trampoline
    leaq    (%rdx,%rax,8), %rdx
    jmp     .L_wrs_dcache_\@
.L_wrs_phys_io_\@:
    movl    %esi, %eax
    subl    $0x40000000, %eax
    cmpl    $0x10000, %eax
    jae     .L_slow_trampoline
    movq    MEM_OFF_IO_SRAM(%r8), %rdx
    testq   %rdx, %rdx
    jz      .L_slow_trampoline
    leaq    (%rdx,%rax,8), %rdx
    jmp     .L_wrs_done_\@          /* io_sram is never in dcache */
.L_wrs_dcache_\@:
    PRECHECK_DCACHE_PPN_NO_HIT
.L_wrs_done_\@:
.endm

/*
 * Resolve writable RAM host slot for Table-13 IVORY_MEM_DATA_WRITE (RPLACA, RPLACD, ASET-1).
 * Input:  %eax = vma (uint32_t, guaranteed non-physical)
 *         %r10 = val IvoryWord to write (CDR bits will be replaced by existing cell's CDR)
 * Output: %r8  = IvoryMem *mem
 *         %rdx = IvoryWord *host_slot
 *         %esi = pma (uint32_t)
 *         %r10 = merged 40-bit word ((val & NO_CDR) | (existing & CDR)) ready to store
 * Preserves: %r9, %r11. Clobbers: %rax, %rcx, %rdi, %rdx, %rsi, %r8.
 * Pre-checks watchpoints, stack shadow, write_protect, modified, ephemeral_ref,
 * Table-13 DATA_WRITE existing DTP (allows DTP_NULL=0 & >=8 except GC_FORWARD=37),
 * and 4-way dcache->ppn_tags BEFORE returning (bails to .L_slow_trampoline untouched!).
 */
.macro RESOLVE_DATA_WRITE_RAM_SLOT
    movq    CPU_OFF_MEM(%rbx), %r8
    testq   %r8, %r8
    jz      .L_slow_trampoline
    cmpl    $0, MEM_OFF_NUM_WATCHPOINTS(%r8)
    jne     .L_slow_trampoline
    movl    %eax, %ecx
    subl    CPU_OFF_SC_LOWER(%rbx), %ecx
    cmpl    $128, %ecx
    jb      .L_slow_trampoline
    cmpl    $0xF8000000, %eax
    jae     .L_dws_z31_\@
    /* Zones 0..30: Map-Cache hit */
    movl    %eax, %ecx
    shrl    $8, %ecx                /* vpn */
    movl    %ecx, %edi
    andl    $1023, %edi
    leaq    (%rdi,%rdi,2), %rdi
    shlq    $3, %rdi
    leaq    MEM_OFF_MAP_CACHE(%r8,%rdi), %rdi /* mc */
    cmpb    $0, MC_OFF_VALID(%rdi)
    je      .L_slow_trampoline
    cmpl    %ecx, MC_OFF_VPN(%rdi)
    jne     .L_slow_trampoline
    cmpb    $0, MC_OFF_WRITE_PROTECT(%rdi)
    jne     .L_slow_trampoline
    cmpb    $0, MC_OFF_MODIFIED(%rdi)
    je      .L_slow_trampoline
    movq    MC_OFF_HOST_PAGE(%rdi), %rdx
    testq   %rdx, %rdx
    jz      .L_slow_trampoline
    /* Check ephemeral_group_bit(val) against mc->ephemeral_ref */
    movq    %r10, %rcx
    shrq    $32, %rcx
    andl    $0x3F, %ecx
    movabsq $ASM_POINTER_DTP_MASK, %rsi
    btq     %rcx, %rsi
    jnc     .L_dws_mc_eph_ok_\@
    movl    %r10d, %ecx
    shrl    $27, %ecx
    testl   %ecx, %ecx
    jnz     .L_dws_mc_eph_ok_\@
    movl    %r10d, %ecx
    shrl    $24, %ecx
    andl    $3, %ecx
    movzbl  MC_OFF_EPH_REF(%rdi), %esi
    btl     %ecx, %esi
    jnc     .L_slow_trampoline
.L_dws_mc_eph_ok_\@:
    andl    $0xFF, %eax
    leaq    (%rdx,%rax,8), %rdx     /* host_slot */
    movl    MC_OFF_PPN(%rdi), %esi
    shll    $8, %esi
    orl     %eax, %esi              /* pma */
    jmp     .L_dws_chk_existing_\@
.L_dws_z31_\@:
    movl    %eax, %esi
    andl    $0x07FFFFFF, %esi       /* pma */
    cmpl    MEM_OFF_RAM_WORDS(%r8), %esi
    jae     .L_slow_trampoline
    movq    MEM_OFF_RAM(%r8), %rdx
    testq   %rdx, %rdx
    jz      .L_slow_trampoline
    leaq    (%rdx,%rsi,8), %rdx
.L_dws_chk_existing_\@:
    movq    (%rdx), %rax
    movq    %rax, %rcx
    shrq    $32, %rcx
    andl    $0x3F, %ecx
    movabsq $0x00000020000000FE, %rdi /* MON_FWD..ELEM_FWD (1..7) | GC_FORWARD (37) */
    btq     %rcx, %rdi
    jc      .L_slow_trampoline
    movabsq $ASM_CDR_JUMP_HI, %rcx
    andq    %rcx, %rax
    movabsq $ASM_WORD_NO_CDR_MASK, %rcx
    andq    %rcx, %r10
    orq     %rax, %r10
    PRECHECK_DCACHE_PPN_NO_HIT
.endm

/*
 * Fast Table-13 cycle read (handles RAW_READ=11, GC_COPY=10, SCAVENGE=8,
 * DATA_READ=0, CDR_READ=9, HEADER_READ=6, STRUCTURE_OFFSET=7; virtual Map-Cache,
 * Zone 31 RAM/PROM, and DTP_PHYSICAL_ADDRESS across all 4 RAM banks).
 * Input:  %r9  = addr IvoryWord (dtp in <37:32>, vma/pma in <31:0>)
 *         %edi = IvoryMemoryCycleType (0..15)
 * Output: %r10 = 40-bit word (original CDR preserved).
 *         Does NOT write cpu->memory_data yet (caller commits atomically!).
 * Preserves: %rdx, %rsi, %r11. Clobbers: %rax, %rcx, %rdi, %r8, %r9.
 */
.macro READ_CYCLE_FAST
    movq    CPU_OFF_MEM(%rbx), %r8
    testq   %r8, %r8
    jz      .L_slow_trampoline
    cmpl    $0, MEM_OFF_NUM_WATCHPOINTS(%r8)
    jne     .L_slow_trampoline
    movq    %r9, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax
    cmpl    $ASM_DTP_PHYS_ADDR, %eax
    je      .L_rcf_phys_\@
    /* Virtual address: check stack-cache shadow */
    movl    %r9d, %eax
    subl    CPU_OFF_SC_LOWER(%rbx), %eax
    cmpl    $128, %eax
    jb      .L_slow_trampoline
    cmpl    $0xF8000000, %r9d
    jae     .L_rcf_z31_\@
    /* Zones 0..30: Map-Cache probe */
    movl    %r9d, %ecx
    shrl    $8, %ecx                /* vpn */
    movl    %ecx, %eax
    andl    $1023, %eax
    leaq    (%rax,%rax,2), %rax
    shlq    $3, %rax
    leaq    MEM_OFF_MAP_CACHE(%r8,%rax), %rax
    cmpb    $0, MC_OFF_VALID(%rax)
    je      .L_slow_trampoline
    cmpl    %ecx, MC_OFF_VPN(%rax)
    jne     .L_slow_trampoline
    movq    MC_OFF_HOST_PAGE(%rax), %rcx
    testq   %rcx, %rcx
    jz      .L_slow_trampoline
    movzbl  MC_OFF_TRANSPORT_TRAP(%rax), %r8d
    movl    %r9d, %eax
    andl    $0xFF, %eax
    movq    (%rcx,%rax,8), %r10
    jmp     .L_rcf_got_\@
.L_rcf_z31_\@:
    movl    %r9d, %eax
    andl    $0x07FFFFFF, %eax
    cmpl    MEM_OFF_RAM_WORDS(%r8), %eax
    jae     .L_rcf_prom_\@
    movq    MEM_OFF_RAM(%r8), %rcx
    testq   %rcx, %rcx
    jz      .L_slow_trampoline
    movq    (%rcx,%rax,8), %r10
    xorl    %r8d, %r8d
    jmp     .L_rcf_got_\@
.L_rcf_prom_\@:
    subl    $0x07FE0000, %eax
    cmpl    $0x40, %eax
    jb      .L_slow_trampoline
    cmpl    MEM_OFF_BOOT_PROM_WORDS(%r8), %eax
    jae     .L_slow_trampoline
    movq    MEM_OFF_BOOT_PROM(%r8), %rcx
    testq   %rcx, %rcx
    jz      .L_slow_trampoline
    movq    (%rcx,%rax,8), %r10
    xorl    %r8d, %r8d
    jmp     .L_rcf_got_\@
.L_rcf_phys_\@:
    movl    %r9d, %eax
    cmpl    MEM_OFF_RAM_WORDS(%r8), %eax
    jae     .L_rcf_phys_exp_\@
    movq    MEM_OFF_RAM(%r8), %rcx
    testq   %rcx, %rcx
    jz      .L_slow_trampoline
    movq    (%rcx,%rax,8), %r10
    xorl    %r8d, %r8d
    jmp     .L_rcf_got_\@
.L_rcf_phys_exp_\@:
    movl    %eax, %ecx
    subl    $0x10000000, %ecx
    cmpl    $0x30000000, %ecx
    jae     .L_rcf_phys_io_\@
    movq    MEM_OFF_BANKS(%r8), %rcx
    testq   %rcx, %rcx
    jz      .L_slow_trampoline
    movl    %eax, %r9d
    shrl    $28, %r9d
    shlq    $5, %r9
    addq    %r9, %rcx
    andl    $0x0FFFFFFF, %eax
    cmpl    BANK_OFF_WORD_COUNT(%rcx), %eax
    jae     .L_slow_trampoline
    movq    BANK_OFF_WORDS(%rcx), %rcx
    testq   %rcx, %rcx
    jz      .L_slow_trampoline
    movq    (%rcx,%rax,8), %r10
    xorl    %r8d, %r8d
    jmp     .L_rcf_got_\@
.L_rcf_phys_io_\@:
    movl    %eax, %ecx
    subl    $0x40000000, %ecx
    cmpl    $0x10000, %ecx
    jae     .L_rcf_phys_vram_\@
    movq    MEM_OFF_IO_SRAM(%r8), %r9
    testq   %r9, %r9
    jz      .L_slow_trampoline
    movq    (%r9,%rcx,8), %r10
    xorl    %r8d, %r8d
    jmp     .L_rcf_got_\@
.L_rcf_phys_vram_\@:
    subl    $0x48000000, %eax
    cmpl    MEM_OFF_VRAM_WORDS(%r8), %eax
    jae     .L_slow_trampoline
    movq    MEM_OFF_VRAM(%r8), %r9
    testq   %r9, %r9
    jz      .L_slow_trampoline
    movq    (%r9,%rax,8), %r10
    xorl    %r8d, %r8d
.L_rcf_got_\@:
    movabsq $ASM_WORD_MASK, %rax
    andq    %rax, %r10
    cmpl    $11, %edi               /* IVORY_MEM_RAW_READ: no DTP check, no transport */
    je      .L_rcf_done_\@
    movq    %r10, %rax
    shrq    $32, %rax
    andl    $0x3F, %eax             /* %eax = word.dtp */
    cmpl    $10, %edi               /* IVORY_MEM_GC_COPY */
    je      .L_rcf_gc_copy_\@
    cmpl    $8, %edi                /* IVORY_MEM_SCAVENGE */
    je      .L_rcf_scav_\@
    testl   %edi, %edi              /* IVORY_MEM_DATA_READ (0) */
    jz      .L_rcf_data_\@
    cmpl    $9, %edi                /* IVORY_MEM_CDR_READ */
    je      .L_rcf_cdr_\@
    cmpl    $6, %edi                /* IVORY_MEM_HEADER_READ */
    je      .L_rcf_hdr_\@
    cmpl    $4, %edi                /* IVORY_MEM_BIND_READ_NO_MONITOR */
    je      .L_rcf_bind_\@
    cmpl    $2, %edi                /* IVORY_MEM_BIND_READ */
    je      .L_rcf_bind_\@
    cmpl    $7, %edi                /* IVORY_MEM_STRUCTURE_OFFSET */
    jne     .L_slow_trampoline
    cmpl    $6, %eax                /* DTP_HEADER_FORWARD */
    je      .L_slow_trampoline
    cmpl    $ASM_DTP_GC_FORWARD, %eax
    je      .L_slow_trampoline
    jmp     .L_rcf_done_\@
.L_rcf_bind_\@:
    movabsq $0x00000020000000EE, %rcx /* MON_FWD(1)|HDR_P(2)|HDR_I(3)|1QFWD(5)|HFWD(6)|EFWD(7)|GCFWD(37) */
    btq     %rax, %rcx
    jc      .L_slow_trampoline
    jmp     .L_rcf_tt_\@
.L_rcf_gc_copy_\@:
    cmpl    $ASM_DTP_GC_FORWARD, %eax
    je      .L_slow_trampoline
    jmp     .L_rcf_done_\@
.L_rcf_scav_\@:
    cmpl    $ASM_DTP_GC_FORWARD, %eax
    je      .L_slow_trampoline
    jmp     .L_rcf_tt_\@
.L_rcf_cdr_\@:
    movabsq $0x00000020000000CC, %rcx /* HEADER_P(2)|HEADER_I(3)|HFWD(6)|EFWD(7)|GCFWD(37) */
    btq     %rax, %rcx
    jc      .L_slow_trampoline
    jmp     .L_rcf_done_\@
.L_rcf_hdr_\@:
    cmpl    $2, %eax                /* DTP_HEADER_P */
    je      .L_rcf_tt_\@
    cmpl    $ASM_DTP_HEADER_I, %eax /* DTP_HEADER_I (3, non-pointer) */
    je      .L_rcf_done_\@
    jmp     .L_slow_trampoline
.L_rcf_data_\@:
    cmpl    $8, %eax
    jb      .L_slow_trampoline
    cmpl    $ASM_DTP_LOGIC_VAR, %eax
    je      .L_slow_trampoline
    cmpl    $ASM_DTP_GC_FORWARD, %eax
    je      .L_slow_trampoline
.L_rcf_tt_\@:
    testl   %r8d, %r8d
    jz      .L_rcf_done_\@
    movabsq $ASM_POINTER_DTP_MASK, %rcx
    btq     %rax, %rcx
    jnc     .L_rcf_done_\@
    movl    %r10d, %ecx
    shrl    $27, %ecx
    cmpl    $31, %ecx
    je      .L_rcf_done_\@
    testl   %ecx, %ecx
    jz      .L_rcf_eph_\@
    btl     %ecx, CPU_OFF_ZONE_OLDSPACE(%rbx)
    jc      .L_slow_trampoline
    jmp     .L_rcf_done_\@
.L_rcf_eph_\@:
    testl   $1, CPU_OFF_ZONE_OLDSPACE(%rbx)
    jnz     .L_slow_trampoline
    movl    %r10d, %ecx
    shrl    $21, %ecx
    andl    $31, %ecx
    movl    CPU_OFF_EPH_OLDSPACE(%rbx), %r9d
    shrxl   %ecx, %r9d, %r9d
    andl    $1, %r9d
    movl    %r10d, %ecx
    shrl    $26, %ecx
    andl    $1, %ecx
    cmpl    %ecx, %r9d
    je      .L_slow_trampoline
.L_rcf_done_\@:
.endm

