/*
 * SPDX-License-Identifier: MIT
 *
 * main_machine.c — Ethernet backends, VME/PV wiring, identity/NVRAM & cold reset
 */

#include "main_internal.h"

void main_eth_close_all(MainEthBackends *eb) {
    if (!eb) {
        return;
    }
    for (size_t i = 0U; i < 2U; i++) {
        if (eb->extra[i]) {
            main_eth_close_all(eb->extra[i]);
            free(eb->extra[i]);
            eb->extra[i] = NULL;
        }
    }
    if (eb->mux) {
        eth_mux_destroy(eb->mux);
        eb->mux = NULL;
    }
    if (eb->slirp) {
        eth_slirp_destroy(eb->slirp);
        eb->slirp = NULL;
    }
    if (eb->chaos) {
        eth_chaos_udp_close(eb->chaos);
        eb->chaos = NULL;
    }
    if (eb->tap) {
        eth_tap_linux_close(eb->tap);
        eb->tap = NULL;
    }
    if (eb->tap_win) {
        eth_tap_win_close(eb->tap_win);
        eb->tap_win = NULL;
    }
    if (eb->pcap) {
        eth_pcap_close(eb->pcap);
        eb->pcap = NULL;
    }
}

bool main_eth_has_rx(const MainEthBackends *eb) {
    if (!eb) {
        return false;
    }
    if (eb->mux && eth_mux_has_rx(eb->mux)) {
        return true;
    }
    if (eb->chaos && eth_chaos_udp_has_rx(eb->chaos)) {
        return true;
    }
    if (eb->pcap && eth_pcap_has_rx(eb->pcap)) {
        return true;
    }
    if (eb->tap && eth_tap_linux_has_rx(eb->tap)) {
        return true;
    }
    if (eb->tap_win && eth_tap_win_has_rx(eb->tap_win)) {
        return true;
    }
    for (size_t i = 0U; i < 2U; i++) {
        if (eb->extra[i] && main_eth_has_rx(eb->extra[i])) {
            return true;
        }
    }
    return false;
}

bool main_eth_parse_extra_spec(const char *spec, EmuMachineExtraNetCfg *out) {
    if (!out) {
        return false;
    }
    uint8_t saved_mac[6];
    bool saved_has_mac = out->has_custom_mac;
    memcpy(saved_mac, out->mac, 6U);
    memset(out, 0, sizeof(*out));
    memcpy(out->mac, saved_mac, 6U);
    out->has_custom_mac = saved_has_mac;

    if (!spec || spec[0] == '\0' || strcmp(spec, "none") == 0) {
        out->net_mode = ETH_BACKEND_NONE;
        return true;
    }
    if (strcmp(spec, "user") == 0 || strcmp(spec, "slirp") == 0) {
        out->net_mode = ETH_BACKEND_USER;
        return true;
    }
    if (strncmp(spec, "user+chaos:", 11) == 0 && spec[11] != '\0') {
        out->net_mode = ETH_BACKEND_USER;
        snprintf(out->net_chaos_addr, sizeof(out->net_chaos_addr), "%.127s", spec + 11);
        return true;
    }
    if (strncmp(spec, "tap:", 4) == 0 && spec[4] != '\0') {
        out->net_mode = ETH_BACKEND_TAP;
        snprintf(out->net_ifname, sizeof(out->net_ifname), "%.63s", spec + 4);
        return true;
    }
    if ((strncmp(spec, "veth:", 5) == 0 && spec[5] != '\0') ||
        (strncmp(spec, "packet:", 7) == 0 && spec[7] != '\0')) {
        const char *ifn = (spec[0] == 'v') ? (spec + 5) : (spec + 7);
        out->net_mode = ETH_BACKEND_PACKET;
        snprintf(out->net_ifname, sizeof(out->net_ifname), "%.63s", ifn);
        return true;
    }
    if (strncmp(spec, "pcap:", 5) == 0 && spec[5] != '\0') {
        out->net_mode = ETH_BACKEND_PCAP;
        snprintf(out->net_ifname, sizeof(out->net_ifname), "%.63s", spec + 5);
        return true;
    }
    if (strncmp(spec, "chaos:", 6) == 0 && spec[6] != '\0') {
        out->net_mode = ETH_BACKEND_CHAOS;
        snprintf(out->net_chaos_addr, sizeof(out->net_chaos_addr), "%.127s", spec + 6);
        return true;
    }
    return false;
}

void main_eth_format_extra_spec(const EmuMachineExtraNetCfg *cfg, char *out, size_t cap) {
    if (!out || cap == 0U) {
        return;
    }
    if (!cfg || cfg->net_mode == ETH_BACKEND_NONE) {
        snprintf(out, cap, "none");
        return;
    }
    switch (cfg->net_mode) {
    case ETH_BACKEND_USER:
        if (cfg->net_chaos_addr[0] != '\0') {
            snprintf(out, cap, "user+chaos:%.127s", cfg->net_chaos_addr);
        } else {
            snprintf(out, cap, "user");
        }
        break;
    case ETH_BACKEND_TAP:
        snprintf(out, cap, "tap:%.63s", cfg->net_ifname);
        break;
    case ETH_BACKEND_PACKET:
        snprintf(out, cap, "veth:%.63s", cfg->net_ifname);
        break;
    case ETH_BACKEND_PCAP:
        snprintf(out, cap, "pcap:%.63s", cfg->net_ifname);
        break;
    case ETH_BACKEND_CHAOS:
        snprintf(out, cap, "chaos:%.127s",
                 cfg->net_chaos_addr[0] ? cfg->net_chaos_addr : "127.0.0.1:42042");
        break;
    default:
        snprintf(out, cap, "none");
        break;
    }
}

