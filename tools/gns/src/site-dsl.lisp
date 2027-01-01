;;;; SPDX-License-Identifier: MIT
;;;; Declarative S-expression Site & Namespace DSL (all 7 Genera Namespace classes)
;;;; plus NAMESPACE v6/v5 wire serialization, WHO-AM-I lookup, and query engine.
;;;;
;;;; Reference: docs/chaosnet-protocols-and-site-bootstrap.md §4.4

(in-package #:gns.site)

;;; ---------------------------------------------------------------------------
;;; Data Structures
;;; ---------------------------------------------------------------------------

(defstruct ns-object
  (class :host :type keyword) ; :namespace :site :network :host :user :printer :file-system
  (name "" :type string)      ; Canonical uppercase primary name
  (namespace nil)             ; Canonical uppercase namespace name (or NIL for global)
  (attrs nil :type list))     ; Alist of (attr-keyword . value) in definition order

(defstruct server-config
  (host "GNS-SRV" :type string)
  (chudp-port +chudp-default-port+ :type fixnum)
  (tcp-offset 0 :type fixnum)
  (tap-interface nil)
  (eth-interface nil)
  (nfile-root "./site-root")
  (auto-sys-translations t)
  (spool-dir "./spool")
  (post-print-hook nil)
  (mail-dir "./mail")
  (tape-drives nil)
  (allow-eval nil))

(defstruct site-db
  (timestamp (universal-time-now) :type integer)
  (server-config (make-server-config))
  (objects nil :type list) ; List of ns-object in insertion order
  (lock (make-lock "site-db")))

(defvar *site-db* (make-site-db)
  "Active site & namespace database populated by DEFINE-* forms.")

(defun reset-site-db ()
  (setf *site-db* (make-site-db)))

(defun %sym-or-str (x)
  (etypecase x
    (null nil)
    (string (string-upcase x))
    (symbol (string-upcase (symbol-name x)))
    (integer (princ-to-string x))))

(defun %raw-str (x)
  (etypecase x
    (null "")
    (string x)
    (symbol (symbol-name x))
    (integer (princ-to-string x))))

(defun %plist-to-alist (plist)
  (loop for (k v) on plist by #'cddr
        collect (cons k v)))

(defun %register-ns-object (class name plist)
  (let* ((cname (%sym-or-str name))
         (attrs (%plist-to-alist plist))
         (ns-attr (or (cdr (assoc :namespace attrs))
                      (cdr (assoc :local-namespace attrs))
                      (default-namespace-name *site-db*)))
         (ns-name (if (member class '(:namespace :site))
                      (when ns-attr (%sym-or-str ns-attr))
                      (when ns-attr (%sym-or-str ns-attr))))
         (obj (make-ns-object :class class
                              :name cname
                              :namespace ns-name
                              :attrs attrs)))
    ;; Replace existing object with same class + name if redefined
    (setf (site-db-objects *site-db*)
          (append (remove-if (lambda (o)
                               (and (eq (ns-object-class o) class)
                                    (string-equal (ns-object-name o) cname)))
                             (site-db-objects *site-db*))
                  (list obj))
          (site-db-timestamp *site-db*) (universal-time-now))
    obj))

;;; ---------------------------------------------------------------------------
;;; S-Expression Site DSL Macros
;;; ---------------------------------------------------------------------------

(defmacro define-namespace (name &body plist)
  `(%register-ns-object :namespace ',name (list ,@plist)))

(defmacro define-site (name &body plist)
  `(%register-ns-object :site ',name (list ,@plist)))

(defmacro define-network (name &body plist)
  `(%register-ns-object :network ',name (list ,@plist)))

(defmacro define-host (name &body plist)
  `(%register-ns-object :host ',name (list ,@plist)))

(defmacro define-user (name &body plist)
  `(%register-ns-object :user ',name (list ,@plist)))

(defmacro define-printer (name &body plist)
  `(%register-ns-object :printer ',name (list ,@plist)))

(defmacro define-file-system (name &body plist)
  `(%register-ns-object :file-system ',name (list ,@plist)))

(defmacro define-server (&body plist)
  `(%apply-server-config (list ,@plist)))

(defun %apply-server-config (plist)
  (let ((cfg (site-db-server-config *site-db*)))
    (loop for (k v) on plist by #'cddr
          do (case k
               (:host (setf (server-config-host cfg) (%sym-or-str v)))
               (:chudp-port (setf (server-config-chudp-port cfg) v))
               (:tcp-offset (setf (server-config-tcp-offset cfg) v))
               (:tap-interface (setf (server-config-tap-interface cfg) v))
               (:eth-interface (setf (server-config-eth-interface cfg) v))
               (:nfile-root (setf (server-config-nfile-root cfg) v))
               (:auto-sys-translations (setf (server-config-auto-sys-translations cfg) v))
               (:spool-dir (setf (server-config-spool-dir cfg) v))
               (:post-print-hook (setf (server-config-post-print-hook cfg) v))
               (:mail-dir (setf (server-config-mail-dir cfg) v))
               (:tape-drives (setf (server-config-tape-drives cfg) v))
               (:allow-eval (setf (server-config-allow-eval cfg) v))))
    cfg))

(defun load-site-file (path &key (reset t))
  "Load a declarative S-expression site configuration file into *SITE-DB*."
  (when reset (reset-site-db))
  (let ((*package* (find-package :gns-user)))
    (load path))
  *site-db*)

;;; ---------------------------------------------------------------------------
;;; Query, Lookup & WHO-AM-I Helpers
;;; ---------------------------------------------------------------------------

(defun default-namespace-name (&optional (db *site-db*))
  (let ((ns (find :namespace (site-db-objects db) :key #'ns-object-class)))
    (when ns (ns-object-name ns))))

(defun list-ns-objects (db &optional class)
  (if class
      (remove-if-not (lambda (o) (eq (ns-object-class o) class))
                     (site-db-objects db))
      (site-db-objects db)))

(defun %object-all-names (obj)
  (let ((names (list (ns-object-name obj))))
    (dolist (pair (ns-object-attrs obj))
      (when (member (car pair) '(:nickname :nicknames :short-name :short-names))
        (dolist (n (if (listp (cdr pair)) (cdr pair) (list (cdr pair))))
          (pushnew (%sym-or-str n) names :test #'string-equal))))
    (nreverse names)))

(defun %strip-ns-prefix (str)
  "Split \"NS|NAME\" into (VALUES \"NAME\" \"NS\"), or (VALUES STR NIL) if unqualified."
  (let* ((s (%raw-str str))
         (bar (position #\| s)))
    (if bar
        (values (subseq s (1+ bar)) (subseq s 0 bar))
        (values s nil))))

(defun %ns-prefix-matches-obj-p (obj ns-prefix)
  (or (null ns-prefix)
      (zerop (length ns-prefix))
      (null (ns-object-namespace obj))
      (string-equal (ns-object-namespace obj) ns-prefix)))

(defun find-ns-object (db class name)
  (multiple-value-bind (base ns-prefix) (%strip-ns-prefix (%sym-or-str name))
    (find-if (lambda (o)
               (and (eq (ns-object-class o) class)
                    (%ns-prefix-matches-obj-p o ns-prefix)
                    (member base (%object-all-names o) :test #'string-equal)))
             (site-db-objects db))))

(defun %host-addresses (obj)
  "Normalize :ADDRESS / :ADDRESSES entries into a list of (net-kw addr-str options-list)."
  (let ((raw nil))
    (dolist (pair (ns-object-attrs obj))
      (when (member (car pair) '(:address :addresses))
        (let ((v (cdr pair)))
          (if (and (consp v) (consp (car v)))
              (setf raw (append raw v))
              (push v raw)))))
    (mapcar (lambda (entry)
              (let ((net (first entry))
                    (addr (second entry))
                    (opts (cddr entry)))
                (list (%sym-or-str net)
                      (if (and (string-equal (%sym-or-str net) "CHAOS") (integerp addr))
                          (format-chaos-addr addr)
                          (%raw-str addr))
                      (if (and (= (length opts) 1) (listp (first opts)))
                          (first opts)
                          opts))))
            raw)))

(defun find-host-by-chaos-addr (db chaos-addr)
  (let ((target (logand #xFFFF (if (integerp chaos-addr)
                                   chaos-addr
                                   (parse-chaos-addr chaos-addr)))))
    (find-if (lambda (o)
               (and (eq (ns-object-class o) :host)
                    (some (lambda (a)
                            (and (string-equal (first a) "CHAOS")
                                 (= (parse-chaos-addr (second a)) target)))
                          (%host-addresses o))))
             (site-db-objects db))))

(defun find-host-by-ip-addr (db ip-addr)
  (let ((target (ipv4-vector-to-string ip-addr)))
    (find-if (lambda (o)
               (and (eq (ns-object-class o) :host)
                    (some (lambda (a)
                            (and (member (first a) '("INTERNET" "IP") :test #'string-equal)
                                 (string-equal (second a) target)))
                          (%host-addresses o))))
             (site-db-objects db))))

(defun who-am-i-lookup (db &key chaos-addr ip-addr)
  "Reverse-lookup a client host by CHAOS-ADDR or IP-ADDR.
Returns (VALUES namespace-name host-name) or (VALUES NIL NIL)."
  (let ((host (or (when chaos-addr (find-host-by-chaos-addr db chaos-addr))
                  (when ip-addr (find-host-by-ip-addr db ip-addr)))))
    (if host
        (values (or (ns-object-namespace host) (default-namespace-name db))
                (ns-object-name host))
        (values nil nil))))

(defun get-server-host-name (&optional (db *site-db*))
  (server-config-host (site-db-server-config db)))

(defun get-server-chaos-addr (&optional (db *site-db*))
  (let* ((hname (get-server-host-name db))
         (host (find-ns-object db :host hname)))
    (when host
      (let ((entry (find "CHAOS" (%host-addresses host) :key #'first :test #'string-equal)))
        (when entry
          (parse-chaos-addr (second entry)))))))

(defun get-site-directory (&optional (db *site-db*))
  (let ((site (find :site (site-db-objects db) :key #'ns-object-class)))
    (when site
      (cdr (assoc :site-directory (ns-object-attrs site))))))

(defun %attr-matches-filter-p (obj attr-key filter-tokens)
  (let ((val-str (format nil "~{~A~^ ~}" filter-tokens)))
    (cond
      ((eq attr-key :name)
       (multiple-value-bind (base ns-prefix) (%strip-ns-prefix val-str)
         (and (%ns-prefix-matches-obj-p obj ns-prefix)
              (or (string= base "*")
                  (member base (%object-all-names obj) :test #'string-equal)))))
      ((eq attr-key :address)
       (multiple-value-bind (net _ns)
           (if (first filter-tokens)
               (%strip-ns-prefix (first filter-tokens))
               (values nil nil))
         (declare (ignore _ns))
         (let ((addr (second filter-tokens)))
           (some (lambda (a)
                   (and (or (null net) (string= net "*") (string-equal (first a) net))
                        (or (null addr) (string= addr "*")
                            (if (string-equal (first a) "CHAOS")
                                (= (parse-chaos-addr (second a)) (parse-chaos-addr addr))
                                (string-equal (second a) addr)))))
                 (%host-addresses obj)))))
      (t
       (labels ((tokens-match-p (entry-tokens query-tokens)
                  (and (= (length entry-tokens) (length query-tokens))
                       (every (lambda (et qt)
                                (or (string= qt "*")
                                    (multiple-value-bind (qb _ns) (%strip-ns-prefix qt)
                                      (declare (ignore _ns))
                                      (or (string-equal et qt)
                                          (string-equal et qb)))))
                              entry-tokens query-tokens))))
         (multiple-value-bind (val-base _vns) (%strip-ns-prefix val-str)
           (declare (ignore _vns))
           (let ((pairs (remove-if-not (lambda (p)
                                         (or (eq (car p) attr-key)
                                             (and (eq attr-key :service)
                                                  (eq (car p) :services))))
                                       (ns-object-attrs obj))))
             (some (lambda (p)
                     (let ((v (cdr p)))
                       (cond
                         ((string= val-str "*") t)
                         ((listp v)
                          (let ((flat-toks (unless (some #'listp v)
                                             (mapcar #'%raw-str v)))
                                (joined (unless (some #'listp v)
                                          (format nil "~{~A~^ ~}" (mapcar #'%raw-str v)))))
                            (or (and flat-toks (tokens-match-p flat-toks filter-tokens))
                                (and joined (or (string-equal joined val-str)
                                                (string-equal joined val-base)))
                                (some (lambda (el)
                                        (if (listp el)
                                            (let ((etoks (mapcar #'%raw-str el)))
                                              (or (tokens-match-p etoks filter-tokens)
                                                  (string-equal (format nil "~{~A~^ ~}" etoks) val-str)))
                                            (let ((es (%raw-str el)))
                                              (or (string-equal es val-str)
                                                  (string-equal es val-base)))))
                                      v))))
                         (t (or (string-equal (%raw-str v) val-str)
                                (string-equal (%raw-str v) val-base))))))
                   pairs))))))))

(defun %bump-db-timestamp (db)
  (let ((now (universal-time-now)))
    (setf (site-db-timestamp db)
          (if (> now (site-db-timestamp db))
              now
              (1+ (site-db-timestamp db))))))

(defun upsert-ns-object (db class namespace name attrs)
  "Create or replace an NS-OBJECT of CLASS/NAME in NAMESPACE with ATTRS alist.
Returns (VALUES obj new-timestamp)."
  (multiple-value-bind (base ns-prefix) (%strip-ns-prefix (%sym-or-str name))
    (let* ((cname (string-upcase base))
           (ns-name (let ((n (or ns-prefix namespace (default-namespace-name db))))
                      (when n (%sym-or-str n))))
           (obj (make-ns-object :class class
                                :name cname
                                :namespace ns-name
                                :attrs attrs)))
      (with-lock ((site-db-lock db))
        (setf (site-db-objects db)
              (append (remove-if (lambda (o)
                                   (and (eq (ns-object-class o) class)
                                        (string-equal (ns-object-name o) cname)
                                        (or (member class '(:namespace :site))
                                            (null ns-name)
                                            (null (ns-object-namespace o))
                                            (string-equal (ns-object-namespace o) ns-name))))
                                 (site-db-objects db))
                      (list obj)))
        (values obj (%bump-db-timestamp db))))))

(defun delete-ns-object (db class namespace name)
  "Delete NS-OBJECT matching CLASS/NAME in NAMESPACE from DB.
Returns (VALUES deleted-p new-timestamp)."
  (multiple-value-bind (base ns-prefix) (%strip-ns-prefix (%sym-or-str name))
    (let* ((cname (string-upcase base))
           (ns-name (let ((n (or ns-prefix namespace (default-namespace-name db))))
                      (when n (%sym-or-str n)))))
      (with-lock ((site-db-lock db))
        (let* ((before (length (site-db-objects db)))
               (after-list
                 (remove-if (lambda (o)
                              (and (eq (ns-object-class o) class)
                                   (or (member class '(:namespace :site))
                                       (null ns-name)
                                       (null (ns-object-namespace o))
                                       (string-equal (ns-object-namespace o) ns-name))
                                   (member cname (%object-all-names o) :test #'string-equal)))
                            (site-db-objects db))))
          (setf (site-db-objects db) after-list)
          (let ((deleted-p (< (length after-list) before)))
            (values deleted-p (if deleted-p (%bump-db-timestamp db) (site-db-timestamp db)))))))))

(defun query-ns-objects (db namespace class &key filters)
  "Query objects of CLASS in NAMESPACE matching FILTERS (list of (attr-kw . token-list))."
  (let ((ns-up (when namespace (%sym-or-str namespace))))
    (with-lock ((site-db-lock db))
      (remove-if-not
       (lambda (o)
         (and (eq (ns-object-class o) class)
              (or (null ns-up)
                  (member class '(:namespace :site))
                  (null (ns-object-namespace o))
                  (string-equal (ns-object-namespace o) ns-up))
              (every (lambda (f) (%attr-matches-filter-p o (car f) (cdr f)))
                     filters)))
       (site-db-objects db)))))

(defun complete-ns-names (db namespace class prefix)
  "Return primary names of objects of CLASS in NAMESPACE starting with PREFIX."
  (let* ((pref (string-upcase prefix))
         (plen (length pref))
         (objs (query-ns-objects db namespace class)))
    (loop for o in objs
          when (some (lambda (n)
                       (and (>= (length n) plen)
                            (string-equal n pref :end1 plen)))
                     (%object-all-names o))
            collect (ns-object-name o))))

;;; ---------------------------------------------------------------------------
;;; NAMESPACE v6 / v5 Wire Serialization & Lexer
;;; ---------------------------------------------------------------------------

(defun format-ns-record-string (str &key (quote-p t))
  "Format STR per Genera PRINT-RECORD-STRING (namespace-parse.lisp:466-480)."
  (let ((s (%raw-str str)))
    (if (and quote-p
             (or (zerop (length s))
                 (some (lambda (ch)
                         (or (char= ch #\")
                             (char= ch #\Space)
                             (char= ch #\Tab)
                             (char= ch #\Newline)
                             (char= ch #\Return)
                             (= (char-code ch) +lispm-cr+)
                             (= (char-code ch) +lispm-tab+)))
                       s)))
        (with-output-to-string (out)
          (write-char #\" out)
          (loop for ch across s
                do (when (or (char= ch #\") (char= ch #\\))
                     (write-char #\\ out))
                   (write-char ch out))
          (write-char #\" out))
        s)))

(defun %emit-line (out fmt &rest args)
  (apply #'format out fmt args)
  (write-char (code-char +lispm-cr+) out))

(defun %format-token-val (v &key (quote-p t) (upcase-p nil))
  (let ((s (if upcase-p (%sym-or-str v) (%raw-str v))))
    (format-ns-record-string s :quote-p quote-p)))

(defun %serialize-attr-lines (out class key val version)
  (declare (ignore class))
  (case key
    (:namespace nil) ; implicit metadata, not an attribute line
    ((:address :addresses)
     (let ((entries (if (and (consp val) (consp (car val))) val (list val))))
       (dolist (e entries)
         (let* ((net (%sym-or-str (first e)))
                (raw-addr (second e))
                (addr-str (if (and (string-equal net "CHAOS") (integerp raw-addr))
                              (format-chaos-addr raw-addr)
                              (%raw-str raw-addr)))
                (opts (cddr e))
                (opt-list (if (and (= (length opts) 1) (listp (first opts)))
                              (first opts)
                              opts)))
           ;; CRITICAL v6 vs v5 quirk (docs/chaosnet-protocols-and-site-bootstrap.md §4.4):
           ;; v6 :ADDRESS is (:ELEMENT :TRIPLE :NETWORK :TOKEN :SET :TOKEN) -> trailing space when opts NIL!
           ;; v5 :ADDRESS is (:ELEMENT :PAIR :NETWORK :TOKEN) -> no trailing space.
           (if (>= version 6)
               (if opt-list
                   (%emit-line out "ADDRESS ~A ~A ~{~A~^ ~}"
                               net
                               (format-ns-record-string addr-str)
                               (mapcar (lambda (x) (format-ns-record-string (%raw-str x))) opt-list))
                   (%emit-line out "ADDRESS ~A ~A " net (format-ns-record-string addr-str)))
               (%emit-line out "ADDRESS ~A ~A" net (format-ns-record-string addr-str)))))))
    ((:service :services)
     (let ((entries (if (and (consp val) (consp (car val))) val (list val))))
       (dolist (e entries)
         (%emit-line out "SERVICE ~{~A~^ ~}" (mapcar #'%sym-or-str e)))))
    ((:nickname :nicknames)
     (dolist (n (if (listp val) val (list val)))
       (%emit-line out "NICKNAME ~A" (%format-token-val n :upcase-p t))))
    ((:short-name :short-names)
     (dolist (n (if (listp val) val (list val)))
       (%emit-line out "SHORT-NAME ~A" (%format-token-val n :upcase-p t))))
    ((:primary-name-server :secondary-name-server)
     (dolist (h (if (listp val) val (list val)))
       (%emit-line out "~A ~A" (symbol-name key) (%sym-or-str h))))
    (:search-rules
     (when val
       (%emit-line out "SEARCH-RULES ~{~A~^ ~}"
                   (mapcar #'%sym-or-str (if (listp val) val (list val))))))
    ((:login-name :login-names)
     (let ((entries (if (and (consp val) (consp (car val))) val (list val))))
       (dolist (e entries)
         (%emit-line out "LOGIN-NAME ~A ~A"
                     (format-ns-record-string (%raw-str (first e)))
                     (%sym-or-str (second e))))))
    (:mail-address
     (if (consp val)
         (%emit-line out "MAIL-ADDRESS ~A ~A"
                     (format-ns-record-string (%raw-str (first val)))
                     (%sym-or-str (second val)))
         (%emit-line out "MAIL-ADDRESS ~A" (format-ns-record-string (%raw-str val)))))
    ((:format :formats :protocol :protocols)
     (let ((kname (if (member key '(:format :formats)) "FORMAT" "PROTOCOL")))
       (dolist (el (if (listp val) val (list val)))
         (%emit-line out "~A ~A" kname (%sym-or-str el)))))
    ((:user-property :user-properties)
     (let ((entries (if (and (consp val) (consp (car val))) val (list val))))
       (dolist (e entries)
         (%emit-line out "USER-PROPERTY ~A ~A"
                     (%sym-or-str (first e))
                     (format-ns-record-string (%raw-str (second e)))))))
    ((:pretty-name :site-directory :descriptor-file :lispm-name :personal-name
      :root-directory :work-address :work-phone :home-address :home-phone
      :project :supervisor :affiliation :remarks :fonts-widths-file)
     (%emit-line out "~A ~A" (symbol-name key) (format-ns-record-string (%raw-str val))))
    ((:console-location :printer-location :body-character-style :heading-character-style)
     (%emit-line out "~A ~{~A~^ ~}"
                 (symbol-name key)
                 (mapcar (lambda (x) (format-ns-record-string (%raw-str x)))
                         (if (listp val) val (list val)))))
    ((:character-size :page-size)
     (%emit-line out "~A ~{~A~^ ~}"
                 (symbol-name key)
                 (mapcar (lambda (x) (format-ns-record-string (%raw-str x)))
                         (if (listp val) val (list val)))))
    (otherwise
     (cond
       ((null val) nil)
       ((consp val)
        (%emit-line out "~A ~{~A~^ ~}"
                    (symbol-name key)
                    (mapcar (lambda (x) (format-ns-record-string (%raw-str x))) val)))
       ((symbolp val)
        (%emit-line out "~A ~A" (symbol-name key) (%sym-or-str val)))
       (t
        (%emit-line out "~A ~A" (symbol-name key) (format-ns-record-string (%raw-str val))))))))

(defun serialize-ns-object (obj &key (version 6))
  "Serialize NS-OBJECT into a Genera NAMESPACE wire record (using 0x8D newlines, ending in \\r\\r)."
  (with-output-to-string (out)
    (%emit-line out "~A ~A" (symbol-name (ns-object-class obj)) (ns-object-name obj))
    (dolist (pair (ns-object-attrs obj))
      (%serialize-attr-lines out (ns-object-class obj) (car pair) (cdr pair) version))
    ;; Blank line terminator for record
    (write-char (code-char +lispm-cr+) out)))

(defun serialize-complete-dump (db namespace-name &key (version 6))
  "Serialize a full INCREMENTAL COMPLETE dump per WRITE-COMPLETE-DUMP ordering."
  (let ((ns-up (%sym-or-str namespace-name)))
    (with-output-to-string (out)
      (%emit-line out "TIMESTAMP ~D" (site-db-timestamp db))
      (write-char (code-char +lispm-cr+) out)
      ;; 1. NAMESPACE record
      (let ((ns (find-ns-object db :namespace ns-up)))
        (when ns (write-string (serialize-ns-object ns :version version) out)))
      ;; 2. SITE records whose :LOCAL-NAMESPACE matches
      (dolist (site (list-ns-objects db :site))
        (let ((lns (cdr (assoc :local-namespace (ns-object-attrs site)))))
          (when (or (null lns) (string-equal (%sym-or-str lns) ns-up))
            (write-string (serialize-ns-object site :version version) out))))
      ;; 3. Non-globally-named classes in *ALL-CLASSES* order
      (dolist (cls (if (>= version 5)
                       '(:file-system :user :printer :network :host)
                       '(:user :printer :network :host)))
        (dolist (obj (query-ns-objects db ns-up cls))
          (write-string (serialize-ns-object obj :version version) out)))
      ;; 4. Trailing \r end-of-dump marker
      (write-char (code-char +lispm-cr+) out))))

(defun parse-ns-record-tokens (line &key (comments-p t))
  "Lex a single NAMESPACE wire line into a list of tokens per PARSE-RECORD-AS-TOKENS."
  (let ((len (length line))
        (i 0)
        (tokens nil))
    (labels ((ws-p (ch)
               (or (char= ch #\Space)
                   (char= ch #\Tab)
                   (= (char-code ch) +lispm-tab+))))
      (loop while (< i len)
            do (loop while (and (< i len) (ws-p (char line i)))
                     do (incf i))
               (when (>= i len) (return))
               (let ((ch (char line i)))
                 (cond
                   ((and comments-p (char= ch #\;))
                    (return))
                   ((char= ch #\")
                    (incf i)
                    (let ((buf (make-array 16 :element-type 'character :adjustable t :fill-pointer 0)))
                      (loop while (< i len)
                            for c = (char line i)
                            do (incf i)
                               (cond
                                 ((char= c #\\)
                                  (when (< i len)
                                    (vector-push-extend (char line i) buf)
                                    (incf i)))
                                 ((char= c #\")
                                  (return))
                                 (t
                                  (vector-push-extend c buf))))
                      (push (coerce buf 'string) tokens)))
                   (t
                    (let ((buf (make-array 16 :element-type 'character :adjustable t :fill-pointer 0)))
                      (loop while (and (< i len) (not (ws-p (char line i))))
                            for c = (char line i)
                            do (incf i)
                               (if (and (char= c #\\) (< i len))
                                   (progn
                                     (vector-push-extend (char line i) buf)
                                     (incf i))
                                   (vector-push-extend c buf)))
                      (push (coerce buf 'string) tokens)))))))
    (nreverse tokens)))
