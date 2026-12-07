;;; -*- Mode: LISP; Syntax: Common-lisp; Package: XL1200-EMU; Base: 10 -*-
;;;
;;; SPDX-License-Identifier: MIT
;;;
;;; Decoupled IVFB Linear Color Framebuffer Card Driver for Genera 8.3
;;; (VME A32 #xF8000000 VRAM + #xFA000000 Control MMIO, screen_id = 1..4).
;;;
;;; Supports:
;;;   * 8-bpp pseudocolor (256-entry hardware RGB CLUT, :SHUFFLE :BYTE ART-8B)
;;;   * 32-bpp truecolor (0x00RRGGBB, :SHUFFLE :NONE ART-32B/FIXNUM)
;;;   * 32x32 ARGB32 hardware cursor sprite SRAM (zero-flicker cursor overlay)
;;;   * Genera TV screen integration (IVFB-COLOR-SCREEN subclassing
;;;     TV:COLOR-BITMAP-WITH-COLOR-MAP) registered in TV:ALL-THE-SCREENS and
;;;     *PV-SCREEN-TABLE* for seamless multi-head mouse traversal.

;;; ============================================================================
;;; Runtime State
;;; ============================================================================

(defvar *ivfb-present* nil
  "Non-NIL when a decoupled IVFB VMEbus color card was detected at #xFA000000.")

(defvar *ivfb-version* nil
  "Cached IVFB_REG_VERSION word from the last successful IVFB probe, or NIL.")

(defvar *ivfb-head-count* 0
  "Number of configured IVFB color heads (0..4).")

(defvar *ivfb-screens* (make-array 5 :initial-element nil)
  "Vector mapping 1-based head_id (1..4) to active IVFB-COLOR-SCREEN instances.")

;;; ============================================================================
;;; Per-Head Register Address Helpers
;;; ============================================================================

(defun ivfb-head-reg-addr (head-id reg-off)
  "Return the VME A32 byte address of register REG-OFF for 1-based HEAD-ID (1..4)."
  (+ +ivfb-ctrl-base+
     +ivfb-head-bank-base+
     (* (1- head-id) +ivfb-head-bank-stride+)
     reg-off))

(defun ivfb-head-vram-vme-addr (head-id)
  "Return the VME A32 byte base address of linear VRAM for 1-based HEAD-ID (1..4)."
  (+ +ivfb-vme-base+
     (* (1- head-id) +ivfb-head-vram-size+)))

(defun ivfb-head-cursor-sram-addr (head-id)
  "Return the VME A32 byte base address of 32x32 ARGB32 cursor SRAM for HEAD-ID."
  (+ +ivfb-ctrl-base+
     +ivfb-cursor-ram-base+
     (* (1- head-id) +ivfb-cursor-ram-stride+)))

(defun check-ivfb-head-id (head-id)
  "Validate 1-based IVFB HEAD-ID against *IVFB-HEAD-COUNT*."
  (unless (and *ivfb-present*
               (integerp head-id)
               (>= head-id 1)
               (<= head-id *ivfb-head-count*)
               (<= head-id +ivfb-max-heads+))
    (error "Invalid IVFB head ID ~S (present=~S, head-count=~D)."
           head-id *ivfb-present* *ivfb-head-count*))
  head-id)

;;; ============================================================================
;;; Hardware Probe, Mode Configuration, CLUT & Hardware Cursor
;;; ============================================================================

(defun probe-ivfb ()
  "Safely probe for the optional IVFB linear color card at VME A32 #xFA000000.
Returns the number of configured heads (1..4) if present, or NIL if absent."
  (let ((magic (safe-vme-read +ivfb-reg-magic+)))
    (cond
      ((and (integerp magic) (= magic +ivfb-magic+))
       (let ((ver   (safe-vme-read +ivfb-reg-version+))
             (heads (safe-vme-read +ivfb-reg-head-count+)))
         (setq *ivfb-present* t
               *pv-ivfb-present-wired* t
               *pv-ivfb-ctrl-base-wired* +ivfb-ctrl-base-wired+
               *ivfb-version* (if (integerp ver) ver 0)
               *ivfb-head-count* (if (integerp heads)
                                     (max 0 (min +ivfb-max-heads+ heads))
                                     0))
         *ivfb-head-count*))
      (t
       (setq *ivfb-present* nil
             *pv-ivfb-present-wired* nil
             *pv-ivfb-head-cursor-mask* 0
             *ivfb-version* nil
             *ivfb-head-count* 0)
       nil))))

(defun ivfb-set-clut-entry (head-id index r8 g8 b8)
  "Program a single 8-bpp CLUT palette entry (INDEX 0..255, R8/G8/B8 0..255)."
  (check-ivfb-head-id head-id)
  (let ((rgb (logior (ash (logand r8 #xFF) 16)
                     (ash (logand g8 #xFF) 8)
                     (logand b8 #xFF))))
    (safe-vme-write (ivfb-head-reg-addr head-id +ivfb-hreg-clut-idx+)
                    (logand index #xFF))
    (safe-vme-write (ivfb-head-reg-addr head-id +ivfb-hreg-clut-rgb+) rgb)
    rgb))

(defun ivfb-load-standard-clut (head-id)
  "Load a Genera-friendly 256-entry palette (0=black, 1=white, 6x6x6 RGB cube + gray ramp)."
  (check-ivfb-head-id head-id)
  (safe-vme-write (ivfb-head-reg-addr head-id +ivfb-hreg-clut-idx+) 0)
  (let ((rgb-reg (ivfb-head-reg-addr head-id +ivfb-hreg-clut-rgb+)))
    ;; 0 = black, 1 = white (standard Genera defaults), 2..15 = basic ANSI/Symbolics colors
    (dolist (rgb '(#x000000 #xFFFFFF #xCC0000 #x00AA00
                   #x0000CC #xCCCC00 #xCC00CC #x00CCCC
                   #x808080 #xC0C0C0 #xFF4444 #x44FF44
                   #x4444FF #xFFFF44 #xFF44FF #x44FFFF))
      (safe-vme-write rgb-reg rgb))
    ;; 16..231 = 6x6x6 color cube (216 entries)
    (dotimes (r 6)
      (dotimes (g 6)
        (dotimes (b 6)
          (let ((rv (truncate (* r 255) 5))
                (gv (truncate (* g 255) 5))
                (bv (truncate (* b 255) 5)))
            (safe-vme-write rgb-reg (logior (ash rv 16) (ash gv 8) bv))))))
    ;; 232..255 = 24-step grayscale ramp
    (dotimes (i 24)
      (let ((v (truncate (* (1+ i) 255) 24)))
        (safe-vme-write rgb-reg (logior (ash v 16) (ash v 8) v)))))
  t)

(defun ivfb-load-default-arrow-cursor (head-id)
  "Upload a crisp 16x16 white/black-outlined arrow cursor into HEAD-ID's 32x32 ARGB32 SRAM."
  (check-ivfb-head-id head-id)
  (let ((base (ivfb-head-cursor-sram-addr head-id))
        ;; Simple 12-row north-west arrow bitmap ('#'=black outline, '.'=white fill)
        (rows '("X"
                "XX"
                "X.X"
                "X..X"
                "X...X"
                "X....X"
                "X.....X"
                "X......X"
                "X.......X"
                "X....XXXXX"
                "X..X..X"
                "X.X X..X"
                "XX   X..X"
                "X     XX")))
    ;; Clear full 32x32 sprite to transparent (0x00000000)
    (dotimes (i (* +ivfb-cursor-dim+ +ivfb-cursor-dim+))
      (safe-vme-write (+ base (* i 4)) 0))
    ;; Write arrow pixels
    (loop for row in rows
          for y from 0 do
      (dotimes (x (length row))
        (let* ((ch (char row x))
               (px (cond ((char= ch #\X) #xFF000000)
                         ((char= ch #\.) #xFFFFFFFF)
                         (t 0))))
          (when (/= px 0)
            (safe-vme-write (+ base (* (+ (* y +ivfb-cursor-dim+) x) 4)) px)))))
    ;; Hotspot at (0, 0)
    (safe-vme-write (ivfb-head-reg-addr head-id +ivfb-hreg-cur-hotspot+) 0))
  t)

(defun ivfb-set-cursor-sprite (head-id argb-vector &key (hot-x 0) (hot-y 0))
  "Upload a 1024-word 32x32 ARGB32 sprite vector and hotspot into HEAD-ID."
  (check-ivfb-head-id head-id)
  (let ((base (ivfb-head-cursor-sram-addr head-id))
        (n (min (* +ivfb-cursor-dim+ +ivfb-cursor-dim+) (length argb-vector))))
    (dotimes (i n)
      (safe-vme-write (+ base (* i 4)) (ldb (byte 32 0) (aref argb-vector i))))
    (safe-vme-write (ivfb-head-reg-addr head-id +ivfb-hreg-cur-hotspot+)
                    (logior (logand hot-x #x1F)
                            (ash (logand hot-y #x1F) 8))))
  t)

(defun ivfb-move-cursor (head-id x y &optional (visible t))
  "Update IVFB hardware cursor visibility and position on HEAD-ID (1..4)."
  (check-ivfb-head-id head-id)
  (let ((val (dpb (logand y #xFFF) (byte 12 13)
                  (dpb (logand x #xFFF) (byte 12 1)
                       (if visible +ivfb-cur-visible+ 0)))))
    (safe-vme-write (ivfb-head-reg-addr head-id +ivfb-hreg-cur-ctl+) val))
  t)

(defun ivfb-configure-head (head-id &key (width +ivfb-default-width+)
                                         (height +ivfb-default-height+)
                                         (bits-per-pixel 8)
                                         (load-clut t)
                                         (hw-cursor t))
  "Configure and enable IVFB color head HEAD-ID (1..4).
Returns (VALUES stride-words vram-pma) on success."
  (check-ivfb-head-id head-id)
  (let* ((fmt (ecase bits-per-pixel
                (8  +ivfb-fmt-8bpp+)
                (32 +ivfb-fmt-32bpp+)))
         (w (max 64 (min 2048 (logand (+ width 3) (lognot 3)))))
         (h (max 64 (min 2048 height)))
         (mode (logior +ivfb-mode-enable+
                       (ash fmt 1)
                       (ash w 4)
                       (ash h 16))))
    (safe-vme-write (ivfb-head-reg-addr head-id +ivfb-hreg-mode+) mode)
    (when (and load-clut (= fmt +ivfb-fmt-8bpp+))
      (ivfb-load-standard-clut head-id))
    (if hw-cursor
        (progn
          (ivfb-load-default-arrow-cursor head-id)
          (setq *pv-ivfb-head-cursor-mask*
                (logior *pv-ivfb-head-cursor-mask* (ash 1 (1- head-id)))))
        (progn
          (setq *pv-ivfb-head-cursor-mask*
                (logandc2 *pv-ivfb-head-cursor-mask* (ash 1 (1- head-id))))
          (ivfb-move-cursor head-id 0 0 nil)))
    (values (safe-vme-read (ivfb-head-reg-addr head-id +ivfb-hreg-stride+))
            (safe-vme-read (ivfb-head-reg-addr head-id +ivfb-hreg-vram-pma+)))))

(defun ivfb-disable-head (head-id)
  "Disable IVFB color head HEAD-ID (1..4) and hide its hardware cursor."
  (check-ivfb-head-id head-id)
  (setq *pv-ivfb-head-cursor-mask*
        (logandc2 *pv-ivfb-head-cursor-mask* (ash 1 (1- head-id))))
  (safe-vme-write (ivfb-head-reg-addr head-id +ivfb-hreg-cur-ctl+) 0)
  (safe-vme-write (ivfb-head-reg-addr head-id +ivfb-hreg-mode+) 0)
  t)

;;; ============================================================================
;;; Genera TV Color Screen Flavor (IVFB-COLOR-SCREEN)
;;; ============================================================================

(scl:defflavor ivfb-color-screen
    ((head-id 1)
     (pixel-format +ivfb-fmt-8bpp+)
     (video-on-p t)
     (hw-cursor-p t))
    (tv:color-bitmap-with-color-map)
  (:initable-instance-variables head-id pixel-format video-on-p hw-cursor-p)
  (:gettable-instance-variables head-id pixel-format hw-cursor-p))

(scl:defmethod (:video-on ivfb-color-screen) (&optional ignore)
  (declare (ignore ignore))
  video-on-p)

(scl:defmethod (:set-video-on ivfb-color-screen) (val &optional ignore)
  (declare (ignore ignore))
  (setq video-on-p (not (null val)))
  video-on-p)

(scl:defmethod (:visible-size ivfb-color-screen) (&optional ignore)
  (declare (ignore ignore))
  (values (scl:send scl:self :width)
          (scl:send scl:self :height)))

(scl:defmethod (:mouse ivfb-color-screen) ()
  (and (boundp 'tv:main-mouse) tv:main-mouse))

(scl:defmethod (:console ivfb-color-screen) ()
  (and (boundp 'tv:*main-console*) tv:*main-console*))

(scl:defmethod (:write-color-map-image ivfb-color-screen :after)
    (idx r g b &optional segn map)
  (declare (ignore segn map))
  ;; Genera color-map entries are 10-bit (0..1023); scale down to 8-bit RGB for IVFB CLUT
  (when (and *ivfb-present*
             (= pixel-format +ivfb-fmt-8bpp+)
             (>= head-id 1)
             (<= head-id *ivfb-head-count*))
    (ivfb-set-clut-entry head-id idx
                         (ldb (byte 8 2) r)
                         (ldb (byte 8 2) g)
                         (ldb (byte 8 2) b))))

(scl:compile-flavor-methods ivfb-color-screen)

;;; ============================================================================
;;; High-Level Screen Lifecycle
;;; ============================================================================

(defun ivfb-destroy-screen (head-id)
  "Deexpose and unregister the IVFB-COLOR-SCREEN on HEAD-ID (1..4)."
  (when (and (integerp head-id) (>= head-id 1) (<= head-id +ivfb-max-heads+))
    (let ((scr (aref *ivfb-screens* head-id)))
      (unregister-pv-screen head-id)
      (setf (aref *ivfb-screens* head-id) nil)
      (when scr
        (scl:ignore-errors (scl:send scr :deexpose))
        (when (boundp 'tv:all-the-screens)
          (setq tv:all-the-screens (delete scr tv:all-the-screens))))
      (when (and *ivfb-present* (<= head-id *ivfb-head-count*))
        (ivfb-disable-head head-id))))
  nil)

(defun ivfb-create-screen (head-id &key (width +ivfb-default-width+)
                                        (height +ivfb-default-height+)
                                        (bits-per-pixel 8)
                                        (hw-cursor t))
  "Configure IVFB HEAD-ID (1..4), create a Genera IVFB-COLOR-SCREEN mapped onto
its linear VME A32 VRAM aperture, register it in TV:ALL-THE-SCREENS and
*PV-SCREEN-TABLE*, and return the screen object."
  (unless *ivfb-present*
    (probe-ivfb))
  (check-ivfb-head-id head-id)
  ;; Destroy any existing screen on this head first
  (when (aref *ivfb-screens* head-id)
    (ivfb-destroy-screen head-id))
  (let* ((fmt (ecase bits-per-pixel
                (8  +ivfb-fmt-8bpp+)
                (32 +ivfb-fmt-32bpp+)))
         (shuffle (if (= bits-per-pixel 8) :byte :none))
         (vram-vme (ivfb-head-vram-vme-addr head-id)))
    (ivfb-configure-head head-id
                         :width width
                         :height height
                         :bits-per-pixel bits-per-pixel
                         :load-clut (= bits-per-pixel 8)
                         :hw-cursor hw-cursor)
    (let* ((buf-pma (sys:make-bus-address (pv-u32-to-fixnum vram-vme)
                                          +ivfb-head-vram-size+
                                          :shuffle shuffle))
           (screen (scl:make-instance 'ivfb-color-screen
                                      :name (format nil "IVFB Color Screen ~D" head-id)
                                      :head-id head-id
                                      :pixel-format fmt
                                      :hw-cursor-p hw-cursor
                                      :width width
                                      :height height
                                      :bits-per-pixel bits-per-pixel
                                      :buffer buf-pma
                                      :expose-p t)))
      (setf (aref *ivfb-screens* head-id) screen)
      (when (boundp 'tv:all-the-screens)
        (pushnew screen tv:all-the-screens))
      (register-pv-screen head-id screen)
      screen)))

(defun ivfb-status (&optional (stream *standard-output*))
  "Print status of the decoupled IVFB color card and all heads to STREAM."
  (if (not *ivfb-present*)
      (format stream "~&IVFB Linear Color Card: Not detected at VME A32 #x~8,'0X~%"
              +ivfb-ctrl-base+)
      (let ((major (ldb (byte 16 16) (or *ivfb-version* 0)))
            (minor (ldb (byte 16 0) (or *ivfb-version* 0))))
        (format stream "~&IVFB Linear Color Card: Present at VME A32 #x~8,'0X (v~D.~D, ~D head~:P)~%"
                +ivfb-vme-base+ major minor *ivfb-head-count*)
        (loop for hid from 1 to *ivfb-head-count* do
          (let* ((mode (or (safe-vme-read (ivfb-head-reg-addr hid +ivfb-hreg-mode+)) 0))
                 (en   (logtest mode +ivfb-mode-enable+))
                 (fmt  (ldb (byte 3 1) mode))
                 (w    (ldb (byte 12 4) mode))
                 (h    (ldb (byte 12 16) mode))
                 (scr  (aref *ivfb-screens* hid)))
            (format stream "  Head ~D (screen_id=~D): ~:[Off~;Enabled~] ~A ~Dx~D~@[  [Screen: ~A]~]~%"
                    hid hid en
                    (case fmt
                      (1 "8-bpp CLUT")
                      (2 "32-bpp Truecolor")
                      (otherwise "Off"))
                    w h
                    (when scr (scl:ignore-errors (scl:send scr :name))))))))
  *ivfb-present*)
