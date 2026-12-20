;;;; SPDX-License-Identifier: MIT
;;;; Symbolics Lisp Machine character set <-> Host ASCII/UTF-8 translation.
;;;;
;;;; Reference: docs/chaosnet-protocols-and-site-bootstrap.md §2.3
;;;;   0x8D (#o215) = #\Return / #\Newline (line terminator)
;;;;   0x8C (#o214) = #\Page (form feed)
;;;;   0x8A (#o212) = #\Linefeed
;;;;   0x89 (#o211) = #\Tab
;;;;   0x88 (#o210) = #\Backspace
;;;;   0x87 (#o207) = #\Rubout

(in-package #:gns.charset)

(defconstant +lispm-cr+     #x8D)
(defconstant +lispm-ff+     #x8C)
(defconstant +lispm-lf+     #x8A)
(defconstant +lispm-tab+    #x89)
(defconstant +lispm-bs+     #x88)
(defconstant +lispm-rubout+ #x87)

(defun lispm-byte-to-char (byte)
  "Convert a single LispM wire byte (0..255) to a host Common Lisp character."
  (case byte
    (#x8D #\Newline)
    (#x89 #\Tab)
    (#x8C #\Page)
    (#x8A #\Linefeed)
    (#x88 #\Backspace)
    (#x87 #\Rubout)
    (otherwise (code-char (logand byte #xFF)))))

(defun char-to-lispm-byte (ch)
  "Convert a host Common Lisp character to a LispM wire byte (0..255)."
  (case ch
    (#\Newline   +lispm-cr+)
    (#\Return    +lispm-cr+)
    (#\Tab       +lispm-tab+)
    (#\Page      +lispm-ff+)
    (#\Backspace +lispm-bs+)
    (#\Rubout    +lispm-rubout+)
    (otherwise
     (let ((code (char-code ch)))
       (cond
         ((= code 10) +lispm-cr+)
         ((= code 13) +lispm-cr+)
         ((= code 9)  +lispm-tab+)
         ((= code 12) +lispm-ff+)
         ((= code 8)  +lispm-bs+)
         ((= code 127) +lispm-rubout+)
         ((<= 0 code 255) code)
         (t (char-code #\?)))))))

(defun lispm-bytes-to-string (buf &key (start 0) end)
  "Decode LispM-encoded octet vector BUF[START..END) into a host CL string."
  (let* ((end (or end (length buf)))
         (len (max 0 (- end start)))
         (out (make-string len)))
    (loop for i from 0 below len
          do (setf (char out i) (lispm-byte-to-char (aref buf (+ start i)))))
    out))

(defun string-to-lispm-bytes (str &key (start 0) end)
  "Encode host CL string STR[START..END) into LispM wire octets (0x8D newlines)."
  (let* ((end (or end (length str)))
         (out (make-array (max 0 (- end start))
                          :element-type '(unsigned-byte 8)
                          :adjustable t
                          :fill-pointer 0)))
    (loop with i = start
          while (< i end)
          for ch = (char str i)
          do (cond
               ;; Collapse CRLF to a single LispM 0x8D
               ((and (char= ch #\Return)
                     (< (1+ i) end)
                     (char= (char str (1+ i)) #\Newline))
                (vector-push-extend +lispm-cr+ out)
                (incf i 2))
               (t
                (vector-push-extend (char-to-lispm-byte ch) out)
                (incf i))))
    (copy-octets out)))

(defun lispm-string-to-ascii (str)
  "Convert a string containing raw LispM control code-chars (e.g. code #x8D) to ASCII."
  (let* ((len (length str))
         (out (make-string len)))
    (loop for i from 0 below len
          do (setf (char out i) (lispm-byte-to-char (logand #xFF (char-code (char str i))))))
    out))

(defun ascii-string-to-lispm (str)
  "Convert a host ASCII string to a string whose char-codes are LispM wire bytes."
  (let ((bytes (string-to-lispm-bytes str)))
    (ascii-bytes-to-string bytes)))
