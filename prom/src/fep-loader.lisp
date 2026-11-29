;;;; SPDX-License-Identifier: MIT
;;;; fep-loader.lisp — Shared .fep Page 0 Descriptor Parser, 20-Byte Tag-First Chunk Unpacker
;;;;                   & 32-Bit Ones-Complement Checksum Verifier

;;; (fep-unpack-raw-page src-vma dst-vma do-cksum)
;;; Unpacks one 1,280-byte raw page at SRC-VMA (320 x u32 LE fixnums) into 256 full
;;; 40-bit Ivory words at DST-VMA (64 x 20-byte chunks: 4 tag bytes FIRST, then 4 u32 data words).
;;; When DO-CKSUM != 0, accumulates all 320 u32 LE words into VMA-G-FEP-CKSUM (ones-complement).
;;; Args: fp2=src-vma, fp3=dst-vma, fp4=do-cksum
;;; Locals: lp0=src-loc, lp1=dst-loc, lp2=chunk-idx(0..63), lp3=tags-word, lp4=cksum, lp5=k(0..3), lp6=data-w
(defproc fep-unpack-raw-page (3 3)
  (push-n-nils (imm 7))
  (push-locative 0)
  (push (fp 2))
  (pointer-plus (sp-pop))
  (pop (lp 0)) ; src-loc
  (push-locative 0)
  (push (fp 3))
  (pointer-plus (sp-pop))
  (pop (lp 1)) ; dst-loc
  (push-fixnum 0)
  (pop (lp 2)) ; chunk = 0..63
  (gvar-get VMA-G-FEP-CKSUM)
  (pop (lp 4)) ; cksum

(:label furp-chunk-loop)
  ;; Read tags word (4 tag bytes packed LE: tag0<7:0>, tag1<15:8>, tag2<23:16>, tag3<31:24>)
  (push (lp 0))
  (memory-read (imm #x2C0))
  (pop (lp 3))
  (pointer-increment (lp 0))

  ;; Optional ones-complement accumulation of tags-word
  (push (fp 4))
  (zerop (sp-pop))
  (branch-true furp-skip-ck0)
  (push (lp 4))
  (push (lp 3))
  (add-bignum-step (imm 0))
  (32-bit-plus (sp-pop))
  (pop (lp 4))
(:label furp-skip-ck0)

  ;; Unpack 4 words in this 20-byte chunk
  (push-fixnum 0)
  (pop (lp 5)) ; k = 0..3
(:label furp-word-loop)
  (push (lp 0))
  (memory-read (imm #x2C0))
  (pop (lp 6)) ; 32-bit data payload (fixnum)
  (pointer-increment (lp 0))

  ;; Optional ones-complement accumulation of data word
  (push (fp 4))
  (zerop (sp-pop))
  (branch-true furp-skip-ck1)
  (push (lp 4))
  (push (lp 6))
  (add-bignum-step (imm 0))
  (32-bit-plus (sp-pop))
  (pop (lp 4))
(:label furp-skip-ck1)

  ;; 1. Write 32-bit data payload to dst-loc
  (push (lp 1))
  (push (lp 6))
  (memory-write (sp-pop))
  ;; 2. Deposit exact 8-bit (cdr<<6)|dtp tag byte from lp3<7:0> into dst-loc via P-TAG-DPB!
  (push (lp 3))
  (ldb (byte 8 0))
  (push (lp 1))
  (p-tag-dpb (byte 8 0))
  ;; Shift tags-word right by 8 bits for next word in chunk
  (push (lp 3))
  (ldb (byte 24 8))
  (pop (lp 3))

  (pointer-increment (lp 1))
  (increment (lp 5))
  (push (lp 5))
  (lessp (imm 4))
  (branch-true furp-word-loop)

  (increment (lp 2))
  (push (lp 2))
  (lessp (imm 64))
  (branch-true furp-chunk-loop)

  ;; Save updated checksum
  (gvar-store VMA-G-FEP-CKSUM (push (lp 4)))
  (ret-fixnum 0))

;;; (fep-read-next-raw-page) — read next 1,280-byte page into VMA-RAW-PAGE-BUF from active device
;;; Dispatches to disk extent stream (VMA-G-IS-CDROM == 0) or CD-ROM 2048B->1280B reblocker (== 1).
;;; Returns 1 on success, 0 on error.
(defproc fep-read-next-raw-page (0 0)
  (gvar-get VMA-G-IS-CDROM)
  (zerop (sp-pop))
  (branch-false frnrp-cd)
  (call-val fepfs-stream-next-page (push-fixnum VMA-RAW-PAGE-BUF))
  (ret-tos)
(:label frnrp-cd)
  (call-val iso9660-stream-next-page (push-fixnum VMA-RAW-PAGE-BUF))
  (ret-tos))

;;; (fep-load-and-verify-stream) — parse .fep Page 0 from active stream, load all page extents,
;;; verify 32-bit ones-complement checksum (w[5]), and apply inline FEP-COMMUNICATION-AREA patches.
;;; Locals: lp0=ndesc, lp1=cur-file-page, lp2=d, lp3=tvma, lp4=spec, lp5=src-word, lp6=pcount, lp7=p
;;; Returns 1 on success (with entry at 0xF8041002), 0 on error.
(defproc fep-load-and-verify-stream (0 0)
  (push-n-nils (imm 8))
  (gvar-store VMA-G-FEP-CKSUM (push-fixnum 0))

  ;; 1. Read and unpack Page 0 into VMA-FEP-PAGE0-BUF (without checksumming Page 0 itself)
  (call-val fep-read-next-raw-page)
  (zerop (sp-pop))
  (branch-true flvs-fail)
  (call-void fep-unpack-raw-page (push-fixnum VMA-RAW-PAGE-BUF) (push-fixnum VMA-FEP-PAGE0-BUF) (push-fixnum 0))

  ;; Verify Page 0 magic w[0].data == 0x00410040 (coerce header tag to DTP-FIXNUM)
  (gvar-get VMA-FEP-PAGE0-BUF)
  (set-tag (imm 8))
  (push-fixnum #x00410040)
  (equal-number (sp-pop))
  (branch-false flvs-fail)

  ;; Read descriptor count from w[1] (header tag is 0x49 DTP-SMALL-RATIO -> coerce to DTP-FIXNUM!)
  (gvar-get #xF8008601)
  (set-tag (imm 8))
  (pop (lp 0)) ; ndesc (typically 5)
  (push-fixnum 1)
  (pop (lp 1)) ; cur-file-page = 1

  ;; 2. Walk descriptors d = 0 .. ndesc - 1
  (push-fixnum 0)
  (pop (lp 2))
(:label flvs-desc-loop)
  (push (lp 2))
  (push (lp 0))
  (lessp (sp-pop))
  (branch-false flvs-verify-cksum)

  ;; base = VMA-FEP-PAGE0-BUF + 8 + d*3
  (push (lp 2))
  (push-fixnum 3)
  (multiply (sp-pop))
  (add (imm 8))
  (pop (lp 7))
  (push-locative VMA-FEP-PAGE0-BUF)
  (push (lp 7))
  (pointer-plus (sp-pop))
  (memory-read (imm #x2C0))
  (set-tag (imm 8))
  (pop (lp 3)) ; target_vma (fixnum)

  (push-locative VMA-FEP-PAGE0-BUF)
  (push (lp 7))
  (add (imm 1))
  (pointer-plus (sp-pop))
  (memory-read (imm #x2C0))
  (set-tag (imm 8))
  (pop (lp 4)) ; spec (fixnum)

  (push-locative VMA-FEP-PAGE0-BUF)
  (push (lp 7))
  (add (imm 2))
  (pointer-plus (sp-pop))
  (memory-read (imm #x2C0))
  (pop (lp 5)) ; source (full 40-bit Ivory word!)

  ;; Check bit 24 of spec: 1 = inline patch, 0 = page-extent load
  (push (lp 4))
  (ldb (byte 1 24))
  (zerop (sp-pop))
  (branch-true flvs-extent)

  ;; Inline single-word patch: write full 40-bit word lp5 to target_vma lp3
  (push-locative 0)
  (push (lp 3))
  (pointer-plus (sp-pop))
  (push (lp 5))
  (memory-write (sp-pop))
  (branch flvs-next-desc)

(:label flvs-extent)
  ;; Page-extent load: pcount = spec >> 8 (spec / 256 words)
  (push (lp 4))
  (ldb (byte 24 8))
  (pop (lp 6)) ; pcount
  (push-fixnum 0)
  (pop (lp 7)) ; p = 0..pcount-1
(:label flvs-page-loop)
  (push (lp 7))
  (push (lp 6))
  (lessp (sp-pop))
  (branch-false flvs-next-desc)

  (call-val fep-read-next-raw-page)
  (zerop (sp-pop))
  (branch-true flvs-fail)

  ;; dst = target_vma + (p << 8)
  (push (lp 7))
  (push-fixnum 256)
  (multiply (sp-pop))
  (push (lp 3))
  (32-bit-plus (sp-pop))
  (pop (lp 1))
  (call-void fep-unpack-raw-page (push-fixnum VMA-RAW-PAGE-BUF) (push (lp 1)) (push-fixnum 1))

  (increment (lp 7))
  (branch flvs-page-loop)

(:label flvs-next-desc)
  (increment (lp 2))
  (branch flvs-desc-loop)

(:label flvs-verify-cksum)
  ;; Compare computed 32-bit ones-complement sum against Page 0 w[5] (#xF8008605)
  (gvar-get VMA-G-FEP-CKSUM)
  (gvar-get #xF8008605)
  (set-tag (imm 8))
  (equal-number (sp-pop))
  (branch-false flvs-fail)
  (ret-fixnum 1)

(:label flvs-fail)
  (ret-fixnum 0))
