/*
 * SPDX-License-Identifier: MIT
 *
 * test_serial_host.c — Unit tests for Portable 2-Channel Serial Host Backends
 *                      (IPv4/IPv6 TCP listen & connect, Named Pipe / AF_UNIX,
 *                       file capture, lock-free SPSC rings, and DUSCC modem bits)
 */

#include "emu_os.h"
#include "ivory_serial_host.h"

#ifndef _WIN32
#include <fcntl.h>
#include <termios.h>
#include <unistd.h>
#endif

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool wait_poll_connected(Xl1200SerialHost *sh, uint8_t ch, bool want_connected) {
    for (uint32_t i = 0U; i < 200U; i++) {
        serial_host_poll(sh);
        Xl1200SerialChannelStatus st;
        serial_host_get_status(sh, ch, &st);
        if (st.connected == want_connected) {
            return true;
        }
        emu_sleep_us(1000U);
    }
    return false;
}

static bool read_exact_endpoint(Xl1200SerialHost *sh, EmuEndpoint *ep, uint8_t *dst, size_t len) {
    size_t got = 0U;
    for (uint32_t iter = 0U; iter < 400U && got < len; iter++) {
        if (sh) {
            serial_host_poll(sh);
        }
        int64_t n = emu_ipc_read_nonblock(ep, dst + got, len - got);
        if (n > 0) {
            got += (size_t)n;
        } else if (n < 0) {
            return false;
        } else {
            emu_sleep_us(1000U);
        }
    }
    return got == len;
}

static bool pop_exact_rx(Xl1200SerialHost *sh, const Xl1200SerialCallbacks *cb, uint8_t ch,
                         uint8_t *dst, size_t len) {
    size_t got = 0U;
    for (uint32_t iter = 0U; iter < 400U && got < len; iter++) {
        serial_host_poll(sh);
        uint8_t b = 0U;
        while (got < len && cb->poll_rx_byte(cb->ctx, ch, &b)) {
            dst[got++] = b;
        }
        if (got < len) {
            emu_sleep_us(1000U);
        }
    }
    return got == len;
}

static void verify_tcp_listen_roundtrip(Xl1200SerialHost *sh, const Xl1200SerialCallbacks *cb,
                                        uint8_t ch, const char *listen_spec,
                                        const char *connect_fmt, const char *label) {
    char err[128] = {0};
    assert(serial_host_configure(sh, ch, listen_spec, err, sizeof(err)));

    Xl1200SerialChannelStatus st;
    serial_host_get_status(sh, ch, &st);
    assert(st.mode == SERIAL_MODE_TCP_LISTEN);
    assert(!st.connected);
    assert(st.bound_port > 0U);
    assert(st.dcd_cts_dsr == 0U);
    assert(cb->modem_status(cb->ctx, ch) == 0U);

    char addr[128];
    snprintf(addr, sizeof(addr), connect_fmt, (unsigned)st.bound_port);

    EmuEndpoint client;
    emu_ipc_endpoint_init(&client);
    assert(emu_ipc_tcp_connect(addr, &client, err, sizeof(err)));
    assert(wait_poll_connected(sh, ch, true));

    serial_host_get_status(sh, ch, &st);
    assert(st.connected);
    assert(st.dcd_cts_dsr == XL1200_SERIAL_MODEM_ONLINE);
    assert(cb->modem_status(cb->ctx, ch) == XL1200_SERIAL_MODEM_ONLINE);

    /* Guest TX -> Host TCP peer */
    const char *tx_msg = "Hello from XL1200 DUSCC TX!";
    size_t tx_len = strlen(tx_msg);
    for (size_t i = 0U; i < tx_len; i++) {
        cb->on_tx_byte(cb->ctx, ch, (uint8_t)tx_msg[i]);
    }
    uint8_t peer_rx[64] = {0};
    assert(read_exact_endpoint(sh, &client, peer_rx, tx_len));
    assert(memcmp(peer_rx, tx_msg, tx_len) == 0);

    /* Host TCP peer -> Guest RX */
    const char *rx_msg = "Host reply over TCP!\r\n";
    size_t rx_len = strlen(rx_msg);
    assert(emu_ipc_write_all(&client, rx_msg, rx_len));
    uint8_t guest_rx[64] = {0};
    assert(pop_exact_rx(sh, cb, ch, guest_rx, rx_len));
    assert(memcmp(guest_rx, rx_msg, rx_len) == 0);

    serial_host_get_status(sh, ch, &st);
    assert(st.tx_bytes == (uint64_t)tx_len);
    assert(st.rx_bytes == (uint64_t)rx_len);

    /* Peer disconnect clears connected & modem_bits */
    emu_ipc_endpoint_close(&client);
    assert(wait_poll_connected(sh, ch, false));
    assert(cb->modem_status(cb->ctx, ch) == 0U);

    printf("PASS: test_serial_%s\n", label);
}

