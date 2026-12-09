/*
 * SPDX-License-Identifier: MIT
 *
 * mem.c — Symbolics Ivory / Merlin-II Physical Memory, PHT, Map Cache & Table-13 Engine
 *
 * From-scratch implementation documented from:
 *   - emu/include/{ivory_hw.h, ivory_emu.h}
 *   - genera-original/sys.sct/i-sys/{sysdef.lisp, sysdf1.lisp}
 *   - genera-original/sys.sct/storage/storage.lisp
 *   - genera-original/sys.sct/gc/igc-cold.lisp
 *   - I_Machine/I-Machine_Architecture_Specification.pdf (Ch. 2 & Table 13)
 *   - docs/hardware-reference/{01, 03}
 */

#include "emu_os.h"
#include "ivory_emu.h"

#include <stdlib.h>
#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#define MEM_LIKELY(x)   __builtin_expect(!!(x), 1)
#define MEM_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#define MEM_LIKELY(x)   (x)
#define MEM_UNLIKELY(x) (x)
#endif

typedef enum MemCycleAction {
    MEM_ACT_OK = 0,
    MEM_ACT_IND,
    MEM_ACT_TRAP,
    MEM_ACT_MTRP,
    MEM_ACT_XFRM
} MemCycleAction;

static inline IvoryWord mask_ivory_word(IvoryWord w) {
    w.raw &= IVORY_WORD_MASK;
    return w;
}

#define K_POINTER_DTP_MASK (                                \
    (UINT64_C(1) << DTP_NULL)                         |     \
    (UINT64_C(1) << DTP_MONITOR_FORWARD)              |     \
    (UINT64_C(1) << DTP_HEADER_P)                     |     \
    (UINT64_C(1) << DTP_EXTERNAL_VALUE_CELL_POINTER)  |     \
    (UINT64_C(1) << DTP_ONE_Q_FORWARD)                |     \
    (UINT64_C(1) << DTP_HEADER_FORWARD)               |     \
    (UINT64_C(1) << DTP_ELEMENT_FORWARD)              |     \
    (UINT64_C(1) << DTP_DOUBLE_FLOAT)                 |     \
    (UINT64_C(1) << DTP_BIGNUM)                       |     \
    (UINT64_C(1) << DTP_BIG_RATIO)                    |     \
    (UINT64_C(1) << DTP_COMPLEX)                      |     \
    (UINT64_C(1) << DTP_SPARE_NUMBER)                 |     \
    (UINT64_C(1) << DTP_INSTANCE)                     |     \
    (UINT64_C(1) << DTP_LIST_INSTANCE)                |     \
    (UINT64_C(1) << DTP_ARRAY_INSTANCE)               |     \
    (UINT64_C(1) << DTP_STRING_INSTANCE)              |     \
    (UINT64_C(1) << DTP_NIL)                          |     \
    (UINT64_C(1) << DTP_LIST)                         |     \
    (UINT64_C(1) << DTP_ARRAY)                        |     \
    (UINT64_C(1) << DTP_STRING)                       |     \
    (UINT64_C(1) << DTP_SYMBOL)                       |     \
    (UINT64_C(1) << DTP_LOCATIVE)                     |     \
    (UINT64_C(1) << DTP_LEXICAL_CLOSURE)              |     \
    (UINT64_C(1) << DTP_DYNAMIC_CLOSURE)              |     \
    (UINT64_C(1) << DTP_COMPILED_FUNCTION)            |     \
    (UINT64_C(1) << DTP_GENERIC_FUNCTION)             |     \
    (UINT64_C(1) << DTP_SPARE_POINTER_1)              |     \
    (UINT64_C(1) << DTP_SPARE_POINTER_2)              |     \
    (UINT64_C(1) << DTP_BOUND_LOCATION)               |     \
    (UINT64_C(1) << DTP_LOGIC_VARIABLE)               |     \
    (UINT64_C(1) << DTP_EVEN_PC)                      |     \
    (UINT64_C(1) << DTP_ODD_PC)                       |     \
    (UINT64_C(1) << DTP_CALL_COMPILED_EVEN)           |     \
    (UINT64_C(1) << DTP_CALL_COMPILED_ODD)            |     \
    (UINT64_C(1) << DTP_CALL_INDIRECT)                |     \
    (UINT64_C(1) << DTP_CALL_GENERIC)                 |     \
    (UINT64_C(1) << DTP_CALL_COMPILED_EVEN_PREFETCH)  |     \
    (UINT64_C(1) << DTP_CALL_COMPILED_ODD_PREFETCH)   |     \
    (UINT64_C(1) << DTP_CALL_INDIRECT_PREFETCH)       |     \
    (UINT64_C(1) << DTP_CALL_GENERIC_PREFETCH)              \
)

static inline bool is_pointer_type(IvoryDataType dtp) {
    uint32_t t = (uint32_t)dtp;
    return (t < 64U) && (((K_POINTER_DTP_MASK >> t) & UINT64_C(1)) != 0U);
}

static inline bool is_oldspace_pointer(const IvoryCpu *cpu, IvoryWord word) {
    if (!is_pointer_type((IvoryDataType)word.q.data_type)) {
        return false;
    }
    uint32_t ptr = word.q.pointer;
    uint32_t zone = (ptr >> 27) & 0x1FU;
    if (zone == IVORY_WIRED_VMA_EQUALS_PMA_ZONE) {
        return false;
    }
    if (zone == IVORY_EPHEMERAL_ZONE) {
        if ((cpu->zone_oldspace & 1U) != 0U) {
            return true;
        }
        uint32_t level = (ptr >> 21) & 0x1FU;
        uint32_t half = (ptr >> 26) & 1U;
        return ((cpu->ephemeral_oldspace >> level) & 1U) == half;
    }
    return ((cpu->zone_oldspace >> zone) & 1U) != 0U;
}

static inline uint8_t ephemeral_group_bit(IvoryWord word) {
    if (!is_pointer_type((IvoryDataType)word.q.data_type)) {
        return 0U;
    }
    uint32_t ptr = word.q.pointer;
    if (((ptr >> 27) & 0x1FU) != IVORY_EPHEMERAL_ZONE) {
        return 0U;
    }
    uint32_t group = (ptr >> 24) & 0x03U;
    return (uint8_t)(1U << group);
}

static inline bool is_board1_pma(uint32_t pma) {
    return pma >= MERLIN_IO_BOARD1_BASE_PMA && pma <= UINT32_C(0x5FFFFFFF);
}

static inline bool is_exp_mem_pma(uint32_t pma) {
    return pma >= MERLIN_MEM_BOARD0_BASE_PMA && pma <= MERLIN_MEM_EXP_END_PMA;
}

static inline bool is_merlin_mmio_pma(uint32_t pma) {
    if (is_board1_pma(pma) || is_exp_mem_pma(pma)) {
        return false;
    }
    if (pma >= MERLIN_TIMER_BASE_PMA && pma < MERLIN_MEM_BOARD0_BASE_PMA) {
        return true;
    }
    if (pma >= (MERLIN_IO_BOARD0_BASE_PMA + MERLIN_IO_SRAM_WORDS) &&
        pma < MERLIN_VRAM_BASE_PMA) {
        return true;
    }
    if (pma >= UINT32_C(0x60000000)) {
        return true;
    }
    return false;
}

static inline bool is_stack_cache_shadowed(const IvoryCpu *cpu, uint32_t vma, IvoryDataType addr_dtp) {
    if (MEM_UNLIKELY(addr_dtp == DTP_PHYSICAL_ADDRESS)) {
        return false;
    }
    uint32_t lo = cpu->stack_cache_lower_bound;
    if (MEM_UNLIKELY(lo == 0U && cpu->sp.q.pointer == 0U)) {
        return false;
    }
    return (uint32_t)(vma - lo) < IVORY_EMU_STACK_CACHE_SIZE;
}

static inline void mark_bitmap_page(uint64_t *bitmap, uint32_t bitmap_words, uint32_t page) {
    if (!bitmap) {
        return;
    }
    uint32_t word_idx = page >> 6;
    if (word_idx < bitmap_words) {
        bitmap[word_idx] |= (UINT64_C(1) << (page & 63U));
    }
}

static inline void check_pma_watchpoint(IvoryMem *mem, uint32_t pma,
                                        IvoryWord old_val, IvoryWord new_val) {
    if (mem->num_watchpoints == 0U || mem->watch_hit) {
        return;
    }
    for (uint32_t i = 0U; i < IVORY_MAX_WATCHPOINTS; i++) {
        const IvoryWatchpoint *wp = &mem->watchpoints[i];
        if (wp->active && !wp->is_vma && wp->addr == pma) {
            mem->watch_hit = true;
            mem->watch_hit_idx = i;
            mem->watch_hit_pma = pma;
            mem->watch_hit_vma = UINT32_C(0xFFFFFFFF);
            mem->watch_hit_old = mask_ivory_word(old_val);
            mem->watch_hit_new = new_val;
            return;
        }
    }
}

/* ========================================================================== *
 * 1. LIFECYCLE & PHYSICAL MEMORY ROUTING                                     *
 * ========================================================================== */

IvoryStatus ivory_mem_init(IvoryMem *mem, uint32_t ram_words, MerlinBoard *board) {
    if (!mem) {
        return IVORY_ERR_INVALID_ARG;
    }
    memset(mem, 0, sizeof(*mem));

    static const uint32_t k_bank_base_pma[IVORY_MERLIN_NUM_MEM_BANKS] = {
        UINT32_C(0x00000000),
        MERLIN_MEM_BOARD0_BASE_PMA,
        MERLIN_MEM_BOARD1_BASE_PMA,
        MERLIN_MEM_BOARD2_BASE_PMA
    };
    uint32_t bank_words[IVORY_MERLIN_NUM_MEM_BANKS];
    ivory_mem_compute_bank_split(ram_words, bank_words);

    IvoryMemBanks *banks = (IvoryMemBanks *)calloc(1U, sizeof(IvoryMemBanks));
    if (!banks) {
        return IVORY_ERR_OOM;
    }
    mem->banks = banks;

    for (uint32_t b = 0U; b < IVORY_MERLIN_NUM_MEM_BANKS; b++) {
        banks->bank[b].base_pma = k_bank_base_pma[b];
        banks->bank[b].word_count = bank_words[b];
        if (bank_words[b] > 0U) {
            size_t bank_bytes = (size_t)bank_words[b] * sizeof(IvoryWord);
            uint32_t pages = (bank_words[b] + IVORY_SNAP_PAGE_WORDS - 1U) / IVORY_SNAP_PAGE_WORDS;
            uint32_t bm_words = (pages + 63U) / 64U;
            banks->bank[b].words = (IvoryWord *)emu_sparse_alloc(bank_bytes);
            banks->bank[b].dirty_bitmap = (uint64_t *)calloc((size_t)bm_words, sizeof(uint64_t));
            banks->bank[b].dirty_bm_words = bm_words;
            if (!banks->bank[b].words || !banks->bank[b].dirty_bitmap) {
                ivory_mem_destroy(mem);
                return IVORY_ERR_OOM;
            }
            banks->total_words += (uint64_t)bank_words[b];
        }
    }

    /* Alias Bank 0 into top-level fields for zero-overhead fast path */
    mem->ram = banks->bank[0].words;
    mem->ram_words = banks->bank[0].word_count;
    mem->ram_dirty_bitmap = banks->bank[0].dirty_bitmap;
    mem->ram_dirty_words = banks->bank[0].dirty_bm_words;

    uint32_t vram_pages = (IVORY_EMU_VRAM_WORDS + IVORY_SNAP_PAGE_WORDS - 1U) / IVORY_SNAP_PAGE_WORDS;
    uint32_t vram_dirty_words = (vram_pages + 63U) / 64U;

    mem->vram = (IvoryWord *)calloc((size_t)IVORY_EMU_VRAM_WORDS, sizeof(IvoryWord));
    mem->boot_prom = (IvoryWord *)calloc((size_t)IVORY_EMU_BOOT_PROM_WORDS, sizeof(IvoryWord));
    mem->io_sram = (IvoryWord *)calloc((size_t)MERLIN_IO_SRAM_WORDS, sizeof(IvoryWord));
    mem->vram_dirty_bitmap = (uint64_t *)calloc((size_t)vram_dirty_words, sizeof(uint64_t));
    mem->dcache = ivory_dcache_init();

    if (!mem->ram || !mem->vram || !mem->boot_prom || !mem->io_sram ||
        !mem->ram_dirty_bitmap || !mem->vram_dirty_bitmap || !mem->dcache) {
        ivory_mem_destroy(mem);
        return IVORY_ERR_OOM;
    }

    mem->vram_words = IVORY_EMU_VRAM_WORDS;
    mem->boot_prom_words = IVORY_EMU_BOOT_PROM_WORDS;
    mem->vram_dirty_words = vram_dirty_words;
    mem->scsi_io_buf = mem->io_sram + (MERLIN_SCSI_IO_BUF_BASE_PMA - MERLIN_IO_BOARD0_BASE_PMA);
    mem->board = board;
    if (board != NULL) {
        board->io_sram = mem->io_sram;
        merlin_sync_eco_from_mem(board, mem);
    }

    ivory_boot_comm_init_xl1200(mem);
    mem->map_epoch++;
    mem->code_map_epoch++;
    return IVORY_OK;
}

