# Agent Guidelines & Repository Conventions

This document defines standard conventions, development workflows, architectural context, and logging practices for AI agents working in this repository.

> **CRITICAL**: Before beginning any reverse-engineering, CPU modification, life-support extension, or debugging task, read:  
> 1. [`docs/DEVELOPER_GUIDE.md`](docs/DEVELOPER_GUIDE.md): Master document aggregating all low-level hardware discoveries, 40-bit word structures, 5-byte EPROM packing, instruction stream quirks (fullword vs packed halfwords, `CdrCode::Jump`), life-support channel structures, and test workflows.  
> 2. [`.agents/ATTEMPT_HISTORY.md`](.agents/ATTEMPT_HISTORY.md): Master chronicle aggregating all multi-agent campaign histories, gate verification logs, and catalog of dead ends/anti-patterns.

---

## 1. Worklog Documentation Convention

Whenever an agent completes a work session, milestone, or significant investigation:

1. **Create a worklog file**:
   - Save to: `.agents/worklog/<YYYY-MM-DDTHH-MM-SS.md>` (using current local timestamp).
2. **Contents of worklog**:
   - **Timestamp & Author/Agent Profile**
   - **Objectives & Context**: What was requested and what problems were tackled.
   - **Agent Thoughts & Analysis**: Internal reasoning, architectural considerations, alternative approaches evaluated, and insights uncovered.
   - **Changes & Artifacts Created**: Files added, modified, or reorganized.
   - **Validation & Verification**: Build commands run, test results, and command outputs.
   - **Next Steps & Open Questions**: Unresolved issues, next milestones, and recommended future tasks.
3. **Commit the worklog** along with the corresponding code/docs using Jujutsu (`jj`).

---

## 2. Task & Todo Tracking Convention (`.agents/todos/`)

Tasks, features, research investigations, and refactors that span across sessions or represent pending roadmap items are tracked as individual markdown files in `.agents/todos/`:

1. **File Path & Naming**:
   - Save to: `.agents/todos/<slug-title>.md` (kebab-case, e.g. `.agents/todos/fep-keyboard-stream-interaction.md`).
2. **File Structure**:
   - **Title**: `# <Task Title>`
   - **Metadata Table**:
     - `Status`: `planned` | `in-progress` | `completed` | `blocked` | `deferred`
     - `Priority`: `P0` (critical/blocking) | `P1` (high) | `P2` (medium) | `P3` (backlog)
     - `Area`: `cpu` | `life-support` | `disk` | `network` | `gui` | `rom` | `disasm`
     - `Dependencies`: References to other todos or architectural prerequisites
   - **Context & Motivation**: Background problem statement and architectural necessity.
   - **Technical Design & Implementation Details**: Exact opcodes, structures, memory addresses, source files to touch, and algorithms.
   - **Validation Criteria**: Automated test commands, CLI invocation steps, and expected behaviors.
   - **Progress Notes / Updates**: Chronological updates as progress is made or blockers arise.
3. **Lifecycle & Updates**:
   - When starting work on a todo, update `Status: in-progress`.
   - When completing a todo, update `Status: completed`, document completion details under Progress Notes, and commit via `jj`.
   - Never delete completed todo files; keep them as a permanent audit trail of implemented features.

---

## 3. Version Control (Jujutsu / jj) Rules

- **Always add `--no-pager`**: Run all Jujutsu commands with `--no-pager` (e.g. `jj status --no-pager`, `jj log --no-pager`, `jj diff --no-pager`).
- **`jj commit` behavior**: Running `jj commit` automatically creates a new empty working copy change (`@`).
- **No third-party assets in the repo**: Symbolics PDFs, MacIvory sources/PROM images, text extracts, ROM dumps, Genera media and `linux-vlm/` are git-ignored local files (see `.gitignore`). Fetch them with `scripts/fetch-assets.sh` / `scripts/fetch-linux-vlm.sh` or supply them yourself; never `jj file track` them.
- **Git interoperability**: The repo is backed by Git (`jj git init`). All `jj` commits update the Git backend.

---

## 4. Development Environment & NixOS Tooling

