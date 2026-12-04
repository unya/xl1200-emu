;;;; SPDX-License-Identifier: MIT
;;;; entry.lisp — Device PROM Entry (0xF8007162), LEDs, Merlin-II Cache Mode 2, Console & Boot Data Area

(:label boot-entry)
;; Entered by the Boot ROM in TRAP-MODE-FEP on the boot stack (*BOOT-STACK-BASE*),
;; after it has loaded this PROM into memory and populated BOOT-DEVICE-PROM-VERSION.
;; 1. Early POST milestone LED = 0x01
(merlin-led #x01)

;; 2. Enable Merlin-II Main-Board Memory Cache Mode 2 (PMA 0x0A000004 <- 0x02)
;;    Prevents Genera's cache-disabled hardware warning on boot.
(pma-write PMA-CACHE-CTRL #x02)
(merlin-led #x02)

;; 3. Initialize 1bpp monochrome video (SCN2674 80 MHz 1152x880 + 64 KW VRAM clear),
;;    DUSCC Ch.A + AM9517 Ch.0 1 KiB SLB keyboard ring, and Serial Ch.B TX/RX.
(call-void console-init)

;; 4. Initialize BOOT-DATA-AREA (0xF8000F2E..0xF8000F38) to clean NIL/0 defaults.
;;    BOOT-DEVICE-PROM-VERSION (+0x36) is owned by the Boot ROM and intentionally preserved.
(gvar-store VMA-BOOT-SPY-CMD           (push-fixnum 0))
(gvar-store VMA-BOOT-SPY-STATUS        (push-fixnum 0))
(gvar-store VMA-BOOT-CRASH-ACTION      (push-fixnum 2))
(gvar-store VMA-BOOT-CRASH-TYPE        (word :cdr :jump :dtp :nil :data VMA-NIL))
(gvar-store VMA-BOOT-CRASH-PC          (word :cdr :jump :dtp :nil :data VMA-NIL))
(gvar-store VMA-BOOT-CRASH-VMA         (word :cdr :jump :dtp :nil :data VMA-NIL))
(gvar-store VMA-BOOT-CRASH-VECTOR      (word :cdr :jump :dtp :nil :data VMA-NIL))
(gvar-store VMA-BOOT-FEP-KERNEL-DPN    (word :cdr :jump :dtp :nil :data VMA-NIL))
(gvar-store VMA-BOOT-COLOR-STARTUP-DPN (word :cdr :jump :dtp :nil :data VMA-NIL))
(gvar-store VMA-BOOT-CONSOLE-TYPE      (word :cdr :jump :dtp :nil :data VMA-NIL))

;; 5. Call main boot orchestrator (does not return on success).
;;    The Wired Boot Comm Area (0xFFFE0000..0xFFFE003F) is read-only Boot ROM and is not written here.
(call-void boot-main)

;; Error halt fallback (LED 0x0F)
(:label boot-fatal-halt)
(merlin-led #x0F)
(halt)
(branch boot-fatal-halt)
