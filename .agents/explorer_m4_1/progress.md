# Progress Log — Milestone 4 Explorer 1

Last visited: 2026-09-05T21:16:30Z

## Completed Tasks
- [x] Verified reset vector sequence at `0o777400100`:
  - Traced 5-byte packing at byte offset `0x0140` (`[0x00, 0xF8, 0x1C, 0x62, 0x2B]`).
  - Verified 16-bit bus byte-swapping `0x622B` $\leftrightarrow$ `0x2B62` (word 11,106 = `0o25542`).
  - Confirmed target address `0o0777425542` contains authentic entry code (`BranchTrueElseNoPop`), while unswapped `0o0777461053` contains unprogrammed zeros.
- [x] Diagnosed Cycle 22 Call Indirection Bug in `crates/xl1200-emu/src/cpu.rs:253`:
  - Traced instruction at `0o0777401735` (`[CALL IndirectPrefetch cdr=Jump target=0o0076000003]`).
  - Analyzed Word 3 (`0o0777400003`) containing `[MonitorForward cdr=Next] 0x04F8_0000`.
  - Identified mask failure `(0x04F8_0000 & 0xFFF8_0000) == 0x00F8_0000` rejecting monitor bit 26 (`0x0400_0000`).
  - Traced resulting fallthrough into inline fixnum literals (Cycles 23–29) and sequencer halt at Cycle 30 (`0o0777401744`).
  - Formulated exact fix: `if (raw_addr & 0x07F8_0000) == 0x00F8_0000 || (raw_addr & 0x07F8_0000) == 0x04F8_0000`.
- [x] Proven Zone 31 VMA literal standardization:
  - Mathematically proved `0o3700000000` (8 zeroes) is 30 bits (`0x1F00_0000`, Zone 3).
  - Cited Genera 2.0 ground truth (`sysdef.lisp` lines 1162, 1181–1184) confirming Zone 31 is bits $\langle 31:27 \rangle$ ($31 \ll 27 = \text{0xF800\_0000} = 0o37000000000$, 9 zeroes).
  - Located all occurrences in `cpu.rs:256`, `bus.rs:80`, `bus.rs:144`, and `standalone_harness/mod.rs:1079`.
  - Standardized on `ZONE31_VMA_BASE = 0xF800_0000`.
- [x] Generated concrete patch proposals for all affected files.
- [x] Published comprehensive report at `/home/pl/projects/ivory/.agents/explorer_m4_1/report.md`.
- [x] Published self-contained 5-component handoff report at `/home/pl/projects/ivory/.agents/explorer_m4_1/handoff.md`.
- [x] Ready to notify parent via `send_message`.
