/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_disasm.c — From-Scratch 40-Bit Ivory Rev 4/4A Instruction Disassembler
 *
 * Host-shell only (SHELL_SRCS). Shares the exact lowercase hyphenated mnemonic
 * table and canonical S-expression surface syntax with tools/ivasm/.
 */

#include "ivory_disasm.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

typedef enum IvoryDisasmFmt {
    DFMT_SPARE = 0,       /* Unassigned opcode hole: raw 10-bit immediate */
    DFMT_ADDR_SIGNED,     /* Format 1: FP/LP/SP-pop/SP/signed int8 imm */
    DFMT_ADDR_UNSIGNED,   /* Format 1: FP/LP/SP-pop/SP/unsigned uint8 imm */
    DFMT_ADDR_ONLY,       /* Format 1: address operand (still prints imm if raw) */
    DFMT_BRANCH,          /* Format 2: signed 10-bit halfword PC-relative offset */
    DFMT_BYTE_LDB,        /* Format 3: 10-bit LDB byte spec (rot = (32 - pos) & 31) */
    DFMT_BYTE_DPB,        /* Format 3: 10-bit DPB byte spec (pos directly) */
    DFMT_ENTRY,           /* Format 4: entry-rest-accepted / entry-rest-not-accepted */
    DFMT_FINISH_CALL,     /* Format 3: finish-call-n / apply / tos (disp<9:8>, count<7:0>) */
    DFMT_MEM_READ,        /* Format 3: memory-read / block-n-read (cycle<9:6>, flags<5:2>) */
    DFMT_INTERNAL_REG,    /* Format 3: read/write-internal-register (10-bit reg no) */
    DFMT_CATCH_OPEN,      /* Format 3: catch-open (10-bit flags) */
    DFMT_IMM10,           /* Format 3: generic 10-bit immediate (type-member, coproc, hack) */
    DFMT_NO_OPERAND       /* Zero-operand when imm10==0; preserves non-zero imm10 losslessly */
} IvoryDisasmFmt;

typedef struct IvoryOpcodeDesc {
    const char    *name;
    IvoryDisasmFmt fmt;
} IvoryOpcodeDesc;

