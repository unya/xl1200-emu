#define _POSIX_C_SOURCE 200809L

/*
 * test_debug_ctl.c — Unit & protocol tests for simultaneous AF_UNIX debug_ctl server
 */

#include "ivory_emu.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#define ASSERT_TRUE(cond, msg)                                                 \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg));  \
            return 1;                                                          \
        }                                                                      \
    } while (0)

static int connect_unix_client(const char *sock_path) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, sock_path, sizeof(addr.sun_path) - 1U);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
    return fd;
}

static bool send_and_recv_cmd(DebugCtlServer *srv, IvoryCpu *cpu,
                              MerlinBoard *board, const IvoryMem *mem,
                              int client_fd, const char *cmd,
                              char *out_buf, size_t out_cap) {
    char line[512];
    int n = snprintf(line, sizeof(line), "%s\n", cmd);
    if (n <= 0 || (size_t)n >= sizeof(line)) {
        return false;
    }
    size_t sent = 0U;
    while (sent < (size_t)n) {
        ssize_t w = send(client_fd, line + sent, (size_t)n - sent, 0);
        if (w > 0) {
            sent += (size_t)w;
        } else if (errno == EINTR) {
            continue;
        } else {
            return false;
        }
    }

    size_t got = 0U;
    out_buf[0] = '\0';
    for (int iter = 0; iter < 128; iter++) {
        (void)debug_ctl_poll(srv, cpu, board, mem, false);
        for (;;) {
            if (got >= out_cap - 1U) {
                break;
            }
            ssize_t r = recv(client_fd, out_buf + got, (out_cap - 1U) - got, 0);
            if (r > 0) {
                got += (size_t)r;
                out_buf[got] = '\0';
                continue;
            }
            if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                break;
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
    }
    return false;
}

static bool file_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

int main(void) {
    const char *rom_path = "../ivory-fep-roms/fep330/rom.dump";
    if (!file_exists(rom_path)) {
        rom_path = "ivory-fep-roms/fep330/rom.dump";
    }
    ASSERT_TRUE(file_exists(rom_path), "authentic fep330/rom.dump not found");

    MerlinBoard *board = (MerlinBoard *)calloc(1U, sizeof(*board));
    IvoryMem *mem = (IvoryMem *)calloc(1U, sizeof(*mem));
    IvoryCpu *cpu = (IvoryCpu *)calloc(1U, sizeof(*cpu));
    ASSERT_TRUE(board && mem && cpu, "allocation failed");

    merlin_init(board, true);
    ASSERT_TRUE(ivory_mem_init(mem, IVORY_EMU_DEFAULT_RAM_WORDS, board) == IVORY_OK,
                "ivory_mem_init failed");
    ivory_boot_comm_init_xl1200(mem);

    IfepImage rom_img;
    ASSERT_TRUE(ifep_load_file(rom_path, &rom_img) == IVORY_OK, "ifep_load_file failed");
    ASSERT_TRUE(ifep_install(&rom_img, mem) == IVORY_OK, "ifep_install failed");
    uint32_t entry_vma = rom_img.entry_vma;
    ifep_free(&rom_img);

    ivory_cpu_init(cpu, mem);
    ivory_cpu_reset(cpu, entry_vma);

    char sock_path[128];
    char pbm_path[128];
    char ppm_path[128];
    snprintf(sock_path, sizeof(sock_path), "/tmp/test_ivory_dbg_%ld.sock", (long)getpid());
    snprintf(pbm_path, sizeof(pbm_path), "/tmp/test_ivory_dbg_%ld.pbm", (long)getpid());
    snprintf(ppm_path, sizeof(ppm_path), "/tmp/test_ivory_dbg_%ld.ppm", (long)getpid());

    DebugCtlServer srv;
    debug_ctl_init(&srv);
    ASSERT_TRUE(debug_ctl_open(&srv, sock_path) == IVORY_OK, "debug_ctl_open failed");
    ASSERT_TRUE(file_exists(sock_path), "AF_UNIX socket file not created");

    /* Verify socket permissions are 0600 */
    struct stat st;
    ASSERT_TRUE(stat(sock_path, &st) == 0, "stat on socket failed");
    ASSERT_TRUE((st.st_mode & 0777) == 0600, "socket mode must be 0600");

    /* Connect TWO concurrent clients */
    int c1 = connect_unix_client(sock_path);
    int c2 = connect_unix_client(sock_path);
    ASSERT_TRUE(c1 >= 0 && c2 >= 0, "failed to connect two concurrent AF_UNIX clients");
    (void)debug_ctl_poll(&srv, cpu, board, mem, false);

    char resp[8192];

    /* 1. help on client 1 */
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c1, "help", resp, sizeof(resp)),
                "help failed");
    ASSERT_TRUE(strstr(resp, "OK help") != NULL, "missing OK help");
    ASSERT_TRUE(strstr(resp, "sample") != NULL, "help missing sample command");

    /* 2. state on client 2 */
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c2, "state", resp, sizeof(resp)),
                "state failed");
    ASSERT_TRUE(strstr(resp, "OK state paused=false halted=false instr=0 ") != NULL,
                "unexpected initial state reply");

    /* 3. pause -> cpu_paused synced */
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c1, "pause", resp, sizeof(resp)),
                "pause failed");
    ASSERT_TRUE(strstr(resp, "OK pause paused=true ") != NULL, "expected paused=true");
    ASSERT_TRUE(srv.paused && board->console.cpu_paused, "console cpu_paused not synced");

    /* 4. step 5 executes exactly 5 authentic ROM instructions and stays paused */
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c2, "step 5", resp, sizeof(resp)),
                "step 5 failed");
    ASSERT_TRUE(strstr(resp, "OK step paused=true ") != NULL, "expected step paused=true");
    ASSERT_TRUE(cpu->instr_count == 5U, "expected instr_count == 5 after step 5");

    /* 5. break add / list / del / clear */
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c1, "break 0xF8007164", resp, sizeof(resp)),
                "break add failed");
    ASSERT_TRUE(strstr(resp, "OK break vma=0xF8007164 count=1") != NULL, "unexpected break add reply");
    ASSERT_TRUE(debug_ctl_has_breakpoint(&srv, UINT32_C(0xF8007164)), "breakpoint missing");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c2, "break list", resp, sizeof(resp)),
                "break list failed");
    ASSERT_TRUE(strstr(resp, "bp[0] = 0xF8007164") != NULL && strstr(resp, "OK break count=1") != NULL,
                "unexpected break list reply");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c1, "break del 0xF8007164", resp, sizeof(resp)),
                "break del failed");
    ASSERT_TRUE(strstr(resp, "OK break del=0xF8007164 count=0") != NULL, "unexpected break del reply");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c1, "break 0xF8007162", resp, sizeof(resp)),
                "break re-add failed");
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c1, "break clear", resp, sizeof(resp)),
                "break clear failed");
    ASSERT_TRUE(strstr(resp, "OK break cleared") != NULL && srv.num_breakpoints == 0U,
                "break clear failed");

    /* 6. trace on / off */
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c1, "trace on", resp, sizeof(resp)),
                "trace on failed");
    ASSERT_TRUE(cpu->trace_enabled && strstr(resp, "OK trace enabled=true") != NULL,
                "trace on did not enable");
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c2, "trace off", resp, sizeof(resp)),
                "trace off failed");
    ASSERT_TRUE(!cpu->trace_enabled && strstr(resp, "OK trace enabled=false") != NULL,
                "trace off did not disable");

    /* 7. regs, bt, mem, pma, hw (all side-effect-free) */
    uint64_t instr_before_inspect = cpu->instr_count;
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c1, "regs", resp, sizeof(resp)),
                "regs failed");
    ASSERT_TRUE(strstr(resp, "OK regs") != NULL && strstr(resp, "PC           =") != NULL &&
                strstr(resp, "CR           =") != NULL,
                "regs missing expected fields");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c2, "bt 8", resp, sizeof(resp)),
                "bt failed");
    ASSERT_TRUE(strstr(resp, "OK bt frames=") != NULL, "bt missing OK bt");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c1, "mem 0xF8007162 4", resp, sizeof(resp)),
                "mem failed");
    ASSERT_TRUE(strstr(resp, "OK mem vma=0xF8007162 count=4") != NULL &&
                strstr(resp, "0xF8007164") != NULL,
                "mem peek missing expected ROM addresses");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c2, "pma 0x00000000 2", resp, sizeof(resp)),
                "pma failed");
    ASSERT_TRUE(strstr(resp, "OK pma pma=0x00000000 count=2") != NULL,
                "pma peek missing OK pma");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c1, "hw", resp, sizeof(resp)),
                "hw failed");
    ASSERT_TRUE(strstr(resp, "merlin") != NULL && strstr(resp, "scsi") != NULL &&
                strstr(resp, "OK hw") != NULL,
                "hw missing expected sections");
    ASSERT_TRUE(cpu->instr_count == instr_before_inspect,
                "inspect commands must not advance instr_count");

    /* 8. cont + sample 200 */
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c1, "cont", resp, sizeof(resp)),
                "cont failed");
    ASSERT_TRUE(!srv.paused && !board->console.cpu_paused &&
                strstr(resp, "OK cont paused=false") != NULL,
                "cont did not resume");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c2, "sample 200", resp, sizeof(resp)),
                "sample 200 failed");
    ASSERT_TRUE(strstr(resp, "OK sample executed=200") != NULL, "sample 200 unexpected reply");
    ASSERT_TRUE(cpu->instr_count == 205U, "expected instr_count == 205 after sample 200");

    /* 9. keydown / keyup / mouse */
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c1, "keydown Space", resp, sizeof(resp)),
                "keydown failed");
    ASSERT_TRUE(strstr(resp, "OK keydown name=Space") != NULL, "unexpected keydown reply");
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c1, "keyup Space", resp, sizeof(resp)),
                "keyup failed");
    ASSERT_TRUE(strstr(resp, "OK keyup name=Space") != NULL, "unexpected keyup reply");
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c2, "mouse 3 -2 1", resp, sizeof(resp)),
                "mouse failed");
    ASSERT_TRUE(strstr(resp, "OK mouse dx=3 dy=-2 buttons=0x01") != NULL, "unexpected mouse reply");

    /* 10. dump & dump-panel (paused badge visible when paused) */
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c1, "pause", resp, sizeof(resp)),
                "pause before dump failed");
    char cmd_buf[256];
    snprintf(cmd_buf, sizeof(cmd_buf), "dump %s", pbm_path);
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c1, cmd_buf, resp, sizeof(resp)),
                "dump failed");
    ASSERT_TRUE(strstr(resp, "OK dump path=") != NULL && file_exists(pbm_path),
                "dump did not create PBM");

    snprintf(cmd_buf, sizeof(cmd_buf), "dump-panel %s", ppm_path);
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c2, cmd_buf, resp, sizeof(resp)),
                "dump-panel failed");
    ASSERT_TRUE(strstr(resp, "OK dump-panel path=") != NULL && file_exists(ppm_path),
                "dump-panel did not create PPM");

    /* 11. Halted CPU post-mortem inspection: inspect/dump succeed, run cmds cleanly error */
    cpu->halted = true;
    cpu->last_status = IVORY_HALTED;
    srv.paused = false;
    board->console.cpu_halted = true;
    board->console.cpu_paused = false;
    uint64_t halted_instr = cpu->instr_count;

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c1, "state", resp, sizeof(resp)),
                "halted state failed");
    ASSERT_TRUE(strstr(resp, "OK state paused=false halted=true ") != NULL,
                "halted state did not report halted=true");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c2, "regs", resp, sizeof(resp)),
                "halted regs failed");
    ASSERT_TRUE(strstr(resp, "OK regs") != NULL, "halted regs missing OK regs");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c1, "bt 8", resp, sizeof(resp)),
                "halted bt failed");
    ASSERT_TRUE(strstr(resp, "OK bt frames=") != NULL, "halted bt missing OK bt");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c2, "hw", resp, sizeof(resp)),
                "halted hw failed");
    ASSERT_TRUE(strstr(resp, "OK hw") != NULL && strstr(resp, "dmac0_mode=") != NULL,
                "halted hw missing expected fields");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c1, "mem 0xF8007162 2", resp, sizeof(resp)),
                "halted mem failed");
    ASSERT_TRUE(strstr(resp, "OK mem vma=0xF8007162 count=2") != NULL,
                "halted mem missing OK mem");

    snprintf(cmd_buf, sizeof(cmd_buf), "dump-panel %s", ppm_path);
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c2, cmd_buf, resp, sizeof(resp)),
                "halted dump-panel failed");
    ASSERT_TRUE(strstr(resp, "OK dump-panel path=") != NULL && file_exists(ppm_path),
                "halted dump-panel failed to write PPM");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c1, "cont", resp, sizeof(resp)),
                "halted cont recv failed");
    ASSERT_TRUE(strstr(resp, "ERR cont cpu is halted") != NULL, "halted cont must error");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c2, "step 1", resp, sizeof(resp)),
                "halted step recv failed");
    ASSERT_TRUE(strstr(resp, "ERR step cpu is halted") != NULL, "halted step must error");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c1, "sample 10", resp, sizeof(resp)),
                "halted sample recv failed");
    ASSERT_TRUE(strstr(resp, "ERR sample cpu is halted") != NULL, "halted sample must error");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c2, "key Space", resp, sizeof(resp)),
                "halted key recv failed");
    ASSERT_TRUE(strstr(resp, "ERR key cpu is halted") != NULL, "halted key must error");

    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c1, "type hi", resp, sizeof(resp)),
                "halted type recv failed");
    ASSERT_TRUE(strstr(resp, "ERR type cpu is halted") != NULL, "halted type must error");

    ASSERT_TRUE(cpu->halted && !srv.paused && !board->console.cpu_paused &&
                cpu->instr_count == halted_instr,
                "halted inspection mutated halt/pause state or instr_count");

    /* 12. quit sets quit_requested cleanly */
    ASSERT_TRUE(send_and_recv_cmd(&srv, cpu, board, mem, c1, "quit", resp, sizeof(resp)),
                "quit failed");
    ASSERT_TRUE(strstr(resp, "OK quit") != NULL && srv.quit_requested &&
                board->console.quit_requested,
                "quit did not set quit_requested");

    close(c1);
    close(c2);
    debug_ctl_close(&srv);
    ASSERT_TRUE(!file_exists(sock_path), "debug_ctl_close did not unlink socket");

    unlink(pbm_path);
    unlink(ppm_path);

    ivory_mem_destroy(mem);
    free(cpu);
    free(mem);
    free(board);

    printf("PASS: test_debug_ctl (concurrent AF_UNIX clients, 18 commands, clean unlink)\n");
    printf("ALL DEBUG_CTL TESTS PASSED\n");
    return 0;
}