void ivory_mem_destroy(IvoryMem *mem) {
    if (!mem) {
        return;
    }
    if (mem->board && mem->board->io_sram == mem->io_sram) {
        mem->board->io_sram = NULL;
    }
    ivory_dcache_destroy(mem->dcache);
    mem->dcache = NULL;
    if (mem->banks != NULL) {
        for (uint32_t b = 0U; b < IVORY_MERLIN_NUM_MEM_BANKS; b++) {
            IvoryMemBank *bank = &mem->banks->bank[b];
            if (bank->words != NULL && bank->word_count > 0U) {
                emu_sparse_free(bank->words, (size_t)bank->word_count * sizeof(IvoryWord));
            }
            free(bank->dirty_bitmap);
        }
        free(mem->banks);
        mem->banks = NULL;
        mem->ram = NULL;
        mem->ram_dirty_bitmap = NULL;
    } else {
        if (mem->ram != NULL && mem->ram_words > 0U) {
            emu_sparse_free(mem->ram, (size_t)mem->ram_words * sizeof(IvoryWord));
        }
        free(mem->ram_dirty_bitmap);
    }
    free(mem->vram);
    free(mem->boot_prom);
    free(mem->io_sram);
    free(mem->vram_dirty_bitmap);
    memset(mem, 0, sizeof(*mem));
}

void ivory_mem_reset(IvoryMem *mem) {
    if (!mem) {
        return;
    }
    if (mem->banks != NULL) {
        for (uint32_t b = 0U; b < IVORY_MERLIN_NUM_MEM_BANKS; b++) {
            IvoryMemBank *bank = &mem->banks->bank[b];
            if (bank->words != NULL && bank->word_count > 0U) {
                emu_sparse_zero(bank->words, (size_t)bank->word_count * sizeof(IvoryWord));
            }
        }
    } else if (mem->ram && mem->ram_words > 0U) {
        emu_sparse_zero(mem->ram, (size_t)mem->ram_words * sizeof(IvoryWord));
    }
    if (mem->vram && mem->vram_words > 0U) {
        memset(mem->vram, 0, (size_t)mem->vram_words * sizeof(IvoryWord));
    }
    if (mem->io_sram) {
        memset(mem->io_sram, 0, (size_t)MERLIN_IO_SRAM_WORDS * sizeof(IvoryWord));
    }
    ivory_mem_invalidate_map_cache(mem);
    ivory_dcache_flush(mem->dcache);
    ivory_boot_comm_init_xl1200(mem);
    ivory_mem_clear_dirty_bitmaps(mem);
    ivory_mem_watch_clear_hit(mem);
    if (mem->board != NULL) {
        merlin_sync_eco_from_mem(mem->board, mem);
    }
}

void ivory_mem_mark_ram_dirty(IvoryMem *mem, uint32_t pma_start, uint32_t word_count) {
    if (!mem || word_count == 0U) {
        return;
    }
    if (pma_start < mem->ram_words) {
        uint64_t end64 = (uint64_t)pma_start + (uint64_t)word_count - 1U;
        if (end64 >= (uint64_t)mem->ram_words) {
            end64 = (uint64_t)mem->ram_words - 1U;
        }
        uint32_t first_page = pma_start / IVORY_SNAP_PAGE_WORDS;
        uint32_t last_page = (uint32_t)(end64 / IVORY_SNAP_PAGE_WORDS);
        for (uint32_t p = first_page; p <= last_page; p++) {
            ivory_mem_note_ram_write_pma(mem, p << IVORY_PAGE_OFFSET_BITS);
        }
        return;
    }
    if (mem->banks != NULL && is_exp_mem_pma(pma_start)) {
        uint32_t idx = pma_start >> 28;
        const IvoryMemBank *bank = &mem->banks->bank[idx];
        uint32_t off = pma_start & UINT32_C(0x0FFFFFFF);
        if (off >= bank->word_count) {
            return;
        }
        uint64_t end64 = (uint64_t)off + (uint64_t)word_count - 1U;
        if (end64 >= (uint64_t)bank->word_count) {
            end64 = (uint64_t)bank->word_count - 1U;
        }
        uint32_t first_page = off / IVORY_SNAP_PAGE_WORDS;
        uint32_t last_page = (uint32_t)(end64 / IVORY_SNAP_PAGE_WORDS);
        for (uint32_t p = first_page; p <= last_page; p++) {
            ivory_mem_note_ram_write_pma(mem, bank->base_pma + (p << IVORY_PAGE_OFFSET_BITS));
        }
    }
}

void ivory_mem_clear_dirty_bitmaps(IvoryMem *mem) {
    if (!mem) {
        return;
    }
    if (mem->banks != NULL) {
        for (uint32_t b = 0U; b < IVORY_MERLIN_NUM_MEM_BANKS; b++) {
            IvoryMemBank *bank = &mem->banks->bank[b];
            if (bank->dirty_bitmap != NULL && bank->dirty_bm_words > 0U) {
                memset(bank->dirty_bitmap, 0, (size_t)bank->dirty_bm_words * sizeof(uint64_t));
            }
        }
    } else if (mem->ram_dirty_bitmap && mem->ram_dirty_words > 0U) {
        memset(mem->ram_dirty_bitmap, 0, (size_t)mem->ram_dirty_words * sizeof(uint64_t));
    }
    if (mem->vram_dirty_bitmap && mem->vram_dirty_words > 0U) {
        memset(mem->vram_dirty_bitmap, 0, (size_t)mem->vram_dirty_words * sizeof(uint64_t));
    }
}

bool ivory_mem_watch_add(IvoryMem *mem, bool is_vma, uint32_t addr, uint32_t *out_idx) {
    if (!mem) {
        return false;
    }
    for (uint32_t i = 0U; i < IVORY_MAX_WATCHPOINTS; i++) {
        if (mem->watchpoints[i].active &&
            mem->watchpoints[i].is_vma == is_vma &&
            mem->watchpoints[i].addr == addr) {
            if (out_idx) {
                *out_idx = i;
            }
            return true;
        }
    }
    for (uint32_t i = 0U; i < IVORY_MAX_WATCHPOINTS; i++) {
        if (!mem->watchpoints[i].active) {
            mem->watchpoints[i].active = true;
            mem->watchpoints[i].is_vma = is_vma;
            mem->watchpoints[i].addr = addr;
            mem->num_watchpoints++;
            mem->map_epoch++;
            mem->code_map_epoch++;
            if (out_idx) {
                *out_idx = i;
            }
            return true;
        }
    }
    return false;
}

bool ivory_mem_watch_clear(IvoryMem *mem, int idx) {
    if (!mem) {
        return false;
    }
    if (idx < 0) {
        memset(mem->watchpoints, 0, sizeof(mem->watchpoints));
        mem->num_watchpoints = 0U;
        ivory_mem_watch_clear_hit(mem);
        mem->map_epoch++;
        mem->code_map_epoch++;
        return true;
    }
    if ((uint32_t)idx >= IVORY_MAX_WATCHPOINTS || !mem->watchpoints[idx].active) {
        return false;
    }
    mem->watchpoints[idx].active = false;
    mem->watchpoints[idx].is_vma = false;
    mem->watchpoints[idx].addr = 0U;
    uint32_t count = 0U;
    for (uint32_t i = 0U; i < IVORY_MAX_WATCHPOINTS; i++) {
        if (mem->watchpoints[i].active) {
            count++;
        }
    }
    mem->num_watchpoints = count;
    if (mem->watch_hit && mem->watch_hit_idx == (uint32_t)idx) {
        ivory_mem_watch_clear_hit(mem);
    }
    mem->map_epoch++;
    mem->code_map_epoch++;
    return true;
}

void ivory_mem_watch_clear_hit(IvoryMem *mem) {
    if (!mem) {
        return;
    }
    mem->watch_hit = false;
    mem->watch_hit_idx = 0U;
    mem->watch_hit_pma = 0U;
    mem->watch_hit_vma = 0U;
    mem->watch_hit_old.raw = 0U;
    mem->watch_hit_new.raw = 0U;
}

void ivory_boot_comm_init_xl1200(IvoryMem *mem) {
    if (!mem) {
        return;
    }
    const IvoryWord nil_word =
        ivory_make_word(IVORY_CDR_NEXT, DTP_NIL, IVORY_VMA_EQUALS_PMA_BASE | IVORY_NIL_PMA);

    /*
     * Stage-0 XL1200 Boot Communication Area (0xFFFE0000..0xFFFE001F, sysdf1.lisp:155-167).
     * Initialize unused standalone slots (including 0xFFFE0000 *BOOT-EMB-COMMUNICATION-AREA*,
     * 0xFFFE0005..0xFFFE0006, 0xFFFE0008..0xFFFE0009) to canonical DTP_NIL (0xF8041200)
     * so standalone XL1200 reads NIL instead of trapping on unbound DTP_NULL.
     * 0xFFFE0004 (*BOOT-SPY-PC*) points to the 3-word Stage-0 halt vector at 0xFFFE0010..0xFFFE0012.
     */
    for (uint32_t i = 0U; i < 0x20U; i++) {
        mem->boot_comm[i] = nil_word;
    }
    mem->boot_comm[0x01] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x209));
    mem->boot_comm[0x02] = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8000100));
    mem->boot_comm[0x03] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0x0E00));
    /*
     * *BOOT-SPY-PC* (0xFFFE0004, sysdf1.lisp:155-167):
     * Standalone XL1200 has no external spy/FEP debugger host. Point *BOOT-SPY-PC*
     * to a 3-word Stage-0 Boot ROM halt vector at 0xFFFE0010..0xFFFE0012:
     *   +0 (0xFFFE0010): called by IFEP Shutdown / Remote Debugger
     *   +2 (0xFFFE0012): jumped to by IFEP fatal-trap handler
     */
    mem->boot_comm[0x04] =
        ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, IVORY_BOOT_SPY_HALT_VMA);
    /*
     * *BOOT-SPY-BLOCK-ADDRESS* (0xFFFE0007): placed at 0xF8000F00 (cleanly above
     * boot stack 0xF8000100..0xF8000EFF and below overlays 0xF8001000.. so
     * GENERA_8_3.ILOD loadmap entry 0 at 0xF8040000..0xF8050BFF never clobbers it).
     * *BOOT-PROM-VERSION* (0xFFFE000A): Stage-1 Boot ROM version (316, matching
     * XL1201; distinct from Stage-2 Device PROM version 330 at +0x36).
     */
    mem->boot_comm[0x07] = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, UINT32_C(0xF8000F00));
    mem->boot_comm[0x0A] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 316U);

    IvoryWord spy_halt_word;
    spy_halt_word.raw = 0U;
    spy_halt_word.packed_instr.even_instr = ((uint32_t)OP_HALT << 10);
    spy_halt_word.packed_instr.odd_instr = ((uint32_t)OP_HALT << 10);
    spy_halt_word.packed_instr.top_bits = 3U;
    spy_halt_word.packed_instr.seq_code = IVORY_SEQ_PC_EVEN_2_ODD_3;
    for (uint32_t i = 0U; i < IVORY_BOOT_SPY_HALT_WORDS; i++) {
        mem->boot_comm[IVORY_BOOT_SPY_HALT_OFFSET + i] = spy_halt_word;
    }

    /*
     * Merlin Main Board 16-byte ID ROM at PMA 0x07FE0020..0x07FE002F (#o777400040)
     * and fallback ID ROM at PMA 0x07FE0030..0x07FE003F (#o777400060)
     * (genera-original/sys.sct/i-sys/configuration.lisp:102-123, 400-414).
     * Read via BLOCK-READ :FIXNUM-ONLY T:
     *   bytes 0..3: little-endian serial number (default 1200 = 0x000004B0)
     *   bytes 4..5: little-endian manufacture date in days since 1982-01-01 (default 3650 = 0x0E42)
     */
    const IvoryWord zero_fixnum = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);
    for (uint32_t i = 0x20U; i < IVORY_BOOT_COMM_AREA_WORDS; i++) {
        mem->boot_comm[i] = zero_fixnum;
    }
    const bool custom_id = (mem->board != NULL) && ((mem->board->main_id_flags & 1U) != 0U);
    const uint32_t serial = custom_id ? mem->board->main_serial : UINT32_C(1200);
    const uint16_t mfg_days = custom_id ? mem->board->main_mfg_days : (uint16_t)3650U;
    const uint32_t id_bytes[6] = {
        (serial >>  0) & 0xFFU,
        (serial >>  8) & 0xFFU,
        (serial >> 16) & 0xFFU,
        (serial >> 24) & 0xFFU,
        ((uint32_t)mfg_days >> 0) & 0xFFU,
        ((uint32_t)mfg_days >> 8) & 0xFFU
    };
    for (uint32_t i = 0U; i < 6U; i++) {
        IvoryWord byte_word = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, id_bytes[i]);
        mem->boot_comm[0x20U + i] = byte_word;
        mem->boot_comm[0x30U + i] = byte_word;
    }

    /*
     * BOOT-DATA-AREA at *BOOT-SPY-BLOCK-ADDRESS* (0xF8000F00 / PMA 0x00000F00,
     * sysdf1.lisp:175-190). :REFERENCE-OFFSET #o56 (0x2E) precedes 11 fields (+0x2E..+0x38):
     *   +0x2E BOOT-SPY-COMMAND = %SPY-COMMAND-RUN (0)
     *   +0x2F BOOT-SPY-STATUS  = %SPY-STATUS-RUNNING (0)
     *   +0x30..+0x38 CRASH-ACTION..BOOT-SELECTED-CONSOLE-TYPE = NIL
     */
    const uint32_t spy_block_pma = UINT32_C(0x00000F00);
    if (mem->ram && mem->ram_words > spy_block_pma + UINT32_C(0x38)) {
        mem->ram[(size_t)spy_block_pma + (size_t)0x2E] =
            ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);
        mem->ram[(size_t)spy_block_pma + (size_t)0x2F] =
            ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);
        for (uint32_t off = UINT32_C(0x30); off <= UINT32_C(0x38); off++) {
            mem->ram[(size_t)spy_block_pma + (size_t)off] = nil_word;
        }
    }
}

