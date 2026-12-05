;;; -*- Mode: LISP; Syntax: Common-lisp; Package: XL1200-EMU; Base: 10 -*-
;;;
;;; SPDX-License-Identifier: MIT
;;;
;;; Zero-copy HOST: DMA Filesystem for Genera 8.3 over IVPV Bidirectional RPC.
;;;
;;; Registers physical file host "HOST" (e.g. HOST:/path/to/file.lisp) using
;;; Genera's standard FS:VANILLA-UNIX-PATHNAME-MIXIN and FS:FILE-ACCESS-PATH
;;; protocols backed by PV_RPC_MOD_HOST_SERVICES (FsStat, FsListDir, FsOpen,
;;; FsClose, FsReadDma, FsWriteDma, FsRename, FsDelete, FsMkdir) and per-stream
;;; 64 KiB wired bounce buffers transferred directly to/from wired guest RAM.
;;;
;;; Supports:
;;;   * Text files (.lisp, .text) with Genera <-> Unix newline/character translation
;;;   * 8-bit binary streams and 16-bit binary streams (.ibin FASL files!)
;;;   * PROBE-FILE, OPEN (:input / :output / :probe), DIRECTORY, DELETE-FILE,
;;;     RENAME-FILE, FS:CREATE-DIRECTORY, COMPILE-FILE, LOAD, Zmacs completion.

;;; ============================================================================
;;; Error Flavors
;;; ============================================================================

(scl:defflavor pv-host-file-not-found () (fs:file-not-found))

(scl:defmethod (:report-without-pathname pv-host-file-not-found) (stream)
  (format stream "HOST: file not found."))

(scl:compile-flavor-methods pv-host-file-not-found)

(scl:defflavor pv-host-directory-not-found () (fs:directory-not-found))

(scl:defmethod (:report-without-pathname pv-host-directory-not-found) (stream)
  (format stream "HOST: directory not found."))

(scl:compile-flavor-methods pv-host-directory-not-found)

(scl:defflavor pv-host-file-error (detail) (fs:file-error)
  (:initable-instance-variables detail))

(scl:defmethod (:report-without-pathname pv-host-file-error) (stream)
  (format stream "HOST: filesystem error: ~A" detail))

(scl:compile-flavor-methods pv-host-file-error)

;;; ============================================================================
;;; Pathname Mapping Helpers (Genera Unix Pathname <-> Relative POSIX Path)
;;; ============================================================================

(defconstant +pv-host-dma-buf-bytes+ 65536
  "Per-stream wired bounce buffer size in bytes for zero-copy HOST: DMA I/O.")

(defun pv-host-dir-components (pathname)
  "Extract clean list of relative directory component strings from PATHNAME."
  (let ((raw (scl:send pathname :raw-directory))
        (out nil))
    (cond
      ((or (null raw) (eq raw :root) (eq raw :unspecific))
       nil)
      ((stringp raw)
       (when (plusp (length raw)) (list raw)))
      ((listp raw)
       (dolist (comp raw (nreverse out))
         (cond
           ((or (eq comp :root) (eq comp :relative) (eq comp :unspecific) (null comp)))
           ((eq comp :up)
            (when out (pop out)))
           ((stringp comp)
            (when (plusp (length comp))
              (push comp out))))))
      (t nil))))

(defun pv-host-pathname-to-rel-dir (pathname)
  "Convert PATHNAME's directory portion into a relative POSIX path string (no leading '/')."
  (let ((comps (pv-host-dir-components pathname)))
    (if (null comps)
        ""
        (format nil "~{~A~^/~}" comps))))

(defun pv-host-pathname-to-rel-path (pathname)
  "Convert a Genera HOST: PATHNAME into a relative POSIX path string (unversioned)."
  (let* ((dir  (pv-host-pathname-to-rel-dir pathname))
         (name (scl:send pathname :raw-name))
         (type (scl:send pathname :raw-type))
         (name-str (when (and (stringp name) (plusp (length name))) name))
         (type-str (when (and (stringp type) (plusp (length type))) type))
         (file-part (cond
                      ((and name-str type-str)
                       (format nil "~A.~A" name-str type-str))
                      (name-str name-str)
                      (type-str (format nil ".~A" type-str))
                      (t nil))))
    (cond
      ((and (plusp (length dir)) file-part)
       (format nil "~A/~A" dir file-part))
      (file-part file-part)
      (t dir))))

