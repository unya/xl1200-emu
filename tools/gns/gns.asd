;;;; SPDX-License-Identifier: MIT
;;;; ASDF system definitions for GNS — Genera Network Server Framework

(defsystem "gns/core"
  :description "Portable Common Lisp Genera Network Server Framework (Core: Chaosnet NCP, Transports, Mediums, Site DSL)"
  :version "0.1.0"
  :license "MIT"
  :depends-on (#:usocket #:bordeaux-threads)
  :serial t
  :pathname "src"
  :components
  ((:file "packages")
   (:file "compat")
   (:file "lispm-charset")
   (:file "chaos-packet")
   (:file "chaos-ncp")
   (:file "transport-chudp")
   (:file "transport-ip")
   (:file "transport-tap")
   (:file "mediums")
   (:file "token-stream")
   (:file "record-stream")
   (:file "site-dsl")))

(defsystem "gns"
  :description "Portable Common Lisp Genera Network Server Framework (Full server + protocols + CLI)"
  :version "0.1.0"
  :license "MIT"
  :depends-on ("gns/core")
  :serial t
  :pathname "src"
  :components
  ((:file "proto-bootstrap")
   (:file "proto-namespace")
   (:file "proto-nfile")
   (:file "proto-hardcopy")
   (:file "proto-rtape")
   (:file "proto-smtp")
   (:file "proto-eval")
   (:file "main")))
