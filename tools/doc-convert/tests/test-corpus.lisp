;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: CL-USER; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; tests/test-corpus.lisp — Full authentic .SAB corpus & book assembly gate.
;;;; Skips cleanly (exit 0) if local Genera/OpenGenera media is absent.

(in-package "CL-USER")

(let* ((repo-root (truename "../../"))
       (g83-doc (merge-pathnames "genera-original/sys.sct/doc/" repo-root))
       (g83-render (merge-pathnames "genera-original/render/doc/" repo-root))
       (og2-doc (merge-pathnames "og2/sys.sct/doc/" repo-root))
       (roots (remove-if-not #'doc-convert.compat:directory-p (list g83-doc g83-render og2-doc))))
  (unless roots
    (format t "SKIP: No local Genera/OpenGenera documentation trees found.~%")
    (doc-convert.compat:exit-process 0))
  (let ((total-files 0)
        (total-recs 0)
        (err-count 0))
    (dolist (root roots)
      (let ((files (doc-convert.compat:walk-sab-files root)))
        (format t "Scanning ~D .sab files under ~A...~%" (length files) root)
        (dolist (f files)
          (incf total-files)
          (handler-case
              (let ((sf (doc-convert.sab:read-sab-file f)))
                (incf total-recs (length (doc-convert.sab:sab-file-records sf))))
            (error (e)
              (incf err-count)
              (when (<= err-count 20)
                (format *error-output* "PARSE ERROR ~A: ~A~%" f e)))))))
    (format t "~%Corpus parse summary: ~D files, ~D records, ~D errors.~%"
            total-files total-recs err-count)
    (unless (zerop err-count)
      (doc-convert.compat:exit-process 1)))

  ;; Full multi-file book assembly & MD/Org/PDF conversion test on Genera 8.3 installed-437
  (let ((inst437 (merge-pathnames "genera-original/sys.sct/doc/installed-437/" repo-root)))
    (when (doc-convert.compat:directory-p inst437)
      (format t "~%Loading full Genera 8.3 database (~A)...~%" inst437)
      (let* ((db (doc-convert.db:load-doc-database inst437 :verbose t))
             (books (doc-convert.db:db-list-books db))
             (pdu (doc-convert.db:db-find-book db "Program Development Utilities")))
        (format t "Loaded ~D files, ~D records, ~D books.~%"
                (length (doc-convert.db:doc-db-files db))
                (length (doc-convert.db:doc-db-records db))
                (length books))
        (unless pdu
          (format *error-output* "FAIL: Could not find book 'Program Development Utilities'~%")
          (doc-convert.compat:exit-process 1))
        (let* ((doc (doc-convert.ir:build-document-from-book db pdu))
               (md (doc-convert.emit.md:emit-markdown doc :toc t))
               (org (doc-convert.emit.org:emit-org doc :toc t))
               (pdf (doc-convert.emit.pdf:emit-pdf-octets doc :toc t)))
          (format t "Assembled '~A': ~D top sections, MD=~D chars, ORG=~D chars, PDF=~D bytes.~%"
                  (doc-convert.ir:ir-doc-title doc)
                  (length (doc-convert.ir:ir-doc-sections doc))
                  (length md) (length org) (length pdf))
          (unless (and (> (length (doc-convert.ir:ir-doc-sections doc)) 3)
                       (> (length md) 10000)
                       (> (length org) 10000)
                       (> (length pdf) 10000))
            (format *error-output* "FAIL: Assembled book output unexpectedly small.~%")
            (doc-convert.compat:exit-process 1))
          ;; Write PDF to /tmp for quick poppler verification if available
          (let ((tmp-pdf "/tmp/ivory-doc-convert-pdu-test.pdf"))
            (doc-convert.compat:write-file-octets tmp-pdf pdf)
            (format t "Wrote verification PDF to ~A~%" tmp-pdf))))))
  (format t "Corpus gate PASSED.~%")
  (doc-convert.compat:exit-process 0))
