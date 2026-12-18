/*
 * SPDX-License-Identifier: MIT
 *
 * test_video_in.c — Unit & Loopback Tests for FrameThrower Host Video Input
 *                   (PPM P6, Y4M 4:2:0/4:2:2/4:4:4, TCP Streaming Y4M, SDL3 Camera)
 */

#include "emu_os.h"
#include "emu_ipc.h"
#include "ivory_video_in.h"
#include "ivory_framethrower.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void make_temp_path(char *out, size_t cap, const char *name) {
#if defined(_WIN32)
    const char *dir = getenv("TEMP");
    if (!dir || dir[0] == '\0') dir = ".";
    snprintf(out, cap, "%s\\ivory_test_vin_%u_%s", dir, emu_pid(), name);
#else
    const char *dir = getenv("TMPDIR");
    if (!dir || dir[0] == '\0') dir = "/tmp";
    snprintf(out, cap, "%s/ivory_test_vin_%u_%s", dir, emu_pid(), name);
#endif
}

static bool poll_until_frame(FtVideoInput *vin, uint32_t max_ms,
                             const uint32_t **out_rgba,
                             uint32_t *out_w, uint32_t *out_h, uint32_t *out_seq) {
    uint32_t waited = 0U;
    while (waited < max_ms) {
        if (ft_video_in_poll(vin, 1000U, out_rgba, out_w, out_h, out_seq)) {
            return true;
        }
        emu_sleep_us(2000U);
        waited += 2U;
    }
    return false;
}

static void test_builtin_and_avp_mask(void) {
    uint8_t mask = 0U;
    assert(ft_parse_avp_mask("none", &mask) && mask == FT_AVP_MASK_NONE);
    assert(ft_parse_avp_mask("ntsc,601", &mask) && mask == (FT_AVP_MASK_NTSC | FT_AVP_MASK_601));
    assert(ft_parse_avp_mask("all", &mask) && mask == FT_AVP_MASK_ALL);
    assert(strcmp(ft_avp_mask_name(FT_AVP_MASK_ALL), "all") == 0);

    char err[128] = "sentinel";
    assert(ft_video_in_open("", err, sizeof(err)) == NULL && err[0] == '\0');
    assert(ft_video_in_open("bars", err, sizeof(err)) == NULL && err[0] == '\0');
    assert(ft_video_in_open("gradient", err, sizeof(err)) == NULL && err[0] == '\0');
    assert(ft_video_in_bound_port(NULL) == 0U);
}

static void test_ppm_file(void) {
    char path[256];
    make_temp_path(path, sizeof(path), "img.ppm");
    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    fprintf(fp, "P6\n# comment\n2 2\n255\n");
    const uint8_t rgb[12] = {
        255, 0, 0,     0, 255, 0,
        0, 0, 255,     16, 32, 48
    };
    assert(fwrite(rgb, 1U, sizeof(rgb), fp) == sizeof(rgb));
    fclose(fp);

    char err[128];
    FtVideoInput *vin = ft_video_in_open(path, err, sizeof(err));
    assert(vin != NULL);
    assert(ft_video_in_bound_port(vin) == 0U);

    const uint32_t *rgba = NULL;
    uint32_t w = 0U, h = 0U, seq = 0U;
    assert(ft_video_in_poll(vin, 0U, &rgba, &w, &h, &seq));
    assert(w == 2U && h == 2U && seq == 1U && rgba != NULL);
    assert(rgba[0] == UINT32_C(0xFF0000FF)); /* R=255 */
    assert(rgba[1] == UINT32_C(0xFF00FF00)); /* G=255 */
    assert(rgba[2] == UINT32_C(0xFFFF0000)); /* B=255 */
    assert(rgba[3] == UINT32_C(0xFF302010)); /* R=16,G=32,B=48 */
    /* Static PPM delivers once */
    assert(!ft_video_in_poll(vin, 100000U, &rgba, &w, &h, &seq));

    ft_video_in_close(vin);
    (void)remove(path);
}

