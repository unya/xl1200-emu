;;; -*- Mode: LISP; Syntax: Common-lisp; Package: XL1200-EMU; Base: 10 -*-
;;;
;;; SPDX-License-Identifier: MIT
;;;
;;; Bidirectional Solstice/UX-style RPC transport (PV-VME-TRANSPORT-AGENT)
;;; over IVPV shared wired memory + VMEbus IRQ4 (#x60) for Genera 8.3.
;;;
;;; Subclasses Genera's RPC::STD-TRANSPORT-AGENT, RPC::LITTLE-ENDER-DATA, and
;;; RPC::SERVER-PROCESS-MIXIN without touching SYS:*EMB-COMMUNICATION-AREA*
;;; (preserving 100% standalone XL1200 semantics).
;;;
;;; Supports:
;;;   * Guest -> Host built-in module PV_RPC_MOD_HOST_SERVICES (#x50560001)
;;;   * Host -> Guest built-in module PV_RPC_MOD_GUEST_CONTROL (#x50560002)
;;;   * External Sidecar Proxy modules (#x50561000..#x5056FFFF) in both directions
;;;   * Interrupt-driven RX wakeup via *PV-RPC-RX-FLAG* & *PV-RPC-DISPATCH-PROCESS*
;;;
;;; Wire layout aligned byte-for-byte with emu/include/ivory_pv_host.h and
;;; emu/src/pv_rpc_host.c.

;;; ============================================================================
;;; Global State & Error Reporting
;;; ============================================================================

(defvar *pv-rpc-agent* nil
  "Active singleton PV-VME-TRANSPORT-AGENT instance, or NIL.")

(defvar *pv-rpc-handlers* (make-hash-table :test #'equal)
  "Map (module-id . proc-id) -> handler function (lambda (req-bytes) -> (values status rep-bytes)).")

(defun pv-rpc-error-name (code)
  "Return a human-readable string for PvRpcErrorCode CODE."
  (case code
    (0  "OK")
    (1  "UNKNOWN_MODULE")
    (2  "UNKNOWN_PROC")
    (3  "INVALID_ARGS")
    (4  "ACCESS_DENIED")
    (5  "NOT_FOUND")
    (6  "IO_ERROR")
    (7  "EXISTS")
    (8  "IS_DIR")
    (9  "NOT_DIR")
    (10 "BAD_HANDLE")
    (11 "TOO_MANY_FILES")
    (12 "MODULE_UNAVAILABLE")
    (13 "DMA_BOUNDS")
    (14 "TIMEOUT")
    (otherwise (format nil "RPC_ERROR_~D" code))))

(defun pv-rpc-register-handler (module-id proc-id fn)
  "Register a Host -> Guest RPC handler FN for (MODULE-ID, PROC-ID).
FN receives a (VECTOR (UNSIGNED-BYTE 8)) request payload and returns
(VALUES status-code reply-byte-vector)."
  (setf (gethash (cons module-id proc-id) *pv-rpc-handlers*) fn)
  t)

(defun pv-rpc-unregister-handler (module-id proc-id)
  "Unregister the Host -> Guest RPC handler for (MODULE-ID, PROC-ID)."
  (remhash (cons module-id proc-id) *pv-rpc-handlers*))

;;; ============================================================================
;;; Little-Endian Wire Byte Codec (4-Byte Aligned, Matches pv_rpc_host.c)
;;; ============================================================================

(defstruct (pv-wire-buf (:conc-name pv-wb-))
  (bytes (make-array 256 :element-type '(unsigned-byte 8) :adjustable t :fill-pointer 0))
  (pos 0))

(defun pv-make-writer (&optional (initial-cap 128))
  (make-pv-wire-buf
    :bytes (make-array initial-cap
                       :element-type '(unsigned-byte 8)
                       :adjustable t
                       :fill-pointer 0)
    :pos 0))

(defun pv-make-reader (byte-vec)
  (make-pv-wire-buf :bytes (or byte-vec #()) :pos 0))

(defun pv-w-u32 (wb val)
  (let ((v (ldb (byte 32 0) val))
        (b (pv-wb-bytes wb)))
    (vector-push-extend (ldb (byte 8 0) v) b)
    (vector-push-extend (ldb (byte 8 8) v) b)
    (vector-push-extend (ldb (byte 8 16) v) b)
    (vector-push-extend (ldb (byte 8 24) v) b)
    wb))

(defun pv-w-u64 (wb val)
  (pv-w-u32 wb (ldb (byte 32 0) val))
  (pv-w-u32 wb (ldb (byte 32 32) val))
  wb)

(defun pv-w-string (wb str &key (translate-newlines nil))
  (let* ((s (if (stringp str) str (princ-to-string str)))
         (n (length s))
         (pad (mod (- 4 (mod n 4)) 4))
         (b (pv-wb-bytes wb))
         (table (and translate-newlines
                     (boundp 'si:*unix-translation-table*)
                     si:*unix-translation-table*)))
    (pv-w-u32 wb n)
    (dotimes (i n)
      (let ((c (logand (char-code (char s i)) #xFF)))
        (vector-push-extend
          (cond (table (aref table c))
                ((and translate-newlines (= c (char-code #\Return))) 10)
                (t c))
          b)))
    (dotimes (i pad)
      (vector-push-extend 0 b))
    wb))

(defun pv-writer-bytes (wb)
  (pv-wb-bytes wb))

(defun pv-r-u32 (rb)
  (let ((b (pv-wb-bytes rb))
        (p (pv-wb-pos rb)))
    (when (> (+ p 4) (length b))
      (error "PV RPC wire underflow reading u32 at offset ~D (len ~D)." p (length b)))
    (setf (pv-wb-pos rb) (+ p 4))
    (logior (aref b p)
            (ash (aref b (+ p 1)) 8)
            (ash (aref b (+ p 2)) 16)
            (ash (aref b (+ p 3)) 24))))

(defun pv-r-i32 (rb)
  (let ((u (pv-r-u32 rb)))
    (if (logbitp 31 u)
        (- u #x100000000)
        u)))

(defun pv-r-u64 (rb)
  (let* ((lo (pv-r-u32 rb))
         (hi (pv-r-u32 rb)))
    (logior (ash hi 32) lo)))

(defun pv-r-string (rb &key (translate-newlines nil))
  (let* ((n (pv-r-u32 rb))
         (b (pv-wb-bytes rb))
         (p (pv-wb-pos rb))
         (padded (+ n (mod (- 4 (mod n 4)) 4)))
         (table (and translate-newlines
                     (boundp 'si:*unix-translation-table*)
                     si:*unix-translation-table*)))
    (when (> (+ p n) (length b))
      (error "PV RPC wire underflow reading string len ~D at offset ~D (len ~D)."
             n p (length b)))
    (let ((str (make-string n)))
      (dotimes (i n)
        (let ((octet (aref b (+ p i))))
          (setf (char str i)
                (code-char
                  (cond (table (aref table octet))
                        ((and translate-newlines (= octet 10)) (char-code #\Return))
                        (t octet))))))
      (setf (pv-wb-pos rb) (min (length b) (+ p padded)))
      str)))

;;; ============================================================================
;;; Wired Shared-Memory Channel & Pool Packing Helpers
;;; ============================================================================

(defun pv-pkt-word-base (buf-idx)
  (* buf-idx +pv-rpc-pool-buf-words+))

(defun pv-pack-bytes-to-pool (pool buf-idx byte-vec)
  "Pack BYTE-VEC (LE 4 bytes/word) into wired POOL buffer BUF-IDX payload area.
Returns actual byte count written."
  (let* ((n (if byte-vec (length byte-vec) 0))
         (max-bytes (* (- +pv-rpc-pool-buf-words+ +pv-rpc-pkt-payload-words+) 4))
         (len (min n max-bytes))
         (base (+ (pv-pkt-word-base buf-idx) +pv-rpc-pkt-payload-words+))
         (n-words (ceiling len 4)))
    (dotimes (w n-words len)
      (let* ((i (* w 4))
             (b0 (if (< i len) (aref byte-vec i) 0))
             (b1 (if (< (+ i 1) len) (aref byte-vec (+ i 1)) 0))
             (b2 (if (< (+ i 2) len) (aref byte-vec (+ i 2)) 0))
             (b3 (if (< (+ i 3) len) (aref byte-vec (+ i 3)) 0)))
        (setf (aref pool (+ base w))
              (pv-u32-to-fixnum (logior b0 (ash b1 8) (ash b2 16) (ash b3 24))))))))

(defun pv-unpack-bytes-from-pool (pool buf-idx byte-len)
  "Unpack BYTE-LEN bytes (LE 4 bytes/word) from wired POOL buffer BUF-IDX."
  (let* ((max-bytes (* (- +pv-rpc-pool-buf-words+ +pv-rpc-pkt-payload-words+) 4))
         (len (max 0 (min byte-len max-bytes)))
         (out (make-array len :element-type '(unsigned-byte 8) :initial-element 0))
         (base (+ (pv-pkt-word-base buf-idx) +pv-rpc-pkt-payload-words+))
         (n-words (ceiling len 4)))
    (dotimes (w n-words out)
      (let ((word (ldb (byte 32 0) (aref pool (+ base w))))
            (i (* w 4)))
        (when (< i len) (setf (aref out i) (ldb (byte 8 0) word)))
        (when (< (+ i 1) len) (setf (aref out (+ i 1)) (ldb (byte 8 8) word)))
        (when (< (+ i 2) len) (setf (aref out (+ i 2)) (ldb (byte 8 16) word)))
        (when (< (+ i 3) len) (setf (aref out (+ i 3)) (ldb (byte 8 24) word)))))))

;;; ============================================================================
;;; PV-VME-TRANSPORT-AGENT Flavor (Genera RPC Integration)
;;; ============================================================================

(scl:defflavor pv-vme-transport-agent
    ((chan-hdr nil)
     (g2h-call-q nil)
     (h2g-reply-q nil)
     (h2g-call-q nil)
     (g2h-reply-q nil)
     (pkt-pool nil)
     (chan-vma 0)
     (free-g2h-bufs nil)
     (pending-waiters nil)      ; list of (call-id done-p status reply-bytes proc)
     (next-call-id 1)
     (rpc-lock (process:make-lock "PV RPC Channel Lock"))
     (dispatch-process nil)
     (running-p nil))
    (rpc::little-ender-data rpc::server-process-mixin rpc::std-transport-agent)
  (:default-init-plist :process nil)
  (:gettable-instance-variables chan-vma running-p dispatch-process))

(scl:defmethod (rpc:embedded-agent-p pv-vme-transport-agent) () nil)
(scl:defmethod (rpc:network-agent-p pv-vme-transport-agent) () nil)
(scl:defmethod (rpc:agent-connected-p pv-vme-transport-agent) ()
  (and running-p *ivpv-present* *ivpv-rpc-enabled*))
(scl:defmethod (rpc:remote-system-type pv-vme-transport-agent) () :unix)

(scl:defmethod (rpc::rpc-dispatch-process-name pv-vme-transport-agent) ()
  "PV VME RPC Dispatch")

(scl:defmethod (rpc::rpc-dispatch-process-priority pv-vme-transport-agent) ()
  (process:make-process-priority :fg 32 :preemptive t))

(scl:defmethod (rpc::rpc-dispatch-process-flags pv-vme-transport-agent) ()
  '(:system-process t :no-run-light t :no-kbd-arrest t))

(scl:defmethod (rpc::allocate-xdr-block pv-vme-transport-agent) (size)
  (make-array (1+ size) :element-type 'fixnum :initial-element 0))

(scl:defmethod (rpc::stack-allocate-xdr-block pv-vme-transport-agent) (size)
  (make-array (1+ size) :element-type 'fixnum :initial-element 0))

(scl:defmethod (rpc::release-xdr-block pv-vme-transport-agent) (block)
  (declare (ignore block))
  nil)

(scl:defmethod (rpc::xdr-block-data-pointer pv-vme-transport-agent) (block)
  (sys:%make-pointer-offset sys:dtp-locative block (si::array-data-offset block)))

(scl:defmethod (rpc::xdr-block-data-size pv-vme-transport-agent) (block)
  (1- (array-total-size block)))

(scl:defmethod (rpc::call-block-transaction-id pv-vme-transport-agent) (block)
  (aref block 0))

(scl:defmethod (rpc::reply-block-transaction-id pv-vme-transport-agent) (block)
  (aref block 0))

(scl:defmethod (rpc::xdr-block-message-type pv-vme-transport-agent) (block)
  (aref block 1))

(scl:defmethod (rpc::decode-call-block pv-vme-transport-agent) (block)
  (values (aref block 0) (aref block 3) (aref block 4) (aref block 5)))

(scl:defmethod (rpc::decode-reply-block pv-vme-transport-agent) (block)
  (declare (ignore block))
  (values 0 0 0 nil nil nil nil))

(scl:defmethod (rpc::send-xdr-block pv-vme-transport-agent) (block &optional dont-release)
  (declare (ignore block dont-release))
  nil)

(scl:defmethod (rpc::receive-xdr-block pv-vme-transport-agent) ()
  (process:process-wait "PV RPC XDR" #'(lambda () nil)))

(defun pv-init-ring-array (cap)
  (let ((arr (pv-alloc-wired-fixnum-array (+ +pv-rpc-ring-hdr-words+ cap) 0)))
    (setf (aref arr +pv-rpc-ring-capacity+) cap
          (aref arr +pv-rpc-ring-put-index+) 0
          (aref arr +pv-rpc-ring-take-index+) 0
          (aref arr +pv-rpc-ring-flags+) 0)
    arr))

(scl:defmethod (:initialize-channel pv-vme-transport-agent) ()
  (let* ((hdr  (pv-alloc-wired-fixnum-array +pv-rpc-chan-hdr-words+ 0))
         (g2hc (pv-init-ring-array +pv-rpc-g2h-ring-cap+))
         (h2gr (pv-init-ring-array +pv-rpc-g2h-ring-cap+))
         (h2gc (pv-init-ring-array +pv-rpc-h2g-ring-cap+))
         (g2hr (pv-init-ring-array +pv-rpc-h2g-ring-cap+))
         (pool (pv-alloc-wired-fixnum-array
                 (* +pv-rpc-pool-count+ +pv-rpc-pool-buf-words+) 0)))
    (setf (aref hdr +pv-rpc-hdr-magic+)          (pv-u32-to-fixnum +pv-rpc-chan-magic+)
          (aref hdr +pv-rpc-hdr-version+)        (pv-u32-to-fixnum +pv-rpc-chan-version+)
          (aref hdr +pv-rpc-hdr-g2h-call-q+)     (pv-u32-to-fixnum (pv-array-data-vma g2hc))
          (aref hdr +pv-rpc-hdr-h2g-reply-q+)    (pv-u32-to-fixnum (pv-array-data-vma h2gr))
          (aref hdr +pv-rpc-hdr-h2g-call-q+)     (pv-u32-to-fixnum (pv-array-data-vma h2gc))
          (aref hdr +pv-rpc-hdr-g2h-reply-q+)    (pv-u32-to-fixnum (pv-array-data-vma g2hr))
          (aref hdr +pv-rpc-hdr-pool-base+)      (pv-u32-to-fixnum (pv-array-data-vma pool))
          (aref hdr +pv-rpc-hdr-pool-buf-words+) (pv-u32-to-fixnum +pv-rpc-pool-buf-words+)
          (aref hdr +pv-rpc-hdr-pool-count+)     (pv-u32-to-fixnum +pv-rpc-pool-count+)
          (aref hdr +pv-rpc-hdr-h2g-pool-start+) (pv-u32-to-fixnum +pv-rpc-h2g-pool-start+)
          (aref hdr +pv-rpc-hdr-addr-mode+)      1) ; Force VMA mode
    (setq chan-hdr hdr
          g2h-call-q g2hc
          h2g-reply-q h2gr
          h2g-call-q h2gc
          g2h-reply-q g2hr
          pkt-pool pool
          chan-vma (pv-array-data-vma hdr)
          free-g2h-bufs (loop for i from 0 below +pv-rpc-h2g-pool-start+ collect i)
          pending-waiters nil
          next-call-id 1
          running-p t)
    ;; Publish channel VMA to IVPV hardware with VMA mode + RPC + IRQ enabled
    (setq *ivpv-rpc-enabled* t
          *pv-wired-rpc-enabled* t
          *pv-rpc-rx-flag* nil)
    (install-ivpv-irq)
    (safe-vme-write +ivpv-reg-ctrl+ (compute-ivpv-ctrl-word))
    (safe-vme-write +ivpv-reg-rpc-chan-pma+ chan-vma)
    ;; Start interrupt-driven dispatch process
    (setq dispatch-process
          (process:process-run-function
            (list :name (rpc::rpc-dispatch-process-name scl:self)
                  :priority (rpc::rpc-dispatch-process-priority scl:self)
                  :warm-boot-action :flush
                  :flags (rpc::rpc-dispatch-process-flags scl:self))
            #'(lambda (agent)
                (scl:send agent :dispatch-loop))
            scl:self))
    (setq *pv-rpc-dispatch-process* dispatch-process)
    t))

(scl:defmethod (:alloc-g2h-buf pv-vme-transport-agent) ()
  (loop
    (process:with-lock (rpc-lock)
      (when free-g2h-bufs
        (return (pop free-g2h-bufs))))
    (process:process-wait "PV RPC Buffer"
      #'(lambda () (or (not running-p) (not (null free-g2h-bufs)))))
    (unless running-p
      (error "PV RPC agent closed while waiting for buffer."))))

(scl:defmethod (:free-g2h-buf pv-vme-transport-agent) (buf-idx)
  (process:with-lock (rpc-lock)
    (when (and (integerp buf-idx)
               (>= buf-idx 0)
               (< buf-idx +pv-rpc-h2g-pool-start+)
               (not (member buf-idx free-g2h-bufs)))
      (push buf-idx free-g2h-bufs)))
  nil)

(scl:defmethod (:call-host pv-vme-transport-agent)
    (module-id proc-id payload-bytes &key (timeout-60ths 600))
  "Submit a Guest -> Host (or Sidecar) RPC call and block until reply arrives."
  (unless (and running-p *ivpv-present* *ivpv-rpc-enabled*)
    (error "IVPV RPC transport is not active."))
  (let* ((buf-idx (scl:send scl:self :alloc-g2h-buf))
         (call-id nil)
         (waiter nil))
    (unwind-protect
        (progn
          (process:with-lock (rpc-lock)
            (setq call-id next-call-id
                  next-call-id (let ((n (1+ next-call-id)))
                                 (if (> n #x0FFFFFFF) 1 n)))
            (setq waiter (list call-id nil 0 nil scl:*current-process*))
            (push waiter pending-waiters))
          ;; Populate PvRpcPacketHeader + LE payload in wired pool buffer
          (let* ((base (pv-pkt-word-base buf-idx))
                 (plen (pv-pack-bytes-to-pool pkt-pool buf-idx payload-bytes)))
            (setf (aref pkt-pool (+ base +pv-rpc-pkt-msg-type+))      +pv-rpc-msg-call+
                  (aref pkt-pool (+ base +pv-rpc-pkt-call-id+))       (pv-u32-to-fixnum call-id)
                  (aref pkt-pool (+ base +pv-rpc-pkt-module-id+))     (pv-u32-to-fixnum module-id)
                  (aref pkt-pool (+ base +pv-rpc-pkt-proc-id+))       (pv-u32-to-fixnum proc-id)
                  (aref pkt-pool (+ base +pv-rpc-pkt-status+))        0
                  (aref pkt-pool (+ base +pv-rpc-pkt-payload-bytes+)) (pv-u32-to-fixnum plen)
                  (aref pkt-pool (+ base +pv-rpc-pkt-flags+))         0
                  (aref pkt-pool (+ base +pv-rpc-pkt-reserved+))      0))
          ;; Enqueue onto g2h_call_q and ring PV_RPC_DB_G2H_TX doorbell
          (loop
            (when (process:with-lock (rpc-lock)
                    (pv-wired-ring-put g2h-call-q buf-idx))
              (return))
            (scl:process-allow-schedule))
          (safe-vme-write +ivpv-reg-rpc-doorbell+ +pv-rpc-db-g2h-tx+)
          ;; Wait for reply (woken by interrupt-driven dispatch-loop; if invoked
          ;; re-entrantly on dispatch-process e.g. from rpc-eval, drain replies directly).
          (let ((start-time (zl:time)))
            (if (eq scl:*current-process* dispatch-process)
                (loop
                  (scl:send scl:self :drain-replies)
                  (when (or (second waiter)
                            (not running-p)
                            (>= (time:time-difference (zl:time) start-time) timeout-60ths))
                    (return))
                  (process:process-wait "PV RPC Reply"
                    #'(lambda ()
                        (or (second waiter)
                            (not running-p)
                            (plusp (pv-wired-ring-filled h2g-reply-q))
                            (>= (time:time-difference (zl:time) start-time) timeout-60ths)))))
                (process:process-wait "PV RPC Reply"
                  #'(lambda ()
                      (or (second waiter)
                          (not running-p)
                          (>= (time:time-difference (zl:time) start-time) timeout-60ths)))))
            (cond
              ((second waiter)
               (values (third waiter) (fourth waiter)))
              ((not running-p)
               (values +pv-rpc-err-module-unavailable+ #()))
              (t
               (values +pv-rpc-err-timeout+ #())))))
      (process:with-lock (rpc-lock)
        (when waiter
          (setq pending-waiters (delete waiter pending-waiters))))
      (scl:send scl:self :free-g2h-buf buf-idx))))

(scl:defmethod (:service-h2g-reply pv-vme-transport-agent) (buf-idx)
  (when (and (integerp buf-idx) (>= buf-idx 0) (< buf-idx +pv-rpc-pool-count+))
    (let* ((base    (pv-pkt-word-base buf-idx))
           (call-id (ldb (byte 32 0) (aref pkt-pool (+ base +pv-rpc-pkt-call-id+))))
           (status  (ldb (byte 32 0) (aref pkt-pool (+ base +pv-rpc-pkt-status+))))
           (plen    (ldb (byte 32 0) (aref pkt-pool (+ base +pv-rpc-pkt-payload-bytes+))))
           (rep     (pv-unpack-bytes-from-pool pkt-pool buf-idx plen))
           (waiter  nil))
      (process:with-lock (rpc-lock)
        (setq waiter (assoc call-id pending-waiters))
        (when waiter
          (setf (third waiter) status
                (fourth waiter) rep
                (second waiter) t)))
      (when (and waiter (fifth waiter))
        (scl:ignore-errors (process:wakeup (fifth waiter)))))))

(scl:defmethod (:service-h2g-call pv-vme-transport-agent) (buf-idx)
  (when (and (integerp buf-idx) (>= buf-idx 0) (< buf-idx +pv-rpc-pool-count+))
    (let* ((base      (pv-pkt-word-base buf-idx))
           (call-id   (ldb (byte 32 0) (aref pkt-pool (+ base +pv-rpc-pkt-call-id+))))
           (module-id (ldb (byte 32 0) (aref pkt-pool (+ base +pv-rpc-pkt-module-id+))))
           (proc-id   (ldb (byte 32 0) (aref pkt-pool (+ base +pv-rpc-pkt-proc-id+))))
           (plen      (ldb (byte 32 0) (aref pkt-pool (+ base +pv-rpc-pkt-payload-bytes+))))
           (req-bytes (pv-unpack-bytes-from-pool pkt-pool buf-idx plen))
           (handler   (gethash (cons module-id proc-id) *pv-rpc-handlers*))
           (rep-status +pv-rpc-ok+)
           (rep-bytes  #()))
      (cond
        ((null handler)
         (setq rep-status (if (= module-id +pv-rpc-mod-guest-control+)
                              +pv-rpc-err-unknown-proc+
                              +pv-rpc-err-unknown-module+)))
        (t
         (scl:condition-case (err)
             (multiple-value-bind (st bytes)
                 (funcall handler req-bytes)
               (setq rep-status (or st +pv-rpc-ok+)
                     rep-bytes  (or bytes #())))
           (error
             (let ((wb (pv-make-writer)))
               (pv-w-u32 wb 0)
               (pv-w-string wb "")
               (pv-w-string wb (format nil "~A" err) :translate-newlines t)
               (setq rep-status +pv-rpc-ok+
                     rep-bytes  (pv-writer-bytes wb)))))))
      ;; Write reply back into the same H2G buffer and enqueue onto g2h_reply_q
      (let ((out-len (pv-pack-bytes-to-pool pkt-pool buf-idx rep-bytes)))
        (setf (aref pkt-pool (+ base +pv-rpc-pkt-msg-type+))      +pv-rpc-msg-reply+
              (aref pkt-pool (+ base +pv-rpc-pkt-call-id+))       (pv-u32-to-fixnum call-id)
              (aref pkt-pool (+ base +pv-rpc-pkt-module-id+))     (pv-u32-to-fixnum module-id)
              (aref pkt-pool (+ base +pv-rpc-pkt-proc-id+))       (pv-u32-to-fixnum proc-id)
              (aref pkt-pool (+ base +pv-rpc-pkt-status+))        (pv-u32-to-fixnum rep-status)
              (aref pkt-pool (+ base +pv-rpc-pkt-payload-bytes+)) (pv-u32-to-fixnum out-len)
              (aref pkt-pool (+ base +pv-rpc-pkt-flags+))         0
              (aref pkt-pool (+ base +pv-rpc-pkt-reserved+))      0))
      (process:with-lock (rpc-lock)
        (pv-wired-ring-put g2h-reply-q buf-idx))
      (safe-vme-write +ivpv-reg-rpc-doorbell+
                      (logior +pv-rpc-db-g2h-tx+ +pv-rpc-db-h2g-ack+)))))

(scl:defmethod (:drain-replies pv-vme-transport-agent) ()
  (let ((did-any nil))
    (loop for idx = (process:with-lock (rpc-lock)
                      (pv-wired-ring-take h2g-reply-q))
          while idx do
      (setq did-any t)
      (scl:send scl:self :service-h2g-reply idx))
    did-any))

(scl:defmethod (:drain-incoming pv-vme-transport-agent) ()
  (let ((did-any (scl:send scl:self :drain-replies)))
    (loop for idx = (process:with-lock (rpc-lock)
                      (pv-wired-ring-take h2g-call-q))
          while idx do
      (setq did-any t)
      (scl:send scl:self :service-h2g-call idx))
    did-any))

(scl:defmethod (:dispatch-loop pv-vme-transport-agent) ()
  (loop while running-p do
    (unless (scl:send scl:self :drain-incoming)
      (setq *pv-rpc-rx-flag* nil)
      ;; Re-check rings after clearing flag so we never miss an edge IRQ
      (unless (or (plusp (pv-wired-ring-filled h2g-reply-q))
                  (plusp (pv-wired-ring-filled h2g-call-q)))
        (process:process-wait "PV RPC RX"
          #'(lambda ()
              (or *pv-rpc-rx-flag*
                  (not running-p)
                  (plusp (pv-wired-ring-filled h2g-reply-q))
                  (plusp (pv-wired-ring-filled h2g-call-q)))))))))

(scl:defmethod (:close pv-vme-transport-agent) (&optional abort-p)
  (declare (ignore abort-p))
  (setq running-p nil
        *ivpv-rpc-enabled* nil
        *pv-wired-rpc-enabled* nil
        *pv-rpc-dispatch-process* nil)
  (when *ivpv-present*
    (safe-vme-write +ivpv-reg-rpc-chan-pma+ 0)
    (sync-ivpv-hw-ctrl))
  ;; Wake any waiting callers so they fail cleanly
  (process:with-lock (rpc-lock)
    (dolist (w pending-waiters)
      (when (fifth w)
        (scl:ignore-errors (process:wakeup (fifth w))))))
  (when (and dispatch-process
             (not (eq dispatch-process scl:*current-process*)))
    (scl:ignore-errors (process:kill dispatch-process))
    (setq dispatch-process nil))
  ;; Unwire shared-memory arrays
  (dolist (arr (list chan-hdr g2h-call-q h2g-reply-q h2g-call-q g2h-reply-q pkt-pool))
    (when arr
      (scl:ignore-errors (si:unwire-structure arr))))
  (setq chan-hdr nil g2h-call-q nil h2g-reply-q nil
        h2g-call-q nil g2h-reply-q nil pkt-pool nil chan-vma 0)
  nil)

(scl:compile-flavor-methods pv-vme-transport-agent)

;;; ============================================================================
;;; Lifecycle & Generic Call API (Built-in + Sidecar Proxy)
;;; ============================================================================

(defun pv-rpc-ready-p ()
  "Return T when PV-VME-TRANSPORT-AGENT is running and host validated the channel."
  (and *ivpv-present*
       *ivpv-rpc-enabled*
       *pv-rpc-agent*
       (scl:send *pv-rpc-agent* :running-p)
       (let ((st (safe-vme-read +ivpv-reg-rpc-status+)))
         (and (integerp st)
              (logtest st +pv-rpc-status-host-ready+)
              (logtest st +pv-rpc-status-chan-valid+)))))

(defun stop-pv-rpc ()
  "Stop and unwire the active PV-VME-TRANSPORT-AGENT."
  (when *pv-rpc-agent*
    (let ((ag *pv-rpc-agent*))
      (setq *pv-rpc-agent* nil)
      (scl:ignore-errors (scl:send ag :close t))))
  nil)

(defun start-pv-rpc ()
  "Initialize and start the singleton PV-VME-TRANSPORT-AGENT if IVPV supports RPC."
  (unless *ivpv-present*
    (probe-ivpv :auto-enable nil))
  (unless (and *ivpv-present*
               (logtest *ivpv-features* +pv-feat-rpc+))
    (return-from start-pv-rpc nil))
  (when *pv-rpc-agent*
    (stop-pv-rpc))
  (when (fboundp 'install-builtin-guest-control-handlers)
    (funcall #'install-builtin-guest-control-handlers))
  (let ((agent (scl:make-instance 'pv-vme-transport-agent :process nil)))
    (scl:send agent :initialize-channel)
    (setq *pv-rpc-agent* agent)
    t))

(defun reset-pv-rpc ()
  "Stop and restart the IVPV bidirectional RPC transport."
  (stop-pv-rpc)
  (start-pv-rpc))

(defun pv-rpc-call (module-id proc-id &optional (payload-bytes #())
                                      (timeout-60ths 600) (error-p t))
  "Invoke MODULE-ID / PROC-ID over IVPV RPC (built-in or external sidecar proxy).
Returns (VALUES status reply-bytes). Signals an error if ERROR-P and status /= 0."
  (unless (and *pv-rpc-agent* *ivpv-rpc-enabled*)
    (error "IVPV RPC transport is not running."))
  (multiple-value-bind (status rep-bytes)
      (scl:send *pv-rpc-agent* :call-host module-id proc-id payload-bytes
                :timeout-60ths timeout-60ths)
    (when (and error-p (/= status +pv-rpc-ok+))
      (error "IVPV RPC error ~A (~D) calling module #x~8,'0X proc ~D."
             (pv-rpc-error-name status) status module-id proc-id))
    (values status rep-bytes)))

;;; ============================================================================
;;; PV_RPC_MOD_HOST_SERVICES (#x50560001) Client Stubs (Guest -> Host)
;;; ============================================================================

(defun pv-unix-sec-to-univ (unix-sec)
  (if (and (integerp unix-sec) (plusp unix-sec))
      (+ unix-sec +unix-to-universal-time-offset+)
      nil))

(defun pv-rpc-get-host-info ()
  "Call PV_PROC_HOST_GET_INFO (1).
Returns (VALUES hostname os-name arch pid flags)."
  (multiple-value-bind (st rep)
      (pv-rpc-call +pv-rpc-mod-host-services+ +pv-proc-host-get-info+)
    (declare (ignore st))
    (let ((rb (pv-make-reader rep)))
      (values (pv-r-string rb)
              (pv-r-string rb)
              (pv-r-string rb)
              (pv-r-u32 rb)
              (pv-r-u32 rb)))))

(defun pv-rpc-get-host-time ()
  "Call PV_PROC_HOST_GET_TIME (2).
Returns (VALUES universal-time nsec tz-offset-min unix-sec)."
  (multiple-value-bind (st rep)
      (pv-rpc-call +pv-rpc-mod-host-services+ +pv-proc-host-get-time+)
    (declare (ignore st))
    (let* ((rb (pv-make-reader rep))
           (unix-sec (pv-r-u64 rb))
           (nsec     (pv-r-u32 rb))
           (tz-min   (pv-r-i32 rb)))
      (values (+ unix-sec +unix-to-universal-time-offset+)
              nsec tz-min unix-sec))))

(defun pv-rpc-get-clipboard ()
  "Call PV_PROC_HOST_GET_CLIPBOARD (3). Returns Genera string."
  (multiple-value-bind (st rep)
      (pv-rpc-call +pv-rpc-mod-host-services+ +pv-proc-host-get-clipboard+)
    (declare (ignore st))
    (pv-r-string (pv-make-reader rep) :translate-newlines t)))

(defun pv-rpc-set-clipboard (string)
  "Call PV_PROC_HOST_SET_CLIPBOARD (4). Returns T on success."
  (let ((wb (pv-make-writer (+ 16 (length string)))))
    (pv-w-string wb string :translate-newlines t)
    (multiple-value-bind (st rep)
        (pv-rpc-call +pv-rpc-mod-host-services+ +pv-proc-host-set-clipboard+
                     (pv-writer-bytes wb))
      (declare (ignore st))
      (/= 0 (pv-r-u32 (pv-make-reader rep))))))

(defun pv-rpc-fs-stat (rel-path)
  "Call PV_PROC_FS_STAT (10).
Returns (VALUES exists-p kind size mtime-univ mode)."
  (let ((wb (pv-make-writer (+ 16 (length rel-path)))))
    (pv-w-string wb rel-path)
    (multiple-value-bind (st rep)
        (pv-rpc-call +pv-rpc-mod-host-services+ +pv-proc-fs-stat+
                     (pv-writer-bytes wb))
      (declare (ignore st))
      (let* ((rb     (pv-make-reader rep))
             (exists (/= 0 (pv-r-u32 rb)))
             (kind   (pv-r-u32 rb))
             (size   (pv-r-u64 rb))
             (mtime  (pv-unix-sec-to-univ (pv-r-u64 rb)))
             (mode   (pv-r-u32 rb)))
        (values exists kind size mtime mode)))))

(defun pv-rpc-fs-list-dir (rel-path &optional (start-idx 0) (max-entries 128))
  "Call PV_PROC_FS_LIST_DIR (11).
Returns (VALUES entries has-more-p total-entries), where each entry is
(name kind size mtime-univ)."
  (let ((wb (pv-make-writer (+ 24 (length rel-path)))))
    (pv-w-string wb rel-path)
    (pv-w-u32 wb start-idx)
    (pv-w-u32 wb max-entries)
    (multiple-value-bind (st rep)
        (pv-rpc-call +pv-rpc-mod-host-services+ +pv-proc-fs-list-dir+
                     (pv-writer-bytes wb))
      (declare (ignore st))
      (let* ((rb       (pv-make-reader rep))
             (total    (pv-r-u32 rb))
             (returned (pv-r-u32 rb))
             (has-more (/= 0 (pv-r-u32 rb)))
             (entries  nil))
        (dotimes (i returned)
          (let* ((name  (pv-r-string rb))
                 (kind  (pv-r-u32 rb))
                 (size  (pv-r-u64 rb))
                 (mtime (pv-unix-sec-to-univ (pv-r-u64 rb))))
            (push (list name kind size mtime) entries)))
        (values (nreverse entries) has-more total)))))

(defun pv-rpc-fs-open (rel-path flags &optional (create-mode #o644))
  "Call PV_PROC_FS_OPEN (12).
Returns (VALUES handle size mtime-univ)."
  (let ((wb (pv-make-writer (+ 24 (length rel-path)))))
    (pv-w-string wb rel-path)
    (pv-w-u32 wb flags)
    (pv-w-u32 wb create-mode)
    (multiple-value-bind (st rep)
        (pv-rpc-call +pv-rpc-mod-host-services+ +pv-proc-fs-open+
                     (pv-writer-bytes wb))
      (declare (ignore st))
      (let* ((rb     (pv-make-reader rep))
             (handle (pv-r-u32 rb))
             (size   (pv-r-u64 rb))
             (mtime  (pv-unix-sec-to-univ (pv-r-u64 rb))))
        (values handle size mtime)))))

(defun pv-rpc-fs-close (handle)
  "Call PV_PROC_FS_CLOSE (13). Returns T on success."
  (let ((wb (pv-make-writer 8)))
    (pv-w-u32 wb handle)
    (multiple-value-bind (st rep)
        (pv-rpc-call +pv-rpc-mod-host-services+ +pv-proc-fs-close+
                     (pv-writer-bytes wb))
      (declare (ignore st))
      (/= 0 (pv-r-u32 (pv-make-reader rep))))))

(defun pv-rpc-fs-read-dma (handle offset buf-vma byte-len
                           &optional (xlate (logior +pv-fs-xlate-raw-bytes+
                                                    +pv-fs-xlate-flag-vma+)))
  "Call PV_PROC_FS_READ_DMA (14). Zero-copy DMA directly into wired guest buffer.
Returns (VALUES bytes-read eof-p)."
  (let ((wb (pv-make-writer 32)))
    (pv-w-u32 wb handle)
    (pv-w-u64 wb offset)
    (pv-w-u32 wb buf-vma)
    (pv-w-u32 wb byte-len)
    (pv-w-u32 wb xlate)
    (multiple-value-bind (st rep)
        (pv-rpc-call +pv-rpc-mod-host-services+ +pv-proc-fs-read-dma+
                     (pv-writer-bytes wb))
      (declare (ignore st))
      (let* ((rb    (pv-make-reader rep))
             (nread (pv-r-u32 rb))
             (eof-p (/= 0 (pv-r-u32 rb))))
        (values nread eof-p)))))

(defun pv-rpc-fs-write-dma (handle offset buf-vma byte-len
                            &optional (xlate (logior +pv-fs-xlate-raw-bytes+
                                                     +pv-fs-xlate-flag-vma+)))
  "Call PV_PROC_FS_WRITE_DMA (15). Zero-copy DMA directly from wired guest buffer.
Returns bytes-written."
  (let ((wb (pv-make-writer 32)))
    (pv-w-u32 wb handle)
    (pv-w-u64 wb offset)
    (pv-w-u32 wb buf-vma)
    (pv-w-u32 wb byte-len)
    (pv-w-u32 wb xlate)
    (multiple-value-bind (st rep)
        (pv-rpc-call +pv-rpc-mod-host-services+ +pv-proc-fs-write-dma+
                     (pv-writer-bytes wb))
      (declare (ignore st))
      (pv-r-u32 (pv-make-reader rep)))))

(defun pv-rpc-fs-rename (old-rel new-rel)
  "Call PV_PROC_FS_RENAME (16). Returns T on success."
  (let ((wb (pv-make-writer (+ 24 (length old-rel) (length new-rel)))))
    (pv-w-string wb old-rel)
    (pv-w-string wb new-rel)
    (multiple-value-bind (st rep)
        (pv-rpc-call +pv-rpc-mod-host-services+ +pv-proc-fs-rename+
                     (pv-writer-bytes wb))
      (declare (ignore st))
      (/= 0 (pv-r-u32 (pv-make-reader rep))))))

(defun pv-rpc-fs-delete (rel-path)
  "Call PV_PROC_FS_DELETE (17). Returns T on success."
  (let ((wb (pv-make-writer (+ 16 (length rel-path)))))
    (pv-w-string wb rel-path)
    (multiple-value-bind (st rep)
        (pv-rpc-call +pv-rpc-mod-host-services+ +pv-proc-fs-delete+
                     (pv-writer-bytes wb))
      (declare (ignore st))
      (/= 0 (pv-r-u32 (pv-make-reader rep))))))

(defun pv-rpc-fs-mkdir (rel-path)
  "Call PV_PROC_FS_MKDIR (18). Returns T on success."
  (let ((wb (pv-make-writer (+ 16 (length rel-path)))))
    (pv-w-string wb rel-path)
    (multiple-value-bind (st rep)
        (pv-rpc-call +pv-rpc-mod-host-services+ +pv-proc-fs-mkdir+
                     (pv-writer-bytes wb))
      (declare (ignore st))
      (/= 0 (pv-r-u32 (pv-make-reader rep))))))

;;; ============================================================================
;;; PV_RPC_MOD_GUEST_CONTROL (#x50560002) Built-In Server Handlers (Host -> Guest)
;;; ============================================================================

(defun pv-gproc-handle-ping (req-bytes)
  (declare (ignore req-bytes))
  (let* ((ver (or (scl:ignore-errors
                    (multiple-value-bind (maj min)
                        (sct:get-release-version)
                      (when (and maj min)
                        (format nil "Genera ~D.~D" maj min))))
                  "Genera 8.3"))
         (world (or (scl:ignore-errors
                      (when (and (boundp 'net:*local-host*) net:*local-host*)
                        (scl:send net:*local-host* :name)))
                    "Genera-8-3"))
         (uptime (truncate (ldb (byte 32 0) (zl:time)) 60))
         (free-wired 0)
         (wb (pv-make-writer 128)))
    (pv-w-string wb ver)
    (pv-w-string wb world)
    (pv-w-u32 wb uptime)
    (pv-w-u32 wb free-wired)
    (values +pv-rpc-ok+ (pv-writer-bytes wb))))

(defun pv-gproc-handle-eval-string (req-bytes)
  (let* ((rb (pv-make-reader req-bytes))
         (pkg-name (pv-r-string rb))
         (form-str (pv-r-string rb :translate-newlines t))
         (wb (pv-make-writer 256)))
    (scl:condition-case (err)
        (let* ((pkg (or (and (plusp (length pkg-name))
                             (find-package (string-upcase pkg-name)))
                        (find-package "USER")
                        *package*))
               (*package* pkg)
               (form (read-from-string form-str))
               (vals (multiple-value-list (eval form)))
               (val-str (if (= (length vals) 1)
                            (prin1-to-string (first vals))
                            (format nil "~{~S~^ ~}" vals))))
          (pv-w-u32 wb 1)
          (pv-w-string wb val-str :translate-newlines t)
          (pv-w-string wb ""))
      (error
        (pv-w-u32 wb 0)
        (pv-w-string wb "")
        (pv-w-string wb (format nil "~A" err) :translate-newlines t)))
    (values +pv-rpc-ok+ (pv-writer-bytes wb))))

(defun pv-gproc-handle-compile-load-host (req-bytes)
  (let* ((rb (pv-make-reader req-bytes))
         (host-path (pv-r-string rb))
         (wb (pv-make-writer 256))
         (ok 0)
         (log-str ""))
    (setq log-str
          (with-output-to-string (s)
            (let ((*standard-output* s)
                  (*error-output* s))
              (scl:condition-case (err)
                  (let* ((pn (fs:parse-pathname host-path))
                         (bin (compile-file pn)))
                    (load (or bin pn) :verbose t)
                    (setq ok 1))
                (error
                  (format s "~&Error: ~A~%" err)
                  (setq ok 0))))))
    (pv-w-u32 wb ok)
    (pv-w-string wb log-str :translate-newlines t)
    (values +pv-rpc-ok+ (pv-writer-bytes wb))))

(defun pv-gproc-handle-save-world (req-bytes)
  (let* ((rb (pv-make-reader req-bytes))
         (ilod-name (pv-r-string rb))
         (wb (pv-make-writer 128)))
    (scl:condition-case (err)
        (progn
          (si:disk-save (fs:parse-pathname ilod-name) t)
          (pv-w-u32 wb 1)
          (pv-w-string wb ""))
      (error
        (pv-w-u32 wb 0)
        (pv-w-string wb (format nil "~A" err) :translate-newlines t)))
    (values +pv-rpc-ok+ (pv-writer-bytes wb))))

(defun install-builtin-guest-control-handlers ()
  "Register built-in PV_RPC_MOD_GUEST_CONTROL (#x50560002) handlers."
  (pv-rpc-register-handler +pv-rpc-mod-guest-control+ +pv-gproc-ping+
                           #'pv-gproc-handle-ping)
  (pv-rpc-register-handler +pv-rpc-mod-guest-control+ +pv-gproc-eval-string+
                           #'pv-gproc-handle-eval-string)
  (pv-rpc-register-handler +pv-rpc-mod-guest-control+ +pv-gproc-compile-load-host+
                           #'pv-gproc-handle-compile-load-host)
  (pv-rpc-register-handler +pv-rpc-mod-guest-control+ +pv-gproc-save-world+
                           #'pv-gproc-handle-save-world)
  t)
