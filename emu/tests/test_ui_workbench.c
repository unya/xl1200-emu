/*
 * SPDX-License-Identifier: MIT
 *
 * test_ui_workbench.c — SDL3 Dummy-Driver Tests for microui Top Bar & Workbenches
 *
 * Verifies:
 *   1. Pure hardware capture sizes (1024x874 trim / 1152x908 full) are unaffected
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
#include "ivory_shell.h"
#include "ivory_framethrower.h"
#include "ivory_keymap.h"
#include "ivory_script.h"
#include "ivory_serial_host.h"
#include "ivory_ui.h"
#include "ivory_ui_ft_panel.h"
#include "ivory_ui_kbd.h"
#include "ivory_script.h"
#include "ivory_ui_serial_term.h"
#include "ivory_ui_wizard.h"

#include <SDL3/SDL.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#else
#include <unistd.h>
#endif

static void test_set_env(const char *name, const char *val) {
#ifdef _WIN32
    (void)_putenv_s(name, val ? val : "");
#else
    if (val) {
        (void)setenv(name, val, 1);
    } else {
        (void)unsetenv(name);
    }
#endif
}

static void test_rmdir(const char *path) {
#ifdef _WIN32
    (void)_rmdir(path);
#else
    (void)rmdir(path);
#endif
}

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
    assert(rec.width == 1024U && rec.height == 874U);
    video_rec_stop(&rec, &board->console, mem);
    (void)emu_unlink_file(y4m_trim);

    board->console.overscan_trim = false;
    assert(video_rec_start(&rec, y4m_full, 10U, &board->console, mem, 1000U) == IVORY_OK);
    assert(rec.width == 1152U && rec.height == 908U);
    video_rec_stop(&rec, &board->console, mem);
    (void)emu_unlink_file(y4m_full);

    board->console.overscan_trim = true;
    printf("PASS: test_pure_capture_sizes (1024x874 trim, 1152x908 full)\n");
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

static bool mock_get_ft_status(void *ctx, FrameThrowerStatus *out) {
    (void)ctx;
    if (!out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->attached = true;
    out->mode_policy = FT_MODE_LLE;
    out->num_photons = 4U;
    out->fpu_enabled = true;
    out->avp_mask = FT_AVP_MASK_UNIVERSAL;
    out->width = 1280U;
    out->height = 1024U;
    out->bpp = 32U;
    return true;
}

static bool mock_reconfigure_ft_video(void *ctx, const char *spec,
                                      char *err_buf, size_t err_cap) {
    (void)ctx;
    (void)spec;
    (void)err_buf;
    (void)err_cap;
    return true;
}

/* ========================================================================== *
 * Unit Tests for UI QoL Subsystems                                           *
 * ========================================================================== */

static void test_ui_prefs_roundtrip_and_mru(const char *tmp_dir) {
    char prefs_path[384];
    snprintf(prefs_path, sizeof(prefs_path), "%s/ivory_ui_prefs_unit_%u.scm",
             tmp_dir, (unsigned)emu_pid());
    (void)emu_unlink_file(prefs_path);

    /* Verify IVORY_PREFS_PATH override is honored by emu_prefs_default_path(). */
    test_set_env("IVORY_PREFS_PATH", prefs_path);
    char resolved[512] = "";
    assert(emu_prefs_default_path(resolved, sizeof(resolved)));
    assert(strcmp(resolved, prefs_path) == 0);

    UiUserPrefs p;
    emu_prefs_init_defaults(&p);
    assert(p.scale_mode == (int)XL1200_SCALE_NEAREST);
    assert(p.crt_mode == (int)XL1200_CRT_OFF);
    assert(p.release_hotkey == (int)XL1200_RELEASE_RCTRL);
    assert(!p.large_font);
    assert(p.overscan_trim);
    assert(p.status_bar);
    assert(!p.audio_muted);
    assert(p.audio_volume == 60U);
    assert(p.clipboard_delay_ms == 20U);
    assert(p.recent_count == 0U);

    /* Populate every preference field with non-default values. */
    p.scale_mode = (int)XL1200_SCALE_INTEGER;
    p.crt_mode = (int)XL1200_CRT_AUTHENTIC;
    p.release_hotkey = (int)XL1200_RELEASE_F12;
    p.large_font = true;
    p.overscan_trim = false;
    p.status_bar = false;
    p.audio_muted = true;
    p.audio_volume = 42U;
    p.clipboard_delay_ms = 35U;
    snprintf(p.default_rom_low, sizeof(p.default_rom_low), "/roms/115988.bin");
    snprintf(p.default_rom_hi, sizeof(p.default_rom_hi), "/roms/115989.bin");
    snprintf(p.default_clean_rom, sizeof(p.default_clean_rom), "/roms/clean.rom");
    snprintf(p.default_kernel, sizeof(p.default_kernel), "/roms/fep.ilod");
    snprintf(p.default_machines_dir, sizeof(p.default_machines_dir), "/machines/xl1200");

    /* Add 12 distinct machines -> oldest 2 evicted, MRU order preserved. */
    for (int i = 0; i < 12; i++) {
        char mpath[128], mname[64];
        snprintf(mpath, sizeof(mpath), "/machines/m%02d/m%02d.scm", i, i);
        snprintf(mname, sizeof(mname), "Machine %02d", i);
        emu_prefs_add_recent(&p, mpath, mname);
    }
    assert(p.recent_count == UI_PREFS_MAX_RECENT);
    assert(strcmp(p.recent[0].path, "/machines/m11/m11.scm") == 0);
    assert(strcmp(p.recent[UI_PREFS_MAX_RECENT - 1U].path, "/machines/m02/m02.scm") == 0);

    /* Re-add an existing entry -> deduplicated & promoted to index 0 with updated name. */
    emu_prefs_add_recent(&p, "/machines/m05/m05.scm", "Machine 05 Updated");
    assert(p.recent_count == UI_PREFS_MAX_RECENT);
    assert(strcmp(p.recent[0].path, "/machines/m05/m05.scm") == 0);
    assert(strcmp(p.recent[0].name, "Machine 05 Updated") == 0);
    assert(strcmp(p.recent[1].path, "/machines/m11/m11.scm") == 0);
    for (size_t i = 1U; i < p.recent_count; i++) {
        assert(strcmp(p.recent[i].path, "/machines/m05/m05.scm") != 0);
    }

    /* Save & reload round-trip. */
    assert(emu_prefs_save(&p, prefs_path));
    UiUserPrefs loaded;
    memset(&loaded, 0xA5, sizeof(loaded));
    assert(emu_prefs_load(&loaded, prefs_path));
    assert(loaded.scale_mode == p.scale_mode);
    assert(loaded.crt_mode == p.crt_mode);
    assert(loaded.release_hotkey == p.release_hotkey);
    assert(loaded.large_font == p.large_font);
    assert(loaded.overscan_trim == p.overscan_trim);
    assert(loaded.status_bar == p.status_bar);
    assert(loaded.audio_muted == p.audio_muted);
    assert(loaded.audio_volume == p.audio_volume);
    assert(loaded.clipboard_delay_ms == p.clipboard_delay_ms);
    assert(strcmp(loaded.default_rom_low, p.default_rom_low) == 0);
    assert(strcmp(loaded.default_rom_hi, p.default_rom_hi) == 0);
    assert(strcmp(loaded.default_clean_rom, p.default_clean_rom) == 0);
    assert(strcmp(loaded.default_kernel, p.default_kernel) == 0);
    assert(strcmp(loaded.default_machines_dir, p.default_machines_dir) == 0);
    assert(loaded.recent_count == UI_PREFS_MAX_RECENT);
    for (size_t i = 0U; i < UI_PREFS_MAX_RECENT; i++) {
        assert(strcmp(loaded.recent[i].path, p.recent[i].path) == 0);
        assert(strcmp(loaded.recent[i].name, p.recent[i].name) == 0);
    }

    /* Clear recent & verify persistence. */
    emu_prefs_clear_recent(&loaded);
    assert(loaded.recent_count == 0U);
    assert(emu_prefs_save(&loaded, prefs_path));
    UiUserPrefs cleared;
    assert(emu_prefs_load(&cleared, prefs_path));
    assert(cleared.recent_count == 0U);

    (void)emu_unlink_file(prefs_path);
    printf("PASS: test_ui_prefs_roundtrip_and_mru\n");
}