static void test_y4m_file_c422(void) {
    char path[256];
    make_temp_path(path, sizeof(path), "clip.y4m");
    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    fprintf(fp, "YUV4MPEG2 W4 H2 F25:1 Ip C422\n");
    /* Frame 1: bright white (Y=235, U=128, V=128) */
    fprintf(fp, "FRAME\n");
    uint8_t y1[8];
    uint8_t uv1[4];
    memset(y1, 235, sizeof(y1));
    memset(uv1, 128, sizeof(uv1));
    assert(fwrite(y1, 1U, sizeof(y1), fp) == sizeof(y1));
    assert(fwrite(uv1, 1U, sizeof(uv1), fp) == sizeof(uv1));
    assert(fwrite(uv1, 1U, sizeof(uv1), fp) == sizeof(uv1));
    /* Frame 2: black (Y=16, U=128, V=128) */
    fprintf(fp, "FRAME\n");
    uint8_t y2[8];
    memset(y2, 16, sizeof(y2));
    assert(fwrite(y2, 1U, sizeof(y2), fp) == sizeof(y2));
    assert(fwrite(uv1, 1U, sizeof(uv1), fp) == sizeof(uv1));
    assert(fwrite(uv1, 1U, sizeof(uv1), fp) == sizeof(uv1));
    fclose(fp);

    char err[128];
    FtVideoInput *vin = ft_video_in_open(path, err, sizeof(err));
    assert(vin != NULL);

    const uint32_t *rgba = NULL;
    uint32_t w = 0U, h = 0U, seq = 0U;
    assert(ft_video_in_poll(vin, 0U, &rgba, &w, &h, &seq));
    assert(w == 4U && h == 2U && seq == 1U);
    assert((rgba[0] & 0xFFU) >= 250U); /* white */

    /* Not enough elapsed time for 25fps (40000 us) */
    assert(!ft_video_in_poll(vin, 10000U, &rgba, &w, &h, &seq));
    /* Advance past 40000 us -> frame 2 (black) */
    assert(ft_video_in_poll(vin, 35000U, &rgba, &w, &h, &seq));
    assert(seq == 2U);
    assert((rgba[0] & 0x00FFFFFFU) == 0U); /* black */

    /* Advance again -> wraps back to frame 1 (white) */
    assert(ft_video_in_poll(vin, 40000U, &rgba, &w, &h, &seq));
    assert(seq == 3U);
    assert((rgba[0] & 0xFFU) >= 250U);

    ft_video_in_close(vin);
    (void)remove(path);
}

static void test_tcp_streaming_y4m(void) {
    char err[256];
    /* Bad spec rejected cleanly */
    assert(ft_video_in_open("tcp-listen:", err, sizeof(err)) == NULL);
    assert(err[0] != '\0');

    /* Open ephemeral localhost listener */
    FtVideoInput *vin = ft_video_in_open("tcp-listen:127.0.0.1:0", err, sizeof(err));
    assert(vin != NULL);
    uint16_t port = ft_video_in_bound_port(vin);
    assert(port != 0U);

    /* Before any client connects, poll returns false immediately */
    const uint32_t *rgba = NULL;
    uint32_t w = 0U, h = 0U, seq = 0U;
    assert(!ft_video_in_poll(vin, 1000U, &rgba, &w, &h, &seq));

    /* Client 1: connect and stream 2 frames of 4x2 C422 */
    char addr[64];
    snprintf(addr, sizeof(addr), "127.0.0.1:%u", (unsigned)port);
    EmuEndpoint cli;
    emu_ipc_endpoint_init(&cli);
    assert(emu_ipc_tcp_connect(addr, &cli, err, sizeof(err)));

    const char *hdr1 = "YUV4MPEG2 W4 H2 F30:1 Ip C422\n";
    assert(emu_ipc_write_all(&cli, hdr1, strlen(hdr1)));

    /* Frame 1: white */
    uint8_t f1[6 + 8 + 4 + 4];
    memcpy(f1, "FRAME\n", 6U);
    memset(f1 + 6, 235, 8U);
    memset(f1 + 14, 128, 8U);
    assert(emu_ipc_write_all(&cli, f1, sizeof(f1)));

    assert(poll_until_frame(vin, 2000U, &rgba, &w, &h, &seq));
    assert(w == 4U && h == 2U && seq == 1U && rgba != NULL);
    assert((rgba[0] & 0xFFU) >= 250U);
    assert(((rgba[0] >> 8) & 0xFFU) >= 250U);
    assert(((rgba[0] >> 16) & 0xFFU) >= 250U);
    assert((rgba[0] >> 24) == 0xFFU);

    /* Frame 2: saturated red (Y=81, U=90, V=240 in BT.601) */
    uint8_t f2[6 + 8 + 4 + 4];
    memcpy(f2, "FRAME\n", 6U);
    memset(f2 + 6, 81, 8U);
    memset(f2 + 14, 90, 4U);
    memset(f2 + 18, 240, 4U);
    assert(emu_ipc_write_all(&cli, f2, sizeof(f2)));

    assert(poll_until_frame(vin, 2000U, &rgba, &w, &h, &seq));
    assert(w == 4U && h == 2U && seq == 2U);
    uint32_t r = rgba[0] & 0xFFU;
    uint32_t g = (rgba[0] >> 8) & 0xFFU;
    uint32_t b = (rgba[0] >> 16) & 0xFFU;
    assert(r > 200U && g < 40U && b < 40U);

    /* Disconnect client 1 */
    emu_ipc_endpoint_close(&cli);
    emu_sleep_us(25000U);

    /* Client 2: reconnect with different resolution (6x4 C444) */
    EmuEndpoint cli2;
    emu_ipc_endpoint_init(&cli2);
    assert(emu_ipc_tcp_connect(addr, &cli2, err, sizeof(err)));

    const char *hdr2 = "YUV4MPEG2 W6 H4 F60:1 Ip C444\n";
    assert(emu_ipc_write_all(&cli2, hdr2, strlen(hdr2)));
    uint8_t f3[6 + 24 * 3];
    memcpy(f3, "FRAME\n", 6U);
    memset(f3 + 6, 16, 24U);       /* Y = black */
    memset(f3 + 6 + 24, 128, 48U); /* U, V = neutral */
    assert(emu_ipc_write_all(&cli2, f3, sizeof(f3)));

    assert(poll_until_frame(vin, 2000U, &rgba, &w, &h, &seq));
    assert(w == 6U && h == 4U && seq == 3U);
    assert((rgba[0] & 0x00FFFFFFU) == 0U);
    assert((rgba[23] >> 24) == 0xFFU);

    emu_ipc_endpoint_close(&cli2);
    ft_video_in_close(vin);
}

