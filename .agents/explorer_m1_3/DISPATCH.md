# Task Assignment: Milestone 1 Explorer 3 — Kernel Packaging, CLI Interface & Verification

## Identity
- Role: Explorer / Technical Planning
- Working Directory: `/home/pl/projects/ivory/.agents/explorer_m1_3/`
- Target Report: `/home/pl/projects/ivory/.agents/explorer_m1_3/report.md`
- Handoff Report: `/home/pl/projects/ivory/.agents/explorer_m1_3/handoff.md`

## Objectives
Plan the kernel packaging module, CLI tool, and verification logic for `crates/ivory-disk`:
1. Kernel Packaging module (`src/kernel.rs`):
   - Sourcing from `docs/reference/macivory/fep/IFEP-Kernel` (49,019 words, 5-byte word packing).
   - Validating `"IFEP promH"` header in words 0 and 1.
   - Validating cold-boot vector at word offset 36,443 (`0o777550473`).
   - Writing kernel blocks with `FepBlockHeader` into the virtual disk and updating `DiskLabel.kernel_path`.
2. CLI Binary (`src/main.rs`):
   - Design CLI subcommands using `clap`:
     - `format --image <path> --size-mb <N> --pack-name <name>`
     - `add-kernel --image <path> --kernel <path> --target-name <name> [--set-default]`
     - `add-file --image <path> --local-file <path> --target-name <name> --type <type>`
     - `ls --image <path>`
     - `verify --image <path>`
3. Verification module:
   - Self-audit verifying partition bounds, block checksums, extent integrity, and stream readability.
4. Provide concrete implementation guidance and code structure for the Worker. Do NOT implement the code yourself.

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
You are Milestone 1 Explorer 3 for the Symbolics Ivory XL1200 project.

Your task assignment and instructions are in:
`/home/pl/projects/ivory/.agents/explorer_m1_3/DISPATCH.md`

Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!), `/home/pl/projects/ivory/PROJECT.md`, and `/home/pl/projects/ivory/.agents/survey_fs_explorer/report.md`.
Plan the IFEP-Kernel packaging (49,019 words, 5-byte packing, "IFEP promH", vector 0o777550473), CLI interface (clap subcommands format, add-kernel, add-file, ls, verify), and verification logic for `crates/ivory-disk`.
Write your full findings and recommendations to `/home/pl/projects/ivory/.agents/explorer_m1_3/report.md`.
Write your handoff to `/home/pl/projects/ivory/.agents/explorer_m1_3/handoff.md` and keep `/home/pl/projects/ivory/.agents/explorer_m1_3/progress.md` updated.
When done, message your parent with your summary.
