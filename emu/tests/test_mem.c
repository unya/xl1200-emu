/*
 * SPDX-License-Identifier: MIT
 *
 * test_mem.c — Unit tests for emu/src/mem.c
 *
 * Tests memory lifecycle, physical routing, Boot Communication Area,
 * PHT hash/rehash, map cache, stack cache shadowing, GC barriers,
 * and all 13 Table-13 memory cycles.
 */

#include "ivory_emu.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ========================================================================== *
 * Local Test Stubs (ONLY inside test_mem.c)                                  *
 * ========================================================================== */

static uint32_t g_mmio_read_calls = 0;
static uint32_t g_mmio_write_calls = 0;
static uint32_t g_last_mmio_pma = 0;
static IvoryWord g_last_mmio_val = { 0 };
static IvoryWord g_mmio_ret_val = { 0 };

static uint32_t g_trap_calls = 0;
static IvoryTrapVector g_last_trap = 0;
static uint32_t g_last_fault_vma = 0;
static uint32_t g_last_microstate = 0;
static bool g_last_post_trap = false;

static void reset_stubs(void) {
    g_mmio_read_calls = 0;
    g_mmio_write_calls = 0;
    g_last_mmio_pma = 0;
    g_last_mmio_val.raw = 0;
    g_mmio_ret_val = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x12345678U);

    g_trap_calls = 0;
    g_last_trap = (IvoryTrapVector)0;
    g_last_fault_vma = 0;
    g_last_microstate = 0;
    g_last_post_trap = false;
}

IvoryStatus merlin_io_read(MerlinBoard *board, uint32_t pma, IvoryWord *out) {
    (void)board;
    g_mmio_read_calls++;
    g_last_mmio_pma = pma;
    *out = g_mmio_ret_val;
    return IVORY_OK;
}

IvoryStatus merlin_io_write(MerlinBoard *board, uint32_t pma, IvoryWord val) {
    (void)board;
    g_mmio_write_calls++;
    g_last_mmio_pma = pma;
    g_last_mmio_val = val;
    return IVORY_OK;
}

IvoryStatus ivory_cpu_take_trap(IvoryCpu *cpu, IvoryTrapVector trap,
                                uint32_t fault_vma, uint32_t microstate, bool post_trap) {
    (void)cpu;
    g_trap_calls++;
    g_last_trap = trap;
    g_last_fault_vma = fault_vma;
    g_last_microstate = microstate;
    g_last_post_trap = post_trap;
    return IVORY_TRAP_TAKEN;
}

/* ========================================================================== *
 * Test Helpers                                                               *
 * ========================================================================== */

static void setup_env(IvoryMem *mem, MerlinBoard *board, IvoryCpu *cpu) {
    reset_stubs();
    memset(board, 0, sizeof(*board));
    assert(ivory_mem_init(mem, IVORY_EMU_DEFAULT_RAM_WORDS, board) == IVORY_OK);
    memset(cpu, 0, sizeof(*cpu));
    cpu->mem = mem;
}

static void init_test_pht(IvoryCpu *cpu, uint32_t pht_pma, uint32_t num_buckets) {
    assert((num_buckets & (num_buckets - 1U)) == 0U);
    uint32_t total_entries = num_buckets * 4U;
    IvoryPhtEntry e;
    e.pht0.raw = 0;
    e.pht0.bits.vpn = IVORY_PHT_INVALID_VPN;
    e.pht0.bits.fault_request = 1U;
    e.pht0.bits.data_type = DTP_FIXNUM;
    e.pht0.bits.end_collision_chain = 1U;
    e.pht1.raw = 0;
    e.pht1.bits.data_type = DTP_FIXNUM;

    for (uint32_t i = 0; i < total_entries; i++) {
        assert(ivory_mem_raw_write_pma(cpu->mem, pht_pma + i * 2U,
                                       (IvoryWord){ .raw = e.pht0.raw }) == IVORY_OK);
        assert(ivory_mem_raw_write_pma(cpu->mem, pht_pma + i * 2U + 1U,
                                       (IvoryWord){ .raw = e.pht1.raw }) == IVORY_OK);
    }

    cpu->scratchpad[IVORY_REG_PHT_BASE - 01000] =
        ivory_make_word(IVORY_CDR_NEXT, DTP_PHYSICAL_ADDRESS, pht_pma);
    /* Include high software flags in <31:28> like Genera storage.lisp does */
    cpu->scratchpad[IVORY_REG_PHT_MASK - 01000] =
        ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM,
                        UINT32_C(0xF0000000) | ((num_buckets - 1U) << 3));
    cpu->scratchpad[IVORY_REG_COUNT_MAP_RELOADS - 01000] =
        ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0U);
}

static uint32_t make_pht1_raw(uint32_t ppn, bool modified, bool write_protect,
                              bool cache_inhibit, bool transport_trap, uint8_t eph_ref) {
    IvoryPhtEntry e;
    e.pht1.raw = 0;
    e.pht1.bits.ppn = ppn;
    e.pht1.bits.modified = modified ? 1U : 0U;
    e.pht1.bits.write_protect = write_protect ? 1U : 0U;
    e.pht1.bits.cache_inhibit = cache_inhibit ? 1U : 0U;
    e.pht1.bits.transport_trap = transport_trap ? 1U : 0U;
    e.pht1.bits.ephemeral_reference = eph_ref & 0x0FU;
    return (uint32_t)e.pht1.raw;
}

static void write_pht_slot(IvoryMem *mem, uint32_t pht_pma, uint32_t bucket_off,
                           uint32_t slot, uint32_t vpn, uint32_t age, bool fault_req,
                           bool end_chain, uint32_t ppn, bool modified, bool write_protect,
                           bool transport_trap, uint8_t eph_ref) {
    IvoryPhtEntry e;
    e.pht0.raw = 0;
    e.pht0.bits.age = age & 0x0FU;
    e.pht0.bits.fault_request = fault_req ? 1U : 0U;
    e.pht0.bits.vpn = vpn;
    e.pht0.bits.data_type = DTP_FIXNUM;
    e.pht0.bits.end_collision_chain = end_chain ? 1U : 0U;

    e.pht1.raw = 0;
    e.pht1.bits.ppn = ppn;
    e.pht1.bits.modified = modified ? 1U : 0U;
    e.pht1.bits.write_protect = write_protect ? 1U : 0U;
    e.pht1.bits.transport_trap = transport_trap ? 1U : 0U;
    e.pht1.bits.ephemeral_reference = eph_ref & 0x0FU;
    e.pht1.bits.data_type = DTP_FIXNUM;

    uint32_t pma = pht_pma + bucket_off + slot * 2U;
    assert(ivory_mem_raw_write_pma(mem, pma, (IvoryWord){ .raw = e.pht0.raw }) == IVORY_OK);
    assert(ivory_mem_raw_write_pma(mem, pma + 1U, (IvoryWord){ .raw = e.pht1.raw }) == IVORY_OK);
}

/* ========================================================================== *
 * Tests                                                                      *
 * ========================================================================== */

static void test_lifecycle_and_physical_routing(void) {
    IvoryMem mem;
    MerlinBoard board;
    memset(&board, 0, sizeof(board));
    reset_stubs();

    assert(ivory_mem_init(&mem, 0U, &board) == IVORY_OK);
    assert(mem.ram_words == IVORY_EMU_DEFAULT_RAM_WORDS);
    assert(mem.vram_words == IVORY_EMU_VRAM_WORDS);
    assert(mem.boot_prom_words == IVORY_EMU_BOOT_PROM_WORDS);
    assert(mem.scsi_io_buf == mem.io_sram + 0x5000U);

    /* Verify XL1200 Boot Communication Area words */
    const IvoryWord nil_word =
        ivory_make_word(IVORY_CDR_NEXT, DTP_NIL, IVORY_VMA_EQUALS_PMA_BASE | IVORY_NIL_PMA);
    assert(mem.boot_comm[0x00].raw == nil_word.raw);
    assert(mem.boot_comm[0x01].q.data_type == DTP_FIXNUM && mem.boot_comm[0x01].q.pointer == 0x209U);
    assert(mem.boot_comm[0x02].q.data_type == DTP_LOCATIVE && mem.boot_comm[0x02].q.pointer == 0xF8000100U);
    assert(mem.boot_comm[0x03].q.data_type == DTP_FIXNUM && mem.boot_comm[0x03].q.pointer == 0x0E00U);
    assert(mem.boot_comm[0x04].q.data_type == DTP_EVEN_PC &&
           mem.boot_comm[0x04].q.pointer == IVORY_BOOT_SPY_HALT_VMA);
    assert(mem.boot_comm[0x05].raw == nil_word.raw);
    assert(mem.boot_comm[0x06].raw == nil_word.raw);
    assert(mem.boot_comm[0x07].q.data_type == DTP_LOCATIVE && mem.boot_comm[0x07].q.pointer == 0xF8000F00U);
    assert(mem.boot_comm[0x08].raw == nil_word.raw);
    assert(mem.boot_comm[0x09].raw == nil_word.raw);
    assert(mem.boot_comm[0x0A].q.data_type == DTP_FIXNUM && mem.boot_comm[0x0A].q.pointer == 316U);
    for (uint32_t i = 0U; i < IVORY_BOOT_SPY_HALT_WORDS; i++) {
        IvoryWord w = mem.boot_comm[IVORY_BOOT_SPY_HALT_OFFSET + i];
        assert(w.packed_instr.top_bits == 3U);
        assert(w.packed_instr.even_instr == ((uint32_t)OP_HALT << 10));
        assert(w.packed_instr.odd_instr == ((uint32_t)OP_HALT << 10));
        assert(w.packed_instr.seq_code == IVORY_SEQ_PC_EVEN_2_ODD_3);
    }
    assert(mem.boot_comm[0x1F].raw == nil_word.raw);

    /* Verify Merlin Main Board ID ROM (0x07FE0020..0x07FE002F and fallback 0x07FE0030..0x07FE003F) */
    const uint32_t default_id_bytes[6] = { 0xB0U, 0x04U, 0x00U, 0x00U, 0x42U, 0x0EU }; /* 1200, 3650 */
    for (uint32_t i = 0U; i < 6U; i++) {
        assert(mem.boot_comm[0x20U + i].q.data_type == DTP_FIXNUM &&
               mem.boot_comm[0x20U + i].q.pointer == default_id_bytes[i]);
        assert(mem.boot_comm[0x30U + i].q.data_type == DTP_FIXNUM &&
               mem.boot_comm[0x30U + i].q.pointer == default_id_bytes[i]);
    }
    for (uint32_t i = 0x26U; i < 0x30U; i++) {
        assert(mem.boot_comm[i].q.data_type == DTP_FIXNUM && mem.boot_comm[i].q.pointer == 0U);
    }
    for (uint32_t i = 0x36U; i < IVORY_BOOT_COMM_AREA_WORDS; i++) {
        assert(mem.boot_comm[i].q.data_type == DTP_FIXNUM && mem.boot_comm[i].q.pointer == 0U);
    }

    /* Default ID ROM survives ivory_mem_reset() */
    ivory_mem_reset(&mem);
    for (uint32_t i = 0U; i < 6U; i++) {
        assert(mem.boot_comm[0x20U + i].q.data_type == DTP_FIXNUM &&
               mem.boot_comm[0x20U + i].q.pointer == default_id_bytes[i]);
        assert(mem.boot_comm[0x30U + i].q.data_type == DTP_FIXNUM &&
               mem.boot_comm[0x30U + i].q.pointer == default_id_bytes[i]);
    }

    /* Custom Main Board serial & mfg_days (main_id_flags bit 0) survive ivory_mem_reset() */
    board.main_serial = UINT32_C(0x12345678);
    board.main_mfg_days = (uint16_t)0x1A2BU;
    board.main_id_flags = 1U;
    ivory_mem_reset(&mem);
    const uint32_t custom_id_bytes[6] = { 0x78U, 0x56U, 0x34U, 0x12U, 0x2BU, 0x1AU };
    for (uint32_t i = 0U; i < 6U; i++) {
        assert(mem.boot_comm[0x20U + i].q.data_type == DTP_FIXNUM &&
               mem.boot_comm[0x20U + i].q.pointer == custom_id_bytes[i]);
        assert(mem.boot_comm[0x30U + i].q.data_type == DTP_FIXNUM &&
               mem.boot_comm[0x30U + i].q.pointer == custom_id_bytes[i]);
    }
    for (uint32_t i = 0x26U; i < 0x30U; i++) {
        assert(mem.boot_comm[i].q.data_type == DTP_FIXNUM && mem.boot_comm[i].q.pointer == 0U);
    }
    for (uint32_t i = 0x36U; i < IVORY_BOOT_COMM_AREA_WORDS; i++) {
        assert(mem.boot_comm[i].q.data_type == DTP_FIXNUM && mem.boot_comm[i].q.pointer == 0U);
    }
    /* Restore default identity for subsequent assertions */
    board.main_serial = 0U;
    board.main_mfg_days = 0U;
    board.main_id_flags = 0U;
    ivory_mem_reset(&mem);

    /* Verify BOOT-DATA-AREA at 0x00000F00 (+0x2E..+0x38) */
    assert(mem.ram[0x00000F00U + 0x2EU].q.data_type == DTP_FIXNUM &&
           mem.ram[0x00000F00U + 0x2EU].q.pointer == 0U);
    assert(mem.ram[0x00000F00U + 0x2FU].q.data_type == DTP_FIXNUM &&
           mem.ram[0x00000F00U + 0x2FU].q.pointer == 0U);
    for (uint32_t off = 0x30U; off <= 0x38U; off++) {
        assert(mem.ram[0x00000F00U + off].raw == nil_word.raw);
    }

    /* DRAM read/write & out-of-bounds */
    IvoryWord w = ivory_make_word(IVORY_CDR_NORMAL, DTP_LIST, 0x12345678U);
    IvoryWord out = { 0 };
    assert(ivory_mem_raw_write_pma(&mem, 0x00000000U, w) == IVORY_OK);
    assert(ivory_mem_raw_write_pma(&mem, 0x007FFFFFU, w) == IVORY_OK);
    assert(ivory_mem_raw_read_pma(&mem, 0x007FFFFFU, &out) == IVORY_OK);
    assert(out.raw == w.raw);
    assert(ivory_mem_raw_read_pma(&mem, 0x00800000U, &out) == IVORY_ERR_BUS_FAULT);
    assert(ivory_mem_raw_write_pma(&mem, 0x00800000U, w) == IVORY_ERR_BUS_FAULT);

    /* Boot PROM is readable, not writable via PMA */
    mem.boot_prom[0x40] = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, 0xF8007162U);
    assert(ivory_mem_raw_read_pma(&mem, IVORY_RESET_VECTOR_PMA, &out) == IVORY_OK);
    assert(out.q.pointer == 0xF8007162U);
    assert(ivory_mem_raw_write_pma(&mem, IVORY_RESET_VECTOR_PMA, w) == IVORY_ERR_BUS_FAULT);

    /* boot_comm[0..63] via PMA is read-only ROM (writes ignored silently, never mutate ROM) */
    assert(ivory_mem_raw_read_pma(&mem, IVORY_BOOT_COMM_AREA_PMA + 1U, &out) == IVORY_OK);
    assert(out.q.pointer == 0x209U);
    IvoryWord orig_bc4 = mem.boot_comm[4];
    IvoryWord orig_bc7 = mem.boot_comm[7];
    assert(ivory_mem_raw_write_pma(&mem, IVORY_BOOT_COMM_AREA_PMA + 4U, w) == IVORY_OK);
    assert(ivory_mem_raw_write_pma(&mem, IVORY_BOOT_COMM_AREA_PMA + 7U, w) == IVORY_OK);
    assert(mem.boot_comm[4].raw == orig_bc4.raw);
    assert(mem.boot_comm[7].raw == orig_bc7.raw);

    /* IO SRAM & scsi_io_buf */
    assert(ivory_mem_raw_write_pma(&mem, MERLIN_SCSI_IO_BUF_BASE_PMA + 3U, w) == IVORY_OK);
    assert(mem.scsi_io_buf[3].raw == w.raw);
    assert(ivory_mem_raw_read_pma(&mem, MERLIN_SCSI_IO_BUF_BASE_PMA + 3U, &out) == IVORY_OK);
    assert(out.raw == w.raw);

    /* VRAM sets vram_dirty */
    assert(!board.console.vram_dirty);
    assert(ivory_mem_raw_write_pma(&mem, MERLIN_VRAM_BASE_PMA + 10U, w) == IVORY_OK);
    assert(board.console.vram_dirty);
    assert(ivory_mem_raw_read_pma(&mem, MERLIN_VRAM_BASE_PMA + 10U, &out) == IVORY_OK);
    assert(out.raw == w.raw);

    /* Board 1 (0x50000000..0x5FFFFFFF) returns IVORY_ERR_BUS_FAULT directly */
    assert(ivory_mem_raw_read_pma(&mem, MERLIN_IO_BOARD1_BASE_PMA, &out) == IVORY_ERR_BUS_FAULT);
    assert(ivory_mem_raw_read_pma(&mem, 0x50004200U, &out) == IVORY_ERR_BUS_FAULT);
    assert(ivory_mem_raw_write_pma(&mem, 0x5FFFFFFFU, w) == IVORY_ERR_BUS_FAULT);
    assert(g_mmio_read_calls == 0U && g_mmio_write_calls == 0U);

    /* Merlin-II MMIO routing */
    assert(ivory_mem_raw_read_pma(&mem, MERLIN_NVRAM_BASE_PMA + 1U, &out) == IVORY_OK);
    assert(g_mmio_read_calls == 1U && g_last_mmio_pma == MERLIN_NVRAM_BASE_PMA + 1U);
    assert(ivory_mem_raw_write_pma(&mem, MERLIN_LEDS_PMA, w) == IVORY_OK);
    assert(g_mmio_write_calls == 1U && g_last_mmio_pma == MERLIN_LEDS_PMA && g_last_mmio_val.raw == w.raw);
    assert(ivory_mem_raw_read_pma(&mem, MERLIN_SCSI_CTRL_PMA, &out) == IVORY_OK);
    assert(g_mmio_read_calls == 2U && g_last_mmio_pma == MERLIN_SCSI_CTRL_PMA);
    assert(ivory_mem_raw_read_pma(&mem, MERLIN_VIC068_BASE_PMA, &out) == IVORY_OK);
    assert(g_mmio_read_calls == 3U && g_last_mmio_pma == MERLIN_VIC068_BASE_PMA);

    /* Reset clears RAM/VRAM/IO SRAM, re-inits boot_comm & BOOT-DATA-AREA, preserves Boot PROM */
    ivory_mem_reset(&mem);
    assert(mem.ram[0x007FFFFFU].raw == 0U);
    assert(mem.vram[10].raw == 0U);
    assert(mem.scsi_io_buf[3].raw == 0U);
    assert(mem.boot_comm[0].raw == nil_word.raw);
    assert(mem.boot_comm[4].q.data_type == DTP_EVEN_PC &&
           mem.boot_comm[4].q.pointer == IVORY_BOOT_SPY_HALT_VMA);
    assert(mem.boot_comm[IVORY_BOOT_SPY_HALT_OFFSET].packed_instr.even_instr ==
           ((uint32_t)OP_HALT << 10));
    assert(mem.boot_comm[1].q.pointer == 0x209U);
    assert(mem.ram[0x00000F00U + 0x36U].raw == nil_word.raw);
    assert(ivory_mem_raw_read_pma(&mem, IVORY_RESET_VECTOR_PMA, &out) == IVORY_OK);
    assert(out.q.pointer == 0xF8007162U);

    ivory_mem_destroy(&mem);
    printf("PASS: test_lifecycle_and_physical_routing\n");
}

