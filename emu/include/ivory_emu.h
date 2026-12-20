/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_emu.h — From-scratch C11 Shared Interface Header for XL1200 Emulator
 *
 * Ground-truth sources:
 *   - docs/hardware-reference/ivory_hw.h
 *   - docs/hardware-reference/01..06
 *   - genera-original/sys.sct/i-sys/{sysdef.lisp,sysdf1.lisp,opdef.lisp}
 *   - genera-original/sys.sct/i-sys/{io-register-definitions.lisp,merlin-scsi-hardware.lisp}
 *   - genera-original/sys.sct/i-sys/{wired-screen.lisp,wired-console.lisp}
 *
 * Owned by Wave 1 scaffold; Wave 2 workers implement:
 *   mem.c, cpu.c, isa_stack.c, isa_arith.c, isa_lisp.c, isa_call.c, isa_sys.c,
 *   merlin.c, nvram_mk48t02.c, scsi_wd33c93.c, console_hw.c, sdl_console.c
 */

#ifndef IVORY_EMU_H
#define IVORY_EMU_H

#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#  ifndef _DEFAULT_SOURCE
#    define _DEFAULT_SOURCE
#  endif
#  if !defined(_POSIX_C_SOURCE) || (_POSIX_C_SOURCE < 200809L)
#    undef _POSIX_C_SOURCE
#    define _POSIX_C_SOURCE 200809L
#  endif
#endif

#include "emu_ipc.h"
#include "ivory_hw.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================== *
 * 1. ARCHITECTURAL CONSTANTS & MEMORY SIZING                                 *
 * ========================================================================== */

#define IVORY_EMU_DEFAULT_RAM_WORDS   IVORY_MERLIN_MAX_CONTIG_RAM_WORDS /* 8 MW */
#define IVORY_EMU_VRAM_WORDS          UINT32_C(0x00080000)              /* 512 KW */
#define IVORY_EMU_BOOT_PROM_WORDS     UINT32_C(0x00010000)              /* 64 KW */
#define IVORY_EMU_STACK_CACHE_SIZE    128U
#define IVORY_EMU_MAP_CACHE_SIZE      1024U
#define IVORY_EMU_MAX_INDIRECTIONS    64U

#define XL1200_CONSOLE_WIDTH          1152U
#define XL1200_CONSOLE_HEIGHT         880U /* Authentic SCN2674 80 MHz raster (110x8 lines) */
#define XL1200_CONSOLE_WORDS_PER_LINE 64U /* 2048-px hardware stride (36 visible words) */
#define XL1200_STATUS_BAR_HEIGHT      28U

/* Authentic FEP & Genera active console area inside the 1152x880 SCN2674 raster:
 * tv:main-screen (:inside-edges 61 18 1085 816) + tv:who-line-screen (y=816..863). */
#define XL1200_OVERSCAN_TRIM_X        61U
#define XL1200_OVERSCAN_TRIM_Y        18U
#define XL1200_OVERSCAN_TRIM_W        1024U
#define XL1200_OVERSCAN_TRIM_H        846U

/* ========================================================================== *
 * 2. STATUS CODES, MEMORY CYCLES & TRAP VECTORS                              *
 * ========================================================================== */

typedef IvoryMemoryCycleType IvoryMemCycle;

typedef enum IvoryStatus {
    IVORY_OK                       = 0,
    IVORY_HALTED                   = 1,
    IVORY_TRAP_TAKEN               = 2,
    IVORY_ERR_UNIMPLEMENTED_OPCODE = -1,
    IVORY_ERR_ILLEGAL_INSTRUCTION  = -2,
    IVORY_ERR_BUS_FAULT            = -3,
    IVORY_ERR_STACK_OVERFLOW       = -4,
    IVORY_ERR_STACK_UNDERFLOW      = -5,
    IVORY_ERR_INVALID_ARG          = -6,
    IVORY_ERR_IO                   = -7,
    IVORY_ERR_BAD_FORMAT           = -8,
    IVORY_ERR_BAD_CHECKSUM         = -9,
    IVORY_ERR_OOM                  = -10,
    IVORY_ERR_DOUBLE_FAULT         = -11
} IvoryStatus;

/*
 * Hardware Trap Vector Offsets are defined in ivory_hw.h (IvoryTrapVector,
 * sysdf1.lisp:100-134, Base 8).
 */

/* Forward declarations */
typedef struct IvoryMem      IvoryMem;
typedef struct IvoryMemBank  IvoryMemBank;
typedef struct IvoryMemBanks IvoryMemBanks;
typedef struct IvoryDcache   IvoryDcache;
typedef struct IvoryJitState IvoryJitState;
typedef struct IvoryCpu      IvoryCpu;
typedef struct MerlinBoard   MerlinBoard;
typedef struct Xl1200Console Xl1200Console;
typedef struct Wd33c93Scsi   Wd33c93Scsi;
typedef struct Mk48t02Nvram  Mk48t02Nvram;
typedef struct Eth82586             Eth82586;
typedef struct Pit8254              Pit8254;
typedef struct VmeBus               VmeBus;
typedef struct MerlinEsdi           MerlinEsdi;
typedef struct MerlinIoBoard        MerlinIoBoard;
typedef struct IfepImage            IfepImage;
typedef struct IvoryCoreApi         IvoryCoreApi;
typedef struct IvoryCoreLoader      IvoryCoreLoader;
typedef struct IvoryCheckpointStore IvoryCheckpointStore;

/* ========================================================================== *
 * 3. IFEP PROM LOADER STRUCTURES & API (loader.c)                            *
 * ========================================================================== */

#define IFEP_MAGIC_PREFIX_LEN 9U /* "IFEP prom" followed by LE u32 version at byte 9 */
#define IFEP_MAGIC_LEN    10U
#define IFEP_HEADER_WORDS 5U
#define IFEP_HEADER_BYTES 30U
#define IFEP_MAX_SECTIONS 64U
#define IFEP_SENTINEL     UINT32_C(0xFFFFFFFF)
#define IFEP_ROM_CHIP_BYTES 65536U    /* one 27C512 Boot PROM EPROM */
#define IFEP_ROM_LO_PART    "115988"  /* low-half chip part number  */
#define IFEP_ROM_HI_PART    "115989"  /* high-half chip part number */

typedef struct IfepSection {
    uint32_t   vma_base;
    uint32_t   word_count;
    uint32_t   checksum;
    IvoryWord *words;
} IfepSection;

struct IfepImage {
    char        magic[IFEP_MAGIC_LEN + 1U];
    uint32_t    prom_version; /* LE u32 at byte offset 9 (e.g. 330 for fep330/rom.dump) */
    uint32_t    header_words[IFEP_HEADER_WORDS];
    IfepSection sections[IFEP_MAX_SECTIONS];
    size_t      num_sections;
    size_t      total_words;
    uint32_t    entry_vma;
    bool        checksums_verified;
};

IvoryStatus      ifep_load_file(const char *path, IfepImage *out);
IvoryStatus      ifep_load_buffer(const uint8_t *buf, size_t len, IfepImage *out);
/* Load a Boot PROM from either one combined IFEP image (hi_path NULL/empty) or
 * two raw EPROM chip dumps (115988 low + 115989 high) joined in order. A lone
 * 64 KiB low-chip dump is auto-paired with its 115989 sibling file. */
IvoryStatus      ifep_load_rom_files(const char *lo_path, const char *hi_path, IfepImage *out);
/* ".../115988-e.bin" -> ".../115989-e.bin" if that file exists (case variants tried). */
bool             ifep_guess_rom_hi_path(const char *lo_path, char *out, size_t cap);
void             ifep_free(IfepImage *img);
IvoryStatus      ifep_install(const IfepImage *img, IvoryMem *mem);
const IvoryWord *ifep_lookup_vma(const IfepImage *img, uint32_t vma);

/* ========================================================================== *
 * 4. MOSTEK MK48T02 NVRAM & TOD CLOCK (nvram_mk48t02.c)                      *
 * ========================================================================== */

#define MK48T02_SIZE_BYTES       2048U
#define MK48T02_TOD_OFFSET       0x7F8U
/* -28 years = -10,227 days = -1,461 exact weeks (preserves weekday & leap years) */
#define XL1200_RTC_Y2K_SHIFT_SEC (-INT64_C(883612800))

struct Mk48t02Nvram {
    uint8_t ram[MK48T02_SIZE_BYTES];
    uint8_t read_latch[8];
    uint8_t write_latch[8];
    bool    read_frozen;
    bool    write_latched;
    int64_t time_offset_sec;
};

/* Merlin Bank 0 FEP NVRAM options layout (genera-original/sys.sct/i-sys/sysdef.lisp:2169-2199) */
#define MERLIN_NVRAM_FEP_MAGIC_0            UINT8_C(0x55) /* #o125 */
#define MERLIN_NVRAM_FEP_MAGIC_1            UINT8_C(0xAA) /* #o252 */
#define MERLIN_NVRAM_FEP_OPTIONS_VERSION    UINT8_C(1)
#define MERLIN_NVRAM_FEP_OPTIONS_SIZE       UINT8_C(16)
#define MERLIN_NVRAM_FEP_CHECKSUM_START     5U
#define MERLIN_NVRAM_FEP_COLOR_NONE         UINT8_C(0)
#define MERLIN_NVRAM_FEP_COLOR_UNIVISION    UINT8_C(1)
#define MERLIN_NVRAM_FEP_COLOR_FRAMETHROWER UINT8_C(2)

/*
 * Compute Merlin NVRAM Bank 0 FEP options checksum (byte 4):
 * bitwise NOT of the 8-bit sum of bytes [5 .. size-1], each rotated left by
 * (idx & 7). Verified directly against IFEP "Set FEP Options" output.
 */
static inline uint8_t nvram_mk48t02_compute_fep_checksum(const uint8_t *ram, uint8_t size) {
    uint32_t sum = 0U;
    if (ram != NULL && size > MERLIN_NVRAM_FEP_CHECKSUM_START) {
        uint32_t count = (uint32_t)size - MERLIN_NVRAM_FEP_CHECKSUM_START;
        for (uint32_t idx = 0U; idx < count; idx++) {
            uint32_t b   = ram[MERLIN_NVRAM_FEP_CHECKSUM_START + idx];
            uint32_t rot = idx & 7U;
            uint32_t r   = (rot == 0U) ? b : (((b << rot) | (b >> (8U - rot))) & 0xFFU);
            sum = (sum + r) & 0xFFU;
        }
    }
    return (uint8_t)((~sum) & 0xFFU);
}

static inline bool nvram_mk48t02_fep_options_valid(const Mk48t02Nvram *nvram) {
    if (nvram == NULL) {
        return false;
    }
    if (nvram->ram[0] != MERLIN_NVRAM_FEP_MAGIC_0 ||
        nvram->ram[1] != MERLIN_NVRAM_FEP_MAGIC_1 ||
        nvram->ram[2] != MERLIN_NVRAM_FEP_OPTIONS_VERSION) {
        return false;
    }
    uint8_t sz = nvram->ram[3];
    if (sz < 9U || sz > 32U) {
        return false;
    }
    return nvram->ram[4] == nvram_mk48t02_compute_fep_checksum(nvram->ram, sz);
}

static inline void nvram_mk48t02_set_fep_color_options(Mk48t02Nvram *nvram,
                                                       uint8_t color_type,
                                                       uint8_t sys_num,
                                                       uint8_t sync_ver,
                                                       uint8_t sync_num) {
    if (nvram == NULL) {
        return;
    }
    if (nvram->ram[0] != MERLIN_NVRAM_FEP_MAGIC_0 ||
        nvram->ram[1] != MERLIN_NVRAM_FEP_MAGIC_1 ||
        nvram->ram[2] != MERLIN_NVRAM_FEP_OPTIONS_VERSION ||
        nvram->ram[3] < 9U || nvram->ram[3] > 32U) {
        for (uint32_t i = 0U; i < MERLIN_NVRAM_FEP_OPTIONS_SIZE; i++) {
            nvram->ram[i] = 0U;
        }
        nvram->ram[0] = MERLIN_NVRAM_FEP_MAGIC_0;
        nvram->ram[1] = MERLIN_NVRAM_FEP_MAGIC_1;
        nvram->ram[2] = MERLIN_NVRAM_FEP_OPTIONS_VERSION;
        nvram->ram[3] = MERLIN_NVRAM_FEP_OPTIONS_SIZE;
    }
    nvram->ram[5] = color_type;
    nvram->ram[6] = sys_num;
    nvram->ram[7] = sync_ver;
    nvram->ram[8] = sync_num;
    nvram->ram[4] = nvram_mk48t02_compute_fep_checksum(nvram->ram, nvram->ram[3]);
}

void        nvram_mk48t02_init(Mk48t02Nvram *nvram, const uint8_t mac_addr[6]);
void        nvram_mk48t02_set_y2k_shift(Mk48t02Nvram *nvram, bool enabled);
IvoryStatus nvram_mk48t02_load_file(Mk48t02Nvram *nvram, const char *path);
IvoryStatus nvram_mk48t02_save_file(const Mk48t02Nvram *nvram, const char *path);
uint32_t    nvram_mk48t02_read(Mk48t02Nvram *nvram, uint32_t offset);
void        nvram_mk48t02_write(Mk48t02Nvram *nvram, uint32_t offset, uint32_t value);

