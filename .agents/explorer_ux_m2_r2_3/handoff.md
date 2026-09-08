# Handoff Report: Explorer UX M2 R2 3 (VME Slave Trigger Area & Signal Synchronization Fidelity)

**Type**: Hard Handoff (Task Complete)  
**Agent**: `teamwork_preview_explorer` (`.agents/explorer_ux_m2_r2_3`)  
**Parent**: `bf391ea3-ffb9-4ec1-8b42-2478354ff5d2`  
**Reference Report**: `.agents/explorer_ux_m2_r2_3/remediation_trigger_report.md`

---

## 1. Observation

1. **Dead Write in `test_vme_slave_trigger_area_and_cpu_wait_unblocking`**:
   - In `crates/xl1200-emu/tests/ux1200_diagnostic_tests.rs:992-995`:
     ```rust
     // Simulate write to slave trigger area (life.h: offset 0x000FFF00)
     let trigger_addr = Address(0o001011000 + (vme::MERLIN_II_VME_SLAVE_TRIGGER_WORDS as u32));
     bus.write_word(trigger_addr, Word::new(CdrCode::Next, DataType::Fixnum, 0));
     ```
   - `0o001011000` is octal physical address of `embCommunicationArea`.
   - `vme::MERLIN_II_VME_SLAVE_TRIGGER_WORDS` is `64`, which is the *size* of the trigger area in words (`64 * sizeof(long) = 256 bytes`).
   - `0o001011000 + 64` evaluates to `0o001011100` (slot 64 of the communication area, `PAD2[4]`). This is an ordinary word inside RAM, completely decoupled from the VME slave trigger offset.

2. **Absence of Memory-Mapped Trigger Intercept in `SystemBus`**:
   - In `crates/xl1200-emu/src/bus.rs:522-543`, `bus.write_word(addr, word)` delegates writes to motherboard hardware registers (`self.hw`), boot ROM protection check, or directly to `self.memory.write_word(pma, word)`.
   - There is no address trap, interrupt dispatch, or MMIO handler attached to `trigger_addr` or any VME slave trigger offset.

3. **CPU Wait-State Unblocking Logic in `cpu.rs`**:
   - In `crates/xl1200-emu/src/cpu.rs:1877-1885` (`%coprocessor-read 0o1211`):
     ```rust
     let comm_base = Address(crate::life_support::comm_area::EMB_COMM_AREA_ADDRESS);
     let sigs = bus.read_word(comm_base + crate::life_support::comm_area::slot::HOST_TO_GUEST_SIGNALS).data();
     if sigs != 0 {
         self.waiting_for_event = false;
         self.interrupt_pending = true;
     }
     Word::new(CdrCode::Next, DataType::Symbol, 0o001011005) // Symbol T
     ```
   - In `crates/xl1200-emu/src/cpu.rs:1913-1922` (`%coprocessor-write 0o1211`), `cpu.rs:186-196` (`check_wait_unblock`), and `cpu.rs:341-351` (`step`):
     All wait-state checking and unblocking logic strictly inspects `slot::HOST_TO_GUEST_SIGNALS`.

4. **Empirical Decoupling Confirmed by Challenger 2**:
   - In `crates/xl1200-emu/tests/ux1200_m2_challenger_tests.rs:279-330` (`challenge_empirical_slave_trigger_write_does_not_unblock_alone`):
     - Writing to `0o001011000 + 64` with `HOST_TO_GUEST_SIGNALS == 0` leaves `waiting_for_event = true` and `interrupt_pending = false`.
     - Writing to canonical trigger offset `0o001011000 + 65,472` with `HOST_TO_GUEST_SIGNALS == 0` also leaves `waiting_for_event = true` and `interrupt_pending = false`.
     - Writing `NetworkSignal` to `HOST_TO_GUEST_SIGNALS` unblocks the CPU immediately.

5. **Sun-UX & Genera Specifications for Slave Trigger**:
   - `genera-original/sun/sun-ux-support/src/life.h:77-81`:
     `MERLIN_II_VME_SLAVE_BUFFER_SIZE` = $256\text{ KWords} \times 4 = 1,048,576\text{ bytes}$ (`0x100000`).
     `MERLIN_II_VME_SLAVE_TRIGGER_SIZE` = $64 \times 4 = 256\text{ bytes}$ (`0x100`).
     `MERLIN_II_VME_SLAVE_TRIGGER_OFFSET` = $1,048,576 - 256 = 1,048,320\text{ bytes}$ (`0x000FFF00`).
   - `genera-original/sun/sun-ux-support/src/config.c:119`:
     `conf->kern.slave_trigger_offset = (EmbPtr) communication_area_nbytes >> 2;` ($261,888 \gg 2 = 65,472$ words).
   - `genera-original/sun/sun-ux-support/src/ivory_signal.c:201-224`:
     ```c
     void EmbSendSignal (EmbCommAreaPtr, num) {
       ...
       ep->host_to_guest_signals |= 1<<num;
       *ep->slave_trigger = 0;
     }
     ```
   - `genera-original/sys.sct/i-sys/interrupts.lisp:544-547` & `vme-defs.lisp:325-332`:
     On Merlin-II, the physical trigger write asserts a VIC068 hardware interrupt vector (`#x5F`). The Ivory CPU clears this latch via an I/O register at `#x88000000` (`merlin-ii-vme-slave-buffer-trigger-register`), then executes `(poll-emb-signals)` which reads `host_to_guest_signals`.

