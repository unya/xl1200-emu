;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: DOC-CONVERT.SAB; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; sab-reader.lisp — Complete binary reader for Symbolics Document Examiner (.sab) files.
;;;; Derived from genera-original/sys.sct/nsage/sab-file.lisp & install.lisp.

(in-package "DOC-CONVERT.SAB")

(defstruct sab-sym
  (kind :sage :type keyword)      ; :sage, :keyword, :pkg, :uninterned, :doc
  (package nil)                   ; string or nil
  (name "" :type string))

(defun sab-sym-name-upcase (sym)
  (cond
    ((sab-sym-p sym) (string-upcase (sab-sym-name sym)))
    ((symbolp sym) (string-upcase (symbol-name sym)))
    ((stringp sym) (string-upcase sym))
    (t (string-upcase (format nil "~A" sym)))))

(defstruct sab-fspec
  (text "" :type string))

(defstruct sab-envr
  name
  mods
  contents)

(defstruct sab-cmd
  name
  arg
  (simple-p nil :type boolean))

(defstruct sab-macro
  name
  args)

(defstruct sab-ref
  topic
  type
  unique-id       ; integer unique-index or string unique-id or nil
  view
  appearance
  booleans
  field)

(defstruct sab-pic
  type
  file-name
  name
  data            ; (unsigned-byte 8) vector or nil
  drawing-fn)     ; sab-sym or nil

(defstruct sab-record
  topic
  type
  fields          ; alist of (field-name-sym . value)
  index-fields    ; alist of (field-name-sym . value) from index entry
  source-file     ; pathname or string
  (body-loaded-p t :type boolean)
  (record-ordinal 0 :type fixnum)
  (sibling-records nil)) ; vector of sab-records from the same file for bulk lazy hydration

(defstruct sab-file
  path
  version
  attributes      ; alist of (key-sym . value)
  index           ; list of (topic type index-fields)
  records)        ; list of sab-record

(defparameter *index-only-fields*
  '("UNIQUE-ID" "UNIQUE-INDEX" "VERSION-NUMBER" "TOKENS" "CALLEE-LIST"
    "CALLEES" "LOCATION" "ONELINER" "SOURCE-TOPIC" "FLAGS"))

(declaim (ftype (function (t) t) ensure-sab-record-loaded))

