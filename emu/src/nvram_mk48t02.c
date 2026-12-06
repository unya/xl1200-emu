/*
 * SPDX-License-Identifier: MIT
 *
 * nvram_mk48t02.c — Mostek MK48T02 2KB NVRAM & BCD Time-of-Day Clock
 *
 * From-scratch implementation documented from:
 *   - emu/include/ivory_hw.h, emu/include/ivory_emu.h
 *   - genera-original/sys.sct/i-sys/i-clocks.lisp
 *   - genera-original/sys.sct/i-sys/io-register-definitions.lisp
 */

#include "ivory_emu.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

/* MK48T02 TOD register indices relative to MK48T02_TOD_OFFSET (0x7F8) */
#define TOD_REG_CONTROL 0U
#define TOD_REG_SECONDS 1U
#define TOD_REG_MINUTES 2U
#define TOD_REG_HOURS   3U
#define TOD_REG_DAY     4U
#define TOD_REG_DATE    5U
#define TOD_REG_MONTH   6U
#define TOD_REG_YEAR    7U

/* Control / status bits per i-clocks.lisp:93-97 & MK48T02 datasheet */
#define TOD_CTRL_READ_BIT  UINT8_C(0x40) /* Reg 0 bit 6: freeze external regs for read */
#define TOD_CTRL_WRITE_BIT UINT8_C(0x80) /* Reg 0 bit 7: halt updates for write */
#define TOD_SEC_STOP_BIT   UINT8_C(0x80) /* Reg 1 bit 7: stop oscillator */
#define TOD_HOUR_START_BIT UINT8_C(0x80) /* Reg 3 bit 7: kick-start oscillator */
#define TOD_DAY_FT_BIT     UINT8_C(0x40) /* Reg 4 bit 6: frequency test (0x7FC) */

/* Merlin NVRAM Bank 0 FEP options (0..3, sysdef.lisp:2169-2199) and MAC offset */
#define MERLIN_NVRAM_MAC_OFFSET 0x20U

static uint8_t to_bcd(int val) {
    if (val < 0) {
        val = 0;
    } else if (val > 99) {
        val %= 100;
    }
    return (uint8_t)(((val / 10) << 4) | (val % 10));
}

static int from_bcd(uint8_t bcd) {
    int hi = (int)((bcd >> 4) & 0x0FU);
    int lo = (int)(bcd & 0x0FU);
    if (hi > 9) {
        hi = 9;
    }
    if (lo > 9) {
        lo = 9;
    }
    return hi * 10 + lo;
}

static bool tod_is_stopped(const Mk48t02Nvram *nvram) {
    return (nvram->ram[MK48T02_TOD_OFFSET + TOD_REG_SECONDS] & TOD_SEC_STOP_BIT) != 0U;
}

/*
 * Convert civil UTC date/time components to Unix epoch seconds (C11-portable,
 * avoiding non-standard timegm()).
 */
static int64_t civil_utc_to_epoch(int year, int month, int day,
                                  int hour, int min, int sec) {
    int y = year - (month <= 2 ? 1 : 0);
    int era = (y >= 0 ? y : y - 399) / 400;
    int yoe = y - era * 400;
    int doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = (int64_t)era * 146097 + (int64_t)doe - 719468;
    return days * 86400 + (int64_t)hour * 3600 + (int64_t)min * 60 + (int64_t)sec;
}

static void capture_live_tod(const Mk48t02Nvram *nvram, uint8_t regs[8]) {
    if (tod_is_stopped(nvram)) {
        /* Oscillator stopped: return frozen register contents verbatim */
        for (uint32_t i = 0U; i < 8U; i++) {
            regs[i] = nvram->ram[MK48T02_TOD_OFFSET + i];
        }
        regs[TOD_REG_CONTROL] &= (uint8_t)~(TOD_CTRL_READ_BIT | TOD_CTRL_WRITE_BIT);
        return;
    }

    time_t now = time(NULL);
    time_t adj = (time_t)((int64_t)now + nvram->time_offset_sec);
    struct tm *utc = gmtime(&adj);
    struct tm fallback;

    if (utc == NULL) {
        memset(&fallback, 0, sizeof(fallback));
        fallback.tm_year = 93;
        fallback.tm_mon = 0;
        fallback.tm_mday = 1;
        fallback.tm_wday = 5;
        utc = &fallback;
    }

    regs[TOD_REG_CONTROL] = (uint8_t)(nvram->ram[MK48T02_TOD_OFFSET + TOD_REG_CONTROL] &
                                      ~(TOD_CTRL_READ_BIT | TOD_CTRL_WRITE_BIT));
    regs[TOD_REG_SECONDS] = (uint8_t)(to_bcd(utc->tm_sec) |
                                      (nvram->ram[MK48T02_TOD_OFFSET + TOD_REG_SECONDS] &
                                       TOD_SEC_STOP_BIT));
    regs[TOD_REG_MINUTES] = to_bcd(utc->tm_min);
    regs[TOD_REG_HOURS]   = (uint8_t)(to_bcd(utc->tm_hour) |
                                      (nvram->ram[MK48T02_TOD_OFFSET + TOD_REG_HOURS] &
                                       TOD_HOUR_START_BIT));
    /* MK48T02 Day register is 1..7 in <2:0>, preserving FT bit 6 (0x7FC) */
    regs[TOD_REG_DAY]     = (uint8_t)(to_bcd(utc->tm_wday + 1) |
                                      (nvram->ram[MK48T02_TOD_OFFSET + TOD_REG_DAY] &
                                       TOD_DAY_FT_BIT));
    regs[TOD_REG_DATE]    = to_bcd(utc->tm_mday);
    regs[TOD_REG_MONTH]   = to_bcd(utc->tm_mon + 1);
    regs[TOD_REG_YEAR]    = to_bcd(utc->tm_year % 100);
}