static bool main_eth_chaos_has_rx_cb(void *ctx);

static bool main_eth_open_extra_slot(const IvoryCoreApi *api,
                                     MerlinBoard *board,
                                     uint8_t slot,
                                     const EmuMachineExtraNetCfg *ecfg,
                                     MainEthBackends **slot_eb_ptr,
                                     char *err_buf,
                                     size_t err_cap) {
    if (!api || !board || !ecfg || !slot_eb_ptr || (slot != 1U && slot != 2U)) {
        return true;
    }
    if (ecfg->has_custom_mac && api->merlin_io_set_mac) {
        api->merlin_io_set_mac(board, slot, ecfg->mac);
    }
    if (ecfg->net_mode == ETH_BACKEND_NONE) {
        if (api->merlin_io_set_eth_callbacks) {
            api->merlin_io_set_eth_callbacks(board, slot, NULL, NULL);
        }
        return true;
    }
    MainEthBackends *eb = (MainEthBackends *)calloc(1U, sizeof(MainEthBackends));
    if (!eb) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "OOM allocating IO%u Ethernet backend", (unsigned)slot);
        }
        return false;
    }
    *slot_eb_ptr = eb;

    const uint8_t *guest_mac = ecfg->has_custom_mac ? ecfg->mac : NULL;
    if (ecfg->net_mode == ETH_BACKEND_TAP && ecfg->net_ifname[0] != '\0') {
#ifdef _WIN32
        EthTapWin *tw = eth_tap_win_open(ecfg->net_ifname, err_buf, err_cap);
        if (!tw) return false;
        eb->tap_win = tw;
        EthHostCallbacks cb;
        eth_tap_win_callbacks(tw, &cb);
        if (api->merlin_io_set_eth_callbacks) {
            api->merlin_io_set_eth_callbacks(board, slot, &cb, eth_tap_win_summary(tw));
        }
#else
        EthTapBackend *tap = eth_tap_linux_open_tap(ecfg->net_ifname, err_buf, err_cap);
        if (!tap) return false;
        eb->tap = tap;
        EthHostCallbacks cb;
        eth_tap_linux_fill_callbacks(tap, &cb);
        if (api->merlin_io_set_eth_callbacks) {
            api->merlin_io_set_eth_callbacks(board, slot, &cb, eth_tap_linux_summary(tap));
        }
#endif
    } else if (ecfg->net_mode == ETH_BACKEND_PACKET && ecfg->net_ifname[0] != '\0') {
        EthTapBackend *tap = eth_tap_linux_open_packet(ecfg->net_ifname, err_buf, err_cap);
        if (!tap) return false;
        eb->tap = tap;
        EthHostCallbacks cb;
        eth_tap_linux_fill_callbacks(tap, &cb);
        if (api->merlin_io_set_eth_callbacks) {
            api->merlin_io_set_eth_callbacks(board, slot, &cb, eth_tap_linux_summary(tap));
        }
    } else if (ecfg->net_mode == ETH_BACKEND_PCAP && ecfg->net_ifname[0] != '\0') {
        EthPcap *pc = eth_pcap_open(ecfg->net_ifname, guest_mac, err_buf, err_cap);
        if (!pc) return false;
        eb->pcap = pc;
        EthHostCallbacks cb;
        eth_pcap_callbacks(pc, &cb);
        char label[64];
        snprintf(label, sizeof(label), "pcap:%.54s", ecfg->net_ifname);
        if (api->merlin_io_set_eth_callbacks) {
            api->merlin_io_set_eth_callbacks(board, slot, &cb, label);
        }
    } else if (ecfg->net_mode == ETH_BACKEND_CHAOS) {
        const char *addr = (ecfg->net_chaos_addr[0] != '\0') ? ecfg->net_chaos_addr : "127.0.0.1:42042";
        EthChaosUdp *ch = eth_chaos_udp_open(addr, guest_mac, err_buf, err_cap);
        if (!ch) return false;
        eb->chaos = ch;
        EthHostCallbacks cb;
        eth_chaos_udp_callbacks(ch, &cb);
        char label[64];
        snprintf(label, sizeof(label), "chaos:%.54s", addr);
        if (api->merlin_io_set_eth_callbacks) {
            api->merlin_io_set_eth_callbacks(board, slot, &cb, label);
        }
    } else if (ecfg->net_mode == ETH_BACKEND_USER) {
        EthSlirpConfig scfg;
        memset(&scfg, 0, sizeof(scfg));
        scfg.net_cidr = (ecfg->net_cidr[0] != '\0') ? ecfg->net_cidr : NULL;
        EthSlirpBackend *sl = eth_slirp_create(&scfg, err_buf, err_cap);
        if (!sl) return false;
        eb->slirp = sl;
        if (ecfg->net_chaos_addr[0] != '\0') {
            EthChaosUdp *ch = eth_chaos_udp_open(ecfg->net_chaos_addr, guest_mac, err_buf, err_cap);
            if (!ch) return false;
            eb->chaos = ch;
            EthHostCallbacks slirp_cb, chaos_cb;
            eth_slirp_fill_callbacks(sl, &slirp_cb);
            eth_chaos_udp_callbacks(ch, &chaos_cb);
            EthMux *mux = eth_mux_create(&slirp_cb, NULL, &chaos_cb, main_eth_chaos_has_rx_cb);
            if (!mux) {
                if (err_buf && err_cap > 0U) {
                    snprintf(err_buf, err_cap, "failed to allocate IO%u Ethernet mux", (unsigned)slot);
                }
                return false;
            }
            eb->mux = mux;
            EthHostCallbacks mux_cb;
            eth_mux_callbacks(mux, &mux_cb);
            char label[64];
            snprintf(label, sizeof(label), "user+chaos:%.48s", ecfg->net_chaos_addr);
            if (api->merlin_io_set_eth_callbacks) {
                api->merlin_io_set_eth_callbacks(board, slot, &mux_cb, label);
            }
        } else {
            EthHostCallbacks cb;
            eth_slirp_fill_callbacks(sl, &cb);
            if (api->merlin_io_set_eth_callbacks) {
                api->merlin_io_set_eth_callbacks(board, slot, &cb, eth_slirp_summary(sl));
            }
        }
    }
    return true;
}