(defun sab-record-field (rec name)
  "Look up field NAME (case-insensitive string) in REC's body fields, falling back to index fields.
Lazily hydrates the record body from disk if REC was loaded with :index-only t."
  (let ((target (string-upcase name)))
    ;; Fast path: check already-loaded body fields
    (let ((pair (find target (sab-record-fields rec)
                      :key (lambda (p) (sab-sym-name-upcase (car p)))
                      :test #'string=)))
      (when pair (return-from sab-record-field (cdr pair))))
    ;; Check index fields first for metadata fields so we avoid disk I/O during search/indexing
    (let ((ipair (find target (sab-record-index-fields rec)
                       :key (lambda (p) (sab-sym-name-upcase (car p)))
                       :test #'string=)))
      (when ipair (return-from sab-record-field (cdr ipair))))
    ;; If body wasn't loaded yet and this isn't an index-only metadata miss, hydrate from disk
    (when (and (not (sab-record-body-loaded-p rec))
               (not (member target *index-only-fields* :test #'string=)))
      (ensure-sab-record-loaded rec)
      (let ((pair (find target (sab-record-fields rec)
                        :key (lambda (p) (sab-sym-name-upcase (car p)))
                        :test #'string=)))
        (when pair (return-from sab-record-field (cdr pair)))))
    nil))

(defun sab-record-unique-id (rec)
  (let ((uid (sab-record-field rec "UNIQUE-ID")))
    (when (and (stringp uid) (plusp (length uid)))
      uid)))

(defun sab-record-unique-index (rec)
  (let ((idx (sab-record-field rec "UNIQUE-INDEX")))
    (when (integerp idx) idx)))

(defun sab-record-title (rec)
  "Return human-readable title string for REC."
  (let ((topic (sab-record-topic rec)))
    (cond
      ((stringp topic) topic)
      ((sab-fspec-p topic) (sab-fspec-text topic))
      ((sab-sym-p topic) (sab-sym-name topic))
      (t (format nil "~A" topic)))))

;;; Fast in-memory octet cursor
(defstruct (cursor (:constructor %make-cursor))
  (octets #() :type (simple-array (unsigned-byte 8) (*)))
  (pos 0 :type fixnum)
  (end 0 :type fixnum))

(defun make-cursor (octets &optional (start 0) (end (length octets)))
  (%make-cursor :octets octets :pos start :end end))

(declaim (inline c-u8 c-u16 c-u32))

(defun c-u8 (cur)
  (let ((p (cursor-pos cur)))
    (when (>= p (cursor-end cur))
      (error "Unexpected EOF in .sab stream at byte ~D" p))
    (setf (cursor-pos cur) (1+ p))
    (aref (cursor-octets cur) p)))

(defun c-u16 (cur)
  (let ((b0 (c-u8 cur))
        (b1 (c-u8 cur)))
    (logior b0 (ash b1 8))))

(defun c-u32 (cur)
  (let ((b0 (c-u8 cur))
        (b1 (c-u8 cur))
        (b2 (c-u8 cur))
        (b3 (c-u8 cur)))
    (logior b0 (ash b1 8) (ash b2 16) (ash b3 24))))

(defun c-read-string (cur len)
  (let* ((start (cursor-pos cur))
         (end (+ start len)))
    (when (> end (cursor-end cur))
      (error "Unexpected EOF reading ~D-byte string at ~D" len start))
    (setf (cursor-pos cur) end)
    (lispm-bytes->unicode-string (cursor-octets cur) start end)))

(defun c-read-temp-string (cur)
  (let ((code (c-u8 cur)))
    (case code
      (11 (c-read-string cur (c-u8 cur)))
      (12 (c-read-string cur (c-u32 cur)))
      (t (error "Expected string opcode (11 or 12), got ~D at ~D"
                code (1- (cursor-pos cur)))))))

(defstruct sab-state
  (syms (make-array 64 :adjustable t :fill-pointer 0))
  (bin-loader (make-bin-loader)))

(defun read-sab-thing (cur st &optional required-code)
  "Decode one tagged SAB value from CUR using per-object symbol/style table ST."
  (let ((code (c-u8 cur)))
    (when (and required-code (/= code required-code))
      (error "Expected SAB opcode ~D, got ~D at byte ~D"
             required-code code (1- (cursor-pos cur))))
    (case code
      ;; 0: =sab-code-record=
      (0
       (let* ((name (read-sab-thing cur st))
              (type (read-sab-thing cur st 1))
              (fields (read-sab-thing cur st 3)))
         (make-sab-record :topic name :type type :fields fields)))
      ;; 1: =sab-code-type-symbol=
      (1 (read-sab-thing cur st))
      ;; 2: =sab-code-function-spec=
      (2 (make-sab-fspec :text (c-read-temp-string cur)))
      ;; 3: =sab-code-field-alist=
      (3
       (loop repeat (c-u16 cur)
             collect (let ((fn (read-sab-thing cur st 4))
                           (val (read-sab-thing cur st)))
                       (cons fn val))))
      ;; 4: =sab-code-field-name=
      (4 (read-sab-thing cur st))
      ;; 5: =sab-code-envr=
      (5
       (let* ((name (read-sab-thing cur st 6))
              (mods (read-sab-thing cur st 7))
              (body (read-sab-thing cur st 9)))
         (make-sab-envr :name name :mods mods :contents body)))
      ;; 6: =sab-code-envr-name=
      (6 (read-sab-thing cur st))
      ;; 7: =sab-code-envr-mods=
      (7
       (loop repeat (c-u16 cur)
             collect (cons (read-sab-thing cur st 8)
                           (read-sab-thing cur st))))
      ;; 8: =sab-code-attribute-name=
      (8 (read-sab-thing cur st))
      ;; 9: =sab-code-contents-list=
      (9 (loop repeat (c-u16 cur) collect (read-sab-thing cur st)))
      ;; 10: =sab-code-fixnum=
      (10 (c-u32 cur))
      ;; 11: =sab-code-string=
      (11 (c-read-string cur (c-u8 cur)))
      ;; 12: =sab-code-long-string=
      (12 (c-read-string cur (c-u32 cur)))
      ;; 13: =sab-code-list=
      (13 (loop repeat (c-u16 cur) collect (read-sab-thing cur st)))
      ;; 14: =sab-code-symbol-ref=
      (14
       (let ((idx (c-u16 cur))
             (syms (sab-state-syms st)))
         (when (>= idx (length syms))
           (error "SAB symbol-ref ~D out of range (table size ~D) at byte ~D"
                  idx (length syms) (cursor-pos cur)))
         (aref syms idx)))
      ;; 15: =sab-code-uninterned-symbol-def=
      (15
       (let ((sym (make-sab-sym :kind :uninterned :name (c-read-temp-string cur))))
         (vector-push-extend sym (sab-state-syms st))
         sym))
      ;; 16: =sab-code-sage-pkg-symbol-def=
      (16
       (let ((sym (make-sab-sym :kind :sage :package "SAGE" :name (c-read-temp-string cur))))
         (vector-push-extend sym (sab-state-syms st))
         sym))
      ;; 17: =sab-code-pkg-symbol-def=
      (17
       (let* ((pkg (c-read-temp-string cur))
              (name (c-read-temp-string cur))
              (sym (make-sab-sym :kind :pkg :package pkg :name name)))
         (vector-push-extend sym (sab-state-syms st))
         sym))
      ;; 18: =sab-code-doc-pkg-symbol-def=
      (18
       (let ((sym (make-sab-sym :kind :doc :package "DOC" :name (c-read-temp-string cur))))
         (vector-push-extend sym (sab-state-syms st))
         sym))
      ;; 19: =sab-code-read-from-string=
      (19 (c-read-temp-string cur))
      ;; 20: =sab-code-simple-command=
      (20 (make-sab-cmd :name (read-sab-thing cur st 22) :arg nil :simple-p t))
      ;; 21: =sab-code-command=
      (21 (make-sab-cmd :name (read-sab-thing cur st 23)
                        :arg (read-sab-thing cur st)
                        :simple-p nil))
      ;; 22: =sab-code-simple-command-name=
      (22 (read-sab-thing cur st))
      ;; 23: =sab-code-command-name=
      (23 (read-sab-thing cur st))
      ;; 24: =sab-code-macro-call=
      (24 (make-sab-macro :name (read-sab-thing cur st 25)
                          :args (read-sab-thing cur st 26)))
      ;; 25: =sab-code-macro-name=
      (25 (read-sab-thing cur st))
      ;; 26: =sab-code-macro-arglist=
      (26 (read-sab-thing cur st))
      ;; 27: =sab-code-location-pair=
      (27 (cons (read-sab-thing cur st 10) (read-sab-thing cur st 10)))
      ;; 28: =sab-code-index=
      (28 (loop repeat (c-u32 cur) collect (read-sab-thing cur st 30)))
      ;; 29: =sab-code-callee-triple-list=
      (29
       (loop repeat (c-u16 cur)
             collect (list (read-sab-thing cur st)
                           (read-sab-thing cur st 1)
                           (read-sab-thing cur st))))
      ;; 30: =sab-code-index-item=
      (30
       (let* ((topic (read-sab-thing cur st))
              (type (read-sab-thing cur st 1))
              (fields (loop repeat (c-u16 cur)
                            collect (cons (read-sab-thing cur st 4)
                                          (read-sab-thing cur st)))))
         (list topic type fields)))
      ;; 31: =sab-code-file-attribute-alist=
      (31
       (let ((raw (read-sab-thing cur st)))
         (mapcar (lambda (pair)
                   (if (consp pair)
                       (cons (first pair) (second pair))
                       (cons pair nil)))
                 raw)))
      ;; 32: =sab-code-keyword-pkg-symbol-def=
      (32
       (let ((sym (make-sab-sym :kind :keyword :package "KEYWORD" :name (c-read-temp-string cur))))
         (vector-push-extend sym (sab-state-syms st))
         sym))
      ;; 33: =sab-code-reference=
      (33
       (make-sab-ref :topic (read-sab-thing cur st)
                     :type (read-sab-thing cur st 1)
                     :unique-id (read-sab-thing cur st)
                     :view (read-sab-thing cur st)
                     :appearance nil
                     :booleans nil
                     :field (read-sab-thing cur st)))
      ;; 34: =sab-code-fat-string=
      (34
       (bin-load-string (sab-state-bin-loader st)
                        (lambda () (c-u8 cur))))
      ;; 35: =sab-code-unique-id=
      (35 (read-sab-thing cur st))
      ;; 36: =sab-code-modification-history=
      (36 (read-sab-thing cur st))
      ;; 37: =sab-code-token-list=
      (37 (read-sab-thing cur st))
      ;; 38: =sab-code-file-attribute-string=
      (38 (c-read-temp-string cur))
      ;; 39: =sab-code-callee-4ple-list=
      (39
       (loop repeat (c-u16 cur)
             collect (list (read-sab-thing cur st)
                           (read-sab-thing cur st 1)
                           (read-sab-thing cur st)
                           (read-sab-thing cur st))))
      ;; 40: =sab-code-picture=
      (40
       (let* ((type (read-sab-thing cur st))
              (file-name (read-sab-thing cur st))
              (name (read-sab-thing cur st 11))
              (contents (read-sab-thing cur st)))
         (make-sab-pic :type type
                       :file-name file-name
                       :name name
                       :data (when (typep contents '(array (unsigned-byte 8) (*))) contents)
                       :drawing-fn (when (sab-sym-p contents) contents))))
      ;; 41: =sab-code-8-bit-array=
      (41
       (let* ((len (c-u32 cur))
              (start (cursor-pos cur))
              (end (+ start len)))
         (when (> end (cursor-end cur))
           (error "Unexpected EOF reading ~D-byte 8-bit array at ~D" len start))
         (setf (cursor-pos cur) end)
         (subseq (cursor-octets cur) start end)))
      ;; 42: =sab-code-example-record-marker=
      (42 (list :example-record-marker
                (read-sab-thing cur st)
                (read-sab-thing cur st)))
      ;; 43: =sab-code-extensible-reference=
      (43
       (make-sab-ref :topic (read-sab-thing cur st)
                     :type (read-sab-thing cur st 1)
                     :unique-id (read-sab-thing cur st)
                     :view (read-sab-thing cur st)
                     :appearance (read-sab-thing cur st)
                     :booleans nil
                     :field (read-sab-thing cur st)))
      ;; 44: =sab-code-extensible-reference-take-two=
      (44
       (make-sab-ref :topic (read-sab-thing cur st)
                     :type (read-sab-thing cur st 1)
                     :unique-id (read-sab-thing cur st)
                     :view (read-sab-thing cur st)
                     :appearance (read-sab-thing cur st)
                     :booleans (read-sab-thing cur st)
                     :field (read-sab-thing cur st)))
      ;; 45: =sab-code-character=
      (45 (read-sab-thing cur st))
      (t
       (error "Unknown SAB opcode ~D at byte ~D" code (1- (cursor-pos cur)))))))

(defun parse-sab-octets (octets &optional source-path index-only)
  "Parse an in-memory (unsigned-byte 8) vector containing a .sab file.
When INDEX-ONLY is true, only the file header and index table are decoded;
record bodies are hydrated lazily on first field access via ENSURE-SAB-RECORD-LOADED."
  (let ((cur (make-cursor octets)))
    (let ((magic (c-u32 cur))
          (version (c-u8 cur)))
      (unless (= magic 0)
        (error "Not a Symbolics .sab file (magic=0x~8,'0X): ~A" magic (or source-path "<octets>")))
      (unless (member version '(6 7))
        (error "Unsupported .sab format version ~D (expected 6 or 7): ~A"
               version (or source-path "<octets>")))
      (let* ((attrs (read-sab-thing cur (make-sab-state) 31))
             (ps-ptr (c-u32 cur))
             (idx-off (c-u32 cur))
             (body-start (cursor-pos cur)))
        (declare (ignore ps-ptr))
        (setf (cursor-pos cur) idx-off)
        (let ((full-index (read-sab-thing cur (make-sab-state) 28)))
          (if index-only
              (let* ((n (length full-index))
                     (sibs (make-array n :initial-element nil))
                     (recs '()))
                (loop for entry in full-index
                      for ord from 0
                      for rec = (make-sab-record :topic (first entry)
                                                 :type (second entry)
                                                 :fields nil
                                                 :index-fields (third entry)
                                                 :source-file source-path
                                                 :body-loaded-p nil
                                                 :record-ordinal ord
                                                 :sibling-records sibs)
                      do (setf (aref sibs ord) rec)
                         (push rec recs))
                (make-sab-file :path source-path
                               :version version
                               :attributes attrs
                               :index full-index
                               :records (nreverse recs)))
              (let ((index full-index)
                    (records '()))
                (setf (cursor-pos cur) body-start)
                (loop while (< (cursor-pos cur) idx-off)
                      do (let ((idx-entry (pop index))
                               (rec (read-sab-thing cur (make-sab-state) 0)))
                           (setf (sab-record-source-file rec) source-path
                                 (sab-record-body-loaded-p rec) t)
                           (when idx-entry
                             (setf (sab-record-index-fields rec) (third idx-entry)))
                           (push rec records)))
                (make-sab-file :path source-path
                               :version version
                               :attributes attrs
                               :index full-index
                               :records (nreverse records)))))))))

(defun read-sab-file (pathname &key (index-only nil))
  "Read and parse a .sab file from PATHNAME."
  (parse-sab-octets (read-file-octets pathname) pathname index-only))

(defun ensure-sab-record-loaded (rec)
  "Hydrate REC (and its sibling records from the same .sab file) from disk if loaded with :index-only t."
  (when (and (not (sab-record-body-loaded-p rec))
             (sab-record-source-file rec))
    (let* ((sf (read-sab-file (sab-record-source-file rec) :index-only nil))
           (loaded (sab-file-records sf))
           (sibs (sab-record-sibling-records rec)))
      (if (and sibs (= (length sibs) (length loaded)))
          (loop for lrec in loaded
                for i from 0
                for srec = (aref sibs i)
                do (setf (sab-record-fields srec) (sab-record-fields lrec)
                         (sab-record-body-loaded-p srec) t))
          (let ((ord (sab-record-record-ordinal rec)))
            (when (< ord (length loaded))
              (setf (sab-record-fields rec) (sab-record-fields (nth ord loaded))
                    (sab-record-body-loaded-p rec) t))))))
  rec)