typedef struct TestSlbLog {
    uint16_t pkts[256];
    size_t   count;
} TestSlbLog;

static void test_slb_emit(void *ctx, uint16_t pkt) {
    TestSlbLog *log = (TestSlbLog *)ctx;
    if (log->count < 256U) {
        log->pkts[log->count++] = pkt;
    }
}

static void test_keymap_introspection_and_kbd_sheet(void) {
    /* 1. ivory_keymap_slb_name() covers all 88 Symbolics keys. */
    for (uint8_t k = 0U; k < (uint8_t)SLB_KEY_COUNT; k++) {
        const char *nm = ivory_keymap_slb_name(k);
        assert(nm != NULL && nm[0] != '\0');
    }
    assert(strcmp(ivory_keymap_slb_name(SLB_LOCAL), "LOCAL") == 0);
    assert(strcmp(ivory_keymap_slb_name(SLB_SELECT), "SELECT") == 0);
    assert(strcmp(ivory_keymap_slb_name(SLB_ABORT), "ABORT") == 0);
    assert(strcmp(ivory_keymap_slb_name(SLB_RETURN), "RETURN") == 0);

    /* 2. ivory_keymap_find_host_key() across all 9 keymap profiles. */
    for (int pid = 0; pid < (int)IVORY_KEYMAP_COUNT; pid++) {
        char lbl[32] = "";
        assert(ivory_keymap_find_host_key((IvoryKeymapId)pid, SLB_A, lbl, sizeof(lbl)));
        assert(lbl[0] != '\0');
        assert(ivory_keymap_find_host_key((IvoryKeymapId)pid, SLB_SPACE, lbl, sizeof(lbl)));
        assert(lbl[0] != '\0');
        assert(ivory_keymap_find_host_key((IvoryKeymapId)pid, SLB_RETURN, lbl, sizeof(lbl)));
        assert(lbl[0] != '\0');
    }

    /* 3. ivory_keymap_ascii_to_slb(): all printable ASCII + controls + unshifted '(', ')', ':'. */
    uint8_t slb = 0U;
    bool need_shift = false;
    for (int c = 0x20; c <= 0x7E; c++) {
        assert(ivory_keymap_ascii_to_slb((char)c, &slb, &need_shift));
        assert(slb < (uint8_t)SLB_KEY_COUNT);
    }
    assert(ivory_keymap_ascii_to_slb('(', &slb, &need_shift) && slb == SLB_LPAREN && !need_shift);
    assert(ivory_keymap_ascii_to_slb(')', &slb, &need_shift) && slb == SLB_RPAREN && !need_shift);
    assert(ivory_keymap_ascii_to_slb(':', &slb, &need_shift) && slb == SLB_COLON && !need_shift);
    assert(ivory_keymap_ascii_to_slb('a', &slb, &need_shift) && slb == SLB_A && !need_shift);
    assert(ivory_keymap_ascii_to_slb('A', &slb, &need_shift) && slb == SLB_A && need_shift);
    assert(ivory_keymap_ascii_to_slb('\n', &slb, &need_shift) && slb == SLB_RETURN && !need_shift);
    assert(ivory_keymap_ascii_to_slb('\r', &slb, &need_shift) && slb == SLB_RETURN && !need_shift);
    assert(ivory_keymap_ascii_to_slb('\t', &slb, &need_shift) && slb == SLB_TAB && !need_shift);
    assert(ivory_keymap_ascii_to_slb('\b', &slb, &need_shift) && slb == SLB_RUBOUT && !need_shift);
    assert(ivory_keymap_ascii_to_slb('\x1b', &slb, &need_shift) && slb == SLB_ESCAPE && !need_shift);

    /* 4. Sticky modifiers & soft-key emission. */
    UiKbdSheetState ks;
    ui_kbd_sheet_init(&ks);
    assert(ui_kbd_sheet_is_modifier(SLB_LEFT_CONTROL));
    assert(ui_kbd_sheet_is_modifier(SLB_LEFT_META));
    assert(!ui_kbd_sheet_is_modifier(SLB_A));

    TestSlbLog log;
    memset(&log, 0, sizeof(log));
    ui_kbd_sheet_press_key(&ks, SLB_LEFT_CONTROL, test_slb_emit, &log);
    assert(ks.sticky_down[SLB_LEFT_CONTROL] && ks.sticky_count == 1U);
    assert(log.count == 1U && log.pkts[0] == ivory_keymap_slb_down_packet(SLB_LEFT_CONTROL));

    ui_kbd_sheet_press_key(&ks, SLB_ABORT, test_slb_emit, &log);
    assert(!ks.sticky_down[SLB_LEFT_CONTROL] && ks.sticky_count == 0U);
    assert(log.count == 4U);
    assert(log.pkts[1] == ivory_keymap_slb_down_packet(SLB_ABORT));
    assert(log.pkts[2] == ivory_keymap_slb_up_packet(SLB_ABORT));
    assert(log.pkts[3] == ivory_keymap_slb_up_packet(SLB_LEFT_CONTROL));

    /* Sticky toggle off & release_all. */
    memset(&log, 0, sizeof(log));
    ui_kbd_sheet_press_key(&ks, SLB_LEFT_META, test_slb_emit, &log);
    assert(ks.sticky_count == 1U);
    ui_kbd_sheet_press_key(&ks, SLB_LEFT_META, test_slb_emit, &log);
    assert(ks.sticky_count == 0U && log.count == 2U);
    assert(log.pkts[1] == ivory_keymap_slb_up_packet(SLB_LEFT_META));

    ui_kbd_sheet_press_key(&ks, SLB_LEFT_CONTROL, test_slb_emit, &log);
    ui_kbd_sheet_press_key(&ks, SLB_LEFT_SUPER, test_slb_emit, &log);
    assert(ks.sticky_count == 2U);
    ui_kbd_sheet_release_all(&ks, test_slb_emit, &log);
    assert(ks.sticky_count == 0U);

    /* Chord vs sequence soft-key emit. */
    UiSoftKeyDef seq_key;
    memset(&seq_key, 0, sizeof(seq_key));
    snprintf(seq_key.label, sizeof(seq_key.label), "Select L");
    seq_key.slb_codes[0] = SLB_SELECT;
    seq_key.slb_codes[1] = SLB_L;
    seq_key.count = 2U;
    seq_key.is_sequence = true;
    memset(&log, 0, sizeof(log));
    ui_kbd_sheet_emit_soft_key(&ks, &seq_key, test_slb_emit, &log);
    assert(log.count == 4U);
    assert(log.pkts[0] == ivory_keymap_slb_down_packet(SLB_SELECT));
    assert(log.pkts[1] == ivory_keymap_slb_up_packet(SLB_SELECT));
    assert(log.pkts[2] == ivory_keymap_slb_down_packet(SLB_L));
    assert(log.pkts[3] == ivory_keymap_slb_up_packet(SLB_L));

    /* 5. UiClipboardTyper: pacing, CRLF normalization, unshifted '(', and mid-stream abort. */
    UiClipboardTyper typer;
    ui_clipboard_typer_init(&typer);
    assert(!ui_clipboard_typer_active(&typer));

    const char *sample = "aA(\r\n";
    size_t queued = ui_clipboard_typer_start(&typer, sample, strlen(sample), 20U);
    /* 'a' (2) + 'A' (4: shift_d, A_d, A_u, shift_u) + '(' (2: unshifted!) + '\r\n'->Return (2) = 10 */
    assert(queued == 10U);
    assert(ui_clipboard_typer_active(&typer));
    assert(ui_clipboard_typer_remaining(&typer) == 10U);

    memset(&log, 0, sizeof(log));
    uint64_t t_ns = 1000000000ULL;
    assert(ui_clipboard_typer_tick(&typer, t_ns, test_slb_emit, &log));
    assert(log.count == 1U && log.pkts[0] == ivory_keymap_slb_down_packet(SLB_A));
    /* Ticking before 20ms elapses must NOT emit another packet. */
    assert(!ui_clipboard_typer_tick(&typer, t_ns + 10000000ULL, test_slb_emit, &log));
    assert(log.count == 1U);

    /* Step forward in 20ms increments until done. */
    for (int step = 0; step < 30 && ui_clipboard_typer_active(&typer); step++) {
        t_ns += 20000000ULL;
        (void)ui_clipboard_typer_tick(&typer, t_ns, test_slb_emit, &log);
    }
    assert(!ui_clipboard_typer_active(&typer));
    assert(ui_clipboard_typer_remaining(&typer) == 0U);
    assert(log.count == 10U);
    assert(log.pkts[2] == ivory_keymap_slb_down_packet(SLB_LEFT_SHIFT));
    assert(log.pkts[5] == ivory_keymap_slb_up_packet(SLB_LEFT_SHIFT));
    assert(log.pkts[6] == ivory_keymap_slb_down_packet(SLB_LPAREN));
    assert(log.pkts[8] == ivory_keymap_slb_down_packet(SLB_RETURN));
    assert(log.pkts[9] == ivory_keymap_slb_up_packet(SLB_RETURN));

    /* Mid-stream abort while Shift is held must emit Shift-UP cleanly.
     * Consecutive uppercase "ABCD" batches Shift: 1 shift-down + 4*(down+up) + 1 shift-up = 10. */
    memset(&log, 0, sizeof(log));
    assert(ui_clipboard_typer_start(&typer, "ABCD", 4U, 20U) == 10U);
    t_ns = 2000000000ULL;
    assert(ui_clipboard_typer_tick(&typer, t_ns, test_slb_emit, &log)); /* SLB_LEFT_SHIFT down */
    assert(typer.live_shift_down);
    ui_clipboard_typer_stop(&typer, test_slb_emit, &log);
    assert(!ui_clipboard_typer_active(&typer));
    assert(!typer.live_shift_down);
    assert(log.count == 2U && log.pkts[1] == ivory_keymap_slb_up_packet(SLB_LEFT_SHIFT));

    printf("PASS: test_keymap_introspection_and_kbd_sheet\n");
}

