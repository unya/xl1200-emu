/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_hw.h — Symbolics Ivory Processor & Merlin-II Hardware Reference Header
 *
 * From-scratch C99/C11 architectural definitions for the Symbolics Ivory VLSI
 * processor (Revisions 1–4) and the Merlin-II hardware platform in its two
 * VMEbus configurations:
 *   - Symbolics XL1200 / XL1201 Standalone VMEbus Workstation
 *   - Symbolics UX1200S Sun-3 / Sun-4 VMEbus Embedded Coprocessor
 *
 * Ground-truth sources:
 *   - genera-original/sys.sct/i-sys/{sysdef.lisp,sysdf1.lisp,opdef.lisp}
 *   - genera-original/sys.sct/i-sys/{io-register-definitions.lisp,vme-defs.lisp}
 *   - genera-original/sys.sct/i-sys/{configuration.lisp,interrupts.lisp,i-clocks.lisp}
 *   - genera-original/sys.sct/i-compiler/{i-instruction-set.lisp,i-sysdef-support.lisp}
 *   - genera-original/sys.sct/storage/{i-storage-defs.lisp,merlin-esdi-disk-driver.lisp}
 *   - genera-original/sys.sct/network/82586-ethernet-driver.lisp
 *   - genera-original/sun/sun-ux-support/src/{life.h,embed.h}
 *   - I_Machine/I-Machine_Architecture_Specification.pdf
 *
 * Note on 64-bit host portability (LP64 vs ILP32):
 *   Original SunOS 4.x life-support headers used `long` / `u_long` assuming
 *   32-bit ILP32 words. All shared-memory and hardware register structures in
 *   this header use explicit fixed-width C99 types (`int32_t`, `uint32_t`,
 *   `uint64_t`) so structure sizes and bitfield offsets match the exact
 *   hardware 32-bit/40-bit word layout on modern 64-bit compilers.
 */

#ifndef IVORY_HW_H
#define IVORY_HW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__)
_Static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__,
               "Ivory emulator requires a little-endian host");
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================== *
 * 1. IVORY 40-BIT WORD ("LISP WORD") & BITFIELD DEFINITIONS                  *
 *    Source: genera-original/sys.sct/i-sys/sysdef.lisp:120-746               *
 * ========================================================================== */

#define IVORY_WORD_BITS          40U
#define IVORY_POINTER_BITS       32U
#define IVORY_DATA_TYPE_BITS     6U
#define IVORY_CDR_CODE_BITS      2U
#define IVORY_TAG_BITS           8U
#define IVORY_HALFWORD_BITS      18U

#define IVORY_WORD_MASK          UINT64_C(0x000000FFFFFFFFFF)
#define IVORY_POINTER_MASK       UINT64_C(0x00000000FFFFFFFF)
#define IVORY_DATA_TYPE_SHIFT    32U
#define IVORY_DATA_TYPE_MASK     UINT64_C(0x3F)
#define IVORY_CDR_CODE_SHIFT     38U
#define IVORY_CDR_CODE_MASK      UINT64_C(0x03)
#define IVORY_TAG_SHIFT          32U
#define IVORY_TAG_MASK           UINT64_C(0xFF)
#define IVORY_HALFWORD_MASK      UINT32_C(0x0003FFFF)

/*
 * Emulator macroinstruction-to-microsecond pacing constant.
 * Authentic Merlin-II XL1200 hardware uses a 61.5 MHz Valpey-Fisher VF155
 * oscillator (~30.75 MHz /2 processor clock, ~7.4 MIPS on (fib 30)) plus a
 * 1 MHz timer reference. One virtual microsecond advances every
 * IVORY_INSTRS_PER_US instructions, so Genera's 2.5 ms periodic timer
 * (*TIMER-PERIOD* = 25000 ticks at 10 MHz) fires every 10,000 instructions.
 */
#define IVORY_INSTRS_PER_US      4U

/*
 * CDR Codes (*CDR-CODES*, sysdef.lisp:496-500)
 * Stored in bits <39:38> (%%Q-CDR-CODE = (byte 2 38.)).
 */
typedef enum IvoryCdrCode {
    IVORY_CDR_NEXT   = 0, /* CDR is in the next consecutive memory address (PC+1)  */
    IVORY_CDR_NIL    = 1, /* CDR is NIL (in code: SEQUENCING-FENCE / trailer)      */
    IVORY_CDR_NORMAL = 2, /* Two-word cons cell: CDR is in following cell (PC-1)   */
    IVORY_CDR_JUMP   = 3  /* Illegal in lists; in code: single Even/fullword instr */
} IvoryCdrCode;

/*
 * Instruction Stream Sequence Codes (*INSTRUCTION-SEQUENCE-CODES*, sysdef.lisp:740-746)
 * Overlaps %%Q-CDR-CODE (<39:38>) on instruction words.
 */
typedef enum IvoryInstructionSequenceCode {
    IVORY_SEQ_PC_PLUS_1          = 0, /* Advance normally (Even -> Odd -> next word) */
    IVORY_SEQ_FENCE              = 1, /* Non-executable function trailer / debug info */
    IVORY_SEQ_PC_MINUS_1         = 2, /* Decrement PC sequence                        */
    IVORY_SEQ_PC_EVEN_2_ODD_3    = 3  /* CDR-JUMP: Even/fullword advances to PC+1 Even*/
} IvoryInstructionSequenceCode;

/*
 * Header-P Types (*HEADER-P-TYPES*, sysdef.lisp:502-505)
 * Overlaps bits <39:38> (%%HEADER-TYPE-FIELD) when DTP is DTP-HEADER-P (#o02).
 */
typedef enum IvoryHeaderPType {
    IVORY_HEADER_P_SYMBOL   = 0, /* %HEADER-TYPE-SYMBOL   */
    IVORY_HEADER_P_INSTANCE = 1, /* %HEADER-TYPE-INSTANCE */
    IVORY_HEADER_P_LEADER   = 2, /* %HEADER-TYPE-LEADER   */
    IVORY_HEADER_P_SPARE    = 3
} IvoryHeaderPType;

/*
 * Header-I Types (*HEADER-I-TYPES*, sysdef.lisp:507-511)
 * Overlaps bits <39:38> (%%HEADER-TYPE-FIELD) when DTP is DTP-HEADER-I (#o03).
 */
typedef enum IvoryHeaderIType {
    IVORY_HEADER_I_COMPILED_FUNCTION = 0, /* %HEADER-TYPE-COMPILED-FUNCTION        */
    IVORY_HEADER_I_ARRAY             = 1, /* %HEADER-TYPE-ARRAY                    */
    IVORY_HEADER_I_NUMBER            = 2, /* %HEADER-TYPE-NUMBER (subtype <31:28>) */
    IVORY_HEADER_I_NAMED_STRUCTURE   = 3  /* %HEADER-TYPE-NAMED-STRUCTURE (Rev 0)  */
} IvoryHeaderIType;

#define IVORY_HEADER_SUBTYPE_BIGNUM  0U   /* %%HEADER-SUBTYPE-FIELD = (byte 4 28.) */

/*
 * Ivory 6-Bit Data Types (*DATA-TYPES*, sysdef.lisp:153-215)
 * Stored in bits <37:32> (%%Q-DATA-TYPE = (byte 6 32.)).
 * All values in octal (#o00 .. #o77).
 */
typedef enum IvoryDataType {
    /* 000..007: Unbound, Headers, and Forwarding (Invisible) Pointers */
    DTP_NULL                          = 000, /* #o00 Unbound / uninitialized cell      */
    DTP_MONITOR_FORWARD               = 001, /* #o01 Monitor trap forwarding pointer   */
    DTP_HEADER_P                      = 002, /* #o02 Pointer-bearing structure header  */
    DTP_HEADER_I                      = 003, /* #o03 Immediate structure header        */
    DTP_EXTERNAL_VALUE_CELL_POINTER   = 004, /* #o04 Invisible value-cell pointer      */
    DTP_ONE_Q_FORWARD                 = 005, /* #o05 Invisible single-word forward     */
    DTP_HEADER_FORWARD                = 006, /* #o06 Invisible header forward          */
    DTP_ELEMENT_FORWARD               = 007, /* #o07 Invisible element forward         */

    /* 010..017: Numeric Data Types */
    DTP_FIXNUM                        = 010, /* #o10 32-bit two's complement integer   */
    DTP_SMALL_RATIO                   = 011, /* #o11 16-bit num / 16-bit denom ratio   */
    DTP_SINGLE_FLOAT                  = 012, /* #o12 32-bit IEEE-754 single float      */
    DTP_DOUBLE_FLOAT                  = 013, /* #o13 Pointer to 2-word IEEE double     */
    DTP_BIGNUM                        = 014, /* #o14 Pointer to bignum structure       */
    DTP_BIG_RATIO                     = 015, /* #o15 Pointer to 2-word general ratio   */
    DTP_COMPLEX                       = 016, /* #o16 Pointer to 2-word complex number  */
    DTP_SPARE_NUMBER                  = 017, /* #o17 Spare numeric (traps to software) */

    /* 020..023: Instance Data Types */
    DTP_INSTANCE                      = 020, /* #o20 Standard CLOS/Flavors instance    */
    DTP_LIST_INSTANCE                 = 021, /* #o21 Instance masquerading as list     */
    DTP_ARRAY_INSTANCE                = 022, /* #o22 Instance masquerading as array    */
    DTP_STRING_INSTANCE               = 023, /* #o23 Instance masquerading as string   */

    /* 024..037: Primary Lisp Pointer Data Types */
    DTP_NIL                           = 024, /* #o24 Distinguished symbol NIL          */
    DTP_LIST                          = 025, /* #o25 Cons / CDR-coded list pointer     */
    DTP_ARRAY                         = 026, /* #o26 Array pointer                     */
    DTP_STRING                        = 027, /* #o27 String array pointer              */
    DTP_SYMBOL                        = 030, /* #o30 5-word symbol header pointer      */
    DTP_LOCATIVE                      = 031, /* #o31 Unchecked memory cell pointer     */
    DTP_LEXICAL_CLOSURE               = 032, /* #o32 2-word [env, function] closure    */
    DTP_DYNAMIC_CLOSURE               = 033, /* #o33 Dynamic closure pointer           */
    DTP_COMPILED_FUNCTION             = 034, /* #o34 Compiled function entry pointer   */
    DTP_GENERIC_FUNCTION              = 035, /* #o35 Generic function pointer          */
    DTP_SPARE_POINTER_1               = 036, /* #o36 Spare pointer 1                   */
    DTP_SPARE_POINTER_2               = 037, /* #o37 Spare pointer 2                   */

    /* 040..047: System, Immediate, and PC Data Types */
    DTP_PHYSICAL_ADDRESS              = 040, /* #o40 Unmapped 32-bit physical address  */
    DTP_SPARE_IMMEDIATE_1             = 041, /* #o41 Spare immediate 1                 */
    DTP_BOUND_LOCATION                = 042, /* #o42 Binding stack cell marker         */
    DTP_CHARACTER                     = 043, /* #o43 Immediate character object        */
    DTP_LOGIC_VARIABLE                = 044, /* #o44 Unbound logic variable cell       */
    DTP_GC_FORWARD                    = 045, /* #o45 Oldspace evacuated heart marker   */
    DTP_EVEN_PC                       = 046, /* #o46 Return PC at Even halfword (0)    */
    DTP_ODD_PC                        = 047, /* #o47 Return PC at Odd halfword (1)     */

    /* 050..057: Fullword Call Starter Instructions */
    DTP_CALL_COMPILED_EVEN            = 050, /* #o50 StartCall to Even PC target       */
    DTP_CALL_COMPILED_ODD             = 051, /* #o51 StartCall to Odd PC target        */
    DTP_CALL_INDIRECT                 = 052, /* #o52 StartCall indirect via memory     */
    DTP_CALL_GENERIC                  = 053, /* #o53 StartCall generic function        */
    DTP_CALL_COMPILED_EVEN_PREFETCH   = 054, /* #o54 StartCall Even + prefetch         */
    DTP_CALL_COMPILED_ODD_PREFETCH    = 055, /* #o55 StartCall Odd + prefetch          */
    DTP_CALL_INDIRECT_PREFETCH        = 056, /* #o56 StartCall Indirect + prefetch     */
    DTP_CALL_GENERIC_PREFETCH         = 057, /* #o57 StartCall Generic + prefetch      */

    /* 060..077: Packed Halfword Instructions (bits <35:32> belong to Odd instr) */
    DTP_PACKED_INSTRUCTION_60         = 060,
    DTP_PACKED_INSTRUCTION_61         = 061,
    DTP_PACKED_INSTRUCTION_62         = 062,
    DTP_PACKED_INSTRUCTION_63         = 063,
    DTP_PACKED_INSTRUCTION_64         = 064,
    DTP_PACKED_INSTRUCTION_65         = 065,
    DTP_PACKED_INSTRUCTION_66         = 066,
    DTP_PACKED_INSTRUCTION_67         = 067,
    DTP_PACKED_INSTRUCTION_70         = 070,
    DTP_PACKED_INSTRUCTION_71         = 071,
    DTP_PACKED_INSTRUCTION_72         = 072,
    DTP_PACKED_INSTRUCTION_73         = 073,
    DTP_PACKED_INSTRUCTION_74         = 074,
    DTP_PACKED_INSTRUCTION_75         = 075,
    DTP_PACKED_INSTRUCTION_76         = 076,
    DTP_PACKED_INSTRUCTION_77         = 077
} IvoryDataType;

/*
 * Array Element Types & Array Type Codes (sysdef.lisp:512-660)
 */
typedef enum IvoryArrayElementType {
    IVORY_ARRAY_ELT_FIXNUM    = 0,
    IVORY_ARRAY_ELT_CHARACTER = 1,
    IVORY_ARRAY_ELT_BOOLEAN   = 2,
    IVORY_ARRAY_ELT_OBJECT    = 3
} IvoryArrayElementType;

typedef enum IvoryArrayTypeCode {
    ART_FIXNUM     = 000, /* 32-bit fixnums, 1 per word      */
    ART_16B        = 002, /* 16-bit unsigned, 2 per word     */
    ART_8B         = 004, /* 8-bit unsigned, 4 per word      */
    ART_4B         = 006, /* 4-bit unsigned, 8 per word      */
    ART_2B         = 010, /* 2-bit unsigned, 16 per word     */
    ART_1B         = 012, /* 1-bit unsigned, 32 per word     */
    ART_FAT_STRING = 020, /* 16-bit characters, 2 per word   */
    ART_STRING     = 024, /* 8-bit ASCII chars, 4 per word   */
    ART_BOOLEAN    = 052, /* 1-bit booleans, 32 per word     */
    ART_Q          = 060, /* 40-bit tagged words, 1 per word */
    ART_Q_LIST     = 061  /* 40-bit CDR-coded list array     */
} IvoryArrayTypeCode;

