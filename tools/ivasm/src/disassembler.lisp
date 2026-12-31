;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: IVASM.CORE; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; disassembler.lisp — Generic disassembler, composable annotation context & canonical S-expression pretty-printer.

(in-package "IVASM.CORE")

(defstruct disasm-context
  "Composable per-region annotation context for disassemblers.
Callers (e.g. formats/ibin-fasl.lisp) may populate any combination of the lookup
tables (hash-table or alist) and/or supply a custom ANNOTATOR callback:
  (funcall annotator word vma index &key slot halfword attr context)
    -> NIL, string, or list of strings."
  (base-vma 0 :type integer)
  (n-instructions nil)
  (fn-name nil)
  (arglist nil)
  (constants nil)
  (open-coded-constants nil)
  (locals nil)
  (ivars nil)
  (lexvars nil)
  (labels nil)
  (annotator nil)
  (annotate-p t)
  (indent "  " :type string))

(defun disassemble-container (octets &key (format :raw-words) (arch :ivory-rev4))
  "Parse raw OCTETS using container FORMAT and return an IR-MODULE."
  (let ((fmt (find-format format)))
    (read-container fmt octets :arch arch)))

(defun normalize-disasm-indent (lines indent)
  "Replace standard leading 2-space prefix in LINES with INDENT."
  (if (string= indent "  ")
      lines
      (mapcar (lambda (ln)
                (if (and (>= (length ln) 2) (string= ln "  " :end1 2))
                    (concatenate 'string indent (subseq ln 2))
                    (concatenate 'string indent ln)))
              lines)))

(defun disassemble-words (words &key (base-vma 0) (arch :ivory-rev4)
                                meta word-attrs context annotator
                                (annotate nil annotate-p)
                                (indent nil indent-p))
  "Decode WORDS vector at BASE-VMA into a list of formatted disassembly lines.
Accepts optional DISASM-CONTEXT, ANNOTATOR callback, ANNOTATE toggle, and INDENT prefix."
  (let* ((arch-obj (if (typep arch 'target-architecture)
                       arch
                       (find-architecture arch)))
         (eff-base (if (and context (= base-vma 0)
                            (/= (disasm-context-base-vma context) 0))
                       (disasm-context-base-vma context)
                       base-vma))
         (eff-indent (cond
                       (indent-p (or indent ""))
                       (context (or (disasm-context-indent context) "  "))
                       (t "  ")))
         (base-meta (if (listp meta) meta nil))
         (eff-meta (append
                    (when context (list :context context))
                    (when annotator (list :annotator annotator))
                    (when annotate-p (list :annotate annotate))
                    (list :indent eff-indent)
                    (when (and context (disasm-context-n-instructions context)
                               (not (getf base-meta :n-instructions)))
                      (list :n-instructions (disasm-context-n-instructions context)))
                    base-meta)))
    (if (member (arch-name arch-obj) '(:ivory-rev4 :ivory-vlm) :test #'eq)
        (arch-decode-region arch-obj words eff-base
                            :meta eff-meta
                            :word-attrs word-attrs)
        (normalize-disasm-indent
         (arch-decode-region arch-obj words eff-base
                             :meta base-meta
                             :word-attrs word-attrs)
         eff-indent))))

(defun format-disassembly (words stream &key (base-vma 0) (arch :ivory-rev4)
                                 meta word-attrs context annotator
                                 (annotate nil annotate-p)
                                 (indent nil indent-p)
                                 header)
  "Write disassembled WORDS (plus optional HEADER line) to STREAM using normalized INDENT.
When STREAM is NIL, returns the formatted output as a string."
  (let* ((eff-indent (cond
                       (indent-p (or indent ""))
                       (context (or (disasm-context-indent context) "  "))
                       (t "  ")))
         (lines (if annotate-p
                    (disassemble-words words :base-vma base-vma :arch arch
                                             :meta meta :word-attrs word-attrs
                                             :context context :annotator annotator
                                             :annotate annotate :indent eff-indent)
                    (disassemble-words words :base-vma base-vma :arch arch
                                             :meta meta :word-attrs word-attrs
                                             :context context :annotator annotator
                                             :indent eff-indent))))
    (flet ((emit (out)
             (when (and header (> (length header) 0))
               (write-string eff-indent out)
               (write-string header out)
               (terpri out))
             (dolist (line lines)
               (write-string line out)
               (terpri out))))
      (if stream
          (progn (emit stream) nil)
          (with-output-to-string (out) (emit out))))))

(defun write-meta-plist (meta stream)
  (let ((*print-case* :downcase)
        (*print-pretty* nil)
        (*print-base* 10)
        (*print-radix* nil)
        (*print-circle* nil)
        (*print-length* nil)
        (*print-level* nil))
    (write-char #\( stream)
    (loop for (k v) on meta by #'cddr
          for first = t then nil
          do (unless first (write-char #\Space stream))
             (prin1 k stream)
             (write-char #\Space stream)
             (cond
               ((integerp v) (format stream "#x~X" v))
               ((and (consp v) (every #'integerp v))
                (write-char #\( stream)
                (loop for x in v for f2 = t then nil
                      do (unless f2 (write-char #\Space stream))
                         (format stream "#x~X" x))
                (write-char #\) stream))
               (t (prin1 v stream))))
    (write-char #\) stream)))

(defun disassemble-to-string (module &key (annotate nil annotate-p) context annotator (indent nil indent-p))
  "Render an IR-MODULE as canonical cl:read S-expression assembly text."
  (let ((arch (find-architecture (ir-module-arch module))))
    (with-output-to-string (out)
      (let ((*print-case* :downcase)
            (*print-pretty* nil)
            (*print-base* 10)
            (*print-radix* nil)
            (*print-circle* nil)
            (*print-length* nil)
            (*print-level* nil))
        (format out "(module :arch ~S :format ~S"
                (ir-module-arch module) (ir-module-format module))
        (when (ir-module-entry module)
          (if (integerp (ir-module-entry module))
              (format out " :entry #x~8,'0X" (ir-module-entry module))
              (format out " :entry ~S" (ir-module-entry module))))
        (when (ir-module-meta module)
          (format out "~%        :meta ")
          (write-meta-plist (ir-module-meta module) out))
        (terpri out)
        (dolist (sec (ir-module-sections module))
          (format out "  (section :vma #x~8,'0X :name ~S"
                  (ir-section-vma sec) (ir-section-name sec))
          (when (ir-section-meta sec)
            (format out " :meta ")
            (write-meta-plist (ir-section-meta sec) out))
          (terpri out)
          (let ((lines (if (or annotate-p context annotator indent-p)
                           (apply #'disassemble-words (ir-section-words sec)
                                  :base-vma (ir-section-vma sec)
                                  :arch arch
                                  :meta (ir-section-meta sec)
                                  :word-attrs (ir-section-word-attrs sec)
                                  :context context
                                  :annotator annotator
                                  (append (when annotate-p (list :annotate annotate))
                                          (when indent-p (list :indent indent))))
                           (arch-decode-region arch (ir-section-words sec) (ir-section-vma sec)
                                               :meta (ir-section-meta sec)
                                               :word-attrs (ir-section-word-attrs sec)))))
            (dolist (line lines)
              (write-string line out)
              (terpri out)))
          (format out "  )~%"))
        (format out ")~%")))))

(defun disassemble-file-to-string (pathname &key (format :raw-words) (arch :ivory-rev4)
                                            (annotate nil annotate-p) context annotator (indent nil indent-p))
  (let* ((octets (read-file-octets pathname))
         (mod (disassemble-container octets :format format :arch arch)))
    (apply #'disassemble-to-string mod
           :context context
           :annotator annotator
           (append (when annotate-p (list :annotate annotate))
                   (when indent-p (list :indent indent))))))
