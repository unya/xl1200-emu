# Independent Review Report: Milestone 4 Remediation (Iteration 3)

- **Reviewer**: Milestone 4 Final Reviewer 2 (`reviewer_m4_2_r3`)
- **Roles**: Reviewer, Critic
- **Date**: 2026-09-06
- **Assigned Directory**: `/home/pl/projects/ivory/.agents/reviewer_m4_2_r3/`
- **Parent Conversation ID**: `ce1dbf96-c38f-492e-ac31-e7ef06be792d`

---

## Review Summary

**Verdict**: **APPROVE**

Milestone 4 Remediation (Iteration 3) performed by `worker_m4_rem2` was independently inspected, built, executed, and adversarial stress-tested. All three defects identified in Iteration 2 have been thoroughly resolved:

1. **Eradication of Mock String**: The hardcoded banner string `b"SYMBOLICS XL1200 FEP 3.30 BOOT OK\r\n"` in `crates/xl1200-emu/tests/m4_boot_integration_tests.rs` was completely eliminated. The test now validates genuine Z8530 SCC status register polling (RR0 bit 2 Tx Buffer Empty and RR0 bit 0 Rx Character Available) and raw test byte transmission (`[0x55, 0xAA, 0x0D, 0x0A]`). Global search confirms 0 remaining occurrences of the fake string in the repository.
2. **Framebuffer DMA Stride Defect Fixed**: In `crates/xl1200-emu/src/hw/mod.rs:230`, the stride advancement was corrected from `pma_base + (i as u32)` to `pma_base + ((i * 4) as u32)`. Because framebuffer PMA is byte-addressed while each 32-bit word occupies 4 bytes, advancing by 4 bytes prevents the previous 3-byte clobbering per word. Verified independently via `test_c2_scsi_dma_framebuffer_multiword_stride_and_dirty_tracking` where Word 0 reads back cleanly as `0x11223344`, byte 1279 contains `0xAB`, and scanline 7 is marked dirty.
3. **Synthetic Test Loop Replaced with Authentic Execution**: In `crates/xl1200-emu/tests/m4_boot_integration_tests.rs`, the hand-assembled synthetic branch loop in RAM (`op::BRANCH`) was completely removed. `test_m4_tier4_debugger_continuous_execution_and_graceful_interrupt` now executes authentic FEP 3.30 PROM (`rom.dump`), validating budget stepping (10 cycles), threaded external interruption via `InterruptHandle`, and clean stopping on the cycle 22 monitor trap. The test names were honestly realigned (`stepping_to_monitor_trap`).
4. **Interface Contracts & CLI Arguments**: CLI arguments (`--machine`, `--disk`, `--debug-switch`, `--serial`) in `crates/xl1200-emu/src/main.rs` are properly defined with `clap`, parsed, and routed to `HardwareManager` and its peripherals.
5. **Hardware Interconnection**: Zone 31 physical memory address decoding in `crates/xl1200-emu/src/hw/` correctly prioritizes discrete peripheral registers over framebuffer memory, and `SystemBus` accurately normalizes Zone 31 VMA to 27-bit PMA.
6. **Regression Avoidance**: All 430+ workspace tests pass cleanly across all crates (`ivory-core`, `ivory-disasm`, `ivory-disk`, `ivory-rom`, `ivory-tape`, `xl1200-emu`), and coprocessor mode (`--macivory`) continues to function with zero regressions.

---

## Findings

### Positive Findings (Good Practices)

- **Honest Test Contracts**: The stepping tests no longer assert 50,000 or 100,000 cycles without halts when bare-metal ROM execution halts at cycle 22 on `MonitorForward`. The test suite is completely honest, transparent, and strictly aligned with `AGENTS.md §6`.
- **Clean Hardware Abstraction**: `HardwareManager` cleanly separates each subsystem (`scsi_wd33c93`, `framebuffer`, `uart_z8530`, `domino_8032`, `esdi_stub`, `ibus`) using interior mutability (`RefCell`) and provides unified reset and word read/write dispatch.
- **Precedence in Address Decoding**: Discrete peripheral registers are matched first before checking `MerlinFramebuffer::contains_pma(pma)`, preventing video memory from aliasing or shadowing hardware I/O ports.
- **Dual DMA Destination Coherence**: SCSI DMA properly differentiates between byte-addressed Framebuffer writes (stride `+ (i * 4)`) and word-addressed RAM storage (stride `+ (i)`).

