;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: DOC-CONVERT.EMIT.ORG; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; emit-org.lisp — Emacs Org-mode emitter for Document IR.

(in-package "DOC-CONVERT.EMIT.ORG")

(defun org-escape-line-start (line)
  "Prefix lines starting with '*' or '#+' inside body text with a space so Org doesn't treat them as headings."
  (if (and (plusp (length line))
           (char= (char line 0) #\*))
      (concatenate 'string " " line)
      line))

(defun org-code-span (text)
  (if (position #\~ text)
      (format nil "=~A=" text)
      (format nil "~~~A~~" text)))

(defun emit-org-inlines (inlines out)
  (dolist (sp inlines)
    (case (first sp)
      (:text (write-string (second sp) out))
      (:bold
       (write-char #\* out)
       (emit-org-inlines (second sp) out)
       (write-char #\* out))
      (:italic
       (write-char #\/ out)
       (emit-org-inlines (second sp) out)
       (write-char #\/ out))
      (:code (write-string (org-code-span (second sp)) out))
      (:kbd (format out "=~A=" (second sp)))
      (:line-break (format out " \\\\~%"))
      (:xref
       (let ((label (second sp))
             (anchor (third sp)))
         (if anchor
             (format out "[[#~A][~A]]" anchor label)
             (format out "/~A/" label)))))))

(defun inlines-to-org-string (inlines)
  (with-output-to-string (out)
    (emit-org-inlines inlines out)))

(defun org-table-cell (inlines)
  (replace-all (string-trim-ws (inlines-to-org-string inlines)) "|" "/"))

(defun emit-org-blocks (blocks out &key (indent ""))
  (dolist (blk blocks)
    (case (first blk)
      (:paragraph
       (let ((txt (string-trim-ws (inlines-to-org-string (second blk)))))
         (when (plusp (length txt))
           (format out "~A~A~%~%" indent (org-escape-line-start txt)))))
      (:code-block
       (let ((lang (second blk))
             (code (third blk)))
         (if (and lang (plusp (length lang)))
             (format out "~A#+begin_src ~A~%" indent lang)
             (format out "~A#+begin_example~%" indent))
         (dolist (line (string-split code #\Newline))
           ;; Escape lines starting with '*' or '#+' inside Org source blocks with ','
           (if (and (plusp (length line))
                    (or (char= (char line 0) #\*)
                        (string-prefix-p "#+" line)))
               (format out "~A,~A~%" indent line)
               (format out "~A~A~%" indent line)))
         (if (and lang (plusp (length lang)))
             (format out "~A#+end_src~%~%" indent)
             (format out "~A#+end_example~%~%" indent))))
      (:list
       (let ((kind (second blk))
             (items (third blk)))
         (loop for item in items
               for idx from 1
               for marker = (if (eq kind :numbered)
                                (format nil "~D. " idx)
                                "- ")
               do (let ((first-b (first item))
                        (rest-b (rest item)))
                    (if (and first-b (eq (first first-b) :paragraph))
                        (format out "~A~A~A~%"
                                indent marker
                                (string-trim-ws (inlines-to-org-string (second first-b))))
                        (progn
                          (format out "~A~A~%" indent marker)
                          (emit-org-blocks (list first-b) out
                                           :indent (concatenate 'string indent "  "))))
                    (when rest-b
                      (emit-org-blocks rest-b out
                                       :indent (concatenate 'string indent "  ")))))
         (terpri out)))
      (:def-list
       (dolist (entry (second blk))
         (let ((term (string-trim-ws (inlines-to-org-string (car entry))))
               (body (cdr entry)))
           (format out "~A- ~A :: " indent term)
           (if (and body (eq (first (first body)) :paragraph))
               (progn
                 (format out "~A~%" (string-trim-ws (inlines-to-org-string (second (first body)))))
                 (when (rest body)
                   (emit-org-blocks (rest body) out :indent (concatenate 'string indent "  "))))
               (progn
                 (terpri out)
                 (when body
                   (emit-org-blocks body out :indent (concatenate 'string indent "  ")))))))
       (terpri out))
      (:table
       (let* ((headers (second blk))
              (rows (third blk))
              (ncols (length (or headers (first rows)))))
         (when (plusp ncols)
           (when headers
             (format out "~A| ~A |~%" indent (string-join (mapcar #'org-table-cell headers) " | "))
             (format out "~A|~A|~%" indent (string-join (make-list ncols :initial-element "---") "+")))
           (dolist (row rows)
             (format out "~A| ~A |~%" indent (string-join (mapcar #'org-table-cell row) " | ")))
           (terpri out))))
      (:blockquote
       (format out "~A#+begin_quote~%" indent)
       (emit-org-blocks (second blk) out :indent indent)
       (format out "~A#+end_quote~%~%" indent))
      (:subheading
       (format out "~A*~A*~%~%" indent (third blk)))
      (:figure
       (let ((name (second blk))
             (fname (third blk))
             (caption (fourth blk))
             (nbytes (fifth blk)))
         (format out "~A#+begin_quote~%~A*Figure: ~A*" indent indent name)
         (when fname (format out " (=~A=, ~D bytes)" fname nbytes))
         (when caption (format out " — ~A" (inlines-to-org-string caption)))
         (format out "~%~A#+end_quote~%~%" indent)))
      (:hrule (format out "~A-----~%~%" indent))
      (:page-break (format out "~A-----~%~%" indent)))))

(defun emit-org-section (sec out)
  (let ((stars (make-string (max 1 (ir-section-level sec)) :initial-element #\*)))
    (format out "~A ~A~%" stars (ir-section-title sec))
    (format out ":PROPERTIES:~%")
    (format out ":CUSTOM_ID: ~A~%" (ir-section-anchor sec))
    (when (plusp (length (ir-section-record-type sec)))
      (format out ":RECORD_TYPE: ~A~%" (ir-section-record-type sec)))
    (when (ir-section-unique-id sec)
      (format out ":UNIQUE_ID: ~A~%" (ir-section-unique-id sec)))
    (when (ir-section-arglist sec)
      (format out ":ARGLIST: ~A~%" (ir-section-arglist sec)))
    (format out ":END:~%~%")
    (when (or (ir-section-arglist sec)
              (not (member (ir-section-record-type sec)
                           '("SCRIPT" "CHAPTER" "MAJORPART" "APPENDIX" "SECTION"
                             "SUBSECTION" "SUBSUBSECTION" "FRAGMENT" "DICTIONARY")
                           :test #'string=)))
      (format out "*~A*" (ir-section-record-type sec))
      (when (ir-section-arglist sec)
        (format out " — ~A" (org-code-span (format nil "(~A ~A)"
                                                   (ir-section-title sec)
                                                   (ir-section-arglist sec)))))
      (format out "~%~%"))
    (when (ir-section-oneliner sec)
      (let ((one (string-trim-ws (inlines-to-org-string (ir-section-oneliner sec)))))
        (when (plusp (length one))
          (format out "/~A/~%~%" one))))
    (emit-org-blocks (ir-section-blocks sec) out)
    (dolist (child (ir-section-children sec))
      (emit-org-section child out))))

(defun emit-org (doc &key (toc t))
  "Render IR-DOC to an Emacs Org-mode string."
  (with-output-to-string (out)
    (format out "#+TITLE: ~A~%" (ir-doc-title doc))
    (when (ir-doc-subtitle doc)
      (format out "#+SUBTITLE: ~A~%" (ir-doc-subtitle doc)))
    (format out "#+OPTIONS: toc:~A num:t ^:nil~%" (if toc "t" "nil"))
    (dolist (kv (ir-doc-metadata doc))
      (format out "#+PROPERTY: ~A ~A~%" (string-upcase (slugify (car kv))) (cdr kv)))
    (terpri out)
    (dolist (sec (ir-doc-sections doc))
      (emit-org-section sec out))))

(defun emit-org-to-file (doc pathname &key (toc t))
  (write-utf8-file pathname (emit-org doc :toc toc)))
