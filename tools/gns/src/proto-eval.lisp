;;;; SPDX-License-Identifier: MIT
;;;; Opt-in Remote EVAL Server (Chaos "EVAL").
;;;; Disabled by default (:allow-eval nil -> rejects with CLS "EVAL disabled").
;;;; When enabled, accepts RFC and runs READ -> PRINT (MULTIPLE-VALUE-LIST (EVAL form))
;;;; until QUIT or EOF.
;;;;
;;;; Reference: genera-original/sys.sct/network/protocols.lisp:780-817

(in-package #:gns.services)

(defun %eval-read-form-from-stream (ms)
  "Read one Lisp form string from MEDIUM-STREAM MS (line-oriented, collecting balanced parens)."
  (let ((buf (make-array 64 :element-type 'character :adjustable t :fill-pointer 0))
        (depth 0)
        (in-string nil)
        (escape nil)
        (started nil))
    (loop
      (let ((line (read-lispm-line ms)))
        (when (null line)
          (return (if started (coerce buf 'string) nil)))
        (let ((trimmed (string-trim '(#\Space #\Tab) line)))
          (when (or started (plusp (length trimmed)))
            (setf started t)
            (when (plusp (length buf))
              (vector-push-extend #\Newline buf))
            (loop for ch across line
                  do (vector-push-extend ch buf)
                     (cond
                       (escape (setf escape nil))
                       ((char= ch #\\) (setf escape t))
                       ((char= ch #\") (setf in-string (not in-string)))
                       ((not in-string)
                        (cond
                          ((char= ch #\() (incf depth))
                          ((char= ch #\)) (decf depth))))))
            (when (and (not in-string) (<= depth 0))
              (return (coerce buf 'string)))))))))

(define-service :eval
  (:contact "EVAL")
  ;; Use :chaos-simple so %dispatch-chaos-service does NOT auto-accept RFC before we check :allow-eval!
  (:medium :chaos-simple :charset :lispm)
  (request)
  (let* ((cfg (%server-cfg request))
         (srv (or (request-server request) *current-server*))
         (conn (request-raw request)))
    (cond
      ((request-brd-p request)
       (datagram-reject request))
      ((not (server-config-allow-eval cfg))
       (gns-log "EVAL request from ~S rejected (allow-eval is NIL)" (request-remote-addr request))
       (datagram-reject request "EVAL disabled"))
      (t
       (gns-log "EVAL session accepted from ~S" (request-remote-addr request))
       (conn-accept conn)
       (let ((ms (make-chaos-medium-stream conn :charset :lispm :server srv)))
         (unwind-protect
              (let ((*package* (find-package :cl-user)))
                (loop for text = (%eval-read-form-from-stream ms)
                      while text
                      do (let ((form (handler-case
                                         (read-from-string text)
                                       (error (e)
                                         (write-lispm-line ms (format nil "READ-ERROR: ~A" e))
                                         (stream-flush ms)
                                         :eval-read-error))))
                           (cond
                             ((eq form :eval-read-error) nil)
                             ((and (symbolp form) (string-equal (symbol-name form) "QUIT"))
                              (return))
                             (t
                              (let ((out-str
                                      (handler-case
                                          (prin1-to-string (multiple-value-list (eval form)))
                                        (error (e)
                                          (format nil "ERROR: ~A" e)))))
                                (write-lispm-line ms out-str)
                                (stream-flush ms)))))))
           (ignore-errors (stream-send-eof ms))
           (stream-close ms)))))))
