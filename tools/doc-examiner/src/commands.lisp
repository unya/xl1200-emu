;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: DOC-EXAMINER; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; commands.lisp — Document Examiner commands and CLIM presentation translators.

(in-package "DOC-EXAMINER")

(defun record-visit (frame rec)
  "Push REC onto the Bookmarks chronology (moving it to the top if already present)."
  (when rec
    (setf (dex-bookmarks frame)
          (cons rec (remove rec (dex-bookmarks frame) :test #'eq)))))

(defun open-record (frame rec &key (mode :document))
  (when rec
    (setf (dex-current-record frame) rec
          (dex-viewer-mode frame) mode
          (dex-last-scroll-y frame) 0
          (dex-scroll-pending frame) nil)
    ;; If REC is already inside the active book's reading queue, continue seamlessly from its index;
    ;; otherwise build a fresh reading queue rooted at REC!
    (let* ((old-q (dex-reading-queue frame))
           (pos (position rec old-q :test #'eq)))
      (if (and pos (not (string= (doc-convert.sab:sab-sym-name-upcase
                                  (doc-convert.sab:sab-record-type rec))
                                 "SCRIPT")))
          (setf (dex-reading-start frame) pos
                (dex-reading-next frame) pos)
          (let ((new-q (flatten-book-records (dex-db frame) rec)))
            (setf (dex-reading-queue frame) new-q
                  (dex-reading-start frame) 0
                  (dex-reading-next frame) 0))))
    (record-visit frame rec)
    (let ((vp (find-pane-named frame 'viewer-pane))
          (bp (find-pane-named frame 'bookmark-pane)))
      (when vp
        (window-clear vp)
        (redisplay-frame-pane frame vp :force-p t)
        (ignore-errors (scroll-extent vp 0 0)))
      (when bp
        (window-clear bp)
        (redisplay-frame-pane frame bp :force-p t)
        (ignore-errors (scroll-extent bp 0 0))))))

;;; --- Commands ---

(define-doc-examiner-command (com-show-documentation :name "Show Documentation")
    ((record 'doc-record :prompt "Topic"))
  (open-record *application-frame* record :mode :document))

(define-doc-examiner-command (com-show-documentation-prompt :name nil) ()
  (let ((rec (accept 'doc-record :prompt "Show Documentation for topic")))
    (open-record *application-frame* rec :mode :document)))

(define-doc-examiner-command (com-show-candidates :name "Show Candidates")
    ((query 'string :prompt "Keywords"))
  (let* ((frame *application-frame*)
         (hits (doc-convert.db:db-search-candidates (dex-db frame) query :limit 250)))
    (setf (dex-candidates frame) hits
          (dex-candidate-title frame) (format nil "\"~A\"" query))
    (let ((cp (find-pane-named frame 'candidate-pane)))
      (when cp
        (window-clear cp)
        (redisplay-frame-pane frame cp :force-p t)
        (ignore-errors (scroll-extent cp 0 0))))))

(define-doc-examiner-command (com-show-candidates-prompt :name nil) ()
  (let ((q (accept 'string :prompt "Search keywords")))
    (com-show-candidates q)))

(define-doc-examiner-command (com-show-books :name "Show Books") ()
  (let* ((frame *application-frame*)
         (books (doc-convert.db:db-list-books (dex-db frame))))
    (setf (dex-candidates frame) books
          (dex-candidate-title frame) "Books")
    (let ((cp (find-pane-named frame 'candidate-pane)))
      (when cp
        (window-clear cp)
        (redisplay-frame-pane frame cp :force-p t)
        (ignore-errors (scroll-extent cp 0 0))))))

(defun show-toc-for-record (frame rec)
  "Populate Current Candidates with the hierarchical Table of Contents tree for REC."
  (when rec
    (let ((tree (build-toc-tree (dex-db frame) rec)))
      (setf (dex-candidates frame) tree
            (dex-candidate-title frame)
            (format nil "TOC: ~A" (doc-convert.sab:sab-record-title rec)))
      (let ((cp (find-pane-named frame 'candidate-pane)))
        (when cp
          (window-clear cp)
          (redisplay-frame-pane frame cp :force-p t)
          (ignore-errors (scroll-extent cp 0 0)))))))

(define-doc-examiner-command (com-show-record-toc :name "Show Table of Contents for")
    ((record 'doc-record :prompt "Topic"))
  (show-toc-for-record *application-frame* record))

(define-doc-examiner-command (com-show-toc :name "Show Table of Contents") ()
  (let* ((frame *application-frame*)
         (rec (dex-current-record frame)))
    (if rec
        (show-toc-for-record frame rec)
        (com-show-books))))

(define-doc-examiner-command (com-show-record-overview :name "Show Overview for")
    ((record 'doc-record :prompt "Topic"))
  (open-record *application-frame* record :mode :overview))

(define-doc-examiner-command (com-show-overview :name "Show Overview") ()
  (let* ((frame *application-frame*)
         (rec (or (dex-current-record frame)
                  (let ((first-cand (first (dex-candidates frame))))
                    (when first-cand (candidate-record first-cand))))))
    (when rec
      (open-record frame rec :mode :overview))))

(define-doc-examiner-command (com-add-bookmark :name "Add Bookmark")
    ((record 'doc-record :prompt "Topic"))
  (let ((frame *application-frame*))
    (record-visit frame record)
    (let ((bp (find-pane-named frame 'bookmark-pane)))
      (when bp
        (window-clear bp)
        (redisplay-frame-pane frame bp :force-p t)))))

(define-doc-examiner-command (com-toggle-polarity :name "Toggle Polarity") ()
  (let* ((frame *application-frame*)
         (next (toggle-polarity-style (dex-style frame))))
    (setf (dex-style frame) next)
    (apply-style-to-frame frame next :header-panes '(title-pane))))

(define-doc-examiner-command (com-cycle-style :name "Cycle Style") ()
  (let* ((frame *application-frame*)
         (next (next-style (dex-style frame))))
    (setf (dex-style frame) next)
    (apply-style-to-frame frame next :header-panes '(title-pane))))

(define-doc-examiner-command (com-set-style :name "Set Style")
    ((style-kw 'style-keyword :prompt "Style"))
  (let* ((frame *application-frame*)
         (st (find-style style-kw t)))
    (setf (dex-style frame) st)
    (apply-style-to-frame frame st :header-panes '(title-pane))))

(define-doc-examiner-command (com-export-pdf :name "Export PDF")
    ((output-path 'string :prompt "Output PDF path"))
  (let* ((frame *application-frame*)
         (rec (dex-current-record frame)))
    (if rec
        (let ((doc (doc-convert.ir:build-document-from-record (dex-db frame) rec)))
          (doc-convert.emit.pdf:emit-pdf-to-file doc output-path :toc t)
          (format *standard-output* "~&Exported PDF to ~A~%" output-path))
        (format *standard-output* "~&No document currently selected.~%"))))

(define-doc-examiner-command (com-export-markdown :name "Export Markdown")
    ((output-path 'string :prompt "Output Markdown path"))
  (let* ((frame *application-frame*)
         (rec (dex-current-record frame)))
    (if rec
        (let ((doc (doc-convert.ir:build-document-from-record (dex-db frame) rec)))
          (doc-convert.emit.md:emit-markdown-to-file doc output-path :toc t)
          (format *standard-output* "~&Exported Markdown to ~A~%" output-path))
        (format *standard-output* "~&No document currently selected.~%"))))

(define-doc-examiner-command (com-export-org :name "Export Org")
    ((output-path 'string :prompt "Output Org path"))
  (let* ((frame *application-frame*)
         (rec (dex-current-record frame)))
    (if rec
        (let ((doc (doc-convert.ir:build-document-from-record (dex-db frame) rec)))
          (doc-convert.emit.org:emit-org-to-file doc output-path :toc t)
          (format *standard-output* "~&Exported Org-mode to ~A~%" output-path))
        (format *standard-output* "~&No document currently selected.~%"))))

(define-doc-examiner-command (com-help :name "Help") ()
  (let ((frame *application-frame*))
    (setf (dex-current-record frame) nil
          (dex-viewer-mode frame) :welcome)
    (let ((vp (find-pane-named frame 'viewer-pane)))
      (when vp
        (window-clear vp)
        (redisplay-frame-pane frame vp :force-p t)))))

(define-doc-examiner-command (com-append-next-topic :name nil) ()
  (let* ((frame *application-frame*)
         (vp (find-pane-named frame 'viewer-pane)))
    (when vp
      (append-next-topics-to-viewer frame vp 2))))

(define-doc-examiner-command (com-continue-reading :name "Continue Reading") ()
  (let* ((frame *application-frame*)
         (vp (find-pane-named frame 'viewer-pane)))
    (when vp
      (append-next-topics-to-viewer frame vp 3))))

(define-doc-examiner-command (com-quit :name "Quit") ()
  (setf (dex-watcher-alive *application-frame*) nil)
  (frame-exit *application-frame*))

;;; --- Presentation-to-Command Translators ---
;;; Mirrors Symbolics Document Examiner (dexcom.lisp):
;;;   Left click   (:select)   -> Show Documentation
;;;   Middle click (:describe) -> Show Overview
;;;   Right click  (:menu)     -> Context menu with Show Documentation,
;;;                               Show Table of Contents, Show Overview, Add Bookmark.

(define-presentation-to-command-translator select-doc-record
    (doc-record com-show-documentation doc-examiner
     :gesture :select
     :menu t
     :priority 10
     :documentation "Show Documentation")
    (object)
  (list object))

(define-presentation-to-command-translator toc-doc-record
    (doc-record com-show-record-toc doc-examiner
     :gesture nil
     :menu t
     :priority 8
     :documentation "Show Table of Contents")
    (object)
  (list object))

(define-presentation-to-command-translator overview-doc-record
    (doc-record com-show-record-overview doc-examiner
     :gesture :describe
     :menu t
     :priority 6
     :documentation "Show Overview")
    (object)
  (list object))

(define-presentation-to-command-translator bookmark-doc-record
    (doc-record com-add-bookmark doc-examiner
     :gesture nil
     :menu t
     :priority 4
     :documentation "Add Bookmark")
    (object)
  (list object))

(define-presentation-to-command-translator select-doc-xref
    (doc-xref com-show-documentation doc-examiner
     :gesture :select
     :menu t
     :priority 10
     :tester ((object) (not (null (cdr object))))
     :documentation "Follow Cross-Reference")
    (object)
  (list (cdr object)))

(define-presentation-to-command-translator toc-doc-xref
    (doc-xref com-show-record-toc doc-examiner
     :gesture nil
     :menu t
     :priority 8
     :tester ((object) (not (null (cdr object))))
     :documentation "Show Table of Contents")
    (object)
  (list (cdr object)))

(define-presentation-to-command-translator overview-doc-xref
    (doc-xref com-show-record-overview doc-examiner
     :gesture :describe
     :menu t
     :priority 6
     :tester ((object) (not (null (cdr object))))
     :documentation "Show Overview")
    (object)
  (list (cdr object)))
