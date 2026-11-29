;;;; SPDX-License-Identifier: MIT
;;;; formats/ibin-fasl.lisp — Genera .ibin FASL parser, compiled-function extractor & emitter.
;;;;
;;;; From-scratch implementation documented from genera-original/sys.sct/l-bin/{defs.lisp,load.lisp}:
;;;;   - Stream of 16-bit LE command words:
;;;;       high 4 bits (0..#o12): immediate ops (NUMBER, TABLE-FETCH, STRING, LIST, LIST*,
;;;;         ARRAY, DEFCONST, DEFVAR, MAKE-INSTANCE, EMBEDDED-CONSTANT, INITIALIZE-LIST)
;;;;       high 4 bits = #xF: extended command ops (#o20..#o71 -> #xF010..#xF039)
;;;;   - Header: #xF013 (BIN-OP-FORMAT-VERSION) + #x0005 (*VERSION-NUMBER*)
;;;;   - EOF:    #xF011 (BIN-OP-EOF)
;;;;   - Compiled Ivory function: #xF036 (BIN-OP-I-COMPILED-FUNCTION = #o66):
;;;;       reads 3 values (total-size, suffix-size, name-and-storage), then
;;;;       (total-size - 2) instruction/suffix words encoded by 16-bit opcode-tag:
;;;;         <7:0> = 8-bit Ivory tag/CDR byte
;;;;         <8>   = TYPE-FROM-TAG
;;;;         <9>   = IMMEDIATE (next 2 x u16 LE form 32-bit data)
;;;;         <10>  = RELATIVE (add base-address)