static void update_offset_from_regs(Mk48t02Nvram *nvram, const uint8_t regs[8]) {
    int sec  = from_bcd((uint8_t)(regs[TOD_REG_SECONDS] & 0x7FU));
    int min  = from_bcd((uint8_t)(regs[TOD_REG_MINUTES] & 0x7FU));
    int hour = from_bcd((uint8_t)(regs[TOD_REG_HOURS] & 0x3FU));
    int day  = from_bcd((uint8_t)(regs[TOD_REG_DATE] & 0x3FU));
    int mon  = from_bcd((uint8_t)(regs[TOD_REG_MONTH] & 0x1FU));
    int yr2  = from_bcd(regs[TOD_REG_YEAR]);
    int full_year = (yr2 >= 70) ? (1900 + yr2) : (2000 + yr2);

    if (sec > 59) {
        sec = 59;
    }
    if (min > 59) {
        min = 59;
    }
    if (hour > 23) {
        hour = 23;
    }
    if (mon < 1) {
        mon = 1;
    } else if (mon > 12) {
        mon = 12;
    }
    if (day < 1) {
        day = 1;
    } else if (day > 31) {
        day = 31;
    }

    int64_t target = civil_utc_to_epoch(full_year, mon, day, hour, min, sec);
    int64_t host_now = (int64_t)time(NULL);
    nvram->time_offset_sec = target - host_now;
}

static void commit_write_latch(Mk48t02Nvram *nvram) {
    for (uint32_t i = 1U; i < 8U; i++) {
        nvram->ram[MK48T02_TOD_OFFSET + i] = nvram->write_latch[i];
    }

    if ((nvram->write_latch[TOD_REG_SECONDS] & TOD_SEC_STOP_BIT) == 0U) {
        update_offset_from_regs(nvram, nvram->write_latch);
    }
}

void nvram_mk48t02_init(Mk48t02Nvram *nvram, const uint8_t mac_addr[6]) {
    if (nvram == NULL) {
        return;
    }

    memset(nvram, 0, sizeof(*nvram));

    /*
     * Pre-populate authentic Merlin Bank 0 FEP options header at offsets 0..4
     * per genera-original/sys.sct/i-sys/sysdef.lisp:2169-2199:
     *   0: %MERLIN-NVRAM-FEP-MAGIC-COOKIE-0 (#o125 = 0x55)
     *   1: %MERLIN-NVRAM-FEP-MAGIC-COOKIE-1 (#o252 = 0xAA)
     *   2: %MERLIN-NVRAM-FEP-OPTIONS-VERSION (1)
     *   3: MERLIN-NVRAM-FEP-SIZE (16)
     *   4: MERLIN-NVRAM-FEP-CHECKSUM (~sum & 0xFF -> 0xFF when bytes 5..15 are 0)
     */
    nvram->ram[0] = MERLIN_NVRAM_FEP_MAGIC_0;
    nvram->ram[1] = MERLIN_NVRAM_FEP_MAGIC_1;
    nvram->ram[2] = MERLIN_NVRAM_FEP_OPTIONS_VERSION;
    nvram->ram[3] = MERLIN_NVRAM_FEP_OPTIONS_SIZE;
    nvram->ram[4] = nvram_mk48t02_compute_fep_checksum(nvram->ram, nvram->ram[3]);

    /* Store valid 6-byte Ethernet MAC address */
    if (mac_addr != NULL) {
        memcpy(&nvram->ram[MERLIN_NVRAM_MAC_OFFSET], mac_addr, 6U);
    } else {
        /* Symbolics IEEE OUI 08:00:05 (required by i328-loaders.flod) */
        static const uint8_t default_mac[6] = {
            0x08U, 0x00U, 0x05U, 0x00U, 0x00U, 0x01U
        };
        memcpy(&nvram->ram[MERLIN_NVRAM_MAC_OFFSET], default_mac, 6U);
    }
}

