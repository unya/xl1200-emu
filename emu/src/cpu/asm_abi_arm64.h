/*
 * SPDX-License-Identifier: MIT
 *
 * asm_abi_arm64.h — Cross-OS AArch64 (ARMv8.0-A) Assembly ABI Shim
 *                   (ELF: ARM64 Linux / Android, Mach-O: Apple Silicon)
 *
 * Isolates symbol naming (_name on Mach-O vs name on ELF), visibility
 * (.private_extern vs .hidden), DWARF unwind directives (.cfi_*), read-only
 * section naming (__TEXT,__const vs .rodata), PC-relative local address
 * loading (@PAGE/@PAGEOFF vs :lo12:), and non-executable stack annotation
 * (.note.GNU-stack on ELF) so cpu_arm64_loop.S and ft_asq_arm64.S share a
 * single portable ARMv8.0-A body across Linux, Android, and Apple Silicon.
 *
 * CRITICAL PLATFORM INVARIANT (AAPCS64 / Apple Silicon / Android):
 *   Register x18 (w18) is the platform register, reserved by macOS/iOS and
 *   Android (shadow call stack / TLS). Assembly files including this header
 *   MUST NEVER read, write, or clobber x18/w18 under any circumstances.
 *
 * Baseline ISA invariant:
 *   Target generic ARMv8.0-A + AdvSIMD (NEON) only. Do NOT emit mandatory
 *   ARMv8.1+ (LSE atomics), ARMv8.2+, or SVE/SVE2 instructions.
 */

#ifndef IVORY_ASM_ABI_ARM64_H
#define IVORY_ASM_ABI_ARM64_H

#if defined(__APPLE__)

/* Mach-O (Apple Silicon macOS / iOS): C symbols carry a leading underscore */
#define ARM64_SYM(name)  _##name
#define ARM64_RODATA_SEC .section __TEXT,__const
#define ARM64_GNU_STACK  /* Mach-O stack is non-executable by default */

#if defined(__ASSEMBLER__)

.macro ARM64_FUNC_BEGIN name
    .text
    .p2align 4
    .globl _\name
    .private_extern _\name
_\name:
    .cfi_startproc
.endm

.macro ARM64_FUNC_END name
    .cfi_endproc
.endm

/* Load address of a local/static symbol in __TEXT,__const or __TEXT,__text */
.macro ARM64_LOAD_LOCAL reg, sym
    adrp \reg, \sym@PAGE
    add  \reg, \reg, \sym@PAGEOFF
.endm

#endif /* __ASSEMBLER__ */

#else /* ELF (ARM64 Linux, Android, BSD) */

#define ARM64_SYM(name)  name
#define ARM64_RODATA_SEC .section .rodata
#define ARM64_GNU_STACK  .section .note.GNU-stack,"",@progbits

#if defined(__ASSEMBLER__)

.macro ARM64_FUNC_BEGIN name
    .text
    .p2align 4
    .globl \name
    .hidden \name
    .type \name, @function
\name:
    .cfi_startproc
.endm

.macro ARM64_FUNC_END name
    .cfi_endproc
    .size \name, .-\name
.endm

/* Load address of a local/static symbol in .rodata or .text (100% PIC) */
.macro ARM64_LOAD_LOCAL reg, sym
    adrp \reg, \sym
    add  \reg, \reg, :lo12:\sym
.endm

#endif /* __ASSEMBLER__ */

#endif /* __APPLE__ */

#if defined(__ASSEMBLER__)

/*
 * Optional convenience macros for saving/restoring all AAPCS64 callee-saved
 * GPRs (x29, x30, x19..x28 = 96 bytes) plus extra_bytes (must be 16B-aligned)
 * of local stack frame above the saved registers:
 *   [sp + 0]                             : x29 (fp), x30 (lr) (AAPCS64 frame record)
 *   [sp + 16 .. sp + 95]                 : x19..x28
 *   [sp + 96 .. sp + 96 + extra_bytes-1] : caller's local frame
 *
 * NOTE: x18 is strictly untouched.
 */
.macro ARM64_PROLOGUE_GPRS extra_bytes=0
    stp     x29, x30, [sp, #-(96 + (\extra_bytes))]!
    .cfi_def_cfa_offset (96 + (\extra_bytes))
    .cfi_offset x29, -(96 + (\extra_bytes))
    .cfi_offset x30, -(88 + (\extra_bytes))
    mov     x29, sp
    stp     x19, x20, [sp, #16]
    .cfi_offset x19, -(80 + (\extra_bytes))
    .cfi_offset x20, -(72 + (\extra_bytes))
    stp     x21, x22, [sp, #32]
    .cfi_offset x21, -(64 + (\extra_bytes))
    .cfi_offset x22, -(56 + (\extra_bytes))
    stp     x23, x24, [sp, #48]
    .cfi_offset x23, -(48 + (\extra_bytes))
    .cfi_offset x24, -(40 + (\extra_bytes))
    stp     x25, x26, [sp, #64]
    .cfi_offset x25, -(32 + (\extra_bytes))
    .cfi_offset x26, -(24 + (\extra_bytes))
    stp     x27, x28, [sp, #80]
    .cfi_offset x27, -(16 + (\extra_bytes))
    .cfi_offset x28, -(8 + (\extra_bytes))
.endm

.macro ARM64_EPILOGUE_GPRS_RET extra_bytes=0
    ldp     x27, x28, [sp, #80]
    ldp     x25, x26, [sp, #64]
    ldp     x23, x24, [sp, #48]
    ldp     x21, x22, [sp, #32]
    ldp     x19, x20, [sp, #16]
    ldp     x29, x30, [sp], #(96 + (\extra_bytes))
    ret
.endm

#endif /* __ASSEMBLER__ */

#endif /* IVORY_ASM_ABI_ARM64_H */
