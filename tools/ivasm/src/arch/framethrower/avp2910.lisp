;;;; SPDX-License-Identifier: MIT
;;;; arch/framethrower/avp2910.lisp — AMD Am2910A AVP Sync-Sequencer Disassembler
;;;;
;;;; Decodes NTSC/PAL-AVP (32-bit Bank 0/1) and UNIVERSAL-AVP (32-bit Low +
;;;; 32-bit High Bank 1/2) sync-sequencer microcode words from microload-74.ibin.
;;;;
;;;; Word format (32-bit low word):
;;;;   <11:0>  12-bit branch target / loop counter immediate (D11..D0)
;;;;   <15:12> 4-bit AMD Am2910A sequencer instruction (I3..I0):
;;;;             0=JZ    1=CJS   2=JMAP  3=CJP   4=PUSH  5=JSRP  6=CJV   7=JRP
;;;;             8=RFCT  9=RPCT  A=CRTN  B=CJPP  C=LDCT  D=LOOP  E=CONT  F=TWB
;;;;   <31:16> 16-bit horizontal video sync/blanking/clamp/field control signals
;;;; Optional Universal-AVP high word (<31:0>): extended HDTV/trilevel sync bits.

(in-package #:ivasm.framethrower)

(defparameter *am2910-mnemonics*
  #("jz" "cjs" "jmap" "cjp" "push" "jsrp" "cjv" "jrp"
    "rfct" "rpct" "crtn" "cjpp" "ldct" "loop" "cont" "twb")
  "Standard AMD Am2910A 4-bit microprogram sequencer opcodes 0..15.")

(defun am2910-uses-target-p (op)
  "Return T if Am2910A opcode OP uses <11:0> as a jump/branch target address."
  (member op '(1 2 3 5 6 7 9 11 15)))

(defun am2910-uses-count-p (op)
  "Return T if Am2910A opcode OP uses <11:0> as a counter / immediate value."
  (member op '(4 12)))

(defun decode-avp2910-word (lo-word &optional (hi-word 0) (addr 0))
  "Decode a 32-bit (or 64-bit Universal-AVP) Am2910A sync microinstruction.
Returns (VALUES MNEMONIC-STRING OK-P TARGET-OR-NIL)."
  (declare (ignore addr))
  (let* ((w    (logand lo-word #xFFFFFFFF))
         (op   (ldb (byte 4 12) w))
         (imm  (ldb (byte 12 0) w))
         (ctrl (ldb (byte 16 16) w))
         (mnem (aref *am2910-mnemonics* op))
         (tgt  (when (am2910-uses-target-p op) imm))
         (op-str (cond
                   ((am2910-uses-target-p op)
                    (format nil "~A #x~3,'0X" mnem imm))
                   ((am2910-uses-count-p op)
                    (if (zerop imm)
                        mnem
                        (format nil "~A #x~3,'0X (~D)" mnem imm imm)))
                   ((zerop imm)
                    mnem)
                   (t
                    (format nil "~A #x~3,'0X" mnem imm))))
         (hi   (logand hi-word #xFFFFFFFF))
         (full (if (zerop hi)
                   (format nil "~22A ; ctrl=#x~4,'0X" op-str ctrl)
                   (format nil "~22A ; ctrl=#x~4,'0X hi=#x~8,'0X" op-str ctrl hi))))
    (values full t tgt)))

(defun format-avp2910-instruction (lo-word hi-word addr &key (universal-p nil))
  "Format a single AVP Am2910A sync-sequencer line for ivasm disasm-asq."
  (multiple-value-bind (asm ok tgt)
      (decode-avp2910-word lo-word (if universal-p hi-word 0) addr)
    (declare (ignore tgt))
    (values (if universal-p
                (format nil "  #x~4,'0X: ~8,'0X ~8,'0X  ~A"
                        addr (logand lo-word #xFFFFFFFF) (logand hi-word #xFFFFFFFF) asm)
                (format nil "  #x~4,'0X: ~8,'0X  ~A"
                        addr (logand lo-word #xFFFFFFFF) asm))
            ok)))
