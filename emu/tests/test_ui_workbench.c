/*
 * SPDX-License-Identifier: MIT
 *
 * test_ui_workbench.c — SDL3 Dummy-Driver Tests for 4-Window microui Workbench
 *
 * Covers:
 *   1. Pure hardware capture sizes (1024x874 trim / 1152x908 full).
 *   2. Persistent user prefs round-trip & CLI override (Bug B).
 *   3. Symbolics keymap introspection, keyboard sheet & s7 (define-soft-key).
 *   4. Serial host passive tap & terminal window state.
 *   5. s7 Listener (ui_repl): paren balance, submit/history, Tab completion, caret edits.
 *   6. ui_clone_machine_config() preserves all 4 disk buses (Bug F).
 *   7. Semantic label-driven SDL3 dummy-driver integration tests for the 4 windows
 *      (Machine Setup, Serial Console, Keyboard Reference, s7 Listener), top menu bar,
 *      capture guard, View toggles, bug report bundle, and fullscreen hide.
 */

#include "emu_os.h"
#include "ivory_audio.h"
#include "ivory_framethrower.h"
#include "ivory_keymap.h"
#include "ivory_script.h"
#include "ivory_serial_host.h"
#include "ivory_shell.h"
#include "ivory_ui.h"
#include "ivory_ui_kbd.h"
#include "ivory_ui_repl.h"
#include "ivory_ui_serial_term.h"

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
    /* Two frames after mousemove: frame 1 updates hover_root, frame 2 updates hover id. */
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

static void ui_click_label(UiWorkbench *wb, Xl1200Console *con, const IvoryMem *mem,
                           const char *label) {
    int x = 0, y = 0, w = 0, h = 0;
    if (!ui_workbench_find_label_rect(wb, label, &x, &y, &w, &h)) {
        fprintf(stderr, "FAIL: ui_click_label could not find label '%s'\n", label);
        assert(0 && "label not found");
    }
    ui_click_at(con, mem, (float)x + (float)w * 0.5f, (float)y + (float)h * 0.5f);
}

