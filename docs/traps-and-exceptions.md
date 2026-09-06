# Symbolics Ivory Traps, Interrupts & Exception Handling Specification

This document specifies the trap architecture, exception handling mechanisms, trap modes, trap vector dispatch table, and software interrupt task scheduling of the Symbolics Ivory processor (I-Machine).

All definitions and constants are derived from canonical Genera 8.3 sources:
- [`genera-original/sys.sct/i-sys/sysdef.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/i-sys/sysdef.lisp) (Control Register `%%CR.TRAP-MODE`, `*TRAP-MODES*`, Preempt register)
- [`genera-original/sys.sct/i-sys/sysdf1.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/i-sys/sysdf1.lisp) (FEP trap vector register, internal registers, communication blocks)
- [`genera-original/sys.sct/i-sys/interrupts.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/i-sys/interrupts.lisp) (High-priority I/O sequence breaks, interrupt tasks priorities 0..3, enqueue/service routines)
- [`genera-original/sys.sct/i-sys/io-register-definitions.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/i-sys/io-register-definitions.lisp) (hardware device interrupt sources and service stubs)

---

## 1. Architectural Trap Overview

In the Ivory processor, exception handlers are **first-class Lisp functions** invoked using standard calling conventions. Unlike older Lisp Machine architectures where microcode trap handlers executed directly inside the trapped frame, Ivory treats traps as function calls that push a structured exception frame.

Traps fall into two operational classes:

### 1.1 Pre-Traps
A pre-trap occurs when an exceptional condition must be resolved *before* the instruction can complete (e.g. non-resident pages, transport traps, or stack cache spills). Upon trap handler return, the trapped instruction is **retried**.

**Pre-Trap Sequence**:
1. Hardware restores the control stack pointer to its state at the start of the trapped instruction.
2. Pushes saved `Continuation` (PC) and `Control Register` onto the stack with CDR code set to `cdr-jump` (`3`).
3. Sets `Continuation` to the target handler address fetched from the trap vector.
4. Updates `Control Register`:
   - Clears `ExtraArgument` (`<8>`) and trace bits (`<29:27>`).
   - Sets `TrapMode` to $\max(\text{Entry.cdr}, \text{Current.TrapMode})$.
5. Pushes the **Trap Vector Index** as an argument.
6. Pushes the **PC of the trapped instruction**.
7. Pushes trap-specific arguments (e.g. the faulted virtual memory address).
8. Issues an internal `finish-call` operation to invoke the trap handler. The return address points to the trapped instruction for automatic retry upon handler completion.

### 1.2 Post-Traps
A post-trap occurs when the trap handler emulates the semantics of an instruction that the hardware cannot complete natively (e.g. complex number arithmetic or bignum division). After execution, execution advances to the **next instruction**.

**Post-Trap Sequence**:
1. Saves arguments to the trapped instruction and pops them off the stack.
2. Pushes saved `Continuation` and `Control Register` with CDR code `3`.
3. Sets `Continuation` to the handler address from the trap vector; updates `Control Register`.
4. Pushes the **Trap Vector Index**.
5. Pushes the **PC of the trapped instruction**.
6. Pushes the saved instruction arguments.
7. Issues an internal `finish-call` with return address pointing to the **next sequential instruction**.

---

## 2. Four Trap Modes (`*TRAP-MODES*` in `sysdef.lisp`)

Governed by bits `<31:30>` of the Processor Control Register (`%%CR.TRAP-MODE`):

```lisp
(DEFENUMERATED *TRAP-MODES* (
  TRAP-MODE-EMULATOR      ; 0: Normal Lisp execution
  TRAP-MODE-EXTRA-STACK   ; 1: Extra stack execution
  TRAP-MODE-IO            ; 2: High-priority I/O / Interrupts
  TRAP-MODE-FEP))         ; 3: Front End Processor mode
```

| Mode | Enumeration | Description & Semantics |
|:---:|:---|:---|
| **0** | `TRAP-MODE-EMULATOR` | Normal Lisp evaluation. Trap frames are allocated on the current process control stack. |
| **1** | `TRAP-MODE-EXTRA-STACK` | Executing on guaranteed-resident extra stack. Inhibits sequence breaks and preemption. Allows the overflow region of the stack to be consumed safely without recursive overflow faults. |
| **2** | `TRAP-MODE-IO` | High-priority I/O interrupt mode. The processor suspends emulator execution to promptly acknowledge hardware interrupts and enqueue deferred service tasks. |
| **3** | `TRAP-MODE-FEP` | FEP mode execution. Traps are dispatched via `%REGISTER-FEP-MODE-TRAP-VECTOR-ADDRESS` (`0o1024`) onto the dedicated FEP stack. |

---

## 3. Trap Vector Layout (`0o001000000`–`0o001007777`)

The primary Trap Vector consists of **512 40-bit words** wired in physical memory starting at octal `0o001000000`.

### 3.1 Vector Subdivisions

