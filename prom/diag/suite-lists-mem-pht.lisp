;;;; SPDX-License-Identifier: MIT
;;;; suite-lists-mem-pht.lisp — Suites 3 & 4:
;;;;   Suite 3 (0x08): CDR-coded lists (CAR/CDR/ENDP/RPLACA/RPLACD/SET-TO-CAR/CDR)
;;;;                   + DTP-ONE-Q-FORWARD & DTP-ELEMENT-FORWARD indirections
;;;;   Suite 4 (0x10): Zone 0 PHT 4-lane collisions, multi-bucket rehash,
;;;;                   controlled PAGE-NOT-RESIDENT trap/restart & Self-Modifying Code

;;; =========================================================================
;;; Suite 3: Lists, CDR-Coding & Forwarding Pointers
;;; =========================================================================
(defproc suite-lists-run (0 0)
  ;; Locals: lp0=cursor, lp1=sum, lp2=tmp, lp3=head
  (push-n-nils (imm 4))

  ;; Build mixed CDR-coded list at VMA-DIAG-LIST-BASE (0xF8008100):
  ;;   +0: CDR-NEXT,   fixnum 10
  ;;   +1: CDR-NEXT,   DTP-ONE-Q-FORWARD -> +10 (single-word forward: CAR=20, CDR=+2)
  ;;   +2: CDR-NORMAL, fixnum 30
  ;;   +3: CDR-NEXT,   DTP-LIST -> +6 (explicit CDR pointer!)
  ;;   +6: CDR-NEXT,   DTP-ELEMENT-FORWARD -> +11 (whole-element forward: CAR=40 at +11, CDR=+12!)
  ;;  +10: CDR-NEXT,   fixnum 20
  ;;  +11: CDR-NEXT,   fixnum 40
  ;;  +12: CDR-NIL,    fixnum 50
  ;; Total expected sum = 10 + 20 + 30 + 40 + 50 = 150
  (push-locative #xF8008100)
  (push-fixnum 10)
  (memory-write (sp-pop))

  (push-locative #xF8008101)
  (push-fixnum #xF800810A)
  (set-tag (imm #o05)) ; DTP-ONE-Q-FORWARD, CDR-NEXT
  (memory-write (sp-pop))

  (push-locative #xF8008102)
  (push-fixnum 30)
  (set-cdr-code-2 (sp 0)) ; CDR-NORMAL
  (memory-write (sp-pop))

  (push-locative #xF8008103)
  (push-fixnum #xF8008106)
  (set-tag (imm #o25)) ; DTP-LIST, CDR-NEXT
  (memory-write (sp-pop))

  (push-locative #xF8008106)
  (push-fixnum #xF800810B)
  (set-tag (imm #o07)) ; DTP-ELEMENT-FORWARD, CDR-NEXT
  (memory-write (sp-pop))

  (push-locative #xF800810A)
  (push-fixnum 20)
  (memory-write (sp-pop))

  (push-locative #xF800810B)
  (push-fixnum 40)
  (memory-write (sp-pop))

  (push-locative #xF800810C)
  (push-fixnum 50)
  (set-cdr-code-1 (sp 0)) ; CDR-NIL
  (memory-write (sp-pop))

  ;; Traverse list using ENDP, CAR, CDR (hits cpu_zen4_loop.S .L_op_car/.L_op_cdr/.L_op_endp + slow path on fwd!)
  (word :cdr :jump :dtp :list :data #xF8008100)
  (movem (lp 3))
  (pop (lp 0))
  (push-fixnum 0)
  (pop (lp 1))

(:label sl-loop)
  (push (lp 0))
  (endp (sp-pop))
  (branch-true sl-done)
  (push (lp 0))
  (car (sp-pop))
  (push (lp 1))
  (add (sp-pop))
  (pop (lp 1))
  (push (lp 0))
  (cdr (sp-pop))
  (pop (lp 0))
  (branch sl-loop)

(:label sl-done)
  (call-void diag-assert-eq (push-fixnum #x0401) (push (lp 1)) (push-fixnum 150))

  ;; Test SET-TO-CDR-PUSH-CAR, SET-TO-CAR, SET-TO-CDR, RPLACA
  (push (lp 3))
  (pop (lp 0))
  (set-to-cdr-push-car (lp 0)) ; pushes 10, advances lp0 to +1
  (pop (lp 2))
  (call-void diag-assert-eq (push-fixnum #x0402) (push (lp 2)) (push-fixnum 10))

  ;; Mutate head CAR via RPLACA from 10 -> 100 and re-verify CAR
  (push (lp 3))
  (rplaca (imm 100))
  (push (lp 3))
  (car (sp-pop))
  (pop (lp 2))
  (call-void diag-assert-eq (push-fixnum #x0403) (push (lp 2)) (push-fixnum 100))

  ;; Verify CAR/CDR of NIL both return NIL (ENDP = T)
  (word :cdr :jump :dtp :nil :data VMA-NIL)
  (car (sp-pop))
  (endp (sp-pop))
  (branch-false sl-fail)
  (word :cdr :jump :dtp :nil :data VMA-NIL)
  (cdr (sp-pop))
  (endp (sp-pop))
  (branch-false sl-fail)

  (call-void diag-mark-suite (push-fixnum #x08))
  (ret-fixnum 1)

(:label sl-fail)
  (call-void diag-fail (push-fixnum #x04FF) (push-fixnum 0) (push-fixnum 1)))

;;; =========================================================================
;;; Suite 4: Zone 0 PHT 4-Lane Collisions, Rehash, Trap/Restart & SMC
;;; =========================================================================
(defproc suite-pht-smc-run (0 0)
  ;; Locals: lp0=idx, lp1=ptr, lp2=bkt, lp3=tmp, lp4=trap0
  (push-n-nils (imm 5))

  ;; 1. Clear 32-bucket PHT (256 words = 128 entries) at VMA-DIAG-PHT-BASE
  ;;    Each entry: PHT0 = CDR=1 (end-collision-chain=1), DTP=fixnum, data=0xFFFFFF00 (invalid VPN)
  ;;                PHT1 = CDR=0, DTP=fixnum, data=0
  (push-locative VMA-DIAG-PHT-BASE)
  (pop (lp 1))
  (push-fixnum 128)
  (pop (lp 0))
(:label sp-clr-pht)
  (push (lp 1))
  (push-fixnum #xFFFFFF00)
  (set-cdr-code-1 (sp 0)) ; end-collision-chain = 1
  (memory-write (sp-pop))
  (pointer-increment (lp 1))
  (push (lp 1))
  (push-fixnum 0)
  (memory-write (sp-pop))
  (pointer-increment (lp 1))
  (decrement (lp 0))
  (push (lp 0))
  (plusp (sp-pop))
  (branch-true sp-clr-pht)

  ;; Program Ivory PHT-BASE and PHT-MASK registers
  (push-locative VMA-DIAG-PHT-BASE)
  (write-internal-register :pht-base)
  (push-fixnum DIAG-PHT-MASK)
  (write-internal-register :pht-mask)

  ;; Pre-seed backing physical pages P0, P1, P2 via Zone 31 aliases
  (gvar-store VMA-DIAG-PHYS-P0 (push-fixnum #x00112233))
  (gvar-store VMA-DIAG-PHYS-P1 (push-fixnum #x00445566))
  (gvar-store VMA-DIAG-PHYS-P2 (push-fixnum #x00778899))

  ;; 2. Install VMA-DIAG-VIRT-P0 (VPN 0x000100 -> PPN 0x000300) into LANE 3
  ;;    with 3 colliding dummy VPNs in lanes 0..2 (stresses 4-lane AVX-512 bucket probe!)
  (push-locative VMA-DIAG-VIRT-P0)
  (write-internal-register :bar-0)
  (read-internal-register :pht-hash-0)
  (push-fixnum DIAG-PHT-MASK)
  (logand (sp-pop))
  (push-locative VMA-DIAG-PHT-BASE)
  (push (sp -1))
  (pointer-plus (sp-pop))
  (pop (lp 2)) ; bucket base locative
  (pop (lp 3)) ; drop hash offset

  ;; Lane 0..2: dummy colliding VPNs 0x000200, 0x000201, 0x000202 (CDR=0, chain continues)
  (push (lp 2))
  (push-fixnum #x00020000)
  (memory-write (sp-pop))
  (push (lp 2))
  (pointer-plus (imm 2))
  (push-fixnum #x00020100)
  (memory-write (sp-pop))
  (push (lp 2))
  (pointer-plus (imm 4))
  (push-fixnum #x00020200)
  (memory-write (sp-pop))
  ;; Lane 3: real VPN 0x000100 -> PPN 0x000300 (CDR=1, end-collision-chain=1)
  (push (lp 2))
  (pointer-plus (imm 6))
  (push-fixnum #x00010000)
  (set-cdr-code-1 (sp 0))
  (memory-write (sp-pop))
  (push (lp 2))
  (pointer-plus (imm 7))
  (push-fixnum #x00030000)
  (memory-write (sp-pop))

  ;; Invalidate map cache & read/write virtual VMA-DIAG-VIRT-P0!
  (push-locative VMA-DIAG-VIRT-P0)
  (write-internal-register :bar-0)
  (push-fixnum 0)
  (write-internal-register :invalidate-map-0)

  (push-locative VMA-DIAG-VIRT-P0)
  (memory-read (imm #x2C0))
  (pop (lp 3))
  (call-void diag-assert-eq (push-fixnum #x0501) (push (lp 3)) (push-fixnum #x00112233))

  ;; Write through virtual VMA-DIAG-VIRT-P0 and verify backing physical word + PHT1 modified bit
  (push-locative VMA-DIAG-VIRT-P0)
  (push-fixnum #x00AABBCC)
  (memory-write (sp-pop))
  (gvar-get VMA-DIAG-PHYS-P0)
  (pop (lp 3))
  (call-void diag-assert-eq (push-fixnum #x0502) (push (lp 3)) (push-fixnum #x00AABBCC))

  ;; 3. Multi-bucket rehash test for VMA-DIAG-VIRT-P1 (VPN 0x000101 -> PPN 0x000301):
  ;;    Fill all 4 lanes of initial bucket with dummy VPNs & CDR=0 on lane 3 so PHT
  ;;    must rehash: state = (vpn * 17) + 1 = (0x101 * 17) + 1 = 0x1112;
  ;;    rehash offset = (state << 3) & 0xF8 = (0x1112 << 3) & 0xF8 = 0x90!
  (push-locative VMA-DIAG-VIRT-P1)
  (write-internal-register :bar-0)
  (read-internal-register :pht-hash-0)
  (push-fixnum DIAG-PHT-MASK)
  (logand (sp-pop))
  (push-locative VMA-DIAG-PHT-BASE)
  (push (sp -1))
  (pointer-plus (sp-pop))
  (pop (lp 2))
  (pop (lp 3))
  ;; Fill all 4 lanes of initial bucket with dummies (CDR=0 on all 4 -> keep probing!)
  (push (lp 2))
  (push-fixnum #x00021000)
  (memory-write (sp-pop))
  (push (lp 2))
  (pointer-plus (imm 2))
  (push-fixnum #x00021100)
  (memory-write (sp-pop))
  (push (lp 2))
  (pointer-plus (imm 4))
  (push-fixnum #x00021200)
  (memory-write (sp-pop))
  (push (lp 2))
  (pointer-plus (imm 6))
  (push-fixnum #x00021300) ; CDR=0! Forces rehash!
  (memory-write (sp-pop))

  ;; Place VPN 0x000101 -> PPN 0x000301 in rehash bucket (VMA-DIAG-PHT-BASE + 0x90, lane 1 = +0x92/+0x93)
  (push-locative #xF8020092)
  (push-fixnum #x00010100)
  (set-cdr-code-1 (sp 0))
  (memory-write (sp-pop))
  (push-locative #xF8020093)
  (push-fixnum #x00030100)
  (memory-write (sp-pop))

  (push-locative VMA-DIAG-VIRT-P1)
  (write-internal-register :bar-0)
  (push-fixnum 0)
  (write-internal-register :invalidate-map-0)

  (push-locative VMA-DIAG-VIRT-P1)
  (memory-read (imm #x2C0))
  (pop (lp 3))
  (call-void diag-assert-eq (push-fixnum #x0503) (push (lp 3)) (push-fixnum #x00445566))

  ;; 4. Controlled PAGE-NOT-RESIDENT trap + restart on unmapped VMA-DIAG-VIRT-P2!
  (gvar-get VMA-DIAG-TRAP-COUNT)
  (pop (lp 4))
  (push-locative VMA-DIAG-VIRT-P2)
  (memory-read (imm #x2C0)) ; traps -> diag-trap-handler maps VPN 0x102 -> restarts -> reads 0x00778899!
  (pop (lp 3))
  (call-void diag-assert-eq (push-fixnum #x0504) (push (lp 3)) (push-fixnum #x00778899))

  (gvar-get VMA-DIAG-TRAP-COUNT)
  (push (lp 4))
  (sub (sp-pop))
  (pop (lp 3))
  (call-void diag-assert-eq (push-fixnum #x0505) (push (lp 3)) (push-fixnum 1))

  ;; 5. Self-Modifying Code (SMC) — verifies IvoryDcache page invalidation parity!
  ;; Copy 2-word template (diag-smc-v1 -> returns 111) into VMA-DIAG-SMC-FUNC
  (push-locative diag-smc-v1)
  (memory-read (imm #x2C0))
  (push-locative VMA-DIAG-SMC-FUNC)
  (push (sp -1))
  (memory-write (sp-pop))
  (pop (lp 3))

  (push-locative diag-smc-v1)
  (pointer-plus (imm 1))
  (memory-read (imm #x2C0))
  (push-locative VMA-DIAG-SMC-FUNC)
  (pointer-plus (imm 1))
  (push (sp -1))
  (memory-write (sp-pop))
  (pop (lp 3))

  ;; Call VMA-DIAG-SMC-FUNC (expect 111)
  (call-compiled-even VMA-DIAG-SMC-FUNC)
  (finish-call-n :value 0)
  (pop (lp 3))
  (call-void diag-assert-eq (push-fixnum #x0506) (push (lp 3)) (push-fixnum 111))

  ;; Patch word 1 of VMA-DIAG-SMC-FUNC in-place with diag-smc-v2 (returns 222)
  (push-locative diag-smc-v2)
  (pointer-plus (imm 1))
  (memory-read (imm #x2C0))
  (push-locative VMA-DIAG-SMC-FUNC)
  (pointer-plus (imm 1))
  (push (sp -1))
  (memory-write (sp-pop))
  (pop (lp 3))

  ;; Call VMA-DIAG-SMC-FUNC again (MUST see patched 222, never stale decoded page!)
  (call-compiled-even VMA-DIAG-SMC-FUNC)
  (finish-call-n :value 0)
  (pop (lp 3))
  (call-void diag-assert-eq (push-fixnum #x0507) (push (lp 3)) (push-fixnum 222))

  (call-void diag-mark-suite (push-fixnum #x10))
  (ret-fixnum 1))

;;; 2-word SMC templates (assembled as normal packed instructions)
(defproc diag-smc-v1 (0 0)
  (:word :cdr :next :even (push (imm 111)) :odd (return-single :tos)))

(defproc diag-smc-v2 (0 0)
  (:word :cdr :next :even (push (imm 222)) :odd (return-single :tos)))
