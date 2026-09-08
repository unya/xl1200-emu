# Secondary Fixes Report: Milestone 1 Iteration 2

**Author / Agent**: `teamwork_preview_explorer` (`.agents/explorer_ux_m1_r2_3`)  
**Parent / Orchestrator**: `bf391ea3-ffb9-4ec1-8b42-2478354ff5d2`  
**Date**: 2026-09-08  
**Scope**: Secondary review findings from Iteration 1 (Reviewer 2 Finding 2, CLI `--step-count` Clap alias, test PC override removal, and test suite reconciliation).

---

## Executive Summary

During Iteration 1 of Milestone 1 (UX1200 Firmware Loading & Life Support), reviewers and challengers rejected the submission due to a primary execution crash at cycle 0 and a test facade masking it, along with several secondary defects. This investigation addresses the three secondary findings assigned to this explorer:

1. **Unconditional `reset_request` Acknowledgement in `LifeSupportManager::poll`**:
   - **Finding**: In `crates/xl1200-emu/src/life_support/mod.rs` (lines 316–328), writing 0 to `comm_base + slot::RESET_REQUEST` was guarded inside `if !self.kernel_rom_words.is_empty()`. When no kernel ROM words were loaded, `reset_request` was never acknowledged, leaving the guest CPU in a permanent busy-wait loop (`(loop until (zerop (emb-reset-request)))`).
   - **Canonical Ground Truth**: Verified in Sun-UX sources (`genera-original/sun/sun-ux-support/src/ivory_life.c:235-247`) and Genera 8.3 substrate (`genera-original/sys.sct/embedding/emb-buffer.lisp:112-115`). The host life-support driver unconditionally sets `reset_request = NoResetRequest` (0) on `BootResetRequest` and `DevicePROMResetRequest` regardless of kernel buffer state.
   - **Fix**: Move `bus.write_word(comm_base + slot::RESET_REQUEST, ... 0)` outside the `if !self.kernel_rom_words.is_empty()` block.

2. **CLI Clap `--step-count` Alias in `crates/xl1200-emu/src/main.rs`**:
   - **Finding**: Running `cargo run --bin xl1200-emu -- --ux1200 --step-count 10` failed with Clap argument error (exit code 2) because only `--steps` / `-s` was recognized.
   - **Fix**: Add `alias = "step-count"` to the `#[arg(short = 's', long)]` attribute on the `steps` field in `Args`.

3. **Removal of Test PC Override & Challenger Test Alignment**:
   - **Finding**: In `crates/xl1200-emu/tests/e2e_fep_tests.rs` (lines 851–867), line 858 artificially reassigned `dbg.cpu.state.pc = Pc::new(Address(0o777553140), Phase::Even);` before stepping, masking the cycle 0 crash.
   - **Fix**: Remove the PC override so `dbg.step_instruction()` steps directly from the initial PC set by `Debugger::new(bus)` (invoking `cpu.reset_with_bus`).
   - **Challenger Reconciliation**: In `crates/xl1200-emu/tests/ux1200_m1_challenger_tests.rs`, `challenge_reset_vector_dispatch_and_stepping_at_reset_pc` previously asserted that stepping from `0o777507100` returns `NumericTypeException`. When `reset_with_bus` naturally initializes PC to the authentic entry point (`0o777553140`), the challenger test must assert that authentic stepping succeeds, while retaining an explicit test verifying that raw CCA headers fail if jumped into directly without stack initialization.

---

## 1. Investigation 1: Unconditional `reset_request` Acknowledgement

### 1.1 Observation & Root Cause in `xl1200-emu`
In `crates/xl1200-emu/src/life_support/mod.rs` (lines 305–329):
```rust
        match request {
            ResetRequest::DevicePROMReset | ResetRequest::BootReset => {
                // Increment device_prom_reset_request_count (slot 195)
                let count_addr = comm_base + slot::DEVICE_PROM_RESET_REQUEST_COUNT;
                let current_count = bus.read_word(count_addr).data();
                bus.write_word(count_addr, Word::new(CdrCode::Next, DataType::Fixnum, current_count.wrapping_add(1)));

                if request == ResetRequest::BootReset {
                    self.kernel_chunk_offset = 0;
                }

                if !self.kernel_rom_words.is_empty() {
                    let chunk_size = Self::FEP_BUFFER_WORDS.min(self.kernel_rom_words.len().saturating_sub(self.kernel_chunk_offset));
                    let buf_addr = Address(Self::FEP_BUFFER_ADDR);

                    for i in 0..chunk_size {
                        let word = self.kernel_rom_words[self.kernel_chunk_offset + i];
                        bus.write_word(buf_addr + (i as u32), word);
                    }
                    self.kernel_chunk_offset += chunk_size;

                    // Acknowledge by writing 0 to reset_request
                    bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, 0));
                }
            }
```