static void test_s7_define_soft_key(void) {
    EmuMachineConfig cfg;
    emu_machine_config_init_defaults(&cfg);

    EmuScriptHost shost;
    memset(&shost, 0, sizeof(shost));
    shost.cfg = &cfg;

    char err[256] = "";
    char out[256] = "";
    EmuScriptCtx *sc = emu_script_create(&shost, err, sizeof(err));
    assert(sc != NULL);
    assert(emu_script_soft_key_count(sc) == 0U);

    assert(emu_script_eval_string(
        sc,
        "(define-soft-key :label \"Cold Clear\" :keys '(ctrl meta shift clear-input))",
        NULL, out, sizeof(out), err, sizeof(err)));
    assert(emu_script_eval_string(
        sc,
        "(define-soft-key :label \"Listener\" :keys '(select #\\l) :sequence #t)",
        NULL, out, sizeof(out), err, sizeof(err)));
    assert(emu_script_eval_string(
        sc,
        "(define-soft-key :label \"Raw SLB\" :slb '(11 23))",
        NULL, out, sizeof(out), err, sizeof(err)));

    assert(emu_script_soft_key_count(sc) == 3U);

    UiSoftKeyDef sk;
    assert(emu_script_soft_key_get(sc, 0U, &sk));
    assert(strcmp(sk.label, "Cold Clear") == 0);
    assert(!sk.is_sequence && sk.count == 4U);
    assert(sk.slb_codes[0] == SLB_LEFT_CONTROL);
    assert(sk.slb_codes[1] == SLB_LEFT_META);
    assert(sk.slb_codes[2] == SLB_LEFT_SHIFT);
    assert(sk.slb_codes[3] == SLB_CLEAR_INPUT);

    assert(emu_script_soft_key_get(sc, 1U, &sk));
    assert(strcmp(sk.label, "Listener") == 0);
    assert(sk.is_sequence && sk.count == 2U);
    assert(sk.slb_codes[0] == SLB_SELECT && sk.slb_codes[1] == SLB_L);

    assert(emu_script_soft_key_get(sc, 2U, &sk));
    assert(strcmp(sk.label, "Raw SLB") == 0);
    assert(sk.count == 2U && sk.slb_codes[0] == 11U && sk.slb_codes[1] == 23U);

    /* Re-defining by same label updates in place without duplicating. */
    assert(emu_script_eval_string(
        sc,
        "(define-soft-key :label \"Cold Clear\" :keys '(ctrl abort))",
        NULL, out, sizeof(out), err, sizeof(err)));
    assert(emu_script_soft_key_count(sc) == 3U);
    assert(emu_script_soft_key_get(sc, 0U, &sk));
    assert(sk.count == 2U && sk.slb_codes[0] == SLB_LEFT_CONTROL && sk.slb_codes[1] == SLB_ABORT);

    emu_script_destroy(sc);
    printf("PASS: test_s7_define_soft_key\n");
}