/* ========================================================================== *
 * 5. WD33C93A SCSI CONTROLLER (scsi_wd33c93.c)                               *
 * ========================================================================== */

#define WD33C93_MAX_TARGETS 8U
#define WD33C93_FIFO_SIZE   262144U

typedef enum ScsiDeviceKind {
    SCSI_DEV_NONE  = 0,
    SCSI_DEV_DISK  = 1,
    SCSI_DEV_CDROM = 2,
    SCSI_DEV_TAPE  = 3
} ScsiDeviceKind;

typedef struct ScsiOverlayEntry {
    uint64_t lba;
    uint8_t *data;  /* block_size bytes */
    uint8_t  state; /* 0=empty, 1=occupied, 2=tombstone */
} ScsiOverlayEntry;

typedef struct ScsiOverlayBlock {
    uint64_t lba;
    uint32_t block_size;
    uint8_t *data;
} ScsiOverlayBlock;

typedef struct ScsiDiskTarget {
    FILE             *fp;
    uint64_t          size_bytes;
    uint32_t          block_size;
    ScsiDeviceKind    kind;
    bool              attached;
    bool              read_only;
    bool              is_cdrom;
    uint16_t          backing_stride;      /* 0 or block_size for raw; 1536 MiSTer .vhd; 2352/2336 CD-ROM */
    uint16_t          backing_data_offset; /* byte offset to user data in each sector (0 raw/ISO; 16 MODE1/2352; 24 MODE2/2352) */
    ScsiOverlayEntry *overlay_table;
    uint32_t          overlay_cap;
    uint32_t          overlay_count;
    FILE             *overlay_fp;
    bool              overlay_enabled;
    /* Extended sense data */
    uint8_t           sense_key;
    uint8_t           sense_asc;
    uint8_t           sense_ascq;
    uint32_t          sense_info;
    bool              sense_filemark;
    bool              sense_eom;
    bool              sense_ili;
    bool              sense_valid;
    uint32_t          backing_start_lba;   /* first raw sector of data track (CUE INDEX 01) */
    /* Sequential-access tape (SIMH .tap) state */
    uint64_t          tape_pos;
    uint32_t          tape_block_len;
    uint8_t           tape_density;
    uint8_t           tape_buffered_mode;
    bool              tape_bot;
    bool              tape_eom;
    bool              tape_loaded;
    bool              unit_attention;      /* Unit Attention pending (trailing alignment pad) */
    uint8_t           ua_asc;              /* Unit Attention ASC (0x29 reset / 0x28 swap) */
    bool              tray_empty;          /* CD-ROM empty tray -> NOT READY 0x3A (alignment pad) */
} ScsiDiskTarget;

struct Wd33c93Scsi {
    uint8_t        addr_reg;
    uint8_t        regs[32];
    uint8_t        aux_status;
    uint32_t       merlin_ctrl;
    uint32_t       start_wrap;
    uint32_t       dma_counter;
    uint32_t       overrun_reg;
    uint32_t       trigger_reg;
    uint8_t        fifo[WD33C93_FIFO_SIZE];
    uint32_t       fifo_pos;
    uint32_t       fifo_len;
    bool           irq_pending;
    bool           dma_pending;
    bool           pending_disconnect;
    uint64_t       activity_count;
    bool           last_was_write;
    ScsiDiskTarget targets[WD33C93_MAX_TARGETS];
};

void        scsi_wd33c93_init(Wd33c93Scsi *scsi);
void        scsi_wd33c93_reset(Wd33c93Scsi *scsi);
void        scsi_wd33c93_notify_bus_reset(Wd33c93Scsi *scsi);
IvoryStatus scsi_wd33c93_attach_disk(Wd33c93Scsi *scsi, uint8_t target_id,
                                     const char *image_path, bool read_only);
IvoryStatus scsi_wd33c93_attach_cdrom(Wd33c93Scsi *scsi, uint8_t target_id,
                                      const char *image_path);
IvoryStatus scsi_wd33c93_attach_tape(Wd33c93Scsi *scsi, uint8_t target_id,
                                     const char *image_path, bool read_only);
/*
 * Attach a read-only base disk image with a sparse copy-on-write block overlay.
 * Writes never mutate base_path. If overlay_path != NULL, modified blocks are
 * loaded from and persisted to overlay_path; if overlay_path == NULL, writes
 * live in RAM only for the duration of the session.
 */
IvoryStatus scsi_wd33c93_attach_disk_overlay(Wd33c93Scsi *scsi, uint8_t target_id,
                                             const char *base_path, const char *overlay_path);
void        scsi_wd33c93_detach_target(Wd33c93Scsi *scsi, uint8_t target_id);
void        scsi_wd33c93_detach_all(Wd33c93Scsi *scsi);
IvoryStatus scsi_wd33c93_export_overlay(const Wd33c93Scsi *scsi, uint8_t target_id,
                                        ScsiOverlayBlock **out_blocks, uint32_t *out_count);
void        scsi_wd33c93_free_overlay_blocks(ScsiOverlayBlock *blocks, uint32_t count);
IvoryStatus scsi_wd33c93_import_overlay(Wd33c93Scsi *scsi, uint8_t target_id,
                                        const ScsiOverlayBlock *blocks, uint32_t count);
uint32_t    scsi_wd33c93_read_port(Wd33c93Scsi *scsi, uint32_t pma);
void        scsi_wd33c93_write_port(Wd33c93Scsi *scsi, uint32_t pma, uint32_t value);
void        scsi_wd33c93_service_dma(Wd33c93Scsi *scsi, IvoryWord *io_sram, uint32_t io_sram_words);

/* ========================================================================== *
 * 6. XL1200 CONSOLE HARDWARE & SDL3 FRONTEND (console_hw.c, sdl_console.c)   *
 * ========================================================================== */

#define XL1200_KBD_QUEUE_CAP 256U
#define XL1200_RX_FIFO_CAP   512U

#define XL1200_SLB_VOLUME_DEFAULT          15U   /* SLB 6-bit inverted attenuation (0/1=max, 63=mute) */
#define XL1200_SLB_SWITCHPACK_BW           0x06U /* 80 MHz B&W monitor attached (<0>=0) */
#define XL1200_SLB_SWITCHPACK_CCU_SONY     0x17U /* CCU attached (<0>=1) + Sony FrameThrower (<4>=1) */
#define XL1200_CONSOLE_AUDIO_FLAG_FREQ_HI  0x01U /* VIDEO_CTRL<4> high pitch (1320 Hz) */
#define XL1200_CONSOLE_FLAG_SERIAL_EXT_CB  0x40U /* MerlinBoard.serial_ext_cb is bound */
#define XL1200_CONSOLE_AUDIO_FLAG_BOARD_CB 0x80U /* MerlinBoard.audio_cb is bound      */

typedef struct Xl1200SerialCallbacks {
    void *ctx;
    void (*on_tx_byte)(void *ctx, uint8_t channel, uint8_t byte_val);
    bool (*poll_rx_byte)(void *ctx, uint8_t channel, uint8_t *out_byte);
    uint8_t (*modem_status)(void *ctx, uint8_t channel);
} Xl1200SerialCallbacks;

typedef struct Xl1200SerialExtCallbacks {
    void     *ctx;
    void    (*set_modem_ctrl)(void *ctx, uint8_t channel, bool dtr, bool rts);
    void    (*tx_frame)(void *ctx, uint8_t channel, const uint8_t *frame, size_t len);
    bool    (*rx_frame)(void *ctx, uint8_t channel, uint8_t *dst, size_t cap, size_t *out_len);
    uintptr_t board_cookie; /* Internal: guards against stale snapshot pointers */
} Xl1200SerialExtCallbacks;

_Static_assert(sizeof(Xl1200SerialExtCallbacks) == 40U,
               "Xl1200SerialExtCallbacks must be exactly 40 bytes (5 uint64_t slots)");

typedef struct Xl1200InputSink {
    void *ctx;
    void (*on_key)(void *ctx, Xl1200Console *con, uint16_t key_packet);
    void (*on_mouse)(void *ctx, Xl1200Console *con, int32_t dx, int32_t dy, uint8_t buttons);
} Xl1200InputSink;

typedef struct Xl1200AudioCallback {
    void     *ctx;
    void    (*on_audio_change)(void *ctx, uint64_t guest_us,
                               bool enabled, bool freq_hi, uint8_t slb_vol);
    uint64_t (*get_guest_us)(void *ctx);
    uintptr_t board_cookie; /* Internal: guards against stale snapshot pointers */
} Xl1200AudioCallback;

_Static_assert(sizeof(Xl1200AudioCallback) == 32U,
               "Xl1200AudioCallback must be exactly 32 bytes (4 uint64_t slots)");

struct Xl1200Console {
    uint32_t width;
    uint32_t height;
    uint32_t words_per_line;
    uint32_t video_ctrl;
    uint32_t video_vpos;
    uint8_t  video_8158_regs[16];
    uint8_t  video_8158_ctrl;
    uint8_t  video_8158_idx;
    bool     vram_dirty;

    uint32_t serial_ctrl;
    uint32_t serial_poll;
    uint8_t  duscc_regs[64];
    uint32_t duscc_poll_val;
    bool     duscc_poll_ready;
    uint8_t  dmac_regs[16];
    uint16_t dmac_ch_addr[4];
    uint16_t dmac_ch_count[4];
    uint16_t dmac_ch_base_addr[4];
    uint16_t dmac_ch_base_count[4];
    uint8_t  dmac_ch_mode[4];
    uint8_t  dmac_mask;
    uint8_t  dmac_status;
    bool     dmac_flipflop;

    uint16_t kbd_queue[XL1200_KBD_QUEUE_CAP];
    uint16_t kbd_head;
    uint16_t kbd_tail;

    uint8_t  rx_fifo[XL1200_RX_FIFO_CAP];
    uint16_t rx_head;
    uint16_t rx_tail;

    uint8_t  ch_b_rx_fifo[XL1200_RX_FIFO_CAP];
    uint16_t ch_b_rx_head;
    uint16_t ch_b_rx_tail;

    uint8_t  tx_fifo[2][XL1200_RX_FIFO_CAP];
    uint16_t tx_head[2];
    uint16_t tx_tail[2];

    uint64_t serial_tx_count[2];
    uint64_t serial_rx_count[2];
    bool     scc_irq_pending;
    bool     dmac_irq_pending;
    Xl1200SerialCallbacks serial_cb;
    Xl1200InputSink       input_sink;

    int32_t  mouse_dx;
    int32_t  mouse_dy;
    uint8_t  mouse_buttons;

    bool     speaker_bit;
    bool     irq_pending;
    bool     headless;
    bool     quit_requested;
    bool     reset_requested;
    bool     nmi_requested;
    bool     status_bar_enabled;
    bool     cpu_halted;
    bool     cpu_paused;
    uint8_t  audio_flags;          /* XL1200_CONSOLE_AUDIO_FLAG_* (alignment pad) */
    uint8_t  audio_event_seq;      /* Wraps mod 256 on each audio transition (alignment pad) */
    uint32_t audio_guest_us;       /* Fallback/last guest_us timestamp (alignment pad) */
    uint64_t last_scsi_activity;
    uint8_t  scsi_led_hold;
    uint8_t  kbd_mod_mask;         /* Held SLB Ctrl/Hyper/Meta modifier state (alignment pad) */
    bool     kbd_nmi_pending;      /* Hardware SLB c-[m-]h-Function break latch (alignment pad) */
    uint8_t  slb_cmd_state;        /* SLB Ch.A TX command parser state (alignment pad) */
    uint8_t  slb_brightness;       /* SLB console brightness (alignment pad) */
    uint8_t  slb_volume;           /* SLB console volume (alignment pad) */
    uint8_t  slb_switchpack;       /* SLB console switchpack, default 0x06 (alignment pad) */
    bool     console_typematic;    /* 0=authentic suppress OS repeat, 1=allow host repeat */
    uint64_t last_eth_tx;
    uint64_t last_eth_rx;
    uint64_t last_eth_cd;
    uint8_t  eth_tx_hold;
    uint8_t  eth_rx_hold;
    uint8_t  eth_cd_hold;
    bool     overscan_trim;
    bool     pause_toggle_requested;
    bool     shutdown_armed;
    bool     mouse_captured;
    uint64_t shutdown_arm_ms;
    uint32_t view_x;
    uint32_t view_y;
    uint32_t view_w;
    uint32_t view_h;
    void    *sdl_handle;
};

void        console_hw_init(Xl1200Console *con, bool headless);
void        console_hw_reset(Xl1200Console *con);
uint32_t    console_hw_read(Xl1200Console *con, uint32_t pma);
void        console_hw_write(Xl1200Console *con, uint32_t pma, uint32_t value);
void        console_hw_push_key(Xl1200Console *con, uint16_t key_packet);
void        console_hw_push_mouse(Xl1200Console *con, int32_t dx, int32_t dy, uint8_t buttons);
bool        console_hw_push_ascii(Xl1200Console *con, int ch);
bool        console_hw_push_named_key(Xl1200Console *con, const char *name, bool down, bool up);
void        console_hw_service_dma(Xl1200Console *con, IvoryWord *io_sram, uint32_t io_sram_words);
void        console_hw_set_serial_callbacks(Xl1200Console *con, const Xl1200SerialCallbacks *cb);
bool        console_hw_push_serial_rx(Xl1200Console *con, uint8_t channel, uint8_t byte_val);
bool        console_hw_pop_serial_tx(Xl1200Console *con, uint8_t channel, uint8_t *out_byte);

