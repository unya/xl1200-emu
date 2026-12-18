;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: CLIM-STYLES; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; styles.lisp — Decoupled, extensible style/palette registry for McCLIM applications.
;;;;
;;;; Designed with zero application-specific dependencies (depends only on McCLIM)
;;;; so it can be extracted cleanly into a standalone common library.

(defpackage "CLIM-STYLES"
  (:use "CLIM" "CLIM-LISP")
  (:export
   #:clim-style
   #:clim-style-p
   #:make-clim-style
   #:style-name
   #:style-label
   #:style-background
   #:style-foreground
   #:style-muted
   #:style-border
   #:style-rule
   #:style-code-bg
   #:style-code-fg
   #:style-accent
   #:style-link
   #:style-selection-bg
   #:style-selection-fg
   #:style-header-bg
   #:style-header-fg
   #:style-title-text-style
   #:style-h1-text-style
   #:style-h2-text-style
   #:style-h3-text-style
   #:style-body-text-style
   #:style-code-text-style
   #:style-label-text-style
   #:style-meta-text-style
   #:*styles*
   #:*default-style-name*
   #:define-style
   #:find-style
   #:list-styles
   #:style-names
   #:next-style
   #:toggle-polarity-style
   #:style-ink
   #:style-text
   #:with-style-ink
   #:with-style-text
   #:apply-style-to-pane
   #:apply-style-to-frame))

(in-package "CLIM-STYLES")

(defstruct (clim-style (:conc-name style-))
  (name :bow :type keyword)
  (label "Black on White (BOW)" :type string)
  ;; Semantic color roles (CLIM inks)
  background
  foreground
  muted
  border
  rule
  code-bg
  code-fg
  accent
  link
  selection-bg
  selection-fg
  header-bg
  header-fg
  ;; Typographic roles (CLIM text-styles)
  (title-text-style (make-text-style :serif :italic :very-large))
  (h1-text-style    (make-text-style :sans-serif :bold :large))
  (h2-text-style    (make-text-style :sans-serif :bold :normal))
  (h3-text-style    (make-text-style :sans-serif :bold :normal))
  (body-text-style  (make-text-style :sans-serif :roman :normal))
  (code-text-style  (make-text-style :fix :roman :normal))
  (label-text-style (make-text-style :serif '(:bold :italic) :normal))
  (meta-text-style  (make-text-style :sans-serif :italic :small)))

(defvar *styles* '()
  "Ordered alist of (keyword . clim-style) preserving registration order.")

(defvar *default-style-name* :bow
  "Default style keyword used when launching a styled frame.")

(defun rgb-hex (hex)
  "Convert 24-bit integer #xRRGGBB into a CLIM RGB ink."
  (make-rgb-color (/ (ldb (byte 8 16) hex) 255.0d0)
                  (/ (ldb (byte 8 8) hex) 255.0d0)
                  (/ (ldb (byte 8 0) hex) 255.0d0)))

(defun register-style (style)
  (let* ((name (style-name style))
         (existing (assoc name *styles*)))
    (if existing
        (setf (cdr existing) style)
        (setf *styles* (append *styles* (list (cons name style)))))
    style))

(defmacro define-style (name &rest args &key label &allow-other-keys)
  "Define and register a named CLIM style palette."
  `(register-style
    (make-clim-style :name ,name
                     :label ,(or label (string-capitalize (symbol-name name)))
                     ,@(loop for (k v) on args by #'cddr
                             unless (eq k :label)
                             append (list k v)))))

(defun find-style (name-or-style &optional (errorp nil))
  "Look up a registered CLIM-STYLE by keyword, string, or pass through a CLIM-STYLE."
  (cond
    ((clim-style-p name-or-style) name-or-style)
    (t
     (let* ((kw (cond
                  ((keywordp name-or-style) name-or-style)
                  ((symbolp name-or-style) (intern (string-upcase (symbol-name name-or-style)) "KEYWORD"))
                  ((stringp name-or-style) (intern (string-upcase name-or-style) "KEYWORD"))
                  (t nil)))
            (found (cdr (assoc kw *styles*))))
       (or found
           (if errorp
               (error "Unknown CLIM style: ~S (available: ~{~S~^, ~})" name-or-style (style-names))
               (cdr (assoc *default-style-name* *styles*))))))))

(defun list-styles ()
  "Return list of all registered CLIM-STYLE objects in registration order."
  (mapcar #'cdr *styles*))

(defun style-names ()
  "Return list of all registered style keywords."
  (mapcar #'car *styles*))

(defun next-style (current)
  "Return the next registered style after CURRENT (wrapping around)."
  (let* ((cur (find-style current))
         (all (list-styles))
         (pos (position (style-name cur) all :key #'style-name)))
    (if (and pos all)
        (nth (mod (1+ pos) (length all)) all)
        (first all))))

(defun toggle-polarity-style (current)
  "Toggle between :bow and :wob (from any other style, switches to :bow)."
  (let ((cur (find-style current)))
    (if (eq (style-name cur) :bow)
        (find-style :wob)
        (find-style :bow))))

(defun style-ink (style role)
  "Fetch semantic ink ROLE from STYLE."
  (let ((st (find-style style)))
    (ecase role
      (:background   (style-background st))
      (:foreground   (style-foreground st))
      (:muted        (style-muted st))
      (:border       (style-border st))
      (:rule         (style-rule st))
      (:code-bg      (style-code-bg st))
      (:code-fg      (style-code-fg st))
      (:accent       (style-accent st))
      (:link         (style-link st))
      (:selection-bg (style-selection-bg st))
      (:selection-fg (style-selection-fg st))
      (:header-bg    (style-header-bg st))
      (:header-fg    (style-header-fg st)))))

(defun style-text (style role)
  "Fetch typographic text-style ROLE from STYLE."
  (let ((st (find-style style)))
    (ecase role
      (:title (style-title-text-style st))
      (:h1    (style-h1-text-style st))
      (:h2    (style-h2-text-style st))
      (:h3    (style-h3-text-style st))
      (:body  (style-body-text-style st))
      (:code  (style-code-text-style st))
      (:label (style-label-text-style st))
      (:meta  (style-meta-text-style st)))))

(defmacro with-style-ink ((stream style role) &body body)
  `(with-drawing-options (,stream :ink (style-ink ,style ,role))
     ,@body))

(defmacro with-style-text ((stream style role) &body body)
  `(with-text-style (,stream (style-text ,style ,role))
     ,@body))

;;; --- Runtime Frame & Sheet Repainting ---

(defun set-sheet-colors (sheet bg fg)
  "Update both BASIC-PANE drawing slots (pane-background / pane-foreground, used by
McCLIM's handle-repaint :around) and the sheet's medium inks."
  (when (slot-exists-p sheet 'pane-background)
    (setf (slot-value sheet 'pane-background) bg))
  (when (slot-exists-p sheet 'pane-foreground)
    (setf (slot-value sheet 'pane-foreground) fg))
  (when (sheet-medium sheet)
    (ignore-errors
      (setf (medium-background sheet) bg
            (medium-foreground sheet) fg))))

(defun apply-style-to-pane (pane style &key (role :normal))
  "Apply STYLE's background and foreground inks to PANE and clear its output history."
  (let* ((st (find-style style))
         (bg (case role
               (:header   (style-header-bg st))
               (:inverted (style-selection-bg st))
               (otherwise (style-background st))))
         (fg (case role
               (:header   (style-header-fg st))
               (:inverted (style-selection-fg st))
               (otherwise (style-foreground st)))))
    (when (typep pane 'sheet)
      (set-sheet-colors pane bg fg)
      (when (typep pane 'clim-stream-pane)
        (ignore-errors (window-clear pane))))))

(defun walk-and-reink-sheets (sheet bg fg border)
  "Recursively update background/foreground on all panes, viewports, scrollers,
and containers. OUTLINED-PANE borders are inked with BORDER so 1px pane dividers
automatically match BOW/WOB/custom styles."
  (when (typep sheet 'sheet)
    (if (typep sheet 'outlined-pane)
        (set-sheet-colors sheet border fg)
        (set-sheet-colors sheet bg fg))
    (dolist (child (sheet-children sheet))
      (walk-and-reink-sheets child bg fg border))))

(defun apply-style-to-frame (frame style &key (header-panes nil) (inverted-panes nil))
  "Apply STYLE to all panes and containers of FRAME, redisplay all panes, and repaint."
  (let ((st (find-style style)))
    (when (frame-top-level-sheet frame)
      (walk-and-reink-sheets (frame-top-level-sheet frame)
                             (style-background st)
                             (style-foreground st)
                             (style-border st)))
    (dolist (pane (frame-current-panes frame))
      (let ((role (cond
                    ((member (pane-name pane) header-panes) :header)
                    ((member (pane-name pane) inverted-panes) :inverted)
                    (t :normal))))
        (apply-style-to-pane pane st :role role)))
    (redisplay-frame-panes frame :force-p t)
    (when (frame-top-level-sheet frame)
      (repaint-sheet (frame-top-level-sheet frame) +everywhere+)
      (dispatch-repaint (frame-top-level-sheet frame) +everywhere+))
    st))

;;; --- Built-in Starter Palettes (Extensible via DEFINE-STYLE) ---

;; 1. Classic Symbolics Black-on-White (BOW)
(define-style :bow
  :label        "Black on White (BOW)"
  :background   +white+
  :foreground   +black+
  :muted        (rgb-hex #x555555)
  :border       +black+
  :rule         (rgb-hex #x222222)
  :code-bg      (rgb-hex #xF2F3F5)
  :code-fg      +black+
  :accent       +black+
  :link         (rgb-hex #x111111)
  :selection-bg +black+
  :selection-fg +white+
  :header-bg    +white+
  :header-fg    +black+)

;; 2. Classic Symbolics White-on-Black (WOB)
(define-style :wob
  :label        "White on Black (WOB)"
  :background   +black+
  :foreground   +white+
  :muted        (rgb-hex #xAAAAAA)
  :border       +white+
  :rule         (rgb-hex #xCCCCCC)
  :code-bg      (rgb-hex #x1A1C1F)
  :code-fg      +white+
  :accent       +white+
  :link         (rgb-hex #xEFEFEF)
  :selection-bg +white+
  :selection-fg +black+
  :header-bg    +black+
  :header-fg    +white+)

;; 3. Warm Ivory Paper (low-glare daytime reading)
(define-style :paper
  :label        "Warm Paper"
  :background   (rgb-hex #xFAF6EE)
  :foreground   (rgb-hex #x1F1D1A)
  :muted        (rgb-hex #x6B655C)
  :border       (rgb-hex #x4A453D)
  :rule         (rgb-hex #x8A8275)
  :code-bg      (rgb-hex #xEFE9DC)
  :code-fg      (rgb-hex #x1F1D1A)
  :accent       (rgb-hex #x2B4C7E)
  :link         (rgb-hex #x1B4B82)
  :selection-bg (rgb-hex #x1F1D1A)
  :selection-fg (rgb-hex #xFAF6EE)
  :header-bg    (rgb-hex #xF2ECDF)
  :header-fg    (rgb-hex #x1F1D1A))

;; 4. Amber Phosphor CRT
(define-style :amber
  :label        "Amber CRT"
  :background   (rgb-hex #x100C06)
  :foreground   (rgb-hex #xFFB642)
  :muted        (rgb-hex #xB37A24)
  :border       (rgb-hex #xCC8E2E)
  :rule         (rgb-hex #x805616)
  :code-bg      (rgb-hex #x1D150A)
  :code-fg      (rgb-hex #xFFD17A)
  :accent       (rgb-hex #xFFD17A)
  :link         (rgb-hex #xFFD98E)
  :selection-bg (rgb-hex #xFFB642)
  :selection-fg (rgb-hex #x100C06)
  :header-bg    (rgb-hex #x161008)
  :header-fg    (rgb-hex #xFFB642))
