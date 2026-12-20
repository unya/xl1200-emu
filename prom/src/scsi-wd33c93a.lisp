;;;; SPDX-License-Identifier: MIT
;;;; scsi-wd33c93a.lisp — WD33C93A SCSI-Only Driver & 32 KiB IO0 SRAM DMA Ring
;;;;
;;;; Register map:
;;;;   0x44015000         : Merlin SCSI Control (<0>=INHIBIT_RESET active low, <3>=BUS_RST, 0xB7=idle, 0x37=DMA read)
;;;;   0x44017800..19     : WD33C93A write registers (00=OWN_ID, 01=CTRL, 02=TIMEOUT, 03..0E=CDB, 10=PHASE, 12..14=XFER, 15=DEST, 16=SRC, 18=CMD)
;;;;   0x44017900..1F     : WD33C93A read registers  (0F=SCSI_STAT, 17=INT_STAT, 1F=AUX_STAT, accessed via two-step io-read)
;;;;   0x4401A000         : START_WRAP = (7<<3)|5 = 0x3D -> 32 KiB ring at 0x40005000..0x40006FFF
;;;;   0x4401B800         : DMA_COUNTER = 0

;;; (io-read pma) — two-step polled read of an 8-bit I/O board register (WD33C93, DUSCC, AM9517).
;;; Writing the register's read PMA starts the polled cycle; reading back yields DTP-FIXNUM
;;; once the byte is latched (per Genera's READ-WD33C93-REGISTER in merlin-scsi-hardware.lisp).
;;; Args: fp2=pma (DTP-PHYSICAL-ADDRESS)
;;; Locals: lp0=word read
(defproc io-read (1 1)
  (push-n-nils (imm 1))
  (push (fp 2))
  (push-fixnum 0)
  (memory-write (sp-pop))
(:label ior-wait)
  (push (fp 2))
  (memory-read (imm #x2C0))
  (pop (lp 0))
  (tag (lp 0))
  (ldb (byte 6 0))
  (equal-number (imm 8)) ; DTP-FIXNUM
  (branch-false ior-wait)
  (push (lp 0))
  (ldb (byte 8 0))
  (ret-tos))

;;; (scsi-wait-int) — poll AUX_STATUS (0x4401791F) bit 7 until INT set, then return STATUS (0x44017917).
;;; Returns -1 on timeout (2,000,000 polls for slow physical disks/CD-ROMs).
(defproc scsi-wait-int (0 0)
  (push-n-nils (imm 1))
  (push-fixnum 2000000)
  (pop (lp 0))
(:label swi-loop)
  (call-val io-read (push-pma PMA-WD-AUX-STATUS))
  (ldb (byte 1 7)) ; bit 7 = WD_AUX_INT (0x80)
  (zerop (sp-pop))
  (branch-false swi-got)
  (decrement (lp 0))
  (push (lp 0))
  (zerop (sp-pop))
  (branch-false swi-loop)
  (ret-fixnum -1)
(:label swi-got)
  (call-val io-read (push-pma PMA-WD-STATUS))
  (ldb (byte 8 0))
  (ret-tos))

;;; (scsi-drain-disconnect) — drain optional follow-up WD_STAT_DISCONNECT (0x85) IRQ
(defproc scsi-drain-disconnect (0 0)
  (push-n-nils (imm 1))
  (push-fixnum 512)
  (pop (lp 0))
(:label sdd-loop)
  (call-val io-read (push-pma PMA-WD-AUX-STATUS))
  (ldb (byte 1 7))
  (zerop (sp-pop))
  (branch-false sdd-clear)
  (decrement (lp 0))
  (push (lp 0))
  (zerop (sp-pop))
  (branch-false sdd-loop)
  (ret-fixnum 0)
(:label sdd-clear)
  (call-val io-read (push-pma PMA-WD-STATUS))
  (pop (lp 0))
  (ret-fixnum 0))

;;; (scsi-reset) — reset WD33C93 and SCSI bus per IFEP RESET-WD33C93-CONTROLLER-INTERNAL:
;;; pulse SCSI_CTRL (0x8F -> 0x86 -> 0xB7), drain stale status, set OWN_ID=0x87 (ID 7 + clk div),
;;; issue WD_CMD_RESET=0x00, wait INT, then configure TIMEOUT=0x40, SOURCE_ID=0x00, CONTROL=0x80.
(defproc scsi-reset (0 0)
  (pma-write PMA-SCSI-CTRL #x8F)
  (pma-write PMA-SCSI-CTRL #x86)
  (pma-write PMA-SCSI-CTRL #xB7)
  (call-void io-read (push-pma PMA-WD-AUX-STATUS))
  (call-void io-read (push-pma PMA-WD-STATUS))
  (pma-write PMA-WD-OWN-ID #x87)
  (pma-write PMA-WD-COMMAND #x00) ; WD_CMD_RESET
  (call-void scsi-wait-int)
  (pma-write PMA-WD-TIMEOUT #x40)
  (pma-write PMA-WD-SOURCE-ID #x00)
  (pma-write PMA-WD-CONTROL #x80) ; DMA mode enabled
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

  ;; Check for 0x49 (authentic WD33C93 paused Data-In at CMD_PHASE=0x46) or legacy 0x19
  (push (lp 3))
  (equal-number (imm #x49))
  (branch-true sedr-cont-chunk)
  (push (lp 3))
  (equal-number (imm #x19))
  (branch-false sedr-check-done)
(:label sedr-cont-chunk)
  ;; Copy chunk words from 0x40005000 into cur-dst
  (push (lp 2))
  (add (imm 3))
  (ldb (byte 30 2)) ; words = (chunk + 3) >> 2
  (pop (lp 3))
  (call-void scsi-copy-sram-words (push (lp 1)) (push (lp 3)))
  ;; Advance cur-dst, decrement rem-bytes, and set CMD_PHASE=0x45 to resume Data-In
  (push (lp 1))
  (push (lp 3))
  (32-bit-plus (sp-pop))
  (pop (lp 1))
  (push (lp 0))
  (push (lp 2))
  (sub (sp-pop))
  (pop (lp 0))
  (pma-write PMA-WD-CMD-PHASE #x45)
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
  (call-val io-read (push-pma PMA-WD-TARGET-LUN-RD))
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
;;; A drive answers its first command after reset or disc swap with CHECK CONDITION
;;; (Unit Attention): clear it with REQUEST SENSE and retry READ CAPACITY(10) once.
(defproc scsi-read-capacity (2 2)
  (call-void scsi-clear-cdb)
  (pma-write #x44017803 #x25) ; READ CAPACITY(10)
  (call-val scsi-exec-dma-read (push (fp 2)) (push-fixnum 8) (push (fp 3)))
  (zerop (sp-pop))
  (branch-true src-again)
  (ret-fixnum 1)
(:label src-again)
  (call-void scsi-request-sense (push (fp 2)) (push (fp 3)))
  (call-void scsi-clear-cdb)
  (pma-write #x44017803 #x25)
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

;;; (scsi-copy-to-sram src-vma nwords) — copy NWORDS u32 fixnums from SRC-VMA to 0x40005000
;;; Args: fp2=src-vma (fixnum), fp3=nwords (fixnum)
;;; Locals: lp0=src-loc, lp1=dst-pma, lp2=rem
(defproc scsi-copy-to-sram (2 2)
  (push-n-nils (imm 3))
  (push-locative 0)
  (push (fp 2))
  (pointer-plus (sp-pop))
  (pop (lp 0))
  (push-pma PMA-SCSI-SRAM-BASE)
  (pop (lp 1))
  (push (fp 3))
  (pop (lp 2))
(:label scts-loop)
  (push (lp 2))
  (zerop (sp-pop))
  (branch-true scts-done)
  (push (lp 1))
  (push (lp 0))
  (memory-read (imm #x2C0))
  (memory-write (sp-pop))
  (pointer-increment (lp 0))
  (pointer-increment (lp 1))
  (decrement (lp 2))
  (branch scts-loop)
(:label scts-done)
  (ret-fixnum 0))

;;; (scsi-write-block target lba src-vma) — write one 1,280-byte sector via CDB 0x2A WRITE(10)
;;; Uses I/O SRAM 0x40005000 with DMA_TRANSMIT=1 (SCSI_CTRL = 0x77).
;;; Args: fp2=target (0..6), fp3=lba, fp4=src-vma (fixnum)
;;; Locals: lp0=status
;;; Returns: 1 on GOOD completion, 0 on error or timeout.
(defproc scsi-write-block (3 3)
  (push-n-nils (imm 1))
  ;; 1. Copy 320 u32 words (1,280 bytes) into SCSI DMA SRAM 0x40005000
  (call-void scsi-copy-to-sram (push (fp 4)) (push-fixnum 320))

  ;; 2. Build 10-byte WRITE(10) CDB (opcode 0x2A, 1 block)
  (call-void scsi-clear-cdb)
  (pma-write #x44017803 #x2A) ; WRITE(10)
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
  (pma-write #x4401780A 0)
  (pma-write #x4401780B 1)

  ;; 3. Arm WD33C93A + Merlin DMA in transmit mode (0x77: DMA_DIS=0, DMA_TX=1)
  (pma-write PMA-WD-CMD-PHASE 0)
  (push-pma PMA-WD-DEST-ID)
  (push (fp 2))
  (ldb (byte 3 0))
  (memory-write (sp-pop))
  (pma-write PMA-WD-TARGET-LUN 0)
  (pma-write PMA-WD-CONTROL #x80)
  (call-void scsi-program-xfer-cnt (push-fixnum 1280))
  (pma-write PMA-SCSI-START-WRAP #x3D)
  (pma-write PMA-SCSI-DMA-COUNTER 0)
  (pma-write PMA-SCSI-CTRL #x77) ; DMA write enabled (DMA_DIS=0, TX=1)
  (pma-write PMA-WD-COMMAND #x09) ; WD_CMD_SELECT_NO_ATN_AND_XFER

  ;; 4. Wait for completion interrupt
  (call-val scsi-wait-int)
  (pop (lp 0))
  (pma-write PMA-SCSI-CTRL #xB7) ; disable DMA
  (push (lp 0))
  (equal-number (imm #x16)) ; WD_STAT_SELECT_XFER_OK
  (branch-false swb-fail)

  (call-void scsi-drain-disconnect)
  (call-val io-read (push-pma PMA-WD-TARGET-LUN-RD))
  (ldb (byte 8 0))
  (zerop (sp-pop))
  (branch-false swb-fail)
  (ret-fixnum 1)

(:label swb-fail)
  (call-void scsi-drain-disconnect)
  (ret-fixnum 0))
