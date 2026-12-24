---
name: xl1200-live-debug
description: Inspect or automate a running C11 XL1200 emulator via Unix AF_UNIX sockets, Windows Named Pipes, or dual-stack TCP (--debug-tcp), run fast preloaded-snapshot Serial Ch.B Genera Lisp tests via scripts/xl1200-test-eval.sh, disassemble 40-bit Ivory code, resolve Genera symbols/backtraces/traps, profile hot functions with sample-sym, verify and hot-reload libivory_core, and diagnose FEPFS/LMFS/CD-ROM behaviors.
---

# XL1200 Live Debugging, Symbolic Inspection & Genera Diagnostics

Cross-platform, agent-agnostic workflow for Linux/POSIX and Windows (Antigravity, Claude Code, Codex CLI, Cursor, or manual shell). See [`docs/TROUBLESHOOTING.md`](../../../docs/TROUBLESHOOTING.md) for the beta-tester handbook.

## 1. Read-Only Live Inspection (Unix, Windows & TCP)

Never kill, pause, reset, or send keyboard input to a running user emulator unless explicitly asked.

- **Linux / POSIX (`AF_UNIX`)**:
  ```bash
  python3 scripts/xl1200-ctl.py --list
  python3 scripts/xl1200-ctl.py --sock /tmp/ivory-xl1200-<pid>.sock state
  ```
- **Windows (Named Pipe)**:
  ```powershell
  python scripts\xl1200-ctl.py --list
  python scripts\xl1200-ctl.py --pipe \\.\pipe\ivory-xl1200-<pid> state
  ```
- **Cross-Platform TCP (`--debug-tcp 127.0.0.1:12345`)**:
  ```bash
  python3 scripts/xl1200-ctl.py --tcp 127.0.0.1:12345 state
  ```
- **Multi-Instance MCP Server (`scripts/xl1200-mcp.py`)**: Zero-dependency Python 3 stdio MCP server exposing all `debug_ctl` + `s7` commands, parallel `multi_exec` / `multi_screenshot`, and built-in PNG screenshot encoding across multiple simultaneous instances (also packaged via `nix run .#mcp`; see [`docs/MCP_SERVER.md`](../../../docs/MCP_SERVER.md)).

### Symbolic Debugging, Disassembly & Profiling Commands

```bash
CTL="python3 scripts/xl1200-ctl.py"   # add --sock, --pipe, or --tcp as needed

$CTL state                            # paused/halted/PC/FP/LP/SP/LEDs/SCSI/VRAM
$CTL regs                             # full CPU register dump
$CTL trap-info                        # trap mode, vector name, handler symbol, Rev 4 microstate
$CTL disasm                           # compact disassembly around PC (or: disasm 0xF8007162 16)
$CTL disasm --lisp 0xF8007162 16      # canonical S-expression output compatible with tools/ivasm/
$CTL bt-sym 16                        # stack-cache-aware symbolic Genera backtrace
$CTL inspect 0xF8007162               # decode CDR/DTP/pointer + symbol/string/function summary
$CTL hw                               # Merlin-II LEDs, IRQs, PIT, Ethernet, Console, SCSI
$CTL vme-list                         # registered Merlin-II VMEbus slots, heads, and IRQ masks
$CTL ft status                        # FrameThrower mode/hashes/fp/bit_fp/mc/vc/hazards/FPU status
$CTL ft regs [slot|all]               # full 8136 PSU, 8137 IPU, ASQ ASIC, and DP registers
$CTL ft disasm [slot] [addr] [N]      # disassemble 56-bit FrameThrower ASQ microcode
$CTL ft spad [slot] [addr] [N]        # inspect FrameThrower 32 KW scratchpad (*MAIN-QUEUE* / BIT)
$CTL ft hazards                       # list FrameThrower hardware hazard ring entries
$CTL color-dump [head] /tmp/color.ppm # dump VME color display framebuffer head (0..3) to P6 PPM
$CTL pv-mouse <sid> <x> <y> [btn]     # inject absolute mouse coordinates/clicks via IVPV
$CTL scsi list                        # attached SCSI disks/CD-ROMs/tapes
$CTL sample-sym 200 100 /tmp/g.folded # on-demand symbolic profiler -> top-20 + speedscope .folded
$CTL bug-report /tmp/live-bug        # bug dump directory (symbolic report.txt + redacted config.scm + screen + snap)
```

- **Memory inspection cap**: `mem <addr> <count>` returns at most 128 words per call; chunk larger sweeps.
- **Screen capture**: `dump-panel /tmp/live.ppm` captures monochrome VRAM + LED strip.

## 2. Decoding Genera Errors, Trap Tables & `.ilod` Worlds

