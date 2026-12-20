---
trigger: model_decision
description: "Use when modifying, debugging, or testing the Ivory Rev 4/4A CPU, ISA opcodes, calling/closures, error traps, Weitek W3x64 FPA, or libivory_core.so/.dll hot-reload ABI and ELF/PE hygiene."
---

# Ivory Rev 4/4A CPU, ISA, FPA & Core Hot-Reload ABI

## 1. 40-Bit Tagged Word & Instruction Encoding
- **40-bit Tagged Words**: 2-bit CDR code `<39:38>`, 6-bit DTP tag `<37:32>`, 32-bit payload `<31:0>`.
- **Packed Halfwords vs. Fullwords**:
  - Tags `0o60..=0o77`: Packed halfword pairs — Even in `<17:0>`, Odd in `{tag<3:0>, data<31:18>}` (10-bit opcode `<17:8>`, 8-bit operand `<7:0>`).
  - Tags `0o50..=0o57`: Fullword Call Starters (`StartCall`: `CallCompiledEven`, `CallCompiledOdd`, `CallIndirect`, `CallGeneric`, and prefetch variants). They push the frame header, set `CONTINUATION` and `cr.call_started = 1`, and advance **sequentially** to `PC + 1` (Even) so arguments are pushed before `FinishCall` branches.
  - Tags `< 0o50` (`Fixnum`, `Symbol`, `Locative`, `NIL`, etc.): Inline constant push to TOS, advancing to `PC + 1` (Even).
- **Sequencing & `CDR-JUMP`**: `CdrCode::Jump` (`3`) indicates a single Even-only instruction or fullword; sequential execution advances directly to `PC + 1` (Even), skipping any Odd halfword metadata. `CdrCode::Nil` (`1`) marks non-executable function trailers.

## 2. Calling, Closures, Instance Variables, Logic Variables & Registers
- `FINISH_CALL_N` operand low byte encodes `(1 + nargs)`.
- `DTP_LEXICAL_CLOSURE` points to `[environment, compiled_function]`; `StartCall` pushes `environment` as an extra argument, sets `cr.extra_argument = 1`, and `FinishCall` aligns `new_fp = SP - nargs - (extra_arg ? 1 : 0)`.
- **BAR 33-bit Tag-Stripping**: `BAR0..BAR3` store only 33 bits (`{physical_bit, addr<31:0>}`) and always read back as `DTP_PHYSICAL_ADDRESS` (if physical) or `DTP_LOCATIVE` (otherwise), stripping tags such as `DTP_COMPILED_FUNCTION`.
- **Instruction-Fetch Transport Trap**: Fetching an instruction word (including fullword constants in compiled code) from any page with `PHT1.transport_trap == 1` whose word is a non-`DTP_NULL` pointer into condemned oldspace must raise `IVORY_TRAP_TRANSPORT` (`0o5106`, `fault_vma = pc_vma`).
- **CLOS Instance-Variable Opcodes (`0o110..0o113`, `0o320..0o323`)**: All 8 opcodes take the raw 8-bit `operand<7:0>` slot index **ignoring addressing-mode bits `<9:8>`** (CLOS writes non-3 mode bits). On a non-fixnum mapping-table entry, `OP_MOVEM_INSTANCE_VARIABLE` (`0o321`) must **pop `VAL` before** pushing the instruction-exception frame (`debugger/itrap.lisp:1340-1342` returns `(VALUES VAL)`).
- **`DTP_LOGIC_VARIABLE` (`0o44`) Table 13 Transform**: `DATA_READ` and `RAW_TRANSLATE` apply `A_XFRM` to rewrite `DTP_LOGIC_VARIABLE` → `DTP_EXTERNAL_VALUE_CELL_POINTER` (`0o04`, preserving CDR code); `HEADER_READ` traps. `PUSH_GLOBAL_LOGIC_VARIABLE` (`0o055`) allocates via `BAR-2` (writing `DTP_LOGIC_VARIABLE`, pushing `EVCP`, incrementing `BAR-2`).
- **Unified Ivory ALU & Block-ALU (`ivory_alu_{eval_op,eval_condition,commit_side_effects}`)**:
  - Never duplicate ALU/condition evaluation between `isa_arith.c` and `isa_sys.c`.
  - `%%ALU-ENABLE-LOAD-CIN` (`#o0013<24>`) has **no hidden carry latch**: adder-class ops (`function_class == 2`) write raw 32-bit carry-out directly into `#o0013<10>` (`function_bits<0>`) only when `enable_load_cin == 1`, strictly **after** trap checks and stack writes succeed (same deferred commit for `extension_reg` latch).
  - `OP_BLOCK_0..3_READ_ALU` takes `OP1 = mem[BAR]` and `OP2 = stack[ea]` (preserving `stack[ea]` CDR code, checking `DTP_FIXNUM` on both operands, trapping condition exceptions to `#o4160..#o4163` with `DTP_LOCATIVE(ea)`). ALU `BYTE` DPB uses wrapping `rotl32(UINT32_MAX >> (31 - s), r)`; `%ALU-CONDITION-EQ` (`010`) tests `(res == 0) && (op1.dtp == op2.dtp)`.
