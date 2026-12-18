;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: DOC-EXAMINER; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; render.lisp — Direct Concordia IR -> McCLIM Viewer Pane renderer.

(in-package "DOC-EXAMINER")

(defun viewer-wrap-width (pane)
  (let ((w (ignore-errors (bounding-rectangle-width (pane-viewport-region pane)))))
    (if (and (numberp w) (> w 240))
        (- w 36)
        640)))

(defun draw-horizontal-rule (pane style &key (indent 0) (thickness 1))
  (let* ((y (+ (nth-value 1 (stream-cursor-position pane)) 4))
         (x1 (+ 12 indent))
         (x2 (max (+ x1 120) (viewer-wrap-width pane))))
    (draw-line* pane x1 y x2 y :ink (style-ink style :rule) :line-thickness thickness)
    (setf (stream-cursor-position pane) (values 12 (+ y 8)))))

(defun flatten-ir-inlines (inlines db &key (bold nil) (italic nil))
  "Flatten nested IR inline nodes into a linear list of drawable tokens:
(:word text font-spec role xref-pair) or (:break)."
  (let ((out '()))
    (labels ((emit-words (text style-spec role &optional xref-pair)
               (let ((len (length text))
                     (pos 0))
                 (loop while (< pos len)
                       do (let ((ch (char text pos)))
                            (cond
                              ((char= ch #\Newline)
                               (push '(:break) out)
                               (incf pos))
                              ((char= ch #\Space)
                               (let ((end pos))
                                 (loop while (and (< end len) (char= (char text end) #\Space))
                                       do (incf end))
                                 (push (list :space " " style-spec role xref-pair) out)
                                 (setf pos end)))
                              (t
                               (let ((end pos))
                                 (loop while (and (< end len)
                                                  (not (char= (char text end) #\Space))
                                                  (not (char= (char text end) #\Newline)))
                                       do (incf end))
                                 (push (list :word (subseq text pos end) style-spec role xref-pair) out)
                                 (setf pos end))))))))
             (cur-face (b i)
               (cond ((and b i) '(:bold :italic))
                     (b :bold)
                     (i :italic)
                     (t :roman)))
             (walk (items b i)
               (dolist (sp items)
                 (case (first sp)
                   (:text
                    (emit-words (second sp)
                                (make-text-style :sans-serif (cur-face b i) :normal)
                                :foreground))
                   (:bold (walk (second sp) t i))
                   (:italic (walk (second sp) b t))
                   (:code
                    (emit-words (second sp)
                                (make-text-style :fix (if b :bold :roman) :small)
                                :code-fg))
                   (:kbd
                    (emit-words (concatenate 'string "[" (second sp) "]")
                                (make-text-style :fix :bold :small)
                                :accent))
                   (:line-break (push '(:break) out))
                   (:xref
                    (let* ((lbl (second sp))
                           (target (when db (doc-convert.db:db-find-topic db lbl))))
                      (push (list :xref lbl
                                  (make-text-style :sans-serif (if target :italic '(:bold :italic)) :normal)
                                  :link
                                  (cons lbl target))
                            out)))))))
      (walk inlines bold italic))
    (nreverse out)))

(defun coalesce-line-tokens (tokens)
  "Merge consecutive :word / :space tokens sharing the same (text-style role) into single
:run tokens so McCLIM renders spaces natively with proper kerning and minimal output records."
  (let ((out '()))
    (dolist (tok tokens)
      (let ((kind (first tok)))
        (cond
          ((eq kind :xref)
           (push tok out))
          ((and (member kind '(:word :space))
                out
                (eq (first (car out)) :run)
                (equal (third (car out)) (third tok))
                (eq (fourth (car out)) (fourth tok)))
           (setf (second (car out))
                 (concatenate 'string (second (car out)) (second tok))))
          ((member kind '(:word :space))
           (push (list :run (second tok) (third tok) (fourth tok) nil) out)))))
    (nreverse out)))

(defun wrap-tokens-into-lines (pane tokens max-w &optional (first-line-offset 0))
  "Wrap flat inline TOKENS into lines fitting within MAX-W pixels."
  (let ((lines '())
        (cur '())
        (cur-w first-line-offset)
        (space-w (max 4 (text-size pane " " :text-style (make-text-style :sans-serif :roman :normal)))))
    (flet ((flush-line ()
             ;; Drop trailing space at line end
             (loop while (and cur (eq (first (car cur)) :space))
                   do (pop cur))
             (push (coalesce-line-tokens (nreverse cur)) lines)
             (setf cur '() cur-w 0)))
      (dolist (tok tokens)
        (let ((kind (first tok)))
          (cond
            ((eq kind :break)
             (flush-line))
            ((eq kind :space)
             (when cur
               (unless (eq (first (car cur)) :space)
                 (push tok cur)
                 (incf cur-w space-w))))
            (t
             (let* ((txt (second tok))
                    (ts (third tok))
                    (w (text-size pane txt :text-style ts)))
               (when (and cur (> (+ cur-w w) max-w))
                 (flush-line))
               (push tok cur)
               (incf cur-w w))))))
      (when cur
        (flush-line)))
    (nreverse lines)))

(defun render-wrapped-inlines (pane style db inlines &key (indent 0) (prefix nil))
  "Render a rich inline list with accurate word-wrapping and preserved spacing."
  (let* ((x0 (+ 14 indent))
         (max-w (max 180 (- (viewer-wrap-width pane) x0)))
         (tokens (flatten-ir-inlines inlines db))
         (prefix-ts (make-text-style :sans-serif :bold :normal))
         (prefix-w (if prefix (text-size pane prefix :text-style prefix-ts) 0))
         (lines (wrap-tokens-into-lines pane tokens max-w prefix-w))
         (space-w (max 4 (text-size pane " " :text-style (make-text-style :sans-serif :roman :normal)))))
    (loop for line in lines
          for line-idx from 0
          do (setf (stream-cursor-position pane)
                   (values x0 (nth-value 1 (stream-cursor-position pane))))
             (when (and (zerop line-idx) prefix)
               (with-style-ink (pane style :foreground)
                 (with-text-style (pane prefix-ts)
                   (write-string prefix pane))))
             (dolist (seg line)
               (case (first seg)
                 (:xref
                  (let ((lbl (second seg))
                        (ts (third seg))
                        (pair (fifth seg)))
                    (with-text-style (pane ts)
                      (if (cdr pair)
                          (present pair 'doc-xref :stream pane)
                          (with-style-ink (pane style :muted)
                            (write-string lbl pane))))))
                 (:run
                  (let* ((raw (second seg))
                         (ts (third seg))
                         (role (fourth seg))
                         (lead-sp (and (plusp (length raw)) (char= (char raw 0) #\Space)))
                         (trail-sp (and (> (length raw) 1) (char= (char raw (1- (length raw))) #\Space)))
                         (core (string-trim '(#\Space) raw)))
                    (when lead-sp
                      (stream-increment-cursor-position pane space-w 0))
                    (when (plusp (length core))
                      (with-style-ink (pane style role)
                        (with-text-style (pane ts)
                          (write-string core pane))))
                    (when trail-sp
                      (stream-increment-cursor-position pane space-w 0))))))
             (terpri pane))))

(defun render-ir-blocks (pane style db blocks &key (indent 0))
  (dolist (blk blocks)
    (case (first blk)
      (:paragraph
       (render-wrapped-inlines pane style db (second blk) :indent indent)
       (stream-increment-cursor-position pane 0 5))
      (:code-block
       (let ((code (third blk))
             (x0 (+ 14 indent)))
         (setf (stream-cursor-position pane) (values x0 (nth-value 1 (stream-cursor-position pane))))
         (surrounding-output-with-border (pane :background (style-ink style :code-bg)
                                               :ink (style-ink style :rule)
                                               :padding 6
                                               :filled t
                                               :line-thickness 1)
           (with-style-ink (pane style :code-fg)
             (with-style-text (pane style :code)
               (dolist (line (doc-convert.compat:string-split code #\Newline))
                 (write-string line pane)
                 (terpri pane)))))
         (terpri pane)
         (stream-increment-cursor-position pane 0 4)))
      (:list
       (let ((kind (second blk))
             (items (third blk)))
         (loop for item in items
               for idx from 1
               for marker = (if (eq kind :numbered) (format nil "~D. " idx) "• ")
               do (let ((first-b (first item))
                        (rest-b (rest item)))
                    (if (and first-b (eq (first first-b) :paragraph))
                        (render-wrapped-inlines pane style db (second first-b)
                                                :indent (+ indent 14) :prefix marker)
                        (render-ir-blocks pane style db (list first-b) :indent (+ indent 18)))
                    (when rest-b
                      (render-ir-blocks pane style db rest-b :indent (+ indent 24)))))
         (stream-increment-cursor-position pane 0 4)))
      (:def-list
       (dolist (entry (second blk))
         (render-wrapped-inlines pane style db `((:bold ,(car entry))) :indent (+ indent 8))
         (when (cdr entry)
           (render-ir-blocks pane style db (cdr entry) :indent (+ indent 24)))))
      (:table
       (let ((headers (second blk))
             (rows (third blk))
             (x0 (+ 14 indent)))
         (setf (stream-cursor-position pane) (values x0 (nth-value 1 (stream-cursor-position pane))))
         (surrounding-output-with-border (pane :ink (style-ink style :rule) :padding 4)
           (formatting-table (pane :x-spacing 16 :y-spacing 4)
             (when headers
               (formatting-row (pane)
                 (dolist (cell headers)
                   (formatting-cell (pane)
                     (with-style-ink (pane style :foreground)
                       (with-text-style (pane (make-text-style :sans-serif :bold :small))
                         (dolist (tok (flatten-ir-inlines cell db :bold t))
                           (when (member (first tok) '(:word :space :xref))
                             (write-string (second tok) pane)))))))))
             (dolist (row rows)
               (formatting-row (pane)
                 (dolist (cell row)
                   (formatting-cell (pane)
                     (with-style-ink (pane style :foreground)
                       (with-text-style (pane (make-text-style :sans-serif :roman :small))
                         (dolist (tok (flatten-ir-inlines cell db))
                           (when (member (first tok) '(:word :space :xref))
                             (write-string (second tok) pane)))))))))))
         (terpri pane)
         (stream-increment-cursor-position pane 0 6)))
      (:blockquote
       (let ((y1 (nth-value 1 (stream-cursor-position pane)))
             (x-bar (+ 18 indent)))
         (render-ir-blocks pane style db (second blk) :indent (+ indent 16))
         (let ((y2 (nth-value 1 (stream-cursor-position pane))))
           (when (> y2 y1)
             (draw-line* pane x-bar y1 x-bar (- y2 4)
                         :ink (style-ink style :rule) :line-thickness 2)))))
      (:subheading
       (setf (stream-cursor-position pane) (values (+ 14 indent) (nth-value 1 (stream-cursor-position pane))))
       (with-style-ink (pane style :foreground)
         (with-style-text (pane style :h3)
           (write-string (third blk) pane)
           (terpri pane)))
       (stream-increment-cursor-position pane 0 3))
      (:figure
       (let ((name (second blk))
             (fname (third blk))
             (caption (fourth blk))
             (nbytes (fifth blk))
             (pic-data (sixth blk)))
         (unless (and pic-data
                      (render-binary-graphics-picture pane style pic-data
                                                      :max-width (viewer-wrap-width pane)
                                                      :indent (+ 14 indent)))
           (setf (stream-cursor-position pane) (values (+ 14 indent) (nth-value 1 (stream-cursor-position pane))))
           (surrounding-output-with-border (pane :ink (style-ink style :muted) :padding 5)
             (with-style-ink (pane style :muted)
               (with-style-text (pane style :meta)
                 (format pane "[Figure: ~A~@[ (~A, ~D bytes)~]]" name fname nbytes))))
           (terpri pane))
         (when caption
           (render-wrapped-inlines pane style db `((:italic ,caption)) :indent (+ indent 4)))
         (stream-increment-cursor-position pane 0 6)))
      ((:hrule :page-break)
       (draw-horizontal-rule pane style :indent indent)))))

(defun render-ir-section (pane style db sec &key (depth 0))
  (let* ((lvl (max 1 (+ depth (doc-convert.ir:ir-section-level sec))))
         (trole (cond ((<= lvl 1) :h1) ((= lvl 2) :h2) (t :h3))))
    (setf (stream-cursor-position pane) (values 14 (nth-value 1 (stream-cursor-position pane))))
    (with-style-ink (pane style :foreground)
      (with-style-text (pane style trole)
        (write-string (doc-convert.ir:ir-section-title sec) pane)
        (terpri pane)))
    (when (<= lvl 1)
      (draw-horizontal-rule pane style :thickness 1))
    ;; Lisp signature / record type header
    (let ((rtype (doc-convert.ir:ir-section-record-type sec))
          (arglist (doc-convert.ir:ir-section-arglist sec)))
      (when (or arglist
                (not (member rtype '("SCRIPT" "CHAPTER" "MAJORPART" "APPENDIX" "SECTION"
                                     "SUBSECTION" "SUBSUBSECTION" "FRAGMENT" "DICTIONARY")
                             :test #'string=)))
        (setf (stream-cursor-position pane) (values 14 (nth-value 1 (stream-cursor-position pane))))
        (with-style-ink (pane style :accent)
          (with-text-style (pane (make-text-style :fix :bold :small))
            (if arglist
                (format pane "[~A] (~A ~A)~%" rtype (doc-convert.ir:ir-section-title sec) arglist)
                (format pane "[~A]~%" rtype))))
        (stream-increment-cursor-position pane 0 3)))
    (when (doc-convert.ir:ir-section-oneliner sec)
      (render-wrapped-inlines pane style db `((:italic ,(doc-convert.ir:ir-section-oneliner sec))))
      (stream-increment-cursor-position pane 0 4))
    (render-ir-blocks pane style db (doc-convert.ir:ir-section-blocks sec))
    ;; For interactive browsing, list child sections as clickable TOC links if there are many,
    ;; or render inline when viewing a small section
    (let ((children (doc-convert.ir:ir-section-children sec)))
      (when children
        (if (and (zerop depth) (> (length children) 6))
            (progn
              (draw-horizontal-rule pane style)
              (setf (stream-cursor-position pane) (values 14 (nth-value 1 (stream-cursor-position pane))))
              (with-style-ink (pane style :foreground)
                (with-style-text (pane style :h2)
                  (format pane "Subtopics (~D)~%" (length children))))
              (dolist (c children)
                (let ((rec (and db (doc-convert.db:db-find-topic db (doc-convert.ir:ir-section-title c)))))
                  (setf (stream-cursor-position pane) (values 22 (nth-value 1 (stream-cursor-position pane))))
                  (with-style-ink (pane style :link)
                    (with-style-text (pane style :body)
                      (write-string "• " pane)
                      (if rec
                          (present rec 'doc-record :stream pane)
                          (write-string (doc-convert.ir:ir-section-title c) pane))))
                  (terpri pane))))
            (dolist (c children)
              (stream-increment-cursor-position pane 0 6)
              (render-ir-section pane style db c :depth (1+ depth))))))))

(defun render-ir-doc-body (pane style db doc &key (is-first nil))
  "Render a pre-lowered IR-DOC onto PANE."
  (if is-first
      (stream-increment-cursor-position pane 0 8)
      (progn
        (stream-increment-cursor-position pane 0 10)
        (draw-horizontal-rule pane style :thickness 1)
        (stream-increment-cursor-position pane 0 6)))
  (when (and is-first (doc-convert.ir:ir-doc-metadata doc))
    (setf (stream-cursor-position pane) (values 14 (nth-value 1 (stream-cursor-position pane))))
    (with-style-ink (pane style :muted)
      (with-style-text (pane style :meta)
        (format pane "~{~A~^   |   ~}~%"
                (mapcar (lambda (kv) (format nil "~A: ~A" (car kv) (cdr kv)))
                        (doc-convert.ir:ir-doc-metadata doc)))))
    (stream-increment-cursor-position pane 0 4))
  (dolist (sec (doc-convert.ir:ir-doc-sections doc))
    (render-ir-section pane style db sec :depth 0)))

(defun render-single-record-body (pane style db rec &key (is-first nil) (ir-cache nil))
  "Render a single SAB-RECORD (using IR-CACHE if pre-lowered off the UI thread)."
  (let ((doc (or (and ir-cache (gethash rec ir-cache))
                 (doc-convert.ir:build-document-from-record db rec :max-depth 0))))
    (when ir-cache
      (setf (gethash rec ir-cache) doc))
    (render-ir-doc-body pane style db doc :is-first is-first)))

(defun render-record-in-viewer (pane style db rec)
  "Lower a single SAB-RECORD and render it in PANE."
  (render-single-record-body pane style db rec :is-first t))
