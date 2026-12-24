/*
 * SPDX-License-Identifier: MIT
 *
 * emu_os.h — Header-Only Portable OS Shims (POSIX & Win32/MinGW-w64)
 *
 * Zero SDL dependency so non-GUI unit tests remain independent of SDL3.dll
 * and libwinpthread-1.dll. Pure static inline helpers with zero mutable
 * static storage.
 */

#ifndef EMU_OS_H
#define EMU_OS_H

#if defined(__APPLE__)
#  ifndef _DARWIN_C_SOURCE
#    define _DARWIN_C_SOURCE 1
#  endif
#elif !defined(_WIN32) && !defined(_GNU_SOURCE)
#  ifndef _DEFAULT_SOURCE
#    define _DEFAULT_SOURCE
#  endif
#  if !defined(_POSIX_C_SOURCE) || (_POSIX_C_SOURCE < 200809L)
#    undef _POSIX_C_SOURCE
#    define _POSIX_C_SOURCE 200809L
#  endif
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <winsock2.h>
#  include <windows.h>
#  include <direct.h>
#  include <malloc.h>
#  include <process.h>
#else
#  include <dirent.h>
#  include <dlfcn.h>
#  include <errno.h>
#  if defined(__APPLE__)
#    include <mach-o/dyld.h>
#  endif
#  include <pthread.h>
#  include <sys/mman.h>
#  include <sys/stat.h>
#  include <sys/types.h>
#  include <time.h>
#  include <unistd.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32)
#  define IVORY_CORE_FILENAME "libivory_core.dll"
#  define IVORY_CORE_EXT      ".dll"
#else
#  define IVORY_CORE_FILENAME "libivory_core.so"
#  define IVORY_CORE_EXT      ".so"
#endif

/* -------------------------------------------------------------------------- *
 * Synchronization: EmuMutex, EmuCond, EmuThread                              *
 * -------------------------------------------------------------------------- */

typedef void *(*EmuThreadFn)(void *arg);

#if defined(_WIN32)

typedef struct EmuMutex {
    SRWLOCK lock;
} EmuMutex;

typedef struct EmuCond {
    CONDITION_VARIABLE cv;
} EmuCond;

typedef struct EmuThread {
    HANDLE handle;
    bool   started;
} EmuThread;

typedef struct EmuWinThreadTrampoline {
    EmuThreadFn fn;
    void       *arg;
} EmuWinThreadTrampoline;

static unsigned __stdcall emu_win_thread_trampoline(void *raw) {
    EmuWinThreadTrampoline *tramp = (EmuWinThreadTrampoline *)raw;
    EmuThreadFn fn = tramp->fn;
    void *arg = tramp->arg;
    free(tramp);
    (void)fn(arg);
    return 0U;
}

static inline void emu_mutex_init(EmuMutex *mu) {
    InitializeSRWLock(&mu->lock);
}

static inline void emu_mutex_destroy(EmuMutex *mu) {
    (void)mu;
}

static inline void emu_mutex_lock(EmuMutex *mu) {
    AcquireSRWLockExclusive(&mu->lock);
}

static inline void emu_mutex_unlock(EmuMutex *mu) {
    ReleaseSRWLockExclusive(&mu->lock);
}

static inline void emu_cond_init(EmuCond *cv) {
    InitializeConditionVariable(&cv->cv);
}

static inline void emu_cond_destroy(EmuCond *cv) {
    (void)cv;
}

static inline void emu_cond_signal(EmuCond *cv) {
    WakeConditionVariable(&cv->cv);
}

static inline void emu_cond_broadcast(EmuCond *cv) {
    WakeAllConditionVariable(&cv->cv);
}

static inline void emu_cond_wait(EmuCond *cv, EmuMutex *mu) {
    (void)SleepConditionVariableSRW(&cv->cv, &mu->lock, INFINITE, 0U);
}

static inline bool emu_cond_timedwait_us(EmuCond *cv, EmuMutex *mu, uint64_t timeout_us) {
    uint64_t ms64 = (timeout_us == 0U) ? 0U : ((timeout_us + UINT64_C(999)) / UINT64_C(1000));
    DWORD ms = (ms64 > UINT64_C(0xFFFFFFFE)) ? (DWORD)0xFFFFFFFEU : (DWORD)ms64;
    return SleepConditionVariableSRW(&cv->cv, &mu->lock, ms, 0U) != 0;
}