typedef struct Xl1200VideoRec {
    FILE     *fp;
    bool      active;
    uint32_t  fps;
    uint32_t  frame_interval_us;
    uint32_t  width;
    uint32_t  height;
    uint64_t  next_capture_us;
    bool      has_last_us;
    uint32_t  last_clock_us;
    uint64_t  virtual_us;
    uint64_t  frames_written;
    uint32_t *argb_buf;
    uint8_t  *y_buf;
    uint8_t  *u_buf;
    uint8_t  *v_buf;
    void     *worker;
    char      path[512];
    void     *audio_host;          /* Optional Xl1200Audio * for synchronized .wav sidecar */
    bool      record_audio;        /* True when .wav sidecar recording is enabled */
    char      wav_path[512];       /* Companion .wav path derived from path */
    uint32_t  target_head;         /* 0 = B&W console, 1..8 = VME color head */
    bool    (*color_render_cb)(void *ctx, uint32_t head_idx,
                               uint32_t *dst_argb, uint32_t *out_w, uint32_t *out_h,
                               uint32_t max_pixels);
    void     *color_render_ctx;
} Xl1200VideoRec;

#define SDL_CONSOLE_MAX_COLOR_HEADS 8U

typedef enum Xl1200ScaleMode {
    XL1200_SCALE_NEAREST = 0,
    XL1200_SCALE_LINEAR  = 1,
    XL1200_SCALE_INTEGER = 2
} Xl1200ScaleMode;

typedef enum Xl1200CrtMode {
    XL1200_CRT_OFF       = 0,
    XL1200_CRT_SUBTLE    = 1,
    XL1200_CRT_AUTHENTIC = 2
} Xl1200CrtMode;

typedef enum Xl1200ReleaseHotkey {
    XL1200_RELEASE_RCTRL      = 0,
    XL1200_RELEASE_RALT       = 1,
    XL1200_RELEASE_CTRL_ALT   = 2,
    XL1200_RELEASE_F12        = 3,
    XL1200_RELEASE_SCROLLLOCK = 4
} Xl1200ReleaseHotkey;

IvoryStatus sdl_console_open(Xl1200Console *con, const char *title);
void        sdl_console_close(Xl1200Console *con);
bool        sdl_console_prepare_frame(Xl1200Console *con, const IvoryMem *mem);
void        sdl_console_flush_present(Xl1200Console *con, bool texture_dirty);
void        sdl_console_present(Xl1200Console *con, const IvoryMem *mem);
void        sdl_console_set_color_enabled(Xl1200Console *con, bool enabled);
bool        sdl_console_is_color_visible(const Xl1200Console *con);
void        sdl_console_set_color_visible(Xl1200Console *con, bool visible);
void        sdl_console_present_color(Xl1200Console *con, const uint32_t *rgba,
                                      uint32_t width, uint32_t height,
                                      bool video_on, const char *label);
void        sdl_console_set_color_head_enabled(Xl1200Console *con, uint32_t head_idx, bool enabled);
bool        sdl_console_is_color_head_visible(const Xl1200Console *con, uint32_t head_idx);
void        sdl_console_set_color_head_visible(Xl1200Console *con, uint32_t head_idx, bool visible);
uint32_t   *sdl_console_acquire_color_head_buf(Xl1200Console *con, uint32_t head_idx,
                                               uint32_t width, uint32_t height);
void        sdl_console_present_color_head(Xl1200Console *con, uint32_t head_idx,
                                           const uint32_t *rgba,
                                           uint32_t width, uint32_t height,
                                           bool video_on, const char *label);
void        sdl_console_set_color_primary(Xl1200Console *con, bool color_primary);
bool        sdl_console_is_color_primary(const Xl1200Console *con);
void        sdl_console_set_bw_visible(Xl1200Console *con, bool visible);
bool        sdl_console_is_bw_visible(const Xl1200Console *con);
void        sdl_console_compose_frame(Xl1200Console *con, const IvoryMem *mem,
                                      uint32_t *dst_argb, uint32_t width,
                                      uint32_t total_height);
void        sdl_console_poll_events(Xl1200Console *con);
int         sdl_console_scancode_to_symbolics_key(uint32_t sdl_scancode);

typedef enum Xl1200MediaOp {
    XL1200_MEDIA_NONE = 0,
    XL1200_MEDIA_ATTACH_CDROM = 1,
    XL1200_MEDIA_ATTACH_TAPE_RW = 2,
    XL1200_MEDIA_ATTACH_TAPE_RO = 3,
    XL1200_MEDIA_CREATE_TAPE_RW = 4,
    XL1200_MEDIA_DETACH = 5
} Xl1200MediaOp;

typedef struct Xl1200UiCallbacks {
    void *ctx;
    void (*on_media_request)(void *ctx, Xl1200MediaOp op, uint8_t target_id, const char *path);
    void (*on_keymap_changed)(void *ctx, uint32_t keymap_id);
    void (*on_power_reset)(void *ctx);
} Xl1200UiCallbacks;

void        sdl_console_set_ui_callbacks(Xl1200Console *con, const Xl1200UiCallbacks *cb);
void        sdl_console_set_keymap(Xl1200Console *con, uint32_t keymap_id);
uint32_t    sdl_console_get_keymap(const Xl1200Console *con);
void        sdl_console_set_media_label(Xl1200Console *con, uint8_t target_id, const char *path_or_null);
/* Status bar shows "POWER OFF" until the machine is first powered on (GUI). */
void                sdl_console_set_powered_off(Xl1200Console *con, bool powered_off);

void                sdl_console_set_scale_mode(Xl1200Console *con, Xl1200ScaleMode mode);
Xl1200ScaleMode     sdl_console_get_scale_mode(const Xl1200Console *con);
void                sdl_console_resize_native_1x(Xl1200Console *con);
void                sdl_console_set_crt_mode(Xl1200Console *con, Xl1200CrtMode mode);
Xl1200CrtMode       sdl_console_get_crt_mode(const Xl1200Console *con);
void                sdl_console_set_release_hotkey(Xl1200Console *con, Xl1200ReleaseHotkey hk);
Xl1200ReleaseHotkey sdl_console_get_release_hotkey(const Xl1200Console *con);
const char         *sdl_console_release_hotkey_label(Xl1200ReleaseHotkey hk);

IvoryStatus video_rec_start(Xl1200VideoRec *rec, const char *path, uint32_t fps,
                            Xl1200Console *con, const IvoryMem *mem, uint32_t cur_clock_us);
void        video_rec_maybe_capture(Xl1200VideoRec *rec, Xl1200Console *con,
                                    const IvoryMem *mem, uint32_t cur_clock_us);
void        video_rec_stop(Xl1200VideoRec *rec, Xl1200Console *con, const IvoryMem *mem);

/* ========================================================================== *
 * 7. INTEL 82586 ETHERNET, 82C54 PIT & MERLIN-II MOTHERBOARD (merlin.c)      *
 * ========================================================================== */

typedef enum EthBackendKind {
    ETH_BACKEND_NONE   = 0,
    ETH_BACKEND_TAP    = 1,
    ETH_BACKEND_PACKET = 2,
    ETH_BACKEND_USER   = 3,
    ETH_BACKEND_PCAP   = 4,
    ETH_BACKEND_CHAOS  = 5
} EthBackendKind;

#define ETH_82586_MAX_MC_ADDRS 64U

typedef struct EthHostCallbacks {
    void *ctx;
    bool (*on_tx_frame)(void *ctx, const uint8_t *frame, size_t len);
    int  (*poll_rx_frame)(void *ctx, uint8_t *dst, size_t cap);
} EthHostCallbacks;

struct Eth82586 {
    EthBackendKind backend;
    int            fd;
    int            if_index;
    char           ifname[64];
    uint8_t        mac_addr[6];
    uint8_t        ia_addr[6];
    uint8_t        mc_addrs[ETH_82586_MAX_MC_ADDRS][6];
    uint32_t       num_mc_addrs;
    uint8_t        ctrl_bits;
    bool           in_reset;
    bool           ca_prev;
    bool           ext_loopback;
    bool           initialized;
    bool           irq_pending;
    uint8_t        cfg_bytes[12];
    bool           al_loc;
    bool           int_loopback;
    bool           promiscuous;
    bool           broadcast_disable;
    bool           crc_in_mem;
    uint8_t        min_frame_len;
    uint32_t       scp_byte_addr;
    uint32_t       scb_base;
    uint32_t       scb_offset;
    uint16_t       scb_status;
    uint8_t        cu_state;
    uint8_t        ru_state;
    uint32_t       cu_next_cb_off;
    uint32_t       ru_cur_rfd_off;
    uint16_t       ru_cur_rbd_off; /* i82586 internal active RBD offset (alignment pad) */
    bool           ru_first_frame; /* i82586 true=first frame after RUC=START (alignment pad) */
    uint64_t       tx_packets;
    uint64_t       rx_packets;
    uint64_t       tx_errors;
    uint64_t       rx_errors;
    uint64_t       cd_events;
    uint32_t       last_tdr;
    EthHostCallbacks host_cb;
};

void        eth_82586_init(Eth82586 *eth, const uint8_t mac_addr[6]);
void        eth_82586_reset(Eth82586 *eth);
void        eth_82586_close(Eth82586 *eth);
void        eth_82586_set_callbacks(Eth82586 *eth, const EthHostCallbacks *cb, const char *label);
void        eth_82586_set_mac(Eth82586 *eth, const uint8_t mac_addr[6]);
void        eth_82586_write_ctrl(Eth82586 *eth, uint32_t ctrl_val,
                                 IvoryWord *io_sram, uint32_t io_sram_words);
void        eth_82586_poll_rx(Eth82586 *eth, IvoryWord *io_sram, uint32_t io_sram_words);
bool        eth_82586_irq_pending(const Eth82586 *eth);

/* Shell Linux TAP / AF_PACKET networking (eth_tap_linux.c) */
typedef struct EthTapBackend EthTapBackend;

EthTapBackend *eth_tap_linux_open_tap(const char *ifname, char *err_buf, size_t err_cap);
EthTapBackend *eth_tap_linux_open_packet(const char *ifname, char *err_buf, size_t err_cap);
void           eth_tap_linux_fill_callbacks(EthTapBackend *tap, EthHostCallbacks *out_cb);
const char    *eth_tap_linux_summary(const EthTapBackend *tap);
bool           eth_tap_linux_has_rx(const EthTapBackend *tap);
void           eth_tap_linux_close(EthTapBackend *tap);

/* Shell user-mode TCP/IP NAT networking (eth_slirp.c) */
typedef struct EthSlirpBackend EthSlirpBackend;

typedef struct EthSlirpHostFwd {
    bool     is_udp;
    char     host_addr[64];
    uint16_t host_port;
    char     guest_addr[64];
    uint16_t guest_port;
} EthSlirpHostFwd;

typedef struct EthSlirpConfig {
    const char            *net_cidr; /* NULL -> "10.0.2.0/24" */
    const EthSlirpHostFwd *hostfwds;
    size_t                 num_hostfwds;
} EthSlirpConfig;

bool             eth_slirp_parse_hostfwd(const char *spec, EthSlirpHostFwd *out);
EthSlirpBackend *eth_slirp_create(const EthSlirpConfig *cfg, char *err_buf, size_t err_cap);
void             eth_slirp_destroy(EthSlirpBackend *slirp);
void             eth_slirp_fill_callbacks(EthSlirpBackend *slirp, EthHostCallbacks *out_cb);
const char      *eth_slirp_summary(const EthSlirpBackend *slirp);

/* Host network interface enumeration entry (eth_pcap.c / eth_tap_win.c) */
typedef struct EthIfInfo {
    char name[128];
    char description[192];
    bool is_loopback;
} EthIfInfo;

/* Shell Chaosnet-over-UDP (cbridge / CHUDP) networking (eth_chaos_udp.c) */
typedef struct EthChaosUdp EthChaosUdp;

EthChaosUdp *eth_chaos_udp_open(const char *host_port, const uint8_t guest_mac[6],
                                char *err_buf, size_t err_cap);
void         eth_chaos_udp_close(EthChaosUdp *c);
void         eth_chaos_udp_callbacks(EthChaosUdp *c, EthHostCallbacks *out_cb);
bool         eth_chaos_udp_has_rx(EthChaosUdp *c);
uint16_t     eth_chaos_udp_local_port(const EthChaosUdp *c);
const char  *eth_chaos_udp_summary(const EthChaosUdp *c);

/* Shell EtherType multiplexer: IP (slirp) + Chaosnet (CHUDP) (eth_mux.c) */
typedef struct EthMux EthMux;

EthMux *eth_mux_create(const EthHostCallbacks *ip_cb,
                       bool (*ip_has_rx)(void *ctx),
                       const EthHostCallbacks *chaos_cb,
                       bool (*chaos_has_rx)(void *ctx));
void    eth_mux_destroy(EthMux *m);
void    eth_mux_callbacks(EthMux *m, EthHostCallbacks *out_cb);
bool    eth_mux_has_rx(EthMux *m);