IvoryStatus ivory_mem_raw_read_pma(IvoryMem *mem, uint32_t pma, IvoryWord *out) {
    if (!mem || !out) {
        return IVORY_ERR_INVALID_ARG;
    }

    if (mem->ram && pma < mem->ram_words) {
        *out = mask_ivory_word(mem->ram[(size_t)pma]);
        return IVORY_OK;
    }

    if (is_exp_mem_pma(pma)) {
        if (mem->banks != NULL) {
            uint32_t idx = pma >> 28;
            const IvoryMemBank *bank = &mem->banks->bank[idx];
            uint32_t off = pma & UINT32_C(0x0FFFFFFF);
            if (bank->words != NULL && off < bank->word_count) {
                *out = mask_ivory_word(bank->words[(size_t)off]);
                return IVORY_OK;
            }
        }
        return IVORY_ERR_BUS_FAULT;
    }

    if (pma >= IVORY_BOOT_COMM_AREA_PMA &&
        pma < IVORY_BOOT_COMM_AREA_PMA + IVORY_BOOT_COMM_AREA_WORDS) {
        *out = mask_ivory_word(mem->boot_comm[pma - IVORY_BOOT_COMM_AREA_PMA]);
        return IVORY_OK;
    }

    if (pma >= IVORY_BOOT_PROM_BASE_PMA && pma <= IVORY_BOOT_PROM_END_PMA) {
        uint32_t off = pma - IVORY_BOOT_PROM_BASE_PMA;
        if (!mem->boot_prom || off >= mem->boot_prom_words) {
            return IVORY_ERR_BUS_FAULT;
        }
        *out = mask_ivory_word(mem->boot_prom[off]);
        return IVORY_OK;
    }

    if (pma >= MERLIN_IO_BOARD0_BASE_PMA &&
        pma < MERLIN_IO_BOARD0_BASE_PMA + MERLIN_IO_SRAM_WORDS) {
        if (!mem->io_sram) {
            return IVORY_ERR_BUS_FAULT;
        }
        *out = mask_ivory_word(mem->io_sram[pma - MERLIN_IO_BOARD0_BASE_PMA]);
        return IVORY_OK;
    }

    if (pma >= MERLIN_VRAM_BASE_PMA && pma < MERLIN_VRAM_BASE_PMA + mem->vram_words) {
        if (!mem->vram) {
            return IVORY_ERR_BUS_FAULT;
        }
        *out = mask_ivory_word(mem->vram[pma - MERLIN_VRAM_BASE_PMA]);
        return IVORY_OK;
    }

    if (is_board1_pma(pma)) {
        return IVORY_ERR_BUS_FAULT;
    }

    if (pma >= MERLIN_VME_DIRECT_BASE_PMA) {
        if (mem->board && mem->board->vme) {
            IvoryStatus st = vme_bus_direct_read(mem->board->vme, pma, out);
            if (st == IVORY_OK) {
                *out = mask_ivory_word(*out);
            }
            return st;
        }
        return IVORY_ERR_BUS_FAULT;
    }

    if (is_merlin_mmio_pma(pma) && mem->board) {
        IvoryStatus st = merlin_io_read(mem->board, pma, out);
        if (st == IVORY_OK) {
            *out = mask_ivory_word(*out);
        }
        return st;
    }

    return IVORY_ERR_BUS_FAULT;
}

IvoryStatus ivory_mem_raw_write_pma(IvoryMem *mem, uint32_t pma, IvoryWord val) {
    if (!mem) {
        return IVORY_ERR_INVALID_ARG;
    }
    IvoryWord masked = mask_ivory_word(val);

    if (mem->ram && pma < mem->ram_words) {
        check_pma_watchpoint(mem, pma, mem->ram[(size_t)pma], masked);
        mem->ram[(size_t)pma] = masked;
        ivory_mem_note_ram_write_pma(mem, pma);
        return IVORY_OK;
    }

    if (is_exp_mem_pma(pma)) {
        if (mem->banks != NULL) {
            uint32_t idx = pma >> 28;
            IvoryMemBank *bank = &mem->banks->bank[idx];
            uint32_t off = pma & UINT32_C(0x0FFFFFFF);
            if (bank->words != NULL && off < bank->word_count) {
                check_pma_watchpoint(mem, pma, bank->words[(size_t)off], masked);
                bank->words[(size_t)off] = masked;
                ivory_mem_note_ram_write_pma(mem, pma);
                return IVORY_OK;
            }
        }
        return IVORY_ERR_BUS_FAULT;
    }

    if (pma >= IVORY_BOOT_COMM_AREA_PMA &&
        pma < IVORY_BOOT_COMM_AREA_PMA + IVORY_BOOT_COMM_AREA_WORDS) {
        /* Boot Communication Area (0x07FE0000..0x07FE003F) is read-only Boot ROM
         * (sysdf1.lisp:153-154); ignore guest writes silently without mutating ROM. */
        return IVORY_OK;
    }

    if (pma >= IVORY_BOOT_PROM_BASE_PMA && pma <= IVORY_BOOT_PROM_END_PMA) {
        return IVORY_ERR_BUS_FAULT;
    }

    if (pma >= MERLIN_IO_BOARD0_BASE_PMA &&
        pma < MERLIN_IO_BOARD0_BASE_PMA + MERLIN_IO_SRAM_WORDS) {
        if (!mem->io_sram) {
            return IVORY_ERR_BUS_FAULT;
        }
        uint32_t idx = pma - MERLIN_IO_BOARD0_BASE_PMA;
        check_pma_watchpoint(mem, pma, mem->io_sram[idx], masked);
        mem->io_sram[idx] = masked;
        return IVORY_OK;
    }

    if (pma >= MERLIN_VRAM_BASE_PMA && pma < MERLIN_VRAM_BASE_PMA + mem->vram_words) {
        if (!mem->vram) {
            return IVORY_ERR_BUS_FAULT;
        }
        uint32_t idx = pma - MERLIN_VRAM_BASE_PMA;
        check_pma_watchpoint(mem, pma, mem->vram[idx], masked);
        mem->vram[idx] = masked;
        mark_bitmap_page(mem->vram_dirty_bitmap, mem->vram_dirty_words,
                         idx / IVORY_SNAP_PAGE_WORDS);
        if (mem->board) {
            mem->board->vram_write_count++;
            __atomic_store_n(&mem->board->console.vram_dirty, true, __ATOMIC_RELEASE);
        }
        return IVORY_OK;
    }

    if (is_board1_pma(pma)) {
        return IVORY_ERR_BUS_FAULT;
    }

    if (pma >= MERLIN_VME_DIRECT_BASE_PMA) {
        check_pma_watchpoint(mem, pma, (IvoryWord){ .raw = 0U }, masked);
        if (mem->board && mem->board->vme) {
            return vme_bus_direct_write(mem->board->vme, pma, masked);
        }
        return IVORY_ERR_BUS_FAULT;
    }

    if (is_merlin_mmio_pma(pma) && mem->board) {
        check_pma_watchpoint(mem, pma, (IvoryWord){ .raw = 0U }, masked);
        return merlin_io_write(mem->board, pma, masked);
    }

    return IVORY_ERR_BUS_FAULT;
}

/* ========================================================================== *
 * 2. MAP CACHE & PAGE HASH TABLE (PHT)                                       *
 * ========================================================================== */

static bool pht_search_no_trap(IvoryCpu *cpu, uint32_t vma, uint32_t *out_entry_pma,
                               IvoryPhtEntry *out_entry, bool *out_found);

static inline void ic_map_plru_touch(uint8_t *plru, uint32_t way) {
    uint8_t b = *plru;
    switch (way) {
    case 0U: b = (uint8_t)((b | 0x01U) | 0x02U); break;
    case 1U: b = (uint8_t)((b | 0x01U) & ~0x02U); break;
    case 2U: b = (uint8_t)((b & ~0x01U) | 0x04U); break;
    default: b = (uint8_t)((b & ~0x01U) & ~0x04U); break;
    }
    *plru = b;
}

static inline uint32_t ic_map_plru_victim(uint8_t b) {
    if ((b & 0x01U) == 0U) {
        return (b & 0x02U) ? 1U : 0U;
    }
    return (b & 0x04U) ? 3U : 2U;
}

void ivory_mem_invalidate_map_cache(IvoryMem *mem) {
    if (!mem) {
        return;
    }
    memset(mem->map_cache, 0, sizeof(mem->map_cache));
    if (mem->dcache != NULL) {
        memset(mem->dcache->ic_map_cache, 0, sizeof(mem->dcache->ic_map_cache));
        memset(mem->dcache->ic_map_plru, 0, sizeof(mem->dcache->ic_map_plru));
    }
    ivory_dcache_flush(mem->dcache);
    mem->map_epoch++;
    mem->code_map_epoch++;
}

void ivory_mem_invalidate_map_entry(IvoryMem *mem, uint32_t vma) {
    if (!mem) {
        return;
    }
    uint32_t vpn = vma >> IVORY_PAGE_OFFSET_BITS;
    uint32_t idx = vpn & (IVORY_EMU_MAP_CACHE_SIZE - 1U);
    IvoryMapCacheEntry *entry = &mem->map_cache[idx];
    bool code_invalidated = false;

    if (entry->valid && entry->vpn == vpn) {
        if (mem->dcache == NULL && entry->used_for_icache) {
            code_invalidated = true;
        }
        entry->valid = false;
        entry->used_for_icache = false;
        entry->host_page = NULL;
    }

    if (mem->dcache != NULL) {
        uint32_t ic_set = vpn & (IVORY_IC_MAP_SETS - 1U);
        IvoryIcMapEntry *ways = mem->dcache->ic_map_cache[ic_set];
        for (uint32_t w = 0U; w < IVORY_IC_MAP_WAYS; w++) {
            if (ways[w].host_page != NULL && ways[w].vpn == vpn) {
                ways[w].host_page = NULL;
                ways[w].ppn_tag = IVORY_DCACHE_EMPTY_PPN;
                code_invalidated = true;
            }
        }
    }

    if (code_invalidated) {
        mem->code_map_epoch++;
    }
    mem->map_epoch++;
}

