;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: CL-USER; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; tests/test-live-smoke.lisp — Live McCLIM 6-pane Document Examiner smoke test.
;;;; Opens installed-437 (lazy), displays a real Genera topic, toggles BOW->WOB->Paper,
;;;; opens Show Overview, and exits cleanly.

(in-package "CL-USER")

(let ((g83 (merge-pathnames "genera-original/sys.sct/doc/installed-437/" (truename "../../"))))
  (unless (doc-convert.compat:directory-p g83)
    (format t "SKIP: local installed-437 not found.~%")
    (doc-convert.compat:exit-process 0))
  (let* ((db (doc-convert.db:load-doc-database g83 :index-only t))
         (books (doc-convert.db:db-list-books db))
         (rec (doc-convert.db:db-find-topic db "CLOS:MAKE-LOAD-FORM"))
         (pdu (doc-convert.db:db-find-book db "Program Development Utilities"))
         (frame (clim:make-application-frame 'doc-examiner:doc-examiner
                                             :pretty-name "Document Examiner (Live Smoke)"
                                             :db db
                                             :style (clim-styles:find-style :bow)
                                             :current-record rec
                                             :viewer-mode :document
                                             :candidates books
                                             :candidate-title "Books"
                                             :bookmarks (list rec))))
    (bt:make-thread
     (lambda ()
       (sleep 1.2)
       (clim:execute-frame-command frame '(doc-examiner::com-toggle-polarity)) ; BOW -> WOB
       (let ((vp (clim:find-pane-named frame 'doc-examiner::viewer-pane)))
         (loop repeat 30
               until (eql (clim:pane-background vp) clim:+black+)
               do (sleep 0.1))
         (unless (eql (clim:pane-background vp) clim:+black+)
           (format *error-output* "FAIL: viewer-pane pane-background was ~S, expected +BLACK+~%"
                   (clim:pane-background vp))
           (doc-convert.compat:exit-process 1)))
       (clim:execute-frame-command frame `(doc-examiner::com-show-candidates "defsystem"))
       (sleep 0.6)
       (when pdu
         ;; Right-click action: Show Table of Contents as tree in Current Candidates
         (clim:execute-frame-command frame `(doc-examiner::com-show-record-toc ,pdu))
         (loop repeat 30
               until (and (doc-examiner::dex-candidates frame)
                          (doc-examiner::toc-entry-p (first (doc-examiner::dex-candidates frame))))
               do (sleep 0.1))
         (unless (and (doc-examiner::dex-candidates frame)
                      (doc-examiner::toc-entry-p (first (doc-examiner::dex-candidates frame)))
                      (>= (length (doc-examiner::dex-candidates frame)) 20))
           (format *error-output* "FAIL: com-show-record-toc did not populate TOC tree candidates~%")
           (doc-convert.compat:exit-process 1))
         (sleep 0.4)
         ;; Verify candidate-pane stayed scrolled to the top of the TOC (not bottom)
         (let* ((cp (clim:find-pane-named frame 'doc-examiner::candidate-pane))
                (cp-vp (and cp (clim:pane-viewport-region cp)))
                (cp-top (if cp-vp (clim:bounding-rectangle-min-y cp-vp) 0)))
           (unless (<= cp-top 5)
             (format *error-output* "FAIL: candidate-pane scrolled to y=~A after ToC, expected ~0~%"
                     cp-top)
             (doc-convert.compat:exit-process 1)))
         (clim:execute-frame-command frame `(doc-examiner::com-show-documentation ,pdu))
         (loop repeat 40
               until (plusp (doc-examiner::dex-reading-next frame))
               do (sleep 0.1))
         ;; Verify Show Overview -> click topic -> append-next-topic does NOT loop or reset reading-next
         (clim:execute-frame-command frame '(doc-examiner::com-show-overview))
         (loop repeat 30
               until (eq (doc-examiner::dex-viewer-mode frame) :overview)
               do (sleep 0.1))
         (clim:execute-frame-command frame `(doc-examiner::com-show-documentation ,pdu))
         (loop repeat 40
               until (and (eq (doc-examiner::dex-viewer-mode frame) :document)
                          (plusp (doc-examiner::dex-reading-next frame)))
               do (sleep 0.1))
         (let ((before (doc-examiner::dex-reading-next frame)))
           (clim:execute-frame-command frame '(doc-examiner::com-append-next-topic))
           (loop repeat 30
                 until (> (doc-examiner::dex-reading-next frame) before)
                 do (sleep 0.1))
           (let ((after (doc-examiner::dex-reading-next frame)))
             (sleep 0.6)
             (unless (and (> after before)
                          (= (doc-examiner::dex-reading-next frame) after))
               (format *error-output* "FAIL: append-next-topic unstable (before=~D after=~D settled=~D)~%"
                       before after (doc-examiner::dex-reading-next frame))
               (doc-convert.compat:exit-process 1)))))
       (clim:execute-frame-command frame '(doc-examiner::com-set-style :paper))
       (sleep 0.6)
       (clim:execute-frame-command frame '(doc-examiner::com-quit)))
     :name "dex-live-smoke")
    (clim:run-frame-top-level frame)
    (format t "Live McCLIM 6-pane Document Examiner smoke test PASSED!~%")
    (doc-convert.compat:exit-process 0)))