static void test_zone31_dtp_phys_and_stack_cache(void) {
    IvoryMem mem;
    MerlinBoard board;
    IvoryCpu cpu;
    setup_env(&mem, &board, &cpu);

    /* Zone 31 DATA_READ of *BOOT-EMB-COMMUNICATION-AREA* (0xFFFE0000) returns DTP_NIL without trap */
    IvoryWord boot_emb = { 0 };
    assert(ivory_mem_cycle_read(&cpu, IVORY_BOOT_COMM_AREA_VMA, DTP_LOCATIVE,
                                IVORY_MEM_DATA_READ, &boot_emb, NULL) == IVORY_OK);
    assert(boot_emb.q.data_type == DTP_NIL &&
           boot_emb.q.pointer == (IVORY_VMA_EQUALS_PMA_BASE | IVORY_NIL_PMA));
    assert(g_trap_calls == 0U);

    /* Zone 31 VMA=PMA bypasses PHT and strips top 5 bits */
    uint32_t vma_z31 = 0xF8001234U;
    IvoryWord val = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 42U);
    assert(ivory_mem_cycle_write(&cpu, vma_z31, DTP_LOCATIVE, IVORY_MEM_DATA_WRITE, val, NULL) == IVORY_OK);
    assert(mem.ram[0x00001234U].q.pointer == 42U);

    /* Even if zone_oldspace is all 1s, Zone 31 must NOT take transport trap */
    cpu.zone_oldspace = 0xFFFFFFFFU;
    cpu.ephemeral_oldspace = 0U;
    IvoryWord ptr_to_zone1 = ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x08001000U);
    assert(ivory_mem_raw_write_pma(&mem, 0x00001235U, ptr_to_zone1) == IVORY_OK);
    IvoryWord out = { 0 };
    assert(ivory_mem_cycle_read(&cpu, 0xF8001235U, DTP_LOCATIVE, IVORY_MEM_DATA_READ, &out, NULL) == IVORY_OK);
    assert(out.raw == ptr_to_zone1.raw);
    assert(g_trap_calls == 0U);

    /* DTP_PHYSICAL_ADDRESS uses full 32-bit PMA (no Zone 31 truncation, bypasses stack cache) */
    cpu.stack_cache_lower_bound = 0xF8008000U;
    cpu.sp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, 0xF8008020U);
    cpu.stack_cache_overflow_limit = 0xF8008070U;
    cpu.stack_cache[0x40005010U & 0x7FU] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 999U);
    IvoryWord sram_val = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 777U);
    assert(ivory_mem_cycle_write(&cpu, 0x40005010U, DTP_PHYSICAL_ADDRESS,
                                 IVORY_MEM_RAW_READ, sram_val, NULL) == IVORY_OK);
    assert(mem.scsi_io_buf[0x10].raw == sram_val.raw);
    assert(ivory_mem_cycle_read(&cpu, 0x40005010U, DTP_PHYSICAL_ADDRESS,
                                IVORY_MEM_DATA_READ, &out, NULL) == IVORY_OK);
    assert(out.raw == sram_val.raw);

    /* DTP_PHYSICAL_ADDRESS to Board 1 -> bus error trap #o5124 */
    assert(ivory_mem_cycle_read(&cpu, 0x50004200U, DTP_PHYSICAL_ADDRESS,
                                IVORY_MEM_DATA_READ, &out, NULL) == IVORY_TRAP_TAKEN);
    assert(g_trap_calls == 1U && g_last_trap == IVORY_TRAP_MEMORY_BUS_ERROR);
    assert(g_last_fault_vma == 0x50004200U);

    /* Stack cache shadowing for normal VMA */
    cpu.stack_cache[0xF8008010U & 0x7FU] = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 555U);
    assert(ivory_mem_cycle_read(&cpu, 0xF8008010U, DTP_LOCATIVE, IVORY_MEM_DATA_READ, &out, NULL) == IVORY_OK);
    assert(out.q.pointer == 555U);
    /* Write through updates both stack_cache and RAM */
    IvoryWord w2 = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 888U);
    assert(ivory_mem_cycle_write(&cpu, 0xF8008010U, DTP_LOCATIVE, IVORY_MEM_DATA_WRITE, w2, NULL) == IVORY_OK);
    assert(cpu.stack_cache[0xF8008010U & 0x7FU].q.pointer == 888U);
    assert(mem.ram[0x00008010U].q.pointer == 888U);

    /*
     * Regression (#53 Bug #2): stack_cache_overflow_limit is a 5-bit circular comparator
     * (<6:2>) and may be <= lower_bound (e.g. 0x00000020 while lower_bound = 0xF8000000).
     * Shadowing must still hit cpu.stack_cache for lower_bound <= vma <= sp (< 128 words).
     */
    reset_stubs();
    cpu.stack_cache_lower_bound = 0xF8000000U;
    cpu.sp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, 0xF8000020U);
    cpu.stack_cache_overflow_limit = 0x00000020U;
    mem.ram[0x00000012U].raw = 0U; /* stale DTP_NULL in backing RAM */
    cpu.stack_cache[0xF8000012U & 0x7FU] = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 0xBEEFU);
    assert(ivory_mem_cycle_read(&cpu, 0xF8000012U, DTP_LOCATIVE, IVORY_MEM_DATA_READ, &out, NULL) == IVORY_OK);
    assert(out.q.data_type == DTP_FIXNUM && out.q.pointer == 0xBEEFU && out.q.cdr_code == IVORY_CDR_NIL);
    assert(g_trap_calls == 0U);

    ivory_mem_destroy(&mem);
    printf("PASS: test_zone31_dtp_phys_and_stack_cache\n");
}

static void test_pht_rehash_map_cache_and_faults(void) {
    IvoryMem mem;
    MerlinBoard board;
    IvoryCpu cpu;
    setup_env(&mem, &board, &cpu);

    uint32_t pht_pma = 0x00050000U;
    uint32_t num_buckets = 16U;
    init_test_pht(&cpu, pht_pma, num_buckets);
    uint32_t bucket_mask = (num_buckets - 1U) << 3;

    /* Put a page in Zone 2 via PHT rehash (bucket 0 full with end_chain=0, entry in rehash bucket) */
    uint32_t vma = 0x10002345U;
    uint32_t vpn = vma >> 8;
    uint32_t ppn = 0x0012U; /* PMA 0x001245 */
    uint32_t b0 = ivory_pht_hash(vma) & bucket_mask;
    uint32_t b1 = (ivory_pht_rehash_next(vpn) << 3) & bucket_mask;

    /* Fill b0 with dummy entries and clear end_collision_chain on slot 3 */
    for (uint32_t s = 0; s < 4U; s++) {
        write_pht_slot(&mem, pht_pma, b0, s, vpn + 100U + s, 0U, false, false, 0x20U + s, false, false, false, 0U);
    }
    /* Place target entry in b1 slot 2 with non-zero age=5 */
    write_pht_slot(&mem, pht_pma, b1, 2U, vpn, 5U, false, true, ppn, false, false, false, 0U);

    /* Put data at physical address (ppn << 8) | 0x45 */
    uint32_t target_pma = (ppn << 8) | (vma & 0xFFU);
    assert(ivory_mem_raw_write_pma(&mem, target_pma,
                                   ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xCAFEU)) == IVORY_OK);

    IvoryWord out = { 0 };
    assert(ivory_mem_cycle_read(&cpu, vma, DTP_LOCATIVE, IVORY_MEM_DATA_READ, &out, NULL) == IVORY_OK);
    assert(out.q.pointer == 0xCAFEU);
    assert(cpu.scratchpad[IVORY_REG_COUNT_MAP_RELOADS - 01000].q.pointer == 1U);

    /* Verify PHT0 age was cleared to 0 */
    IvoryWord pht0_after;
    assert(ivory_mem_raw_read_pma(&mem, pht_pma + b1 + 4U, &pht0_after) == IVORY_OK);
    IvoryPhtEntry chk;
    chk.pht0.raw = pht0_after.raw;
    assert(chk.pht0.bits.age == 0U);

    /* Map cache hit does not increment reload counter */
    assert(ivory_mem_cycle_read(&cpu, vma, DTP_LOCATIVE, IVORY_MEM_DATA_READ, &out, NULL) == IVORY_OK);
    assert(cpu.scratchpad[IVORY_REG_COUNT_MAP_RELOADS - 01000].q.pointer == 1U);

    /* Write barrier: writing a Zone 0 ephemeral group 2 pointer updates modified=1 and eph_ref bit 2 */
    IvoryWord eph_ptr = ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, 0x02000100U); /* group = (0x02000100 >> 24)&3 = 2 */
    assert(ivory_mem_cycle_write(&cpu, vma, DTP_LOCATIVE, IVORY_MEM_DATA_WRITE, eph_ptr, NULL) == IVORY_OK);
    IvoryWord pht1_after;
    assert(ivory_mem_raw_read_pma(&mem, pht_pma + b1 + 5U, &pht1_after) == IVORY_OK);
    chk.pht1.raw = pht1_after.raw;
    assert(chk.pht1.bits.modified == 1U);
    assert((chk.pht1.bits.ephemeral_reference & (1U << 2)) != 0U);

    /* load_map_entry only_if_matching vs unconditional & invalidate */
    ivory_mem_load_map_entry(&mem, 0x18000000U, make_pht1_raw(0x30U, false, true, false, false, 0U), true);
    assert(!mem.map_cache[(0x18000000U >> 8) & 1023U].valid);

    ivory_mem_load_map_entry(&mem, 0x18000000U, make_pht1_raw(0x30U, false, true, false, false, 0U), false);
    assert(mem.map_cache[(0x18000000U >> 8) & 1023U].valid);

    /* Write-protected page triggers #o5122 */
    reset_stubs();
    assert(ivory_mem_cycle_write(&cpu, 0x18000005U, DTP_LOCATIVE, IVORY_MEM_DATA_WRITE, eph_ptr, NULL) == IVORY_TRAP_TAKEN);
    assert(g_trap_calls == 1U && g_last_trap == IVORY_TRAP_PAGE_WRITE_FAULT && g_last_fault_vma == 0x18000005U);

    /* Invalidate single entry and test PHT miss -> #o5120 */
    ivory_mem_invalidate_map_entry(&mem, 0x18000000U);
    assert(!mem.map_cache[(0x18000000U >> 8) & 1023U].valid);
    reset_stubs();
    assert(ivory_mem_cycle_read(&cpu, 0x18000005U, DTP_LOCATIVE, IVORY_MEM_DATA_READ, &out, NULL) == IVORY_TRAP_TAKEN);
    assert(g_trap_calls == 1U && g_last_trap == IVORY_TRAP_PAGE_NOT_RESIDENT && g_last_fault_vma == 0x18000005U);

    /* Fault-request=1 -> #o5121 */
    uint32_t fault_vma = 0x20001000U;
    uint32_t fb = ivory_pht_hash(fault_vma) & bucket_mask;
    write_pht_slot(&mem, pht_pma, fb, 0U, fault_vma >> 8, 0U, true, true, 0x40U, false, false, false, 0U);
    reset_stubs();
    assert(ivory_mem_cycle_read(&cpu, fault_vma, DTP_LOCATIVE, IVORY_MEM_DATA_READ, &out, NULL) == IVORY_TRAP_TAKEN);
    assert(g_trap_calls == 1U && g_last_trap == IVORY_TRAP_PAGE_FAULT_REQUEST && g_last_fault_vma == fault_vma);

    /*
     * Regression (#318): Stale Map Cache transport_trap refresh via ivory_mem_invalidate_map_cache.
     * Cache page with transport_trap=0 -> oldspace DTP_LOCATIVE read succeeds; then set
     * PHT1.transport_trap=1 in RAM + invalidate map cache -> reload fires IVORY_TRAP_TRANSPORT.
     */
    uint32_t tt_vma = 0x14002010U;
    uint32_t tt_vpn = tt_vma >> 8;
    uint32_t tt_ppn = 0x0024U;
    uint32_t tt_pma = (tt_ppn << 8) | (tt_vma & 0xFFU);
    uint32_t tt_b = ivory_pht_hash(tt_vma) & bucket_mask;
    write_pht_slot(&mem, pht_pma, tt_b, 0U, tt_vpn, 0U, false, true, tt_ppn, false, false, false, 0U);
    cpu.zone_oldspace = (1U << 6); /* Zone 6 condemned as oldspace */
    IvoryWord old_loc = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, (6U << 27) | 0x44U);
    assert(ivory_mem_raw_write_pma(&mem, tt_pma, old_loc) == IVORY_OK);

    reset_stubs();
    assert(ivory_mem_cycle_read(&cpu, tt_vma, DTP_LOCATIVE, IVORY_MEM_DATA_READ, &out, NULL) == IVORY_OK);
    assert(out.raw == old_loc.raw && g_trap_calls == 0U);

    /* Update PHT1.transport_trap = 1 in RAM and flush Map Cache (%clear-map-cache) */
    write_pht_slot(&mem, pht_pma, tt_b, 0U, tt_vpn, 0U, false, true, tt_ppn, false, false, true, 0U);
    ivory_mem_invalidate_map_cache(&mem);
    reset_stubs();
    assert(ivory_mem_cycle_read(&cpu, tt_vma, DTP_LOCATIVE, IVORY_MEM_DATA_READ, &out, NULL) == IVORY_TRAP_TAKEN);
    assert(g_trap_calls == 1U && g_last_trap == IVORY_TRAP_TRANSPORT && g_last_fault_vma == tt_vma);

    /*
     * Regression (#318): DTP_GC_FORWARD is excluded from pointer types (I-Machine Spec p. 27),
     * so writing DTP_GC_FORWARD pointing into Zone 0 must NOT set PHT1.ephemeral_reference bits.
     */
    uint32_t gc_vma = 0x1C003020U;
    uint32_t gc_vpn = gc_vma >> 8;
    uint32_t gc_ppn = 0x0025U;
    uint32_t gc_b = ivory_pht_hash(gc_vma) & bucket_mask;
    write_pht_slot(&mem, pht_pma, gc_b, 0U, gc_vpn, 0U, false, true, gc_ppn, false, false, false, 0U);
    IvoryWord gc_fwd_zone0 = ivory_make_word(IVORY_CDR_NEXT, DTP_GC_FORWARD, 0x03000100U); /* Zone 0 group 3 */
    assert(ivory_mem_cycle_write(&cpu, gc_vma, DTP_LOCATIVE, IVORY_MEM_RAW_READ, gc_fwd_zone0, NULL) == IVORY_OK);
    IvoryWord gc_pht1;
    assert(ivory_mem_raw_read_pma(&mem, pht_pma + gc_b + 1U, &gc_pht1) == IVORY_OK);
    chk.pht1.raw = gc_pht1.raw;
    assert(chk.pht1.bits.modified == 1U);
    assert(chk.pht1.bits.ephemeral_reference == 0U);
    assert(mem.map_cache[gc_vpn & (IVORY_EMU_MAP_CACHE_SIZE - 1U)].ephemeral_ref == 0U);

    ivory_mem_destroy(&mem);
    printf("PASS: test_pht_rehash_map_cache_and_faults\n");
}

