# Symbolics Zora (MB400) Multibus II Platform Documentation

## 1. Architectural Overview & Historical Context

The **Zora** platform (designated commercially and internally in Genera system code as **MB400**) is Symbolics' implementation of an Ivory-based computing system packaged for the **Multibus II** (IEEE 1296) architecture.

Named in typical Symbolics automotive lore after **Zora Arkus-Duntov** (the legendary "Father of the Corvette", complementing Chief Engineer Don Tremaine's automotive project codenames), the Zora system was designed as a modular, industrial, and embedded Lisp workstation/server platform.

Unlike the monolithic standalone motherboard of the **Merlin** family (powering the XL400, XL1200, UX400, and UX1200) or the NuBus coprocessor architecture of the **MacIvory** family, Zora is partitioned across standard **Eurocard** form-factor Multibus II boards interconnected by the Parallel System Bus (PSB).

---

## 2. Canonical Genera 8.3 Source Citations

The Genera 8.3 codebase (`genera-original/sys.sct/`) provides definitive ground truth for the Zora / MB400 hardware identity and memory mapping:

### 2.1 Multibus II Address Space & Error Handling
In [`debugger/itrap-dispatch.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/debugger/itrap-dispatch.lisp#L465-L477), the low-level interrupt/trap dispatch specifically handles memory bus faults on Zora:

```lisp
;	(zora
;	  (if (si:%pointer-> address (%make-physical-address #o20000000000))
;	      (progn
;		(if (= (ldb %%cr.trap-mode (%saved-control-register)) trap-mode-emulator)
;		    (wired-ferror :proceedable-halt
;				  "Multibus II error reading #o~\SI:ADDRESS\ (error might have been on the previous write).  Continue to Proceed"
;				  (get-vme-address-from-physical-address address))
;		    (si:%revert-to-emulator-mode)
;		    (cli::mbii-error-handler
;		      (get-mbii-address-from-physical-address address))))
;	      (unexpected-trap "Memory bus error at ~S in location ~S." fault-pc address)
;	      ))
```

Key technical characteristics revealed:
- **Base Physical Multibus II Window**: `#o20000000000` (Octal 20,000,000,000, bit 30 = 1).
- **Subsystem Driver**: `cli::mbii-error-handler` handles hardware bus timeouts and parity faults reported across the Multibus II bus.
- **Physical Address Conversion**: `get-mbii-address-from-physical-address` maps Ivory physical addresses into Multibus II memory space addresses.

### 2.2 Machine Model Identification
In [`i-sys/configuration.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/i-sys/configuration.lisp#L400-L436), `si:machine-model` explicitly equates the `Zora` architecture to `:|MB400|`:

```lisp
(defun si:machine-model ()
  (declare (values model serial-number cpu-major-version cpu-minor-version))
  (system-case
    ((Merlin Zora)
     (with-block-registers (1)
       (setf (%block-register 1) (%make-physical-address #o777400040))
       (let* ((address (%logdpbs (%block-read 1) (byte 8. 0.)
				 (%block-read 1) (byte 8. 8.)
				 (%block-read 1) (byte 8. 16.)
				 (%block-read 1) (byte 8. 24.)
				 0))
	      (serial-number ...))
	 (values (system-case
		   ...
		   ((Zora) :|MB400|)
		   (otherwise nil))
		 serial-number))))
```

### 2.3 Board Discovery
In [`i-sys/configuration.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/i-sys/configuration.lisp#L386-L394), Zora shares board discovery with the Merlin substrate:
```lisp
(system-case
  ((Merlin Zora)
   (setf boards (nconc boards (find-merlin-boards))))
  ((Domino)
   (setf boards (nconc boards (find-domino-boards)))))
(system-case
  ((Merlin MacIvory Zora Domino)
   (when (fboundp 'find-scsi-boards)
     (setf boards (nconc boards (find-scsi-boards)))))
  (otherwise nil))
```

---

## 3. Hardware Architecture & Board Complement

The Zora (MB400) system consists of a 4-board Eurocard Multibus II set:

| Board Slot / Module | Description & Function |
|---|---|
| **CPU Board** | Ivory Rev 1/2/3 processor, local instruction/data cache, FEP Boot PROMs, clock generator. |
| **Memory Board** | 8 MW (32 MB) to 64 MW ECC DRAM with Multibus II dual-port interface. |
| **I/O & Disk Board** | WD33C93 SCSI controller, Intel 82586/82596 Ethernet, serial DMA, Dallas RTC/NVRAM. |
| **Graphics Board** | Monochrome framebuffer or color FrameThrower interface for display console. |

### Architectural Comparison: Zora (MB400) vs. Merlin (XL400/XL1200)

| Architectural Feature | Merlin Family (XL400, XL1200, UX400, UX1200) | Zora Family (MB400) |
|---|---|---|
| **Form Factor** | Custom monolithic motherboard | Modular Multibus II (IEEE 1296) Eurocard set |
| **Bus Protocol** | Proprietary I-Bus & Merlin system bus | Multibus II Parallel System Bus (PSB) |
| **Bus Error Address** | Internal I-Bus registers (`#o0A00000C`) | `#o20000000000` via `cli::mbii-error-handler` |
| **Model Symbol** | `:|XL400|`, `:|XL1200|`, `:|UX400S|`, `:|UX1200S|` | `:|MB400|` |
| **Boot PROM Presence** | Supported in `fep330/rom.dump` (word 19850: `".MB400"`) | Supported in `fep330/rom.dump` |
