;;; genera-autoinstall.scm — Parameterized s7 Scheme Auto-Installer for Genera 8.3
;;; SPDX-License-Identifier: MIT
;;;
;;; Drives unmodified Symbolics IFEP Boot PROM (rom.dump / 115988+115989),
;;; Genera 8.3 distribution CD-ROM (macivory_cdrom.iso), our 4-system patch
;;; FEP disk (XL1200-EMU + XL1200-PATCHES), and optional DECnet (DNA) layered
;;; product CD-ROM exclusively via authentic hardware keyboard, SCSI, DUSCC
;;; serial, and reset interfaces (zero synthetic guest code).
;;;
;;; Environment Variables:
;;;   XL_PHASE             all | restore | lmfs-patches | base | personalize | verify
;;;                        (default: all)
;;;   XL_DISK              Target FEPFS SCSI disk path
;;;                        (default: /tmp/xl1200-netlab/genera83.raw)
;;;   XL_DISK_SIZE_MB      Size in MiB when creating blank FEPFS disk (default: 512)
;;;   XL_LMFS_BLOCKS       Local LMFS size in FEP blocks (default: 64000)
;;;   XL_CDROM             Genera 8.3 CD-ROM ISO path (default: macivory/macivory_cdrom.iso)
;;;   XL_PATCHES_DISK      Sidecar FEPFS disk with PATCHES.TAPE + INSTPTCH.LISP
;;;                        (SCSI ID 1 -> FEP8:; default: /tmp/xl1200-netlab/patches-fep.raw)
;;;   XL_OUT_DIR           Directory for panel PPM checkpoints & logs
;;;                        (default: /tmp/xl1200-netlab/out)
;;;   XL_HOST_NAME         Local Genera hostname (default: XL-A)
;;;   XL_SITE_NAME         Standalone site pretty name (default: XL-LAB)
;;;   XL_IP_ADDR           Local IPv4 address (default: 10.12.0.10)
;;;   XL_SUBNET_MASK       IPv4 subnet mask (default: 255.255.255.0)
;;;   XL_GATEWAY_IP        IPv4 default gateway (default: 10.12.0.1)
;;;   XL_CHAOS_ADDR        Local Chaosnet octal address (default: 0401)
;;;   XL_MAC_ADDR          Local Ethernet MAC (default: 08:00:05:00:00:10)
;;;   XL_PEER_NAME         Optional peer Genera hostname (e.g. XL-B)
;;;   XL_PEER_IP           Optional peer IPv4 address (e.g. 10.12.0.11)
;;;   XL_PEER_CHAOS        Optional peer Chaosnet octal address (e.g. 0402)
;;;   XL_PEER_MAC          Optional peer Ethernet MAC (e.g. 08:00:05:00:00:11)
;;;   XL_DECNET_ISO        Optional DECnet (DNA) distribution ISO (SCSI ID 5 -> CDROM5:)
;;;   XL_DNA_ADDR          Optional local DECnet Phase IV address (e.g. 1.10)
;;;   XL_PEER_DNA_ADDR     Optional peer DECnet Phase IV address (e.g. 1.11)
;;;   XL_TIMEZONE          Local timezone name (default: UTC)
;;;   XL_WORLD_NAME        Saved incremental world filename on FEP7: (default: auto)
;;;   XL_FORCE_CREATE      "1" to recreate XL_DISK even if it already exists (default: 0)
;;;   XL_EXPECT_Y2K_PROMPT "1" if unpatched boot will prompt for date/time (default: 0)
;;;   XL_USE_SERIAL        "1" to enable DUSCC Ch.B serial telemetry when supported (default: 1)

;;; ============================================================================
;;; Configuration & String Utilities
;;; ============================================================================

(define (auto/env name default)
  (let ((v (getenv name)))
    (if (and v (string? v) (> (string-length v) 0))
        v
        default)))

(define (auto/env-int name default)
  (let ((v (getenv name)))
    (if (and v (string? v) (> (string-length v) 0))
        (let ((n (string->number v)))
          (if (and n (integer? n)) n default))
        default)))

(define (auto/env-bool name default)
  (let ((v (getenv name)))
    (if (and v (string? v) (> (string-length v) 0))
        (or (string=? v "1") (string-ci=? v "true") (string-ci=? v "yes"))
        default)))

(define (auto/plist-get plist key default)
  (let ((hit (memq key plist)))
    (if (and hit (pair? (cdr hit)))
        (cadr hit)
        default)))