### Minor Observations (Informational / Future Milestone)

- **MonitorForward Trap Resolution (Milestone 5 Scope)**:
  - Location: `crates/xl1200-emu/src/cpu.rs:244` / `crates/xl1200-emu/src/main.rs`
  - Observation: Cycle 22 halts on `call-indirect-non-callable-target` when calling `Address(0o0777400003)` (Word 3: `*BOOT-STACK-SIZE*`, tag `MonitorForward`).
  - Rationale: On physical hardware, this triggers a microcode trap into the sequencer trap vector table. Milestone 5 will implement the trap dispatcher and IFEP kernel loading from virtual disk. No remediation required for Milestone 4.

---

## Detailed Evaluation

### 1. Interface Contracts

- **Virtual Disk Format (`crates/ivory-disk`) ↔ Storage Subsystem (`crates/xl1200-emu`)**:
  - Block unit: 1 Ivory Page = 1,280 bytes = 320 32-bit words = 256 Ivory 40-bit words.
  - Sector 0 holds `DiskLabel` starting with ASCII `"LABL"` (`0x4C41424C`), verified in `test_m4_tier2_scsi_dma_block_transfer_to_guest_memory`.
  - Both `RawImageBlockDevice` and `FormattedFepVirtualDisk` implement `ScsiBlockDevice` with `read_sector(dpn)` returning `Option<[u8; 1280]>`.
  - SCSI CDB correctly processes `TEST UNIT READY`, `INQUIRY`, `READ(6)`, and `READ(10)`.
- **WD33C93 SCSI Controller ↔ CPU Bus**:
  - `0x00884001`: SASR (SCSI Address & Status Register). Reading returns ASR; writing selects internal register index (masked with `0x1F`).
  - `0x00880600`: SCMD (SCSI Command & Data Register). Reading register 0x18 or 0x17 clears ASR.INT and interrupt line.
  - `0x0088a0e8`: Merlin SCSI DMA Control Register. Writing byte count triggers DMA transfer to destination address.
  - `0x0088ff86`: Merlin Interrupt Acknowledge strobe. Writing clears `interrupt_asserted` and `interrupt_pending`.
  - `0x00880036`: Merlin Motherboard I-Bus CSR. R/W access for clock/parity control.
  - `0x0088c0e8`: Merlin ESDI CSR. Clean register stub returning `0x0000_0001` (idle/ready).
- **Physical Console & UART ↔ CPU Bus**:
  - `0x00880000`..=`0x008A7FFF`: Framebuffer PMA (1280x1024 1-bit video memory, 160 bytes/line stride). Writes mark scanline and 256-word page dirty flags.
  - `0x00880020`: SLB console port. Reading pops 16-bit packet; writing 0 flushes the queue.
  - `0x00880200`..=`0x00880203`: Z8530 UART control and data ports for Channels A and B.

### 2. CLI Arguments (`crates/xl1200-emu/src/main.rs`)

- `--machine` / `-m` (alias `--model`): Defaults to "xl1200". Supports "xl1200", "nxp1000", "macivory", "ux1200".
- `--disk` / `-d`: Loads virtual disk image, wraps in `RawImageBlockDevice`, and calls `hw.attach_disk()`.
- `--debug-switch`: "on" / "debug" -> `DebugSwitchPosition::Debug`, "off" -> `DebugSwitchPosition::Normal`. Sets `hw.domino.borrow_mut().console.debug_switch`.
- `--serial`: "stdio", "pty", "none". Configures `hw.uart.borrow_mut().channel_a.set_backend(...)`.
- Tested directly via CLI execution:
  - `cargo run --bin xl1200-emu -- --machine xl1200 -s 21 -t` successfully stepped 21 authentic ROM instructions.
  - `cargo run --bin xl1200-emu -- --help` output verified.

### 3. Hardware Interconnection (`crates/xl1200-emu/src/hw/` & `bus.rs`)

