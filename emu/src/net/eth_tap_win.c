/*
 * SPDX-License-Identifier: MIT
 *
 * eth_tap_win.c — Shell Windows TAP-Windows6 L2 Adapter Backend
 *
 * On Windows (_WIN32), locates a TAP-Windows6 adapter by friendly name or GUID
 * via the Windows network adapter registry keys, opens \\.\Global\{GUID}.tap,
 * sets media status connected via TAP_WIN_IOCTL_SET_MEDIA_STATUS, and performs
 * non-blocking overlapped ReadFile / WriteFile I/O.
 *
 * On non-Windows platforms, compiles as a clean stub.
 */

#include "emu_os.h"
#include "ivory_shell.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32

#include <ctype.h>
#include <winioctl.h>

#define TAP_WIN_ADAPTER_CLASS_KEY \
    "SYSTEM\\CurrentControlSet\\Control\\Class\\{4D36E972-E325-11CE-BFC1-08002BE10318}"
#define TAP_WIN_NETWORK_CONN_KEY \
    "SYSTEM\\CurrentControlSet\\Control\\Network\\{4D36E972-E325-11CE-BFC1-08002BE10318}"

#define TAP_WIN_IOCTL_SET_MEDIA_STATUS \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 6, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define TAP_WIN_FRAME_MAX 2048U
#define TAP_WIN_MIN_FRAME 60U

struct EthTapWin {
    HANDLE     handle;
    OVERLAPPED rx_ov;
    HANDLE     rx_event;
    bool       rx_pending;
    uint8_t    rx_buf[TAP_WIN_FRAME_MAX];
    OVERLAPPED tx_ov;
    HANDLE     tx_event;
    char       summary[128];
};

static bool tap_win_str_ieq(const char *a, const char *b) {
    if (!a || !b) {
        return false;
    }
    while (*a != '\0' && *b != '\0') {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static bool tap_win_is_tap_component(const char *comp_id) {
    if (!comp_id || comp_id[0] == '\0') {
        return false;
    }
    /* Match tap0901, root\tap0901, tapwindows, etc. (case-insensitive) */
    for (const char *p = comp_id; *p != '\0'; p++) {
        if (tolower((unsigned char)p[0]) == 't' &&
            tolower((unsigned char)p[1]) == 'a' &&
            tolower((unsigned char)p[2]) == 'p') {
            return true;
        }
    }
    return false;
}

static bool tap_win_read_reg_str(HKEY key, const char *value_name, char *out, size_t cap) {
    DWORD type = 0UL;
    DWORD sz = (DWORD)cap;
    if (RegQueryValueExA(key, value_name, NULL, &type, (LPBYTE)out, &sz) != ERROR_SUCCESS) {
        return false;
    }
    if (type != REG_SZ && type != REG_EXPAND_SZ) {
        return false;
    }
    if (cap > 0U) {
        out[cap - 1U] = '\0';
    }
    return true;
}

static bool tap_win_lookup_friendly_name(const char *guid, char *name_out, size_t name_cap) {
    char subkey[256];
    snprintf(subkey, sizeof(subkey), "%s\\%s\\Connection", TAP_WIN_NETWORK_CONN_KEY, guid);
    HKEY hconn = NULL;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, subkey, 0UL, KEY_READ, &hconn) != ERROR_SUCCESS) {
        return false;
    }
    bool ok = tap_win_read_reg_str(hconn, "Name", name_out, name_cap);
    (void)RegCloseKey(hconn);
    return ok;
}

