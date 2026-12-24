---
title: "Release v0.9 Updates: Diagnostic PROM & Differential Lockstep, macOS CI, Multi-Platform Release Bundles & FrameThrower/ISA Fixes"
date: 2026-12-07
commit: "88f5e89a6441502854e1111fff80878c5c4107f0"
summary: "Updated v0.9 release build: added a clean-room Ivory Rev 4/4A Diagnostic PROM (prom/diag/) and parallel C-vs-ASM differential lockstep harness with COW-rewind bisection (test_diff_lockstep, 22/22 unit suites), automated GitHub Actions macOS CI (Apple Silicon arm64 + Intel x86_64) and tag-triggered multi-platform Release CI producing self-contained unpack-and-run bundles (Linux .tar.gz/.run, Windows .zip, macOS arm64/x86_64 .tar.gz), fixed FrameThrower HLE BITBLT/DRAW-TRIANGLE/DRAW-CIRCLE against Photon ASQ microcode with a live color-demo test harness, and fixed Ivory ENTRY apply-list pulls across DTP_ELEMENT_FORWARD cons cells."
---

Building on [yesterday's `v0.9` milestone](/news/2026-12-06-v0-9-framethrower-genera-pv-layered-installer-asq-disasm/), the `v0.9` tag now includes automated multi-platform release packaging, macOS CI, a clean-room diagnostic PROM with parallel differential lockstep testing, and two targeted CPU/graphics bug fixes.

### Clean-Room Diagnostic PROM (`prom/diag/`) & Differential Lockstep (`test_diff_lockstep`)

- **Clean-Room Ivory Rev 4/4A Diagnostic PROM (`prom/diag/*.lisp` → `emu/tests/fixtures/diag-prom.dump`, `5,410 B` / `1,072` words)**: Assembled into a standard checksummed `"IFEP prom"` (`u32@9 = 330`) container via `make -C prom diag` (verified byte-for-byte in CI with `make -C prom check-diag`), covering six suites (`72` checks) without requiring proprietary firmware:
  - **Suites 0–1 (`suite-arith-branch.lisp`)**: ALU, bitfields, tags, all 8 `TYPE-MEMBER*` instructions, all 16 conditional branch variants, and cross-page jumps.
  - **Suite 2 (`suite-calls-stack.lisp`)**: Deep call/return stack-cache spill/fill, odd/indirect/prefetch calls, and EVCP indirection.
  - **Suites 3–4 (`suite-lists-mem-pht.lisp`)**: CDR-coded lists, `DTP-ONE-Q-FORWARD` / `DTP-ELEMENT-FORWARD` indirection, Zone 0 PHT 4-lane collisions, page-fault restart, and self-modifying code.
  - **Suite 5 (`suite-fpa-hw.lisp`)**: Weitek W3x64 FPA float operations alongside Merlin-II cache, LEDs, microsecond clock, and 1-bpp VRAM.
- **Parallel C-vs-ASM Lockstep & COW-Rewind Bisector (`emu/tests/test_diff_lockstep.c`)**: Brings the unit suite count to **`22/22`** across Linux, Windows/Wine, and macOS. Runs two independent `(MerlinBoard, IvoryMem, IvoryCpu)` instances in parallel across `ivory_cpu_step()` vs `PORTABLE64`, `PORTABLE64` vs `AVX512_C`, and `PORTABLE64` vs the host ASM tier (with mid-run live `libivory_core` hot-reload). Whenever any register, stack-cache word, dirty RAM/VRAM page, or Merlin-II register diverges, both instances rewind to the preceding COW checkpoint and bisect down to the first diverging 40-bit Ivory instruction with live disassembly.

### Multi-Platform Release CI & Unpack-and-Run Archives

- **Tag-Triggered Release Workflow (`.github/workflows/release.yml`, `.#boot-prom`)**: Pushing any `v*` tag now builds, tests, smoke-tests from `/tmp`, checksums (`SHA256SUMS.txt`), and publishes self-contained archives for all three desktop OSes:
  - **Linux (`amd64`, multi-arch ready)**: `ivory-xl1200-<ver>-linux-amd64.tar.gz` and zero-FUSE self-extracting `.run` (built via Nix `.#linux-bundle`).
  - **Windows (`x86_64`)**: `ivory-xl1200-<ver>-windows-x86_64.zip` with bundled SDL3, `libslirp`, `glib`, and MinGW runtime DLLs.
  - **macOS (`arm64` Apple Silicon & `x86_64` Intel)**: `ivory-xl1200-<ver>-macos-{arm64,x86_64}.tar.gz`, packaged by `scripts/bundle-macos-dylibs.sh` (copying non-system dylibs into `lib/`, rewriting install names to `@rpath`/`@executable_path/lib`, asserting zero `/opt/homebrew` or `/usr/local` references via `otool -L`, and ad-hoc signing every Mach-O binary with `codesign`).
- **Unified Staging (`scripts/stage-release-extras.sh`)**: Shared by `flake.nix`, `scripts/build.sh`, and `.github/workflows/release.yml` so every platform bundle ships the clean-room Boot PROM (`prom/custom-rom.dump` + split `115988`/`115989` + `custom-diag.flod`), a ready-to-run `xl1200.scm` that prepackages `scripts/genera-autoinstall.scm` into the GUI **Actions** menu (`*xl-gui-action-mode*`), CLI autoinstall/debug scripts (`xl1200-ctl.py`, `xl1200-ctl.sh`), `lisp/xl1200-emu/`, and `skills/xl1200-live-debug/SKILL.md`.
- **GitHub Actions macOS CI (`.github/workflows/macos-ci.yml`)**: Runs Clang builds, Mach-O hygiene verification (`libivory_core.so` sole export `_ivory_core_get_api`, zero SDL3/`libslirp`/`glib` linkage), and all 22 unit test suites under `SDL_VIDEODRIVER=dummy` on both `macos-15` (`arm64`) and `macos-15-intel` (`x86_64`), paired with a Darwin `SO_NOSIGPIPE` socket guard in `emu/src/emu_ipc.c`.

### FrameThrower HLE & Ivory ISA Fixes

- **FrameThrower Photon HLE (`emu/src/vme_framethrower.c`, `scripts/test-framethrower-color-demos.py`)**: Cross-checking decoded Photon ASQ microcode (`ivasm disasm-asq`) fixed `BITBLT`, `DRAW-TRIANGLE`, and `DRAW-CIRCLE` command-queue HLE semantics in `vme_framethrower.c`, backed by a new live Genera `Color-Demo` and FrameThrower Utilities puppet harness (`scripts/test-framethrower-color-demos.py`).
- **Ivory `ENTRY` Apply-List Forwarding (`emu/src/isa_call.c`)**: `PULL-APPLY-ARGS` now resolves `DTP_ELEMENT_FORWARD` and `DTP_HEADER_FORWARD` cons cells via `IVORY_MEM_CDR_READ` before advancing `CDR_NEXT` (`+1`) or reading `CDR_NORMAL` (`+1`), preventing misreads when pulling forwarded apply-argument lists across GC/structure forwarding pointers.
