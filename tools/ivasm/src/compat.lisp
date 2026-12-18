;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: IVASM.COMPAT; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; compat.lisp — Portability shim across SBCL, ECL, and CLISP (strict ANSI CL).

(in-package "IVASM.COMPAT")

(defmacro define-constant (name value &optional doc)
  `(defvar ,name ,value ,@(when doc (list doc))))

(defun command-line-arguments ()
  "Return list of CLI arguments passed after the program/script name."
  #+sbcl
  (let ((args (cdr sb-ext:*posix-argv*)))
    (if (and args (string= (car args) "--"))
        (cdr args)
        args))
  #+ecl
  (let* ((raw (cdr (ext:command-args)))
         (pos (position "--" raw :test #'string=)))
    (if pos (nthcdr (1+ pos) raw) raw))
  #+clisp
  (copy-list ext:*args*)
  #-(or sbcl ecl clisp)
  nil)

(defun exit-process (&optional (code 0))
  "Terminate the Common Lisp process with integer exit status CODE."
  #+sbcl (sb-ext:exit :code code)
  #+ecl (ext:quit code)
  #+clisp (ext:exit code)
  #+genera (return-from exit-process code)
  #-(or sbcl ecl clisp genera) (error "exit-process not implemented (code ~D)" code))

(defun get-env (name)
  "Return environment variable string NAME or NIL."
  #+sbcl (sb-ext:posix-getenv name)
  #+ecl (ext:getenv name)
  #+clisp (ext:getenv name)
  #-(or sbcl ecl clisp) (progn (declare (ignore name)) nil))

(defun make-octet-vector (length &key (initial-element 0) adjustable fill-pointer)
  (if (or adjustable fill-pointer)
      (make-array length
                  :element-type '(unsigned-byte 8)
                  :initial-element initial-element
                  :adjustable t
                  :fill-pointer (if (eq fill-pointer t) length fill-pointer))
      (make-array length
                  :element-type '(unsigned-byte 8)
                  :initial-element initial-element)))

(defun ensure-parent-dir (pathname)
  "Ensure parent directories of PATHNAME exist (portable across ANSI CL and Genera)."
  #-genera (ensure-directories-exist pathname)
  #+genera (ignore-errors (fs:create-directories-recursively pathname))
  pathname)

(defun read-file-octets (pathname)
  "Read entire binary file into a simple (unsigned-byte 8) vector."
  (with-open-file (in pathname
                      :direction :input
                      :element-type '(unsigned-byte 8))
    #-genera
    (let* ((len (file-length in))
           (buf (make-octet-vector len)))
      (let ((n (read-sequence buf in)))
        (unless (= n len)
          (error "Short read on ~A: expected ~D bytes, got ~D" pathname len n)))
      buf)
    #+genera
    (let ((len (ignore-errors (file-length in))))
      (if (and (integerp len) (>= len 0))
          (let ((buf (make-octet-vector len)))
            (dotimes (i len buf)
              (let ((b (read-byte in nil nil)))
                (unless b
                  (error "Short read on ~A: expected ~D bytes, got ~D" pathname len i))
                (setf (aref buf i) b))))
          (let ((buf (make-octet-vector 4096 :adjustable t :fill-pointer 0)))
            (loop for b = (read-byte in nil nil)
                  while b
                  do (vector-push-extend b buf))
            buf)))))

(defun write-file-octets (pathname octets)
  "Write an octet vector to PATHNAME, overwriting if present."
  (ensure-parent-dir pathname)
  (with-open-file (out pathname
                       :direction :output
                       :if-exists :supersede
                       :if-does-not-exist :create
                       :element-type '(unsigned-byte 8))
    #-genera (write-sequence octets out)
    #+genera (let ((n (length octets)))
               (dotimes (i n)
                 (write-byte (aref octets i) out))))
  pathname)

(defun u16-le-ref (octets offset)
  (logior (aref octets offset)
          (ash (aref octets (+ offset 1)) 8)))

(defun u32-le-ref (octets offset)
  (logior (aref octets offset)
          (ash (aref octets (+ offset 1)) 8)
          (ash (aref octets (+ offset 2)) 16)
          (ash (aref octets (+ offset 3)) 24)))

(defun push-u16-le (val vec)
  (vector-push-extend (ldb (byte 8 0) val) vec)
  (vector-push-extend (ldb (byte 8 8) val) vec)
  vec)

(defun push-u32-le (val vec)
  (vector-push-extend (ldb (byte 8 0) val) vec)
  (vector-push-extend (ldb (byte 8 8) val) vec)
  (vector-push-extend (ldb (byte 8 16) val) vec)
  (vector-push-extend (ldb (byte 8 24) val) vec)
  vec)

(defun octets-to-ascii (octets &optional (start 0) (end (length octets)))
  (let ((s (make-string (- end start))))
    (loop for i from start below end
          for j from 0
          do (let ((b (aref octets i)))
               (setf (char s j)
                     #+genera
                     (case b
                       (10 #\Return)
                       (9  #\Tab)
                       (12 #\Page)
                       (8  #\Backspace)
                       (otherwise (code-char b)))
                     #-genera
                     (code-char b))))
    s))

(defun ascii-to-octets (str)
  (let* ((len (length str))
         (v (make-octet-vector len)))
    (dotimes (i len v)
      (let ((ch (char str i)))
        (setf (aref v i)
              #+genera
              (case ch
                (#\Return    10)
                (#\Tab       9)
                (#\Page      12)
                (#\Backspace 8)
                (otherwise   (logand (char-code ch) #xFF)))
              #-genera
              (logand (char-code ch) #xFF))))))

(defun octets-equal-p (a b)
  (and (= (length a) (length b))
       (loop for i from 0 below (length a)
             always (= (aref a i) (aref b i)))))
