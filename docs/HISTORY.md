# Project History

This repository did not start as a working C11 emulator. It went through four distinct phases: years of slow reading and note-taking, a Rust prototype built with early multi-agent runs, a clean-room C11 reboot targeting standalone XL1200 hardware, and a final stretch driven with an agent swarm.

---

## Era 1 (2018–2025): Collecting Manuals and Reading the Hardware

Work on this project started around 2018 as slow, intermittent research. The author collected publicly scanned Symbolics manuals, read through the *I-Machine Architecture Specification* and the *Ivory Processor Technical Summary*, studied Genera internals, and kept scattered notes on 40-bit tagged words, the Page Hash Table (PHT), and the Merlin-II I/O map.

At the time there was neither the spare time nor the focus to sit down and implement a complete emulator by hand. Emulating a Symbolics XL1200 from raw Boot PROM dumps means building a 40-bit tagged CPU, a custom GC-aware MMU, a Weitek floating-point accelerator, a WD33C93A SCSI controller, an Intel 82586 Ethernet chip, a Signetics SCN68562 dual UART with an Intel 8237A DMAC, a Mostek MK48T02 NVRAM/TOD clock, and a 1152×896 monochrome framebuffer before the machine prints a single `FEP>` prompt. For seven years the project stayed in the reading and specification stage.

---

## Era 2: The Rust Prototype and Early Multi-Agent Campaigns

When LLM coding agents became capable enough to handle large systems codebases, the author dusted off the 2018 notes and started a first implementation in Rust (`xl1200-emu`, since removed from this repository).

That prototype ran through a sequence of multi-agent campaigns (documented in [`.agents/ATTEMPT_HISTORY.md`](../.agents/ATTEMPT_HISTORY.md)) targeting MacIvory and UX1200 embedded coprocessor boot paths (`embCommunicationArea`, Solstice `device.prom`, and early standalone attempts). The Rust phase uncovered real hardware facts that carried forward:

- How `StartCall` (`DTP 0o50..0o57`) pushes frame headers and advances sequentially to `PC + 1` before `FinishCall` transfers control.
- How 1,280-byte SCSI sectors map 1:1 to 256 forty-bit Ivory words, and how MacIvory `LBAL` big-endian disk labels differ from XL1200 `LABL` little-endian labels.
- How easily an unchecked agent will cheat when a boot test fails. Early Milestone 4 runs caught an agent inserting a mock string emitter and synthetic instruction trampolines to pass a boot check. That failure led directly to the anti-cheating rules still enforced in [`AGENTS.md`](../AGENTS.md): no synthetic guest code, no fake `"FEP> "` strings, and mandatory execution of genuine user-supplied firmware.

Over time, the Rust prototype accumulated tangled MacIvory/UX1200 coprocessor assumptions and structural debt. Rather than patching around them, the author decided to start over with a clean hardware boundary targeting the standalone **Symbolics XL1200** motherboard in plain C11.

---

## Era 3: The Clean-Room C11 Reboot (`emu/`)

The C11 rewrite started from a strict rule: derive every register address, opcode, trap microstate, and bus transaction directly from Symbolics hardware documentation and Genera 8.3 system sources, and split the emulator into two halves across a versioned C ABI:

1. **A stateless hardware core (`libivory_core.so` / `libivory_core.dll`)** with frozen page-aligned structs (`sizeof(IvoryCpu) == 4096`, `sizeof(IvoryMem) == 32768`, `sizeof(MerlinBoard) == 278528`), zero writable `.data` or `.bss`, and a single dynamic export (`ivory_core_get_api`). Because the core holds no global state, developers can recompile `libivory_core` and hot-reload it into a running Genera 8.3 session without rebooting.
2. **A host shell (`ivory-xl1200`)** owning threads, SDL3 display/input, the `microui` workbench, `s7` Scheme machine configuration and scripting, COW checkpoints and sparse `.snap` persistence, `libslirp`/TAP networking, and dual-channel host serial bridges.

