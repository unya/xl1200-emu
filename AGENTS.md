# Agent Guidelines & Repository Conventions

This document defines standard conventions, development workflows, architectural invariants, and logging practices for AI agents working in this repository.

> **CRITICAL**: Before beginning any reverse-engineering, CPU modification, peripheral extension, or debugging task, read:
> 1. [`docs/DEVELOPER_GUIDE.md`](docs/DEVELOPER_GUIDE.md) — master developer guide covering verified 40-bit Ivory invariants, `IFEP promJ` loading, Merlin-II XL1200 physical maps, and build/test workflows.
> 2. [`emu/AGENTS.md`](emu/AGENTS.md) — clean-room C11 rules, hot-reload ABI v4 contract, ELF/PE hygiene, and module boundaries.
> 3. [`docs/hardware-reference/README.md`](docs/hardware-reference/README.md) and [`docs/emulator/README.md`](docs/emulator/README.md) — authoritative hardware and C11 emulator component references.
> 4. [`.agents/ATTEMPT_HISTORY.md`](.agents/ATTEMPT_HISTORY.md) — master chronicle of past campaigns, gate verification logs, and dead ends to avoid.

---

## 1. Worklog Documentation Convention

Whenever an agent completes a work session, milestone, or significant investigation:

1. **Create a worklog file** at `.agents/worklog/<YYYY-MM-DDTHH-MM-SS.md>` (using current local timestamp).
2. **Include**: Timestamp & Agent Profile, Objectives & Context, Analysis & Architectural Decisions, Changes & Artifacts Created, Validation & Verification (exact commands and outputs), and Next Steps / Open Questions.
3. **Commit the worklog** along with the corresponding code/docs using Jujutsu (`jj`).

---

## 2. Version Control (Jujutsu / `jj`) Rules

- **Always pass `--no-pager`**: e.g., `jj status --no-pager`, `jj log --no-pager`, `jj diff --no-pager`.
- **`jj commit` behavior**: Always pass `-m "..."` (creates a new empty working copy change `@` without opening an interactive editor).
- **Preserve unrelated local files in `@`**: Always check `jj --no-pager status` before committing; if `@` contains pre-existing local runtime edits (e.g. `emu/xl1200.nvram` or local changes to `emu/xl1200.scm.example`), never revert or blindly commit all of `@` — pass explicit file paths to `jj --no-pager commit -m "..." <files...>`.
- **No third-party assets in the repo**: Symbolics PDFs, MacIvory sources/PROM images, text extracts, ROM dumps, Genera media, and `linux-vlm/` are git-ignored local files (see `.gitignore`). Fetch public reference material with `scripts/fetch-assets.sh` / `scripts/fetch-linux-vlm.sh` or supply media locally; never `jj file track` them.
- **Git interoperability**: The repo is backed by Git (`jj git init`); `jj` commits update the Git backend automatically.

---

## 3. Development Environment & NixOS Tooling

- **Nix DevShell & Builds**: Always build and test `emu/` inside Nix:
  ```bash
  nix develop --command make -C emu -j all              # ivory-xl1200, libivory_core.so, ivory-fep-convert
  nix develop --command make -C emu test                # unit suites (exit 77 = SKIP when ROM is absent)
  nix develop --command make -C emu test-e2e            # puppet E2E suite (skips without ROM)
  nix build .#default                                   # packaged Linux build (fileset limited to emu/)
  nix build .#windows                                   # MinGW-w64 Windows x86_64 distribution bundle
  nix develop .#mingw --command make -C emu TARGET_OS=windows dist-win test-win  # Wine CI
  ```
- **Nix package search**: Use `nh search <package name>` to locate NixOS packages.
- **Common Lisp (SBCL)**: `sbcl` is available on the host for evaluating Common Lisp snippets, macro expansions, and Zetalisp/CL analysis.
- **Native Tooling Priority**: Implement analysis, disk conversion, scripting, and diagnostics inside `emu/` (`ivory-fep-convert`, `s7` Scheme workbench, `scripts/xl1200-ctl.sh` debug IPC) rather than throwaway scripts. (The historical Rust prototype was removed.)

---

## 4. Architectural Primer: Verified Ivory Rev 4/4A & XL1200 Invariants

