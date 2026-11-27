# Clean-Room C11 XL1200 Emulator (`emu/`) Invariants

## 1. Clean-Room Source Boundaries
- **Permitted sources only**: Consult only `genera-original/`, `I_Machine/`, and `docs/hardware-reference/` when verifying Ivory, Merlin, IFEP, or Genera behavior. `genera-original/` and `I_Machine/` are local-only, git-ignored copies (`scripts/fetch-assets.sh --docs` fetches `I_Machine/`); never commit them.
- **No copied text**: Source comments may cite these as *"behavior cross-checked against …"* provenance notes, but must not reproduce multi-line passages from them.
- **Strictly forbidden**: Never read, inspect, grep, or cite `linux-vlm/` (GPL-3.0, fetched locally by `scripts/fetch-linux-vlm.sh` for docs work only) or the removed Rust prototype (`xl1200-emu`, `archive/`, `crates/` in old history).

## 2. `libivory_core.so` Hot-Reload ABI & ELF Hygiene
- **Frozen state struct sizes**: Maintain `sizeof(IvoryCpu) == 4096U`, `sizeof(IvoryMem) == 32768U`, and `sizeof(MerlinBoard) == 278528U` across live reloads. Never append fields that grow these structs; store new internal device state in bus-isolated unused register slots (for example `WD_REG_INT_ACTIVE_TARGET = 0x1DU` in `WD33C93A` state) so guest MMIO stays isolated and live hot-reload state remains ABI-compatible.
- **Dynamic export & linkage boundaries**:
  - `libivory_core.so` exports only `ivory_core_get_api` and has zero SDL/libslirp dependencies.
  - The host shell (`ivory-xl1200`) imports zero direct symbols from `libivory_core.so` outside the versioned API table.
- **Checking `.data`/`.bss` on `emu/build/obj/core/*.o`**: Always verify zero writable `.data` and `.bss` with **`readelf -WS`**, NOT `size`. `size` folds read-only `.data.rel.ro[.local]` (such as dispatch tables in `console_hw.o` and `core_api.o`) into its `data` column and produces false positives.

