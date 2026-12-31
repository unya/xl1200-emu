;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: IVASM.IVORY; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; arch/ivory/codec.lisp — Ivory Rev 4/4A encoder, decoder, halfword/CDR-JUMP packer & CLOS backend.

(in-package "IVASM.IVORY")

(defclass ivory-rev4-architecture (target-architecture) ())

(defmethod arch-name ((arch ivory-rev4-architecture)) :ivory-rev4)

(defmethod arch-word-spec ((arch ivory-rev4-architecture))
  '(:word-bits 40 :halfword-bits 18 :slots (:even :odd) :endian :little))

(define-constant +call-starters+
  '((#o50 . "call-compiled-even")
    (#o51 . "call-compiled-odd")
    (#o52 . "call-indirect")
    (#o53 . "call-generic")
    (#o54 . "call-compiled-even-prefetch")
    (#o55 . "call-compiled-odd-prefetch")
    (#o56 . "call-indirect-prefetch")
    (#o57 . "call-generic-prefetch")))

(defvar *call-starter-by-name*
  (let ((ht (make-hash-table :test #'equal)))
    (dolist (p +call-starters+ ht)
      (setf (gethash (string-upcase (cdr p)) ht) (car p)))))

(defun sym-upcase (s)
  (cond ((symbolp s) (string-upcase (symbol-name s)))
        ((stringp s) (string-upcase s))
        (t "")))

(defun sign-extend-10 (v)
  (let ((u (logand v #x3FF)))
    (if (logbitp 9 u) (- u #x400) u)))

(defun sign-extend-8 (v)
  (let ((u (logand v #xFF)))
    (if (logbitp 7 u) (- u #x100) u)))

(defun compute-branch-target (vma odd-p delta)
  (let* ((cur (+ (ash vma 1) (if odd-p 1 0)))
         (tgt (+ cur delta)))
    (values (logand (ash tgt -1) #xFFFFFFFF)
            (logbitp 0 tgt))))

(defun decode-branch-target (vma odd-p imm10 &optional (base-vma 0))
  "Decode 10-bit signed halfword PC-relative Ivory branch/loop target.
Returns (values target-vma target-odd-p delta target-hw-pc rel-word-offset)."
  (let* ((delta (sign-extend-10 imm10))
         (cur-hw (+ (ash vma 1) (if odd-p 1 0)))
         (tgt-hw (+ cur-hw delta))
         (tvma (logand (ash tgt-hw -1) #xFFFFFFFF))
         (todd (logbitp 0 tgt-hw))
         (rel-word (- tvma base-vma)))
    (values tvma todd delta tgt-hw rel-word)))

(defun decode-byte-spec (op imm10)
  "For Ivory LDB/DPB byte-field opcodes, return (values size pos). Otherwise NIL."
  (let* ((desc (lookup-opcode-by-code op))
         (fmt (opcode-entry-format desc)))
    (case fmt
      (:byte-ldb
       (values (1+ (ldb (byte 5 5) imm10))
               (logand (- 32 (ldb (byte 5 0) imm10)) 31)))
      (:byte-dpb
       (values (1+ (ldb (byte 5 5) imm10))
               (ldb (byte 5 0) imm10)))
      (otherwise nil))))

(defun decode-finish-call (op imm10)
  "Decode Ivory finish-call-* (#o134..#o137) immediate.
Returns (values disposition nargs raw-count apply-p tos-p) or NIL."
  (when (<= #o134 op #o137)
    (let* ((disp-code (ldb (byte 2 8) imm10))
           (disp (svref #(:effect :value :return :multiple) disp-code))
           (raw-cnt (ldb (byte 8 0) imm10))
           (tos-p (or (= op #o136) (= op #o137)))
           (apply-p (or (= op #o135) (= op #o137)))
           (nargs (if tos-p raw-cnt (max 0 (1- raw-cnt)))))
      (values disp nargs raw-cnt apply-p tos-p))))

(defun decode-entry-word (word)
  "If WORD is a packed Ivory entry instruction (#o176 or #o177 in even slot),
return a plist describing its fields; otherwise return NIL."
  (let ((w (logand word #xFFFFFFFFFF)))
    (when (ivory-word-packed-p w)
      (let* ((ev (ivory-word-even-hw w))
             (op (ldb (byte 8 10) ev)))
        (when (or (= op #o176) (= op #o177))
          (let* ((min-raw (ldb (byte 8 0) ev))
                 (mode-bits (ldb (byte 2 8) ev))
                 (max-raw (ldb (byte 8 18) w))
                 (inhibit-linked (logbitp 26 w))
                 (internal-fn-p (logbitp 27 w))
                 (sw-flags (ldb (byte 4 28) w))
                 (odd-top-bits (ldb (byte 4 32) w)))
            (list :rest-p (= op #o176)
                  :min-args-raw min-raw
                  :max-args-raw max-raw
                  :min-args (max 0 (- min-raw 2))
                  :max-args (max 0 (- max-raw 2))
                  :mode-bits mode-bits
                  :inhibit-linked inhibit-linked
                  :internal-fn-p internal-fn-p
                  :sw-flags sw-flags
                  :odd-top-bits odd-top-bits)))))))

;;; =========================================================================
;;; Disassembly Annotation Helpers
;;; =========================================================================

(defun prin1-fasl-expr (expr)
  (let ((*print-case* :downcase)
        (*print-pretty* nil)
        (*print-base* 10)
        (*print-radix* nil)
        (*print-circle* nil)
        (*print-length* nil)
        (*print-level* nil))
    (prin1-to-string expr)))

(defun disasm-table-lookup (tbl key)
  "Look up KEY in a hash-table or alist TBL (supports both (k . v) and (k v))."
  (cond
    ((null tbl) nil)
    ((hash-table-p tbl) (gethash key tbl))
    ((listp tbl)
     (let ((pair (assoc key tbl :test #'equal)))
       (when pair
         (if (and (consp (cdr pair)) (null (cddr pair)))
             (cadr pair)
             (cdr pair)))))
    (t nil)))

(defun join-non-empty (sep items)
  "Join non-empty strings from ITEMS with SEP, or return NIL if none."
  (let ((clean (remove-if-not (lambda (s) (and (stringp s) (> (length s) 0))) items)))
    (when clean
      (with-output-to-string (out)
        (loop for s in clean
              for first = t then nil
              do (unless first (write-string sep out))
                 (write-string s out))))))

(defun normalize-annotator-result (res)
  (cond
    ((null res) nil)
    ((stringp res) (if (> (length res) 0) (list res) nil))
    ((listp res)
     (loop for x in res
           when (and (stringp x) (> (length x) 0))
           collect x))
    (t (list (princ-to-string res)))))

(defun sanitize-comment-line (s)
  "Replace any embedded newlines/CRs in comment string S with spaces so `; ...` stays single-line."
  (if (and (stringp s) (or (find #\Newline s) (find #\Return s)))
      (substitute #\Space #\Return (substitute #\Space #\Newline s))
      s))

(defun combine-comment-parts (base extra)
  (let* ((b (sanitize-comment-line base))
         (e (sanitize-comment-line extra))
         (has-base (and (stringp b) (> (length b) 0)))
         (has-extra (and (stringp e) (> (length e) 0))))
    (cond
      ((and has-base has-extra)
       (if (string= b e)
           b
           (format nil "~A | ~A" b e)))
      (has-base b)
      (has-extra e)
      (t nil))))

(defun ivar-opcode-p (op)
  (or (<= #o110 op #o113)
      (<= #o320 op #o323)))

(defun lexvar-opcode-p (op)
  (or (<= #o020 op #o027)
      (<= #o240 op #o257)))

(defun format-branch-annotation (vma odd-p imm10 base-vma context)
  (multiple-value-bind (tvma todd delta tgt-hw rel-word)
      (decode-branch-target vma odd-p imm10 base-vma)
    (let* ((slot-ch (if todd "O" "E"))
           (lbls (and context (disasm-context-labels context)))
           (lbl (when lbls
                  (or (disasm-table-lookup lbls (cons tvma (if todd :odd :even)))
                      (unless todd (disasm-table-lookup lbls tvma))))))
      (if (= base-vma 0)
          (if (>= rel-word 0)
              (format nil "-> @+0x~2,'0X:~A (hw 0x~2,'0X, ~@Dhw)~@[ ~A~]"
                      rel-word slot-ch tgt-hw delta lbl)
              (format nil "-> @-0x~2,'0X:~A (PC #x~8,'0X:~A, ~@Dhw)~@[ ~A~]"
                      (- rel-word) slot-ch tvma slot-ch delta lbl))
          (format nil "-> PC #x~8,'0X:~A (@~A0x~2,'0X:~A, ~@Dhw)~@[ ~A~]"
                  tvma slot-ch (if (>= rel-word 0) "+" "-") (abs rel-word) slot-ch delta lbl)))))

(defun annotate-ivory-halfword (word vma odd-p hw18 index base-vma attr context annotator)
  (let* ((op (ldb (byte 8 10) hw18))
         (imm10 (ldb (byte 10 0) hw18))
         (desc (lookup-opcode-by-code op))
         (fmt (opcode-entry-format desc))
         (hw-pc (+ (* index 2) (if odd-p 1 0)))
         (notes nil))
    ;; 1. Built-in ISA decoding annotations
    (case fmt
      (:branch
       (push (format-branch-annotation vma odd-p imm10 base-vma context) notes))
      ((:byte-ldb :byte-dpb)
       (multiple-value-bind (sz pos) (decode-byte-spec op imm10)
         (when sz
           (push (format nil "(byte ~D ~D) <~D:~D>" sz pos (+ pos sz -1) pos) notes))))
      (:internal-reg
       (let ((rname (internal-reg-name imm10)))
         (when rname
           (push (format nil "reg=~A" (symbol-name rname)) notes))))
      (:coprocessor-reg
       (let ((cname (coprocessor-reg-name imm10)))
         (when cname
           (push (format nil "coproc=~A" (symbol-name cname)) notes))))
      (:addr-unsigned
       (when (and *ivory-vlm-mode* (= op #o016) (= (ldb (byte 2 8) imm10) 3))
         (let ((dfop (case (ldb (byte 8 0) imm10)
                       (0 "ADD") (1 "SUB") (2 "MUL") (3 "DIV"))))
           (when dfop
             (push (format nil "dfop=~A" dfop) notes)))))
      (:finish-call
       (multiple-value-bind (disp nargs raw-cnt apply-p tos-p)
           (decode-finish-call op imm10)
         (declare (ignore raw-cnt))
         (when disp
           (let ((dname (string-downcase (symbol-name disp))))
             (if tos-p
                 (push (format nil "call(:~A, tos~A)" dname (if apply-p ", apply" "")) notes)
                 (push (format nil "call(:~A, ~D ~A~A)"
                               dname nargs (if (= nargs 1) "arg" "args")
                               (if apply-p ", apply" ""))
                       notes))))))
      (:mem-read
       (let ((cname (memory-cycle-name (ldb (byte 4 6) imm10))))
         (when cname
           (push (format nil "mem=~A" (symbol-name cname)) notes)))))
    ;; 2. Context-driven symbol/variable/constant annotations
    (when context
      (when (ivar-opcode-p op)
        (let* ((ivars (disasm-context-ivars context))
               (mode (ldb (byte 2 8) imm10))
               (off (ldb (byte 8 0) imm10))
               (iv (when ivars
                     (or (disasm-table-lookup ivars hw-pc)
                         (when (= mode 3)
                           (disasm-table-lookup ivars (cons :ivar off)))))))
          (when iv
            (push (format nil "ivar=~A" iv) notes))))
      (when (lexvar-opcode-p op)
        (let* ((lexvars (disasm-context-lexvars context))
               (depth (logand op 7))
               (off (ldb (byte 8 0) imm10))
               (lv (when lexvars
                     (or (disasm-table-lookup lexvars hw-pc)
                         (disasm-table-lookup lexvars (cons depth off))))))
          (when lv
            (push (format nil "lexvar=~A" lv) notes))))
      (when (member fmt '(:addr-signed :addr-unsigned :addr-only) :test #'eq)
        (let ((mode (ldb (byte 2 8) imm10))
              (off (ldb (byte 8 0) imm10)))
          (case mode
            (0 ; FP
             (let* ((locals (disasm-context-locals context))
                    (vname (when locals
                             (or (disasm-table-lookup locals (cons :fp off))
                                 (disasm-table-lookup locals off)))))
               (when vname
                 (push (format nil "fp|~D=~A" off vname) notes))))
            (1 ; LP
             (let* ((locals (disasm-context-locals context))
                    (vname (when locals
                             (disasm-table-lookup locals (cons :lp off)))))
               (when vname
                 (push (format nil "lp|~D=~A" off vname) notes))))
            (3 ; IMM
             (when (and (not (eq fmt :addr-only))
                        (disasm-context-open-coded-constants context))
               (let* ((val (if (eq fmt :addr-signed) (sign-extend-8 off) off))
                      (cname (disasm-table-lookup (disasm-context-open-coded-constants context) val)))
                 (when cname
                   (push (format nil "const=~A" cname) notes)))))))))
    ;; 3. Custom annotator callback
    (when annotator
      (dolist (s (normalize-annotator-result
                  (funcall annotator word vma index
                           :slot (if odd-p :odd :even)
                           :halfword hw18
                           :attr attr
                           :context context)))
        (push s notes)))
    (join-non-empty "; " (nreverse notes))))

(defun annotate-ivory-word (word vma &key (index 0) (base-vma 0) attr context annotator)
  "Compute human-readable comment annotation for 40-bit Ivory WORD at VMA (or NIL)."
  (let* ((w (logand word #xFFFFFFFFFF))
         (eff-annotator (or annotator (and context (disasm-context-annotator context))))
         (entry (decode-entry-word w)))
    (cond
      (entry
       (let ((parts (list (format nil "entry min=~D max=~D~A~A~A"
                                  (getf entry :min-args)
                                  (getf entry :max-args)
                                  (if (getf entry :rest-p) " &rest" "")
                                  (if (getf entry :internal-fn-p) " [internal]" "")
                                  (if (getf entry :inhibit-linked) " [inhibit-linked]" "")))))
         (when (and context (disasm-context-arglist context))
           (let ((al (disasm-context-arglist context)))
             (push (format nil "arglist=~A" (if (stringp al) al (prin1-fasl-expr al))) parts)))
         (when eff-annotator
           (dolist (s (normalize-annotator-result
                       (funcall eff-annotator w vma index
                                :slot :entry
                                :halfword (ivory-word-even-hw w)
                                :attr attr
                                :context context)))
             (push s parts)))
         (join-non-empty "; " (nreverse parts))))
      ((ivory-word-packed-p w)
       (let ((ev-note (annotate-ivory-halfword w vma nil (ivory-word-even-hw w)
                                               index base-vma attr context eff-annotator))
             (od-note (annotate-ivory-halfword w vma t (ivory-word-odd-hw w)
                                               index base-vma attr context eff-annotator)))
         (cond
           ((and ev-note od-note) (format nil "E: ~A | O: ~A" ev-note od-note))
           (ev-note (format nil "E: ~A" ev-note))
           (od-note (format nil "O: ~A" od-note))
           (t nil))))
      (t
       (let ((parts nil)
             (attr-note (and (listp attr) (getf attr :note))))
         (when (and *ivory-vlm-mode* (= (ivory-word-dtp w) #o41))
           (push (format nil "AXP: ~A" (decode-alpha-axp-instruction (ivory-word-data w))) parts))
         (when (and context (disasm-context-constants context))
           (let* ((consts (disasm-context-constants context))
                  (cval (or (disasm-table-lookup consts index)
                            (when (/= index vma) (disasm-table-lookup consts vma)))))
             (when (and (stringp cval) (> (length cval) 0)
                        (not (and (stringp attr-note) (string= cval attr-note))))
               (push cval parts))))
         (when eff-annotator
           (dolist (s (normalize-annotator-result
                       (funcall eff-annotator w vma index
                                :slot :fullword
                                :halfword nil
                                :attr attr
                                :context context)))
             (push s parts)))
         (join-non-empty "; " (nreverse parts)))))))

;;; =========================================================================
;;; Canonical S-expression formatting (matches emu/src/ivory_disasm.c --lisp)
;;; =========================================================================

(defun format-addr-operand (imm10 signed-p)
  (let ((mode (ldb (byte 2 8) imm10))
        (off (ldb (byte 8 0) imm10)))
    (case mode
      (0 (format nil "(fp ~D)" off))
      (1 (format nil "(lp ~D)" off))
      (2 (if (= off 0)
             "(sp-pop)"
             (format nil "(sp ~D)" (- off 255))))
      (3 (if signed-p
             (format nil "(imm ~D)" (sign-extend-8 off))
             (format nil "(imm ~D)" off))))))

(defun format-halfword-canonical (vma odd-p hw18)
  (let* ((op (ldb (byte 8 10) hw18))
         (imm10 (ldb (byte 10 0) hw18))
         (desc (lookup-opcode-by-code op))
         (mnem (opcode-entry-name desc))
         (fmt (opcode-entry-format desc)))
    (case fmt
      (:addr-signed
       (format nil "(~A ~A)" mnem (format-addr-operand imm10 t)))
      ((:addr-unsigned :addr-only)
       (format nil "(~A ~A)" mnem (format-addr-operand imm10 nil)))
      (:branch
       (multiple-value-bind (tvma todd)
           (compute-branch-target vma odd-p (sign-extend-10 imm10))
         (format nil "(~A (target :vma #x~8,'0X :slot ~A))"
                 mnem tvma (if todd ":odd" ":even"))))
      (:byte-ldb
       (let ((size (1+ (ldb (byte 5 5) imm10)))
             (pos (logand (- 32 (ldb (byte 5 0) imm10)) 31)))
         (format nil "(~A (byte ~D ~D))" mnem size pos)))
      (:byte-dpb
       (let ((size (1+ (ldb (byte 5 5) imm10)))
             (pos (ldb (byte 5 0) imm10)))
         (format nil "(~A (byte ~D ~D))" mnem size pos)))
      (:entry
       (let ((min-args (ldb (byte 8 0) imm10))
             (flags (ldb (byte 2 8) imm10)))
         (if (= flags 0)
             (format nil "(~A ~D)" mnem min-args)
             (format nil "(~A ~D :flags ~D)" mnem min-args flags))))
      (:no-operand
       (if (= imm10 0)
           (format nil "(~A)" mnem)
           (format nil "(~A (imm #x~3,'0X))" mnem imm10)))
      (otherwise
       (format nil "(~A (imm #x~3,'0X))" mnem imm10)))))

(defun format-word-canonical (vma word &key comment (indent "  ")
                                       (annotate nil annotate-p)
                                       context annotator
                                       (index 0) (base-vma 0))
  (let* ((w (logand word #xFFFFFFFFFF))
         (cdr (ivory-word-cdr w))
         (dtp (ivory-word-dtp w))
         (ptr (ivory-word-data w))
         (cdr-kw (string-downcase (symbol-name (cdr-keyword cdr))))
         (eff-indent (or indent "  "))
         (annotate-active (if annotate-p
                              annotate
                              (or annotator (and context (disasm-context-annotate-p context)))))
         (auto-note (when annotate-active
                      (annotate-ivory-word w vma
                                           :index index
                                           :base-vma base-vma
                                           :context context
                                           :annotator annotator)))
         (final-comment (combine-comment-parts comment auto-note))
         (form
           (cond
             ((ivory-word-packed-p w)
              (let ((ev (format-halfword-canonical vma nil (ivory-word-even-hw w)))
                    (od (format-halfword-canonical vma t (ivory-word-odd-hw w))))
                (format nil "(:word :cdr :~A :even ~A :odd ~A)" cdr-kw ev od)))
             ((ivory-word-call-starter-p w)
              (let ((mnem (cdr (assoc dtp +call-starters+))))
                (if (= cdr +cdr-jump+)
                    (format nil "(~A #x~8,'0X)" mnem ptr)
                    (format nil "(~A #x~8,'0X :cdr :~A)" mnem ptr cdr-kw))))
             (t
              (let ((dtp-kw (string-downcase
                              (symbol-name (if (and *ivory-vlm-mode* (= dtp #o41))
                                               :native-instruction
                                               (dtp-keyword dtp))))))
                (format nil "(word :cdr :~A :dtp :~A :data #x~8,'0X)"
                        cdr-kw dtp-kw ptr))))))
    (if (and final-comment (> (length final-comment) 0))
        (format nil "~A~64A ; #x~8,'0X [~D:~2,'0O:~8,'0X] ~A"
                eff-indent form vma cdr dtp ptr final-comment)
        (format nil "~A~64A ; #x~8,'0X [~D:~2,'0O:~8,'0X]"
                eff-indent form vma cdr dtp ptr))))

(defun format-word-with-attr (vma word attr &key (indent "  ")
                                            (annotate nil annotate-p)
                                            context annotator
                                            (index 0) (base-vma 0))
  (if (null attr)
      (if annotate-p
          (format-word-canonical vma word :indent indent :annotate annotate
                                          :context context :annotator annotator
                                          :index index :base-vma base-vma)
          (format-word-canonical vma word :indent indent
                                          :context context :annotator annotator
                                          :index index :base-vma base-vma))
      (let* ((w (logand word #xFFFFFFFFFF))
             (cdr (ivory-word-cdr w))
             (dtp (ivory-word-dtp w))
             (ptr (ivory-word-data w))
             (cdr-kw (string-downcase (symbol-name (cdr-keyword cdr))))
             (dtp-kw (string-downcase
                       (symbol-name (if (and *ivory-vlm-mode* (= dtp #o41))
                                        :native-instruction
                                        (dtp-keyword dtp)))))
             (eff-indent (or indent "  "))
             (kind (getf attr :kind))
             (tft (getf attr :type-from-tag t))
             (rel (getf attr :relative nil))
             (ebits (or (getf attr :extra-bits) 0))
             (expr (getf attr :expr))
             (note (getf attr :note))
             (annotate-active (if annotate-p
                                  annotate
                                  (or annotator (and context (disasm-context-annotate-p context)))))
             (auto-note (when annotate-active
                          (annotate-ivory-word w vma
                                               :index index
                                               :base-vma base-vma
                                               :attr attr
                                               :context context
                                               :annotator annotator)))
             (final-note (combine-comment-parts note auto-note))
             (form
               (case kind
                 (:relative
                  (if (and (ivory-word-call-starter-p w) tft (= ebits 0))
                      (let ((mnem (cdr (assoc dtp +call-starters+))))
                        (if (= cdr +cdr-jump+)
                            (format nil "(~A (:rel #x~8,'0X))" mnem ptr)
                            (format nil "(~A (:rel #x~8,'0X) :cdr :~A)" mnem ptr cdr-kw)))
                      (format nil "(word :cdr :~A :dtp :~A :rel #x~8,'0X~A~A)"
                              cdr-kw dtp-kw ptr
                              (if tft "" " :type-from-tag nil")
                              (if (= ebits 0) "" (format nil " :extra-bits #x~X" ebits)))))
                 (:fasl
                  (let ((expr-str (prin1-fasl-expr expr)))
                    (if (and (ivory-word-call-starter-p w) tft (not rel) (= ebits 0))
                        (let ((mnem (cdr (assoc dtp +call-starters+))))
                          (if (= cdr +cdr-jump+)
                              (format nil "(~A (:fasl ~A))" mnem expr-str)
                              (format nil "(~A (:fasl ~A) :cdr :~A)" mnem expr-str cdr-kw)))
                        (format nil "(fasl-word :cdr :~A :dtp :~A :type-from-tag ~A~A~A :expr ~A)"
                                cdr-kw dtp-kw (if tft "t" "nil")
                                (if rel " :relative t" "")
                                (if (= ebits 0) "" (format nil " :extra-bits #x~X" ebits))
                                expr-str))))
                 (:immediate
                  (format nil "(word :cdr :~A :dtp :~A :data #x~8,'0X :type-from-tag ~A~A)"
                          cdr-kw dtp-kw ptr (if tft "t" "nil")
                          (if (= ebits 0) "" (format nil " :extra-bits #x~X" ebits))))
                 (otherwise
                  (format nil "(word :cdr :~A :dtp :~A :data #x~8,'0X)" cdr-kw dtp-kw ptr)))))
        (if (and final-note (> (length final-note) 0))
            (format nil "~A~64A ; #x~8,'0X [~D:~2,'0O:~8,'0X] ~A"
                    eff-indent form vma cdr dtp ptr final-note)
            (format nil "~A~64A ; #x~8,'0X [~D:~2,'0O:~8,'0X]"
                    eff-indent form vma cdr dtp ptr)))))

(defmethod arch-format-word ((arch ivory-rev4-architecture) word vma &key comment)
  (format-word-canonical vma word :comment comment))

(defmethod arch-decode-region ((arch ivory-rev4-architecture) words base-vma
                               &key meta word-attrs context annotator
                               (annotate nil annotate-p)
                               (indent nil indent-p))
  (let* ((n (length words))
         (eff-ctx (or context (and (listp meta) (getf meta :context))))
         (eff-ann (or annotator (and (listp meta) (getf meta :annotator))))
         (n-instr (or (and (listp meta) (getf meta :n-instructions))
                      (and eff-ctx (disasm-context-n-instructions eff-ctx))))
         (eff-indent (cond
                       (indent-p (or indent ""))
                       ((and (listp meta) (member :indent meta))
                        (or (getf meta :indent) ""))
                       (eff-ctx (or (disasm-context-indent eff-ctx) "  "))
                       (t "  ")))
         (eff-annotate (cond
                         (annotate-p annotate)
                         ((and (listp meta) (member :annotate meta))
                          (getf meta :annotate))
                         (eff-ann t)
                         (eff-ctx (disasm-context-annotate-p eff-ctx))
                         (t nil)))
         (out nil))
    (dotimes (i n (nreverse out))
      (when (and (integerp n-instr) (= i n-instr))
        (push (concatenate 'string eff-indent "; --- SUFFIX (extra-info / embedded constants) ---") out))
      (let* ((w (aref words i))
             (attr (when word-attrs (gethash i word-attrs)))
             (skip-packed (and (integerp n-instr) (>= i n-instr) (ivory-word-packed-p w)))
             (word-annotate (and eff-annotate (not skip-packed))))
        (push (format-word-with-attr (+ base-vma i) w attr
                                     :indent eff-indent
                                     :annotate word-annotate
                                     :context (when word-annotate eff-ctx)
                                     :annotator (when word-annotate eff-ann)
                                     :index i
                                     :base-vma base-vma)
              out)))))

;;; =========================================================================
;;; Halfword & Fullword Encoder + Multi-Pass Packer
;;; =========================================================================

(defun encode-addr-operand (opnd signed-p)
  (unless (and (consp opnd) (symbolp (car opnd)))
    (error "Expected address operand (fp|lp|sp|sp-pop|imm ...), got ~S" opnd))
  (let ((kind (sym-upcase (car opnd)))
        (arg (second opnd)))
    (cond
      ((string= kind "FP")
       (unless (and (integerp arg) (<= 0 arg 255))
         (error "FP offset out of range 0..255: ~S" opnd))
       (logior (ash 0 8) arg))
      ((string= kind "LP")
       (unless (and (integerp arg) (<= 0 arg 255))
         (error "LP offset out of range 0..255: ~S" opnd))
       (logior (ash 1 8) arg))
      ((string= kind "SP-POP")
       (logior (ash 2 8) 0))
      ((string= kind "SP")
       (unless (and (integerp arg) (<= -254 arg 0))
         (error "SP relative offset out of range -254..0: ~S" opnd))
       (logior (ash 2 8) (+ arg 255)))
      ((string= kind "IMM")
       (unless (integerp arg)
         (error "Immediate operand must be integer: ~S" opnd))
       (if signed-p
           (progn
             (unless (<= -128 arg 255)
               (error "Immediate out of range -128..255: ~S" opnd))
             (logior (ash 3 8) (logand arg #xFF)))
           (progn
             (unless (<= 0 arg 255)
               (error "Unsigned immediate out of range 0..255: ~S" opnd))
             (logior (ash 3 8) (logand arg #xFF)))))
      (t (error "Unknown addressing mode ~S" opnd)))))

(defun parse-disp-keyword (kw)
  (cond
    ((integerp kw) (logand kw 3))
    ((symbolp kw)
     (let ((s (sym-upcase kw)))
       (cond ((string= s "EFFECT") 0)
             ((string= s "VALUE") 1)
             ((string= s "RETURN") 2)
             ((string= s "MULTIPLE") 3)
             (t (error "Unknown value disposition: ~S" kw)))))
    (t (error "Invalid value disposition: ~S" kw))))

(defun encode-halfword (form vma odd-p)
  "Encode a single 18-bit halfword form. Returns (values hw18 fixup-or-nil)."
  (unless (and (consp form) (symbolp (car form)))
    (error "Expected instruction form, got ~S" form))
  (let* ((head (car form))
         (args (cdr form))
         (desc (lookup-opcode-by-name head)))
    (unless desc
      (error "Unknown Ivory opcode: ~S" head))
    (let* ((op (opcode-entry-code desc))
           (fmt (opcode-entry-format desc)))
      (case fmt
        ((:addr-signed :addr-unsigned :addr-only)
         (unless (= (length args) 1)
           (error "Opcode ~A expects 1 operand, got ~S" (opcode-entry-name desc) form))
         (let ((imm10 (encode-addr-operand (first args) (eq fmt :addr-signed))))
           (values (logior (ash op 10) imm10) nil)))

        (:branch
         (unless (= (length args) 1)
           (error "Branch opcode ~A expects 1 target, got ~S" (opcode-entry-name desc) form))
         (let ((tgt (first args)))
           (cond
             ;; Explicit numeric target (target :vma #x... :slot :even|:odd)
             ((and (consp tgt) (symbolp (car tgt)) (string= (sym-upcase (car tgt)) "TARGET"))
              (let* ((plist (cdr tgt))
                     (tvma (getf plist :vma))
                     (tslot (getf plist :slot :even))
                     (todd (eq tslot :odd))
                     (cur-hw (+ (ash vma 1) (if odd-p 1 0)))
                     (tgt-hw (+ (ash tvma 1) (if todd 1 0)))
                     (delta (- tgt-hw cur-hw)))
                ;; Handle 32-bit wrap-around seamlessly if needed
                (when (> delta #x10000000) (decf delta #x200000000))
                (when (< delta (- #x10000000)) (incf delta #x200000000))
                (unless (<= -512 delta 511)
                  (error "Branch delta ~D out of 10-bit signed range [-512, 511] in ~S" delta form))
                (values (logior (ash op 10) (logand delta #x3FF)) nil)))
             ;; Relative halfword offset (rel N)
             ((and (consp tgt) (symbolp (car tgt)) (string= (sym-upcase (car tgt)) "REL"))
              (let ((delta (second tgt)))
                (unless (and (integerp delta) (<= -512 delta 511))
                  (error "Branch (rel ~S) out of [-512, 511]" delta))
                (values (logior (ash op 10) (logand delta #x3FF)) nil)))
             ;; Symbolic label — emit placeholder and record fixup
             ((symbolp tgt)
              (values (ash op 10)
                      (make-ir-fixup :slot (if odd-p :odd :even)
                                     :kind :branch
                                     :target tgt
                                     :vma vma
                                     :extra op)))
             (t (error "Invalid branch target ~S in ~S" tgt form)))))

        ((:byte-ldb :byte-dpb)
         (let ((arg (first args)))
           (cond
             ((and (consp arg) (symbolp (car arg)) (string= (sym-upcase (car arg)) "BYTE"))
              (let ((sz (second arg))
                    (pos (third arg)))
                (unless (and (integerp sz) (<= 1 sz 32) (integerp pos) (<= 0 pos 31))
                  (error "Invalid byte specifier ~S in ~S" arg form))
                (let ((lo (if (eq fmt :byte-ldb) (logand (- 32 pos) 31) (logand pos 31))))
                  (values (logior (ash op 10) (ash (1- sz) 5) lo) nil))))
             ((and (consp arg) (symbolp (car arg)) (string= (sym-upcase (car arg)) "IMM"))
              (values (logior (ash op 10) (logand (second arg) #x3FF)) nil))
             (t (error "Expected (byte size pos) in ~S" form)))))

        (:entry
         (let* ((min-args (first args))
                (flags (if (and (>= (length args) 3) (eq (second args) :flags))
                           (third args)
                           0)))
           (unless (and (integerp min-args) (<= 0 min-args 255))
             (error "Invalid entry min-args ~S" form))
           (values (logior (ash op 10) (ash (logand flags 3) 8) (logand min-args #xFF)) nil)))

        (:no-operand
         (if (null args)
             (values (ash op 10) nil)
             (let ((a (first args)))
               (if (and (consp a) (symbolp (car a)) (string= (sym-upcase (car a)) "IMM"))
                   (values (logior (ash op 10) (logand (second a) #x3FF)) nil)
                   (error "Unexpected operand in ~S" form)))))

        (:finish-call
         (cond
           ((and (= (length args) 1) (consp (first args))
                 (string= (sym-upcase (caar args)) "IMM"))
            (values (logior (ash op 10) (logand (second (first args)) #x3FF)) nil))
           ((>= (length args) 1)
            ;; Friendly syntax: (finish-call-n :value 2) -> disp in <9:8>, (nargs+1) in <7:0>
            (let ((disp (parse-disp-keyword (first args)))
                  (nargs (if (>= (length args) 2) (second args) 0)))
              (let ((raw-cnt (if (or (= op #o134) (= op #o135))
                                 (1+ nargs)
                                 nargs)))
                (values (logior (ash op 10) (ash disp 8) (logand raw-cnt #xFF)) nil))))
           (t (error "Invalid finish-call form: ~S" form))))

        (:internal-reg
         (let ((arg (first args)))
           (cond
             ((and (consp arg) (symbolp (car arg)) (string= (sym-upcase (car arg)) "IMM"))
              (values (logior (ash op 10) (logand (second arg) #x3FF)) nil))
             ((or (keywordp arg) (integerp arg))
              (let ((reg (lookup-internal-reg arg)))
                (values (logior (ash op 10) (logand reg #x3FF)) nil)))
             (t (error "Invalid internal register operand in ~S" form)))))

        (:coprocessor-reg
         (let ((arg (first args)))
           (cond
             ((and (consp arg) (symbolp (car arg)) (string= (sym-upcase (car arg)) "IMM"))
              (values (logior (ash op 10) (logand (second arg) #x3FF)) nil))
             ((or (keywordp arg) (integerp arg))
              (let ((reg (lookup-coprocessor-reg arg)))
                (values (logior (ash op 10) (logand reg #x3FF)) nil)))
             (t (error "Invalid coprocessor register operand in ~S" form)))))

        (otherwise ; :mem-read, :catch-open, :imm10, :spare
         (let ((arg (first args)))
           (cond
             ((and (consp arg) (symbolp (car arg)) (string= (sym-upcase (car arg)) "IMM"))
              (values (logior (ash op 10) (logand (second arg) #x3FF)) nil))
             ((integerp arg)
              (values (logior (ash op 10) (logand arg #x3FF)) nil))
             (t (error "Expected (imm N) or integer in ~S" form)))))))))

(defun call-starter-dtp (head)
  (gethash (sym-upcase head) *call-starter-by-name*))

(defun encode-fullword (form vma)
  "Encode a fullword form: (word ...), (fasl-word ...), (call-compiled-even ...), etc.
Returns (values word40 fixup-or-nil word-attr-or-nil)."
  (let* ((head (sym-upcase (car form)))
         (args (cdr form))
         (call-dtp (call-starter-dtp head)))
    (cond
      (call-dtp
       (let* ((tgt (first args))
              (cdr-val (if (and (>= (length args) 3) (eq (second args) :cdr))
                           (keyword-to-cdr (third args))
                           +cdr-jump+)))
         (cond
           ((integerp tgt)
            (values (make-ivory-word cdr-val call-dtp tgt) nil nil))
           ((symbolp tgt)
            (values (make-ivory-word cdr-val call-dtp 0)
                    (make-ir-fixup :slot :fullword :kind :call-target
                                   :target tgt :vma vma)
                    nil))
           ((and (consp tgt) (eq (car tgt) :rel))
            (let ((rel-tgt (second tgt))
                  (attr (list :kind :relative :type-from-tag t :extra-bits 0)))
              (cond
                ((integerp rel-tgt)
                 (values (make-ivory-word cdr-val call-dtp rel-tgt) nil attr))
                ((symbolp rel-tgt)
                 (values (make-ivory-word cdr-val call-dtp 0)
                         (make-ir-fixup :slot :fullword :kind :rel-word
                                        :target rel-tgt :vma vma)
                         attr))
                (t (error "Invalid :rel call target: ~S" form)))))
           ((and (consp tgt) (eq (car tgt) :fasl))
            (values (make-ivory-word cdr-val call-dtp 0)
                    nil
                    (list :kind :fasl :type-from-tag t :relative nil :extra-bits 0
                          :expr (second tgt))))
           (t (error "Invalid fullword call target: ~S" form)))))

      ((string= head "FASL-WORD")
       (let* ((cdr-val (keyword-to-cdr (getf args :cdr :next)))
              (dtp-val (keyword-to-dtp (getf args :dtp :null)))
              (tft-present (member :type-from-tag args))
              (tft (if tft-present (getf args :type-from-tag) nil))
              (rel (not (null (getf args :relative nil))))
              (ebits (or (getf args :extra-bits) 0))
              (expr (getf args :expr)))
         (values (make-ivory-word cdr-val dtp-val 0)
                 nil
                 (list :kind :fasl :type-from-tag (not (null tft))
                       :relative rel :extra-bits ebits :expr expr))))

      ((string= head "WORD")
       (let* ((cdr-val (keyword-to-cdr (getf args :cdr :next)))
              (dtp-val (keyword-to-dtp (getf args :dtp :fixnum)))
              (has-rel (member :rel args))
              (has-fasl (member :fasl args))
              (tft-present (member :type-from-tag args))
              (ebits (or (getf args :extra-bits) 0)))
         (cond
           (has-rel
            (let* ((rel-tgt (getf args :rel))
                   (tft (if tft-present (not (null (getf args :type-from-tag))) t))
                   (attr (list :kind :relative :type-from-tag tft :extra-bits ebits)))
              (cond
                ((integerp rel-tgt)
                 (values (make-ivory-word cdr-val dtp-val rel-tgt) nil attr))
                ((symbolp rel-tgt)
                 (values (make-ivory-word cdr-val dtp-val 0)
                         (make-ir-fixup :slot :data32 :kind :rel-word
                                        :target rel-tgt :vma vma)
                         attr))
                (t (error "Invalid :rel in ~S" form)))))
           (has-fasl
            (let* ((expr (getf args :fasl))
                   (default-tft (or (= (logand dtp-val #o70) #o50)
                                    (= dtp-val #o04)))
                   (tft (if tft-present (not (null (getf args :type-from-tag))) default-tft))
                   (rel (not (null (getf args :relative nil)))))
              (values (make-ivory-word cdr-val dtp-val 0)
                      nil
                      (list :kind :fasl :type-from-tag tft :relative rel
                            :extra-bits ebits :expr expr))))
           (t
            (let* ((data (getf args :data 0))
                   (tft (if tft-present (not (null (getf args :type-from-tag))) t))
                   (attr (when (or (not tft) (/= ebits 0))
                           (list :kind :immediate :type-from-tag tft :extra-bits ebits))))
              (cond
                ((integerp data)
                 (values (make-ivory-word cdr-val dtp-val data) nil attr))
                ((symbolp data)
                 (values (make-ivory-word cdr-val dtp-val 0)
                         (make-ir-fixup :slot :data32 :kind :vma-ref
                                        :target data :vma vma)
                         attr))
                (t (error "Invalid :data in ~S" form))))))))

      (t (error "Not a fullword form: ~S" form)))))

(defun full-word-entry-directive-p (form)
  "True for free-form 2-arg (entry-rest-accepted min max) or (entry-rest-not-accepted min max)."
  (and (consp form)
       (symbolp (car form))
       (member (sym-upcase (car form)) '("ENTRY-REST-ACCEPTED" "ENTRY-REST-NOT-ACCEPTED") :test #'string=)
       (= (length form) 3)
       (integerp (second form))
       (integerp (third form))))

(defmethod arch-pack-section-items ((arch ivory-rev4-architecture) forms base-vma symtab)
  (let ((words (make-array 64 :adjustable t :fill-pointer 0))
        (fixups nil)
        (word-attrs nil)
        (cur-vma base-vma)
        (pending-even nil)       ; When non-nil, holds (even-hw . fixup-or-nil) waiting for odd slot
        (pending-vma 0)
        (pending-labels nil))    ; Labels placed after pending-even; bound to :odd or next :even on flush
    (labels ((set-word-attr (idx attr)
               (when attr
                 (unless word-attrs
                   (setf word-attrs (make-hash-table :test #'eql)))
                 (setf (gethash idx word-attrs) attr)))
             (bind-pending-labels (vma slot)
               (dolist (sym (nreverse pending-labels))
                 (setf (gethash (sym-upcase sym) symtab) (cons vma slot)))
               (setf pending-labels nil))
             (flush-pending (&key (cdr +cdr-jump+))
               (when pending-even
                 (let ((widx (fill-pointer words))
                       (ev-hw (car pending-even))
                       (ev-fx (cdr pending-even))
                       (noop-hw (ash #o056 10)))
                   (when ev-fx
                     (setf (ir-fixup-word-index ev-fx) widx)
                     (push ev-fx fixups))
                   (vector-push-extend (make-packed-word cdr ev-hw noop-hw) words)
                   (setf pending-even nil)
                   (incf cur-vma)))
               (when pending-labels
                 (bind-pending-labels cur-vma :even)))
             (define-label (sym)
               (let ((key (sym-upcase sym)))
                 (when (or (gethash key symtab)
                           (find key pending-labels :key #'sym-upcase :test #'string=))
                   (error "Duplicate label definition: ~S" sym))
                 (if pending-even
                     (push sym pending-labels)
                     (setf (gethash key symtab) (cons cur-vma :even))))))
      (dolist (form forms)
        (unless (consp form)
          (error "Unexpected atom inside section: ~S" form))
        (let ((head (sym-upcase (car form))))
          (cond
            ;; (:label sym)
            ((or (string= head "LABEL") (eq (car form) :label))
             (define-label (second form)))

            ;; (:align-word)
            ((or (string= head "ALIGN-WORD") (eq (car form) :align-word))
             (flush-pending :cdr +cdr-jump+))

            ;; (:org vma) — pad with CDR-NIL zero words up to target VMA
            ((or (string= head "ORG") (eq (car form) :org))
             (flush-pending :cdr +cdr-jump+)
             (let ((target-vma (second form)))
               (when (< target-vma cur-vma)
                 (error "(:org #x~X) moves backward past current VMA #x~X" target-vma cur-vma))
               (loop while (< cur-vma target-vma)
                     do (vector-push-extend (make-ivory-word +cdr-nil+ 0 0) words)
                        (incf cur-vma))))

            ;; Explicit packed word (:word :cdr ... :even (...) :odd (...))
            ((eq (car form) :word)
             (flush-pending :cdr +cdr-jump+)
             (let* ((plist (cdr form))
                    (cdr-val (keyword-to-cdr (getf plist :cdr :next)))
                    (ev-form (getf plist :even))
                    (od-form (getf plist :odd))
                    (widx (fill-pointer words)))
               (multiple-value-bind (ev-hw ev-fx) (encode-halfword ev-form cur-vma nil)
                 (multiple-value-bind (od-hw od-fx) (encode-halfword od-form cur-vma t)
                   (when ev-fx
                     (setf (ir-fixup-word-index ev-fx) widx)
                     (push ev-fx fixups))
                   (when od-fx
                     (setf (ir-fixup-word-index od-fx) widx)
                     (push od-fx fixups))
                   (vector-push-extend (make-packed-word cdr-val ev-hw od-hw) words)
                   (incf cur-vma)))))

            ;; Free-form 2-arg (entry-rest-accepted min max) / (entry-rest-not-accepted min max)
            ((full-word-entry-directive-p form)
             (flush-pending :cdr +cdr-jump+)
             (let* ((op (if (string= head "ENTRY-REST-ACCEPTED") #o176 #o177))
                    (min-a (logand (second form) #xFF))
                    (max-a (logand (third form) #xFF))
                    (ev-hw (logior (ash op 10) min-a))
                    (od-hw max-a))
               (vector-push-extend (make-packed-word +cdr-jump+ ev-hw od-hw) words)
               (incf cur-vma)))

            ;; Fullwords: (word ...), (fasl-word ...), or call starters
            ((or (string= head "WORD") (string= head "FASL-WORD") (call-starter-dtp head))
             (flush-pending :cdr +cdr-jump+)
             (let ((widx (fill-pointer words)))
               (multiple-value-bind (w40 fx wattr) (encode-fullword form cur-vma)
                 (when fx
                   (setf (ir-fixup-word-index fx) widx)
                   (push fx fixups))
                 (set-word-attr widx wattr)
                 (vector-push-extend w40 words)
                 (incf cur-vma))))

            ;; Packed halfword instruction
            (t
             (if (null pending-even)
                 (multiple-value-bind (ev-hw ev-fx) (encode-halfword form cur-vma nil)
                   (setf pending-even (cons ev-hw ev-fx))
                   (setf pending-vma cur-vma))
                 (let ((widx (fill-pointer words))
                       (ev-hw (car pending-even))
                       (ev-fx (cdr pending-even)))
                   (when pending-labels
                     (bind-pending-labels pending-vma :odd))
                   (multiple-value-bind (od-hw od-fx) (encode-halfword form pending-vma t)
                     (when ev-fx
                       (setf (ir-fixup-word-index ev-fx) widx)
                       (push ev-fx fixups))
                     (when od-fx
                       (setf (ir-fixup-word-index od-fx) widx)
                       (push od-fx fixups))
                     (vector-push-extend (make-packed-word +cdr-next+ ev-hw od-hw) words)
                     (setf pending-even nil)
                     (incf cur-vma))))))))
      (flush-pending :cdr +cdr-jump+))
    (values words (nreverse fixups) word-attrs)))

(defmethod arch-resolve-fixup ((arch ivory-rev4-architecture) fixup words symtab)
  (let* ((key (sym-upcase (ir-fixup-target fixup)))
         (loc (gethash key symtab)))
    (unless loc
      (error "Undefined label ~S referenced at VMA #x~8,'0X"
             (ir-fixup-target fixup) (ir-fixup-vma fixup)))
    (let* ((tgt-vma (car loc))
           (tgt-odd (eq (cdr loc) :odd))
           (widx (ir-fixup-word-index fixup))
           (old-w (aref words widx)))
      (case (ir-fixup-kind fixup)
        (:branch
         (let* ((src-odd (eq (ir-fixup-slot fixup) :odd))
                (cur-hw (+ (ash (ir-fixup-vma fixup) 1) (if src-odd 1 0)))
                (tgt-hw (+ (ash tgt-vma 1) (if tgt-odd 1 0)))
                (delta (- tgt-hw cur-hw)))
           (unless (<= -512 delta 511)
             (error "Branch from #x~8,'0X:~A to ~S (#x~8,'0X:~A) out of range: delta=~D"
                    (ir-fixup-vma fixup) (if src-odd "O" "E")
                    (ir-fixup-target fixup) tgt-vma (if tgt-odd "O" "E") delta))
           (let* ((op (ir-fixup-extra fixup))
                  (hw (logior (ash op 10) (logand delta #x3FF))))
             (setf (aref words widx)
                   (if src-odd
                       (dpb hw (byte 18 18) old-w)
                       (dpb hw (byte 18 0) old-w))))))
        ((:call-target :vma-ref)
         (setf (aref words widx) (dpb (logand tgt-vma #xFFFFFFFF) (byte 32 0) old-w)))
        (:rel-word
         (let ((off (- tgt-vma (or (ir-fixup-section fixup) 0))))
           (when (or (< off 0) (>= off (length words)))
             (error "Relative word target ~S offset ~D out of range [0, ~D)"
                    (ir-fixup-target fixup) off (length words)))
           (setf (aref words widx) (dpb (logand off #xFFFFFFFF) (byte 32 0) old-w))))
        (otherwise
         (error "Unknown fixup kind ~S" (ir-fixup-kind fixup)))))))

(register-architecture (make-instance 'ivory-rev4-architecture))

;;; =========================================================================
;;; OpenGenera / VLM (Ivory Rev 5) Architecture Backend
;;; =========================================================================

(defclass ivory-vlm-architecture (ivory-rev4-architecture) ())

(defmethod arch-name ((arch ivory-vlm-architecture)) :ivory-vlm)

(defmethod arch-format-word :around ((arch ivory-vlm-architecture) word vma &key comment)
  (declare (ignore comment))
  (let ((*ivory-vlm-mode* t))
    (call-next-method)))

(defmethod arch-decode-region :around ((arch ivory-vlm-architecture) words base-vma
                                       &key meta word-attrs context annotator
                                       (annotate nil annotate-p)
                                       (indent nil indent-p))
  (declare (ignore meta word-attrs context annotator annotate annotate-p indent indent-p))
  (let ((*ivory-vlm-mode* t))
    (call-next-method)))

(defmethod arch-pack-section-items :around ((arch ivory-vlm-architecture) forms base-vma symtab)
  (declare (ignore forms base-vma symtab))
  (let ((*ivory-vlm-mode* t))
    (call-next-method)))

(defmethod arch-resolve-fixup :around ((arch ivory-vlm-architecture) fixup words symtab)
  (declare (ignore fixup words symtab))
  (let ((*ivory-vlm-mode* t))
    (call-next-method)))

(let ((vlm-arch (make-instance 'ivory-vlm-architecture)))
  (register-architecture vlm-arch)
  (setf (gethash :ivory-rev5 *architectures*) vlm-arch)
  (setf (gethash :opengenera *architectures*) vlm-arch))
