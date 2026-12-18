;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: IVASM.CORE; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; assembler.lisp — Multi-pass assembler (macro expansion, layout, fixup resolution).

(in-package "IVASM.CORE")

(defun normalize-label-key (sym)
  (cond
    ((symbolp sym) (string-upcase (symbol-name sym)))
    ((stringp sym) (string-upcase sym))
    (t (error "Invalid label designator: ~S" sym))))

(defun expand-forms-recursive (arch forms env)
  (let ((out nil))
    (dolist (f forms (nreverse out))
      (multiple-value-bind (expanded changed-p)
          (arch-expand-macro arch f env)
        (if changed-p
            (dolist (ef (expand-forms-recursive arch expanded env))
              (push ef out))
            (push f out))))))

(defun assemble-module (module &key format-override)
  "Assemble IR-MODULE across all sections, resolving labels and fixups.
Returns (values assembled-module octets)."
  (let* ((arch (find-architecture (ir-module-arch module)))
         (fmt-key (or format-override (ir-module-format module)))
         (fmt (find-format fmt-key))
         (isolated-sections-p (eq fmt-key :ibin-fasl))
         (symtab (make-hash-table :test #'equal))
         (env (make-hash-table :test #'equal))
         (section-fixups nil))
    ;; Pass 1: Macro expansion + layout & encoding per section (collects labels)
    (dolist (sec (ir-module-sections module))
      (let* ((sec-symtab (if isolated-sections-p
                             (make-hash-table :test #'equal)
                             symtab))
             (expanded (expand-forms-recursive arch (ir-section-forms sec) env)))
        (multiple-value-bind (words fixups word-attrs)
            (arch-pack-section-items arch expanded (ir-section-vma sec) sec-symtab)
          (setf (ir-section-words sec) words)
          (setf (ir-section-word-attrs sec) word-attrs)
          (dolist (fx fixups)
            (setf (ir-fixup-section fx) (ir-section-vma sec)))
          (push (list sec fixups sec-symtab) section-fixups))))
    ;; Pass 2: Resolve all fixups
    (dolist (triple (nreverse section-fixups))
      (destructuring-bind (sec fixups sec-symtab) triple
        (dolist (fx fixups)
          (arch-resolve-fixup arch fx (ir-section-words sec) sec-symtab))))
    ;; Resolve module entry label if symbolic
    (let ((entry (ir-module-entry module)))
      (when (and entry (not (integerp entry)))
        (let ((loc (gethash (normalize-label-key entry) symtab)))
          (unless loc
            (error "Undefined module :entry label ~S" entry))
          (setf (ir-module-entry module) (car loc)))))
    ;; Resolve symbolic :entry labels in :meta (:commands ...) for .flod overlays
    (let* ((meta (ir-module-meta module))
           (cmds (and (listp meta) (getf meta :commands))))
      (when cmds
        (let ((resolved-cmds
                (mapcar (lambda (cmd)
                          (let ((centry (getf cmd :entry)))
                            (if (and centry (not (integerp centry)))
                                (let ((loc (gethash (normalize-label-key centry) symtab)))
                                  (unless loc
                                    (error "Undefined :commands :entry label ~S" centry))
                                  (let ((copy (copy-list cmd)))
                                    (setf (getf copy :entry) (car loc))
                                    copy))
                                cmd)))
                        cmds)))
          (let ((new-meta (copy-list meta)))
            (setf (getf new-meta :commands) resolved-cmds)
            (setf (ir-module-meta module) new-meta)))))
    (values module (write-container fmt module))))

(defun assemble-string (text &key format-override)
  (with-input-from-string (in text)
    (let ((forms (read-all-forms-from-stream in)))
      (unless (= (length forms) 1)
        (error "Expected single (module ...) form, got ~D" (length forms)))
      (assemble-module (parse-module-form (first forms))
                       :format-override format-override))))

(defun assemble-file (pathname &key format-override)
  (assemble-module (read-module-file pathname) :format-override format-override))
