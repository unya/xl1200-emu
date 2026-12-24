/*
 * SPDX-License-Identifier: MIT
 *
 * test_s7_config.c — Portable Unit & Integration Tests for s7 Config & Workbench
 *
 * Exercises:
 *   1. (define-machine ...) hardware identity, relative path resolution, SCSI,
 *      net, serial, ckpt, and survival across cold (emu/power-reset #t).
 *   2. Non-destructive byte-span emu_script_save_machine_config() preserving
 *      comments, nested #|...|# blocks, string literals, user helpers, and
 *      (define-action ...) forms.
 *   3. (define-action ...), emu_script_action_{count,get}, run_action, and
 *      trigger_hotkey.
 *   4. 40-bit (emu/vma ...), (emu/pma ...), (emu/word ...), (with-paused-cpu),
 *      (emu/cmd ...), and pure-Scheme call/cc cooperative scheduler with
 *      cycle-exact script_step_ceiling.
 *   5. Event hooks (on-boot, on-break, on-watch, on-halt).
 *
 * Portable C11; runs identically on POSIX/Linux and MinGW-w64/Wine.
 */

#include "emu_os.h"
#include "emu_io.h"
#include "ivory_audio.h"
#include "ivory_core_api.h"
#include "ivory_emu.h"
#include "ivory_script.h"
#include "ivory_serial_host.h"
#include "ivory_snapshot.h"
#include "test_rom_fixture.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

#define ASSERT_TRUE(cond, msg)                                                 \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg));  \
            return 1;                                                          \
        }                                                                      \
    } while (0)

static bool path_exists(const char *path) {
#if defined(_WIN32)
    return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
#else
    struct stat st;
    return stat(path, &st) == 0;
#endif
}

static const char *resolve_core_lib_path(void) {
    static const char *const candidates[] = {
        "build/" IVORY_CORE_FILENAME,
        "build-win/" IVORY_CORE_FILENAME,
        "emu/build/" IVORY_CORE_FILENAME,
        "emu/build-win/" IVORY_CORE_FILENAME,
        "./" IVORY_CORE_FILENAME
    };
    for (size_t i = 0U; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
        if (path_exists(candidates[i])) {
            return candidates[i];
        }
    }
    return NULL;
}


typedef struct TestHostCtx {
    IvoryCoreLoader *core;
    bool             async_mode;
    bool             paused_mirror;
    uint32_t         wake_count;
} TestHostCtx;

static const IvoryCoreApi *test_get_api(void *ctx) {
    TestHostCtx *th = (TestHostCtx *)ctx;
    return (th && th->core) ? th->core->api : NULL;
}

static bool test_is_running(void *ctx) {
    TestHostCtx *th = (TestHostCtx *)ctx;
    return th ? th->async_mode : false;
}

static void test_set_paused(void *ctx, bool paused) {
    TestHostCtx *th = (TestHostCtx *)ctx;
    if (th) {
        th->paused_mirror = paused;
    }
}

static void test_request_wake(void *ctx) {
    TestHostCtx *th = (TestHostCtx *)ctx;
    if (th) {
        th->wake_count++;
    }
}

