;;; -*- Mode: LISP; Syntax: Common-lisp; Package: FT; Base: 10 -*-
;;;
;;; SPDX-License-Identifier: MIT
;;;
;;; Progressive 1920x1080p and 1920x1200p Sync Programs for Symbolics
;;; FrameThrower (Photon Rev 2) — Physical-Hardware-Safe Modes Only.
;;;
;;; Every mode in this file stays strictly within documented Photon Rev 2
;;; hardware limits:
;;;   * VCO 90-160 MHz, unfolded pixel data path <= 155 MHz (<= 120 MHz folded)
;;;   * 10-bit ASQ Sync Engine counter (<= 1024 video clocks = 4096 pixels)
;;;   * Horizontal parameters divisible by PIXEL-CLOCK-DIVISOR (4)
;;;   * Horizontal blanking >= 1.50 us (>= 18 ASQ cycles @ 12 MHz) so worst-case
;;;     split VDRAM shift-register loads (~16 cycles = 1.33 us) complete cleanly
;;;     inside blanking without tearing
;;;   * 14-bit FREE-RUN HSYNC divider of 16 MHz VME SYSCLK within <= 0.2% error
;;;   * 4-board 32-bpp (or 1-board 8-bpp unfolded) 4096x2048 VRAM; :1080p50 also
;;;     fits 1-board 32-bpp folded mode (2048x1024, <= 120 MHz).
;;;
;;; Standard CVT 1920x1200p@60Hz (193.62 MHz) exceeds the 160 MHz VCO / 155 MHz
;;; pixel-path ceiling, and CVT-RB 1920x1200p@60Hz (154.13 MHz, 1.038 us H-blank)
;;; is too tight for split VDRAM shift-register loads; both are intentionally
;;; omitted in favor of wide-blanking 55 Hz (:1200p / :1200p55) and 50 Hz
;;; (:1200p50).
;;;
;;; In addition to DEFINE-SYNC-PROGRAM and COLOR:DEF-SYNC-PROGRAM, this file
;;; synthesizes authentic 56-bit ASQ sync microcode entries directly into
;;; FT::*MICROLOAD-CACHE* (for both photon-rev-1 and photon-rev-2) by cloning
;;; the stock 186-word non-interlaced non-serrated template
;;; (1280-By-1024-Sony-Sync) and patching its 35 16-bit timing immediates.
;;;
;;; Usage (after loading FrameThrower and Color):
;;;   (load "SYS:XL1200-EMU;FRAMETHROWER-HD-SYNC.LISP")
;;;   (color:make-color-screen :controller :photon :bits-per-pixel 32
;;;                            :sync-program :1080p :expose-p t)
;;;   (color:make-color-screen :controller :photon :bits-per-pixel 32
;;;                            :sync-program :1200p :expose-p t)

;;; ============================================================================
;;; Runtime ASQ Sync Microcode Synthesizer for FT::*MICROLOAD-CACHE*
;;; ============================================================================