void ivory_mem_load_map_entry(IvoryMem *mem, uint32_t vma, uint32_t pht1_raw,
                              bool only_if_matching) {
    if (!mem) {
        return;
    }
    uint32_t vpn = vma >> IVORY_PAGE_OFFSET_BITS;
    uint32_t idx = vpn & (IVORY_EMU_MAP_CACHE_SIZE - 1U);
    IvoryMapCacheEntry *entry = &mem->map_cache[idx];

    uint32_t new_ppn       = (pht1_raw >> 8) & UINT32_C(0x00FFFFFF);
    bool new_modified      = ((pht1_raw >> 7) & 1U) != 0U;
    bool new_write_protect = ((pht1_raw >> 6) & 1U) != 0U;
    bool new_cache_inhibit = ((pht1_raw >> 5) & 1U) != 0U;
    bool new_tt            = ((pht1_raw >> 4) & 1U) != 0U;
    uint8_t new_eph_ref    = (uint8_t)(pht1_raw & 0x0FU);
    IvoryWord *new_host_pg = !new_cache_inhibit
                                 ? ivory_mem_resolve_pma_page(mem, new_ppn)
                                 : NULL;

    bool data_matched = (entry->valid && entry->vpn == vpn);
    bool data_updated = !only_if_matching || data_matched;
    bool code_mapping_changed = false;

    if (mem->dcache != NULL) {
        /*
         * Split I/D Map Cache coherence: data reloads into mem->map_cache NEVER
         * evict dcache->ic_map_cache entries and NEVER bump code_map_epoch.
         * Update ic_map_cache ONLY if `vpn` is already present in ic_map_cache
         * (including when only_if_matching==true even if data TLB evicted `vpn`).
         */
        uint32_t new_ppn_tag = new_ppn | (new_tt ? IVORY_DCACHE_TT_FLAG : 0U);
        uint32_t ic_set = vpn & (IVORY_IC_MAP_SETS - 1U);
        IvoryIcMapEntry *ways = mem->dcache->ic_map_cache[ic_set];
        for (uint32_t w = 0U; w < IVORY_IC_MAP_WAYS; w++) {
            if (ways[w].host_page != NULL && ways[w].vpn == vpn) {
                if (new_host_pg == NULL) {
                    ways[w].host_page = NULL;
                    ways[w].ppn_tag = IVORY_DCACHE_EMPTY_PPN;
                    code_mapping_changed = true;
                } else if (ways[w].ppn_tag != new_ppn_tag ||
                           ways[w].host_page != new_host_pg) {
                    ways[w].ppn_tag = new_ppn_tag;
                    ways[w].host_page = new_host_pg;
                    code_mapping_changed = true;
                }
            }
        }

        if (data_updated) {
            entry->vpn             = vpn;
            entry->ppn             = new_ppn;
            entry->modified        = new_modified;
            entry->write_protect   = new_write_protect;
            entry->cache_inhibit   = new_cache_inhibit;
            entry->transport_trap  = new_tt;
            entry->ephemeral_ref   = new_eph_ref;
            entry->valid           = true;
            entry->host_page       = new_host_pg;
            entry->used_for_icache = false;
        }
    } else {
        if (!data_updated) {
            return;
        }
        bool old_valid         = entry->valid;
        bool old_icache        = entry->used_for_icache;
        uint32_t old_vpn       = entry->vpn;
        uint32_t old_ppn       = entry->ppn;
        bool old_tt            = entry->transport_trap;
        IvoryWord *old_host_pg = entry->host_page;

        if (old_valid && old_icache) {
            if (old_vpn != vpn || old_ppn != new_ppn ||
                old_tt != new_tt || old_host_pg != new_host_pg) {
                code_mapping_changed = true;
            }
        }

        entry->vpn             = vpn;
        entry->ppn             = new_ppn;
        entry->modified        = new_modified;
        entry->write_protect   = new_write_protect;
        entry->cache_inhibit   = new_cache_inhibit;
        entry->transport_trap  = new_tt;
        entry->ephemeral_ref   = new_eph_ref;
        entry->valid           = true;
        entry->host_page       = new_host_pg;
        entry->used_for_icache = (old_valid && old_icache && !code_mapping_changed);
    }

    if (data_updated || code_mapping_changed) {
        mem->map_epoch++;
    }
    if (code_mapping_changed) {
        mem->code_map_epoch++;
    }
}

const IvoryWord *ivory_mem_resolve_icache_page(IvoryCpu *cpu, uint32_t vma,
                                               uint64_t *out_epoch,
                                               uint32_t *out_ppn_tag) {
    if (!cpu || !cpu->mem) {
        return NULL;
    }
    IvoryMem *mem = cpu->mem;
    if (mem->num_watchpoints > 0U || is_stack_cache_shadowed(cpu, vma, DTP_LOCATIVE)) {
        return NULL;
    }

    /* Do not cache a page that overlaps the live control stack cache window [lb, lb+127] */
    uint32_t sc_lo = cpu->stack_cache_lower_bound;
    if (sc_lo != 0U || cpu->sp.q.pointer != 0U) {
        uint32_t sc_hi = sc_lo + IVORY_EMU_STACK_CACHE_SIZE - 1U;
        uint32_t page_start = vma & ~UINT32_C(0xFF);
        uint32_t page_end = page_start | UINT32_C(0xFF);
        if (sc_lo <= sc_hi) {
            if (page_end >= sc_lo && page_start <= sc_hi) {
                return NULL;
            }
        } else {
            if (page_end >= sc_lo || page_start <= sc_hi) {
                return NULL;
            }
        }
    }

    if (((vma >> 27) & 0x1FU) == IVORY_WIRED_VMA_EQUALS_PMA_ZONE) {
        uint32_t pma = vma & IVORY_VMA_EQUALS_PMA_MASK;
        uint32_t base_pma = pma & ~UINT32_C(0xFF);
        if (mem->ram != NULL &&
            base_pma < mem->ram_words &&
            (mem->ram_words - base_pma) >= IVORY_SNAP_PAGE_WORDS) {
            if (out_epoch) {
                *out_epoch = mem->code_map_epoch;
            }
            if (out_ppn_tag) {
                *out_ppn_tag = base_pma >> IVORY_PAGE_OFFSET_BITS;
            }
            return &mem->ram[(size_t)base_pma];
        }
        if (mem->boot_prom != NULL &&
            pma >= IVORY_BOOT_PROM_BASE_PMA &&
            pma <= IVORY_BOOT_PROM_END_PMA) {
            /* First 256-word PROM page overlaps boot_comm[0..63]; route via raw_read_pma */
            if (base_pma < IVORY_BOOT_COMM_AREA_PMA + IVORY_BOOT_COMM_AREA_WORDS &&
                (base_pma + IVORY_SNAP_PAGE_WORDS) > IVORY_BOOT_COMM_AREA_PMA) {
                return NULL;
            }
            uint32_t off = base_pma - IVORY_BOOT_PROM_BASE_PMA;
            if (off < mem->boot_prom_words &&
                (mem->boot_prom_words - off) >= IVORY_SNAP_PAGE_WORDS) {
                if (out_epoch) {
                    *out_epoch = mem->code_map_epoch;
                }
                if (out_ppn_tag) {
                    *out_ppn_tag = IVORY_DCACHE_PROM_SENTINEL |
                                   (off >> IVORY_PAGE_OFFSET_BITS);
                }
                return &mem->boot_prom[off];
            }
        }
        return NULL;
    }

    uint32_t vpn = vma >> IVORY_PAGE_OFFSET_BITS;
    if (MEM_LIKELY(mem->dcache != NULL)) {
        IvoryDcache *dcache = mem->dcache;
        uint32_t ic_set = vpn & (IVORY_IC_MAP_SETS - 1U);
        IvoryIcMapEntry *ways = dcache->ic_map_cache[ic_set];

        /* 1. Fast hit in dedicated 4-way Instruction Map Cache (decoupled from data TLB) */
        for (uint32_t w = 0U; w < IVORY_IC_MAP_WAYS; w++) {
            if (ways[w].host_page != NULL && ways[w].vpn == vpn) {
                ic_map_plru_touch(&dcache->ic_map_plru[ic_set], w);
                if (out_epoch) {
                    *out_epoch = mem->code_map_epoch;
                }
                if (out_ppn_tag) {
                    *out_ppn_tag = ways[w].ppn_tag;
                }
                return ways[w].host_page;
            }
        }

        /* 2. Miss: borrow existing valid translation from data map_cache if present,
         *    otherwise walk PHT without disturbing data entries in mem->map_cache. */
        const IvoryWord *host_page = NULL;
        uint32_t ppn_tag = IVORY_DCACHE_EMPTY_PPN;
        const IvoryMapCacheEntry *mc = &mem->map_cache[vpn & (IVORY_EMU_MAP_CACHE_SIZE - 1U)];
        if (mc->valid && mc->vpn == vpn) {
            if (mc->host_page == NULL) {
                return NULL;
            }
            host_page = mc->host_page;
            ppn_tag = (mc->ppn & UINT32_C(0x00FFFFFF)) |
                      (mc->transport_trap ? IVORY_DCACHE_TT_FLAG : 0U);
        } else {
            uint32_t entry_pma = 0U;
            IvoryPhtEntry pht;
            bool found = false;
            if (!pht_search_no_trap(cpu, vma, &entry_pma, &pht, &found) ||
                !found || pht.pht0.bits.fault_request != 0U) {
                return NULL;
            }
            if (pht.pht0.bits.age != 0U) {
                pht.pht0.bits.age = 0U;
                IvoryWord updated0 = { .raw = pht.pht0.raw };
                if (ivory_mem_raw_write_pma(mem, entry_pma, updated0) != IVORY_OK) {
                    return NULL;
                }
            }
            uint32_t pht1_raw = (uint32_t)pht.pht1.raw;
            uint32_t new_ppn = (pht1_raw >> 8) & UINT32_C(0x00FFFFFF);
            bool new_cache_inhibit = ((pht1_raw >> 5) & 1U) != 0U;
            bool new_tt = ((pht1_raw >> 4) & 1U) != 0U;
            uint32_t reloads = cpu->scratchpad[IVORY_REG_COUNT_MAP_RELOADS - 01000].q.pointer + 1U;
            cpu->scratchpad[IVORY_REG_COUNT_MAP_RELOADS - 01000] =
                ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, reloads);
            if (new_cache_inhibit) {
                return NULL;
            }
            host_page = ivory_mem_resolve_pma_page(mem, new_ppn);
            if (host_page == NULL) {
                return NULL;
            }
            ppn_tag = new_ppn | (new_tt ? IVORY_DCACHE_TT_FLAG : 0U);
        }

        /* 3. Insert into 4-way ic_map_cache; only bump code_map_epoch if evicting a live code slot */
        uint32_t victim = IVORY_IC_MAP_WAYS;
        for (uint32_t w = 0U; w < IVORY_IC_MAP_WAYS; w++) {
            if (ways[w].host_page == NULL) {
                victim = w;
                break;
            }
        }
        if (victim == IVORY_IC_MAP_WAYS) {
            victim = ic_map_plru_victim(dcache->ic_map_plru[ic_set]);
            /* Evicting a tracked code VPN: bump code_map_epoch so asm_l0/ic_l0 cannot retain it */
            mem->code_map_epoch++;
        }
        ways[victim].vpn = vpn;
        ways[victim].ppn_tag = ppn_tag;
        ways[victim].host_page = host_page;
        ic_map_plru_touch(&dcache->ic_map_plru[ic_set], victim);

        if (out_epoch) {
            *out_epoch = mem->code_map_epoch;
        }
        if (out_ppn_tag) {
            *out_ppn_tag = ppn_tag;
        }
        return host_page;
    }

    IvoryMapCacheEntry *mc = &mem->map_cache[vpn & (IVORY_EMU_MAP_CACHE_SIZE - 1U)];
    if (MEM_UNLIKELY(!mc->valid || mc->vpn != vpn)) {
        uint32_t entry_pma = 0U;
        IvoryPhtEntry pht;
        bool found = false;
        if (!pht_search_no_trap(cpu, vma, &entry_pma, &pht, &found) ||
            !found || pht.pht0.bits.fault_request != 0U) {
            return NULL;
        }
        if (pht.pht0.bits.age != 0U) {
            pht.pht0.bits.age = 0U;
            IvoryWord updated0 = { .raw = pht.pht0.raw };
            if (ivory_mem_raw_write_pma(mem, entry_pma, updated0) != IVORY_OK) {
                return NULL;
            }
        }
        ivory_mem_load_map_entry(mem, vma, (uint32_t)pht.pht1.raw, false);

        uint32_t reloads = cpu->scratchpad[IVORY_REG_COUNT_MAP_RELOADS - 01000].q.pointer + 1U;
        cpu->scratchpad[IVORY_REG_COUNT_MAP_RELOADS - 01000] =
            ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, reloads);
    }

    if (mc->valid && mc->vpn == vpn && mc->host_page != NULL) {
        mc->used_for_icache = true;
        if (out_epoch) {
            *out_epoch = mem->code_map_epoch;
        }
        if (out_ppn_tag) {
            *out_ppn_tag = (mc->ppn & UINT32_C(0x00FFFFFF)) |
                           (mc->transport_trap ? IVORY_DCACHE_TT_FLAG : 0U);
        }
        return mc->host_page;
    }
    return NULL;
}

