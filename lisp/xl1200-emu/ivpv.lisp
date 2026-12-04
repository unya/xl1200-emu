;;; -*- Mode: LISP; Syntax: Common-lisp; Package: XL1200-EMU; Base: 10 -*-
;;;
;;; SPDX-License-Identifier: MIT
;;;
;;; Paravirtual VMEbus board (IVPV) driver and idle-yield integration
;;; for Genera 8.3 running on the XL1200 emulator.
;;;
;;; Hardware register map (VME A32 byte addresses, base #x10000000):
;;;   +0x0000  PV_REG_MAGIC         (RO)  #x49565056 ('IVPV')
;;;   +0x0004  PV_REG_VERSION       (RO)  #x00010000 (Major 1, Minor 0)
;;;   +0x0008  PV_REG_FEATURES      (RO)  bit 0 = PV_FEAT_IDLE_YIELD
;;;   +0x000C  PV_REG_CTRL          (RW)  bit 0 = ENABLE, bit 2 = IDLE_EN (#x05)
;;;   +0x0010  PV_REG_IRQ_STATUS    (RW1C)
;;;   +0x0014  PV_REG_IRQ_MASK      (RW)
;;;   +0x0018  PV_REG_IRQ_VECTOR    (RW)  default #x60 (never #x5F)
;;;   +0x001C  PV_REG_HOST_MONO_LO  (RO)  bits <27:0>; reading latches HI
;;;   +0x0020  PV_REG_HOST_MONO_HI  (RO)  bits <55:28> latched on LO read
;;;   +0x0040  PV_REG_IDLE_YIELD    (WO)  yield hint in us, clamped 1..100000
;;;   +0x0044  PV_REG_IDLE_COUNT    (RO)  29-bit monotonic idle-yield counter

;;; ============================================================================
;;; Hardware Register & Device Constants
;;; ============================================================================

(defconstant +ivpv-vme-base+ #x10000000
  "Default VME A32 byte base address of the IVPV paravirtual board.")

(defconstant +ivpv-magic+ #x49565056
  "Expected PV_REG_MAGIC value (ASCII 'IVPV', positive 32-bit Ivory fixnum).")

(defconstant +ivpv-version+ #x00010000
  "Expected IVPV protocol version (Major 1 in <31:16>, Minor 0 in <15:0>).")

(defconstant +pv-feat-idle-yield+ #x01
  "Feature bit 0: guest-initiated paravirtual idle yield supported.")

(defconstant +pv-ctrl-enable+ #x01
  "Control bit 0: master enable for IVPV board.")

(defconstant +pv-ctrl-idle-en+ #x04
  "Control bit 2: enable paravirtual idle yield mode.")

(defconstant +ivpv-idle-min-us+ 1
  "Minimum PV_REG_IDLE_YIELD duration hint in microseconds.")

(defconstant +ivpv-idle-max-us+ 100000
  "Maximum PV_REG_IDLE_YIELD duration hint in microseconds.")

(defconstant +ivpv-default-yield-us+ 10000
  "Default idle yield hint in microseconds (10 ms; bounded by host next timer IRQ).")

;;; VME A32 register byte addresses
(defconstant +ivpv-reg-magic+        (+ +ivpv-vme-base+ #x0000))
(defconstant +ivpv-reg-version+      (+ +ivpv-vme-base+ #x0004))
(defconstant +ivpv-reg-features+     (+ +ivpv-vme-base+ #x0008))
(defconstant +ivpv-reg-ctrl+         (+ +ivpv-vme-base+ #x000C))
(defconstant +ivpv-reg-irq-status+   (+ +ivpv-vme-base+ #x0010))
(defconstant +ivpv-reg-irq-mask+     (+ +ivpv-vme-base+ #x0014))
(defconstant +ivpv-reg-irq-vector+   (+ +ivpv-vme-base+ #x0018))
(defconstant +ivpv-reg-host-mono-lo+ (+ +ivpv-vme-base+ #x001C))
(defconstant +ivpv-reg-host-mono-hi+ (+ +ivpv-vme-base+ #x0020))
(defconstant +ivpv-reg-idle-yield+   (+ +ivpv-vme-base+ #x0040))
(defconstant +ivpv-reg-idle-count+   (+ +ivpv-vme-base+ #x0044))

;;; Univision UDC-3400 VMEbus color graphics probe
(defconstant +univision-vme-base+ #x90000000
  "Default VME A32 byte base address of the Univision UDC-3400 status register.")

(defconstant +univision-board-id+ #xC000
  "Expected Univision UDC-3400 board ID in status register bits <31:16>.")

;;; ============================================================================
;;; Runtime State
;;; ============================================================================

(defvar *ivpv-present* nil
  "Non-NIL when an IVPV paravirtual VMEbus board was detected at #x10000000.")

(defvar *ivpv-idle-enabled* nil
  "Non-NIL when paravirtual idle yielding is currently enabled.")

(defvar *ivpv-idle-yield-us* +ivpv-default-yield-us+
  "Current idle yield duration hint in microseconds written to PV_REG_IDLE_YIELD.")

(defvar *ivpv-version* nil
  "Cached PV_REG_VERSION word from the last successful IVPV probe, or NIL.")

(defvar *ivpv-features* 0
  "Cached PV_REG_FEATURES bitmask from the last successful IVPV probe.")

;;; ============================================================================
;;; Safe VME Bus Helpers
;;; ============================================================================

(defun safe-vme-read (address)
  "Safely read a 32-bit VME A32 word at ADDRESS.
Catches SYS:BUS-ERROR (including CLI::VME-BUS-ERROR) and any other ERROR,
returning NIL without ever entering the debugger."
  (scl:condition-case ()
      (sys:bus-read address)
    (sys:bus-error nil)
    (error nil)))

(defun safe-vme-write (address value)
  "Safely write a 32-bit VME A32 word VALUE to ADDRESS.
Returns T on success or NIL if a VME bus error or other error occurs."
  (scl:condition-case ()
      (progn
        (sys:bus-write address value)
        t)
    (sys:bus-error nil)
    (error nil)))

(defun clamp-yield-us (us)
  "Clamp US into the IVPV hardware range [+IVPV-IDLE-MIN-US+, +IVPV-IDLE-MAX-US+]."
  (max +ivpv-idle-min-us+
       (min +ivpv-idle-max-us+ (truncate us))))

;;; ============================================================================
;;; Hot-Path Idle Yield Hook & Scheduler Advice
;;; ============================================================================

(defun ivpv-idle-yield-hook ()
  "Zero-allocation idle yield hook invoked after PROCESS::IDLE-POLL-WAIT-FUNCTIONS.
Writes *IVPV-IDLE-YIELD-US* to PV_REG_IDLE_YIELD only when IVPV is present,
idle yielding is enabled, scheduling is not inhibited, and the CPU is in normal
emulator trap mode (0).  Uses SCL:IGNORE-ERRORS (stack-allocated handler) and
constant-option SYS:BUS-WRITE (compiled directly to CLI::BUS-WRITE-INTERNAL)
so no heap allocation occurs on the hot idle path."
  (when (and *ivpv-present*
             *ivpv-idle-enabled*
             (null si:inhibit-scheduling-flag)
             (zerop (sys:%trap-mode)))
    (scl:ignore-errors
      (sys:bus-write +ivpv-reg-idle-yield+ *ivpv-idle-yield-us*)))
  nil)

(defun install-idle-yield-advice ()
  "Idempotently install compiled :AFTER advice on PROCESS::IDLE-POLL-WAIT-FUNCTIONS."
  (when (fboundp 'process::idle-poll-wait-functions)
    (let ((si::*advice-compiled-by-default* t))
      (si:advise process::idle-poll-wait-functions :after xl1200-emu-idle-yield nil
        (ivpv-idle-yield-hook))))
  t)

(defun activate-idle-yield ()
  "Install idle-yield advice, write PV_REG_CTRL, and mark idle yield active."
  (install-idle-yield-advice)
  (safe-vme-write +ivpv-reg-ctrl+ (logior +pv-ctrl-enable+ +pv-ctrl-idle-en+))
  (setq *ivpv-idle-enabled* t)
  t)

;;; ============================================================================
;;; Public API
;;; ============================================================================

(defun probe-ivpv (&key (auto-enable t))
  "Probe for the IVPV paravirtual VMEbus board at #x10000000.
Safe on real hardware and emulators without IVPV: VME bus errors are caught
silently without entering the debugger.  When AUTO-ENABLE is true and the board
advertises PV_FEAT_IDLE_YIELD, enables idle yield immediately."
  (let ((magic (safe-vme-read +ivpv-reg-magic+)))
    (cond
      ((and (integerp magic) (= magic +ivpv-magic+))
       (let ((version (safe-vme-read +ivpv-reg-version+))
             (features (safe-vme-read +ivpv-reg-features+)))
         (setq *ivpv-present* t
               *ivpv-version* (if (integerp version) version 0)
               *ivpv-features* (if (integerp features) features 0))
         (if (and auto-enable
                  (logtest *ivpv-features* +pv-feat-idle-yield+))
             (activate-idle-yield)
             (setq *ivpv-idle-enabled* nil))
         t))
      (t
       (setq *ivpv-present* nil
             *ivpv-idle-enabled* nil
             *ivpv-version* nil
             *ivpv-features* 0)
       nil))))

(defun enable-idle-yield (&optional yield-us)
  "Enable IVPV paravirtual idle yield immediately without requiring a reboot.
Optional YIELD-US sets the yield duration hint in microseconds (1..100000).
Returns T if enabled, or NIL if IVPV is not present or lacks idle yield."
  (unless *ivpv-present*
    (probe-ivpv :auto-enable nil))
  (unless (and *ivpv-present*
               (logtest *ivpv-features* +pv-feat-idle-yield+))
    (return-from enable-idle-yield nil))
  (when yield-us
    (setq *ivpv-idle-yield-us* (clamp-yield-us yield-us)))
  (activate-idle-yield))

(defun disable-idle-yield ()
  "Disable IVPV paravirtual idle yield and clear PV_REG_CTRL."
  (setq *ivpv-idle-enabled* nil)
  (when *ivpv-present*
    (safe-vme-write +ivpv-reg-ctrl+ 0))
  nil)

(defun ivpv-idle-count ()
  "Return the 29-bit monotonic idle-yield count from PV_REG_IDLE_COUNT, or NIL."
  (when *ivpv-present*
    (let ((val (safe-vme-read +ivpv-reg-idle-count+)))
      (when (integerp val)
        (ldb (byte 29 0) val)))))

(defun ivpv-host-monotonic-us ()
  "Return the 56-bit host monotonic microsecond clock from IVPV, or NIL.
Reads PV_REG_HOST_MONO_LO first to atomically latch PV_REG_HOST_MONO_HI."
  (when *ivpv-present*
    (let ((lo (safe-vme-read +ivpv-reg-host-mono-lo+)))
      (when (integerp lo)
        (let ((hi (safe-vme-read +ivpv-reg-host-mono-hi+)))
          (when (integerp hi)
            (logior (ash (ldb (byte 28 0) hi) 28)
                    (ldb (byte 28 0) lo))))))))

(defun probe-univision-p ()
  "Safely probe for a Univision UDC-3400 VMEbus color card at #x90000000.
Returns T if status register bits <31:16> match board ID #xC000, else NIL."
  (let ((status (safe-vme-read +univision-vme-base+)))
    (and (integerp status)
         (= (ldb (byte 16 16) status) +univision-board-id+))))

(defun emulator-status (&optional (stream *standard-output*))
  "Print a status report of detected XL1200 emulator VME devices to STREAM."
  (let* ((present *ivpv-present*)
         (ctrl (when present (safe-vme-read +ivpv-reg-ctrl+)))
         (idle-count (when present (ivpv-idle-count)))
         (mono-us (when present (ivpv-host-monotonic-us)))
         (univision-p (probe-univision-p)))
    (format stream "~&XL1200 Emulator Support (IVPV):~%")
    (if present
        (let ((major (ldb (byte 16 16) (or *ivpv-version* 0)))
              (minor (ldb (byte 16 0) (or *ivpv-version* 0))))
          (format stream "  IVPV Board:         Present at VME A32 #x~8,'0X (v~D.~D)~%"
                  +ivpv-vme-base+ major minor)
          (format stream "  Features:           #x~8,'0X~:[~; (IDLE_YIELD)~]~%"
                  *ivpv-features*
                  (logtest *ivpv-features* +pv-feat-idle-yield+))
          (format stream "  Control Register:   ~:[unavailable~;#x~2,'0X~]~%"
                  (integerp ctrl) ctrl)
          (format stream "  Idle Yield:         ~:[Disabled~;Enabled~] (~:D us hint)~%"
                  *ivpv-idle-enabled* *ivpv-idle-yield-us*)
          (format stream "  Idle Yield Count:   ~:[unavailable~;~:D~]~%"
                  (integerp idle-count) idle-count)
          (format stream "  Host Monotonic:     ~:[unavailable~;~:D us~]~%"
                  (integerp mono-us) mono-us))
        (format stream "  IVPV Board:         Not detected at VME A32 #x~8,'0X~%"
                +ivpv-vme-base+))
    (format stream "  Univision UDC-3400: ~:[Not detected~;Present at VME A32 #x~8,'0X~]~%"
            univision-p +univision-vme-base+)
    present))

;;; ============================================================================
;;; Warm-Boot & Load-Time Initialization
;;; ============================================================================

;;; Register on WARM-INITIALIZATION-LIST and execute immediately (:NOW) so
;;; loading XL1200-EMU activates idle yield right away and warm boots / saved
;;; worlds automatically re-probe IVPV without user intervention.
(si:add-initialization "Probe XL1200 Emulator IVPV"
                       '(probe-ivpv :auto-enable t)
                       '(:warm :now))
