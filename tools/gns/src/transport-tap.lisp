;;;; SPDX-License-Identifier: MIT
;;;; Optional Linux L2 Chaosnet (EtherType 0x0804 + Chaosnet ARP) transport:
;;;;   - :tap    mode: /dev/net/tun (IFF_TAP | IFF_NO_PI) for TAP devices
;;;;   - :packet mode: AF_PACKET SOCK_RAW (ETH_P_ALL) for veth / eth / bridge interfaces
;;;; Clean no-op stub on non-Linux / non-SBCL platforms.

(in-package #:gns.chaos)

#+(and sbcl linux)
(eval-when (:compile-toplevel :load-toplevel :execute)
  (require :sb-posix))

(defun tap-supported-p ()
  "Return T if native Linux L2 TAP / AF_PACKET transport is supported on this platform."
  #+(and sbcl linux) t
  #-(and sbcl linux) nil)

(defun format-mac-address (mac)
  "Format a 6-byte MAC octet vector as lowercase xx:xx:xx:xx:xx:xx."
  (if (and mac (>= (length mac) 6))
      (format nil "~2,'0x:~2,'0x:~2,'0x:~2,'0x:~2,'0x:~2,'0x"
              (aref mac 0) (aref mac 1) (aref mac 2)
              (aref mac 3) (aref mac 4) (aref mac 5))
      "00:00:00:00:00:00"))

(defstruct (tap-transport (:conc-name tap-transport-))
  (interface "tap0" :type string)
  (mode :tap :type keyword) ; :tap (/dev/net/tun) or :packet (AF_PACKET SOCK_RAW)
  (ncp nil)
  (mac (make-array 6 :element-type '(unsigned-byte 8)
                     :initial-contents '(#x08 #x00 #x05 #xCB #x00 #x02)))
  (fd nil)
  (if-index 0 :type fixnum)
  (write-fn nil) ; optional override (lambda (frame)) for unit tests
  (thread nil)
  (running nil)
  (arp-table (make-hash-table :test #'eql)) ; chaos-addr -> 6-byte mac
  (lock (make-lock "tap-transport")))

(defun %mac-equal-p (buf offset mac)
  (and (>= (length buf) (+ offset 6))
       (>= (length mac) 6)
       (= (aref buf (+ offset 0)) (aref mac 0))
       (= (aref buf (+ offset 1)) (aref mac 1))
       (= (aref buf (+ offset 2)) (aref mac 2))
       (= (aref buf (+ offset 3)) (aref mac 3))
       (= (aref buf (+ offset 4)) (aref mac 4))
       (= (aref buf (+ offset 5)) (aref mac 5))))

(defun %tap-write-frame-common (tap frame)
  (let* ((len (max 60 (length frame)))
         (padded (if (< (length frame) 60)
                     (let ((b (make-octets 60 0)))
                       (replace b frame)
                       b)
                     frame)))
    (cond
      ((tap-transport-write-fn tap)
       (funcall (tap-transport-write-fn tap) padded))
      #+(and sbcl linux)
      ((tap-transport-fd tap)
       (sb-sys:with-pinned-objects (padded)
         (ignore-errors
           (sb-posix:write (tap-transport-fd tap) (sb-sys:vector-sap padded) len))))
      (t nil))))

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
    (%tap-write-frame-common tap frame)))

(defun tap-process-frame (tap buf &optional (len (length buf)))
  "Process one inbound raw Ethernet frame BUF[0..LEN) for Chaos ARP (0x0806/0x0804)
and Chaosnet data (0x0804). Ignores self-originated frames."
  (when (< len 14)
    (return-from tap-process-frame nil))
  ;; Drop our own transmitted frames (prevents AF_PACKET / bridge self-echo)
  (when (%mac-equal-p buf 6 (tap-transport-mac tap))
    (return-from tap-process-frame nil))
  (let ((ethertype (read-u16-be buf 12))
        (ncp (tap-transport-ncp tap)))
    (cond
      ;; Chaosnet ARP (EtherType 0x0806, htype 1, ptype 0x0804, hlen 6, plen 2; 38B min)
      ((and (= ethertype #x0806) (>= len 38)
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
             (%tap-write-frame-common tap reply)
             t))))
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
             (ncp-receive-packet ncp pkt)
             t)))))))