static void test_table13_memory_cycles(void) {
    IvoryMem mem;
    MerlinBoard board;
    IvoryCpu cpu;
    setup_env(&mem, &board, &cpu);

    /* Use Zone 1 (0x08000000..) mapped via Map Cache to RAM PPNs 0x10..0x1F so transport_trap works */
    uint32_t vma_base = 0x08001000U;
    uint32_t ppn_base = 0x0010U;
    uint32_t pma_base = ppn_base << 8;
    ivory_mem_load_map_entry(&mem, vma_base,
                             make_pht1_raw(ppn_base, false, false, false, true, 0U), false);

    /* Chain: +0(OneQForward->+1) -> +1(ElemFwd->+2) -> +2(HeaderFwd->+3) -> +3(EVCP->+4) -> +4(Fixnum 100, CDR_NORMAL) */
    assert(ivory_mem_raw_write_pma(&mem, pma_base + 0U, ivory_make_word(IVORY_CDR_NEXT, DTP_ONE_Q_FORWARD, vma_base + 1U)) == IVORY_OK);
    assert(ivory_mem_raw_write_pma(&mem, pma_base + 1U, ivory_make_word(IVORY_CDR_NIL, DTP_ELEMENT_FORWARD, vma_base + 2U)) == IVORY_OK);
    assert(ivory_mem_raw_write_pma(&mem, pma_base + 2U, ivory_make_word(IVORY_CDR_JUMP, DTP_HEADER_FORWARD, vma_base + 3U)) == IVORY_OK);
    assert(ivory_mem_raw_write_pma(&mem, pma_base + 3U, ivory_make_word(IVORY_CDR_NIL, DTP_EXTERNAL_VALUE_CELL_POINTER, vma_base + 4U)) == IVORY_OK);
    assert(ivory_mem_raw_write_pma(&mem, pma_base + 4U, ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 100U)) == IVORY_OK);

    IvoryWord out = { 0 };
    uint32_t resolved = 0U;

    /* 1. DATA_READ follows full chain */
    assert(ivory_mem_cycle_read(&cpu, vma_base + 0U, DTP_LOCATIVE, IVORY_MEM_DATA_READ, &out, &resolved) == IVORY_OK);
    assert(out.q.data_type == DTP_FIXNUM && out.q.pointer == 100U && resolved == vma_base + 4U);

    /* 2. DATA_WRITE follows full chain and PRESERVES CDR_NORMAL at +4 */
    IvoryWord new_val = ivory_make_word(IVORY_CDR_NEXT, DTP_CHARACTER, 'A');
    assert(ivory_mem_cycle_write(&cpu, vma_base + 0U, DTP_LOCATIVE, IVORY_MEM_DATA_WRITE, new_val, &resolved) == IVORY_OK);
    assert(resolved == vma_base + 4U);
    assert(mem.ram[pma_base + 4U].q.data_type == DTP_CHARACTER);
    assert(mem.ram[pma_base + 4U].q.pointer == 'A');
    assert(mem.ram[pma_base + 4U].q.cdr_code == IVORY_CDR_NORMAL);

    /* 3. BIND_READ stops at EVCP (+3), does NOT follow it */
    assert(ivory_mem_cycle_read(&cpu, vma_base + 0U, DTP_LOCATIVE, IVORY_MEM_BIND_READ, &out, &resolved) == IVORY_OK);
    assert(out.q.data_type == DTP_EXTERNAL_VALUE_CELL_POINTER && resolved == vma_base + 3U);

    /* 4. BIND_WRITE stops at EVCP (+3) and preserves its CDR_NIL */
    assert(ivory_mem_cycle_write(&cpu, vma_base + 0U, DTP_LOCATIVE, IVORY_MEM_BIND_WRITE,
                                 ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, 99U), &resolved) == IVORY_OK);
    assert(resolved == vma_base + 3U);
    assert(mem.ram[pma_base + 3U].q.data_type == DTP_FIXNUM && mem.ram[pma_base + 3U].q.pointer == 99U);
    assert(mem.ram[pma_base + 3U].q.cdr_code == IVORY_CDR_NIL);

    /* 5. CDR_READ follows EFWD/HFWD, stops at 1FWD (+0) */
    assert(ivory_mem_cycle_read(&cpu, vma_base + 0U, DTP_LOCATIVE, IVORY_MEM_CDR_READ, &out, &resolved) == IVORY_OK);
    assert(resolved == vma_base + 0U && out.q.cdr_code == IVORY_CDR_NEXT);
    /* Starting at +1 (EFWD -> +2 HFWD -> +3 CDR_NIL) */
    assert(ivory_mem_cycle_read(&cpu, vma_base + 1U, DTP_LOCATIVE, IVORY_MEM_CDR_READ, &out, &resolved) == IVORY_OK);
    assert(resolved == vma_base + 3U && out.q.cdr_code == IVORY_CDR_NIL);

    /* 6. Monitor forward: BIND_READ traps #o5112; BIND_READ_NO_MONITOR & BIND_WRITE_NO_MONITOR follow */
    assert(ivory_mem_raw_write_pma(&mem, pma_base + 10U, ivory_make_word(IVORY_CDR_NEXT, DTP_MONITOR_FORWARD, vma_base + 11U)) == IVORY_OK);
    assert(ivory_mem_raw_write_pma(&mem, pma_base + 11U, ivory_make_word(IVORY_CDR_JUMP, DTP_FIXNUM, 55U)) == IVORY_OK);
    reset_stubs();
    assert(ivory_mem_cycle_read(&cpu, vma_base + 10U, DTP_LOCATIVE, IVORY_MEM_BIND_READ, &out, NULL) == IVORY_TRAP_TAKEN);
    assert(g_trap_calls == 1U && g_last_trap == IVORY_TRAP_MONITOR);

    assert(ivory_mem_cycle_read(&cpu, vma_base + 10U, DTP_LOCATIVE, IVORY_MEM_BIND_READ_NO_MONITOR, &out, &resolved) == IVORY_OK);
    assert(resolved == vma_base + 11U && out.q.pointer == 55U);

    assert(ivory_mem_cycle_write(&cpu, vma_base + 10U, DTP_LOCATIVE, IVORY_MEM_BIND_WRITE_NO_MONITOR,
                                 ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 77U), &resolved) == IVORY_OK);
    assert(resolved == vma_base + 11U);
    assert(mem.ram[pma_base + 11U].q.pointer == 77U);
    assert(mem.ram[pma_base + 11U].q.cdr_code == IVORY_CDR_JUMP);

    /* 7. HEADER_READ & STRUCTURE_OFFSET */
    assert(ivory_mem_raw_write_pma(&mem, pma_base + 20U, ivory_make_word(IVORY_CDR_NEXT, DTP_HEADER_FORWARD, vma_base + 21U)) == IVORY_OK);
    assert(ivory_mem_raw_write_pma(&mem, pma_base + 21U, ivory_make_word(IVORY_CDR_NIL, DTP_HEADER_I, 0x123U)) == IVORY_OK);
    assert(ivory_mem_cycle_read(&cpu, vma_base + 20U, DTP_LOCATIVE, IVORY_MEM_HEADER_READ, &out, &resolved) == IVORY_OK);
    assert(resolved == vma_base + 21U && out.q.data_type == DTP_HEADER_I);

    reset_stubs();
    assert(ivory_mem_cycle_read(&cpu, vma_base + 11U, DTP_LOCATIVE, IVORY_MEM_HEADER_READ, &out, NULL) == IVORY_TRAP_TAKEN);
    assert(g_trap_calls == 1U && g_last_trap == IVORY_TRAP_ERROR);
    assert(g_last_microstate == IVORY_REV4_USTATE_MEMORY_DATA_ERROR && g_last_microstate == UINT32_C(0x0047));
    assert(g_last_fault_vma == vma_base + 11U);

    assert(ivory_mem_cycle_read(&cpu, vma_base + 20U, DTP_LOCATIVE, IVORY_MEM_STRUCTURE_OFFSET, &out, &resolved) == IVORY_OK);
    assert(resolved == vma_base + 21U && out.q.data_type == DTP_HEADER_I);

    /* 8. DTP_NULL traps on DATA_READ with MEMORY_DATA_ERROR (0x0047), allowed on DATA_WRITE / BIND_READ */
    assert(ivory_mem_raw_write_pma(&mem, pma_base + 30U, ivory_make_word(IVORY_CDR_NEXT, DTP_NULL, vma_base + 30U)) == IVORY_OK);
    reset_stubs();
    assert(ivory_mem_cycle_read(&cpu, vma_base + 30U, DTP_LOCATIVE, IVORY_MEM_DATA_READ, &out, NULL) == IVORY_TRAP_TAKEN);
    assert(g_trap_calls == 1U && g_last_trap == IVORY_TRAP_ERROR);
    assert(g_last_microstate == IVORY_REV4_USTATE_MEMORY_DATA_ERROR && g_last_microstate == UINT32_C(0x0047));
    assert(g_last_fault_vma == vma_base + 30U);
    assert(ivory_mem_cycle_read(&cpu, vma_base + 30U, DTP_LOCATIVE, IVORY_MEM_BIND_READ, &out, NULL) == IVORY_OK);
    assert(out.q.data_type == DTP_NULL);
    assert(ivory_mem_cycle_write(&cpu, vma_base + 30U, DTP_LOCATIVE, IVORY_MEM_DATA_WRITE,
                                 ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 1U), NULL) == IVORY_OK);

    /* 9. Header / GC_FORWARD traps push MEMORY_DATA_ERROR (0x0047); GC_FORWARD ok on RAW_READ */
    assert(ivory_mem_raw_write_pma(&mem, pma_base + 40U, ivory_make_word(IVORY_CDR_NEXT, DTP_GC_FORWARD, 0x20000000U)) == IVORY_OK);
    assert(ivory_mem_raw_write_pma(&mem, pma_base + 41U, ivory_make_word(IVORY_CDR_NEXT, DTP_HEADER_P, 0x456U)) == IVORY_OK);
    reset_stubs();
    assert(ivory_mem_cycle_read(&cpu, vma_base + 40U, DTP_LOCATIVE, IVORY_MEM_DATA_READ, &out, NULL) == IVORY_TRAP_TAKEN);
    assert(g_trap_calls == 1U && g_last_trap == IVORY_TRAP_ERROR);
    assert(g_last_microstate == IVORY_REV4_USTATE_MEMORY_DATA_ERROR && g_last_microstate == UINT32_C(0x0047));
    assert(g_last_fault_vma == vma_base + 40U);
    reset_stubs();
    assert(ivory_mem_cycle_read(&cpu, vma_base + 21U, DTP_LOCATIVE, IVORY_MEM_DATA_READ, &out, NULL) == IVORY_TRAP_TAKEN);
    assert(g_trap_calls == 1U && g_last_trap == IVORY_TRAP_ERROR);
    assert(g_last_microstate == IVORY_REV4_USTATE_MEMORY_DATA_ERROR && g_last_microstate == UINT32_C(0x0047));
    assert(g_last_fault_vma == vma_base + 21U);
    reset_stubs();
    assert(ivory_mem_cycle_read(&cpu, vma_base + 41U, DTP_LOCATIVE, IVORY_MEM_DATA_READ, &out, NULL) == IVORY_TRAP_TAKEN);
    assert(g_trap_calls == 1U && g_last_trap == IVORY_TRAP_ERROR);
    assert(g_last_microstate == IVORY_REV4_USTATE_MEMORY_DATA_ERROR && g_last_microstate == UINT32_C(0x0047));
    assert(g_last_fault_vma == vma_base + 41U);
    reset_stubs();
    assert(ivory_mem_cycle_write(&cpu, vma_base + 21U, DTP_LOCATIVE, IVORY_MEM_DATA_WRITE,
                                 ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 2U), NULL) == IVORY_TRAP_TAKEN);
    assert(g_trap_calls == 1U && g_last_trap == IVORY_TRAP_ERROR);
    assert(g_last_microstate == IVORY_REV4_USTATE_MEMORY_DATA_ERROR && g_last_microstate == UINT32_C(0x0047));
    assert(g_last_fault_vma == vma_base + 21U);
    reset_stubs();
    assert(ivory_mem_cycle_read(&cpu, vma_base + 40U, DTP_LOCATIVE, IVORY_MEM_SCAVENGE, &out, NULL) == IVORY_TRAP_TAKEN);
    assert(g_trap_calls == 1U && g_last_trap == IVORY_TRAP_ERROR);
    assert(g_last_microstate == IVORY_REV4_USTATE_MEMORY_DATA_ERROR);
    reset_stubs();
    assert(ivory_mem_cycle_read(&cpu, vma_base + 40U, DTP_LOCATIVE, IVORY_MEM_GC_COPY, &out, NULL) == IVORY_TRAP_TAKEN);
    assert(g_trap_calls == 1U && g_last_trap == IVORY_TRAP_ERROR);
    assert(g_last_microstate == IVORY_REV4_USTATE_MEMORY_DATA_ERROR);
    assert(ivory_mem_cycle_read(&cpu, vma_base + 40U, DTP_LOCATIVE, IVORY_MEM_RAW_READ, &out, NULL) == IVORY_OK);
    assert(out.q.data_type == DTP_GC_FORWARD);

    /* 10. Transport trap (#o5106) on oldspace zone and ephemeral half-level */
    cpu.zone_oldspace = (1U << 5); /* Zone 5 oldspace */
    cpu.ephemeral_oldspace = (1U << 3); /* Ephemeral level 3 upper half (bit 26=1) is oldspace */
    assert(ivory_mem_raw_write_pma(&mem, pma_base + 50U,
                                   ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, (5U << 27) | 0x10U)) == IVORY_OK);
    reset_stubs();
    assert(ivory_mem_cycle_read(&cpu, vma_base + 50U, DTP_LOCATIVE, IVORY_MEM_DATA_READ, &out, NULL) == IVORY_TRAP_TAKEN);
    assert(g_trap_calls == 1U && g_last_trap == IVORY_TRAP_TRANSPORT);

    /* Ephemeral level 3 upper half -> transport trap on SCAVENGE */
    uint32_t eph_old_addr = (1U << 26) | (3U << 21) | 0x20U;
    assert(ivory_mem_raw_write_pma(&mem, pma_base + 51U,
                                   ivory_make_word(IVORY_CDR_NEXT, DTP_SYMBOL, eph_old_addr)) == IVORY_OK);
    reset_stubs();
    assert(ivory_mem_cycle_read(&cpu, vma_base + 51U, DTP_LOCATIVE, IVORY_MEM_SCAVENGE, &out, NULL) == IVORY_TRAP_TAKEN);
    assert(g_trap_calls == 1U && g_last_trap == IVORY_TRAP_TRANSPORT);
    /* GC_COPY must NOT trigger transport trap */
    assert(ivory_mem_cycle_read(&cpu, vma_base + 51U, DTP_LOCATIVE, IVORY_MEM_GC_COPY, &out, NULL) == IVORY_OK);

    /* Ephemeral level 3 lower half -> newspace -> NO transport trap */
    uint32_t eph_new_addr = (0U << 26) | (3U << 21) | 0x20U;
    assert(ivory_mem_raw_write_pma(&mem, pma_base + 52U,
                                   ivory_make_word(IVORY_CDR_NEXT, DTP_SYMBOL, eph_new_addr)) == IVORY_OK);
    assert(ivory_mem_cycle_read(&cpu, vma_base + 52U, DTP_LOCATIVE, IVORY_MEM_DATA_READ, &out, NULL) == IVORY_OK);

    /* 11. RAW_TRANSLATE returns DTP_PHYSICAL_ADDRESS without reading MMIO */
    reset_stubs();
    assert(ivory_mem_cycle_read(&cpu, vma_base + 52U, DTP_LOCATIVE, IVORY_MEM_RAW_TRANSLATE, &out, NULL) == IVORY_OK);
    assert(out.q.data_type == DTP_PHYSICAL_ADDRESS && out.q.pointer == pma_base + 52U);

    /* 12. Indirection cycle limit -> #o5100 with MEMORY_DATA_ERROR */
    assert(ivory_mem_raw_write_pma(&mem, pma_base + 60U,
                                   ivory_make_word(IVORY_CDR_NEXT, DTP_ONE_Q_FORWARD, vma_base + 60U)) == IVORY_OK);
    reset_stubs();
    assert(ivory_mem_cycle_read(&cpu, vma_base + 60U, DTP_LOCATIVE, IVORY_MEM_DATA_READ, &out, NULL) == IVORY_TRAP_TAKEN);
    assert(g_trap_calls == 1U && g_last_trap == IVORY_TRAP_ERROR);
    assert(g_last_microstate == IVORY_REV4_USTATE_MEMORY_DATA_ERROR);

    ivory_mem_destroy(&mem);
    printf("PASS: test_table13_memory_cycles\n");
}

static void test_side_effect_free_peek(void) {
    IvoryMem mem;
    MerlinBoard board;
    IvoryCpu cpu;
    setup_env(&mem, &board, &cpu);

    IvoryWord out = { 0 };
    uint32_t pma = 0U;

    /* 1. Peek PMA across RAM, boot_comm, boot_prom, io_sram, vram */
    IvoryWord ram_w = ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 0x11223344U);
    IvoryWord sram_w = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x55667788U);
    IvoryWord vram_w = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xA5A5A5A5U);
    IvoryWord prom_w = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, 0xF8007162U);

    assert(ivory_mem_raw_write_pma(&mem, 0x00001234U, ram_w) == IVORY_OK);
    assert(ivory_mem_raw_write_pma(&mem, MERLIN_SCSI_IO_BUF_BASE_PMA + 2U, sram_w) == IVORY_OK);
    assert(ivory_mem_raw_write_pma(&mem, MERLIN_VRAM_BASE_PMA + 7U, vram_w) == IVORY_OK);
    mem.boot_prom[0x40] = prom_w;

    assert(ivory_mem_peek_pma(&mem, 0x00001234U, &out) && out.raw == ram_w.raw);
    assert(ivory_mem_peek_pma(&mem, IVORY_BOOT_COMM_AREA_PMA + 1U, &out) &&
           out.q.data_type == DTP_FIXNUM && out.q.pointer == 0x209U);
    assert(ivory_mem_peek_pma(&mem, IVORY_RESET_VECTOR_PMA, &out) && out.raw == prom_w.raw);
    assert(ivory_mem_peek_pma(&mem, MERLIN_SCSI_IO_BUF_BASE_PMA + 2U, &out) && out.raw == sram_w.raw);
    assert(ivory_mem_peek_pma(&mem, MERLIN_VRAM_BASE_PMA + 7U, &out) && out.raw == vram_w.raw);

    /* MMIO, Board 1, and out-of-range DRAM must return false with ZERO merlin_io_read calls or traps */
    reset_stubs();
    assert(!ivory_mem_peek_pma(&mem, MERLIN_NVRAM_BASE_PMA, &out));
    assert(!ivory_mem_peek_pma(&mem, MERLIN_LEDS_PMA, &out));
    assert(!ivory_mem_peek_pma(&mem, MERLIN_SCSI_CTRL_PMA, &out));
    assert(!ivory_mem_peek_pma(&mem, MERLIN_VIC068_BASE_PMA, &out));
    assert(!ivory_mem_peek_pma(&mem, MERLIN_IO_BOARD1_BASE_PMA, &out));
    assert(!ivory_mem_peek_pma(&mem, 0x00800000U, &out));
    assert(g_mmio_read_calls == 0U && g_trap_calls == 0U);

    /* 2. Zone 31 VMA peek (RAM, boot_comm, boot_prom) + stack-cache shadowing */
    assert(ivory_mem_peek_vma(&cpu, 0xF8001234U, &out, &pma));
    assert(out.raw == ram_w.raw && pma == 0x00001234U);
    assert(ivory_mem_peek_vma(&cpu, IVORY_BOOT_COMM_AREA_VMA + 1U, &out, &pma));
    assert(out.q.pointer == 0x209U && pma == IVORY_BOOT_COMM_AREA_PMA + 1U);
    assert(ivory_mem_peek_vma(&cpu, IVORY_VMA_EQUALS_PMA_BASE | IVORY_RESET_VECTOR_PMA, &out, &pma));
    assert(out.raw == prom_w.raw && pma == IVORY_RESET_VECTOR_PMA);

    cpu.stack_cache_lower_bound = 0xF8000000U;
    cpu.sp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, 0xF8000020U);
    mem.ram[0x00000010U].raw = 0U; /* stale RAM */
    cpu.stack_cache[0x10U] = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 0xFEEDU);
    assert(ivory_mem_peek_vma(&cpu, 0xF8000010U, &out, &pma));
    assert(out.q.pointer == 0xFEEDU && out.q.cdr_code == IVORY_CDR_NIL && pma == 0x00000010U);

    /* 3. Map-cache VMA peek */
    uint32_t mc_vma = 0x10003022U;
    uint32_t mc_ppn = 0x0015U;
    uint32_t mc_pma = (mc_ppn << 8) | 0x22U;
    IvoryWord mc_w = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x13579U);
    assert(ivory_mem_raw_write_pma(&mem, mc_pma, mc_w) == IVORY_OK);
    ivory_mem_load_map_entry(&mem, mc_vma, make_pht1_raw(mc_ppn, false, false, false, false, 0U), false);
    assert(ivory_mem_peek_vma(&cpu, mc_vma, &out, &pma));
    assert(out.raw == mc_w.raw && pma == mc_pma);

    /* 4. PHT rehash VMA peek MUST NOT mutate map_cache, PHT0.age, COUNT_MAP_RELOADS, or trap */
    uint32_t pht_pma = 0x00060000U;
    uint32_t num_buckets = 16U;
    init_test_pht(&cpu, pht_pma, num_buckets);
    uint32_t bucket_mask = (num_buckets - 1U) << 3;

    uint32_t pht_vma = 0x14004567U;
    uint32_t pht_vpn = pht_vma >> 8;
    uint32_t pht_ppn = 0x0018U;
    uint32_t target_pma = (pht_ppn << 8) | 0x67U;
    uint32_t b0 = ivory_pht_hash(pht_vma) & bucket_mask;
    uint32_t b1 = (ivory_pht_rehash_next(pht_vpn) << 3) & bucket_mask;
    for (uint32_t s = 0U; s < 4U; s++) {
        write_pht_slot(&mem, pht_pma, b0, s, pht_vpn + 50U + s, 3U, false, false, 0x30U + s, false, false, false, 0U);
    }
    write_pht_slot(&mem, pht_pma, b1, 1U, pht_vpn, 7U, false, true, pht_ppn, false, false, false, 0U);
    IvoryWord pht_w = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xCAFEBABEU);
    assert(ivory_mem_raw_write_pma(&mem, target_pma, pht_w) == IVORY_OK);

    uint32_t mc_idx = pht_vpn & (IVORY_EMU_MAP_CACHE_SIZE - 1U);
    assert(!mem.map_cache[mc_idx].valid);
    reset_stubs();
    assert(ivory_mem_peek_vma(&cpu, pht_vma, &out, &pma));
    assert(out.raw == pht_w.raw && pma == target_pma);
    /* Verify zero side effects */
    assert(!mem.map_cache[mc_idx].valid);
    assert(cpu.scratchpad[IVORY_REG_COUNT_MAP_RELOADS - 01000].q.pointer == 0U);
    IvoryWord pht0_chk;
    assert(ivory_mem_raw_read_pma(&mem, pht_pma + b1 + 2U, &pht0_chk) == IVORY_OK);
    IvoryPhtEntry chk_e;
    chk_e.pht0.raw = pht0_chk.raw;
    assert(chk_e.pht0.bits.age == 7U);
    assert(g_trap_calls == 0U);

    /* Unmapped VMA and fault-request page return false cleanly without trapping */
    uint32_t fault_vma = 0x24001000U;
    uint32_t fb = ivory_pht_hash(fault_vma) & bucket_mask;
    write_pht_slot(&mem, pht_pma, fb, 0U, fault_vma >> 8, 0U, true, true, 0x40U, false, false, false, 0U);
    assert(!ivory_mem_peek_vma(&cpu, 0x28000000U, &out, &pma));
    assert(!ivory_mem_peek_vma(&cpu, fault_vma, &out, &pma));
    assert(g_trap_calls == 0U);

    ivory_mem_destroy(&mem);
    printf("PASS: test_side_effect_free_peek\n");
}

