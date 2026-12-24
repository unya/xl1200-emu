# Troubleshooting & Live Debug Guide

This guide is designed for both **human beta testers** and **AI coding assistants** (Antigravity, Claude Code, Codex CLI, Cursor, etc.) running `ivory-xl1200` on **Linux/POSIX** or **Windows**.

---

## 1. One-Click Bug Reporting (`Bug Dump`)

When reporting a crash, hang, graphics glitch, or Genera error, capture a self-contained diagnostic archive:

- **GUI**: Click **`Bug Dump`** in the top menu bar, open **Debug → Save Bug Dump (.zip)...**, or open **Debug → Debug & Snapshots** and click **`Save Bug Dump (.zip)...`**.
- **Live IPC**:
  - Unix: `python3 scripts/xl1200-ctl.py bug-report /tmp/xl1200-bug.zip`
  - Windows / TCP: `python3 scripts/xl1200-ctl.py bug-report C:\Temp\xl1200-bug.zip`

### Privacy Guarantees
`ivory-bug-report-*.zip` contains **only** diagnostic state:
- `README.txt` — manifest and privacy notice.
- `report.txt` — CPU/FPA registers, active trap context (mode, vector, handler, Rev 4 microstate), **symbolic disassembly around `PC`**, top 32 control-stack words with Genera object summaries, **16-frame symbolic backtrace**, and Merlin-II/Memory-Banks/SCSI/Ethernet/VMEbus/Color/FrameThrower/`IVPV`/Audio/Serial status.
- `config.scm` — privacy-sanitized machine configuration (basenames only; host directory prefixes stripped).
- `screen.ppm` — 1bpp monochrome VRAM + LED strip capture.
- `color-screen.ppm` — VMEbus color monitor framebuffer capture (plus `color-screen-head<N>.ppm` for multi-head `IVFB`, included when a color display is active).
- `nvram.bin` — 2 KiB Mostek MK48T02 NVRAM dump.
- `state.snap` — sparse `.snap` v2 emulator state snapshot (omitted if powered off).

**Zero copyrighted ROMs, `.ilod` worlds, or disk images are ever included.**

---

## 2. Connecting to Live Debug IPC (Linux/macOS & Windows)

`ivory-xl1200` exposes a non-blocking debug/control IPC server simultaneously on:
1. **Local IPC** (enabled by default unless `--no-debug-sock` / `--no-debug-pipe` is passed):
   - **Linux/POSIX**: `AF_UNIX` socket at `/tmp/ivory-xl1200-<pid>.sock` (`chmod 0600`).
   - **Windows**: Win32 Named Pipe at `\\.\pipe\ivory-xl1200-<pid>`.
2. **Dual-Stack TCP** (opt-in via `--debug-tcp 127.0.0.1:12345` or `:debug-tcp "127.0.0.1:12345"` in `xl1200.scm`).

### Cross-Platform Client (`scripts/xl1200-ctl.py`)

```bash
# List active local instances (AF_UNIX on Linux/macOS, Named Pipes on Windows)
python3 scripts/xl1200-ctl.py --list

# Basic read-only inspection
python3 scripts/xl1200-ctl.py state
python3 scripts/xl1200-ctl.py regs
python3 scripts/xl1200-ctl.py trap-info
python3 scripts/xl1200-ctl.py bt-sym 16
python3 scripts/xl1200-ctl.py disasm
python3 scripts/xl1200-ctl.py disasm --lisp 0xF8007162 16
python3 scripts/xl1200-ctl.py inspect 0xF8007162
python3 scripts/xl1200-ctl.py vme-list
python3 scripts/xl1200-ctl.py pv-status
python3 scripts/xl1200-ctl.py audio status
python3 scripts/xl1200-ctl.py color-dump /tmp/color.ppm

# Over TCP (works identically on Linux, macOS, and Windows PowerShell)
python3 scripts/xl1200-ctl.py --tcp 127.0.0.1:12345 state

# Explicit Windows Named Pipe
python scripts\xl1200-ctl.py --pipe \\.\pipe\ivory-xl1200-12345 bt-sym
```

### Lightweight Profiling (`sample-sym`)

To profile a slow Genera operation with **0% idle overhead** (sampling runs strictly on demand):

```bash
python3 scripts/xl1200-ctl.py sample-sym 300 100 /tmp/genera.folded
```

