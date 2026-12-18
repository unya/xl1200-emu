;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: IVASM.IVORY; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; arch/ivory/macros.lisp — Extensible Ivory assembly macro kit (defproc, Merlin PMA I/O, loops).

(in-package "IVASM.IVORY")

(defvar *ivory-macros* (make-hash-table :test #'equal))

(defun register-ivory-macro (name fn)
  (setf (gethash (string-upcase (if (symbolp name) (symbol-name name) name)) *ivory-macros*) fn)
  name)

(defmethod arch-expand-macro ((arch ivory-rev4-architecture) form env)
  (if (and (consp form) (symbolp (car form)))
      (let* ((head (sym-upcase (car form)))
             (fn (gethash head *ivory-macros*)))
        (cond
          (fn (values (funcall fn (cdr form) env) t))
          ((string= head "WORD")
           (let ((data (getf (cdr form) :data)))
             (if (and (symbolp data) (gethash (sym-upcase data) env))
                 (let ((copy (copy-list (cdr form))))
                   (setf (getf copy :data) (gethash (sym-upcase data) env))
                   (values (list (cons (car form) copy)) t))
                 (values (list form) nil))))
          ((call-starter-dtp head)
           (let ((tgt (second form)))
             (if (and (symbolp tgt) (gethash (sym-upcase tgt) env))
                 (values (list (list* (car form) (gethash (sym-upcase tgt) env) (cddr form))) t)
                 (values (list form) nil))))
          (t (values (list form) nil))))
      (values (list form) nil)))

;;; (defconst name value) — bind compile-time integer constant in macro env
(register-ivory-macro "DEFCONST"
  (lambda (args env)
    (destructuring-bind (name val) args
      (setf (gethash (sym-upcase name) env) val)
      nil)))

(defun resolve-const (x env)
  (cond
    ((integerp x) x)
    ((symbolp x)
     (let ((v (gethash (sym-upcase x) env)))
       (if v v x)))
    (t x)))

;;; (defproc name (min max &key rest) &body body)
;;; Aligns to word boundary, defines label, emits ENTRY header, then body.
(register-ivory-macro "DEFPROC"
  (lambda (args env)
    (declare (ignore env))
    (destructuring-bind (name lambda-spec &rest body) args
      (let* ((min-args (or (first lambda-spec) 0))
             (max-args (or (second lambda-spec) min-args))
             (rest-p (getf (cddr lambda-spec) :rest nil))
             (entry-op (if rest-p 'entry-rest-accepted 'entry-rest-not-accepted)))
        `((:align-word)
          (:label ,name)
          (,entry-op ,(+ 2 min-args) ,(+ 2 max-args))
          ,@body)))))

;;; (push-fixnum n) — pushes 32-bit fixnum (uses compact imm if 0..255, else fullword constant;
;;; PUSH's immediate is unsigned on the Ivory, so negative numbers take the full word)
(register-ivory-macro "PUSH-FIXNUM"
  (lambda (args env)
    (let ((val (resolve-const (first args) env)))
      (if (and (integerp val) (<= 0 val 255))
          `((push (imm ,val)))
          `((word :cdr :jump :dtp :fixnum :data ,(logand val #xFFFFFFFF)))))))

;;; (push-pma addr) — pushes a DTP-PHYSICAL-ADDRESS inline constant
(register-ivory-macro "PUSH-PMA"
  (lambda (args env)
    (let ((addr (resolve-const (first args) env)))
      `((word :cdr :jump :dtp :physical-address :data ,(if (integerp addr) (logand addr #xFFFFFFFF) addr))))))

;;; (push-locative addr) — pushes a DTP-LOCATIVE inline constant (supports symbolic label)
(register-ivory-macro "PUSH-LOCATIVE"
  (lambda (args env)
    (let ((addr (resolve-const (first args) env)))
      `((word :cdr :jump :dtp :locative :data ,(if (integerp addr) (logand addr #xFFFFFFFF) addr))))))

;;; (pma-read addr) — pushes PMA and performs raw memory-read (cycle=11 RAW_READ = #x2C0)
(register-ivory-macro "PMA-READ"
  (lambda (args env)
    (let ((addr (resolve-const (first args) env)))
      `((push-pma ,addr)
        (memory-read (imm #x2C0))))))

;;; (pma-write addr value) — pushes PMA, pushes fixnum VALUE, performs memory-write
(register-ivory-macro "PMA-WRITE"
  (lambda (args env)
    (let ((addr (resolve-const (first args) env))
          (val (resolve-const (second args) env)))
      `((push-pma ,addr)
        (push-fixnum ,val)
        (memory-write (sp-pop))))))

;;; (merlin-led code) — write hex LED diagnostic code to Merlin-II LED register (#x0A000000)
(register-ivory-macro "MERLIN-LED"
  (lambda (args env)
    (let ((code (resolve-const (first args) env)))
      `((pma-write #x0A000000 ,code)))))

;;; (call-void target &rest arg-forms) — StartCall + arg forms + FinishCall-N :effect
(register-ivory-macro "CALL-VOID"
  (lambda (args env)
    (declare (ignore env))
    (let ((target (first args))
          (arg-forms (cdr args)))
      `((call-compiled-even ,target)
        ,@arg-forms
        (finish-call-n :effect ,(length arg-forms))))))

;;; (call-val target &rest arg-forms) — StartCall + arg forms + FinishCall-N :value
(register-ivory-macro "CALL-VAL"
  (lambda (args env)
    (declare (ignore env))
    (let ((target (first args))
          (arg-forms (cdr args)))
      `((call-compiled-even ,target)
        ,@arg-forms
        (finish-call-n :value ,(length arg-forms))))))

;;; (defstring label "ascii") — emits aligned NUL-terminated packed LE 4-char/word fixnum table
(register-ivory-macro "DEFSTRING"
  (lambda (args env)
    (declare (ignore env))
    (destructuring-bind (label text) args
      (let* ((bytes (concatenate 'list (loop for c across text collect (logand (char-code c) #xFF)) '(0)))
             (out (list (list :label label) '(:align-word))))
        (loop for tail on bytes by #'cddddr
              do (let ((b0 (or (first tail) 0))
                       (b1 (or (second tail) 0))
                       (b2 (or (third tail) 0))
                       (b3 (or (fourth tail) 0)))
                   (push `(word :cdr :next :dtp :fixnum
                                :data ,(logior b0 (ash b1 8) (ash b2 16) (ash b3 24)))
                         out)))
        (nreverse out)))))

;;; (def-ivory-string label "ascii") — emits authentic Ivory 8-bit DTP-STRING object:
;;;   word 0: DTP-HEADER-I short 8-bit character array header (#x50000000 | len)
;;;   word 1..N: packed LE 4-char/word DTP-FIXNUM payload words
(register-ivory-macro "DEF-IVORY-STRING"
  (lambda (args env)
    (declare (ignore env))
    (destructuring-bind (label text) args
      (let* ((len (length text))
             (bytes (loop for c across text collect (logand (char-code c) #xFF)))
             (out (list `(word :cdr :nil :dtp :header-i :data ,(logior #x50000000 (logand len #x7FFF)))
                        (list :label label)
                        '(:align-word))))
        (loop for tail on bytes by #'cddddr
              do (let ((b0 (or (first tail) 0))
                       (b1 (or (second tail) 0))
                       (b2 (or (third tail) 0))
                       (b3 (or (fourth tail) 0)))
                   (push `(word :cdr :nil :dtp :fixnum
                                :data ,(logior b0 (ash b1 8) (ash b2 16) (ash b3 24)))
                         out)))
        (nreverse out)))))

;;; (ret-tos) / (ret-fixnum n) — return TOS or fixnum constant via OP_RETURN_SINGLE :tos (#o1000)
(register-ivory-macro "RET-TOS"
  (lambda (args env)
    (declare (ignore args env))
    '((return-single :tos))))

(register-ivory-macro "RET-FIXNUM"
  (lambda (args env)
    (let ((val (resolve-const (first args) env)))
      `((push-fixnum ,val)
        (return-single :tos)))))

;;; (gvar-get addr) — raw-read global Zone 31 variable at constant ADDR onto TOS
(register-ivory-macro "GVAR-GET"
  (lambda (args env)
    (let ((addr (resolve-const (first args) env)))
      `((push-locative ,addr)
        (memory-read (imm #x2C0))))))

;;; (gvar-set addr) — pop TOS and raw-write into global Zone 31 variable at constant ADDR
;;; Uses local scratch slot (or pushes addr below TOS via explicit value form)
(register-ivory-macro "GVAR-STORE"
  (lambda (args env)
    (destructuring-bind (addr &rest val-forms) args
      (let ((a (resolve-const addr env)))
        `((push-locative ,a)
          ,@val-forms
          (memory-write (sp-pop)))))))

;;; =========================================================================
;;; Genera .IBIN FASL Authoring Macros
;;; =========================================================================

;;; (push-fasl expr) — emit an inline FASL Lisp constant push word (CDR-JUMP, TYPE-FROM-TAG=nil)
(register-ivory-macro "PUSH-FASL"
  (lambda (args env)
    (declare (ignore env))
    `((fasl-word :cdr :jump :dtp :symbol :type-from-tag nil :expr ,(first args)))))

;;; (push-vcell sym) — push DTP-EXTERNAL-VALUE-CELL-POINTER to special variable SYM's value cell
(register-ivory-macro "PUSH-VCELL"
  (lambda (args env)
    (declare (ignore env))
    `((fasl-word :cdr :jump :dtp :external-value-cell-pointer :type-from-tag t
                 :expr (:vcell ,(first args))))))

;;; (push-fdef fspec) — push DTP-LOCATIVE to FSPEC's function cell
(register-ivory-macro "PUSH-FDEF"
  (lambda (args env)
    (declare (ignore env))
    `((fasl-word :cdr :jump :dtp :locative :type-from-tag t
                 :expr (:fdef ,(first args))))))

;;; (call-fdef fspec &rest arg-forms) — call external Genera function via DTP-CALL-INDIRECT (:value)
(register-ivory-macro "CALL-FDEF"
  (lambda (args env)
    (declare (ignore env))
    (let ((fspec (first args))
          (arg-forms (cdr args)))
      `((call-indirect (:fasl (:fdef ,fspec)))
        ,@arg-forms
        (finish-call-n :value ,(length arg-forms))))))

;;; (call-fdef-void fspec &rest arg-forms) — call external Genera function via DTP-CALL-INDIRECT (:effect)
(register-ivory-macro "CALL-FDEF-VOID"
  (lambda (args env)
    (declare (ignore env))
    (let ((fspec (first args))
          (arg-forms (cdr args)))
      `((call-indirect (:fasl (:fdef ,fspec)))
        ,@arg-forms
        (finish-call-n :effect ,(length arg-forms))))))

;;; (def-ibin-fn (min max &key rest) &body body) — entry header for an .IBIN compiled function
(register-ivory-macro "DEF-IBIN-FN"
  (lambda (args env)
    (declare (ignore env))
    (destructuring-bind (lambda-spec &rest body) args
      (let* ((min-args (or (first lambda-spec) 0))
             (max-args (or (second lambda-spec) min-args))
             (rest-p (getf (cddr lambda-spec) :rest nil))
             (entry-op (if rest-p 'entry-rest-accepted 'entry-rest-not-accepted)))
        `((:align-word)
          (,entry-op ,(+ 2 min-args) ,(+ 2 max-args))
          ,@body)))))
