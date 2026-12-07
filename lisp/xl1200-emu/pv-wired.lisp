;;; -*- Mode: LISP; Syntax: Common-lisp; Package: XL1200-EMU; Base: 10 -*-
;;;
;;; SPDX-License-Identifier: MIT
;;;
;;; Wired VMEbus interrupt fast path, pixel-exact multi-head mouse handler,
;;; IVFB hardware cursor update, and wired RPC ring primitives for XL1200-EMU.
;;;
;;; STRICT WIRED-CODE INVARIANTS:
;;;   * Every function in this file is a SYS:DEFWIREDFUN whose function cell was
;;;     declared :WIRED in pv-defs.lisp.
;;;   * Every global read/written is a SYS:DEFWIREDVAR.
;;;   * Zero consing, zero bignums, zero flavor messages, zero unwired calls.
;;;   * All IVPV registers read here fit in unsigned 29-bit positive fixnums
;;;     (0 .. #x1FFFFFFF).
;;;   * Always compile to .IBIN (SCT:COMPILE-SYSTEM) before loading so
;;;     compiled functions are placed in :WIRED-FUNCTION-AREA.

;;; ============================================================================
;;; Wired Polled VMEbus Accessors (Immune to Direct-Window Aliasing)
;;; ============================================================================

(sys:defwiredfun pv-wired-bus-read (vme-byte-addr)
  ;; CLI::BUS-READ-INTERNAL is itself a SYS:DEFWIREDFUN; constant state/mask=0,
  ;; size=4, offset=0 reads a 32-bit VME A32 word with :SHUFFLE :NONE and zero consing.
  (cli::bus-read-internal vme-byte-addr 0 0 4 0))

(sys:defwiredfun pv-wired-bus-write (vme-byte-addr value)
  ;; CLI::BUS-WRITE-INTERNAL is itself a SYS:DEFWIREDFUN with zero consing.
  (cli::bus-write-internal vme-byte-addr value 0 0 4 0))

;;; ============================================================================
;;; Wired IVFB Hardware Cursor Sprite Position Update
;;; ============================================================================

(sys:defwiredfun pv-wired-update-ivfb-cursor (screen-id x y visible-p)
  (when (and *pv-ivfb-present-wired*
             (> screen-id 0)
             (<= screen-id +ivfb-max-heads+))
    (let* ((head-idx (1- screen-id))
           (reg-addr (+ *pv-ivfb-ctrl-base-wired*
                        +ivfb-head-bank-base+
                        (ash head-idx 8)
                        +ivfb-hreg-cur-ctl+))
           (cx (logand x #xFFF))
           (cy (logand y #xFFF))
           (val (dpb cy (byte 12 13)
                     (dpb cx (byte 12 1)
                          (if visible-p 1 0)))))
      (pv-wired-bus-write reg-addr val)))
  nil)

;;; ============================================================================
;;; Wired Multi-Head Absolute Mouse Fast Path (Screen 0..4)
;;; ============================================================================

(sys:defwiredfun pv-wired-mouse-service ()
  (let* ((xy       (pv-wired-bus-read +ivpv-reg-mouse-xy-wired+))
         (btn-word (pv-wired-bus-read +ivpv-reg-mouse-btn-wired+))
         (x        (ldb (byte 12 0) xy))
         (y        (ldb (byte 12 12) xy))
         (sid      (ldb (byte 4 24) xy))
         (in-win   (ldb (byte 1 28) xy))
         (buttons  (ldb (byte 3 0) btn-word))
         (wheel    (- (ldb (byte 8 3) btn-word) +pv-mouse-wheel-bias+))
         (seq      (ldb (byte 12 16) btn-word)))
    (setq *pv-last-mouse-seq* seq
          *pv-last-wheel-delta* wheel)
    (cond
      ;; Same-screen fast path: update wired mouse coordinates, XOR/HW cursor,
      ;; and button ring buffer in place with zero consing.
      ((= sid *pv-active-screen-id*)
       (let ((wm si::*main-mouse-wired-mouse*))
         (when wm
           (let ((sw (si::wired-mouse-screen-width wm))
                 (sh (si::wired-mouse-screen-height wm)))
             (when (and (sys:fixnump sw) (> sw 0) (>= x sw))
               (setq x (1- sw)))
             (when (and (sys:fixnump sh) (> sh 0) (>= y sh))
               (setq y (1- sh))))
           (when (null (si::wired-mouse-usurped-process wm))
             (when (or (/= x (si::wired-mouse-x-position wm))
                       (/= y (si::wired-mouse-y-position wm)))
               (setf (si::wired-mouse-x-position wm) x
                     (si::wired-mouse-y-position wm) y)
               (si::wired-mouse-handle-cursor wm)
               (si::wakeup-wired-mouse wm))
             (when (/= buttons (si::wired-mouse-last-buttons wm))
               (setf (si::wired-mouse-buttons wm) buttons)
               (si::wired-mouse-handle-buttons wm)))))
       ;; Update optional IVFB hardware cursor sprite on color heads 1..4
       (when (and *pv-ivfb-present-wired*
                  (> sid 0)
                  (<= sid +ivfb-max-heads+)
                  (logtest *pv-ivfb-head-cursor-mask* (ash 1 (1- sid))))
         (pv-wired-update-ivfb-cursor sid x y (= in-win 1))))

      ;; Cross-screen warp path: TV:MOUSE-SET-SHEET cannot run wired (takes
      ;; window-system locks and sends Flavor messages), so stash target head
      ;; and wake the :FG 32 preemptive screen-switch daemon.
      (t
       (let ((old-sid *pv-active-screen-id*))
         (when (and *pv-ivfb-present-wired*
                    (> old-sid 0)
                    (<= old-sid +ivfb-max-heads+)
                    (logtest *pv-ivfb-head-cursor-mask* (ash 1 (1- old-sid))))
           (pv-wired-update-ivfb-cursor old-sid 0 0 nil)))
       (setq *pv-pending-screen-id* sid
             *pv-pending-mouse-x* x
             *pv-pending-mouse-y* y
             *pv-pending-mouse-btn* buttons
             *pv-pending-screen-switch* t)
       (let ((proc *pv-screen-switch-process*))
         (when proc
           (si::aux-process-wakeup proc))))))
  nil)

;;; ============================================================================
;;; Wired VMEbus Interrupt Handler (Default Vector #x60)
;;; ============================================================================

(sys:defwiredfun pv-vme-interrupt-handler (status)
  (declare (ignore status))
  (when *pv-wired-present*
    (setq *pv-wired-irq-count*
          (logand (1+ *pv-wired-irq-count*) #x1FFFFFFF))
    (let ((irq (pv-wired-bus-read +ivpv-reg-irq-status-wired+)))
      (when (not (zerop irq))
        ;; Write-1-to-Clear immediately before servicing so new edge events latch
        (pv-wired-bus-write +ivpv-reg-irq-status-wired+ irq)
        (when (and *pv-wired-mouse-enabled*
                   (logtest irq (logior +pv-irq-mouse-move+ +pv-irq-mouse-btn+)))
          (setq *pv-wired-mouse-irq-count*
                (logand (1+ *pv-wired-mouse-irq-count*) #x1FFFFFFF))
          (pv-wired-mouse-service))
        (when (logtest irq +pv-irq-rpc-rx+)
          (setq *pv-wired-rpc-irq-count*
                (logand (1+ *pv-wired-rpc-irq-count*) #x1FFFFFFF))
          (setq *pv-rpc-rx-flag* t)
          (let ((proc *pv-rpc-dispatch-process*))
            (when proc
              (si::aux-process-wakeup proc))))
        (when (logtest irq +pv-irq-clipboard+)
          (setq *pv-wired-clip-irq-count*
                (logand (1+ *pv-wired-clip-irq-count*) #x1FFFFFFF))
          (setq *pv-clip-changed-flag* t))
        (when (logtest irq +pv-irq-display-cfg+)
          (setq *pv-wired-display-irq-count*
                (logand (1+ *pv-wired-display-irq-count*) #x1FFFFFFF))
          (setq *pv-display-cfg-flag* t)))))
  nil)

;;; ============================================================================
;;; Wired Shared-Memory RPC Ring Helpers (PvRpcRing over Wired ART-FIXNUM Array)
;;; ============================================================================

(sys:defwiredfun pv-wired-ring-space (ring)
  (let* ((cap  (aref ring +pv-rpc-ring-capacity+))
         (put  (aref ring +pv-rpc-ring-put-index+))
         (take (aref ring +pv-rpc-ring-take-index+))
         (diff (- take put 1)))
    (if (< diff 0) (+ diff cap) diff)))

(sys:defwiredfun pv-wired-ring-filled (ring)
  (let* ((cap  (aref ring +pv-rpc-ring-capacity+))
         (put  (aref ring +pv-rpc-ring-put-index+))
         (take (aref ring +pv-rpc-ring-take-index+))
         (diff (- put take)))
    (if (< diff 0) (+ diff cap) diff)))

(sys:defwiredfun pv-wired-ring-put (ring slot-val)
  (let* ((cap  (aref ring +pv-rpc-ring-capacity+))
         (put  (aref ring +pv-rpc-ring-put-index+))
         (take (aref ring +pv-rpc-ring-take-index+))
         (next (1+ put)))
    (when (>= next cap)
      (setq next 0))
    (if (= next take)
        nil
        (progn
          (setf (aref ring (+ +pv-rpc-ring-slots+ put)) slot-val)
          (setf (aref ring +pv-rpc-ring-put-index+) next)
          t))))

(sys:defwiredfun pv-wired-ring-take (ring)
  (let* ((cap  (aref ring +pv-rpc-ring-capacity+))
         (put  (aref ring +pv-rpc-ring-put-index+))
         (take (aref ring +pv-rpc-ring-take-index+)))
    (if (= put take)
        nil
        (let ((val  (aref ring (+ +pv-rpc-ring-slots+ take)))
              (next (1+ take)))
          (when (>= next cap)
            (setq next 0))
          (setf (aref ring +pv-rpc-ring-take-index+) next)
          val))))
