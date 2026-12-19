/*
 * SPDX-License-Identifier: MIT
 *
 * test_diff_lockstep.c — Parallel C-vs-ASM Differential Lockstep Harness &
 *                        COW-Rewind Single-Step Divergence Bisector
 *
 * Runs a clean-room Ivory Rev 4/4A Diagnostic PROM (emu/tests/fixtures/diag-prom.dump,
 * assembled from prom/diag/ Lisp sources via tools/ivasm/) — or any custom PROM via --rom —
 * simultaneously across two independent (MerlinBoard, IvoryMem, IvoryCpu) instances on
 * parallel EmuThread workers:
 *
 *   Pair 1 (always runs on every host: Linux, Windows/Wine, macOS ARM64/Intel):
 *     Reference : single-step ivory_cpu_step() C oracle
 *     Candidate : PORTABLE64 computed-goto C threaded loop (cpu_run_threaded)
 *
 *   Pair 2 (when host supports AVX-512 C tier):
 *     Reference : PORTABLE64 C threaded loop
 *     Candidate : AVX512_C (AVX-512 PHT hash/probe + 64B page decode)
 *
 *   Pair 3 (when host supports ASM tier, e.g. Zen 4 AVX512_ASM or future x64/arm64 ASM):
 *     Reference : PORTABLE64 C threaded loop
 *     Candidate : Host's top optimized ASM engine + mid-run live libivory_core hot-reload
 *
 * Before every chunk (default K = 4096 instructions), both instances capture a
 * lightweight COW checkpoint (IvoryCheckpointStore). If any architectural register,
 * stack-cache word, dirty RAM page, VRAM word, or Merlin-II register diverges after
 * a chunk, both instances automatically rewind to the chunk boundary and step 1-by-1
 * with 40-bit Ivory disassembly (ivory_disasm_word) to print the exact first diverging
 * instruction and state diff.
 *
 * CLI usage:
 *   test_diff_lockstep [--rom <path>] [--rom-hi <path>] [--steps <N>]
 *                      [--chunk <K>] [--no-threads] [--self-test-bisect]
 */

#include "emu_os.h"
#include "ivory_core_api.h"
#include "ivory_disasm.h"
#include "ivory_emu.h"
#include "ivory_snapshot.h"

#include <assert.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Diagnostic PROM mailbox VMAs (must match prom/diag/diag-defs.lisp) */
#define DIAG_MAGIC_PASS       UINT32_C(0x19444947) /* 'DIG' */
#define DIAG_MAGIC_FAIL       UINT32_C(0x19464149) /* 'FAI' */
#define DIAG_EXPECTED_MASK    UINT32_C(0x3F)       /* Suites 0..5 */
#define DIAG_EXPECTED_TRAPS   UINT32_C(3)          /* 2 arith overflow + 1 page fault */
#define DIAG_EXPECTED_LED     UINT32_C(0xAA)

#define VMA_DIAG_MAGIC        UINT32_C(0xF8008000)
#define VMA_DIAG_SUITE_MASK   UINT32_C(0xF8008001)
#define VMA_DIAG_PASS_COUNT   UINT32_C(0xF8008002)
#define VMA_DIAG_CRC          UINT32_C(0xF8008003)
#define VMA_DIAG_FAIL_ID      UINT32_C(0xF8008004)
#define VMA_DIAG_FAIL_GOT     UINT32_C(0xF8008005)
#define VMA_DIAG_FAIL_EXP     UINT32_C(0xF8008006)
#define VMA_DIAG_TRAP_COUNT   UINT32_C(0xF8008007)
#define VMA_DIAG_LAST_TRAP    UINT32_C(0xF8008008)
#define VMA_DIAG_LAST_FVMA    UINT32_C(0xF8008009)
#define VMA_DIAG_CLOCK_DELTA  UINT32_C(0xF800800A)

typedef enum DiffEngineKind {
    ENGINE_STEP_ORACLE  = 0, /* Single-step ivory_cpu_step() reference oracle */
    ENGINE_PORTABLE_C   = 1, /* cpu_run_threaded + IVORY_ACCEL_PORTABLE64 */
    ENGINE_AVX2_C       = 2, /* cpu_run_threaded + IVORY_ACCEL_AVX2_C */
    ENGINE_AVX2_ASM     = 3, /* cpu_zen4_loop.S  + IVORY_ACCEL_AVX2_ASM */
    ENGINE_JIT_X64      = 4, /* cpu_jit_x64.c    + IVORY_ACCEL_JIT_X64 */
    ENGINE_ARM64_NEON_C = 5, /* cpu_run_threaded + IVORY_ACCEL_ARM64_NEON_C */
    ENGINE_ARM64_ASM    = 6  /* cpu_arm64_loop.S + IVORY_ACCEL_ARM64_ASM */
} DiffEngineKind;

static const char *engine_name(DiffEngineKind k) {
    switch (k) {
    case ENGINE_STEP_ORACLE:  return "step-oracle";
    case ENGINE_PORTABLE_C:   return "portable64-c";
    case ENGINE_AVX2_C:       return "avx2-c";
    case ENGINE_AVX2_ASM:     return "avx2-asm";
    case ENGINE_JIT_X64:      return "jit-x64";
    case ENGINE_ARM64_NEON_C: return "neon-c";
    case ENGINE_ARM64_ASM:    return "arm64-asm";
    default:                  return "unknown";
    }
}

static uint8_t engine_accel_tier(DiffEngineKind k) {
    switch (k) {
    case ENGINE_STEP_ORACLE:  return (uint8_t)IVORY_ACCEL_PORTABLE64;
    case ENGINE_PORTABLE_C:   return (uint8_t)IVORY_ACCEL_PORTABLE64;
    case ENGINE_AVX2_C:       return (uint8_t)IVORY_ACCEL_AVX2_C;
    case ENGINE_AVX2_ASM:     return (uint8_t)IVORY_ACCEL_AVX2_ASM;
    case ENGINE_JIT_X64:      return (uint8_t)IVORY_ACCEL_JIT_X64;
    case ENGINE_ARM64_NEON_C: return (uint8_t)IVORY_ACCEL_ARM64_NEON_C;
    case ENGINE_ARM64_ASM:    return (uint8_t)IVORY_ACCEL_ARM64_ASM;
    default:                  return (uint8_t)IVORY_ACCEL_PORTABLE64;
    }
}

