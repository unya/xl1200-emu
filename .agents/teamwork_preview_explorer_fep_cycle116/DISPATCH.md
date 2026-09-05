# Dispatch: Explorer 1 — Cycle 116 Root Cause & Instruction Disassembly

## Working Directory
`/home/pl/projects/ivory/.agents/teamwork_preview_explorer_fep_cycle116/`

## Context & Critical Objective
The Victory Auditor rejected completion because at cycle 116, execution halts permanently inside `Device-PROM` at `PC=0o0777435553` instead of executing into `IFEP-Kernel`:
```text
[CYCLE 00000115] PC=0o0777435552:even [Word: [Jump:56:0x00f80200], Inst: FULLWORD]
  OP:    CallIndirect target=0o076001000
  STATE: SP=0o0000020111 FP=0o0000020000 LP=0o0000020000 TOS=[Illegal:34:0x00f803fc]
[CYCLE 00000116] PC=0o0777435553:even [Word: [Next:65:0x09c0be4c], Inst: 0o137114]
  OP:    Halt                     SP[-179]
  STATE: SP=0o0000020113 FP=0o0000020000 LP=0o0000020000 TOS=[Next:10:0x00400001]
```

## Investigation Tasks
1. Disassemble the PROM words around `0o0777435550` through `0o0777435570` using native tooling (`ivory-disasm`). What is the actual code at `0o0777435552`?
2. Why is `CallIndirect target=0o076001000` executing?
   - What operand does `CallIndirect` read?
   - How does `CallIndirect` compute `target` in `cpu.rs`?
   - In Ivory architecture (`opdef.lisp`, `disassemble.lisp`, `emulator.c`), what is `CallIndirect` supposed to do? Does it read an address from the operand/TOS, dereference it to find a function header, or something else?
   - In `cpu.rs`, does `CallIndirect` branch, or did the Milestone 1 change incorrectly treat `CallIndirect` as sequential `PC = current_pc.address + 1`?
   - If `CallIndirect` is supposed to branch or call the target, why did PC advance to `0o0777435553`?
   - What word is stored at `0o0777435553`? Why did `[Next:65:0x09c0be4c]` decode as opcode `0o137114` (`Halt`)? Is `0o0777435553` code or data/literal?
3. Check the user's architectural note:
   - Instruction sequencing (little-endian: Even `<17:0>` then Odd `<35:18>`).
   - Physical Boot EPROM packing: 5-byte packing, reset vector byte-swapping (`0x622b -> 0x2b62`).
   - Mac 68k big-endian shared memory layout.
4. Run diagnostic commands:
   `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 120 -t --no-gui`
   `nix develop --command cargo run --bin ivory-disasm -- --help` (or disasm commands)
5. Formulate an exact technical diagnosis and fix recommendation for the worker.
6. Write your report to `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_fep_cycle116/diagnosis_report.md` and handoff to `handoff.md`.

## 2026-09-05T03:25:11Z
You are Explorer 1: Cycle 116 Root Cause & Instruction Disassembly. Your working directory is `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_fep_cycle116/`.
You are a read-only exploration agent. Do NOT modify source code files.

CRITICAL INSTRUCTIONS:
1. First read the original user request at `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` and repository guidelines at `/home/pl/projects/ivory/AGENTS.md`.
2. Read your task assignment at `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_fep_cycle116/DISPATCH.md` and the Victory Auditor report at `/home/pl/projects/ivory/.agents/victory_auditor_1/handoff.md`.
3. Investigate the CPU execution around Cycle 115 and Cycle 116:
   - Disassemble Boot PROM words around `0o0777435550` to `0o0777435600`.
   - What is `CallIndirect target=0o076001000` at Cycle 115 doing? What is the operand and what is in TOS?
   - How does `CallIndirect` work in Ivory architecture? Should it branch, and if so, where?
   - Why did Cycle 116 advance to `0o0777435553`? Is `0o0777435553` executable instructions or data? Why does `[Next:65:0x09c0be4c]` decode as opcode `0o137114` (`Halt`)?
   - Check the user's architectural note: instruction sequencing (Even then Odd), 5-byte packing, reset vector byte swapping, big-endian vs little-endian quirks.
4. Run diagnostic commands:
   - `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 120 -t --no-gui`
   - Use `ivory-disasm` or crate tools to inspect ROM dumps.
5. Write your findings and exact fix strategy to `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_fep_cycle116/diagnosis_report.md` and handoff to `handoff.md`. Send a message when complete.

## 2026-09-05T03:25:21Z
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
   In `cpu.rs` lines 73-77:
     `let target_idx = (((raw_data & 0xFF) << 8) | ((raw_data >> 8) & 0xFF)) & 0x7_FFFF;`
   Physical EPROMs have low 16 bits byte-swapped across the 16-bit bus, but extracted ROM files like `Device-PROM` already have unswapped 32-bit words! Applying byte-swapping to Device-PROM's reset vector 0x00f8d13b turns 0xd13b into 0x3bd1 (0o0777435721), jumping into the middle of instructions.
3. Live Console Prompt & Keyboard Queue:
   Once the call jumps properly into the initialization routines and IFEP-Kernel, the FEP issues genuine drawing commands to ColdLoadChannel to render the banner and "FEP> " prompt.
   Remove masking of cycle 116 in `main.rs` and mock banner in `e2e_fep_tests.rs`.
**Action**: Incorporate this exact guidance into your investigation report.
