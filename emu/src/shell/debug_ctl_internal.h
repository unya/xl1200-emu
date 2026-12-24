/*
 * SPDX-License-Identifier: MIT
 *
 * debug_ctl_internal.h — Internal declarations & cross-TU helpers
 */

#ifndef IVORY_DEBUG_CTL_INTERNAL_H
#define IVORY_DEBUG_CTL_INTERNAL_H

#include "emu_os.h"
#include "emu_io.h"
#include "emu_ipc.h"
#include "ivory_audio.h"
#include "ivory_bug_report.h"
#include "ivory_core_api.h"
#include "ivory_disasm.h"
#include "ivory_shell.h"
#include "ivory_fep_tools.h"
#include "ivory_framethrower.h"
#include "ivory_keymap.h"
#include "ivory_pv_host.h"
#include "ivory_serial_host.h"
#include "ivory_snapshot.h"
#include "ivory_sym_walk.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEBUG_CTL_SLICE_STEPS        UINT64_C(50000)
#define DEBUG_CTL_RT_SLICE_STEPS     UINT64_C(50000)
#define DEBUG_CTL_RT_MAX_POLL_US     UINT64_C(20000)
#define DEBUG_CTL_RT_NON_EMU_CAP_US  UINT64_C(2500)
#define DEBUG_CTL_SDL_PRESENT_NS     UINT64_C(16667000)
#define DEBUG_CTL_KEY_EDGE_STEPS     UINT64_C(50000)
#define DEBUG_CTL_SAMPLE_TABLE    1024U
#define DEBUG_CTL_SAMPLE_MAX      UINT64_C(500000)
#define FNV1A_64_OFFSET           UINT64_C(0xCBF29CE484222325)
#define FNV1A_64_PRIME            UINT64_C(0x00000100000001B3)



typedef struct DebugCtlLastRpcReply {
    bool     valid;
    uint32_t call_id;
    uint32_t status;
    uint32_t payload_len;
    char     summary[512];
} DebugCtlLastRpcReply;


extern DebugCtlLastRpcReply g_last_rpc_reply;

/* Cross-TU internal helpers */
void debug_ctl_on_rpc_reply(void *user_ctx, uint32_t call_id, uint32_t status, const uint8_t *payload, uint32_t payload_len);
bool find_vme_color_display(const IvoryCoreApi *api, const VmeBus *vme, uint32_t *out_slot, VmeDisplayInfo *out_info);
void format_mem_banks_compact(const IvoryMem *mem, char *out, size_t cap);
void format_mw_compact(uint64_t words, char *out, size_t cap);
bool handle_cmd_audio(const DebugCtlSink *sink, DebugCtlServer *srv, const MerlinBoard *board, const char *rest);
bool handle_cmd_bt(const DebugCtlSink *sink, const IvoryCoreApi *api, const IvoryCpu *cpu, const char *rest);
bool handle_cmd_bt_sym(const DebugCtlSink *sink, const IvoryCoreApi *api, const IvoryCpu *cpu, const char *rest);
bool handle_cmd_ckpt(const DebugCtlSink *sink, DebugCtlServer *srv, IvoryCpu *cpu, MerlinBoard *board, IvoryMem *mem, const char *rest);
bool handle_cmd_color_dump(const DebugCtlSink *sink, const IvoryCoreApi *api, const MerlinBoard *board, const char *rest);
bool handle_cmd_disasm(const DebugCtlSink *sink, const IvoryCoreApi *api, const IvoryCpu *cpu, const char *rest);
bool handle_cmd_disk(const DebugCtlSink *sink, const char *rest);
bool handle_cmd_ft(const DebugCtlSink *sink, DebugCtlServer *srv, MerlinBoard *board, const char *rest);
bool handle_cmd_hw(const DebugCtlSink *sink, const DebugCtlServer *srv, const IvoryCoreApi *api, const IvoryCpu *cpu, const MerlinBoard *board, const IvoryMem *mem);
bool handle_cmd_inspect(const DebugCtlSink *sink, const IvoryCoreApi *api, const IvoryCpu *cpu, const char *rest);
bool handle_cmd_keymap(const DebugCtlSink *sink, MerlinBoard *board, const char *rest);
bool handle_cmd_mem(const DebugCtlSink *sink, const IvoryCoreApi *api, const IvoryCpu *cpu, const char *rest);
bool handle_cmd_pma(const DebugCtlSink *sink, const IvoryCoreApi *api, const IvoryMem *mem, const char *rest);
bool handle_cmd_pv_status(const DebugCtlSink *sink, const DebugCtlServer *srv, const IvoryCoreApi *api, const MerlinBoard *board);
bool handle_cmd_regs(const DebugCtlSink *sink, const IvoryCpu *cpu);
bool handle_cmd_sample(const DebugCtlSink *sink, DebugCtlServer *srv, IvoryCpu *cpu, MerlinBoard *board, IvoryMem *mem, bool sdl_opened, const char *rest);
bool handle_cmd_sample_sym(const DebugCtlSink *sink, DebugCtlServer *srv, IvoryCpu *cpu, MerlinBoard *board, IvoryMem *mem, bool sdl_opened, const char *rest);
bool handle_cmd_scsi(const DebugCtlSink *sink, DebugCtlServer *srv, MerlinBoard *board, const char *rest);
bool handle_cmd_serial(const DebugCtlSink *sink, DebugCtlServer *srv, const char *rest);
bool handle_cmd_trap_info(const DebugCtlSink *sink, const IvoryCoreApi *api, const IvoryCpu *cpu);
bool handle_cmd_vme_list(const DebugCtlSink *sink, const IvoryCoreApi *api, const MerlinBoard *board);
bool handle_cmd_watch(const DebugCtlSink *sink, const IvoryCoreApi *api, IvoryMem *mem, const char *rest);
bool parse_hex_vma(const char *s, uint32_t *out);
bool parse_u64_base(const char *s, int base, uint64_t *out);
const char *pc_phase_str(IvoryWord pc);
size_t pv_rpc_append_wire_str(uint8_t *dst, size_t cap, size_t off, const char *s);
bool send_fmt(const DebugCtlSink *sink, const char *fmt, ...);
bool send_word_line(const DebugCtlSink *sink, const char *prefix, uint32_t addr, IvoryWord w, bool has_pma, uint32_t pma);
const IvoryCoreApi *srv_core_api(const DebugCtlServer *srv);

#endif /* IVORY_DEBUG_CTL_INTERNAL_H */