static void test_tcp_listen_ipv4_and_ipv6(void) {
    Xl1200SerialHost sh;
    serial_host_init(&sh);
    Xl1200SerialCallbacks cb;
    serial_host_fill_callbacks(&sh, &cb);

    /* Ch.A over IPv4 loopback */
    verify_tcp_listen_roundtrip(&sh, &cb, 0U, "tcp-listen:127.0.0.1:0", "127.0.0.1:%u",
                                "tcp_listen_ipv4_ch_a");

    /* Ch.B over IPv6 loopback (skip gracefully only if host disables IPv6) */
    char err[128] = {0};
    if (serial_host_configure(&sh, 1U, "tcp-listen:[::1]:0", err, sizeof(err))) {
        assert(serial_host_configure(&sh, 1U, "none", err, sizeof(err)));
        verify_tcp_listen_roundtrip(&sh, &cb, 1U, "tcp-listen:[::1]:0", "[::1]:%u",
                                    "tcp_listen_ipv6_ch_b");
    } else {
        printf("SKIP: IPv6 loopback unavailable (%s)\n", err);
    }

    serial_host_destroy(&sh);
}

static void test_tcp_connect_client_mode(void) {
    EmuTcpListener srv;
    emu_ipc_tcp_listener_init(&srv);
    char err[128] = {0};
    assert(emu_ipc_tcp_listener_open(&srv, "127.0.0.1:0", err, sizeof(err)));
    uint16_t port = emu_ipc_bound_port(&srv);
    assert(port > 0U);

    Xl1200SerialHost sh;
    serial_host_init(&sh);
    Xl1200SerialCallbacks cb;
    serial_host_fill_callbacks(&sh, &cb);

    char spec[128];
    snprintf(spec, sizeof(spec), "tcp:127.0.0.1:%u", (unsigned)port);
    assert(serial_host_configure(&sh, 1U, spec, err, sizeof(err)));

    EmuEndpoint srv_peer;
    emu_ipc_endpoint_init(&srv_peer);
    bool accepted = false;
    for (uint32_t i = 0U; i < 200U; i++) {
        serial_host_poll(&sh);
        if (emu_ipc_tcp_listener_accept(&srv, &srv_peer) == 1) {
            accepted = true;
            break;
        }
        emu_sleep_us(1000U);
    }
    assert(accepted);
    assert(wait_poll_connected(&sh, 1U, true));
    assert(cb.modem_status(cb.ctx, 1U) == XL1200_SERIAL_MODEM_ONLINE);

    /* Bidirectional check */
    const uint8_t tx_bytes[4] = { 0x55U, 0xAAU, 0x12U, 0x34U };
    for (size_t i = 0U; i < sizeof(tx_bytes); i++) {
        cb.on_tx_byte(cb.ctx, 1U, tx_bytes[i]);
    }
    uint8_t got_tx[4] = {0};
    assert(read_exact_endpoint(&sh, &srv_peer, got_tx, sizeof(got_tx)));
    assert(memcmp(got_tx, tx_bytes, sizeof(tx_bytes)) == 0);

    const uint8_t rx_bytes[4] = { 0xDEU, 0xADU, 0xBEU, 0xEFU };
    assert(emu_ipc_write_all(&srv_peer, rx_bytes, sizeof(rx_bytes)));
    uint8_t got_rx[4] = {0};
    assert(pop_exact_rx(&sh, &cb, 1U, got_rx, sizeof(got_rx)));
    assert(memcmp(got_rx, rx_bytes, sizeof(rx_bytes)) == 0);

    emu_ipc_endpoint_close(&srv_peer);
    emu_ipc_tcp_listener_close(&srv);
    serial_host_destroy(&sh);
    printf("PASS: test_serial_tcp_connect\n");
}

