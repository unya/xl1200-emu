/*
 * ivory_emu.h — Clean-room C11 Shared Interface Header for XL1200 Emulator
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
#define XL1200_CONSOLE_HEIGHT         896U
#define XL1200_CONSOLE_WORDS_PER_LINE 64U /* 2048-px hardware stride (36 visible words) */
#define XL1200_STATUS_BAR_HEIGHT      28U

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
typedef struct IvoryCpu      IvoryCpu;
typedef struct MerlinBoard   MerlinBoard;
typedef struct Xl1200Console Xl1200Console;
typedef struct Wd33c93Scsi   Wd33c93Scsi;
typedef struct Mk48t02Nvram  Mk48t02Nvram;
typedef struct IfepImage     IfepImage;

/* ========================================================================== *
 * 3. IFEP PROM LOADER STRUCTURES & API (loader.c)                            *
 * ========================================================================== */

#define IFEP_MAGIC_LEN    10U
#define IFEP_HEADER_WORDS 5U
#define IFEP_HEADER_BYTES 30U
#define IFEP_MAX_SECTIONS 64U
#define IFEP_SENTINEL     UINT32_C(0xFFFFFFFF)

typedef struct IfepSection {
    uint32_t   vma_base;
    uint32_t   word_count;
    uint32_t   checksum;
    IvoryWord *words;
} IfepSection;

struct IfepImage {
    char        magic[IFEP_MAGIC_LEN + 1U];
    uint32_t    header_words[IFEP_HEADER_WORDS];
    IfepSection sections[IFEP_MAX_SECTIONS];
    size_t      num_sections;
    size_t      total_words;
    uint32_t    entry_vma;
    bool        checksums_verified;
};

IvoryStatus      ifep_load_file(const char *path, IfepImage *out);
IvoryStatus      ifep_load_buffer(const uint8_t *buf, size_t len, IfepImage *out);
void             ifep_free(IfepImage *img);
IvoryStatus      ifep_install(const IfepImage *img, IvoryMem *mem);
const IvoryWord *ifep_lookup_vma(const IfepImage *img, uint32_t vma);

/* ========================================================================== *
 * 4. MOSTEK MK48T02 NVRAM & TOD CLOCK (nvram_mk48t02.c)                      *
 * ========================================================================== */

#define MK48T02_SIZE_BYTES 2048U
#define MK48T02_TOD_OFFSET 0x7F8U

struct Mk48t02Nvram {
    uint8_t ram[MK48T02_SIZE_BYTES];
    uint8_t read_latch[8];
    uint8_t write_latch[8];
    bool    read_frozen;
    bool    write_latched;
    int64_t time_offset_sec;
};

void        nvram_mk48t02_init(Mk48t02Nvram *nvram, const uint8_t mac_addr[6]);
IvoryStatus nvram_mk48t02_load_file(Mk48t02Nvram *nvram, const char *path);
IvoryStatus nvram_mk48t02_save_file(const Mk48t02Nvram *nvram, const char *path);
uint32_t    nvram_mk48t02_read(Mk48t02Nvram *nvram, uint32_t offset);
void        nvram_mk48t02_write(Mk48t02Nvram *nvram, uint32_t offset, uint32_t value);

/* ========================================================================== *
 * 5. WD33C93A SCSI CONTROLLER (scsi_wd33c93.c)                               *
 * ========================================================================== */

#define WD33C93_MAX_TARGETS 8U
#define WD33C93_FIFO_SIZE   262144U

typedef struct ScsiOverlayEntry {
    uint64_t lba;
    uint8_t *data;  /* block_size bytes */
    uint8_t  state; /* 0=empty, 1=occupied, 2=tombstone */
} ScsiOverlayEntry;

