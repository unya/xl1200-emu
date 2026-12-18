;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: IVASM.FRAMETHROWER; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; arch/framethrower/xl8000.lisp — Weitek XL-8136 (PSU) + XL-8137 (IPU) +
;;;; Photon ASQ 56-bit microcode disassembler and microload/.sync extractor.
;;;;
;;;; Derived from:
;;;; - Weitek XL-8236 (Oct 1988) & XL-8237 (Oct 1988) & XL-Series Overview (Apr 1988)
;;;; - Confirmed Photon PCBA 170857 hardware BOM (Weitek XL-8136 + XL-8137 + Photon ASQ)
;;;; - Empirical cross-validation against Genera 8.3 FrameThrower microload-74.ibin

(in-package "IVASM.FRAMETHROWER")

;;; ---------------------------------------------------------------------------
;;; Bit Helpers
;;; ---------------------------------------------------------------------------

(defun sign-extend (val bits)
  "Sign-extend unsigned integer VAL of width BITS."
  (let ((sign (ash 1 (1- bits))))
    (if (logtest val sign)
        (- val (ash 1 bits))
        val)))

(defun reg-name (r)
  (format nil "r~D" (logand r 31)))

;;; ---------------------------------------------------------------------------
;;; Weitek XL-8136 Internal & Photon ASQ External Register Tables
;;; ---------------------------------------------------------------------------