static bool bitmap_is_set(const uint64_t *bm, uint32_t words, uint32_t page) {
    uint32_t wi = page >> 6;
    assert(wi < words);
    return (bm[wi] & (UINT64_C(1) << (page & 63U))) != 0U;
}

static void test_dirty_bitmaps_and_watchpoints(void) {
    IvoryMem mem;
    MerlinBoard board;
    IvoryCpu cpu;
    setup_env(&mem, &board, &cpu);

    /* Verify board->io_sram bound and dirty bitmaps allocated & zeroed */
    assert(board.io_sram == mem.io_sram);
    assert(mem.ram_dirty_bitmap != NULL && mem.ram_dirty_words == ((mem.ram_words / IVORY_SNAP_PAGE_WORDS) + 63U) / 64U);
    assert(mem.vram_dirty_bitmap != NULL && mem.vram_dirty_words == ((mem.vram_words / IVORY_SNAP_PAGE_WORDS) + 63U) / 64U);
    assert(!bitmap_is_set(mem.ram_dirty_bitmap, mem.ram_dirty_words, 0U));
    assert(!bitmap_is_set(mem.vram_dirty_bitmap, mem.vram_dirty_words, 0U));

    /* RAM write sets exact 256-word page bit */
    IvoryWord w1 = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x1111U);
    IvoryWord w2 = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 0x2222U);
    assert(ivory_mem_raw_write_pma(&mem, 0x00000305U, w1) == IVORY_OK); /* page 3 */
    assert(bitmap_is_set(mem.ram_dirty_bitmap, mem.ram_dirty_words, 3U));
    assert(!bitmap_is_set(mem.ram_dirty_bitmap, mem.ram_dirty_words, 2U));
    assert(!bitmap_is_set(mem.ram_dirty_bitmap, mem.ram_dirty_words, 4U));

    /* VRAM write sets exact 256-word VRAM page bit */
    assert(ivory_mem_raw_write_pma(&mem, MERLIN_VRAM_BASE_PMA + 0x0510U, w1) == IVORY_OK); /* VRAM page 5 */
    assert(bitmap_is_set(mem.vram_dirty_bitmap, mem.vram_dirty_words, 5U));
    assert(!bitmap_is_set(mem.vram_dirty_bitmap, mem.vram_dirty_words, 4U));

    /* ivory_mem_mark_ram_dirty spans multiple pages */
    ivory_mem_clear_dirty_bitmaps(&mem);
    assert(!bitmap_is_set(mem.ram_dirty_bitmap, mem.ram_dirty_words, 3U));
    assert(!bitmap_is_set(mem.vram_dirty_bitmap, mem.vram_dirty_words, 5U));
    ivory_mem_mark_ram_dirty(&mem, 0x000001F0U, 0x00000220U); /* pages 1, 2, 3, 4 (0x1F0..0x40F) */
    assert(!bitmap_is_set(mem.ram_dirty_bitmap, mem.ram_dirty_words, 0U));
    assert(bitmap_is_set(mem.ram_dirty_bitmap, mem.ram_dirty_words, 1U));
    assert(bitmap_is_set(mem.ram_dirty_bitmap, mem.ram_dirty_words, 2U));
    assert(bitmap_is_set(mem.ram_dirty_bitmap, mem.ram_dirty_words, 3U));
    assert(bitmap_is_set(mem.ram_dirty_bitmap, mem.ram_dirty_words, 4U));
    assert(!bitmap_is_set(mem.ram_dirty_bitmap, mem.ram_dirty_words, 5U));

    /* PMA watchpoint add/hit/clear */
    uint32_t wp_pma_idx = 99U;
    assert(ivory_mem_watch_add(&mem, false, 0x00000305U, &wp_pma_idx));
    assert(wp_pma_idx == 0U && mem.num_watchpoints == 1U && !mem.watch_hit);
    assert(ivory_mem_raw_write_pma(&mem, 0x00000305U, w2) == IVORY_OK);
    assert(mem.watch_hit);
    assert(mem.watch_hit_idx == 0U);
    assert(mem.watch_hit_pma == 0x00000305U);
    assert(mem.watch_hit_vma == UINT32_C(0xFFFFFFFF));
    assert(mem.watch_hit_old.raw == w1.raw);
    assert(mem.watch_hit_new.raw == w2.raw);

    /* Watchpoint hit cleared explicitly; reset preserves active watchpoints & clears dirty bitmaps/hit */
    ivory_mem_watch_clear_hit(&mem);
    assert(!mem.watch_hit);
    assert(ivory_mem_raw_write_pma(&mem, 0x00000305U, w1) == IVORY_OK);
    assert(mem.watch_hit);
    ivory_mem_reset(&mem);
    assert(!mem.watch_hit);
    assert(mem.num_watchpoints == 1U && mem.watchpoints[0].active);
    assert(!bitmap_is_set(mem.ram_dirty_bitmap, mem.ram_dirty_words, 3U));

    /* VMA watchpoint through forwarding pointer (resolved effective VMA + preserved CDR code) */
    uint32_t vma_src = 0xF8001000U;
    uint32_t vma_dst = 0xF8001004U;
    IvoryWord old_dst = ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 0xAAAAU);
    assert(ivory_mem_raw_write_pma(&mem, 0x00001000U,
                                   ivory_make_word(IVORY_CDR_NEXT, DTP_ONE_Q_FORWARD, vma_dst)) == IVORY_OK);
    assert(ivory_mem_raw_write_pma(&mem, 0x00001004U, old_dst) == IVORY_OK);

    uint32_t wp_vma_idx = 99U;
    assert(ivory_mem_watch_add(&mem, true, vma_dst, &wp_vma_idx));
    assert(wp_vma_idx == 1U && mem.num_watchpoints == 2U);

    IvoryWord req_new = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xBBBBU);
    uint32_t resolved = 0U;
    assert(ivory_mem_cycle_write(&cpu, vma_src, DTP_LOCATIVE, IVORY_MEM_DATA_WRITE,
                                 req_new, &resolved) == IVORY_OK);
    assert(resolved == vma_dst);
    assert(mem.watch_hit);
    assert(mem.watch_hit_idx == 1U);
    assert(mem.watch_hit_vma == vma_dst);
    assert(mem.watch_hit_pma == 0x00001004U);
    assert(mem.watch_hit_old.raw == old_dst.raw);
    assert(mem.watch_hit_new.q.data_type == DTP_FIXNUM &&
           mem.watch_hit_new.q.pointer == 0xBBBBU &&
           mem.watch_hit_new.q.cdr_code == IVORY_CDR_NORMAL);

    /* Max watchpoints (4) and clear single / clear all (-1) */
    uint32_t idx2 = 0U, idx3 = 0U;
    assert(ivory_mem_watch_add(&mem, false, 0x00002000U, &idx2));
    assert(ivory_mem_watch_add(&mem, true, 0xF8002004U, &idx3));
    assert(mem.num_watchpoints == 4U);
    assert(!ivory_mem_watch_add(&mem, false, 0x00003000U, NULL)); /* full */
    assert(ivory_mem_watch_clear(&mem, (int)wp_vma_idx));
    assert(mem.num_watchpoints == 3U && !mem.watch_hit);
    assert(ivory_mem_watch_clear(&mem, -1));
    assert(mem.num_watchpoints == 0U);

    ivory_mem_destroy(&mem);
    assert(board.io_sram == NULL);
    printf("PASS: test_dirty_bitmaps_and_watchpoints\n");
}

static void test_fast_paths_epoch_and_icache(void) {
    IvoryMem mem;
    MerlinBoard board;
    IvoryCpu cpu;
    setup_env(&mem, &board, &cpu);

    /* 1. map_epoch bumps on init, reset, invalidate, load, watch_add, watch_clear */
    uint32_t ep = mem.map_epoch;
    assert(ep >= 1U);

    ivory_mem_reset(&mem);
    assert(mem.map_epoch > ep);
    ep = mem.map_epoch;

    ivory_mem_invalidate_map_cache(&mem);
    assert(mem.map_epoch > ep);
    ep = mem.map_epoch;

    uint32_t vma = 0x12004500U;
    uint32_t ppn = 0x0024U;
    uint32_t pma_base = ppn << IVORY_PAGE_OFFSET_BITS;
    uint32_t mc_idx = (vma >> IVORY_PAGE_OFFSET_BITS) & (IVORY_EMU_MAP_CACHE_SIZE - 1U);

    ivory_mem_load_map_entry(&mem, vma, make_pht1_raw(ppn, true, false, false, false, 0x02U), false);
    assert(mem.map_epoch > ep);
    ep = mem.map_epoch;
    assert(mem.map_cache[mc_idx].valid);
    assert(mem.map_cache[mc_idx].host_page == &mem.ram[pma_base]);

    /* cache_inhibit must set host_page == NULL */
    ivory_mem_load_map_entry(&mem, vma, make_pht1_raw(ppn, true, false, true, false, 0x02U), false);
    assert(mem.map_epoch > ep);
    ep = mem.map_epoch;
    assert(mem.map_cache[mc_idx].valid);
    assert(mem.map_cache[mc_idx].host_page == NULL);

    /* invalidate_map_entry clears valid & host_page and bumps map_epoch */
    ivory_mem_load_map_entry(&mem, vma, make_pht1_raw(ppn, true, false, false, false, 0x02U), false);
    assert(mem.map_cache[mc_idx].host_page == &mem.ram[pma_base]);
    ep = mem.map_epoch;
    ivory_mem_invalidate_map_entry(&mem, vma);
    assert(mem.map_epoch > ep);
    assert(!mem.map_cache[mc_idx].valid);
    assert(mem.map_cache[mc_idx].host_page == NULL);

    ep = mem.map_epoch;
    uint32_t wp_idx = 0U;
    assert(ivory_mem_watch_add(&mem, false, 0x00001000U, &wp_idx));
    assert(mem.map_epoch > ep);
    ep = mem.map_epoch;
    assert(ivory_mem_watch_clear(&mem, (int)wp_idx));
    assert(mem.map_epoch > ep);

    /* 2. host_page fast-path read/write + ram_dirty_bitmap + write_protect + ephemeral_ref */
    uint32_t pht_pma = 0x00070000U;
    uint32_t num_buckets = 16U;
    init_test_pht(&cpu, pht_pma, num_buckets);
    uint32_t bucket_mask = (num_buckets - 1U) << 3;
    uint32_t vpn = vma >> IVORY_PAGE_OFFSET_BITS;
    uint32_t b0 = ivory_pht_hash(vma) & bucket_mask;
    write_pht_slot(&mem, pht_pma, b0, 0U, vpn, 0U, false, true, ppn, true, false, false, 0x01U);

    ivory_mem_load_map_entry(&mem, vma, make_pht1_raw(ppn, true, false, false, false, 0x01U), false);
    assert(mem.map_cache[mc_idx].host_page == &mem.ram[pma_base]);

    /* Fast-path Zone 31 RAM write sets dirty bit, read returns exact word */
    ivory_mem_clear_dirty_bitmaps(&mem);
    IvoryWord z31_w = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 0x12345U);
    assert(ivory_mem_cycle_write(&cpu, 0xF8000605U, DTP_LOCATIVE, IVORY_MEM_RAW_READ, z31_w, NULL) == IVORY_OK);
    assert(bitmap_is_set(mem.ram_dirty_bitmap, mem.ram_dirty_words, 6U));
    IvoryWord out = { 0 };
    assert(ivory_mem_cycle_read(&cpu, 0xF8000605U, DTP_LOCATIVE, IVORY_MEM_DATA_READ, &out, NULL) == IVORY_OK);
    assert(out.raw == z31_w.raw);

    /* Fast-path mapped RAM write (modified=1, non-ephemeral fixnum) updates RAM + dirty bit */
    ivory_mem_clear_dirty_bitmaps(&mem);
    IvoryWord m_w = ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 0x77777U);
    assert(ivory_mem_cycle_write(&cpu, vma + 0x12U, DTP_LOCATIVE, IVORY_MEM_RAW_READ, m_w, NULL) == IVORY_OK);
    assert(mem.ram[pma_base + 0x12U].raw == m_w.raw);
    assert(bitmap_is_set(mem.ram_dirty_bitmap, mem.ram_dirty_words, ppn));
    assert(ivory_mem_cycle_read(&cpu, vma + 0x12U, DTP_LOCATIVE, IVORY_MEM_DATA_READ, &out, NULL) == IVORY_OK);
    assert(out.raw == m_w.raw);

    /* Writing an ephemeral pointer in group 2 (bit 0x04 not in ephemeral_ref 0x01) must sync PHT1 */
    IvoryWord eph_g2 = ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, (2U << 24) | 0x40U);
    assert(ivory_mem_cycle_write(&cpu, vma + 0x13U, DTP_LOCATIVE, IVORY_MEM_DATA_WRITE, eph_g2, NULL) == IVORY_OK);
    assert((mem.map_cache[mc_idx].ephemeral_ref & 0x04U) != 0U);
    IvoryWord pht1_after = { 0 };
    assert(ivory_mem_raw_read_pma(&mem, pht_pma + b0 + 1U, &pht1_after) == IVORY_OK);
    assert((pht1_after.raw & 0x04U) != 0U);

    /* Write-protected page with host_page != NULL must still trap IVORY_TRAP_PAGE_WRITE_FAULT */
    ivory_mem_load_map_entry(&mem, vma, make_pht1_raw(ppn, true, true, false, false, 0x0FU), false);
    assert(mem.map_cache[mc_idx].host_page == &mem.ram[pma_base]);
    reset_stubs();
    assert(ivory_mem_cycle_write(&cpu, vma + 0x12U, DTP_LOCATIVE, IVORY_MEM_DATA_WRITE,
                                 ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 1U), NULL) == IVORY_TRAP_TAKEN);
    assert(g_trap_calls == 1U && g_last_trap == IVORY_TRAP_PAGE_WRITE_FAULT);

    /* 3. VRAM write bumps board->vram_write_count and sets atomic vram_dirty */
    board.vram_write_count = 0U;
    board.console.vram_dirty = false;
    assert(ivory_mem_raw_write_pma(&mem, MERLIN_VRAM_BASE_PMA + 10U, z31_w) == IVORY_OK);
    assert(board.vram_write_count == 1U);
    assert(__atomic_load_n(&board.console.vram_dirty, __ATOMIC_ACQUIRE) == true);

    /* 4. ivory_mem_resolve_icache_page across Zone 31 RAM, Boot PROM, mapped page, stack shadow, invalidation */
    uint64_t ic_ep = 0U;
    uint32_t ic_ppn = 0U;
    const IvoryWord *pg = ivory_mem_resolve_icache_page(&cpu, 0xF8000605U, &ic_ep, &ic_ppn);
    assert(pg == &mem.ram[0x00000600U] && ic_ep == mem.code_map_epoch && ic_ppn == 0x06U);

    /* Boot PROM page 0 overlaps boot_comm[0..63] -> must return NULL; page 1+ caches directly */
    assert(ivory_mem_resolve_icache_page(&cpu, IVORY_BOOT_COMM_AREA_VMA, &ic_ep, &ic_ppn) == NULL);
    assert(ivory_mem_resolve_icache_page(&cpu, IVORY_VMA_EQUALS_PMA_BASE | IVORY_RESET_VECTOR_PMA, &ic_ep, &ic_ppn) == NULL);
    pg = ivory_mem_resolve_icache_page(&cpu, IVORY_VMA_EQUALS_PMA_BASE | (IVORY_BOOT_PROM_BASE_PMA + 0x105U), &ic_ep, &ic_ppn);
    assert(pg == &mem.boot_prom[0x100U] && ic_ep == mem.code_map_epoch &&
           ic_ppn == (IVORY_DCACHE_PROM_SENTINEL | 1U));

    /* Mapped RAM page (Split I/D: resolves into dcache->ic_map_cache) */
    pg = ivory_mem_resolve_icache_page(&cpu, vma + 0x12U, &ic_ep, &ic_ppn);
    assert(pg == &mem.ram[pma_base] && ic_ep == mem.code_map_epoch && ic_ppn == ppn);
    {
        uint32_t ic_set = (vma >> IVORY_PAGE_OFFSET_BITS) & (IVORY_IC_MAP_SETS - 1U);
        bool found_ic = false;
        for (uint32_t w = 0U; w < IVORY_IC_MAP_WAYS; w++) {
            if (mem.dcache->ic_map_cache[ic_set][w].host_page == &mem.ram[pma_base] &&
                mem.dcache->ic_map_cache[ic_set][w].vpn == (vma >> IVORY_PAGE_OFFSET_BITS)) {
                found_ic = true;
            }
        }
        assert(found_ic);
    }

    /* After invalidating a cached code map entry, code_map_epoch advances;
     * since vma is still resident in PHT, resolve_icache_page reloads it cleanly! */
    ivory_mem_invalidate_map_entry(&mem, vma);
    assert(mem.code_map_epoch != ic_ep);
    uint64_t ic_ep2 = 0U;
    pg = ivory_mem_resolve_icache_page(&cpu, vma + 0x12U, &ic_ep2, &ic_ppn);
    assert(pg == &mem.ram[pma_base] && ic_ep2 == mem.code_map_epoch);
    /* Unmapped VMA (not in map_cache or PHT) returns NULL without trapping */
    reset_stubs();
    assert(ivory_mem_resolve_icache_page(&cpu, 0x14099900U, &ic_ep, &ic_ppn) == NULL);
    assert(g_trap_calls == 0U);

    /* Stack-cache shadowed VMA (and page overlapping stack cache) returns NULL */
    cpu.stack_cache_lower_bound = 0xF8000600U;
    cpu.sp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, 0xF8000620U);
    assert(ivory_mem_resolve_icache_page(&cpu, 0xF8000605U, &ic_ep, &ic_ppn) == NULL);
    assert(ivory_mem_resolve_icache_page(&cpu, 0xF80006F0U, &ic_ep, &ic_ppn) == NULL);
    /* Non-overlapping page still resolves */
    assert(ivory_mem_resolve_icache_page(&cpu, 0xF8000705U, &ic_ep, &ic_ppn) == &mem.ram[0x00000700U]);

    /* Active watchpoint disables icache page resolution */
    assert(ivory_mem_watch_add(&mem, true, 0xF8000705U, NULL));
    assert(ivory_mem_resolve_icache_page(&cpu, 0xF8000705U, &ic_ep, &ic_ppn) == NULL);
    assert(ivory_mem_watch_clear(&mem, -1));
    assert(ivory_mem_resolve_icache_page(&cpu, 0xF8000705U, &ic_ep, &ic_ppn) == &mem.ram[0x00000700U]);

    ivory_mem_destroy(&mem);
    printf("PASS: test_fast_paths_epoch_and_icache\n");
}

