;;; -*- Mode: LISP; Syntax: Common-lisp; Package: XL1200-EMU; Base: 10 -*-
;;;
;;; SPDX-License-Identifier: MIT
;;;
;;; Command Processor commands and final load/warm initialization for
;;; XL1200-EMU ("XL1200 Emulator Support").

;;; ============================================================================
;;; Status & Idle Yield Commands (Wave 1B + Waves 2-3)
;;; ============================================================================

(cp:define-command (com-show-emulator-status :name "Show Emulator Status"
                                             :command-table "Session")
    ()
  "Display status of XL1200 emulator paravirtual (IVPV) and VME devices."
  (emulator-status *standard-output*)
  (values))

(cp:define-command (com-set-emulator-idle-yield :name "Set Emulator Idle Yield"
                                                :command-table "Session"
                                                :provide-output-destination-keyword nil)
    ((enabled 'scl:boolean
              :prompt "Yes or No"
              :default (not *ivpv-idle-enabled*)
              :documentation "Whether to enable IVPV paravirtual idle yield.")
     &key
     (microseconds '((scl:null-or-type (integer 1 100000)))
                   :prompt "microseconds"
                   :default nil
                   :when enabled
                   :documentation
                   "Optional idle yield duration hint in microseconds (1..100000)."))
  "Enable or disable XL1200 emulator paravirtual idle yield."
  (if enabled
      (if (enable-idle-yield microseconds)
          (format t "~&IVPV idle yield enabled (~:D us hint).~%"
                  *ivpv-idle-yield-us*)
          (format t "~&IVPV board not detected; idle yield not enabled.~%"))
      (progn
        (disable-idle-yield)
        (format t "~&IVPV idle yield disabled.~%")))
  (values))

;;; ============================================================================
;;; Multi-Head Uncaptured Mouse, Time & Clipboard Commands (Wave 2)
;;; ============================================================================

(cp:define-command (com-set-emulator-mouse-mode :name "Set Emulator Mouse Mode"
                                                :command-table "Session"
                                                :provide-output-destination-keyword nil)
    ((absolute 'scl:boolean
               :prompt "Yes (uncaptured absolute) or No (relative quadrature)"
               :default (not *ivpv-mouse-enabled*)
               :documentation
               "Enable uncaptured multi-head absolute host mouse tracking via IVPV."))
  "Switch between IVPV uncaptured multi-head absolute mouse and legacy relative mouse."
  (if absolute
      (if (enable-absolute-mouse)
          (format t "~&IVPV uncaptured multi-head absolute mouse enabled (active head ~D).~%"
                  *pv-active-screen-id*)
          (format t "~&IVPV board does not support absolute mouse; keeping relative mouse.~%"))
      (progn
        (disable-absolute-mouse)
        (format t "~&IVPV absolute mouse disabled; restored legacy relative quadrature mouse.~%")))
  (values))

