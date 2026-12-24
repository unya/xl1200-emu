/*
 * SPDX-License-Identifier: MIT
 *
 * test_debug_ctl.c — Portable Unit & Protocol Tests for debug_ctl Server
 *
 * Exercises local IPC (AF_UNIX on POSIX, \\.\pipe\ on Windows), dual-stack
 * IPv4/IPv6 TCP listeners, unified DebugCtlSink execution, COW checkpoints,
 * watchpoints, .snap save/load, and dynamic core hot-reload.
 */

#include "emu_os.h"
#include "emu_ipc.h"
#include "ivory_audio.h"
#include "ivory_core_api.h"
#include "ivory_shell.h"
#include "ivory_snapshot.h"
#include "test_rom_fixture.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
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

static bool send_and_recv_cmd(DebugCtlServer *srv, IvoryCpu *cpu,
                              MerlinBoard *board, IvoryMem *mem,
                              EmuEndpoint *ep, const char *cmd,
                              char *out_buf, size_t out_cap) {
    char line[512];
    int n = snprintf(line, sizeof(line), "%s\n", cmd);
    if (n <= 0 || (size_t)n >= sizeof(line)) {
        return false;
    }
    if (!emu_ipc_write_all(ep, line, (size_t)n)) {
        return false;
    }

    size_t got = 0U;
    out_buf[0] = '\0';
    for (int iter = 0; iter < 512; iter++) {
        (void)debug_ctl_poll(srv, cpu, board, mem, false);
        bool progressed = false;
        for (;;) {
            if (got >= out_cap - 1U) {
                break;
            }
            int64_t r = emu_ipc_read_nonblock(ep, out_buf + got, (out_cap - 1U) - got);
            if (r > 0) {
                got += (size_t)r;
                out_buf[got] = '\0';
                progressed = true;
                continue;
            }
            break;
        }
        /* Check if any complete line begins with "OK " / "OK\n" / "ERR " */
        const char *p = out_buf;
        while (*p != '\0') {
            const char *nl = strchr(p, '\n');
            if (!nl) {
                break;
            }
            if (strncmp(p, "OK ", 3U) == 0 || strncmp(p, "OK\n", 3U) == 0 ||
                strncmp(p, "ERR ", 4U) == 0 || strncmp(p, "ERR\n", 4U) == 0) {
                return true;
            }
            p = nl + 1;
        }
        if (!progressed) {
            emu_sleep_us(500U);
        }
    }
    return false;
}

typedef struct MemSinkBuf {
    char   data[4096];
    size_t len;
} MemSinkBuf;

typedef struct CtlDummyVmeCard {
    uint8_t irq_mask;
} CtlDummyVmeCard;

static uint8_t ctl_dummy_vme_irq_mask(const void *ctx) {
    const CtlDummyVmeCard *card = (const CtlDummyVmeCard *)ctx;
    return card ? card->irq_mask : 0U;
}

static const VmeDeviceOps k_ctl_dummy_vme_ops = {
    .kind             = VME_CARD_NONE,
    .name             = "TestDummyVME",
    .read             = NULL,
    .write            = NULL,
    .tick             = NULL,
    .reset            = NULL,
    .destroy          = NULL,
    .pending_irq_mask = ctl_dummy_vme_irq_mask,
    .ack_irq          = NULL,
    .get_display_info = NULL,
    .render_rgba      = NULL
};

static bool mem_sink_write(void *ctx, const char *buf, size_t len) {
    MemSinkBuf *sb = (MemSinkBuf *)ctx;
    if (!sb || !buf) {
        return false;
    }
    if (sb->len + len >= sizeof(sb->data)) {
        len = (sizeof(sb->data) - 1U) - sb->len;
    }
    if (len > 0U) {
        memcpy(sb->data + sb->len, buf, len);
        sb->len += len;
        sb->data[sb->len] = '\0';
    }
    return true;
}