/* Shell dynamically-loaded libpcap / Npcap backend (eth_pcap.c) */
typedef struct EthPcap EthPcap;

EthPcap    *eth_pcap_open(const char *ifname, const uint8_t guest_mac[6],
                          char *err_buf, size_t err_cap);
void        eth_pcap_close(EthPcap *p);
void        eth_pcap_callbacks(EthPcap *p, EthHostCallbacks *out_cb);
bool        eth_pcap_has_rx(EthPcap *p);
const char *eth_pcap_summary(const EthPcap *p);
size_t      eth_pcap_list_interfaces(EthIfInfo *out, size_t cap,
                                     char *err_buf, size_t err_cap);

/* Shell Windows TAP-Windows6 L2 adapter backend (eth_tap_win.c) */
typedef struct EthTapWin EthTapWin;

EthTapWin  *eth_tap_win_open(const char *ifname, char *err_buf, size_t err_cap);
void        eth_tap_win_close(EthTapWin *t);
void        eth_tap_win_callbacks(EthTapWin *t, EthHostCallbacks *out_cb);
bool        eth_tap_win_has_rx(EthTapWin *t);
const char *eth_tap_win_summary(const EthTapWin *t);
size_t      eth_tap_win_list_adapters(EthIfInfo *out, size_t cap,
                                      char *err_buf, size_t err_cap);

typedef struct Pit8254Channel {
    uint16_t count;
    uint16_t reload;
    uint16_t latch;
    uint8_t  mode;
    uint8_t  rw_mode;
    uint8_t  status_latch;
    bool     bcd;
    bool     count_latched;
    bool     status_latched;
    bool     read_hi;
    bool     write_hi;
    bool     gate;
    bool     out;
    bool     null_count;
    bool     armed;
    uint64_t frac_accum;
} Pit8254Channel;

struct Pit8254 {
    Pit8254Channel ch[3];
    uint8_t        ctrl_word;
    bool           irq_pending;
};

/* ========================================================================== *
 * 7b. MERLIN-II VMEBUS & VIC068 BRIDGE (vme_bus.c)                           *
 * ========================================================================== */

#define VME_MAX_DEVICES 8U

typedef enum VmeCardKind {
    VME_CARD_NONE         = 0,
    VME_CARD_IVPV         = 1, /* Paravirtual idle / mouse / RPC (docs/genera-pv.md) */
    VME_CARD_UNIVISION    = 2, /* Univision UDC-3400 (docs/color-graphics-plan.md) */
    VME_CARD_FRAMETHROWER = 3, /* Symbolics FrameThrower (docs/color-graphics-plan.md) */
    VME_CARD_IVFB         = 4  /* Optional separate linear color card */
} VmeCardKind;

typedef struct VmeDisplayInfo {
    bool     active;
    uint32_t width;
    uint32_t height;
    uint32_t bpp;
    uint32_t dirty_seq;
    char     label[32];
} VmeDisplayInfo;

typedef struct VmeDeviceOps {
    VmeCardKind kind;
    const char *name;
    bool (*read)(void *ctx, uint32_t vme_addr, uint8_t size, uint8_t amod, uint32_t *out);
    bool (*write)(void *ctx, uint32_t vme_addr, uint8_t size, uint8_t amod, uint32_t val);
    void (*tick)(void *ctx, uint64_t delta_us);
    void (*reset)(void *ctx);
    void (*destroy)(void *ctx);
    /* Optional interrupt interface (VME IRQ levels 1..7) */
    uint8_t (*pending_irq_mask)(const void *ctx); /* bit (level-1) for IRQ1..7 */
    bool    (*ack_irq)(void *ctx, uint8_t level, uint8_t *out_vector);
    /* Optional display scanout for color cards */
    bool (*get_display_info)(const void *ctx, uint32_t head_idx, VmeDisplayInfo *out);
    bool (*render_rgba)(const void *ctx, uint32_t head_idx, uint32_t *rgba_out, uint32_t max_pixels);
    /* Optional: true for pure VRAM/linear regions requiring no timer/IRQ MMIO sync */
    bool (*is_nosync_vram)(const void *ctx, uint32_t vme_addr);
    /* Optional: side-effect-free peek for debuggers/bug reports (falls back to read) */
    bool (*peek)(const void *ctx, uint32_t vme_addr, uint8_t size, uint8_t amod, uint32_t *out);
    /* Optional: hot-reload hook invoked by vme_bus_rebind_ops() with new core_cookie */
    void (*on_rebind)(void *ctx, uintptr_t core_cookie);
} VmeDeviceOps;

typedef struct VmeSlot {
    bool                occupied;
    VmeCardKind         kind;
    uint32_t            base_addr;
    uint32_t            size_bytes;
    uint8_t             addr_space_mask;
    uint8_t             irq_vector; /* Configured vector (0 = dynamic via ack_irq; 0x5F forbidden) */
    uint8_t             _pad[2];
    void               *ctx;
    const VmeDeviceOps *ops;
    char                name[32];
} VmeSlot;

typedef struct VmeSlotInfo {
    uint32_t    slot_index;
    bool        occupied;
    VmeCardKind kind;
    uint32_t    base_addr;
    uint32_t    size_bytes;
    uint8_t     addr_space_mask;
    uint8_t     pending_irq_mask;
    uint8_t     irq_vector;
    uint8_t     _pad;
    char        name[32];
} VmeSlotInfo;

VmeBus     *vme_bus_create(void);
void        vme_bus_destroy(VmeBus *bus);
void        vme_bus_reset(VmeBus *bus);
IvoryStatus vme_bus_register(VmeBus *bus, uint32_t base_addr, uint32_t size_bytes,
                             uint8_t addr_space_mask, uint8_t irq_vector,
                             void *ctx, const VmeDeviceOps *ops, uint32_t *out_slot);
IvoryStatus vme_bus_unregister(VmeBus *bus, uint32_t slot_index);
uint32_t    vme_bus_slot_count(const VmeBus *bus);
bool        vme_bus_get_slot_info(const VmeBus *bus, uint32_t slot_index, VmeSlotInfo *out);
bool        vme_bus_get_display_info(const VmeBus *bus, uint32_t slot_index,
                                     uint32_t head_idx, VmeDisplayInfo *out);
bool        vme_bus_render_rgba(const VmeBus *bus, uint32_t slot_index, uint32_t head_idx,
                                uint32_t *rgba_out, uint32_t max_pixels);
void        vme_bus_tick(VmeBus *bus, uint64_t delta_us);
IvoryStatus vme_bus_direct_read(VmeBus *bus, uint32_t pma, IvoryWord *out);
IvoryStatus vme_bus_direct_write(VmeBus *bus, uint32_t pma, IvoryWord val);
bool        vme_bus_direct_peek(const VmeBus *bus, uint32_t pma, IvoryWord *out);
bool        vme_bus_is_nosync_vram(const VmeBus *bus, uint32_t vme_addr);
bool        vme_bus_direct_pma_is_nosync_vram(const VmeBus *bus, uint32_t pma);
IvoryStatus vme_bus_polled_read(VmeBus *bus, uint32_t pma, IvoryWord *out);
IvoryStatus vme_bus_polled_write(VmeBus *bus, uint32_t pma, IvoryWord val);
IvoryStatus vme_bus_slave_buf_read(VmeBus *bus, uint32_t pma, IvoryWord *out);
IvoryStatus vme_bus_slave_buf_write(VmeBus *bus, uint32_t pma, IvoryWord val);
bool        vme_bus_slave_read32(const VmeBus *bus, uint32_t word_offset, uint32_t *out);
bool        vme_bus_slave_write32(VmeBus *bus, uint32_t word_offset, uint32_t val);
void        vme_bus_raise_slave_irq(VmeBus *bus);
uint32_t    vme_bus_pending_merlin_irqs(const VmeBus *bus);
void        vme_bus_refresh_irqs(MerlinBoard *board);
void        vme_bus_rebind_ops(VmeBus *bus);
uint32_t    vme_bus_shuffle32(uint32_t val, uint32_t mode);

/* Built-in VMEbus expansion cards (vme_univision.c, vme_ivpv.c) */
IvoryStatus         vme_univision_attach(MerlinBoard *board, uint32_t vme_base,
                                         uint32_t width, uint32_t height,
                                         uint8_t default_bpp, uint32_t *out_slot);
uint32_t            vme_univision_set_sync_size(MerlinBoard *board, uint32_t width,
                                                uint32_t height);
const VmeDeviceOps *vme_univision_get_ops(void);
IvoryStatus         vme_ivpv_attach(MerlinBoard *board, uint32_t vme_base,
                                    uint32_t *out_slot);
const VmeDeviceOps *vme_ivpv_get_ops(void);

struct MerlinBoard {
    MerlinProcessorConfigReg  proc_config;
    MerlinProcessorControlReg proc_control;
    uint32_t                  mem_control;

    uint32_t                  leds;
    uint32_t                  timers[16];
    Pit8254                   pit;
    uint32_t                  vic068[0x100];
    uint8_t                   esdi_dp8466[64];
    uint32_t                  esdi_cable_status;

    uint32_t                  interval_timer_count;
    uint32_t                  interval_timer_ctrl;
    uint32_t                  audio_reg;
    IvoryWord                 b_to_c_latch[4];
    IvoryWord                 c_to_b_latch[4];
    uint32_t                  vme_timeout;
    uint32_t                  vme_int_req_vec;
    uint32_t                  vme_ownership;
    uint32_t                  bbus_lock;
    MerlinInterruptControlReg irq_ctrl;

    uint8_t                   io0_id_rom[32];
    uint32_t                  io0_ctrl_latch;

    Wd33c93Scsi               scsi;
    Mk48t02Nvram              nvram;
    Xl1200Console             console;
    Eth82586                  eth;
    IvoryWord                *io_sram;
    uint32_t                  eth_rx_poll_div;
    uint32_t                  cache_control;
    uint8_t                   dma_service_pending;
    bool                      run_light_seen_active;
    uint32_t                  irq_active_cached;
    uint64_t                  vram_write_count;
    uint64_t                  mmio_activity_count;
    uint32_t                  main_serial;    /* Default 1200 (0x000004B0) LE at #o777400040 */
    uint16_t                  main_mfg_days;  /* Days since 1982-01-01 LE at #o777400044     */
    uint16_t                  main_id_flags;  /* Bit 0: custom main_serial/mfg_days active   */
    uint32_t                  io0_polled_latch; /* Shared 8-bit polled read latch (bit 8=valid, 7:0=byte) */
    uint32_t                  _ext_pad0;        /* Pad to 8-byte slot */
    struct VmeBus            *vme;              /* Heap-allocated Merlin-II VMEbus & VIC068 bridge */
    uint32_t                  pv_idle_yield_us; /* Inline hot-path IVPV idle yield hint */
    uint32_t                  _vme_pad;
    Xl1200AudioCallback       audio_cb;         /* Host console audio transition hook (4 slots) */
    MerlinEsdi               *esdi;             /* Heap-allocated IO0 DP8466 ESDI ctrl (1 slot) */
    MerlinIoBoard            *extra_io[2];      /* Heap-allocated IO1 & IO2 boards (2 slots) */
    Xl1200SerialExtCallbacks  serial_ext_cb;    /* Optional modem/HDLC serial hooks (5 slots) */
    void                     *serial_ext;       /* Optional heap-allocated HDLC/SLB ext state (1 slot) */
    uint64_t                  _reserved[1038];
};

_Static_assert(sizeof(MerlinBoard) == 278528U && (sizeof(MerlinBoard) % 4096U) == 0U,
               "MerlinBoard must be page-aligned multiple of 4096 bytes");

/* Register or clear the host audio transition callback without bumping Core ABI v5. */
static inline void merlin_set_audio_callback(MerlinBoard *board,
                                             const Xl1200AudioCallback *cb) {
    if (board == NULL) {
        return;
    }
    if (cb != NULL && cb->on_audio_change != NULL) {
        board->audio_cb = *cb;
        board->audio_cb.board_cookie = (uintptr_t)board ^ (uintptr_t)cb->on_audio_change;
        board->console.audio_flags |= XL1200_CONSOLE_AUDIO_FLAG_BOARD_CB;
    } else {
        board->audio_cb.ctx = NULL;
        board->audio_cb.on_audio_change = NULL;
        board->audio_cb.get_guest_us = NULL;
        board->audio_cb.board_cookie = 0U;
        board->console.audio_flags &= (uint8_t)~XL1200_CONSOLE_AUDIO_FLAG_BOARD_CB;
    }
}

static inline void merlin_set_serial_ext_callbacks(MerlinBoard *board,
                                                   const Xl1200SerialExtCallbacks *cb) {
    if (board == NULL) {
        return;
    }
    if (cb != NULL &&
        (cb->set_modem_ctrl != NULL || cb->tx_frame != NULL || cb->rx_frame != NULL)) {
        board->serial_ext_cb = *cb;
        uintptr_t fn_bits = (uintptr_t)cb->set_modem_ctrl ^
                            (uintptr_t)cb->tx_frame ^
                            (uintptr_t)cb->rx_frame;
        board->serial_ext_cb.board_cookie = (uintptr_t)board ^ fn_bits;
        board->console.audio_flags |= XL1200_CONSOLE_FLAG_SERIAL_EXT_CB;
    } else {
        board->serial_ext_cb.ctx = NULL;
        board->serial_ext_cb.set_modem_ctrl = NULL;
        board->serial_ext_cb.tx_frame = NULL;
        board->serial_ext_cb.rx_frame = NULL;
        board->serial_ext_cb.board_cookie = 0U;
        board->console.audio_flags &= (uint8_t)~XL1200_CONSOLE_FLAG_SERIAL_EXT_CB;
    }
}

