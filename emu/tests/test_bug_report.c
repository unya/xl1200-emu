/*
 * SPDX-License-Identifier: MIT
 *
 * test_bug_report.c — Unit tests for single-archive beta bug report (.zip)
 *
 * Verifies:
 *   1. Timestamped default filename format ("ivory-bug-report-YYYYMMDD-HHMMSS.zip").
 *   2. Full .zip archive generation with loaded libivory_core (README.txt,
 *      report.txt, config.scm, screen.ppm, nvram.bin, state.snap), valid PKZIP
 *      Local/Central/EOCD headers, and RFC 1951 DEFLATE compression ratios.
 *   3. Powered-off mode gracefully omits state.snap while still packaging the
 *      diagnostic bundle (5 entries).
 *   4. Live debug_ctl "bug-report <path>" command succeeds and emits a valid .zip.
 */

#include "emu_os.h"
#include "ivory_bug_report.h"
#include "ivory_core_api.h"
#include "ivory_emu.h"
#include "ivory_script.h"
#include "ivory_serial_host.h"
#include "ivory_snapshot.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint16_t rd_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_le32(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

typedef struct ZipCheckSummary {
    uint16_t entry_count;
    bool     has_readme;
    bool     has_report;
    bool     has_config;
    bool     has_screen;
    bool     has_nvram;
    bool     has_snap;
    bool     screen_deflated;
    bool     snap_deflated;
    uint32_t screen_uncomp;
    uint32_t screen_comp;
    uint32_t snap_uncomp;
    uint32_t snap_comp;
} ZipCheckSummary;

static void verify_zip_structure(const char *path, ZipCheckSummary *out) {
    memset(out, 0, sizeof(*out));
    FILE *fp = fopen(path, "rb");
    assert(fp != NULL);
    assert(fseek(fp, 0, SEEK_END) == 0);
    long fsz = ftell(fp);
    if (fsz < 22 || (uint64_t)fsz > (uint64_t)SIZE_MAX / 2U) {
        abort();
    }
    assert(fseek(fp, 0, SEEK_SET) == 0);

    size_t sz = (size_t)fsz;
    uint8_t *buf = (uint8_t *)malloc(sz);
    assert(buf != NULL);
    assert(fread(buf, 1U, sz, fp) == sz);
    fclose(fp);

    /* EOCD at tail (no archive comment) */
    const uint8_t *eocd = buf + (sz - 22U);
    assert(rd_le32(eocd + 0) == UINT32_C(0x06054B50));
    uint16_t n_entries = rd_le16(eocd + 10);
    uint32_t cd_size = rd_le32(eocd + 12);
    uint32_t cd_off = rd_le32(eocd + 16);
    assert(cd_off + cd_size == sz - 22U);
    out->entry_count = n_entries;

    size_t pos = cd_off;
    for (uint16_t i = 0U; i < n_entries; i++) {
        assert(pos + 46U <= cd_off + cd_size);
        const uint8_t *cd = buf + pos;
        assert(rd_le32(cd + 0) == UINT32_C(0x02014B50));
        uint16_t method = rd_le16(cd + 10);
        uint32_t comp_sz = rd_le32(cd + 20);
        uint32_t uncomp_sz = rd_le32(cd + 24);
        uint16_t name_len = rd_le16(cd + 28);
        uint16_t extra_len = rd_le16(cd + 30);
        uint16_t comment_len = rd_le16(cd + 32);
        uint32_t lfh_off = rd_le32(cd + 42);
        assert(method == 0U || method == 8U);
        assert(pos + 46U + name_len <= cd_off + cd_size);

        char name[256];
        size_t clen = (name_len < sizeof(name) - 1U) ? name_len : (sizeof(name) - 1U);
        memcpy(name, cd + 46, clen);
        name[clen] = '\0';

        /* Verify matching Local File Header */
        assert(lfh_off + 30U + name_len + comp_sz <= cd_off);
        const uint8_t *lfh = buf + lfh_off;
        assert(rd_le32(lfh + 0) == UINT32_C(0x04034B50));
        assert(rd_le16(lfh + 8) == method);
        assert(rd_le32(lfh + 18) == comp_sz);
        assert(rd_le32(lfh + 22) == uncomp_sz);
        assert(rd_le16(lfh + 26) == name_len);
        assert(memcmp(lfh + 30, cd + 46, name_len) == 0);

        if (strstr(name, "/README.txt")) {
            out->has_readme = true;
            assert(uncomp_sz > 100U);
        } else if (strstr(name, "/report.txt")) {
            out->has_report = true;
            assert(uncomp_sz > 500U);
        } else if (strstr(name, "/config.scm")) {
            out->has_config = true;
            assert(uncomp_sz > 100U);
        } else if (strstr(name, "/screen.ppm")) {
            out->has_screen = true;
            out->screen_deflated = (method == 8U);
            out->screen_uncomp = uncomp_sz;
            out->screen_comp = comp_sz;
            assert(uncomp_sz > 100000U);
            assert(comp_sz < uncomp_sz / 4U);
        } else if (strstr(name, "/nvram.bin")) {
            out->has_nvram = true;
            assert(uncomp_sz == MK48T02_SIZE_BYTES);
        } else if (strstr(name, "/state.snap")) {
            out->has_snap = true;
            out->snap_deflated = (method == 8U);
            out->snap_uncomp = uncomp_sz;
            out->snap_comp = comp_sz;
            assert(uncomp_sz > 1000U);
            assert(comp_sz < uncomp_sz);
        }

        pos += 46U + name_len + extra_len + comment_len;
    }
    assert(pos == cd_off + cd_size);
    free(buf);
}

