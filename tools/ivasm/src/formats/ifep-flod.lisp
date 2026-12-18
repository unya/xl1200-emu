;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: IVASM.FORMATS; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; formats/ifep-flod.lisp — IFEP dynamic overlay (.flod) parser & emitter.
;;;;
;;;; Verified directly against genuine i328-info.flod.~24~:
;;;;   bytes[0..12]  = "IFEP overlayH" (13 bytes)
;;;;   bytes[13..15] = version (1), 0x00, 0x00
;;;;   bytes[16..23] = 8-byte Kernel Build UID (e.g. 5c 39 31 ae f3 e7 5a 93 for IFEP 328)
;;;;   offset 24..   = Command directory entries:
;;;;                     (u8 name_len, ASCII name, u8 doc_len, ASCII doc, u32 LE entry_vma)*
;;;;                   terminated by a single 0x00 byte.
;;;;   followed by   = Section records (identical to IFEP prom):
;;;;                     (u32 LE vma_base, u32 LE word_count, word_count * 5B LE, u32 LE sum)
;;;;                   terminated by 8-byte sentinel (#xFFFFFFFF, #xFFFFFFFF).

(in-package "IVASM.FORMATS")

(defclass ifep-flod-format (binary-format) ())

(defmethod format-name ((fmt ifep-flod-format)) :ifep-flod)

(defun bytes-to-uid-hex (octets start)
  (string-downcase
   (with-output-to-string (s)
     (dotimes (i 8)
       (format s "~2,'0X" (aref octets (+ start i)))))))

(defun parse-uid-bytes (uid)
  "Accept either 8-byte list, 16-hex-char string, or 64-bit big-endian integer."
  (cond
    ((and (listp uid) (= (length uid) 8)) uid)
    ((stringp uid)
     (let ((s (if (and (>= (length uid) 2) (string-equal (subseq uid 0 2) "0x"))
                  (subseq uid 2) uid)))
       (unless (= (length s) 16)
         (error "Kernel UID hex string must be 16 hex chars, got ~S" uid))
       (loop for i from 0 below 8
             collect (parse-integer s :start (* i 2) :end (+ (* i 2) 2) :radix 16))))
    ((integerp uid)
     (loop for shift from 56 downto 0 by 8
           collect (ldb (byte 8 shift) uid)))
    (t (error "Invalid :kernel-uid specification: ~S" uid))))

(defmethod read-container ((fmt ifep-flod-format) octets &key (arch :ivory-rev4))
  (let ((len (length octets)))
    (when (< len 33)
      (error ".flod overlay too short (~D bytes)" len))
    (let ((magic (octets-to-ascii octets 0 13)))
      (unless (string= magic "IFEP overlayH")
        (error "Invalid .flod magic ~S (expected \"IFEP overlayH\")" magic)))
    (let* ((ver (aref octets 13))
           (hdr-pad (list (aref octets 14) (aref octets 15)))
           (uid-bytes (loop for i from 16 below 24 collect (aref octets i)))
           (uid-hex (bytes-to-uid-hex octets 16))
           (pos 24)
           (commands nil)
           (sections nil)
           (sec-idx 0))
      ;; Command directory table
      (loop
        (when (>= pos len)
          (error "Truncated .flod command directory at offset ~D" pos))
        (let ((name-len (aref octets pos)))
          (incf pos)
          (when (= name-len 0)
            (return))
          (when (> (+ pos name-len 1) len)
            (error "Truncated .flod command name at offset ~D" pos))
          (let* ((name (octets-to-ascii octets pos (+ pos name-len)))
                 (_ (incf pos name-len))
                 (doc-len (aref octets pos)))
            (declare (ignore _))
            (incf pos)
            (when (> (+ pos doc-len 4) len)
              (error "Truncated .flod command doc/entry at offset ~D" pos))
            (let* ((doc (octets-to-ascii octets pos (+ pos doc-len)))
                   (_2 (incf pos doc-len))
                   (entry (u32-le-ref octets pos)))
              (declare (ignore _2))
              (incf pos 4)
              (push (list :name name :doc doc :entry entry) commands)))))
      ;; Section records
      (loop
        (when (> (+ pos 8) len)
          (error "Truncated .flod section header at offset ~D" pos))
        (let ((vma (u32-le-ref octets pos))
              (wcount (u32-le-ref octets (+ pos 4))))
          (incf pos 8)
          (when (and (= vma #xFFFFFFFF) (= wcount #xFFFFFFFF))
            (return))
          (let ((pbytes (* wcount 5)))
            (when (> (+ pos pbytes 4) len)
              (error "Truncated .flod section ~D payload at offset ~D" sec-idx pos))
            (let ((calc (compute-ifep-prom-checksum octets pos pbytes))
                  (stored (u32-le-ref octets (+ pos pbytes))))
              (unless (= calc stored)
                (error ".flod section ~D checksum mismatch: calc=#x~8,'0X stored=#x~8,'0X"
                       sec-idx calc stored)))
            (let ((words (make-array wcount)))
              (dotimes (i wcount)
                (setf (aref words i) (unpack-word-5bytes octets (+ pos (* i 5)))))
              (push (make-ir-section :name (intern (format nil "OVERLAY-~D" sec-idx) :keyword)
                                     :vma vma
                                     :words words)
                    sections))
            (incf pos (+ pbytes 4))
            (incf sec-idx))))
      (make-ir-module
       :arch arch
       :format :ifep-flod
       :meta (list :version ver
                   :header-pad hdr-pad
                   :kernel-uid uid-hex
                   :kernel-uid-bytes uid-bytes
                   :commands (nreverse commands))
       :sections (nreverse sections)))))

(defmethod write-container ((fmt ifep-flod-format) module)
  (let* ((meta (ir-module-meta module))
         (ver (or (getf meta :version) 1))
         (hdr-pad (or (getf meta :header-pad) '(0 0)))
         (uid-bytes (parse-uid-bytes (or (getf meta :kernel-uid-bytes)
                                         (getf meta :kernel-uid)
                                         "5c3931aef3e75a93")))
         (commands (getf meta :commands))
         (out (make-octet-vector 512 :adjustable t :fill-pointer 0)))
    ;; Header: "IFEP overlayH" + ver + pad + 8-byte UID
    (let ((magic (ascii-to-octets "IFEP overlayH")))
      (dotimes (i 13) (vector-push-extend (aref magic i) out)))
    (vector-push-extend (logand ver #xFF) out)
    (vector-push-extend (logand (or (first hdr-pad) 0) #xFF) out)
    (vector-push-extend (logand (or (second hdr-pad) 0) #xFF) out)
    (dolist (b uid-bytes)
      (vector-push-extend (logand b #xFF) out))
    ;; Command directory
    (dolist (cmd commands)
      (let* ((name (or (getf cmd :name) ""))
             (doc (or (getf cmd :doc) ""))
             (entry (or (getf cmd :entry) 0))
             (nb (ascii-to-octets name))
             (db (ascii-to-octets doc)))
        (vector-push-extend (length nb) out)
        (dotimes (i (length nb)) (vector-push-extend (aref nb i) out))
        (vector-push-extend (length db) out)
        (dotimes (i (length db)) (vector-push-extend (aref db i) out))
        (push-u32-le entry out)))
    (vector-push-extend 0 out)
    ;; Checksummed sections
    (dolist (sec (ir-module-sections module))
      (let* ((words (ir-section-words sec))
             (wcount (length words)))
        (push-u32-le (ir-section-vma sec) out)
        (push-u32-le wcount out)
        (let ((payload-start (fill-pointer out)))
          (dotimes (i wcount)
            (pack-word-5bytes (aref words i) out))
          (push-u32-le (compute-ifep-prom-checksum out payload-start (* wcount 5)) out))))
    ;; Sentinel (#xFFFFFFFF, #xFFFFFFFF)
    (push-u32-le #xFFFFFFFF out)
    (push-u32-le #xFFFFFFFF out)
    out))

(defmethod inspect-container ((fmt ifep-flod-format) &optional octets (stream *standard-output*))
  (let* ((mod (read-container fmt octets))
         (meta (ir-module-meta mod))
         (commands (getf meta :commands))
         (sections (ir-module-sections mod))
         (report-meta (list :format :ifep-flod
                            :version (getf meta :version)
                            :bytes (length octets)
                            :kernel-uid (getf meta :kernel-uid)
                            :commands (length commands)
                            :sections (length sections))))
    (flet ((emit (out)
             (format out "Format     : :ifep-flod (IFEP overlayH v~D)~%" (getf meta :version))
             (format out "Total bytes: ~D~%" (length octets))
             (format out "Kernel UID : ~A~%" (getf meta :kernel-uid))
             (format out "Commands (~D):~%" (length commands))
             (dolist (cmd commands)
               (format out "  ~S -> #x~8,'0X  doc=~S~%"
                       (getf cmd :name) (getf cmd :entry) (getf cmd :doc)))
             (format out "Sections (~D):~%" (length sections))
             (dolist (sec sections)
               (let ((n (length (ir-section-words sec))))
                 (format out "  ~A: VMA #x~8,'0X .. #x~8,'0X (~D words)~%"
                         (ir-section-name sec) (ir-section-vma sec) (+ (ir-section-vma sec) n) n)))))
      (if stream
          (progn (emit stream) report-meta)
          (values (with-output-to-string (s) (emit s)) report-meta)))))

(register-format (make-instance 'ifep-flod-format))
