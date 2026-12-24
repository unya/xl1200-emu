/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_drive_presets.h — Period-Correct XL1200 ESDI & SCSI Drive Presets
 *
 * Pure read-only (static const) catalog shared by:
 *   - emu/src/merlin/scsi_wd33c93.c  (authentic SCSI_OP_INQUIRY strings)
 *   - emu/src/merlin/esdi_dp8466.c   (authentic ESDI C/H/S & BPT config words)
 *   - emu/src/shell/fep_convert.c    (LABL geometry & drive_type formatting)
 *   - emu/src/shell/emu_script*.c    (emu/drive-presets, emu/fep-create, etc.)
 *   - emu/src/ui/ui_wb_{windows,render}.c (Machine Setup -> Disks & Storage)
 *
 * Zero writable .data/.bss so core object hygiene remains strictly 0 bytes.
 */

#ifndef IVORY_DRIVE_PRESETS_H
#define IVORY_DRIVE_PRESETS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IVORY_DRIVE_SECTOR_BYTES  UINT64_C(1280)
#define IVORY_DRIVE_PRESET_COUNT  10U

/* Canonical period-correct SCSI INQUIRY IDs for removable CD-ROM and Tape */
#define IVORY_SCSI_CDROM_VENDOR   "TOSHIBA "         /* 8 bytes */
#define IVORY_SCSI_CDROM_PRODUCT  "CD-ROM XM-3301TA" /* 16 bytes */
#define IVORY_SCSI_CDROM_REV      "0272"             /* 4 bytes */

#define IVORY_SCSI_TAPE_VENDOR    "EXABYTE "         /* 8 bytes */
#define IVORY_SCSI_TAPE_PRODUCT   "EXB-8200        " /* 16 bytes */
#define IVORY_SCSI_TAPE_REV       "251G"             /* 4 bytes */

typedef enum IvoryDriveBus {
    IVORY_DRIVE_BUS_ESDI = 0,
    IVORY_DRIVE_BUS_SCSI = 1
} IvoryDriveBus;

typedef struct IvoryDrivePreset {
    const char   *id;              /* Short stable CLI/s7 identifier */
    IvoryDriveBus bus;
    const char   *btn_label;       /* Short UI button label */
    const char   *model_desc;      /* Human-readable model & era */
    const char   *labl_drive_type; /* LABL offset 16*4 (<= 31 chars) */
    uint32_t      size_mib;        /* Approximate size in MiB */
    uint16_t      cylinders;       /* Exact C/H/S for ESDI; 0 for SCSI */
    uint16_t      heads;
    uint16_t      sectors_per_track;
    uint64_t      total_pages;     /* Exact 1280-byte sector count */
    const char   *scsi_vendor;     /* Exact 8-byte padded INQUIRY vendor (SCSI) */
    const char   *scsi_product;    /* Exact 16-byte padded INQUIRY product (SCSI) */
    const char   *scsi_rev;        /* Exact 4-byte padded INQUIRY revision (SCSI) */
} IvoryDrivePreset;

/*
 * ESDI presets:
 *   total_pages = cylinders * heads * sectors_per_track (1280 B/sector)
 *   ESDI unformatted_bpt = sectors_per_track * 1352, matching Genera's
 *   Merlin-ESDI-drive-query via esdi_dp8466.c (ESDI_UNFORMATTED_B_PER_SEC).
 *
 * SCSI presets:
 *   total_pages = ((size_mib * 1048576) / 1280) & ~15 (16-sector aligned).
 */
