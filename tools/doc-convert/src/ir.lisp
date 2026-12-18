;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: DOC-CONVERT.IR; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; ir.lisp — Concordia/Sage AST -> Normalized Document IR lowering.

(in-package "DOC-CONVERT.IR")

(defvar *extract-pictures-dir* nil
  "When non-NIL, directory pathname where raw =sab-code-picture= binary blobs are exported.")

(defstruct ir-doc
  (title "" :type string)
  (subtitle nil)
  (metadata nil :type list)       ; alist of (label . value)
  (sections nil :type list)       ; list of ir-section
  (anchors (make-hash-table :test #'equal))) ; record-key -> anchor-slug

(defstruct ir-section
  (level 1 :type fixnum)
  (title "" :type string)
  (anchor "" :type string)
  (record-type "" :type string)
  (unique-id nil)
  (arglist nil)                   ; string or nil
  (oneliner nil)                  ; list of inline spans or nil
  (blocks nil :type list)         ; list of block nodes
  (children nil :type list))      ; list of child ir-section

;;; Block nodes are tagged lists:
;;;   (:paragraph inlines)
;;;   (:code-block lang text)
;;;   (:list (:bullet | :numbered) list-of-item-blocks)
;;;   (:def-list list-of-(term-inlines . body-blocks))
;;;   (:table headers rows)      ; headers = list of inlines or nil; rows = list of list of inlines
;;;   (:blockquote blocks)
;;;   (:subheading level text)
;;;   (:figure name file-name caption-inlines byte-len)
;;;   (:hrule)
;;;   (:page-break)
;;;
;;; Inline nodes are tagged lists:
;;;   (:text string)
;;;   (:bold inlines)
;;;   (:italic inlines)
;;;   (:code string)
;;;   (:kbd string)
;;;   (:xref label anchor appearance)
;;;   (:line-break)

(defun sym-nil-p (x)
  (or (null x)
      (and (sab-sym-p x) (string= (sab-sym-name-upcase x) "NIL"))))

(defun lisp-object-record-p (rtype)
  (not (member rtype
               '("SCRIPT" "MAJORPART" "CHAPTER" "APPENDIX" "SECTION"
                 "SUBSECTION" "SUBSUBSECTION" "SUBHEADING" "FRAGMENT"
                 "DICTIONARY" "GLOSSARY")
               :test #'string=)))

(defun ref-is-inclusion-p (ref)
  "Return true when SAB-REF represents an inline structural inclusion rather than a See-also link."
  (let ((view (sab-ref-view ref)))
    (or (sym-nil-p view)
        (let ((vn (sab-sym-name-upcase view)))
          (not (member vn '("CROSSREFERENCE" "TOPIC" "SEE" "PAGEREF") :test #'string=))))))

(defun ref-label (ref)
  (let ((topic (sab-ref-topic ref)))
    (cond
      ((stringp topic) topic)
      ((sab-fspec-p topic) (sab-fspec-text topic))
      ((sab-sym-p topic) (sab-sym-name topic))
      (t (format nil "~A" topic)))))

(defun format-lisp-arg-atom (x)
  "Format a decoded @L(...) argument atom to readable Lisp text."
  (cond
    ((stringp x) x)
    ((sab-fspec-p x) (sab-fspec-text x))
    ((sab-sym-p x)
     (let ((pkg (sab-sym-package x))
           (name (sab-sym-name x)))
       (cond
         ((eq (sab-sym-kind x) :keyword)
          (concatenate 'string ":" (string-downcase name)))
         ((and pkg (not (member (string-upcase pkg)
                                '("LISP" "COMMON-LISP" "SYMBOLICS-COMMON-LISP"
                                  "FUTURE-COMMON-LISP" "SAGE" "ZL" "USER")
                                :test #'string=)))
          (concatenate 'string (string-downcase pkg) ":" (string-downcase name)))
         (t (string-downcase name)))))
    ((integerp x) (format nil "~D" x))
    ((consp x)
     (if (and (= (length x) 1) (not (consp (first x))))
         (format-lisp-arg-atom (first x))
         (concatenate 'string "("
                      (string-join (mapcar #'format-lisp-arg-atom x) " ")
                      ")")))
    ((null x) "nil")
    (t (format nil "~A" x))))

(defun format-l-command-arg (arg)
  "Render @L(...) command argument to a clean inline Lisp code string."
  (cond
    ((stringp arg) arg)
    ((and (consp arg) (= (length arg) 1) (consp (first arg)))
     (string-join (mapcar #'format-lisp-arg-atom (first arg)) " "))
    ((consp arg)
     (string-join (mapcar #'format-lisp-arg-atom arg) " "))
    (t (format-lisp-arg-atom arg))))

(defun invisible-envr-p (ename)
  "Return T for Concordia/NSAGE invisible environments (e.g. Commentary, DefLine-internal)
that contain unexpanded author comments or internal metadata and are never displayed."
  (member ename '("COMMENTARY" "COMMENT" "DEFLINE-INTERNAL") :test #'string=))

(defun contents-to-plain-text (items)
  "Flatten raw SAB contents list to plain text (for titles, arglists, code blocks)."
  (with-output-to-string (out)
    (labels ((emit (x)
               (cond
                 ((null x) nil)
                 ((stringp x) (write-string x out))
                 ((fat-string-p x) (write-string (fat-string-plain-text x) out))
                 ((sab-fspec-p x) (write-string (sab-fspec-text x) out))
                 ((sab-sym-p x)
                  (unless (sym-nil-p x) (write-string (sab-sym-name x) out)))
                 ((sab-envr-p x)
                  (unless (invisible-envr-p (sab-sym-name-upcase (sab-envr-name x)))
                    (dolist (c (sab-envr-contents x)) (emit c))))
                 ((sab-cmd-p x)
                  (let ((cname (sab-sym-name-upcase (sab-cmd-name x))))
                    (cond
                      ((string= cname "L")
                       (write-string (format-l-command-arg (sab-cmd-arg x)) out))
                      ((string= cname "TAB-TO-TAB-STOP") (write-char #\Tab out))
                      ((string= cname "LITERAL-SPACE") (write-char #\Space out))
                      ((string= cname "FORCE-LINE-BREAK") (write-char #\Newline out))
                      ((string= cname "ABBREVIATION-PERIOD") (write-char #\. out))
                      ((string= cname "EM") (write-string " -- " out))
                      ((string= cname "VALUE")
                       (when (sab-cmd-arg x) (emit (sab-cmd-arg x))))
                      ((string= cname "REF")
                       (when (sab-cmd-arg x)
                         (write-string (format nil "~A" (sab-cmd-arg x)) out))))))
                 ((sab-ref-p x)
                  (write-string (ref-label x) out))
                 ((consp x)
                  (dolist (c x) (emit c))))))
      (emit items))))

;;; --- Inline & Block Lowering ---

(defstruct lower-ctx
  db
  anchor-map       ; hash-table: record -> anchor string
  visited          ; hash-table: record -> t (cycle prevention)
  (used-slugs (make-hash-table :test #'equal))
  (max-depth 8))

(defun alloc-unique-slug (ctx title)
  (let* ((base (slugify title))
         (slug base)
         (n 2))
    (loop while (gethash slug (lower-ctx-used-slugs ctx))
          do (setf slug (format nil "~A-~D" base n)
                   n (1+ n)))
    (setf (gethash slug (lower-ctx-used-slugs ctx)) t)
    slug))

(defun record-anchor (ctx rec)
  (or (gethash rec (lower-ctx-anchor-map ctx))
      (let ((slug (alloc-unique-slug ctx (sab-record-title rec))))
        (setf (gethash rec (lower-ctx-anchor-map ctx)) slug)
        slug)))

(defun ref-target-anchor (ctx ref)
  (when (lower-ctx-db ctx)
    (let ((target (db-resolve-ref (lower-ctx-db ctx) ref)))
      (when target
        (gethash target (lower-ctx-anchor-map ctx))))))

(defun lower-fat-string-inlines (fs)
  (loop for r in (fat-string-runs fs)
        for txt = (styled-run-text r)
        for face = (styled-run-face r)
        for fam = (styled-run-family r)
        when (plusp (length txt))
        collect (cond
                  ((eq fam :fix) `(:code ,txt))
                  ((eq face :bold) `(:bold ((:text ,txt))))
                  ((eq face :italic) `(:italic ((:text ,txt))))
                  ((eq face :bold-italic) `(:bold ((:italic ((:text ,txt))))))
                  (t `(:text ,txt)))))

(defun lower-inline-list (items ctx)
  "Lower a list of Concordia AST nodes into flat inline IR spans."
  (let ((out '()))
    (labels ((push-span (sp)
               (when sp (push sp out)))
             (walk (item)
               (cond
                 ((null item) nil)
                 ((stringp item)
                  (when (plusp (length item))
                    (push-span `(:text ,item))))
                 ((fat-string-p item)
                  (dolist (sp (lower-fat-string-inlines item))
                    (push-span sp)))
                 ((sab-fspec-p item)
                  (push-span `(:code ,(sab-fspec-text item))))
                 ((sab-cmd-p item)
                  (let ((cname (sab-sym-name-upcase (sab-cmd-name item)))
                        (arg (sab-cmd-arg item)))
                    (cond
                      ((string= cname "L")
                       (push-span `(:code ,(format-l-command-arg arg))))
                      ((string= cname "EM")
                       (push-span `(:text " — ")))
                      ((string= cname "FORCE-LINE-BREAK")
                       (push-span '(:line-break)))
                      ((string= cname "LITERAL-SPACE")
                       (push-span '(:text " ")))
                      ((string= cname "ABBREVIATION-PERIOD")
                       (push-span '(:text ".")))
                      ((string= cname "TAB-TO-TAB-STOP")
                       (push-span '(:text "  ")))
                      ((member cname '("REF" "PAGEREF") :test #'string=)
                       (let ((lbl (string-trim-ws (contents-to-plain-text arg))))
                         (when (plusp (length lbl))
                           (push-span `(:xref ,lbl ,(slugify lbl) :ref)))))
                      ((string= cname "VALUE")
                       (let ((s (string-trim-ws (contents-to-plain-text arg))))
                         (when (plusp (length s))
                           (push-span `(:text ,s)))))
                      ;; Pure formatting / index / layout commands produce no inline text
                      ((member cname '("IGNORE-WHITE-SPACE" "INDEX" "INDEXSECONDARY"
                                       "TAG" "LABEL" "HINGE" "TABSET" "TABCLEAR"
                                       "TABDIVIDE" "SIMPLETABLESPECS" "BLANKSPACE"
                                       "NEWPAGE" "PLAINHEADINGS" "PAGEHEADING"
                                       "DICTIONARYTABS" "COLLECT-RIGHT-FLUSHING"
                                       "COLLECT-CENTERING" "ENDEXAMPLECOMPILEDPROLOGUE"
                                       "DYNAMIC-LEFT-MARGIN" "MAKE" "BAR"
                                       "REPLICATE-PATTERN" "STRING" "PERMANENTSTRING"
                                       "CAPTION" "CASE" "LAYEREDERROR"
                                       "MISSING-SPECIAL-CHARACTER")
                               :test #'string=)
                       nil)
                      (t nil))))
                 ((sab-ref-p item)
                  (let* ((lbl (ref-label item))
                         (anchor (ref-target-anchor ctx item))
                         (app (if (sym-nil-p (sab-ref-appearance item))
                                  :see
                                  (intern (sab-sym-name-upcase (sab-ref-appearance item)) "KEYWORD"))))
                    (push-span `(:xref ,lbl ,anchor ,app))))
                 ((sab-envr-p item)
                  (let ((ename (sab-sym-name-upcase (sab-envr-name item)))
                        (body (sab-envr-contents item)))
                    (cond
                      ((invisible-envr-p ename) nil)
                      ((member ename '("B" "PLUS") :test #'string=)
                       (push-span `(:bold ,(lower-inline-list body ctx))))
                      ((member ename '("I" "S" "G" "M") :test #'string=)
                       (push-span `(:italic ,(lower-inline-list body ctx))))
                      ((member ename '("T" "LS" "C" "W" "P" "F") :test #'string=)
                       (let ((txt (string-trim-ws (contents-to-plain-text body))))
                         (when (plusp (length txt))
                           (push-span `(:code ,txt)))))
                      ((string= ename "K")
                       (let ((txt (string-trim-ws (contents-to-plain-text body))))
                         (when (plusp (length txt))
                           (push-span `(:kbd ,txt)))))
                      ((member ename '("R" "TRANSPARENT" "TEXT" "GROUP" "MULTIPLE"
                                       "BLOCK" "MINUS" "-" "OLD-BAR-ENVIRONMENT")
                               :test #'string=)
                       (dolist (sub (lower-inline-list body ctx))
                         (push-span sub)))
                      (t
                       (dolist (sub (lower-inline-list body ctx))
                         (push-span sub))))))
                 ((consp item)
                  (dolist (sub item) (walk sub))))))
      (if (listp items)
          (dolist (it items) (walk it))
          (walk items)))
    (nreverse out)))

(declaim (ftype (function (t t &key (:collect-child-refs t)) (values t t)) lower-block-contents))

(defun normalize-inline-newlines (s)
  "Collapse single newlines and runs of whitespace inside prose into single spaces."
  (with-output-to-string (out)
    (let ((in-ws nil))
      (loop for ch across s
            do (if (member ch '(#\Space #\Tab #\Newline #\Return #\Page))
                   (unless in-ws
                     (write-char #\Space out)
                     (setf in-ws t))
                   (progn
                     (write-char ch out)
                     (setf in-ws nil)))))))

(defun trim-inline-edges (spans)
  "Trim leading/trailing whitespace from a paragraph's inline span list."
  (let ((res (copy-list spans)))
    ;; Trim leading
    (loop while (and res (eq (first (car res)) :text))
          do (let ((s (string-left-trim '(#\Space #\Tab #\Newline) (second (car res)))))
               (if (zerop (length s))
                   (pop res)
                   (progn (setf (car res) `(:text ,s)) (return)))))
    ;; Trim trailing
    (setf res (nreverse res))
    (loop while (and res (eq (first (car res)) :text))
          do (let ((s (string-right-trim '(#\Space #\Tab #\Newline) (second (car res)))))
               (if (zerop (length s))
                   (pop res)
                   (progn (setf (car res) `(:text ,s)) (return)))))
    (nreverse res)))

(defun split-inlines-into-paragraphs (inlines)
  "Split a flat inline list at blank lines (double newlines) into (:paragraph ...) blocks."
  (let ((blocks '())
        (cur '()))
    (labels ((flush ()
               (let ((trimmed (trim-inline-edges (nreverse cur))))
                 (when trimmed
                   (push `(:paragraph ,trimmed) blocks)))
               (setf cur '()))
             (push-text-piece (s)
               ;; Split on double newline (\n\n) to detect paragraph breaks
               (let ((start 0)
                     (len (length s)))
                 (loop
                   (let ((nl (search (coerce '(#\Newline #\Newline) 'string) s :start2 start)))
                     (if nl
                         (progn
                           (let ((before (subseq s start nl)))
                             (when (plusp (length before))
                               (push `(:text ,(normalize-inline-newlines before)) cur)))
                           (flush)
                           (setf start (+ nl 2))
                           (loop while (and (< start len) (char= (char s start) #\Newline))
                                 do (incf start)))
                         (progn
                           (let ((rest (subseq s start)))
                             (when (plusp (length rest))
                               (push `(:text ,(normalize-inline-newlines rest)) cur)))
                           (return))))))))
      (dolist (sp inlines)
        (if (eq (first sp) :text)
            (push-text-piece (second sp))
            (push sp cur)))
      (flush))
    (nreverse blocks)))

(defun split-by-newlines-items (contents)
  "Split a Concordia contents list (used in ITEMIZE/ENUMERATE/DESCRIPTION) into item chunks."
  (let ((items '())
        (cur '()))
    (labels ((flush ()
               (when cur
                 (let ((rev (nreverse cur)))
                   (unless (every (lambda (x)
                                    (and (stringp x) (zerop (length (string-trim-ws x)))))
                                  rev)
                     (push rev items))))
               (setf cur '())))
      (dolist (el contents)
        (cond
          ((stringp el)
           (let ((parts (string-split el #\Newline)))
             (loop for (p . more) on parts
                   do (when (plusp (length p))
                        (push p cur))
                      (when more (flush)))))
          ((and (sab-envr-p el)
                (member (sab-sym-name-upcase (sab-envr-name el))
                        '("MULTIPLE" "BLOCK" "GROUP") :test #'string=))
           (push el cur))
          (t (push el cur))))
      (flush))
    (nreverse items)))

(defun lower-description-env (contents ctx)
  "Lower Concordia @Description(...) into (:def-list ((term-inlines . body-blocks) ...))."
  (let ((entries '())
        (raw-items (split-by-newlines-items contents)))
    (dolist (chunk raw-items)
      ;; In Concordia @Description, term is separated from description by TAB-TO-TAB-STOP or #\Tab
      (let ((term-parts '())
            (desc-parts '())
            (in-desc nil))
        (dolist (el chunk)
          (cond
            (in-desc (push el desc-parts))
            ((and (sab-cmd-p el)
                  (string= (sab-sym-name-upcase (sab-cmd-name el)) "TAB-TO-TAB-STOP"))
             (setf in-desc t))
            ((and (stringp el) (position #\Tab el))
             (let ((pos (position #\Tab el)))
               (when (> pos 0) (push (subseq el 0 pos) term-parts))
               (when (< (1+ pos) (length el)) (push (subseq el (1+ pos)) desc-parts))
               (setf in-desc t)))
            (t (push el term-parts))))
        (let ((term-inlines (trim-inline-edges (lower-inline-list (nreverse term-parts) ctx)))
              (body-blocks (if desc-parts
                               (lower-block-contents (nreverse desc-parts) ctx)
                               nil)))
          (when (or term-inlines body-blocks)
            (push (cons (or term-inlines '((:text ""))) body-blocks) entries)))))
    (when entries
      `(:def-list ,(nreverse entries)))))

(defun split-table-lines (contents)
  "Split a Concordia table/tabbed-verbatim contents list into per-line item lists,
recursively splitting #\Newline characters inside inline SAB-ENVR wrappers (e.g. @R(...))."
  (let ((lines '())
        (cur '()))
    (labels ((flush ()
               (when cur
                 (let ((rev (nreverse cur)))
                   (unless (every (lambda (x)
                                    (and (stringp x) (zerop (length (string-trim-ws x)))))
                                  rev)
                     (push rev lines))))
               (setf cur '()))
             (wrap-env (env item)
               (if env
                   (make-sab-envr :name (sab-envr-name env)
                                  :mods (sab-envr-mods env)
                                  :contents (list item))
                   item))
             (walk (items env)
               (dolist (el items)
                 (cond
                   ((stringp el)
                    (let ((parts (string-split el #\Newline)))
                      (loop for (p . more) on parts
                            do (when (plusp (length p))
                                 (push (wrap-env env p) cur))
                               (when more (flush)))))
                   ((and (sab-envr-p el)
                         (not (invisible-envr-p (sab-sym-name-upcase (sab-envr-name el)))))
                    (walk (sab-envr-contents el) el))
                   ((and (sab-envr-p el)
                         (invisible-envr-p (sab-sym-name-upcase (sab-envr-name el))))
                    nil)
                   (t
                    (push (wrap-env env el) cur))))))
      (walk contents nil)
      (flush))
    (nreverse lines)))

(defun lower-table-env (contents ctx)
  "Lower Concordia @SimpleTable / @Table / @Format / tabbed @Verbatim into (:table headers rows)."
  (let ((rows '())
        (raw-lines (split-table-lines contents)))
    (dolist (chunk raw-lines)
      ;; Skip pure spec/command lines
      (let ((cells '())
            (cur '()))
        (dolist (el chunk)
          (cond
            ((and (sab-cmd-p el)
                  (string= (sab-sym-name-upcase (sab-cmd-name el)) "TAB-TO-TAB-STOP"))
             (push (trim-inline-edges (lower-inline-list (nreverse cur) ctx)) cells)
             (setf cur '()))
            ((and (stringp el) (position #\Tab el))
             (let ((parts (string-split el #\Tab)))
               (loop for (p . more) on parts
                     do (when (plusp (length p)) (push p cur))
                        (when more
                          (push (trim-inline-edges (lower-inline-list (nreverse cur) ctx)) cells)
                          (setf cur '())))))
            (t (push el cur))))
        (when cur
          (push (trim-inline-edges (lower-inline-list (nreverse cur) ctx)) cells))
        (let ((row (nreverse cells)))
          (when (some #'identity row)
            (push row rows)))))
    (setf rows (nreverse rows))
    (when rows
      (let ((max-cols (reduce #'max rows :key #'length :initial-value 1)))
        ;; Pad rows to uniform column count
        (let ((padded (mapcar (lambda (r)
                                (if (< (length r) max-cols)
                                    (append r (make-list (- max-cols (length r)) :initial-element nil))
                                    r))
                              rows)))
          (if (> (length padded) 1)
              `(:table ,(first padded) ,(rest padded))
              `(:table nil ,padded)))))))

(defun export-picture-blob (pic)
  (when (and *extract-pictures-dir* (sab-pic-data pic))
    (let* ((base (slugify (or (sab-pic-name pic) "picture")))
           (out-path (merge-pathnames
                      (make-pathname :name base :type "bin")
                      (pathname (concatenate 'string
                                             (string-right-trim "/" (namestring *extract-pictures-dir*))
                                             "/")))))
      (write-file-octets out-path (sab-pic-data pic)))))

(defun lower-figure-env (contents ctx)
  "Lower Concordia @Figure(...) extracting embedded pictures and @Caption(...)."
  (let ((caption nil)
        (pics '())
        (other '()))
    (labels ((scan (items)
               (dolist (el items)
                 (cond
                   ((sab-pic-p el)
                    (export-picture-blob el)
                    (push el pics))
                   ((and (sab-cmd-p el)
                         (string= (sab-sym-name-upcase (sab-cmd-name el)) "CAPTION"))
                    (setf caption (trim-inline-edges (lower-inline-list (sab-cmd-arg el) ctx))))
                   ((sab-envr-p el)
                    (scan (sab-envr-contents el)))
                   (t (push el other))))))
      (scan contents))
    (if pics
        (loop for p in (nreverse pics)
              collect `(:figure ,(or (sab-pic-name p) "Diagram")
                                ,(when (stringp (sab-pic-file-name p)) (sab-pic-file-name p))
                                ,caption
                                ,(if (sab-pic-data p) (length (sab-pic-data p)) 0)
                                ,(sab-pic-data p)))
        (let ((body (lower-block-contents (nreverse other) ctx)))
          (if caption
              (append body (list `(:paragraph ((:italic ,caption)))))
              body)))))

(defun block-envr-p (ename)
  (member ename
          '("EXAMPLE" "ACTIVEEXAMPLE" "VERBATIM" "DISPLAY" "ITEMIZE" "ENUMERATE"
            "DESCRIPTION" "SIMPLETABLE" "TABLE" "FORMAT" "FIGURE"
            "QUOTATION" "BOX" "HEADING" "SUBHEADING" "SUBSUBHEADING" "CENTER")
          :test #'string=))

(defun lower-block-contents (contents ctx &key (collect-child-refs nil))
  "Lower a Concordia contents list into (values blocks child-refs)."
  (let ((blocks '())
        (child-refs '())
        (inline-acc '()))
    (labels ((flush-inlines ()
               (when inline-acc
                 (let ((inlines (lower-inline-list (nreverse inline-acc) ctx)))
                   (dolist (p (split-inlines-into-paragraphs inlines))
                     (push p blocks)))
                 (setf inline-acc '())))
             (emit-block (b)
               (when b (push b blocks)))
             (handle-item (el)
               (cond
                 ((null el) nil)
                 ;; Structural inclusion reference inside a section/chapter/script
                 ((and (sab-ref-p el) collect-child-refs (ref-is-inclusion-p el))
                  (flush-inlines)
                  (push el child-refs))
                 ;; Standalone picture outside @Figure
                 ((sab-pic-p el)
                  (flush-inlines)
                  (export-picture-blob el)
                  (emit-block `(:figure ,(or (sab-pic-name el) "Diagram")
                                        ,(when (stringp (sab-pic-file-name el)) (sab-pic-file-name el))
                                        nil
                                        ,(if (sab-pic-data el) (length (sab-pic-data el)) 0)
                                        ,(sab-pic-data el))))
                 ;; Page break command
                 ((and (sab-cmd-p el)
                       (string= (sab-sym-name-upcase (sab-cmd-name el)) "NEWPAGE"))
                  (flush-inlines)
                  (emit-block '(:page-break)))
                 ;; Invisible author/internal environments (e.g. Commentary) produce no output
                 ((and (sab-envr-p el) (invisible-envr-p (sab-sym-name-upcase (sab-envr-name el))))
                  nil)
                 ;; Block-level environments
                 ((and (sab-envr-p el) (block-envr-p (sab-sym-name-upcase (sab-envr-name el))))
                  (flush-inlines)
                  (let ((ename (sab-sym-name-upcase (sab-envr-name el)))
                        (body (sab-envr-contents el)))
                    (cond
                      ((member ename '("EXAMPLE" "ACTIVEEXAMPLE" "VERBATIM" "DISPLAY") :test #'string=)
                       (let ((has-tabs (and (member ename '("VERBATIM" "DISPLAY") :test #'string=)
                                            (some (lambda (x)
                                                    (and (sab-cmd-p x)
                                                         (member (sab-sym-name-upcase (sab-cmd-name x))
                                                                 '("TAB-TO-TAB-STOP" "TABSET" "TABDIVIDE")
                                                                 :test #'string=)))
                                                  body))))
                         (if has-tabs
                             (emit-block (lower-table-env body ctx))
                             (let ((code (string-trim '(#\Newline #\Return) (contents-to-plain-text body))))
                               (when (plusp (length code))
                                 (emit-block `(:code-block ,(if (member ename '("EXAMPLE" "ACTIVEEXAMPLE") :test #'string=)
                                                                "lisp" "")
                                                           ,code)))))))
                      ((member ename '("ITEMIZE" "ENUMERATE") :test #'string=)
                       (let ((kind (if (string= ename "ENUMERATE") :numbered :bullet))
                             (items (loop for chunk in (split-by-newlines-items body)
                                          for b = (lower-block-contents chunk ctx)
                                          when b collect b)))
                         (when items
                           (emit-block `(:list ,kind ,items)))))
                      ((string= ename "DESCRIPTION")
                       (emit-block (lower-description-env body ctx)))
                      ((member ename '("SIMPLETABLE" "TABLE") :test #'string=)
                       (emit-block (lower-table-env body ctx)))
                      ((string= ename "FORMAT")
                       ;; Use table if tabs are present, otherwise code/display block
                       (let ((has-tabs (some (lambda (x)
                                               (or (and (sab-cmd-p x)
                                                        (string= (sab-sym-name-upcase (sab-cmd-name x)) "TAB-TO-TAB-STOP"))
                                                   (and (stringp x) (position #\Tab x))))
                                             body)))
                         (if has-tabs
                             (emit-block (lower-table-env body ctx))
                             (let ((txt (string-trim '(#\Newline #\Return) (contents-to-plain-text body))))
                               (when (plusp (length txt))
                                 (emit-block `(:code-block "" ,txt)))))))
                      ((string= ename "FIGURE")
                       (dolist (fb (lower-figure-env body ctx))
                         (emit-block fb)))
                      ((member ename '("QUOTATION" "BOX") :test #'string=)
                       (let ((inner (lower-block-contents body ctx)))
                         (when inner
                           (emit-block `(:blockquote ,inner)))))
                      ((string= ename "HEADING")
                       (emit-block `(:subheading 1 ,(string-trim-ws (contents-to-plain-text body)))))
                      ((string= ename "SUBHEADING")
                       (emit-block `(:subheading 2 ,(string-trim-ws (contents-to-plain-text body)))))
                      ((string= ename "SUBSUBHEADING")
                       (emit-block `(:subheading 3 ,(string-trim-ws (contents-to-plain-text body)))))
                      ((string= ename "CENTER")
                       (dolist (b (lower-block-contents body ctx))
                         (emit-block b))))))
                 ;; Wrapper environments that may contain nested blocks or child refs
                 ((and (sab-envr-p el)
                       (member (sab-sym-name-upcase (sab-envr-name el))
                               '("MULTIPLE" "GROUP" "BLOCK" "TRANSPARENT" "TEXT")
                               :test #'string=))
                  (let ((has-block (some (lambda (x)
                                           (or (and (sab-envr-p x)
                                                    (block-envr-p (sab-sym-name-upcase (sab-envr-name x))))
                                               (and collect-child-refs (sab-ref-p x) (ref-is-inclusion-p x))))
                                         (sab-envr-contents el))))
                    (if has-block
                        (progn
                          (flush-inlines)
                          (multiple-value-bind (sub-b sub-r)
                              (lower-block-contents (sab-envr-contents el) ctx :collect-child-refs collect-child-refs)
                            (dolist (b sub-b) (emit-block b))
                            (dolist (r sub-r) (push r child-refs))))
                        (push el inline-acc))))
                 (t
                  (push el inline-acc)))))
      (if (listp contents)
          (dolist (el contents) (handle-item el))
          (handle-item contents))
      (flush-inlines))
    (values (nreverse blocks) (nreverse child-refs))))

;;; --- Two-Pass Section Assembly (Pre-register anchors, then lower) ---

(defun pre-register-tree (ctx rec depth)
  "Walk structural inclusions first so every included record has a stable anchor
before cross-references are lowered."
  (when (and rec (<= depth (lower-ctx-max-depth ctx))
             (not (gethash rec (lower-ctx-visited ctx))))
    (setf (gethash rec (lower-ctx-visited ctx)) t)
    (record-anchor ctx rec)
    (let ((contents (or (sab-record-field rec "CONTENTS")
                        (sab-record-field rec "OPERATION"))))
      (when (listp contents)
        (labels ((scan (items)
                   (dolist (el items)
                     (cond
                       ((and (sab-ref-p el) (ref-is-inclusion-p el) (lower-ctx-db ctx))
                        (let ((target (db-resolve-ref (lower-ctx-db ctx) el)))
                          (when target
                            (pre-register-tree ctx target (1+ depth)))))
                       ((sab-envr-p el)
                        (scan (sab-envr-contents el)))))))
          (scan contents))))))

(defun lower-record-tree (ctx rec level)
  "Lower REC and all its included child records into an IR-SECTION."
  (when (or (null rec)
            (> level (lower-ctx-max-depth ctx))
            (gethash rec (lower-ctx-visited ctx)))
    (return-from lower-record-tree nil))
  (setf (gethash rec (lower-ctx-visited ctx)) t)
  (let* ((title (sab-record-title rec))
         (rtype (sab-sym-name-upcase (sab-record-type rec)))
         (anchor (record-anchor ctx rec))
         (uid (sab-record-unique-id rec))
         (raw-arglist (sab-record-field rec "ARGLIST"))
         (arglist (when raw-arglist
                    (let ((s (string-trim-ws (contents-to-plain-text raw-arglist))))
                      (when (plusp (length s)) s))))
         (raw-oneliner (sab-record-field rec "ONELINER"))
         (oneliner (when raw-oneliner
                     (trim-inline-edges (lower-inline-list raw-oneliner ctx))))
         (raw-contents (or (sab-record-field rec "CONTENTS")
                           (sab-record-field rec "OPERATION")))
         (raw-related (sab-record-field rec "RELATED")))
    (multiple-value-bind (blocks child-refs)
        (lower-block-contents raw-contents ctx :collect-child-refs t)
      ;; Append Related links as a concise trailing paragraph if present
      (when raw-related
        (let ((rel-inlines (trim-inline-edges (lower-inline-list raw-related ctx))))
          (when rel-inlines
            (setf blocks (append blocks
                                 (list `(:paragraph
                                         ((:bold ((:text "See also: ")))
                                          ,@rel-inlines))))))))
      ;; Recursively lower included child records
      (let ((children '()))
        (when (lower-ctx-db ctx)
          (dolist (ref child-refs)
            (let ((target (db-resolve-ref (lower-ctx-db ctx) ref)))
              (when target
                (let ((child-sec (lower-record-tree ctx target (1+ level))))
                  (when child-sec
                    (push child-sec children)))))))
        (make-ir-section :level level
                         :title title
                         :anchor anchor
                         :record-type rtype
                         :unique-id uid
                         :arglist arglist
                         :oneliner oneliner
                         :blocks blocks
                         :children (nreverse children))))))

(defun build-document-from-book (db book-record &key (max-depth 8))
  "Assemble a complete IR-DOC from a book root record (e.g. SCRIPT or CHAPTER) across DB."
  (let* ((title (sab-record-title book-record))
         (meta (gethash (string-upcase (string-trim-ws title)) (doc-db-books-meta db)))
         (metadata (remove nil
                           (list (when (and meta (book-meta-doc-number meta))
                                   (cons "Document #" (book-meta-doc-number meta)))
                                 (when (and meta (book-meta-release meta))
                                   (cons "Release" (book-meta-release meta)))
                                 (when (sab-record-unique-id book-record)
                                   (cons "Unique ID" (sab-record-unique-id book-record))))))
         (ctx (make-lower-ctx :db db
                              :anchor-map (make-hash-table :test #'eq)
                              :visited (make-hash-table :test #'eq)
                              :max-depth max-depth)))
    ;; Pass 1: register all anchors
    (pre-register-tree ctx book-record 0)
    ;; Pass 2: lower tree
    (setf (lower-ctx-visited ctx) (make-hash-table :test #'eq))
    (let* ((root-sec (lower-record-tree ctx book-record 0))
           ;; If root is a SCRIPT with children and no body text, promote children to top-level sections
           (top-sections (if (and root-sec
                                  (string= (ir-section-record-type root-sec) "SCRIPT")
                                  (null (ir-section-blocks root-sec))
                                  (ir-section-children root-sec))
                             (ir-section-children root-sec)
                             (when root-sec (list root-sec)))))
      (make-ir-doc :title title
                   :subtitle (when (and meta (book-meta-release meta))
                               (format nil "Symbolics ~A" (book-meta-release meta)))
                   :metadata metadata
                   :sections top-sections
                   :anchors (lower-ctx-anchor-map ctx)))))

(defun build-document-from-record (db record &key (max-depth 8))
  "Build an IR-DOC rooted at a single RECORD (expanding any included sub-records)."
  (build-document-from-book db record :max-depth max-depth))

(defun build-document-from-file (sab-file &key db (max-depth 8))
  "Build an IR-DOC from all records contained in a single SAB-FILE."
  (let* ((recs (sab-file-records sab-file))
         (script (find "SCRIPT" recs
                       :key (lambda (r) (sab-sym-name-upcase (sab-record-type r)))
                       :test #'string=)))
    (if (and script db)
        (build-document-from-book db script :max-depth max-depth)
        (let* ((title (or (and recs (sab-record-title (first recs)))
                          (if (sab-file-path sab-file)
                              (file-namestring (sab-file-path sab-file))
                              "Document")))
               (ctx (make-lower-ctx :db db
                                    :anchor-map (make-hash-table :test #'eq)
                                    :visited (make-hash-table :test #'eq)
                                    :max-depth max-depth)))
          (dolist (r recs)
            (record-anchor ctx r))
          (let ((sections (loop for r in recs
                                for sec = (lower-record-tree ctx r 1)
                                when sec collect sec)))
            (make-ir-doc :title title
                         :subtitle (when (sab-file-path sab-file)
                                     (file-namestring (sab-file-path sab-file)))
                         :metadata nil
                         :sections sections
                         :anchors (lower-ctx-anchor-map ctx)))))))
