;;;; SPDX-License-Identifier: MIT
;;;; Genera TOKEN-LIST-STREAM binary codec (0x00..0xD1) for NFILE v2 & PRINTER-QUEUE.
;;;;
;;;; Reference: docs/chaosnet-protocols-and-site-bootstrap.md §4.6
;;;;            genera-original/sys.sct/network/token-stream.lisp:302-481

(in-package #:gns.medium)

(defconstant +tls-count-limit+ 200) ; 0x00..0xC7 = short string length
(defconstant +tls-pad+         #xC8)
(defconstant +tls-long+        #xC9)
(defconstant +tls-top-begin+   #xCA)
(defconstant +tls-top-end+     #xCB)
(defconstant +tls-begin+       #xCC)
(defconstant +tls-end+         #xCD)
(defconstant +tls-short-int+   #xCE)
(defconstant +tls-long-int+    #xCF)
(defconstant +tls-keyword+     #xD0)
(defconstant +tls-true+        #xD1)

(defstruct (token-stream (:conc-name token-stream-))
  (raw nil)) ; underlying medium-stream

(defun token-stream-send-mark (ts)
  (stream-send-mark (token-stream-raw ts)))

(defun token-stream-flush (ts)
  (stream-flush (token-stream-raw ts)))

(defun token-stream-close (ts &optional (reason ""))
  (stream-close (token-stream-raw ts) reason))

;;; ---------------------------------------------------------------------------
;;; Pure Octet-Vector Encoder / Decoder (also used by stream I/O & unit tests)
;;; ---------------------------------------------------------------------------

(defun %emit-raw-bytes (out bytes)
  (let ((len (length bytes)))
    (if (< len +tls-count-limit+)
        (vector-push-extend len out)
        (progn
          (vector-push-extend +tls-long+ out)
          (vector-push-extend (ldb (byte 8 0) len) out)
          (vector-push-extend (ldb (byte 8 8) len) out)
          (vector-push-extend (ldb (byte 8 16) len) out)
          (vector-push-extend (ldb (byte 8 24) len) out)))
    (loop for b across bytes do (vector-push-extend b out))))

(defun %emit-string (out str)
  (%emit-raw-bytes out (string-to-lispm-bytes str)))

(defun %emit-integer (out n)
  (when (< n 0)
    (error "TOKEN-LIST-STREAM cannot encode negative integer: ~D" n))
  (if (<= 0 n 255)
      (progn
        (vector-push-extend +tls-short-int+ out)
        (vector-push-extend n out))
      (let ((byte-count (max 1 (ceiling (integer-length n) 8))))
        (vector-push-extend +tls-long-int+ out)
        (vector-push-extend byte-count out)
        (loop for i from 0 below byte-count
              do (vector-push-extend (ldb (byte 8 (* i 8)) n) out)))))

(defun %emit-token (out tok)
  (cond
    ((eq tok t)
     (vector-push-extend +tls-true+ out))
    ((null tok)
     (vector-push-extend +tls-begin+ out)
     (vector-push-extend +tls-end+ out))
    ((keywordp tok)
     (vector-push-extend +tls-keyword+ out)
     (%emit-string out (symbol-name tok)))
    ((symbolp tok)
     (vector-push-extend +tls-keyword+ out)
     (%emit-string out (symbol-name tok)))
    ((stringp tok)
     (%emit-string out tok))
    ((integerp tok)
     (%emit-integer out tok))
    ((typep tok '(simple-array (unsigned-byte 8) (*)))
     (%emit-raw-bytes out tok))
    ((consp tok)
     (vector-push-extend +tls-begin+ out)
     (dolist (el tok)
       (%emit-token out el))
     (vector-push-extend +tls-end+ out))
    (t
     (error "Unsupported token type in TOKEN-LIST-STREAM: ~S" tok))))

(defun encode-token-list (list)
  "Encode a top-level Lisp list into TOKEN-LIST-STREAM wire octets (0xCA ... 0xCB)."
  (let ((out (make-array 64 :element-type '(unsigned-byte 8) :adjustable t :fill-pointer 0)))
    (vector-push-extend +tls-top-begin+ out)
    (dolist (el list)
      (%emit-token out el))
    (vector-push-extend +tls-top-end+ out)
    (copy-octets out)))

(defun %read-byte-from-source (read-fn)
  (loop for b = (funcall read-fn)
        while (eql b +tls-pad+)
        finally (return b)))

(defun %read-exact-bytes (read-fn count)
  (let ((out (make-octets count)))
    (loop for i from 0 below count
          for b = (funcall read-fn)
          do (when (or (null b) (eq b :eof) (eq b :mark))
               (error "Unexpected ~S reading ~D token bytes" b count))
             (setf (aref out i) b))
    out))

(defun %read-string-bytes (read-fn tag)
  (cond
    ((< tag +tls-count-limit+)
     (%read-exact-bytes read-fn tag))
    ((= tag +tls-long+)
     (let* ((lb (%read-exact-bytes read-fn 4))
            (len (read-u32-le lb 0)))
       (%read-exact-bytes read-fn len)))
    (t
     (error "Expected string length tag, got #x~2,'0X" tag))))

(defun %read-token-item (read-fn tag)
  (cond
    ((< tag +tls-count-limit+)
     (lispm-bytes-to-string (%read-exact-bytes read-fn tag)))
    ((= tag +tls-long+)
     (lispm-bytes-to-string (%read-string-bytes read-fn tag)))
    ((= tag +tls-true+)
     t)
    ((= tag +tls-short-int+)
     (let ((b (funcall read-fn)))
       (when (or (null b) (eq b :eof) (eq b :mark))
         (error "Unexpected ~S reading short integer" b))
       b))
    ((= tag +tls-long-int+)
     (let ((k (funcall read-fn)))
       (when (or (null k) (eq k :eof) (eq k :mark))
         (error "Unexpected ~S reading long integer count" k))
       (let ((bytes (%read-exact-bytes read-fn k))
             (acc 0))
         (loop for i from 0 below k
               do (setf acc (logior acc (ash (aref bytes i) (* i 8)))))
         acc)))
    ((= tag +tls-keyword+)
     (let* ((ntag (%read-byte-from-source read-fn))
            (name (lispm-bytes-to-string (%read-string-bytes read-fn ntag))))
       (intern (string-upcase name) :keyword)))
    ((= tag +tls-begin+)
     (loop for ntag = (%read-byte-from-source read-fn)
           until (eql ntag +tls-end+)
           do (when (or (null ntag) (eq ntag :eof) (eq ntag :mark))
                (error "Unexpected ~S inside nested token list" ntag))
           collect (%read-token-item read-fn ntag)))
    (t
     (error "Unexpected token tag #x~2,'0X" tag))))

(defun %read-top-level-list (read-fn)
  (let ((tag (%read-byte-from-source read-fn)))
    (cond
      ((or (null tag) (eq tag :eof)) :eof)
      ((eq tag :mark) :mark)
      ((= tag +tls-top-begin+)
       (loop for ntag = (%read-byte-from-source read-fn)
             until (eql ntag +tls-top-end+)
             do (when (or (null ntag) (eq ntag :eof) (eq ntag :mark))
                  (error "Unexpected ~S inside top-level token list" ntag))
             collect (%read-token-item read-fn ntag)))
      (t
       (error "Expected top-level begin (0xCA), got #x~2,'0X" tag)))))

(defun decode-token-list (buf &key (start 0) end)
  "Decode a single top-level token list from octet vector BUF[START..END).
Returns (VALUES list next-offset)."
  (let* ((end (or end (length buf)))
         (pos start)
         (res (%read-top-level-list
               (lambda ()
                 (if (< pos end)
                     (prog1 (aref buf pos) (incf pos))
                     :eof)))))
    (values res pos)))

;;; ---------------------------------------------------------------------------
;;; Stream-Based Token-List & Data-Channel Operations
;;; ---------------------------------------------------------------------------

(defun read-token-list (ts)
  "Read the next top-level token list from TOKEN-STREAM TS.
Returns a Lisp list, :EOF, or :MARK."
  (let ((raw (token-stream-raw ts)))
    (%read-top-level-list (lambda () (stream-read-byte-or-mark raw)))))

(defun write-token-list (ts list &key (flush t))
  "Write top-level Lisp LIST to TOKEN-STREAM TS."
  (let ((raw (token-stream-raw ts))
        (bytes (encode-token-list list)))
    (stream-write-bytes raw bytes)
    (when flush (stream-flush raw))
    ts))

(defun write-token-data-chunk (ts bytes &key (start 0) end (flush nil))
  "Write a raw binary/character data chunk token (0..199 or 0xC9 long string) to TS."
  (let* ((raw (token-stream-raw ts))
         (end (or end (length bytes)))
         (slice (if (and (zerop start) (= end (length bytes)))
                    bytes
                    (copy-octets bytes :start start :end end)))
         (out (make-array (+ 5 (length slice)) :element-type '(unsigned-byte 8)
                                               :adjustable t :fill-pointer 0)))
    (%emit-raw-bytes out slice)
    (stream-write-bytes raw out)
    (when flush (stream-flush raw))
    ts))

(defun write-token-data-eof (ts &key (version 2) (flush t))
  "Write NFILE/PRINTER-QUEUE data EOF marker: v2 bare :EOF (D0 03 \"EOF\") or v1 bare 0xCB."
  (let ((raw (token-stream-raw ts)))
    (if (>= version 2)
        (let ((out (make-array 8 :element-type '(unsigned-byte 8) :adjustable t :fill-pointer 0)))
          (vector-push-extend +tls-keyword+ out)
          (%emit-string out "EOF")
          (stream-write-bytes raw out))
        (stream-write-byte raw +tls-top-end+))
    (when flush (stream-flush raw))
    ts))

(defun read-token-data-chunk (ts)
  "Read next data chunk from a token-list data channel.
Returns an octet vector, :EOF (on v2 bare :EOF, v1 0xCB, or stream EOF), or :MARK."
  (let* ((raw (token-stream-raw ts))
         (read-fn (lambda () (stream-read-byte-or-mark raw)))
         (tag (%read-byte-from-source read-fn)))
    (cond
      ((or (null tag) (eq tag :eof)) :eof)
      ((eq tag :mark) :mark)
      ((= tag +tls-top-end+) :eof) ; v1 EOF
      ((= tag +tls-keyword+)
       (let* ((ntag (%read-byte-from-source read-fn))
              (kw (intern (string-upcase (lispm-bytes-to-string (%read-string-bytes read-fn ntag)))
                          :keyword)))
         (if (eq kw :eof) :eof kw)))
      ((or (< tag +tls-count-limit+) (= tag +tls-long+))
       (%read-string-bytes read-fn tag))
      (t
       (error "Unexpected tag #x~2,'0X in token data channel" tag)))))

;;; Register medium wrappers for :token-list-stream and :chaos-token-list
(setf (gethash :token-list-stream *medium-wrappers*)
      (lambda (ms req) (declare (ignore req)) (make-token-stream :raw ms))
      (gethash :chaos-token-list *medium-wrappers*)
      (lambda (ms req) (declare (ignore req)) (make-token-stream :raw ms)))