static const IvoryDrivePreset k_ivory_drive_presets[IVORY_DRIVE_PRESET_COUNT] = {
    /* ESDI Drives (5) */
    {
        "wren5", IVORY_DRIVE_BUS_ESDI, "Wren V 336M",
        "CDC/Imprimis Wren V 94186-383 (5.25\" FH, 1989)",
        "CDC 94186-383",
        336U, 1412U, 15U, 13U, UINT64_C(275340),
        NULL, NULL, NULL
    },
    {
        "xt8380e", IVORY_DRIVE_BUS_ESDI, "XT-8380E 351M",
        "Maxtor XT-8380E (5.25\" FH, 380 MB class)",
        "MAXTOR XT-8380E",
        351U, 1632U, 8U, 22U, UINT64_C(287232),
        NULL, NULL, NULL
    },
    {
        "wren6", IVORY_DRIVE_BUS_ESDI, "Wren VI 657M",
        "CDC/Imprimis Wren VI 94196-766 (5.25\" FH, 1990)",
        "CDC 94196-766",
        657U, 1632U, 15U, 22U, UINT64_C(538560),
        NULL, NULL, NULL
    },
    {
        "xt8760e", IVORY_DRIVE_BUS_ESDI, "XT-8760E 687M",
        "Maxtor XT-8760E (5.25\" FH, XL1200 760 MB class)",
        "MAXTOR XT-8760E",
        687U, 1632U, 15U, 23U, UINT64_C(563040),
        NULL, NULL, NULL
    },
    {
        "m2263e", IVORY_DRIVE_BUS_ESDI, "M2263E 698M",
        "Fujitsu M2263E (5.25\" FH, 778 MB class)",
        "FUJITSU M2263E",
        698U, 1658U, 15U, 23U, UINT64_C(572010),
        NULL, NULL, NULL
    },
    /* SCSI Drives (5) */
    {
        "wren7", IVORY_DRIVE_BUS_SCSI, "Wren VII 1050M",
        "CDC/Imprimis Wren VII 94601-12G / ST41200N (1990)",
        "IMPRIMIS 94601-12G",
        1050U, 0U, 0U, 0U, UINT64_C(860160),
        "IMPRIMIS", "94601-12G/M     ", "0236"
    },
    {
        "m2266s", IVORY_DRIVE_BUS_SCSI, "M2266S 1079M",
        "Fujitsu M2266S (5.25\" FH, 1.08 GB, 1990)",
        "FUJITSU M2266S",
        1079U, 0U, 0U, 0U, UINT64_C(883904),
        "FUJITSU ", "M2266S-512      ", "001F"
    },
    {
        "maxtor4000s", IVORY_DRIVE_BUS_SCSI, "Maxtor 4000S",
        "Maxtor Panther P0-12S / 4000S (1.2 GB, Genera 8.3)",
        "MAXTOR 4000S",
        1202U, 0U, 0U, 0U, UINT64_C(984672),
        "MAXTOR  ", "PANTHER P0-12S  ", "1.00"
    },
    {
        "hawk2", IVORY_DRIVE_BUS_SCSI, "Hawk 2 2148M",
        "Seagate Hawk 2 ST12400N (3.5\" HH, 2.1 GB, 1992)",
        "SEAGATE ST12400N",
        2148U, 0U, 0U, 0U, UINT64_C(1759632),
        "SEAGATE ", "ST12400N        ", "8630"
    },
    {
        "barracuda4", IVORY_DRIVE_BUS_SCSI, "Barracuda 4.3G",
        "Seagate Barracuda 4 ST15150N (3.5\" HH, 4.3 GB, 1994)",
        "SEAGATE ST15150N",
        4294U, 0U, 0U, 0U, UINT64_C(3517632),
        "SEAGATE ", "ST15150N        ", "0023"
    }
};

static inline const IvoryDrivePreset *ivory_drive_preset_at(size_t idx) {
    if (idx >= IVORY_DRIVE_PRESET_COUNT) {
        return NULL;
    }
    return &k_ivory_drive_presets[idx];
}

static inline const IvoryDrivePreset *ivory_drive_preset_by_id(const char *id) {
    if (!id || id[0] == '\0') {
        return NULL;
    }
    for (size_t i = 0U; i < IVORY_DRIVE_PRESET_COUNT; i++) {
        if (strcmp(k_ivory_drive_presets[i].id, id) == 0) {
            return &k_ivory_drive_presets[i];
        }
    }
    return NULL;
}

static inline const IvoryDrivePreset *ivory_drive_preset_by_bytes(uint64_t size_bytes,
                                                                  IvoryDriveBus bus) {
    for (size_t i = 0U; i < IVORY_DRIVE_PRESET_COUNT; i++) {
        const IvoryDrivePreset *p = &k_ivory_drive_presets[i];
        if (p->bus == bus && p->total_pages * IVORY_DRIVE_SECTOR_BYTES == size_bytes) {
            return p;
        }
    }
    return NULL;
}

#ifdef __cplusplus
}
#endif

#endif /* IVORY_DRIVE_PRESETS_H */
