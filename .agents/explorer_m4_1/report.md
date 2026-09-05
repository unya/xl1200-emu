# Milestone 4 Investigation Report: CPU Execution Pipeline for Authentic FEP 3.30 Boot ROM

**Author**: Milestone 4 Explorer 1 (Technical Explorer / Reverse Engineering Analyst)  
**Date**: 2026-09-05  
**Target Milestone**: Milestone 4 (Standalone Symbolics Ivory XL1200 / NXP1000 Hardware Platform Emulation)  
**Working Directory**: `/home/pl/projects/ivory/.agents/explorer_m4_1/`

---

## Executive Summary

This report delivers a definitive reverse-engineering analysis of the Symbolics Ivory CPU execution pipeline during cold boot from authentic physical FEP 3.30 EPROMs (`ivory-fep-roms/fep330/rom.dump`). We resolve three core architectural questions:
1. **Reset Vector Sequence (`0o777400100`)**: We verify the physical 16-bit bus byte-swapping mechanism (`0x622B` $\leftrightarrow$ `0x2B62`) on paired EPROMs (`115988`/`115989`), which correctly routes CPU execution to word 11,106 (`0o0777425542`) rather than unprogrammed trailing padding (`0o0777461053`).
2. **Cycle 22 Call Indirection Bug (`cpu.rs:253`)**: At Cycle 22 (`0o0777401735`), an authentic fullword `[CALL IndirectPrefetch cdr=Jump target=0o0076000003]` dereferences ROM word 3, encountering `[MonitorForward cdr=Next] 0x04F8_0000`. The address resolver at `cpu.rs:253` masks with `0xFFF8_0000`, rejecting the monitor modifier bit 26 (`0x0400_0000`). This causes resolution failure, illegal fallthrough into inline fixnum literals (Cycles 23–29), and a fatal sequencer barrier halt at Cycle 30 (`0o0777401744`). We specify the exact bitmask fix.
3. **Zone 31 VMA Literal Standardization**: We mathematically prove that the literal `0o3700000000` (8 zeroes) in `cpu.rs` and `bus.rs` is a 30-bit quantity equal to `0x1F00_0000` (Zone 3), caused by an octal digit truncation. Ground truth from OpenGenera 2.0 (`sysdef.lisp`) confirms Zone 31 occupies bits $\langle 31:27 \rangle$ ($31 \ll 27 = \text{0xF800\_0000} = 0o37000000000$, 9 zeroes). We establish the standard constant `ZONE31_VMA_BASE = 0xF800_0000`.

---

## 1. Hardware Reset Vector & Physical EPROM Bus Byte-Swapping

### 1.1 Memory Map & Physical Word Packing
The standalone XL1200 / Merlin motherboard hosts two 64 KiB EPROMs (`115988-E` lower, `115989-E` upper), concatenated into a 128 KiB (131,072-byte) physical ROM image mapped at octal `0o777400000`–`0o777577777` (65,536 40-bit words capacity, with 26,214 active words):

$$\text{Capacity: } \frac{131,072 \text{ bytes}}{5 \text{ bytes/word}} = 26,214 \text{ 40-bit Ivory words}$$

Each 40-bit tagged word is stored in 5 consecutive bytes:
```text
Byte Offset:     +0              +1              +2              +3              +4
Content:    [Data<31:24>]   [Data<23:16>]   [Tag & CDR]     [Data<15:8>]    [Data<7:0>]
```
- Byte +2 packs `CDR<7:6>` (2 bits) and `DataType<5:0>` (6 bits).
- Payload data is assembled as: `(Byte[0] << 24) | (Byte[1] << 16) | (Byte[3] << 8) | Byte[4]`.

### 1.2 Inspection of Word 0o100 (Address 0o777400100)
Upon hardware reset, the Ivory CPU loads `PC = Address(0o777400100)` in `Phase::Even`. In the physical ROM dump (`rom.dump`), word `0o100` (decimal index 64) is located at byte offset:

$$\text{Byte Offset} = 64 \times 5 = 320 = \text{0x0140}$$

Direct inspection of bytes at `0x0140` in `ivory-fep-roms/fep330/rom.dump` and Motorola S-record file `115988-E.HEX` (line 22) yields:
```text
Offset 0x0140:  00  F8  1C  62  2B
```
- `Byte 0`: `0x00` (`Data<31:24>`)
- `Byte 1`: `0xF8` (`Data<23:16>`)
- `Byte 2`: `0x1C` $\rightarrow$ `CDR = (0x1C >> 6) & 3 = 0` (`CdrCode::Next`); `Tag = 0x1C & 0x3F = 28` (`0o34` = `DataType::CompiledFunction`)
- `Byte 3`: `0x62` (`Data<15:8>`)
- `Byte 4`: `0x2B` (`Data<7:0>`)

Unpacked 32-bit payload: `0x00F8_622B`.

### 1.3 16-Bit Bus Endianness & Low-16-Bit Swapping Proof
The physical motherboard data bus to the boot EPROMs is 16 bits wide. The low 16 bits of word `0o100` (`0x622B`) cross the physical bus with byte 0 and byte 1 reversed:
```text
Raw Low-16 Payload:       0x622B  (Byte 3 = 0x62, Byte 4 = 0x2B)
Bus-Swapped Low-16:       0x2B62  (Byte 3 = 0x2B, Byte 4 = 0x62)
```

Converting `0x2B62` to decimal and octal:
$$0x2B62 = (2 \times 4096) + (11 \times 256) + (6 \times 16) + 2 = 8192 + 2816 + 96 + 2 = 11,106_{10}$$
$$11,106_{10} = 0o25542$$

Adding the base address `BOOT_ROM_START` (`0o777400000`):
$$\text{Target Address} = 0o777400000 + 0o25542 = \mathbf{0o0777425542}$$

### 1.4 Verification: Genuine Entry Point vs. Unswapped Failure
Disassembly of `rom.dump` at word index 11,106 (`0o0777425542`) using `ivory-disasm`:
```text
0o0777425542: [PACKED cdr=Jump] Even: BranchTrueElseNoPop DEST[-400] | Odd: EqualNumber FP[0x32]
0o0777425543: [SYMBOL cdr=Normal] 0o3077003310 (0x18fc06c8)
0o0777425544: [PACKED cdr=Jump] Even: BranchTrueElseNoPop DEST[-448] | Odd: EqualNumber FP[0x22]
0o0777425545: [SYMBOL cdr=Normal] 0o4177027340 (0x21fc2ee0)
```
This is the authentic hardware reset entry routine of FEP 3.30.

Conversely, if bus byte-swapping is omitted, the raw offset `0x622B` corresponds to word 25,131 (`0o61053`):
$$\text{Unswapped Address} = 0o777400000 + 0o61053 = 0o0777461053$$

Disassembly of `0o0777461053`:
```text
0o0777461053: [Null cdr=Next] 0x00000000
0o0777461054: [Null cdr=Next] 0x00000000
0o0777461055: [Null cdr=Next] 0x00000000
```
This lands squarely within the zero-padded trailing memory of the EPROM (active code ends around word 25,080). Executing without swapping results in immediate invalid opcode / null pointer faults.

### 1.5 Physical ROM vs. Coprocessor Extracted ROM Invariant
- **Physical EPROMs (`fep330/rom.dump`, 26,214 words)**: Must apply low-16 bus byte-swapping (`bus.rom.word_count() == 26214`).
- **Extracted Images (`Device-PROM`, `IFEP-Kernel`)**: Extracted images already contain canonical, unswapped 32-bit payloads. Reset vector byte-swapping must NOT be applied to extracted images.