static inline bool emu_thread_create(EmuThread *t, EmuThreadFn fn, void *arg) {
    if (!t || !fn) {
        return false;
    }
    t->handle = NULL;
    t->started = false;
    EmuWinThreadTrampoline *tramp = (EmuWinThreadTrampoline *)malloc(sizeof(*tramp));
    if (!tramp) {
        return false;
    }
    tramp->fn = fn;
    tramp->arg = arg;
    uintptr_t h = _beginthreadex(NULL, 0U, emu_win_thread_trampoline, tramp, 0U, NULL);
    if (h == 0U) {
        free(tramp);
        return false;
    }
    t->handle = (HANDLE)h;
    t->started = true;
    return true;
}

static inline void emu_thread_join(EmuThread *t) {
    if (!t || !t->started || !t->handle) {
        return;
    }
    (void)WaitForSingleObject(t->handle, INFINITE);
    (void)CloseHandle(t->handle);
    t->handle = NULL;
    t->started = false;
}

#else /* POSIX */

typedef struct EmuMutex {
    pthread_mutex_t m;
} EmuMutex;

typedef struct EmuCond {
    pthread_cond_t c;
} EmuCond;

typedef struct EmuThread {
    pthread_t handle;
    bool      started;
} EmuThread;

static inline void emu_mutex_init(EmuMutex *mu) {
    (void)pthread_mutex_init(&mu->m, NULL);
}

static inline void emu_mutex_destroy(EmuMutex *mu) {
    (void)pthread_mutex_destroy(&mu->m);
}

static inline void emu_mutex_lock(EmuMutex *mu) {
    (void)pthread_mutex_lock(&mu->m);
}

static inline void emu_mutex_unlock(EmuMutex *mu) {
    (void)pthread_mutex_unlock(&mu->m);
}

static inline void emu_cond_init(EmuCond *cv) {
#if defined(__APPLE__)
    (void)pthread_cond_init(&cv->c, NULL);
#else
    pthread_condattr_t attr;
    (void)pthread_condattr_init(&attr);
    (void)pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    (void)pthread_cond_init(&cv->c, &attr);
    (void)pthread_condattr_destroy(&attr);
#endif
}

static inline void emu_cond_destroy(EmuCond *cv) {
    (void)pthread_cond_destroy(&cv->c);
}

static inline void emu_cond_signal(EmuCond *cv) {
    (void)pthread_cond_signal(&cv->c);
}

static inline void emu_cond_broadcast(EmuCond *cv) {
    (void)pthread_cond_broadcast(&cv->c);
}

static inline void emu_cond_wait(EmuCond *cv, EmuMutex *mu) {
    (void)pthread_cond_wait(&cv->c, &mu->m);
}

static inline bool emu_cond_timedwait_us(EmuCond *cv, EmuMutex *mu, uint64_t timeout_us) {
#if defined(__APPLE__)
    struct timespec rel_ts;
    rel_ts.tv_sec = (time_t)(timeout_us / UINT64_C(1000000));
    rel_ts.tv_nsec = (long)((timeout_us % UINT64_C(1000000)) * UINT64_C(1000));
    return pthread_cond_timedwait_relative_np(&cv->c, &mu->m, &rel_ts) == 0;
#else
    struct timespec ts;
    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t ns = (uint64_t)ts.tv_nsec + timeout_us * UINT64_C(1000);
    ts.tv_sec += (time_t)(ns / UINT64_C(1000000000));
    ts.tv_nsec = (long)(ns % UINT64_C(1000000000));
    return pthread_cond_timedwait(&cv->c, &mu->m, &ts) == 0;
#endif
}

static inline bool emu_thread_create(EmuThread *t, EmuThreadFn fn, void *arg) {
    if (!t || !fn) {
        return false;
    }
    t->started = false;
    if (pthread_create(&t->handle, NULL, fn, arg) != 0) {
        return false;
    }
    t->started = true;
    return true;
}

static inline void emu_thread_join(EmuThread *t) {
    if (!t || !t->started) {
        return;
    }
    (void)pthread_join(t->handle, NULL);
    t->started = false;
}

#endif

/* -------------------------------------------------------------------------- *
 * Aligned Allocation & Memory Locking                                        *
 * -------------------------------------------------------------------------- */

