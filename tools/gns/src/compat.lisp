;;;; SPDX-License-Identifier: MIT
;;;; Portable compatibility layer over usocket, bordeaux-threads, time, CLI, and bytes.

(in-package #:gns.compat)

(deftype octets () '(simple-array (unsigned-byte 8) (*)))

(defparameter *verbose* nil
  "When non-NIL, emit diagnostic log lines to *ERROR-OUTPUT*.")

(defparameter *log-lock* (bt:make-lock "gns-log"))

(defun gns-log (fmt &rest args)
  "Thread-safe diagnostic logger (active when *VERBOSE* is non-NIL)."
  (when *verbose*
    (bt:with-lock-held (*log-lock*)
      (format *error-output* "~&[gns] ~?~%" fmt args)
      (force-output *error-output*))))

;;; ---------------------------------------------------------------------------
;;; Time & Uptime
;;; ---------------------------------------------------------------------------

(defconstant +unix-epoch-offset+ 2208988800
  "Seconds between 1900-01-01T00:00:00Z (CL Universal Time) and 1970-01-01T00:00:00Z.")

(defun monotonic-seconds ()
  "Return monotonic elapsed seconds as a double-float."
  (/ (coerce (get-internal-real-time) 'double-float)
     (coerce internal-time-units-per-second 'double-float)))

(defvar *start-monotonic* (monotonic-seconds))

(defun reset-start-time ()
  (setf *start-monotonic* (monotonic-seconds)))

(defun universal-time-now ()
  "Return current Common Lisp Universal Time (seconds since 1900-01-01T00:00:00Z)."
  (get-universal-time))

(defun uptime-60hz-ticks ()
  "Return unsigned 32-bit 60Hz tick count since server start."
  (logand #xFFFFFFFF
          (truncate (* (max 0.0d0 (- (monotonic-seconds) *start-monotonic*)) 60.0d0))))

;;; ---------------------------------------------------------------------------
;;; CLI Arguments & Process Exit
;;; ---------------------------------------------------------------------------

(defun command-line-arguments ()
  "Return command-line arguments passed after the program/script name."
  #+sbcl (cdr sb-ext:*posix-argv*)
  #+ccl (cdr ccl:*command-line-argument-list*)
  #+ecl (cdr (si:command-args))
  #+clisp ext:*args*
  #-(or sbcl ccl ecl clisp) nil)

(defun exit-process (&optional (code 0))
  "Terminate the host Lisp process with exit status CODE."
  #+sbcl (sb-ext:exit :code code)
  #+ccl (ccl:quit code)
  #+ecl (ext:quit code)
  #+clisp (ext:exit code)
  #-(or sbcl ccl ecl clisp) (error "exit-process(~D) unsupported on this implementation" code))

;;; ---------------------------------------------------------------------------
;;; Octet Vector & Endianness Helpers
;;; ---------------------------------------------------------------------------

(defun make-octets (length &optional (initial-element 0))
  (make-array length :element-type '(unsigned-byte 8) :initial-element initial-element))

(defun copy-octets (seq &key (start 0) end)
  (let* ((end (or end (length seq)))
         (len (max 0 (- end start)))
         (out (make-octets len)))
    (replace out seq :start1 0 :start2 start :end2 end)
    out))

(defun octets-concat (&rest vectors)
  (let* ((total (reduce #'+ vectors :key #'length :initial-value 0))
         (out (make-octets total))
         (pos 0))
    (dolist (v vectors out)
      (replace out v :start1 pos)
      (incf pos (length v)))))

(declaim (inline read-u16-le write-u16-le read-u16-be write-u16-be
                 read-u32-le write-u32-le read-u32-be write-u32-be))

(defun read-u16-le (buf offset)
  (logior (aref buf offset)
          (ash (aref buf (1+ offset)) 8)))

(defun write-u16-le (buf offset val)
  (setf (aref buf offset) (logand val #xFF)
        (aref buf (1+ offset)) (logand (ash val -8) #xFF))
  val)

(defun read-u16-be (buf offset)
  (logior (ash (aref buf offset) 8)
          (aref buf (1+ offset))))

(defun write-u16-be (buf offset val)
  (setf (aref buf offset) (logand (ash val -8) #xFF)
        (aref buf (1+ offset)) (logand val #xFF))
  val)

(defun read-u32-le (buf offset)
  (logior (aref buf offset)
          (ash (aref buf (+ offset 1)) 8)
          (ash (aref buf (+ offset 2)) 16)
          (ash (aref buf (+ offset 3)) 24)))

(defun write-u32-le (buf offset val)
  (setf (aref buf offset) (logand val #xFF)
        (aref buf (+ offset 1)) (logand (ash val -8) #xFF)
        (aref buf (+ offset 2)) (logand (ash val -16) #xFF)
        (aref buf (+ offset 3)) (logand (ash val -24) #xFF))
  val)

(defun read-u32-be (buf offset)
  (logior (ash (aref buf offset) 24)
          (ash (aref buf (+ offset 1)) 16)
          (ash (aref buf (+ offset 2)) 8)
          (aref buf (+ offset 3))))

(defun write-u32-be (buf offset val)
  (setf (aref buf offset) (logand (ash val -24) #xFF)
        (aref buf (+ offset 1)) (logand (ash val -16) #xFF)
        (aref buf (+ offset 2)) (logand (ash val -8) #xFF)
        (aref buf (+ offset 3)) (logand val #xFF))
  val)

(defun ascii-bytes-to-string (buf &key (start 0) end)
  (let* ((end (or end (length buf)))
         (len (max 0 (- end start)))
         (s (make-string len)))
    (loop for i from 0 below len
          do (setf (char s i) (code-char (aref buf (+ start i)))))
    s))

(defun string-to-ascii-bytes (str &key (start 0) end)
  (let* ((end (or end (length str)))
         (len (max 0 (- end start)))
         (out (make-octets len)))
    (loop for i from 0 below len
          do (setf (aref out i) (logand #xFF (char-code (char str (+ start i))))))
    out))

(defun utf8-bytes-to-string (buf &key (start 0) end)
  (let ((slice (if (and (zerop start) (or (null end) (= end (length buf))))
                   buf
                   (copy-octets buf :start start :end end))))
    #+sbcl (sb-ext:octets-to-string slice :external-format :utf-8)
    #-sbcl (ascii-bytes-to-string slice)))

(defun string-to-utf8-bytes (str &key (start 0) end)
  (let ((sub (if (and (zerop start) (or (null end) (= end (length str))))
                 str
                 (subseq str start end))))
    #+sbcl (sb-ext:string-to-octets sub :external-format :utf-8)
    #-sbcl (string-to-ascii-bytes sub)))

;;; ---------------------------------------------------------------------------
;;; Portable Threading Wrappers (bordeaux-threads)
;;; ---------------------------------------------------------------------------

(defun spawn-thread (name fn)
  (bt:make-thread fn :name name))

(defun make-lock (&optional (name "gns-lock"))
  (bt:make-lock name))

(defmacro with-lock ((lock) &body body)
  `(bt:with-lock-held (,lock) ,@body))

(defun make-condvar (&optional (name "gns-cv"))
  (bt:make-condition-variable :name name))

(defun condvar-wait (cv lock &key timeout)
  (if timeout
      (bt:condition-wait cv lock :timeout timeout)
      (bt:condition-wait cv lock)))

(defun condvar-notify (cv)
  (bt:condition-notify cv))

(defun condvar-notify-all (cv)
  #+sbcl (sb-thread:condition-broadcast cv)
  #-sbcl (bt:condition-notify cv))

;;; ---------------------------------------------------------------------------
;;; Portable Networking Helpers (usocket)
;;; ---------------------------------------------------------------------------

(defun ipv4-vector-to-string (vec)
  "Format a 4-element IPv4 vector #(a b c d) as \"a.b.c.d\"."
  (cond
    ((stringp vec) vec)
    ((and (vectorp vec) (= (length vec) 4))
     (format nil "~D.~D.~D.~D"
             (aref vec 0) (aref vec 1) (aref vec 2) (aref vec 3)))
    ((integerp vec)
     (format nil "~D.~D.~D.~D"
             (ldb (byte 8 24) vec)
             (ldb (byte 8 16) vec)
             (ldb (byte 8 8) vec)
             (ldb (byte 8 0) vec)))
    (t (princ-to-string vec))))

(defun parse-ipv4-string (str)
  "Parse dotted IPv4 string \"a.b.c.d\" into a 4-byte vector #(a b c d), or NIL."
  (when (stringp str)
    (let ((parts (split-sequence:split-sequence #\. str)))
      (when (= (length parts) 4)
        (let ((nums (mapcar (lambda (p) (parse-integer p :junk-allowed nil)) parts)))
          (when (every (lambda (n) (and (integerp n) (<= 0 n 255))) nums)
            (make-array 4 :element-type '(unsigned-byte 8) :initial-contents nums)))))))

(defun host-address-to-string (addr)
  (ipv4-vector-to-string addr))

(defun open-tcp-listener (host port &key (backlog 16) (reuse-address t))
  (usocket:socket-listen host port
                         :backlog backlog
                         :reuse-address reuse-address
                         :element-type '(unsigned-byte 8)))

(defun open-udp-socket (host port)
  (usocket:socket-connect nil nil
                          :protocol :datagram
                          :element-type '(unsigned-byte 8)
                          :local-host host
                          :local-port port))

(defun socket-local-port (sock)
  (usocket:get-local-port sock))

(defun close-socket-safely (sock)
  (when sock
    (ignore-errors (usocket:socket-close sock))))

;;; ---------------------------------------------------------------------------
;;; Filesystem & Path-Jail Helpers
;;; ---------------------------------------------------------------------------

(defun ensure-directory (path)
  "Ensure directory PATH exists, returning its pathname."
  (let* ((str (namestring (pathname path)))
         (dir-str (if (and (plusp (length str))
                           (char= (char str (1- (length str))) #\/))
                      str
                      (concatenate 'string str "/"))))
    (ensure-directories-exist (pathname dir-str))))

(defun safe-join-path (root rel-path)
  "Join REL-PATH under ROOT, strictly rejecting any path traversal outside ROOT.
Returns a host pathname string or signals an error if escape is attempted."
  (let* ((root-str (namestring (truename (ensure-directory root))))
         (root-clean (string-right-trim "/" root-str))
         (parts (remove-if (lambda (s) (or (zerop (length s)) (string= s ".")))
                           (split-sequence:split-sequence #\/ rel-path))))
    (dolist (p parts)
      (when (or (string= p "..")
                (find #\Nul p)
                (find #\\ p))
        (error "Path traversal rejected: ~S" rel-path)))
    (if parts
        (format nil "~A/~{~A~^/~}" root-clean parts)
        root-clean)))