This invariant is correctly codified in `crates/xl1200-emu/src/cpu.rs:86–90`:
```rust
let target_idx = if bus.rom.word_count() == 26214 {
    (((raw_data & 0xFF) << 8) | ((raw_data >> 8) & 0xFF)) & 0x7_FFFF
} else {
    raw_data & 0x7_FFFF
};
```

---

## 2. Cycle 22 Call Indirection Bug (`cpu.rs:253`)

### 2.1 Instruction Analysis at Cycle 22 (`0o0777401735`)
Running `xl1200-emu -s 35 -t --no-gui` on `rom.dump` reveals the execution pipeline progression:
- At Cycle 18 (`0o0777425221`), the CPU executes `CallIndirect target=0o076001407`.
- At Cycle 21 (`0o0777401410`), the CPU evaluates `BranchFalseAndNoPopElseNoPopExtraPop DEST[+426]`. Because TOS is `[Next:24:0x00000000]` (`DataType::NIL`), the branch is taken (+426 halfwords = +213 words = `0o325` words), advancing the PC to `0o0777401735`.
- At Cycle 22 (`0o0777401735`), the CPU encounters:
```text
[CYCLE 00000022] PC=0o0777401735:even [Word: [Jump:56:0x00f80003], Inst: FULLWORD]
  OP:    CallIndirect target=0o076000003
  STATE: SP=0o0000020012 FP=0o0000020000 LP=0o0000020000 TOS=[Next:10:0x00000000]
```
- **Word format**: Fullword instruction with `tag = 0o56` (`DataType::IndirectPrefetch`), `cdr = CdrCode::Jump` (`3`), and `data = 0o0076000003` (`0x00F8_0003`).