static uint32_t ref_pht_hash_scalar(uint32_t vma) {
    #define VBIT(n) (((vma) >> (n)) & 1U)
    uint32_t h = 0U;
    h |= (VBIT(12) ^ VBIT(27)) << 3;
    h |= (VBIT(11) ^ VBIT(28)) << 4;
    h |= (VBIT(10) ^ VBIT(29)) << 5;
    h |= (VBIT(9)  ^ VBIT(30)) << 6;
    h |= (VBIT(8)  ^ VBIT(31)) << 7;
    h |= (VBIT(13) ^ VBIT(20)) << 8;
    h |= (VBIT(14) ^ VBIT(22)) << 9;
    h |= (VBIT(15) ^ VBIT(21)) << 10;
    h |= (VBIT(16) ^ VBIT(26)) << 11;
    h |= (VBIT(17) ^ VBIT(25)) << 12;
    h |= (VBIT(18) ^ VBIT(24)) << 13;
    h |= (VBIT(19) ^ VBIT(23)) << 14;
    h |= (VBIT(12) ^ VBIT(16)) << 15;
    h |= (VBIT(11) ^ VBIT(17)) << 16;
    h |= (VBIT(10) ^ VBIT(18)) << 17;
    h |= (VBIT(9)  ^ VBIT(19)) << 18;
    h |= (VBIT(8)  ^ VBIT(20)) << 19;
    h |= (VBIT(13) ^ VBIT(25)) << 20;
    h |= (VBIT(14) ^ VBIT(26)) << 21;
    h |= (VBIT(15) ^ VBIT(27)) << 22;
    h |= (VBIT(21) ^ VBIT(31)) << 23;
    h |= (VBIT(22) ^ VBIT(30)) << 24;
    h |= (VBIT(23) ^ VBIT(29)) << 25;
    #undef VBIT
    return h;
}

static void test_pht_hash_dcache_coherence_and_fast_data_read(void) {
    /* 1. Grouped bit-run ivory_pht_hash() vs bit-by-bit reference */
    assert(ivory_pht_hash(0U) == ref_pht_hash_scalar(0U));
    for (uint32_t b = 0U; b < 32U; b++) {
        uint32_t v = UINT32_C(1) << b;
        assert(ivory_pht_hash(v) == ref_pht_hash_scalar(v));
    }
    uint64_t rng = UINT64_C(0x9E3779B97F4A7C15);
    for (uint32_t i = 0U; i < 100000U; i++) {
        rng ^= rng >> 12;
        rng ^= rng << 25;
        rng ^= rng >> 27;
        uint32_t vma = (uint32_t)((rng * UINT64_C(0x2545F4914F6CDD1D)) >> 32);
        assert(ivory_pht_hash(vma) == ref_pht_hash_scalar(vma));
    }

    /* 2. IvoryDcache 4-way write coherence (including IVORY_DCACHE_TT_FLAG) with zero false positives */
    IvoryMem mem;
    MerlinBoard board;
    IvoryCpu cpu;
    setup_env(&mem, &board, &cpu);
    assert(mem.dcache != NULL);

    uint32_t ppn_a = 0x00000005U;
    uint32_t ppn_b = 0x00000204U; /* (0x204 ^ 1) & 511 == 5 -> same set as ppn_a! */
    uint32_t ppn_c = 0x00000006U; /* different set */
    uint32_t set_ab = ivory_dcache_set_idx(ppn_a);
    uint32_t set_c = ivory_dcache_set_idx(ppn_c);
    assert(ivory_dcache_set_idx(ppn_b) == set_ab);
    assert(ivory_dcache_set_idx(ppn_b | IVORY_DCACHE_TT_FLAG) == set_ab);
    assert(set_c != set_ab);

    mem.dcache->ppn_tags[set_ab][0] = ppn_a;
    mem.dcache->ppn_tags[set_ab][1] = ppn_b | IVORY_DCACHE_TT_FLAG;
    mem.dcache->ppn_tags[set_ab][2] = IVORY_DCACHE_EMPTY_PPN;
    mem.dcache->ppn_tags[set_ab][3] = IVORY_DCACHE_EMPTY_PPN;
    mem.dcache->ppn_tags[set_c][0]  = ppn_c;
    mem.dcache->ppn_tags[set_c][1]  = IVORY_DCACHE_EMPTY_PPN;
    mem.dcache->ppn_tags[set_c][2]  = IVORY_DCACHE_EMPTY_PPN;
    mem.dcache->ppn_tags[set_c][3]  = IVORY_DCACHE_EMPTY_PPN;

    /* Writing an unrelated PPN in the same set must NOT invalidate ppn_a/ppn_b or bump inval_epoch */
    uint32_t ppn_other_same_set = 0x00000407U; /* (0x407 ^ 2) & 511 == 5 */
    assert(ivory_dcache_set_idx(ppn_other_same_set) == set_ab);
    uint64_t inv_ep0 = mem.dcache->inval_epoch;
    ivory_mem_note_ram_write_pma(&mem, ppn_other_same_set << IVORY_PAGE_OFFSET_BITS);
    assert(mem.dcache->inval_epoch == inv_ep0);
    assert(mem.dcache->ppn_tags[set_ab][0] == ppn_a);
    assert(mem.dcache->ppn_tags[set_ab][1] == (ppn_b | IVORY_DCACHE_TT_FLAG));
    assert(mem.dcache->ppn_tags[set_c][0] == ppn_c);

    /* Writing ppn_a via Zone 31 fast path invalidates way0 ONLY and bumps inval_epoch */
    assert(ivory_mem_cycle_write(&cpu, 0xF8000000U | (ppn_a << 8) | 0x10U, DTP_LOCATIVE,
                                 IVORY_MEM_RAW_READ,
                                 ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 42U), NULL) == IVORY_OK);
    assert(mem.dcache->inval_epoch == inv_ep0 + 1U);
    assert(mem.dcache->ppn_tags[set_ab][0] == IVORY_DCACHE_EMPTY_PPN);
    assert(mem.dcache->ppn_tags[set_ab][1] == (ppn_b | IVORY_DCACHE_TT_FLAG));
    assert(mem.dcache->ppn_tags[set_c][0] == ppn_c);

    /* Writing ppn_b via ivory_mem_raw_write_pma invalidates way1 (despite TT_FLAG!) */
    assert(ivory_mem_raw_write_pma(&mem, (ppn_b << 8) | 0x20U,
                                   ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 99U)) == IVORY_OK);
    assert(mem.dcache->inval_epoch == inv_ep0 + 2U);
    assert(mem.dcache->ppn_tags[set_ab][1] == IVORY_DCACHE_EMPTY_PPN);
    assert(mem.dcache->ppn_tags[set_c][0] == ppn_c);

    /* ivory_mem_mark_ram_dirty invalidates ppn_c too */
    ivory_mem_mark_ram_dirty(&mem, ppn_c << 8, 16U);
    assert(mem.dcache->ppn_tags[set_c][0] == IVORY_DCACHE_EMPTY_PPN);

    /* 3. ivory_mem_invalidate_map_cache and ivory_mem_reset flush all ppn_tags entries */
    mem.dcache->ppn_tags[set_ab][0] = ppn_a;
    mem.dcache->ppn_tags[set_ab][3] = ppn_b;
    ivory_mem_invalidate_map_cache(&mem);
    for (uint32_t s = 0U; s < IVORY_DCACHE_SETS; s++) {
        for (uint32_t w = 0U; w < IVORY_DCACHE_WAYS; w++) {
            assert(mem.dcache->ppn_tags[s][w] == IVORY_DCACHE_EMPTY_PPN);
        }
    }
    mem.dcache->ppn_tags[set_c][2] = ppn_c;
    ivory_mem_reset(&mem);
    for (uint32_t s = 0U; s < IVORY_DCACHE_SETS; s++) {
        for (uint32_t w = 0U; w < IVORY_DCACHE_WAYS; w++) {
            assert(mem.dcache->ppn_tags[s][w] == IVORY_DCACHE_EMPTY_PPN);
        }
    }

    /* 4. ivory_fast_data_read() parity with ivory_mem_cycle_read(IVORY_MEM_DATA_READ) */
    IvoryWord z31_val = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 0x13579U);
    assert(ivory_mem_raw_write_pma(&mem, 0x00001000U, z31_val) == IVORY_OK);
    IvoryWord fast_out = { 0 }, slow_out = { 0 };
    cpu.memory_data.raw = 0U;
    assert(ivory_fast_data_read(&cpu, 0xF8001000U, DTP_LOCATIVE, &fast_out) == IVORY_OK);
    assert(fast_out.raw == z31_val.raw && cpu.memory_data.raw == z31_val.raw);
    assert(ivory_mem_cycle_read(&cpu, 0xF8001000U, DTP_LOCATIVE, IVORY_MEM_DATA_READ, &slow_out, NULL) == IVORY_OK);
    assert(fast_out.raw == slow_out.raw);

    /* Forwarding pointer falls back seamlessly */
    assert(ivory_mem_raw_write_pma(&mem, 0x00001001U,
                                   ivory_make_word(IVORY_CDR_NEXT, DTP_ONE_Q_FORWARD, 0xF8001000U)) == IVORY_OK);
    assert(ivory_fast_data_read(&cpu, 0xF8001001U, DTP_LOCATIVE, &fast_out) == IVORY_OK);
    assert(fast_out.raw == z31_val.raw);

    /* DTP_NULL & DTP_GC_FORWARD trap identically */
    assert(ivory_mem_raw_write_pma(&mem, 0x00001002U,
                                   ivory_make_word(IVORY_CDR_NEXT, DTP_NULL, 0U)) == IVORY_OK);
    assert(ivory_mem_raw_write_pma(&mem, 0x00001003U,
                                   ivory_make_word(IVORY_CDR_NEXT, DTP_GC_FORWARD, 0x10U)) == IVORY_OK);
    reset_stubs();
    assert(ivory_fast_data_read(&cpu, 0xF8001002U, DTP_LOCATIVE, &fast_out) == IVORY_TRAP_TAKEN);
    assert(g_trap_calls == 1U && g_last_trap == IVORY_TRAP_ERROR &&
           g_last_microstate == IVORY_REV4_USTATE_MEMORY_DATA_ERROR);
    reset_stubs();
    assert(ivory_fast_data_read(&cpu, 0xF8001003U, DTP_LOCATIVE, &fast_out) == IVORY_TRAP_TAKEN);
    assert(g_trap_calls == 1U && g_last_trap == IVORY_TRAP_ERROR &&
           g_last_microstate == IVORY_REV4_USTATE_MEMORY_DATA_ERROR);

    /* Mapped RAM read + transport_trap check on oldspace vs newspace pointer */
    uint32_t m_vma = 0x18002000U;
    uint32_t m_ppn = 0x0030U;
    uint32_t m_pma = m_ppn << IVORY_PAGE_OFFSET_BITS;
    ivory_mem_load_map_entry(&mem, m_vma, make_pht1_raw(m_ppn, true, false, false, true, 0U), false);
    cpu.zone_oldspace = (1U << 6); /* Zone 6 oldspace */

    IvoryWord new_ptr = ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, (4U << 27) | 0x20U);
    IvoryWord old_ptr = ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, (6U << 27) | 0x20U);
    assert(ivory_mem_raw_write_pma(&mem, m_pma + 0U, new_ptr) == IVORY_OK);
    assert(ivory_mem_raw_write_pma(&mem, m_pma + 1U, old_ptr) == IVORY_OK);

    reset_stubs();
    assert(ivory_fast_data_read(&cpu, m_vma + 0U, DTP_LOCATIVE, &fast_out) == IVORY_OK);
    assert(fast_out.raw == new_ptr.raw && cpu.memory_data.raw == new_ptr.raw && g_trap_calls == 0U);

    reset_stubs();
    assert(ivory_fast_data_read(&cpu, m_vma + 1U, DTP_LOCATIVE, &fast_out) == IVORY_TRAP_TAKEN);
    assert(g_trap_calls == 1U && g_last_trap == IVORY_TRAP_TRANSPORT &&
           cpu.memory_data.raw == old_ptr.raw);

    ivory_mem_destroy(&mem);
    printf("PASS: test_pht_hash_dcache_coherence_and_fast_data_read\n");
}

static int ref_pht_probe_bucket_scalar(const IvoryWord *bucket, uint32_t vpn,
                                       uint32_t *out_lane_idx, IvoryPhtEntry *out_entry) {
    bool end_chain = false;
    for (uint32_t i = 0U; i < 4U; i++) {
        IvoryPhtEntry e;
        e.pht0.raw = bucket[i * 2U].raw & IVORY_WORD_MASK;
        if ((uint32_t)e.pht0.bits.vpn == vpn) {
            e.pht1.raw = bucket[i * 2U + 1U].raw & IVORY_WORD_MASK;
            *out_lane_idx = i;
            *out_entry = e;
            return 1;
        }
        if (i == 3U) {
            end_chain = (e.pht0.bits.end_collision_chain != 0U);
        }
    }
    return end_chain ? 2 : 0;
}

static uint64_t test_xorshift64(uint64_t *state) {
    uint64_t x = *state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    *state = x;
    return x * UINT64_C(0x2545F4914F6CDD1D);
}

