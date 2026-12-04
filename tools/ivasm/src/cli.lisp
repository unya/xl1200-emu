;;;; SPDX-License-Identifier: MIT
;;;; cli.lisp — Command-line interface for tools/ivasm/ (asm, disasm, inspect, unbin, verify-roundtrip, split-prom, join-prom).

(in-package #:ivasm.cli)

(defun parse-format-arg (s)
  (let ((k (string-upcase s)))
    (cond
      ((member k '("RAW" "RAW-WORDS" ":RAW-WORDS") :test #'string=) :raw-words)
      ((member k '("PROM" "IFEP-PROM" ":IFEP-PROM") :test #'string=) :ifep-prom)
      ((member k '("FEP" "IFEP-FEP" ":IFEP-FEP") :test #'string=) :ifep-fep)
      ((member k '("FLOD" "IFEP-FLOD" ":IFEP-FLOD") :test #'string=) :ifep-flod)
      ((member k '("IBIN" "IBIN-FASL" ":IBIN-FASL") :test #'string=) :ibin-fasl)
      (t (error "Unknown format: ~A (expected raw-words, ifep-prom, ifep-fep, ifep-flod, ibin-fasl)" s)))))

(defun detect-format-from-octets (octets)
  (let ((len (length octets)))
    (cond
      ((and (>= len 13) (string= (octets-to-ascii octets 0 13) "IFEP overlayH")) :ifep-flod)
      ((and (>= len 9) (string= (octets-to-ascii octets 0 9) "IFEP prom")) :ifep-prom)
      ((and (>= len 4) (= (u16-le-ref octets 0) #xF013)) :ibin-fasl)
      ((and (>= len 1280) (= (mod len 1280) 0) (= (aref octets 0) #x48)) :ifep-fep)
      (t :raw-words))))

(defun print-usage ()
  (format t "Usage: ivasm <command> [options]~%~%")
  (format t "Commands:~%")
  (format t "  asm <in.lisp> -o <out.bin> [--format <fmt>] [--split-lo <115988> --split-hi <115989>]~%")
  (format t "  disasm <in.bin> [-o <out.lisp>] [--format <fmt>]~%")
  (format t "  inspect <in.bin> [--format <fmt>]~%")
  (format t "  unbin <in.ibin> [-o <out.unbin>]~%")
  (format t "  verify-roundtrip <in.bin> [--format <fmt>]~%")
  (format t "  split-prom <in.dump> <out-lo-115988> <out-hi-115989>~%")
  (format t "  join-prom <in-lo-115988> <in-hi-115989> -o <out.dump>~%"))

(defun get-opt (args flag &optional default)
  (let ((pos (position flag args :test #'string=)))
    (if (and pos (< (1+ pos) (length args)))
        (nth (1+ pos) args)
        default)))

(defun cmd-asm (args)
  (let* ((in-path (first args))
         (out-path (get-opt args "-o"))
         (fmt-str (get-opt args "--format"))
         (lo-path (get-opt args "--split-lo"))
         (hi-path (get-opt args "--split-hi")))
    (unless (and in-path (or out-path (and lo-path hi-path)))
      (error "Usage: ivasm asm <in.lisp> -o <out.bin> [--split-lo <lo> --split-hi <hi>]"))
    (multiple-value-bind (mod octets)
        (assemble-file in-path :format-override (when fmt-str (parse-format-arg fmt-str)))
      (declare (ignore mod))
      (when out-path
        (write-file-octets out-path octets)
        (format t "Assembled ~A -> ~A (~D bytes)~%" in-path out-path (length octets)))
      (when (and lo-path hi-path)
        (multiple-value-bind (lo hi) (split-ifep-prom-octets octets)
          (write-file-octets lo-path lo)
          (write-file-octets hi-path hi)
          (format t "Split EPROMs -> ~A (~D B) + ~A (~D B)~%"
                  lo-path (length lo) hi-path (length hi)))))))

(defun cmd-disasm (args)
  (let* ((in-path (first args))
         (out-path (get-opt args "-o"))
         (fmt-str (get-opt args "--format"))
         (octets (read-file-octets in-path))
         (fmt (if fmt-str (parse-format-arg fmt-str) (detect-format-from-octets octets)))
         (mod (disassemble-container octets :format fmt))
         (text (disassemble-to-string mod)))
    (if out-path
        (progn
          (ensure-directories-exist out-path)
          (with-open-file (out out-path :direction :output :if-exists :supersede :if-does-not-exist :create)
            (write-string text out))
          (format t "Disassembled ~A (~S) -> ~A~%" in-path fmt out-path))
        (write-string text *standard-output*))))

(defun cmd-inspect (args)
  (let* ((in-path (first args))
         (fmt-str (get-opt args "--format"))
         (octets (read-file-octets in-path))
         (fmt (if fmt-str (parse-format-arg fmt-str) (detect-format-from-octets octets))))
    (inspect-container (find-format fmt) octets *standard-output*)))

(defun cmd-unbin (args)
  (let* ((in-path (first args))
         (out-path (get-opt args "-o")))
    (unless in-path
      (error "Usage: ivasm unbin <in.ibin> [-o <out.unbin>]"))
    (let ((octets (read-file-octets in-path)))
      (if out-path
          (progn
            (ensure-directories-exist out-path)
            (with-open-file (out out-path :direction :output :if-exists :supersede :if-does-not-exist :create)
              (unbin-container octets out :pathname in-path))
            (format t "Unbinned ~A -> ~A~%" in-path out-path))
          (unbin-container octets *standard-output* :pathname in-path)))))

(defun cmd-verify-roundtrip (args)
  (let* ((in-path (first args))
         (fmt-str (get-opt args "--format"))
         (orig (read-file-octets in-path))
         (fmt (if fmt-str (parse-format-arg fmt-str) (detect-format-from-octets orig)))
         (mod (disassemble-container orig :format fmt))
         (src (disassemble-to-string mod)))
    (multiple-value-bind (mod2 rebuilt) (assemble-string src :format-override fmt)
      (declare (ignore mod2))
      (if (octets-equal-p orig rebuilt)
          (format t "OK verify-roundtrip ~A (~S, ~D bytes, 0 diffs)~%" in-path fmt (length orig))
          (let ((first-diff (loop for i from 0 below (min (length orig) (length rebuilt))
                                  when (/= (aref orig i) (aref rebuilt i))
                                  return i)))
            (error "Round-trip mismatch on ~A: orig=~D bytes rebuilt=~D bytes first-diff=~S"
                   in-path (length orig) (length rebuilt) first-diff))))))

(defun cmd-split-prom (args)
  (destructuring-bind (in-path lo-path hi-path) args
    (let ((octets (read-file-octets in-path)))
      (multiple-value-bind (lo hi) (split-ifep-prom-octets octets)
        (write-file-octets lo-path lo)
        (write-file-octets hi-path hi)
        (format t "Split ~A -> ~A (~D B) + ~A (~D B)~%"
                in-path lo-path (length lo) hi-path (length hi))))))

(defun cmd-join-prom (args)
  (let ((lo-path (first args))
        (hi-path (second args))
        (out-path (get-opt args "-o")))
    (unless (and lo-path hi-path out-path)
      (error "Usage: ivasm join-prom <lo-115988> <hi-115989> -o <out.dump>"))
    (let ((combined (join-ifep-prom-octets (read-file-octets lo-path)
                                           (read-file-octets hi-path))))
      (write-file-octets out-path combined)
      (format t "Joined ~A + ~A -> ~A (~D bytes)~%"
              lo-path hi-path out-path (length combined)))))

(defun main (&optional (args (command-line-arguments)))
  (handler-case
      (let ((cmd (first args))
            (rest (cdr args)))
        (cond
          ((or (null cmd) (member cmd '("-h" "--help" "help") :test #'string=))
           (print-usage)
           (exit-process 0))
          ((string= cmd "asm") (cmd-asm rest) (exit-process 0))
          ((string= cmd "disasm") (cmd-disasm rest) (exit-process 0))
          ((string= cmd "inspect") (cmd-inspect rest) (exit-process 0))
          ((string= cmd "unbin") (cmd-unbin rest) (exit-process 0))
          ((string= cmd "verify-roundtrip") (cmd-verify-roundtrip rest) (exit-process 0))
          ((string= cmd "split-prom") (cmd-split-prom rest) (exit-process 0))
          ((string= cmd "join-prom") (cmd-join-prom rest) (exit-process 0))
          (t
           (format *error-output* "Unknown command: ~A~%" cmd)
           (print-usage)
           (exit-process 2))))
    (error (e)
      (format *error-output* "ivasm error: ~A~%" e)
      (exit-process 1))))
