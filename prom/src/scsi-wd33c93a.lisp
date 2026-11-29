;;;; SPDX-License-Identifier: MIT
;;;; scsi-wd33c93a.lisp — WD33C93A SCSI-Only Driver & 32 KiB IO0 SRAM DMA Ring
;;;;
;;;; Verified register map (emu/src/scsi_wd33c93.c):
;;;;   0x44015000         : Merlin SCSI Control (0xB6=reset, 0xB7=idle, 0x37=DMA read)
;;;;   0x44017800..19     : WD33C93A write registers (01=CTRL, 03..0E=CDB, 10=PHASE, 12..14=XFER, 15=DEST, 18=CMD)
;;;;   0x44017900..1F     : WD33C93A read registers  (0F=SCSI_STAT, 17=INT_STAT, 1F=AUX_STAT)
;;;;   0x4401A000         : START_WRAP = (7<<3)|5 = 0x3D -> 32 KiB ring at 0x40005000..0x40006FFF
;;;;   0x4401B800         : DMA_COUNTER = 0

;;; (scsi-wait-int) — poll AUX_STATUS (0x4401791F) bit 7 until INT set, then return STATUS (0x44017917).
;;; Returns -1 on timeout.
(defproc scsi-wait-int (0 0)
  (push-n-nils (imm 1))
  (push-fixnum 200000)
  (pop (lp 0))
(:label swi-loop)
  (pma-read PMA-WD-AUX-STATUS)
  (ldb (byte 1 7)) ; bit 7 = WD_AUX_INT (0x80)
  (zerop (sp-pop))
  (branch-false swi-got)
  (decrement (lp 0))
  (push (lp 0))
  (zerop (sp-pop))
  (branch-false swi-loop)
  (ret-fixnum -1)
(:label swi-got)
  (pma-read PMA-WD-STATUS)
  (ldb (byte 8 0))
  (ret-tos))

;;; (scsi-drain-disconnect) — drain optional follow-up WD_STAT_DISCONNECT (0x85) IRQ
(defproc scsi-drain-disconnect (0 0)
  (push-n-nils (imm 1))
  (push-fixnum 512)
  (pop (lp 0))
(:label sdd-loop)
  (pma-read PMA-WD-AUX-STATUS)
  (ldb (byte 1 7))
  (zerop (sp-pop))
  (branch-false sdd-clear)
  (decrement (lp 0))
  (push (lp 0))
  (zerop (sp-pop))
  (branch-false sdd-loop)
  (ret-fixnum 0)
(:label sdd-clear)
  (pma-read PMA-WD-STATUS)
  (pop (lp 0))
  (ret-fixnum 0))

