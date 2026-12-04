;;; -*- Mode: LISP; Syntax: Common-lisp; Package: XL1200-EMU; Base: 10 -*-
;;;
;;; SPDX-License-Identifier: MIT
;;;
;;; Command Processor commands for XL1200-EMU ("XL1200 Emulator Support").

(cp:define-command (com-show-emulator-status :name "Show Emulator Status"
                                             :command-table "Session")
    ()
  "Display status of XL1200 emulator paravirtual (IVPV) and VME devices."
  (emulator-status *standard-output*)
  (values))

(cp:define-command (com-set-emulator-idle-yield :name "Set Emulator Idle Yield"
                                                :command-table "Session"
                                                :provide-output-destination-keyword nil)
    ((enabled 'scl:boolean
              :prompt "Yes or No"
              :default (not *ivpv-idle-enabled*)
              :documentation "Whether to enable IVPV paravirtual idle yield.")
     &key
     (microseconds '((scl:null-or-type (integer 1 100000)))
                   :prompt "microseconds"
                   :default nil
                   :when enabled
                   :documentation
                   "Optional idle yield duration hint in microseconds (1..100000)."))
  "Enable or disable XL1200 emulator paravirtual idle yield."
  (if enabled
      (if (enable-idle-yield microseconds)
          (format t "~&IVPV idle yield enabled (~:D us hint).~%"
                  *ivpv-idle-yield-us*)
          (format t "~&IVPV board not detected; idle yield not enabled.~%"))
      (progn
        (disable-idle-yield)
        (format t "~&IVPV idle yield disabled.~%")))
  (values))
