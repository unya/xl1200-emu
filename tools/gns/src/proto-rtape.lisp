;;;; SPDX-License-Identifier: MIT
;;;; RTAPE Remote Tape Server (Chaos "RTAPE" + TCP 260, :record-stream).
;;;; Backed directly by host SIMH .tap files (4-byte LE record headers +
;;;; 4-byte LE trailing record length, even-byte padded, 0x00000000 tape marks).
;;;;
;;;; Reference: genera-original/sys.sct/lmtape/rtape-server.lisp
;;;;            genera-original/sys.sct/lmtape/rtape-user.lisp

(in-package #:gns.services)

;;; ---------------------------------------------------------------------------
;;; RTAPE Opcodes (rtape-user.lisp:56-75)
;;; ---------------------------------------------------------------------------

(defconstant +rtape-login-op+                   1)
(defconstant +rtape-mount-op+                   2)
(defconstant +rtape-probe-op+                   3)
(defconstant +rtape-read-op+                    4)
(defconstant +rtape-write-op+                   5)
(defconstant +rtape-rewind-op+                  6)
(defconstant +rtape-rewind-sync-op+             7)
(defconstant +rtape-offline-op+                 8)
(defconstant +rtape-file-op+                    9)
(defconstant +rtape-block-op+                  10)
(defconstant +rtape-write-eof-op+              12)
(defconstant +rtape-close-op+                  13)
(defconstant +rtape-set-cart-max-bytes-op+     14)

(defconstant +rtape-login-response-op+         33)
(defconstant +rtape-data-op+                   34)
(defconstant +rtape-eof-op+                    35)
(defconstant +rtape-status-op+                 36)

;;; ---------------------------------------------------------------------------
;;; SIMH .tap Image Helpers
;;; ---------------------------------------------------------------------------
;;; Each record on disk:
;;;   - Tape mark (EOF): 4 bytes LE 0x00000000
;;;   - Data record of length N > 0:
;;;       [N: u32 LE] [N bytes of payload] [optional 1 pad byte if N odd] [N: u32 LE]

(defstruct simh-tape
  (path "" :type string)
  (drive-name "0" :type string)
  (direction :bidirectional)
  (density 1600 :type fixnum)
  (stream nil)
  (pos 0 :type integer)
  (mounted-p nil)
  (offline-p nil)
  (eof-p nil)
  (past-eot-p nil)
  (hard-error-p nil)
  (status-string nil)
  (last-opcode 0 :type fixnum)
  (blocks-read 0 :type integer)
  (objects-skipped 0 :type integer)
  (writes-discarded 0 :type integer)
  (max-cart-bytes nil))

(defun %simh-open-tape (tape path direction)
  (ensure-directories-exist (pathname path))
  (let ((st (case direction
              (:input
               (unless (probe-file path)
                 (error "Tape file does not exist: ~A" path))
               (open path :direction :input :element-type '(unsigned-byte 8)))
              (:output
               (open path :direction :io :if-exists :overwrite
                          :if-does-not-exist :create
                          :element-type '(unsigned-byte 8)))
              (otherwise
               (open path :direction :io :if-exists :overwrite
                          :if-does-not-exist :create
                          :element-type '(unsigned-byte 8))))))
    (setf (simh-tape-path tape) path
          (simh-tape-direction tape) direction
          (simh-tape-stream tape) st
          (simh-tape-pos tape) 0
          (simh-tape-mounted-p tape) t
          (simh-tape-offline-p tape) nil
          (simh-tape-eof-p tape) nil
          (simh-tape-past-eot-p tape) nil
          (simh-tape-hard-error-p tape) nil
          (simh-tape-status-string tape) nil)
    (file-position st 0)
    tape))

(defun %simh-close-tape (tape)
  (when (simh-tape-stream tape)
    (ignore-errors (close (simh-tape-stream tape)))
    (setf (simh-tape-stream tape) nil
          (simh-tape-mounted-p tape) nil)))

(defun %simh-read-u32-le (st)
  (let ((buf (make-octets 4)))
    (if (= (read-sequence buf st) 4)
        (read-u32-le buf 0)
        nil)))

(defun %simh-write-u32-le (st val)
  (let ((buf (make-octets 4)))
    (write-u32-le buf 0 (logand val #xFFFFFFFF))
    (write-sequence buf st)))

(defun %simh-read-record (tape)
  "Read next SIMH .tap record. Returns:
  - octet vector for a data record
  - :EOF for a tape mark (0x00000000)
  - :EOT for physical end of file."
  (let ((st (simh-tape-stream tape)))
    (unless st (return-from %simh-read-record :eot))
    (let ((hdr (%simh-read-u32-le st)))
      (cond
        ((null hdr)
         (setf (simh-tape-past-eot-p tape) t)
         :eot)
        ((zerop hdr)
         (setf (simh-tape-pos tape) (file-position st)
               (simh-tape-eof-p tape) t)
         :eof)
        ((= hdr #xFFFFFFFF)
         (setf (simh-tape-past-eot-p tape) t)
         :eot)
        (t
         (let* ((len (logand hdr #x00FFFFFF))
                (buf (make-octets len))
                (got (read-sequence buf st)))
           (when (oddp len)
             (read-byte st nil nil)) ; skip even-byte pad
           (%simh-read-u32-le st)    ; skip trailing length
           (setf (simh-tape-pos tape) (file-position st)
                 (simh-tape-eof-p tape) nil)
           (if (< got len)
               (copy-octets buf :end got)
               buf)))))))

(defun %simh-write-record (tape bytes)
  (let ((st (simh-tape-stream tape))
        (len (length bytes)))
    (unless st (error "Tape not mounted"))
    (%simh-write-u32-le st len)
    (when (plusp len)
      (write-sequence bytes st))
    (when (oddp len)
      (write-byte 0 st))
    (%simh-write-u32-le st len)
    (force-output st)
    (setf (simh-tape-pos tape) (file-position st))))

(defun %simh-write-eof (tape)
  (let ((st (simh-tape-stream tape)))
    (unless st (error "Tape not mounted"))
    (%simh-write-u32-le st 0)
    (force-output st)
    (setf (simh-tape-pos tape) (file-position st))))

(defun %simh-rewind (tape)
  (let ((st (simh-tape-stream tape)))
    (when st
      (file-position st 0)
      (setf (simh-tape-pos tape) 0
            (simh-tape-eof-p tape) nil
            (simh-tape-past-eot-p tape) nil))))

(defun %simh-skip-files (tape count)
  "Skip COUNT tape marks forward (or rewind & rescan if negative)."
  (cond
    ((zerop count) 0)
    ((plusp count)
     (loop repeat count
           do (loop for rec = (%simh-read-record tape)
                    until (member rec '(:eof :eot)))))
    (t
     ;; Simple backward skip: rewind to BOT
     (%simh-rewind tape))))

(defun %simh-skip-blocks (tape count)
  (cond
    ((zerop count) 0)
    ((plusp count)
     (loop repeat count
           for rec = (%simh-read-record tape)
           until (member rec '(:eof :eot))))
    (t
     (%simh-rewind tape))))

;;; ---------------------------------------------------------------------------
;;; RTAPE Status Buffer Encoder (36 bytes, matching lmfs:defstorage rtape-status)
;;; ---------------------------------------------------------------------------

(defun %encode-rtape-status (tape probe-uid)
  "Encode 36-byte rtape-status buffer (+ optional explanatory string)."
  (let* ((buf (make-octets 36 0))
         (drive (simh-tape-drive-name tape))
         (dlen (min 16 (length drive)))
         (flags 0))
    ;; Offset 0: version (1B) = 1
    (setf (aref buf 0) 1)
    ;; Offset 1..2: probe-uid (2B LE)
    (write-u16-le buf 1 (logand #xFFFF probe-uid))
    ;; Offset 3..5: number-of-blocks-read (3B LE)
    (let ((n (simh-tape-blocks-read tape)))
      (setf (aref buf 3) (ldb (byte 8 0) n)
            (aref buf 4) (ldb (byte 8 8) n)
            (aref buf 5) (ldb (byte 8 16) n)))
    ;; Offset 6..8: number-of-objects-skipped (3B LE)
    (let ((n (simh-tape-objects-skipped tape)))
      (setf (aref buf 6) (ldb (byte 8 0) n)
            (aref buf 7) (ldb (byte 8 8) n)
            (aref buf 8) (ldb (byte 8 16) n)))
    ;; Offset 9..11: writes-discarded (3B LE)
    (let ((n (simh-tape-writes-discarded tape)))
      (setf (aref buf 9) (ldb (byte 8 0) n)
            (aref buf 10) (ldb (byte 8 8) n)
            (aref buf 11) (ldb (byte 8 16) n)))
    ;; Offset 12: last-opcode (1B)
    (setf (aref buf 12) (logand #xFF (simh-tape-last-opcode tape)))
    ;; Offset 13..14: density (2B LE)
    (write-u16-le buf 13 (logand #xFFFF (simh-tape-density tape)))
    ;; Offset 15..16: retries (2B LE) = 0
    (write-u16-le buf 15 0)
    ;; Offset 17..33: actual-drive-name (1B len + 16B chars)
    (setf (aref buf 17) dlen)
    (loop for i from 0 below dlen
          do (setf (aref buf (+ 18 i)) (logand #xFF (char-code (char drive i)))))
    ;; Offset 34..35: flags (13 bits, LSB-first)
    (when (not (zerop probe-uid))               (setf flags (logior flags (ash 1 0)))) ; solicited
    (when (and (simh-tape-mounted-p tape)
               (zerop (simh-tape-pos tape)))    (setf flags (logior flags (ash 1 1)))) ; bot-p
    (when (simh-tape-past-eot-p tape)           (setf flags (logior flags (ash 1 2)))) ; past-eot
    (when (simh-tape-eof-p tape)                (setf flags (logior flags (ash 1 3)))) ; eof
    ;; bit 4 = not-logged-in-err (0)
    (when (simh-tape-mounted-p tape)            (setf flags (logior flags (ash 1 5)))) ; mounted
    (when (simh-tape-status-string tape)        (setf flags (logior flags (ash 1 6)))) ; explanatory-string
    (when (simh-tape-hard-error-p tape)         (setf flags (logior flags (ash 1 7)))) ; hard-error
    (when (simh-tape-offline-p tape)            (setf flags (logior flags (ash 1 9)))) ; offline
    (setf flags (logior flags (ash 1 11))) ; can-limit-cart-write
    (write-u16-le buf 34 flags)
    (if (simh-tape-status-string tape)
        (octets-concat buf (string-to-lispm-bytes (simh-tape-status-string tape)))
        buf)))

(defun %rtape-send-status (rs tape probe-uid)
  (write-record rs +rtape-status-op+ (%encode-rtape-status tape probe-uid) :flush t))

(defun %rtape-resolve-drive (cfg drive-spec)
  (let* ((drives (server-config-tape-drives cfg))
         (key (if (and (stringp drive-spec) (plusp (length drive-spec)))
                  drive-spec
                  "0"))
         (entry (or (assoc key drives :test #'string-equal)
                    (first drives))))
    (if entry
        (values (princ-to-string (car entry)) (cdr entry))
        (values key nil))))

;;; ---------------------------------------------------------------------------
;;; RTAPE Service Entrypoint (Chaos "RTAPE" + TCP 260)
;;; ---------------------------------------------------------------------------

(define-service :rtape
  (:contact "RTAPE" :tcp-port 260)
  (:medium :record-stream :charset :binary)
  (rs request)
  (let ((cfg (%server-cfg request))
        (tape (make-simh-tape)))
    (unwind-protect
         (progn
           ;; Record stream version 1 banner handshake
           (record-stream-send-banner rs)
           (record-stream-read-banner rs)
           (loop
             (multiple-value-bind (op payload) (read-record rs)
               (when (null op) (return))
               (unless (= op +rtape-probe-op+)
                 (setf (simh-tape-last-opcode tape) op
                       (simh-tape-hard-error-p tape) nil
                       (simh-tape-status-string tape) nil))
               (cond
                 ((= op +rtape-login-op+)
                  (gns-log "RTAPE LOGIN: ~A" (lispm-bytes-to-string payload))
                  (write-record rs +rtape-login-response-op+ (make-octets 0) :flush t))

                 ((= op +rtape-probe-op+)
                  (let ((uid (if (>= (length payload) 2) (read-u16-le payload 0) 0)))
                    (%rtape-send-status rs tape uid)))

                 ((= op +rtape-mount-op+)
                  (let* ((text (lispm-bytes-to-string payload))
                         (first-line (first (split-sequence:split-sequence #\Newline text)))
                         (parts (split-sequence:split-sequence #\Space first-line))
                         (dir-str (string-upcase (or (first parts) "BOTH")))
                         (drive-spec (third parts))
                         (density-str (fifth parts))
                         (direction (cond
                                      ((string= dir-str "READ") :input)
                                      ((string= dir-str "WRITE") :output)
                                      (t :bidirectional))))
                    (when (and density-str (plusp (length density-str)))
                      (let ((d (ignore-errors (parse-integer density-str))))
                        (when d (setf (simh-tape-density tape) d))))
                    (multiple-value-bind (drive-name path)
                        (%rtape-resolve-drive cfg drive-spec)
                      (setf (simh-tape-drive-name tape) drive-name)
                      (if (null path)
                          (setf (simh-tape-hard-error-p tape) t
                                (simh-tape-mounted-p tape) nil
                                (simh-tape-status-string tape)
                                (format nil "No tape drive ~A configured." drive-name))
                          (handler-case
                              (progn
                                (%simh-close-tape tape)
                                (%simh-open-tape tape path direction)
                                (gns-log "RTAPE MOUNT drive=~A path=~A dir=~S" drive-name path direction))
                            (error (e)
                              (setf (simh-tape-hard-error-p tape) t
                                    (simh-tape-mounted-p tape) nil
                                    (simh-tape-status-string tape) (princ-to-string e))))))))

                 ((= op +rtape-read-op+)
                  (let* ((arg-str (string-trim '(#\Space #\Tab #\Return #\Newline)
                                               (lispm-bytes-to-string payload)))
                         (count (when (plusp (length arg-str))
                                  (ignore-errors (parse-integer arg-str)))))
                    (setf (simh-tape-blocks-read tape) 0
                          (simh-tape-eof-p tape) nil)
                    (loop for i from 1
                          until (and count (> i count))
                          for rec = (%simh-read-record tape)
                          do (cond
                               ((eq rec :eof)
                                (setf (simh-tape-eof-p tape) t)
                                (write-record rs +rtape-eof-op+ (make-octets 0) :flush t)
                                (return))
                               ((eq rec :eot)
                                (setf (simh-tape-past-eot-p tape) t
                                      (simh-tape-hard-error-p tape) t
                                      (simh-tape-status-string tape) "End of tape")
                                (%rtape-send-status rs tape 0)
                                (return))
                               (t
                                (incf (simh-tape-blocks-read tape))
                                (write-record rs +rtape-data-op+ rec :flush nil))))
                    (record-stream-flush rs)))

                 ((= op +rtape-write-op+)
                  (handler-case
                      (when (plusp (length payload))
                        (%simh-write-record tape payload))
                    (error (e)
                      (setf (simh-tape-hard-error-p tape) t
                            (simh-tape-status-string tape) (princ-to-string e))
                      (%rtape-send-status rs tape 0))))

                 ((= op +rtape-rewind-op+)
                  (%simh-rewind tape))

                 ((= op +rtape-rewind-sync-op+)
                  (%simh-rewind tape))

                 ((= op +rtape-offline-op+)
                  (%simh-rewind tape)
                  (setf (simh-tape-offline-p tape) t))

                 ((= op +rtape-file-op+)
                  (let* ((arg-str (string-trim '(#\Space #\Tab #\Return #\Newline)
                                               (lispm-bytes-to-string payload)))
                         (n (or (ignore-errors (parse-integer arg-str)) 1)))
                    (%simh-skip-files tape n)))

                 ((= op +rtape-block-op+)
                  (let* ((arg-str (string-trim '(#\Space #\Tab #\Return #\Newline)
                                               (lispm-bytes-to-string payload)))
                         (n (or (ignore-errors (parse-integer arg-str)) 1)))
                    (%simh-skip-blocks tape n)))

                 ((= op +rtape-write-eof-op+)
                  (%simh-write-eof tape))

                 ((= op +rtape-set-cart-max-bytes-op+)
                  (let* ((arg-str (string-trim '(#\Space #\Tab #\Return #\Newline)
                                               (lispm-bytes-to-string payload)))
                         (n (when (plusp (length arg-str)) (ignore-errors (parse-integer arg-str)))))
                    (setf (simh-tape-max-cart-bytes tape) n)))

                 ((= op +rtape-close-op+)
                  (%simh-close-tape tape)
                  (return))

                 (t
                  (setf (simh-tape-hard-error-p tape) t
                        (simh-tape-status-string tape) (format nil "Unknown RTAPE op ~D" op))
                  (%rtape-send-status rs tape 0))))))
      (%simh-close-tape tape))))
