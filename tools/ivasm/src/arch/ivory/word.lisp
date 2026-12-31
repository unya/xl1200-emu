;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: IVASM.IVORY; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; arch/ivory/word.lisp — 40-bit Ivory word helpers, CDR/DTP & internal-reg tables.

(in-package "IVASM.IVORY")

(define-constant +cdr-next+   0)
(define-constant +cdr-nil+    1)
(define-constant +cdr-normal+ 2)
(define-constant +cdr-jump+   3)

(define-constant +cdr-keywords+ #(:next :nil :normal :jump))

(defun cdr-keyword (cdr)
  (svref +cdr-keywords+ (logand cdr 3)))

(defun keyword-to-cdr (kw)
  (cond
    ((integerp kw) (logand kw 3))
    ((or (eq kw :next)   (and (symbolp kw) (string-equal (symbol-name kw) "NEXT")))   0)
    ((or (eq kw :nil)    (and (symbolp kw) (string-equal (symbol-name kw) "NIL")))    1)
    ((or (eq kw :normal) (and (symbolp kw) (string-equal (symbol-name kw) "NORMAL"))) 2)
    ((or (eq kw :jump)   (and (symbolp kw) (string-equal (symbol-name kw) "JUMP")))   3)
    (t (error "Invalid CDR code designator: ~S" kw))))

(define-constant +dtp-keywords+
  #(:null
    :monitor-forward
    :header-p
    :header-i
    :external-value-cell-pointer
    :one-q-forward
    :header-forward
    :element-forward
    :fixnum
    :small-ratio
    :single-float
    :double-float
    :bignum
    :big-ratio
    :complex
    :spare-number
    :instance
    :list-instance
    :array-instance
    :string-instance
    :nil
    :list
    :array
    :string
    :symbol
    :locative
    :lexical-closure
    :dynamic-closure
    :compiled-function
    :generic-function
    :spare-pointer-1
    :spare-pointer-2
    :physical-address
    :spare-immediate-1
    :bound-location
    :character
    :logic-variable
    :gc-forward
    :even-pc
    :odd-pc
    :call-compiled-even
    :call-compiled-odd
    :call-indirect
    :call-generic
    :call-compiled-even-prefetch
    :call-compiled-odd-prefetch
    :call-indirect-prefetch
    :call-generic-prefetch
    :packed-instruction-60
    :packed-instruction-61
    :packed-instruction-62
    :packed-instruction-63
    :packed-instruction-64
    :packed-instruction-65
    :packed-instruction-66
    :packed-instruction-67
    :packed-instruction-70
    :packed-instruction-71
    :packed-instruction-72
    :packed-instruction-73
    :packed-instruction-74
    :packed-instruction-75
    :packed-instruction-76
    :packed-instruction-77))

