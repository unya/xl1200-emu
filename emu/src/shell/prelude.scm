;;; SPDX-License-Identifier: MIT
;;;
;;; prelude.scm — Embedded s7 Scheme runtime prelude for Ivory XL1200 emulator
;;;
;;; Compiled into $(BUILD_DIR)/gen/emu_prelude.inc via POSIX od+awk during build.
;;; Owns cooperative call/cc tasks, waits, hooks, provenance-tracked action scripts,
;;; introspection (emu/help, emu/complete, emu/actions), s7-native config splicing,
;;; prefs parsing, and debug_ctl dispatch.

(define *emu-tasks* '())
(define *emu-actions* '())
(define *emu-hooks* (make-hash-table 8))
(define *emu-next-task-id* 1)
(define *emu-yield-esc* #f)
(define *emu-loading-source* #f)
(define *emu-action-script-errors* '())

(define (emu/%format-catch args)
  (if (and (pair? args) (pair? (cdr args)) (pair? (cadr args))
           (string? (car (cadr args))))
      (catch #t
        (lambda () (apply format #f (cadr args)))
        (lambda _ (object->string args)))
      (object->string args)))

(define (emu/%plist-get plist key default)
  (let loop ((p plist))
    (cond ((or (null? p) (null? (cdr p))) default)
          ((eq? (car p) key) (cadr p))
          (else (loop (cddr p))))))

(define (emu/%string-starts-with? s prefix)
  (let ((slen (string-length s))
        (plen (string-length prefix)))
    (and (>= slen plen)
         (string=? (substring s 0 plen) prefix))))

(define (emu/%string-ends-with? s suffix)
  (let ((slen (string-length s))
        (xlen (string-length suffix)))
    (and (>= slen xlen)
         (string=? (substring s (- slen xlen) slen) suffix))))

(define (emu/%string-find hay needle)
  (let ((hlen (string-length hay))
        (nlen (string-length needle)))
    (cond ((= nlen 0) 0)
          ((> nlen hlen) #f)
          (else
            (let ((limit (- hlen nlen)))
              (let outer ((i 0))
                (cond ((> i limit) #f)
                      (else
                        (let inner ((j 0))
                          (cond ((= j nlen) i)
                                ((char=? (string-ref hay (+ i j)) (string-ref needle j))
                                 (inner (+ j 1)))
                                (else (outer (+ i 1)))))))))))))

(define (emu/%sort-strings lst)
  (let ((v (list->vector lst)))
    (let ((n (vector-length v)))
      (do ((i 1 (+ i 1)))
          ((>= i n) (vector->list v))
        (let ((key (vector-ref v i)))
          (let loop ((j (- i 1)))
            (if (and (>= j 0) (string>? (vector-ref v j) key))
                (begin
                  (vector-set! v (+ j 1) (vector-ref v j))
                  (loop (- j 1)))
                (vector-set! v (+ j 1) key))))))))

;;; ---------------------------------------------------------------------------
;;; Cooperative call/cc task scheduler
;;; ---------------------------------------------------------------------------

(define (emu/%recompute-ceiling!)
  (let ((best #f))
    (for-each
      (lambda (task)
        (let ((c ((list-ref task 4))))
          (if (and (integer? c) (> c 0))
              (if (or (not best) (< c best))
                  (set! best c)))))
      *emu-tasks*)
    (emu/%set-ceiling! (if best best 0))))

(define (emu/spawn label thunk)
  (let ((id *emu-next-task-id*))
    (set! *emu-next-task-id* (+ id 1))
    (set! *emu-tasks*
          (append *emu-tasks*
                  (list (list id label thunk (lambda () #t) (lambda () 0)))))
    (emu/%recompute-ceiling!)
    id))

(define (emu/cancel-task! id-or-all)
  (set! *emu-tasks*
        (if (eq? id-or-all #t)
            '()
            (let loop ((xs *emu-tasks*) (acc '()))
              (cond ((null? xs) (reverse acc))
                    ((= (caar xs) id-or-all) (loop (cdr xs) acc))
                    (else (loop (cdr xs) (cons (car xs) acc)))))))
  (emu/%recompute-ceiling!))

(define (emu/%run-sync-until! ready? ceiling-fn)
  (let loop ()
    (cond ((ready?) #t)
          ((or (emu/halted?) (emu/%quit-requested?)) (ready?))
          (else
            (let* ((cur (emu/instr-count))
                   (target (ceiling-fn))
                   (steps (if (and (integer? target) (> target cur))
                              (- target cur)
                              50000)))
              (if (<= steps 0)
                  (ready?)
                  (let ((exec (emu/%sync-step! steps)))
                    (if (<= exec 0)
                        (ready?)
                        (loop)))))))))

(define (emu/yield-until label ready? ceiling-fn)
  (if *emu-yield-esc*
      (call/cc
        (lambda (k)
          (let ((id *emu-next-task-id*))
            (set! *emu-next-task-id* (+ id 1))
            (set! *emu-tasks*
                  (append *emu-tasks*
                          (list (list id label (lambda () (k #t)) ready? ceiling-fn))))
            (emu/%recompute-ceiling!)
            (*emu-yield-esc* 'yielded))))
      (emu/%run-sync-until! ready? ceiling-fn)))

(define (emu/%run-coop thunk)
  (call/cc
    (lambda (esc)
      (set! *emu-yield-esc* esc)
      (catch #t
        thunk
        (lambda args
          (emu/%record-task-err (emu/%format-catch args))
          #f))))
  (set! *emu-yield-esc* #f))

(define (emu/%tick-tasks!)
  (let ((cur *emu-tasks*)
        (kept '())
        (to-run '()))
    (for-each
      (lambda (task)
        (if ((list-ref task 3))
            (set! to-run (cons task to-run))
            (set! kept (cons task kept))))
      cur)
    (set! *emu-tasks* (reverse kept))
    (for-each (lambda (task) (emu/%run-coop (list-ref task 2)))
              (reverse to-run))
    (emu/%recompute-ceiling!)))

(define-macro (with-paused-cpu . body)
  `(let ((was-paused (emu/paused?)))
     (dynamic-wind
       (lambda () (emu/pause))
       (lambda () ,@body)
       (lambda () (if (not was-paused) (emu/resume))))))

;;; ---------------------------------------------------------------------------
;;; Deterministic Waits, Keyboard & Serial Helpers
;;; ---------------------------------------------------------------------------

(define (emu/wait-steps n)
  (if (<= n 0)
      #t
      (let ((target (+ (emu/instr-count) n)))
        (emu/yield-until 'wait-steps
                         (lambda () (or (>= (emu/instr-count) target)
                                        (emu/halted?)
                                        (emu/%quit-requested?)))
                         (lambda () target)))))

(define* (emu/wait-until pred? (max-steps 50000000) (slice 50000))
  (let ((deadline (+ (emu/instr-count) max-steps)))
    (emu/yield-until 'wait-until
                     (lambda () (or (pred?)
                                    (>= (emu/instr-count) deadline)
                                    (emu/halted?)
                                    (emu/%quit-requested?)))
                     (lambda ()
                       (let ((next (+ (emu/instr-count) slice)))
                         (if (< next deadline) next deadline))))
    (if (pred?) #t #f)))

(define* (emu/wait-pc vma (max-steps 50000000) (slice 50000))
  (emu/wait-until (lambda () (= (emu/pc) vma)) :max-steps max-steps :slice slice))

(define* (emu/wait-leds mask val (max-steps 50000000) (slice 50000))
  (emu/wait-until (lambda () (= (logand (emu/reg 'leds) mask) val))
                  :max-steps max-steps :slice slice))

(define* (emu/wait-vram-change (max-steps 20000000) (slice 50000))
  (let ((init-hash (emu/reg 'vram-hash)))
    (emu/wait-until (lambda () (not (= (emu/reg 'vram-hash) init-hash)))
                    :max-steps max-steps :slice slice)))

(define* (emu/wait-vram-stable (quiet-steps 200000) (max-steps 20000000) (slice 50000))
  (let ((last-hash (emu/reg 'vram-hash))
        (last-change (emu/instr-count)))
    (emu/wait-until
      (lambda ()
        (let ((h (emu/reg 'vram-hash))
              (now (emu/instr-count)))
          (if (not (= h last-hash))
              (begin (set! last-hash h) (set! last-change now) #f)
              (>= (- now last-change) quiet-steps))))
      :max-steps max-steps :slice slice)))

(define* (emu/wait-genera-idle (quiet-steps 200000) (max-steps 50000000) (slice 50000))
  (let ((last-scsi (emu/reg 'scsi-act))
        (last-change (emu/instr-count)))
    (emu/wait-until
      (lambda ()
        (let ((sa (emu/reg 'scsi-act))
              (leds (emu/reg 'leds))
              (now (emu/instr-count)))
          (if (not (= sa last-scsi))
              (begin (set! last-scsi sa) (set! last-change now) #f)
              (and (zero? (logand leds #x02))
                   (>= (- now last-change) quiet-steps)))))
      :max-steps max-steps :slice slice)))

(define (emu/%key-name name)
  (cond ((string? name) name)
        ((keyword? name) (symbol->string (keyword->symbol name)))
        ((symbol? name) (symbol->string name))
        (else (error 'wrong-type-arg "key name expects string or symbol"))))

(define (emu/keydown name)
  (emu/%push-named-key (emu/%key-name name) #t #f))

(define (emu/keyup name)
  (emu/%push-named-key (emu/%key-name name) #f #t))

(define (emu/key name . opts)
  (let* ((sname (emu/%key-name name))
         (gap (cond ((null? opts) 50000)
                    ((integer? (car opts)) (car opts))
                    (else (emu/%plist-get opts :gap 50000)))))
    (emu/%push-named-key sname #t #f)
    (emu/wait-steps gap)
    (emu/%push-named-key sname #f #t)
    (emu/wait-steps gap)
    (emu/state)))

(define (emu/chord . keys)
  (for-each (lambda (k) (emu/keydown k) (emu/wait-steps 25000)) keys)
  (emu/wait-steps 50000)
  (for-each (lambda (k) (emu/keyup k) (emu/wait-steps 25000)) (reverse keys))
  (emu/state))

(define *emu-serial-bufs* (vector "" "" "" "" "" "" ""))

(define (emu/%serial-ch-idx ch)
  (cond ((and (integer? ch) (>= ch 0) (<= ch 6)) ch)
        ((or (eq? ch :a) (eq? ch 'a) (eq? ch :ch-a) (eq? ch 'ch-a)) 0)
        ((or (eq? ch :b) (eq? ch 'b) (eq? ch :ch-b) (eq? ch 'ch-b)) 1)
        ((or (eq? ch :console) (eq? ch 'console) (eq? ch :c) (eq? ch 'c)) 2)
        ((or (eq? ch :io1-a) (eq? ch 'io1-a)) 3)
        ((or (eq? ch :io1-b) (eq? ch 'io1-b)) 4)
        ((or (eq? ch :io2-a) (eq? ch 'io2-a)) 5)
        ((or (eq? ch :io2-b) (eq? ch 'io2-b)) 6)
        ((and (string? ch) (or (string-ci=? ch "a") (string-ci=? ch "0"))) 0)
        ((and (string? ch) (or (string-ci=? ch "b") (string-ci=? ch "1"))) 1)
        ((and (string? ch) (or (string-ci=? ch "console") (string-ci=? ch "2"))) 2)
        ((and (string? ch) (or (string-ci=? ch "io1-a") (string-ci=? ch "3"))) 3)
        ((and (string? ch) (or (string-ci=? ch "io1-b") (string-ci=? ch "4"))) 4)
        ((and (string? ch) (or (string-ci=? ch "io2-a") (string-ci=? ch "5"))) 5)
        ((and (string? ch) (or (string-ci=? ch "io2-b") (string-ci=? ch "6"))) 6)
        (else (error 'wrong-type-arg "serial channel expects :a, :b, :console, :io1-a..:io2-b, or 0..6"))))

(define (emu/serial-drain! ch)
  (let* ((idx (emu/%serial-ch-idx ch))
         (chunk (emu/serial-read idx)))
    (if (> (string-length chunk) 0)
        (vector-set! *emu-serial-bufs* idx
                     (string-append (vector-ref *emu-serial-bufs* idx) chunk)))
    chunk))

(define (emu/serial-buffer ch)
  (emu/serial-drain! ch)
  (vector-ref *emu-serial-bufs* (emu/%serial-ch-idx ch)))

(define (emu/serial-clear! ch)
  (emu/serial-drain! ch)
  (vector-set! *emu-serial-bufs* (emu/%serial-ch-idx ch) "")
  "")

(define (emu/wait-serial-text ch pattern . opts)
  (let* ((idx (emu/%serial-ch-idx ch))
         (max-steps (cond ((null? opts) 50000000)
                          ((integer? (car opts)) (car opts))
                          (else (emu/%plist-get opts :max-steps 50000000))))
         (slice (cond ((and (pair? opts) (integer? (car opts)) (pair? (cdr opts)))
                       (cadr opts))
                      (else (emu/%plist-get opts :slice 50000))))
         (match-pos #f))
    (if (not (string? pattern))
        (error 'wrong-type-arg "emu/wait-serial-text expects string pattern"))
    (emu/wait-until
      (lambda ()
        (emu/serial-drain! idx)
        (let ((pos (emu/%string-find (vector-ref *emu-serial-bufs* idx) pattern)))
          (if pos (begin (set! match-pos pos) #t) #f)))
      :max-steps max-steps :slice slice)
    (if match-pos
        (let* ((buf (vector-ref *emu-serial-bufs* idx))
               (cut (+ match-pos (string-length pattern)))
               (out (substring buf 0 cut))
               (rem (substring buf cut (string-length buf))))
          (vector-set! *emu-serial-bufs* idx rem)
          out)
        #f)))

(define emu/wait-serial emu/wait-serial-text)

(define* (emu/attach-cdrom path (tid 4))
  (emu/cmd (format #f "scsi attach ~D cdrom ~A" tid path)))

(define* (emu/attach-disk path (tid 0) (mode "rw"))
  (emu/cmd (format #f "scsi attach ~D disk ~A ~A" tid path mode)))

(define (emu/detach-scsi tid)
  (emu/cmd (format #f "scsi detach ~D" tid)))

(define* (emu/type-line str (gap 50000))
  (let ((n (string-length str)))
    (let loop ((i 0))
      (if (< i n)
          (begin
            (emu/%push-ascii (char->integer (string-ref str i)))
            (emu/wait-steps gap)
            (loop (+ i 1)))))
    n))

(define (emu/send-keys . items)
  (for-each
    (lambda (item)
      (cond ((string? item) (emu/type-line item))
            ((or (symbol? item) (keyword? item)) (emu/key item))
            ((integer? item) (emu/wait-steps item))
            (else (error 'wrong-type-arg "emu/send-keys expects string, symbol, or integer"))))
    items))

;;; ---------------------------------------------------------------------------
;;; Actions, Provenance-Tracked Action Scripts & Hooks
;;; ---------------------------------------------------------------------------

(define (emu/%sync-actions-to-c!)
  (emu/%clear-actions-c!)
  (for-each
    (lambda (entry)
      (emu/%register-action-c (list-ref entry 0)
                              (list-ref entry 1)
                              (list-ref entry 2)
                              (list-ref entry 3)))
    *emu-actions*))

(define (emu/%register-action! sym meta fn)
  (let* ((label (emu/%plist-get meta :label (symbol->string sym)))
         (menu (emu/%plist-get meta :menu "Custom"))
         (hotkey (or (emu/%plist-get meta :hotkey "") ""))
         (source *emu-loading-source*)
         (entry (list sym label menu hotkey fn source))
         (existing (assq sym *emu-actions*)))
    (if existing
        (set-cdr! existing (cdr entry))
        (set! *emu-actions* (append *emu-actions* (list entry))))
    (emu/%register-action-c sym label menu hotkey)
    sym))

(define-macro (define-action sym meta . body)
  `(emu/%register-action! ',sym ',meta (lambda () ,@body)))

(define (emu/actions)
  "Return registered actions as ((sym label menu hotkey source) ...)."
  (map (lambda (e) (list (list-ref e 0) (list-ref e 1) (list-ref e 2)
                         (list-ref e 3) (list-ref e 5)))
       *emu-actions*))

(define (emu/%drop-action-script-actions!)
  (set! *emu-actions*
        (let loop ((xs *emu-actions*) (acc '()))
          (cond ((null? xs) (reverse acc))
                ((string? (list-ref (car xs) 5)) (loop (cdr xs) acc))
                (else (loop (cdr xs) (cons (car xs) acc))))))
  (emu/%sync-actions-to-c!))

(define (emu/%join-path dir name)
  (let ((dlen (string-length dir)))
    (cond ((= dlen 0) name)
          ((let ((last (string-ref dir (- dlen 1))))
             (or (char=? last #\/) (char=? last #\\)))
           (string-append dir name))
          (else (string-append dir "/" name)))))

(define (emu/%load-action-dir! dir)
  (let ((entries (emu/%list-dir dir))
        (loaded 0))
    (for-each
      (lambda (name)
        (when (and (not (emu/%string-starts-with? name "."))
                   (not (emu/%string-ends-with? name "~"))
                   (emu/%string-ends-with? name ".scm"))
          (let ((full (emu/%join-path dir name))
                (prev *emu-loading-source*))
            (dynamic-wind
              (lambda () (set! *emu-loading-source* full))
              (lambda ()
                (catch #t
                  (lambda ()
                    (load full)
                    (set! loaded (+ loaded 1)))
                  (lambda args
                    (set! *emu-action-script-errors*
                          (cons (cons full (emu/%format-catch args))
                                *emu-action-script-errors*)))))
              (lambda () (set! *emu-loading-source* prev))))))
      (emu/%sort-strings (if (list? entries) entries '())))
    loaded))

(define (emu/load-action-scripts!)
  "Scan $CONFIG_DIR/action-scripts/*.scm and <active-config-dir>/action-scripts/*.scm."
  (set! *emu-action-script-errors* '())
  (let ((dirs '())
        (cfg-dir (emu/%config-dir))
        (act-dir (emu/%active-config-dir)))
    (when (and (string? cfg-dir) (> (string-length cfg-dir) 0))
      (set! dirs (append dirs (list (emu/%join-path cfg-dir "action-scripts")))))
    (when (and (string? act-dir) (> (string-length act-dir) 0)
               (not (and (string? cfg-dir) (string=? cfg-dir act-dir))))
      (set! dirs (append dirs (list (emu/%join-path act-dir "action-scripts")))))
    (let ((total 0))
      (for-each (lambda (d) (set! total (+ total (emu/%load-action-dir! d)))) dirs)
      (list :loaded total :errors (reverse *emu-action-script-errors*)))))

(define (emu/reload-action-scripts!)
  "Drop actions loaded from action-scripts/ and reload all drop-in scripts."
  (emu/%drop-action-script-actions!)
  (emu/load-action-scripts!))

(define (emu/%add-hook! tag fn)
  (let ((cur (or (hash-table-ref *emu-hooks* tag) '())))
    (hash-table-set! *emu-hooks* tag (append cur (list fn)))
    fn))

(define (emu/on-boot fn) (emu/%add-hook! 'boot fn))
(define (emu/on-halt fn) (emu/%add-hook! 'halt fn))
(define (emu/on-break vma fn)
  (emu/%add-break-c vma)
  (emu/%add-hook! 'break (cons vma fn)))
(define (emu/on-watch kind addr fn)
  (emu/%add-watch-c kind addr)
  (emu/%add-hook! 'watch fn))

(define (emu/%fire-hook! tag)
  (let ((fns (or (hash-table-ref *emu-hooks* tag) '())))
    (for-each
      (lambda (entry)
        (cond ((eq? tag 'break)
               (let ((vma (car entry)) (fn (cdr entry)))
                 (if (= (emu/pc) vma)
                     (emu/%run-coop fn))))
              (else (emu/%run-coop entry))))
      fns)))

(define (emu/%run-action-sym sym)
  (let ((entry (assq sym *emu-actions*)))
    (if (not entry)
        #f
        (begin
          (if (emu/%is-async?)
              (emu/spawn sym (list-ref entry 4))
              (emu/%run-coop (list-ref entry 4)))
          #t))))

;;; ---------------------------------------------------------------------------
;;; Introspection & Tab Completion (Emacs-style self-documenting listener)
;;; ---------------------------------------------------------------------------

(define (emu/complete prefix)
  "Return sorted list of rootlet symbols starting with PREFIX."
  (let ((p (cond ((string? prefix) prefix)
                 ((symbol? prefix) (symbol->string prefix))
                 (else "")))
        (hits '()))
    (for-each
      (lambda (binding)
        (let ((name (symbol->string (car binding))))
          (when (and (not (emu/%string-find name "/%"))
                     (emu/%string-starts-with? name p))
            (set! hits (cons name hits)))))
      (rootlet))
    (emu/%sort-strings hits)))

(define (emu/help . rest)
  "Return formatted documentation for matching emu/* or define-* symbols."
  (let* ((prefix (if (and (pair? rest) (or (string? (car rest)) (symbol? (car rest))))
                     (if (symbol? (car rest)) (symbol->string (car rest)) (car rest))
                     "emu/"))
         (names (emu/complete prefix))
         (out (open-output-string)))
    (for-each
      (lambda (name)
        (let* ((sym (string->symbol name))
               (val (let-ref (rootlet) sym))
               (doc (catch #t (lambda () (documentation val)) (lambda _ ""))))
          (if (and (string? doc) (> (string-length doc) 0))
              (format out "~A~%" doc)
              (format out "(~A ...)~%" name))))
      names)
    (let ((s (get-output-string out)))
      (close-output-port out)
      s)))

;;; ---------------------------------------------------------------------------
;;; Canonical Config Formatting, S-Expr Splicing & Prefs Reader (sole parser)
;;; ---------------------------------------------------------------------------

(define (emu/format-machine-config . opts)
  "Format active EmuMachineConfig as canonical (define-machine ...). Supports :redact-paths #t|#f."
  (emu/%format-machine-config (if (emu/%plist-get opts :redact-paths #f) #t #f)))

(define (emu/%skip-leading-form-trivia text start)
  (let ((n (string-length text)))
    (let loop ((i start) (bdepth 0))
      (cond ((>= i n) i)
            ((> bdepth 0)
             (cond ((and (< (+ i 1) n) (char=? (string-ref text i) #\#)
                         (char=? (string-ref text (+ i 1)) #\|))
                    (loop (+ i 2) (+ bdepth 1)))
                   ((and (< (+ i 1) n) (char=? (string-ref text i) #\|)
                         (char=? (string-ref text (+ i 1)) #\#))
                    (loop (+ i 2) (- bdepth 1)))
                   (else (loop (+ i 1) bdepth))))
            (else
             (let ((c (string-ref text i)))
               (cond ((or (char-whitespace? c) (char=? c #\return))
                      (loop (+ i 1) 0))
                     ((char=? c #\;)
                      (let sloop ((j (+ i 1)))
                        (if (or (>= j n) (char=? (string-ref text j) #\newline))
                            (loop (if (< j n) (+ j 1) j) 0)
                            (sloop (+ j 1)))))
                     ((and (< (+ i 1) n) (char=? c #\#)
                           (char=? (string-ref text (+ i 1)) #\|))
                      (loop (+ i 2) 1))
                     (else i))))))))

(define (emu/%splice-define-machine orig new-form)
  "Replace top-level (define-machine ...) in ORIG with NEW-FORM using s7's own reader."
  (let ((p (open-input-string orig))
        (found #f))
    (catch #t
      (lambda ()
        (let loop ((prev-pos 0))
          (let ((form (read p)))
            (if (not (eof-object? form))
                (let ((end-pos (port-position p)))
                  (if (and (pair? form) (eq? (car form) 'define-machine))
                      (let ((start-pos (emu/%skip-leading-form-trivia orig prev-pos)))
                        (set! found (cons start-pos end-pos)))
                      (loop end-pos)))))))
      (lambda _ #f))
    (close-input-port p)
    (if found
        (string-append (substring orig 0 (car found))
                       new-form
                       (substring orig (cdr found) (string-length orig)))
        (if (> (string-length orig) 0)
            (string-append new-form "\n\n" orig)
            (string-append ";;; XL1200 machine configuration & workbench\n" new-form "\n")))))

(define (emu/%parse-prefs-string text)
  "Parse prefs.scm via s7's own reader and return top-level (prefs ...) form or #f."
  (let ((p (open-input-string text))
        (found #f))
    (catch #t
      (lambda ()
        (let loop ()
          (let ((form (read p)))
            (if (not (eof-object? form))
                (if (and (pair? form) (eq? (car form) 'prefs))
                    (set! found form)
                    (loop))))))
      (lambda _ #f))
    (close-input-port p)
    found))

;;; ---------------------------------------------------------------------------
;;; Control Dispatch & Protected Eval Bridges
;;; ---------------------------------------------------------------------------

(define (emu/dispatch-ctl line)
  "Dispatch a debug_ctl command line or s7 S-expression through s7."
  (let* ((n (string-length line))
         (i (let loop ((k 0))
              (if (and (< k n) (char-whitespace? (string-ref line k)))
                  (loop (+ k 1))
                  k))))
    (if (and (< i n) (char=? (string-ref line i) #\())
        (let* ((r (emu/%eval-protected-string (substring line i n)))
               (ok (list-ref r 0))
               (out (list-ref r 1))
               (val (list-ref r 2))
               (err (list-ref r 3))
               (out-nl (if (and (> (string-length out) 0)
                                (not (char=? (string-ref out (- (string-length out) 1)) #\newline)))
                           (string-append out "\n")
                           out)))
          (if ok
              (string-append out-nl
                             (if (> (string-length val) 0)
                                 (string-append val "\n")
                                 "")
                             "OK eval\n")
              (if (emu/%string-find err "\n")
                  (string-append out-nl err
                                 (if (and (> (string-length err) 0)
                                          (not (char=? (string-ref err (- (string-length err) 1)) #\newline)))
                                     "\n" "")
                                 "ERR eval failed\n")
                  (string-append out-nl "ERR eval " err "\n"))))
        (emu/%cmd-raw line))))

(define (emu/%eval-protected-string str)
  (let ((out-p (open-output-string))
        (prev-out (current-output-port))
        (prev-err (current-error-port))
        (res #<unspecified>)
        (err-msg #f))
    (dynamic-wind
      (lambda ()
        (set-current-output-port out-p)
        (set-current-error-port out-p))
      (lambda ()
        (catch #t
          (lambda ()
            (let ((in-p (open-input-string str)))
              (let loop ((last #<unspecified>))
                (let ((form (read in-p)))
                  (if (eof-object? form)
                      (begin (set! res last) last)
                      (loop (eval form (rootlet))))))))
          (lambda args
            (set! err-msg (emu/%format-catch args))
            #f)))
      (lambda ()
        (set-current-output-port prev-out)
        (set-current-error-port prev-err)))
    (let ((captured (get-output-string out-p)))
      (close-output-port out-p)
      (list (if err-msg #f #t)
            captured
            (if (or err-msg (eq? res #<unspecified>)) "" (object->string res))
            (or err-msg "")))))

(define (emu/%eval-protected-file path)
  (let ((err-msg #f))
    (catch #t
      (lambda () (load path))
      (lambda args (set! err-msg (emu/%format-catch args)) #f))
    (or err-msg #t)))
