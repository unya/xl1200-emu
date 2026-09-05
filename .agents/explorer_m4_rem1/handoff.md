# Handoff Report: Milestone 4 Remediation Explorer 1

- **Author**: Milestone 4 Remediation Explorer 1 (`explorer_m4_rem1`)
- **Role**: Investigator & Synthesizer
- **Target Recipient**: Orchestrator Gen 2 (`ce1dbf96-c38f-492e-ac31-e7ef06be792d`)
- **Assigned Directory**: `/home/pl/projects/ivory/.agents/explorer_m4_rem1/`
- **Milestone**: Milestone 4 Remediation (Cycle 22 Resolution & Call Dispatch Architecture)
- **Handoff Type**: Hard (Task Complete)

---

## 1. Observation

1. **Cycle 22 Instruction & Word 3 Content**:
   - At Cycle 22 (`PC = 0o0777401735:even`), `rom.dump` executes:
     `0o0777401735: [CALL IndirectPrefetch cdr=Jump] target=0o0076000003 (0x00f80003)`.
   - Word 3 of `rom.dump` contains:
     `0o0777400003: [MonitorForward cdr=Next] 0x04f80000`.
   - Raw bytes of Word 3: `['0x04', '0xf8', '0x01', '0x00', '0x00']` (`CDR = 0`, `DTP = 0o01` = `MonitorForward`).
   - The identical Word 3 exists across all three firmware images (`fep330/rom.dump`, `Device-PROM`, `IFEP-Kernel`).

2. **System Substrate Identity of Word 3**:
   - In `og2/combined-release/sys.sct/i-sys/sysdf1.lisp.~156~` (lines 169–181):
     ```lisp
     (DEFINE-MAGIC-LOCATIONS (BOOT-COMMUNICATION-AREA :PHYSICAL-ADDRESS 777400000 :SIZE 100)
       *BOOT-EMB-COMMUNICATION-AREA*     ; Word 0
       *BOOT-SYSTEM-TYPE*                ; Word 1
       *BOOT-STACK-BASE*                 ; Word 2
       *BOOT-STACK-SIZE*                 ; Word 3
       *BOOT-SPY-PC*                     ; Word 4
       ...
     ```
   - Word 3 is `*BOOT-STACK-SIZE*`, a system configuration parameter in the `BOOT-COMMUNICATION-AREA`. It is non-callable data.

3. **Memory Action Rules for `MonitorForward`**:
   - In `linux-vlm/c-emulator/emulator.c` (lines 209–310) and `emulator.h` (lines 180–194):
     `MemoryActionTable[CycleDataRead]` assigns `MemoryActionMonitor (02) | MemoryActionTransport (04)` to `TypeMonitorForward` (`0o01`).
   - In `MemoryReadInternal`:
     ```c
     case MemoryActionMonitor:
       TakeMemoryTrap(MonitorTrapVector, vma);
     ```
   - `TypeMonitorForward` does **not** forward. Automatic forwarding (`MemoryActionIndirect = 01`) is restricted strictly to `ExternalValueCellPointer` (`0o04`), `OneQForward` (`0o05`), `HeaderForward` (`0o06`), and `ElementForward` (`0o07`).

4. **Call Target Validation Standards**:
   - In `linux-vlm/c-emulator/emulator.c` (lines 2860–2907) and `alpha-emulator/ifuncom1.s` (lines 538–587):
     `CallIndirect` requires positive callee classification (`TypeCompiledFunction`, `TypeEvenPC`, `TypeOddPC`, `TypeGenericFunction`, or packed instruction word).
   - In `alpha-emulator/ifuncom1.s` (lines 543–556):
     Continuation and Control registers are pushed to the stack **only after** validating that the callee is a valid function.
   - Non-callable types take an `IllegalOperand` exception.

5. **Existing Defects in `crates/xl1200-emu/src/cpu.rs`**:
   - Premature call frame allocation at line 325 pushes an orphaned frame before callee validation.
   - Forwarding loop at line 331 treats `MonitorForward` as an indirect pointer.
   - Address resolution at line 253 strips `0x04F8_0000 & 0x7FFFF = 0`, erroneously mapping Word 3 to Word 0 (`Address::BOOT_ROM_START` = ASCII `"IFEP promJ"`).
   - Inverted blacklist at line 341 (`!is_non_callee_data`) allows `HeaderForward`, `Null`, and unhandled data types to branch.
   - Fullword literal execution at line 371 treats `DataType::Null` as `PushConstant`, causing 49,354 cycles of runaway unmapped execution.
   - Mode-selective facade in `Setup1DArray` (line 1032) suppresses errors on `LP`/`FP` mode.
   - Typo `0o3700000000` (8 zeroes) in line 256 underflows Zone 31.

