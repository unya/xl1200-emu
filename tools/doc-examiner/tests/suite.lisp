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
        (check "lazy: body-loaded-p is now T" (doc-convert.sab:sab-record-body-loaded-p first-hit))))))

(format t "~%doc-examiner unit tests: ~D passed, ~D failed.~%" *pass* *fail*)
(doc-convert.compat:exit-process (if (zerop *fail*) 0 1))
