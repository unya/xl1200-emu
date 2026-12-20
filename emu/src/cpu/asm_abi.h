/*
 * SPDX-License-Identifier: MIT
 *
 * asm_abi.h — Cross-OS x86-64 Assembly ABI Shim (System V AMD64 & Windows x64)
 *
 * Isolates calling convention, stack frame, unwind directives (.seh_* vs .cfi_*),
 * symbol visibility (.hidden on ELF), read-only section naming (.rdata vs .rodata),
 * and non-executable stack annotation (.note.GNU-stack) so cpu_zen4_loop.S shares
 * a single identical hot-loop body across Linux and Windows x64.
 */

#ifndef IVORY_ASM_ABI_H
#define IVORY_ASM_ABI_H

/*
 * Stack frame layout inside ivory_cpu_run_zen4_asm (56 bytes allocated):
 *   0(%rsp)..31(%rsp) : 32-byte Win64 caller shadow space (reserved on both OSes)
 *   32(%rsp)          : saved IvoryAsmLoopCtx *ctx
 *   40(%rsp)          : current rem_budget
 *   48(%rsp)          : cached slots_base (DPAGE_SLOTS(dpage))
 *
 * Alignment check:
 *   Entry %rsp == 8 (mod 16).
 *   SysV pushes 6 regs (48B) + subq $56 => total 104B => %rsp == 0 (mod 16).
 *   Win64 pushes 8 regs (64B) + subq $56 => total 120B => %rsp == 0 (mod 16).
 */
#define ASM_FRAME_ALLOC 56
#define ASM_STK_CTX     32(%rsp)
#define ASM_STK_BUDGET  40(%rsp)
#define ASM_STK_SLOTS   48(%rsp)

#if defined(_WIN64) || defined(__WIN64__) || defined(_WIN32)

#define ABI_ARG0        %rcx
#define ABI_ARG1_32     %edx
#define ABI_RODATA_SEC  .section .rdata,"dr"
#define ABI_GNU_STACK   /* PE/COFF uses NXCOMPAT flag instead of .note.GNU-stack */

.macro ABI_FUNC_BEGIN name
    .text
    .p2align 4
    .globl \name
    .def \name; .scl 2; .type 32; .endef
\name:
    .seh_proc \name
    pushq %rbx
    .seh_pushreg %rbx
    pushq %rbp
    .seh_pushreg %rbp
    pushq %r12
    .seh_pushreg %r12
    pushq %r13
    .seh_pushreg %r13
    pushq %r14
    .seh_pushreg %r14
    pushq %r15
    .seh_pushreg %r15
    pushq %rdi
    .seh_pushreg %rdi
    pushq %rsi
    .seh_pushreg %rsi
    subq  $ASM_FRAME_ALLOC, %rsp
    .seh_stackalloc ASM_FRAME_ALLOC
    .seh_endprologue
.endm

.macro ABI_FUNC_EPILOGUE_RET
    addq  $ASM_FRAME_ALLOC, %rsp
    popq  %rsi
    popq  %rdi
    popq  %r15
    popq  %r14
    popq  %r13
    popq  %r12
    popq  %rbp
    popq  %rbx
    ret
.endm

.macro ABI_FUNC_END name
    .seh_endproc
.endm

#else /* System V AMD64 (ELF: Linux, BSD) */

#define ABI_ARG0        %rdi
#define ABI_ARG1_32     %esi
#define ABI_RODATA_SEC  .section .rodata
#define ABI_GNU_STACK   .section .note.GNU-stack,"",@progbits

.macro ABI_FUNC_BEGIN name
    .text
    .p2align 4
    .globl \name
    .hidden \name
    .type \name, @function
\name:
    .cfi_startproc
    pushq %rbx
    .cfi_adjust_cfa_offset 8
    .cfi_rel_offset %rbx, 0
    pushq %rbp
    .cfi_adjust_cfa_offset 8
    .cfi_rel_offset %rbp, 0
    pushq %r12
    .cfi_adjust_cfa_offset 8
    .cfi_rel_offset %r12, 0
    pushq %r13
    .cfi_adjust_cfa_offset 8
    .cfi_rel_offset %r13, 0
    pushq %r14
    .cfi_adjust_cfa_offset 8
    .cfi_rel_offset %r14, 0
    pushq %r15
    .cfi_adjust_cfa_offset 8
    .cfi_rel_offset %r15, 0
    subq  $ASM_FRAME_ALLOC, %rsp
    .cfi_adjust_cfa_offset ASM_FRAME_ALLOC
.endm

.macro ABI_FUNC_EPILOGUE_RET
    addq  $ASM_FRAME_ALLOC, %rsp
    popq  %r15
    popq  %r14
    popq  %r13
    popq  %r12
    popq  %rbp
    popq  %rbx
    ret
.endm

.macro ABI_FUNC_END name
    .cfi_endproc
    .size \name, .-\name
.endm

#endif /* _WIN64 */

#endif /* IVORY_ASM_ABI_H */
