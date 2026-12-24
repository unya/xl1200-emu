/*
 * SPDX-License-Identifier: MIT
 *
 * emu_script_internal.h — Internal declarations & cross-TU helpers
 */

#ifndef IVORY_EMU_SCRIPT_INTERNAL_H
#define IVORY_EMU_SCRIPT_INTERNAL_H

#include "emu_io.h"
#include "emu_os.h"
#include "ivory_audio.h"
#include "ivory_bug_report.h"
#include "ivory_core_api.h"
#include "ivory_disasm.h"
#include "ivory_drive_presets.h"
#include "ivory_fep_tools.h"
#include "ivory_framethrower.h"
#include "ivory_pv_host.h"
#include "ivory_script.h"
#include "ivory_video_in.h"
#include "ivory_serial_host.h"
#include "ivory_snapshot.h"
#include "ivory_sym_walk.h"

#include "s7.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define EMU_SCRIPT_MAX_ACTIONS 64U
#define EMU_SCRIPT_DEFAULT_SLICE UINT64_C(50000)
#define EMU_SCRIPT_DEFAULT_MAX_STEPS UINT64_C(50000000)

struct EmuScriptCtx {
    s7_scheme      *s7;
    EmuScriptHost  *host;
    char            base_dir[512];
    EmuScriptAction actions[EMU_SCRIPT_MAX_ACTIONS];
    size_t          num_actions;
    UiSoftKeyDef    soft_keys[EMU_SCRIPT_MAX_SOFT_KEYS];
    size_t          num_soft_keys;
    char            last_error[512];
    bool            has_error;
};



/* Cross-TU internal helpers */
bool ascii_ieq(const char *a, const char *b);
EmuScriptCtx *ctx_from_s7(s7_scheme *sc);
int64_t days_from_civil(int64_t y, uint32_t m, uint32_t d);
const IvoryCoreApi *host_api(const EmuScriptHost *h);
void host_lock(const EmuScriptHost *h);
void host_unlock(const EmuScriptHost *h);
bool kw_eq(s7_scheme *sc, s7_pointer obj, const char *name);
void safe_copy(char *dst, size_t cap, const char *src);
s7_pointer scm_emu_add_break_c(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_add_watch_c(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_audio_beep(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_audio_mute_set(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_audio_muted_p(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_audio_volume(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_audio_volume_set(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_bt_sym(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_cmd(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_cmd_raw(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_export_bug_report(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_disasm(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_fep_create(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_fep_info(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_halted_p(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_inspect(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_instr_count(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_is_async_p(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_mouse(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_nmi(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_nvram_save(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_overlay_commit(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_overlay_reset(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_pause(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_paused_p(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_pc(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_pma(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_power_reset(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_push_ascii(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_push_named_key(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_quit(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_quit_requested_p(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_record_task_err(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_reg(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_register_action_c(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_resume(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_rtc_shift_28y(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_disk_create_blank(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_drive_presets(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_tape_create(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_rtc_year(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_serial_read(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_serial_set(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_serial_write(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_set_ceiling(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_state(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_sync_step(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_trap_info(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_vma(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_warm_reset(s7_scheme *sc, s7_pointer args);
s7_pointer scm_emu_word(s7_scheme *sc, s7_pointer args);
const char *sym_or_kw_name(s7_scheme *sc, s7_pointer obj);

#endif /* IVORY_EMU_SCRIPT_INTERNAL_H */