static bool main_eth_chaos_has_rx_cb(void *ctx) {
    return eth_chaos_udp_has_rx((EthChaosUdp *)ctx);
}

static const uint8_t *main_eth_guest_mac(const Eth82586 *eth) {
    if (!eth) {
        return NULL;
    }
    for (size_t i = 0U; i < 6U; i++) {
        if (eth->ia_addr[i] != 0U) {
            return eth->ia_addr;
        }
    }
    return eth->mac_addr;
}

bool main_eth_open_from_cfg(const IvoryCoreApi *api,
                                   MerlinBoard *board,
                                   const EmuMachineConfig *mcfg,
                                   const EthSlirpHostFwd *cli_fwds,
                                   size_t num_cli_fwds,
                                   MainEthBackends *eb,
                                   char *err_buf,
                                   size_t err_cap) {
    if (!api || !board || !mcfg || !eb) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "network runtime unavailable");
        }
        return false;
    }

    api->eth_82586_close(&board->eth);
    main_eth_close_all(eb);

    if (err_buf && err_cap > 0U) {
        err_buf[0] = '\0';
    }

    const uint8_t *guest_mac = main_eth_guest_mac(&board->eth);

    if (mcfg->net_mode == ETH_BACKEND_TAP && mcfg->net_ifname[0] != '\0') {
#ifdef _WIN32
        EthTapWin *tw = eth_tap_win_open(mcfg->net_ifname, err_buf, err_cap);
        if (!tw) {
            return false;
        }
        eb->tap_win = tw;
        EthHostCallbacks cb;
        eth_tap_win_callbacks(tw, &cb);
        api->eth_82586_set_callbacks(&board->eth, &cb, eth_tap_win_summary(tw));
#else
        EthTapBackend *tap = eth_tap_linux_open_tap(mcfg->net_ifname, err_buf, err_cap);
        if (!tap) {
            return false;
        }
        eb->tap = tap;
        EthHostCallbacks cb;
        eth_tap_linux_fill_callbacks(tap, &cb);
        api->eth_82586_set_callbacks(&board->eth, &cb, eth_tap_linux_summary(tap));
#endif
    } else if (mcfg->net_mode == ETH_BACKEND_PACKET && mcfg->net_ifname[0] != '\0') {
        EthTapBackend *tap = eth_tap_linux_open_packet(mcfg->net_ifname, err_buf, err_cap);
        if (!tap) {
            return false;
        }
        eb->tap = tap;
        EthHostCallbacks cb;
        eth_tap_linux_fill_callbacks(tap, &cb);
        api->eth_82586_set_callbacks(&board->eth, &cb, eth_tap_linux_summary(tap));
    } else if (mcfg->net_mode == ETH_BACKEND_PCAP && mcfg->net_ifname[0] != '\0') {
        EthPcap *pc = eth_pcap_open(mcfg->net_ifname, guest_mac, err_buf, err_cap);
        if (!pc) {
            return false;
        }
        eb->pcap = pc;
        EthHostCallbacks cb;
        eth_pcap_callbacks(pc, &cb);
        char label[64];
        snprintf(label, sizeof(label), "pcap:%.54s", mcfg->net_ifname);
        api->eth_82586_set_callbacks(&board->eth, &cb, label);
    } else if (mcfg->net_mode == ETH_BACKEND_CHAOS) {
        const char *addr = (mcfg->net_chaos_addr[0] != '\0') ? mcfg->net_chaos_addr : "127.0.0.1:42042";
        EthChaosUdp *ch = eth_chaos_udp_open(addr, guest_mac, err_buf, err_cap);
        if (!ch) {
            return false;
        }
        eb->chaos = ch;
        EthHostCallbacks cb;
        eth_chaos_udp_callbacks(ch, &cb);
        char label[64];
        snprintf(label, sizeof(label), "chaos:%.54s", addr);
        api->eth_82586_set_callbacks(&board->eth, &cb, label);
    } else if (mcfg->net_mode == ETH_BACKEND_USER) {
        EthSlirpHostFwd merged_fwds[EMU_MACHINE_MAX_HOSTFWDS + MAX_CLI_ETH_HOSTFWDS];
        size_t num_merged_fwds = 0U;
        for (size_t i = 0U; i < mcfg->num_hostfwds && i < EMU_MACHINE_MAX_HOSTFWDS; i++) {
            if (!eth_slirp_parse_hostfwd(mcfg->hostfwds[i], &merged_fwds[num_merged_fwds])) {
                if (err_buf && err_cap > 0U) {
                    snprintf(err_buf, err_cap, "invalid hostfwd '%.96s'", mcfg->hostfwds[i]);
                }
                return false;
            }
            num_merged_fwds++;
        }
        for (size_t i = 0U; i < num_cli_fwds && i < MAX_CLI_ETH_HOSTFWDS; i++) {
            merged_fwds[num_merged_fwds++] = cli_fwds[i];
        }

        EthSlirpConfig scfg;
        memset(&scfg, 0, sizeof(scfg));
        scfg.net_cidr = (mcfg->net_cidr[0] != '\0') ? mcfg->net_cidr : NULL;
        scfg.hostfwds = (num_merged_fwds > 0U) ? merged_fwds : NULL;
        scfg.num_hostfwds = num_merged_fwds;

        EthSlirpBackend *sl = eth_slirp_create(&scfg, err_buf, err_cap);
        if (!sl) {
            return false;
        }
        eb->slirp = sl;

        if (mcfg->net_chaos_addr[0] != '\0') {
            EthChaosUdp *ch = eth_chaos_udp_open(mcfg->net_chaos_addr, guest_mac, err_buf, err_cap);
            if (!ch) {
                main_eth_close_all(eb);
                return false;
            }
            eb->chaos = ch;

            EthHostCallbacks slirp_cb;
            EthHostCallbacks chaos_cb;
            eth_slirp_fill_callbacks(sl, &slirp_cb);
            eth_chaos_udp_callbacks(ch, &chaos_cb);

            EthMux *mux = eth_mux_create(&slirp_cb, NULL, &chaos_cb, main_eth_chaos_has_rx_cb);
            if (!mux) {
                main_eth_close_all(eb);
                if (err_buf && err_cap > 0U) {
                    snprintf(err_buf, err_cap, "failed to allocate Ethernet multiplexer");
                }
                return false;
            }
            eb->mux = mux;

            EthHostCallbacks mux_cb;
            eth_mux_callbacks(mux, &mux_cb);
            char label[64];
            snprintf(label, sizeof(label), "user+chaos:%.48s", mcfg->net_chaos_addr);
            api->eth_82586_set_callbacks(&board->eth, &mux_cb, label);
        } else {
            EthHostCallbacks cb;
            eth_slirp_fill_callbacks(sl, &cb);
            api->eth_82586_set_callbacks(&board->eth, &cb, eth_slirp_summary(sl));
        }
    }

    /* Wire secondary I/O Board Ethernet NICs (IO1 = slot 1, IO2 = slot 2) */
    if (mcfg->io_boards >= 2U) {
        if (!main_eth_open_extra_slot(api, board, 1U, &mcfg->extra_net[0],
                                      &eb->extra[0], err_buf, err_cap)) {
            main_eth_close_all(eb);
            return false;
        }
    }
    if (mcfg->io_boards >= 3U) {
        if (!main_eth_open_extra_slot(api, board, 2U, &mcfg->extra_net[1],
                                      &eb->extra[1], err_buf, err_cap)) {
            main_eth_close_all(eb);
            return false;
        }
    }

    return true;
}

