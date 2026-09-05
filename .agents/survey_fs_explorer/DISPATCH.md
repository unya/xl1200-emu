# Task Assignment: Survey Explorer 2 — FEP Filesystem Specification & Disk Tooling

## Identity
- Role: Technical Investigation & Spec Mining
- Working Directory: `/home/pl/projects/ivory/.agents/survey_fs_explorer/`
- Target Report: `/home/pl/projects/ivory/.agents/survey_fs_explorer/report.md`
- Handoff Report: `/home/pl/projects/ivory/.agents/survey_fs_explorer/handoff.md`

## Objectives
Investigate the FEP filesystem format, disk layout, and `IFEP-Kernel` packaging specifications required for the FEP 3.30 PROM bootloader to locate and boot the kernel:
1. Physical and logical disk layout: Sector size, block size (e.g. 512-byte blocks vs 256-word pages), cylinder/head/sector or LBA addressing, and disk label / volume header format.
2. Partition table format: How are partitions defined? What partition types exist (e.g. FEP partition, BOOT partition, PAGE partition)? What magic numbers, flags, and boundaries are required?
3. FEP Directory Structure: How are files (specifically `IFEP-Kernel` or boot files) indexed, formatted, and stored in the FEP partition? What are the directory header, entry layout, filename encoding, block pointers, allocation maps, and checksum algorithms?
4. Kernel binary packaging: Where is `IFEP-Kernel` sourced (`docs/reference/macivory/fep/IFEP-Kernel` or extracted boot files)? What is its exact internal word/byte format, entry point, load address, and headers?
5. Tooling Design: Specify the exact design of the workspace Rust tooling (CLI binary or library) to format and generate virtual disk images matching these specifications, along with validation checks.

## Authoritative Inputs
- `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (read this first!)
- `docs/DEVELOPER_GUIDE.md`
- `docs/reference/macivory/fep/`
- `og2/combined-release/sys.sct/storage/` (especially `disk-driver.lisp`, `disk-definitions.lisp`, `fep-file-system.lisp` if present)
- `crates/` in the workspace

## Requirements & Constraints
- Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` completely.
- Strictly adhere to AGENTS.md.
- Document binary layouts, struct definitions, magic numbers, checksum formulas, and block layout diagrams in `report.md`.
- Write a complete `handoff.md` and `progress.md` in your working directory when finished.

## 2026-09-05T20:01:06Z
<USER_REQUEST>
You are Survey Explorer 2 for the Symbolics Ivory XL1200 standalone emulation project.

Your task assignment and instructions are in:
`/home/pl/projects/ivory/.agents/survey_fs_explorer/DISPATCH.md`

Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!), `docs/DEVELOPER_GUIDE.md`, and references in `og2/combined-release/sys.sct/storage/`.
Investigate the FEP filesystem format, disk structures (volume header, partition table, directory entries, block size, checksums), and how `IFEP-Kernel` is packaged and located on disk.
Specify the design of the workspace Rust tooling to format and generate valid FEP virtual disk images containing `IFEP-Kernel`.
Write your full findings to `/home/pl/projects/ivory/.agents/survey_fs_explorer/report.md`.
Write your handoff report to `/home/pl/projects/ivory/.agents/survey_fs_explorer/handoff.md` and keep `/home/pl/projects/ivory/.agents/survey_fs_explorer/progress.md` updated.
When done, message your parent with your summary.
</USER_REQUEST>
