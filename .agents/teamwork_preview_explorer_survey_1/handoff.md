# Handoff Report: Survey Explorer 1 — CPU Instruction Execution & Function Dispatch (R1)

## 1. Observation

1. **Test Suite Execution**:
   Running `nix develop --command cargo test` in the workspace:
   All 32 tests in `xl1200-emu`, 5 tests in `ivory-tape`, and 2 tests in `ivory-disasm` pass successfully (`test result: ok. 32 passed; 0 failed`).
2. **CPU Execution Tracing on `ivory-fep-roms/fep330/rom.dump`**:
   Running `nix develop --command cargo run --bin xl1200-emu -- -r ivory-fep-roms/fep330/rom.dump -s 50 -t --no-gui`:
   - Execution correctly begins at reset vector `0o0777425542` (from swapped EPROM payload `0x2b62`).
   - Valid instructions execute up to Cycle 17 (`PC=0o0777425220`).
   - At Cycle 18:
     `[CYCLE 00000018] PC=0o0777425221:even [Word: [Jump:56:0x00f80307], Inst: FULLWORD]`
     `OP: CallIndirect target=0o076001407`
     The CPU branches directly to `0o0777401407` instead of continuing sequentially in the caller.
   - At Cycle 45:
     `[CYCLE 00000045] PC=0o0777401712:even [Word: [Jump:52:0x00f80003], Inst: FULLWORD]`
     `OP: CallIndirect target=0o076000003`
     The CPU branches to `0o0777400003` (the ROM header table of constants), causing subsequent cycles (Cycles 46–50) to execute header constants as instructions (`PushConstant [Next:01:0x04f80000]`, etc.).
3. **Flawed Call Logic in `crates/xl1200-emu/src/cpu.rs` (lines 255–259)**:
   ```rust
   if word.cdr() == CdrCode::Jump {
       self.state.pc = Pc::new(target_addr, Phase::Even);
   } else {
       self.state.pc = Pc::new(current_pc.address + 1, Phase::Even);
   }
   ```
4. **Flawed Stack Frame Management in `crates/xl1200-emu/src/cpu.rs` (lines 198–208, 850–858)**:
   - `push_call_frame` pushes 3 words (`ret_pc`, `old_fp`, `old_lp`) to the stack.
   - `RETURN_SINGLE` attempts to read `ret_cont` from `FP + 0`, `prev_fp` from `FP + 1`, and `prev_lp` from `FP + 2`.
5. **Ground Truth Function Calling Sources**:
   - `linux-vlm/alpha-emulator/fcallmac.lisp` (lines 88–95):
     Fullword call opcodes expand `push-frame`, advance the caller PC (`GetNextPCandCP`), set `CONTINUATION` to target (`set-continuation2r`), and continue in the caller (`ContinueToNextInstruction-NoStall`).
   - `linux-vlm/alpha-emulator/fcallmac.lisp` (lines 200–252):
     `FinishCall` computes `new_FP = SP - nargs - (extra_arg ? 1 : 0)`, `arg_size = new_LP - new_FP`, and `caller_frame_size = new_FP - old_FP`, packing them into `Control Register`.
   - `linux-vlm/alpha-emulator/fcallmac.lisp` (`abandon-frame-simple`, lines 668–688):
     Return restores `SP = FP - 1`, `FP = FP - ((CR >> 9) & 0xFF)`, `LP = FP + (CR & 0xFF)`, and `PC = CONTINUATION`.
6. **Flawed NIL Evaluation in `crates/xl1200-emu/src/cpu.rs` (lines 123–125)**:
   ```rust
   pub fn is_nil(word: Word) -> bool {
       word.tag() == DataType::Nil || word.tag() == DataType::Null || word.tag_bits() == 0
   }
   ```
   In `linux-vlm/alpha-emulator/imacloop.lisp` (line 25):
   `(SUBQ t1 |TypeNIL| t1 "Compare to NIL")`. Only `DataType::Nil` (`0o24`) is false.
7. **Branch Opcode Ground Truth**:
   In `linux-vlm/alpha-emulator/ifuncom1.as`, `ifuncom2.as`, and `ifunloop.as`, all 16 branch instructions are defined via `ibranchcond (invertp popp elsepopp extrapopp)`, defining exact pop counts for taken and untaken paths.
