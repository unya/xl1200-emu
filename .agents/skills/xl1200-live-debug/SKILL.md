---
name: xl1200-live-debug
description: Inspect or automate a running clean-room XL1200 emulator via /tmp/ivory-xl1200-*.sock, decode Genera traps and SCSI error flags, verify and hot-reload libivory_core.so, and diagnose FEPFS/LMFS/CD-ROM behaviors. Activate when checking live emulator state, automating headless FEP/Genera workflows, investigating Genera errors or hangs, or hot-reloading emu/.
---

# XL1200 Live Debugging, Hot-Reload & Genera Diagnostics

## 1. Read-Only Live Inspection (`./scripts/xl1200-ctl.sh`)

Never stop, reset, or send console input to a user's running emulator unless explicitly asked. Discover sockets and inspect state read-only:

```bash
./scripts/xl1200-ctl.sh --list
SOCK=/tmp/ivory-xl1200-<pid>.sock
./scripts/xl1200-ctl.sh --sock "$SOCK" state
./scripts/xl1200-ctl.sh --sock "$SOCK" regs
./scripts/xl1200-ctl.sh --sock "$SOCK" bt
./scripts/xl1200-ctl.sh --sock "$SOCK" hw
./scripts/xl1200-ctl.sh --sock "$SOCK" scsi list
./scripts/xl1200-ctl.sh --sock "$SOCK" bug-report /tmp/live-bug-report.zip
```

- **Memory inspection cap**: `mem <addr> <count>` returns **at most 128 words per call**. Chunk larger sweeps into 128-word reads.
- **Screen capture**: Capture framebuffer with `dump-panel /tmp/live.ppm`, convert to PNG with `agy-python` + PIL (`Image.open(...).save(...)`), and inspect visually with `read_file`.
- **One-shot diagnostic bundle & video capture**: `bug-report [path.zip]` atomically packages `README.txt`, full CPU/FPA/board `report.txt`, sanitized `config.scm`, `screen.ppm`, `nvram.bin`, and `state.snap` into a single DEFLATE `.zip`; `record start <path.y4m> [fps]`, `record status`, and `record stop` control async YUV4MPEG2 capture.

## 2. Decoding Genera Errors, Trap Tables & `.ilod` Worlds

- **Octal VMA conversion**: Genera stack traces and inspector output print word addresses in octal (`0o...` / `#o...`); convert to hex (`0x...`) before passing to `xl1200-ctl.sh mem`.
- **`STORAGE::ERROR-FLAGS` bitfields**:
  - Decode decimal error codes reported by disk traps against `genera-original/sys.sct/storage/disk-definitions.lisp` (`L232-245`) and `merlin-scsi-disk-driver.lisp` (`L73-82`).
  - Example: `277684738` = `0x108D2202` -> `%Merlin-SCSI-data-protect` (target mounted read-only).
- **Live `*TRAP-DISPATCH-TABLE*` lookup**: Read the live table directly in RAM via `mem` rather than assuming C constants match without checking.
- **`.ilod` world layout**: World files use quad-word stride — **20 bytes per 4 Ivory words** (`16 bytes` little-endian payload words + `4 bytes` packed tags). Account for this 20-byte quad layout when computing file offsets in `genera_8_3.ilod`.

## 3. Build, ELF Hygiene & Live Hot-Reload Sequence

Only run `reload` with explicit user approval after **all** build, unit, E2E, and ELF checks succeed:

```bash
make -C emu clean all test test-e2e

# Check ELF hygiene (use readelf -WS, NOT size, because size counts .data.rel.ro as data)
readelf -WS emu/build/obj/core/*.o | rg '\.(data|bss)\b'
nm -D emu/build/libivory_core.so | rg ' [TD] '   # sole dynamic export: ivory_core_get_api
ldd emu/build/libivory_core.so                    # zero SDL3 / libslirp links

# Hot-reload live core (after user approval)
./scripts/xl1200-ctl.sh --sock "$SOCK" reload
```

Verify post-reload generation/counter bump via `./scripts/xl1200-ctl.sh --sock "$SOCK" hw` (e.g. `gen=N reloads=M`).