static bool file_exists(const char *path) {
    if (!path || path[0] == '\0') {
        return false;
    }
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return false;
    }
    fclose(fp);
    return true;
}

static const char *resolve_core_so_path(void) {
    static const char *const k_cands[] = {
        "build/" IVORY_CORE_FILENAME,
        "build-win/" IVORY_CORE_FILENAME,
        "emu/build/" IVORY_CORE_FILENAME,
        "emu/build-win/" IVORY_CORE_FILENAME,
        "./" IVORY_CORE_FILENAME
    };
    for (size_t i = 0U; i < sizeof(k_cands) / sizeof(k_cands[0]); i++) {
        if (file_exists(k_cands[i])) {
            return k_cands[i];
        }
    }
    return NULL;
}

static const char *resolve_default_diag_rom(void) {
    static const char *const k_cands[] = {
        "tests/fixtures/diag-prom.dump",
        "emu/tests/fixtures/diag-prom.dump",
        "../emu/tests/fixtures/diag-prom.dump"
    };
    for (size_t i = 0U; i < sizeof(k_cands) / sizeof(k_cands[0]); i++) {
        if (file_exists(k_cands[i])) {
            return k_cands[i];
        }
    }
    return NULL;
}

static void *alloc_page_aligned(size_t size) {
    void *p = emu_aligned_alloc(4096U, size);
    assert(p != NULL);
    memset(p, 0, size);
    return p;
}

/* ========================================================================== *
 * Differential Machine Instance & Parallel Chunk Worker                      *
 * ========================================================================== */

typedef struct DiffMachine {
    IvoryCoreLoader       loader;
    MerlinBoard          *board;
    IvoryMem             *mem;
    IvoryCpu             *cpu;
    IvoryCheckpointStore  ckpts;
    DiffEngineKind        engine;

    /* Per-chunk worker arguments & results */
    uint64_t              chunk_steps;
    IvoryStatus           chunk_status;
    uint64_t              elapsed_us;
} DiffMachine;

static void diff_machine_init(DiffMachine *m, const char *so_path,
                              const IfepImage *rom_img,
                              const Mk48t02Nvram *initial_nvram,
                              DiffEngineKind engine) {
    memset(m, 0, sizeof(*m));
    m->engine = engine;

    char err[256] = {0};
    IvoryStatus st = ivory_core_loader_open(&m->loader, so_path, err, sizeof(err));
    if (st != IVORY_OK) {
        fprintf(stderr, "FATAL: ivory_core_loader_open('%s') failed: %s\n",
                so_path ? so_path : "<auto>", err);
        exit(1);
    }

    m->board = (MerlinBoard *)alloc_page_aligned(sizeof(MerlinBoard));
    m->mem   = (IvoryMem *)alloc_page_aligned(sizeof(IvoryMem));
    m->cpu   = (IvoryCpu *)alloc_page_aligned(sizeof(IvoryCpu));

    m->loader.api->merlin_init(m->board, true);
    if (initial_nvram != NULL) {
        m->board->nvram = *initial_nvram;
    }

    assert(m->loader.api->ivory_mem_init(m->mem, 0U, m->board) == IVORY_OK);
    assert(m->mem->dcache != NULL);
    /* Per-instance engine selection (zero global state!) */
    m->mem->dcache->accel_tier = engine_accel_tier(engine);

    m->loader.api->ivory_boot_comm_init_xl1200(m->mem);
    assert(ifep_install(rom_img, m->mem) == IVORY_OK);

    m->loader.api->ivory_cpu_init(m->cpu, m->mem);
    m->loader.api->ivory_cpu_reset(m->cpu, rom_img->entry_vma);

    assert(ivory_ckpt_init(&m->ckpts, m->mem->ram_words, m->mem->vram_words) == IVORY_OK);
    ivory_ckpt_configure(&m->ckpts, 4U, 0U, 0U);
}

static void diff_machine_destroy(DiffMachine *m) {
    ivory_ckpt_destroy(&m->ckpts);
    if (m->loader.api && m->mem) {
        m->loader.api->ivory_mem_destroy(m->mem);
    }
    ivory_core_loader_close(&m->loader);
    emu_aligned_free(m->cpu);
    emu_aligned_free(m->mem);
    emu_aligned_free(m->board);
    memset(m, 0, sizeof(*m));
}

static IvoryStatus diff_machine_exec(DiffMachine *m, uint64_t steps) {
    const IvoryCoreApi *api = m->loader.api;
    if (m->engine == ENGINE_STEP_ORACLE) {
        IvoryStatus st = IVORY_OK;
        for (uint64_t i = 0U; i < steps && !m->cpu->halted; i++) {
            st = api->ivory_cpu_step(m->cpu);
            if (st == IVORY_HALTED) {
                return IVORY_HALTED;
            }
            if (st != IVORY_OK && st != IVORY_TRAP_TAKEN) {
                return st;
            }
        }
        return m->cpu->halted ? IVORY_HALTED : IVORY_OK;
    }
    return api->ivory_cpu_run(m->cpu, steps, 0U, false);
}

static void *diff_chunk_worker(void *arg) {
    DiffMachine *m = (DiffMachine *)arg;
    uint64_t t0 = emu_mono_ns();
    m->chunk_status = diff_machine_exec(m, m->chunk_steps);
    uint64_t t1 = emu_mono_ns();
    m->elapsed_us += (t1 >= t0) ? ((t1 - t0) / 1000ULL) : 0U;
    return NULL;
}

/* ========================================================================== *
 * Bit-Exact Architectural & Memory Parity Comparison                         *
 * ========================================================================== */