| Octal Range | Size (Words) | Subsystem Vector | Description |
|:---|:---:|:---|:---|
| `0o0000` .. `0o3777` | 2048 | **Arithmetic Dispatch Vector** | Handlers for typed arithmetic and bignum promotions. |
| `0o4000` .. `0o4377` | 256  | **Instruction Exception Vector**| Non-arithmetic macroinstruction exception handlers. |
| `0o4400` .. `0o4477` | 64   | **Interpreter Function Table**  | Dispatch handlers for non-standard function call types. |
| `0o4500` .. `0o4777` | 192  | *(Reserved)*                    | Reserved expansion space. |
| `0o5000` .. `0o5077` | 64   | **Generic Dispatch Table**      | Fallback method lookup for generic function calls. |
| `0o5100` .. `0o5177` | 64   | **Hardware Traps & Interrupts** | Core hardware faults, page faults, and sequence breaks. |
| `0o5200` .. `0o7777` | 1408 | *(Reserved)*                    | Additional system dispatch space. |

### 3.2 Miscellaneous Hardware Traps (`0o5100`–`0o5177`)

| Offset (Octal) | Physical Addr | Exception Mnemonic | Category | Description |
|:---:|:---|:---|:---:|:---|
| `0o5100` | `0o001005100` | **`ErrorTrap`** | Pre-trap | General unhandled error or illegal micro-operation. |
| `0o5101` | `0o001005101` | **`Reset`** | Pre-trap | Hardware reset assertion / soft reset to FEP. |
| `0o5102` | `0o001005102` | **`PullApplyArgs`** | Pre-trap | Unpacking `&rest` arguments on call entry. |
| `0o5103` | `0o001005103` | **`StackOverflow`** | Pre-trap | Control stack exceeded `ControlStackLimit` (`0o1004`). |
| `0o5104` | `0o001005104` | **`TraceTrap`** | Pre-trap | Single-step instruction or call trace trap. |
| `0o5105` | `0o001005105` | **`PreemptRequest`**| Pre-trap | Preemption timer expired; triggers scheduler context switch. |
| `0o5106` | `0o001005106` | **`TransportTrap`** | Pre-trap | GC read barrier: access to pointer in condemned oldspace. |
| `0o5107` | `0o001005107` | **`FEPModeTrap`** | Pre-trap | Exception tripped while in FEP execution mode. |
| `0o5110` | `0o001005110` | **`LowPrioritySequenceBreak`** | Interrupt | Low-priority software or timer interrupt. |
| `0o5111` | `0o001005111` | **`HighPrioritySequenceBreak`**| Interrupt | High-priority asynchronous device interrupt. |
| `0o5112` | `0o001005112` | **`MonitorTrap`** | Pre-trap | Monitored memory cell write (`DTP-MONITOR-FORWARD`). |
| `0o5114` | `0o001005114` | **`GenericDispatchTrap`** | Pre-trap | Method dispatch trap on generic function call. |
| `0o5116` | `0o001005116` | **`MessageDispatchTrap`** | Pre-trap | Method lookup trap on Flavors message send. |
| `0o5120` | `0o001005120` | **`PageNotResident`** | Pre-trap | PHT miss (`%PAGE-PHT-MISS`): page not in physical RAM. |
| `0o5121` | `0o001005121` | **`PageFaultRequest`** | Pre-trap | Page marked with `%%PHT0-FAULT-REQUEST` set. |
| `0o5122` | `0o001005122` | **`PageWriteFault`** | Pre-trap | Write attempt to page with `%%PHT1-WRITE-PROTECT` set. |
| `0o5123` | `0o001005123` | **`UncorrectableMemoryError`** | Fault | Multi-bit ECC memory error logged in `ECCLog`. |
| `0o5124` | `0o001005124` | **`BusError`** | Fault | System bus parity error or unmapped device timeout. |

---

## 4. Software Interrupt Task Subsystem (from `interrupts.lisp`)

Ivory hardware provides a single high-priority hardware interrupt level (`trap-mode = 2`). Because the processor must not spend excessive time executing at `trap-mode = 2`, Genera implements the **Interrupt Task** mechanism:

1. **Hardware Interrupt Acknowledgment**:
   - The device interrupt asserts `HighPrioritySequenceBreak` (`0o5111`).
   - The processor switches to `trap-mode = 2`.
   - The interrupt handler performs only minimal hardware servicing (reading status, clearing the interrupt at the device controller).
   - The handler calls `enqueue-interrupt-task` with a function pointer and arguments, then returns.
2. **Four Priority Levels of Interrupt Tasks**:
   - **Priority 3 & 2**: Time-critical background device servicing.
   - **Priority 1**: Executed before returning to emulator mode or during `WIRED-WAIT`.
   - **Priority 0**: Executed only when the processor is about to return to normal emulator mode. Genera utilizes the **Preempt Trap** mechanism (`%%PREEMPT.REQUEST`) to guarantee that Priority 0 tasks execute safely before user code resumes.
3. **Sequence Break Invariants**:
   - Interrupt service routines are forbidden from modifying Block Address Registers (`BAR0`–`BAR3`).
   - High-priority sequence break loops drain all active hardware interrupt sources before executing any pending software interrupt tasks.
