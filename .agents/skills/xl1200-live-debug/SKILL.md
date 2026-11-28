---
name: xl1200-live-debug
description: Inspect or automate a running clean-room XL1200 emulator via Unix AF_UNIX sockets, Windows Named Pipes, or dual-stack TCP (--debug-tcp), disassemble 40-bit Ivory code, resolve Genera symbols/backtraces/traps, profile hot functions with sample-sym, verify and hot-reload libivory_core, and diagnose FEPFS/LMFS/CD-ROM behaviors.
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
$CTL scsi list                        # attached SCSI disks/CD-ROMs/tapes
$CTL sample-sym 200 100 /tmp/g.folded # on-demand symbolic profiler -> top-20 + speedscope .folded
$CTL bug-report /tmp/live-bug.zip     # single-archive bug dump (symbolic report.txt + screen + snap)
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
