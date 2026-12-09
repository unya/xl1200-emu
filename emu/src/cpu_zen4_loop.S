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
    /* 0000..0037 */
    SLOT_AT   0000, .L_op_car               /* OP_CAR */
    SLOT_AT   0001, .L_op_cdr               /* OP_CDR */
    SLOT_AT   0002, .L_op_endp              /* OP_ENDP */
    FILL_SLOW 0003, 0010
    SLOT_AT   0010, .L_op_start_call        /* OP_START_CALL */
    SLOT_AT   0011, .L_op_jump              /* OP_JUMP */
    SLOT_AT   0012, .L_op_tag               /* OP_TAG */
    FILL_SLOW 0013, 0030
    SLOT_AT   0030, .L_op_block_write       /* OP_BLOCK_0_WRITE */
    SLOT_AT   0031, .L_op_block_write       /* OP_BLOCK_1_WRITE */
    SLOT_AT   0032, .L_op_block_write       /* OP_BLOCK_2_WRITE */
    SLOT_AT   0033, .L_op_block_write       /* OP_BLOCK_3_WRITE */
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
    /* 0060..0077: 16 dedicated OP_BRANCH_TRUE* / OP_BRANCH_FALSE* variants */
    SLOT_AT   0060, .L_op_bc_0060
    SLOT_AT   0061, .L_op_bc_0061
    SLOT_AT   0062, .L_op_bc_0062
    SLOT_AT   0063, .L_op_bc_0063
    SLOT_AT   0064, .L_op_bc_0064
    SLOT_AT   0065, .L_op_bc_0065
    SLOT_AT   0066, .L_op_bc_0066
    SLOT_AT   0067, .L_op_bc_0067
    SLOT_AT   0070, .L_op_bc_0070
    SLOT_AT   0071, .L_op_bc_0071
    SLOT_AT   0072, .L_op_bc_0072
    SLOT_AT   0073, .L_op_bc_0073
    SLOT_AT   0074, .L_op_bc_0074
    SLOT_AT   0075, .L_op_bc_0075
    SLOT_AT   0076, .L_op_bc_0076
    SLOT_AT   0077, .L_op_bc_0077
    /* 0100..0177 */
    SLOT_AT   0100, .L_op_push              /* OP_PUSH */
    SLOT_AT   0101, .L_op_push_n_nils       /* OP_PUSH_N_NILS */
    SLOT_AT   0102, .L_op_push_address_sp_rel /* OP_PUSH_ADDRESS_SP_RELATIVE */
    FILL_SLOW 0103, 0104
    SLOT_AT   0104, .L_op_return_multiple   /* OP_RETURN_MULTIPLE */
    FILL_SLOW 0105, 0110
    SLOT_AT   0110, .L_op_push_instance_var /* OP_PUSH_INSTANCE_VARIABLE */
    FILL_SLOW 0111, 0115
    SLOT_AT   0115, .L_op_return_single     /* OP_RETURN_SINGLE */
    SLOT_AT   0116, .L_op_memory_read       /* OP_MEMORY_READ */
    FILL_SLOW 0117, 0120
    SLOT_AT   0120, .L_op_block_read        /* OP_BLOCK_0_READ */
    SLOT_AT   0121, .L_op_block_read        /* OP_BLOCK_1_READ */
    SLOT_AT   0122, .L_op_block_read        /* OP_BLOCK_2_READ */
    SLOT_AT   0123, .L_op_block_read        /* OP_BLOCK_3_READ */
    FILL_SLOW 0124, 0130
    SLOT_AT   0130, .L_op_block_read_test   /* OP_BLOCK_0_READ_TEST */
    SLOT_AT   0131, .L_op_block_read_test   /* OP_BLOCK_1_READ_TEST */
    SLOT_AT   0132, .L_op_block_read_test   /* OP_BLOCK_2_READ_TEST */
    SLOT_AT   0133, .L_op_block_read_test   /* OP_BLOCK_3_READ_TEST */
    SLOT_AT   0134, .L_op_finish_call_n     /* OP_FINISH_CALL_N */
    FILL_SLOW 0135, 0140
    SLOT_AT   0140, .L_op_set_to_car        /* OP_SET_TO_CAR */
    SLOT_AT   0141, .L_op_set_to_cdr        /* OP_SET_TO_CDR */
    SLOT_AT   0142, .L_op_set_to_cdr_push_car /* OP_SET_TO_CDR_PUSH_CAR */
    SLOT_AT   0143, .L_op_increment         /* OP_INCREMENT */
    SLOT_AT   0144, .L_op_decrement         /* OP_DECREMENT */
    SLOT_AT   0145, .L_op_pointer_increment /* OP_POINTER_INCREMENT */
    FILL_SLOW 0146, 0150
    SLOT_AT   0150, .L_op_push_address      /* OP_PUSH_ADDRESS */
    SLOT_AT   0151, .L_op_set_sp_to_addr    /* OP_SET_SP_TO_ADDRESS */
    SLOT_AT   0152, .L_op_set_sp_to_addr_save_tos /* OP_SET_SP_TO_ADDRESS_SAVE_TOS */
    FILL_SLOW 0153, 0154
    SLOT_AT   0154, .L_op_read_int_reg      /* OP_READ_INTERNAL_REGISTER */
    SLOT_AT   0155, .L_op_write_int_reg     /* OP_WRITE_INTERNAL_REGISTER */
    SLOT_AT   0156, .L_op_coproc_read       /* OP_COPROCESSOR_READ */
    FILL_SLOW 0157, 0170
    SLOT_AT   0170, .L_op_ldb               /* OP_LDB */
    SLOT_AT   0171, .L_op_char_ldb          /* OP_CHAR_LDB */
    SLOT_AT   0172, .L_op_p_ldb             /* OP_P_LDB */
    FILL_SLOW 0173, 0174
    SLOT_AT   0174, .L_op_branch            /* OP_BRANCH */
    SLOT_AT   0175, .L_op_loop_dec_tos      /* OP_LOOP_DECREMENT_TOS */
    SLOT_AT   0176, .L_op_entry_common      /* OP_ENTRY_REST_ACCEPTED */
    SLOT_AT   0177, .L_op_entry_common      /* OP_ENTRY_REST_NOT_ACCEPTED */
    /* 0200..0277 */
    SLOT_AT   0200, .L_op_rplaca            /* OP_RPLACA */
    SLOT_AT   0201, .L_op_rplacd            /* OP_RPLACD */
    FILL_SLOW 0202, 0215
    SLOT_AT   0215, .L_op_logand            /* OP_LOGAND */
    SLOT_AT   0216, .L_op_logxor            /* OP_LOGXOR */
    SLOT_AT   0217, .L_op_logior            /* OP_LOGIOR */
    FILL_SLOW 0220, 0221
    SLOT_AT   0221, .L_op_lsh               /* OP_LSH */
    FILL_SLOW 0222, 0225
    SLOT_AT   0225, .L_op_rgetf             /* OP_RGETF */
    FILL_SLOW 0226, 0230
    SLOT_AT   0230, .L_op_pointer_plus      /* OP_POINTER_PLUS */
    SLOT_AT   0231, .L_op_pointer_diff      /* OP_POINTER_DIFFERENCE */
    SLOT_AT   0232, .L_op_ash               /* OP_ASH */
    SLOT_AT   0233, .L_op_store_conditional /* OP_STORE_CONDITIONAL */
    SLOT_AT   0234, .L_op_memory_write      /* OP_MEMORY_WRITE */
    FILL_SLOW 0235, 0260
    SLOT_AT   0260, .L_op_equal_number      /* OP_EQUAL_NUMBER */
    SLOT_AT   0261, .L_op_lessp             /* OP_LESSP */
    SLOT_AT   0262, .L_op_greaterp          /* OP_GREATERP */
    SLOT_AT   0263, .L_op_eql               /* OP_EQL */
    SLOT_AT   0264, .L_op_equal_number_no_pop /* OP_EQUAL_NUMBER_NO_POP */
    SLOT_AT   0265, .L_op_lessp_no_pop      /* OP_LESSP_NO_POP */
    SLOT_AT   0266, .L_op_greaterp_no_pop   /* OP_GREATERP_NO_POP */
    SLOT_AT   0267, .L_op_eql_no_pop        /* OP_EQL_NO_POP */
    SLOT_AT   0270, .L_op_eq                /* OP_EQ */
    FILL_SLOW 0271, 0273
    SLOT_AT   0273, .L_op_logtest           /* OP_LOGTEST */
    SLOT_AT   0274, .L_op_eq_no_pop         /* OP_EQ_NO_POP */
    FILL_SLOW 0275, 0277
    SLOT_AT   0277, .L_op_logtest_no_pop    /* OP_LOGTEST_NO_POP */
    /* 0300..0377 */
    SLOT_AT   0300, .L_op_add               /* OP_ADD */
    SLOT_AT   0301, .L_op_sub               /* OP_SUB */
    SLOT_AT   0302, .L_op_32bit_plus        /* OP_32_BIT_PLUS */
    SLOT_AT   0303, .L_op_32bit_diff        /* OP_32_BIT_DIFFERENCE */
    FILL_SLOW 0304, 0310
    SLOT_AT   0310, .L_op_aset_1            /* OP_ASET_1 */
    FILL_SLOW 0311, 0312
    SLOT_AT   0312, .L_op_aref_1            /* OP_AREF_1 */
    FILL_SLOW 0313, 0327
    SLOT_AT   0327, .L_op_set_tag           /* OP_SET_TAG */
    FILL_SLOW 0330, 0340
    SLOT_AT   0340, .L_op_pop               /* OP_POP */
    SLOT_AT   0341, .L_op_movem             /* OP_MOVEM */
    FILL_SLOW 0342, 0350
    SLOT_AT   0350, .L_op_fast_aref_1       /* OP_FAST_AREF_1 */
    FILL_SLOW 0351, 0370
    SLOT_AT   0370, .L_op_dpb               /* OP_DPB */
    FILL_SLOW 0371, 0372
    SLOT_AT   0372, .L_op_p_dpb             /* OP_P_DPB */
    FILL_SLOW 0373, 0375
    SLOT_AT   0375, .L_op_loop_inc_tos_lt   /* OP_LOOP_INCREMENT_TOS_LESS_THAN */
    FILL_SLOW 0376, 0400
    /* 256..511: Fullword handlers, traps, boundary sentinel & Wave 3.2 specialized handlers */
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
    FILL_SLOW (ASM_HANDLER_PAGE_EXIT + 1), ASM_HANDLER_PUSH_FP
    SLOT_AT   ASM_HANDLER_PUSH_FP,     .L_op_push_fp
    SLOT_AT   ASM_HANDLER_PUSH_LP,     .L_op_push_lp
    SLOT_AT   ASM_HANDLER_PUSH_SP_IDX, .L_op_push_sp_idx
    SLOT_AT   ASM_HANDLER_PUSH_IMM,    .L_op_push_imm
    SLOT_AT   ASM_HANDLER_PUSH_SP_POP, .L_op_push_sp_pop_spec
    SLOT_AT   ASM_HANDLER_POP_FP,      .L_op_pop_fp
    SLOT_AT   ASM_HANDLER_POP_LP,      .L_op_pop_lp
    SLOT_AT   ASM_HANDLER_POP_SP_IDX,  .L_op_pop_sp_idx
    SLOT_AT   ASM_HANDLER_MOVEM_FP,    .L_op_movem_fp
    SLOT_AT   ASM_HANDLER_MOVEM_LP,    .L_op_movem_lp
    SLOT_AT   ASM_HANDLER_MOVEM_SP_IDX, .L_op_movem_sp_idx
    SLOT_AT   ASM_HANDLER_SUPER_PUSH_FP_PUSH_FP,      .L_super_push_fp_push_fp
    SLOT_AT   ASM_HANDLER_SUPER_PUSH_FP_LDB,          .L_super_push_fp_ldb
    SLOT_AT   ASM_HANDLER_SUPER_PUSH_FP_PTR_PLUS,     .L_super_push_fp_ptr_plus
    SLOT_AT   ASM_HANDLER_SUPER_PUSH_FP_TYPE_MEMBER,  .L_super_push_fp_type_member
    SLOT_AT   ASM_HANDLER_SUPER_PUSH_FP_BR_FALSE,     .L_super_push_fp_br_false
    SLOT_AT   ASM_HANDLER_SUPER_PUSH_FP_SET_TAG,      .L_super_push_fp_set_tag
    SLOT_AT   ASM_HANDLER_SUPER_TYPE_MEMBER_BR_FALSE, .L_super_type_member_br_false
    SLOT_AT   ASM_HANDLER_SUPER_EQ_BR_FALSE,          .L_super_eq_br_false
    SLOT_AT   ASM_HANDLER_SUPER_LESSP_BR_FALSE,       .L_super_lessp_br_false
    SLOT_AT   ASM_HANDLER_SUPER_LESSP_BR_TRUE,        .L_super_lessp_br_true
    SLOT_AT   ASM_HANDLER_SUPER_EQ_NP_BR_TRUE_XPOP,   .L_super_eq_np_br_true_xpop
    SLOT_AT   ASM_HANDLER_SUPER_ZEROP_BR_FALSE,       .L_super_zerop_br_false
    SLOT_AT   ASM_HANDLER_SUPER_BLOCK1_WRITE_PAIR,    .L_super_block1_write_pair
    FILL_SLOW (ASM_HANDLER_SUPER_END + 1), ASM_HANDLER_TABLE_SIZE

    .if (. - .L_disp_tbl) != (ASM_HANDLER_TABLE_SIZE * 4)
        .error "Jump table total size mismatch"
    .endif

#endif /* __x86_64__ && !IVORY_FORCE_PORTABLE */

ABI_GNU_STACK