(defvar *dtp-by-name*
  (let ((ht (make-hash-table :test #'equal)))
    (dotimes (i 64)
      (setf (gethash (string-upcase (symbol-name (svref +dtp-keywords+ i))) ht) i))
    ;; OpenGenera / VLM Rev 5 alias for DTP #o41 (spare-immediate-1)
    (setf (gethash "NATIVE-INSTRUCTION" ht) #o41)
    ht))

(defun dtp-keyword (dtp)
  (svref +dtp-keywords+ (logand dtp #x3F)))

(defun keyword-to-dtp (kw)
  (cond
    ((integerp kw) (logand kw #x3F))
    ((symbolp kw)
     (let* ((name (string-upcase (symbol-name kw)))
            (trimmed (if (and (> (length name) 4) (string= name "DTP-" :end1 4))
                         (subseq name 4)
                         name))
            (found (gethash trimmed *dtp-by-name*)))
       (unless found
         (error "Unknown Ivory DTP tag: ~S" kw))
       found))
    (t (error "Invalid Ivory DTP designator: ~S" kw))))

(defun make-ivory-word (cdr dtp data)
  (logior (ash (logand cdr 3) 38)
          (ash (logand dtp #x3F) 32)
          (logand data #xFFFFFFFF)))

(defun ivory-word-cdr (w) (ldb (byte 2 38) w))
(defun ivory-word-dtp (w) (ldb (byte 6 32) w))
(defun ivory-word-data (w) (ldb (byte 32 0) w))

(defun ivory-word-packed-p (w)
  (= (logand (ivory-word-dtp w) #o60) #o60))

(defun ivory-word-call-starter-p (w)
  (= (logand (ivory-word-dtp w) #o70) #o50))

(defun ivory-word-even-hw (w) (ldb (byte 18 0) w))
(defun ivory-word-odd-hw (w) (ldb (byte 18 18) w))

(defun make-packed-word (cdr even-hw odd-hw)
  (logior (ash (logand cdr 3) 38)
          (ash 3 36) ; top_bits = 0b11 -> DTP #o60..#o77
          (ash (logand odd-hw #x3FFFF) 18)
          (logand even-hw #x3FFFF)))

(defun pack-word-5bytes (word vec)
  "Append 40-bit Ivory WORD in IFEP 5-byte LE format: [data<7:0>..data<31:24>, (cdr<<6)|dtp]."
  (let ((data (ivory-word-data word))
        (tag (logior (ash (ivory-word-cdr word) 6) (ivory-word-dtp word))))
    (vector-push-extend (ldb (byte 8 0) data) vec)
    (vector-push-extend (ldb (byte 8 8) data) vec)
    (vector-push-extend (ldb (byte 8 16) data) vec)
    (vector-push-extend (ldb (byte 8 24) data) vec)
    (vector-push-extend tag vec)
    vec))

(defun unpack-word-5bytes (octets offset)
  (let* ((data (u32-le-ref octets offset))
         (tag (aref octets (+ offset 4)))
         (cdr (ldb (byte 2 6) tag))
         (dtp (ldb (byte 6 0) tag)))
    (make-ivory-word cdr dtp data)))

(define-constant +internal-regs+
  '((#o0000 . :ea)
    (#o0001 . :fp)
    (#o0002 . :lp)
    (#o0003 . :sp)
    (#o0004 . :macro-sp)
    (#o0005 . :stack-cache-lower-bound)
    (#o0006 . :bar-0)
    (#o0206 . :bar-1)
    (#o0406 . :bar-2)
    (#o0606 . :bar-3)
    (#o0007 . :pht-hash-0)
    (#o0207 . :pht-hash-1)
    (#o0407 . :pht-hash-2)
    (#o0607 . :pht-hash-3)
    (#o0010 . :pc)
    (#o0011 . :d-pc)
    (#o0012 . :continuation)
    (#o0013 . :alu-and-rotate-control)
    (#o0014 . :control-register)
    (#o0015 . :cr-argument-size)
    (#o0016 . :ephemeral-oldspace)
    (#o0017 . :zone-oldspace)
    (#o0020 . :chip-revision)
    (#o0021 . :fp-coprocessor-present)
    (#o0022 . :microcode-return-address)
    (#o0023 . :preempt-register)
    (#o0024 . :icache-control)
    (#o0025 . :prefetcher-control)
    (#o0026 . :map-cache-control)
    (#o0027 . :memory-control)
    (#o0030 . :ecc-log)
    (#o0031 . :ecc-log-address)
    (#o0032 . :invalidate-map-0)
    (#o0232 . :invalidate-map-1)
    (#o0432 . :invalidate-map-2)
    (#o0632 . :invalidate-map-3)
    (#o0033 . :load-map-0)
    (#o0233 . :load-map-1)
    (#o0433 . :load-map-2)
    (#o0633 . :load-map-3)
    (#o0034 . :stack-cache-overflow-limit)
    (#o0035 . :ucode-rom-contents)
    (#o0036 . :loop-counter)
    (#o0037 . :address-mask)
    (#o0040 . :entry-maximum-arguments)
    (#o0041 . :lexical-variable)
    (#o0042 . :instruction)
    (#o0043 . :immediate)
    (#o0044 . :memory-data)
    (#o0045 . :data-pins)
    (#o0046 . :extension-register)
    (#o0047 . :microsecond-clock)
    (#o0050 . :array-header-length)
    (#o0052 . :load-matching-map-0)
    (#o0252 . :load-matching-map-1)
    (#o0452 . :load-matching-map-2)
    (#o0652 . :load-matching-map-3)
    (#o1000 . :tos)
    (#o1001 . :event-count)
    (#o1002 . :binding-stack-pointer)
    (#o1003 . :catch-block-list)
    (#o1004 . :control-stack-limit)
    (#o1005 . :control-stack-extra-limit)
    (#o1006 . :binding-stack-limit)
    (#o1007 . :pht-base)
    (#o1010 . :pht-mask)
    (#o1011 . :count-map-reloads)
    (#o1012 . :list-cache-area)
    (#o1013 . :list-cache-address)
    (#o1014 . :list-cache-length)
    (#o1015 . :structure-cache-area)
    (#o1016 . :structure-cache-address)
    (#o1017 . :structure-cache-length)
    (#o1020 . :dynamic-binding-cache-base)
    (#o1021 . :dynamic-binding-cache-mask)
    (#o1022 . :choice-pointer)
    (#o1023 . :structure-stack-choice-pointer)
    (#o1024 . :fep-mode-trap-vector-address)
    (#o1026 . :mapping-table-cache)
    (#o1027 . :mapping-table-length)
    (#o1030 . :stack-frame-maximum-size)
    (#o1031 . :stack-cache-dump-quantum)
    (#o1040 . :constant-nil)
    (#o1041 . :constant-t)))

(defvar *internal-reg-by-name*
  (let ((ht (make-hash-table :test #'equal)))
    (dolist (pair +internal-regs+ ht)
      (setf (gethash (string-upcase (symbol-name (cdr pair))) ht) (car pair)))))

(defvar *internal-reg-by-num*
  (let ((ht (make-hash-table :test #'eql)))
    (dolist (pair +internal-regs+ ht)
      (setf (gethash (car pair) ht) (cdr pair)))))

(defun lookup-internal-reg (designator)
  (cond
    ((integerp designator) designator)
    ((symbolp designator)
     (or (gethash (string-upcase (symbol-name designator)) *internal-reg-by-name*)
         (error "Unknown Ivory internal register: ~S" designator)))
    (t (error "Invalid Ivory internal register designator: ~S" designator))))

(defun internal-reg-name (num)
  (gethash num *internal-reg-by-num*))

(define-constant +memory-cycle-names+
  #(:data-read
    :data-write
    :bind-read
    :bind-write
    :bind-read-no-monitor
    :bind-write-no-monitor
    :header-read
    :structure-offset
    :scavenge
    :cdr-read
    :gc-copy
    :raw-read
    :raw-translate))

(defun memory-cycle-name (cycle)
  "Return keyword name for 4-bit Ivory memory cycle number (0..12), or NIL."
  (let ((c (logand cycle #xF)))
    (when (< c (length +memory-cycle-names+))
      (svref +memory-cycle-names+ c))))

;;; OpenGenera / VLM (Ivory Rev 5) Coprocessor Registers (#x202..#x28F)
(define-constant +vlm-coprocessor-regs+
  '((#x202 . :microsecond-clock)
    (#x208 . :host-interrupt)
    (#x240 . :vm-register-command)
    (#x241 . :vm-register-address)
    (#x242 . :vm-register-extent)
    (#x243 . :vm-register-attributes)
    (#x244 . :vm-register-destination)
    (#x245 . :vm-register-data)
    (#x246 . :vm-register-mask-low)
    (#x247 . :vm-register-mask-high)
    (#x248 . :vm-register-command-block)
    (#x280 . :stack-switch)
    (#x281 . :flush-stack-cache)
    (#x282 . :flush-id-caches)
    (#x283 . :calendar-clock)
    (#x284 . :flush-caches-for-vma)
    (#x285 . :flip-to-stack)
    (#x286 . :unwind-stack-for-restart-or-apply)
    (#x287 . :save-world)
    (#x288 . :console-input-available-p)
    (#x289 . :wait-for-event)
    (#x28A . :flush-hidden-array-registers)
    (#x28B . :console-io)
    (#x28C . :attach-disk-channel)
    (#x28D . :grow-disk-partition)
    (#x28E . :detach-disk-channel)
    (#x28F . :unix-crypt)))

(defvar *coprocessor-reg-by-name*
  (let ((ht (make-hash-table :test #'equal)))
    (dolist (pair +vlm-coprocessor-regs+ ht)
      (setf (gethash (string-upcase (symbol-name (cdr pair))) ht) (car pair)))))

(defvar *coprocessor-reg-by-num*
  (let ((ht (make-hash-table :test #'eql)))
    (dolist (pair +vlm-coprocessor-regs+ ht)
      (setf (gethash (car pair) ht) (cdr pair)))))

(defun lookup-coprocessor-reg (designator)
  (cond
    ((integerp designator) designator)
    ((symbolp designator)
     (or (gethash (string-upcase (symbol-name designator)) *coprocessor-reg-by-name*)
         (error "Unknown VLM coprocessor register: ~S" designator)))
    (t (error "Invalid coprocessor register designator: ~S" designator))))

(defun coprocessor-reg-name (num)
  (gethash (logand num #x3FF) *coprocessor-reg-by-num*))
