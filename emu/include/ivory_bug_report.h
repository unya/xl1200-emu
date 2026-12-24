/*
 * SPDX-License-Identifier: MIT
 *
 * ivory_bug_report.h — Directory-Based Beta-Tester Bug Report & Debug Dump
 *
 * From-scratch C11 host-shell module that captures a diagnostic bundle
 * (README.txt, report.txt, redacted config.scm via s7, screen.ppm, nvram.bin,
 * and sparse state.snap when powered on) into a target directory.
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

/* Fill `out` with a timestamped default directory name: "ivory-bug-report-YYYYMMDD-HHMMSS". */
void ivory_bug_report_default_filename(char *out, size_t cap);

/* Capture diagnostic state and write the bundle files into `dir_path` (created if needed).
 * All pointers in `params` are optional; caller must hold emulator state lock if concurrent. */
IvoryStatus ivory_bug_report_save_dir(const char *dir_path,
                                      const IvoryBugReportParams *params,
                                      char *err_buf, size_t err_cap);

#ifdef __cplusplus
}
#endif

#endif /* IVORY_BUG_REPORT_H */
