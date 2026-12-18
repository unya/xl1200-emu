;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: IVASM.CORE; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; ir.lisp — S-expression reader, module/section IR structures, and normalization.

(in-package "IVASM.CORE")

(defstruct ir-fixup
  (word-index 0 :type integer)
  (slot :even)         ; :even, :odd, :fullword, :data32
  (kind :branch)       ; :branch, :call-target, :vma-ref, :rel-word, :lo16, :hi16
  (target nil)
  (vma 0 :type integer)
  (extra nil)
  (section nil))       ; Owning section base-vma or identifier for intra-section :rel-word fixups

(defstruct ir-section
  (name :code)
  (vma 0 :type integer)
  (forms nil)          ; Parsed source forms (for assembly)
  (words nil)          ; Vector of encoded 40-bit integers
  (word-attrs nil)     ; Optional hash-table (word-idx -> plist) for .ibin reloc/FASL attrs
  (meta nil))          ; Format-specific metadata plist

(defstruct ir-module
  (arch :ivory-rev4)
  (format :raw-words)
  (entry nil)          ; Symbolic label or integer VMA
  (meta nil)           ; Format-specific metadata plist
  (sections nil))      ; List of IR-SECTION

(defun parse-section-form (form)
  (unless (and (consp form)
               (symbolp (car form))
               (string-equal (symbol-name (car form)) "SECTION"))
    (error "Expected (section ...), got ~S" form))
  (let ((vma 0)
        (name :code)
        (meta nil)
        (tail (cdr form)))
    (loop while (and (consp tail) (keywordp (car tail)))
          do (let* ((k (pop tail))
                    (v (if (consp tail) (pop tail)
                           (error "Missing value for keyword ~S in section" k))))
               (case k
                 (:vma (setf vma v))
                 (:name (setf name v))
                 (:meta (setf meta v))
                 (otherwise (setf meta (list* k v meta))))))
    (make-ir-section :name name :vma vma :meta meta :forms tail)))

(defun parse-module-form (form)
  (unless (and (consp form)
               (symbolp (car form))
               (string-equal (symbol-name (car form)) "MODULE"))
    (error "Expected top-level (module ...), got ~S" form))
  (let ((arch :ivory-rev4)
        (fmt :raw-words)
        (entry nil)
        (meta nil)
        (sections nil)
        (tail (cdr form)))
    (loop while (and (consp tail) (keywordp (car tail)))
          do (let* ((k (pop tail))
                    (v (if (consp tail) (pop tail)
                           (error "Missing value for keyword ~S in module" k))))
               (case k
                 (:arch (setf arch v))
                 (:format (setf fmt v))
                 (:entry (setf entry v))
                 (:meta (setf meta v))
                 (otherwise (setf meta (list* k v meta))))))
    (dolist (item tail)
      (cond
        ((and (consp item) (symbolp (car item))
              (string-equal (symbol-name (car item)) "SECTION"))
         (push (parse-section-form item) sections))
        ((and (consp item) (symbolp (car item))
              (string-equal (symbol-name (car item)) "INCLUDE"))
         ;; Handled by read-module-file; keep marker if parsed directly
         (push item sections))
        (t
         (error "Unexpected top-level form inside module: ~S" item))))
    (make-ir-module :arch arch
                    :format fmt
                    :entry entry
                    :meta meta
                    :sections (nreverse sections))))

(defun read-all-forms-from-stream (stream)
  (let ((eof (gensym "EOF"))
        (forms nil))
    (let (#-genera (*read-eval* nil))
      (loop for f = (read stream nil eof)
            until (eq f eof)
            do (push f forms)))
    (nreverse forms)))

(defun expand-file-includes (forms base-dir)
  "Expand (:include \"relpath.lisp\") or (include \"relpath.lisp\") forms recursively."
  (let ((out nil))
    (dolist (f forms (nreverse out))
      (cond
        ((and (consp f) (symbolp (car f))
              (member (string-upcase (symbol-name (car f))) '("INCLUDE" ":INCLUDE") :test #'string=))
         (let* ((rel (second f))
                (path (merge-pathnames rel base-dir))
                (sub-dir (make-pathname :name nil :type nil :defaults path)))
           (with-open-file (in path :direction :input)
             (dolist (sf (expand-file-includes (read-all-forms-from-stream in) sub-dir))
               (push sf out)))))
        ((and (consp f) (symbolp (car f))
              (member (string-upcase (symbol-name (car f))) '("MODULE" "SECTION") :test #'string=))
         ;; Recursively expand includes inside module/section bodies
         (let ((head (car f))
               (tail (cdr f))
               (prefix nil))
           (loop while (and (consp tail) (keywordp (car tail)))
                 do (push (pop tail) prefix)
                    (when (consp tail) (push (pop tail) prefix)))
           (push (cons head (nconc (nreverse prefix) (expand-file-includes tail base-dir))) out)))
        (t
         (push f out))))))

(defun read-module-file (pathname)
  (let ((base-dir (make-pathname :name nil :type nil :defaults (truename pathname))))
    (with-open-file (in pathname :direction :input)
      (let* ((raw (read-all-forms-from-stream in))
             (expanded (expand-file-includes raw base-dir)))
        (unless (= (length expanded) 1)
          (error "Expected single (module ...) form in ~A, got ~D forms" pathname (length expanded)))
        (parse-module-form (first expanded))))))
