;;;; SPDX-License-Identifier: MIT
;;;; fepfs-boot.lisp — Boot Path A: FEPFS SCSI Hard Disk (FEP7:, Target 0)
;;;;
;;;; Sequence:
;;;;   1. INQUIRY + READ CAPACITY on Target 0
;;;;   2. Read 1,280-byte sector 0 -> verify "LABL" magic (0x4C42414C LE)
;;;;   3. Extract fep_dpn (word 53) -> read FEPF file header at fep_dpn
;;;;   4. Flatten direct & indirect (FEPP, bit 24) extent table into VMA-EXTENT-TBL
;;;;   5. Stream pages via fep-load-and-verify-stream
;;;;   6. Write BOOT-FEP-KERNEL-DPN = (7 << 27) | fep_dpn to 0xF8040975

;;; (fepfs-append-extent dpn npages) — append (dpn, npages) pair to VMA-EXTENT-TBL
(defproc fepfs-append-extent (2 2)
  (push-n-nils (imm 1))
  (gvar-get VMA-G-EXT-COUNT)
  (pop (lp 0))
  ;; cap at 512 entries
  (push (lp 0))
  (push-fixnum 512)
  (lessp (sp-pop))
  (branch-false fae-done)
  ;; write dpn at VMA-EXTENT-TBL + idx*2, npages at +1
  (push-locative VMA-EXTENT-TBL)
  (push (lp 0))
  (push (lp 0))
  (add (sp-pop))
  (pointer-plus (sp-pop))
  (push (fp 2))
  (memory-write (sp-pop))

  (push-locative VMA-EXTENT-TBL)
  (push (lp 0))
  (push (lp 0))
  (add (sp-pop))
  (add (imm 1))
  (pointer-plus (sp-pop))
  (push (fp 3))
  (memory-write (sp-pop))

  (gvar-store VMA-G-EXT-COUNT (push (lp 0)) (add (imm 1)))
(:label fae-done)
  (ret-fixnum 0))