static void test_pipe_backend(void) {
    char pipe_target[256];
    char spec[300];
#if defined(_WIN32)
    snprintf(pipe_target, sizeof(pipe_target), "\\\\.\\pipe\\ivory-serial-test-%u",
             (unsigned)emu_pid());
#else
    char tmp_dir[200];
    assert(emu_temp_dir(tmp_dir, sizeof(tmp_dir)));
    size_t len = strlen(tmp_dir);
    while (len > 1U && tmp_dir[len - 1U] == '/') {
        tmp_dir[--len] = '\0';
    }
    snprintf(pipe_target, sizeof(pipe_target), "%s/ivory-serial-test-%u.sock",
             tmp_dir, (unsigned)emu_pid());
    emu_unlink_file(pipe_target);
#endif
    snprintf(spec, sizeof(spec), "pipe:%s", pipe_target);

    Xl1200SerialHost sh;
    serial_host_init(&sh);
    Xl1200SerialCallbacks cb;
    serial_host_fill_callbacks(&sh, &cb);

    char err[128] = {0};
    assert(serial_host_configure(&sh, 0U, spec, err, sizeof(err)));

    Xl1200SerialChannelStatus st;
    serial_host_get_status(&sh, 0U, &st);
    assert(st.mode == SERIAL_MODE_PIPE);
    assert(!st.connected);
    assert(cb.modem_status(cb.ctx, 0U) == 0U);

    EmuEndpoint client;
    emu_ipc_endpoint_init(&client);
    assert(emu_ipc_local_connect(pipe_target, &client, err, sizeof(err)));
    assert(wait_poll_connected(&sh, 0U, true));
    assert(cb.modem_status(cb.ctx, 0U) == XL1200_SERIAL_MODEM_ONLINE);

    /* TX & RX fidelity across pipe */
    const char *tx_msg = "PIPE-TX-0123456789";
    size_t tx_len = strlen(tx_msg);
    for (size_t i = 0U; i < tx_len; i++) {
        cb.on_tx_byte(cb.ctx, 0U, (uint8_t)tx_msg[i]);
    }
    uint8_t peer_rx[32] = {0};
    assert(read_exact_endpoint(&sh, &client, peer_rx, tx_len));
    assert(memcmp(peer_rx, tx_msg, tx_len) == 0);

    const char *rx_msg = "PIPE-RX-ABCDEF";
    size_t rx_len = strlen(rx_msg);
    assert(emu_ipc_write_all(&client, rx_msg, rx_len));
    uint8_t guest_rx[32] = {0};
    assert(pop_exact_rx(&sh, &cb, 0U, guest_rx, rx_len));
    assert(memcmp(guest_rx, rx_msg, rx_len) == 0);

    emu_ipc_endpoint_close(&client);
    assert(wait_poll_connected(&sh, 0U, false));
    assert(cb.modem_status(cb.ctx, 0U) == 0U);

    serial_host_destroy(&sh);
#if !defined(_WIN32)
    emu_unlink_file(pipe_target);
#endif
    printf("PASS: test_serial_pipe_backend\n");
}

