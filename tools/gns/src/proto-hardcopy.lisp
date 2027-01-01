;;;; SPDX-License-Identifier: MIT
;;;; Hardcopy Spooler Protocols:
;;;;   1. PRINTER-QUEUE (Chaos "PRINTER-QUEUE" + TCP 263, :token-list-stream + aux data channel)
;;;;   2. Legacy LGP / LGP-QUEUE / LGP-STATUS (Chaos "LGP" / "LGP-QUEUE" / "LGP-STATUS")
;;;;
;;;; Captures raw PostScript/text jobs to <spool-dir>/<timestamp>-<user>-<job>.ps
;;;; with optional :post-print-hook.
;;;;
;;;; Reference: genera-original/sys.sct/hardcopy/printer-queue-user.lisp
;;;;            genera-original/sys.sct/hardcopy/lgp-user.lisp

(in-package #:gns.services)

;;; ---------------------------------------------------------------------------
;;; Spool Queue State & Helpers
;;; ---------------------------------------------------------------------------

(defstruct print-job
  (qid "" :type string)
  (printer "HOST-PS" :type string)
  (user "lispm" :type string)
  (title "unnamed" :type string)
  (copies 1 :type fixnum)
  (state :being-initialized)
  (queue-entry-time (universal-time-now) :type integer)
  (spool-file nil))

(defvar *print-jobs-lock* (make-lock "gns-print-jobs"))
(defvar *print-jobs* nil)
(defvar *print-job-counter* 0)

(defun %sanitize-filename-token (s)
  (let* ((raw (if (and (stringp s) (plusp (length s))) s "job"))
         (clean (map 'string
                     (lambda (ch)
                       (if (or (alphanumericp ch) (char= ch #\-) (char= ch #\_))
                           ch
                           #\_))
                     raw)))
    (subseq clean 0 (min (length clean) 40))))

(defun %next-print-qid ()
  (with-lock (*print-jobs-lock*)
    (incf *print-job-counter*)
    (format nil "Q~D" *print-job-counter*)))

(defun %spool-file-path (spool-dir user job-id)
  (ensure-directory spool-dir)
  (let ((dir-clean (string-right-trim "/" (namestring (truename (ensure-directory spool-dir))))))
    (format nil "~A/~D-~A-~A.ps"
            dir-clean
            (universal-time-now)
            (%sanitize-filename-token user)
            (%sanitize-filename-token job-id))))

(defun %run-post-print-hook (hook path)
  (when hook
    (handler-case
        (cond
          ((functionp hook) (funcall hook path))
          ((symbolp hook) (funcall (symbol-function hook) path))
          ((stringp hook)
           #+sbcl (sb-ext:run-program "/bin/sh" (list "-c" (format nil "~A ~S" hook path))
                                      :search t :output nil :error nil)
           #-sbcl (declare (ignore path))))
      (error (e)
        (gns-log "Post-print hook error on ~A: ~A" path e)))))

(defun %write-spool-job (spool-dir user job-id octets post-print-hook)
  (let ((path (%spool-file-path spool-dir user job-id)))
    (with-open-file (out path :direction :output
                              :if-exists :supersede
                              :if-does-not-exist :create
                              :element-type '(unsigned-byte 8))
      (write-sequence octets out))
    (gns-log "Hardcopy spooled ~D bytes -> ~A" (length octets) path)
    (%run-post-print-hook post-print-hook path)
    path))

;;; ---------------------------------------------------------------------------
;;; PRINTER-QUEUE (Chaos "PRINTER-QUEUE" + TCP 263)
;;; ---------------------------------------------------------------------------

(defstruct pq-data-channel
  (handle "" :type string)
  (link nil) ; nfile-aux-link reused for aux accept synchronization
  (qid nil)
  (done-p t)
  (lock (make-lock "pq-dc"))
  (cv (make-condvar "pq-dc-cv")))

(defun %pq-wait-done (dc &key (timeout 30.0d0))
  (let ((deadline (+ (monotonic-seconds) timeout)))
    (with-lock ((pq-data-channel-lock dc))
      (loop
        (when (pq-data-channel-done-p dc) (return t))
        (let ((rem (- deadline (monotonic-seconds))))
          (when (<= rem 0.0d0) (return nil))
          (condvar-wait (pq-data-channel-cv dc) (pq-data-channel-lock dc) :timeout rem))))))

(defun %pq-wait-aux (dc &key (timeout 15.0d0))
  (let ((link (pq-data-channel-link dc))
        (deadline (+ (monotonic-seconds) timeout)))
    (with-lock ((nfile-aux-link-lock link))
      (loop
        (when (nfile-aux-link-ready-p link)
          (if (nfile-aux-link-error link)
              (error "PRINTER-QUEUE aux error: ~A" (nfile-aux-link-error link))
              (return (nfile-aux-link-stream link))))
        (let ((rem (- deadline (monotonic-seconds))))
          (when (<= rem 0.0d0)
            (error "Timed out waiting for PRINTER-QUEUE aux channel ~A"
                   (pq-data-channel-handle dc)))
          (condvar-wait (nfile-aux-link-cv link) (nfile-aux-link-lock link) :timeout rem))))))

(define-service :printer-queue
  (:contact "PRINTER-QUEUE" :tcp-port 263)
  (:medium :token-list-stream :charset :binary)
  (stream request)
  (let* ((cfg (%server-cfg request))
         (spool-dir (or (server-config-spool-dir cfg) "./spool"))
         (hook (server-config-post-print-hook cfg))
         (channels (make-hash-table :test #'equal))
         (jobs (make-hash-table :test #'equal))
         (ctrl-lock (make-lock "pq-ctrl")))
    (ensure-directory spool-dir)
    (labels ((reply (cmd tid &rest args)
               (with-lock (ctrl-lock)
                 (write-token-list stream (list* cmd tid args) :flush t)))
             (reply-error (tid code msg)
               (with-lock (ctrl-lock)
                 (write-token-list stream (list :error tid code nil msg) :flush t))))
      (unwind-protect
           (loop for form = (handler-case (read-token-list stream)
                              (error () :eof))
                 until (eq form :eof)
                 do (cond
                      ((eq form :mark)
                       (let ((resync (ignore-errors (read-token-list stream))))
                         (when (and resync (not (member resync '(:eof :mark))))
                           (unless (equal resync "USER-RESYNC-DUMMY")
                             (token-stream-send-mark stream)
                             (write-token-list stream (if (listp resync) resync (list resync))
                                               :flush t)))))
                      ((consp form)
                       (let ((cmd (first form))
                             (tid (second form))
                             (args (cddr form)))
                         (handler-case
                             (case cmd
                               (:queue-create-entry
                                (let* ((params (first args))
                                       (qid (%next-print-qid))
                                       (printer (or (and (listp params) (getf params :printer)) "HOST-PS"))
                                       (user (or (and (listp params) (getf params :requestor-user-id))
                                                 (and (listp params) (getf params :recipient))
                                                 "lispm"))
                                       (title (or (and (listp params) (getf params :title)) qid))
                                       (copies (or (and (listp params) (getf params :copies)) 1))
                                       (job (make-print-job :qid qid
                                                            :printer (princ-to-string printer)
                                                            :user (princ-to-string user)
                                                            :title (princ-to-string title)
                                                            :copies (if (integerp copies) copies 1)
                                                            :state :being-initialized)))
                                  (setf (gethash qid jobs) job)
                                  (with-lock (*print-jobs-lock*)
                                    (push job *print-jobs*))
                                  (gns-log "PRINTER-QUEUE :queue-create-entry -> ~A (~A)" qid title)
                                  (reply :queue-create-entry tid qid)))

                               (:queue-entry-create-data-channel
                                (let ((handle (first args)))
                                  (multiple-value-bind (accept-fn identifier)
                                      (start-open-auxiliary-stream (token-stream-raw stream)
                                                                   :prefix "PQD"
                                                                   :medium :token-list-stream
                                                                   :charset :binary)
                                    (let* ((link (make-nfile-aux-link))
                                           (dc (make-pq-data-channel :handle handle :link link)))
                                      (setf (gethash handle channels) dc)
                                      (spawn-thread (format nil "pq-aux-~A" identifier)
                                                    (lambda ()
                                                      (handler-case
                                                          (let ((aux-ts (funcall accept-fn)))
                                                            (with-lock ((nfile-aux-link-lock link))
                                                              (setf (nfile-aux-link-stream link) aux-ts
                                                                    (nfile-aux-link-ready-p link) t)
                                                              (condvar-notify-all (nfile-aux-link-cv link))))
                                                        (error (e)
                                                          (with-lock ((nfile-aux-link-lock link))
                                                            (setf (nfile-aux-link-error link) (princ-to-string e)
                                                                  (nfile-aux-link-ready-p link) t)
                                                            (condvar-notify-all (nfile-aux-link-cv link)))))))
                                      (reply :queue-entry-create-data-channel tid identifier)))))

                               (:queue-entry-set-data-channel-request
                                (let* ((handle (first args))
                                       (qid (second args))
                                       (dc (gethash handle channels))
                                       (job (gethash qid jobs)))
                                  (cond
                                    ((null dc)
                                     (reply-error tid "NSD" (format nil "No data channel ~A" handle)))
                                    ((null job)
                                     (reply-error tid "ENF" (format nil "No queue entry ~A" qid)))
                                    (t
                                     (setf (pq-data-channel-qid dc) qid
                                           (pq-data-channel-done-p dc) nil
                                           (print-job-state job) :data-being-received)
                                     (reply :queue-entry-set-data-channel-request tid)
                                     (spawn-thread (format nil "pq-recv-~A" qid)
                                                   (lambda ()
                                                     (unwind-protect
                                                          (handler-case
                                                              (let ((aux-ts (%pq-wait-aux dc))
                                                                    (acc (make-array 256
                                                                                     :element-type '(unsigned-byte 8)
                                                                                     :adjustable t
                                                                                     :fill-pointer 0)))
                                                                (loop for chunk = (read-token-data-chunk aux-ts)
                                                                      until (eq chunk :eof)
                                                                      when (typep chunk '(simple-array (unsigned-byte 8) (*)))
                                                                        do (loop for b across chunk
                                                                                 do (vector-push-extend b acc)))
                                                                (let ((path (%write-spool-job
                                                                             spool-dir
                                                                             (print-job-user job)
                                                                             (print-job-qid job)
                                                                             (copy-octets acc)
                                                                             hook)))
                                                                  (setf (print-job-spool-file job) path
                                                                        (print-job-state job) :waiting-to-be-printed)))
                                                            (error (e)
                                                              (gns-log "PRINTER-QUEUE data recv error: ~A" e)))
                                                       (with-lock ((pq-data-channel-lock dc))
                                                         (setf (pq-data-channel-done-p dc) t)
                                                         (condvar-notify-all (pq-data-channel-cv dc))))))))))

                               (:queue-entry-free-data-channel
                                (let* ((handle (first args))
                                       (dc (gethash handle channels)))
                                  (when dc
                                    (%pq-wait-done dc))
                                  (reply :queue-entry-free-data-channel tid)))

                               (:queue-entry-resynchronize-data-channel
                                (reply :queue-entry-resynchronize-data-channel tid))

                               (:queue-delete-entry
                                (let ((qid (first args)))
                                  (remhash qid jobs)
                                  (with-lock (*print-jobs-lock*)
                                    (setf *print-jobs*
                                          (remove qid *print-jobs*
                                                  :key #'print-job-qid
                                                  :test #'string-equal)))
                                  (gns-log "PRINTER-QUEUE :queue-delete-entry -> ~A" qid)
                                  (reply :queue-delete-entry tid)))

                               (:queue-query
                                (let* ((printer (first args))
                                       (matching (with-lock (*print-jobs-lock*)
                                                   (remove-if-not
                                                    (lambda (j)
                                                      (or (null printer)
                                                          (zerop (length (princ-to-string printer)))
                                                          (search (string-upcase (print-job-printer j))
                                                                  (string-upcase (princ-to-string printer)))
                                                          (search (string-upcase (princ-to-string printer))
                                                                  (string-upcase (print-job-printer j)))))
                                                    *print-jobs*)))
                                       (summary (format nil "GNS Spooler (~D job~:P)" (length matching)))
                                       (descs (cons (list summary)
                                                    (mapcar (lambda (j)
                                                              (list (print-job-qid j)
                                                                    :qid (print-job-qid j)
                                                                    :printer (print-job-printer j)
                                                                    :recipient (print-job-user j)
                                                                    :title (print-job-title j)
                                                                    :copies (print-job-copies j)
                                                                    :state (print-job-state j)
                                                                    :queue-entry-time (print-job-queue-entry-time j)))
                                                            matching))))
                                  (apply #'reply :queue-query tid descs)))

                               (otherwise
                                (reply-error tid "UCM" (format nil "Unknown command ~S" cmd))))
                           (error (e)
                             (reply-error tid "MSC" (princ-to-string e))))))))
        (maphash (lambda (k dc)
                   (declare (ignore k))
                   (let ((link (pq-data-channel-link dc)))
                     (when (and link (nfile-aux-link-stream link))
                       (ignore-errors (token-stream-close (nfile-aux-link-stream link))))))
                 channels)))))

;;; ---------------------------------------------------------------------------
;;; Legacy LGP / LGP-QUEUE / LGP-STATUS (Chaos)
;;; ---------------------------------------------------------------------------

(defun %parse-lgp-contact-args (args)
  "Parse LGP RFC args delimited by LispM #\\Line (0x8A) or LF (0x0A).
Fields per lgp-user.lisp:80-91: title, printer, user-id, recipient, cdate, ..., copies."
  (let* ((s (or args ""))
         (parts (split-sequence:split-sequence-if
                 (lambda (ch)
                   (or (= (char-code ch) +lispm-lf+)
                       (= (char-code ch) 10)))
                 s)))
    (values (or (first parts) "lgp")
            (or (second parts) "HOST-PS")
            (or (third parts) "lispm"))))

(define-service :lgp
  (:contact "LGP")
  (:medium :byte-stream :charset :binary)
  (stream request)
  (let* ((cfg (%server-cfg request))
         (spool-dir (or (server-config-spool-dir cfg) "./spool"))
         (hook (server-config-post-print-hook cfg)))
    (multiple-value-bind (title printer user)
        (%parse-lgp-contact-args (request-args request))
      (let ((acc (make-array 256 :element-type '(unsigned-byte 8)
                                 :adjustable t :fill-pointer 0)))
        (loop for b = (stream-read-byte stream nil :eof)
              until (eq b :eof)
              do (vector-push-extend b acc))
        (let* ((qid (%next-print-qid))
               (path (%write-spool-job spool-dir user
                                       (if (plusp (length title)) title qid)
                                       (copy-octets acc)
                                       hook))
               (job (make-print-job :qid qid
                                    :printer printer
                                    :user user
                                    :title title
                                    :state :waiting-to-be-printed
                                    :spool-file path)))
          (with-lock (*print-jobs-lock*)
            (push job *print-jobs*)))))))

(define-service :lgp-queue
  (:contact "LGP-QUEUE")
  (:medium :byte-stream :charset :lispm)
  (stream request)
  (declare (ignore request))
  (let ((jobs (with-lock (*print-jobs-lock*) (copy-list *print-jobs*))))
    (write-lispm-line stream (format nil "GNS LGP Queue (~D job~:P)" (length jobs)))
    (dolist (j jobs)
      (write-lispm-line stream (format nil "  ~A  ~A  ~A  ~A"
                                       (print-job-qid j)
                                       (print-job-user j)
                                       (print-job-title j)
                                       (print-job-state j))))
    (stream-flush stream)
    (stream-send-eof stream)))

(define-service :lgp-status
  (:contact "LGP-STATUS")
  (:medium :chaos-simple :charset :lispm)
  (request)
  (let ((count (with-lock (*print-jobs-lock*) (length *print-jobs*))))
    (datagram-reply request
                    (string-to-lispm-bytes
                     (format nil "Printer ready (~D queued)~%" count)))))