static inline void *emu_aligned_alloc(size_t align, size_t sz) {
    if (sz == 0U || align < sizeof(void *)) {
        return NULL;
    }
#if defined(_WIN32)
    void *p = _aligned_malloc(sz, align);
    if (p) {
        memset(p, 0, sz);
    }
    return p;
#else
    void *p = NULL;
    if (posix_memalign(&p, align, sz) != 0 || !p) {
        return NULL;
    }
    memset(p, 0, sz);
    return p;
#endif
}

static inline void emu_aligned_free(void *p) {
    if (!p) {
        return;
    }
#if defined(_WIN32)
    _aligned_free(p);
#else
    free(p);
#endif
}

static inline bool emu_mlock(const void *p, size_t sz) {
    if (!p || sz == 0U) {
        return false;
    }
#if defined(_WIN32)
    return VirtualLock((LPVOID)(uintptr_t)p, (SIZE_T)sz) != 0;
#else
    return mlock(p, sz) == 0;
#endif
}

static inline bool emu_munlock(const void *p, size_t sz) {
    if (!p || sz == 0U) {
        return false;
    }
#if defined(_WIN32)
    return VirtualUnlock((LPVOID)(uintptr_t)p, (SIZE_T)sz) != 0;
#else
    return munlock(p, sz) == 0;
#endif
}

/* -------------------------------------------------------------------------- *
 * Sparse Demand-Zero Virtual Memory Backing (mmap / VirtualAlloc)            *
 * -------------------------------------------------------------------------- */

#if !defined(_WIN32)
#  if defined(MAP_ANONYMOUS)
#    define EMU_SPARSE_MAP_ANON MAP_ANONYMOUS
#  elif defined(MAP_ANON)
#    define EMU_SPARSE_MAP_ANON MAP_ANON
#  endif
#endif

static inline void *emu_sparse_alloc(size_t bytes) {
    if (bytes == 0U) {
        return NULL;
    }
#if defined(_WIN32)
    return VirtualAlloc(NULL, (SIZE_T)bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#elif defined(EMU_SPARSE_MAP_ANON)
    int flags = MAP_PRIVATE | EMU_SPARSE_MAP_ANON;
#  if defined(MAP_NORESERVE)
    flags |= MAP_NORESERVE;
#  endif
    void *p = mmap(NULL, bytes, PROT_READ | PROT_WRITE, flags, -1, 0);
    return (p == MAP_FAILED) ? NULL : p;
#else
    return calloc(1U, bytes);
#endif
}

static inline void emu_sparse_free(void *ptr, size_t bytes) {
    if (!ptr || bytes == 0U) {
        return;
    }
#if defined(_WIN32)
    (void)bytes;
    (void)VirtualFree(ptr, 0U, MEM_RELEASE);
#elif defined(EMU_SPARSE_MAP_ANON)
    (void)munmap(ptr, bytes);
#else
    (void)bytes;
    free(ptr);
#endif
}

static inline void emu_sparse_zero(void *ptr, size_t bytes) {
    if (!ptr || bytes == 0U) {
        return;
    }
#if defined(_WIN32)
    if (VirtualFree(ptr, (SIZE_T)bytes, MEM_DECOMMIT) != 0) {
        if (VirtualAlloc(ptr, (SIZE_T)bytes, MEM_COMMIT, PAGE_READWRITE) != NULL) {
            return;
        }
    }
    memset(ptr, 0, bytes);
#elif defined(EMU_SPARSE_MAP_ANON) && defined(__linux__) && defined(MADV_DONTNEED)
    if (madvise(ptr, bytes, MADV_DONTNEED) != 0) {
        memset(ptr, 0, bytes);
    }
#else
    memset(ptr, 0, bytes);
#endif
}

/* -------------------------------------------------------------------------- *
 * Monotonic Clock, Sleep, Process ID & Path Helpers                          *
 * -------------------------------------------------------------------------- */

static inline uint64_t emu_mono_ns(void) {
#if defined(_WIN32)
    LARGE_INTEGER freq;
    LARGE_INTEGER cnt;
    if (!QueryPerformanceFrequency(&freq) || freq.QuadPart <= 0 ||
        !QueryPerformanceCounter(&cnt)) {
        return 0U;
    }
    uint64_t f = (uint64_t)freq.QuadPart;
    uint64_t c = (uint64_t)cnt.QuadPart;
    uint64_t sec = c / f;
    uint64_t rem = c % f;
    return sec * UINT64_C(1000000000) + (rem * UINT64_C(1000000000)) / f;
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0U;
    }
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
#endif
}