- **Nix DevShell**: Always use `nix develop` (or direnv `direnv allow`) when building or testing the C11 emulator in `emu/`:
  ```bash
  nix develop --command make -C emu -j all        # ivory-xl1200, libivory_core.so, ivory-fep-convert
  nix develop --command make -C emu test          # unit tests (exit 77 = SKIP when ROMs are absent)
  nix develop --command make -C emu test-e2e      # puppet E2E suite (skips without user-supplied ROMs)
  nix build .#default                             # packaged build (fileset limited to emu/)
  ```
- **Nix package search**: Use `nh search <package name>` to quickly locate NixOS packages if additional tools are needed.
- **Common Lisp Environment (SBCL)**: SBCL is installed and available on the system (`sbcl`, version 2.6.7). It can be used directly for evaluating Common Lisp code, inspecting Genera macro expansions, testing Zetalisp/CL compatibility snippets, or running Lisp-based analysis scripts.
- **Native Tooling Priority**: Implement and run analysis, disassembly, conversion and artifact-generation capabilities inside the C11 emulator tree (`emu/`: `ivory-fep-convert`, the s7 scripting workbench, `scripts/xl1200-ctl.sh` debug IPC) and its `Makefile`. Avoid throwaway Python or shell scripts when the functionality belongs in the project's tooling. (The former Rust crates were removed.)

---

## 5. Architectural Primer: Hardware Ivory vs VLM

When reverse engineering and implementing the emulator:
- **Ivory Architecture**: 40-bit tagged words (2-bit CDR code, 6-bit DTP tag, 32-bit payload). Instructions are packed 2 per word (18-bit halfwords: 10-bit opcode, 8-bit operand/mode).
- **Physical XL1200 Hardware (Ivory Rev 0–4)**:
  - **Paging**: **256 words per page** (bits `<7:0>` offset within page). Address translation uses the Page Hash Table (PHT) and hardware map cache.
  - **Booting**: Physical Front End Processor (FEP) boot PROMs (`115988` + `115989`, 128 KiB total) mapped at octal `777400000`–`777577777` (65,536 words).
  - **CPU Reset Vector**: Octal **`777400100`** (Even phase).
  - **FEP Boot ROM 5-Byte Physical Packing**: EPROMs store 40-bit words in 5-byte sequences:
    `[Byte 0: Data<31:24>, Byte 1: Data<23:16>, Byte 2: Tag & CDR, Byte 3: Data<15:8>, Byte 4: Data<7:0>]`.
    Byte 2 contains CDR `<7:6>` and DTP tag `<5:0>`.
    Chip `115988` (lower 64 KiB) and chip `115989` (upper 64 KiB) concatenate into a contiguous 128 KiB address space (26,214 words).
  - **FEP Communication Area**: Physical memory octal `001011000`–`001011004`.
- **Ivory Silicon Revisions & Physical Platform Families**:
  - **Ivory Silicon**: Revisions 1 through 4 (Rev 3 added ALU condition extensions; Rev 4 added `%REGISTER-ADDRESS-MASK` and `%REGISTER-MICROSECOND-CLOCK`).
  - **Merlin Family**: Standalone motherboards powering XL400, XL1200, XL1201, UX400S/G, UX1200S/G. Features Merlin ECO registers, `#x201` / `#x0A00000C` interrupt register, WD33C93 SCSI, Merlin ESDI, serial DMA, and 82586/82596 Ethernet. Up to 8 MW main RAM.
  - **Domino Family**: Originally developed for the unreleased "Minima" headless realtime Lisp system; commercialized as the NXP1000 rackmount/embedded server. Features dual Intel 82596 Ethernet ports (`#x48000000`), 8032 microcontroller mailbox (`#x41000000`), control/reset/interrupt registers (`#x41001000`..`#x41006002`), 32 KW I/O buffer memory (`#x4A000000`), and Dallas DS1286 RTC/Watchdog/NVRAM (`#x09000000`).
  - **MacIvory Family**: NuBus coprocessor cards (Model 1, 2, 3) communicating with Macintosh hosts via `EMB-COMMUNICATION-AREA` ('EMBD').
  - **Zora Family**: Multibus / OEM embedded Ivory board variant (`MB400`).