void print_eth_ifs_list(void) {
    EthIfInfo ifs[64];
    char err[256];

    memset(err, 0, sizeof(err));
    size_t n_pcap = eth_pcap_list_interfaces(ifs, 64U, err, sizeof(err));
    printf("PCAP interfaces (%zu):\n", n_pcap);
    if (n_pcap == 0U && err[0] != '\0') {
        printf("  (unavailable: %s)\n", err);
    }
    for (size_t i = 0U; i < n_pcap; i++) {
        printf("  %-24s %s%s\n",
               ifs[i].name,
               ifs[i].description[0] ? ifs[i].description : "",
               ifs[i].is_loopback ? " [loopback]" : "");
    }

#ifdef _WIN32
    memset(err, 0, sizeof(err));
    size_t n_tap = eth_tap_win_list_adapters(ifs, 64U, err, sizeof(err));
    printf("Windows TAP-Windows6 adapters (%zu):\n", n_tap);
    if (n_tap == 0U && err[0] != '\0') {
        printf("  (unavailable: %s)\n", err);
    }
    for (size_t i = 0U; i < n_tap; i++) {
        printf("  %-24s %s\n",
               ifs[i].name,
               ifs[i].description[0] ? ifs[i].description : "");
    }
#endif
}

uint32_t main_enum_vme_displays(const IvoryCoreApi *api, const VmeBus *vme,
                                       MainVmeHeadDesc out[SDL_CONSOLE_MAX_COLOR_HEADS]) {
    if (!api || !vme || !api->vme_bus_get_display_info) {
        return 0U;
    }
    uint32_t count = 0U;
    for (uint32_t s = 0U; s < VME_MAX_DEVICES && count < SDL_CONSOLE_MAX_COLOR_HEADS; s++) {
        for (uint32_t h = 0U; h < 4U && count < SDL_CONSOLE_MAX_COLOR_HEADS; h++) {
            VmeDisplayInfo info;
            memset(&info, 0, sizeof(info));
            if (!api->vme_bus_get_display_info(vme, s, h, &info)) {
                break;
            }
            out[count].slot = s;
            out[count].sub_head = h;
            out[count].info = info;
            count++;
        }
    }
    return count;
}

