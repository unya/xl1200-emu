;;;; SPDX-License-Identifier: MIT
;;;; tests/test-real-media.lisp — Optional bit-exact round-trip gate on local user-supplied media.
;;;; Cleanly SKIPs any file not present on disk (zero copyrighted binaries committed to repo).

(in-package #:cl-user)

(defun test-exact-roundtrip (label path fmt)
  (if (not (probe-file path))
      (format t "  SKIP ~A (~A absent)~%" label path)
      (let* ((orig (ivasm.compat:read-file-octets path))
             (mod (ivasm.core:disassemble-container orig :format fmt))
             (src (ivasm.core:disassemble-to-string mod)))
        (multiple-value-bind (mod2 rebuilt) (ivasm.core:assemble-string src :format-override fmt)
          (declare (ignore mod2))
          (unless (ivasm.compat:octets-equal-p orig rebuilt)
            (let ((diff (loop for i from 0 below (min (length orig) (length rebuilt))
                              when (/= (aref orig i) (aref rebuilt i)) return i)))
              (error "MISMATCH on ~A (~A): orig=~DB rebuilt=~DB first-diff=~S"
                     label path (length orig) (length rebuilt) diff)))
          (format t "  PASS ~A (~S, ~D bytes, 0 diffs)~%" label fmt (length orig))))))

;; 1. IFEP promJ combined + split 115988/115989
(test-exact-roundtrip "fep330/rom.dump" "../../ivory-fep-roms/fep330/rom.dump" :ifep-prom)

(let ((lo-p "../../ivory-fep-roms/fep330/115988-e.bin")
      (hi-p "../../ivory-fep-roms/fep330/115989-e.bin")
      (comb-p "../../ivory-fep-roms/fep330/rom.dump"))
  (if (and (probe-file lo-p) (probe-file hi-p) (probe-file comb-p))
      (let* ((lo (ivasm.compat:read-file-octets lo-p))
             (hi (ivasm.compat:read-file-octets hi-p))
             (comb (ivasm.compat:read-file-octets comb-p))
             (joined (ivasm.formats:join-ifep-prom-octets lo hi)))
        (unless (ivasm.compat:octets-equal-p joined comb)
          (error "115988+115989 join != rom.dump"))
        (multiple-value-bind (slo shi) (ivasm.formats:split-ifep-prom-octets comb)
          (unless (and (ivasm.compat:octets-equal-p slo lo)
                       (ivasm.compat:octets-equal-p shi hi))
            (error "rom.dump split != 115988/115989")))
        (format t "  PASS fep330 split 115988+115989 == rom.dump (0 diffs)~%"))
      (format t "  SKIP fep330 split EPROM check (chips absent)~%")))

;; 2. Authentic IFEP 328 kernel & IFEP 325 BOL
(test-exact-roundtrip "i328-kernel.fep" "../../genera-original/sys.sct/ifep/i328-kernel.fep.~44~" :ifep-fep)
(test-exact-roundtrip "i325-bol.fep"    "../../genera-original/sys.sct/ifep/i325-bol.fep.~11~"    :ifep-fep)

;; 3. Authentic IFEP 328 .flod overlay
(test-exact-roundtrip "i328-info.flod"  "../../genera-original/sys.sct/ifep/i328-info.flod.~24~"  :ifep-flod)

;; 4. Authentic Genera .ibin FASL bit-exact 0-diff round-trip checks
(test-exact-roundtrip "complex_fft.ibin.6"
                      "../../genera-original/fft/code/complex_fft.ibin.6"
                      :ibin-fasl)
(test-exact-roundtrip "abekas/cp_commands.ibin.7"
                      "../../genera-original/abekas_exabyte_support/code/cp_commands.ibin.7"
                      :ibin-fasl)
(test-exact-roundtrip "compositor/flavors.ibin.7"
                      "../../genera-original/compositor/code/flavors.ibin.7"
                      :ibin-fasl)
(test-exact-roundtrip "colorize_tables/math.ibin.6"
                      "../../genera-original/colorize_tables/code/math.ibin.6"
                      :ibin-fasl)
(test-exact-roundtrip "record/commands.ibin.15"
                      "../../genera-original/record/code/commands.ibin.15"
                      :ibin-fasl)

(format t "=== Real media gate complete ===~%")
(ivasm.compat:exit-process 0)