static inline void console_hw_set_audio_guest_us(Xl1200Console *con, uint32_t guest_us) {
    if (con != NULL) {
        con->audio_guest_us = guest_us;
    }
}

typedef struct MerlinIdentityConfig {
    uint32_t main_serial;        /* #o777400040 & #o777400060 bytes 0..3 LE (si:machine-model) */
    uint16_t main_mfg_days;      /* #o777400040 & #o777400060 bytes 4..5 LE                    */
    uint32_t io0_serial;         /* #o10400260000 rom[7..10] LE (merlin-io-board)              */
    uint32_t io0_part_number;    /* rom[3..6] LE (default 170082 = 0x00029862)                 */
    uint8_t  io0_mfg_rev;        /* rom[11] (default 1)                                        */
    uint8_t  io0_func_rev;       /* rom[12] (default 1)                                        */
    uint8_t  io0_minor_rev;      /* rom[13] (default 0)                                        */
    uint16_t io0_mfg_days;       /* rom[14..15] LE (default 3650 = 0x0E42)                     */
    uint8_t  monitor_type;       /* rom[22]: 0 = Philips, 1 = Sony                             */
    uint8_t  mac_addr[6];        /* rom[16..21], nvram[0x20..0x25], eth.mac_addr & eth.ia_addr */
    uint32_t eco_reg;            /* board->vme_timeout (0 = keep MERLIN_ECO_DEFAULT)           */
    int64_t  rtc_offset_sec;     /* board->nvram.time_offset_sec                               */
    bool     update_rtc_offset;
} MerlinIdentityConfig;

#define MERLIN_ID_FLAG_CUSTOM_MAIN UINT16_C(0x0001) /* Custom main_serial/main_mfg_days active */
#define MERLIN_ID_FLAG_CUSTOM_ECO  UINT16_C(0x0002) /* Custom eco_reg active across resets */
#define MERLIN_ID_FLAG_EXP_MEM0    UINT16_C(0x0004) /* Expansion Memory Board #0 populated */
#define MERLIN_ID_FLAG_EXP_MEM1    UINT16_C(0x0008) /* Expansion Memory Board #1 populated */
#define MERLIN_ID_FLAG_EXP_MEM2    UINT16_C(0x0010) /* Expansion Memory Board #2 populated */
#define MERLIN_ID_FLAG_IO1         UINT16_C(0x0020) /* Secondary I/O Board #1 populated */

/* National DP8466 ESDI Disk Controller (esdi_dp8466.c) */
#define MERLIN_ESDI_MAX_DRIVES     7U    /* ESDI drive IDs 1..7 */
#define MERLIN_ESDI_MAX_PORTS      4U    /* Radial data ports 0..1 internal, 2..3 external */
#define MERLIN_ESDI_SECTOR_BYTES   1280U /* 256 x 40-bit Ivory words = 320 x 32-bit words */

MerlinEsdi *esdi_dp8466_create(void);
void        esdi_dp8466_destroy(MerlinEsdi *esdi);
void        esdi_dp8466_reset(MerlinEsdi *esdi);
IvoryStatus esdi_dp8466_attach_disk(MerlinEsdi *esdi, uint8_t port, uint8_t drive_id,
                                    const char *image_path, bool read_only);
IvoryStatus esdi_dp8466_attach_disk_overlay(MerlinEsdi *esdi, uint8_t port, uint8_t drive_id,
                                            const char *base_path, const char *overlay_path);
void        esdi_dp8466_detach_disk(MerlinEsdi *esdi, uint8_t drive_id);
void        esdi_dp8466_detach_all(MerlinEsdi *esdi);
bool        esdi_dp8466_is_mmio_offset(uint32_t board_off);
uint32_t    esdi_dp8466_read(MerlinEsdi *esdi, uint32_t board_off, bool twiddle_ids);
void        esdi_dp8466_write(MerlinEsdi *esdi, uint32_t board_off, uint32_t value,
                              bool twiddle_ids, IvoryWord *io_sram, uint32_t io_sram_words);
uint32_t    esdi_dp8466_pending_irqs(const MerlinEsdi *esdi);
bool        esdi_dp8466_get_drive_geometry(const MerlinEsdi *esdi, uint8_t drive_id,
                                           uint16_t *out_cyls, uint16_t *out_heads,
                                           uint16_t *out_spt, uint8_t *out_port);

/* Multiple Merlin I/O Boards Slots 1 & 2 (merlin_io_board.c) */
IvoryStatus merlin_io_enable_slot(MerlinBoard *board, uint8_t slot, bool enable);
bool        merlin_io_slot_enabled(const MerlinBoard *board, uint8_t slot);
void        merlin_io_set_mac(MerlinBoard *board, uint8_t slot, const uint8_t mac[6]);
void        merlin_io_set_eth_callbacks(MerlinBoard *board, uint8_t slot,
                                        const EthHostCallbacks *cb, const char *label);
IvoryStatus merlin_io_attach_scsi_disk(MerlinBoard *board, uint8_t slot, uint8_t target_id,
                                       const char *image_path, bool read_only);
IvoryStatus merlin_io_attach_scsi_disk_overlay(MerlinBoard *board, uint8_t slot,
                                               uint8_t target_id,
                                               const char *base_path,
                                               const char *overlay_path);
IvoryStatus merlin_io_attach_scsi_cdrom(MerlinBoard *board, uint8_t slot, uint8_t target_id,
                                        const char *image_path);
IvoryStatus merlin_io_attach_scsi_tape(MerlinBoard *board, uint8_t slot, uint8_t target_id,
                                       const char *image_path, bool read_only);
IvoryStatus merlin_esdi_attach_disk(MerlinBoard *board, uint8_t io_slot,
                                    uint8_t port, uint8_t drive_id,
                                    const char *image_path, bool read_only);
IvoryStatus merlin_esdi_attach_disk_overlay(MerlinBoard *board, uint8_t io_slot,
                                            uint8_t port, uint8_t drive_id,
                                            const char *base_path, const char *overlay_path);
void        merlin_esdi_detach_disk(MerlinBoard *board, uint8_t io_slot, uint8_t drive_id);

void        merlin_io_board_destroy(MerlinIoBoard *io);
void        merlin_io_board_reset(MerlinIoBoard *io);
void        merlin_io_board_tick(MerlinIoBoard *io, uint64_t delta_us);
void        merlin_io_board_service_dma(MerlinIoBoard *io);
uint32_t    merlin_io_board_pending_irqs(const MerlinIoBoard *io, uint32_t mask);
IvoryStatus merlin_io_board_read(MerlinIoBoard *io, uint32_t pma, bool twiddle_ids,
                                 IvoryWord *out);
IvoryStatus merlin_io_board_write(MerlinIoBoard *io, uint32_t pma, bool twiddle_ids,
                                  IvoryWord val);

void        merlin_init(MerlinBoard *board, bool headless);
void        merlin_destroy(MerlinBoard *board);
void        merlin_reset(MerlinBoard *board);
void        merlin_warm_reset(MerlinBoard *board);
void        merlin_set_mac(MerlinBoard *board, const uint8_t mac[6]);
void        merlin_set_identity(MerlinBoard *board, const MerlinIdentityConfig *cfg);
void        merlin_tick(MerlinBoard *board, IvoryCpu *cpu, uint64_t delta_us);
void        merlin_service_dma(MerlinBoard *board, IvoryCpu *cpu);
void        merlin_refresh_irq_cache(MerlinBoard *board);
uint64_t    merlin_us_until_next_timer_irq(const MerlinBoard *board);
bool        merlin_irq_asserted(const MerlinBoard *board);
bool        merlin_high_prio_irq_asserted(const MerlinBoard *board);
bool        merlin_low_prio_irq_asserted(const MerlinBoard *board);
IvoryStatus merlin_io_read(MerlinBoard *board, uint32_t pma, IvoryWord *out);
IvoryStatus merlin_io_write(MerlinBoard *board, uint32_t pma, IvoryWord val);

/* ========================================================================== *
 * 8. MEMORY SUBSYSTEM, PHT & MAP CACHE (mem.c)                               *
 * ========================================================================== */

typedef struct IvoryMapCacheEntry {
    uint32_t   vpn;
    uint32_t   ppn;
    uint8_t    ephemeral_ref;   /* 4 bits (<3:0> of PHT1) */
    bool       cache_inhibit;   /* <5> of PHT1 */
    bool       modified;        /* <7> of PHT1 */
    bool       write_protect;   /* <6> of PHT1 */
    bool       transport_trap;  /* <4> of PHT1 */
    bool       valid;
    bool       used_for_icache; /* Uses existing alignment padding (sizeof unchanged) */
    IvoryWord *host_page;
} IvoryMapCacheEntry;

_Static_assert(sizeof(IvoryMapCacheEntry) == 24U,
               "IvoryMapCacheEntry size must remain 24 bytes (ABI v5)");

#define IVORY_MAX_WATCHPOINTS 4U
#define IVORY_SNAP_PAGE_WORDS 256U

/* ========================================================================== *
 * 8a. DECODED INSTRUCTION PAGE CACHE (IvoryDcache, cpu_decode.c)             *
 * ========================================================================== */

#define IVORY_DCACHE_SETS          512U
#define IVORY_DCACHE_WAYS          4U
#define IVORY_DCACHE_PAGES         (IVORY_DCACHE_SETS * IVORY_DCACHE_WAYS) /* 2048 */
#define IVORY_DCACHE_PROM_SENTINEL UINT32_C(0x80000000)
#define IVORY_DCACHE_TT_FLAG       UINT32_C(0x02000000) /* bit 25: PHT1.transport_trap == 1 */
#define IVORY_DCACHE_EMPTY_PPN     UINT32_C(0xFFFFFFFF)
#define IVORY_DCACHE_FW_EPH_PTR    UINT8_C(0x01)        /* TT_FLAG=1 & >=1 Zone-0 non-NULL ptr FW */
#define IVORY_DCACHE_FW_ZONE_PTR   UINT8_C(0x02)        /* TT_FLAG=1 & >=1 Zone-0..30 non-NULL ptr FW */

#define IVORY_ASM_L0_PAGES_COUNT   512U
#define IVORY_ASM_L0_PAGES_MASK    (IVORY_ASM_L0_PAGES_COUNT - 1U)
#define IVORY_IC_L0_PAGES_COUNT    512U
#define IVORY_IC_L0_PAGES_MASK     (IVORY_IC_L0_PAGES_COUNT - 1U)
#define IVORY_IC_MAP_SETS          512U
#define IVORY_IC_MAP_WAYS          4U

typedef enum IvoryAccelTier {
    IVORY_ACCEL_PORTABLE64   = 0, /* Pure C11 scalar decode + C threaded loop */
    IVORY_ACCEL_AVX2_C       = 1, /* x86-64-v3 AVX2 decode + C threaded loop */
    IVORY_ACCEL_AVX2_ASM     = 2, /* x86-64-v3 AVX2 decode + x64-v3 ASM hot loop */
    /* 3..4 reserved (retired AVX-512 tiers; ABI v5 enum values preserved) */
    IVORY_ACCEL_JIT_X64      = 5, /* W^X basic-block x86-64-v3 JIT + AVX2 decode */
    IVORY_ACCEL_ARM64_NEON_C = 6, /* ARMv8.0-A NEON decode + C threaded loop */
    IVORY_ACCEL_ARM64_ASM    = 7  /* ARMv8.0-A NEON decode + ARM64 ASM hot loop */
} IvoryAccelTier;

static inline bool ivory_accel_uses_asm(uint8_t tier) {
    return tier == (uint8_t)IVORY_ACCEL_AVX2_ASM ||
           tier == (uint8_t)IVORY_ACCEL_ARM64_ASM;
}

static inline bool ivory_accel_uses_jit(uint8_t tier) {
    return tier == (uint8_t)IVORY_ACCEL_JIT_X64;
}

static inline bool ivory_accel_uses_avx2(uint8_t tier) {
    return tier == (uint8_t)IVORY_ACCEL_AVX2_C || tier == (uint8_t)IVORY_ACCEL_AVX2_ASM;
}

static inline bool ivory_accel_uses_neon(uint8_t tier) {
    return tier == (uint8_t)IVORY_ACCEL_ARM64_NEON_C || tier == (uint8_t)IVORY_ACCEL_ARM64_ASM;
}

static inline const char *ivory_accel_tier_name(uint8_t tier) {
    switch ((IvoryAccelTier)tier) {
    case IVORY_ACCEL_AVX2_C:       return "avx2_c";
    case IVORY_ACCEL_AVX2_ASM:     return "avx2";
    case IVORY_ACCEL_JIT_X64:      return "jit";
    case IVORY_ACCEL_ARM64_NEON_C: return "neon_c";
    case IVORY_ACCEL_ARM64_ASM:    return "arm64_asm";
    case IVORY_ACCEL_PORTABLE64:
    default:                       return "portable";
    }
}

