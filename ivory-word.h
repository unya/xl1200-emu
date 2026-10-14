/*
 * Here is a C11 `union` (`ivory_word_t`) modeling a 40-bit Symbolics Ivory word stored in the lower 40 bits (`<39:0>`) of a little-endian `uint64_t`, along with its companion 5-byte physical EPROM/disk representation:
 */

#include <stdint.h>
#include <stddef.h>
#include <assert.h>

#pragma pack(push, 1)

/**
 * Canonical 40-bit Symbolics Ivory Word (in-register / host memory layout).
 * Assumes a Little-Endian host (x86_64 / ARM64) where bitfields are allocated
 * from bit 0 (LSB) upward to bit 63 (MSB).
 *
 * Bit Layout:
 *   <31:0>  : 32-bit Payload (Data / Immediate / VMA / PMA / Even+Odd<13:0>)
 *   <37:32> : 6-bit Data Type (DTP tag, 0o00..0o77)
 *   <39:38> : 2-bit CDR Code (0=Next, 1=Nil, 2=Normal, 3=Jump)
 *   <63:40> : 24-bit Unused / Zero-extended host padding
 */
typedef union ivory_word {
    /* 1. Raw 64-bit integer and byte array access */
    uint64_t raw;
    uint8_t  bytes[8];

    /* 2. Standard Tagged Word (Unsigned 32-bit payload / pointer) */
    struct {
        uint64_t data     : 32; /* <31:0>  32-bit pointer, VMA, PMA, or payload */
        uint64_t dtp      : 6;  /* <37:32> 6-bit DataType tag (0o00..0o77)      */
        uint64_t cdr      : 2;  /* <39:38> 2-bit CdrCode (Next/Nil/Normal/Jump) */
        uint64_t _pad     : 24; /* <63:40> Reserved / zero padding              */
    } tagged;

    /* 3. Signed Fixnum / Immediate Integer (DTP = 0o10) */
    struct {
        int32_t  value;         /* <31:0>  32-bit two's-complement signed int   */
        uint32_t dtp      : 6;  /* <37:32> 0o10 (DTP-FIXNUM)                    */
        uint32_t cdr      : 2;  /* <39:38> 2-bit CdrCode                        */
        uint32_t _pad     : 24; /* <63:40>                                      */
    } fixnum;

    /* 4. IEEE-754 Single-Precision Float (DTP = 0o11) */
    struct {
        union {
            float f32;          /* <31:0>  IEEE-754 single float value          */
            struct {
                uint32_t mantissa : 23; /* <22:0>  Fraction                     */
                uint32_t exponent : 8;  /* <30:23> Biased exponent              */
                uint32_t sign     : 1;  /* <31>    Sign bit                     */
            };
        };
        uint32_t dtp      : 6;  /* <37:32> 0o11 (DTP-SINGLE-FLOAT)              */
        uint32_t cdr      : 2;  /* <39:38> 2-bit CdrCode                        */
        uint32_t _pad     : 24; /* <63:40>                                      */
    } single_float;

    /* 5. Packed Halfword Instruction Pair (DTP = 0o60..0o77)
     *    Two 18-bit halfwords occupy <35:0>.
     *    Note that Odd<17:14> (bits <35:32>) are stored in the low 4 bits of DTP!
     *    Bits <37:36> are always 0b11 (making DTP = 0o60..0o77).
     *    When cdr == 3 (CdrJump), only the Even halfword is executed.
     */
    struct {
        uint64_t even_raw : 18; /* <17:0>  Even 18-bit instruction halfword     */
        uint64_t odd_raw  : 18; /* <35:18> Odd 18-bit instruction halfword      */
        uint64_t is_inst  : 2;  /* <37:36> Always 0b11 (tags 0o60..0o77)        */
        uint64_t cdr      : 2;  /* <39:38> 3 (CdrJump) = single Even-only word  */
        uint64_t _pad     : 24; /* <63:40>                                      */
    } packed_inst;

    /* 6. Packed Instructions — Decoded Operand Mode (FP / LP / SP / Immediate) */
    struct {
        /* Even Halfword (<17:0>) */
        uint64_t even_offset : 8;  /* <7:0>   8-bit offset or immediate         */
        uint64_t even_mode   : 2;  /* <9:8>   0=FP, 1=LP, 2=SP(0=pop), 3=Imm    */
        uint64_t even_opcode : 8;  /* <17:10> 8-bit macroinstruction opcode     */
        /* Odd Halfword (<35:18>) */
        uint64_t odd_offset  : 8;  /* <25:18> 8-bit offset or immediate         */
        uint64_t odd_mode    : 2;  /* <27:26> 0=FP, 1=LP, 2=SP(0=pop), 3=Imm    */
        uint64_t odd_opcode  : 8;  /* <35:28> 8-bit macroinstruction opcode     */
        /* Tag top bits & CDR */
        uint64_t is_inst     : 2;  /* <37:36> 0b11                              */
        uint64_t cdr         : 2;  /* <39:38> CdrCode                           */
        uint64_t _pad        : 24; /* <63:40>                                   */
    } inst_operand;

    /* 7. Packed Instructions — Decoded 10-Bit Signed Branch Displacement Mode */
    struct {
        int64_t  even_disp   : 10; /* <9:0>   Signed 10-bit halfword PC offset  */
        uint64_t even_opcode : 8;  /* <17:10> Branch / Loop opcode              */
        int64_t  odd_disp    : 10; /* <27:18> Signed 10-bit halfword PC offset  */
        uint64_t odd_opcode  : 8;  /* <35:28> Branch / Loop opcode              */
        uint64_t is_inst     : 2;  /* <37:36> 0b11                              */
        uint64_t cdr         : 2;  /* <39:38> CdrCode                           */
        uint64_t _pad        : 24; /* <63:40>                                   */
    } inst_branch;

    /* 8. Fullword Call Starter Instruction (DTP = 0o50..0o57) */
    struct {
        uint64_t target_addr : 32; /* <31:0>  Callee entry VMA / indirect addr  */
        uint64_t odd_entry   : 1;  /* <32>    0=Even entry, 1=Odd entry         */
        uint64_t call_kind   : 1;  /* <33>    0=Compiled, 1=Indirect/Generic    */
        uint64_t prefetch    : 1;  /* <34>    1=Prefetch variant (0o54..0o57)   */
        uint64_t dtp_hi      : 3;  /* <37:35> Always 0b101 (0o50..0o57)         */
        uint64_t cdr         : 2;  /* <39:38> CdrCode (sequential :start-call!) */
        uint64_t _pad        : 24; /* <63:40>                                   */
    } fullword_call;

    /* 9. Virtual Memory Address (VMA) & Paging Breakdown (256 words/page) */
    struct {
        uint64_t page_offset : 8;  /* <7:0>   Word offset within 256-word page  */
        uint64_t vpage_low   : 19; /* <26:8>  Page index within 128MW window    */
        uint64_t zone        : 5;  /* <31:27> Zone (31 = 0b11111 = VMA==PMA)    */
        uint64_t dtp         : 6;  /* <37:32> Pointer DTP (Locative/List/etc.)  */
        uint64_t cdr         : 2;  /* <39:38> CdrCode                           */
        uint64_t _pad        : 24; /* <63:40>                                   */
    } vma;

    /* 10. Program Counter Word (DTP-EVEN-PC = 0o46, DTP-ODD-PC = 0o47) */
    struct {
        uint64_t word_addr   : 32; /* <31:0>  Instruction word VMA              */
        uint64_t phase_odd   : 1;  /* <32>    0=Even (0o46), 1=Odd (0o47)       */
        uint64_t pc_tag_hi   : 5;  /* <37:33> 0b10011 (0o46 >> 1)               */
        uint64_t cdr         : 2;  /* <39:38> CdrCode                           */
        uint64_t _pad        : 24; /* <63:40>                                   */
    } pc;

    /* 11. Symbolics Character Object (DTP-CHARACTER = 0o13) */
    struct {
        uint64_t code        : 8;  /* <7:0>   8-bit character code (LispM ASCII)*/
        uint64_t font        : 8;  /* <15:8>  Font index                        */
        uint64_t bits        : 8;  /* <23:16> Control/Meta/Super/Hyper bits     */
        uint64_t _char_rsvd  : 8;  /* <31:24> Extended character / style bits   */
        uint64_t dtp         : 6;  /* <37:32> 0o13 (DTP-CHARACTER)              */
        uint64_t cdr         : 2;  /* <39:38> CdrCode                           */
        uint64_t _pad        : 24; /* <63:40>                                   */
    } character;

    /* 12. Short Array Header Word (DTP-ARRAY-HEADER-SINGLE = 0o40 / etc.) */
    struct {
        uint64_t length          : 15; /* <14:0>  1D element count (< 32768)    */
        uint64_t DisplacedBit    : 1;  /* <15>    Displaced/indirect array      */
        uint64_t Discontiguous   : 1;  /* <16>                                  */
        uint64_t NamedStructure  : 1;  /* <17>    Named structure predicate     */
        uint64_t Spare           : 2;  /* <19:18>                               */
        uint64_t LeaderLength    : 6;  /* <25:20> Number of array leader words  */
        uint64_t ElementType     : 4;  /* <29:26> Array element packing type    */
        uint64_t BytePacking     : 2;  /* <31:30> Sub-word element shift        */
        uint64_t dtp             : 6;  /* <37:32> DTP-ARRAY-HEADER-*            */
        uint64_t cdr             : 2;  /* <39:38> CdrCode                       */
        uint64_t _pad            : 24; /* <63:40>                               */
    } array_header;

    /* 13. Ivory Control Register (CR) Internal Layout */
    struct {
        uint64_t argument_size       : 8; /* <7:0>   nargs + 2 frame header     */
        uint64_t extra_argument      : 1; /* <8>     Lexical closure env pushed */
        uint64_t caller_frame_size   : 8; /* <16:9>  Previous FP -> SP delta    */
        uint64_t apply               : 1; /* <17>    Apply call in progress     */
        uint64_t value_disposition   : 2; /* <19:18> 0=Effect,1=Val,2=Ret,3=Mul */
        uint64_t cleanup_bits        : 3; /* <22:20> Catch/Bind/Unwind active   */
        uint64_t trap_on_exit        : 1; /* <23>    Trace/trap on frame exit   */
        uint64_t trap_mode           : 2; /* <25:24> Emulator/ExtraStack/FEP/.. */
        uint64_t call_started        : 1; /* <26>    Between StartCall & Finish */
        uint64_t cleanup_in_progress : 1; /* <27>                               */
        uint64_t instruction_trace   : 1; /* <28>                               */
        uint64_t call_trace          : 1; /* <29>                               */
        uint64_t sequence_break      : 1; /* <30>    Preemptive scheduler req   */
        uint64_t _cr_high            : 1; /* <31>                               */
        uint64_t dtp                 : 6; /* <37:32> Typically Fixnum (0o10)    */
        uint64_t cdr                 : 2; /* <39:38>                            */
        uint64_t _pad                : 24;/* <63:40>                            */
    } control_reg;

    /* 14. Cold-Load Console Stream Command Word (EmbColdLoadChannel) */
    struct {
        uint64_t param1   : 8;  /* <7:0>   Character or X coordinate            */
        uint64_t param2   : 8;  /* <15:8>  Y coordinate                         */
        uint64_t param3   : 8;  /* <23:16> Attribute / lozenge flag             */
        uint64_t opcode   : 8;  /* <31:24> clsoDrawChar(0), clsoSetCursor(2)... */
        uint64_t dtp      : 6;  /* <37:32>                                      */
        uint64_t cdr      : 2;  /* <39:38>                                      */
        uint64_t _pad     : 24; /* <63:40>                                      */
    } cold_load_op;
} ivory_word_t;

