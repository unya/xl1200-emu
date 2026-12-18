;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: DOC-CONVERT.CHARSET; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; charset.lisp — Symbolics Standard Character Set to Unicode and PDF WinAnsi mapping.

(in-package "DOC-CONVERT.CHARSET")

;;; Symbolics Lisp Machine Standard Character Set (0x00..0x1F):
;;; 0x00 center-dot  0x01 down-arrow  0x02 alpha   0x03 beta
;;; 0x04 and         0x05 not         0x06 element 0x07 pi
;;; 0x08 lambda      0x09 gamma       0x0A delta   0x0B up-arrow
;;; 0x0C plus-minus  0x0D circle-plus 0x0E inf     0x0F partial
;;; 0x10 subset      0x11 superset    0x12 inter   0x13 union
;;; 0x14 forall      0x15 exists      0x16 otimes  0x17 lr-arrow
;;; 0x18 left-arrow  0x19 right-arrow 0x1A neq     0x1B lozenge
;;; 0x1C leq         0x1D geq         0x1E equiv   0x1F or

(defparameter *lispm-low-unicode*
  #(#x00B7 #x2193 #x03B1 #x03B2 #x2227 #x00AC #x2208 #x03C0
    #x03BB #x03B3 #x03B4 #x2191 #x00B1 #x2295 #x221E #x2202
    #x2282 #x2283 #x2229 #x222A #x2200 #x2203 #x2297 #x2194
    #x2190 #x2192 #x2260 #x25CA #x2264 #x2265 #x2261 #x2228))

(defun lispm-byte->unicode (byte)
  "Map a single Symbolics Standard Character Set byte (0..255) to a Unicode character or string."
  (cond
    ;; Standard printable ASCII
    ((and (>= byte #x20) (<= byte #x7E))
     (code-char byte))
    ;; Symbolics control / formatting characters (0x80..0x9F)
    ((= byte #x8D) #\Newline)           ; Return
    ((= byte #x89) #\Tab)               ; Tab
    ((= byte #x8A) #\Newline)           ; Line
    ((= byte #x8C) #\Page)              ; Page
    ((= byte #x88) #\Space)             ; Backspace (rare in doc strings)
    ((= byte #x80) #\Space)             ; Null / Space
    ;; Symbolics special math/logic glyphs (0x00..0x1F)
    ((< byte #x20)
     ;; Note: 0x0A can occasionally appear as LF in imported text; treat 0x0A as LF
     ;; only if it's not surrounded by math? In our corpus 0x0A appeared 11 times
     ;; (Unix-originated strings inside .sab files); map 0x0A to Newline!
     (if (= byte #x0A)
         #\Newline
         (code-char (aref *lispm-low-unicode* byte))))
    ;; 0x7F: integral sign in Symbolics charset
    ((= byte #x7F) (code-char #x222B))
    ;; Other high bytes: pass through Latin-1 printable or space
    ((and (>= byte #xA0) (<= byte #xFF))
     (code-char byte))
    (t #\Space)))

(defun lispm-bytes->unicode-string (octets &optional (start 0) (end (length octets)))
  "Decode a slice of Symbolics character bytes into a Unicode CL string."
  (let* ((len (- end start))
         (str (make-string len)))
    (dotimes (i len str)
      (setf (char str i) (lispm-byte->unicode (aref octets (+ start i)))))))

(defun normalize-lispm-string (str)
  "Normalize a raw string whose char-codes are Symbolics bytes into a Unicode string."
  (let* ((len (length str))
         (out (make-string len)))
    (dotimes (i len out)
      (let ((c (char-code (char str i))))
        (setf (char out i)
              (if (< c 256)
                  (lispm-byte->unicode c)
                  (char str i)))))))

;;; Clean ASCII / WinAnsi fallback for PDF Type 1 standard fonts so every
;;; character is 100% searchable in pdftotext and renders cleanly in all viewers.
(defun unicode-char->pdf-winansi (ch)
  (let ((code (char-code ch)))
    (cond
      ((and (>= code 32) (<= code 126)) (string ch))
      ((= code #x09) "    ")
      ((= code #x0A) (string #\Newline))
      ((= code #x0C) "")
      ((= code #x00B7) ".")
      ((= code #x00AC) "~")
      ((= code #x00B1) "+/-")
      ((= code #x2013) "-")
      ((= code #x2014) "--")
      ((= code #x2018) "'")
      ((= code #x2019) "'")
      ((= code #x201C) "\"")
      ((= code #x201D) "\"")
      ((= code #x2022) "*")
      ((= code #x2190) "<-")
      ((= code #x2191) "^")
      ((= code #x2192) "->")
      ((= code #x2193) "v")
      ((= code #x2194) "<->")
      ((= code #x2200) "forall ")
      ((= code #x2202) "d")
      ((= code #x2203) "exists ")
      ((= code #x2208) " in ")
      ((= code #x221E) "inf")
      ((= code #x2227) "/\\")
      ((= code #x2228) "\\/")
      ((= code #x2229) " intersect ")
      ((= code #x222A) " union ")
      ((= code #x222B) "integral ")
      ((= code #x2260) "!=")
      ((= code #x2261) "===")
      ((= code #x2264) "<=")
      ((= code #x2265) ">=")
      ((= code #x2282) " subset ")
      ((= code #x2283) " superset ")
      ((= code #x2295) "(+)")
      ((= code #x2297) "(x)")
      ((= code #x25CA) "<>")
      ((= code #x03B1) "alpha")
      ((= code #x03B2) "beta")
      ((= code #x03B3) "gamma")
      ((= code #x03B4) "delta")
      ((= code #x03BB) "lambda")
      ((= code #x03C0) "pi")
      ;; Standard WinAnsi Latin-1 range (160..255)
      ((and (>= code 160) (<= code 255)) (string ch))
      (t "?"))))

(defun unicode-string->pdf-winansi (str)
  "Convert a Unicode string to a PDF WinAnsi-safe string for Type 1 fonts."
  (with-output-to-string (out)
    (loop for ch across str
          do (write-string (unicode-char->pdf-winansi ch) out))))