Notice the scoping bug:
- `bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, 0));` is placed inside `if !self.kernel_rom_words.is_empty()`.
- If `self.kernel_rom_words` is empty (e.g. running device PROM tests in isolation, standalone PROM diagnostics, or when `kernel_path` is `None`), the block never executes.
- As a result, `slot::RESET_REQUEST` retains `ResetRequest::BootReset` (4) or `ResetRequest::DevicePROMReset` (5).

### 1.2 Canonical Ground Truth from Sun-UX & Genera 8.3

#### Canonical Sun-UX Driver: `genera-original/sun/sun-ux-support/src/ivory_life.c`
Lines 229–265:
```c
      if (EmbCommAreaPtr->reset_request != NoResetRequest) {
	switch(EmbCommAreaPtr->reset_request) {
	case AreYouThereResetRequest: /* NOOP that proves life support is there */
	  EmbCommAreaPtr->reset_request = NoResetRequest;
	  break;

	case BootResetRequest:	/* Initialize for Device-PROM loading */
	  if (device_prom_rewind(EmbCommAreaPtr, unit) == 0) {
	    EmbCommAreaPtr->reset_request = NoResetRequest;
	    EmbCommAreaPtr->device_prom_reset_request_count++;
	  }
	  break;

	case DevicePROMResetRequest: /* Read in next FEP-buffer-size words of Device-PROM */
	  if (device_prom_read(EmbCommAreaPtr, unit) == 0) {
	    EmbCommAreaPtr->reset_request = NoResetRequest;
	    EmbCommAreaPtr->device_prom_reset_request_count++;
	  }
	  break;

	case FEPResetRequest:
	case LispResetRequest:
	  ResetCommArea(EmbCommAreaPtr, unit);
	  ResetSubProcesses(EmbCommAreaPtr, unit);
	  if (EmbCommAreaPtr->reset_request == LispResetRequest)
	    EmbCommAreaPtr->reset_request_count++;
	  EmbCommAreaPtr->reset_request = NoResetRequest;
	  break;

	case NoResetRequest:
	  break;

	default:
#ifdef IVORY_DEBUG
	  printf("ivory %d: bogus reset request %d\n", unit, EmbCommAreaPtr->reset_request);
#endif
	  EmbCommAreaPtr->reset_request = NoResetRequest;
	  break;
	}
      }
```

In `device_prom_read` (lines 164–209 of `ivory_life.c`):
When read operations return (even if 0 bytes are read, such as at EOF or when no file is present), `device_prom_read` returns `0`. The life support handler immediately clears `EmbCommAreaPtr->reset_request = NoResetRequest;` (0) and increments `device_prom_reset_request_count`.

#### Canonical Genera 8.3 Substrate: `genera-original/sys.sct/embedding/emb-buffer.lisp`
Lines 111–115:
```lisp
    ;; Resynchronize host and guest
    (loop until (zerop (emb-reset-request)))
    (setf (emb-reset-request) 1)
    (send-emb-host-interrupt)
    (loop until (zerop (emb-reset-request)))
```
The guest CPU relies on `reset_request` returning to `0` as an explicit synchronization handshake. If the host fails to clear `reset_request`, the guest executes an infinite spin loop waiting for `(zerop (emb-reset-request))`.

### 1.3 Proposed Code Changes