static const IvoryOpcodeDesc k_opcodes[256] = {
    [OP_CAR]                                           = { "car",                                           DFMT_ADDR_UNSIGNED },
    [OP_CDR]                                           = { "cdr",                                           DFMT_ADDR_UNSIGNED },
    [OP_ENDP]                                          = { "endp",                                          DFMT_ADDR_UNSIGNED },
    [OP_SETUP_1D_ARRAY]                                = { "setup-1d-array",                                DFMT_ADDR_UNSIGNED },
    [OP_SETUP_FORCE_1D_ARRAY]                          = { "setup-force-1d-array",                          DFMT_ADDR_UNSIGNED },
    [OP_BIND_LOCATIVE]                                 = { "bind-locative",                                 DFMT_ADDR_UNSIGNED },
    [OP_RESTORE_BINDING_STACK]                         = { "restore-binding-stack",                         DFMT_ADDR_UNSIGNED },
    [OP_EPHEMERALP]                                    = { "ephemeralp",                                    DFMT_ADDR_UNSIGNED },

    [OP_START_CALL]                                    = { "start-call",                                    DFMT_ADDR_SIGNED   },
    [OP_JUMP]                                          = { "jump",                                          DFMT_ADDR_UNSIGNED },
    [OP_TAG]                                           = { "tag",                                           DFMT_ADDR_UNSIGNED },
    [OP_DEREFERENCE]                                   = { "dereference",                                   DFMT_ADDR_UNSIGNED },
    [OP_LOGIC_TAIL_TEST]                               = { "logic-tail-test",                               DFMT_ADDR_UNSIGNED },
    [OP_PROC_BREAKPOINT]                               = { "proc-breakpoint",                               DFMT_NO_OPERAND    },

    [OP_PUSH_LEXICAL_VAR_0]                            = { "push-lexical-var-0",                            DFMT_ADDR_UNSIGNED },
    [OP_PUSH_LEXICAL_VAR_1]                            = { "push-lexical-var-1",                            DFMT_ADDR_UNSIGNED },
    [OP_PUSH_LEXICAL_VAR_2]                            = { "push-lexical-var-2",                            DFMT_ADDR_UNSIGNED },
    [OP_PUSH_LEXICAL_VAR_3]                            = { "push-lexical-var-3",                            DFMT_ADDR_UNSIGNED },
    [OP_PUSH_LEXICAL_VAR_4]                            = { "push-lexical-var-4",                            DFMT_ADDR_UNSIGNED },
    [OP_PUSH_LEXICAL_VAR_5]                            = { "push-lexical-var-5",                            DFMT_ADDR_UNSIGNED },
    [OP_PUSH_LEXICAL_VAR_6]                            = { "push-lexical-var-6",                            DFMT_ADDR_UNSIGNED },
    [OP_PUSH_LEXICAL_VAR_7]                            = { "push-lexical-var-7",                            DFMT_ADDR_UNSIGNED },
    [OP_BLOCK_0_WRITE]                                 = { "block-0-write",                                 DFMT_ADDR_SIGNED   },
    [OP_BLOCK_1_WRITE]                                 = { "block-1-write",                                 DFMT_ADDR_SIGNED   },
    [OP_BLOCK_2_WRITE]                                 = { "block-2-write",                                 DFMT_ADDR_SIGNED   },
    [OP_BLOCK_3_WRITE]                                 = { "block-3-write",                                 DFMT_ADDR_SIGNED   },
    [OP_ZEROP]                                         = { "zerop",                                         DFMT_ADDR_SIGNED   },
    [OP_MINUSP]                                        = { "minusp",                                        DFMT_ADDR_SIGNED   },
    [OP_PLUSP]                                         = { "plusp",                                         DFMT_ADDR_SIGNED   },

    [OP_TYPE_MEMBER_0]                                 = { "type-member-0",                                 DFMT_IMM10         },
    [OP_TYPE_MEMBER_1]                                 = { "type-member-1",                                 DFMT_IMM10         },
    [OP_TYPE_MEMBER_2]                                 = { "type-member-2",                                 DFMT_IMM10         },
    [OP_TYPE_MEMBER_3]                                 = { "type-member-3",                                 DFMT_IMM10         },
    [OP_TYPE_MEMBER_NO_POP_0]                          = { "type-member-no-pop-0",                          DFMT_IMM10         },
    [OP_TYPE_MEMBER_NO_POP_1]                          = { "type-member-no-pop-1",                          DFMT_IMM10         },
    [OP_TYPE_MEMBER_NO_POP_2]                          = { "type-member-no-pop-2",                          DFMT_IMM10         },
    [OP_TYPE_MEMBER_NO_POP_3]                          = { "type-member-no-pop-3",                          DFMT_IMM10         },
    [OP_LOCATE_LOCALS]                                 = { "locate-locals",                                 DFMT_NO_OPERAND    },
    [OP_CATCH_CLOSE]                                   = { "catch-close",                                   DFMT_NO_OPERAND    },
    [OP_GENERIC_DISPATCH]                              = { "generic-dispatch",                              DFMT_NO_OPERAND    },
    [OP_MESSAGE_DISPATCH]                              = { "message-dispatch",                              DFMT_NO_OPERAND    },
    [OP_CHECK_PREEMPT_REQUEST]                         = { "check-preempt-request",                         DFMT_NO_OPERAND    },
    [OP_PUSH_GLOBAL_LOGIC_VARIABLE]                    = { "push-global-logic-variable",                    DFMT_ADDR_UNSIGNED },
    [OP_NO_OP]                                         = { "no-op",                                         DFMT_NO_OPERAND    },
    [OP_HALT]                                          = { "halt",                                          DFMT_NO_OPERAND    },

    [OP_BRANCH_TRUE]                                   = { "branch-true",                                   DFMT_BRANCH        },
    [OP_BRANCH_TRUE_ELSE_EXTRA_POP]                    = { "branch-true-else-extra-pop",                    DFMT_BRANCH        },
    [OP_BRANCH_TRUE_AND_EXTRA_POP]                     = { "branch-true-and-extra-pop",                     DFMT_BRANCH        },
    [OP_BRANCH_TRUE_EXTRA_POP]                         = { "branch-true-extra-pop",                         DFMT_BRANCH        },
    [OP_BRANCH_TRUE_NO_POP]                            = { "branch-true-no-pop",                            DFMT_BRANCH        },
    [OP_BRANCH_TRUE_AND_NO_POP]                        = { "branch-true-and-no-pop",                        DFMT_BRANCH        },
    [OP_BRANCH_TRUE_ELSE_NO_POP]                       = { "branch-true-else-no-pop",                       DFMT_BRANCH        },
    [OP_BRANCH_TRUE_AND_NO_POP_ELSE_NO_POP_EXTRA_POP]  = { "branch-true-and-no-pop-else-no-pop-extra-pop",  DFMT_BRANCH        },
    [OP_BRANCH_FALSE]                                  = { "branch-false",                                  DFMT_BRANCH        },
    [OP_BRANCH_FALSE_ELSE_EXTRA_POP]                   = { "branch-false-else-extra-pop",                   DFMT_BRANCH        },
    [OP_BRANCH_FALSE_AND_EXTRA_POP]                    = { "branch-false-and-extra-pop",                    DFMT_BRANCH        },
    [OP_BRANCH_FALSE_EXTRA_POP]                        = { "branch-false-extra-pop",                        DFMT_BRANCH        },
    [OP_BRANCH_FALSE_NO_POP]                           = { "branch-false-no-pop",                           DFMT_BRANCH        },
    [OP_BRANCH_FALSE_AND_NO_POP]                       = { "branch-false-and-no-pop",                       DFMT_BRANCH        },
    [OP_BRANCH_FALSE_ELSE_NO_POP]                      = { "branch-false-else-no-pop",                      DFMT_BRANCH        },
    [OP_BRANCH_FALSE_AND_NO_POP_ELSE_NO_POP_EXTRA_POP] = { "branch-false-and-no-pop-else-no-pop-extra-pop", DFMT_BRANCH        },

    [OP_PUSH]                                          = { "push",                                          DFMT_ADDR_SIGNED   },
    [OP_PUSH_N_NILS]                                   = { "push-n-nils",                                   DFMT_ADDR_UNSIGNED },
    [OP_PUSH_ADDRESS_SP_RELATIVE]                      = { "push-address-sp-relative",                      DFMT_ADDR_SIGNED   },
    [OP_PUSH_LOCAL_LOGIC_VARIABLES]                    = { "push-local-logic-variables",                    DFMT_ADDR_UNSIGNED },
    [OP_RETURN_MULTIPLE]                               = { "return-multiple",                               DFMT_ADDR_UNSIGNED },
    [OP_RETURN_KLUDGE]                                 = { "return-kludge",                                 DFMT_ADDR_UNSIGNED },
    [OP_TAKE_VALUES]                                   = { "take-values",                                   DFMT_ADDR_UNSIGNED },
    [OP_UNBIND_N]                                      = { "unbind-n",                                      DFMT_ADDR_UNSIGNED },
    [OP_PUSH_INSTANCE_VARIABLE]                        = { "push-instance-variable",                        DFMT_ADDR_UNSIGNED },
    [OP_PUSH_ADDRESS_INSTANCE_VARIABLE]                = { "push-address-instance-variable",                DFMT_ADDR_UNSIGNED },
    [OP_PUSH_INSTANCE_VARIABLE_ORDERED]                = { "push-instance-variable-ordered",                DFMT_ADDR_UNSIGNED },
    [OP_PUSH_ADDRESS_INSTANCE_VARIABLE_ORDERED]        = { "push-address-instance-variable-ordered",        DFMT_ADDR_UNSIGNED },
    [OP_UNARY_MINUS]                                   = { "unary-minus",                                   DFMT_ADDR_SIGNED   },
    [OP_RETURN_SINGLE]                                 = { "return-single",                                 DFMT_INTERNAL_REG  },
    [OP_MEMORY_READ]                                   = { "memory-read",                                   DFMT_MEM_READ      },
    [OP_MEMORY_READ_ADDRESS]                           = { "memory-read-address",                           DFMT_MEM_READ      },
    [OP_BLOCK_0_READ]                                  = { "block-0-read",                                  DFMT_MEM_READ      },
    [OP_BLOCK_1_READ]                                  = { "block-1-read",                                  DFMT_MEM_READ      },
    [OP_BLOCK_2_READ]                                  = { "block-2-read",                                  DFMT_MEM_READ      },
    [OP_BLOCK_3_READ]                                  = { "block-3-read",                                  DFMT_MEM_READ      },
    [OP_BLOCK_0_READ_SHIFT]                            = { "block-0-read-shift",                            DFMT_MEM_READ      },
    [OP_BLOCK_1_READ_SHIFT]                            = { "block-1-read-shift",                            DFMT_MEM_READ      },
    [OP_BLOCK_2_READ_SHIFT]                            = { "block-2-read-shift",                            DFMT_MEM_READ      },
    [OP_BLOCK_3_READ_SHIFT]                            = { "block-3-read-shift",                            DFMT_MEM_READ      },
    [OP_BLOCK_0_READ_TEST]                             = { "block-0-read-test",                             DFMT_MEM_READ      },
    [OP_BLOCK_1_READ_TEST]                             = { "block-1-read-test",                             DFMT_MEM_READ      },
    [OP_BLOCK_2_READ_TEST]                             = { "block-2-read-test",                             DFMT_MEM_READ      },
    [OP_BLOCK_3_READ_TEST]                             = { "block-3-read-test",                             DFMT_MEM_READ      },
    [OP_FINISH_CALL_N]                                 = { "finish-call-n",                                 DFMT_FINISH_CALL   },
    [OP_FINISH_CALL_N_APPLY]                           = { "finish-call-n-apply",                           DFMT_FINISH_CALL   },
    [OP_FINISH_CALL_TOS]                               = { "finish-call-tos",                               DFMT_FINISH_CALL   },
    [OP_FINISH_CALL_TOS_APPLY]                         = { "finish-call-tos-apply",                         DFMT_FINISH_CALL   },

    [OP_SET_TO_CAR]                                    = { "set-to-car",                                    DFMT_ADDR_ONLY     },
    [OP_SET_TO_CDR]                                    = { "set-to-cdr",                                    DFMT_ADDR_ONLY     },
    [OP_SET_TO_CDR_PUSH_CAR]                           = { "set-to-cdr-push-car",                           DFMT_ADDR_ONLY     },
    [OP_INCREMENT]                                     = { "increment",                                     DFMT_ADDR_ONLY     },
    [OP_DECREMENT]                                     = { "decrement",                                     DFMT_ADDR_ONLY     },
    [OP_POINTER_INCREMENT]                             = { "pointer-increment",                             DFMT_ADDR_ONLY     },
    [OP_SET_CDR_CODE_1]                                = { "set-cdr-code-1",                                DFMT_ADDR_ONLY     },
    [OP_SET_CDR_CODE_2]                                = { "set-cdr-code-2",                                DFMT_ADDR_ONLY     },
    [OP_PUSH_ADDRESS]                                  = { "push-address",                                  DFMT_ADDR_ONLY     },
    [OP_SET_SP_TO_ADDRESS]                             = { "set-sp-to-address",                             DFMT_ADDR_ONLY     },
    [OP_SET_SP_TO_ADDRESS_SAVE_TOS]                    = { "set-sp-to-address-save-tos",                    DFMT_ADDR_ONLY     },
    [OP_READ_INTERNAL_REGISTER]                        = { "read-internal-register",                        DFMT_INTERNAL_REG  },
    [OP_WRITE_INTERNAL_REGISTER]                       = { "write-internal-register",                       DFMT_INTERNAL_REG  },
    [OP_COPROCESSOR_READ]                              = { "coprocessor-read",                              DFMT_IMM10         },
    [OP_COPROCESSOR_WRITE]                             = { "coprocessor-write",                             DFMT_IMM10         },
    [OP_BLOCK_0_READ_ALU]                              = { "block-0-read-alu",                              DFMT_ADDR_UNSIGNED },
    [OP_BLOCK_1_READ_ALU]                              = { "block-1-read-alu",                              DFMT_ADDR_UNSIGNED },
    [OP_BLOCK_2_READ_ALU]                              = { "block-2-read-alu",                              DFMT_ADDR_UNSIGNED },
    [OP_BLOCK_3_READ_ALU]                              = { "block-3-read-alu",                              DFMT_ADDR_UNSIGNED },
    [OP_LDB]                                           = { "ldb",                                           DFMT_BYTE_LDB      },
    [OP_CHAR_LDB]                                      = { "char-ldb",                                      DFMT_BYTE_LDB      },
    [OP_P_LDB]                                         = { "p-ldb",                                         DFMT_BYTE_LDB      },
    [OP_P_TAG_LDB]                                     = { "p-tag-ldb",                                     DFMT_BYTE_LDB      },
    [OP_BRANCH]                                        = { "branch",                                        DFMT_BRANCH        },
    [OP_LOOP_DECREMENT_TOS]                            = { "loop-decrement-tos",                            DFMT_BRANCH        },
    [OP_ENTRY_REST_ACCEPTED]                           = { "entry-rest-accepted",                           DFMT_ENTRY         },
    [OP_ENTRY_REST_NOT_ACCEPTED]                       = { "entry-rest-not-accepted",                       DFMT_ENTRY         },

    [OP_RPLACA]                                        = { "rplaca",                                        DFMT_ADDR_SIGNED   },
    [OP_RPLACD]                                        = { "rplacd",                                        DFMT_ADDR_SIGNED   },
    [OP_MULTIPLY]                                      = { "multiply",                                      DFMT_ADDR_SIGNED   },
    [OP_QUOTIENT]                                      = { "quotient",                                      DFMT_ADDR_SIGNED   },
    [OP_CEILING]                                       = { "ceiling",                                       DFMT_ADDR_SIGNED   },
    [OP_FLOOR]                                         = { "floor",                                         DFMT_ADDR_SIGNED   },
    [OP_TRUNCATE]                                      = { "truncate",                                      DFMT_ADDR_SIGNED   },
    [OP_ROUND]                                         = { "round",                                         DFMT_ADDR_SIGNED   },
    [OP_REMAINDER]                                     = { "remainder",                                     DFMT_ADDR_SIGNED   },
    [OP_RATIONAL_QUOTIENT]                             = { "rational-quotient",                             DFMT_ADDR_SIGNED   },
    [OP_MIN]                                           = { "min",                                           DFMT_ADDR_SIGNED   },
    [OP_MAX]                                           = { "max",                                           DFMT_ADDR_SIGNED   },
    [OP_ALU]                                           = { "alu",                                           DFMT_ADDR_SIGNED   },
    [OP_LOGAND]                                        = { "logand",                                        DFMT_ADDR_SIGNED   },
    [OP_LOGXOR]                                        = { "logxor",                                        DFMT_ADDR_SIGNED   },
    [OP_LOGIOR]                                        = { "logior",                                        DFMT_ADDR_SIGNED   },
    [OP_ROT]                                           = { "rot",                                           DFMT_ADDR_UNSIGNED },
    [OP_LSH]                                           = { "lsh",                                           DFMT_ADDR_UNSIGNED },
    [OP_MULTIPLY_DOUBLE]                               = { "multiply-double",                               DFMT_ADDR_SIGNED   },
    [OP_LSHC_BIGNUM_STEP]                              = { "lshc-bignum-step",                              DFMT_ADDR_UNSIGNED },
    [OP_STACK_BLT]                                     = { "stack-blt",                                     DFMT_ADDR_ONLY     },
    [OP_RGETF]                                         = { "rgetf",                                         DFMT_ADDR_SIGNED   },
    [OP_MEMBER]                                        = { "member",                                        DFMT_ADDR_SIGNED   },
    [OP_ASSOC]                                         = { "assoc",                                         DFMT_ADDR_SIGNED   },
    [OP_POINTER_PLUS]                                  = { "pointer-plus",                                  DFMT_ADDR_SIGNED   },
    [OP_POINTER_DIFFERENCE]                            = { "pointer-difference",                            DFMT_ADDR_SIGNED   },
    [OP_ASH]                                           = { "ash",                                           DFMT_ADDR_SIGNED   },
    [OP_STORE_CONDITIONAL]                             = { "store-conditional",                             DFMT_ADDR_SIGNED   },
    [OP_MEMORY_WRITE]                                  = { "memory-write",                                  DFMT_ADDR_SIGNED   },
    [OP_P_STORE_CONTENTS]                              = { "p-store-contents",                              DFMT_ADDR_SIGNED   },
    [OP_BIND_LOCATIVE_TO_VALUE]                        = { "bind-locative-to-value",                        DFMT_ADDR_SIGNED   },
    [OP_UNIFY]                                         = { "unify",                                         DFMT_ADDR_SIGNED   },

    [OP_POP_LEXICAL_VAR_0]                             = { "pop-lexical-var-0",                             DFMT_ADDR_UNSIGNED },
    [OP_POP_LEXICAL_VAR_1]                             = { "pop-lexical-var-1",                             DFMT_ADDR_UNSIGNED },
    [OP_POP_LEXICAL_VAR_2]                             = { "pop-lexical-var-2",                             DFMT_ADDR_UNSIGNED },
    [OP_POP_LEXICAL_VAR_3]                             = { "pop-lexical-var-3",                             DFMT_ADDR_UNSIGNED },
    [OP_POP_LEXICAL_VAR_4]                             = { "pop-lexical-var-4",                             DFMT_ADDR_UNSIGNED },
    [OP_POP_LEXICAL_VAR_5]                             = { "pop-lexical-var-5",                             DFMT_ADDR_UNSIGNED },
    [OP_POP_LEXICAL_VAR_6]                             = { "pop-lexical-var-6",                             DFMT_ADDR_UNSIGNED },
    [OP_POP_LEXICAL_VAR_7]                             = { "pop-lexical-var-7",                             DFMT_ADDR_UNSIGNED },
    [OP_MOVEM_LEXICAL_VAR_0]                           = { "movem-lexical-var-0",                           DFMT_ADDR_UNSIGNED },
    [OP_MOVEM_LEXICAL_VAR_1]                           = { "movem-lexical-var-1",                           DFMT_ADDR_UNSIGNED },
    [OP_MOVEM_LEXICAL_VAR_2]                           = { "movem-lexical-var-2",                           DFMT_ADDR_UNSIGNED },
    [OP_MOVEM_LEXICAL_VAR_3]                           = { "movem-lexical-var-3",                           DFMT_ADDR_UNSIGNED },
    [OP_MOVEM_LEXICAL_VAR_4]                           = { "movem-lexical-var-4",                           DFMT_ADDR_UNSIGNED },
    [OP_MOVEM_LEXICAL_VAR_5]                           = { "movem-lexical-var-5",                           DFMT_ADDR_UNSIGNED },
    [OP_MOVEM_LEXICAL_VAR_6]                           = { "movem-lexical-var-6",                           DFMT_ADDR_UNSIGNED },
    [OP_MOVEM_LEXICAL_VAR_7]                           = { "movem-lexical-var-7",                           DFMT_ADDR_UNSIGNED },
    [OP_EQUAL_NUMBER]                                  = { "equal-number",                                  DFMT_ADDR_SIGNED   },
    [OP_LESSP]                                         = { "lessp",                                         DFMT_ADDR_SIGNED   },
    [OP_GREATERP]                                      = { "greaterp",                                      DFMT_ADDR_SIGNED   },
    [OP_EQL]                                           = { "eql",                                           DFMT_ADDR_SIGNED   },
    [OP_EQUAL_NUMBER_NO_POP]                           = { "equal-number-no-pop",                           DFMT_ADDR_SIGNED   },
    [OP_LESSP_NO_POP]                                  = { "lessp-no-pop",                                  DFMT_ADDR_SIGNED   },
    [OP_GREATERP_NO_POP]                               = { "greaterp-no-pop",                               DFMT_ADDR_SIGNED   },
    [OP_EQL_NO_POP]                                    = { "eql-no-pop",                                    DFMT_ADDR_SIGNED   },
    [OP_EQ]                                            = { "eq",                                            DFMT_ADDR_SIGNED   },
    [OP_LOGTEST]                                       = { "logtest",                                       DFMT_ADDR_SIGNED   },
    [OP_EQ_NO_POP]                                     = { "eq-no-pop",                                     DFMT_ADDR_SIGNED   },
    [OP_LOGTEST_NO_POP]                                = { "logtest-no-pop",                                DFMT_ADDR_SIGNED   },

    [OP_ADD]                                           = { "add",                                           DFMT_ADDR_SIGNED   },
    [OP_SUB]                                           = { "sub",                                           DFMT_ADDR_SIGNED   },
    [OP_32_BIT_PLUS]                                   = { "32-bit-plus",                                   DFMT_ADDR_SIGNED   },
    [OP_32_BIT_DIFFERENCE]                             = { "32-bit-difference",                             DFMT_ADDR_SIGNED   },
    [OP_ADD_BIGNUM_STEP]                               = { "add-bignum-step",                               DFMT_ADDR_UNSIGNED },
    [OP_SUB_BIGNUM_STEP]                               = { "sub-bignum-step",                               DFMT_ADDR_UNSIGNED },
    [OP_MULTIPLY_BIGNUM_STEP]                          = { "multiply-bignum-step",                          DFMT_ADDR_UNSIGNED },
    [OP_DIVIDE_BIGNUM_STEP]                            = { "divide-bignum-step",                            DFMT_ADDR_UNSIGNED },
    [OP_ASET_1]                                        = { "aset-1",                                        DFMT_ADDR_UNSIGNED },
    [OP_ALLOCATE_LIST_BLOCK]                           = { "allocate-list-block",                           DFMT_ADDR_UNSIGNED },
    [OP_AREF_1]                                        = { "aref-1",                                        DFMT_ADDR_UNSIGNED },
    [OP_ALOC_1]                                        = { "aloc-1",                                        DFMT_ADDR_UNSIGNED },
    [OP_STORE_ARRAY_LEADER]                            = { "store-array-leader",                            DFMT_ADDR_UNSIGNED },
    [OP_ALLOCATE_STRUCTURE_BLOCK]                      = { "allocate-structure-block",                      DFMT_ADDR_UNSIGNED },
    [OP_ARRAY_LEADER]                                  = { "array-leader",                                  DFMT_ADDR_UNSIGNED },
    [OP_ALOC_LEADER]                                   = { "aloc-leader",                                   DFMT_ADDR_UNSIGNED },
    [OP_POP_INSTANCE_VARIABLE]                         = { "pop-instance-variable",                         DFMT_ADDR_UNSIGNED },
    [OP_MOVEM_INSTANCE_VARIABLE]                       = { "movem-instance-variable",                       DFMT_ADDR_UNSIGNED },
    [OP_POP_INSTANCE_VARIABLE_ORDERED]                 = { "pop-instance-variable-ordered",                 DFMT_ADDR_UNSIGNED },
    [OP_MOVEM_INSTANCE_VARIABLE_ORDERED]               = { "movem-instance-variable-ordered",               DFMT_ADDR_UNSIGNED },
    [OP_INSTANCE_REF]                                  = { "instance-ref",                                  DFMT_ADDR_UNSIGNED },
    [OP_INSTANCE_SET]                                  = { "instance-set",                                  DFMT_ADDR_UNSIGNED },
    [OP_INSTANCE_LOC]                                  = { "instance-loc",                                  DFMT_ADDR_UNSIGNED },
    [OP_SET_TAG]                                       = { "set-tag",                                       DFMT_ADDR_UNSIGNED },
    [OP_UNSIGNED_LESSP]                                = { "unsigned-lessp",                                DFMT_ADDR_UNSIGNED },
    [OP_UNSIGNED_LESSP_NO_POP]                         = { "unsigned-lessp-no-pop",                         DFMT_ADDR_UNSIGNED },
    [OP_POP]                                           = { "pop",                                           DFMT_ADDR_ONLY     },
    [OP_MOVEM]                                         = { "movem",                                         DFMT_ADDR_ONLY     },
    [OP_MERGE_CDR_NO_POP]                              = { "merge-cdr-no-pop",                              DFMT_ADDR_ONLY     },
    [OP_FAST_AREF_1]                                   = { "fast-aref-1",                                   DFMT_ADDR_ONLY     },
    [OP_FAST_ASET_1]                                   = { "fast-aset-1",                                   DFMT_ADDR_ONLY     },
    [OP_STACK_BLT_ADDRESS]                             = { "stack-blt-address",                             DFMT_ADDR_ONLY     },
    [OP_DPB]                                           = { "dpb",                                           DFMT_BYTE_DPB      },
    [OP_CHAR_DPB]                                      = { "char-dpb",                                      DFMT_BYTE_DPB      },
    [OP_P_DPB]                                         = { "p-dpb",                                         DFMT_BYTE_DPB      },
    [OP_P_TAG_DPB]                                     = { "p-tag-dpb",                                     DFMT_BYTE_DPB      },
    [OP_LOOP_INCREMENT_TOS_LESS_THAN]                  = { "loop-increment-tos-less-than",                  DFMT_BRANCH        },
    [OP_CATCH_OPEN]                                    = { "catch-open",                                    DFMT_CATCH_OPEN    },
    [OP_HACK]                                          = { "hack",                                          DFMT_IMM10         },
};