int main(void) {
    char rom_lo[512];
    char rom_hi[512];
    if (!test_find_fep330_rom(rom_lo, sizeof(rom_lo), rom_hi, sizeof(rom_hi))) {
        TEST_SKIP_NO_ROM("test_debug_ctl");
        return TEST_SKIP_EXIT;
    }
    const char *rom_path = rom_lo;
    const char *rom_hi_path = (rom_hi[0] != '\0') ? rom_hi : NULL;

    const char *so_path = resolve_core_lib_path();

    IvoryCoreLoader core_loader;
    char core_err[256] = {0};
    ASSERT_TRUE(ivory_core_loader_open(&core_loader, so_path, core_err, sizeof(core_err)) == IVORY_OK,
                "ivory_core_loader_open failed");
    const IvoryCoreApi *api = core_loader.api;
    ASSERT_TRUE(api != NULL, "core_loader.api is NULL");

    MerlinBoard *board = (MerlinBoard *)emu_aligned_alloc(4096U, sizeof(*board));
    IvoryMem *mem = (IvoryMem *)emu_aligned_alloc(4096U, sizeof(*mem));
    IvoryCpu *cpu = (IvoryCpu *)emu_aligned_alloc(4096U, sizeof(*cpu));
    ASSERT_TRUE(board && mem && cpu, "allocation failed");
    memset(board, 0, sizeof(*board));
    memset(mem, 0, sizeof(*mem));
    memset(cpu, 0, sizeof(*cpu));

    api->merlin_init(board, true);
    ASSERT_TRUE(api->ivory_mem_init(mem, IVORY_EMU_DEFAULT_RAM_WORDS, board) == IVORY_OK,
                "ivory_mem_init failed");
    api->ivory_boot_comm_init_xl1200(mem);

    IvoryCheckpointStore ckpts;
    ASSERT_TRUE(ivory_ckpt_init(&ckpts, mem->ram_words, mem->vram_words) == IVORY_OK,
                "ivory_ckpt_init failed");

    IfepImage rom_img;
    ASSERT_TRUE(ifep_load_rom_files(rom_path, rom_hi_path, &rom_img) == IVORY_OK, "ifep_load_file failed");
    ASSERT_TRUE(ifep_install(&rom_img, mem) == IVORY_OK, "ifep_install failed");
    uint32_t entry_vma = rom_img.entry_vma;
    ifep_free(&rom_img);

    api->ivory_cpu_init(cpu, mem);
    api->ivory_cpu_reset(cpu, entry_vma);

    char tmp_dir[256];
    emu_temp_dir(tmp_dir, sizeof(tmp_dir));
    uint32_t pid = emu_pid();

    char sock_path[320];
    char pbm_path[320];
    char ppm_path[320];
    char tap_path[320];
    char snap_path[320];
#if defined(_WIN32)
    snprintf(sock_path, sizeof(sock_path), "\\\\.\\pipe\\test_ivory_dbg_%u", pid);
#else
    snprintf(sock_path, sizeof(sock_path), "%s/test_ivory_dbg_%u.sock", tmp_dir, pid);
#endif
    snprintf(pbm_path, sizeof(pbm_path), "%s/test_ivory_dbg_%u.pbm", tmp_dir, pid);
    snprintf(ppm_path, sizeof(ppm_path), "%s/test_ivory_dbg_%u.ppm", tmp_dir, pid);
    snprintf(tap_path, sizeof(tap_path), "%s/test_ivory_dbg_%u.tap", tmp_dir, pid);
    snprintf(snap_path, sizeof(snap_path), "%s/test_ivory_dbg_%u.snap", tmp_dir, pid);

    /* Configure custom MAC & attach a SIMH tape target on ID 5 for hw inspection */
    {
        const uint8_t test_mac[6] = { 0x02U, 0x00U, 0xCAU, 0xFEU, 0xBAU, 0xBEU };
        api->merlin_set_mac(board, test_mac);
        FILE *tfp = fopen(tap_path, "wb");
        ASSERT_TRUE(tfp != NULL, "failed to create temp tape file");
        uint32_t eom = UINT32_C(0xFFFFFFFF);
        ASSERT_TRUE(fwrite(&eom, sizeof(eom), 1U, tfp) == 1U, "failed to write temp tape EOM");
        fclose(tfp);
        ASSERT_TRUE(api->scsi_wd33c93_attach_tape(&board->scsi, 5U, tap_path, false) == IVORY_OK,
                    "scsi_wd33c93_attach_tape failed");
    }

    DebugCtlServer srv;
    debug_ctl_init(&srv);
    srv.core = &core_loader;
    srv.ckpts = &ckpts;
    ASSERT_TRUE(debug_ctl_open(&srv, sock_path) == IVORY_OK, "debug_ctl_open failed");

#if !defined(_WIN32)
    ASSERT_TRUE(path_exists(sock_path), "AF_UNIX socket file not created");
    /* Verify socket permissions are 0600 */
    struct stat st;
    ASSERT_TRUE(stat(sock_path, &st) == 0, "stat on socket failed");
    ASSERT_TRUE((st.st_mode & 0777) == 0600, "socket mode must be 0600");
#endif

    /* Connect TWO concurrent local IPC clients (poll between connects so Win32
     * Named Pipe pre-allocates its next listening instance before c2 connects). */
    EmuEndpoint c1;
    EmuEndpoint c2;
    char ipc_err[256] = {0};
    emu_ipc_endpoint_init(&c1);
    emu_ipc_endpoint_init(&c2);
    ASSERT_TRUE(emu_ipc_local_connect(sock_path, &c1, ipc_err, sizeof(ipc_err)),
                "failed to connect local client 1");
    (void)debug_ctl_poll(&srv, cpu, board, mem, false);
    ASSERT_TRUE(emu_ipc_local_connect(sock_path, &c2, ipc_err, sizeof(ipc_err)),
                "failed to connect local client 2");
    (void)debug_ctl_poll(&srv, cpu, board, mem, false);

    char resp[8192];

    /* 1. help on client 1 */
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "help", resp, sizeof(resp)),
                "help failed");
    ASSERT_TRUE(strstr(resp, "OK help") != NULL, "missing OK help");
    ASSERT_TRUE(strstr(resp, "sample") != NULL, "help missing sample command");
    ASSERT_TRUE(strstr(resp, "audio") != NULL, "help missing audio command");

    /* 2. state on client 2 */
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "state", resp, sizeof(resp)),
                "state failed");
    ASSERT_TRUE(strstr(resp, "OK state paused=false halted=false instr=0 ") != NULL &&
                strstr(resp, "vram_nonzero=") != NULL &&
                strstr(resp, "vram_nonbg=") != NULL &&
                strstr(resp, "video_ctrl=") != NULL,
                "unexpected initial state reply");

    /* 3. pause -> cpu_paused synced */
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "pause", resp, sizeof(resp)),
                "pause failed");
    ASSERT_TRUE(strstr(resp, "OK pause paused=true ") != NULL, "expected paused=true");
    ASSERT_TRUE(srv.paused && board->console.cpu_paused, "console cpu_paused not synced");

    /* 4. step 5 executes exactly 5 authentic ROM instructions and stays paused */
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "step 5", resp, sizeof(resp)),
                "step 5 failed");
    ASSERT_TRUE(strstr(resp, "OK step paused=true ") != NULL, "expected step paused=true");
    ASSERT_TRUE(cpu->instr_count == 5U, "expected instr_count == 5 after step 5");

    /* 5. break add / list / del / clear */
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "break 0xF8007164", resp, sizeof(resp)),
                "break add failed");
    ASSERT_TRUE(strstr(resp, "OK break vma=0xF8007164 count=1") != NULL, "unexpected break add reply");
    ASSERT_TRUE(debug_ctl_has_breakpoint(&srv, UINT32_C(0xF8007164)), "breakpoint missing");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "break list", resp, sizeof(resp)),
                "break list failed");
    ASSERT_TRUE(strstr(resp, "bp[0] = 0xF8007164") != NULL && strstr(resp, "OK break count=1") != NULL,
                "unexpected break list reply");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "break del 0xF8007164", resp, sizeof(resp)),
                "break del failed");
    ASSERT_TRUE(strstr(resp, "OK break del=0xF8007164 count=0") != NULL, "unexpected break del reply");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "break 0xF8007162", resp, sizeof(resp)),
                "break re-add failed");
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "break clear", resp, sizeof(resp)),
                "break clear failed");
    ASSERT_TRUE(strstr(resp, "OK break cleared") != NULL && srv.num_breakpoints == 0U,
                "break clear failed");

    /* 6. trace on / off */
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "trace on", resp, sizeof(resp)),
                "trace on failed");
    ASSERT_TRUE(cpu->trace_enabled && strstr(resp, "OK trace enabled=true") != NULL,
                "trace on did not enable");
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "trace off", resp, sizeof(resp)),
                "trace off failed");
    ASSERT_TRUE(!cpu->trace_enabled && strstr(resp, "OK trace enabled=false") != NULL,
                "trace off did not disable");

    /* 7. regs, bt, mem, pma, hw (all side-effect-free) */
    uint64_t instr_before_inspect = cpu->instr_count;
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "regs", resp, sizeof(resp)),
                "regs failed");
    ASSERT_TRUE(strstr(resp, "OK regs") != NULL && strstr(resp, "PC           =") != NULL &&
                strstr(resp, "CR           =") != NULL,
                "regs missing expected fields");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "bt 8", resp, sizeof(resp)),
                "bt failed");
    ASSERT_TRUE(strstr(resp, "OK bt frames=") != NULL, "bt missing OK bt");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "mem 0xF8007162 4", resp, sizeof(resp)),
                "mem failed");
    ASSERT_TRUE(strstr(resp, "OK mem vma=0xF8007162 count=4") != NULL &&
                strstr(resp, "0xF8007164") != NULL,
                "mem peek missing expected ROM addresses");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "pma 0x00000000 2", resp, sizeof(resp)),
                "pma failed");
    ASSERT_TRUE(strstr(resp, "OK pma pma=0x00000000 count=2") != NULL,
                "pma peek missing OK pma");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "hw", resp, sizeof(resp)),
                "hw failed");
    ASSERT_TRUE(strstr(resp, "merlin") != NULL && strstr(resp, "scsi") != NULL &&
                strstr(resp, "OK hw") != NULL,
                "hw missing expected sections");
    ASSERT_TRUE(cpu->instr_count == instr_before_inspect,
                "inspect commands must not advance instr_count");

    /* 8. cont + sample 200 */
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "cont", resp, sizeof(resp)),
                "cont failed");
    ASSERT_TRUE(!srv.paused && !board->console.cpu_paused &&
                strstr(resp, "OK cont paused=false") != NULL,
                "cont did not resume");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "sample 200", resp, sizeof(resp)),
                "sample 200 failed");
    ASSERT_TRUE(strstr(resp, "OK sample executed=200") != NULL, "sample 200 unexpected reply");
    ASSERT_TRUE(cpu->instr_count == 205U, "expected instr_count == 205 after sample 200");

    /* 9. keydown / keyup / mouse */
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "keydown Space", resp, sizeof(resp)),
                "keydown failed");
    ASSERT_TRUE(strstr(resp, "OK keydown name=Space") != NULL, "unexpected keydown reply");
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "keyup Space", resp, sizeof(resp)),
                "keyup failed");
    ASSERT_TRUE(strstr(resp, "OK keyup name=Space") != NULL, "unexpected keyup reply");
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "mouse 3 -2 1", resp, sizeof(resp)),
                "mouse failed");
    ASSERT_TRUE(strstr(resp, "OK mouse dx=3 dy=-2 buttons=0x01") != NULL, "unexpected mouse reply");

    /* 10. dump & dump-panel (paused badge visible when paused) */
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "pause", resp, sizeof(resp)),
                "pause before dump failed");
    char cmd_buf[512];
    snprintf(cmd_buf, sizeof(cmd_buf), "dump %s", pbm_path);
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, cmd_buf, resp, sizeof(resp)),
                "dump failed");
    ASSERT_TRUE(strstr(resp, "OK dump path=") != NULL && path_exists(pbm_path),
                "dump did not create PBM");

    snprintf(cmd_buf, sizeof(cmd_buf), "dump-panel %s", ppm_path);
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, cmd_buf, resp, sizeof(resp)),
                "dump-panel failed");
    ASSERT_TRUE(strstr(resp, "OK dump-panel path=") != NULL && path_exists(ppm_path),
                "dump-panel did not create PPM");

    /* 11. Halted CPU post-mortem inspection: inspect/dump succeed, run cmds cleanly error */
    cpu->halted = true;
    cpu->last_status = IVORY_HALTED;
    srv.paused = false;
    board->console.cpu_halted = true;
    board->console.cpu_paused = false;
    uint64_t halted_instr = cpu->instr_count;

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "state", resp, sizeof(resp)),
                "halted state failed");
    ASSERT_TRUE(strstr(resp, "OK state paused=false halted=true ") != NULL,
                "halted state did not report halted=true");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "regs", resp, sizeof(resp)),
                "halted regs failed");
    ASSERT_TRUE(strstr(resp, "OK regs") != NULL, "halted regs missing OK regs");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "bt 8", resp, sizeof(resp)),
                "halted bt failed");
    ASSERT_TRUE(strstr(resp, "OK bt frames=") != NULL, "halted bt missing OK bt");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "hw", resp, sizeof(resp)),
                "halted hw failed");
    ASSERT_TRUE(strstr(resp, "OK hw") != NULL && strstr(resp, "dmac0_mode=") != NULL &&
                strstr(resp, "pit c0=") != NULL &&
                strstr(resp, "mac=02:00:CA:FE:BA:BE") != NULL &&
                strstr(resp, "target5 : kind=tape ") != NULL,
                "halted hw missing expected eth/pit/scsi-tape fields");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "mem 0xF8007162 2", resp, sizeof(resp)),
                "halted mem failed");
    ASSERT_TRUE(strstr(resp, "OK mem vma=0xF8007162 count=2") != NULL,
                "halted mem missing OK mem");

    snprintf(cmd_buf, sizeof(cmd_buf), "dump-panel %s", ppm_path);
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, cmd_buf, resp, sizeof(resp)),
                "halted dump-panel failed");
    ASSERT_TRUE(strstr(resp, "OK dump-panel path=") != NULL && path_exists(ppm_path),
                "halted dump-panel failed to write PPM");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "cont", resp, sizeof(resp)),
                "halted cont recv failed");
    ASSERT_TRUE(strstr(resp, "ERR cont cpu is halted") != NULL, "halted cont must error");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "step 1", resp, sizeof(resp)),
                "halted step recv failed");
    ASSERT_TRUE(strstr(resp, "ERR step cpu is halted") != NULL, "halted step must error");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "sample 10", resp, sizeof(resp)),
                "halted sample recv failed");
    ASSERT_TRUE(strstr(resp, "ERR sample cpu is halted") != NULL, "halted sample must error");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "key Space", resp, sizeof(resp)),
                "halted key recv failed");
    ASSERT_TRUE(strstr(resp, "ERR key cpu is halted") != NULL, "halted key must error");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "type hi", resp, sizeof(resp)),
                "halted type recv failed");
    ASSERT_TRUE(strstr(resp, "ERR type cpu is halted") != NULL, "halted type must error");

    ASSERT_TRUE(cpu->halted && !srv.paused && !board->console.cpu_paused &&
                cpu->instr_count == halted_instr,
                "halted inspection mutated halt/pause state or instr_count");

    /* 12. nmi from halted state with valid 0o5101 trap vector (EMULATOR mode) wakes CPU */
    {
        uint32_t reset_vec_pma = IVORY_TRAP_VECTOR_BASE_PMA + (uint32_t)IVORY_TRAP_RESET;
        mem->ram[reset_vec_pma] = ivory_make_word(IVORY_CDR_NORMAL, DTP_EVEN_PC, UINT32_C(0xF8007162));
        cpu->cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "nmi", resp, sizeof(resp)),
                    "nmi failed");
        ASSERT_TRUE(strstr(resp, "OK nmi pc=EVEN:0xF8007162 halted=false") != NULL && !cpu->halted,
                    "nmi did not wake CPU to 0o5101 vector");

        /* 12b. nmi while running Lisp (non-FEP stack, valid 0o5101) injects SLB c-h-Function and traps */
        cpu->halted = false;
        cpu->cr.bits.trap_mode = IVORY_TRAP_MODE_EMULATOR;
        cpu->fp.q.pointer = UINT32_C(0xF600503A);
        cpu->pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, UINT32_C(0x80810E4E));
        uint16_t kbd_before = board->console.kbd_head;
        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "nmi", resp, sizeof(resp)),
                    "nmi in Lisp mode failed");
        ASSERT_TRUE(strstr(resp, "OK nmi pc=EVEN:0xF8007162 halted=false status=2 (TRAP_TAKEN)") != NULL,
                    "nmi in Lisp mode did not vector to 0o5101");
        uint16_t kbd_added = (uint16_t)((board->console.kbd_head + XL1200_KBD_QUEUE_CAP - kbd_before) %
                                        XL1200_KBD_QUEUE_CAP);
        ASSERT_TRUE(kbd_added == 7U && !board->console.kbd_nmi_pending,
                    "nmi in Lisp mode did not enqueue 6-packet SLB c-h-Function chord + ALL-KEYS-UP");

        /* 12c. nmi while already running on FEP stack is a safe no-op (never halts or clobbers state) */
        cpu->halted = false;
        cpu->cr.bits.trap_mode = IVORY_TRAP_MODE_FEP;
        cpu->fp.q.pointer = UINT32_C(0xF8000100);
        cpu->pc = ivory_make_word(IVORY_CDR_NEXT, DTP_EVEN_PC, UINT32_C(0xF800E2E0));
        mem->ram[reset_vec_pma] = ivory_make_word(IVORY_CDR_NEXT, DTP_NULL, 0U);
        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "nmi", resp, sizeof(resp)),
                    "nmi in FEP shell failed");
        ASSERT_TRUE(strstr(resp, "OK nmi pc=EVEN:0xF800E2E0 halted=false status=0 (OK)") != NULL &&
                    !cpu->halted,
                    "nmi while already in FEP shell must not halt CPU");
    }

    /* 13. reset (warm VMEbus INIT) preserves Main RAM marker while resetting PC to 0xFFFE0040 */
    {
        const uint32_t marker_idx = UINT32_C(0x00001234);
        const IvoryWord marker_val = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0xCAFEBABE));
        mem->ram[marker_idx] = marker_val;
        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "reset", resp, sizeof(resp)),
                    "reset failed");
        ASSERT_TRUE(strstr(resp, "OK reset pc=EVEN:0xFFFE0040 halted=false") != NULL,
                    "reset unexpected reply");
        ASSERT_TRUE(mem->ram[marker_idx].raw == marker_val.raw,
                    "warm reset must preserve Main RAM");

        /* 14. power-reset clears Main RAM marker while preserving Boot PROM */
        IvoryWord prom_before = mem->boot_prom[0x40];
        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "power-reset", resp, sizeof(resp)),
                    "power-reset failed");
        ASSERT_TRUE(strstr(resp, "OK power-reset pc=EVEN:0xFFFE0040 halted=false") != NULL,
                    "power-reset unexpected reply");
        ASSERT_TRUE(mem->ram[marker_idx].raw == 0U,
                    "power-reset must clear Main RAM");
        ASSERT_TRUE(mem->boot_prom[0x40].raw == prom_before.raw,
                    "power-reset must preserve Boot PROM");

        /* 14b. power-reset with boot_rom_path wipes RAM, reloads ROM over section[0], and boots entry_vma */
        const uint32_t free_ram_idx = UINT32_C(0x00020000);
        srv.boot_rom_path = rom_path;
        srv.boot_rom_hi_path = rom_hi_path;
        srv.boot_entry_vma = entry_vma;
        mem->ram[marker_idx] = marker_val;
        mem->ram[free_ram_idx] = marker_val;
        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "power-reset", resp, sizeof(resp)),
                    "power-reset with boot_rom_path failed");
        char expected_pc[64];
        snprintf(expected_pc, sizeof(expected_pc), "OK power-reset pc=EVEN:0x%08X halted=false",
                 entry_vma);
        ASSERT_TRUE(strstr(resp, expected_pc) != NULL,
                    "power-reset with boot_rom_path did not reset PC to entry_vma");
        ASSERT_TRUE(mem->ram[free_ram_idx].raw == 0U,
                    "power-reset with boot_rom_path must wipe stale RAM outside ROM sections");
        ASSERT_TRUE(mem->ram[marker_idx].raw != marker_val.raw && mem->ram[marker_idx].raw != 0U,
                    "power-reset with boot_rom_path must reload ROM into section[0]");
        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "step 100", resp, sizeof(resp)),
                    "step 100 after power-reset ROM reload failed");
        ASSERT_TRUE(strstr(resp, "OK step ") != NULL && !cpu->halted,
                    "CPU halted or errored executing reloaded ROM after power-reset");

        /* 14c. Powered-off machine: cont is refused, status reports it, power-on boots + runs */
        {
            bool saved_paused = srv.paused;
            srv.powered_off = true;
            srv.paused = true;
            ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "cont", resp, sizeof(resp)),
                        "cont while powered off: no reply");
            ASSERT_TRUE(strstr(resp, "ERR cont machine is powered off") != NULL,
                        "cont must be refused while powered off");
            ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "state", resp, sizeof(resp)),
                        "state while powered off: no reply");
            ASSERT_TRUE(strstr(resp, "powered_off=true") != NULL, "state must report powered_off=true");
            ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "power-on", resp, sizeof(resp)),
                        "power-on: no reply");
            char expected_on[64];
            snprintf(expected_on, sizeof(expected_on), "OK power-on pc=EVEN:0x%08X", entry_vma);
            ASSERT_TRUE(strstr(resp, expected_on) != NULL, "power-on did not boot the Boot PROM entry");
            ASSERT_TRUE(!srv.powered_off && !srv.paused, "power-on must clear powered_off and run");
            srv.paused = saved_paused;
            board->console.cpu_paused = saved_paused;
            printf("PASS: powered-off cont refusal + power-on\n");
        }
        srv.boot_rom_path = NULL;
        srv.boot_rom_hi_path = NULL;
        srv.boot_entry_vma = 0U;
    }

    /* 15. status alias + serial-rx (re-install ROM into Main RAM after power-reset cleared RAM) */
    {
        IfepImage rom_img2;
        ASSERT_TRUE(ifep_load_rom_files(rom_path, rom_hi_path, &rom_img2) == IVORY_OK, "ifep_load_file reload failed");
        ASSERT_TRUE(ifep_install(&rom_img2, mem) == IVORY_OK, "ifep_install reload failed");
        ifep_free(&rom_img2);
    }
    api->ivory_cpu_reset(cpu, entry_vma);
    srv.paused = false;
    board->console.cpu_halted = false;
    board->console.cpu_paused = false;

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "status", resp, sizeof(resp)),
                "status failed");
    ASSERT_TRUE(strstr(resp, "OK status paused=") != NULL && strstr(resp, "watch_hit=true") == NULL,
                "status reply missing expected fields");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "serial-rx 0 41", resp, sizeof(resp)),
                "serial-rx failed");
    ASSERT_TRUE(strstr(resp, "OK serial-rx ch=0 byte=0x41") != NULL,
                "serial-rx unexpected reply");

    /* 16. COW checkpoints: take, list, config, pin, unpin, rewind, goto, del */
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "pause", resp, sizeof(resp)),
                "pause before ckpt failed");
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "step 10", resp, sizeof(resp)),
                "step 10 before ckpt failed");
    uint64_t ckpt1_instr = cpu->instr_count;
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "ckpt take pre", resp, sizeof(resp)),
                "ckpt take pre failed");
    ASSERT_TRUE(strstr(resp, "OK ckpt id=1 ") != NULL, "expected ckpt id=1");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "ckpt config interval 0 max 8 ttl 3600",
                                  resp, sizeof(resp)),
                "ckpt config failed");
    ASSERT_TRUE(strstr(resp, "OK ckpt config max=8 ttl=3600 interval=0") != NULL,
                "ckpt config unexpected reply");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "ckpt pin 1", resp, sizeof(resp)),
                "ckpt pin 1 failed");
    ASSERT_TRUE(strstr(resp, "OK ckpt pin id=1 pinned=true") != NULL, "ckpt pin reply mismatch");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "ckpt list", resp, sizeof(resp)),
                "ckpt list failed");
    ASSERT_TRUE(strstr(resp, "OK ckpt count=1") != NULL && strstr(resp, "pre") != NULL,
                "ckpt list missing checkpoint #1");

    /* Advance and mutate RAM, then rewind back to ckpt #1 */
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "step 25", resp, sizeof(resp)),
                "step 25 after ckpt failed");
    ASSERT_TRUE(cpu->instr_count == ckpt1_instr + 25U, "expected +25 instructions");
    const uint32_t ckpt_marker_pma = UINT32_C(0x00010000);
    const uint64_t ckpt_marker_orig = mem->ram[ckpt_marker_pma].raw;
    const IvoryWord ckpt_marker_val = ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UINT32_C(0xDEADBEEF));
    ASSERT_TRUE(core_loader.api->ivory_mem_raw_write_pma(mem, ckpt_marker_pma, ckpt_marker_val) == IVORY_OK,
                "raw_write_pma marker failed");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "rewind 1", resp, sizeof(resp)),
                "rewind 1 failed");
    ASSERT_TRUE(strstr(resp, "OK rewind id=1 ") != NULL && cpu->instr_count == ckpt1_instr,
                "rewind 1 did not restore instr_count");
    ASSERT_TRUE(mem->ram[ckpt_marker_pma].raw == ckpt_marker_orig,
                "rewind 1 did not restore RAM word");

    /* goto replays forward deterministically from ckpt #1 */
    {
        char goto_cmd[64];
        snprintf(goto_cmd, sizeof(goto_cmd), "goto %llu", (unsigned long long)(ckpt1_instr + 15U));
        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, goto_cmd, resp, sizeof(resp)),
                    "goto failed");
        ASSERT_TRUE(strstr(resp, "OK goto ") != NULL &&
                    strstr(resp, "ckpt=1 ") != NULL &&
                    strstr(resp, "stopped=target ") != NULL &&
                    cpu->instr_count == ckpt1_instr + 15U,
                    "goto did not reach exact target instruction");
    }

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "ckpt unpin 1", resp, sizeof(resp)),
                "ckpt unpin 1 failed");
    ASSERT_TRUE(strstr(resp, "OK ckpt pin id=1 pinned=false") != NULL, "ckpt unpin reply mismatch");

    /* 17. Write watchpoints: add pma/vma, list, trigger hit via raw write, inspect status, clear */
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "watch pma 0x00010001", resp, sizeof(resp)),
                "watch pma failed");
    ASSERT_TRUE(strstr(resp, "OK watch idx=0 kind=pma addr=0x00010001") != NULL,
                "watch pma unexpected reply");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "watch vma 0xF8010002", resp, sizeof(resp)),
                "watch vma failed");
    ASSERT_TRUE(strstr(resp, "OK watch idx=1 kind=vma addr=0xF8010002") != NULL,
                "watch vma unexpected reply");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "watch list", resp, sizeof(resp)),
                "watch list failed");
    ASSERT_TRUE(strstr(resp, "OK watch count=2") != NULL &&
                strstr(resp, "0x00010001") != NULL &&
                strstr(resp, "0xF8010002") != NULL,
                "watch list missing entries");

    ASSERT_TRUE(core_loader.api->ivory_mem_raw_write_pma(
                    mem, UINT32_C(0x00010001),
                    ivory_make_word(IVORY_CDR_NORMAL, DTP_FIXNUM, UINT32_C(0x13572468))) == IVORY_OK,
                "raw_write_pma watch trigger failed");
    ASSERT_TRUE(mem->watch_hit && mem->watch_hit_pma == UINT32_C(0x00010001),
                "watchpoint did not latch hit");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "status", resp, sizeof(resp)),
                "status on watch_hit failed");
    ASSERT_TRUE(strstr(resp, "watch_hit=true") != NULL &&
                strstr(resp, "watch_pma=0x00010001") != NULL,
                "status did not report watch_hit details");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "watch clear", resp, sizeof(resp)),
                "watch clear failed");
    ASSERT_TRUE(strstr(resp, "OK watch cleared") != NULL && !mem->watch_hit,
                "watch clear did not clear watchpoints/hit");

    /* 18. Persistent sparse .snap save & load */
    {
        uint64_t saved_instr = cpu->instr_count;
        uint32_t saved_pc = (uint32_t)cpu->pc.q.pointer;
        snprintf(cmd_buf, sizeof(cmd_buf), "save %s", snap_path);
        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, cmd_buf, resp, sizeof(resp)),
                    "save snap failed");
        ASSERT_TRUE(strstr(resp, "OK save path=") != NULL && path_exists(snap_path),
                    "save did not create .snap file");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "step 12", resp, sizeof(resp)),
                    "step 12 after save failed");
        ASSERT_TRUE(cpu->instr_count == saved_instr + 12U, "expected +12 after save");

        snprintf(cmd_buf, sizeof(cmd_buf), "load %s", snap_path);
        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, cmd_buf, resp, sizeof(resp)),
                    "load snap failed");
        ASSERT_TRUE(strstr(resp, "OK load path=") != NULL &&
                    cpu->instr_count == saved_instr &&
                    (uint32_t)cpu->pc.q.pointer == saved_pc,
                    "load did not restore saved instr_count & PC");
    }

    /* 19. Live hot-reload of libivory_core (.so / .dll) */
    {
        uint64_t pre_reload_instr = cpu->instr_count;
        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "reload", resp, sizeof(resp)),
                    "reload failed");
        ASSERT_TRUE(strstr(resp, "OK reload gen=2 reloads=1") != NULL &&
                    core_loader.reload_count == 1U,
                    "reload reply/counter mismatch");
        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "step 5", resp, sizeof(resp)),
                    "step 5 after reload failed");
        ASSERT_TRUE(cpu->instr_count == pre_reload_instr + 5U,
                    "stepping after live reload failed");
    }

    /* 19b. Live clock mode query/switching & hw clock= output */
    {
        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "clock", resp, sizeof(resp)),
                    "clock query failed");
        ASSERT_TRUE(strstr(resp, "OK clock mode=deterministic") != NULL &&
                    !srv.realtime_clock && !cpu->external_clock,
                    "expected default deterministic clock mode");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "hw", resp, sizeof(resp)),
                    "hw (deterministic) failed");
        ASSERT_TRUE(strstr(resp, "clock=deterministic") != NULL,
                    "hw missing clock=deterministic");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "clock realtime", resp, sizeof(resp)),
                    "clock realtime failed");
        ASSERT_TRUE(strstr(resp, "OK clock mode=realtime") != NULL &&
                    srv.realtime_clock && cpu->external_clock,
                    "clock realtime did not enable external_clock");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "clock", resp, sizeof(resp)),
                    "clock query (realtime) failed");
        ASSERT_TRUE(strstr(resp, "OK clock mode=realtime") != NULL,
                    "clock query did not reflect realtime");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "hw", resp, sizeof(resp)),
                    "hw (realtime) failed");
        ASSERT_TRUE(strstr(resp, "clock=realtime") != NULL,
                    "hw missing clock=realtime");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "clock invalid", resp, sizeof(resp)),
                    "clock invalid failed");
        ASSERT_TRUE(strstr(resp, "ERR clock") != NULL,
                    "expected ERR for invalid clock mode");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "clock deterministic", resp, sizeof(resp)),
                    "clock deterministic failed");
        ASSERT_TRUE(strstr(resp, "OK clock mode=deterministic") != NULL &&
                    !srv.realtime_clock && !cpu->external_clock,
                    "clock deterministic did not restore deterministic mode");
    }

    /* 19c. Hardware idle-yield control & Y4M video recording (default 1024x874 overscan trim) */
    {
        char y4m_path[320];
        snprintf(y4m_path, sizeof(y4m_path), "%s/test_ivory_dbg_%u.y4m", tmp_dir, pid);

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "idle-yield status", resp, sizeof(resp)),
                    "idle-yield status failed");
        ASSERT_TRUE(strstr(resp, "OK idle-yield enabled=on count=0 us=0") != NULL,
                    "unexpected initial idle-yield status reply");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "idle-yield off", resp, sizeof(resp)),
                    "idle-yield off failed");
        ASSERT_TRUE(strstr(resp, "OK idle-yield enabled=off") != NULL && !srv.idle_yield_enabled,
                    "idle-yield off did not disable");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "idle-yield on", resp, sizeof(resp)),
                    "idle-yield on failed");
        ASSERT_TRUE(strstr(resp, "OK idle-yield enabled=on") != NULL && srv.idle_yield_enabled,
                    "idle-yield on did not enable");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "idle-yield bogus", resp, sizeof(resp)),
                    "idle-yield bogus failed");
        ASSERT_TRUE(strstr(resp, "ERR idle-yield") != NULL, "expected ERR for invalid idle-yield");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "hw", resp, sizeof(resp)),
                    "hw idle-yield check failed");
        ASSERT_TRUE(strstr(resp, "run_light=") != NULL &&
                    strstr(resp, "irq_cached=") != NULL &&
                    strstr(resp, "idle_yield=on") != NULL &&
                    strstr(resp, "mlock=off") != NULL,
                    "hw missing Wave 11 merlin/idle_yield/mlock fields");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "record status", resp, sizeof(resp)),
                    "record status (inactive) failed");
        ASSERT_TRUE(strstr(resp, "OK record active=false") != NULL,
                    "expected record active=false initially");

        snprintf(cmd_buf, sizeof(cmd_buf), "record start %s 10", y4m_path);
        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, cmd_buf, resp, sizeof(resp)),
                    "record start failed");
        ASSERT_TRUE(strstr(resp, "OK record start ") != NULL &&
                    strstr(resp, "fps=10 size=1024x874 frames=1") != NULL &&
                    srv.video_rec.active,
                    "record start unexpected reply");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "record status", resp, sizeof(resp)),
                    "record status (active) failed");
        ASSERT_TRUE(strstr(resp, "OK record active=true fps=10 frames=1") != NULL,
                    "record status did not report active=true");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "record stop", resp, sizeof(resp)),
                    "record stop failed");
        ASSERT_TRUE(strstr(resp, "OK record stop ") != NULL &&
                    strstr(resp, "frames=2") != NULL &&
                    !srv.video_rec.active && path_exists(y4m_path),
                    "record stop unexpected reply or missing file");

        FILE *yfp = fopen(y4m_path, "rb");
        ASSERT_TRUE(yfp != NULL, "failed to open recorded y4m");
        char yhdr[64];
        memset(yhdr, 0, sizeof(yhdr));
        ASSERT_TRUE(fread(yhdr, 1U, 45U, yfp) == 45U, "short y4m header");
        fclose(yfp);
        emu_unlink_file(y4m_path);
        ASSERT_TRUE(strncmp(yhdr, "YUV4MPEG2 W1024 H874 F10:1 Ip A1:1 C420mpeg2\n", 45U) == 0,
                    "unexpected YUV4MPEG2 header from debug_ctl record");
    }

    /* 19d. Live scsi list / attach / detach commands */
    {
        char scsi_disk_path[320];
        snprintf(scsi_disk_path, sizeof(scsi_disk_path), "%s/test_ctl_disk_%u.raw", tmp_dir, pid);
        FILE *dfp = fopen(scsi_disk_path, "wb");
        ASSERT_TRUE(dfp != NULL, "failed to create temp scsi disk");
        uint8_t sec[1280];
        memset(sec, 0x5A, sizeof(sec));
        ASSERT_TRUE(fwrite(sec, 1U, sizeof(sec), dfp) == sizeof(sec), "short temp scsi disk write");
        fclose(dfp);

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "scsi list", resp, sizeof(resp)),
                    "scsi list (initial) failed");
        ASSERT_TRUE(strstr(resp, "target5 : kind=tape") != NULL &&
                    strstr(resp, "OK scsi targets=1") != NULL,
                    "expected 1 initial scsi target (tape target5)");

        snprintf(cmd_buf, sizeof(cmd_buf), "scsi attach 2 disk %s overlay", scsi_disk_path);
        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, cmd_buf, resp, sizeof(resp)),
                    "scsi attach failed");
        ASSERT_TRUE(strstr(resp, "OK scsi attach target=2 kind=disk") != NULL &&
                    board->scsi.targets[2].attached && board->scsi.targets[2].overlay_enabled,
                    "scsi attach target=2 unexpected reply or state");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "scsi list", resp, sizeof(resp)),
                    "scsi list (after attach) failed");
        ASSERT_TRUE(strstr(resp, "target2 : kind=disk") != NULL &&
                    strstr(resp, "target5 : kind=tape") != NULL &&
                    strstr(resp, "OK scsi targets=2") != NULL,
                    "scsi list did not show target2 and target5");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "scsi detach 2", resp, sizeof(resp)),
                    "scsi detach failed");
        ASSERT_TRUE(strstr(resp, "OK scsi detach target=2") != NULL &&
                    !board->scsi.targets[2].attached,
                    "scsi detach did not detach target2");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "scsi attach 7 disk invalid.raw ro", resp, sizeof(resp)),
                    "scsi attach invalid target failed");
        ASSERT_TRUE(strstr(resp, "ERR scsi") != NULL, "expected ERR for target 7");
        emu_unlink_file(scsi_disk_path);
    }

    /* 19e. Live keymap status / list / set commands */
    {
        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "keymap", resp, sizeof(resp)),
                    "keymap status failed");
        ASSERT_TRUE(strstr(resp, "OK keymap id=xl1200 tag=XL name=") != NULL,
                    "unexpected initial keymap status reply");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "keymap list", resp, sizeof(resp)),
                    "keymap list failed");
        ASSERT_TRUE(strstr(resp, "xl1200") != NULL &&
                    strstr(resp, "ncd-n101") != NULL &&
                    strstr(resp, "sun-type-4") != NULL &&
                    strstr(resp, "OK keymap count=9") != NULL,
                    "unexpected keymap list reply");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "keymap set ncd-n101", resp, sizeof(resp)),
                    "keymap set ncd-n101 failed");
        ASSERT_TRUE(strstr(resp, "OK keymap id=ncd-n101 tag=NCD") != NULL,
                    "keymap set ncd-n101 unexpected reply");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "keymap set sun4", resp, sizeof(resp)),
                    "keymap set sun4 alias failed");
        ASSERT_TRUE(strstr(resp, "OK keymap id=sun-type-4 tag=SUN4") != NULL,
                    "keymap set sun4 alias did not resolve to sun-type-4");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "keymap set xl1200", resp, sizeof(resp)),
                    "keymap set xl1200 failed");
        ASSERT_TRUE(strstr(resp, "OK keymap id=xl1200 tag=XL") != NULL,
                    "keymap set xl1200 unexpected reply");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "keymap set nope", resp, sizeof(resp)),
                    "keymap set nope failed");
        ASSERT_TRUE(strstr(resp, "ERR unknown keymap 'nope'") != NULL,
                    "expected ERR for unknown keymap 'nope'");
    }

    /* 19f. Live vme-list, color-dump, hw/status color+IVPV fields & reload preservation */
    {
        char color_ppm_path[320];
        snprintf(color_ppm_path, sizeof(color_ppm_path), "%s/test_ivory_color_%u.ppm", tmp_dir, pid);
        (void)emu_unlink_file(color_ppm_path);

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "vme-list", resp, sizeof(resp)),
                    "vme-list (empty) failed");
        ASSERT_TRUE(strstr(resp, "OK vme-list count=0") != NULL,
                    "expected OK vme-list count=0 initially");

        /* color-dump errors cleanly when no color display is attached */
        snprintf(cmd_buf, sizeof(cmd_buf), "color-dump %s", color_ppm_path);
        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, cmd_buf, resp, sizeof(resp)),
                    "color-dump (unattached) failed");
        ASSERT_TRUE(strstr(resp, "ERR color-dump no color display attached") != NULL,
                    "expected ERR color-dump when no color board attached");

        CtlDummyVmeCard ctl_vme;
        ctl_vme.irq_mask = (uint8_t)(1U << 3); /* IRQ4 */
        uint32_t vme_slot = 99U;
        ASSERT_TRUE(core_loader.api->vme_bus_register(board->vme, UINT32_C(0x20000000), 0x400U,
                                                      VME_ASPACE_A32, 0x61U, &ctl_vme,
                                                      &k_ctl_dummy_vme_ops, &vme_slot) == IVORY_OK,
                    "vme_bus_register for vme-list test failed");

        uint32_t uni_slot = 99U;
        uint32_t pv_slot = 99U;
        ASSERT_TRUE(core_loader.api->vme_univision_attach(board, VME_UNIVISION_DEFAULT_BASE,
                                                          1280U, 1024U, 32U, &uni_slot) == IVORY_OK,
                    "vme_univision_attach failed");
        ASSERT_TRUE(core_loader.api->vme_ivpv_attach(board, VME_IVPV_DEFAULT_BASE, &pv_slot) == IVORY_OK,
                    "vme_ivpv_attach failed");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "vme-list", resp, sizeof(resp)),
                    "vme-list (populated) failed");
        ASSERT_TRUE(strstr(resp, "slot0 : kind=none name=TestDummyVME base=0x20000000..0x200003FF") != NULL &&
                    strstr(resp, "irq_mask=0x08 vec=0x61") != NULL &&
                    strstr(resp, "kind=univision") != NULL &&
                    strstr(resp, "kind=ivpv") != NULL &&
                    strstr(resp, "OK vme-list count=3") != NULL,
                    "vme-list populated reply mismatch");

        /* Enable Univision video via direct VME write + set a pending pv_idle_yield_us to test status/hw */
        ASSERT_TRUE(core_loader.api->merlin_io_write(
                        board, MERLIN_VME_DIRECT_AM_PMA,
                        ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, 2U)) == IVORY_OK,
                    "direct_am write failed");
        ASSERT_TRUE(core_loader.api->ivory_mem_raw_write_pma(
                        mem, MERLIN_VME_DIRECT_BASE_PMA | ((VME_UNIVISION_DEFAULT_BASE & UINT32_C(0x3FFFFFFF)) >> 2),
                        ivory_make_word(IVORY_CDR_NEXT, DTP_FIXNUM, UNIVISION_STATUS_VIDEO_ENB)) == IVORY_OK,
                    "univision VIDEO_ENB write failed");
        board->pv_idle_yield_us = 2500U;

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "status", resp, sizeof(resp)),
                    "status (with color+ivpv) failed");
        ASSERT_TRUE(strstr(resp, "pv_idle_yield_us=2500") != NULL &&
                    strstr(resp, "idle_yield_count=") != NULL &&
                    strstr(resp, "color_active=true") != NULL &&
                    strstr(resp, "color_size=1280x1024") != NULL &&
                    strstr(resp, "color_bpp=32") != NULL,
                    "status missing pv_idle_yield_us or color display fields");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "hw", resp, sizeof(resp)),
                    "hw (with vme+color) failed");
        ASSERT_TRUE(strstr(resp, "vme     : bus=active slots=3 irq_mask=0x08") != NULL &&
                    strstr(resp, "color   : slot=1 active=true size=1280x1024 bpp=32") != NULL,
                    "hw missing expected vme/color summary lines");
        board->pv_idle_yield_us = 0U;

        /* color-dump writes a valid binary P6 PPM (1280x1024) */
        snprintf(cmd_buf, sizeof(cmd_buf), "color-dump %s", color_ppm_path);
        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, cmd_buf, resp, sizeof(resp)),
                    "color-dump failed");
        ASSERT_TRUE(strstr(resp, "OK color-dump path=") != NULL &&
                    strstr(resp, "width=1280 height=1024 bpp=32 active=true") != NULL &&
                    path_exists(color_ppm_path),
                    "color-dump reply mismatch or missing PPM");
        {
            FILE *cfp = fopen(color_ppm_path, "rb");
            ASSERT_TRUE(cfp != NULL, "failed to open color-dump PPM");
            char chdr[32];
            memset(chdr, 0, sizeof(chdr));
            ASSERT_TRUE(fread(chdr, 1U, 17U, cfp) == 17U, "short color-dump PPM header");
            fclose(cfp);
            ASSERT_TRUE(strncmp(chdr, "P6\n1280 1024\n255\n", 17U) == 0,
                        "unexpected P6 PPM header from color-dump");
        }
        (void)emu_unlink_file(color_ppm_path);

        /* Reload while real Univision + IVPV + custom VME cards are attached -> vme_bus_rebind_ops preserves all */
        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "reload", resp, sizeof(resp)),
                    "reload with vme cards failed");
        ASSERT_TRUE(strstr(resp, "OK reload ") != NULL, "reload with vme cards did not return OK");
        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "vme-list", resp, sizeof(resp)),
                    "vme-list after reload failed");
        ASSERT_TRUE(strstr(resp, "OK vme-list count=3") != NULL &&
                    strstr(resp, "TestDummyVME") != NULL &&
                    strstr(resp, "kind=univision") != NULL &&
                    strstr(resp, "kind=ivpv") != NULL,
                    "vme-list lost slots across reload");

        /* color-dump still works after hot-reload (proves rebind of VME_CARD_UNIVISION ops) */
        snprintf(cmd_buf, sizeof(cmd_buf), "color-dump %s", color_ppm_path);
        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, cmd_buf, resp, sizeof(resp)),
                    "color-dump after reload failed");
        ASSERT_TRUE(strstr(resp, "OK color-dump path=") != NULL && path_exists(color_ppm_path),
                    "color-dump after reload failed to write PPM");
        (void)emu_unlink_file(color_ppm_path);

        ASSERT_TRUE(core_loader.api->vme_bus_unregister(board->vme, pv_slot) == IVORY_OK,
                    "vme_bus_unregister ivpv failed");
        ASSERT_TRUE(core_loader.api->vme_bus_unregister(board->vme, uni_slot) == IVORY_OK,
                    "vme_bus_unregister univision failed");
        ASSERT_TRUE(core_loader.api->vme_bus_unregister(board->vme, vme_slot) == IVORY_OK,
                    "vme_bus_unregister dummy failed");
    }

    /* 19g. Live audio IPC command (uninitialized + active) & .y4m + .wav sidecar recording */
    {
        /* Without audio_host: status succeeds cleanly, mutators return ERR */
        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "audio status", resp, sizeof(resp)),
                    "audio status (no host) failed");
        ASSERT_TRUE(strstr(resp, "OK audio enabled=false device_open=false") != NULL,
                    "unexpected audio status without host");
        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "audio mute", resp, sizeof(resp)),
                    "audio mute (no host) recv failed");
        ASSERT_TRUE(strstr(resp, "ERR audio host audio not initialized") != NULL,
                    "expected ERR audio when audio_host is NULL");

        Xl1200AudioConfig acfg = {
            .enabled = false,
            .headless = true,
            .muted = false,
            .host_volume = 60U
        };
        Xl1200Audio *audio = sdl_audio_create(&acfg);
        ASSERT_TRUE(audio != NULL, "sdl_audio_create failed");
        sdl_audio_set_clock_source(audio, &cpu->microsecond_clock);
        Xl1200AudioCallback acb;
        sdl_audio_fill_callback(audio, &acb);
        merlin_set_audio_callback(board, &acb);
        srv.audio_host = audio;

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "audio status", resp, sizeof(resp)),
                    "audio status failed");
        ASSERT_TRUE(strstr(resp, "OK audio enabled=false") != NULL &&
                    strstr(resp, "muted=false") != NULL &&
                    strstr(resp, "volume=60") != NULL,
                    "unexpected initial audio status");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "audio on", resp, sizeof(resp)),
                    "audio on failed");
        ASSERT_TRUE(strstr(resp, "OK audio enabled=true") != NULL && sdl_audio_is_enabled(audio),
                    "audio on did not enable");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "audio mute", resp, sizeof(resp)),
                    "audio mute failed");
        ASSERT_TRUE(strstr(resp, "OK audio ") != NULL && strstr(resp, "muted=true") != NULL &&
                    sdl_audio_is_muted(audio),
                    "audio mute did not mute");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "audio unmute", resp, sizeof(resp)),
                    "audio unmute failed");
        ASSERT_TRUE(strstr(resp, "OK audio ") != NULL && strstr(resp, "muted=false") != NULL &&
                    !sdl_audio_is_muted(audio),
                    "audio unmute did not unmute");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "audio volume 35", resp, sizeof(resp)),
                    "audio volume 35 failed");
        ASSERT_TRUE(strstr(resp, "OK audio ") != NULL && strstr(resp, "volume=35") != NULL &&
                    sdl_audio_get_volume(audio) == 35U,
                    "audio volume 35 did not update");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "audio volume 101", resp, sizeof(resp)),
                    "audio volume 101 recv failed");
        ASSERT_TRUE(strstr(resp, "ERR audio volume") != NULL, "expected ERR for volume > 100");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "audio test 40", resp, sizeof(resp)),
                    "audio test 40 failed");
        ASSERT_TRUE(strstr(resp, "OK audio test duration_ms=40") != NULL,
                    "unexpected audio test 40 reply");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "audio off", resp, sizeof(resp)),
                    "audio off failed");
        ASSERT_TRUE(strstr(resp, "OK audio enabled=false") != NULL && !sdl_audio_is_enabled(audio),
                    "audio off did not disable");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "audio bogus", resp, sizeof(resp)),
                    "audio bogus recv failed");
        ASSERT_TRUE(strstr(resp, "ERR audio") != NULL, "expected ERR for bogus audio subcommand");

        /* record start <y4m> 10 audio creates synchronized .wav sidecar */
        char ay4m_path[320];
        char awav_path[320];
        snprintf(ay4m_path, sizeof(ay4m_path), "%s/test_ivory_audrec_%u.y4m", tmp_dir, pid);
        snprintf(awav_path, sizeof(awav_path), "%s/test_ivory_audrec_%u.wav", tmp_dir, pid);
        (void)emu_unlink_file(ay4m_path);
        (void)emu_unlink_file(awav_path);

        snprintf(cmd_buf, sizeof(cmd_buf), "record start %s 10 audio", ay4m_path);
        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, cmd_buf, resp, sizeof(resp)),
                    "record start audio failed");
        ASSERT_TRUE(strstr(resp, "OK record start ") != NULL &&
                    strstr(resp, "wav=") != NULL &&
                    strstr(resp, ".wav") != NULL &&
                    sdl_audio_wav_is_active(audio),
                    "record start audio did not start wav sidecar");

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c2, "record stop", resp, sizeof(resp)),
                    "record stop audio failed");
        ASSERT_TRUE(strstr(resp, "OK record stop ") != NULL &&
                    !sdl_audio_wav_is_active(audio) &&
                    path_exists(ay4m_path) && path_exists(awav_path),
                    "record stop audio did not finalize y4m+wav files");

        FILE *wfp = fopen(awav_path, "rb");
        ASSERT_TRUE(wfp != NULL, "failed to open sidecar wav");
        char whdr[12] = {0};
        ASSERT_TRUE(fread(whdr, 1U, 12U, wfp) == 12U, "short sidecar wav header");
        fclose(wfp);
        ASSERT_TRUE(memcmp(whdr, "RIFF", 4U) == 0 && memcmp(whdr + 8, "WAVE", 4U) == 0,
                    "invalid RIFF/WAVE header in sidecar wav");
        (void)emu_unlink_file(ay4m_path);
        (void)emu_unlink_file(awav_path);

        srv.video_rec.record_audio = false;
        srv.video_rec.audio_host = NULL;
        srv.audio_host = NULL;
        merlin_set_audio_callback(board, NULL);
        sdl_audio_destroy(audio);
    }

    /* 20. Simultaneous IPv4 (127.0.0.1:0) & IPv6 ([::1]:0) TCP listeners alongside local IPC */
    {
        char tcp_addr[64];
        ASSERT_TRUE(debug_ctl_open_tcp(&srv, "127.0.0.1:0", ipc_err, sizeof(ipc_err)) == IVORY_OK,
                    "debug_ctl_open_tcp 127.0.0.1:0 failed");
        uint16_t port4 = debug_ctl_tcp_port(&srv);
        ASSERT_TRUE(port4 > 0U, "ephemeral IPv4 TCP port must be > 0");

        EmuEndpoint tcp4;
        emu_ipc_endpoint_init(&tcp4);
        snprintf(tcp_addr, sizeof(tcp_addr), "127.0.0.1:%u", (unsigned)port4);
        ASSERT_TRUE(emu_ipc_tcp_connect(tcp_addr, &tcp4, ipc_err, sizeof(ipc_err)),
                    "emu_ipc_tcp_connect 127.0.0.1 failed");
        (void)debug_ctl_poll(&srv, cpu, board, mem, false);

        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &tcp4, "state", resp, sizeof(resp)),
                    "state over IPv4 TCP failed");
        ASSERT_TRUE(strstr(resp, "OK state ") != NULL &&
                    strstr(resp, "vram_nonzero=") != NULL &&
                    strstr(resp, "video_ctrl=") != NULL,
                    "unexpected state reply over IPv4 TCP");

        /* Confirm local IPC client still operates simultaneously */
        ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "regs", resp, sizeof(resp)),
                    "local client failed while TCP client connected");
        ASSERT_TRUE(strstr(resp, "OK regs") != NULL, "local client regs missing OK regs");
        emu_ipc_endpoint_close(&tcp4);

        /* Verify IPv6 loopback [::1]:0 listener if host supports IPv6 */
        DebugCtlServer srv6;
        debug_ctl_init(&srv6);
        srv6.core = &core_loader;
        srv6.ckpts = &ckpts;
        if (debug_ctl_open_tcp(&srv6, "[::1]:0", ipc_err, sizeof(ipc_err)) == IVORY_OK) {
            uint16_t port6 = debug_ctl_tcp_port(&srv6);
            ASSERT_TRUE(port6 > 0U, "ephemeral IPv6 TCP port must be > 0");
            EmuEndpoint tcp6;
            emu_ipc_endpoint_init(&tcp6);
            snprintf(tcp_addr, sizeof(tcp_addr), "[::1]:%u", (unsigned)port6);
            ASSERT_TRUE(emu_ipc_tcp_connect(tcp_addr, &tcp6, ipc_err, sizeof(ipc_err)),
                        "emu_ipc_tcp_connect [::1] failed");
            (void)debug_ctl_poll(&srv6, cpu, board, mem, false);
            ASSERT_TRUE(send_and_recv_cmd(&srv6, cpu, board, mem, &tcp6, "state", resp, sizeof(resp)),
                        "state over IPv6 TCP failed");
            ASSERT_TRUE(strstr(resp, "OK state ") != NULL,
                        "unexpected state reply over IPv6 TCP");
            emu_ipc_endpoint_close(&tcp6);
            debug_ctl_close(&srv6);
        }
    }

    /* 21. Unified DebugCtlSink in-process batch_mode execution + wait-vram */
    {
        MemSinkBuf sb;
        memset(&sb, 0, sizeof(sb));
        DebugCtlSink sink = { mem_sink_write, &sb };

        srv.paused = false;
        board->console.cpu_paused = false;
        uint64_t before_step = cpu->instr_count;
        ASSERT_TRUE(debug_ctl_exec(&srv, &sink, "step 20", cpu, board, mem, false, true),
                    "debug_ctl_exec batch step 20 failed");
        ASSERT_TRUE(strstr(sb.data, "OK step ") != NULL &&
                    cpu->instr_count == before_step + 20U &&
                    !srv.paused,
                    "batch_mode step must advance CPU without pausing");

        sb.len = 0U;
        sb.data[0] = '\0';
        ASSERT_TRUE(debug_ctl_exec(&srv, &sink, "wait-vram 100 50", cpu, board, mem, false, true),
                    "debug_ctl_exec wait-vram failed");
        ASSERT_TRUE(strstr(sb.data, "OK wait-vram changed=") != NULL &&
                    strstr(sb.data, "steps=") != NULL &&
                    strstr(sb.data, "vram_nonzero=") != NULL &&
                    strstr(sb.data, "vram_nonbg=") != NULL &&
                    strstr(sb.data, "video_ctrl=") != NULL,
                    "wait-vram reply missing expected fields");

        /* 21b. Symbolic debugger & lean sampler commands: disasm, disasm --lisp, bt-sym, inspect, trap-info, sample-sym */
        sb.len = 0U; sb.data[0] = '\0';
        ASSERT_TRUE(debug_ctl_exec(&srv, &sink, "disasm", cpu, board, mem, false, true),
                    "disasm failed");
        ASSERT_TRUE(strstr(sb.data, "OK disasm ") != NULL, "disasm missing OK");

        sb.len = 0U; sb.data[0] = '\0';
        ASSERT_TRUE(debug_ctl_exec(&srv, &sink, "disasm --lisp 0xF8007162 4", cpu, board, mem, false, true),
                    "disasm --lisp failed");
        ASSERT_TRUE(strstr(sb.data, "(module :arch :ivory-rev4") != NULL &&
                    strstr(sb.data, "OK disasm ") != NULL &&
                    strstr(sb.data, "mode=lisp") != NULL,
                    "disasm --lisp output malformed");

        sb.len = 0U; sb.data[0] = '\0';
        ASSERT_TRUE(debug_ctl_exec(&srv, &sink, "bt-sym 8", cpu, board, mem, false, true),
                    "bt-sym failed");
        ASSERT_TRUE(strstr(sb.data, "OK bt-sym frames=") != NULL, "bt-sym missing OK");

        sb.len = 0U; sb.data[0] = '\0';
        ASSERT_TRUE(debug_ctl_exec(&srv, &sink, "inspect 0xF8007162", cpu, board, mem, false, true),
                    "inspect failed");
        ASSERT_TRUE(strstr(sb.data, "summary=") != NULL &&
                    strstr(sb.data, "OK inspect ") != NULL,
                    "inspect output malformed");

        sb.len = 0U; sb.data[0] = '\0';
        ASSERT_TRUE(debug_ctl_exec(&srv, &sink, "trap-info", cpu, board, mem, false, true),
                    "trap-info failed");
        ASSERT_TRUE(strstr(sb.data, "trap_mode") != NULL &&
                    strstr(sb.data, "OK trap-info") != NULL,
                    "trap-info output malformed");

        char folded_path[512];
        snprintf(folded_path, sizeof(folded_path), "%s/ivory_test_sym_%u.folded",
                 tmp_dir, (unsigned)emu_pid());
        char scmd[600];
        snprintf(scmd, sizeof(scmd), "sample-sym 20 10 %s", folded_path);
        sb.len = 0U; sb.data[0] = '\0';
        ASSERT_TRUE(debug_ctl_exec(&srv, &sink, scmd, cpu, board, mem, false, true),
                    "sample-sym failed");
        ASSERT_TRUE(strstr(sb.data, "OK sample-sym samples=") != NULL &&
                    strstr(sb.data, "folded_lines=") != NULL,
                    "sample-sym reply missing expected fields");
        FILE *ffp = fopen(folded_path, "rb");
        ASSERT_TRUE(ffp != NULL, "sample-sym did not create folded file");
        char fbuf[512] = "";
        size_t fn = fread(fbuf, 1U, sizeof(fbuf) - 1U, ffp);
        fclose(ffp);
        fbuf[fn] = '\0';
        ASSERT_TRUE(fn > 0U && strchr(fbuf, ' ') != NULL && strchr(fbuf, '\n') != NULL,
                    "folded stack file invalid format");
        (void)emu_unlink_file(folded_path);
    }

    /* 22. quit sets quit_requested cleanly */
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, &c1, "quit", resp, sizeof(resp)),
                "quit failed");
    ASSERT_TRUE(strstr(resp, "OK quit") != NULL && srv.quit_requested &&
                board->console.quit_requested,
                "quit did not set quit_requested");

    emu_ipc_endpoint_close(&c1);
    emu_ipc_endpoint_close(&c2);
    debug_ctl_close(&srv);
