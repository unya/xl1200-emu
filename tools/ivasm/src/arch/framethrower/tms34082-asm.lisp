;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: IVASM.FRAMETHROWER; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; arch/framethrower/tms34082-asm.lisp — Texas Instruments TMS34082 Graphics
;;;; Floating-Point Processor (Host-Independent Mode) 32-Bit Assembler.
;;;;
;;;; Assembles symbolic Lisp S-expressions into 32-bit TMS34082 instructions with
;;;; label & address resolution, round-trip verified against tms34082-decode-word.

(in-package "IVASM.FRAMETHROWER")

;;; ---------------------------------------------------------------------------
;;; Operand & Register Parsing Helpers
;;; ---------------------------------------------------------------------------

(defun tms34082-reg-index (name)
  "Look up 5-bit TMS34082 register index (0..31) by name (case-insensitive)."
  (let ((u (string-upcase (string name))))
    (position u *tms34082-reg-names* :test #'string=)))

(defun tms34082-split-reg-mod (sym)
  "Split RA0.VF -> (VALUES \"RA0\" \"VF\"), RA0 -> (VALUES \"RA0\" \"\")."
  (let* ((s (string-upcase (string sym)))
         (dot (position #\. s)))
    (if dot
        (values (subseq s 0 dot) (subseq s (1+ dot)))
        (values s ""))))

(defun tms34082-parse-ts (mod ctx)
  "Parse move type/size suffix I/F/D -> 2-bit TS (0/2/3)."
  (cond
    ((or (string= mod "I") (string= mod "")) 0)
    ((string= mod "F") 2)
    ((string= mod "D") 3)
    (t (error "Invalid TMS34082 move type suffix .~A in ~S (expected .i, .f, .d)" mod ctx))))

(defun tms34082-parse-fpu-src (sym side fb-name ctx)
  "Parse an FPU source operand like RA0.F, RB2.VF, MULFB.F, ONE.D, C.I.
SIDE is :A (RA0..RA9) or :B (RB0..RB9).
Returns (VALUES reg4 fb-p abs-p wrap-p type-char)."
  (multiple-value-bind (base mod) (tms34082-split-reg-mod sym)
    (let ((fb-p nil)
          (reg4 0)
          (abs-p nil)
          (wrap-p nil)
          (type-ch #\F))
      (cond
        ((string= base (string-upcase fb-name))
         (setf fb-p t reg4 0))
        ((string= base "C")   (setf reg4 10))
        ((string= base "CT")  (setf reg4 11))
        ((string= base "LAD") (setf reg4 12))
        ((string= base "ONE") (setf reg4 13))
        (t
         (let ((idx (tms34082-reg-index base)))
           (unless idx
             (error "Unknown TMS34082 FPU source ~S in ~S" sym ctx))
           (if (eq side :a)
               (if (<= 0 idx 9)
                   (setf reg4 idx)
                   (error "TMS34082 FPU source A must be RA0..RA9/C/CT/LAD/ONE/~A, got ~S in ~S"
                          fb-name sym ctx))
               (if (<= 16 idx 25)
                   (setf reg4 (- idx 16))
                   (error "TMS34082 FPU source B must be RB0..RB9/C/CT/LAD/ONE/~A, got ~S in ~S"
                          fb-name sym ctx))))))
      (loop for ch across mod do
        (case ch
          (#\V (setf abs-p t))
          (#\W (setf wrap-p t))
          ((#\F #\D #\I #\U) (setf type-ch ch))
          (otherwise (error "Unknown TMS34082 source modifier ~C in ~S (~S)" ch sym ctx))))
      (values reg4 fb-p abs-p wrap-p type-ch))))

(defun tms34082-parse-fpu-dst (sym ctx)
  "Parse an FPU destination operand like RA0, RB1.E, RA2.H, RA3.V, RA4.N.
Returns (VALUES rd5 e h v-or-n)."
  (multiple-value-bind (base mod) (tms34082-split-reg-mod sym)
    (let ((rd5 (tms34082-reg-index base))
          (e 0)
          (h 0)
          (vn 0))
      (unless rd5
        (error "Unknown TMS34082 destination register ~S in ~S" sym ctx))
      (loop for ch across mod do
        (case ch
          (#\E (setf e 1))
          (#\H (setf h 1))
          ((#\V #\N) (setf vn 1))
          (otherwise (error "Unknown TMS34082 dest modifier ~C in ~S (~S)" ch sym ctx))))
      (when (and (= e 1) (= h 1))
        (error "TMS34082 cannot set both .e and .h in ~S" ctx))
      (values rd5 e h vn))))

(defun tms34082-type3-from-pair (ta tb ctx)
  (cond
    ((and (char= ta #\F) (char= tb #\F)) 0)
    ((and (char= ta #\F) (char= tb #\D)) 1)
    ((and (char= ta #\D) (char= tb #\F)) 2)
    ((and (char= ta #\D) (char= tb #\D)) 3)
    ((and (char= ta #\I) (char= tb #\I)) 4)
    ((and (char= ta #\U) (char= tb #\U)) 5)
    (t (error "Unsupported TMS34082 operand type pair .~C/.~C in ~S" ta tb ctx))))

(defun tms34082-encode-cnt5 (cnt ctx)
  (cond
    ((null cnt) 1)
    ((= cnt 256) 0)
    ((and (integerp cnt) (<= 1 cnt 31)) cnt)
    (t (error "TMS34082 5-bit count must be 1..31 or 256 in ~S, got ~S" ctx cnt))))

(defun tms34082-encode-cnt8 (cnt ctx)
  (cond
    ((null cnt) 1)
    ((= cnt 256) 0)
    ((and (integerp cnt) (<= 1 cnt 255)) cnt)
    (t (error "TMS34082 8-bit count must be 1..255 or 256 in ~S, got ~S" ctx cnt))))

;;; ---------------------------------------------------------------------------
;;; Branch & Call Condition Tables
;;; ---------------------------------------------------------------------------

(defun tms34082-branch-alias-cond12 (head)
  "Return (VALUES call-p cond12 indirect-p) for canonical TMS34082 branch/call mnemonics."
  (cond
    ((string= head "br")        (values nil #x800 nil))
    ((string= head "beq")       (values nil #x100 nil))
    ((string= head "bne")       (values nil #x110 nil))
    ((string= head "bgt")       (values nil #x200 nil))
    ((string= head "bge")       (values nil #x300 nil))
    ((string= head "blt")       (values nil #x400 nil))
    ((string= head "ble")       (values nil #x500 nil))
    ((string= head "boh")       (values nil #x080 nil))
    ((string= head "bol")       (values nil #x090 nil))
    ((string= head "brloop")    (values nil #x008 nil))
    ((string= head "bucch")     (values nil #x020 nil))
    ((string= head "buccl")     (values nil #x030 nil))
    ((string= head "jmpind")    (values nil #x802 t))
    ((string= head "jmpindeq")  (values nil #x102 t))
    ((string= head "jmpindne")  (values nil #x112 t))
    ((string= head "jmpindgt")  (values nil #x202 t))
    ((string= head "jmpindge")  (values nil #x302 t))
    ((string= head "jmpindlt")  (values nil #x402 t))
    ((string= head "jmpindle")  (values nil #x502 t))
    ((string= head "jmpindoh")  (values nil #x082 t))
    ((string= head "jmpindol")  (values nil #x092 t))
    ((string= head "jmpindcch") (values nil #x022 t))
    ((string= head "jmpindccl") (values nil #x032 t))
    ((string= head "call")      (values t   #x800 nil))
    ((string= head "intcall")   (values t   #x801 nil))
    ((string= head "calleq")    (values t   #x100 nil))
    ((string= head "callne")    (values t   #x110 nil))
    ((string= head "callgt")    (values t   #x200 nil))
    ((string= head "callge")    (values t   #x300 nil))
    ((string= head "calllt")    (values t   #x400 nil))
    ((string= head "callle")    (values t   #x500 nil))
    ((string= head "calloh")    (values t   #x080 nil))
    ((string= head "callol")    (values t   #x090 nil))
    ((string= head "callcch")   (values t   #x020 nil))
    ((string= head "callccl")   (values t   #x030 nil))
    ((string= head "callind")   (values t   #x802 t))
    (t (values nil nil nil))))

;;; ---------------------------------------------------------------------------
;;; Top-Level 32-Bit TMS34082 Instruction Encoder
;;; ---------------------------------------------------------------------------

(defun encode-tms34082-form (form)
  "Encode one 32-bit TMS34082 instruction S-expression.
Returns (VALUES word-u32 fixup-plist-or-nil).
Fixup plist (when an address references a symbolic label):
  (:kind :addr16|:addr17 :label sym)."
  (when (integerp form)
    (return-from encode-tms34082-form (values (logand form #xFFFFFFFF) nil)))
  (unless (consp form)
    (error "Expected TMS34082 instruction form, got ~S" form))
  (let* ((head (sym-lc (first form)))
         (args (rest form)))
    ;; Raw word passthrough
    (when (member head '("fpu-word" ".word" "word") :test #'string=)
      (return-from encode-tms34082-form (values (logand (first args) #xFFFFFFFF) nil)))

    ;; Return / Mask (op = 3)
    (when (string= head "rts")
      (return-from encode-tms34082-form (values #x38000000 nil)))
    (when (string= head "rti")
      (return-from encode-tms34082-form (values #x3C000000 nil)))
    (when (string= head "mask")
      (let ((w #x30000000))
        (dolist (f args)
          (cond
            ((integerp f)
             (setf w (logior w (ash (logand f #x1FFF) 14))))
            (t
             (let ((u (string-upcase (string f))))
               (let ((bit (cdr (assoc u '(("E" . 26) ("D" . 25) ("S" . 24) ("C" . 23)
                                          ("H" . 22) ("L" . 21) ("I" . 20)
                                          ("EH" . 19) ("DH" . 18) ("ES" . 17) ("DS" . 16)
                                          ("EE" . 15) ("DE" . 14))
                                      :test #'string=))))
                 (unless bit
                   (error "Unknown TMS34082 mask flag ~S in ~S" f form))
                 (setf w (logior w (ash 1 bit))))))))
        (return-from encode-tms34082-form (values w nil))))

    ;; Load / Store (op = 4, 5, 6, 7, #xE, #xF)
    (when (member head '("ld" "st") :test #'string=)
      (let* ((st-p (string= head "st"))
             (reg-arg (first args))
             (addr-arg (second args))
             (cnt5 (tms34082-encode-cnt5 (third args) form)))
        (multiple-value-bind (rbase rmod) (tms34082-split-reg-mod reg-arg)
          (let ((reg5 (tms34082-reg-index rbase))
                (ts   (tms34082-parse-ts rmod form)))
            (unless reg5
              (error "Unknown TMS34082 register ~S in ~S" reg-arg form))
            (cond
              ((integerp addr-arg)
               ;; Direct MSD: L=0, M=1 -> hi4 = 6 (ld) or 7 (st)
               (let ((hi4 (if st-p 7 6)))
                 (return-from encode-tms34082-form
                   (values (logior (ash hi4 28) (ash ts 26) (ash cnt5 21) (ash reg5 16)
                                   (logand addr-arg #xFFFF))
                           nil))))
              ((symbolp addr-arg)
               (let ((au (string-upcase (string addr-arg))))
                 (cond
                   ((string= au "MCADDR")
                    (let ((hi4 (if st-p 5 4)))
                      (return-from encode-tms34082-form
                        (values (logior (ash hi4 28) (ash ts 26) (ash cnt5 21) (ash reg5 16))
                                nil))))
                   ((member au '("LAD" "LAD_A" "COINT" "COINT_A") :test #'string=)
                    (let ((hi4 (if st-p #xF #xE))
                          (low2 (cond
                                  ((string= au "COINT_A") 3)
                                  ((string= au "COINT")   2)
                                  ((string= au "LAD_A")   1)
                                  (t 0))))
                      (return-from encode-tms34082-form
                        (values (logior (ash hi4 28) (ash ts 26) (ash cnt5 21) (ash reg5 16) low2)
                                nil))))
                   (t
                    ;; Direct MSD with symbolic label!
                    (let ((hi4 (if st-p 7 6)))
                      (return-from encode-tms34082-form
                        (values (logior (ash hi4 28) (ash ts 26) (ash cnt5 21) (ash reg5 16))
                                (list :kind :addr16 :label addr-arg))))))))
              (t (error "Invalid TMS34082 ld/st address ~S in ~S" addr-arg form)))))))

    ;; Immediate loads: ldlct, ldmcaddr (op = #xA)
    (when (string= head "ldlct")
      (return-from encode-tms34082-form
        (values (logior #xA0000000 (logand (first args) #xFFFF)) nil)))
    (when (string= head "ldmcaddr")
      (let ((a (first args)))
        (if (integerp a)
            (return-from encode-tms34082-form
              (values (logior #xA2000000 (logand a #x1FFFF)) nil))
            (return-from encode-tms34082-form
              (values #xA2000000 (list :kind :addr17 :label a))))))

    ;; Register-to-register move: movrr src.ts dst [count] (op = #xB)
    (when (string= head "movrr")
      (multiple-value-bind (sbase smod) (tms34082-split-reg-mod (first args))
        (let ((src5 (tms34082-reg-index sbase))
              (ts   (tms34082-parse-ts smod form))
              (dst5 (tms34082-reg-index (second args)))
              (cnt5 (tms34082-encode-cnt5 (third args) form)))
          (unless (and src5 dst5)
            (error "Invalid registers in movrr ~S" form))
          (return-from encode-tms34082-form
            (values (logior #xB0000000 (ash ts 26) (ash cnt5 21) (ash src5 16) dst5) nil)))))

    ;; Bus moves: movlm / movml (op = #xC / #xD)
    (when (member head '("movlm" "movml") :test #'string=)
      (let* ((hi4 (if (string= head "movml") #xD #xC))
             (a1 (first args))
             (cnt8 (tms34082-encode-cnt8 (second args) form)))
        (if (integerp a1)
            (let ((ts (tms34082-parse-ts (if (third args) (string-upcase (string (third args))) "I") form))
                  (d-bit (if (and (fourth args) (string= (sym-lc (fourth args)) "data")) 1 0)))
              (return-from encode-tms34082-form
                (values (logior (ash hi4 28) (ash ts 26) (ash cnt8 18) (ash d-bit 16)
                                (logand a1 #xFFFF))
                        nil)))
            (multiple-value-bind (base mod) (tms34082-split-reg-mod a1)
              (let ((ts (tms34082-parse-ts mod form))
                    (c-bit (if (string= base "COINT") 1 0)))
                (return-from encode-tms34082-form
                  (values (logior (ash hi4 28) (ash ts 26) (ash cnt8 18) (ash 1 17) (ash c-bit 1))
                          nil)))))))

    ;; Branches & Calls (op = 8 / 9)
    (multiple-value-bind (call-p cond12 ind-p) (tms34082-branch-alias-cond12 head)
      (when cond12
        (let ((hi4 (if call-p 9 8))
              (tgt (first args)))
          (cond
            (ind-p
             (return-from encode-tms34082-form
               (values (logior (ash hi4 28) (ash cond12 16)) nil)))
            ((integerp tgt)
             (return-from encode-tms34082-form
               (values (logior (ash hi4 28) (ash cond12 16) (logand tgt #xFFFF)) nil)))
            ((symbolp tgt)
             (return-from encode-tms34082-form
               (values (logior (ash hi4 28) (ash cond12 16))
                       (list :kind :addr16 :label tgt))))
            (t (error "Invalid TMS34082 branch target ~S in ~S" tgt form))))))

    ;; Unchained FPU 2-operand ALU: add, sub, subrl, cmp, and, andnb, andna, nor, or, xor
    (when (member head '("add" "sub" "subrl" "cmp" "and" "andnb" "andna" "nor" "or" "xor")
                  :test #'string=)
      (let* ((cmp-p (string= head "cmp"))
             (logic-code (cdr (assoc head '(("and" . 0) ("andnb" . 1) ("andna" . 2)
                                            ("nor" . 3) ("or" . 4) ("xor" . 5))
                                     :test #'string=))))
        (multiple-value-bind (ra4 fba va wa ta) (tms34082-parse-fpu-src (first args) :a "MULFB" form)
          (declare (ignore wa))
          (multiple-value-bind (rb4 fbb vb wb tb) (tms34082-parse-fpu-src (second args) :b "ALUFB" form)
            (declare (ignore wb))
            (multiple-value-bind (rd5 e h vy)
                (if cmp-p (values 0 0 0 0) (tms34082-parse-fpu-dst (third args) form))
              (let* ((type3 (tms34082-type3-from-pair ta tb form))
                     (sel-op (logior #b1100 (if fba 0 2) (if fbb 0 1)))
                     (sub5 (if logic-code
                               (logior 8 logic-code)
                               (logior (if va 16 0) (if vb 8 0) (ash vy 2)
                                       (cond ((string= head "add") 0)
                                             ((string= head "sub") 1)
                                             ((string= head "cmp") 2)
                                             (t 3))))))
                (return-from encode-tms34082-form
                  (values (logior (ash e 29) (ash h 28) (ash ra4 24) (ash rb4 20)
                                  (ash rd5 15) (ash sel-op 11) (ash type3 7) (ash 0 5) sub5)
                          nil))))))))

    ;; Unchained FPU 1-operand ALU & shifts (grp = 1)
    (when (member head '("pass" "neg" "mova" "compl" "sll" "srl" "sra"
                         "itof" "itod" "ftoi" "dtoi" "ftod" "dtof" "ftou" "dtou"
                         "utof" "utod" "wrap" "uwrapx" "uwrapi" "uwrapr")
                  :test #'string=)
      (let* ((shift-p (member head '("sll" "srl" "sra") :test #'string=))
             (conv-type3 (cond
                           ((member head '("itof" "ftoi" "ftod" "ftou" "utof") :test #'string=) 0)
                           ((member head '("itod" "dtoi" "dtof" "dtou" "utod") :test #'string=) 3)
                           (t nil))))
        (multiple-value-bind (ra4 fba va wa ta) (tms34082-parse-fpu-src (first args) :a "MULFB" form)
          (declare (ignore wa))
          (multiple-value-bind (rb4 fbb vb wb tb)
              (if shift-p
                  (tms34082-parse-fpu-src (second args) :b "ALUFB" form)
                  (values 0 nil nil nil ta))
            (declare (ignore vb wb))
            (multiple-value-bind (rd5 e h vn)
                (tms34082-parse-fpu-dst (if shift-p (third args) (second args)) form)
              (declare (ignore vn))
              (let* ((type3 (or conv-type3 (tms34082-type3-from-pair ta tb form)))
                     (sel-op (logior #b1100 (if fba 0 2) (if fbb 0 1)))
                     (sub4 (cond
                             ((string= head "pass")   #b0000)
                             ((string= head "neg")    #b0001)
                             ((string= head "compl")  #b0010)
                             ((member head '("itof" "itod") :test #'string=) #b0010)
                             ((member head '("ftoi" "dtoi") :test #'string=) #b0011)
                             ((string= head "mova")   #b0100)
                             ((member head '("ftod" "dtof") :test #'string=) #b0110)
                             ((member head '("ftou" "dtou") :test #'string=) #b0111)
                             ((string= head "wrap")   #b1000)
                             ((string= head "sll")    #b1000)
                             ((string= head "srl")    #b1001)
                             ((member head '("utof" "utod") :test #'string=) #b1010)
                             ((string= head "uwrapx") #b1100)
                             ((string= head "uwrapi") #b1101)
                             ((string= head "sra")    #b1101)
                             ((string= head "uwrapr") #b1110)))
                     (sub5 (logior (if va 16 0) sub4)))
                (return-from encode-tms34082-form
                  (values (logior (ash e 29) (ash h 28) (ash ra4 24) (ash rb4 20)
                                  (ash rd5 15) (ash sel-op 11) (ash type3 7) (ash 1 5) sub5)
                          nil))))))))

    ;; Multiplier: mult (grp = 2), div / sqrt (grp = 3)
    (when (member head '("mult" "div" "sqrt") :test #'string=)
      (let ((sqrt-p (string= head "sqrt"))
            (grp (if (string= head "mult") 2 3)))
        (multiple-value-bind (ra4 fba va wa ta) (tms34082-parse-fpu-src (first args) :a "ALUFB" form)
          (multiple-value-bind (rb4 fbb vb wb tb)
              (if sqrt-p
                  (values 0 nil nil nil ta)
                  (tms34082-parse-fpu-src (second args) :b "MULFB" form))
            (multiple-value-bind (rd5 e h ny)
                (tms34082-parse-fpu-dst (if sqrt-p (second args) (third args)) form)
              (let* ((type3 (tms34082-type3-from-pair ta tb form))
                     (sel-op (logior #b0011 (if fba 0 8) (if fbb 0 4)))
                     (sub5 (logior (if va 16 0)
                                   (if (or sqrt-p vb) 8 0)
                                   (ash ny 2)
                                   (if wa 2 0)
                                   (if wb 1 0))))
                (return-from encode-tms34082-form
                  (values (logior (ash e 29) (ash h 28) (ash ra4 24) (ash rb4 20)
                                  (ash rd5 15) (ash sel-op 11) (ash type3 7) (ash grp 5) sub5)
                          nil))))))))

    (error "Unknown TMS34082 FPU instruction form: ~S" form)))

(defun assemble-tms34082-forms (forms &key (base-addr 0))
  "Assemble a list of TMS34082 S-expression forms (with (label sym)) into
(VALUES word-vector symtab)."
  (let ((words  (make-array (length forms) :element-type '(unsigned-byte 32)
                                           :adjustable t :fill-pointer 0))
        (symtab (make-hash-table :test #'equal))
        (fixups nil)
        (pc     base-addr))
    (dolist (f forms)
      (cond
        ((and (consp f) (string= (sym-lc (first f)) "label"))
         (let ((key (sym-lc (second f))))
           (when (gethash key symtab)
             (error "Duplicate TMS34082 label: ~S" (second f)))
           (setf (gethash key symtab) pc)))
        (t
         (multiple-value-bind (w fx) (encode-tms34082-form f)
           (let ((idx (length words)))
             (vector-push-extend w words)
             (when fx
               (push (cons idx fx) fixups))
             (incf pc))))))
    (dolist (entry fixups)
      (let* ((idx (car entry))
             (fx  (cdr entry))
             (lbl (sym-lc (getf fx :label)))
             (tgt (gethash lbl symtab)))
        (unless tgt
          (error "Undefined TMS34082 label: ~S" (getf fx :label)))
        (ecase (getf fx :kind)
          (:addr16 (setf (aref words idx)
                         (logior (logand (aref words idx) #xFFFF0000) (logand tgt #xFFFF))))
          (:addr17 (setf (aref words idx)
                         (logior (logand (aref words idx) #xFFFE0000) (logand tgt #x1FFFF)))))))
    (values words symtab)))
