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

## 2. Calling & Closure Invariants
- `FINISH_CALL_N` operand low byte encodes `(1 + nargs)`.
- `DTP_LEXICAL_CLOSURE` points to `[environment, compiled_function]`; `StartCall` pushes `environment` as an extra argument, sets `cr.extra_argument = 1`, and `FinishCall` aligns `new_fp = SP - nargs - (extra_arg ? 1 : 0)`.

## 3. Ivory Silicon Rev 4/4A Trap Microstates & Weitek W3x64 FPA
- **Chip Revision**: Both Rev 4 and Rev 4A report `%REGISTER-CHIP-REVISION = 4` (Rev 3 added ALU condition extensions; Rev 4 added `%REGISTER-ADDRESS-MASK` and `%REGISTER-MICROSECOND-CLOCK`; VLM returns `5`) and share the identical 2048-entry Rev 4 `*TRAP-DISPATCH-TABLE*`.
- **Error Trap Microstates (`emu/include/ivory_hw.h`)**: Never pass raw `0U` or `(uint32_t)cycle` to `IVORY_TRAP_ERROR` (index `0` is `ILLEGAL-FULL-WORD-INSTRUCTION`). Always supply the exact verified `IVORY_REV4_USTATE_*` microstate constant (e.g. `IVORY_REV4_USTATE_MEMORY_DATA_ERROR = 0x0047` → `CLOS:SLOT-UNBOUND`, `0x04C9` → `TRAP_ON_EXIT`).
- **Double-Precision FPA**: Double-precision float operations route to the Weitek W3164/W3364 FPA (`emu/src/fpa_w3x64.c`).

## 4. `libivory_core.so` Hot-Reload ABI v4 & ELF Hygiene
- **Frozen state struct sizes**: Maintain `sizeof(IvoryCpu) == 4096U`, `sizeof(IvoryMem) == 32768U`, and `sizeof(MerlinBoard) == 278528U` across live reloads. Never append fields that grow these structs; store new internal device state in bus-isolated unused register slots (e.g. `WD_REG_INT_ACTIVE_TARGET = 0x1DU` in `WD33C93A` state).
- **Dynamic export & linkage boundaries**:
  - Shared CPU/stack/memory helpers live in `emu/src/{cpu.c,mem.c,isa_*.c}` inside `libivory_core.so`/`.dll`.
  - `libivory_core.so` exports **only** `ivory_core_get_api`, has non-executable `GNU_STACK RW`, and has zero SDL/libslirp dependencies.
  - The host shell (`ivory-xl1200`) imports zero direct symbols from `libivory_core.so` outside the versioned API table.
- **Checking `.data`/`.bss` on `emu/build/obj/core/*.o`**: Always verify zero writable `.data` and `.bss` with **`readelf -WS`**, NOT `size`. `size` folds read-only `.data.rel.ro[.local]` (such as dispatch tables in `console_hw.o` and `core_api.o`) into its `data` column and produces false positives.
