;;; -*- Mode: LISP; Syntax: Common-lisp; Package: XL1200-EMU; Base: 10 -*-
;;;
;;; SPDX-License-Identifier: MIT
;;;
;;; Paravirtual VMEbus board (IVPV Waves 1B-3) driver for Genera 8.3 running on
;;; the XL1200 emulator:
;;;   * Wave 1B: Paravirtual Idle Yield (PV_REG_IDLE_YIELD)
;;;   * Wave 2:  Multi-Head Uncaptured Absolute Mouse (wired ISR + :FG 32 daemon)
;;;   * Wave 2:  Host Wall-Clock Time Sync & Host Clipboard Bridge
;;;   * Wave 3:  Hooks for Bidirectional RPC (pv-rpc.lisp), HOST: DMA FS
;;;              (pv-host-fs.lisp), and Optional IVFB Color Screens (ivfb.lisp)
;;;
;;; Safe on real XL1200 hardware and unpatched emulators: VME bus errors during
;;; probing are caught silently without entering the debugger, leaving stock
;;; XL1200 standalone peripherals completely untouched.

;;; ============================================================================
;;; Runtime State
;;; ============================================================================

(defvar *ivpv-present* nil
  "Non-NIL when an IVPV paravirtual VMEbus board was detected at #xFE000000.")

(defvar *ivpv-idle-enabled* nil
  "Non-NIL when paravirtual idle yielding is currently enabled.")

(defvar *ivpv-idle-yield-us* +ivpv-default-yield-us+
  "Current idle yield duration hint in microseconds written to PV_REG_IDLE_YIELD.")

(defvar *ivpv-version* nil
  "Cached PV_REG_VERSION word from the last successful IVPV probe, or NIL.")

(defvar *ivpv-features* 0
  "Cached PV_REG_FEATURES bitmask from the last successful IVPV probe.")

(defvar *ivpv-mouse-enabled* nil
  "Non-NIL when uncaptured multi-head absolute mouse mode is enabled.")

(defvar *ivpv-rpc-enabled* nil
  "Non-NIL when bidirectional shared-memory RPC transport is enabled.")

(defvar *ivpv-irq-installed* nil
  "Non-NIL when the IVPV VMEbus IRQ4 handler is installed.")

(defvar *pv-screen-table* (make-array 5 :initial-element nil)
  "Vector mapping screen_id 0..4 to Genera TV screen objects (0 = B&W console).")

