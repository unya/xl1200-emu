;;;; SPDX-License-Identifier: MIT
;;;; Comprehensive Unit + Live Loopback usocket CHUDP & TCP Integration Test Suite
;;;; for tools/gns/ (Genera Network Server Framework).

(defpackage #:gns.tests
  (:use #:cl #:gns #:gns.compat #:gns.charset #:gns.chaos #:gns.medium #:gns.site))

(in-package #:gns.tests)

(defvar *tests-passed* 0)
(defvar *tests-failed* 0)
(defvar *failures* nil)

(defmacro check (name form)
  `(handler-case
       (if ,form
           (progn
             (incf *tests-passed*)
             (format t "  [PASS] ~A~%" ,name))
           (progn
             (incf *tests-failed*)
             (push ,name *failures*)
             (format t "  [FAIL] ~A~%" ,name)))
     (error (e)
       (incf *tests-failed*)
       (push (format nil "~A (error: ~A)" ,name e) *failures*)
       (format t "  [FAIL] ~A — error: ~A~%" ,name e))))

(defun read-file-string (path)
  (with-open-file (in path :direction :input :external-format :utf-8)
    (let ((s (make-string (file-length in))))
      (read-sequence s in)
      s)))

(defun list-dir-files (dir)
  (directory (pathname (format nil "~A/*.*" (string-right-trim "/" (namestring dir))))))

;;; ---------------------------------------------------------------------------
;;; Loopback CHUDP Client Harness (real usocket UDP + real Chaos NCP!)
;;; ---------------------------------------------------------------------------

(defstruct test-client
  (ncp nil)
  (sock nil)
  (server-port 0)
  (running-p nil)
  (rx-thread nil))

(defun make-loopback-chaos-client (local-addr server-chudp-port)
  (let* ((sock (open-udp-socket "127.0.0.1" 0))
         (ncp (make-chaos-ncp :local-addr local-addr))
         (cl (make-test-client :ncp ncp :sock sock :server-port server-chudp-port :running-p t)))
    (setf (gns.chaos::ncp-send-fn ncp)
          (lambda (pkt)
            (let ((frame (chudp-encode-frame pkt)))
              (usocket:socket-send sock frame (length frame)
                                   :host "127.0.0.1"
                                   :port server-chudp-port))))
    (ncp-start ncp)
    (setf (test-client-rx-thread cl)
          (spawn-thread (format nil "test-chudp-~O" local-addr)
                        (lambda ()
                          (let ((buf (make-octets 1024)))
                            (loop while (test-client-running-p cl)
                                  do (handler-case
                                         (when (usocket:wait-for-input sock :timeout 0.05 :ready-only t)
                                           (multiple-value-bind (rbuf len)
                                               (usocket:socket-receive sock buf (length buf))
                                             (when (and rbuf (plusp len))
                                               (let ((pkt (chudp-decode-frame rbuf :end len)))
                                                 (when pkt
                                                   (ncp-receive-packet ncp pkt))))))
                                       (error () nil)))))))
    cl))

(defun close-loopback-chaos-client (cl)
  (when cl
    (setf (test-client-running-p cl) nil)
    (ignore-errors (ncp-stop (test-client-ncp cl)))
    (close-socket-safely (test-client-sock cl))))

(defun tcp-connect-medium (port &key (with-mark-p nil) (charset :ascii))
  (let ((sock (usocket:socket-connect "127.0.0.1" port :element-type '(unsigned-byte 8))))
    (make-tcp-medium-stream sock "127.0.0.1" :with-mark-p with-mark-p :charset charset)))

(defun udp-roundtrip (port payload &key (timeout 2.0d0))
  (let ((sock (open-udp-socket "127.0.0.1" 0)))
    (unwind-protect
         (let ((bytes (etypecase payload
                        (string (string-to-ascii-bytes payload))
                        ((simple-array (unsigned-byte 8) (*)) payload))))
           (usocket:socket-send sock bytes (length bytes) :host "127.0.0.1" :port port)
           (when (usocket:wait-for-input sock :timeout timeout :ready-only t)
             (let ((buf (make-octets 1024)))
               (multiple-value-bind (rbuf len)
                   (usocket:socket-receive sock buf (length buf))
                 (when (and rbuf (plusp len))
                   (copy-octets rbuf :end len))))))
      (close-socket-safely sock))))

;;; ---------------------------------------------------------------------------
;;; 1. Unit Tests
;;; ---------------------------------------------------------------------------

(defun run-unit-tests ()
  (format t "~%=== Unit Tests ===~%")
  ;; LispM charset
  (let* ((orig (format nil "Hello~CWorld~CTab~%" #\Tab #\Newline))
         (lispm (string-to-lispm-bytes orig))
         (back (lispm-bytes-to-string lispm)))
    (check "LispM charset encodes Newline as 0x8D and Tab as 0x89"
           (and (= (aref lispm 5) +lispm-tab+)
                (= (aref lispm 11) +lispm-cr+)
                (string= orig back))))

  ;; Chaos packet 60B padding truncation & mbz check
  (let* ((pkt (make-rfc-packet :dest-addr #o402 :src-addr #o401 :src-idx 7
                               :pkt-num 1 :contact "STATUS"))
         (wire (encode-chaos-packet pkt))
         (padded (make-octets 60 #xAA)))
    (replace padded wire)
    (let ((dec (decode-chaos-packet padded)))
      (check "Chaos packet slices strictly to 16 + nbytes (strips 60B padding)"
             (and dec
                  (= (chaos-packet-opcode dec) +op-rfc+)
                  (= (chaos-packet-nbytes dec) 6)
                  (string= (ascii-bytes-to-string (chaos-packet-data dec)) "STATUS"))))
    (setf (aref padded 0) 1)
    (check "Chaos packet rejects non-zero pkt-mbz"
           (null (decode-chaos-packet padded))))

  ;; BRD subnet bitmask
  (let ((bm (make-brd-bitmap '(1 9))))
    (check "BRD 32-byte LE subnet bitmask matches subnets 1 and 9 only"
           (and (= (length bm) 32)
                (brd-bitmap-matches-p bm 1)
                (brd-bitmap-matches-p bm 9)
                (not (brd-bitmap-matches-p bm 0))
                (not (brd-bitmap-matches-p bm 2)))))

  ;; TOKEN-LIST-STREAM round-trip
  (let* ((long-str (make-string 250 :initial-element #\X))
         (form (list :open "T1" "H1" long-str :input t nil 42 123456 '(:byte-size 8 :nested ("a" "b"))))
         (enc (encode-token-list form))
         (dec (decode-token-list enc)))
    (check "TOKEN-LIST-STREAM round-trips keywords, long strings, ints, bools, nested lists"
           (equal dec form)))

  ;; Site DSL v6 vs v5 ADDRESS trailing space
  (load-site-file (merge-pathnames "../examples/local-site.lisp" *load-truename*) :reset t)
  (let* ((srv-obj (find-ns-object *site-db* :host "GNS-SRV"))
         (v6 (serialize-ns-object srv-obj :version 6))
         (v5 (serialize-ns-object srv-obj :version 5))
         (cr (string (code-char +lispm-cr+))))
    (check "Site DSL v6 emits exact 'ADDRESS CHAOS 402 ' trailing space"
           (not (null (search (concatenate 'string "ADDRESS CHAOS 402 " cr) v6))))
    (check "Site DSL v5 emits 'ADDRESS CHAOS 402' without trailing space"
           (and (not (null (search (concatenate 'string "ADDRESS CHAOS 402" cr) v5)))
                (null (search (concatenate 'string "ADDRESS CHAOS 402 " cr) v5))))
    (check "Site DSL QUERY matches namespace-qualified NAME (LOCAL-SITE|GNS-SRV)"
           (= 1 (length (query-ns-objects *site-db* "LOCAL-SITE" :host
                                          :filters '((:name "LOCAL-SITE|GNS-SRV"))))))
    (check "Site DSL QUERY matches namespace-qualified ADDRESS network (LOCAL-SITE|CHAOS 401)"
           (= 1 (length (query-ns-objects *site-db* "LOCAL-SITE" :host
                                          :filters '((:address "LOCAL-SITE|CHAOS" "401"))))))
    (check "Site DSL QUERY matches multi-token SERVICE wildcards (TAPE * *)"
           (= 1 (length (query-ns-objects *site-db* "LOCAL-SITE" :host
                                          :filters '((:service "TAPE" "*" "*")))))))

  ;; Path jail rejection
  (let ((tmp-root (format nil "/tmp/gns-jail-test-~D" (universal-time-now))))
    (ensure-directory tmp-root)
    (check "safe-join-path rejects .. path traversal"
           (handler-case
               (progn (safe-join-path tmp-root "/foo/../../etc/passwd") nil)
             (error () t))))

  ;; L2 Chaosnet ARP (38-byte unpadded) + self-MAC echo filter + 0x0804 learning
  (let* ((sent-frames nil)
         (ncp (make-chaos-ncp :local-addr #o402))
         (srv-mac (make-array 6 :element-type '(unsigned-byte 8)
                                :initial-contents '(#x02 #xAA #xBB #xCC #xDD #x01)))
         (cli-mac (make-array 6 :element-type '(unsigned-byte 8)
                                :initial-contents '(#x08 #x00 #x05 #x11 #x22 #x33)))
         (tap (make-tap-transport :interface "veth0"
                                  :mode :packet
                                  :ncp ncp
                                  :mac srv-mac
                                  :write-fn (lambda (f) (push f sent-frames)))))
    ;; Build unpadded 38-byte Chaos ARP request (ptype 0x0804, plen 2, LE addresses)
    (let ((req (make-octets 38 0)))
      (replace req #(#xFF #xFF #xFF #xFF #xFF #xFF) :start1 0)
      (replace req cli-mac :start1 6)
      (write-u16-be req 12 #x0806)
      (write-u16-be req 14 1)
      (write-u16-be req 16 #x0804)
      (setf (aref req 18) 6 (aref req 19) 2)
      (write-u16-be req 20 1)
      (replace req cli-mac :start1 22)
      (write-u16-le req 28 #o401)
      (write-u16-le req 36 #o402)
      (tap-process-frame tap req 38))
    (check "L2 Chaosnet answers unpadded 38-byte Chaos ARP request with 60B LE reply"
           (and (= (length sent-frames) 1)
                (let ((rep (first sent-frames)))
                  (and (= (length rep) 60)
                       (= (read-u16-be rep 12) #x0806)
                       (= (read-u16-be rep 16) #x0804)
                       (= (read-u16-be rep 20) 2)
                       (= (read-u16-le rep 28) #o402)
                       (= (read-u16-le rep 36) #o401)
                       (equalp (subseq rep 0 6) cli-mac)
                       (equalp (subseq rep 6 12) srv-mac)))))
    (check "L2 Chaosnet learns peer MAC from Chaos ARP into arp-table"
           (equalp (gethash #o401 (tap-transport-arp-table tap)) cli-mac))
    ;; Self-originated ARP frame (src MAC == srv-mac) must be dropped without reply
    (let ((self-req (make-octets 38 0)))
      (replace self-req #(#xFF #xFF #xFF #xFF #xFF #xFF) :start1 0)
      (replace self-req srv-mac :start1 6)
      (write-u16-be self-req 12 #x0806)
      (write-u16-be self-req 14 1)
      (write-u16-be self-req 16 #x0804)
      (setf (aref self-req 18) 6 (aref self-req 19) 2)
      (write-u16-be self-req 20 1)
      (replace self-req srv-mac :start1 22)
      (write-u16-le self-req 28 #o402)
      (write-u16-le self-req 36 #o402)
      (tap-process-frame tap self-req 38))
    (check "L2 Chaosnet filters self-originated frames (no AF_PACKET echo)"
           (= (length sent-frames) 1))))

;;; ---------------------------------------------------------------------------
;;; 2. Live Loopback usocket CHUDP & TCP Integration Tests
;;; ---------------------------------------------------------------------------

(defun run-integration-tests ()
  (format t "~%=== Live Loopback CHUDP & TCP Integration Tests ===~%")
  (let* ((tmp-base (format nil "/tmp/gns-test-~D" (get-universal-time)))
         (nfile-root (format nil "~A/site-root" tmp-base))
         (spool-dir (format nil "~A/spool" tmp-base))
         (mail-dir (format nil "~A/mail" tmp-base))
         (tape-path (format nil "~A/tapes/drive0.tap" tmp-base))
         (tcp-offset 24000))
    (ensure-directory nfile-root)
    (ensure-directory spool-dir)
    (ensure-directory mail-dir)
    (ensure-directory (format nil "~A/tapes" tmp-base))

    ;; Load example site and customize temp paths + loopback IP host
    (load-site-file (merge-pathnames "../examples/local-site.lisp" *load-truename*) :reset t)
    (let ((*package* (find-package :gns-user)))
      (eval '(define-host test-ip
               :site 'local-site
               :system-type :lispm
               :addresses '((:internet "127.0.0.1")))))
    (let ((cfg (site-db-server-config *site-db*)))
      (setf (server-config-nfile-root cfg) nfile-root
            (server-config-auto-sys-translations cfg) t
            (server-config-spool-dir cfg) spool-dir
            (server-config-mail-dir cfg) mail-dir
            (server-config-tape-drives cfg) (list (cons "0" tape-path))
            (server-config-allow-eval cfg) nil))

    (let* ((server (start-server :site-db *site-db*
                                 :config (site-db-server-config *site-db*)
                                 :local-addr #o402
                                 :chudp-host "127.0.0.1"
                                 :chudp-port 0
                                 :tcp-host "127.0.0.1"
                                 :tcp-offset tcp-offset
                                 :udp-offset tcp-offset
                                 :enable-ip t
                                 :enable-chudp t))
           (chudp-port (server-chudp-port server))
           (cl-known (make-loopback-chaos-client #o401 chudp-port))
           (cl-unknown (make-loopback-chaos-client #o477 chudp-port)))
      (unwind-protect
           (progn
             ;; --- WHO-AM-I ---
             (let ((pkt (ncp-send-simple-brd (test-client-ncp cl-known) "WHO-AM-I" :subnets '(1) :timeout 2.0d0)))
               (check "WHO-AM-I Chaos BRD (known #o401) -> ANS LOCAL-SITE|XL-A"
                      (and pkt
                           (string= (ascii-bytes-to-string (chaos-packet-data pkt)) "LOCAL-SITE|XL-A"))))

             (let ((pkt (ncp-send-simple-brd (test-client-ncp cl-unknown) "WHO-AM-I" :subnets '(1) :timeout 0.35d0)))
               (check "WHO-AM-I Chaos BRD (unknown #o477) -> silent drop (no CLS)"
                      (null pkt)))

             (multiple-value-bind (pkt reason)
                 (ncp-send-simple-rfc (test-client-ncp cl-unknown) #o402 "WHO-AM-I" :timeout 2.0d0)
               (check "WHO-AM-I Chaos RFC (unknown #o477) -> CLS NIL"
                      (and (null pkt)
                           (string= reason "NIL"))))

             (let ((udp-rep (udp-roundtrip (+ tcp-offset 264) "")))
               (check "WHO-AM-I UDP 264 (127.0.0.1) -> LOCAL-SITE|TEST-IP"
                      (and udp-rep (string= (ascii-bytes-to-string udp-rep) "LOCAL-SITE|TEST-IP"))))

             ;; --- TIME ---
             (let ((pkt (ncp-send-simple-brd (test-client-ncp cl-known) "TIME" :subnets '(1) :timeout 2.0d0)))
               (check "TIME Chaos BRD -> 4B LE Universal Time"
                      (and pkt
                           (= (length (chaos-packet-data pkt)) 4)
                           (<= (abs (- (read-u32-le (chaos-packet-data pkt) 0) (universal-time-now))) 5))))

             (let ((udp-time (udp-roundtrip (+ tcp-offset 37) "")))
               (check "TIME UDP 37 -> 4B BE Universal Time"
                      (and udp-time (= (length udp-time) 4)
                           (<= (abs (- (read-u32-be udp-time 0) (universal-time-now))) 5))))

             (let ((ms (tcp-connect-medium (+ tcp-offset 37) :charset :binary)))
               (unwind-protect
                    (let ((bytes (stream-read-bytes ms 4)))
                      (check "TIME TCP 37 -> 4B BE Universal Time"
                             (and (= (length bytes) 4)
                                  (<= (abs (- (read-u32-be bytes 0) (universal-time-now))) 5))))
                 (stream-close ms)))

             ;; --- UPTIME ---
             (let ((pkt (ncp-send-simple-rfc (test-client-ncp cl-known) #o402 "UPTIME" :timeout 2.0d0)))
               (check "UPTIME Chaos RFC -> 4B LE 60Hz ticks"
                      (and pkt (= (length (chaos-packet-data pkt)) 4))))

             (let ((udp-up (udp-roundtrip (+ tcp-offset 267) "")))
               (check "UPTIME UDP 267 -> 4B LE 60Hz ticks"
                      (and udp-up (= (length udp-up) 4))))

             ;; --- STATUS ---
             (let* ((pkt (ncp-send-simple-rfc (test-client-ncp cl-known) #o402 "STATUS" :timeout 2.0d0))
                    (data (and pkt (chaos-packet-data pkt))))
               (check "STATUS Chaos RFC -> 32B name + 36B meter block (id=#o401, words=16)"
                      (and data
                           (= (length data) 68)
                           (search "GNS Host Server" (ascii-bytes-to-string data :end 32))
                           (= (read-u16-le data 32) (+ #o400 1))
                           (= (read-u16-le data 34) 16)
                           (plusp (read-u32-le data 36)))))

             ;; --- ECHO, NAME/FINGER, NOTIFY ---
             (let ((conn (ncp-open-rfc (test-client-ncp cl-known) #o402 "ECHO" :timeout 2.0d0)))
               (let ((ms (make-chaos-medium-stream conn :charset :binary)))
                 (unwind-protect
                      (progn
                        (stream-write-bytes ms (string-to-ascii-bytes "PING!"))
                        (stream-flush ms)
                        (let ((got (stream-read-bytes ms 5)))
                          (check "ECHO Chaos round-trip"
                                 (string= (ascii-bytes-to-string got) "PING!"))))
                   (stream-close ms))))

             (let ((pkt (ncp-send-simple-rfc (test-client-ncp cl-known) #o402 "FINGER" :timeout 2.0d0)))
               (check "FINGER Chaos datagram returns host & user info"
                      (and pkt
                           (search "LISP-MACHINE" (lispm-bytes-to-string (chaos-packet-data pkt))))))

             (let ((pkt (ncp-send-simple-rfc (test-client-ncp cl-known) #o402 "NOTIFY"
                                             :args "Hello from XL-A" :timeout 2.0d0)))
               (check "NOTIFY Chaos -> ANS Done"
                      (and pkt
                           (string= (ascii-bytes-to-string (chaos-packet-data pkt)) "Done"))))

             ;; --- NAMESPACE-TIMESTAMP & NAMESPACE v6/v5 ---
             (let ((pkt (ncp-send-simple-brd (test-client-ncp cl-known) "NAMESPACE-TIMESTAMP"
                                             :args "LOCAL-SITE" :subnets '(1) :timeout 2.0d0)))
               (check "NAMESPACE-TIMESTAMP Chaos BRD -> decimal timestamp"
                      (and pkt
                           (eql (parse-integer (ascii-bytes-to-string (chaos-packet-data pkt)))
                                (site-db-timestamp *site-db*)))))

             (let ((conn (ncp-open-rfc (test-client-ncp cl-known) #o402 "NAMESPACE" :timeout 2.0d0)))
               (let ((ms (make-chaos-medium-stream conn :charset :lispm)))
                 (unwind-protect
                      (flet ((read-until-double-blank ()
                               (let ((out nil) (blanks 0))
                                 (loop for line = (read-lispm-line ms)
                                       while line
                                       do (if (zerop (length line))
                                              (progn
                                                (incf blanks)
                                                (when (>= blanks 2) (return (nreverse out))))
                                              (progn
                                                (setf blanks 0)
                                                (push line out)))))))
                        ;; Version negotiation
                        (write-lispm-line ms "PROTOCOL-VERSION 6")
                        (stream-write-byte ms +lispm-cr+)
                        (stream-flush ms)
                        (let ((ver-lines (read-until-double-blank)))
                          (check "NAMESPACE Chaos PROTOCOL-VERSION 6 handshake"
                                 (equal ver-lines '("PROTOCOL-VERSION 6"))))

                        ;; INCREMENTAL COMPLETE
                        (write-lispm-line ms "NAMESPACE LOCAL-SITE")
                        (write-lispm-line ms "INCREMENTAL COMPLETE")
                        (stream-write-byte ms +lispm-cr+)
                        (stream-flush ms)
                        (let ((dump-lines (read-until-double-blank)))
                          (check "NAMESPACE v6 INCREMENTAL COMPLETE has trailing-space ADDRESS CHAOS 402 "
                                 (and (member "NAMESPACE LOCAL-SITE" dump-lines :test #'string=)
                                      (member "SITE LOCAL-SITE" dump-lines :test #'string=)
                                      (member "HOST GNS-SRV" dump-lines :test #'string=)
                                      (member "ADDRESS CHAOS 402 " dump-lines :test #'string=))))

                        ;; INCREMENTAL BRIEF (CURRENT)
                        (write-lispm-line ms "NAMESPACE LOCAL-SITE")
                        (write-lispm-line ms (format nil "TIMESTAMP ~D" (site-db-timestamp *site-db*)))
                        (write-lispm-line ms "INCREMENTAL BRIEF")
                        (stream-write-byte ms +lispm-cr+)
                        (stream-flush ms)
                        (check "NAMESPACE INCREMENTAL BRIEF current -> CURRENT"
                               (equal (read-until-double-blank) '("CURRENT")))

                        ;; QUERY NAMES-ONLY YES
                        (write-lispm-line ms "NAMESPACE LOCAL-SITE")
                        (write-lispm-line ms "CLASS HOST")
                        (write-lispm-line ms "NAMES-ONLY YES")
                        (stream-write-byte ms +lispm-cr+)
                        (stream-flush ms)
                        (let ((names nil))
                          (loop for l = (read-lispm-line ms)
                                while (and l (plusp (length l)))
                                do (push l names))
                          (check "NAMESPACE QUERY CLASS HOST NAMES-ONLY YES"
                                 (and (member "GNS-SRV" names :test #'string=)
                                      (member "XL-A" names :test #'string=))))

                        ;; COMPLETE prefix
                        (write-lispm-line ms "NAMESPACE LOCAL-SITE")
                        (write-lispm-line ms "CLASS HOST")
                        (write-lispm-line ms "COMPLETE XL")
                        (stream-write-byte ms +lispm-cr+)
                        (stream-flush ms)
                        (let ((comp nil))
                          (loop for l = (read-lispm-line ms)
                                while (and l (plusp (length l)))
                                do (push l comp))
                          (check "NAMESPACE COMPLETE XL -> (XL-A)"
                                 (equal comp '("XL-A"))))

                        ;; Write-side UPDATE-BY (create new host XL-C)
                        (let ((old-ts (site-db-timestamp *site-db*)))
                          (write-lispm-line ms "UPDATE-BY LISPM")
                          (write-lispm-line ms "NAMESPACE LOCAL-SITE")
                          (write-lispm-line ms "CLASS HOST")
                          (write-lispm-line ms "NAME LOCAL-SITE|XL-C")
                          (write-lispm-line ms "SITE LOCAL-SITE")
                          (write-lispm-line ms "SYSTEM-TYPE LISPM")
                          (write-lispm-line ms "MACHINE-TYPE XL1200")
                          (write-lispm-line ms "ADDRESS CHAOS 405")
                          (stream-write-byte ms +lispm-cr+)
                          (stream-flush ms)
                          (let ((ts-line (read-lispm-line ms)))
                            (read-lispm-line ms) ; blank terminator
                            (check "NAMESPACE UPDATE-BY creates XL-C and bumps TIMESTAMP"
                                   (and ts-line
                                        (>= (length ts-line) 10)
                                        (string= (subseq ts-line 0 10) "TIMESTAMP ")
                                        (> (parse-integer (subseq ts-line 10)) old-ts)
                                        (not (null (find-ns-object *site-db* :host "XL-C")))))))

                        ;; Write-side DELETE (remove XL-C)
                        (write-lispm-line ms "UPDATE-BY LISPM")
                        (write-lispm-line ms "NAMESPACE LOCAL-SITE")
                        (write-lispm-line ms "CLASS HOST")
                        (write-lispm-line ms "DELETE LOCAL-SITE|XL-C")
                        (stream-write-byte ms +lispm-cr+)
                        (stream-flush ms)
                        (let ((del-line (read-lispm-line ms)))
                          (read-lispm-line ms) ; blank terminator
                          (check "NAMESPACE DELETE removes XL-C and returns TIMESTAMP"
                                 (and del-line
                                      (>= (length del-line) 10)
                                      (string= (subseq del-line 0 10) "TIMESTAMP ")
                                      (null (find-ns-object *site-db* :host "XL-C"))))))
                   (stream-close ms))))

             ;; TCP NAMESPACE v5 fallback
             (let ((ms (tcp-connect-medium (+ tcp-offset 261) :charset :lispm)))
               (unwind-protect
                    (progn
                      (write-lispm-line ms "PROTOCOL-VERSION 5")
                      (stream-write-byte ms +lispm-cr+)
                      (stream-flush ms)
                      (let ((v5-line (read-lispm-line ms)))
                        (read-lispm-line ms)
                        (read-lispm-line ms)
                        (check "NAMESPACE TCP 261 PROTOCOL-VERSION 5"
                               (string= v5-line "PROTOCOL-VERSION 5"))))
                 (stream-close ms)))

             ;; --- NFILE v2 (Chaos + aux data channel + virtual SYS.TRANSLATIONS + write/read/dir/jail) ---
             (let* ((conn (ncp-open-rfc (test-client-ncp cl-known) #o402 "NFILE" :timeout 2.0d0))
                    (ms (make-chaos-medium-stream conn :charset :binary :with-mark-p t))
                    (ctrl (make-token-stream :raw ms))
                    (aux-ts nil))
               (unwind-protect
                    (progn
                      ;; :LOGIN
                      (write-token-list ctrl '(:login "T1" "lispm" nil :user-version 2))
                      (let ((rep (read-token-list ctrl)))
                        (check "NFILE Chaos :LOGIN -> :SERVER-VERSION 2"
                               (and (eq (first rep) :login)
                                    (string= (second rep) "T1")
                                    (eql (getf (cddr rep) :server-version) 2))))

                      ;; :DATA-CONNECTION -> forward aux "NFD<n>"
                      (write-token-list ctrl '(:data-connection "T2" "I1" "O1"))
                      (let* ((rep (read-token-list ctrl))
                             (aux-contact (third rep)))
                        (check "NFILE Chaos :DATA-CONNECTION returns NFD<n>"
                               (and (eq (first rep) :data-connection)
                                    (stringp aux-contact)
                                    (search "NFD" aux-contact)))
                        (let* ((aconn (ncp-open-rfc (test-client-ncp cl-known) #o402 aux-contact :timeout 2.0d0))
                               (ams (make-chaos-medium-stream aconn :charset :binary :with-mark-p t)))
                          (setf aux-ts (make-token-stream :raw ams))))

                      ;; :OPEN :INPUT virtual SYS.TRANSLATIONS
                      (write-token-list ctrl '(:open "T3" "I1" "/sys/site/sys.translations" :input :default))
                      (let ((rep (read-token-list ctrl)))
                        (check "NFILE :OPEN :INPUT virtual /sys/site/sys.translations"
                               (and (eq (first rep) :open)
                                    (string= (second rep) "T3"))))
                      (let ((acc (make-array 64 :element-type '(unsigned-byte 8) :adjustable t :fill-pointer 0)))
                        (loop for chunk = (read-token-data-chunk aux-ts)
                              until (eq chunk :eof)
                              when (typep chunk '(simple-array (unsigned-byte 8) (*)))
                                do (loop for b across chunk do (vector-push-extend b acc)))
                        (let ((txt (lispm-bytes-to-string (copy-octets acc))))
                          (check "NFILE virtual SYS.TRANSLATIONS contains fs:set-logical-pathname-host"
                                 (not (null (search "fs:set-logical-pathname-host" txt))))))
                      (write-token-list ctrl '(:close "T4" "I1" nil))
                      (read-token-list ctrl)

                      ;; :OPEN :OUTPUT write + host verify + readback
                      (write-token-list ctrl '(:open "T5" "O1" "/hello.txt" :output :default))
                      (let ((rep (read-token-list ctrl)))
                        (check "NFILE :OPEN :OUTPUT /hello.txt"
                               (eq (first rep) :open)))
                      (write-token-data-chunk aux-ts (string-to-lispm-bytes (format nil "Line1~%Line2~%")) :flush nil)
                      (write-token-data-eof aux-ts :version 2 :flush t)
                      (write-token-list ctrl '(:close "T6" "O1" nil))
                      (read-token-list ctrl)
                      (check "NFILE wrote UTF-8/LF file to host :nfile-root"
                             (string= (read-file-string (format nil "~A/hello.txt" nfile-root))
                                      (format nil "Line1~%Line2~%")))

                      ;; :DIRECTORY
                      (write-token-list ctrl '(:directory "T7" "I1" "/" nil nil))
                      (let ((rep (read-token-list ctrl))
                            (dirlist (read-token-list aux-ts)))
                        (check "NFILE :DIRECTORY lists /hello.txt"
                               (and (eq (first rep) :directory)
                                    (some (lambda (e) (and (stringp (first e))
                                                           (string-equal (first e) "/hello.txt")))
                                          dirlist))))

                      ;; Path-jail escape rejection
                      (write-token-list ctrl '(:open "T8" nil "/../../etc/passwd" :probe :default))
                      (let ((rep (read-token-list ctrl)))
                        (check "NFILE path-jail rejects /../../etc/passwd with :ERROR"
                               (eq (first rep) :error))))
                 (when aux-ts (token-stream-close aux-ts))
                 (token-stream-close ctrl)))

             ;; NFILE TCP 59+offset
             (let* ((ms (tcp-connect-medium (+ tcp-offset 59) :with-mark-p t :charset :binary))
                    (ctrl (make-token-stream :raw ms))
                    (aux-ts nil))
               (unwind-protect
                    (progn
                      (write-token-list ctrl '(:login "T1" "lispm" nil :user-version 2))
                      (read-token-list ctrl)
                      (write-token-list ctrl '(:data-connection "T2" "I1" "O1"))
                      (let* ((rep (read-token-list ctrl))
                             (aux-id (third rep))
                             (parts (when (stringp aux-id)
                                      (mapcar #'parse-integer
                                              (split-sequence:split-sequence #\, aux-id))))
                             (aux-port (when (= (length parts) 6)
                                         (+ (ash (fifth parts) 8) (sixth parts)))))
                        (check "NFILE TCP :DATA-CONNECTION returns Genera h1,h2,h3,h4,p_hi,p_lo port string"
                               (and (eq (first rep) :data-connection)
                                    (stringp aux-id)
                                    (integerp aux-port)
                                    (plusp aux-port)))
                        (setf aux-ts (make-token-stream :raw (tcp-connect-medium aux-port :with-mark-p t :charset :binary))))
                      (write-token-list ctrl '(:open "T3" "I1" "/hello.txt" :input :default))
                      (read-token-list ctrl)
                      (let ((chunk (read-token-data-chunk aux-ts))
                            (eof (read-token-data-chunk aux-ts)))
                        (check "NFILE TCP reads /hello.txt + v2 :EOF"
                               (and (typep chunk '(simple-array (unsigned-byte 8) (*)))
                                    (eq eof :eof)
                                    (search "Line1" (lispm-bytes-to-string chunk))))))
                 (when aux-ts (token-stream-close aux-ts))
                 (token-stream-close ctrl)))

             ;; --- PRINTER-QUEUE + LGP ---
             (let* ((conn (ncp-open-rfc (test-client-ncp cl-known) #o402 "PRINTER-QUEUE" :timeout 2.0d0))
                    (ms (make-chaos-medium-stream conn :charset :binary :with-mark-p t))
                    (ctrl (make-token-stream :raw ms))
                    (aux-ts nil))
               (unwind-protect
                    (progn
                      (write-token-list ctrl '(:queue-create-entry "T1" (:printer "HOST-PS" :title "test-doc" :requestor-user-id "lispm")))
                      (let* ((rep1 (read-token-list ctrl))
                             (qid (third rep1)))
                        (write-token-list ctrl '(:queue-entry-create-data-channel "T2" "U1"))
                        (let* ((rep2 (read-token-list ctrl))
                               (aux-contact (third rep2))
                               (aconn (ncp-open-rfc (test-client-ncp cl-known) #o402 aux-contact :timeout 2.0d0)))
                          (setf aux-ts (make-token-stream :raw (make-chaos-medium-stream aconn :charset :binary :with-mark-p t))))
                        (write-token-list ctrl (list :queue-entry-set-data-channel-request "T3" "U1" qid))
                        (read-token-list ctrl)
                        (write-token-data-chunk aux-ts (string-to-ascii-bytes (format nil "%!PS-Adobe-3.0~%showpage~%")) :flush nil)
                        (write-token-data-eof aux-ts :version 2 :flush t)
                        (write-token-list ctrl '(:queue-entry-free-data-channel "T4" "U1"))
                        (read-token-list ctrl)
                        (write-token-list ctrl '(:queue-query "T5" "HOST-PS" nil nil))
                        (let* ((qrep (read-token-list ctrl))
                               (ps-files (list-dir-files spool-dir)))
                          (check "PRINTER-QUEUE spools PostScript job to .ps file and answers :queue-query"
                                 (and (eq (first qrep) :queue-query)
                                      (consp (third qrep))
                                      (stringp (first (third qrep)))
                                      (plusp (length ps-files))
                                      (some (lambda (p) (search "%!PS-Adobe-3.0" (read-file-string p)))
                                            ps-files))))))
                 (when aux-ts (token-stream-close aux-ts))
                 (token-stream-close ctrl)))

             ;; Legacy LGP
             (let* ((lgp-args (format nil "lgpdoc~CHOST-PS~Clispm" (code-char +lispm-lf+) (code-char +lispm-lf+)))
                    (conn (ncp-open-rfc (test-client-ncp cl-known) #o402 "LGP" :args lgp-args :timeout 2.0d0))
                    (ms (make-chaos-medium-stream conn :charset :binary)))
               (stream-write-bytes ms (string-to-ascii-bytes "%!PS LGP TEST"))
               (stream-send-eof ms)
               (stream-close ms)
               (sleep 0.1)
               (check "LGP legacy spooler writes .ps file"
                      (some (lambda (p) (search "%!PS LGP TEST" (read-file-string p)))
                            (list-dir-files spool-dir))))

             ;; --- RTAPE (SIMH .tap round-trip) ---
             (let* ((conn (ncp-open-rfc (test-client-ncp cl-known) #o402 "RTAPE" :timeout 2.0d0))
                    (ms (make-chaos-medium-stream conn :charset :binary))
                    (rs (make-record-stream :raw ms)))
               (unwind-protect
                    (progn
                      (record-stream-send-banner rs)
                      (record-stream-read-banner rs)
                      ;; LOGIN
                      (write-string-record rs 1 "lispm" :flush t)
                      (multiple-value-bind (op payload) (read-record rs)
                        (declare (ignore payload))
                        (check "RTAPE LOGIN -> LOGIN-RESPONSE (33)" (= op 33)))
                      ;; MOUNT
                      (write-string-record rs 2 (format nil "BOTH REEL1 0 4096 1600~%") :flush t)
                      ;; PROBE (uid=1)
                      (let ((uid-buf (make-octets 2)))
                        (write-u16-le uid-buf 0 1)
                        (write-record rs 3 uid-buf :flush t))
                      (multiple-value-bind (op payload) (read-record rs)
                        (check "RTAPE MOUNT + PROBE -> STATUS (36), mounted & bot-p"
                               (and (= op 36)
                                    (>= (length payload) 36)
                                    (= (read-u16-le payload 1) 1)
                                    (logbitp 1 (read-u16-le payload 34))   ; bot-p
                                    (logbitp 5 (read-u16-le payload 34))))) ; mounted
                      ;; WRITE 2 records + WRITE-EOF + REWIND + READ
                      (write-record rs 5 (string-to-ascii-bytes "TAPE-BLOCK-1") :flush t)
                      (write-record rs 5 (string-to-ascii-bytes "TAPE-BLOCK-2-ODD!") :flush t)
                      (write-record rs 12 (make-octets 0) :flush t) ; WRITE-EOF
                      (write-record rs 6 (make-octets 0) :flush t)  ; REWIND
                      (write-string-record rs 4 "" :flush t)        ; READ until EOF
                      (multiple-value-bind (op1 d1) (read-record rs)
                        (multiple-value-bind (op2 d2) (read-record rs)
                          (multiple-value-bind (op3 d3) (read-record rs)
                            (declare (ignore d3))
                            (check "RTAPE WRITE/EOF/REWIND/READ round-trips SIMH .tap records"
                                   (and (= op1 34) (string= (ascii-bytes-to-string d1) "TAPE-BLOCK-1")
                                        (= op2 34) (string= (ascii-bytes-to-string d2) "TAPE-BLOCK-2-ODD!")
                                        (= op3 35)))))) ; RTAPE-EOF-OP
                      (write-record rs 13 (make-octets 0) :flush t)) ; CLOSE
                 (record-stream-close rs)))

             ;; --- SMTP (TCP + dot-unstuffing + ZMail XCTM) ---
             (let ((ms (tcp-connect-medium (+ tcp-offset 25) :charset :ascii)))
               (unwind-protect
                    (progn
                      (let ((banner (read-ascii-line ms)))
                        (check "SMTP 220 banner" (and banner (search "220" banner))))
                      (write-ascii-line ms "HELO xl-a") (stream-flush ms)
                      (read-ascii-line ms)
                      (write-ascii-line ms "MAIL FROM:<lispm@xl-a>") (stream-flush ms)
                      (read-ascii-line ms)
                      (write-ascii-line ms "RCPT TO:<user@gns-srv>") (stream-flush ms)
                      (read-ascii-line ms)
                      (write-ascii-line ms "X-CHARACTER-TYPE-MAPPINGS ()") (stream-flush ms)
                      (let ((xctm-rep (read-ascii-line ms)))
                        (check "SMTP ZMail X-CHARACTER-TYPE-MAPPINGS -> 250 OK"
                               (and xctm-rep (search "250" xctm-rep))))
                      (write-ascii-line ms "DATA") (stream-flush ms)
                      (let ((drep (read-ascii-line ms)))
                        (check "SMTP DATA -> 354" (and drep (search "354" drep))))
                      (write-ascii-line ms "Subject: Hello Genera")
                      (write-ascii-line ms "")
                      (write-ascii-line ms "..dot-stuffed line")
                      (write-ascii-line ms ".")
                      (stream-flush ms)
                      (let ((ok-rep (read-ascii-line ms)))
                        (check "SMTP DATA end -> 250 OK" (and ok-rep (search "250" ok-rep))))
                      (write-ascii-line ms "QUIT") (stream-flush ms)
                      (read-ascii-line ms)
                      (let ((emls (list-dir-files mail-dir)))
                        (check "SMTP saves .eml with dot-unstuffed body"
                               (and (plusp (length emls))
                                    (some (lambda (p)
                                            (let ((txt (read-file-string p)))
                                              (and (search "Subject: Hello Genera" txt)
                                                   (search (format nil "~%.dot-stuffed line") txt))))
                                          emls)))))
                 (stream-close ms)))

             ;; --- EVAL (disabled by default, then enabled) ---
             (multiple-value-bind (pkt reason)
                 (ncp-send-simple-rfc (test-client-ncp cl-known) #o402 "EVAL" :timeout 2.0d0)
               (check "EVAL disabled by default -> CLS 'EVAL disabled'"
                      (and (null pkt)
                           (string= reason "EVAL disabled"))))

             (setf (server-config-allow-eval (site-db-server-config *site-db*)) t)
             (let* ((conn (ncp-open-rfc (test-client-ncp cl-known) #o402 "EVAL" :timeout 2.0d0))
                    (ms (make-chaos-medium-stream conn :charset :lispm)))
               (unwind-protect
                    (progn
                      (write-lispm-line ms "(+ 1 2)")
                      (stream-flush ms)
                      (let ((r1 (read-lispm-line ms)))
                        (write-lispm-line ms "(values 10 20)")
                        (stream-flush ms)
                        (let ((r2 (read-lispm-line ms)))
                          (write-lispm-line ms "QUIT")
                          (stream-flush ms)
                          (check "EVAL enabled evaluates (+ 1 2) -> (3) and (values 10 20) -> (10 20)"
                                 (and (string= r1 "(3)")
                                      (string= r2 "(10 20)"))))))
                 (stream-close ms))))
        (close-loopback-chaos-client cl-known)
        (close-loopback-chaos-client cl-unknown)
        (stop-server server)))))

;;; ---------------------------------------------------------------------------
;;; Main Runner
;;; ---------------------------------------------------------------------------

(run-unit-tests)
(run-integration-tests)

(format t "~%=== Summary: ~D passed, ~D failed ===~%" *tests-passed* *tests-failed*)
(when (plusp *tests-failed*)
  (format t "Failures:~%~{  - ~A~%~}" (nreverse *failures*))
  (exit-process 1))
(exit-process 0)
