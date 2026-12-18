;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: CL-USER; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; tests/suite.lisp — Portable ANSI CL unit test suite for ivory-doc-convert.

(in-package "CL-USER")

(defvar *pass-count* 0)
(defvar *fail-count* 0)

(defmacro check (label form)
  `(handler-case
       (if ,form
           (incf *pass-count*)
           (progn
             (incf *fail-count*)
             (format *error-output* "FAIL: ~A~%" ,label)))
     (error (e)
       (incf *fail-count*)
       (format *error-output* "ERROR in ~A: ~A~%" ,label e))))

;;; --- Helper: Build a minimal valid synthetic .sab v7 binary in memory ---
(defun build-synthetic-sab ()
  (let ((buf (doc-convert.compat:make-octet-vector 256 :adjustable t :fill-pointer 0)))
    (labels ((b (x) (vector-push-extend (logand #xFF x) buf))
             (u16 (x) (b x) (b (ash x -8)))
             (u32 (x) (b x) (b (ash x -8)) (b (ash x -16)) (b (ash x -24)))
             (str (s)
               (b 11) (b (length s))
               (loop for ch across s do (b (char-code ch))))
             (sage-sym (s) (b 16) (str s))
             (kw-sym (s) (b 32) (str s)))
      ;; Magic (0) + Version (7)
      (u32 0) (b 7)
      ;; File attribute alist (opcode 31): list of 1 pair ((:COMPILATION-USER-ID "test"))
      (b 31) (b 13) (u16 1)
      (b 13) (u16 2) (kw-sym "COMPILATION-USER-ID") (str "test")
      ;; Placeholders for ps-ptr and idx-off
      (let ((ps-pos (length buf)))
        (u32 0) (u32 0)
        (let ((body-start (length buf)))
          ;; Patch ps-ptr
          (setf (aref buf ps-pos) (ldb (byte 8 0) body-start)
                (aref buf (+ ps-pos 1)) (ldb (byte 8 8) body-start)
                (aref buf (+ ps-pos 2)) (ldb (byte 8 16) body-start)
                (aref buf (+ ps-pos 3)) (ldb (byte 8 24) body-start))
          ;; Record 0: topic "Sample Function", type FUNCTION, fields: ARGLIST, ONELINER, CONTENTS
          ;; Symbol table for Record 0:
          ;;   0 = SAGE:FUNCTION, 1 = SAGE:ARGLIST, 2 = SAGE:ONELINER, 3 = SAGE:CONTENTS
          ;;   4 = SAGE:B, 5 = SAGE:EXAMPLE, 6 = SAGE:L
          (b 0)
          (b 2) (str "SAMPLE:FOO")      ; function-spec
          (b 1) (sage-sym "FUNCTION")   ; sym 0
          (b 3) (u16 3)                 ; 3 fields
          ;; Field 1: ARGLIST
          (b 4) (sage-sym "ARGLIST")    ; sym 1
          (b 9) (u16 1) (str "x &optional y")
          ;; Field 2: ONELINER
          (b 4) (sage-sym "ONELINER")   ; sym 2
          (b 9) (u16 1) (str "Computes foo of x and y.")
          ;; Field 3: CONTENTS (text + @B(...) + @L(...) + @Example(...) + fat string)
          (b 4) (sage-sym "CONTENTS")   ; sym 3
          (b 9) (u16 5)
          ;; 3.1 plain text with Symbolics 0x8D return and 0x1C <=
          (b 11) (b 14)
          (dolist (c '(#x52 #x65 #x74 #x75 #x72 #x6E #x73 #x20 #x78 #x20 #x1C #x20 #x79 #x20)) (b c))
          ;; 3.2 @B(bold text)
          (b 5) (b 6) (sage-sym "B") (b 7) (u16 0) (b 9) (u16 1) (str "bold text")
          ;; 3.3 @L(car)
          (b 21) (b 23) (sage-sym "L") (b 13) (u16 1) (str "car")
          ;; 3.4 @Example((sample:foo 1 2))
          (b 5) (b 6) (sage-sym "EXAMPLE") (b 7) (u16 0) (b 9) (u16 1) (str "(sample:foo 1 2)")
          ;; 3.5 fat string (opcode 34): RLE 4-byte "Bold" in :BOLD face
          (b 34)
          ;; header=0x02 (opcode=1 RLE, nbytes=1), len=4
          (b #x02) (b 4)
          ;; typedef: n=6, idx-size=1 -> 0x06, idx=1, bits=0, offset=0, charset=nil(0x10),
          ;; style(3 fields -> 0x18): nil(0x10), :BOLD(0x14 04 "BOLD"), nil(0x10), font="CPTFONTCB"
          (b #x06) (b 1) (b 0) (b 0) (b #x10)
          (b #x18) (b #x10) (b #x14) (b 4) (b 66) (b 79) (b 76) (b 68) (b #x10)
          (b 9) (loop for ch across "CPTFONTCB" do (b (char-code ch)))
          (b 0) ; end of char types
          ;; RLE run: len=4, type=1, "Bold"
          (b 4) (b 1) (b 66) (b 111) (b 108) (b 100)
          ;; Index at idx-off
          (let ((idx-off (length buf)))
            (setf (aref buf (+ ps-pos 4)) (ldb (byte 8 0) idx-off)
                  (aref buf (+ ps-pos 5)) (ldb (byte 8 8) idx-off)
                  (aref buf (+ ps-pos 6)) (ldb (byte 8 16) idx-off)
                  (aref buf (+ ps-pos 7)) (ldb (byte 8 24) idx-off))
            ;; Index (opcode 28): 1 item
            (b 28) (u32 1)
            (b 30)
            (b 2) (str "SAMPLE:FOO")
            (b 1) (sage-sym "FUNCTION")
            (u16 2)
            (b 4) (sage-sym "UNIQUE-ID") (b 35) (str "TEST-UID-001")
            (b 4) (sage-sym "UNIQUE-INDEX") (b 10) (u32 42))))
      (coerce buf '(simple-array (unsigned-byte 8) (*))))))

;;; --- 1. Charset Tests ---
(check "charset: 0x8D -> Newline"
       (char= (doc-convert.charset:lispm-byte->unicode #x8D) #\Newline))
(check "charset: 0x89 -> Tab"
       (char= (doc-convert.charset:lispm-byte->unicode #x89) #\Tab))
(check "charset: 0x1C -> <= unicode"
       (= (char-code (doc-convert.charset:lispm-byte->unicode #x1C)) #x2264))
(check "charset: unicode->pdf-winansi transliterates <= and ->"
       (and (string= (doc-convert.charset:unicode-string->pdf-winansi
                      (coerce (list (code-char #x2264) #\Space (code-char #x2192)) 'string))
                     "<= ->")))

;;; --- 2. Synthetic .SAB Parse & Fat-String Tests ---
(let* ((octets (build-synthetic-sab))
       (sf (doc-convert.sab:parse-sab-octets octets "synthetic.sab"))
       (rec (first (doc-convert.sab:sab-file-records sf))))
  (check "sab: version is 7" (= (doc-convert.sab:sab-file-version sf) 7))
  (check "sab: 1 record parsed" (= (length (doc-convert.sab:sab-file-records sf)) 1))
  (check "sab: record title" (string= (doc-convert.sab:sab-record-title rec) "SAMPLE:FOO"))
  (check "sab: unique-id paired from index"
         (string= (doc-convert.sab:sab-record-unique-id rec) "TEST-UID-001"))
  (check "sab: unique-index paired from index"
         (= (doc-convert.sab:sab-record-unique-index rec) 42))
  ;; Check fat-string decoded inside CONTENTS
  (let* ((contents (doc-convert.sab:sab-record-field rec "CONTENTS"))
         (fs (fifth contents)))
    (check "fat-string: decoded as fat-string struct" (doc-convert.bin-string:fat-string-p fs))
    (check "fat-string: plain text is Bold"
           (string= (doc-convert.bin-string:fat-string-plain-text fs) "Bold"))
    (check "fat-string: face is :BOLD"
           (eq (doc-convert.bin-string:styled-run-face
                (first (doc-convert.bin-string:fat-string-runs fs)))
               :bold)))
  ;; --- 3. IR Lowering + Markdown + Org + PDF Emitters ---
  (let* ((doc (doc-convert.ir:build-document-from-file sf))
         (md (doc-convert.emit.md:emit-markdown doc :toc t))
         (org (doc-convert.emit.org:emit-org doc :toc t))
         (pdf (doc-convert.emit.pdf:emit-pdf-octets doc :toc t))
         (pdf-str (map 'string #'code-char pdf)))
    (check "md: contains title" (not (null (search "# SAMPLE:FOO" md))))
    (check "md: contains arglist" (not (null (search "x &optional y" md))))
    (check "md: contains bold text" (not (null (search "**bold text**" md))))
    (check "md: contains @L code" (not (null (search "`car`" md))))
    (check "md: contains lisp code block" (not (null (search "```lisp" md))))
    (check "md: contains fat-string bold" (not (null (search "**Bold**" md))))
    (check "org: contains #+TITLE" (not (null (search "#+TITLE: SAMPLE:FOO" org))))
    (check "org: contains :CUSTOM_ID:" (not (null (search ":CUSTOM_ID:" org))))
    (check "org: contains #+begin_src lisp" (not (null (search "#+begin_src lisp" org))))
    (check "pdf: starts with %PDF-1.4" (doc-convert.compat:string-prefix-p "%PDF-1.4" pdf-str))
    (check "pdf: contains xref and %%EOF"
           (and (not (null (search "xref" pdf-str)))
                (not (null (search "%%EOF" pdf-str)))))
    (check "pdf: contains searchable text"
           (and (not (null (search "(SAMPLE:FOO)" pdf-str)))
                (not (null (search "bold" pdf-str)))
                (not (null (search "<=" pdf-str)))))))

(format t "~%Unit tests: ~D passed, ~D failed.~%" *pass-count* *fail-count*)
(doc-convert.compat:exit-process (if (zerop *fail-count*) 0 1))
