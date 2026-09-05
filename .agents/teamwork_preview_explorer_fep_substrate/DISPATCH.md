# Dispatch: Explorer 2 — MacIvory Substrate C Code & FEP Kernel Entry

## Working Directory
`/home/pl/projects/ivory/.agents/teamwork_preview_explorer_fep_substrate/`

## Context & Critical Objective
The Victory Auditor rejected completion because the CPU never executes beyond PROM into `IFEP-Kernel`.
We need to understand how the MacIvory host substrate boots the FEP, loads `IFEP-Kernel`, and transfers control from `Device-PROM` to `IFEP-Kernel`.

## Investigation Tasks
1. Investigate the recovered MacIvory substrate C bootloader sources in `docs/reference/macivory/substrate/`:
   - `kernel/reset.c`
   - `kernel/Cold-Load.c`
   - `include/embed.h`
   - Any loader, memory setup, or boot files.
2. How does the MacIvory host load `IFEP-Kernel`?
   - Where is `IFEP-Kernel` loaded? (Addresses `0o777441340` through `0o777601132` in RAM?)
   - How does the PROM code know where `IFEP-Kernel` is located?
   - Does `Device-PROM` call a vector in the communication area (`embCommunicationArea`), or does it call an address in the FEP communication area (`0o001011000`), or does it jump to a fixed address?
   - What data structures in `embCommunicationArea` does `Device-PROM` check before entering the FEP kernel?
3. Check `crates/xl1200-emu/src/macivory.rs` and `crates/xl1200-emu/src/life_support/`:
   - How is the emulator currently setting up `macivory` mode?
   - Is `IFEP-Kernel` loaded into memory when `--macivory` is passed?
   - If not, how should `IFEP-Kernel` (or the kernel image) be loaded into the bus?
   - Where are the PROM / Kernel image files in the repository (e.g. `proms/`, `roms/`, or embedded bytes)?
4. Formulate the exact mechanism required for the CPU to transfer execution from `Device-PROM` into `IFEP-Kernel`.
5. Write your report to `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_fep_substrate/substrate_report.md` and handoff to `handoff.md`.

## 2026-09-05T03:25:11Z
You are Explorer 2: MacIvory Substrate C Code & FEP Kernel Entry. Your working directory is `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_fep_substrate/`.
You are a read-only exploration agent. Do NOT modify source code files.

CRITICAL INSTRUCTIONS:
1. First read the original user request at `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` and repository guidelines at `/home/pl/projects/ivory/AGENTS.md`.
2. Read your task assignment at `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_fep_substrate/DISPATCH.md` and the Victory Auditor report at `/home/pl/projects/ivory/.agents/victory_auditor_1/handoff.md`.
3. Investigate the MacIvory host substrate and bootloader sources in `docs/reference/macivory/substrate/` (`embed.h`, `kernel/reset.c`, `kernel/Cold-Load.c`, etc.):
   - How does MacIvory boot? How does `Device-PROM` transition into `IFEP-Kernel`?
   - Where is `IFEP-Kernel` stored and loaded into memory?
   - What data structures or vectors does `Device-PROM` read to jump into `IFEP-Kernel`?
   - Does `embCommunicationArea` or physical memory need specific vectors or flags to trigger the kernel jump?
4. Run diagnostic tools or inspect code as needed.
5. Write your report to `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_fep_substrate/substrate_report.md` and handoff to `handoff.md`. Send a message when complete.

## 2026-09-05T03:25:21Z (Parent Message)
**Context**: Urgent Architectural Remediation Guidance from Parent / Host
**Content**: Please incorporate the following ground-truth architectural discoveries:
1. Root Cause for Cycle 116 Halt (CallIndirect with cdr=Jump):
   At cycle 115 (PC=0o0777435552), Device-PROM executes:
     0o0777435552: [CALL IndirectPrefetch cdr=Jump] target=0o0076001000 (0x00f80200)
   In `cpu.rs` (lines 268-277), `CallIndirect` / `IndirectPrefetch` resolves the entry address (0o777401000), but currently executes:
     self.state.pc = Pc::new(current_pc.address + 1, Phase::Even);
   Because it sequentially increments PC to current_pc.address + 1 instead of branching when cdr == CdrCode::Jump, it falls into 0o0777435553 which is packed with Even: Halt SP[-179].
   When `word.cdr() == CdrCode::Jump`, fullword Call instructions must branch immediately to the callee entry point (`self.state.pc = Pc::new(entry_addr, phase)`).
2. Reset Vector Byte-Swapping vs ROM Type:
   In `cpu.rs` lines 73-77, physical EPROMs have low 16 bits byte-swapped, but extracted ROM files like `Device-PROM` already have unswapped 32-bit words! Applying byte-swapping to Device-PROM's reset vector 0x00f8d13b turns 0xd13b into 0x3bd1 (0o0777435721), jumping into the middle of instructions.
3. Live Console Prompt & Keyboard Queue:
   Once the call jumps properly into the initialization routines and IFEP-Kernel, the FEP issues genuine drawing commands to ColdLoadChannel to render the banner and "FEP> " prompt.
**Action**: Incorporate this exact guidance into your investigation report.
