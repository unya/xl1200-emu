;;;; SPDX-License-Identifier: MIT
;;;; fepfs-boot.lisp — FEPFS Hard Disk Boot (ESDI FEP0..6: & SCSI FEP7..13:)
;;;;
;;;; Sequence:
;;;;   1. Probe ESDI drives 1..7 (FEP0..6:) and SCSI targets 0..6 (FEP7..13:)
;;;;   2. Read 1,280-byte sector 0 -> verify "LABL" magic (0x4C42414C LE)
;;;;   3. Extract fep_dpn (word 53) -> read FEPF file header at fep_dpn
;;;;   4. Flatten direct & indirect (FEPP, bit 24) extent table into VMA-EXTENT-TBL
;;;;   5. Stream pages via fep-load-and-verify-stream
;;;;   6. Write BOOT-FEP-KERNEL-DPN = (unit << 27) | fep_dpn to 0xF8000F35

;;; (bswap32 val) — byte-swap 32-bit integer (BE <-> LE)
;;; Locals: lp0=v
(defproc bswap32 (1 1)
  (push-n-nils (imm 1))
  (push (fp 2))
  (pop (lp 0))
  (push (lp 0))
  (ldb (byte 8 0))
  (lsh (imm 24))
  (push (lp 0))
  (ldb (byte 8 8))
  (lsh (imm 16))
  (logior (sp-pop))
  (push (lp 0))
  (ldb (byte 8 16))
  (lsh (imm 8))
  (logior (sp-pop))
  (push (lp 0))
  (ldb (byte 8 24))
  (logior (sp-pop))
  (ret-tos))

;;; (fepfs-read-sector bus dev-id lba dst-vma) — read one 1,280-byte sector from SCSI (bus=0) or ESDI (bus=1)
;;; Args: fp2=bus (0=SCSI, 1=ESDI), fp3=dev-id, fp4=lba, fp5=dst-vma
(defproc fepfs-read-sector (4 4)
  (push (fp 2))
  (zerop (sp-pop))
  (branch-false frs-esdi)
  (call-val scsi-read10 (push (fp 3)) (push (fp 4)) (push-fixnum 1) (push-fixnum 1280) (push (fp 5)))
  (ret-tos)
(:label frs-esdi)
  (call-val esdi-read-block (push (fp 3)) (push (fp 4)) (push (fp 5)))
  (ret-tos))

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
  ;; Read 1 block (1,280 bytes) at lba = ext-dpn + off from active bus/device
  (push (lp 2))
  (push (lp 1))
  (add (sp-pop))
  (pop (lp 2))
  (call-compiled-even fepfs-read-sector)
  (gvar-get VMA-G-ACTIVE-BUS)
  (gvar-get VMA-G-TARGET)
  (push (lp 2))
  (push (fp 2))
  (finish-call-n :value 4)
  (zerop (sp-pop))
  (branch-true fsnp-fail)

  (increment (lp 1))
  (gvar-store VMA-G-EXT-IDX (push (lp 0)))
  (gvar-store VMA-G-EXT-OFF (push (lp 1)))
  (ret-fixnum 1)

(:label fsnp-fail)
  (ret-fixnum 0))