- **Loop Trap Continuation & Zero-Offset Self-Loops**: `OP_LOOP_DECREMENT_TOS` (`0o175`) and `OP_LOOP_INCREMENT_TOS_LESS_THAN` (`0o375`) pass the **loop branch target** (top of loop) as `cpu->continuation` on instruction-exception traps (`float.lisp:3184-3207`) and belong in `k_always_sets_pc` so `immed10 == 0` loops cleanly without advancing sequentially or raising `BRANCH-DOT-ERROR`.
- **Multi-Engine Lockstep Regression Testing (`step` / `portable` / `avx2_c` / `avx2` / `jit`)**: Whenever adding or fixing any Ivory ISA instruction, fast-path handler (`cpu.c`, `cpu_v3_avx2.c`, `cpu_zen4_loop.S`, `cpu_jit_x64*.c`), or trap/branch edge case, include a lockstep regression test in `emu/tests/test_cpu_core.c` that runs the identical initial CPU/stack/memory state through **every available execution engine** (`ivory_cpu_step`, `portable`, `avx2_c`, `avx2` ASM, and `jit` when supported by the host) and asserts identical resulting `PC`, `CONTINUATION`, `SP`, `FP`, `LP`, stack words, control/ALU/FPA registers, and trap frames across all tiers.
- **Disassembler Lockstep (`ivory_disasm.c` ↔ `tools/ivasm/`)**: Never change opcode immediate signedness or canonical formatting in `emu/src/ivory_disasm.c` without updating `tools/ivasm/src/arch/ivory/{opcodes,codec}.lisp` in the same commit (`make -C tools/ivasm test-golden-c` must stay `304/304`).
- **Clean-Room Diagnostic PROM & Parallel Lockstep Gate (`prom/diag/`, `test_diff_lockstep`)**:
  - Both `prom/diag/*.lisp` sources and the assembled `emu/tests/fixtures/diag-prom.dump` image are committed so Linux, Windows/Wine, and macOS CI run `test_diff_lockstep` without SBCL; after any edit to `prom/diag/*.lisp`, run `make -C prom diag check-diag` to keep the fixture byte-identical.
  - `test_diff_lockstep` also accepts `--rom <path> [--rom-hi <path>] --steps <N>` to lockstep arbitrary PROM images (`prom/build/custom-rom.dump`, `fep330/rom.dump`) across all host engine tiers with automatic COW-rewind single-step bisection.
