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

## 3. Ivory Silicon Rev 4/4A Trap Microstates & Weitek WTL3164 FPA
- **Chip Revision**: Both Rev 4 and Rev 4A report `%REGISTER-CHIP-REVISION = 4` (Rev 3 added ALU condition extensions; Rev 4 added `%REGISTER-ADDRESS-MASK` and `%REGISTER-MICROSECOND-CLOCK`; VLM returns `5`) and share the identical 2048-entry Rev 4 `*TRAP-DISPATCH-TABLE*`.
- **Error Trap Microstates (`emu/include/ivory_hw.h`)**: Never pass raw `0U` or `(uint32_t)cycle` to `IVORY_TRAP_ERROR` (index `0` is `ILLEGAL-FULL-WORD-INSTRUCTION`). Always supply the exact verified `IVORY_REV4_USTATE_*` microstate constant (e.g. `IVORY_REV4_USTATE_MEMORY_DATA_ERROR = 0x0047` → `CLOS:SLOT-UNBOUND`, `0x0048` → byte-array word type check, `0x04C9` → `TRAP_ON_EXIT`).
- **Weitek WTL3164 FPA (`emu/src/fpa_w3x64.c`)**:
  - 32-bit integers are packed into `R0<52:21>` / `R1<52:21>` (`r0_hi = v >> 11`, `r0_lo = v << 21`; `#o400` reads `(r0_hi << 11) | (r0_lo >> 21)`), preserving integer state across `WITH-FLOATING-POINT-STATUS-SAVED` interrupts; single-precision writes clear `R0_LO = 0`.
  - Non-compare operations shift the internal status queue (`SR6 → SR10`, `SR5 → SR9`, `SR4 → SR8`) and clear `SR4`/`SR5`/`SR7`; compares leave `SR6`/`SR10` untouched and update only `SR11<5>` (`FPCN`).
  - All FPA reads return `DTP_FIXNUM` iff `SR11<7>` (`FPEX_TAKEN`) is set, `DTP_NULL` if busy, and `DTP_SINGLE_FLOAT` otherwise (compares return `0`/`1`). When `fp_coprocessor_present != 0`, fixnum `MULTIPLY` (`0o202` → FPA `0o374`) and single-float `+ - * /`, `UNARY-MINUS`, comparisons, and `ZEROP`/`MINUSP`/`PLUSP` route through the FPA.

## 4. `libivory_core.so` Hot-Reload ABI v4 & ELF Hygiene
- **Frozen state struct sizes**: Maintain `sizeof(IvoryCpu) == 4096U`, `sizeof(IvoryMem) == 32768U`, and `sizeof(MerlinBoard) == 278528U` across live reloads. Never append fields that grow these structs; store new internal device state in bus-isolated unused register slots (e.g. `WD_REG_INT_ACTIVE_TARGET = 0x1DU` in `WD33C93A` state).
- **Dynamic export & linkage boundaries**:
  - Shared CPU/stack/memory helpers live in `emu/src/{cpu.c,mem.c,isa_*.c}` inside `libivory_core.so`/`.dll`.
  - `libivory_core.so` exports **only** `ivory_core_get_api`, has non-executable `GNU_STACK RW`, and has zero SDL/libslirp dependencies.
  - The host shell (`ivory-xl1200`) imports zero direct symbols from `libivory_core.so` outside the versioned API table.
- **Checking `.data`/`.bss` on `emu/build/obj/core/*.o`**: Always verify zero writable `.data` and `.bss` with **`readelf -WS`**, NOT `size`. `size` folds read-only `.data.rel.ro[.local]` (such as dispatch tables in `console_hw.o` and `core_api.o`) into its `data` column and produces false positives.
