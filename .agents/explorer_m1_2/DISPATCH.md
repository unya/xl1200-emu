# Task Assignment: Milestone 1 Explorer 2 — Directory Architecture, Extents & System Files

## 2026-09-05T20:15:54Z

### Identity
- Role: Explorer / Technical Planning
- Working Directory: `/home/pl/projects/ivory/.agents/explorer_m1_2/`
- Target Report: `/home/pl/projects/ivory/.agents/explorer_m1_2/report.md`
- Handoff Report: `/home/pl/projects/ivory/.agents/explorer_m1_2/handoff.md`

### Objectives
Plan the directory structure, file allocation, and filesystem management modules for `crates/ivory-disk`:
1. Directory Entry module (`src/dir.rs`): `FepDirEntry` struct layout (64 bytes), max 32-char filename, max 4-char type extension, version number, length in bytes and pages, flags (locked, system, deleted).
2. Extent Data Maps: `DataMapExtent` struct `(n_blocks, start_dpn)` array, encoding, decoding, and block indexing for multi-extent files.
3. System Files Management (`src/fs.rs`):
   - Initialization of `>ROOT-DIRECTORY.DIR.1`
   - Creation of `>FREE-PAGES.FEP.1` allocation bitmap
   - Creation of `>BAD-BLOCKS.FEP.1` defect map
   - Sequence numbering in `>SEQUENCE-NUMBER.FEP.1`
   - Boot scripts `>HELLO.BOOT.1` and `>BOOT.BOOT.1`
4. Provide exact Rust struct definitions, byte serializations, error conditions, and concrete implementation recommendations for the Worker. Do NOT implement the code yourself.

### Authoritative Inputs
- `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!)
- `/home/pl/projects/ivory/PROJECT.md`
- `/home/pl/projects/ivory/.agents/survey_fs_explorer/report.md`
- `docs/DEVELOPER_GUIDE.md`

### Constraints
- Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` completely.
- Strictly adhere to AGENTS.md.
- Explorer only: analyze and recommend implementation strategies; do not edit source code.
- Write `report.md`, `handoff.md`, and update `progress.md`.