- **`ivasm` / Ivory PROM Authoring Pitfalls**:
  - SP-relative offsets are signed `-254..0` (`(sp 0)` = TOS, `(sp -1)` = NOS). Inline fullword instructions must carry `:cdr :jump` so sequential PC advances to `vma + 1`; apply `CDR-NIL`/`CDR-NORMAL` on pushed values via `(set-cdr-code-1/2 (sp 0))`, and construct forwarding tags (`DTP-ONE-Q-FORWARD` `#o05`, `DTP-ELEMENT-FORWARD` `#o07`) via `(push-fixnum ...) (set-tag ...)`.
  - In FEP mode, `OP_HALT` traps through `fep-mode-trap-vector-address` whenever it holds a valid PC — clear the vector before `(halt)` to halt cleanly. `OP_SET_SP_TO_ADDRESS(-SAVE-TOS)` takes an address operand directly (e.g. `(sp -2)`), and `OP_BRANCH_*-AND-NO-POP-ELSE-NO-POP-EXTRA-POP` (`#o067`/`#o077`) pops `1` on both taken and not-taken.

## 3. Ivory Silicon Rev 4/4A Trap Microstates & Weitek WTL3164 FPA
- **Chip Revision**: Both Rev 4 and Rev 4A report `%REGISTER-CHIP-REVISION = 4` (Rev 3 added ALU condition extensions; Rev 4 added `%REGISTER-ADDRESS-MASK` and `%REGISTER-MICROSECOND-CLOCK`; VLM returns `5`) and share the identical 2048-entry Rev 4 `*TRAP-DISPATCH-TABLE*`.
- **Error Trap Microstates (`emu/include/ivory_hw.h`)**: Never pass raw `0U` or `(uint32_t)cycle` to `IVORY_TRAP_ERROR` (index `0` is `ILLEGAL-FULL-WORD-INSTRUCTION`). Always supply the exact verified `IVORY_REV4_USTATE_*` microstate constant (e.g. `IVORY_REV4_USTATE_MEMORY_DATA_ERROR = 0x0047` → `CLOS:SLOT-UNBOUND`, `0x0048` → byte-array word type check, `0x04C9` → `TRAP_ON_EXIT`).
- **Weitek WTL3164 FPA (`emu/src/fpa_w3x64.c`)**:
  - 32-bit integers are packed into `R0<52:21>` / `R1<52:21>` (`r0_hi = v >> 11`, `r0_lo = v << 21`; `#o400` reads `(r0_hi << 11) | (r0_lo >> 21)`), preserving integer state across `WITH-FLOATING-POINT-STATUS-SAVED` interrupts; single-precision writes clear `R0_LO = 0`.
  - Non-compare operations shift the internal status queue (`SR6 → SR10`, `SR5 → SR9`, `SR4 → SR8`) and clear `SR4`/`SR5`/`SR7`; compares leave `SR6`/`SR10` untouched and update only `SR11<5>` (`FPCN`).
  - All FPA reads return `DTP_FIXNUM` iff `SR11<7>` (`FPEX_TAKEN`) is set, `DTP_NULL` if busy, and `DTP_SINGLE_FLOAT` otherwise (compares return `0`/`1`). When `fp_coprocessor_present != 0`, fixnum `MULTIPLY` (`0o202` → FPA `0o374`) and single-float `+ - * /`, `UNARY-MINUS`, comparisons, and `ZEROP`/`MINUSP`/`PLUSP` route through the FPA.
  - Quiet NaN inputs on arithmetic and float-to-float conversions (`0440U`/`0450U`) raise `FPA_FLAG_NAN` only (not `FPA_FLAG_INV`, which is reserved for true invalid ops and ordered `<`/`>` compares); `SR2.UNF` follows Weitek after-rounding tininess (`WTL3167` p. 43).

