;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: DOC-EXAMINER; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; frame.lisp — Authentic 6-pane Symbolics Document Examiner McCLIM application frame.
;;;; Mirrors genera-original/sys.sct/nsage/ddex/examiner.lisp.

(in-package "DOC-EXAMINER")

(setf clim-extensions:*default-vertical-scroll-bar-position* :left)

(defclass dex-viewer-pane (application-pane)
  ())

(defclass dex-who-line-pane (application-pane)
  ())

(defclass dex-append-event (window-manager-event)
  ())

(defclass dex-wholine-event (window-manager-event)
  ())

(defmethod handle-event ((pane dex-viewer-pane) (event dex-append-event))
  (let ((frame (pane-frame pane)))
    (when (typep frame 'doc-examiner)
      (append-next-topics-to-viewer frame pane 2))))

(defmethod handle-event ((pane dex-who-line-pane) (event dex-wholine-event))
  (let ((frame (pane-frame pane)))
    (when (typep frame 'doc-examiner)
      (window-clear pane)
      (redisplay-frame-pane frame pane :force-p t))))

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
   (ir-cache        :initform (make-hash-table :test #'eq) :accessor dex-ir-cache)
   (last-scroll-ts  :initform 0               :accessor dex-last-scroll-ts)
   (last-scroll-y   :initform 0               :accessor dex-last-scroll-y)
   (scroll-pending  :initform nil             :accessor dex-scroll-pending)
   (watcher-alive   :initform nil             :accessor dex-watcher-alive)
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
                   :display-time t
                   :display-function 'display-title-pane)
   (viewer-pane    (make-pane 'dex-viewer-pane
                              :name 'viewer-pane
                              :min-width 120
                              :scroll-bars nil
                              :display-time t
                              :end-of-page-action :allow
                              :end-of-line-action :allow
                              :display-function 'display-viewer-pane))
   (candidate-pane :application
                   :min-width 120
                   :scroll-bars nil
                   :display-time t
                   :end-of-page-action :allow
                   :end-of-line-action :allow
                   :display-function 'display-candidate-pane)
   (bookmark-pane  :application
                   :min-width 120
                   :scroll-bars nil
                   :display-time t
                   :end-of-page-action :allow
                   :end-of-line-action :allow
                   :display-function 'display-bookmark-pane)
   (command-pane   :interactor
                   :min-width 120
                   :min-height 84
                   :scroll-bars nil)
   (menu-pane      :command-menu
                   :min-width 120
                   :display-time t
                   :display-function 'display-dex-command-menu
                   :scroll-bars nil)
   (pointer-doc    :pointer-documentation
                   :height 22 :min-height 20 :max-height 24
                   :min-width 120
                   :text-style (make-text-style :fix :roman :small)
                   :scroll-bars nil)
   (who-line-pane  (make-pane 'dex-who-line-pane
                              :name 'who-line-pane
                              :height 22 :min-height 20 :max-height 24
                              :min-width 120
                              :scroll-bars nil
                              :display-time t
                              :end-of-line-action :allow
                              :end-of-page-action :allow
                              :display-function 'display-who-line-pane)))
  (:layouts
   (default
    (spacing (:thickness 2 :width 1240 :height 860)
      (vertically (:spacing 2)
        (:fill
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
                  (3/10 (outlining (:thickness 1) menu-pane))))))
        (outlining (:thickness 1) pointer-doc)
        (outlining (:thickness 1) who-line-pane))))))

(defun apply-dex-style (frame style)
  "Apply STYLE to all Document Examiner panes including header and inverted pointer-doc bar."
  (apply-style-to-frame frame style
                        :header-panes '(title-pane)
                        :inverted-panes '(pointer-doc)))

(defmethod adopt-frame :after (frame-manager (frame doc-examiner))
  (declare (ignore frame-manager))
  (apply-dex-style frame (dex-style frame))
  (start-scroll-watcher frame))

(defmethod disown-frame :before (frame-manager (frame doc-examiner))
  (declare (ignore frame-manager))
  (setf (dex-watcher-alive frame) nil))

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
         (nfiles (if db (length (doc-convert.db:doc-db-files db)) 0))
         (w (pane-inner-width pane))
         (title "Document Examiner")
         (title-ts (style-text st :title))
         (title-w (text-size pane title :text-style title-ts))
         (title-x (max 14 (round (/ (- w title-w) 2))))
         (status (format nil "[~A]  ~D file~:P, ~D record~:P"
                         (style-label st) nfiles nrecs))
         (meta-ts (style-text st :meta))
         (status-w (text-size pane status :text-style meta-ts)))
    (setf (stream-cursor-position pane) (values title-x 5))
    (with-style-ink (pane st :header-fg)
      (with-text-style (pane title-ts)
        (write-string title pane)))
    (when (> (- w status-w 12) (+ title-x title-w 12))
      (setf (stream-cursor-position pane) (values (- w status-w 10) 11))
      (with-style-ink (pane st :muted)
        (with-text-style (pane meta-ts)
          (write-string status pane))))))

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

(defun append-next-topics-to-viewer (frame pane &optional (count 2))
  "Seamlessly append the next COUNT topics from DEX-READING-QUEUE off-screen
(:record t :draw nil) so no visible page-building flicker occurs, then update
space requirements and repaint only if newly added content is in the viewport."
  (let ((queue (dex-reading-queue frame))
        (next (dex-reading-next frame)))
    (when (and (not (dex-appending-p frame))
               (eq (dex-viewer-mode frame) :document)
               (< next (length queue)))
      (setf (dex-appending-p frame) t)
      (unwind-protect
           (let* ((st (dex-style frame))
                  (db (dex-db frame))
                  (cache (dex-ir-cache frame))
                  (end (min (length queue) (+ next count)))
                  (old-bottom (nth-value 3 (bounding-rectangle* (stream-output-history pane)))))
             (with-output-recording-options (pane :record t :draw nil)
               (setf (stream-cursor-position pane) (values 14 (max 0 old-bottom)))
               (loop for i from next below end
                     for rec = (aref queue i)
                     do (render-single-record-body pane st db rec
                                                   :is-first nil
                                                   :ir-cache cache)))
             (setf (dex-reading-next frame) end)
             (change-space-requirements pane)
             (refresh-who-line frame)
             ;; Sync last-scroll-y with current viewport and clear pending flag so no
             ;; residual layout scroll-extent can re-trigger another append.
             (let ((vp (pane-viewport-region pane)))
               (when vp
                 (setf (dex-last-scroll-y frame) (bounding-rectangle-min-y vp)
                       (dex-scroll-pending frame) nil)
                 ;; Only repaint if the appended area is currently visible in the viewport
                 (when (>= (bounding-rectangle-max-y vp) (- old-bottom 40))
                   (repaint-sheet pane vp)))))
        (setf (dex-appending-p frame) nil)))))

(defun viewer-near-bottom-p (pane &optional (threshold 450))
  (let ((vp (pane-viewport-region pane))
        (hist (stream-output-history pane)))
    (when (and vp hist)
      (<= (- (bounding-rectangle-max-y hist) (bounding-rectangle-max-y vp))
          threshold))))

(defun prefetch-upcoming-topics (frame &optional (ahead 3))
  "Pre-hydrate .sab bodies and pre-lower IR-DOCs off the UI thread so appends are <5 ms."
  (let* ((queue (dex-reading-queue frame))
         (next (dex-reading-next frame))
         (db (dex-db frame))
         (cache (dex-ir-cache frame))
         (end (min (length queue) (+ next ahead))))
    (when (and db (< next end))
      (loop for i from next below end
            for rec = (aref queue i)
            unless (gethash rec cache)
            do (ignore-errors
                 (doc-convert.sab:ensure-sab-record-loaded rec)
                 (setf (gethash rec cache)
                       (doc-convert.ir:build-document-from-record db rec :max-depth 0)))))))

(defun start-scroll-watcher (frame)
  "Spawn a single lightweight per-frame watcher thread that:
1. Pre-hydrates upcoming book topics in the background (off the UI thread).
2. Debounces mouse-wheel scrolling (waits 150ms after last scroll event) before
   queuing a single non-blocking append command so user input is never blocked."
  (unless (dex-watcher-alive frame)
    (setf (dex-watcher-alive frame) t)
    (bt:make-thread
     (lambda ()
       (let ((debounce-ticks (round (* 0.15 internal-time-units-per-second)))
             (tick-count 0))
         (loop while (and (dex-watcher-alive frame)
                          (not (eq (frame-state frame) :disowned)))
               do (sleep 0.08)
                  (incf tick-count)
                  (ignore-errors
                    ;; Refresh who-line clock quietly every ~10 seconds
                    (when (and (zerop (mod tick-count 125))
                               (eq (frame-state frame) :enabled))
                      (let ((wp (find-pane-named frame 'who-line-pane)))
                        (when wp
                          (queue-event wp (make-instance 'dex-wholine-event :sheet wp)))))
                    (when (and (eq (frame-state frame) :enabled)
                               (eq (dex-viewer-mode frame) :document))
                      ;; Background prefetch next 2 topics off the UI thread
                      (prefetch-upcoming-topics frame 2)
                      ;; Only trigger append once user scrolling has settled for >=150ms
                      (when (and (dex-scroll-pending frame)
                                 (not (dex-appending-p frame))
                                 (>= (- (get-internal-real-time) (dex-last-scroll-ts frame))
                                     debounce-ticks))
                        (setf (dex-scroll-pending frame) nil)
                        (let ((vp (find-pane-named frame 'viewer-pane)))
                          (when (and vp
                                     (< (dex-reading-next frame) (length (dex-reading-queue frame)))
                                     (viewer-near-bottom-p vp 500))
                            (queue-event vp (make-instance 'dex-append-event :sheet vp))))))))))
     :name "dex-scroll-watcher")))

(defun note-viewer-scrolled (pane y)
  "O(1) non-blocking scroll notification — ignores internal scroll-extent calls
during append and only arms pending check on genuine downward user scrolling."
  (let ((frame (pane-frame pane)))
    (when (and (typep frame 'doc-examiner)
               (not (dex-appending-p frame))
               (eq (dex-viewer-mode frame) :document)
               (< (dex-reading-next frame) (length (dex-reading-queue frame))))
      (let ((prev-y (dex-last-scroll-y frame)))
        (setf (dex-last-scroll-y frame) y)
        (when (and (> y 0) (> y prev-y))
          (setf (dex-last-scroll-ts frame) (get-internal-real-time)
                (dex-scroll-pending frame) t))))))

(defmethod scroll-extent :after ((pane dex-viewer-pane) x y)
  (declare (ignore x))
  (note-viewer-scrolled pane y))

(defun display-viewer-pane (frame pane)
  (let ((st (dex-style frame))
        (db (dex-db frame))
        (rec (dex-current-record frame)))
    (cond
      ((and rec (eq (dex-viewer-mode frame) :overview))
       (render-overview-graph pane st db rec))
      (rec
       (let* ((queue (dex-reading-queue frame))
              (start (dex-reading-start frame))
              (cache (dex-ir-cache frame)))
         (if (and (plusp (length queue)) (< start (length queue)))
             (let ((end (min (length queue)
                             (max (+ start 3) (dex-reading-next frame)))))
               (loop for i from start below end
                     for r = (aref queue i)
                     do (render-single-record-body pane st db r
                                                   :is-first (= i start)
                                                   :ir-cache cache))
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

(defun wrap-plain-string (pane text max-width)
  "Word-wrap TEXT to fit within MAX-WIDTH pixels on PANE under its current text style."
  (let ((words '())
        (len (length text))
        (i 0))
    (loop while (< i len)
          do (loop while (and (< i len) (member (char text i) '(#\Space #\Tab #\Newline)))
                   do (incf i))
             (let ((start i))
               (loop while (and (< i len) (not (member (char text i) '(#\Space #\Tab #\Newline))))
                     do (incf i))
               (when (> i start)
                 (push (subseq text start i) words))))
    (setf words (nreverse words))
    (if (null words)
        (list "")
        (let ((lines '())
              (cur (first words)))
          (dolist (w (rest words))
            (let ((cand (concatenate 'string cur " " w)))
              (if (<= (text-size pane cand) max-width)
                  (setf cur cand)
                  (progn
                    (push cur lines)
                    (setf cur w)))))
          (push cur lines)
          (nreverse lines)))))

(defun render-toc-candidate-row (pane style entry active-p)
  "Render a single indented TOC tree node with subtle muted branch guides,
clean breathing room, and hanging-indent word wrapping."
  (let* ((rec (toc-entry-record entry))
         (depth (toc-entry-depth entry))
         (x0 12)
         (indent 14)
         (text-x (+ x0 (* depth indent) (if (plusp depth) 4 0)))
         (avail-w (max 60 (- (pane-inner-width pane) text-x 10)))
         (y (nth-value 1 (stream-cursor-position pane)))
         (mid-y (+ y 7))
         (branch-ink (style-ink style :muted))
         (title (doc-convert.sab:sab-record-title rec))
         (rtype (doc-convert.sab:sab-sym-name-upcase (doc-convert.sab:sab-record-type rec)))
         (badge (unless (member rtype '("SECTION" "SUBSECTION" "SUBSUBSECTION" "CHAPTER" "SCRIPT")
                                :test #'string=)
                  (format nil " [~A]" (string-downcase rtype))))
         (full-text (if badge (concatenate 'string title badge) title)))
    (setf (stream-cursor-position pane) (values text-x y))
    (with-style-text (pane style (if (zerop depth) :h3 :body))
      (let* ((prefix-w (if active-p (text-size pane "▸ ") 0))
             (wrap-x (+ text-x prefix-w))
             (lines (wrap-plain-string pane full-text (max 50 (- avail-w prefix-w)))))
        (when active-p
          (with-style-ink (pane style :accent)
            (write-string "▸ " pane)))
        (with-output-as-presentation (pane rec 'doc-record)
          (with-style-ink (pane style :foreground)
            (loop for line in lines
                  for idx from 0
                  do (when (plusp idx)
                       (setf (stream-cursor-position pane)
                             (values wrap-x (nth-value 1 (stream-cursor-position pane)))))
                     (write-string line pane)
                     (terpri pane)
                     (stream-increment-cursor-position pane 0 1))))))
    ;; Subtle muted tree branch lines with breathing room before text
    (let ((end-y (nth-value 1 (stream-cursor-position pane))))
      (when (plusp depth)
        (loop for anc-last in (toc-entry-ancestors-last entry)
              for lvl from 1
              unless anc-last
              do (let ((tx (+ x0 (* (1- lvl) indent) 4)))
                   (draw-line* pane tx (- y 1) tx end-y
                               :ink branch-ink :line-thickness 1)))
        (let ((bx (+ x0 (* (1- depth) indent) 4)))
          (draw-line* pane bx (- y 1)
                      bx (if (toc-entry-last-sibling-p entry) mid-y end-y)
                      :ink branch-ink :line-thickness 1)
          (draw-line* pane bx mid-y (+ bx 7) mid-y
                      :ink branch-ink :line-thickness 1))))))

(defun display-candidate-pane (frame pane)
  (let ((st (dex-style frame))
        (cands (dex-candidates frame))
        (cur (dex-current-record frame)))
    (draw-pane-header pane st
                      (format nil "Current Candidates (~A)" (dex-candidate-title frame))
                      (format nil "~D" (length cands)))
    (if cands
        (dolist (item cands)
          (if (toc-entry-p item)
              (render-toc-candidate-row pane st item (eq (toc-entry-record item) cur))
              (progn
                (setf (stream-cursor-position pane) (values 10 (nth-value 1 (stream-cursor-position pane))))
                (with-style-text (pane st :body)
                  (when (eq item cur)
                    (with-style-ink (pane st :accent)
                      (write-string "▸ " pane)))
                  (present item 'doc-record :stream pane))
                (terpri pane))))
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

(defun format-genera-timestamp ()
  "Format local time in classic Genera who-line style: [Fri 18 Dec 20:41:05]."
  (multiple-value-bind (sec min hour day month year dow)
      (decode-universal-time (get-universal-time))
    (declare (ignore year))
    (let ((dnames #("Mon" "Tue" "Wed" "Thu" "Fri" "Sat" "Sun"))
          (mnames #("" "Jan" "Feb" "Mar" "Apr" "May" "Jun" "Jul" "Aug" "Sep" "Oct" "Nov" "Dec")))
      (format nil "[~A ~D ~A ~2,'0D:~2,'0D:~2,'0D]"
              (aref dnames dow) day (aref mnames month) hour min sec))))

(defun refresh-who-line (frame)
  "Immediately redraw the bottom Genera-style who-line status bar."
  (let ((wp (find-pane-named frame 'who-line-pane)))
    (when wp
      (window-clear wp)
      (redisplay-frame-pane frame wp :force-p t))))

(defun display-who-line-pane (frame pane)
  "Render the bottom Genera-style who-line status bar."
  (let* ((st (dex-style frame))
         (rec (dex-current-record frame))
         (mode (dex-viewer-mode frame))
         (q (dex-reading-queue frame))
         (qlen (length q))
         (qstart (dex-reading-start frame))
         (qnext (dex-reading-next frame))
         (title (if rec (doc-convert.sab:sab-record-title rec) "Welcome"))
         (short-title (if (> (length title) 44)
                          (concatenate 'string (subseq title 0 41) "...")
                          title))
         (state-str (case mode
                      (:overview (format nil "Overview: ~A" short-title))
                      (:document (if (and rec (> qlen 1))
                                     (format nil "Viewer: ~A  (~D-~D/~D)"
                                             short-title (1+ qstart) (max (1+ qstart) qnext) qlen)
                                     (format nil "Viewer: ~A" short-title)))
                      (otherwise "Viewer: Ready")))
         (right-str (format nil "Style: ~A   L:Read  M:Overview  R:Menu"
                            (string-upcase (symbol-name (style-name st)))))
         (ts (make-text-style :fix :roman :small))
         (w (pane-inner-width pane))
         (rw (text-size pane right-str :text-style ts)))
    (setf (stream-cursor-position pane) (values 8 3))
    (with-style-ink (pane st :foreground)
      (with-text-style (pane ts)
        (format pane "~A   DOC-EXAMINER   ~A" (format-genera-timestamp) state-str)))
    (let ((cur-x (nth-value 0 (stream-cursor-position pane))))
      (when (> (- w rw 10) (+ cur-x 16))
        (setf (stream-cursor-position pane) (values (- w rw 10) 3))
        (with-style-ink (pane st :muted)
          (with-text-style (pane ts)
            (write-string right-str pane)))))))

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
    (setf (stream-cursor-position pane) (values 14 10))
    (with-style-ink (pane st :foreground)
      (with-text-style (pane (make-text-style :serif :italic :normal))
        (formatting-table (pane :x-spacing 24 :y-spacing 8)
          (dolist (row rows)
            (formatting-row (pane)
              (formatting-cell (pane)
                (with-output-as-presentation (pane (list (second row)) 'command)
                  (write-string (first row) pane)))
              (formatting-cell (pane)
                (with-output-as-presentation (pane (list (fourth row)) 'command)
                  (write-string (third row) pane))))))))))