static bool tap_win_resolve_guid(const char *ifname,
                                 char *guid_out, size_t guid_cap,
                                 char *friendly_out, size_t friendly_cap) {
    HKEY hclass = NULL;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, TAP_WIN_ADAPTER_CLASS_KEY,
                      0UL, KEY_READ, &hclass) != ERROR_SUCCESS) {
        return false;
    }

    bool found = false;
    for (DWORD idx = 0UL; !found; idx++) {
        char subname[64];
        DWORD sublen = (DWORD)sizeof(subname);
        if (RegEnumKeyExA(hclass, idx, subname, &sublen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) {
            break;
        }

        HKEY hunit = NULL;
        if (RegOpenKeyExA(hclass, subname, 0UL, KEY_READ, &hunit) != ERROR_SUCCESS) {
            continue;
        }

        char comp_id[128];
        char guid[128];
        if (tap_win_read_reg_str(hunit, "ComponentId", comp_id, sizeof(comp_id)) &&
            tap_win_is_tap_component(comp_id) &&
            tap_win_read_reg_str(hunit, "NetCfgInstanceId", guid, sizeof(guid))) {
            char friendly[128];
            friendly[0] = '\0';
            (void)tap_win_lookup_friendly_name(guid, friendly, sizeof(friendly));

            if (tap_win_str_ieq(ifname, guid) ||
                (friendly[0] != '\0' && tap_win_str_ieq(ifname, friendly))) {
                snprintf(guid_out, guid_cap, "%s", guid);
                snprintf(friendly_out, friendly_cap, "%s",
                         friendly[0] != '\0' ? friendly : guid);
                found = true;
            }
        }
        (void)RegCloseKey(hunit);
    }

    (void)RegCloseKey(hclass);
    return found;
}

static void tap_win_arm_rx(EthTapWin *t) {
    if (!t || t->handle == INVALID_HANDLE_VALUE || t->rx_pending) {
        return;
    }
    (void)ResetEvent(t->rx_event);
    memset(&t->rx_ov, 0, sizeof(t->rx_ov));
    t->rx_ov.hEvent = t->rx_event;

    DWORD n = 0UL;
    if (ReadFile(t->handle, t->rx_buf, (DWORD)sizeof(t->rx_buf), &n, &t->rx_ov)) {
        /* Completed synchronously; signal event so poll_rx_frame picks it up */
        t->rx_pending = true;
        (void)SetEvent(t->rx_event);
    } else if (GetLastError() == ERROR_IO_PENDING) {
        t->rx_pending = true;
    }
}

static bool tap_win_on_tx_frame(void *ctx, const uint8_t *frame, size_t len) {
    EthTapWin *t = (EthTapWin *)ctx;
    if (!t || t->handle == INVALID_HANDLE_VALUE || !frame || len < 14U || len > TAP_WIN_FRAME_MAX) {
        return false;
    }

    (void)ResetEvent(t->tx_event);
    memset(&t->tx_ov, 0, sizeof(t->tx_ov));
    t->tx_ov.hEvent = t->tx_event;

    DWORD written = 0UL;
    if (WriteFile(t->handle, frame, (DWORD)len, &written, &t->tx_ov)) {
        return true;
    }
    if (GetLastError() == ERROR_IO_PENDING) {
        DWORD wait_rc = WaitForSingleObject(t->tx_event, 50UL);
        if (wait_rc == WAIT_OBJECT_0 &&
            GetOverlappedResult(t->handle, &t->tx_ov, &written, FALSE)) {
            return true;
        }
        (void)CancelIoEx(t->handle, &t->tx_ov);
        return false;
    }
    return false;
}

static int tap_win_poll_rx_frame(void *ctx, uint8_t *dst, size_t cap) {
    EthTapWin *t = (EthTapWin *)ctx;
    if (!t || t->handle == INVALID_HANDLE_VALUE || !dst || cap == 0U) {
        return -1;
    }

    if (!t->rx_pending) {
        tap_win_arm_rx(t);
        if (!t->rx_pending) {
            return 0;
        }
    }

    DWORD n = 0UL;
    if (!GetOverlappedResult(t->handle, &t->rx_ov, &n, FALSE)) {
        DWORD err = GetLastError();
        if (err == ERROR_IO_INCOMPLETE) {
            return 0;
        }
        t->rx_pending = false;
        tap_win_arm_rx(t);
        return -1;
    }

    t->rx_pending = false;
    size_t copy_len = ((size_t)n <= cap) ? (size_t)n : cap;
    memcpy(dst, t->rx_buf, copy_len);
    if (copy_len >= 14U && copy_len < TAP_WIN_MIN_FRAME && cap >= TAP_WIN_MIN_FRAME) {
        memset(dst + copy_len, 0, TAP_WIN_MIN_FRAME - copy_len);
        copy_len = TAP_WIN_MIN_FRAME;
    }

    tap_win_arm_rx(t);
    return (int)copy_len;
}