uint32_t main_find_vme_head_by_kind(const IvoryCoreApi *api, const VmeBus *vme,
                                           VmeCardKind kind) {
    if (!api || !vme || !api->vme_bus_get_slot_info) {
        return 0U;
    }
    MainVmeHeadDesc heads[SDL_CONSOLE_MAX_COLOR_HEADS];
    uint32_t nheads = main_enum_vme_displays(api, vme, heads);
    for (uint32_t i = 0U; i < nheads; i++) {
        VmeSlotInfo sinfo;
        memset(&sinfo, 0, sizeof(sinfo));
        if (api->vme_bus_get_slot_info(vme, heads[i].slot, &sinfo) && sinfo.occupied &&
            sinfo.kind == kind) {
            return i;
        }
    }
    return 0U;
}

static bool main_pv_resolve_vma(void *ctx, uint32_t vma, uint32_t *out_pma) {
    MainPvHostCtx *p = (MainPvHostCtx *)ctx;
    if (!p || !p->core || !p->core->api || !p->core->api->ivory_mem_peek_vma || !p->cpu || !out_pma) {
        return false;
    }
    IvoryWord dummy;
    uint32_t pma = UINT32_C(0xFFFFFFFF);
    if (!p->core->api->ivory_mem_peek_vma(p->cpu, vma, &dummy, &pma)) {
        return false;
    }
    if (pma == UINT32_C(0xFFFFFFFF)) {
        return false;
    }
    *out_pma = pma;
    return true;
}

static bool main_pv_raw_read_pma(void *ctx, uint32_t pma, IvoryWord *out) {
    MainPvHostCtx *p = (MainPvHostCtx *)ctx;
    if (!p || !p->core || !p->core->api || !p->core->api->ivory_mem_raw_read_pma || !p->mem) {
        return false;
    }
    return p->core->api->ivory_mem_raw_read_pma(p->mem, pma, out) == IVORY_OK;
}

static bool main_pv_raw_write_pma(void *ctx, uint32_t pma, IvoryWord val) {
    MainPvHostCtx *p = (MainPvHostCtx *)ctx;
    if (!p || !p->core || !p->core->api || !p->core->api->ivory_mem_raw_write_pma || !p->mem) {
        return false;
    }
    return p->core->api->ivory_mem_raw_write_pma(p->mem, pma, val) == IVORY_OK;
}

static void main_pv_mark_ram_dirty(void *ctx, uint32_t pma_start, uint32_t word_count) {
    MainPvHostCtx *p = (MainPvHostCtx *)ctx;
    if (p && p->core && p->core->api && p->core->api->ivory_mem_mark_ram_dirty && p->mem) {
        p->core->api->ivory_mem_mark_ram_dirty(p->mem, pma_start, word_count);
    }
}

static void main_pv_raise_irq(void *ctx, uint32_t irq_bits) {
    MainPvHostCtx *p = (MainPvHostCtx *)ctx;
    if (p && p->core && p->core->api && p->core->api->vme_ivpv_raise_irq && p->board) {
        p->core->api->vme_ivpv_raise_irq(p->board, irq_bits);
    }
}

static void main_pv_set_rpc_status(void *ctx, uint32_t status_bits) {
    MainPvHostCtx *p = (MainPvHostCtx *)ctx;
    if (p && p->core && p->core->api && p->core->api->vme_ivpv_set_rpc_status && p->board) {
        p->core->api->vme_ivpv_set_rpc_status(p->board, status_bits);
    }
}

static void main_pv_complete_clip_op(void *ctx, uint32_t actual_len, bool ok, bool bump_seq) {
    MainPvHostCtx *p = (MainPvHostCtx *)ctx;
    if (p && p->core && p->core->api && p->core->api->vme_ivpv_complete_clip_op && p->board) {
        p->core->api->vme_ivpv_complete_clip_op(p->board, actual_len, ok, bump_seq);
    }
}

static void main_pv_wake_emu(void *ctx) {
    MainPvHostCtx *p = (MainPvHostCtx *)ctx;
    if (p && p->rt) {
        emu_cond_broadcast(&p->rt->wake_cv);
    }
}

static bool main_pv_get_clipboard(void *ctx, char *buf, size_t cap, size_t *out_len) {
    MainPvHostCtx *p = (MainPvHostCtx *)ctx;
    if (!p || !p->sdl_opened) {
        return false;
    }
    return sdl_console_clipboard_get(buf, cap, out_len);
}

static bool main_pv_set_clipboard(void *ctx, const char *utf8, size_t len) {
    MainPvHostCtx *p = (MainPvHostCtx *)ctx;
    if (!p || !p->sdl_opened) {
        return false;
    }
    return sdl_console_clipboard_set(utf8, len);
}

bool main_pv_is_abs_mouse_active(void *ctx) {
    MainPvHostCtx *p = (MainPvHostCtx *)ctx;
    if (!p || !p->core || !p->core->api || !p->core->api->vme_ivpv_get_ctrl || !p->board) {
        return false;
    }
    uint32_t ctrl = p->core->api->vme_ivpv_get_ctrl(p->board);
    return (ctrl & (PV_CTRL_ENABLE | PV_CTRL_ABS_MOUSE_EN)) ==
           (PV_CTRL_ENABLE | PV_CTRL_ABS_MOUSE_EN);
}

void main_pv_on_abs_mouse(void *ctx, uint8_t screen_id,
                                 uint16_t x, uint16_t y, bool in_window,
                                 uint8_t buttons, int8_t wheel_delta) {
    MainPvHostCtx *p = (MainPvHostCtx *)ctx;
    if (!p) {
        return;
    }
    if (p->rt != NULL) {
        HostInputEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.kind = HOST_IN_PV_MOUSE_ABS;
        ev.pv_screen_id = screen_id;
        ev.pv_x = x;
        ev.pv_y = y;
        ev.pv_in_window = in_window;
        ev.buttons = buttons;
        ev.pv_wheel = wheel_delta;
        host_input_push(p->rt, &ev);
        return;
    }
    if (p->core && p->core->api && p->core->api->vme_ivpv_push_mouse_abs && p->board) {
        p->core->api->vme_ivpv_push_mouse_abs(p->board, screen_id, x, y,
                                              in_window, buttons, wheel_delta);
    }
}

