;;;; SPDX-License-Identifier: MIT
;;;; Genera "Networks" mediums, service registry, define-service macro,
;;;; byte-stream / byte-stream-with-mark adapters, auxiliary streams, and server lifecycle.

(in-package #:gns.medium)

;;; ---------------------------------------------------------------------------
;;; Service Registry & DEFINE-SERVICE Macro
;;; ---------------------------------------------------------------------------

(defvar *services* (make-hash-table :test #'eq)
  "Registry of defined Genera network services (keyword -> service-spec).")

(defvar *medium-wrappers* (make-hash-table :test #'eq)
  "Registry of medium wrapper constructors: medium-keyword -> (lambda (medium-stream request) wrapped).")

(defstruct service-spec
  (name nil :type symbol)
  (contact nil)       ; Chaosnet contact string or list of contact strings
  (tcp-port nil)      ; Optional TCP port (integer)
  (udp-port nil)      ; Optional UDP port (integer)
  (medium :byte-stream) ; :datagram :chaos-simple :byte-stream :byte-stream-with-mark :token-list-stream :chaos-token-list :record-stream
  (charset :lispm)    ; :lispm :ascii :binary
  (handler nil))      ; (lambda (stream-or-req req) ...)

(defun find-service (name)
  (gethash name *services*))

(defun list-services ()
  (let ((res nil))
    (maphash (lambda (k v) (declare (ignore k)) (push v res)) *services*)
    res))

(defmacro define-service (name transport-opts medium-opts lambda-list &body body)
  "Define a Genera network service.
Example:
  (define-service :my-fortune
    (:contact \"FORTUNE\" :tcp-port 1077)
    (:medium :byte-stream :charset :lispm)
    (stream request)
    (write-lispm-line stream \"Beware of the Garbage Collector.\"))"
  (destructuring-bind (&key contact tcp-port udp-port) transport-opts
    (destructuring-bind (&key (medium :byte-stream) (charset :lispm)) medium-opts
      (let ((handler-form
              (if (= (length lambda-list) 1)
                  (let ((ign (gensym "STREAM")))
                    `(lambda (,ign ,@lambda-list)
                       (declare (ignore ,ign))
                       ,@body))
                  `(lambda ,lambda-list ,@body))))
        `(let ((spec (make-service-spec
                      :name ',name
                      :contact ,contact
                      :tcp-port ,tcp-port
                      :udp-port ,udp-port
                      :medium ,medium
                      :charset ,charset
                      :handler ,handler-form)))
           (setf (gethash ',name *services*) spec)
           spec)))))

;;; ---------------------------------------------------------------------------
;;; Request Context & Datagram Helpers
;;; ---------------------------------------------------------------------------

(defstruct (service-request (:conc-name request-))
  (transport :chaos) ; :chaos :tcp :udp
  (medium :byte-stream)
  (contact nil)
  (args nil)
  (remote-addr nil) ; Chaos u16 or IPv4 string
  (remote-port 0)
  (brd-p nil)
  (server nil)
  (raw nil)      ; chaos-connection, usocket, or udp payload octets
  (reply-fn nil) ; internal callback for datagram reply
  (reject-fn nil))

(defun datagram-reply (request payload)
  "Send a datagram reply (Chaos ANS or UDP reply) for REQUEST."
  (let ((fn (request-reply-fn request)))
    (when fn (funcall fn payload))))

(defun datagram-reject (request &optional (reason "Rejected"))
  "Reject a datagram request (Chaos CLS on RFC; silent drop on BRD or UDP)."
  (let ((fn (request-reject-fn request)))
    (when fn (funcall fn reason))))

;;; ---------------------------------------------------------------------------
;;; Mark Condition & Medium Stream (:byte-stream / :byte-stream-with-mark)
;;; ---------------------------------------------------------------------------

(define-condition mark-seen (condition)
  ((stream :initarg :stream :reader mark-seen-stream))
  (:report (lambda (c s)
             (format s "Synchronous mark seen on stream ~S" (mark-seen-stream c)))))

(defstruct (medium-stream (:conc-name stream-))
  (transport :chaos) ; :chaos or :tcp
  (charset :lispm)   ; :lispm :ascii :binary
  (with-mark-p nil)  ; T for :byte-stream-with-mark / :token-list-stream / :chaos-token-list
  (remote-addr nil)
  (server nil)
  (raw nil)          ; chaos-connection or usocket
  (closed-p nil)
  (eof-p nil)
  ;; Buffered input
  (in-buf nil)
  (in-pos 0 :type fixnum)
  (in-len 0 :type fixnum)
  (pending-mark nil)
  ;; TCP :byte-stream-with-mark framing state (2-byte BE length prefix, 0x0000 = mark)
  (tcp-rec-rem 0 :type fixnum)
  ;; Buffered output
  (out-buf (make-array 488 :element-type '(unsigned-byte 8) :adjustable t :fill-pointer 0)))

(defun make-chaos-medium-stream (conn &key (charset :lispm) (with-mark-p nil) server)
  (make-medium-stream :transport :chaos
                      :charset charset
                      :with-mark-p with-mark-p
                      :remote-addr (conn-remote-addr conn)
                      :server server
                      :raw conn))

(defun make-tcp-medium-stream (sock remote-addr &key (charset :lispm) (with-mark-p nil) server)
  (make-medium-stream :transport :tcp
                      :charset charset
                      :with-mark-p with-mark-p
                      :remote-addr remote-addr
                      :server server
                      :raw sock))

(defun %tcp-read-raw-byte (sock)
  (let ((s (usocket:socket-stream sock)))
    (handler-case
        (read-byte s nil :eof)
      (error () :eof))))

(defun %stream-fill-input (ms)
  "Refill MS's input buffer. Returns :OK, :MARK, or :EOF."
  (when (stream-eof-p ms)
    (return-from %stream-fill-input :eof))
  (case (stream-transport ms)
    (:chaos
     (let ((pkt (conn-read-packet (stream-raw ms) :timeout 60.0d0)))
       (cond
         ((or (null pkt) (= (chaos-packet-opcode pkt) +op-eof+))
          (setf (stream-eof-p ms) t)
          :eof)
         ((= (chaos-packet-opcode pkt) +op-sync-mark+)
          (if (stream-with-mark-p ms)
              :mark
              (%stream-fill-input ms)))
         ((or (= (chaos-packet-opcode pkt) +op-dat+)
              (= (chaos-packet-opcode pkt) +op-dwd+))
          (let ((d (chaos-packet-data pkt)))
            (if (plusp (length d))
                (progn
                  (setf (stream-in-buf ms) d
                        (stream-in-pos ms) 0
                        (stream-in-len ms) (length d))
                  :ok)
                (%stream-fill-input ms))))
         (t
          (%stream-fill-input ms)))))
    (:tcp
     (let ((sock (stream-raw ms)))
       (if (stream-with-mark-p ms)
           ;; BUFFERED-STREAM-WITH-MARK: 2-byte BE unsigned length prefix; 0x0000 = MARK
           (progn
             (when (zerop (stream-tcp-rec-rem ms))
               (let ((hi (%tcp-read-raw-byte sock)))
                 (when (eq hi :eof)
                   (setf (stream-eof-p ms) t)
                   (return-from %stream-fill-input :eof))
                 (let ((lo (%tcp-read-raw-byte sock)))
                   (when (eq lo :eof)
                     (setf (stream-eof-p ms) t)
                     (return-from %stream-fill-input :eof))
                   (let ((len (logior (ash hi 8) lo)))
                     (when (zerop len)
                       (return-from %stream-fill-input :mark))
                     (setf (stream-tcp-rec-rem ms) len)))))
             (let* ((want (min (stream-tcp-rec-rem ms) 4096))
                    (buf (make-octets want))
                    (s (usocket:socket-stream sock))
                    (got (handler-case (read-sequence buf s)
                           (error () 0))))
               (if (zerop got)
                   (progn (setf (stream-eof-p ms) t) :eof)
                   (progn
                     (decf (stream-tcp-rec-rem ms) got)
                     (setf (stream-in-buf ms) buf
                           (stream-in-pos ms) 0
                           (stream-in-len ms) got)
                     :ok))))
           ;; Plain TCP byte stream
           (let ((b (%tcp-read-raw-byte sock)))
             (if (eq b :eof)
                 (progn (setf (stream-eof-p ms) t) :eof)
                 (let ((buf (make-octets 1 b)))
                   (setf (stream-in-buf ms) buf
                         (stream-in-pos ms) 0
                         (stream-in-len ms) 1)
                   :ok))))))))

(defun stream-read-byte-or-mark (ms)
  "Read next byte (0..255), :MARK (if with-mark-p), or :EOF."
  (when (and (stream-in-buf ms) (< (stream-in-pos ms) (stream-in-len ms)))
    (let ((b (aref (stream-in-buf ms) (stream-in-pos ms))))
      (incf (stream-in-pos ms))
      (return-from stream-read-byte-or-mark b)))
  (let ((st (%stream-fill-input ms)))
    (case st
      (:ok
       (let ((b (aref (stream-in-buf ms) (stream-in-pos ms))))
         (incf (stream-in-pos ms))
         b))
      (:mark :mark)
      (:eof :eof))))

(defun stream-read-byte (ms &optional (eof-error-p nil) (eof-value :eof))
  "Read next byte from MS. Signals MARK-SEEN on synchronous mark."
  (let ((v (stream-read-byte-or-mark ms)))
    (cond
      ((eq v :mark)
       (signal 'mark-seen :stream ms)
       :mark)
      ((eq v :eof)
       (if eof-error-p
           (error 'end-of-file :stream ms)
           eof-value))
      (t v))))

(defun stream-read-bytes (ms count)
  "Read exactly up to COUNT bytes from MS. Stops early on EOF or mark (signals MARK-SEEN)."
  (let ((out (make-array count :element-type '(unsigned-byte 8) :fill-pointer 0)))
    (loop while (< (length out) count)
          for v = (stream-read-byte-or-mark ms)
          do (cond
               ((eq v :eof) (return))
               ((eq v :mark)
                (signal 'mark-seen :stream ms)
                (return))
               (t (vector-push v out))))
    (copy-octets out)))

(defun stream-write-byte (ms byte)
  (vector-push-extend (logand byte #xFF) (stream-out-buf ms))
  (when (>= (length (stream-out-buf ms)) +chaos-max-data-bytes+)
    (stream-flush ms))
  byte)

(defun stream-write-bytes (ms buf &key (start 0) end)
  (let ((end (or end (length buf))))
    (loop for i from start below end
          do (stream-write-byte ms (aref buf i))))
  ms)

(defun stream-flush (ms)
  "Flush buffered output bytes to the underlying Chaosnet or TCP transport."
  (let* ((out (stream-out-buf ms))
         (len (length out)))
    (when (plusp len)
      (let ((data (copy-octets out)))
        (setf (fill-pointer out) 0)
        (case (stream-transport ms)
          (:chaos
           (conn-write-bytes (stream-raw ms) data))
          (:tcp
           (let ((s (usocket:socket-stream (stream-raw ms))))
             (if (stream-with-mark-p ms)
                 ;; Split into <= 65535-byte framed records with 2-byte BE length prefix
                 (loop with pos = 0
                       while (< pos len)
                       for chunk = (min 65535 (- len pos))
                       do (write-byte (ldb (byte 8 8) chunk) s)
                          (write-byte (ldb (byte 8 0) chunk) s)
                          (write-sequence data s :start pos :end (+ pos chunk))
                          (incf pos chunk))
                 (write-sequence data s))
             (force-output s)))))))
  ms)

(defun stream-send-mark (ms)
  "Flush pending bytes and transmit a synchronous mark (Chaos 0x81 or TCP 0x0000)."
  (stream-flush ms)
  (case (stream-transport ms)
    (:chaos
     (conn-send-mark (stream-raw ms) +op-sync-mark+))
    (:tcp
     (when (stream-with-mark-p ms)
       (let ((s (usocket:socket-stream (stream-raw ms))))
         (write-byte 0 s)
         (write-byte 0 s)
         (force-output s)))))
  ms)

(defun stream-send-eof (ms)
  (stream-flush ms)
  (when (eq (stream-transport ms) :chaos)
    (conn-send-eof (stream-raw ms)))
  ms)

(defun stream-close (ms &optional (reason ""))
  (unless (stream-closed-p ms)
    (ignore-errors (stream-flush ms))
    (setf (stream-closed-p ms) t)
    (case (stream-transport ms)
      (:chaos
       (ignore-errors (conn-close (stream-raw ms) reason)))
      (:tcp
       (close-socket-safely (stream-raw ms)))))
  ms)

;;; ---------------------------------------------------------------------------
;;; Line / Text Helpers (LispM 0x8D and ASCII CRLF/LF)
;;; ---------------------------------------------------------------------------

(defun read-lispm-line (ms)
  "Read a line terminated by LispM 0x8D (also tolerates LF/CRLF). Returns string or NIL on EOF."
  (let ((bytes (make-array 64 :element-type '(unsigned-byte 8) :adjustable t :fill-pointer 0))
        (saw-any nil))
    (loop
      (let ((b (stream-read-byte-or-mark ms)))
        (cond
          ((eq b :eof)
           (return (if saw-any (lispm-bytes-to-string bytes) nil)))
          ((eq b :mark)
           (return (if saw-any (lispm-bytes-to-string bytes) nil)))
          ((= b +lispm-cr+)
           (return (lispm-bytes-to-string bytes)))
          ((= b 10) ; ASCII LF fallback
           (return (lispm-bytes-to-string bytes)))
          ((= b 13) ; ASCII CR: skip if followed by LF or treat as EOL
           (return (lispm-bytes-to-string bytes)))
          (t
           (setf saw-any t)
           (vector-push-extend b bytes)))))))

(defun write-lispm-string (ms str)
  (stream-write-bytes ms (string-to-lispm-bytes str)))

(defun write-lispm-line (ms str)
  (write-lispm-string ms str)
  (stream-write-byte ms +lispm-cr+)
  ms)

(defun read-ascii-line (ms)
  "Read an ASCII line terminated by CRLF or LF (also tolerates LispM 0x8D). Returns string or NIL on EOF."
  (let ((bytes (make-array 64 :element-type '(unsigned-byte 8) :adjustable t :fill-pointer 0))
        (saw-any nil))
    (loop
      (let ((b (stream-read-byte-or-mark ms)))
        (cond
          ((or (eq b :eof) (eq b :mark))
           (return (if saw-any (ascii-bytes-to-string bytes) nil)))
          ((= b 10) ; LF
           (when (and (plusp (length bytes))
                      (= (aref bytes (1- (length bytes))) 13))
             (decf (fill-pointer bytes)))
           (return (ascii-bytes-to-string bytes)))
          ((= b +lispm-cr+)
           (return (ascii-bytes-to-string bytes)))
          (t
           (setf saw-any t)
           (vector-push-extend b bytes)))))))

(defun write-ascii-string (ms str)
  (stream-write-bytes ms (string-to-ascii-bytes str)))

(defun write-ascii-line (ms str &key (crlf t))
  (write-ascii-string ms str)
  (when crlf (stream-write-byte ms 13))
  (stream-write-byte ms 10)
  ms)

;;; ---------------------------------------------------------------------------
;;; Server Runtime & Auxiliary Stream Allocation ("NFD<n>" / Ephemeral TCP)
;;; ---------------------------------------------------------------------------

(defvar *current-server* nil)

(defstruct (gns-server (:conc-name server-))
  (site-db nil)
  (site-config nil)
  (local-addr #o402 :type (unsigned-byte 16))
  (chudp-host "0.0.0.0" :type string)
  (chudp-port +chudp-default-port+ :type fixnum)
  (tcp-host "0.0.0.0" :type string)
  (tcp-offset 0 :type fixnum)
  (udp-offset 0 :type fixnum)
  (tap-interface nil)
  (eth-interface nil)
  (ncp nil)
  (chudp nil)
  (tap nil)
  (ip nil)
  (aux-counter 0 :type fixnum)
  (aux-lock (make-lock "gns-aux"))
  (running-p nil))

(defun %next-aux-id (server prefix)
  (with-lock ((server-aux-lock server))
    (incf (server-aux-counter server))
    (format nil "~A~D" prefix (server-aux-counter server))))

(defun %wrap-for-medium (medium raw-stream request)
  (let ((wrapper (gethash medium *medium-wrappers*)))
    (if wrapper
        (funcall wrapper raw-stream request)
        raw-stream)))

(defun start-open-auxiliary-stream (parent-stream &key (prefix "NFD")
                                                       (medium :token-list-stream)
                                                       (charset :binary)
                                                       (timeout 30.0d0))
  "Allocate a forward auxiliary stream matching PARENT-STREAM's transport.
- On Chaosnet: listens once on contact \"<PREFIX><n>\" and returns (VALUES accept-fn contact-string).
- On TCP: binds an ephemeral TCP port and returns (VALUES accept-fn port-integer).
Calling (FUNCALL accept-fn) blocks until the client connects and returns the wrapped auxiliary stream."
  (let ((server (or (stream-server parent-stream) *current-server*))
        (with-mark (member medium '(:byte-stream-with-mark :token-list-stream :chaos-token-list))))
    (case (stream-transport parent-stream)
      (:chaos
       (let* ((ncp (server-ncp server))
              (contact (%next-aux-id server prefix))
              (accept-fn
                (lambda ()
                  (let ((conn (ncp-listen-once ncp contact :timeout timeout)))
                    (unless conn
                      (error "Timed out waiting for auxiliary Chaos connection ~A" contact))
                    (conn-accept conn)
                    (let ((ms (make-chaos-medium-stream conn :charset charset
                                                             :with-mark-p with-mark
                                                             :server server)))
                      (%wrap-for-medium medium ms nil))))))
         (values accept-fn contact)))
      (:tcp
       (let* ((listener (open-tcp-listener (if server (server-tcp-host server) "0.0.0.0") 0))
              (port (socket-local-port listener))
              (local-addr (or (ignore-errors (usocket:get-local-address (stream-raw parent-stream)))
                              #(127 0 0 1)))
              (id (format nil "~D,~D,~D,~D,~D,~D"
                          (aref local-addr 0) (aref local-addr 1)
                          (aref local-addr 2) (aref local-addr 3)
                          (ldb (byte 8 8) port) (ldb (byte 8 0) port)))
              (accept-fn
                (lambda ()
                  (unwind-protect
                       (if (usocket:wait-for-input listener :timeout timeout :ready-only t)
                           (let* ((client (usocket:socket-accept listener :element-type '(unsigned-byte 8)))
                                  (rhost (ignore-errors (ipv4-vector-to-string (usocket:get-peer-address client))))
                                  (ms (make-tcp-medium-stream client (or rhost "127.0.0.1")
                                                              :charset charset
                                                              :with-mark-p with-mark
                                                              :server server)))
                             (%wrap-for-medium medium ms nil))
                           (error "Timed out waiting for auxiliary TCP connection on port ~D" port))
                    (close-socket-safely listener)))))
         (values accept-fn id))))))

;;; ---------------------------------------------------------------------------
;;; Server Dispatch & Lifecycle (start-server / stop-server)
;;; ---------------------------------------------------------------------------

(defun %datagram-medium-p (medium)
  (member medium '(:datagram :chaos-simple)))

(defun %dispatch-chaos-service (server spec conn)
  (let* ((medium (service-spec-medium spec))
         (charset (service-spec-charset spec))
         (req (make-service-request
               :transport :chaos
               :medium medium
               :contact (conn-contact conn)
               :args (conn-args conn)
               :remote-addr (conn-remote-addr conn)
               :brd-p (conn-brd-p conn)
               :server server
               :raw conn
               :reply-fn (lambda (payload) (conn-answer conn payload))
               :reject-fn (lambda (&optional (reason "Rejected")) (conn-reject conn reason)))))
    (if (%datagram-medium-p medium)
        (funcall (service-spec-handler spec) req req)
        (progn
          (when (conn-brd-p conn)
            ;; Stream protocols do not accept BRD; drop silently (never send CLS to BRD!)
            (conn-reject conn)
            (return-from %dispatch-chaos-service nil))
          (conn-accept conn)
          (let* ((with-mark (member medium '(:byte-stream-with-mark :token-list-stream :chaos-token-list)))
                 (ms (make-chaos-medium-stream conn :charset charset
                                                    :with-mark-p with-mark
                                                    :server server))
                 (wrapped (%wrap-for-medium medium ms req)))
            (unwind-protect
                 (funcall (service-spec-handler spec) wrapped req)
              (stream-close ms)))))))

(defun %dispatch-tcp-service (server spec client rhost rport)
  (let* ((medium (service-spec-medium spec))
         (charset (service-spec-charset spec))
         (with-mark (member medium '(:byte-stream-with-mark :token-list-stream :chaos-token-list)))
         (req (make-service-request
               :transport :tcp
               :medium medium
               :contact (service-spec-contact spec)
               :remote-addr rhost
               :remote-port rport
               :server server
               :raw client))
         (ms (make-tcp-medium-stream client rhost :charset charset
                                                  :with-mark-p with-mark
                                                  :server server))
         (wrapped (%wrap-for-medium medium ms req)))
    (unwind-protect
         (funcall (service-spec-handler spec) wrapped req)
      (stream-close ms))))

(defun %dispatch-udp-service (server spec payload len rhost rport reply-fn)
  (declare (ignore len))
  (let* ((args-str (ascii-bytes-to-string payload))
         (req (make-service-request
               :transport :udp
               :medium (service-spec-medium spec)
               :contact (service-spec-contact spec)
               :args (string-trim '(#\Space #\Tab #\Return #\Newline) args-str)
               :remote-addr rhost
               :remote-port rport
               :server server
               :raw payload
               :reply-fn (lambda (out)
                           (funcall reply-fn (etypecase out
                                               (string (string-to-ascii-bytes out))
                                               ((simple-array (unsigned-byte 8) (*)) out)
                                               (vector (copy-octets out)))))
               :reject-fn (lambda (&optional reason) (declare (ignore reason)) nil))))
    (funcall (service-spec-handler spec) req req)))

(defun start-server (&key site-db config (local-addr #o402)
                          (chudp-host "0.0.0.0") (chudp-port +chudp-default-port+)
                          (tcp-host "0.0.0.0") (tcp-offset 0) (udp-offset 0)
                          tap-interface eth-interface (enable-ip t) (enable-chudp t))
  "Create and start a GNS-SERVER binding all registered DEFINE-SERVICE protocols."
  (let* ((ncp (make-chaos-ncp :local-addr local-addr))
         (chudp (when enable-chudp
                  (make-chudp-hub :host chudp-host :port chudp-port :ncp ncp)))
         (tap (cond
                ((and eth-interface (tap-supported-p))
                 (make-tap-transport :interface eth-interface :mode :packet :ncp ncp))
                ((and tap-interface (tap-supported-p))
                 (make-tap-transport :interface tap-interface :mode :tap :ncp ncp))
                (t nil)))
         (ip (when enable-ip
               (make-ip-transport :host tcp-host :tcp-offset tcp-offset :udp-offset udp-offset)))
         (server (make-gns-server :site-db site-db
                                  :site-config config
                                  :local-addr local-addr
                                  :chudp-host chudp-host
                                  :chudp-port chudp-port
                                  :tcp-host tcp-host
                                  :tcp-offset tcp-offset
                                  :udp-offset udp-offset
                                  :tap-interface tap-interface
                                  :eth-interface eth-interface
                                  :ncp ncp
                                  :chudp chudp
                                  :tap tap
                                  :ip ip
                                  :running-p t)))
    (setf *current-server* server)
    (ncp-start ncp)
    ;; Register all defined services across Chaosnet, TCP, and UDP
    (dolist (spec (list-services))
      (let ((spec spec))
        ;; Chaosnet contacts
        (let ((contacts (service-spec-contact spec)))
          (dolist (c (cond ((null contacts) nil)
                           ((listp contacts) contacts)
                           (t (list contacts))))
            (ncp-register-contact ncp c
                                  (lambda (conn)
                                    (%dispatch-chaos-service server spec conn)))))
        ;; TCP listener
        (when (and ip (service-spec-tcp-port spec))
          (ip-transport-add-tcp ip (service-spec-name spec) (service-spec-tcp-port spec)
                                (lambda (client rhost rport)
                                  (%dispatch-tcp-service server spec client rhost rport))))
        ;; UDP listener
        (when (and ip (service-spec-udp-port spec))
          (ip-transport-add-udp ip (service-spec-name spec) (service-spec-udp-port spec)
                                (lambda (payload len rhost rport reply-fn)
                                  (%dispatch-udp-service server spec payload len rhost rport reply-fn))))))
    (when chudp
      (chudp-hub-start chudp)
      (setf (server-chudp-port server) (chudp-hub-port chudp)))
    (when tap
      (tap-transport-start tap))
    (when ip
      (ip-transport-start ip))
    server))

(defun stop-server (server)
  "Gracefully stop all transports and connections of SERVER."
  (when server
    (setf (server-running-p server) nil)
    (when (server-ip server) (ip-transport-stop (server-ip server)))
    (when (server-tap server) (tap-transport-stop (server-tap server)))
    (when (server-chudp server) (chudp-hub-stop (server-chudp server)))
    (when (server-ncp server) (ncp-stop (server-ncp server)))
    (when (eq *current-server* server)
      (setf *current-server* nil)))
  server)
