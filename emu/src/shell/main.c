/*
 * SPDX-License-Identifier: MIT
 *
 * main.c — XL1200 strict 2-thread runtime, puppet, UI/script callbacks & main()
 */

#include "main_internal.h"

volatile sig_atomic_t g_stop_requested = 0;

static void handle_stop_signal(int signo) {
    (void)signo;
    g_stop_requested = 1;
}

#if defined(_WIN32)
static EmuCond *g_win_ctrl_wake_cv = NULL;

static BOOL WINAPI handle_win_ctrl(DWORD ctrl_type) {
    if (ctrl_type == CTRL_C_EVENT || ctrl_type == CTRL_BREAK_EVENT ||
        ctrl_type == CTRL_CLOSE_EVENT || ctrl_type == CTRL_SHUTDOWN_EVENT) {
        g_stop_requested = 1;
        if (g_win_ctrl_wake_cv) {
            emu_cond_broadcast(g_win_ctrl_wake_cv);
        }
        return TRUE;
    }
    return FALSE;
}
#endif

static void main_apply_overscan_config(Xl1200Console *con, bool trim) {
    if (!con) {
        return;
    }
    con->overscan_trim = trim;
    if (trim) {
        con->view_x = XL1200_OVERSCAN_TRIM_X;
        con->view_y = XL1200_OVERSCAN_TRIM_Y;
        con->view_w = XL1200_OVERSCAN_TRIM_W;
        con->view_h = XL1200_OVERSCAN_TRIM_H;
    } else {
        con->view_x = 0U;
        con->view_y = 0U;
        con->view_w = (con->width != 0U) ? con->width : XL1200_CONSOLE_WIDTH;
        con->view_h = (con->height != 0U) ? con->height : XL1200_CONSOLE_HEIGHT;
    }
}

static void rt_signal_stop(EmuRuntime *rt) {
    if (!rt) {
        return;
    }
    atomic_store(&rt->stop_requested, true);
}

/* Lock hierarchy: state_mu -> input_mu (input_mu is always a leaf mutex). */
static void rt_lock_state(EmuRuntime *rt) {
    atomic_fetch_add(&rt->ctl_waiters, 1);
    emu_mutex_lock(&rt->state_mu);
}

static void rt_unlock_state(EmuRuntime *rt, bool wake_emu) {
    int prev = atomic_fetch_sub(&rt->ctl_waiters, 1);
    if (prev == 1 || wake_emu) {
        emu_cond_broadcast(&rt->wake_cv);
    }
    emu_mutex_unlock(&rt->state_mu);
}

void host_input_push(EmuRuntime *rt, const HostInputEvent *ev) {
    if (!rt || !ev) {
        return;
    }
    emu_mutex_lock(&rt->input_mu);
    uint32_t next_tail = (rt->input_tail + 1U) % HOST_INPUT_Q_CAP;
    if (next_tail != rt->input_head) {
        rt->input_q[rt->input_tail] = *ev;
        rt->input_tail = next_tail;
    }
    emu_mutex_unlock(&rt->input_mu);
}

static bool host_input_pop(EmuRuntime *rt, HostInputEvent *out) {
    if (!rt || !out) {
        return false;
    }
    bool got = false;
    emu_mutex_lock(&rt->input_mu);
    if (rt->input_head != rt->input_tail) {
        *out = rt->input_q[rt->input_head];
        rt->input_head = (rt->input_head + 1U) % HOST_INPUT_Q_CAP;
        got = true;
    }
    emu_mutex_unlock(&rt->input_mu);
    return got;
}

static bool host_input_has_pending(EmuRuntime *rt) {
    if (!rt) {
        return false;
    }
    emu_mutex_lock(&rt->input_mu);
    bool pending = (rt->input_head != rt->input_tail);
    emu_mutex_unlock(&rt->input_mu);
    return pending;
}

static void main_input_on_key(void *ctx, Xl1200Console *con, uint16_t key_packet) {
    MainInputCtx *mctx = (MainInputCtx *)ctx;
    if (!mctx) {
        return;
    }
    if (mctx->rt != NULL) {
        HostInputEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.kind = HOST_IN_KEY_PKT;
        ev.key_packet = key_packet;
        host_input_push(mctx->rt, &ev);
        return;
    }
    if (!mctx->core || !mctx->core->api) {
        return;
    }
    if (mctx->ckpts && mctx->cpu) {
        ivory_ckpt_record_key(mctx->ckpts, mctx->cpu->instr_count, key_packet);
    }
    mctx->core->api->console_hw_push_key(con, key_packet);
    if (mctx->board) {
        mctx->board->dma_service_pending |= 0x01U;
    }
}

static void main_input_on_mouse(void *ctx, Xl1200Console *con, int32_t dx, int32_t dy,
                                uint8_t buttons) {
    MainInputCtx *mctx = (MainInputCtx *)ctx;
    if (!mctx) {
        return;
    }
    if (mctx->rt != NULL) {
        HostInputEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.kind = HOST_IN_MOUSE;
        ev.dx = dx;
        ev.dy = dy;
        ev.buttons = buttons;
        host_input_push(mctx->rt, &ev);
        return;
    }
    if (!mctx->core || !mctx->core->api) {
        return;
    }
    if (mctx->ckpts && mctx->cpu) {
        ivory_ckpt_record_mouse(mctx->ckpts, mctx->cpu->instr_count, dx, dy, buttons);
    }
    mctx->core->api->console_hw_push_mouse(con, dx, dy, buttons);
    if (mctx->board) {
        mctx->board->dma_service_pending |= 0x01U;
    }
}

static void main_ui_on_media_request(void *ctx, Xl1200MediaOp op, uint8_t target_id,
                                     const char *path) {
    MainInputCtx *mctx = (MainInputCtx *)ctx;
    if (!mctx || !mctx->rt) {
        return;
    }
    HostInputEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.target_id = target_id;
    ev.media_op = op;
    if (op == XL1200_MEDIA_DETACH) {
        ev.kind = HOST_IN_MEDIA_DETACH;
    } else {
        if (!path || path[0] == '\0') {
            return;
        }
        ev.kind = HOST_IN_MEDIA_ATTACH;
        snprintf(ev.media_path, sizeof(ev.media_path), "%s", path);
    }
    host_input_push(mctx->rt, &ev);
}

static void main_ui_on_keymap_changed(void *ctx, uint32_t keymap_id) {
    MainInputCtx *mctx = (MainInputCtx *)ctx;
    if (!mctx || !mctx->rt) {
        return;
    }
    HostInputEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = HOST_IN_KEYMAP_SET;
    ev.keymap_id = keymap_id;
    host_input_push(mctx->rt, &ev);
}

static void main_ui_on_power_reset(void *ctx) {
    MainInputCtx *mctx = (MainInputCtx *)ctx;
    if (!mctx || !mctx->rt) {
        return;
    }
    HostInputEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = HOST_IN_POWER_RESET;
    host_input_push(mctx->rt, &ev);
}

static bool puppet_stdout_write(void *ctx, const char *buf, size_t len) {
    PuppetStdoutState *st = (PuppetStdoutState *)ctx;
    if (st && len >= 4U && strncmp(buf, "ERR ", 4U) == 0) {
        st->saw_err = true;
    }
    if (len > 0U) {
        (void)fwrite(buf, 1U, len, stdout);
        fflush(stdout);
    }
    return true;
}

static bool puppet_run_buffer(DebugCtlServer *dbg, IvoryCpu *cpu, MerlinBoard *board,
                              IvoryMem *mem, bool sdl_opened, const char *script,
                              bool *out_had_error) {
    size_t len = strlen(script);
    char *copy = (char *)malloc(len + 1U);
    if (!copy) {
        fprintf(stderr, "error: out of memory copying puppet script\n");
        if (out_had_error) {
            *out_had_error = true;
        }
        return false;
    }
    memcpy(copy, script, len + 1U);

    PuppetStdoutState st = { .saw_err = false };
    DebugCtlSink sink = { .write = puppet_stdout_write, .ctx = &st };

    char *p = copy;
    while (*p != '\0' && !dbg->quit_requested && !board->console.quit_requested) {
        char *sep = p;
        while (*sep != '\0' && *sep != ';' && *sep != '\n' && *sep != '\r') {
            sep++;
        }
        char saved = *sep;
        *sep = '\0';
        (void)debug_ctl_exec(dbg, &sink, p, cpu, board, mem, sdl_opened, true);
        if (st.saw_err || (int)cpu->last_status < 0) {
            if (out_had_error) {
                *out_had_error = true;
            }
            free(copy);
            return false;
        }
        if (saved == '\0') {
            break;
        }
        p = sep + 1;
    }

    free(copy);
    if (st.saw_err && out_had_error) {
        *out_had_error = true;
    }
    return !st.saw_err;
}

static bool puppet_run_file(DebugCtlServer *dbg, IvoryCpu *cpu, MerlinBoard *board,
                            IvoryMem *mem, bool sdl_opened, const char *path,
                            bool *out_had_error) {
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        fprintf(stderr, "error: failed to open puppet file '%s'\n", path);
        if (out_had_error) {
            *out_had_error = true;
        }
        return false;
    }
    if (emu_fseek64(fp, 0U, SEEK_END) != 0) {
        fclose(fp);
        if (out_had_error) {
            *out_had_error = true;
        }
        return false;
    }
    int64_t flen = emu_ftell64(fp);
    if (flen < 0 || emu_fseek64(fp, 0U, SEEK_SET) != 0) {
        fclose(fp);
        if (out_had_error) {
            *out_had_error = true;
        }
        return false;
    }
    size_t len = (size_t)flen;
    char *buf = (char *)malloc(len + 1U);
    if (!buf) {
        fclose(fp);
        if (out_had_error) {
            *out_had_error = true;
        }
        return false;
    }
    if (len > 0U && fread(buf, 1U, len, fp) != len) {
        free(buf);
        fclose(fp);
        if (out_had_error) {
            *out_had_error = true;
        }
        return false;
    }
    buf[len] = '\0';
    fclose(fp);

    bool ok = puppet_run_buffer(dbg, cpu, board, mem, sdl_opened, buf, out_had_error);
    free(buf);
    return ok;
}

static bool puppet_run_stdio(DebugCtlServer *dbg, IvoryCpu *cpu, MerlinBoard *board,
                             IvoryMem *mem, bool sdl_opened, bool *out_had_error) {
    PuppetStdoutState st = { .saw_err = false };
    DebugCtlSink sink = { .write = puppet_stdout_write, .ctx = &st };
    char line[4096];
    while (!dbg->quit_requested && !board->console.quit_requested &&
           fgets(line, sizeof(line), stdin) != NULL) {
        (void)debug_ctl_exec(dbg, &sink, line, cpu, board, mem, sdl_opened, true);
        if ((int)cpu->last_status < 0) {
            if (out_had_error) {
                *out_had_error = true;
            }
            return false;
        }
    }
    if (st.saw_err && out_had_error) {
        *out_had_error = true;
    }
    return !st.saw_err && ((int)cpu->last_status >= 0);
}

static void service_panel_reset_requests(IvoryCpu *cpu, MerlinBoard *board,
                                         DebugCtlServer *dbg,
                                         bool *halt_announced,
                                         IvoryStatus *run_status,
                                         bool do_nmi,
                                         bool do_reset) {
    const IvoryCoreApi *api = (dbg && dbg->core) ? dbg->core->api : NULL;
    if (!api) {
        return;
    }

    if (do_nmi) {
        if (ivory_host_cpu_in_fep_shell(api, cpu)) {
            printf("\n[PANEL] NMI ignored: CPU is already in FEP mode (pc=%s:0x%08X)\n",
                   pc_phase_name(cpu), (uint32_t)cpu->pc.q.pointer);
            fflush(stdout);
        } else {
            if (dbg && dbg->ckpts) {
                ivory_ckpt_record_nmi(dbg->ckpts, cpu->instr_count);
            }
            IvoryStatus nst = ivory_host_assert_nmi(api, cpu, board, false);
            board->console.cpu_halted = cpu->halted;
            if (!cpu->halted) {
                if (halt_announced) {
                    *halt_announced = false;
                }
                if (run_status) {
                    *run_status = IVORY_OK;
                }
                if (dbg) {
                    if (dbg->active) {
                        dbg->break_hit = false;
                        board->console.cpu_paused = dbg->paused;
                    }
                    debug_ctl_clock_reset_anchor(dbg);
                }
            }
            printf("\n[PANEL] NMI asserted (RESET trap 0o5101) -> status=%d (%s) pc=%s:0x%08X halted=%s\n",
                   (int)nst, debug_ctl_status_name(nst),
                   pc_phase_name(cpu), (uint32_t)cpu->pc.q.pointer,
                   cpu->halted ? "true" : "false");
            fflush(stdout);
        }
    }

    if (do_reset) {
        if (dbg && dbg->ckpts) {
            ivory_ckpt_record_reset(dbg->ckpts, cpu->instr_count);
        }
        api->merlin_warm_reset(board);
        if (dbg && dbg->pv_rpc_host != NULL) {
            pv_rpc_host_reset((PvRpcHost *)dbg->pv_rpc_host);
            if (api->vme_ivpv_set_callbacks != NULL) {
                IvpvHostCallbacks pvcb;
                pv_rpc_host_fill_ivpv_callbacks((PvRpcHost *)dbg->pv_rpc_host, &pvcb);
                api->vme_ivpv_set_callbacks(board, &pvcb);
            }
        }
        IvoryMem *m = cpu->mem;
        if (m && m->boot_prom && m->boot_prom_words > 0x40U && m->boot_prom[0x40].raw != 0U) {
            (void)api->ivory_cpu_assert_init(cpu);
        } else if (dbg && dbg->boot_entry_vma != 0U) {
            if (m) {
                api->ivory_mem_invalidate_map_cache(m);
            }
            api->ivory_cpu_reset(cpu, dbg->boot_entry_vma);
        } else {
            (void)api->ivory_cpu_assert_init(cpu);
        }
        if (halt_announced) {
            *halt_announced = false;
        }
        if (run_status) {
            *run_status = IVORY_OK;
        }
        if (dbg) {
            dbg->paused = false;
            dbg->break_hit = false;
            cpu->external_clock = dbg->realtime_clock;
            debug_ctl_clock_reset_anchor(dbg);
            if (dbg->video_rec.active) {
                dbg->video_rec.has_last_us = false;
            }
        }
        board->console.cpu_halted = false;
        board->console.cpu_paused = false;
        if (dbg && dbg->audio_host) {
            Xl1200Audio *audio = (Xl1200Audio *)dbg->audio_host;
            sdl_audio_set_clock_source(audio, &cpu->microsecond_clock);
            Xl1200AudioCallback acb;
            sdl_audio_fill_callback(audio, &acb);
            merlin_set_audio_callback(board, &acb);
            sdl_audio_set_silenced(audio, false);
        }
        printf("\n[PANEL] VMEbus RESET asserted (SYSRESET* / INIT -> 0x%08X)\n",
               (uint32_t)cpu->pc.q.pointer);
        fflush(stdout);
    }
}

bool file_exists_readable(const char *path) {
    if (!path || path[0] == '\0') {
        return false;
    }
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return false;
    }
    fclose(fp);
    return true;
}

static void print_ram_bank_split(const IvoryMem *mem, const MerlinBoard *board) {
    if (!mem) {
        return;
    }
    static const char *const k_names[IVORY_MERLIN_NUM_MEM_BANKS] = {
        "Main", "Mem0", "Mem1", "Mem2"
    };
    uint64_t total_words = ivory_mem_total_words(mem);
    if ((total_words % UINT64_C(1048576)) == 0U) {
        printf("RAM: %" PRIu64 " MW (", total_words / UINT64_C(1048576));
    } else {
        printf("RAM: %.2f MW (", (double)total_words / 1048576.0);
    }
    bool first = true;
    for (uint32_t bi = 0U; bi < IVORY_MERLIN_NUM_MEM_BANKS; bi++) {
        uint32_t base_pma = 0U;
        uint32_t words = 0U;
        if (!ivory_mem_bank_info(mem, bi, &base_pma, &words)) {
            continue;
        }
        if (!first) {
            printf(" + ");
        }
        first = false;
        if ((words % UINT32_C(1048576)) == 0U) {
            printf("%s %u MW", k_names[bi], (unsigned)(words / UINT32_C(1048576)));
        } else {
            printf("%s %.2f MW", k_names[bi], (double)words / 1048576.0);
        }
    }
    if (board) {
        printf(") [ECO 0x%08X]\n", board->vme_timeout);
    } else {
        printf(")\n");
    }
}

/* ========================================================================== *
 * Strict 2-Thread Continuous Runtime (Main Thread = SDL/UI/IPC, emu_thread)  *
 * ========================================================================== */