void main_pv_on_clipboard_update(void *ctx) {
    MainPvHostCtx *p = (MainPvHostCtx *)ctx;
    if (p && p->core && p->core->api && p->core->api->vme_ivpv_notify_clip_changed && p->board) {
        p->core->api->vme_ivpv_notify_clip_changed(p->board);
    }
}

bool main_sync_pv_rpc_host(const IvoryCoreApi *api, MerlinBoard *board,
                                  IvoryMem *mem, DebugCtlServer *dbg,
                                  const EmuMachineConfig *mcfg,
                                  PvRpcHost **pv_host_ptr,
                                  MainPvHostCtx *pv_ctx,
                                  bool sdl_opened,
                                  char *err_buf, size_t err_cap) {
    if (!pv_host_ptr || !pv_ctx) {
        return true;
    }
    if (*pv_host_ptr != NULL) {
        if (api && api->vme_ivpv_set_callbacks && board) {
            api->vme_ivpv_set_callbacks(board, NULL);
        }
        pv_rpc_host_destroy(*pv_host_ptr);
        *pv_host_ptr = NULL;
        if (dbg) {
            dbg->pv_rpc_host = NULL;
        }
    }

    if (!api || !board || !mcfg || !mcfg->vme_ivpv) {
        return true;
    }
    /* Verify IVPV is actually attached on VMEbus (may be skipped on base-0 FrameThrower CCU overlap) */
    IvpvStatusSnapshot pv_st;
    memset(&pv_st, 0, sizeof(pv_st));
    if (!api->vme_ivpv_get_status || !api->vme_ivpv_get_status(board, &pv_st) || !pv_st.present) {
        return true;
    }

    pv_ctx->sdl_opened = sdl_opened;
    PvRpcHostConfig hcfg;
    memset(&hcfg, 0, sizeof(hcfg));
    hcfg.mem = mem;
    hcfg.host_fs_root = (mcfg->pv_host_dir[0] != '\0') ? mcfg->pv_host_dir : NULL;
    hcfg.clipboard_main_thread_only = sdl_opened;
    hcfg.cb.ctx = pv_ctx;
    hcfg.cb.resolve_vma = main_pv_resolve_vma;
    hcfg.cb.raw_read_pma = main_pv_raw_read_pma;
    hcfg.cb.raw_write_pma = main_pv_raw_write_pma;
    hcfg.cb.mark_ram_dirty = main_pv_mark_ram_dirty;
    hcfg.cb.raise_pv_irq = main_pv_raise_irq;
    hcfg.cb.set_rpc_status = main_pv_set_rpc_status;
    hcfg.cb.complete_clip_op = main_pv_complete_clip_op;
    hcfg.cb.wake_emu = main_pv_wake_emu;
    hcfg.cb.get_clipboard = sdl_opened ? main_pv_get_clipboard : NULL;
    hcfg.cb.set_clipboard = sdl_opened ? main_pv_set_clipboard : NULL;

    PvRpcHost *h = pv_rpc_host_create(&hcfg, err_buf, err_cap);
    if (!h) {
        return false;
    }
    *pv_host_ptr = h;
    if (dbg) {
        dbg->pv_rpc_host = h;
    }
    if (api->vme_ivpv_set_callbacks) {
        IvpvHostCallbacks ivpv_cb;
        pv_rpc_host_fill_ivpv_callbacks(h, &ivpv_cb);
        api->vme_ivpv_set_callbacks(board, &ivpv_cb);
    }
    return true;
}

