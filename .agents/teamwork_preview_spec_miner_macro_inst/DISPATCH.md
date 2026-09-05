## 2026-09-05T14:40:05Z
You are a Specification Miner agent.
Your working directory is: `/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_macro_inst/`
Authoritative requirements file: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (You MUST read this file first before starting work).
Project root: `/home/pl/projects/ivory/`

## Objective
Investigate the authoritative ground truth for Milestone 1 (Extended Ivory Macroinstruction Set) to extract exact technical specifications for opcode encoding, operand modes, stack effects, data structures, and edge cases.

Specifically investigate:
1. **Byte Field Operations**:
   - `Ldb` (0o042): Load Byte. How is the byte specifier represented (position and size, e.g. fixnum encoding or two arguments)? Stack layout before and after. Signed vs unsigned handling.
   - `Dpb` (0o043): Deposit Byte. Stack layout (new value, byte specifier, target word, etc.).
   - `CharLdb` / `CharDpb`: Character byte extraction and packing. How do they differ from Ldb/Dpb? What tags (`DataType::Character`, `DataType::Fixnum`) are expected?
2. **1D Array & Sequence Operations**:
   - `Aref1` (0o120) & `Aset1` (0o121): 1D array indexing and mutation. What is the memory layout of arrays in Ivory? How are bounds checked? How are array headers decoded?
   - `Aloc1` (0o122): Return locative pointer (`DataType::Locative`) to element at index.
   - `Setup1DArray` (0o124): Initialize array register cache. What are the fields cached?
   - `ArrayLeader` (0o125) & `StoreArrayLeader` (0o126): How are array leaders laid out in memory relative to array headers?
3. **Advanced Function Return & Calling**:
   - `ReturnMultiple` (0o152): How does multi-value return work in Ivory? How are continuation bits `<26:18>` used to adjust LP and SP? What happens if caller expects more/fewer values than returned?
   - `FinishCallN` (0o154): What does FinishCallN do? How does it complete function call frames with N arguments on stack?
4. **Specialized Arithmetic**:
   - `RationalQuotient`, `Floor`, `Truncate`, `Ceiling`, `Round`: Exact opcodes, stack contracts, return values (quotient and remainder), numeric type handling (Fixnum, Bignum, etc.).

## Authoritative Reference Sources in Workspace
- `og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~` (and other opdef versions)
- `og2/combined-release/sys.sct/i-compiler/disassemble.lisp.~60~`
- `linux-vlm/translator/xtranslat.lisp` and `linux-vlm/alpha-emulator/`
- `crates/ivory-core/src/instruction.rs` and `crates/xl1200-emu/src/cpu.rs`
- `docs/DEVELOPER_GUIDE.md`

## Boundaries
- DO NOT write implementation code or modify codebase source files. This is a read-only investigation.
- Update your `progress.md` with timestamps as you progress.
- Write your comprehensive findings to `/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_macro_inst/report.md`
- When complete, write `/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_macro_inst/handoff.md` and send a message back to parent.