static bool diff_compare_machines(const DiffMachine *ref, const DiffMachine *cand,
                                  bool verbose, char *reason_buf, size_t reason_cap) {
    const IvoryCpu *ca = ref->cpu;
    const IvoryCpu *cb = cand->cpu;

#define DIFF_CHK(cond, fmt, ...)                                                    \
    do {                                                                            \
        if (!(cond)) {                                                              \
            if (reason_buf && reason_cap > 0U) {                                    \
                snprintf(reason_buf, reason_cap, fmt, __VA_ARGS__);                 \
            }                                                                       \
            if (verbose) {                                                          \
                fprintf(stderr, "  DIFF: " fmt "\n", __VA_ARGS__);                  \
            }                                                                       \
            return false;                                                           \
        }                                                                           \
    } while (0)

    DIFF_CHK(ca->halted == cb->halted,
             "halted ref=%d cand=%d", (int)ca->halted, (int)cb->halted);
    DIFF_CHK(ref->chunk_status == cand->chunk_status,
             "chunk_status ref=%d cand=%d", (int)ref->chunk_status, (int)cand->chunk_status);
    DIFF_CHK(ca->instr_count == cb->instr_count,
             "instr_count ref=%" PRIu64 " cand=%" PRIu64, ca->instr_count, cb->instr_count);
    DIFF_CHK(ca->cycle_count == cb->cycle_count,
             "cycle_count ref=%" PRIu64 " cand=%" PRIu64, ca->cycle_count, cb->cycle_count);
    DIFF_CHK(!ca->halted || ca->last_status == cb->last_status,
             "last_status ref=%d cand=%d", (int)ca->last_status, (int)cb->last_status);
    DIFF_CHK(ca->pc.raw == cb->pc.raw,
             "PC ref=0x%010" PRIX64 " cand=0x%010" PRIX64, ca->pc.raw, cb->pc.raw);
    DIFF_CHK(ca->sp.raw == cb->sp.raw,
             "SP ref=0x%010" PRIX64 " cand=0x%010" PRIX64, ca->sp.raw, cb->sp.raw);
    DIFF_CHK(ca->fp.raw == cb->fp.raw,
             "FP ref=0x%010" PRIX64 " cand=0x%010" PRIX64, ca->fp.raw, cb->fp.raw);
    DIFF_CHK(ca->lp.raw == cb->lp.raw,
             "LP ref=0x%010" PRIX64 " cand=0x%010" PRIX64, ca->lp.raw, cb->lp.raw);
    DIFF_CHK(ca->cr.raw == cb->cr.raw,
             "CR ref=0x%08X cand=0x%08X", ca->cr.raw, cb->cr.raw);
    DIFF_CHK(ca->alu_ctrl.raw == cb->alu_ctrl.raw,
             "alu_ctrl ref=0x%08X cand=0x%08X", ca->alu_ctrl.raw, cb->alu_ctrl.raw);
    DIFF_CHK(ca->extension_reg == cb->extension_reg,
             "extension_reg ref=0x%08X cand=0x%08X", ca->extension_reg, cb->extension_reg);
    DIFF_CHK(ca->zone_oldspace == cb->zone_oldspace,
             "zone_oldspace ref=0x%08X cand=0x%08X", ca->zone_oldspace, cb->zone_oldspace);
    DIFF_CHK(ca->ephemeral_oldspace == cb->ephemeral_oldspace,
             "ephemeral_oldspace ref=0x%08X cand=0x%08X",
             ca->ephemeral_oldspace, cb->ephemeral_oldspace);
    DIFF_CHK(ca->fp_coprocessor_present == cb->fp_coprocessor_present,
             "fp_coprocessor_present ref=%u cand=%u",
             ca->fp_coprocessor_present, cb->fp_coprocessor_present);
    DIFF_CHK(ca->address_mask == cb->address_mask,
             "address_mask ref=0x%08X cand=0x%08X", ca->address_mask, cb->address_mask);
    DIFF_CHK(ca->continuation.raw == cb->continuation.raw,
             "continuation ref=0x%010" PRIX64 " cand=0x%010" PRIX64,
             ca->continuation.raw, cb->continuation.raw);
    DIFF_CHK(ca->trap_depth == cb->trap_depth,
             "trap_depth ref=%d cand=%d", ca->trap_depth, cb->trap_depth);
    DIFF_CHK(ca->last_trap == cb->last_trap,
             "last_trap ref=0x%X cand=0x%X", (unsigned)ca->last_trap, (unsigned)cb->last_trap);
    DIFF_CHK(memcmp(&ca->fpa, &cb->fpa, sizeof(IvoryFpaState)) == 0,
             "FPA state mismatch (last_op ref=0x%X cand=0x%X)",
             (unsigned)ca->fpa.last_op, (unsigned)cb->fpa.last_op);
    DIFF_CHK(ca->microsecond_clock == cb->microsecond_clock,
             "microsecond_clock ref=%u cand=%u", ca->microsecond_clock, cb->microsecond_clock);
    DIFF_CHK(ca->stack_cache_lower_bound == cb->stack_cache_lower_bound,
             "sc_lower ref=0x%08X cand=0x%08X",
             ca->stack_cache_lower_bound, cb->stack_cache_lower_bound);
    DIFF_CHK(ca->stack_cache_overflow_limit == cb->stack_cache_overflow_limit,
             "sc_overflow ref=0x%08X cand=0x%08X",
             ca->stack_cache_overflow_limit, cb->stack_cache_overflow_limit);

    for (uint32_t i = 0U; i < 4U; i++) {
        DIFF_CHK(ca->bar[i].raw == cb->bar[i].raw,
                 "BAR[%u] ref=0x%010" PRIX64 " cand=0x%010" PRIX64,
                 i, ca->bar[i].raw, cb->bar[i].raw);
    }

    /* Compare architectural scratchpad registers (#o1001..#o1077; slot 0 is cached TOS) */
    for (uint32_t i = 1U; i < 64U; i++) {
        uint64_t sa = ca->scratchpad[i].raw & IVORY_WORD_MASK;
        uint64_t sb = cb->scratchpad[i].raw & IVORY_WORD_MASK;
        DIFF_CHK(sa == sb,
                 "scratchpad[%u (0o%04o)] ref=0x%010" PRIX64 " cand=0x%010" PRIX64,
                 i, 01000U + i, sa, sb);
    }

    /* Compare active stack cache window [sc_lower .. sp] (or full 128-word cache if SP outside) */
    uint32_t sc_lo = ca->stack_cache_lower_bound;
    uint32_t sp_vma = (uint32_t)ca->sp.q.pointer;
    if (sp_vma >= sc_lo && (sp_vma - sc_lo) < IVORY_EMU_STACK_CACHE_SIZE) {
        for (uint32_t v = sc_lo; v <= sp_vma; v++) {
            uint32_t idx = v & (IVORY_EMU_STACK_CACHE_SIZE - 1U);
            uint64_t wa = ca->stack_cache[idx].raw & IVORY_WORD_MASK;
            uint64_t wb = cb->stack_cache[idx].raw & IVORY_WORD_MASK;
            DIFF_CHK(wa == wb,
                     "stack_cache[vma=0x%08X idx=%u] ref=0x%010" PRIX64 " cand=0x%010" PRIX64,
                     v, idx, wa, wb);
        }
    } else {
        for (uint32_t idx = 0U; idx < IVORY_EMU_STACK_CACHE_SIZE; idx++) {
            uint64_t wa = ca->stack_cache[idx].raw & IVORY_WORD_MASK;
            uint64_t wb = cb->stack_cache[idx].raw & IVORY_WORD_MASK;
            DIFF_CHK(wa == wb,
                     "stack_cache[idx=%u] ref=0x%010" PRIX64 " cand=0x%010" PRIX64,
                     idx, wa, wb);
        }
    }

    /* Compare Merlin-II motherboard essentials */
    DIFF_CHK(ref->board->leds == cand->board->leds,
             "Merlin LEDs ref=0x%02X cand=0x%02X", ref->board->leds, cand->board->leds);
    DIFF_CHK(ref->board->mem_control == cand->board->mem_control,
             "Merlin mem_control ref=0x%08X cand=0x%08X",
             ref->board->mem_control, cand->board->mem_control);
    DIFF_CHK(ref->board->irq_ctrl.raw == cand->board->irq_ctrl.raw,
             "Merlin irq_ctrl ref=0x%08X cand=0x%08X",
             ref->board->irq_ctrl.raw, cand->board->irq_ctrl.raw);

    /* Compare Boot Communication Area and Merlin IO SRAM */
    const IvoryMem *ma = ref->mem;
    const IvoryMem *mb = cand->mem;
    for (size_t i = 0U; i < sizeof(ma->boot_comm) / sizeof(ma->boot_comm[0]); i++) {
        uint64_t ba = ma->boot_comm[i].raw & IVORY_WORD_MASK;
        uint64_t bb = mb->boot_comm[i].raw & IVORY_WORD_MASK;
        DIFF_CHK(ba == bb,
                 "boot_comm[%zu] ref=0x%010" PRIX64 " cand=0x%010" PRIX64, i, ba, bb);
    }
    if (ma->io_sram && mb->io_sram) {
        for (uint32_t i = 0U; i < MERLIN_IO_SRAM_WORDS; i++) {
            uint64_t ia = ma->io_sram[i].raw & IVORY_WORD_MASK;
            uint64_t ib = mb->io_sram[i].raw & IVORY_WORD_MASK;
            DIFF_CHK(ia == ib,
                     "io_sram[0x%04X] ref=0x%010" PRIX64 " cand=0x%010" PRIX64, i, ia, ib);
        }
    }

    /* Compare all dirty Bank-0 RAM pages (O(dirty) via dirty_bitmap union!) */
    if (ma->ram_dirty_bitmap && mb->ram_dirty_bitmap) {
        uint32_t bm_words = ma->ram_dirty_words;
        for (uint32_t w = 0U; w < bm_words; w++) {
            uint64_t bits = ma->ram_dirty_bitmap[w] | mb->ram_dirty_bitmap[w];
            while (bits != 0ULL) {
                unsigned bit = 0U;
                uint64_t tmp = bits;
                while ((tmp & 1ULL) == 0ULL) {
                    tmp >>= 1;
                    bit++;
                }
                bits &= ~(UINT64_C(1) << bit);
                uint32_t ppn = (w << 6) | bit;
                uint32_t base = ppn << IVORY_PAGE_OFFSET_BITS;
                if (base + IVORY_PAGE_SIZE_WORDS <= ma->ram_words) {
                    for (uint32_t off = 0U; off < IVORY_PAGE_SIZE_WORDS; off++) {
                        uint64_t ra = ma->ram[base + off].raw & IVORY_WORD_MASK;
                        uint64_t rb = mb->ram[base + off].raw & IVORY_WORD_MASK;
                        DIFF_CHK(ra == rb,
                                 "RAM[pma=0x%08X] ref=0x%010" PRIX64 " cand=0x%010" PRIX64,
                                 base + off, ra, rb);
                    }
                }
            }
        }
    }

    /* Compare all dirty VRAM pages (O(dirty)) */
    if (ma->vram_dirty_bitmap && mb->vram_dirty_bitmap && ma->vram && mb->vram) {
        uint32_t bm_words = ma->vram_dirty_words;
        for (uint32_t w = 0U; w < bm_words; w++) {
            uint64_t bits = ma->vram_dirty_bitmap[w] | mb->vram_dirty_bitmap[w];
            while (bits != 0ULL) {
                unsigned bit = 0U;
                uint64_t tmp = bits;
                while ((tmp & 1ULL) == 0ULL) {
                    tmp >>= 1;
                    bit++;
                }
                bits &= ~(UINT64_C(1) << bit);
                uint32_t ppn = (w << 6) | bit;
                uint32_t base = ppn << IVORY_PAGE_OFFSET_BITS;
                if (base + IVORY_PAGE_SIZE_WORDS <= ma->vram_words) {
                    for (uint32_t off = 0U; off < IVORY_PAGE_SIZE_WORDS; off++) {
                        uint64_t ra = ma->vram[base + off].raw & IVORY_WORD_MASK;
                        uint64_t rb = mb->vram[base + off].raw & IVORY_WORD_MASK;
                        DIFF_CHK(ra == rb,
                                 "VRAM[word=0x%05X] ref=0x%010" PRIX64 " cand=0x%010" PRIX64,
                                 base + off, ra, rb);
                    }
                }
            }
        }
    }

#undef DIFF_CHK
    return true;
}

