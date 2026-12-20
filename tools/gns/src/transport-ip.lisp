;;;; SPDX-License-Identifier: MIT
;;;; Portable usocket TCP and UDP listeners for Genera IP services.

(in-package #:gns.medium)

(defstruct ip-tcp-endpoint
  (service-name nil)
  (logical-port 0 :type fixnum)
  (bound-port 0 :type fixnum)
  (socket nil)
  (handler nil) ; (lambda (client-usocket remote-host remote-port) ...)
  (thread nil))

(defstruct ip-udp-endpoint
  (service-name nil)
  (logical-port 0 :type fixnum)
  (bound-port 0 :type fixnum)
  (socket nil)
  (handler nil) ; (lambda (buf len remote-host remote-port reply-fn) ...)
  (thread nil))

(defstruct (ip-transport (:conc-name ip-transport-))
  (host "0.0.0.0" :type string)
  (tcp-offset 0 :type fixnum)
  (udp-offset 0 :type fixnum)
  (tcp-endpoints (make-hash-table :test #'eq)) ; service-name -> ip-tcp-endpoint
  (udp-endpoints (make-hash-table :test #'eq)) ; service-name -> ip-udp-endpoint
  (running nil)
  (lock (make-lock "ip-transport")))

(defun ip-transport-tcp-port (ip service-name)
  "Return the actual bound TCP port for SERVICE-NAME, or NIL."
  (with-lock ((ip-transport-lock ip))
    (let ((ep (gethash service-name (ip-transport-tcp-endpoints ip))))
      (when ep (ip-tcp-endpoint-bound-port ep)))))

(defun ip-transport-udp-port (ip service-name)
  "Return the actual bound UDP port for SERVICE-NAME, or NIL."
  (with-lock ((ip-transport-lock ip))
    (let ((ep (gethash service-name (ip-transport-udp-endpoints ip))))
      (when ep (ip-udp-endpoint-bound-port ep)))))

(defun %ip-tcp-accept-loop (ip ep)
  (let ((sock (ip-tcp-endpoint-socket ep))
        (handler (ip-tcp-endpoint-handler ep))
        (svc (ip-tcp-endpoint-service-name ep)))
    (loop while (ip-transport-running ip)
          do (handler-case
                 (when (usocket:wait-for-input sock :timeout 0.25 :ready-only t)
                   (let ((client (usocket:socket-accept sock :element-type '(unsigned-byte 8))))
                     (when client
                       (let ((rhost (ignore-errors (ipv4-vector-to-string (usocket:get-peer-address client))))
                             (rport (ignore-errors (usocket:get-peer-port client))))
                         (spawn-thread (format nil "tcp-~A-~A" svc (or rport 0))
                                       (lambda ()
                                         (unwind-protect
                                              (handler-case
                                                  (funcall handler client (or rhost "127.0.0.1") (or rport 0))
                                                (error (e)
                                                  (gns-log "TCP service ~A error: ~A" svc e)))
                                           (close-socket-safely client))))))))
               (error (e)
                 (when (ip-transport-running ip)
                   (gns-log "TCP accept ~A error: ~A" svc e)
                   (sleep 0.05)))))))

(defun %ip-udp-recv-loop (ip ep)
  (let ((sock (ip-udp-endpoint-socket ep))
        (handler (ip-udp-endpoint-handler ep))
        (svc (ip-udp-endpoint-service-name ep))
        (buf (make-octets 2048)))
    (loop while (ip-transport-running ip)
          do (handler-case
                 (when (usocket:wait-for-input sock :timeout 0.25 :ready-only t)
                   (multiple-value-bind (recv-buf recv-len rhost rport)
                       (usocket:socket-receive sock buf (length buf))
                     (when (and recv-len (>= recv-len 0))
                       (let* ((payload (copy-octets recv-buf :start 0 :end recv-len))
                              (host-str (ipv4-vector-to-string rhost))
                              (reply-fn (lambda (out-octets)
                                          (usocket:socket-send sock out-octets (length out-octets)
                                                               :host host-str :port rport))))
                         (handler-case
                             (funcall handler payload recv-len host-str rport reply-fn)
                           (error (e)
                             (gns-log "UDP service ~A error: ~A" svc e)))))))
               (error (e)
                 (when (ip-transport-running ip)
                   (gns-log "UDP recv ~A error: ~A" svc e)
                   (sleep 0.05)))))))

(defun ip-transport-add-tcp (ip service-name logical-port handler)
  "Bind a TCP listener for SERVICE-NAME at (+ LOGICAL-PORT tcp-offset) (or 0 for ephemeral)."
  (let* ((port (if (zerop logical-port) 0 (+ logical-port (ip-transport-tcp-offset ip))))
         (sock (handler-case
                   (open-tcp-listener (ip-transport-host ip) port)
                 (error (e)
                   (gns-log "WARNING: Could not bind TCP ~A:~D for ~A (~A)"
                            (ip-transport-host ip) port service-name e)
                   nil))))
    (when sock
      (let* ((bound (socket-local-port sock))
             (ep (make-ip-tcp-endpoint :service-name service-name
                                       :logical-port logical-port
                                       :bound-port bound
                                       :socket sock
                                       :handler handler)))
        (with-lock ((ip-transport-lock ip))
          (setf (gethash service-name (ip-transport-tcp-endpoints ip)) ep))
        (when (ip-transport-running ip)
          (setf (ip-tcp-endpoint-thread ep)
                (spawn-thread (format nil "tcp-listen-~A-~D" service-name bound)
                              (lambda () (%ip-tcp-accept-loop ip ep)))))
        (gns-log "TCP service ~A listening on ~A:~D" service-name (ip-transport-host ip) bound)
        bound))))

(defun ip-transport-add-udp (ip service-name logical-port handler)
  "Bind a UDP listener for SERVICE-NAME at (+ LOGICAL-PORT udp-offset) (or 0 for ephemeral)."
  (let* ((port (if (zerop logical-port) 0 (+ logical-port (ip-transport-udp-offset ip))))
         (sock (handler-case
                   (open-udp-socket (ip-transport-host ip) port)
                 (error (e)
                   (gns-log "WARNING: Could not bind UDP ~A:~D for ~A (~A)"
                            (ip-transport-host ip) port service-name e)
                   nil))))
    (when sock
      (let* ((bound (socket-local-port sock))
             (ep (make-ip-udp-endpoint :service-name service-name
                                       :logical-port logical-port
                                       :bound-port bound
                                       :socket sock
                                       :handler handler)))
        (with-lock ((ip-transport-lock ip))
          (setf (gethash service-name (ip-transport-udp-endpoints ip)) ep))
        (when (ip-transport-running ip)
          (setf (ip-udp-endpoint-thread ep)
                (spawn-thread (format nil "udp-listen-~A-~D" service-name bound)
                              (lambda () (%ip-udp-recv-loop ip ep)))))
        (gns-log "UDP service ~A listening on ~A:~D" service-name (ip-transport-host ip) bound)
        bound))))

(defun ip-transport-start (ip)
  (setf (ip-transport-running ip) t)
  (with-lock ((ip-transport-lock ip))
    (maphash (lambda (k ep)
               (declare (ignore k))
               (unless (ip-tcp-endpoint-thread ep)
                 (setf (ip-tcp-endpoint-thread ep)
                       (spawn-thread (format nil "tcp-listen-~A-~D"
                                             (ip-tcp-endpoint-service-name ep)
                                             (ip-tcp-endpoint-bound-port ep))
                                     (lambda () (%ip-tcp-accept-loop ip ep))))))
             (ip-transport-tcp-endpoints ip))
    (maphash (lambda (k ep)
               (declare (ignore k))
               (unless (ip-udp-endpoint-thread ep)
                 (setf (ip-udp-endpoint-thread ep)
                       (spawn-thread (format nil "udp-listen-~A-~D"
                                             (ip-udp-endpoint-service-name ep)
                                             (ip-udp-endpoint-bound-port ep))
                                     (lambda () (%ip-udp-recv-loop ip ep))))))
             (ip-transport-udp-endpoints ip)))
  ip)

(defun ip-transport-stop (ip)
  (setf (ip-transport-running ip) nil)
  (let ((threads nil))
    (with-lock ((ip-transport-lock ip))
      (maphash (lambda (k ep)
                 (declare (ignore k))
                 (close-socket-safely (ip-tcp-endpoint-socket ep))
                 (when (ip-tcp-endpoint-thread ep)
                   (push (ip-tcp-endpoint-thread ep) threads)))
               (ip-transport-tcp-endpoints ip))
      (maphash (lambda (k ep)
                 (declare (ignore k))
                 (close-socket-safely (ip-udp-endpoint-socket ep))
                 (when (ip-udp-endpoint-thread ep)
                   (push (ip-udp-endpoint-thread ep) threads)))
               (ip-transport-udp-endpoints ip))
      (clrhash (ip-transport-tcp-endpoints ip))
      (clrhash (ip-transport-udp-endpoints ip)))
    (dolist (th threads)
      (when (bt:thread-alive-p th)
        (ignore-errors (bt:join-thread th)))))
  ip)
