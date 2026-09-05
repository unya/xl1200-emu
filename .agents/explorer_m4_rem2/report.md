# Technical Architecture & Remediation Report: Milestone 4 Remediation Explorer 2
**Author**: Milestone 4 Remediation Explorer 2 (`explorer_m4_rem2`)  
**Parent**: Orchestrator Gen 2 (`ce1dbf96-c38f-492e-ac31-e7ef06be792d`)  
**Scope**: Bus Addressing, RAM Transparency, Storage Coherence, SCSI LBA Arithmetic, and DMA Routing  
**Working Directory**: `/home/pl/projects/ivory/.agents/explorer_m4_rem2/`  
**Date**: 2026-09-05T22:35:00Z  

---

## 1. Executive Summary

This investigation delivers complete architectural blueprints, root cause analyses, and exact remediation code for the five critical bus addressing, memory coherence, and DMA routing defects identified during Milestone 4 forensic audits and adversarial stress testing:

1. **Octal Literal Underflow Typo (`0o3700000000` vs `0o37000000000`)**:
   - *Location*: `crates/xl1200-emu/src/cpu.rs:256`, `crates/xl1200-emu/src/bus.rs:83, 156`, `crates/xl1200-emu/tests/standalone_harness/mod.rs:1079`, `docs/paging-system.md:17, 63`.
   - *Defect*: The octal literal `0o3700000000` contains 8 zeros (`31 << 24 = 0x1F00_0000`), whereas Zone 31 requires 9 zeros (`31 << 27 = 0xF800_0000`). This typo caused all addresses in Zones 4 through 30 (more than 87.5% of the 32-bit address space) to have their top bits cleared with `& 0x07FF_FFFF`.
   - *Remediation*: Purge all references to `0o3700000000` and standardize on `Address::ZONE31_VMA_BASE` (`0xF800_0000`).

2. **RAM 512K Boundary False-Positive Boot ROM Remapping**:
   - *Location*: `crates/xl1200-emu/src/cpu.rs:258`.
   - *Defect*: The heuristic `else if (raw_addr & 0x7_FFFF) < 0o200000 && raw_addr > 0o200000` lacked prefix discrimination and erroneously intercepted all RAM addresses in the first 64K words of every 512K word block (e.g. `0x0008_0000`, `0x0010_0000`, `0x0018_0000`), redirecting them to `BOOT_ROM_START`.
   - *Remediation*: Eliminate the arbitrary heuristic. Re-order `resolve_target_address` so that:
     1. Direct physical Boot ROM addresses (`Address(raw_addr).is_boot_rom()`) are preserved.
     2. Zone 31 VMA addresses are resolved to PMA *before* any virtual ROM matching (preventing Zone 31 PMA collisions such as `0xF8F8_0000`).
     3. Virtual Boot ROM routine pointers are recognized via explicit 16-bit prefix checks (`0x00F8`, `0x04F8`, `0x0500`).
     4. All other addresses fall through 1:1 to RAM.

3. **RAM Dual-Key Storage Desynchronization & Cache Incoherence**:
   - *Location*: `crates/xl1200-emu/src/bus.rs:101–149`.
   - *Defect*: Storing words under dual keys (`raw_addr` and `pma`) caused critical cache incoherence because PMA writes (such as SCSI DMA block transfers or hardware writes) only updated the `pma` key. Subsequent reads via Zone 31 VMA hit `self.ram.get(&addr.as_u32())` first, returning stale pre-DMA data. Additionally, `read_word` checked RAM before Boot ROM, allowing DMA to shadow authentic Boot ROM.
   - *Remediation*: Unify `SystemBus` memory storage to be strictly indexed by 27-bit normalized PMA (`u32`). Reorder `read_word` to check: (1) Hardware Registers, (2) Boot ROM, (3) RAM (strictly by PMA).

4. **SCSI WD33C93 `READ(10)` Integer Overflow Panic on Near-Max LBA**:
   - *Location*: `crates/xl1200-emu/src/hw/scsi_wd33c93.rs:353`.
   - *Defect*: `let dpn = start_lba + i;` panics on arithmetic overflow in debug mode when `start_lba = 0xFFFF_FFFF` and `count > 1`, causing an immediate emulator crash.
   - *Remediation*: Replace `start_lba + i` with `start_lba.saturating_add(i)`. Out-of-bounds sectors safely return zero bytes per SCSI specification without panicking.

