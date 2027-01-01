# Host Runtime, GUI Workbench, `s7` Scripting, Live Debug IPC & Snapshots

This document covers the Host Shell subsystem of `emu/`: OS portability (`emu_os.h`, `emu_io.h`, `emu_ipc.h`/`emu_ipc.c`), the 2-thread coordinator (`main.c`), SDL3 multi-head console, Wayland→X11 fallback & LED strip (`sdl_console.c`, `sdl_audio.c`, `keymap.c`), `microui` workbench (`ui_workbench.c`), `s7` Scheme machine configuration and `call/cc` automation (`emu_script.c`), live debug/puppet IPC (`debug_ctl.c`, `scripts/xl1200-ctl.py`), `Bug Dump` (`bug_report.c`), and COW checkpointing / time-travel / sparse `.snap` v2 persistence (`snapshot.c`).

---

## 1. Host Runtime & Portability Layer

### Strict 2-Thread Execution Model (`emu/src/shell/main.c`)
Interactive GUI sessions (`ivory-xl1200`) and `--cmd` sessions run with **two threads** sharing an `EmuRuntime` coordinator (`emu/src/shell/main.c`):

1. **Main Thread**:
   - Owns SDL3 window/renderer lifecycle (`sdl_console_poll_events`, `sdl_console_prepare_frame`, `sdl_console_flush_present`) and `microui` UI rendering.
   - Polls `debug_ctl_poll` for local socket/Named Pipe/TCP commands and `serial_host_poll` for host UART I/O.
   - Drains `rt.pending_hooks` (`EMU_HOOK_BOOT`, `EMU_HOOK_HALT`, `EMU_HOOK_BREAK`, `EMU_HOOK_WATCH`) and steps `emu_script_tick()` on the main thread so Scheme callbacks can safely access UI, config, and debug controls.
   - Evaluates GUI `--script` and `--eval` flags **without** holding `rt.state_mu`, using `rt_lock_state`/`rt_unlock_state` only around synchronous state access.
2. **Emulation Thread (`emu_thread`)**:
   - Sleeps on `rt.wake_cv` while `dbg.powered_off`, `dbg.paused`, `cpu->halted`, or while the Main Thread signals `atomic_load(&rt.ctl_waiters) > 0`.
   - Acquires `rt.state_mu` and executes `IvoryCoreApi` step chunks up to `min(slice, rt.script_step_ceiling - cpu->instr_count)` instructions, polling `merlin_step_timers`, SCSI/Ethernet/console DMA, and auto-checkpoints (`ivory_ckpt_maybe_auto`).
   - Releases `rt.state_mu` cleanly between slices so Main Thread UI rendering, Scheme tasks, and IPC inspection never contend on fine-grained per-instruction locks.

Separate synchronous entry paths (`--steps N` without GUI, `--cmd` without `--headless` vs continuous) share `debug_ctl_run_budget` and `emu_script_tick`.

