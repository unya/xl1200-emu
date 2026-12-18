;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: IVASM.FRAMETHROWER; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; arch/framethrower/asq-asm.lisp — 56-Bit Photon ASQ Microcode Assembler
;;;; (Weitek XL-8136 PSU + XL-8137 IPU + Photon 24-bit Bank 1 Horizontal Control)
;;;;
;;;; Assembles symbolic Lisp S-expressions into 56-bit dual-bank microinstructions
;;;; (Bank 0 <31:0>, Bank 1 <23:0>) with full label & PC-relative branch resolution.
;;;; Round-trip verified against decode-xl8136-word and decode-photon-bank1.

(in-package "IVASM.FRAMETHROWER")

;;; ---------------------------------------------------------------------------
;;; Register & Immediate Parsing Helpers
;;; ---------------------------------------------------------------------------

(defun parse-xl-reg (x)
  "Parse a Weitek XL-8137 general register r0..r31 (symbol/string or integer 0..31)."
  (cond
    ((and (integerp x) (<= 0 x 31)) x)
    ((or (symbolp x) (stringp x))
     (let ((s (string-downcase (string x))))
       (when (and (>= (length s) 2) (char= (char s 0) #\r))
         (let ((n (parse-integer s :start 1 :junk-allowed t)))
           (when (and n (<= 0 n 31)
                      (string= s (format nil "r~D" n)))
             n)))))
    (t nil)))

(defun require-xl-reg (x ctx)
  (or (parse-xl-reg x)
      (error "Expected Weitek register r0..r31 in ~S, got ~S" ctx x)))

(defun parse-cop-reg (x)
  "Parse a coprocessor register c0..c31 (symbol/string or integer 0..31)."
  (cond
    ((and (integerp x) (<= 0 x 31)) x)
    ((or (symbolp x) (stringp x))
     (let ((s (string-downcase (string x))))
       (when (and (>= (length s) 2) (char= (char s 0) #\c))
         (let ((n (parse-integer s :start 1 :junk-allowed t)))
           (when (and n (<= 0 n 31)
                      (string= s (format nil "c~D" n)))
             n)))))
    (t nil)))

(defun encode-signed (val bits ctx)
  "Encode signed integer VAL into two's complement of width BITS."
  (let ((lo (- (ash 1 (1- bits))))
        (hi (1- (ash 1 (1- bits)))))
    (unless (and (integerp val) (<= lo val hi))
      (error "Signed ~D-bit value out of range [~D..~D] in ~S: ~S" bits lo hi ctx val))
    (logand val (1- (ash 1 bits)))))

(defun encode-unsigned (val bits ctx)
  (let ((hi (1- (ash 1 bits))))
    (unless (and (integerp val) (<= 0 val hi))
      (error "Unsigned ~D-bit value out of range [0..~D] in ~S: ~S" bits hi ctx val))
    val))

(defun sym-lc (x)
  (string-downcase (string x)))

;;; ---------------------------------------------------------------------------
;;; XL-8136 Internal & Photon ASQ External Register Reverse Lookups
;;; ---------------------------------------------------------------------------

(defun xl8136-write-internal-reg-code (name)
  (let ((s (sym-lc name)))
    (cond
      ((string= s ".tim") #b00110)
      ((string= s ".ssr") #b01000)
      ((string= s ".iea") #b01010)
      ((string= s ".ifa") #b01100)
      ((string= s ".brk") #b01110)
      ((string= s ".ibr") #b01111)
      (t nil))))

(defun xl8136-read-internal-reg-code (name)
  (let ((s (sym-lc name)))
    (cond
      ((string= s ".tim") #b00111)
      ((string= s ".ssr") #b01001)
      ((string= s ".iea") #b01011)
      ((string= s ".ifa") #b01101)
      (t nil))))

(defun normalize-asq-reg-name (name)
  "Normalize :asq-sync-control / asq-sync-control / \"asq:sync-control\" -> \"asq:sync-control\"."
  (let ((s (sym-lc name)))
    (cond
      ((and (>= (length s) 4) (string= (subseq s 0 4) "asq:")) s)
      ((and (>= (length s) 4) (string= (subseq s 0 4) "asq-"))
       (concatenate 'string "asq:" (subseq s 4)))
      (t (concatenate 'string "asq:" s)))))

(defun photon-asq-ad-write-reg-code (name)
  "Reverse lookup 5-bit Photon ASQ AD-bus write register index (0..31)."
  (let ((s (normalize-asq-reg-name name)))
    (loop for r from 0 below 32
          for rn = (photon-asq-ad-write-reg-name r)
          when (and rn (string= s rn))
            do (return r))))

(defun photon-asq-ad-read-reg-code (name)
  "Reverse lookup Photon ASQ AD-bus read register -> (VALUES extn sub11) or NIL."
  (let ((s (normalize-asq-reg-name name)))
    (cond
      ((string= s "asq:ila") (values 15 0))
      (t
       (let ((reg (cond
                    ((string= s "asq:sync-control")       #x00)
                    ((string= s "asq:sync-timing")        #x02)
                    ((string= s "asq:blank-timing")       #x04)
                    ((string= s "asq:diff-acc")           #x06)
                    ((string= s "asq:ad")                 #x08)
                    ((string= s "asq:addr-gen-ctrl")      #x0A)
                    ((string= s "asq:addr-gen-acc")       #x0C)
                    ((string= s "asq:addr-gen-last-edge") #x0E)
                    ((string= s "asq:dp-addr-acc")        #x10)
                    ((string= s "asq:fg-inc")             #x12)
                    ((string= s "asq:fg-curr-addr")       #x14)
                    ((string= s "asq:fg-curr-count")      #x16)
                    ((string= s "asq:soft-matte-sum")     #x18)
                    ((string= s "asq:pix-mult-prod")      #x1A)
                    ((string= s "asq:pix-mult-prod-fudged") #x1C)
                    ((string= s "asq:bus-comm")           #x1E)
                    (t nil))))
         (when reg
           (values (ash reg -3) (ash (logand reg 7) 8))))))))

;;; ---------------------------------------------------------------------------
;;; Photon Bank 1 (24-bit Horizontal Control Word) Encoder
;;; ---------------------------------------------------------------------------

(defun encode-photon-pixel-path (spec)
  "Encode uPIXEL-PATH<6:0> from a list like (:msk :matte :p3-tx) or (pix msk -> matte p3-tx)."
  (let* ((items (if (and (consp spec) (string= (sym-lc (first spec)) "pix"))
                    (rest spec)
                    spec))
         (src-sym (first items))
         (src-name (sym-lc src-sym))
         (src-code (position src-name #("ad" "src" "msk" "dst" "zero" "ones" "draw" "p3-rx")
                             :test #'string=))
         (pp 0))
    (unless src-code
      (error "Unknown Photon uPIXEL-PATH source ~S in ~S" src-sym spec))
    (setf pp (ash src-code 4))
    (dolist (d (rest items))
      (let ((dn (sym-lc d)))
        (cond
          ((string= dn "->") nil)
          ((string= dn "fg")     (setf pp (logior (logand pp (lognot 3)) 1)))
          ((string= dn "bg")     (setf pp (logior (logand pp (lognot 3)) 2)))
          ((string= dn "matte")  (setf pp (logior (logand pp (lognot 3)) 3)))
          ((string= dn "dp-msk") (setf pp (logior pp 8)))
          ((string= dn "p3-tx")  (setf pp (logior pp 4)))
          (t (error "Unknown Photon uPIXEL-PATH dest ~S in ~S" d spec)))))
    pp))

(defun encode-photon-bank1 (spec)
  "Encode 24-bit Photon MICROCODE-BANK-1 horizontal control word from an integer or
a list of symbolic Bank 1 tags matching decode-photon-bank1."
  (cond
    ((null spec) 0)
    ((integerp spec) (logand spec #xFFFFFF))
    ((not (listp spec))
     (error "Invalid :bank1 specification ~S (expected integer or tag list)" spec))
    (t
     (let ((w 0)
           (has-mem nil)
           (has-misc nil))
       (flet ((set-mem (val)
                (when has-mem
                  (error "Conflicting uMEM/DP / alt-ad-wr tags in :bank1 ~S" spec))
                (setf has-mem t w (logior w val)))
              (set-misc (code)
                (when has-misc
                  (error "Conflicting uMISC tags in :bank1 ~S" spec))
                (setf has-misc t w (logior w (ash code 18)))))
         (dolist (tag spec)
           (cond
             ((integerp tag)
              (setf w (logior w (logand tag #xFFFFFF))))
             ((consp tag)
              (let ((head (sym-lc (first tag))))
                (cond
                  ((string= head "eras")
                   (let ((sub 0))
                     (dolist (f (rest tag))
                       (let ((fn (sym-lc f)))
                         (cond
                           ((string= fn "cas")  (setf sub (logior sub 8)))
                           ((string= fn "we")   (setf sub (logior sub 4)))
                           ((string= fn "dtoe") (setf sub (logior sub 2)))
                           ((string= fn "b0")   (setf sub (logior sub 1)))
                           (t (error "Unknown eras flag ~S in ~S" f tag)))))
                     (set-mem (logior #x10 sub))))
                  ((string= head "cas-wr")
                   (let ((sub 0))
                     (dolist (f (rest tag))
                       (let ((fn (sym-lc f)))
                         (cond
                           ((string= fn "pop-all") (setf sub (logior sub 12)))
                           ((string= fn "pop-sd")  (setf sub (logior sub 8)))
                           ((string= fn "pop-msk") (setf sub (logior sub 4)))
                           ((string= fn "e1")      (setf sub (logior sub 2)))
                           ((string= fn "e2")      (setf sub (logior sub 1)))
                           (t (error "Unknown cas-wr flag ~S in ~S" f tag)))))
                     (set-mem (logior #x30 sub))))
                  ((string= head "pix")
                   (setf w (logior w (ash (encode-photon-pixel-path tag) 7))))
                  ((string= head "alt-ad-wr")
                   (let* ((rarg (second tag))
                          (reg5 (if (integerp rarg)
                                    (logand rarg #x1F)
                                    (photon-asq-ad-write-reg-code rarg))))
                     (unless reg5
                       (error "Unknown alt-ad-wr register ~S in ~S" rarg tag))
                     (set-mem (logior (ash 1 23) reg5))))
                  (t
                   (error "Unknown compound :bank1 tag ~S in ~S" tag spec)))))
             (t
              (let ((s (sym-lc tag)))
                (cond
                  ;; Group 0 uMEM/DP
                  ((string= s "dp-wr")          (set-mem 1))
                  ((string= s "dp-rd")          (set-mem 2))
                  ((string= s "ras-rd")         (set-mem 3))
                  ((string= s "ras-wr")         (set-mem 4))
                  ((string= s "precharge")      (set-mem 5))
                  ((string= s "rst-src")        (set-mem 6))
                  ((string= s "rst-msk")        (set-mem 7))
                  ((string= s "rst-dst")        (set-mem 8))
                  ((string= s "rst-all")        (set-mem 9))
                  ((string= s "pop-sd")         (set-mem 10))
                  ((string= s "pop-msk")        (set-mem 11))
                  ((string= s "pop-all")        (set-mem 12))
                  ((string= s "eras")           (set-mem #x10))
                  ;; Group 2 CAS-read
                  ((string= s "cas-rd:push-src") (set-mem #x21))
                  ((string= s "cas-rd:push-msk") (set-mem #x22))
                  ((string= s "cas-rd:push-dst") (set-mem #x23))
                  ((string= s "cas-rd:bus")      (set-mem #x28))
                  ;; Group 3 CAS-write bare
                  ((string= s "cas-wr")          (set-mem #x30))
                  ;; Single-bit & enum fields
                  ((string= s "no-preempt")      (setf w (logior w (ash 1 6))))
                  ((string= s "pipe-sd")         (setf w (logior w (ash 1 14))))
                  ((string= s "pipe-msk")        (setf w (logior w (ash 2 14))))
                  ((string= s "pipe-all")        (setf w (logior w (ash 3 14))))
                  ((string= s "dp-agen")         (setf w (logior w (ash 1 16))))
                  ((string= s "diff-eng")        (setf w (logior w (ash 1 17))))
                  ((string= s "loc-wr")          (set-misc 1))
                  ((string= s "loc-rd")          (set-misc 2))
                  ((string= s "sync-ack")        (set-misc 3))
                  ((string= s "bus-irq-ack")     (set-misc 4))
                  ((string= s "dsf")             (set-misc 5))
                  ((string= s "soft-matte-dbus") (set-misc 6))
                  ((string= s "fg-ack")          (set-misc 7))
                  ((string= s "addr-gen")        (setf w (logior w (ash 1 21))))
                  ((string= s "spare-b22")       (setf w (logior w (ash 1 22))))
                  ((and (> (length s) 10)
                        (or (string= (subseq s 0 10) "alt-ad-wr:")
                            (string= (subseq s 0 10) "alt-ad-wr-")))
                   (let ((reg5 (photon-asq-ad-write-reg-code (subseq s 10))))
                     (unless reg5
                       (error "Unknown alt-ad-wr target ~S" tag))
                     (set-mem (logior (ash 1 23) reg5))))
                  (t
                   (error "Unknown :bank1 tag ~S in ~S" tag spec)))))))
         (logand w #xFFFFFF))))))

;;; ---------------------------------------------------------------------------
;;; Weitek XL-8137 (IPU) 24-Bit Operation Encoder
;;; ---------------------------------------------------------------------------

(defun split-dot-suffix (name)
  "Split \"addi.ge\" -> (VALUES \"addi\" \".ge\"), \"add\" -> (VALUES \"add\" \"\")."
  (let ((dot (position #\. name)))
    (if dot
        (values (subseq name 0 dot) (subseq name dot))
        (values name ""))))

(defun xl8137-cn-code (suf ctx)
  (cond
    ((string= suf "")    0)
    ((string= suf ".ge") 1)
    ((string= suf ".ov") 2)
    ((string= suf ".gt") 3)
    (t (error "Unknown XL-8137 condition suffix ~S in ~S" suf ctx))))

(defun encode-xl8137-op (form)
  "Encode a 24-bit Weitek XL-8137 IPU operation S-expression."
  (when (null form)
    (return-from encode-xl8137-op #xE00000)) ; canonical NOP
  (when (integerp form)
    (return-from encode-xl8137-op (logand form #xFFFFFF)))
  (unless (consp form)
    (error "Expected XL-8137 IPU form, got ~S" form))
  (let* ((head (sym-lc (first form)))
         (args (rest form)))
    (multiple-value-bind (base suf) (split-dot-suffix head)
      (cond
        ;; Canonical NOP & Coprocessor / FPCN mux
        ((string= head "nop") #xE00000)
        ((string= head "cop")
         (logand (first args) #xFFFFFF))
        ((or (string= head "fpcn")
             (and (>= (length head) 5) (string= (subseq head 0 5) "fpcn:")))
         (let* ((sel-name (if (string= head "fpcn")
                              (sym-lc (first args))
                              (subseq head 5)))
                (sel (cond
                       ((string= sel-name "p3-src")    0)
                       ((string= sel-name "p3-dst")    1)
                       ((string= sel-name "diff-sign") 2)
                       ((string= sel-name "fpu-coint") 3)
                       (t (error "Unknown FPCN source ~S in ~S" sel-name form)))))
           (logior #xE00000 (ash sel 19))))

        ;; Halfword immediate loads
        ((string= head "ldhi")
         (let ((ra (require-xl-reg (first args) form))
               (imm (logand (second args) #xFFFF)))
           (logior (ash 2 21) (ash ra 16) imm)))
        ((string= head "mhwhi")
         (let ((ra (require-xl-reg (first args) form))
               (imm (logand (second args) #xFFFF)))
           (logior (ash 3 21) (ash ra 16) imm)))

        ;; Deposit / Merge / Extract (static)
        ((member head '("dep" "mrg" "ext" "mrgi") :test #'string=)
         (let* ((ra (require-xl-reg (first args) form))
                (rb-or-imm (second args))
                (shf (encode-unsigned (third args) 5 form))
                (len-in (fourth args))
                (f2 (if (= len-in 32) 0 (encode-unsigned len-in 5 form)))
                (top3 (if (member head '("dep" "mrg") :test #'string=) 0 1))
                (bit5 (if (member head '("mrg" "mrgi") :test #'string=) 1 0))
                (rb (if (string= head "mrgi")
                        (encode-signed rb-or-imm 5 form)
                        (require-xl-reg rb-or-imm form))))
           (logior (ash top3 21) (ash ra 16) (ash f2 11) (ash shf 6) (ash bit5 5) rb)))

        ;; Dynamic field ops: (ddep rA rB [len-or-:flr])
        ((member head '("ddep" "dmrg" "dext") :test #'string=)
         (let* ((ra (require-xl-reg (first args) form))
                (rb (require-xl-reg (second args) form))
                (len-arg (third args))
                (flr-p (or (null len-arg) (eq len-arg :flr)
                           (and (symbolp len-arg) (string= (sym-lc len-arg) ".flr"))))
                (f2 (if flr-p 0 (if (= len-arg 32) 0 (encode-unsigned len-arg 5 form))))
                (ext (+ (cond ((string= head "ddep") 0)
                              ((string= head "dmrg") 2)
                              (t 4))
                        (if flr-p 1 0))))
           (logior (ash 4 21) (ash ra 16) (ash f2 11) (ash #b111 8) (ash ext 5) rb)))

        ;; addi10 rC rA imm10
        ((string= head "addi10")
         (let ((rc (require-xl-reg (first args) form))
               (ra (require-xl-reg (second args) form))
               (imm10 (encode-signed (third args) 10 form)))
           (logior (ash 5 21) (ash ra 16) (ash rc 11) (ash 1 10) imm10)))

        ;; Arithmetic (top3 = 4)
        ((member base '("addu" "subu" "addcu" "subbu" "addi" "rsubi"
                        "add" "sub" "addc0" "subc0" "addc" "subb" "addic" "rsubic")
                 :test #'string=)
         (let* ((cn (xl8137-cn-code suf form))
                (rc (require-xl-reg (first args) form))
                (ext (cond
                       ((string= base "addu")   #b0000)
                       ((string= base "subu")   #b0001)
                       ((string= base "addcu")  #b0010)
                       ((string= base "subbu")  #b0011)
                       ((string= base "addi")   #b0100)
                       ((string= base "rsubi")  #b0101)
                       ((string= base "add")    #b0110)
                       ((string= base "sub")    #b0111)
                       ((string= base "addc0")  #b1000)
                       ((string= base "subc0")  #b1001)
                       ((string= base "addc")   #b1010)
                       ((string= base "subb")   #b1011)
                       ((string= base "addic")  #b1100)
                       ((string= base "rsubic") #b1101)))
                (sub-order-p (member base '("subu" "subbu" "sub" "subc0" "subb") :test #'string=))
                (imm-p (member base '("addi" "rsubi" "addic" "rsubic") :test #'string=))
                (rsub-p (member base '("rsubi" "rsubic") :test #'string=))
                (ra (cond
                      (rsub-p (require-xl-reg (third args) form))
                      (sub-order-p (require-xl-reg (third args) form))
                      (t (require-xl-reg (second args) form))))
                (rb (cond
                      (rsub-p (encode-signed (second args) 5 form))
                      (imm-p (encode-signed (third args) 5 form))
                      (sub-order-p (require-xl-reg (second args) form))
                      (t (require-xl-reg (third args) form)))))
           (logior (ash 4 21) (ash ra 16) (ash rc 11) (ash ext 7) (ash cn 5) rb)))

        ;; Special IPU register moves: (mov rA .psr/.adr/.am/.al) / (mov .flr/.sar rB)
        ((and (string= head "mov")
              (or (and (symbolp (second args)) (char= (char (sym-lc (second args)) 0) #\.))
                  (and (symbolp (first args))  (char= (char (sym-lc (first args)) 0) #\.))))
         (let ((d (sym-lc (first args)))
               (s (sym-lc (second args))))
           (cond
             ((string= s ".al")  (logior (ash 7 21) (ash (require-xl-reg (first args) form) 16) (ash #b00100 11) #x7E0))
             ((string= s ".am")  (logior (ash 7 21) (ash (require-xl-reg (first args) form) 16) (ash #b00111 11) #x7E0))
             ((string= s ".psr") (logior (ash 7 21) (ash (require-xl-reg (first args) form) 16) (ash #b10000 11) #x7E0))
             ((string= s ".adr") (logior (ash 7 21) (ash (require-xl-reg (first args) form) 16) (ash #b10001 11) #x7E0))
             ((string= d ".flr") (logior (ash 7 21) (ash #b01010 11) #x7E0 (require-xl-reg (second args) form)))
             ((string= d ".sar") (logior (ash 7 21) (ash #b01011 11) #x7E0 (require-xl-reg (second args) form)))
             (t (error "Unsupported XL-8137 special mov ~S" form)))))

        ;; Logical (top3 = 5, bit10 = 0)
        ((member base '("clr" "and" "andn" "mov" "nand2" "xor" "or" "nor"
                        "xnor" "not" "orn" "orn2" "nand" "set1")
                 :test #'string=)
         (let* ((c (cond ((string= suf "") 0)
                         ((string= suf ".bnz") 1)
                         (t (error "Unknown logical suffix ~S in ~S" suf form))))
                (rc (require-xl-reg (first args) form))
                (ext (cond
                       ((string= base "clr")   #b1111)
                       ((string= base "and")   #b1110)
                       ((string= base "andn")  #b1101)
                       ((string= base "mov")   #b1100)
                       ((string= base "nand2") #b1011)
                       ((string= base "xor")   #b1001)
                       ((string= base "or")    #b1000)
                       ((string= base "nor")   #b0111)
                       ((string= base "xnor")  #b0110)
                       ((string= base "orn")   #b0100)
                       ((string= base "not")   #b0011)
                       ((string= base "orn2")  #b0010)
                       ((string= base "nand")  #b0001)
                       ((string= base "set1")  #b0000)))
                (swap-p (member base '("nand2" "orn2") :test #'string=))
                (ra (cond
                      ((member base '("clr" "set1") :test #'string=) 0)
                      (swap-p (require-xl-reg (third args) form))
                      (t (require-xl-reg (second args) form))))
                (rb (cond
                      ((member base '("clr" "set1" "mov" "not") :test #'string=) 0)
                      (swap-p (require-xl-reg (second args) form))
                      (t (require-xl-reg (third args) form)))))
           (logior (ash 5 21) (ash ra 16) (ash rc 11) (ash ext 6) (ash c 5) rb)))

        ;; Address with signed 16-bit displacement OR indexed register:
        ;; (adr rA disp16) or (adr rA rB [ixs])
        ((string= head "adr")
         (let ((ra (require-xl-reg (first args) form))
               (op2 (second args)))
           (if (integerp op2)
               (logior (ash 6 21) (ash ra 16) (encode-signed op2 16 form))
               (let ((rb (require-xl-reg op2 form))
                     (ixs (if (third args) (encode-unsigned (third args) 2 form) 0)))
                 (logior (ash 7 21) (ash ra 16) (ash 1 10) (ash #b100 7) (ash ixs 5) rb)))))

        ;; Indexed/disp address-gen ops (top3=7, bit10=1)
        ((member head '("adra" "adrai" "adrb" "adrbi" "adri" "addx") :test #'string=)
         (let* ((ext (cond
                       ((string= head "adra")  #b000)
                       ((string= head "adrai") #b001)
                       ((string= head "adrb")  #b010)
                       ((string= head "adrbi") #b011)
                       ((string= head "adri")  #b101)
                       ((string= head "addx")  #b110)))
                (no-rc-p (string= head "adri"))
                (imm-p (member head '("adrai" "adrbi" "adri") :test #'string=))
                (rc (if no-rc-p 0 (require-xl-reg (first args) form)))
                (ra (require-xl-reg (if no-rc-p (first args) (second args)) form))
                (op3 (if no-rc-p (second args) (third args)))
                (op4 (if no-rc-p (third args) (fourth args)))
                (rb (if imm-p (encode-signed op3 5 form) (require-xl-reg op3 form)))
                (ixs (if op4 (encode-unsigned op4 2 form) 0)))
           (logior (ash 7 21) (ash ra 16) (ash rc 11) (ash 1 10) (ash ext 7) (ash ixs 5) rb)))

        ;; Bitwise merge / Perfect exchange / Housekeeping (top3=7, bits 10..7=1111)
        ((string= head "bmrg")
         (logior (ash 7 21) (ash (require-xl-reg (second args) form) 16)
                 (ash (require-xl-reg (first args) form) 11)
                 #x7A0 (require-xl-reg (third args) form)))
        ((string= head "pexch")
         (logior (ash 7 21) (ash (require-xl-reg (first args) form) 16)
                 (ash (encode-unsigned (third args) 5 form) 11)
                 #x7C0 (require-xl-reg (second args) form)))
        ((string= head "ad.adr")  #xE0C7E0)
        ((string= head "swbank")
         (if args
             (logior (ash 7 21) (ash (require-xl-reg (first args) form) 16) (ash #b11100 11) #x7E0)
             (logior (ash 7 21) (ash #b11101 11) #x7E0)))
        ((member head '("mul" "div" "ldamal" "amadd" "prienc" "swpsr" "ldpsrad") :test #'string=)
         (let ((f2 (cond
                     ((string= head "mul")     #b00000)
                     ((string= head "div")     #b00010)
                     ((string= head "ldamal")  #b00011)
                     ((string= head "amadd")   #b00101)
                     ((string= head "prienc")  #b01000)
                     ((string= head "swpsr")   #b10010)
                     ((string= head "ldpsrad") #b10011))))
           (logior (ash 7 21) (ash (require-xl-reg (first args) form) 16)
                   (ash f2 11) #x7E0 (require-xl-reg (second args) form))))
        ((member head '("amaddi" "amaddis") :test #'string=)
         (let ((f2 (if (string= head "amaddis") #b00110 #b00111)))
           (logior (ash 7 21) (ash (require-xl-reg (first args) form) 16)
                   (ash f2 11) #x7E0 (encode-signed (second args) 5 form))))

        (t
         (error "Unknown Weitek XL-8137 IPU form: ~S" form))))))

;;; ---------------------------------------------------------------------------
;;; Full 56-Bit Photon ASQ Instruction Encoder (Bank 0 + Bank 1 + Fixups)
;;; ---------------------------------------------------------------------------

(defun split-asq-kwargs (list)
  "Split positional args from trailing keyword args (:ipu, :bank1).
Returns (VALUES pos-args ipu-form bank1-spec)."
  (let ((pos nil)
        (ipu nil)
        (bank1 nil)
        (p list))
    (loop while p do
      (let ((x (pop p)))
        (cond
          ((eq x :ipu)
           (unless p (error "Missing value after :ipu in ~S" list))
           (setf ipu (pop p)))
          ((eq x :bank1)
           (unless p (error "Missing value after :bank1 in ~S" list))
           (setf bank1 (pop p)))
          (t
           (push x pos)))))
    (values (nreverse pos) ipu bank1)))

(defun encode-xl8136-long-00-mov (dst src form)
  "Encode XL-8136 #x00 intrasystem register transfer (mov dst src)."
  (let* ((d-reg (parse-xl-reg dst))
         (s-reg (parse-xl-reg src))
         (d-adbus (and (symbolp dst) (string= (sym-lc dst) ".adbus")))
         (s-adbus (and (symbolp src) (string= (sym-lc src) ".adbus"))))
    (cond
      ;; Note: decode-xl8136-long-00 prints:
      ;;   op3=001 (RIP -> reg): "mov rA, <reg>"  (first operand is source rA, second is target reg!)
      ;;   op3=011 (reg -> RIP): "mov <reg>, rA"  (first operand is source reg, second is target rA!)
      ;;   Wait: match the exact disassembler convention!
      ;;   In test-framethrower.lisp:
      ;;     #x00613800 = "mov .tim, r1"  (op3=011 -> reads .tim into r1)
      ;;     #x00203000 = "mov r0, .tim"  (op3=001 -> writes r0 into .tim)
      ;;     #x003DC000 = "mov r29, asq:sync-control" (op3=001 -> writes r29 into asq:sync-control)
      ;;     #x007D8000 = "mov asq:sync-control, r29" (op3=011 -> reads asq:sync-control into r29)
      (d-reg
       ;; RIP -> RCS internal or external reg (op3 = 001)
       (let ((int-code (xl8136-write-internal-reg-code src))
             (ext-reg  (photon-asq-ad-write-reg-code src)))
         (cond
           (int-code
            (logior (ash #b001 21) (ash d-reg 16) (ash int-code 11)))
           (ext-reg
            (let ((extn (+ 8 (ash ext-reg -3)))
                  (sub3 (logand ext-reg 7)))
              (logior (ash #b001 21) (ash d-reg 16) (ash (logior #x10 extn) 11) (ash sub3 8))))
           (t nil))))
      (s-reg
       ;; RCS internal or external reg -> RIP (op3 = 011)
       (let ((int-code (xl8136-read-internal-reg-code dst)))
         (if int-code
             (logior (ash #b011 21) (ash s-reg 16) (ash int-code 11))
             (multiple-value-bind (extn sub11) (photon-asq-ad-read-reg-code dst)
               (when extn
                 (logior (ash #b011 21) (ash s-reg 16) (ash (logior #x10 extn) 11) sub11))))))
      (d-adbus
       (let ((int-code (xl8136-write-internal-reg-code src))
             (ext-reg  (photon-asq-ad-write-reg-code src)))
         (cond
           (int-code (logior (ash #b11 22) (ash int-code 11)))
           (ext-reg
            (let ((extn (+ 8 (ash ext-reg -3)))
                  (sub3 (logand ext-reg 7)))
              (logior (ash #b11 22) (ash (logior #x10 extn) 11) (ash sub3 8))))
           (t (error "Unknown .adbus write target ~S in ~S" src form)))))
      (s-adbus
       (let ((int-code (xl8136-read-internal-reg-code dst)))
         (if int-code
             (logior (ash #b11 22) (ash int-code 11))
             (multiple-value-bind (extn sub11) (photon-asq-ad-read-reg-code dst)
               (unless extn
                 (error "Unknown .adbus read source ~S in ~S" dst form))
               (logior (ash #b11 22) (ash (logior #x10 extn) 11) sub11)))))
      (t nil))))

(defun encode-asq-instruction (form pc)
  "Encode a 56-bit Photon ASQ instruction form at PC.
Returns (VALUES bank0-u32 bank1-u24 fixup-plist-or-nil).
Fixup plist (when a branch references a symbolic label):
  (:kind :bsr28|:br24|:bf5|:shsob5|:shbr5 :label sym :pc pc)."
  (unless (consp form)
    (error "Expected Photon ASQ instruction form, got ~S" form))
  (let* ((unwrapped (if (string= (sym-lc (first form)) "asq")
                        (rest form)
                        form))
         (head-raw (first unwrapped)))
    ;; Support (asq (rts) :ipu (adr r30 #x403D) :bank1 (no-preempt))
    (when (consp head-raw)
      (multiple-value-bind (pos ipu bank1) (split-asq-kwargs (rest unwrapped))
        (declare (ignore pos))
        (let ((merged (append head-raw
                              (when ipu (list :ipu ipu))
                              (when bank1 (list :bank1 bank1)))))
          (return-from encode-asq-instruction (encode-asq-instruction merged pc)))))
    (let ((head (sym-lc head-raw)))
      (multiple-value-bind (args ipu-form bank1-spec) (split-asq-kwargs (rest unwrapped))
        (let ((b1 (encode-photon-bank1 bank1-spec)))
          (cond
            ;; Raw passthrough: (asq-word bank0 [bank1])
            ((string= head "asq-word")
             (let ((w0 (logand (first args) #xFFFFFFFF))
                   (w1 (if (second args) (logand (second args) #xFFFFFF) b1)))
               (values w0 w1 nil)))

            ;; Long branches / calls with PC-relative target
            ((string= head "bsr")
             (let ((tgt (first args)))
               (if (integerp tgt)
                   (values (logior (ash #b0001 28) (encode-signed (- tgt pc) 28 form)) b1 nil)
                   (values (ash #b0001 28) b1 (list :kind :bsr28 :label tgt :pc pc)))))
            ((member head '("sob" "br" "brp") :test #'string=)
             (let ((hi8 (cond ((string= head "sob") #x01)
                              ((string= head "br")  #x02)
                              (t #x03)))
                   (tgt (first args)))
               (if (integerp tgt)
                   (values (logior (ash hi8 24) (encode-signed (- tgt pc) 24 form)) b1 nil)
                   (values (ash hi8 24) b1 (list :kind :br24 :label tgt :pc pc)))))

            ;; Long #x00 ops: rfi0, trap, push, pop, peek
            ((string= head "rfi0")
             (values #x00E02800 b1 nil))
            ((string= head "trap")
             (values (logior (ash #b11 22) (ash #b00010 11) (encode-unsigned (first args) 11 form)) b1 nil))
            ((member head '("push" "pop" "peek") :test #'string=)
             (let* ((op (first args))
                    (adbus-p (and (symbolp op) (string= (sym-lc op) ".adbus")))
                    (ra (if adbus-p 0 (require-xl-reg op form)))
                    (op3 (cond
                           ((and (string= head "push") adbus-p) #b100)
                           ((string= head "push") #b000)
                           (adbus-p #b101)
                           (t #b010)))
                    (ext2 (if (string= head "peek") #b00001 #b00000)))
               (values (logior (ash op3 21) (ash ra 16) (ash ext2 11)) b1 nil)))

            ;; Short conditional forward branches: bf, bt, bfpf, bfpt (+0..+31)
            ((member head '("bf" "bt" "bfpf" "bfpt") :test #'string=)
             (let* ((c (if (member head '("bt" "bfpt") :test #'string=) 1 0))
                    (lo24 (encode-xl8137-op ipu-form))
                    (tgt (first args)))
               (if (integerp tgt)
                   (let ((disp (encode-unsigned (- tgt pc) 5 form)))
                     (values (logior (ash #b01 30) (ash c 29) (ash disp 24) lo24) b1 nil))
                   (values (logior (ash #b01 30) (ash c 29) lo24)
                           b1 (list :kind :bf5 :label tgt :pc pc)))))

            ;; Short backward loop branch shsob (-32..-1)
            ((string= head "shsob")
             (let ((lo24 (encode-xl8137-op ipu-form))
                   (tgt (first args)))
               (if (integerp tgt)
                   (let ((disp (- tgt pc)))
                     (unless (<= -32 disp -1)
                       (error "shsob displacement ~D out of range [-32..-1] in ~S" disp form))
                     (values (logior (ash #b001 29) (ash (+ disp 32) 24) lo24) b1 nil))
                   (values (logior (ash #b001 29) lo24)
                           b1 (list :kind :shsob5 :label tgt :pc pc)))))

            ;; Short signed branch shbr (-16..+15)
            ((string= head "shbr")
             (let ((lo24 (encode-xl8137-op ipu-form))
                   (tgt (first args)))
               (if (integerp tgt)
                   (values (logior (ash #b100 29) (ash (encode-signed (- tgt pc) 5 form) 24) lo24) b1 nil)
                   (values (logior (ash #b100 29) lo24)
                           b1 (list :kind :shbr5 :label tgt :pc pc)))))

            ;; Short load/store sequencer ops: ld rN, ldc cN, stc cN
            ((string= head "ld")
             (let ((rd (require-xl-reg (first args) form))
                   (lo24 (encode-xl8137-op ipu-form)))
               (values (logior (ash #b110 29) (ash rd 24) lo24) b1 nil)))
            ((member head '("ldc" "stc") :test #'string=)
             (let ((cd (or (parse-cop-reg (first args))
                           (error "Expected c0..c31 in ~S" form)))
                   (hi3 (if (string= head "ldc") #b111 #b101))
                   (lo24 (encode-xl8137-op ipu-form)))
               (values (logior (ash hi3 29) (ash cd 24) lo24) b1 nil)))

            ;; Fixed short sequencer ops (#x04..#x0F)
            ((member head '("rfi1" "revneut" "cont" "loop" "endloop.f" "endloop.fpf"
                            "st" "bsrstk" "ovneut" "endloop.t" "endloop.fpt"
                            "rts" "brstkp" "ovneuti")
                     :test #'string=)
             (let ((hi8 (cond
                          ((string= head "rfi1")        #x04)
                          ((string= head "revneut")     #x05)
                          ((string= head "cont")        #x06)
                          ((string= head "loop")        #x07)
                          ((member head '("endloop.f" "endloop.fpf") :test #'string=) #x08)
                          ((string= head "st")          #x09)
                          ((string= head "bsrstk")      #x0A)
                          ((string= head "ovneut")      #x0B)
                          ((member head '("endloop.t" "endloop.fpt") :test #'string=) #x0C)
                          ((string= head "rts")         #x0D)
                          ((string= head "brstkp")      #x0E)
                          ((string= head "ovneuti")     #x0F)))
                   (lo24 (encode-xl8137-op ipu-form)))
               (values (logior (ash hi8 24) lo24) b1 nil)))

            ;; Check XL-8136 #x00 mov (internal/external ASQ register) before IPU mov
            ((and (string= head "mov")
                  (= (length args) 2)
                  (let ((m (encode-xl8136-long-00-mov (first args) (second args) form)))
                    (when m
                      (return-from encode-asq-instruction (values m b1 nil))))))

            ;; Otherwise treat as standalone XL-8137 IPU op with implicit seq=cont (#x06)
            (t
             (let ((lo24 (encode-xl8137-op (cons head-raw args))))
               (values (logior (ash #x06 24) lo24) b1 nil)))))))))

(defun resolve-asq-fixup (word fixup target-pc)
  "Patch BANK0 word WORD with resolved TARGET-PC according to FIXUP."
  (let* ((kind (getf fixup :kind))
         (pc   (getf fixup :pc))
         (disp (- target-pc pc)))
    (ecase kind
      (:bsr28  (logior (logand word #xF0000000) (encode-signed disp 28 fixup)))
      (:br24   (logior (logand word #xFF000000) (encode-signed disp 24 fixup)))
      (:bf5    (logior (logand word #xE0FFFFFF) (ash (encode-unsigned disp 5 fixup) 24)))
      (:shsob5 (progn
                 (unless (<= -32 disp -1)
                   (error "shsob label ~S displacement ~D out of [-32..-1]" (getf fixup :label) disp))
                 (logior (logand word #xE0FFFFFF) (ash (+ disp 32) 24))))
      (:shbr5  (logior (logand word #xE0FFFFFF) (ash (encode-signed disp 5 fixup) 24))))))

(defun assemble-asq-forms (forms &key (base-pc 0))
  "Assemble a list of Photon ASQ forms (including (label sym) and (org addr)) into
(VALUES bank0-vec bank1-vec loaded-mask symtab).
Each vector has length 32768 (full Photon ASQ microcode address space)."
  (let ((bank0  (make-array 32768 :element-type '(unsigned-byte 32) :initial-element 0))
        (bank1  (make-array 32768 :element-type '(unsigned-byte 32) :initial-element 0))
        (loaded (make-array 32768 :element-type 'boolean :initial-element nil))
        (symtab (make-hash-table :test #'equal))
        (fixups nil)
        (pc     base-pc))
    (dolist (f forms)
      (unless (consp f)
        (error "Expected ASQ form, got ~S" f))
      (let ((head (sym-lc (first f))))
        (cond
          ((string= head "label")
           (let ((key (sym-lc (second f))))
             (when (gethash key symtab)
               (error "Duplicate ASQ label: ~S" (second f)))
             (setf (gethash key symtab) pc)))
          ((string= head "org")
           (let ((addr (second f)))
             (unless (and (integerp addr) (<= 0 addr 32767))
               (error "ASQ (org ...) address out of 0..#x7FFF: ~S" addr))
             (setf pc addr)))
          (t
           (unless (<= 0 pc 32767)
             (error "ASQ PC #x~X exceeds 32 KW microcode RAM" pc))
           (multiple-value-bind (w0 w1 fx) (encode-asq-instruction f pc)
             (setf (aref bank0 pc) w0
                   (aref bank1 pc) w1
                   (aref loaded pc) t)
             (when fx
               (push (cons pc fx) fixups))
             (incf pc))))))
    (dolist (entry fixups)
      (let* ((addr (car entry))
             (fx   (cdr entry))
             (lbl  (sym-lc (getf fx :label)))
             (tgt  (gethash lbl symtab)))
        (unless tgt
          (error "Undefined ASQ label: ~S" (getf fx :label)))
        (setf (aref bank0 addr) (resolve-asq-fixup (aref bank0 addr) fx tgt))))
    (values bank0 bank1 loaded symtab)))

(defun emit-asq-scheme-loader (bank0 bank1 loaded &key (stream *standard-output*) (boards '(0 1 2 3)))
  "Emit an s7 Scheme snippet that writes the assembled 56-bit ASQ microcode directly
into FrameThrower MICROCODE-BANK-0/1 via ivasm/emulator scripting."
  (format stream ";; Generated by ivasm — 56-bit Photon ASQ microcode image~%")
  (format stream ";; Boards: ~{~D~^ ~}~%" boards)
  (let ((count 0))
    (loop for a from 0 below 32768 when (aref loaded a) do (incf count))
    (format stream "(define *asq-ucode-words* '(~%")
    (loop for a from 0 below 32768 when (aref loaded a) do
      (format stream "  (#x~4,'0X #x~8,'0X #x~6,'0X)~%"
              a (aref bank0 a) (aref bank1 a)))
    (format stream ")) ; ~D words~%" count)))
