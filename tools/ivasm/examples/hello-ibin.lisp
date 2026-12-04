;;;; SPDX-License-Identifier: MIT
;;;; examples/hello-ibin.lisp — Hand-authored Genera-loadable Ivory .IBIN FASL example.
;;;;
;;;; Demonstrates authoring Ivory compiled functions from scratch in ivasm:
;;;;   1. USER:IVASM-DOUBLE-PLUS-ONE (x) — packed Ivory arithmetic + fixnum return
;;;;   2. USER:IVASM-SUM-TO (n)          — intra-function :rel self-recursive call
;;;;   3. USER:IVASM-CALL-ADD (a b)      — external Genera function call via :fdef
;;;;
;;;; Assemble:
;;;;   ./tools/ivasm/bin/ivasm asm tools/ivasm/examples/hello-ibin.lisp -o /tmp/hello.ibin
;;;; Inspect / Unbin:
;;;;   ./tools/ivasm/bin/ivasm inspect /tmp/hello.ibin
;;;;   ./tools/ivasm/bin/ivasm unbin /tmp/hello.ibin

(module :arch :ivory-rev4
        :format :ibin-fasl
        :meta (:fasl-version 5
               :attributes (:package :user :syntax :common-lisp :mode :lisp :base 10)
               :forms ((:defvar (:sym "USER" "*IVASM-GREETING*") "Hello from ivasm .IBIN!")))

  ;; (defun user:ivasm-double-plus-one (x) (+ x x 1))
  (section :vma 0 :name :double-plus-one
           :meta (:fdefine (:sym "USER" "IVASM-DOUBLE-PLUS-ONE")
                  :arglist ((:sym "USER" "X")))
    (def-ibin-fn (1 1)
      (push (fp 2))
      (add (fp 2))
      (add (imm 1))
      (return-single :tos)))

  ;; (defun user:ivasm-sum-to (n) (if (<= n 0) 0 (+ n (ivasm-sum-to (1- n)))))
  ;; Uses an intra-function :rel call-compiled-even so Genera relocates the self-call on load.
  (section :vma 0 :name :sum-to
           :meta (:fdefine (:sym "USER" "IVASM-SUM-TO")
                  :arglist ((:sym "USER" "N")))
    (:label self-entry)
    (def-ibin-fn (1 1)
      (plusp (fp 2))
      (branch-false base-case)
      (push (fp 2))
      (call-compiled-even (:rel self-entry))
      (push (fp 2))
      (sub (imm 1))
      (finish-call-n :value 1)
      (add (sp-pop))
      (return-single :tos)
      (:label base-case)
      (push (imm 0))
      (return-single :tos)))

  ;; (defun user:ivasm-call-add (a b) (lisp:+ a b))
  ;; Calls external Genera function via DTP-CALL-INDIRECT + BIN-OP-FDEFINITION-LOCATION.
  (section :vma 0 :name :call-add
           :meta (:fdefine (:sym "USER" "IVASM-CALL-ADD")
                  :arglist ((:sym "USER" "A") (:sym "USER" "B")))
    (def-ibin-fn (2 2)
      (call-fdef (:sym "LISP" "+")
        (push (fp 2))
        (push (fp 3)))
      (return-single :tos)))
)