static void ui_click_label_offset(UiWorkbench *wb, Xl1200Console *con, const IvoryMem *mem,
                                  const char *label, float dx, float dy) {
    int x = 0, y = 0, w = 0, h = 0;
    if (!ui_workbench_find_label_rect(wb, label, &x, &y, &w, &h)) {
        fprintf(stderr, "FAIL: ui_click_label_offset could not find label '%s'\n", label);
        assert(0 && "label not found");
    }
    ui_click_at(con, mem, (float)x + dx, (float)y + (float)h * 0.5f + dy);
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
 * Unit Tests for UI Subsystems                                               *
 * ========================================================================== */

static void test_ui_prefs_roundtrip_and_mru(const char *tmp_dir) {
    char prefs_path[384];
    snprintf(prefs_path, sizeof(prefs_path), "%s/ivory_ui_prefs_unit_%u.scm",
             tmp_dir, (unsigned)emu_pid());
    (void)emu_unlink_file(prefs_path);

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

    for (int i = 0; i < 12; i++) {
        char mpath[128], mname[64];
        snprintf(mpath, sizeof(mpath), "/machines/m%02d/m%02d.scm", i, i);
        snprintf(mname, sizeof(mname), "Machine %02d", i);
        emu_prefs_add_recent(&p, mpath, mname);
    }
    assert(p.recent_count == UI_PREFS_MAX_RECENT);
    assert(strcmp(p.recent[0].path, "/machines/m11/m11.scm") == 0);
    assert(strcmp(p.recent[UI_PREFS_MAX_RECENT - 1U].path, "/machines/m02/m02.scm") == 0);

    emu_prefs_add_recent(&p, "/machines/m05/m05.scm", "Machine 05 Updated");
    assert(p.recent_count == UI_PREFS_MAX_RECENT);
    assert(strcmp(p.recent[0].path, "/machines/m05/m05.scm") == 0);
    assert(strcmp(p.recent[0].name, "Machine 05 Updated") == 0);
    assert(strcmp(p.recent[1].path, "/machines/m11/m11.scm") == 0);
    for (size_t i = 1U; i < p.recent_count; i++) {
        assert(strcmp(p.recent[i].path, "/machines/m05/m05.scm") != 0);
    }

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
    for (uint8_t k = 0U; k < (uint8_t)SLB_KEY_COUNT; k++) {
        const char *nm = ivory_keymap_slb_name(k);
        assert(nm != NULL && nm[0] != '\0');
    }
    assert(strcmp(ivory_keymap_slb_name(SLB_LOCAL), "LOCAL") == 0);
    assert(strcmp(ivory_keymap_slb_name(SLB_SELECT), "SELECT") == 0);
    assert(strcmp(ivory_keymap_slb_name(SLB_ABORT), "ABORT") == 0);
    assert(strcmp(ivory_keymap_slb_name(SLB_RETURN), "RETURN") == 0);

    for (int pid = 0; pid < (int)IVORY_KEYMAP_COUNT; pid++) {
        char lbl[32] = "";
        assert(ivory_keymap_find_host_key((IvoryKeymapId)pid, SLB_A, lbl, sizeof(lbl)));
        assert(lbl[0] != '\0');
        assert(ivory_keymap_find_host_key((IvoryKeymapId)pid, SLB_SPACE, lbl, sizeof(lbl)));
        assert(lbl[0] != '\0');
        assert(ivory_keymap_find_host_key((IvoryKeymapId)pid, SLB_RETURN, lbl, sizeof(lbl)));
        assert(lbl[0] != '\0');
    }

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

    const char *msg_none = "FEP> \x1b[32mOK\x1b[0m\r\n";
    for (const char *p = msg_none; *p; p++) {
        cb.on_tx_byte(cb.ctx, 1U, (uint8_t)*p);
    }
    serial_host_poll(&sh);
    assert(ui_serial_term_raw_len(&term, 1U) == strlen(msg_none));
    char text[512] = "";
    assert(ui_serial_term_copy_text(&term, 1U, text, sizeof(text)) > 0U);
    assert(strstr(text, "FEP> OK") != NULL);
    assert(strstr(text, "\x1b[") == NULL);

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

    ui_serial_term_clear(&term, 1U);
    assert(ui_serial_term_raw_len(&term, 1U) == 0U);
    assert(ui_serial_term_copy_text(&term, 1U, text, sizeof(text)) == 0U);

    serial_host_set_tap(&sh, NULL, NULL);
    ui_serial_term_destroy(&term);
    serial_host_destroy(&sh);
    printf("PASS: test_serial_host_tap_and_term\n");
}

static bool repl_test_eval(void *ctx, const char *expr,
                           char *out_buf, size_t out_cap,
                           char *err_buf, size_t err_cap) {
    return emu_script_eval_string((EmuScriptCtx *)ctx, expr, NULL,
                                  out_buf, out_cap, err_buf, err_cap);
}

static bool repl_test_complete(void *ctx, const char *prefix,
                               char *out_list, size_t out_cap) {
    char expr[256];
    snprintf(expr, sizeof(expr), "(emu/complete \"%s\")", prefix ? prefix : "");
    char err[256] = "";
    return emu_script_eval_string((EmuScriptCtx *)ctx, expr, NULL,
                                  out_list, out_cap, err, sizeof(err));
}

static void test_ui_repl_listener_unit(void) {
    EmuMachineConfig cfg;
    emu_machine_config_init_defaults(&cfg);
    EmuScriptHost shost;
    memset(&shost, 0, sizeof(shost));
    shost.cfg = &cfg;
    char err[256] = "";
    EmuScriptCtx *sc = emu_script_create(&shost, err, sizeof(err));
    assert(sc != NULL);

    UiReplHost rhost;
    memset(&rhost, 0, sizeof(rhost));
    rhost.ctx = sc;
    rhost.eval_expr = repl_test_eval;
    rhost.complete_prefix = repl_test_complete;

    UiReplState st;
    ui_repl_init(&st);

    /* 1. Paren balance ignores strings and comments. */
    assert(ui_repl_paren_balance("(+ 1 2)") == 0);
    assert(ui_repl_paren_balance("((+ 1 2)") == 1);
    assert(ui_repl_paren_balance("(+ 1 2))") == -1);
    assert(ui_repl_paren_balance("(display \"(\") ; )") == 0);

    /* 2. Eval & history stepping. */
    ui_repl_set_input(&st, "(+ 20 22)");
    assert(ui_repl_submit(&st, &rhost));
    assert(strstr(st.transcript, "42") != NULL);
    assert(st.input[0] == '\0' && st.caret == 0U);
    assert(st.hist_count == 1U);

    ui_repl_set_input(&st, "(* 3 7)");
    assert(ui_repl_submit(&st, &rhost));
    assert(strstr(st.transcript, "21") != NULL);
    assert(st.hist_count == 2U);

    ui_repl_history_step(&st, -1);
    assert(strcmp(st.input, "(* 3 7)") == 0);
    ui_repl_history_step(&st, -1);
    assert(strcmp(st.input, "(+ 20 22)") == 0);
    ui_repl_history_step(&st, +1);
    assert(strcmp(st.input, "(* 3 7)") == 0);
    ui_repl_history_step(&st, +1);
    assert(st.input[0] == '\0');

    /* 3. Tab completion via live (emu/complete prefix). */
    ui_repl_set_input(&st, "(emu/st");
    assert(ui_repl_tab_complete(&st, &rhost));
    assert(strncmp(st.input, "(emu/state", 10U) == 0);

    /* 4. Caret editing. */
    ui_repl_set_input(&st, "ac");
    ui_repl_caret_home(&st);
    assert(st.caret == 0U);
    ui_repl_caret_move(&st, 1);
    assert(st.caret == 1U);
    ui_repl_insert_text(&st, "b");
    assert(strcmp(st.input, "abc") == 0 && st.caret == 2U);
    ui_repl_backspace(&st);
    assert(strcmp(st.input, "ac") == 0 && st.caret == 1U);
    ui_repl_delete(&st);
    assert(strcmp(st.input, "a") == 0 && st.caret == 1U);
    ui_repl_caret_end(&st);
    assert(st.caret == 1U);

    emu_script_destroy(sc);
    printf("PASS: test_ui_repl_listener_unit\n");
}

static void test_ui_clone_machine_config_bug_f(void) {
    EmuMachineConfig src;
    emu_machine_config_init_defaults(&src);
    snprintf(src.name, sizeof(src.name), "Orig");
    snprintf(src.nvram_path, sizeof(src.nvram_path), "/tmp/m.nvram");
    src.identity.main_serial = 1234U;
    src.identity.io0_serial = 5678U;
    src.identity.io0_mfg_rev = 3U;
    src.identity.io0_func_rev = 4U;
    src.identity.io0_minor_rev = 5U;
    src.identity.mac_addr[0] = 0x08U;
    src.identity.mac_addr[1] = 0x00U;
    src.identity.mac_addr[2] = 0x05U;
    src.identity.mac_addr[3] = 0x11U;
    src.identity.mac_addr[4] = 0x22U;
    src.identity.mac_addr[5] = 0x33U;
    src.io_boards = 2U;

    src.scsi[0].kind = SCSI_DEV_DISK;
    snprintf(src.scsi[0].path, sizeof(src.scsi[0].path), "io0-scsi0.dsk");
    src.scsi[0].overlay_enabled = true;
    src.esdi[0].kind = SCSI_DEV_DISK;
    snprintf(src.esdi[0].path, sizeof(src.esdi[0].path), "io0-esdi1.dsk");
    src.io1_scsi[0].kind = SCSI_DEV_DISK;
    snprintf(src.io1_scsi[0].path, sizeof(src.io1_scsi[0].path), "io1-scsi0.dsk");
    src.io1_esdi[0].kind = SCSI_DEV_DISK;
    snprintf(src.io1_esdi[0].path, sizeof(src.io1_esdi[0].path), "io1-esdi1.dsk");

    EmuMachineConfig dst;
    memset(&dst, 0, sizeof(dst));
    assert(ui_clone_machine_config(&src, "Cloned", NULL, &dst));
    assert(strcmp(dst.name, "Cloned") == 0);
    assert(strcmp(dst.nvram_path, "/tmp/m-copy.nvram") == 0);
    assert(dst.identity.main_serial != src.identity.main_serial);
    assert(dst.identity.io0_serial != src.identity.io0_serial);
    assert(dst.identity.io0_mfg_rev == 3U);
    assert(dst.identity.io0_func_rev == 4U);
    assert(dst.identity.io0_minor_rev == 5U);
    assert(dst.identity.mac_addr[0] == 0x08U &&
           dst.identity.mac_addr[1] == 0x00U &&
           dst.identity.mac_addr[2] == 0x05U);
    assert(memcmp(dst.identity.mac_addr, src.identity.mac_addr, 6U) != 0);
    assert(dst.io_boards == 2U);
    assert(dst.scsi[0].kind == SCSI_DEV_DISK &&
           strcmp(dst.scsi[0].path, "io0-scsi0.dsk") == 0 &&
           dst.scsi[0].overlay_enabled);
    assert(dst.esdi[0].kind == SCSI_DEV_DISK &&
           strcmp(dst.esdi[0].path, "io0-esdi1.dsk") == 0);
    assert(dst.io1_scsi[0].kind == SCSI_DEV_DISK &&
           strcmp(dst.io1_scsi[0].path, "io1-scsi0.dsk") == 0);
    assert(dst.io1_esdi[0].kind == SCSI_DEV_DISK &&
           strcmp(dst.io1_esdi[0].path, "io1-esdi1.dsk") == 0);
    printf("PASS: test_ui_clone_machine_config_bug_f\n");
}

int main(void) {
    char main_tmp_dir[256];
    assert(emu_temp_dir(main_tmp_dir, sizeof(main_tmp_dir)));
    char main_prefs_path[384];
    snprintf(main_prefs_path, sizeof(main_prefs_path), "%s/ivory_ui_wb_prefs_%u.scm",
             main_tmp_dir, (unsigned)emu_pid());
    (void)emu_unlink_file(main_prefs_path);

    test_ui_prefs_roundtrip_and_mru(main_tmp_dir);
    test_keymap_introspection_and_kbd_sheet();
    test_s7_define_soft_key();
    test_serial_host_tap_and_term();
    test_ui_repl_listener_unit();
    test_ui_clone_machine_config_bug_f();

    test_set_env("IVORY_PREFS_PATH", main_prefs_path);
    (void)emu_unlink_file(main_prefs_path);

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

    test_pure_capture_sizes(board, mem);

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

    EmuScriptHost shost;
    memset(&shost, 0, sizeof(shost));
    shost.cfg = &cfg;
    char sc_err[256] = "";
    EmuScriptCtx *sc = emu_script_create(&shost, sc_err, sizeof(sc_err));
    assert(sc != NULL);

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
    host.script_ctx = &sc;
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

    /* 1. Zero-arg Machine Setup auto-open + unconfigured capture block + 28px non-overlap. */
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

    /* 2. TextInput focus gate: click into Machine Name textbox to right of label. */
    ui_click_label_offset(wb, &board->console, mem, "Machine Name:", 220.0f, 0.0f);
    ui_workbench_get_state_for_test(wb, &st);
    assert(st.want_text_input);
    assert(!board->console.mouse_captured);

    /* Click in empty VRAM outside Machine Setup -> unfocuses textbox. */
    ui_click_at(&board->console, mem, 960.0f, 680.0f);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.want_text_input);
    assert(!board->console.mouse_captured);
    printf("PASS: test_text_input_focus_gate\n");

    /* Close Machine Setup via X button on title bar (def_rect: x=52, y=42, w=840). */
    const float setup_close_x = 878.0f;
    const float setup_close_y = 56.0f;
    ui_click_at(&board->console, mem, setup_close_x, setup_close_y);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.machine_setup_open);
    unconfigured = false;

    /* 3. Powered-off state blocks mouse capture; clicking Power On invokes cold_boot_from_cfg. */
    sdl_console_present(&board->console, mem);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.allow_mouse_capture);
    ui_click_label(wb, &board->console, mem, "Power On");
    ui_workbench_get_state_for_test(wb, &st);
    assert(power_ctx.cold_boot_calls == 1);
    assert(dbg.powered_off);
    assert(st.machine_setup_open);

    power_ctx.succeed = true;
    ui_click_label(wb, &board->console, mem, "Power On");
    assert(power_ctx.cold_boot_calls == 2);
    assert(!dbg.powered_off && !dbg.paused);
    ui_click_at(&board->console, mem, setup_close_x, setup_close_y);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.machine_setup_open);
    printf("PASS: test_powered_off_power_on_flow\n");

    /* 4. Menu -> Machine Setup... cleanly reopens after closing via X. */
    ui_click_label(wb, &board->console, mem, "Machine");
    ui_workbench_get_state_for_test(wb, &st);
    assert(st.menubar_open);
    ui_click_label(wb, &board->console, mem, "Machine Setup...");
    sdl_console_present(&board->console, mem);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.menubar_open);
    assert(st.machine_setup_open);
    printf("PASS: test_menu_reopen_machine_setup_after_close\n");

    /* 5. Configure VMEbus toggles + 4-bus disks + Save .scm round-trip (semantic clicks). */
    /* Power On failure earlier opened tab 1 directly, so it may already be "[Firmware & Memory]". */
    if (!ui_workbench_find_label_rect(wb, "[Firmware & Memory]", NULL, NULL, NULL, NULL)) {
        ui_click_label(wb, &board->console, mem, "Firmware & Memory");
    }
    ui_click_label(wb, &board->console, mem, "Univision UDC-3400 Color (0x90000000)");
    ui_click_label(wb, &board->console, mem, "IVPV Paravirtual (VME 0xFE000000)");
    ui_click_label(wb, &board->console, mem, "Disks & Storage");

    ui_click_label_offset(wb, &board->console, mem, "ID 0 (F7)", 120.0f, 0.0f); /* Empty -> Disk */
    ui_click_label_offset(wb, &board->console, mem, "ID 0 (F7)", 190.0f, 0.0f); /* RW -> RO */
    ui_click_label_offset(wb, &board->console, mem, "ID 0 (F7)", 190.0f, 0.0f); /* RO -> Ovl */
    ui_click_label_offset(wb, &board->console, mem, "ID 0 (F7)", 320.0f, 0.0f); /* path box */
    push_text_input("genera-sys.dsk");
    sdl_console_poll_events(&board->console);
    sdl_console_present(&board->console, mem);

    ui_click_label(wb, &board->console, mem, "IO0 ESDI (0)");
    ui_click_label_offset(wb, &board->console, mem, "ID 1 (F0)", 120.0f, 0.0f); /* Empty -> ESDI */
    ui_click_label_offset(wb, &board->console, mem, "ID 1 (F0)", 320.0f, 0.0f);
    push_text_input("esdi-sys.dsk");
    sdl_console_poll_events(&board->console);
    sdl_console_present(&board->console, mem);

    ui_click_label(wb, &board->console, mem, "+ Enable IO1 (SCSI/ESDI)");
    ui_click_label_offset(wb, &board->console, mem, "ID 0 (F23)", 120.0f, 0.0f); /* Empty -> Disk */
    ui_click_label_offset(wb, &board->console, mem, "ID 0 (F23)", 320.0f, 0.0f);
    push_text_input("io1-disk.dsk");
    sdl_console_poll_events(&board->console);
    sdl_console_present(&board->console, mem);

    /* Verify built-in Create Disk / Tape section and hardware-ID presets */
    assert(ui_workbench_find_label_rect(wb, "Create FEPFS Disk...", NULL, NULL, NULL, NULL));
    assert(ui_workbench_find_label_rect(wb, "Create Blank Disk...", NULL, NULL, NULL, NULL));
    assert(ui_workbench_find_label_rect(wb, "Create Blank Tape...", NULL, NULL, NULL, NULL));
    ui_click_label(wb, &board->console, mem, "XT-8760E 687M");
    assert(ui_workbench_find_label_rect(wb, "[XT-8760E 687M]", NULL, NULL, NULL, NULL));
    assert(ui_workbench_find_label_rect(wb, "Preset [ESDI]: MAXTOR XT-8760E -- 1632c x 15h x 23s (687 MiB)",
                                        NULL, NULL, NULL, NULL));
    ui_click_label(wb, &board->console, mem, "Maxtor 4000S");
    assert(ui_workbench_find_label_rect(wb, "[Maxtor 4000S]", NULL, NULL, NULL, NULL));
    assert(ui_workbench_find_label_rect(wb, "Preset [SCSI]: MAXTOR   PANTHER P0-12S   (Rev 1.00) -- 1202 MiB",
                                        NULL, NULL, NULL, NULL));
    printf("PASS: test_create_disk_tape_presets_ui\n");

    snprintf(active_cfg_path, sizeof(active_cfg_path),
             "%s/ivory_ui_test_cfg_%u.scm", main_tmp_dir, (unsigned)emu_pid());
    ui_click_label(wb, &board->console, mem, "Save");
    assert(cfg.vme_univision);
    assert(cfg.vme_ivpv);
    assert(cfg.scsi[0].kind == SCSI_DEV_DISK);
    assert(strcmp(cfg.scsi[0].path, "genera-sys.dsk") == 0);
    assert(cfg.scsi[0].overlay_enabled);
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

    ui_click_at(&board->console, mem, setup_close_x, setup_close_y);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.machine_setup_open);
    printf("PASS: test_machine_setup_vme_and_4bus_disks\n");

    /* 6. Dropdown click-through guard & Right-Ctrl release. */
    ui_click_label(wb, &board->console, mem, "Machine");
    ui_workbench_get_state_for_test(wb, &st);
    assert(st.menubar_open);
    assert(!st.allow_mouse_capture);

    ui_click_at(&board->console, mem, 960.0f, 680.0f);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.menubar_open);
    assert(!board->console.mouse_captured);

    assert(st.allow_mouse_capture);
    push_mouse_click(960.0f, 680.0f, true);
    sdl_console_poll_events(&board->console);
    push_mouse_click(960.0f, 680.0f, false);
    sdl_console_poll_events(&board->console);
    assert(board->console.mouse_captured);

    push_key(SDL_SCANCODE_RCTRL, true);
    push_key(SDL_SCANCODE_RCTRL, false);
    sdl_console_poll_events(&board->console);
    assert(!board->console.mouse_captured);
    printf("PASS: test_mouse_capture_guard_and_rctrl_release\n");

    /* 7. Directory-based bug report bundle. */
    char br_dir[384];
    snprintf(br_dir, sizeof(br_dir), "%s/ivory_ui_test_br_%u", main_tmp_dir, (unsigned)emu_pid());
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
    test_rmdir(br_dir);
    printf("PASS: test_ui_workbench_save_bug_report\n");

    /* 8. View dropdown toggles: Color Monitor & Mute Console Audio. */
    bool saved_uni = cfg.vme_univision;
    cfg.vme_univision = false;
    cfg.vme_framethrower = true;
    sdl_console_set_color_enabled(&board->console, true);
    assert(sdl_console_is_color_visible(&board->console));
    ui_click_label(wb, &board->console, mem, "View");
    ui_workbench_get_state_for_test(wb, &st);
    assert(st.menubar_open);
    ui_click_label(wb, &board->console, mem, "* Show Color Monitor");
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.menubar_open);
    assert(!sdl_console_is_color_visible(&board->console));

    ui_click_label(wb, &board->console, mem, "View");
    ui_click_label(wb, &board->console, mem, "  Show Color Monitor");
    assert(sdl_console_is_color_visible(&board->console));

    /* 8b. Tabbed display mode: dock via View menu, switch tabs, pop out via tab bar & Dock/Pop Out All. */
    assert(!sdl_console_has_tabbed_displays(&board->console));
    assert(!sdl_console_is_color_head_tabbed(&board->console, 0U));
    assert(sdl_console_get_active_tab(&board->console) == -1);
    sdl_console_present(&board->console, mem);
    assert(sdl_console_get_vram_rect(&board->console, &vx, &vy, &vw, &vh));
    assert(vy >= (float)XL1200_TOP_MENUBAR_HEIGHT &&
           vy < (float)(XL1200_TOP_MENUBAR_HEIGHT + XL1200_TABBAR_HEIGHT));

    /* Supply a dummy color frame so tab_tex creation + blitting is exercised too. */
    static uint32_t dummy_color_fb[64 * 64];
    for (size_t i = 0U; i < 64U * 64U; i++) {
        dummy_color_fb[i] = UINT32_C(0xFF224488);
    }
    sdl_console_present_color_head(&board->console, 0U, dummy_color_fb, 64U, 64U, true, "FrameThrower");

    ui_click_label(wb, &board->console, mem, "View");
    ui_click_label(wb, &board->console, mem, "  Dock Color as Tab");
    sdl_console_present(&board->console, mem);
    assert(sdl_console_is_color_head_tabbed(&board->console, 0U));
    assert(sdl_console_has_tabbed_displays(&board->console));
    assert(sdl_console_get_active_tab(&board->console) == 0);
    assert(sdl_console_get_vram_rect(&board->console, &vx, &vy, &vw, &vh));
    assert(vy >= (float)(XL1200_TOP_MENUBAR_HEIGHT + XL1200_TABBAR_HEIGHT));
    assert(ui_workbench_find_label_rect(wb, "B&W Console", NULL, NULL, NULL, NULL));
    assert(ui_workbench_find_label_rect(wb, "FrameThrower", NULL, NULL, NULL, NULL));
    assert(ui_workbench_find_label_rect(wb, "Pop Out", NULL, NULL, NULL, NULL));

    /* Switch to B&W Console tab -> active_tab == -1 and Pop Out button hidden. */
    ui_click_label(wb, &board->console, mem, "B&W Console");
    sdl_console_present(&board->console, mem);
    assert(sdl_console_get_active_tab(&board->console) == -1);
    assert(!ui_workbench_find_label_rect(wb, "Pop Out", NULL, NULL, NULL, NULL));

    /* Switch back to FrameThrower tab -> Pop Out button returns; click Pop Out to undock. */
    ui_click_label(wb, &board->console, mem, "FrameThrower");
    sdl_console_present(&board->console, mem);
    assert(sdl_console_get_active_tab(&board->console) == 0);
    assert(ui_workbench_find_label_rect(wb, "Pop Out", NULL, NULL, NULL, NULL));

    ui_click_label(wb, &board->console, mem, "Pop Out");
    sdl_console_present(&board->console, mem);
    assert(!sdl_console_is_color_head_tabbed(&board->console, 0U));
    assert(!sdl_console_has_tabbed_displays(&board->console));
    assert(sdl_console_get_active_tab(&board->console) == -1);
    assert(sdl_console_get_vram_rect(&board->console, &vx, &vy, &vw, &vh));
    assert(vy >= (float)XL1200_TOP_MENUBAR_HEIGHT &&
           vy < (float)(XL1200_TOP_MENUBAR_HEIGHT + XL1200_TABBAR_HEIGHT));

    /* Dock All Displays as Tabs -> Pop Out All Tabs via View menu. */
    ui_click_label(wb, &board->console, mem, "View");
    ui_click_label(wb, &board->console, mem, "Dock All Displays as Tabs");
    sdl_console_present(&board->console, mem);
    assert(sdl_console_has_tabbed_displays(&board->console));
    assert(sdl_console_is_color_head_tabbed(&board->console, 0U));
    ui_click_label(wb, &board->console, mem, "View");
    ui_click_label(wb, &board->console, mem, "Pop Out All Tabs");
    sdl_console_present(&board->console, mem);
    assert(!sdl_console_has_tabbed_displays(&board->console));
    assert(!sdl_console_is_color_head_tabbed(&board->console, 0U));
    printf("PASS: test_view_tabbed_display_dock_switch_and_popout\n");

    sdl_console_set_color_enabled(&board->console, false);
    cfg.vme_framethrower = false;
    cfg.vme_univision = saved_uni;
    printf("PASS: test_view_color_display_toggle_and_dropdown_height\n");

    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.audio_muted && !sdl_audio_is_muted(audio));
    assert(st.audio_volume == XL1200_AUDIO_DEFAULT_VOLUME);

    ui_click_label(wb, &board->console, mem, "View");
    ui_click_label(wb, &board->console, mem, "  Mute Console Audio");
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.menubar_open);
    assert(st.audio_muted && sdl_audio_is_muted(audio));

    ui_click_label(wb, &board->console, mem, "View");
    ui_click_label(wb, &board->console, mem, "* Mute Console Audio");
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.audio_muted && !sdl_audio_is_muted(audio));
    printf("PASS: test_view_mute_console_audio_toggle\n");

    /* 9. Exercise remaining 3 windows (Serial Console, Keyboard Reference, s7 Listener),
     *    Actions -> Reload Action Scripts, Machine -> Recent Machines..., and View cyclers. */
    ui_click_label(wb, &board->console, mem, "Machine");
    ui_click_label(wb, &board->console, mem, "Recent Machines...");
    sdl_console_present(&board->console, mem);
    ui_workbench_get_state_for_test(wb, &st);
    assert(st.menubar_open);
    ui_click_at(&board->console, mem, 960.0f, 680.0f);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.menubar_open);

    ui_click_label(wb, &board->console, mem, "Actions");
    ui_click_label(wb, &board->console, mem, "Reload Action Scripts");
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.menubar_open);

    Xl1200ScaleMode prev_scale = sdl_console_get_scale_mode(&board->console);
    ui_click_label(wb, &board->console, mem, "View");
    ui_click_label(wb, &board->console, mem, "Scaling: Nearest");
    assert(sdl_console_get_scale_mode(&board->console) ==
           (Xl1200ScaleMode)(((int)prev_scale + 1) % 3));

    assert(sdl_console_get_crt_mode(&board->console) == XL1200_CRT_OFF);
    ui_click_label(wb, &board->console, mem, "View");
    ui_click_label(wb, &board->console, mem, "B&W CRT: Off");
    assert(sdl_console_get_crt_mode(&board->console) == XL1200_CRT_SUBTLE);

    assert(sdl_console_get_release_hotkey(&board->console) == XL1200_RELEASE_RCTRL);
    ui_click_label(wb, &board->console, mem, "View");
    ui_click_label(wb, &board->console, mem, "Release Hotkey: Right-Ctrl");
    assert(sdl_console_get_release_hotkey(&board->console) == XL1200_RELEASE_RALT);

    /* Serial Console (def_rect: x=120, y=64, w=700 -> X at 806, 78) */
    ui_click_label(wb, &board->console, mem, "View");
    ui_click_label(wb, &board->console, mem, "Serial Console...");
    sdl_console_present(&board->console, mem);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.menubar_open && st.serial_term_open);
    ui_click_at(&board->console, mem, 806.0f, 78.0f);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.serial_term_open);

    /* Keyboard Reference (def_rect: x=36, y=48, w=920 -> X at 942, 62) */
    ui_click_label(wb, &board->console, mem, "View");
    ui_click_label(wb, &board->console, mem, "Keyboard Reference...");
    sdl_console_present(&board->console, mem);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.menubar_open && st.kbd_sheet_open);
    ui_click_at(&board->console, mem, 942.0f, 62.0f);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.kbd_sheet_open);

    /* s7 Listener (def_rect: x=180, y=72, w=640 -> X at 806, 86) */
    ui_click_label(wb, &board->console, mem, "View");
    ui_click_label(wb, &board->console, mem, "s7 Listener...");
    sdl_console_present(&board->console, mem);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.menubar_open && st.repl_open);
    ui_click_label(wb, &board->console, mem, "(emu/help)");
    ui_click_at(&board->console, mem, 806.0f, 86.0f);
    ui_workbench_get_state_for_test(wb, &st);
    assert(!st.repl_open);
    printf("PASS: test_4_window_ui_and_actions_menu\n");

    /* 10. Fullscreen auto-hides top menu bar. */
    bool fs_want_text = true;
    ov.render(ov.ctx, NULL, 1024, 874, true, &fs_want_text);
    ui_workbench_get_state_for_test(wb, &st);
    assert(st.last_is_fullscreen);
    assert(!st.menubar_open);
    assert(!fs_want_text);
    printf("PASS: test_fullscreen_hides_top_menubar\n");

    sdl_console_set_overlay(&board->console, NULL);
    ui_workbench_destroy(wb);
    emu_script_destroy(sc);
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
