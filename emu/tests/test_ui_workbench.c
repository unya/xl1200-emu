/*
 * SPDX-License-Identifier: MIT
 *
 * test_ui_workbench.c — SDL3 Dummy-Driver Tests for microui Top Bar & Workbenches
 *
 * Verifies:
 *   1. Pure hardware capture sizes (1084x840 trim / 1152x908 full) are unaffected
 *      by the 22px microui top menu bar.
 *   2. Windowed viewport reserves top 22px menu bar with zero overlap against vram_rect.
 *   3. Fullscreen auto-hides the top menu bar (top_h == 0).
 *   4. Zero-arg ui_workbench_open_machine_setup renders cleanly under SDL_VIDEODRIVER=dummy
 *      and blocks mouse capture while unconfigured.
 *   5. Mouse-capture click-through guard: clicking an open dropdown or hovering a UI
 *      container blocks capture; clicking outside an open dropdown dismisses it without
 *      capturing; clicking VRAM when clear enters capture; tapping Right-Ctrl releases it.
 *   6. want_text_input toggles cleanly with microui textbox focus.
 */

#include "emu_os.h"
#include "ivory_audio.h"
#include "ivory_emu.h"
#include "ivory_script.h"
#include "ivory_serial_host.h"
#include "ivory_ui.h"

#include <SDL3/SDL.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void push_mouse_move(float x, float y) {
    SDL_Event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = SDL_EVENT_MOUSE_MOTION;
    ev.motion.x = x;
    ev.motion.y = y;
    assert(SDL_PushEvent(&ev));
}

static void push_mouse_click(float x, float y, bool down) {
    SDL_Event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
    ev.button.button = SDL_BUTTON_LEFT;
    ev.button.down = down;
    ev.button.x = x;
    ev.button.y = y;
    assert(SDL_PushEvent(&ev));
}

static void push_key(SDL_Scancode sc, bool down) {
    SDL_Event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    ev.key.scancode = sc;
    ev.key.down = down;
    ev.key.repeat = false;
    assert(SDL_PushEvent(&ev));
}

static void push_text_input(const char *text) {
    SDL_Event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = SDL_EVENT_TEXT_INPUT;
    ev.text.text = text;
    assert(SDL_PushEvent(&ev));
}

static void ui_click_at(Xl1200Console *con, const IvoryMem *mem, float x, float y) {
    /* Two frames after mousemove: frame 1 updates microui hover_root, frame 2 updates hover id. */
    push_mouse_move(x, y);
    sdl_console_poll_events(con);
    sdl_console_present(con, mem);
    sdl_console_present(con, mem);

    push_mouse_click(x, y, true);
    sdl_console_poll_events(con);
    sdl_console_present(con, mem);

    push_mouse_click(x, y, false);
    sdl_console_poll_events(con);
    sdl_console_present(con, mem);
}

static void test_pure_capture_sizes(MerlinBoard *board, IvoryMem *mem) {
    char tmp_dir[256];
    assert(emu_temp_dir(tmp_dir, sizeof(tmp_dir)));

    char y4m_trim[384];
    char y4m_full[384];
    snprintf(y4m_trim, sizeof(y4m_trim), "%s/ivory_ui_test_trim_%u.y4m",
             tmp_dir, (unsigned)emu_pid());
    snprintf(y4m_full, sizeof(y4m_full), "%s/ivory_ui_test_full_%u.y4m",
             tmp_dir, (unsigned)emu_pid());

    Xl1200VideoRec rec;
    memset(&rec, 0, sizeof(rec));
    board->console.overscan_trim = true;
    board->console.status_bar_enabled = true;
    assert(video_rec_start(&rec, y4m_trim, 10U, &board->console, mem, 1000U) == IVORY_OK);
    assert(rec.width == 1084U && rec.height == 840U);
    video_rec_stop(&rec, &board->console, mem);
    (void)emu_unlink_file(y4m_trim);

    board->console.overscan_trim = false;
    assert(video_rec_start(&rec, y4m_full, 10U, &board->console, mem, 1000U) == IVORY_OK);
    assert(rec.width == 1152U && rec.height == 908U);
    video_rec_stop(&rec, &board->console, mem);
    (void)emu_unlink_file(y4m_full);

    board->console.overscan_trim = true;
    printf("PASS: test_pure_capture_sizes (1084x840 trim, 1152x908 full)\n");
}