typedef enum IvoryHandlerId {
    /* 0..255: Packed halfword opcodes (1:1 with IvoryOpcode 000..0377) */
    HANDLER_OP_BASE                        = 0,

    /* 256..271: Fullword instructions, traps & decoded-page boundary sentinel */
    HANDLER_FW_PUSH_CONST                  = 256,
    HANDLER_FW_PUSH_EVCP                   = 257,
    HANDLER_FW_CALL_COMPILED_EVEN          = 258,
    HANDLER_FW_CALL_COMPILED_ODD           = 259,
    HANDLER_FW_CALL_INDIRECT               = 260,
    HANDLER_FW_CALL_GENERIC                = 261,
    HANDLER_FW_CALL_COMPILED_EVEN_PREFETCH = 262,
    HANDLER_FW_CALL_COMPILED_ODD_PREFETCH  = 263,
    HANDLER_FW_CALL_INDIRECT_PREFETCH      = 264,
    HANDLER_FW_CALL_GENERIC_PREFETCH       = 265,
    HANDLER_TRAP_FENCE                     = 266,
    HANDLER_TRAP_ODD_FULLWORD              = 267,
    HANDLER_TRAP_ILLEGAL_FULLWORD          = 268,
    HANDLER_TRAP_UNIMP_OPCODE              = 269,
    HANDLER_PAGE_EXIT                      = 270,
    HANDLER_TRAP_FETCH_TRANSPORT           = 271,

    /* 272..282: Wave 3.2 addressing-mode specialized packed handlers */
    HANDLER_SPEC_START                     = 272,
    HANDLER_PUSH_FP                        = 272,
    HANDLER_PUSH_LP                        = 273,
    HANDLER_PUSH_SP_IDX                    = 274,
    HANDLER_PUSH_IMM                       = 275,
    HANDLER_PUSH_SP_POP                    = 276,
    HANDLER_POP_FP                         = 277,
    HANDLER_POP_LP                         = 278,
    HANDLER_POP_SP_IDX                     = 279,
    HANDLER_MOVEM_FP                       = 280,
    HANDLER_MOVEM_LP                       = 281,
    HANDLER_MOVEM_SP_IDX                   = 282,
    HANDLER_SPEC_END                       = 282,

    /* 283..295: Stage 2 (Option B) decode-time superinstructions */
    HANDLER_SUPER_START                    = 283,
    HANDLER_SUPER_PUSH_FP_PUSH_FP          = 283,
    HANDLER_SUPER_PUSH_FP_LDB              = 284,
    HANDLER_SUPER_PUSH_FP_PTR_PLUS         = 285,
    HANDLER_SUPER_PUSH_FP_TYPE_MEMBER      = 286,
    HANDLER_SUPER_PUSH_FP_BR_FALSE         = 287,
    HANDLER_SUPER_PUSH_FP_SET_TAG          = 288,
    HANDLER_SUPER_TYPE_MEMBER_BR_FALSE     = 289,
    HANDLER_SUPER_EQ_BR_FALSE              = 290,
    HANDLER_SUPER_LESSP_BR_FALSE           = 291,
    HANDLER_SUPER_LESSP_BR_TRUE            = 292,
    HANDLER_SUPER_EQ_NP_BR_TRUE_XPOP       = 293,
    HANDLER_SUPER_ZEROP_BR_FALSE           = 294,
    HANDLER_SUPER_BLOCK1_WRITE_PAIR        = 295,
    HANDLER_SUPER_END                      = 295,

    HANDLER_TABLE_SIZE                     = 512
} IvoryHandlerId;

typedef struct IvoryDecodedSlot {
    uint16_t handler_id; /* 0..511 index into read-only dispatch table (reload-safe)       */
    int8_t   stride;     /* Sequential delta: -1 (CDR=2), +1, +2 (CDR=3/FW), +3 (Odd CDR=3) */
    uint8_t  aux;        /* DTP for constants/calls, min_args for ENTRY, or mode/opcode    */
    uint32_t imm;        /* 32-bit pointer/constant payload, branch delta, or offset       */
} IvoryDecodedSlot;

_Static_assert(sizeof(IvoryDecodedSlot) == 8U,
               "IvoryDecodedSlot must be exactly 8 bytes");

typedef struct IvoryDecodedPage {
    const IvoryWord *raw_page;       /* Underlying 256-word RAM/PROM page for cold paths */
    uint32_t         ppn_tag;        /* 24-bit RAM PPN or IVORY_DCACHE_PROM_SENTINEL|pg  */
    uint8_t          lru_bit;        /* 2-way LRU replacement bit (stored on way-0)      */
    uint8_t          _pad[3];
    IvoryDecodedSlot raw_slots[516]; /* [0]=slot -1, [1..512]=0..511, [513..515]=512..514 */
} IvoryDecodedPage;

#define DPAGE_SLOTS(dp) (&(dp)->raw_slots[1])

typedef struct IvoryAsmL0Page {
    uint32_t                vpn;
    uint32_t                gen;
    const IvoryDecodedPage *dpage;
} IvoryAsmL0Page;

typedef struct IvoryIcL0Entry {
    uint32_t         vpn;
    uint32_t         ppn_tag;
    uint64_t         epoch;
    const IvoryWord *page;
} IvoryIcL0Entry;

/* Dedicated 4-way Instruction Map Cache entry (16 bytes; 4 ways = 1 cache line) */
typedef struct IvoryIcMapEntry {
    uint32_t         vpn;
    uint32_t         ppn_tag;   /* (ppn & 0x00FFFFFF) | (transport_trap ? IVORY_DCACHE_TT_FLAG : 0) */
    const IvoryWord *host_page; /* NULL when invalid */
} IvoryIcMapEntry;

_Static_assert(sizeof(IvoryIcMapEntry) == 16U,
               "IvoryIcMapEntry must be exactly 16 bytes");

struct IvoryDcache {
    uint32_t         ppn_tags[IVORY_DCACHE_SETS][IVORY_DCACHE_WAYS]; /* 8 KiB 4-way tags */
    uint8_t          plru[IVORY_DCACHE_SETS];                        /* 512 B 3-bit tree-PLRU */
    uint8_t          tt_fw_flags[IVORY_DCACHE_SETS][IVORY_DCACHE_WAYS]; /* 2 KiB selective TT flags */
    uint8_t          accel_tier;                                     /* Active IvoryAccelTier */
    uint8_t          decode_tier;                                    /* Host SIMD decode/PHT tier */
    uint8_t          _pad[2];
    uint32_t         asm_l0_gen;                                     /* Persistent ASM L0 gen */
    uint32_t         cached_zone_oldspace;                           /* Decoded zone_oldspace */
    uint32_t         cached_ephemeral_oldspace;                      /* Decoded ephemeral_oldspace */
    uint64_t         inval_epoch;                                    /* Bumped on matching inval/flush */
    uint64_t         asm_l0_inval_epoch;                             /* Last inval_epoch synced to asm_l0 */
    uint64_t         asm_l0_code_map_epoch;                          /* Last code_map_epoch synced to asm_l0 */
    uint64_t         next_zero_epoch;                                /* Fallback epoch for zero-init test mems */
    uintptr_t        core_cookie;                                    /* (uintptr_t)&ivory_dcache_flush */
    IvoryJitState   *jit;                                            /* Lazy W^X x86-64 JIT state */
    IvoryAsmL0Page   asm_l0[IVORY_ASM_L0_PAGES_COUNT];               /* 8 KiB persistent ASM L0 */
    IvoryIcL0Entry   ic_l0[IVORY_IC_L0_PAGES_COUNT];                 /* 12 KiB persistent I-cache L0 */
    uint8_t          ic_map_plru[IVORY_IC_MAP_SETS];                 /* 512 B 3-bit tree-PLRU for I-TLB */
    IvoryIcMapEntry  ic_map_cache[IVORY_IC_MAP_SETS][IVORY_IC_MAP_WAYS]; /* 32 KiB 4-way Split I-TLB */
    IvoryDecodedPage pages[IVORY_DCACHE_PAGES];                      /* 2048 decoded pages */
};

static inline uint8_t ivory_dcache_effective_decode_tier(const IvoryDcache *dcache) {
    if (!dcache) {
        return (uint8_t)IVORY_ACCEL_PORTABLE64;
    }
    uint8_t t = dcache->accel_tier;
    if (t == (uint8_t)IVORY_ACCEL_JIT_X64) {
        return dcache->decode_tier;
    }
    return t;
}

static inline uint32_t ivory_dcache_set_idx(uint32_t ppn_tag) {
    uint32_t k = ppn_tag & ~IVORY_DCACHE_TT_FLAG;
    return (k ^ (k >> 9) ^ (k >> 18)) & (IVORY_DCACHE_SETS - 1U);
}

static inline void ivory_dcache_invalidate_ppn(IvoryDcache *dcache, uint32_t ppn) {
    if (!dcache) {
        return;
    }
    uint32_t ppn_key = ppn & ~IVORY_DCACHE_TT_FLAG;
    uint32_t set = ivory_dcache_set_idx(ppn_key);
    uint32_t *tags = dcache->ppn_tags[set];
    uint32_t t0 = tags[0], t1 = tags[1], t2 = tags[2], t3 = tags[3];
    if (((t0 & ~IVORY_DCACHE_TT_FLAG) == ppn_key) ||
        ((t1 & ~IVORY_DCACHE_TT_FLAG) == ppn_key) ||
        ((t2 & ~IVORY_DCACHE_TT_FLAG) == ppn_key) ||
        ((t3 & ~IVORY_DCACHE_TT_FLAG) == ppn_key)) {
        if ((t0 & ~IVORY_DCACHE_TT_FLAG) == ppn_key) {
            tags[0] = IVORY_DCACHE_EMPTY_PPN;
            dcache->tt_fw_flags[set][0] = 0U;
        }
        if ((t1 & ~IVORY_DCACHE_TT_FLAG) == ppn_key) {
            tags[1] = IVORY_DCACHE_EMPTY_PPN;
            dcache->tt_fw_flags[set][1] = 0U;
        }
        if ((t2 & ~IVORY_DCACHE_TT_FLAG) == ppn_key) {
            tags[2] = IVORY_DCACHE_EMPTY_PPN;
            dcache->tt_fw_flags[set][2] = 0U;
        }
        if ((t3 & ~IVORY_DCACHE_TT_FLAG) == ppn_key) {
            tags[3] = IVORY_DCACHE_EMPTY_PPN;
            dcache->tt_fw_flags[set][3] = 0U;
        }
        dcache->inval_epoch++;
    }
}

IvoryDcache      *ivory_dcache_init(void);
void              ivory_dcache_destroy(IvoryDcache *dcache);
void              ivory_dcache_flush(IvoryDcache *dcache);
bool              ivory_dcache_invalidate_oldspace(IvoryDcache *dcache,
                                                   bool zone_changed,
                                                   bool eph_changed);
void              ivory_decode_fuse_superinsns(IvoryDecodedPage *dp);
void              ivory_decode_page_scalar(IvoryDecodedPage *dp, uint32_t ppn_tag,
                                           const IvoryWord *raw_page,
                                           uint32_t zone_oldspace,
                                           uint32_t ephemeral_oldspace);
IvoryDecodedPage *ivory_dcache_lookup_or_decode(IvoryDcache *dcache, uint32_t ppn_tag,
                                                const IvoryWord *raw_page,
                                                uint32_t zone_oldspace,
                                                uint32_t ephemeral_oldspace);

/* Runtime CPUID/XGETBV / ARM64 dispatch & SIMD page decoders (cpu_v3_avx2.c, cpu_arm64_neon.c) */
uint8_t           ivory_host_select_tier(void);
uint8_t           ivory_host_select_decode_tier(void);
void              ivory_decode_page_avx2(IvoryDecodedPage *dp, uint32_t ppn_tag,
                                         const IvoryWord *raw_page,
                                         uint32_t zone_oldspace,
                                         uint32_t ephemeral_oldspace);
void              ivory_decode_page_neon(IvoryDecodedPage *dp, uint32_t ppn_tag,
                                         const IvoryWord *raw_page,
                                         uint32_t zone_oldspace,
                                         uint32_t ephemeral_oldspace);

typedef struct IvoryWatchpoint {
    bool     active;
    bool     is_vma;
    uint32_t addr;
} IvoryWatchpoint;

struct IvoryMemBank {
    uint32_t   base_pma;       /* 0x00000000, 0x10000000, 0x20000000, 0x30000000 */
    uint32_t   word_count;     /* 0 if unpopulated; <= 8 MW (b0) or <= 256 MW (b1..3) */
    IvoryWord *words;          /* Sparse host backing (emu_sparse_alloc) */
    uint64_t  *dirty_bitmap;   /* 1 bit per 256-word page (for COW & .snap) */
    uint32_t   dirty_bm_words; /* Number of uint64_t words in dirty_bitmap */
};

struct IvoryMemBanks {
    IvoryMemBank bank[IVORY_MERLIN_NUM_MEM_BANKS]; /* 0=Main, 1=Mem0, 2=Mem1, 3=Mem2 */
    uint64_t     total_words;
};

