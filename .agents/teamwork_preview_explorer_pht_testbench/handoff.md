# Handoff Report: R2 Zone 2 to Physical RAM PHT Translation Testbench

**Author/Profile**: `teamwork_preview_explorer_pht_testbench`  
**Handoff Type**: Hard (Investigation Complete)  
**Date**: 2026-09-06T10:17:00Z  

---

## 1. Observation

1. **PHT Engine Implementation**:
   - In `crates/xl1200-emu/src/pht.rs`:
     - Lines 21–41: `PhtEntry` defines VPN (24 bits), `fault_request`, `end_collision_chain`, `ephemeral_ref`, `age`, PPN (24 bits), and access control flags (`write_protect`, `transport_trap`, `modified`, `wired`).
     - Lines 118–148: `pht_hashbox(vma: u32) -> u32` computes a 26-bit hashbox value by XORing bit pairs from `<31:20>` and `<19:8>`. Bits `<2:0>` are zero.
     - Lines 153–155: `pht_next(state: u32) -> u32` implements linear congruential stepping `state.wrapping_mul(17).wrapping_add(1)`.
     - Lines 158–166: `PageHashTable` defines `base: Address`, `mask: u32`, `num_buckets: usize`.
     - Lines 192–232: `PageHashTable::lookup` iterates over buckets, reading 4 entries (8 words). Line 220: `if entry_idx == 3 && entry.end_collision_chain { return Err(PhtError::PageNotResident); }`.
2. **Wired Registers `0o1007` and `0o1010`**:
   - In `crates/xl1200-emu/src/registers.rs`:
     - Line 84: `pub const PHT_BASE: u32 = 0o1007;`
     - Line 85: `pub const PHT_MASK: u32 = 0o1010;`
     - Lines 145–146: `InternalRegisters` holds `pub pht_base: Word` and `pub pht_mask: Word`.
     - Lines 183–184: Default `pht_base` is `loc_word(0o000200000)` and `pht_mask` is `fix_word((1023) << 3)`.
     - Lines 224–225 & 266–267: Handled in `read()` and `write()`.
3. **Current Virtual Address Handling & Bus State**:
   - In `crates/xl1200-emu/src/bus.rs`:
     - Line 241: `pub pht: Option<PageHashTable>` is defined.
     - Lines 256 & 268: `pht: None` is set on construction; `grep_search` across `crates/xl1200-emu` confirms `bus.pht` is never modified or populated anywhere in the codebase.
     - Lines 418–450: `bus.read_word(addr)` calls `self.normalize_pma(addr)` which only normalizes Zone 31 (`raw >= Address::ZONE31_VMA_BASE -> raw & 0x07FF_FFFF`) and high registers (`0x8400_0000`, `0x0400_0000`). Zone 2 addresses pass through unchanged and index `memory.read_word(pma & 0x0FFF_FFFF)`.
     - Lines 483–520: `bus.translate_vma`, `read_virtual_word`, and `write_virtual_word` are defined, but are never called by `cpu.rs`.
4. **Current CPU Memory Instruction Execution**:
   - In `crates/xl1200-emu/src/cpu.rs`:
     - Lines 621–628: `op::WRITE_INTERNAL_REGISTER` writes to `self.registers` and calls `sync_state_from_registers()`. It does not update `bus.pht`.
     - Lines 1191–1201: `op::MEMORY_READ | op::MEMORY_READ_HEADER` calls `bus.read_word(Address(ptr.data()))`. `op::MEMORY_WRITE` calls `bus.write_word(Address(ptr.data()), val)`. Neither calls `bus.read_virtual_word` or `bus.write_virtual_word`.
5. **AGENTS.md Rule 6 Invariant**:
   - Rule 6.1 strictly prohibits synthetic guest instruction sequences for platform verification tasks (e.g. FEP booting, Genera booting).
   - Rule 6.3 explicitly permits hand-assembled instruction sequences for narrow, isolated micro-level unit tests and hardware contract verification.
   - Anti-cheating test `anti_cheating_audit_tests.rs` confirms that bans target mock bootloader identifiers (`generate_coprocessor_bootloader`, `install_coprocessor_bootloader`, `mock_bootloader`) and synthetic FEP strings (`Resident FEP Commands:`, `Machine Status: Running`) in `src/`.

---

## 2. Logic Chain

1. **From Observation 1 & 2**:
   - The PHT lookup algorithm and the internal register definitions for `PHT_BASE` (`0o1007`) and `PHT_MASK` (`0o1010`) are mathematically and architecturally complete.
   - The PHT table resides in wired physical memory (`pht_base`, default `0o000200000`). Reading the table must be direct physical reads (`bus.read_word(pma)`), which is what `pht.lookup` correctly does via its closure.