static void test_camera_validation_and_lifecycle(void) {
    char err[256];
    /* Invalid camera specs must fail cleanly */
    assert(ft_video_in_open("camera:", err, sizeof(err)) == NULL);
    assert(err[0] != '\0');
    assert(ft_video_in_open("camera:abc", err, sizeof(err)) == NULL);
    assert(err[0] != '\0');
    assert(ft_video_in_open("camera:9999", err, sizeof(err)) == NULL);
    assert(err[0] != '\0');

    /* Opening default camera must never crash on headless/no-camera hosts,
     * and if a camera IS present it must poll & close cleanly. */
    FtCameraInfo cams[4];
    (void)ft_video_in_list_cameras(cams, 4U);

    err[0] = '\0';
    FtVideoInput *cam = ft_video_in_open("camera", err, sizeof(err));
    if (cam != NULL) {
        const uint32_t *rgba = NULL;
        uint32_t w = 0U, h = 0U, seq = 0U;
        (void)ft_video_in_poll(cam, 1000U, &rgba, &w, &h, &seq);
        ft_video_in_close(cam);
    } else {
        assert(err[0] != '\0');
    }
}

static void test_video_out_y4m_and_tcp_bridge(void) {
    char err[256];
    /* 1. Live XL1200-to-XL1200 TCP bridge: FtVideoOut(tcp-connect) -> FtVideoInput(tcp-listen) */
    FtVideoInput *vin = ft_video_in_open("tcp-listen:127.0.0.1:0", err, sizeof(err));
    assert(vin != NULL);
    uint16_t port = ft_video_in_bound_port(vin);
    assert(port != 0U);

    char dst[64];
    snprintf(dst, sizeof(dst), "tcp-connect:127.0.0.1:%u", (unsigned)port);
    FtVideoOut *vout = ft_video_out_open(dst, 30U, err, sizeof(err));
    assert(vout != NULL);

    uint32_t frame[4 * 2];
    for (uint32_t i = 0U; i < 8U; i++) {
        frame[i] = UINT32_C(0xFF00FF00); /* pure green (R=0, G=255, B=0) */
    }
    assert(ft_video_out_write_frame(vout, frame, 4U, 2U));

    const uint32_t *rgba = NULL;
    uint32_t w = 0U, h = 0U, seq = 0U;
    assert(poll_until_frame(vin, 2000U, &rgba, &w, &h, &seq));
    assert(w == 4U && h == 2U && seq == 1U && rgba != NULL);
    uint32_t r = rgba[0] & 0xFFU;
    uint32_t g = (rgba[0] >> 8) & 0xFFU;
    uint32_t b = (rgba[0] >> 16) & 0xFFU;
    assert(r < 25U && g > 220U && b < 25U);

    ft_video_out_close(vout);
    ft_video_in_close(vin);

    /* 2. File Y4M recording -> playback round-trip */
    char path[256];
    make_temp_path(path, sizeof(path), "out.y4m");
    FtVideoOut *fout = ft_video_out_open(path, 25U, err, sizeof(err));
    assert(fout != NULL);
    assert(ft_video_out_write_frame(fout, frame, 4U, 2U));
    ft_video_out_close(fout);

    FtVideoInput *fin = ft_video_in_open(path, err, sizeof(err));
    assert(fin != NULL);
    assert(ft_video_in_poll(fin, 0U, &rgba, &w, &h, &seq));
    assert(w == 4U && h == 2U && ((rgba[0] >> 8) & 0xFFU) > 220U);
    ft_video_in_close(fin);
    (void)remove(path);
}

int main(void) {
    test_builtin_and_avp_mask();
    test_ppm_file();
    test_y4m_file_c422();
    test_tcp_streaming_y4m();
    test_camera_validation_and_lifecycle();
    test_video_out_y4m_and_tcp_bridge();
    printf("test_video_in: ALL PASSED\n");
    return 0;
}