static const char *const k_cdr_names[4] = {
    "CDR-NEXT", "CDR-NIL", "CDR-NORMAL", "CDR-JUMP"
};

static const char *const k_cdr_keywords[4] = {
    ":next", ":nil", ":normal", ":jump"
};

static const char *const k_dtp_keywords[64] = {
    ":null",
    ":monitor-forward",
    ":header-p",
    ":header-i",
    ":external-value-cell-pointer",
    ":one-q-forward",
    ":header-forward",
    ":element-forward",
    ":fixnum",
    ":small-ratio",
    ":single-float",
    ":double-float",
    ":bignum",
    ":big-ratio",
    ":complex",
    ":spare-number",
    ":instance",
    ":list-instance",
    ":array-instance",
    ":string-instance",
    ":nil",
    ":list",
    ":array",
    ":string",
    ":symbol",
    ":locative",
    ":lexical-closure",
    ":dynamic-closure",
    ":compiled-function",
    ":generic-function",
    ":spare-pointer-1",
    ":spare-pointer-2",
    ":physical-address",
    ":spare-immediate-1",
    ":bound-location",
    ":character",
    ":logic-variable",
    ":gc-forward",
    ":even-pc",
    ":odd-pc",
    ":call-compiled-even",
    ":call-compiled-odd",
    ":call-indirect",
    ":call-generic",
    ":call-compiled-even-prefetch",
    ":call-compiled-odd-prefetch",
    ":call-indirect-prefetch",
    ":call-generic-prefetch",
    ":packed-instruction-60",
    ":packed-instruction-61",
    ":packed-instruction-62",
    ":packed-instruction-63",
    ":packed-instruction-64",
    ":packed-instruction-65",
    ":packed-instruction-66",
    ":packed-instruction-67",
    ":packed-instruction-70",
    ":packed-instruction-71",
    ":packed-instruction-72",
    ":packed-instruction-73",
    ":packed-instruction-74",
    ":packed-instruction-75",
    ":packed-instruction-76",
    ":packed-instruction-77"
};