- Prints a sorted top-20 hot-functions summary immediately.
- Writes standard Brendan Gregg `.folded` stack lines (`ROOT;CALLER;CALLEE count`) to `/tmp/genera.folded`, which you can drop straight into [speedscope.app](https://www.speedscope.app/) or `flamegraph.pl`.

---

## 3. Common Beta-Tester Issues & Triage Playbook

| Symptom | Root Cause | Fix / Workaround |
| :--- | :--- | :--- |
| **GUI starts with `POWER OFF` badge** | Interactive GUI mode intentionally starts powered off so users can configure ROM/disks first. | Click **Machine → Power On** (or pass `--autostart` / `:autostart #t`). |
| **Missing or swapped Boot PROM (`115988`+`115989`)** | Authentic XL1200 firmware is split across two sequential 64 KiB EPROMs (`115988` low `0x00000..0x0FFFF`, `115989` high `0x10000..0x1FFFF`) or combined 128 KiB `rom.dump`. | Pass `--rom 115988-e.bin --rom-hi 115989-e.bin` (a lone `115988-*` auto-pairs `115989-*`, and swapped chips are auto-detected), or use the clean-room open-source Boot PROM in `prom/`. |
| **Genera disk error `277684738` (`0x108D2202`, `%Merlin-SCSI-data-protect`)** | SCSI disk attached read-only (`:ro` default); Genera opens `FREE-PAGES.FEP` for overwrite on mount. | Attach writable disks with `:rw` (or `:overlay #t` for copy-on-write safety). |
| **Unpatched Genera 8.3 clock prompt (`Unable to get time...`)** | Unpatched `Genera-8-3.ilod.1` rejects RTC years `>= 2000`. | Pass `--rtc-y2k-shift` (shifts RTC by `-28` years), set `:rtc-offset (emu/rtc-shift-28y)` or `:rtc-offset (emu/rtc-year 1995)` in `xl1200.scm`, or type `MM/DD/YYYY HH:MM:SS` + Return. |
| **`Show FEP Directory` appears hung on large (9 GB) drives** | Genera counts free-page bitmap bits one-by-one on first directory display (~4 min once per boot, then cached). | Check `bt-sym` / `sample-sym` before assuming a deadlock — you will see bit-counting activity in `FEP-ACCESS-PATHS`. |
| **`Disk Restore` arithmetic trap (`#o200`) on >2047 MiB paging file** | 32-bit signed fixnum `OP_MULTIPLY` overflow in FEP `Disk Restore`. | Keep individual paging files `<= 2047 MiB`. |
| **Blank window, Wayland EGL failure, or renderer error on Linux/Windows** | Host GPU driver / bundled glibc mismatch (e.g. Nix/portable Linux bundle vs `/run/opengl-driver`) or outdated OpenGL driver. | `sdl_console.c` automatically falls back from hardware to `"software"` rendering, and on Linux Wayland retries on X11/XWayland automatically (unless `SDL_VIDEODRIVER` / `SDL_VIDEO_DRIVER` is set), printing `SDL_GetError()` diagnostics to stderr. To force a backend explicitly, launch with `SDL_VIDEODRIVER=x11` and/or `SDL_RENDER_DRIVER=software`. |
| **B&W console window hidden when using `--color-primary`** | FrameThrower CCU primary console mode (`--color-primary`) intentionally starts with the secondary monochrome window hidden. | Open **View → B&W Console (Debug)** in the FrameThrower window menu bar to show it live. |
| **S-Geometry / S-Graphics wireframe squashed 1:8 and tiled 7× in rainbow colors, `Overlays` traps (`TV:SHEET-GET-LOCK`), or `Shade`/`Render` leaves `Geometry Color Window` white** | Running the S-Graphics suite (`S-Geometry`, `S-Dynamics`, `S-Render`, `S-Paint` in `animation-mac-6-2*.ilod`) on an 8-bit FrameThrower CCU primary console (`--color-primary`, `MANAGED-PHOTON-FB-SCREEN`) hits a guest software assumption: S-Geometry hardcodes its double-buffer (`3D::TEMP-SHEET`) and overlay buffer (`3D::OVERLAY-SHEET`) as `ART-1B` (`771×1024`) for a 1-bit monochrome console. Blitting 128-byte-wide `ART-1B` rows directly onto an `ART-8B` (`917×693`) CCU screen array writes raw monochrome bit-bytes as 8-bit CLUT indices and tiles them every 128 pixels, `3D:OVERLAY-MIXIN` passes the raw `ART-1B` array to `TV:SHEET-GET-LOCK`, and `Output → Shade/Render` expects a separate color screen rather than an 8-bit managed console window. | Boot with the **1-bit monochrome B&W display as the primary console** (omit `--color-primary`) and attach FrameThrower as the separate **4-board 32-bit color monitor** (`--color framethrower --framethrower-boards 4 --framethrower-mode lle --framethrower-fpu`). In S-Geometry, right-click the gray background (`S-Frame → set configuration → Geometry`) if only `3d Live Window 1` is visible. |
| **Host audio glitch or unwanted beeper output** | SDL3 audio backend issue or noisy guest bell loops. | Launch with `--no-audio`, adjust `--audio-volume <0..100>`, toggle **View → Mute Console Audio**, or run `audio mute` over live IPC. |
| **Windows Defender / Firewall prompt on `--debug-tcp`** | TCP debug listener binds local port. | Bind strictly to loopback (`--debug-tcp 127.0.0.1:12345`) or use the default local Named Pipe (`\\.\pipe\ivory-xl1200-<pid>`). |

---

## 4. Inspecting an Attached `ivory-bug-report-*.zip`

```bash
unzip -l ivory-bug-report-*.zip
unzip -p ivory-bug-report-*.zip '*/report.txt' | less
```

Check in order:
1. `[Ivory Rev 4 CPU State]` → `status`, `trap_context` (mode, vector, handler, Rev 4 microstate).
2. `[Instruction Window Around PC]` → exact `=>` instruction and surrounding disassembled code.
3. `[Symbolic Control Stack Backtrace]` → caller chain (`#00..#15`) with resolved Genera function names and offsets.
4. `[Merlin-II / SCSI / Ethernet]` & VME/Color/`IVPV` sections → attached targets, `:ro` flags, RAM banks, IRQ pending bits, LEDs, VME card state, and `color-screen.ppm` (when a color monitor is active).
