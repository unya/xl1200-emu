---
trigger: model_decision
description: "Use when modifying or testing the SDL3 console, microui workbench UI, host shell (main.c, debug_ctl.c, bug_report.c, emu_script.c), GUI power-off startup, file dialogs, or Windows MinGW-w64/Wine portability."
---

# XL1200 SDL3 Console, `microui` Workbench & Host-Shell Invariants

## 1. GUI Power-Off Startup Contract
- Interactive GUI launches start **powered off** (`DebugCtlServer.powered_off = true`, `POWER OFF` badge); no ROM is loaded until the user clicks **Power On** (routing through `debug_ctl_power_reset`, also the `power-on` IPC command).
- `--autostart`, `:autostart #t`, `--headless`, `--puppet*`, `--script`, `--eval`, and `--steps` power on immediately.

## 2. `microui` Workbench Invariants (`emu/src/ui_workbench.c`)
- **Top-level window reopening (`ui_prepare_window_open`)**: Never call `mu_get_container(ctx, title)` from inside an open dropdown or another window (`ctx->id_stack.idx > 0`), as `microui` hashes against `id_stack` and creates a phantom nested container while leaving the real top-level container closed. Set per-window `reopen_*` flags in menu handlers and call top-level `ui_prepare_window_open()` before `mu_begin_window()`.
- **Deterministic dropdown height & same-frame open**: Update `ui_dropdown_item_count()` whenever adding or removing menu items (avoid `MU_OPT_AUTOSIZE`, which clips on frame 1 after shorter menus), and render `ui_draw_open_dropdown()` before floating windows in `ui_overlay_render()`.
- **31-byte `microui` `input_text` limit**: Never call `mu_input_text()` directly with unbounded strings (`SDL_EVENT_TEXT_INPUT` or `Ctrl+V` clipboard paste) — `microui.c:418` fatally aborts when `len + size > 32`. Always route text input through `ui_queue_text_input()` / `ui_drain_pending_text()`.
- **Mouse-capture ↔ UI button-up handshake**: Whenever `sdl_console.c` enters relative mouse capture on `SDL_EVENT_MOUSE_BUTTON_DOWN`, immediately forward a synthetic `SDL_EVENT_MOUSE_BUTTON_UP` to `state->overlay.handle_event` so `microui` does not retain a stuck `MU_MOUSE_LEFT` after Right-Ctrl release.

## 3. Overlay Decoupling & Cross-Platform Verification
- **Strict SDL decoupling & dual-head mouse**: Keep both `emu/build/obj/sdl_console.o` and `emu/build/obj/sdl_audio.o` free of `mu_` / `ui_workbench_` / `s7_` / `emu_script_` imports (`nm -u`), keep pure hardware captures (`1084x840` trim / `1152x924` full) free of the `28 px` (`XL1200_TOP_MENUBAR_HEIGHT`) top menubar, and route both B&W and Color windows through the single SLB relative mouse queue (`captured_win_id`) without synthetic host cursors.
- **MinGW-w64 & portability traps**:
  - Use bounded precision (`%.*s` / `%.Ns`) in `snprintf` calls formatting 512–1024 B paths so MinGW-w64 `-Werror=format-truncation` stays clean.
  - `emu_atomic_replace()` returns `0` on success (POSIX `rename` convention, not `bool`).
- **macOS & Clang portability traps (`emu_os.h`, `eth_slirp.c`, `emu/Makefile`)**:
  - On `__APPLE__`, define `_DARWIN_C_SOURCE 1` (not bare `_POSIX_C_SOURCE`), use `pthread_cond_timedwait_relative_np` (macOS lacks `pthread_condattr_setclock`), guard `INADDR_LOOPBACK` under `-std=c11`, and never pass GCC-only `-ffat-lto-objects` to Clang/Apple Clang (`CC_IS_CLANG` selects `-flto`).
  - Never swallow `eth_slirp.c` compile errors into a silent stub fallback in `emu/Makefile`; gate on `pkg-config --exists slirp` with an explicit build notice when absent so real compile errors fail loudly.
- **Dual-platform CI check**: After any host-shell, UI, or portability edit, verify both Linux and Windows/Wine:
  ```bash
  nix develop --command make -C emu -j"$(nproc)" all test
  nix develop .#mingw --command make -C emu TARGET_OS=windows -j"$(nproc)" all dist-win test-win
  ```