### Powered-Off Startup vs `--autostart`
By design ([main.c](../../emu/src/shell/main.c#L3809-L3826)), interactive GUI launches start **powered off** (`dbg.powered_off = true`, `dbg.paused = true`): the SDL3 window, top menu bar, and **Machine Setup** (automatically opened when firmware/config is missing or incomplete) appear first, and firmware loads only when the user clicks **Power On** (or triggers `power-on` over debug IPC).

Automatic immediate boot happens when any of these are true:
- `--autostart` on the CLI, or `:autostart #t` inside `(define-machine ...)`
- `--headless`, `--cmd <cmds|->`, `--script`, `--eval`, or `--steps`
- `--load <file.snap>` (restores a powered-on machine snapshot; stays paused in GUI unless `--autostart` or non-interactive flags are passed)

### CLI Flag Reference (`EmuCliConfig` in `emu/src/shell/main.c`)
| Category | Flags |
| :--- | :--- |
| **Firmware & Config** | `--config <file.scm>`, `--script <file.scm>` (repeatable), `--eval <expr>` (repeatable), `--rom <path>` (combined `rom.dump` or low chip `115988`), `--rom-hi <path>` (high chip `115989`), `--kernel <file>`, `--nvram <file>`, `--rtc-y2k-shift`, `--load <file.snap>`, `--autostart` |
| **Memory & Clock** | `--ram-mw <1..776>` (default `8`; `>8` MW populates `Mem0..2` expansion banks), `--clock <realtime\|deterministic>`, `--idle-yield` / `--no-idle-yield`, `--mlock-state`, `--core-so <path>` |
| **VMEbus, Color & Paravirtual** | `--color <none\|univision[:<hex>]\|framethrower[:<hex>][:1b\|:4b]>`, `--framethrower-boards <auto\|1\|4>`, `--color-primary` (FrameThrower CCU at base `0`, auto 1-board, B&W hidden by default), `--color-headless`, `--vme-univision`, `--univision-size <WxH>`, `--vme-ivpv`, `--vme-ivfb[:1..4]`, `--ivfb-heads <1..4>`, `--pv-host-dir <dir>` (alias `--host-fs-root`) |
| **SCSI Storage (IDs 0–6)** | `--disk <path>` (RO), `--disk-rw <path>`, `--disk-overlay <path>`, `--overlay-file <path>`, `--cdrom <iso>`, `--scsi-disk <id>:<path>[:ro\|:rw\|:overlay[=<ovl>]]`, `--scsi-cdrom <id>:<path>`, `--scsi-tape <id>:<path>[:ro\|:rw]` |
| **Ethernet & Serial** | `--eth-user`, `--eth-net <cidr>`, `--eth-hostfwd <tcp\|udp:[haddr]:<hport>-[gaddr]:<gport>>`, `--eth-tap <if>`, `--eth-veth <if>` / `--eth-packet <if>`, `--eth-pcap <if>`, `--eth-chaos <host:port>`, `--eth-mac <xx:xx:xx:xx:xx:xx>` (alias `--mac`), `--eth1 <spec>`, `--eth1-mac <mac>`, `--eth2 <spec>`, `--eth2-mac <mac>`, `--serial-a <spec>`, `--serial-b <spec>`, `--serial-console <spec>`, `--serial-io1-a/b <spec>`, `--serial-io2-a/b <spec>` (`none\|terminal\|script\|tcp-listen:...\|tcp:...\|pipe:...\|file:...\|dev:<path>[,baud[,8N1]]\|pty:[link]\|hdlc-...`) |
| **Display, Audio & Capture** | `--headless`, `--overscan <trim\|full>`, `--no-status-bar`, `--keymap <name>` / `--list-keymaps`, `--mouse-mode <capture\|relative>`, `--no-audio`, `--audio-volume <0..100>` (default `60`), `--record-y4m <path>`, `--record-fps <1..60>` (default `15`), `--dump-pbm <path>`, `--dump-panel-ppm <path>` |
| **Debug, Commands & Snapshots** | `--steps <N>`, `--break <hex_vma>`, `--trace`, `--cmd <cmds\|->`, `--load-user-actions`, `--debug-sock <path>` / `--debug-pipe <name>`, `--debug-tcp <[addr]:port>`, `--no-debug-sock` / `--no-debug-pipe`, `--ckpt-interval <N>`, `--ckpt-max <M>`, `--ckpt-ttl <sec>` |

### POSIX & Win32 / MinGW-w64 Portability Layer
| Header | Purpose & Implementation Split |
| :--- | :--- |
| [emu_os.h](../../emu/include/emu_os.h) | Thread/sync (`pthread` on POSIX vs `CRITICAL_SECTION`, `CONDITION_VARIABLE`, `_beginthreadex` on `_WIN32`), monotonic clock (`clock_gettime` vs `QueryPerformanceCounter`), `emu_aligned_alloc`/`free`, `emu_mlock`/`VirtualLock`, dynamic core loader (`dlopen`/`dlsym` vs `LoadLibraryA`/`GetProcAddress`), `emu_setenv`, `emu_unlink_file`. |
| [emu_io.h](../../emu/include/emu_io.h) | Large-file `>4 GiB` offsets (`emu_fseek64`/`ftell64`/`ftruncate64` -> `fseeko`/`_fseeki64`), thread-safe positional I/O (`emu_pread`/`emu_pwrite` -> POSIX `pread`/`pwrite` vs Win32 `ReadFile`/`WriteFile` with `OVERLAPPED` offset), atomic replacement (`emu_atomic_replace` -> `rename` vs `MoveFileExA(..., MOVEFILE_REPLACE_EXISTING \| MOVEFILE_WRITE_THROUGH)`), `_O_BINARY` stdio helpers. |
| [emu_ipc.h](../../emu/include/emu_ipc.h) + [emu_ipc.c](../../emu/src/shell/emu_ipc.c) | Non-blocking `EmuLocalServer` (`AF_UNIX` `SOCK_STREAM` on POSIX vs overlapped Win32 Named Pipes `\\.\pipe\ivory-xl1200-<pid>`), dual-stack IPv4/IPv6 `EmuTcpListener` (`IPV6_V6ONLY=0` on `::` fallback to `0.0.0.0`, Winsock2 `WSAStartup` on `_WIN32`), unified `EmuEndpoint` (`>0` bytes, `0` would-block, `-1` EOF/error). |

---

## 2. SDL3 Console, Overscan, LED Strip & Y4M Recorder

Implemented in [sdl_console.c](../../emu/src/ui/sdl_console.c) and [keymap.c](../../emu/src/ui/keymap.c):

- **Resizable Letterboxed Viewport & Renderer Fallback**: Renders the 1-bit monochrome XL1200 VRAM (`1152x880` full raster, `36` visible 32-bit words/line) as an `SDL_PIXELFORMAT_ARGB8888` streaming texture with aspect-ratio-preserving letterboxing below the `28 px` top menu bar (or full window height in fullscreen `F11`). `sdl_create_renderer_with_fallback()` tries the default hardware renderer then `"software"`, and on Linux Wayland automatically retries on `x11` (XWayland) if Wayland EGL/Vulkan/software creation fails (unless `SDL_VIDEODRIVER` / `SDL_VIDEO_DRIVER` is explicitly pinned), logging `SDL_GetError()` diagnostics to stderr.
- **Multi-Head VME Color Windows, Tabbed Display Mode & `--color-primary` CCU**: Multiple VME color boards (Univision UDC-3400, FrameThrower, and `IVFB` 1–4 heads) can be attached simultaneously, each opening its own synchronized SDL3 color window (unless `--color-headless` is set). Any extra display — VME color heads, or the B&W debug console when running in `--color-primary` CCU mode — can be docked into the primary window's `26 px` display tab bar (`##tabbar`, `XL1200_TABBAR_HEIGHT`) or popped back out into its own OS window at any time via `View -> Dock <label> as Tab` / `Pop Out <label>`, `Dock All Displays as Tabs` / `Pop Out All Tabs`, or the tab bar's right-aligned `Pop Out` button. When no displays are docked, the tab bar stays hidden (`28 px` top chrome); when one or more displays are docked, top chrome shifts to `54 px` (`28 + 26 px`) and pointer coordinates automatically route to the active tab. With `--color-primary` (`FrameThrower` at base `0`), the FrameThrower head hosts the `28 px` top menu bar and passive LED bezel while the monochrome window starts hidden (`View -> B&W Console (Debug)` toggles it back on).
- **Overscan Modes (`:trim` vs `:full`) & Display Scaling**:
  - `:full`: renders the full `1152x880` framebuffer (`1152x908` when the `28 px` LED bezel is enabled).
  - `:trim`: crops the Genera dark overscan border to the active `1024x846` console region at `(61, 18)` (`1024x874` with LED bar), keeping both `tv:main-screen` and `tv:who-line-screen` unclipped. Toggleable live via `View -> Toggle Overscan Trim` or `:overscan` / `--overscan`, alongside display scaling and optional B&W CRT presentation modes.
- **Passive XL1200 Status LED Bezel (`XL1200_STATUS_BAR_HEIGHT = 28 px`)**: Mirrors physical front-panel telemetry without interactive controls inside the bezel (`render_status_bar_snap` in [sdl_console.c](../../emu/src/ui/sdl_console.c#L707)):
  - **PWR**: `PANEL PWR` (green when powered on; amber when powered off)
  - **MAIN CPU**: `FAULT` (red), `RUN` (green), `U1`, `U0` (Merlin-II diagnostic LEDs `<3:0>`)
  - **I/O BOARD**: `+12V` (green when powered on), `RCV` (amber, serial/eth RX activity), `CD` (amber, carrier/net), `XMT` (amber, TX activity), `SCSI` (green, WD33C93 activity)
  - **Right-Side Pills**: `CAP` (when mouse captured), execution state (`POWER OFF`, `HALT`, or `PAUSED`), `LED:0xX`, `NET:USR|TAP|PKT`, `TAPE`/`TP:-`, `CD`/`CD:-`, `DISK:RO|RW|OVL` / `NxDISK`, and active keyboard mapping tag (`KM:<TAG>`).
- **1:1 Mouse Capture & Uncaptured `IVPV` Multi-Head Mode**:
  - Clicking inside the active VRAM rectangle while powered on and running enters `SDL_SetWindowRelativeMouseMode(true)` (`CAP`), forwarding relative `(dx, dy)` + 3-button (`L/M/R`) packets directly to `console_hw`.
  - When `--vme-ivpv` is enabled and Genera enables `PV_CTRL_ABS_MOUSE_EN`, `Xl1200PvMouseSink` streams uncaptured absolute `(screen_id, x, y, buttons, wheel)` coordinates across both monochrome and VME color windows without grabbing the host pointer.
  - Pressing **Right Ctrl (`R-Ctrl`)** alone releases capture cleanly without passing the modifier to the guest.
  - Pausing the CPU or opening a UI menu automatically releases relative mouse mode.
- **Multi-Profile Keyboard Mapping Engine ([ivory_keymap.h](../../emu/include/ivory_keymap.h), [keymap.c](../../emu/src/ui/keymap.c))**:
  - Translates host SDL3 scancodes into physical Symbolics SLB press/release packets (`0..0127`) across **9 selectable profiles** (`IVORY_KEYMAP_COUNT = 9`):
    1. `xl1200` (`[XL]`) — Symbolics XL1200 / Lisp Machine layout
    2. `nxp-default` (`[NXP]`) — Default X/Genera workstation mapping
    3. `ncd-n101` (`[NCD]`) — NCD N101 X terminal
    4. `nds` (`[NDS]`) — NDS terminal mapping
    5. `sun-type-4` (`[SUN4]`) — Sun Type 4 workstation keyboard
    6. `sgi-iris` (`[SGI]`) — SGI IRIS keyboard
    7. `pc-101` (`[PC]`) — Standard PC-101 layout (default modifier/bucky ergonomics on modern PCs)
    8. `mac-ext` (`[MAC]`) — Apple Extended Keyboard
    9. `nxp-ascii` (`[ASC]`) — ASCII key-sequence mode with one-shot bucky modifier arming (`Shift`/`Ctrl`/`Meta`/`Super`/`Hyper`/`Symbol`)
- **Async YUV4MPEG2 (`.y4m`) Video & Virtual-Clock `.wav` Recorder (`Xl1200VideoRec`)**:
  - Writes standard `YUV4MPEG2 W<w> H<h> F<fps>:1 Ip A1:1 C420mpeg2` headers (`fps` clamped to `1..60`, default `15`, capturing either the monochrome display + LED bezel or an active VME color head) with an optional synchronized 48 kHz 16-bit mono `.wav` audio sidecar from `sdl_audio.c`.
  - Double-buffered 2-slot frame snapshot ring (`VIDEO_REC_RING_SLOTS = 2`) offloads ARGB -> BT.601 YUV420 planar conversion and disk writes to a dedicated worker thread so video capture never stalls CPU stepping or UI rendering.

---

## 3. `microui` 4-Window Workbench UI (`emu/src/ui/ui_*.c`, `ivory_ui*.h`)

The immediate-mode overlay uses vendored `rxi/microui` v2.02 rendered into an SDL3 texture atlas with PackBits-RLE-compressed 2× HiDPI antialiased proportional Inter typography and icon atlases (`emu/src/ui/ui_font_atlas.c`) via a `28 px` (`XL1200_TOP_MENUBAR_HEIGHT`) top menu bar and **4 floating windows** (`Machine Setup`, `Serial Console`, `Keyboard Reference`, and `s7 Listener`):

### Top Menu Bar (`ui_draw_top_menubar`, hidden in `F11` Fullscreen)
- **Menus**:
  - `Machine`: `Machine Setup...`, `Open Config (.scm)...`, `Recent Machines...`, `Save Config`, `Save Config As...`, `Power On` / `Pause / Resume`, `Send NMI (Drop to FEP)`, `Warm VME Reset`, `Cold Power Reset`, `Quit`
  - `Actions`: dynamic entries for every `(define-action ...)` registered in `s7` (showing `[hotkey]`), `Load Script (.scm)...`, `Reload Action Scripts`, `Cancel Running Actions`, `s7 Listener...`, `Save Snapshot...`, `Load Snapshot...`, `Save Screenshot...`, `Hot-Reload Core`
  - `View`: `Toggle Fullscreen (F11)`, `Toggle Overscan Trim`, `Toggle Status LED Bezel`, `Large UI Font (18px)` toggle, `Keyboard Mapping...` (9-profile `TOP_MENU_KEYMAP` picker), `Show Color Monitor` (per head), `B&W Console (Debug)` (in `--color-primary` mode), per-display `Dock <label> as Tab` / `* Pop Out <label>` and `Dock All Displays as Tabs` / `Pop Out All Tabs`, `Mute Console Audio`, `Scaling: ...`, `Resize Window 1:1 Native`, `B&W CRT: ...`, `Release Hotkey: ...`, `Serial Console...`, `Keyboard Reference...`, `s7 Listener...`
- **Quick Controls**: `| Stop Task` (shown while Scheme coroutines are active), crimson **`Stop REC mm:ss`** (shown while `.y4m` video recording is active), **`Bug Dump`** (writes a plain directory bundle pre-named `ivory-bug-report-YYYYMMDD-HHMMSS`), `Power On` / `Pause` / `Resume` button, `KM:<badge>` quick keymap selector, and live status hint / compact FrameThrower badge.

### 4 Floating Workbench Windows
1. **`Machine Setup`** — Four tabs (`Open .scm...`, `Save`, `Save As...`, `Clone / Save As...`, `Save & Power On`):
   - `[Identity & NVRAM]`: Machine name, Merlin Main/IO serials, IO part number, `IO0 Mfg/Func Rev`, `IO0 Minor Rev`, `IO0 Mfg Days`, `Sony Monitor` toggle, Symbolics MAC (`08:00:05:..`) with `Gen Symbolics MAC` button, NVRAM file picker (`Browse...`), `Historical RTC` year override, `-28y Y2K shift`, and `Save NVRAM Now`.
   - `[Firmware & Memory]`: `Boot PROM low` (`115988` or combined `rom.dump`), `Boot PROM high` (`115989`), `IFEP Kernel`, RAM presets (`8`–`256 MW` + live bank split), `I/O Boards` cycle (`1..3`, noting `IO2: Eth+Ser`), `Realtime Microsecond Clock`, `CPU Idle-Yield Power Saving`, `Overscan Trim`, `Host Key Repeat (Typematic)`, VMEbus expansion toggles (`Univision`, `FrameThrower` boards/FPU/AVP/video-in, `IVPV`, `IVFB`), and `Console Audio`.
   - `[Disks & Storage]`: Dynamic 4-bus disk attachment tabs (`IO0 SCSI`, `IO0 ESDI`, `IO1 SCSI`, `IO1 ESDI`) with `Empty` / `Disk` / `CD-ROM` / `Tape`, `RW` / `RO` / `Ovl` modes, native `Browse...`, `Apply Disk Changes Live`, 2-click `Commit Ovl` / `Reset Ovl`, and a built-in **Create Disk / Tape Image** panel (quick sizes + 5 ESDI / 5 SCSI XL1200 drive presets reporting authentic hardware identifiers via ESDI `Request Configuration` and SCSI `INQUIRY`).
   - `[Net & Serial]`: Live configuration for IO0/IO1/IO2 Ethernet interfaces (mode, interface/host, MAC) and all 7 serial channels (IO0 Ch.A/Ch.B, Console SLB Ch. 2, IO1 Ch.A/Ch.B, IO2 Ch.A/Ch.B) with `Apply Net & Serial Now`.
2. **`Serial Console`** (`ui_serial_term.c`) — Passive/bidirectional ANSI-stripped terminal tap across IO0 Ch.A/Ch.B, Console SLB Ch. 2, and IO1/IO2 serial channels, displaying `DEV`/`PTY` badges, active PTY slave paths, and live DUSCC line parameters (`baud`, framing, protocol).
3. **`Keyboard Reference`** (`ui_kbd_sheet.c`) — Interactive 88-key Symbolics keyboard layout with sticky modifier latching and custom `s7` `(define-soft-key ...)` buttons.
4. **`s7 Listener`** (`ui_repl.c`) — Pure-C11 `s7` Scheme REPL with caret editing, 16-entry `Up`/`Down` history recall, `Tab` completion via `(emu/complete prefix)`, live paren-balance pill (ignoring strings/comments), auto-scrolling 32 KiB transcript, `Copy`, `Clear`, and discoverability chips (`(emu/state)`, `(emu/help)`, `(emu/actions)`, `Reload Actions`).

### Directory-Based Beta Bug Report (`ivory_bug_report.h`, `bug_report.c`)
Clicking **`Bug Dump`** in the top menu bar (or running `bug-report [dir]` over live debug IPC or `(emu/export-bug-report [dir])` from `s7`) creates a plain directory bundle (`ivory_bug_report_save_dir()`) containing:
- `README.txt` — manifest and privacy notice for beta testers
- `report.txt` — UTC timestamp, host/build/CPU accel tier, Ivory Rev 4 CPU & W3x64 FPA registers, decoded trap context, non-zero scratchpad, symbolic disassembly around `PC`, control stack backtrace, and peripheral diagnostics
- `config.scm` — privacy-sanitized machine configuration formatted via `emu_script_format_machine_config(cfg, true, ...)`
- `screen.ppm` — XL1200 monochrome VRAM + front-panel LED strip screenshot
- `color-screen.ppm` — VMEbus color display framebuffer capture (plus `color-screen-head<N>.ppm` for multi-head `IVFB` when active)
- `nvram.bin` — raw 2 KiB Mostek MK48T02 NVRAM dump
- `state.snap` — sparse binary machine snapshot (when powered on; load directly via `ivory-xl1200 --load state.snap`)

### Input & Native File Dialog Safeguards
- **Native SDL3 File Dialogs**: `SDL_ShowOpenFileDialog` and `SDL_ShowSaveFileDialog` run asynchronously on SDL's worker thread and enqueue results that `ui_drain_dialog_result()` safely consumes on the Main Thread inside `ui_overlay_render()`.
- **Text-Input Focus Gate**: `SDL_StartTextInput` activates **only** when a `microui` textbox holds focus and hardware mouse capture is inactive, preventing desktop dead-keys or text events from bleeding into Lisp keyboard scancodes.
- **Dropdown Click-Through Guard**: Clicking outside an open menu dropdown dismisses it (`last_click_dismissed_menu = true`) and consumes that mouse-down event (`ui_overlay_allow_mouse_capture` returns `false`), so closing a menu never accidentally captures the mouse cursor into Genera.

---

## 4. `s7` Scheme Config & Cooperative Workbench (`emu_script.c`, `ivory_script.h`)

### `(define-machine ...)` S-Expression Schema
Machine configurations (see [emu/xl1200.scm.example](../../emu/xl1200.scm.example)) are real `s7` Scheme files loaded before emulation starts:

```scheme
(define-machine
  :name         "Symbolics XL1200"
  :serial       1042
  :mfg-days     4520
  :io-serial    2042
  :io-part      1200
  :io-rev       '(2 1 0)
  :monitor      :philips
  :mac          "08:00:05:11:22:33"
  :nvram        "xl1200-nvram.bin"
  :rtc-offset   (emu/rtc-year 1993)
  :ram-mw       32
  :rom          '("../ivory-fep-roms/fep330/115988-e.bin"
                  "../ivory-fep-roms/fep330/115989-e.bin")
  :kernel       #f
  :snapshot     #f
  :clock        :realtime
  :idle-yield   #t
  :autostart    #f
  :color        :framethrower     ; :none | :univision | :framethrower | '(:board #xBASE)
  :framethrower-boards :auto      ; :auto (4B secondary / 1B CCU) | 1 | 4
  :color-primary #f
  :color-headless #f
  :univision-size '(1280 1024)
  :vme-ivpv     #t
  :vme-ivfb     #f                ; #f | #t | 0..4
  :ivfb-heads   1
  :pv-host-dir  #f
  :audio        #t
  :audio-volume 60
  :overscan     :trim
  :keymap       :pc-101
  :mouse-mode   :capture
  :scsi         '((0 :disk "genera-sys.dsk" :mode :overlay :overlay "genera-sys.ovl")
                  (4 :cdrom "genera-8-3.iso"))
  :net          '(:mode :user :cidr "10.0.2.0/24" :hostfwd ("tcp:2023:23"))
  :eth1         #f                ; optional IO1 Ethernet spec + :eth1-mac
  :eth2         #f                ; optional IO2 Ethernet spec + :eth2-mac
  :serial-a     "none"
  :serial-b     "none"            ; also :serial-console, :serial-io1-a/b, :serial-io2-a/b
  :debug-local  #t
  :debug-tcp    #f
  :ckpt         '(:interval 0 :max 64 :ttl 0))
```

Supported `:rom` forms: a single string (`"rom.dump"` or `"115988-e.bin"` with automatic `115989` sibling probing), a 2-element list `'("115988-e.bin" "115989-e.bin")`, or `#f`. `:ram-mw` accepts `1..776`. Optional `:eco #x...`, `:vme-univision`, `:vme-framethrower`, `:framethrower-boards` (`:auto` | `1` | `4`), `:kernel`, `:snapshot`, and `:autostart #t` are also supported and persisted when configured. In unpack-and-run release bundles, `xl1200.scm` is auto-discovered next to the bundle root (`<exe_dir>/../xl1200.scm`), `emu_script_eval_file()` adds the config's `base_dir` to s7 `*load-path*`, and `scripts/genera-autoinstall.scm` is prepackaged into the GUI **Actions** menu via `*xl-gui-action-mode*`.

### Surgical Byte-Span `Save Config` & `prelude.scm` Sole S-Expression Parser
`emu/src/shell/prelude.scm` (embedded at build time into `build/gen/emu_prelude.inc`) is the **sole S-expression parser** in the emulator — there are no custom C S-expression lexers. It owns:
- User preferences (`prefs.scm` via `(emu/%parse-prefs-string)`),
- Surgical `(define-machine ...)` splicing (`(emu/%splice-define-machine)` using `s7` `read` + `port-position`) preserving all surrounding comments, `(define-action ...)`, `(emu/on-boot ...)`, and custom Scheme helpers verbatim,
- Config formatting (`(emu/format-machine-config :redact-paths #t|#f)` shared by both `Save Config` and `bug_report.c`),
- Introspection & completion (`(emu/actions)`, `(emu/complete prefix)`, `(emu/help [prefix])`), and
- Drop-in action scripts in `$CONFIG_DIR/action-scripts/*.scm` (`(emu/load-action-scripts!)` / `(emu/reload-action-scripts!)`, auto-loaded in GUI mode or with `--load-user-actions`).

### `(define-action ...)` & Pure-Scheme `call/cc` Cooperative Scheduler
User-defined macros in `.scm` files (or `$CONFIG_DIR/action-scripts/*.scm`) register GUI menu items + hotkeys in the `Actions` menu:

```scheme
(define-action quick-checkpoint (:label "Take Checkpoint" :hotkey "F5")
  (emu/cmd "ckpt take quick"))
```

Non-blocking automation uses pure Scheme first-class continuations (`call/cc`) in `emu/src/shell/prelude.scm`:
- `(emu/spawn label thunk)` and `emu/yield-until` suspend tasks in `*emu-tasks*` and compute the earliest target instruction count (`*emu-script-step-ceiling*`) via `emu/%recompute-ceiling!`.
- In continuous GUI/runtime execution, `emu_thread` runs uninterrupted up to that ceiling (`rt.script_step_ceiling`), then `main` ticks ready tasks via `emu_script_tick()`, resuming each continuation cleanly without blocking SDL events or UI frames.
- In `--steps` / synchronous runs (`*emu-yield-esc*` is `#f`), `emu/yield-until` falls back to `emu/%run-sync-until!` using `emu/%sync-step!`.
- Exposed primitives include:
  - State, registers & symbolic inspection: `emu/state`, `emu/pc`, `emu/instr-count`, `emu/halted?`, `emu/paused?`, `emu/reg`, `emu/vma`, `emu/pma`, `emu/word`, `emu/disasm`, `emu/bt-sym`, `emu/inspect`, `emu/trap-info`
  - Execution, resets & lifecycle: `emu/pause`, `emu/resume`, `with-paused-cpu`, `emu/nmi`, `emu/warm-reset`, `emu/power-reset`, `emu/nvram-save`, `emu/quit`
  - Waits & automation: `emu/wait-steps`, `emu/wait-until`, `emu/wait-pc`, `emu/wait-leds`, `emu/wait-vram-change`, `emu/wait-vram-stable`, `emu/wait-genera-idle`, `emu/wait-serial-text` (alias `emu/wait-serial`), `emu/cancel-task!`
  - Input & serial: `emu/key`, `emu/keydown`, `emu/keyup`, `emu/chord`, `emu/type-line`, `emu/send-keys`, `emu/mouse`, `emu/serial-set`, `emu/serial-read`, `emu/serial-write`, `emu/serial-drain!`, `emu/serial-buffer`, `emu/serial-clear!`
  - Media, RTC & audio: `emu/attach-cdrom`, `emu/attach-disk`, `emu/detach-scsi`, `emu/overlay-commit`, `emu/overlay-reset`, `emu/fep-info`, `emu/fep-create`, `emu/disk-create-blank`, `emu/tape-create`, `emu/drive-presets`, `emu/rtc-year`, `emu/rtc-shift-28y`, `emu/audio-muted?`, `emu/audio-mute!`, `emu/audio-volume`, `emu/audio-volume!`, `emu/audio-beep`
  - Hooks & escape hatch: `emu/on-boot`, `emu/on-halt`, `emu/on-break`, `emu/on-watch`, `emu/cmd` (dispatches any `debug_ctl` line command synchronously)

---

## 5. Live Debug IPC, Puppet Mode & Time-Travel Snapshots

### Unified `DebugCtlSink` Transports ([debug_ctl.c](../../emu/src/shell/debug_ctl.c), [scripts/xl1200-ctl.py](../../scripts/xl1200-ctl.py))
Every command handler writes into a unified `DebugCtlSink` spanning four frontends simultaneously:
1. **Local socket / pipe** (enabled by default unless `--no-debug-sock` / `:debug-local #f`):
   - POSIX: `AF_UNIX` stream socket `/tmp/ivory-xl1200-<pid>.sock` (cleaned up on exit)
   - Windows: Win32 Named Pipe `\\.\pipe\ivory-xl1200-<pid>`
2. **Dual-stack TCP listener** (`--debug-tcp [host:]port` or `:debug-tcp`): `0.0.0.0:port` / `[::]:port` via `EmuTcpListener`.
3. **Command mode** (`--cmd "<cmds|->"`): semicolon/newline script execution against the exact same `s7`-dispatched parser (`emu_script_dispatch_ctl()`).
4. **`s7` bridge** (`emu/cmd "..."`): direct in-process invocation without socket overhead.

Client convenience helpers:
- **CLI & REPL**: `python3 scripts/xl1200-ctl.py [--list | --sock PATH | --pipe NAME | --tcp HOST:PORT] [COMMAND...]` (cross-platform Linux/macOS/Windows one-shot & interactive REPL; also evaluates any leading `(` `s7` Scheme expression directly over IPC; see [`docs/TROUBLESHOOTING.md`](../TROUBLESHOOTING.md)).
- **MCP Server for AI Agents**: `python3 scripts/xl1200-mcp.py` (or `nix run .#mcp`) exposes all `debug_ctl` commands, `s7` Scheme evaluation, simultaneous multi-instance execution, and built-in pure-Python PNG screenshot capture over standard MCP stdio JSON-RPC 2.0 with zero external dependencies (see [`docs/MCP_SERVER.md`](../MCP_SERVER.md)).

### Live Debug Command Reference (`debug_ctl.c` `help`)
| Group | Commands |
| :--- | :--- |
| **Execution & State** | `state` / `status`, `pause`, `cont` / `resume`, `step [N]`, `wait-vram <max> [chunk]`, `nmi`, `reset`, `power-reset`, `power-on`, `quit` |
| **Breakpoints & Watchpoints** | `break <hex>` / `del <hex>` / `clear` / `list` (up to `8` VMA breakpoints); `watch pma\|vma <hex>` / `list` / `clear [idx]` (up to `4` write watchpoints) |
| **Symbolic Debug & Profiling** | `regs`, `disasm [--lisp] [vma] [count]`, `bt [max_frames]`, `bt-sym [max_frames]`, `inspect <hex_vma>`, `trap-info`, `mem <hex_vma> [count]`, `pma <hex_pma> [count]`, `hw`, `sample [N]` (top-16 hot PCs), `sample-sym [samples] [step_k] [out.folded]` (top-20 hot functions + flamegraph export), `bug-report [dir]`, `trace on\|off` |
| **Hardware & Settings** | `clock [realtime\|deterministic]`, `idle-yield [on\|off\|status]`, `keymap [status\|list\|set <name>]`, `audio [on\|off\|mute\|unmute\|volume <0..100>\|test [ms]\|status]`, `vme-list`, `scsi ...`, `disk ...`, `serial ...`, `reload [path]` |
| **Paravirtual (`IVPV`)** | `pv-status`, `pv-mouse <sid> <x> <y> [btn] [whl]` |
| **Input & Media Capture** | `type <text>`, `key <name>`, `keydown <name>`, `keyup <name>`, `mouse <dx> <dy> [btn]`, `serial-rx <ch> <hex>`, `record start <path> [fps] [audio\|no-audio\|color\|bw] \| stop \| status`, `dump <path.pbm>`, `dump-panel <path.ppm>`, `color-dump [head] <path.ppm>` |
| **Checkpoints & `.snap`** | `ckpt [take [lbl]\|list\|config\|purge\|pin\|unpin\|del\|clear]`, `rewind [id\|-N]`, `goto <instr>`, `save <path>`, `load <path>` |

### COW Checkpoints, Deterministic Replay & `.snap` v2 Binary Format ([snapshot.c](../../emu/src/shell/snapshot.c), [ivory_snapshot.h](../../emu/include/ivory_snapshot.h))
- **256-Word COW Dirty-Page Checkpoints (`IvoryCheckpointStore`)**: Checkpoints deduplicate unmodified `256`-word Ivory pages across Main RAM, expansion banks (`Mem0..2`), VRAM, ROM, and SCSI overlays using page-hash refcounting, tracking unique page memory and eviction via `--ckpt-max` / `--ckpt-ttl` / `pin`.
- **Deterministic Input Replay (`rewind` / `goto`)**: Keyboard packets, mouse deltas, serial RX bytes, NMI, warm resets, and timer ticks are logged against `cpu->instr_count` in `store->input_log`. `goto <instr>` locates the nearest preceding checkpoint and deterministically replays logged hardware inputs step-exact up to the requested instruction count.
- **Sparse `.snap` Binary Format (`IVORY_SNAP_MAGIC = 0x59525649`, `"IVRY"`, v2 only — v1 rejected with `IVORY_ERR_BAD_FORMAT`)**:
  - `24`-byte header: `[magic:u32, version:u32 (2), payload_size:u64, fnv1a_64(payload):u64]`
  - Payload: struct/size guard metadata -> host-pointer-sanitized `IvoryCpu`, `MerlinBoard`, `boot_comm`, `map_cache` -> `io_sram` & `scsi_io_buf` -> sparse non-zero `256`-word pages for `boot_prom`, Main `ram`, and `vram` -> per-target sparse SCSI overlays -> deterministic `IvoryInputEvent` log -> **`EBNK`** (`0x4B4E4245`) sparse expansion memory bank pages (`Mem0..2`) -> optional trailing tagged chunks: **`VME0`** (`0x30454D56`, VMEbus cards: Univision, FrameThrower `VFT0`, `IVPV`, `IVFB`), **`ESDI`** (`0x49445345`, DP8466 ESDI controller), **`XIO0`** (`0x304F4958`, expansion I/O Boards 1–2), and **`SEXT`** (`0x54584553`, extended DUSCC/SLB serial state).
