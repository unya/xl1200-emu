---
trigger: model_decision
description: "Use when modifying or testing the SDL3 console, microui workbench UI, host shell (main.c, debug_ctl.c, bug_report.c, emu_script.c), GUI power-off startup, file dialogs, or Windows MinGW-w64/Wine portability."
---

# XL1200 SDL3 Console, `microui` Workbench & Host-Shell Invariants

## 1. GUI Power-Off Startup Contract
- Interactive GUI launches start **powered off** (`DebugCtlServer.powered_off = true`, `POWER OFF` badge); no ROM is loaded until the user clicks **Power On** (routing through `debug_ctl_power_reset`, also the `power-on` IPC command).
- `--autostart`, `:autostart #t`, `--headless`, `--cmd`, `--script`, `--eval`, and `--steps` power on immediately.

## 2. `microui` 4-Window Workbench & `s7` Ownership (`emu/src/ui/ui_*.c`)
- **4-Window UI Surface**: Only 4 floating windows exist — `Machine Setup`, `Serial Console`, `Keyboard Reference`, and `s7 Listener` (`ui_repl.c`). Retired windows (`Disk & Image Tools`, `Network & Serial`, `Debug & Snapshots`, `Video Recording`, `Machine Setup Wizard`, `FrameThrower & AVP Panel`) and `UiClipboardTyper` are handled via `s7`/`debug_ctl` commands and CLI flags instead.
- **PackBits-RLE Font Atlases**: `ui_font_atlas.c` stores PackBits-RLE-compressed alpha bitmaps decoded at texture upload time in `ui_build_atlas_texture()` (`ui_font_atlas_decode_alpha()`).
- **Semantic Label Capture Ring**: `ui_flush_mu_commands()` records `MU_COMMAND_TEXT` bounding rects in `wb->label_rects[]` (`ui_workbench_find_label_rect()`), powering `ui_click_label()` in `emu/tests/test_ui_workbench.c` instead of brittle hardcoded pixel clicks.
- **`s7` API Ownership & Action Scripts**: `emu/src/shell/prelude.scm` (embedded into `build/gen/emu_prelude.inc`) is the sole S-expression parser (`prefs.scm`, `(define-machine)` splicing, `debug_ctl` dispatch via `emu_script_dispatch_ctl()`, `(emu/actions)`, `(emu/complete)`, `(emu/help)`). User scripts in `$CONFIG_DIR/action-scripts/*.scm` auto-load in GUI mode or with `--load-user-actions` and reload live via `Actions -> Reload Action Scripts`.
- **Directory-Based Bug Reports**: `ivory_bug_report_save_dir()` writes a plain directory (`report.txt`, `README.txt`, redacted `config.scm`, `screen.ppm`, `nvram.bin`, `state.snap`) with zero custom zip/DEFLATE code.
- **Top-level window reopening (`ui_prepare_window_open`)**: Never call `mu_get_container(ctx, title)` from inside an open dropdown or another window (`ctx->id_stack.idx > 0`), as `microui` hashes against `id_stack` and creates a phantom nested container while leaving the real top-level container closed. Set per-window `reopen_*` flags in menu handlers and call top-level `ui_prepare_window_open()` before `mu_begin_window()`.
- **Deterministic dropdown height & same-frame open**: Update `ui_dropdown_item_count()` whenever adding or removing menu items (avoid `MU_OPT_AUTOSIZE`, which clips on frame 1 after shorter menus), and render `ui_draw_open_dropdown()` before floating windows in `ui_overlay_render()`.
- **31-byte `microui` `input_text` limit**: Never call `mu_input_text()` directly with unbounded strings (`SDL_EVENT_TEXT_INPUT` or `Ctrl+V` clipboard paste) — `microui.c:418` fatally aborts when `len + size > 32`. Always route text input through `ui_queue_text_input()` / `ui_drain_pending_text()`.
- **Mouse-capture ↔ UI button-up handshake**: Whenever `sdl_console.c` enters relative mouse capture on `SDL_EVENT_MOUSE_BUTTON_DOWN`, immediately forward a synthetic `SDL_EVENT_MOUSE_BUTTON_UP` to `state->overlay.handle_event` so `microui` does not retain a stuck `MU_MOUSE_LEFT` after Right-Ctrl release.
- **2× HiDPI UI Font & Icon Atlases**: Rasterize 2× padded `microui` atlases (`ui_font_atlas.h`) with `SDL_SCALEMODE_LINEAR` and physical-pixel snapping; never upscale 1× nearest-neighbor atlases on HiDPI displays.
- **Dynamic I/O Board UI**: Size `Machine Setup` so default tabs fit without vertical overflow (letting `ui_prepare_window_open()` clamp on smaller viewports), and dynamically reflect the active `io_boards` count (`1..3`) in `Machine Setup -> Disks & Storage` (hiding IO1 SCSI/ESDI tabs when `io_boards == 1`).