### Core CPU & Word Format
- **40-bit Tagged Words**: 2-bit CDR code `<39:38>`, 6-bit DTP tag `<37:32>`, 32-bit payload `<31:0>`.
- **Packed Halfwords vs. Fullwords**:
  - Tags `0o60..=0o77`: Packed halfword pairs — Even in `<17:0>`, Odd in `{tag<3:0>, data<31:18>}` (10-bit opcode `<17:8>`, 8-bit operand `<7:0>`).
  - Tags `0o50..=0o57`: Fullword Call Starters (`StartCall`: `CallCompiledEven`, `CallCompiledOdd`, `CallIndirect`, `CallGeneric`, and prefetch variants). They push the frame header, set `CONTINUATION` and `cr.call_started = 1`, and advance **sequentially** to `PC + 1` (Even) so arguments are pushed before `FinishCall` branches.
  - Tags `< 0o50` (`Fixnum`, `Symbol`, `Locative`, `NIL`, etc.): Inline constant push to TOS, advancing to `PC + 1` (Even).
- **Sequencing & `CDR-JUMP`**: `CdrCode::Jump` (`3`) indicates a single Even-only instruction or fullword; sequential execution advances directly to `PC + 1` (Even), skipping any Odd halfword metadata. `CdrCode::Nil` (`1`) marks non-executable function trailers.
- **Calling & Closure Invariants**:
  - `FINISH_CALL_N` operand low byte encodes `(1 + nargs)`.
  - `DTP_LEXICAL_CLOSURE` points to `[environment, compiled_function]`; `StartCall` pushes `environment` as an extra argument, sets `cr.extra_argument = 1`, and `FinishCall` aligns `new_fp = SP - nargs - (extra_arg ? 1 : 0)`.
- **Ivory Silicon Rev 4/4A & Weitek W3x64 FPA**:
  - `%REGISTER-CHIP-REVISION` = `4` (Rev 3 added ALU condition extensions; Rev 4 added `%REGISTER-ADDRESS-MASK` and `%REGISTER-MICROSECOND-CLOCK`; VLM returns `5`).
  - Error traps (`IVORY_TRAP_ERROR`) MUST supply verified Rev 4/4A `IVORY_REV4_USTATE_*` microstates (`emu/include/ivory_hw.h`) so Genera's 2048-entry `*TRAP-DISPATCH-TABLE*` decodes conditions authentically (e.g., `0x0047` `MEMORY_DATA_ERROR` → `CLOS:SLOT-UNBOUND`, `0x04C9` `TRAP_ON_EXIT`).
  - Double-precision float operations route to the Weitek W3164/W3364 FPA (`emu/src/fpa_w3x64.c`).
- **Shared Core Helpers & Hot-Reload ABI v4**:
  - Shared CPU/stack/memory helpers live in `emu/src/{cpu.c,mem.c,isa_*.c}` inside `libivory_core.so` / `.dll`.
  - Keep `sizeof(IvoryCpu) == 4096U`, `sizeof(IvoryMem) == 32768U`, `sizeof(MerlinBoard) == 278528U`, `0` bytes writable `.data`/`.bss` in `core/*.o`, sole dynamic export `ivory_core_get_api`, and non-executable `GNU_STACK RW`.

### Boot PROM Loading, Paging & Merlin-II XL1200 Physical Map
- **256-Word Paging**: 256 words/page (1,280 bytes/sector on SCSI disks), translated via the Page Hash Table (PHT) with grouped bit-run `ivory_pht_hash()` and coherent 256-page `IvoryDcache` (`map_epoch`).
- **Zone 31 (`0xF8000000`–`0xFFFFFFFF`, VMA=PMA)**: Strips `<31:27>` to a 27-bit physical bus (`VMA & 0x07FFFFFF`, 128 MW window). Top 64 KW (`0x07FE0000`–`0x07FEFFFF`, `#o777400000`–`#o777577777`) holds the 64-word Wired Boot Comm Area (`0xFFFE0000`, `*BOOT-SPY-PC*` halt vector at `+0x10..+0x12`) and Boot PROM window.
- **`IFEP promJ` Sectioned Boot PROM (`emu/src/loader.c`)**:
  - Two raw 64 KiB EPROM chips concatenated in order (`115988` low ‖ `115989` high == 128 KiB `rom.dump`).
  - 30-byte header (`"IFEP prom"` + version + 5 LE words), followed by checksummed sections (`vma_base`, `word_count`, LE 5-byte words `[data<7:0>, data<15:8>, data<23:16>, data<31:24>, (cdr<<6)|dtp]`) and footer (`entry_vma`, `0xFFFFFFFF`).
  - FEP 3.30 (`IFEP promJ`) loads into Zone 31 RAM (`0xF8001000..0xF80071F2`) with cold-boot entry `0xF8007162` (no bus byte-swapping).
  - Load with `--rom 115988-e.bin --rom-hi 115989-e.bin` (a lone `--rom 115988-*.bin` auto-pairs `115989`) or `--rom rom.dump`. Config: `:rom '("115988-e.bin" "115989-e.bin")` or a string.
  - The GUI starts **powered off** (`POWER OFF` badge); configure in **Machine Setup** then click **Power On**. `--autostart` / `:autostart #t` power on immediately; headless, `--puppet`, and `--script` runs always start automatically.
