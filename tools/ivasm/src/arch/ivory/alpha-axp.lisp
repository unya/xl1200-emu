;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: IVASM.IVORY; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; arch/ivory/alpha-axp.lisp — Compact DEC Alpha AXP 32-bit instruction disassembler
;;;;                             for OpenGenera VLM DTP-NATIVE-INSTRUCTION (#o41) words.

(in-package "IVASM.IVORY")

(defun axp-sign-extend (val bits)
  (let ((mask (1- (ash 1 bits)))
        (sign (ash 1 (1- bits))))
    (let ((u (logand val mask)))
      (if (zerop (logand u sign)) u (- u (ash 1 bits))))))

(defun axp-reg-name (r)
  (case r
    (26 "ra")
    (29 "gp")
    (30 "sp")
    (31 "zero")
    (otherwise (format nil "r~D" r))))

(defun axp-freg-name (r)
  (if (= r 31) "fzero" (format nil "f~D" r)))

(defun axp-format-operate (mnem word)
  (let* ((ra (ldb (byte 5 21) word))
         (rb (ldb (byte 5 16) word))
         (lit-p (logbitp 12 word))
         (lit (ldb (byte 8 13) word))
         (rc (ldb (byte 5 0) word)))
    (if lit-p
        (format nil "~A ~A, #x~X, ~A" mnem (axp-reg-name ra) lit (axp-reg-name rc))
        (format nil "~A ~A, ~A, ~A" mnem (axp-reg-name ra) (axp-reg-name rb) (axp-reg-name rc)))))

(defun axp-decode-op10 (func)
  (case func
    (#x00 "addl")   (#x02 "s4addl") (#x09 "subl")   (#x0B "s4subl")
    (#x0F "cmpbge") (#x12 "s8addl") (#x1B "s8subl") (#x1D "cmpult")
    (#x20 "addq")   (#x22 "s4addq") (#x29 "subq")   (#x2B "s4subq")
    (#x2D "cmpeq")  (#x32 "s8addq") (#x3B "s8subq") (#x3D "cmpule")
    (#x40 "addl/v") (#x49 "subl/v") (#x4D "cmplt")  (#x60 "addq/v")
    (#x69 "subq/v") (#x6D "cmple")
    (otherwise nil)))

(defun axp-decode-op11 (func)
  (case func
    (#x00 "and")    (#x08 "bic")    (#x14 "cmovlbs") (#x16 "cmovlbc")
    (#x20 "bis")    (#x24 "cmoveq") (#x26 "cmovne")  (#x28 "ornot")
    (#x40 "xor")    (#x44 "cmovlt") (#x46 "cmovge")  (#x48 "eqv")
    (#x61 "amask")  (#x64 "cmovle") (#x66 "cmovgt")  (#x6C "implver")
    (otherwise nil)))

(defun axp-decode-op12 (func)
  (case func
    (#x02 "mskbl")  (#x06 "extbl")  (#x0B "insbl")  (#x12 "mskwl")
    (#x16 "extwl")  (#x1B "inswl")  (#x22 "mskll")  (#x26 "extll")
    (#x2B "insll")  (#x30 "zap")    (#x31 "zapnot") (#x32 "mskql")
    (#x34 "srl")    (#x36 "extql")  (#x39 "sll")    (#x3B "insql")
    (#x3C "sra")    (#x52 "mskwh")  (#x57 "inswh")  (#x5A "extwh")
    (#x62 "msklh")  (#x67 "inslh")  (#x6A "extlh")  (#x72 "mskqh")
    (#x77 "insqh")  (#x7A "extqh")
    (otherwise nil)))

(defun axp-decode-op13 (func)
  (case func
    (#x00 "mull")   (#x20 "mulq")   (#x30 "umulh")
    (#x40 "mull/v") (#x60 "mulq/v")
    (otherwise nil)))

(defun axp-decode-op16 (func)
  (case (logand func #x3F)
    (#x00 "adds")   (#x01 "subs")   (#x02 "muls")   (#x03 "divs")
    (#x20 "addt")   (#x21 "subt")   (#x22 "mult")   (#x23 "divt")
    (#x24 "cmptun") (#x25 "cmpteq") (#x26 "cmptlt") (#x27 "cmptle")
    (#x2C "cvtts")  (#x2F "cvttq")  (#x3C "cvtqs")  (#x3E "cvtqt")
    (otherwise nil)))

(defun axp-decode-op17 (func)
  (case (logand func #x3F)
    (#x10 "cvtlq")  (#x20 "cpys")   (#x21 "cpysn")  (#x22 "cpyse")
    (#x24 "mt_fpcr")(#x25 "mf_fpcr")(#x2A "fcmoveq")(#x2B "fcmovne")
    (#x2C "fcmovlt")(#x2D "fcmovge")(#x2E "fcmovle")(#x2F "fcmovgt")
    (#x30 "cvtql")
    (otherwise nil)))

(defun decode-alpha-axp-instruction (word32)
  "Decode a 32-bit DEC Alpha AXP instruction word into a concise assembly string."
  (let* ((w (logand word32 #xFFFFFFFF))
         (op (ldb (byte 6 26) w))
         (ra (ldb (byte 5 21) w))
         (rb (ldb (byte 5 16) w))
         (rc (ldb (byte 5 0) w))
         (disp16 (axp-sign-extend (ldb (byte 16 0) w) 16))
         (disp21 (axp-sign-extend (ldb (byte 21 0) w) 21))
         (func7 (ldb (byte 7 5) w))
         (func11 (ldb (byte 11 5) w)))
    (case op
      ;; PALcode
      (#x00 (format nil "call_pal #x~X" (ldb (byte 26 0) w)))
      ;; Memory format (integer)
      (#x08 (format nil "lda ~A, ~D(~A)"  (axp-reg-name ra) disp16 (axp-reg-name rb)))
      (#x09 (format nil "ldah ~A, ~D(~A)" (axp-reg-name ra) disp16 (axp-reg-name rb)))
      (#x0A (format nil "ldbu ~A, ~D(~A)" (axp-reg-name ra) disp16 (axp-reg-name rb)))
      (#x0B (format nil "ldq_u ~A, ~D(~A)" (axp-reg-name ra) disp16 (axp-reg-name rb)))
      (#x0C (format nil "ldwu ~A, ~D(~A)" (axp-reg-name ra) disp16 (axp-reg-name rb)))
      (#x0D (format nil "stw ~A, ~D(~A)"  (axp-reg-name ra) disp16 (axp-reg-name rb)))
      (#x0E (format nil "stb ~A, ~D(~A)"  (axp-reg-name ra) disp16 (axp-reg-name rb)))
      (#x0F (format nil "stq_u ~A, ~D(~A)" (axp-reg-name ra) disp16 (axp-reg-name rb)))
      ;; Integer operate
      (#x10 (let ((m (axp-decode-op10 func7)))
              (if m (axp-format-operate m w)
                  (format nil "op10.#x~2,'0X #x~8,'0X" func7 w))))
      (#x11 (if (and (= func7 #x20) (= ra 31) (not (logbitp 12 w)) (= rb 31) (= rc 31))
                "nop"
                (let ((m (axp-decode-op11 func7)))
                  (if m (axp-format-operate m w)
                      (format nil "op11.#x~2,'0X #x~8,'0X" func7 w)))))
      (#x12 (let ((m (axp-decode-op12 func7)))
              (if m (axp-format-operate m w)
                  (format nil "op12.#x~2,'0X #x~8,'0X" func7 w))))
      (#x13 (let ((m (axp-decode-op13 func7)))
              (if m (axp-format-operate m w)
                  (format nil "op13.#x~2,'0X #x~8,'0X" func7 w))))
      ;; IEEE / auxiliary floating point
      (#x16
       (let ((m (axp-decode-op16 func11)))
         (if m
             (format nil "~A ~A, ~A, ~A" m (axp-freg-name ra) (axp-freg-name rb) (axp-freg-name rc))
             (format nil "fp16.#x~3,'0X ~A, ~A, ~A"
                     func11 (axp-freg-name ra) (axp-freg-name rb) (axp-freg-name rc)))))
      (#x17
       (let ((m (axp-decode-op17 func11)))
         (if m
             (format nil "~A ~A, ~A, ~A" m (axp-freg-name ra) (axp-freg-name rb) (axp-freg-name rc))
             (format nil "fp17.#x~3,'0X ~A, ~A, ~A"
                     func11 (axp-freg-name ra) (axp-freg-name rb) (axp-freg-name rc)))))
      ;; Miscellaneous
      (#x18 (case (ldb (byte 16 0) w)
              (#x0000 "trapb") (#x0400 "excb") (#x4000 "mb") (#x4400 "wmb")
              (#xC000 (format nil "rpcc ~A" (axp-reg-name ra)))
              (otherwise (format nil "misc #x~4,'0X" (ldb (byte 16 0) w)))))
      ;; Jump / JSR / RET / JSR_COROUTINE
      (#x1A (let ((sub (ldb (byte 2 14) w))
                  (hint (ldb (byte 14 0) w)))
              (format nil "~A ~A, (~A), #x~X"
                      (svref #("jmp" "jsr" "ret" "jsr_coroutine") sub)
                      (axp-reg-name ra) (axp-reg-name rb) hint)))
      ;; Memory loads / stores (FP + 32/64-bit integer)
      (#x20 (format nil "ldf ~A, ~D(~A)"   (axp-freg-name ra) disp16 (axp-reg-name rb)))
      (#x21 (format nil "ldg ~A, ~D(~A)"   (axp-freg-name ra) disp16 (axp-reg-name rb)))
      (#x22 (format nil "lds ~A, ~D(~A)"   (axp-freg-name ra) disp16 (axp-reg-name rb)))
      (#x23 (format nil "ldt ~A, ~D(~A)"   (axp-freg-name ra) disp16 (axp-reg-name rb)))
      (#x24 (format nil "stf ~A, ~D(~A)"   (axp-freg-name ra) disp16 (axp-reg-name rb)))
      (#x25 (format nil "stg ~A, ~D(~A)"   (axp-freg-name ra) disp16 (axp-reg-name rb)))
      (#x26 (format nil "sts ~A, ~D(~A)"   (axp-freg-name ra) disp16 (axp-reg-name rb)))
      (#x27 (format nil "stt ~A, ~D(~A)"   (axp-freg-name ra) disp16 (axp-reg-name rb)))
      (#x28 (format nil "ldl ~A, ~D(~A)"   (axp-reg-name ra) disp16 (axp-reg-name rb)))
      (#x29 (format nil "ldq ~A, ~D(~A)"   (axp-reg-name ra) disp16 (axp-reg-name rb)))
      (#x2A (format nil "ldl_l ~A, ~D(~A)" (axp-reg-name ra) disp16 (axp-reg-name rb)))
      (#x2B (format nil "ldq_l ~A, ~D(~A)" (axp-reg-name ra) disp16 (axp-reg-name rb)))
      (#x2C (format nil "stl ~A, ~D(~A)"   (axp-reg-name ra) disp16 (axp-reg-name rb)))
      (#x2D (format nil "stq ~A, ~D(~A)"   (axp-reg-name ra) disp16 (axp-reg-name rb)))
      (#x2E (format nil "stl_c ~A, ~D(~A)" (axp-reg-name ra) disp16 (axp-reg-name rb)))
      (#x2F (format nil "stq_c ~A, ~D(~A)" (axp-reg-name ra) disp16 (axp-reg-name rb)))
      ;; Branches
      (#x30 (format nil "br ~A, ~@D"    (axp-reg-name ra) disp21))
      (#x31 (format nil "fbeq ~A, ~@D"  (axp-freg-name ra) disp21))
      (#x32 (format nil "fblt ~A, ~@D"  (axp-freg-name ra) disp21))
      (#x33 (format nil "fble ~A, ~@D"  (axp-freg-name ra) disp21))
      (#x34 (format nil "bsr ~A, ~@D"   (axp-reg-name ra) disp21))
      (#x35 (format nil "fbne ~A, ~@D"  (axp-freg-name ra) disp21))
      (#x36 (format nil "fbge ~A, ~@D"  (axp-freg-name ra) disp21))
      (#x37 (format nil "fbgt ~A, ~@D"  (axp-freg-name ra) disp21))
      (#x38 (format nil "blbc ~A, ~@D"  (axp-reg-name ra) disp21))
      (#x39 (format nil "beq ~A, ~@D"   (axp-reg-name ra) disp21))
      (#x3A (format nil "blt ~A, ~@D"   (axp-reg-name ra) disp21))
      (#x3B (format nil "ble ~A, ~@D"   (axp-reg-name ra) disp21))
      (#x3C (format nil "blbs ~A, ~@D"  (axp-reg-name ra) disp21))
      (#x3D (format nil "bne ~A, ~@D"   (axp-reg-name ra) disp21))
      (#x3E (format nil "bge ~A, ~@D"   (axp-reg-name ra) disp21))
      (#x3F (format nil "bgt ~A, ~@D"   (axp-reg-name ra) disp21))
      (otherwise (format nil "axp-op#x~2,'0X #x~8,'0X" op w)))))