EthTapWin *eth_tap_win_open(const char *ifname, char *err_buf, size_t err_cap) {
    if (!ifname || ifname[0] == '\0') {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "empty TAP-Windows adapter name");
        }
        return NULL;
    }

    char guid[128];
    char friendly[128];
    guid[0] = '\0';
    friendly[0] = '\0';

    if (!tap_win_resolve_guid(ifname, guid, sizeof(guid), friendly, sizeof(friendly))) {
        if (ifname[0] == '{') {
            snprintf(guid, sizeof(guid), "%s", ifname);
            snprintf(friendly, sizeof(friendly), "%s", ifname);
        } else {
            if (err_buf && err_cap > 0U) {
                snprintf(err_buf, err_cap,
                         "TAP-Windows6 adapter '%s' not found (install OpenVPN TAP-Windows6 or specify its GUID)",
                         ifname);
            }
            return NULL;
        }
    }

    char dev_path[256];
    snprintf(dev_path, sizeof(dev_path), "\\\\.\\Global\\%s.tap", guid);
    HANDLE h = CreateFileA(dev_path,
                           GENERIC_READ | GENERIC_WRITE,
                           0UL,
                           NULL,
                           OPEN_EXISTING,
                           FILE_ATTRIBUTE_SYSTEM | FILE_FLAG_OVERLAPPED,
                           NULL);
    if (h == INVALID_HANDLE_VALUE) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "CreateFileA(%s) failed (Win32 error %lu)",
                     dev_path, (unsigned long)GetLastError());
        }
        return NULL;
    }

    ULONG media_status = 1UL;
    DWORD ioctl_len = 0UL;
    if (!DeviceIoControl(h, TAP_WIN_IOCTL_SET_MEDIA_STATUS,
                         &media_status, (DWORD)sizeof(media_status),
                         &media_status, (DWORD)sizeof(media_status),
                         &ioctl_len, NULL)) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap,
                     "TAP_WIN_IOCTL_SET_MEDIA_STATUS failed for '%s' (Win32 error %lu)",
                     friendly, (unsigned long)GetLastError());
        }
        (void)CloseHandle(h);
        return NULL;
    }

    HANDLE rx_ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    HANDLE tx_ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!rx_ev || !tx_ev) {
        if (rx_ev) {
            (void)CloseHandle(rx_ev);
        }
        if (tx_ev) {
            (void)CloseHandle(tx_ev);
        }
        (void)CloseHandle(h);
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "failed to create overlapped I/O events for TAP-Windows");
        }
        return NULL;
    }

    EthTapWin *t = (EthTapWin *)calloc(1U, sizeof(*t));
    if (!t) {
        (void)CloseHandle(rx_ev);
        (void)CloseHandle(tx_ev);
        (void)CloseHandle(h);
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "out of memory allocating EthTapWin");
        }
        return NULL;
    }

    t->handle   = h;
    t->rx_event = rx_ev;
    t->tx_event = tx_ev;
    snprintf(t->summary, sizeof(t->summary), "tap-win:%.112s", friendly);
    tap_win_arm_rx(t);
    return t;
}

void eth_tap_win_close(EthTapWin *t) {
    if (!t) {
        return;
    }
    if (t->handle != INVALID_HANDLE_VALUE) {
        (void)CancelIo(t->handle);
        (void)CloseHandle(t->handle);
        t->handle = INVALID_HANDLE_VALUE;
    }
    if (t->rx_event) {
        (void)CloseHandle(t->rx_event);
        t->rx_event = NULL;
    }
    if (t->tx_event) {
        (void)CloseHandle(t->tx_event);
        t->tx_event = NULL;
    }
    free(t);
}