#if !defined(_WIN32)
    ASSERT_TRUE(!path_exists(sock_path), "debug_ctl_close did not unlink socket");

    /* 23. SIGINT while paused cleanly exits and unlinks socket (ported from test_e2e_puppet.sh) */
    if (path_exists("build/ivory-xl1200") && path_exists("../prom/build/custom-rom.dump")) {
        char int_sock[160];
        snprintf(int_sock, sizeof(int_sock), "/tmp/test_debug_ctl_sigint_%d.sock", (int)getpid());
        (void)unlink(int_sock);
        pid_t pid = fork();
        ASSERT_TRUE(pid >= 0, "fork failed");
        if (pid == 0) {
            execl("./build/ivory-xl1200", "./build/ivory-xl1200",
                  "--headless", "--debug-sock", int_sock,
                  "--rom", "../prom/build/custom-rom.dump", (char *)NULL);
            _exit(127);
        }
        bool ready = false;
        for (int i = 0; i < 100; i++) {
            struct stat st;
            if (stat(int_sock, &st) == 0) {
                ready = true;
                break;
            }
            int wstatus = 0;
            if (waitpid(pid, &wstatus, WNOHANG) == pid) {
                break;
            }
            emu_sleep_us(50000U);
        }
        ASSERT_TRUE(ready, "child --debug-sock did not appear");
        EmuEndpoint ci;
        emu_ipc_endpoint_init(&ci);
        char cerr[128] = "";
        ASSERT_TRUE(emu_ipc_local_connect(int_sock, &ci, cerr, sizeof(cerr)),
                    "connect to child debug socket failed");
        static const char pause_cmd[] = "pause\n";
        ASSERT_TRUE(emu_ipc_write_all(&ci, pause_cmd, sizeof(pause_cmd) - 1U),
                    "send pause failed");
        char pbuf[256] = "";
        size_t plen = 0U;
        for (int tries = 0; tries < 200 && plen + 1U < sizeof(pbuf); tries++) {
            char ch = 0;
            int64_t r = emu_ipc_read_nonblock(&ci, &ch, 1U);
            if (r > 0) {
                pbuf[plen++] = ch;
                if (ch == '\n') break;
            } else if (r == 0) {
                emu_sleep_us(10000U);
            } else {
                break;
            }
        }
        pbuf[plen] = '\0';
        ASSERT_TRUE(strstr(pbuf, "OK pause paused=true") != NULL, "pause resp mismatch");
        emu_ipc_endpoint_close(&ci);
        ASSERT_TRUE(kill(pid, SIGINT) == 0, "kill(SIGINT) failed");
        int wstatus = 0;
        bool exited = false;
        for (int i = 0; i < 40; i++) {
            if (waitpid(pid, &wstatus, WNOHANG) == pid) {
                exited = true;
                break;
            }
            emu_sleep_us(50000U);
        }
        if (!exited) {
            kill(pid, SIGKILL);
            waitpid(pid, &wstatus, 0);
        }
        ASSERT_TRUE(exited && WIFEXITED(wstatus) && WEXITSTATUS(wstatus) == 0,
                    "paused child did not exit 0 on SIGINT");
        ASSERT_TRUE(!path_exists(int_sock), "debug socket not unlinked after SIGINT while paused");
    }
#endif

    emu_unlink_file(pbm_path);
    emu_unlink_file(ppm_path);
    emu_unlink_file(tap_path);
    emu_unlink_file(snap_path);

    ivory_ckpt_destroy(&ckpts);
    api = core_loader.api;
    api->eth_82586_close(&board->eth);
    api->scsi_wd33c93_detach_all(&board->scsi);
    api->ivory_mem_destroy(mem);
    api->merlin_destroy(board);
    ivory_core_loader_close(&core_loader);
    emu_aligned_free(cpu);
    emu_aligned_free(mem);
    emu_aligned_free(board);

    printf("PASS: test_debug_ctl (local IPC, IPv4/IPv6 TCP, DebugCtlSink, wait-vram, ckpt/rewind/goto/watch/save/load/reload)\n");
    printf("ALL DEBUG_CTL TESTS PASSED\n");
    return 0;
}