- **Instruction Decoding & Execution Invariants**:
  - **Fullword vs. Packed Halfword Instructions**:
    - Tags `0o60..=0o77` are **Packed Instructions** (two 18-bit halfwords per word: Even in `<17:0>`, Odd in `<35:18>`).
    - Tags `< 0o60` are **Fullword Instructions / Literals**:
      - `0o50..=0o57`: `CallCompiledEven`, `CallCompiledOdd`, `CallIndirect`, `CallGeneric`, and prefetch variants. These are **Call Starters** (`StartCall`). The CPU pushes the two-word stack frame header (`continuation`, `control`), writes the target entry point to `reg::CONTINUATION`, sets `cr.call_started = 1`, and advances **sequentially** to the caller's next instruction (`PC.address + 1`, `Phase::Even`) so arguments can be pushed before `FinishCall` branches to `CONTINUATION`.
      - Other tags `< 0o60` (`Fixnum`, `Symbol`, `Locative`, `Nil`, etc.): Immediate constant pushes. The CPU pushes the full 40-bit word directly to TOS and advances sequentially by 1 word (`PC.address += 1`, `Phase::Even`).
  - **Instruction Sequencing & `CdrCode::Jump`**:
    - In Genera instruction streams, when an instruction word has `CdrCode::Jump` (`11_2` = 3), the word contains **only a single Even instruction** or a single fullword. Sequential execution advances directly to `PC.address + 1` in `Phase::Even`, bypassing any Odd phase padding or metadata.
    - **Fullword Call StartCall Semantics**: Fullword Call instructions (`0o50..=0o57`) are call starters, not immediate branches. Even with `CdrCode::Jump`, execution advances sequentially to let the caller push arguments and execute `FinishCall` (`FinishCallN`, `FinishCallTos`).
    - CDR code 1 (`CDR-NIL`) marks non-executable function trailers / debug metadata.
  - **Reset Vector Byte-Swapping vs ROM Format Invariant**:
    - **Physical EPROM Dumps (`fep330/rom.dump`, 26,214 words)**: The low 16 bits of the reset vector at `0o777400100` are byte-swapped across the 16-bit hardware data bus (`0x622b` <-> `0x2b62`).
    - **Extracted Coprocessor PROMs (`Device-PROM`, `IFEP-Kernel`) / RAM**: Payloads are stored in canonical, unswapped 32-bit format. Word offset `0xd13b` (53,563 words = `0o777550473`) maps directly to the cold-boot entry point in `IFEP-Kernel`. Never apply bus byte-swapping to extracted images.
  - **Mac Host (Big-Endian) vs Ivory (Little-Endian) Shared Memory Protocol**:
    - **Endianness Duality**: Motorola 680x0 host memory is Big-Endian; Ivory CPU data and instruction sequencing are Little-Endian (Even halfword first `<17:0>`, sub-word byte 0 at `<7:0>`).
    - **Magic Identifier**: Mac MPW C sets `ep->identifier = 'DBME'`. In 68k big-endian byte order `[0x44, 0x42, 0x4D, 0x45]`, Ivory reads this little-endian as `"EMBD"` (`0x44424D45`).
    - **68k MPW C Bitfields**: Bitfields are allocated MSB-first. In `embed.h`, `struct { long :20; ... long status:8; } fep;` places `status:8` at bits `<7:0>`.
    - **Cold Load Stream Opcodes**: Drawing command words pack `op_code` in bits `<31:24>` (`(word >> 24) & 0xFF`) and payload characters/coordinates in bits `<23:0>` / `<7:0>`.
    - **String / Buffer Byte Swapping**: Passing raw ASCII character buffers or network packets between big-endian hosts and Ivory requires 32-bit word byte-swapping (`bswap32_block`).
  - **FEP Boot ROM Virtual Addressing**:
    - Pointers to Boot ROM routines use high bits `0x00F8` or `0x0500`. The lower 19 bits (`& 0x7FFFF`) represent the word offset relative to `BOOT_ROM_START` (`0o777400000`).
  - **MacIvory Driver & Kernel Split**:
    - `Device-PROM` (`IFEP promE`, 17,120 words) contains MacIvory device drivers.
    - `IFEP-Kernel` (`IFEP promH`, 49,019 words) contains the full FEP operating system kernel.
    - Kernel words beyond the 17,120-word boundary are mapped into RAM above `BOOT_ROM_START`, enabling cross-module execution between the PROM drivers and the FEP kernel.
  - **Canonical Genera 8.3 Sources & Media** (see `docs/DEVELOPER_GUIDE.md` for full subsystem index):
    - Full 71-subsystem tree at `genera-original/sys.sct/`: `compiler/`, `i-compiler/` (`disassemble.lisp`, `i-back-end.lisp`, `i-instruction-set.lisp`), `i-sys/` (`opdef.lisp`, `sysdef.lisp`, `io-register-definitions.lisp`, `interrupts.lisp`, `merlin-scsi-hardware.lisp`, `domino-scsi-hardware.lisp`), `sys/` & `sys2/`, `embedding/` (`macivory/`, `ux/`, `rpc/`), `network/`, `debugger/`, `window/` & `dynamic-windows/`, `gc/` (`igc.lisp`), `storage/` (`storage.lisp`, `disk-driver.lisp`, `disk-definitions.lisp`, `merlin-esdi-disk-driver.lisp`), and `ifep/` (`i328-*.fep`/`.flod`).
    - **Instruction set ground truth**: Check `genera-original/sys.sct/i-sys/opdef.lisp` (`DEFOPCODE`) and `genera-original/sys.sct/i-compiler/disassemble.lisp`.
    - **Media assets**: `genera-original/worlds/genera_8_3.ilod`, `macivory/MacIvory_Virginal_9GB.img`, and `genera-original/sun/sun-ux-support/`.
    - `genera-original/`, `og2/`, `macivory/`, `linux-vlm/`, `I_Machine/`, `bitsavers/`, `ivory-fep-roms/` and `docs/reference/{macivory,extracted}/` are **local-only** (git-ignored, not part of the published repo); paths above refer to a developer's local copy.
  - **VMA=PMA Space (Zone 31) 27-Bit Window vs Physical Address Bus**:
    - Zone 31 (`0xF800_0000`–`0xFFFF_FFFF`, octal `0o37000000000`–`0o37777777777`) is the unmapped VMA=PMA window (`%WIRED-ZONE` / `%VMA-EQUALS-PMA` in `sysdef.lisp`).
    - The top 5 bits `<31:27>` are stripped to 0, providing a 27-bit unmapped address bus ($2^{27} = 128\text{ MegaWords}$).
    - Top 128 Kwords are strictly reserved:
      - `0o777400000`–`0o777577777` (64 KW): Boot ROM (FEP EPROMs, reset vector `0o777400100`).
      - `0o777600000`–`0o777777777` (64 KW): I-Bus I/O & Device Registers.
    - The absolute architectural maximum contiguous RAM fitting below Boot ROM in Zone 31 is **127.875 MegaWords** (134,086,656 words = 2,046 quanta).
    - Physical memory $\ge 128\text{ MW}$ (bit 27 = 1 on a 28-bit physical bus) cannot be addressed via Zone 31 because `VMA & 0x07FF_FFFF` truncates bit 27. RAM beyond 128 MW must be accessed through virtual demand paging via the Page Hash Table (PHT) in Zones 1..30.
  - **Authentic Motherboard Memory Layout & 8MW RAM Boundary**:
    - On physical Symbolics XL1200 / Merlin hardware and MacIvory Model 3 coprocessors (`MacIvoryModel3MaxMemory = 0x00800000L` in `Ivory.h`), main RAM is strictly configured to **8 MegaWords (8MW = 8,388,608 words, `0x0000_0000` .. `0x007F_FFFF`)**.
    - Contiguous RAM cannot cross `0x0080_0000` as it preserves an unmapped 0.5 MW guard gap (`0x0080_0000` .. `0x0087_FFFF`) before the physical monochrome video framebuffer and motherboard peripheral registers at `0x0088_0000` (`0o0042000000`).
    - Sizing presets in `MemoryConfig`: `Ram8Mw` (active default), `Ram64Mw` (power-of-two expansion), `Ram127Mw` (maximum VMA=PMA window), `Ram256Mw` (full 28-bit physical bus via PHT).
  - **Boot ROM Diagnostic Routine Dispatch Vectors**:
    - In FEP Boot ROM (`rom.dump`), indirect calls with prefix `0x00f80000` (e.g. `0x00f80003`, `0x00f80300`, `0x00f80500`, `0x00f86003`, `0x00f86103`, `0x00f86203`, `0x00f86303`, `0x00f8a320`, `0x00f8d404`) are authentic diagnostic and I/O dispatch entry points. When their target in ROM has tag `Fixnum` (normally non-callable in Lisp), they follow FEP diagnostic calling conventions and must not be rejected as `call-indirect-non-callable-target`.
  - **Ground Truth Hierarchy (Alpha VLM & Genera 8.3 Sources)**:
    - `linux-vlm/` (GPL-3.0) is cloned locally by `scripts/fetch-linux-vlm.sh` at commit `4157f067`; it is not vendored. The clean-room `emu/` must **not** consult it (see `emu/AGENTS.md`); it is reference material for documentation work only.
    - **Primary Ground Truth**: The Alpha VLM sources ([`linux-vlm/alpha-emulator/`](linux-vlm/alpha-emulator) `*.as`, `*.lisp`) and generated C stubs ([`linux-vlm/stub/`](linux-vlm/stub) `i*.c`, `stub.c`) along with Genera 8.3 system sources ([`genera-original/sys.sct/`](genera-original/sys.sct)) are the authoritative ground truth for instruction semantics, frame layouts, and ALU operations.
    - **Legacy C Emulator**: [`linux-vlm/c-emulator/emulator.c`](linux-vlm/c-emulator/emulator.c) is superseded by Alpha VLM and should be treated with caution due to known bugs and omitted edge cases.
  - **Shared Execution Helpers**:
    - Common stack manipulations, frame creation, lexical closures, ALU operations, and memory forwarding live in shared helpers in `emu/src/isa_*.c` (`isa_stack.c`, `isa_call.c`, `isa_arith.c`, `isa_lisp.c`, `isa_sys.c`) and `emu/src/cpu.c`.
    - When an instruction's stack or frame behavior is fixed, fix it in the shared helper so that all related macroinstructions inherit the correct behavior simultaneously.
  - **Function Calling & Closure Invariants**:
    - **`FINISH_CALL_N` Operand**: Per Genera `i-defs.lisp:187-189`, `i-back-end.lisp:596-608`, and Alpha VLM `ifuncom1.as:210-216`, the lower 8 bits of the instruction operand encode `(1+ n-args)` (i.e. `n-args-+1`). Calling with 0 arguments encodes low byte `1`; calling with 2 arguments encodes low byte `3`.
    - **`StartCall` Sequencing**: Call Starters (`0o50..=0o57`) advance sequentially to caller's `current_pc.address + 1, Phase::Even`, registering the callee entry in `reg::CONTINUATION` and asserting `cr.call_started = 1`.
    - **`DataType::LexicalClosure`**: Closures point to `[environment, compiled_function]`. `StartCall` / `CallIndirect` unpacks the pair, pushes the `environment` onto the stack frame as an extra argument, sets `cr.extra_argument = 1`, and points `reg::CONTINUATION` to the inner compiled function. `FinishCall` computes `new_fp = iSP - nargs - (extra_arg ? 1 : 0)`, aligning `FP` with the frame header.
  - **Physical Ivory (Rev 0–4) vs VLM (Rev 5) Boundaries**:
    - **`ChipRevision` Register**: Physical Ivory chips return `1`, `2`, `3`, or `4` (`%REGISTER-CHIP-REVISION`). VLM returns `5`.
    - **Boot Sequence**: Physical Ivory boots from physical Boot ROM EPROMs (`0o777400000`, reset vector `0o777400100`), initializing physical PHT and executing FEP firmware (`IFEP-Kernel`). VLM has no Boot ROM or FEP; host C life-support directly maps `.vlmf` worlds into memory.
    - **I/O & Life Support Compatibility**: VLM compatibility with physical UX1200 hardware applies **strictly to `embChannel` structures** in shared memory (`embDiskChannel`, `embNetChannel`, console buffers). Motherboard-level hardware (WD33C93 SCSI, Merlin ECO registers, 82586 Ethernet, Z8530 UART) exists only on physical hardware and is not present in VLM.
  - **Boot PROM Loading & GUI Power State (`emu/`)**:
    - The Boot PROM is the two raw EPROM chip dumps joined in order (`115988` low ‖ `115989` high == `rom.dump`). Load with `--rom 115988-e.bin --rom-hi 115989-e.bin` (a lone `--rom 115988-*.bin` auto-pairs its `115989` sibling) or a combined image via `--rom rom.dump`. Config: `:rom '("115988-e.bin" "115989-e.bin")` (quoted list) or a string.
    - The GUI starts **powered off**: configure in Machine Setup, then **Power On**. `--autostart` / `:autostart #t` restore run-at-start; headless, `--puppet` and `--script` runs start automatically.
  - **Unified Address Resolution Invariant**:
    - Target address resolution must exclusively route through one shared resolution helper (historically `IvoryCpu::resolve_target_address` in the removed Rust prototype) to maintain a single ground truth for Boot ROM physical ranges (`0o777400000`..`0o777577777`), Zone 31 PMA windows (`0xF800_0000`..), and virtual ROM routine prefixes (`0x00F8`, `0x04F8`, `0x0500`) without false-positive bitmasking.

