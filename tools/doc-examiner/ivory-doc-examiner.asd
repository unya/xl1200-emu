;;;; SPDX-License-Identifier: MIT
;;;; ivory-doc-examiner.asd — McCLIM Symbolics Document Examiner viewer reading .sab files,
;;;;                          plus reusable CLIM-STYLES theming subsystem.

(asdf:defsystem "ivory-doc-examiner/styles"
  :description "Extensible style/palette registry and runtime frame theming for McCLIM applications"
  :license "MIT"
  :version "0.1.0"
  :depends-on ("mcclim")
  :serial t
  :pathname "src"
  :components
  ((:file "styles")))

(asdf:defsystem "ivory-doc-examiner"
  :description "McCLIM Symbolics Document Examiner viewer reading .sab files directly"
  :license "MIT"
  :version "0.1.0"
  :depends-on ("ivory-doc-convert" "ivory-doc-examiner/styles" "mcclim")
  :serial t
  :pathname "src"
  :components
  ((:file "package")
   (:file "presentations")
   (:file "graphics")
   (:file "render")
   (:file "overview")
   (:file "frame")
   (:file "commands")
   (:file "main")))