static inline void emu_sleep_us(uint32_t us) {
#if defined(_WIN32)
    Sleep((us >= 1000U) ? (DWORD)(us / 1000U) : (DWORD)1U);
#else
    struct timespec ts;
    ts.tv_sec = (time_t)(us / 1000000U);
    ts.tv_nsec = (long)((us % 1000000U) * 1000U);
    (void)nanosleep(&ts, NULL);
#endif
}

static inline uint32_t emu_pid(void) {
#if defined(_WIN32)
    return (uint32_t)GetCurrentProcessId();
#else
    return (uint32_t)getpid();
#endif
}

static inline bool emu_exe_dir(char *buf, size_t cap) {
    if (!buf || cap < 2U) {
        return false;
    }
#if defined(_WIN32)
    DWORD len = GetModuleFileNameA(NULL, buf, (DWORD)cap);
    if (len == 0U || (size_t)len >= cap) {
        buf[0] = '\0';
        return false;
    }
    buf[len] = '\0';
    char *sep = NULL;
    for (char *p = buf; *p != '\0'; p++) {
        if (*p == '\\' || *p == '/') {
            sep = p;
        }
    }
    if (!sep) {
        buf[0] = '.';
        buf[1] = '\0';
        return true;
    }
    if (sep == buf || (sep == buf + 2 && buf[1] == ':')) {
        sep[1] = '\0';
    } else {
        *sep = '\0';
    }
    return true;
#elif defined(__APPLE__)
    uint32_t sz = (cap > (size_t)UINT32_MAX) ? UINT32_MAX : (uint32_t)cap;
    if (_NSGetExecutablePath(buf, &sz) != 0) {
        buf[0] = '\0';
        return false;
    }
    buf[cap - 1U] = '\0';
    char *slash = strrchr(buf, '/');
    if (!slash) {
        buf[0] = '.';
        buf[1] = '\0';
        return true;
    }
    if (slash == buf) {
        slash[1] = '\0';
    } else {
        *slash = '\0';
    }
    return true;
#else
    ssize_t len = readlink("/proc/self/exe", buf, cap - 1U);
    if (len <= 0 || (size_t)len >= cap) {
        buf[0] = '\0';
        return false;
    }
    buf[len] = '\0';
    char *slash = strrchr(buf, '/');
    if (!slash) {
        buf[0] = '.';
        buf[1] = '\0';
        return true;
    }
    if (slash == buf) {
        slash[1] = '\0';
    } else {
        *slash = '\0';
    }
    return true;
#endif
}

static inline bool emu_temp_dir(char *buf, size_t cap) {
    if (!buf || cap < 2U) {
        return false;
    }
#if defined(_WIN32)
    DWORD len = GetTempPathA((DWORD)cap, buf);
    if (len == 0U || (size_t)len >= cap) {
        buf[0] = '\0';
        return false;
    }
    buf[len] = '\0';
    while (len > 1U && (buf[len - 1U] == '\\' || buf[len - 1U] == '/')) {
        if (len == 3U && buf[1] == ':') {
            break;
        }
        buf[--len] = '\0';
    }
    return true;
#else
    const char *tmp = getenv("TMPDIR");
    if (!tmp || tmp[0] == '\0') {
        tmp = "/tmp";
    }
    size_t len = strlen(tmp);
    if (len >= cap) {
        buf[0] = '\0';
        return false;
    }
    memcpy(buf, tmp, len + 1U);
    while (len > 1U && buf[len - 1U] == '/') {
        buf[--len] = '\0';
    }
    return true;
#endif
}

static inline bool emu_unlink_file(const char *path) {
    if (!path || path[0] == '\0') {
        return false;
    }
#if defined(_WIN32)
    return DeleteFileA(path) != 0;
#else
    return unlink(path) == 0;
#endif
}

static inline bool emu_os_mkdir_one(const char *dir) {
    if (!dir || dir[0] == '\0') {
        return true;
    }
#if defined(_WIN32)
    if (_mkdir(dir) == 0 || errno == EEXIST) {
        return true;
    }
    DWORD attr = GetFileAttributesA(dir);
    return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0U);