bool main_sync_vme_cards(const IvoryCoreApi *api, MerlinBoard *board,
                                const EmuMachineConfig *mcfg,
                                char *err_buf, size_t err_cap) {
    if (!api || !board || !mcfg) {
        return true;
    }
    if (board->vme && api->vme_bus_get_slot_info && api->vme_bus_unregister) {
        for (uint32_t s = 0U; s < VME_MAX_DEVICES; s++) {
            VmeSlotInfo info;
            if (api->vme_bus_get_slot_info(board->vme, s, &info) && info.occupied &&
                (info.kind == VME_CARD_UNIVISION || info.kind == VME_CARD_FRAMETHROWER ||
                 info.kind == VME_CARD_IVPV || info.kind == VME_CARD_IVFB)) {
                (void)api->vme_bus_unregister(board->vme, s);
            }
        }
    }
    board->pv_idle_yield_us = 0U;

    if (mcfg->vme_framethrower && api->vme_framethrower_attach_config) {
        uint32_t ft_base = (mcfg->framethrower_base_addr != VME_FRAMETHROWER_BASE_DEFAULT)
                               ? mcfg->framethrower_base_addr
                               : (mcfg->vme_univision ? VME_FRAMETHROWER_BASE_DEFAULT
                                                      : mcfg->color_base_addr);
        if (ft_base != VME_FRAMETHROWER_BASE_DEFAULT &&
            (ft_base & (VME_FRAMETHROWER_WINDOW_SIZE - 1U)) != 0U) {
            if (err_buf && err_cap > 0U) {
                snprintf(err_buf, err_cap,
                         "FrameThrower base 0x%08X must be 512 MiB aligned", ft_base);
            }
            for (uint32_t h = 0U; h < SDL_CONSOLE_MAX_COLOR_HEADS; h++) {
                sdl_console_set_color_head_enabled(&board->console, h, false);
            }
            sdl_console_set_color_primary(&board->console, false);
            return false;
        }
        FrameThrowerConfig ft_cfg;
        vme_framethrower_config_init(&ft_cfg);
        ft_cfg.boards = (mcfg->framethrower_boards == VME_FRAMETHROWER_BOARDS_1)
                            ? VME_FRAMETHROWER_BOARDS_1
                        : (mcfg->framethrower_boards == VME_FRAMETHROWER_BOARDS_4)
                            ? VME_FRAMETHROWER_BOARDS_4
                            : VME_FRAMETHROWER_BOARDS_AUTO;
        ft_cfg.ccu_primary = mcfg->color_primary;
        ft_cfg.mode = FT_MODE_AUTO;
        ft_cfg.strict_hazards = mcfg->framethrower_strict;
        ft_cfg.fpu_enabled = mcfg->framethrower_fpu;
        ft_cfg.avp_mask = mcfg->framethrower_avp_mask;
        if (strcmp(mcfg->framethrower_video_in, "gradient") == 0) {
            ft_cfg.video_pattern = FT_VIDEO_PATTERN_GRADIENT;
        } else if (mcfg->framethrower_video_in[0] != '\0' &&
                   strcmp(mcfg->framethrower_video_in, "bars") != 0) {
            ft_cfg.video_pattern = FT_VIDEO_PATTERN_HOST;
        } else {
            ft_cfg.video_pattern = FT_VIDEO_PATTERN_BARS;
        }

        uint32_t slot = 0U;
        IvoryStatus st = api->vme_framethrower_attach_config(board, ft_base, &ft_cfg, &slot);
        if (st != IVORY_OK) {
            if (err_buf && err_cap > 0U) {
                snprintf(err_buf, err_cap, "FrameThrower attach failed: %s",
                         debug_ctl_status_name(st));
            }
            for (uint32_t h = 0U; h < SDL_CONSOLE_MAX_COLOR_HEADS; h++) {
                sdl_console_set_color_head_enabled(&board->console, h, false);
            }
            sdl_console_set_color_primary(&board->console, false);
            return false;
        }
    }
    if (mcfg->vme_univision && api->vme_univision_attach) {
        uint32_t w = (mcfg->univision_width >= 64U &&
                      mcfg->univision_width <= UNIVISION_FB_STRIDE_PIXELS)
                         ? mcfg->univision_width
                         : UNIVISION_DEFAULT_WIDTH;
        uint32_t h = (mcfg->univision_height >= 64U &&
                      mcfg->univision_height <= UNIVISION_FB_MAX_HEIGHT)
                         ? mcfg->univision_height
                         : UNIVISION_DEFAULT_HEIGHT;
        uint32_t uni_base = (mcfg->univision_base_addr != UINT32_C(0xFFFFFFFF))
                                ? mcfg->univision_base_addr
                                : ((!mcfg->vme_framethrower &&
                                    mcfg->color_base_addr != UINT32_C(0xFFFFFFFF))
                                       ? mcfg->color_base_addr
                                       : VME_UNIVISION_DEFAULT_BASE);
        uint32_t slot = 0U;
        IvoryStatus st = api->vme_univision_attach(board, uni_base, w, h, 32U, &slot);
        if (st != IVORY_OK) {
            if (err_buf && err_cap > 0U) {
                snprintf(err_buf, err_cap, "Univision UDC-3400 attach failed: %s",
                         debug_ctl_status_name(st));
            }
            for (uint32_t hi = 0U; hi < SDL_CONSOLE_MAX_COLOR_HEADS; hi++) {
                sdl_console_set_color_head_enabled(&board->console, hi, false);
            }
            sdl_console_set_color_primary(&board->console, false);
            return false;
        }
    }

    if (mcfg->vme_ivpv && api->vme_ivpv_attach) {
        uint32_t slot = 0U;
        IvoryStatus st = api->vme_ivpv_attach(board, VME_IVPV_DEFAULT_BASE, &slot);
        if (st != IVORY_OK) {
            if (err_buf && err_cap > 0U) {
                snprintf(err_buf, err_cap, "IVPV attach failed: %s",
                         debug_ctl_status_name(st));
            }
            return false;
        }
    }

    if (mcfg->vme_ivfb && api->vme_ivfb_attach) {
        uint32_t nh = (mcfg->ivfb_heads >= 1U && mcfg->ivfb_heads <= VME_IVFB_MAX_HEADS)
                          ? mcfg->ivfb_heads
                          : 1U;
        uint32_t slot = 0U;
        IvoryStatus st = api->vme_ivfb_attach(board, VME_IVFB_DEFAULT_BASE, nh, &slot);
        if (st != IVORY_OK) {
            if (err_buf && err_cap > 0U) {
                snprintf(err_buf, err_cap, "IVFB attach failed: %s",
                         debug_ctl_status_name(st));
            }
            return false;
        }
    }

    MainVmeHeadDesc heads[SDL_CONSOLE_MAX_COLOR_HEADS];
    uint32_t nheads = main_enum_vme_displays(api, board->vme, heads);
    bool is_primary = mcfg->vme_framethrower && mcfg->color_primary;
    sdl_console_set_color_primary(&board->console, is_primary);
    for (uint32_t h = 0U; h < SDL_CONSOLE_MAX_COLOR_HEADS; h++) {
        bool en = (h < nheads);
        sdl_console_set_color_head_enabled(&board->console, h, en);
        if (en && mcfg->color_headless && !(is_primary && h == 0U)) {
            sdl_console_set_color_head_visible(&board->console, h, false);
        }
    }
    board->console.slb_switchpack = is_primary ? XL1200_SLB_SWITCHPACK_CCU_SONY
                                               : XL1200_SLB_SWITCHPACK_BW;
    if (is_primary) {
        if (!nvram_mk48t02_fep_options_valid(&board->nvram) ||
            board->nvram.ram[5] != MERLIN_NVRAM_FEP_COLOR_FRAMETHROWER ||
            board->nvram.ram[8] == 0U) {
            nvram_mk48t02_set_fep_color_options(&board->nvram,
                                                MERLIN_NVRAM_FEP_COLOR_FRAMETHROWER,
                                                0U, 2U, 1U);
        }
    } else if (nvram_mk48t02_fep_options_valid(&board->nvram) &&
               board->nvram.ram[5] == MERLIN_NVRAM_FEP_COLOR_FRAMETHROWER) {
        nvram_mk48t02_set_fep_color_options(&board->nvram,
                                            MERLIN_NVRAM_FEP_COLOR_NONE,
                                            0U, 0U, 0U);
    }
    return true;
}

