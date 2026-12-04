;;;; SPDX-License-Identifier: MIT
;;;; tests/test-ibin-corpus.lisp — Full corpus 0-diff bit-exact round-trip gate over all local
;;;;                               genera-original/**/*.ibin.* files (cleanly skipped if absent).

(in-package #:cl-user)

(let* ((ver-files (directory "../../genera-original/**/*.ibin.*"))
       (unver-files (directory "../../genera-original/**/*.ibin"))
       (sync-files (directory "../../genera-original/sys.sct/ifep/i328-framethrower.sync.*"))
       (files (remove-duplicates (append ver-files unver-files sync-files)
                                 :test #'equal)))
  (if (null files)
      (progn
        (format t "  SKIP ibin corpus (../../genera-original/**/*.ibin* absent)~%")
        (ivasm.compat:exit-process 0))
      (let ((passed 0)
            (failed 0)
            (total-bytes 0)
            (total-fns 0)
            (total-slots 0))
        (format t "Testing ~D authentic Genera .IBIN/.SYNC files (parse -> disasm -> asm -> 0-diff)...~%"
                (length files))
        (dolist (p files)
          (handler-case
              (let* ((orig (ivasm.compat:read-file-octets p))
                     (mod (ivasm.core:disassemble-container orig :format :ibin-fasl))
                     (src (ivasm.core:disassemble-to-string mod)))
                (multiple-value-bind (mod2 rebuilt)
                    (ivasm.core:assemble-string src :format-override :ibin-fasl)
                  (declare (ignore mod2))
                  (unless (ivasm.compat:octets-equal-p orig rebuilt)
                    (let ((diff (loop for i from 0 below (min (length orig) (length rebuilt))
                                      when (/= (aref orig i) (aref rebuilt i)) return i)))
                      (error "byte mismatch: orig=~DB rebuilt=~DB first-diff=~S"
                             (length orig) (length rebuilt) diff)))
                  (incf passed)
                  (incf total-bytes (length orig))
                  (incf total-fns (length (ivasm.core:ir-module-sections mod)))
                  (incf total-slots (or (getf (ivasm.core:ir-module-meta mod) :table-count) 0))))
            (error (e)
              (incf failed)
              (format *error-output* "  FAIL ~A: ~A~%" p e))))
        (format t "=== [IBIN Corpus] ~D passed, ~D failed (~D bytes, ~D functions, ~D table slots, 0 diffs) ===~%"
                passed failed total-bytes total-fns total-slots)
        (ivasm.compat:exit-process (if (= failed 0) 0 1)))))
