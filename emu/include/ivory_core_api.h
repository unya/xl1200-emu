/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_core_api.h — Hot-Reloadable libivory_core.so Function-Table ABI
 *
 * From-scratch C11 ABI contract between the thin host shell (main.c, sdl_console.c,
 * debug_ctl.c, snapshot.c, loader.c) and the dynamically reloadable emulator core
 * (libivory_core.so: mem.c, cpu.c, isa_*.c, merlin.c, nvram_mk48t02.c,
 * scsi_wd33c93.c, console_hw.c, eth_82586.c, core_export.c).
 */

#ifndef IVORY_CORE_API_H
#define IVORY_CORE_API_H

#include "ivory_emu.h"

#ifdef __cplusplus
extern "C" {
#endif

#define IVORY_CORE_ABI_VERSION 8U

#if defined(_WIN32)
#  if defined(IVORY_BUILDING_CORE_DLL)
#    define IVORY_CORE_EXPORT __declspec(dllexport)
#  else
#    define IVORY_CORE_EXPORT
#  endif
#elif defined(__GNUC__) || defined(__clang__)
#  define IVORY_CORE_EXPORT __attribute__((visibility("default")))
#else
#  define IVORY_CORE_EXPORT
#endif

/* Forward declarations for VME extension structs (defined in ivory_pv_host.h / ivory_framethrower.h) */
struct IvpvHostCallbacks;
struct IvpvStatusSnapshot;
struct FrameThrowerConfig;
struct FrameThrowerStatus;
struct FrameThrowerBoardStatus;
struct FrameThrowerBoardRegs;
struct FrameThrowerHazardEntry;

typedef struct IvoryCoreApi {
    uint32_t    abi_version;
    uint32_t    struct_size;
    uint32_t    cpu_size;
    uint32_t    mem_size;
    uint32_t    board_size;
    const char *build_id;
    uint32_t    ft_ctx_version;
    uint32_t    ft_ctx_size;

    /* Memory subsystem (mem.c) */
    IvoryStatus (*ivory_mem_init)(IvoryMem *mem, uint32_t ram_words, MerlinBoard *board);
    void        (*ivory_mem_destroy)(IvoryMem *mem);
    void        (*ivory_mem_reset)(IvoryMem *mem);
    void        (*ivory_boot_comm_init_xl1200)(IvoryMem *mem);
    IvoryStatus (*ivory_mem_raw_read_pma)(IvoryMem *mem, uint32_t pma, IvoryWord *out);
    IvoryStatus (*ivory_mem_raw_write_pma)(IvoryMem *mem, uint32_t pma, IvoryWord val);
    IvoryStatus (*ivory_mem_cycle_read)(IvoryCpu *cpu, uint32_t vma, IvoryDataType addr_dtp,
                                        IvoryMemCycle cycle, IvoryWord *out,
                                        uint32_t *resolved_vma);
    IvoryStatus (*ivory_mem_cycle_write)(IvoryCpu *cpu, uint32_t vma, IvoryDataType addr_dtp,
                                         IvoryMemCycle cycle, IvoryWord val,
                                         uint32_t *resolved_vma);
    void        (*ivory_mem_invalidate_map_cache)(IvoryMem *mem);
    void        (*ivory_mem_invalidate_map_entry)(IvoryMem *mem, uint32_t vma);
    void        (*ivory_mem_load_map_entry)(IvoryMem *mem, uint32_t vma, uint32_t pht1_raw,
                                            bool only_if_matching);
    bool        (*ivory_mem_peek_pma)(const IvoryMem *mem, uint32_t pma, IvoryWord *out);
    bool        (*ivory_mem_peek_vma)(const IvoryCpu *cpu, uint32_t vma, IvoryWord *out,
                                      uint32_t *out_pma);
    void        (*ivory_mem_mark_ram_dirty)(IvoryMem *mem, uint32_t pma_start, uint32_t word_count);
    void        (*ivory_mem_clear_dirty_bitmaps)(IvoryMem *mem);
    bool        (*ivory_mem_watch_add)(IvoryMem *mem, bool is_vma, uint32_t addr, uint32_t *out_idx);
    bool        (*ivory_mem_watch_clear)(IvoryMem *mem, int idx);
    void        (*ivory_mem_watch_clear_hit)(IvoryMem *mem);

    /* CPU core (cpu.c) */
    void        (*ivory_cpu_init)(IvoryCpu *cpu, IvoryMem *mem);
    void        (*ivory_cpu_reset)(IvoryCpu *cpu, uint32_t entry_vma);
    IvoryStatus (*ivory_cpu_assert_reset_pin)(IvoryCpu *cpu);
    IvoryStatus (*ivory_cpu_assert_init)(IvoryCpu *cpu);
    IvoryStatus (*ivory_cpu_step)(IvoryCpu *cpu);
    IvoryStatus (*ivory_cpu_run)(IvoryCpu *cpu, uint64_t max_steps,
                                 uint32_t break_vma, bool has_break);
    IvoryStatus (*ivory_cpu_read_stack)(IvoryCpu *cpu, uint32_t vma, IvoryWord *out);
    IvoryStatus (*ivory_cpu_write_stack)(IvoryCpu *cpu, uint32_t vma, IvoryWord val);
    IvoryStatus (*ivory_cpu_read_internal_reg)(IvoryCpu *cpu, uint16_t reg_no, IvoryWord *out);
    IvoryStatus (*ivory_cpu_write_internal_reg)(IvoryCpu *cpu, uint16_t reg_no, IvoryWord val);
    void        (*ivory_cpu_dump_state)(const IvoryCpu *cpu, FILE *out);

    /* Merlin-II motherboard & timers (merlin.c) */
    void        (*merlin_init)(MerlinBoard *board, bool headless);
    void        (*merlin_destroy)(MerlinBoard *board);
    void        (*merlin_reset)(MerlinBoard *board);
    void        (*merlin_warm_reset)(MerlinBoard *board);
    void        (*merlin_set_mac)(MerlinBoard *board, const uint8_t mac[6]);
    void        (*merlin_set_identity)(MerlinBoard *board, const MerlinIdentityConfig *cfg);
    void        (*merlin_tick)(MerlinBoard *board, IvoryCpu *cpu, uint64_t delta_us);
    uint64_t    (*merlin_us_until_next_timer_irq)(const MerlinBoard *board);
    void        (*merlin_refresh_irq_cache)(MerlinBoard *board);
    bool        (*merlin_irq_asserted)(const MerlinBoard *board);
    bool        (*merlin_high_prio_irq_asserted)(const MerlinBoard *board);
    bool        (*merlin_low_prio_irq_asserted)(const MerlinBoard *board);
    IvoryStatus (*merlin_io_read)(MerlinBoard *board, uint32_t pma, IvoryWord *out);
    IvoryStatus (*merlin_io_write)(MerlinBoard *board, uint32_t pma, IvoryWord val);

    /* Console & serial hardware (console_hw.c) */
    void        (*console_hw_init)(Xl1200Console *con, bool headless);
    void        (*console_hw_reset)(Xl1200Console *con);
    void        (*console_hw_push_key)(Xl1200Console *con, uint16_t key_packet);
    void        (*console_hw_push_mouse)(Xl1200Console *con, int32_t dx, int32_t dy,
                                         uint8_t buttons);
    bool        (*console_hw_push_ascii)(Xl1200Console *con, int ch);
    bool        (*console_hw_push_named_key)(Xl1200Console *con, const char *name,
                                             bool down, bool up);
    void        (*console_hw_set_serial_callbacks)(Xl1200Console *con,
                                                   const Xl1200SerialCallbacks *cb);
    bool        (*console_hw_push_serial_rx)(Xl1200Console *con, uint8_t channel,
                                             uint8_t byte_val);
    bool        (*console_hw_pop_serial_tx)(Xl1200Console *con, uint8_t channel,
                                            uint8_t *out_byte);

    /* NVRAM / TOD clock (nvram_mk48t02.c) */
    IvoryStatus (*nvram_mk48t02_load_file)(Mk48t02Nvram *nvram, const char *path);
    IvoryStatus (*nvram_mk48t02_save_file)(const Mk48t02Nvram *nvram, const char *path);

    /* WD33C93A SCSI & sparse overlays (scsi_wd33c93.c) */
    IvoryStatus (*scsi_wd33c93_attach_disk)(Wd33c93Scsi *scsi, uint8_t target_id,
                                            const char *image_path, bool read_only);
    IvoryStatus (*scsi_wd33c93_attach_cdrom)(Wd33c93Scsi *scsi, uint8_t target_id,
                                             const char *image_path);
    IvoryStatus (*scsi_wd33c93_attach_tape)(Wd33c93Scsi *scsi, uint8_t target_id,
                                            const char *image_path, bool read_only);
    IvoryStatus (*scsi_wd33c93_attach_disk_overlay)(Wd33c93Scsi *scsi, uint8_t target_id,
                                                    const char *base_path,
                                                    const char *overlay_path);
    void        (*scsi_wd33c93_detach_target)(Wd33c93Scsi *scsi, uint8_t target_id);
    void        (*scsi_wd33c93_detach_all)(Wd33c93Scsi *scsi);
    IvoryStatus (*scsi_wd33c93_export_overlay)(const Wd33c93Scsi *scsi, uint8_t target_id,
                                               ScsiOverlayBlock **out_blocks,
                                               uint32_t *out_count);
    void        (*scsi_wd33c93_free_overlay_blocks)(ScsiOverlayBlock *blocks, uint32_t count);
    IvoryStatus (*scsi_wd33c93_import_overlay)(Wd33c93Scsi *scsi, uint8_t target_id,
                                               const ScsiOverlayBlock *blocks, uint32_t count);

    /* Intel 82586 Ethernet (eth_82586.c) */
    void        (*eth_82586_set_callbacks)(Eth82586 *eth, const EthHostCallbacks *cb,
                                           const char *label);
    void        (*eth_82586_close)(Eth82586 *eth);
    void        (*eth_82586_poll_rx)(Eth82586 *eth, IvoryWord *io_sram, uint32_t io_sram_words);
    bool        (*eth_82586_irq_pending)(const Eth82586 *eth);

    /* Merlin-II VMEbus & VIC068 bridge (vme_bus.c) */
    void        (*vme_bus_reset)(VmeBus *bus);
    IvoryStatus (*vme_bus_register)(VmeBus *bus, uint32_t base_addr, uint32_t size_bytes,
                                    uint8_t addr_space_mask, uint8_t irq_vector,
                                    void *ctx, const VmeDeviceOps *ops, uint32_t *out_slot);
    IvoryStatus (*vme_bus_unregister)(VmeBus *bus, uint32_t slot_index);
    uint32_t    (*vme_bus_slot_count)(const VmeBus *bus);
    bool        (*vme_bus_get_slot_info)(const VmeBus *bus, uint32_t slot_index, VmeSlotInfo *out);
    bool        (*vme_bus_get_display_info)(const VmeBus *bus, uint32_t slot_index,
                                            uint32_t head_idx, VmeDisplayInfo *out);
    bool        (*vme_bus_render_rgba)(const VmeBus *bus, uint32_t slot_index, uint32_t head_idx,
                                       uint32_t *rgba_out, uint32_t max_pixels);
    void        (*vme_bus_rebind_ops)(VmeBus *bus);

    /* Built-in VMEbus expansion cards (vme_univision.c, vme_ivpv.c, vme_ivfb.c, vme_framethrower.c) */
    IvoryStatus (*vme_univision_attach)(MerlinBoard *board, uint32_t vme_base,
                                        uint32_t width, uint32_t height,
                                        uint8_t default_bpp, uint32_t *out_slot);
    uint32_t    (*vme_univision_set_sync_size)(MerlinBoard *board, uint32_t width,
                                               uint32_t height);
    IvoryStatus (*vme_ivpv_attach)(MerlinBoard *board, uint32_t vme_base,
                                   uint32_t *out_slot);
    void        (*vme_ivpv_set_callbacks)(MerlinBoard *board,
                                          const struct IvpvHostCallbacks *cb);
    void        (*vme_ivpv_push_mouse_abs)(MerlinBoard *board, uint8_t screen_id,
                                           uint16_t x, uint16_t y, bool in_window,
                                           uint8_t buttons, int8_t wheel_delta);
    void        (*vme_ivpv_raise_irq)(MerlinBoard *board, uint32_t irq_bits);
    void        (*vme_ivpv_set_rpc_status)(MerlinBoard *board, uint32_t status_bits);
    void        (*vme_ivpv_complete_clip_op)(MerlinBoard *board, uint32_t actual_len,
                                             bool ok, bool bump_seq);
    void        (*vme_ivpv_notify_clip_changed)(MerlinBoard *board);
    uint32_t    (*vme_ivpv_get_ctrl)(const MerlinBoard *board);
    bool        (*vme_ivpv_get_status)(const MerlinBoard *board,
                                       struct IvpvStatusSnapshot *out);
    size_t      (*vme_ivpv_save_state)(const MerlinBoard *board, uint8_t *buf, size_t cap);
    IvoryStatus (*vme_ivpv_load_state)(MerlinBoard *board, const uint8_t *buf, size_t len);
    IvoryStatus (*vme_ivfb_attach)(MerlinBoard *board, uint32_t vme_base,
                                   uint32_t num_heads, uint32_t *out_slot);
    uint32_t    (*vme_ivfb_head_count)(const MerlinBoard *board);
    size_t      (*vme_ivfb_save_state)(const MerlinBoard *board, uint8_t *buf, size_t cap);
    IvoryStatus (*vme_ivfb_load_state)(MerlinBoard *board, const uint8_t *buf, size_t len);
    uint32_t    (*vme_framethrower_set_sync_size)(MerlinBoard *board,
                                                  uint32_t width, uint32_t height);
    size_t      (*vme_framethrower_serialize)(const MerlinBoard *board,
                                              uint8_t *dst, size_t dst_cap);
    IvoryStatus (*vme_framethrower_deserialize)(MerlinBoard *board,
                                                const uint8_t *src, size_t src_len);
    bool        (*vme_framethrower_get_status)(const MerlinBoard *board,
                                               struct FrameThrowerStatus *out);
    /* ABI v6 FrameThrower LLE, validation, COW checkpoint bridge & debug queries */
    IvoryStatus (*vme_framethrower_attach_config)(MerlinBoard *board, uint32_t vme_base,
                                                  const struct FrameThrowerConfig *cfg,
                                                  uint32_t *out_slot);
    IvoryStatus (*vme_framethrower_validate)(const MerlinBoard *board,
                                             const uint8_t *src, size_t src_len,
                                             char *err_buf, size_t err_cap);
    bool        (*vme_framethrower_has_active_lle)(const MerlinBoard *board);
    bool        (*vme_framethrower_ctx_meta)(const MerlinBoard *board,
                                             uint32_t *out_version,
                                             uint32_t *out_size);
    size_t      (*vme_framethrower_ckpt_ctrl_size)(const MerlinBoard *board);
    size_t      (*vme_framethrower_ckpt_save_ctrl)(const MerlinBoard *board,
                                                   uint8_t *dst, size_t dst_cap);
    IvoryStatus (*vme_framethrower_ckpt_validate_ctrl)(const MerlinBoard *board,
                                                       const uint8_t *src, size_t src_len,
                                                       char *err_buf, size_t err_cap);
    IvoryStatus (*vme_framethrower_ckpt_restore_ctrl)(MerlinBoard *board,
                                                      const uint8_t *src, size_t src_len);
    uint32_t    (*vme_framethrower_ckpt_page_count)(const MerlinBoard *board);
    bool        (*vme_framethrower_ckpt_take_dirty_mask)(MerlinBoard *board,
                                                         uint64_t *bitmap_out,
                                                         size_t bitmap_words);
    bool        (*vme_framethrower_ckpt_read_page)(const MerlinBoard *board,
                                                   uint32_t page_idx,
                                                   uint8_t out_4k[4096]);
    bool        (*vme_framethrower_ckpt_write_page)(MerlinBoard *board,
                                                    uint32_t page_idx,
                                                    const uint8_t in_4k[4096]);
    void        (*vme_framethrower_ckpt_mark_all_dirty)(MerlinBoard *board);
    void        (*vme_framethrower_ckpt_post_restore)(MerlinBoard *board);
    bool        (*vme_framethrower_get_board_status)(const MerlinBoard *board,
                                                     uint32_t slot,
                                                     struct FrameThrowerBoardStatus *out);
    bool        (*vme_framethrower_get_board_regs)(const MerlinBoard *board,
                                                   uint32_t slot,
                                                   struct FrameThrowerBoardRegs *out);
    uint32_t    (*vme_framethrower_get_hazards)(const MerlinBoard *board,
                                                struct FrameThrowerHazardEntry *out_entries,
                                                uint32_t max_entries,
                                                uint64_t *out_total_count);
    bool        (*vme_framethrower_disasm_asq)(const MerlinBoard *board,
                                               uint32_t slot, uint32_t addr,
                                               char *out_buf, size_t out_cap,
                                               uint32_t *out_bank0, uint32_t *out_bank1);
    size_t      (*vme_framethrower_disasm_words)(uint32_t addr,
                                                 uint32_t bank0, uint32_t bank1,
                                                 char *out_buf, size_t out_cap);
    bool        (*vme_framethrower_read_spad)(const MerlinBoard *board,
                                              uint32_t slot, uint32_t spad_addr,
                                              uint32_t *out_words, uint32_t count);
    uint32_t    (*vme_framethrower_debug_step)(MerlinBoard *board,
                                               int32_t slot_or_neg1_all,
                                               uint32_t steps);
    uint32_t    (*vme_framethrower_step_cycles)(MerlinBoard *board, uint32_t cycles);
    bool        (*vme_framethrower_set_video_frame)(MerlinBoard *board,
                                                    const uint32_t *rgba,
                                                    uint32_t width, uint32_t height,
                                                    uint32_t frame_seq);

    /* National DP8466 ESDI, Secondary I/O Boards (Slots 1 & 2) & VME Slave Buffer */
    IvoryStatus (*merlin_io_enable_slot)(MerlinBoard *board, uint8_t slot, bool enable);
    bool        (*merlin_io_slot_enabled)(const MerlinBoard *board, uint8_t slot);
    void        (*merlin_io_set_mac)(MerlinBoard *board, uint8_t slot, const uint8_t mac[6]);
    void        (*merlin_io_set_eth_callbacks)(MerlinBoard *board, uint8_t slot,
                                               const EthHostCallbacks *cb, const char *label);
    IvoryStatus (*merlin_io_attach_scsi_disk)(MerlinBoard *board, uint8_t slot, uint8_t target_id,
                                              const char *image_path, bool read_only);
    IvoryStatus (*merlin_io_attach_scsi_disk_overlay)(MerlinBoard *board, uint8_t slot,
                                                      uint8_t target_id,
                                                      const char *base_path,
                                                      const char *overlay_path);
    IvoryStatus (*merlin_io_attach_scsi_cdrom)(MerlinBoard *board, uint8_t slot, uint8_t target_id,
                                               const char *image_path);
    IvoryStatus (*merlin_io_attach_scsi_tape)(MerlinBoard *board, uint8_t slot, uint8_t target_id,
                                              const char *image_path, bool read_only);
    IvoryStatus (*merlin_esdi_attach_disk)(MerlinBoard *board, uint8_t io_slot,
                                           uint8_t port, uint8_t drive_id,
                                           const char *image_path, bool read_only);
    IvoryStatus (*merlin_esdi_attach_disk_overlay)(MerlinBoard *board, uint8_t io_slot,
                                                   uint8_t port, uint8_t drive_id,
                                                   const char *base_path,
                                                   const char *overlay_path);
    void        (*merlin_esdi_detach_disk)(MerlinBoard *board, uint8_t io_slot, uint8_t drive_id);
    bool        (*vme_bus_slave_read32)(const VmeBus *bus, uint32_t word_offset, uint32_t *out);
    bool        (*vme_bus_slave_write32)(VmeBus *bus, uint32_t word_offset, uint32_t val);
    void        (*vme_bus_raise_slave_irq)(VmeBus *bus);

    /* ABI v8: DUSCC line params, secondary I/O serial & heap peripheral snapshots */
    void        (*console_hw_tick)(Xl1200Console *con, uint64_t delta_us);
    bool        (*console_hw_get_line_params)(const Xl1200Console *con, uint8_t channel,
                                              Xl1200SerialLineParams *out);
    size_t      (*console_hw_save_ext_state)(const MerlinBoard *board, uint8_t *buf, size_t cap);
    IvoryStatus (*console_hw_load_ext_state)(MerlinBoard *board, const uint8_t *buf, size_t len);
    void        (*merlin_io_set_serial_callbacks)(MerlinBoard *board, uint8_t slot,
                                                  const Xl1200SerialCallbacks *cb,
                                                  const Xl1200SerialExtCallbacks *ext_cb);
    bool        (*merlin_io_get_serial_line_params)(const MerlinBoard *board, uint8_t slot,
                                                    uint8_t local_ch, Xl1200SerialLineParams *out);
    size_t      (*merlin_esdi_save_state)(const MerlinBoard *board, uint8_t *buf, size_t cap);
    IvoryStatus (*merlin_esdi_load_state)(MerlinBoard *board, const uint8_t *buf, size_t len);
    size_t      (*merlin_extra_io_save_state)(const MerlinBoard *board, uint8_t *buf, size_t cap);
    IvoryStatus (*merlin_extra_io_load_state)(MerlinBoard *board, const uint8_t *buf, size_t len);
} IvoryCoreApi;

typedef const IvoryCoreApi *(*IvoryCoreGetApiFn)(void);

/* Exported symbol in libivory_core.so (and static builds) */
IVORY_CORE_EXPORT const IvoryCoreApi *ivory_core_get_api(void);

struct IvoryCoreLoader {
    void               *dl_handle;
    char                source_path[512];
    char                active_tmp_path[512];
    uint32_t            generation;
    uint32_t            reload_count;
    bool                owned_dl;
    const IvoryCoreApi *api;
};

void        ivory_core_loader_init_static(IvoryCoreLoader *loader, const IvoryCoreApi *api);
IvoryStatus ivory_core_loader_open(IvoryCoreLoader *loader, const char *so_path,
                                   char *err_buf, size_t err_cap);
IvoryStatus ivory_core_loader_reload(IvoryCoreLoader *loader, const char *so_path_or_null,
                                     char *err_buf, size_t err_cap);
IvoryStatus ivory_core_loader_reload_checked(IvoryCoreLoader *loader,
                                             const char *so_path_or_null,
                                             const MerlinBoard *board_or_null,
                                             char *err_buf, size_t err_cap);
void        ivory_core_loader_close(IvoryCoreLoader *loader);

/*
 * Returns true when a running (non-halted) CPU is already interactively in
 * Boot PROM / FEP (not running Lisp): either no 0o5101 reset-trap handler
 * is installed yet, or CR.trap_mode == FEP while running on the FEP stack
 * (0xF8000000..0xF8000FFF) rather than a transient Lisp 0o5107 callout.
 */
static inline bool ivory_host_cpu_in_fep_shell(const IvoryCoreApi *api,
                                               const IvoryCpu *cpu) {
    if (!api || !cpu || cpu->halted) {
        return false;
    }
    if (cpu->cr.bits.trap_mode == IVORY_TRAP_MODE_FEP &&
        cpu->fp.q.pointer >= IVORY_VMA_EQUALS_PMA_BASE &&
        cpu->fp.q.pointer < (IVORY_VMA_EQUALS_PMA_BASE + UINT32_C(0x1000))) {
        return true;
    }
    if (cpu->mem && api->ivory_mem_peek_vma) {
        IvoryWord vec = ivory_make_word(IVORY_CDR_NEXT, DTP_NULL, 0U);
        uint32_t vec_vma = IVORY_TRAP_VECTOR_BASE_VMA + (uint32_t)IVORY_TRAP_RESET;
        if (!api->ivory_mem_peek_vma(cpu, vec_vma, &vec, NULL)) {
            return true;
        }
        IvoryDataType dtp = (IvoryDataType)vec.q.data_type;
        if (dtp != DTP_EVEN_PC && dtp != DTP_ODD_PC && dtp != DTP_COMPILED_FUNCTION) {
            return true;
        }
    }
    return false;
}

/*
 * Assert XL1200 NMI (Drop to FEP) from host UI / IPC / Scheme.
 *
 * On XL1200/Merlin-II hardware, IFEP's 0o5101 reset-trap handler drains the
 * SLB console queue looking for #\c-h-Function (graceful halt, escalating to
 * forced halt on a second assertion while *REQUESTING-LISP-TO-STOP* is set)
 * or #\c-m-h-Function (immediate forced halt). Without that SLB chord in the
 * queue, IFEP treats the NMI as spurious and returns immediately to Genera.
 */
static inline IvoryStatus ivory_host_assert_nmi(const IvoryCoreApi *api,
                                                IvoryCpu *cpu,
                                                MerlinBoard *board,
                                                bool allow_fep_reentry) {
    if (!api || !cpu) {
        return IVORY_ERR_INVALID_ARG;
    }
    bool in_fep_shell = ivory_host_cpu_in_fep_shell(api, cpu);
    if (in_fep_shell && !allow_fep_reentry) {
        return IVORY_OK;
    }
    if (!cpu->halted && !in_fep_shell &&
        board != NULL && api->console_hw_push_key != NULL) {
        /* Authentic SLB packets for c-h-Function: LCTRL(013), LHYPER(002), FUNCTION(060) */
        static const uint16_t k_slb_ch_function[6] = {
            0xC00BU, /* KEY_DOWN LEFT_CONTROL (0013) */
            0xC002U, /* KEY_DOWN LEFT_HYPER   (0002) */
            0xC030U, /* KEY_DOWN FUNCTION     (0060) */
            0xD030U, /* KEY_UP   FUNCTION     (0060) */
            0xD002U, /* KEY_UP   LEFT_HYPER   (0002) */
            0xD00BU  /* KEY_UP   LEFT_CONTROL (0013) */
        };
        for (size_t i = 0U; i < 6U; i++) {
            api->console_hw_push_key(&board->console, k_slb_ch_function[i]);
        }
        /* Clear the hardware chord latch since we assert the RESET pin right below */
        board->console.kbd_nmi_pending = false;
        board->dma_service_pending |= 0x01U;
    }
    return api->ivory_cpu_assert_reset_pin(cpu);
}

#ifdef __cplusplus
}
#endif

#endif /* IVORY_CORE_API_H */
