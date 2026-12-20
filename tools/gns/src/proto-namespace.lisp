;;;; SPDX-License-Identifier: MIT
;;;; NAMESPACE-TIMESTAMP (Chaos RFC/BRD + UDP 261) and
;;;; NAMESPACE Protocol v6 / v5 (Chaos "NAMESPACE" + TCP 261, LispM 0x8D line endings).
;;;;
;;;; Reference: docs/chaosnet-protocols-and-site-bootstrap.md §4.3, §4.4

(in-package #:gns.services)

;;; ---------------------------------------------------------------------------
;;; NAMESPACE-TIMESTAMP (Chaos RFC/BRD + UDP 261)
;;; ---------------------------------------------------------------------------

(define-service :namespace-timestamp
  (:contact "NAMESPACE-TIMESTAMP" :udp-port 261)
  (:medium :datagram :charset :ascii)
  (request)
  (let* ((db (%server-db request))
         (ns-arg (string-trim '(#\Space #\Tab #\Return #\Newline)
                              (or (request-args request) "")))
         (ns-name (if (plusp (length ns-arg))
                      (string-upcase ns-arg)
                      (default-namespace-name db)))
         (ns-obj (and ns-name (find-ns-object db :namespace ns-name))))
    (cond
      (ns-obj
       (let ((ts-str (format nil "~D" (site-db-timestamp db))))
         (gns-log "NAMESPACE-TIMESTAMP ~A -> ~A" ns-name ts-str)
         (datagram-reply request (string-to-ascii-bytes ts-str))))
      (t
       (gns-log "NAMESPACE-TIMESTAMP ~A -> :UNLOADED" ns-name)
       (datagram-reply request (string-to-ascii-bytes ":UNLOADED"))))))

;;; ---------------------------------------------------------------------------
;;; NAMESPACE Protocol v6 / v5 (Chaos "NAMESPACE" + TCP 261)
;;; ---------------------------------------------------------------------------

(defun %ns-read-record (stream)
  "Read a NAMESPACE record (one or more non-empty lines terminated by a blank line).
Returns a list of non-empty line strings, or NIL on EOF."
  (let ((lines nil))
    (loop
      (let ((line (read-lispm-line stream)))
        (cond
          ((null line)
           (return (nreverse lines)))
          ((zerop (length line))
           (when lines
             (return (nreverse lines))))
          (t
           (push line lines)))))))

(defun %ns-send-error (stream msg)
  (write-lispm-line stream (format nil "ERROR ~A" (format-ns-record-string msg :quote-p t)))
  (stream-write-byte stream +lispm-cr+)
  (stream-write-byte stream +lispm-cr+)
  (stream-flush stream))

(defun %ns-parse-class (str)
  (when str
    (intern (string-upcase str) :keyword)))

(defun %ns-handle-record (stream db record version-box)
  "Process a single NAMESPACE command record. VERSION-BOX is a 1-element list holding protocol version."
  (let ((kv-list nil))
    (dolist (line record)
      (let ((toks (parse-ns-record-tokens line :comments-p t)))
        (when toks
          (push (cons (intern (string-upcase (first toks)) :keyword) (rest toks))
                kv-list))))
    (setf kv-list (nreverse kv-list))
    (when (null kv-list)
      (return-from %ns-handle-record nil))
    (let* ((first-key (caar kv-list))
           (ns-pair (assoc :namespace kv-list))
           (ns-name (if ns-pair (second ns-pair) (default-namespace-name db)))
           (inc-pair (assoc :incremental kv-list))
           (class-pair (assoc :class kv-list))
           (complete-pair (assoc :complete kv-list))
           (ts-pair (assoc :timestamp kv-list))
           (names-only-pair (assoc :names-only kv-list))
           (ver (car version-box)))
      (cond
        ;; 1. PROTOCOL-VERSION <n>
        ((eq first-key :protocol-version)
         (let ((req-ver (ignore-errors (parse-integer (or (second (first kv-list)) "6")))))
           (cond
             ((and req-ver (<= 1 req-ver 6))
              (setf (car version-box) req-ver)
              (gns-log "NAMESPACE PROTOCOL-VERSION -> ~D" req-ver)
              ;; Reply: PROTOCOL-VERSION <n>\r\r\r
              (write-lispm-line stream (format nil "PROTOCOL-VERSION ~D" req-ver))
              (stream-write-byte stream +lispm-cr+)
              (stream-write-byte stream +lispm-cr+)
              (stream-flush stream))
             (t
              (%ns-send-error stream (format nil "Unsupported protocol version ~A"
                                             (second (first kv-list))))))))

        ;; 2. INCREMENTAL COMPLETE / BRIEF / FULL
        (inc-pair
         (let ((mode (string-upcase (or (second inc-pair) "")))
               (cur-ts (site-db-timestamp db)))
           (cond
             ((string= mode "COMPLETE")
              (gns-log "NAMESPACE INCREMENTAL COMPLETE ~A (v~D)" ns-name ver)
              (let ((dump (serialize-complete-dump db ns-name :version ver)))
                (write-lispm-string stream dump)
                (stream-flush stream)))
             ((string= mode "BRIEF")
              (let ((client-ts (and ts-pair (ignore-errors (parse-integer (second ts-pair))))))
                (if (and client-ts (= client-ts cur-ts))
                    (progn
                      (write-lispm-line stream "CURRENT")
                      (stream-write-byte stream +lispm-cr+)
                      (stream-write-byte stream +lispm-cr+)
                      (stream-flush stream))
                    (progn
                      (write-lispm-line stream (format nil "TOO-OLD ~D" cur-ts))
                      (stream-write-byte stream +lispm-cr+)
                      (stream-write-byte stream +lispm-cr+)
                      (stream-flush stream)))))
             ((string= mode "FULL")
              (let ((client-ts (and ts-pair (ignore-errors (parse-integer (second ts-pair))))))
                (if (and client-ts (= client-ts cur-ts))
                    (progn
                      (write-lispm-line stream (format nil "TIMESTAMP ~D" cur-ts))
                      (stream-write-byte stream +lispm-cr+)
                      (stream-write-byte stream +lispm-cr+)
                      (stream-flush stream))
                    (let ((dump (serialize-complete-dump db ns-name :version ver)))
                      (write-lispm-string stream dump)
                      (stream-flush stream)))))
             (t
              (%ns-send-error stream (format nil "Unknown INCREMENTAL mode ~A" mode))))))

        ;; 3. COMPLETE <prefix>
        (complete-pair
         (let* ((cls (%ns-parse-class (second class-pair)))
                (prefix (or (second complete-pair) ""))
                (names (if cls
                           (complete-ns-names db ns-name cls prefix)
                           nil)))
           (gns-log "NAMESPACE COMPLETE ~A ~S ~S -> ~D matches" ns-name cls prefix (length names))
           (dolist (n names)
             (write-lispm-line stream n))
           (stream-write-byte stream +lispm-cr+)
           (stream-flush stream)))

        ;; 4. QUERY (CLASS <class> [NAMES-ONLY YES] [attr val ...])
        (class-pair
         (let* ((cls (%ns-parse-class (second class-pair)))
                (names-only (and names-only-pair
                                 (string-equal (or (second names-only-pair) "") "YES")))
                (filters (remove-if (lambda (p)
                                      (member (car p) '(:namespace :class :names-only :timestamp)))
                                    kv-list))
                (matches (query-ns-objects db ns-name cls :filters filters)))
           (gns-log "NAMESPACE QUERY ~A ~S filters=~S names-only=~S -> ~D matches"
                    ns-name cls filters names-only (length matches))
           (cond
             ((null matches)
              ;; Empty result: single 0x8D
              (stream-write-byte stream +lispm-cr+)
              (stream-flush stream))
             (names-only
              (dolist (o matches)
                (write-lispm-line stream (ns-object-name o)))
              (stream-write-byte stream +lispm-cr+)
              (stream-flush stream))
             (t
              (dolist (o matches)
                (write-lispm-string stream (serialize-ns-object o :version ver)))
              (stream-write-byte stream +lispm-cr+)
              (stream-flush stream)))))

        (t
         (%ns-send-error stream (format nil "Unrecognized NAMESPACE command ~A" first-key)))))))

(define-service :namespace
  (:contact "NAMESPACE" :tcp-port 261)
  (:medium :byte-stream :charset :lispm)
  (stream request)
  (let ((db (%server-db request))
        (version-box (list 6)))
    (loop for record = (%ns-read-record stream)
          while record
          do (%ns-handle-record stream db record version-box))))
