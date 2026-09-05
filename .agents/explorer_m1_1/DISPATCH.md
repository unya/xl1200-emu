# Task Assignment: Milestone 1 Explorer 1 — Crate Architecture, Geometry, Label & Block Headers

## Identity
- Role: Explorer / Technical Planning
- Working Directory: `/home/pl/projects/ivory/.agents/explorer_m1_1/`
- Target Report: `/home/pl/projects/ivory/.agents/explorer_m1_1/report.md`
- Handoff Report: `/home/pl/projects/ivory/.agents/explorer_m1_1/handoff.md`

## Objectives
Plan the crate structure and foundational disk modules for `crates/ivory-disk`:
1. Workspace integration: Define `crates/ivory-disk/Cargo.toml` dependencies and add to workspace root `Cargo.toml`.
2. Geometry module (`src/geometry.rs`): 1280-byte sector geometry (256 40-bit words = 320 32-bit words), DPN to byte offset translation, LBA calculation, and CHS parameters.
3. Disk Label module (`src/label.rs`): `DiskLabel` struct layout (320 32-bit words), `"LABL"` magic (`0x4C41424C`), serialization, deserialization, timestamp handling, and boot path fields.
4. Block Header module (`src/block.rs`): `FepBlockHeader` struct layout, `"FEPF"` magic (`0x46455046`), sequence numbers, checkwords (`0x555C0F55`, `0xAA9DF8AA`), and 1280-byte block buffer wrapper.
5. Provide exact Rust type definitions, error types, and concrete implementation recommendations for the Worker. Do NOT implement the code yourself.

## Authoritative Inputs
- `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!)
- `/home/pl/projects/ivory/PROJECT.md`
- `/home/pl/projects/ivory/.agents/survey_fs_explorer/report.md`
- `docs/DEVELOPER_GUIDE.md`

## Constraints
- Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` completely.
- Strictly adhere to AGENTS.md.
- Explorer only: analyze and recommend implementation strategies; do not edit source code.
- Write `report.md`, `handoff.md`, and update `progress.md`.

## 2026-09-05T20:15:54Z
You are Milestone 1 Explorer 1 for the Symbolics Ivory XL1200 project.

Your task assignment and instructions are in:
`/home/pl/projects/ivory/.agents/explorer_m1_1/DISPATCH.md`

Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!), `/home/pl/projects/ivory/PROJECT.md`, and `/home/pl/projects/ivory/.agents/survey_fs_explorer/report.md`.
Plan the crate structure, geometry calculations (1280-byte sector, 256 Ivory words), DiskLabel struct ("LABL"), and FepBlockHeader struct ("FEPF", checkwords) for `crates/ivory-disk`.
Write your full findings and recommendations to `/home/pl/projects/ivory/.agents/explorer_m1_1/report.md`.
Write your handoff to `/home/pl/projects/ivory/.agents/explorer_m1_1/handoff.md` and keep `/home/pl/projects/ivory/.agents/explorer_m1_1/progress.md` updated.
When done, message your parent with your summary.
