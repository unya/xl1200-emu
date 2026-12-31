;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: IVASM.CORE; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; format-protocol.lisp — CLOS generic protocol for binary file containers.

(in-package "IVASM.CORE")

(defclass binary-format () ()
  (:documentation "Base class for binary container backends (:raw-words, :ifep-prom, :ifep-fep, :ifep-flod, :ibin-fasl)."))

(defvar *formats* (make-hash-table :test #'eq))

(defgeneric format-name (fmt)
  (:documentation "Return keyword identifier for container format."))

(defun register-format (fmt)
  (setf (gethash (format-name fmt) *formats*) fmt)
  fmt)

(defun find-format (name)
  (or (gethash name *formats*)
      (error "Unknown container format: ~S" name)))

(defgeneric read-container (fmt octets &key arch)
  (:documentation "Parse raw OCTETS into an IR-MODULE containing sections & metadata."))

(defgeneric write-container (fmt module)
  (:documentation "Serialize an assembled IR-MODULE into an (unsigned-byte 8) vector."))

(defun detect-format-from-octets (octets)
  "Auto-detect container format keyword from raw OCTETS header/magic bytes.
Recognizes :ifep-flod, :ifep-prom, :ibin-fasl (including .ibin, .vbin, .sync,
and .~N~ FASL containers), :vlod (OpenGenera VLM world), :ilod (Ivory world),
:ifep-fep, and falls back to :raw-words."
  (let ((len (length octets)))
    (cond
      ((and (>= len 13) (string= (octets-to-ascii octets 0 13) "IFEP overlayH")) :ifep-flod)
      ((and (>= len 9) (string= (octets-to-ascii octets 0 9) "IFEP prom")) :ifep-prom)
      ((and (>= len 4) (= (u16-le-ref octets 0) #xF013)) :ibin-fasl)
      ((and (>= len 1280)
            (let ((c (u32-le-ref octets 0)))
              (or (= c #xA38A8988) (= c #x88898AA3))))
       :vlod)
      ((and (>= len 1280)
            (= (u32-le-ref octets 0) #x634A4948)
            (/= (u32-le-ref octets 4) #x00410040))
       :ilod)
      ((and (>= len 1280) (= (mod len 1280) 0) (= (aref octets 0) #x48)) :ifep-fep)
      (t :raw-words))))

(defgeneric inspect-container (target &optional octets stream)
  (:documentation "Write a human-readable structural summary of a binary container.
Supported call forms:
  (inspect-container fmt-instance octets &optional stream) ; protocol method for binary-format
  (inspect-container format-keyword octets &optional stream)
  (inspect-container pathname-or-string &optional stream-or-format format-or-stream)
  (inspect-container octet-vector &optional stream-or-format format-or-stream)

When STREAM is omitted or T, writes to *STANDARD-OUTPUT* and returns any metadata
plist produced by the format backend. When STREAM is explicitly NIL, captures the
formatted report into a string and returns (values report-string metadata-plist)."))

(defmethod inspect-container :around ((fmt binary-format) &optional octets (stream *standard-output* stream-p))
  (unless octets
    (error "inspect-container on ~S requires OCTETS" fmt))
  (cond
    ((and stream-p (null stream))
     (let (result)
       (values (with-output-to-string (s)
                 (setf result (call-next-method fmt octets s)))
               result)))
    ((eq stream t)
     (call-next-method fmt octets *standard-output*))
    (t
     (call-next-method fmt octets stream))))

(defun inspect-octets-dispatch (octets arg2 arg2-p arg3 arg3-p)
  (let* ((fmt-override (cond
                         ((and arg2-p (keywordp arg2)) arg2)
                         ((and arg3-p (keywordp arg3)) arg3)
                         (t nil)))
         (stream-supplied (or (and arg2-p (not (keywordp arg2)))
                              (and arg2-p (keywordp arg2) arg3-p)))
         (stream-arg (cond
                       ((and arg2-p (keywordp arg2))
                        (if arg3-p arg3 *standard-output*))
                       (arg2-p arg2)
                       (t *standard-output*)))
         (fmt (or fmt-override (detect-format-from-octets octets)))
         (fmt-obj (find-format fmt)))
    (if (and stream-supplied (null stream-arg))
        (inspect-container fmt-obj octets nil)
        (inspect-container fmt-obj octets (if (eq stream-arg t) *standard-output* stream-arg)))))

(defmethod inspect-container ((fmt symbol) &optional octets (stream *standard-output* stream-p))
  (when (null fmt)
    (error "inspect-container: target cannot be NIL"))
  (unless octets
    (error "inspect-container with format ~S requires OCTETS" fmt))
  (let ((fmt-obj (find-format fmt)))
    (if (and stream-p (null stream))
        (inspect-container fmt-obj octets nil)
        (inspect-container fmt-obj octets (if (eq stream t) *standard-output* stream)))))

(defmethod inspect-container ((path string) &optional (arg2 nil arg2-p) (arg3 nil arg3-p))
  (inspect-octets-dispatch (read-file-octets path) arg2 arg2-p arg3 arg3-p))

(defmethod inspect-container ((path pathname) &optional (arg2 nil arg2-p) (arg3 nil arg3-p))
  (inspect-octets-dispatch (read-file-octets path) arg2 arg2-p arg3 arg3-p))

(defmethod inspect-container ((octets vector) &optional (arg2 nil arg2-p) (arg3 nil arg3-p))
  (inspect-octets-dispatch octets arg2 arg2-p arg3 arg3-p))
