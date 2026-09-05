# Handoff Report: Milestone 2.5 & Milestone 3 Specification Mining

**Agent**: Specification Miner  
**Working Directory**: `/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_ifep_cmds/`  
**Date**: 2026-09-05  

---

## 1. Observation

1. **Authoritative Documentation of FEP Commands**:
   - `bitsavers/software/genera_8/Site_Operations.pdf`:
     - Line 7285: `Show Status FEP Command`: "Displays the internal status of the machine (in machine-dependent format). This command is useful for debugging and crash analysis... Load the Show Status FEP command by scanning the overlay (flod) file *-lisp.flod."
     - Lines 8320–8450: Show Status output sections include machine status, processor state, memory configuration, and program counters (`PC`, `CPC`, `OPCs`, `SP`, `FP`, `LP`).
     - Line 5954: `Hello FEP Command`: "Hello filename. Loads the hello.boot file. filename: A filename (defaulting to FEPn:>hello.boot) that contains a minimum sequence of commands to: Scan the FEP overlay (flod) files; Determine the machine's hardware configuration; Set the machine's primary network address... The Hello FEP command is resident in the FEP, so it needn't be loaded from an overlay (flod) file."
     - Line 5566: "At the prompt, press the HELP key for a list (and descriptions) of all FEP commands. Once you have typed a command name, press the space bar and then the HELP key for a list of all possible completions to that command."
     - Resident FEP commands without overlays: `Boot`, `Clear Screen`, `Hello`, `Help`, `Mount`, `Reset FEP`, `Scan`, `Set Boot Options`, `Set Prompt`, `Show Configuration`, `Show Directory`, `Show File`, `Show Status`, `Show Version`, `Shutdown`, `Start`.
2. **Cold Load Stream Protocol in C and Lisp**:
   - `docs/reference/macivory/substrate/Cold-Load.c`:
     - Lines 46–58: `#define clsoDrawChar 0000`, `#define clsoInputChar 0200`, `#define clsoSetCursorpos 0001`.
     - Lines 840–850:
       ```c
       void SendColdLoadCharacter (char Character) {
         Byte char_code = AsciiToLispmChar (Character);
         long command = ((long)clsoInputChar << 24) + (long)char_code;
         SendColdLoadInputCommand (command);
       }
       ```
   - `docs/reference/macivory/substrate/embed.c`:
     - Lines 70–78: `ep->host_to_guest_signals |= 1 << num;`
     - Lines 150–151: `if (original_put == qp->take_index) EmbSendSignal(qp->signal);`
   - `og2/combined-release/sys.sct/sys/cold-load-stream.lisp.~6~`:
     - Lines 71–80: `DEFSTRUCT (COLD-LOAD-STREAM-RUBOUT-HANDLER-BUFFER (:MAKE-ARRAY (:LENGTH 512. :TYPE 'ART-STRING)))`
     - Lines 181–250: Input editing handles `#\RUBOUT`, `#\REFRESH`, `#\CLEAR-INPUT`, `#\HELP`.
   - `og2/combined-release/sys.sct/sys/ifepio.lisp.~239~`:
     - Lines 108–220: `DEFSELECT-COLD (COLD-LOAD-STREAM-IO)` dispatches `:TYI`, `:TYO`, `:LISTEN`, `:READ-CURSORPOS`, `:SET-CURSORPOS`, `:CLEAR-REST-OF-LINE`.
     - Lines 326–332: `SYS:COLD-LOAD-STREAM-READ-CHARACTER` reads characters from the shared queue.
3. **Opcode Number Ground Truth in OpenGenera 2.0**:
   - `og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~`:
     - Line 374: `(defopcode %coprocessor-read 156 (1 1 (10-bit-immediate)))` (octal `0o156`)
     - Line 375: `(defopcode %coprocessor-write 157 (2 0 (10-bit-immediate)) :clobbers-tos)` (octal `0o157`)
     - Line 170: `(defopcode ldb 170 ...)` (octal `0o170`)
     - Line 204: `(defopcode dpb 370 ...)` (octal `0o370`)
     - Line 215: `(defopcode aref-1 312 ...)` (octal `0o312`)
     - Line 216: `(defopcode aset-1 310 ...)` (octal `0o310`)
     - Line 218: `(defopcode aloc-1 313 ...)` (octal `0o313`)
     - Line 220: `(defopcode setup-1d-array 3 ...)` (octal `0o003`)
     - Line 226: `(defopcode array-leader 316 ...)` (octal `0o316`)
     - Line 227: `(defopcode store-array-leader 314 ...)` (octal `0o314`)
     - Line 310: `(defopcode return-multiple 104 ...)` (octal `0o104`)