## 4. `libivory_core.so` Hot-Reload ABI v6 & ELF Hygiene
- **Frozen state struct sizes**: Maintain `sizeof(IvoryCpu) == 4096U`, `sizeof(IvoryMem) == 32768U`, and `sizeof(MerlinBoard) == 278528U` across live reloads (`IVORY_CORE_ABI_VERSION == 6U`, `MerlinBoard::_reserved[1047]`). Never append fields that grow these structs; store new internal device state in bus-isolated unused register slots (e.g. `WD_REG_INT_ACTIVE_TARGET = 0x1DU` in `WD33C93A` state).
- **Dynamic export & linkage boundaries**:
  - Shared CPU/stack/memory helpers live in `emu/src/{cpu.c,mem.c,isa_*.c}` inside `libivory_core.so`/`.dll`.
  - `libivory_core.so` exports **only** `ivory_core_get_api`, has non-executable `GNU_STACK RW`, and has zero SDL/libslirp dependencies.
  - The host shell (`ivory-xl1200`) imports zero direct symbols from `libivory_core.so` outside the versioned API table.
- **Checking `.data`/`.bss` on `emu/build/obj/core/*.o`**: Always verify zero writable `.data` and `.bss` with **`readelf -WS`**, NOT `size`. `size` folds read-only `.data.rel.ro[.local]` (such as dispatch tables in `console_hw.o` and `core_api.o`) into its `data` column and produces false positives.

## 5. x86-64-v3 Acceleration, Strict-W^X JIT & ISA Isolation
- **Strict W^X & 2 MiB THP Slab Arena (`cpu_jit_x64*.c`)**: Never create `RWX` mappings (`0` RWX VMAs in `/proc/self/maps`). Pack compiled pages at 16 B alignment inside `2 MiB`-aligned `MADV_HUGEPAGE` slabs (`128 MiB` arena, strict `RX <-> RW <-> RX`, single contiguous anon RX VMA on Linux) — never split VMAs per compiled page with 4 KiB/64 KiB `mprotect` chunks, which defeats THP (`AnonHugePages=0`) and causes ~9× iTLB-miss regressions.
- **Selective `0016`/`0017` Oldspace Invalidation**: Never flush the entire `IvoryDcache` or JIT arena when `ephemeral_oldspace` (`0016`) or `zone_oldspace` (`0017`) is written (Genera GC flips them dozens of times during system loads). Track per-slot `tt_fw_flags` (`IVORY_DCACHE_FW_EPH_PTR` / `IVORY_DCACHE_FW_ZONE_PTR`) and invalidate only matching `(set, way)` entries.
- **x86-64-v3 ISA Isolation & `-fno-lto` Cross-TU Rule**:
  - `cpu_zen4_loop.S` and `cpu_jit_x64*.c` must emit pure GPR + BMI1/BMI2 only (zero AVX/SIMD). Only `cpu_v3_avx2.c` (`ivory_decode_page_avx2`) compiles with `-mavx2 ... -fno-lto`; keep its CPUID/tier entry points (`cpu_detect_x64_v3`, `ivory_host_select_tier`, `ivory_host_select_decode_tier`) pinned with `IVORY_BASELINE_X64` (`0` AVX/BMI leaks).
  - **Do not wrap tiny hot helpers (e.g., 4-lane PHT bucket probes or PHT hash) in `-fno-lto` cross-TU SIMD calls**: call overhead + output-pointer stack round-trips + SIMD↔GPR domain crossings make them 2.4×–3.7× slower than inlined scalar C in `mem.c`.
- **ABI v5 Tier Enum Preservation**: Keep `IVORY_ACCEL_JIT_X64 = 5` (`3..4` reserved for retired AVX-512 tiers) so running shells hot-reloading `libivory_core.so` preserve tier label numbering.
- **ARMv8.0-A + NEON & Apple Silicon Mach-O Assembly**: Target baseline ARMv8.0-A + AdvSIMD (NEON) for Android tablets, ARM64 Linux, and Apple Silicon Macs. Never clobber `x18`/`w18` (platform-reserved on Darwin and Android), use same-section PC-relative 32-bit jump tables (zero runtime relocations), and **never emit `.cfi_def_cfa_offset 0` inside multi-epilogue macros** (LLVM Mach-O rejects `.cfi_advance_loc` across `.L*` labels). Always verify Mach-O assembly with `clang -target arm64-apple-darwin -Wall -Wextra -Werror -c`.