static const char *const k_dtp_names[64] = {
    "DTP-NULL",
    "DTP-MONITOR-FORWARD",
    "DTP-HEADER-P",
    "DTP-HEADER-I",
    "DTP-EXTERNAL-VALUE-CELL-POINTER",
    "DTP-ONE-Q-FORWARD",
    "DTP-HEADER-FORWARD",
    "DTP-ELEMENT-FORWARD",
    "DTP-FIXNUM",
    "DTP-SMALL-RATIO",
    "DTP-SINGLE-FLOAT",
    "DTP-DOUBLE-FLOAT",
    "DTP-BIGNUM",
    "DTP-BIG-RATIO",
    "DTP-COMPLEX",
    "DTP-SPARE-NUMBER",
    "DTP-INSTANCE",
    "DTP-LIST-INSTANCE",
    "DTP-ARRAY-INSTANCE",
    "DTP-STRING-INSTANCE",
    "DTP-NIL",
    "DTP-LIST",
    "DTP-ARRAY",
    "DTP-STRING",
    "DTP-SYMBOL",
    "DTP-LOCATIVE",
    "DTP-LEXICAL-CLOSURE",
    "DTP-DYNAMIC-CLOSURE",
    "DTP-COMPILED-FUNCTION",
    "DTP-GENERIC-FUNCTION",
    "DTP-SPARE-POINTER-1",
    "DTP-SPARE-POINTER-2",
    "DTP-PHYSICAL-ADDRESS",
    "DTP-SPARE-IMMEDIATE-1",
    "DTP-BOUND-LOCATION",
    "DTP-CHARACTER",
    "DTP-LOGIC-VARIABLE",
    "DTP-GC-FORWARD",
    "DTP-EVEN-PC",
    "DTP-ODD-PC",
    "DTP-CALL-COMPILED-EVEN",
    "DTP-CALL-COMPILED-ODD",
    "DTP-CALL-INDIRECT",
    "DTP-CALL-GENERIC",
    "DTP-CALL-COMPILED-EVEN-PREFETCH",
    "DTP-CALL-COMPILED-ODD-PREFETCH",
    "DTP-CALL-INDIRECT-PREFETCH",
    "DTP-CALL-GENERIC-PREFETCH",
    "DTP-PACKED-60",
    "DTP-PACKED-61",
    "DTP-PACKED-62",
    "DTP-PACKED-63",
    "DTP-PACKED-64",
    "DTP-PACKED-65",
    "DTP-PACKED-66",
    "DTP-PACKED-67",
    "DTP-PACKED-70",
    "DTP-PACKED-71",
    "DTP-PACKED-72",
    "DTP-PACKED-73",
    "DTP-PACKED-74",
    "DTP-PACKED-75",
    "DTP-PACKED-76",
    "DTP-PACKED-77"
};

