;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: IVASM.FORMATS; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; formats/ibin-fasl.lisp — Genera .IBIN / .SYNC FASL container backend
;;;;                          (read, write, inspect, unbin with :raw, :forms, :disasm-only, :summary).
;;;;
;;;; Supports:
;;;;   1. Preserved-stream mode (:fasl-stream in module :meta, emitted by `ivasm disasm`)
;;;;      for 0-diff bit-exact round-trips and instruction patching of authentic .IBIN/.SYNC files.
;;;;   2. High-level authoring mode (no :fasl-stream) for assembling Genera-loadable v5 .IBIN
;;;;      files from scratch with automatic table deduplication, EXTRA-INFO suffix synthesis,
;;;;      and BIN-OP-FDEFINE bindings.
;;;;   3. Reverse-engineering inspection & unbin views (:raw, :forms, :disasm-only, :summary)
;;;;      with --fn wildcard filtering, normalized disassembly headers, and rich Ivory annotations.

(in-package "IVASM.FORMATS")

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
;;; Extra-Info, Entry-Word, Embedded-Constant & Context Builders
;;; =========================================================================

(defun ibin-fn-display-name (fn)
  "Return human-readable function/method name string for IBIN-COMPILED-FN."
  (ibin-format-sem-val (car-if-consp (ibin-compiled-fn-name-storage fn))))

(defun ibin-fn-n-instructions (fn)
  "Return count of Ivory instruction words (excluding suffix) in FN."
  (max 0 (- (ibin-compiled-fn-total-size fn)
            (ibin-compiled-fn-suffix-size fn)
            2)))

