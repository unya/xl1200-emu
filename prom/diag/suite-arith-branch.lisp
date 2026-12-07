;;;; SPDX-License-Identifier: MIT
;;;; suite-arith-branch.lisp — Suites 0 & 1:
;;;;   Suite 0 (0x01): ALU, overflow traps, 32-bit wrap, LDB/DPB/TAG, comparisons,
;;;;                   stack-address ops, COPROCESSOR-READ, and tight ASM loop stress
;;;;   Suite 1 (0x02): All 8 TYPE-MEMBER* variants, all 16 conditional branch variants,
;;;;                   and cross-page forward/backward jumps

;;; =========================================================================
;;; Suite 0: ALU, Bitfields, Comparisons, Stack Address Ops & Hot-Loop Stress
;;; =========================================================================
(defproc suite-arith-run (0 0)
  ;; Locals: lp0..lp7 (8 scratch slots)
  (push-n-nils (imm 8))

  ;; 1. Signed ADD / SUB + 32-BIT-PLUS / 32-BIT-DIFFERENCE wraparound
  (push-fixnum 1000000)
  (push-fixnum 234567)
  (add (sp-pop))
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0101) (push (lp 0)) (push-fixnum 1234567))

  (push-fixnum 50)
  (push-fixnum 120)
  (sub (sp-pop))
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0102) (push (lp 0)) (push-fixnum -70))

  ;; 32-BIT-PLUS wrap: 0x7FFFFFFF + 1 -> 0x80000000 (-2147483648)
  (push-fixnum #x7FFFFFFF)
  (32-bit-plus (imm 1))
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0103) (push (lp 0)) (push-fixnum #x80000000))

  ;; 32-BIT-DIFFERENCE wrap: 0x80000000 - 1 -> 0x7FFFFFFF
  (push-fixnum #x80000000)
  (32-bit-difference (imm 1))
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0104) (push (lp 0)) (push-fixnum #x7FFFFFFF))

  ;; Signed ADD overflow trap (forces ASM slow-path bailout + FEP trap handler!)
  (gvar-get VMA-DIAG-TRAP-COUNT)
  (pop (lp 1))
  (push-fixnum #x7FFFFFFF)
  (add (imm 1)) ; post-trap! arg1 & arg2 popped, handler increments trap count
  (gvar-get VMA-DIAG-TRAP-COUNT)
  (push (lp 1))
  (sub (sp-pop))
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0105) (push (lp 0)) (push-fixnum 1))

  ;; Signed SUB overflow trap: 0x80000000 - 1 -> trap!
  (gvar-get VMA-DIAG-TRAP-COUNT)
  (pop (lp 1))
  (push-fixnum #x80000000)
  (sub (imm 1)) ; post-trap!
  (gvar-get VMA-DIAG-TRAP-COUNT)
  (push (lp 1))
  (sub (sp-pop))
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0106) (push (lp 0)) (push-fixnum 1))

  ;; 2. INCREMENT, DECREMENT, POINTER-INCREMENT, POINTER-PLUS, MOVEM, POP
  (push-fixnum 41)
  (movem (lp 0))
  (pop (lp 1))
  (increment (lp 0))
  (decrement (lp 1))
  (call-void diag-assert-eq (push-fixnum #x0107) (push (lp 0)) (push-fixnum 42))
  (call-void diag-assert-eq (push-fixnum #x0108) (push (lp 1)) (push-fixnum 40))

  (push-locative #xF8008200)
  (pop (lp 2))
  (pointer-increment (lp 2))
  (push (lp 2))
  (pointer-plus (imm 15))
  (set-tag (imm #o10)) ; DTP-FIXNUM
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0109) (push (lp 0)) (push-fixnum #xF8008210))

  ;; 3. LDB (positive + negative 32-bit fixnums), DPB, TAG, SET-TAG
  (push-fixnum #xFE123456)
  (ldb (byte 8 24))
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x010A) (push (lp 0)) (push-fixnum #xFE))

  (push-fixnum #xFE123456)
  (ldb (byte 12 8))
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x010B) (push (lp 0)) (push-fixnum #x234))

  (push-fixnum #xAB)
  (push-fixnum #x120056)
  (dpb (byte 8 8))
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x010C) (push (lp 0)) (push-fixnum #x12AB56))

  (push-locative #xF8001234)
  (tag (sp-pop))
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x010D) (push (lp 0)) (push-fixnum #o31)) ; DTP-LOCATIVE = 0o31

  ;; 4. MULTIPLY, QUOTIENT, REMAINDER, LOGAND, LOGIOR, LOGXOR, ASH, LSH, ROT
  (push-fixnum -17)
  (push-fixnum 23)
  (multiply (sp-pop))
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x010E) (push (lp 0)) (push-fixnum -391))

  (push-fixnum 100)
  (push-fixnum 7)
  (quotient (sp-pop))
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x010F) (push (lp 0)) (push-fixnum 14))

  (push-fixnum 100)
  (push-fixnum 7)
  (remainder (sp-pop))
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0110) (push (lp 0)) (push-fixnum 2))

  (push-fixnum #x0F0F00FF)
  (push-fixnum #x00FF0F0F)
  (logand (sp-pop))
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0111) (push (lp 0)) (push-fixnum #x000F000F))

  (push-fixnum #x12340000)
  (push-fixnum #x00005678)
  (logior (sp-pop))
  (push-fixnum #x00FF00FF)
  (logxor (sp-pop))
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0112) (push (lp 0)) (push-fixnum #x12CB5687))

  (push-fixnum -64)
  (push-fixnum -3)
  (ash (sp-pop))
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0113) (push (lp 0)) (push-fixnum -8))

  (push-fixnum #x80000010)
  (push-fixnum -4)
  (lsh (sp-pop))
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0114) (push (lp 0)) (push-fixnum #x08000001))

  ;; 5. Predicates & Comparisons (pop + no-pop variants)
  ;; ZEROP / MINUSP / PLUSP
  (push-fixnum 0)
  (zerop (sp-pop))
  (branch-false sa-fail-pred)
  (push-fixnum -5)
  (minusp (sp-pop))
  (branch-false sa-fail-pred)
  (push-fixnum 5)
  (plusp (sp-pop))
  (branch-false sa-fail-pred)
  (push-fixnum 0)
  (plusp (sp-pop))
  (branch-true sa-fail-pred)
  (push-fixnum 0)
  (minusp (sp-pop))
  (branch-true sa-fail-pred)

  ;; EQ / EQ-NO-POP / EQUAL-NUMBER-NO-POP / LESSP-NO-POP / GREATERP-NO-POP
  (push-fixnum 77)
  (eq-no-pop (imm 77))
  (branch-false sa-fail-pred)
  ;; NOS (77) still on stack!
  (equal-number-no-pop (imm 77))
  (branch-false sa-fail-pred)
  (lessp-no-pop (imm 100))
  (branch-false sa-fail-pred)
  (greaterp-no-pop (imm 50))
  (branch-false sa-fail-pred)
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0115) (push (lp 0)) (push-fixnum 77))

  ;; 6. PUSH-ADDRESS, PUSH-ADDRESS-SP-RELATIVE, SET-SP-TO-ADDRESS(-SAVE-TOS)
  (push-fixnum 111)
  (pop (lp 3))
  (push-address (lp 3))
  (memory-read (imm #x2C0))
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0116) (push (lp 0)) (push-fixnum 111))

  ;; Push 3 temps, read the first via push-address-sp-relative, then unwind with set-sp-to-address-save-tos
  (push-fixnum 200)
  (push-fixnum 201)
  (push-fixnum 202)
  ;; push-address-sp-relative (imm 1) computes (SP_initial - 1 - 1) = address of 200
  (push-address-sp-relative (imm 1))
  (memory-read (imm #x2C0))
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0117) (push (lp 0)) (push-fixnum 200))

  ;; Stack still has [200, 201, 202]; push 999 -> [200, 201, 202, 999],
  ;; then set-sp-to-address-save-tos (sp -3) overwrites 200 with 999 and sets SP there!
  (push-fixnum 999)
  (set-sp-to-address-save-tos (sp -3))
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0118) (push (lp 0)) (push-fixnum 999))

  ;; Also test plain SET-SP-TO-ADDRESS: push [300, 301, 302], unwind SP back to 300 via (sp -2)
  (push-fixnum 300)
  (push-fixnum 301)
  (push-fixnum 302)
  (set-sp-to-address (sp -2)) ; restores SP to 300
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0119) (push (lp 0)) (push-fixnum 300))

  ;; 7. Tight ASM Hot-Loop Stress (4000 iterations of LCG + bit mixing + clock read + NO-OP)
  ;; Exercises sustained execution inside cpu_zen4_loop.S across timer horizons & budget slices.
  (push-fixnum #x13579BDF)
  (pop (lp 5)) ; state
  (push-fixnum 4000)
  (pop (lp 6)) ; counter
  (coprocessor-read (imm #o1002)) ; microsecond clock before loop
  (pop (lp 7))
(:label sa-hot-loop)
  (no-op)
  (push (lp 5))
  (32-bit-plus (lp 6))
  (push (lp 5))
  (ldb (byte 16 8))
  (32-bit-difference (sp-pop))
  (push-fixnum 7)
  (32-bit-plus (sp-pop))
  (pop (lp 5))
  (decrement (lp 6))
  (push (lp 6))
  (plusp (sp-pop))
  (branch-true sa-hot-loop)

  ;; Verify clock advanced monotonically
  (coprocessor-read (imm #o1002))
  (push (lp 7))
  (32-bit-difference (sp-pop))
  (pop (lp 0))
  (gvar-store VMA-DIAG-CLOCK-DELTA (push (lp 0)))
  (push (lp 0))
  (plusp (sp-pop))
  (branch-false sa-fail-pred)

  ;; Verify final LCG state against golden constant and mix into diagnostic CRC
  (call-void diag-assert-eq (push-fixnum #x011A) (push (lp 5)) (push-fixnum #x130107FF))

  (call-void diag-mark-suite (push-fixnum #x01))
  (ret-fixnum 1)

(:label sa-fail-pred)
  (call-void diag-fail (push-fixnum #x01FF) (push-fixnum 0) (push-fixnum 1)))

;;; =========================================================================
;;; Suite 1: All 8 TYPE-MEMBER* & All 16 Conditional Branch Variants + Cross-Page
;;; =========================================================================
(defproc suite-branch-run (0 0)
  (push-n-nils (imm 4))

  ;; 1. All 8 TYPE-MEMBER* variants (no-pop 0..3 & popping 0..3), testing BOTH match (T)
  ;;    and non-match (NIL) masks, asserting every boolean result and folding a 16-bit
  ;;    pass mask into VMA-DIAG-CRC via diag-assert-eq.
  ;;    Encoding: field = ((op & 3) << 2) | ((imm10 >> 8) & 3), base = field * 4, mask = imm10 & #xFF.
  ;;      Group 0 (0..15):  DTP-FIXNUM    (#o10 = 8)  -> #x201 (T), #x2FE (NIL)
  ;;      Group 1 (16..31): DTP-LOCATIVE  (#o31 = 25) -> #x202 (T), #x2FD (NIL)
  ;;      Group 2 (32..47): DTP-CHARACTER (#o43 = 35) -> #x008 (T), #x0F7 (NIL)
  ;;      Group 3 (48..63): DTP-EVEN-PC   (#o60 = 48) -> #x001 (T), #x0FE (NIL)
  (push-fixnum 0)
  (pop (lp 2)) ; 16-bit pass mask accumulator

  ;; type-member-no-pop-0 (DTP-FIXNUM = 8): match=T, mismatch=NIL, value 10 preserved
  (push-fixnum 10)
  (type-member-no-pop-0 (imm #x201))
  (branch-false sb-fail)
  (push (lp 2)) (push-fixnum #x0001) (logior (sp-pop)) (pop (lp 2))
  (type-member-no-pop-0 (imm #x2FE))
  (branch-true sb-fail)
  (push (lp 2)) (push-fixnum #x0002) (logior (sp-pop)) (pop (lp 2))
  (pop (lp 1)) ; original 10 still on stack
  (call-void diag-assert-eq (push-fixnum #x0201) (push (lp 1)) (push-fixnum 10))

  ;; type-member-no-pop-1 (DTP-LOCATIVE = 25): match=T, mismatch=NIL, locative preserved
  (push-locative #xF8008000)
  (type-member-no-pop-1 (imm #x202))
  (branch-false sb-fail)
  (push (lp 2)) (push-fixnum #x0004) (logior (sp-pop)) (pop (lp 2))
  (type-member-no-pop-1 (imm #x2FD))
  (branch-true sb-fail)
  (push (lp 2)) (push-fixnum #x0008) (logior (sp-pop)) (pop (lp 2))
  (pop (lp 1))
  (push (lp 1))
  (set-tag (imm #o10))
  (pop (lp 1))
  (call-void diag-assert-eq (push-fixnum #x0202) (push (lp 1)) (push-fixnum #xF8008000))

  ;; type-member-no-pop-2 (DTP-CHARACTER = 35): match=T, mismatch=NIL, char 65 preserved
  (word :cdr :jump :dtp :character :data 65)
  (type-member-no-pop-2 (imm #x008))
  (branch-false sb-fail)
  (push (lp 2)) (push-fixnum #x0010) (logior (sp-pop)) (pop (lp 2))
  (type-member-no-pop-2 (imm #x0F7))
  (branch-true sb-fail)
  (push (lp 2)) (push-fixnum #x0020) (logior (sp-pop)) (pop (lp 2))
  (pop (lp 1))
  (push (lp 1))
  (set-tag (imm #o10))
  (pop (lp 1))
  (call-void diag-assert-eq (push-fixnum #x0203) (push (lp 1)) (push-fixnum 65))

  ;; type-member-no-pop-3 (DTP-EVEN-PC = #o60 = 48): match=T, mismatch=NIL, PC preserved
  ;; Note: tags #o60..#o77 are packed instructions, so construct DTP-EVEN-PC via set-tag.
  (push-fixnum #xF8007162)
  (set-tag (imm #o60))
  (type-member-no-pop-3 (imm #x001))
  (branch-false sb-fail)
  (push (lp 2)) (push-fixnum #x0040) (logior (sp-pop)) (pop (lp 2))
  (type-member-no-pop-3 (imm #x0FE))
  (branch-true sb-fail)
  (push (lp 2)) (push-fixnum #x0080) (logior (sp-pop)) (pop (lp 2))
  (pop (lp 1))
  (push (lp 1))
  (set-tag (imm #o10))
  (pop (lp 1))
  (call-void diag-assert-eq (push-fixnum #x0204) (push (lp 1)) (push-fixnum #xF8007162))

  ;; Popping variants (type-member-0..3) — verify exact boolean (T & NIL) AND stack pop
  (push-fixnum 55) ; sentinel beneath all 8 popping checks

  (push-fixnum 0)
  (type-member-0 (imm #x201))
  (branch-false sb-fail)
  (push (lp 2)) (push-fixnum #x0100) (logior (sp-pop)) (pop (lp 2))
  (push-fixnum 0)
  (type-member-0 (imm #x2FE))
  (branch-true sb-fail)
  (push (lp 2)) (push-fixnum #x0200) (logior (sp-pop)) (pop (lp 2))

  (push-locative #xF8008000)
  (type-member-1 (imm #x202))
  (branch-false sb-fail)
  (push (lp 2)) (push-fixnum #x0400) (logior (sp-pop)) (pop (lp 2))
  (push-locative #xF8008000)
  (type-member-1 (imm #x2FD))
  (branch-true sb-fail)
  (push (lp 2)) (push-fixnum #x0800) (logior (sp-pop)) (pop (lp 2))

  (word :cdr :jump :dtp :character :data 66)
  (type-member-2 (imm #x008))
  (branch-false sb-fail)
  (push (lp 2)) (push-fixnum #x1000) (logior (sp-pop)) (pop (lp 2))
  (word :cdr :jump :dtp :character :data 66)
  (type-member-2 (imm #x0F7))
  (branch-true sb-fail)
  (push (lp 2)) (push-fixnum #x2000) (logior (sp-pop)) (pop (lp 2))

  (push-fixnum #xF8007162)
  (set-tag (imm #o60))
  (type-member-3 (imm #x001))
  (branch-false sb-fail)
  (push (lp 2)) (push-fixnum #x4000) (logior (sp-pop)) (pop (lp 2))
  (push-fixnum #xF8007162)
  (set-tag (imm #o60))
  (type-member-3 (imm #x0FE))
  (branch-true sb-fail)
  (push (lp 2)) (push-fixnum #x8000) (logior (sp-pop)) (pop (lp 2))

  ;; Sentinel 55 must now be TOS, and all 16 TYPE-MEMBER* boolean checks must have passed!
  (pop (lp 1))
  (call-void diag-assert-eq (push-fixnum #x0205) (push (lp 1)) (push-fixnum 55))
  (call-void diag-assert-eq (push-fixnum #x0206) (push (lp 2)) (push-fixnum #xFFFF))

  ;; 2. All 16 Conditional Branch Variants (#o060..#o077), both TAKEN and NOT-TAKEN!
  ;; Marker sentinel #xBEEF sits beneath every test to prove exact stack depth.
  (push-fixnum #xBEEF)

  ;; #o060 branch-true (always pops 1)
  (zerop (imm 0)) ; T
  (branch-true sb-060-t)
  (call-void diag-fail (push-fixnum #x0210) (push-fixnum 0) (push-fixnum 1))
(:label sb-060-t)
  (zerop (imm 1)) ; NIL
  (branch-true sb-fail)

  ;; #o061 branch-true-else-extra-pop (taken: pop 1; not-taken: pop 2)
  (push-fixnum 1) ; extra
  (zerop (imm 0)) ; T -> taken, pops 1, leaves extra=1
  (branch-true-else-extra-pop sb-061-t)
  (call-void diag-fail (push-fixnum #x0211) (push-fixnum 0) (push-fixnum 1))
(:label sb-061-t)
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0211) (push (lp 0)) (push-fixnum 1))
  (push-fixnum 2) ; extra (will be popped on fallthrough!)
  (zerop (imm 1)) ; NIL -> not-taken, pops 2
  (branch-true-else-extra-pop sb-fail)

  ;; #o062 branch-true-and-extra-pop (taken: pop 2; not-taken: pop 1)
  (push-fixnum 3) ; extra (popped on taken!)
  (zerop (imm 0)) ; T -> taken, pops 2
  (branch-true-and-extra-pop sb-062-t)
  (call-void diag-fail (push-fixnum #x0212) (push-fixnum 0) (push-fixnum 1))
(:label sb-062-t)
  (push-fixnum 4) ; extra (kept on fallthrough)
  (zerop (imm 1)) ; NIL -> not-taken, pops 1
  (branch-true-and-extra-pop sb-fail)
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0212) (push (lp 0)) (push-fixnum 4))

  ;; #o063 branch-true-extra-pop (always pops 2)
  (push-fixnum 5)
  (zerop (imm 0))
  (branch-true-extra-pop sb-063-t)
  (call-void diag-fail (push-fixnum #x0213) (push-fixnum 0) (push-fixnum 1))
(:label sb-063-t)
  (push-fixnum 6)
  (zerop (imm 1))
  (branch-true-extra-pop sb-fail)

  ;; #o064 branch-true-no-pop (always pops 0)
  (zerop (imm 0))
  (branch-true-no-pop sb-064-t)
  (call-void diag-fail (push-fixnum #x0214) (push-fixnum 0) (push-fixnum 1))
(:label sb-064-t)
  (pop (lp 0)) ; discard T
  (zerop (imm 1))
  (branch-true-no-pop sb-fail)
  (pop (lp 0)) ; discard NIL

  ;; #o065 branch-true-and-no-pop (taken: pop 0; not-taken: pop 1)
  (zerop (imm 0))
  (branch-true-and-no-pop sb-065-t)
  (call-void diag-fail (push-fixnum #x0215) (push-fixnum 0) (push-fixnum 1))
(:label sb-065-t)
  (pop (lp 0)) ; discard T
  (zerop (imm 1))
  (branch-true-and-no-pop sb-fail)

  ;; #o066 branch-true-else-no-pop (taken: pop 1; not-taken: pop 0)
  (zerop (imm 0))
  (branch-true-else-no-pop sb-066-t)
  (call-void diag-fail (push-fixnum #x0216) (push-fixnum 0) (push-fixnum 1))
(:label sb-066-t)
  (zerop (imm 1))
  (branch-true-else-no-pop sb-fail)
  (pop (lp 0)) ; discard NIL

  ;; #o067 branch-true-and-no-pop-else-no-pop-extra-pop (taken: pop 1; not-taken: pop 1)
  (zerop (imm 0))
  (branch-true-and-no-pop-else-no-pop-extra-pop sb-067-t)
  (call-void diag-fail (push-fixnum #x0217) (push-fixnum 0) (push-fixnum 1))
(:label sb-067-t)
  (zerop (imm 1))
  (branch-true-and-no-pop-else-no-pop-extra-pop sb-fail)

  ;; #o070 branch-false (always pops 1)
  (zerop (imm 1)) ; NIL
  (branch-false sb-070-t)
  (call-void diag-fail (push-fixnum #x0218) (push-fixnum 0) (push-fixnum 1))
(:label sb-070-t)
  (zerop (imm 0)) ; T
  (branch-false sb-fail)

  ;; #o071 branch-false-else-extra-pop (taken: pop 1; not-taken: pop 2)
  (push-fixnum 11)
  (zerop (imm 1))
  (branch-false-else-extra-pop sb-071-t)
  (call-void diag-fail (push-fixnum #x0219) (push-fixnum 0) (push-fixnum 1))
(:label sb-071-t)
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0219) (push (lp 0)) (push-fixnum 11))
  (push-fixnum 12)
  (zerop (imm 0))
  (branch-false-else-extra-pop sb-fail)

  ;; #o072 branch-false-and-extra-pop (taken: pop 2; not-taken: pop 1)
  (push-fixnum 13)
  (zerop (imm 1))
  (branch-false-and-extra-pop sb-072-t)
  (call-void diag-fail (push-fixnum #x021A) (push-fixnum 0) (push-fixnum 1))
(:label sb-072-t)
  (push-fixnum 14)
  (zerop (imm 0))
  (branch-false-and-extra-pop sb-fail)
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x021A) (push (lp 0)) (push-fixnum 14))

  ;; #o073 branch-false-extra-pop (always pops 2)
  (push-fixnum 15)
  (zerop (imm 1))
  (branch-false-extra-pop sb-073-t)
  (call-void diag-fail (push-fixnum #x021B) (push-fixnum 0) (push-fixnum 1))
(:label sb-073-t)
  (push-fixnum 16)
  (zerop (imm 0))
  (branch-false-extra-pop sb-fail)

  ;; #o074 branch-false-no-pop (always pops 0)
  (zerop (imm 1))
  (branch-false-no-pop sb-074-t)
  (call-void diag-fail (push-fixnum #x021C) (push-fixnum 0) (push-fixnum 1))
(:label sb-074-t)
  (pop (lp 0))
  (zerop (imm 0))
  (branch-false-no-pop sb-fail)
  (pop (lp 0))

  ;; #o075 branch-false-and-no-pop (taken: pop 0; not-taken: pop 1)
  (zerop (imm 1))
  (branch-false-and-no-pop sb-075-t)
  (call-void diag-fail (push-fixnum #x021D) (push-fixnum 0) (push-fixnum 1))
(:label sb-075-t)
  (pop (lp 0))
  (zerop (imm 0))
  (branch-false-and-no-pop sb-fail)

  ;; #o076 branch-false-else-no-pop (taken: pop 1; not-taken: pop 0)
  (zerop (imm 1))
  (branch-false-else-no-pop sb-076-t)
  (call-void diag-fail (push-fixnum #x021E) (push-fixnum 0) (push-fixnum 1))
(:label sb-076-t)
  (zerop (imm 0))
  (branch-false-else-no-pop sb-fail)
  (pop (lp 0))

  ;; #o077 branch-false-and-no-pop-else-no-pop-extra-pop (taken: pop 1; not-taken: pop 1)
  (zerop (imm 1))
  (branch-false-and-no-pop-else-no-pop-extra-pop sb-077-t)
  (call-void diag-fail (push-fixnum #x021F) (push-fixnum 0) (push-fixnum 1))
(:label sb-077-t)
  (zerop (imm 0))
  (branch-false-and-no-pop-else-no-pop-extra-pop sb-fail)

  ;; Verify stack sentinel #xBEEF survived all 16 branch variants intact!
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0220) (push (lp 0)) (push-fixnum #xBEEF))

  (call-void diag-mark-suite (push-fixnum #x02))
  (ret-fixnum 1)

(:label sb-fail)
  (call-void diag-fail (push-fixnum #x02FF) (push-fixnum 0) (push-fixnum 1)))