static void test_serial_host_tap_and_term(void) {
    Xl1200SerialHost sh;
    serial_host_init(&sh);

    UiSerialTermState term;
    ui_serial_term_init(&term);
    serial_host_set_tap(&sh, ui_serial_term_on_bytes, &term);

    Xl1200SerialCallbacks cb;
    serial_host_fill_callbacks(&sh, &cb);

    /* 1. Passive tap works even in SERIAL_MODE_NONE (drains guest TX into terminal). */
    const char *msg_none = "FEP> \x1b[32mOK\x1b[0m\r\n";
    for (const char *p = msg_none; *p; p++) {
        cb.on_tx_byte(cb.ctx, 1U, (uint8_t)*p);
    }
    serial_host_poll(&sh);
    assert(ui_serial_term_raw_len(&term, 1U) == strlen(msg_none));
    char text[512] = "";
    assert(ui_serial_term_copy_text(&term, 1U, text, sizeof(text)) > 0U);
    assert(strstr(text, "FEP> OK") != NULL);
    assert(strstr(text, "\x1b[") == NULL); /* ANSI CSI stripped cleanly */

    /* 2. SERIAL_MODE_TERMINAL asserts ONLINE and tees TX/RX bidirectionally. */
    char err[128] = "";
    assert(serial_host_configure(&sh, 1U, "terminal", err, sizeof(err)));
    Xl1200SerialChannelStatus cst;
    serial_host_get_status(&sh, 1U, &cst);
    assert(cst.mode == SERIAL_MODE_TERMINAL);
    assert(cst.connected);
    assert(cst.dcd_cts_dsr == XL1200_SERIAL_MODEM_ONLINE);

    const char *rx_in = "hello\r";
    assert(serial_host_terminal_write(&sh, 1U, (const uint8_t *)rx_in, strlen(rx_in)) == strlen(rx_in));
    char guest_got[32] = "";
    size_t gn = 0U;
    uint8_t b = 0U;
    while (cb.poll_rx_byte(cb.ctx, 1U, &b) && gn + 1U < sizeof(guest_got)) {
        guest_got[gn++] = (char)b;
    }
    guest_got[gn] = '\0';
    assert(strcmp(guest_got, rx_in) == 0);

    /* 3. SERIAL_MODE_SCRIPT passive tap tees both script_read (TX) and script_write (RX). */
    assert(serial_host_configure(&sh, 0U, "script", err, sizeof(err)));
    const char *ch0_tx = "DIAG-TX\n";
    for (const char *p = ch0_tx; *p; p++) {
        cb.on_tx_byte(cb.ctx, 0U, (uint8_t)*p);
    }
    uint8_t sbuf[64];
    size_t sn = serial_host_script_read(&sh, 0U, sbuf, sizeof(sbuf));
    assert(sn == strlen(ch0_tx));
    assert(memcmp(sbuf, ch0_tx, sn) == 0);
    assert(ui_serial_term_copy_text(&term, 0U, text, sizeof(text)) > 0U);
    assert(strstr(text, "DIAG-TX") != NULL);

    const char *ch0_rx = "DIAG-RX";
    assert(serial_host_script_write(&sh, 0U, (const uint8_t *)ch0_rx, strlen(ch0_rx)) == strlen(ch0_rx));
    assert(ui_serial_term_raw_len(&term, 0U) >= strlen(ch0_tx) + strlen(ch0_rx));

    /* 4. Clear scrollback. */
    ui_serial_term_clear(&term, 1U);
    assert(ui_serial_term_raw_len(&term, 1U) == 0U);
    assert(ui_serial_term_copy_text(&term, 1U, text, sizeof(text)) == 0U);

    serial_host_set_tap(&sh, NULL, NULL);
    ui_serial_term_destroy(&term);
    serial_host_destroy(&sh);
    printf("PASS: test_serial_host_tap_and_term\n");
}