static void *emu_thread_main(void *arg) {
    EmuRuntime *rt = (EmuRuntime *)arg;
    IvoryCpu *cpu = rt->cpu;
    IvoryMem *mem = rt->mem;
    MerlinBoard *board = rt->board;
    DebugCtlServer *dbg = rt->dbg;

    bool halt_announced = false;
    IvoryStatus halt_status = IVORY_OK;
    IvoryStatus run_status = IVORY_OK;
    uint32_t idle_streak = 0U;
    uint32_t idle_cooldown = 0U;

    emu_mutex_lock(&rt->state_mu);

    while (!atomic_load(&rt->stop_requested) && !g_stop_requested &&
           !dbg->quit_requested && !board->console.quit_requested) {
        if (atomic_load(&rt->ctl_waiters) > 0) {
            while (atomic_load(&rt->ctl_waiters) > 0 &&
                   !atomic_load(&rt->stop_requested) && !g_stop_requested) {
                emu_cond_wait(&rt->wake_cv, &rt->state_mu);
            }
            continue;
        }

        const IvoryCoreApi *api = rt->core_loader->api;
        if (!api) {
            run_status = IVORY_ERR_INVALID_ARG;
            break;
        }

        /* Drain host input queue (keys, relative mouse, panel NMI/RST/PAUSE/QUIT) */
        HostInputEvent ev;
        while (host_input_pop(rt, &ev)) {
            idle_streak = 0U;
            idle_cooldown = 0U;
            switch (ev.kind) {
            case HOST_IN_KEY_PKT:
                if (rt->ckpts) {
                    ivory_ckpt_record_key(rt->ckpts, cpu->instr_count, ev.key_packet);
                }
                api->console_hw_push_key(&board->console, ev.key_packet);
                board->dma_service_pending |= 0x01U;
                break;
            case HOST_IN_MOUSE:
                if (rt->ckpts) {
                    ivory_ckpt_record_mouse(rt->ckpts, cpu->instr_count,
                                            ev.dx, ev.dy, ev.buttons);
                }
                api->console_hw_push_mouse(&board->console, ev.dx, ev.dy, ev.buttons);
                board->dma_service_pending |= 0x01U;
                break;
            case HOST_IN_NMI:
                service_panel_reset_requests(cpu, board, dbg, &halt_announced, &run_status,
                                             true, false);
                break;
            case HOST_IN_RESET:
                service_panel_reset_requests(cpu, board, dbg, &halt_announced, &run_status,
                                             false, true);
                rt->pending_hooks |= EMU_HOOK_BOOT;
                break;
            case HOST_IN_POWER_RESET:
                perform_cold_power_reset(cpu, board, dbg, rt->mcfg, &halt_announced, &run_status);
                rt->pending_hooks |= EMU_HOOK_BOOT;
                break;
            case HOST_IN_PAUSE_TOGGLE:
                if (dbg->powered_off) {
                    /* Resume while powered off == press Power On */
                    perform_cold_power_reset(cpu, board, dbg, rt->mcfg, &halt_announced, &run_status);
                    rt->pending_hooks |= EMU_HOOK_BOOT;
                } else if (!cpu->halted) {
                    dbg->paused = !dbg->paused;
                    board->console.cpu_paused = dbg->paused;
                    if (!dbg->paused) {
                        debug_ctl_clock_reset_anchor(dbg);
                    }
                    if (dbg->audio_host) {
                        sdl_audio_set_silenced((Xl1200Audio *)dbg->audio_host,
                                               dbg->paused || dbg->powered_off || cpu->halted);
                    }
                }
                break;
            case HOST_IN_QUIT:
                atomic_store(&rt->stop_requested, true);
                board->console.quit_requested = true;
                break;
            case HOST_IN_MEDIA_ATTACH: {
                IvoryStatus mst = IVORY_ERR_INVALID_ARG;
                const char *op_name = "media";
                if (ev.media_op == XL1200_MEDIA_ATTACH_CDROM) {
                    op_name = "CD-ROM";
                    mst = api->scsi_wd33c93_attach_cdrom(&board->scsi, ev.target_id, ev.media_path);
                } else if (ev.media_op == XL1200_MEDIA_ATTACH_TAPE_RW) {
                    op_name = "Tape (RW)";
                    mst = api->scsi_wd33c93_attach_tape(&board->scsi, ev.target_id,
                                                        ev.media_path, false);
                } else if (ev.media_op == XL1200_MEDIA_ATTACH_TAPE_RO) {
                    op_name = "Tape (RO)";
                    mst = api->scsi_wd33c93_attach_tape(&board->scsi, ev.target_id,
                                                        ev.media_path, true);
                } else if (ev.media_op == XL1200_MEDIA_CREATE_TAPE_RW) {
                    op_name = "New Blank Tape (RW)";
                    FILE *tfp = fopen(ev.media_path, "wb");
                    if (!tfp) {
                        fprintf(stderr, "[UI] Failed to create blank tape '%s': %s\n",
                                ev.media_path, strerror(errno));
                        mst = IVORY_ERR_IO;
                    } else {
                        static const uint8_t eom[4] = { 0xFFU, 0xFFU, 0xFFU, 0xFFU };
                        bool wrote_ok = (fwrite(eom, 1U, sizeof(eom), tfp) == sizeof(eom));
                        if (fclose(tfp) != 0) {
                            wrote_ok = false;
                        }
                        if (!wrote_ok) {
                            fprintf(stderr, "[UI] Failed to write SIMH EOM marker to '%s'\n",
                                    ev.media_path);
                            mst = IVORY_ERR_IO;
                        } else {
                            mst = api->scsi_wd33c93_attach_tape(&board->scsi, ev.target_id,
                                                                ev.media_path, false);
                        }
                    }
                }
                if (mst == IVORY_OK) {
                    sdl_console_set_media_label(&board->console, ev.target_id, ev.media_path);
                    fprintf(stderr, "[UI] Attached %s on SCSI target %u: %s\n",
                            op_name, (unsigned)ev.target_id, ev.media_path);
                } else {
                    fprintf(stderr, "[UI] Failed to attach %s on SCSI target %u '%s' (status %d: %s)\n",
                            op_name, (unsigned)ev.target_id, ev.media_path,
                            (int)mst, debug_ctl_status_name(mst));
                }
                break;
            }
            case HOST_IN_MEDIA_DETACH:
                if (api->scsi_wd33c93_detach_target) {
                    api->scsi_wd33c93_detach_target(&board->scsi, ev.target_id);
                }
                sdl_console_set_media_label(&board->console, ev.target_id, NULL);
                fprintf(stderr, "[UI] Ejected SCSI target %u\n", (unsigned)ev.target_id);
                break;
            case HOST_IN_KEYMAP_SET: {
                if (rt->cfg && ev.keymap_id < (uint32_t)IVORY_KEYMAP_COUNT) {
                    rt->cfg->keymap_id = (IvoryKeymapId)ev.keymap_id;
                }
                const IvoryKeymapInfo *kinfo = ivory_keymap_info((IvoryKeymapId)ev.keymap_id);
                fprintf(stderr, "[UI] Keyboard mapping -> %s [%s] (%s)\n",
                        kinfo ? kinfo->cli_name : "unknown",
                        kinfo ? kinfo->badge_tag : "?",
                        kinfo ? kinfo->display_name : "unknown");
                break;
            }
            case HOST_IN_PV_MOUSE_ABS:
                if (api->vme_ivpv_push_mouse_abs) {
                    api->vme_ivpv_push_mouse_abs(board, ev.pv_screen_id,
                                                 ev.pv_x, ev.pv_y, ev.pv_in_window,
                                                 ev.buttons, ev.pv_wheel);
                }
                break;
            }
        }

        if (dbg->pv_rpc_host != NULL) {
            (void)pv_rpc_host_poll((PvRpcHost *)dbg->pv_rpc_host);
        }

        if (atomic_load(&rt->stop_requested) || g_stop_requested ||
            dbg->quit_requested || board->console.quit_requested) {
            break;
        }

        /* If live debug command (nmi/reset/power-reset/rewind/load) un-halted CPU, exit halted wait */
        if (halt_announced && !cpu->halted) {
            halt_announced = false;
            run_status = IVORY_OK;
            debug_ctl_clock_reset_anchor(dbg);
        }

        if (cpu->halted || halt_announced || (int)run_status < 0) {
            if (!dbg->active && !rt->sdl_opened) {
                break;
            }
            if (!halt_announced) {
                halt_status = ((int)run_status < 0)
                                  ? run_status
                                  : (((int)cpu->last_status < 0)
                                         ? cpu->last_status
                                         : IVORY_HALTED);
                cpu->halted = true;
                dbg->paused = false;
                board->console.cpu_halted = true;
                board->console.cpu_paused = false;
                printf("\n[HALTED] status=%d (%s) pc=%s:0x%08X leds=0x%08X — %s%s\n",
                       (int)halt_status, debug_ctl_status_name(halt_status),
                       pc_phase_name(cpu), (uint32_t)cpu->pc.q.pointer,
                       board->leds,
                       dbg->active ? "debug socket remains active at " : "close window or Ctrl-C to exit",
                       dbg->active ? dbg->sock_path : "");
                fflush(stdout);
                halt_announced = true;
                rt->pending_hooks |= EMU_HOOK_HALT;
            }
            board->console.cpu_halted = cpu->halted;
            board->console.cpu_paused = false;
            if (dbg->audio_host) {
                sdl_audio_set_silenced((Xl1200Audio *)dbg->audio_host, true);
            }
            debug_ctl_clock_reset_anchor(dbg);
            (void)emu_cond_timedwait_us(&rt->wake_cv, &rt->state_mu, 16000U);
            continue;
        }

        if (dbg->paused || dbg->powered_off) {
            board->console.cpu_halted = cpu->halted;
            board->console.cpu_paused = true;
            if (dbg->audio_host) {
                sdl_audio_set_silenced((Xl1200Audio *)dbg->audio_host, true);
            }
            debug_ctl_clock_reset_anchor(dbg);
            idle_streak = 0U;
            idle_cooldown = 0U;
            (void)emu_cond_timedwait_us(&rt->wake_cv, &rt->state_mu, 16000U);
            continue;
        }

        /* Cycle-exact s7 cooperative step ceiling: pause execution until Main Thread ticks s7 */
        if (rt->script_step_ceiling != UINT64_MAX &&
            cpu->instr_count >= rt->script_step_ceiling) {
            idle_streak = 0U;
            idle_cooldown = 0U;
            (void)emu_cond_timedwait_us(&rt->wake_cv, &rt->state_mu, 2000U);
            continue;
        }

        /* Snapshot hardware activity counters and CPU locality registers prior to slice */
        uint64_t prev_scsi = board->scsi.activity_count;
        uint64_t prev_tx = board->eth.tx_packets;
        uint64_t prev_rx = board->eth.rx_packets;
        uint64_t prev_ser = board->console.serial_rx_count[0] + board->console.serial_tx_count[0];
        uint64_t prev_vram_wr = board->vram_write_count;
        uint64_t prev_mmio = board->mmio_activity_count;
        uint32_t prev_fp = (uint32_t)cpu->fp.q.pointer;
        uint32_t prev_lp = (uint32_t)cpu->lp.q.pointer;
        uint32_t prev_pc = (uint32_t)cpu->pc.q.pointer;

        bool idle_probe = (idle_streak >= 3U || idle_cooldown > 0U);
        uint64_t slice = idle_probe ? MAIN_IDLE_PROBE_SLICE : MAIN_CONTINUOUS_SLICE;
        if (rt->ckpts && rt->ckpts->auto_interval > 0U &&
            rt->ckpts->next_auto_instr > cpu->instr_count) {
            uint64_t until_ckpt = rt->ckpts->next_auto_instr - cpu->instr_count;
            if (until_ckpt < slice) {
                slice = until_ckpt;
            }
        }
        if (rt->script_step_ceiling != UINT64_MAX &&
            rt->script_step_ceiling > cpu->instr_count) {
            uint64_t until_ceil = rt->script_step_ceiling - cpu->instr_count;
            if (until_ceil < slice) {
                slice = until_ceil;
            }
        }

        bool need_step = (dbg->num_breakpoints > 0U) ||
                         (mem->num_watchpoints > 0U);
        if (need_step) {
            uint64_t done = 0U;
            IvoryStatus st = IVORY_OK;
            while (done < slice && !cpu->halted) {
                uint32_t cur_pc = (uint32_t)cpu->pc.q.pointer;
                if (rt->has_break && cur_pc == rt->break_vma) {
                    break;
                }
                if (dbg->num_breakpoints > 0U &&
                    debug_ctl_has_breakpoint(dbg, cur_pc)) {
                    if (!dbg->break_hit || dbg->break_hit_vma != cur_pc) {
                        dbg->paused = true;
                        dbg->break_hit = true;
                        dbg->break_hit_vma = cur_pc;
                        rt->pending_hooks |= EMU_HOOK_BREAK;
                        break;
                    }
                } else {
                    dbg->break_hit = false;
                }
                st = api->ivory_cpu_step(cpu);
                done++;
                if (mem->watch_hit) {
                    dbg->paused = true;
                    board->console.cpu_paused = true;
                    rt->pending_hooks |= EMU_HOOK_WATCH;
                    break;
                }
                if (st != IVORY_OK && st != IVORY_TRAP_TAKEN) {
                    break;
                }
            }
            if (st == IVORY_TRAP_TAKEN) {
                st = IVORY_OK;
            }
            run_status = st;
        } else {
            run_status = api->ivory_cpu_run(cpu, slice, rt->break_vma, rt->has_break);
        }

        if (rt->ckpts && !cpu->halted) {
            (void)ivory_ckpt_maybe_auto(rt->ckpts, cpu, mem, board, api);
        }

        if (dbg->realtime_clock && !cpu->halted && !dbg->paused) {
            debug_ctl_pump_realtime_clock(dbg, cpu, board, api);
        }
        if (!cpu->halted && !dbg->paused && mem->io_sram) {
            api->eth_82586_poll_rx(&board->eth, mem->io_sram, MERLIN_IO_SRAM_WORDS);
            api->merlin_refresh_irq_cache(board);
        }
        if (dbg->video_rec.active) {
            video_rec_maybe_capture(&dbg->video_rec, &board->console, mem, cpu->microsecond_clock);
        }

        board->console.cpu_halted = cpu->halted;
        board->console.cpu_paused = dbg->paused;
        if (dbg->audio_host) {
            sdl_audio_set_silenced((Xl1200Audio *)dbg->audio_host,
                                   board->console.cpu_paused || dbg->powered_off || cpu->halted);
        }

        if ((int)run_status < 0 || run_status == IVORY_HALTED || cpu->halted) {
            idle_streak = 0U;
            idle_cooldown = 0U;
            if (!dbg->active && !rt->sdl_opened) {
                break;
            }
            continue;
        }
        if (rt->has_break && (uint32_t)cpu->pc.q.pointer == rt->break_vma) {
            break;
        }

        bool ft_lle_active = (api != NULL && api->vme_framethrower_has_active_lle != NULL) &&
                             api->vme_framethrower_has_active_lle(board);

        /* Explicit IVPV paravirtual idle yield (Wave 1B): sleep up to 10 ms (1 ms if Ethernet attached) */
        if (board->pv_idle_yield_us > 0U) {
            uint32_t req_us = board->pv_idle_yield_us;
            board->pv_idle_yield_us = 0U;
            bool tap_rx_ready = main_eth_has_rx(rt->eth_backends);
            if (dbg->realtime_clock && dbg->idle_yield_enabled &&
                !ft_lle_active &&
                !cpu->halted && !dbg->paused &&
                (board->irq_active_cached == 0U) &&
                !tap_rx_ready &&
                !host_input_has_pending(rt) &&
                (atomic_load(&rt->ctl_waiters) == 0)) {
                uint64_t wait_us = (uint64_t)req_us;
                if (api->merlin_us_until_next_timer_irq) {
                    uint64_t next_irq_us = api->merlin_us_until_next_timer_irq(board);
                    if (next_irq_us < wait_us) {
                        wait_us = next_irq_us;
                    }
                }
                uint64_t max_wait_us = (board->eth.backend != ETH_BACKEND_NONE)
                                           ? UINT64_C(1000)
                                           : UINT64_C(10000);
                if (wait_us > max_wait_us) {
                    wait_us = max_wait_us;
                }
                if (wait_us > 0U) {
                    uint64_t t0_ns = emu_mono_ns();
                    (void)emu_cond_timedwait_us(&rt->wake_cv, &rt->state_mu, wait_us);
                    uint64_t t1_ns = emu_mono_ns();
                    uint64_t slept_us = (t1_ns > t0_ns)
                                            ? ((t1_ns - t0_ns) / UINT64_C(1000))
                                            : 0U;
                    dbg->idle_yield_count++;
                    dbg->idle_yield_us += slept_us;
                    api = rt->core_loader->api;
                    if (api && dbg->realtime_clock && !cpu->halted && !dbg->paused) {
                        debug_ctl_pump_realtime_clock(dbg, cpu, board, api);
                        if (mem->io_sram) {
                            api->eth_82586_poll_rx(&board->eth, mem->io_sram, MERLIN_IO_SRAM_WORDS);
                            api->merlin_refresh_irq_cache(board);
                        }
                    }
                } else {
                    dbg->idle_yield_count++;
                }
            } else {
                dbg->idle_yield_count++;
            }
            idle_streak = 0U;
            idle_cooldown = 0U;
            continue;
        }

        uint32_t cur_fp = (uint32_t)cpu->fp.q.pointer;
        uint32_t cur_lp = (uint32_t)cpu->lp.q.pointer;
        uint32_t cur_pc = (uint32_t)cpu->pc.q.pointer;
        uint32_t pc_delta = (cur_pc >= prev_pc) ? (cur_pc - prev_pc) : (prev_pc - cur_pc);
        bool cpu_in_tight_loop = (cur_fp == prev_fp) && (cur_lp == prev_lp) && (pc_delta <= 64U);

        /* Hardware-only idle yield check (strictly CPU locality + IRQs/I/O counters, zero RAM peeking) */
        bool slice_idle =
            dbg->realtime_clock &&
            dbg->idle_yield_enabled &&
            !ft_lle_active &&
            !need_step &&
            !cpu->halted &&
            !dbg->paused &&
            (cpu->cr.bits.trap_mode <= IVORY_TRAP_MODE_EXTRA_STACK) &&
            board->run_light_seen_active &&
            cpu_in_tight_loop &&
            (board->irq_active_cached == 0U) &&
            !main_eth_has_rx(rt->eth_backends) &&
            (board->mmio_activity_count == prev_mmio) &&
            (board->scsi.activity_count == prev_scsi) &&
            (board->eth.tx_packets == prev_tx) &&
            (board->eth.rx_packets == prev_rx) &&
            ((board->console.serial_rx_count[0] + board->console.serial_tx_count[0]) == prev_ser) &&
            (board->vram_write_count == prev_vram_wr) &&
            !host_input_has_pending(rt) &&
            (atomic_load(&rt->ctl_waiters) == 0);

        if (slice_idle) {
            idle_streak++;
            if (idle_streak >= 3U || (idle_cooldown > 0U && idle_streak >= 2U)) {
                uint64_t wait_us = api->merlin_us_until_next_timer_irq(board);
                uint64_t max_hw_wait_us = (board->eth.backend != ETH_BACKEND_NONE)
                                              ? UINT64_C(1000)
                                              : MAIN_IDLE_YIELD_MAX_US;
                if (wait_us > max_hw_wait_us) {
                    wait_us = max_hw_wait_us;
                }
                if (wait_us >= MAIN_IDLE_YIELD_MIN_US) {
                    uint64_t t0_ns = emu_mono_ns();
                    (void)emu_cond_timedwait_us(&rt->wake_cv, &rt->state_mu, wait_us);
                    uint64_t t1_ns = emu_mono_ns();
                    uint64_t slept_us = (t1_ns > t0_ns) ? ((t1_ns - t0_ns) / UINT64_C(1000)) : 0U;
                    dbg->idle_yield_count++;
                    dbg->idle_yield_us += slept_us;
                    api = rt->core_loader->api;
                    if (api && dbg->realtime_clock && !cpu->halted && !dbg->paused) {
                        debug_ctl_pump_realtime_clock(dbg, cpu, board, api);
                        if (mem->io_sram) {
                            api->eth_82586_poll_rx(&board->eth, mem->io_sram, MERLIN_IO_SRAM_WORDS);
                            api->merlin_refresh_irq_cache(board);
                        }
                    }
                }
                idle_cooldown = 6U;
            }
        } else {
            idle_streak = 0U;
            if (!cpu_in_tight_loop ||
                (board->mmio_activity_count != prev_mmio) ||
                (board->scsi.activity_count != prev_scsi) ||
                (board->eth.tx_packets != prev_tx) ||
                (board->eth.rx_packets != prev_rx) ||
                ((board->console.serial_rx_count[0] + board->console.serial_tx_count[0]) != prev_ser) ||
                (board->vram_write_count != prev_vram_wr) ||
                host_input_has_pending(rt) ||
                ft_lle_active ||
                !dbg->idle_yield_enabled ||
                !board->run_light_seen_active) {
                idle_cooldown = 0U;
            } else if (idle_cooldown > 0U) {
                idle_cooldown--;
            }
        }
    }

    if (halt_announced) {
        run_status = halt_status;
    }
    rt->run_status = run_status;
    emu_mutex_unlock(&rt->state_mu);

    atomic_store(&rt->emu_done, true);
    return NULL;
}