- **Merlin-II XL1200 Physical Memory Map** (verified in `emu/include/ivory_hw.h`; peripherals accessed via `DTP-PHYSICAL-ADDRESS`):
  - `0x00000000`–`0x007FFFFF`: Contiguous main RAM (8 MW default; expandable via `--ram-mw`, with `0x00800000` hardware boundary preserved in Zone 31).
  - `0x07FE0000`–`0x07FEFFFF`: Boot Comm Area (`0xFFFE0000`) & Boot PROM window.
  - `0x08000000`: Intel 82C54 PIT (Timers 0/1/2).
  - `0x09000000`: Mostek MK48T02 2 KiB NVRAM & TOD clock (`0x090007F8..0x090007FF`).
  - `0x0A000000`..`0x0A00000C`: Diagnostic LEDs (`0x0A000000`), Cache Control (`0x0A000004`), ECO / VME Timeout (`0x0A000008`, `MERLIN_VME_TIMEOUT_PMA`, default `0x0FF4FF11`), Merlin-II Interrupt Status/Control (`0x0A00000C`).
  - `0x40000000` (`64 KW`): IO0 Shared SRAM (Ethernet rings, Serial DMA buffer `+0x4200`, SCSI DMA buffer `+0x5000`).
  - `0x44014000`..`0x4402D001`: IO0 registers — ESDI status (`0x44014000`), Serial Ctrl (`0x44014800`), SCSI Ctrl (`0x44015000`), IO0 ID ROM read / Intel 82586 Ethernet Ctrl `<7:5>` write (`0x44016000`, `MERLIN_IO0_ID_ROM_BASE_PMA`), SCN68562 DUSCC (`0x44017000`/`0x44017100`), Intel 8237A DMAC (`0x44017200`/`0x44017300`), WD33C93A SCSI (`0x44017800`..`0x4401B800`), DP8466 ESDI (`0x44020000`), Video VPOS (`0x44024000`), Video/Audio Ctrl `<4:0>` (`0x4402C000`), Brooktree 8158 RAMDAC (`0x4402D000`/`0x4402D001`).
  - `0x48000000` (`512 KW`): 1bpp monochrome VRAM (`1152×896`, stride 64 words/row, LSB = leftmost pixel).
  - `0x80000000`, `0x88000000`, `0x8FF80000`: VMEbus control & VIC068 interface.
- **Clean-Room Ground Truth**:
  - `emu/` MUST derive strictly from `docs/hardware-reference/`, `emu/include/ivory_hw.h`, public Symbolics manuals (`I_Machine/`, `bitsavers/`), and local `genera-original/sys.sct/` (`i-sys/opdef.lisp`, `i-compiler/disassemble.lisp`, `debugger/itrap*.lisp`, etc.).
  - **NEVER** read, copy, or consult `linux-vlm/` when developing `emu/` (see `emu/AGENTS.md`).

---

## 5. Prohibition of Synthetic Guest Code & Mock Execution (Anti-Cheating Principle)

1. **No Synthetic Guest Code for Platform Verification**: Never synthesize guest instruction streams, mock bootloaders, or fake FEP loops in host code, and never overwrite authentic ROM/Kernel entry addresses with synthetic trampolines. Platform/E2E verification MUST load and execute genuine user-supplied firmware (`115988`+`115989` / `rom.dump`, genuine FEP kernels, `.ilod`/`.vlod` worlds).
2. **No Fake String Emitters or Mock Assertions**: Never inject hardcoded strings (`"FEP> "`, etc.) into guest memory or console buffers. Verify real CPU progression (`instr_count` / `cycle_count`, authentic PC/SP/FP/LP trajectories, real VRAM bitmaps, and genuine hardware register/DMA transactions).
3. **Permitted Scope for Hand-Assembled Code**: Narrow, isolated micro-unit tests in `emu/tests/test_{isa_ops,cpu_core,mem}.c` verifying single instruction/memory contracts only. Strictly forbidden in E2E/integration suites.
4. **Honest Error Propagation**: `ivory-xl1200` (`emu/src/main.c`) must never suppress halts, swallow unhandled opcodes, or fake exit code 0 on guest faults.

---

## 6. Antigravity Agent Tooling Rules

- **`write_file` Artifact Metadata**: `ArtifactMetadata` is strictly for files under `<appDataDir>/brain/<conversation-id>/`. Never pass `ArtifactMetadata` when writing workspace files (e.g., `.agents/worklog/`, `docs/`, `emu/`).