typedef struct ScsiDiskTarget {
    FILE             *fp;
    uint64_t          size_bytes;
    uint32_t          block_size;
    bool              attached;
    bool              read_only;
    bool              is_cdrom;
    ScsiOverlayEntry *overlay_table;
    uint32_t          overlay_cap;
    uint32_t          overlay_count;
    FILE             *overlay_fp;
    bool              overlay_enabled;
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
IvoryStatus scsi_wd33c93_attach_disk(Wd33c93Scsi *scsi, uint8_t target_id,
                                     const char *image_path, bool read_only);
IvoryStatus scsi_wd33c93_attach_cdrom(Wd33c93Scsi *scsi, uint8_t target_id,
                                      const char *image_path);
/*
 * Attach a read-only base disk image with a sparse copy-on-write block overlay.
 * Writes never mutate base_path. If overlay_path != NULL, modified blocks are
 * loaded from and persisted to overlay_path; if overlay_path == NULL, writes
 * live in RAM only for the duration of the session.
 */
IvoryStatus scsi_wd33c93_attach_disk_overlay(Wd33c93Scsi *scsi, uint8_t target_id,
                                             const char *base_path, const char *overlay_path);
void        scsi_wd33c93_detach_all(Wd33c93Scsi *scsi);
uint32_t    scsi_wd33c93_read_port(Wd33c93Scsi *scsi, uint32_t pma);
void        scsi_wd33c93_write_port(Wd33c93Scsi *scsi, uint32_t pma, uint32_t value);
void        scsi_wd33c93_service_dma(Wd33c93Scsi *scsi, IvoryWord *io_sram, uint32_t io_sram_words);

/* ========================================================================== *
 * 6. XL1200 CONSOLE HARDWARE & SDL3 FRONTEND (console_hw.c, sdl_console.c)   *
 * ========================================================================== */

#define XL1200_KBD_QUEUE_CAP 256U
#define XL1200_RX_FIFO_CAP   512U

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

    int32_t  mouse_dx;
    int32_t  mouse_dy;
    uint8_t  mouse_buttons;

    bool     speaker_bit;
    bool     irq_pending;
    bool     headless;
    bool     quit_requested;
    bool     status_bar_enabled;
    bool     cpu_halted;
    bool     cpu_paused;
    uint64_t last_scsi_activity;
    uint8_t  scsi_led_hold;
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

IvoryStatus sdl_console_open(Xl1200Console *con, const char *title);
void        sdl_console_close(Xl1200Console *con);
void        sdl_console_present(Xl1200Console *con, const IvoryMem *mem);
void        sdl_console_compose_frame(Xl1200Console *con, const IvoryMem *mem,
                                      uint32_t *dst_argb, uint32_t width,
                                      uint32_t total_height);
void        sdl_console_poll_events(Xl1200Console *con);

/* ========================================================================== *
 * 7. MERLIN-II MOTHERBOARD & MMIO DISPATCH (merlin.c)                        *
 * ========================================================================== */

struct MerlinBoard {
    MerlinProcessorConfigReg  proc_config;
    MerlinProcessorControlReg proc_control;
    uint32_t                  mem_control;

    uint32_t                  leds;
    uint32_t                  timers[16];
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
};

void        merlin_init(MerlinBoard *board, bool headless);
void        merlin_reset(MerlinBoard *board);
void        merlin_tick(MerlinBoard *board, IvoryCpu *cpu, uint64_t delta_us);
bool        merlin_irq_asserted(const MerlinBoard *board);
bool        merlin_high_prio_irq_asserted(const MerlinBoard *board);
bool        merlin_low_prio_irq_asserted(const MerlinBoard *board);
IvoryStatus merlin_io_read(MerlinBoard *board, uint32_t pma, IvoryWord *out);
IvoryStatus merlin_io_write(MerlinBoard *board, uint32_t pma, IvoryWord val);

/* ========================================================================== *
 * 8. MEMORY SUBSYSTEM, PHT & MAP CACHE (mem.c)                               *
 * ========================================================================== */

typedef struct IvoryMapCacheEntry {
    uint32_t vpn;
    uint32_t ppn;
    uint8_t  ephemeral_ref; /* 4 bits (<3:0> of PHT1) */
    bool     cache_inhibit; /* <5> of PHT1 */
    bool     modified;      /* <7> of PHT1 */
    bool     write_protect; /* <6> of PHT1 */
    bool     transport_trap;/* <4> of PHT1 */
    bool     valid;
} IvoryMapCacheEntry;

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
};

