;;; genera-autoinstall.scm — Parameterized s7 Scheme Auto-Installer for Genera 8.3
;;; SPDX-License-Identifier: MIT
;;;
;;; Drives unmodified Symbolics IFEP Boot PROM (rom.dump / 115988+115989),
;;; Genera 8.3 distribution CD-ROM (995854), our XL1200 patch FEP disk
;;; (XL1200-EMU + XL1200-PATCHES), and optional layered product CD-ROMs
;;; (995863 Layered Products, 995865 Statice, 995884 CLIM 2.1) exclusively
;;; via authentic hardware keyboard, SCSI, DUSCC serial, and reset interfaces
;;; (zero synthetic guest code).
;;;
;;; Environment Variables:
;;;   XL_PHASE             all | restore | lmfs-patches | base | layered |
;;;                        personalize | verify | complete (default: all)
;;;   XL_PRESET            Optional sizing/product preset: "complete-1.2g"
;;;                        (1200 MiB disk, 450000 LMFS blocks, 160000 paging, all layered)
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

;;;   XL_PAGING_BLOCKS     Optional Disk Restore :Paging Space <blocks> (160000 for >=1024 MiB)
;;;   XL_LAYERED_ISO       Layered Products CD-ROM 995863 (.iso/.cue; Concordia/DNA/Joshua/KEE)
;;;   XL_STATICE_ISO       Statice CD-ROM 995865 (.iso/.cue)
;;;   XL_CLIM_ISO          CLIM 2.1 CD-ROM 995884 (.iso/.cue)
;;;   XL_LAYERED_PRODUCTS  Comma-separated list or "all"/"none"
;;;                        (color,fpc,c,fortran,pascal,concordia,dna,joshua,kee,statice,clim,hacks,conversion-tools,base-sources)
;;;   XL_LOAD_LAYERED      "1" to sct:load-system layered products into saved world (default: 1)
;;;   XL_WITH_BASE_SOURCES "1" to also restore 8_3_SOURCE_DIST_{1,2}.TAPE to LMFS (default: 0)
;;;   XL_SKIP_3600_BIN     "1" to skip 3600 .BIN when sibling .IBIN exists on tape (default: 1)
;;;   XL_INSTALL_XLIB_PATCHES    "1" to install optional XL1200-XLIB-PATCHES (default: 0)
;;;   XL_INSTALL_BIG_LMFS_PATCH  "1" to install optional XL1200-BIG-LMFS-PATCH (default: 0)
;;;   XL_LAYERED_WORLD_NAME      Saved world filename after Phase 2B (default: Inc-Complete.ilod)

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

(define (auto/string-trim str)
  (let* ((n (string-length str))
         (start (let loop ((i 0))
                  (if (and (< i n) (char-whitespace? (string-ref str i)))
                      (loop (+ i 1))
                      i)))
         (end (let loop ((j n))
                (if (and (> j start) (char-whitespace? (string-ref str (- j 1))))
                    (loop (- j 1))
                    j))))
    (substring str start end)))

(define (auto/string-downcase str)
  (let* ((n (string-length str))
         (out (make-string n)))
    (let loop ((i 0))
      (if (< i n)
          (begin
            (string-set! out i (char-downcase (string-ref str i)))
            (loop (+ i 1)))))
    out))