static bool pht_get_base_and_mask(const IvoryCpu *cpu, uint32_t *out_base_pma,
                                  uint32_t *out_bucket_mask) {
    IvoryWord base = cpu->scratchpad[IVORY_REG_PHT_BASE - 01000];
    IvoryWord mask = cpu->scratchpad[IVORY_REG_PHT_MASK - 01000];

    if (base.q.data_type == DTP_NULL && base.q.pointer == 0U) {
        return false;
    }

    uint32_t base_pma;
    if (base.q.data_type == DTP_PHYSICAL_ADDRESS) {
        base_pma = base.q.pointer;
    } else if (((base.q.pointer >> 27) & 0x1FU) == IVORY_WIRED_VMA_EQUALS_PMA_ZONE) {
        base_pma = base.q.pointer & IVORY_VMA_EQUALS_PMA_MASK;
    } else {
        base_pma = base.q.pointer;
    }

    *out_base_pma = base_pma;
    /* Bits <27:3> hold ((num_buckets - 1) << 3); top bits <31:28> are software flags */
    *out_bucket_mask = mask.q.pointer & UINT32_C(0x0FFFFFF8);
    return true;
}

/* ========================================================================== *
 * 2b. SIDE-EFFECT-FREE DEBUGGER PEEK API                                     *
 * ========================================================================== */

bool ivory_mem_peek_pma(const IvoryMem *mem, uint32_t pma, IvoryWord *out) {
    if (!mem || !out) {
        return false;
    }

    if (mem->ram && pma < mem->ram_words) {
        *out = mask_ivory_word(mem->ram[(size_t)pma]);
        return true;
    }

    if (is_exp_mem_pma(pma)) {
        if (mem->banks != NULL) {
            uint32_t idx = pma >> 28;
            const IvoryMemBank *bank = &mem->banks->bank[idx];
            uint32_t off = pma & UINT32_C(0x0FFFFFFF);
            if (bank->words != NULL && off < bank->word_count) {
                *out = mask_ivory_word(bank->words[(size_t)off]);
                return true;
            }
        }
        return false;
    }

    if (pma >= IVORY_BOOT_COMM_AREA_PMA &&
        pma < IVORY_BOOT_COMM_AREA_PMA + IVORY_BOOT_COMM_AREA_WORDS) {
        *out = mask_ivory_word(mem->boot_comm[pma - IVORY_BOOT_COMM_AREA_PMA]);
        return true;
    }

    if (pma >= IVORY_BOOT_PROM_BASE_PMA && pma <= IVORY_BOOT_PROM_END_PMA) {
        uint32_t off = pma - IVORY_BOOT_PROM_BASE_PMA;
        if (!mem->boot_prom || off >= mem->boot_prom_words) {
            return false;
        }
        *out = mask_ivory_word(mem->boot_prom[off]);
        return true;
    }

    if (pma >= MERLIN_IO_BOARD0_BASE_PMA &&
        pma < MERLIN_IO_BOARD0_BASE_PMA + MERLIN_IO_SRAM_WORDS) {
        if (!mem->io_sram) {
            return false;
        }
        *out = mask_ivory_word(mem->io_sram[pma - MERLIN_IO_BOARD0_BASE_PMA]);
        return true;
    }

    if (pma >= MERLIN_VRAM_BASE_PMA && pma < MERLIN_VRAM_BASE_PMA + mem->vram_words) {
        if (!mem->vram) {
            return false;
        }
        *out = mask_ivory_word(mem->vram[pma - MERLIN_VRAM_BASE_PMA]);
        return true;
    }

    if (pma >= MERLIN_VME_DIRECT_BASE_PMA) {
        if (mem->board && mem->board->vme) {
            IvoryWord w = { 0 };
            if (vme_bus_direct_peek(mem->board->vme, pma, &w)) {
                *out = mask_ivory_word(w);
                return true;
            }
        }
        return false;
    }

    /* MMIO, Board 1, and out-of-range PMAs are never read during peek */
    return false;
}

static bool pht_peek_ppn(const IvoryCpu *cpu, uint32_t vma, uint32_t *out_ppn) {
    uint32_t base_pma = 0U;
    uint32_t bucket_mask = 0U;
    if (!pht_get_base_and_mask(cpu, &base_pma, &bucket_mask)) {
        return false;
    }

    uint32_t vpn = vma >> IVORY_PAGE_OFFSET_BITS;
    uint32_t num_buckets = (bucket_mask >> 3) + 1U;
    uint32_t state = vpn;

    for (uint32_t probe = 0U; probe < num_buckets; probe++) {
        uint32_t offset = (probe == 0U)
                              ? (ivory_pht_hash(vma) & bucket_mask)
                              : ((state << 3) & bucket_mask);

        bool end_chain = false;
        for (uint32_t i = 0U; i < 4U; i++) {
            uint32_t entry_pma = base_pma + offset + (i * 2U);
            IvoryWord pht0_word;
            if (!ivory_mem_peek_pma(cpu->mem, entry_pma, &pht0_word)) {
                return false;
            }

            IvoryPhtEntry entry;
            entry.pht0.raw = pht0_word.raw;
            entry.pht1.raw = 0U;

            if ((uint32_t)entry.pht0.bits.vpn == vpn) {
                if (entry.pht0.bits.fault_request != 0U) {
                    return false;
                }
                IvoryWord pht1_word;
                if (!ivory_mem_peek_pma(cpu->mem, entry_pma + 1U, &pht1_word)) {
                    return false;
                }
                entry.pht1.raw = pht1_word.raw;
                *out_ppn = (uint32_t)entry.pht1.bits.ppn;
                return true;
            }

            if (i == 3U) {
                end_chain = (entry.pht0.bits.end_collision_chain != 0U);
            }
        }

        if (end_chain) {
            return false;
        }

        state = ivory_pht_rehash_next(state);
    }

    return false;
}

bool ivory_mem_peek_vma(const IvoryCpu *cpu, uint32_t vma, IvoryWord *out,
                        uint32_t *out_pma) {
    if (!cpu || !cpu->mem || !out) {
        return false;
    }

    const IvoryMem *mem = cpu->mem;
    uint32_t pma = 0U;
    bool have_pma = false;

    if (((vma >> 27) & 0x1FU) == IVORY_WIRED_VMA_EQUALS_PMA_ZONE) {
        pma = vma & IVORY_VMA_EQUALS_PMA_MASK;
        have_pma = true;
    } else {
        uint32_t vpn = vma >> IVORY_PAGE_OFFSET_BITS;
        uint32_t idx = vpn & (IVORY_EMU_MAP_CACHE_SIZE - 1U);
        const IvoryMapCacheEntry *mc = &mem->map_cache[idx];
        if (mc->valid && mc->vpn == vpn) {
            pma = (mc->ppn << IVORY_PAGE_OFFSET_BITS) | (vma & 0xFFU);
            have_pma = true;
        } else {
            if (mem->dcache != NULL) {
                const IvoryIcMapEntry *ways =
                    mem->dcache->ic_map_cache[vpn & (IVORY_IC_MAP_SETS - 1U)];
                for (uint32_t w = 0U; w < IVORY_IC_MAP_WAYS; w++) {
                    if (ways[w].host_page != NULL && ways[w].vpn == vpn) {
                        uint32_t ic_ppn = ways[w].ppn_tag & UINT32_C(0x00FFFFFF);
                        pma = (ic_ppn << IVORY_PAGE_OFFSET_BITS) | (vma & 0xFFU);
                        have_pma = true;
                        break;
                    }
                }
            }
            if (!have_pma) {
                uint32_t ppn = 0U;
                if (pht_peek_ppn(cpu, vma, &ppn)) {
                    pma = (ppn << IVORY_PAGE_OFFSET_BITS) | (vma & 0xFFU);
                    have_pma = true;
                }
            }
        }
    }

    if (is_stack_cache_shadowed(cpu, vma, DTP_LOCATIVE)) {
        *out = mask_ivory_word(cpu->stack_cache[vma & (IVORY_EMU_STACK_CACHE_SIZE - 1U)]);
        if (out_pma) {
            *out_pma = have_pma ? pma : 0U;
        }
        return true;
    }

    if (!have_pma) {
        return false;
    }

    if (!ivory_mem_peek_pma(mem, pma, out)) {
        return false;
    }
    if (out_pma) {
        *out_pma = pma;
    }
    return true;
}

static inline uint8_t mem_accel_tier(const IvoryMem *mem) {
    return (mem->dcache != NULL) ? mem->dcache->accel_tier : (uint8_t)IVORY_ACCEL_PORTABLE64;
}

typedef enum PhtProbeResult {
    PHT_PROBE_MISS      = 0,
    PHT_PROBE_HIT       = 1,
    PHT_PROBE_END_CHAIN = 2,
    PHT_PROBE_BUS_ERROR = 3
} PhtProbeResult;

static inline PhtProbeResult pht_probe_bucket(IvoryMem *mem, uint32_t base_pma,
                                              uint32_t offset, uint32_t vpn,
                                              uint8_t accel_tier,
                                              uint32_t *out_entry_pma,
                                              IvoryPhtEntry *out_entry) {
    const IvoryWord *ram = mem->ram;
    uint32_t ram_words = mem->ram_words;
    uint64_t bucket_pma64 = (uint64_t)base_pma + (uint64_t)offset;
    bool end_chain = false;

    if (MEM_LIKELY(ram != NULL && bucket_pma64 + 8U <= (uint64_t)ram_words)) {
        uint32_t bucket_pma = (uint32_t)bucket_pma64;
        const IvoryWord *bucket = &ram[(size_t)bucket_pma];
        if (ivory_accel_uses_avx512(accel_tier)) {
            uint32_t lane_idx = 0U;
            int rc = ivory_pht_probe_bucket_avx512(bucket, vpn, &lane_idx, out_entry);
            if (rc == 1) {
                *out_entry_pma = bucket_pma + (lane_idx * 2U);
                return PHT_PROBE_HIT;
            }
            return (rc == 2) ? PHT_PROBE_END_CHAIN : PHT_PROBE_MISS;
        }
        if (ivory_accel_uses_avx2(accel_tier)) {
            uint32_t lane_idx = 0U;
            int rc = ivory_pht_probe_bucket_avx2(bucket, vpn, &lane_idx, out_entry);
            if (rc == 1) {
                *out_entry_pma = bucket_pma + (lane_idx * 2U);
                return PHT_PROBE_HIT;
            }
            return (rc == 2) ? PHT_PROBE_END_CHAIN : PHT_PROBE_MISS;
        }
        for (uint32_t i = 0U; i < 4U; i++) {
            IvoryPhtEntry entry;
            entry.pht0.raw = bucket[i * 2U].raw & IVORY_WORD_MASK;
            if ((uint32_t)entry.pht0.bits.vpn == vpn) {
                entry.pht1.raw = bucket[i * 2U + 1U].raw & IVORY_WORD_MASK;
                *out_entry_pma = bucket_pma + (i * 2U);
                *out_entry = entry;
                return PHT_PROBE_HIT;
            }
            if (i == 3U) {
                end_chain = (entry.pht0.bits.end_collision_chain != 0U);
            }
        }
    } else {
        for (uint32_t i = 0U; i < 4U; i++) {
            uint32_t entry_pma = base_pma + offset + (i * 2U);
            IvoryWord pht0_word;
            IvoryStatus st = ivory_mem_raw_read_pma(mem, entry_pma, &pht0_word);
            if (MEM_UNLIKELY(st != IVORY_OK)) {
                return PHT_PROBE_BUS_ERROR;
            }

            IvoryPhtEntry entry;
            entry.pht0.raw = pht0_word.raw;
            entry.pht1.raw = 0U;

            if ((uint32_t)entry.pht0.bits.vpn == vpn) {
                IvoryWord pht1_word;
                st = ivory_mem_raw_read_pma(mem, entry_pma + 1U, &pht1_word);
                if (MEM_UNLIKELY(st != IVORY_OK)) {
                    return PHT_PROBE_BUS_ERROR;
                }
                entry.pht1.raw = pht1_word.raw;
                *out_entry_pma = entry_pma;
                *out_entry = entry;
                return PHT_PROBE_HIT;
            }

            if (i == 3U) {
                end_chain = (entry.pht0.bits.end_collision_chain != 0U);
            }
        }
    }

    return end_chain ? PHT_PROBE_END_CHAIN : PHT_PROBE_MISS;
}