(defun pv-host-split-name-and-type (filename)
  "Split POSIX FILENAME into (VALUES raw-name raw-type)."
  (let ((dot (position #\. filename :from-end t)))
    (if (and dot (> dot 0) (< dot (1- (length filename))))
        (values (subseq filename 0 dot)
                (subseq filename (1+ dot)))
        (values filename :unspecific))))

(defun pv-host-entry-pathname (host dir-comps filename kind)
  "Construct a PV-HOST-PATHNAME for FILENAME of KIND inside DIR-COMPS on HOST."
  (let ((dir (cons :root dir-comps)))
    (if (eql kind +pv-fs-kind-dir+)
        (fs:make-pathname :host host
                          :directory dir
                          :name filename
                          :type :directory
                          :version :unspecific)
        (multiple-value-bind (name type)
            (pv-host-split-name-and-type filename)
          (fs:make-pathname :host host
                            :directory dir
                            :name name
                            :type type
                            :version 1)))))

(defun pv-host-entry-plist (pathname kind size mtime-univ)
  "Build a Genera file property list (PATHNAME . PLIST) for a HOST: stat/dir entry."
  (let ((plist nil))
    (when (integerp mtime-univ)
      (setf (getf plist :creation-date) mtime-univ))
    (setf (getf plist :byte-size) 8)
    (setf (getf plist :length-in-bytes) (or size 0))
    (setf (getf plist :length-in-blocks) (ceiling (or size 0) 4096))
    (when (eql kind +pv-fs-kind-dir+)
      (setf (getf plist :directory) t))
    (cons pathname plist)))

;;; ============================================================================
;;; Pathname & Host Flavors ("HOST:")
;;; ============================================================================

(scl:defflavor pv-host-pathname ()
    (fs:vanilla-unix-pathname-mixin fs:active-pathname-mixin fs:remote-pathname))

(scl:defmethod (:system-type pv-host-pathname) () :unix)

(scl:compile-flavor-methods pv-host-pathname)

(scl:defflavor pv-host-file-host ()
    (net:no-device-host-mixin fs:active-pathname-host net:basic-host))

(scl:defmethod (:name pv-host-file-host) () "HOST")
(scl:defmethod (:short-name pv-host-file-host) () "HOST")
(scl:defmethod (:name-as-file-computer pv-host-file-host) (&optional include-host)
  (declare (ignore include-host))
  "HOST")
(scl:defmethod (:system-type pv-host-file-host) () :unix)
(scl:defmethod (:pathname-flavor pv-host-file-host) () 'pv-host-pathname)

(scl:defmethod (:pathname-host-namep pv-host-file-host) (name)
  (or (string-equal name "HOST")
      (string-equal name "PV-HOST")))

(scl:defmethod (:file-access-path pv-host-file-host) (&optional pathname operation dont-create)
  (declare (ignore pathname operation))
  (when (and (null fs:file-access-paths) (not dont-create))
    (push (scl:make-instance 'pv-host-file-access-path :host scl:self)
          fs:file-access-paths))
  (car fs:file-access-paths))

(scl:defmethod (:peek-server-info pv-host-file-host) ()
  (list "XL1200 IVPV Zero-Copy DMA Host Filesystem"))

(scl:compile-flavor-methods pv-host-file-host)

;;; ============================================================================
;;; File Access Path Flavor (PV-HOST-FILE-ACCESS-PATH)
;;; ============================================================================

(scl:defflavor pv-host-file-access-path ()
    (fs:font-encapsulating-access-path-mixin fs:file-access-path))

(scl:defmethod (:type pv-host-file-access-path) () :pv-host)

(scl:defmethod (:homedir pv-host-file-access-path) (pathname ignore)
  (declare (ignore pathname ignore))
  (fs:make-pathname :host fs:host :directory '(:root)))

(scl:defmethod (:properties pv-host-file-access-path) (pathname)
  (let ((rel (pv-host-pathname-to-rel-path pathname)))
    (multiple-value-bind (exists-p kind size mtime-univ)
        (pv-rpc-fs-stat rel)
      (unless exists-p
        (error 'pv-host-file-not-found :pathname pathname))
      (pv-host-entry-plist pathname kind size mtime-univ))))

(scl:defmethod (:directory-list pv-host-file-access-path) (pathname options)
  (let* ((dir-comps (pv-host-dir-components pathname))
         (rel-dir   (pv-host-pathname-to-rel-dir pathname))
         (wild-name (scl:send pathname :raw-name))
         (wild-type (scl:send pathname :raw-type))
         (files nil)
         (start 0))
    (loop
      (multiple-value-bind (entries has-more)
          (pv-rpc-fs-list-dir rel-dir start 128)
        (dolist (ent entries)
          (destructuring-bind (name kind size mtime-univ) ent
            (let ((pn (pv-host-entry-pathname fs:host dir-comps name kind)))
              (when (and (or (null wild-name)
                             (eq wild-name :wild)
                             (eq wild-name :unspecific)
                             (scl:send pn :name-match wild-name (scl:send pn :raw-name)))
                         (or (null wild-type)
                             (eq wild-type :wild)
                             (eq wild-type :unspecific)
                             (scl:send pn :type-match wild-type (scl:send pn :raw-type))))
                (push (pv-host-entry-plist pn kind size mtime-univ) files)))))
        (incf start (length entries))
        (unless (and has-more (plusp (length entries)))
          (return))))
    (setq files (nreverse files))
    (when (member :sorted options)
      (setq files (sort files #'fs:pathname-lessp :key #'car)))
    (cons (list nil :block-size 4096) files)))

(scl:defmethod (:all-directories pv-host-file-access-path) (pathname options)
  (let ((dirs nil)
        (match (scl:send pathname :raw-directory)))
    (labels ((walk (comps)
               (let* ((rel (if comps (format nil "~{~A~^/~}" comps) ""))
                      (pn  (fs:make-pathname :host fs:host :directory (cons :root comps))))
                 (when (or (null match)
                           (eq match :wild)
                           (scl:send pathname :directory-match match (scl:send pn :raw-directory)))
                   (push (list pn) dirs))
                 (scl:ignore-errors
                   (let ((entries (pv-rpc-fs-list-dir rel 0 256)))
                     (dolist (ent entries)
                       (when (eql (second ent) +pv-fs-kind-dir+)
                         (walk (append comps (list (first ent)))))))))))
      (walk nil))
    (setq dirs (nreverse dirs))
    (when (member :sorted options)
      (setq dirs (sort dirs #'fs:pathname-lessp :key #'car)))
    dirs))

(scl:defmethod (:delete pv-host-file-access-path) (pathname)
  (pv-rpc-fs-delete (pv-host-pathname-to-rel-path pathname))
  t)

(scl:defmethod (:rename pv-host-file-access-path) (old-pathname new-pathname)
  (pv-rpc-fs-rename (pv-host-pathname-to-rel-path old-pathname)
                    (pv-host-pathname-to-rel-path new-pathname))
  new-pathname)

(scl:defmethod (:create-directory pv-host-file-access-path) (pathname &rest ignore)
  (declare (ignore ignore))
  (pv-rpc-fs-mkdir (pv-host-pathname-to-rel-path pathname))
  t)

(scl:defmethod (:complete-string pv-host-file-access-path) (default string options)
  (declare (ignore options))
  (let* ((parsed (fs:parse-pathname string nil default))
         (merged (scl:condition-case ()
                     (fs:merge-pathnames parsed default)
                   (fs:pathname-error
                     (return-from :complete-string (values string nil)))))
         (rel-dir (pv-host-pathname-to-rel-dir merged))
         (dir-comps (pv-host-dir-components merged)))
    (setq string (scl:send (scl:send parsed :new-raw-directory (scl:send merged :raw-directory))
                           :string-for-host))
    (let ((entries (scl:ignore-errors (pv-rpc-fs-list-dir rel-dir 0 256))))
      (if (null entries)
          (values string nil)
          (multiple-value-bind (new-string subset completed-p)
              (zwei:complete-string
                string
                (mapcar #'(lambda (ent)
                            (let ((pn (pv-host-entry-pathname
                                        fs:host dir-comps (first ent) (second ent))))
                              (scl:send (if (eql (second ent) +pv-fs-kind-dir+)
                                            (scl:send pn :pathname-as-directory)
                                            pn)
                                        :string-for-host)))
                        entries)
                '(#\/ #\.))
            (declare (ignore subset))
            (values new-string completed-p))))))

(scl:defmethod (fs:file-access-path-open pv-host-file-access-path)
    (translated-pathname pathname
     &key (direction :input)
          if-exists
          if-does-not-exist
          element-type
          fake-characters
          &allow-other-keys)
  (when (eq element-type :default)
    (setq element-type (fs:default-element-type-from-canonical-type
                         (scl:send pathname :canonical-type))))
  (fs:check-stream-element-type element-type :protocol "HOST: DMA files")
  (let ((rel (pv-host-pathname-to-rel-path translated-pathname)))
    (cond
      ((eq direction :probe-directory)
       (multiple-value-bind (exists-p kind size mtime-univ)
           (pv-rpc-fs-stat rel)
         (if (and exists-p (eql kind +pv-fs-kind-dir+))
             (scl:make-instance 'pv-host-probe-directory-stream
                                :pathname pathname
                                :size size
                                :mtime mtime-univ)
             (and if-does-not-exist
                  (error 'pv-host-directory-not-found :pathname pathname)))))
      ((member direction '(nil :probe :probe-link))
       (multiple-value-bind (exists-p kind size mtime-univ)
           (pv-rpc-fs-stat rel)
         (declare (ignore kind))
         (if exists-p
             (values (scl:make-instance 'pv-host-probe-stream
                                        :file-access-path scl:self
                                        :pathname pathname
                                        'fs:%file-stream-file-element-type element-type
                                        :size size
                                        :mtime mtime-univ)
                     t)
             (and if-does-not-exist
                  (error 'pv-host-file-not-found :pathname pathname)))))
      ((eq direction :input)
       (scl:condition-case (err)
           (multiple-value-bind (handle size mtime-univ)
               (pv-rpc-fs-open rel +pv-fs-o-read+ #o644)
             (let* ((byte-size (fs:byte-size-from-element-type element-type))
                    (characters (subtypep element-type 'character))
                    (flavor (cond (characters
                                   (if fake-characters
                                       'pv-host-fake-character-input-stream
                                       'pv-host-character-input-stream))
                                  ((<= byte-size 8)  'pv-host-input-stream)
                                  ((<= byte-size 16) 'pv-host-input-16-stream)
                                  (t (error "HOST: unsupported input byte size ~D." byte-size))))
                    (stream (scl:make-instance flavor
                                               :file-access-path scl:self
                                               :pathname pathname
                                               'fs:%file-stream-file-element-type element-type
                                               :handle handle
                                               :size size
                                               :mtime mtime-univ)))
               (values stream (if (null characters) t (not fake-characters)))))
         (error
           (if if-does-not-exist
               (error 'pv-host-file-not-found :pathname pathname)
               nil))))
      ((eq direction :output)
       (let* ((flags (logior +pv-fs-o-write+
                             +pv-fs-o-create+
                             (case if-exists
                               ((:append) +pv-fs-o-append+)
                               ((:overwrite) 0)
                               (otherwise +pv-fs-o-trunc+))))
              (byte-size (fs:byte-size-from-element-type element-type))
              (characters (subtypep element-type 'character)))
         (when (eq if-exists :error)
           (multiple-value-bind (exists-p) (pv-rpc-fs-stat rel)
             (when exists-p
               (error 'pv-host-file-error :pathname pathname :detail "File already exists"))))
         (multiple-value-bind (handle size mtime-univ)
             (pv-rpc-fs-open rel flags #o644)
           (let* ((flavor (cond (characters 'pv-host-character-output-stream)
                                ((<= byte-size 8)  'pv-host-output-stream)
                                ((<= byte-size 16) 'pv-host-output-16-stream)
                                (t (error "HOST: unsupported output byte size ~D." byte-size))))
                  (stream (scl:make-instance flavor
                                             :file-access-path scl:self
                                             :pathname pathname
                                             'fs:%file-stream-file-element-type element-type
                                             :handle handle
                                             :size size
                                             :mtime mtime-univ)))
             (values stream t)))))
      (t
       (error 'pv-host-file-error :pathname pathname
              :detail (format nil "Unsupported direction ~S" direction))))))

(scl:compile-flavor-methods pv-host-file-access-path)

;;; ============================================================================
;;; Probe Streams
;;; ============================================================================

(scl:defflavor pv-host-probe-directory-stream
    (pathname (size 0) (mtime nil))
    (si:stream)
  (:initable-instance-variables pathname size mtime))

(scl:defmethod (:author pv-host-probe-directory-stream) () nil)
(scl:defmethod (:creation-date pv-host-probe-directory-stream) () mtime)
(scl:defmethod (:length pv-host-probe-directory-stream) () size)
(scl:defmethod (:truename pv-host-probe-directory-stream) () pathname)
(scl:compile-flavor-methods pv-host-probe-directory-stream)

(scl:defflavor base-pv-host-stream
    ((handle nil)
     (size 0)
     (mtime nil)
     si:file-access-path)
    (fs:%file-stream-stored-file-element-type-mixin
     si:property-list-mixin si:file-stream-mixin si:stream)
  (:init-keywords :byte-size)
  (:initable-instance-variables handle size mtime si:file-access-path))

(scl:defmethod (:truename base-pv-host-stream) ()
  (scl:send scl:self :pathname))
(scl:defmethod (:creation-date base-pv-host-stream) () mtime)
(scl:defmethod (:length base-pv-host-stream) () size)

(scl:defflavor pv-host-probe-stream () (base-pv-host-stream))
(scl:compile-flavor-methods pv-host-probe-stream)

;;; ============================================================================
;;; Zero-Copy Wired DMA Input Streams (8-bit, 16-bit .IBIN, Character)
;;; ============================================================================

(scl:defflavor pv-host-input-stream-mixin
    ((dma-buffer nil)
     (dma-vma 0)
     (n-octets 0)
     (current-position 0))
    (base-pv-host-stream si:input-file-stream-mixin))

(scl:defmethod (:init pv-host-input-stream-mixin :after) (ignore)
  (declare (ignore ignore))
  (setq dma-buffer (pv-alloc-wired-byte-array +pv-host-dma-buf-bytes+)
        dma-vma (pv-array-data-vma dma-buffer)))

(scl:defmethod (:next-input-buffer pv-host-input-stream-mixin) (ignore)
  (declare (ignore ignore))
  (when (null handle)
    (return-from :next-input-buffer (values nil nil nil t)))
  (multiple-value-bind (bytes-read eof-p)
      (pv-rpc-fs-read-dma handle current-position dma-vma (length dma-buffer)
                          (logior +pv-fs-xlate-raw-bytes+ +pv-fs-xlate-flag-vma+))
    (if (or (null bytes-read) (zerop bytes-read))
        (values nil nil nil (or eof-p t))
        (progn
          (setq n-octets bytes-read)
          (values dma-buffer 0 bytes-read)))))

(scl:defmethod (:discard-input-buffer pv-host-input-stream-mixin) (ignore)
  (declare (ignore ignore))
  (incf current-position n-octets)
  (setq n-octets 0))

(scl:defmethod (:set-buffer-pointer pv-host-input-stream-mixin) (pointer)
  (setq current-position pointer
        n-octets 0))

(scl:defmethod (:close pv-host-input-stream-mixin :after) (&optional abort-p)
  (declare (ignore abort-p))
  (let ((h handle)
        (b dma-buffer))
    (setq handle nil
          dma-buffer nil
          dma-vma 0)
    (when h
      (scl:ignore-errors (pv-rpc-fs-close h)))
    (when b
      (scl:ignore-errors (si:unwire-structure b)))))

(scl:defflavor pv-host-input-stream ()
    (pv-host-input-stream-mixin
     si:input-pointer-remembering-mixin
     si:buffered-input-binary-stream
     si:unsigned-byte-8-with-character-input-mixin))

(scl:defmethod (:byte-size pv-host-input-stream) () 8)
(scl:compile-flavor-methods pv-host-input-stream)

(scl:defflavor pv-host-input-16-stream
    ((buffer16 (make-array 0 :element-type '(unsigned-byte 16) :displaced-to "" :adjustable t))
     (buffer8 nil))
    (pv-host-input-stream-mixin
     si:input-pointer-remembering-mixin
     si:buffered-input-binary-stream))

(scl:defmethod (:byte-size pv-host-input-16-stream) () 16)

(scl:defwhopper (:next-input-buffer pv-host-input-16-stream) (no-hang-p)
  (multiple-value-bind (buffer start end)
      (scl:continue-whopper no-hang-p)
    (when buffer
      (setq buffer8 buffer)
      (adjust-array buffer16 (floor end 2) :displaced-to buffer :displaced-index-offset 0)
      (values buffer16 (floor start 2) (floor end 2)))))

(scl:defwhopper (:discard-input-buffer pv-host-input-16-stream) (ignore)
  (declare (ignore ignore))
  (scl:continue-whopper buffer8))

(scl:defwhopper (:set-buffer-pointer pv-host-input-16-stream) (pointer)
  (scl:continue-whopper (* 2 pointer)))

(scl:compile-flavor-methods pv-host-input-16-stream)

(scl:defflavor pv-host-character-input-stream ()
    (pv-host-input-stream-mixin
     tcp::unix-translating-buffered-input-stream-mixin
     si:buffered-input-character-stream))

(scl:compile-flavor-methods pv-host-character-input-stream)

(scl:defflavor pv-host-fake-character-input-stream
    ((overlay (make-array 0 :element-type '(unsigned-byte 8) :displaced-to "" :adjustable t))
     (string-buffer nil))
    (pv-host-input-stream-mixin
     tcp::unix-translating-buffered-input-stream-mixin
     si:input-pointer-remembering-mixin
     si:buffered-input-binary-stream
     si:character-stream))

(scl:defmethod (:byte-size pv-host-fake-character-input-stream) () 8)

(scl:defwhopper (:next-input-buffer pv-host-fake-character-input-stream) (no-hang-p)
  (multiple-value-bind (buffer start end)
      (scl:continue-whopper no-hang-p)
    (when buffer
      (setq string-buffer buffer)
      (adjust-array overlay end :displaced-to buffer :displaced-index-offset 0)
      (values overlay start end))))

(scl:defwhopper (:discard-input-buffer pv-host-fake-character-input-stream) (ignore)
  (declare (ignore ignore))
  (scl:continue-whopper string-buffer))

(scl:compile-flavor-methods pv-host-fake-character-input-stream)

;;; ============================================================================
;;; Zero-Copy Wired DMA Output Streams (8-bit, 16-bit .IBIN, Character)
;;; ============================================================================

(scl:defflavor pv-host-output-stream-mixin
    ((dma-buffer nil)
     (dma-vma 0)
     (current-position 0))
    (base-pv-host-stream si:output-file-stream-mixin))

(scl:defmethod (:init pv-host-output-stream-mixin :after) (ignore)
  (declare (ignore ignore))
  (setq dma-buffer (pv-alloc-wired-byte-array +pv-host-dma-buf-bytes+)
        dma-vma (pv-array-data-vma dma-buffer)))

(scl:defmethod (:new-output-buffer pv-host-output-stream-mixin) ()
  (values dma-buffer 0 (length dma-buffer)))

(scl:defmethod (:send-output-buffer pv-host-output-stream-mixin) (buf end eor)
  (declare (ignore buf eor))
  (when (and handle (plusp end))
    (let ((written (pv-rpc-fs-write-dma handle current-position dma-vma end
                                        (logior +pv-fs-xlate-raw-bytes+ +pv-fs-xlate-flag-vma+))))
      (incf current-position (or written end))
      (setq size (max size current-position))))
  nil)

(scl:defmethod (:discard-output-buffer pv-host-output-stream-mixin) (buf)
  (declare (ignore buf))
  nil)

(scl:defmethod (:close pv-host-output-stream-mixin :after) (&optional abort-p)
  (declare (ignore abort-p))
  (let ((h handle)
        (b dma-buffer))
    (setq handle nil
          dma-buffer nil
          dma-vma 0)
    (when h
      (scl:ignore-errors (pv-rpc-fs-close h)))
    (when b
      (scl:ignore-errors (si:unwire-structure b)))))

(scl:defflavor pv-host-output-stream ()
    (pv-host-output-stream-mixin
     si:output-pointer-remembering-mixin
     si:buffered-output-binary-stream))

(scl:defmethod (:byte-size pv-host-output-stream) () 8)
(scl:compile-flavor-methods pv-host-output-stream)

(scl:defflavor pv-host-output-16-stream
    ((buffer16 (make-array 0 :element-type '(unsigned-byte 16) :displaced-to "" :adjustable t))
     (buffer8 nil))
    (pv-host-output-stream-mixin
     si:output-pointer-remembering-mixin
     si:buffered-output-binary-stream))

(scl:defmethod (:byte-size pv-host-output-16-stream) () 16)

(scl:defwhopper (:new-output-buffer pv-host-output-16-stream) ()
  (multiple-value-bind (buffer start end)
      (scl:continue-whopper)
    (setq buffer8 buffer)
    (adjust-array buffer16 (floor end 2) :displaced-to buffer :displaced-index-offset 0)
    (values buffer16 (floor start 2) (floor end 2))))

(scl:defwhopper (:send-output-buffer pv-host-output-16-stream) (buf end eor)
  (declare (ignore buf))
  (scl:continue-whopper buffer8 (* 2 end) eor))

(scl:defwhopper (:discard-output-buffer pv-host-output-16-stream) (buf)
  (declare (ignore buf))
  (scl:continue-whopper buffer8))

(scl:compile-flavor-methods pv-host-output-16-stream)

(scl:defflavor pv-host-character-output-stream ()
    (pv-host-output-stream-mixin
     si:output-pointer-remembering-mixin
     tcp::unix-translating-buffered-output-stream-mixin
     si:buffered-output-character-stream))

(scl:compile-flavor-methods pv-host-character-output-stream)

;;; ============================================================================
;;; Host Registration & Status
;;; ============================================================================

(defvar *pv-host-file-host* nil
  "Singleton PV-HOST-FILE-HOST instance registered as physical host HOST:.")

(defun host-filesystem-ready-p ()
  "Return T when IVPV RPC is active and host advertised PV_RPC_STATUS_FS_READY."
  (and *ivpv-present*
       *ivpv-rpc-enabled*
       (let ((st (safe-vme-read +ivpv-reg-rpc-status+)))
         (and (integerp st)
              (logtest st +pv-rpc-status-host-ready+)
              (logtest st +pv-rpc-status-chan-valid+)
              (logtest st +pv-rpc-status-fs-ready+)))))

(defun register-host-filesystem ()
  "Create and register the physical HOST: file host in FS:*PATHNAME-HOST-LIST*."
  (unless *pv-host-file-host*
    (setq *pv-host-file-host* (scl:make-instance 'pv-host-file-host)))
  (when (boundp 'fs:*pathname-host-list*)
    (scl:without-interrupts
      (pushnew *pv-host-file-host* fs:*pathname-host-list*)))
  *pv-host-file-host*)
