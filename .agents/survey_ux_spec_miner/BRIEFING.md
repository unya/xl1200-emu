# BRIEFING — 2026-09-08T13:08:20+02:00

## Mission
Extract and document exact specifications, constants, structures, and protocols from Sun-UX life support implementation in genera-original/sun/sun-ux-support/src/ for UX1200 coprocessor boot and FEP interaction.

## 🔒 My Identity
- Archetype: specification-miner
- Roles: Teamwork specialist, external domain expert
- Working directory: /home/pl/projects/ivory/.agents/survey_ux_spec_miner
- Original parent: bf391ea3-ffb9-4ec1-8b42-2478354ff5d2
- Milestone: UX1200 Coprocessor Boot & Life Support Specification Mining

## 🔒 Key Constraints
- Do NOT implement anything — read-only spec mining
- Be thorough and probe all discovered features, edge cases, error conditions, inputs, outputs
- Never use ArtifactMetadata when writing files in workspace
- Report to spec_report.md and handoff.md, then message parent via send_message

## Current Parent
- Conversation ID: bf391ea3-ffb9-4ec1-8b42-2478354ff5d2
- Updated: 2026-09-08T13:08:20+02:00

## Task Summary
- **What to build**: Comprehensive specification report on Sun-UX life support (boot, reset, PROM loading, communication area, diagnostic probing, cold load queues and opcodes, character translation).
- **Success criteria**: spec_report.md with Features Discovered table, Edge Cases table, exact constants, structs, packet formats; handoff.md with 5 components; parent notified.
- **Interface contracts**: genera-original/sun/sun-ux-support/src/
- **Code layout**: .agents/survey_ux_spec_miner/

## Key Decisions Made
- Prioritized primary source code in genera-original/sun/sun-ux-support/src/ over secondary docs.
- Confirmed `solstice-device.prom` has 18,464 words (92,322 bytes) with reset vector `0x00f88e40` pointing to word 36,416 (`0o777507100`), which cleanly resolves into `IFEP-Kernel` overlay at `0o777444040` (word offset 17,952).
- Mined 48 features and 22 edge cases, documenting exact constants, enums, packet bitfields, and queue flow control.

## Artifact Index
- /home/pl/projects/ivory/.agents/survey_ux_spec_miner/spec_report.md — Full specification report
- /home/pl/projects/ivory/.agents/survey_ux_spec_miner/handoff.md — 5-component handoff report
- /home/pl/projects/ivory/.agents/survey_ux_spec_miner/progress.md — Liveness heartbeat and task progress
