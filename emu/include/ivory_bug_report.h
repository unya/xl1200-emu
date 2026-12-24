/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_bug_report.h — Single-Archive Beta-Tester Bug Report & Debug Dump (.zip)
 *
 * From-scratch C11 host-shell module that captures a complete diagnostic bundle
 * (report.txt, sanitized config.scm, screen.ppm, nvram.bin, sparse state.snap,
 * and README.txt) and packages it into a single standard DEFLATE-compressed
 * .zip archive with zero external CLI or compression library dependencies.
 */

#ifndef IVORY_BUG_REPORT_H
#define IVORY_BUG_REPORT_H

#include "ivory_core_api.h"
#include "ivory_shell.h"

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

struct EmuMachineConfig;
struct Xl1200SerialHost;

typedef struct IvoryBugReportParams {
    const struct EmuMachineConfig *cfg;              /* optional */
    const char                    *active_cfg_path;  /* optional */
    const DebugCtlServer          *dbg;              /* optional */
    const struct Xl1200SerialHost *serial_host;      /* optional */
    const IvoryCheckpointStore    *ckpts;            /* optional */
    const IvoryCpu                *cpu;              /* optional */
    const IvoryMem                *mem;              /* optional */
    MerlinBoard                   *board;            /* optional */
    const IvoryCoreApi            *api;              /* optional */
    bool                           include_snapshot; /* include sparse state.snap when powered on */
} IvoryBugReportParams;

/* Fill `out` with a timestamped default filename: "ivory-bug-report-YYYYMMDD-HHMMSS.zip". */
void ivory_bug_report_default_filename(char *out, size_t cap);

/* Capture diagnostic state and write a single standard .zip archive atomically to `zip_path`.
 * All pointers in `params` are optional; caller must hold emulator state lock if concurrent. */
IvoryStatus ivory_bug_report_save_zip(const char *zip_path,
                                      const IvoryBugReportParams *params,
                                      char *err_buf, size_t err_cap);

#ifdef __cplusplus
}
#endif

#endif /* IVORY_BUG_REPORT_H */
