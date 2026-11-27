;;; e2e_suite.scm — Portable s7 Hardware E2E Suite (Linux & Windows/Wine)
;;; SPDX-License-Identifier: MIT
;;;
;;; Executes strictly genuine Boot PROM (115988-e.bin + 115989-e.bin or combined
;;; rom.dump) and optional CD-ROM (macivory/macivory_cdrom.iso) with zero
;;; synthetic code.
;;;
;;; Run via:
;;;   ./emu/build/ivory-xl1200 --headless --no-debug-sock \
;;;     --rom ivory-fep-roms/fep330/115988-e.bin --rom-hi ivory-fep-roms/fep330/115989-e.bin \
;;;     --script emu/tests/e2e_suite.scm

(define (e2e/fail check msg st)
  (error 'e2e-fail (format #f "FAIL [~A]: ~A (state=~S)" check msg st)))

(define (e2e/assert check cond msg st)
  (if (not cond) (e2e/fail check msg st)))

(define (e2e/tmp-dir)
  (let ((d (or (getenv "TMPDIR") (getenv "TEMP") (getenv "TMP") "/tmp")))
    (if (string=? d "") "/tmp" d)))

(define (e2e/find-cdrom)
  (let ((env-cd (getenv "CDROM_PATH")))
    (cond ((and env-cd (not (string=? env-cd "")) (file-exists? env-cd)) env-cd)
          ((file-exists? "../macivory/macivory_cdrom.iso") "../macivory/macivory_cdrom.iso")
          ((file-exists? "macivory/macivory_cdrom.iso") "macivory/macivory_cdrom.iso")
          (else #f))))

(define (e2e/delete-if-exists path)
  (if (file-exists? path)
      (catch #t (lambda () (delete-file path)) (lambda _ #f))))

(define (e2e/read-first-two-lines path)
  (let ((p (open-input-file path)))
    (let* ((l1 (read-line p))
           (l2 (read-line p)))
      (close-input-port p)
      (string-append l1 " " l2))))

;;; ============================================================================
;;; Check 1: Unattended 45M-step boot past ESDI init
;;; ============================================================================
(display "=== E2E Check 1: Unattended boot past ESDI init (45M steps) ===\n")
(emu/wait-steps 45000000)
(let ((st (emu/state)))
  (e2e/assert "Check 1" (not (cadr (memq :halted st))) "expected halted=#f" st)
  (e2e/assert "Check 1" (= (cadr (memq :leds st)) #x00000004) "expected leds=#x04" st)
  (e2e/assert "Check 1" (> (cadr (memq :vram-nonbg st)) 2000) "expected vram-nonbg > 2000" st)
  (e2e/assert "Check 1" (>= (cadr (memq :instr st)) 45000000) "expected instr >= 45M" st)
  (display (format #f "PASS [Check 1]: instr=~D leds=#x~X vram_nonbg=~D\n"
                   (cadr (memq :instr st))
                   (cadr (memq :leds st))
                   (cadr (memq :vram-nonbg st)))))

;;; ============================================================================
;;; Check 2: Interactive Device PROM menu via SLB + 8237 RX DMA
;;; ============================================================================
(display "=== E2E Check 2: Interactive Device PROM menu (SLB + 8237 RX DMA) ===\n")
(emu/power-reset #t)
(emu/wait-steps 3100000)
(let ((nonbg-pre (emu/reg 'vram-nonbg)))
  (emu/key 'Space)
  (let ((chg1 (emu/wait-vram-change :max-steps 1000000 :slice 50000))
        (st1 (emu/state)))
    (e2e/assert "Check 2" chg1 "expected VRAM change after Space" st1)
    (e2e/assert "Check 2" (not (cadr (memq :halted st1))) "expected halted=#f at menu" st1)
    (e2e/assert "Check 2" (= (cadr (memq :leds st1)) #x00000004) "expected leds=#x04 at menu" st1)
    (e2e/assert "Check 2" (> (cadr (memq :vram-nonbg st1)) nonbg-pre)
                "expected menu vram-nonbg > pre-menu" st1)
    (emu/type-line "0\r")
    (let ((chg2 (emu/wait-vram-change :max-steps 20000000 :slice 50000))
          (st2 (emu/state)))
      (e2e/assert "Check 2" chg2 "expected VRAM change after typing 0\\r" st2)
      (e2e/assert "Check 2" (not (cadr (memq :halted st2))) "expected halted=#f after 0\\r" st2)
      (e2e/assert "Check 2" (= (cadr (memq :leds st2)) #x00000004) "expected leds=#x04 after 0\\r" st2)
      (e2e/assert "Check 2" (> (cadr (memq :vram-nonbg st2)) (cadr (memq :vram-nonbg st1)))
                  "expected choice-0 vram-nonbg > menu" st2)
      (e2e/assert "Check 2" (not (= (cadr (memq :vram-hash st1)) (cadr (memq :vram-hash st2))))
                  "expected vram-hash change after 0\\r" st2)
      (display (format #f "PASS [Check 2]: vram_nonbg ~D -> ~D -> ~D\n"
                       nonbg-pre
                       (cadr (memq :vram-nonbg st1))
                       (cadr (memq :vram-nonbg st2)))))))

;;; ============================================================================
;;; Check 3: COW checkpoint, state mutation, rewind, and .snap round-trip
;;; ============================================================================
(display "=== E2E Check 3: COW checkpoint, rewind & sparse .snap round-trip ===\n")
(let* ((snap-path (string-append (e2e/tmp-dir) "/ivory_e2e_test.snap"))
       (st0 (emu/state))
       (instr0 (cadr (memq :instr st0)))
       (pc0 (cadr (memq :pc st0)))
       (hash0 (cadr (memq :vram-hash st0))))
  (e2e/delete-if-exists snap-path)
  (emu/cmd "ckpt take e2e-base")
  (emu/cmd (string-append "save " snap-path))
  (emu/mouse 5 -3 1)
  (emu/wait-steps 200000)
  (let ((st1 (emu/state)))
    (e2e/assert "Check 3" (> (cadr (memq :instr st1)) instr0) "expected instr advance" st1))
  (emu/cmd "rewind")
  (let ((st-rew (emu/state)))
    (e2e/assert "Check 3" (= (cadr (memq :instr st-rew)) instr0) "rewind instr mismatch" st-rew)
    (e2e/assert "Check 3" (= (cadr (memq :pc st-rew)) pc0) "rewind pc mismatch" st-rew)
    (e2e/assert "Check 3" (= (cadr (memq :vram-hash st-rew)) hash0) "rewind vram-hash mismatch" st-rew))
  (emu/wait-steps 100000)
  (emu/cmd (string-append "load " snap-path))
  (let ((st-ld (emu/state)))
    (e2e/assert "Check 3" (= (cadr (memq :instr st-ld)) instr0) "load .snap instr mismatch" st-ld)
    (e2e/assert "Check 3" (= (cadr (memq :pc st-ld)) pc0) "load .snap pc mismatch" st-ld)
    (e2e/assert "Check 3" (= (cadr (memq :vram-hash st-ld)) hash0) "load .snap vram-hash mismatch" st-ld))
  (e2e/delete-if-exists snap-path)
  (display (format #f "PASS [Check 3]: COW rewind & .snap round-trip verified at instr=~D\n" instr0)))

;;; ============================================================================
;;; Check 4: CD-ROM SCSI target 4 attach + Device PROM IFEP Kernel boot + Help
;;; ============================================================================
(define *cdrom-ran* #f)
(let ((cdrom-path (e2e/find-cdrom)))
  (if (not cdrom-path)
      (display "SKIP [Check 4]: macivory_cdrom.iso not present\n")
      (begin
        (display "=== E2E Check 4: CD-ROM IFEP Kernel boot -> FEP Command: + Help ===\n")
        (emu/power-reset #t)
        (emu/cmd (string-append "scsi attach 4 cdrom " cdrom-path))
        (emu/wait-steps 3100000)
        (emu/key 'Space)
        (emu/wait-vram-change :max-steps 1000000 :slice 50000)
        (emu/type-line "1\r")
        (emu/wait-vram-change :max-steps 20000000 :slice 50000)
        (emu/type-line "4\r")
        (emu/wait-vram-change :max-steps 2000000 :slice 50000)
        (emu/wait-vram-change :max-steps 5000000 :slice 50000)
        (emu/wait-vram-change :max-steps 2000000 :slice 50000)
        (emu/type-line "Y\r")
        (emu/wait-steps 6000000)
        (emu/type-line "Y\r")
        (emu/wait-steps 25000000)
        (let ((st-prompt (emu/state)))
          (e2e/assert "Check 4" (not (cadr (memq :halted st-prompt))) "expected halted=#f at prompt" st-prompt)
          (e2e/assert "Check 4" (= (cadr (memq :leds st-prompt)) #x00000004) "expected leds=#x04 at prompt" st-prompt)
          (e2e/assert "Check 4" (> (cadr (memq :vram-nonbg st-prompt)) 1600)
                      "expected FEP prompt vram-nonbg > 1600" st-prompt)
          (emu/key 'Help)
          (emu/wait-steps 4000000)
          (let ((st-help (emu/state)))
            (e2e/assert "Check 4" (not (cadr (memq :halted st-help))) "expected halted=#f after Help" st-help)
            (e2e/assert "Check 4" (= (cadr (memq :leds st-help)) #x00000004) "expected leds=#x04 after Help" st-help)
            (e2e/assert "Check 4" (> (cadr (memq :vram-nonbg st-help)) 2500)
                        "expected Help vram-nonbg > 2500" st-help)
            (e2e/assert "Check 4" (> (cadr (memq :vram-nonbg st-help))
                                     (+ (cadr (memq :vram-nonbg st-prompt)) 500))
                        "expected Help vram-nonbg > prompt+500" st-help)
            (e2e/assert "Check 4" (not (= (cadr (memq :vram-hash st-prompt))
                                          (cadr (memq :vram-hash st-help))))
                        "expected vram-hash change after Help" st-help)
            (set! *cdrom-ran* #t)
            (display (format #f "PASS [Check 4]: CD-ROM IFEP Kernel + Help vram_nonbg ~D -> ~D\n"
                             (cadr (memq :vram-nonbg st-prompt))
                             (cadr (memq :vram-nonbg st-help)))))))))

;;; ============================================================================
;;; Check 5: Panel PPM (1084x840) & VRAM PBM (1152x896) export verification
;;; ============================================================================
(display "=== E2E Check 5: Panel PPM & VRAM PBM export verification ===\n")
(let ((panel-path (string-append (e2e/tmp-dir) "/ivory_e2e_panel.ppm"))
      (pbm-path (string-append (e2e/tmp-dir) "/ivory_e2e_vram.pbm")))
  (e2e/delete-if-exists panel-path)
  (e2e/delete-if-exists pbm-path)
  (emu/cmd (string-append "dump-panel " panel-path))
  (emu/cmd (string-append "dump " pbm-path))
  (let ((ppm-hdr (e2e/read-first-two-lines panel-path))
        (pbm-hdr (e2e/read-first-two-lines pbm-path)))
    (e2e/assert "Check 5" (string=? ppm-hdr "P6 1084 840")
                (format #f "unexpected PPM header '~A'" ppm-hdr) (emu/state))
    (e2e/assert "Check 5" (string=? pbm-hdr "P4 1152 896")
                (format #f "unexpected PBM header '~A'" pbm-hdr) (emu/state))
    (e2e/delete-if-exists panel-path)
    (e2e/delete-if-exists pbm-path)
    (display (format #f "PASS [Check 5]: PPM (~A) & PBM (~A) verified\n" ppm-hdr pbm-hdr))))

(display (if *cdrom-ran*
             "ALL S7 E2E CHECKS PASSED (5/5)\n"
             "ALL S7 E2E CHECKS PASSED (4/4; Check 4 skipped)\n"))