---

## 2. Logic Chain

1. **Premise 1**: Word 3 (`0o0777400003`) is defined by Symbolics system sources as `*BOOT-STACK-SIZE*` in `BOOT-COMMUNICATION-AREA`. It is data, not a compiled function.
2. **Premise 2**: In Ivory memory semantics, `TypeMonitorForward` (`0o01`) triggers a `MonitorTrap` and never dereferences to a target address.
3. **Premise 3**: In Ivory instruction semantics, `CallIndirect` requires the target to be an explicit executable callee. If the target is non-callable data, the CPU must trap (`IllegalOperand`), not branch.
4. **Premise 4**: Pushing call frames before callee validation corrupts `SP` and leaks `cr.call-started` when data fallthrough occurs.
5. **Premise 5**: Remapping `0x04F8_0000` to Word 0 and treating `HeaderForward` as an executable entry point caused the CPU to branch into the ASCII header `"IFEP promJ"`.
6. **Conclusion**:
   - Word 3 does **not** dereference further.
   - `CallIndirect` must reject non-callable targets, defer call frame pushes until validation succeeds, and halt or trap honestly.
   - The blueprints in `report.md` provide the exact, authentic implementation to remediate `cpu.rs`.

---

## 3. Caveats

- **Authentic Trap Handler Vector Initialization**:
  In early FEP boot (before Lisp world boot), trap vectors in RAM are uninitialized. Halting on `IllegalOperand` or non-callable target with a descriptive `Err` message is the correct, truthful behavior for the emulator until trap table initialization is fully wired.
- **Disk Boot Routine Path**:
  FEP 3.30 PROM contains multiple device probing routines. The complete boot sequence into `IFEP-Kernel` requires loading the kernel from disk via WD33C93 SCSI or life-support injection.

---

## 4. Conclusion

The Cycle 22 call indirection issue is fully diagnosed:
1. Word 3 is `*BOOT-STACK-SIZE*` (`0x04F8_0000`). It does not dereference.
2. `CallIndirect` must enforce positive callee validation (`CompiledFunction`, `EvenPc`, `OddPc`, `GenericFunction`, or `tag >= 0o60`).
3. Frame pushes must be deferred until callee validity is verified.
4. Non-callable targets must return `Err("call-indirect-non-callable-target...")`.
5. Fullword dispatch must reject `DataType::Null` and structural headers with an `illegal-instruction` error.
6. The exact code blueprints are ready for implementation in `report.md`.

---

## 5. Verification Method

To independently reproduce and verify:

```bash
# 1. Inspect raw bytes of Word 3 and Word 0 in rom.dump
python3 -c '
with open("ivory-fep-roms/fep330/rom.dump", "rb") as f:
    for i in [0, 1, 3]:
        f.seek(i * 5)
        chunk = f.read(5)
        cdr = (chunk[2] >> 6) & 3
        dtp = chunk[2] & 0x3F
        val = (chunk[0] << 24) | (chunk[1] << 16) | (chunk[3] << 8) | chunk[4]
        print(f"Word {i}: CDR={cdr} DTP=0o{dtp:02o} Val=0x{val:08x}")
'

# 2. Inspect BOOT-COMMUNICATION-AREA definition in OpenGenera source
rg -u -n "BOOT-COMMUNICATION-AREA" og2/combined-release/sys.sct/i-sys/sysdf1.lisp.~156~

# 3. Inspect MemoryActionTable and MemoryReadInternal in VLM source
rg -u -n "MemoryActionMonitor" linux-vlm/c-emulator/emulator.c

# 4. Inspect CallIndirect positive callee validation in VLM source
rg -u -n "TypeCompiledFunction" linux-vlm/c-emulator/emulator.c

# 5. Run adversarial test suite confirming latent vulnerabilities
nix develop --command cargo test --test m4_adversarial_challenger1_tests
```

