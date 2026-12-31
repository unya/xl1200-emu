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

(deftest test-inspect-container-packages-and-all-formats
  ;; 1. Verify identical symbol re-exports across ivasm.core, ivasm.formats, ivasm.cli, and ivasm
  (assert-true (eq 'ivasm.core:inspect-container 'ivasm.formats:inspect-container)
               "ivasm.formats:inspect-container identical to ivasm.core")
  (assert-true (eq 'ivasm.core:inspect-container 'ivasm.cli:inspect-container)
               "ivasm.cli:inspect-container alias identical to ivasm.core")
  (assert-true (eq 'ivasm.core:inspect-container 'ivasm:inspect-container)
               "ivasm:inspect-container identical to ivasm.core")
  (assert-true (eq 'ivasm.core:detect-format-from-octets 'ivasm.formats:detect-format-from-octets)
               "ivasm.formats:detect-format-from-octets exported")
  (assert-true (eq 'ivasm.core:detect-format-from-octets 'ivasm.cli:detect-format-from-octets)
               "ivasm.cli:detect-format-from-octets exported")

  ;; 2. Build synthetic containers for all 5 formats (.prom, .fep, .flod, .ibin/.sync, :raw-words)
  (let* ((prom-octets
           (nth-value 1 (assemble-string
                         "(module :arch :ivory-rev4 :format :ifep-prom :entry b
                            :meta (:prom-version 330)
                            (section :vma #xF8007162 :name :code (:label b) (halt)))")))
         (fep-octets
           (nth-value 1 (assemble-string
                         "(module :arch :ivory-rev4 :format :ifep-fep
                            :meta (:magic-data #x00410040 :build-id #x12345678 :digest #x9ABCDEF0)
                            (section :vma #xF800C100 :name :extent-0 :meta (:start-page 1)
                              (entry-rest-not-accepted 2 2) (halt)))")))
         (flod-octets
           (nth-value 1 (assemble-string
                         "(module :arch :ivory-rev4 :format :ifep-flod
                            :meta (:version 1 :kernel-uid \"deadbeef01234567\"
                                   :commands ((:name \"Diag\" :doc \"Test\" :entry #xF8001100)))
                            (section :vma #xF8001100 :name :overlay-0 (halt)))")))
         (ibin-octets
           (nth-value 1 (assemble-string
                         "(module :arch :ivory-rev4 :format :ibin-fasl
                            (section :vma 0 :name :f0 :meta (:fdefine (:sym \"USER\" \"INSPECT-ME\"))
                              (entry-rest-not-accepted 2 2) (push (imm 1)) (return-single :tos)))")))
         (raw-octets
           (nth-value 1 (assemble-string
                         "(module :arch :ivory-rev4 :format :raw-words
                            (section :vma #xF8000000 :name :code (no-op) (halt)))"))))
    ;; Auto-detection from octets
    (assert-equal :ifep-prom (ivasm.formats:detect-format-from-octets prom-octets) "detect .prom")
    (assert-equal :ifep-fep  (ivasm.formats:detect-format-from-octets fep-octets)  "detect .fep")
    (assert-equal :ifep-flod (ivasm.formats:detect-format-from-octets flod-octets) "detect .flod")
    (assert-equal :ibin-fasl (ivasm.formats:detect-format-from-octets ibin-octets) "detect .ibin")
    (assert-equal :raw-words (ivasm.formats:detect-format-from-octets raw-octets)  "detect :raw-words")

    ;; inspect-container on octet vectors with stream=NIL -> (values report meta-plist)
    (multiple-value-bind (rep meta) (ivasm.formats:inspect-container prom-octets nil)
      (assert-true (search "ifep-prom" (string-downcase rep)) "prom report text")
      (assert-equal :ifep-prom (getf meta :format) "prom meta :format"))
    (multiple-value-bind (rep meta) (ivasm.formats:inspect-container fep-octets nil)
      (assert-true (search "ifep-fep" (string-downcase rep)) "fep report text")
      (assert-equal :ifep-fep (getf meta :format) "fep meta :format"))
    (multiple-value-bind (rep meta) (ivasm.formats:inspect-container flod-octets nil)
      (assert-true (search "ifep-flod" (string-downcase rep)) "flod report text")
      (assert-equal :ifep-flod (getf meta :format) "flod meta :format"))
    (multiple-value-bind (rep meta) (ivasm.formats:inspect-container ibin-octets nil)
      (assert-true (search "INSPECT-ME" rep) "ibin report includes function name")
      (assert-true (search "Total instructions" rep) "ibin report includes instruction total")
      (assert-equal :ibin-fasl (getf meta :format) "ibin meta :format")
      (assert-equal 5 (getf meta :version) "ibin meta :version")
      (assert-equal 1 (getf meta :functions) "ibin meta :functions")
      (assert-equal 2 (getf meta :instructions) "ibin meta :instructions"))
    (multiple-value-bind (rep meta) (ivasm.formats:inspect-container raw-octets nil)
      (assert-true (search "raw-words" (string-downcase rep)) "raw-words report text")
      (assert-equal :raw-words (getf meta :format) "raw-words meta :format"))

    ;; Legacy 3-arg call compatibility & format-keyword dispatch & ivasm.cli alias
    (let ((legacy (with-output-to-string (s)
                    (ivasm.formats:inspect-container (find-format :ibin-fasl) ibin-octets s))))
      (assert-true (search "INSPECT-ME" legacy) "legacy 3-arg inspect-container works"))
    (multiple-value-bind (rep-kw meta-kw) (ivasm.cli:inspect-container :ibin-fasl ibin-octets nil)
      (assert-true (search "INSPECT-ME" rep-kw) "ivasm.cli:inspect-container keyword dispatch")
      (assert-equal 1 (getf meta-kw :functions) "ivasm.cli meta :functions"))

    ;; Pathname/string dispatch on temporary .ibin and .sync.~1~ files (magic detection ignores suffix!)
    (let ((tmp-ibin "/tmp/ivasm_test_inspect.ibin")
          (tmp-sync "/tmp/ivasm_test_inspect.sync.~1~")
          (tmp-prom "/tmp/ivasm_test_inspect.prom")
          (tmp-fep  "/tmp/ivasm_test_inspect.fep")
          (tmp-flod "/tmp/ivasm_test_inspect.flod"))
      (unwind-protect
           (progn
             (write-file-octets tmp-ibin ibin-octets)
             (write-file-octets tmp-sync ibin-octets)
             (write-file-octets tmp-prom prom-octets)
             (write-file-octets tmp-fep  fep-octets)
             (write-file-octets tmp-flod flod-octets)
             (dolist (pair (list (cons tmp-ibin :ibin-fasl)
                                 (cons tmp-sync :ibin-fasl)
                                 (cons tmp-prom :ifep-prom)
                                 (cons tmp-fep  :ifep-fep)
                                 (cons tmp-flod :ifep-flod)))
               (multiple-value-bind (rep meta) (ivasm.formats:inspect-container (car pair) nil)
                 (assert-true (> (length rep) 10) (format nil "non-empty report for ~A" (car pair)))
                 (assert-equal (cdr pair) (getf meta :format)
                               (format nil "file inspect format for ~A" (car pair)))))
             ;; Also verify pathname object (not just string) via ivasm.cli alias
             (multiple-value-bind (rep meta) (ivasm.cli:inspect-container (pathname tmp-sync) nil)
               (assert-true (search "INSPECT-ME" rep) "pathname .sync.~1~ inspect")
               (assert-equal :ibin-fasl (getf meta :format) "pathname .sync.~1~ format")))
        (dolist (p (list tmp-ibin tmp-sync tmp-prom tmp-fep tmp-flod))
          (when (probe-file p) (ignore-errors (delete-file p))))))))

(deftest test-vlod-and-ilod-roundtrip-and-inspect
  ;; 1. Synthetic OpenGenera .VLOD (VLM V2) write -> detect -> inspect -> read-range -> disasm -> reassemble
  (let ((src "(module :arch :ivory-vlm :format :vlod
                      :meta (:sysout-generation 1 :timestamp1 #x11223344 :timestamp2 #x55667788
                             :parent-timestamp1 #xAABBCCDD :parent-timestamp2 #xEEFF0011)
                (section :vma #x08010000 :name :code
                  (double-float-op (imm 2))
                  (coprocessor-write :wait-for-event)
                  (word :cdr :jump :dtp :native-instruction :data #xA4290008)))"))
    (multiple-value-bind (mod vlod-octets) (assemble-string src)
      (declare (ignore mod))
      (assert-equal :vlod (detect-format-from-octets vlod-octets) "auto-detect :vlod")
      (multiple-value-bind (rep meta) (ivasm.formats:inspect-container vlod-octets nil)
        (assert-true (search "OpenGenera VLM World v2" rep) "vlod inspect header")
        (assert-true (search "incremental world / IDS" rep) "vlod inspect IDS generation")
        (assert-true (search "#x11223344:55667788" rep) "vlod inspect World UID")
        (assert-true (search "#xAABBCCDD:EEFF0011" rep) "vlod inspect Parent World UID")
        (assert-equal :vlod (getf meta :format) "vlod meta :format")
        (assert-equal 2 (getf meta :version) "vlod meta :version")
        (assert-equal 1 (getf meta :wired-entries) "vlod meta :wired-entries")
        (assert-equal 2 (getf meta :total-words) "vlod meta :total-words"))
      (let* ((info (parse-world-lod vlod-octets))
             (dis-mod (disassemble-container vlod-octets :format :vlod :arch :ivory-vlm))
             (dis-src (disassemble-to-string dis-mod)))
        (assert-equal :vlod (world-lod-info-kind info) "parse-world-lod kind")
        (assert-true (search "double-float-op" dis-src) "vlod disasm decodes double-float-op")
        (assert-true (search ":dtp :native-instruction" dis-src) "vlod disasm decodes :native-instruction")
        (multiple-value-bind (words mapped) (world-lod-read-range vlod-octets info #x08010000 2)
          (assert-equal 2 mapped "world-lod-read-range mapped count")
          (assert-equal #o41 (ivory-word-dtp (aref words 1)) "world-lod-read-range word 1 DTP"))
        (multiple-value-bind (mod2 rebuilt) (assemble-string dis-src)
          (declare (ignore mod2))
          (assert-true (octets-equal-p vlod-octets rebuilt) "vlod 0-diff round-trip")))))
  ;; 2. Synthetic Ivory .ILOD write -> detect -> inspect -> round-trip
  (let ((src "(module :arch :ivory-rev4 :format :ilod
                (section :vma #xF8007162 :name :code
                  (push (imm 7))
                  (return-single :tos)))"))
    (multiple-value-bind (mod ilod-octets) (assemble-string src)
      (declare (ignore mod))
      (assert-equal :ilod (detect-format-from-octets ilod-octets) "auto-detect :ilod (not :ifep-fep!)")
      (multiple-value-bind (rep meta) (ivasm.formats:inspect-container ilod-octets nil)
        (assert-true (search "Symbolics Ivory World" rep) "ilod inspect header")
        (assert-equal :ilod (getf meta :format) "ilod meta :format")
        (assert-equal 1 (getf meta :total-words) "ilod meta :total-words"))
      (let* ((dis-mod (disassemble-container ilod-octets :format :ilod))
             (dis-src (disassemble-to-string dis-mod)))
        (multiple-value-bind (mod2 rebuilt) (assemble-string dis-src)
          (declare (ignore mod2))
          (assert-true (octets-equal-p ilod-octets rebuilt) "ilod 0-diff round-trip"))))))
