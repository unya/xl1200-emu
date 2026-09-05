## 2026-09-05T14:40:05Z

You are a Specification Miner agent.
Your working directory is: `/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_ifep_cmds/`
Authoritative requirements file: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (You MUST read this file first before starting work).
Project root: `/home/pl/projects/ivory/`

## Objective
Investigate Milestone 2.5 (Bidirectional Communication & Authentic IFEP Command Execution) and Milestone 3 (Test Augmentation & Verification Suite).

Specifically investigate:
1. **IFEP Command Reader & Prompt Loop**:
   - How does the FEP command loop read from the Cold Load keyboard stream?
   - What are the exact requirements and expected outputs for primary FEP commands:
     1. `Show Status`: Displays machine status, processor state, memory size, program counters.
     2. `Hello [filename]`: Loads and processes `hello.boot` (or specified boot script) to initialize hardware tables and configuration.
     3. `Help` / `?`: Lists resident FEP commands and explains command syntax.
   - Look at `bitsavers/software/genera_8/Site_Operations.pdf` and other documentation in `docs/` and `og2/combined-release/sys.sct/sys/`.
   - How does the coprocessor runner provide graceful fallback for unhandled or unsupported internal subroutines without crashing or CPU panicking?
2. **Test Augmentation & Verification Architecture**:
   - Current test suite structure in `crates/xl1200-emu/tests/e2e_fep_tests.rs` and other test files.
   - How to test macroinstructions (unit tests in `cpu.rs` or integration tests).
   - How to test coprocessor signals end-to-end.
   - How to test FEP command injection and screen text verification cleanly and authentically without mock string emitters (Anti-Cheating Invariant).

## Boundaries
- DO NOT write implementation code or modify codebase source files. This is a read-only investigation.
- Update your `progress.md` with timestamps as you progress.
- Write your comprehensive findings to `/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_ifep_cmds/report.md`
- When complete, write `/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_ifep_cmds/handoff.md` and send a message back to parent.
