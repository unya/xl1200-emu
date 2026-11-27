/*
 * SPDX-License-Identifier: MIT
 *
 * test_rom_fixture.h — Locate user-supplied firmware for integration tests.
 *
 * Boot PROM dumps and other Symbolics images are NOT distributed with this
 * repository. Tests that need them look in:
 *   1. $IVORY_FEP_ROM_DIR (only this directory when the variable is set), else
 *   2. ../ivory-fep-roms/fep330 and ivory-fep-roms/fep330.
 * The split EPROM pair (115988-e.bin + 115989-e.bin) is preferred; a combined
 * rom.dump is accepted as a fallback. When nothing is found, tests print
 * "SKIP:" and exit with TEST_SKIP_EXIT so `make test` reports a skip.
 */

#ifndef TEST_ROM_FIXTURE_H
#define TEST_ROM_FIXTURE_H

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_SKIP_EXIT 77

static inline bool test_fixture_file_exists(const char *path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return false;
    }
    fclose(fp);
    return true;
}

/* Fills lo (and hi, or "" for a combined image). Returns false if absent. */
static inline bool test_find_fep330_rom(char *lo, size_t lo_cap, char *hi, size_t hi_cap) {
    const char *env = getenv("IVORY_FEP_ROM_DIR");
    const char *dirs[3];
    size_t ndirs = 0U;
    if (env && env[0] != '\0') {
        dirs[ndirs++] = env;
    } else {
        dirs[ndirs++] = "../ivory-fep-roms/fep330";
        dirs[ndirs++] = "ivory-fep-roms/fep330";
    }
    for (size_t i = 0U; i < ndirs; i++) {
        snprintf(lo, lo_cap, "%s/115988-e.bin", dirs[i]);
        snprintf(hi, hi_cap, "%s/115989-e.bin", dirs[i]);
        if (test_fixture_file_exists(lo) && test_fixture_file_exists(hi)) {
            return true;
        }
        snprintf(lo, lo_cap, "%s/rom.dump", dirs[i]);
        if (test_fixture_file_exists(lo)) {
            hi[0] = '\0';
            return true;
        }
    }
    lo[0] = '\0';
    hi[0] = '\0';
    return false;
}

/* Repo-relative optional asset (e.g. docs/reference/macivory/fep/IFEP-Kernel). */
static inline bool test_find_asset(const char *rel, char *out, size_t cap) {
    snprintf(out, cap, "%s", rel);
    if (test_fixture_file_exists(out)) {
        return true;
    }
    snprintf(out, cap, "../%s", rel);
    if (test_fixture_file_exists(out)) {
        return true;
    }
    out[0] = '\0';
    return false;
}

#define TEST_SKIP_NO_ROM(name)                                                          \
    do {                                                                                \
        printf("SKIP: %s (FEP 3.30 Boot PROM not found; set IVORY_FEP_ROM_DIR to a "    \
               "directory with 115988-e.bin + 115989-e.bin or rom.dump)\n", (name));     \
        fflush(stdout);                                                                 \
    } while (0)

#endif /* TEST_ROM_FIXTURE_H */