5. **DMA Destination Routing Gaps (Zone 31 VMA, Boot ROM, and Framebuffer)**:
   - *Location*: `crates/xl1200-emu/src/hw/scsi_wd33c93.rs:367–394`, `crates/xl1200-emu/src/hw/mod.rs:205–213`.
   - *Defect*: `transfer_dma_to_memory` directly inserted unnormalized addresses into `ram`, bypassing hardware address routing. DMA armed with Zone 31 VMA did not populate PMA; DMA targeting Framebuffer PMA (`0x0088_0000`) was written to RAM instead of `framebuffer.memory` (bypassing raster dirty tracking); DMA targeting Boot ROM space corrupted ROM.
   - *Remediation*: Normalize DMA destination addresses to PMA base; route transfers targeting Framebuffer PMA (`MerlinFramebuffer::contains_pma(pma)`) directly to `MerlinFramebuffer::write_word_pma`; enforce read-only protection on Boot ROM PMA (`0o777400000..=0o777577777`).

---

## 2. Deep-Dive Investigation & Root Cause Analysis

### 2.1 Issue 1: Octal Literal Underflow Typo in Zone 31 Check

#### Mathematical and Binary Analysis
Ivory architecture features a 32-bit virtual address space partitioned into 32 zones of 128 MW ($2^{27}$ words) each:
$$\text{Zone}(Z) = Z \times 2^{27} = Z \ll 27$$

- **Zone 0**: `0x0000_0000` (`0o00000000000`)
- **Zone 4**: `4 << 27 = 0x2000_0000` (`0o04000000000`)
- **Zone 31 (VMA = PMA window)**:
  $$31 \times 2^{27} = 0b1111\_1000\_0000\_0000\_0000\_0000\_0000\_0000 = \text{0xF800\_0000}$$
  In octal, 27 zero bits require exactly $27 / 3 = 9$ octal zeros, preceded by octal 37:
  $$\text{Octal representation} = \text{0o37000000000}\quad (11\text{ digits: 3, 7, and 9 zeros})$$

#### The Defect
In `cpu.rs:256` and `bus.rs:83, 156`:
```rust
else if raw_addr >= Address::ZONE31_VMA_BASE || raw_addr >= 0o3700000000
```
`0o3700000000` contains only **8 zeros**:
$$\text{0o3700000000} = 31 \times 8^8 = 31 \times 2^{24} = 31 \ll 24 = \text{0x1F00\_0000}\quad (520,093,696)$$
`0x1F00_0000` is located in Zone 3 (offset $14 \times 2^{24}$ within Zone 3, or Zone 3.875).
Because `raw_addr >= 0o3700000000` was evaluated with logical OR (`||`):
$$\forall \text{addr} \ge \text{0x1F00\_0000},\quad \text{Condition} = \text{true}$$

#### Blast Radius
Any virtual address in Zone 4 (`0x2000_0000`) through Zone 30 entered this branch and had bits `<31:27>` stripped via `raw_addr & 0x07FF_FFFF`:
- Zone 4 base `0x2000_0000 & 0x07FF_FFFF = 0x0000_0000` (corrupted to Address 0).
- Zone 5 base `0x2800_0000 & 0x07FF_FFFF = 0x0000_0000` (corrupted to Address 0).
- Over 87.5% of the 32-bit address space suffered silent pointer aliasing and memory corruption.

---

### 2.2 Issue 2: RAM 512K Boundary False-Positive Boot ROM Remapping

#### The Defect
In `crates/xl1200-emu/src/cpu.rs`, lines 258–260:
```rust
} else if (raw_addr & 0x7_FFFF) < 0o200000 && raw_addr > 0o200000 {
    // Virtual ROM address in another zone/space (e.g. 0x0500xxxx)
    Address::BOOT_ROM_START + (raw_addr & 0x7_FFFF)
}
```
- `0o200000` is decimal 65,536 (`0x1_0000`, matching `Address::BOOT_ROM_WORDS`).
- `0x7_FFFF` is decimal 524,287 (`512K - 1`).
- `(raw_addr & 0x7_FFFF)` computes the offset of `raw_addr` modulo 512K words.

