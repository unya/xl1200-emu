;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: DOC-CONVERT.COMPAT; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; compat.lisp — Portable ANSI CL helpers across SBCL, ECL, and CLISP.

(in-package "DOC-CONVERT.COMPAT")

(defun command-line-arguments ()
  "Return list of CLI arguments passed after the launcher '--'."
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
  #-(or sbcl ecl clisp) (error "exit-process not implemented (code ~D)" code))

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
  (ensure-directories-exist pathname)
  pathname)

(defun read-file-octets (pathname)
  "Read entire binary file into a simple (unsigned-byte 8) vector."
  (with-open-file (in pathname
                      :direction :input
                      :element-type '(unsigned-byte 8))
    (let* ((len (file-length in))
           (buf (make-octet-vector len))
           (n (read-sequence buf in)))
      (unless (= n len)
        (error "Short read on ~A: expected ~D bytes, got ~D" pathname len n))
      buf)))

(defun write-file-octets (pathname octets)
  "Write an octet vector to PATHNAME, overwriting if present."
  (ensure-parent-dir pathname)
  (with-open-file (out pathname
                       :direction :output
                       :if-exists :supersede
                       :if-does-not-exist :create
                       :element-type '(unsigned-byte 8))
    (write-sequence octets out))
  pathname)

(defun write-utf8-file (pathname string)
  "Write STRING to PATHNAME encoded as UTF-8."
  (ensure-parent-dir pathname)
  (with-open-file (out pathname
                       :direction :output
                       :if-exists :supersede
                       :if-does-not-exist :create
                       #+sbcl :external-format #+sbcl :utf-8
                       #+ecl :external-format #+ecl :utf-8
                       #+clisp :external-format #+clisp charset:utf-8)
    (write-string string out))
  pathname)

(defun pathname-as-directory (path)
  (let ((p (pathname path)))
    (if (or (pathname-name p) (pathname-type p))
        (let* ((ns (namestring p))
               (trimmed (string-right-trim "/" ns)))
          (pathname (concatenate 'string trimmed "/")))
        p)))

(defun directory-p (path)
  "Return true if PATH names an existing directory."
  #+sbcl
  (let ((p (probe-file path)))
    (and p (null (pathname-name p)) (null (pathname-type p))))
  #+ecl
  (let ((p (probe-file path)))
    (and p (null (pathname-name p)) (null (pathname-type p))))
  #+clisp
  (let ((d (ignore-errors (ext:probe-directory (pathname-as-directory path)))))
    (not (null d)))
  #-(or sbcl ecl clisp)
  (let ((p (probe-file path)))
    (and p (null (pathname-name p)) (null (pathname-type p)))))

(defun string-prefix-p (prefix str)
  (and (<= (length prefix) (length str))
       (string= prefix str :end2 (length prefix))))

(defun string-suffix-p (suffix str)
  (let ((slen (length suffix))
        (len (length str)))
    (and (<= slen len)
         (string= suffix str :start2 (- len slen)))))

(defun sab-filename-p (path)
  "Return true if PATH looks like a Symbolics .sab file (e.g. foo.sab, foo.sab.~8~, foo.sab.10)."
  (let* ((ns (namestring path))
         (slash (position #\/ ns :from-end t))
         (base (string-downcase (if slash (subseq ns (1+ slash)) ns))))
    (or (string-suffix-p ".sab" base)
        (not (null (search ".sab." base))))))

(defun list-directory-entries (dir)
  "Return immediate files and subdirectories of DIR."
  (let ((d (pathname-as-directory dir)))
    #+sbcl
    (directory (make-pathname :name :wild :type :wild :defaults d))
    #+ecl
    (directory (make-pathname :name :wild :type :wild :defaults d))
    #+clisp
    (append (directory (make-pathname :name :wild :type :wild :defaults d))
            (directory (merge-pathnames (make-pathname :directory '(:relative :wild)) d)))
    #-(or sbcl ecl clisp)
    (directory (make-pathname :name :wild :type :wild :defaults d))))

(defun walk-sab-files (path)
  "Recursively collect all .sab files under PATH (or return (list path) if PATH is a file),
sorted deterministically by namestring."
  (let ((results '()))
    (labels ((visit (p)
               (cond
                 ((directory-p p)
                  (dolist (entry (list-directory-entries p))
                    (visit entry)))
                 ((sab-filename-p p)
                  (push (truename p) results)))))
      (if (directory-p path)
          (visit path)
          (push (truename path) results)))
    (sort results #'string< :key #'namestring)))

(defun find-defbooks-file (dir)
  "Search DIR and its parent for a defbooks.lisp* file, returning the highest version or NIL."
  (when (directory-p dir)
    (let* ((d (pathname-as-directory dir))
           (parent (make-pathname :directory (butlast (pathname-directory d))
                                  :name nil :type nil :defaults d))
           (candidates '()))
      (dolist (search-dir (list d parent))
        (when (and search-dir (directory-p search-dir))
          (dolist (e (list-directory-entries search-dir))
            (unless (directory-p e)
              (let* ((ns (namestring e))
                     (slash (position #\/ ns :from-end t))
                     (base (string-downcase (if slash (subseq ns (1+ slash)) ns))))
                (when (string-prefix-p "defbooks.lisp" base)
                  (push e candidates)))))))
      (car (sort candidates #'string> :key #'namestring)))))

(defun string-trim-ws (str)
  (string-trim '(#\Space #\Tab #\Newline #\Return #\Page) str))

(defun string-split (str delimiter)
  (let ((res '())
        (start 0)
        (len (length str)))
    (loop for pos = (position delimiter str :start start)
          do (if pos
                 (progn
                   (push (subseq str start pos) res)
                   (setf start (1+ pos)))
                 (progn
                   (push (subseq str start len) res)
                   (return))))
    (nreverse res)))

(defun string-join (strings sep)
  (with-output-to-string (out)
    (loop for (s . rest) on strings
          do (write-string s out)
             (when rest (write-string sep out)))))

(defun replace-all (str old new)
  (if (zerop (length old))
      str
      (with-output-to-string (out)
        (let ((olen (length old))
              (start 0))
          (loop for pos = (search old str :start2 start)
                do (if pos
                       (progn
                         (write-string str out :start start :end pos)
                         (write-string new out)
                         (setf start (+ pos olen)))
                       (progn
                         (write-string str out :start start)
                         (return))))))))

(defun slugify (text)
  "Convert TEXT into a deterministic lowercase ASCII anchor slug."
  (let ((out (make-string-output-stream))
        (prev-dash t))
    (loop for ch across (string-downcase text)
          do (cond
               ((or (and (char>= ch #\a) (char<= ch #\z))
                    (and (char>= ch #\0) (char<= ch #\9)))
                (write-char ch out)
                (setf prev-dash nil))
               ((not prev-dash)
                (write-char #\- out)
                (setf prev-dash t))))
    (let ((s (string-right-trim "-" (get-output-stream-string out))))
      (if (zerop (length s)) "section" s))))
