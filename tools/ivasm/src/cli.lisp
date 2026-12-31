;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: IVASM.CLI; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; cli.lisp — Command-line interface for tools/ivasm/ (asm, disasm, inspect, unbin, verify-roundtrip, split-prom, join-prom).

(in-package "IVASM.CLI")

(define-condition cli-usage-error (simple-error) ())

(defun usage-error (fmt &rest args)
  (error 'cli-usage-error :format-control fmt :format-arguments args))

(defun parse-format-arg (s)
  (let ((k (string-upcase s)))
    (cond
      ((member k '("RAW" "RAW-WORDS" ":RAW-WORDS") :test #'string=) :raw-words)
      ((member k '("PROM" "IFEP-PROM" ":IFEP-PROM") :test #'string=) :ifep-prom)
      ((member k '("FEP" "IFEP-FEP" ":IFEP-FEP") :test #'string=) :ifep-fep)
      ((member k '("FLOD" "IFEP-FLOD" ":IFEP-FLOD") :test #'string=) :ifep-flod)
      ((member k '("IBIN" "IBIN-FASL" ":IBIN-FASL" "FASL" "SYNC") :test #'string=) :ibin-fasl)
      ((member k '("VBIN" "VBIN-FASL" ":VBIN-FASL") :test #'string=) :vbin-fasl)
      ((member k '("VLOD" ":VLOD") :test #'string=) :vlod)
      ((member k '("ILOD" ":ILOD") :test #'string=) :ilod)
      (t (usage-error "Unknown format: ~A (expected raw-words, ifep-prom, ifep-fep, ifep-flod, ibin-fasl, vbin-fasl, vlod, ilod)" s)))))

(defun split-long-opt (arg)
  "If ARG is \"--flag=value\", return (values \"--flag\" \"value\" T); else (values ARG NIL NIL)."
  (if (and (>= (length arg) 3) (string= (subseq arg 0 2) "--"))
      (let ((eq-pos (position #\= arg)))
        (if eq-pos
            (values (subseq arg 0 eq-pos) (subseq arg (1+ eq-pos)) t)
            (values arg nil nil)))
      (values arg nil nil)))

(defun flag-like-p (arg)
  (and (> (length arg) 1) (char= (char arg 0) #\-)))

(defun print-usage (&optional (stream *standard-output*))
  (format stream "Usage: ivasm <command> [options]~%~%")
  (format stream "Commands:~%")
  (format stream "  asm <in.lisp> -o <out.bin> [--format <fmt>] [--split-lo <115988> --split-hi <115989>]~%")
  (format stream "  disasm <in.bin> [-o <out.lisp>] [--format <fmt>] [--vma <hex> --count <n>]~%")
  (format stream "  inspect <in.bin> [--format <fmt>]~%")
  (format stream "  unbin <in.ibin|.vbin|.sync> [-o <out>] [view & filter options]~%")
  (format stream "  disasm-asq <microload.ibin|.sync> [--list | --summary] [--record <idx|pat>] [--fn <pat>] [-o <out>]~%")
  (format stream "  asm-asq <in.lisp> [-o <out.bin>] [--scheme <out.scm>] [--disasm]~%")
  (format stream "  verify-roundtrip <in.bin> [--format <fmt>]~%")
  (format stream "  split-prom <in.dump> <out-lo-115988> <out-hi-115989>~%")
  (format stream "  join-prom <in-lo-115988> <in-hi-115989> -o <out.dump>~%~%")
  (format stream "unbin options:~%")
  (format stream "  (default)        Lossless SI:UNBIN-FILE wire dump + inline Ivory disassembly~%")
  (format stream "  --forms          Reconstructed compact Lisp top-level forms view~%")
  (format stream "  --disasm-only    Emit only compiled functions/methods with annotated disassembly~%")
  (format stream "  --summary        Fast table of contents (version, slots, records, functions, counts)~%")
  (format stream "  --fn <pattern>   Filter to functions/methods/forms matching <pattern>~%")
  (format stream "                   (case-insensitive substring or '*' glob; repeatable)~%")
  (format stream "  --no-annotate    Disable inline disassembly comments (constants/locals/ivars/branches)~%")
  (format stream "  -o <out>         Write output to file instead of stdout~%~%")
  (format stream "Note: --forms, --disasm-only, and --summary are mutually exclusive.~%~%")
  (format stream "Formats (auto-detected by magic bytes for inspect/disasm/verify-roundtrip):~%")
  (format stream "  raw-words, ifep-prom, ifep-fep, ifep-flod, ibin-fasl (.ibin / .vbin / .sync), vlod, ilod~%~%")
  (format stream "Examples:~%")
  (format stream "  ivasm inspect genera-original/sys.sct/ifep/i328-framethrower.sync.~~1~~~%")
  (format stream "  ivasm unbin probe.ibin --summary~%")
  (format stream "  ivasm unbin photon-hardware.ibin --forms -o photon-hardware.forms.lisp~%")
  (format stream "  ivasm unbin command-queue.ibin --disasm-only --fn '*QUEUE*' --fn 'START-SYNC'~%")
  (format stream "  ivasm unbin xl-io.ibin --disasm-only --no-annotate~%"))

(defun parse-simple-opts (args cmd-name &key value-flags)
  "Parse ARGS into (values positionals opt-alist help-p).
VALUE-FLAGS is a list of option strings (e.g. '(\"-o\" \"--format\")) that take 1 value."
  (let ((positionals nil)
        (opts nil)
        (end-opts nil))
    (loop while args
          do (let ((a (pop args)))
               (cond
                 (end-opts
                  (push a positionals))
                 ((string= a "--")
                  (setf end-opts t))
                 ((member a '("-h" "--help") :test #'string=)
                  (return-from parse-simple-opts (values nil nil t)))
                 (t
                  (multiple-value-bind (flag eq-val has-eq) (split-long-opt a)
                    (cond
                      ((member flag value-flags :test #'string=)
                       (let ((val (if has-eq
                                      eq-val
                                      (if args
                                          (pop args)
                                          (usage-error "Option ~A requires an argument" flag)))))
                         (push (cons flag val) opts)))
                      ((flag-like-p a)
                       (usage-error "Unknown option for ~A: ~A" cmd-name a))
                      (t
                       (push a positionals))))))))
    (values (nreverse positionals) (nreverse opts) nil)))

(defun opt-last (opts flag)
  (let ((found nil))
    (dolist (pair opts found)
      (when (string= (car pair) flag)
        (setf found (cdr pair))))))

(defun cmd-asm (args)
  (multiple-value-bind (pos opts help-p)
      (parse-simple-opts args "asm" :value-flags '("-o" "--format" "--split-lo" "--split-hi"))
    (when help-p
      (print-usage)
      (return-from cmd-asm))
    (let* ((in-path (first pos))
           (out-path (opt-last opts "-o"))
           (fmt-str (opt-last opts "--format"))
           (lo-path (opt-last opts "--split-lo"))
           (hi-path (opt-last opts "--split-hi")))
      (when (cdr pos)
        (usage-error "Unexpected extra argument(s) to asm: ~{~A~^ ~}" (cdr pos)))
      (unless (and in-path (or out-path (and lo-path hi-path)))
        (usage-error "Usage: ivasm asm <in.lisp> -o <out.bin> [--format <fmt>] [--split-lo <lo> --split-hi <hi>]"))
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
                    lo-path (length lo) hi-path (length hi))))))))

(defun parse-int-arg (s opt-name)
  "Parse decimal, #xHEX, 0xHEX, or #oOCTAL integer CLI argument."
  (let* ((u (string-upcase s))
         (val (cond
                ((and (>= (length u) 2) (or (string= u "0X" :end1 2) (string= u "#X" :end1 2)))
                 (ignore-errors (parse-integer u :start 2 :radix 16 :junk-allowed nil)))
                ((and (>= (length u) 2) (string= u "#O" :end1 2))
                 (ignore-errors (parse-integer u :start 2 :radix 8 :junk-allowed nil)))
                (t
                 (ignore-errors (parse-integer u :radix 10 :junk-allowed nil))))))
    (unless (and (integerp val) (>= val 0))
      (usage-error "Invalid integer for ~A: ~A" opt-name s))
    val))

(defun cmd-disasm (args)
  (multiple-value-bind (pos opts help-p)
      (parse-simple-opts args "disasm" :value-flags '("-o" "--format" "--vma" "--count"))
    (when help-p
      (print-usage)
      (return-from cmd-disasm))
    (when (or (null pos) (cdr pos))
      (usage-error "Usage: ivasm disasm <in.bin> [-o <out.lisp>] [--format <fmt>] [--vma <hex> --count <n>]"))
    (let* ((in-path (first pos))
           (out-path (opt-last opts "-o"))
           (fmt-str (opt-last opts "--format"))
           (vma-str (opt-last opts "--vma"))
           (count-str (opt-last opts "--count"))
           (octets (read-file-octets in-path))
           (fmt (if fmt-str (parse-format-arg fmt-str) (detect-format-from-octets octets)))
           (text
             (if (and vma-str (member fmt '(:vlod :ilod) :test #'eq))
                 (let* ((start-vma (parse-int-arg vma-str "--vma"))
                        (count (if count-str (parse-int-arg count-str "--count") 32))
                        (info (parse-world-lod octets))
                        (arch (if (eq fmt :vlod) :ivory-vlm :ivory-rev4)))
                   (multiple-value-bind (words mapped)
                       (world-lod-read-range octets info start-vma count)
                     (let ((mod (make-ir-module
                                 :arch arch
                                 :format fmt
                                 :meta (list :slice-vma start-vma :slice-count count :mapped-words mapped)
                                 :sections (list (make-ir-section :name :slice :vma start-vma :words words)))))
                       (disassemble-to-string mod))))
                 (let* ((arch (if (or (eq fmt :vlod) (eq fmt :vbin-fasl)) :ivory-vlm :ivory-rev4))
                        (mod (disassemble-container octets :format fmt :arch arch)))
                   (disassemble-to-string mod)))))
      (if out-path
          (progn
            (ensure-parent-dir out-path)
            (with-open-file (out out-path :direction :output :if-exists :supersede :if-does-not-exist :create)
              (write-string text out))
            (format t "Disassembled ~A (~S) -> ~A~%" in-path fmt out-path))
          (write-string text *standard-output*)))))

(defun cmd-inspect (args)
  (multiple-value-bind (pos opts help-p)
      (parse-simple-opts args "inspect" :value-flags '("--format"))
    (when help-p
      (print-usage)
      (return-from cmd-inspect))
    (when (or (null pos) (cdr pos))
      (usage-error "Usage: ivasm inspect <in.bin> [--format <fmt>]"))
    (let ((in-path (first pos))
          (fmt-str (opt-last opts "--format")))
      (if fmt-str
          (inspect-container in-path *standard-output* (parse-format-arg fmt-str))
          (inspect-container in-path *standard-output*)))))

(defun cmd-unbin (args)
  (let ((positionals nil)
        (out-path nil)
        (view-flags nil)
        (mode :raw)
        (fn-filters nil)
        (no-annotate nil)
        (end-opts nil))
    (loop while args
          do (let ((a (pop args)))
               (cond
                 (end-opts
                  (push a positionals))
                 ((string= a "--")
                  (setf end-opts t))
                 ((member a '("-h" "--help") :test #'string=)
                  (print-usage)
                  (return-from cmd-unbin))
                 ((string= a "--forms")
                  (push "--forms" view-flags)
                  (setf mode :forms))
                 ((string= a "--disasm-only")
                  (push "--disasm-only" view-flags)
                  (setf mode :disasm-only))
                 ((string= a "--summary")
                  (push "--summary" view-flags)
                  (setf mode :summary))
                 ((string= a "--no-annotate")
                  (setf no-annotate t))
                 (t
                  (multiple-value-bind (flag eq-val has-eq) (split-long-opt a)
                    (cond
                      ((or (string= flag "-o") (string= flag "--output"))
                       (setf out-path
                             (if has-eq
                                 eq-val
                                 (if args
                                     (pop args)
                                     (usage-error "Option ~A requires an argument" flag)))))
                      ((string= flag "--fn")
                       (let ((pat (if has-eq
                                      eq-val
                                      (if args
                                          (pop args)
                                          (usage-error "Option --fn requires a pattern argument")))))
                         (push pat fn-filters)))
                      ((flag-like-p a)
                       (usage-error "Unknown option for unbin: ~A" a))
                      (t
                       (push a positionals))))))))
    (let ((unique-views (remove-duplicates (nreverse view-flags) :test #'string=)))
      (when (> (length unique-views) 1)
        (usage-error "Mutually exclusive view flags for unbin: ~{~A~^, ~} (choose at most one of --forms, --disasm-only, --summary)"
                     unique-views)))
    (setf positionals (nreverse positionals))
    (setf fn-filters (nreverse fn-filters))
    (when (null positionals)
      (usage-error "Usage: ivasm unbin <in.ibin|.sync> [-o <out>] [--forms | --disasm-only | --summary] [--fn <pattern>] [--no-annotate]"))
    (when (cdr positionals)
      (usage-error "Unexpected extra argument(s) to unbin: ~{~A~^ ~}" (cdr positionals)))
    (let* ((in-path (first positionals))
           (octets (read-file-octets in-path)))
      (flet ((run-unbin (stream)
               (if no-annotate
                   (unbin-container octets stream
                                    :pathname in-path
                                    :mode mode
                                    :fn-filter fn-filters
                                    :annotate nil)
                   (unbin-container octets stream
                                    :pathname in-path
                                    :mode mode
                                    :fn-filter fn-filters))))
        (if out-path
            (progn
              (ensure-parent-dir out-path)
              (with-open-file (out out-path :direction :output :if-exists :supersede :if-does-not-exist :create)
                (run-unbin out))
              (format t "Unbinned ~A -> ~A~%" in-path out-path))
            (run-unbin *standard-output*))))))

(defun cmd-disasm-asq (args)
  (let ((positionals nil)
        (out-path nil)
        (rec-filters nil)
        (fn-filters nil)
        (list-p nil)
        (summary-p nil)
        (end-opts nil))
    (loop while args
          do (let ((a (pop args)))
               (cond
                 (end-opts (push a positionals))
                 ((string= a "--") (setf end-opts t))
                 ((member a '("-h" "--help") :test #'string=)
                  (print-usage)
                  (return-from cmd-disasm-asq))
                 ((string= a "--list") (setf list-p t))
                 ((string= a "--summary") (setf summary-p t))
                 (t
                  (multiple-value-bind (flag eq-val has-eq) (split-long-opt a)
                    (cond
                      ((or (string= flag "-o") (string= flag "--output"))
                       (setf out-path (if has-eq eq-val
                                          (if args (pop args)
                                              (usage-error "Option ~A requires an argument" flag)))))
                      ((string= flag "--record")
                       (push (if has-eq eq-val
                                 (if args (pop args)
                                     (usage-error "Option --record requires an index or pattern")))
                             rec-filters))
                      ((string= flag "--fn")
                       (push (if has-eq eq-val
                                 (if args (pop args)
                                     (usage-error "Option --fn requires a pattern")))
                             fn-filters))
                      ((flag-like-p a)
                       (usage-error "Unknown option for disasm-asq: ~A" a))
                      (t (push a positionals))))))))
    (setf positionals (nreverse positionals)
          rec-filters (nreverse rec-filters)
          fn-filters  (nreverse fn-filters))
    (when (or (null positionals) (cdr positionals))
      (usage-error "Usage: ivasm disasm-asq <microload.ibin|.sync> [--list | --summary] [--record <idx|pat>] [--fn <pat>] [-o <out>]"))
    (let* ((in-path (first positionals))
           (octets (read-file-octets in-path))
           (records (extract-asq-records-from-octets octets))
           (selected (if (null rec-filters)
                         records
                         (loop for r in records
                               when (some (lambda (pat)
                                            (let ((n (ignore-errors (parse-integer pat :junk-allowed nil))))
                                              (if n
                                                  (= (asq-ucode-record-index r) n)
                                                  (asq-pattern-match-p (asq-ucode-record-name r) pat))))
                                          rec-filters)
                               collect r))))
      (flet ((emit (stream)
               (if list-p
                   (progn
                     (format stream "FrameThrower ASQ microcode records in ~A (~D matching / ~D total):~%"
                             in-path (length selected) (length records))
                     (dolist (r selected)
                       (format stream "  [~3D] id=#x~8,'0X  words=~5D  syms=~4D  ~A~%"
                               (asq-ucode-record-index r)
                               (asq-ucode-record-id r)
                               (asq-ucode-record-word-count r)
                               (length (asq-ucode-record-symbols r))
                               (asq-ucode-record-name r))))
                   (dolist (r selected)
                     (disassemble-asq-record r stream :fn-filters fn-filters :summary-p summary-p)))))
        (if out-path
            (progn
              (ensure-parent-dir out-path)
              (with-open-file (out out-path :direction :output :if-exists :supersede :if-does-not-exist :create)
                (emit out))
              (format t "Disassembled ASQ microcode from ~A -> ~A~%" in-path out-path))
            (emit *standard-output*))))))

(defun cmd-verify-roundtrip (args)
  (multiple-value-bind (pos opts help-p)
      (parse-simple-opts args "verify-roundtrip" :value-flags '("--format"))
    (when help-p
      (print-usage)
      (return-from cmd-verify-roundtrip))
    (when (or (null pos) (cdr pos))
      (usage-error "Usage: ivasm verify-roundtrip <in.bin> [--format <fmt>]"))
    (let* ((in-path (first pos))
           (fmt-str (opt-last opts "--format"))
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
                     in-path (length orig) (length rebuilt) first-diff)))))))

(defun cmd-split-prom (args)
  (multiple-value-bind (pos opts help-p)
      (parse-simple-opts args "split-prom")
    (declare (ignore opts))
    (when help-p
      (print-usage)
      (return-from cmd-split-prom))
    (unless (= (length pos) 3)
      (usage-error "Usage: ivasm split-prom <in.dump> <out-lo-115988> <out-hi-115989>"))
    (destructuring-bind (in-path lo-path hi-path) pos
      (let ((octets (read-file-octets in-path)))
        (multiple-value-bind (lo hi) (split-ifep-prom-octets octets)
          (write-file-octets lo-path lo)
          (write-file-octets hi-path hi)
          (format t "Split ~A -> ~A (~D B) + ~A (~D B)~%"
                  in-path lo-path (length lo) hi-path (length hi)))))))

(defun cmd-join-prom (args)
  (multiple-value-bind (pos opts help-p)
      (parse-simple-opts args "join-prom" :value-flags '("-o"))
    (when help-p
      (print-usage)
      (return-from cmd-join-prom))
    (let ((lo-path (first pos))
          (hi-path (second pos))
          (out-path (opt-last opts "-o")))
      (unless (and (= (length pos) 2) lo-path hi-path out-path)
        (usage-error "Usage: ivasm join-prom <lo-115988> <hi-115989> -o <out.dump>"))
      (let ((combined (join-ifep-prom-octets (read-file-octets lo-path)
                                             (read-file-octets hi-path))))
        (write-file-octets out-path combined)
        (format t "Joined ~A + ~A -> ~A (~D bytes)~%"
                lo-path hi-path out-path (length combined))))))

(defun cmd-asm-asq (args)
  "Assemble 56-bit dual-bank Photon ASQ microcode from a Lisp S-expression file
into binary (8 bytes/word: LE32 bank0 + LE32 bank1) and/or an s7 Scheme loader."
  (let ((in-path nil)
        (out-bin nil)
        (out-scm nil)
        (disasm-p nil)
        (help-p nil)
        (p args))
    (loop while p do
      (let ((a (pop p)))
        (cond
          ((member a '("-h" "--help") :test #'string=) (setf help-p t))
          ((string= a "-o")
           (unless p (usage-error "-o requires an output path"))
           (setf out-bin (pop p)))
          ((string= a "--scheme")
           (unless p (usage-error "--scheme requires an output path"))
           (setf out-scm (pop p)))
          ((string= a "--disasm") (setf disasm-p t))
          ((flag-like-p a) (usage-error "Unknown option for asm-asq: ~A" a))
          ((null in-path) (setf in-path a))
          (t (usage-error "Unexpected extra argument to asm-asq: ~A" a)))))
    (when help-p
      (print-usage)
      (return-from cmd-asm-asq))
    (unless in-path
      (usage-error "Usage: ivasm asm-asq <in.lisp> [-o <out.bin>] [--scheme <out.scm>] [--disasm]"))
    (let ((forms nil))
      (with-open-file (in in-path :direction :input)
        (let ((*package* (find-package '#:ivasm.framethrower))
              #-genera (*read-eval* nil))
          (loop for form = (read in nil :eof)
                until (eq form :eof)
                do (push form forms))))
      (setf forms (nreverse forms))
      (multiple-value-bind (bank0 bank1 loaded symtab)
          (assemble-asq-forms forms)
        (declare (ignore symtab))
        (let ((count (loop for a from 0 below 32768 count (aref loaded a))))
          (when out-bin
            (let ((octets (make-array (* count 12) :element-type '(unsigned-byte 8)
                                                   :initial-element 0))
                  (pos 0))
              ;; Emit packed records: LE32 addr + LE32 bank0 + LE32 bank1
              (loop for a from 0 below 32768 when (aref loaded a) do
                (let ((w0 (aref bank0 a))
                      (w1 (aref bank1 a)))
                  (dotimes (i 4) (setf (aref octets (+ pos i)) (ldb (byte 8 (* i 8)) a)))
                  (dotimes (i 4) (setf (aref octets (+ pos 4 i)) (ldb (byte 8 (* i 8)) w0)))
                  (dotimes (i 4) (setf (aref octets (+ pos 8 i)) (ldb (byte 8 (* i 8)) w1)))
                  (incf pos 12)))
              (write-file-octets out-bin octets)
              (format t "Assembled ~A -> ~A (~D 56-bit ASQ words, ~D bytes)~%"
                      in-path out-bin count (length octets))))
          (when out-scm
            (with-open-file (out out-scm :direction :output :if-exists :supersede)
              (emit-asq-scheme-loader bank0 bank1 loaded :stream out))
            (format t "Wrote Scheme ASQ loader -> ~A (~D words)~%" out-scm count))
          (when (or disasm-p (and (null out-bin) (null out-scm)))
            (loop for a from 0 below 32768 when (aref loaded a) do
              (multiple-value-bind (line ok)
                  (format-asq-instruction (aref bank0 a) (aref bank1 a) a)
                (declare (ignore ok))
                (write-line line)))))))))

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
          ((string= cmd "disasm-asq") (cmd-disasm-asq rest) (exit-process 0))
          ((string= cmd "asm-asq") (cmd-asm-asq rest) (exit-process 0))
          ((string= cmd "verify-roundtrip") (cmd-verify-roundtrip rest) (exit-process 0))
          ((string= cmd "split-prom") (cmd-split-prom rest) (exit-process 0))
          ((string= cmd "join-prom") (cmd-join-prom rest) (exit-process 0))
          (t
           (format *error-output* "Unknown command: ~A~%" cmd)
           (print-usage *error-output*)
           (exit-process 2))))
    (cli-usage-error (e)
      (format *error-output* "ivasm usage error: ~A~%" e)
      (exit-process 2))
    (error (e)
      (format *error-output* "ivasm error: ~A~%" e)
      (exit-process 1))))
