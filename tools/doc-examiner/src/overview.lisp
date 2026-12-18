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

(defstruct (toc-entry (:constructor make-toc-entry
                           (record depth has-children-p last-sibling-p ancestors-last)))
  "One node in a flattened hierarchical Table of Contents tree for Current Candidates."
  record
  (depth 0 :type fixnum)
  (has-children-p nil)
  (last-sibling-p nil)
  (ancestors-last nil))

(defun candidate-record (item)
  "Extract the underlying SAB-RECORD from either a plain SAB-RECORD or a TOC-ENTRY."
  (if (toc-entry-p item)
      (toc-entry-record item)
      item))

(defun build-toc-tree (db root-rec &key (max-depth 4) (max-nodes 500))
  "Build a flattened depth-first Table of Contents tree rooted at ROOT-REC,
mirroring Symbolics Document Examiner's CALLER-LIST-TO-ITEM-LIST.
Returns a list of TOC-ENTRY structs with depth and tree-connector metadata."
  (when (and db root-rec)
    (let ((seen (make-hash-table :test #'eq))
          (count 0)
          (acc '()))
      (labels ((visit (rec depth last-p ancestors-last)
                 (when (and rec (< count max-nodes) (not (gethash rec seen)))
                   (setf (gethash rec seen) t)
                   (incf count)
                   (let* ((raw-children (if (< depth max-depth)
                                            (record-direct-children db rec :limit 120)
                                            nil))
                          (children (remove-if (lambda (c) (gethash c seen)) raw-children)))
                     (push (make-toc-entry rec depth (not (null children)) last-p ancestors-last)
                           acc)
                     (let ((next-ancestors (if (plusp depth)
                                               (append ancestors-last (list last-p))
                                               nil))
                           (n (length children)))
                       (loop for c in children
                             for idx from 0
                             while (< count max-nodes)
                             do (visit c (1+ depth) (= idx (1- n)) next-ancestors)))))))
        (visit root-rec 0 t nil))
      (nreverse acc))))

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
