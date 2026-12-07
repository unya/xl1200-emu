;;;; SPDX-License-Identifier: MIT
;;;; diag-prom.lisp — Clean-Room Ivory Rev 4/4A & Plain XL1200 Diagnostic PROM
;;;;
;;;; Assembles via tools/ivasm/bin/ivasm into an authentic checksummed IFEP PROM
;;;; container (emu/tests/fixtures/diag-prom.dump) executed by the differential
;;;; C-vs-ASM lockstep harness (emu/tests/test_diff_lockstep.c).
;;;;
;;;; Covers plain-configuration core system support:
;;;;   Suite 0 (0x01): ALU, bitfields, tags, comparisons & ASM hot-loop stress
;;;;   Suite 1 (0x02): All 8 TYPE-MEMBER* & all 16 conditional branch variants + cross-page jumps
;;;;   Suite 2 (0x04): Deep call/return stack-cache spill/fill, odd/indirect/prefetch calls, EVCP
;;;;   Suite 3 (0x08): CDR-coded lists (CAR/CDR/ENDP) & ONE-Q/ELEMENT forwarding pointers
;;;;   Suite 4 (0x10): Zone 0 PHT 4-lane collisions, rehash, page-fault trap/restart & SMC
;;;;   Suite 5 (0x20): Weitek W3x64 FPA float ops + Merlin-II cache, LEDs, clock & 1-bpp VRAM

(module :arch :ivory-rev4
        :format :ifep-prom
        :entry diag-entry
        :meta (:prom-version 330
               :header-tail (#x00 #x10 #x04 #xF8 #x01 #x00 #x00 #x00
                             #x4A #x01 #x00 #x00 #x08 #x53 #x00 #x00 #x00))

  (section :vma #xF8007162 :name :code
    (:include "diag-defs.lisp")
    (:include "suite-arith-branch.lisp")
    (:include "suite-calls-stack.lisp")
    (:include "suite-lists-mem-pht.lisp")
    (:include "suite-fpa-hw.lisp")))