/*
 * Union representing any raw 40-bit Ivory "Lisp Word" (`IvoryWord` / `LispWord`).
 *
 * Host representation occupies 64 bits (`uint64_t`), with active hardware bits
 * in `<39:0>` and bits `<63:40>` zeroed. Assumes a little-endian host compiler
 * (x86_64 / AArch64) for bitfield ordering.
 */
typedef union IvoryWord {
    uint64_t raw;      /* Full 64-bit container; valid Ivory word in bits <39:0> */
    uint8_t  bytes[8]; /* Raw byte access (bytes[0..3]=pointer, bytes[4]=tag)    */

    /* Standard 40-bit Tagged Q Word (sysdef.lisp:120-137) */
    struct {
        uint64_t pointer   : 32; /* <31:0>  %%Q-POINTER / address / immediate    */
        uint64_t data_type : 6;  /* <37:32> %%Q-DATA-TYPE (IvoryDataType)        */
        uint64_t cdr_code  : 2;  /* <39:38> %%Q-CDR-CODE (IvoryCdrCode)          */
        uint64_t _pad      : 24; /* <63:40> Reserved zero on 64-bit host         */
    } q;

    /* Combined 8-bit Tag + 32-bit Unsigned Pointer view */
    struct {
        uint32_t u32;            /* <31:0>  32-bit unsigned payload              */
        uint8_t  tag;            /* <39:32> %%Q-TAG (<5:0>=DTP, <7:6>=CDR)       */
        uint8_t  _pad[3];
    } tagged_u32;

    /* Signed 32-bit Fixnum view (DTP_FIXNUM = #o10) */
    struct {
        int32_t  value;          /* <31:0>  %%Q-FIXNUM signed two's complement   */
        uint8_t  tag;            /* <39:32> %%Q-TAG                              */
        uint8_t  _pad[3];
    } fixnum;

    /* Single-Precision IEEE-754 Float view (DTP_SINGLE_FLOAT = #o12) */
    struct {
        float    value;          /* <31:0>  %%Q-FLONUM IEEE-754 single float     */
        uint8_t  tag;            /* <39:32> %%Q-TAG                              */
        uint8_t  _pad[3];
    } single_float;

    /* Small Ratio view (DTP_SMALL_RATIO = #o11, sysdef.lisp:770-772) */
    struct {
        uint16_t denominator;    /* <15:0>  %%SMALL-RATIO-DENOMINATOR            */
        int16_t  numerator;      /* <31:16> %%SMALL-RATIO-NUMERATOR              */
        uint8_t  tag;            /* <39:32> %%Q-TAG                              */
        uint8_t  _pad[3];
    } small_ratio;

    /* Immediate Character view (DTP_CHARACTER = #o43, sysdef.lisp:690-698) */
    struct {
        uint64_t subindex  : 8;  /* <7:0>   %%CHAR-SUBINDEX                      */
        uint64_t char_set  : 8;  /* <15:8>  %%CHAR-CHAR-SET                      */
        uint64_t style     : 12; /* <27:16> %%CHAR-STYLE (face/family/size)      */
        uint64_t bits      : 4;  /* <31:28> %%CHAR-BITS (control/meta/super/hyp) */
        uint64_t data_type : 6;  /* <37:32> DTP_CHARACTER (#o43)                 */
        uint64_t cdr_code  : 2;  /* <39:38> CDR code                             */
        uint64_t _pad      : 24;
    } character;

    /* Packed Instruction Pair view (DTP_PACKED_INSTRUCTION_60..77) */
    struct {
        uint64_t even_instr : 18; /* <17:0>  Even phase 18-bit instruction       */
        uint64_t odd_instr  : 18; /* <35:18> Odd phase 18-bit instruction        */
        uint64_t top_bits   : 2;  /* <37:36> Always 0b11 for tags #o60..#o77     */
        uint64_t seq_code   : 2;  /* <39:38> IvoryInstructionSequenceCode        */
        uint64_t _pad       : 24;
    } packed_instr;

    /* Short Array Header / Fast Array Register Prefix (sysdef.lisp:512-555) */
    struct {
        uint64_t short_length    : 15; /* <14:0>  ARRAY-SHORT-LENGTH-FIELD       */
        uint64_t leader_length   : 8;  /* <22:15> ARRAY-LEADER-LENGTH-FIELD      */
        uint64_t long_prefix_bit : 1;  /* <23>    ARRAY-LONG-PREFIX-BIT (0)      */
        uint64_t spare_1         : 1;  /* <24>    ARRAY-SPARE-1                  */
        uint64_t named_struct    : 1;  /* <25>    ARRAY-NAMED-STRUCTURE-BIT      */
        uint64_t list_bit        : 1;  /* <26>    ARRAY-LIST-BIT                 */
        uint64_t byte_packing    : 3;  /* <29:27> ARRAY-BYTE-PACKING (0..5)      */
        uint64_t element_type    : 2;  /* <31:30> ARRAY-ELEMENT-TYPE-FIELD       */
        uint64_t data_type       : 6;  /* <37:32> DTP_HEADER_I (#o03) or DTP_ARRAY*/
        uint64_t header_type     : 2;  /* <39:38> IVORY_HEADER_I_ARRAY (1)       */
        uint64_t _pad            : 24;
    } array_header;

    /* Long Array Header (when long_prefix_bit == 1, sysdef.lisp:526-532) */
    struct {
        uint64_t dimensions      : 3;  /* <2:0>   ARRAY-LONG-DIMENSIONS-FIELD    */
        uint64_t long_spare      : 10; /* <12:3>  ARRAY-LONG-SPARE               */
        uint64_t discontiguous   : 1;  /* <13>    ARRAY-DISCONTIGUOUS-BIT        */
        uint64_t displaced       : 1;  /* <14>    ARRAY-DISPLACED-BIT            */
        uint64_t leader_length   : 8;  /* <22:15> ARRAY-LEADER-LENGTH-FIELD      */
        uint64_t long_prefix_bit : 1;  /* <23>    ARRAY-LONG-PREFIX-BIT (1)      */
        uint64_t spare_1         : 1;  /* <24>    ARRAY-SPARE-1                  */
        uint64_t named_struct    : 1;  /* <25>    ARRAY-NAMED-STRUCTURE-BIT      */
        uint64_t list_bit        : 1;  /* <26>    ARRAY-LIST-BIT                 */
        uint64_t byte_packing    : 3;  /* <29:27> ARRAY-BYTE-PACKING (0..5)      */
        uint64_t element_type    : 2;  /* <31:30> ARRAY-ELEMENT-TYPE-FIELD       */
        uint64_t data_type       : 6;  /* <37:32> DTP_HEADER_I (#o03)            */
        uint64_t header_type     : 2;  /* <39:38> IVORY_HEADER_I_ARRAY (1)       */
        uint64_t _pad            : 24;
    } long_array_header;

    /* Bignum Header (DTP_HEADER_I, header_type=2, subtype=0, sysdef.lisp:765-769) */
    struct {
        uint64_t length          : 27; /* <26:0>  %%BIGNUM-LENGTH (32-bit words) */
        uint64_t sign            : 1;  /* <27>    %%BIGNUM-SIGN (0=pos, 1=neg)   */
        uint64_t subtype         : 4;  /* <31:28> %%HEADER-SUBTYPE-FIELD (0)     */
        uint64_t data_type       : 6;  /* <37:32> DTP_HEADER_I (#o03)            */
        uint64_t header_type     : 2;  /* <39:38> IVORY_HEADER_I_NUMBER (2)      */
        uint64_t _pad            : 24;
    } bignum_header;

    /* Compiled Function Header (DTP_HEADER_I, header_type=0, sysdef.lisp:705-709) */
    struct {
        uint64_t total_size      : 18; /* <17:0>  CCA-TOTAL-SIZE                 */
        uint64_t suffix_size     : 14; /* <31:18> CCA-SUFFIX-SIZE                */
        uint64_t data_type       : 6;  /* <37:32> DTP_HEADER_I (#o03)            */
        uint64_t header_type     : 2;  /* <39:38> IVORY_HEADER_I_COMPILED_FUNCTION */
        uint64_t _pad            : 24;
    } compiled_fn_header;

    /* Function Entry Instruction Word (#o176/#o177, sysdef.lisp:763-774) */
    struct {
        uint64_t min_args        : 8;  /* <7:0>   %%ENTRY-INSTRUCTION-MIN (+2)   */
        uint64_t _mode_bits      : 2;  /* <9:8>   0b11                           */
        uint64_t opcode          : 8;  /* <17:10> #o176 or #o177                 */
        uint64_t max_args        : 8;  /* <25:18> %%ENTRY-INSTRUCTION-MAX (+2)   */
        uint64_t inhibit_linked  : 1;  /* <26>    %%ENTRY-INSTRUCTION-INHIBIT-LINKED-REFERENCES */
        uint64_t internal_fn_p   : 1;  /* <27>    %%ENTRY-INSTRUCTION-INTERNAL-FUNCTION-P */
        uint64_t sw_flags        : 4;  /* <31:28> Software entry flags           */
        uint64_t odd_top_bits    : 4;  /* <35:32> Low 4 bits of packed tag       */
        uint64_t top_bits        : 2;  /* <37:36> 0b11 (packed instruction)      */
        uint64_t seq_code        : 2;  /* <39:38> IvoryInstructionSequenceCode   */
        uint64_t _pad            : 24;
    } entry_instr;
} IvoryWord;

typedef IvoryWord LispWord;

/* Inline helpers for IvoryWord manipulation */
static inline IvoryWord ivory_make_word(IvoryCdrCode cdr, IvoryDataType dtp, uint32_t pointer) {
    IvoryWord w;
    w.raw = ((uint64_t)(cdr & 0x03U) << 38) |
            ((uint64_t)(dtp & 0x3FU) << 32) |
            (uint64_t)pointer;
    return w;
}

static inline bool ivory_is_packed_instruction(IvoryWord w) {
    return (w.q.data_type & 060U) == 060U;
}

static inline bool ivory_is_call_starter(IvoryWord w) {
    return (w.q.data_type & 070U) == 050U;
}

static inline bool ivory_is_fullword_illegal(IvoryWord w) {
    uint32_t dtp = (uint32_t)w.q.data_type;
    if (dtp >= 060U) {
        return true;
    }
    switch (dtp) {
    case DTP_NULL:
    case DTP_MONITOR_FORWARD:
    case DTP_HEADER_P:
    case DTP_HEADER_I:
    case DTP_ONE_Q_FORWARD:
    case DTP_HEADER_FORWARD:
    case DTP_ELEMENT_FORWARD:
    case DTP_BOUND_LOCATION:
    case DTP_LOGIC_VARIABLE:
    case DTP_GC_FORWARD:
        return true;
    default:
        return false;
    }
}

static inline bool ivory_is_fullword_constant(IvoryWord w) {
    return w.q.data_type < 050U &&
           !ivory_is_fullword_illegal(w) &&
           w.q.data_type != DTP_EXTERNAL_VALUE_CELL_POINTER;
}

/*
 * Unpack a 5-byte physical FEP Boot PROM sequence into an IvoryWord:
 *   [Byte 0: Data<31:24>, Byte 1: Data<23:16>, Byte 2: Tag<7:0>,
 *    Byte 3: Data<15:8>,  Byte 4: Data<7:0>]
 */
static inline IvoryWord ivory_unpack_prom_5bytes(const uint8_t b[5]) {
    IvoryWord w;
    uint32_t ptr = ((uint32_t)b[0] << 24) |
                   ((uint32_t)b[1] << 16) |
                   ((uint32_t)b[3] << 8)  |
                   ((uint32_t)b[4]);
    w.raw = ((uint64_t)b[2] << 32) | (uint64_t)ptr;
    return w;
}

/* ========================================================================== *
 * 2. 18-BIT HALFWORD INSTRUCTION FORMATS & OPCODES                           *
 *    Source: genera-original/sys.sct/i-sys/{sysdef.lisp:747-760, opdef.lisp} *
 *            genera-original/sys.sct/i-compiler/i-instruction-set.lisp       *
 * ========================================================================== */

typedef enum IvoryAddressMode {
    IVORY_ADDR_FP        = 0, /* 00: Frame Pointer + unsigned 8-bit offset       */
    IVORY_ADDR_LP        = 1, /* 01: Local Pointer + unsigned 8-bit offset       */
    IVORY_ADDR_SP        = 2, /* 10: offset==0 -> SP-pop; else SP + offset - 255 */
    IVORY_ADDR_IMMEDIATE = 3  /* 11: 8-bit immediate fixnum (signed or unsigned) */
} IvoryAddressMode;

/*
 * 18-Bit Packed Instruction Halfword Union (sysdef.lisp:747-760)
 */
typedef union IvoryHalfwordInstr {
    uint32_t raw; /* Active bits in <17:0> */

    /* Format 1: Operand-from-stack / Address-operand (10-bit specifier) */
    struct {
        uint32_t offset    : 8; /* <7:0>   Unsigned offset or 8-bit immediate    */
        uint32_t mode      : 2; /* <9:8>   IvoryAddressMode (FP, LP, SP, IMM)    */
        uint32_t opcode    : 8; /* <17:10> IvoryOpcode                           */
        uint32_t _pad      : 14;
    } stack_op;

    /* Format 2: 10-bit Immediate or 10-bit Signed Branch Offset */
    struct {
        uint32_t immed10   : 10; /* <9:0>  %%INSTRUCTION-IMMEDIATE-10-BIT        */
        uint32_t opcode    : 8;  /* <17:10> IvoryOpcode                          */
        uint32_t _pad      : 14;
    } immed10_op;

    /* Format 3: Function Entry Instruction Even Halfword (#o176/#o177, sysdef.lisp:763-765) */
    struct {
        uint32_t min_args  : 8; /* <7:0>   %%ENTRY-INSTRUCTION-MIN (+2)          */
        uint32_t mode_bits : 2; /* <9:8>   0b11                                  */
        uint32_t opcode    : 8; /* <17:10> #o176 (rest accepted) or #o177        */
        uint32_t _pad      : 14;
    } entry_op;
} IvoryHalfwordInstr;

/*
 * Complete 8-Bit Ivory Opcode Enumeration (#o000 .. #o377)
 * Ground truth: genera-original/sys.sct/i-sys/opdef.lisp
 *               genera-original/sys.sct/i-compiler/i-instruction-set.lisp
 */