/* ========================================================================== *
 * COW-Rewind Single-Step Divergence Bisector + 40-Bit Ivory Disassembly      *
 * ========================================================================== */

static void bisect_restore_pair(DiffMachine *ref, DiffMachine *cand,
                                uint32_t ref_ckpt_id, uint32_t cand_ckpt_id) {
    assert(ivory_ckpt_restore(&ref->ckpts, ref_ckpt_id, ref->cpu, ref->mem,
                              ref->board, ref->loader.api) == IVORY_OK);
    assert(ivory_ckpt_restore(&cand->ckpts, cand_ckpt_id, cand->cpu, cand->mem,
                              cand->board, cand->loader.api) == IVORY_OK);
    /* Ensure per-instance accel tiers remain pinned after checkpoint restore */
    ref->mem->dcache->accel_tier  = engine_accel_tier(ref->engine);
    cand->mem->dcache->accel_tier = engine_accel_tier(cand->engine);
    ref->chunk_status             = IVORY_OK;
    cand->chunk_status            = IVORY_OK;
}

static bool bisect_run_prefix(DiffMachine *ref, DiffMachine *cand,
                              uint32_t ref_ckpt_id, uint32_t cand_ckpt_id,
                              uint64_t prefix_steps, uint64_t start_instr,
                              uint64_t inject_fault_step,
                              char *reason_buf, size_t reason_cap) {
    bisect_restore_pair(ref, cand, ref_ckpt_id, cand_ckpt_id);
    if (prefix_steps > 0U) {
        ref->chunk_status  = diff_machine_exec(ref, prefix_steps);
        cand->chunk_status = diff_machine_exec(cand, prefix_steps);
    }
    /* Optional fault injection used strictly by --self-test-bisect */
    if (inject_fault_step != UINT64_MAX &&
        cand->cpu->instr_count >= inject_fault_step &&
        start_instr < inject_fault_step) {
        cand->cpu->sp.q.pointer ^= 1U;
    }
    return diff_compare_machines(ref, cand, false, reason_buf, reason_cap);
}

