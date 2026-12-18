;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: IVASM.FORMATS; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; formats/raw-words.lisp — Flat 5-byte LE or 8-byte LE 40-bit Ivory word stream container.

(in-package "IVASM.FORMATS")

(defclass raw-words-format (binary-format) ())

(defmethod format-name ((fmt raw-words-format)) :raw-words)

(defmethod read-container ((fmt raw-words-format) octets &key (arch :ivory-rev4))
  (let* ((len (length octets))
         (stride (if (= (mod len 5) 0) 5
                     (if (= (mod len 8) 0) 8
                         (error ":raw-words length ~D is neither multiple of 5 nor 8" len))))
         (nwords (floor len stride))
         (words (make-array nwords)))
    (dotimes (i nwords)
      (let ((off (* i stride)))
        (setf (aref words i)
              (if (= stride 5)
                  (unpack-word-5bytes octets off)
                  (logior (u32-le-ref octets off)
                          (ash (logand (aref octets (+ off 4)) #xFF) 32))))))
    (make-ir-module
     :arch arch
     :format :raw-words
     :meta (list :stride stride)
     :sections (list (make-ir-section :name :code :vma 0 :words words)))))

(defmethod write-container ((fmt raw-words-format) module)
  (let* ((stride (or (getf (ir-module-meta module) :stride) 5))
         (out (make-octet-vector 64 :adjustable t :fill-pointer 0)))
    (dolist (sec (ir-module-sections module) out)
      (let ((words (ir-section-words sec)))
        (dotimes (i (length words))
          (let ((w (aref words i)))
            (if (= stride 5)
                (pack-word-5bytes w out)
                (progn
                  (push-u32-le (ivory-word-data w) out)
                  (vector-push-extend (logior (ash (ivory-word-cdr w) 6) (ivory-word-dtp w)) out)
                  (vector-push-extend 0 out)
                  (vector-push-extend 0 out)
                  (vector-push-extend 0 out)))))))))

(defmethod inspect-container ((fmt raw-words-format) &optional octets (stream *standard-output*))
  (let* ((len (length octets))
         (stride (if (= (mod len 5) 0) 5
                     (if (= (mod len 8) 0) 8 5)))
         (nwords (floor len stride))
         (meta (list :format :raw-words :bytes len :stride stride :words nwords)))
    (flet ((emit (out)
             (format out "Format : :raw-words~%")
             (format out "Bytes  : ~D (~D x ~D-byte words)~%" len nwords stride)))
      (if stream
          (progn (emit stream) meta)
          (values (with-output-to-string (s) (emit s)) meta)))))

(register-format (make-instance 'raw-words-format))