- `HardwareManager::is_hardware_address(pma)` correctly identifies all discrete registers and the framebuffer window.
- `SystemBus::normalize_pma` converts Zone 31 VMA (`0xF800_0000..=0xFFFF_FFFF`) to 27-bit PMA (`0x0000_0000..=0x07FF_FFFF`).
- `SystemBus::fetch_instruction_word` rejects instruction fetches from hardware register space, preventing execution from I/O ports.
- `SystemBus::read_word` and `write_word` check `HardwareManager` first before accessing RAM or Boot ROM.

### 4. Regression Avoidance

- Verified by running all test suites:
  - `cargo test --test m4_boot_integration_tests`: 11 passed, 0 failed.
  - `cargo test --test m4_challenger2_stress_tests`: 26 passed, 0 failed.
  - `cargo test --test m4_adversarial_challenger1_tests`: 17 passed, 0 failed.
  - `cargo test --test e2e_fep_tests`: 19 passed, 0 failed (MacIvory coprocessor regressions avoided).
  - `cargo test -p ivory-disk`: 54 passed, 0 failed (FEP disk formatting & verification regressions avoided).
  - `cargo test --workspace`: 430+ passed, 0 failed across all crates.

---

## Verified Claims

| Claim | Verification Method | Result |
|---|---|:---:|
| Fake banner string eradicated from repository | `grep_search` across entire workspace | **PASS** (0 occurrences) |
| UART test validates RR0 status and raw bytes | Inspected `test_m4_tier3_uart_z8530_initialization_and_character_emission` | **PASS** |
| Framebuffer DMA stride advances by 4 bytes per word | Inspected `hw/mod.rs:230` and ran `test_c2_scsi_dma_framebuffer_multiword_stride_and_dirty_tracking` | **PASS** |
| Synthetic branch loop removed from integration tests | Inspected `m4_boot_integration_tests.rs:576-640` and searched for `op::` | **PASS** (0 occurrences) |
| Debugger test executes authentic FEP 3.30 ROM | Ran `test_m4_tier4_debugger_continuous_execution_and_graceful_interrupt` | **PASS** |
| Stepping tests honestly reflect halt at cycle 22 | Inspected test names and ran `cargo run --bin xl1200-emu -- --machine xl1200 -s 22 -t` | **PASS** |
| Workspace compiles cleanly without errors | Ran `nix develop --command cargo build --workspace` | **PASS** |
| Zero regressions across full workspace test suite | Ran `nix develop --command cargo test --workspace` | **PASS** (430+ tests pass) |

---

## Coverage Gaps

- None within Milestone 4 scope. Continuous multi-block boot into IFEP kernel via disk read is the defined scope of Milestone 5. Risk level: Low.

---

## Unverified Items

- None. All modified files, test files, CLI arguments, and peripheral modules were directly examined and verified through compilation and test execution.

---

## Adversarial Stress-Test Summary

| Stress Scenario | Expected Behavior | Actual Behavior | Result |
|---|---|---|:---:|
| 1,280-byte SCSI DMA to Framebuffer | Non-overlapping 4-byte word stride; line 7 marked dirty; Word 0 uncorrupted | Word 0 = `0x11223344`, byte 1279 = `0xAB`, line 7 dirty | **PASS** |
| Concurrent high-throughput UART TX and Framebuffer write | No crosstalk or mutual interference | UART buffer holds byte; Framebuffer holds word | **PASS** |
| Concurrent external interruption during continuous execution | `StopReason::Interrupted`, CPU not halted, cycle count bounded | Interrupted cleanly without corrupting CPU state | **PASS** |
| Step cycle 22 on authentic Boot ROM | Clean halt with `call-indirect-non-callable-target` on `MonitorForward` | Halts cleanly with exact error; no panic, no hang | **PASS** |
| Standalone CLI batch execution (`-s 21 -t`) | Advances 21 genuine cycles and displays execution trace | Cycles 1..=21 executed and logged cleanly | **PASS** |

---

## Final Recommendation

The Milestone 4 remediation is technically sound, adheres to all architectural invariants, complies with `AGENTS.md §6` anti-cheating principles, and passes all validation gates. **APPROVE**.
