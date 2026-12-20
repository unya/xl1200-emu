/*
 * SPDX-License-Identifier: MIT
 *
 * cpu_arm64_neon.c — Generic ARMv8.0-A + AdvSIMD (NEON) Tier Dispatch & Page Decoder
 *
 * Targets the mandatory ARMv8.0-A + AdvSIMD baseline (compatible with Android
 * tablets, ARM64 Linux ELF, and Apple Silicon Mach-O) with zero ARMv8.1+/SVE
 * instructions. Under ISA_MODE=portable (-DIVORY_FORCE_PORTABLE=1) or non-ARM64
 * hosts, ivory_decode_page_neon() compiles cleanly to the scalar C11 fallback.
 *
 * Pure leaf compilation unit with ZERO mutable static globals (.data == 0, .bss == 0).
 *
 * From-scratch C11 implementation documented from:
 *   - emu/include/{ivory_hw.h,ivory_emu.h}
 *   - emu/src/cpu_decode.c & emu/src/cpu_v3_avx2.c
 *   - I_Machine/I-Machine_Architecture_Specification.pdf
 */

#include "emu_os.h"
#include "ivory_emu.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if (defined(__aarch64__) || defined(_M_ARM64)) && !defined(IVORY_FORCE_PORTABLE)
#include <arm_neon.h>

/*
 * Exact 1:1 256-bit mirror of cpu_decode.c's 219 implemented packed opcodes
 * packed into 32 bytes (bit (op & 7) of byte (op >> 3)) for single-instruction
 * vqtbl2q_u8 lookup in ivory_decode_page_neon().
 */
static const uint8_t k_neon_impl_bits[32] = {
    0xFFU, 0x3FU, 0xFFU, 0x7FU, 0xFFU, 0xFFU, 0xFFU, 0xFFU,
    0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xF7U, 0x0FU, 0xFFU,
    0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0x99U,
    0xFFU, 0xFFU, 0xFFU, 0x22U, 0x07U, 0x07U, 0x00U, 0xEFU,
};

/*
 * 64-bit legality bitmask for fullword inline constants (matches ivory_is_fullword_constant()).
 */
static const uint64_t K_NEON_FW_CONST_DTP_MASK =
    ((UINT64_C(1) << 050) - UINT64_C(1)) & ~(
        (UINT64_C(1) << DTP_NULL) |
        (UINT64_C(1) << DTP_MONITOR_FORWARD) |
        (UINT64_C(1) << DTP_HEADER_P) |
        (UINT64_C(1) << DTP_HEADER_I) |
        (UINT64_C(1) << DTP_EXTERNAL_VALUE_CELL_POINTER) |
        (UINT64_C(1) << DTP_ONE_Q_FORWARD) |
        (UINT64_C(1) << DTP_HEADER_FORWARD) |
        (UINT64_C(1) << DTP_ELEMENT_FORWARD) |
        (UINT64_C(1) << DTP_BOUND_LOCATION) |
        (UINT64_C(1) << DTP_LOGIC_VARIABLE) |
        (UINT64_C(1) << DTP_GC_FORWARD));