;;; (fepfs-probe-target tid) — probe SCSI target TID (0..6) for a direct-access FEPFS disk
;;; Always records total_blocks (word 2) & blksize (word 3) in VMA-SCSI-SCAN-TBL when a
;;; direct-access disk answers READ CAPACITY (even if blank/unformatted).
;;; Returns fep_dpn (>0) if valid bootable LABL + FEPF kernel header, else 0.
;;; Locals: lp0=fep-dpn, lp1=total-blocks, lp2=blksize
(defproc fepfs-probe-target (1 1)
  (push-n-nils (imm 3))
  (call-void scan-tbl-set (push (fp 2)) (push-fixnum 2) (push-fixnum 0))
  (call-void scan-tbl-set (push (fp 2)) (push-fixnum 3) (push-fixnum 0))

  ;; 1. INQUIRY Target TID
  (call-val scsi-inquiry (push (fp 2)) (push-fixnum VMA-RAW-PAGE-BUF))
  (zerop (sp-pop))
  (branch-true fpt-no)
  ;; Peripheral device type must be 0x00 (direct-access disk)
  (gvar-get VMA-RAW-PAGE-BUF)
  (ldb (byte 5 0))
  (zerop (sp-pop))
  (branch-false fpt-no)

  ;; 2. READ CAPACITY Target TID -> last_lba (BE word 0), blksize (BE word 1)
  (call-val scsi-read-capacity (push (fp 2)) (push-fixnum VMA-RAW-PAGE-BUF))
  (zerop (sp-pop))
  (branch-true fpt-no)

  (call-compiled-even bswap32)
  (gvar-get VMA-RAW-PAGE-BUF)
  (finish-call-n :value 1)
  (add (imm 1)) ; total_blocks = last_lba + 1
  (pop (lp 1))
  (call-compiled-even bswap32)
  (gvar-get #xF800A401)
  (finish-call-n :value 1)
  (pop (lp 2)) ; blksize
  (call-void scan-tbl-set (push (fp 2)) (push-fixnum 2) (push (lp 1)))
  (call-void scan-tbl-set (push (fp 2)) (push-fixnum 3) (push (lp 2)))

  ;; 3. Read sector 0 (1,280 bytes) -> check "LABL" (0x4C42414C LE)
  (call-val scsi-read10 (push (fp 2)) (push-fixnum 0) (push-fixnum 1) (push-fixnum 1280) (push-fixnum VMA-RAW-PAGE-BUF))
  (zerop (sp-pop))
  (branch-true fpt-no)

  (gvar-get VMA-RAW-PAGE-BUF)
  (push-fixnum #x4C42414C) ; "LABL" LE
  (equal-number (sp-pop))
  (branch-false fpt-no)

  ;; 4. Extract fep_dpn (LABL word 53 -> #xF800A435; mask <26:0>)
  (gvar-get #xF800A435)
  (ldb (byte 27 0))
  (pop (lp 0))
  (push (lp 0))
  (zerop (sp-pop))
  (branch-true fpt-no)

  ;; 5. Verify FEPF header at fep_dpn
  (call-val scsi-read10 (push (fp 2)) (push (lp 0)) (push-fixnum 1) (push-fixnum 1280) (push-fixnum VMA-CD-SECTOR-BUF))
  (zerop (sp-pop))
  (branch-true fpt-no)
  (gvar-get VMA-CD-SECTOR-BUF)
  (push-fixnum #x46504546) ; "FEPF" LE
  (equal-number (sp-pop))
  (branch-false fpt-no)

  (push (lp 0))
  (ret-tos)

(:label fpt-no)
  (ret-fixnum 0))

;;; (fepfs-probe-esdi id) — probe ESDI drive ID (1..7) for presence and bootable FEPFS kernel
;;; Populates VMA-ESDI-SCAN-TBL[id-1]: kind=3 (present blank/non-bootable) or 1 (bootable FEPFS).
;;; Returns fep_dpn (>0) if bootable, else 0.
;;; Locals: lp0=idx, lp1=fep-dpn
(defproc fepfs-probe-esdi (1 1)
  (push-n-nils (imm 2))
  (push (fp 2))
  (sub (imm 1))
  (pop (lp 0)) ; idx = id - 1 (0..6)

  ;; Clear table entry
  (call-void esdi-tbl-set (push (lp 0)) (push-fixnum 0) (push-fixnum 0))
  (call-void esdi-tbl-set (push (lp 0)) (push-fixnum 1) (push-fixnum 0))
  (call-void esdi-tbl-set (push (lp 0)) (push-fixnum 2) (push-fixnum 0))
  (call-void esdi-tbl-set (push (lp 0)) (push-fixnum 3) (push-fixnum 0))
  (call-void esdi-tbl-set (push (lp 0)) (push-fixnum 4) (push-fixnum 0))
  (call-void esdi-tbl-set (push (lp 0)) (push-fixnum 5) (push-fixnum 0))
  (call-void esdi-tbl-set (push (lp 0)) (push-fixnum 6) (push-fixnum 0))
  (call-void esdi-tbl-set (push (lp 0)) (push-fixnum 7) (push-fixnum 0))

  ;; 1. Probe ESDI hardware
  (call-val esdi-probe-drive (push (fp 2)))
  (zerop (sp-pop))
  (branch-true fpe-no)

  ;; Record geometry in VMA-ESDI-SCAN-TBL[idx] and mark present (kind=3)
  (call-void esdi-tbl-set (push (lp 0)) (push-fixnum 0) (push-fixnum 3))
  (call-compiled-even esdi-tbl-set)
  (push (lp 0))
  (push-fixnum 2)
  (gvar-get VMA-G-ESDI-TOTAL)
  (finish-call-n :effect 3)
  (call-compiled-even esdi-tbl-set)
  (push (lp 0))
  (push-fixnum 3)
  (gvar-get VMA-G-ESDI-CYLS)
  (finish-call-n :effect 3)
  (call-compiled-even esdi-tbl-set)
  (push (lp 0))
  (push-fixnum 4)
  (gvar-get VMA-G-ESDI-HEADS)
  (finish-call-n :effect 3)
  (call-compiled-even esdi-tbl-set)
  (push (lp 0))
  (push-fixnum 5)
  (gvar-get VMA-G-ESDI-SPT)
  (finish-call-n :effect 3)
  (call-compiled-even esdi-tbl-set)
  (push (lp 0))
  (push-fixnum 6)
  (gvar-get VMA-G-ESDI-PORT)
  (finish-call-n :effect 3)
  (call-void esdi-tbl-set (push (lp 0)) (push-fixnum 7) (push-fixnum 1))

  ;; 2. Read sector 0 -> check "LABL" (0x4C42414C LE)
  (call-val esdi-read-block (push (fp 2)) (push-fixnum 0) (push-fixnum VMA-RAW-PAGE-BUF))
  (zerop (sp-pop))
  (branch-true fpe-no)
  (gvar-get VMA-RAW-PAGE-BUF)
  (push-fixnum #x4C42414C)
  (equal-number (sp-pop))
  (branch-false fpe-no)
  (call-void esdi-tbl-set (push (lp 0)) (push-fixnum 7) (push-fixnum 3)) ; present | has_labl

  ;; 3. Extract fep_dpn (LABL word 53 -> #xF800A435; mask <26:0>)
  (gvar-get #xF800A435)
  (ldb (byte 27 0))
  (pop (lp 1))
  (push (lp 1))
  (zerop (sp-pop))
  (branch-true fpe-no)

  ;; 4. Verify FEPF header at fep_dpn
  (call-val esdi-read-block (push (fp 2)) (push (lp 1)) (push-fixnum VMA-CD-SECTOR-BUF))
  (zerop (sp-pop))
  (branch-true fpe-no)
  (gvar-get VMA-CD-SECTOR-BUF)
  (push-fixnum #x46504546) ; "FEPF" LE
  (equal-number (sp-pop))
  (branch-false fpe-no)

  (call-void esdi-tbl-set (push (lp 0)) (push-fixnum 0) (push-fixnum 1))
  (call-void esdi-tbl-set (push (lp 0)) (push-fixnum 1) (push (lp 1)))
  (push (lp 1))
  (ret-tos)

(:label fpe-no)
  (ret-fixnum 0))

;;; (fepfs-boot-disk bus dev-id fep-dpn boot-unit) — load & verify IFEP kernel from ESDI or SCSI FEPFS disk
;;; Args: fp2=bus (0=SCSI, 1=ESDI), fp3=dev-id, fp4=fep-dpn, fp5=boot-unit (0..6 ESDI, 7..13 SCSI)
;;; Locals: lp0=fep-dpn, lp1=nent, lp2=i, lp3=w0, lp4=dpn, lp5=sub-n, lp6=j
;;; Returns 1 on success, 0 on error.
(defproc fepfs-boot-disk (4 4)
  (push-n-nils (imm 7))
  (gvar-store VMA-G-ACTIVE-BUS (push (fp 2)))
  (gvar-store VMA-G-TARGET (push (fp 3)))
  (gvar-store VMA-G-BOOT-UNIT (push (fp 5)))
  (push (fp 4))
  (pop (lp 0))

  ;; Read sector 0 (LABL) into VMA-RAW-PAGE-BUF and cache labl-color-startup-dpn (word 55)
  (gvar-store VMA-G-SCRATCH0 (push-fixnum 0))
  (call-val fepfs-read-sector (push (fp 2)) (push (fp 3)) (push-fixnum 0) (push-fixnum VMA-RAW-PAGE-BUF))
  (zerop (sp-pop))
  (branch-true ftb-read-fepf)
  (gvar-get #xF800A437) ; LABL word 55 = labl-color-startup-dpn
  (ldb (byte 27 0))
  (pop (lp 3))
  (gvar-store VMA-G-SCRATCH0 (push (lp 3)))

(:label ftb-read-fepf)
  ;; Re-read FEPF file header at fep_dpn into VMA-CD-SECTOR-BUF
  (call-val fepfs-read-sector (push (fp 2)) (push (fp 3)) (push (lp 0)) (push-fixnum VMA-CD-SECTOR-BUF))
  (zerop (sp-pop))
  (branch-true ftb-fail)
  (gvar-get VMA-CD-SECTOR-BUF)
  (push-fixnum #x46504546)
  (equal-number (sp-pop))
  (branch-false ftb-fail)

  ;; Flatten FEPF extent list (words 50=nentries, 51..=pairs) into VMA-EXTENT-TBL
  (gvar-store VMA-G-EXT-COUNT (push-fixnum 0))
  (gvar-store VMA-G-EXT-IDX (push-fixnum 0))
  (gvar-store VMA-G-EXT-OFF (push-fixnum 0))

  (gvar-get #xF800A132) ; VMA-CD-SECTOR-BUF + 50 (0x32) = nentries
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
  (call-val fepfs-read-sector (push (fp 2)) (push (fp 3)) (push (lp 4)) (push-fixnum VMA-RAW-PAGE-BUF))
  (zerop (sp-pop))
  (branch-true ftb-fail)
  (gvar-get #xF800A405) ; word 5 = sub_entries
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
  ;; Load & verify .fep kernel stream from flattened disk extents
  (call-void console-puts (push-locative str-load-fep-pfx))
  (call-void console-put-uint (push (fp 5)))
  (call-void console-putln (push-locative str-load-disk-sfx))
  (call-void fb-draw-progress (push-fixnum 4))
  (merlin-led #x04)
  (gvar-store VMA-G-IS-CDROM (push-fixnum 0))
  (call-val fep-load-and-verify-stream)
  (zerop (sp-pop))
  (branch-true ftb-fail)

  ;; Write BOOT-FEP-KERNEL-DPN = (boot-unit << 27) | (fep_dpn & 0x07FFFFFF) to 0xF8000F35
  (push (fp 5)) ; new_byte = boot-unit (0..6 ESDI, 7..13 SCSI)
  (push (lp 0))
  (ldb (byte 27 0)) ; target = dpn<26:0>
  (dpb (byte 5 27))
  (pop (lp 3))
  (gvar-store VMA-BOOT-FEP-KERNEL-DPN (push (lp 3)))

  ;; If disk label specifies a color startup program (word 55), write BOOT-COLOR-STARTUP-DPN
  (gvar-get VMA-G-SCRATCH0)
  (pop (lp 4))
  (push (lp 4))
  (zerop (sp-pop))
  (branch-true ftb-done)
  (push (fp 5))
  (push (lp 4))
  (ldb (byte 27 0))
  (dpb (byte 5 27))
  (pop (lp 3))
  (gvar-store VMA-BOOT-COLOR-STARTUP-DPN (push (lp 3)))
(:label ftb-done)
  (ret-fixnum 1)

(:label ftb-fail)
  (ret-fixnum 0))

;;; (fepfs-boot-target tid fep-dpn) — boot SCSI FEPFS disk at TID (0..6) -> FEP7..13:
(defproc fepfs-boot-target (2 2)
  (call-compiled-even fepfs-boot-disk)
  (push-fixnum 0)
  (push (fp 2))
  (push (fp 3))
  (push (fp 2))
  (add (imm 7))
  (finish-call-n :value 4)
  (ret-tos))

;;; (fepfs-boot-esdi id fep-dpn) — boot ESDI FEPFS disk at ID (1..7) -> FEP0..6:
(defproc fepfs-boot-esdi (2 2)
  (call-compiled-even fepfs-boot-disk)
  (push-fixnum 1)
  (push (fp 2))
  (push (fp 3))
  (push (fp 2))
  (sub (imm 1))
  (finish-call-n :value 4)
  (ret-tos))
