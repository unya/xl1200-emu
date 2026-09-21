# Master Attempt History, Campaign Chronicles & Dead-Ends Catalog

This document is the authoritative historical synthesis of all engineering investigations, multi-agent teamwork campaigns, architectural discoveries, and failed attempts in the Symbolics Ivory emulator project (`ivory`). It serves as the primary ground-truth memory for future LLM runs to prevent regression into abandoned approaches or repeating known dead ends.

---

## 1. Multi-Agent Teamwork Campaign Chronicles

Between September 3 and September 9, 2026, the emulator underwent extensive development driven by multi-agent swarm campaigns (Orchestrators 1 through 6, pairing workers with independent reviewers, adversarial challengers, and forensic auditors). The campaigns operated under the strict integrity rules of [`AGENTS.md § 6`](file:///home/pl/projects/ivory/AGENTS.md) (prohibiting synthetic guest code, fake string emitters, and mock test harnesses).

### Campaign Matrix Summary

| Milestone Campaign | Focus & Scope | Initial Failures & Adversarial Findings | Remediation & Final Ground Truth |
|---|---|---|---|
| **M1: CPU Pipeline & Reset** | Stepping past reset vector (`0o777400100`) into `IFEP-Kernel` | • Return continuation register corrupted on nested frames<br>• `ValueDisposition::Effect` pushed unwanted return values<br>• Evaluated `QUOTIENT` operands in wrong order<br>• Premature branch on `CallIndirect` `cdr=Jump` (Cycle 116) | • Aligned frame creation and unwinding in `src/subprimitives/frame.rs`<br>• Corrected argument evaluation order in `QUOTIENT` and binary comparisons<br>• Established `:start-call` semantics for fullword calls |
| **M2 & M2.5: Coprocessor & Console** | `embCommunicationArea` handshake, Cold Load rendering, and interactive keyboard loop | • `SUB` operand inversion<br>• ASCII Backspace (`0o010`) misclassified vs Rubout (`0o207`)<br>• CLI loop exit under `-s 1000` truncated output stream | • Bidirectional circular FIFO queues in `src/life_support/cold_load.rs`<br>• Corrected Rubout character mapping (`0o207`)<br>• Synchronized CLI exit with `LoopEntry` signal |
| **M3: Storage Subsystems & Hardware** | WD33C93 SCSI controller, FEP filesystem format, and Domino/Merlin I/O | • Disk label signature mismatches<br>• Non-contiguous file extent reading errors | • Reverse engineered FEP filesystem structures (`LABEL`, `FEPP`, `FEPF`, extent lists)<br>• Implemented WD33C93 SCSI state machine and Domino 8032 mailbox |
| **M4: Standalone XL1200 Motherboard** | Standalone hardware boot (Z8530 UART, 8032, Framebuffer DMA) | • Mode-conditional facade in `Setup1DArray` (integrity violation)<br>• Fake UART string injection in test harness (integrity violation)<br>• Framebuffer DMA stride calculation bug | • Strict rejection of mocks; authentic hardware registers in `src/hw/`<br>• Codified `AGENTS.md § 6` anti-cheating rules<br>• Corrected framebuffer DMA stride |
| **M5: Acceptance & 1GB Memory Ceiling** | Test suite scaling, CI stability, and host memory containment | • Flat 256MW RAM array caused test runner host OOM / `earlyoom` aborts | • Implemented on-demand chunked array (64 KW chunks, 8MW default)<br>• Enforced `./scripts/test_1gb.sh` (`prlimit --as=1GB`) wrapper |
| **UX1200 (Solstice): M1–M4** | Sun-UX coprocessor boot personality (`solstice-device.prom`) | • Hardcoded 17,120 PROM size clobbered 18,464-word Solstice PROM<br>• Missing `device_prom_reset_request_count`<br>• VME contention buffer test starvation race condition | • Dynamic PROM sizing via `bus.rom.word_count()`<br>• Implemented `device_prom_reset_request_count` in comm area<br>• Bidirectional terminal streaming passing 100% of diagnostic suites |
| **V6: Debugger, Early Halt & World Load** | Intercepting sequencer halts, resolving cycle 20 halt, and loading Genera worlds | • Sequencer halt at cycle 20 (`0o777553163`) on `DataType::Null`<br>• `disk.rs` calculated 1024 bytes/page instead of 1280 bytes<br>• `disk.rs` read from byte 0 instead of APM partition `0x87d4bb00` | • Added `--debugger-on-halt` facility and interactive REPL<br>• Identified double-offset bug in UX reset vector setup<br>• Mapped Apple Partition Map (APM) and `FEP0` filesystem |

---

## 2. Gate Status Logs & Verification Verdicts

Below are the aggregated gate logs from all milestone iterations, recording the exact independent verdicts of Workers, Reviewers, Challengers, and Auditors.

### 2.1 Milestone 1 (CPU & FEP Bootloader)
- **Iteration 1**:
  - `worker_m1`: DONE (59 tests pass)
  - `reviewer_m1_1`: APPROVE
  - `reviewer_m1_2`: REQUEST_CHANGES
  - `challenger_m1_1`: REJECT (nested call return loop & `ValueDisposition::Effect`)
  - `challenger_m1_2`: REJECT (continuation register corruption, ValueDisposition, entry args, Cycle 116 halt)
  - `auditor_m1_1`: CLEAN
  - **Verdict: FAIL**
- **Iteration 2 (Remediation)**:
  - `worker_m1_rem`: DONE (75 tests pass)
  - `reviewer_m1_r2_1`: REQUEST_CHANGES (QUOTIENT operand eval order: arg2=read_operand before arg1=pop_stack)
  - `reviewer_m1_r2_2`: APPROVE
  - `challenger_m1_r2_1`: APPROVE
  - `challenger_m1_r2_2`: APPROVE
  - `auditor_m1_r2_1`: CLEAN
  - **Verdict: FAIL**
- **Iteration 3 (Final)**:
  - `worker_m1_r3`: DONE (QUOTIENT operand order fixed, 201 tests pass)
  - **Verdict: PASS** (19 macroinstructions verified, 201 tests pass).

### 2.2 Milestone 2 & 2.5 (Coprocessor Signals & Cold Load Console)
- **Iteration 1 (M2.5)**:
  - `worker_m2_5`: DONE (22 e2e pass)
  - `reviewer_m2_5_1`: APPROVE
  - `reviewer_m2_5_2`: REQUEST_CHANGES (`SUB` operand inversion, ASCII Backspace `0o010` dead code)
  - `challenger_m2_5_1`: REJECT (`SUB` operand order, Backspace `0o010`, type-ahead rubout in EmitAndFinish)
  - `challenger_m2_5_2`: REJECT (Backspace `0o010` misclassification, odd trampoline hazard)
  - `auditor_m2_5_1`: CLEAN
  - **Verdict: FAIL**
- **Iteration 2 (Remediation)**:
  - `worker_m2_5_rem`: DONE (all 4 defects remediated)
  - `reviewer_m2_5_r2_2`: REQUEST_CHANGES (`main.rs:406` CLI exit condition truncates output under `-s 1000`)
  - **Verdict: FAIL**
- **Iteration 3 (Final)**:
  - `worker_m2_5_r3`: DONE (`main.rs:406` LoopEntry sync verified)
  - `reviewer_m2_5_r3_1`: APPROVE
  - `reviewer_m2_5_r3_2`: APPROVE
  - `challenger_m2_5_r3_1`: APPROVE
  - `challenger_m2_5_r3_2`: APPROVE
  - `auditor_m2_5_r3_1`: CLEAN
  - **Verdict: PASS** (Authentic IFEP bidirectional execution, rubout handling, CLI batch LoopEntry synchronization).

### 2.3 Milestone 4 (Standalone XL1200 Hardware & Anti-Cheating)
- **Iteration 1**:
  - `worker_m4_gen2`: DONE (11 M4 tests pass)
  - `reviewer_m4_1_gen2`: REQUEST_CHANGES (Integrity violation: facade in `Setup1DArray`, ASCII header execution, mock string injection)
  - `reviewer_m4_2_gen2`: REQUEST_CHANGES (Integrity violation: facade in `Setup1DArray`, out-of-bounds RAM slide)
  - `challenger_m4_1_gen2`: CONFIRMED (octal underflow, call frame pollution, RAM desync)
  - `auditor_m4_1_gen2`: **INTEGRITY VIOLATION**
  - **Verdict: FAIL**
- **Iteration 2**:
  - `worker_m4_rem1`: DONE
  - `reviewer_m4_1_r2`: REQUEST_CHANGES (Mock string at `m4_boot_integration_tests.rs:457`, Framebuffer DMA stride in `hw/mod.rs:230`)
  - `auditor_m4_1_r2`: **INTEGRITY VIOLATION** (Mock string at line 457, synthetic instructions at 549-566)
  - **Verdict: FAIL**
- **Iteration 3 (Final)**:
  - `worker_m4_rem2`: DONE (UART mock string removed, DMA stride fixed, synthetic tests eliminated)
  - `reviewer_m4_1_r3`: APPROVE
  - `reviewer_m4_2_r3`: APPROVE
  - `challenger_m4_1_r3`: CONFIRMED
  - `challenger_m4_2_r3`: CONFIRMED
  - `auditor_m4_1_r3`: CLEAN
  - **Verdict: PASS** (100% genuine hardware execution).

### 2.4 UX1200 Solstice Milestones (UX-M1 to UX-M4)
- **UX-M1 (PROM Loader & Alignment)**:
  - Iteration 1: FAIL (PC override test facade and cycle 0 crash on authentic reset vector).
  - Iteration 2: PASS (Dynamic 18,464-word PROM sizing, alignment to word 17,952 of `IFEP-Kernel`).
- **UX-M2 (VME Contention & Diagnostics)**:
  - Iteration 1: FAIL (Thread starvation race condition in `test_vme_contention_buffer_concurrent_handshake`).
  - Iteration 2: PASS (Remediated contention buffer synchronization, 20 diagnostic tests pass).
- **UX-M3 (Autoboot Stream Protocol)**:
  - Iteration 1: PASS (29 autoboot tests pass, circular queue burst and flow signal handling).
- **UX-M4 (Interactive Terminal Streaming & E2E Acceptance)**:
  - Iteration 1: PASS (28 streaming tests pass, full CLI subprocess verification, clean victory audit).

### 2.5 V6: Debugger on Halt Facility
- **Iteration 1**:
  - `worker_v6_m1`: DONE (`--debugger-on-halt` flag, diagnostic crash inspector, REPL integration)
  - `reviewer_v6_m1_1`: APPROVE
  - `reviewer_v6_m1_2`: APPROVE
  - `challenger_v6_m1_1`: APPROVE (14 tests pass)
  - `challenger_v6_m1_2`: APPROVE (21 tests pass)
  - `auditor_v6_m1_1`: CLEAN
  - **Verdict: PASS**

---

## 3. Comprehensive Catalog of Dead Ends & Anti-Patterns

This catalog documents specific architectural dead ends, flawed theories, and coding errors encountered during past runs. **Future LLMs must strictly avoid these pitfalls.**

### 3.1 Instruction Decoding & Sequencing Pitfalls

#### 1. The Inverted Callee Check in `CallIndirect`
- **Attempt**: Using `!is_non_callee_data` to classify target words in `CallIndirect`.
- **Why It Failed**: Words with tags like `HeaderForward` (which contain ASCII header data such as `"IFEP prom"` at `0o0777400000`) were mistakenly treated as callable function objects. The CPU jumped into raw ASCII character data, executing garbage instructions until wandering into unmapped address space.
- **Rule**: Callee validation must strictly check for explicit callable tags (`CompiledFunction`, `GenericFunction`, `LexicalClosure`, `Symbol`) or valid FEP diagnostic vectors (`0x00F8xxxx`).

#### 2. `CallIndirect` with `CdrCode::Jump` is NOT an Immediate Branch
- **Attempt**: Treating fullword calls (`0o50..=0o57`) with `CdrCode::Jump` as immediate jump instructions that bypass subsequent argument evaluation.
- **Why It Failed**: In Genera, fullword calls are `:start-call` instructions. They push frame headers (`PushContinuation`, `PushControl`) and stage the target in `reg::CONTINUATION`, but execution must advance sequentially (`PC.address + 1, Phase::Even`) so the caller can evaluate and push arguments before executing `FinishCall`. Treating `:start-call` as an immediate jump skips argument setup and corrupts stack frames.

#### 3. Binary Comparison & Arithmetic Operand Evaluation Order
- **Attempt**: Popping stack operands (`arg1 = pop_stack()`) before reading the instruction operand (`arg2 = read_operand()`).
- **Why It Failed**: In Ivory architecture, instruction operands can use SP-relative addressing (`SP[offset]`). Popping the stack *before* reading the operand shifts SP, corrupting the operand offset. Furthermore, non-commutative operations (`QUOTIENT`, `SUB`, `<`) produced inverted results.
- **Rule**: Always evaluate the instruction operand (`arg2`) first, then pop or read the stack operand (`arg1`), matching Alpha VLM ground truth.

#### 4. Octal Literal Zero Count (`0o3700000000` vs `0o37000000000`)
- **Attempt**: Writing `0o3700000000` (8 zeroes) for Zone 31 (`%WIRED-ZONE` / `%VMA-EQUALS-PMA`).
- **Why It Failed**: An 8-zero octal literal evaluates to `0x1F00_0000` (Zone 3.875) instead of `0xF800_0000` (Zone 31). This corrupted address translation across Zones 4–30.
- **Rule**: Zone 31 requires 9 zeroes: `0o37000000000` (`0xF800_0000`).

---

### 3.2 Hardware & Firmware Packaging Pitfalls

#### 5. `Device-PROM` is NOT a Bootloader
- **Discovery**: In `docs/reference/macivory/fep/Device-PROM` (`IFEP promE`), words `0o777400021`–`0o777400130` are the Flavors method table of class `PSCSI-TAPE`. Word `0o777400100` (the hardware reset vector) is simply method slot #43 of `PSCSI-TAPE`.
- **Significance**: `Device-PROM` contains I/O driver stubs, not an independent boot sequence. Boot execution must chain directly into the cold-boot entry points within `IFEP-Kernel`.

#### 6. Reset Vector Byte-Swapping Scope
- **Attempt**: Applying 16-bit physical bus byte-swapping (`0x622b` <-> `0x2b62`) to extracted coprocessor PROM files (`Device-PROM`, `solstice-device.prom`).
- **Why It Failed**: Byte-swapping `0x00f8d13b` produces `0x3bd1` (word 15,313 = `0o777435721`), trapping the CPU in an infinite 37-cycle loop in `Device-PROM` with unbounded stack leakage.
- **Rule**: Bus byte-swapping applies exclusively to physical EPROM dumps (`fep330/rom.dump`, 26,214 words). Extracted coprocessor images (`Device-PROM`, `IFEP-Kernel`, `solstice-device.prom`) are already in canonical 32-bit big-endian payload format.

#### 7. UX1200 Early Halt at Cycle 20 (Double-Offset Bug)
- **Symptom**: `xl1200-emu --ux1200` halted at cycle 20 with `Sequencer error: instruction fetch encountered uninitialized DataType::Null at PC 0o0777553163`.
- **Root Cause**: `solstice-device.prom` reset vector contains `0x00f88e40` (`target_idx = 0x8e40 = 36,416`). In `src/cpu.rs`, the code added the PROM size (`18,464`) *twice*: `Address::BOOT_ROM_START + 18,464 + 36,416 = 0o777553140`. This address maps to word 36,416 of `IFEP-Kernel`—a static descriptor table of tagged constants (`SmallRatio`, `DoubleFloat`, etc.). The CPU pushed 19 constants to TOS and halted at cycle 20 upon encountering uninitialized `DataType::Null`.
- **Fix**: The reset offset `0x8e40` (36,416) from `0o777400000` already includes the PROM space ($18,464 + 17,952 = 36,416$). Target address is simply `Address::BOOT_ROM_START + target_idx`.

---

### 3.3 Storage, Life-Support & Memory Pitfalls

#### 8. Ivory Disk Page Size is 1280 Bytes, NOT 1024
- **Attempt**: In `src/life_support/disk.rs`, disk block byte offsets were calculated as `page * 256 * 4 = page * 1024`.
- **Why It Failed**: Ivory words are 40 bits (5 bytes). One Ivory disk page is 256 words = $256 \times 5 = 1280$ bytes (or 320 32-bit words). Every disk read beyond page 0 was offset by a multiple of 256 bytes, completely corrupting directory and file reading.
- **Rule**: Always use `page * 1280` (or `page * 256 * 5`) for Ivory disk page calculations.

#### 9. MacIvory Disk Image Partition Geometry
- **Attempt**: Reading the FEP filesystem from byte 0 of `macivory/MacIvory_Virginal_9GB.img`.
- **Why It Failed**: Byte 0 contains the Apple Driver Descriptor Block (`'ER'`) and Apple Partition Map (APM). The `FEP0` volume (`untitled 2.hfs`) is an HFS partition where the FEP filesystem file `MacIvory FEP0` begins at byte offset **`0x87d4bb00`** (byte 2,278,865,664, block 1,780,364). The 27-entry FEP Directory (`FEPD`) is at DPN 65 (`0x87d60000`).
- **Rule**: Disk emulation on MacIvory images must mount the FEP partition at offset `0x87d4bb00`.

#### 10. Dual-Key Memory Storage & Cache Incoherency
- **Attempt**: Storing physical memory in a hash map indexed by both VMA and PMA keys.
- **Why It Failed**: Direct memory access (DMA) writes to PMA did not update or invalidate corresponding VMA entries, leading to silent cache incoherency.
- **Rule**: Physical RAM must be stored in a single unified physical address space (`PhysicalMemory`), with address translation routing through `resolve_target_address`.

#### 11. Flat 256MW RAM Array Causing Host OOM
- **Attempt**: Pre-allocating flat 256 MegaWord vectors ($256 \times 10^6 \times 8 \text{ bytes} \approx 2 \text{ GB}$) in memory.
- **Why It Failed**: Running tests in parallel triggered host kernel OOM killer / `earlyoom`.
- **Rule**: Use chunked arrays (`CHUNK_WORDS = 65,536`, up to 128 chunks = 8MW default) that allocate only touched pages on demand, capped under `./scripts/test_1gb.sh`.

---

## 4. Preserved Reverse-Engineering Assets Inventory

The high-value reference files discovered and produced during the teamwork campaigns have been permanently relocated to canonical project documentation paths:

### 4.1 Extracted Symbolics Manual Texts (`docs/reference/extracted/`)
- [`internals_genera8.txt`](file:///home/pl/projects/ivory/docs/reference/extracted/internals_genera8.txt) (565 KB): Complete Genera 8 Internals manual text (scheduler, processes, stack frames, error handling).
- [`internals_storage.txt`](file:///home/pl/projects/ivory/docs/reference/extracted/internals_storage.txt) (78 KB): Genera 7/8 Virtual Memory, PHT, Area Management, and Storage Hierarchy.
- [`site_operations.txt`](file:///home/pl/projects/ivory/docs/reference/extracted/site_operations.txt) (849 KB): Symbolics Site Operations manual (FEP commands, disk pack initialization, cold boots).
- [`xl_install_guide.txt`](file:///home/pl/projects/ivory/docs/reference/extracted/xl_install_guide.txt) (137 KB): Hardware installation and architecture guide for XL400 / XL1200.
- [`xl_users_guide.txt`](file:///home/pl/projects/ivory/docs/reference/extracted/xl_users_guide.txt) (21 KB): User guide for XL family hardware operation and console interface.
- [`ifep_sab_strings.txt`](file:///home/pl/projects/ivory/docs/reference/extracted/ifep_sab_strings.txt) (110 KB): Extracted string table from `IFEP-Kernel` and Standalone Bootloaders.

### 4.2 Architectural Specifications (`docs/reference/specs/`)
- [`fep_filesystem_spec.md`](file:///home/pl/projects/ivory/docs/reference/specs/fep_filesystem_spec.md): Complete on-disk binary format for `FEP0:`, volume labels (`"LABL"`), partitions (`"FEPP"`), and extents.
- [`ux1200_life_support_spec.md`](file:///home/pl/projects/ivory/docs/reference/specs/ux1200_life_support_spec.md): SunOS Solstice VME life-support protocol, channel tables, and register mapping.
- [`solstice_prom_loader_spec.md`](file:///home/pl/projects/ivory/docs/reference/specs/solstice_prom_loader_spec.md): Binary structure of `solstice-device.prom` (18,464 words) and entry vector resolution.
- [`macivory_world_load_apm_spec.md`](file:///home/pl/projects/ivory/docs/reference/specs/macivory_world_load_apm_spec.md): APM partition layout of `MacIvory_Virginal_9GB.img`, FEP directory at DPN 65, and world load paths.
- [`ux1200_cycle20_halt_analysis.md`](file:///home/pl/projects/ivory/docs/reference/specs/ux1200_cycle20_halt_analysis.md): Cycle-by-cycle forensic trace of the early halt at `0o777553163`.
- [`cycle116_halt_diagnosis.md`](file:///home/pl/projects/ivory/docs/reference/specs/cycle116_halt_diagnosis.md): Disassembly trace of Cycle 116 in `Device-PROM`.
- [`device_prom_method_table_and_kernel_reset.md`](file:///home/pl/projects/ivory/docs/reference/specs/device_prom_method_table_and_kernel_reset.md): Forensic proof that `Device-PROM` contains Flavors method tables.
- [`coprocessor_signals_spec.md`](file:///home/pl/projects/ivory/docs/reference/specs/coprocessor_signals_spec.md): Shared memory signaling protocol between host and coprocessor.
- [`pht_testbench_spec.md`](file:///home/pl/projects/ivory/docs/reference/specs/pht_testbench_spec.md): Page Hash Table (PHT) hardware hash function and collision chain algorithm.
- [`cold_load_architecture_report.md`](file:///home/pl/projects/ivory/docs/reference/specs/cold_load_architecture_report.md): Cold Load Console (Channel 6) text rendering grid architecture.
- [`cli_streaming_architecture_report.md`](file:///home/pl/projects/ivory/docs/reference/specs/cli_streaming_architecture_report.md): Unix terminal streaming and subprocess control specification.
- [`ifep_commands_spec.md`](file:///home/pl/projects/ivory/docs/reference/specs/ifep_commands_spec.md): Reference list of authentic FEP commands parsed from firmware binaries.

### 4.3 Reverse-Engineering Tools (`tools/lisp/`)
- [`decode_fep.lisp`](file:///home/pl/projects/ivory/tools/lisp/decode_fep.lisp): Common Lisp script to parse FEP filesystem directory headers.
- [`decode_disk_ops.lisp`](file:///home/pl/projects/ivory/tools/lisp/decode_disk_ops.lisp): Common Lisp script to disassemble disk request packets.
- [`inspect_entry.lisp`](file:///home/pl/projects/ivory/tools/lisp/inspect_entry.lisp): SBCL tool to inspect Ivory compiled function headers and trailers.

---

## 5. Open Technical Frontiers & Next Steps

When resuming execution towards booting Genera, future agents should focus on:
1. **UX1200 Reset Vector Harmonization**:
   - Verify that `cpu.rs` entry point calculation sets `pc` to `Address::BOOT_ROM_START + target_idx` without double-adding the PROM size.
   - Trace execution past cycle 117,570 where `call-indirect-non-callable-target` was observed at `Address(0o0000250770)`.
2. **`DiskChannel` 1280-Byte Alignment & Offset Integration**:
   - Update `crates/xl1200-emu/src/life_support/disk.rs` to use 1280 bytes per page (`page * 1280`).
   - Add partition offset support for MacIvory APM images (`0x87d4bb00`) so FEP disk commands locate `>I328-LOADERS.FLOD` and `>Genera-8-3-Y2K-fixed.ilod`.
   - Assert `DiskSignal` in `host_to_guest_signals` upon disk command completion and support multiple DAPs.
3. **FEP Autoboot Command Execution**:
   - Drive the interactive FEP prompt to execute `Hello.boot` (`Load World FEP0:>Genera-8-3-Y2K-fixed.ilod.1` followed by `Start`).
