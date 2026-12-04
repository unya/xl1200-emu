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