Because there was NO prefix check on bits `<31:19>`, this condition evaluated to `true` whenever:
$$\text{raw\_addr} > 65,536 \quad\land\quad (\text{raw\_addr} \pmod{524,288}) < 65,536$$

#### Empirical Failure Cases
1. **RAM at 512K words (`0x0008_0000`)**:
   `0x0008_0000 & 0x7_FFFF = 0 < 65,536` and `0x0008_0000 > 65,536`.
   Resolved to `Address::BOOT_ROM_START` (`0o777400000`).
2. **RAM at 1 MW (`0x0010_0000`)**:
   `0x0010_0000 & 0x7_FFFF = 0 < 65,536`.
   Resolved to `Address::BOOT_ROM_START`.
3. **RAM at `0x0008_0042`**:
   `0x0008_0042 & 0x7_FFFF = 0x42 < 65,536`.
   Resolved to `Address::BOOT_ROM_START + 0x42`.

Every 512K words of physical RAM, the first 64K words were stolen and redirected into Boot ROM.

#### Correct Architectural Recognition
Authentic Boot ROM pointers appear in three well-defined representations:
1. **Direct Physical Address**: `0o777400000..=0o777577777` (`0x07FE_0000..=0x07FF_FFFF`). Checked via `Address(raw_addr).is_boot_rom()`.
2. **Zone 31 VMA Window**: `raw_addr >= Address::ZONE31_VMA_BASE`. Resolves to PMA via `raw_addr & 0x07FF_FFFF`. Checking Zone 31 *before* virtual ROM prefix masks ensures that Zone 31 addresses targeting RAM at PMA `0x00F8_xxxx` (VMA `0xF8F8_xxxx`) are not shadowed by the `0x00F8` ROM mask.
3. **Authentic Virtual Boot ROM Routine Prefixes**:
   - `0x00F8_xxxx`: `(raw_addr & 0x07F8_0000) == 0x00F8_0000`
   - `0x04F8_xxxx`: `(raw_addr & 0x07F8_0000) == 0x04F8_0000` (e.g. Word 3 MonitorForward `0x04F80000`)
   - `0x0500_xxxx`: `(raw_addr & 0xFFFF_0000) == 0x0500_0000` (e.g. `0x0500B037` in `DEVELOPER_GUIDE.md`)
   Offset is extracted via `raw_addr & 0x7_FFFF`.

---

### 2.3 Issue 3: RAM Cache Coherence and Unified Storage in `bus.rs`

#### The Defect
In `crates/xl1200-emu/src/bus.rs`:
```rust
// write_word:
self.ram.insert(addr.as_u32(), word);
if pma != addr.as_u32() {
    self.ram.insert(pma, word);
}

// read_word:
if let Some(&word) = self.ram.get(&addr.as_u32()).or_else(|| self.ram.get(&pma)) {
    return word;
}
```

#### The Cache Incoherence Sequence
1. Guest software writes to a buffer via Zone 31 VMA: `vma = Address(0xFA00_0100)`.
   `pma = 0x0200_0100`.
   `write_word` inserts:
   `ram[0xFA00_0100] = 0x1111_1111`
   `ram[0x0200_0100] = 0x1111_1111`
2. SCSI DMA block transfer writes to physical memory at PMA `0x0200_0100`:
   `write_word` (or `transfer_dma_to_memory`) inserts into PMA `0x0200_0100` with value `0x2222_2222`.
   Because `pma == addr.as_u32()`, the existing entry `ram[0xFA00_0100]` is **never updated**.
3. Guest software reads back the buffer via Zone 31 VMA `Address(0xFA00_0100)`:
   `read_word` executes:
   `self.ram.get(&0xFA00_0100).or_else(|| self.ram.get(&0x0200_0100))`
   `self.ram.get(&0xFA00_0100)` matches **FIRST**!
   It returns stale `0x1111_1111`. The DMA transfer is completely invisible.