static bool bisect_diverging_chunk(DiffMachine *ref, DiffMachine *cand,
                                   uint32_t ref_ckpt_id, uint32_t cand_ckpt_id,
                                   uint64_t chunk_steps, uint64_t inject_fault_step,
                                   bool quiet_self_test,
                                   uint64_t *out_diverge_instr, uint32_t *out_diverge_pc) {
    bisect_restore_pair(ref, cand, ref_ckpt_id, cand_ckpt_id);
    uint64_t start_instr = ref->cpu->instr_count;

    /* Binary-search prefix lengths [1 .. chunk_steps] from the COW checkpoint so even
     * multi-instruction fast-path caching bugs (e.g. ASM L0 page cache or cached TOS)
     * reproduce and pinpoint the exact first diverging instruction. */
    uint64_t lo = 1U;
    uint64_t hi = chunk_steps;
    uint64_t first_div = 0U;
    char reason[256] = {0};

    while (lo <= hi) {
        uint64_t mid = lo + ((hi - lo) >> 1);
        char probe_reason[256] = {0};
        bool matched = bisect_run_prefix(ref, cand, ref_ckpt_id, cand_ckpt_id,
                                         mid, start_instr, inject_fault_step,
                                         probe_reason, sizeof(probe_reason));
        if (!matched) {
            first_div = mid;
            snprintf(reason, sizeof(reason), "%s", probe_reason);
            if (mid == 1U) {
                break;
            }
            hi = mid - 1U;
        } else {
            lo = mid + 1U;
        }
    }

    if (first_div == 0U) {
        return false;
    }

    /* Replay (first_div - 1) steps to inspect the exact instruction that caused divergence */
    bisect_restore_pair(ref, cand, ref_ckpt_id, cand_ckpt_id);
    if (first_div > 1U) {
        ref->chunk_status = diff_machine_exec(ref, first_div - 1U);
    }
    IvoryWord pre_pc = ref->cpu->pc;
    uint32_t pre_vma = (uint32_t)pre_pc.q.pointer;
    bool pre_odd = (pre_pc.q.data_type == DTP_ODD_PC);
    uint64_t pre_instr = ref->cpu->instr_count;

    IvoryWord insn_word = {0};
    (void)ref->loader.api->ivory_mem_peek_vma(ref->cpu, pre_vma, &insn_word, NULL);

    IvoryDisasmLine lines[2];
    size_t nlines = ivory_disasm_word(pre_vma, insn_word, lines);
    char dis_buf[192] = "<decode-err>";
    if (nlines == 1U) {
        (void)ivory_disasm_format_compact(&lines[0], dis_buf, sizeof(dis_buf));
    } else if (nlines == 2U) {
        (void)ivory_disasm_format_compact(&lines[pre_odd ? 1U : 0U],
                                          dis_buf, sizeof(dis_buf));
    }
    if (!quiet_self_test) {
        fprintf(stderr,
                "\n=== DIFFERENTIAL DIVERGENCE PINPOINTED ===\n"
                "  Engines  : %s (ref) vs %s (cand)\n"
                "  Instr #  : %" PRIu64 " (step %" PRIu64 " in chunk)\n"
                "  PC       : 0x%08X:%c  raw=0x%010" PRIX64 "\n"
                "  Disasm   : %s\n"
                "  Mismatch : %s\n"
                "==========================================\n",
                engine_name(ref->engine), engine_name(cand->engine),
                pre_instr, first_div - 1U, pre_vma, pre_odd ? 'O' : 'E',
                insn_word.raw & IVORY_WORD_MASK, dis_buf, reason);
    }
    if (out_diverge_instr) {
        *out_diverge_instr = pre_instr;
    }
    if (out_diverge_pc) {
        *out_diverge_pc = pre_vma;
    }
    return true;
}

/* ========================================================================== *
 * Lockstep Pair Runner                                                       *
 * ========================================================================== */

