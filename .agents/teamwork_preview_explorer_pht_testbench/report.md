# Technical Investigation Report: Zone 2 to Physical RAM PHT Translation Testbench

**Author/Profile**: `teamwork_preview_explorer_pht_testbench`  
**Working Directory**: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_pht_testbench/`  
**Date/Timestamp**: 2026-09-06T10:16:00Z  
**Target Milestone**: R2 — Zone 2 to Physical RAM PHT Translation Testbench  

---

## 1. Executive Summary

This report provides the complete architectural analysis, execution flow diagnosis, and concrete design specification for **Requirement R2: Zone 2 to Physical RAM Page Hash Table (PHT) Translation Testbench**, as specified in the follow-up request (`2026-09-06T10:10:35Z`).

### Key Discoveries & Findings:
1. **PHT Translation Engine is Implemented but Disconnected**:
   - `crates/xl1200-emu/src/pht.rs` contains an authentic, faithful implementation of the Symbolics Ivory 26-bit hashbox, linear congruential rehash sequence ($x_{k+1} = (17 \cdot x_k + 1) \pmod{2^{32}}$), and 2-word/4-entry bucket lookup engine (`PageHashTable::lookup`).
   - `crates/xl1200-emu/src/bus.rs` implements `translate_vma`, `read_virtual_word`, and `write_virtual_word`.
   - **However, `SystemBus.pht` is initialized to `None` across the entire codebase and is NEVER activated.**
2. **Current Virtual Address Handling in `IvoryCpu`**:
   - `IvoryCpu` currently routes all memory reads and writes (`MEMORY_READ`, `MEMORY_WRITE`, `read_operand`, `write_operand`) through `bus.read_word` and `bus.write_word`.
   - `bus.read_word` calls `normalize_pma`, which normalizes Zone 31 addresses (`0xF800_0000..0xFFFF_FFFF`) by stripping bits `<31:27>` to 0, but leaves Zone 2 addresses (`0x1000_0000..0x17FF_FFFF`) untouched.
   - The memory array then masks the address by `PHYSICAL_MEMORY_MASK` (`0x0FFF_FFFF`), effectively treating Zone 2 as an unmapped 1:1 physical offset modulo 256MW! PHT translation is completely bypassed.
3. **Internal Registers `0o1007` (`PHT_BASE`) and `0o1010` (`PHT_MASK`)**:
   - Defined in `crates/xl1200-emu/src/registers.rs` and accessed via `%read-internal-register` (opcode `0o154`) and `%write-internal-register` (opcode `0o155`).
   - `op::WRITE_INTERNAL_REGISTER` writes to `self.registers.pht_base` and `self.registers.pht_mask`, but does NOT currently update or instantiate `bus.pht`.
4. **Collision Chain Termination in Zero-Initialized Memory**:
   - In a zero-initialized memory buffer, all words have data `0`. Thus `entry.end_collision_chain` is `false` on all entries.
   - If an unmapped page is searched in an unformatted/zeroed PHT, the search will not encounter `end_collision_chain == true`; instead, it will rehash through all $N$ buckets and fail with `PhtError::MaxCollisionsExceeded` rather than `PhtError::PageNotResident`!
   - For an unmapped page access to return `PhtError::PageNotResident`, the 4th entry (`entry_idx == 3`) of the bucket must have its `end_collision_chain` bit set (`bit 6 = 1`).
5. **AGENTS.md Rule 6 Compliance**:
   - AGENTS.md Rule 6.1 bans synthetic guest code for *Platform Verification* (e.g. FEP booting, Genera booting, life support handshakes).
   - AGENTS.md Rule 6.3 explicitly permits hand-assembled instruction sequences for *Isolated Unit Tests* verifying macroinstruction, CPU, and MMU contracts.
   - The PHT bring-up diagnostic is an isolated hardware diagnostic testbench in `crates/xl1200-emu/tests/pht_translation_testbench.rs`, operating on a standalone CPU and memory subsystem without touching authentic boot ROM dumps or claiming to be a platform bootloader. It fully adheres to Rule 6.

---

## 2. Architectural Analysis: PHT Engine & Wired Registers

### 2.1 PHT Entry Representation (`PhtEntry`)
In physical Ivory hardware (Revisions 0 through 4), virtual memory is organized into 256-word pages. The Page Hash Table stores resident page mappings in physical RAM.

Each PHT entry is composed of two 40-bit tagged words (`PHT0` and `PHT1`):

```text
PHT0 Word:
 39 38 37    32 31                                       8 7   6 5    2 1 0