static const char *const k_call_mnemonics[8] = {
    "call-compiled-even",
    "call-compiled-odd",
    "call-indirect",
    "call-generic",
    "call-compiled-even-prefetch",
    "call-compiled-odd-prefetch",
    "call-indirect-prefetch",
    "call-generic-prefetch"
};

static const char *const k_disp_names[4] = {
    "EFFECT", "VALUE", "RETURN", "MULTIPLE"
};

static const char *const k_mem_cycle_names[16] = {
    "DATA-READ", "DATA-WRITE", "BIND-READ", "BIND-WRITE",
    "BIND-READ-NO-MON", "BIND-WRITE-NO-MON", "HEADER", "STRUCT-OFF",
    "SCAVENGE", "CDR-READ", "GC-COPY", "RAW",
    "RAW-XLATE", "CYCLE-13", "CYCLE-14", "CYCLE-15"
};

const char *ivory_disasm_cdr_name(uint8_t cdr) {
    return k_cdr_names[cdr & 3U];
}

const char *ivory_disasm_cdr_keyword(uint8_t cdr) {
    return k_cdr_keywords[cdr & 3U];
}

const char *ivory_disasm_dtp_name(uint8_t dtp) {
    return k_dtp_names[dtp & 0x3FU];
}

const char *ivory_disasm_dtp_keyword(uint8_t dtp) {
    return k_dtp_keywords[dtp & 0x3FU];
}

bool ivory_disasm_opcode_is_defined(uint8_t opcode) {
    return k_opcodes[opcode].name != NULL;
}

const char *ivory_disasm_opcode_name(uint8_t opcode) {
    if (k_opcodes[opcode].name != NULL) {
        return k_opcodes[opcode].name;
    }
    return "spare-op";
}

