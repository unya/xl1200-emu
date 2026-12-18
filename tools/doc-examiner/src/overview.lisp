;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: DOC-EXAMINER; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; overview.lisp — Authentic Document Examiner "Show Overview" interactive grapher
;;;;                 using McCLIM's clim:format-graph-from-roots.

(in-package "DOC-EXAMINER")

(defun record-direct-children (db rec &key (limit 24))
  "Extract direct structural child records referenced by REC."
  (when (and db rec)
    (doc-convert.sab:ensure-sab-record-loaded rec)
    (let ((contents (or (doc-convert.sab:sab-record-field rec "CONTENTS")
                        (doc-convert.sab:sab-record-field rec "OPERATION")))
          (seen (make-hash-table :test #'eq))
          (children '()))
      (setf (gethash rec seen) t)
      (labels ((scan (items)
                 (dolist (el items)
                   (cond
                     ((doc-convert.sab:sab-ref-p el)
                      (let ((target (doc-convert.db:db-resolve-ref db el)))
                        (when (and target (not (gethash target seen))
                                   (< (length children) limit))
                          (setf (gethash target seen) t)
                          (push target children))))
                     ((doc-convert.sab:sab-envr-p el)
                      (scan (doc-convert.sab:sab-envr-contents el)))))))
        (when (listp contents)
          (scan contents)))
      (nreverse children))))

(defun render-overview-graph (pane style db root-rec)
  "Render an interactive clickable Document Examiner overview graph rooted at ROOT-REC."
  (stream-increment-cursor-position pane 0 10)
  (setf (stream-cursor-position pane) (values 14 (nth-value 1 (stream-cursor-position pane))))
  (with-style-ink (pane style :foreground)
    (with-style-text (pane style :h1)
      (format pane "Overview: ~A~%" (doc-convert.sab:sab-record-title root-rec))))
  (draw-horizontal-rule pane style)
  (stream-increment-cursor-position pane 0 8)
  (setf (stream-cursor-position pane) (values 14 (nth-value 1 (stream-cursor-position pane))))
  (format-graph-from-roots
   (list root-rec)
   (lambda (rec stream)
     (surrounding-output-with-border (stream :ink (style-ink style :border)
                                             :background (style-ink style :code-bg)
                                             :filled t
                                             :padding 4)
       (with-style-text (stream style :body)
         (present rec 'doc-record :stream stream))))
   (lambda (rec)
     (record-direct-children db rec :limit 16))
   :stream pane
   :orientation :horizontal
   :cutoff-depth 2
   :merge-duplicates t
   :duplicate-test #'eq
   :arc-drawer (lambda (stream from-obj to-obj x1 y1 x2 y2)
                 (declare (ignore from-obj to-obj))
                 (draw-line* stream x1 y1 x2 y2 :ink (style-ink style :rule) :line-thickness 1))
   :generation-separation 36
   :within-generation-separation 10)
  (terpri pane))
