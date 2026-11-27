;;; SPDX-License-Identifier: MIT
(in-package :cl-user)

(defun decode-instructions (bytes start-word end-word)
  (loop for i from start-word to end-word do
    (let* ((off (* i 5))
           (b0 (aref bytes off))
           (b1 (aref bytes (+ off 1)))
           (b2 (aref bytes (+ off 2)))
           (b3 (aref bytes (+ off 3)))
           (tag (aref bytes (+ off 4)))
           (cdr (ash tag -6))
           (dtp (logand tag #x3f))
           (data (+ (ash b0 24) (ash b1 16) (ash b2 8) b3))
           (even-inst (logand data #x3ffff))
           (odd-inst (ash data -18)))
      (if (>= dtp #o60)
          (format t "Word ~4X (0o~7,'0O): cdr=~D dtp=#o~2,'0O | Even: op=#o~3,'0O m=~D off=~3D | Odd: op=#o~3,'0O m=~D off=~3D~%"
                  i (+ #o777400000 i) cdr dtp
                  (ldb (byte 10 8) even-inst) (ldb (byte 2 6) even-inst) (ldb (byte 6 0) even-inst)
                  (ldb (byte 10 8) odd-inst) (ldb (byte 2 6) odd-inst) (ldb (byte 6 0) odd-inst))
          (format t "Word ~4X (0o~7,'0O): cdr=~D dtp=#o~2,'0O data=#x~8,'0X (~D)~%"
                  i (+ #o777400000 i) cdr dtp data data)))))

(with-open-file (in "docs/reference/macivory/fep/Device-PROM" :element-type '(unsigned-byte 8))
  (let* ((len (file-length in))
         (bytes (make-array len :element-type '(unsigned-byte 8))))
    (read-sequence bytes in)
    (format t "=== Device-PROM around 0x2180 (LABL check) ===~%")
    (decode-instructions bytes #x2175 #x21a5)
    (format t "~%=== Device-PROM around 0x23D0 (FEPF / FEPP check) ===~%")
    (decode-instructions bytes #x23d0 #x2400)))

(quit)
