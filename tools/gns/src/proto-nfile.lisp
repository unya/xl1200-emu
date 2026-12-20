;;;; SPDX-License-Identifier: MIT
;;;; NFILE v2 Remote File Server (Chaos "NFILE" + TCP 59).
;;;;
;;;; Supports: :LOGIN, :HOME-DIRECTORY, :DATA-CONNECTION, :UNDATA-CONNECTION,
;;;; :OPEN (:INPUT/:OUTPUT/:PROBE, LispM<->UTF-8 + 8/16-bit binary), :CLOSE,
;;;; :FINISH, :FILEPOS, :DIRECTORY, :PROPERTIES, :MULTIPLE-FILE-PLISTS,
;;;; :CHANGE-PROPERTIES, :DELETE, :RENAME, :CREATE-DIRECTORY, :COMPLETE,
;;;; :ABORT, :RESYNCHRONIZE-DATA-CHANNEL.
;;;; Strict path-jail under :nfile-root + virtual SYS:SITE;SYS.TRANSLATIONS.
;;;;
;;;; Reference: docs/chaosnet-protocols-and-site-bootstrap.md §4.6
;;;;            genera-original/sys.sct/io/nfile-server.lisp

(in-package #:gns.services)

;;; ---------------------------------------------------------------------------
;;; Data Structures
;;; ---------------------------------------------------------------------------

(defstruct nfile-aux-link
  (stream nil)
  (ready-p nil)
  (error nil)
  (lock (make-lock "nfile-aux"))
  (cv (make-condvar "nfile-aux-cv")))

(defstruct nfile-opening
  (virtual-path "" :type string)
  (host-path nil)
  (direction :input)
  (binary-p nil)
  (byte-size 8 :type fixnum)
  (length 0 :type integer)
  (creation-date (universal-time-now) :type integer)
  (author "lispm" :type string)
  (position 0 :type integer)
  (aborted-p nil)
  (done-p t)
  (lock (make-lock "nfile-open"))
  (cv (make-condvar "nfile-open-cv")))

(defstruct nfile-data-channel
  (handle "" :type string)
  (direction :input)
  (link nil) ; shared nfile-aux-link
  (sibling nil)
  (opening nil))

(defstruct nfile-session
  (control-stream nil)
  (server nil)
  (db nil)
  (config nil)
  (root "./site-root" :type string)
  (auto-sys-translations t)
  (user "lispm" :type string)
  (user-version 2 :type fixnum)
  (logged-in-p nil)
  (channels (make-hash-table :test #'equal))
  (ctrl-lock (make-lock "nfile-ctrl")))

;;; ---------------------------------------------------------------------------
;;; Path Normalization, Path Jail & Virtual SYS.TRANSLATIONS
;;; ---------------------------------------------------------------------------

(defun %nfile-strip-host-prefix (path)
  "Strip optional \"HOST:\" prefix from a Genera pathname string."
  (let ((colon (position #\: path))
        (slash (position #\/ path)))
    (if (and colon (or (null slash) (< colon slash)))
        (subseq path (1+ colon))
        path)))

(defun %nfile-normalize-rel-path (raw-path)
  "Normalize Genera pathname string to a clean Unix-style relative path."
  (let* ((s (string-trim '(#\Space #\Tab) (%nfile-strip-host-prefix (or raw-path ""))))
         (s (if (and (not (find #\/ s)) (find #\> s))
                (substitute #\/ #\> s)
                s))
         ;; Strip optional Genera version suffix like .newest or .~1~
         (dot-pos (position #\. s :from-end t)))
    (when (and dot-pos
               (or (string-equal (subseq s (1+ dot-pos)) "newest")
                   (string-equal (subseq s (1+ dot-pos)) "oldest")
                   (and (> (length s) (+ dot-pos 2))
                        (char= (char s (1+ dot-pos)) #\~)
                        (char= (char s (1- (length s))) #\~))))
      (setf s (subseq s 0 dot-pos)))
    (if (and (plusp (length s)) (char= (char s 0) #\/))
        s
        (concatenate 'string "/" s))))

(defun %nfile-virtual-sys-translations-p (sess norm-path)
  (and (nfile-session-auto-sys-translations sess)
       (string-equal norm-path "/sys/site/sys.translations")))

(defun %nfile-synthesize-sys-translations (sess)
  (let* ((db (nfile-session-db sess))
         (host (or (and db (get-server-host-name db)) "GNS-SRV")))
    (format nil ";;; -*- Mode: Lisp; Syntax: Common-Lisp; Package: FS; Base: 10 -*-~%~
(fs:set-logical-pathname-host~%  \"SYS\"~%  :translations~%  '((\"SYS:SITE;*.*.*\" \"~A:/sys/site/*.*.*\")~%    (\"SYS:**;*.*.*\" \"~A:/sys/**/*.*.*\")))~%"
            host host)))

(defun %nfile-resolve-path (sess raw-path)
  "Return (VALUES host-path-string normalized-virtual-path) strictly jailed under root."
  (let* ((norm (%nfile-normalize-rel-path raw-path))
         (host-path (safe-join-path (nfile-session-root sess) norm)))
    (values host-path norm)))

(defun %nfile-read-host-file (host-path)
  (with-open-file (in host-path :direction :input :element-type '(unsigned-byte 8))
    (let* ((len (file-length in))
           (buf (make-octets len)))
      (read-sequence buf in)
      buf)))

(defun %nfile-write-host-file (host-path octets)
  (ensure-directories-exist (pathname host-path))
  (with-open-file (out host-path :direction :output
                                 :if-exists :supersede
                                 :if-does-not-exist :create
                                 :element-type '(unsigned-byte 8))
    (write-sequence octets out)))

(defun %nfile-host-file-mtime (host-path)
  (or (ignore-errors (file-write-date host-path))
      (universal-time-now)))

(defun %nfile-host-file-size (host-path)
  (or (ignore-errors
        (with-open-file (in host-path :direction :input :element-type '(unsigned-byte 8))
          (file-length in)))
      0))

(defun %nfile-host-dir-p (path)
  (let* ((s (namestring path))
         (dir-s (if (and (plusp (length s)) (char= (char s (1- (length s))) #\/))
                    s
                    (concatenate 'string s "/"))))
    (and (probe-file path)
         (not (null (ignore-errors (probe-file (pathname dir-s)))))
         (null (pathname-name (truename path))))))

;;; ---------------------------------------------------------------------------
;;; Control & Auxiliary Channel Helpers
;;; ---------------------------------------------------------------------------

(defun %nfile-send-reply (sess cmd tid &rest args)
  (with-lock ((nfile-session-ctrl-lock sess))
    (write-token-list (nfile-session-control-stream sess)
                      (list* cmd tid args)
                      :flush t)))

(defun %nfile-send-error (sess tid code message)
  (with-lock ((nfile-session-ctrl-lock sess))
    (write-token-list (nfile-session-control-stream sess)
                      (list :error tid code nil message)
                      :flush t)))

(defun %nfile-wait-aux-stream (channel &key (timeout 15.0d0))
  (let ((link (nfile-data-channel-link channel))
        (deadline (+ (monotonic-seconds) timeout)))
    (with-lock ((nfile-aux-link-lock link))
      (loop
        (when (nfile-aux-link-ready-p link)
          (if (nfile-aux-link-error link)
              (error "Auxiliary data channel error: ~A" (nfile-aux-link-error link))
              (return (nfile-aux-link-stream link))))
        (let ((rem (- deadline (monotonic-seconds))))
          (when (<= rem 0.0d0)
            (error "Timed out waiting for NFILE auxiliary data channel ~A"
                   (nfile-data-channel-handle channel)))
          (condvar-wait (nfile-aux-link-cv link) (nfile-aux-link-lock link) :timeout rem))))))

(defun %nfile-wait-opening-done (opening &key (timeout 30.0d0))
  (when opening
    (let ((deadline (+ (monotonic-seconds) timeout)))
      (with-lock ((nfile-opening-lock opening))
        (loop
          (when (nfile-opening-done-p opening)
            (return t))
          (let ((rem (- deadline (monotonic-seconds))))
            (when (<= rem 0.0d0)
              (return nil))
            (condvar-wait (nfile-opening-cv opening) (nfile-opening-lock opening) :timeout rem)))))))

(defun %nfile-opening-plist (opening)
  (list :author (nfile-opening-author opening)
        :creation-date (nfile-opening-creation-date opening)
        :length (nfile-opening-length opening)
        :byte-size (nfile-opening-byte-size opening)))

;;; ---------------------------------------------------------------------------
;;; Command Handlers
;;; ---------------------------------------------------------------------------

(defun %nfile-cmd-login (sess tid args)
  (let* ((user (or (first args) "lispm"))
         (rest-args (cddr args))
         (ver-pos (position :user-version rest-args))
         (ver (if (and ver-pos (< (1+ ver-pos) (length rest-args)))
                  (nth (1+ ver-pos) rest-args)
                  2)))
    (setf (nfile-session-user sess) (if (stringp user) user (princ-to-string user))
          (nfile-session-user-version sess) (if (integerp ver) ver 2)
          (nfile-session-logged-in-p sess) t)
    (gns-log "NFILE :LOGIN user=~A version=~D" (nfile-session-user sess) (nfile-session-user-version sess))
    (%nfile-send-reply sess :login tid
                       :name (nfile-session-user sess)
                       :homedir-pathname "/"
                       :server-version 2
                       :property-index-table '(:author :creation-date :length :byte-size :directory :characters))))

(defun %nfile-cmd-data-connection (sess tid args)
  (let ((in-handle (first args))
        (out-handle (second args)))
    (multiple-value-bind (accept-fn identifier)
        (start-open-auxiliary-stream (token-stream-raw (nfile-session-control-stream sess))
                                     :prefix "NFD"
                                     :medium :token-list-stream
                                     :charset :binary)
      (let* ((link (make-nfile-aux-link))
             (in-ch (make-nfile-data-channel :handle in-handle :direction :input :link link))
             (out-ch (make-nfile-data-channel :handle out-handle :direction :output :link link)))
        (setf (nfile-data-channel-sibling in-ch) out-ch
              (nfile-data-channel-sibling out-ch) in-ch
              (gethash in-handle (nfile-session-channels sess)) in-ch
              (gethash out-handle (nfile-session-channels sess)) out-ch)
        (spawn-thread (format nil "nfile-aux-~A" identifier)
                      (lambda ()
                        (handler-case
                            (let ((aux-ts (funcall accept-fn)))
                              (with-lock ((nfile-aux-link-lock link))
                                (setf (nfile-aux-link-stream link) aux-ts
                                      (nfile-aux-link-ready-p link) t)
                                (condvar-notify-all (nfile-aux-link-cv link))))
                          (error (e)
                            (with-lock ((nfile-aux-link-lock link))
                              (setf (nfile-aux-link-error link) (princ-to-string e)
                                    (nfile-aux-link-ready-p link) t)
                              (condvar-notify-all (nfile-aux-link-cv link)))))))
        (gns-log "NFILE :DATA-CONNECTION ~A/~A -> ~S" in-handle out-handle identifier)
        (%nfile-send-reply sess :data-connection tid identifier)))))

(defun %nfile-cmd-undata-connection (sess tid args)
  (let* ((in-handle (first args))
         (out-handle (second args))
         (ch (or (gethash in-handle (nfile-session-channels sess))
                 (gethash out-handle (nfile-session-channels sess)))))
    (when ch
      (let ((link (nfile-data-channel-link ch)))
        (when (and link (nfile-aux-link-stream link))
          (ignore-errors (token-stream-close (nfile-aux-link-stream link) "Undata"))))
      (remhash in-handle (nfile-session-channels sess))
      (remhash out-handle (nfile-session-channels sess)))
    (%nfile-send-reply sess :undata-connection tid)))

(defun %nfile-cmd-open (sess tid args)
  (let* ((handle (first args))
         (raw-path (second args))
         (direction (or (third args) :input))
         (fourth-arg (fourth args))
         (kw-args (nthcdr 4 args))
         (binary-p (cond
                     ((eq fourth-arg t) t)
                     ((eq fourth-arg :binary) t)
                     ((and (member :characters kw-args)
                           (null (getf kw-args :characters t)))
                      t)
                     (t nil)))
         (byte-size (or (and (integerp (getf kw-args :byte-size))
                             (getf kw-args :byte-size))
                        (if binary-p 8 8)))
         (channel (when handle (gethash handle (nfile-session-channels sess)))))
    (multiple-value-bind (host-path norm-path)
        (%nfile-resolve-path sess raw-path)
      (gns-log "NFILE :OPEN dir=~S path=~A (host=~A) bin=~S" direction norm-path host-path binary-p)
      (case direction
        (:probe
         (let ((exists (or (probe-file host-path)
                           (%nfile-virtual-sys-translations-p sess norm-path))))
           (if (not exists)
               (%nfile-send-error sess tid "FNF" (format nil "File not found: ~A" norm-path))
               (let* ((len (if (probe-file host-path)
                               (%nfile-host-file-size host-path)
                               (length (%nfile-synthesize-sys-translations sess))))
                      (mtime (if (probe-file host-path)
                                 (%nfile-host-file-mtime host-path)
                                 (universal-time-now)))
                      (opening (make-nfile-opening :virtual-path norm-path
                                                   :host-path host-path
                                                   :direction :probe
                                                   :binary-p binary-p
                                                   :byte-size byte-size
                                                   :length len
                                                   :creation-date mtime
                                                   :author (nfile-session-user sess)
                                                   :done-p t)))
                 (%nfile-send-reply sess :open tid norm-path binary-p (%nfile-opening-plist opening))))))
        (:input
         (let ((wire-bytes
                 (cond
                   ((probe-file host-path)
                    (let ((raw (%nfile-read-host-file host-path)))
                      (if binary-p
                          raw
                          (string-to-lispm-bytes (utf8-bytes-to-string raw)))))
                   ((%nfile-virtual-sys-translations-p sess norm-path)
                    (let ((txt (%nfile-synthesize-sys-translations sess)))
                      (if binary-p
                          (string-to-utf8-bytes txt)
                          (string-to-lispm-bytes txt))))
                   (t nil))))
           (if (null wire-bytes)
               (%nfile-send-error sess tid "FNF" (format nil "File not found: ~A" norm-path))
               (let* ((mtime (if (probe-file host-path)
                                 (%nfile-host-file-mtime host-path)
                                 (universal-time-now)))
                      (opening (make-nfile-opening :virtual-path norm-path
                                                   :host-path host-path
                                                   :direction :input
                                                   :binary-p binary-p
                                                   :byte-size byte-size
                                                   :length (length wire-bytes)
                                                   :creation-date mtime
                                                   :author (nfile-session-user sess)
                                                   :done-p (null channel))))
                 (when channel
                   (setf (nfile-data-channel-opening channel) opening))
                 (%nfile-send-reply sess :open tid norm-path binary-p (%nfile-opening-plist opening))
                 (when channel
                   (let ((ver (nfile-session-user-version sess)))
                     (spawn-thread (format nil "nfile-read-~A" handle)
                                   (lambda ()
                                     (unwind-protect
                                          (handler-case
                                              (let ((aux-ts (%nfile-wait-aux-stream channel))
                                                    (total (length wire-bytes))
                                                    (pos 0))
                                                (loop while (< pos total)
                                                      for end = (min total (+ pos 4096))
                                                      do (when (nfile-opening-aborted-p opening)
                                                           (return))
                                                         (write-token-data-chunk aux-ts wire-bytes
                                                                                 :start pos :end end
                                                                                 :flush nil)
                                                         (setf pos end))
                                                (write-token-data-eof aux-ts :version ver :flush t))
                                            (error (e)
                                              (gns-log "NFILE input transfer error: ~A" e)))
                                       (with-lock ((nfile-opening-lock opening))
                                         (setf (nfile-opening-done-p opening) t)
                                         (condvar-notify-all (nfile-opening-cv opening))))))))))))
        (:output
         (let ((opening (make-nfile-opening :virtual-path norm-path
                                            :host-path host-path
                                            :direction :output
                                            :binary-p binary-p
                                            :byte-size byte-size
                                            :length 0
                                            :creation-date (universal-time-now)
                                            :author (nfile-session-user sess)
                                            :done-p (null channel))))
           (when channel
             (setf (nfile-data-channel-opening channel) opening))
           (%nfile-send-reply sess :open tid norm-path binary-p (%nfile-opening-plist opening))
           (when channel
             (spawn-thread (format nil "nfile-write-~A" handle)
                           (lambda ()
                             (unwind-protect
                                  (handler-case
                                      (let ((aux-ts (%nfile-wait-aux-stream channel))
                                            (acc (make-array 256 :element-type '(unsigned-byte 8)
                                                                 :adjustable t :fill-pointer 0)))
                                        (loop for chunk = (read-token-data-chunk aux-ts)
                                              until (or (eq chunk :eof)
                                                        (nfile-opening-aborted-p opening))
                                              when (typep chunk '(simple-array (unsigned-byte 8) (*)))
                                                do (loop for b across chunk
                                                         do (vector-push-extend b acc)))
                                        (unless (nfile-opening-aborted-p opening)
                                          (let* ((raw-wire (copy-octets acc))
                                                 (out-bytes (if binary-p
                                                                raw-wire
                                                                (string-to-utf8-bytes
                                                                 (lispm-bytes-to-string raw-wire)))))
                                            (%nfile-write-host-file host-path out-bytes)
                                            (setf (nfile-opening-length opening) (length out-bytes)
                                                  (nfile-opening-creation-date opening)
                                                  (%nfile-host-file-mtime host-path)))))
                                    (error (e)
                                      (gns-log "NFILE output transfer error: ~A" e)))
                               (with-lock ((nfile-opening-lock opening))
                                 (setf (nfile-opening-done-p opening) t)
                                 (condvar-notify-all (nfile-opening-cv opening)))))))))
        (otherwise
         (%nfile-send-error sess tid "UNK" (format nil "Unsupported OPEN direction ~S" direction)))))))

(defun %nfile-cmd-close (sess tid args)
  (let* ((handle (first args))
         (abort-p (second args))
         (channel (and handle (gethash handle (nfile-session-channels sess))))
         (opening (and channel (nfile-data-channel-opening channel))))
    (when opening
      (when abort-p
        (setf (nfile-opening-aborted-p opening) t))
      (%nfile-wait-opening-done opening)
      (setf (nfile-data-channel-opening channel) nil))
    (if opening
        (%nfile-send-reply sess :close tid
                           (nfile-opening-virtual-path opening)
                           (nfile-opening-binary-p opening)
                           (%nfile-opening-plist opening))
        (%nfile-send-reply sess :close tid "" nil nil))))

(defun %nfile-cmd-finish (sess tid args)
  (let* ((handle (first args))
         (channel (and handle (gethash handle (nfile-session-channels sess))))
         (opening (and channel (nfile-data-channel-opening channel))))
    (when opening
      (%nfile-wait-opening-done opening))
    (if opening
        (%nfile-send-reply sess :finish tid
                           (nfile-opening-virtual-path opening)
                           (nfile-opening-binary-p opening)
                           (%nfile-opening-plist opening))
        (%nfile-send-reply sess :finish tid "" nil nil))))

(defun %nfile-cmd-filepos (sess tid args)
  (let* ((handle (first args))
         (pos (or (second args) 0))
         (channel (and handle (gethash handle (nfile-session-channels sess))))
         (opening (and channel (nfile-data-channel-opening channel))))
    (when opening
      (setf (nfile-opening-position opening) pos))
    (%nfile-send-reply sess :filepos tid)))

(defun %nfile-list-dir-entries (sess raw-path)
  "Return a list of (virtual-path . plist) entries for directory RAW-PATH."
  (let* ((norm (%nfile-normalize-rel-path raw-path))
         ;; Strip wildcard component if present (e.g. /sys/site/* or /dir/*.*.*)
         (star (position #\* norm))
         (dir-norm (if star
                       (let ((slash (position #\/ norm :end star :from-end t)))
                         (if slash (subseq norm 0 (1+ slash)) "/"))
                       (if (and (plusp (length norm))
                                (char= (char norm (1- (length norm))) #\/))
                           norm
                           (concatenate 'string norm "/"))))
         (host-dir (safe-join-path (nfile-session-root sess) dir-norm))
         (dir-wild (pathname (format nil "~A/*.*" (string-right-trim "/" host-dir))))
         (entries (list (list nil :truename dir-norm)))
         (seen-sys-trans nil))
    (when (probe-file host-dir)
      (dolist (p (directory dir-wild))
        (let* ((is-dir (null (pathname-name p)))
               (fname (if is-dir
                          (car (last (pathname-directory p)))
                          (file-namestring p)))
               (vpath (format nil "~A~A~A"
                              dir-norm
                              fname
                              (if is-dir "/" ""))))
          (when (string-equal vpath "/sys/site/sys.translations")
            (setf seen-sys-trans t))
          (push (list vpath
                      :author (nfile-session-user sess)
                      :creation-date (%nfile-host-file-mtime p)
                      :length (if is-dir 0 (%nfile-host-file-size p))
                      :byte-size 8
                      :directory is-dir)
                entries))))
    ;; Include virtual SYS.TRANSLATIONS when listing /sys/site/
    (when (and (nfile-session-auto-sys-translations sess)
               (not seen-sys-trans)
               (string-equal (string-right-trim "/" dir-norm) "/sys/site"))
      (push (list "/sys/site/sys.translations"
                  :author (nfile-session-user sess)
                  :creation-date (universal-time-now)
                  :length (length (%nfile-synthesize-sys-translations sess))
                  :byte-size 8
                  :directory nil)
            entries))
    (nreverse entries)))

(defun %nfile-cmd-directory (sess tid args)
  (let* ((in-handle (first args))
         (raw-path (second args))
         (channel (and in-handle (gethash in-handle (nfile-session-channels sess))))
         (dirlist (%nfile-list-dir-entries sess raw-path)))
    (%nfile-send-reply sess :directory tid)
    (when channel
      (let ((aux-ts (%nfile-wait-aux-stream channel)))
        (write-token-list aux-ts dirlist :flush t)))))

(defun %nfile-cmd-properties (sess tid args)
  (let* ((handle (first args))
         (raw-path (second args))
         (channel (and handle (gethash handle (nfile-session-channels sess))))
         (opening (and channel (nfile-data-channel-opening channel))))
    (if opening
        (%nfile-send-reply sess :properties tid
                           (cons (nfile-opening-virtual-path opening)
                                 (%nfile-opening-plist opening))
                           '(:author :creation-date))
        (multiple-value-bind (host-path norm-path)
            (%nfile-resolve-path sess raw-path)
          (cond
            ((probe-file host-path)
             (%nfile-send-reply sess :properties tid
                                (list norm-path
                                      :author (nfile-session-user sess)
                                      :creation-date (%nfile-host-file-mtime host-path)
                                      :length (%nfile-host-file-size host-path)
                                      :byte-size 8)
                                '(:author :creation-date)))
            ((%nfile-virtual-sys-translations-p sess norm-path)
             (%nfile-send-reply sess :properties tid
                                (list norm-path
                                      :author (nfile-session-user sess)
                                      :creation-date (universal-time-now)
                                      :length (length (%nfile-synthesize-sys-translations sess))
                                      :byte-size 8)
                                '(:author :creation-date)))
            (t
             (%nfile-send-error sess tid "FNF" (format nil "File not found: ~A" norm-path))))))))

(defun %nfile-cmd-multiple-file-plists (sess tid args)
  (let* ((in-handle (first args))
         (pathlist (second args))
         (channel (and in-handle (gethash in-handle (nfile-session-channels sess))))
         (results
           (loop for raw-path in pathlist
                 collect (handler-case
                             (multiple-value-bind (host-path norm-path)
                                 (%nfile-resolve-path sess raw-path)
                               (cond
                                 ((probe-file host-path)
                                  (list norm-path
                                        :creation-date (%nfile-host-file-mtime host-path)
                                        :length (%nfile-host-file-size host-path)
                                        :byte-size 8))
                                 ((%nfile-virtual-sys-translations-p sess norm-path)
                                  (list norm-path
                                        :creation-date (universal-time-now)
                                        :length (length (%nfile-synthesize-sys-translations sess))
                                        :byte-size 8))
                                 (t nil)))
                           (error () nil)))))
    (%nfile-send-reply sess :multiple-file-plists tid)
    (when channel
      (let ((aux-ts (%nfile-wait-aux-stream channel)))
        (write-token-list aux-ts results :flush t)))))

(defun %nfile-cmd-delete (sess tid args)
  (let* ((handle (first args))
         (raw-path (second args))
         (channel (and handle (gethash handle (nfile-session-channels sess))))
         (opening (and channel (nfile-data-channel-opening channel)))
         (host-path (if opening
                        (nfile-opening-host-path opening)
                        (nth-value 0 (%nfile-resolve-path sess raw-path)))))
    (if (and host-path (probe-file host-path))
        (progn
          (delete-file host-path)
          (%nfile-send-reply sess :delete tid))
        (%nfile-send-error sess tid "FNF" (format nil "File not found: ~A" (or raw-path ""))))))

(defun %nfile-cmd-rename (sess tid args)
  (let* ((handle (first args))
         (raw-from (second args))
         (raw-to (third args))
         (channel (and handle (gethash handle (nfile-session-channels sess))))
         (opening (and channel (nfile-data-channel-opening channel))))
    (multiple-value-bind (from-host from-norm)
        (if opening
            (values (nfile-opening-host-path opening) (nfile-opening-virtual-path opening))
            (%nfile-resolve-path sess raw-from))
      (multiple-value-bind (to-host to-norm)
          (%nfile-resolve-path sess raw-to)
        (if (probe-file from-host)
            (progn
              (ensure-directories-exist (pathname to-host))
              (rename-file from-host to-host)
              (%nfile-send-reply sess :rename tid from-norm to-norm))
            (%nfile-send-error sess tid "FNF" (format nil "File not found: ~A" from-norm)))))))

(defun %nfile-cmd-create-directory (sess tid args)
  (let ((raw-path (first args)))
    (multiple-value-bind (host-path norm-path)
        (%nfile-resolve-path sess raw-path)
      (ensure-directory host-path)
      (%nfile-send-reply sess :create-directory tid norm-path))))

(defun %nfile-cmd-complete (sess tid args)
  (let* ((raw-path (first args))
         (norm (%nfile-normalize-rel-path raw-path))
         (slash (position #\/ norm :from-end t))
         (dir-part (if slash (subseq norm 0 (1+ slash)) "/"))
         (pref (if slash (subseq norm (1+ slash)) norm))
         (entries (cdr (%nfile-list-dir-entries sess dir-part)))
         (matches (remove-if-not
                   (lambda (e)
                     (let* ((vp (first e))
                            (base (subseq vp (length dir-part))))
                       (and (>= (length base) (length pref))
                            (string-equal base pref :end1 (length pref)))))
                   entries)))
    (if matches
        (%nfile-send-reply sess :complete tid (first (first matches)) (= (length matches) 1))
        (%nfile-send-reply sess :complete tid norm nil))))

;;; ---------------------------------------------------------------------------
;;; Service Entrypoint
;;; ---------------------------------------------------------------------------

(define-service :nfile
  (:contact "NFILE" :tcp-port 59)
  (:medium :token-list-stream :charset :binary)
  (stream request)
  (let* ((srv (or (request-server request) *current-server*))
         (db (%server-db request))
         (cfg (%server-cfg request))
         (root (or (server-config-nfile-root cfg) "./site-root"))
         (sess (make-nfile-session
                :control-stream stream
                :server srv
                :db db
                :config cfg
                :root root
                :auto-sys-translations (server-config-auto-sys-translations cfg))))
    (ensure-directory root)
    (unwind-protect
         (loop for form = (handler-case (read-token-list stream)
                            (error (e)
                              (gns-log "NFILE control read error: ~A" e)
                              :eof))
               until (eq form :eof)
               do (cond
                    ((eq form :mark)
                     ;; Resync mark: read next token list and echo with mark
                     (let ((resync (ignore-errors (read-token-list stream))))
                       (when (and resync (not (member resync '(:eof :mark))))
                         (unless (equal resync "USER-RESYNC-DUMMY")
                           (token-stream-send-mark stream)
                           (write-token-list stream (if (listp resync) resync (list resync))
                                             :flush t)))))
                    ((consp form)
                     (let ((cmd (first form))
                           (tid (second form))
                           (args (cddr form)))
                       (handler-case
                           (case cmd
                             (:login (%nfile-cmd-login sess tid args))
                             (:home-directory (%nfile-send-reply sess :home-directory tid "/"))
                             (:data-connection (%nfile-cmd-data-connection sess tid args))
                             (:undata-connection (%nfile-cmd-undata-connection sess tid args))
                             (:open (%nfile-cmd-open sess tid args))
                             (:close (%nfile-cmd-close sess tid args))
                             (:finish (%nfile-cmd-finish sess tid args))
                             (:filepos (%nfile-cmd-filepos sess tid args))
                             (:directory (%nfile-cmd-directory sess tid args))
                             (:properties (%nfile-cmd-properties sess tid args))
                             (:multiple-file-plists (%nfile-cmd-multiple-file-plists sess tid args))
                             (:change-properties (%nfile-send-reply sess :change-properties tid))
                             (:delete (%nfile-cmd-delete sess tid args))
                             (:rename (%nfile-cmd-rename sess tid args))
                             (:create-directory (%nfile-cmd-create-directory sess tid args))
                             (:complete (%nfile-cmd-complete sess tid args))
                             (:abort
                              (let* ((handle (first args))
                                     (ch (and handle (gethash handle (nfile-session-channels sess))))
                                     (op (and ch (nfile-data-channel-opening ch))))
                                (when op (setf (nfile-opening-aborted-p op) t))
                                (%nfile-send-reply sess :abort tid)))
                             ((:resynchronize :resynchronize-data-channel)
                              (%nfile-send-reply sess cmd tid))
                             (otherwise
                              (%nfile-send-error sess tid "UNK"
                                                 (format nil "Unknown NFILE command ~S" cmd))))
                         (error (e)
                           (%nfile-send-error sess tid "ERR" (princ-to-string e))))))))
      ;; Cleanup any remaining auxiliary data streams
      (maphash (lambda (k ch)
                 (declare (ignore k))
                 (let ((link (nfile-data-channel-link ch)))
                   (when (and link (nfile-aux-link-stream link))
                     (ignore-errors (token-stream-close (nfile-aux-link-stream link))))))
               (nfile-session-channels sess)))))
