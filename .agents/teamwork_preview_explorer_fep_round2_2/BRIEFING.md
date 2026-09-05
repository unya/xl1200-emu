# BRIEFING — 2026-09-05T07:15:00Z

## Mission
Investigate Reset Vector Entry into IFEP-Kernel, disassemble 0o777550473 vs 0o777435721, trace CPU execution, analyze cold load console prompt and keyboard queue interaction, and provide actionable remediation specifications.

## 🔒 My Identity
- Archetype: explorer
- Roles: investigation, synthesis
- Working directory: /home/pl/projects/ivory/.agents/teamwork_preview_explorer_fep_round2_2
- Original parent: 50416c9b-bc18-4f33-9caa-f0ad14bfa549
- Milestone: M4 Remediation (Round 2)

## 🔒 Key Constraints
- Read-only investigation — do NOT implement in source code
- Strictly adhere to AGENTS.md and Jujutsu (--no-pager) conventions
- Write all findings and reports to our working directory only

## Current Parent
- Conversation ID: 50416c9b-bc18-4f33-9caa-f0ad14bfa549
- Updated: not yet

## Investigation State
- **Explored paths**:
  - `crates/xl1200-emu/src/cpu.rs:71-80`
  - `docs/reference/macivory/fep/Device-PROM`
  - `docs/reference/macivory/substrate/Ivory.c`
  - `crates/xl1200-emu/src/life_support/cold_load.rs`
  - `crates/xl1200-emu/tests/e2e_fep_tests.rs`
  - `og2/combined-release/sys.sct/embedding/`
- **Key findings**:
  - Byte-swapping at `cpu.rs:75` turns `0x00f8d13b` into `0x3bd1` (`0o777435721`), causing a 37-cycle loop at `0o777401000` with 32-word stack leak per iteration.
  - Unswapped `0xd13b` (`0o777550473`) points to word 36,443 in `IFEP-Kernel`, which pushes 10 constants and then executes `Jump FP[0x36]`, branching to 0 because FP is uninitialized.
  - Architectural root cause: `Device-PROM` is a driver class definitions overlay (`PSCSI-TAPE`, `COLD-LOAD-CONSOLE`, etc.). Word `0o100` is method slot #43 of `PSCSI-TAPE`, not a boot vector. Authentic MacIvory hardware injects `ivBR` (Pseudo BootROM) into RAM at `0o777400000` prior to starting CPU.
  - Full specifications provided for `cpu.rs`, `macivory.rs`, `cold_load.rs`, and `e2e_fep_tests.rs` to boot genuine FEP console prompt and process `--send-command`.
- **Unexplored areas**:
  - None. Investigation complete and fully documented.

## Key Decisions Made
- Concluded that byte-swapping should be restricted to physical EPROMs (`word_count == 26214`).
- Specified that `LifeSupportManager::init` in Coprocessor mode must install the coprocessor bootloader / FEP runner at `0o777400100` (`ivBR` behavior).
- Specified clean removal of test mocks from `e2e_fep_tests.rs`.

## Artifact Index
- `DISPATCH.md` — Assignment and instructions
- `BRIEFING.md` — Persistent working state
- `progress.md` — Heartbeat and activity log
- `kernel_report.md` — Detailed technical investigation report (15 KB)
- `handoff.md` — 5-component hard handoff report (10 KB)
- `initial.json` — Initialized emulator snapshot
- `kernel_reset.json` — Snapshot configured for `0o777550473` unswapped testing