#### Secondary Defect: Boot ROM Shadowing
In `read_word`:
Step 2 checked RAM, and Step 3 checked Boot ROM.
If any DMA transfer or test setup wrote to `Address::BOOT_ROM_START` (`0o777400000`), the word entered `ram`.
Subsequent reads of `0o777400000` returned the RAM word, overwriting read-only Boot ROM firmware.

#### Remediation Principle
RAM is a single physical hardware structure. Storage must be strictly unified and keyed **only** by 27-bit Physical Memory Address (PMA).
In `read_word`:
1. Check Hardware Registers at `pma`.
2. Check Boot ROM at `pma` (`if Address(pma).is_boot_rom()`).
3. Check RAM at `pma` (`self.ram.get(&pma)`).

---

### 2.4 Issue 4: SCSI WD33C93 `READ(10)` Integer Overflow

#### The Defect
In `crates/xl1200-emu/src/hw/scsi_wd33c93.rs:353`:
```rust
fn read_sectors_from_disk(&mut self, disk: Option<&dyn ScsiBlockDevice>, start_lba: u32, count: u32) {
    self.data_fifo.clear();
    let effective_disk = disk.or(self.attached_disk.as_deref());
    for i in 0..count {
        let dpn = start_lba + i;
        if let Some(sector) = effective_disk.and_then(|d| d.read_sector(dpn)) {
            self.data_fifo.extend_from_slice(&sector);
        } else {
            self.data_fifo.extend_from_slice(&[0u8; SECTOR_BYTES]);
        }
    }
}
```
When `start_lba = 0xFFFF_FFFF` and `count = 2`:
- At $i = 0$: $dpn = 0xFFFF\_FFFF$.
- At $i = 1$: $0xFFFF\_FFFF + 1$ panics: `attempt to add with overflow`.
This crashed the entire emulator process.

#### Remediation
Replace `start_lba + i` with `start_lba.saturating_add(i)`.
At $i = 1$, $dpn = 0xFFFF\_FFFF$. The sector lookup returns `None`, appending zero bytes per SCSI standard without panic.

---

### 2.5 Issue 5: DMA Destination Routing Gaps

#### The Defects
1. **VMA armed DMA**: `transfer_dma_to_memory` used `target = dest_addr + i`, inserting raw VMA addresses (e.g. `0xF810_0000`) into `ram`. When read via physical PMA `0x0010_0000`, the word was missing.
2. **Framebuffer PMA DMA**: DMA transfers to `0x0088_0000` (video framebuffer) were inserted into `ram`, bypassing `MerlinFramebuffer::write_word_pma`. The framebuffer pixel memory remained zero, and scanline/page dirty tracking was never updated.
3. **Boot ROM Overwrite**: DMA armed with `Address::BOOT_ROM_START` wrote into `ram`, which shadowed authentic ROM in `read_word`.

#### Remediation
1. In `transfer_dma_to_memory`, normalize `dest_addr` to its 27-bit PMA base before writing:
   `let pma_base = if dest_addr.as_u32() >= Address::ZONE31_VMA_BASE { dest_addr.as_u32() & 0x07FF_FFFF } else { dest_addr.as_u32() };`
2. In `transfer_dma_to_memory`, verify that `Address(target_pma).is_boot_rom()` is rejected (read-only EPROM).
3. In `HardwareManager::write_word` (`MERLIN_SCSI_DMA_ADDR`), check if `MerlinFramebuffer::contains_pma(pma_base)`:
   If true, write words directly to `self.framebuffer.borrow_mut().write_word_pma(target_pma, word)`.

---

## 3. Concrete Architectural Blueprints & Implementation Code

### 3.1 Blueprint for `crates/xl1200-emu/src/cpu.rs`

Replace lines 250–265 of `crates/xl1200-emu/src/cpu.rs`:

