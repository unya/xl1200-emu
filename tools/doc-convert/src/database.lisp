;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: DOC-CONVERT.DB; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; database.lisp — Multi-file Document Examiner database index & book metadata loader.

(in-package "DOC-CONVERT.DB")

(defstruct book-meta
  (title "" :type string)
  (doc-number nil)
  (release nil)
  (mnemonic nil))

(defstruct doc-db
  (files nil :type list)
  (records nil :type list)
  (by-uindex (make-hash-table :test #'eql))
  (by-uid (make-hash-table :test #'equal))
  (by-topic-type (make-hash-table :test #'equal))
  (by-topic (make-hash-table :test #'equal))
  (books-meta (make-hash-table :test #'equal)))

(defun norm-key (str)
  (string-upcase (string-trim-ws (if (stringp str) str (format nil "~A" str)))))

(defun parse-defbooks-file (pathname)
  "Best-effort parser for Symbolics sys:doc;defbooks.lisp (register-book ...) forms.
Returns a hash table mapping normalized uppercase title -> book-meta."
  (let ((tbl (make-hash-table :test #'equal)))
    (when (and pathname (probe-file pathname))
      (handler-case
          (with-open-file (in pathname :direction :input)
            (let ((text (make-string (file-length in))))
              (read-sequence text in)
              ;; Simple paren-balanced scan for (register-book "Title" :key val ...)
              (let ((pos 0)
                    (len (length text)))
                (loop
                  (let ((hit (search "(register-book" text :start2 pos :test #'char-equal)))
                    (unless hit (return))
                    (let* ((q1 (position #\" text :start (+ hit 14)))
                           (q2 (and q1 (position #\" text :start (1+ q1)))))
                      (if (and q1 q2)
                          (let* ((title (subseq text (1+ q1) q2))
                                 (end (or (position #\) text :start q2) len))
                                 (chunk (subseq text q2 end))
                                 (meta (make-book-meta :title title)))
                            (flet ((extract-kv (kw)
                                     (let ((kpos (search kw chunk :test #'char-equal)))
                                       (when kpos
                                         (let* ((s1 (position #\" chunk :start (+ kpos (length kw))))
                                                (s2 (and s1 (position #\" chunk :start (1+ s1)))))
                                           (when (and s1 s2)
                                             (subseq chunk (1+ s1) s2)))))))
                              (setf (book-meta-doc-number meta) (extract-kv ":doc#")
                                    (book-meta-release meta) (extract-kv ":releaseversion")
                                    (book-meta-mnemonic meta) (extract-kv ":mnemonic")))
                            (setf (gethash (norm-key title) tbl) meta)
                            (setf pos (min len (1+ end))))
                          (setf pos (+ hit 14)))))))))
        (error () nil)))
    tbl))

(defun index-record (db rec)
  (let* ((uid (sab-record-unique-id rec))
         (uidx (sab-record-unique-index rec))
         (topic (norm-key (sab-record-title rec)))
         (rtype (sab-sym-name-upcase (sab-record-type rec))))
    (when uidx
      (setf (gethash uidx (doc-db-by-uindex db)) rec))
    (when uid
      (setf (gethash (string-upcase uid) (doc-db-by-uid db)) rec))
    (setf (gethash (cons topic rtype) (doc-db-by-topic-type db)) rec)
    (unless (gethash topic (doc-db-by-topic db))
      (setf (gethash topic (doc-db-by-topic db)) rec))))

(defun load-doc-database (paths &key (verbose nil) (index-only nil))
  "Load one or more .sab files or directories into a DOC-DB.
When INDEX-ONLY is true, only .sab headers and index tables are read upfront;
record bodies are hydrated transparently on demand."
  (let* ((path-list (if (listp paths) paths (list paths)))
         (db (make-doc-db))
         (sab-paths '()))
    (dolist (p path-list)
      (when (directory-p p)
        (let ((defbooks (find-defbooks-file p)))
          (when defbooks
            (let ((meta-tbl (parse-defbooks-file defbooks)))
              (maphash (lambda (k v)
                         (setf (gethash k (doc-db-books-meta db)) v))
                       meta-tbl)))))
      (setf sab-paths (nconc sab-paths (walk-sab-files p))))
    (dolist (sp sab-paths)
      (handler-case
          (let ((sf (read-sab-file sp :index-only index-only)))
            (push sf (doc-db-files db))
            (dolist (rec (sab-file-records sf))
              (push rec (doc-db-records db))
              (index-record db rec)))
        (error (e)
          (when verbose
            (format *error-output* "Warning: failed to read ~A: ~A~%" sp e)))))
    (setf (doc-db-files db) (nreverse (doc-db-files db))
          (doc-db-records db) (nreverse (doc-db-records db)))
    db))

(defun ref-topic-string (topic)
  (cond
    ((stringp topic) topic)
    ((sab-fspec-p topic) (sab-fspec-text topic))
    ((sab-sym-p topic) (sab-sym-name topic))
    (t (format nil "~A" topic))))

(defun db-lookup-record (db &key unique-index unique-id topic type)
  "Look up a record in DB using the strongest available key."
  (or (when (integerp unique-index)
        (gethash unique-index (doc-db-by-uindex db)))
      (when (and (stringp unique-id) (plusp (length unique-id)))
        (gethash (string-upcase unique-id) (doc-db-by-uid db)))
      (when (and topic type)
        (gethash (cons (norm-key (ref-topic-string topic))
                       (sab-sym-name-upcase type))
                 (doc-db-by-topic-type db)))
      (when topic
        (gethash (norm-key (ref-topic-string topic))
                 (doc-db-by-topic db)))))

(defun db-resolve-ref (db ref)
  "Resolve a SAB-REF structure against DB, returning a SAB-RECORD or NIL."
  (let ((uid (sab-ref-unique-id ref)))
    (db-lookup-record db
                      :unique-index (when (integerp uid) uid)
                      :unique-id (when (stringp uid) uid)
                      :topic (sab-ref-topic ref)
                      :type (sab-ref-type ref))))

(defun db-list-books (db)
  "Return a deterministic list of book-root records (SCRIPT records, or if none,
top-level CHAPTER/APPENDIX/SECTION records)."
  (let ((scripts (remove-if-not
                  (lambda (r) (string= (sab-sym-name-upcase (sab-record-type r)) "SCRIPT"))
                  (doc-db-records db))))
    (if scripts
        (sort (copy-list scripts) #'string-lessp :key #'sab-record-title)
        (let ((chapters (remove-if-not
                         (lambda (r)
                           (member (sab-sym-name-upcase (sab-record-type r))
                                   '("CHAPTER" "MAJORPART" "APPENDIX")
                                   :test #'string=))
                         (doc-db-records db))))
          (if chapters
              chapters
              (doc-db-records db))))))

(defun db-find-book (db name)
  "Find a book record by exact or case-insensitive substring match on title."
  (let* ((books (db-list-books db))
         (target (norm-key name)))
    (or (find target books :key (lambda (r) (norm-key (sab-record-title r))) :test #'string=)
        (find target books :key (lambda (r) (norm-key (sab-record-title r)))
              :test (lambda (a b) (not (null (search a b))))))))

(defun db-find-topic (db name)
  "Find any record in DB by exact or case-insensitive substring match."
  (let ((target (norm-key name)))
    (or (gethash target (doc-db-by-topic db))
        (find target (doc-db-records db)
              :key (lambda (r) (norm-key (sab-record-title r)))
              :test (lambda (a b) (not (null (search a b))))))))

(defun record-tokens-match-p (rec words)
  (let ((toks (sab-record-field rec "TOKENS")))
    (when (listp toks)
      (let ((flat '()))
        (dolist (grp toks)
          (when (listp grp)
            (dolist (w grp)
              (when (stringp w) (push (string-upcase w) flat)))))
        (every (lambda (qw)
                 (some (lambda (tw) (not (null (search qw tw)))) flat))
               words)))))

(defun db-search-candidates (db query &key (limit 200))
  "Search DB for records matching QUERY (space-separated keywords), ranked deterministically:
0 = exact title, 1 = prefix title, 2 = all words in title, 3 = all words in TOKENS,
tie-broken alphabetically by title."
  (let* ((q (norm-key query))
         (words (remove-if (lambda (s) (zerop (length s)))
                           (string-split q #\Space)))
         (scored '()))
    (when words
      (dolist (rec (doc-db-records db))
        (let* ((title (norm-key (sab-record-title rec)))
               (rank (cond
                       ((string= title q) 0)
                       ((string-prefix-p q title) 1)
                       ((every (lambda (w) (not (null (search w title)))) words) 2)
                       ((record-tokens-match-p rec words) 3)
                       (t nil))))
          (when rank
            (push (cons rank rec) scored)))))
    (setf scored (sort scored
                       (lambda (a b)
                         (if (/= (car a) (car b))
                             (< (car a) (car b))
                             (string-lessp (sab-record-title (cdr a))
                                           (sab-record-title (cdr b)))))))
    (let ((recs (mapcar #'cdr scored)))
      (if (and limit (> (length recs) limit))
          (subseq recs 0 limit)
          recs))))