static void test_file_capture_and_reconfigure(void) {
    char tmp_dir[200];
    assert(emu_temp_dir(tmp_dir, sizeof(tmp_dir)));
    size_t len = strlen(tmp_dir);
    while (len > 1U && (tmp_dir[len - 1U] == '/' || tmp_dir[len - 1U] == '\\')) {
        tmp_dir[--len] = '\0';
    }
    char path[256];
    snprintf(path, sizeof(path), "%s/ivory-serial-cap-%u.log", tmp_dir, (unsigned)emu_pid());
    emu_unlink_file(path);

    char spec[300];
    snprintf(spec, sizeof(spec), "file:%s", path);

    Xl1200SerialHost sh;
    serial_host_init(&sh);
    Xl1200SerialCallbacks cb;
    serial_host_fill_callbacks(&sh, &cb);

    /* Reject bad specs cleanly */
    char err[128] = {0};
    assert(!serial_host_configure(&sh, 0U, "bogus:foo", err, sizeof(err)));
    assert(err[0] != '\0');
    assert(!serial_host_configure(&sh, XL1200_SERIAL_NUM_CHANNELS, "none", err, sizeof(err)));

    /* Configure file capture on Ch.B */
    assert(serial_host_configure(&sh, 1U, spec, err, sizeof(err)));
    Xl1200SerialChannelStatus st;
    serial_host_get_status(&sh, 1U, &st);
    assert(st.mode == SERIAL_MODE_FILE);
    assert(st.connected);
    assert(cb.modem_status(cb.ctx, 1U) == XL1200_SERIAL_MODEM_ONLINE);

    const char *line1 = "BOOT-LOG-LINE-1\n";
    for (size_t i = 0U; i < strlen(line1); i++) {
        cb.on_tx_byte(cb.ctx, 1U, (uint8_t)line1[i]);
    }
    serial_host_poll(&sh);
    serial_host_get_status(&sh, 1U, &st);
    assert(st.tx_bytes == strlen(line1));

    /* Live reconfigure to none closes file and clears modem bits */
    assert(serial_host_configure(&sh, 1U, "none", err, sizeof(err)));
    serial_host_get_status(&sh, 1U, &st);
    assert(st.mode == SERIAL_MODE_NONE);
    assert(!st.connected);
    assert(cb.modem_status(cb.ctx, 1U) == 0U);

    /* Re-open in append mode and verify append behavior */
    assert(serial_host_configure(&sh, 1U, spec, err, sizeof(err)));
    const char *line2 = "BOOT-LOG-LINE-2\n";
    for (size_t i = 0U; i < strlen(line2); i++) {
        cb.on_tx_byte(cb.ctx, 1U, (uint8_t)line2[i]);
    }
    serial_host_destroy(&sh);

    FILE *fp = fopen(path, "rb");
    assert(fp != NULL);
    char buf[128] = {0};
    size_t n = fread(buf, 1U, sizeof(buf) - 1U, fp);
    fclose(fp);
    assert(n == strlen(line1) + strlen(line2));
    assert(strcmp(buf, "BOOT-LOG-LINE-1\nBOOT-LOG-LINE-2\n") == 0);

    emu_unlink_file(path);
    printf("PASS: test_serial_file_capture_and_reconfigure\n");
}

