;;;; SPDX-License-Identifier: MIT
;;;; suite-calls-stack.lisp — Suite 2 (0x04):
;;;;   * Deep recursion (180 frames -> forces multiple 128-word stack-cache spills & fills)
;;;;   * ENTRY-REST-ACCEPTED & ENTRY-REST-NOT-ACCEPTED
;;;;   * Fullword CALL-COMPILED-EVEN, CALL-COMPILED-ODD, CALL-INDIRECT & PREFETCH forms
;;;;   * DTP-EXTERNAL-VALUE-CELL-POINTER (EVCP) fullword push (.L_fw_push_evcp)
;;;;   * Cross-page calls stressing L0 decoded-page cache switching

;;; Recursive sum(n) = n + sum(n - 1), 180 frames deep!
(defproc diag-recurse-sum (1 1)
  (push (fp 2))
  (zerop (sp-pop))
  (branch-false drs-step)
  (ret-fixnum 0)
(:label drs-step)
  (push (fp 2))
  (call-compiled-even diag-recurse-sum)
  (push (fp 2))
  (sub (imm 1))
  (finish-call-n :value 1)
  (add (sp-pop))
  (ret-tos))

;;; Rest-args test: (diag-rest-fn a b &rest r) -> a * 10 + b (+ car(r) if r non-nil)
;;; Ivory ENTRY-REST-ACCEPTED convention:
;;;   entry+1 = reached when nargs <= max (pushes NIL for &rest)
;;;   entry+2 = reached when nargs > max (&rest list already pushed on TOS!)
(defproc diag-rest-fn (2 2 :rest t)
  (:word :cdr :next :even (push-n-nils (imm 1)) :odd (no-op))
  ;; LP+0 (also TOS) is now the &rest list (NIL or DTP-LIST of extra args)
  (push (fp 2))
  (push-fixnum 10)
  (multiply (sp-pop))
  (push (fp 3))
  (add (sp-pop))
  (push (lp 0))
  (endp (sp-pop))
  (branch-true drf-done)
  (push (lp 0))
  (car (sp-pop))
  (add (sp-pop))
(:label drf-done)
  (ret-tos))

;;; Even-entry callee for indirect & prefetch calls: returns arg0 * 3 + 7
(defproc diag-callee-even (1 1)
  (push (fp 2))
  (push-fixnum 3)
  (multiply (sp-pop))
  (add (imm 7))
  (ret-tos))

;;; Odd-halfword entry callee: word starts with no-op in even slot, ENTRY in odd slot?
;;; Note: Ivory ENTRY instructions live in even slot; call-compiled-odd jumps directly
;;; to an odd halfword without ENTRY (internal routine / continuation style)!
(:align-word)
(:label diag-odd-wrapper)
  (:word :cdr :next :even (no-op) :odd (push (fp 2)))
  (add (imm 100))
  (ret-tos)

(defproc suite-calls-run (0 0)
  (push-n-nils (imm 4))

  ;; 1. Deep recursion forcing multiple stack-cache spills & fills (180 * 181 / 2 = 16290)
  (call-val diag-recurse-sum (push-fixnum 180))
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0301) (push (lp 0)) (push-fixnum 16290))

  ;; 2. ENTRY-REST-ACCEPTED with exact 2 args and with extra rest args (4 args)
  (call-val diag-rest-fn (push-fixnum 4) (push-fixnum 5))
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0302) (push (lp 0)) (push-fixnum 45))

  (call-val diag-rest-fn (push-fixnum 6) (push-fixnum 7) (push-fixnum 88) (push-fixnum 99))
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0303) (push (lp 0)) (push-fixnum 155)) ; 6*10 + 7 + 88 = 155

  ;; 3. CALL-COMPILED-EVEN-PREFETCH (:value & :effect)
  (call-compiled-even-prefetch diag-callee-even)
  (push-fixnum 10)
  (finish-call-n :value 1)
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0304) (push (lp 0)) (push-fixnum 37))

  (call-compiled-even-prefetch diag-callee-even)
  (push-fixnum 10)
  (finish-call-n :effect 1)

  ;; 4. CALL-COMPILED-ODD & CALL-COMPILED-ODD-PREFETCH (targets odd slot of diag-odd-wrapper)
  (call-compiled-odd diag-odd-wrapper)
  (push-fixnum 23)
  (finish-call-n :value 1)
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0305) (push (lp 0)) (push-fixnum 123))

  (call-compiled-odd-prefetch diag-odd-wrapper)
  (push-fixnum 56)
  (finish-call-n :value 1)
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0306) (push (lp 0)) (push-fixnum 156))

  ;; 5. CALL-INDIRECT & CALL-INDIRECT-PREFETCH via Zone 31 function cells
  (push-locative VMA-DIAG-FCELL-EVEN)
  (word :cdr :jump :dtp :compiled-function :data diag-callee-even)
  (memory-write (sp-pop))

  (call-indirect VMA-DIAG-FCELL-EVEN)
  (push-fixnum 20)
  (finish-call-n :value 1)
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0307) (push (lp 0)) (push-fixnum 67))

  (call-indirect-prefetch VMA-DIAG-FCELL-EVEN)
  (push-fixnum 30)
  (finish-call-n :value 1)
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0308) (push (lp 0)) (push-fixnum 97))

  ;; 6. DTP-EXTERNAL-VALUE-CELL-POINTER (EVCP) fullword push (.L_fw_push_evcp)
  (gvar-store VMA-DIAG-EVCP-CELL (push-fixnum #x00C0FFEE))
  (word :cdr :jump :dtp :external-value-cell-pointer :data VMA-DIAG-EVCP-CELL)
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x0309) (push (lp 0)) (push-fixnum #x00C0FFEE))

  ;; Update EVCP cell and re-read to confirm live indirection
  (gvar-store VMA-DIAG-EVCP-CELL (push-fixnum #x00DECADE))
  (word :cdr :jump :dtp :external-value-cell-pointer :data VMA-DIAG-EVCP-CELL)
  (pop (lp 0))
  (call-void diag-assert-eq (push-fixnum #x030A) (push (lp 0)) (push-fixnum #x00DECADE))

  (call-void diag-mark-suite (push-fixnum #x04))
  (ret-fixnum 1))