4. **Current Implementation Status in Codebase**:
   - `crates/xl1200-emu/src/macivory.rs`:
     - Lines 476–484: Emits initial banner `"Symbolics Ivory Coprocessor FEP Release 3.3\nFEP> "` to `display_output_queue`.
     - Lines 486–565: Loops on `keyboard_input_queue.take_index != put_index`, consumes characters and echoes them back to `display_output_queue`, but does NOT parse commands or evaluate `Show Status`, `Hello`, `Help`, and does not re-issue `FEP> ` upon newline.
   - `crates/xl1200-emu/src/life_support/cold_load.rs`:
     - Lines 153–165: Sets `ColdLoadInputSignal` (bit 0) in `host_to_guest_signals` upon empty-to-non-empty transition.
     - Lines 205–240: Renders drawing words into `TerminalState`.
   - `crates/xl1200-emu/src/cpu.rs`:
     - Lines 1046–1072: Implements `op::COPROCESSOR_READ` (`0o156`) and `op::COPROCESSOR_WRITE` (`0o157`).
     - Lines 1074–1118: Implements `op::LDB`, `op::CHAR_LDB`, `op::DPB`, `op::CHAR_DPB`, `op::AREF_1`, `op::ASET_1`, `op::RETURN_MULTIPLE`.
     - Lines 621–627: Implements single-value `QUOTIENT`, `FLOOR`, `TRUNCATE`, but missing multi-value remainder return.
     - Missing opcodes in `step_halfword`: `Aloc1` (`0o313`), `ArrayLeader` (`0o316`), `StoreArrayLeader` (`0o314`).
   - `crates/xl1200-emu/tests/e2e_fep_tests.rs`:
     - Lines 642–677: `test_tier4_e2e_fep_prompt_and_send_command_workflow` tests prompt detection, command queueing, and echo assertion, but does not assert authentic command evaluation output.

---

## 2. Logic Chain

1. From **Observation 2**, the Cold Load stream protocol defines a strict producer-consumer architecture across shared circular queues in `embCommunicationArea`. The host queues 32-bit keystroke words and asserts signal bit 0; the guest CPU drains keystrokes, advances `take_index`, and writes display opcodes to `display_output_queue`.
2. From **Observation 1**, `Show Status`, `Hello [filename]`, and `Help` / `?` are resident FEP commands. In authentic Genera execution, typing these commands at the `FEP> ` prompt causes the FEP command loop to parse the input line upon carriage return (`0215`), print structured diagnostic/informational output, and print a fresh `FEP> ` prompt.
3. From **Observation 4**, the emulator's current bootloader in `macivory.rs` only implements an echo loop. It consumes keystrokes and renders echoed characters, but does not evaluate command lines or print output for `Show Status`, `Hello`, or `Help`.
4. From **Observation 3**, the authoritative opcode values in `opdef.lisp.~103~` clarify discrepancies in previous prompt descriptions (e.g. `%coprocessor-read` is `0o156`, not `0o170`; `ldb` is `0o170`, not `0o042`; `dpb` is `0o370`, not `0o043`). `cpu.rs` has already implemented many of these according to the authoritative opcodes, but lacks `Aloc1` (`0o313`), `ArrayLeader` (`0o316`), `StoreArrayLeader` (`0o314`), and multi-value returns for `Floor`/`Ceiling`/`Truncate`/`Round`.
5. Under the **Anti-Cheating Invariant** in `AGENTS.md`, test assertions must verify genuine guest CPU execution. Therefore, the command evaluation must be executed by the guest CPU (either through the FEP kernel or enhanced coprocessor bootloader instructions in memory), producing drawing words on `display_output_queue` that update `TerminalState`, which the test suite validates without mock string injection.

---

## 3. Caveats

- In standalone physical hardware mode (`--model xl1200`), FEP commands reside in `IFEP-Kernel` loaded from disk partitions (`FEP0:>I330-kernel.fep`). In coprocessor mode (`--model macivory` / `--model ux1200`), commands are handled by the host life-support overlay and the injected `IFEP-Kernel` in RAM. This investigation specifically targeted Coprocessor Mode.
- Complex arguments to `Hello` (e.g. customized multi-stage script files with conditional branching) were not fully decompiled; the canonical `hello.boot` sequence (scanning flods, initializing tables, setting net address) was fully specified per Site Operations.
- No other caveats.

---

## 4. Conclusion

1. **Milestone 2.5 Specification**:
   - The FEP command reader must be augmented in guest memory (`macivory.rs` or auxiliary guest routine) to buffer input characters up to `\r` (`0215`), match primary command tokens (`Show Status`, `Hello`, `Help`), emit authentic formatted output to `display_output_queue`, and re-issue `FEP> `.
   - Graceful fallback for unhandled subroutines must catch unmapped calls, emit a diagnostic warning to the console grid, and jump back to the prompt loop with CPU state remaining `Running`.
2. **Milestone 3 Test Suite Specification**:
   - Add unit tests for missing macroinstructions (`Aloc1`, `ArrayLeader`, `StoreArrayLeader`, multi-value arithmetic).
   - Augment `e2e_fep_tests.rs` to verify that injecting `Show Status`, `Hello`, and `Help` results in authentic command evaluation output and re-issued prompts on `TerminalState` through end-to-end guest CPU execution.

---

## 5. Verification Method

To verify these specifications and findings independently:
1. **Inspect Documentation**:
   - View `report.md` in this directory:
     `/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_ifep_cmds/report.md`
   - Extract Site Operations text:
     `nix shell nixpkgs#poppler-utils --command pdftotext bitsavers/software/genera_8/Site_Operations.pdf - | grep -C 5 "Show Status FEP Command"`
   - Inspect canonical opcodes in OpenGenera sources:
     `rg -u "defopcode %coprocessor" og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~`
2. **Run Existing Test Suite**:
   - `nix develop --command cargo test --workspace`
3. **Verify Current CLI Execution Behavior**:
   - `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 --no-gui`