static const uint64_t K_NEON_NON_NULL_PTR_DTP_MASK =
    (UINT64_C(1) << DTP_MONITOR_FORWARD)              |
    (UINT64_C(1) << DTP_HEADER_P)                     |
    (UINT64_C(1) << DTP_EXTERNAL_VALUE_CELL_POINTER)  |
    (UINT64_C(1) << DTP_ONE_Q_FORWARD)                |
    (UINT64_C(1) << DTP_HEADER_FORWARD)               |
    (UINT64_C(1) << DTP_ELEMENT_FORWARD)              |
    (UINT64_C(1) << DTP_DOUBLE_FLOAT)                 |
    (UINT64_C(1) << DTP_BIGNUM)                       |
    (UINT64_C(1) << DTP_BIG_RATIO)                    |
    (UINT64_C(1) << DTP_COMPLEX)                      |
    (UINT64_C(1) << DTP_SPARE_NUMBER)                 |
    (UINT64_C(1) << DTP_INSTANCE)                     |
    (UINT64_C(1) << DTP_LIST_INSTANCE)                |
    (UINT64_C(1) << DTP_ARRAY_INSTANCE)               |
    (UINT64_C(1) << DTP_STRING_INSTANCE)              |
    (UINT64_C(1) << DTP_NIL)                          |
    (UINT64_C(1) << DTP_LIST)                         |
    (UINT64_C(1) << DTP_ARRAY)                        |
    (UINT64_C(1) << DTP_STRING)                       |
    (UINT64_C(1) << DTP_SYMBOL)                       |
    (UINT64_C(1) << DTP_LOCATIVE)                     |
    (UINT64_C(1) << DTP_LEXICAL_CLOSURE)              |
    (UINT64_C(1) << DTP_DYNAMIC_CLOSURE)              |
    (UINT64_C(1) << DTP_COMPILED_FUNCTION)            |
    (UINT64_C(1) << DTP_GENERIC_FUNCTION)             |
    (UINT64_C(1) << DTP_SPARE_POINTER_1)              |
    (UINT64_C(1) << DTP_SPARE_POINTER_2)              |
    (UINT64_C(1) << DTP_BOUND_LOCATION)               |
    (UINT64_C(1) << DTP_LOGIC_VARIABLE)               |
    (UINT64_C(1) << DTP_EVEN_PC)                      |
    (UINT64_C(1) << DTP_ODD_PC)                       |
    (UINT64_C(1) << DTP_CALL_COMPILED_EVEN)           |
    (UINT64_C(1) << DTP_CALL_COMPILED_ODD)            |
    (UINT64_C(1) << DTP_CALL_INDIRECT)                |
    (UINT64_C(1) << DTP_CALL_GENERIC)                 |
    (UINT64_C(1) << DTP_CALL_COMPILED_EVEN_PREFETCH)  |
    (UINT64_C(1) << DTP_CALL_COMPILED_ODD_PREFETCH)   |
    (UINT64_C(1) << DTP_CALL_INDIRECT_PREFETCH)       |
    (UINT64_C(1) << DTP_CALL_GENERIC_PREFETCH);

static inline bool neon_any_u64(uint64x2_t m) {
    return vmaxvq_u32(vreinterpretq_u32_u64(m)) != 0U;
}

uint8_t ivory_host_select_decode_tier(void) {
    /* AdvSIMD (NEON) is mandatory across all ARMv8.0-A CPUs. */
    return (uint8_t)IVORY_ACCEL_ARM64_NEON_C;
}

uint8_t ivory_host_select_tier(void) {
    const char *env = getenv("IVORY_ACCEL");
    if (env != NULL && env[0] != '\0') {
        if (strcmp(env, "portable") == 0) {
            return (uint8_t)IVORY_ACCEL_PORTABLE64;
        }
        if (strcmp(env, "neon_c") == 0 || strcmp(env, "neon") == 0) {
            return (uint8_t)IVORY_ACCEL_ARM64_NEON_C;
        }
        if (strcmp(env, "arm64_asm") == 0 || strcmp(env, "asm") == 0 ||
            strcmp(env, "auto") == 0) {
#if defined(IVORY_ARM64_NO_ASM)
            return (uint8_t)IVORY_ACCEL_ARM64_NEON_C;
#else
            return (uint8_t)IVORY_ACCEL_ARM64_ASM;
#endif
        }
    }
#if defined(IVORY_ARM64_NO_ASM)
    return (uint8_t)IVORY_ACCEL_ARM64_NEON_C;
#else
    return (uint8_t)IVORY_ACCEL_ARM64_ASM;
#endif
}

