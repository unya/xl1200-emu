# Clean-Room C11 XL1200 Emulator (`emu/`) Guardrails

> Detailed subsystem invariants are split into domain rules loaded on demand:
> - [`.agents/rules/ivory-cpu-isa.md`](../.agents/rules/ivory-cpu-isa.md) — 40-bit Ivory CPU/ISA, Rev 4/4A trap microstates, W3x64 FPA, and `libivory_core` ABI/ELF hygiene.
> - [`.agents/rules/xl1200-merlin-hw.md`](../.agents/rules/xl1200-merlin-hw.md) — Merlin-II physical map, Zone 31/PHT paging, `"IFEP prom"` Device PROM loading, cold reset, and WD33C93A multi-chunk DMA.
> - [`.agents/rules/xl1200-ui-shell.md`](../.agents/rules/xl1200-ui-shell.md) — GUI power-off startup, SDL3/`microui` workbench invariants, `SDL_DECOUPLED`, and MinGW-w64/Wine portability.

## 1. Clean-Room Source Boundaries
- **Permitted sources only**: Consult only `genera-original/`, `I_Machine/`, and `docs/hardware-reference/` when verifying Ivory, Merlin, IFEP, or Genera behavior. `genera-original/` and `I_Machine/` are local-only, git-ignored copies (`scripts/fetch-assets.sh --docs` fetches `I_Machine/`); never commit them.
- **No copied text**: Source comments may cite these as *"behavior cross-checked against …"* provenance notes, but must not reproduce multi-line passages from them.
- **Strictly forbidden**: Never read, inspect, grep, or cite `linux-vlm/` (GPL-3.0, fetched locally by `scripts/fetch-linux-vlm.sh` for docs work only) or the removed Rust prototype (`xl1200-emu`, `archive/`, `crates/` in old history).

## 2. Core Boundary & ABI Quick Checklist
- Frozen struct sizes across hot-reloads: `sizeof(IvoryCpu) == 4096U`, `sizeof(IvoryMem) == 32768U`, `sizeof(MerlinBoard) == 278528U`.
- `libivory_core.so`/`.dll` exports only `ivory_core_get_api`, has `0` writable `.data`/`.bss` in `core/*.o` (check with `readelf -WS`, not `size`), non-executable `GNU_STACK RW`, and zero SDL/libslirp dependencies.
- `sdl_console.o` must stay decoupled from `microui`/`ui_workbench`/`emu_script`.

## 3. Live User Emulator Safety
- Never kill, interrupt, pause, reset, or inject keyboard/console input into a running user `ivory-xl1200` instance (`/tmp/ivory-xl1200-*.sock`) unless explicitly requested.
- Perform inspection strictly read-only via `python3 scripts/xl1200-ctl.py`, and only issue `reload` with explicit user approval after `make -C emu clean all test test-e2e` and ELF hygiene checks pass.
