;;; SPDX-License-Identifier: MIT
(in-package :cl-user)

(defun decode-words (filename)
  (with-open-file (in filename :element-type '(unsigned-byte 8))
    (let* ((len (file-length in))
           (bytes (make-array len :element-type '(unsigned-byte 8))))
      (read-sequence bytes in)
      (format t "~A: ~D bytes (~D words)~%" filename len (/ len 5))
      (dotimes (i 20)
        (let* ((off (* i 5))
               (b0 (aref bytes off))
               (b1 (aref bytes (+ off 1)))
               (b2 (aref bytes (+ off 2)))
               (b3 (aref bytes (+ off 3)))
               (tag (aref bytes (+ off 4)))
               (cdr (ash tag -6))
               (dtp (logand tag #x3f))
               (data (+ (ash b0 24) (ash b1 16) (ash b2 8) b3)))
          (format t "Word ~3D: cdr=~D dtp=#o~2,'0O data=#x~8,'0X [~C~C~C~C]~%"
                  i cdr dtp data
                  (if (and (>= b0 32) (<= b0 126)) (code-char b0) #\.)
                  (if (and (>= b1 32) (<= b1 126)) (code-char b1) #\.)
                  (if (and (>= b2 32) (<= b2 126)) (code-char b2) #\.)
                  (if (and (>= b3 32) (<= b3 126)) (code-char b3) #\.)))))))

(format t "=== Device-PROM ===~%")
(decode-words "docs/reference/macivory/fep/Device-PROM")

(format t "~%=== IFEP-Kernel ===~%")
(decode-words "docs/reference/macivory/fep/IFEP-Kernel")

(quit)