void ivory_decode_page_neon(IvoryDecodedPage *dp, uint32_t ppn_tag,
                            const IvoryWord *raw_page,
                            uint32_t zone_oldspace,
                            uint32_t ephemeral_oldspace) {
    if (!dp || !raw_page) {
        return;
    }

    dp->raw_page = raw_page;
    dp->ppn_tag = ppn_tag;

    const IvoryDecodedSlot exit_slot = {
        .handler_id = (uint16_t)HANDLER_PAGE_EXIT,
        .stride     = 0,
        .aux        = 0U,
        .imm        = 0U,
    };
    dp->raw_slots[0]   = exit_slot;
    dp->raw_slots[513] = exit_slot;
    dp->raw_slots[514] = exit_slot;
    dp->raw_slots[515] = exit_slot;

    /* 32-byte register-resident implemented-opcode LUT (single-insn vqtbl2q_u8) */
    const uint8x16x2_t v_impl_lut = {{
        vld1q_u8(&k_neon_impl_bits[0]),
        vld1q_u8(&k_neon_impl_bits[16]),
    }};
    static const uint8_t k_bit_tbl[16] = {
        1U, 2U, 4U, 8U, 16U, 32U, 64U, 128U,
        0U, 0U, 0U, 0U,  0U,  0U,  0U,   0U,
    };
    const uint8x16_t v_bit_tbl = vld1q_u8(k_bit_tbl);
    const uint8x16_t v_0x07_b  = vdupq_n_u8(0x07U);

    const uint64x2_t v_word_mask  = vdupq_n_u64(IVORY_WORD_MASK);
    const uint64x2_t v_hw_mask    = vdupq_n_u64(IVORY_HALFWORD_MASK);
    const uint64x2_t v_ptr_mask   = vdupq_n_u64(IVORY_POINTER_MASK);
    const uint64x2_t v_all1       = vdupq_n_u64(~UINT64_C(0));
    const uint64x2_t v_63         = vdupq_n_u64(63U);
    const uint64x2_t v_47         = vdupq_n_u64(057U); /* packed DTP > 47 (i.e. >= 060) */
    const uint64x2_t v_39         = vdupq_n_u64(047U); /* call starter > 39 (i.e. >= 050) */
    const uint64x2_t v_31         = vdupq_n_u64(31U);
    const uint64x2_t v_3          = vdupq_n_u64(3U);
    const uint64x2_t v_2          = vdupq_n_u64(2U);
    const uint64x2_t v_1          = vdupq_n_u64(1U);
    const uint64x2_t v_0          = vdupq_n_u64(0U);
    const uint64x2_t v_0xFF       = vdupq_n_u64(0xFFU);
    const uint64x2_t v_0xFF00     = vdupq_n_u64(0xFF00U);
    const uint64x2_t v_evcp       = vdupq_n_u64((uint64_t)DTP_EXTERNAL_VALUE_CELL_POINTER);
    const uint64x2_t v_fw_const_m = vdupq_n_u64(K_NEON_FW_CONST_DTP_MASK);

    const uint64x2_t v_op_entry_acc = vdupq_n_u64((uint64_t)OP_ENTRY_REST_ACCEPTED);
    const uint64x2_t v_op_entry_not = vdupq_n_u64((uint64_t)OP_ENTRY_REST_NOT_ACCEPTED);
    const uint64x2_t v_op_push      = vdupq_n_u64((uint64_t)OP_PUSH);
    const uint64x2_t v_op_pop       = vdupq_n_u64((uint64_t)OP_POP);
    const uint64x2_t v_op_movem     = vdupq_n_u64((uint64_t)OP_MOVEM);

    /* Stride constants pre-shifted into slot bits <23:16> */
    const uint64x2_t v_str_p1 = vdupq_n_u64(UINT64_C(0x01) << 16);
    const uint64x2_t v_str_p2 = vdupq_n_u64(UINT64_C(0x02) << 16);
    const uint64x2_t v_str_p3 = vdupq_n_u64(UINT64_C(0x03) << 16);
    const uint64x2_t v_str_m1 = vdupq_n_u64(UINT64_C(0xFF) << 16);

    /* Handler ID constants (bits <15:0>) */
    const uint64x2_t v_h_fw_const    = vdupq_n_u64((uint64_t)HANDLER_FW_PUSH_CONST);
    const uint64x2_t v_h_fw_evcp     = vdupq_n_u64((uint64_t)HANDLER_FW_PUSH_EVCP);
    const uint64x2_t v_h_fw_call_b   = vdupq_n_u64((uint64_t)(HANDLER_FW_CALL_COMPILED_EVEN - DTP_CALL_COMPILED_EVEN));
    const uint64x2_t v_h_trap_fence  = vdupq_n_u64((uint64_t)HANDLER_TRAP_FENCE);
    const uint64x2_t v_h_trap_odd    = vdupq_n_u64((uint64_t)HANDLER_TRAP_ODD_FULLWORD);
    const uint64x2_t v_h_trap_ill    = vdupq_n_u64((uint64_t)HANDLER_TRAP_ILLEGAL_FULLWORD);
    const uint64x2_t v_h_trap_unimp  = vdupq_n_u64((uint64_t)HANDLER_TRAP_UNIMP_OPCODE);
    const uint64x2_t v_h_trap_tt     = vdupq_n_u64((uint64_t)HANDLER_TRAP_FETCH_TRANSPORT);
    const uint64x2_t v_h_push_fp     = vdupq_n_u64((uint64_t)HANDLER_PUSH_FP);
    const uint64x2_t v_h_push_sp_pop = vdupq_n_u64((uint64_t)HANDLER_PUSH_SP_POP);
    const uint64x2_t v_h_pop_fp      = vdupq_n_u64((uint64_t)HANDLER_POP_FP);
    const uint64x2_t v_h_movem_fp    = vdupq_n_u64((uint64_t)HANDLER_MOVEM_FP);

    const bool tt_active         = (ppn_tag & IVORY_DCACHE_TT_FLAG) != 0U;
    const bool z0_all_old        = (zone_oldspace & 1U) != 0U;
    const uint64x2_t v_ptr_dtp_m = vdupq_n_u64(K_NEON_NON_NULL_PTR_DTP_MASK);
    const uint64x2_t v_zone_os   = vdupq_n_u64((uint64_t)zone_oldspace);
    const uint64x2_t v_eph_os    = vdupq_n_u64((uint64_t)ephemeral_oldspace);

    IvoryDecodedSlot *slots = DPAGE_SLOTS(dp);

    for (uint32_t w = 0U; w < IVORY_SNAP_PAGE_WORDS; w += 2U) {
        uint64x2_t vwords = vandq_u64(vld1q_u64((const uint64_t *)&raw_page[w]), v_word_mask);

        uint64x2_t v_seq = vshrq_n_u64(vwords, 38);
        uint64x2_t v_dtp = vandq_u64(vshrq_n_u64(vwords, 32), v_63);
        uint64x2_t v_hwe = vandq_u64(vwords, v_hw_mask);
        uint64x2_t v_hwo = vandq_u64(vshrq_n_u64(vwords, 18), v_hw_mask);
        uint64x2_t v_ope = vshrq_n_u64(v_hwe, 10);
        uint64x2_t v_opo = vshrq_n_u64(v_hwo, 10);

        uint64x2_t m_fence  = vceqq_u64(v_seq, v_1);
        uint64x2_t m_cdr2   = vceqq_u64(v_seq, v_2);
        uint64x2_t m_cdr3   = vceqq_u64(v_seq, v_3);
        uint64x2_t m_packed = vcgtq_u64(v_dtp, v_47);

        uint64x2_t m_packed_ok = vbicq_u64(m_packed, m_fence);
        uint64x2_t m_fw_ok     = vbicq_u64(v_all1, vorrq_u64(m_packed, m_fence));

        /* Lookup all 4 opcodes (2 Even + 2 Odd) via single-instruction vqtbl2q_u8 */
        uint64x2_t v_op_idx = vorrq_u64(v_ope, vshlq_n_u64(v_opo, 8));
        uint8x16_t v_op_b   = vreinterpretq_u8_u64(v_op_idx);
        uint8x16_t v_bytes  = vqtbl2q_u8(v_impl_lut, vshrq_n_u8(v_op_b, 3));
        uint8x16_t v_bmask  = vqtbl1q_u8(v_bit_tbl, vandq_u8(v_op_b, v_0x07_b));
        uint64x2_t v_hit    = vreinterpretq_u64_u8(vandq_u8(v_bytes, v_bmask));

        uint64x2_t m_e_unimp = vandq_u64(m_packed_ok, vceqq_u64(vandq_u64(v_hit, v_0xFF), v_0));
        uint64x2_t m_o_unimp = vandq_u64(m_packed_ok, vceqq_u64(vandq_u64(v_hit, v_0xFF00), v_0));

        /* Packed strides (pre-shifted into bits <23:16>) */
        uint64x2_t v_estr = vbslq_u64(m_cdr2, v_str_m1, vbslq_u64(m_cdr3, v_str_p2, v_str_p1));
        uint64x2_t v_ostr = vbslq_u64(m_cdr2, v_str_m1, vbslq_u64(m_cdr3, v_str_p3, v_str_p1));

        /* --- Build Packed Even slot (+ Wave 3.2 addressing-mode specialization) --- */
        uint64x2_t v_mode_e = vandq_u64(vshrq_n_u64(v_hwe, 8), v_3);
        uint64x2_t v_off_e  = vandq_u64(v_hwe, v_0xFF);
        uint64x2_t m_sp_e   = vandq_u64(vceqq_u64(v_mode_e, v_2), vceqq_u64(v_off_e, v_0));
        uint64x2_t m_ea_e   = vbicq_u64(v_all1, vorrq_u64(vceqq_u64(v_mode_e, v_3), m_sp_e));
        uint64x2_t m_push_e = vceqq_u64(v_ope, v_op_push);
        uint64x2_t m_pop_e  = vandq_u64(vceqq_u64(v_ope, v_op_pop), m_ea_e);
        uint64x2_t m_mov_e  = vandq_u64(vceqq_u64(v_ope, v_op_movem), m_ea_e);

        uint64x2_t v_hid_e = v_ope;
        v_hid_e = vbslq_u64(m_push_e, vaddq_u64(v_h_push_fp, v_mode_e), v_hid_e);
        v_hid_e = vbslq_u64(vandq_u64(m_push_e, m_sp_e), v_h_push_sp_pop, v_hid_e);
        v_hid_e = vbslq_u64(m_pop_e, vaddq_u64(v_h_pop_fp, v_mode_e), v_hid_e);
        v_hid_e = vbslq_u64(m_mov_e, vaddq_u64(v_h_movem_fp, v_mode_e), v_hid_e);
        v_hid_e = vbslq_u64(m_e_unimp, v_h_trap_unimp, v_hid_e);

        /* Pre-pair ENTRY (0176/0177) max_args = hw_o & 0xFF into aux */
        uint64x2_t m_entry = vorrq_u64(vceqq_u64(v_ope, v_op_entry_acc),
                                       vceqq_u64(v_ope, v_op_entry_not));
        uint64x2_t v_aux_e = vbslq_u64(m_entry, vandq_u64(v_hwo, v_0xFF), v_mode_e);
        v_aux_e            = vbslq_u64(m_e_unimp, v_ope, v_aux_e);
        uint64x2_t v_even  = vorrq_u64(
            vorrq_u64(v_hid_e, v_estr),
            vorrq_u64(vshlq_n_u64(v_aux_e, 24), vshlq_n_u64(v_hwe, 32)));

        /* --- Build Packed Odd slot (+ Wave 3.2 addressing-mode specialization) --- */
        uint64x2_t v_mode_o = vandq_u64(vshrq_n_u64(v_hwo, 8), v_3);
        uint64x2_t v_off_o  = vandq_u64(v_hwo, v_0xFF);
        uint64x2_t m_sp_o   = vandq_u64(vceqq_u64(v_mode_o, v_2), vceqq_u64(v_off_o, v_0));
        uint64x2_t m_ea_o   = vbicq_u64(v_all1, vorrq_u64(vceqq_u64(v_mode_o, v_3), m_sp_o));
        uint64x2_t m_push_o = vceqq_u64(v_opo, v_op_push);
        uint64x2_t m_pop_o  = vandq_u64(vceqq_u64(v_opo, v_op_pop), m_ea_o);
        uint64x2_t m_mov_o  = vandq_u64(vceqq_u64(v_opo, v_op_movem), m_ea_o);

        uint64x2_t v_hid_o = v_opo;
        v_hid_o = vbslq_u64(m_push_o, vaddq_u64(v_h_push_fp, v_mode_o), v_hid_o);
        v_hid_o = vbslq_u64(vandq_u64(m_push_o, m_sp_o), v_h_push_sp_pop, v_hid_o);
        v_hid_o = vbslq_u64(m_pop_o, vaddq_u64(v_h_pop_fp, v_mode_o), v_hid_o);
        v_hid_o = vbslq_u64(m_mov_o, vaddq_u64(v_h_movem_fp, v_mode_o), v_hid_o);
        v_hid_o = vbslq_u64(m_o_unimp, v_h_trap_unimp, v_hid_o);

        uint64x2_t v_aux_o = vbslq_u64(m_o_unimp, v_opo, v_mode_o);
        uint64x2_t v_odd   = vorrq_u64(
            vorrq_u64(v_hid_o, v_ostr),
            vorrq_u64(vshlq_n_u64(v_aux_o, 24), vshlq_n_u64(v_hwo, 32)));

        /* --- Overlay Fullword slots (m_fw_ok) --- */
        if (neon_any_u64(m_fw_ok)) {
            int64x2_t v_neg_dtp = vnegq_s64(vreinterpretq_s64_u64(v_dtp));
            uint64x2_t m_fw_call  = vandq_u64(vcgtq_u64(v_dtp, v_39), m_fw_ok);
            uint64x2_t m_fw_evcp  = vandq_u64(vceqq_u64(v_dtp, v_evcp), m_fw_ok);
            uint64x2_t m_fw_cbit  = vceqq_u64(
                vandq_u64(vshlq_u64(v_fw_const_m, v_neg_dtp), v_1), v_1);
            uint64x2_t m_fw_const = vandq_u64(m_fw_cbit, m_fw_ok);
            uint64x2_t m_fw_ill   = vbicq_u64(
                m_fw_ok, vorrq_u64(vorrq_u64(m_fw_call, m_fw_evcp), m_fw_const));

            uint64x2_t v_fw_hid = v_h_trap_ill;
            v_fw_hid = vbslq_u64(m_fw_const, v_h_fw_const, v_fw_hid);
            v_fw_hid = vbslq_u64(m_fw_evcp, v_h_fw_evcp, v_fw_hid);
            v_fw_hid = vbslq_u64(m_fw_call, vaddq_u64(v_dtp, v_h_fw_call_b), v_fw_hid);

            uint64x2_t v_fw_str = vbslq_u64(m_cdr2, v_str_m1, v_str_p2);
            v_fw_str            = vbslq_u64(m_fw_ill, v_0, v_fw_str);

            uint64x2_t v_payload = vandq_u64(vwords, v_ptr_mask);
            uint64x2_t v_dtp_aux = vshlq_n_u64(v_dtp, 24);
            uint64x2_t v_fw_even = vorrq_u64(
                vorrq_u64(v_fw_hid, v_fw_str),
                vorrq_u64(v_dtp_aux, vshlq_n_u64(v_payload, 32)));
            uint64x2_t v_fw_odd  = vorrq_u64(v_h_trap_odd, v_dtp_aux);

            v_even = vbslq_u64(m_fw_ok, v_fw_even, v_even);
            v_odd  = vbslq_u64(m_fw_ok, v_fw_odd, v_odd);
        }

        /* --- Overlay Fence slots (CDR=1: overrides both packed & fullword) --- */
        if (neon_any_u64(m_fence)) {
            uint64x2_t v_fence_slot = vorrq_u64(v_h_trap_fence, vshlq_n_u64(v_dtp, 24));
            v_even = vbslq_u64(m_fence, v_fence_slot, v_even);
            v_odd  = vbslq_u64(m_fence, v_fence_slot, v_odd);
        }

        /* --- Overlay Fetch Transport Trap slots (highest priority, matches cpu_step_internal) --- */
        if (tt_active) {
            uint64x2_t m_non_packed = vbicq_u64(v_all1, m_packed);
            if (neon_any_u64(m_non_packed)) {
                int64x2_t v_neg_dtp = vnegq_s64(vreinterpretq_s64_u64(v_dtp));
                uint64x2_t m_ptr = vandq_u64(
                    vceqq_u64(vandq_u64(vshlq_u64(v_ptr_dtp_m, v_neg_dtp), v_1), v_1),
                    m_non_packed);
                if (neon_any_u64(m_ptr)) {
                    uint64x2_t v_ptr  = vandq_u64(vwords, v_ptr_mask);
                    uint64x2_t v_zone = vshrq_n_u64(v_ptr, 27);
                    uint64x2_t m_z31  = vceqq_u64(v_zone, v_31);
                    uint64x2_t m_z0   = vceqq_u64(v_zone, v_0);
                    int64x2_t v_neg_z = vnegq_s64(vreinterpretq_s64_u64(v_zone));
                    uint64x2_t m_zold = vceqq_u64(
                        vandq_u64(vshlq_u64(v_zone_os, v_neg_z), v_1), v_1);
                    uint64x2_t m_eph;
                    if (z0_all_old) {
                        m_eph = v_all1;
                    } else {
                        uint64x2_t v_level = vandq_u64(vshrq_n_u64(v_ptr, 21), v_31);
                        uint64x2_t v_half  = vandq_u64(vshrq_n_u64(v_ptr, 26), v_1);
                        int64x2_t v_neg_lv = vnegq_s64(vreinterpretq_s64_u64(v_level));
                        uint64x2_t v_ebit  = vandq_u64(vshlq_u64(v_eph_os, v_neg_lv), v_1);
                        m_eph = vceqq_u64(v_ebit, v_half);
                    }
                    uint64x2_t m_old = vbicq_u64(
                        vorrq_u64(vandq_u64(m_z0, m_eph), vbicq_u64(m_zold, m_z0)),
                        m_z31);
                    uint64x2_t m_tt = vandq_u64(m_ptr, m_old);
                    if (neon_any_u64(m_tt)) {
                        uint64x2_t v_tt_slot = vorrq_u64(v_h_trap_tt, vshlq_n_u64(v_dtp, 24));
                        v_even = vbslq_u64(m_tt, v_tt_slot, v_even);
                        v_odd  = vbslq_u64(m_tt, v_tt_slot, v_odd);
                    }
                }
            }
        }

        /* Interleave 2 Even + 2 Odd slots -> 4 contiguous IvoryDecodedSlots (single ST2) */
        uint64x2x2_t v_out = {{ v_even, v_odd }};
        vst2q_u64((uint64_t *)&slots[2U * w], v_out);
    }

    ivory_decode_fuse_superinsns(dp);
}

#else /* !(defined(__aarch64__) || defined(_M_ARM64)) || defined(IVORY_FORCE_PORTABLE) */

void ivory_decode_page_neon(IvoryDecodedPage *dp, uint32_t ppn_tag,
                            const IvoryWord *raw_page,
                            uint32_t zone_oldspace,
                            uint32_t ephemeral_oldspace) {
    ivory_decode_page_scalar(dp, ppn_tag, raw_page, zone_oldspace, ephemeral_oldspace);
}

#endif /* (__aarch64__ || _M_ARM64) && !IVORY_FORCE_PORTABLE */
