;;;; SPDX-License-Identifier: MIT
;;;; hello-overlay.lisp — Clean-Room IFEP 328 Dynamic Overlay (.flod)
;;;;
;;;; Assembles via tools/ivasm/bin/ivasm into custom-diag.flod.
;;;; Inject onto an XL1200 FEPFS disk with ivory-fep-convert --inject, then at
;;;; "FEP Command:" run:
;;;;   Scan FEP7:>custom-diag.flod.1
;;;;   Show Emulator Info

(module :arch :ivory-rev4
        :format :ifep-flod
        :meta (:version 1
               :header-pad (0 0)
               :kernel-uid "5c3931aef3e75a93"
               :commands ((:name "Show Emulator Info"
                           :doc "Show clean-room XL1200 hardware, cache, and boot diagnostics"
                           :entry cmd-show-emu-info)))

  (section :vma #xF8001100 :name :overlay-0
    (:include "ifep328-sdk.lisp")

    ;; =======================================================================
    ;; Command: "Show Emulator Info"
    ;; =======================================================================
    ;; Standard Ivory compiled-function header (2 words preceding entry VMA)
    (word :cdr :next :dtp :header-i :data #x00040000)
    (word :cdr :nil  :dtp :compiled-function :data cmd-show-emu-info)

  (:label cmd-show-emu-info)
    (:word :cdr :jump :even (entry-rest-accepted 3) :odd (car (fp 3)))
    (:word :cdr :jump :even (zerop (imm 1)) :odd (no-op)) ; entry+1: push NIL as empty &rest list in LP+0
    ;; entry+2: FP+2 = command message selector; LP+0 = valid &rest args list (NIL or DTP-LIST).
    ;; Dispatch :EXECUTE (#xF900018C) locally; delegate metadata/parse messages to kernel.
    (push (fp 2))
    (word :cdr :jump :dtp :symbol :data IFEP328-SYM-EXECUTE)
    (eq (sp-pop))
    (branch-false cmd-default-dispatch)

    ;; Print live hardware & boot diagnostics via authentic IFEP 328 FORMAT (#xF8016448):
    ;;   arg0: T (*terminal-io*)
    ;;   arg1: uncompressed Ivory DTP-STRING format control string
    ;;   arg2: IFEP kernel version (from 0xF8041000)
    ;;   arg3: Merlin-II Cache Control register (from PMA 0x0A000004)
    ;;   arg4: Boot device unit (bits 31..27 of BOOT-FEP-KERNEL-DPN at *BOOT-SPY-BLOCK-ADDRESS* + 0x35)
    ;;   arg5: Boot DPN / LBA   (bits 26..0  of BOOT-FEP-KERNEL-DPN at *BOOT-SPY-BLOCK-ADDRESS* + 0x35)
    (call-indirect IFEP328-FN-FORMAT)
    (zerop (imm 0)) ; pushes T
    (word :cdr :jump :dtp :string :data str-emu-info)
    (gvar-get IFEP328-VAR-KERNEL-VERSION)
    (pma-read PMA-MERLIN-CACHE-CTRL)
    (gvar-get IFEP328-BOOT-SPY-BLOCK-PTR)
    (push-fixnum IFEP328-BOOT-DPN-OFFSET)
    (pointer-plus (sp-pop))
    (memory-read (imm #x2C0))
    (ldb (byte 5 27))
    (gvar-get IFEP328-BOOT-SPY-BLOCK-PTR)
    (push-fixnum IFEP328-BOOT-DPN-OFFSET)
    (pointer-plus (sp-pop))
    (memory-read (imm #x2C0))
    (ldb (byte 27 0))
    (finish-call-n :effect 6)

    ;; Print second line with Merlin-II Video Control and clean-room PROM attribution
    (call-indirect IFEP328-FN-FORMAT)
    (zerop (imm 0)) ; pushes T
    (word :cdr :jump :dtp :string :data str-emu-detail)
    (pma-read PMA-MERLIN-VIDEO-CTRL)
    (pma-read PMA-MERLIN-LED)
    (finish-call-n :effect 4)

    ;; Return NIL cleanly to FEP Command:
    (return-single :constant-nil)

  (:label cmd-default-dispatch)
    ;; Delegate :PARSE-ARGUMENTS, :DOCUMENTATION, etc. to IFEP 328 default handler
    (call-indirect IFEP328-FN-DEFAULT-CMD)
    (push (fp 2))
    (push (lp 0))
    (finish-call-n-apply (imm #x203)) ; :return, apply nargs=2

    ;; =======================================================================
    ;; Embedded Uncompressed Ivory DTP-STRING Constants
    ;; =======================================================================
    (def-ivory-string str-emu-info
      "~&XL1200 Clean-Room Emulator Overlay: IFEP ~D, Merlin-II Cache=~D, Boot Unit=~D DPN=~D~%")
    (def-ivory-string str-emu-detail
      "~&  Merlin-II VideoCtrl=~D LEDs=0x~X (assembled with portable CL ivasm)~%")
  )
)