static void test_ui_wizard_identity_create_and_clone(const char *tmp_dir) {
    /* 1. Slugify & unique identity generation. */
    char slug[64] = "";
    ui_wizard_slugify("My XL1200 (Genera 8.3)!", slug, sizeof(slug));
    assert(slug[0] != '\0');

    uint32_t prev_serial = 4242U;
    uint32_t distinct_serials = 0U;
    for (int i = 0; i < 16; i++) {
        MerlinIdentityConfig id;
        memset(&id, 0, sizeof(id));
        ui_wizard_generate_identity(&id, prev_serial);
        assert(id.main_serial >= 1000U && id.main_serial <= 9999U);
        assert(id.io0_serial >= 1000U && id.io0_serial <= 9999U);
        assert(id.main_serial != prev_serial);
        assert(id.mac_addr[0] == 0x08U && id.mac_addr[1] == 0x00U && id.mac_addr[2] == 0x05U);
        if (id.main_serial != prev_serial) {
            distinct_serials++;
        }
        prev_serial = id.main_serial;
    }
    assert(distinct_serials == 16U);

    /* 2. Create a temp workspace for New + Clone tests. */
    char root_dir[384];
    snprintf(root_dir, sizeof(root_dir), "%s/ivory_wiz_test_%u", tmp_dir, (unsigned)emu_pid());

    /* Create dummy source disk & CD files. */
    char src_disk[448], src_cd[448];
    snprintf(src_disk, sizeof(src_disk), "%s/ivory_wiz_src_%u.dsk", tmp_dir, (unsigned)emu_pid());
    snprintf(src_cd, sizeof(src_cd), "%s/ivory_wiz_src_%u.iso", tmp_dir, (unsigned)emu_pid());
    {
        FILE *fp = fopen(src_disk, "wb");
        assert(fp != NULL);
        char z[4096];
        memset(z, 0x5A, sizeof(z));
        assert(fwrite(z, 1U, sizeof(z), fp) == sizeof(z));
        fclose(fp);

        fp = fopen(src_cd, "wb");
        assert(fp != NULL);
        assert(fwrite(z, 1U, 2048U, fp) == 2048U);
        fclose(fp);
    }

    /* 3. ui_wizard_create_new_machine() with prefs ROM pre-fill + .scm round-trip. */
    UiUserPrefs prefs;
    emu_prefs_init_defaults(&prefs);
    snprintf(prefs.default_rom_low, sizeof(prefs.default_rom_low), "/roms/115988.bin");
    snprintf(prefs.default_rom_hi, sizeof(prefs.default_rom_hi), "/roms/115989.bin");
    snprintf(prefs.default_kernel, sizeof(prefs.default_kernel), "/roms/kernel.ilod");

    UiWizardNewParams np;
    memset(&np, 0, sizeof(np));
    snprintf(np.name, sizeof(np.name), "Test Genera FT");
    snprintf(np.parent_dir, sizeof(np.parent_dir), "%s", root_dir);
    np.preset = UI_WIZ_PRESET_GENERA83_FT;
    np.create_fepfs_disk = false;
    snprintf(np.existing_disk_path, sizeof(np.existing_disk_path), "%s", src_disk);
    np.prefs = &prefs;

    char new_scm[512] = "";
    char err[256] = "";
    assert(ui_wizard_create_new_machine(&np, new_scm, sizeof(new_scm), err, sizeof(err)));
    assert(new_scm[0] != '\0');

    EmuMachineConfig loaded_new;
    emu_machine_config_init_defaults(&loaded_new);
    {
        EmuScriptHost shost;
        memset(&shost, 0, sizeof(shost));
        shost.cfg = &loaded_new;
        EmuScriptCtx *sc = emu_script_create(&shost, err, sizeof(err));
        assert(sc != NULL);
        assert(emu_script_eval_file(sc, new_scm, err, sizeof(err)));
        emu_script_destroy(sc);
    }
    assert(strcmp(loaded_new.name, "Test Genera FT") == 0);
    assert(loaded_new.ram_mw == 32U);
    assert(loaded_new.vme_framethrower);
    assert(strcmp(loaded_new.rom_path, "/roms/115988.bin") == 0);
    assert(strcmp(loaded_new.rom_hi_path, "/roms/115989.bin") == 0);
    assert(strcmp(loaded_new.kernel_path, "/roms/kernel.ilod") == 0);
    assert(loaded_new.scsi[0].kind == SCSI_DEV_DISK);
    assert(strcmp(loaded_new.scsi[0].path, src_disk) == 0);

    /* 4. ui_wizard_clone_machine() with COW .ovl, COPY, SHARE_RO, and SKIP policies. */
    EmuMachineConfig src_cfg = loaded_new;
    src_cfg.scsi[1].kind = SCSI_DEV_DISK;
    snprintf(src_cfg.scsi[1].path, sizeof(src_cfg.scsi[1].path), "%s", src_disk);
    src_cfg.scsi[2].kind = SCSI_DEV_DISK;
    snprintf(src_cfg.scsi[2].path, sizeof(src_cfg.scsi[2].path), "%s", src_disk);
    src_cfg.scsi[4].kind = SCSI_DEV_CDROM;
    snprintf(src_cfg.scsi[4].path, sizeof(src_cfg.scsi[4].path), "%s", src_cd);
    src_cfg.scsi[4].read_only = true;

    UiWizardCloneParams cp;
    memset(&cp, 0, sizeof(cp));
    snprintf(cp.name, sizeof(cp.name), "Test Genera Clone");
    snprintf(cp.parent_dir, sizeof(cp.parent_dir), "%s", root_dir);
    cp.disk_policy[0] = UI_WIZ_DISK_OVERLAY;
    cp.disk_policy[1] = UI_WIZ_DISK_COPY;
    cp.disk_policy[2] = UI_WIZ_DISK_SKIP;
    cp.disk_policy[4] = UI_WIZ_DISK_SHARE_RO;

    char clone_scm[512] = "";
    assert(ui_wizard_clone_machine(&src_cfg, &cp, clone_scm, sizeof(clone_scm), err, sizeof(err)));
    assert(clone_scm[0] != '\0');

    EmuMachineConfig loaded_clone;
    emu_machine_config_init_defaults(&loaded_clone);
    {
        EmuScriptHost shost;
        memset(&shost, 0, sizeof(shost));
        shost.cfg = &loaded_clone;
        EmuScriptCtx *sc = emu_script_create(&shost, err, sizeof(err));
        assert(sc != NULL);
        assert(emu_script_eval_file(sc, clone_scm, err, sizeof(err)));
        emu_script_destroy(sc);
    }
    assert(strcmp(loaded_clone.name, "Test Genera Clone") == 0);
    assert(loaded_clone.identity.main_serial != src_cfg.identity.main_serial);
    assert(loaded_clone.scsi[0].kind == SCSI_DEV_DISK);
    assert(loaded_clone.scsi[0].overlay_enabled);
    assert(!loaded_clone.scsi[0].read_only);
    assert(strstr(loaded_clone.scsi[0].overlay_path, ".ovl") != NULL);
    assert(loaded_clone.scsi[1].kind == SCSI_DEV_DISK);
    assert(!loaded_clone.scsi[1].overlay_enabled);
    assert(strcmp(loaded_clone.scsi[1].path, src_disk) != 0); /* copied into clone dir */
    assert(loaded_clone.scsi[2].kind == SCSI_DEV_NONE);      /* skipped */
    assert(loaded_clone.scsi[4].kind == SCSI_DEV_CDROM);
    assert(loaded_clone.scsi[4].read_only);
    assert(strcmp(loaded_clone.scsi[4].path, src_cd) == 0);  /* shared RO */

    /* Clean up all temporary wizard files and directories. */
    char new_slug[64], clone_slug[64], new_dir[512], clone_dir[512];
    ui_wizard_slugify(np.name, new_slug, sizeof(new_slug));
    ui_wizard_slugify(cp.name, clone_slug, sizeof(clone_slug));
    snprintf(new_dir, sizeof(new_dir), "%s/%s", root_dir, new_slug);
    snprintf(clone_dir, sizeof(clone_dir), "%s/%s", root_dir, clone_slug);
    if (loaded_clone.scsi[1].path[0] != '\0') {
        (void)emu_unlink_file(loaded_clone.scsi[1].path);
    }
    (void)emu_unlink_file(new_scm);
    (void)emu_unlink_file(clone_scm);
    test_rmdir(new_dir);
    test_rmdir(clone_dir);
    test_rmdir(root_dir);
    (void)emu_unlink_file(src_disk);
    (void)emu_unlink_file(src_cd);

    printf("PASS: test_ui_wizard_identity_create_and_clone\n");
}

