;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: DOC-CONVERT.EMIT.MD; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; emit-markdown.lisp — GitHub-Flavored Markdown emitter for Document IR.

(in-package "DOC-CONVERT.EMIT.MD")

(defun md-escape-inline (text)
  "Escape Markdown inline metacharacters that would corrupt prose."
  (with-output-to-string (out)
    (loop for ch across text
          do (case ch
               ((#\\ #\* #\_ #\` #\[ #\] #\< #\>)
                (write-char #\\ out)
                (write-char ch out))
               (t (write-char ch out))))))

(defun md-code-span (text)
  "Wrap TEXT in an inline Markdown backtick code span safely."
  (let ((ticks (if (position #\` text) "``" "`")))
    (if (and (plusp (length text))
             (or (char= (char text 0) #\`)
                 (char= (char text (1- (length text))) #\`)))
        (format nil "~A ~A ~A" ticks text ticks)
        (format nil "~A~A~A" ticks text ticks))))

(defun emit-md-inlines (inlines out)
  (dolist (sp inlines)
    (case (first sp)
      (:text (write-string (md-escape-inline (second sp)) out))
      (:bold
       (write-string "**" out)
       (emit-md-inlines (second sp) out)
       (write-string "**" out))
      (:italic
       (write-string "*" out)
       (emit-md-inlines (second sp) out)
       (write-string "*" out))
      (:code (write-string (md-code-span (second sp)) out))
      (:kbd (format out "<kbd>~A</kbd>" (md-escape-inline (second sp))))
      (:line-break (format out "  ~%"))
      (:xref
       (let ((label (second sp))
             (anchor (third sp)))
         (if anchor
             (format out "[~A](#~A)" (md-escape-inline label) anchor)
             (format out "*~A*" (md-escape-inline label))))))))

(defun inlines-to-md-string (inlines)
  (with-output-to-string (out)
    (emit-md-inlines inlines out)))

(defun md-table-cell (inlines)
  (replace-all (string-trim-ws (inlines-to-md-string inlines)) "|" "\\|"))

(defun emit-md-blocks (blocks out &key (indent ""))
  (dolist (blk blocks)
    (case (first blk)
      (:paragraph
       (let ((txt (string-trim-ws (inlines-to-md-string (second blk)))))
         (when (plusp (length txt))
           (format out "~A~A~%~%" indent txt))))
      (:code-block
       (let* ((lang (second blk))
              (code (third blk))
              (fence (if (search "```" code) "~~~~" "```")))
         (format out "~A~A~A~%" indent fence (or lang ""))
         (dolist (line (string-split code #\Newline))
           (format out "~A~A~%" indent line))
         (format out "~A~A~%~%" indent fence)))
      (:list
       (let ((kind (second blk))
             (items (third blk)))
         (loop for item in items
               for idx from 1
               for marker = (if (eq kind :numbered)
                                (format nil "~D. " idx)
                                "- ")
               do (let* ((first-b (first item))
                         (rest-b (rest item)))
                    (if (and first-b (eq (first first-b) :paragraph))
                        (format out "~A~A~A~%"
                                indent marker
                                (string-trim-ws (inlines-to-md-string (second first-b))))
                        (progn
                          (format out "~A~A~%" indent marker)
                          (emit-md-blocks (list first-b) out
                                          :indent (concatenate 'string indent "   "))))
                    (when rest-b
                      (emit-md-blocks rest-b out
                                      :indent (concatenate 'string indent "   ")))))
         (terpri out)))
      (:def-list
       (dolist (entry (second blk))
         (let ((term (string-trim-ws (inlines-to-md-string (car entry))))
               (body (cdr entry)))
           (format out "~A- **~A**" indent term)
           (if (and body (eq (first (first body)) :paragraph))
               (progn
                 (format out ": ~A~%" (string-trim-ws (inlines-to-md-string (second (first body)))))
                 (when (rest body)
                   (emit-md-blocks (rest body) out :indent (concatenate 'string indent "  "))))
               (progn
                 (terpri out)
                 (when body
                   (emit-md-blocks body out :indent (concatenate 'string indent "  ")))))))
       (terpri out))
      (:table
       (let* ((headers (second blk))
              (rows (third blk))
              (ncols (length (or headers (first rows)))))
         (when (plusp ncols)
           (let ((hdr-cells (if headers
                                (mapcar #'md-table-cell headers)
                                (make-list ncols :initial-element ""))))
             (format out "~A| ~A |~%" indent (string-join hdr-cells " | "))
             (format out "~A| ~A |~%" indent (string-join (make-list ncols :initial-element "---") " | "))
             (dolist (row rows)
               (format out "~A| ~A |~%" indent (string-join (mapcar #'md-table-cell row) " | ")))
             (terpri out)))))
      (:blockquote
       (let ((inner (with-output-to-string (s)
                      (emit-md-blocks (second blk) s))))
         (dolist (line (string-split (string-right-trim '(#\Newline) inner) #\Newline))
           (format out "~A> ~A~%" indent line))
         (terpri out)))
      (:subheading
       (let ((lvl (min 6 (+ 3 (second blk))))
             (txt (third blk)))
         (format out "~A~A ~A~%~%" indent (make-string lvl :initial-element #\#) txt)))
      (:figure
       (let ((name (second blk))
             (fname (third blk))
             (caption (fourth blk))
             (nbytes (fifth blk)))
         (format out "~A> **[Figure: ~A]**" indent (md-escape-inline name))
         (when fname (format out " (`~A`, ~D bytes)" fname nbytes))
         (when caption (format out " — ~A" (inlines-to-md-string caption)))
         (format out "~%~%")))
      (:hrule (format out "~A---~%~%" indent))
      (:page-break (format out "~A---~%~%" indent)))))

(defun emit-md-toc (sections out &optional (depth 0))
  (dolist (sec sections)
    (let ((pad (make-string (* depth 2) :initial-element #\Space)))
      (format out "~A- [~A](#~A)~%"
              pad (md-escape-inline (ir-section-title sec)) (ir-section-anchor sec)))
    (when (and (< depth 3) (ir-section-children sec))
      (emit-md-toc (ir-section-children sec) out (1+ depth)))))

(defun emit-md-section (sec out)
  (let ((lvl (min 6 (max 2 (1+ (ir-section-level sec))))))
    (format out "<a id=\"~A\"></a>~%" (ir-section-anchor sec))
    (format out "~A ~A~%~%"
            (make-string lvl :initial-element #\#)
            (ir-section-title sec))
    ;; Lisp object signature header when arglist or non-structural record type is present
    (when (or (ir-section-arglist sec)
              (not (member (ir-section-record-type sec)
                           '("SCRIPT" "CHAPTER" "MAJORPART" "APPENDIX" "SECTION"
                             "SUBSECTION" "SUBSUBSECTION" "FRAGMENT" "DICTIONARY")
                           :test #'string=)))
      (format out "**`~A`**" (ir-section-record-type sec))
      (when (ir-section-arglist sec)
        (format out " — `(~A ~A)`"
                (ir-section-title sec)
                (ir-section-arglist sec)))
      (format out "~%~%"))
    (when (ir-section-oneliner sec)
      (let ((one (string-trim-ws (inlines-to-md-string (ir-section-oneliner sec)))))
        (when (plusp (length one))
          (format out "*~A*~%~%" one))))
    (emit-md-blocks (ir-section-blocks sec) out)
    (dolist (child (ir-section-children sec))
      (emit-md-section child out))))

(defun emit-markdown (doc &key (toc t))
  "Render IR-DOC to a GitHub-Flavored Markdown string."
  (with-output-to-string (out)
    (format out "# ~A~%~%" (ir-doc-title doc))
    (when (ir-doc-subtitle doc)
      (format out "*~A*~%~%" (ir-doc-subtitle doc)))
    (when (ir-doc-metadata doc)
      (dolist (kv (ir-doc-metadata doc))
        (format out "- **~A**: ~A~%" (car kv) (cdr kv)))
      (terpri out))
    (when (and toc (> (length (ir-doc-sections doc)) 1))
      (format out "## Table of Contents~%~%")
      (emit-md-toc (ir-doc-sections doc) out)
      (terpri out))
    (dolist (sec (ir-doc-sections doc))
      (emit-md-section sec out))))

(defun emit-markdown-to-file (doc pathname &key (toc t))
  (write-utf8-file pathname (emit-markdown doc :toc toc)))