;;; (fepfs-stream-next-page dst-vma) — read next 1,280B .fep page from flattened extent table
;;; Args: fp2=dst-vma
;;; Locals: lp0=idx, lp1=off, lp2=ext-dpn, lp3=ext-npages
(defproc fepfs-stream-next-page (1 1)
  (push-n-nils (imm 4))
  (gvar-get VMA-G-EXT-IDX)
  (pop (lp 0))
  (gvar-get VMA-G-EXT-OFF)
  (pop (lp 1))
(:label fsnp-check)
  (push (lp 0))
  (gvar-get VMA-G-EXT-COUNT)
  (lessp (sp-pop))
  (branch-false fsnp-fail)

  ;; Load (ext-dpn, ext-npages)
  (push-locative VMA-EXTENT-TBL)
  (push (lp 0))
  (push (lp 0))
  (add (sp-pop))
  (pointer-plus (sp-pop))
  (memory-read (imm #x2C0))
  (pop (lp 2)) ; ext-dpn

  (push-locative VMA-EXTENT-TBL)
  (push (lp 0))
  (push (lp 0))
  (add (sp-pop))
  (add (imm 1))
  (pointer-plus (sp-pop))
  (memory-read (imm #x2C0))
  (pop (lp 3)) ; ext-npages

  (push (lp 1))
  (push (lp 3))
  (lessp (sp-pop))
  (branch-true fsnp-read)
  ;; Advance to next extent
  (increment (lp 0))
  (push-fixnum 0)
  (pop (lp 1))
  (branch fsnp-check)

(:label fsnp-read)
  ;; Read 1 block (1,280 bytes) at lba = ext-dpn + off from Target 0
  (push (lp 2))
  (push (lp 1))
  (add (sp-pop))
  (pop (lp 2))
  (call-val scsi-read10 (push-fixnum 0) (push (lp 2)) (push-fixnum 1) (push-fixnum 1280) (push (fp 2)))
  (zerop (sp-pop))
  (branch-true fsnp-fail)

  (increment (lp 1))
  (gvar-store VMA-G-EXT-IDX (push (lp 0)))
  (gvar-store VMA-G-EXT-OFF (push (lp 1)))
  (ret-fixnum 1)

(:label fsnp-fail)
  (ret-fixnum 0))

;;; (fepfs-try-boot-target0) — probe Target 0 (FEP7:) and load IFEP kernel if valid LABL + fep_dpn
;;; Locals: lp0=fep-dpn, lp1=nent, lp2=i, lp3=w0, lp4=dpn, lp5=sub-n, lp6=j
;;; Returns 1 on success, 0 if no bootable FEPFS disk.
(defproc fepfs-try-boot-target0 (0 0)
  (push-n-nils (imm 7))

  ;; 1. INQUIRY Target 0
  (call-val scsi-inquiry (push-fixnum 0) (push-fixnum VMA-RAW-PAGE-BUF))
  (zerop (sp-pop))
  (branch-true ftb-fail)
  ;; Peripheral device type must be 0x00 (direct-access disk)
  (gvar-get VMA-RAW-PAGE-BUF)
  (ldb (byte 5 0))
  (zerop (sp-pop))
  (branch-false ftb-fail)

  ;; 2. READ CAPACITY Target 0
  (call-val scsi-read-capacity (push-fixnum 0) (push-fixnum VMA-RAW-PAGE-BUF))
  (zerop (sp-pop))
  (branch-true ftb-fail)

  ;; 3. Read sector 0 (1,280 bytes) -> check "LABL" (0x4C42414C LE)
  (call-val scsi-read10 (push-fixnum 0) (push-fixnum 0) (push-fixnum 1) (push-fixnum 1280) (push-fixnum VMA-RAW-PAGE-BUF))
  (zerop (sp-pop))
  (branch-true ftb-fail)

  (gvar-get VMA-RAW-PAGE-BUF)
  (push-fixnum #x4C42414C) ; "LABL" LE
  (equal-number (sp-pop))
  (branch-false ftb-fail)

  ;; 4. Extract fep_dpn (LABL word 53 -> VMA-RAW-PAGE-BUF + 53 = #xF8008435; mask <26:0> DPN)
  (gvar-get #xF8008435)
  (ldb (byte 27 0))
  (pop (lp 0)) ; fep_dpn
  (push (lp 0))
  (zerop (sp-pop))
  (branch-true ftb-fail)

  ;; 5. Read FEPF file header at fep_dpn into VMA-CD-SECTOR-BUF (keep RAW-PAGE-BUF free for indirect FEPP!)
  (call-val scsi-read10 (push-fixnum 0) (push (lp 0)) (push-fixnum 1) (push-fixnum 1280) (push-fixnum VMA-CD-SECTOR-BUF))
  (zerop (sp-pop))
  (branch-true ftb-fail)

  ;; Verify "FEPF" magic (0x46504546 LE)
  (gvar-get VMA-CD-SECTOR-BUF)
  (push-fixnum #x46504546)
  (equal-number (sp-pop))
  (branch-false ftb-fail)

  ;; 6. Flatten FEPF extent list (words 50=nentries, 51..=pairs) into VMA-EXTENT-TBL
  (gvar-store VMA-G-EXT-COUNT (push-fixnum 0))
  (gvar-store VMA-G-EXT-IDX (push-fixnum 0))
  (gvar-store VMA-G-EXT-OFF (push-fixnum 0))

  (gvar-get #xF8008132) ; VMA-CD-SECTOR-BUF + 50 (0x32) = nentries
  (pop (lp 1))
  (push-fixnum 0)
  (pop (lp 2)) ; i = 0..nent-1
(:label ftb-ext-loop)
  (push (lp 2))
  (push (lp 1))
  (lessp (sp-pop))
  (branch-false ftb-load)

  ;; w0 = buf[51 + i*2], dpn = buf[52 + i*2] & 0x0FFFFFFF
  (push-locative VMA-CD-SECTOR-BUF)
  (push (lp 2))
  (push (lp 2))
  (add (sp-pop))
  (add (imm 51))
  (pointer-plus (sp-pop))
  (memory-read (imm #x2C0))
  (pop (lp 3))

  (push-locative VMA-CD-SECTOR-BUF)
  (push (lp 2))
  (push (lp 2))
  (add (sp-pop))
  (add (imm 52))
  (pointer-plus (sp-pop))
  (memory-read (imm #x2C0))
  (ldb (byte 28 0))
  (pop (lp 4))

  ;; Check indirect bit 24 of w0
  (push (lp 3))
  (ldb (byte 1 24))
  (zerop (sp-pop))
  (branch-false ftb-indirect)

  ;; Direct extent: npages = w0 & 0x00FFFFFF
  (push (lp 3))
  (ldb (byte 24 0))
  (pop (lp 3))
  (call-void fepfs-append-extent (push (lp 4)) (push (lp 3)))
  (branch ftb-ext-next)

(:label ftb-indirect)
  ;; Indirect FEPP block at lp4 -> read into VMA-RAW-PAGE-BUF; word 5 = sub_entries, 6.. = pairs
  (call-val scsi-read10 (push-fixnum 0) (push (lp 4)) (push-fixnum 1) (push-fixnum 1280) (push-fixnum VMA-RAW-PAGE-BUF))
  (zerop (sp-pop))
  (branch-true ftb-fail)
  (gvar-get #xF8008405) ; word 5 = sub_entries
  (pop (lp 5))
  (push-fixnum 0)
  (pop (lp 6)) ; j = 0..sub_n-1
(:label ftb-sub-loop)
  (push (lp 6))
  (push (lp 5))
  (lessp (sp-pop))
  (branch-false ftb-ext-next)
  (push-locative VMA-RAW-PAGE-BUF)
  (push (lp 6))
  (push (lp 6))
  (add (sp-pop))
  (add (imm 6))
  (pointer-plus (sp-pop))
  (memory-read (imm #x2C0))
  (ldb (byte 24 0))
  (pop (lp 3))
  (push-locative VMA-RAW-PAGE-BUF)
  (push (lp 6))
  (push (lp 6))
  (add (sp-pop))
  (add (imm 7))
  (pointer-plus (sp-pop))
  (memory-read (imm #x2C0))
  (ldb (byte 28 0))
  (pop (lp 4))
  (call-void fepfs-append-extent (push (lp 4)) (push (lp 3)))
  (increment (lp 6))
  (branch ftb-sub-loop)

(:label ftb-ext-next)
  (increment (lp 2))
  (branch ftb-ext-loop)

(:label ftb-load)
  ;; 7. Load & verify .fep kernel stream from flattened disk extents
  (call-void console-putln (push-locative str-load-disk))
  (call-void fb-draw-progress (push-fixnum 4))
  (merlin-led #x04)
  (gvar-store VMA-G-IS-CDROM (push-fixnum 0))
  (call-val fep-load-and-verify-stream)
  (zerop (sp-pop))
  (branch-true ftb-fail)

  ;; 8. Write BOOT-FEP-KERNEL-DPN = (7 << 27) | fep_dpn (0x38000000 | fep_dpn) to 0xF8040975
  (push (lp 0))
  (ldb (byte 27 0))
  (push-fixnum #x38000000)
  (logior (sp-pop))
  (pop (lp 3))
  (gvar-store VMA-BOOT-FEP-KERNEL-DPN (push (lp 3)))
  (ret-fixnum 1)

(:label ftb-fail)
  (ret-fixnum 0))