typedef struct DiffRunOpts {
    const char *so_path;
    const IfepImage *rom_img;
    uint64_t    max_steps;
    uint64_t    chunk_steps;
    bool        use_threads;
    bool        expect_diag_mailbox;
    bool        do_midrun_reload;
    uint64_t    inject_fault_step; /* UINT64_MAX = disabled */
    bool        quiet_self_test;
} DiffRunOpts;

static bool run_lockstep_pair(DiffEngineKind ref_eng, DiffEngineKind cand_eng,
                              const DiffRunOpts *opts,
                              uint64_t *out_div_instr, uint32_t *out_div_pc) {
    DiffMachine ref, cand;

    /* Snapshot initial NVRAM once so both machines start with identical TOD bytes */
    MerlinBoard *seed_board = (MerlinBoard *)alloc_page_aligned(sizeof(MerlinBoard));
    IvoryCoreLoader seed_loader;
    memset(&seed_loader, 0, sizeof(seed_loader));
    char err[256] = {0};
    assert(ivory_core_loader_open(&seed_loader, opts->so_path, err, sizeof(err)) == IVORY_OK);
    seed_loader.api->merlin_init(seed_board, true);
    Mk48t02Nvram initial_nvram = seed_board->nvram;
    ivory_core_loader_close(&seed_loader);
    emu_aligned_free(seed_board);

    diff_machine_init(&ref,  opts->so_path, opts->rom_img, &initial_nvram, ref_eng);
    diff_machine_init(&cand, opts->so_path, opts->rom_img, &initial_nvram, cand_eng);

    uint64_t total_steps = 0U;
    uint32_t chunk_idx = 0U;
    bool reloaded = false;
    bool ok = true;

    while (total_steps < opts->max_steps && !ref.cpu->halted && !cand.cpu->halted) {
        uint64_t rem = opts->max_steps - total_steps;
        uint64_t step_n = (rem < opts->chunk_steps) ? rem : opts->chunk_steps;

        /* Capture COW checkpoints before executing this chunk */
        uint32_t ckpt_ref = 0U, ckpt_cand = 0U;
        assert(ivory_ckpt_take(&ref.ckpts, ref.cpu, ref.mem, ref.board,
                               ref.loader.api, "chunk", false, &ckpt_ref) == IVORY_OK);
        assert(ivory_ckpt_take(&cand.ckpts, cand.cpu, cand.mem, cand.board,
                               cand.loader.api, "chunk", false, &ckpt_cand) == IVORY_OK);

        /* Optional mid-run live libivory_core hot-reload on Candidate at chunk 4 */
        if (opts->do_midrun_reload && !reloaded && chunk_idx == 4U) {
            char rerr[256] = {0};
            assert(ivory_core_loader_reload(&cand.loader, NULL, rerr, sizeof(rerr)) == IVORY_OK);
            assert(cand.loader.reload_count == 1U);
            reloaded = true;
        }

        ref.chunk_steps  = step_n;
        cand.chunk_steps = step_n;

        if (opts->use_threads) {
            EmuThread ta, tb;
            assert(emu_thread_create(&ta, diff_chunk_worker, &ref));
            assert(emu_thread_create(&tb, diff_chunk_worker, &cand));
            emu_thread_join(&ta);
            emu_thread_join(&tb);
        } else {
            (void)diff_chunk_worker(&ref);
            (void)diff_chunk_worker(&cand);
        }

        /* Optional fault injection strictly for --self-test-bisect */
        if (opts->inject_fault_step != UINT64_MAX &&
            cand.cpu->instr_count >= opts->inject_fault_step &&
            total_steps < opts->inject_fault_step) {
            cand.cpu->sp.q.pointer ^= 1U;
        }

        char reason[256] = {0};
        if (!diff_compare_machines(&ref, &cand, false, reason, sizeof(reason))) {
            bool pinpointed = bisect_diverging_chunk(&ref, &cand, ckpt_ref, ckpt_cand,
                                                     step_n, opts->inject_fault_step,
                                                     opts->quiet_self_test,
                                                     out_div_instr, out_div_pc);
            if (!pinpointed && !opts->quiet_self_test) {
                fprintf(stderr, "ERROR: chunk %u diverged (%s) but bisector did not reproduce\n",
                        chunk_idx, reason);
            }
            ok = false;
            break;
        }

        total_steps = ref.cpu->instr_count;
        chunk_idx++;
    }

    if (ok && opts->expect_diag_mailbox) {
        IvoryWord magic = {0}, mask = {0}, passes = {0}, crc = {0};
        IvoryWord fail_id = {0}, fail_got = {0}, fail_exp = {0};
        IvoryWord traps = {0}, clk_delta = {0};

        assert(ref.loader.api->ivory_mem_peek_vma(ref.cpu, VMA_DIAG_MAGIC, &magic, NULL));
        assert(ref.loader.api->ivory_mem_peek_vma(ref.cpu, VMA_DIAG_SUITE_MASK, &mask, NULL));
        assert(ref.loader.api->ivory_mem_peek_vma(ref.cpu, VMA_DIAG_PASS_COUNT, &passes, NULL));
        assert(ref.loader.api->ivory_mem_peek_vma(ref.cpu, VMA_DIAG_CRC, &crc, NULL));
        assert(ref.loader.api->ivory_mem_peek_vma(ref.cpu, VMA_DIAG_FAIL_ID, &fail_id, NULL));
        assert(ref.loader.api->ivory_mem_peek_vma(ref.cpu, VMA_DIAG_FAIL_GOT, &fail_got, NULL));
        assert(ref.loader.api->ivory_mem_peek_vma(ref.cpu, VMA_DIAG_FAIL_EXP, &fail_exp, NULL));
        assert(ref.loader.api->ivory_mem_peek_vma(ref.cpu, VMA_DIAG_TRAP_COUNT, &traps, NULL));
        assert(ref.loader.api->ivory_mem_peek_vma(ref.cpu, VMA_DIAG_CLOCK_DELTA, &clk_delta, NULL));

        if (!ref.cpu->halted || magic.q.pointer != DIAG_MAGIC_PASS ||
            mask.q.pointer != DIAG_EXPECTED_MASK || fail_id.q.pointer != 0U ||
            traps.q.pointer != DIAG_EXPECTED_TRAPS || clk_delta.q.pointer == 0U ||
            (ref.board->leds & 0xFFU) != DIAG_EXPECTED_LED) {
            fprintf(stderr,
                    "FATAL: Diagnostic PROM self-check failed!\n"
                    "  halted=%d magic=0x%08X (exp 0x%08X) mask=0x%02X (exp 0x%02X)\n"
                    "  passes=%u traps=%u (exp %u) clk_delta=%u led=0x%02X (exp 0x%02X)\n"
                    "  fail_id=0x%04X got=0x%08X exp=0x%08X pc=0x%08X\n",
                    (int)ref.cpu->halted, (unsigned)magic.q.pointer, DIAG_MAGIC_PASS,
                    (unsigned)mask.q.pointer, DIAG_EXPECTED_MASK,
                    (unsigned)passes.q.pointer, (unsigned)traps.q.pointer, DIAG_EXPECTED_TRAPS,
                    (unsigned)clk_delta.q.pointer, (unsigned)(ref.board->leds & 0xFFU),
                    DIAG_EXPECTED_LED, (unsigned)fail_id.q.pointer,
                    (unsigned)fail_got.q.pointer, (unsigned)fail_exp.q.pointer,
                    (unsigned)ref.cpu->pc.q.pointer);
            ok = false;
        } else {
            double ref_mips  = (ref.elapsed_us > 0U)
                                   ? ((double)ref.cpu->instr_count / (double)ref.elapsed_us)
                                   : 0.0;
            double cand_mips = (cand.elapsed_us > 0U)
                                   ? ((double)cand.cpu->instr_count / (double)cand.elapsed_us)
                                   : 0.0;
            printf("PASS: lockstep [%s vs %s]%s -- %" PRIu64 " instrs (%u chunks, %s), "
                   "suites=0x%02X checks=%u traps=%u crc=0x%08X (%.1f vs %.1f MIPS)\n",
                   engine_name(ref_eng), engine_name(cand_eng),
                   reloaded ? " +hot-reload" : "",
                   ref.cpu->instr_count, chunk_idx,
                   opts->use_threads ? "parallel" : "serial",
                   (unsigned)mask.q.pointer, (unsigned)passes.q.pointer,
                   (unsigned)traps.q.pointer, (unsigned)crc.q.pointer,
                   ref_mips, cand_mips);
        }
    } else if (ok) {
        double ref_mips  = (ref.elapsed_us > 0U)
                               ? ((double)ref.cpu->instr_count / (double)ref.elapsed_us)
                               : 0.0;
        double cand_mips = (cand.elapsed_us > 0U)
                               ? ((double)cand.cpu->instr_count / (double)cand.elapsed_us)
                               : 0.0;
        printf("PASS: custom-rom lockstep [%s vs %s]%s -- %" PRIu64 " instrs (%u chunks, %s, "
               "halted=%d, pc=0x%08X, led=0x%02X, %.1f vs %.1f MIPS)\n",
               engine_name(ref_eng), engine_name(cand_eng),
               reloaded ? " +hot-reload" : "",
               ref.cpu->instr_count, chunk_idx,
               opts->use_threads ? "parallel" : "serial",
               (int)ref.cpu->halted, (unsigned)ref.cpu->pc.q.pointer,
               (unsigned)(ref.board->leds & 0xFFU), ref_mips, cand_mips);
    }

    diff_machine_destroy(&cand);
    diff_machine_destroy(&ref);
    return ok;
}