8. **Extended Instructions Verified**:
   `LDB` (opcode `0o170`) and `DPB` (opcode `0o370`) in `crates/xl1200-emu/src/cpu.rs` (lines 913–941) correctly implement the hardware rotation formula (`ROTATION = (32 - pos) & 0x1F`) and TOS operand ordering. `CoprocessorRead` correctly returns microsecond clock on register `0o1002`, and `CoprocessorWrite` signals life support on register `0o1010`.

---

## 2. Logic Chain

1. **From Observation 2 & 3**:
   `cpu.rs` branches immediately when `word.cdr() == CdrCode::Jump` for fullword call instructions. This caused Cycle 18 to jump to `0o0777401407` before the caller had pushed its arguments, skipping argument setup and corrupting the call state.
2. **From Observation 2 & 5**:
   Because fullword calls are `START-CALL` operations, execution was supposed to continue sequentially at `PC = current_pc.address + 1` in the caller. Control only transfers to the target when a subsequent `FinishCall` instruction is encountered.
3. **From Observation 4 & 5**:
   On true Ivory hardware and VLM, a stack frame header contains only 2 words (`FP + 0` = Continuation, `FP + 1` = Control Register). Because `cpu.rs` pushes a 3-word fabricated header and reads `prev_fp` and `prev_lp` directly from the stack, offsets of subsequent arguments and local variables are misaligned by 1 word. On return, reading `prev_fp` from `FP + 1` actually reads the control register, corrupting the frame pointer with register bitfields.
4. **From Observation 6**:
   Treating `DataType::Null` (`0o00`) as NIL causes uninitialized stack slots and zero-filled memory words to evaluate as false. Consequently, conditional branches like `BRANCH_FALSE` fire unexpectedly when inspecting uninitialized variables.
5. **From Observation 7**:
   Branch instructions take different pop counts depending on whether the condition was met. Aligning `cpu.rs` with the `ibranchcond` matrix ensures that stack depth remains coherent across conditional branch points.
6. **From Observations 1–8**:
   The primary blocker preventing the Ivory CPU emulator from executing through the boot sequence into `IFEP-Kernel` is not missing opcodes (the basic ALU, memory, and bitfield opcodes are implemented and tested), but rather the corrupted function calling, frame restoration, and branch evaluation protocol.

---

## 3. Caveats

- **Page Hash Table (PHT) & Translation**: This survey focused on CPU instruction decode, function dispatch, and register/stack mechanics. Hardware PHT address translation (256 words/page) and map cache faults were not investigated in depth during this cycle.
- **MacIvory Pseudo BootROM Simulation**: In physical MacIvory hardware, the host Mac OS installs `'ivBR'` into RAM before booting. For headless coprocessor emulation, either a synthetic boot stub or direct entry into the loaded `IFEP-Kernel` command listener is required.

---

## 4. Conclusion

1. **Root Cause Identified**: The failure of `xl1200-emu` to proceed past early boot is caused by:
   - Treating fullword `START-CALL` tags (`0o50..=0o57`) as unconditional jumps.
   - Pushing an invalid 3-word frame header instead of the authentic 2-word `Continuation` + `Control Register` structure.
   - Calculating frame restoration from uninitialized memory rather than the caller frame size field in the Control Register.
   - Misclassifying `DataType::Null` as Lisp NIL in conditional branches.
2. **Actionable Implementation Path**:
   Fixing `step()` in `crates/xl1200-emu/src/cpu.rs` to keep `START-CALL` sequencing in the caller, adopting the 2-word frame header, and implementing authentic `FinishCall` and `ReturnSingle` logic will unblock execution past Cycle 50 and allow the CPU to run the FEP bootloader.

---

## 5. Verification Method

1. **Inspect Survey Report**:
   View the comprehensive report at:
   `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_1/survey_report.md`
2. **Run Workspace Tests**:
   ```bash
   nix develop --command cargo test
   ```
   Confirms that baseline unit tests pass.
3. **Reproduce Cycle Trace Divergence**:
   ```bash
   nix develop --command cargo run --bin xl1200-emu -- -r ivory-fep-roms/fep330/rom.dump -s 50 -t --no-gui
   ```
   Inspect Cycle 18 and Cycle 45 output to verify the premature jumps and memory corruption documented in Observation 2.
4. **Invalidation Condition**:
   If modifying `CallCompiledEven` / `CallIndirect` in `step()` to advance sequentially to `current_pc.address + 1` allows `fep330/rom.dump` to execute past Cycle 50 without derailing into the ROM header, this diagnosis is confirmed.