typedef enum IvoryOpcode {
    /* 000..007: List & Unary/Type Operations */
    OP_CAR                              = 0000,
    OP_CDR                              = 0001,
    OP_ENDP                             = 0002,
    OP_SETUP_1D_ARRAY                   = 0003,
    OP_SETUP_FORCE_1D_ARRAY             = 0004,
    OP_BIND_LOCATIVE                    = 0005,
    OP_RESTORE_BINDING_STACK            = 0006,
    OP_EPHEMERALP                       = 0007,

    /* 010..037: Call, Tag, Logic, Lexical & Block Write Ops */
    OP_START_CALL                       = 0010,
    OP_JUMP                             = 0011,
    OP_TAG                              = 0012,
    OP_DEREFERENCE                      = 0013,
    OP_LOGIC_TAIL_TEST                  = 0014,
    OP_PROC_BREAKPOINT                  = 0015,
    OP_PUSH_LEXICAL_VAR_0               = 0020,
    OP_PUSH_LEXICAL_VAR_1               = 0021,
    OP_PUSH_LEXICAL_VAR_2               = 0022,
    OP_PUSH_LEXICAL_VAR_3               = 0023,
    OP_PUSH_LEXICAL_VAR_4               = 0024,
    OP_PUSH_LEXICAL_VAR_5               = 0025,
    OP_PUSH_LEXICAL_VAR_6               = 0026,
    OP_PUSH_LEXICAL_VAR_7               = 0027,
    OP_BLOCK_0_WRITE                    = 0030,
    OP_BLOCK_1_WRITE                    = 0031,
    OP_BLOCK_2_WRITE                    = 0032,
    OP_BLOCK_3_WRITE                    = 0033,
    OP_ZEROP                            = 0034,
    OP_MINUSP                           = 0035,
    OP_PLUSP                            = 0036,
    OP_TYPE_MEMBER_0                    = 0040, /* 12-bit immediate 0040..0043 */
    OP_TYPE_MEMBER_1                    = 0041,
    OP_TYPE_MEMBER_2                    = 0042,
    OP_TYPE_MEMBER_3                    = 0043,
    OP_TYPE_MEMBER_NO_POP_0             = 0044,
    OP_TYPE_MEMBER_NO_POP_1             = 0045,
    OP_TYPE_MEMBER_NO_POP_2             = 0046,
    OP_TYPE_MEMBER_NO_POP_3             = 0047,
    OP_LOCATE_LOCALS                    = 0050,
    OP_CATCH_CLOSE                      = 0051,
    OP_GENERIC_DISPATCH                 = 0052,
    OP_MESSAGE_DISPATCH                 = 0053,
    OP_CHECK_PREEMPT_REQUEST            = 0054,
    OP_PUSH_GLOBAL_LOGIC_VARIABLE       = 0055,
    OP_NO_OP                            = 0056,
    OP_HALT                             = 0057,

    /* 060..077: Branches & Loop Instructions (10-bit signed branch offset) */
    OP_BRANCH_TRUE                      = 0060,
    OP_BRANCH_TRUE_ELSE_EXTRA_POP       = 0061,
    OP_BRANCH_TRUE_AND_EXTRA_POP        = 0062,
    OP_BRANCH_TRUE_EXTRA_POP            = 0063,
    OP_BRANCH_TRUE_NO_POP               = 0064,
    OP_BRANCH_TRUE_AND_NO_POP           = 0065,
    OP_BRANCH_TRUE_ELSE_NO_POP          = 0066,
    OP_BRANCH_TRUE_AND_NO_POP_ELSE_NO_POP_EXTRA_POP = 0067,
    OP_BRANCH_FALSE                     = 0070,
    OP_BRANCH_FALSE_ELSE_EXTRA_POP      = 0071,
    OP_BRANCH_FALSE_AND_EXTRA_POP       = 0072,
    OP_BRANCH_FALSE_EXTRA_POP           = 0073,
    OP_BRANCH_FALSE_NO_POP              = 0074,
    OP_BRANCH_FALSE_AND_NO_POP          = 0075,
    OP_BRANCH_FALSE_ELSE_NO_POP         = 0076,
    OP_BRANCH_FALSE_AND_NO_POP_ELSE_NO_POP_EXTRA_POP = 0077,

    /* 100..137: Push, Instance Vars, Subprimitives, Finish-Call */
    OP_PUSH                             = 0100,
    OP_PUSH_N_NILS                      = 0101,
    OP_PUSH_ADDRESS_SP_RELATIVE         = 0102,
    OP_PUSH_LOCAL_LOGIC_VARIABLES       = 0103,
    OP_RETURN_MULTIPLE                  = 0104,
    OP_RETURN_KLUDGE                    = 0105,
    OP_TAKE_VALUES                      = 0106,
    OP_UNBIND_N                         = 0107,
    OP_PUSH_INSTANCE_VARIABLE           = 0110,
    OP_PUSH_ADDRESS_INSTANCE_VARIABLE   = 0111,
    OP_PUSH_INSTANCE_VARIABLE_ORDERED   = 0112,
    OP_PUSH_ADDRESS_INSTANCE_VARIABLE_ORDERED = 0113,
    OP_UNARY_MINUS                      = 0114,
    OP_RETURN_SINGLE                    = 0115,
    OP_MEMORY_READ                      = 0116, /* 10-bit immediate (cycle/opts) */
    OP_MEMORY_READ_ADDRESS              = 0117, /* 10-bit immediate (cycle/opts) */
    OP_BLOCK_0_READ                     = 0120,
    OP_BLOCK_1_READ                     = 0121,
    OP_BLOCK_2_READ                     = 0122,
    OP_BLOCK_3_READ                     = 0123,
    OP_BLOCK_0_READ_SHIFT               = 0124,
    OP_BLOCK_1_READ_SHIFT               = 0125,
    OP_BLOCK_2_READ_SHIFT               = 0126,
    OP_BLOCK_3_READ_SHIFT               = 0127,
    OP_BLOCK_0_READ_TEST                = 0130,
    OP_BLOCK_1_READ_TEST                = 0131,
    OP_BLOCK_2_READ_TEST                = 0132,
    OP_BLOCK_3_READ_TEST                = 0133,
    OP_FINISH_CALL_N                    = 0134, /* 10-bit imm: low 8 bits=(1+N)  */
    OP_FINISH_CALL_N_APPLY              = 0135,
    OP_FINISH_CALL_TOS                  = 0136,
    OP_FINISH_CALL_TOS_APPLY            = 0137,

    /* 140..177: List Mutation, Stack Modification, Field & Entry Ops */
    OP_SET_TO_CAR                       = 0140,
    OP_SET_TO_CDR                       = 0141,
    OP_SET_TO_CDR_PUSH_CAR              = 0142,
    OP_INCREMENT                        = 0143,
    OP_DECREMENT                        = 0144,
    OP_POINTER_INCREMENT                = 0145,
    OP_SET_CDR_CODE_1                   = 0146,
    OP_SET_CDR_CODE_2                   = 0147,
    OP_PUSH_ADDRESS                     = 0150,
    OP_SET_SP_TO_ADDRESS                = 0151,
    OP_SET_SP_TO_ADDRESS_SAVE_TOS       = 0152,
    OP_READ_INTERNAL_REGISTER           = 0154, /* 10-bit imm: register number   */
    OP_WRITE_INTERNAL_REGISTER          = 0155, /* 10-bit imm: register number   */
    OP_COPROCESSOR_READ                 = 0156,
    OP_COPROCESSOR_WRITE                = 0157,
    OP_BLOCK_0_READ_ALU                 = 0160,
    OP_BLOCK_1_READ_ALU                 = 0161,
    OP_BLOCK_2_READ_ALU                 = 0162,
    OP_BLOCK_3_READ_ALU                 = 0163,
    OP_LDB                              = 0170, /* 10-bit imm: byte spec         */
    OP_CHAR_LDB                         = 0171,
    OP_P_LDB                            = 0172,
    OP_P_TAG_LDB                        = 0173,
    OP_BRANCH                           = 0174, /* 10-bit signed branch offset   */
    OP_LOOP_DECREMENT_TOS               = 0175,
    OP_ENTRY_REST_ACCEPTED              = 0176,
    OP_ENTRY_REST_NOT_ACCEPTED          = 0177,

    /* 200..237: Binary Predicates, Rplaca/Rplacd, Assoc/Member, Allocation */
    OP_RPLACA                           = 0200,
    OP_RPLACD                           = 0201,
    OP_MULTIPLY                         = 0202,
    OP_QUOTIENT                         = 0203,
    OP_CEILING                          = 0204,
    OP_FLOOR                            = 0205,
    OP_TRUNCATE                         = 0206,
    OP_ROUND                            = 0207,
    OP_REMAINDER                        = 0210, /* Commented in opdef.lisp; Spec p.288 */
    OP_RATIONAL_QUOTIENT                = 0211,
    OP_MIN                              = 0212,
    OP_MAX                              = 0213,
    OP_ALU                              = 0214,
    OP_LOGAND                           = 0215,
    OP_LOGXOR                           = 0216,
    OP_LOGIOR                           = 0217,
    OP_ROT                              = 0220,
    OP_LSH                              = 0221,
    OP_MULTIPLY_DOUBLE                  = 0222,
    OP_LSHC_BIGNUM_STEP                 = 0223,
    OP_STACK_BLT                        = 0224,
    OP_RGETF                            = 0225,
    OP_MEMBER                           = 0226,
    OP_ASSOC                            = 0227,
    OP_POINTER_PLUS                     = 0230,
    OP_POINTER_DIFFERENCE               = 0231,
    OP_ASH                              = 0232,
    OP_STORE_CONDITIONAL                = 0233,
    OP_MEMORY_WRITE                     = 0234,
    OP_P_STORE_CONTENTS                 = 0235,
    OP_BIND_LOCATIVE_TO_VALUE           = 0236,
    OP_UNIFY                            = 0237,

    /* 240..277: Lexical Pop/Movem, Binary Predicates, EQ/Logtest */
    OP_POP_LEXICAL_VAR_0                = 0240,
    OP_POP_LEXICAL_VAR_1                = 0241,
    OP_POP_LEXICAL_VAR_2                = 0242,
    OP_POP_LEXICAL_VAR_3                = 0243,
    OP_POP_LEXICAL_VAR_4                = 0244,
    OP_POP_LEXICAL_VAR_5                = 0245,
    OP_POP_LEXICAL_VAR_6                = 0246,
    OP_POP_LEXICAL_VAR_7                = 0247,
    OP_MOVEM_LEXICAL_VAR_0              = 0250,
    OP_MOVEM_LEXICAL_VAR_1              = 0251,
    OP_MOVEM_LEXICAL_VAR_2              = 0252,
    OP_MOVEM_LEXICAL_VAR_3              = 0253,
    OP_MOVEM_LEXICAL_VAR_4              = 0254,
    OP_MOVEM_LEXICAL_VAR_5              = 0255,
    OP_MOVEM_LEXICAL_VAR_6              = 0256,
    OP_MOVEM_LEXICAL_VAR_7              = 0257,
    OP_EQUAL_NUMBER                     = 0260,
    OP_LESSP                            = 0261,
    OP_GREATERP                         = 0262,
    OP_EQL                              = 0263,
    OP_EQUAL_NUMBER_NO_POP              = 0264,
    OP_LESSP_NO_POP                     = 0265,
    OP_GREATERP_NO_POP                  = 0266,
    OP_EQL_NO_POP                       = 0267,
    OP_EQ                               = 0270,
    OP_LOGTEST                          = 0273,
    OP_EQ_NO_POP                        = 0274,
    OP_LOGTEST_NO_POP                   = 0277,

    /* 300..377: Arithmetic, Array, Instance, Pop/Movem, DPB, Subprimitives */
    OP_ADD                              = 0300,
    OP_SUB                              = 0301,
    OP_32_BIT_PLUS                      = 0302,
    OP_32_BIT_DIFFERENCE                = 0303,
    OP_ADD_BIGNUM_STEP                  = 0304,
    OP_SUB_BIGNUM_STEP                  = 0305,
    OP_MULTIPLY_BIGNUM_STEP             = 0306,
    OP_DIVIDE_BIGNUM_STEP               = 0307,
    OP_ASET_1                           = 0310,
    OP_ALLOCATE_LIST_BLOCK              = 0311,
    OP_AREF_1                           = 0312,
    OP_ALOC_1                           = 0313,
    OP_STORE_ARRAY_LEADER               = 0314,
    OP_ALLOCATE_STRUCTURE_BLOCK         = 0315,
    OP_ARRAY_LEADER                     = 0316,
    OP_ALOC_LEADER                      = 0317,
    OP_POP_INSTANCE_VARIABLE            = 0320,
    OP_MOVEM_INSTANCE_VARIABLE          = 0321,
    OP_POP_INSTANCE_VARIABLE_ORDERED    = 0322,
    OP_MOVEM_INSTANCE_VARIABLE_ORDERED  = 0323,
    OP_INSTANCE_REF                     = 0324,
    OP_INSTANCE_SET                     = 0325,
    OP_INSTANCE_LOC                     = 0326,
    OP_SET_TAG                          = 0327,
    OP_UNSIGNED_LESSP                   = 0331,
    OP_UNSIGNED_LESSP_NO_POP            = 0335,
    OP_POP                              = 0340,
    OP_MOVEM                            = 0341,
    OP_MERGE_CDR_NO_POP                 = 0342,
    OP_FAST_AREF_1                      = 0350,
    OP_FAST_ASET_1                      = 0351,
    OP_STACK_BLT_ADDRESS                = 0352,
    OP_DPB                              = 0370, /* 10-bit imm: byte spec         */
    OP_CHAR_DPB                         = 0371,
    OP_P_DPB                            = 0372,
    OP_P_TAG_DPB                        = 0373,
    OP_LOOP_INCREMENT_TOS_LESS_THAN     = 0375,
    OP_CATCH_OPEN                       = 0376,
    OP_HACK                             = 0377  /* %hack (Spec p. 287: %halt)    */
} IvoryOpcode;

/* ========================================================================== *
 * 3. HARDWARE MEMORY CYCLES, CONTROL REGISTER, ALU & INTERNAL REGISTERS      *
 *    Source: genera-original/sys.sct/i-sys/{sysdef.lisp, sysdf1.lisp}        *
 *            I_Machine/I-Machine_Architecture_Specification.pdf pp. 85-89    *
 * ========================================================================== */

/*
 * 13 Hardware Memory Cycle Types (sysdef.lisp:1620-1634, I-Machine Spec Table 13)
 */
typedef enum IvoryMemoryCycleType {
    IVORY_MEM_DATA_READ              = 0,  /* Indirects HFWD/EFWD/1FWD/EVCP, transports */
    IVORY_MEM_DATA_WRITE             = 1,  /* Indirects HFWD/EFWD/1FWD/EVCP, preserves CDR */
    IVORY_MEM_BIND_READ              = 2,  /* Does not follow EVCP; traps on monitor    */
    IVORY_MEM_BIND_WRITE             = 3,  /* Does not follow EVCP; traps on monitor    */
    IVORY_MEM_BIND_READ_NO_MONITOR   = 4,  /* Does not follow EVCP; follows monitor-fwd */
    IVORY_MEM_BIND_WRITE_NO_MONITOR  = 5,  /* Does not follow EVCP; follows monitor-fwd */
    IVORY_MEM_HEADER_READ            = 6,  /* Follows HFWD until DTP_HEADER_P/I         */
    IVORY_MEM_STRUCTURE_OFFSET       = 7,  /* Follows HFWD, traps on DTP_GC_FORWARD     */
    IVORY_MEM_SCAVENGE               = 8,  /* Traps on DTP_GC_FORWARD, transports       */
    IVORY_MEM_CDR_READ               = 9,  /* Follows HFWD/EFWD only, returns CDR code  */
    IVORY_MEM_GC_COPY                = 10, /* Traps on DTP_GC_FORWARD, no transport     */
    IVORY_MEM_RAW_READ               = 11, /* No indirection, no traps, no transport    */
    IVORY_MEM_RAW_TRANSLATE          = 12  /* Address translation only                  */
} IvoryMemoryCycleType;

