;;;; SPDX-License-Identifier: MIT
;;;; load.lisp — Pure ANSI CL loader (works on SBCL, ECL, and CLISP without requiring ASDF).

(in-package #:cl-user)

(let* ((this-dir (make-pathname :name nil :type nil :defaults *load-truename*))
       (files '("package.lisp"
                "compat.lisp"
                "arch-protocol.lisp"
                "format-protocol.lisp"
                "ir.lisp"
                "assembler.lisp"
                "disassembler.lisp"
                "arch/ivory/word.lisp"
                "arch/ivory/opcodes.lisp"
                "arch/ivory/codec.lisp"
                "arch/ivory/macros.lisp"
                "arch/framethrower/avp2910.lisp"
                "arch/framethrower/xl8000.lisp"
                "arch/framethrower/asq-asm.lisp"
                "arch/framethrower/tms34082.lisp"
                "arch/framethrower/tms34082-asm.lisp"
                "arch/framethrower/backend.lisp"
                "formats/raw-words.lisp"
                "formats/ifep-prom.lisp"
                "formats/ifep-fep.lisp"
                "formats/ifep-flod.lisp"
                "formats/ibin-codec.lisp"
                "formats/ibin-fasl.lisp"
                "cli.lisp")))
  (dolist (rel files)
    (let ((path (merge-pathnames rel this-dir)))
      (load path :verbose nil :print nil))))
