# Vendored s7 Scheme

- **Upstream Repository**: https://cm-gitlab.stanford.edu/bil/s7
- **Files**:
  - `s7.h` (`https://cm-gitlab.stanford.edu/bil/s7/-/raw/master/s7.h`)
  - `s7.c` (`https://cm-gitlab.stanford.edu/bil/s7/-/raw/master/s7.c`)
- **Version**: s7 11.9 (16-Nov-2026)
- **Fetch Date**: 2026-11-27
- **License**: 0-BSD (Zero-Clause BSD)
- **Build Configuration**: Compiled into host shell only (`SHELL_OBJS` / `vendor/s7.o`) with
  `-std=c11 -O2 -g -DWITH_MAIN=0 -DWITH_C_LOADER=0 -DDISABLE_DEPRECATED=1`.
- **Local MinGW-w64 Patch**: Guarded `<pthread.h>` and `init_lock` (`pthread_mutex_t`)
  in `s7.c` with `#if !_MSC_VER && !defined(_WIN32)` (preserving `setlocale(LC_NUMERIC, "C");`)
  because `s7` runs strictly single-threaded on the Main Thread and MinGW-w64 builds avoid
  `libwinpthread-1.dll` dependency.
