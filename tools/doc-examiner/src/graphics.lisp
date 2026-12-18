;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: DOC-EXAMINER; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; graphics.lisp — Decoder & McCLIM renderer for Symbolics Binary Graphics
;;;;                 (=sab-code-picture= :GRAPHIC-EDITOR payloads).
;;;; Derived from genera-original/sys.sct/dynamic-windows/binary-graphics.lisp
;;;; and graphics-generics.lisp.

(in-package "DOC-EXAMINER")

;;; Exact keyword table from binary-graphics.lisp (lines 258-274)
(defparameter *bg-keywords*
  #(:bevel :butt :miter :none :round :square
    :draw :erase :flip
    :baseline :bottom :center :left :right :top
    :anti-cyclic :clamped :cyclic :relaxed
    :non-zero :odd-even
    :alu :attachment-x :attachment-y :character-style :clockwise :closed :copy-image
    :dash-pattern :scale-dashes :dashed :draw-end-point :draw-partial-dashes :end-angle
    :end-relaxation :end-slope-dx :end-slope-dy :filled :gray-level :handedness :image-bottom
    :image-left :image-right :image-top :initial-dash-phase :inner-x-radius :inner-y-radius
    :join-to-path :line-end-shape :line-joint-shape :mask :new-value :number-of-samples :opaque
    :pattern :points-are-convex-p :start-angle :start-relaxation :start-slope-dx :start-slope-dy
    :stretch-p :thickness :toward-x :toward-y :winding-rule
    :scale-thickness :character-size :string-width :scale-down-allowed :mask-x :mask-y
    :color :stipple :tile :shape :record-as-text :scan-conversion-mode
    :round-coordinates :center-circles :host-allowed :sketch :flatness
    :object :type :single-box :allow-sensitive-inferiors))

(defparameter *bg-op-names*
  '((0 . nil)
    (1 . :draw-point)
    (2 . :draw-line)
    (3 . :draw-lines)
    (4 . :draw-rectangle)
    (5 . :draw-triangle)
    (6 . :draw-polygon)
    (7 . :draw-regular-polygon)
    (8 . :draw-ellipse)
    (9 . :draw-bezier-curve)
    (10 . :draw-cubic-spline)
    (11 . :draw-path)
    (12 . :draw-string)
    (13 . :draw-glyph)
    (14 . :draw-circular-arc-to)
    (15 . :draw-circular-arc-through-point-to)
    (16 . :draw-image)
    (17 . :draw-string-image)
    (18 . :draw-line-to)
    (19 . :close-path)
    (25 . :draw-bezier-curve-to)
    (26 . :draw-conic-section)
    (27 . :draw-conic-section-to)))

