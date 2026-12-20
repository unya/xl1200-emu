;;;; SPDX-License-Identifier: MIT
;;;; Bootstrap & Diagnostic Protocols:
;;;;   WHO-AM-I, TIME (Chaos LE / UDP BE / TCP BE), UPTIME, STATUS,
;;;;   ECHO, NAME / FINGER / ASCII-NAME, NOTIFY.
;;;;
;;;; Reference: docs/chaosnet-protocols-and-site-bootstrap.md §4.1, §4.2, §4.5

(in-package #:gns.services)

;;; ---------------------------------------------------------------------------
;;; Helpers
;;; ---------------------------------------------------------------------------

(defun %server-db (request)
  (let ((srv (or (request-server request) *current-server*)))
    (or (and srv (server-site-db srv)) *site-db*)))

(defun %server-cfg (request)
  (let ((srv (or (request-server request) *current-server*)))
    (or (and srv (server-site-config srv))
        (site-db-server-config (%server-db request)))))

(defun %host-pretty-name (db)
  (let* ((hname (get-server-host-name db))
         (obj (and hname (find-ns-object db :host hname)))
         (pretty (and obj (cdr (assoc :pretty-name (ns-object-attrs obj))))))
    (or pretty hname "GNS-SRV")))

(defun %format-uptime-string ()
  (let* ((secs (truncate (uptime-60hz-ticks) 60))
         (days (truncate secs 86400))
         (rem1 (mod secs 86400))
         (hrs (truncate rem1 3600))
         (rem2 (mod rem1 3600))
         (mins (truncate rem2 60))
         (s (mod rem2 60)))
    (if (plusp days)
        (format nil "~Dd ~2,'0D:~2,'0D:~2,'0D" days hrs mins s)
        (format nil "~2,'0D:~2,'0D:~2,'0D" hrs mins s))))

(defun %build-finger-lines (db &optional filter)
  (let* ((hname (%host-pretty-name db))
         (ns (or (default-namespace-name db) "LOCAL"))
         (users (list-ns-objects db :user))
         (lines (list (format nil "~A (~A) - GNS Genera Network Server - Up ~A"
                              hname ns (%format-uptime-string)))))
    (if users
        (dolist (u users)
          (let ((uname (ns-object-name u))
                (pname (or (cdr (assoc :personal-name (ns-object-attrs u)))
                           (cdr (assoc :lispm-name (ns-object-attrs u)))
                           "")))
            (when (or (null filter)
                      (zerop (length filter))
                      (search (string-upcase filter) (string-upcase uname))
                      (search (string-upcase filter) (string-upcase pname)))
              (push (format nil "  ~16A ~A" uname pname) lines))))
        (push "  No users configured." lines))
    (nreverse lines)))

;;; ---------------------------------------------------------------------------
;;; WHO-AM-I (Chaos RFC/BRD + UDP 264)
;;; ---------------------------------------------------------------------------

(define-service :who-am-i
  (:contact "WHO-AM-I" :udp-port 264)
  (:medium :datagram :charset :ascii)
  (request)
  (let* ((db (%server-db request))
         (addr (request-remote-addr request)))
    (multiple-value-bind (ns host)
        (if (eq (request-transport request) :chaos)
            (who-am-i-lookup db :chaos-addr addr)
            (who-am-i-lookup db :ip-addr addr))
      (if (and ns host)
          (let ((reply (format nil "~A|~A" ns host)))
            (gns-log "WHO-AM-I ~S (~S) -> ~A" addr (request-transport request) reply)
            (datagram-reply request (string-to-ascii-bytes reply)))
          (progn
            (gns-log "WHO-AM-I ~S (~S) -> unknown (brd=~S)"
                     addr (request-transport request) (request-brd-p request))
            ;; On BRD: silent drop (conn-reject never sends CLS to BRD).
            ;; On RFC: sends CLS "NIL".
            (datagram-reject request "NIL"))))))

;;; ---------------------------------------------------------------------------
;;; TIME (:time-simple Chaos 4B LE, :time-simple-msb UDP 37 4B BE, :time-msb TCP 37 4B BE)
;;; ---------------------------------------------------------------------------

(define-service :time-simple
  (:contact "TIME")
  (:medium :chaos-simple :charset :binary)
  (request)
  (let ((buf (make-octets 4))
        (ut (logand #xFFFFFFFF (universal-time-now))))
    (write-u32-le buf 0 ut)
    (gns-log "TIME (Chaos LE) -> ~D" ut)
    (datagram-reply request buf)))

(define-service :time-simple-msb
  (:udp-port 37)
  (:medium :datagram :charset :binary)
  (request)
  (let ((buf (make-octets 4))
        (ut (logand #xFFFFFFFF (universal-time-now))))
    (write-u32-be buf 0 ut)
    (gns-log "TIME (UDP BE) -> ~D" ut)
    (datagram-reply request buf)))

(define-service :time-msb
  (:tcp-port 37)
  (:medium :byte-stream :charset :binary)
  (stream request)
  (declare (ignore request))
  (let ((buf (make-octets 4))
        (ut (logand #xFFFFFFFF (universal-time-now))))
    (write-u32-be buf 0 ut)
    (gns-log "TIME (TCP BE) -> ~D" ut)
    (stream-write-bytes stream buf)
    (stream-flush stream)))

;;; ---------------------------------------------------------------------------
;;; UPTIME (Chaos "UPTIME" + UDP 267: 4B LE 60Hz ticks)
;;; ---------------------------------------------------------------------------

(define-service :uptime-simple
  (:contact "UPTIME" :udp-port 267)
  (:medium :datagram :charset :binary)
  (request)
  (let ((buf (make-octets 4))
        (ticks (uptime-60hz-ticks)))
    (write-u32-le buf 0 ticks)
    (gns-log "UPTIME -> ~D ticks" ticks)
    (datagram-reply request buf)))

;;; ---------------------------------------------------------------------------
;;; STATUS (Chaos "STATUS" RFC/BRD: 32B NUL-padded name + 36B meter block)
;;; ---------------------------------------------------------------------------

(define-service :chaos-status
  (:contact "STATUS")
  (:medium :chaos-simple :charset :binary)
  (request)
  (let* ((srv (or (request-server request) *current-server*))
         (db (%server-db request))
         (ncp (and srv (server-ncp srv)))
         (local-addr (if ncp (ncp-local-addr ncp) #o402))
         (subnet (chaos-subnet local-addr))
         (stats (if ncp (ncp-stats ncp) (make-chaos-stats)))
         (name-bytes (string-to-ascii-bytes (%host-pretty-name db)))
         (buf (make-octets 68 0)))
    ;; Bytes 0..31: host pretty name, NUL-padded to 32 bytes
    (replace buf name-bytes :start1 0 :end1 (min 32 (length name-bytes)))
    ;; Bytes 32..35: LE u16 id = #o400 + subnet, LE u16 word_count = 16
    (write-u16-le buf 32 (+ #o400 subnet))
    (write-u16-le buf 34 16)
    ;; Bytes 36..67: 8 x LE u32 counters
    (write-u32-le buf 36 (logand #xFFFFFFFF (chaos-stats-rx-pkts stats)))
    (write-u32-le buf 40 (logand #xFFFFFFFF (chaos-stats-tx-pkts stats)))
    (write-u32-le buf 44 (logand #xFFFFFFFF (chaos-stats-tx-aborts stats)))
    (write-u32-le buf 48 (logand #xFFFFFFFF (chaos-stats-lost-rsc stats)))
    (write-u32-le buf 52 (logand #xFFFFFFFF (chaos-stats-crc-errors stats)))
    (write-u32-le buf 56 (logand #xFFFFFFFF (chaos-stats-ram-errors stats)))
    (write-u32-le buf 60 (logand #xFFFFFFFF (chaos-stats-aln-errors stats)))
    (write-u32-le buf 64 (logand #xFFFFFFFF (chaos-stats-short-pkts stats)))
    (gns-log "STATUS -> ~A (subnet ~O, rx=~D, tx=~D)"
             (%host-pretty-name db) subnet
             (chaos-stats-rx-pkts stats) (chaos-stats-tx-pkts stats))
    (datagram-reply request buf)))

;;; ---------------------------------------------------------------------------
;;; ECHO (Chaos "ECHO" + TCP 7)
;;; ---------------------------------------------------------------------------

(define-service :echo
  (:contact "ECHO" :tcp-port 7)
  (:medium :byte-stream :charset :binary)
  (stream request)
  (declare (ignore request))
  (loop for b = (stream-read-byte stream nil :eof)
        until (eq b :eof)
        do (stream-write-byte stream b)
           (stream-flush stream)))

;;; ---------------------------------------------------------------------------
;;; NAME / FINGER / ASCII-NAME (Chaos "NAME" / "FINGER" + TCP 79)
;;; ---------------------------------------------------------------------------

(define-service :name
  (:contact "NAME" :tcp-port 79)
  (:medium :byte-stream :charset :lispm)
  (stream request)
  (let* ((db (%server-db request))
         (tcp-p (eq (request-transport request) :tcp))
         (query (if tcp-p
                    (string-trim '(#\Space #\Tab #\Return #\Newline)
                                 (or (read-ascii-line stream) ""))
                    (string-trim '(#\Space #\Tab) (or (request-args request) ""))))
         (lines (%build-finger-lines db query)))
    (dolist (line lines)
      (if tcp-p
          (write-ascii-line stream line :crlf t)
          (write-lispm-line stream line)))
    (stream-flush stream)
    (when (eq (request-transport request) :chaos)
      (stream-send-eof stream))))

(define-service :lispm-finger
  (:contact "FINGER")
  (:medium :chaos-simple :charset :lispm)
  (request)
  (let* ((db (%server-db request))
         (query (string-trim '(#\Space #\Tab) (or (request-args request) "")))
         (lines (%build-finger-lines db query))
         (body (with-output-to-string (out)
                 (dolist (l lines)
                   (write-string l out)
                   (write-char (code-char +lispm-cr+) out)))))
    (datagram-reply request (string-to-lispm-bytes body))))

;;; ---------------------------------------------------------------------------
;;; NOTIFY (Chaos "NOTIFY" + UDP 265)
;;; ---------------------------------------------------------------------------

(defvar *last-notification* nil
  "Last notification message received via NOTIFY (for inspection/tests).")

(define-service :notify
  (:contact "NOTIFY" :udp-port 265)
  (:medium :datagram :charset :ascii)
  (request)
  (let ((msg (or (request-args request) "")))
    (setf *last-notification* (cons (request-remote-addr request) msg))
    (gns-log "NOTIFY from ~S: ~A" (request-remote-addr request) msg)
    (datagram-reply request (string-to-ascii-bytes "Done"))))
