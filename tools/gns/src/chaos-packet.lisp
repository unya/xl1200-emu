;;;; SPDX-License-Identifier: MIT
;;;; Chaosnet 16-byte LE packet header codec, opcodes, addressing, and BRD bitmask.
;;;;
;;;; Reference: docs/chaosnet-protocols-and-site-bootstrap.md §2.1 & §2.2

(in-package #:gns.chaos)

(defconstant +chaos-header-size+     16)
(defconstant +chaos-max-data-bytes+  488)
(defconstant +chaos-max-packet-size+ 504)
(defconstant +chaos-max-window+      32)
(defconstant +chaos-default-window+  16)
(defconstant +chaos-brd-bitmap-size+ 32)

;;; Opcodes
(defconstant +op-rfc+          #x01)
(defconstant +op-opn+          #x02)
(defconstant +op-cls+          #x03)
(defconstant +op-fwd+          #x04)
(defconstant +op-ans+          #x05)
(defconstant +op-sns+          #x06)
(defconstant +op-sts+          #x07)
(defconstant +op-rut+          #x08)
(defconstant +op-los+          #x09)
(defconstant +op-lsn+          #x0A)
(defconstant +op-mnt+          #x0B)
(defconstant +op-eof+          #x0C)
(defconstant +op-unc+          #x0D)
(defconstant +op-brd+          #x0E)
(defconstant +op-dat+          #x80)
(defconstant +op-sync-mark+    #x81)
(defconstant +op-async-mark+   #x82)
(defconstant +op-notification+ #x83)
(defconstant +op-dwd+          #xC0)

(defparameter +chudp-header+
  (make-array 4 :element-type '(unsigned-byte 8) :initial-contents '(1 1 0 0)))

(defconstant +chudp-default-port+ 42042)

(defstruct chaos-packet
  (opcode    0 :type (unsigned-byte 8))
  (fwd-count 0 :type (unsigned-byte 4))
  (nbytes    0 :type (unsigned-byte 12))
  (dest-addr 0 :type (unsigned-byte 16))
  (dest-idx  0 :type (unsigned-byte 16))
  (src-addr  0 :type (unsigned-byte 16))
  (src-idx   0 :type (unsigned-byte 16))
  (pkt-num   0 :type (unsigned-byte 16))
  (ack-num   0 :type (unsigned-byte 16))
  (data      (make-octets 0) :type octets))

;;; ---------------------------------------------------------------------------
;;; Addressing Helpers
;;; ---------------------------------------------------------------------------

(defun chaos-subnet (addr)
  (ldb (byte 8 8) addr))

(defun chaos-host-id (addr)
  (ldb (byte 8 0) addr))

(defun make-chaos-addr (subnet host)
  (logior (ash (logand subnet #xFF) 8)
          (logand host #xFF)))

(defun format-chaos-addr (addr)
  "Format 16-bit Chaosnet address as lowercase/plain octal string (e.g. \"402\")."
  (format nil "~O" (logand addr #xFFFF)))

(defun parse-chaos-addr (val)
  "Parse Chaosnet address from integer or octal string (e.g. \"402\" or \"#o402\")."
  (etypecase val
    (integer (logand val #xFFFF))
    (string
     (let ((s (string-trim '(#\Space #\Tab) val)))
       (when (and (>= (length s) 2)
                  (char= (char s 0) #\#)
                  (char-equal (char s 1) #\o))
         (setf s (subseq s 2)))
       (logand #xFFFF (parse-integer s :radix 8))))))

;;; ---------------------------------------------------------------------------
;;; 16-Byte LE Header Encode / Decode (with strict 16+nbytes slicing)
;;; ---------------------------------------------------------------------------

(defun decode-chaos-packet (buf &key (start 0) end)
  "Decode a Chaosnet packet from BUF[START..END).
Enforces pkt-mbz == 0, nbytes <= 488, and strict 16+nbytes payload slicing.
Returns a CHAOS-PACKET or NIL if malformed."
  (let* ((end (or end (length buf)))
         (avail (- end start)))
    (when (< avail +chaos-header-size+)
      (return-from decode-chaos-packet nil))
    (let ((mbz (aref buf start)))
      (unless (zerop mbz)
        (return-from decode-chaos-packet nil)))
    (let* ((opcode (aref buf (+ start 1)))
           (fc-nb  (read-u16-le buf (+ start 2)))
           (nbytes (logand fc-nb #x0FFF))
           (fwd    (ldb (byte 4 12) fc-nb)))
      (when (> nbytes +chaos-max-data-bytes+)
        (return-from decode-chaos-packet nil))
      (when (< avail (+ +chaos-header-size+ nbytes))
        (return-from decode-chaos-packet nil))
      (let ((data (copy-octets buf
                               :start (+ start +chaos-header-size+)
                               :end (+ start +chaos-header-size+ nbytes))))
        (make-chaos-packet
         :opcode opcode
         :fwd-count fwd
         :nbytes nbytes
         :dest-addr (read-u16-le buf (+ start 4))
         :dest-idx  (read-u16-le buf (+ start 6))
         :src-addr  (read-u16-le buf (+ start 8))
         :src-idx   (read-u16-le buf (+ start 10))
         :pkt-num   (read-u16-le buf (+ start 12))
         :ack-num   (read-u16-le buf (+ start 14))
         :data data)))))

(defun encode-chaos-packet (pkt)
  "Encode CHAOS-PACKET into an exact (16 + nbytes) octet vector."
  (let* ((data (chaos-packet-data pkt))
         (nbytes (min +chaos-max-data-bytes+ (length data)))
         (buf (make-octets (+ +chaos-header-size+ nbytes))))
    (setf (aref buf 0) 0
          (aref buf 1) (logand #xFF (chaos-packet-opcode pkt)))
    (write-u16-le buf 2 (logior (ash (logand #x0F (chaos-packet-fwd-count pkt)) 12)
                                (logand #x0FFF nbytes)))
    (write-u16-le buf 4 (chaos-packet-dest-addr pkt))
    (write-u16-le buf 6 (chaos-packet-dest-idx pkt))
    (write-u16-le buf 8 (chaos-packet-src-addr pkt))
    (write-u16-le buf 10 (chaos-packet-src-idx pkt))
    (write-u16-le buf 12 (chaos-packet-pkt-num pkt))
    (write-u16-le buf 14 (chaos-packet-ack-num pkt))
    (when (plusp nbytes)
      (replace buf data :start1 +chaos-header-size+ :end2 nbytes))
    buf))

;;; ---------------------------------------------------------------------------
;;; BRD Subnet Bitmask & RFC Contact Parsing
;;; ---------------------------------------------------------------------------

(defun make-brd-bitmap (subnets)
  "Build a 32-byte LE subnet bitmask. SUBNETS may be :ALL or a list of subnet integers."
  (if (eq subnets :all)
      (make-octets +chaos-brd-bitmap-size+ #xFF)
      (let ((bm (make-octets +chaos-brd-bitmap-size+ 0)))
        (dolist (sn (if (listp subnets) subnets (list subnets)) bm)
          (when (<= 0 sn 255)
            (let ((byte-idx (ash sn -3))
                  (bit-idx  (logand sn 7)))
              (setf (aref bm byte-idx)
                    (logior (aref bm byte-idx) (ash 1 bit-idx)))))))))

(defun brd-bitmap-matches-p (bitmap subnet)
  "Return T if SUBNET (0..255) is enabled in 32-byte LE BITMAP."
  (let ((byte-idx (ash subnet -3))
        (bit-idx  (logand subnet 7)))
    (and (< byte-idx (length bitmap))
         (logbitp bit-idx (aref bitmap byte-idx)))))

(defun parse-rfc-contact (str)
  "Split an RFC/BRD contact string into (VALUES contact-name args-string-or-nil)."
  (let* ((trimmed (string-trim '(#\Space #\Tab #\Return #\Newline) str))
         (sp (position #\Space trimmed)))
    (if sp
        (values (subseq trimmed 0 sp)
                (string-trim '(#\Space #\Tab) (subseq trimmed (1+ sp))))
        (values trimmed nil))))

(defun parse-brd-packet (pkt)
  "Parse a BRD packet into (VALUES bitmap-octets contact-name args-or-nil).
Returns NIL if malformed."
  (let* ((data (chaos-packet-data pkt))
         (bmlen (chaos-packet-ack-num pkt)))
    (when (or (zerop bmlen) (> bmlen (length data)))
      (return-from parse-brd-packet nil))
    (let* ((bitmap (copy-octets data :start 0 :end bmlen))
           (contact-str (ascii-bytes-to-string data :start bmlen)))
      (multiple-value-bind (contact args) (parse-rfc-contact contact-str)
        (values bitmap contact args)))))

;;; ---------------------------------------------------------------------------
;;; Packet Constructors
;;; ---------------------------------------------------------------------------

(defun %ensure-octets (payload)
  (etypecase payload
    (null (make-octets 0))
    (string (string-to-ascii-bytes payload))
    ((simple-array (unsigned-byte 8) (*)) payload)
    (vector (copy-octets payload))))

(defun make-rfc-packet (&key dest-addr src-addr src-idx (pkt-num 1) contact args)
  (let* ((text (if (and args (plusp (length args)))
                   (format nil "~A ~A" contact args)
                   contact))
         (data (string-to-ascii-bytes text)))
    (make-chaos-packet :opcode +op-rfc+
                       :nbytes (length data)
                       :dest-addr dest-addr
                       :dest-idx 0
                       :src-addr src-addr
                       :src-idx src-idx
                       :pkt-num pkt-num
                       :ack-num 0
                       :data data)))

(defun make-brd-packet (&key src-addr src-idx (pkt-num 1) (subnets :all) contact args)
  (let* ((bm (make-brd-bitmap subnets))
         (text (if (and args (plusp (length args)))
                   (format nil "~A ~A" contact args)
                   contact))
         (data (octets-concat bm (string-to-ascii-bytes text))))
    (make-chaos-packet :opcode +op-brd+
                       :nbytes (length data)
                       :dest-addr 0
                       :dest-idx 0
                       :src-addr src-addr
                       :src-idx src-idx
                       :pkt-num pkt-num
                       :ack-num (length bm)
                       :data data)))

(defun make-opn-packet (&key dest-addr dest-idx src-addr src-idx (pkt-num 1) ack-num
                             (receipt ack-num) (window +chaos-default-window+))
  (let ((data (make-octets 4)))
    (write-u16-le data 0 (logand #xFFFF receipt))
    (write-u16-le data 2 (logand #xFFFF window))
    (make-chaos-packet :opcode +op-opn+
                       :nbytes 4
                       :dest-addr dest-addr
                       :dest-idx dest-idx
                       :src-addr src-addr
                       :src-idx src-idx
                       :pkt-num pkt-num
                       :ack-num ack-num
                       :data data)))

(defun make-cls-packet (&key dest-addr dest-idx src-addr src-idx (reason ""))
  (let ((data (%ensure-octets reason)))
    (make-chaos-packet :opcode +op-cls+
                       :nbytes (min +chaos-max-data-bytes+ (length data))
                       :dest-addr dest-addr
                       :dest-idx dest-idx
                       :src-addr src-addr
                       :src-idx src-idx
                       :pkt-num 0
                       :ack-num 0
                       :data data)))

(defun make-los-packet (&key dest-addr dest-idx src-addr src-idx (reason ""))
  (let ((data (%ensure-octets reason)))
    (make-chaos-packet :opcode +op-los+
                       :nbytes (min +chaos-max-data-bytes+ (length data))
                       :dest-addr dest-addr
                       :dest-idx dest-idx
                       :src-addr src-addr
                       :src-idx src-idx
                       :pkt-num 0
                       :ack-num 0
                       :data data)))

(defun make-ans-packet (&key dest-addr dest-idx src-addr (src-idx 0) payload)
  (let ((data (%ensure-octets payload)))
    (make-chaos-packet :opcode +op-ans+
                       :nbytes (min +chaos-max-data-bytes+ (length data))
                       :dest-addr dest-addr
                       :dest-idx dest-idx
                       :src-addr src-addr
                       :src-idx src-idx
                       :pkt-num 0
                       :ack-num 0
                       :data data)))

(defun make-sns-packet (&key dest-addr dest-idx src-addr src-idx ack-num)
  (make-chaos-packet :opcode +op-sns+
                     :nbytes 0
                     :dest-addr dest-addr
                     :dest-idx dest-idx
                     :src-addr src-addr
                     :src-idx src-idx
                     :pkt-num 0
                     :ack-num (logand #xFFFF ack-num)
                     :data (make-octets 0)))

(defun make-sts-packet (&key dest-addr dest-idx src-addr src-idx ack-num receipt
                             (window +chaos-default-window+))
  (let ((data (make-octets 4)))
    (write-u16-le data 0 (logand #xFFFF receipt))
    (write-u16-le data 2 (logand #xFFFF window))
    (make-chaos-packet :opcode +op-sts+
                       :nbytes 4
                       :dest-addr dest-addr
                       :dest-idx dest-idx
                       :src-addr src-addr
                       :src-idx src-idx
                       :pkt-num 0
                       :ack-num (logand #xFFFF ack-num)
                       :data data)))

(defun make-eof-packet (&key dest-addr dest-idx src-addr src-idx pkt-num ack-num)
  (make-chaos-packet :opcode +op-eof+
                     :nbytes 0
                     :dest-addr dest-addr
                     :dest-idx dest-idx
                     :src-addr src-addr
                     :src-idx src-idx
                     :pkt-num (logand #xFFFF pkt-num)
                     :ack-num (logand #xFFFF ack-num)
                     :data (make-octets 0)))

(defun make-dat-packet (&key dest-addr dest-idx src-addr src-idx pkt-num ack-num payload
                             (opcode +op-dat+))
  (let ((data (%ensure-octets payload)))
    (make-chaos-packet :opcode opcode
                       :nbytes (min +chaos-max-data-bytes+ (length data))
                       :dest-addr dest-addr
                       :dest-idx dest-idx
                       :src-addr src-addr
                       :src-idx src-idx
                       :pkt-num (logand #xFFFF pkt-num)
                       :ack-num (logand #xFFFF ack-num)
                       :data data)))

(defun make-dwd-packet (&key dest-addr dest-idx src-addr src-idx pkt-num ack-num payload)
  (make-dat-packet :dest-addr dest-addr :dest-idx dest-idx
                   :src-addr src-addr :src-idx src-idx
                   :pkt-num pkt-num :ack-num ack-num
                   :payload payload :opcode +op-dwd+))

(defun make-mark-packet (&key dest-addr dest-idx src-addr src-idx pkt-num ack-num
                              (opcode +op-sync-mark+) (payload nil))
  (make-dat-packet :dest-addr dest-addr :dest-idx dest-idx
                   :src-addr src-addr :src-idx src-idx
                   :pkt-num pkt-num :ack-num ack-num
                   :payload payload :opcode opcode))

(defun make-unc-packet (&key dest-addr dest-idx src-addr src-idx (pkt-num 0) (ack-num 0) payload)
  (let ((data (%ensure-octets payload)))
    (make-chaos-packet :opcode +op-unc+
                       :nbytes (min +chaos-max-data-bytes+ (length data))
                       :dest-addr dest-addr
                       :dest-idx dest-idx
                       :src-addr src-addr
                       :src-idx src-idx
                       :pkt-num pkt-num
                       :ack-num ack-num
                       :data data)))
