;;; SPDX-License-Identifier: MIT
(in-package :cl-user)

(defun inspect-kernel-entry ()
  (with-open-file (in "docs/reference/macivory/fep/IFEP-Kernel" :element-type '(unsigned-byte 8))
    (let* ((len (file-length in))
           (bytes (make-array len :element-type '(unsigned-byte 8))))
      (read-sequence bytes in)
      (format t "=== Inspecting IFEP-Kernel around word 36443 (53563 - 17120) ===~%")
      (loop for i from 36440 to 36455 do
        (let* ((off (* i 5))
               (b0 (aref bytes off))
               (b1 (aref bytes (+ off 1)))
               (b2 (aref bytes (+ off 2)))
               (b3 (aref bytes (+ off 3)))
               (tag (aref bytes (+ off 4)))
               (cdr (ash tag -6))
               (dtp (logand tag #x3f))
               (data (+ (ash b0 24) (ash b1 16) (ash b2 8) b3)))
          (format t "Word ~5D (ROM rel 0o~O): cdr=~D dtp=#o~2,'0O data=#x~8,'0X~%"
                  i (+ #o777400000 (+ 17120 i)) cdr dtp data))))))

(inspect-kernel-entry)
(quit)
