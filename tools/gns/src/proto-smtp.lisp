;;;; SPDX-License-Identifier: MIT
;;;; SMTP Mail Capture Server (Chaos "SMTP" + TCP 25/offset, RFC 821 + ZMail extensions).
;;;; Saves each received message as a timestamped .eml file under :mail-dir.
;;;;
;;;; Reference: genera-original/sys.sct/zmail/smtp.lisp

(in-package #:gns.services)

(defvar *smtp-msg-lock* (make-lock "gns-smtp-msg"))
(defvar *smtp-msg-counter* 0)

(defun %next-smtp-msg-id ()
  (with-lock (*smtp-msg-lock*)
    (incf *smtp-msg-counter*)))

(defun %save-smtp-message (mail-dir claimed-host sender recipients body-lines)
  (let* ((dir-clean (string-right-trim "/" (namestring (truename (ensure-directory mail-dir)))))
         (id (%next-smtp-msg-id))
         (ts (universal-time-now))
         (path (format nil "~A/~D-~4,'0D.eml" dir-clean ts id)))
    (with-open-file (out path :direction :output
                              :if-exists :supersede
                              :if-does-not-exist :create
                              :external-format :utf-8)
      (format out "X-GNS-Helo: ~A~%" (or claimed-host "unknown"))
      (format out "X-GNS-Mail-From: ~A~%" (or sender ""))
      (dolist (rcpt recipients)
        (format out "X-GNS-Rcpt-To: ~A~%" rcpt))
      (dolist (line body-lines)
        (write-string line out)
        (terpri out)))
    (gns-log "SMTP captured message (~D lines) -> ~A" (length body-lines) path)
    path))

(defun %smtp-reply (stream code fmt &rest args)
  (let ((msg (apply #'format nil fmt args)))
    (write-ascii-line stream (format nil "~3,'0D ~A" code msg) :crlf t)
    (stream-flush stream)))

(define-service :smtp
  (:contact "SMTP" :tcp-port 25)
  (:medium :byte-stream :charset :ascii)
  (stream request)
  (let* ((db (%server-db request))
         (cfg (%server-cfg request))
         (mail-dir (or (server-config-mail-dir cfg) "./mail"))
         (host-name (or (get-server-host-name db) "GNS-SRV"))
         (claimed-host nil)
         (sender nil)
         (recipients nil)
         (in-tx nil))
    (ensure-directory mail-dir)
    (%smtp-reply stream 220 "~A GNS SMTP service ready." host-name)
    (loop for line = (read-ascii-line stream)
          while line
          do (let* ((trimmed (string-trim '(#\Space #\Tab #\Return #\Newline) line))
                    (sp (position #\Space trimmed))
                    (cmd (string-upcase (if sp (subseq trimmed 0 sp) trimmed)))
                    (arg (if sp (string-trim '(#\Space #\Tab) (subseq trimmed (1+ sp))) "")))
               (cond
                 ((or (string= cmd "HELO") (string= cmd "EHLO"))
                  (if (zerop (length arg))
                      (%smtp-reply stream 501 "A host name must be supplied.")
                      (progn
                        (setf claimed-host arg)
                        (%smtp-reply stream 250 "~A" host-name))))

                 ((string= cmd "MAIL")
                  (setf in-tx t
                        sender arg
                        recipients nil)
                  (%smtp-reply stream 250 "OK"))

                 ((string= cmd "RCPT")
                  (if (not in-tx)
                      (%smtp-reply stream 503 "No transaction in progress.")
                      (progn
                        (push arg recipients)
                        (%smtp-reply stream 250 "OK"))))

                 ((string= cmd "DATA")
                  (cond
                    ((not in-tx)
                     (%smtp-reply stream 503 "No transaction in progress."))
                    ((null recipients)
                     (%smtp-reply stream 503 "No recipients specified."))
                    (t
                     (%smtp-reply stream 354 "Message: (end with .)")
                     (let ((body nil))
                       (loop for dline = (read-ascii-line stream)
                             while dline
                             do (cond
                                  ((string= dline ".")
                                   (return))
                                  ((and (>= (length dline) 2)
                                        (char= (char dline 0) #\.)
                                        (char= (char dline 1) #\.))
                                   ;; RFC 821 dot-unstuffing
                                   (push (subseq dline 1) body))
                                  (t
                                   (push dline body))))
                       (%save-smtp-message mail-dir claimed-host sender
                                           (nreverse recipients) (nreverse body))
                       (setf in-tx nil sender nil recipients nil)
                       (%smtp-reply stream 250 "OK")))))

                 ((or (string= cmd "XCTM") (string= cmd "X-CHARACTER-TYPE-MAPPINGS"))
                  (%smtp-reply stream 250 "OK"))

                 ((string= cmd "RSET")
                  (setf in-tx nil sender nil recipients nil)
                  (%smtp-reply stream 250 "OK"))

                 ((string= cmd "NOOP")
                  (%smtp-reply stream 250 "OK"))

                 ((string= cmd "QUIT")
                  (%smtp-reply stream 221 "Goodbye.")
                  (return))

                 (t
                  (%smtp-reply stream 500 "Unknown command ~A." cmd)))))))
