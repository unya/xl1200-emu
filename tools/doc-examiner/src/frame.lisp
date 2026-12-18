;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: DOC-EXAMINER; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; frame.lisp — Authentic 6-pane Symbolics Document Examiner McCLIM application frame.
;;;; Mirrors genera-original/sys.sct/nsage/ddex/examiner.lisp.

(in-package "DOC-EXAMINER")

(setf clim-extensions:*default-vertical-scroll-bar-position* :left)

(defclass dex-viewer-pane (application-pane)
  ())

(define-application-frame doc-examiner ()
  ((db              :initarg :db              :initform nil :accessor dex-db)
   (style           :initarg :style           :initform (find-style *default-style-name*)
                    :accessor dex-style)
   (current-record  :initarg :current-record  :initform nil :accessor dex-current-record)
   (viewer-mode     :initarg :viewer-mode     :initform :document :accessor dex-viewer-mode) ; :document | :overview | :welcome
   (reading-queue   :initarg :reading-queue   :initform #() :accessor dex-reading-queue)
   (reading-start   :initarg :reading-start   :initform 0   :accessor dex-reading-start)
   (reading-next    :initarg :reading-next    :initform 0   :accessor dex-reading-next)
   (appending-p     :initform nil             :accessor dex-appending-p)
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
   (viewer-pane    (make-pane 'dex-viewer-pane
                              :name 'viewer-pane
                              :min-width 120
                              :scroll-bars nil
                              :display-function 'display-viewer-pane))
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
                   :scroll-bars nil)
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
                                (scrolling (:scroll-bars :both
                                            :vertical-scroll-bar-position :left)
                                  viewer-pane)))))
               (3/10 (vertically (:spacing 2)
                       (1/2 (outlining (:thickness 1)
                              (scrolling (:scroll-bars :vertical
                                          :vertical-scroll-bar-position :left)
                                candidate-pane)))
                       (1/2 (outlining (:thickness 1)
                              (scrolling (:scroll-bars :vertical
                                          :vertical-scroll-bar-position :left)
                                bookmark-pane)))))))
        (1/5 (horizontally (:spacing 2)
               (7/10 (outlining (:thickness 1)
                       (scrolling (:scroll-bars :vertical
                                   :vertical-scroll-bar-position :left)
                         command-pane)))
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

;;; --- Seamless Continuous Book Reading Queue ---

(defun flatten-book-records (db root-rec &key (max-records 500))
  "Flatten ROOT-REC and its structural child inclusions in depth-first reading order."
  (let ((seen (make-hash-table :test #'eq))
        (acc '()))
    (labels ((visit (rec)
               (when (and rec (< (length acc) max-records) (not (gethash rec seen)))
                 (setf (gethash rec seen) t)
                 (let ((rtype (doc-convert.sab:sab-sym-name-upcase (doc-convert.sab:sab-record-type rec)))
                       (children (record-direct-children db rec :limit 80)))
                   ;; Skip empty SCRIPT root container when it has children
                   (unless (and (string= rtype "SCRIPT") children)
                     (push rec acc))
                   (dolist (c children)
                     (visit c))))))
      (visit root-rec))
    (coerce (nreverse acc) 'vector)))

(defun append-next-topics-to-viewer (frame pane &optional (count 3))
  "Seamlessly append the next COUNT topics from DEX-READING-QUEUE onto the end of PANE,
preserving the current viewport scroll position."
  (let ((queue (dex-reading-queue frame))
        (next (dex-reading-next frame)))
    (when (and (not (dex-appending-p frame))
               (eq (dex-viewer-mode frame) :document)
               (< next (length queue)))
      (setf (dex-appending-p frame) t)
      (unwind-protect
           (let ((st (dex-style frame))
                 (db (dex-db frame))
                 (end (min (length queue) (+ next count)))
                 (bottom-y (nth-value 3 (bounding-rectangle* (stream-output-history pane)))))
             (setf (stream-cursor-position pane) (values 14 (max 0 bottom-y)))
             (loop for i from next below end
                   for rec = (aref queue i)
                   do (render-single-record-body pane st db rec :is-first nil))
             (setf (dex-reading-next frame) end)
             (change-space-requirements pane))
        (setf (dex-appending-p frame) nil)))))

(defun maybe-extend-continuous-scroll (pane)
  "Check if PANE is scrolled near the bottom of its content; if so, seamlessly append next topics."
  (let ((frame (pane-frame pane)))
    (when (and (typep frame 'doc-examiner)
               (eq (dex-viewer-mode frame) :document)
               (not (dex-appending-p frame))
               (< (dex-reading-next frame) (length (dex-reading-queue frame))))
      (let ((vp (pane-viewport-region pane))
            (hist (stream-output-history pane)))
        (when (and vp hist)
          (let ((vp-bottom (bounding-rectangle-max-y vp))
                (hist-bottom (bounding-rectangle-max-y hist)))
            (when (<= (- hist-bottom vp-bottom) 450)
              (append-next-topics-to-viewer frame pane 3))))))))

(defmethod note-sheet-transformation-changed :after ((pane dex-viewer-pane))
  (ignore-errors (maybe-extend-continuous-scroll pane)))

(defmethod scroll-extent :after ((pane dex-viewer-pane) x y)
  (declare (ignore x y))
  (ignore-errors (maybe-extend-continuous-scroll pane)))

(defun display-viewer-pane (frame pane)
  (let ((st (dex-style frame))
        (db (dex-db frame))
        (rec (dex-current-record frame)))
    (cond
      ((and rec (eq (dex-viewer-mode frame) :overview))
       (render-overview-graph pane st db rec))
      (rec
       (let* ((queue (dex-reading-queue frame))
              (start (dex-reading-start frame)))
         (if (and (plusp (length queue)) (< start (length queue)))
             (let ((end (min (length queue) (+ start 4))))
               (loop for i from start below end
                     for r = (aref queue i)
                     do (render-single-record-body pane st db r :is-first (= i start)))
               (setf (dex-reading-next frame) end))
             (render-record-in-viewer pane st db rec))))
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
