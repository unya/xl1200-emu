/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_fep_tools.h — Embedded FEPFS & SIMH .tap Image Toolkit API
 *
 * From-scratch C11 interface exposing fep_convert.c operations to the emulator
 * host shell (microui workbench, s7 Scheme scripting, debug_ctl) without
 * requiring subprocess execution.
 */

#ifndef IVORY_FEP_TOOLS_H
#define IVORY_FEP_TOOLS_H

#include "ivory_emu.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum FepImageFormat {
    FEP_IMG_UNKNOWN        = 0,
    FEP_IMG_XL1200_FEPFS   = 1, /* 'LABL' little-endian 1280B/block */
    FEP_IMG_MACIVORY_FEPFS = 2, /* 'LBAL' big-endian (+ optional 0x400 prefix) */
    FEP_IMG_SIMH_TAP       = 3, /* SIMH .tap sequential tape */
    FEP_IMG_BLANK_1280B    = 4, /* Unformatted 1280B-aligned raw disk */
    FEP_IMG_MACIVORY_APM   = 5, /* Apple Partition Map disk with HFS/raw MacIvory FEP volume(s) */
    FEP_IMG_MACIVORY_HFS   = 6, /* Standalone Classic HFS volume with hidden/visible MacIvory FEP file(s) */
    FEP_IMG_MISTER_VHD     = 7  /* MiSTer FPGA .vhd: XL1200 'LABL' LE with 1536B (1280B+256B) stride */
} FepImageFormat;

typedef struct MacIvoryVolumeInfo {
    uint32_t part_index;        /* 1-based APM partition index (0 for standalone HFS) */
    char     part_name[36];     /* APM partition name */
    char     part_type[36];     /* APM partition type (e.g. "Apple_HFS") */
    char     hfs_vol_name[32];  /* HFS volume name (e.g. "FEP0"), empty for raw partition */
    char     file_name[36];     /* HFS file name (e.g. "MacIvory FEP0"), empty for raw partition */
    char     finder_type[5];    /* 4-char HFS Finder type (e.g. "IVRY") */
    char     finder_creator[5]; /* 4-char HFS Finder creator (e.g. "IVRY") */
    bool     is_hidden;         /* HFS fInvisible (0x4000) or non-automount hidden partition */
    bool     is_big_endian;     /* true = MacIvory BE 'LBAL', false = already LE 'LABL' */
    uint32_t extent_count;      /* Number of physical extents backing this volume */
    uint64_t logical_bytes;     /* Logical byte length of HFS data fork or raw partition */
    uint64_t total_pages;       /* Total 1280B FEPFS pages from LABL geometry */
    uint32_t cylinders;
    uint32_t heads;
    uint32_t pages_per_track;
    uint32_t root_dir_dpn;
    uint32_t fep_dpn;
} MacIvoryVolumeInfo;

typedef struct FepDirEntryInfo {
    char     name[36];
    char     type[8];
    uint32_t version;
    uint32_t byte_length;
    uint32_t first_dpn;
    uint32_t page_count;
} FepDirEntryInfo;

typedef struct FepImageInfo {
    FepImageFormat  format;
    uint64_t        file_bytes;
    uint64_t        total_pages;
    uint32_t        cylinders;
    uint32_t        heads;
    uint32_t        pages_per_track;
    uint32_t        root_dir_dpn;
    uint32_t        fep_dpn;
    size_t          num_entries;
    FepDirEntryInfo entries[64];
} FepImageInfo;

typedef struct FepConvertResult {
    size_t             count;         /* Number of converted volumes (1..32) */
    char               paths[32][512];/* Saved XL1200 output path per volume */
    MacIvoryVolumeInfo vols[32];      /* Source volume metadata per volume */
} FepConvertResult;

IvoryStatus fep_tools_probe(const char *path, FepImageInfo *out, char *err, size_t err_cap);
IvoryStatus fep_tools_create_fepfs(const char *path, uint64_t size_mb, char *err, size_t err_cap);
IvoryStatus fep_tools_create_fepfs_geom(const char *path,
                                        uint32_t ncylinders, uint32_t nheads, uint32_t nppt,
                                        const char *drive_type_or_null,
                                        char *err, size_t err_cap);