(defun xl8136-write-internal-reg-name (ext2)
  (case ext2
    (#b00110 ".tim")
    (#b01000 ".ssr")
    (#b01010 ".iea")
    (#b01100 ".ifa")
    (#b01110 ".brk")
    (#b01111 ".ibr")
    (otherwise nil)))

(defun xl8136-read-internal-reg-name (ext2)
  (case ext2
    (#b00111 ".tim")
    (#b01001 ".ssr")
    (#b01011 ".iea")
    (#b01101 ".ifa")
    (otherwise nil)))

(defun photon-asq-ad-write-reg-name (reg5)
  "Resolve 5-bit Photon ASQ AD-bus write register index (0x00..0x1F, octal #o100..#o137)."
  (case (logand reg5 #x1F)
    (#x00 "asq:sync-control")
    (#x01 "asq:sync-test")
    (#x02 "asq:sync-timing")
    (#x04 "asq:blank-timing")
    (#x05 "asq:diff-op0")
    (#x06 "asq:diff-acc")
    (#x07 "asq:diff-op1")
    (#x09 "asq:addr-gen-op0")
    (#x0A "asq:addr-gen-ctrl")
    (#x0B "asq:addr-gen-op1")
    (#x0C "asq:addr-gen-acc")
    (#x0E "asq:addr-gen-last-edge")
    (#x10 "asq:dp-addr-acc")
    (#x11 "asq:dp-addr-inc")
    (#x12 "asq:fg-inc")
    (#x14 "asq:fg-curr-addr")
    (#x15 "asq:fg-next-addr")
    (#x16 "asq:fg-curr-count")
    (#x17 "asq:fg-next-count")
    (#x18 "asq:pix-mult-in")
    (#x19 "asq:pix-mult-prod-to-in")
    (#x1E "asq:bus-comm")
    (#x1F "asq:refresh-cnt-reset")
    (otherwise nil)))

(defun photon-asq-ext-reg-name (write-p extn sub11)
  "Resolve Symbolics Photon ASQ companion ASIC external register name from
XL-8136 external transfer fields EXTN (bits <14:11>) and SUB11 (bits <10:0>)."
  (let ((sub3 (ldb (byte 3 8) sub11)))
    (cond
      ((and (not write-p) (= extn 15) (= sub11 0))
       "asq:ila")
      ((and write-p (<= 8 extn 11) (= (logand sub11 #xFF) 0))
       (let ((reg (+ (ash (- extn 8) 3) sub3)))
         (or (photon-asq-ad-write-reg-name reg)
             (format nil "ext-w~D:#x~3,'0X" extn sub11))))
      ((and (not write-p) (<= 0 extn 3) (= (logand sub11 #xFF) 0))
       (let ((reg (+ (ash extn 3) sub3)))
         (case reg
           (#x00 "asq:sync-control")
           (#x02 "asq:sync-timing")
           (#x04 "asq:blank-timing")
           (#x06 "asq:diff-acc")
           (#x08 "asq:ad")
           (#x0A "asq:addr-gen-ctrl")
           (#x0C "asq:addr-gen-acc")
           (#x0E "asq:addr-gen-last-edge")
           (#x10 "asq:dp-addr-acc")
           (#x12 "asq:fg-inc")
           (#x14 "asq:fg-curr-addr")
           (#x16 "asq:fg-curr-count")
           (#x18 "asq:soft-matte-sum")
           (#x1A "asq:pix-mult-prod")
           (#x1C "asq:pix-mult-prod-fudged")
           (#x1E "asq:bus-comm")
           (otherwise (format nil "ext-r~D:#x~3,'0X" extn sub11)))))
      (t
       (if (= sub11 0)
           (format nil "ext~D" extn)
           (format nil "ext~D:#x~3,'0X" extn sub11))))))

;;; ---------------------------------------------------------------------------
;;; Weitek XL-8137 (IPU) 24-Bit Operation Decoder
;;; ---------------------------------------------------------------------------

(defun xl8137-cn-suffix (cn)
  (case cn
    (0 "")      ; default != 0
    (1 ".ge")   ; >= 0
    (2 ".ov")   ; overflow
    (3 ".gt")   ; > 0
    (otherwise "")))

(defun xl8137-siz-name (siz)
  (case siz
    (0 "b")
    (1 "h")
    (2 "t")
    (3 "w")
    (otherwise "?")))

(defun xl8137-fpcn-source-name (sel)
  "Decode Photon ASQ 4-way FPCN mux from coprocessor uCBUS<20:19>."
  (case (logand sel 3)
    (0 "p3-src")
    (1 "p3-dst")
    (2 "diff-sign")
    (3 "fpu-coint")
    (otherwise "?")))

(defun decode-xl8137-op (op24)
  "Decode the 24-bit Weitek XL-8137 integer/coprocessor field OP24.
Returns (VALUES mnemonic-string recognized-p coprocessor-p)."
  (let* ((top3 (ldb (byte 3 21) op24))
         (ra   (ldb (byte 5 16) op24))
         (f2   (ldb (byte 5 11) op24))  ; rc / len / ext / p
         (rb   (ldb (byte 5 0)  op24))
         (imm16 (sign-extend (ldb (byte 16 0) op24) 16))
         (uimm16 (ldb (byte 16 0) op24))
         (imm5  (sign-extend rb 5)))
    (case top3
      ;; 000: Deposit / Deposit and Merge
      (0
       (let* ((len (if (= f2 0) 32 f2))
              (shf (ldb (byte 5 6) op24))
              (m   (ldb (byte 1 5) op24)))
         (values (if (= m 0)
                     (format nil "dep ~A, ~A[~D,~D]" (reg-name ra) (reg-name rb) shf len)
                     (format nil "mrg ~A, ~A[~D,~D]" (reg-name ra) (reg-name rb) shf len))
                 t nil)))

      ;; 001: Extract (bit5=0) / Merge Immediate (bit5=1)
      (1
       (let* ((len (if (= f2 0) 32 f2))
              (shf (ldb (byte 5 6) op24))
              (imm-p (ldb (byte 1 5) op24)))
         (values (if (= imm-p 0)
                     (format nil "ext ~A, ~A[~D,~D]" (reg-name ra) (reg-name rb) shf len)
                     (format nil "mrgi ~A, ~D[~D,~D]" (reg-name ra) imm5 shf len))
                 t nil)))

      ;; 010: Load Halfword Immediate (sign-extended)
      (2
       (values (format nil "ldhi ~A, #x~4,'0X" (reg-name ra) uimm16)
               t nil))

      ;; 011: Merge Halfword High
      (3
       (values (format nil "mhwhi ~A, #x~4,'0X" (reg-name ra) uimm16)
               t nil))

      ;; 100: Dynamic Extract/Deposit/Merge (bits 10..8 = 111) OR Arithmetic
      (4
       (if (= (ldb (byte 3 8) op24) #b111)
           (let ((ext (ldb (byte 3 5) op24))
                 (len (if (= f2 0) 32 f2)))
             (case ext
               (0 (values (format nil "ddep ~A, ~A[.sar,~D]" (reg-name ra) (reg-name rb) len) t nil))
               (1 (values (format nil "ddep ~A, ~A[.sar,.flr]" (reg-name ra) (reg-name rb)) t nil))
               (2 (values (format nil "dmrg ~A, ~A[.sar,~D]" (reg-name ra) (reg-name rb) len) t nil))
               (3 (values (format nil "dmrg ~A, ~A[.sar,.flr]" (reg-name ra) (reg-name rb)) t nil))
               (4 (values (format nil "dext ~A, ~A[.sar,~D]" (reg-name ra) (reg-name rb) len) t nil))
               (5 (values (format nil "dext ~A, ~A[.sar,.flr]" (reg-name ra) (reg-name rb)) t nil))
               (otherwise (values (format nil "dfld?~D ~A, ~A" ext (reg-name ra) (reg-name rb)) nil nil))))
           (let* ((ext (ldb (byte 4 7) op24))
                  (cn  (ldb (byte 2 5) op24))
                  (suf (xl8137-cn-suffix cn))
                  (dst (reg-name f2))
                  (srca (reg-name ra))
                  (srcb (reg-name rb)))
             (case ext
               (#b0000 (values (format nil "addu~A ~A, ~A, ~A" suf dst srca srcb) t nil))
               (#b0001 (values (format nil "subu~A ~A, ~A, ~A" suf dst srcb srca) t nil))
               (#b0010 (values (format nil "addcu~A ~A, ~A, ~A" suf dst srca srcb) t nil))
               (#b0011 (values (format nil "subbu~A ~A, ~A, ~A" suf dst srcb srca) t nil))
               (#b0100 (values (format nil "addi~A ~A, ~A, ~D" suf dst srca imm5) t nil))
               (#b0101 (values (format nil "rsubi~A ~A, ~D, ~A" suf dst imm5 srca) t nil))
               (#b0110 (values (format nil "add~A ~A, ~A, ~A" suf dst srca srcb) t nil))
               (#b0111 (values (format nil "sub~A ~A, ~A, ~A" suf dst srcb srca) t nil))
               (#b1000 (values (format nil "addc0~A ~A, ~A, ~A" suf dst srca srcb) t nil))
               (#b1001 (values (format nil "subc0~A ~A, ~A, ~A" suf dst srcb srca) t nil))
               (#b1010 (values (format nil "addc~A ~A, ~A, ~A" suf dst srca srcb) t nil))
               (#b1011 (values (format nil "subb~A ~A, ~A, ~A" suf dst srcb srca) t nil))
               (#b1100 (values (format nil "addic~A ~A, ~A, ~D" suf dst srca imm5) t nil))
               (#b1101 (values (format nil "rsubic~A ~A, ~D, ~A" suf dst imm5 srca) t nil))
               (otherwise (values (format nil "arith?~D ~A, ~A, ~A" ext dst srca srcb) nil nil))))))

      ;; 101: Add Signed Immediate 10 (bit10=1) OR Logical (bit10=0)
      (5
       (if (= (ldb (byte 1 10) op24) 1)
           (let ((imm10 (sign-extend (ldb (byte 10 0) op24) 10)))
             (values (format nil "addi10 ~A, ~A, ~D" (reg-name f2) (reg-name ra) imm10) t nil))
           (let* ((ext (ldb (byte 4 6) op24))
                  (c   (ldb (byte 1 5) op24))
                  (suf (if (= c 1) ".bnz" ""))
                  (dst (reg-name f2))
                  (sa  (reg-name ra))
                  (sb  (reg-name rb)))
             (values
              (case ext
                (#b1111 (format nil "clr~A ~A" suf dst))
                (#b1110 (format nil "and~A ~A, ~A, ~A" suf dst sa sb))
                (#b1101 (format nil "andn~A ~A, ~A, ~A" suf dst sa sb))
                (#b1100 (format nil "mov~A ~A, ~A" suf dst sa))
                (#b1011 (format nil "nand2~A ~A, ~A, ~A" suf dst sb sa))
                (#b1010 (format nil "mov~A ~A, ~A" suf dst sb))
                (#b1001 (format nil "xor~A ~A, ~A, ~A" suf dst sa sb))
                (#b1000 (format nil "or~A ~A, ~A, ~A" suf dst sa sb))
                (#b0111 (format nil "nor~A ~A, ~A, ~A" suf dst sa sb))
                (#b0110 (format nil "xnor~A ~A, ~A, ~A" suf dst sa sb))
                (#b0101 (format nil "not~A ~A, ~A" suf dst sb))
                (#b0100 (format nil "orn~A ~A, ~A, ~A" suf dst sa sb))
                (#b0011 (format nil "not~A ~A, ~A" suf dst sa))
                (#b0010 (format nil "orn2~A ~A, ~A, ~A" suf dst sb sa))
                (#b0001 (format nil "nand~A ~A, ~A, ~A" suf dst sa sb))
                (#b0000 (format nil "set1~A ~A" suf dst)))
              t nil))))

      ;; 110: Load/Store Address with Signed Displacement
      (6
       (values (if (>= imm16 0)
                   (format nil "adr ~A+#x~X" (reg-name ra) imm16)
                   (format nil "adr ~A-#x~X" (reg-name ra) (- imm16)))
               t nil))

      ;; 111: Coprocessor / Address-Gen / Byte-Align / Bitwise-Merge / Perfect-Exch / Misc
      (7
       (cond
         ;; bit 10 = 0: Coprocessor operation (0xE00000 = canonical NOP;
         ;; uCBUS<20:19> selects the 4-way Photon ASQ FPCN condition mux)
         ((= (ldb (byte 1 10) op24) 0)
          (let ((fpcn (xl8137-fpcn-source-name (ldb (byte 2 19) op24))))
            (cond
              ((= op24 #xE00000)
               (values "nop" t t))
              ((= (logand op24 #xE7FFFF) #xE00000)
               (values (format nil "fpcn:~A" fpcn) t t))
              (t
               (values (format nil "cop #x~6,'0X (fpcn:~A)" op24 fpcn) t t)))))

         ;; bits 10..7 = 1111: sub-selected by bits 6..5
         ((= (ldb (byte 4 7) op24) #b1111)
          (case (ldb (byte 2 5) op24)
            ;; 00: Byte Align for Load / Store
            (0
             (let ((st-p (ldb (byte 1 14) op24))
                   (e    (ldb (byte 1 15) op24))
                   (s    (ldb (byte 1 13) op24))
                   (siz  (ldb (byte 2 11) op24)))
               (if (= st-p 0)
                   (values (format nil "algnl.~A~A ~A, ~A"
                                   (if (= s 1) "s" "u") (xl8137-siz-name siz)
                                   (reg-name ra) (reg-name rb))
                           t nil)
                   (if (= e 1)
                       (values (format nil "algns.raw.~A ~A" (xl8137-siz-name siz) (reg-name ra)) t nil)
                       (values (format nil "algns.~A~A ~A"
                                       (if (= s 1) "s" "u") (xl8137-siz-name siz) (reg-name rb))
                               t nil)))))

            ;; 01: Bitwise Merge
            (1
             (values (format nil "bmrg ~A, ~A, ~A" (reg-name f2) (reg-name ra) (reg-name rb)) t nil))

            ;; 10: Perfect Exchange
            (2
             (values (format nil "pexch ~A, ~A, ~D" (reg-name ra) (reg-name rb) f2) t nil))

            ;; 11: Multiply / Divide / Priority Encode / Housekeeping
            (3
             (case f2
               (#b00000 (values (format nil "mul ~A, ~A" (reg-name ra) (reg-name rb)) t nil))
               (#b00010 (values (format nil "div ~A, ~A" (reg-name ra) (reg-name rb)) t nil))
               (#b00011 (values (format nil "ldamal ~A, ~A" (reg-name ra) (reg-name rb)) t nil))
               (#b00100 (values (format nil "mov ~A, .al" (reg-name ra)) t nil))
               (#b00101 (values (format nil "amadd ~A, ~A" (reg-name ra) (reg-name rb)) t nil))
               (#b00110 (values (format nil "amaddis ~A, ~D" (reg-name ra) imm5) t nil))
               (#b00111 (values (if (= imm5 0)
                                    (format nil "mov ~A, .am" (reg-name ra))
                                    (format nil "amaddi ~A, ~D" (reg-name ra) imm5))
                                t nil))
               (#b01000 (values (format nil "prienc ~A, ~A" (reg-name ra) (reg-name rb)) t nil))
               (#b01010 (values (format nil "mov .flr, ~A" (reg-name rb)) t nil))
               (#b01011 (values (format nil "mov .sar, ~A" (reg-name rb)) t nil))
               (#b10000 (values (format nil "mov ~A, .psr" (reg-name ra)) t nil))
               (#b10001 (values (format nil "mov ~A, .adr" (reg-name ra)) t nil))
               (#b10010 (values (format nil "swpsr ~A, ~A" (reg-name ra) (reg-name rb)) t nil))
               (#b10011 (values (format nil "ldpsrad ~A, ~A" (reg-name ra) (reg-name rb)) t nil))
               (#b11000 (values "ad.adr" t nil))
               (#b11100 (values (format nil "swbank ~A" (reg-name ra)) t nil))
               (#b11101 (values "swbank" t nil))
               (otherwise (values (format nil "misc?~D ~A, ~A" f2 (reg-name ra) (reg-name rb)) nil nil))))))

         ;; bits 10 = 1 and bits 10..7 /= 1111: Load/Store Address or Add w/ Index/Disp
         (t
          (let ((ext (ldb (byte 3 7) op24))
                (ixs (ldb (byte 2 5) op24))
                (sa  (reg-name ra))
                (sc  (reg-name f2))
                (sb  (reg-name rb)))
            (flet ((fmt-sh (x) (if (= ixs 0) x (format nil "~A<<~D" x ixs))))
              (case ext
                (#b000 (values (format nil "adra ~A, ~A+~A" sc sa (fmt-sh sb)) t nil))
                (#b001 (values (format nil "adrai ~A, ~A+(~A)" sc sa (fmt-sh (format nil "~D" imm5))) t nil))
                (#b010 (values (format nil "adrb ~A, ~A+~A" sc sa (fmt-sh sb)) t nil))
                (#b011 (values (format nil "adrbi ~A, ~A+(~A)" sc sa (fmt-sh (format nil "~D" imm5))) t nil))
                (#b100 (values (format nil "adr ~A+~A" sa (fmt-sh sb)) t nil))
                (#b101 (values (format nil "adri ~A+(~A)" sa (fmt-sh (format nil "~D" imm5))) t nil))
                (#b110 (values (format nil "addx ~A, ~A, ~A" sc sa (fmt-sh sb)) t nil))
                (otherwise (values (format nil "adr?~D #x~6,'0X" ext op24) nil nil)))))))))))

;;; ---------------------------------------------------------------------------
;;; Weitek XL-8136 (PSU) 32-Bit Full Word Decoder
;;; ---------------------------------------------------------------------------

(defun format-target (addr &optional sym-fn)
  (let ((a (logand addr #xFFFFFFFF)))
    (if sym-fn
        (let ((sym (funcall sym-fn a)))
          (if sym
              (format nil "#x~4,'0X <~A>" a sym)
              (format nil "#x~4,'0X" a)))
        (format nil "#x~4,'0X" a))))

(defun decode-xl8136-long-00 (word)
  "Decode XL-8136 long instructions with bits <31:24> == #x00.
Returns (VALUES text recognized-p)."
  (let* ((op3  (ldb (byte 3 21) word))
         (ra   (ldb (byte 5 16) word))
         (ext2 (ldb (byte 5 11) word))
         (sub11 (ldb (byte 11 0) word))
         (cop2 (ldb (byte 2 22) word)))
    (cond
      ;; Return from interrupt 0: 00000000 x 00101 x
      ((= ext2 #b00101)
       (values "rfi0" t))

      ;; Trap immediate: 00000000 11 x 00010 imm11
      ((and (= cop2 #b11) (= ext2 #b00010))
       (values (format nil "trap #x~3,'0X" sub11) t))

      ;; Stack push: RIP (op3=000) / Coprocessor (op3=100), ext2=00000
      ((and (= op3 #b000) (= ext2 #b00000))
       (values (format nil "push ~A" (reg-name ra)) t))
      ((and (= op3 #b100) (= ext2 #b00000))
       (values "push .adbus" t))

      ;; Stack pop / copy: RIP (op3=010) / Coprocessor (op3=101)
      ((and (= op3 #b010) (= ext2 #b00000))
       (values (format nil "pop ~A" (reg-name ra)) t))
      ((and (= op3 #b101) (= ext2 #b00000))
       (values "pop .adbus" t))
      ((and (= op3 #b010) (= ext2 #b00001))
       (values (format nil "peek ~A" (reg-name ra)) t))
      ((and (= op3 #b101) (= ext2 #b00001))
       (values "peek .adbus" t))

      ;; RIP -> RCS internal or external register (op3=001)
      ((= op3 #b001)
       (if (logbitp 4 ext2)
           (values (format nil "mov ~A, ~A"
                           (reg-name ra)
                           (photon-asq-ext-reg-name t (logand ext2 15) sub11))
                   t)
           (let ((rn (xl8136-write-internal-reg-name ext2)))
             (if rn
                 (values (format nil "mov ~A, ~A" (reg-name ra) rn) t)
                 (values (format nil "xfr-w? #x~8,'0X" word) nil)))))

      ;; RCS internal or external register -> RIP (op3=011)
      ((= op3 #b011)
       (if (logbitp 4 ext2)
           (values (format nil "mov ~A, ~A"
                           (photon-asq-ext-reg-name nil (logand ext2 15) sub11)
                           (reg-name ra))
                   t)
           (let ((rn (xl8136-read-internal-reg-name ext2)))
             (if rn
                 (values (format nil "mov ~A, ~A" rn (reg-name ra)) t)
                 (values (format nil "xfr-r? #x~8,'0X" word) nil)))))

      ;; Coprocessor <-> RCS internal or external register (bits 23..22 = 11)
      ((= cop2 #b11)
       (if (logbitp 4 ext2)
           (let ((w-p (logbitp 3 ext2)))
             (values (if w-p
                         (format nil "mov .adbus, ~A"
                                 (photon-asq-ext-reg-name t (logand ext2 15) sub11))
                         (format nil "mov ~A, .adbus"
                                 (photon-asq-ext-reg-name nil (logand ext2 15) sub11)))
                     t))
           (let ((wrn (xl8136-write-internal-reg-name ext2))
                 (rrn (xl8136-read-internal-reg-name ext2)))
             (cond
               (wrn (values (format nil "mov .adbus, ~A" wrn) t))
               (rrn (values (format nil "mov ~A, .adbus" rrn) t))
               (t (values (format nil "xfr-cop? #x~8,'0X" word) nil))))))

      (t
       (values (format nil "rcs00? #x~8,'0X" word) nil)))))

(defun decode-xl8136-word (word pc &key sym-fn)
  "Decode a 32-bit Weitek XL-8136 + XL-8137 instruction WORD at address PC.
Returns (VALUES seq-text ipu-text recognized-p target-addr)."
  (let* ((u32  (logand word #xFFFFFFFF))
         (hi8  (ldb (byte 8 24) u32))
         (hi4  (ldb (byte 4 28) u32))
         (hi3  (ldb (byte 3 29) u32))
         (hi2  (ldb (byte 2 30) u32))
         (lo24 (ldb (byte 24 0) u32)))
    (cond
      ;; Long format: Subroutine call (0001 imm28)
      ((= hi4 #b0001)
       (let* ((disp (sign-extend (ldb (byte 28 0) u32) 28))
              (tgt  (+ pc disp)))
         (values (format nil "bsr ~A" (format-target tgt sym-fn)) nil t tgt)))

      ;; Long format: #x00 Intrasystem data transfer / rfi0 / trap
      ((= hi8 #x00)
       (multiple-value-bind (txt ok) (decode-xl8136-long-00 u32)
         (values txt nil ok nil)))

      ;; Long format: sob imm24 (000 00001)
      ((= hi8 #x01)
       (let* ((disp (sign-extend lo24 24))
              (tgt  (+ pc disp)))
         (values (format nil "sob ~A" (format-target tgt sym-fn)) nil t tgt)))

      ;; Long format: br imm24 (000 00010)
      ((= hi8 #x02)
       (let* ((disp (sign-extend lo24 24))
              (tgt  (+ pc disp)))
         (values (format nil "br ~A" (format-target tgt sym-fn)) nil t tgt)))

      ;; Long format: brp imm24 (000 00011)
      ((= hi8 #x03)
       (let* ((disp (sign-extend lo24 24))
              (tgt  (+ pc disp)))
         (values (format nil "brp ~A" (format-target tgt sym-fn)) nil t tgt)))

      ;; Short formats: decode 8-bit sequencer op + 24-bit XL-8137 op
      (t
       (multiple-value-bind (ipu-txt ipu-ok cop-p) (decode-xl8137-op lo24)
         (let ((seq-txt nil)
               (seq-ok t)
               (tgt nil))
           (cond
             ;; 01 c imm5: short forward branch on condition
             ;; XL-8236 p.27: if c != cond then fall through else branch
             ;; (confirmed by PHOTON-DIAGNOSTICS:Ucode-Cond-Bit-Test & Ext4-Interrupt-Test)
             ((= hi2 #b01)
              (let* ((c    (ldb (byte 1 29) u32))
                     (imm5 (ldb (byte 5 24) u32))
                     (dest (+ pc imm5)))
                (when (and cop-p (= lo24 #xE00000))
                  (setf ipu-txt "fpcn:p3-src"))
                (setf tgt dest
                      seq-txt (format nil "~A ~A"
                                      (if cop-p
                                          (if (= c 1) "bfpt" "bfpf")
                                          (if (= c 1) "bt" "bf"))
                                      (format-target dest sym-fn)))))

             ;; 001 imm5: decrement stack & short backward branch (1-extended imm5: -32..-1)
             ((= hi3 #b001)
              (let* ((imm5 (ldb (byte 5 24) u32))
                     (disp (- imm5 32))
                     (dest (+ pc disp)))
                (setf tgt dest
                      seq-txt (format nil "shsob ~A" (format-target dest sym-fn)))))

             ;; 100 imm5: short signed branch (-16..+15)
             ((= hi3 #b100)
              (let* ((disp (sign-extend (ldb (byte 5 24) u32) 5))
                     (dest (+ pc disp)))
                (setf tgt dest
                      seq-txt (format nil "shbr ~A" (format-target dest sym-fn)))))

             ;; 101 rd: Store Coprocessor
             ((= hi3 #b101)
              (setf seq-txt (format nil "stc c~D" (ldb (byte 5 24) u32))))

             ;; 110 rd: Load RIP
             ((= hi3 #b110)
              (setf seq-txt (format nil "ld ~A" (reg-name (ldb (byte 5 24) u32)))))

             ;; 111 rd: Load Coprocessor
             ((= hi3 #b111)
              (setf seq-txt (format nil "ldc c~D" (ldb (byte 5 24) u32))))

             ;; 000 xxxxx: fixed short sequencer ops
             (t
              (case hi8
                (#x04 (setf seq-txt "rfi1"))
                (#x05 (setf seq-txt "revneut"))
                (#x06 (setf seq-txt "cont"))
                (#x07 (setf seq-txt "loop"))
                (#x08
                 (when (and cop-p (= lo24 #xE00000))
                   (setf ipu-txt "fpcn:p3-src"))
                 (setf seq-txt (if cop-p "endloop.fpf" "endloop.f")))
                (#x09 (setf seq-txt "st"))
                (#x0A (setf seq-txt "bsrstk"))
                (#x0B (setf seq-txt "ovneut"))
                (#x0C
                 (when (and cop-p (= lo24 #xE00000))
                   (setf ipu-txt "fpcn:p3-src"))
                 (setf seq-txt (if cop-p "endloop.fpt" "endloop.t")))
                (#x0D (setf seq-txt "rts"))
                (#x0E (setf seq-txt "brstkp"))
                (#x0F (setf seq-txt "ovneuti"))
                (otherwise
                 (setf seq-txt (format nil "seq?#x~2,'0X" hi8)
                       seq-ok nil)))))
           (values seq-txt ipu-txt (and seq-ok ipu-ok) tgt)))))))

;;; ---------------------------------------------------------------------------
;;; Photon Bank 1 (24-bit Horizontal Control Word, uInstruction<55:32>) Decoder
;;; ---------------------------------------------------------------------------

(defun decode-photon-umem-dp (md)
  "Decode 6-bit uMEM/DP<5:0> field (Bank 1 <5:0>) when uALT-AD-BUS-ADDR<23>=0."
  (let ((grp (ldb (byte 2 4) md))
        (sub (ldb (byte 4 0) md)))
    (case grp
      ;; Group 0: Miscellaneous display memory & DP control
      (0
       (case sub
         (0 nil)
         (1 "dp-wr")
         (2 "dp-rd")
         (3 "ras-rd")
         (4 "ras-wr")
         (5 "precharge")
         (6 "rst-src")
         (7 "rst-msk")
         (8 "rst-dst")
         (9 "rst-all")
         (10 "pop-sd")
         (11 "pop-msk")
         (12 "pop-all")
         (otherwise (format nil "mem-spare=#o~2,'0O" md))))
      ;; Group 1: Explicit-RAS (authoritative asq_mem_dp §9.7.2: <3>=CAS <2>=WE <1>=DT/OE)
      (1
       (let ((flags nil))
         (when (logbitp 3 sub) (push "cas" flags))
         (when (logbitp 2 sub) (push "we" flags))
         (when (logbitp 1 sub) (push "dtoe" flags))
         (when (logbitp 0 sub) (push "b0" flags))
         (if flags
             (format nil "eras(~{~A~^,~})" (nreverse flags))
             "eras")))
      ;; Group 2: CAS-read
      (2
       (cond
         ((= sub 1) "cas-rd:push-src")
         ((= sub 2) "cas-rd:push-msk")
         ((= sub 3) "cas-rd:push-dst")
         ((= sub 8) "cas-rd:bus")
         ((>= sub 8) (format nil "cas-rd:bus+~D" (- sub 8)))
         (t (format nil "cas-rd:spare=#o~2,'0O" md))))
      ;; Group 3: CAS-write (<3>=pop-sd <2>=pop-msk <1>=e1 <0>=e2)
      (3
       (let ((flags nil)
             (pop-sd (logbitp 3 sub))
             (pop-msk (logbitp 2 sub)))
         (cond
           ((and pop-sd pop-msk) (push "pop-all" flags))
           (pop-sd (push "pop-sd" flags))
           (pop-msk (push "pop-msk" flags)))
         (when (logbitp 1 sub) (push "e1" flags))
         (when (logbitp 0 sub) (push "e2" flags))
         (if flags
             (format nil "cas-wr(~{~A~^,~})" (nreverse flags))
             "cas-wr"))))))

(defun decode-photon-pixel-path (pp7)
  "Decode 7-bit uPIXEL-PATH<6:0> field (Bank 1 <13:7>).
uPIXEL-PATH<6:4>: 0=ad, 1=src, 2=msk, 3=dst, 4=zero, 5=ones, 6=draw, 7=p3-rx.
uPIXEL-PATH<3>: dp-msk, <2>: p3-tx, <1:0>: 1=fg, 2=bg, 3=matte."
  (when (/= pp7 0)
    (let* ((src-code (ldb (byte 3 4) pp7))
           (src-name (svref #("ad" "src" "msk" "dst" "zero" "ones" "draw" "p3-rx") src-code))
           (dp-msk   (logbitp 3 pp7))
           (p3-tx    (logbitp 2 pp7))
           (mult-dst (ldb (byte 2 0) pp7))
           (dsts     nil))
      (case mult-dst
        (1 (push "fg" dsts))
        (2 (push "bg" dsts))
        (3 (push "matte" dsts)))
      (when dp-msk (push "dp-msk" dsts))
      (when p3-tx  (push "p3-tx" dsts))
      (if dsts
          (format nil "pix(~A->~{~A~^,~})" src-name (nreverse dsts))
          (format nil "pix(~A)" src-name)))))

(defun decode-photon-bank1 (b1)
  "Decode non-zero 24-bit Photon MICROCODE-BANK-1 horizontal control fields
(uInstruction<55:32>) into a list of primary-spec symbolic tags."
  (let ((w (logand b1 #xFFFFFF))
        (tags nil))
    (when (/= w 0)
      ;; <23> uALT-AD-BUS-ADDR overrides uMEM/DP<5:0> as AD-bus write 0o100|<4:0>
      (let ((alt-ad (logbitp 23 w))
            (mem-dp (ldb (byte 6 0) w)))
        (if alt-ad
            (let* ((reg5 (logand mem-dp #x1F))
                   (rname (or (photon-asq-ad-write-reg-name reg5)
                              (format nil "ad-w#o~3,'0O" (+ #o100 reg5)))))
              (push (format nil "alt-ad-wr:~A" rname) tags)
              (when (logbitp 5 mem-dp)
                (push "alt-ad-b5" tags)))
            (let ((md-tag (decode-photon-umem-dp mem-dp)))
              (when md-tag (push md-tag tags)))))
      ;; <6> uNO-PREEMPT
      (when (logbitp 6 w) (push "no-preempt" tags))
      ;; <13:7> uPIXEL-PATH<6:0>
      (let ((pp-tag (decode-photon-pixel-path (ldb (byte 7 7) w))))
        (when pp-tag (push pp-tag tags)))
      ;; <15:14> uPIXEL-PIPE<1:0>
      (case (ldb (byte 2 14) w)
        (1 (push "pipe-sd" tags))
        (2 (push "pipe-msk" tags))
        (3 (push "pipe-all" tags)))
      ;; <16> uDP-ADDR-GEN
      (when (logbitp 16 w) (push "dp-agen" tags))
      ;; <17> uDIFF-ENG
      (when (logbitp 17 w) (push "diff-eng" tags))
      ;; <20:18> uMISC<2:0> (3-bit enum)
      (case (ldb (byte 3 18) w)
        (1 (push "loc-wr" tags))
        (2 (push "loc-rd" tags))
        (3 (push "sync-ack" tags))
        (4 (push "bus-irq-ack" tags))
        (5 (push "dsf" tags))
        (6 (push "soft-matte-dbus" tags))
        (7 (push "fg-ack" tags)))
      ;; <21> uADDR-GEN
      (when (logbitp 21 w) (push "addr-gen" tags))
      ;; <22> spare
      (when (logbitp 22 w) (push "spare-b22" tags)))
    (nreverse tags)))

(defun format-asq-instruction (b0 b1 pc &key sym-fn)
  "Format a 56-bit Photon ASQ instruction (B0 = 32-bit XL-8136/8137, B1 = 24-bit Bank 1)
as a single human-readable assembly line."
  (multiple-value-bind (seq ipu ok tgt) (decode-xl8136-word b0 pc :sym-fn sym-fn)
    (declare (ignore tgt))
    (let* ((b1-tags (decode-photon-bank1 b1))
           (main-str (cond
                       ((null ipu) seq)
                       ((and (string= seq "cont") (not (string= ipu "nop"))) ipu)
                       ((and (string= seq "cont") (string= ipu "nop")) "nop")
                       ((string= ipu "nop") seq)
                       (t (format nil "~A ; ~A" seq ipu))))
           (b1-str (if b1-tags
                       (format nil "  [b1=#x~6,'0X: ~{~A~^ ~}]" (logand b1 #xFFFFFF) b1-tags)
                       (if (/= (logand b1 #xFFFFFF) 0)
                           (format nil "  [b1=#x~6,'0X]" (logand b1 #xFFFFFF))
                           ""))))
      (values (format nil "  #x~4,'0X: ~8,'0X ~6,'0X  ~A~A~A"
                      pc (logand b0 #xFFFFFFFF) (logand b1 #xFFFFFF)
                      main-str b1-str (if ok "" "  ; [UNKNOWN]"))
              ok))))

;;; ---------------------------------------------------------------------------
;;; Microload (.ibin) & IFEP (.sync) Container Extractor
;;; ---------------------------------------------------------------------------

(defstruct asq-ucode-record
  index
  id
  name
  description
  (kind :asq) ; :asq, :avp-ntsc, or :avp-universal
  bank0       ; (simple-array (unsigned-byte 32) (*)) or nil
  bank1       ; (simple-array (unsigned-byte 32) (*)) or nil
  loaded-mask ; (simple-array boolean (*)) or nil
  word-count
  symbols)    ; list of (phys-addr length name) sorted by phys-addr

(defun unwrap-ibin-ast (x)
  "Recursively unwrap ivasm.formats::parse-ibin-stream AST nodes to plain Lisp values."
  (cond
    ((not (consp x)) x)
    ((eq (car x) :imm) (second x))
    ((eq (car x) :fix32) (logand (second x) #xFFFFFFFF))
    ((eq (car x) :str)
     (let ((v (second x)))
       (if (and (consp v) (eq (car v) :bytes))
           (map 'string #'code-char (cdr v))
           v)))
    ((eq (car x) :list) (mapcar #'unwrap-ibin-ast (cdr x)))
    ((eq (car x) :list-long) (mapcar #'unwrap-ibin-ast (cddr x)))
    (t x)))

(defun extract-asq-records-from-octets (octets)
  "Extract Photon ASQ microcode records from either microload-*.ibin or i328-framethrower.sync.
Returns a list of ASQ-UCODE-RECORD structs."
  (let* ((parsed (funcall (find-symbol "PARSE-IBIN-STREAM" "IVASM.FORMATS") octets))
         (cmds   (funcall (find-symbol "IBIN-PARSED-COMMANDS" "IVASM.FORMATS") parsed))
         (data-nodes (loop for c in cmds
                           when (and (consp c)
                                     (not (member (car c) '(:version :eof :attributes))))
                           collect c)))
    (unless (>= (length data-nodes) 2)
      (error "Not a recognized FrameThrower microload or IFEP .sync container"))
    (let ((fmt-ver (unwrap-ibin-ast (first data-nodes)))
          (payload (unwrap-ibin-ast (second data-nodes))))
      (cond
        ;; Format 1: microload-74.ibin (list of 344 microcode records)
        ((and (eql fmt-ver 1) (listp payload))
         (loop for rec in payload
               for idx from 0
               when (and (listp rec) (integerp (first rec)) (stringp (second rec)))
               collect
               (let* ((id   (first rec))
                      (name (second rec))
                      (desc (if (stringp (third rec)) (third rec) ""))
                      (ops  (cdddr rec))
                      (b0   (make-array 32768 :element-type '(unsigned-byte 32) :initial-element 0))
                      (b1   (make-array 32768 :element-type '(unsigned-byte 32) :initial-element 0))
                      (ld   (make-array 32768 :initial-element nil))
                      (wcnt 0)
                      (kind :asq)
                      (avp-p (or (search "NTSC/PAL-AVP:" name)
                                 (search "UNIVERSAL-AVP:" name)))
                      (sec  "")
                      (paddrs (make-hash-table :test #'equal))
                      (lens   (make-hash-table :test #'equal)))
                 (when avp-p
                   (setf kind (if (search "UNIVERSAL-AVP:" name) :avp-universal :avp-ntsc)))
                 (dolist (op ops)
                   (when (consp op)
                     (case (first op)
                       (6 (when (stringp (second op)) (setf sec (second op))))
                       (7 (cond
                            ((and (or (string= sec "MICROCODE-PHYSICAL-ADDRESS")
                                      (string= sec "SYNC-SEQUENCER-BANK-0-PHYSICAL-ADDRESS")
                                      (string= sec "SYNC-SEQUENCER-LOW-BANK-1-PHYSICAL-ADDRESS"))
                                  (integerp (third op)))
                             (setf (gethash (second op) paddrs) (third op)))
                            ((and (or (string= sec "MICROCODE-FUNCTION-LENGTH")
                                      (string= sec "SYNC-SEQUENCER-BANK-0-FUNCTION-LENGTH")
                                      (string= sec "SYNC-SEQUENCER-LOW-BANK-1-FUNCTION-LENGTH"))
                                  (integerp (third op)))
                             (setf (gethash (second op) lens) (third op)))))
                       (0 (let ((off (second op)) (ws (cddr op)))
                            (when (integerp off)
                              (cond
                                ((and avp-p (>= off #x0) (< off #x2000))
                                 (loop for w in ws for a from off
                                       while (< a 8192) do
                                         (setf (aref b0 a) (logand w #xFFFFFFFF))
                                         (unless (aref ld a)
                                           (setf (aref ld a) t)
                                           (incf wcnt))))
                                ((and (eq kind :avp-universal) (>= off #x2000) (< off #x4000))
                                 (loop for w in ws for a from (- off #x2000)
                                       while (< a 8192) do
                                         (setf (aref b1 a) (logand w #xFFFFFFFF))))
                                ((and (>= off #x80000) (< off #x88000))
                                 (loop for w in ws for a from (- off #x80000)
                                       while (< a 32768) do
                                         (setf (aref b0 a) (logand w #xFFFFFFFF))
                                         (unless (aref ld a)
                                           (setf (aref ld a) t)
                                           (incf wcnt))))
                                ((and (>= off #xC0000) (< off #xC8000))
                                 (loop for w in ws for a from (- off #xC0000)
                                       while (< a 32768) do
                                         (setf (aref b1 a) (logand w #xFFFFFF)))))))))))
                 (let ((syms nil))
                   (maphash (lambda (k v)
                              (push (list v (gethash k lens 0) k) syms))
                            paddrs)
                   (setf syms (sort syms #'< :key #'first))
                   (make-asq-ucode-record :index idx
                                          :id id
                                          :name name
                                          :description desc
                                          :kind kind
                                          :bank0 (if (> wcnt 0) b0 nil)
                                          :bank1 (if (> wcnt 0) b1 nil)
                                          :loaded-mask (if (> wcnt 0) ld nil)
                                          :word-count wcnt
                                          :symbols syms)))))

        ;; Format 2: i328-framethrower.sync (IFEP sync profiles)
        ((and (eql fmt-ver 2) (listp payload))
         (let ((out nil) (idx 0))
           (dolist (prof payload)
             (when (and (listp prof) (integerp (first prof)) (stringp (second prof))
                        (> (first prof) 0) (listp (fourth prof)))
               (let* ((pid   (first prof))
                      (pname (second prof))
                      (pdesc (if (stringp (third prof)) (third prof) ""))
                      (banks (fourth prof))
                      (b0 (make-array 32768 :element-type '(unsigned-byte 32) :initial-element 0))
                      (b1 (make-array 32768 :element-type '(unsigned-byte 32) :initial-element 0))
                      (ld (make-array 32768 :initial-element nil))
                      (wcnt 0))
                 (dolist (bank-entry banks)
                   (when (and (listp bank-entry) (integerp (first bank-entry)))
                     (let* ((bank-no (first bank-entry))
                            (target  (if (= bank-no 0) b0 b1))
                            (mark-p  (= bank-no 0)))
                       (dolist (seg (cdr bank-entry))
                         (when (and (listp seg) (integerp (first seg)) (listp (third seg)))
                           (let ((base (logand (first seg) #x7FFF)))
                             (loop for w in (third seg) for a from base while (< a 32768) do
                               (setf (aref target a)
                                     (if (= bank-no 0)
                                         (logand w #xFFFFFFFF)
                                         (logand w #xFFFFFF)))
                               (when (and mark-p (not (aref ld a)))
                                 (setf (aref ld a) t)
                                 (incf wcnt)))))))))
                 (push (make-asq-ucode-record :index idx
                                              :id pid
                                              :name (format nil "IFEP-SYNC:~A" pname)
                                              :description pdesc
                                              :bank0 b0
                                              :bank1 b1
                                              :loaded-mask ld
                                              :word-count wcnt
                                              :symbols nil)
                       out)
                 (incf idx))))
           (nreverse out)))

        (t
         (error "Unsupported FrameThrower microcode container version ~S" fmt-ver))))))

(defun asq-pattern-match-p (text pattern)
  "Case-insensitive substring or '*' wildcard glob matcher."
  (let ((s (string-upcase text))
        (p (string-upcase pattern)))
    (if (not (position #\* p))
        (not (null (search p s)))
        (labels ((match (sidx pidx)
                   (cond
                     ((= pidx (length p)) (= sidx (length s)))
                     ((char= (char p pidx) #\*)
                      (or (match sidx (1+ pidx))
                          (and (< sidx (length s)) (match (1+ sidx) pidx))))
                     ((and (< sidx (length s)) (char= (char s sidx) (char p pidx)))
                      (match (1+ sidx) (1+ pidx)))
                     (t nil))))
          (match 0 0)))))

(defun make-asq-sym-resolver (symbols)
  "Return a function (lambda (addr) ...) resolving ADDR to \"NAME\" or \"NAME+#xOFF\"."
  (let ((exact (make-hash-table :test #'eql))
        (ranges nil))
    (dolist (entry symbols)
      (destructuring-bind (addr len name) entry
        (unless (gethash addr exact)
          (setf (gethash addr exact) name))
        (when (> len 0)
          (push (list addr (+ addr len) name) ranges))))
    (setf ranges (nreverse ranges))
    (lambda (addr)
      (or (gethash addr exact)
          (loop for (lo hi name) in ranges
                when (and (>= addr lo) (< addr hi))
                return (format nil "~A+#x~X" name (- addr lo)))))))

(defun disassemble-asq-record (rec stream &key fn-filters summary-p)
  "Disassemble ASQ-UCODE-RECORD REC to STREAM (or print symbol summary if SUMMARY-P).
Returns (VALUES total-words unknown-words)."
  (let ((b0 (asq-ucode-record-bank0 rec))
        (b1 (asq-ucode-record-bank1 rec))
        (ld (asq-ucode-record-loaded-mask rec))
        (kind (asq-ucode-record-kind rec))
        (syms (asq-ucode-record-symbols rec))
        (total 0)
        (unknown 0))
    (format stream "; =========================================================================~%")
    (format stream "; Record [~D] ~A (id=#x~8,'0X, ~D ~A words, ~D symbols)~%"
            (asq-ucode-record-index rec) (asq-ucode-record-name rec)
            (asq-ucode-record-id rec) (asq-ucode-record-word-count rec)
            (if (eq kind :asq) "ASQ" "AVP") (length syms))
    (format stream "; Core: ~A~%"
            (case kind
              (:avp-ntsc "AMD Am2910A Sync Sequencer (NTSC/PAL-AVP 32-bit)")
              (:avp-universal "AMD Am2910A Sync Sequencer (UNIVERSAL-AVP 64-bit Low+High)")
              (otherwise "Weitek XL-8136 (PSU) + XL-8137 (IPU) + Photon ASQ 24-bit Bank 1")))
    (format stream "; =========================================================================~%")
    (when (null b0)
      (format stream "; (No ASQ Bank 0/1 words in this record — scratchpad/FPU/AVP only)~%~%")
      (return-from disassemble-asq-record (values 0 0)))
    (when summary-p
      (if syms
          (dolist (s syms)
            (destructuring-bind (addr len name) s
              (when (or (null fn-filters)
                        (some (lambda (pat) (asq-pattern-match-p name pat)) fn-filters))
                (format stream "  #x~4,'0X  len=~4D  ~A~%" addr len name))))
          (let ((in-run nil) (run-start 0))
            (loop for a from 0 to 32768 do
              (let ((present (and (< a 32768) (aref ld a))))
                (cond
                  ((and present (not in-run)) (setf in-run t run-start a))
                  ((and (not present) in-run)
                   (setf in-run nil)
                   (format stream "  segment #x~4,'0X..#x~4,'0X (~D words)~%"
                           run-start (1- a) (- a run-start))))))))
      (terpri stream)
      (return-from disassemble-asq-record (values (asq-ucode-record-word-count rec) 0)))

    (let ((sym-fn (make-asq-sym-resolver syms)))
      (cond
        ;; Filtered by --fn patterns: print matching symbol ranges
        (fn-filters
         (dolist (s syms)
           (destructuring-bind (addr len name) s
             (when (some (lambda (pat) (asq-pattern-match-p name pat)) fn-filters)
               (format stream "~%; --- ~A @#x~4,'0X (len ~D) ---~%" name addr len)
               (loop for a from addr below (min 32768 (+ addr (max 1 len))) do
                 (when (aref ld a)
                   (multiple-value-bind (line ok)
                       (if (eq kind :asq)
                           (format-asq-instruction (aref b0 a) (aref b1 a) a :sym-fn sym-fn)
                           (format-avp2910-instruction (aref b0 a) (aref b1 a) a
                                                       :universal-p (eq kind :avp-universal)))
                     (incf total)
                     (unless ok (incf unknown))
                     (write-line line stream))))))))
        ;; Full record disassembly (every loaded address with symbol labels)
        (t
         (let ((exact (make-hash-table :test #'eql)))
           (dolist (s syms)
             (push s (gethash (first s) exact)))
           (let ((prev-loaded nil))
             (loop for a from 0 below 32768 do
               (cond
                 ((aref ld a)
                  (unless prev-loaded
                    (format stream "~%; --- segment @#x~4,'0X ---~%" a))
                  (dolist (s (reverse (gethash a exact)))
                    (format stream "~%; ~A (len ~D):~%" (third s) (second s)))
                  (multiple-value-bind (line ok)
                      (if (eq kind :asq)
                          (format-asq-instruction (aref b0 a) (aref b1 a) a :sym-fn sym-fn)
                          (format-avp2910-instruction (aref b0 a) (aref b1 a) a
                                                      :universal-p (eq kind :avp-universal)))
                    (incf total)
                    (unless ok (incf unknown))
                    (write-line line stream))
                  (setf prev-loaded t))
                 (t
                  (setf prev-loaded nil)))))))))
    (format stream "~%; Disassembled ~D words (~D unknown)~%~%" total unknown)
    (values total unknown)))

;;; ---------------------------------------------------------------------------
;;; Deterministic Stock Microcode FNV-1a Hash Manifest Generator (Gate 0)
;;; ---------------------------------------------------------------------------

(defun fnv1a-asq-region (bank0 bank1 start end)
  "Compute deterministic 64-bit FNV-1a over ASQ microcode addresses START..END inclusive.
Matches ft_fnv1a_ucode_region() in emu/src/ft_internal.h:
  offset = 0xCBF29CE484222325, prime = 0x100000001B3
  For each addr in START..END: hash Bank 0 (32-bit LE), then (Bank 1 & 0x00FFFFFF) (32-bit LE)."
  (let ((h #xCBF29CE484222325)
        (prime #x100000001B3)
        (mask #xFFFFFFFFFFFFFFFF))
    (flet ((mix-u32 (w)
             (dotimes (i 4)
               (setf h (logxor h (ldb (byte 8 (* i 8)) w)))
               (setf h (logand (* h prime) mask)))))
      (loop for a from start to end do
        (mix-u32 (logand (aref bank0 a) #xFFFFFFFF))
        (mix-u32 (logand (aref bank1 a) #x00FFFFFF))))
    h))

(defun asq-record-loaded-ranges (rec start end)
  "Return a concise string listing loaded address ranges within START..END."
  (let ((ld (asq-ucode-record-loaded-mask rec))
        (runs nil)
        (in-run nil)
        (run-start 0))
    (loop for a from start to (1+ end) do
      (let ((present (and (<= a end) ld (aref ld a))))
        (cond
          ((and present (not in-run))
           (setf in-run t run-start a))
          ((and (not present) in-run)
           (setf in-run nil)
           (push (format nil "0x~4,'0X..0x~4,'0X (~D w)"
                         run-start (1- a) (- a run-start))
                 runs)))))
    (if runs
        (format nil "~{~A~^, ~}" (nreverse runs))
        "empty")))

(defun compute-framethrower-stock-manifest (microload-path &optional ifep-sync-path)
  "Compute deterministic FNV-1a Main (0x0000..0x7BFF) and Sync (0x7C00..0x7FFF)
hash manifests from stock microload-74.ibin and optional i328-framethrower.sync.~1~.
Returns (VALUES main-entries sync-entries) where each entry is (hash label-list)."
  (let* ((recs (extract-asq-records-from-octets (read-file-octets microload-path)))
         (ifep (when (and ifep-sync-path (probe-file ifep-sync-path))
                 (first (extract-asq-records-from-octets (read-file-octets ifep-sync-path)))))
         (z0 (make-array 32768 :element-type '(unsigned-byte 32) :initial-element 0))
         (z1 (make-array 32768 :element-type '(unsigned-byte 32) :initial-element 0))
         (main-recs (remove-if-not
                     (lambda (r)
                       (and (asq-ucode-record-bank0 r)
                            (search "PHOTON-MAIN:" (string-upcase (asq-ucode-record-name r)))))
                     recs))
         (sync-recs (remove-if-not
                     (lambda (r)
                       (and (asq-ucode-record-bank0 r)
                            (search "PHOTON-SYNC:" (string-upcase (asq-ucode-record-name r)))))
                     recs))
         (main-order nil)
         (main-map (make-hash-table :test #'eql))
         (sync-order nil)
         (sync-map (make-hash-table :test #'eql)))
    (flet ((add-main (h desc)
             (unless (gethash h main-map) (push h main-order))
             (push desc (gethash h main-map)))
           (add-sync (h desc)
             (unless (gethash h sync-map) (push h sync-order))
             (push desc (gethash h sync-map))))
      ;; 1. All-zero banks (unit tests)
      (add-main (fnv1a-asq-region z0 z1 #x0000 #x7BFF) "ALL-ZERO (0x0000..0x7BFF)")
      (add-sync (fnv1a-asq-region z0 z1 #x7C00 #x7FFF) "ALL-ZERO (0x7C00..0x7FFF)")

      ;; 2. Stock Photon-Main-Microcode records (Rev 1 & Rev 2)
      (dolist (mr main-recs)
        (let* ((hw-ver (ldb (byte 3 21) (asq-ucode-record-id mr)))
               (idx (asq-ucode-record-index mr))
               (b0 (asq-ucode-record-bank0 mr))
               (b1 (asq-ucode-record-bank1 mr)))
          (add-main (fnv1a-asq-region b0 b1 #x0000 #x7BFF)
                    (format nil "Rec[~D] ~A Rev~D [~A]"
                            idx (asq-ucode-record-name mr) hw-ver
                            (asq-record-loaded-ranges mr #x0000 #x7BFF)))
          ;; Main records also write INTR-VECTOR-BLOCK at 0x7F84..0x7FC0 (61 words)
          (add-sync (fnv1a-asq-region b0 b1 #x7C00 #x7FFF)
                    (format nil "Rec[~D] ~A Rev~D main-only [~A]"
                            idx (asq-ucode-record-name mr) hw-ver
                            (asq-record-loaded-ranges mr #x7C00 #x7FFF)))))

      ;; 3. IFEP i328-framethrower.sync.~1~ (writes both 0x0000..0x0165 and 0x7F84..0x7FBF)
      (when ifep
        (let ((b0 (asq-ucode-record-bank0 ifep))
              (b1 (asq-ucode-record-bank1 ifep)))
          (add-main (fnv1a-asq-region b0 b1 #x0000 #x7BFF)
                    (format nil "~A [~A]"
                            (asq-ucode-record-name ifep)
                            (asq-record-loaded-ranges ifep #x0000 #x7BFF)))
          (add-sync (fnv1a-asq-region b0 b1 #x7C00 #x7FFF)
                    (format nil "~A [~A]"
                            (asq-ucode-record-name ifep)
                            (asq-record-loaded-ranges ifep #x7C00 #x7FFF)))))

      ;; 4. All 62 Photon-Sync-Microcode programs:
      ;;    (a) Overlaid on matching Rev1/Rev2 Photon-Main INTR-VECTOR-BLOCK (authentic Genera load)
      ;;    (b) Standalone (0x7F84..0x7FC0 zeroed, for isolated sync loads/unit tests)
      (let ((main-by-rev (make-hash-table :test #'eql)))
        (dolist (mr main-recs)
          (setf (gethash (ldb (byte 3 21) (asq-ucode-record-id mr)) main-by-rev) mr))
        (dolist (sr sync-recs)
          (let* ((hw-ver (ldb (byte 3 21) (asq-ucode-record-id sr)))
                 (idx (asq-ucode-record-index sr))
                 (sb0 (asq-ucode-record-bank0 sr))
                 (sb1 (asq-ucode-record-bank1 sr))
                 (sld (asq-ucode-record-loaded-mask sr))
                 (mr (gethash hw-ver main-by-rev)))
            (when mr
              (let ((cb0 (copy-seq (asq-ucode-record-bank0 mr)))
                    (cb1 (copy-seq (asq-ucode-record-bank1 mr))))
                (loop for a from #x7C00 to #x7FFF when (aref sld a) do
                  (setf (aref cb0 a) (aref sb0 a)
                        (aref cb1 a) (aref sb1 a)))
                (add-sync (fnv1a-asq-region cb0 cb1 #x7C00 #x7FFF)
                          (format nil "Rec[~D] ~A Rev~D + Main-Rev~D [~A + 0x7F84..0x7FC0]"
                                  idx (asq-ucode-record-name sr) hw-ver hw-ver
                                  (asq-record-loaded-ranges sr #x7C00 #x7FFF)))))))
        (dolist (sr sync-recs)
          (let* ((hw-ver (ldb (byte 3 21) (asq-ucode-record-id sr)))
                 (idx (asq-ucode-record-index sr))
                 (sb0 (asq-ucode-record-bank0 sr))
                 (sb1 (asq-ucode-record-bank1 sr)))
            (add-sync (fnv1a-asq-region sb0 sb1 #x7C00 #x7FFF)
                      (format nil "Rec[~D] ~A Rev~D standalone [~A]"
                              idx (asq-ucode-record-name sr) hw-ver
                              (asq-record-loaded-ranges sr #x7C00 #x7FFF)))))))

    (values
     (loop for h in (nreverse main-order)
           collect (list h (nreverse (gethash h main-map))))
     (loop for h in (nreverse sync-order)
           collect (list h (nreverse (gethash h sync-map)))))))

(defun emit-framethrower-hash-manifest-c (microload-path &optional ifep-sync-path (stream *standard-output*))
  "Emit copy-ready ISO C11 static const uint64_t stock FNV-1a manifest tables."
  (multiple-value-bind (main-entries sync-entries)
      (compute-framethrower-stock-manifest microload-path ifep-sync-path)
    (format stream "/* Generated by ivasm.framethrower:emit-framethrower-hash-manifest-c */~%")
    (format stream "/* 64-bit FNV-1a (offset=0xCBF29CE484222325, prime=0x100000001B3): */~%")
    (format stream "/* per word addr=start..end: Bank0 LE32, then (Bank1 & 0x00FFFFFF) LE32 */~%~%")
    (format stream "#define FT_UCODE_HASH_ZERO_MAIN UINT64_C(0x~16,'0X)~%" (first (first main-entries)))
    (format stream "#define FT_UCODE_HASH_ZERO_SYNC UINT64_C(0x~16,'0X)~%~%" (first (first sync-entries)))
    (format stream "static const uint64_t k_ft_stock_main_hashes[~D] = {~%" (length main-entries))
    (dolist (e main-entries)
      (format stream "    UINT64_C(0x~16,'0X), /* ~{~A~^ ; ~} */~%" (first e) (second e)))
    (format stream "};~%~%")
    (format stream "static const uint64_t k_ft_stock_sync_hashes[~D] = {~%" (length sync-entries))
    (dolist (e sync-entries)
      (format stream "    UINT64_C(0x~16,'0X), /* ~{~A~^ ; ~} */~%" (first e) (second e)))
    (format stream "};~%")
    (values (length main-entries) (length sync-entries))))

(eval-when (:compile-toplevel :load-toplevel :execute)
  (export '(photon-asq-ad-write-reg-name
            xl8137-fpcn-source-name
            fnv1a-asq-region
            compute-framethrower-stock-manifest
            emit-framethrower-hash-manifest-c)
          (find-package '#:ivasm.framethrower)))
