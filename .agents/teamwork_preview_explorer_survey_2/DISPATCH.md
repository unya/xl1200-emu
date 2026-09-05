# Task Assignment: Survey Explorer 2 — Embedded Life-Support Handshake & Memory Mapping

## Identity & Scope
- Working directory: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_2`
- Original Request path: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
- Mission Area: R2 — Embedded Life-Support Handshake & Memory Mapping

## Objectives
1. Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` and `/home/pl/projects/ivory/AGENTS.md` thoroughly.
2. Investigate the current life-support, memory bus, and coprocessor implementation in the workspace (crates like `xl1200-emu`, `ivory-rom`, etc.) and reference docs:
   - `docs/DEVELOPER_GUIDE.md`
   - `docs/macivory-vs-xl1200-fep.md`
   - `docs/reference/macivory/substrate/` (C implementation of life support)
   - `og2/combined-release/sys.sct/embedding/`
3. Survey the `embCommunicationArea` shared memory protocol at octal `0o001011000`. Examine FEP reset handling (`ResetRequest::FEPReset` / `GuestStatus::Running`), virtual device channel linked list structure and initialization.
4. Survey memory mapping for `Device-PROM` (17,120 words) and `IFEP-Kernel` (49,019 words) into bus address space. Understand how ROM/RAM segments are mapped, how boot addresses translate, and how the FEP accesses PROM vs Kernel memory.
5. Identify discrepancies between the current emulator life-support/memory implementation and the reference C implementation / documentation.
6. Provide a detailed report and inventory of:
   - Current state vs required behavior for `embCommunicationArea`, reset handshake, channels, and memory mapping.
   - Specific data structures, memory addresses, byte offsets, state transitions, and memory regions.
   - Concrete recommendations for the implementation plan.

## Output Requirements
Write your detailed report to `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_2/survey_report.md` and your final handoff to `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_2/handoff.md`.
Send a message when completed.

## 2026-09-05T01:49:45Z
You are Survey Explorer 2. Your working directory is /home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_2/.
You are a read-only exploration agent. Do NOT modify source code files.

CRITICAL INSTRUCTIONS:
1. First read the original user request at `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` and repository guidelines at `/home/pl/projects/ivory/AGENTS.md`.
2. Also read your task assignment at `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_2/DISPATCH.md`.
3. Survey R2: Embedded Life-Support Handshake & Memory Mapping:
   - Service embCommunicationArea shared memory protocol at octal 0o001011000.
   - FEP reset handling (ResetRequest::FEPReset / GuestStatus::Running).
   - Virtual device channel linked list initialization and layout.
   - Memory mapping for Device-PROM (17,120 words) and IFEP-Kernel (49,019 words) into bus address space.
   - Examine current life-support and memory bus in crates (e.g. xl1200-emu, ivory-rom), test runs with `nix develop --command cargo test` and `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui`.
   - Consult reference sources: docs/DEVELOPER_GUIDE.md, docs/macivory-vs-xl1200-fep.md, docs/reference/macivory/substrate/, og2/combined-release/sys.sct/embedding/.
4. Document full findings, gap analysis, and recommended implementation milestones in `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_2/survey_report.md` and write your completion handoff to `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_2/handoff.md`.
5. When complete, send a message to parent summarizing your findings and the artifact locations.

