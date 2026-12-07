;;;; SPDX-License-Identifier: MIT
;;;; diag-defs.lisp — Mailbox Layout, Merlin-II Core PMAs, Trap Handler & Entrypoint

;;; =========================================================================
;;; Merlin-II Plain-Configuration Motherboard PMAs
;;; =========================================================================
(defconst PMA-LED-REG           #x0A000000)
(defconst PMA-CACHE-CTRL        #x0A000004)
(defconst PMA-VRAM-BASE         #x48000000)

;;; Canonical NIL / T VMAs (Zone 31 wired)
(defconst VMA-NIL               #xF8041200)
(defconst VMA-T                 #xF8041208)

;;; =========================================================================
;;; Diagnostic Result Mailbox (Zone 31 RAM: 0xF8008000..0xF800803F)
;;; =========================================================================
(defconst DIAG-MAGIC-PASS       #x19444947) ; 29-bit pos fixnum ('DIG')
(defconst DIAG-MAGIC-FAIL       #x19464149) ; 29-bit pos fixnum ('FAI')
(defconst DIAG-EXPECTED-MASK    #x3F)       ; Suites 0..5 all passed

(defconst VMA-DIAG-MAGIC        #xF8008000)
(defconst VMA-DIAG-SUITE-MASK   #xF8008001)
(defconst VMA-DIAG-PASS-COUNT   #xF8008002)
(defconst VMA-DIAG-CRC          #xF8008003)
(defconst VMA-DIAG-FAIL-ID      #xF8008004)
(defconst VMA-DIAG-FAIL-GOT     #xF8008005)
(defconst VMA-DIAG-FAIL-EXP     #xF8008006)
(defconst VMA-DIAG-TRAP-COUNT   #xF8008007)
(defconst VMA-DIAG-LAST-TRAP    #xF8008008)
(defconst VMA-DIAG-LAST-FVMA    #xF8008009)
(defconst VMA-DIAG-CLOCK-DELTA  #xF800800A)

;;; Trap vector slot in Zone 31 RAM (pointed to by :fep-mode-trap-vector-address)
(defconst VMA-DIAG-TRAP-VEC     #xF8008020)

;;; Scratch RAM for EVCP, indirect call cells, lists, SMC, and PHT
(defconst VMA-DIAG-EVCP-CELL    #xF8008040)
(defconst VMA-DIAG-FCELL-EVEN   #xF8008041)
(defconst VMA-DIAG-FCELL-ODD    #xF8008042)
(defconst VMA-DIAG-LIST-BASE    #xF8008100) ; 0xF8008100..0xF80081FF
(defconst VMA-DIAG-SMC-FUNC     #xF8009000) ; Self-modifying code page (aligned)

;;; PHT & Zone 0 Virtual Memory Test Regions
;;; 32 buckets x 8 words/bucket = 256 words at PMA 0x00020000 (VMA 0xF8020000)
(defconst VMA-DIAG-PHT-BASE     #xF8020000)
(defconst DIAG-PHT-MASK         #x000000F8) ; 32 buckets (bits <7:3>)
(defconst VMA-DIAG-VIRT-P0      #x00010000) ; VPN 0x000100 -> PPN 0x000300 (lane 3 hit)
(defconst VMA-DIAG-VIRT-P1      #x00010100) ; VPN 0x000101 -> PPN 0x000301 (rehash hit)
(defconst VMA-DIAG-VIRT-P2      #x00010200) ; VPN 0x000102 -> PPN 0x000302 (trap-mapped)
(defconst VMA-DIAG-PHYS-P0      #xF8030000) ; Backing Zone 31 alias for PPN 0x000300
(defconst VMA-DIAG-PHYS-P1      #xF8030100) ; Backing Zone 31 alias for PPN 0x000301
(defconst VMA-DIAG-PHYS-P2      #xF8030200) ; Backing Zone 31 alias for PPN 0x000302

;;; Trap vector numbers
(defconst TRAP-PAGE-NOT-RES     #o5120)     ; 0x0A50 = IVORY_TRAP_PAGE_NOT_RESIDENT

;;; =========================================================================
;;; Entry Point (0xF8007162)
;;; =========================================================================
(:label diag-entry)
  (merlin-led #x01)
  (pma-write PMA-CACHE-CTRL #x02)

  ;; Clear Diagnostic Mailbox (0xF8008000..0xF800800A)
  (gvar-store VMA-DIAG-MAGIC       (push-fixnum 0))
  (gvar-store VMA-DIAG-SUITE-MASK  (push-fixnum 0))
  (gvar-store VMA-DIAG-PASS-COUNT  (push-fixnum 0))
  (gvar-store VMA-DIAG-CRC         (push-fixnum #x12345678))
  (gvar-store VMA-DIAG-FAIL-ID     (push-fixnum 0))
  (gvar-store VMA-DIAG-FAIL-GOT    (push-fixnum 0))
  (gvar-store VMA-DIAG-FAIL-EXP    (push-fixnum 0))
  (gvar-store VMA-DIAG-TRAP-COUNT  (push-fixnum 0))
  (gvar-store VMA-DIAG-LAST-TRAP   (push-fixnum 0))
  (gvar-store VMA-DIAG-LAST-FVMA   (push-fixnum 0))
  (gvar-store VMA-DIAG-CLOCK-DELTA (push-fixnum 0))

  ;; Install FEP-mode trap handler vector at VMA-DIAG-TRAP-VEC
  ;; CDR=3 (TM_FEP), DTP-EVEN-PC -> diag-trap-handler
  (push-locative VMA-DIAG-TRAP-VEC)
  (word :cdr :jump :dtp :even-pc :data diag-trap-handler)
  (memory-write (sp-pop))
  (push-locative VMA-DIAG-TRAP-VEC)
  (write-internal-register :fep-mode-trap-vector-address)

  ;; Run all 6 plain-configuration core diagnostic suites
  (merlin-led #x10)
  (call-void suite-arith-run)
  (merlin-led #x20)
  (call-void suite-branch-run)
  (merlin-led #x30)
  (call-void suite-calls-run)
  (merlin-led #x40)
  (call-void suite-lists-run)
  (merlin-led #x50)
  (call-void suite-pht-smc-run)
  (merlin-led #x60)
  (call-void suite-fpa-hw-run)

  ;; All suites passed! Stamp magic & LED 0xAA, clear trap vector, then halt cleanly.
  (gvar-store VMA-DIAG-MAGIC (push-fixnum DIAG-MAGIC-PASS))
  (merlin-led #xAA)
  (gvar-store VMA-DIAG-TRAP-VEC (push-fixnum 0))
(:label diag-halt-ok)
  (halt)
  (branch diag-halt-ok)

;;; =========================================================================
;;; Common Helper Procedures
;;; =========================================================================

;;; (diag-fail fail-id got expected) — record failure in mailbox and halt
(defproc diag-fail (3 3)
  (gvar-store VMA-DIAG-FAIL-ID  (push (fp 2)))
  (gvar-store VMA-DIAG-FAIL-GOT (push (fp 3)))
  (gvar-store VMA-DIAG-FAIL-EXP (push (fp 4)))
  (gvar-store VMA-DIAG-MAGIC    (push-fixnum DIAG-MAGIC-FAIL))
  (merlin-led #xEE)
  (gvar-store VMA-DIAG-TRAP-VEC (push-fixnum 0))
(:label diag-fail-spin)
  (halt)
  (branch diag-fail-spin))

;;; (diag-assert-eq check-id got expected) — fail if got /= expected, else mix CRC
(defproc diag-assert-eq (3 3)
  (push (fp 3))
  (push (fp 4))
  (equal-number (sp-pop))
  (branch-true dae-ok)
  (call-void diag-fail (push (fp 2)) (push (fp 3)) (push (fp 4)))
(:label dae-ok)
  ;; Update running CRC: crc = 32-bit-plus((rot crc 5) ^ got, check-id)
  (gvar-get VMA-DIAG-CRC)
  (push-fixnum 5)
  (rot (sp-pop))
  (push (fp 3))
  (logxor (sp-pop))
  (push (fp 2))
  (32-bit-plus (sp-pop))
  (push-locative VMA-DIAG-CRC)
  (push (sp -1)) ; value below locative
  (memory-write (sp-pop))
  (pop (sp 0))  ; drop value
  ;; Increment pass counter
  (gvar-get VMA-DIAG-PASS-COUNT)
  (add (imm 1))
  (push-locative VMA-DIAG-PASS-COUNT)
  (push (sp -1))
  (memory-write (sp-pop))
  (pop (sp 0))
  (ret-fixnum 1))

;;; (diag-mark-suite bit-mask) — OR bit-mask into VMA-DIAG-SUITE-MASK
(defproc diag-mark-suite (1 1)
  (gvar-get VMA-DIAG-SUITE-MASK)
  (push (fp 2))
  (logior (sp-pop))
  (push-locative VMA-DIAG-SUITE-MASK)
  (push (sp -1))
  (memory-write (sp-pop))
  (pop (sp 0))
  (ret-fixnum 1))

;;; =========================================================================
;;; FEP-Mode Trap Handler (Handles Arith Overflow & Controlled Page Fault)
;;; Stack on entry (no ENTRY header; entered directly at EVEN-PC):
;;;   FP+2 = trap vector number (fixnum)
;;;   FP+3 = fault PC (even/odd-pc)
;;;   FP+4 = fault VMA (for PAGE-NOT-RESIDENT) or arg1 (for arith trap)
;;; =========================================================================
(:align-word)
(:label diag-trap-handler)
  ;; Increment VMA-DIAG-TRAP-COUNT
  (gvar-get VMA-DIAG-TRAP-COUNT)
  (add (imm 1))
  (push-locative VMA-DIAG-TRAP-COUNT)
  (push (sp -1))
  (memory-write (sp-pop))
  (pop (sp 0))

  ;; Record last trap vector
  (gvar-store VMA-DIAG-LAST-TRAP (push (fp 2)))

  ;; Check if trap == TRAP-PAGE-NOT-RES (#o5120)
  (push (fp 2))
  (push-fixnum TRAP-PAGE-NOT-RES)
  (equal-number (sp-pop))
  (branch-true dth-page-fault)

  ;; Allow expected arithmetic overflow traps:
  ;; arith_trap_vector(OP_ADD=0o300, FIXNUM, FIXNUM) = #o0000
  ;; arith_trap_vector(OP_SUB=0o301, FIXNUM, FIXNUM) = #o0100
  (push (fp 2))
  (push-fixnum #o0000)
  (equal-number (sp-pop))
  (branch-true dth-done)

  (push (fp 2))
  (push-fixnum #o0100)
  (equal-number (sp-pop))
  (branch-true dth-done)

  ;; Any other trap is unexpected: fail fast with got=trap_vec, exp=fault_pc
  (push (fp 3))
  (set-tag (imm #o10))
  (push-locative VMA-DIAG-LAST-FVMA)
  (push (sp -1))
  (memory-write (sp-pop))
  (pop (sp 0))
  (call-void diag-fail (push-fixnum #x0FFF) (push (fp 2)) (gvar-get VMA-DIAG-LAST-FVMA))

(:label dth-page-fault)

  ;; Record fault VMA (converted to fixnum) and map VPN 0x000102 -> PPN 0x000302
  (push (fp 4))
  (set-tag (imm #o10)) ; DTP-FIXNUM
  (push-locative VMA-DIAG-LAST-FVMA)
  (push (sp -1))
  (memory-write (sp-pop))
  (pop (sp 0))

  ;; Compute PHT bucket for VMA-DIAG-VIRT-P2 via BAR-0 + :pht-hash-0
  (push-locative VMA-DIAG-VIRT-P2)
  (write-internal-register :bar-0)
  (read-internal-register :pht-hash-0)
  (push-fixnum DIAG-PHT-MASK)
  (logand (sp-pop))
  ;; Bucket addr = VMA-DIAG-PHT-BASE + (hash & mask); write into lane 0
  (push-locative VMA-DIAG-PHT-BASE)
  (push (sp -1))
  (pointer-plus (sp-pop))
  ;; Stack: [bucket_offset, bucket_loc]
  ;; Write PHT0: CDR=1 (end-collision-chain=1), DTP=fixnum, data=(0x000102 << 8)
  (push (sp 0)) ; dup bucket_loc
  (push-fixnum #x00010200)
  (set-cdr-code-1 (sp 0))
  (memory-write (sp-pop))
  ;; Write PHT1 at bucket_loc + 1: PPN=0x000302 << 8
  (push (sp 0))
  (pointer-plus (imm 1))
  (push-fixnum #x00030200)
  (memory-write (sp-pop))
  ;; Invalidate map cache for VMA-DIAG-VIRT-P2
  (push-locative VMA-DIAG-VIRT-P2)
  (write-internal-register :bar-0)
  (push-fixnum 0)
  (write-internal-register :invalidate-map-0)
  ;; Clean stack (2 temp words) before return-single
  (pop (sp 0))
  (pop (sp 0))

(:label dth-done)
  (return-single :constant-nil)