int main(void) {
    /* Isolate user preferences to a temp path so the real ~/.config is NEVER touched. */
    char main_tmp_dir[256];
    assert(emu_temp_dir(main_tmp_dir, sizeof(main_tmp_dir)));
    char main_prefs_path[384];
    snprintf(main_prefs_path, sizeof(main_prefs_path), "%s/ivory_ui_wb_prefs_%u.scm",
             main_tmp_dir, (unsigned)emu_pid());
    (void)emu_unlink_file(main_prefs_path);

    /* Run headless QoL subsystem unit tests first. */
    test_ui_prefs_roundtrip_and_mru(main_tmp_dir);
    test_keymap_introspection_and_kbd_sheet();
    test_s7_define_soft_key();
    test_serial_host_tap_and_term();
    test_ui_wizard_identity_create_and_clone(main_tmp_dir);

    /* Re-pin IVORY_PREFS_PATH to the clean workbench temp prefs file. */
    test_set_env("IVORY_PREFS_PATH", main_prefs_path);
    (void)emu_unlink_file(main_prefs_path);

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
    host.get_ft_status = mock_get_ft_status;
    host.reconfigure_ft_video_in = mock_reconfigure_ft_video;
    host.reconfigure_ft_video_out = mock_reconfigure_ft_video;

    /* Bug B regression check: CLI --overscan and --no-status-bar override prefs.scm */
    {
        UiUserPrefs pf;
        emu_prefs_init_defaults(&pf);
        pf.overscan_trim = true;
        pf.status_bar = true;
        assert(emu_prefs_save(&pf, main_prefs_path));
        board->console.overscan_trim = false;
        board->console.status_bar_enabled = false;
        UiWorkbenchHost cli_host = host;
        cli_host.cli_has_overscan_trim = true;
        cli_host.cli_no_status_bar = true;
        UiWorkbench *tmp_wb = ui_workbench_create(&cli_host);
        assert(tmp_wb != NULL);
        assert(!board->console.overscan_trim);
        assert(!board->console.status_bar_enabled);
        ui_workbench_destroy(tmp_wb);
        board->console.overscan_trim = true;
        board->console.status_bar_enabled = true;
        (void)emu_unlink_file(main_prefs_path);
        printf("PASS: test_cli_overrides_prefs_bug_b\n");
    }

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
    const float setup_close_x = 878.0f;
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

    /* Target 0 row (y=264..289, shifted +31px by the 4-bus selector bar at y=175..201):
     * Kind button x=194, Mode button x=265, Path textbox x=420. */
    ui_click_at(&board->console, mem, 194.0f, 276.0f); /* Empty -> Disk */
    ui_click_at(&board->console, mem, 265.0f, 276.0f); /* RW -> RO */
    ui_click_at(&board->console, mem, 265.0f, 276.0f); /* RO -> Ovl */
    ui_click_at(&board->console, mem, 420.0f, 276.0f); /* Focus target 0 path textbox */
    push_text_input("genera-sys.dsk");
    sdl_console_poll_events(&board->console);
    sdl_console_present(&board->console, mem);

    /* Switch to IO0 ESDI bus tab (x=310, y=188) and attach ESDI drive 1 */
    ui_click_at(&board->console, mem, 310.0f, 188.0f);
    ui_click_at(&board->console, mem, 194.0f, 276.0f); /* Empty -> ESDI */
    ui_click_at(&board->console, mem, 420.0f, 276.0f); /* Focus ESDI drive 1 path textbox */
    push_text_input("esdi-sys.dsk");
    sdl_console_poll_events(&board->console);
    sdl_console_present(&board->console, mem);

    /* Switch to IO1 SCSI bus tab (x=470, y=188) and attach IO1 SCSI target 0 */
    ui_click_at(&board->console, mem, 470.0f, 188.0f);
    ui_click_at(&board->console, mem, 194.0f, 276.0f); /* Empty -> Disk */
    ui_click_at(&board->console, mem, 420.0f, 276.0f); /* Focus IO1 target 0 path textbox */
    push_text_input("io1-disk.dsk");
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
    assert(cfg.esdi[0].kind == SCSI_DEV_DISK);
    assert(strcmp(cfg.esdi[0].path, "esdi-sys.dsk") == 0);
    assert(cfg.io1_scsi[0].kind == SCSI_DEV_DISK);
    assert(strcmp(cfg.io1_scsi[0].path, "io1-disk.dsk") == 0);
    assert(cfg.io_boards >= 2U);

    FILE *cfp = fopen(active_cfg_path, "rb");
    assert(cfp != NULL);
    char saved_scm[4096];
    size_t nread = fread(saved_scm, 1U, sizeof(saved_scm) - 1U, cfp);
    fclose(cfp);
    saved_scm[nread] = '\0';
    assert(strstr(saved_scm, ":vme-univision #t") != NULL);
    assert(strstr(saved_scm, ":vme-ivpv     #t") != NULL);
    assert(strstr(saved_scm, "(0 :disk \"genera-sys.dsk\" :mode :overlay)") != NULL);
    assert(strstr(saved_scm, ":esdi-disks") != NULL);
    assert(strstr(saved_scm, "(1 \"esdi-sys.dsk\" :mode :rw)") != NULL);
    assert(strstr(saved_scm, ":io1-scsi") != NULL);
    assert(strstr(saved_scm, "(0 :disk \"io1-disk.dsk\" :mode :rw)") != NULL);
    assert(strstr(saved_scm, ":io-boards    2") != NULL);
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
    ui_click_at(&board->console, mem, 870.0f, 62.0f); /* Close Disk & Image Tools via X */
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.media_manager_open);
    ui_click_at(&board->console, mem, 115.0f, 14.0f); /* Reopen via Media dropdown */
    ui_click_at(&board->console, mem, 140.0f, 80.0f);
    sdl_console_present(&board->console, mem);
    ui_workbench_get_state_for_test(wb, &st);
    assert(st.media_manager_open);
    ui_click_at(&board->console, mem, 870.0f, 62.0f); /* Close again before capture guard test */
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

    /* 7. UI workbench bug report bundle helper works cleanly via fallback path. */
    char br_dir[384];
    snprintf(br_dir, sizeof(br_dir), "%s/ivory_ui_test_br_%u", tmp_dir, (unsigned)emu_pid());
    char br_err[256] = "";
    assert(ui_workbench_save_bug_report(wb, br_dir, br_err, sizeof(br_err)));
    char br_rep[440];
    snprintf(br_rep, sizeof(br_rep), "%s/report.txt", br_dir);
    FILE *rfp = fopen(br_rep, "rb");
    assert(rfp != NULL);
    fclose(rfp);
    (void)emu_unlink_file(br_rep);
    snprintf(br_rep, sizeof(br_rep), "%s/README.txt", br_dir); (void)emu_unlink_file(br_rep);
    snprintf(br_rep, sizeof(br_rep), "%s/config.scm", br_dir); (void)emu_unlink_file(br_rep);
    snprintf(br_rep, sizeof(br_rep), "%s/screen.ppm", br_dir); (void)emu_unlink_file(br_rep);
    snprintf(br_rep, sizeof(br_rep), "%s/nvram.bin", br_dir); (void)emu_unlink_file(br_rep);
    snprintf(br_rep, sizeof(br_rep), "%s/state.snap", br_dir); (void)emu_unlink_file(br_rep);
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
    assert(dbg.video_rec.width == 1024U && dbg.video_rec.height == 874U);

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
    assert(strncmp(y4m_hdr, "YUV4MPEG2 W1024 H874 F30:1 ", 27U) == 0);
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

    /* 8b. Open, render, close, and reopen all 4 new QoL floating windows + dropdowns
     *     under SDL_VIDEODRIVER=dummy without crashes or microui aborts. */
    /* Machine -> New Machine... (index 1, y=81) */
    ui_click_at(&board->console, mem, 40.0f, 14.0f);
    ui_workbench_get_state_for_test(wb, &st);
    assert(st.menubar_open);
    ui_click_at(&board->console, mem, 60.0f, 81.0f);
    sdl_console_present(&board->console, mem);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.menubar_open);
    assert(st.machine_wizard_open);
    /* Close Machine Wizard via X (170 + 720 - 14 = 876, 52 + 14 = 66) */
    ui_click_at(&board->console, mem, 876.0f, 66.0f);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.machine_wizard_open);

    /* Machine -> Clone Current Machine... (index 2, y=113) */
    ui_click_at(&board->console, mem, 40.0f, 14.0f);
    ui_click_at(&board->console, mem, 60.0f, 113.0f);
    sdl_console_present(&board->console, mem);
    ui_workbench_get_state_for_test(wb, &st);
    assert(st.machine_wizard_open);
    ui_click_at(&board->console, mem, 876.0f, 66.0f);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.machine_wizard_open);

    /* Machine -> Recent Machines... (index 4, y=177) opens TOP_MENU_RECENT dropdown cleanly. */
    ui_click_at(&board->console, mem, 40.0f, 14.0f);
    ui_click_at(&board->console, mem, 60.0f, 177.0f);
    sdl_console_present(&board->console, mem);
    ui_workbench_get_state_for_test(wb, &st);
    assert(st.menubar_open);
    /* Dismiss dropdown by clicking empty VRAM. */
    ui_click_at(&board->console, mem, 960.0f, 680.0f);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.menubar_open);

    /* Net & Serial -> Serial Console... (x=200, item 1 y=81) */
    ui_click_at(&board->console, mem, 200.0f, 14.0f);
    ui_workbench_get_state_for_test(wb, &st);
    assert(st.menubar_open);
    ui_click_at(&board->console, mem, 210.0f, 81.0f);
    sdl_console_present(&board->console, mem);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.menubar_open);
    assert(st.serial_term_open);
    /* Close Serial Console via X (120 + 700 - 14 = 806, 64 + 14 = 78) */
    ui_click_at(&board->console, mem, 806.0f, 78.0f);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.serial_term_open);

    /* View -> Scaling (index 8, y=305), B&W CRT (index 10, y=369), Release Hotkey (index 11, y=401) */
    Xl1200ScaleMode prev_scale = sdl_console_get_scale_mode(&board->console);
    ui_click_at(&board->console, mem, 435.0f, 14.0f);
    ui_click_at(&board->console, mem, 450.0f, 305.0f);
    assert(sdl_console_get_scale_mode(&board->console) ==
           (Xl1200ScaleMode)(((int)prev_scale + 1) % 3));

    assert(sdl_console_get_crt_mode(&board->console) == XL1200_CRT_OFF);
    ui_click_at(&board->console, mem, 435.0f, 14.0f);
    ui_click_at(&board->console, mem, 450.0f, 369.0f);
    assert(sdl_console_get_crt_mode(&board->console) == XL1200_CRT_SUBTLE);
    sdl_console_present(&board->console, mem);

    assert(sdl_console_get_release_hotkey(&board->console) == XL1200_RELEASE_RCTRL);
    ui_click_at(&board->console, mem, 435.0f, 14.0f);
    ui_click_at(&board->console, mem, 450.0f, 401.0f);
    assert(sdl_console_get_release_hotkey(&board->console) == XL1200_RELEASE_RALT);

    /* View -> Keyboard Reference & Soft-Keys... (index 12, y=433) */
    ui_click_at(&board->console, mem, 435.0f, 14.0f);
    ui_click_at(&board->console, mem, 450.0f, 433.0f);
    sdl_console_present(&board->console, mem);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.menubar_open);
    assert(st.kbd_sheet_open);
    /* Close Keyboard Sheet via X (36 + 920 - 14 = 942, 48 + 14 = 62) */
    ui_click_at(&board->console, mem, 942.0f, 62.0f);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.kbd_sheet_open);

    /* View -> FrameThrower & AVP... (index 13, y=465) */
    ui_click_at(&board->console, mem, 435.0f, 14.0f);
    ui_click_at(&board->console, mem, 450.0f, 465.0f);
    sdl_console_present(&board->console, mem);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.menubar_open);
    assert(st.ft_panel_open);
    /* Close FrameThrower & AVP via X (160 + 520 - 14 = 666, 60 + 14 = 74) */
    ui_click_at(&board->console, mem, 666.0f, 74.0f);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.ft_panel_open);
    printf("PASS: test_qol_floating_windows_and_view_controls\n");

    /* 9. Fullscreen auto-hides top menu bar. */
    bool fs_want_text = true;
    ov.render(ov.ctx, NULL, 1024, 874, true, &fs_want_text);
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
    (void)emu_unlink_file(main_prefs_path);

    printf("ALL UI WORKBENCH TESTS PASSED\n");
    return 0;
}