const char *ivory_disasm_internal_reg_name(uint16_t reg_no) {
    switch (reg_no) {
    case IVORY_REG_EA:                             return "EA";
    case IVORY_REG_FP:                             return "FP";
    case IVORY_REG_LP:                             return "LP";
    case IVORY_REG_SP:                             return "SP";
    case IVORY_REG_MACRO_SP:                       return "MACRO-SP";
    case IVORY_REG_STACK_CACHE_LOWER_BOUND:        return "STACK-CACHE-LOWER-BOUND";
    case IVORY_REG_BAR_0:                          return "BAR-0";
    case IVORY_REG_BAR_1:                          return "BAR-1";
    case IVORY_REG_BAR_2:                          return "BAR-2";
    case IVORY_REG_BAR_3:                          return "BAR-3";
    case IVORY_REG_PHT_HASH_0:                     return "PHT-HASH-0";
    case IVORY_REG_PHT_HASH_1:                     return "PHT-HASH-1";
    case IVORY_REG_PHT_HASH_2:                     return "PHT-HASH-2";
    case IVORY_REG_PHT_HASH_3:                     return "PHT-HASH-3";
    case IVORY_REG_PC:                             return "PC";
    case IVORY_REG_D_PC:                           return "D-PC";
    case IVORY_REG_CONTINUATION:                   return "CONTINUATION";
    case IVORY_REG_ALU_AND_ROTATE_CONTROL:         return "ALU-AND-ROTATE-CONTROL";
    case IVORY_REG_CONTROL_REGISTER:               return "CONTROL-REGISTER";
    case IVORY_REG_CR_ARGUMENT_SIZE:               return "CR-ARGUMENT-SIZE";
    case IVORY_REG_EPHEMERAL_OLDSPACE:             return "EPHEMERAL-OLDSPACE";
    case IVORY_REG_ZONE_OLDSPACE:                  return "ZONE-OLDSPACE";
    case IVORY_REG_CHIP_REVISION:                  return "CHIP-REVISION";
    case IVORY_REG_FP_COPROCESSOR_PRESENT:         return "FP-COPROCESSOR-PRESENT";
    case IVORY_REG_MICROCODE_RETURN_ADDRESS:       return "MICROCODE-RETURN-ADDRESS";
    case IVORY_REG_PREEMPT_REGISTER:               return "PREEMPT-REGISTER";
    case IVORY_REG_ICACHE_CONTROL:                 return "ICACHE-CONTROL";
    case IVORY_REG_PREFETCHER_CONTROL:             return "PREFETCHER-CONTROL";
    case IVORY_REG_MAP_CACHE_CONTROL:              return "MAP-CACHE-CONTROL";
    case IVORY_REG_MEMORY_CONTROL:                 return "MEMORY-CONTROL";
    case IVORY_REG_ECC_LOG:                        return "ECC-LOG";
    case IVORY_REG_ECC_LOG_ADDRESS:                return "ECC-LOG-ADDRESS";
    case IVORY_REG_INVALIDATE_MAP_0:               return "INVALIDATE-MAP-0";
    case IVORY_REG_INVALIDATE_MAP_1:               return "INVALIDATE-MAP-1";
    case IVORY_REG_INVALIDATE_MAP_2:               return "INVALIDATE-MAP-2";
    case IVORY_REG_INVALIDATE_MAP_3:               return "INVALIDATE-MAP-3";
    case IVORY_REG_LOAD_MAP_0:                     return "LOAD-MAP-0";
    case IVORY_REG_LOAD_MAP_1:                     return "LOAD-MAP-1";
    case IVORY_REG_LOAD_MAP_2:                     return "LOAD-MAP-2";
    case IVORY_REG_LOAD_MAP_3:                     return "LOAD-MAP-3";
    case IVORY_REG_STACK_CACHE_OVERFLOW_LIMIT:     return "STACK-CACHE-OVERFLOW-LIMIT";
    case IVORY_REG_UCODE_ROM_CONTENTS:             return "UCODE-ROM-CONTENTS";
    case IVORY_REG_LOOP_COUNTER:                   return "LOOP-COUNTER";
    case IVORY_REG_ADDRESS_MASK:                   return "ADDRESS-MASK";
    case IVORY_REG_ENTRY_MAXIMUM_ARGUMENTS:        return "ENTRY-MAXIMUM-ARGUMENTS";
    case IVORY_REG_LEXICAL_VARIABLE:               return "LEXICAL-VARIABLE";
    case IVORY_REG_INSTRUCTION:                    return "INSTRUCTION";
    case IVORY_REG_IMMEDIATE:                      return "IMMEDIATE";
    case IVORY_REG_MEMORY_DATA:                    return "MEMORY-DATA";
    case IVORY_REG_DATA_PINS:                      return "DATA-PINS";
    case IVORY_REG_EXTENSION_REGISTER:             return "EXTENSION-REGISTER";
    case IVORY_REG_MICROSECOND_CLOCK:              return "MICROSECOND-CLOCK";
    case IVORY_REG_ARRAY_HEADER_LENGTH:            return "ARRAY-HEADER-LENGTH";
    case IVORY_REG_LOAD_MATCHING_MAP_0:            return "LOAD-MATCHING-MAP-0";
    case IVORY_REG_LOAD_MATCHING_MAP_1:            return "LOAD-MATCHING-MAP-1";
    case IVORY_REG_LOAD_MATCHING_MAP_2:            return "LOAD-MATCHING-MAP-2";
    case IVORY_REG_LOAD_MATCHING_MAP_3:            return "LOAD-MATCHING-MAP-3";
    case IVORY_REG_TOS:                            return "TOS";
    case IVORY_REG_EVENT_COUNT:                    return "EVENT-COUNT";
    case IVORY_REG_BINDING_STACK_POINTER:          return "BINDING-STACK-POINTER";
    case IVORY_REG_CATCH_BLOCK_LIST:               return "CATCH-BLOCK-LIST";
    case IVORY_REG_CONTROL_STACK_LIMIT:            return "CONTROL-STACK-LIMIT";
    case IVORY_REG_CONTROL_STACK_EXTRA_LIMIT:      return "CONTROL-STACK-EXTRA-LIMIT";
    case IVORY_REG_BINDING_STACK_LIMIT:            return "BINDING-STACK-LIMIT";
    case IVORY_REG_PHT_BASE:                       return "PHT-BASE";
    case IVORY_REG_PHT_MASK:                       return "PHT-MASK";
    case IVORY_REG_COUNT_MAP_RELOADS:              return "COUNT-MAP-RELOADS";
    case IVORY_REG_LIST_CACHE_AREA:                return "LIST-CACHE-AREA";
    case IVORY_REG_LIST_CACHE_ADDRESS:             return "LIST-CACHE-ADDRESS";
    case IVORY_REG_LIST_CACHE_LENGTH:              return "LIST-CACHE-LENGTH";
    case IVORY_REG_STRUCTURE_CACHE_AREA:           return "STRUCTURE-CACHE-AREA";
    case IVORY_REG_STRUCTURE_CACHE_ADDRESS:        return "STRUCTURE-CACHE-ADDRESS";
    case IVORY_REG_STRUCTURE_CACHE_LENGTH:         return "STRUCTURE-CACHE-LENGTH";
    case IVORY_REG_DYNAMIC_BINDING_CACHE_BASE:     return "DYNAMIC-BINDING-CACHE-BASE";
    case IVORY_REG_DYNAMIC_BINDING_CACHE_MASK:     return "DYNAMIC-BINDING-CACHE-MASK";
    case IVORY_REG_CHOICE_POINTER:                 return "CHOICE-POINTER";
    case IVORY_REG_STRUCTURE_STACK_CHOICE_POINTER: return "STRUCTURE-STACK-CHOICE-POINTER";
    case IVORY_REG_FEP_MODE_TRAP_VECTOR_ADDRESS:   return "FEP-MODE-TRAP-VECTOR-ADDRESS";
    case IVORY_REG_MAPPING_TABLE_CACHE:            return "MAPPING-TABLE-CACHE";
    case IVORY_REG_MAPPING_TABLE_LENGTH:           return "MAPPING-TABLE-LENGTH";
    case IVORY_REG_STACK_FRAME_MAXIMUM_SIZE:       return "STACK-FRAME-MAXIMUM-SIZE";
    case IVORY_REG_STACK_CACHE_DUMP_QUANTUM:       return "STACK-CACHE-DUMP-QUANTUM";
    case IVORY_REG_CONSTANT_NIL:                   return "CONSTANT-NIL";
    case IVORY_REG_CONSTANT_T:                     return "CONSTANT-T";
    default:                                       return NULL;
    }
}

static int32_t sign_extend_10(uint32_t imm10) {
    imm10 &= 0x3FFU;
    if (imm10 & 0x200U) {
        return (int32_t)(imm10 | 0xFFFFFC00U);
    }
    return (int32_t)imm10;
}

static void compute_branch_target(uint32_t vma, bool is_odd, int32_t delta,
                                  uint32_t *out_vma, bool *out_odd) {
    uint64_t cur_hw = ((uint64_t)vma << 1) | (is_odd ? 1ULL : 0ULL);
    uint64_t tgt_hw = (uint64_t)((int64_t)cur_hw + (int64_t)delta);
    *out_vma = (uint32_t)((tgt_hw >> 1) & 0xFFFFFFFFULL);
    *out_odd = (tgt_hw & 1ULL) != 0ULL;
}

static void format_mnemonic_name(uint8_t op, char *dst, size_t cap) {
    if (k_opcodes[op].name != NULL) {
        (void)snprintf(dst, cap, "%s", k_opcodes[op].name);
    } else {
        (void)snprintf(dst, cap, "spare-op-0o%03o", (unsigned)op);
    }
}

static void format_addr_operand_lisp(uint32_t imm10, bool signed_imm, char *dst, size_t cap) {
    uint32_t mode = (imm10 >> 8) & 0x03U;
    uint32_t off = imm10 & 0xFFU;
    switch (mode) {
    case IVORY_ADDR_FP:
        (void)snprintf(dst, cap, "(fp %u)", (unsigned)off);
        break;
    case IVORY_ADDR_LP:
        (void)snprintf(dst, cap, "(lp %u)", (unsigned)off);
        break;
    case IVORY_ADDR_SP:
        if (off == 0U) {
            (void)snprintf(dst, cap, "(sp-pop)");
        } else {
            int rel = (int)off - 255;
            (void)snprintf(dst, cap, "(sp %d)", rel);
        }
        break;
    case IVORY_ADDR_IMMEDIATE:
    default:
        if (signed_imm) {
            int sval = (int)(int8_t)off;
            (void)snprintf(dst, cap, "(imm %d)", sval);
        } else {
            (void)snprintf(dst, cap, "(imm %u)", (unsigned)off);
        }
        break;
    }
}

