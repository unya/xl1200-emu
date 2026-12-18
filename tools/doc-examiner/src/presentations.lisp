;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: DOC-EXAMINER; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; presentations.lisp — CLIM presentation types for Document Examiner objects.

(in-package "DOC-EXAMINER")

;;; Forward accessor declarations for frame slots used by ACCEPT methods
(defgeneric dex-db (frame))
(defgeneric dex-style (frame))

(define-presentation-type doc-record ()
  :inherit-from 't)

(define-presentation-method present (object (type doc-record) stream view &key)
  (declare (ignore view))
  (let* ((st (if (boundp '*application-frame*)
                 (dex-style *application-frame*)
                 (find-style *default-style-name*)))
         (title (doc-convert.sab:sab-record-title object))
         (rtype (doc-convert.sab:sab-sym-name-upcase (doc-convert.sab:sab-record-type object))))
    (with-style-ink (stream st :foreground)
      (write-string title stream))
    (unless (member rtype '("SECTION" "SUBSECTION" "SUBSUBSECTION" "CHAPTER" "SCRIPT")
                    :test #'string=)
      (with-style-ink (stream st :muted)
        (with-style-text (stream st :meta)
          (format stream " [~A]" (string-downcase rtype)))))))

(define-presentation-method accept ((type doc-record) stream view &key)
  (declare (ignore view))
  (let* ((db (and (boundp '*application-frame*) (dex-db *application-frame*)))
         (recs (when db (doc-convert.db:doc-db-records db))))
    (if recs
        (multiple-value-bind (obj success string)
            (completing-from-suggestions (stream :partial-completers '(#\Space #\- #\:))
              (dolist (r recs)
                (suggest (doc-convert.sab:sab-record-title r) r)))
          (declare (ignore success))
          (or obj
              (and string (doc-convert.db:db-find-topic db string))
              (input-not-of-required-type string type)))
        (let ((s (accept 'string :stream stream :prompt nil)))
          (input-not-of-required-type s type)))))

(define-presentation-type doc-xref ()
  :inherit-from 't)

(define-presentation-method present (object (type doc-xref) stream view &key)
  (declare (ignore view))
  ;; OBJECT is (label . target-record-or-nil)
  (let* ((st (if (boundp '*application-frame*)
                 (dex-style *application-frame*)
                 (find-style *default-style-name*)))
         (label (car object)))
    (with-style-ink (stream st :link)
      (surrounding-output-with-border (stream :shape :underline
                                              :ink (style-ink st :rule)
                                              :move-cursor t)
        (write-string label stream)))))

(define-presentation-type style-keyword ()
  :inherit-from 'keyword)

(define-presentation-method present (object (type style-keyword) stream view &key)
  (declare (ignore view))
  (let ((st (find-style object)))
    (write-string (if st (style-label st) (string-downcase (symbol-name object))) stream)))

(define-presentation-method accept ((type style-keyword) stream view &key)
  (declare (ignore view))
  (multiple-value-bind (obj success string)
      (completing-from-suggestions (stream)
        (dolist (st (list-styles))
          (suggest (string-downcase (symbol-name (style-name st))) (style-name st))
          (suggest (style-label st) (style-name st))))
    (declare (ignore success))
    (or obj (input-not-of-required-type string type))))