2. **From Observation 3 & 4**:
   - Because `bus.pht` is initialized to `None` and `cpu.rs` never invokes `read_virtual_word` or `write_virtual_word`, accesses to Zone 2 (`0x1000_0000..0x17FF_FFFF`) currently treat the virtual address as an unmapped physical address (modulo 256MW).
   - Therefore, to support Zone 2 virtual-to-physical translation, `bus.pht` must be activated when `0o1007` and `0o1010` are written, and `MEMORY_READ`/`MEMORY_WRITE` in `cpu.rs` must delegate to `read_virtual_word`/`write_virtual_word`.
3. **From Observation 1 (Lookup Termination) & Zero Memory**:
   - `PageHashTable::lookup` terminates collision searches with `PhtError::PageNotResident` if and only if `entry_idx == 3 && entry.end_collision_chain == true`.
   - In zero-filled RAM, `end_collision_chain` is 0. Unmapped page lookups in a zeroed table would exhaust all buckets and return `MaxCollisionsExceeded`.
   - Thus, a properly formatted PHT must have `end_collision_chain = true` on the 4th entry (`entry_idx == 3`) of the bucket.
4. **From Observation 5 (Rule 6 Scoping)**:
   - Creating a hardware bring-up synthetic diagnostic program in `crates/xl1200-emu/tests/pht_translation_testbench.rs` to verify PHT translation is an isolated unit/integration test of CPU MMU execution.
   - It does not modify or mock platform bootloader code or authentic ROM dumps (`Device-PROM`, `IFEP-Kernel`, `rom.dump`). It fully complies with AGENTS.md Rule 6.

---

## 3. Caveats

1. **Instruction Fetch from Zone 2**: Currently `fetch_instruction_word` uses `normalize_pma`. In this bring-up testbench, diagnostic code executes from wired RAM / Zone 31, so virtual instruction fetching from Zone 2 is not strictly exercised by the diagnostic program. If virtual instruction execution from Zone 2 is needed in the future, `fetch_instruction_word` can easily route through `translate_vma`.
2. **Full Page Fault Trapping vs CPU Err**: Physical Ivory triggers a hardware trap into `0o001000000` (`PageNotResidentTrap`). In the emulator, `execute_instruction` returns `Result<(), String>`. Mapping `PhtError::PageNotResident` to `Err("Page fault: PageNotResident ...".into())` aligns with current CPU error handling conventions.
3. **Array and Pointer Memory Subprimitives**: While `MEMORY_READ` and `MEMORY_WRITE` can be hooked up directly, operations like `BAR` block reads or `CAR`/`CDR` can also use `read_virtual_word` when objects reside in Zone 2.

---

## 4. Conclusion

1. **Hookup in `cpu.rs`**:
   - In `op::WRITE_INTERNAL_REGISTER`, synchronize `bus.pht` when `regno == reg::PHT_BASE || regno == reg::PHT_MASK`.
   - In `op::MEMORY_READ | op::MEMORY_READ_HEADER`, route through `bus.read_virtual_word(Address(ptr.data()))`.
   - In `op::MEMORY_WRITE`, route through `bus.write_virtual_word(Address(ptr.data()), val)`.
   - Propagate `PhtError::PageNotResident` as a clear page fault error.
2. **Testbench Implementation in `tests/pht_translation_testbench.rs`**:
   - Create the guest diagnostic testbench executing via `cpu.step(&mut bus)`.
   - Configure registers `0o1007` and `0o1010`.
   - Program PHT entry mapping Zone 2 VPN to 8MW physical RAM PPN via Zone 31.
   - Assert bidirectional coherence between Zone 31 physical RAM and Zone 2 virtual RAM.
   - Assert `PageNotResident` fault on unmapped Zone 2 pages.

---

## 5. Verification Method

To independently verify this investigation and the resulting testbench:
1. Inspect report: `view_file` on `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_pht_testbench/report.md`.
2. Inspect target codebase locations:
   - `crates/xl1200-emu/src/pht.rs`: Lines 21–112, 118–232.
   - `crates/xl1200-emu/src/bus.rs`: Lines 483–520.
   - `crates/xl1200-emu/src/cpu.rs`: Lines 621–628, 1191–1201.
   - `crates/xl1200-emu/src/registers.rs`: Lines 84–85, 224–225, 266–267.
3. Run existing test suites to confirm baseline stability:
   `nix develop --command cargo test --test linear_memory_and_subprimitives_tests`
4. Once implemented, run the dedicated testbench:
   `nix develop --command cargo test --test pht_translation_testbench`