static bool main_drain_panel_flags(EmuRuntime *rt, Xl1200Console *con) {
    bool drained = false;
    if (con->nmi_requested) {
        con->nmi_requested = false;
        HostInputEvent ev = { .kind = HOST_IN_NMI };
        host_input_push(rt, &ev);
        drained = true;
    }
    if (con->reset_requested) {
        con->reset_requested = false;
        HostInputEvent ev = { .kind = HOST_IN_RESET };
        host_input_push(rt, &ev);
        drained = true;
    }
    if (con->pause_toggle_requested) {
        con->pause_toggle_requested = false;
        HostInputEvent ev = { .kind = HOST_IN_PAUSE_TOGGLE };
        host_input_push(rt, &ev);
        drained = true;
    }
    if (con->quit_requested) {
        HostInputEvent ev = { .kind = HOST_IN_QUIT };
        host_input_push(rt, &ev);
        rt_signal_stop(rt);
        drained = true;
    }
    return drained;
}

static const IvoryCoreApi *script_cb_get_api(void *ctx) {
    MainScriptCtx *sctx = (MainScriptCtx *)ctx;
    return (sctx && sctx->core_loader) ? sctx->core_loader->api : NULL;
}

static void script_cb_lock_state(void *ctx) {
    MainScriptCtx *sctx = (MainScriptCtx *)ctx;
    if (!sctx || !sctx->rt) {
        return;
    }
    if (sctx->lock_depth) {
        if (*sctx->lock_depth == 0) {
            rt_lock_state(sctx->rt);
        }
        (*sctx->lock_depth)++;
        return;
    }
    rt_lock_state(sctx->rt);
}

static void script_cb_unlock_state(void *ctx) {
    MainScriptCtx *sctx = (MainScriptCtx *)ctx;
    if (!sctx || !sctx->rt) {
        return;
    }
    if (sctx->lock_depth) {
        if (*sctx->lock_depth <= 0) {
            return;
        }
        (*sctx->lock_depth)--;
        if (*sctx->lock_depth == 0) {
            rt_unlock_state(sctx->rt, true);
        }
        return;
    }
    rt_unlock_state(sctx->rt, true);
}

static bool script_cb_is_running(void *ctx) {
    MainScriptCtx *sctx = (MainScriptCtx *)ctx;
    return sctx && sctx->cpu && sctx->dbg && !sctx->cpu->halted && !sctx->dbg->paused;
}

static void script_cb_set_paused(void *ctx, bool paused) {
    MainScriptCtx *sctx = (MainScriptCtx *)ctx;
    if (!sctx || !sctx->dbg || !sctx->board) {
        return;
    }
    if (sctx->dbg->powered_off) {
        paused = true; /* nothing to run until Power On loads the firmware */
    }
    sctx->dbg->paused = paused;
    sctx->board->console.cpu_paused = paused;
    if (sctx->dbg->audio_host) {
        sdl_audio_set_silenced((Xl1200Audio *)sctx->dbg->audio_host,
                               paused || sctx->dbg->powered_off ||
                               (sctx->cpu != NULL && sctx->cpu->halted));
    }
    if (!paused) {
        debug_ctl_clock_reset_anchor(sctx->dbg);
    }
    if (sctx->rt) {
        emu_cond_broadcast(&sctx->rt->wake_cv);
    }
}

static void script_cb_request_wake(void *ctx) {
    MainScriptCtx *sctx = (MainScriptCtx *)ctx;
    if (sctx && sctx->rt) {
        emu_cond_broadcast(&sctx->rt->wake_cv);
    }
}

static void script_cb_request_quit(void *ctx) {
    MainScriptCtx *sctx = (MainScriptCtx *)ctx;
    if (!sctx) {
        return;
    }
    if (sctx->dbg) {
        sctx->dbg->quit_requested = true;
    }
    if (sctx->board) {
        sctx->board->console.quit_requested = true;
    }
    if (sctx->rt) {
        rt_signal_stop(sctx->rt);
        emu_cond_broadcast(&sctx->rt->wake_cv);
    }
}

static IvoryStatus script_cb_run_sync_steps(void *ctx, uint64_t max_steps) {
    MainScriptCtx *sctx = (MainScriptCtx *)ctx;
    if (!sctx || !sctx->cpu || !sctx->board || !sctx->mem || !sctx->dbg) {
        return IVORY_ERR_INVALID_ARG;
    }
    return debug_ctl_run_budget(sctx->cpu, sctx->board, sctx->mem, sctx->dbg,
                                max_steps, sctx->break_vma, sctx->has_break,
                                sctx->sdl_opened, NULL);
}

/* ========================================================================== *
 * microui Workbench Host Callbacks (Main Thread, Re-Entrant State Lock)      *
 * ========================================================================== */

static bool main_video_rec_color_render(void *ctx, uint32_t head_idx,
                                        uint32_t *dst_argb, uint32_t *out_w, uint32_t *out_h,
                                        uint32_t max_pixels) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !uctx->core_loader || !uctx->core_loader->api ||
        !uctx->board || !uctx->board->vme) {
        return false;
    }
    const IvoryCoreApi *api = uctx->core_loader->api;
    MainVmeHeadDesc heads[SDL_CONSOLE_MAX_COLOR_HEADS];
    uint32_t nheads = main_enum_vme_displays(api, uctx->board->vme, heads);
    if (head_idx >= nheads) {
        return false;
    }
    const MainVmeHeadDesc *hd = &heads[head_idx];
    if (out_w) *out_w = hd->info.width;
    if (out_h) *out_h = hd->info.height;
    if (dst_argb == NULL) {
        return (hd->info.width > 0U && hd->info.height > 0U);
    }
    if (!api->vme_bus_render_rgba) {
        return false;
    }
    return api->vme_bus_render_rgba(uctx->board->vme, hd->slot, hd->sub_head,
                                    dst_argb, max_pixels);
}

static void ui_set_err(char *err_buf, size_t err_cap, const char *msg) {
    if (err_buf && err_cap > 0U && msg) {
        snprintf(err_buf, err_cap, "%s", msg);
    }
}

static void ui_cb_lock_state(void *ctx) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !uctx->rt) {
        return;
    }
    if (uctx->lock_depth == 0) {
        rt_lock_state(uctx->rt);
    }
    uctx->lock_depth++;
}

static void ui_cb_unlock_state(void *ctx) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !uctx->rt || uctx->lock_depth <= 0) {
        return;
    }
    uctx->lock_depth--;
    if (uctx->lock_depth == 0) {
        rt_unlock_state(uctx->rt, true);
    }
}

static void ui_cb_request_wake(void *ctx) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (uctx && uctx->rt) {
        emu_cond_broadcast(&uctx->rt->wake_cv);
    }
}

static void ui_cb_request_quit(void *ctx) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx) {
        return;
    }
    if (uctx->dbg) {
        uctx->dbg->quit_requested = true;
    }
    if (uctx->board) {
        uctx->board->console.quit_requested = true;
    }
    if (uctx->rt) {
        rt_signal_stop(uctx->rt);
        emu_cond_broadcast(&uctx->rt->wake_cv);
    }
}

static bool ui_cb_cold_boot_from_cfg(void *ctx, bool unpause, char *err_buf, size_t err_cap);

static void ui_cb_set_paused(void *ctx, bool paused) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !uctx->dbg || !uctx->board) {
        return;
    }
    if (!paused && uctx->dbg->powered_off) {
        char err[256] = "";
        (void)ui_cb_cold_boot_from_cfg(ctx, true, err, sizeof(err));
        return;
    }
    ui_cb_lock_state(uctx);
    if (uctx->dbg->powered_off) {
        paused = true; /* nothing to run until Power On loads the firmware */
    }
    uctx->dbg->paused = paused;
    uctx->board->console.cpu_paused = paused;
    if (uctx->dbg->audio_host) {
        sdl_audio_set_silenced((Xl1200Audio *)uctx->dbg->audio_host,
                               paused || uctx->dbg->powered_off ||
                               (uctx->cpu != NULL && uctx->cpu->halted));
    }
    if (!paused) {
        debug_ctl_clock_reset_anchor(uctx->dbg);
    }
    ui_cb_unlock_state(uctx);
}

static bool ui_cb_apply_identity_and_nvram(void *ctx, char *err_buf, size_t err_cap) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !uctx->core_loader || !uctx->core_loader->api || !uctx->board || !uctx->mcfg) {
        ui_set_err(err_buf, err_cap, "core or machine config unavailable");
        return false;
    }
    ui_cb_lock_state(uctx);
    const IvoryCoreApi *api = uctx->core_loader->api;
    main_apply_identity_and_nvram(api, uctx->board, uctx->mcfg);
    merlin_sync_eco_from_mem(uctx->board, uctx->mem);
    if (uctx->mem && api->ivory_boot_comm_init_xl1200) {
        api->ivory_boot_comm_init_xl1200(uctx->mem);
    }
    ui_cb_unlock_state(uctx);
    return true;
}

static bool ui_cb_reconfigure_net(void *ctx, char *err_buf, size_t err_cap) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !uctx->core_loader || !uctx->core_loader->api ||
        !uctx->board || !uctx->mcfg || !uctx->eth_backends) {
        ui_set_err(err_buf, err_cap, "core or machine config unavailable");
        return false;
    }
    ui_cb_lock_state(uctx);
    bool ok = main_eth_open_from_cfg(uctx->core_loader->api,
                                     uctx->board,
                                     uctx->mcfg,
                                     NULL, 0U,
                                     uctx->eth_backends,
                                     err_buf, err_cap);
    ui_cb_unlock_state(uctx);
    return ok;
}

static bool ui_cb_cold_boot_from_cfg(void *ctx, bool unpause, char *err_buf, size_t err_cap) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !uctx->core_loader || !uctx->core_loader->api ||
        !uctx->cpu || !uctx->mem || !uctx->board || !uctx->dbg || !uctx->mcfg) {
        ui_set_err(err_buf, err_cap, "runtime unavailable");
        return false;
    }
    ui_cb_lock_state(uctx);
    const IvoryCoreApi *api = uctx->core_loader->api;
    const EmuMachineConfig *mcfg = uctx->mcfg;
    DebugCtlServer *dbg = uctx->dbg;

    if (mcfg->rom_path[0] == '\0' && mcfg->kernel_path[0] == '\0') {
        ui_set_err(err_buf, err_cap, "Boot PROM or IFEP Kernel path must be set");
        ui_cb_unlock_state(uctx);
        return false;
    }

    dbg->boot_rom_path = (mcfg->rom_path[0] != '\0') ? mcfg->rom_path : NULL;
    dbg->boot_rom_hi_path = (mcfg->rom_hi_path[0] != '\0') ? mcfg->rom_hi_path : NULL;
    dbg->boot_kernel_path = (mcfg->kernel_path[0] != '\0') ? mcfg->kernel_path : NULL;
    dbg->mouse_capture_mode = mcfg->mouse_capture;
    dbg->overscan_trim = mcfg->overscan_trim;
    dbg->idle_yield_enabled = mcfg->idle_yield;
    main_apply_overscan_config(&uctx->board->console, mcfg->overscan_trim);
    sdl_console_set_keymap(&uctx->board->console, mcfg->keymap_id);
    if (dbg->audio_host) {
        Xl1200Audio *audio = (Xl1200Audio *)dbg->audio_host;
        sdl_audio_set_enabled(audio, mcfg->audio_enabled);
        sdl_audio_set_volume(audio, (uint8_t)(mcfg->audio_volume <= 100U
                                                  ? mcfg->audio_volume
                                                  : XL1200_AUDIO_DEFAULT_VOLUME));
    }
    if (uctx->ckpts) {
        ivory_ckpt_configure(uctx->ckpts, mcfg->ckpt_max, mcfg->ckpt_ttl, mcfg->ckpt_interval);
    }

    /* Re-attach configured SCSI targets */
    if (api->scsi_wd33c93_detach_all) {
        api->scsi_wd33c93_detach_all(&uctx->board->scsi);
    }
    for (uint8_t tid = 0U; tid < (uint8_t)EMU_MACHINE_MAX_SCSI; tid++) {
        dbg->scsi_base_paths[tid][0] = '\0';
        dbg->scsi_overlay_paths[tid][0] = '\0';
        sdl_console_set_media_label(&uctx->board->console, tid, NULL);
        const EmuMachineScsiCfg *sc = &mcfg->scsi[tid];
        if (sc->kind == SCSI_DEV_NONE || sc->path[0] == '\0') {
            continue;
        }
        IvoryStatus sst = IVORY_ERR_INVALID_ARG;
        if (sc->kind == SCSI_DEV_DISK) {
            if (sc->overlay_enabled) {
                const char *ovl = (sc->overlay_path[0] != '\0') ? sc->overlay_path : NULL;
                sst = api->scsi_wd33c93_attach_disk_overlay(&uctx->board->scsi, tid, sc->path, ovl);
            } else {
                sst = api->scsi_wd33c93_attach_disk(&uctx->board->scsi, tid, sc->path, sc->read_only);
            }
        } else if (sc->kind == SCSI_DEV_CDROM) {
            sst = api->scsi_wd33c93_attach_cdrom(&uctx->board->scsi, tid, sc->path);
        } else if (sc->kind == SCSI_DEV_TAPE) {
            sst = api->scsi_wd33c93_attach_tape(&uctx->board->scsi, tid, sc->path, sc->read_only);
        }
        if (sst == IVORY_OK) {
            snprintf(dbg->scsi_base_paths[tid], sizeof(dbg->scsi_base_paths[tid]), "%s", sc->path);
            if (sc->overlay_enabled && sc->overlay_path[0] != '\0') {
                snprintf(dbg->scsi_overlay_paths[tid], sizeof(dbg->scsi_overlay_paths[tid]),
                         "%s", sc->overlay_path);
            }
            if (sc->kind == SCSI_DEV_CDROM || sc->kind == SCSI_DEV_TAPE) {
                sdl_console_set_media_label(&uctx->board->console, tid, sc->path);
            }
        } else {
            if (err_buf && err_cap > 0U) {
                snprintf(err_buf, err_cap, "SCSI ID %u '%s': %s",
                         (unsigned)tid, sc->path, debug_ctl_status_name(sst));
            }
            ui_cb_unlock_state(uctx);
            return false;
        }
    }

    /* Enable secondary I/O boards (IO1/IO2) before net/serial/ESDI wiring */
    {
        uint32_t nb = (mcfg->io_boards >= 1U && mcfg->io_boards <= EMU_MACHINE_MAX_IO_BOARDS)
                          ? mcfg->io_boards
                          : 1U;
        if (api->merlin_io_enable_slot) {
            (void)api->merlin_io_enable_slot(uctx->board, 1U, nb >= 2U);
            (void)api->merlin_io_enable_slot(uctx->board, 2U, nb >= 3U);
        }
        (void)ui_cb_reconfigure_net(uctx, NULL, 0U);
        if (uctx->serial_host) {
            if (mcfg->serial_a[0] != '\0') {
                (void)serial_host_configure(uctx->serial_host, 0U, mcfg->serial_a, NULL, 0U);
            }
            if (mcfg->serial_b[0] != '\0') {
                (void)serial_host_configure(uctx->serial_host, 1U, mcfg->serial_b, NULL, 0U);
            }
            if (mcfg->serial_console[0] != '\0') {
                (void)serial_host_configure(uctx->serial_host, XL1200_SERIAL_CH_CONSOLE,
                                            mcfg->serial_console, NULL, 0U);
            }
            if (nb >= 2U) {
                if (mcfg->serial_io1_a[0] != '\0') {
                    (void)serial_host_configure(uctx->serial_host, 3U, mcfg->serial_io1_a, NULL, 0U);
                }
                if (mcfg->serial_io1_b[0] != '\0') {
                    (void)serial_host_configure(uctx->serial_host, 4U, mcfg->serial_io1_b, NULL, 0U);
                }
            }
            if (nb >= 3U) {
                if (mcfg->serial_io2_a[0] != '\0') {
                    (void)serial_host_configure(uctx->serial_host, 5U, mcfg->serial_io2_a, NULL, 0U);
                }
                if (mcfg->serial_io2_b[0] != '\0') {
                    (void)serial_host_configure(uctx->serial_host, 6U, mcfg->serial_io2_b, NULL, 0U);
                }
            }
            if (api->merlin_io_set_serial_callbacks) {
                Xl1200SerialCallbacks scb;
                Xl1200SerialExtCallbacks ext_cb;
                serial_host_fill_callbacks(uctx->serial_host, &scb);
                serial_host_fill_ext_callbacks(uctx->serial_host, &ext_cb);
                if (nb >= 2U) {
                    api->merlin_io_set_serial_callbacks(uctx->board, 1U, &scb, &ext_cb);
                }
                if (nb >= 3U) {
                    api->merlin_io_set_serial_callbacks(uctx->board, 2U, &scb, &ext_cb);
                }
            }
        }
        if (api->merlin_esdi_detach_disk) {
            for (uint8_t did = 1U; did <= (uint8_t)EMU_MACHINE_MAX_ESDI; did++) {
                api->merlin_esdi_detach_disk(uctx->board, 0U, did);
                if (nb >= 2U) {
                    api->merlin_esdi_detach_disk(uctx->board, 1U, did);
                }
            }
        }
        for (uint8_t i = 0U; i < (uint8_t)EMU_MACHINE_MAX_ESDI; i++) {
            const EmuMachineScsiCfg *ec = &mcfg->esdi[i];
            if (ec->kind == SCSI_DEV_NONE || ec->path[0] == '\0') {
                continue;
            }
            IvoryStatus est = IVORY_ERR_INVALID_ARG;
            if (ec->overlay_enabled && api->merlin_esdi_attach_disk_overlay) {
                const char *ovl = (ec->overlay_path[0] != '\0') ? ec->overlay_path : NULL;
                est = api->merlin_esdi_attach_disk_overlay(uctx->board, 0U, 0U,
                                                           (uint8_t)(i + 1U), ec->path, ovl);
            } else if (api->merlin_esdi_attach_disk) {
                est = api->merlin_esdi_attach_disk(uctx->board, 0U, 0U,
                                                   (uint8_t)(i + 1U), ec->path, ec->read_only);
            }
            if (est != IVORY_OK) {
                if (err_buf && err_cap > 0U) {
                    snprintf(err_buf, err_cap, "ESDI ID %u '%.160s': %s",
                             (unsigned)(i + 1U), ec->path, debug_ctl_status_name(est));
                }
                ui_cb_unlock_state(uctx);
                return false;
            }
        }
        if (nb >= 2U) {
            for (uint8_t tid = 0U; tid < (uint8_t)EMU_MACHINE_MAX_SCSI; tid++) {
                const EmuMachineScsiCfg *sc = &mcfg->io1_scsi[tid];
                if (sc->kind == SCSI_DEV_NONE || sc->path[0] == '\0') {
                    continue;
                }
                IvoryStatus sst = IVORY_ERR_INVALID_ARG;
                if (sc->overlay_enabled && api->merlin_io_attach_scsi_disk_overlay) {
                    const char *ovl = (sc->overlay_path[0] != '\0') ? sc->overlay_path : NULL;
                    sst = api->merlin_io_attach_scsi_disk_overlay(uctx->board, 1U, tid,
                                                                  sc->path, ovl);
                } else if (api->merlin_io_attach_scsi_disk) {
                    sst = api->merlin_io_attach_scsi_disk(uctx->board, 1U, tid,
                                                          sc->path, sc->read_only);
                }
                if (sst != IVORY_OK) {
                    if (err_buf && err_cap > 0U) {
                        snprintf(err_buf, err_cap, "IO1 SCSI ID %u '%.160s': %s",
                                 (unsigned)tid, sc->path, debug_ctl_status_name(sst));
                    }
                    ui_cb_unlock_state(uctx);
                    return false;
                }
            }
            for (uint8_t i = 0U; i < (uint8_t)EMU_MACHINE_MAX_ESDI; i++) {
                const EmuMachineScsiCfg *ec = &mcfg->io1_esdi[i];
                if (ec->kind == SCSI_DEV_NONE || ec->path[0] == '\0') {
                    continue;
                }
                IvoryStatus est = IVORY_ERR_INVALID_ARG;
                if (ec->overlay_enabled && api->merlin_esdi_attach_disk_overlay) {
                    const char *ovl = (ec->overlay_path[0] != '\0') ? ec->overlay_path : NULL;
                    est = api->merlin_esdi_attach_disk_overlay(uctx->board, 1U, 0U,
                                                               (uint8_t)(i + 1U), ec->path, ovl);
                } else if (api->merlin_esdi_attach_disk) {
                    est = api->merlin_esdi_attach_disk(uctx->board, 1U, 0U,
                                                       (uint8_t)(i + 1U), ec->path, ec->read_only);
                }
                if (est != IVORY_OK) {
                    if (err_buf && err_cap > 0U) {
                        snprintf(err_buf, err_cap, "IO1 ESDI ID %u '%.160s': %s",
                                 (unsigned)(i + 1U), ec->path, debug_ctl_status_name(est));
                    }
                    ui_cb_unlock_state(uctx);
                    return false;
                }
            }
        }
    }

    bool use_rt = (mcfg->clock_pref == EMU_CLOCK_REALTIME) ||
                  (mcfg->clock_pref == EMU_CLOCK_AUTO);
    debug_ctl_set_realtime_clock(dbg, uctx->cpu, use_rt);

    {
        uint32_t desired_ram_words =
            (mcfg->ram_mw > 0U && mcfg->ram_mw <= IVORY_MERLIN_MAX_TOTAL_RAM_MW)
                ? (mcfg->ram_mw * UINT32_C(1048576))
                : IVORY_EMU_DEFAULT_RAM_WORDS;
        if (ivory_mem_total_words(uctx->mem) != (uint64_t)desired_ram_words) {
            api->ivory_mem_destroy(uctx->mem);
            IvoryStatus mst = api->ivory_mem_init(uctx->mem, desired_ram_words, uctx->board);
            if (mst != IVORY_OK) {
                ui_set_err(err_buf, err_cap, "memory re-init failed");
                ui_cb_unlock_state(uctx);
                return false;
            }
            if (uctx->ckpts) {
                ivory_ckpt_destroy(uctx->ckpts);
                IvoryStatus cst = ivory_ckpt_init(uctx->ckpts, uctx->mem->ram_words,
                                                  uctx->mem->vram_words);
                if (cst == IVORY_OK) {
                    ivory_ckpt_configure(uctx->ckpts, mcfg->ckpt_max, mcfg->ckpt_ttl,
                                         mcfg->ckpt_interval);
                }
            }
            print_ram_bank_split(uctx->mem, uctx->board);
        }
    }

    if (!main_sync_vme_cards(api, uctx->board, mcfg, err_buf, err_cap)) {
        ui_cb_unlock_state(uctx);
        return false;
    }
    if (uctx->pv_rpc_host && uctx->pv_host_ctx) {
        bool sdl_on = (uctx->sdl_opened_ptr != NULL && *uctx->sdl_opened_ptr);
        if (!main_sync_pv_rpc_host(api, uctx->board, uctx->mem, dbg, mcfg,
                                   uctx->pv_rpc_host, uctx->pv_host_ctx,
                                   sdl_on, err_buf, err_cap)) {
            ui_cb_unlock_state(uctx);
            return false;
        }
    }

    IvoryStatus pst = debug_ctl_power_reset(dbg, uctx->cpu, uctx->board, unpause, err_buf, err_cap);
    if (pst == IVORY_OK) {
        main_apply_identity_and_nvram(api, uctx->board, mcfg);
        merlin_sync_eco_from_mem(uctx->board, uctx->mem);
        if (api->ivory_boot_comm_init_xl1200) {
            api->ivory_boot_comm_init_xl1200(uctx->mem);
        }
        if (uctx->unconfigured) {
            *uctx->unconfigured = false;
        }
        if (uctx->rt) {
            uctx->rt->unconfigured = false;
            uctx->rt->pending_hooks |= EMU_HOOK_BOOT;
        }
    }
    ui_cb_unlock_state(uctx);
    return pst == IVORY_OK;
}