+-----+--------+------------------------------------------+---+---+------+---+
| CDR | FIXNUM |        Virtual Page Number (VPN)         | F | E | EPHEM|AGE|
+-----+--------+------------------------------------------+---+---+------+---+
  Next   0o05     24 bits (Bits <31:8>)                    |   |
                                                           |   +-- Bit 6: EndCollisionChain
                                                           +------ Bit 7: FaultRequest

PHT1 Word:
 39 38 37    32 31                                       8 7 6 5 4 3 2 1 0
+-----+--------+------------------------------------------+---------+-+-+-+
| CDR | FIXNUM |        Physical Page Number (PPN)        | Reserved|W|M|T|P|
+-----+--------+------------------------------------------+---------+-+-+-+
  Next   0o05     24 bits (Bits <31:8>)                             | | | |
                                                                    | | | +- Bit 0: WriteProtect
                                                                    | | +--- Bit 1: TransportTrap
                                                                    | +----- Bit 2: Modified
                                                                    +------- Bit 3: Wired
```

In `crates/xl1200-emu/src/pht.rs`:
- `encode_pht0(&self) -> Word`:
  `((vpn & 0x00FF_FFFF) << 8) | (fault_request << 7) | (end_collision_chain << 6) | (ephem << 2) | age`.
  Tag: `DataType::Fixnum`, CDR: `CdrCode::Next`.
- `encode_pht1(&self) -> Word`:
  `((ppn & 0x00FF_FFFF) << 8) | (wired << 3) | (modified << 2) | (transport_trap << 1) | (write_protect << 0)`.
  Tag: `DataType::Fixnum`, CDR: `CdrCode::Next`.
- `decode(pht0: Word, pht1: Word) -> PhtEntry`:
  Decodes fields by exact bitfield masks.

### 2.2 26-Bit Bit-Shuffle & XOR Hardware Hashbox
The initial bucket address is computed by `pht_hashbox(vma: u32) -> u32`.
- Input: 32-bit Virtual Memory Address (`vpn << 8`).
- Operation: Computes 23 XOR combinations mixing high bits (zone/quantum bits `<31:20>`) with mid bits (page/offset bits `<19:8>`).
- Low 3 bits (`<2:0>`) are hardwired to 0.
- Output: Direct 8-word aligned bucket byte/word offset.
- Probing offset: `hash = pht_hashbox(vma) & pht_mask`.

### 2.3 Linear Congruential Rehash Sequence
If the initial bucket does not match the VPN and `end_collision_chain` is false:
- Rehash state: initialized to `rehash_state = vpn`.
- Linear congruential formula: `pht_next(state) = state.wrapping_mul(17).wrapping_add(1)`.
- Next bucket offset: `pht_offset = (rehash_state << 3) & pht_mask`.
- Every power-of-two bucket is visited without short-cycling.

### 2.4 PHT Base (`0o1007`) and Mask (`0o1010`) Registers
- **Octal `0o1007` (Hex `0x207`, Decimal 519)**:
  - Architecture designation: `PHT Base` (`InternalRegisterPHTBase`).
  - Represents the physical memory address (PMA) of the start of the PHT table.
  - On XL1200 / FEP, resides in wired RAM (e.g. `0o000200000`).
  - Stored in `IvoryCpu.registers.pht_base` as a `DataType::Locative` word.
- **Octal `0o1010` (Hex `0x208`, Decimal 520)**:
  - Architecture designation: `PHT Mask` (`InternalRegisterPHTMask`).
  - Value: `((num_buckets - 1) as u32) << 3`. For a standard 1024-bucket table (4096 entries = 8192 words), mask is `1023 << 3 = 8184 = 0x1FF8 = 0o17770`.
  - Stored in `IvoryCpu.registers.pht_mask` as a `DataType::Fixnum` word.

### 2.5 Access by CPU Instructions
- **Read**: Opcode `0o154` (`%read-internal-register`):
  `HalfwordInstruction::from_raw(((op::READ_INTERNAL_REGISTER as u32) << 10) | (regno & 0x3FF))`
  Reads register, pushes word onto evaluation stack with CDR normalized to `cdr-next`.
- **Write**: Opcode `0o155` (`%write-internal-register`):
  `HalfwordInstruction::from_raw(((op::WRITE_INTERNAL_REGISTER as u32) << 10) | (regno & 0x3FF))`
  Pops word from evaluation stack, writes to internal register file.

---

## 3. Address Translation Flow & CPU Integration Analysis

### 3.1 Current Status: Disconnected PHT Translation
In the current implementation:
1. `SystemBus.pht` is initialized to `None` in both `SystemBus::new` and `SystemBus::with_hardware`.
2. When the CPU executes `%write-internal-register 0o1007` or `0o1010`, `cpu.registers` is updated, but `bus.pht` is **never updated**.
3. All memory instructions in `cpu.rs` (`MEMORY_READ`, `MEMORY_WRITE`, `MEMORY_READ_HEADER`, `CAR`, `CDR`, etc.) call `bus.read_word(addr)` and `bus.write_word(addr, val)`.
4. `bus.read_word` calls `normalize_pma(addr)`:
   ```rust
   pub fn normalize_pma(&self, addr: Address) -> u32 {
       let raw = addr.as_u32();
       if raw >= Address::ZONE31_VMA_BASE {
           raw & 0x07FF_FFFF
       } else if (raw & 0xFFFF_0000) == 0x8400_0000 {
           0x0088_0000 | (raw & 0xFFFF)
       } else if (raw & 0xFF00_0000) == 0x0400_0000 && ((raw & 0x00FF_0000) == 0x00FB_0000 || (raw & 0x00FF_0000) == 0x00F8_0000) {
           0x0088_0000 | (raw & 0xFFFF)
       } else {
           raw
       }
   }
   ```
   For any address in Zone 2 (`0x1000_0000..0x17FF_FFFF`), `normalize_pma` returns `raw` unchanged.
   `self.memory.read_word(pma)` masks with `PHYSICAL_MEMORY_MASK` (`0x0FFF_FFFF`), stripping bit 28, reading `pma & 0x0FFF_FFFF` directly.
   **Result**: No PHT translation occurs; unmapped Zone 2 pages do not fault!

### 3.2 Required CPU & Bus Integration
To satisfy Requirement R2 and maintain 100% backwards compatibility:

1. **Internal Register Synchronization Hookup** (`cpu.rs`):
   In `op::WRITE_INTERNAL_REGISTER`:
   ```rust
   op::WRITE_INTERNAL_REGISTER => {
       let regno = inst.raw & 0x3FF;
       let val = self.pop_stack(bus);
       if !self.registers.write(regno, val) {
           tracing::warn!("Write to read-only register {:#o} ignored", regno);
       }
       if regno == reg::PHT_BASE || regno == reg::PHT_MASK {
           let base = Address(self.registers.pht_base.data());
           let mask = self.registers.pht_mask.data();
           let num_buckets = ((mask >> 3) + 1) as usize;
           if num_buckets.is_power_of_two() && num_buckets > 0 {
               bus.pht = Some(PageHashTable {
                   base,
                   mask,
                   num_buckets,
               });
           }
       }
       self.sync_state_from_registers();
   }
   ```

2. **Virtual Memory Access for Memory Instructions** (`cpu.rs`):
   Update `MEMORY_READ`, `MEMORY_READ_HEADER`, and `MEMORY_WRITE` to use `bus.read_virtual_word` and `bus.write_virtual_word`:
   ```rust
   op::MEMORY_READ | op::MEMORY_READ_HEADER => {
       let ptr = self.read_operand(inst, bus);
       match bus.read_virtual_word(Address(ptr.data())) {
           Ok(val) => self.push_stack(bus, val),
           Err(PhtError::PageNotResident) => {
               return Err("Page fault: PageNotResident".to_string());
           }
           Err(PhtError::PageFaultRequest) => {
               return Err("Page fault: PageFaultRequest".to_string());
           }
           Err(PhtError::MaxCollisionsExceeded) => {
               return Err("Page fault: MaxCollisionsExceeded".to_string());
           }
       }
   }

   op::MEMORY_WRITE => {
       let val = self.pop_stack(bus);
       let ptr = self.read_operand(inst, bus);
       match bus.write_virtual_word(Address(ptr.data()), val) {
           Ok(()) => {},
           Err(PhtError::PageNotResident) => {
               return Err("Page fault: PageNotResident".to_string());
           }
           Err(PhtError::PageFaultRequest) => {
               return Err("Page fault: PageFaultRequest".to_string());
           }
           Err(PhtError::MaxCollisionsExceeded) => {
               return Err("Page fault: MaxCollisionsExceeded".to_string());
           }
       }
   }
   ```

3. **Backwards Compatibility Guarantee**:
   In `bus.translate_vma`:
   - If `self.pht` is `None`: returns `Ok(vma)`.
   - If `vma >= Address::ZONE31_VMA_BASE`: returns `Address(vma.as_u32() & 0x07FF_FFFF)` directly.
   - If `vma.is_boot_rom()`: returns `vma`.
   Thus, existing tests, FEP bootloader execution, and ROM diagnostic loops run completely unaffected when PHT is disabled or unconfigured.

---

## 4. Guest Synthetic Bring-Up Testbench Design (`pht_translation_testbench.rs`)

### 4.1 AGENTS.md Rule 6 Reconciliation
| Rule 6 Requirement | Platform Bootloader vs Hardware Bring-Up Testbench | Compliance Evaluation |
|---|---|---|
| **Rule 6.1 (Prohibition of Synthetic Guest Code)** | Strictly applies to **Platform Verification** (FEP prompt, life-support handshakes, Genera booting). Must run authentic ROMs (`Device-PROM`, `IFEP-Kernel`, `rom.dump`). | **Compliant**: The PHT testbench does not verify FEP or Genera boot. It is an isolated hardware diagnostic. |
| **Rule 6.3 (Permissible Scope for Synthetic Instructions)** | Explicitly allows hand-assembled instruction streams for **isolated unit tests** verifying CPU contracts and hardware mechanisms. | **Compliant**: Hand-assembled guest instructions verify register configuration and MMU address translation in an isolated unit test suite. |
| **Anti-Cheating Integrity** | Must not inject mock string tables or bypass pipeline progression. | **Compliant**: Program executes genuinely through `cpu.step(&mut bus)` and `cpu.execute_instruction`, validating true program counter advancement, stack pointer updates, and cycle counts. |

### 4.2 Testbench Architecture & Execution Plan

The integration testbench in `crates/xl1200-emu/tests/pht_translation_testbench.rs` is organized into three major test cases:

```text
+---------------------------------------------------------------------------------------+
|                 crates/xl1200-emu/tests/pht_translation_testbench.rs                  |
+---------------------------------------------------------------------------------------+
|  1. test_pht_hashbox_and_collision_chain_mechanics                                    |
|     - Validates hashbox bit-shuffle math, 8-word alignment, and 17x+1 rehash sequence.|
+---------------------------------------------------------------------------------------+
|  2. test_pht_entry_encoding_and_internal_registers                                    |
|     - Verifies PhtEntry encode/decode, fault_request, and end_collision_chain.        |
|     - Verifies %read-internal-register and %write-internal-register for 0o1007/0o1010.|
+---------------------------------------------------------------------------------------+
|  3. test_guest_synthetic_pht_bringup_diagnostic (PRIMARY R2 TEST)                     |
|     - Full guest diagnostic program executed on IvoryCpu via cpu.step():              |
|       * Step 1: Push base (0o000200000) & %write-internal-register 0o1007.            |
|       * Step 2: Push mask ((1024-1)<<3) & %write-internal-register 0o1010.            |
|       * Step 3: Program PHT entry mapping Zone 2 VPN to 8MW PPN via Zone 31.          |
|       * Step 4: Write test pattern via Zone 31 physical RAM & read back via Zone 2.  |
|       * Step 5: Write test pattern via Zone 2 & read back via Zone 31 physical RAM.  |
|       * Step 6: Access unmapped Zone 2 page & assert PhtError::PageNotResident fault. |
+---------------------------------------------------------------------------------------+
```

### 4.3 Detailed Bring-Up Diagnostic Execution Steps
Let:
- `PHT_BASE_PMA`: `0o000200000` (PMA `0x0001_0000` in wired RAM).
- `NUM_BUCKETS`: `1024` (Mask: `(1023 << 3) = 0x1FF8 = 8184`).
- `VPN`: `0x0010_0400` (Zone 2 virtual page for `0x1004_0000`).
- `PPN`: `0x0000_1234` (Physical RAM page for `0x0012_3400`, safely within 8MW main RAM).
- `PAGE_OFFSET`: `0x5A` (Arbitrary offset within the page).
- `ZONE2_VMA`: `Address((VPN << 8) | PAGE_OFFSET) = Address(0x1004_005A)`.
- `PHYSICAL_PMA`: `Address((PPN << 8) | PAGE_OFFSET) = Address(0x0012_345A)`.
- `ZONE31_ADDR`: `Address(ZONE31_VMA_BASE | PHYSICAL_PMA.as_u32()) = Address(0xF812_345A)`.

#### Step 1: PHT Register Configuration via Guest Code
1. Push `PHT_BASE_PMA` (`0o000200000`, `DataType::Locative`).
2. Execute `WRITE_INTERNAL_REGISTER 0o1007`.
3. Push `PHT_MASK` (`(1024 - 1) << 3 = 8184`, `DataType::Fixnum`).
4. Execute `WRITE_INTERNAL_REGISTER 0o1010`.
*Assertion*: `bus.pht` is now `Some(...)` with `base == Address(0o000200000)`, `num_buckets == 1024`.

#### Step 2: Program PHT Entry via Zone 31 (Wired Physical RAM)
1. Calculate bucket address:
   `bucket_offset = pht_hashbox(VPN << 8) & mask`.
   `bucket_addr = PHT_BASE_PMA + bucket_offset`.
2. Encode resident mapping for `VPN -> PPN`:
   `entry = PhtEntry::new(VPN, PPN, false, true)`.
   Write `entry.encode_pht0()` to `bucket_addr + 0`.
   Write `entry.encode_pht1()` to `bucket_addr + 1`.
3. Set `end_collision_chain = true` on the 4th slot (`bucket_addr + 6`):
   `entry3 = PhtEntry { vpn: 0x00FF_FFFF, end_collision_chain: true, ... }`.
   Write `entry3.encode_pht0()` to `bucket_addr + 6`.
*Assertion*: Table lookup for `VPN` in `bus.pht` succeeds and returns `PPN`.

#### Step 3: Zone 31 Physical RAM Write $\rightarrow$ Zone 2 Virtual Readback
1. Push test pattern `0x1234_5678` (`DataType::Fixnum`).
2. Push target address `ZONE31_ADDR` (`0xF812_345A`).
3. Execute `MEMORY_WRITE`.
4. Push target address `ZONE2_VMA` (`0x1004_005A`).
5. Execute `MEMORY_READ`.
*Assertion*: Popped TOS equals `0x1234_5678`.

#### Step 4: Zone 2 Virtual Write $\rightarrow$ Zone 31 Physical RAM Readback (Bidirectional Coherence)
1. Push new test pattern `0xCAFE_BABE` (`DataType::Fixnum`).
2. Push target address `ZONE2_VMA` (`0x1004_005A`).
3. Execute `MEMORY_WRITE`.
4. Push target address `ZONE31_ADDR` (`0xF812_345A`).
5. Execute `MEMORY_READ`.
*Assertion*: Popped TOS equals `0xCAFE_BABE`. Physical memory at `0x0012_345A` contains `0xCAFE_BABE`.

#### Step 5: Unmapped Zone 2 Access Fault Handling
1. Push unmapped virtual address `UNMAPPED_VMA = Address(0x1100_005A)` (VPN `0x0011_0000`, not programmed in PHT).
2. Execute `MEMORY_READ`.
*Assertion*: Execution returns `Err(...)` containing `"Page fault: PageNotResident"`.

---

## 5. Proposed Implementation Details

### 5.1 Proposed Code Edits in `crates/xl1200-emu/src/cpu.rs`
```rust
// In IvoryCpu::execute_instruction:

op::WRITE_INTERNAL_REGISTER => {
    let regno = inst.raw & 0x3FF;
    let val = self.pop_stack(bus);
    if !self.registers.write(regno, val) {
        tracing::warn!("Write to read-only register {:#o} ignored", regno);
    }
    // Synchronize PHT engine when PHT Base or PHT Mask is programmed
    if regno == reg::PHT_BASE || regno == reg::PHT_MASK {
        let base = Address(self.registers.pht_base.data());
        let mask = self.registers.pht_mask.data();
        let num_buckets = ((mask >> 3) + 1) as usize;
        if num_buckets.is_power_of_two() && num_buckets > 0 {
            bus.pht = Some(crate::pht::PageHashTable {
                base,
                mask,
                num_buckets,
            });
        }
    }
    self.sync_state_from_registers();
}

op::MEMORY_READ | op::MEMORY_READ_HEADER => {
    let ptr = self.read_operand(inst, bus);
    match bus.read_virtual_word(Address(ptr.data())) {
        Ok(val) => self.push_stack(bus, val),
        Err(e) => return Err(format!("Page fault: {:?}", e)),
    }
}

op::MEMORY_WRITE => {
    let val = self.pop_stack(bus);
    let ptr = self.read_operand(inst, bus);
    match bus.write_virtual_word(Address(ptr.data()), val) {
        Ok(()) => {},
        Err(e) => return Err(format!("Page fault: {:?}", e)),
    }
}
```

### 5.2 Proposed Test File Structure
A complete test file `crates/xl1200-emu/tests/pht_translation_testbench.rs` implementing:
1. `test_pht_hashbox_and_collision_chain_mechanics()`
2. `test_pht_entry_encoding_and_internal_registers()`
3. `test_guest_synthetic_pht_bringup_diagnostic()`
4. `test_pht_fault_request_and_collision_exhaustion()`

---

## 6. Verification and Risk Analysis

### Verification Plan:
- `cargo test --test pht_translation_testbench`: Validates the new testbench independently.
- `cargo test --workspace`: Verifies zero regressions across all 36 existing integration and unit test suites.
- No impact on authentic boot tests (`e2e_fep_tests`, `m4_boot_integration_tests`) because `bus.pht` defaults to `None`, where `translate_vma` preserves identity mapping.

### Risks & Mitigations:
| Risk | Severity | Mitigation |
|---|---|---|
| Zero-initialized table returns `MaxCollisionsExceeded` instead of `PageNotResident` | Medium | Testbench explicitly sets `end_collision_chain = true` on the 4th entry of probed buckets or initializes buckets with terminal flags. |
| Potential recursion if `read_word` called `translate_vma` | High | Maintained strict separation: `read_word` is physical bus; `read_virtual_word` performs `translate_vma` and delegates to `read_word`. |
| Breaking existing macroinstruction tests that use `MEMORY_READ` with low addresses | Low | When `bus.pht` is `None`, `translate_vma` returns identity `Ok(vma)`. |
