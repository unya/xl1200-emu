;;; SPDX-License-Identifier: MIT
;;; scripts/boot-and-eval.scm — Deterministic s7 Scheme Boot, Snapshot-Preload
;;;                             & Serial Ch.B Lisp Eval Harness for ivory-xl1200
;;;
;;; Drives cold boots (Clean-Room Boot PROM -> FEP -> Hello -> Load World -> Start)
;;; OR instant snapshot resumes (--load <snap>), installs a tiny background Lisp
;;; evaluator on DUSCC Serial Ch.B (*xl-ser*), optionally saves a reusable .snap,
;;; evaluates arbitrary Lisp forms over Serial Ch.B (zero keyboard-burst drops,
;;; no '%' escaping limits), and runs optional debug_ctl commands.
;;;
;;; Controlled via environment variables (typically via scripts/xl1200-test-eval.sh):
;;;   XL_FROM_SNAP   "1" when launched with --load <snap> (skip cold boot)
;;;   XL_SNAP_STAGE  "listener" (default) or "fep" (save/resume right before Start)
;;;   XL_WORLD       World filename to Load World (empty => run "Boot" at FEP>)
;;;   XL_SAVE_SNAP   If non-empty, save snapshot to this path once ready
;;;   XL_EVAL        Lisp form string to evaluate over Serial Ch.B
;;;   XL_EVAL_FILE   Path to file containing Lisp form(s) to evaluate
;;;   XL_CTL_CMDS    Newline-separated debug_ctl commands to run after eval
;;;   XL_TIMEOUT_M   Max instruction budget (millions) for eval (default: 200)

(define (be/env name default)
  (let ((v (getenv name)))
    (if (and (string? v) (> (string-length v) 0)) v default)))

