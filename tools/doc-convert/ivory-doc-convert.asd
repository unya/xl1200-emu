;;;; SPDX-License-Identifier: MIT
;;;; ivory-doc-convert.asd — Zero-dependency portable ANSI Common Lisp converter
;;;;                         for Symbolics Document Examiner (.sab) files.

(asdf:defsystem "ivory-doc-convert"
  :description "Convert Symbolics Document Examiner (.sab) files and doc trees to Markdown, Org-mode, and searchable PDF"
  :license "MIT"
  :version "0.1.0"
  :depends-on ()
  :serial t
  :pathname "src"
  :components
  ((:file "package")
   (:file "compat")
   (:file "charset")
   (:file "bin-string")
   (:file "sab-reader")
   (:file "database")
   (:file "ir")
   (:file "emit-markdown")
   (:file "emit-org")
   (:file "emit-pdf")
   (:file "cli")))