(defun %patch-lo-imm16 (vec idx val)
  "Replace the low 16-bit immediate field of ASQ lo-word at 1-based IDX in VEC."
  (setf (nth idx vec)
        (dpb (logand val #xFFFF) (byte 16 0) (nth idx vec))))

(defun register-progressive-sync-microcode
    (sync-symbol sync-id
     &key horizontal-pixels visible-pixels-per-line
          horizontal-front-porch-pixels horizontal-sync-pixels
          total-lines visible-lines
          vertical-front-porch-lines vertical-sync-lines)
  "Synthesize and register a 186-instruction non-interlaced, non-serrated
Photon ASQ sync microcode record in FT::*MICROLOAD-CACHE* for SYNC-SYMBOL
(both photon-rev-1 and photon-rev-2) using 1280-By-1024-Sony-Sync as template."
  (unless (and (boundp '*microload-cache*) (consp *microload-cache*))
    (error "FT::*MICROLOAD-CACHE* is not initialized; initialize FrameThrower first."))
  (let* ((h-blank (- horizontal-pixels visible-pixels-per-line))
         (h-bp (- h-blank horizontal-front-porch-pixels horizontal-sync-pixels))
         (sync-on (1- (truncate horizontal-pixels 4)))
         (sync-off (1- (truncate horizontal-sync-pixels 4)))
         (serr-sync-off (- sync-on sync-off 1))
         (blank-on (1- (truncate (- horizontal-pixels horizontal-front-porch-pixels) 4)))
         (blank-off (1- (truncate (+ horizontal-sync-pixels h-bp) 4)))
         (intr-on (+ blank-on 2))
         (nonactive-intr-on (+ sync-off 35))
         (vbp1 3)
         (vbp2 (- total-lines visible-lines
                  vertical-front-porch-lines vertical-sync-lines 3 vbp1))
         (cap-name (format nil "PHOTON-SYNC:~A"
                           (string-capitalize (symbol-name sync-symbol))))
         (up-name (string-upcase (symbol-name sync-symbol)))
         (lo-name (string-downcase (symbol-name sync-symbol))))
    (when (<= vbp2 0)
      (error "Insufficient vertical blanking lines for ~S (vbp2=~D)." sync-symbol vbp2))
    ;; Remove any stale entries for idempotent reload
    (setf (cdr *microload-cache*)
          (delete cap-name (cdr *microload-cache*)
                  :key #'second :test #'string-equal))
    ;; Clone and patch both photon-rev-1 and photon-rev-2 templates
    (dolist (rev '("photon-rev-1" "photon-rev-2"))
      (let ((tmpl (find-if (lambda (e)
                             (and (stringp (second e))
                                  (stringp (third e))
                                  (search "1280-By-1024-Sony-Sync" (second e))
                                  (search rev (third e))))
                           (cdr *microload-cache*))))
        (when tmpl
          (let* ((hw-ver (ldb (byte 3 21) (first tmpl)))
                 (flags (dpb sync-id (byte 8 13) (first tmpl)))
                 (doc (format nil "Routine type Photon-Sync-Microcode, version 4; hardware version ~D (~A); sync-program-id ~D (~A)."
                              hw-ver rev sync-id lo-name))
                 (lo-pair (nth 12 tmpl))
                 (hi-pair (nth 13 tmpl))
                 (lo-vec (copy-list (cdr lo-pair)))
                 (hi-vec (copy-list (cdr hi-pair))))
            ;; Patch the 35 timing immediate words (1-based into lo-vec)
            (dolist (i '(9 71 97 106 117 123 132 147 157 164 180))
              (%patch-lo-imm16 lo-vec i sync-on))
            (dolist (i '(10 72 98 118 124 133 148 158 165 181))
              (%patch-lo-imm16 lo-vec i sync-off))
            (dolist (i '(11 174))
              (%patch-lo-imm16 lo-vec i blank-on))
            (%patch-lo-imm16 lo-vec 12 (1- blank-on))
            (dolist (i '(13 73 139 159 166))
              (%patch-lo-imm16 lo-vec i intr-on))
            (%patch-lo-imm16 lo-vec 95 vertical-front-porch-lines)
            (%patch-lo-imm16 lo-vec 107 serr-sync-off)
            (%patch-lo-imm16 lo-vec 115 vertical-sync-lines)
            (%patch-lo-imm16 lo-vec 116 nonactive-intr-on)
            (%patch-lo-imm16 lo-vec 156 vbp1)
            (%patch-lo-imm16 lo-vec 170 vbp2)
            (%patch-lo-imm16 lo-vec 175 blank-off)
            (%patch-lo-imm16 lo-vec 185 visible-lines)
            (let ((entry (list flags
                               cap-name
                               doc
                               (copy-tree (nth 3 tmpl))
                               (list 7 "TOP-LEVEL-ROUTINE" up-name)
                               (copy-tree (nth 5 tmpl))
                               (list 7 up-name (third (nth 6 tmpl)))
                               (copy-tree (nth 7 tmpl))
                               (list 7 up-name (third (nth 8 tmpl)))
                               (copy-tree (nth 9 tmpl))
                               (list 7 up-name (third (nth 10 tmpl)))
                               (copy-tree (nth 11 tmpl))
                               (cons (car lo-pair) lo-vec)
                               (cons (car hi-pair) hi-vec))))
              (setf (cdr *microload-cache*)
                    (nconc (cdr *microload-cache*) (list entry))))))))
    sync-id))

;;; ============================================================================
;;; 1920x1080p @ 60 Hz — CEA-861 / SMPTE 274M (170 MHz Bt461 RAMDAC)
;;;   2200 x 1125, f_px = 148.50 MHz (16 MHz / 237 -> 60.009 Hz, +0.016%)
;;;   f_H = 67.50 kHz, H-blank = 280 px (FP=88, HS=44, BP=148) = 1.886 us
;;; ============================================================================

(define-sync-program 1920-by-1080p-60-sync photon
  :interlaced? nil
  :serrated-vertical? nil
  :pixel-frequency 148.5e6
  :visible-pixels-per-line 1920
  :horizontal-pixels 2200
  :horizontal-front-porch-pixels 88
  :horizontal-sync-pixels 44
  :visible-lines 1080
  :total-lines 1125
  :vertical-front-porch-lines 4
  :vertical-sync-lines 5
  :pixel-clock-divisor 4
  :intr-to-shift-reg-load-time (* 12 80e-9)
  :formats (:1080p :1080p60 :1920-by-1080p :1920-by-1080p-60)
  :type :cadbuffer)

(register-progressive-sync-microcode
  '1920-by-1080p-60-sync 100
  :horizontal-pixels 2200
  :visible-pixels-per-line 1920
  :horizontal-front-porch-pixels 88
  :horizontal-sync-pixels 44
  :total-lines 1125
  :visible-lines 1080
  :vertical-front-porch-lines 4
  :vertical-sync-lines 5)

(color:def-sync-program :photon :1080p
  :short-description "1920x1080p 60Hz"
  :description "1920x1080 progressive 60Hz (CEA-861 / SMPTE 274M, 148.5 MHz)"
  color::name :1080p
  color::number-of-lines 1080.
  color::pixels-per-line 1920.
  color::interlace? nil
  color::pixel-width 0
  color::pixel-aspect-ratio 1.0)

;;; ============================================================================
;;; 1920x1080p @ 50 Hz — Wide-Blanking (135 MHz Bt461 RAMDAC & 1-Board Folded)
;;;   2120 x 1125, f_px = 119.25 MHz (16 MHz / 284 -> 50.078 Hz, +0.156%)
;;;   f_H = 56.25 kHz, H-blank = 200 px (FP=48, HS=44, BP=108) = 1.677 us
;;; ============================================================================

(define-sync-program 1920-by-1080p-50-sync photon
  :interlaced? nil
  :serrated-vertical? nil
  :pixel-frequency 119.25e6
  :visible-pixels-per-line 1920
  :horizontal-pixels 2120
  :horizontal-front-porch-pixels 48
  :horizontal-sync-pixels 44
  :visible-lines 1080
  :total-lines 1125
  :vertical-front-porch-lines 4
  :vertical-sync-lines 5
  :pixel-clock-divisor 4
  :intr-to-shift-reg-load-time (* 12 80e-9)
  :formats (:1080p50 :1920-by-1080p-50)
  :type :cadbuffer)

(register-progressive-sync-microcode
  '1920-by-1080p-50-sync 101
  :horizontal-pixels 2120
  :visible-pixels-per-line 1920
  :horizontal-front-porch-pixels 48
  :horizontal-sync-pixels 44
  :total-lines 1125
  :visible-lines 1080
  :vertical-front-porch-lines 4
  :vertical-sync-lines 5)

(color:def-sync-program :photon :1080p50
  :short-description "1920x1080p 50Hz"
  :description "1920x1080 progressive 50Hz (119.25 MHz, 135 MHz DAC / 1-board folded safe)"
  color::name :1080p50
  color::number-of-lines 1080.
  color::pixels-per-line 1920.
  color::interlace? nil
  color::pixel-width 0
  color::pixel-aspect-ratio 1.0)

;;; ============================================================================
;;; 1920x1200p @ 55 Hz — Wide-Blanking (170 MHz Bt461 RAMDAC)
;;;   2200 x 1235, f_px = 149.435 MHz (16 MHz / 236 -> 54.896 Hz, -0.189%)
;;;   f_H = 67.925 kHz, H-blank = 280 px (FP=48, HS=44, BP=188) = 1.874 us
;;; ============================================================================

(define-sync-program 1920-by-1200p-55-sync photon
  :interlaced? nil
  :serrated-vertical? nil
  :pixel-frequency 149.435e6
  :visible-pixels-per-line 1920
  :horizontal-pixels 2200
  :horizontal-front-porch-pixels 48
  :horizontal-sync-pixels 44
  :visible-lines 1200
  :total-lines 1235
  :vertical-front-porch-lines 3
  :vertical-sync-lines 6
  :pixel-clock-divisor 4
  :intr-to-shift-reg-load-time (* 12 80e-9)
  :formats (:1200p :1200p55 :1920-by-1200p :1920-by-1200p-55)
  :type :cadbuffer)

(register-progressive-sync-microcode
  '1920-by-1200p-55-sync 102
  :horizontal-pixels 2200
  :visible-pixels-per-line 1920
  :horizontal-front-porch-pixels 48
  :horizontal-sync-pixels 44
  :total-lines 1235
  :visible-lines 1200
  :vertical-front-porch-lines 3
  :vertical-sync-lines 6)

(color:def-sync-program :photon :1200p
  :short-description "1920x1200p 55Hz"
  :description "1920x1200 progressive 55Hz (149.4 MHz, wide-blanking for real Photon HW)"
  color::name :1200p
  color::number-of-lines 1200.
  color::pixels-per-line 1920.
  color::interlace? nil
  color::pixel-width 0
  color::pixel-aspect-ratio 1.0)

;;; ============================================================================
;;; 1920x1200p @ 50 Hz — Wide-Blanking (135 MHz Bt461 RAMDAC)
;;;   2120 x 1235, f_px = 130.91 MHz (16 MHz / 259 -> 50.021 Hz, +0.042%)
;;;   f_H = 61.75 kHz, H-blank = 200 px (FP=48, HS=40, BP=112) = 1.528 us
;;; ============================================================================

(define-sync-program 1920-by-1200p-50-sync photon
  :interlaced? nil
  :serrated-vertical? nil
  :pixel-frequency 130.91e6
  :visible-pixels-per-line 1920
  :horizontal-pixels 2120
  :horizontal-front-porch-pixels 48
  :horizontal-sync-pixels 40
  :visible-lines 1200
  :total-lines 1235
  :vertical-front-porch-lines 3
  :vertical-sync-lines 6
  :pixel-clock-divisor 4
  :intr-to-shift-reg-load-time (* 12 80e-9)
  :formats (:1200p50 :1920-by-1200p-50)
  :type :cadbuffer)

(register-progressive-sync-microcode
  '1920-by-1200p-50-sync 103
  :horizontal-pixels 2120
  :visible-pixels-per-line 1920
  :horizontal-front-porch-pixels 48
  :horizontal-sync-pixels 40
  :total-lines 1235
  :visible-lines 1200
  :vertical-front-porch-lines 3
  :vertical-sync-lines 6)

(color:def-sync-program :photon :1200p50
  :short-description "1920x1200p 50Hz"
  :description "1920x1200 progressive 50Hz (130.9 MHz, 135 MHz DAC safe)"
  color::name :1200p50
  color::number-of-lines 1200.
  color::pixels-per-line 1920.
  color::interlace? nil
  color::pixel-width 0
  color::pixel-aspect-ratio 1.0)