;;; (scsi-reset) — pulse WD33C93A reset via 0x44015000 (0xB6 -> 0xB7) and configure DMA mode
(defproc scsi-reset (0 0)
  (pma-write PMA-SCSI-CTRL #xB6) ; assert WD reset
  (pma-write PMA-SCSI-CTRL #xB7) ; release WD reset, DMA disabled
  (call-void scsi-wait-int)
  (pma-write PMA-WD-CONTROL #x80) ; DMA mode enabled
  (pma-write PMA-WD-TIMEOUT #x80)
  (pma-write PMA-SCSI-START-WRAP #x3D) ; seg 5..7 = 32 KiB at 0x40005000
  (ret-fixnum 0))

;;; (scsi-copy-sram-words dst-vma nwords) — copy NWORDS u32 fixnums from 0x40005000 to DST-VMA
;;; Args: fp2=dst-vma (fixnum), fp3=nwords (fixnum)
;;; Locals: lp0=src-pma, lp1=dst-loc, lp2=rem
(defproc scsi-copy-sram-words (2 2)
  (push-n-nils (imm 3))
  (push-pma PMA-SCSI-SRAM-BASE)
  (pop (lp 0))
  (push-locative 0)
  (push (fp 2))
  (pointer-plus (sp-pop))
  (pop (lp 1))
  (push (fp 3))
  (pop (lp 2))
(:label scsw-loop)
  (push (lp 2))
  (zerop (sp-pop))
  (branch-true scsw-done)
  (push (lp 1))
  (push (lp 0))
  (memory-read (imm #x2C0))
  (memory-write (sp-pop))
  (pointer-increment (lp 0))
  (pointer-increment (lp 1))
  (decrement (lp 2))
  (branch scsw-loop)
(:label scsw-done)
  (ret-fixnum 0))

;;; (scsi-program-xfer-cnt nbytes) — write 24-bit BE transfer count into WD_REG_XFER_CNT[2..0]
(defproc scsi-program-xfer-cnt (1 1)
  (push-pma PMA-WD-XFER-HI)
  (push (fp 2))
  (ldb (byte 8 16))
  (memory-write (sp-pop))
  (push-pma PMA-WD-XFER-MID)
  (push (fp 2))
  (ldb (byte 8 8))
  (memory-write (sp-pop))
  (push-pma PMA-WD-XFER-LO)
  (push (fp 2))
  (ldb (byte 8 0))
  (memory-write (sp-pop))
  (ret-fixnum 0))

;;; (scsi-exec-dma-read target total-bytes dst-vma) — execute programmed CDB with full multi-chunk >32KiB DMA!
;;; Args: fp2=target, fp3=total-bytes, fp4=dst-vma (fixnum, ignored if total-bytes==0)
;;; Locals: lp0=rem-bytes, lp1=cur-dst, lp2=chunk-bytes, lp3=status
;;; Returns: 1 on GOOD completion, 0 on timeout or error.
(defproc scsi-exec-dma-read (3 3)
  (push-n-nils (imm 4))
  (push (fp 3))
  (pop (lp 0)) ; rem-bytes
  (push (fp 4))
  (pop (lp 1)) ; cur-dst

  ;; Initial target, phase, control
  (pma-write PMA-WD-CMD-PHASE 0)
  (push-pma PMA-WD-DEST-ID)
  (push (fp 2))
  (ldb (byte 3 0))
  (memory-write (sp-pop))
  (pma-write PMA-WD-TARGET-LUN 0)
  (pma-write PMA-WD-CONTROL #x80)

(:label sedr-chunk)
  ;; chunk-bytes = min(rem-bytes, 32768)
  (push (lp 0))
  (push-fixnum 32768)
  (lessp (sp-pop))
  (branch-true sedr-use-rem)
  (push-fixnum 32768)
  (pop (lp 2))
  (branch sedr-arm)
(:label sedr-use-rem)
  (push (lp 0))
  (pop (lp 2))

(:label sedr-arm)
  (call-void scsi-program-xfer-cnt (push (lp 2)))
  (pma-write PMA-SCSI-START-WRAP #x3D)
  (pma-write PMA-SCSI-DMA-COUNTER 0)
  (pma-write PMA-SCSI-CTRL #x37) ; DMA read enabled (DMA_DIS=0, TX=0)
  (pma-write PMA-WD-COMMAND #x09) ; WD_CMD_SELECT_NO_ATN_AND_XFER

  (call-val scsi-wait-int)
  (pop (lp 3)) ; status

  ;; Check for 0x19 (WD_STAT_PAUSED_DATA_IN: >32 KiB multi-chunk continuation at Phase 0x45)
  (push (lp 3))
  (equal-number (imm #x19))
  (branch-false sedr-check-done)
  ;; Copy chunk words from 0x40005000 into cur-dst
  (push (lp 2))
  (add (imm 3))
  (ldb (byte 30 2)) ; words = (chunk + 3) >> 2
  (pop (lp 3))
  (call-void scsi-copy-sram-words (push (lp 1)) (push (lp 3)))
  ;; Advance cur-dst and decrement rem-bytes
  (push (lp 1))
  (push (lp 3))
  (32-bit-plus (sp-pop))
  (pop (lp 1))
  (push (lp 0))
  (push (lp 2))
  (sub (sp-pop))
  (pop (lp 0))
  (branch sedr-chunk)

(:label sedr-check-done)
  ;; Disable DMA & check for 0x16 (WD_STAT_SELECT_XFER_OK)
  (pma-write PMA-SCSI-CTRL #xB7)
  (push (lp 3))
  (equal-number (imm #x16))
  (branch-false sedr-fail)

  ;; Copy final chunk if chunk-bytes > 0
  (push (lp 2))
  (zerop (sp-pop))
  (branch-true sedr-after-copy)
  (push (lp 2))
  (add (imm 3))
  (ldb (byte 30 2))
  (pop (lp 3))
  (call-void scsi-copy-sram-words (push (lp 1)) (push (lp 3)))

(:label sedr-after-copy)
  ;; Drain follow-up disconnect 0x85 IRQ
  (call-void scsi-drain-disconnect)
  ;; Check SCSI target status byte (0x4401790F == 0 GOOD)
  (pma-read PMA-WD-TARGET-LUN-RD)
  (ldb (byte 8 0))
  (zerop (sp-pop))
  (branch-false sedr-fail)
  (ret-fixnum 1)

(:label sedr-fail)
  (pma-write PMA-SCSI-CTRL #xB7)
  (call-void scsi-drain-disconnect)
  (ret-fixnum 0))

;;; (scsi-clear-cdb) — zero CDB[0..11]
(defproc scsi-clear-cdb (0 0)
  (pma-write #x44017803 0)
  (pma-write #x44017804 0)
  (pma-write #x44017805 0)
  (pma-write #x44017806 0)
  (pma-write #x44017807 0)
  (pma-write #x44017808 0)
  (pma-write #x44017809 0)
  (pma-write #x4401780A 0)
  (pma-write #x4401780B 0)
  (pma-write #x4401780C 0)
  (pma-write #x4401780D 0)
  (pma-write #x4401780E 0)
  (ret-fixnum 0))

;;; (scsi-test-unit-ready target) -> 1 if ready, 0 otherwise
(defproc scsi-test-unit-ready (1 1)
  (call-void scsi-clear-cdb)
  (call-val scsi-exec-dma-read (push (fp 2)) (push-fixnum 0) (push-fixnum 0))
  (ret-tos))

;;; (scsi-request-sense target dst-vma) -> 1 on success (18 bytes)
(defproc scsi-request-sense (2 2)
  (call-void scsi-clear-cdb)
  (pma-write #x44017803 #x03) ; REQUEST SENSE
  (pma-write #x44017807 18)
  (call-val scsi-exec-dma-read (push (fp 2)) (push-fixnum 18) (push (fp 3)))
  (ret-tos))

;;; (scsi-inquiry target dst-vma) -> 1 on success (36 bytes written to dst-vma)
(defproc scsi-inquiry (2 2)
  (call-void scsi-clear-cdb)
  (pma-write #x44017803 #x12) ; INQUIRY
  (pma-write #x44017807 36)
  (call-val scsi-exec-dma-read (push (fp 2)) (push-fixnum 36) (push (fp 3)))
  (ret-tos))

;;; (scsi-read-capacity target dst-vma) -> 1 on success (8 bytes: last_lba BE, blksize BE)
(defproc scsi-read-capacity (2 2)
  (call-void scsi-clear-cdb)
  (pma-write #x44017803 #x25) ; READ CAPACITY(10)
  (call-val scsi-exec-dma-read (push (fp 2)) (push-fixnum 8) (push (fp 3)))
  (ret-tos))

;;; (scsi-read10 target lba nblocks total-bytes dst-vma) -> 1 on success
;;; Args: fp2=target, fp3=lba, fp4=nblocks, fp5=total-bytes, fp6=dst-vma
(defproc scsi-read10 (5 5)
  (call-void scsi-clear-cdb)
  (pma-write #x44017803 #x28) ; READ(10)
  ;; LBA big-endian in CDB[2..5] (0x44017805..08)
  (push-pma #x44017805)
  (push (fp 3))
  (ldb (byte 8 24))
  (memory-write (sp-pop))
  (push-pma #x44017806)
  (push (fp 3))
  (ldb (byte 8 16))
  (memory-write (sp-pop))
  (push-pma #x44017807)
  (push (fp 3))
  (ldb (byte 8 8))
  (memory-write (sp-pop))
  (push-pma #x44017808)
  (push (fp 3))
  (ldb (byte 8 0))
  (memory-write (sp-pop))
  ;; Transfer length (blocks) big-endian in CDB[7..8] (0x4401780A..0B)
  (push-pma #x4401780A)
  (push (fp 4))
  (ldb (byte 8 8))
  (memory-write (sp-pop))
  (push-pma #x4401780B)
  (push (fp 4))
  (ldb (byte 8 0))
  (memory-write (sp-pop))
  (call-val scsi-exec-dma-read (push (fp 2)) (push (fp 5)) (push (fp 6)))
  (ret-tos))
