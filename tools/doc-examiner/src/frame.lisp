;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: DOC-EXAMINER; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; frame.lisp — Authentic 6-pane Symbolics Document Examiner McCLIM application frame.
;;;; Mirrors genera-original/sys.sct/nsage/ddex/examiner.lisp.

(in-package "DOC-EXAMINER")

(define-application-frame doc-examiner ()
  ((db              :initarg :db              :initform nil :accessor dex-db)
   (style           :initarg :style           :initform (find-style *default-style-name*)
                    :accessor dex-style)
   (current-record  :initarg :current-record  :initform nil :accessor dex-current-record)
   (viewer-mode     :initarg :viewer-mode     :initform :document :accessor dex-viewer-mode) ; :document | :overview | :welcome
   (candidates      :initarg :candidates      :initform nil :accessor dex-candidates)
   (candidate-title :initarg :candidate-title :initform "Books" :accessor dex-candidate-title)
   (bookmarks       :initarg :bookmarks       :initform nil :accessor dex-bookmarks)
   (source-path     :initarg :source-path     :initform nil :accessor dex-source-path))
  (:menu-bar nil)
  (:panes
   (title-pane     :application
                   :height 38 :max-height 44 :min-height 34
                   :min-width 120
                   :scroll-bars nil
                   :display-function 'display-title-pane)
   (viewer-pane    :application
                   :min-width 120
                   :scroll-bars nil
                   :display-function 'display-viewer-pane)
   (candidate-pane :application
                   :min-width 120
                   :scroll-bars nil
                   :display-function 'display-candidate-pane)
   (bookmark-pane  :application
                   :min-width 120
                   :scroll-bars nil
                   :display-function 'display-bookmark-pane)
   (command-pane   :interactor
                   :min-width 120
                   :min-height 84
                   :scroll-bars :vertical)
   (menu-pane      :command-menu
                   :min-width 120
                   :display-function 'display-dex-command-menu
                   :scroll-bars nil))
  (:layouts
   (default
    (spacing (:thickness 2 :width 1240 :height 840)
      (vertically (:spacing 2)
        (4/5 (horizontally (:spacing 2)
               (7/10 (vertically (:spacing 0)
                       (outlining (:thickness 1) title-pane)
                       (:fill (outlining (:thickness 1)
                                (scrolling (:scroll-bars :both) viewer-pane)))))
               (3/10 (vertically (:spacing 2)
                       (1/2 (outlining (:thickness 1)
                              (scrolling (:scroll-bars :vertical) candidate-pane)))
                       (1/2 (outlining (:thickness 1)
                              (scrolling (:scroll-bars :vertical) bookmark-pane)))))))
        (1/5 (horizontally (:spacing 2)
               (7/10 (outlining (:thickness 1) command-pane))
               (3/10 (outlining (:thickness 1) menu-pane)))))))))

(defmethod adopt-frame :after (frame-manager (frame doc-examiner))
  (declare (ignore frame-manager))
  (apply-style-to-frame frame (dex-style frame) :header-panes '(title-pane)))

(defun pane-inner-width (pane)
  (let ((w (or (ignore-errors (bounding-rectangle-width (pane-viewport-region pane)))
               (ignore-errors (bounding-rectangle-width (sheet-region pane)))
               200)))
    (max 100 (- w 4))))

(defun draw-pane-header (pane style title &optional subtitle)
  (setf (stream-cursor-position pane) (values 8 4))
  (with-style-ink (pane style :header-fg)
    (with-style-text (pane style :label)
      (write-string title pane)))
  (when subtitle
    (with-style-ink (pane style :muted)
      (with-style-text (pane style :meta)
        (format pane "  ~A" subtitle))))
  (let ((y (+ (nth-value 1 (stream-cursor-position pane)) 16))
        (w (pane-inner-width pane)))
    (draw-line* pane 0 y w y :ink (style-ink style :border) :line-thickness 1)
    (setf (stream-cursor-position pane) (values 8 (+ y 6)))))

(defun display-title-pane (frame pane)
  (let* ((st (dex-style frame))
         (db (dex-db frame))
         (nrecs (if db (length (doc-convert.db:doc-db-records db)) 0))
         (nfiles (if db (length (doc-convert.db:doc-db-files db)) 0)))
    (setf (stream-cursor-position pane) (values 14 6))
    (with-style-ink (pane st :header-fg)
      (with-style-text (pane st :title)
        (write-string "Document Examiner" pane)))
    (with-style-ink (pane st :muted)
      (with-style-text (pane st :meta)
        (format pane "    [~A]   ~D file~:P, ~D record~:P"
                (style-label st) nfiles nrecs)))))

(defun display-viewer-pane (frame pane)
  (let ((st (dex-style frame))
        (db (dex-db frame))
        (rec (dex-current-record frame)))
    (cond
      ((and rec (eq (dex-viewer-mode frame) :overview))
       (render-overview-graph pane st db rec))
      (rec
       (render-record-in-viewer pane st db rec))
      (t
       (stream-increment-cursor-position pane 0 16)
       (setf (stream-cursor-position pane) (values 20 (nth-value 1 (stream-cursor-position pane))))
       (with-style-ink (pane st :foreground)
         (with-style-text (pane st :h1)
           (format pane "Symbolics Document Examiner~%")))
       (draw-horizontal-rule pane st)
       (stream-increment-cursor-position pane 0 8)
       (setf (stream-cursor-position pane) (values 20 (nth-value 1 (stream-cursor-position pane))))
       (with-style-ink (pane st :foreground)
         (with-style-text (pane st :body)
           (format pane "Click any book or topic in Current Candidates on the right,~%")
           (format pane "or type a command in the Commands pane below (Tab completes):~%~%")
           (format pane "  • Show Candidates <keywords>   — search titles & index tokens~%")
           (format pane "  • Show Documentation <topic>   — open a topic with completion~%")
           (format pane "  • Show Table of Contents       — list subtopics of current book/record~%")
           (format pane "  • Show Overview                — interactive graph of current topic~%")
           (format pane "  • Toggle Polarity              — switch BOW <-> WOB instantly~%")
           (format pane "  • Set Style <style>            — choose ~{~A~^, ~}~%"
                   (mapcar (lambda (k) (string-downcase (symbol-name k))) (style-names)))
           (format pane "  • Export PDF / Markdown / Org  — save current book or topic~%")))))))

(defun display-candidate-pane (frame pane)
  (let ((st (dex-style frame))
        (cands (dex-candidates frame)))
    (draw-pane-header pane st
                      (format nil "Current Candidates (~A)" (dex-candidate-title frame))
                      (format nil "~D" (length cands)))
    (if cands
        (dolist (rec cands)
          (setf (stream-cursor-position pane) (values 10 (nth-value 1 (stream-cursor-position pane))))
          (with-style-text (pane st :body)
            (present rec 'doc-record :stream pane))
          (terpri pane))
        (progn
          (setf (stream-cursor-position pane) (values 10 (nth-value 1 (stream-cursor-position pane))))
          (with-style-ink (pane st :muted)
            (with-style-text (pane st :meta)
              (format pane "(No candidates)~%")))))))

(defun display-bookmark-pane (frame pane)
  (let ((st (dex-style frame))
        (bms (dex-bookmarks frame)))
    (draw-pane-header pane st "Bookmarks" (format nil "~D" (length bms)))
    (if bms
        (dolist (rec bms)
          (setf (stream-cursor-position pane) (values 10 (nth-value 1 (stream-cursor-position pane))))
          (let ((active-p (eq rec (dex-current-record frame))))
            (with-style-text (pane st :body)
              (when active-p
                (with-style-ink (pane st :accent)
                  (write-string "▸ " pane)))
              (present rec 'doc-record :stream pane)))
          (terpri pane))
        (progn
          (setf (stream-cursor-position pane) (values 10 (nth-value 1 (stream-cursor-position pane))))
          (with-style-ink (pane st :muted)
            (with-style-text (pane st :meta)
              (format pane "(Visited topics appear here)~%")))))))

(defun display-dex-command-menu (frame pane)
  "Render the authentic 2-column Document Examiner command menu respecting the active CLIM-STYLE."
  (let ((st (dex-style frame))
        (rows '(("Show Candidates"        com-show-candidates-prompt
                 "Toggle Polarity"        com-toggle-polarity)
                ("Show Documentation"     com-show-documentation-prompt
                 "Cycle Style"            com-cycle-style)
                ("Show Overview"          com-show-overview
                 "Show Books"             com-show-books)
                ("Show Table of Contents" com-show-toc
                 "Quit"                   com-quit))))
    (setf (stream-cursor-position pane) (values 8 8))
    (with-style-ink (pane st :foreground)
      (with-style-text (pane st :body)
        (formatting-table (pane :x-spacing 18 :y-spacing 6)
          (dolist (row rows)
            (formatting-row (pane)
              (formatting-cell (pane)
                (with-output-as-presentation (pane (list (second row)) 'command)
                  (write-string (first row) pane)))
              (formatting-cell (pane)
                (with-output-as-presentation (pane (list (fourth row)) 'command)
                  (write-string (third row) pane))))))))))
