/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_fep_tools.h — Embedded FEPFS & SIMH .tap Image Toolkit API
 *
 * Clean-room C11 interface exposing fep_convert.c operations to the emulator
 * host shell (microui workbench, s7 Scheme scripting, debug_ctl) without
 * requiring subprocess execution.
 */

#ifndef IVORY_FEP_TOOLS_H
#define IVORY_FEP_TOOLS_H

#include "ivory_emu.h"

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
    FEP_IMG_BLANK_1280B    = 4  /* Unformatted 1280B-aligned raw disk */
} FepImageFormat;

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

IvoryStatus fep_tools_probe(const char *path, FepImageInfo *out, char *err, size_t err_cap);
IvoryStatus fep_tools_create_fepfs(const char *path, uint64_t size_mb, char *err, size_t err_cap);
IvoryStatus fep_tools_create_blank(const char *path, uint64_t size_mb, char *err, size_t err_cap);
IvoryStatus fep_tools_create_tape(const char *path, char *err, size_t err_cap);
IvoryStatus fep_tools_convert_macivory(const char *src_path, const char *dst_path,
                                       char *err, size_t err_cap);
IvoryStatus fep_tools_inject_file(const char *disk_path, const char *host_file_path,
                                  const char *fep_name, const char *fep_type, uint32_t version,
                                  char *err, size_t err_cap);
IvoryStatus fep_tools_extract_file(const char *disk_path, const char *fep_name,
                                   const char *fep_type_or_null, uint32_t version_or_zero,
                                   const char *out_host_path, char *err, size_t err_cap);

#ifdef __cplusplus
}
#endif

#endif /* IVORY_FEP_TOOLS_H */
