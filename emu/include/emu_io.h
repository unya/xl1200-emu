/*
 * SPDX-License-Identifier: MIT
 *
 * emu_io.h — Header-Only 64-Bit Portable File I/O Shims (POSIX & Win32/LLP64)
 *
 * Safe past 2 GiB on Windows x64 (LLP64 where long is 32-bit). Zero mutable
 * static storage and zero SDL/Winsock dependencies, making it safe to include
 * inside libivory_core (scsi_wd33c93.c) as well as host shell units.
 */

#ifndef EMU_IO_H
#define EMU_IO_H

#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#  if !defined(_POSIX_C_SOURCE) || (_POSIX_C_SOURCE < 200809L)
#    undef _POSIX_C_SOURCE
#    define _POSIX_C_SOURCE 200809L
#  endif
#endif

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <io.h>
#else
#  include <unistd.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

static inline int emu_fseek64(FILE *fp, uint64_t off, int whence) {
    if (!fp) {
        return -1;
    }
#if defined(_WIN32)
    return _fseeki64(fp, (__int64)off, whence);
#else
    return fseeko(fp, (off_t)off, whence);
#endif
}

static inline int64_t emu_ftell64(FILE *fp) {
    if (!fp) {
        return -1;
    }
#if defined(_WIN32)
    return (int64_t)_ftelli64(fp);
#else
    return (int64_t)ftello(fp);
#endif
}

static inline int emu_ftruncate64(FILE *fp, uint64_t size) {
    if (!fp) {
        return -1;
    }
    if (fflush(fp) != 0) {
        return -1;
    }
#if defined(_WIN32)
    int fd = _fileno(fp);
    if (fd < 0) {
        return -1;
    }
    return (_chsize_s(fd, (__int64)size) == 0) ? 0 : -1;
#else
    int fd = fileno(fp);
    if (fd < 0) {
        return -1;
    }
    return ftruncate(fd, (off_t)size);
#endif
}

static inline int64_t emu_pread(FILE *fp, void *dst, size_t len, uint64_t off) {
    if (!fp || (!dst && len > 0U)) {
        return -1;
    }
    if (len == 0U) {
        return 0;
    }
    uint8_t *out = (uint8_t *)dst;
    size_t total = 0U;
#if defined(_WIN32)
    int fd = _fileno(fp);
    if (fd < 0) {
        return -1;
    }
    intptr_t osfh = _get_osfhandle(fd);
    if (osfh == (intptr_t)-1) {
        return -1;
    }
    HANDLE h = (HANDLE)osfh;
    while (total < len) {
        size_t rem = len - total;
        DWORD chunk = (rem > (size_t)0x7FFFFFFFU) ? (DWORD)0x7FFFFFFFU : (DWORD)rem;
        uint64_t cur = off + (uint64_t)total;
        OVERLAPPED ov;
        memset(&ov, 0, sizeof(ov));
        ov.Offset = (DWORD)(cur & UINT64_C(0xFFFFFFFF));
        ov.OffsetHigh = (DWORD)(cur >> 32);
        DWORD got = 0U;
        if (!ReadFile(h, out + total, chunk, &got, &ov)) {
            if (GetLastError() == ERROR_HANDLE_EOF) {
                break;
            }
            return -1;
        }
        if (got == 0U) {
            break;
        }
        total += (size_t)got;
    }
    return (int64_t)total;
#else
    int fd = fileno(fp);
    if (fd < 0) {
        return -1;
    }
    while (total < len) {
        ssize_t n = pread(fd, out + total, len - total, (off_t)(off + (uint64_t)total));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            break;
        }
        total += (size_t)n;
    }
    return (int64_t)total;
#endif
}

static inline int64_t emu_pwrite(FILE *fp, const void *src, size_t len, uint64_t off) {
    if (!fp || (!src && len > 0U)) {
        return -1;
    }
    if (len == 0U) {
        return 0;
    }
    const uint8_t *in = (const uint8_t *)src;
    size_t total = 0U;
#if defined(_WIN32)
    int fd = _fileno(fp);
    if (fd < 0) {
        return -1;
    }
    intptr_t osfh = _get_osfhandle(fd);
    if (osfh == (intptr_t)-1) {
        return -1;
    }
    HANDLE h = (HANDLE)osfh;
    while (total < len) {
        size_t rem = len - total;
        DWORD chunk = (rem > (size_t)0x7FFFFFFFU) ? (DWORD)0x7FFFFFFFU : (DWORD)rem;
        uint64_t cur = off + (uint64_t)total;
        OVERLAPPED ov;
        memset(&ov, 0, sizeof(ov));
        ov.Offset = (DWORD)(cur & UINT64_C(0xFFFFFFFF));
        ov.OffsetHigh = (DWORD)(cur >> 32);
        DWORD put = 0U;
        if (!WriteFile(h, in + total, chunk, &put, &ov)) {
            return -1;
        }
        if (put == 0U) {
            return -1;
        }
        total += (size_t)put;
    }
    return (int64_t)total;
#else
    int fd = fileno(fp);
    if (fd < 0) {
        return -1;
    }
    while (total < len) {
        ssize_t n = pwrite(fd, in + total, len - total, (off_t)(off + (uint64_t)total));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            return -1;
        }
        total += (size_t)n;
    }
    return (int64_t)total;
#endif
}

static inline int emu_atomic_replace(const char *tmp_path, const char *dst_path) {
    if (!tmp_path || !dst_path) {
        return -1;
    }
#if defined(_WIN32)
    return MoveFileExA(tmp_path, dst_path,
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)
               ? 0
               : -1;
#else
    return rename(tmp_path, dst_path);
#endif
}

#ifdef __cplusplus
}
#endif

#endif /* EMU_IO_H */
