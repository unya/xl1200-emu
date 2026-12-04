;;;; SPDX-License-Identifier: MIT
;;;; formats/ibin-fasl.lisp — Genera .IBIN FASL container backend (read, write, inspect, unbin).
;;;;
;;;; Supports both:
;;;;   1. Preserved-stream mode (:fasl-stream in module :meta, emitted by `ivasm disasm`)
;;;;      for 0-diff bit-exact round-trips and instruction patching of authentic .IBIN files.
;;;;   2. High-level authoring mode (no :fasl-stream) for assembling Genera-loadable v5 .IBIN
;;;;      files from scratch with automatic table deduplication, EXTRA-INFO suffix synthesis,
;;;;      and BIN-OP-FDEFINE bindings.

(in-package #:ivasm.formats)

(defclass ibin-fasl-format (binary-format) ())

(defmethod format-name ((fmt ibin-fasl-format)) :ibin-fasl)

;;; =========================================================================
;;; High-Level Authoring Mode Emitter
;;; =========================================================================

(defun emit-ibin-high-level (module)
  "Emit a valid Genera v5 .IBIN FASL file from a high-level IR-MODULE."
  (let* ((meta (ir-module-meta module))
         (ver (or (getf meta :fasl-version) +ibin-format-version+))
         (attrs-present (member :attributes meta))
         (attrs (if attrs-present
                    (getf meta :attributes)
                    '(:package :user :syntax :common-lisp :mode :lisp :base 10)))
         (forms (getf meta :forms))
         (sections (ir-module-sections module))
         (d (make-ibin-dumper))
         (out (ibin-dumper-out d)))
    (dolist (sec sections)
      (setf (gethash (ir-section-name sec) (ibin-dumper-sec-map d)) sec))
    ;; 1. BIN-OP-FORMAT-VERSION
    (push-u16-le +bin-op-format-version+ out)
    (ibin-dump-integer d ver)
    ;; 2. Optional BIN-OP-FILE-ATTRIBUTE-LIST
    (when attrs
      (push-u16-le +bin-op-file-attribute-list+ out)
      (let ((prev (ibin-dumper-in-attrs-p d)))
        (setf (ibin-dumper-in-attrs-p d) t)
        (unwind-protect
             (ibin-dump-object d attrs)
          (setf (ibin-dumper-in-attrs-p d) prev))))
    ;; 3. Emit each section (auto-wrapped in BIN-OP-FDEFINE unless :bind nil or referenced only by :forms)
    (dolist (sec sections)
      (let* ((smeta (ir-section-meta sec))
             (bind-present (member :bind smeta))
             (bind-p (if bind-present (getf smeta :bind) t))
             (fspec (or (getf smeta :fdefine) (getf smeta :fspec))))
        (cond
          ((and bind-p fspec)
           (push-u16-le +bin-op-fdefine+ out)
           (ibin-dump-object d fspec)
           (ibin-dump-compiled-section d sec))
          ((and bind-p (null forms))
           ;; Minimal standalone section without explicit :fdefine — still emit compiled fn
           (ibin-dump-compiled-section d sec)))))
    ;; 4. Emit any explicit top-level :forms
    (dolist (form forms)
      (ibin-dump-object d form))
    ;; 5. BIN-OP-EOF
    (push-u16-le +bin-op-eof+ out)
    out))

;;; =========================================================================
;;; Public Helpers (parse-ibin-fasl / emit-ibin-fasl)
;;; =========================================================================

(defun parse-ibin-fasl (octets)
  "Parse an .IBIN FASL file, returning (values version functions parsed-struct)."
  (let ((parsed (parse-ibin-stream octets)))
    (values (ibin-parsed-version parsed)
            (ibin-parsed-functions parsed)
            parsed)))

(defun emit-ibin-fasl (module)
  "Serialize an assembled IR-MODULE into a Genera .IBIN octet vector."
  (let* ((meta (ir-module-meta module))
         (fasl-stream (and (listp meta) (getf meta :fasl-stream))))
    (if fasl-stream
        (emit-ibin-ast fasl-stream
                       (ir-module-sections module)
                       :trailing-bytes (getf meta :trailing-bytes))
        (emit-ibin-high-level module))))

;;; =========================================================================
;;; Container Protocol Methods (read-container / write-container / inspect-container)
;;; =========================================================================

(defmethod read-container ((fmt ibin-fasl-format) octets &key (arch :ivory-rev4))
  (let* ((parsed (parse-ibin-stream octets))
         (sections nil))
    (dolist (fn (ibin-parsed-functions parsed))
      (let* ((total (ibin-compiled-fn-total-size fn))
             (suffix (ibin-compiled-fn-suffix-size fn))
             (n-instr (- total suffix 2))
             (fn-name-str (ibin-format-sem-val
                           (car-if-consp (ibin-compiled-fn-name-storage fn)))))
        (push (make-ir-section
               :name (ibin-compiled-fn-sec-name fn)
               :vma 0
               :words (ibin-compiled-fn-words fn)
               :word-attrs (ibin-compiled-fn-word-attrs fn)
               :meta (list :fn-name fn-name-str
                           :total-size total
                           :suffix-size suffix
                           :n-instructions n-instr
                           :total-size-ast (ibin-compiled-fn-total-size-ast fn)
                           :suffix-size-ast (ibin-compiled-fn-suffix-size-ast fn)
                           :name-storage-ast (ibin-compiled-fn-name-storage-ast fn)))
              sections)))
    (let ((meta (list :fasl-version (ibin-parsed-version parsed)
                      :function-count (length (ibin-parsed-functions parsed))
                      :table-count (length (ibin-parsed-table parsed))
                      :fasl-stream (ibin-parsed-commands parsed))))
      (when (ibin-parsed-trailing-bytes parsed)
        (setf meta (append meta (list :trailing-bytes (ibin-parsed-trailing-bytes parsed)))))
      (make-ir-module
       :arch arch
       :format :ibin-fasl
       :meta meta
       :sections (nreverse sections)))))

(defmethod write-container ((fmt ibin-fasl-format) module)
  (emit-ibin-fasl module))

(defun ibin-collect-fn-refs (fn)
  "Return (values fdefs vcells) lists of human-readable symbol strings referenced in FN."
  (let ((fdefs nil)
        (vcells nil)
        (wattrs (ibin-compiled-fn-word-attrs fn)))
    (when wattrs
      (maphash (lambda (idx attr)
                 (declare (ignore idx))
                 (when (eq (getf attr :kind) :fasl)
                   (let ((note (getf attr :note)))
                     (cond
                       ((and (stringp note) (>= (length note) 8)
                             (string= (subseq note 0 7) "#<FDEF "))
                        (pushnew (subseq note 7 (1- (length note))) fdefs :test #'string=))
                       ((and (stringp note) (>= (length note) 9)
                             (string= (subseq note 0 8) "#<VCELL "))
                        (pushnew (subseq note 8 (1- (length note))) vcells :test #'string=))))))
               wattrs))
    (values (nreverse fdefs) (nreverse vcells))))

(defmethod inspect-container ((fmt ibin-fasl-format) octets stream)
  (let* ((parsed (parse-ibin-stream octets))
         (ver (ibin-parsed-version parsed))
         (attrs (ibin-parsed-attributes parsed))
         (cmds (ibin-parsed-commands parsed))
         (table (ibin-parsed-table parsed))
         (fns (ibin-parsed-functions parsed))
         (op-counts (make-hash-table :test #'eq)))
    (dolist (c cmds)
      (when (consp c)
        (incf (gethash (car c) op-counts 0))))
    (format stream "Format             : :ibin-fasl (Genera Ivory FASL v~D)~%" ver)
    (format stream "Total bytes        : ~D (~D x 16-bit words)~%"
            (length octets) (floor (length octets) 2))
    (format stream "FASL table slots   : ~D~%" (length table))
    (format stream "Top-level commands : ~D" (length cmds))
    (let ((summary nil))
      (dolist (k '(:fdefine :defvar :defconst :setq :putprop :form :tstore :tstore-init))
        (let ((n (gethash k op-counts 0)))
          (when (> n 0)
            (push (format nil "~A=~D" (symbol-name k) n) summary))))
      (when summary
        (format stream " (~{~A~^, ~})" (nreverse summary)))
      (terpri stream))
    (when (consp attrs)
      (format stream "File attributes    :~%")
      (loop for (k v) on attrs by #'cddr
            do (format stream "  ~A : ~A~%"
                       (ibin-format-sem-val k)
                       (ibin-format-sem-val v))))
    (format stream "Compiled functions : ~D~%" (length fns))
    (loop for fn in fns
          for i from 0
          do (let* ((total (ibin-compiled-fn-total-size fn))
                    (suffix (ibin-compiled-fn-suffix-size fn))
                    (ninstr (- total suffix 2))
                    (ns (ibin-compiled-fn-name-storage fn))
                    (fname (ibin-format-sem-val (car-if-consp ns))))
               (multiple-value-bind (fdefs vcells) (ibin-collect-fn-refs fn)
                 (format stream "  [~D] ~A  ~A  (total=~D instrs=~D suffix=~D table=#o~O)~%"
                         i (ibin-compiled-fn-sec-name fn) fname
                         total ninstr suffix (ibin-compiled-fn-table-index fn))
                 (when fdefs
                   (format stream "      calls : ~{~A~^, ~}~%" fdefs))
                 (when vcells
                   (format stream "      vcells: ~{~A~^, ~}~%" vcells)))))))

;;; =========================================================================
;;; SI:UNBIN-FILE-Style Detailed Stream & Disassembly Dumper (unbin-container)
;;; =========================================================================

(defun unbin-indent (stream level)
  (dotimes (i (* level 2))
    (write-char #\Space stream)))

(defun unbin-print-node (node level stream table fn-map slot-counter)
  "Recursively print wire AST NODE in Genera SI:UNBIN style with [octal] table indices."
  (labels ((alloc-slot ()
             (let ((idx (car slot-counter)))
               (incf (car slot-counter))
               idx))
           (lookup (idx)
             (if (and (integerp idx) (>= idx 0) (< idx (length table)))
                 (ibin-format-sem-val (aref table idx))
                 "<?>"))
           (emit-head (op-name &optional extra)
             (unbin-indent stream level)
             (write-string op-name stream)
             (when extra
               (write-string extra stream))
             (terpri stream)))
    (unless (consp node)
      (emit-head (format nil "~S" node))
      (return-from unbin-print-node))
    (let ((op (car node))
          (args (cdr node)))
      (case op
        (:imm
         (emit-head "BIN-OP-NUMBER-IMMEDIATE" (format nil "   ~D" (first args))))
        (:tref
         (let ((idx (first args)))
           (emit-head "BIN-OP-TABLE-FETCH-IMMEDIATE"
                      (format nil " [#o~O]   ~A" idx (lookup idx)))))
        (:tref-med
         (let ((idx (first args)))
           (emit-head "BIN-OP-TABLE-FETCH-MEDIUM"
                      (format nil " [#o~O]   ~A" idx (lookup idx)))))
        (:tref-large
         (let ((idx (first args)))
           (emit-head "BIN-OP-TABLE-FETCH-LARGE"
                      (format nil " [#o~O]   ~A" idx (lookup idx)))))
        (:tref-val
         (emit-head "BIN-OP-TABLE-FETCH")
         (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter))
        (:tstore
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-TABLE-STORE" (format nil "   [#o~O]" slot))
           (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter)))
        (:tstore-init
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-TABLE-STORE-INITIALIZER" (format nil "   [#o~O]" slot))
           (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter)
           (unbin-print-node (second args) (1+ level) stream table fn-map slot-counter)))
        (:str
         (let* ((slot (alloc-slot))
                (disp (ibin-bytes-to-display-string (ibin-sform-to-bytes (first args)))))
           (emit-head "BIN-OP-STRING-IMMEDIATE" (format nil "   [#o~O]   ~S" slot disp))))
        (:str-long
         (let* ((slot (alloc-slot))
                (disp (ibin-bytes-to-display-string (ibin-sform-to-bytes (second args)))))
           (emit-head "BIN-OP-STRING" (format nil "   [#o~O]   ~S" slot disp))
           (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter)))
        (:list
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-LIST-IMMEDIATE"
                      (format nil " (~D)   [#o~O]" (length args) slot))
           (dolist (el args)
             (unbin-print-node el (1+ level) stream table fn-map slot-counter))))
        (:list-long
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-LIST" (format nil "   [#o~O]" slot))
           (dolist (el args)
             (unbin-print-node el (1+ level) stream table fn-map slot-counter))))
        (:list*
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-LIST*-IMMEDIATE"
                      (format nil " (~D)   [#o~O]" (length args) slot))
           (dolist (el args)
             (unbin-print-node el (1+ level) stream table fn-map slot-counter))))
        (:list*-long
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-LIST*" (format nil "   [#o~O]" slot))
           (dolist (el args)
             (unbin-print-node el (1+ level) stream table fn-map slot-counter))))
        (:init-list
         (let* ((dotify-p (first args))
                (elems (cdr args))
                (n (if dotify-p (1- (length elems)) (length elems)))
                (first-slot (car slot-counter)))
           (dotimes (i n) (alloc-slot))
           (emit-head "BIN-OP-INITIALIZE-LIST-IMMEDIATE"
                      (format nil " ~A ~D   [#o~O..#o~O]"
                              (if dotify-p "LIST*" "LIST") n first-slot (+ first-slot (max 0 (1- n)))))
           (dolist (el elems)
             (unbin-print-node el (1+ level) stream table fn-map slot-counter))))
        (:init-list-long
         (let* ((dot-ast (first args))
                (len-ast (second args))
                (elems (cddr args)))
           (emit-head "BIN-OP-INITIALIZE-LIST")
           (unbin-print-node dot-ast (1+ level) stream table fn-map slot-counter)
           (unbin-print-node len-ast (1+ level) stream table fn-map slot-counter)
           ;; Advance slot counter by exact cons count
           (let* ((first-slot (car slot-counter))
                  (len-val (if (and (consp len-ast) (eq (car len-ast) :imm))
                               (second len-ast)
                               (if (and (consp len-ast) (eq (car len-ast) :fix32))
                                   (second len-ast)
                                   (length elems)))))
             (dotimes (i len-val) (alloc-slot))
             (unbin-indent stream (1+ level))
             (format stream "; slots [#o~O..#o~O]~%"
                     first-slot (+ first-slot (max 0 (1- len-val)))))
           (dolist (el elems)
             (unbin-print-node el (1+ level) stream table fn-map slot-counter))))
        (:array
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-ARRAY"
                      (format nil " (~D opts)   [#o~O]" (floor (length (cdr args)) 2) slot))
           (dolist (el args)
             (unbin-print-node el (1+ level) stream table fn-map slot-counter))))
        (:defconst
         (emit-head "BIN-OP-DEFCONST" (format nil " (~D)" (length args)))
         (dolist (a args) (unbin-print-node a (1+ level) stream table fn-map slot-counter)))
        (:defvar
         (emit-head "BIN-OP-DEFVAR" (format nil " (~D)" (length args)))
         (dolist (a args) (unbin-print-node a (1+ level) stream table fn-map slot-counter)))
        (:make-instance
         (emit-head "BIN-OP-MAKE-INSTANCE-IMMEDIATE" (format nil " (~D)" (length (cdr args))))
         (dolist (a args) (unbin-print-node a (1+ level) stream table fn-map slot-counter)))
        (:embedded-const
         (let ((off (first args))
               (dtp-idx (second args)))
           (emit-head "BIN-OP-EMBEDDED-CONSTANT-IMMEDIATE"
                      (format nil "   ~A cca+~D (fn+~D)"
                              (svref +ibin-embedded-const-dtps+ (logand dtp-idx 7))
                              off (- off 2)))))
        (:form
         (emit-head "BIN-OP-FORM")
         (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter))
        (:eof
         (emit-head "BIN-OP-EOF"))
        (:attrs
         (emit-head "BIN-OP-FILE-ATTRIBUTE-LIST")
         (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter))
        (:version
         (emit-head "BIN-OP-FORMAT-VERSION")
         (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter))
        (:sym
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-SYMBOL" (format nil "   [#o~O]   ~A" slot (lookup slot)))
           (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter)))
        (:psym
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-PACKAGE-SYMBOL" (format nil "   [#o~O]   ~A" slot (lookup slot)))
           (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter)
           (unbin-print-node (second args) (1+ level) stream table fn-map slot-counter)))
        (:pkg
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-PACKAGE" (format nil "   [#o~O]   ~A" slot (lookup slot)))
           (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter)))
        (:int
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-INTEGER" (format nil "   [#o~O]   ~A" slot (lookup slot)))
           (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter)))
        (:neg-int
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-NEGATIVE-INTEGER" (format nil "   [#o~O]   ~A" slot (lookup slot)))
           (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter)))
        (:ratio
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-RATIO" (format nil "   [#o~O]   ~A" slot (lookup slot)))
           (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter)
           (unbin-print-node (second args) (1+ level) stream table fn-map slot-counter)))
        (:float
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-FLOAT" (format nil "   [#o~O]" slot))
           (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter)
           (unbin-print-node (second args) (1+ level) stream table fn-map slot-counter)))
        (:neg-float
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-NEGATIVE-FLOAT" (format nil "   [#o~O]" slot))
           (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter)
           (unbin-print-node (second args) (1+ level) stream table fn-map slot-counter)))
        (:vcell
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-VALUE-CELL-LOCATION"
                      (format nil "   [#o~O]   ~A" slot (lookup slot)))
           (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter)))
        (:fdef
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-FDEFINITION-LOCATION"
                      (format nil "   [#o~O]   ~A" slot (lookup slot)))
           (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter)))
        (:fdefine
         (emit-head "BIN-OP-FDEFINE")
         (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter)
         (unbin-print-node (second args) (1+ level) stream table fn-map slot-counter))
        (:setq
         (emit-head "BIN-OP-SETQ")
         (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter)
         (unbin-print-node (second args) (1+ level) stream table fn-map slot-counter))
        (:putprop
         (emit-head "BIN-OP-PUTPROP")
         (dolist (a args) (unbin-print-node a (1+ level) stream table fn-map slot-counter)))
        (:init-array
         (emit-head "BIN-OP-INITIALIZE-ARRAY")
         (dolist (a args) (unbin-print-node a (1+ level) stream table fn-map slot-counter)))
        (:init-ret-array
         (emit-head "BIN-OP-INITIALIZE-AND-RETURN-ARRAY")
         (dolist (a args) (unbin-print-node a (1+ level) stream table fn-map slot-counter)))
        (:init-num-array
         (emit-head "BIN-OP-INITIALIZE-NUMERIC-ARRAY"
                    (format nil "   (~D u16 words)" (length (cddr args))))
         (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter)
         (unbin-print-node (second args) (1+ level) stream table fn-map slot-counter))
        (:init-ret-num-array
         (emit-head "BIN-OP-INITIALIZE-AND-RETURN-NUMERIC-ARRAY"
                    (format nil "   (~D u16 words)" (length (cddr args))))
         (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter)
         (unbin-print-node (second args) (1+ level) stream table fn-map slot-counter))
        (:conv-float-array
         (emit-head "BIN-OP-CONVERT-ARRAY-TO-FLOATING")
         (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter))
        (:schar
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-SMALL-CHARACTER" (format nil "   [#o~O]   ~A" slot (lookup slot)))
           (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter)))
        (:char
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-CHARACTER" (format nil "   [#o~O]   ~A" slot (lookup slot)))
           (dolist (a args) (unbin-print-node a (1+ level) stream table fn-map slot-counter))))
        (:cstyle
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-CHARACTER-STYLE" (format nil "   [#o~O]" slot))
           (dolist (a args) (unbin-print-node a (1+ level) stream table fn-map slot-counter))))
        (:cset
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-CHARACTER-SET" (format nil "   [#o~O]" slot))
           (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter)))
        (:extnum
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-EXTENDED-NUMBER" (format nil "   [#o~O]" slot))
           (dolist (a args) (unbin-print-node a (1+ level) stream table fn-map slot-counter))))
        (:fix32
         (emit-head "BIN-OP-32-BIT-FIXNUM"
                    (format nil "   ~D (#x~8,'0X)" (first args) (logand (first args) #xFFFFFFFF))))
        (:f32
         (emit-head "BIN-OP-IEEE-SINGLE-FLOAT"
                    (format nil "   ~A (#x~8,'0X)"
                            (ibin-format-ieee-f32 (first args)) (first args))))
        (:f64
         (emit-head "BIN-OP-IEEE-DOUBLE-FLOAT"
                    (format nil "   ~A (#x~8,'0X~8,'0X)"
                            (ibin-format-ieee-f64 (first args) (second args))
                            (first args) (second args))))
        (:complex
         (emit-head "BIN-OP-COMPLEX")
         (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter)
         (unbin-print-node (second args) (1+ level) stream table fn-map slot-counter))
        (:compiled-fn
         (let* ((slot (alloc-slot))
                (sname (first args))
                (fn (gethash sname fn-map))
                (total (ibin-compiled-fn-total-size fn))
                (suffix (ibin-compiled-fn-suffix-size fn))
                (ninstr (- total suffix 2))
                (fname (ibin-format-sem-val (car-if-consp (ibin-compiled-fn-name-storage fn))))
                (arch (find-architecture :ivory-rev4)))
           (emit-head "BIN-OP-I-COMPILED-FUNCTION"
                      (format nil "   [#o~O]   ~A ~A (total=~D instrs=~D suffix=~D)"
                              slot sname fname total ninstr suffix))
           (unbin-print-node (ibin-compiled-fn-total-size-ast fn) (1+ level) stream table fn-map slot-counter)
           (unbin-print-node (ibin-compiled-fn-suffix-size-ast fn) (1+ level) stream table fn-map slot-counter)
           (unbin-print-node (ibin-compiled-fn-name-storage-ast fn) (1+ level) stream table fn-map slot-counter)
           ;; Advance slot-counter through any FASL expressions embedded inside the function's words
           (let ((wattrs (ibin-compiled-fn-word-attrs fn))
                 (words (ibin-compiled-fn-words fn)))
             (dotimes (i (length words))
               (let ((attr (when wattrs (gethash i wattrs))))
                 (when (and attr (eq (getf attr :kind) :fasl))
                   (unbin-indent stream (1+ level))
                   (format stream "; word[~D] FASL operand:~%" i)
                   (unbin-print-node (getf attr :expr) (+ level 2) stream table fn-map slot-counter))))
             ;; Print inline Ivory disassembly of the compiled function
             (unbin-indent stream (1+ level))
             (format stream "; --- Disassembly of ~A (~D instrs + ~D suffix) ---~%"
                     fname ninstr suffix)
             (dolist (line (arch-decode-region arch words 0
                                               :meta (list :n-instructions ninstr)
                                               :word-attrs wattrs))
               (unbin-indent stream (1+ level))
               (write-string line stream)
               (terpri stream)))))
        (otherwise
         (emit-head (format nil "~S" node)))))))

(defun unbin-container (octets stream &key pathname)
  "Print a Genera SI:UNBIN-FILE-style structural dump + inline Ivory disassembly of OCTETS to STREAM."
  (let* ((parsed (parse-ibin-stream octets))
         (table (ibin-parsed-table parsed))
         (fn-map (make-hash-table :test #'eq))
         (slot-counter (list 0)))
    (dolist (fn (ibin-parsed-functions parsed))
      (setf (gethash (ibin-compiled-fn-sec-name fn) fn-map) fn))
    (format stream "; -*- Mode: Text -*-~%")
    (format stream "; UNBIN of ~A (Genera Ivory FASL v~D, ~D bytes, ~D table slots, ~D functions)~%~%"
            (or pathname "<stream>")
            (ibin-parsed-version parsed)
            (length octets)
            (length table)
            (length (ibin-parsed-functions parsed)))
    (dolist (cmd (ibin-parsed-commands parsed))
      (unbin-print-node cmd 0 stream table fn-map slot-counter))
    (when (ibin-parsed-trailing-bytes parsed)
      (format stream "~%; Trailing bytes after BIN-OP-EOF: ~D~%"
              (length (ibin-parsed-trailing-bytes parsed))))
    parsed))

(register-format (make-instance 'ibin-fasl-format))