typedef struct MockPowerCtx {
    DebugCtlServer *dbg;
    Xl1200Console  *con;
    bool            succeed;
    int             cold_boot_calls;
} MockPowerCtx;

static bool mock_cold_boot(void *ctx, bool unpause, char *err_buf, size_t err_cap) {
    MockPowerCtx *m = (MockPowerCtx *)ctx;
    m->cold_boot_calls++;
    if (!m->succeed) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "missing Boot PROM");
        }
        return false;
    }
    m->dbg->powered_off = false;
    m->dbg->paused = !unpause;
    m->con->cpu_paused = !unpause;
    return true;
}

int main(void) {
    /* Force SDL3 dummy video driver so tests run identically headlessly on Linux & Wine. */
    (void)SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");

    MerlinBoard *board = (MerlinBoard *)emu_aligned_alloc(4096U, sizeof(MerlinBoard));
    IvoryMem *mem = (IvoryMem *)emu_aligned_alloc(4096U, sizeof(IvoryMem));
    assert(board != NULL && mem != NULL);

    console_hw_init(&board->console, false);
    board->console.overscan_trim = true;
    board->console.status_bar_enabled = true;
    board->console.cpu_paused = false;

    mem->vram_words = IVORY_EMU_VRAM_WORDS;
    mem->vram = (IvoryWord *)calloc(mem->vram_words, sizeof(IvoryWord));
    mem->board = board;
    assert(mem->vram != NULL);

    /* 1. Pure capture dimensions remain bit-exact (no top menu bar baked in). */
    test_pure_capture_sizes(board, mem);

    /* 2. Open SDL3 window under dummy driver & wire UiWorkbench overlay. */
    assert(sdl_console_open(&board->console, "XL1200 UI Test") == IVORY_OK);

    EmuMachineConfig cfg;
    emu_machine_config_init_defaults(&cfg);
    char active_cfg_path[512] = "";
    bool unconfigured = true;
    Xl1200SerialHost serial_host;
    serial_host_init(&serial_host);

    Xl1200AudioConfig acfg = {
        .enabled = false,
        .headless = true,
        .muted = false,
        .host_volume = XL1200_AUDIO_DEFAULT_VOLUME
    };
    Xl1200Audio *audio = sdl_audio_create(&acfg);
    assert(audio != NULL);

    DebugCtlServer dbg;
    debug_ctl_init(&dbg);
    dbg.audio_host = audio;
    dbg.video_rec.audio_host = audio;
    dbg.powered_off = true;
    dbg.paused = true;
    board->console.cpu_paused = true;

    MockPowerCtx power_ctx = {
        .dbg = &dbg,
        .con = &board->console,
        .succeed = false,
        .cold_boot_calls = 0
    };

    UiWorkbenchHost host;
    memset(&host, 0, sizeof(host));
    host.host_ctx = &power_ctx;
    host.cfg = &cfg;
    host.active_config_path = active_cfg_path;
    host.active_config_path_cap = sizeof(active_cfg_path);
    host.unconfigured = &unconfigured;
    host.dbg = &dbg;
    host.serial_host = &serial_host;
    host.audio = audio;
    host.board = board;
    host.mem = mem;
    host.con = &board->console;
    host.cold_boot_from_cfg = mock_cold_boot;

    UiWorkbench *wb = ui_workbench_create(&host);
    assert(wb != NULL);

    Xl1200UiOverlay ov;
    ui_workbench_fill_overlay(wb, &ov);
    sdl_console_set_overlay(&board->console, &ov);

    /* 3. Zero-arg Machine Setup auto-open + unconfigured capture block + 22px non-overlap. */
    ui_workbench_open_machine_setup(wb);
    sdl_console_present(&board->console, mem);

    float vx = 0.0f, vy = 0.0f, vw = 0.0f, vh = 0.0f;
    assert(sdl_console_get_vram_rect(&board->console, &vx, &vy, &vw, &vh));
    assert(vy >= (float)XL1200_TOP_MENUBAR_HEIGHT);
    assert(vw > 0.0f && vh > 0.0f);

    UiWorkbenchTestState st;
    ui_workbench_get_state_for_test(wb, &st);
    assert(st.machine_setup_open);
    assert(!st.allow_mouse_capture);
    assert(!st.want_text_input);
    printf("PASS: test_menubar_non_overlap_and_zero_arg_setup (vram_y=%.1f >= %d)\n",
           vy, XL1200_TOP_MENUBAR_HEIGHT);

    /* 4. TextInput focus gate: click inside Machine Name textbox inside Machine Setup
     *    (window at x=52,y=42; title=28 + pad=8 + profile=22+6 + btns=27+6 + tabs=27+6 -> y=172..197). */
    ui_click_at(&board->console, mem, 300.0f, 184.0f);
    ui_workbench_get_state_for_test(wb, &st);
    assert(st.want_text_input);
    assert(!board->console.mouse_captured);

    /* Click in empty VRAM outside Machine Setup -> unfocuses textbox, want_text_input false. */
    ui_click_at(&board->console, mem, 960.0f, 680.0f);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.want_text_input);
    assert(!board->console.mouse_captured); /* Still blocked because unconfigured == true! */
    printf("PASS: test_text_input_focus_gate\n");

    /* 5. Close Machine Setup (click close X at top-right of title bar: x=52+760-14=798, y=42+14=56)
     *    and mark machine configured. */
    const float setup_close_x = 798.0f;
    const float setup_close_y = 56.0f;
    ui_click_at(&board->console, mem, setup_close_x, setup_close_y);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.machine_setup_open);

    unconfigured = false;

    /* 5b. Powered-off state blocks mouse capture even when configured; clicking the
     *     menubar "Power On" button invokes cold_boot_from_cfg, reopens Machine Setup
     *     on failure, and transitions to running on success. */
    sdl_console_present(&board->console, mem);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.allow_mouse_capture);
    float power_btn_x = (float)st.last_out_w - 305.0f;
    ui_click_at(&board->console, mem, power_btn_x, 14.0f);
    ui_workbench_get_state_for_test(wb, &st);
    assert(power_ctx.cold_boot_calls == 1);
    assert(dbg.powered_off);
    assert(st.machine_setup_open);

    /* Now let Power On succeed; click Power On again and close Machine Setup. */
    power_ctx.succeed = true;
    ui_click_at(&board->console, mem, power_btn_x, 14.0f);
    assert(power_ctx.cold_boot_calls == 2);
    assert(!dbg.powered_off && !dbg.paused);
    ui_click_at(&board->console, mem, setup_close_x, setup_close_y);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.machine_setup_open);
    printf("PASS: test_powered_off_power_on_flow\n");

    /* 5c. Menu -> Configure Machine... cleanly reopens Machine Setup even after closing via X. */
    ui_click_at(&board->console, mem, 40.0f, 14.0f); /* Open Machine dropdown */
    ui_workbench_get_state_for_test(wb, &st);
    assert(st.menubar_open);
    ui_click_at(&board->console, mem, 60.0f, 48.0f); /* Click "Configure Machine..." */
    sdl_console_present(&board->console, mem);       /* Verify it stays open on subsequent frames */
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.menubar_open);
    assert(st.machine_setup_open);

    /* Close Machine Setup via X, then reopen directly on Disks & SCSI via Media menu. */
    ui_click_at(&board->console, mem, setup_close_x, setup_close_y);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.machine_setup_open);

    ui_click_at(&board->console, mem, 115.0f, 14.0f); /* Open Media dropdown */
    ui_workbench_get_state_for_test(wb, &st);
    assert(st.menubar_open);
    ui_click_at(&board->console, mem, 140.0f, 48.0f); /* Click "Configure SCSI Disks..." */
    sdl_console_present(&board->console, mem);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.menubar_open);
    assert(st.machine_setup_open);
    printf("PASS: test_menu_reopen_machine_setup_after_close\n");

    /* 5d. Configure VMEbus Expansion toggles in Firmware & Memory tab, then SCSI Target 0 in Disks & SCSI tab. */
    ui_click_at(&board->console, mem, 420.0f, 152.0f); /* Click "Firmware & Memory" tab */
    ui_click_at(&board->console, mem, 120.0f, 518.0f); /* Check "Univision UDC-3400 Color Board" */
    ui_click_at(&board->console, mem, 120.0f, 549.0f); /* Check "IVPV Idle Yield" */
    ui_click_at(&board->console, mem, 680.0f, 152.0f); /* Switch back to "Disks & SCSI" tab */

    /* Target 0 row (y=233..258): Kind button x=194, Mode button x=265, Path textbox x=420. */
    ui_click_at(&board->console, mem, 194.0f, 245.0f); /* Empty -> Disk */
    ui_click_at(&board->console, mem, 265.0f, 245.0f); /* RW -> RO */
    ui_click_at(&board->console, mem, 265.0f, 245.0f); /* RO -> Ovl */
    ui_click_at(&board->console, mem, 420.0f, 245.0f); /* Focus target 0 path textbox */
    push_text_input("genera-sys.dsk");
    sdl_console_poll_events(&board->console);
    sdl_console_present(&board->console, mem);

    char tmp_dir[256];
    assert(emu_temp_dir(tmp_dir, sizeof(tmp_dir)));
    snprintf(active_cfg_path, sizeof(active_cfg_path),
             "%s/ivory_ui_test_cfg_%u.scm", tmp_dir, (unsigned)emu_pid());
    ui_click_at(&board->console, mem, 242.0f, 119.0f); /* Click "Save" button */
    assert(cfg.vme_univision);
    assert(cfg.vme_ivpv);
    assert(cfg.scsi[0].kind == SCSI_DEV_DISK);
    assert(strcmp(cfg.scsi[0].path, "genera-sys.dsk") == 0);
    assert(cfg.scsi[0].overlay_enabled);
    assert(!cfg.scsi[0].read_only);

    FILE *cfp = fopen(active_cfg_path, "rb");
    assert(cfp != NULL);
    char saved_scm[4096];
    size_t nread = fread(saved_scm, 1U, sizeof(saved_scm) - 1U, cfp);
    fclose(cfp);
    saved_scm[nread] = '\0';
    assert(strstr(saved_scm, ":vme-univision #t") != NULL);
    assert(strstr(saved_scm, ":vme-ivpv     #t") != NULL);
    assert(strstr(saved_scm, "(0 :disk \"genera-sys.dsk\" :mode :overlay)") != NULL);
    (void)emu_unlink_file(active_cfg_path);
    active_cfg_path[0] = '\0';

    /* Close Machine Setup via X and verify Disk & Image Tools also reopens cleanly after close. */
    ui_click_at(&board->console, mem, setup_close_x, setup_close_y);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.machine_setup_open);

    ui_click_at(&board->console, mem, 115.0f, 14.0f); /* Open Media dropdown */
    ui_click_at(&board->console, mem, 140.0f, 80.0f); /* Click "Disk & Image Tools..." */
    sdl_console_present(&board->console, mem);
    ui_workbench_get_state_for_test(wb, &st);
    assert(st.media_manager_open);
    ui_click_at(&board->console, mem, 798.0f, 68.0f); /* Close Disk & Image Tools via X */
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.media_manager_open);
    ui_click_at(&board->console, mem, 115.0f, 14.0f); /* Reopen via Media dropdown */
    ui_click_at(&board->console, mem, 140.0f, 80.0f);
    sdl_console_present(&board->console, mem);
    ui_workbench_get_state_for_test(wb, &st);
    assert(st.media_manager_open);
    ui_click_at(&board->console, mem, 798.0f, 68.0f); /* Close again before capture guard test */
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.media_manager_open);
    printf("PASS: test_machine_setup_scsi_disks_and_tools_reopen\n");

    /* 6. Dropdown click-through guard: click "Machine" in top bar (x=40, y=14) -> opens dropdown. */
    ui_click_at(&board->console, mem, 40.0f, 14.0f);
    ui_workbench_get_state_for_test(wb, &st);
    assert(st.menubar_open);
    assert(!st.allow_mouse_capture);

    /* Click inside VRAM (960, 680) while dropdown is open -> dismisses menu WITHOUT capturing! */
    ui_click_at(&board->console, mem, 960.0f, 680.0f);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.menubar_open);
    assert(!board->console.mouse_captured);

    /* Now with menu closed and cursor over empty VRAM (960, 680), click enters capture! */
    assert(st.allow_mouse_capture);
    push_mouse_click(960.0f, 680.0f, true);
    sdl_console_poll_events(&board->console);
    push_mouse_click(960.0f, 680.0f, false);
    sdl_console_poll_events(&board->console);
    /* Under SDL dummy video driver, SDL_SetWindowRelativeMouseMode succeeds -> captured! */
    assert(board->console.mouse_captured);

    /* Solo Right-Ctrl tap releases mouse capture. */
    push_key(SDL_SCANCODE_RCTRL, true);
    push_key(SDL_SCANCODE_RCTRL, false);
    sdl_console_poll_events(&board->console);
    assert(!board->console.mouse_captured);
    printf("PASS: test_mouse_capture_guard_and_rctrl_release\n");

    /* 7. UI workbench bug report archive helper works cleanly via fallback path. */
    char br_zip[384];
    snprintf(br_zip, sizeof(br_zip), "%s/ivory_ui_test_br_%u.zip", tmp_dir, (unsigned)emu_pid());
    char br_err[256] = "";
    assert(ui_workbench_save_bug_report(wb, br_zip, br_err, sizeof(br_err)));
    FILE *zfp = fopen(br_zip, "rb");
    assert(zfp != NULL);
    unsigned char zhdr[4] = {0};
    assert(fread(zhdr, 1U, 4U, zfp) == 4U);
    fclose(zfp);
    assert(zhdr[0] == 'P' && zhdr[1] == 'K' && zhdr[2] == 0x03 && zhdr[3] == 0x04);
    (void)emu_unlink_file(br_zip);
    printf("PASS: test_ui_workbench_save_bug_report\n");

    /* 7b. Video Recording UI: open via View menu, close/reopen, select 30 FPS, start/stop .y4m. */
    ui_click_at(&board->console, mem, 435.0f, 14.0f);  /* Open View dropdown */
    ui_workbench_get_state_for_test(wb, &st);
    assert(st.menubar_open);
    ui_click_at(&board->console, mem, 450.0f, 177.0f); /* Click "Video Recording..." (5th item) */
    sdl_console_present(&board->console, mem);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.menubar_open);
    assert(st.video_rec_open);

    /* Close via X (124 + 620 - 14 = 730, 84 + 14 = 98) and reopen via View menu. */
    ui_click_at(&board->console, mem, 730.0f, 98.0f);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.video_rec_open);
    ui_click_at(&board->console, mem, 435.0f, 14.0f);
    ui_click_at(&board->console, mem, 450.0f, 177.0f);
    sdl_console_present(&board->console, mem);
    ui_workbench_get_state_for_test(wb, &st);
    assert(st.video_rec_open);

    /* Select 30 FPS preset (x=470, y=191), type path without .y4m (x=360, y=160), Start! */
    ui_click_at(&board->console, mem, 470.0f, 191.0f);
    ui_click_at(&board->console, mem, 360.0f, 160.0f);
    char vid_base[360];
    char vid_y4m[384];
    snprintf(vid_base, sizeof(vid_base), "%s/ivory_ui_test_rec_%u", tmp_dir, (unsigned)emu_pid());
    snprintf(vid_y4m, sizeof(vid_y4m), "%s.y4m", vid_base);
    push_text_input(vid_base);
    sdl_console_poll_events(&board->console);
    for (int f = 0; f < 4; f++) {
        sdl_console_present(&board->console, mem);
    }

    ui_click_at(&board->console, mem, 242.0f, 256.0f); /* Click "Start Recording" */
    assert(dbg.video_rec.active);
    assert(dbg.video_rec.fps == 30U);
    assert(dbg.video_rec.width == 1084U && dbg.video_rec.height == 840U);

    /* Render another frame so the top-bar live "Stop REC mm:ss" indicator executes cleanly. */
    sdl_console_present(&board->console, mem);
    ui_click_at(&board->console, mem, 242.0f, 256.0f); /* Click "Stop Recording" */
    assert(!dbg.video_rec.active);

    FILE *vfp = fopen(vid_y4m, "rb");
    assert(vfp != NULL);
    char y4m_hdr[64] = "";
    size_t vn = fread(y4m_hdr, 1U, sizeof(y4m_hdr) - 1U, vfp);
    fclose(vfp);
    y4m_hdr[vn] = '\0';
    assert(strncmp(y4m_hdr, "YUV4MPEG2 W1084 H840 F30:1 ", 27U) == 0);
    (void)emu_unlink_file(vid_y4m);

    /* Close Video Recording window via X. */
    ui_click_at(&board->console, mem, 730.0f, 98.0f);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.video_rec_open);
    printf("PASS: test_video_recording_ui (30fps auto-.y4m, live Stop REC bar)\n");

    /* 7c. View dropdown item 7 ("Color Display") toggles sdl_console_is_color_visible
     *     (also verifies ui_dropdown_item_count() == 7 covers item 7 at y=228..254). */
    sdl_console_set_color_enabled(&board->console, true);
    assert(sdl_console_is_color_visible(&board->console));
    ui_click_at(&board->console, mem, 435.0f, 14.0f);  /* Open View dropdown */
    ui_workbench_get_state_for_test(wb, &st);
    assert(st.menubar_open);
    ui_click_at(&board->console, mem, 450.0f, 241.0f); /* Click 7th item: "Color Display" */
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.menubar_open);
    assert(!sdl_console_is_color_visible(&board->console));

    ui_click_at(&board->console, mem, 435.0f, 14.0f);  /* Reopen View dropdown */
    ui_click_at(&board->console, mem, 450.0f, 241.0f); /* Toggle Color Display back on */
    assert(sdl_console_is_color_visible(&board->console));
    sdl_console_set_color_enabled(&board->console, false);
    printf("PASS: test_view_color_display_toggle_and_dropdown_height\n");

    /* 7d. View dropdown item 8 ("Mute Console Audio") toggles audio mute state cleanly. */
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.audio_muted && !sdl_audio_is_muted(audio));
    assert(st.audio_volume == XL1200_AUDIO_DEFAULT_VOLUME);

    ui_click_at(&board->console, mem, 435.0f, 14.0f);  /* Open View dropdown */
    ui_workbench_get_state_for_test(wb, &st);
    assert(st.menubar_open);
    ui_click_at(&board->console, mem, 450.0f, 269.0f); /* Click 8th item: "Mute Console Audio" */
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.menubar_open);
    assert(st.audio_muted && sdl_audio_is_muted(audio));

    ui_click_at(&board->console, mem, 435.0f, 14.0f);  /* Reopen View dropdown */
    ui_click_at(&board->console, mem, 450.0f, 269.0f); /* Unmute Console Audio */
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.audio_muted && !sdl_audio_is_muted(audio));
    printf("PASS: test_view_mute_console_audio_toggle\n");

    /* 7e. Video Recording audio sidecar (.wav) checkbox toggles video_rec_audio cleanly. */
    ui_click_at(&board->console, mem, 435.0f, 14.0f);  /* Open View dropdown */
    ui_click_at(&board->console, mem, 450.0f, 177.0f); /* Click "Video Recording..." */
    sdl_console_present(&board->console, mem);
    ui_workbench_get_state_for_test(wb, &st);
    assert(st.video_rec_open && !st.video_rec_audio);

    /* Checkbox sits directly below Start Recording row (y=256) -> ~y=286, x=200 */
    ui_click_at(&board->console, mem, 200.0f, 286.0f);
    ui_workbench_get_state_for_test(wb, &st);
    assert(st.video_rec_audio && dbg.video_rec.record_audio);

    /* Uncheck and close Video Recording window */
    ui_click_at(&board->console, mem, 200.0f, 286.0f);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.video_rec_audio && !dbg.video_rec.record_audio);
    ui_click_at(&board->console, mem, 730.0f, 98.0f);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.video_rec_open);
    printf("PASS: test_video_recording_audio_sidecar_checkbox\n");

    /* 8. Debug & Snapshots 4-tab sweep (powered off / NULL cpu safety) */
    for (int tab = 0; tab < 4; tab++) {
        ui_workbench_open_debug_tab(wb, tab);
        sdl_console_present(&board->console, mem);
        ui_workbench_get_state_for_test(wb, &st);
        assert(st.debug_open);
        assert(st.debug_tab == tab);
    }
    printf("PASS: test_debug_tabs_powered_off_safe (tabs 0..3)\n");

    /* 9. Fullscreen auto-hides top menu bar. */
    bool fs_want_text = true;
    ov.render(ov.ctx, NULL, 1084, 840, true, &fs_want_text);
    ui_workbench_get_state_for_test(wb, &st);
    assert(st.last_is_fullscreen);
    assert(!st.menubar_open);
    assert(!fs_want_text);
    printf("PASS: test_fullscreen_hides_top_menubar\n");

    sdl_console_set_overlay(&board->console, NULL);
    ui_workbench_destroy(wb);
    sdl_audio_destroy(audio);
    sdl_console_close(&board->console);
    serial_host_destroy(&serial_host);
    free(mem->vram);
    emu_aligned_free(mem);
    emu_aligned_free(board);

    printf("ALL UI WORKBENCH TESTS PASSED\n");
    return 0;
}