static_assert(sizeof(ivory_word_t) == 8, "ivory_word_t must be 8 bytes");

/**
 * Physical 5-Byte EPROM / 1280-Byte Disk Page Packed Format.
 * On physical EPROMs (115988+115989, Device-PROM, IFEP-Kernel) and FEP disk pages,
 * the tag+CDR byte sits in the middle (Byte 2) of a big-endian 5-byte sequence.
 */
typedef struct ivory_packed_rom_word {
    uint8_t data_31_24;     /* Byte 0: Data<31:24> */
    uint8_t data_23_16;     /* Byte 1: Data<23:16> */
    union {
        uint8_t tag_byte;   /* Byte 2: Raw tag & CDR byte */
        struct {
            uint8_t dtp : 6;/* Bits <5:0>: 6-bit DataType (DTP) */
            uint8_t cdr : 2;/* Bits <7:6>: 2-bit CdrCode        */
        };
    };
    uint8_t data_15_8;      /* Byte 3: Data<15:8>  */
    uint8_t data_7_0;       /* Byte 4: Data<7:0>   */
} ivory_packed_rom_word_t;

static_assert(sizeof(ivory_packed_rom_word_t) == 5, "packed ROM word must be 5 bytes");

#pragma pack(pop)

/* Helper: Unpack 5-byte EPROM/Disk word into canonical 64-bit ivory_word_t */
static inline ivory_word_t ivory_unpack_rom_word(ivory_packed_rom_word_t p) {
    ivory_word_t w = { .raw = 0 };
    w.tagged.data = ((uint32_t)p.data_31_24 << 24) |
                    ((uint32_t)p.data_23_16 << 16) |
                    ((uint32_t)p.data_15_8  << 8)  |
                    ((uint32_t)p.data_7_0);
    w.tagged.dtp  = p.dtp;
    w.tagged.cdr  = p.cdr;
    return w;
}
/*
 * ### Key Architectural Details Captured in the Union
 * 1. **Packed Halfword Overlap (`packed_inst` / `inst_operand` / `inst_branch`)**: Because each halfword instruction is **18 bits** (`2 * 18 = 36` bits total), the Odd instruction's top 4 bits (`<35:32>`, i.e., `odd_opcode<7:4>`) spill out of the 32-bit `data` field into the lower 4 bits of the 6-bit `dtp` tag (`0o60..=0o77`), while `dtp<5:4>` (`<37:36>`) are fixed to `0b11`.
 * 2. **5-Byte Physical Packing (`ivory_packed_rom_word_t`)**: Physical EPROMs and 1280-byte disk sectors interleave `tag_byte` at **Byte +2** (`[b0, b1, tag, b3, b4]`), so `ivory_unpack_rom_word` reassembles the contiguous 40-bit layout before bitfield inspection.
 */