/*
 * Hardware Trap Vector Offsets (sysdf1.lisp:100-134, Base 8)
 */
typedef enum IvoryTrapVector {
    IVORY_TRAP_ARITH_EXCEPTION_BASE = 00000,
    IVORY_TRAP_INSTR_EXCEPTION_BASE = 04000, /* + opcode (#o000..#o377) */
    IVORY_TRAP_INTERPRETER_FN_BASE  = 04400, /* + dtp (#o00..#o77) */
    IVORY_TRAP_GENERIC_DISPATCH_TBL = 05000,
    IVORY_TRAP_ERROR                = 05100,
    IVORY_TRAP_RESET                = 05101,
    IVORY_TRAP_PULL_APPLY_ARGS      = 05102,
    IVORY_TRAP_STACK_OVERFLOW       = 05103,
    IVORY_TRAP_TRACE                = 05104,
    IVORY_TRAP_PREEMPT_REQUEST      = 05105,
    IVORY_TRAP_TRANSPORT            = 05106,
    IVORY_TRAP_FEP_MODE             = 05107,
    IVORY_TRAP_LOW_PRIO_SEQ_BREAK   = 05110,
    IVORY_TRAP_HIGH_PRIO_SEQ_BREAK  = 05111,
    IVORY_TRAP_MONITOR              = 05112,
    IVORY_TRAP_GENERIC_DISPATCH     = 05114,
    IVORY_TRAP_MESSAGE_DISPATCH     = 05116,
    IVORY_TRAP_PAGE_NOT_RESIDENT    = 05120,
    IVORY_TRAP_PAGE_FAULT_REQUEST   = 05121,
    IVORY_TRAP_PAGE_WRITE_FAULT     = 05122,
    IVORY_TRAP_UNCORRECTABLE_MEM    = 05123,
    IVORY_TRAP_MEMORY_BUS_ERROR     = 05124,
    IVORY_TRAP_DB_CACHE_MISS        = 05125,
    IVORY_TRAP_DB_UNWIND_FRAME      = 05126,
    IVORY_TRAP_DB_UNWIND_CATCH      = 05127
} IvoryTrapVector;

/*
 * Ivory Rev 4 (= Rev 4A) Error-Trap Microstate Codes (#o0000..#o3777).
 * Source: genera-original/sys.sct/debugger/{itrap-dispatch.lisp,itrap-defs.lisp,error-table-compiler.lisp}
 *         and Genera 8.3 Rev 4 *TRAP-DISPATCH-TABLE* (identical for Rev 4 and Rev 4A,
 *         since both report %REGISTER-CHIP-REVISION = 4).
 */
#define IVORY_REV4_TRAP_ON_EXIT_MICROSTATE                    UINT32_C(0x04C9) /* #o2311 */

/* Misc error conditions (genera-original/sys.sct/debugger/itrap-defs.lisp) */
#define IVORY_REV4_USTATE_ILLEGAL_FULLWORD_INSTR              UINT32_C(0x0000) /* #o0000 */
#define IVORY_REV4_USTATE_TOO_FEW_ARGUMENTS                   UINT32_C(0x0034) /* #o0064 */
#define IVORY_REV4_USTATE_FIXNUM_ARRAY_ASET_TYPE_ERROR        UINT32_C(0x0044) /* #o0104 */
#define IVORY_REV4_USTATE_CHAR_ARRAY_ASET_TYPE_ERROR          UINT32_C(0x0045) /* #o0105 */
#define IVORY_REV4_USTATE_MEMORY_DATA_ERROR                   UINT32_C(0x0047) /* #o0107, vma_valid=1 */
#define IVORY_REV4_USTATE_BYTE_ARRAY_WORD_TYPE_CHECK          UINT32_C(0x0048) /* #o0110, vma_valid=1 */
#define IVORY_REV4_USTATE_NON_16_BIT_CHARACTER                UINT32_C(0x004D) /* #o0115 */
#define IVORY_REV4_USTATE_NON_8_BIT_CHARACTER                 UINT32_C(0x004E) /* #o0116 */
#define IVORY_REV4_USTATE_LIST_OP_TAIL_NOT_LIST               UINT32_C(0x0056) /* #o0126, vma_valid=1 */
#define IVORY_REV4_USTATE_BAD_CDR_CODE_IN_MEMORY              UINT32_C(0x0057) /* #o0127, vma_valid=1 */
#define IVORY_REV4_USTATE_SHALLOW_BIND_IN_DEEP_MODE           UINT32_C(0x007A) /* #o0172, vma_valid=1 */
#define IVORY_REV4_USTATE_SUBSCRIPT_BOUNDS_ERROR              UINT32_C(0x008F) /* #o0217 */
#define IVORY_REV4_USTATE_ALOC_NON_OBJECT_ARRAY               UINT32_C(0x0098) /* #o0230 */
#define IVORY_REV4_USTATE_ARRAY_REG_FORMAT_ERROR              UINT32_C(0x00A0) /* #o0240 */
#define IVORY_REV4_USTATE_FRAME_OVERFLOW                      UINT32_C(0x00B5) /* #o0265 */
#define IVORY_REV4_USTATE_I_STAGE_ERROR                       UINT32_C(0x011E) /* #o0436 */
#define IVORY_REV4_USTATE_GENERIC_SEARCH_ENTRY_NOT_PC         UINT32_C(0x040B) /* #o2013, vma_valid=1 */
#define IVORY_REV4_USTATE_SELF_MAPPING_TABLE_TYPE_ERROR       UINT32_C(0x0520) /* #o2440 */
#define IVORY_REV4_USTATE_SELF_TYPE_ERROR                     UINT32_C(0x0528) /* #o2450 */
#define IVORY_REV4_USTATE_DIVIDE_BY_ZERO                      UINT32_C(0x0559) /* #o2531 */
#define IVORY_REV4_USTATE_TAKE_VALUES_TYPE_ERROR              UINT32_C(0x0586) /* #o2606 */
#define IVORY_REV4_USTATE_BRANCH_DOT_ERROR                    UINT32_C(0x058F) /* #o2617 */
#define IVORY_REV4_USTATE_ASSOC_LIST_ELEMENT_NOT_LIST         UINT32_C(0x05BA) /* #o2672, vma_valid=1 */
#define IVORY_REV4_USTATE_TOO_MANY_ARGUMENTS                  UINT32_C(0x0613) /* #o3023 */
#define IVORY_REV4_USTATE_INSTANCE_FLAVOR_TABLE_NOT_LOCATIVE  UINT32_C(0x06F6) /* #o3366, vma_valid=1 */
#define IVORY_REV4_USTATE_FLAVOR_SEARCH_MASK_NOT_FIXNUM       UINT32_C(0x076B) /* #o3553, vma_valid=1 */
#define IVORY_REV4_USTATE_FLAVOR_SEARCH_TABLE_NOT_LOCATIVE    UINT32_C(0x076F) /* #o3557, vma_valid=1 */
#define IVORY_REV4_USTATE_INTERPRETER_TABLE_NOT_PC            UINT32_C(0x07BE) /* #o3676, vma_valid=1 */
#define IVORY_REV4_USTATE_BINDING_STACK_UNDERFLOW             UINT32_C(0x07CD) /* #o3715 */
#define IVORY_REV4_USTATE_BINDING_STACK_OVERFLOW              UINT32_C(0x07D7) /* #o3727 */
#define IVORY_REV4_USTATE_DIVIDE_OVERFLOW                     UINT32_C(0x07FB) /* #o3773 */

/* Wrong-Type-Argument (WTA) & combo microstates (error-table-compiler.lisp) */
#define IVORY_REV4_USTATE_WTA_ARG1_LIST_OR_NIL                UINT32_C(0x0408) /* #o2010 */
#define IVORY_REV4_USTATE_WTA_ARG1_ARRAY                      UINT32_C(0x040C) /* #o2014 */
#define IVORY_REV4_USTATE_WTA_ARG1_LOCATIVE                   UINT32_C(0x0414) /* #o2024 */
#define IVORY_REV4_USTATE_WTA_ARG1_PC                         UINT32_C(0x0424) /* #o2044 */
#define IVORY_REV4_USTATE_WTA_ARG1_LIST_OR_LOCATIVE           UINT32_C(0x0440) /* #o2100 */
#define IVORY_REV4_USTATE_WTA_ARG1_NUMBER                     UINT32_C(0x0470) /* #o2160 */
#define IVORY_REV4_USTATE_WTA_ARG1_CONS_OR_LOCATIVE           UINT32_C(0x04BA) /* #o2272 */
#define IVORY_REV4_USTATE_WTA_ARG1_LIST_LOCATIVE_OR_NIL       UINT32_C(0x04BE) /* #o2276 */
#define IVORY_REV4_USTATE_WTA_ARG1_FIXNUM                     UINT32_C(0x0508) /* #o2410 */
#define IVORY_REV4_USTATE_WTA_ARG1_CHARACTER                  UINT32_C(0x05E4) /* #o2744 */
#define IVORY_REV4_USTATE_WTA_ARG2_LIST_OR_LOCATIVE           UINT32_C(0x0680) /* #o3200 */
#define IVORY_REV4_USTATE_WTA_ARG2_FIXNUM                     UINT32_C(0x0724) /* #o3444 */
#define IVORY_REV4_USTATE_WTA_BIN_NUMBERS                     UINT32_C(0x0608) /* #o3010 */
#define IVORY_REV4_USTATE_WTA_BIN_FIXNUMS                     UINT32_C(0x0640) /* #o3100 */
#define IVORY_REV4_USTATE_WTA_BIN_LOCATIVES                   UINT32_C(0x0650) /* #o3120 */
#define IVORY_REV4_USTATE_WTA_BIN_ARRAY_FIXNUM                UINT32_C(0x0738) /* #o3470 */
#define IVORY_REV4_USTATE_WTA_BIN_INSTANCE_FIXNUM             UINT32_C(0x0750) /* #o3520 */
#define IVORY_REV4_USTATE_WTA_BIN_CHAR_FIXNUM                 UINT32_C(0x07E4) /* #o3744 */
#define IVORY_REV4_USTATE_WTA_TERN_FIXNUMS                    UINT32_C(0x04A2) /* #o2242 */
#define IVORY_REV4_USTATE_WTA_TERN_ARRAY_FIXNUM               UINT32_C(0x0730) /* #o3460 */
#define IVORY_REV4_USTATE_WTA_TERN_INSTANCE_FIXNUM            UINT32_C(0x0754) /* #o3524 */
#define IVORY_REV4_USTATE_ARRAY_ACCESS_BIN                    UINT32_C(0x0728) /* #o3450: OOB|WTA(1,ARR)|WTA(2,FIX) */
#define IVORY_REV4_USTATE_ARRAY_ACCESS_TERN                   UINT32_C(0x0720) /* #o3440: OOB|WTA(2,ARR)|WTA(3,FIX) */
#define IVORY_REV4_USTATE_DIVIDE_BIGNUM_STEP                  UINT32_C(0x071C) /* #o3434: DIV0|WTA(2,FIX)|WTA(3,FIX) */
#define IVORY_REV4_USTATE_ARRAY_REG_OR_INDEX                  UINT32_C(0x009B) /* #o0233: ARR_REG_FMT|WTA(0,FIX) */

/*
 * Control Register (CR) Value Disposition & Trap Modes (sysdef.lisp:902-933)
 */
typedef enum IvoryValueDisposition {
    IVORY_DISP_EFFECT   = 0, /* Discard return value(s)            */
    IVORY_DISP_VALUE    = 1, /* Push single return value onto TOS  */
    IVORY_DISP_RETURN   = 2, /* Tail-return value(s) to caller     */
    IVORY_DISP_MULTIPLE = 3  /* Push values + fixnum count on TOS  */
} IvoryValueDisposition;

typedef enum IvoryTrapMode {
    IVORY_TRAP_MODE_EMULATOR    = 0,
    IVORY_TRAP_MODE_EXTRA_STACK = 1,
    IVORY_TRAP_MODE_IO          = 2,
    IVORY_TRAP_MODE_FEP         = 3
} IvoryTrapMode;

/*
 * 32-Bit Control Register (`%REGISTER-CONTROL-REGISTER`, #o14, sysdef.lisp:893-928)
 */
typedef union IvoryControlRegister {
    uint32_t raw;
    struct {
        uint32_t argument_size       : 8; /* <7:0>   %%CR.ARGUMENT-SIZE         */
        uint32_t extra_argument      : 1; /* <8>     %%CR.EXTRA-ARGUMENT        */
        uint32_t caller_frame_size   : 8; /* <16:9>  %%CR.CALLER-FRAME-SIZE     */
        uint32_t apply               : 1; /* <17>    %%CR.APPLY                 */
        uint32_t value_disposition   : 2; /* <19:18> %%CR.VALUE-DISPOSITION     */
        uint32_t _spare              : 2; /* <21:20> Unused                     */
        uint32_t call_started        : 1; /* <22>    %%CR.CALL-STARTED          */
        uint32_t cleanup_in_progress : 1; /* <23>    %%CR.CLEANUP-IN-PROGRESS   */
        uint32_t trap_on_exit        : 1; /* <24>    %%CR.TRAP-ON-EXIT-BIT      */
        uint32_t cleanup_bindings    : 1; /* <25>    %%CR.CLEANUP-BINDINGS      */
        uint32_t cleanup_catch       : 1; /* <26>    %%CR.CLEANUP-CATCH         */
        uint32_t trace_pending       : 1; /* <27>    %%CR.TRACE-PENDING         */
        uint32_t call_trace          : 1; /* <28>    %%CR.CALL-TRACE            */
        uint32_t instruction_trace   : 1; /* <29>    %%CR.INSTRUCTION-TRACE     */
        uint32_t trap_mode           : 2; /* <31:30> %%CR.TRAP-MODE             */
    } bits;
} IvoryControlRegister;

/*
 * 32-Bit ALU and Rotate Control Register (`%REGISTER-ALU-AND-ROTATE-CONTROL`, #o13)
 * Source: genera-original/sys.sct/i-sys/sysdef.lisp:1731-1743, macro.lisp:170-213
 */
