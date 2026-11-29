;;;; SPDX-License-Identifier: MIT
;;;; entry.lisp — Cold Reset Vector (0xF8007162), LEDs, Merlin-II Cache Mode 2 & Boot Comm Setup

(:label boot-entry)
;; Cold reset enters directly at 0xF8007162 in TRAP-MODE-FEP (FP=0xF8000000, SP=0xF8000001).
;; 1. Early POST milestone LED = 0x01
(merlin-led #x01)

;; 2. Enable Merlin-II Main-Board Memory Cache Mode 2 (PMA 0x0A000004 <- 0x02)
;;    Prevents Genera's cache-disabled hardware warning on boot.
(pma-write PMA-CACHE-CTRL #x02)
(merlin-led #x02)

;; 3. Enable 1bpp monochrome video output (BOW) & SCN68562 DUSCC Ch.A RX (keyboard) + Ch.B TX/RX
(pma-write PMA-VIDEO-CTRL #x02)
(pma-write PMA-DUSCC-CHA-CCR #x42) ; Ch.A RX enable (XL1200 SLB keyboard)
(pma-write PMA-DUSCC-CHB-CCR #x02) ; Ch.B TX enable
(pma-write PMA-DUSCC-CHB-CCR #x42) ; Ch.B RX enable
(gvar-store VMA-G-FB-COL (push-fixnum 0))
(gvar-store VMA-G-FB-ROW (push-fixnum 0))
(gvar-store VMA-G-SLB-STATE (push-fixnum 0))

;; 4. Initialize BOOT-DATA-AREA (0xF804096E..0xF8040978) to clean NIL/0 defaults
(gvar-store VMA-BOOT-SPY-CMD    (push-fixnum 0))
(gvar-store VMA-BOOT-SPY-STATUS (push-fixnum 0))
(gvar-store VMA-BOOT-CRASH-ACTION (push-fixnum 2))
(gvar-store #xF8040971 (word :cdr :next :dtp :nil :data VMA-NIL))
(gvar-store #xF8040972 (word :cdr :next :dtp :nil :data VMA-NIL))
(gvar-store #xF8040973 (word :cdr :next :dtp :nil :data VMA-NIL))
(gvar-store #xF8040974 (word :cdr :next :dtp :nil :data VMA-NIL))
(gvar-store VMA-BOOT-FEP-KERNEL-DPN (word :cdr :next :dtp :nil :data VMA-NIL))
(gvar-store #xF8040976 (word :cdr :next :dtp :nil :data VMA-NIL))
(gvar-store #xF8040977 (word :cdr :next :dtp :nil :data VMA-NIL))
(gvar-store #xF8040978 (word :cdr :next :dtp :nil :data VMA-NIL))

;; 5. Ensure Wired Boot Comm Area core pointers are valid
(gvar-store #xFFFE0000 (word :cdr :next :dtp :nil :data VMA-NIL))
(gvar-store #xFFFE0001 (push-fixnum #x209))
(gvar-store #xFFFE0002 (push-locative #xF8000000))
(gvar-store #xFFFE0003 (push-fixnum #x0C00))
(gvar-store #xFFFE0004 (word :cdr :next :dtp :even-pc :data #xFFFE0010))
(gvar-store #xFFFE0007 (push-locative #xF8040940))
(gvar-store #xFFFE000A (push-fixnum 330))

;; 6. Call main boot orchestrator (does not return on success)
(call-void boot-main)

;; Error halt fallback (LED 0x0F)
(:label boot-fatal-halt)
(merlin-led #x0F)
(halt)
(branch boot-fatal-halt)
