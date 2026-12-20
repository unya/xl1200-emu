# Broader CPU/OS Portability, Acceleration Tiers & Release CI Plan

> **Status: `[PARTIAL]` (Tier 2, Priority #2)** — **Completed baseline**: Linux x86-64 + self-contained Linux bundle (`nix build .#default .#linux-bundle`), Windows MinGW-w64 cross-builds on `nixos-26.11` (`pkgsCross.mingw-msvcrt-x86_64`, `nix build .#windows`) + Wine 11 (`22/22` unit suites including `test_diff_lockstep`), GitHub Actions **macOS CI** (`.github/workflows/macos-ci.yml`: Apple Silicon `arm64` + Intel `x86_64`, Clang, Mach-O `otool -L`/`nm -gU` hygiene checks, `SO_NOSIGPIPE` guard), and tag-triggered multi-platform **Release CI** (`.github/workflows/release.yml` + `.#boot-prom` + `scripts/stage-release-extras.sh` + `scripts/bundle-macos-dylibs.sh` producing unpack-and-run Linux `.tar.gz`/`.run`, Windows `.zip`, and macOS `arm64`/`x86_64` `.tar.gz` bundles). **Remaining planned work**: generic x86-64 fast assembly tier (`x64_asm`), ARM64 (`aarch64`) Linux CI & optional NEON/ASM loop, and Mach-O x86-64 assembly on Intel macOS. Builds on [`docs/plans/cpu-acceleration-plan.md`](cpu-acceleration-plan.md) and [`docs/emulator/core-and-acceleration.md`](../emulator/core-and-acceleration.md); see [`docs/ROADMAP.md`](../ROADMAP.md) for overall sequencing.

**Target Emulator:** C11 XL1200 Emulator (`emu/`)  
**Priority Ordering Inside This Plan:**
1. **Primary (Phase 1)**: Generic x86-64 fast assembly tier (for non-AVX-512 Intel/AMD CPUs) + automated Linux, Windows & macOS Release CI (`Release CI` **`[DONE]`**).
2. **Second Tier (Phase 2)**: ARM64 (`aarch64` Linux) native builds, CI, and optional NEON/ARM64 assembly fast loop.
3. **Completed CI / Remaining Mach-O ASM (Phase 3)**: macOS Apple Silicon (`arm64`) & Intel (`x86_64`) CI + self-contained `.tar.gz` bundling (**`[DONE]`**); optional Intel `x86_64-darwin` Mach-O ASM and `.app` wrapper remain future enhancements.

---

## 1. Executive Summary & Motivation

Currently, `ISA_MODE=runtime` selects between:
- **Tier 0 (`portable`)**: Pure C11/GNU C computed-goto engine (~65–73 MIPS on Zen 4; runs on every 64-bit little-endian CPU).
- **Tier 1 / Tier 2 (`avx512_c` / `avx512`)**: Zen 4 AVX-512 page decoder/PHT + OS-independent SysV/Win64 hot assembly loop (`emu/src/cpu_zen4_loop.S`, ~150 MIPS on AMD Zen 4).

However, **most beta testers on Intel 12th–14th Gen (Alder/Raptor/Arrow Lake), AMD Zen 1–3, or laptops without AVX-512 fall straight back to Tier 0 (~65 MIPS)** even though `cpu_zen4_loop.S` itself uses **zero `ZMM` registers** inside its hot threaded loop (only baseline x86-64 GPRs + `BMI1/2` `rorx`/`bzhi`)!

This plan unlocks fast execution for the vast majority of desktop CPUs, automates Linux & Windows release bundles, charts a second-tier `aarch64` path, and records concrete macOS requirements without over-investing prematurely.

```mermaid
flowchart LR
    CPUID["Stateless Runtime Dispatch<br/>ivory_host_select_tier()"]
    T0["Tier 0: portable64<br/>Pure C11/GNU C threaded<br/>(All 64-bit LE arches)"]
    TX["Tier 1B (NEW): x64_asm<br/>Baseline x86-64 / BMI2 ASM<br/>(Intel 12th-14th, Zen 1-3, MBP)"]
    TZ["Tier 2: avx512 (Existing)<br/>Zen 4 ASM + AVX-512 VBMI/PHT"]
    TA["Tier 2A (Second Tier): arm64_asm<br/>ARM64 31-GPR Loop + NEON Decode"]

    CPUID --> T0
    CPUID -->|"x86_64 (no AVX-512)"| TX
    CPUID -->|"x86_64 + AVX-512 VBMI"| TZ
    CPUID -->|"aarch64"| TA
```

---

## 2. Phase 1 (Primary): Generic x86-64 Fast Assembly Tier & Linux/Windows Release CI

### 2.1 Generic x86-64 Threaded Assembly Tier (`TIER_X64_ASM`)
- **Key Insight**: [`emu/src/cpu_zen4_loop.S`](../../emu/src/cpu_zen4_loop.S) already pins all hot Ivory CPU state in universal SysV + Win64 callee-saved GPRs (`%rbx`, `%rbp`, `%r12..%r15`) and uses zero `XMM`/`ZMM` registers! The *only* AVX-512/Zen-4-specific dependency is:
  1. `BMI2` instructions (`rorx`, `bzhi`, `shrx`) — easily gated or replaced with standard `shr`/`and` shifts in a baseline `x86-64-v2` / `x86-64` build variant (or shared `.S` macro `#ifdef IVORY_ASM_BMI2`), and
  2. Calling the scalar `ivory_decode_page_scalar()` / 15-op `ivory_pht_hash()` instead of `cpu_zen4_avx512.c` when `AVX512_VBMI` is absent.
- **Expected Result**: **~120–140+ MIPS (~2× speedup over Tier 0)** on Intel Core 12th–14th gen, AMD Zen 1–3, and Intel macOS machines with ~30 lines of macro gating in `cpu_zen4_loop.S` (renamed/aliased cleanly or compiled twice with `-DIVORY_ASM_GENERIC_X64` into `cpu_x64_loop.o`), zero ABI changes, and zero new `.data`/`.bss`.
- **Runtime Override**: Extend `IVORY_ACCEL=auto|portable|x64_asm|avx512_c|avx512` for deterministic lockstep A/B testing on any x86-64 host.

### 2.2 Automated Multi-Platform CI & Release Pipeline (`[DONE]`)
Implemented in [`.github/workflows/release.yml`](../../.github/workflows/release.yml) (tag-triggered `v[0-9]+.*` + manual `workflow_dispatch`), [`.github/workflows/macos-ci.yml`](../../.github/workflows/macos-ci.yml) (push/PR on `emu/**`), [`flake.nix`](../../flake.nix) (`.#boot-prom`, `.#default`, `.#windows`, `.#linux-bundle`, `.#site`), [`scripts/stage-release-extras.sh`](../../scripts/stage-release-extras.sh), and [`scripts/bundle-macos-dylibs.sh`](../../scripts/bundle-macos-dylibs.sh):

| Job | Runner / Environment | Steps & Artifacts |
| :--- | :--- | :--- |
| **`boot-prom`** | `ubuntu-24.04` + SBCL (`nix build .#boot-prom`) | `make -C prom prom overlay check-diag` verifying `custom-rom.dump`, split `115988`/`115989`, `custom-diag.flod`, and `emu/tests/fixtures/diag-prom.dump` parity. |
| **`linux-bundle`** | `ubuntu-24.04` + Nix (`nix develop` / `nix build .#linux-bundle`) | `make -C emu all test` (22/22 suites, incl. `test_diff_lockstep`; ROM-optional exit `77` = SKIP); ELF hygiene (`readelf -WS` 0 `.data`/`.bss`, `nm -D` sole export `ivory_core_get_api`, `GNU_STACK RW`, `SDL_DECOUPLED=OK`); smoke-tests unpacked bundle from `/tmp`; publishes `ivory-xl1200-<ver>-linux-amd64.tar.gz` + `.run` (zero FUSE). |
| **`windows`** | `windows-latest` MSYS2 `MINGW64` (and local Nix `.#mingw` / `nix build .#windows` + Wine 11) | `make -C emu TARGET_OS=windows all dist-win test` (22/22 `.exe` suites); stages unpack-and-run bundle via `scripts/stage-release-extras.sh`; publishes `ivory-xl1200-<ver>-windows-x86_64.zip`. |
| **`macos`** | `macos-15` (`arm64`) & `macos-15-intel` (`x86_64`) + Homebrew (`SDL3`, `libslirp`) | `make -C emu CC=clang all tests-build test` (22/22 suites); Mach-O hygiene (`otool -L` zero SDL3/slirp/glib in `libivory_core.so`, `nm -gU` sole export `_ivory_core_get_api`); bundles dylibs via `scripts/bundle-macos-dylibs.sh` (`@rpath`/`@executable_path/lib`, zero `/opt/homebrew`/`/usr/local` refs, ad-hoc `codesign`); smoke-tests from `/tmp`; publishes `ivory-xl1200-<ver>-macos-{arm64,x86_64}.tar.gz`. |
| **`publish-release`** | `ubuntu-24.04` (on `refs/tags/v*`) | Collects all platform archives, generates `SHA256SUMS.txt`, and publishes the GitHub Release. |
| **Differential Lockstep Gate** | `test_diff_lockstep` + `test_cpu_core` + `test_snapshot_reload` | Runs the clean-room Diagnostic PROM (`emu/tests/fixtures/diag-prom.dump`) in parallel across C single-step, `PORTABLE64`, `AVX512_C`, and ASM tiers with COW-rewind single-step bisection. |

---

## 3. Phase 2 (Second Tier): ARM64 (`aarch64`) Linux Support & Acceleration

ARM64 (`aarch64`) is an important second-tier target (ARM64 Linux servers, SBCs, and ARM64 laptops/VMs):

1. **Stage 2a — Native `aarch64-linux` Build & CI (`ISA_MODE=portable` / `runtime`)**:
   - Audit `emu/Makefile` so `uname -m` = `aarch64` / `arm64` cleanly skips x86-64 ASM/AVX-512 objects under `ISA_MODE=runtime` and compiles Tier 0 (`portable64`) with `-std=c11 -Wall -Wextra -Werror`.
   - Verify `emu/include/ivory_hw.h` (`_Static_assert` little-endian bitfields, `sizeof(IvoryCpu) == 4096U`, `sizeof(IvoryMem) == 32768U`, `sizeof(MerlinBoard) == 278528U`) and `emu/include/emu_os.h` atomics (`__atomic_*` acquire/release — critical on weakly ordered ARM64 memory models for `vram_dirty`, `Xl1200SerialRing`, and `EmuRuntime.ctl_waiters`!).
   - Add `aarch64-linux` cross-compile / QEMU-user or native ARM64 CI build check.
2. **Stage 2b — Optional ARM64 Threaded Assembly & NEON Decoder (`cpu_arm64_loop.S`, `cpu_arm64_neon.c`)**:
   - ARM64 has **31 general-purpose 64-bit registers** (`x19..x28` callee-saved = 10 pinned registers!), allowing `cpu`, `ip`, `tos`, `sp`, `fp`, `lp`, `disp_table`, `rem_budget`, `stack_cache`, and `l0_icache` to stay register-resident simultaneously without stack spills.
   - `ubfx` / `bfi` map 1-to-1 to Ivory `OP_LDB` / `OP_DPB` and 40-bit tag/pointer extraction (`ubfx x0, x12, #32, #6`), and NEON `vqtbl4q_u8` accelerates 256-word page decoding cleanly.

---

## 4. Phase 3: macOS Support, CI & Self-Contained Packaging (`[PARTIAL]` — CI & Bundles `[DONE]`)

Apple Silicon (`arm64`) and Intel (`x86_64`) macOS builds, CI, and self-contained release archives are now implemented and verified in GitHub Actions:

- **Shared-Library Hot Reload (`libivory_core.so`, `[DONE]`)**:
  - `emu/Makefile` builds a Mach-O shared library named **`libivory_core.so`** on Darwin (keeping `core_loader.c` uniform across Linux and macOS without renaming to `.dylib`), enforcing sole export `_ivory_core_get_api` and verifying via `otool -L` (zero SDL3/libslirp/glib linkage) and `nm -gU` in [`.github/workflows/macos-ci.yml`](../../.github/workflows/macos-ci.yml) and [`.github/workflows/release.yml`](../../.github/workflows/release.yml).
- **Host Portability & CI (`[DONE]`)**:
  - `emu_os.h` / `emu_io.h` / `emu_ipc.h`: native `clock_gettime(CLOCK_MONOTONIC)`, POSIX `pread`/`pwrite`/`AF_UNIX`, `SO_NOSIGPIPE` guard in `emu/src/emu_ipc.c` for Darwin sockets, and `#ifdef __linux__` stubs in `eth_tap_linux.c`.
  - GitHub Actions runs on both `macos-15` (`arm64`) and `macos-15-intel` (`x86_64`) with Homebrew `sdl3` + `libslirp`, running all 22 unit test suites under `SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy`.
- **Self-Contained Release Archives (`[DONE]`)**:
  - [`scripts/bundle-macos-dylibs.sh`](../../scripts/bundle-macos-dylibs.sh) copies all non-system dylibs (`SDL3`, `libslirp`, `glib`, etc.) into `lib/`, rewrites install names to `@rpath/<name>` with `@executable_path/lib` / `@loader_path` RPATHs, verifies zero `/opt/homebrew` or `/usr/local` references remain via `otool -L`, and ad-hoc signs every Mach-O binary (`codesign --force --sign -`).
  - [`scripts/stage-release-extras.sh`](../../scripts/stage-release-extras.sh) packages the clean-room Boot PROM, ready-to-run `xl1200.scm` (with `genera-autoinstall.scm` in the GUI Actions menu), scripts, `lisp/xl1200-emu/`, and `skills/xl1200-live-debug/SKILL.md` into `ivory-xl1200-<ver>-macos-{arm64,x86_64}.tar.gz`.
  - Keymap note: macOS Command (`⌘`) / Option (`⌥`) ergonomics already have a dedicated `mac-ext` (`[MAC]`) profile in [`emu/src/keymap.c`](../../emu/src/keymap.c).
- **Remaining Optional macOS Enhancements**:
  - **x86-64 Mach-O Assembly**: On Intel `x86_64-darwin`, C symbols carry a leading underscore (`_ivory_cpu_run_zen4_asm`) and ELF `.type`/`.size`/`.note.GNU-stack` directives are unsupported — extend `emu/src/asm_abi.h` with `#ifdef __APPLE__` symbol prefix and Mach-O section macros so Tier 1B (`x64_asm`) runs natively on Intel Macs.
  - **Optional `.app` Bundle / Notarization**: Wrap the existing self-contained archive in a signed macOS `.app` bundle or Homebrew tap if desired.

---

## 5. Verification & Acceptance Criteria

| Phase | Verification Gate |
| :--- | :--- |
| **Phase 1: Generic x86-64 ASM + CI** | Release CI (`[DONE]`): Linux `.tar.gz`/`.run`, Windows `.zip`, and macOS `arm64`/`x86_64` `.tar.gz` bundles built and smoke-tested on every tag. Remaining `x64_asm`: passes `test_diff_lockstep` + 10M/45M-step bit-exact lockstep vs `portable` on Linux & Wine with `readelf -WS` (`0` `.data`/`.bss`) & `GNU_STACK RW`. |
| **Phase 2: ARM64 (`aarch64`)** | All 22 unit test suites pass on `aarch64-linux` (verifying acquire/release atomics on weak memory ordering); if Stage 2b lands, `arm64_asm` passes `test_diff_lockstep` + 10M-step lockstep vs `portable`. |
| **Phase 3: macOS** | CI & bundling (`[DONE]`): `make -C emu CC=clang all test` (22/22 suites) passes on both `arm64` (`macos-15`) and `x86_64` (`macos-15-intel`) with `libivory_core.so` hot-reload (`test_snapshot_reload`), `SDL_VIDEODRIVER=dummy` (`test_ui_workbench`), sole export `_ivory_core_get_api`, zero `libSDL3` linkage in `otool -L`, and self-contained `lib/` dylib bundling. |

---

## 6. File Impact Summary

| File | Action | Purpose |
| :--- | :---: | :--- |
| `emu/src/cpu_zen4_loop.S`, `emu/src/asm_abi.h`, `emu/src/cpu_zen4_avx512.c` | Edit | Macro-gate BMI2 for generic `x64_asm` tier, extend `IVORY_ACCEL` runtime selection |
| `emu/Makefile`, `flake.nix` | Edit | Build `x64_asm` object, `aarch64` runtime detection; `.#boot-prom` & multi-arch `linux-bundle` already landed |
| `.github/workflows/macos-ci.yml`, `.github/workflows/release.yml`, `scripts/stage-release-extras.sh`, `scripts/bundle-macos-dylibs.sh` | Done | Automated macOS `arm64`/`x86_64` CI and tag-triggered Linux/Windows/macOS release archive packaging |
| `emu/src/cpu_arm64_loop.S`, `emu/src/cpu_arm64_neon.c` *(Phase 2b)* | New | Second-tier ARM64 threaded loop & NEON 256-word page decoder |