(define (auto/string-contains? haystack needle)
  (let ((hlen (string-length haystack))
        (nlen (string-length needle)))
    (cond ((= nlen 0) #t)
          ((> nlen hlen) #f)
          (else
           (let loop ((i 0))
             (cond ((> (+ i nlen) hlen) #f)
                   ((string-ci=? (substring haystack i (+ i nlen)) needle) #t)
                   (else (loop (+ i 1)))))))))

(define (auto/strip-leading-zeros s)
  (let ((n (string-length s)))
    (let loop ((i 0))
      (cond ((>= i (- n 1)) (substring s i n))
            ((char=? (string-ref s i) #\0) (loop (+ i 1)))
            (else (substring s i n))))))

(define (auto/hex2 byte)
  (let* ((digits "0123456789ABCDEF")
         (b (logand byte #xFF))
         (hi (ash b -4))
         (lo (logand b #x0F)))
    (string (string-ref digits hi) (string-ref digits lo))))

(define (auto/dna-mac-from-addr dna-str)
  ;; Convert DECnet Phase IV "area.node" (e.g. "1.10") -> "AA-00-04-00-0A-04"
  ;; Formula: addr16 = (area << 10) | node; Ethernet wire order is AA-00-04-00-LO-HI.
  (let ((n (string-length dna-str)))
    (let loop ((i 0))
      (cond ((>= i n)
             (error 'autoinstall-config
                    (format #f "invalid XL_DNA_ADDR '~A' (expected area.node, e.g. 1.10)" dna-str)))
            ((char=? (string-ref dna-str i) #\.)
             (let ((area (string->number (substring dna-str 0 i)))
                   (node (string->number (substring dna-str (+ i 1) n))))
               (if (or (not (integer? area)) (not (integer? node))
                       (< area 1) (> area 63) (< node 1) (> node 1023))
                   (error 'autoinstall-config
                          (format #f "out-of-range XL_DNA_ADDR '~A'" dna-str)))
               (let* ((addr16 (logior (ash area 10) node))
                      (lo (logand addr16 #xFF))
                      (hi (logand (ash addr16 -8) #xFF)))
                 (string-append "AA-00-04-00-" (auto/hex2 lo) "-" (auto/hex2 hi)))))
            (else (loop (+ i 1)))))))

(define (auto/lisp-escape str)
  (let ((out (open-output-string))
        (n (string-length str)))
    (let loop ((i 0))
      (if (< i n)
          (let ((c (string-ref str i)))
            (if (or (char=? c #\") (char=? c #\\))
                (write-char #\\ out))
            (write-char c out)
            (loop (+ i 1)))))
    (let ((res (get-output-string out)))
      (close-output-port out)
      res)))

(define (auto/cfg)
  (let* ((phase      (auto/env "XL_PHASE" "all"))
         (disk       (auto/env "XL_DISK" "/tmp/xl1200-netlab/genera83.raw"))
         (size-mb    (auto/env-int "XL_DISK_SIZE_MB" 512))
         (lmfs-blks  (auto/env-int "XL_LMFS_BLOCKS" 64000))
         (cdrom      (auto/env "XL_CDROM" "macivory/macivory_cdrom.iso"))
         (patches    (auto/env "XL_PATCHES_DISK" "/tmp/xl1200-netlab/patches-fep.raw"))
         (out-dir    (auto/env "XL_OUT_DIR" "/tmp/xl1200-netlab/out"))
         (host       (auto/env "XL_HOST_NAME" "XL-A"))
         (site       (auto/env "XL_SITE_NAME" "XL-LAB"))
         (ip         (auto/env "XL_IP_ADDR" "10.12.0.10"))
         (mask       (auto/env "XL_SUBNET_MASK" "255.255.255.0"))
         (gw         (auto/env "XL_GATEWAY_IP" "10.12.0.1"))
         (chaos      (auto/env "XL_CHAOS_ADDR" "0401"))
         (mac        (auto/env "XL_MAC_ADDR" "08:00:05:00:00:10"))
         (peer-name  (auto/env "XL_PEER_NAME" #f))
         (peer-ip    (auto/env "XL_PEER_IP" #f))
         (peer-chaos (auto/env "XL_PEER_CHAOS" #f))
         (peer-mac   (auto/env "XL_PEER_MAC" #f))
         (decnet-iso (auto/env "XL_DECNET_ISO" #f))
         (dna-addr   (auto/env "XL_DNA_ADDR" #f))
         (peer-dna   (auto/env "XL_PEER_DNA_ADDR" #f))
         (tz         (auto/env "XL_TIMEZONE" "UTC"))
         (world-name (auto/env "XL_WORLD_NAME" #f))
         (force-new  (auto/env-bool "XL_FORCE_CREATE" #f))
         (y2k-prompt (auto/env-bool "XL_EXPECT_Y2K_PROMPT" #f))
         (use-serial (auto/env-bool "XL_USE_SERIAL" #t)))
    (list :phase phase
          :disk disk
          :size-mb size-mb
          :lmfs-blocks lmfs-blks
          :cdrom cdrom
          :patches-disk patches
          :out-dir out-dir
          :host host
          :site site
          :ip ip
          :mask mask
          :gw gw
          :chaos chaos
          :mac mac
          :peer-name peer-name
          :peer-ip peer-ip
          :peer-chaos peer-chaos
          :peer-mac peer-mac
          :decnet-iso decnet-iso
          :dna-addr dna-addr
          :peer-dna peer-dna
          :tz tz
          :world-name world-name
          :force-create force-new
          :y2k-prompt y2k-prompt
          :use-serial use-serial)))

(define *cfg* (auto/cfg))

;;; ============================================================================
;;; Logging, Diagnostics, Serial Telemetry & Safety Assertions
;;; ============================================================================

(define (auto/has-serial-script-api?)
  (and (auto/plist-get *cfg* :use-serial #t)
       (defined? 'emu/wait-serial-text)
       (defined? 'emu/serial-read)))

(define *xl-serial-ready* #f)

(define (auto/setup-serial-backend stage)
  (if (auto/has-serial-script-api?)
      (begin
        (emu/serial-set :b "script")
        (emu/serial-clear! :b)
        (auto/log stage "DUSCC Ch.B script serial backend enabled"))))

(define (auto/init-genera-serial stage)
  (set! *xl-serial-ready* #f)
  (if (auto/has-serial-script-api?)
      (begin
        (emu/serial-clear! :b)
        (auto/send-line stage
                        "(progn (setq tv:more-processing-global-enable nil tv:more-processing-truly-global-enable nil) (defvar *xl-ser* nil) (when *xl-ser* (ignore-errors (close *xl-ser*))) (setq *xl-ser* (serial:make-serial-stream :unit 1 :ascii-characters t :force-output t)) (defun xl-mark (tag status &optional (msg \"\")) (when *xl-ser* (format *xl-ser* \"~%XL_BEGIN:~A:~A:~A:XL_END:~A~%\" tag status msg tag) (force-output *xl-ser*))) (xl-mark \"INIT\" \"OK\" \"READY\"))")
        (let ((hit (emu/wait-serial-text :b "XL_END:INIT"
                                         :max-steps 800000000 :slice 2000000)))
          (auto/check-alive stage)
          (if hit
              (begin
                (set! *xl-serial-ready* #t)
                (auto/log stage "Genera Ch.B serial telemetry ONLINE (~A)" hit))
              (begin
                (auto/log stage "warning: Ch.B serial marker not received; falling back to run-light idle detection")
                (auto/wait-genera-cmd stage (emu/reg 'scsi-act) 0 10000000 500000000 2000000 #t)))))
      (begin
        (auto/send-line stage "(setq tv:more-processing-global-enable nil tv:more-processing-truly-global-enable nil)")
        (auto/wait-genera-cmd stage (emu/reg 'scsi-act) 0 8000000 300000000 2000000 #t))))

(define (auto/close-genera-serial stage)
  (if *xl-serial-ready*
      (begin
        (emu/serial-clear! :b)
        (auto/send-line stage
                        "(progn (setq tv:more-processing-global-enable t tv:more-processing-truly-global-enable t) (xl-mark \"CLOSING\" \"OK\" \"BYE\") (when (and (boundp '*xl-ser*) *xl-ser*) (ignore-errors (close *xl-ser*)) (setq *xl-ser* nil)))")
        (emu/wait-serial-text :b "XL_END:CLOSING" :max-steps 400000000 :slice 2000000)
        (emu/wait-steps 5000000)
        (set! *xl-serial-ready* #f))
      (begin
        (auto/send-line stage "(setq tv:more-processing-global-enable t tv:more-processing-truly-global-enable t)")
        (auto/wait-genera-cmd stage (emu/reg 'scsi-act) 0 8000000 300000000 2000000 #t))))

(define* (auto/eval-genera-lisp stage tag lisp-body (max-steps 2000000000) (min-scsi-delta 0))
  (let ((pre (emu/reg 'scsi-act)))
    (if *xl-serial-ready*
        (let ((wrapped (format #f "(scl:condition-case (e) (progn ~A (xl-mark \"~A\" \"OK\" \"\")) (error (xl-mark \"~A\" \"ERR\" (format nil \"~~A\" e))))"
                               lisp-body tag tag))
              (end-marker (string-append "XL_END:" tag))
              (err-marker (string-append "XL_BEGIN:" tag ":ERR:"))
              (chunk 100000000)
              (start-instr (emu/instr-count)))
          (emu/serial-clear! :b)
          (auto/send-line stage wrapped)
          (let loop ((elapsed 0))
            (let ((hit (emu/wait-serial-text :b end-marker :max-steps chunk :slice 2000000)))
              (auto/check-alive stage)
              (cond
                (hit
                 (auto/log stage "serial-b: ~A" hit)
                 (if (auto/string-contains? hit err-marker)
                     (auto/fail stage (format #f "Genera Lisp error in ~A: ~A" tag hit)))
                 hit)
                (else
                 (let ((d (auto/genera-in-debugger?))
                       (now-elapsed (- (emu/instr-count) start-instr)))
                   (auto/log stage "waiting ~A: elapsed=~DM scsi=~D (+~D) leds=#x~X pc=#x~X"
                             tag (quotient now-elapsed 1000000)
                             (emu/reg 'scsi-act) (- (emu/reg 'scsi-act) pre)
                             (emu/reg 'leds) (emu/pc))
                   (if d
                       (auto/fail stage (format #f "Genera entered Debugger (~A) during ~A" d tag)))
                   (if (>= now-elapsed max-steps)
                       (auto/fail stage (format #f "timed out after ~DM steps waiting for ~A"
                                                (quotient now-elapsed 1000000) end-marker)))
                   (loop now-elapsed)))))))
        (begin
          (auto/send-line stage lisp-body)
          (auto/wait-genera-cmd stage pre min-scsi-delta 15000000 max-steps 2000000 #t)
          ""))))

(define (auto/log stage fmt . args)
  (let ((msg (if (null? args) fmt (apply format #f fmt args))))
    (display (format #f "[autoinstall][~A][instr=~D] ~A\n"
                     stage (emu/instr-count) msg))
    (flush-output-port (current-output-port))))

(define (auto/dump-panel stage stem)
  (let* ((dir (auto/plist-get *cfg* :out-dir "/tmp/xl1200-netlab/out"))
         (path (string-append dir "/" stem ".ppm")))
    (catch #t
      (lambda ()
        (emu/cmd (string-append "dump-panel " path))
        (auto/log stage "saved panel screenshot -> ~A" path))
      (lambda args
        (auto/log stage "warning: dump-panel failed (~S)" args)))))

(define (auto/print-diagnostics stage)
  (let ((st (emu/state))
        (ti (catch #t (lambda () (emu/trap-info)) (lambda _ #f)))
        (bt (catch #t (lambda () (emu/bt-sym 20)) (lambda _ '()))))
    (auto/log stage "STATE: ~S" st)
    (if ti (auto/log stage "TRAP:  ~S" ti))
    (if (and (auto/has-serial-script-api?) (defined? 'emu/serial-buffer))
        (let ((sb (catch #t (lambda () (emu/serial-buffer :b)) (lambda _ ""))))
          (if (and (string? sb) (> (string-length sb) 0))
              (auto/log stage "SERIAL-B TAIL: ~S"
                        (if (> (string-length sb) 512)
                            (substring sb (- (string-length sb) 512) (string-length sb))
                            sb)))))
    (if (pair? bt)
        (begin
          (auto/log stage "BACKTRACE (~D frames):" (length bt))
          (for-each
            (lambda (fr)
              (auto/log stage "  #~D pc=#x~X fp=#x~X fn=~S +~D"
                        (auto/plist-get fr :index 0)
                        (auto/plist-get fr :pc 0)
                        (auto/plist-get fr :fp 0)
                        (auto/plist-get fr :fn "")
                        (auto/plist-get fr :offset 0)))
            bt)))
    (auto/dump-panel stage (string-append "fail_" stage))))

(define (auto/fail stage msg)
  (auto/log stage "FAIL: ~A" msg)
  (auto/print-diagnostics stage)
  (error 'autoinstall-fail (format #f "FAIL [~A]: ~A" stage msg)))

(define (auto/check-alive stage)
  (if (emu/halted?)
      (auto/fail stage "guest CPU halted unexpectedly")))

(define (auto/genera-in-debugger?)
  (let ((bt (catch #t (lambda () (emu/bt-sym 14)) (lambda _ '()))))
    (let loop ((frames bt))
      (if (null? frames)
          #f
          (let ((fn (auto/plist-get (car frames) :fn "")))
            (if (and (string? fn)
                     (or (auto/string-contains? fn "DBG:")
                         (auto/string-contains? fn "ENTER-DEBUGGER")
                         (auto/string-contains? fn "INVOKE-DEBUGGER")))
                fn
                (loop (cdr frames))))))))

;;; ============================================================================
;;; Keyboard Input & Deterministic Wait Primitives
;;; ============================================================================

(define* (auto/send-line stage str (gap 60000))
  (auto/check-alive stage)
  (auto/log stage "typing (~D chars): ~A"
            (string-length str)
            (if (> (string-length str) 120)
                (string-append (substring str 0 117) "...")
                str))
  (emu/type-line str :gap gap)
  (emu/key 'Return :gap gap)
  (auto/check-alive stage))

(define (auto/fep-pc? pc)
  ;; Device PROM occupies 0xF8001000..0xF8007FFF; I325/I328 IFEP kernels run in 0xF8008000..0xF802FFFF.
  (and (>= pc #xF8008000) (<= pc #xF802FFFF)))

(define* (auto/wait-fep-prompt stage (min-scsi 20) (quiet-steps 10000000)
                               (max-steps 800000000) (slice 500000)
                               (require-vram-change #f))
  (auto/log stage "waiting for FEP Command: prompt (min_scsi=~D)..." min-scsi)
  (let ((init-hash (emu/reg 'vram-hash))
        (saw-change (not require-vram-change))
        (last-scsi (emu/reg 'scsi-act))
        (last-nonbg (emu/reg 'vram-nonbg))
        (stable-since (emu/instr-count))
        (next-log (+ (emu/instr-count) 50000000)))
    (let ((ok (emu/wait-until
                (lambda ()
                  (let ((pc   (emu/pc))
                        (sa   (emu/reg 'scsi-act))
                        (vh   (emu/reg 'vram-hash))
                        (nb   (emu/reg 'vram-nonbg))
                        (now  (emu/instr-count)))
                    (if (not (= vh init-hash))
                        (set! saw-change #t))
                    (if (>= now next-log)
                        (begin
                          (set! next-log (+ now 50000000))
                          (auto/log stage "waiting FEP: pc=#x~X scsi=~D nonbg=~D leds=#x~X"
                                    pc sa nb (emu/reg 'leds))))
                    (if (and saw-change (auto/fep-pc? pc) (>= sa min-scsi))
                        (if (and (= sa last-scsi) (<= (abs (- nb last-nonbg)) 128))
                            (>= (- now stable-since) quiet-steps)
                            (begin
                              (set! last-scsi sa)
                              (set! last-nonbg nb)
                              (set! stable-since now)
                              #f))
                        (begin
                          (set! last-scsi sa)
                          (set! last-nonbg nb)
                          (set! stable-since now)
                          #f))))
                :max-steps max-steps
                :slice slice)))
      (auto/check-alive stage)
      (if (not ok)
          (auto/fail stage "timed out waiting for FEP Command: prompt"))
      (auto/log stage "FEP Command: prompt ready (pc=#x~X scsi=~D nonbg=~D)"
                (emu/pc) (emu/reg 'scsi-act) (emu/reg 'vram-nonbg)))))

(define* (auto/wait-scsi-vram-settle stage base-scsi min-delta
                                     (quiet-steps 15000000)
                                     (max-steps 20000000000)
                                     (slice 2000000))
  (auto/log stage "waiting for SCSI+VRAM settle (base=~D, min_delta=~D)..."
            base-scsi min-delta)
  (let ((last-scsi (emu/reg 'scsi-act))
        (last-nonbg (emu/reg 'vram-nonbg))
        (stable-since (emu/instr-count))
        (next-log (+ (emu/instr-count) 100000000)))
    (let ((ok (emu/wait-until
                (lambda ()
                  (let ((sa  (emu/reg 'scsi-act))
                        (nb  (emu/reg 'vram-nonbg))
                        (now (emu/instr-count)))
                    (if (>= now next-log)
                        (begin
                          (set! next-log (+ now 100000000))
                          (auto/log stage "progress: scsi=~D (+~D) nonbg=~D pc=#x~X leds=#x~X"
                                    sa (- sa base-scsi) nb (emu/pc) (emu/reg 'leds))))
                    (if (>= sa (+ base-scsi min-delta))
                        (if (and (= sa last-scsi) (<= (abs (- nb last-nonbg)) 128))
                            (>= (- now stable-since) quiet-steps)
                            (begin
                              (set! last-scsi sa)
                              (set! last-nonbg nb)
                              (set! stable-since now)
                              #f))
                        (begin
                          (set! last-scsi sa)
                          (set! last-nonbg nb)
                          (set! stable-since now)
                          #f))))
                :max-steps max-steps
                :slice slice)))
      (auto/check-alive stage)
      (if (not ok)
          (auto/fail stage "timed out waiting for SCSI+VRAM settle"))
      (auto/log stage "settled at scsi=~D (+~D)"
                (emu/reg 'scsi-act) (- (emu/reg 'scsi-act) base-scsi)))))

(define* (auto/wait-genera-boot stage (max-steps 6000000000) (slice 2000000))
  (auto/log stage "waiting for Genera 8.3 cold boot...")
  (let ((saw-run #f)
        (last-scsi (emu/reg 'scsi-act))
        (stable-since (emu/instr-count))
        (next-log (+ (emu/instr-count) 100000000))
        (quiet-steps 20000000))
    (let ((ok (emu/wait-until
                (lambda ()
                  (let* ((leds (emu/reg 'leds))
                         (run-bit (logand leds #x02))
                         (sa   (emu/reg 'scsi-act))
                         (now  (emu/instr-count)))
                    (if (not (zero? run-bit))
                        (set! saw-run #t))
                    (if (>= now next-log)
                        (begin
                          (set! next-log (+ now 100000000))
                          (auto/log stage "booting: scsi=~D leds=#x~X saw_run=~A pc=#x~X"
                                    sa leds saw-run (emu/pc))))
                    (if (and saw-run (> sa 100))
                        (if (and (= sa last-scsi) (zero? run-bit))
                            (>= (- now stable-since) quiet-steps)
                            (begin
                              (set! last-scsi sa)
                              (set! stable-since now)
                              #f))
                        (begin
                          (set! last-scsi sa)
                          (set! stable-since now)
                          #f))))
                :max-steps max-steps
                :slice slice)))
      (auto/check-alive stage)
      (if (not ok)
          (auto/fail stage "timed out waiting for Genera 8.3 cold boot"))
      (emu/wait-steps 10000000)
      (auto/log stage "Genera 8.3 cold boot reached idle (scsi=~D leds=#x~X)"
                (emu/reg 'scsi-act) (emu/reg 'leds)))))

(define* (auto/wait-genera-cmd stage base-scsi (min-delta 0)
                               (quiet-steps 15000000)
                               (max-steps 8000000000)
                               (slice 2000000)
                               (check-dbg #t))
  (auto/log stage "waiting for Genera command idle (base_scsi=~D, min_delta=~D)..."
            base-scsi min-delta)
  (let ((last-scsi (emu/reg 'scsi-act))
        (stable-since (emu/instr-count))
        (next-log (+ (emu/instr-count) 100000000))
        (saw-activity (= min-delta 0))
        (dbg-fn #f))
    (let ((ok (emu/wait-until
                (lambda ()
                  (let* ((leds (emu/reg 'leds))
                         (run-bit (logand leds #x02))
                         (sa (emu/reg 'scsi-act))
                         (now (emu/instr-count)))
                    (if (not (zero? run-bit))
                        (set! saw-activity #t))
                    (if (>= now next-log)
                        (begin
                          (set! next-log (+ now 100000000))
                          (auto/log stage "running: scsi=~D (+~D) run=~D pc=#x~X"
                                    sa (- sa base-scsi) run-bit (emu/pc))
                          (if check-dbg
                              (let ((d (auto/genera-in-debugger?)))
                                (if d (set! dbg-fn d))))))
                    (cond
                      (dbg-fn #t)
                      ((and (>= sa (+ base-scsi min-delta))
                            (or saw-activity (> sa base-scsi)))
                       (if (and (= sa last-scsi) (zero? run-bit))
                           (>= (- now stable-since) quiet-steps)
                           (begin
                             (set! last-scsi sa)
                             (set! stable-since now)
                             #f)))
                      (else
                       (set! last-scsi sa)
                       (set! stable-since now)
                       #f))))
                :max-steps max-steps
                :slice slice)))
      (auto/check-alive stage)
      (if dbg-fn
          (auto/fail stage (format #f "Genera entered Debugger (~A)!" dbg-fn)))
      (if check-dbg
          (let ((d (auto/genera-in-debugger?)))
            (if d (auto/fail stage (format #f "Genera entered Debugger (~A)!" d)))))
      (if (not ok)
          (auto/fail stage "timed out waiting for Genera command idle"))
      (auto/log stage "Genera command idle (scsi=~D, +~D)"
                (emu/reg 'scsi-act) (- (emu/reg 'scsi-act) base-scsi)))))

(define* (auto/boot-fep-into-genera stage (world-arg #f))
  ;; On cold boot of FEP7:, Device PROM counts down (~45M steps), loads I328-KERNEL.FEP,
  ;; then I328-KERNEL clears VRAM (~nonbg drops from ~3000 to ~1800) and displays FEP Command:.
  (emu/wait-steps 75000000)
  (auto/wait-fep-prompt (string-append stage "-fep") 150 15000000 400000000)
  (let ((pre-hello (emu/reg 'scsi-act)))
    (auto/send-line (string-append stage "-hello") "Hello")
    (auto/wait-fep-prompt (string-append stage "-post-hello") (+ pre-hello 10) 15000000 400000000))
  (let ((pre-load (emu/reg 'scsi-act)))
    (if world-arg
        (auto/send-line (string-append stage "-load")
                        (string-append "Load World " world-arg))
        (auto/send-line (string-append stage "-load") "Load World"))
    (auto/wait-fep-prompt (string-append stage "-post-load") (+ pre-load 20) 15000000 800000000)
    (auto/dump-panel stage (string-append stage "_post_load")))
  (auto/send-line (string-append stage "-start") "Start")
  (auto/wait-genera-boot (string-append stage "-boot") 6000000000 2000000))

(define (auto/clean-shutdown-genera stage)
  (auto/send-line (string-append stage "-shutwarm") "(lmfs:shutwarm)")
  (auto/wait-genera-cmd (string-append stage "-shutwarm") (emu/reg 'scsi-act) 0 10000000 500000000 2000000 #t)
  (auto/send-line (string-append stage "-logout") "Logout")
  (auto/wait-genera-cmd (string-append stage "-logout") (emu/reg 'scsi-act) 0 10000000 500000000 2000000 #t)
  (auto/send-line (string-append stage "-halt") "Halt Machine :Query No")
  (emu/wait-steps 15000000))

;;; ============================================================================
;;; FEPFS Verification via Native emu/fep-info
;;; ============================================================================

(define (auto/verify-fepfs stage disk-path require-lmfs? . extra-required)
  (let* ((info (emu/fep-info disk-path))
         (fep-dpn (auto/plist-get info :fep-dpn 0))
         (entries (auto/plist-get info :entries '()))
         (names (map (lambda (e)
                       (string-append (auto/plist-get e :name "")
                                      "."
                                      (auto/plist-get e :type "")))
                     entries))
         (has? (lambda (target)
                 (let loop ((xs names))
                   (cond ((null? xs) #f)
                         ((string-ci=? (car xs) target) #t)
                         (else (loop (cdr xs)))))))
         (required (append '("I328-KERNEL.FEP"
                             "I328-LISP.FLOD"
                             "I328-LOADERS.FLOD"
                             "GENERA-8-3.ILOD"
                             "PAGING-1.PAGE"
                             "HELLO.BOOT"
                             "LOCAL.BOOT"
                             "BOOT.BOOT")
                           (if require-lmfs? '("LMFS.FILE" "FSPT.FSPT") '())
                           extra-required)))
    (if (<= fep-dpn 0)
        (auto/fail stage (format #f "FEPFS fep-dpn is 0 on ~A" disk-path)))
    (for-each
      (lambda (req)
        (if (not (has? req))
            (auto/fail stage (format #f "missing required FEPFS entry ~A on ~A (found: ~S)"
                                     req disk-path names))))
      required)
    ;; For any extra required .ilod world, verify non-zero finalized byte-length!
    (for-each
      (lambda (req)
        (if (auto/string-contains? req ".ILOD")
            (let loop ((es entries))
              (if (pair? es)
                  (let* ((e (car es))
                         (full (string-append (auto/plist-get e :name "") "." (auto/plist-get e :type "")))
                         (blen (auto/plist-get e :byte-length 0)))
                    (if (string-ci=? full req)
                        (if (<= blen 100000)
                            (auto/fail stage (format #f "saved world ~A has incomplete byte-length ~D (disk-save did not finish!)"
                                                     req blen))
                            (auto/log stage "verified saved world ~A (~D bytes, ~D pages)"
                                      req blen (auto/plist-get e :page-count 0)))
                        (loop (cdr es))))))))
      extra-required)
    (auto/log stage "FEPFS verified: fep-dpn=~D, ~D entries" fep-dpn (length names))))

;;; ============================================================================
;;; Genera Site / Namespace / Local.boot Text Generators
;;; ============================================================================

(define (auto/build-host-stanza name chaos ip dna)
  (let ((lines (list
                 (string-append "HOST " name)
                 "SYSTEM-TYPE LISPM"
                 "SERVICE CHAOS-STATUS CHAOS-SIMPLE CHAOS-STATUS"
                 "SERVICE SHOW-USERS CHAOS NAME"
                 "SERVICE TIME CHAOS-SIMPLE TIME-SIMPLE"
                 "SERVICE UPTIME CHAOS-SIMPLE UPTIME-SIMPLE"
                 "SERVICE LOGIN CHAOS TELNET"
                 "SERVICE LOGIN CHAOS SUPDUP"
                 "SERVICE LOGIN CHAOS 3600-LOGIN"
                 "SERVICE SEND CHAOS SEND"
                 "SERVICE SEND CHAOS CONVERSE"
                 "SERVICE NAMESPACE CHAOS NAMESPACE"
                 "SERVICE NAMESPACE-TIMESTAMP CHAOS-SIMPLE NAMESPACE-TIMESTAMP"
                 "SERVICE LISPM-FINGER CHAOS-SIMPLE LISPM-FINGER"
                 "SERVICE FILE CHAOS QFILE"
                 "SERVICE FILE CHAOS NFILE"
                 "SERVICE CONFIGURATION CHAOS CONFIGURATION"
                 "SERVICE SHOW-USERS TCP ASCII-NAME"
                 "SERVICE TIME TCP TIME-MSB"
                 "SERVICE TIME UDP TIME-SIMPLE-MSB"
                 "SERVICE LOGIN TCP TELNET"
                 "SERVICE FILE TCP TCP-FTP"
                 "SERVICE FILE TCP NFILE"
                 "SERVICE SEND TCP SMTP"
                 "SERVICE NOTIFY UDP NOTIFY"
                 "SERVICE CONFIGURATION TCP CONFIGURATION")))
    (if dna
        (set! lines (append lines
                            '("SERVICE LOOPBACK DNA DNA-LOOPBACK-MIRROR"
                              "SERVICE FILE DNA DAP"
                              "SERVICE LOGIN DNA CTERM"
                              "SERVICE TIME DNA DNA-LMTIME"
                              "SERVICE UPTIME DNA DNA-LMUPTIME"
                              "SERVICE SHOW-USERS DNA ASCII-NAME"
                              "SERVICE SEND DNA DNA-SEND"))))
    (if chaos
        (set! lines (append lines
                            (list (string-append "ADDRESS CHAOS "
                                                 (auto/strip-leading-zeros chaos))))))
    (if ip
        (set! lines (append lines (list (string-append "ADDRESS INTERNET " ip)))))
    (if dna
        (set! lines (append lines (list (string-append "ADDRESS DNA " dna)))))
    (set! lines (append lines '("SITE STANDALONE" "MACHINE-TYPE XL1200")))
    lines))

(define (auto/build-standalone-objects-lines)
  (let* ((host       (auto/plist-get *cfg* :host "XL-A"))
         (site       (auto/plist-get *cfg* :site "XL-LAB"))
         (tz         (auto/plist-get *cfg* :tz "UTC"))
         (ip         (auto/plist-get *cfg* :ip "10.12.0.10"))
         (gw         (auto/plist-get *cfg* :gw #f))
         (chaos      (auto/plist-get *cfg* :chaos "0401"))
         (dna        (auto/plist-get *cfg* :dna-addr #f))
         (peer-name  (auto/plist-get *cfg* :peer-name #f))
         (peer-ip    (auto/plist-get *cfg* :peer-ip #f))
         (peer-chaos (auto/plist-get *cfg* :peer-chaos #f))
         (peer-dna   (auto/plist-get *cfg* :peer-dna #f))
         (has-dna?   (or dna peer-dna))
         (lines (list
                  ";-*- Mode: Text; Network-Namespace: STANDALONE -*-"
                  "NAMESPACE STANDALONE"
                  (string-append "PRIMARY-NAME-SERVER " host)
                  "SEARCH-RULES STANDALONE"
                  (string-append "DESCRIPTOR-FILE \"" host
                                 ":>sys>standalone-site>XL1200>standalone-namespace.text.newest\"")
                  ""
                  "SITE STANDALONE"
                  (string-append "PRETTY-NAME " site)
                  "LOCAL-NAMESPACE STANDALONE"
                  (string-append "SITE-DIRECTORY \"" host ":>sys>site>\"")
                  (string-append "TIMEZONE " tz)
                  (string-append "HOST-FOR-BUG-REPORTS " host)
                  "STANDALONE YES"
                  ""
                  "NETWORK CHAOS"
                  "SITE STANDALONE"
                  "TYPE CHAOS"
                  ""
                  "NETWORK INTERNET"
                  "SITE STANDALONE"
                  "TYPE INTERNET")))
    (if has-dna?
        (set! lines (append lines '("" "NETWORK DNA" "SITE STANDALONE" "TYPE DNA"))))
    (set! lines (append lines '("") (auto/build-host-stanza host chaos ip dna)))
    (if peer-name
        (set! lines (append lines '("") (auto/build-host-stanza peer-name peer-chaos peer-ip peer-dna))))
    (if gw
        (set! lines (append lines
                            (list ""
                                  "HOST GATEWAY"
                                  "SYSTEM-TYPE UNIX42"
                                  "SITE STANDALONE"
                                  (string-append "ADDRESS INTERNET " gw)
                                  "SERVICE GATEWAY IP INTERNET-GATEWAY"))))
    (set! lines (append lines
                        (list ""
                              "USER LISP-MACHINE"
                              (string-append "HOME-HOST " host)
                              "LISPM-NAME LISPM")))
    lines))

(define (auto/write-lines-to-genera-file stage pathname lines)
  ;; Chunk writes into compact Lisp forms so keyboard typing stays brisk & clean.
  (auto/eval-genera-lisp
    stage (string-append stage "-OPEN")
    (format #f "(defparameter *xl-f* (open \"~A\" :direction :output :if-exists :new-version))"
            (auto/lisp-escape pathname))
    500000000 0)
  (let loop ((rem lines) (batch '()) (blen 0) (idx 1))
    (cond
      ((null? rem)
       (if (pair? batch)
           (let ((form (string-append "(dolist (l '("
                                      (apply string-append
                                             (map (lambda (s)
                                                    (string-append "\"" (auto/lisp-escape s) "\" "))
                                                  (reverse batch)))
                                      ")) (write-line l *xl-f*))")))
             (auto/eval-genera-lisp stage (format #f "~A-B~D" stage idx) form 500000000 0))))
      ((and (pair? batch) (> (+ blen (string-length (car rem)) 4) 360))
       (let ((form (string-append "(dolist (l '("
                                  (apply string-append
                                         (map (lambda (s)
                                                (string-append "\"" (auto/lisp-escape s) "\" "))
                                              (reverse batch)))
                                  ")) (write-line l *xl-f*))")))
         (auto/eval-genera-lisp stage (format #f "~A-B~D" stage idx) form 500000000 0))
       (loop rem '() 0 (+ idx 1)))
      (else
       (loop (cdr rem) (cons (car rem) batch) (+ blen (string-length (car rem)) 4) idx))))
  (auto/eval-genera-lisp stage (string-append stage "-CLOSE") "(close *xl-f*)" 500000000 0))

;;; ============================================================================
;;; Phase 1: Disk Restore (Blank FEPFS -> Bootable FEP7: + Genera-8-3.ilod.1)
;;; ============================================================================

(define (auto/phase-restore)
  (let* ((disk (auto/plist-get *cfg* :disk #f))
         (size-mb (auto/plist-get *cfg* :size-mb 512))
         (cdrom (auto/plist-get *cfg* :cdrom #f))
         (chaos (auto/strip-leading-zeros (auto/plist-get *cfg* :chaos "0401")))
         (force-new (auto/plist-get *cfg* :force-create #f)))
    (auto/log "phase1" "=== Phase 1: Disk Restore -> ~A (~D MiB, CHAOS|~A) ==="
              disk size-mb chaos)
    (if (or force-new (not (file-exists? disk)))
        (begin
          (auto/log "phase1" "creating blank XL1200 Initial FEPFS disk (~D MiB)..." size-mb)
          (emu/fep-create disk size-mb)))
    (emu/cmd (string-append "scsi attach 0 disk " disk " rw"))
    (emu/cmd (string-append "scsi attach 4 cdrom " cdrom))
    (emu/power-reset #t)

    ;; Device PROM POST banner -> Space -> 1 -> 4 -> Y -> Y -> CD-ROM IFEP Kernel
    (auto/log "phase1" "booting Device PROM and entering CD-ROM IFEP Kernel...")
    (emu/wait-steps 3100000)
    (auto/check-alive "phase1-prom")
    (emu/key 'Space)
    (if (not (emu/wait-vram-change :max-steps 2000000 :slice 50000))
        (auto/fail "phase1-prom" "Device PROM menu did not appear after Space"))
    (auto/send-line "phase1-menu-1" "1")
    (emu/wait-vram-change :max-steps 20000000 :slice 50000)
    (auto/send-line "phase1-scsi-4" "4")
    (emu/wait-vram-change :max-steps 5000000 :slice 50000)
    (emu/wait-vram-change :max-steps 5000000 :slice 50000)
    (emu/wait-vram-change :max-steps 5000000 :slice 50000)
    (auto/send-line "phase1-confirm-1" "Y")
    (emu/wait-steps 10000000)
    (auto/send-line "phase1-confirm-2" "Y")
    (emu/wait-steps 25000000)
    (auto/wait-fep-prompt "phase1-cdrom-fep" 20 10000000 300000000 500000 #f)
    (auto/dump-panel "phase1" "01_cdrom_fep_prompt")

    ;; Run Disk Restore with :Standalone Site No so base world starts cleanly in Distribution
    (let* ((pre-scsi (emu/reg 'scsi-act))
           (cmd (format #f "Disk Restore 7 \"CHAOS|~A\" :Source CART11: :Query No :Standalone Site No"
                        chaos)))
      (auto/send-line "phase1-restore" cmd)
      (auto/wait-scsi-vram-settle "phase1-restore" pre-scsi 500 15000000 20000000000 5000000))

    (auto/send-line "phase1-dir" "Show Directory FEP7:")
    (emu/wait-steps 10000000)
    (auto/dump-panel "phase1" "02_post_disk_restore")

    (auto/send-line "phase1-shutdown" "Shutdown")
    (emu/wait-steps 2000000)
    (emu/cmd "scsi detach 0")
    (auto/verify-fepfs "phase1-verify" disk #f)
    (auto/log "phase1" "Phase 1 (Disk Restore) PASSED.")))

;;; ============================================================================
;;; Phase 2: LMFS + SYS: + 4-System Patch Tape + Optional DECnet + Base World
;;; ============================================================================

(define (auto/phase-lmfs-patches)
  (let* ((disk (auto/plist-get *cfg* :disk #f))
         (cdrom (auto/plist-get *cfg* :cdrom #f))
         (patches-disk (auto/plist-get *cfg* :patches-disk #f))
         (decnet-iso (auto/plist-get *cfg* :decnet-iso #f))
         (lmfs-blocks (auto/plist-get *cfg* :lmfs-blocks 64000))
         (y2k-prompt (auto/plist-get *cfg* :y2k-prompt #f))
         (base-world (or (auto/plist-get *cfg* :world-name #f)
                         "Inc-Base-Patched.ilod")))
    (auto/log "phase2" "=== Phase 2: LMFS (~D blocks) + Patch Tape + DNA(~A) -> ~A ==="
              lmfs-blocks (if decnet-iso "enabled" "off") base-world)
    (if (not (file-exists? disk))
        (auto/fail "phase2" (format #f "target disk not found: ~A" disk)))
    (if (not (file-exists? patches-disk))
        (auto/fail "phase2" (format #f "patches FEP disk not found: ~A" patches-disk)))
    (if (and decnet-iso (not (file-exists? decnet-iso)))
        (auto/fail "phase2" (format #f "DECnet ISO not found: ~A" decnet-iso)))

    (auto/setup-serial-backend "phase2")
    (emu/cmd (string-append "scsi attach 0 disk " disk " rw"))
    (emu/cmd (string-append "scsi attach 1 disk " patches-disk " ro"))
    (emu/cmd (string-append "scsi attach 4 cdrom " cdrom))
    (if decnet-iso
        (emu/cmd (string-append "scsi attach 5 cdrom " decnet-iso)))
    (emu/power-reset #t)

    ;; Auto-boot I328-KERNEL.FEP from FEP7: -> Genera-8-3.ilod.1
    (auto/boot-fep-into-genera "phase2" #f)
    (auto/dump-panel "phase2" "03_genera_first_boot")

    (if y2k-prompt
        (begin
          (auto/log "phase2" "answering unpatched Y2K date/time prompt...")
          (auto/send-line "phase2-y2k-date" "12/05/1998 12:00:00")
          (auto/wait-genera-cmd "phase2-y2k-date" (emu/reg 'scsi-act) 0 15000000 1000000000 2000000 #f)
          (auto/dump-panel "phase2" "03b_after_y2k_date")))

    ;; Log in as Lisp-Machine and open DUSCC Ch.B telemetry stream
    (auto/send-line "phase2-login" "Login Lisp-Machine")
    (auto/wait-genera-cmd "phase2-login" (emu/reg 'scsi-act) 0 8000000 500000000 2000000 #t)
    (auto/init-genera-serial "phase2-serial")

    ;; Create local LMFS partition on FEP7:>lmfs.file.1
    (let ((lmfs-form (format #f
                             "(progn (with-open-file (f \"FEP7:>lmfs.file.1\" :direction :block) (send f :allocate ~D) (si:using-resource (a si:disk-array) (send f :block-out 0 1 a))) (lmfs::make-initial-hierarchy (lmfs::init-any-file-part \"FEP7:>lmfs.file.1\")) (send (fs:make-pathname :host net:*local-host* :directory :root) :create-directory))"
                             lmfs-blocks)))
      (auto/eval-genera-lisp "phase2-lmfs" "LMFS" lmfs-form 5000000000 50))
    (auto/dump-panel "phase2" "04_post_lmfs")

    ;; Create local SYS: directories, copy CD-ROM site templates, install writable SYS: translations
    ;; Note: clear Distribution :site-directory rule (which otherwise redirects SYS:SITE; to DIS-SYS-HOST)
    ;; while preserving :iso9660-heuristicate for CD-ROM fallback reads.
    (let ((sys-form
            "(progn (dolist (d '(\"LOCAL:>sys>\" \"LOCAL:>sys>site>\" \"LOCAL:>sys>xl1200-emu>\" \"LOCAL:>sys>xl1200-patches>\" \"LOCAL:>sys>xl1200-patches>examples>\" \"LOCAL:>sys>standalone-site>\" \"LOCAL:>sys>standalone-site>XL1200>\" \"LOCAL:>sys>dna>\" \"LOCAL:>sys>dna>patch>\" \"LOCAL:>sys>patch>\")) (ignore-errors (fs:create-directory d))) (dolist (pair '((\"LOCAL|CDROM4:>SYS>SITE>*.*;*\" \"LOCAL:>sys>site>\") (\"LOCAL|CDROM4:>SYS>STANDALONE_SITE>XL1200>*.*;*\" \"LOCAL:>sys>standalone-site>XL1200>\"))) (dolist (e (cdr (fs:directory-list (first pair)))) (when (and (first e) (not (getf (cdr e) :directory))) (let* ((src (first e)) (dst (fs:merge-pathnames (fs:parse-pathname (second pair)) (make-pathname :name (send src :name) :type (send src :type) :version :newest)))) (zl:copyf src dst :create-directories t :if-exists :new-version))))) (with-open-file (s \"LOCAL:>sys>site>sys.translations\" :direction :output :if-exists :new-version) (format s \";;; -*- Mode: LISP; Syntax: Common-lisp; Package: USER -*-~%(fs:set-logical-pathname-host ~S :physical-host ~S :rules '~S :translations '~S)~%\" \"SYS\" \"LOCAL\" '((:iso9660 (\"SYS: **; *.*.*\" :iso9660-heuristicate))) '((\"sys:site;*.*.*\" \"LOCAL:>sys>site>*.*.*\") (\"sys:site;**;*.*.*\" \"LOCAL:>sys>site>**>*.*.*\") (\"sys:xl1200-emu;*.*.*\" \"LOCAL:>sys>xl1200-emu>*.*.*\") (\"sys:xl1200-emu;**;*.*.*\" \"LOCAL:>sys>xl1200-emu>**>*.*.*\") (\"sys:xl1200-patches;*.*.*\" \"LOCAL:>sys>xl1200-patches>*.*.*\") (\"sys:xl1200-patches;**;*.*.*\" \"LOCAL:>sys>xl1200-patches>**>*.*.*\") (\"sys:standalone-site;**;*.*.*\" \"LOCAL:>sys>standalone-site>**>*.*.*\") (\"sys:dna;*.*.*\" \"LOCAL:>sys>dna>*.*.*\") (\"sys:dna;**;*.*.*\" \"LOCAL:>sys>dna>**>*.*.*\") (\"sys:patch;**;*.*.*\" \"LOCAL:>sys>patch>**>*.*.*\") (\"sys:**;*.*.*\" \"LOCAL|CDROM4:>SYS>**>*.*;*\")))) (load \"LOCAL:>sys>site>sys.translations\") (when *xl-ser* (format *xl-ser* \"~%SYS_CHECK=~A~%\" (send (fs:parse-pathname \"SYS:SITE;XL1200-EMU.SYSTEM.1\") :translated-pathname)) (force-output *xl-ser*)))"))
      (auto/eval-genera-lisp "phase2-sys" "SYS" sys-form 4000000000 10))
    (auto/dump-panel "phase2" "05_post_sys_translations")

    ;; Restore & install 4-system patch tape (XL1200-EMU + XL1200-PATCHES) from FEP8:
    (auto/eval-genera-lisp "phase2-patches" "PATCHES" "(load \"FEP8:>INSTPTCH.LISP\")" 2500000000 50)
    (auto/dump-panel "phase2" "06_post_patches")

    ;; Optional: Restore & load DECnet (DNA 434.0) from CDROM5:>DISTRIBUTION>8_3_DNA_DIST.TAPE
    (if decnet-iso
        (begin
          (auto/log "phase2-dna" "restoring and loading DECnet (DNA) from CDROM5:...")
          (auto/eval-genera-lisp
            "phase2-dna-restore" "DNA-RESTORE"
            "(xl1200-restore-distribution-from-disk (fs:parse-pathname \"LOCAL|CDROM5:>DISTRIBUTION>8_3_DNA_DIST.TAPE\"))"
            8000000000 20)
          (auto/eval-genera-lisp
            "phase2-dna-load" "DNA-LOAD"
            "(progn (load \"SYS:SITE;DNA.SYSTEM\" :verbose nil) (sct:load-system \"DNA\" :query :no-confirm :no-warn :just-warn :load-patches nil))"
            10000000000 10)
          (auto/dump-panel "phase2" "06b_post_dna_load")))

    ;; Verify XL1200-EMU command works
    (auto/send-line "phase2-emu-status" "Show Emulator Status")
    (auto/wait-genera-cmd "phase2-emu-status" (emu/reg 'scsi-act) 0 10000000 500000000 2000000 #t)

    ;; Update Boot.boot to boot the patched base world by default
    (auto/write-lines-to-genera-file "phase2-boot-script" "FEP7:>Boot.boot"
                                     (list (string-append "Load World FEP7:>" base-world)
                                           "Start"))

    ;; Close serial stream cleanly before disk-save so hardware stream is not persisted in world!
    (auto/close-genera-serial "phase2-pre-save")

    ;; Save patched Distribution base incremental world (still un-personalized!)
    (let ((pre (emu/reg 'scsi-act)))
      (auto/send-line "phase2-save-world"
                      (format #f "(si:disk-save \"FEP7:>~A\" t :query nil)" base-world))
      (auto/wait-genera-cmd "phase2-save-world" pre 500 30000000 8000000000 2000000 #t))
    (auto/dump-panel "phase2" "07_post_base_world_save")

    ;; Clean LMFS flush & shutdown
    (auto/clean-shutdown-genera "phase2")
    (emu/cmd "scsi detach 0")
    (auto/verify-fepfs "phase2-verify" disk #t (string-upcase base-world))
    (auto/log "phase2" "Phase 2 (LMFS + Patch Tape + Base World) PASSED.")))

;;; ============================================================================
;;; Phase 3: Standalone Site Personalization + Host/Peer IP/Chaos/DNA + Save
;;; ============================================================================

(define (auto/phase-personalize)
  (let* ((disk       (auto/plist-get *cfg* :disk #f))
         (host       (auto/plist-get *cfg* :host "XL-A"))
         (site       (auto/plist-get *cfg* :site "XL-LAB"))
         (ip         (auto/plist-get *cfg* :ip "10.12.0.10"))
         (mask       (auto/plist-get *cfg* :mask "255.255.255.0"))
         (gw         (auto/plist-get *cfg* :gw "10.12.0.1"))
         (chaos      (auto/strip-leading-zeros (auto/plist-get *cfg* :chaos "0401")))
         (dna        (auto/plist-get *cfg* :dna-addr #f))
         (dna-mac    (if dna (auto/dna-mac-from-addr dna) #f))
         (node-world (or (auto/plist-get *cfg* :world-name #f)
                         (string-append "Inc-" host ".ilod"))))
    (auto/log "phase3" "=== Phase 3: Personalizing ~A (host=~A site=~A ip=~A chaos=~A dna=~A mac=~A) ==="
              disk host site ip chaos (or dna "none") (or dna-mac "idrom"))
    (if (not (file-exists? disk))
        (auto/fail "phase3" (format #f "target disk not found: ~A" disk)))

    (auto/setup-serial-backend "phase3")
    (emu/cmd (string-append "scsi attach 0 disk " disk " rw"))
    (emu/power-reset #t)

    ;; Boot existing patched base world (y2k-fix already active -> zero date prompt!)
    (auto/boot-fep-into-genera "phase3-prep" #f)
    (auto/send-line "phase3-login" "Login Lisp-Machine")
    (auto/wait-genera-cmd "phase3-login" (emu/reg 'scsi-act) 0 8000000 500000000 2000000 #t)
    (auto/init-genera-serial "phase3-serial")

    ;; Write standalone-namespace files into LOCAL:>sys>standalone-site>XL1200>
    (auto/write-lines-to-genera-file
      "phase3-ns-desc"
      "LOCAL:>sys>standalone-site>XL1200>standalone-namespace.text"
      '("VERSION \"local:>sys>standalone-site>XL1200>standalone-namespace-log.text.newest\""
        "* \"local:>sys>standalone-site>XL1200>standalone-objects.text.newest\""
        "CHANGES \"local:>sys>standalone-site>XL1200>standalone-namespace-changes.text.newest\""))

    (auto/write-lines-to-genera-file
      "phase3-ns-changes"
      "LOCAL:>sys>standalone-site>XL1200>standalone-namespace-changes.text"
      '("TIMESTAMP 1"))

    (auto/write-lines-to-genera-file
      "phase3-ns-log"
      "LOCAL:>sys>standalone-site>XL1200>standalone-namespace-log.text"
      '("12/05/26 12:00:00 STANDALONE created by LISPM"))

    (auto/write-lines-to-genera-file
      "phase3-ns-objects"
      "LOCAL:>sys>standalone-site>XL1200>standalone-objects.text"
      (auto/build-standalone-objects-lines))

    ;; Write FEP7:>Local.boot with Chaos + Internet (+ optional DECnet Ethernet address)
    (let* ((net-spec (format #f "CHAOS|~A,INTERNET|~A;gateway=~A;mask=~A"
                             chaos ip gw mask))
           (local-boot-lines
             (append
               (list "Declare Paging Files Paging-1,Paging-2"
                     (format #f "Set Network Address \"~A\"" net-spec)
                     "Set Boot Options :Site Name Standalone :Namespace Descriptor File LOCAL:>sys>standalone-site>XL1200>standalone-namespace.text"
                     "Set Boot Options :IDS Enable")
               (if dna-mac
                   (list (string-append "Set Ethernet Address " dna-mac))
                   '()))))
      (auto/write-lines-to-genera-file "phase3-local-boot" "FEP7:>Local.boot" local-boot-lines))

    (auto/close-genera-serial "phase3-prep-close")
    (auto/clean-shutdown-genera "phase3-prep")

    ;; Cold reboot INTO the configured Standalone site!
    (auto/log "phase3" "cold-booting into Standalone site as ~A..." host)
    (emu/power-reset #t)
    (auto/boot-fep-into-genera "phase3-site" #f)
    (auto/dump-panel "phase3" (string-append "08_site_boot_" host))

    (auto/send-line "phase3-site-login" "Login Lisp-Machine")
    (auto/wait-genera-cmd "phase3-site-login" (emu/reg 'scsi-act) 0 8000000 500000000 2000000 #t)
    (auto/init-genera-serial "phase3-site-serial")

    ;; Reload sys.translations & stream live host/site/protocol summary to Ch.B
    (auto/eval-genera-lisp
      "phase3-net-check" "NETCHECK"
      "(progn (load \"LOCAL:>sys>site>sys.translations\" :verbose nil) (let ((h (send net:*local-host* :name)) (s (send net:*local-site* :name))) (format t \"~&HOST=~A SITE=~A~%\" h s) (when *xl-ser* (format *xl-ser* \"~%HOST=~A SITE=~A~%\" h s) (let ((*standard-output* *xl-ser*)) (when neti:*interfaces* (send (first neti:*interfaces*) :describe-protocols))) (force-output *xl-ser*))))"
      1000000000 0)
    (auto/dump-panel "phase3" (string-append "08b_net_protocols_" host))

    (auto/write-lines-to-genera-file "phase3-boot-script" "FEP7:>Boot.boot"
                                     (list (string-append "Load World FEP7:>" node-world)
                                           "Start"))
    (auto/close-genera-serial "phase3-pre-save")

    ;; Save final site-configured incremental world
    (let ((pre (emu/reg 'scsi-act)))
      (auto/send-line "phase3-save-node-world"
                      (format #f "(si:disk-save \"FEP7:>~A\" t :query nil)" node-world))
      (auto/wait-genera-cmd "phase3-save-node-world" pre 500 30000000 8000000000 2000000 #t))

    (auto/clean-shutdown-genera "phase3-site")
    (emu/cmd "scsi detach 0")
    (auto/verify-fepfs "phase3-verify" disk #t (string-upcase node-world))
    (auto/log "phase3" "Phase 3 (Personalize ~A -> ~A) PASSED." host node-world)))

;;; ============================================================================
;;; Phase 4: Standalone Cold-Boot Verification (No CD-ROM / No Patch Disk)
;;; ============================================================================

(define (auto/phase-verify)
  (let* ((disk (auto/plist-get *cfg* :disk #f))
         (host (auto/plist-get *cfg* :host "XL-A")))
    (auto/log "phase4" "=== Phase 4: Standalone Cold-Boot Verify (~A, host=~A) ===" disk host)
    (if (not (file-exists? disk))
        (auto/fail "phase4" (format #f "target disk not found: ~A" disk)))
    (auto/setup-serial-backend "phase4")
    (catch #t (lambda () (emu/cmd "scsi detach 1")) (lambda _ #f))
    (catch #t (lambda () (emu/cmd "scsi detach 4")) (lambda _ #f))
    (catch #t (lambda () (emu/cmd "scsi detach 5")) (lambda _ #f))
    (emu/cmd (string-append "scsi attach 0 disk " disk " rw"))
    (emu/power-reset #t)

    (emu/wait-steps 75000000)
    (auto/wait-fep-prompt "phase4-fep" 150 15000000 400000000)
    (let ((pre-hello (emu/reg 'scsi-act)))
      (auto/send-line "phase4-hello" "Hello")
      (auto/wait-fep-prompt "phase4-post-hello" (+ pre-hello 10) 15000000 400000000))
    (auto/send-line "phase4-boot" "Boot")
    (auto/wait-genera-boot "phase4-genera" 6000000000 2000000)
    (auto/dump-panel "phase4" (string-append "09_verify_cold_boot_" host))

    (auto/send-line "phase4-login" "Login Lisp-Machine")
    (auto/wait-genera-cmd "phase4-login" (emu/reg 'scsi-act) 0 8000000 500000000 2000000 #t)
    (auto/init-genera-serial "phase4-serial")
    (auto/eval-genera-lisp
      "phase4-check" "VERIFY"
      "(progn (let ((h (send net:*local-host* :name)) (s (send net:*local-site* :name))) (format t \"~&VERIFIED HOST=~A SITE=~A~%\" h s) (when *xl-ser* (format *xl-ser* \"~%VERIFIED HOST=~A SITE=~A~%\" h s) (let ((*standard-output* *xl-ser*)) (when neti:*interfaces* (send (first neti:*interfaces*) :describe-protocols))) (force-output *xl-ser*))))"
      1000000000 0)
    (auto/send-line "phase4-emu-status" "Show Emulator Status")
    (auto/wait-genera-cmd "phase4-emu-status" (emu/reg 'scsi-act) 0 10000000 500000000 2000000 #t)
    (auto/dump-panel "phase4" (string-append "09b_verify_status_" host))

    (auto/close-genera-serial "phase4-close")
    (auto/clean-shutdown-genera "phase4")
    (emu/cmd "scsi detach 0")
    (auto/log "phase4" "Phase 4 (Standalone Cold-Boot Verify ~A) PASSED." host)))

;;; ============================================================================
;;; Entrypoint Dispatcher
;;; ============================================================================

(define (auto/run)
  (let ((phase (auto/plist-get *cfg* :phase "all")))
    (auto/log "main" "starting genera-autoinstall (phase=~A, disk=~A, host=~A)"
              phase (auto/plist-get *cfg* :disk "") (auto/plist-get *cfg* :host ""))
    (cond
      ((string=? phase "restore")
       (auto/phase-restore))
      ((string=? phase "lmfs-patches")
       (auto/phase-lmfs-patches))
      ((string=? phase "base")
       (auto/phase-restore)
       (auto/phase-lmfs-patches))
      ((string=? phase "personalize")
       (auto/phase-personalize)
       (auto/phase-verify))
      ((string=? phase "verify")
       (auto/phase-verify))
      ((string=? phase "all")
       (auto/phase-restore)
       (auto/phase-lmfs-patches)
       (auto/phase-personalize)
       (auto/phase-verify))
      (else
       (auto/fail "main" (format #f "unknown XL_PHASE '~A'" phase))))
    (auto/log "main" "ALL REQUESTED PHASES COMPLETE.")))

(if (auto/env-bool "XL_GUI_ACTION" #f)
    (begin
      (define-action genera-autoinstall
        (:label "Run Genera 8.3 Auto-Install" :menu "Tools")
        (auto/run))
      (auto/log "main" "GUI action mode: registered 'genera-autoinstall'"))
    (auto/run))
