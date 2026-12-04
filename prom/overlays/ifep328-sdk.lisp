;;;; SPDX-License-Identifier: MIT
;;;; ifep328-sdk.lisp — Clean-Room IFEP 328 Resident ABI & Hardware Definitions for .flod Overlays
;;;;
;;;; Derived strictly via clean-room live inspection of IFEP 328 running on XL1200
;;;; and verified against docs/fep-internals-and-overlays.md.

;;; =========================================================================
;;; IFEP 328 Overlay Container & Memory Map Constants
;;; =========================================================================
;;; Kernel Build UID for i328-kernel.fep (8 bytes): "5c3931aef3e75a93"
(defconst IFEP328-OVERLAY-BASE       #xF8001100) ; Standard dynamic overlay load window
(defconst IFEP328-VAR-STRING-POOL    #xF800C099) ; Overlay compressed-string table pointer
(defconst IFEP328-VAR-TERMINAL-IO    #xF800C088) ; *terminal-io* stream object
(defconst IFEP328-BOOT-SPY-BLOCK-PTR #xFFFE0007) ; *BOOT-SPY-BLOCK-ADDRESS* in Wired Boot Comm Area
(defconst IFEP328-BOOT-DPN-OFFSET    #x35)       ; BOOT-FEP-KERNEL-DPN offset within Boot Spy Block
(defconst IFEP328-VAR-KERNEL-VERSION #xF8041000) ; FEP-COMMUNICATION-AREA kernel version (328)
(defconst IFEP328-VAR-FEP-STARTUP    #xF8041002) ; (FUNCTION FEP-STARTUP) entry cell
(defconst IFEP328-NIL-ADDR           #xF8041200) ; Canonical Zone 31 NIL symbol address

;;; =========================================================================
;;; IFEP 328 Resident Kernel Service Indirect Function Cells (CALL-INDIRECT)
;;; =========================================================================
;;; Command message selector passed in FP+2 when invoking an overlay command:
(defconst IFEP328-SYM-EXECUTE        #xF900018C) ; :EXECUTE selector symbol

;;; Resident default command message handler (handles :PARSE-ARGUMENTS, :DOCUMENTATION, etc.)
;;; Call via (call-indirect IFEP328-FN-DEFAULT-CMD) + (push (fp 2)) + (push (lp 0))
;;;          + (finish-call-n-apply (imm #x203))
(defconst IFEP328-FN-DEFAULT-CMD     #xF80130BA)

;;; Resident FORMAT entry cell:
;;;   (FORMAT stream control-string &rest args)
;;;   - stream: T (via (zerop (imm 0))) writes to *terminal-io*
;;;   - control-string: standard uncompressed Ivory DTP-STRING (tag 0o27, header #x50000000|len)
;;;     or IFEP compressed DTP-STRING-INSTANCE (tag 0o23)
;;;   - Supports standard directives (~&, ~%, ~D, ~X, ~A, ~S, ~~)
(defconst IFEP328-FN-FORMAT          #xF8016448)

;;; Resident zero-argument validator helper
(defconst IFEP328-FN-CHECK-NO-ARGS   #xF80157F5)

;;; Resident string-length helper (handles DTP-STRING and DTP-STRING-INSTANCE)
(defconst IFEP328-FN-STRING-LENGTH   #xF8015C68)

;;; =========================================================================
;;; Merlin-II Hardware Diagnostic Physical Addresses (PMA)
;;; =========================================================================
(defconst PMA-MERLIN-LED             #x0A000000) ; Diagnostic hex LEDs
(defconst PMA-MERLIN-CACHE-CTRL      #x0A000004) ; Cache Control (2 = enabled)
(defconst PMA-MERLIN-VIDEO-CTRL      #x4402C000) ; Video Control (2 = BOW enabled)