(defvar *pv-wired-dma-area*
  (scl:make-area :name '*pv-wired-dma-area*
                 :gc :static
                 :region-size #o200000)
  "Static GC area for wired IVPV RPC rings, packet pools, and DMA buffers so
wired buffers never reside in dynamic SYS:WORKING-STORAGE-AREA or inhibit GC flips.")

(defvar *pv-clip-wired-buf* nil
  "Pre-allocated 64 KiB wired (unsigned-byte 8) buffer for MMIO host clipboard I/O.")

(defvar *pv-clip-lock* (process:make-lock "PV Clipboard Lock")
  "Lock serializing MMIO host clipboard operations.")

;;; ============================================================================
;;; Safe VME Bus & Wired Memory Helpers
;;; ============================================================================

(defun pv-u32-to-fixnum (value)
  "Convert any 32-bit integer VALUE (including unsigned bignums >= #x80000000)
to a signed 32-bit Ivory fixnum (-#x80000000 .. #x7FFFFFFF) preserving the exact
raw 32-bit two's-complement bit pattern for ART-FIXNUM and SYS:BUS-WRITE."
  (let ((u (ldb (byte 32 0) value)))
    (if (logbitp 31 u)
        (- u #x100000000)
        u)))

(defun safe-vme-read (address)
  "Safely read a 32-bit VME A32 word at ADDRESS as an unsigned 32-bit integer.
Converts unsigned 32-bit bignums (>= #x80000000) to signed 32-bit Ivory fixnums
before calling SYS:BUS-READ.  Catches SYS:BUS-ERROR (including CLI::VME-BUS-ERROR)
and any other ERROR, returning NIL without ever entering the debugger."
  (scl:condition-case ()
      (let ((val (sys:bus-read (pv-u32-to-fixnum address))))
        (if (integerp val)
            (ldb (byte 32 0) val)
            val))
    (sys:bus-error nil)
    (error nil)))

(defun safe-vme-write (address value)
  "Safely write a 32-bit VME A32 word VALUE to ADDRESS.
Converts unsigned 32-bit bignums (>= #x80000000) to signed 32-bit Ivory fixnums
so CLI::BUS-WRITE-INTERNAL (%SET-TAG ... DTP-FIXNUM) preserves all 32 bits.
Returns T on success or NIL if a VME bus error or other error occurs."
  (scl:condition-case ()
      (progn
        (sys:bus-write (pv-u32-to-fixnum address) (pv-u32-to-fixnum value))
        t)
    (sys:bus-error nil)
    (error nil)))

(defun clamp-yield-us (us)
  "Clamp US into the IVPV hardware range [+IVPV-IDLE-MIN-US+, +IVPV-IDLE-MAX-US+]."
  (max +ivpv-idle-min-us+
       (min +ivpv-idle-max-us+ (truncate us))))

(defun pv-array-data-vma (array)
  "Return the unsigned 32-bit Ivory VMA word address of element 0 of wired ARRAY."
  (let ((arr (si::follow-structure-forwarding array)))
    (ldb (byte 32 0)
         (+ (ldb (byte 32 0) (sys:%pointer arr))
            (si::array-data-offset arr)))))

(defun pv-alloc-wired-fixnum-array (length &optional (initial-element 0))
  "Allocate and wire a LENGTH-word 32-bit fixnum array in static *PV-WIRED-DMA-AREA*."
  (let ((arr (make-array length
                         :element-type 'fixnum
                         :initial-element initial-element
                         :area *pv-wired-dma-area*)))
    (si:wire-structure arr)
    arr))

(defun pv-alloc-wired-byte-array (byte-length)
  "Allocate and wire a BYTE-LENGTH (unsigned-byte 8) array in static *PV-WIRED-DMA-AREA*."
  (let ((arr (make-array byte-length
                         :element-type '(unsigned-byte 8)
                         :initial-element 0
                         :area *pv-wired-dma-area*)))
    (si:wire-structure arr)
    arr))

;;; ============================================================================
;;; Hardware Control & Interrupt Management
;;; ============================================================================

(defun compute-ivpv-ctrl-word ()
  "Compute the PV_REG_CTRL bitmask reflecting all currently active IVPV subsystems."
  (if (not (or *ivpv-idle-enabled*
               *ivpv-mouse-enabled*
               *ivpv-rpc-enabled*
               *ivpv-irq-installed*))
      0
      (logior +pv-ctrl-enable+
              (if *ivpv-idle-enabled* +pv-ctrl-idle-en+ 0)
              (if *ivpv-mouse-enabled* +pv-ctrl-abs-mouse-en+ 0)
              (if *ivpv-rpc-enabled*
                  (logior +pv-ctrl-rpc-en+ +pv-ctrl-rpc-vma-mode+)
                  +pv-ctrl-rpc-vma-mode+)
              (if *ivpv-irq-installed* +pv-ctrl-irq-en+ 0))))

(defun compute-ivpv-irq-mask ()
  "Compute the PV_REG_IRQ_MASK bitmask for active IVPV interrupt sources."
  (if (not *ivpv-irq-installed*)
      0
      (logior (if *ivpv-mouse-enabled*
                  (logior +pv-irq-mouse-move+ +pv-irq-mouse-btn+)
                  0)
              (if *ivpv-rpc-enabled* +pv-irq-rpc-rx+ 0)
              (if (logtest *ivpv-features* +pv-feat-clipboard+)
                  +pv-irq-clipboard+
                  0)
              +pv-irq-display-cfg+)))

(defun sync-ivpv-hw-ctrl ()
  "Synchronize PV_REG_IRQ_VECTOR, PV_REG_IRQ_MASK, and PV_REG_CTRL to hardware."
  (when *ivpv-present*
    (safe-vme-write +ivpv-reg-irq-vector+ *pv-wired-irq-vector*)
    (safe-vme-write +ivpv-reg-irq-mask+ (compute-ivpv-irq-mask))
    (safe-vme-write +ivpv-reg-ctrl+ (compute-ivpv-ctrl-word)))
  t)

(defun install-ivpv-irq ()
  "Install PV-VME-INTERRUPT-HANDLER on VME vector #x60 and unmask Merlin-II IRQ4."
  (when *ivpv-present*
    (setq *pv-wired-present* t)
    ;; Clear any stale pending IRQs before unmasking
    (safe-vme-write +ivpv-reg-irq-status+ +pv-irq-mask-all+)
    (safe-vme-write +ivpv-reg-irq-vector+ *pv-wired-irq-vector*)
    ;; Install symbol so VMEbus-interrupt-top-level invokes through wired function cell
    (sys:install-bus-interrupt-handler 'pv-vme-interrupt-handler *pv-wired-irq-vector*)
    (sys:enable-bus-interrupt +ivpv-irq-level+)
    (setq *ivpv-irq-installed* t)
    (sync-ivpv-hw-ctrl))
  *ivpv-irq-installed*)

(defun uninstall-ivpv-irq ()
  "Mask IVPV IRQs and mark interrupt handler inactive."
  (setq *ivpv-irq-installed* nil)
  (when *ivpv-present*
    (safe-vme-write +ivpv-reg-irq-mask+ 0)
    (safe-vme-write +ivpv-reg-irq-status+ +pv-irq-mask-all+)
    (sync-ivpv-hw-ctrl))
  nil)

;;; ============================================================================
;;; Wave 1B: Hot-Path Idle Yield Hook & Scheduler Advice
;;; ============================================================================

(defun ivpv-idle-yield-hook ()
  "Zero-allocation idle yield hook invoked after PROCESS::IDLE-POLL-WAIT-FUNCTIONS.
Writes *IVPV-IDLE-YIELD-US* to PV_REG_IDLE_YIELD only when IVPV is present,
idle yielding is enabled, scheduling is not inhibited, and the CPU is in normal
emulator trap mode (0)."
  (when (and *ivpv-present*
             *ivpv-idle-enabled*
             (null si:inhibit-scheduling-flag)
             (zerop (sys:%trap-mode)))
    (scl:ignore-errors
      (sys:bus-write +ivpv-reg-idle-yield-wired+ *ivpv-idle-yield-us*)))
  nil)

(defun install-idle-yield-advice ()
  "Idempotently install compiled :AFTER advice on PROCESS::IDLE-POLL-WAIT-FUNCTIONS."
  (when (fboundp 'process::idle-poll-wait-functions)
    (let ((si::*advice-compiled-by-default* t))
      (si:advise process::idle-poll-wait-functions :after xl1200-emu-idle-yield nil
        (ivpv-idle-yield-hook))))
  t)

(defun activate-idle-yield ()
  "Install idle-yield advice, update PV_REG_CTRL, and mark idle yield active."
  (install-idle-yield-advice)
  (setq *ivpv-idle-enabled* t)
  (sync-ivpv-hw-ctrl)
  t)

;;; ============================================================================
;;; Wave 2: Multi-Head Uncaptured Mouse & :FG 32 Screen-Switch Daemon
;;; ============================================================================

(defun register-pv-screen (screen-id screen)
  "Register Genera TV SCREEN at SCREEN-ID (0 = B&W main console, 1..4 = IVFB)."
  (when (and (integerp screen-id)
             (>= screen-id 0)
             (< screen-id (length *pv-screen-table*)))
    (setf (aref *pv-screen-table* screen-id) screen))
  screen)

(defun unregister-pv-screen (screen-id)
  "Unregister SCREEN-ID from *PV-SCREEN-TABLE*; warp back to head 0 if active."
  (when (and (integerp screen-id)
             (> screen-id 0)
             (< screen-id (length *pv-screen-table*)))
    (setf (aref *pv-screen-table* screen-id) nil)
    (when (= *pv-active-screen-id* screen-id)
      (setq *pv-active-screen-id* 0)
      (when (and (boundp 'tv:main-screen) tv:main-screen)
        (scl:ignore-errors
          (tv:mouse-set-sheet tv:main-screen)))))
  nil)

(defun pv-screen-switch-daemon-loop ()
  "Preemptive :FG 32 daemon executing TV:MOUSE-SET-SHEET for cross-screen warps."
  (loop
    (process:process-wait "PV Screen Switch"
      #'(lambda () *pv-pending-screen-switch*))
    (let (sid x y)
      (scl:without-interrupts
        (setq sid *pv-pending-screen-id*
              x   *pv-pending-mouse-x*
              y   *pv-pending-mouse-y*
              *pv-pending-screen-switch* nil))
      (scl:ignore-errors
        (let* ((target-screen
                 (or (and (integerp sid)
                          (>= sid 0)
                          (< sid (length *pv-screen-table*))
                          (aref *pv-screen-table* sid))
                     (when (and (eql sid 0) (boundp 'tv:main-screen))
                       tv:main-screen)))
               (resolved-sid (if target-screen sid 0))
               (final-screen (or target-screen
                                 (and (boundp 'tv:main-screen) tv:main-screen))))
          (when final-screen
            (let* ((w (or (scl:ignore-errors (scl:send final-screen :width)) 1152))
                   (h (or (scl:ignore-errors (scl:send final-screen :height)) 900))
                   (cx (max 0 (min (1- w) x)))
                   (cy (max 0 (min (1- h) y))))
              (unless (eq final-screen
                          (scl:ignore-errors (tv:sheet-screen (tv:mouse-sheet tv:main-mouse))))
                (tv:mouse-set-sheet final-screen cx cy))
              (tv:mouse-warp cx cy)
              (setq *pv-active-screen-id* resolved-sid)
              (when (and *pv-ivfb-present-wired*
                         (> resolved-sid 0)
                         (<= resolved-sid +ivfb-max-heads+)
                         (logtest *pv-ivfb-head-cursor-mask* (ash 1 (1- resolved-sid))))
                (pv-wired-update-ivfb-cursor resolved-sid cx cy t)))))))))

(defun ensure-pv-screen-switch-daemon ()
  "Ensure the preemptive :FG 32 PV Mouse Screen Switcher process is running."
  (when (and (boundp 'tv:main-screen) tv:main-screen)
    (register-pv-screen 0 tv:main-screen))
  (let ((proc *pv-screen-switch-process*))
    (when (or (null proc)
              (not (scl:ignore-errors (process:active-p proc))))
      (setq *pv-screen-switch-process*
            (process:process-run-function
              (list :name "PV Mouse Screen Switcher"
                    :priority (process:make-process-priority :fg 32 :preemptive t)
                    :warm-boot-action :flush
                    :flags '(:system-process t :no-run-light t :no-kbd-arrest t))
              #'pv-screen-switch-daemon-loop))))
  *pv-screen-switch-process*)

(defun enable-absolute-mouse ()
  "Enable IVPV uncaptured multi-head absolute mouse mode immediately.
Returns T if enabled, or NIL if IVPV is absent or lacks PV_FEAT_ABS_MOUSE."
  (unless *ivpv-present*
    (probe-ivpv :auto-enable nil))
  (unless (and *ivpv-present*
               (logtest *ivpv-features* +pv-feat-abs-mouse+))
    (return-from enable-absolute-mouse nil))
  (ensure-pv-screen-switch-daemon)
  (setq *pv-active-screen-id* 0
        *pv-pending-screen-switch* nil
        *ivpv-mouse-enabled* t
        *pv-wired-mouse-enabled* t)
  (install-ivpv-irq)
  (sync-ivpv-hw-ctrl)
  t)

(defun disable-absolute-mouse ()
  "Disable IVPV absolute mouse mode and restore legacy relative quadrature mouse."
  (setq *ivpv-mouse-enabled* nil
        *pv-wired-mouse-enabled* nil
        *pv-pending-screen-switch* nil)
  (when *ivpv-present*
    (sync-ivpv-hw-ctrl))
  nil)

;;; ============================================================================
;;; Wave 2: Host Wall-Clock Time Synchronization
;;; ============================================================================

(defun pv-host-time ()
  "Read host wall-clock time from IVPV MMIO registers.
Returns (VALUES universal-time usec tz-offset-minutes valid-p unix-seconds),
or NIL if IVPV is absent or lacks PV_FEAT_HOST_TIME."
  (when (and *ivpv-present*
             (logtest *ivpv-features* +pv-feat-host-time+))
    ;; Reading SEC_LO atomically latches SEC_HI, USEC, and TZ
    (let ((lo (safe-vme-read +ivpv-reg-host-time-sec-lo+)))
      (when (integerp lo)
        (let ((hi   (safe-vme-read +ivpv-reg-host-time-sec-hi+))
              (usec (safe-vme-read +ivpv-reg-host-time-usec+))
              (tz   (safe-vme-read +ivpv-reg-host-time-tz+)))
          (when (and (integerp hi) (integerp usec) (integerp tz))
            (let* ((unix-sec (logior (ash (ldb (byte 28 0) hi) 28)
                                     (ldb (byte 28 0) lo)))
                   (univ (+ unix-sec +unix-to-universal-time-offset+))
                   (tz-min (- (ldb (byte 12 0) tz) +pv-time-tz-bias+))
                   (valid-p (logtest tz +pv-time-tz-valid-bit+)))
              (values univ usec tz-min valid-p unix-sec))))))))

(defun sync-host-time (&key (set-timezone t) (set-calendar-clock nil))
  "Synchronize Genera's timebase (and optionally timezone/RTC) from host wall clock.
Returns the new universal time on success, or NIL if unavailable."
  (multiple-value-bind (univ usec tz-min valid-p)
      (pv-host-time)
    (declare (ignore usec))
    (when (and univ valid-p)
      (when (and set-timezone (integerp tz-min) (fboundp 'time:set-*timezone*))
        ;; Genera TIME:*TIMEZONE* is hours WEST of Greenwich (UTC-5 => +5)
        (scl:ignore-errors
          (time:set-*timezone* (- (/ tz-min 60)))))
      (when (fboundp 'time:initialize-timebase)
        (time:initialize-timebase univ nil))
      (when (and set-calendar-clock (fboundp 'time:set-calendar-clock))
        (scl:ignore-errors
          (time:set-calendar-clock univ)))
      univ)))

;;; ============================================================================
;;; Wave 2: Host Desktop Clipboard Synchronization (MMIO + Kill-Ring)
;;; ============================================================================

(defun ensure-clip-wired-buf ()
  "Allocate and wire the 64 KiB clipboard transfer buffer on demand."
  (unless (and *pv-clip-wired-buf*
               (>= (length *pv-clip-wired-buf*) +pv-clip-max-bytes+))
    (setq *pv-clip-wired-buf* (pv-alloc-wired-byte-array +pv-clip-max-bytes+)))
  *pv-clip-wired-buf*)

(defun pv-unix-bytes-to-lisp-string (buf len)
  "Convert LEN bytes from BUF using Genera's Unix character translation table."
  (let* ((n (max 0 (min len (length buf))))
         (str (make-string n))
         (table (and (boundp 'si:*unix-translation-table*)
                     si:*unix-translation-table*)))
    (dotimes (i n str)
      (let ((b (aref buf i)))
        (setf (char str i)
              (code-char (if table
                             (aref table b)
                             (if (= b 10) (char-code #\Return) b))))))))

(defun pv-lisp-string-to-unix-bytes (str buf)
  "Convert Genera string STR into Unix bytes in BUF; return byte count written."
  (let* ((n (min (length str) (length buf)))
         (table (and (boundp 'si:*unix-translation-table*)
                     si:*unix-translation-table*)))
    (dotimes (i n n)
      (let ((code (logand (char-code (char str i)) #xFF)))
        (setf (aref buf i)
              (if table
                  (aref table code)
                  (if (= code (char-code #\Return)) 10 code)))))))

(defun pv-wait-clip-done (&optional (timeout-60ths 120))
  "Wait for PV_REG_CLIP_STATUS DONE or ERROR bit (handles deferred SDL main-thread ops)."
  (let ((start-time (zl:time)))
    (loop
      (let ((st (safe-vme-read +ivpv-reg-clip-status+)))
        (when (null st)
          (return nil))
        (when (logtest st +pv-clip-status-error+)
          (return nil))
        (when (logtest st +pv-clip-status-done+)
          (return t)))
      (when (>= (time:time-difference (zl:time) start-time) timeout-60ths)
        (return nil))
      (scl:process-allow-schedule))))

(defun get-host-clipboard ()
  "Fetch the host desktop clipboard text as a Genera string, or NIL on failure.
Prefers zero-copy IVPV MMIO clipboard registers, falling back to RPC if available."
  (cond
    ((and *ivpv-present* (logtest *ivpv-features* +pv-feat-clipboard+))
     (process:with-lock (*pv-clip-lock*)
       (let* ((buf (ensure-clip-wired-buf))
              (vma (pv-array-data-vma buf)))
         ;; Ensure VMA mode bit is asserted so host resolves our wired buffer VMA
         (safe-vme-write +ivpv-reg-ctrl+
                         (logior (compute-ivpv-ctrl-word) +pv-ctrl-enable+ +pv-ctrl-rpc-vma-mode+))
         (safe-vme-write +ivpv-reg-clip-pma+ vma)
         (safe-vme-write +ivpv-reg-clip-len+ (length buf))
         (safe-vme-write +ivpv-reg-clip-ctrl+ +pv-clip-op-get+)
         (when (pv-wait-clip-done)
           (let ((actual (safe-vme-read +ivpv-reg-clip-len+)))
             (when (integerp actual)
               (setq *pv-clip-changed-flag* nil)
               (pv-unix-bytes-to-lisp-string buf actual)))))))
    ((and (fboundp 'pv-rpc-ready-p) (pv-rpc-ready-p) (fboundp 'pv-rpc-get-clipboard))
     (pv-rpc-get-clipboard))
    (t nil)))

(defun set-host-clipboard (string)
  "Push Genera STRING to the host desktop clipboard. Returns T on success, NIL otherwise."
  (unless (stringp string)
    (return-from set-host-clipboard nil))
  (cond
    ((and *ivpv-present* (logtest *ivpv-features* +pv-feat-clipboard+))
     (process:with-lock (*pv-clip-lock*)
       (let* ((buf (ensure-clip-wired-buf))
              (vma (pv-array-data-vma buf))
              (len (pv-lisp-string-to-unix-bytes string buf)))
         (safe-vme-write +ivpv-reg-ctrl+
                         (logior (compute-ivpv-ctrl-word) +pv-ctrl-enable+ +pv-ctrl-rpc-vma-mode+))
         (safe-vme-write +ivpv-reg-clip-pma+ vma)
         (safe-vme-write +ivpv-reg-clip-len+ len)
         (safe-vme-write +ivpv-reg-clip-ctrl+ +pv-clip-op-set+)
         (pv-wait-clip-done))))
    ((and (fboundp 'pv-rpc-ready-p) (pv-rpc-ready-p) (fboundp 'pv-rpc-set-clipboard))
     (pv-rpc-set-clipboard string))
    (t nil)))

(defun sync-clipboard-from-host ()
  "Pull host clipboard text and push it onto Genera's ZWEI kill ring.
Returns the pulled string, or NIL if unavailable or empty."
  (let ((text (get-host-clipboard)))
    (when (and (stringp text) (plusp (length text)))
      (when (fboundp 'zwei:kill-ring-push)
        (zwei:kill-ring-push text))
      text)))

(defun sync-clipboard-to-host (&optional string)
  "Push STRING (or the top entry of ZWEI:*KILL-HISTORY*) to the host clipboard.
Returns the pushed string on success, or NIL."
  (let ((text
          (or (and (stringp string) string)
              (when (and (boundp 'zwei:*kill-history*) zwei:*kill-history*)
                (let ((item (scl:ignore-errors (scl:send zwei:*kill-history* :yank))))
                  (typecase item
                    (string item)
                    (t (when (and item (fboundp 'zwei:string-interval))
                         (scl:ignore-errors (zwei:string-interval item))))))))))
    (when (and (stringp text) (set-host-clipboard text))
      text)))

;;; ============================================================================
;;; Public API (Wave 1B Preserved + Waves 2-3 Extensions)
;;; ============================================================================

(defun shutdown-ivpv-before-cold ()
  "Quiesce IVPV subsystems and unwire all DMA/RPC buffers before SI:DISK-SAVE.
Ensures zero wired buffers remain active across cold world saves and lets
(:WARM) re-probe and re-initialize IVPV cleanly on boot."
  (when (fboundp 'stop-pv-rpc)
    (scl:ignore-errors (stop-pv-rpc)))
  (let ((clip-buf *pv-clip-wired-buf*))
    (setq *pv-clip-wired-buf* nil)
    (when clip-buf
      (scl:ignore-errors (si:unwire-structure clip-buf))))
  (let ((proc *pv-screen-switch-process*))
    (setq *pv-screen-switch-process* nil
          *pv-pending-screen-switch* nil)
    (when (and proc (not (eq proc scl:*current-process*)))
      (scl:ignore-errors (process:kill proc))))
  (setq *ivpv-idle-enabled* nil
        *ivpv-mouse-enabled* nil
        *pv-wired-mouse-enabled* nil
        *ivpv-rpc-enabled* nil
        *pv-wired-rpc-enabled* nil
        *ivpv-irq-installed* nil
        *pv-rpc-rx-flag* nil)
  (when *ivpv-present*
    (safe-vme-write +ivpv-reg-irq-mask+ 0)
    (safe-vme-write +ivpv-reg-irq-status+ +pv-irq-mask-all+)
    (safe-vme-write +ivpv-reg-rpc-chan-pma+ 0)
    (safe-vme-write +ivpv-reg-ctrl+ 0))
  (setq *ivpv-present* nil
        *pv-wired-present* nil)
  nil)

(defun probe-ivpv (&key (auto-enable t))
  "Probe for the IVPV paravirtual VMEbus board at #xFE000000.
Safe on real hardware and emulators without IVPV: VME bus errors are caught
silently without entering the debugger.  When AUTO-ENABLE is true, enables
idle yield, uncaptured multi-head mouse, bidirectional RPC, HOST: filesystem,
and probes optional IVFB color heads."
  (let ((magic (safe-vme-read +ivpv-reg-magic+)))
    (cond
      ((and (integerp magic) (= magic +ivpv-magic+))
       (let ((version  (safe-vme-read +ivpv-reg-version+))
             (features (safe-vme-read +ivpv-reg-features+)))
         (setq *ivpv-present* t
               *pv-wired-present* t
               *ivpv-version* (if (integerp version) version 0)
               *ivpv-features* (if (integerp features) features 0))
         (when auto-enable
           (when (logtest *ivpv-features* +pv-feat-idle-yield+)
             (activate-idle-yield))
           (when (logtest *ivpv-features* +pv-feat-abs-mouse+)
             (enable-absolute-mouse))
           (when (and (logtest *ivpv-features* +pv-feat-rpc+)
                      (fboundp 'start-pv-rpc))
             (scl:ignore-errors (start-pv-rpc)))
           (when (and (logtest *ivpv-features* +pv-feat-host-dma+)
                      (fboundp 'register-host-filesystem))
             (scl:ignore-errors (register-host-filesystem)))
           (when (fboundp 'probe-ivfb)
             (scl:ignore-errors (probe-ivfb))))
         t))
      (t
       (setq *ivpv-present* nil
             *pv-wired-present* nil
             *ivpv-idle-enabled* nil
             *ivpv-mouse-enabled* nil
             *pv-wired-mouse-enabled* nil
             *ivpv-rpc-enabled* nil
             *pv-wired-rpc-enabled* nil
             *ivpv-irq-installed* nil
             *ivpv-version* nil
             *ivpv-features* 0)
       (when (fboundp 'probe-ivfb)
         (scl:ignore-errors (probe-ivfb)))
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
  "Disable IVPV paravirtual idle yield (preserving other enabled IVPV features)."
  (setq *ivpv-idle-enabled* nil)
  (when *ivpv-present*
    (sync-ivpv-hw-ctrl))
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

(defun verify-wired-environment (&optional (stream *standard-output*))
  "Verify that all IVPV ISR functions and wired buffers reside in wired memory.
Returns T if all checks pass, NIL otherwise."
  (let ((ok t)
        (fns '(pv-wired-bus-read
               pv-wired-bus-write
               pv-wired-update-ivfb-cursor
               pv-wired-mouse-service
               pv-vme-interrupt-handler
               pv-wired-ring-space
               pv-wired-ring-filled
               pv-wired-ring-put
               pv-wired-ring-take)))
    (dolist (fn fns)
      (let* ((fdef (and (fboundp fn) (symbol-function fn)))
             (wired-p (and fdef
                           (scl:ignore-errors (si:structure-wired-p fdef)))))
        (unless wired-p
          (setq ok nil))
        (when stream
          (format stream "~&  ~32A ~:[NOT WIRED~;wired~]~%" fn wired-p))))
    ok))

(defun format-ivpv-feature-names (features)
  "Format PV_REG_FEATURES bitmask as a human-readable list of feature tags."
  (let ((names nil))
    (when (logtest features +pv-feat-idle-yield+) (push "IDLE_YIELD" names))
    (when (logtest features +pv-feat-abs-mouse+)  (push "ABS_MOUSE" names))
    (when (logtest features +pv-feat-rpc+)        (push "RPC" names))
    (when (logtest features +pv-feat-host-dma+)   (push "HOST_DMA" names))
    (when (logtest features +pv-feat-color-fb+)   (push "COLOR_FB" names))
    (when (logtest features +pv-feat-hw-cursor+)  (push "HW_CURSOR" names))
    (when (logtest features +pv-feat-clipboard+)  (push "CLIPBOARD" names))
    (when (logtest features +pv-feat-host-time+)  (push "HOST_TIME" names))
    (format nil "~{~A~^, ~}" (nreverse names))))

(defun emulator-status (&optional (stream *standard-output*))
  "Print a status report of detected XL1200 emulator VME devices to STREAM."
  (let* ((present *ivpv-present*)
         (ctrl (when present (safe-vme-read +ivpv-reg-ctrl+)))
         (irq-mask (when present (safe-vme-read +ivpv-reg-irq-mask+)))
         (rpc-st (when present (safe-vme-read +ivpv-reg-rpc-status+)))
         (idle-count (when present (ivpv-idle-count)))
         (mono-us (when present (ivpv-host-monotonic-us)))
         (univision-p (probe-univision-p)))
    (format stream "~&XL1200 Emulator Support (IVPV Waves 1B-3 & IVFB):~%")
    (if present
        (let ((major (ldb (byte 16 16) (or *ivpv-version* 0)))
              (minor (ldb (byte 16 0) (or *ivpv-version* 0))))
          (format stream "  IVPV Board:         Present at VME A32 #x~8,'0X (v~D.~D)~%"
                  +ivpv-vme-base+ major minor)
          (format stream "  Features:           #x~8,'0X (~A)~%"
                  *ivpv-features* (format-ivpv-feature-names *ivpv-features*))
          (format stream "  Control Register:   ~:[unavailable~;#x~2,'0X~] (IRQ mask ~:[n/a~;#x~2,'0X~], vec #x~2,'0X)~%"
                  (integerp ctrl) ctrl (integerp irq-mask) irq-mask *pv-wired-irq-vector*)
          (format stream "  Idle Yield:         ~:[Disabled~;Enabled~] (~:D us hint, ~:[n/a~;~:D~] yields)~%"
                  *ivpv-idle-enabled* *ivpv-idle-yield-us*
                  (integerp idle-count) idle-count)
          (format stream "  Absolute Mouse:     ~:[Disabled (relative fallback)~;Enabled~] (active head ~D, ~:D IRQs)~%"
                  *ivpv-mouse-enabled* *pv-active-screen-id* *pv-wired-mouse-irq-count*)
          (format stream "  RPC Channel:        ~:[Disabled~;Enabled~] (status ~:[n/a~;#x~8,'0X~], ~:D RX IRQs)~%"
                  *ivpv-rpc-enabled* (integerp rpc-st) rpc-st *pv-wired-rpc-irq-count*)
          (when (integerp rpc-st)
            (format stream "    Host Agent:       ~:[Not ready~;Ready~], Channel: ~:[Invalid~;Valid~], HOST: FS: ~:[Off~;Ready~], Sidecar: ~:[Off~;Ready~]~%"
                    (logtest rpc-st +pv-rpc-status-host-ready+)
                    (logtest rpc-st +pv-rpc-status-chan-valid+)
                    (logtest rpc-st +pv-rpc-status-fs-ready+)
                    (logtest rpc-st +pv-rpc-status-sidecar-ready+)))
          (format stream "  Host Monotonic:     ~:[unavailable~;~:D us~]~%"
                  (integerp mono-us) mono-us)
          (multiple-value-bind (univ usec tz-min valid-p)
              (pv-host-time)
            (declare (ignore usec))
            (when valid-p
              (format stream "  Host Wall Clock:    ~A (UTC~@D min)~%"
                      (if (fboundp 'time:print-universal-time)
                          (time:print-universal-time univ nil)
                          univ)
                      tz-min))))
        (format stream "  IVPV Board:         Not detected at VME A32 #x~8,'0X~%"
                +ivpv-vme-base+))
    (format stream "  IVFB Color Card:    ~:[Not detected~;Present at VME A32 #x~8,'0X (~D head~:P)~]~%"
            (and (boundp '*ivfb-present*) *ivfb-present*)
            +ivfb-vme-base+
            (if (boundp '*ivfb-head-count*) *ivfb-head-count* 0))
    (format stream "  Univision UDC-3400: ~:[Not detected~;Present at VME A32 #x~8,'0X~]~%"
            univision-p +univision-vme-base+)
    present))
