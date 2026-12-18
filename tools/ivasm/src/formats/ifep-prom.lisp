;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: IVASM.FORMATS; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; formats/ifep-prom.lisp — IFEP prom container (rom.dump + split low/high 64 KiB 115988/115989).
;;;; Verified 1:1 against emu/src/loader.c:55-329.

(in-package "IVASM.FORMATS")

(defclass ifep-prom-format (binary-format) ())

(defmethod format-name ((fmt ifep-prom-format)) :ifep-prom)

(define-constant +ifep-prom-chip-bytes+ 65536)

(defun compute-ifep-prom-checksum (octets start length)
  "Unsigned 32-bit additive sum (mod 2^32) of raw 5-byte payload bytes."
  (let ((sum 0))
    (loop for i from start below (+ start length)
          do (setf sum (logand (+ sum (aref octets i)) #xFFFFFFFF)))
    sum))

(defun split-ifep-prom-octets (combined)
  "Split combined IFEP prom image into sequential Low 64 KiB (115988) and High 64 KiB (115989)."
  (let ((lo (make-octet-vector +ifep-prom-chip-bytes+ :initial-element 0))
        (hi (make-octet-vector +ifep-prom-chip-bytes+ :initial-element 0))
        (len (length combined)))
    (when (> len (* 2 +ifep-prom-chip-bytes+))
      (error "IFEP prom image (~D bytes) exceeds 128 KiB (2 x 64 KiB EPROMs)" len))
    (dotimes (i (min len +ifep-prom-chip-bytes+))
      (setf (aref lo i) (aref combined i)))
    (when (> len +ifep-prom-chip-bytes+)
      (loop for i from +ifep-prom-chip-bytes+ below len
            do (setf (aref hi (- i +ifep-prom-chip-bytes+)) (aref combined i))))
    (values lo hi)))

(defun join-ifep-prom-octets (lo hi)
  "Join sequential Low 64 KiB (115988) and High 64 KiB (115989) EPROM images."
  (unless (= (length lo) +ifep-prom-chip-bytes+)
    (error "Low EPROM chip must be exactly ~D bytes, got ~D" +ifep-prom-chip-bytes+ (length lo)))
  (let* ((total (+ (length lo) (length hi)))
         (out (make-octet-vector total)))
    (dotimes (i (length lo))
      (setf (aref out i) (aref lo i)))
    (dotimes (i (length hi))
      (setf (aref out (+ (length lo) i)) (aref hi i)))
    out))

(defmethod read-container ((fmt ifep-prom-format) octets &key (arch :ivory-rev4))
  (let ((len (length octets)))
    (when (< len 38)
      (error "IFEP prom image too short (~D bytes)" len))
    (let ((magic (octets-to-ascii octets 0 9)))
      (unless (string= magic "IFEP prom")
        (error "Invalid IFEP prom magic ~S (expected \"IFEP prom\")" magic)))
    (let* ((ver (u32-le-ref octets 9))
           (hdr-tail (loop for i from 13 below 30
                           collect (aref octets i)))
           (pos 30)
           (sections nil)
           (entry-vma nil)
           (sec-idx 0))
      (loop
        (when (> (+ pos 8) len)
          (error "Truncated IFEP prom section header at offset ~D" pos))
        (let ((vma (u32-le-ref octets pos))
              (wcount (u32-le-ref octets (+ pos 4))))
          (incf pos 8)
          (when (= wcount #xFFFFFFFF)
            (setf entry-vma vma)
            (return))
          (let ((pbytes (* wcount 5)))
            (when (> (+ pos pbytes 4) len)
              (error "Truncated IFEP prom section ~D payload at offset ~D" sec-idx pos))
            (let ((calc (compute-ifep-prom-checksum octets pos pbytes))
                  (stored (u32-le-ref octets (+ pos pbytes))))
              (unless (= calc stored)
                (error "IFEP prom section ~D checksum mismatch: calc=#x~8,'0X stored=#x~8,'0X"
                       sec-idx calc stored)))
            (let ((words (make-array wcount)))
              (dotimes (i wcount)
                (setf (aref words i) (unpack-word-5bytes octets (+ pos (* i 5)))))
              (push (make-ir-section :name (intern (format nil "SEC-~D" sec-idx) :keyword)
                                     :vma vma
                                     :words words)
                    sections))
            (incf pos (+ pbytes 4))
            (incf sec-idx))))
      (let ((tail-bytes (if (< pos len)
                            (loop for i from pos below len collect (aref octets i))
                            nil))
            (all-zero-tail t))
        (dolist (b tail-bytes)
          (unless (= b 0) (setf all-zero-tail nil)))
        (make-ir-module
         :arch arch
         :format :ifep-prom
         :entry entry-vma
         :meta (list :prom-version ver
                     :header-tail hdr-tail
                     :pad-to (when (> len pos) len)
                     :tail-non-zero (unless all-zero-tail tail-bytes))
         :sections (nreverse sections))))))

(defmethod write-container ((fmt ifep-prom-format) module)
  (let* ((meta (ir-module-meta module))
         (ver (or (getf meta :prom-version) 330))
         (hdr-tail (getf meta :header-tail))
         (hdr-words (getf meta :header-words))
         (pad-to (getf meta :pad-to))
         (tail-nz (getf meta :tail-non-zero))
         (entry (or (ir-module-entry module) 0))
         (out (make-octet-vector 1024 :adjustable t :fill-pointer 0)))
    ;; 30-byte header: 9-byte "IFEP prom" + LE u32 version at offset 9 (330 = 0x0000014A -> 'J')
    ;; + 17-byte header tail (offsets 13..29). Also accepts legacy string :prom-version + :header-words.
    (let ((magic (ascii-to-octets "IFEP prom")))
      (dotimes (i 9) (vector-push-extend (aref magic i) out)))
    (cond
      ((integerp ver)
       (push-u32-le ver out)
       (cond
         (hdr-tail
          (dotimes (i 17)
            (vector-push-extend (logand (or (nth i hdr-tail) 0) #xFF) out)))
         (hdr-words
          ;; Legacy 5 u32 words covered offsets 10..29; offsets 10..12 came from ver, so emit byte 13 + words 1..4
          (vector-push-extend (ldb (byte 8 24) (or (nth 0 hdr-words) 0)) out)
          (loop for i from 1 below 5
                do (push-u32-le (or (nth i hdr-words) 0) out)))
         (t
          (dotimes (i 17)
            (vector-push-extend 0 out)))))
      ((stringp ver)
       (vector-push-extend (logand (char-code (char ver 0)) #xFF) out)
       (let ((words (or hdr-words '(0 0 0 0 0))))
         (dotimes (i 5)
           (push-u32-le (or (nth i words) 0) out))))
      (t
       (error "Invalid :prom-version ~S (expected integer or string)" ver)))
    ;; Section records
    (dolist (sec (ir-module-sections module))
      (let* ((words (ir-section-words sec))
             (wcount (length words)))
        (push-u32-le (ir-section-vma sec) out)
        (push-u32-le wcount out)
        (let ((payload-start (fill-pointer out)))
          (dotimes (i wcount)
            (pack-word-5bytes (aref words i) out))
          (let ((ck (compute-ifep-prom-checksum out payload-start (* wcount 5))))
            (push-u32-le ck out)))))
    ;; Footer: entry_vma + 0xFFFFFFFF
    (push-u32-le entry out)
    (push-u32-le #xFFFFFFFF out)
    ;; Optional trailing bytes / padding
    (cond
      (tail-nz
       (dolist (b tail-nz) (vector-push-extend (logand b #xFF) out)))
      (pad-to
       (loop while (< (fill-pointer out) pad-to)
             do (vector-push-extend 0 out))))
    out))

(defmethod inspect-container ((fmt ifep-prom-format) &optional octets (stream *standard-output*))
  (let* ((mod (read-container fmt octets))
         (meta (ir-module-meta mod))
         (ver (getf meta :prom-version))
         (sections (ir-module-sections mod))
         (total-words (loop for sec in sections sum (length (ir-section-words sec))))
         (report-meta (list :format :ifep-prom
                            :version ver
                            :bytes (length octets)
                            :entry (ir-module-entry mod)
                            :sections (length sections)
                            :words total-words)))
    (flet ((emit (out)
             (format out "Format       : :ifep-prom (IFEP prom v~D)~%" ver)
             (format out "Total bytes  : ~D~%" (length octets))
             (format out "Entry VMA    : #x~8,'0X~%" (ir-module-entry mod))
             (format out "Header tail  : ~{#x~2,'0X~^ ~}~%"
                     (getf meta :header-tail))
             (format out "Sections (~D):~%" (length sections))
             (dolist (sec sections)
               (let ((n (length (ir-section-words sec))))
                 (format out "  ~A: VMA #x~8,'0X .. #x~8,'0X (~D words, ~D bytes)~%"
                         (ir-section-name sec)
                         (ir-section-vma sec)
                         (+ (ir-section-vma sec) n)
                         n (* n 5))))))
      (if stream
          (progn (emit stream) report-meta)
          (values (with-output-to-string (s) (emit s)) report-meta)))))

(register-format (make-instance 'ifep-prom-format))