#else
    if (mkdir(dir, 0755) == 0 || errno == EEXIST) {
        return true;
    }
    struct stat st;
    return (stat(dir, &st) == 0) && S_ISDIR(st.st_mode);
#endif
}

static inline bool emu_os_mkdir_p(const char *dir) {
    if (!dir || dir[0] == '\0') {
        return true;
    }
    char buf[1024];
    size_t len = strlen(dir);
    if (len >= sizeof(buf)) {
        return false;
    }
    memcpy(buf, dir, len + 1U);
    while (len > 1U && (buf[len - 1U] == '/' || buf[len - 1U] == '\\')) {
        if (len == 3U && buf[1] == ':') {
            break;
        }
        buf[--len] = '\0';
    }
    size_t start = 0U;
    if (buf[0] == '/' || buf[0] == '\\') {
        start = 1U;
    } else if (len >= 2U && buf[1] == ':') {
        start = (len >= 3U && (buf[2] == '/' || buf[2] == '\\')) ? 3U : 2U;
    }
    for (size_t i = start; i < len; i++) {
        if (buf[i] == '/' || buf[i] == '\\') {
            char saved = buf[i];
            buf[i] = '\0';
            if (buf[0] != '\0' && !emu_os_mkdir_one(buf)) {
                buf[i] = saved;
                return false;
            }
            buf[i] = saved;
        }
    }
    return emu_os_mkdir_one(buf);
}

static inline bool emu_os_user_config_dir(char *buf, size_t cap) {
    if (!buf || cap < 2U) {
        return false;
    }
    buf[0] = '\0';
#if defined(_WIN32)
    const char *appdata = getenv("APPDATA");
    if (appdata && appdata[0] != '\0') {
        int n = snprintf(buf, cap, "%.*s\\ivory-xl1200",
                         (int)(cap > 20U ? cap - 20U : 0U), appdata);
        return (n > 0 && (size_t)n < cap);
    }
    const char *profile = getenv("USERPROFILE");
    if (profile && profile[0] != '\0') {
        int n = snprintf(buf, cap, "%.*s\\.config\\ivory-xl1200",
                         (int)(cap > 28U ? cap - 28U : 0U), profile);
        return (n > 0 && (size_t)n < cap);
    }
#elif defined(__APPLE__)
    const char *home = getenv("HOME");
    if (home && home[0] != '\0') {
        int n = snprintf(buf, cap, "%.*s/Library/Application Support/ivory-xl1200",
                         (int)(cap > 52U ? cap - 52U : 0U), home);
        return (n > 0 && (size_t)n < cap);
    }
#else
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && xdg[0] != '\0') {
        int n = snprintf(buf, cap, "%.*s/ivory-xl1200",
                         (int)(cap > 20U ? cap - 20U : 0U), xdg);
        return (n > 0 && (size_t)n < cap);
    }
    const char *home = getenv("HOME");
    if (home && home[0] != '\0') {
        int n = snprintf(buf, cap, "%.*s/.config/ivory-xl1200",
                         (int)(cap > 28U ? cap - 28U : 0U), home);
        return (n > 0 && (size_t)n < cap);
    }
#endif
    return false;
}

static inline bool emu_os_prefs_default_path(char *buf, size_t cap) {
    if (!buf || cap < 2U) {
        return false;
    }
    buf[0] = '\0';
    const char *env_override = getenv("IVORY_PREFS_PATH");
    if (env_override && env_override[0] != '\0') {
        size_t elen = strlen(env_override);
        if (elen >= cap) {
            return false;
        }
        memcpy(buf, env_override, elen + 1U);
        return true;
    }
    char dir[1024];
    if (emu_os_user_config_dir(dir, sizeof(dir))) {
#if defined(_WIN32)
        int n = snprintf(buf, cap, "%.*s\\prefs.scm",
                         (int)(cap > 16U ? cap - 16U : 0U), dir);
#else
        int n = snprintf(buf, cap, "%.*s/prefs.scm",
                         (int)(cap > 16U ? cap - 16U : 0U), dir);
#endif
        return (n > 0 && (size_t)n < cap);
    }
    if (cap < sizeof("prefs.scm")) {
        return false;
    }
    memcpy(buf, "prefs.scm", sizeof("prefs.scm"));
    return true;
}