- **Octal VMA conversion**: Genera stack traces print word addresses in octal (`#o...`); convert to hex (`0x...`) for `mem` / `disasm` / `inspect`.
- **`STORAGE::ERROR-FLAGS` bitfields**: Decode decimal disk error codes against `genera-original/sys.sct/storage/disk-definitions.lisp` (`L232-245`) and `merlin-scsi-disk-driver.lisp` (`L73-82`). Example: `277684738` = `0x108D2202` → `%Merlin-SCSI-data-protect` (read-only disk).
- **Live `*TRAP-DISPATCH-TABLE*` lookup**: Read the live table directly via `mem` / `trap-info`.
- **`.ilod` / `.fep` 20-byte chunk layout**: `.fep` pages are 1,280 bytes = 64 × 20-byte chunks (**4 tag bytes first**, then 4 × u32 LE data words).

## 3. Build, ELF Hygiene & Live Hot-Reload Sequence

Only run `reload` with explicit user approval after **all** build, unit, E2E, and ELF hygiene checks pass:

```bash
nix develop --command make -C emu -j"$(nproc)" all test test-e2e

# Verify zero writable .data/.bss in core/*.o (use readelf -WS, NOT size)
readelf -WS emu/build/obj/core/*.o | grep -E ' \.(data|bss) ' || true
nm -D --defined-only emu/build/libivory_core.so   # sole export: ivory_core_get_api
ldd emu/build/libivory_core.so                    # zero SDL3 / libslirp dependencies
nm -u emu/build/obj/sdl_console.o | grep -E 'mu_|ui_workbench|emu_script' || true

# Hot-reload live core (after user approval)
python3 scripts/xl1200-ctl.py reload
```

## 4. Known Genera, FEPFS & LMFS Operational Gotchas

- **`:ro` default on SCSI disks**: Pass `:rw` (or `:overlay #t`) for writable FEPFS disks to avoid `%Merlin-SCSI-data-protect` on `FREE-PAGES.FEP`.
- **`Show FEP Directory` 9 GB bitmap scan**: Counts 7,372,800 bitmap bits on first directory listing (~4 min once per boot, then cached). Check `bt-sym` / `sample-sym` before diagnosing a hang.
- **`Disk Restore` > 2047.99 MiB paging file**: Triggers `OP_MULTIPLY` fixnum overflow (`#o200`); keep individual paging files `<= 2047 MiB`.
- **Unpatched `Genera-8-3.ilod.1` Y2K clock prompt**: Rejects RTC years `>= 2000`; send `MM/DD/YYYY HH:MM:SS` + Return or set `:rtc-offset (emu/rtc-year 1995)`.
- **Genera idle detection**: Wait for `scsi_act` stability plus Merlin run-light `(leds & 0x02) == 0` (`U1`; ignore `U0` bit `0x01` 2 Hz heartbeat).
- **Verified non-interactive Genera calls**:
  - Copy: `(zl:copyf src dst :create-directories t :if-exists :new-version)`
  - Clean shutdown: `(lmfs:shutwarm)` → `Logout` → `Halt Machine :Query No`

## 5. Genera 8.3 Automation, Dual-Node Networking & Video Capture

- **Fast Preloaded Snapshot + Serial Ch.B Eval Harness (`scripts/xl1200-test-eval.sh`, `scripts/boot-and-eval.scm`)**: For any headless Lisp/hardware/FrameThrower testing loop, **always use `scripts/xl1200-test-eval.sh` instead of writing ad-hoc Python/socket boot scripts**:
  ```bash
  # Cold-boot once & cache a Listener+Serial-REPL snapshot (~8-10s)
  scripts/xl1200-test-eval.sh --profile anim811 --snap /tmp/xl1200-snaps/anim811.snap --ft-lle --ft-avp all -- --framethrower-fpu

  # Resume & evaluate any Lisp form in ~0.2s over DUSCC Serial Ch.B (zero keyboard typing or '%' issues)
  scripts/xl1200-test-eval.sh --profile anim811 --snap /tmp/xl1200-snaps/anim811.snap --ft-lle --ft-avp all \
    --eval '(ft:probe-system-slots 8)' --ctl 'ft status' --color-dump /tmp/ft.ppm -- --framethrower-fpu
  ```
  - Built-in profiles: `genera83` (`emu/disks/xl1200_clean_fep0.raw`, 16 MW, `Boot`) and `anim811` (`emu/disks/xl1200_macivory_fep0.raw`, **16 MW** — Genera 8.1.1 overflows `PAGE-TABLE-AREA` at 64 MW — `animation-mac-6-2.ilod.1`).
  - Pass `--snap-stage fep` to save/resume right after `Load World` (before `Start`) when testing cold Genera boot hardware probing.