(define (be/log fmt . args)
  (display "[boot-eval] ")
  (apply format #t fmt args)
  (newline)
  (flush-output-port))

(define (be/in-fep?)
  (let ((pc (emu/pc)))
    (and (>= pc #xF8000000) (< pc #xF8040000))))

(define (be/type-str s gap)
  (let ((n (string-length s)))
    (do ((i 0 (+ i 1)))
        ((>= i n))
      (emu/%push-ascii (char->integer (string-ref s i)))
      (emu/wait-steps gap))))

(define (be/type-line s . opts)
  (let ((gap (if (pair? opts) (car opts) 120000)))
    (be/type-str s gap)
    (emu/key "return")
    (emu/wait-steps (* gap 2))))

(define (be/wait-fep-ready)
  (be/log "Waiting for Boot PROM + IFEP kernel handoff...")
  ;; Clean-room Boot PROM prints to Serial Ch.B; wait for handoff or fixed steps
  (emu/wait-serial-text :b "FEP-STARTUP" :max-steps 400000000 :slice 200000)
  (be/log "IFEP kernel handoff detected (instr=~D), waiting for FEP> idle..."
          (emu/instr-count))
  (emu/wait-steps 15000000)
  (emu/wait-genera-idle :quiet-steps 4000000 :max-steps 300000000 :slice 500000)
  (be/log "FEP> idle at pc=0x~X scsi=~D" (emu/pc) (emu/reg 'scsi-act)))

(define (be/fep-boot-to-genera world save-fep-snap)
  (be/log "FEP> Hello")
  (be/type-line "Hello" 150000)
  (emu/wait-steps 10000000)
  (emu/wait-genera-idle :quiet-steps 4000000 :max-steps 300000000 :slice 500000)
  (be/log "Hello complete (scsi=~D)" (emu/reg 'scsi-act))

  (if (> (string-length world) 0)
      (begin
        (be/log "FEP> Load World ~A" world)
        (be/type-line (string-append "Load World " world) 150000)
        (emu/wait-steps 20000000)
        (emu/wait-genera-idle :quiet-steps 6000000 :max-steps 600000000 :slice 1000000)
        (be/log "Load World complete (scsi=~D)" (emu/reg 'scsi-act))
        (when (> (string-length save-fep-snap) 0)
          (be/log "Saving FEP-loaded snapshot -> ~A" save-fep-snap)
          (let ((r (emu/cmd (string-append "save " save-fep-snap))))
            (be/log "save result: ~A" r)))
        (be/log "FEP> Start")
        (be/type-line "Start" 150000))
      (begin
        (be/log "FEP> Boot")
        (be/type-line "Boot" 150000)))

  (be/log "Waiting for Genera cold boot to reach idle...")
  (emu/wait-steps 120000000)
  (emu/wait-genera-idle :quiet-steps 12000000 :max-steps 4000000000 :slice 2000000)
  (be/log "Genera boot settled: pc=0x~X scsi=~D" (emu/pc) (emu/reg 'scsi-act))
  (when (be/in-fep?)
    (be/log "ERROR: Genera dropped back to FEP (pc=0x~X)! Dumping /tmp/xl1200-boot-fail.ppm"
            (emu/pc))
    (emu/cmd "dump-panel /tmp/xl1200-boot-fail.ppm")
    (emu/quit)
    (error 'boot-failed "Genera dropped back to FEP")))

(define (be/install-serial-repl)
  (be/log "Installing background Serial Ch.B eval loop in Genera Listener...")
  (emu/serial-set :b "script")
  (emu/serial-clear! :b)
  ;; Select Lisp Listener (Select-L)
  (emu/key "select")
  (emu/wait-steps 800000)
  (be/type-str "l" 120000)
  (emu/wait-steps 2000000)
  ;; Single compact bootstrap form (no '%' characters!)
  (let ((boot-form
         (string-append
          "(progn "
          "(setq tv:more-processing-global-enable nil tv:more-processing-truly-global-enable nil) "
          "(defvar *xl-ser* (serial:make-serial-stream :unit 1 :ascii-characters t :force-output t)) "
          "(process:process-run-function \"XL-Serial-Eval\" "
          "(function (lambda () (loop "
          "(let ((f (read *xl-ser* nil :eof))) "
          "(when (eq f :eof) (return)) "
          "(scl:condition-case (e) "
          "(format *xl-ser* \"~&XL_RES_BEGIN~&~S~&XL_RES_END~&\" (eval f)) "
          "(error (format *xl-ser* \"~&XL_RES_BEGIN~&XL_ERR: ~A~&XL_RES_END~&\" e))) "
          "(force-output *xl-ser*)))))) "
          "(format *xl-ser* \"~&XL_READY~&\") (force-output *xl-ser*))")))
    (be/type-line boot-form 140000))
  (let ((hit (emu/wait-serial-text :b "XL_READY" :max-steps 600000000 :slice 500000)))
    (if hit
        (be/log "Genera Serial Ch.B eval loop ONLINE!")
        (begin
          (be/log "ERROR: Timed out waiting for XL_READY on Serial Ch.B! Dumping /tmp/xl1200-boot-fail.ppm")
          (emu/cmd "dump-panel /tmp/xl1200-boot-fail.ppm")
          (emu/quit)
          (error 'serial-repl-timeout "Timed out waiting for XL_READY")))))

(define (be/eval-over-serial form max-steps)
  (emu/serial-clear! :b)
  (emu/serial-write :b (string-append form "\n"))
  (let ((out (emu/wait-serial-text :b "XL_RES_END" :max-steps max-steps :slice 500000)))
    (if out
        (begin
          (display "=== LISP EVAL RESULT ===\n")
          (display out)
          (newline)
          (display "=== END LISP EVAL RESULT ===\n")
          (flush-output-port)
          #t)
        (begin
          (be/log "ERROR: Timed out waiting for XL_RES_END! Partial buffer: ~A"
                  (emu/serial-buffer :b))
          #f))))

(define (be/read-file path)
  (call-with-input-file path
    (lambda (p)
      (let loop ((chunks '()))
        (let ((line (read-line p #t)))
          (if (eof-object? line)
              (apply string-append (reverse chunks))
              (loop (cons line chunks))))))))

(define (be/split-lines s)
  (let ((n (string-length s)))
    (let loop ((i 0) (start 0) (acc '()))
      (cond
        ((>= i n)
         (let ((tail (substring s start n)))
           (reverse (if (> (string-length tail) 0) (cons tail acc) acc))))
        ((char=? (string-ref s i) #\newline)
         (let ((line (substring s start i)))
           (loop (+ i 1) (+ i 1)
                 (if (> (string-length line) 0) (cons line acc) acc))))
        (else
         (loop (+ i 1) start acc))))))

;; ========================================================================== ;;
;; Main Entry                                                                 ;;
;; ========================================================================== ;;

(let* ((from-snap   (string=? (be/env "XL_FROM_SNAP" "0") "1"))
       (snap-stage  (be/env "XL_SNAP_STAGE" "listener"))
       (world       (be/env "XL_WORLD" ""))
       (save-snap   (be/env "XL_SAVE_SNAP" ""))
       (eval-str    (be/env "XL_EVAL" ""))
       (eval-file   (be/env "XL_EVAL_FILE" ""))
       (ctl-cmds    (be/env "XL_CTL_CMDS" ""))
       (timeout-m   (string->number (be/env "XL_TIMEOUT_M" "400")))
       (eval-budget (* (if (number? timeout-m) timeout-m 400) 1000000)))

  (emu/serial-set :b "script")
  (emu/serial-clear! :b)

  (cond
    ((not from-snap)
     (be/wait-fep-ready)
     (be/fep-boot-to-genera world (if (string=? snap-stage "fep") save-snap ""))
     (be/install-serial-repl)
     (when (and (string=? snap-stage "listener") (> (string-length save-snap) 0))
       (be/log "Saving Listener+Serial-REPL snapshot -> ~A" save-snap)
       (let ((r (emu/cmd (string-append "save " save-snap))))
         (be/log "save result: ~A" r))))
    ((string=? snap-stage "fep")
     ;; Resumed from a FEP-loaded snapshot right before Start
     (be/log "Resumed from FEP-loaded snapshot -> sending Start...")
     (be/type-line "Start" 150000)
     (emu/wait-steps 120000000)
     (emu/wait-genera-idle :quiet-steps 12000000 :max-steps 4000000000 :slice 2000000)
     (when (be/in-fep?)
       (be/log "ERROR: Genera dropped back to FEP (pc=0x~X)!" (emu/pc))
       (emu/cmd "dump-panel /tmp/xl1200-boot-fail.ppm")
       (emu/quit)
       (error 'boot-failed "Genera dropped back to FEP"))
     (be/install-serial-repl))
    (else
     ;; Resumed from Listener+Serial-REPL snapshot -> ready immediately!
     (be/log "Resumed from Listener+Serial-REPL snapshot (pc=0x~X)" (emu/pc))
     (emu/wait-steps 2000000)))

  (when (> (string-length eval-str) 0)
    (be/log "Evaluating Lisp form via Serial Ch.B...")
    (if (not (be/eval-over-serial eval-str eval-budget))
        (begin (emu/quit) (error 'eval-failed "Serial eval timed out"))))

  (when (> (string-length eval-file) 0)
    (be/log "Evaluating Lisp file '~A' via Serial Ch.B..." eval-file)
    (let ((src (be/read-file eval-file)))
      (if (not (be/eval-over-serial src eval-budget))
          (begin (emu/quit) (error 'eval-failed "Serial file eval timed out")))))

  (when (> (string-length ctl-cmds) 0)
    (for-each
      (lambda (cmd)
        (be/log "ctl> ~A" cmd)
        (display (emu/cmd cmd))
        (newline)
        (flush-output-port))
      (be/split-lines ctl-cmds)))

  (be/log "Done.")
  (emu/quit))
