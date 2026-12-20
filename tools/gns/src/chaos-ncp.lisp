;;;; SPDX-License-Identifier: MIT
;;;; Full Chaosnet Network Control Program (NCP) state machine.
;;;;
;;;; Implements RFC/OPN/STS/SNS/DAT/DWD/EOF/CLS/LOS/UNC/BRD/Marks,
;;;; OPN -> wait-for-STS flow control, foreign window capped at 32,
;;;; active outbound RFC, one-shot listeners (for NFILE "NFD<n>"),
;;;; and strict BRD no-CLS semantics.

(in-package #:gns.chaos)

(defstruct chaos-stats
  (rx-pkts    0 :type (unsigned-byte 32))
  (tx-pkts    0 :type (unsigned-byte 32))
  (tx-aborts  0 :type (unsigned-byte 32))
  (lost-rsc   0 :type (unsigned-byte 32))
  (crc-errors 0 :type (unsigned-byte 32))
  (ram-errors 0 :type (unsigned-byte 32))
  (aln-errors 0 :type (unsigned-byte 32))
  (short-pkts 0 :type (unsigned-byte 32)))

(declaim (inline %seq-inc %seq-diff %seq-lt %seq-le))
(defun %seq-inc (n)
  (logand #xFFFF (1+ n)))

(defun %seq-diff (a b)
  "Signed 16-bit modular difference (a - b) in [-32768, 32767]."
  (let ((d (logand #xFFFF (- a b))))
    (if (>= d #x8000) (- d #x10000) d)))

(defun %seq-lt (a b)
  (< (%seq-diff a b) 0))

(defun %seq-le (a b)
  (<= (%seq-diff a b) 0))

(defun %controlled-opcode-p (op)
  (or (= op +op-opn+)
      (= op +op-eof+)
      (>= op +op-dat+)))

;;; ---------------------------------------------------------------------------
;;; Connection & NCP Structures
;;; ---------------------------------------------------------------------------

(defstruct (chaos-connection (:conc-name conn-))
  (ncp nil)
  (state :closed) ; :closed :rfc-received :rfc-sent :brd-sent :open :eof-received :cls-received :los-received
  (local-addr 0 :type (unsigned-byte 16))
  (local-idx  0 :type (unsigned-byte 16))
  (remote-addr 0 :type (unsigned-byte 16))
  (remote-idx  0 :type (unsigned-byte 16))
  (foreign-idx-valid nil)
  (contact "" :type string)
  (args nil)
  (brd-p nil)
  ;; Sequence & window state
  (tx-next-pkt 1 :type (unsigned-byte 16))
  (tx-acked 0 :type (unsigned-byte 16))
  (tx-receipt 0 :type (unsigned-byte 16))
  (tx-foreign-window 0 :type fixnum)
  (tx-unacked nil) ; list of chaos-packet ordered by pkt-num
  (rx-received 0 :type (unsigned-byte 16))
  (rx-read 0 :type (unsigned-byte 16))
  (rx-window +chaos-default-window+ :type fixnum)
  (rx-queue nil) ; list of delivered in-order packets
  (rx-ooo (make-hash-table :test #'eql)) ; out-of-order pkt-num -> packet
  (rx-since-sts 0 :type fixnum)
  ;; Simple ANS/CLS response slot for active RFC/BRD
  (ans-packet nil)
  (close-reason nil)
  ;; Read byte buffer for conn-read-bytes
  (byte-buf nil)
  (byte-pos 0 :type fixnum)
  ;; Synchronization
  (lock (make-lock "chaos-conn"))
  (rx-cv (make-condvar "chaos-conn-rx"))
  (tx-cv (make-condvar "chaos-conn-tx")))

(defstruct (chaos-ncp (:conc-name ncp-))
  (local-addr #o402 :type (unsigned-byte 16))
  (send-fn nil) ; (lambda (pkt) ...) installed by transport
  (stats (make-chaos-stats))
  (contacts (make-hash-table :test #'equalp)) ; UPPERCASE contact -> handler (lambda (conn))
  (one-shot-contacts (make-hash-table :test #'equalp)) ; contact -> (list lock cv conn-box)
  (conns (make-hash-table :test #'eql)) ; local-idx -> chaos-connection
  (next-idx 1 :type (unsigned-byte 16))
  (lock (make-lock "chaos-ncp"))
  (running nil))

(defun ncp-start (ncp)
  (setf (ncp-running ncp) t)
  ncp)

(defun ncp-stop (ncp)
  (setf (ncp-running ncp) nil)
  (with-lock ((ncp-lock ncp))
    (maphash (lambda (idx conn)
               (declare (ignore idx))
               (with-lock ((conn-lock conn))
                 (setf (conn-state conn) :closed)
                 (condvar-notify-all (conn-rx-cv conn))
                 (condvar-notify-all (conn-tx-cv conn))))
             (ncp-conns ncp))
    (clrhash (ncp-conns ncp)))
  ncp)

(defun %alloc-local-idx (ncp)
  (loop for tries from 0 below 65535
        for idx = (let ((cur (ncp-next-idx ncp)))
                    (setf (ncp-next-idx ncp) (if (>= cur #xFFFE) 1 (1+ cur)))
                    cur)
        unless (gethash idx (ncp-conns ncp))
          do (return idx)
        finally (error "Exhausted Chaosnet local connection indices")))

(defun ncp-register-contact (ncp contact-name handler)
  "Register HANDLER (lambda (conn)) for incoming RFC/BRD to CONTACT-NAME."
  (with-lock ((ncp-lock ncp))
    (setf (gethash (string-upcase contact-name) (ncp-contacts ncp)) handler)))

(defun ncp-unregister-contact (ncp contact-name)
  (with-lock ((ncp-lock ncp))
    (remhash (string-upcase contact-name) (ncp-contacts ncp))))

(defun ncp-send-packet (ncp pkt)
  (incf (chaos-stats-tx-pkts (ncp-stats ncp)))
  (let ((fn (ncp-send-fn ncp)))
    (when fn
      (funcall fn pkt)))
  pkt)

(defun %remove-conn (ncp conn)
  (with-lock ((ncp-lock ncp))
    (remhash (conn-local-idx conn) (ncp-conns ncp))))

;;; ---------------------------------------------------------------------------
;;; Window & STS Helpers (called with conn-lock held)
;;; ---------------------------------------------------------------------------

(defun %conn-window-available (conn)
  (let ((in-flight (length (conn-tx-unacked conn))))
    (max 0 (- (conn-tx-foreign-window conn) in-flight))))

(defun %conn-send-sts-unlocked (conn)
  (let ((pkt (make-sts-packet :dest-addr (conn-remote-addr conn)
                              :dest-idx (conn-remote-idx conn)
                              :src-addr (conn-local-addr conn)
                              :src-idx (conn-local-idx conn)
                              :ack-num (conn-rx-read conn)
                              :receipt (conn-rx-received conn)
                              :window (conn-rx-window conn))))
    (setf (conn-rx-since-sts conn) 0)
    (ncp-send-packet (conn-ncp conn) pkt)))

(defun %conn-process-ack-unlocked (conn ack-num receipt window)
  ;; Update acked/receipt/window (foreign window capped at 32 per chaos-ncp.lisp:989-1000)
  (when (and ack-num (%seq-lt (conn-tx-acked conn) ack-num))
    (setf (conn-tx-acked conn) ack-num))
  (when (and receipt (%seq-lt (conn-tx-receipt conn) receipt))
    (setf (conn-tx-receipt conn) receipt))
  (when window
    (setf (conn-tx-foreign-window conn) (min window +chaos-max-window+)))
  ;; Drop acknowledged packets from tx-unacked
  (let ((acked (conn-tx-acked conn)))
    (setf (conn-tx-unacked conn)
          (remove-if (lambda (p) (%seq-le (chaos-packet-pkt-num p) acked))
                     (conn-tx-unacked conn))))
  ;; Retransmit packets after receipt if any are still unacked and beyond receipt
  (when receipt
    (dolist (p (conn-tx-unacked conn))
      (when (%seq-lt receipt (chaos-packet-pkt-num p))
        (ncp-send-packet (conn-ncp conn) p))))
  (condvar-notify-all (conn-tx-cv conn)))

;;; ---------------------------------------------------------------------------
;;; Inbound Packet Dispatch
;;; ---------------------------------------------------------------------------

(defun %find-conn-for-pkt (ncp pkt)
  (with-lock ((ncp-lock ncp))
    (let ((conn (gethash (chaos-packet-dest-idx pkt) (ncp-conns ncp))))
      (when conn
        (when (or (not (conn-foreign-idx-valid conn))
                  (and (= (conn-remote-addr conn) (chaos-packet-src-addr pkt))
                       (= (conn-remote-idx conn) (chaos-packet-src-idx pkt))))
          conn)))))

(defun %handle-incoming-rfc-or-brd (ncp pkt brd-p)
  (let ((contact nil)
        (args nil))
    (if brd-p
        (multiple-value-bind (bm c a) (parse-brd-packet pkt)
          (unless (and bm (brd-bitmap-matches-p bm (chaos-subnet (ncp-local-addr ncp))))
            (return-from %handle-incoming-rfc-or-brd nil))
          (setf contact c args a))
        (multiple-value-bind (c a) (parse-rfc-contact (ascii-bytes-to-string (chaos-packet-data pkt)))
          (setf contact c args a)))
    (let* ((key (string-upcase contact))
           (one-shot nil)
           (handler nil))
      (with-lock ((ncp-lock ncp))
        (setf one-shot (gethash key (ncp-one-shot-contacts ncp)))
        (when one-shot
          (remhash key (ncp-one-shot-contacts ncp)))
        (unless one-shot
          (setf handler (gethash key (ncp-contacts ncp)))))
      (cond
        ((or one-shot handler)
         (let* ((local-idx (with-lock ((ncp-lock ncp)) (%alloc-local-idx ncp)))
                (conn (make-chaos-connection
                       :ncp ncp
                       :state :rfc-received
                       :local-addr (ncp-local-addr ncp)
                       :local-idx local-idx
                       :remote-addr (chaos-packet-src-addr pkt)
                       :remote-idx (chaos-packet-src-idx pkt)
                       :foreign-idx-valid t
                       :contact contact
                       :args args
                       :brd-p brd-p
                       :rx-received (chaos-packet-pkt-num pkt)
                       :rx-read (chaos-packet-pkt-num pkt))))
           (with-lock ((ncp-lock ncp))
             (setf (gethash local-idx (ncp-conns ncp)) conn))
           (cond
             (one-shot
              (destructuring-bind (os-lock os-cv os-box) one-shot
                (with-lock (os-lock)
                  (setf (car os-box) conn)
                  (condvar-notify-all os-cv))))
             (handler
              (spawn-thread (format nil "chaos-~A-~D" contact local-idx)
                            (lambda ()
                              (handler-case
                                  (funcall handler conn)
                                (error (e)
                                  (gns-log "Chaos handler ~A error: ~A" contact e)
                                  (ignore-errors (conn-close conn (format nil "Internal error: ~A" e)))))))))))
        (t
         ;; No handler found:
         ;; CRITICAL RULE: NEVER send CLS in response to BRD!
         (unless brd-p
           (ncp-send-packet ncp
                            (make-cls-packet :dest-addr (chaos-packet-src-addr pkt)
                                             :dest-idx (chaos-packet-src-idx pkt)
                                             :src-addr (ncp-local-addr ncp)
                                             :src-idx 0
                                             :reason (format nil "No server for ~A" contact)))))))))

(defun %deliver-ordered-pkt-unlocked (conn pkt)
  (let ((op (chaos-packet-opcode pkt)))
    (setf (conn-rx-queue conn) (nconc (conn-rx-queue conn) (list pkt)))
    (incf (conn-rx-since-sts conn))
    (when (= op +op-eof+)
      (setf (conn-state conn) :eof-received))
    ;; Always send STS immediately on EOF or when window >= 1/3 consumed
    (when (or (= op +op-eof+)
              (>= (conn-rx-since-sts conn) (max 1 (truncate (conn-rx-window conn) 3))))
      (%conn-send-sts-unlocked conn))
    (condvar-notify-all (conn-rx-cv conn))))

(defun %handle-conn-packet (ncp conn pkt)
  (declare (ignore ncp))
  (let ((op (chaos-packet-opcode pkt)))
    (with-lock ((conn-lock conn))
      (case op
        (#.+op-opn+
         (when (eq (conn-state conn) :rfc-sent)
           (setf (conn-remote-addr conn) (chaos-packet-src-addr pkt)
                 (conn-remote-idx conn) (chaos-packet-src-idx pkt)
                 (conn-foreign-idx-valid conn) t
                 (conn-rx-received conn) (chaos-packet-pkt-num pkt)
                 (conn-rx-read conn) (chaos-packet-pkt-num pkt)
                 (conn-state conn) :open)
           (let* ((d (chaos-packet-data pkt))
                  (receipt (if (>= (length d) 2) (read-u16-le d 0) (chaos-packet-ack-num pkt)))
                  (win (if (>= (length d) 4) (read-u16-le d 2) +chaos-default-window+)))
             (%conn-process-ack-unlocked conn (chaos-packet-ack-num pkt) receipt win))
           ;; Reply with STS immediately so server's OPN -> wait-for-STS unblocks!
           (%conn-send-sts-unlocked conn)
           (condvar-notify-all (conn-rx-cv conn))
           (condvar-notify-all (conn-tx-cv conn))))

        (#.+op-ans+
         (when (member (conn-state conn) '(:rfc-sent :brd-sent))
           (setf (conn-remote-addr conn) (chaos-packet-src-addr pkt)
                 (conn-remote-idx conn) (chaos-packet-src-idx pkt)
                 (conn-ans-packet conn) pkt
                 (conn-state conn) :closed)
           (condvar-notify-all (conn-rx-cv conn))
           (condvar-notify-all (conn-tx-cv conn))))

        (#.+op-cls+
         ;; Discard CLS replies while in :brd-sent (chaos-user.lisp:1323-1329)
         (unless (eq (conn-state conn) :brd-sent)
           (setf (conn-close-reason conn) (ascii-bytes-to-string (chaos-packet-data pkt))
                 (conn-state conn) :cls-received)
           (condvar-notify-all (conn-rx-cv conn))
           (condvar-notify-all (conn-tx-cv conn))))

        (#.+op-los+
         (setf (conn-close-reason conn) (ascii-bytes-to-string (chaos-packet-data pkt))
               (conn-state conn) :los-received)
         (condvar-notify-all (conn-rx-cv conn))
         (condvar-notify-all (conn-tx-cv conn)))

        (#.+op-sns+
         (when (member (conn-state conn) '(:open :eof-received))
           (%conn-process-ack-unlocked conn (chaos-packet-ack-num pkt) nil nil)
           (%conn-send-sts-unlocked conn)))

        (#.+op-sts+
         (let* ((d (chaos-packet-data pkt))
                (receipt (if (>= (length d) 2) (read-u16-le d 0) (chaos-packet-ack-num pkt)))
                (win (if (>= (length d) 4) (read-u16-le d 2) +chaos-default-window+)))
           (%conn-process-ack-unlocked conn (chaos-packet-ack-num pkt) receipt win)))

        (#.+op-unc+
         (when (member (conn-state conn) '(:open :eof-received))
           (setf (conn-rx-queue conn) (nconc (conn-rx-queue conn) (list pkt)))
           (condvar-notify-all (conn-rx-cv conn))))

        (otherwise
         (when (%controlled-opcode-p op)
           ;; Also piggyback ack-num from incoming controlled packets
           (%conn-process-ack-unlocked conn (chaos-packet-ack-num pkt) nil nil)
           (let ((pnum (chaos-packet-pkt-num pkt))
                 (expected (%seq-inc (conn-rx-received conn))))
             (cond
               ((= pnum expected)
                (setf (conn-rx-received conn) pnum)
                (%deliver-ordered-pkt-unlocked conn pkt)
                ;; Drain any buffered out-of-order packets now contiguous
                (loop for next = (%seq-inc (conn-rx-received conn))
                      for ooo = (gethash next (conn-rx-ooo conn))
                      while ooo
                      do (remhash next (conn-rx-ooo conn))
                         (setf (conn-rx-received conn) next)
                         (%deliver-ordered-pkt-unlocked conn ooo)))
               ((%seq-lt expected pnum)
                ;; Future packet: buffer out-of-order and send STS
                (setf (gethash pnum (conn-rx-ooo conn)) pkt)
                (%conn-send-sts-unlocked conn))
               (t
                ;; Duplicate/old packet: re-send STS so sender advances
                (%conn-send-sts-unlocked conn))))))))))

(defun ncp-receive-packet (ncp pkt)
  "Feed a decoded CHAOS-PACKET into the NCP state machine."
  (incf (chaos-stats-rx-pkts (ncp-stats ncp)))
  (let ((op (chaos-packet-opcode pkt)))
    (cond
      ((= op +op-rfc+) (%handle-incoming-rfc-or-brd ncp pkt nil))
      ((= op +op-brd+) (%handle-incoming-rfc-or-brd ncp pkt t))
      ((member op (list +op-rut+ +op-lsn+ +op-mnt+)) nil)
      (t
       (let ((conn (%find-conn-for-pkt ncp pkt)))
         (if conn
             (%handle-conn-packet ncp conn pkt)
             ;; Unknown connection: send LOS unless packet is CLS/LOS/ANS
             (unless (member op (list +op-cls+ +op-los+ +op-ans+ +op-fwd+))
               (ncp-send-packet ncp
                                (make-los-packet :dest-addr (chaos-packet-src-addr pkt)
                                                 :dest-idx (chaos-packet-src-idx pkt)
                                                 :src-addr (ncp-local-addr ncp)
                                                 :src-idx 0
                                                 :reason "Connection does not exist")))))))))

;;; ---------------------------------------------------------------------------
;;; Server-Side Connection API
;;; ---------------------------------------------------------------------------

(defun conn-accept (conn &key (window +chaos-default-window+))
  "Accept an incoming RFC by sending OPN and waiting for client STS before DAT.
Per chaos-user.lisp:384-393, tx-foreign-window starts at 0 until client STS arrives."
  (with-lock ((conn-lock conn))
    (unless (eq (conn-state conn) :rfc-received)
      (error "conn-accept: invalid state ~S" (conn-state conn)))
    (let* ((opn-seq (conn-tx-next-pkt conn))
           (opn (make-opn-packet :dest-addr (conn-remote-addr conn)
                                 :dest-idx (conn-remote-idx conn)
                                 :src-addr (conn-local-addr conn)
                                 :src-idx (conn-local-idx conn)
                                 :pkt-num opn-seq
                                 :ack-num (conn-rx-read conn)
                                 :receipt (conn-rx-received conn)
                                 :window window)))
      (setf (conn-tx-next-pkt conn) (%seq-inc opn-seq)
            (conn-tx-acked conn) (logand #xFFFF (1- opn-seq))
            (conn-tx-receipt conn) (logand #xFFFF (1- opn-seq))
            ;; Wait for client STS before sending DAT
            (conn-tx-foreign-window conn) 0
            (conn-tx-unacked conn) (list opn)
            (conn-rx-window conn) window
            (conn-state conn) :open)
      (ncp-send-packet (conn-ncp conn) opn)))
  conn)

(defun conn-reject (conn &optional (reason "Connection rejected"))
  "Reject an incoming RFC with CLS. Silently drops if this was a BRD!"
  (let ((ncp (conn-ncp conn)))
    (with-lock ((conn-lock conn))
      (unless (conn-brd-p conn)
        (ncp-send-packet ncp
                         (make-cls-packet :dest-addr (conn-remote-addr conn)
                                          :dest-idx (conn-remote-idx conn)
                                          :src-addr (conn-local-addr conn)
                                          :src-idx (conn-local-idx conn)
                                          :reason reason)))
      (setf (conn-state conn) :closed)
      (condvar-notify-all (conn-rx-cv conn))
      (condvar-notify-all (conn-tx-cv conn)))
    (%remove-conn ncp conn)))

(defun conn-answer (conn payload)
  "Reply to a simple RFC or BRD with ANS and close the connection."
  (let ((ncp (conn-ncp conn)))
    (with-lock ((conn-lock conn))
      (ncp-send-packet ncp
                       (make-ans-packet :dest-addr (conn-remote-addr conn)
                                        :dest-idx (conn-remote-idx conn)
                                        :src-addr (conn-local-addr conn)
                                        :src-idx (conn-local-idx conn)
                                        :payload payload))
      (setf (conn-state conn) :closed)
      (condvar-notify-all (conn-rx-cv conn))
      (condvar-notify-all (conn-tx-cv conn)))
    (%remove-conn ncp conn)))

(defun %conn-send-controlled (conn opcode payload &key (timeout 15.0d0))
  (let ((deadline (+ (monotonic-seconds) timeout)))
    (with-lock ((conn-lock conn))
      (loop
        (when (member (conn-state conn) '(:closed :cls-received :los-received))
          (error "Chaosnet connection closed while sending (~S)" (conn-state conn)))
        (when (plusp (%conn-window-available conn))
          (let* ((seq (conn-tx-next-pkt conn))
                 (pkt (make-dat-packet :dest-addr (conn-remote-addr conn)
                                       :dest-idx (conn-remote-idx conn)
                                       :src-addr (conn-local-addr conn)
                                       :src-idx (conn-local-idx conn)
                                       :pkt-num seq
                                       :ack-num (conn-rx-read conn)
                                       :payload payload
                                       :opcode opcode)))
            (setf (conn-tx-next-pkt conn) (%seq-inc seq)
                  (conn-tx-unacked conn) (nconc (conn-tx-unacked conn) (list pkt)))
            (ncp-send-packet (conn-ncp conn) pkt)
            (return pkt)))
        ;; Window is 0: wait for STS, sending SNS periodically
        (let ((rem (- deadline (monotonic-seconds))))
          (when (<= rem 0.0d0)
            (error "Chaosnet TX window timeout waiting for STS"))
          (condvar-wait (conn-tx-cv conn) (conn-lock conn) :timeout (min 0.25d0 rem))
          (when (and (zerop (%conn-window-available conn))
                     (eq (conn-state conn) :open))
            ;; Retransmit first unacked packet (e.g. OPN) or probe with SNS
            (if (conn-tx-unacked conn)
                (ncp-send-packet (conn-ncp conn) (first (conn-tx-unacked conn)))
                (ncp-send-packet (conn-ncp conn)
                                 (make-sns-packet :dest-addr (conn-remote-addr conn)
                                                  :dest-idx (conn-remote-idx conn)
                                                  :src-addr (conn-local-addr conn)
                                                  :src-idx (conn-local-idx conn)
                                                  :ack-num (conn-rx-read conn))))))))))

(defun conn-send-dat (conn payload)
  (%conn-send-controlled conn +op-dat+ payload))

(defun conn-send-dwd (conn payload)
  (%conn-send-controlled conn +op-dwd+ payload))

(defun conn-send-mark (conn &optional (opcode +op-sync-mark+) payload)
  (%conn-send-controlled conn opcode (or payload (make-octets 0))))

(defun conn-send-eof (conn)
  (%conn-send-controlled conn +op-eof+ (make-octets 0)))

(defun conn-send-unc (conn payload &key (pkt-num 0) (ack-num 0))
  (with-lock ((conn-lock conn))
    (ncp-send-packet (conn-ncp conn)
                     (make-unc-packet :dest-addr (conn-remote-addr conn)
                                      :dest-idx (conn-remote-idx conn)
                                      :src-addr (conn-local-addr conn)
                                      :src-idx (conn-local-idx conn)
                                      :pkt-num pkt-num
                                      :ack-num ack-num
                                      :payload payload))))

(defun conn-write-bytes (conn buf &key (start 0) end (opcode +op-dat+))
  "Write arbitrary byte buffer across <= 488-byte Chaosnet DAT/DWD packets."
  (let ((end (or end (length buf))))
    (loop with pos = start
          while (< pos end)
          for chunk-end = (min end (+ pos +chaos-max-data-bytes+))
          do (%conn-send-controlled conn opcode (copy-octets buf :start pos :end chunk-end))
             (setf pos chunk-end)))
  conn)

(defun conn-read-packet (conn &key (timeout 30.0d0))
  "Pop and return the next in-order CHAOS-PACKET, or NIL on EOF/close/timeout."
  (let ((deadline (when timeout (+ (monotonic-seconds) timeout))))
    (with-lock ((conn-lock conn))
      (loop
        (when (conn-rx-queue conn)
          (let ((pkt (pop (conn-rx-queue conn))))
            (when (%controlled-opcode-p (chaos-packet-opcode pkt))
              (setf (conn-rx-read conn) (chaos-packet-pkt-num pkt)))
            (return pkt)))
        (when (member (conn-state conn) '(:closed :cls-received :los-received :eof-received))
          (return nil))
        (let ((wait-time (if deadline
                             (let ((r (- deadline (monotonic-seconds))))
                               (when (<= r 0.0d0) (return nil))
                               (min 0.5d0 r))
                             0.5d0)))
          (condvar-wait (conn-rx-cv conn) (conn-lock conn) :timeout wait-time))))))

(defun conn-read-bytes (conn count &key (timeout 30.0d0))
  "Read up to COUNT bytes from DAT/DWD packets. Returns octet vector (length 0 on EOF)."
  (let ((out (make-array count :element-type '(unsigned-byte 8) :fill-pointer 0)))
    (loop while (< (length out) count)
          do (when (or (null (conn-byte-buf conn))
                       (>= (conn-byte-pos conn) (length (conn-byte-buf conn))))
               (let ((pkt (conn-read-packet conn :timeout timeout)))
                 (when (or (null pkt) (= (chaos-packet-opcode pkt) +op-eof+))
                   (return))
                 (when (or (= (chaos-packet-opcode pkt) +op-dat+)
                           (= (chaos-packet-opcode pkt) +op-dwd+))
                   (setf (conn-byte-buf conn) (chaos-packet-data pkt)
                         (conn-byte-pos conn) 0))))
             (when (and (conn-byte-buf conn)
                        (< (conn-byte-pos conn) (length (conn-byte-buf conn))))
               (let* ((buf (conn-byte-buf conn))
                      (pos (conn-byte-pos conn))
                      (avail (- (length buf) pos))
                      (take (min avail (- count (length out)))))
                 (loop for i from 0 below take
                       do (vector-push (aref buf (+ pos i)) out))
                 (incf (conn-byte-pos conn) take))))
    (copy-octets out)))

(defun conn-close (conn &optional (reason ""))
  "Close connection, sending CLS if still open."
  (let ((ncp (conn-ncp conn)))
    (with-lock ((conn-lock conn))
      (unless (member (conn-state conn) '(:closed :cls-received :los-received))
        (unless (conn-brd-p conn)
          (ncp-send-packet ncp
                           (make-cls-packet :dest-addr (conn-remote-addr conn)
                                            :dest-idx (conn-remote-idx conn)
                                            :src-addr (conn-local-addr conn)
                                            :src-idx (conn-local-idx conn)
                                            :reason reason))))
      (setf (conn-state conn) :closed)
      (condvar-notify-all (conn-rx-cv conn))
      (condvar-notify-all (conn-tx-cv conn)))
    (%remove-conn ncp conn)))

;;; ---------------------------------------------------------------------------
;;; Active Outbound RFC / Simple RFC / BRD & One-Shot Listen
;;; ---------------------------------------------------------------------------

(defun ncp-open-rfc (ncp dest-addr contact &key args (timeout 10.0d0) (window +chaos-default-window+))
  "Initiate an active outbound Chaosnet RFC connection to DEST-ADDR/CONTACT.
Returns an open CHAOS-CONNECTION or signals an error on CLS/LOS/timeout."
  (let* ((local-idx (with-lock ((ncp-lock ncp)) (%alloc-local-idx ncp)))
         (conn (make-chaos-connection
                :ncp ncp
                :state :rfc-sent
                :local-addr (ncp-local-addr ncp)
                :local-idx local-idx
                :remote-addr dest-addr
                :remote-idx 0
                :foreign-idx-valid nil
                :contact contact
                :args args
                :rx-window window))
         (rfc (make-rfc-packet :dest-addr dest-addr
                               :src-addr (ncp-local-addr ncp)
                               :src-idx local-idx
                               :pkt-num 1
                               :contact contact
                               :args args))
         (deadline (+ (monotonic-seconds) timeout)))
    (with-lock ((ncp-lock ncp))
      (setf (gethash local-idx (ncp-conns ncp)) conn))
    (setf (conn-tx-next-pkt conn) 2
          (conn-tx-unacked conn) (list rfc))
    (ncp-send-packet ncp rfc)
    (with-lock ((conn-lock conn))
      (loop
        (case (conn-state conn)
          (:open (return conn))
          ((:cls-received :los-received :closed)
           (%remove-conn ncp conn)
           (error "Chaosnet RFC ~A rejected: ~A" contact (conn-close-reason conn))))
        (let ((rem (- deadline (monotonic-seconds))))
          (when (<= rem 0.0d0)
            (%remove-conn ncp conn)
            (error "Chaosnet RFC ~A timed out" contact))
          (condvar-wait (conn-rx-cv conn) (conn-lock conn) :timeout (min 0.5d0 rem))
          (when (eq (conn-state conn) :rfc-sent)
            (ncp-send-packet ncp rfc)))))))

(defun ncp-send-simple-rfc (ncp dest-addr contact &key args (timeout 5.0d0))
  "Send a simple RFC and wait for ANS. Returns (VALUES ans-packet nil) or (VALUES nil cls-reason)."
  (let* ((local-idx (with-lock ((ncp-lock ncp)) (%alloc-local-idx ncp)))
         (conn (make-chaos-connection
                :ncp ncp
                :state :rfc-sent
                :local-addr (ncp-local-addr ncp)
                :local-idx local-idx
                :remote-addr dest-addr
                :remote-idx 0
                :foreign-idx-valid nil
                :contact contact
                :args args))
         (rfc (make-rfc-packet :dest-addr dest-addr
                               :src-addr (ncp-local-addr ncp)
                               :src-idx local-idx
                               :pkt-num 1
                               :contact contact
                               :args args))
         (deadline (+ (monotonic-seconds) timeout)))
    (with-lock ((ncp-lock ncp))
      (setf (gethash local-idx (ncp-conns ncp)) conn))
    (ncp-send-packet ncp rfc)
    (unwind-protect
         (with-lock ((conn-lock conn))
           (loop
             (when (conn-ans-packet conn)
               (return (values (conn-ans-packet conn) nil)))
             (when (member (conn-state conn) '(:cls-received :los-received))
               (return (values nil (conn-close-reason conn))))
             (let ((rem (- deadline (monotonic-seconds))))
               (when (<= rem 0.0d0)
                 (return (values nil "Timeout")))
               (condvar-wait (conn-rx-cv conn) (conn-lock conn) :timeout (min 0.5d0 rem)))))
      (%remove-conn ncp conn))))

(defun ncp-send-simple-brd (ncp contact &key args (subnets :all) (timeout 5.0d0))
  "Send a simple BRD and wait for ANS (ignoring CLS). Returns ANS packet or NIL on timeout."
  (let* ((local-idx (with-lock ((ncp-lock ncp)) (%alloc-local-idx ncp)))
         (conn (make-chaos-connection
                :ncp ncp
                :state :brd-sent
                :local-addr (ncp-local-addr ncp)
                :local-idx local-idx
                :remote-addr 0
                :remote-idx 0
                :foreign-idx-valid nil
                :contact contact
                :args args
                :brd-p t))
         (brd (make-brd-packet :src-addr (ncp-local-addr ncp)
                               :src-idx local-idx
                               :pkt-num 1
                               :subnets subnets
                               :contact contact
                               :args args))
         (deadline (+ (monotonic-seconds) timeout)))
    (with-lock ((ncp-lock ncp))
      (setf (gethash local-idx (ncp-conns ncp)) conn))
    (ncp-send-packet ncp brd)
    (unwind-protect
         (with-lock ((conn-lock conn))
           (loop
             (when (conn-ans-packet conn)
               (return (conn-ans-packet conn)))
             (let ((rem (- deadline (monotonic-seconds))))
               (when (<= rem 0.0d0)
                 (return nil))
               (condvar-wait (conn-rx-cv conn) (conn-lock conn) :timeout (min 0.5d0 rem)))))
      (%remove-conn ncp conn))))

(defun ncp-listen-once (ncp contact &key (timeout 30.0d0))
  "Listen once for an incoming RFC to CONTACT (e.g. \"NFD1\").
Returns an accepted-ready CHAOS-CONNECTION (in :rfc-received state) or NIL on timeout."
  (let* ((key (string-upcase contact))
         (os-lock (make-lock "chaos-oneshot"))
         (os-cv (make-condvar "chaos-oneshot"))
         (os-box (list nil))
         (entry (list os-lock os-cv os-box))
         (deadline (+ (monotonic-seconds) timeout)))
    (with-lock ((ncp-lock ncp))
      (setf (gethash key (ncp-one-shot-contacts ncp)) entry))
    (unwind-protect
         (with-lock (os-lock)
           (loop
             (when (car os-box)
               (return (car os-box)))
             (let ((rem (- deadline (monotonic-seconds))))
               (when (<= rem 0.0d0)
                 (return nil))
               (condvar-wait os-cv os-lock :timeout (min 0.5d0 rem)))))
      (with-lock ((ncp-lock ncp))
        (when (eq (gethash key (ncp-one-shot-contacts ncp)) entry)
          (remhash key (ncp-one-shot-contacts ncp)))))))
