# Symbolics Ivory Traps & Exception Handling Specification

This document specifies the trap architecture, exception handling mechanisms, and trap vector dispatch table of the Symbolics Ivory processor (I-Machine), derived from Chapter 5 of the *I-Machine Architecture Specification* and verified against OpenGenera VLM source files (`linux-vlm/c-emulator/`).

---

## 1. Architectural Trap Overview

In the Ivory processor, all exception handlers are **first-class Lisp functions** invoked using standard calling conventions. Unlike earlier architectures (such as the Symbolics 3600) where microcode trap handlers executed directly inside the trapped frame, Ivory treats traps as function calls that push a structured exception frame.

Traps fall into two fundamental operational categories:

### 1.1 Pre-Traps
A pre-trap occurs when an exceptional condition must be rectified *before* the trapped instruction can complete (e.g. non-resident pages, transport traps, or stack cache spills). Upon trap handler return, the trapped instruction is **retried**.

**Pre-Trap Sequence**:
1. Hardware restores the control stack to its state at the beginning of the instruction.
2. Pushes saved `Continuation` (PC) and `Control Register` onto the stack with CDR code set to `cdr-jump` (`3`).
3. Sets `Continuation` to the target handler address fetched from the trap vector.
4. Updates `Control Register`: clears `ExtraArgument` bit and `Trace` bits; sets `TrapMode` to $\max(\text{Entry.cdr}, \text{Current.TrapMode})$.
5. Pushes the **Trap Vector Index** as an argument.
6. Pushes the **PC of the trapped instruction**.
7. Pushes trap-specific arguments (e.g. faulted virtual address).
8. Issues an internal `finish-call` operation to invoke the trap handler. Return address points to the trapped instruction for retry.

### 1.2 Post-Traps
A post-trap occurs when the trap handler emulates the desired semantics of an instruction that the hardware cannot complete natively (e.g. complex arithmetic or bignum operations), after which execution advances to the **next instruction**.

**Post-Trap Sequence**:
1. Saves arguments to the trapped instruction and pops them off the stack.
2. Pushes saved `Continuation` and `Control Register` with CDR code `3`.
3. Sets `Continuation` to the handler address from the trap vector; updates `Control Register`.
4. Pushes the **Trap Vector Index**.
5. Pushes the **PC of the trapped instruction**.
6. Pushes the saved instruction arguments.
7. Issues an internal `finish-call` operation with return address pointing to the **next sequential instruction**.

---

## 2. Trap Modes & The Extra Stack

Ivory provides two distinct execution trap modes governed by bit `<8>` of the Processor Control Register:
- **Normal Mode (`TrapMode = 0`)**: Standard Lisp execution. Trap frames are pushed to the active control stack.
- **FEP Mode (`TrapMode = 1`)**: Low-level machine initialization, diagnostic, and Front End Processor mode. Traps execute on a dedicated FEP stack using `FEP Mode Trap Vector Address` (`0o1024`).

### The Extra Stack
Critical exceptions such as page faults and sequence breaks cannot risk incurring recursive translation faults or stack overflows while handling the primary exception. These handlers execute on a guaranteed-resident **Extra Stack** region allocated in wired memory (`0o000000000`–`0o000777777`).

---

## 3. Trap Vector Layout (`0o001000000`–`0o001007777`)

The primary Trap Vector consists of **512 40-bit words** mapped in physical memory from octal `0o001000000` to `0o001007777`. The vector is wired down in RAM to prevent translation faults during exception dispatch.

### 3.1 Vector Subdivisions

| Octal Range | Size (Words) | Subsystem Vector | Description |
|:---|:---:|:---|:---|
| `0o0000` .. `0o3777` | 2048 | **Arithmetic Dispatch Vector** | Typed arithmetic exception routines. |
| `0o4000` .. `0o4377` | 256  | **Instruction Exception Vector**| Handlers for non-arithmetic instruction exceptions. |
| `0o4400` .. `0o4477` | 64   | **Interpreter Function Table**  | Dispatch handlers for unhandled data types in `start-call`. |
| `0o4500` .. `0o4777` | 192  | *(Reserved)*                    | Reserved for future processor revisions. |
| `0o5000` .. `0o5077` | 64   | **Generic Dispatch Table**      | Fallback method lookup table for non-instance objects. |
| `0o5100` .. `0o5177` | 64   | **Miscellaneous Exceptions**    | Core hardware traps, page faults, and interrupts. |
| `0o5200` .. `0o7777` | 1408 | *(Reserved)*                    | Expansion space. |