void eth_tap_win_callbacks(EthTapWin *t, EthHostCallbacks *out_cb) {
    if (!out_cb) {
        return;
    }
    memset(out_cb, 0, sizeof(*out_cb));
    if (t) {
        out_cb->ctx           = t;
        out_cb->on_tx_frame   = tap_win_on_tx_frame;
        out_cb->poll_rx_frame = tap_win_poll_rx_frame;
    }
}

bool eth_tap_win_has_rx(EthTapWin *t) {
    if (!t || !t->rx_event || !t->rx_pending) {
        return false;
    }
    return WaitForSingleObject(t->rx_event, 0UL) == WAIT_OBJECT_0;
}

const char *eth_tap_win_summary(const EthTapWin *t) {
    return (t && t->summary[0] != '\0') ? t->summary : "tap-win";
}

size_t eth_tap_win_list_adapters(EthIfInfo *out, size_t cap, char *err_buf, size_t err_cap) {
    HKEY hclass = NULL;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, TAP_WIN_ADAPTER_CLASS_KEY,
                      0UL, KEY_READ, &hclass) != ERROR_SUCCESS) {
        if (err_buf && err_cap > 0U) {
            snprintf(err_buf, err_cap, "failed to open Windows network adapter registry key");
        }
        return 0U;
    }

    size_t count = 0U;
    for (DWORD idx = 0UL; count < cap; idx++) {
        char subname[64];
        DWORD sublen = (DWORD)sizeof(subname);
        if (RegEnumKeyExA(hclass, idx, subname, &sublen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) {
            break;
        }

        HKEY hunit = NULL;
        if (RegOpenKeyExA(hclass, subname, 0UL, KEY_READ, &hunit) != ERROR_SUCCESS) {
            continue;
        }

        char comp_id[128];
        char guid[128];
        if (tap_win_read_reg_str(hunit, "ComponentId", comp_id, sizeof(comp_id)) &&
            tap_win_is_tap_component(comp_id) &&
            tap_win_read_reg_str(hunit, "NetCfgInstanceId", guid, sizeof(guid))) {
            char friendly[128];
            friendly[0] = '\0';
            (void)tap_win_lookup_friendly_name(guid, friendly, sizeof(friendly));

            if (out) {
                memset(&out[count], 0, sizeof(out[count]));
                snprintf(out[count].name, sizeof(out[count].name), "%s",
                         friendly[0] != '\0' ? friendly : guid);
                snprintf(out[count].description, sizeof(out[count].description),
                         "TAP-Windows6 (%.120s)", guid);
                out[count].is_loopback = false;
            }
            count++;
        }
        (void)RegCloseKey(hunit);
    }

    (void)RegCloseKey(hclass);
    return count;
}

#else /* !_WIN32 */

struct EthTapWin {
    int unused;
};

EthTapWin *eth_tap_win_open(const char *ifname, char *err_buf, size_t err_cap) {
    (void)ifname;
    if (err_buf && err_cap > 0U) {
        snprintf(err_buf, err_cap, "TAP-Windows is only available on Windows");
    }
    return NULL;
}

void eth_tap_win_close(EthTapWin *t) {
    (void)t;
}

void eth_tap_win_callbacks(EthTapWin *t, EthHostCallbacks *out_cb) {
    (void)t;
    if (out_cb) {
        memset(out_cb, 0, sizeof(*out_cb));
    }
}

bool eth_tap_win_has_rx(EthTapWin *t) {
    (void)t;
    return false;
}

const char *eth_tap_win_summary(const EthTapWin *t) {
    (void)t;
    return "tap-win-unsupported";
}

size_t eth_tap_win_list_adapters(EthIfInfo *out, size_t cap, char *err_buf, size_t err_cap) {
    (void)out;
    (void)cap;
    if (err_buf && err_cap > 0U) {
        snprintf(err_buf, err_cap, "TAP-Windows is only available on Windows");
    }
    return 0U;
}

#endif /* _WIN32 */