/*
 * Trap-free PHT search for `vma`. Returns true if search completed without bus
 * error (with *out_found set on hit), or false on bus error.
 */
static bool pht_search_no_trap(IvoryCpu *cpu, uint32_t vma, uint32_t *out_entry_pma,
                               IvoryPhtEntry *out_entry, bool *out_found) {
    *out_found = false;

    uint32_t base_pma = 0U;
    uint32_t bucket_mask = 0U;
    if (!pht_get_base_and_mask(cpu, &base_pma, &bucket_mask)) {
        return true;
    }

    IvoryMem *mem = cpu->mem;
    uint8_t accel_tier = mem_accel_tier(mem);
    uint32_t initial_hash = ivory_accel_uses_avx512(accel_tier)
                                ? ivory_pht_hash_avx512(vma)
                                : ivory_pht_hash(vma);
    uint32_t vpn = vma >> IVORY_PAGE_OFFSET_BITS;
    uint32_t num_buckets = (bucket_mask >> 3) + 1U;
    uint32_t state = vpn;

    for (uint32_t probe = 0U; probe < num_buckets; probe++) {
        uint32_t offset = (probe == 0U)
                              ? (initial_hash & bucket_mask)
                              : ((state << 3) & bucket_mask);

        PhtProbeResult res = pht_probe_bucket(mem, base_pma, offset, vpn, accel_tier,
                                              out_entry_pma, out_entry);
        if (res == PHT_PROBE_HIT) {
            *out_found = true;
            return true;
        }
        if (res == PHT_PROBE_END_CHAIN) {
            return true;
        }
        if (MEM_UNLIKELY(res == PHT_PROBE_BUS_ERROR)) {
            return false;
        }

        state = ivory_pht_rehash_next(state);
    }

    return true;
}

/*
 * Search PHT for `vma`. Returns:
 *   IVORY_OK with *out_entry_pma and *out_entry populated (and *out_found set)
 *   IVORY_TRAP_TAKEN if bus error occurred while reading PHT
 */
static IvoryStatus pht_search(IvoryCpu *cpu, uint32_t vma, uint32_t *out_entry_pma,
                              IvoryPhtEntry *out_entry, bool *out_found) {
    if (MEM_UNLIKELY(!pht_search_no_trap(cpu, vma, out_entry_pma, out_entry, out_found))) {
        return ivory_cpu_take_trap(cpu, IVORY_TRAP_MEMORY_BUS_ERROR, vma, 0U, false);
    }
    return IVORY_OK;
}

static void pht_sync_write_attributes(IvoryCpu *cpu, uint32_t vma, uint8_t eph_bit) {
    uint32_t base_pma = 0U;
    uint32_t bucket_mask = 0U;
    if (!pht_get_base_and_mask(cpu, &base_pma, &bucket_mask)) {
        return;
    }

    IvoryMem *mem = cpu->mem;
    uint8_t accel_tier = mem_accel_tier(mem);
    uint32_t initial_hash = ivory_accel_uses_avx512(accel_tier)
                                ? ivory_pht_hash_avx512(vma)
                                : ivory_pht_hash(vma);
    uint32_t entry_pma = 0U;
    IvoryPhtEntry pht;
    uint32_t vpn = vma >> IVORY_PAGE_OFFSET_BITS;
    uint32_t num_buckets = (bucket_mask >> 3) + 1U;
    uint32_t state = vpn;

    for (uint32_t probe = 0U; probe < num_buckets; probe++) {
        uint32_t offset = (probe == 0U)
                              ? (initial_hash & bucket_mask)
                              : ((state << 3) & bucket_mask);

        PhtProbeResult res = pht_probe_bucket(mem, base_pma, offset, vpn, accel_tier,
                                              &entry_pma, &pht);
        if (res == PHT_PROBE_HIT) {
            pht.pht1.bits.modified = 1U;
            pht.pht1.bits.ephemeral_reference |= (eph_bit & 0x0FU);
            IvoryWord w1 = { .raw = pht.pht1.raw };
            (void)ivory_mem_raw_write_pma(mem, entry_pma + 1U, w1);
            return;
        }
        if (res == PHT_PROBE_END_CHAIN || res == PHT_PROBE_BUS_ERROR) {
            return;
        }

        state = ivory_pht_rehash_next(state);
    }
}

static IvoryStatus translate_vma(IvoryCpu *cpu, uint32_t vma, IvoryDataType addr_dtp,
                                 bool check_write, IvoryWord write_val,
                                 uint32_t *out_pma, bool *out_transport_trap) {
    IvoryMem *mem = cpu->mem;

    if (addr_dtp == DTP_PHYSICAL_ADDRESS) {
        *out_pma = vma;
        *out_transport_trap = false;
        return IVORY_OK;
    }

    if (((vma >> 27) & 0x1FU) == IVORY_WIRED_VMA_EQUALS_PMA_ZONE) {
        *out_pma = vma & IVORY_VMA_EQUALS_PMA_MASK;
        *out_transport_trap = false;
        return IVORY_OK;
    }

    uint32_t vpn = vma >> IVORY_PAGE_OFFSET_BITS;
    uint32_t idx = vpn & (IVORY_EMU_MAP_CACHE_SIZE - 1U);
    IvoryMapCacheEntry *mc = &mem->map_cache[idx];

    if (!mc->valid || mc->vpn != vpn) {
        uint32_t entry_pma = 0U;
        IvoryPhtEntry pht;
        bool found = false;
        IvoryStatus st = pht_search(cpu, vma, &entry_pma, &pht, &found);
        if (st != IVORY_OK) {
            return st;
        }
        if (!found) {
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_PAGE_NOT_RESIDENT, vma, 0U, false);
        }
        if (pht.pht0.bits.fault_request != 0U) {
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_PAGE_FAULT_REQUEST, vma, 0U, false);
        }

        if (pht.pht0.bits.age != 0U) {
            pht.pht0.bits.age = 0U;
            IvoryWord updated0 = { .raw = pht.pht0.raw };
            st = ivory_mem_raw_write_pma(mem, entry_pma, updated0);
            if (st != IVORY_OK) {
                return ivory_cpu_take_trap(cpu, IVORY_TRAP_MEMORY_BUS_ERROR, vma, 0U, false);
            }
        }

        ivory_mem_load_map_entry(mem, vma, (uint32_t)pht.pht1.raw, false);

        uint32_t reloads = cpu->scratchpad[IVORY_REG_COUNT_MAP_RELOADS - 01000].q.pointer + 1U;
        cpu->scratchpad[IVORY_REG_COUNT_MAP_RELOADS - 01000] =
            ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, reloads);
    }

    if (check_write) {
        if (mc->write_protect) {
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_PAGE_WRITE_FAULT, vma, 0U, false);
        }
        uint8_t eph_bit = ephemeral_group_bit(write_val);
        if (!mc->modified || (eph_bit != 0U && (mc->ephemeral_ref & eph_bit) == 0U)) {
            mc->modified = true;
            mc->ephemeral_ref |= eph_bit;
            pht_sync_write_attributes(cpu, vma, eph_bit);
        }
    }

    *out_pma = (mc->ppn << IVORY_PAGE_OFFSET_BITS) | (vma & 0xFFU);
    *out_transport_trap = mc->transport_trap;
    return IVORY_OK;
}

static IvoryStatus read_word_with_translation(IvoryCpu *cpu, uint32_t vma, IvoryDataType addr_dtp,
                                              IvoryWord *out_word, bool *out_transport_trap,
                                              uint32_t *out_pma) {
    IvoryMem *mem = cpu->mem;
    if (MEM_LIKELY(addr_dtp != DTP_PHYSICAL_ADDRESS &&
                   mem->num_watchpoints == 0U &&
                   !is_stack_cache_shadowed(cpu, vma, addr_dtp))) {
        if (((vma >> 27) & 0x1FU) == IVORY_WIRED_VMA_EQUALS_PMA_ZONE) {
            uint32_t pma = vma & IVORY_VMA_EQUALS_PMA_MASK;
            if (MEM_LIKELY(mem->ram != NULL && pma < mem->ram_words)) {
                if (out_pma) {
                    *out_pma = pma;
                }
                *out_transport_trap = false;
                *out_word = mask_ivory_word(mem->ram[(size_t)pma]);
                return IVORY_OK;
            }
        } else {
            uint32_t vpn = vma >> IVORY_PAGE_OFFSET_BITS;
            const IvoryMapCacheEntry *mc = &mem->map_cache[vpn & (IVORY_EMU_MAP_CACHE_SIZE - 1U)];
            if (MEM_LIKELY(mc->valid && mc->vpn == vpn && mc->host_page != NULL)) {
                uint32_t off = vma & 0xFFU;
                if (out_pma) {
                    *out_pma = (mc->ppn << IVORY_PAGE_OFFSET_BITS) | off;
                }
                *out_transport_trap = mc->transport_trap;
                *out_word = mask_ivory_word(mc->host_page[off]);
                return IVORY_OK;
            }
        }
    }

    if (is_stack_cache_shadowed(cpu, vma, addr_dtp)) {
        if (out_pma) {
            *out_pma = 0U;
        }
        *out_transport_trap = false;
        *out_word = mask_ivory_word(cpu->stack_cache[vma & (IVORY_EMU_STACK_CACHE_SIZE - 1U)]);
        return IVORY_OK;
    }

    uint32_t pma = 0U;
    bool transport_trap = false;
    IvoryStatus st = translate_vma(cpu, vma, addr_dtp, false, (IvoryWord){ .raw = 0U },
                                   &pma, &transport_trap);
    if (MEM_UNLIKELY(st != IVORY_OK)) {
        return st;
    }

    if (out_pma) {
        *out_pma = pma;
    }
    *out_transport_trap = transport_trap;

    st = ivory_mem_raw_read_pma(mem, pma, out_word);
    if (MEM_UNLIKELY(st != IVORY_OK)) {
        return ivory_cpu_take_trap(cpu, IVORY_TRAP_MEMORY_BUS_ERROR, vma, 0U, false);
    }
    return IVORY_OK;
}