static inline int emu_os_str_cmp_ptr(const void *a, const void *b) {
    const char *const *sa = (const char *const *)a;
    const char *const *sb = (const char *const *)b;
    return strcmp(*sa, *sb);
}

static inline void emu_os_list_dir_free(char **names, size_t count) {
    if (!names) {
        return;
    }
    for (size_t i = 0U; i < count; i++) {
        free(names[i]);
    }
    free(names);
}

static inline bool emu_os_list_dir(const char *dir, char ***out_names, size_t *out_count) {
    if (out_names) {
        *out_names = NULL;
    }
    if (out_count) {
        *out_count = 0U;
    }
    if (!dir || dir[0] == '\0' || !out_names || !out_count) {
        return false;
    }

    char **items = NULL;
    size_t count = 0U;
    size_t cap = 0U;

#if defined(_WIN32)
    char pattern[1024];
    size_t dlen = strlen(dir);
    if (dlen + 3U >= sizeof(pattern)) {
        return false;
    }
    int pn = snprintf(pattern, sizeof(pattern), "%s%s*",
                      dir, (dlen > 0U && (dir[dlen - 1U] == '\\' || dir[dlen - 1U] == '/')) ? "" : "\\");
    if (pn <= 0 || (size_t)pn >= sizeof(pattern)) {
        return false;
    }
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    do {
        const char *name = fd.cFileName;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
            continue;
        }
        size_t nlen = strlen(name);
        char *dup = (char *)malloc(nlen + 1U);
        if (!dup) {
            FindClose(h);
            emu_os_list_dir_free(items, count);
            return false;
        }
        memcpy(dup, name, nlen + 1U);
        if (count == cap) {
            size_t ncap = cap ? (cap * 2U) : 16U;
            char **ni = (char **)realloc(items, ncap * sizeof(*ni));
            if (!ni) {
                free(dup);
                FindClose(h);
                emu_os_list_dir_free(items, count);
                return false;
            }
            items = ni;
            cap = ncap;
        }
        items[count++] = dup;
    } while (FindNextFileA(h, &fd) != 0);
    FindClose(h);
#else
    DIR *dp = opendir(dir);
    if (!dp) {
        return false;
    }
    struct dirent *ent;
    while ((ent = readdir(dp)) != NULL) {
        const char *name = ent->d_name;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
            continue;
        }
        size_t nlen = strlen(name);
        char *dup = (char *)malloc(nlen + 1U);
        if (!dup) {
            closedir(dp);
            emu_os_list_dir_free(items, count);
            return false;
        }
        memcpy(dup, name, nlen + 1U);
        if (count == cap) {
            size_t ncap = cap ? (cap * 2U) : 16U;
            char **ni = (char **)realloc(items, ncap * sizeof(*ni));
            if (!ni) {
                free(dup);
                closedir(dp);
                emu_os_list_dir_free(items, count);
                return false;
            }
            items = ni;
            cap = ncap;
        }
        items[count++] = dup;
    }
    closedir(dp);
#endif

    if (count > 1U) {
        qsort(items, count, sizeof(*items), emu_os_str_cmp_ptr);
    }
    *out_names = items;
    *out_count = count;
    return true;
}

/* -------------------------------------------------------------------------- *
 * Dynamic Library Loader (dlopen / LoadLibraryA)                             *
 * -------------------------------------------------------------------------- */

static inline void *emu_dlopen(const char *path) {
    if (!path || path[0] == '\0') {
        return NULL;
    }
#if defined(_WIN32)
    UINT old_mode = SetErrorMode(SEM_FAILCRITICALERRORS);
    HMODULE h = LoadLibraryA(path);
    (void)SetErrorMode(old_mode);
    return (void *)h;
#else
    return dlopen(path, RTLD_NOW | RTLD_LOCAL);
#endif
}

static inline void *emu_dlsym(void *handle, const char *sym) {
    if (!handle || !sym) {
        return NULL;
    }
#if defined(_WIN32)
    return (void *)(uintptr_t)GetProcAddress((HMODULE)handle, sym);
#else
    return dlsym(handle, sym);
#endif
}

static inline void emu_dlclose(void *handle) {
    if (!handle) {
        return;
    }
#if defined(_WIN32)
    (void)FreeLibrary((HMODULE)handle);
#else
    (void)dlclose(handle);
#endif
}