typedef union IvoryAluControlRegister {
    uint32_t raw;
    struct {
        uint32_t byte_r                     : 5; /* <4:0>   %%ALU-BYTE-R                     */
        uint32_t byte_s                     : 5; /* <9:5>   %%ALU-BYTE-S                     */
        uint32_t function_bits              : 4; /* <13:10> %%ALU-FUNCTION-BITS              */
        uint32_t function_class             : 2; /* <15:14> %%ALU-FUNCTION-CLASS             */
        uint32_t condition                  : 5; /* <20:16> %%ALU-CONDITION                  */
        uint32_t condition_sense            : 1; /* <21>    %%ALU-CONDITION-SENSE            */
        uint32_t output_condition           : 1; /* <22>    %%ALU-OUTPUT-CONDITION           */
        uint32_t enable_condition_exception : 1; /* <23>    %%ALU-ENABLE-CONDITION-EXCEPTION */
        uint32_t enable_load_cin            : 1; /* <24>    %%ALU-ENABLE-LOAD-CIN            */
        uint32_t _unused                    : 7; /* <31:25>                                  */
    } bits;
    struct {
        uint32_t _low                       : 10;
        uint32_t function                   : 6; /* <15:10> %%ALU-FUNCTION                   */
        uint32_t _high                      : 16;
    } fn_view;
} IvoryAluControlRegister;

/*
 * Internal Register Numbers (READ-INTERNAL-REGISTER #o154 / WRITE-INTERNAL-REGISTER #o155)
 * Source: genera-original/sys.sct/i-sys/sysdf1.lisp:504-627
 *         genera-original/sys.sct/i-compiler/i-sysdef-support.lisp:380-409
 */
typedef enum IvoryInternalRegister {
    /* External Bus Registers (0 base; BAR-indexed registers add (bar << 7)) */
    IVORY_REG_EA                              = 00000, /* R: EA, W: EA-REG             */
    IVORY_REG_FP                              = 00001, /* R/W: Frame Pointer           */
    IVORY_REG_LP                              = 00002, /* R/W: Local Pointer           */
    IVORY_REG_SP                              = 00003, /* R: E.SP, W: D.SP             */
    IVORY_REG_MACRO_SP                        = 00004, /* R: C.MACRO-SP                */
    IVORY_REG_STACK_CACHE_LOWER_BOUND         = 00005, /* R/W                          */
    IVORY_REG_BAR_0                           = 00006, /* R/W: Block Address Reg 0     */
    IVORY_REG_BAR_1                           = 00206, /* R/W: Block Address Reg 1     */
    IVORY_REG_BAR_2                           = 00406, /* R/W: Block Address Reg 2     */
    IVORY_REG_BAR_3                           = 00606, /* R/W: Block Address Reg 3     */
    IVORY_REG_PHT_HASH_0                      = 00007, /* R: Hardware PHT hash of BAR0 */
    IVORY_REG_PHT_HASH_1                      = 00207, /* R: Hardware PHT hash of BAR1 */
    IVORY_REG_PHT_HASH_2                      = 00407, /* R: Hardware PHT hash of BAR2 */
    IVORY_REG_PHT_HASH_3                      = 00607, /* R: Hardware PHT hash of BAR3 */
    IVORY_REG_PC                              = 00010, /* R: E.PC, W: I.PC             */
    IVORY_REG_D_PC                            = 00011, /* R: D.PC                      */
    IVORY_REG_CONTINUATION                    = 00012, /* R/W: Continuation register   */
    IVORY_REG_ALU_AND_ROTATE_CONTROL          = 00013, /* R/W                          */
    IVORY_REG_CONTROL_REGISTER                = 00014, /* R/W                          */
    IVORY_REG_CR_ARGUMENT_SIZE                = 00015, /* R                            */
    IVORY_REG_EPHEMERAL_OLDSPACE              = 00016, /* R/W: 32-bit level mask       */
    IVORY_REG_ZONE_OLDSPACE                   = 00017, /* R/W: 32-bit zone mask        */
    IVORY_REG_CHIP_REVISION                   = 00020, /* R: Ivory revision (1..4)     */
    IVORY_REG_FP_COPROCESSOR_PRESENT          = 00021, /* R/W                          */
    IVORY_REG_MICROCODE_RETURN_ADDRESS        = 00022, /* R                            */
    IVORY_REG_PREEMPT_REGISTER                = 00023, /* R/W                          */
    IVORY_REG_ICACHE_CONTROL                  = 00024, /* R/W                          */
    IVORY_REG_PREFETCHER_CONTROL              = 00025, /* R/W                          */
    IVORY_REG_MAP_CACHE_CONTROL               = 00026, /* R/W                          */
    IVORY_REG_MEMORY_CONTROL                  = 00027, /* R/W                          */
    IVORY_REG_ECC_LOG                         = 00030, /* R                            */
    IVORY_REG_ECC_LOG_ADDRESS                 = 00031, /* R                            */
    IVORY_REG_INVALIDATE_MAP_0                = 00032, /* W                            */
    IVORY_REG_INVALIDATE_MAP_1                = 00232, /* W                            */
    IVORY_REG_INVALIDATE_MAP_2                = 00432, /* W                            */
    IVORY_REG_INVALIDATE_MAP_3                = 00632, /* W                            */
    IVORY_REG_LOAD_MAP_0                      = 00033, /* W                            */
    IVORY_REG_LOAD_MAP_1                      = 00233, /* W                            */
    IVORY_REG_LOAD_MAP_2                      = 00433, /* W                            */
    IVORY_REG_LOAD_MAP_3                      = 00633, /* W                            */
    IVORY_REG_STACK_CACHE_OVERFLOW_LIMIT      = 00034, /* R/W                          */
    IVORY_REG_UCODE_ROM_CONTENTS              = 00035, /* R                            */
    IVORY_REG_LOOP_COUNTER                    = 00036, /* W                            */
    IVORY_REG_ADDRESS_MASK                    = 00037, /* R/W (Rev 4)                  */
    IVORY_REG_ENTRY_MAXIMUM_ARGUMENTS         = 00040, /* R                            */
    IVORY_REG_LEXICAL_VARIABLE                = 00041, /* R                            */
    IVORY_REG_INSTRUCTION                     = 00042, /* R                            */
    IVORY_REG_IMMEDIATE                       = 00043, /* W                            */
    IVORY_REG_MEMORY_DATA                     = 00044, /* R                            */
    IVORY_REG_DATA_PINS                       = 00045, /* R/W                          */
    IVORY_REG_EXTENSION_REGISTER              = 00046, /* R/W                          */
    IVORY_REG_MICROSECOND_CLOCK               = 00047, /* R/W (Rev 4)                  */
    IVORY_REG_ARRAY_HEADER_LENGTH             = 00050, /* R                            */
    IVORY_REG_LOAD_MATCHING_MAP_0             = 00052, /* W                            */
    IVORY_REG_LOAD_MATCHING_MAP_1             = 00252, /* W                            */
    IVORY_REG_LOAD_MATCHING_MAP_2             = 00452, /* W                            */
    IVORY_REG_LOAD_MATCHING_MAP_3             = 00652, /* W                            */

    /* Scratchpad Registers (#o1000 = 512 base, all R/W) */
    IVORY_REG_TOS                             = 01000,
    IVORY_REG_EVENT_COUNT                     = 01001,
    IVORY_REG_BINDING_STACK_POINTER           = 01002,
    IVORY_REG_CATCH_BLOCK_LIST                = 01003,
    IVORY_REG_CONTROL_STACK_LIMIT             = 01004,
    IVORY_REG_CONTROL_STACK_EXTRA_LIMIT       = 01005,
    IVORY_REG_BINDING_STACK_LIMIT             = 01006,
    IVORY_REG_PHT_BASE                        = 01007,
    IVORY_REG_PHT_MASK                        = 01010,
    IVORY_REG_COUNT_MAP_RELOADS               = 01011,
    IVORY_REG_LIST_CACHE_AREA                 = 01012,
    IVORY_REG_LIST_CACHE_ADDRESS              = 01013,
    IVORY_REG_LIST_CACHE_LENGTH               = 01014,
    IVORY_REG_STRUCTURE_CACHE_AREA            = 01015,
    IVORY_REG_STRUCTURE_CACHE_ADDRESS         = 01016,
    IVORY_REG_STRUCTURE_CACHE_LENGTH          = 01017,
    IVORY_REG_DYNAMIC_BINDING_CACHE_BASE      = 01020,
    IVORY_REG_DYNAMIC_BINDING_CACHE_MASK      = 01021,
    IVORY_REG_CHOICE_POINTER                  = 01022,
    IVORY_REG_STRUCTURE_STACK_CHOICE_POINTER  = 01023,
    IVORY_REG_FEP_MODE_TRAP_VECTOR_ADDRESS    = 01024,
    IVORY_REG_MAPPING_TABLE_CACHE             = 01026,
    IVORY_REG_MAPPING_TABLE_LENGTH            = 01027,
    IVORY_REG_STACK_FRAME_MAXIMUM_SIZE        = 01030,
    IVORY_REG_STACK_CACHE_DUMP_QUANTUM        = 01031,
    IVORY_REG_CONSTANT_NIL                    = 01040,
    IVORY_REG_CONSTANT_T                      = 01041
} IvoryInternalRegister;

/* ========================================================================== *
 * 4. VIRTUAL MEMORY, PHT LAYOUT & HARDWARE PHT HASH BOX                      *
 *    Source: genera-original/sys.sct/i-sys/sysdef.lisp:1630-1695             *
 *            I_Machine/I-Machine_Architecture_Specification.pdf pp. 86-88    *
 * ========================================================================== */

#define IVORY_PAGE_SIZE_WORDS            256U          /* 2^8 words per page  */
#define IVORY_PAGE_OFFSET_BITS           8U
#define IVORY_QUANTUM_SIZE_WORDS         65536U        /* 2^16 words (256 pp) */
#define IVORY_EPHEMERAL_HALF_LEVEL_WORDS UINT32_C(0x00200000) /* 2^21 words   */
#define IVORY_ZONE_SIZE_WORDS            UINT32_C(0x08000000) /* 2^27 words   */

/* Zone 0 (Ephemeral Space) & Zone 31 (Wired VMA=PMA Window) */
#define IVORY_EPHEMERAL_ZONE             0U
#define IVORY_WIRED_VMA_EQUALS_PMA_ZONE  31U
#define IVORY_VMA_EQUALS_PMA_BASE        UINT32_C(0xF8000000) /* #o37000000000 */
#define IVORY_VMA_EQUALS_PMA_MASK        UINT32_C(0x07FFFFFF) /* 27-bit PMA    */

/*
 * Two-Word Page Hash Table (PHT) Entry (8 words = 4 entries per bucket)
 * Source: genera-original/sys.sct/i-sys/sysdef.lisp:1312-1344
 */
typedef struct IvoryPhtEntry {
    union {
        uint64_t raw; /* 40-bit PHT0 LispWord (%%PHT0-CHAIN is bit <38> / #o46) */
        struct {
            uint64_t age                 : 4;  /* <3:0>   %%PHT0-AGE                 */
            uint64_t _spare              : 2;  /* <5:4>   Spare                      */
            uint64_t pending             : 1;  /* <6>     %%PHT0-PENDING             */
            uint64_t fault_request       : 1;  /* <7>     %%PHT0-FAULT-REQUEST       */
            uint64_t vpn                 : 24; /* <31:8>  %%PHT0-VPN                 */
            uint64_t data_type           : 6;  /* <37:32> DTP_FIXNUM (#o10)          */
            uint64_t end_collision_chain : 1;  /* <38>    %%PHT0-CHAIN               */
            uint64_t _cdr_hi             : 1;  /* <39>    CDR<1>                     */
            uint64_t _pad                : 24; /* <63:40> Reserved zero              */
        } bits;
    } pht0;

    union {
        uint64_t raw; /* 40-bit PHT1 LispWord */
        struct {
            uint64_t ephemeral_reference : 4;  /* <3:0>   %%PHT1-EPHEMERAL-REFERENCE */
            uint64_t transport_trap      : 1;  /* <4>     %%PHT1-TRANSPORT-TRAP      */
            uint64_t cache_inhibit       : 1;  /* <5>     %%PHT1-CACHE-INHIBIT       */
            uint64_t write_protect       : 1;  /* <6>     %%PHT1-WRITE-PROTECT       */
            uint64_t modified            : 1;  /* <7>     %%PHT1-MODIFIED            */
            uint64_t ppn                 : 24; /* <31:8>  %%PHT1-PPN                 */
            uint64_t data_type           : 6;  /* <37:32> DTP_FIXNUM (#o10)          */
            uint64_t cdr_code            : 2;  /* <39:38> CDR code                   */
            uint64_t _pad                : 24; /* <63:40> Reserved zero              */
        } bits;
    } pht1;
} IvoryPhtEntry;

#define IVORY_PHT_INVALID_VPN            UINT32_C(0x00FFFFFF) /* VPN = -1 */

/*
 * Hardware BAR Hash Box (`%REGISTER-PHT-HASH-0..3`)
 * Source: I_Machine/I-Machine_Architecture_Specification.pdf pp. 86-87
 * Computes the 26-bit PHT offset (already left-shifted by 3 bits so bits <2:0> = 0)
 * from a 32-bit Virtual Memory Address (VMA) using grouped bit-runs + SWAR bit-reverse.
 *
 * Exact bit equations:
 *   h<7:3>   = rev(vma<12:8>)  ^ vma<31:27>
 *   h<8>     = vma<13>         ^ vma<20>
 *   h<10:9>  = vma<15:14>      ^ {vma<21>, vma<22>}
 *   h<14:11> = vma<19:16>      ^ rev(vma<26:23>)
 *   h<19:15> = rev(vma<12:8>)  ^ vma<20:16>
 *   h<22:20> = vma<15:13>      ^ vma<27:25>
 *   h<25:23> = vma<23:21>      ^ rev(vma<31:29>)
 */
static inline uint32_t ivory_pht_hash(uint32_t vma) {
    uint32_t rev = ((vma & UINT32_C(0x55555555)) << 1) | ((vma >> 1) & UINT32_C(0x55555555));
    rev = ((rev & UINT32_C(0x33333333)) << 2) | ((rev >> 2) & UINT32_C(0x33333333));
    rev = ((rev & UINT32_C(0x0F0F0F0F)) << 4) | ((rev >> 4) & UINT32_C(0x0F0F0F0F));
    rev = ((rev & UINT32_C(0x00FF00FF)) << 8) | ((rev >> 8) & UINT32_C(0x00FF00FF));
    rev = (rev << 16) | (rev >> 16);

    uint32_t rev_lo5 = (rev >> 16) & UINT32_C(0x000000F8);
    return ((vma >> 24) & UINT32_C(0x000000F8)) ^
           ((vma >>  5) & UINT32_C(0x00707F00)) ^
           ((vma >>  1) & UINT32_C(0x000F8000)) ^
           ((vma <<  7) & UINT32_C(0x00700000)) ^
           ((vma <<  2) & UINT32_C(0x03800000)) ^
           ((vma >> 12) & UINT32_C(0x00000100)) ^
           rev_lo5                              ^
           (rev_lo5 << 12)                      ^
           (rev         & UINT32_C(0x00000600)) ^
           ((rev <<  6) & UINT32_C(0x00007800)) ^
           ((rev << 23) & UINT32_C(0x03800000));
}

