/*
 * SPDX-License-Identifier: MIT
 *
 * core_api.c — Hot-Reloadable libivory_core.so Function-Table Export
 *
 * Exports ivory_core_get_api() returning a read-only IvoryCoreApi vtable
 * containing ABI sizes, build timestamp, and all core subsystem entry points.
 */

#include "ivory_core_api.h"
#include "ft_internal.h"
#include "ivory_pv_host.h"

static const IvoryCoreApi k_ivory_core_api = {
    .abi_version    = IVORY_CORE_ABI_VERSION,
    .struct_size    = (uint32_t)sizeof(IvoryCoreApi),
    .cpu_size       = (uint32_t)sizeof(IvoryCpu),
    .mem_size       = (uint32_t)sizeof(IvoryMem),
    .board_size     = (uint32_t)sizeof(MerlinBoard),
    .build_id       = __DATE__ " " __TIME__,
    .ft_ctx_version = FT_CTX_VERSION,
    .ft_ctx_size    = (uint32_t)sizeof(FrameThrowerCard),

    /* Memory subsystem (mem.c) */
    .ivory_mem_init                 = ivory_mem_init,
    .ivory_mem_destroy              = ivory_mem_destroy,
    .ivory_mem_reset                = ivory_mem_reset,
    .ivory_boot_comm_init_xl1200    = ivory_boot_comm_init_xl1200,
    .ivory_mem_raw_read_pma         = ivory_mem_raw_read_pma,
    .ivory_mem_raw_write_pma        = ivory_mem_raw_write_pma,
    .ivory_mem_cycle_read           = ivory_mem_cycle_read,
    .ivory_mem_cycle_write          = ivory_mem_cycle_write,
    .ivory_mem_invalidate_map_cache = ivory_mem_invalidate_map_cache,
    .ivory_mem_invalidate_map_entry = ivory_mem_invalidate_map_entry,
    .ivory_mem_load_map_entry       = ivory_mem_load_map_entry,
    .ivory_mem_peek_pma             = ivory_mem_peek_pma,
    .ivory_mem_peek_vma             = ivory_mem_peek_vma,
    .ivory_mem_mark_ram_dirty       = ivory_mem_mark_ram_dirty,
    .ivory_mem_clear_dirty_bitmaps  = ivory_mem_clear_dirty_bitmaps,
    .ivory_mem_watch_add            = ivory_mem_watch_add,
    .ivory_mem_watch_clear          = ivory_mem_watch_clear,
    .ivory_mem_watch_clear_hit      = ivory_mem_watch_clear_hit,

    /* CPU core (cpu.c) */
    .ivory_cpu_init               = ivory_cpu_init,
    .ivory_cpu_reset              = ivory_cpu_reset,
    .ivory_cpu_assert_reset_pin   = ivory_cpu_assert_reset_pin,
    .ivory_cpu_assert_init        = ivory_cpu_assert_init,
    .ivory_cpu_step               = ivory_cpu_step,
    .ivory_cpu_run                = ivory_cpu_run,
    .ivory_cpu_read_stack         = ivory_cpu_read_stack,
    .ivory_cpu_write_stack        = ivory_cpu_write_stack,
    .ivory_cpu_read_internal_reg  = ivory_cpu_read_internal_reg,
    .ivory_cpu_write_internal_reg = ivory_cpu_write_internal_reg,
    .ivory_cpu_dump_state         = ivory_cpu_dump_state,

    /* Merlin-II motherboard & timers (merlin.c) */
    .merlin_init                   = merlin_init,
    .merlin_destroy                = merlin_destroy,
    .merlin_reset                  = merlin_reset,
    .merlin_warm_reset             = merlin_warm_reset,
    .merlin_set_mac                = merlin_set_mac,
    .merlin_set_identity           = merlin_set_identity,
    .merlin_tick                   = merlin_tick,
    .merlin_us_until_next_timer_irq = merlin_us_until_next_timer_irq,
    .merlin_refresh_irq_cache      = merlin_refresh_irq_cache,
    .merlin_irq_asserted           = merlin_irq_asserted,
    .merlin_high_prio_irq_asserted = merlin_high_prio_irq_asserted,
    .merlin_low_prio_irq_asserted  = merlin_low_prio_irq_asserted,
    .merlin_io_read                = merlin_io_read,
    .merlin_io_write               = merlin_io_write,

    /* Console & serial hardware (console_hw.c) */
    .console_hw_init                 = console_hw_init,
    .console_hw_reset                = console_hw_reset,
    .console_hw_push_key             = console_hw_push_key,
    .console_hw_push_mouse           = console_hw_push_mouse,
    .console_hw_push_ascii           = console_hw_push_ascii,
    .console_hw_push_named_key       = console_hw_push_named_key,
    .console_hw_set_serial_callbacks = console_hw_set_serial_callbacks,
    .console_hw_push_serial_rx       = console_hw_push_serial_rx,
    .console_hw_pop_serial_tx        = console_hw_pop_serial_tx,

    /* NVRAM / TOD clock (nvram_mk48t02.c) */
    .nvram_mk48t02_load_file = nvram_mk48t02_load_file,
    .nvram_mk48t02_save_file = nvram_mk48t02_save_file,

    /* WD33C93A SCSI & sparse overlays (scsi_wd33c93.c) */
    .scsi_wd33c93_attach_disk         = scsi_wd33c93_attach_disk,
    .scsi_wd33c93_attach_cdrom        = scsi_wd33c93_attach_cdrom,
    .scsi_wd33c93_attach_tape         = scsi_wd33c93_attach_tape,
    .scsi_wd33c93_attach_disk_overlay = scsi_wd33c93_attach_disk_overlay,
    .scsi_wd33c93_detach_target       = scsi_wd33c93_detach_target,
    .scsi_wd33c93_detach_all          = scsi_wd33c93_detach_all,
    .scsi_wd33c93_export_overlay      = scsi_wd33c93_export_overlay,
    .scsi_wd33c93_free_overlay_blocks = scsi_wd33c93_free_overlay_blocks,
    .scsi_wd33c93_import_overlay      = scsi_wd33c93_import_overlay,

    /* Intel 82586 Ethernet (eth_82586.c) */
    .eth_82586_set_callbacks = eth_82586_set_callbacks,
    .eth_82586_close         = eth_82586_close,
    .eth_82586_poll_rx     = eth_82586_poll_rx,
    .eth_82586_irq_pending = eth_82586_irq_pending,

    /* Merlin-II VMEbus & VIC068 bridge (vme_bus.c) */
    .vme_bus_reset            = vme_bus_reset,
    .vme_bus_register         = vme_bus_register,
    .vme_bus_unregister       = vme_bus_unregister,
    .vme_bus_slot_count       = vme_bus_slot_count,
    .vme_bus_get_slot_info    = vme_bus_get_slot_info,
    .vme_bus_get_display_info = vme_bus_get_display_info,
    .vme_bus_render_rgba      = vme_bus_render_rgba,
    .vme_bus_rebind_ops       = vme_bus_rebind_ops,

    /* Built-in VMEbus expansion cards (vme_univision.c, vme_ivpv.c, vme_ivfb.c, vme_framethrower.c) */
    .vme_univision_attach           = vme_univision_attach,
    .vme_univision_set_sync_size    = vme_univision_set_sync_size,
    .vme_ivpv_attach                = vme_ivpv_attach,
    .vme_ivpv_set_callbacks         = vme_ivpv_set_callbacks,
    .vme_ivpv_push_mouse_abs        = vme_ivpv_push_mouse_abs,
    .vme_ivpv_raise_irq             = vme_ivpv_raise_irq,
    .vme_ivpv_set_rpc_status        = vme_ivpv_set_rpc_status,
    .vme_ivpv_complete_clip_op      = vme_ivpv_complete_clip_op,
    .vme_ivpv_notify_clip_changed   = vme_ivpv_notify_clip_changed,
    .vme_ivpv_get_ctrl              = vme_ivpv_get_ctrl,
    .vme_ivpv_get_status            = vme_ivpv_get_status,
    .vme_ivpv_save_state            = vme_ivpv_save_state,
    .vme_ivpv_load_state            = vme_ivpv_load_state,
    .vme_ivfb_attach                = vme_ivfb_attach,
    .vme_ivfb_head_count            = vme_ivfb_head_count,
    .vme_ivfb_save_state            = vme_ivfb_save_state,
    .vme_ivfb_load_state            = vme_ivfb_load_state,
    .vme_framethrower_set_sync_size        = vme_framethrower_set_sync_size,
    .vme_framethrower_serialize            = vme_framethrower_serialize,
    .vme_framethrower_deserialize          = vme_framethrower_deserialize,
    .vme_framethrower_get_status           = vme_framethrower_get_status,
    .vme_framethrower_attach_config        = vme_framethrower_attach_config,
    .vme_framethrower_validate             = vme_framethrower_validate,
    .vme_framethrower_has_active_lle       = vme_framethrower_has_active_lle,
    .vme_framethrower_ctx_meta             = vme_framethrower_ctx_meta,
    .vme_framethrower_ckpt_ctrl_size       = vme_framethrower_ckpt_ctrl_size,
    .vme_framethrower_ckpt_save_ctrl       = vme_framethrower_ckpt_save_ctrl,
    .vme_framethrower_ckpt_validate_ctrl   = vme_framethrower_ckpt_validate_ctrl,
    .vme_framethrower_ckpt_restore_ctrl    = vme_framethrower_ckpt_restore_ctrl,
    .vme_framethrower_ckpt_page_count      = vme_framethrower_ckpt_page_count,
    .vme_framethrower_ckpt_take_dirty_mask = vme_framethrower_ckpt_take_dirty_mask,
    .vme_framethrower_ckpt_read_page       = vme_framethrower_ckpt_read_page,
    .vme_framethrower_ckpt_write_page      = vme_framethrower_ckpt_write_page,
    .vme_framethrower_ckpt_mark_all_dirty  = vme_framethrower_ckpt_mark_all_dirty,
    .vme_framethrower_ckpt_post_restore    = vme_framethrower_ckpt_post_restore,
    .vme_framethrower_get_board_status     = vme_framethrower_get_board_status,
    .vme_framethrower_get_board_regs       = vme_framethrower_get_board_regs,
    .vme_framethrower_get_hazards          = vme_framethrower_get_hazards,
    .vme_framethrower_disasm_asq           = vme_framethrower_disasm_asq,
    .vme_framethrower_disasm_words         = vme_framethrower_disasm_words,
    .vme_framethrower_read_spad            = vme_framethrower_read_spad,
    .vme_framethrower_debug_step           = vme_framethrower_debug_step,
    .vme_framethrower_step_cycles          = vme_framethrower_step_cycles,
    .vme_framethrower_set_video_frame      = vme_framethrower_set_video_frame,

    /* National DP8466 ESDI, Secondary I/O Boards (Slots 1 & 2) & VME Slave Buffer */
    .merlin_io_enable_slot              = merlin_io_enable_slot,
    .merlin_io_slot_enabled             = merlin_io_slot_enabled,
    .merlin_io_set_mac                  = merlin_io_set_mac,
    .merlin_io_set_eth_callbacks        = merlin_io_set_eth_callbacks,
    .merlin_io_attach_scsi_disk         = merlin_io_attach_scsi_disk,
    .merlin_io_attach_scsi_disk_overlay = merlin_io_attach_scsi_disk_overlay,
    .merlin_io_attach_scsi_cdrom        = merlin_io_attach_scsi_cdrom,
    .merlin_io_attach_scsi_tape         = merlin_io_attach_scsi_tape,
    .merlin_esdi_attach_disk            = merlin_esdi_attach_disk,
    .merlin_esdi_attach_disk_overlay    = merlin_esdi_attach_disk_overlay,
    .merlin_esdi_detach_disk            = merlin_esdi_detach_disk,
    .vme_bus_slave_read32               = vme_bus_slave_read32,
    .vme_bus_slave_write32              = vme_bus_slave_write32,
    .vme_bus_raise_slave_irq            = vme_bus_raise_slave_irq,

    /* ABI v8: DUSCC line params, secondary I/O serial & heap peripheral snapshots */
    .console_hw_tick                    = console_hw_tick,
    .console_hw_get_line_params         = console_hw_get_line_params,
    .console_hw_save_ext_state          = console_hw_save_ext_state,
    .console_hw_load_ext_state          = console_hw_load_ext_state,
    .merlin_io_set_serial_callbacks     = merlin_io_set_serial_callbacks,
    .merlin_io_get_serial_line_params   = merlin_io_get_serial_line_params,
    .merlin_esdi_save_state             = merlin_esdi_save_state,
    .merlin_esdi_load_state             = merlin_esdi_load_state,
    .merlin_extra_io_save_state         = merlin_extra_io_save_state,
    .merlin_extra_io_load_state         = merlin_extra_io_load_state
};

IVORY_CORE_EXPORT const IvoryCoreApi *ivory_core_get_api(void) {
    return &k_ivory_core_api;
}
