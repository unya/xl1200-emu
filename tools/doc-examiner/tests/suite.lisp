;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: CL-USER; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; tests/suite.lisp — Unit tests for CLIM-STYLES, lazy .sab loading, and candidate search.

(in-package "CL-USER")

(defvar *pass* 0)
(defvar *fail* 0)

(defmacro check (label form)
  `(handler-case
       (if ,form
           (incf *pass*)
           (progn (incf *fail*) (format *error-output* "FAIL: ~A~%" ,label)))
     (error (e)
       (incf *fail*)
       (format *error-output* "ERROR in ~A: ~A~%" ,label e))))

;;; --- 1. CLIM-STYLES Registry & Extensibility Tests ---
(check "styles: :bow registered" (clim-styles:clim-style-p (clim-styles:find-style :bow t)))
(check "styles: :wob registered" (clim-styles:clim-style-p (clim-styles:find-style :wob t)))
(check "styles: :paper and :amber registered"
       (and (clim-styles:find-style :paper t)
            (clim-styles:find-style :amber t)))
(check "styles: toggle-polarity :bow -> :wob -> :bow"
       (and (eq (clim-styles:style-name (clim-styles:toggle-polarity-style :bow)) :wob)
            (eq (clim-styles:style-name (clim-styles:toggle-polarity-style :wob)) :bow)))
(check "styles: next-style cycles cleanly"
       (eq (clim-styles:style-name (clim-styles:next-style :bow)) :wob))

;; Verify custom user-defined style registration works cleanly
(clim-styles:define-style :green-crt
  :label "Green CRT"
  :background clim:+black+
  :foreground clim:+green+
  :muted clim:+green+
  :border clim:+green+
  :rule clim:+green+
  :code-bg clim:+black+
  :code-fg clim:+green+
  :accent clim:+green+
  :link clim:+green+
  :selection-bg clim:+green+
  :selection-fg clim:+black+
  :header-bg clim:+black+
  :header-fg clim:+green+)

(check "styles: custom :green-crt registered and retrievable"
       (and (clim-styles:find-style :green-crt t)
            (string= (clim-styles:style-label (clim-styles:find-style :green-crt t)) "Green CRT")))

;;; --- 2. Lazy Index-Only Loading & Candidate Search on Local Genera 8.3 DB ---
(let ((g83 (merge-pathnames "genera-original/sys.sct/doc/installed-437/" (truename "../../"))))
  (when (doc-convert.compat:directory-p g83)
    (let* ((t0 (get-internal-real-time))
           (db (doc-convert.db:load-doc-database g83 :index-only t))
           (dt-ms (round (* 1000.0 (/ (- (get-internal-real-time) t0)
                                      internal-time-units-per-second))))
           (hits (doc-convert.db:db-search-candidates db "make-load-form" :limit 20))
           (first-hit (first hits)))
      (format t "Lazy-loaded ~D files / ~D records in ~D ms.~%"
              (length (doc-convert.db:doc-db-files db))
              (length (doc-convert.db:doc-db-records db))
              dt-ms)
      (check "lazy: loaded >= 500 files" (>= (length (doc-convert.db:doc-db-files db)) 500))
      (check "lazy: loaded >= 10000 records" (>= (length (doc-convert.db:doc-db-records db)) 10000))
      (check "lazy: initial record body not yet loaded"
             (not (doc-convert.sab:sab-record-body-loaded-p first-hit)))
      (check "search: found CLOS:MAKE-LOAD-FORM"
             (and first-hit
                  (not (null (search "MAKE-LOAD-FORM" (doc-convert.sab:sab-record-title first-hit))))))
      ;; Accessing CONTENTS transparently hydrates the record body from disk
      (let ((contents (doc-convert.sab:sab-record-field first-hit "CONTENTS")))
        (check "lazy: transparent hydration populated CONTENTS" (and (listp contents) (plusp (length contents))))
        (check "lazy: body-loaded-p is now T" (doc-convert.sab:sab-record-body-loaded-p first-hit)))
      ;; Continuous book reading queue flattening
      (let* ((pdu (doc-convert.db:db-find-book db "Program Development Utilities"))
             (q (when pdu (doc-examiner::flatten-book-records db pdu :max-records 100))))
        (check "scroll: PDU reading queue flattened >= 30 topics"
               (and (vectorp q) (>= (length q) 30))))
      ;; Binary graphics picture decoding on authentic SCL-Array-Types diagram
      (let* ((arr-rec (doc-convert.db:db-find-topic db "Arrays"))
             (arr-doc (when arr-rec (doc-convert.ir:build-document-from-record db arr-rec :max-depth 2)))
             (pic-bytes nil))
        (labels ((find-pic (sec)
                   (dolist (b (doc-convert.ir:ir-section-blocks sec))
                     (when (and (eq (first b) :figure) (sixth b))
                       (setf pic-bytes (sixth b))))
                   (dolist (c (doc-convert.ir:ir-section-children sec))
                     (unless pic-bytes (find-pic c)))))
          (when arr-doc
            (dolist (s (doc-convert.ir:ir-doc-sections arr-doc))
              (unless pic-bytes (find-pic s)))))
        (when pic-bytes
          (multiple-value-bind (forms subrs) (doc-examiner::decode-binary-graphics pic-bytes)
            (multiple-value-bind (x1 y1 x2 y2) (doc-examiner::bg-compute-bounds forms subrs)
              (check "graphics: decoded authentic .sab diagram forms" (plusp (length forms)))
              (check "graphics: computed non-zero bounding box" (and (> x2 x1) (> y2 y1))))))))))

(format t "~%doc-examiner unit tests: ~D passed, ~D failed.~%" *pass* *fail*)
(doc-convert.compat:exit-process (if (zerop *fail*) 0 1))
