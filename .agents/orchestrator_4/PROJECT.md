# Project: Ivory Macroinstruction Coverage & PHT Translation Testbench

## Architecture
This project extension implements full Ivory CPU macroinstruction set coverage (73 remaining opcodes across 8 functional groups) in `crates/xl1200-emu/src/cpu.rs` and `crates/xl1200-emu/src/subprimitives/`, and integrates Page Hash Table (PHT) virtual address translation in `crates/xl1200-emu/src/bus.rs` and `cpu.rs` with an isolated hardware bring-up synthetic diagnostic testbench in `crates/xl1200-emu/tests/pht_translation_testbench.rs`:
- **Macroinstruction Execution Engine (`crates/xl1200-emu/src/cpu.rs`)**:
  Dispatches and executes all canonical Ivory opcodes per OpenGenera 2.0 `opdef.lisp.~103~` and VLM reference implementation (`linux-vlm/alpha-emulator/`).
- **Subprimitives & ALU Library (`crates/xl1200-emu/src/subprimitives/`)**:
  Provides specialized logic, bitfield extraction/deposit, 64-bit type mask checking, bignum step operations, double float arithmetic, and BAR streaming register manipulations.
- **PHT Virtual Memory Management (`crates/xl1200-emu/src/pht.rs`, `crates/xl1200-emu/src/bus.rs`)**:
  Translates virtual addresses in Zone 2 (`0x1000_0000` .. `0x17FF_FFFF`) to physical RAM page numbers (PPN) using the authentic 26-bit hashbox and collision chain resolution. Synchronizes PHT base (`0o1007`) and mask (`0o1010`) registers on internal register writes.
- **Synthetic Diagnostic Bring-Up Testbench (`crates/xl1200-emu/tests/pht_translation_testbench.rs`)**:
  Guest CPU test program verifying PHT programming, bidirectional data coherence between Zone 31 physical RAM and Zone 2 virtual memory, and `PageNotResident` fault handling.

## Feature Inventory
| # | Feature | Description | Milestone | Source |
|---|---------|-------------|-----------|--------|
| 1 | Logic & Bitwise Ops | `ROT` (0o220), `LSH` (0o221), `ALU` (0o214) | M6 | Survey Miner G1-G4 |
| 2 | Field & Tag Ops | `TAG` (0o12), `SET_TAG` (0o327), `DEREFERENCE` (0o13) | M6 | Survey Miner G1-G4 |
| 3 | CDR Code Manipulation | `MERGE_CDR_NO_POP` (0o342), `SET_CDR_CODE_1` (0o146), `SET_CDR_CODE_2` (0o147) | M6 | Survey Miner G1-G4 |
| 4 | Memory Store Conditional | `STORE_CONDITIONAL` (0o233) atomic test-and-set | M6 | Survey Miner G1-G4 |
| 5 | Type Predicates & Loops | `TYPE_MEMBER_0..7` (0o40..0o47), `UNSIGNED_LESSP` (0o331, 0o335), `LOOP_INCREMENT_TOS_LESS_THAN` (0o375), `LOOP_DECREMENT_TOS` (0o175) | M6 | Survey Miner G1-G4 |
| 6 | List, Search & Logic Variables | `RGETF` (0o225), `MEMBER` (0o226), `ASSOC` (0o227), `UNIFY` (0o237), `LOGIC_TAIL_TEST` (0o14), `PUSH_GLOBAL_LOGIC_VARIABLE` (0o55), `PUSH_LOCAL_LOGIC_VARIABLES` (0o103) | M6 | Survey Miner G1-G4 |
| 7 | Physical Word Bitfield Ops | `P_LDB` (0o172), `P_TAG_LDB` (0o173), `P_DPB` (0o372), `P_TAG_DPB` (0o373) | M6 | Survey Miner G5-G8 |
| 8 | Streaming BAR Block Ops | `BLOCK_0..3_READ` (0o120..0o123), `BLOCK_0..3_READ_SHIFT` (0o124..0o127), `BLOCK_0..3_READ_TEST` (0o130..0o133), `BLOCK_0..3_READ_ALU` (0o160..0o163), `BLOCK_0..3_WRITE` (0o30..0o33) | M7 | Survey Miner G1-G4 |
| 9 | Stack & Memory Block Allocation | `STACK_BLT` (0o224), `STACK_BLT_ADDRESS` (0o352), `ALLOCATE_LIST_BLOCK` (0o311), `ALLOCATE_STRUCTURE_BLOCK` (0o315) | M7 | Survey Miner G1-G4 |
| 10 | Instance Variables & CLOS | `PUSH/POP/MOVEM_INSTANCE_VARIABLE` (0o110, 0o320, 0o321), ordered variants (0o112, 0o322, 0o323), address variants (0o111, 0o113), `INSTANCE_REF` (0o324), `INSTANCE_SET` (0o325), `INSTANCE_LOC` (0o326) | M7 | Survey Miner G5-G8 |
| 11 | Bignum & Double Float Arithmetic | `ADD_BIGNUM_STEP` (0o304), `SUB_BIGNUM_STEP` (0o305), `MULTIPLY_BIGNUM_STEP` (0o306), `DIVIDE_BIGNUM_STEP` (0o307), `LSHC_BIGNUM_STEP` (0o223), `MULTIPLY_DOUBLE` (0o222), `DOUBLE_FLOAT_OP` (0o16) | M7 | Survey Miner G5-G8 |
| 12 | Function Calling & Non-Local Exits | `TAKE_VALUES` (0o106), `LOCATE_LOCALS` (0o50), `CATCH_OPEN` (0o376), `CATCH_CLOSE` (0o51), `GENERIC_DISPATCH` (0o52), `MESSAGE_DISPATCH` (0o53) | M7 | Survey Miner G5-G8 |
| 13 | PHT MMU Virtual Translation Hookup | Synchronize `bus.pht` on `0o1007`/`0o1010` write; route `MEMORY_READ`/`WRITE` through `read_virtual_word`/`write_virtual_word` | M8 | Survey Explorer PHT |
| 14 | PHT Bring-Up Synthetic Diagnostic | Diagnostic test program in `crates/xl1200-emu/tests/pht_translation_testbench.rs` testing Zone 2 to Zone 31 physical RAM translation, bidirectional coherence, and `PageNotResident` fault | M8 | Survey Explorer PHT |
| 15 | Extended Instruction Test Suite | Comprehensive unit tests in `crates/xl1200-emu/tests/extended_instruction_tests.rs` covering all 8 groups | M9 | Original Request |
| 16 | Full Workspace Regression Pass | `nix develop --command cargo test --workspace` clean pass with zero warnings | M9 | Original Request |