static void test_avx512_pht_hash_and_bucket_probe_parity(void) {
    uint8_t host_tier = ivory_host_select_tier();
    uint8_t host_decode_tier = ivory_host_select_decode_tier();

    if (host_decode_tier >= (uint8_t)IVORY_ACCEL_AVX2_C) {
        /* Targeted & randomized 10,000-bucket ivory_pht_probe_bucket_avx2 parity */
        const uint32_t target_vpn = 0x00123456U;
        IvoryWord bucket[8];
        IvoryPhtEntry e_ref, e_avx2;
        uint32_t lane_ref = 0U, lane_avx2 = 0U;
        uint64_t rng_v3 = UINT64_C(0x55AA33CC11EE7799);

        /* Odd-lane false-hit immunity */
        for (uint32_t i = 0U; i < 4U; i++) {
            IvoryPhtEntry pe;
            pe.pht0.raw = 0U;
            pe.pht0.bits.vpn = target_vpn + 1U + i;
            pe.pht0.bits.data_type = DTP_FIXNUM;
            pe.pht0.bits.end_collision_chain = (i < 3U) ? 1U : 0U;
            pe.pht1.raw = 0U;
            pe.pht1.bits.ppn = target_vpn;
            pe.pht1.bits.data_type = DTP_FIXNUM;
            bucket[i * 2U].raw = pe.pht0.raw;
            bucket[i * 2U + 1U].raw = pe.pht1.raw;
        }
        assert(ivory_pht_probe_bucket_avx2(bucket, target_vpn, &lane_avx2, &e_avx2) == 0);
        bucket[6].raw |= (UINT64_C(1) << 38);
        assert(ivory_pht_probe_bucket_avx2(bucket, target_vpn, &lane_avx2, &e_avx2) == 2);

        for (uint32_t iter = 0U; iter < 10000U; iter++) {
            uint32_t q_vpn = (uint32_t)(test_xorshift64(&rng_v3) & UINT64_C(0x00FFFFFF));
            uint32_t mode = (uint32_t)(test_xorshift64(&rng_v3) % 6U);
            for (uint32_t i = 0U; i < 4U; i++) {
                IvoryPhtEntry pe;
                pe.pht0.raw = test_xorshift64(&rng_v3) & IVORY_WORD_MASK;
                pe.pht1.raw = test_xorshift64(&rng_v3) & IVORY_WORD_MASK;
                if (mode < 4U && i == mode) {
                    pe.pht0.bits.vpn = q_vpn;
                } else if ((uint32_t)pe.pht0.bits.vpn == q_vpn) {
                    pe.pht0.bits.vpn = q_vpn ^ 1U;
                }
                if (mode == 5U) {
                    pe.pht1.bits.ppn = q_vpn;
                }
                bucket[i * 2U].raw = pe.pht0.raw;
                bucket[i * 2U + 1U].raw = pe.pht1.raw;
            }
            memset(&e_ref, 0, sizeof(e_ref));
            memset(&e_avx2, 0, sizeof(e_avx2));
            lane_ref = 99U;
            lane_avx2 = 99U;
            int rc_r = ref_pht_probe_bucket_scalar(bucket, q_vpn, &lane_ref, &e_ref);
            int rc_2 = ivory_pht_probe_bucket_avx2(bucket, q_vpn, &lane_avx2, &e_avx2);
            assert(rc_r == rc_2);
            if (rc_r == 1) {
                assert(lane_ref == lane_avx2);
                assert(e_ref.pht0.raw == e_avx2.pht0.raw);
                assert(e_ref.pht1.raw == e_avx2.pht1.raw);
            }
        }
    }

    if (host_decode_tier >= (uint8_t)IVORY_ACCEL_AVX512_C) {
        /* 1. 1M-VMA randomized + 32 basis bit parity: ivory_pht_hash vs ivory_pht_hash_avx512 */
        assert(ivory_pht_hash_avx512(0U) == ivory_pht_hash(0U));
    for (uint32_t b = 0U; b < 32U; b++) {
        uint32_t v = UINT32_C(1) << b;
        assert(ivory_pht_hash_avx512(v) == ivory_pht_hash(v));
    }
    uint64_t rng = UINT64_C(0xA5A55A5AF0F00F0F);
    for (uint32_t i = 0U; i < 1000000U; i++) {
        uint32_t vma = (uint32_t)(test_xorshift64(&rng) >> 32);
        assert(ivory_pht_hash_avx512(vma) == ivory_pht_hash(vma));
    }

    /* 2. Targeted edge-case 4-entry bucket probe parity */
    const uint32_t target_vpn = 0x00123456U;
    IvoryWord bucket[8];
    IvoryPhtEntry e_ref, e_avx;
    uint32_t lane_ref = 0U, lane_avx = 0U;

    /* 2a. pht1.ppn == target_vpn in ALL 4 odd lanes must NOT cause a false hit! */
    for (uint32_t i = 0U; i < 4U; i++) {
        IvoryPhtEntry pe;
        pe.pht0.raw = 0U;
        pe.pht0.bits.vpn = target_vpn + 1U + i;
        pe.pht0.bits.age = 0x0FU;
        pe.pht0.bits.pending = 1U;
        pe.pht0.bits.fault_request = 1U;
        pe.pht0.bits.data_type = DTP_FIXNUM;
        pe.pht0.bits.end_collision_chain = (i < 3U) ? 1U : 0U; /* only lane 3 ends chain */
        pe.pht1.raw = 0U;
        pe.pht1.bits.ppn = target_vpn; /* adversarial odd-lane match! */
        pe.pht1.bits.modified = 1U;
        pe.pht1.bits.write_protect = 1U;
        pe.pht1.bits.transport_trap = 1U;
        pe.pht1.bits.ephemeral_reference = 0x0FU;
        pe.pht1.bits.data_type = DTP_FIXNUM;
        bucket[i * 2U].raw = pe.pht0.raw;
        bucket[i * 2U + 1U].raw = pe.pht1.raw;
    }
    int rc_ref = ref_pht_probe_bucket_scalar(bucket, target_vpn, &lane_ref, &e_ref);
    int rc_avx = ivory_pht_probe_bucket_avx512(bucket, target_vpn, &lane_avx, &e_avx);
    assert(rc_ref == 0 && rc_avx == 0);

    /* 2b. Setting lane 3 end_collision_chain <38> must return 2 (END_CHAIN) */
    bucket[6].raw |= (UINT64_C(1) << 38);
    rc_ref = ref_pht_probe_bucket_scalar(bucket, target_vpn, &lane_ref, &e_ref);
    rc_avx = ivory_pht_probe_bucket_avx512(bucket, target_vpn, &lane_avx, &e_avx);
    assert(rc_ref == 2 && rc_avx == 2);

    /* 2c. Direct hits in each lane 0..3 with all metadata bits set (age/fault_request/modified/etc.) */
    for (uint32_t hit_lane = 0U; hit_lane < 4U; hit_lane++) {
        for (uint32_t i = 0U; i < 4U; i++) {
            IvoryPhtEntry pe;
            pe.pht0.raw = 0U;
            pe.pht0.bits.vpn = (i == hit_lane) ? target_vpn : (target_vpn ^ (0x10U + i));
            pe.pht0.bits.age = 0x0FU;
            pe.pht0.bits.pending = 1U;
            pe.pht0.bits.fault_request = 1U;
            pe.pht0.bits.data_type = DTP_FIXNUM;
            pe.pht0.bits.end_collision_chain = 1U;
            pe.pht1.raw = 0U;
            pe.pht1.bits.ppn = 0x000040U + i;
            pe.pht1.bits.modified = 1U;
            pe.pht1.bits.write_protect = (i & 1U);
            pe.pht1.bits.transport_trap = 1U;
            pe.pht1.bits.ephemeral_reference = 0x0AU;
            pe.pht1.bits.data_type = DTP_FIXNUM;
            bucket[i * 2U].raw = pe.pht0.raw;
            bucket[i * 2U + 1U].raw = pe.pht1.raw;
        }
        memset(&e_ref, 0, sizeof(e_ref));
        memset(&e_avx, 0, sizeof(e_avx));
        rc_ref = ref_pht_probe_bucket_scalar(bucket, target_vpn, &lane_ref, &e_ref);
        rc_avx = ivory_pht_probe_bucket_avx512(bucket, target_vpn, &lane_avx, &e_avx);
        assert(rc_ref == 1 && rc_avx == 1);
        assert(lane_ref == hit_lane && lane_avx == hit_lane);
        assert(e_ref.pht0.raw == e_avx.pht0.raw && e_ref.pht1.raw == e_avx.pht1.raw);
    }

    /* 2d. 10,000 randomized 4-entry buckets comparing scalar vs AVX-512 probe */
    for (uint32_t iter = 0U; iter < 10000U; iter++) {
        uint32_t q_vpn = (uint32_t)(test_xorshift64(&rng) & UINT64_C(0x00FFFFFF));
        uint32_t mode = (uint32_t)(test_xorshift64(&rng) % 6U);
        for (uint32_t i = 0U; i < 4U; i++) {
            uint64_t r0 = test_xorshift64(&rng) & IVORY_WORD_MASK;
            uint64_t r1 = test_xorshift64(&rng) & IVORY_WORD_MASK;
            IvoryPhtEntry pe;
            pe.pht0.raw = r0;
            pe.pht1.raw = r1;
            if (mode < 4U && i == mode) {
                pe.pht0.bits.vpn = q_vpn;
            } else if ((uint32_t)pe.pht0.bits.vpn == q_vpn) {
                pe.pht0.bits.vpn = q_vpn ^ 1U;
            }
            if (mode == 5U) {
                /* Force odd-lane ppn == q_vpn on miss buckets */
                pe.pht1.bits.ppn = q_vpn;
            }
            bucket[i * 2U].raw = pe.pht0.raw;
            bucket[i * 2U + 1U].raw = pe.pht1.raw;
        }
        memset(&e_ref, 0, sizeof(e_ref));
        memset(&e_avx, 0, sizeof(e_avx));
        lane_ref = 99U;
        lane_avx = 99U;
        rc_ref = ref_pht_probe_bucket_scalar(bucket, q_vpn, &lane_ref, &e_ref);
        rc_avx = ivory_pht_probe_bucket_avx512(bucket, q_vpn, &lane_avx, &e_avx);
        assert(rc_ref == rc_avx);
        if (rc_ref == 1) {
            assert(lane_ref == lane_avx);
            assert(e_ref.pht0.raw == e_avx.pht0.raw);
            assert(e_ref.pht1.raw == e_avx.pht1.raw);
        }
    }
    } /* host_tier >= IVORY_ACCEL_AVX512_C */

    /* 3. End-to-end mem.c PHT lookup & write-sync parity: PORTABLE64 vs AVX2_C vs host_tier */
    const uint8_t tiers[3] = {
        IVORY_ACCEL_PORTABLE64,
        (host_decode_tier >= (uint8_t)IVORY_ACCEL_AVX2_C) ? (uint8_t)IVORY_ACCEL_AVX2_C : (uint8_t)IVORY_ACCEL_PORTABLE64,
        host_tier
    };
    IvoryWord results[3][2];
    memset(results, 0, sizeof(results));

    for (uint32_t ti = 0U; ti < 3U; ti++) {
        IvoryMem mem;
        MerlinBoard board;
        IvoryCpu cpu;
        setup_env(&mem, &board, &cpu);
        mem.dcache->accel_tier = tiers[ti];

        uint32_t pht_pma = 0x00080000U;
        uint32_t num_buckets = 16U;
        init_test_pht(&cpu, pht_pma, num_buckets);
        uint32_t bucket_mask = (num_buckets - 1U) << 3;

        uint32_t vma_r = 0x1A003456U;
        uint32_t vpn_r = vma_r >> IVORY_PAGE_OFFSET_BITS;
        uint32_t ppn_r = 0x0034U;
        uint32_t b0 = ivory_pht_hash(vma_r) & bucket_mask;
        uint32_t b1 = (ivory_pht_rehash_next(vpn_r) << 3) & bucket_mask;
        for (uint32_t s = 0U; s < 4U; s++) {
            write_pht_slot(&mem, pht_pma, b0, s, vpn_r + 100U + s, 2U, false, false,
                           0x50U + s, false, false, false, 0U);
        }
        write_pht_slot(&mem, pht_pma, b1, 2U, vpn_r, 5U, false, true, ppn_r,
                       false, false, false, 0x01U);

        IvoryWord init_w = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 0x2468ACE0U);
        assert(ivory_mem_raw_write_pma(&mem, (ppn_r << 8) | 0x56U, init_w) == IVORY_OK);

        /* Read triggers PHT rehash lookup, clears age, loads map cache */
        assert(ivory_mem_cycle_read(&cpu, vma_r, DTP_LOCATIVE, IVORY_MEM_DATA_READ,
                                    &results[ti][0], NULL) == IVORY_OK);
        assert(results[ti][0].raw == init_w.raw);

        /* Write ephemeral group 2 pointer triggers pht_sync_write_attributes */
        IvoryWord eph_w = ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, (2U << 24) | 0x30U);
        assert(ivory_mem_cycle_write(&cpu, vma_r, DTP_LOCATIVE, IVORY_MEM_DATA_WRITE,
                                     eph_w, NULL) == IVORY_OK);

        IvoryWord pht1_w = { 0 };
        assert(ivory_mem_raw_read_pma(&mem, pht_pma + b1 + 2U * 2U + 1U, &pht1_w) == IVORY_OK);
        results[ti][1] = pht1_w;
        assert(((pht1_w.raw >> 7) & 1U) == 1U);  /* modified bit set */
        assert((pht1_w.raw & 0x05U) == 0x05U);   /* ephemeral groups 0 and 2 set */

        ivory_mem_destroy(&mem);
    }

    assert(results[0][0].raw == results[1][0].raw);
    assert(results[0][1].raw == results[1][1].raw);
    assert(results[0][0].raw == results[2][0].raw);
    assert(results[0][1].raw == results[2][1].raw);

    printf("PASS: test_avx512_pht_hash_and_bucket_probe_parity (host_tier=%u)\n",
           (unsigned)host_tier);
}

static void test_logic_variable_xfrm_and_stack_cache_and_icache_transport(void) {
    IvoryMem mem;
    MerlinBoard board;
    IvoryCpu cpu;
    setup_env(&mem, &board, &cpu);

    /* 1. DTP_LOGIC_VARIABLE Table-13 behavior (A_XFRM on DATA_READ & RAW_TRANSLATE, A_TRAP on HEADER_READ) */
    uint32_t vma_base = 0x10002000U;
    uint32_t ppn_base = 0x0014U;
    uint32_t pma_base = ppn_base << 8;
    ivory_mem_load_map_entry(&mem, vma_base,
                             make_pht1_raw(ppn_base, false, false, false, false, 0U), false);

    IvoryWord lvar = ivory_make_word(IVORY_CDR_NIL, DTP_LOGIC_VARIABLE, vma_base + 5U);
    assert(ivory_mem_raw_write_pma(&mem, pma_base + 5U, lvar) == IVORY_OK);

    /* DATA_READ transforms DTP_LOGIC_VARIABLE -> DTP_EXTERNAL_VALUE_CELL_POINTER preserving CDR */
    IvoryWord out = { 0 };
    uint32_t resolved = 0U;
    assert(ivory_mem_cycle_read(&cpu, vma_base + 5U, DTP_LOCATIVE,
                                IVORY_MEM_DATA_READ, &out, &resolved) == IVORY_OK);
    assert(out.q.data_type == DTP_EXTERNAL_VALUE_CELL_POINTER);
    assert(out.q.cdr_code == IVORY_CDR_NIL);
    assert(out.q.pointer == vma_base + 5U);
    assert(resolved == vma_base + 5U);

    /* ivory_fast_data_read must also transform DTP_LOGIC_VARIABLE -> EVCP (never leak raw tag) */
    IvoryWord fast_out = { 0 };
    assert(ivory_fast_data_read(&cpu, vma_base + 5U, DTP_LOCATIVE, &fast_out) == IVORY_OK);
    assert(fast_out.q.data_type == DTP_EXTERNAL_VALUE_CELL_POINTER);
    assert(fast_out.q.cdr_code == IVORY_CDR_NIL);
    assert(fast_out.q.pointer == vma_base + 5U);

    /* BIND_READ and RAW_READ leave DTP_LOGIC_VARIABLE untransformed */
    assert(ivory_mem_cycle_read(&cpu, vma_base + 5U, DTP_LOCATIVE,
                                IVORY_MEM_BIND_READ, &out, NULL) == IVORY_OK);
    assert(out.q.data_type == DTP_LOGIC_VARIABLE && out.q.pointer == vma_base + 5U);
    assert(ivory_mem_cycle_read(&cpu, vma_base + 5U, DTP_LOCATIVE,
                                IVORY_MEM_RAW_READ, &out, NULL) == IVORY_OK);
    assert(out.q.data_type == DTP_LOGIC_VARIABLE && out.q.pointer == vma_base + 5U);

    /* HEADER_READ traps on DTP_LOGIC_VARIABLE with MEMORY_DATA_ERROR */
    reset_stubs();
    assert(ivory_mem_cycle_read(&cpu, vma_base + 5U, DTP_LOCATIVE,
                                IVORY_MEM_HEADER_READ, &out, NULL) == IVORY_TRAP_TAKEN);
    assert(g_trap_calls == 1U && g_last_trap == IVORY_TRAP_ERROR &&
           g_last_microstate == IVORY_REV4_USTATE_MEMORY_DATA_ERROR);

    /* 2. Stack-cache shadowing [lb, lb+127] hits stack_cache BEFORE MMU (even above SP on unmapped VMA) */
    reset_stubs();
    uint32_t unmapped_stack_lb = 0x22000100U; /* NOT in PHT or map_cache */
    cpu.stack_cache_lower_bound = unmapped_stack_lb;
    cpu.sp = ivory_make_word(IVORY_CDR_NEXT, DTP_LOCATIVE, unmapped_stack_lb + 4U);
    cpu.stack_cache[(unmapped_stack_lb + 40U) & 0x7FU] =
        ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 0x1234ABCDU);
    assert(ivory_mem_cycle_read(&cpu, unmapped_stack_lb + 40U, DTP_LOCATIVE,
                                IVORY_MEM_DATA_READ, &out, NULL) == IVORY_OK);
    assert(out.q.data_type == DTP_FIXNUM && out.q.pointer == 0x1234ABCDU &&
           out.q.cdr_code == IVORY_CDR_NORMAL);
    assert(g_trap_calls == 0U);

    /* 3. ivory_mem_resolve_icache_page allows PHT1.transport_trap=1 and encodes IVORY_DCACHE_TT_FLAG */
    uint32_t tt_code_vma = 0x18004000U;
    uint32_t tt_code_ppn = 0x0028U;
    uint64_t ic_epoch = 0U;
    uint32_t ic_ppn_tag = 0U;
    ivory_mem_load_map_entry(&mem, tt_code_vma,
                             make_pht1_raw(tt_code_ppn, false, false, false, false, 0U), false);
    assert(ivory_mem_resolve_icache_page(&cpu, tt_code_vma, &ic_epoch, &ic_ppn_tag) != NULL);
    assert(ic_ppn_tag == tt_code_ppn);
    ivory_mem_load_map_entry(&mem, tt_code_vma,
                             make_pht1_raw(tt_code_ppn, false, false, false, true, 0U), false);
    assert(ivory_mem_resolve_icache_page(&cpu, tt_code_vma, &ic_epoch, &ic_ppn_tag) != NULL);
    assert(ic_ppn_tag == (tt_code_ppn | IVORY_DCACHE_TT_FLAG));

    ivory_mem_destroy(&mem);
    printf("PASS: test_logic_variable_xfrm_and_stack_cache_and_icache_transport\n");
}

#if defined(__linux__)
static size_t read_linux_rss_kb(void) {
    FILE *fp = fopen("/proc/self/statm", "r");
    if (!fp) {
        return 0U;
    }
    unsigned long size_pg = 0UL;
    unsigned long res_pg = 0UL;
    int rc = fscanf(fp, "%lu %lu", &size_pg, &res_pg);
    fclose(fp);
    if (rc != 2) {
        return 0U;
    }
    long pg_sz = 4096L;
    return (size_t)((res_pg * (unsigned long)pg_sz) / 1024UL);
}
#endif