(defun bg-op-name (opcode)
  (cdr (assoc opcode *bg-op-names* :test #'eql)))

;;; --- Binary Cursor & IEEE-754 Float Helpers ---

(defstruct bg-cur
  (bytes #() :type (simple-array (unsigned-byte 8) (*)))
  (pos 0 :type fixnum)
  (end 0 :type fixnum)
  (subrs (make-array 256 :initial-element nil)))

(defun bg-u8 (c)
  (let ((p (bg-cur-pos c)))
    (if (< p (bg-cur-end c))
        (progn (setf (bg-cur-pos c) (1+ p)) (aref (bg-cur-bytes c) p))
        nil)))

(defun bg-u16 (c)
  (let ((b0 (bg-u8 c)) (b1 (bg-u8 c)))
    (if (and b0 b1) (logior b0 (ash b1 8)) 0)))

(defun bg-u32 (c)
  (let ((b0 (bg-u8 c)) (b1 (bg-u8 c)) (b2 (bg-u8 c)) (b3 (bg-u8 c)))
    (if (and b0 b1 b2 b3)
        (logior b0 (ash b1 8) (ash b2 16) (ash b3 24))
        0)))

(defun bg-s32 (c)
  (let ((u (bg-u32 c)))
    (if (logbitp 31 u) (- u #x100000000) u)))

(defun bits->ieee-single (u32)
  "Portable IEEE-754 binary32 decode to CL single-float."
  (let ((sign (if (logbitp 31 u32) -1.0f0 1.0f0))
        (exp  (ldb (byte 8 23) u32))
        (frac (ldb (byte 23 0) u32)))
    (cond
      ((and (zerop exp) (zerop frac)) (* sign 0.0f0))
      ((zerop exp) (* sign (scale-float (float frac 1.0f0) -149)))
      ((= exp 255) 0.0f0)
      (t (* sign (scale-float (float (logior #x800000 frac) 1.0f0) (- exp 150)))))))

(defun bits->ieee-double (hi lo)
  "Portable IEEE-754 binary64 decode to CL double-float."
  (let ((sign (if (logbitp 31 hi) -1.0d0 1.0d0))
        (exp  (ldb (byte 11 20) hi))
        (frac (logior (ash (ldb (byte 20 0) hi) 32) lo)))
    (cond
      ((and (zerop exp) (zerop frac)) (* sign 0.0d0))
      ((zerop exp) (* sign (scale-float (float frac 1.0d0) -1074)))
      ((= exp 2047) 0.0d0)
      (t (* sign (scale-float (float (logior #x10000000000000 frac) 1.0d0) (- exp 1075)))))))

(defstruct bg-raster
  (byte-size 1 :type fixnum)
  (width 0 :type fixnum)
  (height 0 :type fixnum)
  (data #() :type (simple-array (unsigned-byte 8) (*))))

;;; --- Binary Graphics Stream Decoder ---

(declaim (ftype (function (t) t) bg-decode-forms bg-next-value))

(defun bg-decode-operation (op c)
  (let ((args '()))
    (catch 'bg-end
      (loop
        (let ((v (bg-next-value c)))
          (push v args))))
    (cons op (nreverse args))))

(defun bg-read-command (byte c)
  "Decode one command byte; returns (values value kind) where kind is :value, :form, or :effect."
  (case byte
    (50 (throw 'bg-end nil))                                      ; %op-end
    (51 (bg-u8 c) (values nil :effect))                           ; %op-format-version
    (52 (values (+ (or (bg-u8 c) 128) -128) :value))              ; %op-small-integer
    (53 (values (+ (bg-u16 c) -32768) :value))                    ; %op-medium-integer
    (54 (values (bg-s32 c) :value))                               ; %op-large-integer
    (55 (let* ((nbits (bg-u16 c))
               (nbytes (ceiling nbits 8))
               (n 0))
          (dotimes (i nbytes)
            (setf n (dpb (or (bg-u8 c) 0) (byte 8 (* i 8)) n)))
          (values n :value)))                                     ; %op-very-large-integer
    (61 (let* ((nbits (bg-u16 c))
               (nbytes (ceiling nbits 8))
               (n 0))
          (dotimes (i nbytes)
            (setf n (dpb (or (bg-u8 c) 0) (byte 8 (* i 8)) n)))
          (values (- n) :value)))                                 ; %op-very-large-negative-integer
    (56 (let* ((num (bg-next-value c))
               (den (bg-next-value c)))
          (values (if (and (numberp num) (numberp den) (not (zerop den)))
                      (/ (float num 1.0d0) (float den 1.0d0))
                      0.0d0)
                  :value)))                                       ; %op-ratio
    (57 (values (bits->ieee-single (bg-u32 c)) :value))           ; %op-single-float
    (58 (let ((hi (bg-u32 c)) (lo (bg-u32 c)))
          (values (bits->ieee-double hi lo) :value)))             ; %op-double-float
    (59 (let* ((npts (bg-next-value c))
               (arr (make-array (* npts 2) :initial-element 0)))
          (dotimes (i (* npts 2))
            (setf (aref arr i) (bg-next-value c)))
          (values arr :value)))                                   ; %op-point-sequence
    (60 (let ((raw (bg-next-value c)))
          (values (/ (* (float raw 1.0d0) (* 2.0d0 pi)) 3600.0d0) :value))) ; %op-angle
    (62 (values t :value))                                        ; %op-true
    (63 (values nil :value))                                      ; %op-false
    (64 (let ((idx (or (bg-u8 c) 0)))
          (values (if (< idx (length *bg-keywords*))
                      (aref *bg-keywords* idx)
                      :unknown)
                  :value)))                                       ; %op-keyword
    (72 (let* ((len (bg-next-value c))
               (arr (make-array len :initial-element 0)))
          (dotimes (i len)
            (setf (aref arr i) (bg-next-value c)))
          (values arr :value)))                                   ; %op-dash-pattern
    (73 (let ((r (bg-next-value c))
              (g (bg-next-value c))
              (b (bg-next-value c)))
          (values (list :rgb r g b) :value)))                     ; %op-color
    (20 (let* ((len (or (bg-u8 c) 0))
               (start (bg-cur-pos c))
               (end (min (bg-cur-end c) (+ start len))))
          (setf (bg-cur-pos c) end)
          (values (doc-convert.charset:lispm-bytes->unicode-string (bg-cur-bytes c) start end)
                  :value)))                                       ; %op-thin-string
    (21 (let* ((len (bg-next-value c))
               (out (make-string-output-stream)))
          ;; Best-effort epsilon-decoded fat string (skip escape bytes cleanly)
          (dotimes (i len)
            (let ((b (or (bg-u8 c) 32)))
              (write-char (doc-convert.charset:lispm-byte->unicode b) out)))
          (values (get-output-stream-string out) :value)))        ; %op-fat-string
    (22 (values (cons :path-fn (bg-decode-forms c)) :value))      ; %op-path-function
    (23 (let* ((bsize (or (bg-u8 c) 1))
               (w (bg-next-value c))
               (h (bg-next-value c))
               (nbytes (* (ceiling (* w bsize) 8) h))
               (start (bg-cur-pos c))
               (end (min (bg-cur-end c) (+ start nbytes))))
          (setf (bg-cur-pos c) end)
          (values (make-bg-raster :byte-size bsize :width w :height h
                                  :data (subseq (bg-cur-bytes c) start end))
                  :value)))                                       ; %op-raster-image
    (24 (let* ((len (or (bg-u8 c) 0))
               (start (bg-cur-pos c))
               (end (min (bg-cur-end c) (+ start len))))
          (setf (bg-cur-pos c) end)
          (values (list :char-style
                        (doc-convert.charset:lispm-bytes->unicode-string (bg-cur-bytes c) start end))
                  :value)))                                       ; %op-character-style
    (65 (let* ((idx (or (bg-u8 c) 0))
               (body (bg-decode-forms c)))
          (setf (aref (bg-cur-subrs c) idx) body)
          (values (list :call-subr idx) :form)))                  ; %op-subroutine-definition
    (66 (values (list :call-subr (or (bg-u8 c) 0)) :form))        ; %op-subroutine-call
    (67 (values (list :set-position (bg-next-value c) (bg-next-value c)) :form)) ; %op-set-position
    (68 (let ((m (make-array 6 :initial-element 0.0d0)))
          (dotimes (i 6)
            (setf (aref m i) (float (bg-next-value c) 1.0d0)))
          (values (list :set-transform m) :form)))                ; %op-transform-matrix
    (69 (let ((_clip (bg-decode-forms c))
              (body (bg-decode-forms c)))
          (declare (ignore _clip))
          (values (cons :group body) :form)))                     ; %op-clip-from-output
    (70 (let ((body (bg-decode-forms c))
              (_args (bg-decode-operation :clip-mask c)))
          (declare (ignore _args))
          (values (cons :group body) :form)))                     ; %op-clip-from-mask
    (71 (let ((_path (bg-decode-forms c))
              (body (bg-decode-forms c))
              (_args (bg-decode-operation :clip-path c)))
          (declare (ignore _path _args))
          (values (cons :group body) :form)))                     ; %op-clip-from-path
    (74 (let ((body (bg-decode-forms c))
              (_args (bg-decode-operation :scan-mode c)))
          (declare (ignore _args))
          (values (cons :group body) :form)))                     ; %op-scan-conversion-mode
    (t (values nil :unknown))))

(defun bg-next-value (c)
  (loop
    (let ((b (bg-u8 c)))
      (unless b (throw 'bg-end nil))
      (multiple-value-bind (val kind) (bg-read-command b c)
        (cond
          ((eq kind :value) (return val))
          ((eq kind :effect) nil)
          (t (throw 'bg-end nil)))))))

(defun bg-decode-forms (c)
  (let ((forms '()))
    (catch 'bg-end
      (loop
        (let ((b (bg-u8 c)))
          (unless b (return))
          (let ((op (bg-op-name b)))
            (if op
                (push (bg-decode-operation op c) forms)
                (multiple-value-bind (val kind) (bg-read-command b c)
                  (case kind
                    (:form (push val forms))
                    (:effect nil)
                    (t (return)))))))))
    (nreverse forms)))

(defun decode-binary-graphics (octets)
  "Decode a Symbolics binary-graphics octet vector into (values forms subrs-vector)."
  (let ((c (make-bg-cur :bytes octets :pos 0 :end (length octets))))
    (values (bg-decode-forms c) (bg-cur-subrs c))))

;;; --- Transform & Bounding Box + McCLIM Execution ---

(defun bg-xform-pt (m x y)
  "Apply Symbolics 2x3 affine matrix #(m0 m1 m2 m3 m4 m5) to (x, y)."
  (let ((fx (float x 1.0d0))
        (fy (float y 1.0d0)))
    (values (+ (* (aref m 0) fx) (* (aref m 2) fy) (aref m 4))
            (+ (* (aref m 1) fx) (* (aref m 3) fy) (aref m 5)))))

(defun bg-parse-char-style (spec)
  "Map Symbolics character-style string like 'FIX.ROMAN.NORMAL' to a CLIM text-style."
  (let* ((s (if (and (consp spec) (eq (first spec) :char-style))
                (string-upcase (second spec))
                ""))
         (fam (cond ((search "FIX" s) :fix)
                    ((search "DUTCH" s) :serif)
                    ((search "EUREX" s) :serif)
                    (t :sans-serif)))
         (face (cond ((and (search "BOLD" s) (search "ITALIC" s)) '(:bold :italic))
                     ((search "BOLD" s) :bold)
                     ((search "ITALIC" s) :italic)
                     (t :roman)))
         (sz (cond ((search "VERY-LARGE" s) :large)
                   ((search "LARGE" s) :normal)
                   ((search "VERY-SMALL" s) :tiny)
                   ((search "SMALL" s) :very-small)
                   (t :small))))
    (make-text-style fam face sz)))

(defun bg-resolve-ink (plist style)
  "Choose a CLIM ink respecting BOW/WOB/custom style, :alu, :gray-level, and :color."
  (let ((alu (getf plist :alu :draw))
        (gray (getf plist :gray-level 1))
        (col (getf plist :color)))
    (cond
      ((eq alu :erase) (style-ink style :background))
      ((and (consp col) (eq (first col) :rgb))
       (make-rgb-color (float (second col) 1.0d0)
                       (float (third col) 1.0d0)
                       (float (fourth col) 1.0d0)))
      ((and (numberp gray) (< gray 0.85))
       (if (< gray 0.35)
           (style-ink style :code-bg)
           (style-ink style :muted)))
      (t (style-ink style :foreground)))))

(defun bg-compute-bounds (forms subrs)
  "Compute (values min-x min-y max-x max-y) over all decoded graphics forms."
  (let ((min-x 1.0d9) (min-y 1.0d9) (max-x -1.0d9) (max-y -1.0d9)
        (cur-m #(1.0d0 0.0d0 0.0d0 1.0d0 0.0d0 0.0d0))
        (cur-x 0.0d0) (cur-y 0.0d0))
    (labels ((add-pt (x y)
               (multiple-value-bind (tx ty) (bg-xform-pt cur-m x y)
                 (when (< tx min-x) (setf min-x tx))
                 (when (< ty min-y) (setf min-y ty))
                 (when (> tx max-x) (setf max-x tx))
                 (when (> ty max-y) (setf max-y ty))))
             (walk (flist)
               (dolist (f flist)
                 (let ((op (first f)) (args (rest f)))
                   (case op
                     (:set-transform (setf cur-m (first args)))
                     (:set-position (setf cur-x (first args) cur-y (second args))
                                    (add-pt cur-x cur-y))
                     (:group (walk args))
                     (:call-subr
                      (let ((saved cur-m)
                            (body (aref subrs (first args))))
                        (when body (walk body))
                        (setf cur-m saved)))
                     (:draw-point (add-pt (first args) (second args)))
                     (:draw-line
                      (add-pt (first args) (second args))
                      (add-pt (third args) (fourth args)))
                     (:draw-line-to
                      (add-pt cur-x cur-y)
                      (setf cur-x (first args) cur-y (second args))
                      (add-pt cur-x cur-y))
                     (:draw-rectangle
                      (add-pt (first args) (second args))
                      (add-pt (third args) (fourth args)))
                     (:draw-triangle
                      (add-pt (first args) (second args))
                      (add-pt (third args) (fourth args))
                      (add-pt (fifth args) (sixth args)))
                     ((:draw-lines :draw-polygon :draw-cubic-spline)
                      (let ((pts (first args)))
                        (when (vectorp pts)
                          (loop for i from 0 below (1- (length pts)) by 2
                                do (add-pt (aref pts i) (aref pts (1+ i)))))))
                     (:draw-ellipse
                      (let ((cx (first args)) (cy (second args))
                            (rx (abs (third args))) (ry (abs (fourth args))))
                        (add-pt (- cx rx) (- cy ry))
                        (add-pt (+ cx rx) (+ cy ry))))
                     (:draw-bezier-curve
                      (add-pt (first args) (second args))
                      (add-pt (third args) (fourth args))
                      (add-pt (fifth args) (sixth args))
                      (add-pt (seventh args) (eighth args)))
                     ((:draw-string :draw-string-image)
                      (let ((str (first args)) (x (second args)) (y (third args)))
                        (add-pt x (- y 12))
                        (add-pt (+ x (* (length (if (stringp str) str "")) 8)) (+ y 4))))
                     (:draw-image
                      (let ((img (first args)) (l (second args)) (top (third args)))
                        (when (bg-raster-p img)
                          (add-pt l top)
                          (add-pt (+ l (bg-raster-width img)) (+ top (bg-raster-height img)))))))))))
      (walk forms))
    (if (> min-x max-x)
        (values 0.0d0 0.0d0 0.0d0 0.0d0)
        (values min-x min-y max-x max-y))))

(defun bg-draw-raster (pane raster x y style)
  "Render a 1-bit or 8-bit Symbolics raster bitmap onto PANE using CLIM pattern."
  (let* ((w (bg-raster-width raster))
         (h (bg-raster-height raster))
         (bsize (bg-raster-byte-size raster))
         (bytes (bg-raster-data raster)))
    (when (and (plusp w) (plusp h) (<= w 1600) (<= h 1600))
      (let* ((arr (make-array (list h w) :element-type '(unsigned-byte 8) :initial-element 0))
             (row-bytes (ceiling (* w bsize) 8)))
        (dotimes (row h)
          (let ((row-off (* row row-bytes)))
            (dotimes (col w)
              (cond
                ((= bsize 1)
                 (let ((bidx (+ row-off (ash col -3))))
                   (when (< bidx (length bytes))
                     (setf (aref arr row col)
                           (if (logbitp (logand col 7) (aref bytes bidx)) 1 0)))))
                ((= bsize 8)
                 (let ((bidx (+ row-off col)))
                   (when (< bidx (length bytes))
                     (setf (aref arr row col) (if (plusp (aref bytes bidx)) 1 0)))))))))
        (let ((pat (make-pattern arr (vector (style-ink style :background)
                                             (style-ink style :foreground)))))
          (draw-pattern* pane pat x y))))))

(defun bg-sample-bezier (x0 y0 x1 y1 x2 y2 x3 y3 &optional (steps 16))
  (let ((pts '()))
    (dotimes (i (1+ steps))
      (let* ((u (/ (float i 1.0d0) steps))
             (nu (- 1.0d0 u))
             (b0 (* nu nu nu))
             (b1 (* 3.0d0 nu nu u))
             (b2 (* 3.0d0 nu u u))
             (b3 (* u u u)))
        (push (+ (* b0 x0) (* b1 x1) (* b2 x2) (* b3 x3)) pts)
        (push (+ (* b0 y0) (* b1 y1) (* b2 y2) (* b3 y3)) pts)))
    (nreverse pts)))

(defun render-binary-graphics-picture (pane style octets &key (max-width 680) (indent 14))
  "Decode and render a Symbolics :GRAPHIC-EDITOR binary picture onto PANE.
Returns T if graphics were rendered, NIL if OCTETS was empty or unparseable."
  (when (and octets (plusp (length octets)))
    (handler-case
        (multiple-value-bind (forms subrs) (decode-binary-graphics octets)
          (multiple-value-bind (min-x min-y max-x max-y) (bg-compute-bounds forms subrs)
            (let* ((raw-w (max 1.0d0 (- max-x min-x)))
                   (raw-h (max 1.0d0 (- max-y min-y)))
                   (pad 10.0d0)
                   (scale (min 1.0d0 (/ (float (max 200 (- max-width 28)) 1.0d0) (+ raw-w (* 2 pad)))))
                   (disp-w (+ (* raw-w scale) (* 2 pad)))
                   (disp-h (+ (* raw-h scale) (* 2 pad)))
                   (cur-m #(1.0d0 0.0d0 0.0d0 1.0d0 0.0d0 0.0d0))
                   (cur-x 0.0d0) (cur-y 0.0d0)
                   (path-start-x 0.0d0) (path-start-y 0.0d0))
              (when (and (> raw-w 1.0d0) (> raw-h 1.0d0) (< disp-h 2400.0d0))
                (setf (stream-cursor-position pane)
                      (values indent (nth-value 1 (stream-cursor-position pane))))
                (with-room-for-graphics (pane :first-quadrant nil :height (ceiling disp-h))
                  ;; Subtle frame around diagram
                  (draw-rectangle* pane 0 0 disp-w disp-h
                                   :ink (style-ink style :background) :filled t)
                  (draw-rectangle* pane 0 0 disp-w disp-h
                                   :ink (style-ink style :rule) :filled nil :line-thickness 1)
                  (labels ((pt (x y)
                             (multiple-value-bind (tx ty) (bg-xform-pt cur-m x y)
                               (values (+ pad (* (- tx min-x) scale))
                                       (+ pad (* (- ty min-y) scale)))))
                           (run (flist)
                             (dolist (f flist)
                               (let ((op (first f)) (args (rest f)))
                                 (case op
                                   (:set-transform (setf cur-m (first args)))
                                   (:set-position
                                    (setf cur-x (first args) cur-y (second args)
                                          path-start-x cur-x path-start-y cur-y))
                                   (:group (run args))
                                   (:call-subr
                                    (let ((saved cur-m)
                                          (body (aref subrs (first args))))
                                      (when body (run body))
                                      (setf cur-m saved)))
                                   (:draw-point
                                    (multiple-value-bind (x y) (pt (first args) (second args))
                                      (draw-point* pane x y :ink (bg-resolve-ink (cddr args) style))))
                                   (:draw-line
                                    (let* ((plist (nthcdr 4 args))
                                           (ink (bg-resolve-ink plist style))
                                           (th (max 1 (or (getf plist :thickness) 1))))
                                      (multiple-value-bind (x1 y1) (pt (first args) (second args))
                                        (multiple-value-bind (x2 y2) (pt (third args) (fourth args))
                                          (draw-line* pane x1 y1 x2 y2 :ink ink :line-thickness th)))))
                                   (:draw-line-to
                                    (let* ((plist (cddr args))
                                           (ink (bg-resolve-ink plist style))
                                           (th (max 1 (or (getf plist :thickness) 1))))
                                      (multiple-value-bind (x1 y1) (pt cur-x cur-y)
                                        (setf cur-x (first args) cur-y (second args))
                                        (multiple-value-bind (x2 y2) (pt cur-x cur-y)
                                          (draw-line* pane x1 y1 x2 y2 :ink ink :line-thickness th)))))
                                   (:close-path
                                    (multiple-value-bind (x1 y1) (pt cur-x cur-y)
                                      (multiple-value-bind (x2 y2) (pt path-start-x path-start-y)
                                        (draw-line* pane x1 y1 x2 y2 :ink (style-ink style :foreground)))))
                                   (:draw-rectangle
                                    (let* ((plist (nthcdr 4 args))
                                           (ink (bg-resolve-ink plist style))
                                           (filled (getf plist :filled t))
                                           (th (max 1 (or (getf plist :thickness) 1))))
                                      (multiple-value-bind (x1 y1) (pt (first args) (second args))
                                        (multiple-value-bind (x2 y2) (pt (third args) (fourth args))
                                          (draw-rectangle* pane (min x1 x2) (min y1 y2)
                                                           (max x1 x2) (max y1 y2)
                                                           :ink ink :filled filled :line-thickness th)))))
                                   (:draw-triangle
                                    (let* ((plist (nthcdr 6 args))
                                           (ink (bg-resolve-ink plist style))
                                           (filled (getf plist :filled t)))
                                      (multiple-value-bind (x1 y1) (pt (first args) (second args))
                                        (multiple-value-bind (x2 y2) (pt (third args) (fourth args))
                                          (multiple-value-bind (x3 y3) (pt (fifth args) (sixth args))
                                            (draw-polygon* pane (list x1 y1 x2 y2 x3 y3)
                                                           :ink ink :filled filled :closed t))))))
                                   ((:draw-lines :draw-polygon :draw-cubic-spline)
                                    (let* ((pts (first args))
                                           (plist (rest args))
                                           (ink (bg-resolve-ink plist style))
                                           (th (max 1 (or (getf plist :thickness) 1)))
                                           (closed (or (eq op :draw-polygon) (getf plist :closed nil)))
                                           (filled (and (eq op :draw-polygon) (getf plist :filled t)))
                                           (coords '()))
                                      (when (and (vectorp pts) (>= (length pts) 4))
                                        (loop for i from 0 below (1- (length pts)) by 2
                                              do (multiple-value-bind (x y) (pt (aref pts i) (aref pts (1+ i)))
                                                   (push x coords) (push y coords)))
                                        (setf coords (nreverse coords))
                                        (draw-polygon* pane coords
                                                       :ink ink :filled filled :closed closed
                                                       :line-thickness th))))
                                   (:draw-ellipse
                                    (let* ((plist (nthcdr 4 args))
                                           (ink (bg-resolve-ink plist style))
                                           (filled (getf plist :filled t))
                                           (rx (* (abs (third args)) scale))
                                           (ry (* (abs (fourth args)) scale)))
                                      (multiple-value-bind (cx cy) (pt (first args) (second args))
                                        (when (and (> rx 0.5) (> ry 0.5))
                                          (draw-ellipse* pane cx cy rx 0 0 ry
                                                         :ink ink :filled filled)))))
                                   (:draw-bezier-curve
                                    (let* ((plist (nthcdr 8 args))
                                           (ink (bg-resolve-ink plist style))
                                           (th (max 1 (or (getf plist :thickness) 1))))
                                      (multiple-value-bind (x0 y0) (pt (first args) (second args))
                                        (multiple-value-bind (x3 y3) (pt (third args) (fourth args))
                                          (multiple-value-bind (x1 y1) (pt (fifth args) (sixth args))
                                            (multiple-value-bind (x2 y2) (pt (seventh args) (eighth args))
                                              (draw-polygon* pane (bg-sample-bezier x0 y0 x1 y1 x2 y2 x3 y3)
                                                             :ink ink :filled nil :closed nil
                                                             :line-thickness th)))))))
                                   ((:draw-string :draw-string-image)
                                    (let* ((str (first args))
                                           (plist (nthcdr 3 args))
                                           (ink (bg-resolve-ink plist style))
                                           (ts (bg-parse-char-style (getf plist :character-style)))
                                           (ax (or (getf plist :attachment-x) :left))
                                           (ay (or (getf plist :attachment-y) :baseline)))
                                      (when (and (stringp str) (plusp (length str)))
                                        (multiple-value-bind (x y) (pt (second args) (third args))
                                          (draw-text* pane str x y
                                                      :ink ink :text-style ts
                                                      :align-x (case ax (:center :center) (:right :right) (t :left))
                                                      :align-y (case ay (:top :top) (:bottom :bottom) (:center :center) (t :baseline)))))))
                                   (:draw-image
                                    (let ((img (first args)))
                                      (when (bg-raster-p img)
                                        (multiple-value-bind (x y) (pt (second args) (third args))
                                          (bg-draw-raster pane img x y style))))))))))
                    (run forms)))
                (terpri pane)
                t))))
      (error () nil))))