static char *read_entire_file(const char *path, size_t *out_len) {
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return NULL;
    }
    if (emu_fseek64(fp, 0U, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    int64_t sz = emu_ftell64(fp);
    if (sz < 0 || (uint64_t)sz >= (uint64_t)SIZE_MAX / 2U || emu_fseek64(fp, 0U, SEEK_SET) != 0) {
        fclose(fp);
        return NULL;
    }
    size_t len = (size_t)sz;
    char *buf = (char *)malloc(len + 1U);
    if (!buf) {
        fclose(fp);
        return NULL;
    }
    if (len > 0U && fread(buf, 1U, len, fp) != len) {
        free(buf);
        fclose(fp);
        return NULL;
    }
    buf[len] = '\0';
    fclose(fp);
    if (out_len) {
        *out_len = len;
    }
    return buf;
}

int main(void) {
    char rom_lo[512];
    char rom_hi[512];
    bool have_rom = test_find_fep330_rom(rom_lo, sizeof(rom_lo), rom_hi, sizeof(rom_hi));
    const char *rom_path = rom_lo;
    const char *rom_hi_path = (rom_hi[0] != '\0') ? rom_hi : NULL;

    const char *so_path = resolve_core_lib_path();
    IvoryCoreLoader core_loader;
    char core_err[256] = {0};
    ASSERT_TRUE(ivory_core_loader_open(&core_loader, so_path, core_err, sizeof(core_err)) == IVORY_OK,
                "ivory_core_loader_open failed");
    const IvoryCoreApi *api = core_loader.api;
    ASSERT_TRUE(api != NULL, "core API is NULL");

    MerlinBoard *board = (MerlinBoard *)emu_aligned_alloc(4096U, sizeof(*board));
    IvoryMem *mem = (IvoryMem *)emu_aligned_alloc(4096U, sizeof(*mem));
    IvoryCpu *cpu = (IvoryCpu *)emu_aligned_alloc(4096U, sizeof(*cpu));
    ASSERT_TRUE(board && mem && cpu, "OOM allocating aligned emulator state");

    char tmp_dir[256];
    emu_temp_dir(tmp_dir, sizeof(tmp_dir));
    uint32_t pid = emu_pid();

    char scm_path[512];
    char nvram_path[512];
    snprintf(scm_path, sizeof(scm_path), "%s/ivory_test_s7_%u.scm", tmp_dir, pid);
    snprintf(nvram_path, sizeof(nvram_path), "%s/ivory_test_s7_%u.nvram", tmp_dir, pid);
    (void)emu_unlink_file(scm_path);
    (void)emu_unlink_file(nvram_path);

    /* 1. Write test .scm with comments, block comments, string traps, define-machine & define-action */
    {
        FILE *fp = fopen(scm_path, "wb");
        ASSERT_TRUE(fp != NULL, "failed to create temp .scm");
        fprintf(fp,
                ";;; Leading user comment (define-machine :serial 1)\n"
                "#| Block comment (define-machine :serial 2) |#\n"
                "(define *ignored-str* \"(define-machine :serial 3)\")\n"
                "(define *act-ran* 0)\n"
                "(define (user-helper x) (+ x 41))\n\n"
                "(define-machine\n"
                "  :name       \"Test XL1200\"\n"
                "  :serial     12042\n"
                "  :mfg-days   4123\n"
                "  :io-serial  54321\n"
                "  :io-part    170082\n"
                "  :io-rev     '(2 3 4)\n"
                "  :monitor    :sony\n"
                "  :mac        \"08:00:05:12:34:56\"\n"
                "  :nvram      \"ivory_test_s7_%u.nvram\"\n"
                "  :rtc-offset (emu/rtc-year 1993)\n"
                "  :ram-mw     8\n"
                "  :rom        '(\"split-115988.bin\" \"split-115989.bin\")\n"
                "  :autostart  #t\n"
                "  :vme-univision #t\n"
                "  :univision-size '(1152 880)\n"
                "  :vme-ivpv   #t\n"
                "  :audio      #f\n"
                "  :audio-volume 42\n"
                "  :clock      :deterministic\n"
                "  :idle-yield #f\n"
                "  :overscan   :full\n"
                "  :keymap     :sun-type-4\n"
                "  :mouse-mode :relative\n"
                "  :scsi       '((4 :cdrom \"fake_cd.iso\")\n"
                "                (0 :disk  \"fake_dsk.raw\" :mode :overlay :overlay \"fake_dsk.ovl\"))\n"
                "  :net        '(:mode :user :cidr \"10.0.9.0/24\"\n"
                "                :hostfwd (\"tcp:127.0.0.1:2323-:23\"))\n"
                "  :serial-a   '(:mode :none)\n"
                "  :serial-b   '(:mode :tcp-listen :addr \"[::1]:4210\")\n"
                "  :debug-local #f\n"
                "  :debug-tcp  \"127.0.0.1:0\"\n"
                "  :ckpt       '(:interval 1000 :max 8 :ttl 60))\n\n"
                "(define-action test-act (:label \"Test Act\" :menu \"Tools\" :hotkey \"Ctrl+F5\")\n"
                "  (set! *act-ran* (+ *act-ran* 1)))\n",
                pid);
        fclose(fp);
    }

    EmuMachineConfig mcfg;
    emu_machine_config_init_defaults(&mcfg);

    uint64_t step_ceiling = UINT64_MAX;
    uint32_t pending_hooks = 0U;
    TestHostCtx th = {
        .core = &core_loader,
        .async_mode = false,
        .paused_mirror = false,
        .wake_count = 0U
    };

    EmuScriptHost host;
    memset(&host, 0, sizeof(host));
    host.cfg = &mcfg;
    host.get_api = test_get_api;
    host.is_running = test_is_running;
    host.set_paused = test_set_paused;
    host.request_wake = test_request_wake;
    host.script_step_ceiling = &step_ceiling;
    host.pending_hooks = &pending_hooks;
    host.host_ctx = &th;

    char err[512] = {0};
    char out[2048] = {0};
    EmuScriptCtx *sc = emu_script_create(&host, err, sizeof(err));
    ASSERT_TRUE(sc != NULL, "emu_script_create failed");

    ASSERT_TRUE(emu_script_eval_file(sc, scm_path, err, sizeof(err)), err);
    ASSERT_TRUE(mcfg.has_machine_def, "has_machine_def not set");
    ASSERT_TRUE(strcmp(mcfg.name, "Test XL1200") == 0, "machine name mismatch");
    ASSERT_TRUE(mcfg.identity.main_serial == 12042U, "main_serial mismatch");
    ASSERT_TRUE(mcfg.identity.main_mfg_days == 4123U, "main_mfg_days mismatch");
    ASSERT_TRUE(mcfg.identity.io0_serial == 54321U, "io0_serial mismatch");
    ASSERT_TRUE(mcfg.identity.io0_part_number == 170082U, "io0_part_number mismatch");
    ASSERT_TRUE(mcfg.identity.io0_mfg_rev == 2U && mcfg.identity.io0_func_rev == 3U &&
                mcfg.identity.io0_minor_rev == 4U, "io0_rev mismatch");
    ASSERT_TRUE(mcfg.identity.monitor_type == 1U, "monitor_type mismatch");
    ASSERT_TRUE(mcfg.has_custom_mac &&
                mcfg.identity.mac_addr[0] == 0x08U &&
                mcfg.identity.mac_addr[3] == 0x12U &&
                mcfg.identity.mac_addr[5] == 0x56U, "mac_addr mismatch");
    ASSERT_TRUE(mcfg.identity.update_rtc_offset && mcfg.identity.rtc_offset_sec < 0,
                "rtc_offset_sec for 1993 should be negative");
    ASSERT_TRUE(strcmp(mcfg.nvram_path, nvram_path) == 0,
                "nvram_path should resolve relative to .scm dir");
    ASSERT_TRUE(mcfg.ram_mw == 8U, "ram_mw mismatch");
    {
        char want_lo[600];
        char want_hi[600];
        snprintf(want_lo, sizeof(want_lo), "%s/split-115988.bin", tmp_dir);
        snprintf(want_hi, sizeof(want_hi), "%s/split-115989.bin", tmp_dir);
        ASSERT_TRUE(strcmp(mcfg.rom_path, want_lo) == 0 && strcmp(mcfg.rom_hi_path, want_hi) == 0,
                    ":rom (low high) list should resolve both chips relative to .scm dir");
        ASSERT_TRUE(mcfg.autostart, ":autostart #t not parsed");
        ASSERT_TRUE(mcfg.vme_univision && mcfg.univision_width == 1152U &&
                    mcfg.univision_height == 880U && mcfg.vme_ivpv,
                    ":vme-univision / :univision-size / :vme-ivpv not parsed");
        ASSERT_TRUE(!mcfg.audio_enabled && mcfg.audio_volume == 42U,
                    ":audio / :audio-volume not parsed");
    }
    ASSERT_TRUE(!mcfg.realtime_clock && mcfg.clock_pref == EMU_CLOCK_DETERMINISTIC, "clock mismatch");
    ASSERT_TRUE(!mcfg.idle_yield, "idle_yield mismatch");
    ASSERT_TRUE(!mcfg.overscan_trim, "overscan_trim mismatch");
    ASSERT_TRUE(mcfg.keymap_id == (uint32_t)IVORY_KEYMAP_SUN_TYPE4, "keymap_id mismatch");
    ASSERT_TRUE(!mcfg.mouse_capture, "mouse_capture mismatch");
    ASSERT_TRUE(mcfg.scsi[4].kind == SCSI_DEV_CDROM, "scsi[4] kind mismatch");
    ASSERT_TRUE(mcfg.scsi[0].kind == SCSI_DEV_DISK && mcfg.scsi[0].overlay_enabled &&
                strstr(mcfg.scsi[0].overlay_path, "fake_dsk.ovl") != NULL,
                "scsi[0] overlay mismatch");
    ASSERT_TRUE(mcfg.net_mode == ETH_BACKEND_USER &&
                strcmp(mcfg.net_cidr, "10.0.9.0/24") == 0 &&
                mcfg.num_hostfwds == 1U &&
                strcmp(mcfg.hostfwds[0], "tcp:127.0.0.1:2323-:23") == 0,
                "net config mismatch");
    ASSERT_TRUE(strcmp(mcfg.serial_a, "none") == 0 &&
                strcmp(mcfg.serial_b, "tcp-listen:[::1]:4210") == 0,
                "serial config mismatch");
    ASSERT_TRUE(!mcfg.debug_local && strcmp(mcfg.debug_tcp, "127.0.0.1:0") == 0,
                "debug IPC config mismatch");
    ASSERT_TRUE(mcfg.ckpt_interval == 1000U && mcfg.ckpt_max == 8U && mcfg.ckpt_ttl == 60U,
                "ckpt config mismatch");

    /* Check actions & hotkey */
    ASSERT_TRUE(emu_script_action_count(sc) == 1U, "expected 1 registered action");
    EmuScriptAction act;
    ASSERT_TRUE(emu_script_action_get(sc, 0U, &act), "action_get failed");
    ASSERT_TRUE(strcmp(act.sym, "test-act") == 0 &&
                strcmp(act.label, "Test Act") == 0 &&
                strcmp(act.menu, "Tools") == 0 &&
                strcmp(act.hotkey, "Ctrl+F5") == 0, "action metadata mismatch");
    ASSERT_TRUE(emu_script_run_action(sc, "test-act", err, sizeof(err)), "run_action failed");
    ASSERT_TRUE(emu_script_trigger_hotkey(sc, "ctrl+f5", err, sizeof(err)), "trigger_hotkey failed");
    ASSERT_TRUE(emu_script_eval_string(sc, "*act-ran*", NULL, out, sizeof(out), err, sizeof(err)),
                "eval *act-ran* failed");
    ASSERT_TRUE(strcmp(out, "2") == 0, "*act-ran* should equal 2");

    /* 1b. Save Config round-trips the split ROM list form and :autostart */
    {
        char rt_path[600];
        snprintf(rt_path, sizeof(rt_path), "%s/ivory_test_s7_rt_%u.scm", tmp_dir, pid);
        (void)emu_unlink_file(rt_path);
        ASSERT_TRUE(emu_script_save_machine_config(&mcfg, rt_path, err, sizeof(err)), err);
        size_t rt_len = 0U;
        char *rt_txt = read_entire_file(rt_path, &rt_len);
        ASSERT_TRUE(rt_txt != NULL && strstr(rt_txt, ":rom          '(\"") != NULL &&
                    strstr(rt_txt, ":autostart    #t") != NULL &&
                    strstr(rt_txt, ":vme-univision #t") != NULL &&
                    strstr(rt_txt, ":univision-size '(1152 880)") != NULL &&
                    strstr(rt_txt, ":vme-ivpv     #t") != NULL &&
                    strstr(rt_txt, ":audio        #f") != NULL &&
                    strstr(rt_txt, ":audio-volume 42") != NULL,
                    "saved config must serialize :rom list, :autostart, :vme-univision, :univision-size, :vme-ivpv, :audio, :audio-volume");
        free(rt_txt);
        EmuMachineConfig mrt;
        emu_machine_config_init_defaults(&mrt);
        EmuScriptHost host_rt = host;
        host_rt.cfg = &mrt;
        EmuScriptCtx *sc_rt = emu_script_create(&host_rt, err, sizeof(err));
        ASSERT_TRUE(sc_rt != NULL, "emu_script_create (round-trip) failed");
        ASSERT_TRUE(emu_script_eval_file(sc_rt, rt_path, err, sizeof(err)), err);
        ASSERT_TRUE(strcmp(mrt.rom_path, mcfg.rom_path) == 0 &&
                    strcmp(mrt.rom_hi_path, mcfg.rom_hi_path) == 0 && mrt.autostart &&
                    mrt.vme_univision && mrt.univision_width == 1152U &&
                    mrt.univision_height == 880U && mrt.vme_ivpv &&
                    !mrt.audio_enabled && mrt.audio_volume == 42U,
                    "split ROM / autostart / VME cards / audio did not round-trip");
        emu_script_destroy(sc_rt);
        (void)emu_unlink_file(rt_path);
        printf("PASS: split ROM config list form + autostart round-trip\n");
    }

    /* 1c. Drive presets, preset FEPFS/blank creation, and SIMH tape creation from s7 */
    {
        char p_xt[512], p_mx[512], p_tap[512];
        snprintf(p_xt, sizeof(p_xt), "%s/ivory_s7_xt_%u.raw", tmp_dir, pid);
        snprintf(p_mx, sizeof(p_mx), "%s/ivory_s7_mx_%u.raw", tmp_dir, pid);
        snprintf(p_tap, sizeof(p_tap), "%s/ivory_s7_tp_%u.tap", tmp_dir, pid);
        for (char *ch = p_xt; *ch; ch++) { if (*ch == '\\') *ch = '/'; }
        for (char *ch = p_mx; *ch; ch++) { if (*ch == '\\') *ch = '/'; }
        for (char *ch = p_tap; *ch; ch++) { if (*ch == '\\') *ch = '/'; }
        (void)emu_unlink_file(p_xt);
        (void)emu_unlink_file(p_mx);
        (void)emu_unlink_file(p_tap);

        char expr[4096];
        snprintf(expr, sizeof(expr),
                 "(let ((ps (emu/drive-presets)))"
                 "  (and (= (length ps) 10)"
                 "       (emu/fep-create \"%s\" \"xt8760e\")"
                 "       (emu/disk-create-blank \"%s\" \"maxtor4000s\")"
                 "       (emu/tape-create \"%s\")"
                 "       (let ((xi (emu/fep-info \"%s\"))"
                 "             (mi (emu/fep-info \"%s\"))"
                 "             (ti (emu/fep-info \"%s\")))"
                 "         (and (eq? (cadr (memq :format xi)) :xl1200-fepfs)"
                 "              (= (cadr (memq :total-pages xi)) 563040)"
                 "              (eq? (cadr (memq :format mi)) :blank-1280b)"
                 "              (= (cadr (memq :total-pages mi)) 984672)"
                 "              (eq? (cadr (memq :format ti)) :simh-tap)))))",
                 p_xt, p_mx, p_tap, p_xt, p_mx, p_tap);
        ASSERT_TRUE(emu_script_eval_string(sc, expr, NULL, out, sizeof(out), err, sizeof(err)), err);
        ASSERT_TRUE(strcmp(out, "#t") == 0,
                    "s7 emu/drive-presets / fep-create / disk-create-blank / tape-create failed");

        (void)emu_unlink_file(p_xt);
        (void)emu_unlink_file(p_mx);
        (void)emu_unlink_file(p_tap);
        printf("PASS: s7 drive presets, preset disk creation, and tape creation\n");
    }

    if (!have_rom) {
        TEST_SKIP_NO_ROM("test_s7_config ROM boot / power-reset / scheduler sections");
        ASSERT_TRUE(emu_script_eval_string(sc, "(emu/rtc-shift-28y)", NULL, out, sizeof(out), err, sizeof(err)),
                err);
        ASSERT_TRUE(strcmp(out, "-883612800") == 0, "(emu/rtc-shift-28y) must return -883612800");

        emu_script_destroy(sc);
        (void)emu_unlink_file(scm_path);
        (void)emu_unlink_file(nvram_path);
        return TEST_SKIP_EXIT;
    }

    /* 2. Boot genuine rom.dump, apply MerlinIdentityConfig + NVRAM, verify power-reset survival */
    api->merlin_init(board, true);
    api->merlin_set_identity(board, &mcfg.identity);
    api->merlin_set_mac(board, mcfg.identity.mac_addr);
    ASSERT_TRUE(api->ivory_mem_init(mem, IVORY_EMU_DEFAULT_RAM_WORDS, board) == IVORY_OK,
                "ivory_mem_init failed");
    api->ivory_boot_comm_init_xl1200(mem);

    IfepImage rom_img;
    ASSERT_TRUE(ifep_load_rom_files(rom_path, rom_hi_path, &rom_img) == IVORY_OK,
                "ifep_load_rom_files failed");
    ASSERT_TRUE(ifep_install(&rom_img, mem) == IVORY_OK, "ifep_install failed");
    uint32_t entry_vma = rom_img.entry_vma;
    ifep_free(&rom_img);

    api->ivory_cpu_init(cpu, mem);
    api->ivory_cpu_reset(cpu, entry_vma);

    IvoryCheckpointStore ckpts;
    ASSERT_TRUE(ivory_ckpt_init(&ckpts, mem->ram_words, mem->vram_words) == IVORY_OK,
                "ivory_ckpt_init failed");
    DebugCtlServer dbg;
    debug_ctl_init(&dbg);
    dbg.core = &core_loader;
    dbg.ckpts = &ckpts;
    dbg.boot_rom_path = rom_path;
    dbg.boot_rom_hi_path = rom_hi_path;
    dbg.boot_entry_vma = entry_vma;

    host.cpu = cpu;
    host.board = board;
    host.mem = mem;
    host.dbg = &dbg;

    ASSERT_TRUE(emu_script_eval_string(sc, "(emu/nvram-save)", NULL, out, sizeof(out), err, sizeof(err)),
                "emu/nvram-save failed");
    ASSERT_TRUE(path_exists(nvram_path), "nvram file was not created");

    ASSERT_TRUE(emu_script_eval_string(sc, "(emu/power-reset #t)", NULL, out, sizeof(out), err, sizeof(err)),
                "emu/power-reset failed");
    ASSERT_TRUE(board->main_serial == 12042U && board->main_mfg_days == 4123U,
                "main identity did not survive power-reset");
    ASSERT_TRUE((uint32_t)mem->boot_comm[0x20].q.pointer == (12042U & 0xFFU) &&
                (uint32_t)mem->boot_comm[0x21].q.pointer == ((12042U >> 8) & 0xFFU) &&
                (uint32_t)mem->boot_comm[0x30].q.pointer == (12042U & 0xFFU),
                "boot_comm serial bytes mismatch after power-reset");
    ASSERT_TRUE(board->io0_id_rom[7] == (54321U & 0xFFU) &&
                board->io0_id_rom[8] == ((54321U >> 8) & 0xFFU),
                "io0_id_rom serial mismatch after power-reset");
    ASSERT_TRUE(board->nvram.ram[0x20] == 0x08U && board->nvram.ram[0x25] == 0x56U &&
                board->eth.mac_addr[5] == 0x56U,
                "MAC mismatch after power-reset");
    ASSERT_TRUE(board->nvram.time_offset_sec == mcfg.identity.rtc_offset_sec,
                "RTC offset did not survive power-reset");

    /* 3. Test 40-bit vma/pma/word, with-paused-cpu, and emu/cmd */
    ASSERT_TRUE(emu_script_eval_string(
                    sc,
                    "(let ((w (emu/vma #o37777400040))"
                    "      (p (emu/pma #o777400040))"
                    "      (c (emu/word 8 #x1234 0)))"
                    "  (and (= (cadr (memq :dtp w)) 8)"
                    "       (= (cadr (memq :ptr w)) (logand 12042 #xff))"
                    "       (= (cadr (memq :raw p)) (cadr (memq :raw w)))"
                    "       (= (cadr (memq :raw c)) #x0800001234)))",
                    NULL, out, sizeof(out), err, sizeof(err)),
                err);
    ASSERT_TRUE(strcmp(out, "#t") == 0, "40-bit vma/word check failed");

    ASSERT_TRUE(emu_script_eval_string(
                    sc,
                    "(let ((inside #f))"
                    "  (with-paused-cpu (set! inside (emu/paused?)))"
                    "  (and inside (not (emu/paused?))))",
                    NULL, out, sizeof(out), err, sizeof(err)),
                err);
    ASSERT_TRUE(strcmp(out, "#t") == 0, "with-paused-cpu failed to pause and restore");

    ASSERT_TRUE(emu_script_eval_string(sc, "(emu/cmd \"state\")", NULL, out, sizeof(out), err, sizeof(err)),
                err);
    ASSERT_TRUE(strncmp(out, "\"OK state ", 10U) == 0, "emu/cmd state unexpected reply");

    ASSERT_TRUE(!emu_script_eval_string(sc, "(emu/cmd \"no-such-cmd\")", NULL, out, sizeof(out), err, sizeof(err)),
                "invalid emu/cmd should have raised error");

    /* 3b. Test emu_script_dispatch_ctl for both raw commands and s7 S-expressions */
    ASSERT_TRUE(emu_script_dispatch_ctl(sc, "state", out, sizeof(out), err, sizeof(err)), err);
    ASSERT_TRUE(strncmp(out, "OK state ", 9U) == 0, "dispatch_ctl state unexpected reply");
    ASSERT_TRUE(emu_script_dispatch_ctl(sc, "  (+ 40 2)", out, sizeof(out), err, sizeof(err)), err);
    ASSERT_TRUE(strcmp(out, "42\nOK eval\n") == 0, "dispatch_ctl s7 eval unexpected reply");
    ASSERT_TRUE(emu_script_dispatch_ctl(sc, "(begin (display \"hi\") (+ 1 2))",
                                        out, sizeof(out), err, sizeof(err)), err);
    ASSERT_TRUE(strcmp(out, "hi\n3\nOK eval\n") == 0, "dispatch_ctl s7 stdout+val unexpected reply");
    ASSERT_TRUE(emu_script_dispatch_ctl(sc, "(error 'boom \"bad\")",
                                        out, sizeof(out), err, sizeof(err)), err);
    ASSERT_TRUE(strstr(out, "ERR eval ") != NULL, "dispatch_ctl s7 error unexpected reply");

    /* 4. Non-destructive byte-span splice Save Config */
    mcfg.identity.main_serial = 99999U;
    mcfg.overscan_trim = true;
    ASSERT_TRUE(emu_script_save_machine_config(&mcfg, scm_path, err, sizeof(err)), err);

    size_t saved_len = 0U;
    char *saved_txt = read_entire_file(scm_path, &saved_len);
    ASSERT_TRUE(saved_txt != NULL, "failed to read saved .scm");
    ASSERT_TRUE(strstr(saved_txt, ";;; Leading user comment (define-machine :serial 1)") != NULL,
                "leading comment lost on Save Config");
    ASSERT_TRUE(strstr(saved_txt, "#| Block comment (define-machine :serial 2) |#") != NULL,
                "block comment lost on Save Config");
    ASSERT_TRUE(strstr(saved_txt, "(define (user-helper x) (+ x 41))") != NULL,
                "user helper lost on Save Config");
    ASSERT_TRUE(strstr(saved_txt, "(define-action test-act") != NULL,
                "define-action lost on Save Config");
    free(saved_txt);

    EmuMachineConfig mcfg2;
    emu_machine_config_init_defaults(&mcfg2);
    EmuScriptHost host2 = host;
    host2.cfg = &mcfg2;
    EmuScriptCtx *sc2 = emu_script_create(&host2, err, sizeof(err));
    ASSERT_TRUE(sc2 != NULL, "emu_script_create 2 failed");
    ASSERT_TRUE(emu_script_eval_file(sc2, scm_path, err, sizeof(err)), err);
    ASSERT_TRUE(mcfg2.identity.main_serial == 99999U && mcfg2.overscan_trim,
                "saved machine config did not round-trip");
    ASSERT_TRUE(emu_script_eval_string(sc2, "(user-helper 1)", NULL, out, sizeof(out), err, sizeof(err)),
                err);
    ASSERT_TRUE(strcmp(out, "42") == 0, "user-helper evaluation failed after Save Config");
    emu_script_destroy(sc2);

    /* 5. Async call/cc cooperative scheduler & cycle-exact script_step_ceiling */
    th.async_mode = true;
    step_ceiling = UINT64_MAX;
    uint64_t t0 = cpu->instr_count;

    ASSERT_TRUE(emu_script_eval_string(
                    sc,
                    "(define *coop-trace* '())\n"
                    "(emu/spawn 'coop-test\n"
                    "  (lambda ()\n"
                    "    (set! *coop-trace* (cons (emu/instr-count) *coop-trace*))\n"
                    "    (emu/wait-steps 1234)\n"
                    "    (set! *coop-trace* (cons (emu/instr-count) *coop-trace*))\n"
                    "    (emu/wait-steps 766)\n"
                    "    (set! *coop-trace* (cons (emu/instr-count) *coop-trace*))))",
                    NULL, out, sizeof(out), err, sizeof(err)),
                err);
    ASSERT_TRUE(emu_script_task_count(sc) == 1U, "expected 1 pending spawned task");

    /* Tick 1: starts task, hits wait-steps 1234, sets ceiling = t0 + 1234 */
    emu_script_tick(sc, 0U);
    ASSERT_TRUE(step_ceiling == t0 + UINT64_C(1234), "ceiling 1 not cycle-exact");
    ASSERT_TRUE(emu_script_task_count(sc) == 1U, "expected 1 yielding task");

    while (cpu->instr_count < step_ceiling && !cpu->halted) {
        uint64_t rem = step_ceiling - cpu->instr_count;
        uint64_t slice = (rem < UINT64_C(500)) ? rem : UINT64_C(500);
        ASSERT_TRUE(api->ivory_cpu_run(cpu, slice, 0U, false) == IVORY_OK, "cpu run failed");
    }
    ASSERT_TRUE(cpu->instr_count == t0 + UINT64_C(1234), "CPU overshot ceiling 1");

    /* Tick 2: resumes continuation at exact t0 + 1234, hits wait-steps 766 -> t0 + 2000 */
    emu_script_tick(sc, 0U);
    ASSERT_TRUE(step_ceiling == t0 + UINT64_C(2000), "ceiling 2 not cycle-exact");

    while (cpu->instr_count < step_ceiling && !cpu->halted) {
        uint64_t rem = step_ceiling - cpu->instr_count;
        uint64_t slice = (rem < UINT64_C(500)) ? rem : UINT64_C(500);
        ASSERT_TRUE(api->ivory_cpu_run(cpu, slice, 0U, false) == IVORY_OK, "cpu run 2 failed");
    }
    ASSERT_TRUE(cpu->instr_count == t0 + UINT64_C(2000), "CPU overshot ceiling 2");

    /* Tick 3: finishes task */
    emu_script_tick(sc, 0U);
    ASSERT_TRUE(emu_script_task_count(sc) == 0U, "task should have finished");
    ASSERT_TRUE(step_ceiling == UINT64_MAX, "ceiling should reset to UINT64_MAX");

    char expected_trace[128];
    snprintf(expected_trace, sizeof(expected_trace), "(%" PRIu64 " %" PRIu64 " %" PRIu64 ")",
             t0 + UINT64_C(2000), t0 + UINT64_C(1234), t0);
    ASSERT_TRUE(emu_script_eval_string(sc, "*coop-trace*", NULL, out, sizeof(out), err, sizeof(err)),
                err);
    ASSERT_TRUE(strcmp(out, expected_trace) == 0, "cycle-exact call/cc trace mismatch");

    /* 6. Event hooks (on-boot, on-break, on-watch, on-halt) */
    uint32_t cur_pc = (uint32_t)cpu->pc.q.pointer;
    char hook_expr[512];
    snprintf(hook_expr, sizeof(hook_expr),
             "(define *hooks-fired* '())\n"
             "(emu/on-boot  (lambda () (set! *hooks-fired* (cons 'boot *hooks-fired*))))\n"
             "(emu/on-break #x%08X (lambda () (set! *hooks-fired* (cons 'break *hooks-fired*))))\n"
             "(emu/on-watch :pma #x100 (lambda () (set! *hooks-fired* (cons 'watch *hooks-fired*))))\n"
             "(emu/on-halt  (lambda () (set! *hooks-fired* (cons 'halt *hooks-fired*))))",
             cur_pc);
    ASSERT_TRUE(emu_script_eval_string(sc, hook_expr, NULL, out, sizeof(out), err, sizeof(err)), err);
    ASSERT_TRUE(debug_ctl_has_breakpoint(&dbg, cur_pc), "breakpoint not registered by emu/on-break");
    ASSERT_TRUE(mem->num_watchpoints == 1U, "watchpoint not registered by emu/on-watch");

    emu_script_tick(sc, EMU_HOOK_BOOT | EMU_HOOK_BREAK | EMU_HOOK_WATCH | EMU_HOOK_HALT);
    ASSERT_TRUE(emu_script_eval_string(sc, "*hooks-fired*", NULL, out, sizeof(out), err, sizeof(err)),
                err);
    ASSERT_TRUE(strcmp(out, "(halt watch break boot)") == 0, "hook dispatch order mismatch");

    /* 7. FEPFS creation and probe via (emu/fep-create ...) and (emu/fep-info ...) */
    char fep_path[512];
    snprintf(fep_path, sizeof(fep_path), "%s/ivory_test_s7_%u.fepfs", tmp_dir, pid);
    for (char *fp_ch = fep_path; *fp_ch != '\0'; fp_ch++) {
        if (*fp_ch == '\\') {
            *fp_ch = '/';
        }
    }
    (void)emu_unlink_file(fep_path);

    char fep_expr[1536];
    snprintf(fep_expr, sizeof(fep_expr),
             "(and (emu/fep-create \"%s\" 16)"
             "     (let ((info (emu/fep-info \"%s\")))"
             "       (and (eq? (cadr (memq :format info)) :xl1200-fepfs)"
             "            (> (cadr (memq :total-pages info)) 0)"
             "            (> (cadr (memq :root-dir-dpn info)) 0)"
             "            (>= (length (cadr (memq :entries info))) 6))))",
             fep_path, fep_path);
    ASSERT_TRUE(emu_script_eval_string(sc, fep_expr, NULL, out, sizeof(out), err, sizeof(err)), err);
    ASSERT_TRUE(strcmp(out, "#t") == 0, "emu/fep-create + emu/fep-info check failed");
    ASSERT_TRUE(!emu_script_eval_string(sc, "(emu/fep-info \"/nonexistent/path/bad.raw\")",
                                        NULL, out, sizeof(out), err, sizeof(err)),
                "emu/fep-info should raise error on missing file");
    (void)emu_unlink_file(fep_path);

    ASSERT_TRUE(emu_script_eval_string(sc, "(emu/rtc-shift-28y)", NULL, out, sizeof(out), err, sizeof(err)),
                err);
    ASSERT_TRUE(strcmp(out, "-883612800") == 0, "(emu/rtc-shift-28y) must return -883612800");

    /* 8. Scheme audio primitives (emu/audio-muted?, emu/audio-mute!, emu/audio-volume, emu/audio-volume!, emu/audio-beep) */
    {
        Xl1200AudioConfig acfg = {
            .enabled = false,
            .headless = true,
            .muted = false,
            .host_volume = 60U
        };
        Xl1200Audio *audio = sdl_audio_create(&acfg);
        ASSERT_TRUE(audio != NULL, "sdl_audio_create failed");
        dbg.audio_host = audio;

        ASSERT_TRUE(emu_script_eval_string(
                        sc,
                        "(and (not (emu/audio-muted?))"
                        "     (= (emu/audio-volume) 60)"
                        "     (begin (emu/audio-mute! #t) (emu/audio-muted?))"
                        "     (begin (emu/audio-mute! #f) (not (emu/audio-muted?)))"
                        "     (begin (emu/audio-volume! 75) (= (emu/audio-volume) 75))"
                        "     (begin (emu/audio-beep 20) #t))",
                        NULL, out, sizeof(out), err, sizeof(err)),
                    err);
        ASSERT_TRUE(strcmp(out, "#t") == 0, "Scheme audio primitives check failed");
        ASSERT_TRUE(!sdl_audio_is_muted(audio) && sdl_audio_get_volume(audio) == 75U,
                    "Scheme audio state did not propagate to Xl1200Audio");
        dbg.audio_host = NULL;
        sdl_audio_destroy(audio);
    }

    /* 9. Serial script mode + emu/serial-read, emu/serial-write, emu/wait-serial-text, key chords & quit */
    {
        Xl1200SerialHost sh;
        serial_host_init(&sh);
        Xl1200SerialCallbacks scb;
        serial_host_fill_callbacks(&sh, &scb);
        api->console_hw_set_serial_callbacks(&board->console, &scb);
        dbg.serial_host = &sh;

        ASSERT_TRUE(emu_script_eval_string(sc, "(emu/serial-set :b \"script\")",
                                           NULL, out, sizeof(out), err, sizeof(err)),
                    err);

        /* Simulate guest writing two chunks over Ch.B */
        const char *g1 = "XL_OK:STEP1\nXL_OK:";
        const char *g2 = "STEP2\nTRAILING";
        for (size_t i = 0U; i < strlen(g1); i++) {
            scb.on_tx_byte(scb.ctx, 1U, (uint8_t)g1[i]);
        }
        for (size_t i = 0U; i < strlen(g2); i++) {
            scb.on_tx_byte(scb.ctx, 1U, (uint8_t)g2[i]);
        }

        ASSERT_TRUE(emu_script_eval_string(
                        sc,
                        "(let* ((m1 (emu/wait-serial-text :b \"XL_OK:STEP1\" :max-steps 5000 :slice 1000))\n"
                        "       (m2 (emu/wait-serial-text :b \"XL_OK:STEP2\" :max-steps 5000 :slice 1000))\n"
                        "       (rem (emu/serial-buffer :b)))\n"
                        "  (emu/serial-clear! :b)\n"
                        "  (and (string=? m1 \"XL_OK:STEP1\")\n"
                        "       (string=? m2 \"\\nXL_OK:STEP2\")\n"
                        "       (string=? rem \"\\nTRAILING\")\n"
                        "       (string=? (emu/serial-buffer :b) \"\")))",
                        NULL, out, sizeof(out), err, sizeof(err)),
                    err);
        ASSERT_TRUE(strcmp(out, "#t") == 0, "emu/wait-serial-text slicing/remainder check failed");

        /* Script write -> Ch.B RX ring */
        ASSERT_TRUE(emu_script_eval_string(sc, "(emu/serial-write :b \"PING\\r\")",
                                           NULL, out, sizeof(out), err, sizeof(err)),
                    err);
        ASSERT_TRUE(strcmp(out, "5") == 0, "emu/serial-write byte count mismatch");
        const char *want_rx = "PING\r";
        for (size_t i = 0U; i < 5U; i++) {
            uint8_t b = 0U;
            ASSERT_TRUE(scb.poll_rx_byte(scb.ctx, 1U, &b), "serial RX byte missing");
            ASSERT_TRUE(b == (uint8_t)want_rx[i], "serial RX byte value mismatch");
        }

        /* Public keydown/keyup/chord + emu/quit */
        ASSERT_TRUE(emu_script_eval_string(
                        sc,
                        "(begin (emu/keydown 'control) (emu/keyup 'control)"
                        "       (emu/chord 'control 'meta \"l\")"
                        "       (emu/quit))",
                        NULL, out, sizeof(out), err, sizeof(err)),
                    err);
        ASSERT_TRUE(dbg.quit_requested, "emu/quit did not set dbg.quit_requested");
        dbg.quit_requested = false;
        board->console.quit_requested = false;

        dbg.serial_host = NULL;
        api->console_hw_set_serial_callbacks(&board->console, NULL);
        serial_host_destroy(&sh);
    }

    /* 7. Verify *load-path* resolves nested relative (load ...) from script's directory
     *    (unrelated to CWD), restores *load-path* afterward, and loads genera-autoinstall.scm
     *    cleanly in GUI Action mode. */
    {
        char lp_root[384];
        char lp_sub[448];
        char lp_helper[512];
        char lp_main[512];
        snprintf(lp_root, sizeof(lp_root), "%s/xl1200_lp_test_%u", tmp_dir, (unsigned)emu_pid());
        snprintf(lp_sub, sizeof(lp_sub), "%s/sub", lp_root);
        snprintf(lp_helper, sizeof(lp_helper), "%s/helper.scm", lp_sub);
        snprintf(lp_main, sizeof(lp_main), "%s/main.scm", lp_root);

#if defined(_WIN32)
        (void)CreateDirectoryA(lp_root, NULL);
        (void)CreateDirectoryA(lp_sub, NULL);
#else
        (void)mkdir(lp_root, 0755);
        (void)mkdir(lp_sub, 0755);
#endif
        FILE *hf = fopen(lp_helper, "wb");
        ASSERT_TRUE(hf != NULL, "failed to create temp *load-path* helper.scm");
        fprintf(hf, "(define *xl-lp-test-loaded* 42)\n");
        fclose(hf);

        FILE *mf = fopen(lp_main, "wb");
        ASSERT_TRUE(mf != NULL, "failed to create temp *load-path* main.scm");
        fprintf(mf, "(load \"sub/helper.scm\")\n");
        fclose(mf);

        ASSERT_TRUE(emu_script_eval_file(sc, lp_main, err, sizeof(err)), err);
        ASSERT_TRUE(emu_script_eval_string(
                        sc,
                        "(and (defined? '*xl-lp-test-loaded*) (= *xl-lp-test-loaded* 42))",
                        NULL, out, sizeof(out), err, sizeof(err)),
                    err);
        ASSERT_TRUE(strstr(out, "#t") != NULL, "*load-path* relative load did not execute helper.scm");

        /* Confirm *load-path* was restored (does not accumulate lp_root) */
        ASSERT_TRUE(emu_script_eval_string(sc, "(length *load-path*)",
                                           NULL, out, sizeof(out), err, sizeof(err)),
                    err);
        ASSERT_TRUE(strcmp(out, "0") == 0, "*load-path* leaked entries after emu_script_eval_file");

        (void)emu_unlink_file(lp_main);
        (void)emu_unlink_file(lp_helper);
#if defined(_WIN32)
        (void)RemoveDirectoryA(lp_sub);
        (void)RemoveDirectoryA(lp_root);
#else
        (void)rmdir(lp_sub);
        (void)rmdir(lp_root);
#endif
        printf("PASS: *load-path* relative nested (load ...) & clean restore\n");

        static const char *const k_auto_cands[] = {
            "../scripts/genera-autoinstall.scm",
            "scripts/genera-autoinstall.scm"
        };
        const char *auto_path = NULL;
        for (size_t i = 0U; i < sizeof(k_auto_cands) / sizeof(k_auto_cands[0]); i++) {
            if (path_exists(k_auto_cands[i])) {
                auto_path = k_auto_cands[i];
                break;
            }
        }
        if (auto_path != NULL) {
            char loader_scm[512];
            snprintf(loader_scm, sizeof(loader_scm), "%s/xl1200_test_autoinstall_%u.scm",
                     tmp_dir, (unsigned)emu_pid());
            FILE *lf = fopen(loader_scm, "wb");
            ASSERT_TRUE(lf != NULL, "failed to create temp autoinstall loader scm");
            fprintf(lf,
                    "(define *xl-gui-action-mode* #t)\n"
                    "(load \"%s\")\n",
                    auto_path);
            fclose(lf);

            ASSERT_TRUE(emu_script_eval_file(sc, loader_scm, err, sizeof(err)), err);
            (void)emu_unlink_file(loader_scm);

            bool found_auto_action = false;
            size_t n_act = emu_script_action_count(sc);
            for (size_t i = 0U; i < n_act; i++) {
                EmuScriptAction act;
                if (emu_script_action_get(sc, i, &act) &&
                    strcmp(act.sym, "genera-autoinstall") == 0) {
                    found_auto_action = true;
                    break;
                }
            }
            ASSERT_TRUE(found_auto_action,
                        "genera-autoinstall action was not registered in GUI action mode");
            printf("PASS: genera-autoinstall.scm GUI Actions menu registration\n");
        }
    }

    /* 7. Emacs-style s7 introspection, redacted formatter & provenance action-scripts */
    {
        char out[4096];
        ASSERT_TRUE(emu_script_eval_string(sc, "(emu/complete \"emu/wait\")", NULL, out, sizeof(out), err, sizeof(err)), err);
        ASSERT_TRUE(strstr(out, "emu/wait-pc") != NULL && strstr(out, "emu/wait-steps") != NULL,
                    "emu/complete missing emu/wait-* entries");

        ASSERT_TRUE(emu_script_eval_string(sc, "(emu/help \"emu/wait-pc\")", NULL, out, sizeof(out), err, sizeof(err)), err);
        ASSERT_TRUE(strstr(out, "emu/wait-pc") != NULL, "emu/help missing emu/wait-pc docstring");

        ASSERT_TRUE(emu_script_eval_string(sc, "(emu/actions)", NULL, out, sizeof(out), err, sizeof(err)), err);
        ASSERT_TRUE(strstr(out, "define") != NULL || out[0] == '(', "emu/actions did not return a list");

        /* Redacted vs full config formatter (Bug E fix) */
        snprintf(mcfg.rom_path, sizeof(mcfg.rom_path), "/home/secret/roms/115988-e.bin");
        ASSERT_TRUE(emu_script_eval_string(sc, "(emu/format-machine-config :redact-paths #t)", NULL, out, sizeof(out), err, sizeof(err)), err);
        ASSERT_TRUE(strstr(out, "115988-e.bin") != NULL && strstr(out, "/home/secret/") == NULL,
                    "redacted format-machine-config leaked host directory path");
        ASSERT_TRUE(emu_script_eval_string(sc, "(emu/format-machine-config :redact-paths #f)", NULL, out, sizeof(out), err, sizeof(err)), err);
        ASSERT_TRUE(strstr(out, "/home/secret/roms/115988-e.bin") != NULL,
                    "unredacted format-machine-config dropped full path");

        /* Provenance-tracked action-scripts/ loader: sorted, skips dotfiles and backup~, error-isolated, drops deleted actions on reload */
        char act_root[512];
        char act_dir[560];
        snprintf(act_root, sizeof(act_root), "%s/xl1200_act_test_%u", tmp_dir, (unsigned)emu_pid());
        snprintf(act_dir, sizeof(act_dir), "%s/action-scripts", act_root);
        ASSERT_TRUE(emu_os_mkdir_p(act_dir), "failed to create temp action-scripts dir");

        char f_good[600], f_bad[600], f_dot[600], f_bak[600];
        snprintf(f_good, sizeof(f_good), "%s/10-good.scm", act_dir);
        snprintf(f_bad,  sizeof(f_bad),  "%s/20-bad.scm", act_dir);
        snprintf(f_dot,  sizeof(f_dot),  "%s/.hidden.scm", act_dir);
        snprintf(f_bak,  sizeof(f_bak),  "%s/30-backup.scm~", act_dir);

        FILE *fp = fopen(f_good, "wb");
        ASSERT_TRUE(fp != NULL, "open f_good");
        fputs("(define-action test-dropin (:label \"Drop-In\" :menu \"Tools\") (+ 1 2))\n", fp);
        fclose(fp);
        fp = fopen(f_bad, "wb");
        ASSERT_TRUE(fp != NULL, "open f_bad");
        fputs("(error 'boom \"intentional bad script\")\n", fp);
        fclose(fp);
        fp = fopen(f_dot, "wb");
        ASSERT_TRUE(fp != NULL, "open f_dot");
        fputs("(define-action test-hidden (:label \"Hidden\") #t)\n", fp);
        fclose(fp);
        fp = fopen(f_bak, "wb");
        ASSERT_TRUE(fp != NULL, "open f_bak");
        fputs("(define-action test-backup (:label \"Backup\") #t)\n", fp);
        fclose(fp);

        snprintf(host.active_config_path, sizeof(host.active_config_path), "%.490s/m.scm", act_root);
        /* Expected to report the isolated error from 20-bad.scm while still loading 10-good.scm */
        ASSERT_TRUE(!emu_script_load_action_scripts(sc, err, sizeof(err)), "expected error from 20-bad.scm");
        ASSERT_TRUE(strstr(err, "20-bad.scm") != NULL, "expected 20-bad.scm in error message");

        ASSERT_TRUE(emu_script_eval_string(sc, "(emu/actions)", NULL, out, sizeof(out), err, sizeof(err)), err);
        ASSERT_TRUE(strstr(out, "test-dropin") != NULL, "10-good.scm action missing");
        ASSERT_TRUE(strstr(out, "test-hidden") == NULL, "dotfile action should be skipped");
        ASSERT_TRUE(strstr(out, "test-backup") == NULL, "backup~ action should be skipped");

        /* Delete 10-good.scm and 20-bad.scm -> reload must succeed and drop test-dropin */
        (void)emu_unlink_file(f_good);
        (void)emu_unlink_file(f_bad);
        (void)emu_unlink_file(f_dot);
        (void)emu_unlink_file(f_bak);
        ASSERT_TRUE(emu_script_reload_action_scripts(sc, err, sizeof(err)), err);
        ASSERT_TRUE(emu_script_eval_string(sc, "(emu/actions)", NULL, out, sizeof(out), err, sizeof(err)), err);
        ASSERT_TRUE(strstr(out, "test-dropin") == NULL, "deleted action script must be dropped on reload");
        printf("PASS: s7 introspection, redacted formatter & provenance action-scripts\n");
    }

    emu_script_destroy(sc);
    debug_ctl_close(&dbg);
    ivory_ckpt_destroy(&ckpts);
    api->scsi_wd33c93_detach_all(&board->scsi);
    api->ivory_mem_destroy(mem);
    ivory_core_loader_close(&core_loader);
    emu_aligned_free(cpu);
    emu_aligned_free(mem);
    emu_aligned_free(board);
    (void)emu_unlink_file(scm_path);
    (void)emu_unlink_file(nvram_path);

    printf("test_s7_config: ALL TESTS PASSED\n");
    return 0;
}
