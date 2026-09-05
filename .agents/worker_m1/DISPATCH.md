# Task Assignment: Milestone 1 Worker — Implement `crates/ivory-disk`

## Identity
- Role: Implementation Worker
- Working Directory: `/home/pl/projects/ivory/.agents/worker_m1/`
- Handoff Report: `/home/pl/projects/ivory/.agents/worker_m1/handoff.md`

## Mandatory Integrity Warning
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

## Objectives
Implement the complete, production-ready `crates/ivory-disk` crate (library and CLI binary) as specified by the Milestone 1 Explorers:
1. Workspace configuration:
   - Add `"crates/ivory-disk"` to workspace members in root `Cargo.toml`.
   - Create `crates/ivory-disk/Cargo.toml` with dependencies (`clap`, `thiserror`, `anyhow`, `tracing`, `tracing-subscriber`, `ivory-core`, `ivory-rom`).
2. Implement core modules per the explorer reports:
   - `src/error.rs`: Unified error types.
   - `src/geometry.rs`: 1280-byte sector geometry (256 Ivory words = 320 32-bit words), DPN to byte offset, LBA, CHS, capacity presets (500 MB, 1 GB, 2 GB).
   - `src/label.rs`: `DiskLabel` struct (1280 bytes / 320 words), `"LABL"` magic (`0x4C41424C`), Big-Endian serialization, Universal Time math.
   - `src/block.rs`: `FepBlockHeader` (20 bytes, `"FEPF"`, checkwords `0x555C0F55` and `0xAA9DF8AA`), `FepBlock` buffer (1280 bytes: 20B header + 1260B payload).
   - `src/dir.rs`: `FepDirEntry` (64 bytes, 16 words, name <= 32 chars, type <= 4 chars, version, lengths, flags), `DataMapExtent` (8 bytes, `n_blocks`, `start_dpn`).
   - `src/fs.rs`: High-level `FepFilesystem` (format new image, allocate extents, create file, list files, initialize system files: `>ROOT-DIRECTORY`, `>FREE-PAGES`, `>BAD-BLOCKS`, `>SEQUENCE-NUMBER`, `>HELLO.BOOT`, `>BOOT.BOOT`).
   - `src/kernel.rs`: `KernelPackager` (validate `IFEP-Kernel` at 49,019 words, `"IFEP promH"`, cold-boot vector `0o777550473`, package into 195 blocks, update `DiskLabel.kernel_path`).
   - `src/verify.rs`: `DiskVerifier` 7-tier self-audit (labels, directories, extents, block headers, checkwords, bitmap, kernel bootability, stream readability).
   - `src/main.rs`: CLI tool `ivory-disk` supporting `format`, `add-kernel`, `add-file`, `ls`, `verify`.
   - `tests/disk_tests.rs`: Comprehensive integration test suite verifying formatting, kernel packaging, and verify self-audit.

## Exclusive Write Ownership
You exclusively own:
- `/home/pl/projects/ivory/Cargo.toml` (members list only)
- `crates/ivory-disk/**`

## Verification Requirements
You must execute:
1. `nix develop --command cargo build --workspace`
2. `nix develop --command cargo test -p ivory-disk`
3. `nix develop --command cargo test --workspace`

## 2026-09-05T20:20:22Z
You are the Milestone 1 Worker for the Symbolics Ivory XL1200 project.

Your task assignment and instructions are in:
`/home/pl/projects/ivory/.agents/worker_m1/DISPATCH.md`

Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!), `/home/pl/projects/ivory/PROJECT.md`, and the three explorer reports:
- `/home/pl/projects/ivory/.agents/explorer_m1_1/report.md` (geometry, label, block)
- `/home/pl/projects/ivory/.agents/explorer_m1_2/report.md` (dir, extents, fs)
- `/home/pl/projects/ivory/.agents/explorer_m1_3/report.md` (kernel, verify, main)

Implement `crates/ivory-disk` according to these specifications.
MANDATORY INTEGRITY WARNING: DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

Run `nix develop --command cargo build --workspace` and `nix develop --command cargo test -p ivory-disk` to verify your work.
Write your handoff report to `/home/pl/projects/ivory/.agents/worker_m1/handoff.md` and keep `/home/pl/projects/ivory/.agents/worker_m1/progress.md` updated.
When done, message your parent with your summary.