static inline uint32_t ivory_pht_rehash_next(uint32_t state) {
    return (state * 17U) + 1U;
}

/* ========================================================================== *
 * 5. MERLIN-II CORE REGISTERS, VMEBUS & XL1200 WORKSTATION PERIPHERALS       *
 *    Source: genera-original/sys.sct/i-sys/io-register-definitions.lisp      *
 *            genera-original/sys.sct/i-sys/{vme-defs.lisp, i-clocks.lisp}    *
 *            genera-original/sys.sct/i-sys/{merlin-scsi-hardware.lisp, ...}  *
 * ========================================================================== */

/* Physical Boot ROM, Boot Comm Area & Wired Low Memory (Zone 31 / 27-bit Bus) */
#define IVORY_BOOT_PROM_BASE_PMA         UINT32_C(0x07FE0000) /* #o777400000 (64 KW) */
#define IVORY_BOOT_PROM_END_PMA          UINT32_C(0x07FEFFFF) /* #o777577777         */
#define IVORY_RESET_VECTOR_PMA           UINT32_C(0x07FE0040) /* #o777400100 (Even)  */
#define IVORY_BOOT_COMM_AREA_PMA         UINT32_C(0x07FE0000) /* #o37777400000 & 27b */
#define IVORY_BOOT_COMM_AREA_VMA         UINT32_C(0xFFFE0000) /* #o37777400000       */
#define IVORY_BOOT_COMM_AREA_WORDS       64U                  /* 64-word wired block */
#define IVORY_BOOT_SPY_HALT_OFFSET       UINT32_C(0x10)       /* 0xFFFE0010..0xFFFE0012 */
#define IVORY_BOOT_SPY_HALT_WORDS        3U                   /* +0 Shutdown, +2 Fatal  */
#define IVORY_BOOT_SPY_HALT_VMA          (IVORY_BOOT_COMM_AREA_VMA + IVORY_BOOT_SPY_HALT_OFFSET)
#define IVORY_TRAP_VECTOR_BASE_PMA       UINT32_C(0x00040000) /* #o001000000         */
#define IVORY_TRAP_VECTOR_BASE_VMA       UINT32_C(0xF8040000) /* #o37001000000       */
#define IVORY_FEP_COMM_AREA_PMA          UINT32_C(0x00041000) /* #o001010000         */
#define IVORY_SYSCOM_AREA_PMA            UINT32_C(0x00041100) /* #o001010400         */
#define IVORY_NIL_PMA                    UINT32_C(0x00041200) /* #o001011000         */
#define IVORY_T_PMA                      UINT32_C(0x00041208) /* #o001011010         */

/* Standard XL1200 / UX1200S Main RAM Limit & Expansion Memory Boards #0-#2 */
#define IVORY_MERLIN_MAX_CONTIG_RAM_WORDS UINT32_C(0x00800000) /* 8 MegaWords (4 x 2 MW IFEP probes) */
#define IVORY_MERLIN_MAX_MAIN_RAM_WORDS   IVORY_MERLIN_MAX_CONTIG_RAM_WORDS
#define IVORY_MERLIN_EXP_BANK_STEP_WORDS  UINT32_C(0x00400000) /* 4 MegaWords IFEP expansion step    */
#define IVORY_MERLIN_MAX_EXP_BANK_WORDS   UINT32_C(0x10000000) /* 256 MegaWords per expansion slot   */
#define IVORY_MERLIN_MAX_TOTAL_RAM_MW     776U                 /* 8 MW Main + 3 x 256 MW Expansion   */
#define IVORY_MERLIN_NUM_MEM_BANKS        4U                   /* 0=Main, 1=Mem0, 2=Mem1, 3=Mem2     */

/* Merlin-II Expansion Memory Boards #0-#2 (configuration.lisp:195-232) */
#define MERLIN_MEM_BOARD0_BASE_PMA        UINT32_C(0x10000000) /* 256 MW aperture (Memory Board #0)  */
#define MERLIN_MEM_BOARD1_BASE_PMA        UINT32_C(0x20000000) /* 256 MW aperture (Memory Board #1)  */
#define MERLIN_MEM_BOARD2_BASE_PMA        UINT32_C(0x30000000) /* 256 MW aperture (Memory Board #2)  */
#define MERLIN_MEM_EXP_END_PMA            UINT32_C(0x3FFFFFFF)

/* Merlin-II Read-Only ECO Register (0x0A000008, io-register-definitions.lisp:45-53) */
#define MERLIN_ECO_DEFAULT                UINT32_C(0xFFF5FFF1) /* Main=1, Mem0..2=0xFFF, IO0=5       */
#define MERLIN_ECO_MEM0_SHIFT             4U
#define MERLIN_ECO_MEM1_SHIFT             8U
#define MERLIN_ECO_MEM2_SHIFT             12U
#define MERLIN_ECO_IO0_SHIFT              16U
#define MERLIN_ECO_IO1_SHIFT              20U
#define MERLIN_ECO_IO2_SHIFT              24U
#define MERLIN_ECO_NIBBLE_PRESENT         UINT32_C(0x1)
#define MERLIN_ECO_IO_NIBBLE_PRESENT      UINT32_C(0x5)
#define MERLIN_ECO_NIBBLE_ABSENT          UINT32_C(0xF)

/*
 * Merlin-II Mother-Board & I/O Board 0 Physical Memory Addresses (DTP-PHYSICAL-ADDRESS)
 * Ground truth: genera-original/sys.sct/i-sys/{io-register-definitions.lisp,
 *               console.lisp, wired-screen.lisp, merlin-scsi-hardware.lisp,
 *               vme-defs.lisp, i-clocks.lisp}, serial/channel-defs.lisp
 */
#define MERLIN_TIMER_BASE_PMA            UINT32_C(0x08000000) /* 16 words            */
#define MERLIN_NVRAM_BASE_PMA            UINT32_C(0x09000000) /* #o01100000000 (2KB) */
#define MERLIN_NVRAM_TOD_CONTROL_PMA     UINT32_C(0x090007F8) /* #o01100003770       */
#define MERLIN_NVRAM_TOD_SECONDS_PMA     UINT32_C(0x090007F9)
#define MERLIN_NVRAM_TOD_MINUTES_PMA     UINT32_C(0x090007FA)
#define MERLIN_NVRAM_TOD_HOURS_PMA       UINT32_C(0x090007FB)
#define MERLIN_NVRAM_TOD_DAY_PMA         UINT32_C(0x090007FC)
#define MERLIN_NVRAM_TOD_DATE_PMA        UINT32_C(0x090007FD)
#define MERLIN_NVRAM_TOD_MONTH_PMA       UINT32_C(0x090007FE)
#define MERLIN_NVRAM_TOD_YEAR_PMA        UINT32_C(0x090007FF)

#define MERLIN_LEDS_PMA                  UINT32_C(0x0A000000) /* #o01200000000       */
/* Merlin-II On-Board Memory Cache Control Register (sysdef.lisp:2147-2163) */
#define MERLIN_CACHE_CTRL_PMA            UINT32_C(0x0A000004) /* #o01200000004       */
#define MERLIN_CACHE_MODE_MASK           UINT32_C(0x03)
#define MERLIN_CACHE_MODE_RESERVED       0U
#define MERLIN_CACHE_MODE_INST_ENABLED   1U
#define MERLIN_CACHE_MODE_ENABLED        2U
#define MERLIN_CACHE_MODE_DISABLED       3U
#define MERLIN_CACHE_DIAG_MODE_BIT       UINT32_C(0x04)
#define MERLIN_CACHE_CLEAR_TAGS_BIT      UINT32_C(0x08)

#define MERLIN_VME_TIMEOUT_PMA           UINT32_C(0x0A000008)
#define MERLIN_IRQ_REG_PMA               UINT32_C(0x0A00000C) /* %merlin-ii-interrupt*/

/* Merlin I/O Board 0 (64 KW DMA SRAM + SCN68562 DUSCC + 8237 DMAC + WD33C93 + VRAM) */
#define MERLIN_IO_BOARD0_BASE_PMA        UINT32_C(0x40000000) /* #o10000000000       */
#define MERLIN_IO_SRAM_WORDS             UINT32_C(0x00010000) /* 64 KWords           */
#define MERLIN_SERIAL_DMA_BUF_BASE_PMA   UINT32_C(0x40004200) /* + #o41000           */
#define MERLIN_SERIAL_DMA_BUF_WORDS      UINT32_C(0x00000E00) /* #o7000 words        */
#define MERLIN_SCSI_IO_BUF_BASE_PMA      UINT32_C(0x40005000) /* + #o50000           */
#define MERLIN_SCSI_IO_BUF_WORDS         UINT32_C(0x00002000) /* #o20000 words       */
#define MERLIN_IO0_MAC_MIRROR_PMA        UINT32_C(0x41008000) /* 6-byte MAC mirror   */

#define MERLIN_ESDI_CABLE_STATUS_PMA     UINT32_C(0x44014000) /* #o10400240000 RO    */
#define MERLIN_SERIAL_CTRL_PMA           UINT32_C(0x44014800) /* #o10400244000       */
#define MERLIN_SCSI_CTRL_PMA             UINT32_C(0x44015000) /* #o10400250000       */
#define MERLIN_ESDI_CTRL_PMA             UINT32_C(0x44015800) /* #o10400254000 R/W   */
#define MERLIN_IO0_ID_ROM_BASE_PMA       UINT32_C(0x44016000) /* Primary I/O 0 IDROM */
#define MERLIN_IO0_ID_ROM_SIZE           32U                  /* 32-byte ID ROM      */
#define MERLIN_ESDI_IRQ_PMA              UINT32_C(0x44016800) /* #o10400264000 R/W   */
#define MERLIN_DUSCC_WRITE_PMA           UINT32_C(0x44017000) /* #o10400270000       */
#define MERLIN_DUSCC_READ_PMA            UINT32_C(0x44017100) /* #o10400270400       */
#define MERLIN_DMAC_WRITE_PMA            UINT32_C(0x44017200) /* #o10400271000       */
#define MERLIN_DMAC_READ_PMA             UINT32_C(0x44017300) /* #o10400271400       */
#define MERLIN_SCSI_POLL_WRITE_PMA       UINT32_C(0x44017800) /* #o10400274000       */
#define MERLIN_SCSI_POLL_READ_PMA        UINT32_C(0x44017900) /* #o10400274400       */
#define MERLIN_ESDI_START_WRAP_PMA       UINT32_C(0x44018000) /* #o10400300000       */
#define MERLIN_ESDI_OVERRUN_PMA          UINT32_C(0x44018800) /* #o10400304000       */
#define MERLIN_ESDI_TRIGGER_PMA          UINT32_C(0x44019000) /* #o10400310000       */
#define MERLIN_ESDI_DMA_COUNTER_PMA      UINT32_C(0x44019800) /* #o10400314000       */
#define MERLIN_SCSI_START_WRAP_PMA       UINT32_C(0x4401A000) /* #o10400320000       */
#define MERLIN_SCSI_OVERRUN_PMA          UINT32_C(0x4401A800) /* #o10400324000       */
#define MERLIN_SCSI_TRIGGER_PMA          UINT32_C(0x4401B000) /* #o10400330000       */
#define MERLIN_SCSI_DMA_COUNTER_PMA      UINT32_C(0x4401B800) /* #o10400334000       */
#define MERLIN_ESDI_DP8466_BASE_PMA      UINT32_C(0x44020000) /* #o10400400000 DP8466*/
#define MERLIN_ESDI_DP8466_REGS          UINT32_C(0x40)
#define MERLIN_VIDEO_VPOS_PMA            UINT32_C(0x44024000) /* #o10400440000       */
#define MERLIN_ESDI_IFACE_PMA            UINT32_C(0x44028000) /* #o10400500000 R/W   */
#define MERLIN_VIDEO_CTRL_PMA            UINT32_C(0x4402C000) /* #o10400540000       */
#define ETH_82586_CTRL_INHIBIT_RESET     UINT32_C(0x80)       /* <7>: 0=reset, 1=run */
#define ETH_82586_CTRL_CA                UINT32_C(0x40)       /* <6>: 1->0 CA pulse  */
#define ETH_82586_CTRL_INHIBIT_LOOPBACK  UINT32_C(0x20)       /* <5>: 0=ext loopback */
#define MERLIN_VIDEO_SCN2674_DATA_PMA    UINT32_C(0x4402D000) /* #o10400550000 SCN2674 IR port  */
#define MERLIN_VIDEO_SCN2674_CTRL_PMA    UINT32_C(0x4402D001) /* #o10400550001 SCN2674 cmd port */
#define MERLIN_ESDI_HEAD_SEL_PMA         UINT32_C(0x44030000) /* #o10400600000 W     */
/* Legacy aliases preserved for source compatibility (real IC is Signetics SCN2674 AVDC) */
#define MERLIN_VIDEO_8158_DATA_PMA       MERLIN_VIDEO_SCN2674_DATA_PMA
#define MERLIN_VIDEO_8158_CTRL_PMA       MERLIN_VIDEO_SCN2674_CTRL_PMA
#define MERLIN_VRAM_BASE_PMA             UINT32_C(0x48000000) /* 64 KW real / 512 KW backing */