void nvram_mk48t02_set_y2k_shift(Mk48t02Nvram *nvram, bool enabled) {
    if (nvram == NULL) {
        return;
    }
    nvram->time_offset_sec = enabled ? XL1200_RTC_Y2K_SHIFT_SEC : 0;
}

IvoryStatus nvram_mk48t02_load_file(Mk48t02Nvram *nvram, const char *path) {
    if (nvram == NULL || path == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }

    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        return IVORY_ERR_IO;
    }

    uint8_t buf[MK48T02_SIZE_BYTES];
    size_t n = fread(buf, 1U, MK48T02_SIZE_BYTES, fp);
    fclose(fp);

    if (n != MK48T02_SIZE_BYTES) {
        return IVORY_ERR_IO;
    }

    memcpy(nvram->ram, buf, MK48T02_SIZE_BYTES);
    nvram->read_frozen = false;
    nvram->write_latched = false;
    memset(nvram->read_latch, 0, sizeof(nvram->read_latch));
    memset(nvram->write_latch, 0, sizeof(nvram->write_latch));
    return IVORY_OK;
}

IvoryStatus nvram_mk48t02_save_file(const Mk48t02Nvram *nvram, const char *path) {
    if (nvram == NULL || path == NULL) {
        return IVORY_ERR_INVALID_ARG;
    }

    FILE *fp = fopen(path, "wb");
    if (fp == NULL) {
        return IVORY_ERR_IO;
    }

    size_t n = fwrite(nvram->ram, 1U, MK48T02_SIZE_BYTES, fp);
    int rc = fclose(fp);

    if (n != MK48T02_SIZE_BYTES || rc != 0) {
        return IVORY_ERR_IO;
    }

    return IVORY_OK;
}

uint32_t nvram_mk48t02_read(Mk48t02Nvram *nvram, uint32_t offset) {
    if (nvram == NULL) {
        return 0U;
    }

    uint32_t off = offset & (MK48T02_SIZE_BYTES - 1U);
    if (off < MK48T02_TOD_OFFSET) {
        return nvram->ram[off];
    }

    uint32_t reg = off - MK48T02_TOD_OFFSET;
    if (reg == TOD_REG_CONTROL) {
        return nvram->ram[MK48T02_TOD_OFFSET + TOD_REG_CONTROL];
    }
    if (nvram->write_latched) {
        return nvram->write_latch[reg];
    }
    if (nvram->read_frozen) {
        return nvram->read_latch[reg];
    }

    uint8_t live[8];
    capture_live_tod(nvram, live);
    return live[reg];
}

void nvram_mk48t02_write(Mk48t02Nvram *nvram, uint32_t offset, uint32_t value) {
    if (nvram == NULL) {
        return;
    }

    uint32_t off = offset & (MK48T02_SIZE_BYTES - 1U);
    uint8_t val = (uint8_t)(value & 0xFFU);

    if (off < MK48T02_TOD_OFFSET) {
        nvram->ram[off] = val;
        return;
    }

    uint32_t reg = off - MK48T02_TOD_OFFSET;
    if (reg == TOD_REG_CONTROL) {
        bool was_write = nvram->write_latched;
        bool was_read  = nvram->read_frozen;
        bool now_write = (val & TOD_CTRL_WRITE_BIT) != 0U;
        bool now_read  = (val & TOD_CTRL_READ_BIT) != 0U;

        if (was_write && !now_write) {
            commit_write_latch(nvram);
            nvram->write_latched = false;
        } else if (!was_write && now_write) {
            capture_live_tod(nvram, nvram->write_latch);
            nvram->write_latch[TOD_REG_CONTROL] = val;
            nvram->write_latched = true;
        }

        if (!was_read && now_read) {
            capture_live_tod(nvram, nvram->read_latch);
            nvram->read_latch[TOD_REG_CONTROL] = val;
            nvram->read_frozen = true;
        } else if (was_read && !now_read) {
            nvram->read_frozen = false;
        }

        nvram->ram[off] = val;
        return;
    }

    if (nvram->write_latched) {
        nvram->write_latch[reg] = val;
        nvram->ram[off] = val;
        return;
    }

    /* Direct write while WRITE bit is 0: handle STOP transitions cleanly */
    if (reg == TOD_REG_SECONDS) {
        bool was_stopped = tod_is_stopped(nvram);
        bool now_stopped = (val & TOD_SEC_STOP_BIT) != 0U;
        if (!was_stopped && now_stopped) {
            uint8_t snap[8];
            capture_live_tod(nvram, snap);
            for (uint32_t i = 1U; i < 8U; i++) {
                nvram->ram[MK48T02_TOD_OFFSET + i] = snap[i];
            }
            nvram->ram[off] = val;
        } else if (was_stopped && !now_stopped) {
            nvram->ram[off] = val;
            update_offset_from_regs(nvram, &nvram->ram[MK48T02_TOD_OFFSET]);
        } else {
            nvram->ram[off] = val;
        }
        return;
    }

    nvram->ram[off] = val;
}
