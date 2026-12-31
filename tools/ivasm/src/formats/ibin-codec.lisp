;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: IVASM.FORMATS; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; formats/ibin-codec.lisp — Complete 42-opcode Genera Ivory .IBIN FASL wire codec & v5 dumper.
;;;;
;;;; Developed from scratch using genera-original/sys.sct/l-bin/{defs,load,dump,unbin}.lisp
;;;; as specification reference. Portable ANSI Common Lisp (SBCL, ECL, CLISP), zero dependencies.

(in-package "IVASM.FORMATS")

;;; =========================================================================
;;; BIN-OP Constants (genera-original/sys.sct/l-bin/defs.lisp — Base 8)
;;; =========================================================================

;; Immediate ops (high 4 bits <15:12>)
(define-constant +bin-op-number-immediate+             #o00)
(define-constant +bin-op-table-fetch-immediate+        #o01)
(define-constant +bin-op-string-immediate+             #o02)
(define-constant +bin-op-list-immediate+               #o03)
(define-constant +bin-op-list*-immediate+              #o04)
(define-constant +bin-op-array+                        #o05)
(define-constant +bin-op-defconst+                     #o06)
(define-constant +bin-op-defvar+                       #o07)
(define-constant +bin-op-make-instance-immediate+      #o10)
(define-constant +bin-op-embedded-constant-immediate+  #o11)
(define-constant +bin-op-initialize-list-immediate+    #o12)
(define-constant +bin-op-command-immediate+            #o17) ; #xF

;; Extended command ops (high 4 bits = #xF, low 12 bits = #o20..#o71)
(define-constant +bin-op-form+                               #xF010) ; #o20
(define-constant +bin-op-eof+                                #xF011) ; #o21
(define-constant +bin-op-file-attribute-list+                #xF012) ; #o22
(define-constant +bin-op-format-version+                     #xF013) ; #o23
(define-constant +bin-op-table-fetch+                        #xF014) ; #o24
(define-constant +bin-op-table-store+                        #xF015) ; #o25
(define-constant +bin-op-symbol+                             #xF016) ; #o26
(define-constant +bin-op-package-symbol+                     #xF017) ; #o27
(define-constant +bin-op-string+                             #xF018) ; #o30
(define-constant +bin-op-list+                               #xF019) ; #o31
(define-constant +bin-op-list*+                              #xF01A) ; #o32
(define-constant +bin-op-integer+                            #xF01B) ; #o33
(define-constant +bin-op-negative-integer+                   #xF01C) ; #o34
(define-constant +bin-op-ratio+                              #xF01D) ; #o35
(define-constant +bin-op-float+                              #xF01E) ; #o36
(define-constant +bin-op-negative-float+                     #xF01F) ; #o37
(define-constant +bin-op-value-cell-location+                #xF020) ; #o40
(define-constant +bin-op-fdefinition-location+               #xF021) ; #o41
(define-constant +bin-op-fdefine+                            #xF022) ; #o42
(define-constant +bin-op-setq+                               #xF023) ; #o43
(define-constant +bin-op-putprop+                            #xF024) ; #o44
(define-constant +bin-op-l-compiled-function+                #xF025) ; #o45 (3600 only)
(define-constant +bin-op-initialize-array+                   #xF026) ; #o46
(define-constant +bin-op-initialize-numeric-array+           #xF027) ; #o47
(define-constant +bin-op-table-fetch-medium+                 #xF028) ; #o50
(define-constant +bin-op-initialize-and-return-array+        #xF029) ; #o51
(define-constant +bin-op-initialize-and-return-numeric-array+ #xF02A) ; #o52
(define-constant +bin-op-small-character+                    #xF02B) ; #o53
(define-constant +bin-op-character+                          #xF02C) ; #o54
(define-constant +bin-op-extended-number+                    #xF02D) ; #o55
(define-constant +bin-op-convert-array-to-floating+          #xF02E) ; #o56
(define-constant +bin-op-table-fetch-large+                  #xF02F) ; #o57
(define-constant +bin-op-character-style+                    #xF030) ; #o60
(define-constant +bin-op-character-set+                      #xF031) ; #o61
(define-constant +bin-op-32-bit-fixnum+                      #xF032) ; #o62
(define-constant +bin-op-ieee-single-float+                  #xF033) ; #o63
(define-constant +bin-op-ieee-double-float+                  #xF034) ; #o64
(define-constant +bin-op-complex+                            #xF035) ; #o65
(define-constant +bin-op-i-compiled-function+                #xF036) ; #o66
(define-constant +bin-op-package+                            #xF037) ; #o67
(define-constant +bin-op-table-store-initializer+            #xF038) ; #o70
(define-constant +bin-op-initialize-list+                    #xF039) ; #o71
(define-constant +bin-op-native-instruction+                 #xF03A) ; #o72 (OpenGenera VLM)

(define-constant +ibin-format-version+ 5)

;; BIN-OP-EMBEDDED-CONSTANT-IMMEDIATE 3-bit DTP selector table
(define-constant +ibin-embedded-const-dtps+
  #(:list
    :lexical-closure
    :dynamic-closure
    :double-float
    :big-ratio
    :complex
    :compiled-function
    :locative))

;;; =========================================================================
;;; Semantic Value Representation (package-independent, printable)
;;; =========================================================================

(defstruct ibin-sym
  (pkg :current)  ; :current, :uninterned, "", string, list, or ibin-pkg
  (name ""))

(defstruct ibin-pkg
  (data nil))     ; string or (syntax . name)

(defstruct ibin-locative
  (kind :fdef)    ; :fdef or :vcell
  (target nil))

(defstruct ibin-array-val
  (dims nil)
  (options nil)
  (elements nil)
  (numeric-words nil)
  (floating-p nil))

(defstruct ibin-char-val
  (code 0)
  (bits 0)
  (charset nil)
  (style nil))

(defstruct ibin-compiled-fn
  (sec-name :fn-0)
  (table-index 0)
  (total-size 0)
  (suffix-size 0)
  (total-size-ast nil)
  (suffix-size-ast nil)
  (name-storage nil)
  (name-storage-ast nil)
  (words nil)       ; vector of 40-bit Ivory words
  (word-attrs nil)) ; hash-table (idx -> plist)

(defstruct ibin-parsed
  (version 0)
  (attributes nil)
  (commands nil)        ; list of wire AST nodes (including :version, :attrs, ..., :eof)
  (top-level-values nil) ; parallel list of decoded semantic values for each top-level command
  (trailing-bytes nil)  ; optional bytes after BIN-OP-EOF
  (table nil)           ; vector of resolved semantic values
  (functions nil))      ; ordered list of ibin-compiled-fn

;;; =========================================================================
;;; Portable Byte-Safe String & IEEE-754 Formatting Helpers
;;; =========================================================================

(defun ibin-printable-ascii-bytes-p (bytes)
  (loop for b across bytes
        always (<= 32 b 126)))

(defun ibin-bytes-to-sform (bytes)
  "Convert octet vector into pure printable ASCII CL string or (:bytes b0 b1 ...)."
  (if (ibin-printable-ascii-bytes-p bytes)
      (let ((s (make-string (length bytes))))
        (dotimes (i (length bytes) s)
          (setf (char s i) (code-char (aref bytes i)))))
      (cons :bytes (loop for b across bytes collect b))))

(defun ibin-sform-to-bytes (sform)
  "Convert CL string or (:bytes b0 b1 ...) into simple (unsigned-byte 8) vector."
  (cond
    ((stringp sform)
     (let ((v (make-octet-vector (length sform))))
       (dotimes (i (length sform) v)
         (setf (aref v i) (logand (char-code (char sform i)) #xFF)))))
    ((and (consp sform) (eq (car sform) :bytes))
     (let* ((lst (cdr sform))
            (v (make-octet-vector (length lst))))
       (loop for b in lst for i from 0
             do (setf (aref v i) (logand b #xFF)))
       v))
    (t (error "Invalid IBIN string payload: ~S" sform))))

(defun ibin-bytes-to-display-string (bytes)
  "Best-effort readable string for inspect/unbin display."
  (with-output-to-string (out)
    (loop for b across bytes
          do (if (<= 32 b 126)
                 (write-char (code-char b) out)
                 (format out "\\x~2,'0X" b)))))

(defun ibin-format-ieee-f32 (u32)
  "Pure ANSI CL formatter for IEEE-754 binary32 bit pattern."
  (let ((sign (ldb (byte 1 31) u32))
        (exp  (ldb (byte 8 23) u32))
        (frac (ldb (byte 23 0) u32)))
    (cond
      ((= exp #xFF)
       (if (= frac 0)
           (if (= sign 1) "-Inf" "+Inf")
           (format nil "NaN(#x~8,'0X)" u32)))
      ((and (= exp 0) (= frac 0))
       (if (= sign 1) "-0.0f0" "0.0f0"))
      (t
       (let* ((mant (if (= exp 0) frac (logior (ash 1 23) frac)))
              (e (if (= exp 0) -149 (- exp 150)))
              (val (* (if (= sign 1) -1.0d0 1.0d0)
                      (scale-float (float mant 1.0d0) e))))
         (format nil "~G" (coerce val 'single-float)))))))

(defun ibin-format-ieee-f64 (hi32 lo32)
  "Pure ANSI CL formatter for IEEE-754 binary64 bit pattern."
  (let ((sign (ldb (byte 1 31) hi32))
        (exp  (ldb (byte 11 20) hi32))
        (frac (logior (ash (ldb (byte 20 0) hi32) 32) lo32)))
    (cond
      ((= exp #x7FF)
       (if (= frac 0)
           (if (= sign 1) "-Inf" "+Inf")
           (format nil "NaN(#x~8,'0X~8,'0X)" hi32 lo32)))
      ((and (= exp 0) (= frac 0))
       (if (= sign 1) "-0.0d0" "0.0d0"))
      (t
       (let* ((mant (if (= exp 0) frac (logior (ash 1 52) frac)))
              (e (if (= exp 0) -1074 (- exp 1075)))
              (val (* (if (= sign 1) -1.0d0 1.0d0)
                      (scale-float (float mant 1.0d0) e))))
         (format nil "~G" val))))))

(defun ibin-val-nil-p (val)
  "True if semantic IBIN value represents Genera NIL."
  (or (null val)
      (and (ibin-sym-p val)
           (string= (ibin-sym-name val) "NIL")
           (not (equal (ibin-sym-pkg val) ""))
           (not (eq (ibin-sym-pkg val) :uninterned)))))

(defun ibin-sym-name-equal-p (val expected)
  "True if VAL is an IBIN-SYM or CL symbol whose name equals EXPECTED (case-insensitive)."
  (cond
    ((ibin-sym-p val) (string-equal (ibin-sym-name val) expected))
    ((symbolp val) (string-equal (symbol-name val) expected))
    (t nil)))

(defun ibin-format-display-string-literal (str)
  "Format display string STR as a readable quoted string without doubling \\xHH escapes."
  (with-output-to-string (out)
    (write-char #\" out)
    (let ((len (length str)))
      (dotimes (i len)
        (let ((ch (char str i)))
          (cond
            ((char= ch #\")
             (write-string "\\\"" out))
            ((and (char= ch #\\)
                  (<= (+ i 4) len)
                  (char= (char str (1+ i)) #\x)
                  (digit-char-p (char str (+ i 2)) 16)
                  (digit-char-p (char str (+ i 3)) 16))
             ;; Preserve existing \xHH Zetalisp non-ASCII escape cleanly without doubling backslash
             (write-char #\\ out))
            ((char= ch #\\)
             (write-string "\\\\" out))
            (t
             (write-char ch out))))))
    (write-char #\" out)))

(defun car-if-consp (x)
  (if (consp x) (car x) x))

(declaim (ftype (function (t) (values t t)) ibin-r-next))
(declaim (ftype (function (t t t) t) ibin-emit-wire-node))
(declaim (ftype (function (t t) t) ibin-dump-object ibin-dump-proper-list))

(defun ibin-format-sem-val (val &optional (depth 0))
  "Format a decoded semantic IBIN value concisely for human inspection/comments."
  (if (> depth 4)
      "..."
      (cond
        ((null val) "NIL")
        ((eq val t) "T")
        ((integerp val) (format nil "~D" val))
        ((stringp val) (format nil "~S" val))
        ((ibin-sym-p val)
         (let ((pkg (ibin-sym-pkg val))
               (name (ibin-sym-name val)))
           (cond
             ((eq pkg :current) name)
             ((eq pkg :uninterned) (format nil "#:~A" name))
             ((equal pkg "") (format nil ":~A" name))
             ((stringp pkg) (format nil "~A:~A" pkg name))
             ((ibin-pkg-p pkg)
              (let ((d (ibin-pkg-data pkg)))
                (if (consp d)
                    (format nil "~A:~A:~A" (car d) (cdr d) name)
                    (format nil "~A:~A" d name))))
             ((consp pkg)
              (let ((internal-p (some (lambda (x)
                                        (and (ibin-sym-p x)
                                             (string= (ibin-sym-name x) "INTERNAL")))
                                      pkg))
                    (names (loop for x in pkg
                                 unless (and (ibin-sym-p x)
                                             (string= (ibin-sym-name x) "INTERNAL"))
                                 collect (if (stringp x) x (ibin-format-sem-val x (1+ depth))))))
                (format nil "~{~A~^:~}~A~A" names (if internal-p "::" ":") name)))
             (t (format nil "~A:~A" (ibin-format-sem-val pkg (1+ depth)) name)))))
        ((ibin-pkg-p val)
         (format nil "#<PKG ~A>" (ibin-format-sem-val (ibin-pkg-data val) (1+ depth))))
        ((ibin-locative-p val)
         (format nil "#<~A ~A>"
                 (if (eq (ibin-locative-kind val) :fdef) "FDEF" "VCELL")
                 (ibin-format-sem-val (ibin-locative-target val) (1+ depth))))
        ((ibin-compiled-fn-p val)
         (format nil "#<I-FN ~A ~A>"
                 (ibin-compiled-fn-sec-name val)
                 (ibin-format-sem-val (car-if-consp (ibin-compiled-fn-name-storage val)) (1+ depth))))
        ((ibin-array-val-p val)
         (format nil "#<ARRAY ~A>" (ibin-format-sem-val (ibin-array-val-dims val) (1+ depth))))
        ((ibin-char-val-p val)
         (format nil "#<CHAR code=~D bits=~D>" (ibin-char-val-code val) (ibin-char-val-bits val)))
        ((and (consp val) (keywordp (car val)))
         (case (car val)
           (:f32 (ibin-format-ieee-f32 (second val)))
           (:f64 (ibin-format-ieee-f64 (second val) (third val)))
           (:ratio (format nil "~A/~A"
                           (ibin-format-sem-val (second val) (1+ depth))
                           (ibin-format-sem-val (third val) (1+ depth))))
           (:complex (format nil "#C(~A ~A)"
                             (ibin-format-sem-val (second val) (1+ depth))
                             (ibin-format-sem-val (third val) (1+ depth))))
           (:native-insn
            (let ((u (logand (second val) #xFFFFFFFF)))
              (format nil "#<NATIVE-INSN #x~8,'0X (~A)>" u (decode-alpha-axp-instruction u))))
           (:embedded-const
            (let ((off (second val))
                  (dtp-idx (third val)))
              (format nil "#<EMBEDDED-CONST ~A cca+~D (fn+~D)>"
                      (svref +ibin-embedded-const-dtps+ (logand dtp-idx 7))
                      off (- off 2))))
           (:form (format nil "#<EVAL ~A>" (ibin-format-sem-val (second val) (1+ depth))))
           (:make-instance
            (format nil "#<MAKE-INSTANCE ~A>" (ibin-format-sem-val (second val) (1+ depth))))
           (otherwise (format nil "~S" val))))
        ((consp val)
         (with-output-to-string (out)
           (write-char #\( out)
           (loop for cell = val then (cdr cell)
                 for count from 0
                 while (consp cell)
                 do (when (> count 0) (write-char #\Space out))
                    (when (>= count 8)
                      (write-string "..." out)
                      (return))
                    (write-string (ibin-format-sem-val (car cell) (1+ depth)) out)
                 finally (when (and cell (< count 8))
                           (write-string " . " out)
                           (write-string (ibin-format-sem-val cell (1+ depth)) out)))
           (write-char #\) out)))
        (t (format nil "~S" val)))))

;;; =========================================================================
;;; Lossless Stream Reader / Parser (All 42 BIN-OPs)
;;; =========================================================================

(defstruct ibin-stream-reader
  octets
  (pos 0 :type integer)
  (len 0 :type integer)
  (table (make-array 512 :adjustable t :fill-pointer 0))
  (version 0 :type integer)
  (attributes nil)
  (fn-counter 0 :type integer)
  (fn-stack nil)
  (functions nil))

(defun ibin-r-eof-p (r)
  (>= (ibin-stream-reader-pos r) (ibin-stream-reader-len r)))

(defun ibin-r-u16 (r)
  (when (> (+ (ibin-stream-reader-pos r) 2) (ibin-stream-reader-len r))
    (error "Unexpected EOF in .ibin stream at byte ~D (len ~D)"
           (ibin-stream-reader-pos r) (ibin-stream-reader-len r)))
  (let ((v (u16-le-ref (ibin-stream-reader-octets r) (ibin-stream-reader-pos r))))
    (incf (ibin-stream-reader-pos r) 2)
    v))

(defun ibin-r-u32-le (r)
  (let ((lo (ibin-r-u16 r))
        (hi (ibin-r-u16 r)))
    (logior lo (ash hi 16))))

(defun ibin-sign-extend-12 (n)
  (let ((u (logand n #xFFF)))
    (if (logbitp 11 u) (- u #x1000) u)))

(defun ibin-sign-extend-32 (n)
  (let ((u (logand n #xFFFFFFFF)))
    (if (logbitp 31 u) (- u #x100000000) u)))

(defun ibin-r-reserve-slot (r)
  "Reserve the next load-table slot BEFORE reading sub-values (exact Genera load.lisp semantics)."
  (let* ((tbl (ibin-stream-reader-table r))
         (idx (fill-pointer tbl)))
    (vector-push-extend (list :pending idx) tbl)
    idx))

(defun ibin-r-fill-slot (r idx val)
  (setf (aref (ibin-stream-reader-table r) idx) val)
  val)

(defun ibin-r-table-ref (r idx)
  (let ((tbl (ibin-stream-reader-table r)))
    (if (and (integerp idx) (>= idx 0) (< idx (fill-pointer tbl)))
        (aref tbl idx)
        (error "IBIN table index ~S out of bounds (table size ~D) at byte ~D"
               idx (fill-pointer tbl) (ibin-stream-reader-pos r)))))

(defun ibin-r-read-string-bytes (r nbytes)
  "Read NBYTES packed 2/u16 LE. Returns (values octet-vector odd-pad-byte)."
  (let ((buf (make-octet-vector nbytes))
        (i 0)
        (pad 0))
    (loop while (< i nbytes)
          do (let ((w (ibin-r-u16 r)))
               (setf (aref buf i) (ldb (byte 8 0) w))
               (incf i)
               (if (< i nbytes)
                   (progn
                     (setf (aref buf i) (ldb (byte 8 8) w))
                     (incf i))
                   (setf pad (ldb (byte 8 8) w)))))
    (values buf pad)))

(defun ibin-r-read-integer-chunks (r nchunks)
  "Read NCHUNKS unsigned 16-bit LE chunks. Returns (values magnitude chunk-list)."
  (let ((acc 0)
        (chunks nil))
    (dotimes (i nchunks)
      (let ((w (ibin-r-u16 r)))
        (push w chunks)
        (setf acc (logior acc (ash w (* i 16))))))
    (values acc (nreverse chunks))))

(defun ibin-r-make-dotted (items)
  "Build dotted list from (e0 e1 ... last), where LAST is the final CDR."
  (cond
    ((null items) nil)
    ((null (cdr items)) (car items))
    (t (cons (car items) (ibin-r-make-dotted (cdr items))))))

(defun ibin-r-read-new-list (r dotify-p n)
  "Implement LOAD-NEW-LIST: reserve N consecutive cons slots, read N CARs + optional CDR.
Returns (values ast-elements-list sem-list first-slot)."
  (let* ((first-slot (fill-pointer (ibin-stream-reader-table r)))
         (conses (when (> n 0) (make-list n))))
    ;; Reserve N consecutive slots for each cons cell of the spine
    (let ((cell conses))
      (dotimes (i n)
        (let ((slot (ibin-r-reserve-slot r)))
          (ibin-r-fill-slot r slot cell))
        (setf cell (cdr cell))))
    ;; Read N CAR values
    (let ((elem-asts nil)
          (cell conses)
          (prev nil))
      (dotimes (i n)
        (multiple-value-bind (ast val) (ibin-r-next r)
          (push ast elem-asts)
          (setf (car cell) val)
          (setf prev cell)
          (setf cell (cdr cell))))
      (when dotify-p
        (multiple-value-bind (tail-ast tail-val) (ibin-r-next r)
          (push tail-ast elem-asts)
          (if prev
              (setf (cdr prev) tail-val)
              (setf conses tail-val))))
      (values (nreverse elem-asts) conses first-slot))))

(defun ibin-r-read-compiled-function (r slot)
  "Decode BIN-OP-I-COMPILED-FUNCTION (#xF036) with slot already reserved."
  (let* ((fn-id (ibin-stream-reader-fn-counter r))
         (sec-name (intern (format nil "FN-~D" fn-id) :keyword)))
    (incf (ibin-stream-reader-fn-counter r))
    (multiple-value-bind (ts-ast total-size) (ibin-r-next r)
      (multiple-value-bind (ss-ast suffix-size) (ibin-r-next r)
        (multiple-value-bind (ns-ast name-storage) (ibin-r-next r)
          (unless (and (integerp total-size) (>= total-size 2))
            (error "Invalid BIN-OP-I-COMPILED-FUNCTION total-size ~S" total-size))
          (unless (and (integerp suffix-size) (>= suffix-size 0)
                       (<= suffix-size (- total-size 2)))
            (error "Invalid BIN-OP-I-COMPILED-FUNCTION suffix-size ~S (total=~D)"
                   suffix-size total-size))
          (let* ((nwords (- total-size 2))
                 (words (make-array nwords :initial-element 0))
                 (word-attrs (make-hash-table :test #'eql))
                 (fn-rec (make-ibin-compiled-fn
                          :sec-name sec-name
                          :table-index slot
                          :total-size total-size
                          :suffix-size suffix-size
                          :total-size-ast ts-ast
                          :suffix-size-ast ss-ast
                          :name-storage name-storage
                          :name-storage-ast ns-ast
                          :words words
                          :word-attrs word-attrs)))
            ;; Record in encounter order BEFORE recursing into nested functions
            (push fn-rec (ibin-stream-reader-functions r))
            (ibin-r-fill-slot r slot fn-rec)
            (push fn-rec (ibin-stream-reader-fn-stack r))
            (unwind-protect
                 (dotimes (i nwords)
                   (let* ((otag (ibin-r-u16 r))
                          (tag8 (ldb (byte 8 0) otag))
                          (cdr-code (ldb (byte 2 6) tag8))
                          (dtp (ldb (byte 6 0) tag8))
                          (tft (logbitp 8 otag))
                          (imm (logbitp 9 otag))
                          (rel (logbitp 10 otag))
                          (ebits (ldb (byte 5 11) otag)))
                     (if imm
                         (let ((data (ibin-r-u32-le r)))
                           (setf (aref words i) (make-ivory-word cdr-code dtp data))
                           (cond
                             (rel
                              (setf (gethash i word-attrs)
                                    (list :kind :relative
                                          :type-from-tag tft
                                          :extra-bits ebits
                                          :note (format nil "rel +~D" data))))
                             ((or (not tft) (/= ebits 0))
                              (setf (gethash i word-attrs)
                                    (list :kind :immediate
                                          :type-from-tag tft
                                          :extra-bits ebits)))))
                         (multiple-value-bind (expr-ast expr-val) (ibin-r-next r)
                           (setf (aref words i) (make-ivory-word cdr-code dtp 0))
                           (setf (gethash i word-attrs)
                                 (list :kind :fasl
                                       :type-from-tag tft
                                       :relative rel
                                       :extra-bits ebits
                                       :expr expr-ast
                                       :sem-val expr-val
                                       :note (ibin-format-sem-val expr-val)))))))
              (pop (ibin-stream-reader-fn-stack r)))
            (values (list :compiled-fn sec-name) fn-rec)))))))

(defun ibin-r-next (r)
  "Decode one command/value from the 16-bit LE .ibin stream.
Returns (values wire-ast semantic-value)."
  (let* ((cmd (ibin-r-u16 r))
         (hi (ldb (byte 4 12) cmd))
         (lo (ldb (byte 12 0) cmd)))
    (case hi
      ;; #o00 BIN-OP-NUMBER-IMMEDIATE (12-bit signed fixnum, no table entry)
      (0
       (let ((n (ibin-sign-extend-12 lo)))
         (values (list :imm n) n)))

      ;; #o01 BIN-OP-TABLE-FETCH-IMMEDIATE (0..4095, no table entry)
      (1
       (values (list :tref lo) (ibin-r-table-ref r lo)))

      ;; #o02 BIN-OP-STRING-IMMEDIATE (FOR-VALUE: 1 slot)
      (2
       (let ((slot (ibin-r-reserve-slot r)))
         (multiple-value-bind (bytes pad) (ibin-r-read-string-bytes r lo)
           (let ((sform (ibin-bytes-to-sform bytes))
                 (disp (ibin-bytes-to-display-string bytes)))
             (ibin-r-fill-slot r slot disp)
             (values (if (= pad 0)
                         (list :str sform)
                         (list :str sform :pad pad))
                     disp)))))

      ;; #o03 BIN-OP-LIST-IMMEDIATE (FOR-VALUE: 1 slot pre-reserved)
      (3
       (let ((slot (ibin-r-reserve-slot r))
             (asts nil)
             (vals nil))
         (dotimes (i lo)
           (multiple-value-bind (a v) (ibin-r-next r)
             (push a asts)
             (push v vals)))
         (let ((res (nreverse vals)))
           (ibin-r-fill-slot r slot res)
           (values (cons :list (nreverse asts)) res))))

      ;; #o04 BIN-OP-LIST*-IMMEDIATE (FOR-VALUE: 1 slot pre-reserved)
      (4
       (let ((slot (ibin-r-reserve-slot r))
             (asts nil)
             (vals nil))
         (dotimes (i lo)
           (multiple-value-bind (a v) (ibin-r-next r)
             (push a asts)
             (push v vals)))
         (let ((res (ibin-r-make-dotted (nreverse vals))))
           (ibin-r-fill-slot r slot res)
           (values (cons :list* (nreverse asts)) res))))

      ;; #o05 BIN-OP-ARRAY (FOR-VALUE: 1 slot pre-reserved; lo = opt-length keyword/value pairs)
      (5
       (let ((slot (ibin-r-reserve-slot r)))
         (multiple-value-bind (dims-ast dims-val) (ibin-r-next r)
           (let ((opt-asts nil)
                 (opt-vals nil))
             (dotimes (i (* lo 2))
               (multiple-value-bind (a v) (ibin-r-next r)
                 (push a opt-asts)
                 (push v opt-vals)))
             (let ((arr (make-ibin-array-val :dims dims-val :options (nreverse opt-vals))))
               (ibin-r-fill-slot r slot arr)
               (values (list* :array dims-ast (nreverse opt-asts)) arr))))))

      ;; #o06 BIN-OP-DEFCONST (FOR-EFFECT: lo args)
      (6
       (let ((asts nil)
             (vals nil))
         (dotimes (i lo)
           (multiple-value-bind (a v) (ibin-r-next r)
             (push a asts)
             (push v vals)))
         (values (cons :defconst (nreverse asts))
                 (cons :defconst (nreverse vals)))))

      ;; #o07 BIN-OP-DEFVAR (FOR-EFFECT: lo args)
      (7
       (let ((asts nil)
             (vals nil))
         (dotimes (i lo)
           (multiple-value-bind (a v) (ibin-r-next r)
             (push a asts)
             (push v vals)))
         (values (cons :defvar (nreverse asts))
                 (cons :defvar (nreverse vals)))))

      ;; #o10 BIN-OP-MAKE-INSTANCE-IMMEDIATE (no table entry: flavor + lo init-plist values)
      (8
       (multiple-value-bind (flav-ast flav-val) (ibin-r-next r)
         (let ((asts nil)
               (vals nil))
           (dotimes (i lo)
             (multiple-value-bind (a v) (ibin-r-next r)
               (push a asts)
               (push v vals)))
           (values (list* :make-instance flav-ast (nreverse asts))
                   (list* :make-instance flav-val (nreverse vals))))))

      ;; #o11 BIN-OP-EMBEDDED-CONSTANT-IMMEDIATE (Ivory-only, no table entry)
      (9
       (let ((cca-off (ldb (byte 9 3) lo))
             (dtp-idx (ldb (byte 3 0) lo)))
         (values (list :embedded-const cca-off dtp-idx)
                 (list :embedded-const cca-off dtp-idx))))

      ;; #o12 BIN-OP-INITIALIZE-LIST-IMMEDIATE (reserves N slots, reads N CARs + optional CDR)
      (10
       (let ((dotify-p (logbitp 11 lo))
             (n (ldb (byte 11 0) lo)))
         (multiple-value-bind (elem-asts sem-list) (ibin-r-read-new-list r dotify-p n)
           (values (list* :init-list dotify-p elem-asts) sem-list))))

      ;; #xF BIN-OP-COMMAND-IMMEDIATE
      (#xF
       (case lo
         ;; #o20 BIN-OP-FORM (no table entry)
         (#o20
          (multiple-value-bind (a v) (ibin-r-next r)
            (values (list :form a) (list :form v))))

         ;; #o21 BIN-OP-EOF (FOR-EFFECT)
         (#o21
          (values (list :eof) :eof))

         ;; #o22 BIN-OP-FILE-ATTRIBUTE-LIST (FOR-EFFECT)
         (#o22
          (multiple-value-bind (a v) (ibin-r-next r)
            (setf (ibin-stream-reader-attributes r) v)
            (values (list :attrs a) (list :attrs v))))

         ;; #o23 BIN-OP-FORMAT-VERSION (FOR-EFFECT)
         (#o23
          (multiple-value-bind (a v) (ibin-r-next r)
            (setf (ibin-stream-reader-version r) v)
            (values (list :version a) (list :version v))))

         ;; #o24 BIN-OP-TABLE-FETCH (no table entry)
         (#o24
          (multiple-value-bind (idx-ast idx-val) (ibin-r-next r)
            (values (list :tref-val idx-ast) (ibin-r-table-ref r idx-val))))

         ;; #o25 BIN-OP-TABLE-STORE (reserves 1 slot BEFORE reading value)
         (#o25
          (let ((slot (ibin-r-reserve-slot r)))
            (multiple-value-bind (a v) (ibin-r-next r)
              (ibin-r-fill-slot r slot v)
              (values (list :tstore a) v))))

         ;; #o26 BIN-OP-SYMBOL (FOR-VALUE: 1 slot pre-reserved)
         (#o26
          (let ((slot (ibin-r-reserve-slot r)))
            (multiple-value-bind (na nv) (ibin-r-next r)
              (let ((sym (make-ibin-sym :pkg :current :name nv)))
                (ibin-r-fill-slot r slot sym)
                (values (list :sym na) sym)))))

         ;; #o27 BIN-OP-PACKAGE-SYMBOL (FOR-VALUE: 1 slot pre-reserved)
         (#o27
          (let ((slot (ibin-r-reserve-slot r)))
            (multiple-value-bind (pa pv) (ibin-r-next r)
              (multiple-value-bind (na nv) (ibin-r-next r)
                (let* ((pkg (if (ibin-val-nil-p pv) :uninterned pv))
                       (sym (make-ibin-sym :pkg pkg :name nv)))
                  (ibin-r-fill-slot r slot sym)
                  (values (list :psym pa na) sym))))))

         ;; #o30 BIN-OP-STRING (FOR-VALUE: 1 slot pre-reserved)
         (#o30
          (let ((slot (ibin-r-reserve-slot r)))
            (multiple-value-bind (la lv) (ibin-r-next r)
              (multiple-value-bind (bytes pad) (ibin-r-read-string-bytes r lv)
                (let ((sform (ibin-bytes-to-sform bytes))
                      (disp (ibin-bytes-to-display-string bytes)))
                  (ibin-r-fill-slot r slot disp)
                  (values (if (= pad 0)
                              (list :str-long la sform)
                              (list :str-long la sform :pad pad))
                          disp))))))

         ;; #o31 BIN-OP-LIST (FOR-VALUE: 1 slot pre-reserved)
         (#o31
          (let ((slot (ibin-r-reserve-slot r)))
            (multiple-value-bind (la lv) (ibin-r-next r)
              (let ((asts nil)
                    (vals nil))
                (dotimes (i lv)
                  (multiple-value-bind (a v) (ibin-r-next r)
                    (push a asts)
                    (push v vals)))
                (let ((res (nreverse vals)))
                  (ibin-r-fill-slot r slot res)
                  (values (list* :list-long la (nreverse asts)) res))))))

         ;; #o32 BIN-OP-LIST* (FOR-VALUE: 1 slot pre-reserved)
         (#o32
          (let ((slot (ibin-r-reserve-slot r)))
            (multiple-value-bind (la lv) (ibin-r-next r)
              (let ((asts nil)
                    (vals nil))
                (dotimes (i lv)
                  (multiple-value-bind (a v) (ibin-r-next r)
                    (push a asts)
                    (push v vals)))
                (let ((res (ibin-r-make-dotted (nreverse vals))))
                  (ibin-r-fill-slot r slot res)
                  (values (list* :list*-long la (nreverse asts)) res))))))

         ;; #o33 BIN-OP-INTEGER (FOR-VALUE: 1 slot pre-reserved)
         (#o33
          (let ((slot (ibin-r-reserve-slot r)))
            (multiple-value-bind (la lv) (ibin-r-next r)
              (multiple-value-bind (mag chunks) (ibin-r-read-integer-chunks r lv)
                (ibin-r-fill-slot r slot mag)
                (values (list* :int la chunks) mag)))))

         ;; #o34 BIN-OP-NEGATIVE-INTEGER (FOR-VALUE: 1 slot pre-reserved)
         (#o34
          (let ((slot (ibin-r-reserve-slot r)))
            (multiple-value-bind (la lv) (ibin-r-next r)
              (multiple-value-bind (mag chunks) (ibin-r-read-integer-chunks r lv)
                (let ((neg (- mag)))
                  (ibin-r-fill-slot r slot neg)
                  (values (list* :neg-int la chunks) neg))))))

         ;; #o35 BIN-OP-RATIO (FOR-VALUE: 1 slot pre-reserved)
         (#o35
          (let ((slot (ibin-r-reserve-slot r)))
            (multiple-value-bind (na nv) (ibin-r-next r)
              (multiple-value-bind (da dv) (ibin-r-next r)
                (let ((res (list :ratio nv dv)))
                  (ibin-r-fill-slot r slot res)
                  (values (list :ratio na da) res))))))

         ;; #o36 BIN-OP-FLOAT (legacy FOR-VALUE: 1 slot pre-reserved)
         (#o36
          (let ((slot (ibin-r-reserve-slot r)))
            (multiple-value-bind (ma mv) (ibin-r-next r)
              (multiple-value-bind (ea ev) (ibin-r-next r)
                (let ((res (list :float mv ev)))
                  (ibin-r-fill-slot r slot res)
                  (values (list :float ma ea) res))))))

         ;; #o37 BIN-OP-NEGATIVE-FLOAT (legacy FOR-VALUE: 1 slot pre-reserved)
         (#o37
          (let ((slot (ibin-r-reserve-slot r)))
            (multiple-value-bind (ma mv) (ibin-r-next r)
              (multiple-value-bind (ea ev) (ibin-r-next r)
                (let ((res (list :neg-float mv ev)))
                  (ibin-r-fill-slot r slot res)
                  (values (list :neg-float ma ea) res))))))

         ;; #o40 BIN-OP-VALUE-CELL-LOCATION (FOR-VALUE: 1 slot pre-reserved)
         (#o40
          (let ((slot (ibin-r-reserve-slot r)))
            (multiple-value-bind (sa sv) (ibin-r-next r)
              (let ((loc (make-ibin-locative :kind :vcell :target sv)))
                (ibin-r-fill-slot r slot loc)
                (values (list :vcell sa) loc)))))

         ;; #o41 BIN-OP-FDEFINITION-LOCATION (FOR-VALUE: 1 slot pre-reserved)
         (#o41
          (let ((slot (ibin-r-reserve-slot r)))
            (multiple-value-bind (fa fv) (ibin-r-next r)
              (let ((loc (make-ibin-locative :kind :fdef :target fv)))
                (ibin-r-fill-slot r slot loc)
                (values (list :fdef fa) loc)))))

         ;; #o42 BIN-OP-FDEFINE (FOR-EFFECT)
         (#o42
          (multiple-value-bind (fa fv) (ibin-r-next r)
            (multiple-value-bind (da dv) (ibin-r-next r)
              (values (list :fdefine fa da) (list :fdefine fv dv)))))

         ;; #o43 BIN-OP-SETQ (no table entry)
         (#o43
          (multiple-value-bind (sa sv) (ibin-r-next r)
            (multiple-value-bind (va vv) (ibin-r-next r)
              (values (list :setq sa va) (list :setq sv vv)))))

         ;; #o44 BIN-OP-PUTPROP (no table entry: symbol, value, indicator)
         (#o44
          (multiple-value-bind (sa sv) (ibin-r-next r)
            (multiple-value-bind (va vv) (ibin-r-next r)
              (multiple-value-bind (ia iv) (ibin-r-next r)
                (values (list :putprop sa va ia) (list :putprop sv vv iv))))))

         ;; #o45 BIN-OP-L-COMPILED-FUNCTION (3600 only — reject cleanly)
         (#o45
          (error "Encountered BIN-OP-L-COMPILED-FUNCTION (#xF025) at byte ~D: 3600 .BIN files are not supported by Ivory .IBIN loader"
                 (- (ibin-stream-reader-pos r) 2)))

         ;; #o46 BIN-OP-INITIALIZE-ARRAY (FOR-EFFECT)
         (#o46
          (multiple-value-bind (aa av) (ibin-r-next r)
            (multiple-value-bind (la lv) (ibin-r-next r)
              (let ((asts nil)
                    (vals nil))
                (dotimes (i lv)
                  (multiple-value-bind (a v) (ibin-r-next r)
                    (push a asts)
                    (push v vals)))
                (when (ibin-array-val-p av)
                  (setf (ibin-array-val-elements av) (nreverse vals)))
                (values (list* :init-array aa la (nreverse asts)) av)))))

         ;; #o47 BIN-OP-INITIALIZE-NUMERIC-ARRAY (FOR-EFFECT)
         (#o47
          (multiple-value-bind (aa av) (ibin-r-next r)
            (multiple-value-bind (la lv) (ibin-r-next r)
              (let ((words (loop repeat lv collect (ibin-r-u16 r))))
                (when (ibin-array-val-p av)
                  (setf (ibin-array-val-numeric-words av) words))
                (values (list* :init-num-array aa la words) av)))))

         ;; #o50 BIN-OP-TABLE-FETCH-MEDIUM (1 raw u16, no table entry)
         (#o50
          (let ((idx (ibin-r-u16 r)))
            (values (list :tref-med idx) (ibin-r-table-ref r idx))))

         ;; #o51 BIN-OP-INITIALIZE-AND-RETURN-ARRAY (no table entry)
         (#o51
          (multiple-value-bind (aa av) (ibin-r-next r)
            (multiple-value-bind (la lv) (ibin-r-next r)
              (let ((asts nil)
                    (vals nil))
                (dotimes (i lv)
                  (multiple-value-bind (a v) (ibin-r-next r)
                    (push a asts)
                    (push v vals)))
                (when (ibin-array-val-p av)
                  (setf (ibin-array-val-elements av) (nreverse vals)))
                (values (list* :init-ret-array aa la (nreverse asts)) av)))))

         ;; #o52 BIN-OP-INITIALIZE-AND-RETURN-NUMERIC-ARRAY (no table entry)
         (#o52
          (multiple-value-bind (aa av) (ibin-r-next r)
            (multiple-value-bind (la lv) (ibin-r-next r)
              (let ((words (loop repeat lv collect (ibin-r-u16 r))))
                (when (ibin-array-val-p av)
                  (setf (ibin-array-val-numeric-words av) words))
                (values (list* :init-ret-num-array aa la words) av)))))

         ;; #o53 BIN-OP-SMALL-CHARACTER (FOR-VALUE: 1 slot pre-reserved)
         (#o53
          (let ((slot (ibin-r-reserve-slot r)))
            (multiple-value-bind (na nv) (ibin-r-next r)
              (let ((ch (make-ibin-char-val
                         :code (if (integerp nv) (ldb (byte 8 0) nv) 0)
                         :bits (if (integerp nv) (ldb (byte 4 8) nv) 0))))
                (ibin-r-fill-slot r slot ch)
                (values (list :schar na) ch)))))

         ;; #o54 BIN-OP-CHARACTER (FOR-VALUE: 1 slot pre-reserved)
         (#o54
          (let ((slot (ibin-r-reserve-slot r)))
            (multiple-value-bind (ba bv) (ibin-r-next r)
              (multiple-value-bind (csa csv) (ibin-r-next r)
                (multiple-value-bind (ia iv) (ibin-r-next r)
                  (multiple-value-bind (sta stv) (ibin-r-next r)
                    (let ((ch (make-ibin-char-val :code iv :bits bv :charset csv :style stv)))
                      (ibin-r-fill-slot r slot ch)
                      (values (list :char ba csa ia sta) ch))))))))

         ;; #o55 BIN-OP-EXTENDED-NUMBER (legacy FOR-VALUE: 1 slot pre-reserved)
         (#o55
          (let ((slot (ibin-r-reserve-slot r)))
            (multiple-value-bind (la lv) (ibin-r-next r)
              (multiple-value-bind (ha hv) (ibin-r-next r)
                (let ((asts nil)
                      (vals nil))
                  ;; On Ivory (load.lisp:756-767), LENGTH=2 reads FIRST and SECOND
                  (dotimes (i lv)
                    (multiple-value-bind (a v) (ibin-r-next r)
                      (push a asts)
                      (push v vals)))
                  (let ((res (list* :extnum lv hv (nreverse vals))))
                    (ibin-r-fill-slot r slot res)
                    (values (list* :extnum la ha (nreverse asts)) res)))))))

         ;; #o56 BIN-OP-CONVERT-ARRAY-TO-FLOATING (no table entry)
         (#o56
          (multiple-value-bind (aa av) (ibin-r-next r)
            (when (ibin-array-val-p av)
              (setf (ibin-array-val-floating-p av) t))
            (values (list :conv-float-array aa) av)))

         ;; #o57 BIN-OP-TABLE-FETCH-LARGE (2 raw u16 LE, no table entry)
         (#o57
          (let ((idx (ibin-r-u32-le r)))
            (values (list :tref-large idx) (ibin-r-table-ref r idx))))

         ;; #o60 BIN-OP-CHARACTER-STYLE (FOR-VALUE: 1 slot pre-reserved)
         (#o60
          (let ((slot (ibin-r-reserve-slot r)))
            (multiple-value-bind (fa fv) (ibin-r-next r)
              (multiple-value-bind (fca fcv) (ibin-r-next r)
                (multiple-value-bind (sa sv) (ibin-r-next r)
                  (multiple-value-bind (ea ev) (ibin-r-next r)
                    (let ((res (list :cstyle fv fcv sv ev)))
                      (ibin-r-fill-slot r slot res)
                      (values (list :cstyle fa fca sa ea) res))))))))

         ;; #o61 BIN-OP-CHARACTER-SET (FOR-VALUE: 1 slot pre-reserved)
         (#o61
          (let ((slot (ibin-r-reserve-slot r)))
            (multiple-value-bind (na nv) (ibin-r-next r)
              (let ((res (list :cset nv)))
                (ibin-r-fill-slot r slot res)
                (values (list :cset na) res)))))

         ;; #o62 BIN-OP-32-BIT-FIXNUM (2 raw u16 LE, signed 32-bit, no table entry)
         (#o62
          (let ((n (ibin-sign-extend-32 (ibin-r-u32-le r))))
            (values (list :fix32 n) n)))

         ;; #o63 BIN-OP-IEEE-SINGLE-FLOAT (2 raw u16: HIGH first, LOW second, no table entry)
         (#o63
          (let* ((hi16 (ibin-r-u16 r))
                 (lo16 (ibin-r-u16 r))
                 (u32 (logior (ash hi16 16) lo16)))
            (values (list :f32 u32) (list :f32 u32))))

         ;; #o64 BIN-OP-IEEE-DOUBLE-FLOAT (4 raw u16: hi32-hi, hi32-lo, lo32-hi, lo32-lo, no table)
         (#o64
          (let* ((h1 (ibin-r-u16 r))
                 (h0 (ibin-r-u16 r))
                 (l1 (ibin-r-u16 r))
                 (l0 (ibin-r-u16 r))
                 (hi32 (logior (ash h1 16) h0))
                 (lo32 (logior (ash l1 16) l0)))
            (values (list :f64 hi32 lo32) (list :f64 hi32 lo32))))

         ;; #o65 BIN-OP-COMPLEX (no table entry)
         (#o65
          (multiple-value-bind (ra rv) (ibin-r-next r)
            (multiple-value-bind (ia iv) (ibin-r-next r)
              (values (list :complex ra ia) (list :complex rv iv)))))

         ;; #o66 BIN-OP-I-COMPILED-FUNCTION (FOR-VALUE: 1 slot pre-reserved)
         (#o66
          (let ((slot (ibin-r-reserve-slot r)))
            (ibin-r-read-compiled-function r slot)))

         ;; #o67 BIN-OP-PACKAGE (FOR-VALUE: 1 slot pre-reserved)
         (#o67
          (let ((slot (ibin-r-reserve-slot r)))
            (multiple-value-bind (da dv) (ibin-r-next r)
              (let ((pkg (make-ibin-pkg :data dv)))
                (ibin-r-fill-slot r slot pkg)
                (values (list :pkg da) pkg)))))

         ;; #o70 BIN-OP-TABLE-STORE-INITIALIZER (reserves 1 slot BEFORE maker, then runs initializer)
         (#o70
          (let ((slot (ibin-r-reserve-slot r)))
            (multiple-value-bind (ma mv) (ibin-r-next r)
              (ibin-r-fill-slot r slot mv)
              (multiple-value-bind (ia iv) (ibin-r-next r)
                (declare (ignore iv))
                (values (list :tstore-init ma ia) mv)))))

         ;; #o71 BIN-OP-INITIALIZE-LIST (reads dotify & length FIRST, then reserves N slots)
         (#o71
          (multiple-value-bind (da dv) (ibin-r-next r)
            (multiple-value-bind (la lv) (ibin-r-next r)
              (let ((dotify-p (not (ibin-val-nil-p dv))))
                (multiple-value-bind (elem-asts sem-list) (ibin-r-read-new-list r dotify-p lv)
                  (values (list* :init-list-long da la elem-asts) sem-list))))))

         ;; #o72 BIN-OP-NATIVE-INSTRUCTION (OpenGenera VLM: 2 raw u16 LE -> 32-bit Alpha AXP insn, no table entry)
         (#o72
          (let ((u32 (ibin-r-u32-le r)))
            (values (list :native-insn u32) (list :native-insn u32))))

         (otherwise
          (error "Unknown extended BIN-OP #xF~3,'0X (#o~O) at byte ~D"
                 lo lo (- (ibin-stream-reader-pos r) 2)))))

      (otherwise
       (error "Unknown immediate BIN-OP high nibble #x~X (word #x~4,'0X) at byte ~D"
              hi cmd (- (ibin-stream-reader-pos r) 2))))))

(defun parse-ibin-stream (octets)
  "Parse an entire Genera .IBIN binary FASL octet vector into an IBIN-PARSED struct."
  (let ((len (length octets)))
    (when (< len 4)
      (error ".ibin file too short (~D bytes)" len))
    (let ((hdr (u16-le-ref octets 0)))
      (unless (= hdr +bin-op-format-version+)
        (error "Invalid .ibin header #x~4,'0X (expected #xF013 BIN-OP-FORMAT-VERSION)" hdr)))
    (let ((r (make-ibin-stream-reader :octets octets :pos 0 :len len))
          (commands nil)
          (top-vals nil))
      (loop
        (when (ibin-r-eof-p r)
          (error "Unexpected EOF in .ibin stream before BIN-OP-EOF (#xF011)"))
        (multiple-value-bind (ast val) (ibin-r-next r)
          (push ast commands)
          (push val top-vals)
          (when (eq val :eof)
            (return))))
      (let ((trailing (when (< (ibin-stream-reader-pos r) len)
                        (loop for i from (ibin-stream-reader-pos r) below len
                              collect (aref octets i)))))
        (make-ibin-parsed
         :version (ibin-stream-reader-version r)
         :attributes (ibin-stream-reader-attributes r)
         :commands (nreverse commands)
         :top-level-values (nreverse top-vals)
         :trailing-bytes trailing
         :table (ibin-stream-reader-table r)
         :functions (nreverse (ibin-stream-reader-functions r)))))))

;;; =========================================================================
;;; Lossless Wire Emitter (Preserved-Stream Mode — 0-Diff Round-Trip)
;;; =========================================================================

(defun ibin-write-string-bytes (bytes pad out)
  (let ((len (length bytes)))
    (loop for i from 0 below len by 2
          do (let ((b0 (aref bytes i))
                   (b1 (if (< (1+ i) len) (aref bytes (1+ i)) pad)))
               (push-u16-le (logior b0 (ash b1 8)) out)))))

(defun ibin-emit-int-ast-or-value (ast-or-int expected-val out)
  "Emit AST-OR-INT if it matches EXPECTED-VAL, else encode EXPECTED-VAL directly (auto-sizing after edits)."
  (cond
    ((and (consp ast-or-int) (eq (car ast-or-int) :imm)
          (= (second ast-or-int) expected-val))
     (push-u16-le (logand expected-val #xFFF) out))
    ((and (consp ast-or-int) (eq (car ast-or-int) :fix32)
          (= (second ast-or-int) expected-val))
     (push-u16-le +bin-op-32-bit-fixnum+ out)
     (push-u16-le (ldb (byte 16 0) expected-val) out)
     (push-u16-le (ldb (byte 16 16) expected-val) out))
    ((<= -2048 expected-val 2047)
     (push-u16-le (logand expected-val #xFFF) out))
    (t
     (push-u16-le +bin-op-32-bit-fixnum+ out)
     (push-u16-le (ldb (byte 16 0) expected-val) out)
     (push-u16-le (ldb (byte 16 16) expected-val) out))))

(defun ibin-emit-compiled-section-wire (sec sec-map out)
  "Emit BIN-OP-I-COMPILED-FUNCTION (#xF036) from an assembled IR-SECTION in wire-AST mode."
  (let* ((words (ir-section-words sec))
         (wattrs (ir-section-word-attrs sec))
         (meta (ir-section-meta sec))
         (nwords (length words))
         (total-size (+ nwords 2))
         (suffix-size (or (getf meta :suffix-size) 0))
         (ts-ast (getf meta :total-size-ast))
         (ss-ast (getf meta :suffix-size-ast))
         (ns-ast (getf meta :name-storage-ast)))
    (push-u16-le +bin-op-i-compiled-function+ out)
    (if ts-ast
        (ibin-emit-int-ast-or-value ts-ast total-size out)
        (ibin-emit-int-ast-or-value nil total-size out))
    (if ss-ast
        (ibin-emit-int-ast-or-value ss-ast suffix-size out)
        (ibin-emit-int-ast-or-value nil suffix-size out))
    (unless ns-ast
      (error "Section ~S missing :name-storage-ast in preserved-stream mode"
             (ir-section-name sec)))
    (ibin-emit-wire-node ns-ast sec-map out)
    (dotimes (i nwords)
      (let* ((w (aref words i))
             (tag8 (logior (ash (ivory-word-cdr w) 6) (ivory-word-dtp w)))
             (data (ivory-word-data w))
             (attr (when wattrs (gethash i wattrs))))
        (if (null attr)
            (progn
              (push-u16-le (logior #x0300 tag8) out)
              (push-u16-le (ldb (byte 16 0) data) out)
              (push-u16-le (ldb (byte 16 16) data) out))
            (let* ((kind (getf attr :kind))
                   (tft (getf attr :type-from-tag t))
                   (rel (or (eq kind :relative) (getf attr :relative nil)))
                   (imm (not (eq kind :fasl)))
                   (ebits (or (getf attr :extra-bits) 0))
                   (otag (logior tag8
                                 (if tft #x0100 0)
                                 (if imm #x0200 0)
                                 (if rel #x0400 0)
                                 (ash (logand ebits #x1F) 11))))
              (push-u16-le otag out)
              (if imm
                  (progn
                    (push-u16-le (ldb (byte 16 0) data) out)
                    (push-u16-le (ldb (byte 16 16) data) out))
                  (ibin-emit-wire-node (getf attr :expr) sec-map out))))))))

(defun ibin-emit-wire-node (node sec-map out)
  "Serialize one lossless wire AST node into 16-bit LE words in OUT."
  (unless (consp node)
    (error "Expected wire AST node list, got ~S" node))
  (let ((op (car node))
        (args (cdr node)))
    (case op
      (:imm
       (push-u16-le (logand (first args) #xFFF) out))
      (:tref
       (push-u16-le (logior (ash +bin-op-table-fetch-immediate+ 12)
                            (logand (first args) #xFFF))
                    out))
      (:tref-med
       (push-u16-le +bin-op-table-fetch-medium+ out)
       (push-u16-le (logand (first args) #xFFFF) out))
      (:tref-large
       (let ((idx (first args)))
         (push-u16-le +bin-op-table-fetch-large+ out)
         (push-u16-le (ldb (byte 16 0) idx) out)
         (push-u16-le (ldb (byte 16 16) idx) out)))
      (:tref-val
       (push-u16-le +bin-op-table-fetch+ out)
       (ibin-emit-wire-node (first args) sec-map out))
      (:tstore
       (push-u16-le +bin-op-table-store+ out)
       (ibin-emit-wire-node (first args) sec-map out))
      (:tstore-init
       (push-u16-le +bin-op-table-store-initializer+ out)
       (ibin-emit-wire-node (first args) sec-map out)
       (ibin-emit-wire-node (second args) sec-map out))
      (:str
       (let* ((bytes (ibin-sform-to-bytes (first args)))
              (pad (if (and (>= (length args) 3) (eq (second args) :pad))
                       (third args) 0)))
         (push-u16-le (logior (ash +bin-op-string-immediate+ 12)
                              (logand (length bytes) #xFFF))
                      out)
         (ibin-write-string-bytes bytes pad out)))
      (:str-long
       (let* ((la (first args))
              (bytes (ibin-sform-to-bytes (second args)))
              (pad (if (and (>= (length args) 4) (eq (third args) :pad))
                       (fourth args) 0)))
         (push-u16-le +bin-op-string+ out)
         (ibin-emit-wire-node la sec-map out)
         (ibin-write-string-bytes bytes pad out)))
      (:list
       (push-u16-le (logior (ash +bin-op-list-immediate+ 12)
                            (logand (length args) #xFFF))
                    out)
       (dolist (el args) (ibin-emit-wire-node el sec-map out)))
      (:list-long
       (push-u16-le +bin-op-list+ out)
       (ibin-emit-wire-node (first args) sec-map out)
       (dolist (el (cdr args)) (ibin-emit-wire-node el sec-map out)))
      (:list*
       (push-u16-le (logior (ash +bin-op-list*-immediate+ 12)
                            (logand (length args) #xFFF))
                    out)
       (dolist (el args) (ibin-emit-wire-node el sec-map out)))
      (:list*-long
       (push-u16-le +bin-op-list*+ out)
       (ibin-emit-wire-node (first args) sec-map out)
       (dolist (el (cdr args)) (ibin-emit-wire-node el sec-map out)))
      (:init-list
       (let* ((dotify-p (first args))
              (elems (cdr args))
              (n (if dotify-p (1- (length elems)) (length elems))))
         (push-u16-le (logior (ash +bin-op-initialize-list-immediate+ 12)
                              (if dotify-p #x800 0)
                              (logand n #x7FF))
                      out)
         (dolist (el elems) (ibin-emit-wire-node el sec-map out))))
      (:init-list-long
       (push-u16-le +bin-op-initialize-list+ out)
       (ibin-emit-wire-node (first args) sec-map out)
       (ibin-emit-wire-node (second args) sec-map out)
       (dolist (el (cddr args)) (ibin-emit-wire-node el sec-map out)))
      (:array
       (let* ((dims (first args))
              (opts (cdr args))
              (opt-pairs (floor (length opts) 2)))
         (push-u16-le (logior (ash +bin-op-array+ 12) (logand opt-pairs #xFFF)) out)
         (ibin-emit-wire-node dims sec-map out)
         (dolist (o opts) (ibin-emit-wire-node o sec-map out))))
      (:defconst
       (push-u16-le (logior (ash +bin-op-defconst+ 12) (logand (length args) #xFFF)) out)
       (dolist (a args) (ibin-emit-wire-node a sec-map out)))
      (:defvar
       (push-u16-le (logior (ash +bin-op-defvar+ 12) (logand (length args) #xFFF)) out)
       (dolist (a args) (ibin-emit-wire-node a sec-map out)))
      (:make-instance
       (let ((flav (first args))
             (init-args (cdr args)))
         (push-u16-le (logior (ash +bin-op-make-instance-immediate+ 12)
                              (logand (length init-args) #xFFF))
                      out)
         (ibin-emit-wire-node flav sec-map out)
         (dolist (a init-args) (ibin-emit-wire-node a sec-map out))))
      (:embedded-const
       (let ((cca-off (first args))
             (dtp-idx (second args)))
         (push-u16-le (logior (ash +bin-op-embedded-constant-immediate+ 12)
                              (ash (logand cca-off #x1FF) 3)
                              (logand dtp-idx #x7))
                      out)))
      (:form
       (push-u16-le +bin-op-form+ out)
       (ibin-emit-wire-node (first args) sec-map out))
      (:eof
       (push-u16-le +bin-op-eof+ out))
      (:attrs
       (push-u16-le +bin-op-file-attribute-list+ out)
       (ibin-emit-wire-node (first args) sec-map out))
      (:version
       (push-u16-le +bin-op-format-version+ out)
       (ibin-emit-wire-node (first args) sec-map out))
      (:sym
       (push-u16-le +bin-op-symbol+ out)
       (ibin-emit-wire-node (first args) sec-map out))
      (:psym
       (push-u16-le +bin-op-package-symbol+ out)
       (ibin-emit-wire-node (first args) sec-map out)
       (ibin-emit-wire-node (second args) sec-map out))
      (:pkg
       (push-u16-le +bin-op-package+ out)
       (ibin-emit-wire-node (first args) sec-map out))
      (:int
       (push-u16-le +bin-op-integer+ out)
       (ibin-emit-wire-node (first args) sec-map out)
       (dolist (w (cdr args)) (push-u16-le (logand w #xFFFF) out)))
      (:neg-int
       (push-u16-le +bin-op-negative-integer+ out)
       (ibin-emit-wire-node (first args) sec-map out)
       (dolist (w (cdr args)) (push-u16-le (logand w #xFFFF) out)))
      (:ratio
       (push-u16-le +bin-op-ratio+ out)
       (ibin-emit-wire-node (first args) sec-map out)
       (ibin-emit-wire-node (second args) sec-map out))
      (:float
       (push-u16-le +bin-op-float+ out)
       (ibin-emit-wire-node (first args) sec-map out)
       (ibin-emit-wire-node (second args) sec-map out))
      (:neg-float
       (push-u16-le +bin-op-negative-float+ out)
       (ibin-emit-wire-node (first args) sec-map out)
       (ibin-emit-wire-node (second args) sec-map out))
      (:vcell
       (push-u16-le +bin-op-value-cell-location+ out)
       (ibin-emit-wire-node (first args) sec-map out))
      (:fdef
       (push-u16-le +bin-op-fdefinition-location+ out)
       (ibin-emit-wire-node (first args) sec-map out))
      (:fdefine
       (push-u16-le +bin-op-fdefine+ out)
       (ibin-emit-wire-node (first args) sec-map out)
       (ibin-emit-wire-node (second args) sec-map out))
      (:setq
       (push-u16-le +bin-op-setq+ out)
       (ibin-emit-wire-node (first args) sec-map out)
       (ibin-emit-wire-node (second args) sec-map out))
      (:putprop
       (push-u16-le +bin-op-putprop+ out)
       (ibin-emit-wire-node (first args) sec-map out)
       (ibin-emit-wire-node (second args) sec-map out)
       (ibin-emit-wire-node (third args) sec-map out))
      (:init-array
       (push-u16-le +bin-op-initialize-array+ out)
       (ibin-emit-wire-node (first args) sec-map out)
       (ibin-emit-wire-node (second args) sec-map out)
       (dolist (el (cddr args)) (ibin-emit-wire-node el sec-map out)))
      (:init-num-array
       (push-u16-le +bin-op-initialize-numeric-array+ out)
       (ibin-emit-wire-node (first args) sec-map out)
       (ibin-emit-wire-node (second args) sec-map out)
       (dolist (w (cddr args)) (push-u16-le (logand w #xFFFF) out)))
      (:init-ret-array
       (push-u16-le +bin-op-initialize-and-return-array+ out)
       (ibin-emit-wire-node (first args) sec-map out)
       (ibin-emit-wire-node (second args) sec-map out)
       (dolist (el (cddr args)) (ibin-emit-wire-node el sec-map out)))
      (:init-ret-num-array
       (push-u16-le +bin-op-initialize-and-return-numeric-array+ out)
       (ibin-emit-wire-node (first args) sec-map out)
       (ibin-emit-wire-node (second args) sec-map out)
       (dolist (w (cddr args)) (push-u16-le (logand w #xFFFF) out)))
      (:schar
       (push-u16-le +bin-op-small-character+ out)
       (ibin-emit-wire-node (first args) sec-map out))
      (:char
       (push-u16-le +bin-op-character+ out)
       (dolist (a args) (ibin-emit-wire-node a sec-map out)))
      (:extnum
       (push-u16-le +bin-op-extended-number+ out)
       (dolist (a args) (ibin-emit-wire-node a sec-map out)))
      (:conv-float-array
       (push-u16-le +bin-op-convert-array-to-floating+ out)
       (ibin-emit-wire-node (first args) sec-map out))
      (:cstyle
       (push-u16-le +bin-op-character-style+ out)
       (dolist (a args) (ibin-emit-wire-node a sec-map out)))
      (:cset
       (push-u16-le +bin-op-character-set+ out)
       (ibin-emit-wire-node (first args) sec-map out))
      (:fix32
       (let ((u (logand (first args) #xFFFFFFFF)))
         (push-u16-le +bin-op-32-bit-fixnum+ out)
         (push-u16-le (ldb (byte 16 0) u) out)
         (push-u16-le (ldb (byte 16 16) u) out)))
      (:native-insn
       (let ((u (logand (first args) #xFFFFFFFF)))
         (push-u16-le +bin-op-native-instruction+ out)
         (push-u16-le (ldb (byte 16 0) u) out)
         (push-u16-le (ldb (byte 16 16) u) out)))
      (:f32
       (let ((u (logand (first args) #xFFFFFFFF)))
         (push-u16-le +bin-op-ieee-single-float+ out)
         (push-u16-le (ldb (byte 16 16) u) out)
         (push-u16-le (ldb (byte 16 0) u) out)))
      (:f64
       (let ((hi (logand (first args) #xFFFFFFFF))
             (lo (logand (second args) #xFFFFFFFF)))
         (push-u16-le +bin-op-ieee-double-float+ out)
         (push-u16-le (ldb (byte 16 16) hi) out)
         (push-u16-le (ldb (byte 16 0) hi) out)
         (push-u16-le (ldb (byte 16 16) lo) out)
         (push-u16-le (ldb (byte 16 0) lo) out)))
      (:complex
       (push-u16-le +bin-op-complex+ out)
       (ibin-emit-wire-node (first args) sec-map out)
       (ibin-emit-wire-node (second args) sec-map out))
      (:compiled-fn
       (let* ((sname (first args))
              (sec (gethash sname sec-map)))
         (unless sec
           (error "Unknown :compiled-fn section reference ~S" sname))
         (ibin-emit-compiled-section-wire sec sec-map out)))
      (otherwise
       (error "Unknown IBIN wire AST op ~S in ~S" op node)))))

(defun emit-ibin-ast (commands sections &key trailing-bytes)
  "Serialize preserved wire-AST COMMANDS + assembled SECTIONS into an octet vector."
  (let ((sec-map (make-hash-table :test #'eq))
        (out (make-octet-vector 512 :adjustable t :fill-pointer 0)))
    (dolist (sec sections)
      (setf (gethash (ir-section-name sec) sec-map) sec))
    (dolist (cmd commands)
      (ibin-emit-wire-node cmd sec-map out))
    (dolist (b trailing-bytes)
      (vector-push-extend (logand b #xFF) out))
    out))

;;; =========================================================================
;;; High-Level Genera v5 FASL Dumper (Authoring Mode with Table Deduplication)
;;; =========================================================================

(defstruct ibin-dumper
  (out (make-octet-vector 512 :adjustable t :fill-pointer 0))
  (table (make-hash-table :test #'equal))
  (next-index 0 :type integer)
  (sec-map (make-hash-table :test #'eq))
  (in-attrs-p nil))

(defun ibin-dump-table-fetch (d idx)
  (let ((out (ibin-dumper-out d)))
    (cond
      ((< idx 4096)
       (push-u16-le (logior (ash +bin-op-table-fetch-immediate+ 12) idx) out))
      ((< idx 65536)
       (push-u16-le +bin-op-table-fetch-medium+ out)
       (push-u16-le idx out))
      (t
       (push-u16-le +bin-op-table-fetch-large+ out)
       (push-u16-le (ldb (byte 16 0) idx) out)
       (push-u16-le (ldb (byte 16 16) idx) out)))))

(defun ibin-dump-reserve (d &optional key)
  (let ((idx (ibin-dumper-next-index d)))
    (incf (ibin-dumper-next-index d))
    (when key
      (setf (gethash key (ibin-dumper-table d)) idx))
    idx))

(defun ibin-dump-integer (d n)
  (let ((out (ibin-dumper-out d)))
    (cond
      ((<= -2048 n 2047)
       (push-u16-le (logand n #xFFF) out))
      ((<= -2147483648 n 2147483647)
       (let ((u (logand n #xFFFFFFFF)))
         (push-u16-le +bin-op-32-bit-fixnum+ out)
         (push-u16-le (ldb (byte 16 0) u) out)
         (push-u16-le (ldb (byte 16 16) u) out)))
      (t
       (let* ((key (list :bignum n))
              (hit (gethash key (ibin-dumper-table d))))
         (if hit
             (ibin-dump-table-fetch d hit)
             (let* ((neg (< n 0))
                    (mag (abs n))
                    (nchunks (max 1 (ceiling (integer-length mag) 16))))
               (ibin-dump-reserve d key)
               (push-u16-le (if neg +bin-op-negative-integer+ +bin-op-integer+) out)
               (ibin-dump-integer d nchunks)
               (dotimes (i nchunks)
                 (push-u16-le (ldb (byte 16 (* i 16)) mag) out)))))))))

(defun ibin-dump-string-bytes (d bytes)
  (let* ((key (cons :str-key (coerce bytes 'list)))
         (hit (gethash key (ibin-dumper-table d))))
    (if hit
        (ibin-dump-table-fetch d hit)
        (let ((out (ibin-dumper-out d))
              (len (length bytes)))
          (ibin-dump-reserve d key)
          (if (< len 4096)
              (push-u16-le (logior (ash +bin-op-string-immediate+ 12) len) out)
              (progn
                (push-u16-le +bin-op-string+ out)
                (ibin-dump-integer d len)))
          (ibin-write-string-bytes bytes 0 out)))))

(defun ibin-dump-string (d str)
  (ibin-dump-string-bytes d (ibin-sform-to-bytes str)))

(defun ibin-dump-symbol (d pkg name &key internal-p)
  "Dump a Genera symbol. PKG may be :current, :uninterned, \"\" (keyword), or package string."
  (let* ((eff-pkg (if (and (eq pkg :current) (ibin-dumper-in-attrs-p d))
                      "LISP"
                      pkg))
         (key (list :sym-key eff-pkg name (not (null internal-p))))
         (hit (gethash key (ibin-dumper-table d))))
    (if hit
        (ibin-dump-table-fetch d hit)
        (let ((out (ibin-dumper-out d)))
          (ibin-dump-reserve d key)
          (cond
            ((eq eff-pkg :current)
             (push-u16-le +bin-op-symbol+ out)
             (ibin-dump-string d name))
            ((eq eff-pkg :uninterned)
             (push-u16-le +bin-op-package-symbol+ out)
             (ibin-dump-object d nil)
             (ibin-dump-string d name))
            ((and (stringp eff-pkg) internal-p)
             (push-u16-le +bin-op-package-symbol+ out)
             (ibin-dump-proper-list d (list eff-pkg '(:sym "SI" "INTERNAL")))
             (ibin-dump-string d name))
            (t
             (push-u16-le +bin-op-package-symbol+ out)
             (ibin-dump-object d eff-pkg)
             (ibin-dump-string d name)))))))

(defun ibin-dump-proper-list (d items)
  (let ((n (length items))
        (out (ibin-dumper-out d)))
    (if (= n 0)
        (ibin-dump-symbol d :current "NIL")
        (progn
          (if (< n 2048)
              (push-u16-le (logior (ash +bin-op-initialize-list-immediate+ 12) n) out)
              (progn
                (push-u16-le +bin-op-initialize-list+ out)
                (ibin-dump-object d nil)
                (ibin-dump-integer d n)))
          (dotimes (i n)
            (ibin-dump-reserve d nil))
          (dolist (el items)
            (ibin-dump-object d el))))))

(defun ibin-dump-dotted-list (d items tail)
  (let ((n (length items))
        (out (ibin-dumper-out d)))
    (if (< n 2048)
        (push-u16-le (logior (ash +bin-op-initialize-list-immediate+ 12) #x800 n) out)
        (progn
          (push-u16-le +bin-op-initialize-list+ out)
          (ibin-dump-symbol d :current "T")
          (ibin-dump-integer d n)))
    (dotimes (i n)
      (ibin-dump-reserve d nil))
    (dolist (el items)
      (ibin-dump-object d el))
    (ibin-dump-object d tail)))

(defun ibin-dump-compiled-section (d sec)
  "Dump an IR-SECTION as BIN-OP-I-COMPILED-FUNCTION (#xF036) in high-level authoring mode."
  (let* ((sname (ir-section-name sec))
         (key (list :fn-key sname))
         (hit (gethash key (ibin-dumper-table d))))
    (when hit
      (ibin-dump-table-fetch d hit)
      (return-from ibin-dump-compiled-section))
    (let* ((out (ibin-dumper-out d))
           (words (ir-section-words sec))
           (wattrs (ir-section-word-attrs sec))
           (meta (ir-section-meta sec))
           (nwords (length words))
           (fspec (or (getf meta :fdefine)
                      (getf meta :fspec)
                      (list :sym (string-upcase (symbol-name sname)))))
           (explicit-suffix (getf meta :suffix-size))
           (auto-suffix-p (null explicit-suffix))
           (suffix-size (if auto-suffix-p 1 explicit-suffix))
           (total-size (+ nwords (if auto-suffix-p 1 0) 2))
           (arglist (getf meta :arglist))
           (storage-cat (getf meta :storage-category))
           (area (getf meta :area))
           (name-storage
             (let ((tail nil))
               (when area
                 (push (list :list (list :sym "COMPILER" "AREA") area) tail))
               (when storage-cat
                 (push (list :list (list :sym "SI" "STORAGE-CATEGORY") storage-cat) tail))
               (cons :list (cons fspec tail)))))
      (ibin-dump-reserve d key)
      (push-u16-le +bin-op-i-compiled-function+ out)
      (ibin-dump-integer d total-size)
      (ibin-dump-integer d suffix-size)
      (ibin-dump-object d name-storage)
      (dotimes (i nwords)
        (let* ((w (aref words i))
               (tag8 (logior (ash (ivory-word-cdr w) 6) (ivory-word-dtp w)))
               (data (ivory-word-data w))
               (attr (when wattrs (gethash i wattrs))))
          (if (null attr)
              (progn
                (push-u16-le (logior #x0300 tag8) out)
                (push-u16-le (ldb (byte 16 0) data) out)
                (push-u16-le (ldb (byte 16 16) data) out))
              (let* ((kind (getf attr :kind))
                     (tft (getf attr :type-from-tag t))
                     (rel (or (eq kind :relative) (getf attr :relative nil)))
                     (imm (not (eq kind :fasl)))
                     (ebits (or (getf attr :extra-bits) 0))
                     (otag (logior tag8
                                   (if tft #x0100 0)
                                   (if imm #x0200 0)
                                   (if rel #x0400 0)
                                   (ash (logand ebits #x1F) 11))))
                (push-u16-le otag out)
                (if imm
                    (progn
                      (push-u16-le (ldb (byte 16 0) data) out)
                      (push-u16-le (ldb (byte 16 16) data) out))
                    (ibin-dump-object d (getf attr :expr)))))))
      ;; Automatically append a valid 1-word EXTRA-INFO suffix: (fspec (:arglist ...))
      ;; CDR-NIL (1), DTP-LIST (#o25), TYPE-FROM-TAG=0, IMMEDIATE=0
      (when auto-suffix-p
        (let ((extra-info
                (if arglist
                    (list :list fspec (list :list :arglist (cons :list arglist)))
                    (list :list fspec))))
          (push-u16-le (logior (ash +cdr-nil+ 6) #o25) out)
          (ibin-dump-object d extra-info))))))

(defun ibin-dump-object (d obj)
  "Dump a high-level authoring object into D using Genera v5 BIN-OPs and table sharing."
  (let ((out (ibin-dumper-out d)))
    (cond
      ((null obj)
       (ibin-dump-symbol d :current "NIL"))
      ((eq obj t)
       (ibin-dump-symbol d :current "T"))
      ((integerp obj)
       (ibin-dump-integer d obj))
      ((stringp obj)
       (ibin-dump-string d obj))
      ((keywordp obj)
       (ibin-dump-symbol d "" (symbol-name obj)))
      ((symbolp obj)
       (ibin-dump-symbol d :current (symbol-name obj)))
      ((and (consp obj) (keywordp (car obj)))
       (let ((tag (car obj))
             (args (cdr obj)))
         (case tag
           (:imm (ibin-dump-integer d (first args)))
           (:fix32
            (let ((u (logand (first args) #xFFFFFFFF)))
              (push-u16-le +bin-op-32-bit-fixnum+ out)
              (push-u16-le (ldb (byte 16 0) u) out)
              (push-u16-le (ldb (byte 16 16) u) out)))
           ((:native-insn :native-instruction)
            (let ((u (logand (first args) #xFFFFFFFF)))
              (push-u16-le +bin-op-native-instruction+ out)
              (push-u16-le (ldb (byte 16 0) u) out)
              (push-u16-le (ldb (byte 16 16) u) out)))
           (:f32
            (let ((u (logand (first args) #xFFFFFFFF)))
              (push-u16-le +bin-op-ieee-single-float+ out)
              (push-u16-le (ldb (byte 16 16) u) out)
              (push-u16-le (ldb (byte 16 0) u) out)))
           (:f64
            (let ((hi (logand (first args) #xFFFFFFFF))
                  (lo (logand (second args) #xFFFFFFFF)))
              (push-u16-le +bin-op-ieee-double-float+ out)
              (push-u16-le (ldb (byte 16 16) hi) out)
              (push-u16-le (ldb (byte 16 0) hi) out)
              (push-u16-le (ldb (byte 16 16) lo) out)
              (push-u16-le (ldb (byte 16 0) lo) out)))
           (:ratio
            (let* ((key (list :ratio-key (first args) (second args)))
                   (hit (gethash key (ibin-dumper-table d))))
              (if hit
                  (ibin-dump-table-fetch d hit)
                  (progn
                    (ibin-dump-reserve d key)
                    (push-u16-le +bin-op-ratio+ out)
                    (ibin-dump-object d (first args))
                    (ibin-dump-object d (second args))))))
           (:complex
            (push-u16-le +bin-op-complex+ out)
            (ibin-dump-object d (first args))
            (ibin-dump-object d (second args)))
           (:str
            (ibin-dump-string d (first args)))
           (:bytes
            (ibin-dump-string-bytes d (ibin-sform-to-bytes obj)))
           (:kw
            (ibin-dump-symbol d "" (string (first args))))
           (:sym
            (cond
              ((= (length args) 1)
               (ibin-dump-symbol d :current (string (first args))))
              ((= (length args) 2)
               (let ((pkg (first args))
                     (name (string (second args))))
                 (ibin-dump-symbol d (if (null pkg) :uninterned (string pkg)) name)))
              (t
               (let ((pkg (first args))
                     (name (string (second args)))
                     (int-p (getf (cddr args) :internal nil)))
                 (ibin-dump-symbol d (if (null pkg) :uninterned (string pkg))
                                   name :internal-p int-p)))))
           (:psym
            (let ((pkg (first args))
                  (name (string (second args))))
              (ibin-dump-symbol d (if (null pkg) :uninterned pkg) name)))
           (:pkg
            (let* ((key (list :pkg-key (first args)))
                   (hit (gethash key (ibin-dumper-table d))))
              (if hit
                  (ibin-dump-table-fetch d hit)
                  (progn
                    (ibin-dump-reserve d key)
                    (push-u16-le +bin-op-package+ out)
                    (ibin-dump-object d (first args))))))
           (:vcell
            (let* ((key (list :vcell-key (first args)))
                   (hit (gethash key (ibin-dumper-table d))))
              (if hit
                  (ibin-dump-table-fetch d hit)
                  (progn
                    (ibin-dump-reserve d key)
                    (push-u16-le +bin-op-value-cell-location+ out)
                    (ibin-dump-object d (first args))))))
           (:fdef
            (let* ((key (list :fdef-key (first args)))
                   (hit (gethash key (ibin-dumper-table d))))
              (if hit
                  (ibin-dump-table-fetch d hit)
                  (progn
                    (ibin-dump-reserve d key)
                    (push-u16-le +bin-op-fdefinition-location+ out)
                    (ibin-dump-object d (first args))))))
           (:schar
            (let* ((key (list :schar-key (first args)))
                   (hit (gethash key (ibin-dumper-table d))))
              (if hit
                  (ibin-dump-table-fetch d hit)
                  (progn
                    (ibin-dump-reserve d key)
                    (push-u16-le +bin-op-small-character+ out)
                    (ibin-dump-object d (first args))))))
           (:embedded-const
            (let ((cca-off (first args))
                  (dtp-idx (if (keywordp (second args))
                               (or (position (second args) +ibin-embedded-const-dtps+)
                                   (error "Unknown embedded-const DTP ~S" (second args)))
                               (second args))))
              (push-u16-le (logior (ash +bin-op-embedded-constant-immediate+ 12)
                                   (ash (logand cca-off #x1FF) 3)
                                   (logand dtp-idx #x7))
                           out)))
           (:list
            (ibin-dump-proper-list d args))
           (:cons
            (ibin-dump-dotted-list d (list (first args)) (second args)))
           (:list*
            (unless (>= (length args) 2)
              (error ":list* requires at least 2 elements: ~S" obj))
            (ibin-dump-dotted-list d (butlast args) (car (last args))))
           (:array
            (let* ((dims (first args))
                   (opts (cdr args))
                   (opt-pairs (floor (length opts) 2)))
              (ibin-dump-reserve d nil)
              (push-u16-le (logior (ash +bin-op-array+ 12) (logand opt-pairs #xFFF)) out)
              (ibin-dump-object d dims)
              (dolist (o opts) (ibin-dump-object d o))))
           (:init-ret-array
            (let ((arr (first args))
                  (elems (cdr args)))
              (push-u16-le +bin-op-initialize-and-return-array+ out)
              (ibin-dump-object d arr)
              (ibin-dump-integer d (length elems))
              (dolist (el elems) (ibin-dump-object d el))))
           (:init-ret-num-array
            (let ((arr (first args))
                  (words (cdr args)))
              (push-u16-le +bin-op-initialize-and-return-numeric-array+ out)
              (ibin-dump-object d arr)
              (ibin-dump-integer d (length words))
              (dolist (w words) (push-u16-le (logand w #xFFFF) out))))
           (:compiled-fn
            (let* ((sname (first args))
                   (sec (gethash sname (ibin-dumper-sec-map d))))
              (unless sec
                (error "Unknown :compiled-fn section ~S" sname))
              (ibin-dump-compiled-section d sec)))
           ((:form :eval)
            (push-u16-le +bin-op-form+ out)
            (ibin-dump-object d (first args)))
           (:fdefine
            (push-u16-le +bin-op-fdefine+ out)
            (ibin-dump-object d (first args))
            (ibin-dump-object d (second args)))
           (:defvar
            (push-u16-le (logior (ash +bin-op-defvar+ 12) (logand (length args) #xFFF)) out)
            (dolist (a args) (ibin-dump-object d a)))
           (:defconst
            (push-u16-le (logior (ash +bin-op-defconst+ 12) (logand (length args) #xFFF)) out)
            (dolist (a args) (ibin-dump-object d a)))
           (:setq
            (push-u16-le +bin-op-setq+ out)
            (ibin-dump-object d (first args))
            (ibin-dump-object d (second args)))
           (:putprop
            (push-u16-le +bin-op-putprop+ out)
            (ibin-dump-object d (first args))
            (ibin-dump-object d (second args))
            (ibin-dump-object d (third args)))
           (otherwise
            ;; Plain plist / list starting with a keyword (e.g., (:package :user ...))
            (ibin-dump-proper-list d obj)))))
      ((consp obj)
       (ibin-dump-proper-list d obj))
      (t
       (error "Cannot dump object ~S to .IBIN FASL stream" obj)))))