(define (auto/split-csv str)
  (if (or (not (string? str)) (= (string-length str) 0))
      '()
      (let ((n (string-length str)))
        (let loop ((i 0) (start 0) (acc '()))
          (cond
            ((>= i n)
             (let ((tok (auto/string-downcase (auto/string-trim (substring str start n)))))
               (reverse (if (> (string-length tok) 0) (cons tok acc) acc))))
            ((char=? (string-ref str i) #\,)
             (let ((tok (auto/string-downcase (auto/string-trim (substring str start i)))))
               (loop (+ i 1) (+ i 1)
                     (if (> (string-length tok) 0) (cons tok acc) acc))))
            (else (loop (+ i 1) start acc)))))))

(define (auto/member-ci? target lst)
  (let loop ((xs lst))
    (cond ((null? xs) #f)
          ((string-ci=? (car xs) target) #t)
          (else (loop (cdr xs))))))

(define (auto/expand-layered-products spec with-base-sources)
  (let* ((raw (auto/split-csv (or spec "")))
         (expanded '())
         (add! (lambda (tok)
                 (if (not (auto/member-ci? tok expanded))
                     (set! expanded (append expanded (list tok)))))))
    (if with-base-sources
        (add! "base-sources"))
    (for-each
      (lambda (tok)
        (cond
          ((or (string-ci=? tok "none") (string-ci=? tok "off")) #f)
          ((string-ci=? tok "all")
           (for-each add! '("color" "fpc" "concordia" "dna" "joshua" "kee"
                            "statice" "clim" "hacks" "conversion-tools")))
          ((string-ci=? tok "decnet") (add! "dna"))
          ((or (string-ci=? tok "clim21") (string-ci=? tok "clim2") (string-ci=? tok "clim-2.1"))
           (add! "clim"))
          ((or (string-ci=? tok "framethrower") (string-ci=? tok "color-distribution"))
           (add! "color"))
          ((string-ci=? tok "sources") (add! "base-sources"))
          (else (add! tok))))
      raw)
    expanded))

(define (auto/cfg)
  (let* ((preset           (auto/env "XL_PRESET" #f))
         (complete-preset? (and preset (string-ci=? preset "complete-1.2g")))
         (phase            (auto/env "XL_PHASE" (if complete-preset? "complete" "all")))
         (disk             (auto/env "XL_DISK" "/tmp/xl1200-netlab/genera83.raw"))
         (size-mb          (auto/env-int "XL_DISK_SIZE_MB" (if complete-preset? 1200 512)))
         (default-lmfs     (if (>= size-mb 1024) 450000 64000))
         (lmfs-blks        (auto/env-int "XL_LMFS_BLOCKS" default-lmfs))
         (default-paging   (if (>= size-mb 1024) 160000 #f))
         (paging-blks      (auto/env-int "XL_PAGING_BLOCKS" default-paging))
         (cdrom            (auto/env "XL_CDROM" "macivory/macivory_cdrom.iso"))
         (patches          (auto/env "XL_PATCHES_DISK" "/tmp/xl1200-netlab/patches-fep.raw"))
         (out-dir          (auto/env "XL_OUT_DIR" "/tmp/xl1200-netlab/out"))
         (host             (auto/env "XL_HOST_NAME" "XL-A"))
         (site             (auto/env "XL_SITE_NAME" "XL-LAB"))
         (ip               (auto/env "XL_IP_ADDR" "10.12.0.10"))
         (mask             (auto/env "XL_SUBNET_MASK" "255.255.255.0"))
         (gw               (auto/env "XL_GATEWAY_IP" "10.12.0.1"))
         (chaos            (auto/env "XL_CHAOS_ADDR" "0401"))
         (mac              (auto/env "XL_MAC_ADDR" "08:00:05:00:00:10"))
         (peer-name        (auto/env "XL_PEER_NAME" #f))
         (peer-ip          (auto/env "XL_PEER_IP" #f))
         (peer-chaos       (auto/env "XL_PEER_CHAOS" #f))
         (peer-mac         (auto/env "XL_PEER_MAC" #f))
         (decnet-iso       (auto/env "XL_DECNET_ISO" #f))
         (layered-iso      (auto/env "XL_LAYERED_ISO" decnet-iso))
         (statice-iso      (auto/env "XL_STATICE_ISO" #f))
         (clim-iso         (auto/env "XL_CLIM_ISO" #f))
         (with-base-src    (auto/env-bool "XL_WITH_BASE_SOURCES" #f))
         (layered-spec     (auto/env "XL_LAYERED_PRODUCTS"
                                     (if (or complete-preset? (string=? phase "complete"))
                                         "all"
                                         #f)))
         (layered-prods    (auto/expand-layered-products layered-spec with-base-src))
         (load-layered     (auto/env-bool "XL_LOAD_LAYERED" #t))
         (skip-3600-bin    (auto/env-bool "XL_SKIP_3600_BIN" #t))
         (xlib-patches     (auto/env-bool "XL_INSTALL_XLIB_PATCHES" #f))
         (big-lmfs-patch   (auto/env-bool "XL_INSTALL_BIG_LMFS_PATCH" #f))
         (layered-world    (auto/env "XL_LAYERED_WORLD_NAME" "Inc-Complete.ilod"))
         (dna-addr         (auto/env "XL_DNA_ADDR" #f))
         (peer-dna         (auto/env "XL_PEER_DNA_ADDR" #f))
         (tz               (auto/env "XL_TIMEZONE" "UTC"))
         (world-name       (auto/env "XL_WORLD_NAME" #f))
         (force-new        (auto/env-bool "XL_FORCE_CREATE" #f))
         (y2k-prompt       (auto/env-bool "XL_EXPECT_Y2K_PROMPT" #f))
         (use-serial       (auto/env-bool "XL_USE_SERIAL" #t)))
    (list :preset preset
          :phase phase
          :disk disk
          :size-mb size-mb
          :lmfs-blocks lmfs-blks
          :paging-blocks paging-blks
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
          :layered-iso layered-iso
          :statice-iso statice-iso
          :clim-iso clim-iso
          :with-base-sources with-base-src
          :layered-products layered-prods
          :load-layered load-layered
          :skip-3600-bin skip-3600-bin
          :xlib-patches xlib-patches
          :big-lmfs-patch big-lmfs-patch
          :layered-world layered-world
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
  ;; Pass world-arg = 'boot to execute FEP7:>Boot.boot (Hello + Boot), string for explicit
  ;; "Load World <file>" + Start, or #f for bare "Load World" + Start (stock Genera-8-3.ilod).
  (emu/wait-steps 75000000)
  (auto/wait-fep-prompt (string-append stage "-fep") 150 15000000 400000000)
  (let ((pre-hello (emu/reg 'scsi-act)))
    (auto/send-line (string-append stage "-hello") "Hello")
    (auto/wait-fep-prompt (string-append stage "-post-hello") (+ pre-hello 10) 15000000 400000000))
  (if (eq? world-arg 'boot)
      (begin
        (auto/send-line (string-append stage "-boot") "Boot")
        (auto/wait-genera-boot (string-append stage "-boot") 6000000000 2000000))
      (begin
        (let ((pre-load (emu/reg 'scsi-act)))
          (if (string? world-arg)
              (auto/send-line (string-append stage "-load")
                              (string-append "Load World " world-arg))
              (auto/send-line (string-append stage "-load") "Load World"))
          (auto/wait-fep-prompt (string-append stage "-post-load") (+ pre-load 20) 15000000 800000000)
          (auto/dump-panel stage (string-append stage "_post_load")))
        (auto/send-line (string-append stage "-start") "Start")
        (auto/wait-genera-boot (string-append stage "-boot") 6000000000 2000000))))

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

(define (auto/log-fepfs-summary stage disk-path)
  (let* ((info (emu/fep-info disk-path))
         (total-pages (auto/plist-get info :total-pages 0))
         (file-bytes (auto/plist-get info :file-bytes 0))
         (entries (auto/plist-get info :entries '()))
         (used-pages 0))
    (auto/log stage "=== FEPFS Disk Usage Summary: ~A (~D MiB, ~D total blocks @ 1280B) ==="
              disk-path (quotient file-bytes 1048576) total-pages)
    (for-each
      (lambda (e)
        (let* ((nm (auto/plist-get e :name ""))
               (ty (auto/plist-get e :type ""))
               (ver (auto/plist-get e :version 0))
               (pg (auto/plist-get e :page-count 0))
               (blen (auto/plist-get e :byte-length 0)))
          (set! used-pages (+ used-pages pg))
          (if (or (>= pg 1000)
                  (string-ci=? ty "ILOD")
                  (string-ci=? ty "FILE")
                  (string-ci=? ty "PAGE"))
              (auto/log stage "  FEP7:>~A.~A.~D : ~D blocks (~D MiB, ~D bytes)"
                        nm ty ver pg (quotient (* pg 1280) 1048576) blen))))
      entries)
    (let ((free-pages (max 0 (- total-pages used-pages))))
      (auto/log stage "  FEPFS total=~D blocks, allocated=~D blocks (~D MiB), free=~D blocks (~D MiB)"
                total-pages used-pages (quotient (* used-pages 1280) 1048576)
                free-pages (quotient (* free-pages 1280) 1048576)))))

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

(define (auto/build-sys-translations-lines full-local? copy-tv-fonts?)
  (let ((header (list
                  ";;; -*- Mode: LISP; Syntax: Common-lisp; Package: USER -*-"
                  "(fs:set-logical-pathname-host \"SYS\""
                  "  :physical-host \"LOCAL\""
                  "  :rules '((:iso9660 (\"SYS: **; *.*.*\" :iso9660-heuristicate)))"
                  "  :translations '(")))
    (if full-local?
        (append header
                (list "    (\"sys:**;*.*.*\" \"LOCAL:>sys>**>*.*.*\")))"))
        (let ((dirs '("site" "xl1200-emu" "xl1200-patches" "standalone-site"
                      "patch" "dna" "color" "image-substrate"
                      "c" "cfg" "cts" "fortran" "lexer" "pascal" "syntax-editor"
                      "bitmap-editor" "concordia" "graphic-editor" "postscript"
                      "metering" "kee" "statice" "clim"))
              (doc-subdirs '("clim" "cloe" "sgd" "zmacs" "installed-437"))
              (rules '()))
          (for-each
            (lambda (d)
              (set! rules
                (append rules
                        (list (format #f "    (\"sys:~A;*.*.*\" \"LOCAL:>sys>~A>*.*.*\")" d d)
                              (format #f "    (\"sys:~A;**;*.*.*\" \"LOCAL:>sys>~A>**>*.*.*\")" d d)))))
            dirs)
          (for-each
            (lambda (sd)
              (set! rules
                (append rules
                        (list (format #f "    (\"sys:doc;~A;*.*.*\" \"LOCAL:>sys>doc>~A>*.*.*\")" sd sd)
                              (format #f "    (\"sys:doc;~A;**;*.*.*\" \"LOCAL:>sys>doc>~A>**>*.*.*\")" sd sd)))))
            doc-subdirs)
          (set! rules
            (append rules
                    (list "    (\"sys:fonts;lgp1;*.*.*\" \"LOCAL:>sys>fonts>lgp1>*.*.*\")"
                          "    (\"sys:fonts;lgp1;**;*.*.*\" \"LOCAL:>sys>fonts>lgp1>**>*.*.*\")")))
          (if copy-tv-fonts?
              (set! rules
                (append rules
                        (list "    (\"sys:fonts;tv;*.*.*\" \"LOCAL:>sys>fonts>tv>*.*.*\")"
                              "    (\"sys:fonts;tv;**;*.*.*\" \"LOCAL:>sys>fonts>tv>**>*.*.*\")"))))
          (append header
                  rules
                  (list "    (\"sys:**;*.*.*\" \"LOCAL|CDROM4:>SYS>**>*.*;*\")))"))))))

(define (auto/install-translations stage full-local? copy-tv-fonts?)
  (auto/eval-genera-lisp
    stage (string-append stage "-DIRS")
    "(progn (dolist (d '(\"LOCAL:>sys>\" \"LOCAL:>sys>site>\" \"LOCAL:>sys>xl1200-emu>\" \"LOCAL:>sys>xl1200-patches>\" \"LOCAL:>sys>xl1200-patches>examples>\" \"LOCAL:>sys>standalone-site>\" \"LOCAL:>sys>standalone-site>XL1200>\" \"LOCAL:>sys>dna>\" \"LOCAL:>sys>dna>patch>\" \"LOCAL:>sys>patch>\" \"LOCAL:>sys>doc>\" \"LOCAL:>sys>fonts>\" \"LOCAL:>sys>fonts>tv>\" \"LOCAL:>sys>fonts>lgp1>\" \"LOCAL:>graphics>\" \"LOCAL:>images>\" \"LOCAL:>joshua>\")) (scl:ignore-errors (fs:create-directories-recursively (fs:parse-pathname (concatenate 'string d \"dummy.text\"))))))"
    2000000000 0)
  ;; Copy CD-ROM site templates & standalone-site templates (normalizing ISO9660 '_' -> '-' in SYS:SITE;)
  (auto/eval-genera-lisp
    stage (string-append stage "-COPY-SITE")
    "(progn (dolist (pair '((\"LOCAL|CDROM4:>SYS>SITE>*.*;*\" \"LOCAL:>sys>site>\" t) (\"LOCAL|CDROM4:>SYS>STANDALONE_SITE>XL1200>*.*;*\" \"LOCAL:>sys>standalone-site>XL1200>\" nil))) (dolist (e (cdr (fs:directory-list (first pair)))) (when (and (first e) (not (getf (cdr e) :directory))) (let* ((src (first e)) (raw-name (send src :name)) (dst-name (if (and (third pair) (stringp raw-name)) (substitute #\\- #\\_ raw-name) raw-name)) (dst (fs:merge-pathnames (fs:parse-pathname (second pair)) (make-pathname :name dst-name :type (send src :type) :version :newest)))) (unless (scl:ignore-errors (probe-file dst)) (zl:copyf src dst :create-directories t :if-exists :new-version)))))))"
    4000000000 5)
  ;; If SYS:FONTS;TV; is mapped locally without full base-sources restore, copy base TV fonts so they are not shadowed
  (if (and copy-tv-fonts? (not full-local?))
      (auto/eval-genera-lisp
        stage (string-append stage "-COPY-FONTS")
        "(progn (dolist (e (cdr (fs:directory-list \"LOCAL|CDROM4:>SYS>FONTS>TV>*.*;*\"))) (when (and (first e) (not (getf (cdr e) :directory))) (let* ((src (first e)) (raw-name (send src :name)) (dst-name (if (stringp raw-name) (substitute #\\- #\\_ raw-name) raw-name)) (dst (fs:merge-pathnames (fs:parse-pathname \"LOCAL:>sys>fonts>tv>\") (make-pathname :name dst-name :type (send src :type) :version :newest)))) (unless (scl:ignore-errors (probe-file dst)) (zl:copyf src dst :create-directories t :if-exists :new-version))))))"
        6000000000 10))
  (auto/write-lines-to-genera-file
    (string-append stage "-sys-trans")
    "LOCAL:>sys>site>sys.translations"
    (auto/build-sys-translations-lines full-local? copy-tv-fonts?))
  (auto/write-lines-to-genera-file
    (string-append stage "-gfx-trans")
    "LOCAL:>sys>site>graphics.translations"
    '(";;; -*- Mode: LISP; Syntax: Common-lisp; Package: USER -*-"
      "(fs:set-logical-pathname-host \"GRAPHICS\""
      "  :physical-host \"LOCAL\""
      "  :translations '((\"GRAPHICS:**;*.*.*\" \"LOCAL:>graphics>**>*.*.*\")))"))
  (auto/write-lines-to-genera-file
    (string-append stage "-img-trans")
    "LOCAL:>sys>site>images.translations"
    '(";;; -*- Mode: LISP; Syntax: Common-lisp; Package: USER -*-"
      "(fs:set-logical-pathname-host \"IMAGES\""
      "  :physical-host \"LOCAL\""
      "  :translations '((\"IMAGES:**;*.*.*\" \"LOCAL:>images>**>*.*.*\")))"))
  (auto/write-lines-to-genera-file
    (string-append stage "-josh-trans")
    "LOCAL:>sys>site>joshua.translations"
    '(";;; -*- Mode: LISP; Syntax: Common-lisp; Package: USER -*-"
      "(fs:set-logical-pathname-host \"JOSHUA\""
      "  :physical-host \"LOCAL\""
      "  :translations '((\"JOSHUA:**;*.*.*\" \"LOCAL:>joshua>**>*.*.*\")))"))
  (auto/write-lines-to-genera-file
    (string-append stage "-kee-trans")
    "LOCAL:>sys>site>kee.translations"
    '(";;; -*- Mode: LISP; Syntax: Common-lisp; Package: USER -*-"
      "(fs:set-logical-pathname-host \"KEE\""
      "  :physical-host \"LOCAL\""
      "  :translations '((\"KEE:**;*.*.*\" \"LOCAL:>sys>kee>**>*.*.*\")))"))
  (auto/eval-genera-lisp
    stage (string-append stage "-LOAD-TRANS")
    "(progn (dolist (f '(\"LOCAL:>sys>site>sys.translations\" \"LOCAL:>sys>site>graphics.translations\" \"LOCAL:>sys>site>images.translations\" \"LOCAL:>sys>site>joshua.translations\" \"LOCAL:>sys>site>kee.translations\")) (when (scl:ignore-errors (probe-file f)) (load f :verbose nil))) (when *xl-ser* (format *xl-ser* \"~%SYS_CHECK=~A~%\" (send (fs:parse-pathname \"SYS:SITE;XL1200-EMU.SYSTEM.1\") :translated-pathname)) (force-output *xl-ser*)))"
    1000000000 0))

;;; ============================================================================
;;; Phase 1: Disk Restore (Blank FEPFS -> Bootable FEP7: + Genera-8-3.ilod.1)
;;; ============================================================================

(define (auto/phase-restore)
  (let* ((disk (auto/plist-get *cfg* :disk #f))
         (size-mb (auto/plist-get *cfg* :size-mb 512))
         (paging-blks (auto/plist-get *cfg* :paging-blocks #f))
         (cdrom (auto/plist-get *cfg* :cdrom #f))
         (chaos (auto/strip-leading-zeros (auto/plist-get *cfg* :chaos "0401")))
         (force-new (auto/plist-get *cfg* :force-create #f)))
    (auto/log "phase1" "=== Phase 1: Disk Restore -> ~A (~D MiB, paging=~A, CHAOS|~A) ==="
              disk size-mb (or paging-blks "default(100000)") chaos)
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

    ;; Run Disk Restore with :Standalone Site No so base world starts cleanly in Distribution.
    ;; Pace the command across short chunks because IFEP pauses to execute SCSI label reads
    ;; on unit 7 when parsing ":Paging Space ", which can otherwise overflow the FEP SLB RX ring.
    (let* ((pre-scsi (emu/reg 'scsi-act))
           (part1 (format #f "Disk Restore 7 \"CHAOS|~A\" :Source CART11:" chaos)))
      (auto/check-alive "phase1-restore")
      (auto/log "phase1-restore" "typing Disk Restore command (paging=~A)..."
                (or paging-blks "default"))
      (emu/type-line part1 :gap 120000)
      (emu/wait-steps 5000000)
      (if (and paging-blks (> paging-blks 0))
          (begin
            (emu/type-line " :Paging Space " :gap 120000)
            (emu/wait-steps 8000000)
            (emu/type-line (format #f "~D" paging-blks) :gap 120000)
            (emu/wait-steps 3000000)))
      (emu/type-line " :Query No :Standalone Site No" :gap 120000)
      (emu/wait-steps 2000000)
      (emu/key 'Return :gap 120000)
      (auto/check-alive "phase1-restore")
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
;;; Phase 2: LMFS + SYS: + XL1200 Patch Tape + Optional Legacy DNA + Base World
;;; ============================================================================

(define (auto/phase-lmfs-patches)
  (let* ((phase (auto/plist-get *cfg* :phase "all"))
         (disk (auto/plist-get *cfg* :disk #f))
         (cdrom (auto/plist-get *cfg* :cdrom #f))
         (patches-disk (auto/plist-get *cfg* :patches-disk #f))
         (decnet-iso (auto/plist-get *cfg* :decnet-iso #f))
         (layered-prods (auto/plist-get *cfg* :layered-products '()))
         (legacy-dna? (and decnet-iso (null? layered-prods)))
         (full-local? (or (auto/plist-get *cfg* :with-base-sources #f)
                          (auto/member-ci? "base-sources" layered-prods)))
         (copy-tv-fonts? (auto/member-ci? "concordia" layered-prods))
         (xlib-patches (auto/plist-get *cfg* :xlib-patches #f))
         (big-lmfs-patch (auto/plist-get *cfg* :big-lmfs-patch #f))
         (lmfs-blocks (auto/plist-get *cfg* :lmfs-blocks 64000))
         (y2k-prompt (auto/plist-get *cfg* :y2k-prompt #f))
         (base-world (if (or (string=? phase "lmfs-patches") (string=? phase "base"))
                         (or (auto/plist-get *cfg* :world-name #f) "Inc-Base-Patched.ilod")
                         "Inc-Base-Patched.ilod")))
    (auto/log "phase2" "=== Phase 2: LMFS (~D blocks) + Patch Tape + LegacyDNA(~A) -> ~A ==="
              lmfs-blocks (if legacy-dna? "enabled" "off") base-world)
    (if (not (file-exists? disk))
        (auto/fail "phase2" (format #f "target disk not found: ~A" disk)))
    (if (not (file-exists? patches-disk))
        (auto/fail "phase2" (format #f "patches FEP disk not found: ~A" patches-disk)))
    (if (and legacy-dna? (not (file-exists? decnet-iso)))
        (auto/fail "phase2" (format #f "DECnet ISO not found: ~A" decnet-iso)))

    (auto/setup-serial-backend "phase2")
    (emu/cmd (string-append "scsi attach 0 disk " disk " rw"))
    (emu/cmd (string-append "scsi attach 1 disk " patches-disk " ro"))
    (emu/cmd (string-append "scsi attach 4 cdrom " cdrom))
    (if legacy-dna?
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
      (auto/eval-genera-lisp "phase2-lmfs" "LMFS" lmfs-form 10000000000 50))
    (auto/dump-panel "phase2" "04_post_lmfs")

    ;; Configure writable SYS:/GRAPHICS:/IMAGES:/JOSHUA:/KEE: logical hosts & site templates
    (auto/install-translations "phase2-sys" full-local? copy-tv-fonts?)
    (auto/dump-panel "phase2" "05_post_sys_translations")

    ;; Restore & install XL1200 patch tape (XL1200-EMU + XL1200-PATCHES) from FEP8:
    (auto/eval-genera-lisp "phase2-patches" "PATCHES" "(load \"FEP8:>INSTPTCH.LISP\")" 10000000000 50)
    (if (or xlib-patches big-lmfs-patch)
        (auto/eval-genera-lisp
          "phase2-opt-patches" "OPTPATCHES"
          (format #f "(xl1200-patches:install :emu nil :patches nil :xlib ~A :big-lmfs ~A)"
                  (if xlib-patches "t" "nil")
                  (if big-lmfs-patch "t" "nil"))
          3000000000 5))
    (auto/dump-panel "phase2" "06_post_patches")

    ;; Legacy mode: if XL_DECNET_ISO is set and XL_LAYERED_PRODUCTS is empty, install DNA inline
    (if legacy-dna?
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
      (auto/wait-genera-cmd "phase2-save-world" pre 500 30000000 12000000000 2000000 #t))
    (auto/dump-panel "phase2" "07_post_base_world_save")

    ;; Clean LMFS flush & shutdown
    (auto/clean-shutdown-genera "phase2")
    (emu/cmd "scsi detach 0")
    (auto/verify-fepfs "phase2-verify" disk #t (string-upcase base-world))
    (auto/log "phase2" "Phase 2 (LMFS + Patch Tape + Base World) PASSED.")))

;;; ============================================================================
;;; Phase 2B: Multi-CD-ROM Layered Products Restore, Load System & Save World
;;; ============================================================================

(define (auto/install-layered-lisp-helpers stage)
  ;; Write layered-product automation helpers cleanly via chunked file write and load them,
  ;; avoiding huge single-line keyboard bursts.
  (auto/write-lines-to-genera-file
    (string-append stage "-file")
    "LOCAL:>sys>xl1200-patches>xl-layered-helpers.lisp"
    '(";;; -*- Mode: LISP; Syntax: Common-lisp; Package: USER; Base: 10 -*-"
      "(defun xl1200-reset-cdrom (unit)"
      "  (let ((h (scl:ignore-errors (fs:get-pathname-host (format nil \"LOCAL|CDROM~D\" unit) t))))"
      "    (when h"
      "      (dolist (ap (scl:ignore-errors (send h :access-paths)))"
      "        (scl:ignore-errors (send ap :reset))))"
      "    t))"
      ""
      "(defun xl1200-restore-tape (tape-path &optional (skip-3600-bin t))"
      "  (let ((dis::*another-tape-needed-action* :prompt)"
      "        (ap nil) (restored 0) (skipped 0) (skipbin 0)"
      "        (ibins (make-hash-table :test #'equal)))"
      "    (flet ((path-key (p)"
      "             (string-upcase (format nil \"~A|~A|~A\" (send p :host) (send p :directory) (send p :name)))))"
      "      (unwind-protect"
      "          (progn"
      "            (setq ap (dis::open-input-distribution-tape-access-path :disk (fs:parse-pathname tape-path)))"
      "            (multiple-value-bind (dir sj skd) (dis::restore-directory-from-tape ap)"
      "              (unless (listp dir) (error \"Invalid dist tape ~A\" tape-path))"
      "              (let ((entries (if (and skd (listp (first skd)))"
      "                                 (loop for (f s) in skd for pos from 1 collect (list f pos s))"
      "                                 (loop for f in dir for pos from 1 collect (list f pos nil)))))"
      "                (when skip-3600-bin"
      "                  (dolist (e entries)"
      "                    (let* ((p (scl:ignore-errors (fs:parse-pathname (first e))))"
      "                           (ty (and p (send p :type))))"
      "                      (when (and (stringp ty) (string-equal ty \"IBIN\"))"
      "                        (setf (gethash (path-key p) ibins) t)))))"
      "                (dis::establish-system-patch-file-pathnames sj)"
      "                (loop with fn = 1 for (file pos sys) in entries do"
      "                  (let* ((unk (and sys (null (sct:find-system-named sys nil t))))"
      "                         (je (and sys (find sys sj :test #'string-equal :key #'first)))"
      "                         (bs (if (and unk (first je))"
      "                                 (list (sct:canonicalize-system-name (first je))"
      "                                       (third je)"
      "                                       (and (second je) (fs:parse-pathname (second je))))"
      "                                 fs:*bootstrapping-system-definition*)))"
      "                    (let ((fs:*bootstrapping-system-definition* bs))"
      "                      (let* ((p (fs:parse-pathname file))"
      "                             (ty (send p :type))"
      "                             (is-dup-bin (and skip-3600-bin (stringp ty) (string-equal ty \"BIN\")"
      "                                              (gethash (path-key p) ibins)))"
      "                             (exists-p (and (not is-dup-bin)"
      "                                            (not (null (cdr (first (fs:multiple-file-plists (list file))))))))"
      "                             (rpath (if (or is-dup-bin exists-p) :nowhere p)))"
      "                        (unless (= fn pos)"
      "                          (loop repeat (- pos fn) do (dis::restore-file-from-tape ap :nowhere))"
      "                          (setq fn pos))"
      "                        (cond (is-dup-bin (incf skipbin))"
      "                              (exists-p (incf skipped))"
      "                              (t (incf restored)"
      "                                 (scl:condition-case () (fs:create-directories-recursively rpath) (error nil))))"
      "                        (dis::restore-file-from-tape ap rpath)"
      "                        (incf fn))))))))"
      "        (when ap (dis::tape-access-path-close ap))))"
      "    (when (and (boundp '*xl-ser*) *xl-ser*)"
      "      (format *xl-ser* \"~%TAPE_DONE=~A RESTORED=~D SKIPPED=~D SKIPBIN=~D~%\" tape-path restored skipped skipbin)"
      "      (force-output *xl-ser*))"
      "    (values restored skipped skipbin)))"
      ""
      "(defun xl1200-load-sys (name &key site-file (load-patches t))"
      "  (let ((sys:inhibit-fdefine-warnings :just-warn))"
      "    (when (and site-file (scl:ignore-errors (probe-file site-file)))"
      "      (load site-file :verbose nil))"
      "    (sct:load-system name :query :no-confirm :no-warn :just-warn :load-patches load-patches)"
      "    (multiple-value-bind (maj min) (sct:get-system-version name)"
      "      (when (and (boundp '*xl-ser*) *xl-ser*)"
      "        (format *xl-ser* \"~%SYS_LOADED=~A VERSION=~A.~A~%\" name (or maj 0) (or min 0))"
      "        (force-output *xl-ser*))"
      "      (values maj min))))"))
  (auto/eval-genera-lisp
    stage "HELP-LOAD"
    "(load \"LOCAL:>sys>xl1200-patches>xl-layered-helpers.lisp\" :verbose nil)"
    1000000000 0))

(define (auto/swap-cdrom5 stage iso-path)
  (if (or (not iso-path) (not (file-exists? iso-path)))
      (auto/fail stage (format #f "required CD-ROM image not found: ~A" iso-path)))
  (auto/log stage "attaching SCSI ID 5 (CDROM5:) -> ~A" iso-path)
  ;; Attach directly over ID 5 (triggering SCSI Unit Attention ASC=0x28 if previously mounted)
  ;; and also explicitly reset Genera's ISO9660 volume descriptor cache on LOCAL|CDROM5:.
  (emu/cmd (string-append "scsi attach 5 cdrom " iso-path))
  (auto/eval-genera-lisp stage "SWAP-CD5" "(xl1200-reset-cdrom 5)" 500000000 0))

(define (auto/restore-tape stage tag tape-path skip-3600-bin max-steps)
  (auto/log stage "restoring distribution tape ~A (skip-3600-bin=~A)..." tape-path skip-3600-bin)
  (auto/eval-genera-lisp
    stage tag
    (format #f "(xl1200-restore-tape \"~A\" ~A)"
            (auto/lisp-escape tape-path)
            (if skip-3600-bin "t" "nil"))
    max-steps 5))

(define* (auto/load-layered-sys stage tag sys-name (site-file #f) (load-patches #t) (max-steps 15000000000))
  (auto/log stage "loading Genera system ~A (site-file=~A, load-patches=~A)..."
            sys-name (or site-file "auto") load-patches)
  (auto/eval-genera-lisp
    stage tag
    (format #f "(xl1200-load-sys \"~A\" :site-file ~A :load-patches ~A)"
            (auto/lisp-escape sys-name)
            (if site-file (format #f "\"~A\"" (auto/lisp-escape site-file)) "nil")
            (if load-patches "t" "nil"))
    max-steps 0))

(define (auto/phase-layered)
  (let* ((disk          (auto/plist-get *cfg* :disk #f))
         (cdrom         (auto/plist-get *cfg* :cdrom #f))
         (layered-iso   (auto/plist-get *cfg* :layered-iso #f))
         (statice-iso   (auto/plist-get *cfg* :statice-iso #f))
         (clim-iso      (auto/plist-get *cfg* :clim-iso #f))
         (products      (auto/plist-get *cfg* :layered-products '()))
         (load-layered? (auto/plist-get *cfg* :load-layered #t))
         (skip-bin?     (auto/plist-get *cfg* :skip-3600-bin #t))
         (full-local?   (or (auto/plist-get *cfg* :with-base-sources #f)
                            (auto/member-ci? "base-sources" products)))
         (copy-fonts?   (auto/member-ci? "concordia" products))
         (out-world     (auto/plist-get *cfg* :layered-world "Inc-Complete.ilod"))
         (want?         (lambda (name) (auto/member-ci? name products)))
         (want-fpc?     (or (want? "fpc") (want? "c") (want? "fortran") (want? "pascal")))
         (want-995863?  (or (want? "concordia") (want? "dna") (want? "joshua") (want? "kee"))))
    (auto/log "phase2b" "=== Phase 2B: Layered Products (~S, load=~A) -> ~A ==="
              products load-layered? out-world)
    (if (null? products)
        (begin
          (auto/log "phase2b" "no layered products requested; skipping Phase 2B.")
          #t)
        (begin
          (if (not (file-exists? disk))
              (auto/fail "phase2b" (format #f "target disk not found: ~A" disk)))
          (if (not (file-exists? cdrom))
              (auto/fail "phase2b" (format #f "Genera 8.3 master CD-ROM not found: ~A" cdrom)))
          (if (and want-995863? (or (not layered-iso) (not (file-exists? layered-iso))))
              (auto/fail "phase2b" (format #f "Layered Products CD-ROM (995863) required for concordia/dna/joshua/kee (set XL_LAYERED_ISO; got ~A)" layered-iso)))
          (if (and (want? "statice") (or (not statice-iso) (not (file-exists? statice-iso))))
              (auto/fail "phase2b" (format #f "Statice CD-ROM (995865) required for statice (set XL_STATICE_ISO; got ~A)" statice-iso)))
          (if (and (want? "clim") (or (not clim-iso) (not (file-exists? clim-iso))))
              (auto/fail "phase2b" (format #f "CLIM 2.1 CD-ROM (995884) required for clim (set XL_CLIM_ISO; got ~A)" clim-iso)))

          (auto/setup-serial-backend "phase2b")
          (catch #t (lambda () (emu/cmd "scsi detach 1")) (lambda _ #f))
          (catch #t (lambda () (emu/cmd "scsi detach 5")) (lambda _ #f))
          (emu/cmd (string-append "scsi attach 0 disk " disk " rw"))
          (emu/cmd (string-append "scsi attach 4 cdrom " cdrom))
          (emu/power-reset #t)

          ;; Boot existing patched base world via FEP7:>Boot.boot (y2k-fix active -> real-year RTC, zero prompt!)
          (auto/boot-fep-into-genera "phase2b" 'boot)
          (auto/send-line "phase2b-login" "Login Lisp-Machine")
          (auto/wait-genera-cmd "phase2b-login" (emu/reg 'scsi-act) 0 8000000 500000000 2000000 #t)
          (auto/init-genera-serial "phase2b-serial")

          ;; Ensure all logical host translations (SYS, GRAPHICS, IMAGES, JOSHUA, KEE) are installed & loaded
          (auto/install-translations "phase2b-trans" full-local? copy-fonts?)
          (auto/install-layered-lisp-helpers "phase2b-helpers")

          ;; ------------------------------------------------------------------
          ;; CD-ROM 1 (995854 on SCSI ID 4 -> LOCAL|CDROM4:)
          ;; ------------------------------------------------------------------
          (if (want? "base-sources")
              (begin
                (auto/restore-tape "phase2b-src1" "RESTORE-SRC1"
                                   "LOCAL|CDROM4:>DISTRIBUTION>8_3_SOURCE_DIST_1.TAPE"
                                   skip-bin? 60000000000)
                (auto/restore-tape "phase2b-src2" "RESTORE-SRC2"
                                   "LOCAL|CDROM4:>DISTRIBUTION>8_3_SOURCE_DIST_2.TAPE"
                                   skip-bin? 60000000000)
                (auto/dump-panel "phase2b" "07a_post_base_sources")))

          (if (want? "color")
              (begin
                (auto/restore-tape "phase2b-color-rest" "RESTORE-COLOR"
                                   "LOCAL|CDROM4:>DISTRIBUTION>8_3_COLOR_DIST.TAPE"
                                   skip-bin? 30000000000)
                (if load-layered?
                    (begin
                      (auto/load-layered-sys "phase2b-imgsub" "LOAD-IMGSUB" "Image-Substrate" "SYS:SITE;IMAGE-SUBSTRATE.SYSTEM" #t)
                      (auto/load-layered-sys "phase2b-color"  "LOAD-COLOR"  "Color" "SYS:SITE;COLOR.SYSTEM" #t)
                      (auto/load-layered-sys "phase2b-ft"     "LOAD-FT"     "Framethrower" "SYS:SITE;FRAMETHROWER.SYSTEM" #t)
                      (auto/load-layered-sys "phase2b-coled"  "LOAD-COLED"  "Color-Editor" "SYS:SITE;COLOR-EDITOR.SYSTEM" #t)
                      (auto/load-layered-sys "phase2b-imgs"   "LOAD-IMAGES" "Images" "SYS:SITE;IMAGES.SYSTEM" #t)
                      (auto/load-layered-sys "phase2b-cdemo"  "LOAD-CDEMO"  "Color-Demo" "SYS:SITE;COLOR-DEMO.SYSTEM" #t)))
                (auto/dump-panel "phase2b" "07b_post_color")))

          (if want-fpc?
              (begin
                (auto/restore-tape "phase2b-fpc-rest" "RESTORE-FPC"
                                   "LOCAL|CDROM4:>DISTRIBUTION>8_3_FPC_DIST.TAPE"
                                   skip-bin? 25000000000)
                (if load-layered?
                    (begin
                      (if (or (want? "fpc") (want? "c"))
                          (auto/load-layered-sys "phase2b-c" "LOAD-C" "C" "SYS:SITE;C.SYSTEM" #t))
                      (if (or (want? "fpc") (want? "fortran"))
                          (auto/load-layered-sys "phase2b-fortran" "LOAD-FORTRAN" "Fortran" "SYS:SITE;FORTRAN.SYSTEM" #t))
                      (if (or (want? "fpc") (want? "pascal"))
                          (auto/load-layered-sys "phase2b-pascal" "LOAD-PASCAL" "Pascal" "SYS:SITE;PASCAL.SYSTEM" #t))))
                (auto/dump-panel "phase2b" "07c_post_fpc")))

          ;; ------------------------------------------------------------------
          ;; CD-ROM 2 (995863 Layered Products on SCSI ID 5 -> LOCAL|CDROM5:)
          ;; ------------------------------------------------------------------
          (if want-995863?
              (begin
                (auto/swap-cdrom5 "phase2b-cd-995863" layered-iso)

                (if (want? "concordia")
                    (begin
                      (auto/restore-tape "phase2b-conc-rest" "RESTORE-CONCORDIA"
                                         "LOCAL|CDROM5:>DISTRIBUTION>8_3_CONCORDIA_DIST.TAPE"
                                         skip-bin? 20000000000)
                      (if load-layered?
                          (begin
                            (auto/load-layered-sys "phase2b-gred" "LOAD-GRED" "Graphic-Editor" "SYS:SITE;GRAPHIC-EDITOR.SYSTEM" #t)
                            (auto/load-layered-sys "phase2b-bmed" "LOAD-BMED" "Bitmap-Editor" "SYS:SITE;BITMAP-EDITOR.SYSTEM" #t)
                            (auto/load-layered-sys "phase2b-ps"   "LOAD-PS"   "Postscript" "SYS:SITE;POSTSCRIPT.SYSTEM" #t)
                            (auto/load-layered-sys "phase2b-conc" "LOAD-CONC" "Concordia" "SYS:SITE;CONCORDIA.SYSTEM" #t)))
                      (auto/dump-panel "phase2b" "07d_post_concordia")))

                (if (want? "dna")
                    (begin
                      (auto/restore-tape "phase2b-dna-rest" "RESTORE-DNA"
                                         "LOCAL|CDROM5:>DISTRIBUTION>8_3_DNA_DIST.TAPE"
                                         skip-bin? 10000000000)
                      (if load-layered?
                          (auto/load-layered-sys "phase2b-dna" "LOAD-DNA" "DNA" "SYS:SITE;DNA.SYSTEM" #t))
                      (auto/dump-panel "phase2b" "07e_post_dna")))

                (if (want? "joshua")
                    (begin
                      (auto/restore-tape "phase2b-josh-rest" "RESTORE-JOSHUA"
                                         "LOCAL|CDROM5:>DISTRIBUTION>8_3_JOSHUA_DIST.TAPE"
                                         skip-bin? 20000000000)
                      (if load-layered?
                          (begin
                            (auto/load-layered-sys "phase2b-meter"  "LOAD-METERING" "Metering" "SYS:SITE;METERING.SYSTEM" #t)
                            (auto/load-layered-sys "phase2b-joshua" "LOAD-JOSHUA"   "Joshua" "SYS:SITE;JOSHUA.SYSTEM" #t)
                            (auto/load-layered-sys "phase2b-jerich" "LOAD-JERICHO"  "Jericho" "SYS:SITE;JERICHO.SYSTEM" #t)
                            (auto/load-layered-sys "phase2b-jmeter" "LOAD-JMETER"   "Joshua-Metering" "SYS:SITE;JOSHUA-METERING.SYSTEM" #t)))
                      (auto/dump-panel "phase2b" "07f_post_joshua")))

                (if (want? "kee")
                    (begin
                      (auto/restore-tape "phase2b-kee-rest" "RESTORE-KEE"
                                         "LOCAL|CDROM5:>DISTRIBUTION>8_3_KEE_DIST.TAPE"
                                         skip-bin? 25000000000)
                      (if load-layered?
                          (begin
                            (auto/load-layered-sys "phase2b-kee"   "LOAD-KEE"    "KEE" "SYS:SITE;KEE.SYSTEM" #t)
                            (auto/load-layered-sys "phase2b-keerc" "LOAD-KEERC"  "KEE-Rule-Compiler" "SYS:SITE;KEE-RULE-COMPILER.SYSTEM" #t)))
                      (auto/dump-panel "phase2b" "07g_post_kee")))))

          ;; ------------------------------------------------------------------
          ;; CD-ROM 3 (995865 Statice on SCSI ID 5 -> LOCAL|CDROM5:)
          ;; ------------------------------------------------------------------
          (if (want? "statice")
              (begin
                (auto/swap-cdrom5 "phase2b-cd-995865" statice-iso)
                (auto/restore-tape "phase2b-stat-rest" "RESTORE-STATICE"
                                   "LOCAL|CDROM5:>DISTRIBUTION>8_3_STATICE_DIST.TAPE"
                                   skip-bin? 20000000000)
                (if load-layered?
                    (begin
                      ;; CLOS-based Statice (standard for Genera 8.3); Flavors-Statice* stays on LMFS only
                      (auto/load-layered-sys "phase2b-statrt" "LOAD-STATICE-RT" "Statice-Runtime" "SYS:SITE;STATICE-RUNTIME.SYSTEM" #t)
                      (auto/load-layered-sys "phase2b-stat"   "LOAD-STATICE"    "Statice" "SYS:SITE;STATICE.SYSTEM" #t)
                      (auto/load-layered-sys "phase2b-statbr" "LOAD-STATICE-BR" "Statice-Browser" "SYS:SITE;STATICE-BROWSER.SYSTEM" #t)
                      (auto/load-layered-sys "phase2b-dbfs"   "LOAD-DBFS"       "DBFS-Utilities" "SYS:SITE;DBFS-UTILITIES.SYSTEM" #t)))
                (auto/dump-panel "phase2b" "07h_post_statice")))

          ;; ------------------------------------------------------------------
          ;; CD-ROM 4 (995884 CLIM 2.1 on SCSI ID 5 -> LOCAL|CDROM5:)
          ;; ------------------------------------------------------------------
          (if (want? "clim")
              (begin
                (auto/swap-cdrom5 "phase2b-cd-995884" clim-iso)
                (auto/restore-tape "phase2b-clim-rest" "RESTORE-CLIM21"
                                   "LOCAL|CDROM5:>DISTRIBUTION>CLIM_2_1_IVORY_DIST.TAPE"
                                   skip-bin? 20000000000)
                (if load-layered?
                    (begin
                      ;; SYS:SITE;CLIM.SYSTEM registers :clim, :genera-clim, :clx-clim, :postscript-clim, :clim-demo (REL-2)
                      (auto/load-layered-sys "phase2b-clim"     "LOAD-CLIM"      "CLIM" "SYS:SITE;CLIM.SYSTEM" #t)
                      (auto/load-layered-sys "phase2b-gclim"    "LOAD-GCLIM"     "Genera-CLIM" #f #t)
                      (auto/load-layered-sys "phase2b-clxclim"  "LOAD-CLXCLIM"   "CLX-CLIM" #f #t)
                      (auto/load-layered-sys "phase2b-psclim"   "LOAD-PSCLIM"    "PostScript-CLIM" #f #t)
                      (auto/load-layered-sys "phase2b-cdemo21"  "LOAD-CLIMDEMO"  "CLIM-Demo" #f #t)
                      (auto/load-layered-sys "phase2b-climdoc"  "LOAD-CLIMDOC"   "CLIM-Doc" "SYS:SITE;CLIM-DOC.SYSTEM" #t)))
                (auto/dump-panel "phase2b" "07i_post_clim21")))

          ;; ------------------------------------------------------------------
          ;; Optional Genera 8.3 Non-Loaded Utilities (Hacks, Conversion-Tools)
          ;; ------------------------------------------------------------------
          (if (and load-layered? (want? "hacks"))
              (auto/load-layered-sys "phase2b-hacks" "LOAD-HACKS" "Hacks" "SYS:SITE;HACKS.SYSTEM" #f))
          (if (and load-layered? (want? "conversion-tools"))
              (auto/load-layered-sys "phase2b-conv" "LOAD-CONV" "Conversion-Tools" "SYS:SITE;CONVERSION-TOOLS.SYSTEM" #f))

          ;; Detach CD-ROMs before saving world so world is clean & standalone
          (catch #t (lambda () (emu/cmd "scsi detach 5")) (lambda _ #f))
          (catch #t (lambda () (emu/cmd "scsi detach 4")) (lambda _ #f))

          ;; Update Boot.boot to boot the complete layered world by default
          (auto/write-lines-to-genera-file "phase2b-boot-script" "FEP7:>Boot.boot"
                                           (list (string-append "Load World FEP7:>" out-world)
                                                 "Start"))
          (auto/close-genera-serial "phase2b-pre-save")

          ;; Save incremental world with all layered products loaded
          (let ((pre (emu/reg 'scsi-act)))
            (auto/send-line "phase2b-save-world"
                            (format #f "(si:disk-save \"FEP7:>~A\" t :query nil)" out-world))
            (auto/wait-genera-cmd "phase2b-save-world" pre 500 30000000 25000000000 2000000 #t))
          (auto/dump-panel "phase2b" "07j_post_complete_world_save")

          (auto/clean-shutdown-genera "phase2b")
          (emu/cmd "scsi detach 0")
          (auto/verify-fepfs "phase2b-verify" disk #t (string-upcase out-world))
          (auto/log-fepfs-summary "phase2b-summary" disk)
          (auto/log "phase2b" "Phase 2B (Layered Products -> ~A) PASSED." out-world)))))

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

    ;; Boot existing patched/complete world via FEP7:>Boot.boot (y2k-fix already active -> zero date prompt!)
    (auto/boot-fep-into-genera "phase3-prep" 'boot)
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
    (auto/boot-fep-into-genera "phase3-site" 'boot)
    (auto/dump-panel "phase3" (string-append "08_site_boot_" host))

    (auto/send-line "phase3-site-login" "Login Lisp-Machine")
    (auto/wait-genera-cmd "phase3-site-login" (emu/reg 'scsi-act) 0 8000000 500000000 2000000 #t)
    (auto/init-genera-serial "phase3-site-serial")

    ;; Reload logical host translations & stream live host/site/protocol summary to Ch.B
    (auto/eval-genera-lisp
      "phase3-net-check" "NETCHECK"
      "(progn (dolist (f '(\"LOCAL:>sys>site>sys.translations\" \"LOCAL:>sys>site>graphics.translations\" \"LOCAL:>sys>site>images.translations\" \"LOCAL:>sys>site>joshua.translations\" \"LOCAL:>sys>site>kee.translations\")) (when (scl:ignore-errors (probe-file f)) (load f :verbose nil))) (let ((h (send net:*local-host* :name)) (s (send net:*local-site* :name))) (format t \"~&HOST=~A SITE=~A~%\" h s) (when *xl-ser* (format *xl-ser* \"~%HOST=~A SITE=~A~%\" h s) (let ((*standard-output* *xl-ser*)) (when neti:*interfaces* (send (first neti:*interfaces*) :describe-protocols))) (force-output *xl-ser*))))"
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
      (auto/wait-genera-cmd "phase3-save-node-world" pre 500 30000000 25000000000 2000000 #t))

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
      "(progn (let ((h (send net:*local-host* :name)) (s (send net:*local-site* :name)) (lmfs-stat (or (scl:ignore-errors (lmfs::free-record-status-string)) \"unknown\"))) (format t \"~&VERIFIED HOST=~A SITE=~A LMFS=~A~%\" h s lmfs-stat) (when *xl-ser* (format *xl-ser* \"~%VERIFIED HOST=~A SITE=~A~%XL_LMFS_STATUS=~A~%\" h s lmfs-stat) (let ((*standard-output* *xl-ser*)) (when neti:*interfaces* (send (first neti:*interfaces*) :describe-protocols))) (format *xl-ser* \"~%XL_SYSTEMS_BEGIN~%\") (dolist (sn '(\"System\" \"XL1200-Emu\" \"XL1200-Patches\" \"Image-Substrate\" \"Color\" \"Framethrower\" \"Color-Editor\" \"Images\" \"Color-Demo\" \"C\" \"Fortran\" \"Pascal\" \"Concordia\" \"Graphic-Editor\" \"Bitmap-Editor\" \"Postscript\" \"DNA\" \"Metering\" \"Joshua\" \"Jericho\" \"Joshua-Metering\" \"KEE\" \"KEE-Rule-Compiler\" \"Statice-Runtime\" \"Statice\" \"Statice-Browser\" \"DBFS-Utilities\" \"CLIM\" \"Genera-CLIM\" \"CLX-CLIM\" \"PostScript-CLIM\" \"CLIM-Demo\" \"CLIM-Doc\" \"Hacks\" \"Conversion-Tools\")) (multiple-value-bind (maj min) (scl:ignore-errors (sct:get-system-version sn)) (when maj (format *xl-ser* \"XL_SYS:~A:~A.~A~%\" sn maj (or min 0))))) (format *xl-ser* \"XL_SYSTEMS_END~%\") (force-output *xl-ser*))))"
      1500000000 0)
    (auto/send-line "phase4-emu-status" "Show Emulator Status")
    (auto/wait-genera-cmd "phase4-emu-status" (emu/reg 'scsi-act) 0 10000000 500000000 2000000 #t)
    (auto/dump-panel "phase4" (string-append "09b_verify_status_" host))

    (auto/close-genera-serial "phase4-close")
    (auto/clean-shutdown-genera "phase4")
    (emu/cmd "scsi detach 0")
    (auto/log-fepfs-summary "phase4-summary" disk)
    (auto/log "phase4" "Phase 4 (Standalone Cold-Boot Verify ~A) PASSED." host)))

;;; ============================================================================
;;; Entrypoint Dispatcher
;;; ============================================================================

(define (auto/run)
  (let ((phase (auto/plist-get *cfg* :phase "all"))
        (layered-prods (auto/plist-get *cfg* :layered-products '())))
    (auto/log "main" "starting genera-autoinstall (phase=~A, disk=~A, size=~DMiB, lmfs=~D, host=~A, layered=~S)"
              phase (auto/plist-get *cfg* :disk "")
              (auto/plist-get *cfg* :size-mb 512)
              (auto/plist-get *cfg* :lmfs-blocks 64000)
              (auto/plist-get *cfg* :host "")
              layered-prods)
    (cond
      ((string=? phase "restore")
       (auto/phase-restore))
      ((string=? phase "lmfs-patches")
       (auto/phase-lmfs-patches))
      ((string=? phase "base")
       (auto/phase-restore)
       (auto/phase-lmfs-patches))
      ((string=? phase "layered")
       (auto/phase-layered))
      ((string=? phase "personalize")
       (auto/phase-personalize)
       (auto/phase-verify))
      ((string=? phase "verify")
       (auto/phase-verify))
      ((string=? phase "complete")
       (auto/phase-restore)
       (auto/phase-lmfs-patches)
       (auto/phase-layered)
       (auto/phase-personalize)
       (auto/phase-verify))
      ((string=? phase "all")
       (auto/phase-restore)
       (auto/phase-lmfs-patches)
       (if (pair? layered-prods)
           (auto/phase-layered))
       (auto/phase-personalize)
       (auto/phase-verify))
      (else
       (auto/fail "main" (format #f "unknown XL_PHASE '~A'" phase))))
    (auto/log "main" "ALL REQUESTED PHASES COMPLETE.")))

(if (or (auto/env-bool "XL_GUI_ACTION" #f)
        (and (defined? '*xl-gui-action-mode*) *xl-gui-action-mode*))
    (begin
      (define-action genera-autoinstall
        (:label "Run Genera 8.3 Auto-Install" :menu "Actions")
        (set! *cfg* (auto/cfg))
        (auto/run))
      (auto/log "main" "GUI action mode: registered 'genera-autoinstall'"))
    (auto/run))