/* Merlin I/O Boards 1 & 2 (Slots 1 & 2, 0x5xxxxxxx & 0x6xxxxxxx) & VME / VIC068 */
#define MERLIN_IO_BOARD1_BASE_PMA        UINT32_C(0x50000000)
#define MERLIN_IO_BOARD1_END_PMA         UINT32_C(0x5FFFFFFF)
#define MERLIN_IO1_MAC_MIRROR_PMA        UINT32_C(0x51008000)
#define MERLIN_IO1_ID_ROM_BASE_PMA       UINT32_C(0x54016000)
#define MERLIN_IO_BOARD2_BASE_PMA        UINT32_C(0x60000000)
#define MERLIN_IO_BOARD2_END_PMA         UINT32_C(0x6FFFFFFF)
#define MERLIN_IO2_MAC_MIRROR_PMA        UINT32_C(0x61008000)
#define MERLIN_IO2_ID_ROM_BASE_PMA       UINT32_C(0x64016000)
#define MERLIN_VME_SLAVE_BUF_BASE_PMA    UINT32_C(0x80000000) /* 256 KW Merlin-II Slave Buffer  */
#define MERLIN_VME_SLAVE_BUF_WORDS       UINT32_C(0x00040000) /* 0x80000000..0x8003FFFF         */
#define MERLIN_VIC068_BASE_PMA           UINT32_C(0x88000000)
#define MERLIN_VME_SLAVE_TRIGGER_PMA     UINT32_C(0x88000000) /* Merlin-II VME slave trigger    */
#define MERLIN_VME_DIRECT_AM_PMA         UINT32_C(0x88000040) /* Direct AM: A31:30, ASIZ, FC    */
#define MERLIN_VME_POLLED_DATA_PMA       UINT32_C(0x88000080) /* Shuffled: 0x88/98/A8/B8_000080 */
#define MERLIN_VME_POLLED_WRITE_PMA      UINT32_C(0x880000C0) /* Polled VME write request addr  */
#define MERLIN_VME_POLLED_READ_PMA       UINT32_C(0x88000100) /* Polled VME read / IACK request */
#define MERLIN_VME_POLLED_AM_PMA         UINT32_C(0x88000140) /* <15:14>SIZ, <13>IA, <12>MWB    */
#define MERLIN_VME_VIC_BASE_PMA          UINT32_C(0x88000200) /* VIC068 regs: 0x88000200..0x2FF */
#define MERLIN_VME_VIC_ICR1_PMA          UINT32_C(0x88000201) /* VIC068 VME IRQ1 ICR            */
#define MERLIN_VME_VIC_ICR2_PMA          UINT32_C(0x88000202) /* VIC068 VME IRQ2 ICR            */
#define MERLIN_VME_VIC_ICR3_PMA          UINT32_C(0x88000203) /* VIC068 VME IRQ3 ICR            */
#define MERLIN_VME_VIC_ICR4_PMA          UINT32_C(0x88000204) /* VIC068 VME IRQ4 ICR            */
#define MERLIN_VME_VIC_ICR5_PMA          UINT32_C(0x88000205) /* VIC068 VME IRQ5 ICR            */
#define MERLIN_VME_VIC_ICR6_PMA          UINT32_C(0x88000206) /* VIC068 VME IRQ6 ICR            */
#define MERLIN_VME_VIC_ICR7_PMA          UINT32_C(0x88000207) /* VIC068 VME IRQ7 ICR            */
#define MERLIN_VME_VIC_LIVBR_PMA         UINT32_C(0x88000215) /* VIC068 Local IRQ Vector Base   */
#define MERLIN_VME_VIC_AMOD_PMA          UINT32_C(0x8800022D) /* VIC068 Address Modifier reg    */
#define MERLIN_VME_VIC_BESR_PMA          UINT32_C(0x8800022E) /* VIC068 Bus Error Status reg    */
#define MERLIN_VME_CTL0_BASE_PMA         UINT32_C(0x80000000) /* Legacy alias for Slave Buf     */
#define MERLIN_VME_CTL1_BASE_PMA         UINT32_C(0x8FF80000) /* Merlin-I (XL400) VME control   */
#define MERLIN_VME_DIRECT_BASE_PMA       UINT32_C(0xC0000000) /* 0xC0000000..0xFFFFFFFF direct  */

/* Merlin-II VMEbus Shuffle Modes (<29:28> of Direct / Polled-Data PMA, vme-defs.lisp:423-426) */
#define VME_SHUFFLE_NONE                 0U
#define VME_SHUFFLE_BYTES                1U
#define VME_SHUFFLE_NIBBLES              2U
#define VME_SHUFFLE_BITS                 3U

/* VIC068 Bus Error Status Register (0x8800022E) & Reserved Vectors */
#define VIC_BESR_VME_TIMEOUT             UINT32_C(0x10)       /* <4> VMEbus timeout             */
#define VIC_BESR_VME_BERR                UINT32_C(0x20)       /* <5> VMEbus BERR* signalled     */
#define VIC_BESR_MASK_GENERA             UINT32_C(0x6F)       /* vme-bus.lisp:553 error mask    */
#define VME_RESERVED_SLAVE_VECTOR        UINT32_C(0x5F)       /* interrupts.lisp:1332           */

/* VME Address Space Masks (for VmeDeviceOps slot registration) */
#define VME_ASPACE_A32                   UINT8_C(0x01)
#define VME_ASPACE_A24                   UINT8_C(0x02)
#define VME_ASPACE_A16                   UINT8_C(0x04)
#define VME_ASPACE_ANY                   UINT8_C(0x07)

/*
 * Univision UDC-3400 VMEbus Color Graphics Board (16 MiB A32 window)
 * Ground truth: genera-original/sys.sct/color/{univision.lisp,univision-82786.lisp,
 *               imach-common-color.lisp,vme-color.lisp}
 */
#define VME_UNIVISION_DEFAULT_BASE       UINT32_C(0x90000000)
#define VME_UNIVISION_WINDOW_SIZE        UINT32_C(0x01000000) /* 16 MiB (4 MW)          */
#define UNIVISION_BOARD_ID               UINT32_C(0xC000)     /* Status<31:16> = 0xC000 */
#define UNIVISION_FB_STRIDE_PIXELS       2048U
#define UNIVISION_FB_MAX_HEIGHT          1024U
#define UNIVISION_DEFAULT_WIDTH          1280U
#define UNIVISION_DEFAULT_HEIGHT         1024U
#define UNIVISION_DEFAULT_IRQ_LEVEL      4U
#define UNIVISION_DEFAULT_IRQ_VECTOR     UINT8_C(0x90)        /* Never 0x5F             */

/* UDC-3400 VME byte offsets within the 16 MiB window */
#define UNIVISION_REG_STATUS             UINT32_C(0x000000)
#define UNIVISION_REG_INT_VECTOR         UINT32_C(0x000004)
#define UNIVISION_REG_CONTROL            UINT32_C(0x000008)
#define UNIVISION_REG_PLANE_MASK         UINT32_C(0x00000C)
#define UNIVISION_REG_RED_LUT            UINT32_C(0x000100)
#define UNIVISION_REG_GREEN_LUT          UINT32_C(0x000110)
#define UNIVISION_REG_BLUE_LUT           UINT32_C(0x000120)
#define UNIVISION_RAMDAC_ADDR_OFF        UINT32_C(0x00)
#define UNIVISION_RAMDAC_DATA_OFF        UINT32_C(0x04)
#define UNIVISION_RAMDAC_CTRL_OFF        UINT32_C(0x08)
#define UNIVISION_RAMDAC_OVL_OFF         UINT32_C(0x0C)
#define UNIVISION_BT458_CR_READ_MASK     0x04U
#define UNIVISION_BT458_CR_BLINK_MASK    0x05U
#define UNIVISION_BT458_CR_COMMAND       0x06U
#define UNIVISION_BT458_CR_TEST          0x07U
#define UNIVISION_BT458_CMD_RAM_ENABLE   UINT8_C(0x40)        /* CR6<6>: palette RAM en */
#define UNIVISION_BT458_CMD_OVL_MASK     UINT8_C(0x03)        /* CR6<1:0>: ovl planes   */
#define UNIVISION_REG_82786_BASE         UINT32_C(0x000200)
#define UNIVISION_REG_82786_SIZE         UINT32_C(0x000040)
#define UNIVISION_82786_BIU_CTRL         UINT32_C(0x000204)
#define UNIVISION_82786_REFRESH_CTRL     UINT32_C(0x000206)
#define UNIVISION_82786_VRAM_CTRL        UINT32_C(0x000208)
#define UNIVISION_82786_DISP_PRIO        UINT32_C(0x00020A)
#define UNIVISION_82786_GP_PRIO          UINT32_C(0x00020C)
#define UNIVISION_82786_EXT_PRIO         UINT32_C(0x00020E)
#define UNIVISION_82786_OPCODE           UINT32_C(0x000220)
#define UNIVISION_82786_LINK_L           UINT32_C(0x000222)
#define UNIVISION_82786_LINK_H           UINT32_C(0x000224)
#define UNIVISION_82786_STATUS           UINT32_C(0x000226)
#define UNIVISION_82786_PC_L             UINT32_C(0x000228)
#define UNIVISION_82786_PC_H             UINT32_C(0x00022A)
#define UNIVISION_82786_STAT_POLL        UINT16_C(0x0080)     /* #o200: GP halted/idle  */
#define UNIVISION_OVERLAY_0_OFFSET       UINT32_C(0x100000)   /* 256 KiB, 1bpp (:bit)   */
#define UNIVISION_OVERLAY_1_OFFSET       UINT32_C(0x140000)   /* 256 KiB, 1bpp (:bit)   */
#define UNIVISION_OVERLAY_SIZE           UINT32_C(0x040000)
#define UNIVISION_DLIST_OFFSET           UINT32_C(0x180000)   /* 512 KiB 82786 DL SRAM  */
#define UNIVISION_DLIST_SIZE             UINT32_C(0x080000)
#define UNIVISION_FB_OFFSET              UINT32_C(0x800000)   /* 8 MiB Main Framebuffer */
#define UNIVISION_FB_SIZE                UINT32_C(0x800000)

/* UDC-3400 Status Register (+0x000000) bitfields */
#define UNIVISION_STATUS_INT_ENB         (UINT32_C(1) << 1)
#define UNIVISION_STATUS_INT             (UINT32_C(1) << 2)
#define UNIVISION_STATUS_VIDEO_ENB       (UINT32_C(1) << 5)
#define UNIVISION_STATUS_786_RESET       (UINT32_C(1) << 8)
#define UNIVISION_STATUS_VBLANK          (UINT32_C(1) << 9)   /* Sticky; write-1-clear  */
#define UNIVISION_STATUS_ID_SHIFT        16U
#define UNIVISION_STATUS_ID_MASK         UINT32_C(0xFFFF0000)

/* UDC-3400 Control Register (+0x000008) bitfields */
#define UNIVISION_CTRL_VSB_ENB           (UINT32_C(1) << 1)
#define UNIVISION_CTRL_BURST             (UINT32_C(1) << 3)
#define UNIVISION_CTRL_ZOOM_SHIFT        4U
#define UNIVISION_CTRL_ZOOM_MASK         UINT32_C(0x000000F0)
#define UNIVISION_CTRL_XMODE             (UINT32_C(1) << 10)  /* 1=8bpp idx, 0=24/32bpp */
#define UNIVISION_CTRL_BUFSEL_SHIFT      12U
#define UNIVISION_CTRL_BUFSEL_MASK       UINT32_C(0x0000F000)

/*
 * IVPV Paravirtual VMEbus Board — Wave 1B Idle Yield (1 KiB A32 window)
 * Reference: docs/genera-pv.md (Section 2.2)
 * Placed at upper VME A32 0xFE000000 (above XL1200 0xFAC00000 and Solstice
 * 0xFD000000 VME slave buffers, below System 63 FrameThrower probe 0xFE100000
 * and A24/A16 0xFF000000) so FrameThrower CCU at 0x00000000 coexists cleanly.
 * Register offsets are VME byte offsets (= Ivory word_offset * 4).
 */
#define VME_IVPV_DEFAULT_BASE            UINT32_C(0xFE000000)
#define VME_IVPV_WINDOW_SIZE             UINT32_C(0x00000400) /* 1 KiB (256 words)      */
#define IVPV_MAGIC                       UINT32_C(0x49565056) /* 'IVPV' (pos fixnum)    */
#define IVPV_VERSION                     UINT32_C(0x00010000) /* Major 1, Minor 0       */
#define IVPV_DEFAULT_IRQ_VECTOR          UINT8_C(0x60)        /* Never 0x5F             */
#define IVPV_IDLE_MIN_US                 UINT32_C(1)
#define IVPV_IDLE_MAX_US                 UINT32_C(100000)

/* IVPV feature & control bits */
#define PV_FEAT_IDLE_YIELD               (UINT32_C(1) << 0)
#define PV_CTRL_ENABLE                   (UINT32_C(1) << 0)
#define PV_CTRL_IDLE_EN                  (UINT32_C(1) << 2)

/* IVPV VME byte register offsets (word_offset * 4) */
#define PV_REG_MAGIC                     UINT32_C(0x0000)     /* word 0x00 (RO)         */
#define PV_REG_VERSION                   UINT32_C(0x0004)     /* word 0x01 (RO)         */
#define PV_REG_FEATURES                  UINT32_C(0x0008)     /* word 0x02 (RO)         */
#define PV_REG_CTRL                      UINT32_C(0x000C)     /* word 0x03 (RW)         */
#define PV_REG_IRQ_STATUS                UINT32_C(0x0010)     /* word 0x04 (RW1C)       */
#define PV_REG_IRQ_MASK                  UINT32_C(0x0014)     /* word 0x05 (RW)         */
#define PV_REG_IRQ_VECTOR                UINT32_C(0x0018)     /* word 0x06 (RW)         */
#define PV_REG_HOST_MONO_LO              UINT32_C(0x001C)     /* word 0x07 (RO)         */
#define PV_REG_HOST_MONO_HI              UINT32_C(0x0020)     /* word 0x08 (RO)         */
#define PV_REG_IDLE_YIELD                UINT32_C(0x0040)     /* word 0x10 (WO)         */
#define PV_REG_IDLE_COUNT                UINT32_C(0x0044)     /* word 0x11 (RO)         */

/*
 * Merlin-II Processor Configuration Register (emulator diagnostic view;
 * preserved for ABI v4 struct layout stability)
 */
typedef union MerlinProcessorConfigReg {
    uint32_t raw;
    struct {
        uint32_t _unused0             : 4;  /* <3:0>                             */
        uint32_t board_eco_jumper     : 4;  /* <7:4>  %%PROCESSOR-CONFIG-ECO     */
        uint32_t board_revision       : 4;  /* <11:8> %%PROCESSOR-CONFIG-REV     */
        uint32_t clock_period_code    : 4;  /* <15:12>                           */
        uint32_t console_present_l    : 1;  /* <16>   0 = Monochrome console present */
        uint32_t vme_syscon           : 1;  /* <17>   1 = VME system controller  */
        uint32_t _unused1             : 14; /* <31:18>                           */
    } bits;
} MerlinProcessorConfigReg;

/*
 * Merlin-II Processor Control Register (emulator diagnostic view;
 * preserved for ABI v4 struct layout stability)
 */
typedef union MerlinProcessorControlReg {
    uint32_t raw;
    struct {
        uint32_t ivory_halt           : 1;  /* <0>    Halt Ivory clock/sequencer */
        uint32_t ivory_reset          : 1;  /* <1>    Assert Ivory reset         */
        uint32_t cbus_reset           : 1;  /* <2>    Reset C-Bus devices        */
        uint32_t vme_sysreset         : 1;  /* <3>    Assert VME SYSRESET*       */
        uint32_t bus_lock             : 1;  /* <4>    Lock B-Bus/VME             */
        uint32_t step_clock           : 1;  /* <5>    Single-step Ivory clock    */
        uint32_t quad_latch_select    : 2;  /* <7:6>  4-word block word select   */
        uint32_t run_light            : 1;  /* <8>    Front-panel / board LED    */
        uint32_t disable_cache        : 1;  /* <9>    Disable board cache        */
        uint32_t fast_clock_enable    : 1;  /* <10>   Select fast processor clk  */
        uint32_t led_segments         : 8;  /* <18:11> Diagnostic 7-seg LED      */
        uint32_t _unused              : 13; /* <31:19>                           */
    } bits;
} MerlinProcessorControlReg;