---

## 6. Strict Prohibition of Synthetic Guest Code & Mock Execution (Anti-Cheating & Ground-Truth Principle)

To ensure true emulation fidelity and prevent artificial test passing, the following rules are non-negotiable invariants:

1. **Prohibition of Synthetic Guest Code for Platform Verification**:
   - **Never synthesize guest instruction streams, mock bootloaders, or fake command loops** in host code to simulate operating system or firmware behavior (such as FEP initialization, command prompts, rubout handling, or Lisp world booting).
   - **Never overwrite authentic ROM or Kernel entry addresses** (`0o777400100`, `0o777550473`, `KERNEL_RAM_BASE`) with synthetic code or fallback jump trampolines.
   - Platform verification tasks (e.g. running FEP, testing life-support handshakes, executing boot files, booting Genera) **must strictly load and execute genuine binary images**:
     - `docs/reference/macivory/fep/Device-PROM` (17,120 words)
     - `docs/reference/macivory/fep/IFEP-Kernel` (49,019 words)
     - User-supplied FEP 3.30 Boot PROM: `ivory-fep-roms/fep330/115988-e.bin` + `115989-e.bin` (two 64 KiB chip dumps) or the combined `rom.dump` (26,214 words)
     - Extracted `.vlmf` or `.ilod` world images.

