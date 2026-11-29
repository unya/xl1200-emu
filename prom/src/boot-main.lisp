;;;; SPDX-License-Identifier: MIT
;;;; boot-main.lisp — Device Selection, Interactive C/D Override & IFEP Kernel Handoff

(defproc boot-main (0 0)
  (push-n-nils (imm 2))
  (call-void fb-draw-progress (push-fixnum 0))
  (call-void console-putln (push-locative str-banner))

  ;; 1. Reset WD33C93A SCSI bus
  (merlin-led #x03)
  (call-void fb-draw-progress (push-fixnum 1))
  (call-void scsi-reset)

  ;; 2. Brief non-blocking poll on SCN68562 Ch.B RX for interactive 'C' (CD-ROM) or 'D' (Disk) override
  (gvar-store VMA-G-FORCE-BOOT (push-fixnum 0))
  (push-fixnum 256)
  (pop (lp 0))
(:label bm-poll)
  (call-val console-poll-key)
  (pop (lp 1))
  (push (lp 1))
  (zerop (sp-pop))
  (branch-false bm-got-key)
  (decrement (lp 0))
  (push (lp 0))
  (zerop (sp-pop))
  (branch-false bm-poll)
  (branch bm-select)

(:label bm-got-key)
  ;; 'C' (0x43) or 'c' (0x63) -> force CD-ROM
  (push (lp 1))
  (equal-number (imm #x43))
  (branch-true bm-force-cd)
  (push (lp 1))
  (equal-number (imm #x63))
  (branch-true bm-force-cd)
  ;; 'D' (0x44) or 'd' (0x64) -> force Disk
  (push (lp 1))
  (equal-number (imm #x44))
  (branch-true bm-force-disk)
  (push (lp 1))
  (equal-number (imm #x64))
  (branch-true bm-force-disk)
  (branch bm-select)

(:label bm-force-cd)
  (gvar-store VMA-G-FORCE-BOOT (push-fixnum 2))
  (branch bm-select)
(:label bm-force-disk)
  (gvar-store VMA-G-FORCE-BOOT (push-fixnum 1))

(:label bm-select)
  (gvar-get VMA-G-FORCE-BOOT)
  (equal-number (imm 2))
  (branch-true bm-try-cd)

  ;; Default / Disk-first path: probe FEP7: (Target 0)
  (call-void console-putln (push-locative str-probe-disk))
  (call-void fb-draw-progress (push-fixnum 2))
  (call-val fepfs-try-boot-target0)
  (zerop (sp-pop))
  (branch-false bm-handoff)

  ;; If forced Disk-only, fail cleanly
  (gvar-get VMA-G-FORCE-BOOT)
  (equal-number (imm 1))
  (branch-true bm-no-boot)

(:label bm-try-cd)
  ;; Fallback / CD-ROM path: probe CART11: (Target 4)
  (call-void console-putln (push-locative str-probe-cd))
  (call-void fb-draw-progress (push-fixnum 3))
  (call-val iso9660-try-boot-target4)
  (zerop (sp-pop))
  (branch-false bm-handoff)

(:label bm-no-boot)
  (call-void console-putln (push-locative str-no-boot))
  (ret-fixnum 0)

(:label bm-handoff)
  ;; Handoff to IFEP Kernel via (FUNCTION FEP-STARTUP) patched at 0xF8041002!
  (call-void console-putln (push-locative str-handoff))
  (call-void fb-draw-progress (push-fixnum 6))
  (merlin-led #x07)
  (gvar-get VMA-FCA-FEP-STARTUP) ; pushes DTP-COMPILED-FUNCTION entry word
  (start-call (sp-pop))
  (finish-call-n :effect 0)
  (ret-fixnum 0))

;;; =========================================================================
;;; Diagnostic String Constants (NUL-terminated packed LE 4-char/word)
;;; =========================================================================
(defstring str-banner     "XL1200 Clean-Room SCSI/CD-ROM Boot PROM v1.0")
(defstring str-probe-disk "PROM: probing FEP7: (SCSI Target 0)...")
(defstring str-load-disk  "PROM: loading IFEP kernel from FEP7:...")
(defstring str-probe-cd   "PROM: probing CART11: (SCSI Target 4)...")
(defstring str-load-cd    "PROM: loading IFEP kernel from CART11: (ISO-9660)...")
(defstring str-handoff    "PROM: cache=2, handing off to FEP-STARTUP...")
(defstring str-no-boot    "PROM: ERROR - no bootable FEP7: disk or CART11: CD-ROM found.")

(defstring str-iso-sys    "SYS")
(defstring str-iso-ifep   "IFEP")
(defstring str-iso-bol    "I325_BOL.FEP")
(defstring str-iso-kern   "I328_KERNEL.FEP")