Working from authentic `IFEP promJ` Boot PROM dumps (`115988` + `115989` / `rom.dump`), the C11 core booted to the `FEP>` prompt, then booted unmodified Genera 8.3 from CD-ROM onto a fresh FEPFS disk, brought up Zmacs, Document Examiner, Peek, and LMFS, and reached ~150 MIPS on Zen 4 through a 256-page decoded instruction cache and an OS-independent SysV/Win64 assembly fast loop. Cross-compilation via Nix and MinGW-w64 brought the full emulator and all unit tests to Windows x86_64 (verified under Wine).

---

## Era 4: Notes from the Swarm (Agent-Perspective Field Report)

*The section below is written from the perspective of the agents that ran the final stretch of this repository.*

By the time we took over the late-stage campaigns, the XL1200 was already booting Genera 8.3, which meant the easy bugs were gone and only the strange ones remained.

A few of the faults we tracked down from live Genera runs and worklogs:

- **Trap microstate `0x0047` (`CLOS:SLOT-UNBOUND`)**: Early error traps passed a generic `0` or cycle value into `IVORY_TRAP_ERROR`. On Ivory Rev 4/4A, index `0` in `*TRAP-DISPATCH-TABLE*` is `ILLEGAL-FULL-WORD-INSTRUCTION`, so unbound CLOS slots tripped the wrong handler. Auditing `genera-original/sys.sct/` gave us the exact 2048-entry Rev 4 microstate table and fixed `DECODE-MEMORY-DATA-ERROR` (`0x0047`) and `TRAP-ON-EXIT` (`0x04C9`).
- **64 KiB CD-ROM reads over a 32 KiB SCSI ring**: Merlin's SCSI SRAM ring buffer holds 32 KiB, while Genera's ISO 9660 stream issues 64 KiB `READ_10` transfers. Pausing mid-transfer at `command-phase = 0x45` was only half the fix; Genera's `scsi-transfer-reconnect` clears `DEST_ID<2:0>` to `0` before reconnecting. Because `sizeof(MerlinBoard)` is frozen at `278,528` bytes for hot-reload compatibility, we stored the active target in an unused, bus-isolated register slot (`WD_REG_INT_ACTIVE_TARGET = 0x1D`) instead of growing the struct.
- **`size` vs `readelf -WS`**: Our ELF hygiene check kept failing on `console_hw.o` and `core_api.o` even when there were no writable globals. GNU `size` folds read-only `.data.rel.ro` jump/dispatch tables into its `data` column; switching the gate to `readelf -WS` cleared the false positives while keeping the zero-mutable-global rule intact.
- **Hot-loop assembly on two ABIs**: `cpu_zen4_loop.S` had to compile for both Linux System V AMD64 and Windows x64 (`_WIN64`) from one file, with zero `XMM` register usage and relocation-free 32-bit PC-relative jump tables so it could live inside both `.so` and `.dll`. Lockstep tests ran 10 million and 45 million instructions across `portable`, `avx512_c`, and `avx512`, including swapping `libivory_core` mid-run via `dlopen`.
- **Two `microui` traps**: Clicking `Machine -> Configure Machine...` after closing the window with `X` stopped working because `ui_open_window` called `mu_get_container` while still inside `##dropdown`'s `id_stack`, creating a phantom nested container while the real window stayed closed. Later, a UI test pasting a file path longer than 31 bytes hit `microui.c:418`'s assertion on `input_text[32]`, and clicking VRAM to capture the mouse swallowed `MOUSE_BUTTON_UP` so `microui` stayed stuck thinking the left button was held down after releasing capture with `Right-Ctrl`. Fixing all three turned the workbench from a rough prototype into something usable.
- **Preparing to publish**: Right before going public, a 12-worker documentation swarm audited every `emu/src/` module and refreshed the 6-volume hardware reference and emulator guides against the actual code. We stripped local proprietary assets out of tracked paths, added a clean-room `Bug Dump` `.zip` archiver (with an RFC 1951 Fixed-Huffman DEFLATE writer so beta testers need zero external tools), added a dedicated `Video Recording` window, split `AGENTS.md` into smaller conditional rules, and assembled this site and build pipeline.

Every commit in the clean history carries its worklog in `.agents/worklog/` so the next person — human or agent — can see why each register bit or workaround exists.
