;;;; SPDX-License-Identifier: MIT
;;;; Portable usocket UDP CHUDP (42042) transport + built-in multi-node Chaosnet Hub.
;;;;
;;;; Wire format: 4-byte CHUDP header [1, 1, 0, 0] + raw 16-byte-LE Chaosnet packet.

(in-package #:gns.chaos)

(defun chudp-encode-frame (pkt)
  "Wrap a CHAOS-PACKET in a 4-byte CHUDP [1, 1, 0, 0] frame."
  (octets-concat +chudp-header+ (encode-chaos-packet pkt)))

(defun chudp-decode-frame (buf &key (start 0) end)
  "Validate 4-byte CHUDP header [1, 1, 0, 0] and decode inner CHAOS-PACKET, or NIL."
  (let* ((end (or end (length buf)))
         (len (- end start)))
    (when (and (>= len (+ 4 +chaos-header-size+))
               (= (aref buf start) 1)
               (= (aref buf (+ start 1)) 1)
               (= (aref buf (+ start 2)) 0)
               (= (aref buf (+ start 3)) 0))
      (decode-chaos-packet buf :start (+ start 4) :end end))))

(defstruct chudp-peer
  (host nil)
  (port 0 :type (unsigned-byte 16))
  (chaos-addr 0 :type (unsigned-byte 16))
  (last-seen 0.0d0 :type double-float))

(defstruct (chudp-hub (:conc-name chudp-hub-))
  (host "0.0.0.0" :type string)
  (port +chudp-default-port+ :type fixnum)
  (ncp nil)
  (socket nil)
  (thread nil)
  (running nil)
  ;; addr (u16) -> chudp-peer
  (peers-by-addr (make-hash-table :test #'eql))
  ;; (host-string . port) -> chudp-peer
  (peers-by-ep (make-hash-table :test #'equal))
  (lock (make-lock "chudp-hub")))

(defun chudp-hub-peers (hub)
  "Return a snapshot list of connected CHUDP-PEER structs."
  (with-lock ((chudp-hub-lock hub))
    (let ((res nil))
      (maphash (lambda (k v) (declare (ignore k)) (push v res))
               (chudp-hub-peers-by-ep hub))
      res)))

(defun %hub-record-peer (hub host port chaos-addr)
  (let* ((host-str (ipv4-vector-to-string host))
         (ep (cons host-str port))
         (now (monotonic-seconds)))
    (with-lock ((chudp-hub-lock hub))
      (let ((peer (gethash ep (chudp-hub-peers-by-ep hub))))
        (if peer
            (progn
              (setf (chudp-peer-last-seen peer) now)
              (when (and (plusp chaos-addr) (/= (chudp-peer-chaos-addr peer) chaos-addr))
                (setf (chudp-peer-chaos-addr peer) chaos-addr
                      (gethash chaos-addr (chudp-hub-peers-by-addr hub)) peer)))
            (let ((p (make-chudp-peer :host host-str :port port
                                      :chaos-addr chaos-addr :last-seen now)))
              (setf (gethash ep (chudp-hub-peers-by-ep hub)) p)
              (when (plusp chaos-addr)
                (setf (gethash chaos-addr (chudp-hub-peers-by-addr hub)) p))
              (gns-log "CHUDP peer connected: ~A:~D (Chaos ~O)" host-str port chaos-addr)
              p))))))

(defun %hub-send-raw (hub frame host port)
  (let ((sock (chudp-hub-socket hub)))
    (when sock
      (handler-case
          (usocket:socket-send sock frame (length frame) :host host :port port)
        (error (e)
          (gns-log "CHUDP send to ~A:~D failed: ~A" host port e))))))

(defun chudp-hub-send-packet (hub pkt)
  "Transmit a locally-originated CHAOS-PACKET via CHUDP to the target peer (or all peers if BRD)."
  (let ((frame (chudp-encode-frame pkt))
        (dest (chaos-packet-dest-addr pkt))
        (targets nil))
    (with-lock ((chudp-hub-lock hub))
      (if (zerop dest)
          (maphash (lambda (k peer) (declare (ignore k)) (push peer targets))
                   (chudp-hub-peers-by-ep hub))
          (let ((peer (gethash dest (chudp-hub-peers-by-addr hub))))
            (if peer
                (push peer targets)
                ;; Unknown dest: flood to all peers so initial outbound RFCs can reach peers
                (maphash (lambda (k p) (declare (ignore k)) (push p targets))
                         (chudp-hub-peers-by-ep hub))))))
    (dolist (peer targets)
      (%hub-send-raw hub frame (chudp-peer-host peer) (chudp-peer-port peer)))
    pkt))

(defun %hub-forward-packet (hub pkt src-host-str src-port)
  "Forward PKT between connected CHUDP peers (multi-node hub) respecting fwd-count < 15."
  (when (>= (chaos-packet-fwd-count pkt) 15)
    (return-from %hub-forward-packet nil))
  (let* ((fwd-pkt (copy-chaos-packet pkt))
         (dest (chaos-packet-dest-addr pkt))
         (targets nil))
    (incf (chaos-packet-fwd-count fwd-pkt))
    (let ((frame (chudp-encode-frame fwd-pkt)))
      (with-lock ((chudp-hub-lock hub))
        (if (zerop dest)
            (maphash (lambda (ep peer)
                       (unless (and (string= (car ep) src-host-str)
                                    (= (cdr ep) src-port))
                         (push peer targets)))
                     (chudp-hub-peers-by-ep hub))
            (let ((peer (gethash dest (chudp-hub-peers-by-addr hub))))
              (when (and peer
                         (not (and (string= (chudp-peer-host peer) src-host-str)
                                   (= (chudp-peer-port peer) src-port))))
                (push peer targets)))))
      (dolist (peer targets)
        (%hub-send-raw hub frame (chudp-peer-host peer) (chudp-peer-port peer))))))

(defun %chudp-rx-loop (hub)
  (let ((buf (make-octets 2048))
        (sock (chudp-hub-socket hub))
        (ncp (chudp-hub-ncp hub)))
    (loop while (chudp-hub-running hub)
          do (handler-case
                 (when (usocket:wait-for-input sock :timeout 0.25 :ready-only t)
                   (multiple-value-bind (recv-buf recv-len remote-host remote-port)
                       (usocket:socket-receive sock buf (length buf))
                     (when (and recv-len (> recv-len 0))
                       (let ((pkt (chudp-decode-frame recv-buf :start 0 :end recv-len)))
                         (when pkt
                           (let ((host-str (ipv4-vector-to-string remote-host))
                                 (src (chaos-packet-src-addr pkt))
                                 (dest (chaos-packet-dest-addr pkt)))
                             (%hub-record-peer hub host-str remote-port src)
                             (cond
                               ;; Broadcast (BRD/RUT): deliver locally AND forward to other peers
                               ((zerop dest)
                                (%hub-forward-packet hub pkt host-str remote-port)
                                (when ncp (ncp-receive-packet ncp pkt)))
                               ;; Addressed to our local NCP server
                               ((and ncp (= dest (ncp-local-addr ncp)))
                                (ncp-receive-packet ncp pkt))
                               ;; Addressed to another connected CHUDP peer
                               (t
                                (%hub-forward-packet hub pkt host-str remote-port)))))))))
               (error (e)
                 (when (chudp-hub-running hub)
                   (gns-log "CHUDP RX loop error: ~A" e)
                   (sleep 0.05)))))))

(defun chudp-hub-start (hub)
  "Bind the CHUDP UDP socket, wire it to NCP, and start the RX/hub thread."
  (let ((sock (open-udp-socket (chudp-hub-host hub) (chudp-hub-port hub))))
    (setf (chudp-hub-socket hub) sock
          (chudp-hub-port hub) (socket-local-port sock)
          (chudp-hub-running hub) t)
    (when (chudp-hub-ncp hub)
      (setf (ncp-send-fn (chudp-hub-ncp hub))
            (lambda (pkt) (chudp-hub-send-packet hub pkt))))
    (setf (chudp-hub-thread hub)
          (spawn-thread (format nil "chudp-hub-~D" (chudp-hub-port hub))
                        (lambda () (%chudp-rx-loop hub))))
    (gns-log "CHUDP hub listening on ~A:~D" (chudp-hub-host hub) (chudp-hub-port hub))
    hub))

(defun chudp-hub-stop (hub)
  "Stop the CHUDP hub and close its UDP socket."
  (setf (chudp-hub-running hub) nil)
  (close-socket-safely (chudp-hub-socket hub))
  (setf (chudp-hub-socket hub) nil)
  (when (and (chudp-hub-thread hub) (bt:thread-alive-p (chudp-hub-thread hub)))
    (ignore-errors (bt:join-thread (chudp-hub-thread hub))))
  (setf (chudp-hub-thread hub) nil)
  hub)
