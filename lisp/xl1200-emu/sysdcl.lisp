;;; -*- Mode: LISP; Syntax: Common-lisp; Package: USER; Base: 10 -*-
;;;
;;; SPDX-License-Identifier: MIT
;;;
;;; System definition for XL1200-Emu ("XL1200 Emulator Support").

(sct:defsystem xl1200-emu
    (:pretty-name "XL1200 Emulator Support"
     :default-pathname "SYS:XL1200-EMU;"
     :maintain-journals nil
     :patchable nil
     :distribute-sources t
     :distribute-binaries t)
  (:serial
    "pkgdcl"
    "pv-defs"
    "pv-wired"
    "ivpv"
    "pv-rpc"
    "pv-host-fs"
    "ivfb"
    "commands"))
