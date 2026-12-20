;;;; SPDX-License-Identifier: MIT
;;;; Genera RECORD STREAM VERSION 1 framing (used by RTAPE).
;;;;
;;;; Reference: genera-original/sys.sct/lmtape/record-stream.lisp
;;;;   Banner: "RECORD STREAM VERSION 1" + 0x8D (#\CR)
;;;;   Record: [op: u8] + (if len > 32767 then [0x80][len: u32 BE] else [len: u16 BE]) + [payload]

(in-package #:gns.medium)

(defparameter +record-stream-banner+ "RECORD STREAM VERSION 1")

(defstruct (record-stream (:conc-name record-stream-))
  (raw nil)
  (banner-sent-p nil)
  (banner-read-p nil))

(defun record-stream-send-banner (rs)
  "Transmit the \"RECORD STREAM VERSION 1\\x8D\" banner and flush."
  (unless (record-stream-banner-sent-p rs)
    (let ((raw (record-stream-raw rs)))
      (write-lispm-line raw +record-stream-banner+)
      (stream-flush raw)
      (setf (record-stream-banner-sent-p rs) t)))
  rs)

(defun record-stream-read-banner (rs)
  "Read and validate the peer's \"RECORD STREAM VERSION 1\" banner line.
Returns the banner string or signals an error if invalid."
  (unless (record-stream-banner-read-p rs)
    (let ((line (read-lispm-line (record-stream-raw rs))))
      (unless (and line
                   (search "RECORD STREAM" (string-upcase line))
                   (search "VERSION 1" (string-upcase line)))
        (error "Invalid RECORD STREAM banner: ~S" line))
      (setf (record-stream-banner-read-p rs) t)
      line)))

(defun write-record (rs opcode payload &key (start 0) end (flush nil))
  "Write a framed record [op: u8][len: u16 BE | 0x80+u32 BE][payload] to RS."
  (let* ((raw (record-stream-raw rs))
         (bytes (etypecase payload
                  (null (make-octets 0))
                  (string (string-to-lispm-bytes payload))
                  ((simple-array (unsigned-byte 8) (*)) payload)
                  (vector (copy-octets payload))))
         (end (or end (length bytes)))
         (len (max 0 (- end start))))
    (stream-write-byte raw (logand opcode #xFF))
    (if (> len #x7FFF)
        (progn
          (stream-write-byte raw #x80)
          (stream-write-byte raw (ldb (byte 8 24) len))
          (stream-write-byte raw (ldb (byte 8 16) len))
          (stream-write-byte raw (ldb (byte 8 8) len))
          (stream-write-byte raw (ldb (byte 8 0) len)))
        (progn
          (stream-write-byte raw (ldb (byte 8 8) len))
          (stream-write-byte raw (ldb (byte 8 0) len))))
    (when (plusp len)
      (stream-write-bytes raw bytes :start start :end end))
    (when flush (stream-flush raw))
    rs))

(defun write-string-record (rs opcode string &key (flush nil))
  (write-record rs opcode (string-to-lispm-bytes string) :flush flush))

(defun read-record (rs)
  "Read a framed record from RS. Returns (VALUES opcode payload-octets) or (VALUES NIL NIL) on EOF."
  (let* ((raw (record-stream-raw rs))
         (op (stream-read-byte-or-mark raw)))
    (when (or (eq op :eof) (eq op :mark))
      (return-from read-record (values nil nil)))
    (let ((b0 (stream-read-byte-or-mark raw)))
      (when (or (eq b0 :eof) (eq b0 :mark))
        (return-from read-record (values nil nil)))
      (let ((len
              (if (logbitp 7 b0)
                  (let ((lb (stream-read-bytes raw 4)))
                    (when (< (length lb) 4)
                      (return-from read-record (values nil nil)))
                    (read-u32-be lb 0))
                  (let ((b1 (stream-read-byte-or-mark raw)))
                    (when (or (eq b1 :eof) (eq b1 :mark))
                      (return-from read-record (values nil nil)))
                    (logior (ash b0 8) b1)))))
        (let ((payload (if (zerop len)
                           (make-octets 0)
                           (stream-read-bytes raw len))))
          (values op payload))))))

(defun record-stream-flush (rs)
  (stream-flush (record-stream-raw rs)))

(defun record-stream-close (rs &optional (reason ""))
  (stream-close (record-stream-raw rs) reason))

;;; Register medium wrapper for :record-stream
(setf (gethash :record-stream *medium-wrappers*)
      (lambda (ms req) (declare (ignore req)) (make-record-stream :raw ms)))
