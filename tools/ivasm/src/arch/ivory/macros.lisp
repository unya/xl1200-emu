;;;; SPDX-License-Identifier: MIT
;;;; arch/ivory/macros.lisp — Extensible Ivory assembly macro kit (defproc, Merlin PMA I/O, loops).

(in-package #:ivasm.ivory)

(defvar *ivory-macros* (make-hash-table :test #'equal))

(defun register-ivory-macro (name fn)
  (setf (gethash (string-upcase (if (symbolp name) (symbol-name name) name)) *ivory-macros*) fn)
  name)

(defmethod arch-expand-macro ((arch ivory-rev4-architecture) form env)
  (if (and (consp form) (symbolp (car form)))
      (let ((fn (gethash (sym-upcase (car form)) *ivory-macros*)))
        (if fn
            (values (funcall fn (cdr form) env) t)
            (values (list form) nil)))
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

;;; (push-fixnum n) — pushes 32-bit fixnum (uses compact imm if -128..127, else fullword constant)
(register-ivory-macro "PUSH-FIXNUM"
  (lambda (args env)
    (let ((val (resolve-const (first args) env)))
      (if (and (integerp val) (<= -128 val 127))
          `((push (imm ,val)))
          `((word :cdr :next :dtp :fixnum :data ,(logand val #xFFFFFFFF)))))))

;;; (push-pma addr) — pushes a DTP-PHYSICAL-ADDRESS inline constant
(register-ivory-macro "PUSH-PMA"
  (lambda (args env)
    (let ((addr (resolve-const (first args) env)))
      `((word :cdr :next :dtp :physical-address :data ,(if (integerp addr) (logand addr #xFFFFFFFF) addr))))))

;;; (push-locative addr) — pushes a DTP-LOCATIVE inline constant (supports symbolic label)
(register-ivory-macro "PUSH-LOCATIVE"
  (lambda (args env)
    (let ((addr (resolve-const (first args) env)))
      `((word :cdr :next :dtp :locative :data ,(if (integerp addr) (logand addr #xFFFFFFFF) addr))))))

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

;;; (pma-write-tos addr) — pops TOS value into PMA (expects value on stack; saves/reorders via lp/stack)
;;; Actually Ivory MEMORY-WRITE pops address from TOS and takes data from operand!
;;; Wait: verify isa_sys.c OP_MEMORY_WRITE operand order before using in Boot PROM!
;;; In Ivory: MEMORY-WRITE <opnd>: pops ADDRESS from TOS, writes <opnd> (so with (sp-pop),
;;; first pop is data or address? We'll verify isa_sys.c exact order in Track C!).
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