void main_apply_identity_and_nvram(const IvoryCoreApi *api, MerlinBoard *board,
                                          const EmuMachineConfig *mcfg) {
    if (!api || !board || !mcfg) {
        return;
    }
    if (api->merlin_set_identity) {
        api->merlin_set_identity(board, &mcfg->identity);
    } else if (mcfg->has_custom_mac && api->merlin_set_mac) {
        api->merlin_set_mac(board, mcfg->identity.mac_addr);
    }

    if (mcfg->nvram_path[0] != '\0' && file_exists_readable(mcfg->nvram_path) &&
        api->nvram_mk48t02_load_file) {
        IvoryStatus nst = api->nvram_mk48t02_load_file(&board->nvram, mcfg->nvram_path);
        if (nst != IVORY_OK) {
            fprintf(stderr, "warning: failed to load NVRAM '%s' (status %d: %s)\n",
                    mcfg->nvram_path, (int)nst, debug_ctl_status_name(nst));
        } else {
            if (mcfg->has_custom_mac && api->merlin_set_mac) {
                /* Keep NVRAM[0x20..0x25] synchronized with configured MAC */
                api->merlin_set_mac(board, mcfg->identity.mac_addr);
            }
            if (mcfg->identity.update_rtc_offset) {
                board->nvram.time_offset_sec = mcfg->identity.rtc_offset_sec;
            }
        }
    }

    /* Synchronize SLB switchpack & MERLIN-NVRAM-FEP-OPTIONS with FrameThrower CCU mode */
    bool is_primary = mcfg->vme_framethrower && mcfg->color_primary;
    board->console.slb_switchpack = is_primary ? XL1200_SLB_SWITCHPACK_CCU_SONY
                                               : XL1200_SLB_SWITCHPACK_BW;
    if (is_primary) {
        if (!nvram_mk48t02_fep_options_valid(&board->nvram) ||
            board->nvram.ram[5] != MERLIN_NVRAM_FEP_COLOR_FRAMETHROWER ||
            board->nvram.ram[8] == 0U) {
            nvram_mk48t02_set_fep_color_options(&board->nvram,
                                                MERLIN_NVRAM_FEP_COLOR_FRAMETHROWER,
                                                0U, 2U, 1U);
        }
    } else if (nvram_mk48t02_fep_options_valid(&board->nvram) &&
               board->nvram.ram[5] == MERLIN_NVRAM_FEP_COLOR_FRAMETHROWER) {
        nvram_mk48t02_set_fep_color_options(&board->nvram,
                                            MERLIN_NVRAM_FEP_COLOR_NONE,
                                            0U, 0U, 0U);
    }
}

void perform_cold_power_reset(IvoryCpu *cpu, MerlinBoard *board,
                                     DebugCtlServer *dbg,
                                     const EmuMachineConfig *mcfg,
                                     bool *halt_announced,
                                     IvoryStatus *run_status) {
    char err_buf[256];
    memset(err_buf, 0, sizeof(err_buf));
    IvoryStatus st = debug_ctl_power_reset(dbg, cpu, board, true, err_buf, sizeof(err_buf));
    if (st != IVORY_OK) {
        fprintf(stderr, "\n[PANEL] Cold Power Reset failed: %s\n",
                err_buf[0] != '\0' ? err_buf : debug_ctl_status_name(st));
        fflush(stderr);
        return;
    }
    if (dbg && dbg->core && dbg->core->api && mcfg) {
        main_apply_identity_and_nvram(dbg->core->api, board, mcfg);
        merlin_sync_eco_from_mem(board, cpu ? cpu->mem : NULL);
        if (cpu && cpu->mem && dbg->core->api->ivory_boot_comm_init_xl1200) {
            dbg->core->api->ivory_boot_comm_init_xl1200(cpu->mem);
        }
    }
    if (halt_announced) {
        *halt_announced = false;
    }
    if (run_status) {
        *run_status = IVORY_OK;
    }
    printf("\n[PANEL] Cold Power Reset (RAM/VRAM/IO-SRAM wiped -> 0x%08X)\n",
           (uint32_t)cpu->pc.q.pointer);
    fflush(stdout);
}

