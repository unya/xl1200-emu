/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_snapshot.h — Dirty-Page COW Checkpoints, Deterministic Input Log,
 *                    and Versioned Sparse .snap Save/Load
 *
 * From-scratch C11 state capture & time-travel debugging API for XL1200 emulator.
 */

#ifndef IVORY_SNAPSHOT_H
#define IVORY_SNAPSHOT_H

#include "ivory_core_api.h"
#include "ivory_emu.h"

#ifdef __cplusplus
extern "C" {
#endif

#define IVORY_SNAP_MAGIC      UINT32_C(0x59525649) /* "IVRY" little-endian */
#define IVORY_SNAP_VERSION_V2 2U                   /* Multi-bank (Bank 0 + Expansion Boards #0-#2) */
#define IVORY_SNAP_VERSION    IVORY_SNAP_VERSION_V2

typedef enum IvoryInputEventKind {
    IVORY_INPUT_KEY_PKT    = 1,
    IVORY_INPUT_MOUSE      = 2,
    IVORY_INPUT_SERIAL_RX  = 3,
    IVORY_INPUT_NMI        = 4,
    IVORY_INPUT_RESET      = 5,
    IVORY_INPUT_TIMER_TICK = 6
} IvoryInputEventKind;

typedef struct IvoryInputEvent {
    uint64_t            instr_count;
    IvoryInputEventKind kind;
    int32_t             arg0;
    int32_t             arg1;
    uint32_t            arg2;
} IvoryInputEvent;

typedef struct IvorySnapPage {
    uint32_t  refcount;
    IvoryWord words[IVORY_SNAP_PAGE_WORDS];
} IvorySnapPage;

#define IVORY_SNAP_BYTE_PAGE_SIZE 4096U

typedef struct IvorySnapBytePage {
    uint32_t refcount;
    uint8_t  data[IVORY_SNAP_BYTE_PAGE_SIZE];
} IvorySnapBytePage;

typedef struct IvorySnapExpMap IvorySnapExpMap;

typedef struct IvorySnapTargetOverlay {
    uint32_t          count;
    ScsiOverlayBlock *blocks;
} IvorySnapTargetOverlay;

typedef struct IvoryCheckpoint {
    uint32_t               id;
    uint64_t               instr_count;
    uint64_t               created_mono_sec;
    char                   label[48];
    bool                   pinned;

    IvoryCpu               cpu;
    MerlinBoard            board;
    IvoryWord              boot_comm[IVORY_BOOT_COMM_AREA_WORDS];
    IvoryMapCacheEntry     map_cache[IVORY_EMU_MAP_CACHE_SIZE];
    IvoryWord             *io_sram;
    IvoryWord             *scsi_io_buf;

    uint32_t               ram_page_count;
    IvorySnapPage        **ram_pages;
    uint32_t               vram_page_count;
    IvorySnapPage        **vram_pages;
    IvorySnapExpMap       *exp_pages;

    /* FrameThrower VME card COW checkpoint state (4 KiB byte pages + control TLV blob) */
    uint8_t               *ft_ctrl_blob;
    uint32_t               ft_ctrl_len;
    uint32_t               ft_page_count;
    IvorySnapBytePage    **ft_pages;

    IvorySnapTargetOverlay overlays[WD33C93_MAX_TARGETS];
    size_t                 input_log_len;
} IvoryCheckpoint;

struct IvoryCheckpointStore {
    IvoryCheckpoint **items;
    uint32_t          count;
    uint32_t          cap;
    uint32_t          next_id;

    uint32_t          max_checkpoints; /* 0 = unlimited */
    uint64_t          ttl_seconds;     /* 0 = disabled */
    uint64_t          auto_interval;   /* 0 = disabled */
    uint64_t          next_auto_instr;

    uint32_t          ram_page_count;
    IvorySnapPage   **head_ram_pages;
    uint32_t          vram_page_count;
    IvorySnapPage   **head_vram_pages;
    IvorySnapExpMap  *head_exp_pages;

    uint32_t            ft_page_count;
    IvorySnapBytePage **head_ft_pages;

    IvoryInputEvent  *input_log;
    size_t            input_count;
    size_t            input_cap;
};

/* Checkpoint store lifecycle & retention policy */
IvoryStatus ivory_ckpt_init(IvoryCheckpointStore *store, uint32_t ram_words, uint32_t vram_words);
void        ivory_ckpt_destroy(IvoryCheckpointStore *store);
void        ivory_ckpt_configure(IvoryCheckpointStore *store, uint32_t max_checkpoints,
                                 uint64_t ttl_seconds, uint64_t auto_interval);

/* COW checkpoint capture, restore, retention, and introspection */
IvoryStatus ivory_ckpt_take(IvoryCheckpointStore *store, const IvoryCpu *cpu,
                            IvoryMem *mem, const MerlinBoard *board,
                            const IvoryCoreApi *api, const char *label,
                            bool pinned, uint32_t *out_id);
IvoryStatus ivory_ckpt_restore(IvoryCheckpointStore *store, uint32_t id,
                               IvoryCpu *cpu, IvoryMem *mem, MerlinBoard *board,
                               const IvoryCoreApi *api);
bool        ivory_ckpt_delete(IvoryCheckpointStore *store, uint32_t id);
bool        ivory_ckpt_pin(IvoryCheckpointStore *store, uint32_t id, bool pinned);
uint32_t    ivory_ckpt_clear(IvoryCheckpointStore *store, bool include_pinned);
uint32_t    ivory_ckpt_purge_older_than(IvoryCheckpointStore *store, uint64_t max_age_sec);
bool        ivory_ckpt_maybe_auto(IvoryCheckpointStore *store, const IvoryCpu *cpu,
                                  IvoryMem *mem, const MerlinBoard *board,
                                  const IvoryCoreApi *api);
const IvoryCheckpoint *ivory_ckpt_find_nearest(const IvoryCheckpointStore *store,
                                               uint64_t target_instr);
const IvoryCheckpoint *ivory_ckpt_find_by_id(const IvoryCheckpointStore *store, uint32_t id);
uint64_t    ivory_ckpt_unique_pages(const IvoryCheckpointStore *store);
uint64_t    ivory_ckpt_memory_bytes(const IvoryCheckpointStore *store);

/* Deterministic input event log & replay */
void        ivory_ckpt_record_key(IvoryCheckpointStore *store, uint64_t instr_count,
                                  uint16_t key_packet);
void        ivory_ckpt_record_mouse(IvoryCheckpointStore *store, uint64_t instr_count,
                                    int32_t dx, int32_t dy, uint8_t buttons);
void        ivory_ckpt_record_serial_rx(IvoryCheckpointStore *store, uint64_t instr_count,
                                        uint8_t channel, uint8_t byte_val);
void        ivory_ckpt_record_nmi(IvoryCheckpointStore *store, uint64_t instr_count);
void        ivory_ckpt_record_reset(IvoryCheckpointStore *store, uint64_t instr_count);
void        ivory_ckpt_record_timer_tick(IvoryCheckpointStore *store, uint64_t instr_count,
                                         uint32_t delta_us);
void        ivory_ckpt_truncate_log_after(IvoryCheckpointStore *store, uint64_t instr_count);
uint32_t    ivory_ckpt_replay_events_at(const IvoryCheckpointStore *store, uint64_t instr_count,
                                        size_t *cursor, IvoryCpu *cpu, MerlinBoard *board,
                                        const IvoryCoreApi *api);

/* Persistent versioned sparse .snap byte-stream & file I/O */
IvoryStatus ivory_snap_save_buf(uint8_t **out_data, size_t *out_len,
                                const IvoryCpu *cpu, const IvoryMem *mem,
                                const MerlinBoard *board,
                                const IvoryCheckpointStore *store,
                                const IvoryCoreApi *api);
IvoryStatus ivory_snap_load_buf(const uint8_t *data, size_t data_len,
                                IvoryCpu *cpu, IvoryMem *mem, MerlinBoard *board,
                                IvoryCheckpointStore *store,
                                const IvoryCoreApi *api);
IvoryStatus ivory_snap_save_file(const char *path, const IvoryCpu *cpu,
                                 const IvoryMem *mem, const MerlinBoard *board,
                                 const IvoryCheckpointStore *store,
                                 const IvoryCoreApi *api);
IvoryStatus ivory_snap_load_file(const char *path, IvoryCpu *cpu,
                                 IvoryMem *mem, MerlinBoard *board,
                                 IvoryCheckpointStore *store,
                                 const IvoryCoreApi *api);

#ifdef __cplusplus
}
#endif

#endif /* IVORY_SNAPSHOT_H */