(defun ibin-decode-fn-entry-info (fn)
  "Decode word 0 of FN if it is a packed ENTRY-REST-{NOT-}ACCEPTED instruction.
Returns plist (:min-args N :max-args M :min-frame F0 :max-frame F1 :rest-p BOOL :flags K) or NIL."
  (let ((words (ibin-compiled-fn-words fn))
        (ninstr (ibin-fn-n-instructions fn)))
    (when (and (> ninstr 0) (> (length words) 0))
      (let ((w0 (aref words 0)))
        (when (ivory-word-packed-p w0)
          (let* ((ev (ivory-word-even-hw w0))
                 (od (ivory-word-odd-hw w0))
                 (op (ldb (byte 8 10) ev)))
            (when (or (= op #o176) (= op #o177))
              (let ((min-frame (ldb (byte 8 0) ev))
                    (flags (ldb (byte 2 8) ev))
                    (max-frame (ldb (byte 8 0) od)))
                (list :min-args (max 0 (- min-frame 2))
                      :max-args (max 0 (- max-frame 2))
                      :min-frame min-frame
                      :max-frame max-frame
                      :rest-p (= op #o176)
                      :flags flags)))))))))

(defun ibin-extract-fn-extra-info (fn)
  "Extract structured debug/extra-info metadata from FN's suffix word[n-instr].
Returns plist with :fspec, :fspec-str, :arglist, :real-arglist, :vca, :ivars,
:lexvars, :open-coded, :inline-form, :macros-expanded, :mapped-arguments, :raw-alist."
  (let* ((suffix (ibin-compiled-fn-suffix-size fn))
         (ninstr (ibin-fn-n-instructions fn))
         (wattrs (ibin-compiled-fn-word-attrs fn))
         (extra-attr (when (and (> suffix 0) wattrs)
                       (gethash ninstr wattrs)))
         (extra (when (and extra-attr (eq (getf extra-attr :kind) :fasl))
                  (getf extra-attr :sem-val)))
         (fspec (if (consp extra)
                    (car extra)
                    (car-if-consp (ibin-compiled-fn-name-storage fn))))
         (alist (when (consp extra) (cdr extra)))
         (arglist nil)
         (arglist-present nil)
         (real-arglist nil)
         (vca nil)
         (ivars nil)
         (lexvars nil)
         (open-coded nil)
         (inline-form nil)
         (macros-expanded nil)
         (mapped-arguments nil))
    (when (consp alist)
      (dolist (entry alist)
        (when (consp entry)
          (let ((k (car entry))
                (v (cdr entry)))
            (cond
              ((ibin-sym-name-equal-p k "ARGLIST")
               (setf arglist v arglist-present t))
              ((ibin-sym-name-equal-p k "REAL-ARGLIST")
               (setf real-arglist v))
              ((ibin-sym-name-equal-p k "VARIABLE-CREATION-ALIST")
               (setf vca v))
              ((ibin-sym-name-equal-p k "INSTANCE-VARIABLE-INSTRUCTIONS")
               (setf ivars v))
              ((ibin-sym-name-equal-p k "LEXICAL-VARIABLE-INSTRUCTIONS")
               (setf lexvars v))
              ((ibin-sym-name-equal-p k "CONSTANTS-OPEN-CODED")
               ;; Stored as (:CONSTANTS-OPEN-CODED ((SYM . VAL) ...))
               (setf open-coded (if (and (consp v) (consp (car v)) (consp (caar v)))
                                    (car v)
                                    v)))
              ((ibin-sym-name-equal-p k "INLINE-FORM")
               (setf inline-form (if (and (consp v) (null (cdr v))) (car v) v)))
              ((ibin-sym-name-equal-p k "MACROS-EXPANDED")
               (setf macros-expanded (if (and (consp v) (null (cdr v)) (listp (car v)))
                                         (car v)
                                         v)))
              ((ibin-sym-name-equal-p k "MAPPED-ARGUMENTS")
               (setf mapped-arguments (car v))))))))
    (list :fspec fspec
          :fspec-str (ibin-format-sem-val fspec)
          :arglist arglist
          :arglist-present arglist-present
          :real-arglist real-arglist
          :vca vca
          :ivars ivars
          :lexvars lexvars
          :open-coded open-coded
          :inline-form inline-form
          :macros-expanded macros-expanded
          :mapped-arguments mapped-arguments
          :raw-alist alist)))

(defun ibin-format-arglist (arglist)
  "Format an extracted ARGLIST (list of semantic values) cleanly without truncation."
  (cond
    ((null arglist) "()")
    ((not (consp arglist)) (ibin-format-sem-val arglist))
    (t
     (with-output-to-string (out)
       (write-char #\( out)
       (loop for cell = arglist then (cdr cell)
             for i from 0
             while (consp cell)
             do (when (> i 0) (write-char #\Space out))
                (write-string (ibin-format-sem-val (car cell)) out)
             finally (when cell
                       (write-string " . " out)
                       (write-string (ibin-format-sem-val cell) out)))
       (write-char #\) out)))))

(declaim (ftype (function (t t &optional t t) t) ibin-reconstruct-embedded-word))

(defun ibin-reconstruct-embedded-list (fn start-idx depth seen)
  "Reconstruct a CDR-coded embedded constant list starting at word START-IDX in FN."
  (let* ((words (ibin-compiled-fn-words fn))
         (nwords (length words))
         (list-key (cons :list start-idx)))
    (if (or (< start-idx 0) (>= start-idx nwords) (> depth 5) (member list-key seen :test #'equal))
        "..."
        (let ((next-seen (cons list-key seen)))
          (with-output-to-string (out)
            (write-char #\( out)
            (loop with cur = start-idx
                  for count from 0 below 16
                  while (and (>= cur 0) (< cur nwords))
                  do (let* ((w (aref words cur))
                            (cdr-code (ivory-word-cdr w))
                            (item-str (ibin-reconstruct-embedded-word fn cur (1+ depth) next-seen)))
                       (when (> count 0) (write-char #\Space out))
                       (write-string item-str out)
                       (cond
                         ((= cdr-code +cdr-next+)
                          (incf cur))
                         ((= cdr-code +cdr-nil+)
                          (return))
                         ((= cdr-code +cdr-normal+)
                          (let ((tail-idx (1+ cur)))
                            (when (< tail-idx nwords)
                              (let* ((tw (aref words tail-idx))
                                     (tdtp (ivory-word-dtp tw))
                                     (tattr (when (ibin-compiled-fn-word-attrs fn)
                                              (gethash tail-idx (ibin-compiled-fn-word-attrs fn)))))
                                (cond
                                  ((= tdtp #o24) nil) ; NIL terminates proper list
                                  ((and tattr (eq (getf tattr :kind) :fasl)
                                        (ibin-val-nil-p (getf tattr :sem-val)))
                                   nil)
                                  ((and (= tdtp #o25) tattr (eq (getf tattr :kind) :relative))
                                   ;; Chained relative list tail
                                   (setf cur (ivory-word-data tw)))
                                  (t
                                   (write-string " . " out)
                                   (write-string (ibin-reconstruct-embedded-word fn tail-idx (1+ depth) next-seen) out)
                                   (return)))))
                            (unless (and (< tail-idx nwords)
                                         (= (ivory-word-dtp (aref words tail-idx)) #o25)
                                         (ibin-compiled-fn-word-attrs fn)
                                         (let ((ta (gethash tail-idx (ibin-compiled-fn-word-attrs fn))))
                                           (and ta (eq (getf ta :kind) :relative))))
                              (return))))
                         (t (return))))
                  finally (when (and (< cur nwords)
                                     (= (ivory-word-cdr (aref words (1- cur))) +cdr-next+))
                            (write-string " ..." out)))
            (write-char #\) out))))))

(defun ibin-reconstruct-embedded-word (fn word-idx &optional (depth 0) seen)
  "Reconstruct a human-readable string for word WORD-IDX inside FN's words vector."
  (let* ((words (ibin-compiled-fn-words fn))
         (wattrs (ibin-compiled-fn-word-attrs fn))
         (nwords (length words)))
    (cond
      ((or (< word-idx 0) (>= word-idx nwords))
       (format nil "<oob:~D>" word-idx))
      ((or (> depth 5) (member word-idx seen :test #'eql))
       "...")
      (t
       (let* ((w (aref words word-idx))
              (dtp (ivory-word-dtp w))
              (data (ivory-word-data w))
              (attr (when wattrs (gethash word-idx wattrs)))
              (kind (when attr (getf attr :kind)))
              (next-seen (cons word-idx seen)))
         (cond
           ((eq kind :fasl)
            (let ((sv (getf attr :sem-val)))
              (if (and (consp sv) (eq (car sv) :embedded-const))
                  (let* ((cca-off (second sv))
                         (dtp-idx (third sv))
                         (tgt (- cca-off 2)))
                    (if (and (= (logand dtp-idx 7) 0) (>= tgt 0) (< tgt nwords))
                        (ibin-reconstruct-embedded-list fn tgt (1+ depth) next-seen)
                        (ibin-reconstruct-embedded-word fn tgt (1+ depth) next-seen)))
                  (or (getf attr :note) (ibin-format-sem-val sv)))))
           ((eq kind :relative)
            (cond
              ((= dtp #o25) ; :list -> CDR-coded embedded list at data
               (ibin-reconstruct-embedded-list fn data (1+ depth) next-seen))
              ((ivory-word-call-starter-p w)
               (if (= data 0)
                   "self (entry)"
                   (format nil "self+#x~X" data)))
              ((and (>= data 0) (< data nwords))
               (ibin-reconstruct-embedded-word fn data (1+ depth) next-seen))
              (t (format nil "rel +~D" data))))
           (t
            (case dtp
              (#o10 ; fixnum (signed 32-bit)
               (let ((s (ibin-sign-extend-32 data)))
                 (if (or (>= s 256) (<= s -256))
                     (format nil "~D (#x~X)" s data)
                     (format nil "~D" s))))
              (#o11 (ibin-format-ieee-f32 data))
              (#o12 (let ((code (ldb (byte 8 0) data)))
                      (if (<= 32 code 126)
                          (format nil "#\\~C" (code-char code))
                          (format nil "#<CHAR #x~X>" data))))
              (#o24 "NIL")
              (otherwise (format nil "#<~A #x~8,'0X>" (dtp-keyword dtp) data))))))))))

(defun ibin-extract-lambda-var-names (arglist)
  "Extract positional/optional/key/rest variable names from an ARGLIST semantic list."
  (let ((vars nil))
    (dolist (item arglist (nreverse vars))
      (cond
        ((or (ibin-sym-name-equal-p item "&OPTIONAL")
             (ibin-sym-name-equal-p item "&OPT")
             (ibin-sym-name-equal-p item "&KEY")
             (ibin-sym-name-equal-p item "&REST")
             (ibin-sym-name-equal-p item "&AUX")
             (ibin-sym-name-equal-p item "&ALLOW-OTHER-KEYS")
             (ibin-sym-name-equal-p item "&WHOLE")
             (ibin-sym-name-equal-p item "&ENVIRONMENT")
             (ibin-sym-name-equal-p item "&BODY"))
         nil)
        ((consp item)
         (let ((head (car item)))
           (if (consp head)
               ;; ((:kw var) default)
               (push (second head) vars)
               (push head vars))))
        (t
         (push item vars))))))

(defun ibin-build-disasm-context (fn &key (annotate t) (indent "  "))
  "Build an IVASM.CORE:DISASM-CONTEXT populated with FN's extra-info, locals, ivars,
lexvars, open-coded constants, and resolved constant-pool/PC-relative/CALL targets."
  (let* ((ninstr (ibin-fn-n-instructions fn))
         (words (ibin-compiled-fn-words fn))
         (wattrs (ibin-compiled-fn-word-attrs fn))
         (fname (ibin-fn-display-name fn))
         (info (ibin-extract-fn-extra-info fn))
         (entry (ibin-decode-fn-entry-info fn))
         (max-frame (when entry (getf entry :max-frame)))
         (locals (make-hash-table :test #'equal))
         (ivars (make-hash-table :test #'eql))
         (lexvars (make-hash-table :test #'eql))
         (open-coded (make-hash-table :test #'equal))
         (constants (make-hash-table :test #'eql)))
    ;; 1. Locals (FP|n and LP|n) from :VARIABLE-CREATION-ALIST, falling back to ARGLIST
    (let ((vca (getf info :vca))
          (next-fp 2))
      (if (consp vca)
          (let ((sorted (sort (copy-list vca)
                              (lambda (a b)
                                (< (if (and (consp a) (integerp (car a))) (car a) 999999)
                                   (if (and (consp b) (integerp (car b))) (car b) 999999))))))
            (dolist (clause sorted)
              (when (consp clause)
                (dolist (var (cdr clause))
                  (let ((vname (cond
                                 ((ibin-val-nil-p var) nil)
                                 ((consp var) (ibin-format-sem-val (car var)))
                                 (t (ibin-format-sem-val var)))))
                    (when vname
                      (unless (gethash (cons :fp next-fp) locals)
                        (setf (gethash (cons :fp next-fp) locals) vname))
                      (when (and max-frame (>= next-fp max-frame))
                        (let ((lp-off (- next-fp max-frame)))
                          (unless (gethash (cons :lp lp-off) locals)
                            (setf (gethash (cons :lp lp-off) locals) vname))))))
                  (incf next-fp)))))
          ;; Fallback: populate FP|2.. from ARGLIST (or REAL-ARGLIST)
          (let ((al (or (getf info :real-arglist) (getf info :arglist))))
            (dolist (var (ibin-extract-lambda-var-names al))
              (unless (ibin-val-nil-p var)
                (setf (gethash (cons :fp next-fp) locals) (ibin-format-sem-val var)))
              (incf next-fp)))))
    ;; 2. Instance variables (:INSTANCE-VARIABLE-INSTRUCTIONS -> hw-pc -> ivar name)
    (dolist (clause (getf info :ivars))
      (when (consp clause)
        (let ((vname (ibin-format-sem-val (car clause))))
          (dolist (pc (cdr clause))
            (when (integerp pc)
              (setf (gethash pc ivars) vname))))))
    ;; 3. Lexical variables (:LEXICAL-VARIABLE-INSTRUCTIONS -> hw-pc -> lexvar name)
    (dolist (clause (getf info :lexvars))
      (when (consp clause)
        (let ((vname (ibin-format-sem-val (car clause))))
          (dolist (pc (cdr clause))
            (when (integerp pc)
              (setf (gethash pc lexvars) vname))))))
    ;; 4. Open-coded constants (:CONSTANTS-OPEN-CODED -> val -> name)
    (dolist (pair (getf info :open-coded))
      (when (consp pair)
        (let* ((cname (ibin-format-sem-val (car pair)))
               (cval (cdr pair)))
          (when (integerp cval)
            (let ((prev (gethash cval open-coded)))
              (setf (gethash cval open-coded)
                    (cond
                      ((null prev) cname)
                      ((search cname prev :test #'string=) prev)
                      ((< (count #\/ prev) 2) (format nil "~A/~A" prev cname))
                      (t prev))))))))
    ;; 5. Resolved PC-relative / embedded constants / CALL targets / open-coded fullword fixnums
    (dotimes (i ninstr)
      (let* ((w (aref words i))
             (attr (when wattrs (gethash i wattrs)))
             (kind (when attr (getf attr :kind))))
        (cond
          ((eq kind :relative)
           (let ((resolved (ibin-reconstruct-embedded-word fn i 0 nil)))
             (when resolved
               (setf (gethash i constants) (format nil "-> ~A" resolved)))))
          ((eq kind :fasl)
           (let ((sv (getf attr :sem-val)))
             (cond
               ((and (consp sv) (eq (car sv) :embedded-const))
                (let ((resolved (ibin-reconstruct-embedded-word fn i 0 nil)))
                  (when resolved
                    (setf (gethash i constants) (format nil "-> ~A" resolved)))))
               ((and (ivory-word-call-starter-p w)
                     (ibin-locative-p sv)
                     (eq (ibin-locative-kind sv) :fdef))
                (setf (gethash i constants)
                      (format nil "CALL ~A"
                              (ibin-format-sem-val (ibin-locative-target sv))))))))
          ((and (null attr) (= (ivory-word-dtp w) #o10) (> (hash-table-count open-coded) 0))
           ;; Fullword fixnum constant matching :CONSTANTS-OPEN-CODED
           (let* ((sval (ibin-sign-extend-32 (ivory-word-data w)))
                  (oc-name (gethash sval open-coded)))
             (when oc-name
               (setf (gethash i constants)
                     (format nil "const=~A (~D)" oc-name sval))))))))
    (make-disasm-context
     :base-vma 0
     :n-instructions ninstr
     :fn-name fname
     :arglist (when (getf info :arglist-present)
                (ibin-format-arglist (getf info :arglist)))
     :constants constants
     :open-coded-constants open-coded
     :locals locals
     :ivars ivars
     :lexvars lexvars
     :annotate-p annotate
     :indent indent)))

(defun ibin-emit-fn-metadata-comments (fn stream &key (info (ibin-extract-fn-extra-info fn)))
  "Emit normalized column-0 metadata comment lines (entry, arglist, locals, ivars, constants, inline)."
  (let ((entry (ibin-decode-fn-entry-info fn)))
    (when entry
      (format stream ";   entry     : min=~D max=~D~A~A~%"
              (getf entry :min-args)
              (getf entry :max-args)
              (if (getf entry :rest-p) " &rest" "")
              (if (/= (getf entry :flags) 0)
                  (format nil " (flags=~D)" (getf entry :flags))
                  ""))))
  (when (getf info :arglist-present)
    (format stream ";   arglist   : ~A~%" (ibin-format-arglist (getf info :arglist))))
  (when (getf info :real-arglist)
    (format stream ";   real-args : ~A~%" (ibin-format-arglist (getf info :real-arglist))))
  (let ((vca (getf info :vca)))
    (when (consp vca)
      (format stream ";   locals    : ")
      (let ((first t)
            (fp 2))
        (dolist (clause vca)
          (when (consp clause)
            (let ((pc (car clause)))
              (dolist (v (cdr clause))
                (unless (ibin-val-nil-p v)
                  (unless first (write-string ", " stream))
                  (setf first nil)
                  (format stream "FP|~D=~A" fp (ibin-format-sem-val v))
                  (when (and (integerp pc) (> pc 0))
                    (format stream "@hw~D" pc)))
                (incf fp))))))
      (terpri stream)))
  (let ((ivars (getf info :ivars)))
    (when (consp ivars)
      (format stream ";   ivars     : ")
      (loop for clause in ivars
            for first = t then nil
            when (consp clause)
            do (unless first (write-string ", " stream))
               (format stream "~A@hw~{~D~^,~}"
                       (ibin-format-sem-val (car clause))
                       (cdr clause)))
      (terpri stream)))
  (let ((lexvars (getf info :lexvars)))
    (when (consp lexvars)
      (format stream ";   lexvars   : ")
      (loop for clause in lexvars
            for first = t then nil
            when (consp clause)
            do (unless first (write-string ", " stream))
               (format stream "~A@hw~{~D~^,~}"
                       (ibin-format-sem-val (car clause))
                       (cdr clause)))
      (terpri stream)))
  (let ((oc (getf info :open-coded)))
    (when (consp oc)
      (format stream ";   constants : ")
      (loop for pair in oc
            for first = t then nil
            when (consp pair)
            do (unless first (write-string ", " stream))
               (let ((v (cdr pair)))
                 (if (and (integerp v) (or (>= v 256) (<= v -256)))
                     (format stream "~A=~D (#x~X)" (ibin-format-sem-val (car pair)) v (logand v #xFFFFFFFF))
                     (format stream "~A=~A" (ibin-format-sem-val (car pair)) (ibin-format-sem-val v)))))
      (terpri stream)))
  (when (getf info :inline-form)
    (format stream ";   inline    : ~A~%" (ibin-format-sem-val (getf info :inline-form))))
  (let ((macros (getf info :macros-expanded)))
    (when (consp macros)
      (format stream ";   macros    : ~{~A~^, ~}~%"
              (mapcar #'ibin-format-sem-val macros)))))

(defun ibin-emit-compiled-fn-disasm (fn stream &key (annotate t) (show-meta nil) (include-suffix t))
  "Emit normalized column-0 `; --- Disassembly of ...` header and Ivory disassembly for FN."
  (let* ((ninstr (ibin-fn-n-instructions fn))
         (suffix (ibin-compiled-fn-suffix-size fn))
         (fname (ibin-fn-display-name fn))
         (words (ibin-compiled-fn-words fn))
         (wattrs (ibin-compiled-fn-word-attrs fn))
         (ctx (when annotate (ibin-build-disasm-context fn :annotate t :indent "  ")))
         (decode-words (if include-suffix
                           words
                           (subseq words 0 (min ninstr (length words))))))
    ;; Normalized column-0 disassembly header (consistent across top-level FDEFINE & nested FORM)
    (format stream "; --- Disassembly of ~A (~D instrs + ~D suffix) ---~%"
            fname ninstr suffix)
    (when show-meta
      (ibin-emit-fn-metadata-comments fn stream))
    (format-disassembly decode-words stream
                        :base-vma 0
                        :arch :ivory-rev4
                        :meta (list :n-instructions ninstr)
                        :word-attrs wattrs
                        :context ctx
                        :annotate annotate
                        :indent "  ")
    (when (and (not include-suffix) (> suffix 1))
      (format stream "  ; --- Embedded constants (~D suffix words) ---~%" (1- suffix))
      (loop for idx from (1+ ninstr) below (length words)
            do (format stream "  ;   [+~D / #x~2,'0X] ~A~%"
                       idx idx (ibin-reconstruct-embedded-word fn idx 0 nil))))))

;;; =========================================================================
;;; Pattern Filter Matching (--fn <pattern>, case-insensitive substring or * glob)
;;; =========================================================================

(defun ibin-wildcard-match-p (pattern text)
  "Case-insensitive glob matcher supporting `*` wildcard (linear/quadratic, no exponential blowup)."
  (let* ((plen (length pattern))
         (tlen (length text))
         (pat-i 0)
         (txt-i 0)
         (star-pat-i nil)
         (star-txt-i 0))
    (loop
      (cond
        ((and (< pat-i plen) (char= (char pattern pat-i) #\*))
         (setf star-pat-i pat-i
               star-txt-i txt-i)
         (incf pat-i))
        ((and (< pat-i plen) (< txt-i tlen)
              (char-equal (char pattern pat-i) (char text txt-i)))
         (incf pat-i)
         (incf txt-i))
        ((< txt-i tlen)
         (if star-pat-i
             (progn
               (incf star-txt-i)
               (setf txt-i star-txt-i
                     pat-i (1+ star-pat-i)))
             (return nil)))
        (t
         (loop while (and (< pat-i plen) (char= (char pattern pat-i) #\*))
               do (incf pat-i))
         (return (= pat-i plen)))))))

(defun ibin-split-name-tokens (str)
  "Split a compound fspec string like \"(FLAVOR:METHOD GET-VIEW SCREEN-MANAGER)\" into tokens."
  (let ((tokens nil)
        (start nil)
        (len (length str)))
    (dotimes (i len)
      (let ((ch (char str i)))
        (if (or (char= ch #\Space) (char= ch #\() (char= ch #\)) (char= ch #\Tab))
            (when start
              (push (subseq str start i) tokens)
              (setf start nil))
            (unless start
              (setf start i)))))
    (when start
      (push (subseq str start len) tokens))
    (nreverse tokens)))

(defun ibin-single-pattern-match-p (pattern candidate)
  "Match a single PATTERN string against CANDIDATE string (case-insensitive substring or `*` glob)."
  (when (and (stringp pattern) (stringp candidate))
    (if (find #\* pattern)
        (or (ibin-wildcard-match-p pattern candidate)
            (some (lambda (tok) (ibin-wildcard-match-p pattern tok))
                  (ibin-split-name-tokens candidate)))
        (not (null (search pattern candidate :test #'char-equal))))))

(defun ibin-fn-match-p (fn-filter target)
  "True if TARGET (string or list of strings) matches FN-FILTER (NIL, string, or list of strings)."
  (let ((patterns (cond
                    ((null fn-filter) nil)
                    ((stringp fn-filter) (if (> (length fn-filter) 0) (list fn-filter) nil))
                    ((listp fn-filter) (remove-if-not (lambda (s) (and (stringp s) (> (length s) 0))) fn-filter))
                    (t nil))))
    (if (null patterns)
        t
        (let ((candidates (cond
                            ((null target) nil)
                            ((stringp target) (list target))
                            ((listp target) target)
                            (t (list (format nil "~A" target))))))
          (some (lambda (pat)
                  (some (lambda (cand) (ibin-single-pattern-match-p pat cand))
                        candidates))
                patterns)))))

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

(defmethod inspect-container ((fmt ibin-fasl-format) &optional octets (stream *standard-output*))
  (let* ((parsed (parse-ibin-stream octets))
         (ver (ibin-parsed-version parsed))
         (attrs (ibin-parsed-attributes parsed))
         (cmds (ibin-parsed-commands parsed))
         (table (ibin-parsed-table parsed))
         (fns (ibin-parsed-functions parsed))
         (total-instrs (loop for fn in fns sum (ibin-fn-n-instructions fn)))
         (total-suffix (loop for fn in fns sum (ibin-compiled-fn-suffix-size fn)))
         (op-counts (make-hash-table :test #'eq))
         (report-meta (list :format :ibin-fasl
                            :version ver
                            :bytes (length octets)
                            :table-slots (length table)
                            :commands (length cmds)
                            :functions (length fns)
                            :instructions total-instrs
                            :suffix-words total-suffix)))
    (dolist (c cmds)
      (when (consp c)
        (let ((op (car c)))
          (if (member op '(:version :attrs :eof :fdefine :defvar :defconst :setq :putprop
                           :form :tstore :tstore-init :init-array :init-num-array))
              (incf (gethash op op-counts 0))
              (incf (gethash :data op-counts 0))))))
    (flet ((emit (out)
             (format out "Format             : :ibin-fasl (Genera Ivory FASL v~D)~%" ver)
             (format out "Total bytes        : ~D (~D x 16-bit words)~%"
                     (length octets) (floor (length octets) 2))
             (format out "FASL table slots   : ~D~%" (length table))
             (format out "Top-level commands : ~D" (length cmds))
             (let ((summary nil))
               (dolist (k '(:fdefine :defvar :defconst :setq :putprop :form
                            :tstore :tstore-init :init-array :init-num-array :data))
                 (let ((n (gethash k op-counts 0)))
                   (when (> n 0)
                     (push (format nil "~A=~D" (symbol-name k) n) summary))))
               (when summary
                 (format out " (~{~A~^, ~})" (nreverse summary)))
               (terpri out))
             (when (consp attrs)
               (format out "File attributes    :~%")
               (loop for (k v) on attrs by #'cddr
                     do (format out "  ~A : ~A~%"
                                (ibin-format-sem-val k)
                                (ibin-format-sem-val v))))
             (format out "Compiled functions : ~D~%" (length fns))
             (format out "Total instructions : ~D (+ ~D suffix words)~%" total-instrs total-suffix)
             (loop for fn in fns
                   for i from 0
                   do (let* ((total (ibin-compiled-fn-total-size fn))
                             (suffix (ibin-compiled-fn-suffix-size fn))
                             (ninstr (- total suffix 2))
                             (fname (ibin-fn-display-name fn))
                             (info (ibin-extract-fn-extra-info fn)))
                        (multiple-value-bind (fdefs vcells) (ibin-collect-fn-refs fn)
                          (format out "  [~D] ~A  ~A  (total=~D instrs=~D suffix=~D table=#o~O)~%"
                                  i (ibin-compiled-fn-sec-name fn) fname
                                  total ninstr suffix (ibin-compiled-fn-table-index fn))
                          (when (getf info :arglist-present)
                            (format out "      args  : ~A~%"
                                    (ibin-format-arglist (getf info :arglist))))
                          (when fdefs
                            (format out "      calls : ~{~A~^, ~}~%" fdefs))
                          (when vcells
                            (format out "      vcells: ~{~A~^, ~}~%" vcells)))))))
      (if stream
          (progn (emit stream) report-meta)
          (values (with-output-to-string (s) (emit s)) report-meta)))))

;;; =========================================================================
;;; Compact Lisp Form Reconstructor (:forms mode)
;;; =========================================================================

(defun ibin-format-symbol-readable (sym)
  "Format an IBIN-SYM cleanly for :forms Lisp output (preserving Zetalisp escapes)."
  (let* ((raw (ibin-format-sem-val sym))
         (needs-bars (and (stringp raw)
                          (some (lambda (ch)
                                  (or (char= ch #\Space) (char= ch #\Tab)
                                      (char= ch #\() (char= ch #\)) (char= ch #\;)))
                                raw))))
    (if needs-bars
        (format nil "|~A|" raw)
        raw)))

(defun ibin-proper-list-info (val &optional (limit 100000))
  "Measure list VAL safely (cycle-resistant up to LIMIT).
Returns (values len dotted-p all-ints-p)."
  (let ((len 0)
        (all-ints t)
        (slow val)
        (fast val)
        (step nil))
    (loop while (consp fast)
          do (unless (integerp (car fast))
               (setf all-ints nil))
             (incf len)
             (when (>= len limit)
               (return-from ibin-proper-list-info (values len nil all-ints)))
             (setf fast (cdr fast))
             (when step
               (setf slow (cdr slow)))
             (setf step (not step))
             (when (and (consp fast) (eq fast slow))
               ;; Cycle detected
               (return-from ibin-proper-list-info (values len t nil))))
    (values len (not (null fast)) all-ints)))

(defun ibin-format-compact-int (n hex-p)
  (if (and hex-p (or (>= n 256) (<= n -256)))
      (if (< n 0)
          (format nil "#x~8,'0X" (logand n #xFFFFFFFF))
          (format nil "#x~X" n))
      (format nil "~D" n)))

(defun ibin-collect-embedded-fns (val &optional (seen (make-hash-table :test #'eq)) (acc nil))
  "Collect all unique IBIN-COMPILED-FN structs reachable inside semantic value VAL."
  (cond
    ((null val) acc)
    ((ibin-compiled-fn-p val)
     (unless (gethash val seen)
       (setf (gethash val seen) t)
       (push val acc))
     acc)
    ((consp val)
     (if (gethash val seen)
         acc
         (progn
           (setf (gethash val seen) t)
           (let ((acc1 (ibin-collect-embedded-fns (car val) seen acc)))
             (ibin-collect-embedded-fns (cdr val) seen acc1)))))
    ((ibin-array-val-p val)
     (if (gethash val seen)
         acc
         (progn
           (setf (gethash val seen) t)
           (dolist (el (ibin-array-val-elements val) acc)
             (setf acc (ibin-collect-embedded-fns el seen acc))))))
    (t acc)))

(defun ibin-format-lisp-form (val &key (indent 0) (max-depth 24) (max-seq 48) (seen nil))
  "Format decoded semantic FASL value VAL as readable, compact Lisp S-expression text."
  (with-output-to-string (out)
    (labels ((emit-indent (n)
               (dotimes (i n) (write-char #\Space out)))
             (format-atom (v)
               (cond
                 ((null v) "NIL")
                 ((eq v t) "T")
                 ((integerp v) (format nil "~D" v))
                 ((stringp v) (ibin-format-display-string-literal v))
                 ((ibin-sym-p v) (ibin-format-symbol-readable v))
                 ((ibin-pkg-p v)
                  (format nil "#<PKG ~A>" (ibin-format-sem-val (ibin-pkg-data v))))
                 ((ibin-locative-p v)
                  (format nil "#<~A ~A>"
                          (if (eq (ibin-locative-kind v) :fdef) "FDEF" "VCELL")
                          (ibin-format-sem-val (ibin-locative-target v))))
                 ((ibin-compiled-fn-p v)
                  (format nil "#<I-FN ~A ~A (~D instrs)>"
                          (ibin-compiled-fn-sec-name v)
                          (ibin-fn-display-name v)
                          (ibin-fn-n-instructions v)))
                 ((ibin-char-val-p v)
                  (let ((code (ibin-char-val-code v))
                        (bits (ibin-char-val-bits v)))
                    (if (and (= bits 0) (integerp code) (<= 32 code 126))
                        (format nil "#\\~C" (code-char code))
                        (format nil "#<CHAR code=#x~X bits=~D>" code bits))))
                 ((and (consp v) (keywordp (car v)))
                  (case (car v)
                    (:f32 (ibin-format-ieee-f32 (second v)))
                    (:f64 (ibin-format-ieee-f64 (second v) (third v)))
                    (:ratio (format nil "~A/~A"
                                    (ibin-format-sem-val (second v))
                                    (ibin-format-sem-val (third v))))
                    (:complex (format nil "#C(~A ~A)"
                                      (ibin-format-sem-val (second v))
                                      (ibin-format-sem-val (third v))))
                    (:embedded-const
                     (format nil "#<EMBEDDED-CONST ~A cca+~D>"
                             (svref +ibin-embedded-const-dtps+ (logand (third v) 7))
                             (second v)))
                    (otherwise nil)))
                 (t nil)))
             (emit-int-sequence (items len col &key (open "(") (close ")") (hex-p nil))
               (let ((use-hex (or hex-p
                                  (some (lambda (x) (and (integerp x) (or (>= x 65536) (<= x -65536))))
                                        (subseq items 0 (min len 16))))))
                 (write-string open out)
                 (cond
                   ((<= len max-seq)
                    (loop for x in items
                          for i from 0
                          do (cond
                               ((= i 0) nil)
                               ((= (mod i 8) 0)
                                (terpri out)
                                (emit-indent (1+ col)))
                               (t (write-char #\Space out)))
                             (write-string (ibin-format-compact-int x use-hex) out)))
                   (t
                    ;; Summarize huge numeric vectors/lists cleanly (first 16 ... last 4)
                    (let ((head (subseq items 0 16))
                          (tail (nthcdr (- len 4) items)))
                      (loop for x in head
                            for i from 0
                            do (cond
                                 ((= i 0) nil)
                                 ((= (mod i 8) 0)
                                  (terpri out)
                                  (emit-indent (1+ col)))
                                 (t (write-char #\Space out)))
                               (write-string (ibin-format-compact-int x use-hex) out))
                      (terpri out)
                      (emit-indent (1+ col))
                      (format out "... (~D total integers) ..." len)
                      (terpri out)
                      (emit-indent (1+ col))
                      (loop for x in tail
                            for i from 0
                            do (when (> i 0) (write-char #\Space out))
                               (write-string (ibin-format-compact-int x use-hex) out)))))
                 (write-string close out)))
             (emit-array (arr col depth active)
               (let ((dims (ibin-array-val-dims arr))
                     (elems (ibin-array-val-elements arr))
                     (nwords (ibin-array-val-numeric-words arr))
                     (float-p (ibin-array-val-floating-p arr)))
                 (cond
                   (nwords
                    (let ((n (length nwords)))
                      (format out "#<~AARRAY dims=~A u16-words=~D "
                              (if float-p "FLOAT-" "NUM-")
                              (ibin-format-sem-val dims) n)
                      (emit-int-sequence nwords n (+ col 2) :open "[" :close "]" :hex-p t)
                      (write-char #\> out)))
                   (elems
                    (let ((n (length elems)))
                      (if (and (integerp dims) (<= n max-seq))
                          (progn
                            (write-string "#(" out)
                            (loop for el in elems
                                  for i from 0
                                  do (when (> i 0)
                                       (if (or (consp el) (= (mod i 8) 0))
                                           (progn (terpri out) (emit-indent (+ col 2)))
                                           (write-char #\Space out)))
                                     (rec el (+ col 2) (1+ depth) active))
                            (write-char #\) out))
                          (progn
                            (format out "#<ARRAY dims=~A len=~D [" (ibin-format-sem-val dims) n)
                            (loop for el in elems
                                  for i from 0 below (min n 8)
                                  do (when (> i 0) (write-char #\Space out))
                                     (rec el (+ col 2) (1+ depth) active))
                            (when (> n 8)
                              (format out " ... (~D more)" (- n 8)))
                            (write-string "]>" out)))))
                   (t
                    (format out "#<ARRAY dims=~A~@[ opts=~A~]>"
                            (ibin-format-sem-val dims)
                            (when (ibin-array-val-options arr)
                              (ibin-format-sem-val (ibin-array-val-options arr))))))))
             (try-inline (v depth active budget)
               ;; Attempt single-line compact rendering if within BUDGET chars
               (cond
                 ((> depth max-depth) "...")
                 ((member v active :test #'eq) "#<CYCLE>")
                 ((ibin-array-val-p v) nil)
                 (t
                  (let ((atom (format-atom v)))
                    (if atom
                        (when (<= (length atom) budget) atom)
                        (when (consp v)
                          (cond
                            ((and (keywordp (car v)) (eq (car v) :form))
                             (let ((inner (try-inline (second v) (1+ depth) (cons v active) (- budget 2))))
                               (when inner (concatenate 'string "#." inner))))
                            ((and (keywordp (car v)) (eq (car v) :make-instance))
                             nil)
                            ((and (ibin-sym-name-equal-p (car v) "QUOTE")
                                  (consp (cdr v)) (null (cddr v)))
                             (let ((inner (try-inline (second v) (1+ depth) (cons v active) (1- budget))))
                               (when inner (concatenate 'string "'" inner))))
                            (t
                             (let ((parts nil)
                                   (used 2)
                                   (cur v)
                                   (next-act (cons v active)))
                               (loop for count from 0
                                     while (consp cur)
                                     do (when (or (> count 10) (> used budget))
                                          (return-from try-inline nil))
                                        (let ((p (try-inline (car cur) (1+ depth) next-act (- budget used))))
                                          (unless p (return-from try-inline nil))
                                          (incf used (+ (length p) (if (> count 0) 1 0)))
                                          (when (> used budget) (return-from try-inline nil))
                                          (push p parts))
                                        (setf cur (cdr cur)))
                               (when cur
                                 (let ((p (try-inline cur (1+ depth) next-act (- budget used 3))))
                                   (unless p (return-from try-inline nil))
                                   (incf used (+ (length p) 3))
                                   (when (> used budget) (return-from try-inline nil))
                                   (return-from try-inline
                                     (format nil "(~{~A~^ ~} . ~A)" (nreverse parts) p))))
                               (format nil "(~{~A~^ ~})" (nreverse parts)))))))))))
             (rec (v col depth active)
               (cond
                 ((> depth max-depth)
                  (write-string "..." out))
                 ((member v active :test #'eq)
                  (write-string "#<CYCLE>" out))
                 ((ibin-array-val-p v)
                  (emit-array v col depth (cons v active)))
                 (t
                  (let ((atom (format-atom v)))
                    (if atom
                        (write-string atom out)
                        (cond
                          ;; Quoted form '(...)
                          ((and (consp v)
                                (ibin-sym-name-equal-p (car v) "QUOTE")
                                (consp (cdr v)) (null (cddr v)))
                           (write-char #\' out)
                           (rec (second v) (1+ col) (1+ depth) (cons v active)))
                          ;; Nested load-time eval (:form expr) -> #.expr
                          ((and (consp v) (eq (car v) :form))
                           (write-string "#." out)
                           (rec (second v) (+ col 2) (1+ depth) (cons v active)))
                          ;; (:make-instance flavor init-args...)
                          ((and (consp v) (eq (car v) :make-instance))
                           (write-string "(make-instance " out)
                           (rec (second v) (+ col 15) (1+ depth) (cons v active))
                           (dolist (a (cddr v))
                             (terpri out)
                             (emit-indent (+ col 2))
                             (rec a (+ col 2) (1+ depth) (cons v active)))
                           (write-char #\) out))
                          ;; Tagged semantic forms that might appear nested
                          ((and (consp v) (keywordp (car v)))
                           (format out "(~A" (string-downcase (symbol-name (car v))))
                           (dolist (a (cdr v))
                             (write-char #\Space out)
                             (rec a (+ col 2) (1+ depth) (cons v active)))
                           (write-char #\) out))
                          ;; General cons/list
                          ((consp v)
                           (let ((one-line (try-inline v depth active (max 24 (- 96 col)))))
                             (if one-line
                                 (write-string one-line out)
                                 (multiple-value-bind (len dotted-p all-ints-p)
                                     (ibin-proper-list-info v 100000)
                                   (cond
                                     ((and (not dotted-p) all-ints-p (> len 6))
                                      (emit-int-sequence v len col))
                                     ((and (not dotted-p) (> len max-seq))
                                      ;; Summarize huge non-integer list cleanly
                                      (let ((next-act (cons v active)))
                                        (write-char #\( out)
                                        (loop for el in v
                                              for i from 0 below 24
                                              do (when (> i 0)
                                                   (terpri out)
                                                   (emit-indent (+ col 2)))
                                                 (rec el (+ col 2) (1+ depth) next-act))
                                        (terpri out)
                                        (emit-indent (+ col 2))
                                        (format out "... (~D total elements) ..." len)
                                        (write-char #\) out)))
                                     (t
                                      ;; Structured Lisp form indentation
                                      (let ((next-act (cons v active))
                                            (head (car v))
                                            (rest (cdr v))
                                            (sub-col (+ col 2)))
                                        (write-char #\( out)
                                        (rec head (1+ col) (1+ depth) next-act)
                                        (let ((cur rest)
                                              (idx 0))
                                          ;; Keep first atomic argument on the same line as head (e.g. (defvar *x* ...))
                                          (when (and (consp cur)
                                                     (or (ibin-sym-p head) (symbolp head))
                                                     (let ((a1 (try-inline (car cur) (1+ depth) next-act 40)))
                                                       (when a1
                                                         (write-char #\Space out)
                                                         (write-string a1 out)
                                                         (setf cur (cdr cur))
                                                         (incf idx)
                                                         t))))
                                          (loop while (consp cur)
                                                do (terpri out)
                                                   (emit-indent sub-col)
                                                   (rec (car cur) sub-col (1+ depth) next-act)
                                                   (setf cur (cdr cur))
                                                   (incf idx))
                                          (when cur
                                            (write-string " . " out)
                                            (rec cur sub-col (1+ depth) next-act)))
                                        (write-char #\) out))))))))
                          (t (format out "~S" v)))))))))
      (rec val indent 0 seen))))

(defun ibin-command-match-names (cmd val)
  "Return a list of searchable symbol/function name strings associated with top-level CMD/VAL."
  (let ((names nil)
        (op (when (consp cmd) (car cmd))))
    (flet ((add-val (x)
             (when x
               (let ((s (ibin-format-sem-val x)))
                 (when (and (stringp s) (> (length s) 0))
                   (pushnew s names :test #'string=))))))
      (case op
        (:fdefine
         (add-val (second val)))
        ((:defvar :defconst :setq :putprop)
         (add-val (second val)))
        (:form
         (let ((inner (second val)))
           (when (consp inner)
             (add-val (car inner))
             (when (consp (cdr inner))
               (add-val (second inner))
               ;; Handle (si:define-flavor ...), (eval-when ...), quoted names like (defflavor 'foo ...)
               (when (and (consp (second inner))
                          (ibin-sym-name-equal-p (car (second inner)) "QUOTE"))
                 (add-val (second (second inner))))))))
        (:tstore
         (when (and (consp val) (eq (car val) :form))
           (let ((inner (second val)))
             (when (consp inner)
               (add-val (car inner))
               (when (consp (cdr inner)) (add-val (second inner)))))))
        (otherwise nil))
      ;; Also include all embedded compiled function names inside VAL
      (dolist (fn (ibin-collect-embedded-fns val))
        (add-val (car-if-consp (ibin-compiled-fn-name-storage fn)))))
    (nreverse names)))

(defun unbin-emit-forms-mode (parsed octets stream &key pathname fn-filter (annotate t))
  "Emit reconstructed compact Lisp top-level forms + normalized annotated function disassemblies."
  (let* ((ver (ibin-parsed-version parsed))
         (table (ibin-parsed-table parsed))
         (fns (ibin-parsed-functions parsed))
         (cmds (ibin-parsed-commands parsed))
         (vals (ibin-parsed-top-level-values parsed))
         (emitted-fns (make-hash-table :test #'eq))
         (matched-count 0))
    (format stream "; -*- Mode: Lisp -*-~%")
    (format stream "; UNBIN (--forms) of ~A (Genera Ivory FASL v~D, ~D bytes, ~D slots, ~D functions)~%"
            (or pathname "<stream>") ver (length octets) (length table) (length fns))
    (when fn-filter
      (format stream "; Filter: ~S~%" fn-filter))
    (terpri stream)
    (loop for cmd in cmds
          for val in vals
          for rec-idx from 0
          do (let ((op (when (consp cmd) (car cmd))))
               (case op
                 (:version
                  (unless fn-filter
                    (format stream "; FASL format version: ~D~%" ver)))
                 (:eof
                  nil)
                 (:attrs
                  (unless fn-filter
                    (format stream "; File attributes:~%(file-attributes")
                    (let ((attrs (second val)))
                      (if (consp attrs)
                          (loop for (k v) on attrs by #'cddr
                                do (format stream "~%  ~A ~A"
                                           (ibin-format-sem-val k)
                                           (ibin-format-lisp-form v :indent 4)))
                          (format stream " ~A" (ibin-format-lisp-form attrs :indent 2))))
                    (format stream ")~%~%")))
                 (otherwise
                  (let* ((match-names (ibin-command-match-names cmd val))
                         (embedded-fns (nreverse (ibin-collect-embedded-fns val))))
                    (when (or (null fn-filter)
                              (ibin-fn-match-p fn-filter match-names))
                      (incf matched-count)
                      (case op
                        (:fdefine
                         (let ((fspec (second val))
                               (def (third val)))
                           (if (ibin-compiled-fn-p def)
                               (progn
                                 (format stream "(fdefine ~A #<I-FN ~A>)~%"
                                         (ibin-format-sem-val fspec)
                                         (ibin-compiled-fn-sec-name def))
                                 (setf (gethash def emitted-fns) t)
                                 (ibin-emit-compiled-fn-disasm def stream
                                                               :annotate annotate
                                                               :show-meta t
                                                               :include-suffix nil)
                                 (terpri stream))
                               (format stream "(fdefine ~A~%  ~A)~%~%"
                                       (ibin-format-sem-val fspec)
                                       (ibin-format-lisp-form def :indent 2)))))
                        (:defvar
                         (format stream "(defvar ~A" (ibin-format-sem-val (second val)))
                         (dolist (arg (cddr val))
                           (format stream "~%  ~A" (ibin-format-lisp-form arg :indent 2)))
                         (format stream ")~%~%"))
                        (:defconst
                         (format stream "(defconst ~A" (ibin-format-sem-val (second val)))
                         (dolist (arg (cddr val))
                           (format stream "~%  ~A" (ibin-format-lisp-form arg :indent 2)))
                         (format stream ")~%~%"))
                        (:setq
                         (format stream "(setq ~A~%  ~A)~%~%"
                                 (ibin-format-sem-val (second val))
                                 (ibin-format-lisp-form (third val) :indent 2)))
                        (:putprop
                         (format stream "(putprop ~A~%  ~A~%  ~A)~%~%"
                                 (ibin-format-sem-val (second val))
                                 (ibin-format-lisp-form (third val) :indent 2)
                                 (ibin-format-lisp-form (fourth val) :indent 2)))
                        (:form
                         (let ((inner (second val)))
                           (format stream "~A~%~%" (ibin-format-lisp-form inner :indent 0))))
                        ((:tstore :tstore-init)
                         ;; Top-level table-store (often caches a load-time form or array)
                         (if (and (consp val) (eq (car val) :form))
                             (format stream "; [~A]~%~A~%~%"
                                     (string-downcase (symbol-name op))
                                     (ibin-format-lisp-form (second val) :indent 0))
                             (format stream "; [~A]~%~A~%~%"
                                     (string-downcase (symbol-name op))
                                     (ibin-format-lisp-form val :indent 0))))
                        ((:init-array :init-num-array)
                         (format stream "; [~A]~%~A~%~%"
                                 (string-downcase (symbol-name op))
                                 (ibin-format-lisp-form val :indent 0)))
                        (otherwise
                         ;; Data-only top-level FASL values (e.g. .sync / microload-74.ibin)
                         (format stream "; [record ~D]~%~A~%~%"
                                 rec-idx (ibin-format-lisp-form val :indent 0))))
                      ;; Emit normalized disassembly for any compiled functions embedded inside this form
                      (dolist (efn embedded-fns)
                        (unless (gethash efn emitted-fns)
                          (when (or (null fn-filter)
                                    (ibin-fn-match-p fn-filter (ibin-fn-display-name efn)))
                            (setf (gethash efn emitted-fns) t)
                            (ibin-emit-compiled-fn-disasm efn stream
                                                          :annotate annotate
                                                          :show-meta t
                                                          :include-suffix nil)
                            (terpri stream))))))))))
    (when (and fn-filter (= matched-count 0))
      (format stream "; (No top-level forms or functions matched filter ~S)~%" fn-filter))
    parsed))

;;; =========================================================================
;;; Disassembly-Only Mode (:disasm-only)
;;; =========================================================================

(defun unbin-emit-disasm-only-mode (parsed octets stream &key pathname fn-filter (annotate t))
  "Emit ONLY compiled functions, flavor methods, and named closures with normalized headers and annotations."
  (let* ((ver (ibin-parsed-version parsed))
         (fns (ibin-parsed-functions parsed))
         (total-instrs (loop for fn in fns sum (ibin-fn-n-instructions fn)))
         (matched 0))
    (format stream "; -*- Mode: Text -*-~%")
    (format stream "; UNBIN (--disasm-only) of ~A (Genera Ivory FASL v~D, ~D bytes, ~D functions, ~D instructions)~%"
            (or pathname "<stream>") ver (length octets) (length fns) total-instrs)
    (when fn-filter
      (format stream "; Filter: ~S~%" fn-filter))
    (dolist (fn fns)
      (let ((fname (ibin-fn-display-name fn)))
        (when (ibin-fn-match-p fn-filter fname)
          (incf matched)
          (terpri stream)
          (ibin-emit-compiled-fn-disasm fn stream
                                        :annotate annotate
                                        :show-meta t
                                        :include-suffix nil))))
    (when (= matched 0)
      (format stream "~%; (No compiled functions~@[ matching ~S~])~%" fn-filter))
    parsed))

;;; =========================================================================
;;; Fast Index Summary Mode (:summary)
;;; =========================================================================

(defun ibin-fast-summarize-data (val)
  "Fast O(top-level) summary of a top-level data record without walking deep trees."
  (cond
    ((integerp val) (format nil "integer ~D" val))
    ((stringp val) (format nil "string (~D chars) ~A"
                           (length val)
                           (ibin-format-display-string-literal
                            (if (> (length val) 40) (subseq val 0 40) val))))
    ((ibin-array-val-p val)
     (format nil "array dims=~A~@[ numeric-u16=~D~]~@[ elems=~D~]"
             (ibin-format-sem-val (ibin-array-val-dims val))
             (when (ibin-array-val-numeric-words val) (length (ibin-array-val-numeric-words val)))
             (when (ibin-array-val-elements val) (length (ibin-array-val-elements val)))))
    ((consp val)
     (multiple-value-bind (len dotted-p all-ints-p) (ibin-proper-list-info val 50000)
       (if all-ints-p
           (format nil "int-list (~D ints)" len)
           (let ((head-desc (if (consp (car val))
                                (multiple-value-bind (hlen) (ibin-proper-list-info (car val) 1000)
                                  (format nil "list(~D)" hlen))
                                (ibin-format-sem-val (car val)))))
             (format nil "~A (~D items, head=~A)"
                     (if dotted-p "dotted-list" "list")
                     len head-desc)))))
    (t (ibin-format-sem-val val))))

(defun unbin-emit-summary-mode (parsed octets stream &key pathname fn-filter)
  "Emit a fast, concise table-of-contents summary of PARSED (<1s even on 1.87 MB microload-74.ibin)."
  (let* ((ver (ibin-parsed-version parsed))
         (attrs (ibin-parsed-attributes parsed))
         (cmds (ibin-parsed-commands parsed))
         (vals (ibin-parsed-top-level-values parsed))
         (table (ibin-parsed-table parsed))
         (fns (ibin-parsed-functions parsed))
         (total-instrs (loop for fn in fns sum (ibin-fn-n-instructions fn)))
         (total-suffix (loop for fn in fns sum (ibin-compiled-fn-suffix-size fn)))
         (op-counts (make-hash-table :test #'eq))
         (top-forms-summary nil))
    (loop for cmd in cmds
          for val in vals
          for rec-idx from 0
          do (let ((op (when (consp cmd) (car cmd))))
               (case op
                 ((:version :attrs :eof)
                  (incf (gethash op op-counts 0)))
                 (:fdefine
                  (incf (gethash :fdefine op-counts 0)))
                 ((:defvar :defconst :setq :putprop)
                  (incf (gethash op op-counts 0))
                  (let ((sname (ibin-format-sem-val (second val))))
                    (when (ibin-fn-match-p fn-filter sname)
                      (push (format nil "  [~D] (~A ~A)"
                                    rec-idx (string-downcase (symbol-name op)) sname)
                            top-forms-summary))))
                 (:form
                  (incf (gethash :form op-counts 0))
                  (let* ((inner (second val))
                         (head (when (consp inner) (ibin-format-sem-val (car inner))))
                         (arg1 (when (and (consp inner) (consp (cdr inner)))
                                 (let ((a (second inner)))
                                   (if (and (consp a) (ibin-sym-name-equal-p (car a) "QUOTE"))
                                       (ibin-format-sem-val (second a))
                                       (ibin-format-sem-val a)))))
                         (match-names (ibin-command-match-names cmd val)))
                    (when (ibin-fn-match-p fn-filter match-names)
                      (push (if head
                                (format nil "  [~D] (~A~@[ ~A~])" rec-idx head arg1)
                                (format nil "  [~D] form: ~A" rec-idx (ibin-fast-summarize-data inner)))
                            top-forms-summary))))
                 ((:tstore :tstore-init :init-array :init-num-array)
                  (incf (gethash op op-counts 0))
                  (when (or (null fn-filter)
                            (ibin-fn-match-p fn-filter (ibin-command-match-names cmd val)))
                    (push (format nil "  [~D] ~A: ~A"
                                  rec-idx (string-downcase (symbol-name op))
                                  (ibin-fast-summarize-data val))
                          top-forms-summary)))
                 (otherwise
                  (incf (gethash :data op-counts 0))
                  (when (null fn-filter)
                    (push (format nil "  [~D] data: ~A" rec-idx (ibin-fast-summarize-data val))
                          top-forms-summary))))))
    (format stream "File               : ~A~%" (or pathname "<stream>"))
    (format stream "Format             : Genera Ivory FASL v~D~%" ver)
    (format stream "Size               : ~D bytes (~D x 16-bit words)~%"
            (length octets) (floor (length octets) 2))
    (format stream "FASL table slots   : ~D~%" (length table))
    (format stream "Top-level records  : ~D" (length cmds))
    (let ((parts nil))
      (dolist (k '(:fdefine :defvar :defconst :setq :putprop :form
                   :tstore :tstore-init :init-array :init-num-array :data))
        (let ((n (gethash k op-counts 0)))
          (when (> n 0)
            (push (format nil "~A=~D" (symbol-name k) n) parts))))
      (when parts
        (format stream " (~{~A~^, ~})" (nreverse parts)))
      (terpri stream))
    (format stream "Compiled functions : ~D~%" (length fns))
    (format stream "Total instructions : ~D (+ ~D suffix words)~%" total-instrs total-suffix)
    (when fn-filter
      (format stream "Filter             : ~S~%" fn-filter))
    (when (consp attrs)
      (format stream "~%File attributes:~%")
      (loop for (k v) on attrs by #'cddr
            do (format stream "  ~A : ~A~%"
                       (ibin-format-sem-val k)
                       (ibin-format-sem-val v))))
    ;; Compiled functions / methods index
    (let ((matched-fns (remove-if-not (lambda (fn)
                                        (ibin-fn-match-p fn-filter (ibin-fn-display-name fn)))
                                      fns)))
      (format stream "~%Functions / Methods (~D~@[ of ~D~]):~%"
              (length matched-fns)
              (when fn-filter (length fns)))
      (loop for fn in matched-fns
            for idx from 0
            do (let* ((fname (ibin-fn-display-name fn))
                      (ninstr (ibin-fn-n-instructions fn))
                      (suffix (ibin-compiled-fn-suffix-size fn))
                      (info (ibin-extract-fn-extra-info fn))
                      (arglist-str (when (getf info :arglist-present)
                                     (ibin-format-arglist (getf info :arglist)))))
                 (format stream "  [~2D] ~A  (~D instrs, ~D suffix)~@[  args=~A~]~%"
                         idx fname ninstr suffix arglist-str))))
    ;; Top-level forms & data vectors summary
    (let ((forms-list (nreverse top-forms-summary)))
      (when forms-list
        (format stream "~%Top-level forms & data (~D):~%" (length forms-list))
        (dolist (line forms-list)
          (write-string line stream)
          (terpri stream))))
    parsed))

;;; =========================================================================
;;; SI:UNBIN-FILE-Style Detailed Stream & Disassembly Dumper (unbin-container)
;;; =========================================================================

(defun unbin-indent (stream level)
  (dotimes (i (* level 2))
    (write-char #\Space stream)))

(defun unbin-print-node (node level stream table fn-map slot-counter &key (annotate t))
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
         (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter :annotate annotate))
        (:tstore
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-TABLE-STORE" (format nil "   [#o~O]" slot))
           (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter :annotate annotate)))
        (:tstore-init
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-TABLE-STORE-INITIALIZER" (format nil "   [#o~O]" slot))
           (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter :annotate annotate)
           (unbin-print-node (second args) (1+ level) stream table fn-map slot-counter :annotate annotate)))
        (:str
         (let* ((slot (alloc-slot))
                (disp (ibin-bytes-to-display-string (ibin-sform-to-bytes (first args)))))
           (emit-head "BIN-OP-STRING-IMMEDIATE" (format nil "   [#o~O]   ~S" slot disp))))
        (:str-long
         (let* ((slot (alloc-slot))
                (disp (ibin-bytes-to-display-string (ibin-sform-to-bytes (second args)))))
           (emit-head "BIN-OP-STRING" (format nil "   [#o~O]   ~S" slot disp))
           (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter :annotate annotate)))
        (:list
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-LIST-IMMEDIATE"
                      (format nil " (~D)   [#o~O]" (length args) slot))
           (dolist (el args)
             (unbin-print-node el (1+ level) stream table fn-map slot-counter :annotate annotate))))
        (:list-long
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-LIST" (format nil "   [#o~O]" slot))
           (dolist (el args)
             (unbin-print-node el (1+ level) stream table fn-map slot-counter :annotate annotate))))
        (:list*
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-LIST*-IMMEDIATE"
                      (format nil " (~D)   [#o~O]" (length args) slot))
           (dolist (el args)
             (unbin-print-node el (1+ level) stream table fn-map slot-counter :annotate annotate))))
        (:list*-long
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-LIST*" (format nil "   [#o~O]" slot))
           (dolist (el args)
             (unbin-print-node el (1+ level) stream table fn-map slot-counter :annotate annotate))))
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
             (unbin-print-node el (1+ level) stream table fn-map slot-counter :annotate annotate))))
        (:init-list-long
         (let* ((dot-ast (first args))
                (len-ast (second args))
                (elems (cddr args)))
           (emit-head "BIN-OP-INITIALIZE-LIST")
           (unbin-print-node dot-ast (1+ level) stream table fn-map slot-counter :annotate annotate)
           (unbin-print-node len-ast (1+ level) stream table fn-map slot-counter :annotate annotate)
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
             (unbin-print-node el (1+ level) stream table fn-map slot-counter :annotate annotate))))
        (:array
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-ARRAY"
                      (format nil " (~D opts)   [#o~O]" (floor (length (cdr args)) 2) slot))
           (dolist (el args)
             (unbin-print-node el (1+ level) stream table fn-map slot-counter :annotate annotate))))
        (:defconst
         (emit-head "BIN-OP-DEFCONST" (format nil " (~D)" (length args)))
         (dolist (a args) (unbin-print-node a (1+ level) stream table fn-map slot-counter :annotate annotate)))
        (:defvar
         (emit-head "BIN-OP-DEFVAR" (format nil " (~D)" (length args)))
         (dolist (a args) (unbin-print-node a (1+ level) stream table fn-map slot-counter :annotate annotate)))
        (:make-instance
         (emit-head "BIN-OP-MAKE-INSTANCE-IMMEDIATE" (format nil " (~D)" (length (cdr args))))
         (dolist (a args) (unbin-print-node a (1+ level) stream table fn-map slot-counter :annotate annotate)))
        (:embedded-const
         (let ((off (first args))
               (dtp-idx (second args)))
           (emit-head "BIN-OP-EMBEDDED-CONSTANT-IMMEDIATE"
                      (format nil "   ~A cca+~D (fn+~D)"
                              (svref +ibin-embedded-const-dtps+ (logand dtp-idx 7))
                              off (- off 2)))))
        (:form
         (emit-head "BIN-OP-FORM")
         (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter :annotate annotate))
        (:eof
         (emit-head "BIN-OP-EOF"))
        (:attrs
         (emit-head "BIN-OP-FILE-ATTRIBUTE-LIST")
         (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter :annotate annotate))
        (:version
         (emit-head "BIN-OP-FORMAT-VERSION")
         (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter :annotate annotate))
        (:sym
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-SYMBOL" (format nil "   [#o~O]   ~A" slot (lookup slot)))
           (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter :annotate annotate)))
        (:psym
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-PACKAGE-SYMBOL" (format nil "   [#o~O]   ~A" slot (lookup slot)))
           (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter :annotate annotate)
           (unbin-print-node (second args) (1+ level) stream table fn-map slot-counter :annotate annotate)))
        (:pkg
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-PACKAGE" (format nil "   [#o~O]   ~A" slot (lookup slot)))
           (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter :annotate annotate)))
        (:int
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-INTEGER" (format nil "   [#o~O]   ~A" slot (lookup slot)))
           (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter :annotate annotate)))
        (:neg-int
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-NEGATIVE-INTEGER" (format nil "   [#o~O]   ~A" slot (lookup slot)))
           (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter :annotate annotate)))
        (:ratio
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-RATIO" (format nil "   [#o~O]   ~A" slot (lookup slot)))
           (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter :annotate annotate)
           (unbin-print-node (second args) (1+ level) stream table fn-map slot-counter :annotate annotate)))
        (:float
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-FLOAT" (format nil "   [#o~O]" slot))
           (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter :annotate annotate)
           (unbin-print-node (second args) (1+ level) stream table fn-map slot-counter :annotate annotate)))
        (:neg-float
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-NEGATIVE-FLOAT" (format nil "   [#o~O]" slot))
           (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter :annotate annotate)
           (unbin-print-node (second args) (1+ level) stream table fn-map slot-counter :annotate annotate)))
        (:vcell
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-VALUE-CELL-LOCATION"
                      (format nil "   [#o~O]   ~A" slot (lookup slot)))
           (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter :annotate annotate)))
        (:fdef
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-FDEFINITION-LOCATION"
                      (format nil "   [#o~O]   ~A" slot (lookup slot)))
           (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter :annotate annotate)))
        (:fdefine
         (emit-head "BIN-OP-FDEFINE")
         (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter :annotate annotate)
         (unbin-print-node (second args) (1+ level) stream table fn-map slot-counter :annotate annotate))
        (:setq
         (emit-head "BIN-OP-SETQ")
         (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter :annotate annotate)
         (unbin-print-node (second args) (1+ level) stream table fn-map slot-counter :annotate annotate))
        (:putprop
         (emit-head "BIN-OP-PUTPROP")
         (dolist (a args) (unbin-print-node a (1+ level) stream table fn-map slot-counter :annotate annotate)))
        (:init-array
         (emit-head "BIN-OP-INITIALIZE-ARRAY")
         (dolist (a args) (unbin-print-node a (1+ level) stream table fn-map slot-counter :annotate annotate)))
        (:init-ret-array
         (emit-head "BIN-OP-INITIALIZE-AND-RETURN-ARRAY")
         (dolist (a args) (unbin-print-node a (1+ level) stream table fn-map slot-counter :annotate annotate)))
        (:init-num-array
         (emit-head "BIN-OP-INITIALIZE-NUMERIC-ARRAY"
                    (format nil "   (~D u16 words)" (length (cddr args))))
         (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter :annotate annotate)
         (unbin-print-node (second args) (1+ level) stream table fn-map slot-counter :annotate annotate))
        (:init-ret-num-array
         (emit-head "BIN-OP-INITIALIZE-AND-RETURN-NUMERIC-ARRAY"
                    (format nil "   (~D u16 words)" (length (cddr args))))
         (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter :annotate annotate)
         (unbin-print-node (second args) (1+ level) stream table fn-map slot-counter :annotate annotate))
        (:conv-float-array
         (emit-head "BIN-OP-CONVERT-ARRAY-TO-FLOATING")
         (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter :annotate annotate))
        (:schar
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-SMALL-CHARACTER" (format nil "   [#o~O]   ~A" slot (lookup slot)))
           (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter :annotate annotate)))
        (:char
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-CHARACTER" (format nil "   [#o~O]   ~A" slot (lookup slot)))
           (dolist (a args) (unbin-print-node a (1+ level) stream table fn-map slot-counter :annotate annotate))))
        (:cstyle
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-CHARACTER-STYLE" (format nil "   [#o~O]" slot))
           (dolist (a args) (unbin-print-node a (1+ level) stream table fn-map slot-counter :annotate annotate))))
        (:cset
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-CHARACTER-SET" (format nil "   [#o~O]" slot))
           (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter :annotate annotate)))
        (:extnum
         (let ((slot (alloc-slot)))
           (emit-head "BIN-OP-EXTENDED-NUMBER" (format nil "   [#o~O]" slot))
           (dolist (a args) (unbin-print-node a (1+ level) stream table fn-map slot-counter :annotate annotate))))
        (:fix32
         (emit-head "BIN-OP-32-BIT-FIXNUM"
                    (format nil "   ~D (#x~8,'0X)" (first args) (logand (first args) #xFFFFFFFF))))
        (:native-insn
         (let ((u (logand (first args) #xFFFFFFFF)))
           (emit-head "BIN-OP-NATIVE-INSTRUCTION"
                      (format nil "   #x~8,'0X  ; AXP: ~A" u (decode-alpha-axp-instruction u)))))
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
         (unbin-print-node (first args) (1+ level) stream table fn-map slot-counter :annotate annotate)
         (unbin-print-node (second args) (1+ level) stream table fn-map slot-counter :annotate annotate))
        (:compiled-fn
         (let* ((slot (alloc-slot))
                (sname (first args))
                (fn (gethash sname fn-map))
                (total (ibin-compiled-fn-total-size fn))
                (suffix (ibin-compiled-fn-suffix-size fn))
                (ninstr (- total suffix 2))
                (fname (ibin-fn-display-name fn)))
           (emit-head "BIN-OP-I-COMPILED-FUNCTION"
                      (format nil "   [#o~O]   ~A ~A (total=~D instrs=~D suffix=~D)"
                              slot sname fname total ninstr suffix))
           (unbin-print-node (ibin-compiled-fn-total-size-ast fn) (1+ level) stream table fn-map slot-counter :annotate annotate)
           (unbin-print-node (ibin-compiled-fn-suffix-size-ast fn) (1+ level) stream table fn-map slot-counter :annotate annotate)
           (unbin-print-node (ibin-compiled-fn-name-storage-ast fn) (1+ level) stream table fn-map slot-counter :annotate annotate)
           ;; Advance slot-counter through any FASL expressions embedded inside the function's words
           (let ((wattrs (ibin-compiled-fn-word-attrs fn))
                 (words (ibin-compiled-fn-words fn)))
             (dotimes (i (length words))
               (let ((attr (when wattrs (gethash i wattrs))))
                 (when (and attr (eq (getf attr :kind) :fasl))
                   (unbin-indent stream (1+ level))
                   (format stream "; word[~D] FASL operand:~%" i)
                   (unbin-print-node (getf attr :expr) (+ level 2) stream table fn-map slot-counter :annotate annotate))))
             ;; Normalized column-0 disassembly header & consistent 2-space disassembly indent
             (ibin-emit-compiled-fn-disasm fn stream
                                           :annotate annotate
                                           :show-meta nil
                                           :include-suffix t))))
        (otherwise
         (emit-head (format nil "~S" node)))))))

(defun ibin-vlm-pathname-p (pathname)
  (when pathname
    (let ((s (string-upcase (princ-to-string pathname))))
      (not (null (search ".VBIN" s))))))

(defun ibin-ast-has-native-insn-p (node)
  (cond
    ((not (consp node)) nil)
    ((eq (car node) :native-insn) t)
    (t (some #'ibin-ast-has-native-insn-p (cdr node)))))

(defun ibin-vlm-stream-p (parsed &optional pathname)
  "Return T if PARSED or PATHNAME indicates an OpenGenera / VLM .VBIN FASL."
  (or (ibin-vlm-pathname-p pathname)
      (some #'ibin-ast-has-native-insn-p (ibin-parsed-commands parsed))
      (some (lambda (fn)
              (let ((words (ibin-compiled-fn-words fn))
                    (wattrs (ibin-compiled-fn-word-attrs fn)))
                (or (when wattrs
                      (block found
                        (maphash (lambda (k v)
                                   (declare (ignore k))
                                   (when (and (listp v) (eq (getf v :kind) :fasl)
                                              (ibin-ast-has-native-insn-p (getf v :expr)))
                                     (return-from found t)))
                                 wattrs)
                        nil))
                    (loop for i from 0 below (length words)
                          for w = (aref words i)
                          for dtp = (ivory-word-dtp w)
                          thereis (or (= dtp #o41)
                                      (and (>= dtp #o60)
                                           (or (= (ldb (byte 8 10) (ivory-word-even-hw w)) #o016)
                                               (= (ldb (byte 8 10) (ivory-word-odd-hw w)) #o016))))))))
            (ibin-parsed-functions parsed))))

(defun unbin-container (octets stream &key pathname (mode :raw) fn-filter (annotate nil annotate-supplied-p))
  "Inspect/dump a Genera .IBIN / .VBIN / .SYNC FASL container OCTETS to STREAM.
Modes:
  :raw         — Default Genera SI:UNBIN-FILE structural tree + normalized Ivory disassembly.
  :forms       — Compact reconstructed Lisp top-level forms + normalized annotated disassembly.
  :disasm-only — Compiled functions, flavor methods & closures only with metadata & annotations.
  :summary     — Fast concise table of contents (version, counts, functions, forms/data vectors).
Options:
  :fn-filter   — NIL, pattern string, or list of pattern strings (case-insensitive substring or `*` glob).
  :annotate    — Boolean controlling inline Ivory annotations (default T in all disassembly modes)."
  (let* ((parsed (parse-ibin-stream octets))
         (eff-annotate (if annotate-supplied-p annotate (not (eq mode :summary))))
         (*ivory-vlm-mode* (or *ivory-vlm-mode* (ibin-vlm-stream-p parsed pathname))))
    (ecase mode
      (:forms
       (unbin-emit-forms-mode parsed octets stream
                              :pathname pathname
                              :fn-filter fn-filter
                              :annotate eff-annotate))
      (:disasm-only
       (unbin-emit-disasm-only-mode parsed octets stream
                                    :pathname pathname
                                    :fn-filter fn-filter
                                    :annotate eff-annotate))
      (:summary
       (unbin-emit-summary-mode parsed octets stream
                                :pathname pathname
                                :fn-filter fn-filter))
      (:raw
       (let* ((table (ibin-parsed-table parsed))
              (fn-map (make-hash-table :test #'eq))
              (slot-counter (list 0))
              (null-stream (make-broadcast-stream)))
         (dolist (fn (ibin-parsed-functions parsed))
           (setf (gethash (ibin-compiled-fn-sec-name fn) fn-map) fn))
         (format stream "; -*- Mode: Text -*-~%")
         (format stream "; UNBIN of ~A (Genera Ivory FASL v~D, ~D bytes, ~D table slots, ~D functions)~%~%"
                 (or pathname "<stream>")
                 (ibin-parsed-version parsed)
                 (length octets)
                 (length table)
                 (length (ibin-parsed-functions parsed)))
         (loop for cmd in (ibin-parsed-commands parsed)
               for val in (ibin-parsed-top-level-values parsed)
               do (let* ((op (when (consp cmd) (car cmd)))
                         (keep (or (null fn-filter)
                                   (member op '(:version :attrs :eof))
                                   (ibin-fn-match-p fn-filter (ibin-command-match-names cmd val)))))
                    ;; Always walk every command so slot-counter stays exact!
                    (unbin-print-node cmd 0 (if keep stream null-stream) table fn-map slot-counter
                                      :annotate eff-annotate)))
         (when (ibin-parsed-trailing-bytes parsed)
           (format stream "~%; Trailing bytes after BIN-OP-EOF: ~D~%"
                   (length (ibin-parsed-trailing-bytes parsed))))
         parsed)))))

(let ((fmt (make-instance 'ibin-fasl-format)))
  (register-format fmt)
  (setf (gethash :vbin-fasl *formats*) fmt))