static inline void emu_dlerror_str(char *buf, size_t cap) {
    if (!buf || cap == 0U) {
        return;
    }
#if defined(_WIN32)
    DWORD err = GetLastError();
    DWORD n = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             NULL, err, 0U, buf, (DWORD)cap, NULL);
    if (n == 0U) {
        snprintf(buf, cap, "Win32 error %lu", (unsigned long)err);
    } else {
        while (n > 0U && (buf[n - 1U] == '\r' || buf[n - 1U] == '\n')) {
            buf[--n] = '\0';
        }
    }
#else
    const char *msg = dlerror();
    snprintf(buf, cap, "%s", msg ? msg : "unknown dlerror");
#endif
}

/* -------------------------------------------------------------------------- *
 * Strict W^X JIT Executable Memory Helpers (NEVER allocates RWX!)            *
 * -------------------------------------------------------------------------- */

static inline void *emu_os_jit_reserve(size_t bytes) {
    if (bytes == 0U) {
        return NULL;
    }
#if defined(_WIN32)
    return VirtualAlloc(NULL, (SIZE_T)bytes, MEM_RESERVE, PAGE_NOACCESS);
#elif defined(EMU_SPARSE_MAP_ANON)
    void *p = mmap(NULL, bytes, PROT_NONE, MAP_PRIVATE | EMU_SPARSE_MAP_ANON, -1, 0);
    return (p == MAP_FAILED) ? NULL : p;
#else
    return NULL;
#endif
}

static inline bool emu_os_jit_commit_rw(void *page, size_t bytes) {
    if (!page || bytes == 0U) {
        return false;
    }
#if defined(_WIN32)
    return VirtualAlloc(page, (SIZE_T)bytes, MEM_COMMIT, PAGE_READWRITE) != NULL;
#elif defined(EMU_SPARSE_MAP_ANON)
    return mprotect(page, bytes, PROT_READ | PROT_WRITE) == 0;
#else
    return false;
#endif
}

static inline bool emu_os_jit_protect_rx(void *page, size_t bytes) {
    if (!page || bytes == 0U) {
        return false;
    }
#if defined(_WIN32)
    DWORD old_prot = 0U;
    if (VirtualProtect(page, (SIZE_T)bytes, PAGE_EXECUTE_READ, &old_prot) == 0) {
        return false;
    }
    (void)FlushInstructionCache(GetCurrentProcess(), page, (SIZE_T)bytes);
    return true;
#elif defined(EMU_SPARSE_MAP_ANON)
    if (mprotect(page, bytes, PROT_READ | PROT_EXEC) != 0) {
        return false;
    }
#  if defined(__GNUC__) || defined(__clang__)
    __builtin___clear_cache((char *)page, (char *)page + bytes);
#  endif
    return true;
#else
    return false;
#endif
}

static inline bool emu_os_jit_protect_rw(void *page, size_t bytes) {
    if (!page || bytes == 0U) {
        return false;
    }
#if defined(_WIN32)
    DWORD old_prot = 0U;
    return VirtualProtect(page, (SIZE_T)bytes, PAGE_READWRITE, &old_prot) != 0;
#elif defined(EMU_SPARSE_MAP_ANON)
    return mprotect(page, bytes, PROT_READ | PROT_WRITE) == 0;
#else
    return false;
#endif
}

static inline void emu_os_jit_advise_hugepage(void *base, size_t bytes) {
    if (!base || bytes == 0U) {
        return;
    }
#if defined(__linux__) && defined(MADV_HUGEPAGE)
    (void)madvise(base, bytes, MADV_HUGEPAGE);
#else
    (void)base;
    (void)bytes;
#endif
}

static inline void emu_os_jit_release(void *base, size_t bytes) {
    if (!base || bytes == 0U) {
        return;
    }
#if defined(_WIN32)
    (void)bytes;
    (void)VirtualFree(base, 0U, MEM_RELEASE);
#elif defined(EMU_SPARSE_MAP_ANON)
    (void)munmap(base, bytes);
#else
    (void)base;
    (void)bytes;
#endif
}

/* -------------------------------------------------------------------------- *
 * Idempotent Winsock2 Initialization                                         *
 * -------------------------------------------------------------------------- */

static inline bool emu_winsock_init(void) {
#if defined(_WIN32)
    WSADATA wsa;
    return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
#else
    return true;
#endif
}

#ifdef __cplusplus
}
#endif

#endif /* EMU_OS_H */