static bool ui_cb_reload_core(void *ctx, char *err_buf, size_t err_cap) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !uctx->core_loader || !uctx->dbg || !uctx->cpu) {
        ui_set_err(err_buf, err_cap, "core loader unavailable");
        return false;
    }
    ui_cb_lock_state(uctx);
    IvoryStatus st = ivory_core_loader_reload_checked(uctx->core_loader, NULL,
                                                      uctx->board, err_buf, err_cap);
    if (st == IVORY_OK) {
        if (uctx->core_loader->api && uctx->core_loader->api->vme_bus_rebind_ops &&
            uctx->board && uctx->board->vme) {
            uctx->core_loader->api->vme_bus_rebind_ops(uctx->board->vme);
        }
        if (uctx->pv_rpc_host && *uctx->pv_rpc_host &&
            uctx->core_loader->api && uctx->core_loader->api->vme_ivpv_set_callbacks &&
            uctx->board) {
            IvpvHostCallbacks pvcb;
            pv_rpc_host_fill_ivpv_callbacks(*uctx->pv_rpc_host, &pvcb);
            uctx->core_loader->api->vme_ivpv_set_callbacks(uctx->board, &pvcb);
        }
        if (uctx->serial_host && uctx->board) {
            if (uctx->core_loader->api && uctx->core_loader->api->console_hw_set_serial_callbacks) {
                Xl1200SerialCallbacks scb;
                serial_host_fill_callbacks(uctx->serial_host, &scb);
                uctx->core_loader->api->console_hw_set_serial_callbacks(&uctx->board->console, &scb);
            }
            Xl1200SerialExtCallbacks ext_cb;
            serial_host_fill_ext_callbacks(uctx->serial_host, &ext_cb);
            merlin_set_serial_ext_callbacks(uctx->board, &ext_cb);
        }
        uctx->cpu->external_clock = uctx->dbg->realtime_clock;
        debug_ctl_clock_reset_anchor(uctx->dbg);
    }
    ui_cb_unlock_state(uctx);
    return st == IVORY_OK;
}

static bool ui_cb_save_nvram_now(void *ctx, char *err_buf, size_t err_cap) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !uctx->core_loader || !uctx->core_loader->api || !uctx->board || !uctx->mcfg) {
        ui_set_err(err_buf, err_cap, "core or config unavailable");
        return false;
    }
    if (uctx->mcfg->nvram_path[0] == '\0') {
        ui_set_err(err_buf, err_cap, "no NVRAM file path configured");
        return false;
    }
    ui_cb_lock_state(uctx);
    IvoryStatus st = uctx->core_loader->api->nvram_mk48t02_save_file(
        &uctx->board->nvram, uctx->mcfg->nvram_path);
    ui_cb_unlock_state(uctx);
    if (st != IVORY_OK) {
        ui_set_err(err_buf, err_cap, debug_ctl_status_name(st));
        return false;
    }
    return true;
}

static bool ui_cb_save_snapshot(void *ctx, const char *path, char *err_buf, size_t err_cap) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !path || !uctx->core_loader || !uctx->core_loader->api) {
        ui_set_err(err_buf, err_cap, "invalid arguments");
        return false;
    }
    ui_cb_lock_state(uctx);
    IvoryStatus st = ivory_snap_save_file(path, uctx->cpu, uctx->mem, uctx->board,
                                          uctx->ckpts, uctx->core_loader->api);
    ui_cb_unlock_state(uctx);
    if (st != IVORY_OK) {
        ui_set_err(err_buf, err_cap, debug_ctl_status_name(st));
        return false;
    }
    return true;
}

static bool ui_cb_load_snapshot(void *ctx, const char *path, char *err_buf, size_t err_cap) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !path || !uctx->core_loader || !uctx->core_loader->api) {
        ui_set_err(err_buf, err_cap, "invalid arguments");
        return false;
    }
    ui_cb_lock_state(uctx);
    const IvoryCoreApi *api = uctx->core_loader->api;
    IvoryStatus st = ivory_snap_load_file(path, uctx->cpu, uctx->mem, uctx->board,
                                          uctx->ckpts, api);
    if (st == IVORY_OK) {
        uctx->board->console.input_sink.ctx = uctx->input_ctx;
        uctx->board->console.input_sink.on_key = main_input_on_key;
        uctx->board->console.input_sink.on_mouse = main_input_on_mouse;
        main_apply_overscan_config(&uctx->board->console, uctx->mcfg->overscan_trim);
        if (uctx->dbg) {
            uctx->cpu->external_clock = uctx->dbg->realtime_clock;
            debug_ctl_clock_reset_anchor(uctx->dbg);
            if (uctx->dbg->audio_host) {
                Xl1200Audio *audio = (Xl1200Audio *)uctx->dbg->audio_host;
                sdl_audio_set_clock_source(audio, &uctx->cpu->microsecond_clock);
                Xl1200AudioCallback acb;
                sdl_audio_fill_callback(audio, &acb);
                merlin_set_audio_callback(uctx->board, &acb);
                sdl_audio_set_silenced(audio, uctx->dbg->paused || uctx->dbg->powered_off ||
                                              uctx->cpu->halted);
            }
        }
    }
    ui_cb_unlock_state(uctx);
    if (st != IVORY_OK) {
        ui_set_err(err_buf, err_cap, debug_ctl_status_name(st));
        return false;
    }
    return true;
}

static bool ui_cb_take_screenshot(void *ctx, const char *path, bool include_panel,
                                  char *err_buf, size_t err_cap) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !path || !uctx->board || !uctx->mem) {
        ui_set_err(err_buf, err_cap, "invalid arguments");
        return false;
    }
    ui_cb_lock_state(uctx);
    IvoryStatus st = include_panel
                         ? debug_ctl_dump_panel_ppm(path, &uctx->board->console, uctx->mem, false)
                         : debug_ctl_dump_vram_pbm(path, uctx->board, uctx->mem, false);
    ui_cb_unlock_state(uctx);
    if (st != IVORY_OK) {
        ui_set_err(err_buf, err_cap, debug_ctl_status_name(st));
        return false;
    }
    return true;
}

static bool ui_cb_toggle_video_rec(void *ctx, const char *path_or_null, uint32_t fps,
                                   char *err_buf, size_t err_cap) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !uctx->dbg || !uctx->board || !uctx->mem) {
        ui_set_err(err_buf, err_cap, "runtime unavailable");
        return false;
    }
    ui_cb_lock_state(uctx);
    bool ok = true;
    if (uctx->dbg->video_rec.active) {
        char old_path[512];
        snprintf(old_path, sizeof(old_path), "%s", uctx->dbg->video_rec.path);
        video_rec_stop(&uctx->dbg->video_rec, &uctx->board->console, uctx->mem);
        fprintf(stderr, "Video recording stopped: %s (%" PRIu64 " frames)\n",
                old_path, uctx->dbg->video_rec.frames_written);
    } else {
        if (!path_or_null || path_or_null[0] == '\0') {
            ui_set_err(err_buf, err_cap, "recording output path required");
            ok = false;
        } else {
            uint32_t use_fps = (fps >= 1U && fps <= 60U) ? fps : 15U;
            uint32_t clk_us = uctx->cpu ? uctx->cpu->microsecond_clock : 0U;
            if (uctx->dbg->audio_host != NULL) {
                uctx->dbg->video_rec.audio_host = uctx->dbg->audio_host;
            }
            IvoryStatus st = video_rec_start(&uctx->dbg->video_rec, path_or_null, use_fps,
                                             &uctx->board->console, uctx->mem, clk_us);
            if (st != IVORY_OK) {
                ui_set_err(err_buf, err_cap, debug_ctl_status_name(st));
                ok = false;
            } else {
                if (uctx->dbg->video_rec.wav_path[0] != '\0') {
                    fprintf(stderr, "Video recording started: %s (%ux%u @ %u fps, audio=%s)\n",
                            path_or_null,
                            (unsigned)uctx->dbg->video_rec.width,
                            (unsigned)uctx->dbg->video_rec.height,
                            (unsigned)uctx->dbg->video_rec.fps,
                            uctx->dbg->video_rec.wav_path);
                } else {
                    fprintf(stderr, "Video recording started: %s (%ux%u @ %u fps)\n",
                            path_or_null,
                            (unsigned)uctx->dbg->video_rec.width,
                            (unsigned)uctx->dbg->video_rec.height,
                            (unsigned)uctx->dbg->video_rec.fps);
                }
            }
        }
    }
    ui_cb_unlock_state(uctx);
    return ok;
}

static bool ui_cb_save_bug_report(void *ctx, const char *path, char *err_buf, size_t err_cap) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !path || path[0] == '\0') {
        ui_set_err(err_buf, err_cap, "invalid arguments");
        return false;
    }
    ui_cb_lock_state(uctx);
    if (uctx->board && uctx->cpu && uctx->dbg) {
        uctx->board->console.cpu_halted = uctx->cpu->halted;
        uctx->board->console.cpu_paused = uctx->cpu->halted ? false : uctx->dbg->paused;
    }
    IvoryBugReportParams brp;
    memset(&brp, 0, sizeof(brp));
    brp.cfg = uctx->mcfg;
    brp.active_cfg_path = (uctx->cli && uctx->cli->config_path) ? uctx->cli->config_path : NULL;
    brp.dbg = uctx->dbg;
    brp.serial_host = uctx->serial_host;
    brp.ckpts = uctx->ckpts;
    brp.cpu = uctx->cpu;
    brp.mem = uctx->mem;
    brp.board = uctx->board;
    brp.api = uctx->core_loader ? uctx->core_loader->api : NULL;
    brp.include_snapshot = true;
    IvoryStatus st = ivory_bug_report_save_dir(path, &brp, err_buf, err_cap);
    ui_cb_unlock_state(uctx);
    if (st != IVORY_OK) {
        if (err_buf && err_cap > 0U && err_buf[0] == '\0') {
            ui_set_err(err_buf, err_cap, debug_ctl_status_name(st));
        }
        return false;
    }
    printf("Bug report bundle saved: %s\n", path);
    fflush(stdout);
    return true;
}

static bool ui_str_ieq(const char *a, const char *b) {
    if (!a || !b) {
        return false;
    }
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static bool ui_cb_reconfigure_ft_video_in(void *ctx, const char *spec,
                                          char *err_buf, size_t err_cap) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !uctx->rt || !uctx->board || !uctx->mcfg) {
        ui_set_err(err_buf, err_cap, "runtime unavailable");
        return false;
    }
    const char *s = (spec != NULL) ? spec : "";
    const IvoryCoreApi *api = (uctx->core_loader != NULL) ? uctx->core_loader->api : NULL;

    if (s[0] == '\0' || ui_str_ieq(s, "bars")) {
        if (uctx->rt->ft_vin != NULL) {
            ft_video_in_close(uctx->rt->ft_vin);
            uctx->rt->ft_vin = NULL;
        }
        if (api && api->vme_framethrower_set_video_frame) {
            ui_cb_lock_state(uctx);
            (void)api->vme_framethrower_set_video_frame(uctx->board, NULL, 0U, 0U, 0U);
            ui_cb_unlock_state(uctx);
        }
        snprintf(uctx->mcfg->framethrower_video_in, sizeof(uctx->mcfg->framethrower_video_in),
                 "%s", "bars");
        return true;
    }

    if (ui_str_ieq(s, "gradient")) {
        if (uctx->rt->ft_vin != NULL) {
            ft_video_in_close(uctx->rt->ft_vin);
            uctx->rt->ft_vin = NULL;
        }
        if (api && api->vme_framethrower_set_video_frame) {
            const uint32_t gw = 640U, gh = 480U;
            uint32_t *grad = (uint32_t *)malloc((size_t)gw * (size_t)gh * sizeof(uint32_t));
            if (grad == NULL) {
                ui_set_err(err_buf, err_cap, "out of memory generating gradient frame");
                return false;
            }
            for (uint32_t y = 0U; y < gh; y++) {
                uint8_t g = (uint8_t)((y * 255U) / (gh - 1U));
                for (uint32_t x = 0U; x < gw; x++) {
                    uint8_t r = (uint8_t)((x * 255U) / (gw - 1U));
                    uint8_t b = (uint8_t)((((x >> 5) ^ (y >> 5)) & 1U) ? 200U : 48U);
                    grad[y * gw + x] = 0xFF000000U | ((uint32_t)r << 16) |
                                       ((uint32_t)g << 8) | (uint32_t)b;
                }
            }
            uctx->rt->ft_grad_seq++;
            ui_cb_lock_state(uctx);
            (void)api->vme_framethrower_set_video_frame(uctx->board, grad, gw, gh,
                                                        uctx->rt->ft_grad_seq);
            ui_cb_unlock_state(uctx);
            free(grad);
        }
        snprintf(uctx->mcfg->framethrower_video_in, sizeof(uctx->mcfg->framethrower_video_in),
                 "%s", "gradient");
        return true;
    }

    char open_err[256] = "";
    FtVideoInput *new_vin = ft_video_in_open(s, open_err, sizeof(open_err));
    if (new_vin == NULL) {
        ui_set_err(err_buf, err_cap, open_err[0] != '\0' ? open_err : "failed to open video-in source");
        return false;
    }
    if (uctx->rt->ft_vin != NULL) {
        ft_video_in_close(uctx->rt->ft_vin);
    }
    uctx->rt->ft_vin = new_vin;
    uctx->rt->ft_vin_last_us = emu_mono_ns() / UINT64_C(1000);
    if (api && api->vme_framethrower_set_video_frame) {
        const uint32_t *vrgba = NULL;
        uint32_t vw = 0U, vh = 0U, vseq = 0U;
        if (ft_video_in_poll(new_vin, 0U, &vrgba, &vw, &vh, &vseq)) {
            ui_cb_lock_state(uctx);
            (void)api->vme_framethrower_set_video_frame(uctx->board, vrgba, vw, vh, vseq);
            ui_cb_unlock_state(uctx);
        }
    }
    snprintf(uctx->mcfg->framethrower_video_in, sizeof(uctx->mcfg->framethrower_video_in),
             "%.511s", s);
    return true;
}

