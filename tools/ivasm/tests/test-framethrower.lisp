;;;; SPDX-License-Identifier: MIT
;;;; tests/test-framethrower.lisp — Unit & real-media tests for Weitek XL-8136/XL-8137
;;;; + Photon ASQ 56-bit microcode disassembly in tools/ivasm/.

(in-package #:ivasm.tests)

(defun ft-disasm-one (word &optional (pc 0))
  (multiple-value-bind (seq ipu ok tgt)
      (ivasm.framethrower:decode-xl8136-word word pc)
    (list seq ipu ok tgt)))

(deftest test-framethrower-xl8136-sequencer
  ;; RESET entry br +0x5C5D from PC 0
  (assert-equal '("br #x5C5D" nil t #x5C5D) (ft-disasm-one #x02005C5D #x0000) "br +0x5C5D")
  ;; EXECUTE-WAIT entry br +0x1C06 from PC 1 -> 0x1C07
  (assert-equal '("br #x1C07" nil t #x1C07) (ft-disasm-one #x02001C06 #x0001) "br +0x1C06")
  ;; Negative 24-bit branch from interrupt vector 0x7F84
  (assert-equal '("br #x6F88" nil t #x6F88) (ft-disasm-one #x02FFF004 #x7F84) "br negative imm24")
  ;; Subroutine call bsr imm28
  (assert-equal '("bsr #x1FC2" nil t #x1FC2) (ft-disasm-one #x10000035 #x1F8D) "bsr imm28")
  ;; Dynamic call via stack (XL-8136 bsrstk, opcode #x0A)
  (assert-equal '("bsrstk" "nop" t nil) (ft-disasm-one #x0AE00000 #x7464) "bsrstk")
  ;; Return + parallel adr r30+#x403D (*FRAME-POINTER*)
  (assert-equal '("rts" "adr r30+#x403D" t nil) (ft-disasm-one #x0DDE403D #x1C08) "rts ; adr")
  ;; Override neutralization + swap banks (0xF8 = 111 | ra=24)
  (assert-equal '("ovneut" "swbank r24" t nil) (ft-disasm-one #x0BF8E7E0 #x7F85) "ovneut ; swbank")
  ;; Conditional short forward branches bf (c=0: cond==0) / bt (c=1: cond==1)
  ;; Verified against PHOTON-DIAGNOSTICS:Ucode-Cond-Bit-Test & Ext4-Interrupt-Test
  (assert-equal '("bf #x1F8F" "ext r0, r0[19,1]" t #x1F8F) (ft-disasm-one #x43200CC0 #x1F8C) "bf (c=0)")
  (assert-equal '("bt #x1F9A" "ext r0, r0[19,1]" t #x1F9A) (ft-disasm-one #x63200CC0 #x1F97) "bt (c=1)")
  (assert-equal '("bt #x0015" "rsubic r1, -1, r0" t #x0015) (ft-disasm-one #x60800E9F #x0015) "ext4 spin bt")
  (assert-equal '("bf #x710A" "ext r29, r29[9,10]" t #x710A) (ft-disasm-one #x423D525D #x7108) "exec-indirect bf")
  (assert-equal '("endloop.f" "add r0, r0, r0" t nil) (ft-disasm-one #x08800300 0) "endloop.f (IPU)")
  (assert-equal '("endloop.t" "add r0, r0, r0" t nil) (ft-disasm-one #x0C800300 0) "endloop.t (IPU)")
  (assert-equal '("endloop.fpf" "nop" t nil) (ft-disasm-one #x08E00000 0) "endloop.fpf (coproc)")
  (assert-equal '("endloop.fpt" "nop" t nil) (ft-disasm-one #x0CE00000 0) "endloop.fpt (coproc)")
  ;; Short signed branch (shbr) and 1-extended backward shsob
  (assert-equal '("shbr #x0004" "nop" t #x0004) (ft-disasm-one #x90E00000 #x0014) "shbr -16")
  (assert-equal '("shsob #x0064" "nop" t #x0064) (ft-disasm-one #x3BE00000 #x0069) "shsob -5")
  ;; Stack push / pop and XL-8136 internal register transfers
  (assert-equal '("push r1" nil t nil) (ft-disasm-one #x00010000 #x1FC2) "push r1")
  (assert-equal '("pop r1" nil t nil) (ft-disasm-one #x00410000 #x1FC8) "pop r1")
  (assert-equal '("mov .tim, r1" nil t nil) (ft-disasm-one #x00613800 #x1FC3) "mov .tim, r1")
  (assert-equal '("mov r0, .tim" nil t nil) (ft-disasm-one #x00203000 #x1FC7) "mov r0, .tim")
  (assert-equal '("mov .ssr, r29" nil t nil) (ft-disasm-one #x007D4800 #x736C) "mov .ssr, r29")
  (assert-equal '("mov r29, .ssr" nil t nil) (ft-disasm-one #x003D4000 #x736A) "mov r29, .ssr")
  (assert-equal '("mov r29, .ibr" nil t nil) (ft-disasm-one #x003D7800 #x7462) "mov r29, .ibr")
  ;; Return from interrupt 0/1
  (assert-equal '("rfi0" nil t nil) (ft-disasm-one #x00E02800 #x1D34) "rfi0")
  (assert-equal '("rfi1" "ad.adr" t nil) (ft-disasm-one #x04E0C7E0 #x1D35) "rfi1 ; ad.adr"))

(deftest test-framethrower-xl8137-and-asq-ext
  ;; Canonical NOP, ldhi, mhwhi, addi, add, mov, swbank
  (assert-equal '("cont" "nop" t nil) (ft-disasm-one #x06E00000 0) "nop")
  (assert-equal '("cont" "ldhi r0, #x0010" t nil) (ft-disasm-one #x06400010 0) "ldhi")
  (assert-equal '("cont" "mhwhi r0, #xF800" t nil) (ft-disasm-one #x0660F800 0) "mhwhi")
  (assert-equal '("cont" "addi r31, r31, -1" t nil) (ft-disasm-one #x069FFA1F 0) "addi -1")
  (assert-equal '("cont" "add r0, r1, r0" t nil) (ft-disasm-one #x06810300 0) "add")
  (assert-equal '("st" "mov r0, r0" t nil) (ft-disasm-one #x09A00300 0) "st ; mov")
  (assert-equal '("ld r0" "nop" t nil) (ft-disasm-one #xC0E00000 0) "ld r0")
  (assert-equal '("cont" "adrai r31, r31+(1)" t nil) (ft-disasm-one #x06FFFC81 0) "adrai")
  (assert-equal '("cont" "mov r29, .psr" t nil) (ft-disasm-one #x06FD87E0 0) "mov r29, .psr")
  (assert-equal '("cont" "mov r29, .adr" t nil) (ft-disasm-one #x06FD8FE0 0) "mov r29, .adr")
  (assert-equal '("cont" "mov r29, .am" t nil) (ft-disasm-one #x06FD3FE0 0) "mov r29, .am")
  (assert-equal '("cont" "mov r29, .al" t nil) (ft-disasm-one #x06FD27E0 0) "mov r29, .al")
  (assert-equal '("cont" "swbank" t nil) (ft-disasm-one #x06E0EFE0 0) "swbank")
  ;; Photon ASQ companion ASIC external registers
  (assert-equal '("mov r29, asq:sync-control" nil t nil) (ft-disasm-one #x003DC000 0) "sync-control w")
  (assert-equal '("mov asq:sync-control, r29" nil t nil) (ft-disasm-one #x007D8000 0) "sync-control r")
  (assert-equal '("mov r29, asq:diff-op0" nil t nil) (ft-disasm-one #x003DC500 0) "diff-op0 w")
  (assert-equal '("mov asq:diff-acc, r29" nil t nil) (ft-disasm-one #x007D8600 0) "diff-acc r")
  (assert-equal '("mov asq:pix-mult-prod, r29" nil t nil) (ft-disasm-one #x007D9A00 0) "pix-mult-prod r")
  (assert-equal '("mov asq:ila, r29" nil t nil) (ft-disasm-one #x007DF800 0) "asq:ila r")
  ;; Bank 1 horizontal control annotations
  (assert-equal '("mem-rd") (ivasm.framethrower:decode-photon-bank1 #x080000) "bank1 mem-rd")
  (assert-equal '("mem-wr") (ivasm.framethrower:decode-photon-bank1 #x040000) "bank1 mem-wr")
  (assert-equal '("diff-step" "agen=2") (ivasm.framethrower:decode-photon-bank1 #x220000) "bank1 diff+agen"))

(deftest test-framethrower-real-microcode-if-present
  (let* ((repo-root (merge-pathnames "../../" *load-truename*))
         (ucode-path (merge-pathnames "genera-original/sys.sct/color/framethrower/microload-74.ibin" repo-root))
         (sync-path  (merge-pathnames "genera-original/sys.sct/ifep/i328-framethrower.sync.~1~" repo-root)))
    (when (probe-file ucode-path)
      (let* ((recs (ivasm.framethrower:extract-asq-records-from-octets (read-file-octets ucode-path)))
             (rev2 (nth 75 recs))
             (total 0)
             (unknown 0))
        (assert-equal 344 (length recs) "344 microload records")
        (assert-equal 29879 (ivasm.framethrower:asq-ucode-record-word-count rev2) "Rev-2 main word count")
        (let ((b0 (ivasm.framethrower:asq-ucode-record-bank0 rev2))
              (ld (ivasm.framethrower:asq-ucode-record-loaded-mask rev2)))
          (loop for a from 0 below 32768 when (aref ld a) do
            (incf total)
            (multiple-value-bind (seq ipu ok tgt)
                (ivasm.framethrower:decode-xl8136-word (aref b0 a) a)
              (declare (ignore seq ipu tgt))
              (unless ok (incf unknown)))))
        (assert-equal 29879 total "decoded all Rev-2 words")
        (assert-equal 0 unknown "zero unknown instructions in Rev-2 Photon-Main")
        ;; Also verify all 248 PHOTON-DIAGNOSTICS records decode with 0 unknown words
        (let ((diag-recs 0) (diag-words 0) (diag-unk 0))
          (dolist (r recs)
            (when (and (search "DIAGNOSTIC" (string-upcase (ivasm.framethrower:asq-ucode-record-name r)))
                       (ivasm.framethrower:asq-ucode-record-bank0 r))
              (incf diag-recs)
              (let ((b0 (ivasm.framethrower:asq-ucode-record-bank0 r))
                    (ld (ivasm.framethrower:asq-ucode-record-loaded-mask r)))
                (loop for a from 0 below 32768 when (aref ld a) do
                  (incf diag-words)
                  (multiple-value-bind (seq ipu ok tgt)
                      (ivasm.framethrower:decode-xl8136-word (aref b0 a) a)
                    (declare (ignore seq ipu tgt))
                    (unless ok (incf diag-unk)))))))
          (assert-equal 248 diag-recs "248 diagnostic microcode records")
          (assert-true (> diag-words 50000) "substantial diagnostic word count")
          (assert-equal 0 diag-unk "zero unknown instructions across all 248 diagnostics"))))
    (when (probe-file sync-path)
      (let* ((recs (ivasm.framethrower:extract-asq-records-from-octets (read-file-octets sync-path)))
             (sony (first recs))
             (out (make-string-output-stream)))
        (assert-equal 1 (length recs) "1 active IFEP sync profile")
        (assert-equal 418 (ivasm.framethrower:asq-ucode-record-word-count sony) "418 Sony sync words")
        (multiple-value-bind (tot unk)
            (ivasm.framethrower:disassemble-asq-record sony out)
          (assert-equal 418 tot "disassembled 418 Sony sync words")
          (assert-equal 0 unk "zero unknown Sony sync words"))))))