struct IvoryMem {
    IvoryWord         *ram;
    uint32_t           ram_words;
    IvoryWord         *vram;
    uint32_t           vram_words;
    IvoryWord         *boot_prom;
    uint32_t           boot_prom_words;
    IvoryWord          boot_comm[IVORY_BOOT_COMM_AREA_WORDS];
    IvoryWord         *io_sram; /* 64 KW at MERLIN_IO_BOARD0_BASE_PMA */
    IvoryWord         *scsi_io_buf;
    IvoryMapCacheEntry map_cache[IVORY_EMU_MAP_CACHE_SIZE];
    MerlinBoard       *board;

    uint64_t          *ram_dirty_bitmap;
    uint32_t           ram_dirty_words;
    uint64_t          *vram_dirty_bitmap;
    uint32_t           vram_dirty_words;
    uint32_t           map_epoch;
    IvoryWatchpoint    watchpoints[IVORY_MAX_WATCHPOINTS];
    uint32_t           num_watchpoints;
    bool               watch_hit;
    uint32_t           watch_hit_idx;
    uint32_t           watch_hit_pma;
    uint32_t           watch_hit_vma;
    IvoryWord          watch_hit_old;
    IvoryWord          watch_hit_new;
    IvoryDcache       *dcache;
    IvoryMemBanks     *banks;
    uint64_t           code_map_epoch; /* Bumped only when code-facing mappings/oldspace change */
    uint64_t           _reserved[935];
};

_Static_assert(sizeof(IvoryMem) == 32768U && (sizeof(IvoryMem) % 4096U) == 0U,
               "IvoryMem must be page-aligned multiple of 4096 bytes");

static inline void ivory_mem_compute_bank_split(
    uint32_t requested_words,
    uint32_t out_bank_words[IVORY_MERLIN_NUM_MEM_BANKS]) {
    out_bank_words[0] = 0U;
    out_bank_words[1] = 0U;
    out_bank_words[2] = 0U;
    out_bank_words[3] = 0U;

    if (requested_words == 0U) {
        requested_words = IVORY_EMU_DEFAULT_RAM_WORDS;
    }
    if (requested_words <= IVORY_MERLIN_MAX_MAIN_RAM_WORDS) {
        out_bank_words[0] = requested_words;
        return;
    }

    out_bank_words[0] = IVORY_MERLIN_MAX_MAIN_RAM_WORDS;
    uint32_t rem = requested_words - IVORY_MERLIN_MAX_MAIN_RAM_WORDS;
    const uint32_t max_exp_total = 3U * IVORY_MERLIN_MAX_EXP_BANK_WORDS;
    if (rem > max_exp_total) {
        rem = max_exp_total;
    }

    const uint32_t step = IVORY_MERLIN_EXP_BANK_STEP_WORDS; /* 4 MW */
    uint32_t full_steps = rem / step;
    uint32_t tail = rem % step;
    uint32_t base_steps = full_steps / 3U;
    uint32_t extra_steps = full_steps % 3U;

    for (uint32_t s = 0U; s < 3U; s++) {
        uint32_t steps_s = base_steps + ((s < extra_steps) ? 1U : 0U);
        uint32_t words_s = steps_s * step;
        if (words_s > IVORY_MERLIN_MAX_EXP_BANK_WORDS) {
            words_s = IVORY_MERLIN_MAX_EXP_BANK_WORDS;
        }
        out_bank_words[1U + s] = words_s;
    }

    if (tail > 0U) {
        for (uint32_t i = 0U; i < 3U && tail > 0U; i++) {
            uint32_t slot = 1U + ((extra_steps + i) % 3U);
            uint32_t room = IVORY_MERLIN_MAX_EXP_BANK_WORDS - out_bank_words[slot];
            uint32_t add = (tail < room) ? tail : room;
            out_bank_words[slot] += add;
            tail -= add;
        }
    }
}

static inline uint64_t ivory_mem_total_words(const IvoryMem *mem) {
    if (mem == NULL) {
        return 0U;
    }
    if (mem->banks != NULL) {
        return mem->banks->total_words;
    }
    return (uint64_t)mem->ram_words;
}

static inline bool ivory_mem_bank_info(const IvoryMem *mem, uint32_t bank_idx,
                                       uint32_t *out_base_pma, uint32_t *out_words) {
    if (out_base_pma != NULL) {
        *out_base_pma = 0U;
    }
    if (out_words != NULL) {
        *out_words = 0U;
    }
    if (mem == NULL || bank_idx >= IVORY_MERLIN_NUM_MEM_BANKS) {
        return false;
    }
    if (mem->banks != NULL) {
        const IvoryMemBank *b = &mem->banks->bank[bank_idx];
        if (out_base_pma != NULL) {
            *out_base_pma = b->base_pma;
        }
        if (out_words != NULL) {
            *out_words = b->word_count;
        }
        return b->word_count > 0U;
    }
    if (bank_idx == 0U && mem->ram_words > 0U) {
        if (out_words != NULL) {
            *out_words = mem->ram_words;
        }
        return true;
    }
    return false;
}

static inline bool ivory_mem_is_ram_pma(const IvoryMem *mem, uint32_t pma) {
    if (mem == NULL) {
        return false;
    }
    if (mem->ram != NULL && pma < mem->ram_words) {
        return true;
    }
    if (mem->banks != NULL &&
        pma >= MERLIN_MEM_BOARD0_BASE_PMA &&
        pma <= MERLIN_MEM_EXP_END_PMA) {
        uint32_t idx = pma >> 28;
        const IvoryMemBank *b = &mem->banks->bank[idx];
        uint32_t off = pma & UINT32_C(0x0FFFFFFF);
        return (b->words != NULL && off < b->word_count);
    }
    return false;
}

static inline IvoryWord *ivory_mem_resolve_pma_page(const IvoryMem *mem, uint32_t ppn) {
    if (mem == NULL) {
        return NULL;
    }
    uint32_t page_base_pma = ppn << IVORY_PAGE_OFFSET_BITS;
    if (mem->ram != NULL &&
        page_base_pma < mem->ram_words &&
        (mem->ram_words - page_base_pma) >= IVORY_SNAP_PAGE_WORDS) {
        return &mem->ram[(size_t)page_base_pma];
    }
    if (mem->banks != NULL &&
        page_base_pma >= MERLIN_MEM_BOARD0_BASE_PMA &&
        page_base_pma <= MERLIN_MEM_EXP_END_PMA) {
        uint32_t idx = page_base_pma >> 28;
        const IvoryMemBank *b = &mem->banks->bank[idx];
        uint32_t off = page_base_pma & UINT32_C(0x0FFFFFFF);
        if (b->words != NULL &&
            off < b->word_count &&
            (b->word_count - off) >= IVORY_SNAP_PAGE_WORDS) {
            return &b->words[(size_t)off];
        }
    }
    return NULL;
}

static inline uint32_t merlin_compute_eco_from_flags(uint16_t id_flags) {
    uint32_t eco = MERLIN_ECO_DEFAULT;
    if ((id_flags & MERLIN_ID_FLAG_EXP_MEM0) != 0U) {
        eco = (eco & ~(UINT32_C(0xF) << MERLIN_ECO_MEM0_SHIFT)) |
              (MERLIN_ECO_NIBBLE_PRESENT << MERLIN_ECO_MEM0_SHIFT);
    }
    if ((id_flags & MERLIN_ID_FLAG_EXP_MEM1) != 0U) {
        eco = (eco & ~(UINT32_C(0xF) << MERLIN_ECO_MEM1_SHIFT)) |
              (MERLIN_ECO_NIBBLE_PRESENT << MERLIN_ECO_MEM1_SHIFT);
    }
    if ((id_flags & MERLIN_ID_FLAG_EXP_MEM2) != 0U) {
        eco = (eco & ~(UINT32_C(0xF) << MERLIN_ECO_MEM2_SHIFT)) |
              (MERLIN_ECO_NIBBLE_PRESENT << MERLIN_ECO_MEM2_SHIFT);
    }
    if ((id_flags & MERLIN_ID_FLAG_IO1) != 0U) {
        eco = (eco & ~(UINT32_C(0xF) << MERLIN_ECO_IO1_SHIFT)) |
              (MERLIN_ECO_IO_NIBBLE_PRESENT << MERLIN_ECO_IO1_SHIFT);
    }
    return eco;
}

static inline void merlin_sync_eco_from_mem(MerlinBoard *board, const IvoryMem *mem) {
    if (board == NULL) {
        return;
    }
    uint16_t exp_mask = (uint16_t)(MERLIN_ID_FLAG_EXP_MEM0 |
                                   MERLIN_ID_FLAG_EXP_MEM1 |
                                   MERLIN_ID_FLAG_EXP_MEM2);
    board->main_id_flags = (uint16_t)(board->main_id_flags & (uint16_t)~exp_mask);
    if (mem != NULL && mem->banks != NULL) {
        if (mem->banks->bank[1].word_count > 0U) {
            board->main_id_flags |= MERLIN_ID_FLAG_EXP_MEM0;
        }
        if (mem->banks->bank[2].word_count > 0U) {
            board->main_id_flags |= MERLIN_ID_FLAG_EXP_MEM1;
        }
        if (mem->banks->bank[3].word_count > 0U) {
            board->main_id_flags |= MERLIN_ID_FLAG_EXP_MEM2;
        }
    }
    if ((board->main_id_flags & MERLIN_ID_FLAG_CUSTOM_ECO) == 0U) {
        board->vme_timeout = merlin_compute_eco_from_flags(board->main_id_flags);
    }
}

static inline void ivory_mem_note_ram_write_pma(IvoryMem *mem, uint32_t pma) {
    uint32_t ppn = pma >> IVORY_PAGE_OFFSET_BITS;
    if (pma < mem->ram_words) {
        if (mem->ram_dirty_bitmap != NULL) {
            uint32_t word_idx = ppn >> 6;
            if (word_idx < mem->ram_dirty_words) {
                mem->ram_dirty_bitmap[word_idx] |= (UINT64_C(1) << (ppn & 63U));
            }
        }
    } else if (mem->banks != NULL &&
               pma >= MERLIN_MEM_BOARD0_BASE_PMA &&
               pma <= MERLIN_MEM_EXP_END_PMA) {
        uint32_t idx = pma >> 28;
        const IvoryMemBank *b = &mem->banks->bank[idx];
        uint32_t off = pma & UINT32_C(0x0FFFFFFF);
        if (off < b->word_count && b->dirty_bitmap != NULL) {
            uint32_t page = off >> IVORY_PAGE_OFFSET_BITS;
            uint32_t word_idx = page >> 6;
            if (word_idx < b->dirty_bm_words) {
                b->dirty_bitmap[word_idx] |= (UINT64_C(1) << (page & 63U));
            }
        }
    }
    if (mem->dcache != NULL) {
        ivory_dcache_invalidate_ppn(mem->dcache, ppn);
    }
}

IvoryStatus      ivory_mem_init(IvoryMem *mem, uint32_t ram_words, MerlinBoard *board);
void             ivory_mem_destroy(IvoryMem *mem);
void             ivory_mem_reset(IvoryMem *mem);
void             ivory_boot_comm_init_xl1200(IvoryMem *mem);
IvoryStatus      ivory_mem_raw_read_pma(IvoryMem *mem, uint32_t pma, IvoryWord *out);
IvoryStatus      ivory_mem_raw_write_pma(IvoryMem *mem, uint32_t pma, IvoryWord val);
IvoryStatus      ivory_mem_cycle_read(IvoryCpu *cpu, uint32_t vma, IvoryDataType addr_dtp,
                                      IvoryMemCycle cycle, IvoryWord *out,
                                      uint32_t *resolved_vma);
IvoryStatus      ivory_mem_cycle_write(IvoryCpu *cpu, uint32_t vma, IvoryDataType addr_dtp,
                                       IvoryMemCycle cycle, IvoryWord val,
                                       uint32_t *resolved_vma);
IvoryStatus      ivory_fast_data_read(IvoryCpu *cpu, uint32_t vma, IvoryDataType addr_dtp,
                                      IvoryWord *out);
void             ivory_mem_invalidate_map_cache(IvoryMem *mem);
void             ivory_mem_invalidate_map_entry(IvoryMem *mem, uint32_t vma);
void             ivory_mem_load_map_entry(IvoryMem *mem, uint32_t vma, uint32_t pht1_raw,
                                          bool only_if_matching);
const IvoryWord *ivory_mem_resolve_icache_page(IvoryCpu *cpu, uint32_t vma,
                                               uint64_t *out_epoch,
                                               uint32_t *out_ppn_tag);
bool             ivory_mem_peek_pma(const IvoryMem *mem, uint32_t pma, IvoryWord *out);
bool        ivory_mem_peek_vma(const IvoryCpu *cpu, uint32_t vma, IvoryWord *out,
                               uint32_t *out_pma);
void        ivory_mem_mark_ram_dirty(IvoryMem *mem, uint32_t pma_start, uint32_t word_count);
void        ivory_mem_clear_dirty_bitmaps(IvoryMem *mem);
bool        ivory_mem_watch_add(IvoryMem *mem, bool is_vma, uint32_t addr, uint32_t *out_idx);
bool        ivory_mem_watch_clear(IvoryMem *mem, int idx);
void        ivory_mem_watch_clear_hit(IvoryMem *mem);