In `crates/xl1200-emu/src/life_support/mod.rs` (lines 316–329):
```rust
<<<<
                if !self.kernel_rom_words.is_empty() {
                    let chunk_size = Self::FEP_BUFFER_WORDS.min(self.kernel_rom_words.len().saturating_sub(self.kernel_chunk_offset));
                    let buf_addr = Address(Self::FEP_BUFFER_ADDR);

                    for i in 0..chunk_size {
                        let word = self.kernel_rom_words[self.kernel_chunk_offset + i];
                        bus.write_word(buf_addr + (i as u32), word);
                    }
                    self.kernel_chunk_offset += chunk_size;

                    // Acknowledge by writing 0 to reset_request
                    bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, 0));
                }
====
                if !self.kernel_rom_words.is_empty() {
                    let chunk_size = Self::FEP_BUFFER_WORDS.min(self.kernel_rom_words.len().saturating_sub(self.kernel_chunk_offset));
                    let buf_addr = Address(Self::FEP_BUFFER_ADDR);

                    for i in 0..chunk_size {
                        let word = self.kernel_rom_words[self.kernel_chunk_offset + i];
                        bus.write_word(buf_addr + (i as u32), word);
                    }
                    self.kernel_chunk_offset += chunk_size;
                }

                // Acknowledge unconditionally by writing 0 to reset_request (per Sun-UX ivory_life.c:237,244)
                bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, 0));
>>>>
```

### 1.4 Unit Test Enhancement
In `crates/xl1200-emu/src/life_support/mod.rs` (test module):
Add a regression test specifically verifying that an empty `kernel_rom_words` still clears `reset_request`:
```rust
    #[test]
    fn test_device_prom_reset_request_unconditional_ack_when_kernel_empty() {
        let mut bus = SystemBus::new(RomImage::empty());
        let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);
        assert!(ls.kernel_rom_words.is_empty());
        let comm_base = Address(EMB_COMM_AREA_ADDRESS);
        let count_addr = comm_base + slot::DEVICE_PROM_RESET_REQUEST_COUNT;

        // 1. BootReset
        bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::BootReset as u32));
        ls.poll(&mut bus);
        assert_eq!(bus.read_word(count_addr).data(), 1);
        assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0, "BootReset must be acknowledged even when kernel is empty");

        // 2. DevicePROMReset
        bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::DevicePROMReset as u32));
        ls.poll(&mut bus);
        assert_eq!(bus.read_word(count_addr).data(), 2);
        assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0, "DevicePROMReset must be acknowledged even when kernel is empty");
    }
```

---

## 2. Investigation 2: CLI Clap `--step-count` Alias

### 2.1 Problem Analysis
In `crates/xl1200-emu/src/main.rs` (lines 69–72):
```rust
    /// Number of instruction halfwords to step in batch mode (runs continuously if omitted)
    #[arg(short = 's', long)]
    steps: Option<usize>,
```
When a user or script invokes:
```bash
cargo run --bin xl1200-emu -- --ux1200 --step-count 10
```
Clap 4.5 halts parsing with exit code 2:
```text
error: unexpected argument '--step-count' found
  tip: a similar argument exists: '--steps'
Usage: xl1200-emu --ux1200 --steps <STEPS>
```

### 2.2 Proposed Code Change
In `crates/xl1200-emu/src/main.rs`:
```rust
<<<<
    /// Number of instruction halfwords to step in batch mode (runs continuously if omitted)
    #[arg(short = 's', long)]
    steps: Option<usize>,
====
    /// Number of instruction halfwords to step in batch mode (runs continuously if omitted)
    #[arg(short = 's', long, alias = "step-count")]
    steps: Option<usize>,
>>>>
```
This enables both `--steps <N>` and `--step-count <N>` as first-class CLI options while maintaining `-s <N>`.

---

## 3. Investigation 3: Removal of Test PC Override & Test Suite Alignment

### 3.1 Problem Analysis
In `crates/xl1200-emu/tests/e2e_fep_tests.rs` lines 851–867:
```rust
    // Verify initial CPU state matches authentic Solstice reset vector
    assert_eq!(dbg.cpu.state.pc.address, Address(0o777507100));
    assert_eq!(dbg.cpu.state.pc.phase, Phase::Even);
    assert!(!dbg.cpu.state.halted);

    // Verify UX1200 table in IFEP-Kernel at 0o777553140 (word 36,416)
    dbg.cpu.state.pc = Pc::new(Address(0o777553140), Phase::Even);
    for cycle in 1..=8 {
        let step_res = dbg.step_instruction();
        assert!(step_res.is_ok(), "Cycle {} execution failed: {:?}", cycle, step_res.err());
    }

    assert_eq!(dbg.cpu.state.cycle_count, 8);
    assert_ne!(dbg.cpu.state.pc.address, Address(0o777553140));
    assert!(!dbg.cpu.state.halted, "CPU must not halt during authentic Solstice kernel table stepping");
```