2. **Prohibition of Fake String Emitters & Mock String Assertions**:
   - Never inject hardcoded string tables (`"FEP> "`, `"Machine Status: Running"`, `"Resident FEP Commands:"`, `"Loading hello.boot..."`) into guest memory or life-support buffers to satisfy test assertions.
   - Tests verifying guest execution must assert **genuine guest CPU progression**:
     - Cycle count increments (`dbg.cpu.state.cycle_count`).
     - Genuine program counter progression through authentic binary ranges without hitting sequencer fault barriers (`%halt`).
     - Authentic stack pointer (`SP`), frame pointer (`FP`), and linear pointer (`LP`) tracking.
     - Genuine hardware/channel register reads and writes across the system bus.

3. **Permissible Scope for Synthetic Instructions (Isolated Unit Tests Only)**:
   - Hand-assembled instruction sequences are permitted **only** in narrow, micro-level unit tests that verify a single isolated macroinstruction's arithmetic/bitwise contract (e.g. testing `Ldb` bit extraction, `Dpb` bit deposit, or `Aref1` array bounds in `macroinstruction_tests.rs`).
   - Synthetic instructions are **strictly prohibited** in any end-to-end, integration, stress, or platform-level test suite.

4. **Runtime Integrity & Error Propagation**:
   - Emulator CLI binaries (`main.rs`) must never suppress halts, ignore unhandled opcodes, or intercept runtime errors to artificially return exit code 0.
   - If the guest CPU encounters an unimplemented opcode or an illegal memory fault during authentic execution, it must halt and report the exact failure honestly.

---

## 7. Antigravity Agent Tooling Rules

- **`write_to_file` Artifact Metadata**:
  - `ArtifactMetadata` is strictly intended for artifacts located in the brain directory (`<appDataDir>/brain/<conversation-id>/`).
  - When creating or modifying project files in the workspace (such as `.agents/worklog/`), do not pass `ArtifactMetadata` to `write_to_file` as it causes path validation errors. Use standard file writing or shell commands instead.

