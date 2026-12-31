;;; -*- Mode: LISP; Syntax: Common-Lisp; Package: USER; Base: 10 -*-
;;;
;;; SPDX-License-Identifier: MIT
;;;
;;; Symbolics Genera SCT:DEFSYSTEM for IVASM — Multi-Architecture Assembler &
;;; Disassembler (Ivory Rev 4/4A, FrameThrower 56-bit ASQ, TI TMS34082 FPU,
;;; AMD Am2910A AVP Sync-Sequencer).
;;;
;;; Usage on Genera (e.g. via IVPV HOST: or LMFS):
;;;   (load "HOST:/path/to/tools/ivasm/src/load.lisp")
;;; or register SYS:IVASM; and run:
;;;   (sct:compile-system 'ivasm)
;;;   (sct:load-system 'ivasm)

(sct:defsystem ivasm
    (:pretty-name "Ivory & FrameThrower Assembler/Disassembler"
     :default-pathname "SYS:IVASM;SRC;"
     :maintain-journals nil
     :patchable nil
     :distribute-sources t
     :distribute-binaries t)
  (:serial
    "package"
    "compat"
    "arch-protocol"
    "format-protocol"
    "ir"
    "assembler"
    "disassembler"
    (:module ivory ("arch;ivory;word"
                    "arch;ivory;opcodes"
                    "arch;ivory;alpha-axp"
                    "arch;ivory;codec"
                    "arch;ivory;macros"))
    (:module framethrower ("arch;framethrower;avp2910"
                           "arch;framethrower;xl8000"
                           "arch;framethrower;asq-asm"
                           "arch;framethrower;tms34082"
                           "arch;framethrower;tms34082-asm"
                           "arch;framethrower;backend"))
    (:module formats ("formats;raw-words"
                      "formats;ifep-prom"
                      "formats;ifep-fep"
                      "formats;ifep-flod"
                      "formats;ibin-codec"
                      "formats;ibin-fasl"
                      "formats;world-lod"))
    "cli"
    "genera-helper"))
