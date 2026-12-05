;;;; SPDX-License-Identifier: MIT
;;;; tests/suite.lisp — Portable ANSI CL test runner (SBCL, ECL, CLISP).

(defpackage #:ivasm.tests
  (:use #:cl #:ivasm.compat #:ivasm.core #:ivasm.ivory #:ivasm.formats)
  (:export #:deftest #:assert-true #:assert-equal #:run-all-tests))

(in-package #:ivasm.tests)

(defvar *tests* nil)
(defvar *failures* 0)
(defvar *passes* 0)

(defmacro deftest (name &body body)
  `(progn
     (defun ,name () ,@body)
     (pushnew ',name *tests*)))

(defun assert-true (cond &optional (msg "assertion failed"))
  (unless cond
    (error "ASSERTION FAILED: ~A" msg)))

(defun assert-equal (expected actual &optional (msg "values differ"))
  (unless (equal expected actual)
    (error "ASSERTION FAILED (~A):~%  expected: ~S~%  actual  : ~S" msg expected actual)))

(let ((dir (make-pathname :name nil :type nil :defaults *load-truename*)))
  (load (merge-pathnames "test-ivory-isa.lisp" dir))
  (load (merge-pathnames "test-framethrower.lisp" dir))
  (load (merge-pathnames "test-formats.lisp" dir))
  (load (merge-pathnames "test-ibin.lisp" dir)))

(defun run-all-tests ()
  (setf *failures* 0 *passes* 0)
  (dolist (fn (reverse *tests*))
    (handler-case
        (progn
          (funcall fn)
          (incf *passes*)
          (format t "  PASS ~A~%" fn))
      (error (e)
        (incf *failures*)
        (format *error-output* "  FAIL ~A: ~A~%" fn e))))
  (format t "=== [~A] ~D passed, ~D failed ===~%"
          (lisp-implementation-type) *passes* *failures*)
  (exit-process (if (= *failures* 0) 0 1)))

(run-all-tests)
