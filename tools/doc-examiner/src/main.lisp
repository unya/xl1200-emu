;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: DOC-EXAMINER; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; main.lisp — Entrypoint and CLI parsing for ivory-doc-examiner.

(in-package "DOC-EXAMINER")

(defun print-usage ()
  (format t "Usage: ivory-doc-examiner [options] [path]~%~%")
  (format t "Options:~%")
  (format t "  --style <name>        Initial style (~{~A~^, ~}; default: bow)~%"
          (mapcar (lambda (k) (string-downcase (symbol-name k))) (style-names)))
  (format t "  --bow                 Start in Black-on-White (BOW) style~%")
  (format t "  --wob                 Start in White-on-Black (WOB) style~%")
  (format t "  --book <name>         Open a specific book on startup~%")
  (format t "  --topic <name>        Open a specific topic on startup~%")
  (format t "  --backend clx|sdl2    McCLIM backend (default: clx-ttf)~%")
  (format t "  -h, --help            Show this help~%"))

(defun run-doc-examiner (path &key (style :bow) book topic (index-only t))
  "Load PATH (.sab file or documentation directory) and launch the McCLIM Document Examiner."
  (let* ((st (find-style style t))
         (db (doc-convert.db:load-doc-database path :verbose t :index-only index-only))
         (books (doc-convert.db:db-list-books db))
         (initial-rec (cond
                        (topic (doc-convert.db:db-find-topic db topic))
                        (book  (doc-convert.db:db-find-book db book))
                        ((= (length (doc-convert.db:doc-db-files db)) 1)
                         (first (doc-convert.db:doc-db-records db)))
                        (t nil)))
         (initial-q (if initial-rec (flatten-book-records db initial-rec) #()))
         (frame (make-application-frame 'doc-examiner
                                        :pretty-name "Document Examiner"
                                        :db db
                                        :style st
                                        :current-record initial-rec
                                        :reading-queue initial-q
                                        :reading-start 0
                                        :reading-next 0
                                        :viewer-mode (if initial-rec :document :welcome)
                                        :candidates books
                                        :candidate-title (if (and books
                                                                  (string= (doc-convert.sab:sab-sym-name-upcase
                                                                            (doc-convert.sab:sab-record-type (first books)))
                                                                           "SCRIPT"))
                                                             "Books"
                                                             "Topics")
                                        :bookmarks (when initial-rec (list initial-rec))
                                        :source-path path)))
    (run-frame-top-level frame)))

(defun main (&optional (args (doc-convert.compat:command-line-arguments)))
  (let ((path nil)
        (style :bow)
        (book nil)
        (topic nil))
    (loop while args
          do (let ((a (pop args)))
               (cond
                 ((or (string= a "-h") (string= a "--help"))
                  (print-usage)
                  (doc-convert.compat:exit-process 0))
                 ((string= a "--bow") (setf style :bow))
                 ((string= a "--wob") (setf style :wob))
                 ((string= a "--style")
                  (setf style (intern (string-upcase (or (pop args) (error "--style requires a name"))) "KEYWORD")))
                 ((string= a "--book")
                  (setf book (or (pop args) (error "--book requires a book title"))))
                 ((string= a "--topic")
                  (setf topic (or (pop args) (error "--topic requires a topic name"))))
                 ((string= a "--backend")
                  (pop args)) ; handled by launcher before McCLIM loads
                 ((doc-convert.compat:string-prefix-p "-" a)
                  (error "Unknown option: ~A" a))
                 ((null path) (setf path a))
                 (t (error "Unexpected extra argument: ~A" a)))))
    (unless path
      ;; Default to local Genera 8.3 installed-437 if present
      (let ((default-g83 "genera-original/sys.sct/doc/installed-437"))
        (if (doc-convert.compat:directory-p default-g83)
            (setf path default-g83)
            (progn
              (format *error-output* "Error: specify a .sab file or Genera doc directory.~%")
              (print-usage)
              (doc-convert.compat:exit-process 2)))))
    (run-doc-examiner path :style style :book book :topic topic)))