- **Deterministic DUSCC Ch.B `script` serial expect**: For unattended Genera 8.3 automation (`scripts/genera-autoinstall.scm`, `scripts/run-genera-autoinstall.sh`), run with `--serial-b script` (`SERIAL_MODE_SCRIPT`), open `(serial:make-serial-stream :unit 1)` in Genera, and synchronize via `(emu/wait-serial-text 1 pattern)` using framed `XL_BEGIN:TAG:STATUS:PAYLOAD:XL_END:TAG` markers rather than blind VRAM/step waits.
- **Live `debug_ctl` `type` & Genera 8.3 interactive pitfalls**:
  - Avoid `%` (e.g., `~%`) in `debug_ctl` `type` strings (`console_hw_push_ascii` maps `%` → `?`, turning `~%` into a `~?` Format error); use `~&`, `terpri`, or `write-line`.
  - `debug_ctl type` strips leading whitespace after `type ` and can drop characters in long bursts: split long Lisp forms on spaces (send `key space` between tokens) and pace ≤8-character chunks (~0.12 s).
  - **Genera 8.1.1 (`animation-mac-6-2.ilod.1`) & non-interactive FrameThrower/AVP diagnostics**: Boot `emu/disks/xl1200_macivory_fep0.raw` with `--ram-mw 16` (`--ram-mw 64` overflows Genera 8.1.1's `*PHT*` virtual address space). To initialize FrameThrower without `FT:INITIALIZE-FRAMETHROWER-SYSTEMS`'s interactive VME confirmation prompt and run Genera's AVP diagnostics:
    `(let ((s (ft:make-framethrower-system 8))) (setq ft::*framethrower-systems* (list s)) (setq *fb* (ft:get-framebuffer)))` → `(ft:initialize-framebuffer *fb* 'ft::1280-by-1024-sony-sync)` → `(ft::com-run-avp-diagnostics 'ft::vme-access :continue-on-failure t :verbose t)`.
  - In `xl1200-ctl.py hw`, the SCSI command counter is `act=<N>` on the `scsi` line (not `scsi_cmds=`).
  - `tcp:tcp-listen` in Genera 8.3 requires a non-nil peer host (e.g., `(tcp:tcp-listen "XL-A" nil 12345)`), because `complete-open-tcb` calls `(neti:host-short-name (tcb-foreign-host tcb))`.
  - Background worker processes (`process:process-run-function`) must flush/reply on network streams before UI output and use `(tv:notify nil ...)` rather than writing directly to the foreground Listener's `*standard-output*` (which blocks the worker on background stream arbitration).
  - For DECnet Phase IV `DECNAME` (`0x6003` NSP), `dna::*objects-not-requiring-login-in-connect-data*` contains integer `42`, so use `:test #'equalp` (not `#'string-equal`) in `pushnew`, and wrap `(neti:invoke-service-access-path p nil)` in `(scl:condition-case () ... (dna:dna-connection-closed :ok))` to handle normal server EOF cleanly.
- **Y4M Video Capture & Side-by-Side Compositing (`--record-y4m`)**:
  - In `--headless --script` batch mode, `emu/step` resets `video_rec.has_last_us`, capturing ~70 fps (~1 frame per slice); re-time with `setpts=PTS/7,fps=30` when encoding to `.mp4` for natural 1:1 playback.
  - In live `--headless`/GUI mode, `--record-y4m <path> --record-fps 15` runs in exact wall-clock lockstep across simultaneous instances (0–1 frame drift over 85 s), ready for `ffmpeg hstack` side-by-side compositing.
  - Raw `1084×840` `.y4m` streams grow ~1.5 MB/frame (~14 GB per full Genera base install); transcode immediately to H.264 (`-c:v libx264 -preset fast -crf 20 -pix_fmt yuv420p -movflags +faststart`) and delete the raw `.y4m`.

## 6. Headless Genera 8.3 Benchmarking & `perf` PMU Profiling

- **Standard headless benchmark flags**:
  ```bash
  emu/build/ivory-xl1200 --headless --no-audio --no-idle-yield --no-debug-sock \
    --ram-mw 16 --rtc-y2k-shift --rom ivory-fep-roms/fep330/rom.dump \
    --disk-overlay emu/disks/xl1200_clean_fep0.raw --script <bench.scm>
  ```
  - `--disk-overlay <path>` takes the base disk image directly (ephemeral in-memory overlay unless paired with `--overlay-file <path>`); resume snapshots with `--load <path>` (not `--load-snapshot`).
  - Use `:gap 120000` (not `60000`) in `(emu/type-line ...)` when resuming Genera snapshots or running GC (`si:com-start-gc :immediately :yes :cleanup :no`) so ephemeral `%GC-SCAVENGE` pauses do not drop typed characters.
- **Thermal-drift-safe A/B & `libivory_core.so` symbol resolution**:
  - Always alternate A/B runs and compare `perf stat -e cycles:u,instructions:u` rather than raw wall seconds alone (CPU boost frequency can drift ~3.78–4.4 GHz across sequential runs).
  - Because `core_loader.c` copies `libivory_core.so` to `/tmp/ivory-core-<pid>-*.so` and unlinks it on exit, resolve `perf record` symbols before `perf report` by symlinking the recorded mmap path:
    ```bash
    MAPPED=$(perf script -i perf.data --show-mmap-events | grep -oE '/tmp/ivory-core-[0-9]+-[0-9]+-[0-9]+\.so' | head -n 1)
    ln -sf "$(pwd)/emu/build/libivory_core.so" "$MAPPED"
    perf report -i perf.data --stdio --no-children --sort dso,symbol
    rm -f "$MAPPED"
    ```
