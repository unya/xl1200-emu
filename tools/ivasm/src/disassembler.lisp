;;;; SPDX-License-Identifier: MIT
;;;; disassembler.lisp — Generic disassembler & canonical S-expression pretty-printer.

(in-package #:ivasm.core)

(defun disassemble-container (octets &key (format :raw-words) (arch :ivory-rev4))
  "Parse raw OCTETS using container FORMAT and return an IR-MODULE."
  (let ((fmt (find-format format)))
    (read-container fmt octets :arch arch)))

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

(defun disassemble-to-string (module)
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
          (dolist (line (arch-decode-region arch (ir-section-words sec) (ir-section-vma sec)
                                            :meta (ir-section-meta sec)
                                            :word-attrs (ir-section-word-attrs sec)))
            (write-string line out)
            (terpri out))
          (format out "  )~%"))
        (format out ")~%")))))

(defun disassemble-file-to-string (pathname &key (format :raw-words) (arch :ivory-rev4))
  (let* ((octets (read-file-octets pathname))
         (mod (disassemble-container octets :format format :arch arch)))
    (disassemble-to-string mod)))
