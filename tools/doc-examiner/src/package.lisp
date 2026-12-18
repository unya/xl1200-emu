;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: CL-USER; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; package.lisp — Package definition for McCLIM Symbolics Document Examiner.

(in-package "CL-USER")

(defpackage "DOC-EXAMINER"
  (:use "CLIM" "CLIM-LISP" "CLIM-STYLES")
  (:export
   #:doc-examiner
   #:run-doc-examiner
   #:main))