(in-package #:ivasm.formats)

(defclass ibin-fasl-format (binary-format) ())

(defmethod format-name ((fmt ibin-fasl-format)) :ibin-fasl)

(defstruct ibin-reader
  octets
  (pos 0 :type integer)
  (len 0 :type integer)
  (table (make-array 256 :adjustable t :fill-pointer 0))
  (version 0 :type integer)
  (functions nil))

(defun ibin-eof-p (r)
  (>= (+ (ibin-reader-pos r) 1) (ibin-reader-len r)))

(defun ibin-read-u16 (r)
  (when (> (+ (ibin-reader-pos r) 2) (ibin-reader-len r))
    (error "Unexpected EOF in .ibin stream at byte ~D" (ibin-reader-pos r)))
  (let ((v (u16-le-ref (ibin-reader-octets r) (ibin-reader-pos r))))
    (incf (ibin-reader-pos r) 2)
    v))

(defun ibin-read-u32 (r)
  (let ((lo (ibin-read-u16 r))
        (hi (ibin-read-u16 r)))
    (logior lo (ash hi 16))))

(defun ibin-table-push (r val)
  (vector-push-extend val (ibin-reader-table r))
  val)

(defun ibin-table-get (r idx)
  (if (and (>= idx 0) (< idx (fill-pointer (ibin-reader-table r))))
      (aref (ibin-reader-table r) idx)
      (list :table-ref idx)))

(defun ibin-read-string-bytes (r nbytes)
  (let ((s (make-string nbytes))
        (i 0))
    (loop while (< i nbytes)
          do (let ((w (ibin-read-u16 r)))
               (setf (char s i) (code-char (ldb (byte 8 0) w)))
               (incf i)
               (when (< i nbytes)
                 (setf (char s i) (code-char (ldb (byte 8 8) w)))
                 (incf i))))
    s))

(defun ibin-next-value (r)
  "Decode one value/command from the 16-bit LE .ibin FASL stream."
  (when (ibin-eof-p r)
    (return-from ibin-next-value :eof))
  (let* ((cmd (ibin-read-u16 r))
         (hi (ldb (byte 4 12) cmd))
         (lo (ldb (byte 12 0) cmd)))
    (case hi
      ;; #o00 BIN-OP-NUMBER: lo = signed/unsigned small fixnum or byte count
      (0
       (cond
         ((= lo 0) 0)
         ((<= lo 16)
          ;; N 16-bit words (little-endian two's complement integer)
          (let ((acc 0))
            (dotimes (i lo)
              (setf acc (logior acc (ash (ibin-read-u16 r) (* i 16)))))
            (let ((bits (* lo 16)))
              (if (logbitp (1- bits) acc)
                  (- acc (ash 1 bits))
                  acc))))
         (t lo)))
      ;; #o01 BIN-OP-TABLE-FETCH
      (1 (ibin-table-get r lo))
      ;; #o02 BIN-OP-STRING
      (2 (ibin-read-string-bytes r lo))
      ;; #o03 BIN-OP-LIST
      (3 (loop repeat lo collect (ibin-next-value r)))
      ;; #o04 BIN-OP-LIST*
      (4 (let ((items (loop repeat lo collect (ibin-next-value r)))
               (tail (ibin-next-value r)))
           (nconc items (list :dot tail))))
      ;; #o05 BIN-OP-ARRAY
      (5 (let ((dims (ibin-next-value r))
               (etype (ibin-next-value r)))
           (list :array dims etype)))
      ;; #o06..#o10 DEFCONST / DEFVAR / MAKE-INSTANCE
      ((6 7 8)
       (list :op hi lo (ibin-next-value r)))
      ;; #o11 EMBEDDED-CONSTANT
      (9 (ibin-next-value r))
      ;; #o12 INITIALIZE-LIST
      (10 (loop repeat lo collect (ibin-next-value r)))
      ;; #xF BIN-OP-COMMAND-IMMEDIATE
      (#xF
       (case lo
         (#o21 :eof)                                      ; #xF011 BIN-OP-EOF
         (#o22 (list :file-attrs (ibin-next-value r)))    ; #xF012 BIN-OP-FILE-ATTRIBUTE-LIST
         (#o23 (let ((v (ibin-read-u16 r)))               ; #xF013 BIN-OP-FORMAT-VERSION
                 (setf (ibin-reader-version r) v)
                 (list :format-version v)))
         (#o24 (let ((v (ibin-next-value r)))             ; #xF014 BIN-OP-TABLE-STORE
                 (ibin-table-push r v)))
         (#o25 (ibin-next-value r))                       ; #xF015 BIN-OP-EVAL
         (#o26 (let ((pkg (ibin-next-value r))            ; #xF016 BIN-OP-INTERN
                     (name (ibin-next-value r)))
                 (let ((sym (list :sym pkg name)))
                   (ibin-table-push r sym))))
         (#o27 (let ((name (ibin-next-value r)))          ; #xF017 BIN-OP-UNINTERNED-SYMBOL
                 (ibin-table-push r (list :uninterned name))))
         (#o30 (let ((val (ibin-next-value r)))           ; #xF018 BIN-OP-KEYWORD
                 (ibin-table-push r (list :kw val))))
         (#o31 nil)                                       ; #xF019 BIN-OP-NIL
         (#o32 t)                                         ; #xF01A BIN-OP-T
         (#o33 (ibin-read-u16 r))                         ; #xF01B BIN-OP-SMALL-FIXNUM
         (#o34 (ibin-read-u32 r))                         ; #xF01C BIN-OP-FIXNUM
         (#o35 (list :char (ibin-read-u32 r)))            ; #xF01D BIN-OP-CHARACTER
         (#o36 (list :sfloat (ibin-read-u32 r)))          ; #xF01E BIN-OP-SINGLE-FLOAT
         (#o66                                            ; #xF036 BIN-OP-I-COMPILED-FUNCTION
          (let* ((total-size (ibin-next-value r))
                 (suffix-size (ibin-next-value r))
                 (name-storage (ibin-next-value r))
                 (nwords (if (and (integerp total-size) (>= total-size 2))
                             (- total-size 2)
                             0))
                 (words (make-array nwords)))
            (dotimes (i nwords)
              (let* ((otag (ibin-read-u16 r))
                     (tag8 (ldb (byte 8 0) otag))
                     (cdr (ldb (byte 2 6) tag8))
                     (dtp (ldb (byte 6 0) tag8))
                     (imm-p (logbitp 9 otag))
                     (data (if imm-p
                               (ibin-read-u32 r)
                               (let ((v (ibin-next-value r)))
                                 (if (integerp v) (logand v #xFFFFFFFF) 0)))))
                (setf (aref words i) (make-ivory-word cdr dtp data))))
            (let ((fn-rec (list :name name-storage
                                :total-size total-size
                                :suffix-size suffix-size
                                :words words)))
              (push fn-rec (ibin-reader-functions r))
              (ibin-table-push r fn-rec))))
         (otherwise
          (list :ext-cmd lo))))
      (otherwise
       (list :raw-cmd cmd)))))

(defun scan-ibin-compiled-functions-fallback (octets)
  "Safe fallback scanner that extracts BIN-OP-I-COMPILED-FUNCTION (#xF036) blocks
even when encountering unfamiliar Genera FASL sub-opcodes earlier in a complex .ibin file."
  (let ((len (length octets))
        (found nil)
        (idx 0))
    (loop while (<= (+ idx 2) len)
          do (let ((w (u16-le-ref octets idx)))
               (when (= w #xF036)
                 ;; Check if followed by plausible small immediate total-size (0x0001 + u16)
                 ;; and suffix-size
                 (handler-case
                     (let ((r (make-ibin-reader :octets octets :pos idx :len len)))
                       (let ((rec (ibin-next-value r)))
                         (when (and (listp rec) (getf rec :words)
                                    (> (length (getf rec :words)) 0)
                                    (< (length (getf rec :words)) 8192))
                           (push rec found)
                           (setf idx (ibin-reader-pos r)))))
                   (error () (incf idx 2))))
               (incf idx 2)))
    (nreverse found)))

(defun parse-ibin-fasl (octets)
  "Parse an .ibin FASL file, returning (values version functions)."
  (when (< (length octets) 4)
    (error ".ibin file too short (~D bytes)" (length octets)))
  (let ((hdr (u16-le-ref octets 0))
        (ver (u16-le-ref octets 2)))
    (unless (= hdr #xF013)
      (error "Invalid .ibin header #x~4,'0X (expected #xF013 BIN-OP-FORMAT-VERSION)" hdr))
    (let ((r (make-ibin-reader :octets octets :pos 0 :len (length octets)))
          (ok t))
      (handler-case
          (loop for steps from 0 below 200000
                for val = (if (ibin-eof-p r) :eof (ibin-next-value r))
                until (eq val :eof))
        (error () (setf ok nil)))
      (let ((fns (nreverse (ibin-reader-functions r))))
        (when (and (null fns) (not ok))
          (setf fns (scan-ibin-compiled-functions-fallback octets)))
        (values ver fns)))))

(defun emit-ibin-fasl (module)
  "Emit a minimal valid Genera .ibin v5 FASL stream containing compiled Ivory functions."
  (let ((out (make-octet-vector 256 :adjustable t :fill-pointer 0)))
    ;; #xF013 BIN-OP-FORMAT-VERSION + version 5
    (push-u16-le #xF013 out)
    (push-u16-le 5 out)
    ;; Emit each section as a BIN-OP-I-COMPILED-FUNCTION (#xF036)
    (dolist (sec (ir-module-sections module))
      (let* ((words (ir-section-words sec))
             (nwords (length words))
             (total-size (+ nwords 2))
             (suffix-size (or (getf (ir-section-meta sec) :suffix-size) 0))
             (sname (string (ir-section-name sec))))
        (push-u16-le #xF036 out)
        ;; total-size as #xF01B (BIN-OP-SMALL-FIXNUM) + u16
        (push-u16-le #xF01B out)
        (push-u16-le total-size out)
        ;; suffix-size
        (push-u16-le #xF01B out)
        (push-u16-le suffix-size out)
        ;; name as BIN-OP-STRING (#x2000 | len)
        (let ((nb (ascii-to-octets sname)))
          (push-u16-le (logior #x2000 (logand (length nb) #xFFF)) out)
          (loop for i from 0 below (length nb) by 2
                do (let ((b0 (aref nb i))
                         (b1 (if (< (1+ i) (length nb)) (aref nb (1+ i)) 0)))
                     (push-u16-le (logior b0 (ash b1 8)) out))))
        ;; Each 40-bit Ivory word as immediate opcode-tag (TYPE-FROM-TAG=#x100 | IMM=#x200 | tag8) + 2 x u16 LE
        (dotimes (i nwords)
          (let* ((w (aref words i))
                 (tag8 (logior (ash (ivory-word-cdr w) 6) (ivory-word-dtp w)))
                 (data (ivory-word-data w)))
            (push-u16-le (logior #x0300 tag8) out)
            (push-u16-le (ldb (byte 16 0) data) out)
            (push-u16-le (ldb (byte 16 16) data) out)))))
    ;; #xF011 BIN-OP-EOF
    (push-u16-le #xF011 out)
    out))

(defmethod read-container ((fmt ibin-fasl-format) octets &key (arch :ivory-rev4))
  (multiple-value-bind (ver fns) (parse-ibin-fasl octets)
    (let ((sections nil)
          (idx 0))
      (dolist (fn fns)
        (push (make-ir-section
               :name (intern (format nil "FN-~D" idx) :keyword)
               :vma 0
               :meta (list :fn-name (format nil "~S" (getf fn :name))
                           :total-size (getf fn :total-size)
                           :suffix-size (getf fn :suffix-size))
               :words (getf fn :words))
              sections)
        (incf idx))
      (make-ir-module
       :arch arch
       :format :ibin-fasl
       :meta (list :fasl-version ver :function-count (length fns))
       :sections (nreverse sections)))))

(defmethod write-container ((fmt ibin-fasl-format) module)
  (emit-ibin-fasl module))

(defmethod inspect-container ((fmt ibin-fasl-format) octets stream)
  (multiple-value-bind (ver fns) (parse-ibin-fasl octets)
    (format stream "Format             : :ibin-fasl (Genera Ivory FASL v~D)~%" ver)
    (format stream "Total bytes        : ~D~%" (length octets))
    (format stream "Compiled functions : ~D~%" (length fns))
    (loop for fn in fns
          for i from 0
          do (format stream "  [~D] name=~S total=~S suffix=~S words=~D~%"
                     i (getf fn :name) (getf fn :total-size)
                     (getf fn :suffix-size) (length (getf fn :words))))))

(register-format (make-instance 'ibin-fasl-format))