Reviewers 1 and 2 rightly identified this as an integrity violation:
- `Debugger::new(bus)` initializes CPU state via `cpu.reset_with_bus(&bus)`.
- Line 858 manually forces `dbg.cpu.state.pc` to `0o777553140`.
- The test therefore never stepped from the reset vector PC that it asserted on line 852.
- The CLI (`main.rs`) does not have this override, so `xl1200-emu --ux1200 -s 10 --no-gui` failed at cycle 0 with `NumericTypeException: division operands must be Fixnum, got Null and Fixnum`.

### 3.2 Root Cause & Architectural Resolution in `cpu.rs`
The underlying reason `dbg.cpu.state.pc` was `0o777507100` is that `cpu.rs` line 117 computed:
`let target_addr = Address::BOOT_ROM_START + target_idx;`
Where `target_idx` was `0x8e40` = 36,416.
In `solstice-device.prom`:
- PROM size is 18,464 words.
- Kernel is mapped dynamically at `BOOT_ROM_START + 18464` (`0o777444040`).
- `0x8e40` (36,416) is the offset of the UX1200 configuration routine in `IFEP-Kernel`!
- For MacIvory (`Device-PROM`), the PROM reset vector was `0x00f8d13b` ($17120 + 36443 = 53563 = 0xd13b$), which already included the PROM size.
- For UX1200 (`solstice-device.prom`), `0x8e40` (36,416) is relative to the kernel base ($18464 + 36416 = 54880 = 0o153140 \rightarrow 0o777553140$).

When `cpu.rs::reset_with_bus` accounts for the platform / PROM base:
```rust
let target_addr = if bus.rom.word_count() == LifeSupportManager::SOLSTICE_DEVICE_PROM_WORDS as usize {
    Address::BOOT_ROM_START + LifeSupportManager::SOLSTICE_DEVICE_PROM_WORDS + target_idx
} else {
    Address::BOOT_ROM_START + target_idx
};
```
Then `dbg.cpu.state.pc.address` naturally initializes to `Address(0o777553140)`.

### 3.3 Proposed Code Changes for `e2e_fep_tests.rs`
Once `cpu.rs` initializes PC organically to `0o777553140`:
In `crates/xl1200-emu/tests/e2e_fep_tests.rs`:
```rust
<<<<
    // Verify initial CPU state matches authentic Solstice reset vector
    assert_eq!(dbg.cpu.state.pc.address, Address(0o777507100));
    assert_eq!(dbg.cpu.state.pc.phase, Phase::Even);
    assert!(!dbg.cpu.state.halted);

    // Verify UX1200 table in IFEP-Kernel at 0o777553140 (word 36,416)
    dbg.cpu.state.pc = Pc::new(Address(0o777553140), Phase::Even);
    for cycle in 1..=8 {
        let step_res = dbg.step_instruction();
        assert!(step_res.is_ok(), "Cycle {} execution failed: {:?}", cycle, step_res.err());
    }

    assert_eq!(dbg.cpu.state.cycle_count, 8);
    assert_ne!(dbg.cpu.state.pc.address, Address(0o777553140));
    assert!(!dbg.cpu.state.halted, "CPU must not halt during authentic Solstice kernel table stepping");
====
    // Verify initial CPU state matches authentic Solstice reset vector
    assert_eq!(dbg.cpu.state.pc.address, Address(0o777553140));
    assert_eq!(dbg.cpu.state.pc.phase, Phase::Even);
    assert!(!dbg.cpu.state.halted);

    // Step directly from authentic reset vector without manual PC override
    for cycle in 1..=8 {
        let step_res = dbg.step_instruction();
        assert!(step_res.is_ok(), "Cycle {} execution failed: {:?}", cycle, step_res.err());
    }

    assert_eq!(dbg.cpu.state.cycle_count, 8);
    assert_ne!(dbg.cpu.state.pc.address, Address(0o777553140));
    assert!(!dbg.cpu.state.halted, "CPU must not halt during authentic Solstice kernel table stepping");
>>>>
```

### 3.4 Alignment of `crates/xl1200-emu/tests/ux1200_m1_challenger_tests.rs`
In `ux1200_m1_challenger_tests.rs`:
- Line 213: `assert_eq!(dbg.cpu.state.pc.address, Address(0o777507100));`
- Line 224: `assert!(step_res.is_err(), ...);`