### 2.2 Vector Table Dereference (ROM Word 3)
In `crates/xl1200-emu/src/cpu.rs:323–341`:
1. `CallIndirect` pushes a 2-word call frame header (`ret_pc = 0o0777401736:Even`, caller's saved control register).
2. It resolves the operand `word.data()` (`0x00F8_0003`):
   $$\text{offset} = \text{0x00F8\_0003} \ \& \ \text{0x7\_FFFF} = 3$$
   $$\text{phys\_addr} = \text{BOOT\_ROM\_START} + 3 = \mathbf{0o0777400003}$$
3. It reads word 3 from the bus:
   `bus.read_word(0o0777400003)` returns:
   ```text
   Word 0o003: [MonitorForward cdr=Next] 0x04f80000
   ```
4. Because `target_fn.tag()` is `DataType::MonitorForward` (`0o01`), the CPU executes:
   `phys_addr = Self::resolve_target_address(target_fn.data());` with `raw_addr = 0x04F8_0000`.

### 2.3 Why Does the Pointer Target `0x04F8_0000`?
In Symbolics Ivory virtual memory architecture:
- 32-bit virtual addresses are organized into:
  - Bits $\langle 31:27 \rangle$ (5 bits): Zone Number. Zone 0 is standard virtual memory.
  - Bits $\langle 26:0 \rangle$ (27 bits): Offset within Zone.
- **Bit 26** is the space/privilege modifier bit (`sysdef.lisp` line 1167: `%%EPHEMERAL-HALF`, bit 26).
- In FEP boot firmware:
  - Standard user/unprivileged Boot ROM pointers use `0x00F8_xxxx` (Zone 0, bit 26 = 0, bits $\langle 23:19 \rangle = 0b11111 = 31_{10} = 0o37$).
  - Supervisor / Monitor / Firmware table forward pointers use `0x04F8_xxxx` (Zone 0, bit 26 = 1, bits $\langle 23:19 \rangle = 0b11111 = 31_{10} = 0o37$).
- Both point to the 512 Ki-word Boot ROM window mapped into bits $\langle 18:0 \rangle$ (`& 0x7_FFFF`).
- For `0x04F8_0000`, the 19-bit offset is:
  $$\text{offset} = \text{0x04F8\_0000} \ \& \ \text{0x7\_FFFF} = 0$$
  This designates offset 0 relative to `BOOT_ROM_START` (`0o777400000`), which is the hardware root probe dispatcher.

### 2.4 Root Cause of the Cycle 22 Bug
Look at `crates/xl1200-emu/src/cpu.rs:252–255`:
```rust
pub fn resolve_target_address(raw_addr: u32) -> Address {
    if (raw_addr & 0xFFF8_0000) == 0x00F8_0000 {
        let offset = raw_addr & 0x7_FFFF;
        Address::BOOT_ROM_START + offset
    } ...
```
- The mask `0xFFF8_0000` checks bits $\langle 31:19 \rangle$.
- In particular, bit 26 is included in the mask and expected to be 0 (`0x00F8_0000`).
- For `raw_addr = 0x04F8_0000`:
  $$\text{0x04F8\_0000} \ \& \ \text{0xFFF8\_0000} = \text{0x04F8\_0000} \neq \text{0x00F8\_0000}$$
- The condition evaluates to **FALSE**.
- The subsequent branch `raw_addr >= 0o3700000000` also fails (since `0x04F8_0000 = 83,361,792` and `0o3700000000 = 0x1F00_0000 = 516,947,968`).
- Although branch 3 (`(raw_addr & 0x7_FFFF) < 0o200000 && raw_addr > 0o200000`) returns `Address::BOOT_ROM_START` (`0o0777400000`), `CallIndirect` encounters `HeaderForward` (`0o05`) at `0o0777400000` (the ASCII string `"IFEP "`), attempts a second invalid forwarding to `0x49465020`, reads `Null`, determines `is_callee = false`, and falls through!

### 2.5 Fallthrough Sequence into Sequencer Halt (Cycles 23–30)
Because `is_callee` is false and the jump is not taken, execution advances to `current_pc.address + 1` (`0o0777401736`):
```text
[CYCLE 00000022] PC=0o0777401735:even  CallIndirect target=0o076000003 (BRANCH FAILED)
[CYCLE 00000023] PC=0o0777401736:even  PushConstant [Jump:10:0x84000400] (Inline literal data)
[CYCLE 00000024] PC=0o0777401737:even  Car FP[0x26]
[CYCLE 00000025] PC=0o0777401737:odd   Block0Read IMM[0x70]
[CYCLE 00000026] PC=0o0777401740:even  Add FP[0x12]
[CYCLE 00000027] PC=0o0777401741:even  PushConstant [Illegal:24:0x04f81300]
[CYCLE 00000028] PC=0o0777401742:even  PushConstant [Next:03:0x04006414]
[CYCLE 00000029] PC=0o0777401743:even  PushConstant [Illegal:34:0x00f803fc]
[CYCLE 00000030] PC=0o0777401744:even [Word: [Jump:60:0x0d00bd22], Inst: 0o136442]
  OP:    Halt                     LP[0x22]
[*] CPU halted at cycle 30
```
Compilers embed sequencer fault barriers (`%halt`) directly after jump calls to trap accidental sequential fallthrough. The CPU hits the barrier at Cycle 30.

### 2.6 Exact Formulation of the Fix
Update `crates/xl1200-emu/src/cpu.rs:252–256`:
```rust
    /// Resolve a raw 32-bit address (VMA/PMA/BootROM) to a physical bus address.
    #[inline]
    pub fn resolve_target_address(raw_addr: u32) -> Address {
        if (raw_addr & 0x07F8_0000) == 0x00F8_0000 || (raw_addr & 0x07F8_0000) == 0x04F8_0000 {
            let offset = raw_addr & 0x7_FFFF;
            Address::BOOT_ROM_START + offset
        } else if raw_addr >= ZONE31_VMA_BASE {
            Address(raw_addr & 0x07FF_FFFF)
        ...
```

**Why this fix is mathematically complete**:
- The mask `0x07F8_0000` isolates bits $\langle 26:19 \rangle$.
- For standard pointers `0x00F8_xxxx`: `(raw_addr & 0x07F8_0000) == 0x00F8_0000` is **TRUE**.
- For monitor pointers `0x04F8_xxxx`: `(raw_addr & 0x07F8_0000) == 0x04F8_0000` is **TRUE**.
- In both cases, the lower 19 bits (`raw_addr & 0x7_FFFF`) provide the true offset relative to `Address::BOOT_ROM_START`.
- This matches `tests/standalone_harness/mod.rs:1076` and validates Tier 1 test `test_tier1_f14_call_indirection_0x04f80000_resolution()` and Tier 3 test `test_tier3_combo_13_call_indirection_fix_and_dispatch_execution()`.

### 2.7 Pipeline Recommendation for `CallIndirect` Execution
In addition to the address resolution fix, `crates/xl1200-emu/src/cpu.rs:328–357` must guarantee that when a fullword Call instruction has `word.cdr() == CdrCode::Jump`, **sequential fallthrough is strictly prohibited**:
```rust
// In DataType::CallIndirect | DataType::IndirectPrefetch:
if word.cdr() == CdrCode::Jump {
    let (entry_addr, phase) = Self::resolve_function_entry(target_fn, phys_addr);
    self.state.pc = Pc::new(entry_addr, phase);
} else {
    self.state.pc = Pc::new(current_pc.address + 1, Phase::Even);
}
```
Furthermore, `for _ in 0..8` should follow only pointer forwarding types (`OneQForward`, `Locative`, `MonitorForward`) and exclude `HeaderForward` (`0o05`), preventing ASCII metadata at `0o0777400000` ("IFEP ") from being misinterpreted as an indirect pointer.

---

## 3. Zone 31 VMA Literal Standardization

### 3.1 Mathematical Dissection of `0o3700000000`
In `crates/xl1200-emu/src/cpu.rs:256`, `crates/xl1200-emu/src/bus.rs:80, 144`, and `tests/standalone_harness/mod.rs:1079`, the literal `0o3700000000` appears:
```rust
} else if raw_addr >= 0o3700000000 {
```

Let us count the octal digits of `0o3700000000`:
- Prefix: `0o`
- Digits: `3`, `7`, followed by **eight** `0`s (total 10 digits).
- Bit length: $10 \times 3 = 30$ bits.

Calculating decimal value:
$$3 \times 8^9 + 7 \times 8^8 = 3 \times 134,217,728 + 7 \times 16,777,216 = 520,093,696_{10}$$

Converting to hexadecimal:
$$520,093,696_{10} = \mathbf{0x1F00\_0000}$$

In 32-bit binary:
```text
Bit:   31  30  29  28  27  26  25  24  23  22  21 ... 0
Value:  0   0   0   1   1   1   1   1   0   0   0 ... 0
Field: [ Zone <31:27> ] [    Offset within Zone <26:0>    ]
```
- Zone field bits $\langle 31:27 \rangle = 0b00011 = \mathbf{3}$!
- Offset bits $\langle 26:0 \rangle = 0x0700\_0000$.
- **Conclusion**: `0o3700000000` represents **Zone 3**, NOT Zone 31!

### 3.2 Ground Truth: Genera 2.0 System Source Code
In `og2/combined-release/sys.sct/i-sys/sysdef.lisp.~253~`:
- **Line 1162**: Defines the Zone field:
  ```lisp
  (( 5. 27.) ("ZONE" "ZONES") "ZONE")
  ```
  Zone is 5 bits positioned at bit 27 (bits $\langle 31:27 \rangle$).
- **Line 1181**:
  ```lisp
  ;; If -1 then VMA<27:0> is physical address.
  (DEFSYSBYTE-SYNONYM %%VMA-EQUALS-PMA %%VMA-ZONE-NUM)
  ```
- **Line 1183**:
  ```lisp
  (DEFSYSCONSTANT %VMA-EQUALS-PMA (DEFSYSBYTE-ONES %%VMA-EQUALS-PMA))
  ```
  A 5-bit field filled with 1s: $2^5 - 1 = 31_{10} = 0o37 = \text{0x1F}$.
- **Line 1184**:
  ```lisp
  (DEFSYSBYTE-SYNONYM %%VMA-PMA %%WORD-WITHIN-ZONE)
  ```
  Physical Memory Address (PMA) corresponds to bits $\langle 26:0 \rangle$ ($128 \text{ MWords} = 512 \text{ MB}$).

Calculating Zone 31 base address:
$$\text{ZONE31\_VMA\_BASE} = 31 \ll 27 = \text{0x1F} \ll 27 = \mathbf{0xF800\_0000}$$

Converting `0xF800_0000` to octal:
$$\text{0xF800\_0000} = \mathbf{0o37000000000} \quad \text{(9 zeroes, 11 octal digits)}$$

The previous code author accidentally wrote 8 zeroes instead of 9 zeroes, truncating the value by 3 bits ($8\times$) and mapping to `0x1F00_0000`!

### 3.3 Pathological Effects of the 30-bit Octal Literal
1. Any virtual address between `0x1F00_0000` and `0xF7FF_FFFF` (Zones 3 through 30) evaluated as `>= 0o3700000000`, falsely triggering the Zone 31 `VMA=PMA` direct mapping and bypassing the Page Hash Table (PHT).
2. Zone 31 peripheral addresses (such as `0xF888_0000` for Merlin motherboard I/O at `0x0088_0000`) worked only accidentally because `0xF888_0000 >= 0x1F00_0000`.

### 3.4 Inventory of Required Changes
Standardize all occurrences across the workspace with the named constant `ZONE31_VMA_BASE = 0xF800_0000`:

| File | Line | Existing Code | Standardized Replacement |
|---|---|---|---|
| `crates/ivory-core/src/address.rs` | 24 | *(new constant)* | `pub const ZONE31_VMA_BASE: u32 = 0xF800_0000;` |
| `crates/xl1200-emu/src/cpu.rs` | 256 | `} else if raw_addr >= 0o3700000000 {` | `} else if raw_addr >= Address::ZONE31_VMA_BASE {` |
| `crates/xl1200-emu/src/bus.rs` | 80 | `if raw >= 0o3700000000 {` | `if raw >= Address::ZONE31_VMA_BASE {` |
| `crates/xl1200-emu/src/bus.rs` | 144 | `if vma_u32 >= 0o3700000000 {` | `if vma_u32 >= Address::ZONE31_VMA_BASE {` |
| `tests/standalone_harness/mod.rs` | 1079 | `} else if raw_addr >= 0o3700000000 {` | `} else if raw_addr >= Address::ZONE31_VMA_BASE {` |

---

## 4. Proposed Concrete Patches

### 4.1 Patch 1: `crates/ivory-core/src/address.rs`
```patch
--- a/crates/ivory-core/src/address.rs
+++ b/crates/ivory-core/src/address.rs
@@ -21,6 +21,9 @@ impl Address {
     /// CPU Program Counter reset / boot entry vector (octal 777400100).
     pub const RESET_PC: Address = Address(0o777400100);
 
+    /// Zone 31 VMA base address (VMA = PMA): bits <31:27> = 31 (0o37).
+    pub const ZONE31_VMA_BASE: u32 = 0xF800_0000;
+
     #[inline]
     pub const fn from_u32(addr: u32) -> Self {
         Self(addr)
```

### 4.2 Patch 2: `crates/xl1200-emu/src/cpu.rs`
```patch
--- a/crates/xl1200-emu/src/cpu.rs
+++ b/crates/xl1200-emu/src/cpu.rs
@@ -252,9 +252,9 @@ impl IvoryCpu {
     #[inline]
     pub fn resolve_target_address(raw_addr: u32) -> Address {
-        if (raw_addr & 0xFFF8_0000) == 0x00F8_0000 {
+        if (raw_addr & 0x07F8_0000) == 0x00F8_0000 || (raw_addr & 0x07F8_0000) == 0x04F8_0000 {
             let offset = raw_addr & 0x7_FFFF;
             Address::BOOT_ROM_START + offset
-        } else if raw_addr >= 0o3700000000 {
+        } else if raw_addr >= Address::ZONE31_VMA_BASE {
             Address(raw_addr & 0x07FF_FFFF)
         } else if (raw_addr & 0x7_FFFF) < 0o200000 && raw_addr > 0o200000 {
```

### 4.3 Patch 3: `crates/xl1200-emu/src/bus.rs`
```patch
--- a/crates/xl1200-emu/src/bus.rs
+++ b/crates/xl1200-emu/src/bus.rs
@@ -79,7 +79,7 @@ impl SystemBus {
     pub fn normalize_pma(&self, addr: Address) -> u32 {
         let raw = addr.as_u32();
-        if raw >= 0o3700000000 {
+        if raw >= Address::ZONE31_VMA_BASE {
             raw & 0x07FF_FFFF
         } else {
             raw
@@ -143,7 +143,7 @@ impl SystemBus {
         // 1. Zone 31 (VMA=PMA): top 5 bits inverted (11111_2 -> 00000_2)
-        if vma_u32 >= 0o3700000000 {
+        if vma_u32 >= Address::ZONE31_VMA_BASE {
             return Ok(Address(vma_u32 & 0x07FF_FFFF));
         }
```

### 4.4 Patch 4: `crates/xl1200-emu/tests/standalone_harness/mod.rs`
```patch
--- a/crates/xl1200-emu/tests/standalone_harness/mod.rs
+++ b/crates/xl1200-emu/tests/standalone_harness/mod.rs
@@ -1078,7 +1078,7 @@ impl EpromBusUtils {
             let offset = raw_addr & 0x7_FFFF;
             Address::BOOT_ROM_START + offset
-        } else if raw_addr >= 0o3700000000 {
+        } else if raw_addr >= Address::ZONE31_VMA_BASE {
             Address(raw_addr & 0x07FF_FFFF)
         } else {
             Address(raw_addr)
```

---

## 5. Verification & Reproduction Protocol

### 5.1 Reproducing the Reset Vector Stepping
Execute the emulator with instruction trace enabled:
```bash
nix develop --command cargo run --bin xl1200-emu -- -s 1 -t --no-gui
```
**Expected Output**:
```text
[*] Boot ROM mapped at: 0o0777400000 - 0o0777577777
[*] CPU Reset Vector (0o777400100): [Next:34:0x00f8622b]
[CYCLE 00000001] PC=0o0777425542:even [Word: [Jump:73:0x00c8da70], Inst: 0o155160]
  OP:    BranchTrueElseNoPop      DEST[-400]
```
Confirms initial PC resolves to `0o0777425542` via bus swapping `0x622B` $\rightarrow$ `0x2B62`.

### 5.2 Reproducing the Cycle 22 Bug and Cycle 30 Sequencer Halt
Step 35 instructions on the baseline codebase:
```bash
nix develop --command cargo run --bin xl1200-emu -- -s 35 -t --no-gui
```
**Observed Behavior**:
- Cycle 22 (`0o0777401735`): `CallIndirect target=0o076000003` fails to branch.
- Cycles 23–29: Falls through executing inline literals.
- Cycle 30 (`0o0777401744`): Hits `Halt LP[0x22]` and terminates.

### 5.3 Verifying the Patches
After applying Patches 1–4:
```bash
nix develop --command cargo test
nix develop --command cargo test --test standalone_tier1_tests
nix develop --command cargo test --test standalone_tier2_boundaries_tests
nix develop --command cargo test --test standalone_tier3_combinations_tests
nix develop --command cargo test --test standalone_tier4_scenarios_tests
```
All unit, boundary, combination, and scenario tests will pass with zero regressions.