```rust
    /// Resolve a raw 32-bit address (VMA/PMA/BootROM) to a physical bus address.
    #[inline]
    pub fn resolve_target_address(raw_addr: u32) -> Address {
        // 1. Direct physical Boot ROM address range (0o777400000..=0o777577777)
        if Address(raw_addr).is_boot_rom() {
            Address(raw_addr)
        // 2. Zone 31 VMA window (bits <31:27> == 31, 0xF800_0000..=0xFFFF_FFFF):
        //    Extract 27-bit Physical Memory Address (PMA). Evaluated before virtual
        //    ROM prefixes to prevent PMA aliasing (e.g. VMA 0xF8F8_0000 -> PMA 0x00F8_0000).
        } else if raw_addr >= Address::ZONE31_VMA_BASE {
            Address(raw_addr & 0x07FF_FFFF)
        // 3. Virtual Boot ROM routine pointers with authentic prefixes (0x00F8, 0x04F8, 0x0500):
        //    Lower 19 bits represent word offset relative to BOOT_ROM_START.
        } else if (raw_addr & 0x07F8_0000) == 0x00F8_0000
            || (raw_addr & 0x07F8_0000) == 0x04F8_0000
            || (raw_addr & 0xFFFF_0000) == 0x0500_0000
        {
            let offset = raw_addr & 0x7_FFFF;
            Address::BOOT_ROM_START + offset
        // 4. Default: 1:1 physical address
        } else {
            Address(raw_addr)
        }
    }
```

### 3.2 Blueprint for `crates/xl1200-emu/src/bus.rs`

Replace lines 79–150 and line 156 of `crates/xl1200-emu/src/bus.rs`:

```rust
    /// Normalize an address to 27-bit Physical Memory Address (PMA).
    #[inline(always)]
    pub fn normalize_pma(&self, addr: Address) -> u32 {
        let raw = addr.as_u32();
        if raw >= Address::ZONE31_VMA_BASE {
            raw & 0x07FF_FFFF
        } else {
            raw
        }
    }

    /// Read a 40-bit word from the bus at specified physical address.
    pub fn read_word(&self, addr: Address) -> Word {
        let pma = self.normalize_pma(addr);

        // 1. Check Motherboard Hardware Registers (Zone 31 PMA)
        if let Some(hw) = &self.hw {
            if let Some(word) = hw.read_word(pma) {
                return word;
            }
        }

        // 2. Check Boot ROM space (PMA 0o777400000..=0o777577777).
        //    Evaluated before RAM so authentic Boot ROM firmware is never shadowed by RAM.
        let pma_addr = Address(pma);
        if pma_addr.is_boot_rom() {
            if let Some(word) = self.rom.read_word(pma_addr) {
                return word;
            }
        }

        // 3. Check RAM space (strictly keyed by normalized 27-bit PMA)
        if let Some(&word) = self.ram.get(&pma) {
            return word;
        }

        // Default: uninitialized memory returns Null
        Word::new(CdrCode::Next, DataType::Null, 0)
    }

    /// Write a 40-bit word to the bus at specified physical address.
    pub fn write_word(&mut self, addr: Address, word: Word) {
        let pma = self.normalize_pma(addr);

        // 1. Check Motherboard Hardware Registers (Zone 31 PMA)
        if let Some(hw) = &self.hw {
            if hw.is_hardware_address(pma) {
                hw.write_word(pma, word, &mut self.ram);
                return;
            }
        }

        // 2. Check Boot ROM protection
        let pma_addr = Address(pma);
        if pma_addr.is_boot_rom() && !self.allow_rom_writes {
            tracing::warn!("Write to read-only boot ROM at {}", addr);
            return;
        }

        // 3. Unified RAM storage: keyed strictly by normalized PMA
        self.ram.insert(pma, word);
    }

    /// Force write a 40-bit word directly to RAM ignoring ROM protection (e.g. for host setup).
    pub fn write_word_ram(&mut self, addr: Address, word: Word) {
        let pma = self.normalize_pma(addr);
        self.ram.insert(pma, word);
    }
```

In `translate_vma`:
```rust
    pub fn translate_vma(&self, vma: Address) -> Result<Address, PhtError> {
        let vma_u32 = vma.as_u32();

        // 1. Zone 31 (VMA=PMA): top 5 bits inverted (11111_2 -> 00000_2)
        if vma_u32 >= Address::ZONE31_VMA_BASE {
            return Ok(Address(vma_u32 & 0x07FF_FFFF));
        }
```

