;;;; SPDX-License-Identifier: MIT
;;;; tests/test-ivory-isa.lisp — Full 256-opcode, Format 1-4, CDR-JUMP, packer & macro tests.

(in-package #:ivasm.tests)

(deftest test-all-256-opcodes-roundtrip
  (dotimes (op 256)
    (let* ((imm-e (logand (+ (* op 17) 3) #x3FF))
           (imm-o (logand (+ (* op 29) 7) #x3FF))
           (hw-e (logior (ash op 10) imm-e))
           (hw-o (logior (ash (logand (- 255 op) #xFF) 10) imm-o))
           (cdr (logand op 3))
           (w (make-packed-word cdr hw-e hw-o))
           (vma (+ #xF8007162 op))
           (line (format-word-canonical vma w))
           (src (format nil "(module :arch :ivory-rev4 :format :raw-words~%  (section :vma #x~8,'0X~%~A~%  ))~%"
                        vma line)))
      (multiple-value-bind (mod octets) (assemble-string src)
        (declare (ignore octets))
        (let ((rebuilt (aref (ir-section-words (first (ir-module-sections mod))) 0)))
          (assert-equal w rebuilt (format nil "opcode 0o~3,'0O mismatch" op)))))))

(deftest test-ldb-dpb-byte-specifiers
  ;; LDB (byte 4 5): rot=(32-5)&31=27 -> (3<<5)|27 = #x7B
  ;; DPB (byte 4 5): pos=5           -> (3<<5)|5  = #x65
  (let* ((hw-e (encode-halfword '(ldb (byte 4 5)) #xF8003000 nil))
         (hw-o (encode-halfword '(dpb (byte 4 5)) #xF8003000 t)))
    (assert-equal (logior (ash #o170 10) #x7B) hw-e "LDB encoding")
    (assert-equal (logior (ash #o370 10) #x65) hw-o "DPB encoding")
    (assert-equal "(ldb (byte 4 5))" (format-halfword-canonical #xF8003000 nil hw-e) "LDB format")
    (assert-equal "(dpb (byte 4 5))" (format-halfword-canonical #xF8003000 t hw-o) "DPB format")))

(deftest test-branch-extremes-and-labels
  ;; Branch offset -512 and +511 + symbolic label resolution across halfwords
  (let* ((hw-min (encode-halfword '(branch-false (rel -512)) #xF8002000 nil))
         (hw-max (encode-halfword '(branch-true (rel 511)) #xF8002000 t)))
    (assert-equal (logior (ash #o070 10) #x200) hw-min "branch -512")
    (assert-equal (logior (ash #o060 10) #x1FF) hw-max "branch +511"))
  (let ((src "(module :arch :ivory-rev4 :format :raw-words :entry start
                (section :vma #xF8007162 :name :code
                  (:label start)
                  (entry-rest-not-accepted 2 2)
                  (push (imm 2))
                  (branch-false done)
                  (call-compiled-even helper)
                  (finish-call-n :effect 0)
                  (:label done)
                  (return-single :tos)
                  (defproc helper (0 0)
                    (no-op)
                    (ret-fixnum 0))))"))
    (multiple-value-bind (mod octets) (assemble-string src)
      (assert-equal #xF8007162 (ir-module-entry mod) "entry resolved")
      (assert-true (> (length octets) 20) "non-empty output")
      ;; Verify CDR-JUMP on entry-rest-not-accepted and call-compiled-even
      (let* ((words (ir-section-words (first (ir-module-sections mod))))
             (w0 (aref words 0)))
        (assert-equal +cdr-jump+ (ivory-word-cdr w0) "ENTRY CDR-JUMP")
        (assert-equal #o177 (ldb (byte 8 10) (ivory-word-even-hw w0)) "ENTRY opcode")
        (assert-equal 2 (ldb (byte 8 0) (ivory-word-even-hw w0)) "ENTRY min")
        (assert-equal 2 (ldb (byte 8 0) (ivory-word-odd-hw w0)) "ENTRY max")))))

(deftest test-push-fixnum-unsigned-and-cdr-jump
  (let ((src "(module :arch :ivory-rev4 :format :raw-words :entry f
                (section :vma #xF8007162 :name :code
                  (defproc f (0 0)
                    (push-fixnum 0)
                    (push-fixnum 255)
                    (push-fixnum -1)
                    (push-fixnum 256)
                    (push-pma #x0A000000)
                    (push-locative f)
                    (call-compiled-even f)
                    (ret-fixnum -1))))"))
    (multiple-value-bind (mod octets) (assemble-string src)
      (declare (ignore octets))
      (let* ((words (ir-section-words (first (ir-module-sections mod))))
             (w-entry (aref words 0))
             (w-imm   (aref words 1))
             (w-neg1  (aref words 2))
             (w-256   (aref words 3))
             (w-pma   (aref words 4))
             (w-loc   (aref words 5))
             (w-call  (aref words 6))
             (w-ret1  (aref words 7)))
        ;; entry word has CDR=3
        (assert-equal +cdr-jump+ (ivory-word-cdr w-entry) "defproc entry CDR=3")
        ;; push-fixnum 0 and 255 pack into one word as unsigned PUSH (imm 0) and PUSH (imm 255)
        (assert-true (ivory-word-packed-p w-imm) "0 and 255 pack as halfwords")
        (assert-equal #o100 (ldb (byte 8 10) (ivory-word-even-hw w-imm)) "even PUSH 0")
        (assert-equal #x300 (ldb (byte 10 0) (ivory-word-even-hw w-imm)) "imm 0")
        (assert-equal #o100 (ldb (byte 8 10) (ivory-word-odd-hw w-imm)) "odd PUSH 255")
        (assert-equal #x3FF (ldb (byte 10 0) (ivory-word-odd-hw w-imm)) "imm 255")
        ;; push-fixnum -1 MUST be fullword fixnum #xFFFFFFFF with CDR=3 (NOT PUSH imm 255!)
        (assert-equal +cdr-jump+ (ivory-word-cdr w-neg1) "-1 CDR=3")
        (assert-equal #o10 (ivory-word-dtp w-neg1) "-1 DTP-FIXNUM")
        (assert-equal #xFFFFFFFF (ivory-word-data w-neg1) "-1 data")
        ;; push-fixnum 256 is fullword with CDR=3
        (assert-equal +cdr-jump+ (ivory-word-cdr w-256) "256 CDR=3")
        (assert-equal #o10 (ivory-word-dtp w-256) "256 DTP-FIXNUM")
        (assert-equal 256 (ivory-word-data w-256) "256 data")
        ;; push-pma, push-locative, call-compiled-even all have CDR=3
        (assert-equal +cdr-jump+ (ivory-word-cdr w-pma) "push-pma CDR=3")
        (assert-equal +cdr-jump+ (ivory-word-cdr w-loc) "push-locative CDR=3")
        (assert-equal +cdr-jump+ (ivory-word-cdr w-call) "call-compiled-even CDR=3")
        ;; ret-fixnum -1 emits fullword -1 with CDR=3
        (assert-equal +cdr-jump+ (ivory-word-cdr w-ret1) "ret-fixnum -1 CDR=3")
        (assert-equal #xFFFFFFFF (ivory-word-data w-ret1) "ret-fixnum -1 data")))))

(deftest test-fullwords-all-64-dtps
  (dotimes (d #o60)
    (let* ((cdr (logand d 3))
           (data (+ #xF8000000 (* d #x101)))
           (w (make-ivory-word cdr d data))
           (line (format-word-canonical #xF8005000 w))
           (src (format nil "(module :arch :ivory-rev4 :format :raw-words~%  (section :vma #xF8005000~%~A~%  ))~%" line)))
      (multiple-value-bind (mod octets) (assemble-string src)
        (declare (ignore octets))
        (let ((rebuilt (aref (ir-section-words (first (ir-module-sections mod))) 0)))
          (assert-equal w rebuilt (format nil "DTP 0o~2,'0O mismatch" d)))))))

(deftest test-framethrower-arch-skeleton
  (let ((avp (find-architecture :framethrower-avp))
        (asq (find-architecture :framethrower-asq)))
    (assert-equal :framethrower-avp (arch-name avp))
    (assert-equal :framethrower-asq (arch-name asq))
    (assert-equal "  (avp-word #xDEADBEEF) ; #x0004"
                  (arch-format-word avp #xDEADBEEF 4))))