### 3.2 Miscellaneous Hardware Traps (`0o5100`–`0o5177`)

| Offset (Octal) | Physical Addr | Exception Mnemonic | Category | Description |
|:---:|:---|:---|:---:|:---|
| `0o5100` | `0o001005100` | **`ErrorTrap`** | Pre-trap | General unhandled error or illegal operation. |
| `0o5101` | `0o001005101` | **`Reset`** | Pre-trap | Hardware reset pin assertion / soft reset to FEP. |
| `0o5102` | `0o001005102` | **`PullApplyArgs`** | Pre-trap | Trapped when `&rest` argument unpacking needs helper. |
| `0o5103` | `0o001005103` | **`StackOverflow`** | Pre-trap | Control stack exceeded `ControlStackLimit` (`0o1004`). |
| `0o5104` | `0o001005104` | **`TraceTrap`** | Pre-trap | Hardware single-step instruction or branch trace trap. |
| `0o5105` | `0o001005105` | **`PreemptRequest`**| Pre-trap | Preemption timer expired; triggers thread context switch. |
| `0o5106` | `0o001005106` | **`TransportTrap`** | Pre-trap | GC read barrier: access to object in condemned oldspace. |
| `0o5107` | `0o001005107` | **`FEPModeTrap`** | Pre-trap | Exception occurred while operating in FEP mode. |
| `0o5110` | `0o001005110` | **`LowPrioritySequenceBreak`** | Interrupt | Low-priority software/device interrupt request. |
| `0o5111` | `0o001005111` | **`HighPrioritySequenceBreak`**| Interrupt | High-priority asynchronous I/O device interrupt. |
| `0o5112` | `0o001005112` | **`MonitorTrap`** | Pre-trap | Memory cell write monitor/watchpoint tripped. |
| `0o5114` | `0o001005114` | **`GenericDispatchTrap`** | Pre-trap | Method dispatch exception on generic function call. |
| `0o5116` | `0o001005116` | **`MessageDispatchTrap`** | Pre-trap | Method dispatch exception on Flavors message send. |
| `0o5120` | `0o001005120` | **`PageNotResident`** | Pre-trap | Page fault: requested VPN not in physical memory. |
| `0o5121` | `0o001005121` | **`PageFaultRequest`** | Pre-trap | Page marked with `pht.fault-request` bit set. |
| `0o5122` | `0o001005122` | **`PageWriteFault`** | Pre-trap | Write cycle attempted against write-protected page. |
| `0o5123` | `0o001005123` | **`UncorrectableMemoryError`** | Fault | Multi-bit ECC memory error logged in `ECCLog`. |
| `0o5124` | `0o001005124` | **`BusError`** | Fault | System bus parity error or unmapped device timeout. |

---

## 4. Specific Exception Handlers

### 4.1 Memory & Paging Exceptions
1. **`PageNotResident` (`0o5120`)**:
   - Raised when the PHT lookup terminates after encountering `pht.end-collision-chain = 1` without matching the VPN.
   - Pushes the faulting virtual address as an argument.
   - The handler initiates disk I/O, allocates a physical page, updates the PHT, and retries the instruction.
2. **`TransportTrap` (`0o5106`)**:
   - Triggered when reading a pointer whose address falls within an oldspace zone (`ZoneOldspace` `0o0017`) or ephemeral level (`EphemeralOldspace` `0o0016`).
   - The handler copies ("transports") the referenced object to newspace, updates the pointer with a forwarding pointer, and retries.

### 4.2 Stack Overflow Stages
Ivory implements two progressive stack overflow boundaries:
- **`ControlStackLimit` (`0o1004`)**: Soft boundary. Triggers `StackOverflow` (`0o5103`), allowing software to grow the stack or scavenge older frames.
- **`ControlStackExtraLimit` (`0o1005`)**: Emergency threshold. If execution exceeds this boundary, the CPU switches to the Extra Stack to prevent memory corruption.

### 4.3 Sequence Breaks & Preemption
- Asynchronous scheduler context switching uses `PreemptRequest` (`0o5105`).
- External device interrupts assert `LowPrioritySequenceBreak` (`0o5110`) or `HighPrioritySequenceBreak` (`0o5111`).
- Sequence breaks are deferred if `ControlRegister.SequenceBreakEnable` (`bit 9`) is cleared.