### 3.3 Blueprint for `crates/xl1200-emu/src/hw/scsi_wd33c93.rs`

In `read_sectors_from_disk`:
```rust
    fn read_sectors_from_disk(
        &mut self,
        disk: Option<&dyn ScsiBlockDevice>,
        start_lba: u32,
        count: u32,
    ) {
        self.data_fifo.clear();
        let effective_disk = disk.or(self.attached_disk.as_deref());
        for i in 0..count {
            let dpn = start_lba.saturating_add(i);
            if let Some(sector) = effective_disk.and_then(|d| d.read_sector(dpn)) {
                self.data_fifo.extend_from_slice(&sector);
            } else {
                // Unallocated or out-of-bounds sectors return 1,280 zero bytes
                self.data_fifo.extend_from_slice(&[0u8; SECTOR_BYTES]);
            }
        }
    }
```

In `transfer_dma_to_memory`:
```rust
    pub fn transfer_dma_to_memory(
        &mut self,
        ram: &mut HashMap<u32, Word>,
        dest_addr: Address,
    ) -> usize {
        let bytes_to_copy = self.data_fifo.len().min(self.dma_byte_count as usize);
        let words_to_copy = bytes_to_copy / 4;
        let actual_bytes = words_to_copy * 4;

        let pma_base = if dest_addr.as_u32() >= Address::ZONE31_VMA_BASE {
            dest_addr.as_u32() & 0x07FF_FFFF
        } else {
            dest_addr.as_u32()
        };

        for i in 0..words_to_copy {
            let offset = i * 4;
            let b0 = self.data_fifo[offset] as u32;
            let b1 = self.data_fifo[offset + 1] as u32;
            let b2 = self.data_fifo[offset + 2] as u32;
            let b3 = self.data_fifo[offset + 3] as u32;
            let val = (b0 << 24) | (b1 << 16) | (b2 << 8) | b3;

            let target_pma = pma_base + (i as u32);
            if Address(target_pma).is_boot_rom() {
                // Boot ROM is read-only physical EPROM: ignore DMA writes to ROM space
                continue;
            }

            ram.insert(
                target_pma,
                Word::new(CdrCode::Next, DataType::Fixnum, val),
            );
        }

        self.dma_byte_count = self.dma_byte_count.saturating_sub(actual_bytes as u32);
        self.data_fifo.drain(0..actual_bytes);
        actual_bytes
    }
```

### 3.4 Blueprint for `crates/xl1200-emu/src/hw/mod.rs`

In `HardwareManager::write_word`:
```rust
            MERLIN_SCSI_DMA_ADDR => {
                let mut scsi = self.scsi.borrow_mut();
                scsi.dma_byte_count = word.data();
                if scsi.dma_byte_count > 0 && !scsi.data_fifo.is_empty() {
                    let dest = Address(scsi.dma_buffer_addr);
                    let pma_base = if dest.as_u32() >= Address::ZONE31_VMA_BASE {
                        dest.as_u32() & 0x07FF_FFFF
                    } else {
                        dest.as_u32()
                    };

                    if MerlinFramebuffer::contains_pma(pma_base) {
                        let bytes_to_copy = scsi.data_fifo.len().min(scsi.dma_byte_count as usize);
                        let words_to_copy = bytes_to_copy / 4;
                        let actual_bytes = words_to_copy * 4;
                        let mut fb = self.framebuffer.borrow_mut();

                        for i in 0..words_to_copy {
                            let offset = i * 4;
                            let b0 = scsi.data_fifo[offset] as u32;
                            let b1 = scsi.data_fifo[offset + 1] as u32;
                            let b2 = scsi.data_fifo[offset + 2] as u32;
                            let b3 = scsi.data_fifo[offset + 3] as u32;
                            let val = (b0 << 24) | (b1 << 16) | (b2 << 8) | b3;

                            let target_pma = pma_base + (i as u32);
                            fb.write_word_pma(target_pma, Word::new(CdrCode::Next, DataType::Fixnum, val));
                        }

                        scsi.dma_byte_count = scsi.dma_byte_count.saturating_sub(actual_bytes as u32);
                        scsi.data_fifo.drain(0..actual_bytes);
                    } else {
                        scsi.transfer_dma_to_memory(ram, dest);
                    }
                }
                true
            }
```

