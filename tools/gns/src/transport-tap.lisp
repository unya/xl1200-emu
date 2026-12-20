;;;; SPDX-License-Identifier: MIT
;;;; Optional Linux /dev/net/tun (IFF_TAP | IFF_NO_PI) L2 0x0804 + Chaosnet ARP responder.
;;;; Clean no-op stub on non-Linux / non-SBCL platforms.

(in-package #:gns.chaos)

(defun tap-supported-p ()
  "Return T if native L2 TAP transport is supported on this platform/implementation."
  #+(and sbcl linux) t
  #-(and sbcl linux) nil)

(defstruct (tap-transport (:conc-name tap-transport-))
  (interface "tap0" :type string)
  (ncp nil)
  (mac (make-array 6 :element-type '(unsigned-byte 8)
                     :initial-contents '(#x08 #x00 #x05 #xCB #x00 #x02)))
  (fd nil)
  (thread nil)
  (running nil)
  (arp-table (make-hash-table :test #'eql)) ; chaos-addr -> 6-byte mac
  (lock (make-lock "tap-transport")))

#+(and sbcl linux)
(progn
  (eval-when (:compile-toplevel :load-toplevel :execute)
    (require :sb-posix))

  (defconstant +iff-tap+   #x0002)
  (defconstant +iff-no-pi+ #x1000)
  (defconstant +tunsetiff+ #x400454CA)

  (sb-alien:define-alien-routine ("ioctl" %linux-ioctl) sb-alien:int
    (fd sb-alien:int)
    (request sb-alien:unsigned-long)
    (arg (* sb-alien:unsigned-char)))

  (defun %open-linux-tap (ifname)
    (let ((fd (sb-posix:open "/dev/net/tun" sb-posix:o-rdwr)))
      (handler-case
          (sb-alien:with-alien ((ifr (sb-alien:array sb-alien:unsigned-char 40)))
            (dotimes (i 40)
              (setf (sb-alien:deref ifr i) 0))
            (loop for i from 0 below (min 15 (length ifname))
                  do (setf (sb-alien:deref ifr i) (char-code (char ifname i))))
            ;; ifr_flags at offset 16 (little-endian u16)
            (let ((flags (logior +iff-tap+ +iff-no-pi+)))
              (setf (sb-alien:deref ifr 16) (logand flags #xFF)
                    (sb-alien:deref ifr 17) (logand (ash flags -8) #xFF)))
            (let ((rc (%linux-ioctl fd +tunsetiff+ (sb-alien:cast ifr (* sb-alien:unsigned-char)))))
              (when (< rc 0)
                (error "TUNSETIFF ioctl failed on ~A (rc=~D)" ifname rc))))
        (error (e)
          (ignore-errors (sb-posix:close fd))
          (error e)))
      fd))

  (defun %tap-write-frame (tap frame)
    (let* ((fd (tap-transport-fd tap))
           (len (max 60 (length frame)))
           (padded (if (< (length frame) 60)
                       (let ((b (make-octets 60 0)))
                         (replace b frame)
                         b)
                       frame)))
      (when fd
        (sb-sys:with-pinned-objects (padded)
          (ignore-errors
            (sb-posix:write fd (sb-sys:vector-sap padded) len))))))

  (defun %tap-send-chaos-packet (tap pkt)
    (let* ((payload (encode-chaos-packet pkt))
           (dest (chaos-packet-dest-addr pkt))
           (dst-mac (if (zerop dest)
                        #(#xFF #xFF #xFF #xFF #xFF #xFF)
                        (or (with-lock ((tap-transport-lock tap))
                              (gethash dest (tap-transport-arp-table tap)))
                            #(#xFF #xFF #xFF #xFF #xFF #xFF))))
           (frame (make-octets (+ 14 (length payload)))))
      (replace frame dst-mac :start1 0 :end1 6)
      (replace frame (tap-transport-mac tap) :start1 6 :end1 12)
      (setf (aref frame 12) #x08
            (aref frame 13) #x04)
      (replace frame payload :start1 14)
      (%tap-write-frame tap frame)))

  (defun %tap-handle-frame (tap buf len)
    (when (< len 14) (return-from %tap-handle-frame nil))
    (let ((ethertype (read-u16-be buf 12))
          (ncp (tap-transport-ncp tap)))
      (cond
        ;; Chaosnet ARP (EtherType 0x0806, ptype 0x0804, oper 1)
        ((and (= ethertype #x0806) (>= len 42)
              (= (read-u16-be buf 14) 1)
              (= (read-u16-be buf 16) #x0804)
              (= (aref buf 18) 6)
              (= (aref buf 19) 2))
         (let ((oper (read-u16-be buf 20))
               (spa (read-u16-le buf 28))
               (tpa (read-u16-le buf 36)))
           (when (plusp spa)
             (with-lock ((tap-transport-lock tap))
               (setf (gethash spa (tap-transport-arp-table tap))
                     (copy-octets buf :start 22 :end 28))))
           (when (and (= oper 1) ncp (= tpa (ncp-local-addr ncp)))
             (let ((reply (make-octets 60 0)))
               (replace reply buf :start1 0 :start2 22 :end2 28) ; dst MAC = req sha
               (replace reply (tap-transport-mac tap) :start1 6 :end1 12)
               (write-u16-be reply 12 #x0806)
               (write-u16-be reply 14 1)      ; htype Ethernet
               (write-u16-be reply 16 #x0804) ; ptype Chaosnet
               (setf (aref reply 18) 6
                     (aref reply 19) 2)
               (write-u16-be reply 20 2)      ; oper Reply
               (replace reply (tap-transport-mac tap) :start1 22 :end1 28)
               (write-u16-le reply 28 tpa)
               (replace reply buf :start1 30 :start2 22 :end2 28)
               (write-u16-le reply 36 spa)
               (%tap-write-frame tap reply)))))
        ;; Chaosnet Data (EtherType 0x0804)
        ((= ethertype #x0804)
         (let ((pkt (decode-chaos-packet buf :start 14 :end len)))
           (when pkt
             (when (plusp (chaos-packet-src-addr pkt))
               (with-lock ((tap-transport-lock tap))
                 (setf (gethash (chaos-packet-src-addr pkt) (tap-transport-arp-table tap))
                       (copy-octets buf :start 6 :end 12))))
             (when (and ncp
                        (or (zerop (chaos-packet-dest-addr pkt))
                            (= (chaos-packet-dest-addr pkt) (ncp-local-addr ncp))))
               (ncp-receive-packet ncp pkt))))))))

  (defun %tap-rx-loop (tap)
    (let ((buf (make-octets 2048))
          (fd (tap-transport-fd tap)))
      (loop while (tap-transport-running tap)
            do (handler-case
                   (let ((n (sb-sys:with-pinned-objects (buf)
                              (sb-posix:read fd (sb-sys:vector-sap buf) (length buf)))))
                     (when (and n (plusp n))
                       (%tap-handle-frame tap buf n)))
                 (error (e)
                   (when (tap-transport-running tap)
                     (gns-log "TAP RX error: ~A" e)
                     (sleep 0.1)))))))

  (defun tap-transport-start (tap)
    (let ((fd (%open-linux-tap (tap-transport-interface tap))))
      (setf (tap-transport-fd tap) fd
            (tap-transport-running tap) t)
      (when (tap-transport-ncp tap)
        (let ((prev-send (ncp-send-fn (tap-transport-ncp tap))))
          (setf (ncp-send-fn (tap-transport-ncp tap))
                (lambda (pkt)
                  (when prev-send (funcall prev-send pkt))
                  (%tap-send-chaos-packet tap pkt)))))
      (setf (tap-transport-thread tap)
            (spawn-thread (format nil "tap-~A" (tap-transport-interface tap))
                          (lambda () (%tap-rx-loop tap))))
      (gns-log "Linux TAP transport attached to ~A" (tap-transport-interface tap))
      tap))

  (defun tap-transport-stop (tap)
    (setf (tap-transport-running tap) nil)
    (when (tap-transport-fd tap)
      (ignore-errors (sb-posix:close (tap-transport-fd tap)))
      (setf (tap-transport-fd tap) nil))
    (when (and (tap-transport-thread tap) (bt:thread-alive-p (tap-transport-thread tap)))
      (ignore-errors (bt:join-thread (tap-transport-thread tap))))
    (setf (tap-transport-thread tap) nil)
    tap))

#-(and sbcl linux)
(progn
  (defun tap-transport-start (tap)
    (gns-log "TAP transport (~A) not supported on this platform; skipping."
             (tap-transport-interface tap))
    nil)
  (defun tap-transport-stop (tap)
    (setf (tap-transport-running tap) nil)
    tap))
