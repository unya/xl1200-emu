;;;; SPDX-License-Identifier: MIT
;;;; tests/test-golden-c.lisp — Cross-checks C ivory_disasm.c --lisp output against CL ivasm.

(in-package #:cl-user)

(let ((golden-path (ivasm.compat:get-env "IVASM_GOLDEN_FILE")))
  (unless (and golden-path (probe-file golden-path))
    (format t "SKIP test-golden-c (IVASM_GOLDEN_FILE not set or missing)~%")
    (ivasm.compat:exit-process 0))
  ;; 1. Read exact C-generated S-expression lines
  (let ((c-lines (with-open-file (in golden-path :direction :input)
                   (loop for ln = (read-line in nil nil)
                         while ln
                         when (and (> (length ln) 2) (string= (subseq ln 0 2) "  ")
                                   (not (string= (string-trim " " ln) "))"))
                                   (not (and (>= (length ln) 10)
                                             (string= (subseq ln 0 10) "  (section"))))
                         collect ln))))
    ;; 2. Assemble C's S-expression directly with ivasm
    (multiple-value-bind (mod octets) (ivasm.core:assemble-file golden-path)
      (declare (ignore octets))
      (let* ((sec (first (ivasm.core:ir-module-sections mod)))
             (words (ivasm.core:ir-section-words sec))
             (base-vma (ivasm.core:ir-section-vma sec)))
        (unless (= (length c-lines) (length words))
          (error "Line count mismatch: C emitted ~D lines, CL assembled ~D words"
                 (length c-lines) (length words)))
        ;; 3. Re-disassemble every 40-bit word in CL and assert character-for-character equality with C!
        (loop for i from 0 below (length words)
              for c-line in c-lines
              for cl-line = (ivasm.ivory:format-word-canonical (+ base-vma i) (aref words i))
              do (unless (string= c-line cl-line)
                   (error "C <-> CL S-expr mismatch at index ~D (VMA #x~8,'0X):~%  C : ~A~%  CL: ~A"
                          i (+ base-vma i) c-line cl-line)))
        (format t "PASS test-golden-c (~D words 100%% identical between C ivory_disasm.c and CL ivasm)~%"
                (length words)))))
  (ivasm.compat:exit-process 0))
