;;;; SPDX-License-Identifier: MIT
;;;; boot-main.lisp — 3-Second Interruptible Boot Prompt, SCSI 0..6 Scan,
;;;;                  Interactive Boot Device Menu & IFEP Kernel Handoff

;;; (scan-tbl-get tid off) — read word OFF (0..3) of target TID (0..6) in VMA-SCSI-SCAN-TBL
(defproc scan-tbl-get (2 2)
  (push-locative VMA-SCSI-SCAN-TBL)
  (push (fp 2))
  (push-fixnum 4)
  (multiply (sp-pop))
  (push (fp 3))
  (add (sp-pop))
  (pointer-plus (sp-pop))
  (memory-read (imm #x2C0))
  (ret-tos))

;;; (scan-tbl-set tid off val) — write word OFF (0..3) of target TID (0..6) in VMA-SCSI-SCAN-TBL
(defproc scan-tbl-set (3 3)
  (push-locative VMA-SCSI-SCAN-TBL)
  (push (fp 2))
  (push-fixnum 4)
  (multiply (sp-pop))
  (push (fp 3))
  (add (sp-pop))
  (pointer-plus (sp-pop))
  (push (fp 4))
  (memory-write (sp-pop))
  (ret-fixnum 0))

;;; (scan-target tid) — probe one SCSI target (0..6) and record its bootable media in
;;; VMA-SCSI-SCAN-TBL: 1 = FEPFS disk (dpn), 2 = ISO-9660 CD-ROM (lba), 0 = none. Returns kind.
;;; Locals: lp0=boot location (dpn or lba)
(defproc scan-target (1 1)
  (push-n-nils (imm 1))
  (call-void scan-tbl-set (push (fp 2)) (push-fixnum 0) (push-fixnum 0))
  (call-void scan-tbl-set (push (fp 2)) (push-fixnum 1) (push-fixnum 0))
  ;; 1. Try FEPFS hard disk probe
  (call-val fepfs-probe-target (push (fp 2)))
  (pop (lp 0))
  (push (lp 0))
  (zerop (sp-pop))
  (branch-true stg-try-cd)
  (call-void scan-tbl-set (push (fp 2)) (push-fixnum 0) (push-fixnum 1))
  (call-void scan-tbl-set (push (fp 2)) (push-fixnum 1) (push (lp 0)))
  (ret-fixnum 1)
(:label stg-try-cd)
  ;; 2. Try ISO-9660 CD-ROM probe
  (call-val iso9660-probe-target (push (fp 2)))
  (pop (lp 0))
  (push (lp 0))
  (zerop (sp-pop))
  (branch-true stg-none)
  (call-void scan-tbl-set (push (fp 2)) (push-fixnum 0) (push-fixnum 2))
  (call-void scan-tbl-set (push (fp 2)) (push-fixnum 1) (push (lp 0)))
  (ret-fixnum 2)
(:label stg-none)
  (ret-fixnum 0))

;;; (scsi-scan-all) — probe SCSI targets 0..6 for bootable FEPFS disks and ISO-9660 CD-ROMs
;;; Populates VMA-SCSI-SCAN-TBL (kind: 0=none, 1=FEPFS disk, 2=ISO-9660 CD-ROM; word 1=dpn/lba),
;;; sets VMA-G-ELIGIBLE-CNT and VMA-G-DEFAULT-TID (255 if none), returns eligible count.
;;; Locals: lp0=tid, lp1=loc, lp2=cnt
(defproc scsi-scan-all (0 0)
  (push-n-nils (imm 3))
  (push-fixnum 0)
  (pop (lp 2)) ; cnt = 0
  (gvar-store VMA-G-ELIGIBLE-CNT (push-fixnum 0))
  (gvar-store VMA-G-DEFAULT-TID (push-fixnum 255))

  (push-fixnum 0)
  (pop (lp 0)) ; tid = 0..6
(:label ssa-loop)
  (push (lp 0))
  (lessp (imm 7))
  (branch-false ssa-pick-def)

  (call-val scan-target (push (lp 0)))
  (zerop (sp-pop))
  (branch-true ssa-next)
  (increment (lp 2))

(:label ssa-next)
  (increment (lp 0))
  (branch ssa-loop)

(:label ssa-pick-def)
  (gvar-store VMA-G-ELIGIBLE-CNT (push (lp 2)))
  ;; Priority 1: Target 0 FEPFS disk (FEP7:)
  (call-val scan-tbl-get (push-fixnum 0) (push-fixnum 0))
  (equal-number (imm 1))
  (branch-false ssa-any-disk)
  (gvar-store VMA-G-DEFAULT-TID (push-fixnum 0))
  (branch ssa-done)

(:label ssa-any-disk)
  ;; Priority 2: First bootable FEPFS disk on SCSI 0..6
  (push-fixnum 0)
  (pop (lp 0))
(:label ssa-disk-loop)
  (push (lp 0))
  (lessp (imm 7))
  (branch-false ssa-cd4)
  (call-val scan-tbl-get (push (lp 0)) (push-fixnum 0))
  (equal-number (imm 1))
  (branch-false ssa-disk-next)
  (gvar-store VMA-G-DEFAULT-TID (push (lp 0)))
  (branch ssa-done)
(:label ssa-disk-next)
  (increment (lp 0))
  (branch ssa-disk-loop)

(:label ssa-cd4)
  ;; Priority 3: Target 4 ISO-9660 CD-ROM (CART11:)
  (call-val scan-tbl-get (push-fixnum 4) (push-fixnum 0))
  (equal-number (imm 2))
  (branch-false ssa-any-cd)
  (gvar-store VMA-G-DEFAULT-TID (push-fixnum 4))
  (branch ssa-done)

(:label ssa-any-cd)
  ;; Priority 4: First bootable ISO-9660 CD-ROM on SCSI 0..6
  (push-fixnum 0)
  (pop (lp 0))
(:label ssa-cd-loop)
  (push (lp 0))
  (lessp (imm 7))
  (branch-false ssa-done)
  (call-val scan-tbl-get (push (lp 0)) (push-fixnum 0))
  (equal-number (imm 2))
  (branch-false ssa-cd-next)
  (gvar-store VMA-G-DEFAULT-TID (push (lp 0)))
  (branch ssa-done)
(:label ssa-cd-next)
  (increment (lp 0))
  (branch ssa-cd-loop)

(:label ssa-done)
  (push (lp 2))
  (ret-tos))

;;; (print-eligible-devices) — list every detected bootable SCSI device on framebuffer + serial
;;; Locals: lp0=tid, lp1=kind, lp2=loc
(defproc print-eligible-devices (0 0)
  (push-n-nils (imm 3))
  (call-void console-putln (push-locative str-menu-hdr))
  (push-fixnum 0)
  (pop (lp 0))
(:label ped-loop)
  (push (lp 0))
  (lessp (imm 7))
  (branch-false ped-done)
  (call-val scan-tbl-get (push (lp 0)) (push-fixnum 0))
  (pop (lp 1))
  (push (lp 1))
  (zerop (sp-pop))
  (branch-true ped-next)

  (call-val scan-tbl-get (push (lp 0)) (push-fixnum 1))
  (pop (lp 2))

  ;; Print "  [<tid>] SCSI ID <tid> -> "
  (call-void console-puts (push-locative str-item-lbr))
  (call-void console-put-uint (push (lp 0)))
  (call-void console-puts (push-locative str-item-mid))
  (call-void console-put-uint (push (lp 0)))
  (call-void console-puts (push-locative str-item-arr))

  (push (lp 1))
  (equal-number (imm 1))
  (branch-false ped-cd)

  ;; Disk: "FEP<7+tid>:   (FEPFS Disk, dpn=<loc>)"
  (call-void console-puts (push-locative str-dev-fep))
  (call-compiled-even console-put-uint)
  (push (lp 0))
  (add (imm 7))
  (finish-call-n :effect 1)
  (call-void console-puts (push-locative str-dev-disk))
  (call-void console-put-uint (push (lp 2)))
  (call-void console-puts (push-locative str-rparen))
  (branch ped-def-chk)

(:label ped-cd)
  ;; CD-ROM: "CART<7+tid>: (ISO-9660 CD-ROM, lba=<loc>)"
  (call-void console-puts (push-locative str-dev-cart))
  (call-compiled-even console-put-uint)
  (push (lp 0))
  (add (imm 7))
  (finish-call-n :effect 1)
  (call-void console-puts (push-locative str-dev-cd))
  (call-void console-put-uint (push (lp 2)))
  (call-void console-puts (push-locative str-rparen))

(:label ped-def-chk)
  (push (lp 0))
  (gvar-get VMA-G-DEFAULT-TID)
  (equal-number (sp-pop))
  (branch-false ped-eol)
  (call-void console-puts (push-locative str-def-tag))

(:label ped-eol)
  (call-void console-putc (push-fixnum 13))
  (call-void console-putc (push-fixnum 10))

(:label ped-next)
  (increment (lp 0))
  (branch ped-loop)

(:label ped-done)
  (ret-fixnum 0))

;;; (wait-interrupt-3s) — 3-second countdown using IVORY_REG_MICROSECOND_CLOCK (#o47)
;;; Polls both XL1200 SLB Keyboard (DUSCC Ch.A) and Serial Ch.B.
;;; Returns 1 if interrupted by any keypress, 0 if 3-second timeout expired.
;;; Locals: lp0=t0, lp1=stage(0..2), lp2=elapsed
(defproc wait-interrupt-3s (0 0)
  (push-n-nils (imm 3))
  (call-void console-puts (push-locative str-prompt-3s))
  (call-void console-puts (push-locative str-cnt-3))
  (call-val read-us-clock)
  (pop (lp 0))
  (push-fixnum 0)
  (pop (lp 1))

(:label wi-loop)
  (call-val console-poll-key)
  (zerop (sp-pop))
  (branch-false wi-interrupted)

  (call-val read-us-clock)
  (push (lp 0))
  (32-bit-difference (sp-pop))
  (pop (lp 2))

  ;; Check 3.0s timeout (3,000,000 us = 0x2DC6C0)
  (push (lp 2))
  (push-fixnum #x2DC6C0)
  (lessp (sp-pop))
  (branch-false wi-timeout)

  ;; Check 2.0s mark (2,000,000 us = 0x1E8480)
  (push (lp 1))
  (lessp (imm 2))
  (branch-false wi-loop)
  (push (lp 2))
  (push-fixnum #x1E8480)
  (lessp (sp-pop))
  (branch-true wi-chk-1s)
  (push-fixnum 2)
  (pop (lp 1))
  (call-void console-puts (push-locative str-cnt-1))
  (branch wi-loop)

(:label wi-chk-1s)
  ;; Check 1.0s mark (1,000,000 us = 0x0F4240)
  (push (lp 1))
  (zerop (sp-pop))
  (branch-false wi-loop)
  (push (lp 2))
  (push-fixnum #x0F4240)
  (lessp (sp-pop))
  (branch-true wi-loop)
  (push-fixnum 1)
  (pop (lp 1))
  (call-void console-puts (push-locative str-cnt-2))
  (branch wi-loop)

(:label wi-interrupted)
  (call-void console-putc (push-fixnum 13))
  (call-void console-putc (push-fixnum 10))
  (ret-fixnum 1)

(:label wi-timeout)
  (call-void console-putc (push-fixnum 13))
  (call-void console-putc (push-fixnum 10))
  (ret-fixnum 0))

;;; (select-boot-target-interactive) — display eligible devices and read target ID 0..6 or Enter
;;; Returns selected eligible SCSI target ID (0..6).
;;; Locals: lp0=key, lp1=chosen
(defproc select-boot-target-interactive (0 0)
  (push-n-nils (imm 2))
  (call-void print-eligible-devices)
  (call-void console-puts (push-locative str-sel-pfx))
  (call-compiled-even console-put-uint)
  (gvar-get VMA-G-DEFAULT-TID)
  (finish-call-n :effect 1)
  (call-void console-puts (push-locative str-sel-sfx))

(:label sbt-wait)
  (call-val console-poll-key)
  (pop (lp 0))
  (push (lp 0))
  (zerop (sp-pop))
  (branch-true sbt-wait)

  ;; Enter (13/10) or Escape (27) -> default target
  (push (lp 0))
  (equal-number (imm 13))
  (branch-true sbt-default)
  (push (lp 0))
  (equal-number (imm 10))
  (branch-true sbt-default)
  (push (lp 0))
  (equal-number (imm 27))
  (branch-true sbt-default)

  ;; Digit '0'..'6' (48..54)
  (push (lp 0))
  (lessp (imm 48))
  (branch-true sbt-wait)
  (push (lp 0))
  (greaterp (imm 54))
  (branch-true sbt-wait)

  (push (lp 0))
  (sub (imm 48))
  (pop (lp 1))
  (call-void console-putc (push (lp 0)))
  (call-void console-putc (push-fixnum 13))
  (call-void console-putc (push-fixnum 10))

  ;; Verify chosen target is eligible (kind != 0); if empty during initial scan, re-probe
  ;; in case a CD-ROM was inserted or a disk spun up since power-on.
  (call-val scan-tbl-get (push (lp 1)) (push-fixnum 0))
  (zerop (sp-pop))
  (branch-false sbt-ok)
  (call-val scan-target (push (lp 1)))
  (zerop (sp-pop))
  (branch-false sbt-ok)

  (call-void console-puts (push-locative str-not-elig-pfx))
  (call-void console-put-uint (push (lp 1)))
  (call-void console-puts (push-locative str-not-elig-sfx))
  (branch sbt-wait)

(:label sbt-default)
  (gvar-get VMA-G-DEFAULT-TID)
  (pop (lp 1))
  (call-void console-put-uint (push (lp 1)))
  (call-void console-putc (push-fixnum 13))
  (call-void console-putc (push-fixnum 10))

(:label sbt-ok)
  (push (lp 1))
  (ret-tos))

;;; (boot-selected-target tid) — boot FEPFS disk or ISO-9660 CD-ROM at SCSI target TID (0..6)
;;; Locals: lp0=kind, lp1=loc
(defproc boot-selected-target (1 1)
  (push-n-nils (imm 2))
  (call-val scan-tbl-get (push (fp 2)) (push-fixnum 0))
  (pop (lp 0))
  (call-val scan-tbl-get (push (fp 2)) (push-fixnum 1))
  (pop (lp 1))
  (push (lp 0))
  (equal-number (imm 1))
  (branch-false bst-chk-cd)
  (call-val fepfs-boot-target (push (fp 2)) (push (lp 1)))
  (ret-tos)
(:label bst-chk-cd)
  (push (lp 0))
  (equal-number (imm 2))
  (branch-false bst-fail)
  (call-val iso9660-boot-target (push (fp 2)) (push (lp 1)))
  (ret-tos)
(:label bst-fail)
  (ret-fixnum 0))

;;; (boot-main) — top-level boot orchestrator
;;; Locals: lp0=interrupted, lp1=chosen-tid
(defproc boot-main (0 0)
  (push-n-nils (imm 2))
  (call-void fb-draw-progress (push-fixnum 0))
  (call-void console-putln (push-locative str-banner))

  ;; 1. Reset WD33C93A SCSI bus
  (merlin-led #x03)
  (call-void fb-draw-progress (push-fixnum 1))
  (call-void scsi-reset)

  ;; 2. 3-second interruptible countdown prompt on framebuffer + serial
  (call-val wait-interrupt-3s)
  (pop (lp 0))

  ;; 3. Scan SCSI targets 0..6 for bootable FEPFS disks and ISO-9660 CD-ROMs
  (call-void console-putln (push-locative str-scanning))
  (call-void fb-draw-progress (push-fixnum 2))
  (call-val scsi-scan-all)
  (zerop (sp-pop))
  (branch-true bm-no-boot)

  ;; 4. Interactive device selection menu if interrupted, else auto-boot default
  (push (lp 0))
  (zerop (sp-pop))
  (branch-false bm-interactive)
  (gvar-get VMA-G-DEFAULT-TID)
  (pop (lp 1))
  (branch bm-do-boot)

(:label bm-interactive)
  (call-val select-boot-target-interactive)
  (pop (lp 1))

(:label bm-do-boot)
  (call-void fb-draw-progress (push-fixnum 3))
  (call-val boot-selected-target (push (lp 1)))
  (zerop (sp-pop))
  (branch-false bm-handoff)
  (call-void console-putln (push-locative str-boot-fail))
  (ret-fixnum 0)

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
;;; Diagnostic & Boot Menu String Constants (NUL-terminated packed LE 4-char/word)
;;; =========================================================================
(defstring str-banner        "XL1200 Clean-Room SCSI/CD-ROM Boot PROM v1.2")
(defstring str-prompt-3s     "Press any key within 3s to select SCSI boot device... ")
(defstring str-cnt-3         "3 ")
(defstring str-cnt-2         "2 ")
(defstring str-cnt-1         "1 ")
(defstring str-scanning      "PROM: scanning SCSI bus (IDs 0..6)...")
(defstring str-menu-hdr      "Eligible SCSI boot devices:")
(defstring str-item-lbr      "  [")
(defstring str-item-mid      "] SCSI ID ")
(defstring str-item-arr      " -> ")
(defstring str-dev-fep       "FEP")
(defstring str-dev-disk      ":   (FEPFS Disk, dpn=")
(defstring str-dev-cart      "CART")
(defstring str-dev-cd        ": (ISO-9660 CD-ROM, lba=")
(defstring str-rparen        ")")
(defstring str-def-tag       " [default]")
(defstring str-sel-pfx       "Select SCSI target ID [0-6] (Enter = default ID ")
(defstring str-sel-sfx       "): ")
(defstring str-not-elig-pfx  "  Target ")
(defstring str-not-elig-sfx  " has no bootable media; select [0-6] (Enter = default): ")
(defstring str-load-fep-pfx  "PROM: loading IFEP kernel from FEP")
(defstring str-load-disk-sfx ":...")
(defstring str-load-cart-pfx "PROM: loading IFEP kernel from CART")
(defstring str-load-cd-sfx   ": (ISO-9660)...")
(defstring str-handoff       "PROM: cache=2, handing off to FEP-STARTUP...")
(defstring str-no-boot       "PROM: ERROR - no bootable SCSI disk or CD-ROM found.")
(defstring str-boot-fail     "PROM: ERROR - failed to load IFEP kernel from selected target.")

(defstring str-iso-sys       "SYS")
(defstring str-iso-ifep      "IFEP")
(defstring str-iso-bol       "I325_BOL.FEP")
(defstring str-iso-kern      "I328_KERNEL.FEP")
