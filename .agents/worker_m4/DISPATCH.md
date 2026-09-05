# Task Assignment: Milestone 4 Worker — Standalone Reset & Boot Execution Integration

## Identity
- Role: Implementation Worker
- Working Directory: `/home/pl/projects/ivory/.agents/worker_m4/`
- Target Report: `/home/pl/projects/ivory/.agents/worker_m4/report.md`
- Handoff Report: `/home/pl/projects/ivory/.agents/worker_m4/handoff.md`

## Objectives
Implement the standalone reset and authentic boot execution integration in `crates/xl1200-emu`:

1. **CPU Pipeline Fixes (`crates/xl1200-emu/src/cpu.rs`)**:
   - In `resolve_target_address` (line 253), expand mask to support `0x04F8_0000` subroutine jump targets:
     `if (raw_addr & 0x07F8_0000) == 0x00F8_0000 || (raw_addr & 0x07F8_0000) == 0x04F8_0000`
   - In `CallIndirect` / fullword call instructions, when `word.cdr() == CdrCode::Jump`, branch immediately to the resolved target address rather than falling through into subsequent words.
   - Replace octal literal `0o3700000000` with `Address::ZONE31_VMA_BASE` (`0xF800_0000`).

2. **System Bus Enhancements (`crates/xl1200-emu/src/bus.rs`)**:
   - Define `pub const ZONE31_VMA_BASE: u32 = 0xF800_0000;`.
   - Update `normalize_pma` to check `raw >= Address::ZONE31_VMA_BASE` (or `raw >= ZONE31_VMA_BASE`).
   - Fix RAM addressing transparency in `read_word`:
     `self.ram.get(&addr.as_u32()).or_else(|| self.ram.get(&pma)).copied().unwrap_or(Word::NULL)`
     This guarantees that disk sectors written to RAM via SCSI DMA at PMA are immediately visible when read via Zone 31 VMA (`0xF800_0000 | PMA`).

3. **Standalone Hardware Assembly & CLI (`crates/xl1200-emu/src/main.rs`)**:
   - Expand `Args` with:
     `--machine <xl1200|nxp1000>` (default `xl1200`)
     `--debug-switch <on|off>` (default `on`)
     `--serial <stdio|pty|none>` (default `none`)
     `--max-cycles <N>` (optional cycle limit)
     `--trace [INTERVAL]` (optional cycle trace)
   - In `main()`:
     When running standalone (non-MacIvory), instantiate `HardwareManager::new()` and `SystemBus::with_hardware(rom, hw)`.
     Attach virtual disk if `--disk` is specified (`bus.attach_disk(&disk_path)`).
     Attach stdio serial backend if `--serial stdio` is specified.
     Reset CPU with `cpu.reset_with_bus(&bus)`.
     Run stepping loop up to `--max-cycles`, handling halts, tracing, and diagnostics cleanly.

4. **Virtual Disk Generation & Integration Tests**:
   - Create `crates/xl1200-emu/tests/m4_boot_integration_tests.rs`:
     - Test reset vector byte-swapping: `0o777400100` -> `0o0777425542`.
     - Test Cycle 22 call indirection past Cycle 30.
     - Test genuine stepping past reset vector through initial device probing for >= 50,000 cycles without halts or unhandled opcodes.
     - Test active storage controller transactions (WD33C93 SASR/SCMD) transferring virtual disk sectors into RAM with `"LABL"` and `"FEPF"` verification.
     - Test serial UART or framebuffer diagnostic activity.
     - Test CLI argument parsing and standalone platform execution.

## Mandatory Anti-Cheating & Integrity Invariant
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

## Verification
- `nix develop --command cargo build --workspace`
- `nix develop --command cargo test -p xl1200-emu --test m4_boot_integration_tests`
- `nix develop --command cargo test -p xl1200-emu --test standalone_tier1_tests`
- `nix develop --command cargo test -p xl1200-emu --test standalone_tier2_boundaries_tests`
- `nix develop --command cargo test -p xl1200-emu --test standalone_tier3_combinations_tests`
- `nix develop --command cargo test -p xl1200-emu --test standalone_tier4_scenarios_tests`
- `nix develop --command cargo test --workspace`

## 2026-09-05T21:16:57Z
Received dispatch request to implement Milestone 4:
- CPU pipeline fixes in `crates/xl1200-emu/src/cpu.rs`
- System bus enhancements in `crates/xl1200-emu/src/bus.rs`
- Standalone hardware assembly & CLI in `crates/xl1200-emu/src/main.rs`
- Integration tests in `crates/xl1200-emu/tests/m4_boot_integration_tests.rs`
- Verification across workspace tests