static IvoryStatus write_word_with_translation(IvoryCpu *cpu, uint32_t vma, IvoryDataType addr_dtp,
                                               IvoryWord val) {
    IvoryMem *mem = cpu->mem;
    IvoryWord masked = mask_ivory_word(val);

    if (MEM_LIKELY(addr_dtp != DTP_PHYSICAL_ADDRESS &&
                   mem->num_watchpoints == 0U &&
                   !is_stack_cache_shadowed(cpu, vma, addr_dtp))) {
        if (((vma >> 27) & 0x1FU) == IVORY_WIRED_VMA_EQUALS_PMA_ZONE) {
            uint32_t pma = vma & IVORY_VMA_EQUALS_PMA_MASK;
            if (MEM_LIKELY(mem->ram != NULL && pma < mem->ram_words)) {
                mem->ram[(size_t)pma] = masked;
                ivory_mem_note_ram_write_pma(mem, pma);
                return IVORY_OK;
            }
        } else {
            uint32_t vpn = vma >> IVORY_PAGE_OFFSET_BITS;
            const IvoryMapCacheEntry *mc = &mem->map_cache[vpn & (IVORY_EMU_MAP_CACHE_SIZE - 1U)];
            if (MEM_LIKELY(mc->valid && mc->vpn == vpn && mc->host_page != NULL && !mc->write_protect)) {
                uint8_t eph_bit = ephemeral_group_bit(masked);
                if (MEM_LIKELY(mc->modified && (eph_bit == 0U || (mc->ephemeral_ref & eph_bit) != 0U))) {
                    uint32_t off = vma & 0xFFU;
                    uint32_t pma = (mc->ppn << IVORY_PAGE_OFFSET_BITS) | off;
                    mc->host_page[off] = masked;
                    ivory_mem_note_ram_write_pma(mem, pma);
                    return IVORY_OK;
                }
            }
        }
    }

    uint32_t pma = 0U;
    bool transport_trap = false;
    IvoryStatus st = translate_vma(cpu, vma, addr_dtp, true, masked, &pma, &transport_trap);
    if (MEM_UNLIKELY(st != IVORY_OK)) {
        return st;
    }

    if (MEM_UNLIKELY(addr_dtp != DTP_PHYSICAL_ADDRESS && mem->num_watchpoints > 0U && !mem->watch_hit)) {
        for (uint32_t i = 0U; i < IVORY_MAX_WATCHPOINTS; i++) {
            const IvoryWatchpoint *wp = &mem->watchpoints[i];
            if (wp->active && wp->is_vma && wp->addr == vma) {
                IvoryWord old_val = { .raw = 0U };
                if (is_stack_cache_shadowed(cpu, vma, addr_dtp)) {
                    old_val = mask_ivory_word(cpu->stack_cache[vma & (IVORY_EMU_STACK_CACHE_SIZE - 1U)]);
                } else if (!ivory_mem_peek_pma(mem, pma, &old_val)) {
                    old_val.raw = 0U;
                }
                mem->watch_hit = true;
                mem->watch_hit_idx = i;
                mem->watch_hit_vma = vma;
                mem->watch_hit_pma = pma;
                mem->watch_hit_old = old_val;
                mem->watch_hit_new = masked;
                break;
            }
        }
    }

    if (is_stack_cache_shadowed(cpu, vma, addr_dtp)) {
        cpu->stack_cache[vma & (IVORY_EMU_STACK_CACHE_SIZE - 1U)] = masked;
    }

    st = ivory_mem_raw_write_pma(mem, pma, masked);
    if (MEM_UNLIKELY(st != IVORY_OK)) {
        return ivory_cpu_take_trap(cpu, IVORY_TRAP_MEMORY_BUS_ERROR, vma, 0U, false);
    }
    return IVORY_OK;
}

/* ========================================================================== *
 * 3. UNIFIED 13-CYCLE TABLE-13 ENGINE                                        *
 * ========================================================================== */

static const uint16_t k_cycle_transports_mask =
    (uint16_t)((1U << IVORY_MEM_DATA_READ) |
               (1U << IVORY_MEM_BIND_READ) |
               (1U << IVORY_MEM_BIND_READ_NO_MONITOR) |
               (1U << IVORY_MEM_HEADER_READ) |
               (1U << IVORY_MEM_SCAVENGE));

static const uint8_t k_cycle_action[16][64] = {
    [IVORY_MEM_DATA_READ] = {
        [DTP_NULL]                        = MEM_ACT_TRAP,
        [DTP_MONITOR_FORWARD]             = MEM_ACT_MTRP,
        [DTP_HEADER_P]                    = MEM_ACT_TRAP,
        [DTP_HEADER_I]                    = MEM_ACT_TRAP,
        [DTP_EXTERNAL_VALUE_CELL_POINTER] = MEM_ACT_IND,
        [DTP_ONE_Q_FORWARD]               = MEM_ACT_IND,
        [DTP_HEADER_FORWARD]              = MEM_ACT_IND,
        [DTP_ELEMENT_FORWARD]             = MEM_ACT_IND,
        [DTP_LOGIC_VARIABLE]              = MEM_ACT_XFRM,
        [DTP_GC_FORWARD]                  = MEM_ACT_TRAP,
    },
    [IVORY_MEM_DATA_WRITE] = {
        [DTP_MONITOR_FORWARD]             = MEM_ACT_MTRP,
        [DTP_HEADER_P]                    = MEM_ACT_TRAP,
        [DTP_HEADER_I]                    = MEM_ACT_TRAP,
        [DTP_EXTERNAL_VALUE_CELL_POINTER] = MEM_ACT_IND,
        [DTP_ONE_Q_FORWARD]               = MEM_ACT_IND,
        [DTP_HEADER_FORWARD]              = MEM_ACT_IND,
        [DTP_ELEMENT_FORWARD]             = MEM_ACT_IND,
        [DTP_GC_FORWARD]                  = MEM_ACT_TRAP,
    },
    [IVORY_MEM_BIND_READ] = {
        [DTP_MONITOR_FORWARD]             = MEM_ACT_MTRP,
        [DTP_HEADER_P]                    = MEM_ACT_TRAP,
        [DTP_HEADER_I]                    = MEM_ACT_TRAP,
        [DTP_ONE_Q_FORWARD]               = MEM_ACT_IND,
        [DTP_HEADER_FORWARD]              = MEM_ACT_IND,
        [DTP_ELEMENT_FORWARD]             = MEM_ACT_IND,
        [DTP_GC_FORWARD]                  = MEM_ACT_TRAP,
    },
    [IVORY_MEM_BIND_WRITE] = {
        [DTP_MONITOR_FORWARD]             = MEM_ACT_MTRP,
        [DTP_HEADER_P]                    = MEM_ACT_TRAP,
        [DTP_HEADER_I]                    = MEM_ACT_TRAP,
        [DTP_ONE_Q_FORWARD]               = MEM_ACT_IND,
        [DTP_HEADER_FORWARD]              = MEM_ACT_IND,
        [DTP_ELEMENT_FORWARD]             = MEM_ACT_IND,
        [DTP_GC_FORWARD]                  = MEM_ACT_TRAP,
    },
    [IVORY_MEM_BIND_READ_NO_MONITOR] = {
        [DTP_MONITOR_FORWARD]             = MEM_ACT_IND,
        [DTP_HEADER_P]                    = MEM_ACT_TRAP,
        [DTP_HEADER_I]                    = MEM_ACT_TRAP,
        [DTP_ONE_Q_FORWARD]               = MEM_ACT_IND,
        [DTP_HEADER_FORWARD]              = MEM_ACT_IND,
        [DTP_ELEMENT_FORWARD]             = MEM_ACT_IND,
        [DTP_GC_FORWARD]                  = MEM_ACT_TRAP,
    },
    [IVORY_MEM_BIND_WRITE_NO_MONITOR] = {
        [DTP_MONITOR_FORWARD]             = MEM_ACT_IND,
        [DTP_HEADER_P]                    = MEM_ACT_TRAP,
        [DTP_HEADER_I]                    = MEM_ACT_TRAP,
        [DTP_ONE_Q_FORWARD]               = MEM_ACT_IND,
        [DTP_HEADER_FORWARD]              = MEM_ACT_IND,
        [DTP_ELEMENT_FORWARD]             = MEM_ACT_IND,
        [DTP_GC_FORWARD]                  = MEM_ACT_TRAP,
    },
    [IVORY_MEM_HEADER_READ] = {
        /* 000..007: only HEADER_P (002), HEADER_I (003) -> OK; HEADER_FORWARD (006) -> IND */
        MEM_ACT_TRAP, MEM_ACT_TRAP, MEM_ACT_OK,   MEM_ACT_OK,
        MEM_ACT_TRAP, MEM_ACT_TRAP, MEM_ACT_IND,  MEM_ACT_TRAP,
        /* 010..017 */
        MEM_ACT_TRAP, MEM_ACT_TRAP, MEM_ACT_TRAP, MEM_ACT_TRAP,
        MEM_ACT_TRAP, MEM_ACT_TRAP, MEM_ACT_TRAP, MEM_ACT_TRAP,
        /* 020..027 */
        MEM_ACT_TRAP, MEM_ACT_TRAP, MEM_ACT_TRAP, MEM_ACT_TRAP,
        MEM_ACT_TRAP, MEM_ACT_TRAP, MEM_ACT_TRAP, MEM_ACT_TRAP,
        /* 030..037 */
        MEM_ACT_TRAP, MEM_ACT_TRAP, MEM_ACT_TRAP, MEM_ACT_TRAP,
        MEM_ACT_TRAP, MEM_ACT_TRAP, MEM_ACT_TRAP, MEM_ACT_TRAP,
        /* 040..047 */
        MEM_ACT_TRAP, MEM_ACT_TRAP, MEM_ACT_TRAP, MEM_ACT_TRAP,
        MEM_ACT_TRAP, MEM_ACT_TRAP, MEM_ACT_TRAP, MEM_ACT_TRAP,
        /* 050..057 */
        MEM_ACT_TRAP, MEM_ACT_TRAP, MEM_ACT_TRAP, MEM_ACT_TRAP,
        MEM_ACT_TRAP, MEM_ACT_TRAP, MEM_ACT_TRAP, MEM_ACT_TRAP,
        /* 060..067 */
        MEM_ACT_TRAP, MEM_ACT_TRAP, MEM_ACT_TRAP, MEM_ACT_TRAP,
        MEM_ACT_TRAP, MEM_ACT_TRAP, MEM_ACT_TRAP, MEM_ACT_TRAP,
        /* 070..077 */
        MEM_ACT_TRAP, MEM_ACT_TRAP, MEM_ACT_TRAP, MEM_ACT_TRAP,
        MEM_ACT_TRAP, MEM_ACT_TRAP, MEM_ACT_TRAP, MEM_ACT_TRAP,
    },
    [IVORY_MEM_STRUCTURE_OFFSET] = {
        [DTP_HEADER_FORWARD]              = MEM_ACT_IND,
        [DTP_GC_FORWARD]                  = MEM_ACT_TRAP,
    },
    [IVORY_MEM_SCAVENGE] = {
        [DTP_GC_FORWARD]                  = MEM_ACT_TRAP,
    },
    [IVORY_MEM_CDR_READ] = {
        [DTP_HEADER_P]                    = MEM_ACT_TRAP,
        [DTP_HEADER_I]                    = MEM_ACT_TRAP,
        [DTP_HEADER_FORWARD]              = MEM_ACT_IND,
        [DTP_ELEMENT_FORWARD]             = MEM_ACT_IND,
        [DTP_GC_FORWARD]                  = MEM_ACT_TRAP,
    },
    [IVORY_MEM_GC_COPY] = {
        [DTP_GC_FORWARD]                  = MEM_ACT_TRAP,
    },
    [IVORY_MEM_RAW_TRANSLATE] = {
        [DTP_LOGIC_VARIABLE]              = MEM_ACT_XFRM,
    },
    /* IVORY_MEM_RAW_READ (11) and 13..15 default to MEM_ACT_OK */
};

static inline MemCycleAction classify_cycle_action(IvoryMemCycle cycle, IvoryDataType dtp,
                                                   bool *out_cycle_transports) {
    uint32_t c = (uint32_t)cycle;
    uint32_t t = (uint32_t)dtp;
    if (MEM_UNLIKELY(c >= 16U || t >= 64U)) {
        *out_cycle_transports = false;
        return MEM_ACT_OK;
    }
    *out_cycle_transports = ((k_cycle_transports_mask >> c) & 1U) != 0U;
    return (MemCycleAction)k_cycle_action[c][t];
}

