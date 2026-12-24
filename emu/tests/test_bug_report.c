/*
 * SPDX-License-Identifier: MIT
 *
 * test_bug_report.c — Unit tests for directory-based beta bug report bundle
 *
 * Verifies:
 *   1. Timestamped default directory name format ("ivory-bug-report-YYYYMMDD-HHMMSS").
 *   2. Full bundle export with loaded libivory_core (README.txt, report.txt,
 *      redacted config.scm without host directory prefixes, screen.ppm,
 *      nvram.bin, state.snap).
 *   3. Powered-off mode gracefully omits state.snap.
 *   4. Live debug_ctl "bug-report <dir>" command succeeds.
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

static bool file_exists_nonempty(const char *dir, const char *name, size_t *out_sz) {
    char path[1024];
    int n = snprintf(path, sizeof(path), "%s/%s", dir, name);
    if (n <= 0 || (size_t)n >= sizeof(path)) {
        return false;
    }
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return false;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return false;
    }
    long sz = ftell(fp);
    fclose(fp);
    if (out_sz) {
        *out_sz = (sz > 0) ? (size_t)sz : 0U;
    }
    return sz > 0;
}

static void remove_bundle_files(const char *dir) {
    static const char *const names[] = {
        "README.txt", "report.txt", "config.scm", "screen.ppm", "nvram.bin", "state.snap"
    };
    char path[1024];
    for (size_t i = 0U; i < sizeof(names) / sizeof(names[0]); i++) {
        snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        (void)emu_unlink_file(path);
    }
}

typedef struct CapSink {
    char   buf[2048];
    size_t len;
} CapSink;

static bool cap_sink_write(void *ctx, const char *data, size_t len) {
    CapSink *cs = (CapSink *)ctx;
    if (cs && data && len > 0U) {
        size_t space = sizeof(cs->buf) - 1U - cs->len;
        size_t take = (len < space) ? len : space;
        memcpy(cs->buf + cs->len, data, take);
        cs->len += take;
        cs->buf[cs->len] = '\0';
    }
    return true;
}

int main(void) {
    /* 1. Default directory name format */
    char def_name[128];
    ivory_bug_report_default_filename(def_name, sizeof(def_name));
    assert(strncmp(def_name, "ivory-bug-report-", 17) == 0);
    assert(strlen(def_name) == strlen("ivory-bug-report-YYYYMMDD-HHMMSS"));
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

    mem->ram[0x1000].raw = 0U;
    mem->ram[0x1000].q.cdr_code = IVORY_CDR_NEXT;
    mem->ram[0x1000].q.data_type = DTP_FIXNUM;
    mem->ram[0x1000].q.pointer = UINT32_C(0x12345678);
    mem->vram[100].raw = 0U;
    mem->vram[100].q.cdr_code = IVORY_CDR_NEXT;
    mem->vram[100].q.data_type = DTP_FIXNUM;
    mem->vram[100].q.pointer = UINT32_C(0xAAAA5555);
    board->console.video_ctrl = 0x02U;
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
    emu_machine_config_init_defaults(&cfg);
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
    char dir_full[512];
    char dir_off[512];
    char dir_ipc[512];
    snprintf(dir_full, sizeof(dir_full), "%s/ivory_test_br_full_%u", tmp_dir, (unsigned)emu_pid());
    snprintf(dir_off, sizeof(dir_off), "%s/ivory_test_br_off_%u", tmp_dir, (unsigned)emu_pid());
    snprintf(dir_ipc, sizeof(dir_ipc), "%s/ivory_test_br_ipc_%u", tmp_dir, (unsigned)emu_pid());

    /* 2. Full bug report directory (powered on -> 6 files including state.snap) */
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
    assert(ivory_bug_report_save_dir(dir_full, &brp, err, sizeof(err)) == IVORY_OK);

    size_t sz_rep = 0U, sz_scr = 0U, sz_snp = 0U;
    assert(file_exists_nonempty(dir_full, "README.txt", NULL));
    assert(file_exists_nonempty(dir_full, "report.txt", &sz_rep));
    assert(file_exists_nonempty(dir_full, "config.scm", NULL));
    assert(file_exists_nonempty(dir_full, "screen.ppm", &sz_scr));
    assert(file_exists_nonempty(dir_full, "nvram.bin", NULL));
    assert(file_exists_nonempty(dir_full, "state.snap", &sz_snp));

    /* Verify config.scm redacts local directories (Bug E fix) */
    {
        char cpath[600];
        snprintf(cpath, sizeof(cpath), "%s/config.scm", dir_full);
        FILE *cf = fopen(cpath, "rb");
        assert(cf != NULL);
        char cbuf[8192];
        size_t got = fread(cbuf, 1U, sizeof(cbuf) - 1U, cf);
        fclose(cf);
        cbuf[got] = '\0';
        assert(strstr(cbuf, "115988-e.bin") != NULL);
        assert(strstr(cbuf, "genera-sys.dsk") != NULL);
        assert(strstr(cbuf, "/home/secretuser/") == NULL);
    }
    printf("PASS: test_full_bug_report_dir (6 files, report=%zuB, screen=%zuB, snap=%zuB)\n",
           sz_rep, sz_scr, sz_snp);

    /* 3. Powered-off bundle omits state.snap cleanly (5 files) */
    dbg.powered_off = true;
    assert(ivory_bug_report_save_dir(dir_off, &brp, err, sizeof(err)) == IVORY_OK);
    assert(file_exists_nonempty(dir_off, "README.txt", NULL));
    assert(file_exists_nonempty(dir_off, "report.txt", NULL));
    assert(file_exists_nonempty(dir_off, "config.scm", NULL));
    assert(file_exists_nonempty(dir_off, "screen.ppm", NULL));
    assert(file_exists_nonempty(dir_off, "nvram.bin", NULL));
    assert(!file_exists_nonempty(dir_off, "state.snap", NULL));
    printf("PASS: test_powered_off_bug_report_dir (5 files, no state.snap)\n");

    /* 4. Live debug_ctl "bug-report <dir>" command */
    dbg.powered_off = false;
    CapSink cs;
    memset(&cs, 0, sizeof(cs));
    DebugCtlSink sink = { cap_sink_write, &cs };
    char cmd[600];
    snprintf(cmd, sizeof(cmd), "bug-report %s", dir_ipc);
    assert(debug_ctl_exec(&dbg, &sink, cmd, cpu, board, mem, false, true));
    assert(strncmp(cs.buf, "OK bug-report path=", 19) == 0);
    assert(file_exists_nonempty(dir_ipc, "README.txt", NULL));
    assert(file_exists_nonempty(dir_ipc, "report.txt", NULL));
    assert(file_exists_nonempty(dir_ipc, "screen.ppm", NULL));
    assert(file_exists_nonempty(dir_ipc, "nvram.bin", NULL));
    assert(file_exists_nonempty(dir_ipc, "state.snap", NULL));
    printf("PASS: test_debug_ctl_bug_report_cmd (5 files)\n");

    remove_bundle_files(dir_full);
    remove_bundle_files(dir_off);
    remove_bundle_files(dir_ipc);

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