typedef struct CapSink {
    char   buf[2048];
    size_t len;
} CapSink;

static bool cap_sink_write(void *ctx, const char *s, size_t n) {
    CapSink *cs = (CapSink *)ctx;
    size_t avail = (cs->len < sizeof(cs->buf) - 1U) ? (sizeof(cs->buf) - 1U - cs->len) : 0U;
    size_t copy = (n < avail) ? n : avail;
    if (copy > 0U) {
        memcpy(cs->buf + cs->len, s, copy);
        cs->len += copy;
        cs->buf[cs->len] = '\0';
    }
    return true;
}

int main(void) {
    /* 1. Default filename format */
    char def_name[128];
    ivory_bug_report_default_filename(def_name, sizeof(def_name));
    assert(strncmp(def_name, "ivory-bug-report-", 17) == 0);
    assert(strlen(def_name) == strlen("ivory-bug-report-YYYYMMDD-HHMMSS.zip"));
    assert(strcmp(def_name + strlen(def_name) - 4, ".zip") == 0);
    printf("PASS: test_default_filename (%s)\n", def_name);

    /* Load real libivory_core so snapshot + peek paths are exercised end-to-end */
    IvoryCoreLoader core;
    memset(&core, 0, sizeof(core));
    char core_err[256] = "";
    assert(ivory_core_loader_open(&core, NULL, core_err, sizeof(core_err)) == IVORY_OK);
    const IvoryCoreApi *api = core.api;
    assert(api != NULL);

    MerlinBoard *board = (MerlinBoard *)emu_aligned_alloc(4096U, sizeof(MerlinBoard));
    IvoryMem *mem = (IvoryMem *)emu_aligned_alloc(4096U, sizeof(IvoryMem));
    IvoryCpu *cpu = (IvoryCpu *)emu_aligned_alloc(4096U, sizeof(IvoryCpu));
    assert(board && mem && cpu);

    api->merlin_init(board, true);
    assert(api->ivory_mem_init(mem, UINT32_C(1048576), board) == IVORY_OK);
    api->ivory_boot_comm_init_xl1200(mem);
    api->ivory_cpu_init(cpu, mem);
    api->ivory_cpu_reset(cpu, UINT32_C(0xF8001000));

    /* Paint deterministic state into RAM, VRAM, NVRAM, CPU */
    mem->ram[0x1000].raw = 0U;
    mem->ram[0x1000].q.cdr_code = IVORY_CDR_NEXT;
    mem->ram[0x1000].q.data_type = DTP_FIXNUM;
    mem->ram[0x1000].q.pointer = UINT32_C(0x12345678);
    mem->vram[100].raw = 0U;
    mem->vram[100].q.cdr_code = IVORY_CDR_NEXT;
    mem->vram[100].q.data_type = DTP_FIXNUM;
    mem->vram[100].q.pointer = UINT32_C(0xAAAA5555);
    board->console.video_ctrl = 0x02U; /* ENABLE */
    board->leds = 0x05U;
    board->nvram.ram[0x20] = 0x08U;
    board->nvram.ram[0x21] = 0x00U;
    board->nvram.ram[0x22] = 0x05U;
    cpu->instr_count = 4242U;
    cpu->last_trap = (IvoryTrapVector)05101;
    snprintf(cpu->error_msg, sizeof(cpu->error_msg), "synthetic test halt message");

    IvoryCheckpointStore ckpts;
    assert(ivory_ckpt_init(&ckpts, mem->ram_words, mem->vram_words) == IVORY_OK);

    Xl1200SerialHost serial_host;
    serial_host_init(&serial_host);

    DebugCtlServer dbg;
    debug_ctl_init(&dbg);
    dbg.core = &core;
    dbg.ckpts = &ckpts;
    dbg.serial_host = &serial_host;
    dbg.powered_off = false;
    dbg.paused = true;
    dbg.boot_rom_path = "/home/secretuser/private-roms/115988-e.bin";

    EmuMachineConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.ram_mw = 8U;
    cfg.realtime_clock = true;
    cfg.overscan_trim = true;
    cfg.identity.main_serial = 1200U;
    cfg.identity.main_mfg_days = 3650U;
    cfg.identity.io0_serial = 1200U;
    cfg.identity.io0_part_number = 170082U;
    snprintf(cfg.name, sizeof(cfg.name), "Beta XL1200");
    snprintf(cfg.rom_path, sizeof(cfg.rom_path), "/home/secretuser/private-roms/115988-e.bin");
    snprintf(cfg.rom_hi_path, sizeof(cfg.rom_hi_path), "/home/secretuser/private-roms/115989-e.bin");
    cfg.scsi[0].kind = SCSI_DEV_DISK;
    snprintf(cfg.scsi[0].path, sizeof(cfg.scsi[0].path), "/home/secretuser/disks/genera-sys.dsk");
    cfg.scsi[0].overlay_enabled = true;

    char tmp_dir[256];
    assert(emu_temp_dir(tmp_dir, sizeof(tmp_dir)));
    char zip_full[512];
    char zip_off[512];
    char zip_ipc[512];
    snprintf(zip_full, sizeof(zip_full), "%s/ivory_test_br_full_%u.zip", tmp_dir, (unsigned)emu_pid());
    snprintf(zip_off, sizeof(zip_off), "%s/ivory_test_br_off_%u.zip", tmp_dir, (unsigned)emu_pid());
    snprintf(zip_ipc, sizeof(zip_ipc), "%s/ivory_test_br_ipc_%u.zip", tmp_dir, (unsigned)emu_pid());

    /* 2. Full bug report archive (powered on -> 6 entries including state.snap) */
    IvoryBugReportParams brp;
    memset(&brp, 0, sizeof(brp));
    brp.cfg = &cfg;
    brp.active_cfg_path = "/home/secretuser/xl1200.scm";
    brp.dbg = &dbg;
    brp.serial_host = &serial_host;
    brp.ckpts = &ckpts;
    brp.cpu = cpu;
    brp.mem = mem;
    brp.board = board;
    brp.api = api;
    brp.include_snapshot = true;

    char err[256] = "";
    assert(ivory_bug_report_save_zip(zip_full, &brp, err, sizeof(err)) == IVORY_OK);

    ZipCheckSummary sum;
    verify_zip_structure(zip_full, &sum);
    assert(sum.entry_count == 6U);
    assert(sum.has_readme && sum.has_report && sum.has_config &&
           sum.has_screen && sum.has_nvram && sum.has_snap);
    assert(sum.screen_deflated && sum.snap_deflated);
    printf("PASS: test_full_bug_report_zip (6 entries, screen %u->%uB, snap %u->%uB)\n",
           sum.screen_uncomp, sum.screen_comp, sum.snap_uncomp, sum.snap_comp);

    /* 3. Powered-off archive omits state.snap cleanly (5 entries) */
    dbg.powered_off = true;
    assert(ivory_bug_report_save_zip(zip_off, &brp, err, sizeof(err)) == IVORY_OK);
    verify_zip_structure(zip_off, &sum);
    assert(sum.entry_count == 5U);
    assert(sum.has_readme && sum.has_report && sum.has_config &&
           sum.has_screen && sum.has_nvram && !sum.has_snap);
    printf("PASS: test_powered_off_bug_report_zip (5 entries, no state.snap)\n");

    /* 4. Live debug_ctl "bug-report <path>" command */
    dbg.powered_off = false;
    CapSink cs;
    memset(&cs, 0, sizeof(cs));
    DebugCtlSink sink = { cap_sink_write, &cs };
    char cmd[600];
    snprintf(cmd, sizeof(cmd), "bug-report %s", zip_ipc);
    assert(debug_ctl_exec(&dbg, &sink, cmd, cpu, board, mem, false, true));
    assert(strncmp(cs.buf, "OK bug-report path=", 19) == 0);
    verify_zip_structure(zip_ipc, &sum);
    assert(sum.entry_count == 5U); /* debug_ctl has no EmuMachineConfig -> no config.scm */
    assert(sum.has_readme && sum.has_report && sum.has_screen && sum.has_nvram && sum.has_snap);
    printf("PASS: test_debug_ctl_bug_report_cmd (5 entries)\n");

    (void)emu_unlink_file(zip_full);
    (void)emu_unlink_file(zip_off);
    (void)emu_unlink_file(zip_ipc);

    serial_host_destroy(&serial_host);
    ivory_ckpt_destroy(&ckpts);
    api->ivory_mem_destroy(mem);
    emu_aligned_free(cpu);
    emu_aligned_free(mem);
    emu_aligned_free(board);
    ivory_core_loader_close(&core);

    printf("ALL BUG REPORT TESTS PASSED\n");
    return 0;
}
