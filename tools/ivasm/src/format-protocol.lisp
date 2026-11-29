;;;; SPDX-License-Identifier: MIT
;;;; format-protocol.lisp — CLOS generic protocol for binary file containers.

(in-package #:ivasm.core)

(defclass binary-format () ()
  (:documentation "Base class for binary container backends (:raw-words, :ifep-prom, :ifep-fep, :ifep-flod, :ibin-fasl)."))

(defvar *formats* (make-hash-table :test #'eq))

(defgeneric format-name (fmt)
  (:documentation "Return keyword identifier for container format."))

(defgeneric read-container (fmt octets &key arch)
  (:documentation "Parse raw OCTETS into an IR-MODULE containing sections & metadata."))

(defgeneric write-container (fmt module)
  (:documentation "Serialize an assembled IR-MODULE into an (unsigned-byte 8) vector."))

(defgeneric inspect-container (fmt octets stream)
  (:documentation "Write a human-readable structural summary of OCTETS to STREAM."))

(defun register-format (fmt)
  (setf (gethash (format-name fmt) *formats*) fmt)
  fmt)

(defun find-format (name)
  (or (gethash name *formats*)
      (error "Unknown container format: ~S" name)))