static void test_script_buffer_mode(void) {
    Xl1200SerialHost sh;
    serial_host_init(&sh);

    Xl1200SerialCallbacks cb;
    serial_host_fill_callbacks(&sh, &cb);

    char err[128] = {0};
    assert(serial_host_configure(&sh, 1U, "script", err, sizeof(err)));

    Xl1200SerialChannelStatus st;
    serial_host_get_status(&sh, 1U, &st);
    assert(st.mode == SERIAL_MODE_SCRIPT);
    assert(st.connected);
    assert(cb.modem_status(cb.ctx, 1U) == XL1200_SERIAL_MODEM_ONLINE);

    /* Guest TX -> script read */
    const char *tx_msg = "XL_OK:PHASE1\r\nFEP Command: ";
    for (size_t i = 0U; i < strlen(tx_msg); i++) {
        cb.on_tx_byte(cb.ctx, 1U, (uint8_t)tx_msg[i]);
    }
    serial_host_poll(&sh); /* must not discard tx_ring in script mode */

    uint8_t rbuf[128] = {0};
    size_t nr = serial_host_script_read(&sh, 1U, rbuf, sizeof(rbuf) - 1U);
    assert(nr == strlen(tx_msg));
    assert(memcmp(rbuf, tx_msg, nr) == 0);
    assert(serial_host_script_read(&sh, 1U, rbuf, sizeof(rbuf) - 1U) == 0U);

    /* Script write -> guest RX */
    const char *rx_msg = "(print :hi)\r";
    size_t nw = serial_host_script_write(&sh, 1U, (const uint8_t *)rx_msg, strlen(rx_msg));
    assert(nw == strlen(rx_msg));
    for (size_t i = 0U; i < strlen(rx_msg); i++) {
        uint8_t b = 0U;
        assert(cb.poll_rx_byte(cb.ctx, 1U, &b));
        assert(b == (uint8_t)rx_msg[i]);
    }
    uint8_t extra = 0U;
    assert(!cb.poll_rx_byte(cb.ctx, 1U, &extra));

    /* Console SLB channel 2U in script mode + HDLC frame script read/write */
    Xl1200SerialExtCallbacks ext_cb;
    serial_host_fill_ext_callbacks(&sh, &ext_cb);
    assert(serial_host_configure(&sh, XL1200_SERIAL_CH_CONSOLE, "script", err, sizeof(err)));
    serial_host_get_status(&sh, XL1200_SERIAL_CH_CONSOLE, &st);
    assert(st.mode == SERIAL_MODE_SCRIPT);
    assert(st.connected);
    cb.on_tx_byte(cb.ctx, XL1200_SERIAL_CH_CONSOLE, (uint8_t)'Z');
    uint8_t c2 = 0U;
    assert(serial_host_script_read(&sh, XL1200_SERIAL_CH_CONSOLE, &c2, 1U) == 1U);
    assert(c2 == (uint8_t)'Z');

    const uint8_t tx_frame[5] = { 0x01U, 0x03U, 0xAAU, 0x55U, 0xF0U };
    ext_cb.tx_frame(ext_cb.ctx, 1U, tx_frame, sizeof(tx_frame));
    uint8_t got_frame[32] = {0};
    assert(serial_host_script_read_frame(&sh, 1U, got_frame, sizeof(got_frame)) == sizeof(tx_frame));
    assert(memcmp(got_frame, tx_frame, sizeof(tx_frame)) == 0);

    const uint8_t rx_frame[4] = { 0xDEU, 0xADU, 0xBEU, 0xEFU };
    assert(serial_host_script_write_frame(&sh, 1U, rx_frame, sizeof(rx_frame)));
    size_t got_len = 0U;
    assert(ext_cb.rx_frame(ext_cb.ctx, 1U, got_frame, sizeof(got_frame), &got_len));
    assert(got_len == sizeof(rx_frame));
    assert(memcmp(got_frame, rx_frame, sizeof(rx_frame)) == 0);

    serial_host_destroy(&sh);
    printf("PASS: test_script_buffer_mode\n");
}