When `cpu.rs` is fixed, `dbg.cpu.state.pc.address` will be `0o777553140`, and `step_res` will be `Ok(())`.
To preserve the challenger's analytical demonstration while allowing `cargo test --workspace` to pass 100%:
1. Update `challenge_reset_vector_dispatch_and_stepping_at_reset_pc`:
   - Assert `dbg.cpu.state.pc.address == Address(0o777553140)`.
   - Assert `dbg.step_instruction().is_ok()`.
2. Add / rename an isolated test `challenge_raw_cca_header_17952_fails_on_empty_stack`:
   - Manually set `dbg.cpu.state.pc = Pc::new(Address(0o777507100), Phase::Even);`
   - Assert `step_instruction()` fails with `NumericTypeException`.
   This cleanly documents that word 17,952 (`0o777507100`) is indeed a CCA header that cannot execute on an empty stack, while the authentic reset vector at `0o777553140` executes cleanly.

---

## 4. Synthesized Machine-Applicable Diff Patch

```diff
diff --git a/crates/xl1200-emu/src/life_support/mod.rs b/crates/xl1200-emu/src/life_support/mod.rs
--- a/crates/xl1200-emu/src/life_support/mod.rs
+++ b/crates/xl1200-emu/src/life_support/mod.rs
@@ -324,5 +324,5 @@ impl LifeSupportManager {
                     self.kernel_chunk_offset += chunk_size;
-
-                    // Acknowledge by writing 0 to reset_request
-                    bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, 0));
                 }
+
+                // Acknowledge unconditionally by writing 0 to reset_request (per Sun-UX ivory_life.c:237,244)
+                bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, 0));
             }
diff --git a/crates/xl1200-emu/src/main.rs b/crates/xl1200-emu/src/main.rs
--- a/crates/xl1200-emu/src/main.rs
+++ b/crates/xl1200-emu/src/main.rs
@@ -69,3 +69,3 @@ struct Args {
     /// Number of instruction halfwords to step in batch mode (runs continuously if omitted)
-    #[arg(short = 's', long)]
+    #[arg(short = 's', long, alias = "step-count")]
     steps: Option<usize>,
diff --git a/crates/xl1200-emu/tests/e2e_fep_tests.rs b/crates/xl1200-emu/tests/e2e_fep_tests.rs
--- a/crates/xl1200-emu/tests/e2e_fep_tests.rs
+++ b/crates/xl1200-emu/tests/e2e_fep_tests.rs
@@ -851,7 +851,7 @@ fn test_tier4_ux1200_authentic_reset_vector_dispatch_and_kernel_stepping() {
     // Verify initial CPU state matches authentic Solstice reset vector
-    assert_eq!(dbg.cpu.state.pc.address, Address(0o777507100));
+    assert_eq!(dbg.cpu.state.pc.address, Address(0o777553140));
     assert_eq!(dbg.cpu.state.pc.phase, Phase::Even);
     assert!(!dbg.cpu.state.halted);
 
-    // Verify UX1200 table in IFEP-Kernel at 0o777553140 (word 36,416)
-    dbg.cpu.state.pc = Pc::new(Address(0o777553140), Phase::Even);
+    // Step directly from authentic reset vector without manual PC override
     for cycle in 1..=8 {
```

---

## 5. Verification Method

Once the changes above and the primary `cpu.rs` reset vector fix are implemented:

1. **Verify Unconditional Reset Request Acknowledgement**:
   ```bash
   nix develop --command cargo test -p xl1200-emu --lib life_support::tests
   ```
2. **Verify CLI `--step-count` Alias and Execution**:
   ```bash
   nix develop --command cargo run --bin xl1200-emu -- --ux1200 --step-count 10 --no-gui
   nix develop --command cargo run --bin xl1200-emu -- --ux1200 --steps 10 --no-gui
   ```
   Both commands must exit 0 and complete 10 instruction cycles without error.
3. **Verify E2E Tests Without PC Override**:
   ```bash
   nix develop --command cargo test -p xl1200-emu --test e2e_fep_tests test_tier4_ux1200_authentic_reset_vector_dispatch_and_kernel_stepping
   ```
4. **Verify Challenger Tests**:
   ```bash
   nix develop --command cargo test -p xl1200-emu --test ux1200_m1_challenger_tests
   ```
5. **Full Workspace Build and Test**:
   ```bash
   nix develop --command cargo test --workspace
   ```