/* ========================================================================== *
 * 9. IVORY CPU STATE & ISA DISPATCH (cpu.c, isa_*.c, fpa_w3x64.c)            *
 * ========================================================================== */

typedef struct IvoryFpaState {
    uint32_t r0_hi;
    uint32_t r0_lo;
    uint32_t r1_hi;
    uint32_t r1_lo;
    uint32_t r2_hi;
    uint32_t r2_lo;
    uint32_t res_hi;
    uint32_t res_lo;
    uint8_t  status_regs[12];
    uint8_t  last_fpex;
    uint8_t  last_cond;
    uint16_t last_op;
} IvoryFpaState; /* 48 bytes = 6 uint64_t slots */

struct IvoryCpu {
    /* Program counters & control flow */
    IvoryWord               pc;
    IvoryWord               d_pc;
    IvoryWord               continuation;

    /* Control stack pointers & effective address */
    IvoryWord               fp;
    IvoryWord               lp;
    IvoryWord               sp;
    IvoryWord               macro_sp;
    IvoryWord               ea;

    /* Block Address Registers BAR0..BAR3 */
    IvoryWord               bar[4];

    /* Processor status & ALU control */
    IvoryControlRegister    cr;
    IvoryAluControlRegister alu_ctrl;

    /* GC & revision / configuration registers */
    uint32_t                ephemeral_oldspace;
    uint32_t                zone_oldspace;
    uint32_t                chip_revision;
    uint32_t                fp_coprocessor_present;
    uint32_t                preempt_reg;
    uint32_t                icache_ctrl;
    uint32_t                prefetcher_ctrl;
    uint32_t                map_cache_ctrl;
    uint32_t                memory_ctrl;
    uint32_t                ecc_log;
    uint32_t                ecc_log_addr;
    uint32_t                address_mask;
    uint32_t                microsecond_clock;
    uint32_t                extension_reg;
    uint32_t                data_pins;

    /* Pipeline / datapath latch registers */
    IvoryWord               memory_data;
    IvoryWord               current_instruction;
    IvoryWord               immediate_reg;
    uint32_t                loop_counter;
    uint32_t                ucode_rom_addr;
    uint8_t                 ucode_rom_word_idx;

    /* Scratchpad registers (#o1000..#o1077) */
    IvoryWord               scratchpad[64];

    /* On-chip 128-word control stack cache */
    IvoryWord               stack_cache[IVORY_EMU_STACK_CACHE_SIZE];
    uint32_t                stack_cache_lower_bound;
    uint32_t                stack_cache_overflow_limit;

    /* Execution metrics & diagnostics */
    uint64_t                cycle_count;
    uint64_t                instr_count;
    bool                    halted;
    bool                    trace_enabled;
    IvoryStatus             last_status;
    IvoryTrapVector         last_trap;
    uint32_t                last_fault_vma;
    char                    error_msg[256];

    IvoryMem               *mem;
    int                     trap_depth;
    bool                    external_clock;
    uint8_t                 _clk_pad[7];
    IvoryFpaState           fpa;
    uint64_t                _reserved[248];
};

_Static_assert(sizeof(IvoryCpu) == 4096U && (sizeof(IvoryCpu) % 4096U) == 0U,
               "IvoryCpu must be page-aligned multiple of 4096 bytes");

/* Weitek W3x64 Floating-Point Accelerator (fpa_w3x64.c) */
void      ivory_fpa_reset(IvoryFpaState *fpa);
IvoryWord ivory_fpa_read(IvoryCpu *cpu, uint32_t reg);
void      ivory_fpa_write(IvoryCpu *cpu, uint32_t reg, IvoryWord val);
bool      ivory_fpa_exec_single_op(IvoryCpu *cpu, uint32_t fpa_opcode,
                                   IvoryWord a, IvoryWord b, IvoryWord *out);

/* Core CPU lifecycle & execution (cpu.c) */
void        ivory_cpu_init(IvoryCpu *cpu, IvoryMem *mem);
void        ivory_cpu_reset(IvoryCpu *cpu, uint32_t entry_vma);
IvoryStatus ivory_cpu_assert_reset_pin(IvoryCpu *cpu);
IvoryStatus ivory_cpu_assert_init(IvoryCpu *cpu);
IvoryStatus ivory_cpu_step(IvoryCpu *cpu);
IvoryStatus ivory_cpu_run(IvoryCpu *cpu, uint64_t max_steps, uint32_t break_vma, bool has_break);
IvoryStatus ivory_cpu_take_trap(IvoryCpu *cpu, IvoryTrapVector trap,
                                uint32_t fault_vma, uint32_t microstate, bool post_trap);
IvoryStatus ivory_cpu_take_trap_args(IvoryCpu *cpu, IvoryTrapVector trap,
                                     uint32_t fault_vma, uint32_t microstate, bool post_trap,
                                     const IvoryWord *extra_args, uint32_t num_extra_args);

/* Stack & operand helpers (cpu.c / isa_stack.c) */
IvoryStatus ivory_cpu_push(IvoryCpu *cpu, IvoryWord val);
IvoryStatus ivory_cpu_pop(IvoryCpu *cpu, IvoryWord *out);
IvoryWord   ivory_cpu_tos(const IvoryCpu *cpu);
IvoryStatus ivory_cpu_read_stack(IvoryCpu *cpu, uint32_t vma, IvoryWord *out);
IvoryStatus ivory_cpu_write_stack(IvoryCpu *cpu, uint32_t vma, IvoryWord val);
IvoryStatus ivory_cpu_resolve_operand(IvoryCpu *cpu, IvoryHalfwordInstr instr,
                                      bool signed_imm, bool float_imm, IvoryWord *out);
IvoryStatus ivory_cpu_resolve_address(IvoryCpu *cpu, IvoryHalfwordInstr instr, uint32_t *out_vma);
IvoryStatus ivory_cpu_read_internal_reg(IvoryCpu *cpu, uint16_t reg_no, IvoryWord *out);
IvoryStatus ivory_cpu_write_internal_reg(IvoryCpu *cpu, uint16_t reg_no, IvoryWord val);
void        ivory_cpu_advance_pc_sequential(IvoryCpu *cpu, IvoryCdrCode seq_code, bool is_fullword);
void        ivory_cpu_dump_state(const IvoryCpu *cpu, FILE *out);

/* Modular ISA execution units (isa_stack.c, isa_arith.c, isa_lisp.c, isa_call.c, isa_sys.c) */
IvoryStatus ivory_isa_exec_stack(IvoryCpu *cpu, IvoryHalfwordInstr instr);
IvoryStatus ivory_isa_exec_arith(IvoryCpu *cpu, IvoryHalfwordInstr instr);
IvoryStatus ivory_isa_exec_lisp(IvoryCpu *cpu, IvoryHalfwordInstr instr);
IvoryStatus ivory_isa_exec_call(IvoryCpu *cpu, IvoryHalfwordInstr instr);
IvoryStatus ivory_isa_exec_fullword_call(IvoryCpu *cpu, IvoryWord call_word);
IvoryStatus ivory_isa_exec_sys(IvoryCpu *cpu, IvoryHalfwordInstr instr);

/* Internal core ALU engine (defined in isa_arith.c, shared with isa_sys.c) */
typedef struct IvoryAluResult {
    uint32_t res;
    uint32_t new_extension_reg;
    bool     signed_overflow;
    bool     carry_out;
    bool     op2_invert;
    bool     is_adder;
    bool     update_extension_reg;
} IvoryAluResult;

void ivory_alu_eval_op(const IvoryCpu *cpu, IvoryWord op1, IvoryWord op2,
                       IvoryAluResult *out);
bool ivory_alu_eval_condition(const IvoryCpu *cpu, IvoryWord op1, IvoryWord op2,
                              const IvoryAluResult *ar);
void ivory_alu_commit_side_effects(IvoryCpu *cpu, const IvoryAluResult *ar);

/* ========================================================================== *
 * 10. LIVE DEBUG & PUPPET CONTROL SERVER (debug_ctl.c)                       *
 * ========================================================================== */

#define DEBUG_CTL_MAX_CLIENTS     8U
#define DEBUG_CTL_MAX_BREAKPOINTS 8U
#define DEBUG_CTL_PATH_CAP        256U

typedef struct DebugCtlSink {
    bool (*write)(void *ctx, const char *buf, size_t len);
    void  *ctx;
} DebugCtlSink;

typedef struct DebugCtlClient {
    EmuEndpoint ep;
    char        rx_buf[4096];
    size_t      rx_len;
} DebugCtlClient;

typedef struct DebugCtlServer {
    EmuLocalServer        local_listener;
    EmuTcpListener        tcp_listener;
    char                  sock_path[DEBUG_CTL_PATH_CAP];
    char                  tcp_listen_spec[DEBUG_CTL_PATH_CAP];
    bool                  active;
    bool                  paused;
    bool                  quit_requested;
    uint64_t              step_budget;
    uint32_t              breakpoints[DEBUG_CTL_MAX_BREAKPOINTS];
    size_t                num_breakpoints;
    bool                  break_hit;
    uint32_t              break_hit_vma;
    DebugCtlClient        clients[DEBUG_CTL_MAX_CLIENTS];
    IvoryCoreLoader      *core;
    IvoryCheckpointStore *ckpts;
    bool                  realtime_clock;
    uint64_t              rt_last_ns;
    uint64_t              rt_rem_ns;
    uint64_t              rt_pending_us;
    bool                  mouse_capture_mode;
    bool                  overscan_trim;
    bool                  idle_yield_enabled;
    bool                  state_mlocked;
    uint64_t              idle_yield_count;
    uint64_t              idle_yield_us;
    const char           *boot_rom_path;
    const char           *boot_rom_hi_path; /* optional 115989 high chip */
    const char           *boot_kernel_path;
    bool                  powered_off;      /* GUI: no firmware loaded until Power On */
    uint32_t              boot_entry_vma;
    Xl1200VideoRec        video_rec;
    void                 *serial_host; /* Xl1200SerialHost * (shell-owned) */
    void                 *audio_host;  /* Xl1200Audio * (shell-owned) */
    void                 *pv_rpc_host; /* PvRpcHost * (shell-owned) */
    char                  scsi_base_paths[WD33C93_MAX_TARGETS][512];
    char                  scsi_overlay_paths[WD33C93_MAX_TARGETS][512];
} DebugCtlServer;

void        debug_ctl_init(DebugCtlServer *srv);
void        debug_ctl_set_realtime_clock(DebugCtlServer *srv, IvoryCpu *cpu, bool enabled);
void        debug_ctl_clock_reset_anchor(DebugCtlServer *srv);
void        debug_ctl_pump_realtime_clock(DebugCtlServer *srv, IvoryCpu *cpu,
                                          MerlinBoard *board, const IvoryCoreApi *api);
IvoryStatus debug_ctl_open(DebugCtlServer *srv, const char *sock_path);
IvoryStatus debug_ctl_open_tcp(DebugCtlServer *srv, const char *addr_port,
                               char *err_buf, size_t err_cap);
uint16_t    debug_ctl_tcp_port(const DebugCtlServer *srv);
void        debug_ctl_close(DebugCtlServer *srv);
bool        debug_ctl_has_breakpoint(const DebugCtlServer *srv, uint32_t vma);
bool        debug_ctl_exec(DebugCtlServer *srv, const DebugCtlSink *sink, const char *line,
                           IvoryCpu *cpu, MerlinBoard *board, IvoryMem *mem,
                           bool sdl_opened, bool batch_mode);
IvoryStatus debug_ctl_run_budget(IvoryCpu *cpu, MerlinBoard *board, IvoryMem *mem,
                                 DebugCtlServer *dbg, uint64_t steps,
                                 uint32_t break_vma, bool has_break,
                                 bool sdl_opened, uint64_t *out_executed);
bool        debug_ctl_poll(DebugCtlServer *srv, IvoryCpu *cpu,
                           MerlinBoard *board, IvoryMem *mem,
                           bool sdl_opened);
IvoryStatus debug_ctl_power_reset(DebugCtlServer *srv, IvoryCpu *cpu,
                                  MerlinBoard *board, bool unpause,
                                  char *err_buf, size_t err_cap);
IvoryStatus scsi_overlay_commit_to_base(DebugCtlServer *srv, MerlinBoard *board,
                                        uint8_t target_id, char *err_buf, size_t err_cap);
IvoryStatus scsi_overlay_reset(DebugCtlServer *srv, MerlinBoard *board,
                               uint8_t target_id, char *err_buf, size_t err_cap);

/* Shared status/VRAM/dump helpers used by both main.c and debug_ctl.c */
const char *debug_ctl_status_name(IvoryStatus st);
void        debug_ctl_compute_vram_metrics(const MerlinBoard *board, const IvoryMem *mem,
                                           size_t *out_nonzero, size_t *out_nonbg,
                                           uint64_t *out_hash);
IvoryStatus debug_ctl_dump_vram_pbm(const char *path, const MerlinBoard *board,
                                    const IvoryMem *mem, bool verbose);
IvoryStatus debug_ctl_dump_panel_ppm(const char *path, Xl1200Console *con,
                                     const IvoryMem *mem, bool verbose);

#ifdef __cplusplus
}
#endif

#endif /* IVORY_EMU_H */