static void test_pty_and_dev_backends(void) {
    Xl1200SerialHost sh;
    serial_host_init(&sh);

    Xl1200SerialCallbacks cb;
    Xl1200SerialExtCallbacks ext_cb;
    serial_host_fill_callbacks(&sh, &cb);
    serial_host_fill_ext_callbacks(&sh, &ext_cb);

    char err[128] = {0};
    /* Invalid dev: path must fail cleanly */
    assert(!serial_host_configure(&sh, 1U, "dev:/nonexistent/xl1200_tty_xyz,9600,8N1", err, sizeof(err)));
    assert(err[0] != '\0');

    /* Line parameter atomic propagation via ext callback */
    Xl1200SerialLineParams lp = { 38400U, 8U, XL1200_SERIAL_PARITY_NONE, 2U, XL1200_SERIAL_PROTO_ASYNC, true };
    ext_cb.on_line_params(ext_cb.ctx, XL1200_SERIAL_CH_IO1_A, &lp);
    Xl1200SerialChannelStatus st;
    serial_host_get_status(&sh, XL1200_SERIAL_CH_IO1_A, &st);
    assert(st.has_line_params && st.line_params.baud == 38400U && st.line_params.rts_cts);

#ifndef _WIN32
    /* POSIX PTY backend with symlink + raw bidirectional loopback */
    char link_path[128];
    snprintf(link_path, sizeof(link_path), "/tmp/xl1200_test_pty_%u", (unsigned)emu_pid());
    char spec[160];
    snprintf(spec, sizeof(spec), "pty:%s", link_path);
    assert(serial_host_configure(&sh, XL1200_SERIAL_CH_IO1_B, spec, err, sizeof(err)));
    serial_host_get_status(&sh, XL1200_SERIAL_CH_IO1_B, &st);
    assert(st.mode == SERIAL_MODE_PTY);
    assert(st.connected);
    assert(st.pty_path[0] != '\0');

    int sfd = open(link_path, O_RDWR | O_NOCTTY | O_NONBLOCK);
    assert(sfd >= 0);
    {
        /* macOS/BSD resets PTY slave termios to canonical/echo defaults on last-close;
         * put the opened slave end into raw mode just like a real serial terminal client. */
        struct termios tio;
        if (tcgetattr(sfd, &tio) == 0) {
            tio.c_iflag &= (tcflag_t)~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON | IXOFF);
            tio.c_oflag &= (tcflag_t)~OPOST;
            tio.c_lflag &= (tcflag_t)~(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
            tio.c_cflag &= (tcflag_t)~(CSIZE | PARENB);
            tio.c_cflag |= (CS8 | CREAD | CLOCAL);
            assert(tcsetattr(sfd, TCSANOW, &tio) == 0);
        }
    }

    /* Guest TX -> slave PTY read */
    const char *g2h = "XL1200-PTY-TX";
    for (size_t i = 0U; i < strlen(g2h); i++) {
        cb.on_tx_byte(cb.ctx, XL1200_SERIAL_CH_IO1_B, (uint8_t)g2h[i]);
    }
    serial_host_poll(&sh);
    char rbuf[64] = {0};
    size_t got = 0U;
    for (int tries = 0; tries < 50 && got < strlen(g2h); tries++) {
        ssize_t n = read(sfd, rbuf + got, sizeof(rbuf) - 1U - got);
        if (n > 0) {
            got += (size_t)n;
        } else {
            emu_sleep_us(2000U);
        }
    }
    assert(got == strlen(g2h) && memcmp(rbuf, g2h, got) == 0);

    /* Slave PTY write -> guest RX */
    const char *h2g = "HOST-PTY-RX";
    assert(write(sfd, h2g, strlen(h2g)) == (ssize_t)strlen(h2g));
    char gbuf[64] = {0};
    size_t ggot = 0U;
    for (int tries = 0; tries < 50 && ggot < strlen(h2g); tries++) {
        serial_host_poll(&sh);
        uint8_t b = 0U;
        while (ggot < sizeof(gbuf) - 1U && cb.poll_rx_byte(cb.ctx, XL1200_SERIAL_CH_IO1_B, &b)) {
            gbuf[ggot++] = (char)b;
        }
        if (ggot < strlen(h2g)) {
            emu_sleep_us(2000U);
        }
    }
    assert(ggot == strlen(h2g) && memcmp(gbuf, h2g, ggot) == 0);
    (void)close(sfd);
#endif

    serial_host_destroy(&sh);
    printf("PASS: test_pty_and_dev_backends\n");
}

int main(void) {
    test_tcp_listen_ipv4_and_ipv6();
    test_tcp_connect_client_mode();
    test_pipe_backend();
    test_file_capture_and_reconfigure();
    test_script_buffer_mode();
    test_pty_and_dev_backends();
    printf("ALL SERIAL HOST TESTS PASSED\n");
    return 0;
}