## Milestones
| # | Name | Scope | Dependencies | Status |
|---|------|-------|-------------|--------|
| M6 | Macroinstructions Core (Groups 1, 3, 4, 8) | Logic, bitwise, field, predicates, loops, list/logic variables, physical word ops in `cpu.rs` & `subprimitives/` | none | IN_PROGRESS |
| M7 | Macroinstructions Advanced (Groups 2, 5, 6, 7) | Streaming BAR block ops, stack BLT, instance variables, bignum/double float, function calling & non-local exits | M6 | PLANNED |
| M8 | PHT MMU Translation & Bring-Up Testbench (R2) | Hook up `bus.pht` in `cpu.rs`/`bus.rs`, build `pht_translation_testbench.rs` | none | PLANNED |
| M9 | Comprehensive Verification & Final Audit | `extended_instruction_tests.rs`, workspace test suite, adversarial tests, forensic audit | M6, M7, M8 | PLANNED |

## Interface Contracts
### CPU Execution Engine ↔ Subprimitives
- `AluSubprimitives::rot(val: u32, count: i32) -> u32`: Circular 32-bit left rotation by `count & 0x1F`.
- `AluSubprimitives::lsh(val: u32, count: i32) -> u32`: Logical shift. Positive count shifts left; negative shifts right (zero fill). Magnitude $\ge 32$ returns 0.
- `AluSubprimitives::type_member(tag: DataType, mask: u64) -> bool`: Checks `((mask >> (tag as u8)) & 1) != 0`.
- `AluSubprimitives::add_bignum_step(a: u32, b: u32, carry: u32) -> (u32, u32)`: 32-bit unsigned addition returning `(sum, new_carry)`.
- `AluSubprimitives::sub_bignum_step(a: u32, b: u32, borrow: u32) -> (u32, u32)`: 32-bit unsigned subtraction returning `(diff, new_borrow)`.
- `AluSubprimitives::mul_bignum_step(a: u32, b: u32) -> (u32, u32)`: 32x32 unsigned multiplication returning `(low, high)`.
- `AluSubprimitives::div_bignum_step(high: u32, low: u32, divisor: u32) -> (u32, u32)`: 64-bit unsigned division returning `(quotient, remainder)`.

### CPU ↔ Bus Virtual Memory (PHT)
- `bus.translate_vma(vma: Address) -> Result<Address, PhtError>`:
  Translates Zone 2 virtual address to physical address in 8MW physical RAM using active `bus.pht`.
- `bus.read_virtual_word(vma: Address) -> Result<Word, String>`:
  Reads word from virtual address, translating via PHT if in Zone 2.
- `bus.write_virtual_word(vma: Address, val: Word) -> Result<(), String>`:
  Writes word to virtual address, translating via PHT if in Zone 2.

## Code Layout
- `crates/ivory-core/src/instruction.rs`: Opcode constants, opcode metadata, and branch instruction predicates.
- `crates/xl1200-emu/src/subprimitives/`:
  - `mod.rs`: Subprimitive exports and interfaces.
  - `alu.rs`: ALU logic, bit manipulation (`rot`, `lsh`), bignum step operations, double float operations.
  - `memory.rs`: BAR streaming block operations, stack BLT, physical word bitfield operations.
- `crates/xl1200-emu/src/cpu.rs`: `IvoryCpu::execute_instruction` dispatch table and execution semantics.
- `crates/xl1200-emu/src/registers.rs`: Internal registers (`PHT_BASE`, `PHT_MASK`).
- `crates/xl1200-emu/src/bus.rs`: Bus routing, virtual address translation, memory mapping.
- `crates/xl1200-emu/src/pht.rs`: Page Hash Table engine, hashbox calculation, collision resolution.
- `crates/xl1200-emu/tests/pht_translation_testbench.rs`: R2 synthetic bring-up testbench.
- `crates/xl1200-emu/tests/extended_instruction_tests.rs`: Comprehensive unit test suite for all 8 groups.