static bool ui_cb_reconfigure_ft_video_out(void *ctx, const char *spec,
                                           char *err_buf, size_t err_cap) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !uctx->rt || !uctx->mcfg) {
        ui_set_err(err_buf, err_cap, "runtime unavailable");
        return false;
    }
    const char *s = (spec != NULL) ? spec : "";
    if (uctx->rt->ft_vout != NULL) {
        ft_video_out_close(uctx->rt->ft_vout);
        uctx->rt->ft_vout = NULL;
    }
    if (s[0] == '\0') {
        uctx->mcfg->framethrower_video_out[0] = '\0';
        return true;
    }
    char open_err[256] = "";
    FtVideoOut *new_vout = ft_video_out_open(s, 30U, open_err, sizeof(open_err));
    if (new_vout == NULL) {
        ui_set_err(err_buf, err_cap, open_err[0] != '\0' ? open_err : "failed to open video-out stream");
        return false;
    }
    uctx->rt->ft_vout = new_vout;
    snprintf(uctx->mcfg->framethrower_video_out, sizeof(uctx->mcfg->framethrower_video_out),
             "%.511s", s);
    return true;
}

static bool ui_cb_get_ft_status(void *ctx, FrameThrowerStatus *out) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !out || !uctx->board || !uctx->core_loader || !uctx->core_loader->api ||
        !uctx->core_loader->api->vme_framethrower_get_status) {
        return false;
    }
    ui_cb_lock_state(uctx);
    bool ok = uctx->core_loader->api->vme_framethrower_get_status(uctx->board, out);
    ui_cb_unlock_state(uctx);
    return ok;
}

static uint16_t ui_cb_get_ft_video_in_bound_port(void *ctx) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !uctx->rt || !uctx->rt->ft_vin) {
        return 0U;
    }
    return ft_video_in_bound_port(uctx->rt->ft_vin);
}

static bool ui_cb_is_ft_video_out_active(void *ctx) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    return (uctx != NULL && uctx->rt != NULL && uctx->rt->ft_vout != NULL);
}

static void ui_cb_toggle_color_monitor(void *ctx) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !uctx->board) {
        return;
    }
    uint32_t ft_head = 0U;
    if (uctx->core_loader && uctx->core_loader->api && uctx->board->vme) {
        ft_head = main_find_vme_head_by_kind(uctx->core_loader->api, uctx->board->vme,
                                             VME_CARD_FRAMETHROWER);
    }
    bool vis = sdl_console_is_color_head_visible(&uctx->board->console, ft_head);
    sdl_console_set_color_head_visible(&uctx->board->console, ft_head, !vis);
}

static bool ui_cb_save_color_screenshot(void *ctx, const char *path,
                                        char *err_buf, size_t err_cap) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !path || path[0] == '\0') {
        ui_set_err(err_buf, err_cap, "invalid arguments");
        return false;
    }
    uint32_t w = 0U, h = 0U;
    ui_cb_lock_state(uctx);
    uint32_t ft_head = 0U;
    if (uctx->core_loader && uctx->core_loader->api && uctx->board && uctx->board->vme) {
        ft_head = main_find_vme_head_by_kind(uctx->core_loader->api, uctx->board->vme,
                                             VME_CARD_FRAMETHROWER);
    }
    bool has_dim = main_video_rec_color_render(uctx, ft_head, NULL, &w, &h, 0U);
    if (!has_dim || w == 0U || h == 0U || w > 4096U || h > 4096U) {
        ui_cb_unlock_state(uctx);
        ui_set_err(err_buf, err_cap, "color display not active");
        return false;
    }
    size_t npx = (size_t)w * (size_t)h;
    uint32_t *argb = (uint32_t *)malloc(npx * sizeof(uint32_t));
    if (argb == NULL) {
        ui_cb_unlock_state(uctx);
        ui_set_err(err_buf, err_cap, "out of memory");
        return false;
    }
    bool rendered = main_video_rec_color_render(uctx, ft_head, argb, &w, &h, (uint32_t)npx);
    ui_cb_unlock_state(uctx);
    if (!rendered) {
        free(argb);
        ui_set_err(err_buf, err_cap, "failed to render color framebuffer");
        return false;
    }
    FILE *fp = fopen(path, "wb");
    if (fp == NULL) {
        free(argb);
        ui_set_err(err_buf, err_cap, "failed to open output PPM file");
        return false;
    }
    fprintf(fp, "P6\n%u %u\n255\n", w, h);
    uint8_t *row = (uint8_t *)malloc((size_t)w * 3U);
    bool ok = (row != NULL);
    if (ok) {
        for (uint32_t y = 0U; y < h; y++) {
            const uint32_t *src = argb + (size_t)y * (size_t)w;
            for (uint32_t x = 0U; x < w; x++) {
                uint32_t p = src[x];
                row[x * 3U + 0U] = (uint8_t)((p >> 16) & 0xFFU);
                row[x * 3U + 1U] = (uint8_t)((p >> 8) & 0xFFU);
                row[x * 3U + 2U] = (uint8_t)(p & 0xFFU);
            }
            if (fwrite(row, 1U, (size_t)w * 3U, fp) != (size_t)w * 3U) {
                ok = false;
                break;
            }
        }
        free(row);
    }
    if (fclose(fp) != 0) {
        ok = false;
    }
    free(argb);
    if (!ok) {
        ui_set_err(err_buf, err_cap, "failed writing color PPM file");
        return false;
    }
    return true;
}

static void ui_cb_emit_slb_packet(void *ctx, uint16_t slb_packet) {
    MainUiCtx *uctx = (MainUiCtx *)ctx;
    if (!uctx || !uctx->board) {
        return;
    }
    if (uctx->input_ctx != NULL) {
        main_input_on_key(uctx->input_ctx, &uctx->board->console, slb_packet);
        if (uctx->rt != NULL) {
            emu_cond_broadcast(&uctx->rt->wake_cv);
        }
        return;
    }
    if (uctx->core_loader && uctx->core_loader->api) {
        ui_cb_lock_state(uctx);
        uctx->core_loader->api->console_hw_push_key(&uctx->board->console, slb_packet);
        uctx->board->dma_service_pending |= 0x01U;
        ui_cb_unlock_state(uctx);
    }
}