(cp:define-command (com-sync-emulator-time :name "Sync Emulator Time"
                                           :command-table "Session"
                                           :provide-output-destination-keyword nil)
    (&key
     (set-timezone 'scl:boolean
                   :default t
                   :documentation "Also update Genera's local timezone from host offset.")
     (set-calendar-clock 'scl:boolean
                         :default nil
                         :documentation "Also write the synced time to the MK48T02 RTC."))
  "Synchronize Genera's wall-clock timebase from the XL1200 host clock via IVPV."
  (let ((univ (sync-host-time :set-timezone set-timezone
                              :set-calendar-clock set-calendar-clock)))
    (if univ
        (format t "~&Genera time synchronized from host: ~A~%"
                (if (fboundp 'time:print-universal-time)
                    (time:print-universal-time univ nil)
                    univ))
        (format t "~&Host wall-clock time is unavailable from IVPV.~%")))
  (values))

(cp:define-command (com-sync-emulator-clipboard :name "Sync Emulator Clipboard"
                                                :command-table "Session"
                                                :provide-output-destination-keyword nil)
    ((direction '((member :from-host :to-host))
                :prompt "direction (:from-host or :to-host)"
                :default :from-host
                :documentation "Pull host clipboard into ZWEI kill ring or push kill ring to host."))
  "Synchronize text between the host desktop clipboard and Genera's ZWEI kill ring."
  (ecase direction
    (:from-host
     (let ((text (sync-clipboard-from-host)))
       (if text
           (format t "~&Pulled ~:D character~:P from host clipboard into ZWEI kill ring.~%"
                   (length text))
           (format t "~&Host clipboard is empty or unavailable.~%"))))
    (:to-host
     (let ((text (sync-clipboard-to-host)))
       (if text
           (format t "~&Pushed ~:D character~:P from ZWEI kill ring to host clipboard.~%"
                   (length text))
           (format t "~&Failed to push kill ring text to host clipboard.~%")))))
  (values))

;;; ============================================================================
;;; Bidirectional RPC & HOST: Filesystem Commands (Wave 3)
;;; ============================================================================

(cp:define-command (com-show-emulator-rpc-status :name "Show Emulator RPC Status"
                                                 :command-table "Session")
    ()
  "Display IVPV bidirectional RPC transport status and query host info if ready."
  (let ((st (when *ivpv-present* (safe-vme-read +ivpv-reg-rpc-status+))))
    (format t "~&IVPV Bidirectional RPC Transport:~%")
    (format t "  Enabled:        ~:[No~;Yes~]~%" *ivpv-rpc-enabled*)
    (format t "  Agent:          ~S~%" (and (boundp '*pv-rpc-agent*) *pv-rpc-agent*))
    (format t "  RPC Status Reg: ~:[n/a~;#x~8,'0X~]~%" (integerp st) st)
    (when (integerp st)
      (format t "  Host Agent:     ~:[Not ready~;Ready~]~%"
              (logtest st +pv-rpc-status-host-ready+))
      (format t "  Channel Valid:  ~:[No~;Yes~]~%"
              (logtest st +pv-rpc-status-chan-valid+))
      (format t "  HOST: FS Ready: ~:[No~;Yes~]~%"
              (logtest st +pv-rpc-status-fs-ready+))
      (format t "  Sidecar Proxy:  ~:[Off~;Ready~]~%"
              (logtest st +pv-rpc-status-sidecar-ready+)))
    (format t "  Wired RX IRQs:  ~:D~%" *pv-wired-rpc-irq-count*)
    (when (and (fboundp 'pv-rpc-ready-p) (pv-rpc-ready-p))
      (scl:condition-case (err)
          (multiple-value-bind (hostname os-name arch pid)
              (pv-rpc-get-host-info)
            (format t "  Host Info RPC:  ~A (~A / ~A, PID ~D)~%"
                    hostname os-name arch pid))
        (error
          (format t "  Host Info RPC:  failed (~A)~%" err)))))
  (values))

(cp:define-command (com-reset-emulator-rpc :name "Reset Emulator RPC"
                                           :command-table "Session"
                                           :provide-output-destination-keyword nil)
    ()
  "Reinitialize the IVPV bidirectional shared-memory RPC channel and dispatch process."
  (if (and (fboundp 'reset-pv-rpc) (reset-pv-rpc))
      (format t "~&IVPV RPC channel reset and active.~%")
      (format t "~&IVPV RPC could not be started (IVPV absent or lacks RPC feature).~%"))
  (values))

(cp:define-command (com-test-emulator-host-filesystem :name "Test Emulator Host Filesystem"
                                                      :command-table "Session")
    (&key
     (directory 'string
                :default ""
                :documentation "Relative directory path under host --pv-host-dir root."))
  "Test the zero-copy HOST: DMA filesystem by listing DIRECTORY on the host."
  (cond
    ((not (and (fboundp 'host-filesystem-ready-p) (host-filesystem-ready-p)))
     (format t "~&HOST: DMA filesystem is not ready (pass --pv-host-dir <dir> to ivory-xl1200).~%"))
    (t
     (scl:condition-case (err)
         (let ((entries (pv-rpc-fs-list-dir directory)))
           (format t "~&HOST:/~A (~D entr~:@P):~%" directory (length entries))
           (dolist (ent entries)
             (destructuring-bind (name kind size mtime) ent
               (declare (ignore mtime))
               (format t "  ~:[   ~;[D]~] ~40A ~:D bytes~%"
                       (eql kind +pv-fs-kind-dir+) name size))))
       (error
         (format t "~&HOST: listing failed: ~A~%" err)))))
  (values))

;;; ============================================================================
;;; Decoupled IVFB Color Framebuffer Commands
;;; ============================================================================

(cp:define-command (com-show-emulator-color-heads :name "Show Emulator Color Heads"
                                                  :command-table "Session")
    ()
  "Probe and display status of optional IVFB linear color framebuffer heads (1..4)."
  (probe-ivfb)
  (ivfb-status *standard-output*)
  (values))

(cp:define-command (com-configure-emulator-color-head :name "Configure Emulator Color Head"
                                                      :command-table "Session"
                                                      :provide-output-destination-keyword nil)
    ((head-id '(integer 1 4)
              :prompt "head ID (1..4)"
              :default 1
              :documentation "1-based IVFB color head ID (screen_id 1..4).")
     &key
     (width '(integer 64 2048)
            :default +ivfb-default-width+
            :documentation "Horizontal resolution in pixels (multiple of 4).")
     (height '(integer 64 2048)
             :default +ivfb-default-height+
             :documentation "Vertical resolution in pixels.")
     (bits-per-pixel '((member 8 32))
                     :default 8
                     :documentation "Color depth: 8 (CLUT pseudocolor) or 32 (truecolor).")
     (hw-cursor 'scl:boolean
                :default t
                :documentation "Enable 32x32 ARGB32 hardware cursor sprite on this head."))
  "Configure an IVFB color head and create its Genera IVFB-COLOR-SCREEN."
  (probe-ivfb)
  (if (not *ivfb-present*)
      (format t "~&IVFB card not detected at VME A32 #x~8,'0X (pass --vme-ivfb to ivory-xl1200).~%"
              +ivfb-ctrl-base+)
      (let ((scr (ivfb-create-screen head-id
                                     :width width
                                     :height height
                                     :bits-per-pixel bits-per-pixel
                                     :hw-cursor hw-cursor)))
        (format t "~&Configured IVFB head ~D: ~A (~Dx~D @ ~D bpp, hw-cursor=~:[no~;yes~]).~%"
                head-id (scl:send scr :name) width height bits-per-pixel hw-cursor)))
  (values))

;;; ============================================================================
;;; Warm-Boot & Load-Time Initialization (Runs Once All Modules Are Loaded)
;;; ============================================================================

;;; Quiesce IVPV, stop background daemons, and unwire DMA/RPC buffers before
;;; SI:DISK-SAVE so GC flips and world saves never block on wired memory.
(si:add-initialization "Shutdown XL1200 Emulator IVPV"
                       '(shutdown-ivpv-before-cold)
                       '(:before-cold))

;;; Register on WARM-INITIALIZATION-LIST and execute immediately (:NOW) so
;;; loading XL1200-EMU activates all available IVPV/IVFB features right away
;;; and warm boots / saved worlds automatically re-probe without user intervention.
(si:add-initialization "Probe XL1200 Emulator IVPV"
                       '(probe-ivpv :auto-enable t)
                       '(:warm :now))