## 3. Verified Ivory Rev 4/4A & Merlin Hardware Invariants
- **Ivory Rev 4 / Rev 4A Trap Microstates (`emu/include/ivory_hw.h`)**:
  - Both Rev 4 and Rev 4A report `%REGISTER-CHIP-REVISION = 4` and share the identical 2048-entry Rev 4 `*TRAP-DISPATCH-TABLE*`.
  - Never pass raw `0U` or `(uint32_t)cycle` to `IVORY_TRAP_ERROR` (index `0` is `ILLEGAL-FULL-WORD-INSTRUCTION`). Always pass the exact `IVORY_REV4_USTATE_*` microstate constant (e.g., `IVORY_REV4_USTATE_MEMORY_DATA_ERROR = 0x0047` so Genera's `DECODE-MEMORY-DATA-ERROR` dispatches `CLOS:SLOT-UNBOUND`).
- **WD33C93A Multi-Chunk DMA (`> 32 KiB` Merlin SCSI Transfers)**:
  - Merlin's SCSI SRAM ring buffer is `32 KiB`, whereas Genera streams (such as `iso9660-input-stream-mixin`) issue `64 KiB` `READ_10` requests.
  - When chunk DMA finishes with remaining transfer count, pause at `command-phase = 0x45` (`0x19` Data-In / `0x18` Data-Out) and resume cleanly on `scsi-transfer-reconnect`. Because `scsi-transfer-reconnect` clears `DEST_ID<2:0>` to `0`, track the active target in bus-isolated `WD_REG_INT_ACTIVE_TARGET` (`0x1DU`).
- **Boot PROM files**: `ifep_load_rom_files(lo, hi)` joins the two raw chip dumps (`115988-*.bin` low ‖ `115989-*.bin` high, byte-identical to `rom.dump`) and parses the result as one `IFEP prom` image; `hi == NULL` loads a combined image. `--rom <115988>` alone auto-pairs the sibling via `ifep_guess_rom_hi_path`. Config form: `:rom '("115988-e.bin" "115989-e.bin")` (quoted list) or a string. ROMs are user-supplied; ROM-dependent tests locate them via `emu/tests/test_rom_fixture.h` (`$IVORY_FEP_ROM_DIR`, then `ivory-fep-roms/fep330`) and exit 77 (SKIP) when absent.
- **GUI power state**: GUI runs start powered off (`DebugCtlServer.powered_off`); no ROM is loaded until **Power On**, which routes through `debug_ctl_power_reset` (also the `power-on` IPC command). Headless/puppet/script runs and `--autostart` / `:autostart #t` power on immediately.
- **RAM-Resident IFEP ROMs & Cold Power Reset**:
  - `rom.dump` (`IFEP promJ`, or the joined chip pair) loads into RAM (`0xF8001000..0xF80071F2`, entry `0xF8007162`). Cold `power-reset` zeroes RAM and must reload `--rom`/`--kernel` into RAM using saved `DebugCtlServer` boot fields.
  - `debug_ctl_open()` calls `debug_ctl_init()` (`memset` on `DebugCtlServer`); save and restore `boot_rom_path`, `boot_rom_hi_path`, `boot_kernel_path`, and `boot_entry_vma` across `debug_ctl_open()`.
  - In `power-reset` tests, free RAM markers must stay above `0x00007200` (addresses inside `0x00001088..0x000071F2` overlap reloaded `rom.dump` section `[0]`).

## 4. Live User Emulator Safety
- Never kill, interrupt, pause, reset, or inject keyboard/console input into a running user `ivory-xl1200` instance (`/tmp/ivory-xl1200-*.sock`) unless explicitly requested.
- Perform inspection strictly read-only via `./scripts/xl1200-ctl.sh`, and only issue `reload` with explicit user approval after `make -C emu clean all test test-e2e` and ELF hygiene checks pass.

## 5. SDL3 `microui` Workbench & Host-Shell Invariants
- **Top-level window reopening (`ui_prepare_window_open`)**: Never call `mu_get_container(ctx, title)` from inside an open dropdown or another window (`ctx->id_stack.idx > 0`), as `microui` hashes against `id_stack` and creates a phantom nested container while leaving the real top-level container closed. Set per-window `reopen_*` flags in menu handlers and call top-level `ui_prepare_window_open()` before `mu_begin_window()`.
- **Deterministic dropdown height & same-frame open**: Update `ui_dropdown_item_count()` whenever adding or removing menu items (avoid `MU_OPT_AUTOSIZE`, which clips on frame 1 after shorter menus), and render `ui_draw_open_dropdown()` before floating windows in `ui_overlay_render()`.
- **31-byte `microui` `input_text` limit**: Never call `mu_input_text()` directly with unbounded strings (`SDL_EVENT_TEXT_INPUT` or `Ctrl+V` clipboard paste) — `microui.c:418` fatally aborts when `len + size > 32`. Always route text input through `ui_queue_text_input()` / `ui_drain_pending_text()`.
- **Mouse-capture ↔ UI button-up handshake**: Whenever `sdl_console.c` enters relative mouse capture on `SDL_EVENT_MOUSE_BUTTON_DOWN`, immediately forward a synthetic `SDL_EVENT_MOUSE_BUTTON_UP` to `state->overlay.handle_event` so `microui` does not retain a stuck `MU_MOUSE_LEFT` after Right-Ctrl release.
- **UI isolation & cross-platform verification**:
  - Keep `emu/build/obj/sdl_console.o` free of `mu_` / `ui_workbench_` / `emu_script_` imports (`nm -u emu/build/obj/sdl_console.o`) and keep pure hardware captures (`1084x840` / `1152x924`) free of the `28 px` top menubar.
  - Use bounded precision (`%.*s` / `%.Ns`) in `snprintf` calls formatting 512–1024 B paths so MinGW-w64 `-Werror=format-truncation` stays clean; note `emu_atomic_replace()` returns `0` on success (POSIX `rename` convention, not `bool`).
  - After host-shell, UI, or portability changes, verify both Linux (`nix develop --command make -C emu -j all test`) and Windows/Wine (`nix develop .#mingw --command make -C emu TARGET_OS=windows -j all dist-win test-win`).