static void decode_halfword(uint32_t vma, bool is_odd, uint8_t cdr, uint8_t dtp,
                            uint32_t hw18, uint32_t paired_odd_hw18, IvoryDisasmLine *out) {
    memset(out, 0, sizeof(*out));
    out->vma = vma;
    out->is_odd = is_odd;
    out->cdr = cdr;
    out->dtp = dtp;
    out->is_fullword = false;

    uint8_t op = (uint8_t)((hw18 >> 10) & 0xFFU);
    uint32_t imm10 = hw18 & 0x3FFU;
    out->opcode = op;
    out->raw_imm = imm10;

    format_mnemonic_name(op, out->mnemonic, sizeof(out->mnemonic));

    IvoryDisasmFmt fmt = (k_opcodes[op].name != NULL) ? k_opcodes[op].fmt : DFMT_SPARE;

    switch (fmt) {
    case DFMT_ADDR_SIGNED:
        format_addr_operand_lisp(imm10, true, out->operand, sizeof(out->operand));
        break;
    case DFMT_ADDR_UNSIGNED:
    case DFMT_ADDR_ONLY:
        format_addr_operand_lisp(imm10, false, out->operand, sizeof(out->operand));
        break;

    case DFMT_BRANCH: {
        int32_t delta = sign_extend_10(imm10);
        uint32_t tgt_vma = 0U;
        bool tgt_odd = false;
        compute_branch_target(vma, is_odd, delta, &tgt_vma, &tgt_odd);
        out->has_branch_target = true;
        out->branch_target_vma = tgt_vma;
        out->branch_target_odd = tgt_odd;
        (void)snprintf(out->operand, sizeof(out->operand), "0x%08X:%c (%+d)",
                       tgt_vma, tgt_odd ? 'O' : 'E', (int)delta);
        if (delta == 0 && op != OP_BRANCH) {
            (void)snprintf(out->annotation, sizeof(out->annotation), "trap-if (delta=0)");
        }
        break;
    }

    case DFMT_BYTE_LDB: {
        uint32_t size = ((imm10 >> 5) & 31U) + 1U;
        uint32_t pos = (32U - (imm10 & 31U)) & 31U;
        (void)snprintf(out->operand, sizeof(out->operand), "(byte %u %u)",
                       (unsigned)size, (unsigned)pos);
        break;
    }

    case DFMT_BYTE_DPB: {
        uint32_t size = ((imm10 >> 5) & 31U) + 1U;
        uint32_t pos = imm10 & 31U;
        (void)snprintf(out->operand, sizeof(out->operand), "(byte %u %u)",
                       (unsigned)size, (unsigned)pos);
        break;
    }

    case DFMT_ENTRY: {
        uint32_t min_args = imm10 & 0xFFU;
        uint32_t flags = (imm10 >> 8) & 0x03U;
        if (!is_odd) {
            uint32_t max_args = paired_odd_hw18 & 0xFFU;
            if (flags != 0U) {
                (void)snprintf(out->operand, sizeof(out->operand), "min=%u max=%u flags=%u",
                               (unsigned)min_args, (unsigned)max_args, (unsigned)flags);
            } else {
                (void)snprintf(out->operand, sizeof(out->operand), "min=%u max=%u",
                               (unsigned)min_args, (unsigned)max_args);
            }
        } else {
            (void)snprintf(out->operand, sizeof(out->operand), "(imm #x%03X)", (unsigned)imm10);
        }
        break;
    }

    case DFMT_FINISH_CALL: {
        uint32_t disp = (imm10 >> 8) & 0x03U;
        uint32_t raw_cnt = imm10 & 0xFFU;
        if (op == OP_FINISH_CALL_N || op == OP_FINISH_CALL_N_APPLY) {
            int nargs = (int)raw_cnt - 1;
            (void)snprintf(out->operand, sizeof(out->operand), "%s nargs=%d",
                           k_disp_names[disp], nargs);
        } else {
            (void)snprintf(out->operand, sizeof(out->operand), "%s (imm #x%02X)",
                           k_disp_names[disp], (unsigned)raw_cnt);
        }
        break;
    }

    case DFMT_MEM_READ: {
        uint32_t cycle = (imm10 >> 6) & 0x0FU;
        uint32_t flags = imm10 & 0x3FU;
        (void)snprintf(out->operand, sizeof(out->operand), "%s flags=0x%02X",
                       k_mem_cycle_names[cycle], (unsigned)flags);
        break;
    }

    case DFMT_INTERNAL_REG: {
        const char *rname = ivory_disasm_internal_reg_name((uint16_t)imm10);
        if (rname != NULL) {
            (void)snprintf(out->operand, sizeof(out->operand), "#o%04o (%s)",
                           (unsigned)imm10, rname);
        } else {
            (void)snprintf(out->operand, sizeof(out->operand), "#o%04o", (unsigned)imm10);
        }
        break;
    }

    case DFMT_CATCH_OPEN: {
        uint32_t disp = (imm10 >> 6) & 0x03U;
        bool uwp = (imm10 & 1U) != 0U;
        (void)snprintf(out->operand, sizeof(out->operand), "%s%s (imm #x%03X)",
                       uwp ? "unwind-protect " : "catch ",
                       k_disp_names[disp], (unsigned)imm10);
        break;
    }

    case DFMT_NO_OPERAND:
        if (imm10 != 0U) {
            (void)snprintf(out->operand, sizeof(out->operand), "(imm #x%03X)", (unsigned)imm10);
        }
        break;

    case DFMT_IMM10:
    case DFMT_SPARE:
    default:
        (void)snprintf(out->operand, sizeof(out->operand), "(imm #x%03X)", (unsigned)imm10);
        break;
    }

    if (cdr == IVORY_CDR_NIL) {
        if (out->annotation[0] == '\0') {
            (void)snprintf(out->annotation, sizeof(out->annotation), "CDR-NIL fence");
        }
    } else if (cdr == IVORY_CDR_JUMP && !is_odd) {
        if (out->annotation[0] == '\0') {
            (void)snprintf(out->annotation, sizeof(out->annotation), "CDR-JUMP (skips odd)");
        }
    } else if (cdr == IVORY_CDR_NORMAL) {
        if (out->annotation[0] == '\0') {
            (void)snprintf(out->annotation, sizeof(out->annotation), "CDR-NORMAL (PC-1)");
        }
    }
}

size_t ivory_disasm_word(uint32_t vma, IvoryWord word, IvoryDisasmLine out_lines[2]) {
    if (!out_lines) {
        return 0U;
    }

    word.raw &= IVORY_WORD_MASK;
    uint8_t cdr = (uint8_t)word.q.cdr_code;
    uint8_t dtp = (uint8_t)word.q.data_type;
    uint32_t ptr = (uint32_t)word.q.pointer;

    if (ivory_is_packed_instruction(word)) {
        uint32_t hw_e = (uint32_t)word.packed_instr.even_instr & IVORY_HALFWORD_MASK;
        uint32_t hw_o = (uint32_t)word.packed_instr.odd_instr & IVORY_HALFWORD_MASK;
        decode_halfword(vma, false, cdr, dtp, hw_e, hw_o, &out_lines[0]);
        decode_halfword(vma, true, cdr, dtp, hw_o, 0U, &out_lines[1]);
        return 2U;
    }

    IvoryDisasmLine *ln = &out_lines[0];
    memset(ln, 0, sizeof(*ln));
    ln->vma = vma;
    ln->is_odd = false;
    ln->cdr = cdr;
    ln->dtp = dtp;
    ln->is_fullword = true;
    ln->raw_imm = ptr;

    if (ivory_is_call_starter(word)) {
        uint32_t idx = (uint32_t)(dtp - (uint8_t)DTP_CALL_COMPILED_EVEN) & 7U;
        (void)snprintf(ln->mnemonic, sizeof(ln->mnemonic), "%s", k_call_mnemonics[idx]);
        (void)snprintf(ln->operand, sizeof(ln->operand), "0x%08X", ptr);
    } else if (dtp == (uint8_t)DTP_EXTERNAL_VALUE_CELL_POINTER) {
        (void)snprintf(ln->mnemonic, sizeof(ln->mnemonic), "push-evcp");
        (void)snprintf(ln->operand, sizeof(ln->operand), "0x%08X", ptr);
    } else if (ivory_is_fullword_constant(word)) {
        (void)snprintf(ln->mnemonic, sizeof(ln->mnemonic), "push-constant");
        switch ((IvoryDataType)dtp) {
        case DTP_FIXNUM:
            (void)snprintf(ln->operand, sizeof(ln->operand), "FIXNUM %d (0x%08X)",
                           (int)(int32_t)ptr, ptr);
            break;
        case DTP_CHARACTER:
            if (ptr >= 32U && ptr < 127U) {
                (void)snprintf(ln->operand, sizeof(ln->operand), "CHAR #\\%c (0x%08X)",
                               (char)ptr, ptr);
            } else {
                (void)snprintf(ln->operand, sizeof(ln->operand), "CHAR 0x%08X", ptr);
            }
            break;
        case DTP_SINGLE_FLOAT: {
            float f = 0.0f;
            memcpy(&f, &ptr, sizeof(f));
            (void)snprintf(ln->operand, sizeof(ln->operand), "FLOAT %g (0x%08X)", (double)f, ptr);
            break;
        }
        case DTP_NIL:
            (void)snprintf(ln->operand, sizeof(ln->operand), "NIL (0x%08X)", ptr);
            break;
        default:
            (void)snprintf(ln->operand, sizeof(ln->operand), "%s 0x%08X",
                           ivory_disasm_dtp_name(dtp), ptr);
            break;
        }
    } else {
        (void)snprintf(ln->mnemonic, sizeof(ln->mnemonic), "word");
        (void)snprintf(ln->operand, sizeof(ln->operand), "%s 0x%08X",
                       ivory_disasm_dtp_name(dtp), ptr);
        (void)snprintf(ln->annotation, sizeof(ln->annotation), "illegal fullword");
    }

    if (cdr == IVORY_CDR_NIL) {
        (void)snprintf(ln->annotation, sizeof(ln->annotation), "CDR-NIL fence");
    } else if (cdr == IVORY_CDR_NORMAL) {
        (void)snprintf(ln->annotation, sizeof(ln->annotation), "CDR-NORMAL");
    } else if (cdr == IVORY_CDR_JUMP && ln->annotation[0] == '\0') {
        (void)snprintf(ln->annotation, sizeof(ln->annotation), "CDR-JUMP");
    }

    return 1U;
}