static void test_expansion_banks_and_sparse_backing(void) {
    const uint32_t MW = UINT32_C(1048576);

    /* 1. Verify bank split math across 4, 8, 12, 16, 20, 32, 64, 776 MW */
    uint32_t sp[IVORY_MERLIN_NUM_MEM_BANKS];
    ivory_mem_compute_bank_split(8U * MW, sp);
    assert(sp[0] == 8U * MW && sp[1] == 0U && sp[2] == 0U && sp[3] == 0U);
    ivory_mem_compute_bank_split(12U * MW, sp);
    assert(sp[0] == 8U * MW && sp[1] == 4U * MW && sp[2] == 0U && sp[3] == 0U);
    ivory_mem_compute_bank_split(16U * MW, sp);
    assert(sp[0] == 8U * MW && sp[1] == 4U * MW && sp[2] == 4U * MW && sp[3] == 0U);
    ivory_mem_compute_bank_split(20U * MW, sp);
    assert(sp[0] == 8U * MW && sp[1] == 4U * MW && sp[2] == 4U * MW && sp[3] == 4U * MW);
    ivory_mem_compute_bank_split(64U * MW, sp);
    assert(sp[0] == 8U * MW && sp[1] == 20U * MW && sp[2] == 20U * MW && sp[3] == 16U * MW);
    ivory_mem_compute_bank_split(IVORY_MERLIN_MAX_TOTAL_RAM_MW * MW, sp);
    assert(sp[0] == 8U * MW && sp[1] == 256U * MW && sp[2] == 256U * MW && sp[3] == 256U * MW);

    /* 2. 8 MW populates Bank 0 only; 0x10/0x20/0x30_000000 bus-fault cleanly */
    {
        IvoryMem mem;
        MerlinBoard board;
        memset(&board, 0, sizeof(board));
        reset_stubs();
        assert(ivory_mem_init(&mem, 8U * MW, &board) == IVORY_OK);
        assert(mem.ram_words == 8U * MW);
        assert(ivory_mem_total_words(&mem) == (uint64_t)(8U * MW));

        uint32_t base = 0U, words = 0U;
        assert(ivory_mem_bank_info(&mem, 0U, &base, &words) && base == 0U && words == 8U * MW);
        assert(!ivory_mem_bank_info(&mem, 1U, &base, &words) && base == MERLIN_MEM_BOARD0_BASE_PMA && words == 0U);
        assert(!ivory_mem_bank_info(&mem, 2U, &base, &words) && base == MERLIN_MEM_BOARD1_BASE_PMA && words == 0U);
        assert(!ivory_mem_bank_info(&mem, 3U, &base, &words) && base == MERLIN_MEM_BOARD2_BASE_PMA && words == 0U);

        IvoryWord out = { 0 };
        IvoryWord w = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x1234U);
        const uint32_t exp_bases[3] = {
            MERLIN_MEM_BOARD0_BASE_PMA,
            MERLIN_MEM_BOARD1_BASE_PMA,
            MERLIN_MEM_BOARD2_BASE_PMA
        };
        for (uint32_t i = 0U; i < 3U; i++) {
            assert(ivory_mem_raw_read_pma(&mem, exp_bases[i], &out) == IVORY_ERR_BUS_FAULT);
            assert(ivory_mem_raw_write_pma(&mem, exp_bases[i], w) == IVORY_ERR_BUS_FAULT);
            assert(!ivory_mem_peek_pma(&mem, exp_bases[i], &out));
        }
        assert(g_mmio_read_calls == 0U && g_mmio_write_calls == 0U);
        ivory_mem_destroy(&mem);
    }

    /* 3. 16 MW: Bank 0=8 MW, Mem0=4 MW, Mem1=4 MW, Mem2=unpopulated */
    {
        IvoryMem mem;
        MerlinBoard board;
        memset(&board, 0, sizeof(board));
        reset_stubs();
        assert(ivory_mem_init(&mem, 16U * MW, &board) == IVORY_OK);
        assert(mem.ram_words == 8U * MW);
        assert(ivory_mem_total_words(&mem) == (uint64_t)(16U * MW));
        uint32_t base = 0U, words = 0U;
        assert(ivory_mem_bank_info(&mem, 1U, &base, &words) && base == MERLIN_MEM_BOARD0_BASE_PMA && words == 4U * MW);
        assert(ivory_mem_bank_info(&mem, 2U, &base, &words) && base == MERLIN_MEM_BOARD1_BASE_PMA && words == 4U * MW);
        assert(!ivory_mem_bank_info(&mem, 3U, &base, &words) && words == 0U);

        IvoryWord out = { 0 };
        IvoryWord w = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xCAFE16U);
        assert(ivory_mem_raw_write_pma(&mem, MERLIN_MEM_BOARD0_BASE_PMA + 0x3FFFFFU, w) == IVORY_OK);
        assert(ivory_mem_raw_read_pma(&mem, MERLIN_MEM_BOARD0_BASE_PMA + 0x3FFFFFU, &out) == IVORY_OK && out.raw == w.raw);
        assert(ivory_mem_raw_read_pma(&mem, MERLIN_MEM_BOARD0_BASE_PMA + 0x400000U, &out) == IVORY_ERR_BUS_FAULT);
        assert(ivory_mem_raw_write_pma(&mem, MERLIN_MEM_BOARD1_BASE_PMA + 0x3FFFFFU, w) == IVORY_OK);
        assert(ivory_mem_raw_read_pma(&mem, MERLIN_MEM_BOARD1_BASE_PMA + 0x400000U, &out) == IVORY_ERR_BUS_FAULT);
        assert(ivory_mem_raw_read_pma(&mem, MERLIN_MEM_BOARD2_BASE_PMA, &out) == IVORY_ERR_BUS_FAULT);
        ivory_mem_destroy(&mem);
    }

    /* 4. 20 MW & 64 MW: full R/W, Zone-31 gap/Boot PROM/PIT intact, PHT, Map-Cache, watchpoints, dcache, sparse reset */
    const uint32_t configs_mw[2] = { 20U, 64U };
    for (size_t ci = 0U; ci < 2U; ci++) {
        uint32_t req_mw = configs_mw[ci];
        IvoryMem mem;
        MerlinBoard board;
        IvoryCpu cpu;
        memset(&board, 0, sizeof(board));
        memset(&cpu, 0, sizeof(cpu));
        reset_stubs();

#if defined(__linux__)
        size_t rss_before_kb = read_linux_rss_kb();
#endif
        assert(ivory_mem_init(&mem, req_mw * MW, &board) == IVORY_OK);
        cpu.mem = &mem;

#if defined(__linux__)
        size_t rss_after_init_kb = read_linux_rss_kb();
        /* 64 MW = 512 MiB virtual; sparse allocation must not commit anywhere near 512 MiB */
        if (rss_before_kb > 0U && rss_after_init_kb > rss_before_kb) {
            assert((rss_after_init_kb - rss_before_kb) < 65536U); /* < 64 MiB delta */
        }
#endif

        /* Bank 0 capped at 8 MW; 0x00800000..0x07FDFFFF bus-faults; Boot PROM & PIT intact */
        assert(mem.ram_words == IVORY_MERLIN_MAX_MAIN_RAM_WORDS);
        assert(ivory_mem_total_words(&mem) == (uint64_t)req_mw * MW);

        IvoryWord out = { 0 };
        IvoryWord w_probe = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x777U);
        assert(ivory_mem_raw_read_pma(&mem, 0x00800000U, &out) == IVORY_ERR_BUS_FAULT);
        assert(ivory_mem_raw_write_pma(&mem, 0x00800000U, w_probe) == IVORY_ERR_BUS_FAULT);
        assert(ivory_mem_raw_read_pma(&mem, 0x07FDFFFFU, &out) == IVORY_ERR_BUS_FAULT);

        /* Boot Comm / Boot PROM intact */
        mem.boot_prom[0x40] = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, 0xF8007162U);
        assert(ivory_mem_raw_read_pma(&mem, IVORY_BOOT_COMM_AREA_PMA + 1U, &out) == IVORY_OK &&
               out.q.pointer == 0x209U);
        assert(ivory_mem_raw_read_pma(&mem, IVORY_RESET_VECTOR_PMA, &out) == IVORY_OK &&
               out.q.pointer == 0xF8007162U);

        /* PIT (0x08000000) still routes to Merlin MMIO */
        assert(ivory_mem_raw_read_pma(&mem, MERLIN_TIMER_BASE_PMA, &out) == IVORY_OK);
        assert(g_mmio_read_calls == 1U && g_last_mmio_pma == MERLIN_TIMER_BASE_PMA);

        /* Initialize PHT in Bank 0 and map 3 virtual pages to Expansion Boards #0, #1, #2 */
        uint32_t pht_pma = 0x00050000U;
        uint32_t num_buckets = 16U;
        init_test_pht(&cpu, pht_pma, num_buckets);
        uint32_t bucket_mask = (num_buckets - 1U) << 3;

        const uint32_t exp_vmas[3] = { 0x10004000U, 0x14008000U, 0x1800C000U };
        const uint32_t exp_ppns[3] = {
            (MERLIN_MEM_BOARD0_BASE_PMA >> 8) + 0x0005U,
            (MERLIN_MEM_BOARD1_BASE_PMA >> 8) + 0x0012U,
            (MERLIN_MEM_BOARD2_BASE_PMA >> 8) + 0x0034U
        };

        for (uint32_t b = 0U; b < 3U; b++) {
            uint32_t bank_idx = 1U + b;
            uint32_t b_base = 0U, b_words = 0U;
            assert(ivory_mem_bank_info(&mem, bank_idx, &b_base, &b_words));
            assert(b_words > 0U && (b_words % IVORY_MERLIN_EXP_BANK_STEP_WORDS) == 0U);

            /* Bounds check last word & first OOB word */
            IvoryWord edge_w = ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 0xE0000000U | (req_mw << 8) | b);
            assert(ivory_mem_raw_write_pma(&mem, b_base + b_words - 1U, edge_w) == IVORY_OK);
            assert(ivory_mem_raw_read_pma(&mem, b_base + b_words - 1U, &out) == IVORY_OK && out.raw == edge_w.raw);
            assert(ivory_mem_peek_pma(&mem, b_base + b_words - 1U, &out) && out.raw == edge_w.raw);
            assert(ivory_mem_raw_read_pma(&mem, b_base + b_words, &out) == IVORY_ERR_BUS_FAULT);
            assert(ivory_mem_raw_write_pma(&mem, b_base + b_words, edge_w) == IVORY_ERR_BUS_FAULT);

            /* DTP_PHYSICAL_ADDRESS cycle read/write on expansion bank */
            uint32_t phys_pma = b_base + 0x123U;
            IvoryWord phys_w = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x51000U + b);
            assert(ivory_mem_cycle_write(&cpu, phys_pma, DTP_PHYSICAL_ADDRESS,
                                         IVORY_MEM_RAW_READ, phys_w, NULL) == IVORY_OK);
            assert(ivory_mem_cycle_read(&cpu, phys_pma, DTP_PHYSICAL_ADDRESS,
                                        IVORY_MEM_DATA_READ, &out, NULL) == IVORY_OK);
            assert(out.raw == phys_w.raw);

            /* PHT translation + Map-Cache host_page + icache resolution on expansion bank */
            uint32_t vma = exp_vmas[b] + 0x2AU;
            uint32_t vpn = vma >> IVORY_PAGE_OFFSET_BITS;
            uint32_t ppn = exp_ppns[b];
            uint32_t target_pma = (ppn << IVORY_PAGE_OFFSET_BITS) | 0x2AU;
            uint32_t bkt = ivory_pht_hash(vma) & bucket_mask;
            write_pht_slot(&mem, pht_pma, bkt, 0U, vpn, 3U, false, true, ppn, false, false, false, 0U);

            IvoryWord exp_val = ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 0xAB0000U + (b << 8) + req_mw);
            assert(ivory_mem_raw_write_pma(&mem, target_pma, exp_val) == IVORY_OK);

            /* Side-effect-free peek_vma through PHT into expansion bank */
            uint32_t peeked_pma = 0U;
            assert(ivory_mem_peek_vma(&cpu, vma, &out, &peeked_pma));
            assert(out.raw == exp_val.raw && peeked_pma == target_pma);

            /* DATA_READ populates Map-Cache host_page directly into mem.banks->bank[bank_idx].words */
            assert(ivory_mem_cycle_read(&cpu, vma, DTP_LOCATIVE, IVORY_MEM_DATA_READ, &out, NULL) == IVORY_OK);
            assert(out.raw == exp_val.raw);
            uint32_t mc_idx = vpn & (IVORY_EMU_MAP_CACHE_SIZE - 1U);
            assert(mem.map_cache[mc_idx].valid);
            assert(mem.map_cache[mc_idx].ppn == ppn);
            uint32_t page_off_words = (ppn << IVORY_PAGE_OFFSET_BITS) & UINT32_C(0x0FFFFFFF);
            assert(mem.map_cache[mc_idx].host_page == &mem.banks->bank[bank_idx].words[page_off_words]);
            assert(ivory_mem_resolve_pma_page(&mem, ppn) == &mem.banks->bank[bank_idx].words[page_off_words]);

            /* ivory_fast_data_read & ivory_mem_resolve_icache_page work natively on expansion bank */
            IvoryWord fast_out = { 0 };
            assert(ivory_fast_data_read(&cpu, vma, DTP_LOCATIVE, &fast_out) == IVORY_OK);
            assert(fast_out.raw == exp_val.raw);
            uint64_t ic_ep = 0U;
            uint32_t ic_ppn = 0U;
            assert(ivory_mem_resolve_icache_page(&cpu, vma, &ic_ep, &ic_ppn) ==
                   &mem.banks->bank[bank_idx].words[page_off_words]);
            assert(ic_ppn == ppn);

            /* IvoryDcache 24-bit PPN invalidation & expansion bank dirty bitmap on write */
            ivory_mem_clear_dirty_bitmaps(&mem);
            uint32_t page_in_bank = page_off_words >> IVORY_PAGE_OFFSET_BITS;
            assert(!bitmap_is_set(mem.banks->bank[bank_idx].dirty_bitmap,
                                  mem.banks->bank[bank_idx].dirty_bm_words, page_in_bank));
            uint32_t dset = ivory_dcache_set_idx(ppn);
            mem.dcache->ppn_tags[dset][0] = ppn;
            mem.dcache->ppn_tags[dset][1] = IVORY_DCACHE_EMPTY_PPN;
            mem.dcache->ppn_tags[dset][2] = IVORY_DCACHE_EMPTY_PPN;
            mem.dcache->ppn_tags[dset][3] = IVORY_DCACHE_EMPTY_PPN;

            IvoryWord new_w = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0xCD0000U + b);
            assert(ivory_mem_cycle_write(&cpu, vma, DTP_LOCATIVE, IVORY_MEM_DATA_WRITE, new_w, NULL) == IVORY_OK);
            assert(bitmap_is_set(mem.banks->bank[bank_idx].dirty_bitmap,
                                 mem.banks->bank[bank_idx].dirty_bm_words, page_in_bank));
            assert(mem.dcache->ppn_tags[dset][0] == IVORY_DCACHE_EMPTY_PPN);
            /* CDR_NORMAL preserved on DATA_WRITE */
            assert(ivory_mem_raw_read_pma(&mem, target_pma, &out) == IVORY_OK);
            assert(out.q.pointer == (0xCD0000U + b) && out.q.cdr_code == IVORY_CDR_NORMAL);

            /* ivory_mem_mark_ram_dirty marks expansion pages & invalidates dcache */
            ivory_mem_clear_dirty_bitmaps(&mem);
            uint32_t dirty_pma = b_base + (0x10U << IVORY_PAGE_OFFSET_BITS);
            uint32_t dirty_ppn = dirty_pma >> IVORY_PAGE_OFFSET_BITS;
            uint32_t dirty_set = ivory_dcache_set_idx(dirty_ppn);
            mem.dcache->ppn_tags[dirty_set][1] = dirty_ppn;
            ivory_mem_mark_ram_dirty(&mem, dirty_pma, 512U); /* 2 pages: 0x10 and 0x11 */
            assert(bitmap_is_set(mem.banks->bank[bank_idx].dirty_bitmap,
                                 mem.banks->bank[bank_idx].dirty_bm_words, 0x10U));
            assert(bitmap_is_set(mem.banks->bank[bank_idx].dirty_bitmap,
                                 mem.banks->bank[bank_idx].dirty_bm_words, 0x11U));
            assert(mem.dcache->ppn_tags[dirty_set][1] == IVORY_DCACHE_EMPTY_PPN);

            /* PMA & VMA watchpoints on expansion bank */
            uint32_t wp_pma_idx = 99U, wp_vma_idx = 99U;
            assert(ivory_mem_watch_add(&mem, false, phys_pma, &wp_pma_idx));
            assert(ivory_mem_watch_add(&mem, true, vma, &wp_vma_idx));

            IvoryWord wp_pma_new = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x9990U + b);
            assert(ivory_mem_raw_write_pma(&mem, phys_pma, wp_pma_new) == IVORY_OK);
            assert(mem.watch_hit && mem.watch_hit_idx == wp_pma_idx &&
                   mem.watch_hit_pma == phys_pma && mem.watch_hit_old.raw == phys_w.raw &&
                   mem.watch_hit_new.raw == wp_pma_new.raw);
            ivory_mem_watch_clear_hit(&mem);

            IvoryWord wp_vma_new = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 0x8880U + b);
            assert(ivory_mem_cycle_write(&cpu, vma, DTP_LOCATIVE, IVORY_MEM_DATA_WRITE, wp_vma_new, NULL) == IVORY_OK);
            assert(mem.watch_hit && mem.watch_hit_idx == wp_vma_idx &&
                   mem.watch_hit_vma == vma && mem.watch_hit_pma == target_pma &&
                   mem.watch_hit_new.q.pointer == (0x8880U + b));
            assert(ivory_mem_watch_clear(&mem, -1));
        }

        /* Sparse reset zeroes Bank 0 & all Expansion Banks cleanly without losing bank topology */
        assert(ivory_mem_raw_write_pma(&mem, 0x00001234U, w_probe) == IVORY_OK);
        ivory_mem_reset(&mem);
        assert(mem.ram_words == IVORY_MERLIN_MAX_MAIN_RAM_WORDS);
        assert(ivory_mem_total_words(&mem) == (uint64_t)req_mw * MW);
        assert(ivory_mem_raw_read_pma(&mem, 0x00001234U, &out) == IVORY_OK && out.raw == 0U);
        for (uint32_t b = 0U; b < 3U; b++) {
            uint32_t bank_idx = 1U + b;
            uint32_t b_base = mem.banks->bank[bank_idx].base_pma;
            uint32_t b_words = mem.banks->bank[bank_idx].word_count;
            assert(ivory_mem_raw_read_pma(&mem, b_base + 0x123U, &out) == IVORY_OK && out.raw == 0U);
            assert(ivory_mem_raw_read_pma(&mem, b_base + b_words - 1U, &out) == IVORY_OK && out.raw == 0U);
            assert(!bitmap_is_set(mem.banks->bank[bank_idx].dirty_bitmap,
                                  mem.banks->bank[bank_idx].dirty_bm_words, 0x10U));
        }

        ivory_mem_destroy(&mem);
    }

    printf("PASS: test_expansion_banks_and_sparse_backing\n");
}