IvoryStatus fep_tools_create_blank(const char *path, uint64_t size_mb, char *err, size_t err_cap);
IvoryStatus fep_tools_create_blank_pages(const char *path, uint64_t total_pages,
                                         char *err, size_t err_cap);
IvoryStatus fep_tools_create_preset(const char *path, const char *preset_id,
                                    bool format_fepfs, char *err, size_t err_cap);
IvoryStatus fep_tools_create_tape(const char *path, char *err, size_t err_cap);
IvoryStatus fep_tools_convert_macivory(const char *src_path, const char *dst_path,
                                       char *err, size_t err_cap);
IvoryStatus fep_tools_convert_macivory_ex(const char *src_path, const char *dst_path,
                                          const char *volume_selector_or_null,
                                          FepConvertResult *out_res,
                                          char *err, size_t err_cap);
IvoryStatus fep_tools_list_macivory_volumes(const char *src_path,
                                            MacIvoryVolumeInfo *out_vols, size_t max_vols,
                                            size_t *out_count,
                                            char *err, size_t err_cap);
IvoryStatus fep_tools_convert_macivory_volume(const char *src_path, const char *volume_selector,
                                              const char *dst_path,
                                              char *err, size_t err_cap);
IvoryStatus fep_tools_convert_macivory_all(const char *src_path, const char *out_prefix,
                                           size_t *out_converted,
                                           char *err, size_t err_cap);
IvoryStatus fep_tools_to_mister_vhd(const char *src_raw_path, const char *dst_vhd_path,
                                    char *err, size_t err_cap);
IvoryStatus fep_tools_inject_file(const char *disk_path, const char *host_file_path,
                                  const char *fep_name, const char *fep_type, uint32_t version,
                                  char *err, size_t err_cap);
IvoryStatus fep_tools_inject_file_ex(const char *disk_path, const char *host_file_path,
                                     const char *fep_name, const char *fep_type, uint32_t version,
                                     bool translate_lispm_text,
                                     char *err, size_t err_cap);
IvoryStatus fep_tools_extract_file(const char *disk_path, const char *fep_name,
                                   const char *fep_type_or_null, uint32_t version_or_zero,
                                   const char *out_host_path, char *err, size_t err_cap);
IvoryStatus fep_tools_extract_file_ex(const char *disk_path, const char *fep_name,
                                      const char *fep_type_or_null, uint32_t version_or_zero,
                                      const char *out_host_path, bool translate_lispm_text,
                                      char *err, size_t err_cap);

/* Exact 6-byte Symbolics LispM <-> Unix text translation (si:*unix-translation-table*).
 * Symmetric involution: 0x0A<->0x8D, 0x09<->0x89, 0x08<->0x88, 0x0C<->0x8C,
 * 0x0D<->0x8A, 0x7F<->0x87. All other bytes pass through untouched. */
void fep_tools_translate_lispm_text(uint8_t *buf, size_t len);

/* Build an uncompressed Genera Release 7/8 Distribution .TAPE (EMBEDDED-LENGTH-STREAM VERSION 1)
 * from a tab-separated manifest: <logical_path>\t<host_path>\t<mode>\t<system_name>
 * where <mode> is text, bin, bin8, or bin16. */
IvoryStatus fep_tools_create_dist_tape(const char *manifest_path, const char *out_tape_path,
                                       const char *title_or_null,
                                       char *err, size_t err_cap);

/* Wrap a raw byte stream (such as a Genera Distribution .TAPE) into a SIMH .tap container.
 * record_bytes == 0 defaults to 8192; valid range is 512..65536. */
IvoryStatus fep_tools_wrap_simh_tap(const char *in_tape_path, const char *out_tap_path,
                                    uint32_t record_bytes,
                                    char *err, size_t err_cap);

#ifdef __cplusplus
}
#endif

#endif /* IVORY_FEP_TOOLS_H */