## 4. Known Genera, FEPFS & LMFS Operational Gotchas

- **`:ro` default on `--scsi-disk` / `--extra-disk`**:
  - Attached SCSI disks default to `:ro`. Genera's `:open-free-blocks` opens `FREE-PAGES.FEP` with `:if-exists :overwrite`, triggering `WRITE32` `%Merlin-SCSI-data-protect`. Pass `:rw` on writable disks.
- **`Show FEP Directory` apparent hang on 9 GB drives**:
  - Genera's `:disk-space` (`genera-original/sys.sct/l-sys/fep-access-paths.lisp:198-231`) counts `7,372,800` free-page bitmap bits one-by-one via `%logldb` on first directory display (~4 minutes per formatted 9 GB FEPFS disk once per boot, then cached). Inspect `regs` / `bt` before diagnosing a hang.
- **FEP `Disk Restore` > 2047.99 MiB paging file trap**:
  - `OP_MULTIPLY` overflows 32-bit signed fixnums (arithmetic trap `#o200`) when total paging size exceeds `2047.99 MiB`. Keep individual paging files <= 2047 MiB.
- **LMFS `Initialize` sizing on `1.2 GB` (`--size-mb 1200`) disks**:
  - Prompts in **decimal 1,280-byte FEPFS blocks** (`983,040` total on a 1200 MB image) and runs `zero-fep-block-stream` across the whole allocation. Start with `100000`–`250000` blocks and expand live later via `Grow Partition`.
- **`Disk Restore` `Local.boot` & ISO 9660 `STANDALONE-SITE` quirks**:
  - `Disk Restore` writes `:Namespace Descriptor File LOCAL:>sys>standalone-site>XL1200-standalone-namespace.text`, whereas CD-ROM `STANDALONE_SITE>XL1200` uses `LOCAL:>sys>standalone-site>XL1200>standalone-namespace.text` and truncates `standalone-namespace-changes.text` to `STANDALONE_NAMESPACE_CHANG.TEXT`.

## 5. Headless Automation & Unattended Genera 8.3 Scripting

Reference implementations: [`docs/genera-8.3-cdrom-install.md`](../../../docs/genera-8.3-cdrom-install.md) and [`scripts/install-genera-8.3-from-cdrom.sh`](../../../scripts/install-genera-8.3-from-cdrom.sh).

- **Genera idle detection (`run_light` vs `vram_hash`)**: `vram_hash` stability works in FEP, **not** in running Genera (who-line clock/idle status updates VRAM continuously). Wait for `scsi_act` stability plus Merlin process run-light `(leds & 0x02) == 0` (`U1`; ignore bit `0x01` `U0` 2 Hz heartbeat).
- **Unpatched `Genera-8-3.ilod.1` Y2K clock prompt**: Rejects hardware RTC years `>= 2000` (`Unable to get time... Please type the date and time:`); send `MM/DD/YYYY HH:MM:SS` + `Return` before `Login Lisp-Machine`.
- **`xl1200-ctl.sh type` escaping & visual audit**: `debug_ctl.c` consumes `\` escapes (`\"` types `"`, stripping `\`); use Lisp `format` `~S` / `~%` instead of escaped quotes or `\n`. Always inspect `dump-panel` PNGs after changing Lisp commands—`ctl type` returns `OK` even if the guest entered the Debugger.
- **Verified non-interactive Genera Lisp/CP calls**:
  - Copy files: `(zl:copyf src dst :create-directories t :if-exists :new-version)` (`io/open.lisp:479`; `fs:copy-file` is undefined).
  - Init LMFS: allocate `FEP7:>lmfs.file.1` (`:direction :block`, `:allocate`, zero block 0), then `(lmfs::make-initial-hierarchy (lmfs::init-any-file-part "FEP7:>lmfs.file.1"))` + `:create-directory` (`lmfs/fsmaint.lisp`).
  - Clean shutdown: `(lmfs:shutwarm)` -> `Logout` -> `Halt Machine :Query No` (`cp/utility-commands.lisp:308`).