static void test_phase_a_code_map_epoch_and_cycle_write_fastpath(void) {
    IvoryMem mem;
    MerlinBoard board;
    IvoryCpu cpu;
    setup_env(&mem, &board, &cpu);

    /* 1. Data Map-Cache reload vs code_map_epoch isolation (Wave 1.3) */
    uint32_t pht_pma = 0x00060000U;
    uint32_t num_buckets = 16U;
    init_test_pht(&cpu, pht_pma, num_buckets);
    uint32_t bucket_mask = (num_buckets - 1U) << 3;

    /* Two data VPNs colliding in map_cache slot 0x15, plus a code VPN in slot 0x2A */
    uint32_t data_vma1 = 0x10001500U; /* vpn 0x100015 -> mc_idx 0x15 */
    uint32_t data_vma2 = 0x10041500U; /* vpn 0x100415 -> mc_idx 0x15 (evicts data_vma1!) */
    uint32_t code_vma1 = 0x10002A00U; /* vpn 0x10002A -> mc_idx 0x2A */
    uint32_t code_evict = 0x10042A00U; /* vpn 0x10042A -> mc_idx 0x2A (evicts code_vma1!) */
    uint32_t fault_vma = 0x10003B00U; /* resident PHT entry with fault_request=1 */

    uint32_t ppn_d1 = 0x0040U, ppn_d2 = 0x0041U, ppn_c1 = 0x0042U, ppn_c2 = 0x0043U, ppn_f = 0x0044U;
    /* Populate valid non-DTP_NULL fixnum words so DATA_READ succeeds cleanly */
    assert(ivory_mem_raw_write_pma(&mem, ppn_d1 << 8, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 11U)) == IVORY_OK);
    assert(ivory_mem_raw_write_pma(&mem, ppn_d2 << 8, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 22U)) == IVORY_OK);
    assert(ivory_mem_raw_write_pma(&mem, ppn_c1 << 8, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 33U)) == IVORY_OK);
    assert(ivory_mem_raw_write_pma(&mem, ppn_c2 << 8, ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 44U)) == IVORY_OK);
    write_pht_slot(&mem, pht_pma, ivory_pht_hash(data_vma1) & bucket_mask, 0U,
                   data_vma1 >> 8, 1U, false, true, ppn_d1, true, false, false, 0x0FU);
    write_pht_slot(&mem, pht_pma, ivory_pht_hash(data_vma2) & bucket_mask, 1U,
                   data_vma2 >> 8, 1U, false, true, ppn_d2, true, false, false, 0x0FU);
    write_pht_slot(&mem, pht_pma, ivory_pht_hash(code_vma1) & bucket_mask, 2U,
                   code_vma1 >> 8, 1U, false, true, ppn_c1, true, false, true, 0U);
    write_pht_slot(&mem, pht_pma, ivory_pht_hash(code_evict) & bucket_mask, 3U,
                   code_evict >> 8, 1U, false, true, ppn_c2, true, false, false, 0U);
    /* Put fault_vma in slot 3 of its bucket only if it doesn't collide with code_evict, else pick next */
    uint32_t fault_bkt = ivory_pht_hash(fault_vma) & bucket_mask;
    uint32_t fault_slot = (fault_bkt == (ivory_pht_hash(code_evict) & bucket_mask)) ? 0U : 3U;
    if (fault_bkt == (ivory_pht_hash(data_vma1) & bucket_mask) && fault_slot == 0U) {
        fault_vma = 0x10003C00U;
        fault_bkt = ivory_pht_hash(fault_vma) & bucket_mask;
        fault_slot = 3U;
    }
    write_pht_slot(&mem, pht_pma, fault_bkt, fault_slot,
                   fault_vma >> 8, 1U, true /* fault_request! */, true, ppn_f, false, false, false, 0U);

    /* Loading data_vma1 and evicting it with data_vma2 MUST NOT bump code_map_epoch! */
    uint64_t code_ep0 = mem.code_map_epoch;
    uint32_t data_ep0 = mem.map_epoch;
    IvoryWord out = {0};
    assert(ivory_mem_cycle_read(&cpu, data_vma1, DTP_LOCATIVE, IVORY_MEM_DATA_READ, &out, NULL) == IVORY_OK);
    assert(mem.map_epoch > data_ep0);
    assert(mem.code_map_epoch == code_ep0);
    assert(mem.map_cache[0x15U].used_for_icache == false);

    assert(ivory_mem_cycle_read(&cpu, data_vma2, DTP_LOCATIVE, IVORY_MEM_DATA_READ, &out, NULL) == IVORY_OK);
    assert(mem.code_map_epoch == code_ep0); /* Evicting data-only entry did NOT bump code_map_epoch! */

    /* Invalidating data-only entry MUST NOT bump code_map_epoch */
    ivory_mem_invalidate_map_entry(&mem, data_vma2);
    assert(mem.code_map_epoch == code_ep0);

    /* Resolving code_vma1 via icache handles mc_miss from PHT, populates dcache->ic_map_cache, returns TT_FLAG */
    uint64_t ic_ep = 0U;
    uint32_t ic_ppn = 0U;
    const IvoryWord *cpg = ivory_mem_resolve_icache_page(&cpu, code_vma1, &ic_ep, &ic_ppn);
    assert(cpg == &mem.ram[ppn_c1 << 8]);
    assert(ic_ppn == (ppn_c1 | IVORY_DCACHE_TT_FLAG));
    assert(mem.code_map_epoch == code_ep0); /* Initial load into empty slot doesn't invalidate prior code */

    /* Fault-request PHT entry MUST return NULL from resolve_icache_page without trapping */
    reset_stubs();
    assert(ivory_mem_resolve_icache_page(&cpu, fault_vma, &ic_ep, &ic_ppn) == NULL);
    assert(g_trap_calls == 0U);

    /* Split I/D (Option A): data reload on colliding map_cache slot 0x2A MUST NOT bump code_map_epoch! */
    assert(ivory_mem_cycle_read(&cpu, code_evict, DTP_LOCATIVE, IVORY_MEM_DATA_READ, &out, NULL) == IVORY_OK);
    assert(mem.code_map_epoch == code_ep0);

    /* Explicit load_map_entry on code_vma1 changing transport_trap 1->0 -> MUST bump code_map_epoch
     * even when data map_cache slot 0x2A holds code_evict (only_if_matching == true)! */
    ivory_mem_load_map_entry(&mem, code_vma1, make_pht1_raw(ppn_c1, true, false, false, false, 0U), true);
    assert(mem.code_map_epoch > code_ep0);
    uint64_t code_ep1 = mem.code_map_epoch;

    /* Re-resolve code_vma1 -> now reflects transport_trap=0; identical load_map_entry does NOT bump */
    assert(ivory_mem_resolve_icache_page(&cpu, code_vma1, &ic_ep, &ic_ppn) == &mem.ram[ppn_c1 << 8]);
    assert(ic_ppn == ppn_c1);
    ivory_mem_load_map_entry(&mem, code_vma1, make_pht1_raw(ppn_c1, true, false, false, false, 0U), false);
    assert(mem.code_map_epoch == code_ep1);

    /* 2. ivory_mem_cycle_write() fast path vs slow paths (Wave 2.4a) */
    uint32_t wr_vma = 0x10005000U;
    uint32_t wr_ppn = 0x0048U;
    uint32_t wr_pma = wr_ppn << 8;
    uint32_t fwd_vma = 0x10005080U;
    uint32_t unmod_vma = 0x10005100U;
    uint32_t unmod_ppn = 0x0049U;
    uint32_t wp_vma = 0x10005200U;
    uint32_t wp_ppn = 0x004AU;

    write_pht_slot(&mem, pht_pma, ivory_pht_hash(wr_vma) & bucket_mask, 0U,
                   wr_vma >> 8, 0U, false, true, wr_ppn, true /* modified */, false, false, 0x01U);
    write_pht_slot(&mem, pht_pma, ivory_pht_hash(unmod_vma) & bucket_mask, 1U,
                   unmod_vma >> 8, 0U, false, true, unmod_ppn, false /* !modified */, false, false, 0x0FU);
    write_pht_slot(&mem, pht_pma, ivory_pht_hash(wp_vma) & bucket_mask, 2U,
                   wp_vma >> 8, 0U, false, true, wp_ppn, true, true /* write_protect */, false, 0x0FU);

    /* Load wr_vma into map_cache (modified=1, !write_protect, host_page != NULL -> fast path eligible!) */
    ivory_mem_load_map_entry(&mem, wr_vma, make_pht1_raw(wr_ppn, true, false, false, false, 0x01U), false);
    assert(ivory_mem_raw_write_pma(&mem, wr_pma + 0x10U,
                                   ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, 111U)) == IVORY_OK);
    ivory_mem_clear_dirty_bitmaps(&mem);
    uint32_t wr_set = ivory_dcache_set_idx(wr_ppn);
    mem.dcache->ppn_tags[wr_set][2] = wr_ppn | IVORY_DCACHE_TT_FLAG;
    uint64_t inv0 = mem.dcache->inval_epoch;

    /* 2a. Fast-path DATA_WRITE preserves CDR_NORMAL, marks dirty bitmap, invalidates dcache TT entry */
    uint32_t res_vma = 0U;
    assert(ivory_mem_cycle_write(&cpu, wr_vma + 0x10U, DTP_LOCATIVE, IVORY_MEM_DATA_WRITE,
                                 ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 222U), &res_vma) == IVORY_OK);
    assert(res_vma == wr_vma + 0x10U);
    assert(mem.ram[wr_pma + 0x10U].q.cdr_code == IVORY_CDR_NORMAL);
    assert(mem.ram[wr_pma + 0x10U].q.pointer == 222U);
    assert(bitmap_is_set(mem.ram_dirty_bitmap, mem.ram_dirty_words, wr_ppn));
    assert(mem.dcache->ppn_tags[wr_set][2] == IVORY_DCACHE_EMPTY_PPN);
    assert(mem.dcache->inval_epoch == inv0 + 1U);

    /* 2b. Forwarding pointer on same hot page falls back cleanly and follows hop */
    assert(ivory_mem_raw_write_pma(&mem, wr_pma + 0x20U,
                                   ivory_make_word(IVORY_CDR_NEXT, DTP_ONE_Q_FORWARD, fwd_vma)) == IVORY_OK);
    assert(ivory_mem_raw_write_pma(&mem, wr_pma + 0x80U,
                                   ivory_make_word(IVORY_CDR_NIL, DTP_FIXNUM, 333U)) == IVORY_OK);
    assert(ivory_mem_cycle_write(&cpu, wr_vma + 0x20U, DTP_LOCATIVE, IVORY_MEM_DATA_WRITE,
                                 ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 444U), &res_vma) == IVORY_OK);
    assert(res_vma == fwd_vma);
    assert(mem.ram[wr_pma + 0x20U].q.data_type == DTP_ONE_Q_FORWARD);
    assert(mem.ram[wr_pma + 0x80U].q.cdr_code == IVORY_CDR_NIL && mem.ram[wr_pma + 0x80U].q.pointer == 444U);

    /* 2c. Ephemeral pointer in uncovered group 2 falls back and updates PHT1.ephemeral_reference */
    IvoryWord eph_g2 = ivory_make_word(IVORY_CDR_NEXT, DTP_LIST, (2U << 24) | 0x33U);
    assert(ivory_mem_cycle_write(&cpu, wr_vma + 0x11U, DTP_LOCATIVE, IVORY_MEM_DATA_WRITE, eph_g2, NULL) == IVORY_OK);
    assert((mem.map_cache[(wr_vma >> 8) & (IVORY_EMU_MAP_CACHE_SIZE - 1U)].ephemeral_ref & 0x04U) != 0U);

    /* 2d. Un-modified page (modified == 0) falls back and sets PHT1.modified = 1 */
    ivory_mem_load_map_entry(&mem, unmod_vma, make_pht1_raw(unmod_ppn, false, false, false, false, 0x0FU), false);
    assert(ivory_mem_cycle_write(&cpu, unmod_vma + 4U, DTP_LOCATIVE, IVORY_MEM_DATA_WRITE,
                                 ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 555U), NULL) == IVORY_OK);
    assert(mem.map_cache[(unmod_vma >> 8) & (IVORY_EMU_MAP_CACHE_SIZE - 1U)].modified == true);
    assert(mem.ram[(unmod_ppn << 8) + 4U].q.pointer == 555U);

    /* 2e. Write-protected page traps IVORY_TRAP_PAGE_WRITE_FAULT without modifying RAM */
    ivory_mem_load_map_entry(&mem, wp_vma, make_pht1_raw(wp_ppn, true, true, false, false, 0x0FU), false);
    assert(ivory_mem_raw_write_pma(&mem, (wp_ppn << 8) + 4U,
                                   ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 666U)) == IVORY_OK);
    reset_stubs();
    assert(ivory_mem_cycle_write(&cpu, wp_vma + 4U, DTP_LOCATIVE, IVORY_MEM_DATA_WRITE,
                                 ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 777U), NULL) == IVORY_TRAP_TAKEN);
    assert(g_trap_calls == 1U && g_last_trap == IVORY_TRAP_PAGE_WRITE_FAULT);
    assert(mem.ram[(wp_ppn << 8) + 4U].q.pointer == 666U);

    ivory_mem_destroy(&mem);
    printf("PASS: test_phase_a_code_map_epoch_and_cycle_write_fastpath\n");
}

static bool ic_map_has_vpn(const IvoryMem *mem, uint32_t vpn, uint32_t *out_ppn_tag) {
    if (!mem || !mem->dcache) {
        return false;
    }
    uint32_t set = vpn & (IVORY_IC_MAP_SETS - 1U);
    for (uint32_t w = 0U; w < IVORY_IC_MAP_WAYS; w++) {
        const IvoryIcMapEntry *e = &mem->dcache->ic_map_cache[set][w];
        if (e->host_page != NULL && e->vpn == vpn) {
            if (out_ppn_tag) {
                *out_ppn_tag = e->ppn_tag;
            }
            return true;
        }
    }
    return false;
}

static void test_option_a_split_id_map_cache_and_vram_dirty(void) {
    IvoryMem mem;
    MerlinBoard board;
    IvoryCpu cpu;
    setup_env(&mem, &board, &cpu);

    uint32_t pht_pma = 0x00070000U;
    uint32_t num_buckets = 64U;
    init_test_pht(&cpu, pht_pma, num_buckets);
    uint32_t bucket_mask = (num_buckets - 1U) << 3;

    /* 1. Seed a code page in Zone 2 via PHT and resolve into ic_map_cache */
    uint32_t code_vma = 0x10002500U;
    uint32_t code_vpn = code_vma >> 8;
    uint32_t code_ppn = 0x0050U;
    write_pht_slot(&mem, pht_pma, ivory_pht_hash(code_vma) & bucket_mask, 0U,
                   code_vpn, 0U, false, true, code_ppn, true, false, false, 0U);
    uint64_t ic_ep = 0U;
    uint32_t ic_ppn = 0U;
    uint64_t ep0 = mem.code_map_epoch;
    assert(ivory_mem_resolve_icache_page(&cpu, code_vma, &ic_ep, &ic_ppn) == &mem.ram[code_ppn << 8]);
    assert(ic_ppn == code_ppn);
    assert(mem.code_map_epoch == ep0);
    assert(ic_map_has_vpn(&mem, code_vpn, &ic_ppn) && ic_ppn == code_ppn);

    /* 2. Fill & evict ALL 1024 data map_cache slots twice (2048 distinct data VPNs).
     *    code_map_epoch MUST stay unchanged and code_vpn MUST stay cached in ic_map_cache! */
    for (uint32_t i = 0U; i < IVORY_EMU_MAP_CACHE_SIZE * 2U; i++) {
        uint32_t dvma = UINT32_C(0x18000000) | (i << 8);
        uint32_t dppn = 0x0060U + (i & 0x3FU);
        ivory_mem_load_map_entry(&mem, dvma, make_pht1_raw(dppn, true, false, false, false, 0U), false);
    }
    assert(mem.code_map_epoch == ep0);
    assert(ic_map_has_vpn(&mem, code_vpn, &ic_ppn) && ic_ppn == code_ppn);
    /* Verify data map_cache slot for code_vpn now holds a different data VPN */
    assert(mem.map_cache[code_vpn & (IVORY_EMU_MAP_CACHE_SIZE - 1U)].vpn != code_vpn);

    /* 3. Explicit load_map_entry on code_vpn (only_if_matching=true) MUST still update ic_map_cache
     *    and bump code_map_epoch when PPN or transport_trap changes! */
    ivory_mem_load_map_entry(&mem, code_vma, make_pht1_raw(code_ppn, true, false, false, true, 0U), true);
    assert(mem.code_map_epoch == ep0 + 1U);
    assert(ic_map_has_vpn(&mem, code_vpn, &ic_ppn) && ic_ppn == (code_ppn | IVORY_DCACHE_TT_FLAG));

    /* 4. Explicit invalidate_map_entry on code_vpn MUST evict it from ic_map_cache and bump code_map_epoch */
    ivory_mem_invalidate_map_entry(&mem, code_vma);
    assert(mem.code_map_epoch == ep0 + 2U);
    assert(!ic_map_has_vpn(&mem, code_vpn, NULL));
    /* Invalidating again (not in ic_map_cache) MUST NOT bump code_map_epoch */
    ivory_mem_invalidate_map_entry(&mem, code_vma);
    assert(mem.code_map_epoch == ep0 + 2U);

    /* 5. 5-way ic_map_cache set eviction: 5 distinct code VPNs mapping to the same ic_set (0x11) */
    uint64_t ep_set = mem.code_map_epoch;
    for (uint32_t k = 0U; k < 5U; k++) {
        uint32_t cv = UINT32_C(0x10001100) + (k * (IVORY_IC_MAP_SETS << 8));
        uint32_t cppn = 0x00A0U + k;
        /* Load into data map_cache temporarily so resolve_icache_page borrows it into ic_map_cache */
        ivory_mem_load_map_entry(&mem, cv, make_pht1_raw(cppn, true, false, false, false, 0U), false);
        assert(ivory_mem_resolve_icache_page(&cpu, cv, &ic_ep, &ic_ppn) == &mem.ram[cppn << 8]);
        assert(ic_ppn == cppn);
        if (k < IVORY_IC_MAP_WAYS) {
            assert(mem.code_map_epoch == ep_set); /* Empty way fill does not bump */
        } else {
            assert(mem.code_map_epoch == ep_set + 1U); /* 5th way evicts a live entry -> bumps! */
        }
    }

    /* 6. Full invalidate_map_cache MUST clear all ic_map_cache entries and bump code_map_epoch */
    uint64_t ep_pre_flush = mem.code_map_epoch;
    ivory_mem_invalidate_map_cache(&mem);
    assert(mem.code_map_epoch == ep_pre_flush + 1U);
    for (uint32_t s = 0U; s < IVORY_IC_MAP_SETS; s++) {
        for (uint32_t w = 0U; w < IVORY_IC_MAP_WAYS; w++) {
            assert(mem.dcache->ic_map_cache[s][w].host_page == NULL);
        }
    }

    /* 7. Monochrome VRAM write preserves vram_dirty_bitmap, console.vram_dirty, and vram_write_count
     *    with ZERO mmio_activity_count bump */
    ivory_mem_clear_dirty_bitmaps(&mem);
    board.console.vram_dirty = false;
    board.vram_write_count = 0U;
    board.mmio_activity_count = 0U;
    IvoryWord vw = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0xA5A55A5A));
    assert(ivory_mem_raw_write_pma(&mem, MERLIN_VRAM_BASE_PMA + 0x0305U, vw) == IVORY_OK);
    assert(bitmap_is_set(mem.vram_dirty_bitmap, mem.vram_dirty_words, 0x03U));
    assert(__atomic_load_n(&board.console.vram_dirty, __ATOMIC_ACQUIRE) == true);
    assert(board.vram_write_count == 1U);
    assert(board.mmio_activity_count == 0U);

    ivory_mem_destroy(&mem);
    printf("PASS: test_option_a_split_id_map_cache_and_vram_dirty\n");
}

int main(void) {
    test_lifecycle_and_physical_routing();
    test_zone31_dtp_phys_and_stack_cache();
    test_pht_rehash_map_cache_and_faults();
    test_table13_memory_cycles();
    test_side_effect_free_peek();
    test_dirty_bitmaps_and_watchpoints();
    test_fast_paths_epoch_and_icache();
    test_pht_hash_dcache_coherence_and_fast_data_read();
    test_avx512_pht_hash_and_bucket_probe_parity();
    test_logic_variable_xfrm_and_stack_cache_and_icache_transport();
    test_expansion_banks_and_sparse_backing();
    test_phase_a_code_map_epoch_and_cycle_write_fastpath();
    test_option_a_split_id_map_cache_and_vram_dirty();
    printf("ALL MEM TESTS PASSED\n");
    return 0;
}