size_t ivory_disasm_format_compact(const IvoryDisasmLine *line, char *buf, size_t cap) {
    if (!line || !buf || cap == 0U) {
        return 0U;
    }
    int n = 0;
    if (line->operand[0] != '\0' && line->annotation[0] != '\0') {
        n = snprintf(buf, cap, "%-24s %-24s ; %s",
                     line->mnemonic, line->operand, line->annotation);
    } else if (line->operand[0] != '\0') {
        n = snprintf(buf, cap, "%-24s %s", line->mnemonic, line->operand);
    } else if (line->annotation[0] != '\0') {
        n = snprintf(buf, cap, "%-24s ; %s", line->mnemonic, line->annotation);
    } else {
        n = snprintf(buf, cap, "%s", line->mnemonic);
    }
    if (n < 0) {
        buf[0] = '\0';
        return 0U;
    }
    return ((size_t)n >= cap) ? (cap - 1U) : (size_t)n;
}

size_t ivory_disasm_format_lisp_halfword(uint32_t vma, bool is_odd, uint32_t hw18,
                                         char *buf, size_t cap) {
    if (!buf || cap == 0U) {
        return 0U;
    }

    uint8_t op = (uint8_t)((hw18 >> 10) & 0xFFU);
    uint32_t imm10 = hw18 & 0x3FFU;
    char mnem[56];
    format_mnemonic_name(op, mnem, sizeof(mnem));

    IvoryDisasmFmt fmt = (k_opcodes[op].name != NULL) ? k_opcodes[op].fmt : DFMT_SPARE;
    int n = 0;

    switch (fmt) {
    case DFMT_ADDR_SIGNED: {
        char opnd[64];
        format_addr_operand_lisp(imm10, true, opnd, sizeof(opnd));
        n = snprintf(buf, cap, "(%s %s)", mnem, opnd);
        break;
    }
    case DFMT_ADDR_UNSIGNED:
    case DFMT_ADDR_ONLY: {
        char opnd[64];
        format_addr_operand_lisp(imm10, false, opnd, sizeof(opnd));
        n = snprintf(buf, cap, "(%s %s)", mnem, opnd);
        break;
    }
    case DFMT_BRANCH: {
        int32_t delta = sign_extend_10(imm10);
        uint32_t tgt_vma = 0U;
        bool tgt_odd = false;
        compute_branch_target(vma, is_odd, delta, &tgt_vma, &tgt_odd);
        n = snprintf(buf, cap, "(%s (target :vma #x%08X :slot %s))",
                     mnem, tgt_vma, tgt_odd ? ":odd" : ":even");
        break;
    }
    case DFMT_BYTE_LDB: {
        uint32_t size = ((imm10 >> 5) & 31U) + 1U;
        uint32_t pos = (32U - (imm10 & 31U)) & 31U;
        n = snprintf(buf, cap, "(%s (byte %u %u))", mnem, (unsigned)size, (unsigned)pos);
        break;
    }
    case DFMT_BYTE_DPB: {
        uint32_t size = ((imm10 >> 5) & 31U) + 1U;
        uint32_t pos = imm10 & 31U;
        n = snprintf(buf, cap, "(%s (byte %u %u))", mnem, (unsigned)size, (unsigned)pos);
        break;
    }
    case DFMT_ENTRY: {
        uint32_t min_args = imm10 & 0xFFU;
        uint32_t flags = (imm10 >> 8) & 0x03U;
        if (flags == 0U) {
            n = snprintf(buf, cap, "(%s %u)", mnem, (unsigned)min_args);
        } else {
            n = snprintf(buf, cap, "(%s %u :flags %u)", mnem, (unsigned)min_args, (unsigned)flags);
        }
        break;
    }
    case DFMT_NO_OPERAND:
        if (imm10 == 0U) {
            n = snprintf(buf, cap, "(%s)", mnem);
        } else {
            n = snprintf(buf, cap, "(%s (imm #x%03X))", mnem, (unsigned)imm10);
        }
        break;
    case DFMT_FINISH_CALL:
    case DFMT_MEM_READ:
    case DFMT_INTERNAL_REG:
    case DFMT_CATCH_OPEN:
    case DFMT_IMM10:
    case DFMT_SPARE:
    default:
        n = snprintf(buf, cap, "(%s (imm #x%03X))", mnem, (unsigned)imm10);
        break;
    }

    if (n < 0) {
        buf[0] = '\0';
        return 0U;
    }
    return ((size_t)n >= cap) ? (cap - 1U) : (size_t)n;
}

size_t ivory_disasm_format_lisp_word(uint32_t vma, IvoryWord word,
                                     const char *sym_comment, char *buf, size_t cap) {
    if (!buf || cap == 0U) {
        return 0U;
    }

    word.raw &= IVORY_WORD_MASK;
    uint8_t cdr = (uint8_t)word.q.cdr_code;
    uint8_t dtp = (uint8_t)word.q.data_type;
    uint32_t ptr = (uint32_t)word.q.pointer;
    char form[256];

    if (ivory_is_packed_instruction(word)) {
        uint32_t hw_e = (uint32_t)word.packed_instr.even_instr & IVORY_HALFWORD_MASK;
        uint32_t hw_o = (uint32_t)word.packed_instr.odd_instr & IVORY_HALFWORD_MASK;
        char ev[112];
        char od[112];
        (void)ivory_disasm_format_lisp_halfword(vma, false, hw_e, ev, sizeof(ev));
        (void)ivory_disasm_format_lisp_halfword(vma, true, hw_o, od, sizeof(od));
        (void)snprintf(form, sizeof(form), "(:word :cdr %s :even %s :odd %s)",
                       ivory_disasm_cdr_keyword(cdr), ev, od);
    } else if (ivory_is_call_starter(word)) {
        uint32_t idx = (uint32_t)(dtp - (uint8_t)DTP_CALL_COMPILED_EVEN) & 7U;
        if (cdr == IVORY_CDR_NEXT) {
            (void)snprintf(form, sizeof(form), "(%s #x%08X)", k_call_mnemonics[idx], ptr);
        } else {
            (void)snprintf(form, sizeof(form), "(%s #x%08X :cdr %s)",
                           k_call_mnemonics[idx], ptr, ivory_disasm_cdr_keyword(cdr));
        }
    } else {
        (void)snprintf(form, sizeof(form), "(word :cdr %s :dtp %s :data #x%08X)",
                       ivory_disasm_cdr_keyword(cdr), ivory_disasm_dtp_keyword(dtp), ptr);
    }

    int n = 0;
    if (sym_comment && sym_comment[0] != '\0') {
        n = snprintf(buf, cap, "  %-64s ; #x%08X [%u:%02o:%08X] %.96s",
                     form, vma, (unsigned)cdr, (unsigned)dtp, ptr, sym_comment);
    } else {
        n = snprintf(buf, cap, "  %-64s ; #x%08X [%u:%02o:%08X]",
                     form, vma, (unsigned)cdr, (unsigned)dtp, ptr);
    }
    if (n < 0) {
        buf[0] = '\0';
        return 0U;
    }
    return ((size_t)n >= cap) ? (cap - 1U) : (size_t)n;
}