static void detect_host_tiers(const char *so_path, uint8_t *out_tier, uint8_t *out_decode_tier) {
    IvoryCoreLoader loader;
    memset(&loader, 0, sizeof(loader));
    char err[256] = {0};
    assert(ivory_core_loader_open(&loader, so_path, err, sizeof(err)) == IVORY_OK);

    MerlinBoard *board = (MerlinBoard *)alloc_page_aligned(sizeof(MerlinBoard));
    IvoryMem *mem = (IvoryMem *)alloc_page_aligned(sizeof(IvoryMem));
    loader.api->merlin_init(board, true);
    assert(loader.api->ivory_mem_init(mem, 4096U, board) == IVORY_OK);
    if (out_tier) {
        *out_tier = (mem->dcache != NULL) ? mem->dcache->accel_tier : 0U;
    }
    if (out_decode_tier) {
        *out_decode_tier = (mem->dcache != NULL) ? mem->dcache->decode_tier : 0U;
    }

    loader.api->ivory_mem_destroy(mem);
    ivory_core_loader_close(&loader);
    emu_aligned_free(mem);
    emu_aligned_free(board);
}

int main(int argc, char **argv) {
    const char *rom_lo = NULL;
    const char *rom_hi = NULL;
    uint64_t max_steps = UINT64_C(5000000);
    uint64_t chunk_steps = UINT64_C(4096);
    bool use_threads = true;
    bool self_test_bisect_only = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--rom") == 0 && i + 1 < argc) {
            rom_lo = argv[++i];
        } else if (strcmp(argv[i], "--rom-hi") == 0 && i + 1 < argc) {
            rom_hi = argv[++i];
        } else if (strcmp(argv[i], "--steps") == 0 && i + 1 < argc) {
            max_steps = strtoull(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--chunk") == 0 && i + 1 < argc) {
            chunk_steps = strtoull(argv[++i], NULL, 0);
            if (chunk_steps == 0U) {
                chunk_steps = 1U;
            }
        } else if (strcmp(argv[i], "--no-threads") == 0) {
            use_threads = false;
        } else if (strcmp(argv[i], "--self-test-bisect") == 0) {
            self_test_bisect_only = true;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            printf("Usage: %s [--rom <path>] [--rom-hi <path>] [--steps <N>] "
                   "[--chunk <K>] [--no-threads] [--self-test-bisect]\n", argv[0]);
            return 0;
        } else {
            fprintf(stderr, "Unknown argument: %s\n", argv[i]);
            return 2;
        }
    }

    const char *so_path = resolve_core_so_path();
    assert(so_path != NULL);

    bool using_diag_rom = (rom_lo == NULL);
    if (using_diag_rom) {
        rom_lo = resolve_default_diag_rom();
        if (rom_lo == NULL) {
            fprintf(stderr, "FATAL: diagnostic PROM fixture diag-prom.dump not found\n");
            return 1;
        }
    }

    IfepImage rom_img;
    memset(&rom_img, 0, sizeof(rom_img));
    if (ifep_load_rom_files(rom_lo, rom_hi, &rom_img) != IVORY_OK) {
        fprintf(stderr, "FATAL: failed to load PROM image '%s'\n", rom_lo);
        return 1;
    }

    uint8_t host_tier = 0U;
    uint8_t host_decode_tier = 0U;
    detect_host_tiers(so_path, &host_tier, &host_decode_tier);
    bool has_avx2      = ivory_accel_uses_avx2(host_decode_tier);
    bool has_avx2_asm  = has_avx2 && (host_tier == (uint8_t)IVORY_ACCEL_AVX2_ASM ||
                                      host_tier == (uint8_t)IVORY_ACCEL_JIT_X64);
    bool has_jit       = (host_tier == (uint8_t)IVORY_ACCEL_JIT_X64);
    bool has_neon      = ivory_accel_uses_neon(host_decode_tier);
    bool has_arm64_asm = (host_tier == (uint8_t)IVORY_ACCEL_ARM64_ASM);

    DiffRunOpts opts;
    memset(&opts, 0, sizeof(opts));
    opts.so_path             = so_path;
    opts.rom_img             = &rom_img;
    opts.max_steps           = max_steps;
    opts.chunk_steps         = chunk_steps;
    opts.use_threads         = use_threads;
    opts.expect_diag_mailbox = using_diag_rom;
    opts.do_midrun_reload    = false;
    opts.inject_fault_step   = UINT64_MAX;
    opts.quiet_self_test     = false;

    if (!self_test_bisect_only) {
        /* Pair 1: Always verify step-oracle vs portable64-c (all CPUs & OSes) */
        if (!run_lockstep_pair(ENGINE_STEP_ORACLE, ENGINE_PORTABLE_C, &opts, NULL, NULL)) {
            ifep_free(&rom_img);
            return 1;
        }

        /* Pair 2: When x86-64-v3 AVX2 C tier is available, verify portable64-c vs avx2-c */
        if (has_avx2) {
            if (!run_lockstep_pair(ENGINE_PORTABLE_C, ENGINE_AVX2_C, &opts, NULL, NULL)) {
                ifep_free(&rom_img);
                return 1;
            }
        }

        /* Pair 3: When x86-64-v3 AVX2 ASM tier is available, verify portable64-c vs avx2-asm + hot-reload */
        if (has_avx2_asm) {
            DiffRunOpts v3_opts = opts;
            v3_opts.do_midrun_reload = true;
            if (!run_lockstep_pair(ENGINE_PORTABLE_C, ENGINE_AVX2_ASM, &v3_opts, NULL, NULL)) {
                ifep_free(&rom_img);
                return 1;
            }
        }

        /* Pair 4: When W^X x86-64 JIT tier is available, verify portable64-c vs jit-x64 + hot-reload */
        if (has_jit) {
            DiffRunOpts jit_opts = opts;
            jit_opts.do_midrun_reload = true;
            if (!run_lockstep_pair(ENGINE_PORTABLE_C, ENGINE_JIT_X64, &jit_opts, NULL, NULL)) {
                ifep_free(&rom_img);
                return 1;
            }
        }

        /* Pair 5: When ARM64 NEON C tier is available, verify portable64-c vs neon-c */
        if (has_neon) {
            if (!run_lockstep_pair(ENGINE_PORTABLE_C, ENGINE_ARM64_NEON_C, &opts, NULL, NULL)) {
                ifep_free(&rom_img);
                return 1;
            }
        }

        /* Pair 6: When ARM64 ASM tier is available, verify portable64-c vs arm64-asm + hot-reload */
        if (has_arm64_asm) {
            DiffRunOpts a64_opts = opts;
            a64_opts.do_midrun_reload = true;
            if (!run_lockstep_pair(ENGINE_PORTABLE_C, ENGINE_ARM64_ASM, &a64_opts, NULL, NULL)) {
                ifep_free(&rom_img);
                return 1;
            }
        }
    }

    /* Built-in Bisector Self-Test: inject a 1-bit SP perturbation at instruction #5000
     * (inside chunk 1 when chunk=4096) and assert the COW-rewind bisector catches and
     * pinpoints instruction #4999 (the exact step whose post-state diverged!). */
    if (using_diag_rom || self_test_bisect_only) {
        DiffRunOpts bopts = opts;
        bopts.expect_diag_mailbox = false;
        bopts.do_midrun_reload    = false;
        bopts.max_steps           = UINT64_C(16384);
        bopts.chunk_steps         = UINT64_C(4096);
        bopts.inject_fault_step   = UINT64_C(5000);
        bopts.quiet_self_test     = !self_test_bisect_only;

        uint64_t div_instr = UINT64_MAX;
        uint32_t div_pc    = 0U;
        DiffEngineKind cand_k = has_jit
                                    ? ENGINE_JIT_X64
                                    : (has_arm64_asm
                                           ? ENGINE_ARM64_ASM
                                           : (has_avx2_asm
                                                  ? ENGINE_AVX2_ASM
                                                  : (has_neon ? ENGINE_ARM64_NEON_C : ENGINE_PORTABLE_C)));
        bool matched = run_lockstep_pair(ENGINE_STEP_ORACLE, cand_k, &bopts, &div_instr, &div_pc);
        assert(!matched);
        assert(div_instr == UINT64_C(4999));
        if (using_diag_rom) {
            assert(div_pc >= UINT32_C(0xF8007162));
        } else {
            assert(div_pc != 0U);
        }
        printf("PASS: bisector self-test (injected fault at step 5000 -> pinpointed instr=%" PRIu64
               " pc=0x%08X)\n", div_instr, div_pc);
    }

    ifep_free(&rom_img);
    printf("ALL DIFF LOCKSTEP TESTS PASSED (host_max_tier=%u, decode_tier=%u)\n",
           (unsigned)host_tier, (unsigned)host_decode_tier);
    return 0;
}
