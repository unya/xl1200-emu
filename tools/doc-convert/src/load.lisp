;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: CL-USER; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; load.lisp — Pure ANSI CL loader (SBCL, ECL, CLISP).

(in-package "CL-USER")

(let* ((this-file (or *load-truename* *load-pathname*))
       (this-dir  (make-pathname :name nil :type nil :version nil :defaults this-file))
       (base-dir  (pathname-directory this-dir))
       (files '("package"
                "compat"
                "charset"
                "bin-string"
                "sab-reader"
                "database"
                "ir"
                "emit-markdown"
                "emit-org"
                "emit-pdf"
                "cli")))
  (dolist (name files)
    (let ((path (make-pathname :directory base-dir :name name :type "lisp" :defaults this-dir)))
      (load path :verbose nil :print nil))))