## 3. Overlay Decoupling & Cross-Platform Verification
- **Strict SDL decoupling & dual-head mouse**: Keep both `emu/build/obj/sdl_console.o` and `emu/build/obj/sdl_audio.o` free of `mu_` / `ui_workbench_` / `s7_` / `emu_script_` imports (`nm -u`), keep pure hardware captures (`1084x840` trim / `1152x924` full) free of the `28 px` (`XL1200_TOP_MENUBAR_HEIGHT`) top menubar, and route both B&W and Color windows through the single SLB relative mouse queue (`captured_win_id`) without synthetic host cursors.
- **MinGW-w64 & portability traps**:
  - Use bounded precision (`%.*s` / `%.Ns`) in `snprintf` calls formatting 512–1024 B paths so MinGW-w64 `-Werror=format-truncation` stays clean.
  - `emu_atomic_replace()` returns `0` on success (POSIX `rename` convention, not `bool`).
- **macOS & Clang portability traps (`emu_os.h`, `eth_slirp.c`, `emu/Makefile`)**:
  - On `__APPLE__`, define `_DARWIN_C_SOURCE 1` (not bare `_POSIX_C_SOURCE`), use `pthread_cond_timedwait_relative_np` (macOS lacks `pthread_condattr_setclock`), guard `INADDR_LOOPBACK` under `-std=c11`, and never pass GCC-only `-ffat-lto-objects` to Clang/Apple Clang (`CC_IS_CLANG` selects `-flto`).
  - Never swallow `eth_slirp.c` compile errors into a silent stub fallback in `emu/Makefile`; gate on `pkg-config --exists slirp` with an explicit build notice when absent so real compile errors fail loudly.
- **Dual-platform CI check & MinGW/Wine Build Sequencing**: After any host-shell, UI, or portability edit, verify both Linux and Windows/Wine — running `all`, `dist-win`, and `test-win` sequentially rather than in one `-j` Make invocation (`dist-win` triggers a recursive `$(MAKE) all` that can race on `libivory_core.dll`):
  ```bash
  nix develop --command make -C emu -j"$(nproc)" all test
  nix develop .#mingw --command bash -c 'make -C emu TARGET_OS=windows -j"$(nproc)" all && make -C emu TARGET_OS=windows dist-win && make -C emu TARGET_OS=windows -j"$(nproc)" test-win'
  ```
- **Multi-Loader & Self-Contained Bundle Path Resolution (`core_loader.c`, `main.c`, `emu_script.c`)**:
  - Keep a process-wide atomic sequence ID in `core_loader.c` temp filenames (`ivory-core-<pid>-<seq>-<gen>.<ext>`) so multiple `IvoryCoreLoader` instances in one process (e.g., `test_diff_lockstep`) never overwrite each other's `dlopen`-mapped `.so`/`.dll`.
  - Keep `resolve_default_core_path()` honoring `IVORY_CORE_SO` and `<exe_dir>/../bin/libivory_core.*`, keep `find_default_config_scm()` checking `<exe_dir>/../xl1200.scm` (in Nix `linux-bundle`, `/proc/self/exe` resolves to `<bundle>/lib/ld-linux-*.so.*`), and keep `emu_script_eval_file()` adding `sc->base_dir` to s7 `*load-path*` so `(load "scripts/genera-autoinstall.scm")` inside `xl1200.scm` works from any working directory.
- **Cross-Platform CI & Display Routing Details**:
  - Guard `SO_NOSIGPIPE` with `#ifdef SO_NOSIGPIPE` in `emu_ipc.c` (macOS lacks `MSG_NOSIGNAL`), and keep `CC ?= x86_64-w64-mingw32-gcc` (not `:=`, with `$(CC)` in `dist-win`) in `emu/Makefile` so native Windows MSYS2 CI can override `CC=gcc OBJDUMP=objdump`.
  - Map FrameThrower CCU primary console head 0 to `screen_id = 0` in `sdl_console.c`.
  - **Simultaneous Multi-Head Color Outputs**: Never enforce mutual exclusion between VMEbus color cards (`FrameThrower`, `Univision`, `IVFB` — they occupy disjoint VME A32 spaces). Each active color output gets its own SDL3 window (`SDL_CONSOLE_MAX_COLOR_HEADS = 8U`), its own View-menu toggle, and dynamic card-kind head lookup (`main_find_vme_head_by_kind`) instead of hardcoding head `0U`.