IvoryStatus ivory_mem_init(IvoryMem *mem, uint32_t ram_words, MerlinBoard *board);
void        ivory_mem_destroy(IvoryMem *mem);
void        ivory_mem_reset(IvoryMem *mem);
void        ivory_boot_comm_init_xl1200(IvoryMem *mem);
IvoryStatus ivory_mem_raw_read_pma(IvoryMem *mem, uint32_t pma, IvoryWord *out);
IvoryStatus ivory_mem_raw_write_pma(IvoryMem *mem, uint32_t pma, IvoryWord val);
IvoryStatus ivory_mem_cycle_read(IvoryCpu *cpu, uint32_t vma, IvoryDataType addr_dtp,
                                 IvoryMemCycle cycle, IvoryWord *out,
                                 uint32_t *resolved_vma);
IvoryStatus ivory_mem_cycle_write(IvoryCpu *cpu, uint32_t vma, IvoryDataType addr_dtp,
                                  IvoryMemCycle cycle, IvoryWord val,
                                  uint32_t *resolved_vma);
void        ivory_mem_invalidate_map_cache(IvoryMem *mem);
void        ivory_mem_invalidate_map_entry(IvoryMem *mem, uint32_t vma);
void        ivory_mem_load_map_entry(IvoryMem *mem, uint32_t vma, uint32_t pht1_raw,
                                     bool only_if_matching);
bool        ivory_mem_peek_pma(const IvoryMem *mem, uint32_t pma, IvoryWord *out);
bool        ivory_mem_peek_vma(const IvoryCpu *cpu, uint32_t vma, IvoryWord *out,
                               uint32_t *out_pma);

/* ========================================================================== *
 * 9. IVORY CPU STATE & ISA DISPATCH (cpu.c, isa_*.c)                         *
 * ========================================================================== */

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
};

/* Core CPU lifecycle & execution (cpu.c) */
void        ivory_cpu_init(IvoryCpu *cpu, IvoryMem *mem);
void        ivory_cpu_reset(IvoryCpu *cpu, uint32_t entry_vma);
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

/* ========================================================================== *
 * 10. LIVE DEBUG & PUPPET CONTROL SERVER (debug_ctl.c)                       *
 * ========================================================================== */

#define DEBUG_CTL_MAX_CLIENTS     4U
#define DEBUG_CTL_MAX_BREAKPOINTS 8U
#define DEBUG_CTL_PATH_CAP        256U

typedef struct DebugCtlClient {
    int    fd;
    char   rx_buf[4096];
    size_t rx_len;
} DebugCtlClient;

typedef struct DebugCtlServer {
    int            listen_fd;
    char           sock_path[DEBUG_CTL_PATH_CAP];
    bool           active;
    bool           paused;
    bool           quit_requested;
    uint64_t       step_budget;
    uint32_t       breakpoints[DEBUG_CTL_MAX_BREAKPOINTS];
    size_t         num_breakpoints;
    bool           break_hit;
    uint32_t       break_hit_vma;
    DebugCtlClient clients[DEBUG_CTL_MAX_CLIENTS];
} DebugCtlServer;

void        debug_ctl_init(DebugCtlServer *srv);
IvoryStatus debug_ctl_open(DebugCtlServer *srv, const char *sock_path);
void        debug_ctl_close(DebugCtlServer *srv);
bool        debug_ctl_has_breakpoint(const DebugCtlServer *srv, uint32_t vma);
IvoryStatus debug_ctl_run_budget(IvoryCpu *cpu, MerlinBoard *board, const IvoryMem *mem,
                                 DebugCtlServer *dbg, uint64_t steps,
                                 uint32_t break_vma, bool has_break,
                                 bool sdl_opened, uint64_t *out_executed);
bool        debug_ctl_poll(DebugCtlServer *srv, IvoryCpu *cpu,
                           MerlinBoard *board, const IvoryMem *mem,
                           bool sdl_opened);
int         debug_ctl_wait_fds(const DebugCtlServer *srv, int timeout_ms);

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
