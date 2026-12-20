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