6. **Cosmetic Typo in `comm_area.rs:49`**:
   ```rust
   pub const MERLIN_II_VME_SLAVE_TRIGGER_OFFSET: usize = MERLIN_II_VME_SLAVE_BUFFER_BYTES - MERLIN_II_VME_SLAVE_TRIGGER_BYTES; // 0xFFFC0 = 1,048,320 bytes
   ```
   $1,048,320$ is `0x000FFF00`, not `0xFFFC0`. The evaluated constant is correct; only the inline comment is mistaken.

---

## 2. Logic Chain

1. **Reviewer 1 Finding 3 is Validated**:
   - Observation 1 and Observation 2 prove that line 994 writes to ordinary RAM at slot 64 (`0o001011100`) and has no effect on any emulator hardware state.
   - Observation 3 proves that CPU wait unblocking in `%coprocessor-read 0o1211` is solely triggered by line 988 setting `HOST_TO_GUEST_SIGNALS = NetworkSignal`.
   - Observation 4 proves empirically that writing to `trigger_addr` alone does not alter CPU state.

2. **Architectural Rationale: No Synthetic MMIO Intercept Needed**:
   - In physical hardware (Observation 5), the Sun host must pulse `*slave_trigger` because VMEbus RAM writes do not automatically interrupt another board's CPU. The board hardware interrupts Ivory, which then inspects `host_to_guest_signals`.
   - In the emulator, life support and the CPU run within coordinated host tasks sharing emulator memory.
   - `ORIGINAL_REQUEST.md` R2 (lines 106-110 & 180-184) explicitly defines the coprocessor handshake contract:
     *"Implement guest interrupt line triggering or unblocking from wait loops when `host_to_guest_signals` are asserted."*
   - Adding a fake address intercept on `0o001011000 + 64` or `0o001011000 + 65,472` would violate anti-cheating principles by introducing synthetic mock behavior for an address that the guest CPU never accesses (the guest CPU clears the latch at `#x88000000`, not the slave buffer).

3. **Remediation Strategy**:
   - Remove the dead write `bus.write_word(trigger_addr, ...)` from `ux1200_diagnostic_tests.rs`.
   - Rename the test to `test_coprocessor_signal_unblocking_and_wait_for_event`.
   - Document the physical Sun-UX vs emulator architecture in comments, referencing `life.h`, `ivory_signal.c`, and `ORIGINAL_REQUEST.md` R2.
   - Expand assertions to verify both `%coprocessor-read 0o1211` unblocking, idle `step()` cycle advancement without premature unblock, and `check_wait_unblock(&bus)`.
   - Fix the cosmetic typo in `comm_area.rs:49`.

---

## 3. Caveats

- **No Caveats**: All observations are backed by direct quotes, line numbers from the canonical codebase, and empirical verification tests.
- **Read-Only Scope**: In accordance with the explorer archetype rules, no changes have been committed to Rust source files. Concrete, drop-in replacement snippets are documented in `.agents/explorer_ux_m2_r2_3/remediation_trigger_report.md`.

---

## 4. Conclusion

1. Reviewer 1 Finding 3 is fully confirmed: writing to `0o001011000 + 64` in `test_vme_slave_trigger_area_and_cpu_wait_unblocking` is dead code.
2. The VME slave trigger geometry is already fully verified in `test_comm_area_vme_geometry_constants_against_spec`.
3. CPU wait unblocking is authentically driven by `slot::HOST_TO_GUEST_SIGNALS` in accordance with `ORIGINAL_REQUEST.md` R2.
4. The test should be cleaned up by removing the dead write, renaming it to reflect coprocessor signal synchronization, and expanding assertions to verify wait-state transitions and idle cycle execution.

---

## 5. Verification Method

1. Inspect the detailed report:
   ```bash
   cat /home/pl/projects/ivory/.agents/explorer_ux_m2_r2_3/remediation_trigger_report.md
   ```
2. Execute existing test suites confirming test behavior:
   ```bash
   nix develop --command cargo test --test ux1200_diagnostic_tests
   nix develop --command cargo test --test ux1200_m2_challenger_tests
   ```
3. Invalidate if:
   - Writing to `0o001011000 + 64` with `HOST_TO_GUEST_SIGNALS == 0` can be shown to alter any CPU register or flag (disproved by `challenge_empirical_slave_trigger_write_does_not_unblock_alone`).
   - `ORIGINAL_REQUEST.md` R2 requires bus-level VME slave trigger address traps rather than `HOST_TO_GUEST_SIGNALS` synchronization.
