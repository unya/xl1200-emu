;;;; SPDX-License-Identifier: MIT
;;;; suite-fpa-hw.lisp — Suite 5 (0x20):
;;;;   * Weitek W3x64 FPA single-float arithmetic, comparisons & rounding
;;;;   * Plain XL1200 motherboard essentials: Merlin-II Cache Ctrl, LEDs, 1-bpp VRAM pattern

(defproc suite-fpa-hw-run (0 0)
  ;; Locals: lp0=tmp, lp1=pma/rem, lp2=cnt
  (push-n-nils (imm 3))

  ;; Enable Weitek W3x64 Floating-Point Coprocessor (internal register #o021)
  (push-fixnum 1)
  (write-internal-register :fp-coprocessor-present)

  ;; 1. IEEE-754 Single-Float Arithmetic (Weitek W3x64 FPA)
  ;;    1.5f (#x3FC00000) + 2.5f (#x40200000) = 4.0f (#x40800000)
  (word :cdr :jump :dtp :single-float :data #x3FC00000)
  (word :cdr :jump :dtp :single-float :data #x40200000)
  (add (sp-pop))
  (set-tag (imm #o10)) ; raw IEEE-754 bits as fixnum
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0601) (push (lp 0)) (push-fixnum #x40800000))

  ;; 1.5f - 4.0f = -2.5f (#xC0200000)
  (word :cdr :jump :dtp :single-float :data #x3FC00000)
  (word :cdr :jump :dtp :single-float :data #x40800000)
  (sub (sp-pop))
  (set-tag (imm #o10))
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0602) (push (lp 0)) (push-fixnum #xC0200000))

  ;; 1.5f * 3.0f (#x40400000) = 4.5f (#x40900000)
  (word :cdr :jump :dtp :single-float :data #x3FC00000)
  (word :cdr :jump :dtp :single-float :data #x40400000)
  (multiply (sp-pop))
  (set-tag (imm #o10))
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0603) (push (lp 0)) (push-fixnum #x40900000))

  ;; 9.0f (#x41100000) / 2.0f (#x40000000) = 4.5f (#x40900000)
  (word :cdr :jump :dtp :single-float :data #x41100000)
  (word :cdr :jump :dtp :single-float :data #x40000000)
  (quotient (sp-pop))
  (set-tag (imm #o10))
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0604) (push (lp 0)) (push-fixnum #x40900000))

  ;; UNARY-MINUS on single-float: -(2.5f) = -2.5f (#xC0200000)
  (word :cdr :jump :dtp :single-float :data #x40200000)
  (unary-minus (sp-pop))
  (set-tag (imm #o10))
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0605) (push (lp 0)) (push-fixnum #xC0200000))

  ;; Float predicates & comparisons (forces ASM slow-path bailout on non-fixnum operands!)
  (word :cdr :jump :dtp :single-float :data #x00000000) ; +0.0f
  (zerop (sp-pop))
  (branch-false sfh-fail)
  (word :cdr :jump :dtp :single-float :data #xC0200000) ; -2.5f
  (minusp (sp-pop))
  (branch-false sfh-fail)
  (word :cdr :jump :dtp :single-float :data #x3FC00000) ; +1.5f
  (plusp (sp-pop))
  (branch-false sfh-fail)

  ;; Single-float vs single-float comparisons: 2.0f < 2.5f, 3.0f > 2.5f, 4.0f = 4.0f
  (word :cdr :jump :dtp :single-float :data #x40000000)
  (word :cdr :jump :dtp :single-float :data #x40200000)
  (lessp (sp-pop))
  (branch-false sfh-fail)

  (word :cdr :jump :dtp :single-float :data #x40400000)
  (word :cdr :jump :dtp :single-float :data #x40200000)
  (greaterp (sp-pop))
  (branch-false sfh-fail)

  (word :cdr :jump :dtp :single-float :data #x40800000)
  (word :cdr :jump :dtp :single-float :data #x40800000)
  (equal-number (sp-pop))
  (branch-false sfh-fail)

  ;; Exact integer division rounding modes (each pushes quotient then remainder):
  ;;   FLOOR(-7, 3)    -> q=-3, r=2
  ;;   CEILING(7, 3)   -> q=3,  r=-2
  ;;   TRUNCATE(-7, 3) -> q=-2, r=-1
  ;;   ROUND(5, 2)     -> q=2,  r=1 (banker's tie-to-even)
  (push-fixnum -7)
  (floor (imm 3))
  (pop (lp 1)) ; remainder = 2
  (pop (lp 0)) ; quotient = -3
  (call-void diag-assert-eq (push-fixnum #x0606) (push (lp 0)) (push-fixnum -3))
  (call-void diag-assert-eq (push-fixnum #x0607) (push (lp 1)) (push-fixnum 2))

  (push-fixnum 7)
  (ceiling (imm 3))
  (pop (lp 1)) ; remainder = -2
  (pop (lp 0)) ; quotient = 3
  (call-void diag-assert-eq (push-fixnum #x0608) (push (lp 0)) (push-fixnum 3))
  (call-void diag-assert-eq (push-fixnum #x0609) (push (lp 1)) (push-fixnum -2))

  (push-fixnum -7)
  (truncate (imm 3))
  (pop (lp 1)) ; remainder = -1
  (pop (lp 0)) ; quotient = -2
  (call-void diag-assert-eq (push-fixnum #x060A) (push (lp 0)) (push-fixnum -2))
  (call-void diag-assert-eq (push-fixnum #x060B) (push (lp 1)) (push-fixnum -1))

  (push-fixnum 5)
  (round (imm 2))
  (pop (lp 1)) ; remainder = 1
  (pop (lp 0)) ; quotient = 2
  (call-void diag-assert-eq (push-fixnum #x060C) (push (lp 0)) (push-fixnum 2))
  (call-void diag-assert-eq (push-fixnum #x060D) (push (lp 1)) (push-fixnum 1))

  ;; 2. Plain XL1200 Motherboard Hardware: Cache Ctrl readback + 1-bpp VRAM pattern
  (pma-read PMA-CACHE-CTRL)
  (ldb (byte 2 0))
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x060E) (push (lp 0)) (push-fixnum 2))

  ;; Write deterministic 256-word checkerboard + P-DPB stripe to 1-bpp monochrome VRAM
  (push-pma PMA-VRAM-BASE)
  (pop (lp 1))
  (push-fixnum 256)
  (pop (lp 2))
(:label sfh-vram-loop)
  (push (lp 1))
  (push-fixnum #x55AA33CC)
  (push (lp 2))
  (32-bit-plus (sp-pop))
  (memory-write (sp-pop))
  (pointer-increment (lp 1))
  (decrement (lp 2))
  (push (lp 2))
  (plusp (sp-pop))
  (branch-true sfh-vram-loop)

  ;; Exercise OP_P_DPB on VRAM word 0 and read back
  (push-fixnum #xDE)
  (push-pma PMA-VRAM-BASE)
  (p-dpb (byte 8 16))
  (pma-read PMA-VRAM-BASE)
  (ldb (byte 8 16))
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x060F) (push (lp 0)) (push-fixnum #xDE))

  (call-void diag-mark-suite (push-fixnum #x20))
  (ret-fixnum 1)

(:label sfh-fail)
  (call-void diag-fail (push-fixnum #x06FF) (push-fixnum 0) (push-fixnum 1)))