IvoryStatus ivory_mem_cycle_read(IvoryCpu *cpu, uint32_t vma, IvoryDataType addr_dtp,
                                 IvoryMemCycle cycle, IvoryWord *out,
                                 uint32_t *resolved_vma) {
    if (MEM_UNLIKELY(!cpu || !cpu->mem || !out)) {
        return IVORY_ERR_INVALID_ARG;
    }

    if (MEM_UNLIKELY(cycle == IVORY_MEM_DATA_WRITE ||
                     cycle == IVORY_MEM_BIND_WRITE ||
                     cycle == IVORY_MEM_BIND_WRITE_NO_MONITOR)) {
        return IVORY_ERR_INVALID_ARG;
    }

    if (MEM_UNLIKELY(cycle == IVORY_MEM_RAW_TRANSLATE)) {
        uint32_t pma = 0U;
        bool transport_trap = false;
        IvoryStatus st = translate_vma(cpu, vma, addr_dtp, false, (IvoryWord){ .raw = 0U },
                                       &pma, &transport_trap);
        if (MEM_UNLIKELY(st != IVORY_OK)) {
            return st;
        }
        *out = ivory_make_word(IVORY_CDR_NEXT, DTP_PHYSICAL_ADDRESS, pma);
        if (resolved_vma) {
            *resolved_vma = vma;
        }
        return IVORY_OK;
    }

    if (cycle == IVORY_MEM_RAW_READ) {
        IvoryWord word;
        bool transport_trap = false;
        IvoryStatus st = read_word_with_translation(cpu, vma, addr_dtp, &word,
                                                    &transport_trap, NULL);
        if (MEM_UNLIKELY(st != IVORY_OK)) {
            return st;
        }
        cpu->memory_data = word;
        *out = word;
        if (resolved_vma) {
            *resolved_vma = vma;
        }
        return IVORY_OK;
    }

    uint32_t cur_vma = vma;
    IvoryDataType cur_dtp = addr_dtp;

    for (uint32_t hop = 0U; hop < IVORY_EMU_MAX_INDIRECTIONS; hop++) {
        IvoryWord word;
        bool page_transport_trap = false;
        IvoryStatus st = read_word_with_translation(cpu, cur_vma, cur_dtp, &word,
                                                    &page_transport_trap, NULL);
        if (MEM_UNLIKELY(st != IVORY_OK)) {
            return st;
        }

        cpu->memory_data = word;

        bool cycle_transports = false;
        MemCycleAction act = classify_cycle_action(cycle, (IvoryDataType)word.q.data_type,
                                                   &cycle_transports);

        if (MEM_LIKELY(act == MEM_ACT_OK || act == MEM_ACT_XFRM)) {
            if (MEM_UNLIKELY(cycle_transports && page_transport_trap &&
                             is_oldspace_pointer(cpu, word))) {
                return ivory_cpu_take_trap(cpu, IVORY_TRAP_TRANSPORT, cur_vma,
                                           (uint32_t)cycle, false);
            }
            if (MEM_UNLIKELY(act == MEM_ACT_XFRM)) {
                /* Table 13 A_XFRM: DTP_LOGIC_VARIABLE -> EVCP preserving CDR code */
                word.q.data_type = DTP_EXTERNAL_VALUE_CELL_POINTER;
                cpu->memory_data = word;
            }

            *out = word;
            if (resolved_vma) {
                *resolved_vma = cur_vma;
            }
            return IVORY_OK;
        }

        if (MEM_UNLIKELY(act == MEM_ACT_TRAP)) {
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, cur_vma,
                                       IVORY_REV4_USTATE_MEMORY_DATA_ERROR, false);
        }

        /* act == MEM_ACT_IND || act == MEM_ACT_MTRP */
        if (MEM_UNLIKELY(page_transport_trap && is_oldspace_pointer(cpu, word))) {
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_TRANSPORT, cur_vma,
                                       (uint32_t)cycle, false);
        }
        if (MEM_UNLIKELY(act == MEM_ACT_MTRP)) {
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_MONITOR, cur_vma,
                                       (uint32_t)cycle, false);
        }
        cur_vma = word.q.pointer;
        cur_dtp = DTP_LOCATIVE;
    }

    return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, cur_vma,
                               IVORY_REV4_USTATE_MEMORY_DATA_ERROR, false);
}

IvoryStatus ivory_mem_cycle_write(IvoryCpu *cpu, uint32_t vma, IvoryDataType addr_dtp,
                                  IvoryMemCycle cycle, IvoryWord val,
                                  uint32_t *resolved_vma) {
    if (MEM_UNLIKELY(!cpu || !cpu->mem)) {
        return IVORY_ERR_INVALID_ARG;
    }

    if (cycle == IVORY_MEM_RAW_READ) {
        IvoryStatus st = write_word_with_translation(cpu, vma, addr_dtp, val);
        if (MEM_UNLIKELY(st != IVORY_OK)) {
            return st;
        }
        if (resolved_vma) {
            *resolved_vma = vma;
        }
        return IVORY_OK;
    }

    if (MEM_UNLIKELY(cycle != IVORY_MEM_DATA_WRITE &&
                     cycle != IVORY_MEM_BIND_WRITE &&
                     cycle != IVORY_MEM_BIND_WRITE_NO_MONITOR)) {
        return IVORY_ERR_INVALID_ARG;
    }

    /*
     * Single-translation 0-hop fast path for RAM writes (Zone 31 or Map-Cache hit):
     * reads existing word and writes back to the same host slot without a second
     * translation lookup, preserving exact Table-13 forwarding/trap/CDR/PHT rules.
     */
    IvoryMem *mem = cpu->mem;
    if (MEM_LIKELY(addr_dtp != DTP_PHYSICAL_ADDRESS &&
                   mem->num_watchpoints == 0U &&
                   !is_stack_cache_shadowed(cpu, vma, addr_dtp))) {
        if (((vma >> 27) & 0x1FU) == IVORY_WIRED_VMA_EQUALS_PMA_ZONE) {
            uint32_t pma = vma & IVORY_VMA_EQUALS_PMA_MASK;
            if (MEM_LIKELY(mem->ram != NULL && pma < mem->ram_words)) {
                IvoryWord *slot = &mem->ram[(size_t)pma];
                IvoryWord existing = mask_ivory_word(*slot);
                bool unused_transports = false;
                if (MEM_LIKELY(classify_cycle_action(cycle, (IvoryDataType)existing.q.data_type,
                                                     &unused_transports) == MEM_ACT_OK)) {
                    IvoryWord to_write = mask_ivory_word(val);
                    to_write.q.cdr_code = existing.q.cdr_code;
                    *slot = to_write;
                    ivory_mem_note_ram_write_pma(mem, pma);
                    if (resolved_vma) {
                        *resolved_vma = vma;
                    }
                    return IVORY_OK;
                }
            }
        } else {
            uint32_t vpn = vma >> IVORY_PAGE_OFFSET_BITS;
            const IvoryMapCacheEntry *mc = &mem->map_cache[vpn & (IVORY_EMU_MAP_CACHE_SIZE - 1U)];
            if (MEM_LIKELY(mc->valid && mc->vpn == vpn && mc->host_page != NULL &&
                           !mc->write_protect && mc->modified)) {
                uint32_t off = vma & 0xFFU;
                IvoryWord *slot = &mc->host_page[off];
                IvoryWord existing = mask_ivory_word(*slot);
                bool unused_transports = false;
                if (MEM_LIKELY(classify_cycle_action(cycle, (IvoryDataType)existing.q.data_type,
                                                     &unused_transports) == MEM_ACT_OK)) {
                    IvoryWord to_write = mask_ivory_word(val);
                    to_write.q.cdr_code = existing.q.cdr_code;
                    uint8_t eph_bit = ephemeral_group_bit(to_write);
                    if (MEM_LIKELY(eph_bit == 0U || (mc->ephemeral_ref & eph_bit) != 0U)) {
                        *slot = to_write;
                        uint32_t pma = (mc->ppn << IVORY_PAGE_OFFSET_BITS) | off;
                        ivory_mem_note_ram_write_pma(mem, pma);
                        if (resolved_vma) {
                            *resolved_vma = vma;
                        }
                        return IVORY_OK;
                    }
                }
            }
        }
    }

    uint32_t cur_vma = vma;
    IvoryDataType cur_dtp = addr_dtp;

    for (uint32_t hop = 0U; hop < IVORY_EMU_MAX_INDIRECTIONS; hop++) {
        IvoryWord existing;
        bool page_transport_trap = false;
        IvoryStatus st = read_word_with_translation(cpu, cur_vma, cur_dtp, &existing,
                                                    &page_transport_trap, NULL);
        if (MEM_UNLIKELY(st != IVORY_OK)) {
            return st;
        }

        bool cycle_transports = false;
        MemCycleAction act = classify_cycle_action(cycle, (IvoryDataType)existing.q.data_type,
                                                   &cycle_transports);
        (void)cycle_transports;

        if (MEM_LIKELY(act == MEM_ACT_OK)) {
            /* Preserve the destination cell's existing CDR code (<39:38>) */
            IvoryWord to_write = mask_ivory_word(val);
            to_write.q.cdr_code = existing.q.cdr_code;

            st = write_word_with_translation(cpu, cur_vma, cur_dtp, to_write);
            if (MEM_UNLIKELY(st != IVORY_OK)) {
                return st;
            }
            if (resolved_vma) {
                *resolved_vma = cur_vma;
            }
            return IVORY_OK;
        }

        if (MEM_UNLIKELY(act == MEM_ACT_TRAP)) {
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, cur_vma,
                                       IVORY_REV4_USTATE_MEMORY_DATA_ERROR, false);
        }

        /* act == MEM_ACT_IND || act == MEM_ACT_MTRP */
        if (MEM_UNLIKELY(page_transport_trap && is_oldspace_pointer(cpu, existing))) {
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_TRANSPORT, cur_vma,
                                       (uint32_t)cycle, false);
        }
        if (MEM_UNLIKELY(act == MEM_ACT_MTRP)) {
            return ivory_cpu_take_trap(cpu, IVORY_TRAP_MONITOR, cur_vma,
                                       (uint32_t)cycle, false);
        }
        cur_vma = existing.q.pointer;
        cur_dtp = DTP_LOCATIVE;
    }

    return ivory_cpu_take_trap(cpu, IVORY_TRAP_ERROR, cur_vma,
                               IVORY_REV4_USTATE_MEMORY_DATA_ERROR, false);
}

IvoryStatus ivory_fast_data_read(IvoryCpu *cpu, uint32_t vma, IvoryDataType addr_dtp,
                                 IvoryWord *out) {
    if (MEM_LIKELY(cpu != NULL && cpu->mem != NULL && out != NULL &&
                   addr_dtp != DTP_PHYSICAL_ADDRESS &&
                   cpu->mem->num_watchpoints == 0U &&
                   !is_stack_cache_shadowed(cpu, vma, addr_dtp))) {
        IvoryMem *mem = cpu->mem;
        if (((vma >> 27) & 0x1FU) == IVORY_WIRED_VMA_EQUALS_PMA_ZONE) {
            uint32_t pma = vma & IVORY_VMA_EQUALS_PMA_MASK;
            if (MEM_LIKELY(mem->ram != NULL && pma < mem->ram_words)) {
                IvoryWord word = mask_ivory_word(mem->ram[(size_t)pma]);
                uint32_t dtp = (uint32_t)word.q.data_type;
                if (MEM_LIKELY(dtp >= 8U && dtp != DTP_GC_FORWARD && dtp != DTP_LOGIC_VARIABLE)) {
                    cpu->memory_data = word;
                    *out = word;
                    return IVORY_OK;
                }
            }
        } else {
            uint32_t vpn = vma >> IVORY_PAGE_OFFSET_BITS;
            const IvoryMapCacheEntry *mc = &mem->map_cache[vpn & (IVORY_EMU_MAP_CACHE_SIZE - 1U)];
            if (MEM_LIKELY(mc->valid && mc->vpn == vpn && mc->host_page != NULL)) {
                IvoryWord word = mask_ivory_word(mc->host_page[vma & 0xFFU]);
                uint32_t dtp = (uint32_t)word.q.data_type;
                if (MEM_LIKELY(dtp >= 8U && dtp != DTP_GC_FORWARD && dtp != DTP_LOGIC_VARIABLE)) {
                    cpu->memory_data = word;
                    if (MEM_UNLIKELY(mc->transport_trap && is_oldspace_pointer(cpu, word))) {
                        return ivory_cpu_take_trap(cpu, IVORY_TRAP_TRANSPORT, vma,
                                                   (uint32_t)IVORY_MEM_DATA_READ, false);
                    }
                    *out = word;
                    return IVORY_OK;
                }
            }
        }
    }
    return ivory_mem_cycle_read(cpu, vma, addr_dtp, IVORY_MEM_DATA_READ, out, NULL);
}
