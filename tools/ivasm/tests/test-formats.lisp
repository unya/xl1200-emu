;;;; SPDX-License-Identifier: MIT
;;;; tests/test-formats.lisp — Synthetic container round-trip tests (:raw-words, :ifep-prom, :ifep-fep, :ifep-flod, :ibin-fasl).

(in-package #:ivasm.tests)

(deftest test-ifep-prom-roundtrip-and-split
  (let ((src "(module :arch :ivory-rev4
                      :format :ifep-prom
                      :entry boot
                      :meta (:prom-version 330
                             :header-tail (#x00 #x10 #x04 #xF8 #x01 #x00 #x00 #x00
                                           #x4A #x01 #x00 #x00 #x08 #x53 #x00 #x00 #x00))
                (section :vma #xF8007162 :name :code
                  (:label boot)
                  (entry-rest-not-accepted 2 2)
                  (merlin-led #x05)
                  (pma-write #x0A000004 #x02)
                  (halt)))"))
    (multiple-value-bind (mod octets) (assemble-string src)
      (declare (ignore mod))
      ;; 9-byte "IFEP prom" + LE u32@9 = 330 (0x0000014A -> byte 9 is 'J' = 0x4A)
      (assert-equal "IFEP promJ" (octets-to-ascii octets 0 10) "PROM magic + LSB 'J'")
      (assert-equal 330 (u32-le-ref octets 9) "PROM u32@9 version 330")
      ;; Split into 64 KiB Low (115988) + High (115989) and re-join
      (multiple-value-bind (lo hi) (split-ifep-prom-octets octets)
        (assert-equal 65536 (length lo) "lo chip size")
        (assert-equal 65536 (length hi) "hi chip size")
        (let* ((joined (join-ifep-prom-octets lo hi))
               (parsed (disassemble-container joined :format :ifep-prom))
               (dis-src (disassemble-to-string parsed)))
          (assert-equal 330 (getf (ir-module-meta parsed) :prom-version) "parsed version 330")
          (assert-equal #xF8007162 (ir-module-entry parsed) "parsed entry")
          (multiple-value-bind (mod2 rebuilt) (assemble-string dis-src)
            (declare (ignore mod2))
            (assert-true (octets-equal-p joined rebuilt) "split->join->disasm->asm exact"))))))
  ;; Also test non-330 numeric version (e.g. 331 = 0x0000014B)
  (let ((src331 "(module :arch :ivory-rev4
                         :format :ifep-prom
                         :entry boot
                         :meta (:prom-version 331)
                   (section :vma #xF8007162 :name :code
                     (:label boot)
                     (halt)))"))
    (multiple-value-bind (mod octets) (assemble-string src331)
      (declare (ignore mod))
      (assert-equal "IFEP prom" (octets-to-ascii octets 0 9) "PROM 9-byte magic")
      (assert-equal 331 (u32-le-ref octets 9) "PROM u32@9 version 331")
      (let ((parsed (disassemble-container octets :format :ifep-prom)))
        (assert-equal 331 (getf (ir-module-meta parsed) :prom-version) "parsed version 331")))))

(deftest test-ifep-fep-roundtrip
  ;; Build a 2-page synthetic .fep (Page 0 header + 1 code page) with FCA entry patch
  (let ((src "(module :arch :ivory-rev4
                      :format :ifep-fep
                      :meta (:magic-data #x00410040
                             :build-id #x12345678
                             :digest #x9ABCDEF0
                             :patches ((:vma #xF8041002 :spec #x01000001 :cdr 0 :dtp #o34 :data #xF800C100)))
                (section :vma #xF800C100 :name :extent-0 :meta (:start-page 1)
                  (entry-rest-not-accepted 2 2)
                  (push (imm 42))
                  (halt)))"))
    (multiple-value-bind (mod octets) (assemble-string src)
      (declare (ignore mod))
      (assert-equal 2560 (length octets) "2 x 1280B pages")
      ;; Verify tag-first 20B chunk order in Page 0 word 0 (cdr=1, dtp=0o10 => 0x48)
      (assert-equal #x48 (aref octets 0) "Page 0 word 0 tag-first byte")
      (let* ((parsed (disassemble-container octets :format :ifep-fep))
             (dis-src (disassemble-to-string parsed)))
        (assert-equal #xF800C100 (ir-module-entry parsed) "FEP entry extracted from #xF8041002")
        (multiple-value-bind (mod2 rebuilt) (assemble-string dis-src)
          (declare (ignore mod2))
          (assert-true (octets-equal-p octets rebuilt) "synthetic .fep bit-exact roundtrip"))))))

(deftest test-ifep-flod-roundtrip
  (let ((src "(module :arch :ivory-rev4
                      :format :ifep-flod
                      :meta (:version 1
                             :kernel-uid \"5c3931aef3e75a93\"
                             :commands ((:name \"Show Test\" :doc \"Test overlay cmd\" :entry #xF8001100)))
                (section :vma #xF8001100 :name :overlay-0
                  (entry-rest-not-accepted 2 2)
                  (no-op)
                  (ret-fixnum 0)))"))
    (multiple-value-bind (mod octets) (assemble-string src)
      (declare (ignore mod))
      (assert-equal "IFEP overlayH" (octets-to-ascii octets 0 13) "FLOD magic")
      (let* ((parsed (disassemble-container octets :format :ifep-flod))
             (dis-src (disassemble-to-string parsed)))
        (assert-equal "5c3931aef3e75a93" (getf (ir-module-meta parsed) :kernel-uid))
        (multiple-value-bind (mod2 rebuilt) (assemble-string dis-src)
          (declare (ignore mod2))
          (assert-true (octets-equal-p octets rebuilt) "synthetic .flod bit-exact roundtrip"))))))

(deftest test-ibin-fasl-roundtrip
  (let ((src "(module :arch :ivory-rev4 :format :ibin-fasl
                (section :vma 0 :name :test-fn
                  (entry-rest-not-accepted 2 2)
                  (push (imm 7))
                  (return-single :tos)))"))
    (multiple-value-bind (mod octets) (assemble-string src)
      (assert-equal #xF013 (u16-le-ref octets 0) "IBIN header")
      (assert-equal 5 (u16-le-ref octets 2) "IBIN version 5")
      (let* ((parsed (disassemble-container octets :format :ibin-fasl))
             (orig-words (ir-section-words (first (ir-module-sections mod))))
             (got-sec (first (ir-module-sections parsed)))
             (got-words (ir-section-words got-sec)))
        ;; High-level emitter auto-appends 1 EXTRA-INFO suffix word (suffix-size = 1)
        (assert-equal (1+ (length orig-words)) (length got-words) "IBIN word count (instrs + 1 suffix)")
        (assert-equal 1 (getf (ir-section-meta got-sec) :suffix-size) "IBIN auto suffix-size=1")
        (dotimes (i (length orig-words))
          (assert-equal (aref orig-words i) (aref got-words i) "IBIN instruction word match"))))))