/*
 * Merlin-II Interrupt Status Register (MERLIN_IRQ_REG_PMA = #x0A00000C)
 * Source: genera-original/sys.sct/i-sys/io-register-definitions.lisp:92-112
 */
typedef union MerlinInterruptControlReg {
    uint32_t raw;
    struct {
        uint32_t timer0               : 1;  /* <0>     Timer0 interrupt           */
        uint32_t timer1_2             : 1;  /* <1>     Timer1&2 interrupt         */
        uint32_t vme_lp               : 1;  /* <2>     VME low-priority (MII)     */
        uint32_t vme_hp               : 1;  /* <3>     VME high-priority (MII)    */
        uint32_t vme_bus              : 1;  /* <4>     VME bus interrupt (MI)     */
        uint32_t vme_slave_trigger    : 1;  /* <5>     VME slave trigger (MI)     */
        uint32_t vme_bus_error        : 1;  /* <6>     VME bus error (MI)         */
        uint32_t _spare0              : 1;  /* <7>     Spare                      */
        uint32_t scsi_controller      : 1;  /* <8>     SCSI controller            */
        uint32_t scsi_trigger         : 1;  /* <9>     SCSI trigger               */
        uint32_t scsi_overrun         : 1;  /* <10>    SCSI overrun               */
        uint32_t scsi_reset           : 1;  /* <11>    SCSI reset                 */
        uint32_t esdi_controller      : 1;  /* <12>    ESDI controller            */
        uint32_t esdi_trigger         : 1;  /* <13>    ESDI trigger               */
        uint32_t esdi_overrun         : 1;  /* <14>    ESDI overrun               */
        uint32_t esdi_cable           : 1;  /* <15>    ESDI cable                 */
        uint32_t serial_scc           : 1;  /* <16>    Serial SCN68562 controller */
        uint32_t serial_dmac          : 1;  /* <17>    Serial 8237 DMA            */
        uint32_t net_controller       : 1;  /* <18>    Ethernet controller        */
        uint32_t _spare1              : 1;  /* <19>    Spare                      */
        uint32_t board1_irqs          : 12; /* <31:20> Same as <8:19> for IO bd 1 */
    } bits;
} MerlinInterruptControlReg;

/* ========================================================================== *
 * 6. UX1200S SUN-3 / SUN-4 VMEBUS EMBEDDED LIFE-SUPPORT STRUCTURES           *
 *    Source: genera-original/sun/sun-ux-support/src/{life.h, embed.h}        *
 *            genera-original/sys.sct/embedding/defs.lisp                     *
 * ========================================================================== */

/*
 * Explicit 32-bit types matching the 4-byte per Ivory word VMEbus data view.
 * Each 40-bit Ivory word is exposed as two 32-bit VME areas:
 *   - Data Area (VME byte offset + 0x00000000): 32-bit pointer/data (<31:0>)
 *   - Tag  Area (VME byte offset + 0x04000000): 8-bit tag/CDR in bits <7:0>
 */
typedef int32_t  EmbPtr;
typedef int32_t  EmbWord;
typedef uint32_t uEmbWord;
typedef uint32_t EmbSignalMask;
typedef int32_t  EmbBoolean;

#define EMB_NULL_PTR                     ((EmbPtr)(-1))
#define EMB_COMM_AREA_IVORY_PMA          UINT32_C(0xF8000100) /* Unmapped word 0x100 */
#define EMB_COMM_AREA_VME_DATA_BYTE_OFF  UINT32_C(0x00000400) /* 0x100 * 4 bytes     */
#define EMB_COMM_AREA_VME_TAG_BYTE_OFF   UINT32_C(0x04000400) /* + 64 MB tag offset  */
#define EMB_VME_TAG_AREA_BYTE_OFFSET     UINT32_C(0x04000000)

/* Magic identifier: 'EMBD' (0x454D4244 in big-endian Sun 68k/SPARC memory) */
#define EMB_COMM_AREA_IDENTIFIER_BE      UINT32_C(0x454D4244) /* 'EMBD' */
#define EMB_COMM_AREA_IDENTIFIER_LE      UINT32_C(0x44424D45) /* 'DBME' */

typedef enum EmbHostType {
    EMB_HOST_SUN_3        = 2,
    EMB_HOST_SUN_4        = 3
} EmbHostType;

typedef enum EmbBoardType {
    EMB_BOARD_UX          = 2 /* Merlin-II UX400S / UX1200S VMEbus board */
} EmbBoardType;

typedef enum EmbFepStatus {
    EMB_FEP_NOT_PRESENT = 0,
    EMB_FEP_IDLE        = 1, /* FEP command loop waiting for input */
    EMB_FEP_HALTED      = 2, /* Halted inside FEP                  */
    EMB_FEP_RUNNING     = -1 /* Lisp (Genera) is running           */
} EmbFepStatus;

typedef enum EmbChannelType {
    EMB_CHAN_DISK           = 1,
    EMB_CHAN_CONSOLE        = 2,
    EMB_CHAN_NETWORK        = 3,
    EMB_CHAN_RPC            = 4,
    EMB_CHAN_SCCS           = 5,
    EMB_CHAN_COLD_LOAD      = 6,
    EMB_CHAN_HOST_FILE      = 7,
    EMB_CHAN_MESSAGE        = 8
} EmbChannelType;

/*
 * Embedded Communication Area Header (`struct EmbCommArea`, embed.h:84-169)
 * Resides at physical Ivory word address 0x00000100 (VMA 0xF8000100).
 * Every field is a 32-bit word (`int32_t` / `uint32_t`).
 */
typedef struct EmbCommArea {
    EmbWord       identifier;                  /* 0x00: 'EMBD'                   */
    EmbWord       version;                     /* 0x01: Protocol version (1)     */
    EmbWord       system_type;                 /* 0x02: EmbHostType (2=Sun3,3=Sun4) */
    EmbWord       number_of_slots;             /* 0x03                           */
    EmbWord       comm_memory_size;            /* 0x04: Size in Ivory words      */
    EmbWord       genera_version;              /* 0x05                           */
    EmbWord       osf_version_major;           /* 0x06                           */
    EmbWord       osf_version_minor;           /* 0x07                           */
    EmbWord       life_version_major;          /* 0x08                           */
    EmbWord       life_version_minor;          /* 0x09                           */
    EmbPtr        channel_table;               /* 0x0A: EmbPtr to first channel  */
    EmbPtr        console_channel;             /* 0x0B: EmbPtr to console chan   */
    EmbPtr        cold_load_channel;           /* 0x0C: EmbPtr to cold-load chan */
    EmbPtr        command_channel;             /* 0x0D: EmbPtr to message chan   */
    EmbWord       virtual_memory_size;         /* 0x0E                           */
    EmbWord       world_load_size;             /* 0x0F                           */
    EmbWord       bad_memory_map;              /* 0x10                           */
    uEmbWord      host_buffer_start;           /* 0x11                           */
    uEmbWord      host_buffer_size;            /* 0x12                           */
    uEmbWord      fep_buffer_start;            /* 0x13                           */
    uEmbWord      fep_buffer_size;             /* 0x14                           */
    uEmbWord      guest_buffer_start;          /* 0x15                           */
    uEmbWord      guest_buffer_size;           /* 0x16                           */
    EmbWord       fep_status;                  /* 0x17: EmbFepStatus in low 8b   */
    EmbWord       ivory_Spy_command;           /* 0x18                           */
    EmbWord       ivory_spy_status;            /* 0x19                           */
    EmbSignalMask host_to_guest_signals;       /* 0x1A: Guest wakeup bitmask     */
    EmbSignalMask live_host_to_guest_signals;  /* 0x1B                           */
    EmbSignalMask guest_to_host_signals;       /* 0x1C: Host wakeup bitmask      */
    EmbSignalMask live_guest_to_host_signals;  /* 0x1D                           */
    EmbWord       software_interrupt_vector;   /* 0x1E                           */
    EmbWord       poll_thread_attrs;           /* 0x1F                           */
    EmbWord       clock_signal_number;         /* 0x20                           */
    EmbWord       clock_interval;              /* 0x21: Microseconds             */
    EmbWord       run_lights;                  /* 0x22: Run-light bar bitmap     */
    EmbWord       reset_requestCount;          /* 0x23                           */
    EmbWord       restart_applications_count;  /* 0x24                           */
    EmbWord       stop_time;                   /* 0x25                           */
    EmbWord       elapsed_time;                /* 0x26                           */
    EmbWord       guest_status;                /* 0x27                           */
    EmbWord       board_type;                  /* 0x28: EmbBoardType (2=UX)      */
    EmbWord       board_serial_number;         /* 0x29                           */
    EmbWord       board_major_version;         /* 0x2A                           */
    EmbWord       board_minor_version;         /* 0x2B                           */
    EmbWord       spy_block;                   /* 0x2C                           */
    EmbWord       _pad0;                       /* 0x2D                           */
    uEmbWord      mac_ether_addr0;             /* 0x2E                           */
    uEmbWord      mac_ether_addr1;             /* 0x2F                           */
    EmbWord       use_signal_locks;            /* 0x30                           */
    EmbWord       signal_lock;                 /* 0x31                           */
    EmbWord       enable_guest_to_host_signals;/* 0x32                           */
} EmbCommArea;

/* Common Embedded Channel Prefix (`struct EmbChannel`, embed.h:204-210) */
typedef struct EmbChannel {
    EmbWord type;              /* EmbChannelType                       */
    EmbWord unit;              /* Logical unit number                  */
    EmbPtr  next;              /* EmbPtr to next EmbChannel (-1 = end) */
    EmbWord guest_to_host_sig; /* Signal bit index (0..31)             */
    EmbWord host_to_guest_sig; /* Signal bit index (0..31)             */
} EmbChannel;

/* Lockless Unidirectional Queue Header (`struct EmbQueue`, embed.h:221-230) */
typedef struct EmbQueue {
    EmbWord element_size;      /* Element size in bytes (0 = variable) */
    EmbWord queue_size;        /* Buffer size in bytes                 */
    EmbWord put_index;         /* Producer write index                 */
    EmbWord take_index;        /* Consumer read index                  */
    EmbWord signal;            /* Signal number (-1 if none)           */
    EmbWord lock;              /* Spinlock flag                        */
    EmbWord buffer[1];         /* Variable-length data array           */
} EmbQueue;

/* Embedded Disk Channel & Command Structures (`embed.h:250-349`) */
typedef struct EmbDiskChannel {
    EmbChannel chan;                /* +0..4: type = EMB_CHAN_DISK (1) */
    EmbWord    number_of_cylinders; /* +5                              */
    EmbWord    number_of_heads;     /* +6                              */
    EmbWord    number_of_sectors;   /* +7                              */
    uEmbWord   flags;               /* +8                              */
    EmbPtr     command_queue;       /* +9                              */
    EmbPtr     status_queue;        /* +10                             */
    EmbPtr     error_queue;         /* +11                             */
} EmbDiskChannel;

typedef struct EmbDiskAddressPair {
    EmbPtr   address;               /* Physical Ivory word address     */
    EmbWord  n_words;               /* Word count (multiples of 256)   */
} EmbDiskAddressPair;

typedef struct EmbDiskCommand {
    EmbWord            result;         /* Completion status (0 = OK)   */
    EmbWord            op;             /* 1=Read, 2=Write, 3=Reset     */
    EmbWord            cylinder;
    EmbWord            head;
    EmbWord            sector;
    EmbWord            n_addresses;
    EmbDiskAddressPair addresses[1];
} EmbDiskCommand;

/* Embedded Network Channel & Packet Structures (`embed.h:445-510`) */
typedef struct EmbNetChannel {
    EmbChannel chan;                        /* +0..4: type = EMB_CHAN_NETWORK (3) */
    EmbWord    status;                      /* +5                                 */
    uEmbWord   host_address0;               /* +6: 48-bit MAC high                */
    uEmbWord   host_address1;               /* +7: 48-bit MAC low                 */
    EmbWord    n_transmit_failures;         /* +8                                 */
    EmbWord    n_receive_failures;          /* +9                                 */
    EmbPtr     guest_to_host_queue;         /* +10: TX queue                      */
    EmbPtr     guest_to_host_return_queue;  /* +11: TX free return queue          */
    EmbPtr     host_to_guest_supply_queue;  /* +12: RX empty supply queue         */
    EmbPtr     host_to_guest_queue;         /* +13: RX filled queue               */
} EmbNetChannel;

typedef struct EmbNetPacket {
    EmbWord  status;
    EmbWord  n_bytes;
    uEmbWord data[380];                     /* 1520 bytes (4 bytes/word)          */
} EmbNetPacket;

/* Embedded Cold Load Channel (`embed.h:590-690`) */
typedef struct EmbColdLoadChannel {
    EmbChannel chan;                        /* +0..4: type = EMB_CHAN_COLD_LOAD   */
    EmbPtr     command_queue;               /* +5: Guest -> Host drawing commands */
    EmbPtr     keyboard_queue;              /* +6: Host -> Guest key/mouse input  */
    EmbWord    display_width;               /* +7                                 */
    EmbWord    display_height;              /* +8                                 */
    EmbWord    character_width;             /* +9                                 */
    EmbWord    character_height;            /* +10                                */
    EmbWord    progress_numerator;          /* +11                                */
    EmbWord    progress_denominator;        /* +12                                */
    EmbWord    progress_string_length;      /* +13                                */
    EmbWord    progress_string[10];         /* +14..23: 40-char status string     */
    EmbBoolean is_selected;                 /* +24                                */
    EmbWord    command_history_top;         /* +25                                */
} EmbColdLoadChannel;

#if defined(__STDC_VERSION__) && (__STDC_VERSION__ >= 201112L)
_Static_assert(sizeof(IvoryWord) == 8, "IvoryWord union must be 8 bytes");
_Static_assert(sizeof(IvoryHalfwordInstr) == 4, "IvoryHalfwordInstr must be 4 bytes");
_Static_assert(sizeof(IvoryControlRegister) == 4, "IvoryControlRegister must be 4 bytes");
_Static_assert(sizeof(IvoryPhtEntry) == 16, "IvoryPhtEntry must be 16 bytes (2 LispWords)");
_Static_assert(sizeof(EmbCommArea) == 51 * 4, "EmbCommArea must be 51 32-bit words");
_Static_assert(offsetof(EmbCommArea, enable_guest_to_host_signals) == 0x32 * 4,
               "EmbCommArea.enable_guest_to_host_signals must be at word offset 0x32");
#endif

#ifdef __cplusplus
}
#endif

#endif /* IVORY_HW_H */