---

## 4. Test Suite Audit & Remediation Impact Analysis

| Test File | Test Name | Pre-Remediation Behavior | Post-Remediation Required Assertion |
|---|---|---|---|
| `m4_adversarial_challenger1_tests.rs` | `test_challenge1_octal_literal_underflow_typo_in_zone31_check` | Asserted `resolved_zone4 == Address(0)` (defect proof) | Update to assert `resolved_zone4 == Address(0x2000_0000)` |
| `m4_adversarial_challenger1_tests.rs` | `test_challenge1_ram_512k_boundary_false_positive_remapping` | Asserted `ram_512k == BOOT_ROM_START` (defect proof) | Update to assert `ram_512k == Address(0x0008_0000)` and `ram_1m == Address(0x0010_0000)` |
| `m4_adversarial_challenger1_tests.rs` | `test_challenge1_zone31_pma_aliasing_and_shadowing` | Asserted `vma_pma_collision == BOOT_ROM_START` (defect proof) | Update to assert `vma_pma_collision == Address(0x00F8_0000)` |
| `m4_adversarial_challenger1_tests.rs` | `test_challenge4_ram_transparency_stale_read_on_zone31_after_pma_write` | Asserted `vma_read.data() == 0x1111_1111` (stale read) | Update to assert `vma_read.data() == 0x2222_2222` (immediate visibility) |
| `m4_adversarial_challenger1_tests.rs` | `test_challenge4_ram_transparency_scsi_dma_to_zone31_read_desync` | Asserted `vma_word0.data() == 0` (DMA invisible) | Update to assert `vma_word0.data() == 0xCAFE_0000` (DMA visible) |
| `m4_adversarial_challenger1_tests.rs` | `test_challenge4_ram_transparency_dual_key_memory_inflation` | Asserted `bus.ram.len() == 20` (dual keys) | Update to assert `bus.ram.len() == 10` (strictly unified single key) |
| `m4_challenger2_stress_tests.rs` | `test_c2_scsi_cdb_read10_lba_overflow_boundary` | Panicked on `start_lba + i` | Executes safely without panic; prints success message |
| `m4_challenger2_stress_tests.rs` | `test_c2_scsi_dma_destination_in_boot_rom_space_audit` | Asserted DMA wrote to RAM at Boot ROM | Update to assert DMA does not overwrite Boot ROM |
| `m4_challenger2_stress_tests.rs` | `test_c2_scsi_dma_destination_in_framebuffer_pma_audit` | Asserted DMA bypassed framebuffer memory | Update to assert `fb_byte == 0xFF` and `bus_read.data() == 0xFFFF_FFFF` |
| `m4_challenger2_stress_tests.rs` | `test_c2_scsi_dma_zone31_vma_destination_coherence` | Logged PMA read desync | Assert `pma_read.data() == 0x3333_3333` and `vma_read.data() == 0x3333_3333` |
| `m3_challenger2_tests.rs` | `test_c2_hw_domino_zone31_vma_truncation_vulnerability` | Line 964 asserted `bus.ram.get(&0xFA00_0000)` | Check `bus.read_word(vma_domino).data() == 0xDEAD_BEEF` or `bus.ram.get(&normalized).unwrap().data() == 0xDEAD_BEEF` |

---

## 5. Verification Plan

When the remediations are applied by the worker agent:

1. **Compilation Check**:
   ```bash
   nix develop --command cargo check --workspace
   ```
2. **Adversarial Test Verification**:
   ```bash
   nix develop --command cargo test -p xl1200-emu --test m4_adversarial_challenger1_tests
   nix develop --command cargo test -p xl1200-emu --test m4_challenger2_stress_tests
   ```
3. **Full Workspace Regression Run**:
   ```bash
   nix develop --command cargo test --workspace
   ```
   All 430+ unit, combination, scenario, and stress tests must compile cleanly and pass with 100% success.