int main(int argc, char **argv) {
    EmuCliConfig cfg;
    bool show_help = false;

    if (!parse_args(argc, argv, &cfg, &show_help)) {
        print_usage(argv[0]);
        return 1;
    }
    if (show_help) {
        print_usage(argv[0]);
        return 0;
    }
    if (cfg.list_keymaps) {
        print_keymaps_list();
        return 0;
    }
    if (cfg.eth_list_ifs) {
        print_eth_ifs_list();
        return 0;
    }

    EmuMachineConfig mcfg;
    emu_machine_config_init_defaults(&mcfg);

    MerlinBoard *board = (MerlinBoard *)emu_aligned_alloc(4096U, sizeof(*board));
    IvoryMem *mem = (IvoryMem *)emu_aligned_alloc(4096U, sizeof(*mem));
    IvoryCpu *cpu = (IvoryCpu *)emu_aligned_alloc(4096U, sizeof(*cpu));
    if (!board || !mem || !cpu) {
        fprintf(stderr, "error: out of memory allocating page-aligned emulator state\n");
        emu_aligned_free(cpu);
        emu_aligned_free(mem);
        emu_aligned_free(board);
        return 1;
    }

    int exit_code = 0;
    bool core_ready = false;
    bool board_initialized = false;
    bool mem_ready = false;
    bool ckpts_ready = false;
    bool sdl_opened = false;
    bool unconfigured = false;
    bool cpu_mlocked = false;
    bool mem_mlocked = false;
    bool board_mlocked = false;
    MainEthBackends eth_backends;
    memset(&eth_backends, 0, sizeof(eth_backends));
    PvRpcHost *pv_rpc_host = NULL;
    EmuScriptCtx *script_ctx = NULL;
    UiWorkbench *ui_wb = NULL;
    Xl1200Audio *audio = NULL;
    uint32_t *color_rgba[SDL_CONSOLE_MAX_COLOR_HEADS];
    size_t color_rgba_cap[SDL_CONSOLE_MAX_COLOR_HEADS];
    memset(color_rgba, 0, sizeof(color_rgba));
    memset(color_rgba_cap, 0, sizeof(color_rgba_cap));

    IvoryCoreLoader core_loader;
    memset(&core_loader, 0, sizeof(core_loader));
    IvoryCheckpointStore ckpts;
    memset(&ckpts, 0, sizeof(ckpts));
    Xl1200SerialHost serial_host;
    serial_host_init(&serial_host);
    DebugCtlServer dbg;
    debug_ctl_init(&dbg);
    dbg.core = &core_loader;
    dbg.ckpts = &ckpts;
    dbg.serial_host = &serial_host;

    if (cfg.mlock_state) {
        bool ok_cpu = emu_mlock(cpu, sizeof(*cpu));
        if (ok_cpu) {
            cpu_mlocked = true;
        }
        bool ok_mem = emu_mlock(mem, sizeof(*mem));
        if (ok_mem) {
            mem_mlocked = true;
        }
        bool ok_board = emu_mlock(board, sizeof(*board));
        if (ok_board) {
            board_mlocked = true;
        }
        if (ok_cpu && ok_mem && ok_board) {
            dbg.state_mlocked = true;
        } else {
            fprintf(stderr, "warning: --mlock-state failed; continuing unlocked\n");
            if (board_mlocked) { (void)emu_munlock(board, sizeof(*board)); board_mlocked = false; }
            if (mem_mlocked) { (void)emu_munlock(mem, sizeof(*mem)); mem_mlocked = false; }
            if (cpu_mlocked) { (void)emu_munlock(cpu, sizeof(*cpu)); cpu_mlocked = false; }
            dbg.state_mlocked = false;
        }
    }

    char core_err[256];
    memset(core_err, 0, sizeof(core_err));
    {
        IvoryStatus st = ivory_core_loader_open(&core_loader, cfg.core_so_path,
                                                core_err, sizeof(core_err));
        if (st != IVORY_OK || !core_loader.api) {
            fprintf(stderr, "error: failed to load %s: %s\n",
                    IVORY_CORE_FILENAME,
                    core_err[0] != '\0' ? core_err : debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        core_ready = true;
    }
    const IvoryCoreApi *api = core_loader.api;

    /* Create s7 scripting & configuration engine on Main Thread */
    uint64_t sync_step_ceiling = UINT64_MAX;
    uint32_t sync_pending_hooks = 0U;
    MainScriptCtx sctx;
    memset(&sctx, 0, sizeof(sctx));
    sctx.core_loader = &core_loader;
    sctx.cpu = cpu;
    sctx.mem = mem;
    sctx.board = board;
    sctx.dbg = &dbg;
    sctx.rt = NULL;
    sctx.break_vma = cfg.break_vma;
    sctx.has_break = cfg.has_break;
    sctx.sdl_opened = false;

    EmuScriptHost shost;
    memset(&shost, 0, sizeof(shost));
    shost.cfg = &mcfg;
    shost.cpu = cpu;
    shost.board = board;
    shost.mem = mem;
    shost.dbg = &dbg;
    shost.get_api = script_cb_get_api;
    shost.lock_state = script_cb_lock_state;
    shost.unlock_state = script_cb_unlock_state;
    shost.is_running = script_cb_is_running;
    shost.set_paused = script_cb_set_paused;
    shost.request_wake = script_cb_request_wake;
    shost.request_quit = script_cb_request_quit;
    shost.run_sync_steps = script_cb_run_sync_steps;
    shost.script_step_ceiling = &sync_step_ceiling;
    shost.pending_hooks = &sync_pending_hooks;
    shost.host_ctx = &sctx;

    {
        char sc_err[512];
        memset(sc_err, 0, sizeof(sc_err));
        script_ctx = emu_script_create(&shost, sc_err, sizeof(sc_err));
        if (!script_ctx) {
            fprintf(stderr, "error: failed to initialize s7 scripting engine: %s\n",
                    sc_err[0] != '\0' ? sc_err : "unknown error");
            exit_code = 1;
            goto cleanup;
        }
        dbg.cfg = &mcfg;
        dbg.script_ctx = script_ctx;
    }

    /* Startup Precedence: --config <file.scm>, else argc==1 default xl1200.scm discovery */
    if (cfg.config_path) {
        char sc_err[512];
        memset(sc_err, 0, sizeof(sc_err));
        snprintf(shost.active_config_path, sizeof(shost.active_config_path), "%s", cfg.config_path);
        if (!emu_script_eval_file(script_ctx, cfg.config_path, sc_err, sizeof(sc_err))) {
            fprintf(stderr, "error: failed to load config '%s': %s\n",
                    cfg.config_path, sc_err[0] != '\0' ? sc_err : "unknown error");
            exit_code = 1;
            goto cleanup;
        }
    } else if (argc == 1) {
        char default_cfg[512];
        if (find_default_config_scm(default_cfg, sizeof(default_cfg))) {
            char sc_err[512];
            memset(sc_err, 0, sizeof(sc_err));
            snprintf(shost.active_config_path, sizeof(shost.active_config_path), "%s", default_cfg);
            if (!emu_script_eval_file(script_ctx, default_cfg, sc_err, sizeof(sc_err))) {
                fprintf(stderr, "error: failed to load default config '%s': %s\n",
                        default_cfg, sc_err[0] != '\0' ? sc_err : "unknown error");
                exit_code = 1;
                goto cleanup;
            }
        } else if (!cfg.headless) {
            unconfigured = true;
            dbg.paused = true;
        }
    }

    /* Apply explicit CLI overrides on top of (define-machine ...) */
    apply_cli_overrides_to_machine_cfg(&mcfg, &cfg);

    /* Auto-load drop-in user action scripts ONLY in interactive GUI mode or explicit opt-in */
    if (!cfg.headless || cfg.load_user_actions) {
        char act_err[512] = "";
        if (!emu_script_load_action_scripts(script_ctx, act_err, sizeof(act_err)) &&
            act_err[0] != '\0') {
            fprintf(stderr, "warning: action-scripts load error: %s\n", act_err);
        }
    }

    if (mcfg.color_primary && !mcfg.vme_framethrower) {
        fprintf(stderr,
                "error: --color-primary requires --color framethrower "
                "(primary CCU console is supported on FrameThrower only)\n");
        exit_code = 1;
        goto cleanup;
    }

    if (mcfg.rom_path[0] == '\0' && mcfg.kernel_path[0] == '\0' && mcfg.snapshot_path[0] == '\0') {
        if (!cfg.headless && argc == 1) {
            unconfigured = true;
            dbg.paused = true;
        } else {
            fprintf(stderr, "error: specify at least --rom, --kernel, --load, or --config\n");
            print_usage(argv[0]);
            exit_code = 1;
            goto cleanup;
        }
    }

    /* GUI sessions start powered off: the window, workbench and Machine Setup
     * come up first and the firmware is only loaded when the user presses
     * Power On. Headless, puppet, script and --autostart runs boot at once. */
    {
        bool puppet_requested = (cfg.puppet_inline != NULL) || (cfg.puppet_file != NULL) ||
                                cfg.puppet_stdio;
        bool auto_run = cfg.headless || puppet_requested || cfg.num_scripts > 0U ||
                        cfg.num_evals > 0U || cfg.has_steps || mcfg.autostart;
        if (mcfg.snapshot_path[0] != '\0') {
            /* A restored snapshot is already powered on; keep it paused in the GUI. */
            if (!auto_run) {
                dbg.paused = true;
            }
        } else if (unconfigured || !auto_run) {
            dbg.powered_off = true;
            dbg.paused = true;
        }
    }

    dbg.mouse_capture_mode = mcfg.mouse_capture;
    dbg.overscan_trim = mcfg.overscan_trim;
    dbg.idle_yield_enabled = mcfg.idle_yield;

    MainInputCtx input_ctx;
    input_ctx.core = &core_loader;
    input_ctx.ckpts = &ckpts;
    input_ctx.cpu = cpu;
    input_ctx.board = board;
    input_ctx.rt = NULL;

    /* Ignore SIGPIPE on POSIX; install clean stop handlers for IPC teardown */
#if defined(_WIN32)
    (void)SetConsoleCtrlHandler(handle_win_ctrl, TRUE);
    (void)signal(SIGINT, handle_stop_signal);
    (void)signal(SIGTERM, handle_stop_signal);
#else
    (void)signal(SIGPIPE, SIG_IGN);
    {
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = handle_stop_signal;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = 0;
        (void)sigaction(SIGINT, &sa, NULL);
        (void)sigaction(SIGTERM, &sa, NULL);
    }
#endif

    api->merlin_init(board, cfg.headless);
    board_initialized = true;
    board->console.cpu_paused = dbg.paused;
    main_apply_identity_and_nvram(api, board, &mcfg);

    {
        char vme_err[256];
        memset(vme_err, 0, sizeof(vme_err));
        if (!main_sync_vme_cards(api, board, &mcfg, vme_err, sizeof(vme_err))) {
            fprintf(stderr, "error: %s\n", vme_err[0] ? vme_err : "failed to attach VME cards");
            exit_code = 1;
            goto cleanup;
        }
        if (mcfg.vme_framethrower) {
            uint32_t raw_fbase = (mcfg.framethrower_base_addr != VME_FRAMETHROWER_BASE_DEFAULT)
                                     ? mcfg.framethrower_base_addr
                                     : (mcfg.vme_univision ? VME_FRAMETHROWER_BASE_DEFAULT
                                                           : mcfg.color_base_addr);
            uint32_t fbase = (raw_fbase == VME_FRAMETHROWER_BASE_DEFAULT)
                                 ? (mcfg.color_primary ? VME_FRAMETHROWER_CCU_BASE
                                                       : VME_FRAMETHROWER_DEFAULT_BASE)
                                 : raw_fbase;
            uint32_t eff_boards = (mcfg.framethrower_boards == VME_FRAMETHROWER_BOARDS_1) ? 1U :
                                  (mcfg.framethrower_boards == VME_FRAMETHROWER_BOARDS_4) ? 4U :
                                  (mcfg.color_primary ? 1U : 4U);
            const char *ft_mode_str = "lle";
            printf("VME: Symbolics FrameThrower at 0x%08X (%u-board, %s, mode=%s%s%s)\n",
                   fbase, eff_boards,
                   mcfg.color_primary ? "CCU primary console" : "secondary color monitor",
                   ft_mode_str,
                   mcfg.framethrower_strict ? ", strict" : "",
                   mcfg.framethrower_fpu ? ", fpu" : "");
        }
        if (mcfg.vme_univision) {
            uint32_t uw = mcfg.univision_width ? mcfg.univision_width : UNIVISION_DEFAULT_WIDTH;
            uint32_t uh = mcfg.univision_height ? mcfg.univision_height : UNIVISION_DEFAULT_HEIGHT;
            uint32_t ubase = (mcfg.univision_base_addr != UINT32_C(0xFFFFFFFF))
                                 ? mcfg.univision_base_addr
                                 : ((!mcfg.vme_framethrower &&
                                     mcfg.color_base_addr != UINT32_C(0xFFFFFFFF))
                                        ? mcfg.color_base_addr
                                        : VME_UNIVISION_DEFAULT_BASE);
            printf("VME: Univision UDC-3400 at 0x%08X (%ux%u, 32-bit default)\n",
                   ubase, (unsigned)uw, (unsigned)uh);
        }
        if (mcfg.vme_ivpv) {
            printf("VME: IVPV Paravirtual at 0x%08X%s%s\n",
                   VME_IVPV_DEFAULT_BASE,
                   mcfg.pv_host_dir[0] ? " HOST:=" : "",
                   mcfg.pv_host_dir[0] ? mcfg.pv_host_dir : "");
        }
        if (mcfg.vme_ivfb) {
            uint32_t nh = (mcfg.ivfb_heads >= 1U && mcfg.ivfb_heads <= VME_IVFB_MAX_HEADS)
                              ? mcfg.ivfb_heads
                              : 1U;
            printf("VME: IVFB Linear Color at 0x%08X (%u head%s)\n",
                   VME_IVFB_DEFAULT_BASE, nh, (nh == 1U) ? "" : "s");
        }
    }

    if (mcfg.serial_a[0] != '\0') {
        char serr[256] = {0};
        if (!serial_host_configure(&serial_host, 0U, mcfg.serial_a, serr, sizeof(serr))) {
            fprintf(stderr, "error: failed to configure serial Ch.A '%s': %s\n",
                    mcfg.serial_a, serr[0] != '\0' ? serr : "unknown error");
            exit_code = 1;
            goto cleanup;
        }
    }
    if (mcfg.serial_b[0] != '\0') {
        char serr[256] = {0};
        if (!serial_host_configure(&serial_host, 1U, mcfg.serial_b, serr, sizeof(serr))) {
            fprintf(stderr, "error: failed to configure serial Ch.B '%s': %s\n",
                    mcfg.serial_b, serr[0] != '\0' ? serr : "unknown error");
            exit_code = 1;
            goto cleanup;
        }
    }
    if (mcfg.serial_console[0] != '\0') {
        char serr[256] = {0};
        if (!serial_host_configure(&serial_host, XL1200_SERIAL_CH_CONSOLE,
                                   mcfg.serial_console, serr, sizeof(serr))) {
            fprintf(stderr, "error: failed to configure console serial '%s': %s\n",
                    mcfg.serial_console, serr[0] != '\0' ? serr : "unknown error");
            exit_code = 1;
            goto cleanup;
        }
    }
    if (mcfg.io_boards >= 2U) {
        if (mcfg.serial_io1_a[0] != '\0') {
            char serr[256] = {0};
            if (!serial_host_configure(&serial_host, 3U, mcfg.serial_io1_a, serr, sizeof(serr))) {
                fprintf(stderr, "error: failed to configure IO1 serial Ch.A '%s': %s\n",
                        mcfg.serial_io1_a, serr[0] != '\0' ? serr : "unknown error");
                exit_code = 1;
                goto cleanup;
            }
        }
        if (mcfg.serial_io1_b[0] != '\0') {
            char serr[256] = {0};
            if (!serial_host_configure(&serial_host, 4U, mcfg.serial_io1_b, serr, sizeof(serr))) {
                fprintf(stderr, "error: failed to configure IO1 serial Ch.B '%s': %s\n",
                        mcfg.serial_io1_b, serr[0] != '\0' ? serr : "unknown error");
                exit_code = 1;
                goto cleanup;
            }
        }
    }
    if (mcfg.io_boards >= 3U) {
        if (mcfg.serial_io2_a[0] != '\0') {
            char serr[256] = {0};
            if (!serial_host_configure(&serial_host, 5U, mcfg.serial_io2_a, serr, sizeof(serr))) {
                fprintf(stderr, "error: failed to configure IO2 serial Ch.A '%s': %s\n",
                        mcfg.serial_io2_a, serr[0] != '\0' ? serr : "unknown error");
                exit_code = 1;
                goto cleanup;
            }
        }
        if (mcfg.serial_io2_b[0] != '\0') {
            char serr[256] = {0};
            if (!serial_host_configure(&serial_host, 6U, mcfg.serial_io2_b, serr, sizeof(serr))) {
                fprintf(stderr, "error: failed to configure IO2 serial Ch.B '%s': %s\n",
                        mcfg.serial_io2_b, serr[0] != '\0' ? serr : "unknown error");
                exit_code = 1;
                goto cleanup;
            }
        }
    }
    if (api->console_hw_set_serial_callbacks) {
        Xl1200SerialCallbacks scb;
        serial_host_fill_callbacks(&serial_host, &scb);
        api->console_hw_set_serial_callbacks(&board->console, &scb);
    }
    {
        Xl1200SerialExtCallbacks ext_cb;
        serial_host_fill_ext_callbacks(&serial_host, &ext_cb);
        merlin_set_serial_ext_callbacks(board, &ext_cb);
    }

    main_apply_overscan_config(&board->console, mcfg.overscan_trim);
    sdl_console_set_keymap(&board->console, mcfg.keymap_id);
    board->console.input_sink.ctx = &input_ctx;
    board->console.input_sink.on_key = main_input_on_key;
    board->console.input_sink.on_mouse = main_input_on_mouse;
    if (cfg.no_status_bar) {
        board->console.status_bar_enabled = false;
    }

    if (mcfg.net_mode != ETH_BACKEND_NONE ||
        (mcfg.io_boards >= 2U && (mcfg.extra_net[0].net_mode != ETH_BACKEND_NONE || mcfg.extra_net[0].has_custom_mac)) ||
        (mcfg.io_boards >= 3U && (mcfg.extra_net[1].net_mode != ETH_BACKEND_NONE || mcfg.extra_net[1].has_custom_mac))) {
        char net_err[256];
        memset(net_err, 0, sizeof(net_err));
        if (!main_eth_open_from_cfg(api, board, &mcfg,
                                    cfg.eth_hostfwds, cfg.num_eth_hostfwds,
                                    &eth_backends, net_err, sizeof(net_err))) {
            fprintf(stderr, "error: failed to initialize Ethernet backend (%s)\n",
                    net_err[0] != '\0' ? net_err : "unknown error");
            exit_code = 1;
            goto cleanup;
        }
    }

    for (uint8_t tid = 0U; tid < (uint8_t)EMU_MACHINE_MAX_SCSI; tid++) {
        const EmuMachineScsiCfg *sc = &mcfg.scsi[tid];
        if (sc->kind == SCSI_DEV_NONE || sc->path[0] == '\0') {
            continue;
        }
        IvoryStatus st = IVORY_ERR_INVALID_ARG;
        if (sc->kind == SCSI_DEV_DISK) {
            if (sc->overlay_enabled) {
                const char *ovl = (sc->overlay_path[0] != '\0') ? sc->overlay_path : NULL;
                st = api->scsi_wd33c93_attach_disk_overlay(&board->scsi, tid, sc->path, ovl);
            } else {
                st = api->scsi_wd33c93_attach_disk(&board->scsi, tid, sc->path, sc->read_only);
            }
        } else if (sc->kind == SCSI_DEV_CDROM) {
            st = api->scsi_wd33c93_attach_cdrom(&board->scsi, tid, sc->path);
        } else if (sc->kind == SCSI_DEV_TAPE) {
            st = api->scsi_wd33c93_attach_tape(&board->scsi, tid, sc->path, sc->read_only);
        }
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to attach SCSI target %u '%s' (status %d: %s)\n",
                    (unsigned)tid, sc->path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        snprintf(dbg.scsi_base_paths[tid], sizeof(dbg.scsi_base_paths[tid]), "%s", sc->path);
        if (sc->overlay_enabled && sc->overlay_path[0] != '\0') {
            snprintf(dbg.scsi_overlay_paths[tid], sizeof(dbg.scsi_overlay_paths[tid]),
                     "%s", sc->overlay_path);
        } else {
            dbg.scsi_overlay_paths[tid][0] = '\0';
        }
        if (sc->kind == SCSI_DEV_CDROM || sc->kind == SCSI_DEV_TAPE) {
            sdl_console_set_media_label(&board->console, tid, sc->path);
        }
    }

    /* Enable secondary Merlin I/O boards (Slots 1 & 2) and attach ESDI / IO1 disks */
    {
        uint32_t nb = (mcfg.io_boards >= 1U && mcfg.io_boards <= EMU_MACHINE_MAX_IO_BOARDS)
                          ? mcfg.io_boards
                          : 1U;
        if (api->merlin_io_enable_slot) {
            if (nb >= 2U) {
                IvoryStatus ist = api->merlin_io_enable_slot(board, 1U, true);
                if (ist != IVORY_OK) {
                    fprintf(stderr, "error: failed to enable Merlin I/O Board #1 (status %d)\n",
                            (int)ist);
                    exit_code = 1;
                    goto cleanup;
                }
            }
            if (nb >= 3U) {
                IvoryStatus ist = api->merlin_io_enable_slot(board, 2U, true);
                if (ist != IVORY_OK) {
                    fprintf(stderr, "error: failed to enable Merlin I/O Board #2 (status %d)\n",
                            (int)ist);
                    exit_code = 1;
                    goto cleanup;
                }
            }
            if (api->merlin_io_set_serial_callbacks) {
                Xl1200SerialCallbacks scb;
                Xl1200SerialExtCallbacks ext_cb;
                serial_host_fill_callbacks(&serial_host, &scb);
                serial_host_fill_ext_callbacks(&serial_host, &ext_cb);
                if (nb >= 2U) {
                    api->merlin_io_set_serial_callbacks(board, 1U, &scb, &ext_cb);
                }
                if (nb >= 3U) {
                    api->merlin_io_set_serial_callbacks(board, 2U, &scb, &ext_cb);
                }
            }
        }
        for (uint8_t i = 0U; i < (uint8_t)EMU_MACHINE_MAX_ESDI; i++) {
            const EmuMachineScsiCfg *ec = &mcfg.esdi[i];
            if (ec->kind == SCSI_DEV_NONE || ec->path[0] == '\0') {
                continue;
            }
            IvoryStatus st = IVORY_ERR_INVALID_ARG;
            if (ec->overlay_enabled && api->merlin_esdi_attach_disk_overlay) {
                const char *ovl = (ec->overlay_path[0] != '\0') ? ec->overlay_path : NULL;
                st = api->merlin_esdi_attach_disk_overlay(board, 0U, 0U,
                                                          (uint8_t)(i + 1U), ec->path, ovl);
            } else if (api->merlin_esdi_attach_disk) {
                st = api->merlin_esdi_attach_disk(board, 0U, 0U,
                                                  (uint8_t)(i + 1U), ec->path, ec->read_only);
            }
            if (st != IVORY_OK) {
                fprintf(stderr, "error: failed to attach ESDI drive %u '%s' (status %d: %s)\n",
                        (unsigned)(i + 1U), ec->path, (int)st, debug_ctl_status_name(st));
                exit_code = 1;
                goto cleanup;
            }
        }
        if (nb >= 2U) {
            for (uint8_t tid = 0U; tid < (uint8_t)EMU_MACHINE_MAX_SCSI; tid++) {
                const EmuMachineScsiCfg *sc = &mcfg.io1_scsi[tid];
                if (sc->kind == SCSI_DEV_NONE || sc->path[0] == '\0') {
                    continue;
                }
                IvoryStatus st = IVORY_ERR_INVALID_ARG;
                if (sc->overlay_enabled && api->merlin_io_attach_scsi_disk_overlay) {
                    const char *ovl = (sc->overlay_path[0] != '\0') ? sc->overlay_path : NULL;
                    st = api->merlin_io_attach_scsi_disk_overlay(board, 1U, tid, sc->path, ovl);
                } else if (api->merlin_io_attach_scsi_disk) {
                    st = api->merlin_io_attach_scsi_disk(board, 1U, tid, sc->path, sc->read_only);
                }
                if (st != IVORY_OK) {
                    fprintf(stderr, "error: failed to attach IO1 SCSI target %u '%s' (status %d: %s)\n",
                            (unsigned)tid, sc->path, (int)st, debug_ctl_status_name(st));
                    exit_code = 1;
                    goto cleanup;
                }
            }
            for (uint8_t i = 0U; i < (uint8_t)EMU_MACHINE_MAX_ESDI; i++) {
                const EmuMachineScsiCfg *ec = &mcfg.io1_esdi[i];
                if (ec->kind == SCSI_DEV_NONE || ec->path[0] == '\0') {
                    continue;
                }
                IvoryStatus st = IVORY_ERR_INVALID_ARG;
                if (ec->overlay_enabled && api->merlin_esdi_attach_disk_overlay) {
                    const char *ovl = (ec->overlay_path[0] != '\0') ? ec->overlay_path : NULL;
                    st = api->merlin_esdi_attach_disk_overlay(board, 1U, 0U,
                                                              (uint8_t)(i + 1U), ec->path, ovl);
                } else if (api->merlin_esdi_attach_disk) {
                    st = api->merlin_esdi_attach_disk(board, 1U, 0U,
                                                      (uint8_t)(i + 1U), ec->path, ec->read_only);
                }
                if (st != IVORY_OK) {
                    fprintf(stderr, "error: failed to attach IO1 ESDI drive %u '%s' (status %d: %s)\n",
                            (unsigned)(i + 1U), ec->path, (int)st, debug_ctl_status_name(st));
                    exit_code = 1;
                    goto cleanup;
                }
            }
        }
    }

    {
        uint32_t ram_words = (mcfg.ram_mw > 0U && mcfg.ram_mw <= IVORY_MERLIN_MAX_TOTAL_RAM_MW)
                                 ? (mcfg.ram_mw * UINT32_C(1048576))
                                 : IVORY_EMU_DEFAULT_RAM_WORDS;
        IvoryStatus st = api->ivory_mem_init(mem, ram_words, board);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: ivory_mem_init failed (status %d: %s)\n",
                    (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        mem_ready = true;
        print_ram_bank_split(mem, board);
    }

    {
        IvoryStatus st = ivory_ckpt_init(&ckpts, mem->ram_words, mem->vram_words);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: ivory_ckpt_init failed (status %d: %s)\n",
                    (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        ivory_ckpt_configure(&ckpts, mcfg.ckpt_max, mcfg.ckpt_ttl, mcfg.ckpt_interval);
        ckpts_ready = true;
    }

    api->ivory_boot_comm_init_xl1200(mem);

    uint32_t entry_vma = 0U;
    bool have_entry = false;

    if (!dbg.powered_off && mcfg.rom_path[0] != '\0') {
        IfepImage rom_img;
        IvoryStatus st = ifep_load_rom_files(mcfg.rom_path, mcfg.rom_hi_path, &rom_img);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to load ROM '%s' (status %d: %s)\n",
                    mcfg.rom_path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        print_ifep_summary("ROM", mcfg.rom_path, &rom_img);
        if (mcfg.rom_hi_path[0] != '\0') {
            printf("ROM high chip: %s\n", mcfg.rom_hi_path);
        }
        st = ifep_install(&rom_img, mem);
        entry_vma = rom_img.entry_vma;
        have_entry = true;
        ifep_free(&rom_img);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to install ROM '%s' (status %d: %s)\n",
                    mcfg.rom_path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
    }

    if (!dbg.powered_off && mcfg.kernel_path[0] != '\0') {
        IfepImage kernel_img;
        IvoryStatus st = ifep_load_file(mcfg.kernel_path, &kernel_img);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to load kernel '%s' (status %d: %s)\n",
                    mcfg.kernel_path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        print_ifep_summary("Kernel", mcfg.kernel_path, &kernel_img);
        st = ifep_install(&kernel_img, mem);
        if (!have_entry) {
            entry_vma = kernel_img.entry_vma;
            have_entry = true;
        }
        ifep_free(&kernel_img);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to install kernel '%s' (status %d: %s)\n",
                    mcfg.kernel_path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
    }

    dbg.boot_rom_path = (mcfg.rom_path[0] != '\0') ? mcfg.rom_path : NULL;
    dbg.boot_rom_hi_path = (mcfg.rom_hi_path[0] != '\0') ? mcfg.rom_hi_path : NULL;
    dbg.boot_kernel_path = (mcfg.kernel_path[0] != '\0') ? mcfg.kernel_path : NULL;
    dbg.boot_entry_vma = have_entry ? entry_vma : 0U;
    if (dbg.powered_off) {
        printf("Machine is powered off: configure it in Machine Setup, then press Power On.\n");
        fflush(stdout);
    }

    api->ivory_cpu_init(cpu, mem);
    api->ivory_cpu_reset(cpu, entry_vma);
    cpu->trace_enabled = cfg.trace;

    if (mcfg.snapshot_path[0] != '\0') {
        IvoryStatus st = ivory_snap_load_file(mcfg.snapshot_path, cpu, mem, board, &ckpts, api);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to load snapshot '%s' (status %d: %s)\n",
                    mcfg.snapshot_path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        board->console.input_sink.ctx = &input_ctx;
        board->console.input_sink.on_key = main_input_on_key;
        board->console.input_sink.on_mouse = main_input_on_mouse;
        main_apply_overscan_config(&board->console, mcfg.overscan_trim);
        if (cfg.trace) {
            cpu->trace_enabled = true;
        }
        printf("Snapshot: %s (instr=%" PRIu64 " pc=%s:0x%08X)\n",
               mcfg.snapshot_path, cpu->instr_count,
               pc_phase_name(cpu), (uint32_t)cpu->pc.q.pointer);
        fflush(stdout);
    }

    MainPvHostCtx pv_host_ctx;
    memset(&pv_host_ctx, 0, sizeof(pv_host_ctx));
    pv_host_ctx.core = &core_loader;
    pv_host_ctx.cpu = cpu;
    pv_host_ctx.mem = mem;
    pv_host_ctx.board = board;
    pv_host_ctx.rt = NULL;
    pv_host_ctx.sdl_opened = false;

    MainUiCtx ui_ctx;
    memset(&ui_ctx, 0, sizeof(ui_ctx));
    ui_ctx.mcfg = &mcfg;
    ui_ctx.cli = &cfg;
    ui_ctx.script_ctx = &script_ctx;
    ui_ctx.serial_host = &serial_host;
    ui_ctx.core_loader = &core_loader;
    ui_ctx.ckpts = &ckpts;
    ui_ctx.cpu = cpu;
    ui_ctx.mem = mem;
    ui_ctx.board = board;
    ui_ctx.dbg = &dbg;
    ui_ctx.input_ctx = &input_ctx;
    ui_ctx.eth_backends = &eth_backends;
    ui_ctx.pv_rpc_host = &pv_rpc_host;
    ui_ctx.pv_host_ctx = &pv_host_ctx;
    ui_ctx.sdl_opened_ptr = &sdl_opened;
    ui_ctx.unconfigured = &unconfigured;
    ui_ctx.rt = NULL;
    ui_ctx.lock_depth = 0;
    sctx.lock_depth = &ui_ctx.lock_depth;

    dbg.video_rec.color_render_cb = main_video_rec_color_render;
    dbg.video_rec.color_render_ctx = &ui_ctx;

    if (!cfg.headless) {
        const char *win_title = (mcfg.name[0] != '\0') ? mcfg.name : "Symbolics XL1200 — Ivory Rev 4";
        IvoryStatus st = sdl_console_open(&board->console, win_title);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: sdl_console_open failed (status %d: %s)\n",
                    (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        sdl_opened = true;
        sctx.sdl_opened = true;
        shost.sdl_opened = true;
        pv_host_ctx.sdl_opened = true;
        sdl_console_set_keymap(&board->console, mcfg.keymap_id);
        sdl_console_set_powered_off(&board->console, dbg.powered_off);
        {
            Xl1200PvMouseSink pv_ms;
            memset(&pv_ms, 0, sizeof(pv_ms));
            pv_ms.ctx = &pv_host_ctx;
            pv_ms.is_abs_active = main_pv_is_abs_mouse_active;
            pv_ms.on_abs_mouse = main_pv_on_abs_mouse;
            pv_ms.on_clipboard_update = main_pv_on_clipboard_update;
            sdl_console_set_pv_mouse_sink(&board->console, &pv_ms);
        }
    }

    {
        char pv_err[256];
        memset(pv_err, 0, sizeof(pv_err));
        if (!main_sync_pv_rpc_host(api, board, mem, &dbg, &mcfg,
                                   &pv_rpc_host, &pv_host_ctx,
                                   sdl_opened, pv_err, sizeof(pv_err))) {
            fprintf(stderr, "error: IVPV host RPC init failed: %s\n",
                    pv_err[0] ? pv_err : "unknown error");
            exit_code = 1;
            goto cleanup;
        }
    }

    {
        Xl1200AudioConfig acfg;
        memset(&acfg, 0, sizeof(acfg));
        acfg.enabled = mcfg.audio_enabled;
        acfg.headless = cfg.headless;
        acfg.muted = false;
        acfg.host_volume = (uint8_t)(mcfg.audio_volume <= 100U ? mcfg.audio_volume
                                                               : XL1200_AUDIO_DEFAULT_VOLUME);
        audio = sdl_audio_create(&acfg);
        if (audio) {
            sdl_audio_set_clock_source(audio, &cpu->microsecond_clock);
            Xl1200AudioCallback acb;
            sdl_audio_fill_callback(audio, &acb);
            merlin_set_audio_callback(board, &acb);
            sdl_audio_set_silenced(audio, dbg.paused || dbg.powered_off || cpu->halted);
            dbg.audio_host = audio;
            dbg.video_rec.audio_host = audio;
        }
    }

    if (sdl_opened) {
        UiWorkbenchHost ui_host;
        memset(&ui_host, 0, sizeof(ui_host));
        ui_host.host_ctx = &ui_ctx;
        ui_host.cfg = &mcfg;
        ui_host.active_config_path = shost.active_config_path;
        ui_host.active_config_path_cap = sizeof(shost.active_config_path);
        ui_host.unconfigured = &unconfigured;
        ui_host.script_ctx = &script_ctx;
        ui_host.dbg = &dbg;
        ui_host.serial_host = &serial_host;
        ui_host.audio = audio;
        ui_host.core_loader = &core_loader;
        ui_host.ckpts = &ckpts;
        ui_host.cpu = cpu;
        ui_host.board = board;
        ui_host.mem = mem;
        ui_host.con = &board->console;
        ui_host.cli_has_overscan_trim = cfg.has_overscan_trim;
        ui_host.cli_no_status_bar = cfg.no_status_bar;
        ui_host.lock_state = ui_cb_lock_state;
        ui_host.unlock_state = ui_cb_unlock_state;
        ui_host.request_wake = ui_cb_request_wake;
        ui_host.request_quit = ui_cb_request_quit;
        ui_host.set_paused = ui_cb_set_paused;
        ui_host.apply_identity_and_nvram = ui_cb_apply_identity_and_nvram;
        ui_host.cold_boot_from_cfg = ui_cb_cold_boot_from_cfg;
        ui_host.reload_core = ui_cb_reload_core;
        ui_host.reconfigure_net = ui_cb_reconfigure_net;
        ui_host.save_nvram_now = ui_cb_save_nvram_now;
        ui_host.save_snapshot = ui_cb_save_snapshot;
        ui_host.load_snapshot = ui_cb_load_snapshot;
        ui_host.take_screenshot = ui_cb_take_screenshot;
        ui_host.toggle_video_rec = ui_cb_toggle_video_rec;
        ui_host.save_bug_report = ui_cb_save_bug_report;
        ui_host.reconfigure_ft_video_in = ui_cb_reconfigure_ft_video_in;
        ui_host.reconfigure_ft_video_out = ui_cb_reconfigure_ft_video_out;
        ui_host.get_ft_status = ui_cb_get_ft_status;
        ui_host.get_ft_video_in_bound_port = ui_cb_get_ft_video_in_bound_port;
        ui_host.is_ft_video_out_active = ui_cb_is_ft_video_out_active;
        ui_host.toggle_color_monitor = ui_cb_toggle_color_monitor;
        ui_host.save_color_screenshot = ui_cb_save_color_screenshot;
        ui_host.emit_slb_packet = ui_cb_emit_slb_packet;

        ui_wb = ui_workbench_create(&ui_host);
        if (ui_wb) {
            Xl1200UiOverlay ov;
            memset(&ov, 0, sizeof(ov));
            ui_workbench_fill_overlay(ui_wb, &ov);
            sdl_console_set_overlay(&board->console, &ov);
            if (unconfigured) {
                ui_workbench_open_machine_setup(ui_wb);
            }
        }
    }

    IvoryStatus run_status = IVORY_OK;
    bool puppet_active = (cfg.puppet_inline != NULL) || (cfg.puppet_file != NULL) || cfg.puppet_stdio;
    bool script_batch_mode = cfg.headless && (cfg.num_scripts > 0U || cfg.num_evals > 0U) &&
                             !puppet_active && !cfg.has_steps;
    bool use_realtime = false;
    if (mcfg.clock_pref == EMU_CLOCK_REALTIME) {
        use_realtime = true;
    } else if (mcfg.clock_pref == EMU_CLOCK_DETERMINISTIC) {
        use_realtime = false;
    } else {
        use_realtime = !puppet_active && !cfg.has_steps && !script_batch_mode;
    }

    /* Open live local IPC (AF_UNIX / Win32 Named Pipe) and optional dual-stack TCP */
    if (cfg.debug_sock_path) {
        IvoryStatus st = debug_ctl_open(&dbg, cfg.debug_sock_path);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to open debug IPC '%s' (status %d: %s)\n",
                    cfg.debug_sock_path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        printf("  debug_sock   = %s\n", dbg.sock_path);
        fflush(stdout);
    } else if (!cfg.headless && !cfg.no_debug_sock && mcfg.debug_local && !puppet_active) {
        char auto_sock[DEBUG_CTL_PATH_CAP];
        emu_ipc_default_local_path(emu_pid(), auto_sock, sizeof(auto_sock));
        IvoryStatus st = debug_ctl_open(&dbg, auto_sock);
        if (st == IVORY_OK) {
            printf("  debug_sock   = %s\n", dbg.sock_path);
            fflush(stdout);
        } else {
            fprintf(stderr, "warning: failed to open auto debug IPC '%s' (status %d: %s)\n",
                    auto_sock, (int)st, debug_ctl_status_name(st));
        }
    }

    if (mcfg.debug_tcp[0] != '\0') {
        char tcp_err[256];
        memset(tcp_err, 0, sizeof(tcp_err));
        IvoryStatus st = debug_ctl_open_tcp(&dbg, mcfg.debug_tcp, tcp_err, sizeof(tcp_err));
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to open --debug-tcp '%s' (%s)\n",
                    mcfg.debug_tcp, tcp_err[0] != '\0' ? tcp_err : debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        printf("  debug_tcp    = %s (port=%u)\n",
               dbg.tcp_listen_spec, (unsigned)debug_ctl_tcp_port(&dbg));
        fflush(stdout);
    }

    /* Configure timer pacing mode (also overrides loaded legacy .snap external_clock) */
    debug_ctl_set_realtime_clock(&dbg, cpu, use_realtime);

    if (cfg.record_y4m_path) {
        IvoryStatus st = video_rec_start(&dbg.video_rec, cfg.record_y4m_path, cfg.record_fps,
                                         &board->console, mem, cpu->microsecond_clock);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to start Y4M recording '%s' (status %d: %s)\n",
                    cfg.record_y4m_path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
            goto cleanup;
        }
        printf("  record_y4m   = %s (%u fps, %ux%u)\n",
               dbg.video_rec.path, dbg.video_rec.fps,
               dbg.video_rec.width, dbg.video_rec.height);
        fflush(stdout);
    }

    if (puppet_active) {
        bool had_error = false;
        bool ok = true;
        if (cfg.puppet_inline) {
            ok = puppet_run_buffer(&dbg, cpu, board, mem, sdl_opened, cfg.puppet_inline, &had_error);
        } else if (cfg.puppet_file) {
            ok = puppet_run_file(&dbg, cpu, board, mem, sdl_opened, cfg.puppet_file, &had_error);
        } else {
            ok = puppet_run_stdio(&dbg, cpu, board, mem, sdl_opened, &had_error);
        }
        run_status = ((int)cpu->last_status < 0) ? cpu->last_status : IVORY_OK;
        if (!ok || had_error || (int)run_status < 0) {
            exit_code = 1;
        }
    } else if (script_batch_mode) {
        /* Headless synchronous s7 batch runner (--script / --eval) */
        FtVideoInput *batch_ft_vin = NULL;
        uint64_t batch_vin_last_us = emu_mono_ns() / UINT64_C(1000);
        if (mcfg.vme_framethrower && mcfg.framethrower_avp_mask != 0U &&
            mcfg.framethrower_video_in[0] != '\0') {
            char vin_err[256];
            vin_err[0] = '\0';
            batch_ft_vin = ft_video_in_open(mcfg.framethrower_video_in, vin_err, sizeof(vin_err));
            if (!batch_ft_vin && vin_err[0] != '\0') {
                fprintf(stderr, "warning: %s (falling back to SMPTE bars)\n", vin_err);
            } else if (batch_ft_vin && core_loader.api &&
                       core_loader.api->vme_framethrower_set_video_frame) {
                const uint32_t *vrgba = NULL;
                uint32_t vw = 0U, vh = 0U, vseq = 0U;
                if (ft_video_in_poll(batch_ft_vin, 0U, &vrgba, &vw, &vh, &vseq)) {
                    core_loader.api->vme_framethrower_set_video_frame(board, vrgba, vw, vh, vseq);
                }
            }
        }
        if (script_ctx) {
            emu_script_tick(script_ctx, EMU_HOOK_BOOT);
            for (size_t i = 0U; i < cfg.num_scripts && exit_code == 0; i++) {
                char sc_err[512];
                memset(sc_err, 0, sizeof(sc_err));
                if (!emu_script_eval_file(script_ctx, cfg.script_paths[i], sc_err, sizeof(sc_err))) {
                    fprintf(stderr, "error: --script '%s' failed: %s\n",
                            cfg.script_paths[i], sc_err[0] != '\0' ? sc_err : "unknown error");
                    exit_code = 1;
                }
            }
            for (size_t i = 0U; i < cfg.num_evals && exit_code == 0; i++) {
                char sc_err[512];
                char eval_out[4096];
                memset(sc_err, 0, sizeof(sc_err));
                memset(eval_out, 0, sizeof(eval_out));
                if (!emu_script_eval_string(script_ctx, cfg.eval_exprs[i], NULL,
                                            eval_out, sizeof(eval_out), sc_err, sizeof(sc_err))) {
                    fprintf(stderr, "error: --eval failed: %s\n",
                            sc_err[0] != '\0' ? sc_err : "unknown error");
                    exit_code = 1;
                } else if (eval_out[0] != '\0') {
                    printf("%s\n", eval_out);
                    fflush(stdout);
                }
            }
            while (exit_code == 0 && emu_script_task_count(script_ctx) > 0U &&
                   !dbg.quit_requested && !board->console.quit_requested && !g_stop_requested) {
                if (sync_step_ceiling != UINT64_MAX &&
                    sync_step_ceiling > cpu->instr_count && !cpu->halted) {
                    uint64_t step_n = sync_step_ceiling - cpu->instr_count;
                    run_status = debug_ctl_run_budget(cpu, board, mem, &dbg, step_n,
                                                      cfg.break_vma, cfg.has_break,
                                                      sdl_opened, NULL);
                    if ((int)run_status < 0) {
                        exit_code = 1;
                        break;
                    }
                }
                if (batch_ft_vin && core_loader.api &&
                    core_loader.api->vme_framethrower_set_video_frame) {
                    uint64_t now_us = emu_mono_ns() / UINT64_C(1000);
                    uint64_t dt_us = (now_us >= batch_vin_last_us) ? (now_us - batch_vin_last_us) : 0U;
                    batch_vin_last_us = now_us;
                    const uint32_t *vrgba = NULL;
                    uint32_t vw = 0U, vh = 0U, vseq = 0U;
                    if (ft_video_in_poll(batch_ft_vin, dt_us, &vrgba, &vw, &vh, &vseq)) {
                        core_loader.api->vme_framethrower_set_video_frame(board, vrgba, vw, vh, vseq);
                    }
                }
                uint32_t hooks = sync_pending_hooks;
                sync_pending_hooks = 0U;
                if (cpu->halted) {
                    hooks |= EMU_HOOK_HALT;
                }
                emu_script_tick(script_ctx, hooks);
                if (cpu->halted) {
                    break;
                }
            }
        }
        if (batch_ft_vin) {
            ft_video_in_close(batch_ft_vin);
            batch_ft_vin = NULL;
        }
        run_status = ((int)cpu->last_status < 0) ? cpu->last_status : IVORY_OK;
        if ((int)run_status < 0) {
            exit_code = 1;
        }
    } else {
        if (cfg.has_steps) {
            if (script_ctx) {
                emu_script_tick(script_ctx, EMU_HOOK_BOOT);
            }
            run_status = debug_ctl_run_budget(cpu, board, mem, &dbg,
                                              cfg.max_steps, cfg.break_vma, cfg.has_break,
                                              sdl_opened, NULL);
            if (sdl_opened && board->vme != NULL && core_loader.api != NULL) {
                MainVmeHeadDesc heads[SDL_CONSOLE_MAX_COLOR_HEADS];
                uint32_t nheads = main_enum_vme_displays(core_loader.api, board->vme, heads);
                for (uint32_t hi = 0U; hi < nheads; hi++) {
                    const VmeDisplayInfo *cdinfo = &heads[hi].info;
                    if (cdinfo->width > 0U && cdinfo->height > 0U &&
                        cdinfo->width <= 4096U && cdinfo->height <= 4096U) {
                        size_t need_px = (size_t)cdinfo->width * (size_t)cdinfo->height;
                        if (need_px > color_rgba_cap[hi]) {
                            uint32_t *nb = (uint32_t *)realloc(color_rgba[hi], need_px * sizeof(uint32_t));
                            if (nb) {
                                color_rgba[hi] = nb;
                                color_rgba_cap[hi] = need_px;
                            }
                        }
                        if (color_rgba[hi] && color_rgba_cap[hi] >= need_px &&
                            core_loader.api->vme_bus_render_rgba &&
                            core_loader.api->vme_bus_render_rgba(board->vme, heads[hi].slot,
                                                                 heads[hi].sub_head,
                                                                 color_rgba[hi], (uint32_t)need_px)) {
                            sdl_console_present_color_head(&board->console, hi, color_rgba[hi],
                                                           cdinfo->width, cdinfo->height,
                                                           cdinfo->active, cdinfo->label);
                        }
                    }
                }
            }
            if (script_ctx && (int)run_status >= 0) {
                for (size_t i = 0U; i < cfg.num_scripts && exit_code == 0; i++) {
                    char sc_err[512];
                    memset(sc_err, 0, sizeof(sc_err));
                    if (!emu_script_eval_file(script_ctx, cfg.script_paths[i], sc_err, sizeof(sc_err))) {
                        fprintf(stderr, "error: --script '%s' failed: %s\n",
                                cfg.script_paths[i], sc_err[0] != '\0' ? sc_err : "unknown error");
                        exit_code = 1;
                    }
                }
                for (size_t i = 0U; i < cfg.num_evals && exit_code == 0; i++) {
                    char sc_err[512];
                    char eval_out[4096];
                    memset(sc_err, 0, sizeof(sc_err));
                    memset(eval_out, 0, sizeof(eval_out));
                    if (!emu_script_eval_string(script_ctx, cfg.eval_exprs[i], NULL,
                                                eval_out, sizeof(eval_out), sc_err, sizeof(sc_err))) {
                        fprintf(stderr, "error: --eval failed: %s\n",
                                sc_err[0] != '\0' ? sc_err : "unknown error");
                        exit_code = 1;
                    } else if (eval_out[0] != '\0') {
                        printf("%s\n", eval_out);
                        fflush(stdout);
                    }
                }
            }
        } else {
            /* Strict 2-thread continuous execution: Main Thread = SDL/UI/s7/IPC, emu_thread = CPU */
            EmuRuntime rt;
            memset(&rt, 0, sizeof(rt));
            rt.cfg = &cfg;
            rt.mcfg = &mcfg;
            rt.script_ctx = script_ctx;
            rt.serial_host = &serial_host;
            rt.eth_backends = &eth_backends;
            rt.cpu = cpu;
            rt.mem = mem;
            rt.board = board;
            rt.dbg = &dbg;
            rt.core_loader = &core_loader;
            rt.ckpts = &ckpts;
            rt.break_vma = cfg.break_vma;
            rt.has_break = cfg.has_break;
            rt.sdl_opened = sdl_opened;
            rt.unconfigured = unconfigured;
            rt.run_status = IVORY_OK;
            rt.script_step_ceiling = UINT64_MAX;
            rt.pending_hooks = (unconfigured || dbg.powered_off) ? 0U : EMU_HOOK_BOOT;
            atomic_init(&rt.ctl_waiters, 0);
            atomic_init(&rt.stop_requested, false);
            atomic_init(&rt.emu_done, false);

            emu_mutex_init(&rt.state_mu);
            emu_mutex_init(&rt.input_mu);
            emu_cond_init(&rt.wake_cv);

#if defined(_WIN32)
            g_win_ctrl_wake_cv = &rt.wake_cv;
#endif
            input_ctx.rt = &rt;
            sctx.rt = &rt;
            ui_ctx.rt = &rt;
            pv_host_ctx.rt = &rt;
            shost.script_step_ceiling = &rt.script_step_ceiling;
            shost.pending_hooks = &rt.pending_hooks;

            if (sdl_opened) {
                Xl1200UiCallbacks ui_cb;
                memset(&ui_cb, 0, sizeof(ui_cb));
                ui_cb.ctx = &input_ctx;
                ui_cb.on_media_request = main_ui_on_media_request;
                ui_cb.on_keymap_changed = main_ui_on_keymap_changed;
                ui_cb.on_power_reset = main_ui_on_power_reset;
                sdl_console_set_ui_callbacks(&board->console, &ui_cb);
            }

            EmuThread emu_tid;
            rt.ft_vin = NULL;
            rt.ft_vout = NULL;
            rt.ft_vin_last_us = emu_mono_ns() / UINT64_C(1000);
            if (mcfg.vme_framethrower && mcfg.framethrower_avp_mask != 0U &&
                mcfg.framethrower_video_in[0] != '\0') {
                char vin_err[256];
                vin_err[0] = '\0';
                rt.ft_vin = ft_video_in_open(mcfg.framethrower_video_in, vin_err, sizeof(vin_err));
                if (!rt.ft_vin && vin_err[0] != '\0') {
                    fprintf(stderr, "warning: %s (falling back to SMPTE bars)\n", vin_err);
                } else if (rt.ft_vin && core_loader.api && core_loader.api->vme_framethrower_set_video_frame) {
                    const uint32_t *vrgba = NULL;
                    uint32_t vw = 0U, vh = 0U, vseq = 0U;
                    if (ft_video_in_poll(rt.ft_vin, 0U, &vrgba, &vw, &vh, &vseq)) {
                        core_loader.api->vme_framethrower_set_video_frame(board, vrgba, vw, vh, vseq);
                    }
                }
            }
            if (mcfg.vme_framethrower && mcfg.framethrower_video_out[0] != '\0') {
                char vout_err[256];
                vout_err[0] = '\0';
                rt.ft_vout = ft_video_out_open(mcfg.framethrower_video_out, 30U,
                                               vout_err, sizeof(vout_err));
                if (!rt.ft_vout && vout_err[0] != '\0') {
                    fprintf(stderr, "warning: %s\n", vout_err);
                }
            }

            memset(&emu_tid, 0, sizeof(emu_tid));
            bool emu_started = emu_thread_create(&emu_tid, emu_thread_main, &rt);
            if (!emu_started) {
                fprintf(stderr, "error: failed to spawn emu_thread\n");
                exit_code = 1;
            }

            /* Evaluate post-init GUI --script / --eval on Main Thread (without holding state_mu) */
            if (emu_started && exit_code == 0 && script_ctx) {
                for (size_t i = 0U; i < cfg.num_scripts && exit_code == 0; i++) {
                    char sc_err[512];
                    memset(sc_err, 0, sizeof(sc_err));
                    if (!emu_script_eval_file(script_ctx, cfg.script_paths[i], sc_err, sizeof(sc_err))) {
                        fprintf(stderr, "error: --script '%s' failed: %s\n",
                                cfg.script_paths[i], sc_err[0] != '\0' ? sc_err : "unknown error");
                        exit_code = 1;
                        rt_signal_stop(&rt);
                    }
                }
                for (size_t i = 0U; i < cfg.num_evals && exit_code == 0; i++) {
                    char sc_err[512];
                    char eval_out[4096];
                    memset(sc_err, 0, sizeof(sc_err));
                    memset(eval_out, 0, sizeof(eval_out));
                    if (!emu_script_eval_string(script_ctx, cfg.eval_exprs[i], NULL,
                                                eval_out, sizeof(eval_out), sc_err, sizeof(sc_err))) {
                        fprintf(stderr, "error: --eval failed: %s\n",
                                sc_err[0] != '\0' ? sc_err : "unknown error");
                        exit_code = 1;
                        rt_signal_stop(&rt);
                    } else if (eval_out[0] != '\0') {
                        printf("%s\n", eval_out);
                        fflush(stdout);
                    }
                }
            }

            if (emu_started && exit_code == 0) {
                uint32_t last_color_dirty_seq[SDL_CONSOLE_MAX_COLOR_HEADS];
                bool last_color_active[SDL_CONSOLE_MAX_COLOR_HEADS];
                bool last_color_visible[SDL_CONSOLE_MAX_COLOR_HEADS];
                bool has_presented_color[SDL_CONSOLE_MAX_COLOR_HEADS];
                char last_color_label[SDL_CONSOLE_MAX_COLOR_HEADS][64];
                memset(last_color_dirty_seq, 0, sizeof(last_color_dirty_seq));
                memset(last_color_active, 0, sizeof(last_color_active));
                memset(last_color_visible, 0, sizeof(last_color_visible));
                memset(has_presented_color, 0, sizeof(has_presented_color));
                memset(last_color_label, 0, sizeof(last_color_label));
                while (!atomic_load(&rt.stop_requested) && !g_stop_requested &&
                       !atomic_load(&rt.emu_done)) {
                    uint32_t hooks = 0U;
                    bool has_tasks = (script_ctx != NULL && emu_script_task_count(script_ctx) > 0U);
                    if (sdl_opened || dbg.active || script_ctx != NULL || pv_rpc_host != NULL ||
                        rt.ft_vin != NULL || rt.ft_vout != NULL) {
                        bool color_present_now[SDL_CONSOLE_MAX_COLOR_HEADS];
                        uint32_t *color_present_ptr[SDL_CONSOLE_MAX_COLOR_HEADS];
                        VmeDisplayInfo color_dinfo[SDL_CONSOLE_MAX_COLOR_HEADS];
                        memset(color_present_now, 0, sizeof(color_present_now));
                        memset(color_present_ptr, 0, sizeof(color_present_ptr));
                        memset(color_dinfo, 0, sizeof(color_dinfo));

                        rt_lock_state(&rt);
                        ui_ctx.lock_depth = 1;
                        if (sdl_opened) {
                            sdl_console_poll_events(&board->console);
                        }
                        if (rt.ft_vin && core_loader.api && core_loader.api->vme_framethrower_set_video_frame) {
                            uint64_t now_us = emu_mono_ns() / UINT64_C(1000);
                            uint64_t dt_us = (now_us >= rt.ft_vin_last_us) ? (now_us - rt.ft_vin_last_us) : 0U;
                            rt.ft_vin_last_us = now_us;
                            const uint32_t *vrgba = NULL;
                            uint32_t vw = 0U, vh = 0U, vseq = 0U;
                            if (ft_video_in_poll(rt.ft_vin, dt_us, &vrgba, &vw, &vh, &vseq)) {
                                core_loader.api->vme_framethrower_set_video_frame(
                                    board, vrgba, vw, vh, vseq);
                            }
                        }
                        if (pv_rpc_host != NULL) {
                            (void)pv_rpc_host_poll_main_thread(pv_rpc_host);
                            if (dbg.paused || dbg.powered_off || cpu->halted) {
                                (void)pv_rpc_host_poll(pv_rpc_host);
                            }
                        }
                        bool dbg_handled = false;
                        if (dbg.active) {
                            dbg_handled = debug_ctl_poll(&dbg, cpu, board, mem, sdl_opened);
                            if (dbg.quit_requested || board->console.quit_requested) {
                                rt_signal_stop(&rt);
                            }
                        }
                        hooks = rt.pending_hooks;
                        rt.pending_hooks = 0U;
                        bool had_input = main_drain_panel_flags(&rt, &board->console) ||
                                         host_input_has_pending(&rt);
                        bool tex_dirty = sdl_opened ? sdl_console_prepare_frame(&board->console, mem)
                                                    : false;
                        if ((sdl_opened || rt.ft_vout != NULL) && board->vme != NULL && core_loader.api != NULL) {
                            MainVmeHeadDesc heads[SDL_CONSOLE_MAX_COLOR_HEADS];
                            uint32_t nheads = main_enum_vme_displays(core_loader.api, board->vme, heads);
                            for (uint32_t hi = 0U; hi < nheads; hi++) {
                                color_dinfo[hi] = heads[hi].info;
                                bool cur_vis = sdl_opened ? sdl_console_is_color_head_visible(&board->console, hi) : false;
                                bool need_color = !has_presented_color[hi] ||
                                                  (color_dinfo[hi].dirty_seq != last_color_dirty_seq[hi]) ||
                                                  (color_dinfo[hi].active != last_color_active[hi]) ||
                                                  (cur_vis != last_color_visible[hi]) ||
                                                  (strncmp(last_color_label[hi], color_dinfo[hi].label,
                                                           sizeof(last_color_label[hi])) != 0);
                                if (need_color && color_dinfo[hi].width > 0U &&
                                    color_dinfo[hi].height > 0U &&
                                    color_dinfo[hi].width <= 4096U &&
                                    color_dinfo[hi].height <= 4096U) {
                                    size_t need_px = (size_t)color_dinfo[hi].width *
                                                     (size_t)color_dinfo[hi].height;
                                    uint32_t *dst_buf = sdl_opened ? sdl_console_acquire_color_head_buf(
                                        &board->console, hi,
                                        color_dinfo[hi].width, color_dinfo[hi].height) : NULL;
                                    if (!dst_buf) {
                                        if (need_px > color_rgba_cap[hi]) {
                                            uint32_t *nb = (uint32_t *)realloc(
                                                color_rgba[hi], need_px * sizeof(uint32_t));
                                            if (nb) {
                                                color_rgba[hi] = nb;
                                                color_rgba_cap[hi] = need_px;
                                            }
                                        }
                                        if (color_rgba[hi] && color_rgba_cap[hi] >= need_px) {
                                            dst_buf = color_rgba[hi];
                                        }
                                    }
                                    if (dst_buf &&
                                        core_loader.api->vme_bus_render_rgba &&
                                        core_loader.api->vme_bus_render_rgba(
                                            board->vme, heads[hi].slot, heads[hi].sub_head,
                                            dst_buf, (uint32_t)need_px)) {
                                        color_present_ptr[hi] = dst_buf;
                                        last_color_dirty_seq[hi] = color_dinfo[hi].dirty_seq;
                                        last_color_active[hi] = color_dinfo[hi].active;
                                        last_color_visible[hi] = cur_vis;
                                        snprintf(last_color_label[hi], sizeof(last_color_label[hi]),
                                                 "%s", color_dinfo[hi].label);
                                        has_presented_color[hi] = true;
                                        color_present_now[hi] = true;
                                    }
                                }
                            }
                            for (uint32_t hi = nheads; hi < SDL_CONSOLE_MAX_COLOR_HEADS; hi++) {
                                has_presented_color[hi] = false;
                                last_color_label[hi][0] = '\0';
                            }
                        }
                        ui_ctx.lock_depth = 0;
                        rt_unlock_state(&rt, had_input || dbg_handled);

                        if (rt.ft_vout != NULL) {
                            uint32_t ft_hi = (board->vme && core_loader.api)
                                                 ? main_find_vme_head_by_kind(core_loader.api, board->vme,
                                                                              VME_CARD_FRAMETHROWER)
                                                 : 0U;
                            if (ft_hi < SDL_CONSOLE_MAX_COLOR_HEADS &&
                                color_present_now[ft_hi] && color_dinfo[ft_hi].active &&
                                color_present_ptr[ft_hi] != NULL) {
                                (void)ft_video_out_write_frame(rt.ft_vout, color_present_ptr[ft_hi],
                                                               color_dinfo[ft_hi].width,
                                                               color_dinfo[ft_hi].height);
                            }
                        }
                        if (sdl_opened) {
                            for (uint32_t hi = 0U; hi < SDL_CONSOLE_MAX_COLOR_HEADS; hi++) {
                                if (color_present_now[hi]) {
                                    sdl_console_present_color_head(&board->console, hi, color_present_ptr[hi],
                                                                   color_dinfo[hi].width,
                                                                   color_dinfo[hi].height,
                                                                   color_dinfo[hi].active,
                                                                   color_dinfo[hi].label);
                                }
                            }
                            sdl_console_flush_present(&board->console, tex_dirty);
                        }
                        serial_host_poll(&serial_host);
                        if (main_eth_has_rx(&eth_backends)) {
                            emu_cond_broadcast(&rt.wake_cv);
                        }
                        if (script_ctx && (hooks != 0U || has_tasks)) {
                            emu_script_tick(script_ctx, hooks);
                            if (dbg.quit_requested || board->console.quit_requested) {
                                rt_signal_stop(&rt);
                            }
                            has_tasks = (emu_script_task_count(script_ctx) > 0U);
                        }
                    }

                    if (!atomic_load(&rt.stop_requested) && !g_stop_requested &&
                        !atomic_load(&rt.emu_done)) {
                        uint64_t sleep_us = sdl_opened ? 8000U : 5000U;
                        if (has_tasks && rt.script_step_ceiling != UINT64_MAX) {
                            sleep_us = 1000U;
                        }
                        emu_sleep_us(sleep_us);
                    }
                }
            }
            if (rt.ft_vin) {
                ft_video_in_close(rt.ft_vin);
                rt.ft_vin = NULL;
            }
            if (rt.ft_vout) {
                ft_video_out_close(rt.ft_vout);
                rt.ft_vout = NULL;
            }
            rt_signal_stop(&rt);
            rt_lock_state(&rt);
            rt_unlock_state(&rt, true);

            if (emu_started) {
                emu_thread_join(&emu_tid);
            }

#if defined(_WIN32)
            g_win_ctrl_wake_cv = NULL;
#endif
            if (sdl_opened) {
                sdl_console_set_ui_callbacks(&board->console, NULL);
            }
            sctx.rt = NULL;
            ui_ctx.rt = NULL;
            ui_ctx.lock_depth = 0;
            shost.script_step_ceiling = &sync_step_ceiling;
            shost.pending_hooks = &sync_pending_hooks;
            input_ctx.rt = NULL;
            emu_cond_destroy(&rt.wake_cv);
            emu_mutex_destroy(&rt.input_mu);
            emu_mutex_destroy(&rt.state_mu);

            run_status = rt.run_status;
        }
        print_final_state(cpu, board, mem, run_status);
        if ((int)run_status < 0) {
            exit_code = 1;
        }
    }

    if (cfg.dump_pbm_path) {
        IvoryStatus st = debug_ctl_dump_vram_pbm(cfg.dump_pbm_path, board, mem, !puppet_active);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to dump PBM '%s' (status %d: %s)\n",
                    cfg.dump_pbm_path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
        }
    }

    if (cfg.dump_panel_ppm_path) {
        board->console.cpu_halted = cpu->halted;
        board->console.cpu_paused = !cpu->halted ? dbg.paused : false;
        IvoryStatus st = debug_ctl_dump_panel_ppm(cfg.dump_panel_ppm_path, &board->console,
                                                  mem, !puppet_active);
        if (st != IVORY_OK) {
            fprintf(stderr, "error: failed to dump panel PPM '%s' (status %d: %s)\n",
                    cfg.dump_panel_ppm_path, (int)st, debug_ctl_status_name(st));
            exit_code = 1;
        }
    }

cleanup:
    if (script_ctx) {
        emu_script_destroy(script_ctx);
        script_ctx = NULL;
    }
    if (mcfg.nvram_path[0] != '\0' && board_initialized && core_ready &&
        core_loader.api && core_loader.api->nvram_mk48t02_save_file) {
        IvoryStatus nst = core_loader.api->nvram_mk48t02_save_file(&board->nvram, mcfg.nvram_path);
        if (nst != IVORY_OK) {
            fprintf(stderr, "warning: failed to save NVRAM '%s' (status %d: %s)\n",
                    mcfg.nvram_path, (int)nst, debug_ctl_status_name(nst));
        }
    }
    if (dbg.video_rec.active) {
        video_rec_stop(&dbg.video_rec, &board->console, mem);
    }
    debug_ctl_close(&dbg);
    serial_host_destroy(&serial_host);
    if (ui_wb) {
        if (sdl_opened) {
            sdl_console_set_overlay(&board->console, NULL);
        }
        ui_workbench_destroy(ui_wb);
        ui_wb = NULL;
    }
    if (audio) {
        if (board_initialized) {
            merlin_set_audio_callback(board, NULL);
        }
        dbg.audio_host = NULL;
        dbg.video_rec.audio_host = NULL;
        sdl_audio_destroy(audio);
        audio = NULL;
    }
    if (pv_rpc_host) {
        if (board_initialized && core_ready && core_loader.api &&
            core_loader.api->vme_ivpv_set_callbacks) {
            core_loader.api->vme_ivpv_set_callbacks(board, NULL);
        }
        dbg.pv_rpc_host = NULL;
        pv_rpc_host_destroy(pv_rpc_host);
        pv_rpc_host = NULL;
    }
    if (sdl_opened) {
        sdl_console_set_pv_mouse_sink(&board->console, NULL);
        sdl_console_close(&board->console);
    }
    for (uint32_t hi = 0U; hi < SDL_CONSOLE_MAX_COLOR_HEADS; hi++) {
        free(color_rgba[hi]);
        color_rgba[hi] = NULL;
        color_rgba_cap[hi] = 0U;
    }
    if (ckpts_ready) {
        ivory_ckpt_destroy(&ckpts);
    }
    if (core_ready && core_loader.api) {
        core_loader.api->eth_82586_close(&board->eth);
        core_loader.api->scsi_wd33c93_detach_all(&board->scsi);
        if (board_initialized && core_loader.api->merlin_destroy) {
            core_loader.api->merlin_destroy(board);
        }
        if (mem_ready) {
            core_loader.api->ivory_mem_destroy(mem);
        }
    }
    main_eth_close_all(&eth_backends);
    if (core_ready) {
        ivory_core_loader_close(&core_loader);
    }
    if (board_mlocked) {
        (void)emu_munlock(board, sizeof(*board));
    }
    if (mem_mlocked) {
        (void)emu_munlock(mem, sizeof(*mem));
    }
    if (cpu_mlocked) {
        (void)emu_munlock(cpu, sizeof(*cpu));
    }
    emu_aligned_free(cpu);
    emu_aligned_free(mem);
    emu_aligned_free(board);
    return exit_code;
}
