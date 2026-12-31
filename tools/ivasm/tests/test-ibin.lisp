;;;; SPDX-License-Identifier: MIT
;;;; tests/test-ibin.lisp — Comprehensive unit tests for all 42 Genera .IBIN BIN-OPs,
;;;;                        table-reservation order, high-level authoring, patching & unbin.

(in-package #:ivasm.tests)

(defun build-ibin-from-ast (cmds &optional sections)
  (emit-ibin-ast cmds (or sections nil)))

(defun assert-ibin-ast-roundtrip (label cmds &optional sections)
  (let* ((raw (build-ibin-from-ast cmds sections))
         (parsed (parse-ibin-stream raw))
         (rebuilt (emit-ibin-ast (ibin-parsed-commands parsed)
                                 (or sections nil))))
    (assert-true (octets-equal-p raw rebuilt)
                 (format nil "~A: binary round-trip mismatch" label))
    parsed))

(deftest test-ibin-all-number-and-string-ops
  ;; Covers: FORMAT-VERSION, NUMBER-IMMEDIATE (-2048, -1, 0, 2047), 32-BIT-FIXNUM,
  ;; INTEGER (bignum), NEGATIVE-INTEGER, RATIO, IEEE-SINGLE-FLOAT, IEEE-DOUBLE-FLOAT,
  ;; COMPLEX, legacy FLOAT, NEGATIVE-FLOAT, EXTENDED-NUMBER, STRING-IMMEDIATE (even, odd,
  ;; non-ASCII bytes + non-zero pad), STRING (long), EOF.
  (let* ((cmds '((:version (:imm 5))
                 (:form (:imm -2048))
                 (:form (:imm -1))
                 (:form (:imm 0))
                 (:form (:imm 2047))
                 (:form (:fix32 -2147483648))
                 (:form (:fix32 2147483647))
                 (:form (:int (:imm 3) #x1234 #x5678 #x9ABC))
                 (:form (:neg-int (:imm 2) #x0001 #x0002))
                 (:form (:ratio (:imm 3) (:imm 4)))
                 (:form (:f32 #x3FC00000))          ; 1.5f0
                 (:form (:f32 #x80000000))          ; -0.0f0
                 (:form (:f64 #x3FF80000 #x00000000)) ; 1.5d0
                 (:form (:complex (:imm 1) (:imm -2)))
                 (:form (:float (:imm 1) (:imm 0)))
                 (:form (:neg-float (:imm 3) (:imm -1)))
                 (:form (:extnum (:imm 2) (:imm 1) (:imm 5) (:imm 7)))
                 (:form (:str "ABCD"))
                 (:form (:str "ABC"))
                 (:form (:str (:bytes 6 10 255) :pad #x5A))
                 (:form (:str-long (:imm 5) "HELLO"))
                 (:eof)))
         (parsed (assert-ibin-ast-roundtrip "numbers-and-strings" cmds)))
    (assert-equal 5 (ibin-parsed-version parsed) "version 5")
    ;; Verify table slot values for FOR-VALUE ops:
    ;; slot 0: bignum #x9ABC56781234
    ;; slot 1: neg-int -#x00020001
    ;; slot 2: ratio (3/4)
    ;; slot 3: float
    ;; slot 4: neg-float
    ;; slot 5: extnum
    ;; slot 6..9: 4 strings
    (let ((tbl (ibin-parsed-table parsed)))
      (assert-equal 10 (length tbl) "exact table count for FOR-VALUE ops only")
      (assert-equal #x9ABC56781234 (aref tbl 0) "positive bignum")
      (assert-equal (- #x20001) (aref tbl 1) "negative bignum")
      (assert-equal "ABCD" (aref tbl 6) "even ASCII string")
      (assert-equal "ABC" (aref tbl 7) "odd ASCII string")
      (assert-equal "\\x06\\x0A\\xFF" (aref tbl 8) "non-ASCII display string")
      (assert-equal "HELLO" (aref tbl 9) "long string"))
    ;; Verify pure-CL IEEE-754 formatter
    (assert-equal "-0.0f0" (ibin-format-ieee-f32 #x80000000) "neg zero f32")
    (assert-equal "-Inf" (ibin-format-ieee-f32 #xFF800000) "neg inf f32")
    (assert-equal "+Inf" (ibin-format-ieee-f64 #x7FF00000 #x00000000) "pos inf f64")))

(deftest test-ibin-table-reservation-and-list-ops
  ;; Verifies exact Genera reserve-before-body table slot order across:
  ;;   BIN-OP-INITIALIZE-LIST-IMMEDIATE (proper + dotted),
  ;;   BIN-OP-INITIALIZE-LIST (long form),
  ;;   BIN-OP-LIST[-IMMEDIATE], BIN-OP-LIST*[-IMMEDIATE],
  ;;   BIN-OP-TABLE-STORE, BIN-OP-TABLE-STORE-INITIALIZER,
  ;;   BIN-OP-TABLE-FETCH (IMMEDIATE, MEDIUM, LARGE, general).
  (let* ((cmds '((:version (:imm 5))
                 ;; slots 0, 1, 2 = 3 cons cells; slot 3 = "A", slot 4 = "B", slot 5 = "C"
                 (:form (:init-list nil (:str "A") (:str "B") (:str "C")))
                 ;; Fetch tail (slot 1 -> ("B" "C")) and string "A" (slot 3)
                 (:form (:tref 1))
                 (:form (:tref-med 3))
                 (:form (:tref-large 5))
                 (:form (:tref-val (:imm 4)))
                 ;; Dotted init-list: slots 6, 7 = 2 cons cells; tail fetches slot 3 ("A")
                 (:form (:init-list t (:imm 10) (:imm 20) (:tref 3)))
                 ;; Long init-list: dotify=NIL (slot 8 = sym NIL, slot 9 = str "NIL"),
                 ;; then reserves slots 10, 11 for 2 conses
                 (:form (:init-list-long (:sym (:str "NIL")) (:imm 2) (:imm 100) (:imm 200)))
                 ;; Unshared lists: slot 12 = list, slot 13 = list*, slot 14 = list-long, slot 15 = list*-long
                 (:form (:list (:imm 1) (:imm 2)))
                 (:form (:list* (:imm 1) (:imm 2) (:imm 3)))
                 (:form (:list-long (:imm 2) (:imm 4) (:imm 5)))
                 (:form (:list*-long (:imm 2) (:imm 6) (:imm 7)))
                 ;; TABLE-STORE reserves slot 16 BEFORE reading sub-value (slot 17 = "STORED")
                 (:tstore (:str "STORED"))
                 ;; TABLE-STORE-INITIALIZER reserves slot 18 BEFORE maker (slot 19 = "MAKER"),
                 ;; then executes initializer command (SETQ)
                 (:tstore-init (:str "MAKER") (:setq (:tref 8) (:tref 18)))
                 (:eof)))
         (parsed (assert-ibin-ast-roundtrip "table-reservation-and-lists" cmds))
         (tbl (ibin-parsed-table parsed)))
    (assert-equal 20 (length tbl) "exact 20 reserved slots")
    (assert-equal '("A" "B" "C") (aref tbl 0) "slot 0 full spine")
    (assert-equal '("B" "C") (aref tbl 1) "slot 1 shared tail")
    (assert-equal '("C") (aref tbl 2) "slot 2 final cons")
    (assert-equal "A" (aref tbl 3) "slot 3 string A")
    (assert-equal '(10 20 . "A") (aref tbl 6) "slot 6 dotted init-list")
    (assert-equal '(100 200) (aref tbl 10) "slot 10 long init-list")
    (assert-equal '(1 2) (aref tbl 12) "slot 12 unshared list")
    (assert-equal '(1 2 . 3) (aref tbl 13) "slot 13 unshared list*")
    (assert-equal "STORED" (aref tbl 16) "slot 16 table-store")
    (assert-equal "MAKER" (aref tbl 18) "slot 18 table-store-initializer")))

(deftest test-ibin-symbols-arrays-chars-and-effects
  ;; Covers: FILE-ATTRIBUTE-LIST, PACKAGE, SYMBOL, PACKAGE-SYMBOL, VALUE-CELL-LOCATION,
  ;; FDEFINITION-LOCATION, FDEFINE, DEFCONST, DEFVAR, SETQ, PUTPROP, MAKE-INSTANCE-IMMEDIATE,
  ;; SMALL-CHARACTER, CHARACTER-SET, CHARACTER-STYLE, CHARACTER,
  ;; ARRAY, INITIALIZE-ARRAY, INITIALIZE-NUMERIC-ARRAY, INITIALIZE-AND-RETURN-ARRAY,
  ;; INITIALIZE-AND-RETURN-NUMERIC-ARRAY, CONVERT-ARRAY-TO-FLOATING, EMBEDDED-CONSTANT-IMMEDIATE.
  (let* ((cmds '((:version (:imm 5))
                 (:attrs (:init-list nil
                           (:psym (:str "") (:str "PACKAGE"))
                           (:psym (:tref 3) (:str "USER"))))
                 (:form (:pkg (:str "COMMON-LISP")))
                 (:form (:psym (:tref 6) (:str "CAR")))
                 (:form (:vcell (:sym (:str "*X*"))))
                 (:form (:fdef (:sym (:str "BAR"))))
                 (:defconst (:tref 9) (:imm 42))
                 (:defvar (:tref 9) (:imm 0) (:str "doc"))
                 (:setq (:tref 9) (:imm 99))
                 (:putprop (:tref 9) (:imm 1) (:tref 2))
                 (:form (:make-instance (:sym (:str "MY-FLAVOR")) (:tref 2) (:imm 7)))
                 (:form (:schar (:imm 65)))
                 (:form (:cset (:str "STANDARD")))
                 (:form (:cstyle (:str "FIX") (:str "ROMAN") (:str "NORMAL") (:tref 9)))
                 (:form (:char (:imm 0) (:tref 17) (:imm 65) (:tref 19)))
                 (:init-array (:array (:imm 2)) (:imm 2) (:imm 10) (:imm 20))
                 (:init-num-array (:array (:imm 4) (:tref 2) (:sym (:str "ART-16B")))
                                  (:imm 4) #x0001 #x0002 #x0003 #x0004)
                 (:form (:init-ret-array (:array (:imm 1)) (:imm 1) (:imm 77)))
                 (:form (:conv-float-array
                         (:init-ret-num-array (:array (:imm 2)) (:imm 4)
                                              #x0000 #x3F80 #x0000 #x4000)))
                 (:form (:embedded-const 12 0))
                 (:fdefine (:tref 12) (:tref 11))
                 (:eof)))
         (parsed (assert-ibin-ast-roundtrip "symbols-arrays-chars-effects" cmds)))
    (assert-true (consp (ibin-parsed-attributes parsed)) "parsed attributes present")))

(deftest test-ibin-rejects-3600-l-compiled-function
  ;; BIN-OP-L-COMPILED-FUNCTION (#xF025) must signal a clear error instead of corrupting stream
  (let ((bad (make-octet-vector 8 :adjustable t :fill-pointer 0)))
    (push-u16-le #xF013 bad)
    (push-u16-le 5 bad)
    (push-u16-le #xF025 bad)
    (push-u16-le #xF011 bad)
    (let ((caught nil))
      (handler-case (parse-ibin-stream bad)
        (error (e)
          (setf caught (search "3600" (format nil "~A" e)))))
      (assert-true caught "3600 BIN-OP-L-COMPILED-FUNCTION cleanly rejected"))))

(deftest test-ibin-high-level-authoring-and-roundtrip
  ;; Assemble examples/hello-ibin.lisp (high-level authoring mode), verify structure,
  ;; inspect/unbin output, and 0-diff disasm -> asm round-trip!
  (let* ((ex-path (merge-pathnames "../examples/hello-ibin.lisp" *load-truename*)))
    (multiple-value-bind (mod octets) (assemble-file ex-path)
      (declare (ignore mod))
      (assert-equal #xF013 (u16-le-ref octets 0) "IBIN header #xF013")
      (assert-equal 5 (u16-le-ref octets 2) "IBIN version 5")
      (let ((parsed (parse-ibin-stream octets)))
        (assert-equal 5 (ibin-parsed-version parsed) "parsed version 5")
        (assert-equal 3 (length (ibin-parsed-functions parsed)) "3 compiled functions")
        ;; Every auto-generated function must have suffix-size = 1 (EXTRA-INFO present)
        (dolist (fn (ibin-parsed-functions parsed))
          (assert-equal 1 (ibin-compiled-fn-suffix-size fn) "auto EXTRA-INFO suffix-size=1")
          (assert-true (>= (ibin-compiled-fn-total-size fn) 4) "valid total-size"))
        ;; Verify second function (sum-to) has a :relative call-compiled-even at offset 0
        (let* ((fn-sum (second (ibin-parsed-functions parsed)))
               (wattrs (ibin-compiled-fn-word-attrs fn-sum))
               (rel-found nil))
          (maphash (lambda (idx attr)
                     (declare (ignore idx))
                     (when (eq (getf attr :kind) :relative)
                       (setf rel-found t)))
                   wattrs)
          (assert-true rel-found "sum-to contains :relative self-call"))
        ;; Verify third function (call-add) has a :fasl :fdef reference to LISP:+
        (let* ((fn-add (third (ibin-parsed-functions parsed)))
               (wattrs (ibin-compiled-fn-word-attrs fn-add))
               (fdef-found nil))
          (maphash (lambda (idx attr)
                     (declare (ignore idx))
                     (when (and (eq (getf attr :kind) :fasl)
                                (stringp (getf attr :note))
                                (search "LISP:+" (getf attr :note)))
                       (setf fdef-found t)))
                   wattrs)
          (assert-true fdef-found "call-add contains FDEF LISP:+")))
      ;; Verify 0-diff disasm -> asm round-trip on the assembled binary
      (let* ((dis-mod (disassemble-container octets :format :ibin-fasl))
             (dis-src (disassemble-to-string dis-mod)))
        (multiple-value-bind (mod2 rebuilt) (assemble-string dis-src :format-override :ibin-fasl)
          (declare (ignore mod2))
          (assert-true (octets-equal-p octets rebuilt) "hello-ibin disasm->asm 0-diff round-trip")))
      ;; Verify inspect and unbin render without errors and include expected symbols
      (let ((insp (with-output-to-string (s)
                    (inspect-container (find-format :ibin-fasl) octets s)))
            (unb  (with-output-to-string (s)
                    (unbin-container octets s :pathname "hello.ibin"))))
        (assert-true (search "IVASM-DOUBLE-PLUS-ONE" insp) "inspect shows function name")
        (assert-true (search "LISP:+" insp) "inspect shows external call LISP:+")
        (assert-true (search "BIN-OP-FDEFINE" unb) "unbin shows BIN-OP-FDEFINE")
        (assert-true (search "BIN-OP-I-COMPILED-FUNCTION" unb) "unbin shows compiled fn")))))

(deftest test-ibin-instruction-patching-auto-resize
  ;; Disassemble an authored .ibin, insert an extra instruction into FN-0, re-assemble,
  ;; and verify total-size automatically grows by 1 word and re-parses cleanly!
  (let ((src "(module :arch :ivory-rev4 :format :ibin-fasl
                (section :vma 0 :name :patch-me :meta (:fdefine (:sym \"USER\" \"PATCH-ME\"))
                  (entry-rest-not-accepted 2 2)
                  (push (imm 1))
                  (return-single :tos)))"))
    (multiple-value-bind (m1 bin1) (assemble-string src)
      (declare (ignore m1))
      (let* ((p1 (parse-ibin-stream bin1))
             (orig-total (ibin-compiled-fn-total-size (first (ibin-parsed-functions p1))))
             (dis-mod (disassemble-container bin1 :format :ibin-fasl))
             (dis-src (disassemble-to-string dis-mod))
             ;; Insert an extra (no-op) word right before the suffix comment
             (marker "; --- SUFFIX")
             (pos (search marker dis-src)))
        (assert-true pos "suffix separator comment present in disasm")
        (let ((patched-clean (with-output-to-string (out)
                               (write-string (subseq dis-src 0 pos) out)
                               (format out "  (:word :cdr :next :even (no-op) :odd (no-op))~%  ")
                               (write-string (subseq dis-src pos) out))))
          (multiple-value-bind (m2 bin2) (assemble-string patched-clean :format-override :ibin-fasl)
            (declare (ignore m2))
            (let* ((p2 (parse-ibin-stream bin2))
                   (new-total (ibin-compiled-fn-total-size (first (ibin-parsed-functions p2)))))
              (assert-equal (1+ orig-total) new-total
                            "patched compiled function total-size auto-incremented by 1"))))))))

;;; =========================================================================
;;; FASL View Modes (:forms, :disasm-only, :summary), Header Normalization,
;;; --fn Filtering, --no-annotate, and Zetalisp Non-ASCII Symbol Handling
;;; =========================================================================

(defun split-lines-simple (str)
  "Portable ANSI CL string line splitter."
  (let ((len (length str))
        (start 0)
        (lines nil))
    (loop
      (let ((nl (position #\Newline str :start start)))
        (push (subseq str start (or nl len)) lines)
        (if nl
            (setf start (1+ nl))
            (return (nreverse lines)))))))

(defun build-rich-synthetic-ibin ()
  "Construct a synthetic v5 .IBIN with:
  - File attributes, DEFVAR, DEFCONST, SETQ, EVAL-FORM (with vector, list, string, ratio,
    and Zetalisp non-ASCII symbol bytes),
  - Top-level BIN-OP-FDEFINE function USER:COMPUTE-PIXEL with full EXTRA-INFO
    (ARGLIST, :VARIABLE-CREATION-ALIST, :INSTANCE-VARIABLE-INSTRUCTIONS,
     :CONSTANTS-OPEN-CODED, LT:INLINE-FORM) + branch + LDB + FP/LP + internal reg + FDEF call,
  - Deeply nested BIN-OP-FORM flavor method (:METHOD MY-BOARD :DRAW-RECT) at AST depth >= 3."
  (let* ((w-entry (make-packed-word +cdr-jump+ (logior (ash #o177 10) 4) 4)) ; min=2 max=2
         (w-body0 (make-packed-word +cdr-next+
                                    (encode-halfword '(push (fp 2)) 1 nil)
                                    (encode-halfword '(ldb (byte 4 5)) 1 t)))
         (w-body1 (make-packed-word +cdr-next+
                                    (encode-halfword '(branch-false (rel 4)) 2 nil)
                                    (encode-halfword '(push-instance-variable (imm 3)) 2 t)))
         (w-body2 (make-packed-word +cdr-next+
                                    (encode-halfword '(push (imm 42)) 3 nil)
                                    (encode-halfword '(read-internal-register :bar-0) 3 t)))
         (w-call  (make-ivory-word +cdr-jump+ #o50 0)) ; call-compiled-even -> :fasl FDEF
         (w-ret   (make-packed-word +cdr-next+
                                    (encode-halfword '(finish-call-n :value 1) 5 nil)
                                    (encode-halfword '(return-single :tos) 5 t)))
         (w-extra (make-ivory-word +cdr-nil+ #o25 0))
         (fn0-words (vector w-entry w-body0 w-body1 w-body2 w-call w-ret w-extra))
         (fn0-attrs (make-hash-table :test #'eql))
         ;; Nested flavor method words
         (m-entry (make-packed-word +cdr-jump+ (logior (ash #o176 10) 3) 4)) ; min=1 max=2 &rest
         (m-body  (make-packed-word +cdr-next+
                                    (encode-halfword '(push (fp 2)) 1 nil)
                                    (encode-halfword '(return-single :tos) 1 t)))
         (m-extra (make-ivory-word +cdr-nil+ #o25 0))
         (fn1-words (vector m-entry m-body m-extra))
         (fn1-attrs (make-hash-table :test #'eql)))
    ;; Word 4: FDEF call to LISP:+
    (setf (gethash 4 fn0-attrs)
          (list :kind :fasl :type-from-tag t :relative nil :extra-bits 0
                :expr '(:fdef (:psym (:str "LISP") (:str "+")))))
    ;; Word 6 (suffix EXTRA-INFO) for USER:COMPUTE-PIXEL
    (setf (gethash 6 fn0-attrs)
          (list :kind :fasl :type-from-tag nil :relative nil :extra-bits 0
                :expr '(:list
                        (:psym (:str "USER") (:str "COMPUTE-PIXEL"))
                        (:list* (:sym (:str "ARGLIST"))
                                (:list (:sym (:str "X")) (:sym (:str "Y"))))
                        (:list* (:psym (:str "") (:str "VARIABLE-CREATION-ALIST"))
                                (:list (:list (:imm 0) (:sym (:str "X")) (:sym (:str "Y")))))
                        (:list* (:psym (:str "") (:str "INSTANCE-VARIABLE-INSTRUCTIONS"))
                                (:list (:list (:sym (:str "FB-BASE")) (:imm 5))))
                        (:list* (:psym (:str "") (:str "CONSTANTS-OPEN-CODED"))
                                (:list (:list (:list* (:sym (:str "+PIXEL-TAG+")) (:imm 42)))))
                        (:list* (:psym (:str "LT") (:str "INLINE-FORM"))
                                (:list (:list (:sym (:str "+")) (:sym (:str "X")) (:sym (:str "Y"))))))))
    ;; Word 2 (suffix EXTRA-INFO) for (:METHOD MY-BOARD :DRAW-RECT)
    (setf (gethash 2 fn1-attrs)
          (list :kind :fasl :type-from-tag nil :relative nil :extra-bits 0
                :expr '(:list
                        (:list (:psym (:str "") (:str "METHOD"))
                               (:sym (:str "MY-BOARD"))
                               (:psym (:str "") (:str "DRAW-RECT")))
                        (:list* (:sym (:str "ARGLIST"))
                                (:list (:sym (:str "RECT"))
                                       (:sym (:str "&REST"))
                                       (:sym (:str "OPTS")))))))
    (let* ((sec0 (make-ir-section :name :fn-0 :vma 0 :words fn0-words :word-attrs fn0-attrs
                                  :meta (list :total-size 9 :suffix-size 1
                                              :total-size-ast '(:imm 9)
                                              :suffix-size-ast '(:imm 1)
                                              :name-storage-ast '(:list (:psym (:str "USER") (:str "COMPUTE-PIXEL"))))))
           (sec1 (make-ir-section :name :fn-1 :vma 0 :words fn1-words :word-attrs fn1-attrs
                                  :meta (list :total-size 5 :suffix-size 1
                                              :total-size-ast '(:imm 5)
                                              :suffix-size-ast '(:imm 1)
                                              :name-storage-ast '(:list (:list (:psym (:str "") (:str "METHOD"))
                                                                               (:sym (:str "MY-BOARD"))
                                                                               (:psym (:str "") (:str "DRAW-RECT")))))))
           (cmds '((:version (:imm 5))
                   (:attrs (:list (:psym (:str "") (:str "PACKAGE"))
                                  (:psym (:str "") (:str "USER"))))
                   (:defvar (:sym (:str "*BOARD-WIDTH*")) (:imm 1280) (:str "width"))
                   (:defconst (:sym (:str "+BOARD-HEIGHT+")) (:imm 1024))
                   (:setq (:sym (:str "*BOARD-MODE*")) (:imm 7))
                   ;; EVAL-FORM containing list, vector, string, ratio, and Zetalisp non-ASCII symbol
                   (:form (:list (:sym (:str "REGISTER-TABLE"))
                                 (:init-ret-array (:array (:imm 3)) (:imm 3)
                                                  (:imm 10) (:imm 20) (:imm 30))
                                 (:str "hello-world")
                                 (:ratio (:imm 3) (:imm 4))
                                 (:sym (:str (:bytes 65 #xC3 66)))))
                   ;; Top-level BIN-OP-FDEFINE
                   (:fdefine (:psym (:str "USER") (:str "COMPUTE-PIXEL"))
                             (:compiled-fn :fn-0))
                   ;; Nested BIN-OP-FORM containing a flavor method compiled function
                   (:form (:list (:psym (:str "SI") (:str "DEFUN-METHOD"))
                                 (:list (:psym (:str "") (:str "METHOD"))
                                        (:sym (:str "MY-BOARD"))
                                        (:psym (:str "") (:str "DRAW-RECT")))
                                 (:list (:compiled-fn :fn-1))))
                   (:eof))))
      (emit-ibin-ast cmds (list sec0 sec1)))))

(deftest test-ibin-normalized-headers-and-roundtrip
  (let ((octets (build-rich-synthetic-ibin)))
    ;; 1. Lossless disasm -> asm round-trip still 0-diff
    (let* ((dis-mod (disassemble-container octets :format :ibin-fasl))
           (dis-src (disassemble-to-string dis-mod)))
      (multiple-value-bind (mod2 rebuilt) (assemble-string dis-src :format-override :ibin-fasl)
        (declare (ignore mod2))
        (assert-true (octets-equal-p octets rebuilt) "rich synthetic .ibin 0-diff round-trip")))
    ;; 2. Normalized `; --- Disassembly of ...` header at column 0 in :raw, :forms, and :disasm-only
    (dolist (mode '(:raw :forms :disasm-only))
      (let* ((out (with-output-to-string (s)
                    (unbin-container octets s :pathname "synthetic.ibin" :mode mode)))
             (lines (split-lines-simple out))
             (hdrs (remove-if-not (lambda (ln) (search "; --- Disassembly of " ln)) lines)))
        (assert-equal 2 (length hdrs)
                      (format nil "mode ~S must emit 2 disassembly headers (top-level + nested)" mode))
        (dolist (h hdrs)
          (assert-true (and (>= (length h) 21)
                            (string= "; --- Disassembly of " (subseq h 0 21)))
                       (format nil "mode ~S header must start at column 0, got ~S" mode h)))))))

(deftest test-ibin-forms-view-mode
  (let* ((octets (build-rich-synthetic-ibin))
         (out (with-output-to-string (s)
                (unbin-container octets s :pathname "synthetic.ibin" :mode :forms))))
    ;; Compact Lisp forms reconstructed
    (assert-true (search "(defvar *BOARD-WIDTH*" out) "--forms reconstructs defvar")
    (assert-true (search "1280" out) "--forms defvar value")
    (assert-true (search "(defconst +BOARD-HEIGHT+" out) "--forms reconstructs defconst")
    (assert-true (search "1024" out) "--forms defconst value")
    (assert-true (search "(setq *BOARD-MODE*" out) "--forms reconstructs setq")
    (assert-true (search "(REGISTER-TABLE" out) "--forms reconstructs eval-form list")
    (assert-true (search "#(10 20 30)" out) "--forms reconstructs compact vector")
    (assert-true (search "\"hello-world\"" out) "--forms reconstructs string")
    (assert-true (search "3/4" out) "--forms reconstructs ratio")
    (assert-true (search "A\\xC3B" out) "--forms renders Zetalisp non-ASCII symbol cleanly")
    (assert-true (search "(fdefine USER:COMPUTE-PIXEL" out) "--forms reconstructs fdefine")
    (assert-true (search "SI:DEFUN-METHOD" out) "--forms reconstructs nested eval-form")
    ;; No raw BIN-OP-* spam
    (assert-true (null (search "BIN-OP-INITIALIZE-LIST" out)) "--forms omits BIN-OP-INITIALIZE-LIST")
    (assert-true (null (search "BIN-OP-SYMBOL" out)) "--forms omits BIN-OP-SYMBOL")
    (assert-true (null (search "BIN-OP-STRING-IMMEDIATE" out)) "--forms omits BIN-OP-STRING-IMMEDIATE")
    ;; Annotated disassembly present by default
    (assert-true (search "fp|2=X" out) "--forms annotates FP locals")
    (assert-true (search "(byte 4 5) <8:5>" out) "--forms annotates LDB byte-spec")
    ;; --no-annotate cleanly suppresses inline annotations in --forms
    (let ((no-ann (with-output-to-string (s)
                    (unbin-container octets s :pathname "synthetic.ibin" :mode :forms :annotate nil))))
      (assert-true (search "(fdefine USER:COMPUTE-PIXEL" no-ann) "--forms --no-annotate keeps forms")
      (assert-true (null (search "fp|2=X" no-ann)) "--forms --no-annotate omits local notes")
      (assert-true (null (search "(byte 4 5) <8:5>" no-ann)) "--forms --no-annotate omits byte-spec notes"))))

(deftest test-ibin-disasm-only-and-no-annotate
  (let* ((octets (build-rich-synthetic-ibin))
         (out (with-output-to-string (s)
                (unbin-container octets s :pathname "synthetic.ibin" :mode :disasm-only)))
         (no-ann (with-output-to-string (s)
                   (unbin-container octets s :pathname "synthetic.ibin" :mode :disasm-only :annotate nil))))
    ;; Emits ONLY compiled functions/methods (no raw BIN-OPs, no top-level defvar/setq)
    (assert-true (null (search "BIN-OP-" out)) "--disasm-only omits raw BIN-OP-*")
    (assert-true (null (search "REGISTER-TABLE" out)) "--disasm-only omits top-level eval-forms")
    (assert-true (null (search "*BOARD-WIDTH*" out)) "--disasm-only omits defvar")
    ;; Normalized headers + rich metadata + annotations
    (assert-true (search "; --- Disassembly of USER:COMPUTE-PIXEL" out) "top-level fn header")
    (assert-true (search "; --- Disassembly of (:METHOD MY-BOARD :DRAW-RECT)" out) "flavor method header")
    (assert-true (search ";   entry     : min=2 max=2" out) "decoded entry header")
    (assert-true (search ";   entry     : min=1 max=2 &rest" out) "decoded &rest entry header")
    (assert-true (search ";   arglist   : (X Y)" out) "fn0 arglist")
    (assert-true (search ";   arglist   : (RECT &REST OPTS)" out) "method arglist")
    (assert-true (search ";   ivars     : FB-BASE" out) "ivars metadata")
    (assert-true (search ";   constants : +PIXEL-TAG+=42" out) "open-coded constants metadata")
    (assert-true (search ";   inline    : (+ X Y)" out) "inline form metadata")
    ;; Inline instruction annotations
    (assert-true (search "fp|2=X" out) "inline FP local annotation")
    (assert-true (search "(byte 4 5) <8:5>" out) "inline LDB byte-spec annotation")
    (assert-true (search "-> @+0x04:E" out) "inline branch target annotation")
    (assert-true (search "ivar=FB-BASE" out) "inline ivar annotation")
    (assert-true (search "const=+PIXEL-TAG+" out) "inline open-coded constant annotation")
    (assert-true (search "reg=BAR-0" out) "inline internal register annotation")
    (assert-true (search "CALL LISP:+" out) "inline FDEF call target annotation")
    (assert-true (search "call(:value, 1 arg)" out) "inline finish-call annotation")
    ;; --no-annotate omits all inline annotations cleanly
    (assert-true (search "; --- Disassembly of USER:COMPUTE-PIXEL" no-ann) "--no-annotate keeps headers")
    (assert-true (null (search "fp|2=X" no-ann)) "--no-annotate omits FP local")
    (assert-true (null (search "(byte 4 5) <8:5>" no-ann)) "--no-annotate omits byte-spec")
    (assert-true (null (search "-> @+0x04:E" no-ann)) "--no-annotate omits branch target")
    (assert-true (null (search "ivar=FB-BASE" no-ann)) "--no-annotate omits ivar")
    (assert-true (null (search "const=+PIXEL-TAG+" no-ann)) "--no-annotate omits open-coded const")
    (assert-true (null (search "reg=BAR-0" no-ann)) "--no-annotate omits internal reg")))

(deftest test-ibin-summary-and-fn-filtering
  ;; 1. Direct ibin-fn-match-p unit tests (case-insensitive substring, * wildcard, repeatable list)
  (assert-true (ibin-fn-match-p nil "ANYTHING") "nil filter matches all")
  (assert-true (ibin-fn-match-p "pixel" "USER:COMPUTE-PIXEL") "case-insensitive substring")
  (assert-true (not (ibin-fn-match-p "missing" "USER:COMPUTE-PIXEL")) "substring miss")
  (assert-true (ibin-fn-match-p "*draw*rect*" "(:METHOD MY-BOARD :DRAW-RECT)") "multi-* wildcard")
  (assert-true (ibin-fn-match-p "user:*pixel" "USER:COMPUTE-PIXEL") "prefix+suffix wildcard")
  (assert-true (not (ibin-fn-match-p "foo*bar" "USER:COMPUTE-PIXEL")) "wildcard miss")
  (assert-true (ibin-fn-match-p '("nonexistent" "*draw*") "(:METHOD MY-BOARD :DRAW-RECT)")
               "repeatable pattern list match")
  (assert-true (not (ibin-fn-match-p '("alpha" "beta*") "USER:COMPUTE-PIXEL"))
               "repeatable pattern list miss")

  ;; 2. --summary counts and --fn filtering across --summary, --disasm-only, and --forms
  (let* ((octets (build-rich-synthetic-ibin))
         (sum-all (with-output-to-string (s)
                    (unbin-container octets s :pathname "synthetic.ibin" :mode :summary)))
         (sum-one (with-output-to-string (s)
                    (unbin-container octets s :pathname "synthetic.ibin" :mode :summary :fn-filter "*draw*")))
         (dis-one (with-output-to-string (s)
                    (unbin-container octets s :pathname "synthetic.ibin" :mode :disasm-only :fn-filter "compute")))
         (dis-both (with-output-to-string (s)
                     (unbin-container octets s :pathname "synthetic.ibin" :mode :disasm-only
                                               :fn-filter '("compute" "*draw*"))))
         (forms-one (with-output-to-string (s)
                      (unbin-container octets s :pathname "synthetic.ibin" :mode :forms :fn-filter "*draw*"))))
    ;; Accurate summary counts (2 functions, 6 + 2 = 8 instructions)
    (assert-true (search "Genera Ivory FASL v5" sum-all) "summary reports FASL v5")
    (assert-true (search "Compiled functions : 2" sum-all) "summary reports exact 2 functions")
    (assert-true (search "Total instructions : 8 (+ 2 suffix words)" sum-all)
                 "summary reports exact 8 instructions + 2 suffix words")
    (assert-true (search "USER:COMPUTE-PIXEL" sum-all) "summary lists top-level fn")
    (assert-true (search "(:METHOD MY-BOARD :DRAW-RECT)" sum-all) "summary lists nested method")
    ;; --fn filtering in --summary
    (assert-true (search "DRAW-RECT" sum-one) "summary --fn includes matched method")
    (assert-true (null (search "COMPUTE-PIXEL" sum-one)) "summary --fn excludes non-matching fn")
    ;; --fn filtering in --disasm-only (single + repeatable)
    (assert-true (search "COMPUTE-PIXEL" dis-one) "disasm-only --fn includes matched fn")
    (assert-true (null (search "DRAW-RECT" dis-one)) "disasm-only --fn excludes non-matching method")
    (assert-true (and (search "COMPUTE-PIXEL" dis-both) (search "DRAW-RECT" dis-both))
                 "disasm-only repeatable --fn includes both")
    ;; --fn filtering in --forms
    (assert-true (search "DRAW-RECT" forms-one) "forms --fn includes matched method")
    (assert-true (null (search "COMPUTE-PIXEL" forms-one)) "forms --fn excludes non-matching fn")))

(deftest test-vbin-native-instruction-and-vlm-unbin
  ;; Verify OpenGenera 43rd FASL opcode BIN-OP-NATIVE-INSTRUCTION (#xF03A / #o72)
  ;; round-trips with 0 byte diffs and decodes Alpha AXP + VLM instructions in unbin.
  (let* ((w0 (make-packed-word +cdr-jump+ (logior (ash #o177 10) 2) 2))
         (w1 (make-packed-word +cdr-next+
                               (logior (ash #o016 10) #x300) ; double-float-op (imm 0)
                               (logior (ash #o157 10) #x289))) ; coprocessor-write :wait-for-event
         (w2 (make-ivory-word +cdr-jump+ #o41 #xA4290008)) ; DTP-NATIVE-INSTRUCTION (ldq r1, 8(r9))
         (w3 (make-packed-word +cdr-jump+ (logior (ash #o115 10) #o1000) (ash #o056 10)))
         (w4 (make-ivory-word +cdr-nil+ #o25 0))
         (words (vector w0 w1 w2 w3 w4))
         (wattrs (make-hash-table :test #'eql))
         (sec (make-ir-section :name :fn-0 :vma 0 :words words :word-attrs wattrs
                               :meta (list :total-size 7 :suffix-size 1
                                           :total-size-ast '(:imm 7)
                                           :suffix-size-ast '(:imm 1)
                                           :name-storage-ast '(:list (:sym (:str "VLM-TEST"))))))
         (cmds (list '(:version (:imm 5))
                     '(:attrs (:list (:psym (:str "") (:str "PACKAGE")) (:psym (:str "") (:str "USER"))))
                     '(:fdefine (:sym (:str "VLM-TEST")) (:compiled-fn :fn-0))
                     '(:form (:list (:sym (:str "INSTALL-NATIVE")) (:native-insn #x40220403)))
                     '(:eof)))
         (octets nil))
    (setf (gethash 4 wattrs) (list :kind :fasl :type-from-tag nil :relative nil :extra-bits 0
                                   :expr '(:list (:sym (:str "VLM-TEST")))))
    (setf octets (emit-ibin-ast cmds (list sec)))
    ;; Auto-detected as :ibin-fasl, and :vbin-fasl format alias resolves cleanly
    (assert-equal :ibin-fasl (detect-format-from-octets octets) "detect .vbin as :ibin-fasl")
    (assert-true (not (null (find-format :vbin-fasl))) ":vbin-fasl format alias registered")
    ;; Lossless disasm -> asm 0-diff round-trip
    (let* ((dis-mod (disassemble-container octets :format :vbin-fasl :arch :ivory-vlm))
           (dis-src (disassemble-to-string dis-mod)))
      (multiple-value-bind (mod2 rebuilt) (assemble-string dis-src :format-override :vbin-fasl)
        (declare (ignore mod2))
        (assert-true (octets-equal-p octets rebuilt) "VBIN BIN-OP-NATIVE-INSTRUCTION 0-diff round-trip")))
    ;; unbin automatically enables VLM mode (both via .vbin suffix and via native-insn presence)
    (let ((raw-out (with-output-to-string (s)
                     (unbin-container octets s :pathname "vlm-test.vbin" :mode :raw)))
          (dis-out (with-output-to-string (s)
                     (unbin-container octets s :pathname "vlm-test.vbin" :mode :disasm-only))))
      (assert-true (search "BIN-OP-NATIVE-INSTRUCTION" raw-out) "unbin raw shows BIN-OP-NATIVE-INSTRUCTION")
      (assert-true (search "AXP: addq r1, r2, r3" raw-out) "unbin raw decodes Alpha AXP in BIN-OP-NATIVE-INSTRUCTION")
      (assert-true (search "double-float-op" dis-out) "unbin disasm-only decodes double-float-op")
      (assert-true (search "coproc=WAIT-FOR-EVENT" dis-out) "unbin disasm-only annotates VLM coproc reg")
      (assert-true (search ":dtp :native-instruction" dis-out) "unbin disasm-only formats DTP #o41 as :native-instruction")
      (assert-true (search "AXP: ldq r1, 8(r9)" dis-out) "unbin disasm-only decodes Alpha AXP in DTP #o41"))))