#+(and sbcl linux)
(progn
  (defconstant +iff-tap+               #x0002)
  (defconstant +iff-no-pi+             #x1000)
  (defconstant +tunsetiff+             #x400454CA)
  (defconstant +siocgifhwaddr+         #x8927)
  (defconstant +siocgifindex+          #x8933)
  (defconstant +af-packet+             17)
  (defconstant +sock-raw+              3)
  (defconstant +eth-p-all+             #x0003)
  (defconstant +sol-packet+            263)
  (defconstant +packet-ignore-outgoing+ 23)

  (sb-alien:define-alien-routine ("ioctl" %linux-ioctl) sb-alien:int
    (fd sb-alien:int)
    (request sb-alien:unsigned-long)
    (arg (* sb-alien:unsigned-char)))

  (sb-alien:define-alien-routine ("socket" %linux-socket) sb-alien:int
    (domain sb-alien:int)
    (type sb-alien:int)
    (protocol sb-alien:int))

  (sb-alien:define-alien-routine ("bind" %linux-bind) sb-alien:int
    (fd sb-alien:int)
    (addr (* sb-alien:unsigned-char))
    (addrlen sb-alien:unsigned-int))

  (sb-alien:define-alien-routine ("setsockopt" %linux-setsockopt) sb-alien:int
    (fd sb-alien:int)
    (level sb-alien:int)
    (optname sb-alien:int)
    (optval (* sb-alien:unsigned-char))
    (optlen sb-alien:unsigned-int))

  (defun %htons (v)
    #+little-endian (logior (ash (logand v #xFF) 8) (logand (ash v -8) #xFF))
    #-little-endian (logand v #xFFFF))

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

  (defun %open-linux-packet (ifname)
    "Open an AF_PACKET SOCK_RAW socket bound to IFNAME (veth, eth, bridge, etc.).
Returns (VALUES fd ifindex mac-octets)."
    (let ((fd (%linux-socket +af-packet+ +sock-raw+ (%htons +eth-p-all+))))
      (when (< fd 0)
        (error "socket(AF_PACKET, SOCK_RAW) failed on ~A (errno=~D; requires CAP_NET_RAW or root)"
               ifname (sb-alien:get-errno)))
      (handler-case
          (let ((ifindex 0)
                (mac (make-octets 6 0)))
            ;; 1. SIOCGIFINDEX
            (sb-alien:with-alien ((ifr (sb-alien:array sb-alien:unsigned-char 40)))
              (dotimes (i 40) (setf (sb-alien:deref ifr i) 0))
              (loop for i from 0 below (min 15 (length ifname))
                    do (setf (sb-alien:deref ifr i) (char-code (char ifname i))))
              (let ((rc (%linux-ioctl fd +siocgifindex+
                                      (sb-alien:cast ifr (* sb-alien:unsigned-char)))))
                (when (< rc 0)
                  (error "SIOCGIFINDEX failed for ~A (errno=~D)" ifname (sb-alien:get-errno))))
              ;; ifr_ifindex at offset 16 (32-bit LE)
              (setf ifindex (logior (sb-alien:deref ifr 16)
                                    (ash (sb-alien:deref ifr 17) 8)
                                    (ash (sb-alien:deref ifr 18) 16)
                                    (ash (sb-alien:deref ifr 19) 24)))
              ;; 2. SIOCGIFHWADDR -> ifr_hwaddr.sa_data[0..5] at offset 18..23
              (let ((rc (%linux-ioctl fd +siocgifhwaddr+
                                      (sb-alien:cast ifr (* sb-alien:unsigned-char)))))
                (when (>= rc 0)
                  (dotimes (i 6)
                    (setf (aref mac i) (sb-alien:deref ifr (+ 18 i)))))))
            ;; 3. bind(fd, &sockaddr_ll, 20)
            (sb-alien:with-alien ((sll (sb-alien:array sb-alien:unsigned-char 20)))
              (dotimes (i 20) (setf (sb-alien:deref sll i) 0))
              ;; sll_family (u16 LE) = AF_PACKET (17)
              (setf (sb-alien:deref sll 0) (logand +af-packet+ #xFF)
                    (sb-alien:deref sll 1) (logand (ash +af-packet+ -8) #xFF))
              ;; sll_protocol (u16 BE) = ETH_P_ALL (0x0003)
              (setf (sb-alien:deref sll 2) (logand (ash +eth-p-all+ -8) #xFF)
                    (sb-alien:deref sll 3) (logand +eth-p-all+ #xFF))
              ;; sll_ifindex (s32 LE) at offset 4..7
              (setf (sb-alien:deref sll 4) (logand ifindex #xFF)
                    (sb-alien:deref sll 5) (logand (ash ifindex -8) #xFF)
                    (sb-alien:deref sll 6) (logand (ash ifindex -16) #xFF)
                    (sb-alien:deref sll 7) (logand (ash ifindex -24) #xFF))
              (let ((rc (%linux-bind fd (sb-alien:cast sll (* sb-alien:unsigned-char)) 20)))
                (when (< rc 0)
                  (error "bind(AF_PACKET, ~A) failed (errno=~D)" ifname (sb-alien:get-errno)))))
            ;; 4. Best-effort PACKET_IGNORE_OUTGOING = 1
            (sb-alien:with-alien ((one (sb-alien:array sb-alien:unsigned-char 4)))
              (setf (sb-alien:deref one 0) 1
                    (sb-alien:deref one 1) 0
                    (sb-alien:deref one 2) 0
                    (sb-alien:deref one 3) 0)
              (%linux-setsockopt fd +sol-packet+ +packet-ignore-outgoing+
                                 (sb-alien:cast one (* sb-alien:unsigned-char)) 4))
            (values fd ifindex mac))
        (error (e)
          (ignore-errors (sb-posix:close fd))
          (error e)))))

  (defun %tap-rx-loop (tap)
    (let ((buf (make-octets 2048))
          (fd (tap-transport-fd tap)))
      (loop while (tap-transport-running tap)
            do (handler-case
                   (let ((n (sb-sys:with-pinned-objects (buf)
                              (sb-posix:read fd (sb-sys:vector-sap buf) (length buf)))))
                     (when (and n (plusp n))
                       (tap-process-frame tap buf n)))
                 (error (e)
                   (when (tap-transport-running tap)
                     (gns-log "L2 Chaos RX error (~A): ~A" (tap-transport-interface tap) e)
                     (sleep 0.1)))))))

  (defun tap-transport-start (tap)
    (ecase (tap-transport-mode tap)
      (:tap
       (let ((fd (%open-linux-tap (tap-transport-interface tap))))
         (setf (tap-transport-fd tap) fd)))
      (:packet
       (multiple-value-bind (fd ifindex mac)
           (%open-linux-packet (tap-transport-interface tap))
         (setf (tap-transport-fd tap) fd
               (tap-transport-if-index tap) ifindex)
         (when (some #'plusp mac)
           (setf (tap-transport-mac tap) mac)))))
    (setf (tap-transport-running tap) t)
    (when (tap-transport-ncp tap)
      (let ((prev-send (ncp-send-fn (tap-transport-ncp tap))))
        (setf (ncp-send-fn (tap-transport-ncp tap))
              (lambda (pkt)
                (when prev-send (funcall prev-send pkt))
                (%tap-send-chaos-packet tap pkt)))))
    (setf (tap-transport-thread tap)
          (spawn-thread (format nil "l2chaos-~A" (tap-transport-interface tap))
                        (lambda () (%tap-rx-loop tap))))
    (gns-log "Linux ~A Chaosnet transport attached to ~A (MAC ~A)"
             (tap-transport-mode tap)
             (tap-transport-interface tap)
             (format-mac-address (tap-transport-mac tap)))
    tap)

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
    (gns-log "L2 Chaosnet transport (~A) not supported on this platform; skipping."
             (tap-transport-interface tap))
    nil)
  (defun tap-transport-stop (tap)
    (setf (tap-transport-running tap) nil)
    tap))
