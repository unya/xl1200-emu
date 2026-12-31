;;;; SPDX-License-Identifier: MIT
;;;; ivasm.asd — Zero-dependency portable ANSI Common Lisp multi-architecture
;;;;             assembler & disassembler for Symbolics Ivory Rev 4/4A & FrameThrower.

(asdf:defsystem "ivasm"
  :description "Portable ANSI Common Lisp multi-architecture assembler & disassembler (Ivory Rev 4/4A, FrameThrower)"
  :license "MIT"
  :version "0.1.0"
  :depends-on ()
  :serial t
  :pathname "src"
  :components
  ((:file "package")
   (:file "compat")
   (:file "arch-protocol")
   (:file "format-protocol")
   (:file "ir")
   (:file "assembler")
   (:file "disassembler")
   (:module "arch/ivory"
    :serial t
    :components
    ((:file "word")
     (:file "opcodes")
     (:file "alpha-axp")
     (:file "codec")
     (:file "macros")))
   (:module "arch/framethrower"
    :serial t
    :components
    ((:file "avp2910")
     (:file "xl8000")
     (:file "asq-asm")
     (:file "tms34082")
     (:file "tms34082-asm")
     (:file "backend")))
   (:module "formats"
    :serial t
    :components
    ((:file "raw-words")
     (:file "ifep-prom")
     (:file "ifep-fep")
     (:file "ifep-flod")
     (:file "ibin-codec")
     (:file "ibin-fasl")
     (:file "world-lod")))
   (:file "cli")))
