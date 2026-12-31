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
    (assert-equal "  (avp-word #xDEADBEEF) ; #x0004 cjpp #xEEF             ; ctrl=#xDEAD"
                  (arch-format-word avp #xDEADBEEF 4))
    (assert-equal "  (avp-word #x9DBCE000) ; #x0000 cont                   ; ctrl=#x9DBC"
                  (arch-format-word avp #x9DBCE000 0))
    (assert-equal "  (avp-word #x9DBCC00B) ; #x0001 ldct #x00B (11)        ; ctrl=#x9DBC"
                  (arch-format-word avp #x9DBCC00B 1))
    (assert-equal "  (avp-word #x9DBC9002) ; #x0002 rpct #x002             ; ctrl=#x9DBC"
                  (arch-format-word avp #x9DBC9002 2))))

(deftest test-disasm-branch-target-annotations
  ;; Test decode-branch-target and inline branch annotations for conditional,
  ;; unconditional, and loop branches across both even/odd slots and zero/non-zero base-vma.
  (let* ((br-false-hw (encode-halfword '(branch-false (rel 6)) 2 nil))
         (br-uncond-hw (encode-halfword '(branch (rel -4)) 2 t))
         (loop-hw (encode-halfword '(loop-decrement-tos (rel -3)) 5 nil))
         (br-true-hw (encode-halfword '(branch-true (rel 5)) 5 t))
         (w-zero (make-packed-word +cdr-next+ br-false-hw br-uncond-hw))
         (w-loop (make-packed-word +cdr-next+ loop-hw br-true-hw)))
    ;; decode-branch-target exact values
    (multiple-value-bind (tvma todd delta tgt-hw rel-word)
        (decode-branch-target 2 nil (ldb (byte 10 0) br-false-hw) 0)
      (assert-equal 5 tvma "branch-false target VMA")
      (assert-equal nil todd "branch-false target even")
      (assert-equal 6 delta "branch-false delta")
      (assert-equal 10 tgt-hw "branch-false target hw")
      (assert-equal 5 rel-word "branch-false rel-word"))
    (multiple-value-bind (tvma todd delta tgt-hw rel-word)
        (decode-branch-target 5 nil (ldb (byte 10 0) loop-hw) 0)
      (assert-equal 3 tvma "loop-decrement-tos backward target VMA")
      (assert-equal t todd "loop-decrement-tos target odd")
      (assert-equal -3 delta "loop-decrement-tos delta")
      (assert-equal 7 tgt-hw "loop-decrement-tos target hw")
      (assert-equal 3 rel-word "loop-decrement-tos rel-word"))
    ;; Default format-word-canonical (no :annotate) emits NO branch arrow comment (golden-C compat)
    (let ((plain (format-word-canonical 2 w-zero)))
      (assert-true (null (search "->" plain)) "default format-word-canonical omits branch comment"))
    ;; Annotated with base-vma = 0 emits -> @+0x..:E/:O and hw offset
    (let ((ann0 (format-word-canonical 2 w-zero :annotate t :index 2 :base-vma 0))
          (ann-loop (format-word-canonical 5 w-loop :annotate t :index 5 :base-vma 0)))
      (assert-true (search "E: -> @+0x05:E (hw 0x0A, +6hw)" ann0)
                   "even branch-false zero-base annotation")
      (assert-true (search "O: -> @+0x00:O (hw 0x01, -4hw)" ann0)
                   "odd unconditional branch zero-base annotation")
      (assert-true (search "E: -> @+0x03:O (hw 0x07, -3hw)" ann-loop)
                   "even loop-decrement-tos zero-base annotation")
      (assert-true (search "O: -> @+0x08:E (hw 0x10, +5hw)" ann-loop)
                   "odd branch-true zero-base annotation"))
    ;; Annotated with non-zero base-vma + label context
    (let* ((base #xF8007160)
           (vma (+ base 2))
           (br-hi (encode-halfword '(branch-false (rel 4)) vma nil))
           (noop-hw (encode-halfword '(no-op) vma t))
           (w-hi (make-packed-word +cdr-next+ br-hi noop-hw))
           (ctx (make-disasm-context :base-vma base
                                     :labels (list (cons (cons (+ base 4) :even) "DONE")))))
      (let ((ann-hi (format-word-canonical vma w-hi :context ctx :index 2 :base-vma base)))
        (assert-true (search "-> PC #xF8007164:E (@+0x04:E, +4hw) DONE" ann-hi)
                     "non-zero base-vma branch target + label annotation")))))

(deftest test-disasm-byte-spec-and-special-regs
  ;; Verify LDB/DPB/P-LDB/P-DPB byte-spec decoding + internal-reg + finish-call + memory-read
  (let* ((ldb-hw (encode-halfword '(ldb (byte 4 5)) 0 nil))
         (dpb-hw (encode-halfword '(dpb (byte 8 16)) 0 t))
         (pldb-hw (encode-halfword '(p-ldb (byte 1 31)) 1 nil))
         (pdpb-hw (encode-halfword '(p-dpb (byte 16 0)) 1 t))
         (w-byte1 (make-packed-word +cdr-next+ ldb-hw dpb-hw))
         (w-byte2 (make-packed-word +cdr-next+ pldb-hw pdpb-hw))
         (rd-reg-hw (encode-halfword '(read-internal-register :bar-0) 2 nil))
         (wr-reg-hw (encode-halfword '(write-internal-register :control-register) 2 t))
         (w-reg (make-packed-word +cdr-next+ rd-reg-hw wr-reg-hw))
         (ret-hw (encode-halfword '(return-single :tos) 3 nil))
         (fc-hw (encode-halfword '(finish-call-n :value 3) 3 t))
         (w-ret-fc (make-packed-word +cdr-next+ ret-hw fc-hw))
         (mread-hw (encode-halfword '(memory-read (imm #x2C0)) 4 nil)) ; cycle 11 = RAW-READ
         (noop-hw (encode-halfword '(no-op) 4 t))
         (w-mem (make-packed-word +cdr-next+ mread-hw noop-hw)))
    ;; Direct decoder checks
    (multiple-value-bind (sz pos) (decode-byte-spec #o170 (ldb (byte 10 0) ldb-hw))
      (assert-equal 4 sz "decode-byte-spec ldb size")
      (assert-equal 5 pos "decode-byte-spec ldb pos"))
    (multiple-value-bind (sz pos) (decode-byte-spec #o370 (ldb (byte 10 0) dpb-hw))
      (assert-equal 8 sz "decode-byte-spec dpb size")
      (assert-equal 16 pos "decode-byte-spec dpb pos"))
    (multiple-value-bind (disp nargs raw-count apply-p tos-p)
        (decode-finish-call #o134 (ldb (byte 10 0) fc-hw))
      (assert-equal :value disp "decode-finish-call disp")
      (assert-equal 3 nargs "decode-finish-call nargs")
      (assert-equal 4 raw-count "decode-finish-call raw-count")
      (assert-equal nil apply-p "decode-finish-call apply-p")
      (assert-equal nil tos-p "decode-finish-call tos-p"))
    (assert-equal :data-read (memory-cycle-name 0) "memory-cycle-name 0")
    (assert-equal :bind-read (memory-cycle-name 2) "memory-cycle-name 2")
    (assert-equal :raw-read (memory-cycle-name 11) "memory-cycle-name 11")
    ;; Inline annotations
    (let ((s1 (format-word-canonical 0 w-byte1 :annotate t))
          (s2 (format-word-canonical 1 w-byte2 :annotate t))
          (sr (format-word-canonical 2 w-reg :annotate t))
          (sf (format-word-canonical 3 w-ret-fc :annotate t))
          (sm (format-word-canonical 4 w-mem :annotate t)))
      (assert-true (search "(byte 4 5) <8:5>" s1) "ldb byte-spec comment")
      (assert-true (search "(byte 8 16) <23:16>" s1) "dpb byte-spec comment")
      (assert-true (search "(byte 1 31) <31:31>" s2) "p-ldb byte-spec comment")
      (assert-true (search "(byte 16 0) <15:0>" s2) "p-dpb byte-spec comment")
      (assert-true (search "reg=BAR-0" sr) "read-internal-register BAR-0 comment")
      (assert-true (search "reg=CONTROL-REGISTER" sr) "write-internal-register CONTROL-REGISTER comment")
      (assert-true (search "reg=TOS" sf) "return-single TOS comment")
      (assert-true (search "call(:value, 3 args)" sf) "finish-call-n comment")
      (assert-true (search "mem=RAW-READ" sm) "memory-read cycle comment"))))

(deftest test-disasm-context-hooks-and-entry-word
  ;; Verify entry-word decoding, disasm-context (constants, open-coded, locals FP/LP,
  ;; ivars, lexvars, custom annotator), disassemble-words, format-disassembly,
  ;; :annotate nil override, custom :indent, and annotated round-trip re-assembly.
  (let* ((w-entry-rest (make-packed-word +cdr-jump+
                                         (logior (ash #o176 10) 3) ; min-frame=3 (1 arg), rest accepted
                                         5))                       ; max-frame=5 (3 args)
         (einfo (decode-entry-word w-entry-rest))
         (w-push-fp-lp (make-packed-word +cdr-next+
                                         (encode-halfword '(push (fp 2)) 1 nil)
                                         (encode-halfword '(push (lp 1)) 1 t)))
         (w-ivar-imm (make-packed-word +cdr-next+
                                       (encode-halfword '(push-instance-variable (imm 4)) 2 nil)
                                       (encode-halfword '(push (imm 42)) 2 t)))
         (w-const (make-ivory-word +cdr-jump+ #o10 #x00001234))
         (words (vector w-entry-rest w-push-fp-lp w-ivar-imm w-const))
         (ctx (make-disasm-context
               :base-vma 0
               :n-instructions 4
               :fn-name "SAMPLE-FN"
               :arglist "(X &OPTIONAL Y Z &REST MORE)"
               :locals '(((:fp . 2) . "X") ((:lp . 1) . "TMP"))
               :ivars '((4 . "BOARD-BASE"))
               :open-coded-constants '((42 . "+MAGIC-42+"))
               :constants '((3 . "const=+ADDR-1234+ (4660)"))
               :annotator (lambda (word vma idx &key slot halfword attr context)
                            (declare (ignore word vma halfword attr context))
                            (when (and (= idx 3) (eq slot :fullword))
                              "custom-hook-hit"))
               :annotate-p t
               :indent "  ")))
    ;; Verify decode-entry-word plist
    (assert-true (consp einfo) "decode-entry-word returned plist")
    (assert-equal t (getf einfo :rest-p) "entry &rest accepted")
    (assert-equal 1 (getf einfo :min-args) "entry min-args = 3 - 2")
    (assert-equal 3 (getf einfo :max-args) "entry max-args = 5 - 2")
    ;; Verify format-disassembly with header & context
    (let ((text (format-disassembly words nil :context ctx :header "; --- Disassembly of SAMPLE-FN ---")))
      (assert-true (search "; --- Disassembly of SAMPLE-FN ---" text) "header emitted")
      (assert-true (search "entry min=1 max=3 &rest; arglist=(X &OPTIONAL Y Z &REST MORE)" text)
                   "entry-word + arglist annotation")
      (assert-true (search "fp|2=X" text) "FP local variable annotation")
      (assert-true (search "lp|1=TMP" text) "LP local variable annotation")
      (assert-true (search "ivar=BOARD-BASE" text) "instance variable annotation")
      (assert-true (search "const=+MAGIC-42+" text) "open-coded constant annotation")
      (assert-true (search "const=+ADDR-1234+ (4660); custom-hook-hit" text)
                   "constant pool + custom annotator hook"))
    ;; Verify :annotate nil suppresses annotations even with :context supplied
    (let ((raw-lines (disassemble-words words :context ctx :annotate nil :indent "")))
      (assert-equal 4 (length raw-lines) "4 lines decoded")
      (assert-true (char= (char (first raw-lines) 0) #\() "indent=\"\" starts at col 0")
      (dolist (ln raw-lines)
        (assert-true (null (search "entry min=" ln)) ":annotate nil omits entry note")
        (assert-true (null (search "fp|2=X" ln)) ":annotate nil omits local note")
        (assert-true (null (search "ivar=BOARD-BASE" ln)) ":annotate nil omits ivar note")
        (assert-true (null (search "custom-hook-hit" ln)) ":annotate nil omits custom hook")))
    ;; Verify annotated disassemble-to-string still re-assembles bit-identically!
    (let* ((mod (make-ir-module :arch :ivory-rev4 :format :raw-words
                                :sections (list (make-ir-section :name :code :vma #xF8007160 :words words))))
           (annotated-src (disassemble-to-string mod :context ctx :annotate t)))
      (assert-true (search "fp|2=X" annotated-src) "disassemble-to-string includes annotations")
      (multiple-value-bind (mod2 octets) (assemble-string annotated-src)
        (declare (ignore octets))
        (let ((rebuilt (ir-section-words (first (ir-module-sections mod2)))))
          (assert-equal (length words) (length rebuilt) "re-assembled word count")
          (dotimes (i (length words))
            (assert-equal (aref words i) (aref rebuilt i)
                          (format nil "annotated round-trip word ~D" i))))))))

(deftest test-immediate-signedness-sync
  ;; Verify all 10 synced opcodes match Ivory hardware bit-6 immediate signedness:
  ;; 7 unsigned (0..255) and 3 signed (-128..127).
  (dolist (pair '((push . #o100)
                  (push-address-sp-relative . #o102)
                  (unary-minus . #o114)
                  (add . #o300)
                  (sub . #o301)
                  (32-bit-plus . #o302)
                  (32-bit-difference . #o303)))
    (let* ((sym (car pair))
           (op  (cdr pair))
           (hw  (encode-halfword (list sym '(imm 200)) #xF8001000 nil))
           (exp (logior (ash op 10) #x300 200))
           (txt (format-halfword-canonical #xF8001000 nil hw)))
      (assert-equal exp hw (format nil "~A (imm 200) encoding" sym))
      (assert-equal (format nil "(~(~A~) (imm 200))" sym) txt
                    (format nil "~A (imm 200) format" sym))))
  (dolist (pair '((rot . #o220)
                  (lsh . #o221)
                  (lshc-bignum-step . #o223)))
    (let* ((sym (car pair))
           (op  (cdr pair))
           (hw  (encode-halfword (list sym '(imm -1)) #xF8001000 nil))
           (exp (logior (ash op 10) #x300 #xFF))
           (txt (format-halfword-canonical #xF8001000 nil hw)))
      (assert-equal exp hw (format nil "~A (imm -1) encoding" sym))
      (assert-equal (format nil "(~(~A~) (imm -1))" sym) txt
                    (format nil "~A (imm -1) format" sym)))))

(deftest test-ivory-vlm-isa-and-alpha-axp
  ;; 1. Architecture registration & aliases
  (let ((vlm (find-architecture :ivory-vlm)))
    (assert-equal :ivory-vlm (arch-name vlm) ":ivory-vlm arch-name")
    (assert-true (eq vlm (find-architecture :ivory-rev5)) ":ivory-rev5 alias")
    (assert-true (eq vlm (find-architecture :opengenera)) ":opengenera alias"))
  ;; 2. double-float-op (#o016), VLM coprocessor registers, and DTP #o41 :native-instruction
  (let ((src "(module :arch :ivory-vlm :format :raw-words
                (section :vma #x08001000 :name :code
                  (double-float-op (imm 0))
                  (coprocessor-write :wait-for-event)
                  (coprocessor-read :calendar-clock)
                  (no-op)
                  (word :cdr :jump :dtp :native-instruction :data #xA4290008)))"))
    (multiple-value-bind (mod octets) (assemble-string src)
      (let* ((words (ir-section-words (first (ir-module-sections mod))))
             (w0 (aref words 0))
             (w1 (aref words 1))
             (w2 (aref words 2)))
        (assert-equal 15 (length octets) "3 words = 15 bytes")
        ;; w0: even = double-float-op (imm 0), odd = coprocessor-write #x289
        (assert-equal (logior (ash #o016 10) #x300) (ivory-word-even-hw w0) "double-float-op encoding")
        (assert-equal (logior (ash #o157 10) #x289) (ivory-word-odd-hw w0) "coprocessor-write :wait-for-event")
        ;; w1: even = coprocessor-read #x283
        (assert-equal (logior (ash #o156 10) #x283) (ivory-word-even-hw w1) "coprocessor-read :calendar-clock")
        ;; w2: DTP #o41 :native-instruction (Alpha AXP ldq r1, 8(r9))
        (assert-equal #o41 (ivory-word-dtp w2) "DTP-NATIVE-INSTRUCTION = #o41")
        (assert-equal #xA4290008 (ivory-word-data w2) "Alpha AXP ldq payload")
        ;; Disassembly under :ivory-vlm emits double-float-op, :native-instruction, and annotations
        (let ((dis (disassemble-to-string mod :annotate t)))
          (assert-true (search "(double-float-op (imm 0))" dis) "VLM disasm emits double-float-op")
          (assert-true (search "dfop=ADD" dis) "VLM disasm annotates dfop=ADD")
          (assert-true (search "coproc=WAIT-FOR-EVENT" dis) "VLM disasm annotates WAIT-FOR-EVENT")
          (assert-true (search "coproc=CALENDAR-CLOCK" dis) "VLM disasm annotates CALENDAR-CLOCK")
          (assert-true (search ":dtp :native-instruction" dis) "VLM disasm uses :native-instruction")
          (assert-true (search "AXP: ldq r1, 8(r9)" dis) "VLM disasm decodes Alpha AXP ldq")
          ;; Round-trip reassembly of VLM disassembly
          (multiple-value-bind (mod2 octets2) (assemble-string dis)
            (declare (ignore mod2))
            (assert-true (octets-equal-p octets octets2) "VLM round-trip 0-diff")))
        ;; Under :ivory-rev4, #o016 stays spare-op-0o016 and #o41 stays :spare-immediate-1
        (let ((rev4-line (format-word-canonical #x08001000 w0))
              (rev4-dtp  (format-word-canonical #x08001002 w2)))
          (assert-true (search "spare-op-0o016" rev4-line) "Rev 4 keeps #o016 as spare-op-0o016")
          (assert-true (search ":dtp :spare-immediate-1" rev4-dtp) "Rev 4 keeps #o41 as :spare-immediate-1")))))
  ;; 3. Direct Alpha AXP instruction decoder spot-checks
  (assert-equal "nop" (decode-alpha-axp-instruction #x47FF041F) "AXP nop")
  (assert-equal "lda sp, -16(sp)" (decode-alpha-axp-instruction #x23DEFFF0) "AXP lda sp,-16(sp)")
  (assert-equal "addq r1, r2, r3" (decode-alpha-axp-instruction #x40220403) "AXP addq")
  (assert-equal "ret zero, (ra), #x1" (decode-alpha-axp-instruction #x6BFA8001) "AXP ret"))
