;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: IVASM.FRAMETHROWER; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; arch/framethrower/tms34082.lisp — Texas Instruments TMS34082 Graphics
;;;; Floating-Point Processor (Host-Independent Mode) 32-bit external
;;;; instruction disassembler and FrameThrower PHOTON-FPU microload extractor.
;;;;
;;;; Derived from:
;;;; - Texas Instruments TMS34082 Designer's Handbook (2564007-9721 Rev A, May 1991)
;;;; - Symbolics Photon / FrameThrower hardware reference (fpu, local, asq_proc)
;;;; - Empirical verification against Genera 8.3 FrameThrower CHECK-FOR-FPU and
;;;;   all 20 PHOTON-FPU:* records [76..95] in microload-74.ibin.

(eval-when (:compile-toplevel :load-toplevel :execute)
  (unless (find-package '#:ivasm.framethrower)
    (defpackage #:ivasm.framethrower
      (:use #-genera #:cl #+genera #:future-common-lisp))))

(in-package "IVASM.FRAMETHROWER")

(eval-when (:compile-toplevel :load-toplevel :execute)
  (export '(+check-for-fpu-words+
            tms34082-reg-name
            tms34082-src-a-name
            tms34082-src-b-name
            tms34082-decode-word
            tms34082-classify-words
            tms34082-format-word
            fpu-ucode-record
            make-fpu-ucode-record
            fpu-ucode-record-index
            fpu-ucode-record-id
            fpu-ucode-record-name
            fpu-ucode-record-description
            fpu-ucode-record-top-routine
            fpu-ucode-record-base-addr
            fpu-ucode-record-words
            extract-fpu-records-from-octets
            extract-fpu-records-from-file
            disassemble-tms34082-words
            disassemble-fpu-record
            verify-all-framethrower-fpu)))

;;; ---------------------------------------------------------------------------
;;; Known Constant: CHECK-FOR-FPU 7-Word Scratchpad Probe
;;; Extracted from (FLAVOR:METHOD CHECK-FOR-FPU PHOTON) in photon-operations.ibin
;;; ---------------------------------------------------------------------------

(defparameter +check-for-fpu-words+
  #(#x602D0005  ; [0] ld CONFIG.i, #x0005, 1   (CONFIG = #x00000038)
    #x60200006  ; [1] ld RA0.i, #x0006, 1      (RA0 = #xFFFFFFFF; 1-cycle CONFIG delay)
    #x60200006  ; [2] ld RA0.i, #x0006, 1      (RA0 = #xFFFFFFFF)
    #x70200014  ; [3] st RA0.i, #x0014, 1      (Scratchpad[20] = -1)
    #x88000004  ; [4] br #x0004                (halt loop until FPU-RESET=1)
    #x00000038  ; [5] .word #x00000038         (PIPES2=1, PIPES1=1, FAST=1, RND=00)
    #xFFFFFFFF) ; [6] .word #xFFFFFFFF         (-1)
  "The 7-word TMS34082 probe program written to Scratchpad[0..6] by CHECK-FOR-FPU.")

;;; ---------------------------------------------------------------------------
;;; Register & Field Naming Tables (TMS34082 Table 4-3, Section 8.2.2)
;;; ---------------------------------------------------------------------------

(defparameter *tms34082-reg-names*
  #("RA0" "RA1" "RA2" "RA3" "RA4" "RA5" "RA6" "RA7" "RA8" "RA9"
    "C" "CT" "STATUS" "CONFIG" "COUNTX" "COUNTY"
    "RB0" "RB1" "RB2" "RB3" "RB4" "RB5" "RB6" "RB7" "RB8" "RB9"
    "VECTOR" "MCADDR" "SUBADD0" "SUBADD1" "IRAREG" "LOOPCT"))

(defun tms34082-reg-name (idx)
  "Return the TMS34082 5-bit register name (0..31)."
  (aref *tms34082-reg-names* (logand idx 31)))

(defun tms34082-src-a-name (ra4 feedback-p &optional (fb-name "MULFB"))
  "Decode 4-bit source operand A for FPU instructions.
When FEEDBACK-P is true, the operand comes from FB-NAME (MULFB for ALU A,
ALUFB for Multiplier A). Otherwise RA4 selects RA0..RA9, C, CT, LAD, or ONE."
  (if feedback-p
      fb-name
      (let ((r (logand ra4 15)))
        (cond
          ((<= r 9) (aref *tms34082-reg-names* r))
          ((= r 10) "C")
          ((= r 11) "CT")
          ((= r 12) "LAD")
          (t "ONE")))))

(defun tms34082-src-b-name (rb4 feedback-p &optional (fb-name "ALUFB"))
  "Decode 4-bit source operand B for FPU instructions.
When FEEDBACK-P is true, the operand comes from FB-NAME (ALUFB for ALU B,
MULFB for Multiplier B). Otherwise RB4 selects RB0..RB9, C, CT, LAD, or ONE."
  (if feedback-p
      fb-name
      (let ((r (logand rb4 15)))
        (cond
          ((<= r 9) (aref *tms34082-reg-names* (+ 16 r)))
          ((= r 10) "C")
          ((= r 11) "CT")
          ((= r 12) "LAD")
          (t "ONE")))))

(defun tms34082-ts-suffix (ts)
  "Decode 2-bit move type/size field TS (bits 27:26):
  00 = .i (32-bit integer)
  10 = .f (32-bit single-precision float)
  11 = .d (64-bit double-precision float)
  01 = reserved."
  (case ts
    (0 "i")
    (2 "f")
    (3 "d")
    (otherwise nil)))

(defun tms34082-fpu-type-pair (type3)
  "Decode 3-bit FPU operand type field (bits 9:7) into (VALUES ta tb ok-p)."
  (case type3
    (0 (values "f" "f" t))
    (1 (values "f" "d" t))
    (2 (values "d" "f" t))
    (3 (values "d" "d" t))
    (4 (values "i" "i" t))
    (5 (values "u" "u" t))
    (otherwise (values nil nil nil))))

(defun tms34082-rd-suffix (e h &optional extra-mod)
  "Format destination register modifiers (.v/.n and/or .e/.h for LAD output)."
  (let ((s (concatenate 'string
                        (or extra-mod "")
                        (if (= e 1) "e" "")
                        (if (= h 1) "h" ""))))
    (if (> (length s) 0)
        (concatenate 'string "." s)
        "")))

(defun tms34082-op-mod (abs-p wrap-p type-str)
  "Format source operand modifier+type suffix, e.g. '.f', '.vf', '.wf'."
  (format nil ".~A~A~A"
          (if abs-p "v" "")
          (if wrap-p "w" "")
          type-str))

;;; ---------------------------------------------------------------------------
;;; FPU Processing Instruction Decoder (Sequencer op 0000 / 0001 / 0010)
;;; ---------------------------------------------------------------------------

(defun decode-tms34082-fpu-chained (word)
  "Decode a chained-mode (bit 10 = 1) TMS34082 FPU instruction."
  (let* ((e       (ldb (byte 1 29) word))
         (h       (ldb (byte 1 28) word))
         (ra4     (ldb (byte 4 24) word))
         (rb4     (ldb (byte 4 20) word))
         (rd5     (ldb (byte 5 15) word))
         (sel-op  (ldb (byte 4 11) word))
         (type3   (ldb (byte 3 7) word))
         (out-s   (ldb (byte 1 6) word))
         (alu-hi  (ldb (byte 1 5) word))
         (mul-p   (ldb (byte 1 4) word))
         (neg-a   (ldb (byte 1 3) word))
         (neg-m   (ldb (byte 1 2) word))
         (alu-lo  (ldb (byte 2 0) word))
         ;; Feedback select bits (active low):
         ;; bit 14=0 -> ALUFB to MUL A; bit 13=0 -> MULFB to MUL B
         ;; bit 12=0 -> MULFB to ALU A; bit 11=0 -> ALUFB to ALU B
         (mul-a   (tms34082-src-a-name ra4 (zerop (ldb (byte 1 3) sel-op)) "ALUFB"))
         (mul-b   (tms34082-src-b-name rb4 (zerop (ldb (byte 1 2) sel-op)) "MULFB"))
         (alu-a   (tms34082-src-a-name ra4 (zerop (ldb (byte 1 1) sel-op)) "MULFB"))
         (alu-b   (tms34082-src-b-name rb4 (zerop (ldb (byte 1 0) sel-op)) "ALUFB"))
         (rd-name (tms34082-reg-name rd5))
         (out-src (if (= out-s 1) "MUL" "ALU"))
         (mul-mn  (if (= mul-p 1) "pass" "mult"))
         (alu-mn  (cond
                    ((and (= alu-hi 0) (= alu-lo 0)) "add")
                    ((and (= alu-hi 0) (= alu-lo 1)) "sub")
                    ((and (= alu-hi 0) (= alu-lo 2)) "2suba")
                    ((and (= alu-hi 0) (= alu-lo 3)) "subrl")
                    ((and (= alu-hi 1) (= alu-lo 0)) "pass")
                    ((and (= alu-hi 1) (= alu-lo 3)) "neg")
                    (t nil))))
    (multiple-value-bind (ta tb ok-t) (tms34082-fpu-type-pair type3)
      (if (or (null alu-mn) (not ok-t) (and (= e 1) (= h 1)))
          (values (format nil ".word #x~8,'0X ; unknown chained FPU op" word) nil nil :unknown)
          (let ((neg-str (concatenate 'string
                                      (if (= neg-m 1) "m" "")
                                      (if (= neg-a 1) "a" ""))))
            (values
             (format nil "~A.~A ~A.~A, ~A, ~A.~A, ~A, ~A~A, ~A"
                     mul-mn alu-mn
                     mul-a ta alu-a
                     mul-b tb alu-b
                     rd-name (tms34082-rd-suffix e h neg-str)
                     out-src)
             t nil :fpu))))))

(defun decode-tms34082-fpu (word)
  "Decode a TMS34082 FPU processing instruction (bits 31:30 = 00)."
  (when (= word 0)
    (return-from decode-tms34082-fpu (values "nop" t nil :nop)))
  (let ((e (ldb (byte 1 29) word))
        (h (ldb (byte 1 28) word)))
    (when (and (= e 1) (= h 1))
      (return-from decode-tms34082-fpu
        (values (format nil ".word #x~8,'0X ; invalid e=1 h=1" word) nil nil :unknown)))
    (when (= (ldb (byte 1 10) word) 1)
      (return-from decode-tms34082-fpu (decode-tms34082-fpu-chained word)))
    (let* ((ra4    (ldb (byte 4 24) word))
           (rb4    (ldb (byte 4 20) word))
           (rd5    (ldb (byte 5 15) word))
           (sel-op (ldb (byte 4 11) word))
           (type3  (ldb (byte 3 7) word))
           (grp    (ldb (byte 2 5) word))
           (sub5   (ldb (byte 5 0) word))
           (rd-nm  (tms34082-reg-name rd5))
           (alu-a  (tms34082-src-a-name ra4 (zerop (ldb (byte 1 1) sel-op)) "MULFB"))
           (alu-b  (tms34082-src-b-name rb4 (zerop (ldb (byte 1 0) sel-op)) "ALUFB"))
           (mul-a  (tms34082-src-a-name ra4 (zerop (ldb (byte 1 3) sel-op)) "ALUFB"))
           (mul-b  (tms34082-src-b-name rb4 (zerop (ldb (byte 1 2) sel-op)) "MULFB")))
      (multiple-value-bind (ta tb ok-t) (tms34082-fpu-type-pair type3)
        (unless ok-t
          (return-from decode-tms34082-fpu
            (values (format nil ".word #x~8,'0X ; invalid FPU type=~D" word type3) nil nil :unknown)))
        (case grp
          ;; -----------------------------------------------------------------
          ;; grp = 00: 2-operand ALU arithmetic, compare, or integer logic
          ;; -----------------------------------------------------------------
          (0
           (let ((va    (= (ldb (byte 1 4) word) 1))
                 (vb    (= (ldb (byte 1 3) word) 1))
                 (vy    (= (ldb (byte 1 2) word) 1))
                 (op2   (ldb (byte 2 0) word))
                 (int-p (>= type3 4)))
             (cond
               ;; Integer logic ops: type in {i,u} (bits 9:8 = 10) and bit 3 = 1
               ((and int-p (not va) vb)
                (let ((mn (case (ldb (byte 3 0) word)
                            (0 "and")
                            (1 "andnb")
                            (2 "andna")
                            (3 "nor")
                            (4 "or")
                            (5 "xor")
                            (otherwise nil))))
                  (if mn
                      (values (format nil "~A ~A.~A, ~A.~A, ~A~A"
                                      mn alu-a ta alu-b tb rd-nm (tms34082-rd-suffix e h))
                              t nil :fpu)
                      (values (format nil ".word #x~8,'0X ; unknown ALU logic sub=~X" word sub5)
                              nil nil :unknown))))
               ;; Integer arithmetic cannot set va/vb/vy
               ((and int-p (or va vb vy))
                (values (format nil ".word #x~8,'0X ; invalid abs modifier on integer ALU" word)
                        nil nil :unknown))
               ;; Standard ALU add/sub/cmp/subrl
               ((= op2 2)
                ;; cmp: vy must be 0, rd is unused (0)
                (if vy
                    (values (format nil ".word #x~8,'0X ; invalid vy on cmp" word) nil nil :unknown)
                    (values (format nil "cmp ~A~A, ~A~A"
                                    alu-a (tms34082-op-mod va nil ta)
                                    alu-b (tms34082-op-mod vb nil tb))
                            t nil :fpu)))
               (t
                (let ((mn (case op2 (0 "add") (1 "sub") (3 "subrl"))))
                  (values (format nil "~A ~A~A, ~A~A, ~A~A"
                                  mn
                                  alu-a (tms34082-op-mod va nil ta)
                                  alu-b (tms34082-op-mod vb nil tb)
                                  rd-nm (tms34082-rd-suffix e h (if vy "v" nil)))
                          t nil :fpu))))))

          ;; -----------------------------------------------------------------
          ;; grp = 01: 1-operand ALU (pass, neg, mova, compl, shifts, conv, wrap)
          ;; -----------------------------------------------------------------
          (1
           (let ((va    (= (ldb (byte 1 4) word) 1))
                 (sub4  (ldb (byte 4 0) word))
                 (int-p (>= type3 4)))
             (cond
               ;; Shifts and 1's complement (integer types only: type3 = 4 (.i) or 5 (.u))
               ((and int-p (not va) (= sub4 #b0010))
                (values (format nil "compl ~A.~A, ~A~A"
                                alu-a ta rd-nm (tms34082-rd-suffix e h))
                        t nil :fpu))
               ((and int-p (not va) (= sub4 #b1000))
                (values (format nil "sll ~A.~A, ~A.~A, ~A~A"
                                alu-a ta alu-b tb rd-nm (tms34082-rd-suffix e h))
                        t nil :fpu))
               ((and int-p (not va) (= sub4 #b1001))
                (values (format nil "srl ~A.~A, ~A.~A, ~A~A"
                                alu-a ta alu-b tb rd-nm (tms34082-rd-suffix e h))
                        t nil :fpu))
               ((and int-p (not va) (= sub4 #b1101))
                (values (format nil "sra ~A.~A, ~A.~A, ~A~A"
                                alu-a ta alu-b tb rd-nm (tms34082-rd-suffix e h))
                        t nil :fpu))
               ;; Pass A / Neg A / Pass B (valid for f, d, i, u; va only for f, d)
               ((and (= sub4 #b0000) (not (and int-p va)))
                (values (format nil "pass ~A~A, ~A~A"
                                alu-a (tms34082-op-mod va nil ta)
                                rd-nm (tms34082-rd-suffix e h))
                        t nil :fpu))
               ((and (= sub4 #b0001) (not (and int-p va)))
                (values (format nil "neg ~A~A, ~A~A"
                                alu-a (tms34082-op-mod va nil ta)
                                rd-nm (tms34082-rd-suffix e h))
                        t nil :fpu))
               ((and (= sub4 #b0101) (not (and int-p va)))
                (values (format nil "pass ~A~A, ~A~A"
                                alu-b (tms34082-op-mod va nil tb)
                                rd-nm (tms34082-rd-suffix e h))
                        t nil :fpu))
               ;; Move A without setting status flags (float f/d only per p.8-38)
               ((and (not int-p) (= sub4 #b0100))
                (values (format nil "mova ~A~A, ~A~A"
                                alu-a (tms34082-op-mod va nil ta)
                                rd-nm (tms34082-rd-suffix e h))
                        t nil :fpu))
               ;; Format conversions (type3 = 0 for SP, 3 for DP)
               ((and (member type3 '(0 3)) (= sub4 #b0010) (not va))
                (values (format nil "~A ~A, ~A~A"
                                (if (= type3 0) "itof" "itod")
                                alu-a rd-nm (tms34082-rd-suffix e h))
                        t nil :fpu))
               ((and (member type3 '(0 3)) (= sub4 #b0011))
                (values (format nil "~A ~A~A, ~A~A"
                                (if (= type3 0) "ftoi" "dtoi")
                                alu-a (if va ".v" "")
                                rd-nm (tms34082-rd-suffix e h))
                        t nil :fpu))
               ((and (member type3 '(0 3)) (= sub4 #b0110))
                (values (format nil "~A ~A~A, ~A~A"
                                (if (= type3 0) "ftod" "dtof")
                                alu-a (if va ".v" "")
                                rd-nm (tms34082-rd-suffix e h))
                        t nil :fpu))
               ((and (member type3 '(0 3)) (= sub4 #b0111))
                (values (format nil "~A ~A~A, ~A~A"
                                (if (= type3 0) "ftou" "dtou")
                                alu-a (if va ".v" "")
                                rd-nm (tms34082-rd-suffix e h))
                        t nil :fpu))
               ((and (member type3 '(0 3)) (= sub4 #b1010) (not va))
                (values (format nil "~A ~A, ~A~A"
                                (if (= type3 0) "utof" "utod")
                                alu-a rd-nm (tms34082-rd-suffix e h))
                        t nil :fpu))
               ;; Wrap / Unwrap denormalized numbers (float f/d only)
               ((and (member type3 '(0 3))
                     (member sub4 '(#b1000 #b1100 #b1101 #b1110)))
                (let ((mn (case sub4
                            (#b1000 "wrap")
                            (#b1100 "uwrapx")
                            (#b1101 "uwrapi")
                            (#b1110 "uwrapr"))))
                  (values (format nil "~A ~A~A, ~A~A"
                                  mn alu-a (tms34082-op-mod va nil ta)
                                  rd-nm (tms34082-rd-suffix e h))
                          t nil :fpu)))
               (t
                (values (format nil ".word #x~8,'0X ; unknown 1-op ALU type=~D sub5=#x~2,'0X"
                                word type3 sub5)
                        nil nil :unknown)))))

          ;; -----------------------------------------------------------------
          ;; grp = 10: Multiplier (mult)
          ;; -----------------------------------------------------------------
          (2
           (let ((va (= (ldb (byte 1 4) word) 1))
                 (vb (= (ldb (byte 1 3) word) 1))
                 (ny (= (ldb (byte 1 2) word) 1))
                 (wa (= (ldb (byte 1 1) word) 1))
                 (wb (= (ldb (byte 1 0) word) 1)))
             (if (and (>= type3 4) (or va vb wa wb))
                 (values (format nil ".word #x~8,'0X ; invalid float modifier on integer mult" word)
                         nil nil :unknown)
                 (values (format nil "mult ~A~A, ~A~A, ~A~A"
                                 mul-a (tms34082-op-mod va wa ta)
                                 mul-b (tms34082-op-mod vb wb tb)
                                 rd-nm (tms34082-rd-suffix e h (if ny "n" nil)))
                         t nil :fpu))))

          ;; -----------------------------------------------------------------
          ;; grp = 11: Multi-cycle Multiplier (div / sqrt)
          ;; -----------------------------------------------------------------
          (3
           (let ((va     (= (ldb (byte 1 4) word) 1))
                 (sqrt-p (= (ldb (byte 1 3) word) 1))
                 (ny     (= (ldb (byte 1 2) word) 1))
                 (wa     (= (ldb (byte 1 1) word) 1))
                 (wb     (= (ldb (byte 1 0) word) 1)))
             (if sqrt-p
                 (if (and (>= type3 4) (or va wa wb))
                     (values (format nil ".word #x~8,'0X ; invalid float modifier on integer sqrt" word)
                             nil nil :unknown)
                     (values (format nil "sqrt ~A~A, ~A~A"
                                     mul-a (tms34082-op-mod va wa ta)
                                     rd-nm (tms34082-rd-suffix e h (if ny "n" nil)))
                             t nil :fpu))
                 (if (and (>= type3 4) (or va wa wb))
                     (values (format nil ".word #x~8,'0X ; invalid float modifier on integer div" word)
                             nil nil :unknown)
                     (values (format nil "div ~A~A, ~A~A, ~A~A"
                                     mul-a (tms34082-op-mod va wa ta)
                                     mul-b (tms34082-op-mod nil wb tb)
                                     rd-nm (tms34082-rd-suffix e h (if ny "n" nil)))
                             t nil :fpu))))))))))

;;; ---------------------------------------------------------------------------
;;; Non-FPU Sequencer Instruction Decoders
;;; ---------------------------------------------------------------------------

(defun decode-tms34082-mask-or-ret (word)
  "Decode sequencer opcode 0011: MASK, RTS, or RTI."
  (cond
    ((= word #x38000000) (values "rts" t nil :ret))
    ((= word #x3C000000) (values "rti" t nil :ret))
    ((and (zerop (ldb (byte 1 27) word))
          (zerop (ldb (byte 14 0) word)))
     (let ((flags nil))
       (loop for (bit . name) in '((26 . "E") (25 . "D") (24 . "S") (23 . "C")
                                   (22 . "H") (21 . "L") (20 . "I")
                                   (19 . "EH") (18 . "DH") (17 . "ES") (16 . "DS")
                                   (15 . "EE") (14 . "DE"))
             when (= (ldb (byte 1 bit) word) 1)
             do (push name flags))
       (setf flags (nreverse flags))
       (let ((s (if flags
                    (format nil "mask ~{~A~^|~}" flags)
                    "mask 0")))
         (values s t nil :mask))))
    (t
     (values (format nil ".word #x~8,'0X ; unknown op=3" word) nil nil :unknown))))

(defun decode-tms34082-ld-st (word)
  "Decode LD (0100/0110/1110) and ST (0101/0111/1111) instructions."
  (let* ((lad-p   (= (ldb (byte 1 31) word) 1))
         (dir-p   (= (ldb (byte 1 29) word) 1)) ; M=1 direct MSD (or LAD); M=0 indirect MCADDR
         (st-p    (= (ldb (byte 1 28) word) 1))
         (ts      (ldb (byte 2 26) word))
         (ts-str  (tms34082-ts-suffix ts))
         (cnt5    (ldb (byte 5 21) word))
         (cnt     (if (= cnt5 0) 256 cnt5))
         (reg5    (ldb (byte 5 16) word))
         (addr16  (ldb (byte 16 0) word))
         (mn      (if st-p "st" "ld"))
         (kind    (if st-p :st :ld)))
    (unless ts-str
      (return-from decode-tms34082-ld-st
        (values (format nil ".word #x~8,'0X ; reserved TS=01 on ~A" word mn) nil nil :unknown)))
    (cond
      ;; LAD bus load/store (L=1, M=1 -> hi4 = #xE or #xF)
      (lad-p
       (let* ((c-bit (= (ldb (byte 1 1) word) 1))
              (a-bit (and st-p (= (ldb (byte 1 0) word) 1)))
              (lad-dst (cond
                         ((and c-bit a-bit) "COINT_A")
                         (c-bit             "COINT")
                         (a-bit             "LAD_A")
                         (t                 "LAD"))))
         (if (not (zerop (ldb (byte 14 2) word)))
             (values (format nil ".word #x~8,'0X ; nonzero addr bits on LAD ~A" word mn) nil nil :unknown)
             (values (format nil "~A ~A.~A, ~A, ~D"
                             mn (tms34082-reg-name reg5) ts-str lad-dst cnt)
                     t nil kind))))
      ;; Direct MSD load/store (L=0, M=1 -> hi4 = #x6 or #x7)
      (dir-p
       (values (format nil "~A ~A.~A, #x~4,'0X, ~D"
                       mn (tms34082-reg-name reg5) ts-str addr16 cnt)
               t nil kind))
      ;; Indirect MSD via MCADDR (L=0, M=0 -> hi4 = #x4 or #x5)
      (t
       (if (not (zerop addr16))
           (values (format nil "~A ~A.~A, MCADDR, ~D ; [ignored addr=#x~4,'0X]"
                           mn (tms34082-reg-name reg5) ts-str cnt addr16)
                   t nil kind)
           (values (format nil "~A ~A.~A, MCADDR, ~D"
                           mn (tms34082-reg-name reg5) ts-str cnt)
                   t nil kind))))))

(defun decode-tms34082-branch (word)
  "Decode CJMP (1000) and CJSR (1001) conditional jump/call instructions."
  (let* ((call-p (= (ldb (byte 1 28) word) 1))
         (a-bit  (= (ldb (byte 1 27) word) 1))
         (n-bit  (= (ldb (byte 1 26) word) 1))
         (g-bit  (= (ldb (byte 1 25) word) 1))
         (z-bit  (= (ldb (byte 1 24) word) 1))
         (v-bit  (= (ldb (byte 1 23) word) 1))
         (e-bit  (= (ldb (byte 1 22) word) 1))
         (c-bit  (= (ldb (byte 1 21) word) 1))
         (p-bit  (= (ldb (byte 1 20) word) 1))
         (d-bit  (= (ldb (byte 1 19) word) 1))
         (res18  (= (ldb (byte 1 18) word) 1))
         (m-bit  (= (ldb (byte 1 17) word) 1))
         (i-bit  (= (ldb (byte 1 16) word) 1))
         (addr16 (ldb (byte 16 0) word))
         (cond12 (ldb (byte 12 16) word))
         (kind   (if call-p :cjsr :cjmp))
         (target (if (or m-bit i-bit) nil addr16)))
    (when res18
      (return-from decode-tms34082-branch
        (values (format nil ".word #x~8,'0X ; reserved bit 18 set on branch" word) nil nil :unknown)))
    ;; Match standard TI Software Tool Kit canonical mnemonics first
    (let ((alias
           (cond
             ((not call-p)
              (case cond12
                (#x800 (format nil "br #x~4,'0X" addr16))
                (#x100 (format nil "beq #x~4,'0X" addr16))
                (#x110 (format nil "bne #x~4,'0X" addr16))
                (#x200 (format nil "bgt #x~4,'0X" addr16))
                (#x300 (format nil "bge #x~4,'0X" addr16))
                (#x400 (format nil "blt #x~4,'0X" addr16))
                (#x500 (format nil "ble #x~4,'0X" addr16))
                (#x080 (format nil "boh #x~4,'0X" addr16))
                (#x090 (format nil "bol #x~4,'0X" addr16))
                (#x008 (format nil "brloop #x~4,'0X" addr16))
                (#x020 (format nil "bucch #x~4,'0X" addr16))
                (#x030 (format nil "buccl #x~4,'0X" addr16))
                (#x802 "jmpind")
                (#x102 "jmpindeq")
                (#x112 "jmpindne")
                (#x202 "jmpindgt")
                (#x302 "jmpindge")
                (#x402 "jmpindlt")
                (#x502 "jmpindle")
                (#x082 "jmpindoh")
                (#x092 "jmpindol")
                (#x022 "jmpindcch")
                (#x032 "jmpindccl")
                (otherwise nil)))
             (t
              (case cond12
                (#x800 (format nil "call #x~4,'0X" addr16))
                (#x801 (format nil "intcall #x~4,'0X" addr16))
                (#x100 (format nil "calleq #x~4,'0X" addr16))
                (#x110 (format nil "callne #x~4,'0X" addr16))
                (#x200 (format nil "callgt #x~4,'0X" addr16))
                (#x300 (format nil "callge #x~4,'0X" addr16))
                (#x400 (format nil "calllt #x~4,'0X" addr16))
                (#x500 (format nil "callle #x~4,'0X" addr16))
                (#x080 (format nil "calloh #x~4,'0X" addr16))
                (#x090 (format nil "callol #x~4,'0X" addr16))
                (#x020 (format nil "callcch #x~4,'0X" addr16))
                (#x030 (format nil "callccl #x~4,'0X" addr16))
                (#x802 "callind")
                (otherwise nil))))))
      (if alias
          (values alias t target kind)
          (let ((bits nil))
            (when a-bit (push "A" bits))
            (when n-bit (push "N" bits))
            (when g-bit (push "G" bits))
            (when z-bit (push "Z" bits))
            (when v-bit (push "V" bits))
            (when e-bit (push "E" bits))
            (when c-bit (push "C" bits))
            (when p-bit (push "P" bits))
            (when d-bit (push "D" bits))
            (when m-bit (push "M" bits))
            (when i-bit (push "I" bits))
            (setf bits (nreverse bits))
            (values (format nil "~A ~A, #x~4,'0X"
                            (if call-p "cjsr" "cjmp")
                            (if bits (format nil "~{~A~^|~}" bits) "0")
                            addr16)
                    t target kind))))))

(defun decode-tms34082-ldimm (word)
  "Decode sequencer opcode 1010: LDLCT and LDMCADDR."
  (cond
    ((zerop (ldb (byte 12 16) word))
     (values (format nil "ldlct #x~4,'0X" (ldb (byte 16 0) word)) t nil :ldlct))
    ((= (ldb (byte 11 17) word) #b00100000000)
     (values (format nil "ldmcaddr #x~5,'0X" (ldb (byte 17 0) word)) t nil :ldmcaddr))
    (t
     (values (format nil ".word #x~8,'0X ; unknown op=A" word) nil nil :unknown))))

(defun decode-tms34082-movrr (word)
  "Decode sequencer opcode 1011: MOVRR."
  (let* ((ts     (ldb (byte 2 26) word))
         (ts-str (tms34082-ts-suffix ts))
         (cnt5   (ldb (byte 5 21) word))
         (cnt    (if (= cnt5 0) 256 cnt5))
         (src5   (ldb (byte 5 16) word))
         (z11    (ldb (byte 11 5) word))
         (dst5   (ldb (byte 5 0) word)))
    (if (or (null ts-str) (not (zerop z11)))
        (values (format nil ".word #x~8,'0X ; invalid movrr" word) nil nil :unknown)
        (values (format nil "movrr ~A.~A, ~A, ~D"
                        (tms34082-reg-name src5) ts-str
                        (tms34082-reg-name dst5) cnt)
                t nil :movrr))))

(defun decode-tms34082-mov-bus (word)
  "Decode sequencer opcodes 1100 (MOVLM: LAD->MSD) and 1101 (MOVML: MSD->LAD)."
  (let* ((ml-p   (= (ldb (byte 1 28) word) 1))
         (ts     (ldb (byte 2 26) word))
         (ts-str (tms34082-ts-suffix ts))
         (cnt8   (ldb (byte 8 18) word))
         (cnt    (if (= cnt8 0) 256 cnt8))
         (m-bit  (= (ldb (byte 1 17) word) 1))
         (d-bit  (= (ldb (byte 1 16) word) 1))
         (addr16 (ldb (byte 16 0) word))
         (c-bit  (= (ldb (byte 1 1) word) 1))
         (mn     (if ml-p "movml" "movlm"))
         (kind   (if ml-p :movml :movlm)))
    (unless ts-str
      (return-from decode-tms34082-mov-bus
        (values (format nil ".word #x~8,'0X ; reserved TS=01 on ~A" word mn) nil nil :unknown)))
    (if m-bit
        (values (format nil "~A ~A.~A, ~D" mn (if c-bit "COINT" "MCADDR") ts-str cnt)
                t nil kind)
        (values (format nil "~A #x~4,'0X.~A, ~D, ~A"
                        mn addr16 ts-str cnt (if d-bit "DATA" "CODE"))
                t nil kind))))

;;; ---------------------------------------------------------------------------
;;; Top-Level 32-Bit Word Decoder
;;; ---------------------------------------------------------------------------

(defun tms34082-decode-word (word &optional pc)
  "Decode one 32-bit TMS34082 external instruction word.
Returns (VALUES asm-string ok-p branch-target-or-nil kind)."
  (declare (ignore pc))
  (let* ((w   (logand word #xFFFFFFFF))
         (hi4 (ldb (byte 4 28) w)))
    (case hi4
      ((0 1 2)   (decode-tms34082-fpu w))
      (3         (decode-tms34082-mask-or-ret w))
      ((4 5 6 7) (decode-tms34082-ld-st w))
      ((8 9)     (decode-tms34082-branch w))
      (#xA       (decode-tms34082-ldimm w))
      (#xB       (decode-tms34082-movrr w))
      ((#xC #xD) (decode-tms34082-mov-bus w))
      ((#xE #xF) (decode-tms34082-ld-st w)))))

;;; ---------------------------------------------------------------------------
;;; IEEE-754 Float Formatting & Code/Data Pool Classifier
;;; ---------------------------------------------------------------------------

(defun tms34082-u32-to-f32 (u32)
  "Convert IEEE-754 binary32 U32 to a human-readable string (or NIL if subnormal/NaN)."
  (let* ((sign (ldb (byte 1 31) u32))
         (exp  (ldb (byte 8 23) u32))
         (frac (ldb (byte 23 0) u32)))
    (cond
      ((and (= exp 0) (= frac 0)) (if (= sign 1) "-0.0" "0.0"))
      ((= exp 0) nil)
      ((= exp 255) (if (= frac 0) (if (= sign 1) "-Inf" "+Inf") nil))
      (t
       (let* ((mant (+ (ash 1 23) frac))
              (val  (* (if (= sign 1) -1.0d0 1.0d0)
                       (scale-float (float mant 1.0d0) (- exp 127 23)))))
         (format nil "~,6G" val))))))

(defun tms34082-classify-words (words &key (base-addr 0))
  "Classify each word in WORDS vector as :CODE or :DATA using control-flow
reachability from BASE-ADDR (address 0), including jump-table detection after
indirect jumps (jmpind) and direct LD/ST data references.
Returns (VALUES kind-vector label-hash-table)."
  (let* ((n      (length words))
         (kinds  (make-array n :initial-element :data))
         (labels (make-hash-table :test #'eql))
         (work   nil))
    (labels ((in-range-p (addr)
               (and (>= addr base-addr) (< addr (+ base-addr n))))
             (enqueue (addr)
               (when (in-range-p addr)
                 (let ((idx (- addr base-addr)))
                   (when (eq (aref kinds idx) :data)
                     (setf (aref kinds idx) :code)
                     (push addr work))))))
      (enqueue base-addr)
      (loop while work do
        (let* ((pc   (pop work))
               (idx  (- pc base-addr))
               (w    (aref words idx)))
          (multiple-value-bind (asm ok tgt kind) (tms34082-decode-word w pc)
            (declare (ignore asm ok))
            (cond
              ;; Unconditional direct jump: target is code, do NOT fall through
              ((and (eq kind :cjmp) (= (ldb (byte 12 16) w) #x800))
               (when tgt
                 (setf (gethash tgt labels) t)
                 (enqueue tgt)))
              ;; Unconditional indirect jump (jmpind): scan immediately following
              ;; contiguous unconditional direct branches (br target) as jump table!
              ((and (eq kind :cjmp) (= (ldb (byte 12 16) w) #x802))
               (loop for tbl-pc from (1+ pc) below (+ base-addr n)
                     for tw = (aref words (- tbl-pc base-addr))
                     while (= (ldb (byte 16 16) tw) #x8800) do
                       (let ((ttgt (ldb (byte 16 0) tw)))
                         (enqueue tbl-pc)
                         (setf (gethash ttgt labels) t)
                         (enqueue ttgt))))
              ;; Indirect jump with M=1 (e.g. Test-Bi 80020003): scan contiguous br table
              ((and (eq kind :cjmp) (= (ldb (byte 1 17) w) 1))
               (loop for tbl-pc from (1+ pc) below (+ base-addr n)
                     for tw = (aref words (- tbl-pc base-addr))
                     while (= (ldb (byte 16 16) tw) #x8800) do
                       (let ((ttgt (ldb (byte 16 0) tw)))
                         (enqueue tbl-pc)
                         (setf (gethash ttgt labels) t)
                         (enqueue ttgt)))
               (enqueue (1+ pc)))
              ;; Conditional branch or call: both target and fallthrough are code
              ((member kind '(:cjmp :cjsr))
               (when tgt
                 (setf (gethash tgt labels) t)
                 (enqueue tgt))
               (enqueue (1+ pc)))
              ;; Return: do not fall through
              ((eq kind :ret)
               nil)
              ;; All other instructions fall through to PC+1
              (t
               (enqueue (1+ pc)))))))
      (values kinds labels))))

;;; ---------------------------------------------------------------------------
;;; Formatting & Disassembly Driver
;;; ---------------------------------------------------------------------------

(defun tms34082-format-word (word addr &key (kind :code) label-p)
  "Format one TMS34082 instruction or data word at ADDR.
Returns (VALUES line-string ok-p)."
  (let ((w (logand word #xFFFFFFFF))
        (pfx (if label-p (format nil "L~4,'0X:" addr) "      ")))
    (if (eq kind :data)
        (let* ((fstr (tms34082-u32-to-f32 w))
               (s32  (if (logbitp 31 w) (- w #x100000000) w))
               (note (cond
                       ((= w #x00000038) "CONFIG: PIPES2=1 PIPES1=1 FAST=1 RND=nearest")
                       ((= w #x00000039) "CONFIG: PIPES2=1 PIPES1=1 FAST=1 RND=trunc")
                       ((= w #x00000029) "CONFIG: PIPES2=1 PIPES1=0 FAST=1 RND=trunc")
                       ((= w #x50881C00) "PASS signature")
                       ((and fstr (>= (ldb (byte 8 23) w) #x60) (<= (ldb (byte 8 23) w) #x9E))
                        (format nil "f32=~A (s32=~D)" fstr s32))
                       (t (format nil "u32=~D (s32=~D)" w s32)))))
          (values (format nil "~A #x~4,'0X: ~8,'0X  .word #x~8,'0X  ; ~A"
                          pfx addr w w note)
                  t))
        (multiple-value-bind (asm ok tgt ikind) (tms34082-decode-word w addr)
          (declare (ignore tgt))
          (let ((extra (cond
                         ((= w #x30800000) " ; assert /COINT low (FPCN=1)")
                         ((= w #x31000000) " ; deassert /COINT high (FPCN=0)")
                         ((= w #x30000000) " ; nop (mask 0)")
                         ((and (eq ikind :cjmp) (= (ldb (byte 16 0) w) addr)
                               (= (ldb (byte 16 16) w) #x8800))
                          " ; halt loop")
                         (t ""))))
            (values (format nil "~A #x~4,'0X: ~8,'0X  ~A~A~A"
                            pfx addr w asm extra (if ok "" " [UNKNOWN]"))
                    ok))))))

(defun disassemble-tms34082-words (words stream &key (base-addr 0) (classify-data t) title)
  "Disassemble sequence WORDS to STREAM.
Returns (VALUES code-count data-count unknown-count)."
  (let* ((vec (coerce words 'vector))
         (n   (length vec))
         (code-cnt 0)
         (data-cnt 0)
         (unk-cnt  0))
    (when title
      (format stream "; =========================================================================~%")
      (format stream "; ~A (~D words @ #x~4,'0X..#x~4,'0X)~%"
              title n base-addr (+ base-addr (max 0 (1- n))))
      (format stream "; Core: Texas Instruments TMS34082 (Host-Independent Mode)~%")
      (format stream "; =========================================================================~%"))
    (multiple-value-bind (kinds labels)
        (if classify-data
            (tms34082-classify-words vec :base-addr base-addr)
            (values (make-array n :initial-element :code) (make-hash-table :test #'eql)))
      (loop for i from 0 below n
            for addr = (+ base-addr i)
            for k = (aref kinds i)
            do (multiple-value-bind (line ok)
                   (tms34082-format-word (aref vec i) addr
                                         :kind k
                                         :label-p (not (null (gethash addr labels))))
                 (if (eq k :data)
                     (incf data-cnt)
                     (progn
                       (incf code-cnt)
                       (unless ok (incf unk-cnt))))
                 (when stream (write-line line stream)))))
    (when stream
      (format stream "; Disassembled ~D code words + ~D data words (~D unknown)~%~%"
              code-cnt data-cnt unk-cnt))
    (values code-cnt data-cnt unk-cnt)))

;;; ---------------------------------------------------------------------------
;;; FrameThrower microload-74.ibin PHOTON-FPU Record Extractor
;;; ---------------------------------------------------------------------------

(defstruct fpu-ucode-record
  index
  id
  name
  description
  top-routine
  base-addr
  words) ; (simple-array (unsigned-byte 32) (*))

(defun unwrap-fpu-ibin-ast (x)
  "Recursively unwrap ivasm.formats:parse-ibin-stream AST nodes to plain Lisp values."
  (cond
    ((not (consp x)) x)
    ((eq (car x) :imm) (second x))
    ((eq (car x) :fix32) (logand (second x) #xFFFFFFFF))
    ((eq (car x) :str)
     (let ((v (second x)))
       (if (and (consp v) (eq (car v) :bytes))
           (map 'string #'code-char (cdr v))
           v)))
    ((eq (car x) :list) (mapcar #'unwrap-fpu-ibin-ast (cdr x)))
    ((eq (car x) :list-long) (mapcar #'unwrap-fpu-ibin-ast (cddr x)))
    (t x)))

(defun extract-fpu-records-from-octets (octets)
  "Extract all PHOTON-FPU:* TMS34082 records from a FrameThrower microload .ibin
octet vector. Requires ivasm.formats to be loaded.
Returns a list of FPU-UCODE-RECORD structs."
  (let* ((parse-fn (or (find-symbol "PARSE-IBIN-STREAM" "IVASM.FORMATS")
                       (error "IVASM.FORMATS must be loaded to parse microload .ibin files")))
         (cmds-fn  (find-symbol "IBIN-PARSED-COMMANDS" "IVASM.FORMATS"))
         (parsed   (funcall parse-fn octets))
         (cmds     (funcall cmds-fn parsed))
         (data-nodes (loop for c in cmds
                           when (and (consp c)
                                     (not (member (car c) '(:version :eof :attributes))))
                           collect c)))
    (unless (>= (length data-nodes) 2)
      (error "Not a recognized FrameThrower microload .ibin container"))
    (let ((fmt-ver (unwrap-fpu-ibin-ast (first data-nodes)))
          (payload (unwrap-fpu-ibin-ast (second data-nodes))))
      (unless (and (eql fmt-ver 1) (listp payload))
        (error "Expected microload format version 1, got ~S" fmt-ver))
      (loop for rec in payload
            for idx from 0
            when (and (listp rec)
                      (integerp (first rec))
                      (stringp (second rec))
                      (>= (length (second rec)) 11)
                      (string= (subseq (second rec) 0 11) "PHOTON-FPU:"))
            collect
            (let* ((id   (first rec))
                   (name (second rec))
                   (desc (if (stringp (third rec)) (third rec) ""))
                   (ops  (cdddr rec))
                   (sec  "")
                   (top  "")
                   (base 0)
                   (word-list nil))
              (dolist (op ops)
                (when (consp op)
                  (case (first op)
                    (6 (when (stringp (second op)) (setf sec (second op))))
                    (7 (when (and (string= sec "DECLARATIONS")
                                  (string= (second op) "TOP-LEVEL-ROUTINE")
                                  (stringp (third op)))
                         (setf top (third op))))
                    (0 (when (integerp (second op))
                         (setf base (second op))
                         (setf word-list
                               (mapcar (lambda (w) (logand w #xFFFFFFFF))
                                       (cddr op))))))))
              (let ((arr (make-array (length word-list)
                                     :element-type '(unsigned-byte 32)
                                     :initial-contents word-list)))
                (make-fpu-ucode-record :index idx
                                       :id id
                                       :name name
                                       :description desc
                                       :top-routine top
                                       :base-addr base
                                       :words arr)))))))

(defun extract-fpu-records-from-file (path)
  "Read microload .ibin file at PATH and return all PHOTON-FPU:* FPU-UCODE-RECORDs."
  (let ((read-fn (find-symbol "READ-FILE-OCTETS" "IVASM.COMPAT")))
    (if read-fn
        (extract-fpu-records-from-octets (funcall read-fn path))
        (with-open-file (in path :element-type '(unsigned-byte 8))
          (let* ((len (file-length in))
                 (buf (make-array len :element-type '(unsigned-byte 8))))
            #-genera (read-sequence buf in)
            #+genera (dotimes (i len) (setf (aref buf i) (read-byte in)))
            (extract-fpu-records-from-octets buf))))))

(defun disassemble-fpu-record (rec stream &key (classify-data t))
  "Disassemble an FPU-UCODE-RECORD REC to STREAM.
Returns (VALUES code-count data-count unknown-count)."
  (disassemble-tms34082-words
   (fpu-ucode-record-words rec)
   stream
   :base-addr (fpu-ucode-record-base-addr rec)
   :classify-data classify-data
   :title (format nil "Record [~D] ~A (id=#x~8,'0X)"
                  (fpu-ucode-record-index rec)
                  (fpu-ucode-record-name rec)
                  (fpu-ucode-record-id rec))))

(defun verify-all-framethrower-fpu (microload-path &optional (stream *standard-output*))
  "Verify 100% decode coverage across CHECK-FOR-FPU and all 20 PHOTON-FPU:*
records in MICROLOAD-PATH. Returns (VALUES total-code total-data total-unknown)."
  (let ((tot-code 0)
        (tot-data 0)
        (tot-unk  0))
    (multiple-value-bind (c d u)
        (disassemble-tms34082-words +check-for-fpu-words+ nil :base-addr 0 :classify-data t)
      (incf tot-code c) (incf tot-data d) (incf tot-unk u)
      (when stream
        (format stream "  CHECK-FOR-FPU                         code=~4D  data=~4D  unknown=~D~%" c d u)))
    (dolist (rec (extract-fpu-records-from-file microload-path))
      (multiple-value-bind (c d u)
          (disassemble-fpu-record rec nil :classify-data t)
        (incf tot-code c) (incf tot-data d) (incf tot-unk u)
        (when stream
          (format stream "  [~2D] ~32A code=~4D  data=~4D  unknown=~D~%"
                  (fpu-ucode-record-index rec) (fpu-ucode-record-name rec) c d u))))
    (when stream
      (format stream "TOTAL: code=~D data=~D unknown=~D~%" tot-code tot-data tot-unk))
    (values tot-code tot-data tot-unk)))
