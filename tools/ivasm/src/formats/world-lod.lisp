;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: IVASM.FORMATS; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; formats/world-lod.lisp — OpenGenera .VLOD (VLM V1/V2) & Ivory .ILOD world file backend.
;;;;
;;;; Header & load maps use Ivory 1,280-byte pages (256 Qs, 20-byte tag-first chunks).
;;;; VLM .VLOD data/tag pages use 8 KiB blocks (4 data blocks + 1 tag block per 8,192-Q page).

(in-package "IVASM.FORMATS")

(define-constant +vlod-cookie-le+          #xA38A8988) ; octal 024342504610
(define-constant +vlod-cookie-be+          #x88898AA3) ; octal 021042305243
(define-constant +ilod-cookie-le+          #x634A4948) ; octal 014322444510

(define-constant +vlod-v1-ver-arch+        #o40000200) ; #x00800080
(define-constant +vlod-v2-ver-arch+        #o40000201) ; #x00800081

(define-constant +vlod-block-size+         8192)
(define-constant +vlod-page-qs+            8192)
(define-constant +vlod-blocks-per-data+    4)
(define-constant +vlod-blocks-per-tags+    1)
(define-constant +ilod-page-qs+            256)
(define-constant +ilod-page-bytes+         1280)

(define-constant +load-map-data-pages+     0)
(define-constant +load-map-constant+       1)
(define-constant +load-map-constant-inc+   2)
(define-constant +load-map-copy+           3)

(defstruct world-load-map-entry
  (address 0 :type integer)
  (opcode 0 :type integer)
  (count 0 :type integer)
  (data 0 :type integer))

(defstruct world-lod-info
  (kind :vlod)
  (version nil)
  (byte-swapped-p nil)
  (file-size 0 :type integer)
  (data-page-base 0 :type integer)
  (tags-page-base 0 :type integer)
  (sysout-generation 0 :type integer)
  (timestamp1 0 :type integer)
  (timestamp2 0 :type integer)
  (parent-timestamp1 0 :type integer)
  (parent-timestamp2 0 :type integer)
  (wired-entries nil)
  (unwired-entries nil))

(defclass vlod-format (binary-format) ())
(defmethod format-name ((fmt vlod-format)) :vlod)

(defclass ilod-format (binary-format) ())
(defmethod format-name ((fmt ilod-format)) :ilod)

(defun bswap32 (u)
  (logior (ash (ldb (byte 8 0) u) 24)
          (ash (ldb (byte 8 8) u) 16)
          (ash (ldb (byte 8 16) u) 8)
          (ldb (byte 8 24) u)))

(defun world-read-ivory-q (octets q-index)
  "Read Q-INDEX (0-based across 1,280-byte Ivory pages) from OCTETS."
  (let* ((page (ash q-index -8))
         (q (logand q-index #xFF))
         (page-off (* page +ilod-page-bytes+))
         (chunk (ash q -2))
         (lane (logand q 3))
         (chunk-off (+ page-off (* chunk 20))))
    (when (> (+ chunk-off 20) (length octets))
      (error "World file truncated reading Q ~D (page ~D, offset ~D, file size ~D)"
             q-index page chunk-off (length octets)))
    (let* ((tag (aref octets (+ chunk-off lane)))
           (data (u32-le-ref octets (+ chunk-off 4 (* lane 4)))))
      (make-ivory-word (ldb (byte 2 6) tag) (ldb (byte 6 0) tag) data))))

(defun world-write-ivory-q (octets q-index word)
  "Write 40-bit Ivory WORD at Q-INDEX into 1,280-byte-paged OCTETS."
  (let* ((page (ash q-index -8))
         (q (logand q-index #xFF))
         (page-off (* page +ilod-page-bytes+))
         (chunk (ash q -2))
         (lane (logand q 3))
         (chunk-off (+ page-off (* chunk 20)))
         (tag (logior (ash (ivory-word-cdr word) 6) (ivory-word-dtp word)))
         (data (ivory-word-data word)))
    (setf (aref octets (+ chunk-off lane)) tag)
    (let ((doff (+ chunk-off 4 (* lane 4))))
      (setf (aref octets doff)       (ldb (byte 8 0) data)
            (aref octets (+ doff 1)) (ldb (byte 8 8) data)
            (aref octets (+ doff 2)) (ldb (byte 8 16) data)
            (aref octets (+ doff 3)) (ldb (byte 8 24) data)))))

(defun world-read-load-map (octets start-q count)
  (let ((entries (make-array count)))
    (dotimes (i count (values entries (+ start-q (* count 3))))
      (let* ((base (+ start-q (* i 3)))
             (q-addr (world-read-ivory-q octets base))
             (q-op   (world-read-ivory-q octets (+ base 1)))
             (q-data (world-read-ivory-q octets (+ base 2)))
             (op-raw (ivory-word-data q-op)))
        (setf (aref entries i)
              (make-world-load-map-entry
               :address (ivory-word-data q-addr)
               :opcode (ldb (byte 8 24) op-raw)
               :count (ldb (byte 24 0) op-raw)
               :data q-data))))))

(defun parse-world-lod (octets)
  "Parse the header and load maps of an OpenGenera .VLOD or Ivory .ILOD world file."
  (when (< (length octets) +ilod-page-bytes+)
    (error "World file too short: ~D bytes (minimum ~D)" (length octets) +ilod-page-bytes+))
  (let* ((cookie (u32-le-ref octets 0))
         (kind nil)
         (swapped nil))
    (cond
      ((= cookie +vlod-cookie-le+) (setf kind :vlod swapped nil))
      ((= cookie +vlod-cookie-be+) (setf kind :vlod swapped t))
      ((= cookie +ilod-cookie-le+) (setf kind :ilod swapped nil))
      (t (error "Unrecognized world file cookie #x~8,'0X" cookie)))
    (let ((version nil)
          (wired-q 1)
          (unwired-q nil)
          (page-bases-q nil)
          (sysout-q nil)
          (first-map-q 8))
      (if (eq kind :vlod)
          (let ((ver-arch (ivory-word-data (world-read-ivory-q octets 0))))
            (cond
              ((= ver-arch +vlod-v1-ver-arch+)
               (setf version 1 wired-q 1 unwired-q nil page-bases-q 3 sysout-q nil first-map-q 8))
              ((= ver-arch +vlod-v2-ver-arch+)
               (setf version 2 wired-q 1 unwired-q nil page-bases-q 2 sysout-q 3 first-map-q 8))
              (t (error "Unsupported VLM .vlod version/arch word #x~8,'0X" ver-arch))))
          (setf version 1 wired-q 1 unwired-q 2 page-bases-q nil sysout-q nil first-map-q 8))
      (let* ((n-wired (ivory-word-data (world-read-ivory-q octets wired-q)))
             (n-unwired (if unwired-q (ivory-word-data (world-read-ivory-q octets unwired-q)) 0))
             (pb-raw (if page-bases-q (ivory-word-data (world-read-ivory-q octets page-bases-q)) 0))
             (data-base (ldb (byte 28 0) pb-raw))
             (tags-base (ldb (byte 4 28) pb-raw))
             (gen (if sysout-q (ivory-word-data (world-read-ivory-q octets sysout-q)) 0))
             (ts1 (if sysout-q (ivory-word-data (world-read-ivory-q octets (+ sysout-q 1))) 0))
             (ts2 (if sysout-q (ivory-word-data (world-read-ivory-q octets (+ sysout-q 2))) 0))
             (pts1 (if sysout-q (ivory-word-data (world-read-ivory-q octets (+ sysout-q 3))) 0))
             (pts2 (if sysout-q (ivory-word-data (world-read-ivory-q octets (+ sysout-q 4))) 0)))
        (multiple-value-bind (wired next-q) (world-read-load-map octets first-map-q n-wired)
          (multiple-value-bind (unwired end-q) (world-read-load-map octets next-q n-unwired)
            (declare (ignore end-q))
            (make-world-lod-info
             :kind kind
             :version version
             :byte-swapped-p swapped
             :file-size (length octets)
             :data-page-base data-base
             :tags-page-base tags-base
             :sysout-generation gen
             :timestamp1 ts1
             :timestamp2 ts2
             :parent-timestamp1 pts1
             :parent-timestamp2 pts2
             :wired-entries wired
             :unwired-entries unwired)))))))

(defun world-vlod-read-page-q (octets info page-num q-in-page)
  "Read Q-IN-PAGE (0..8191) from VLM .VLOD PAGE-NUM."
  (let* ((data-off (+ (* +vlod-block-size+
                         (+ (world-lod-info-data-page-base info)
                            (* page-num +vlod-blocks-per-data+)))
                      (* q-in-page 4)))
         (tag-off (+ (* +vlod-block-size+
                        (+ (world-lod-info-tags-page-base info)
                           (* page-num +vlod-blocks-per-tags+)))
                     q-in-page)))
    (when (or (> (+ data-off 4) (length octets))
              (>= tag-off (length octets)))
      (error "VLM .vlod truncated at page ~D Q ~D (data-off=~D tag-off=~D len=~D)"
             page-num q-in-page data-off tag-off (length octets)))
    (let* ((raw (u32-le-ref octets data-off))
           (data (if (world-lod-info-byte-swapped-p info) (bswap32 raw) raw))
           (tag (aref octets tag-off)))
      (make-ivory-word (ldb (byte 2 6) tag) (ldb (byte 6 0) tag) data))))

(defun world-read-entry-word (octets info entry offset)
  "Read word at OFFSET (0 <= offset < count) within load-map ENTRY."
  (let ((op (world-load-map-entry-opcode entry))
        (val (world-load-map-entry-data entry)))
    (case op
      (0 ; LoadMapDataPages
       (let ((start-page (ivory-word-data val)))
         (if (eq (world-lod-info-kind info) :vlod)
             (multiple-value-bind (dp q) (floor offset +vlod-page-qs+)
               (world-vlod-read-page-q octets info (+ start-page dp) q))
             (world-read-ivory-q octets (+ (* start-page +ilod-page-qs+) offset)))))
      (1 ; LoadMapConstant
       val)
      (2 ; LoadMapConstantIncremented
       (make-ivory-word (ivory-word-cdr val)
                        (ivory-word-dtp val)
                        (logand (+ (ivory-word-data val) offset) #xFFFFFFFF)))
      (otherwise
       (make-ivory-word 0 0 0)))))

(defun world-lod-find-entry (entries vma)
  (when entries
    (loop for i from 0 below (length entries)
          for e = (aref entries i)
          for base = (world-load-map-entry-address e)
          for cnt = (world-load-map-entry-count e)
          when (and (>= vma base) (< vma (+ base cnt)))
            return (values e (- vma base)))))

(defun world-lod-find-in-world (info vma)
  (multiple-value-bind (e o) (world-lod-find-entry (world-lod-info-wired-entries info) vma)
    (if e
        (values e o)
        (world-lod-find-entry (world-lod-info-unwired-entries info) vma))))

(defun world-lod-read-range (octets info start-vma count)
  "Read COUNT 40-bit Ivory words starting at START-VMA from world OCTETS.
Returns (values word-vector mapped-count)."
  (let ((words (make-array count :initial-element 0))
        (mapped 0))
    (dotimes (i count (values words mapped))
      (let ((vma (+ start-vma i)))
        (multiple-value-bind (entry off) (world-lod-find-in-world info vma)
          (when entry
            (incf mapped)
            (let ((op (world-load-map-entry-opcode entry)))
              (if (= op +load-map-copy+)
                  (let ((src-vma (logand (+ (ivory-word-data (world-load-map-entry-data entry)) off) #xFFFFFFFF)))
                    (multiple-value-bind (se so) (world-lod-find-in-world info src-vma)
                      (when se
                        (setf (aref words i) (world-read-entry-word octets info se so)))))
                  (setf (aref words i) (world-read-entry-word octets info entry off))))))))))

(defun world-load-map-opcode-name (op)
  (case op
    (0 "DataPages")
    (1 "Constant")
    (2 "ConstantInc")
    (3 "Copy")
    (otherwise (format nil "Op~D" op))))

(defun inspect-world-lod-common (octets stream)
  (let* ((info (parse-world-lod octets))
         (kind (world-lod-info-kind info))
         (wired (world-lod-info-wired-entries info))
         (unwired (world-lod-info-unwired-entries info))
         (op-counts (make-array 4 :initial-element 0))
         (op-words  (make-array 4 :initial-element 0))
         (total-words 0))
    (dolist (arr (list wired unwired))
      (when arr
        (dotimes (i (length arr))
          (let* ((e (aref arr i))
                 (op (world-load-map-entry-opcode e))
                 (cnt (world-load-map-entry-count e)))
            (incf total-words cnt)
            (when (<= 0 op 3)
              (incf (aref op-counts op))
              (incf (aref op-words op) cnt))))))
    (format stream "Format             : ~S (~A)~%"
            kind
            (if (eq kind :vlod)
                (format nil "OpenGenera VLM World v~D, ~A"
                        (world-lod-info-version info)
                        (if (world-lod-info-byte-swapped-p info) "big-endian/swapped" "little-endian"))
                "Symbolics Ivory World (.ILOD)"))
    (format stream "Total bytes        : ~D (~,2F MiB)~%"
            (world-lod-info-file-size info)
            (/ (world-lod-info-file-size info) 1048576.0))
    (when (eq kind :vlod)
      (format stream "Page bases         : tags-block=~D (off #x~X), data-block=~D (off #x~X)~%"
              (world-lod-info-tags-page-base info)
              (* (world-lod-info-tags-page-base info) +vlod-block-size+)
              (world-lod-info-data-page-base info)
              (* (world-lod-info-data-page-base info) +vlod-block-size+))
      (format stream "Sysout generation  : ~D (~A)~%"
              (world-lod-info-sysout-generation info)
              (if (zerop (world-lod-info-sysout-generation info))
                  "base world"
                  "incremental world / IDS"))
      (format stream "World UID          : #x~8,'0X:~8,'0X~%"
              (world-lod-info-timestamp1 info)
              (world-lod-info-timestamp2 info))
      (when (plusp (world-lod-info-sysout-generation info))
        (format stream "Parent World UID   : #x~8,'0X:~8,'0X~%"
                (world-lod-info-parent-timestamp1 info)
                (world-lod-info-parent-timestamp2 info))))
    (format stream "Load map entries   : wired=~D, unwired=~D (~D total mapped words)~%"
            (length wired) (length unwired) total-words)
    (format stream "  By opcode        : DataPages=~D (~D W), Constant=~D (~D W), ConstantInc=~D (~D W), Copy=~D (~D W)~%"
            (aref op-counts 0) (aref op-words 0)
            (aref op-counts 1) (aref op-words 1)
            (aref op-counts 2) (aref op-words 2)
            (aref op-counts 3) (aref op-words 3))
    (let ((show (min 12 (length wired))))
      (when (> show 0)
        (format stream "First ~D wired load map entries:~%" show)
        (dotimes (i show)
          (let ((e (aref wired i)))
            (format stream "  [~3D] VMA=#x~8,'0X  count=~8D  op=~11A  data=#x~8,'0X~%"
                    i
                    (world-load-map-entry-address e)
                    (world-load-map-entry-count e)
                    (world-load-map-opcode-name (world-load-map-entry-opcode e))
                    (ivory-word-data (world-load-map-entry-data e)))))
        (when (> (length wired) show)
          (format stream "  ... (~D more wired entries)~%" (- (length wired) show)))))
    (list :format kind
          :version (world-lod-info-version info)
          :bytes (world-lod-info-file-size info)
          :byte-swapped-p (world-lod-info-byte-swapped-p info)
          :data-page-base (world-lod-info-data-page-base info)
          :tags-page-base (world-lod-info-tags-page-base info)
          :sysout-generation (world-lod-info-sysout-generation info)
          :wired-entries (length wired)
          :unwired-entries (length unwired)
          :total-words total-words)))

(defmethod inspect-container ((fmt vlod-format) &optional octets (stream *standard-output*))
  (inspect-world-lod-common octets stream))

(defmethod inspect-container ((fmt ilod-format) &optional octets (stream *standard-output*))
  (inspect-world-lod-common octets stream))

(defun read-world-lod-container (octets expected-kind arch)
  (let* ((info (parse-world-lod octets))
         (wired (world-lod-info-wired-entries info))
         (total-data-words
           (loop for i from 0 below (length wired)
                 for e = (aref wired i)
                 when (= (world-load-map-entry-opcode e) +load-map-data-pages+)
                   sum (world-load-map-entry-count e))))
    (when (> total-data-words 65536)
      (error "World file has ~D mapped words (> 65536). Use `ivasm inspect` or `ivasm disasm --vma <hex> --count <n>` to inspect/disassemble a targeted VMA range."
             total-data-words))
    (let ((sections nil))
      (dotimes (i (length wired))
        (let ((e (aref wired i)))
          (when (= (world-load-map-entry-opcode e) +load-map-data-pages+)
            (let* ((cnt (world-load-map-entry-count e))
                   (vma (world-load-map-entry-address e))
                   (words (make-array cnt)))
              (dotimes (k cnt)
                (setf (aref words k) (world-read-entry-word octets info e k)))
              (push (make-ir-section
                     :name (intern (format nil "SEC-~D" i) :keyword)
                     :vma vma
                     :words words)
                    sections)))))
      (make-ir-module
       :arch (or arch (if (eq expected-kind :vlod) :ivory-vlm :ivory-rev4))
       :format expected-kind
       :meta (list :version (world-lod-info-version info)
                   :sysout-generation (world-lod-info-sysout-generation info)
                   :timestamp1 (world-lod-info-timestamp1 info)
                   :timestamp2 (world-lod-info-timestamp2 info)
                   :parent-timestamp1 (world-lod-info-parent-timestamp1 info)
                   :parent-timestamp2 (world-lod-info-parent-timestamp2 info))
       :sections (nreverse sections)))))

(defmethod read-container ((fmt vlod-format) octets &key (arch :ivory-vlm))
  (read-world-lod-container octets :vlod arch))

(defmethod read-container ((fmt ilod-format) octets &key (arch :ivory-rev4))
  (read-world-lod-container octets :ilod arch))

(defmethod write-container ((fmt vlod-format) module)
  "Serialize an IR-MODULE into a valid OpenGenera VLM V2 .VLOD world file."
  (let* ((sections (ir-module-sections module))
         (meta (ir-module-meta module))
         (n-entries (length sections))
         (header-qs (+ 8 (* n-entries 3)))
         (header-pages (max 1 (ceiling header-qs +ilod-page-qs+)))
         (header-bytes (* header-pages +ilod-page-bytes+))
         (tags-base (max 1 (ceiling header-bytes +vlod-block-size+)))
         (page-counts (mapcar (lambda (s) (max 1 (ceiling (length (ir-section-words s)) +vlod-page-qs+)))
                              sections))
         (total-pages (reduce #'+ page-counts :initial-value 0))
         (data-base (+ tags-base (* total-pages +vlod-blocks-per-tags+)))
         (total-blocks (+ data-base (* total-pages +vlod-blocks-per-data+)))
         (out (make-octet-vector (* total-blocks +vlod-block-size+) :initial-element 0)))
    (when (> tags-base #xF)
      (error "VLOD header too large: tags-base ~D exceeds 4-bit VLM V2 header field (max 15)"
             tags-base))
    ;; Write VLM V2 header Q0..Q7 (with cookie bytes in Q0..Q3 tag slots!)
    ;; Q0..Q3 tags = #x88, #x89, #x8A, #xA3 -> LE u32 #xA38A8988 (VLMWorldFileCookie)
    (let ((pb (logior (ash (logand tags-base #xF) 28)
                      (logand data-base #x0FFFFFFF))))
      (world-write-ivory-q out 0 (make-ivory-word (ldb (byte 2 6) #x88) (ldb (byte 6 0) #x88) +vlod-v2-ver-arch+))
      (world-write-ivory-q out 1 (make-ivory-word (ldb (byte 2 6) #x89) (ldb (byte 6 0) #x89) n-entries))
      (world-write-ivory-q out 2 (make-ivory-word (ldb (byte 2 6) #x8A) (ldb (byte 6 0) #x8A) pb))
      (world-write-ivory-q out 3 (make-ivory-word (ldb (byte 2 6) #xA3) (ldb (byte 6 0) #xA3)
                                                  (or (getf meta :sysout-generation) 0)))
      (world-write-ivory-q out 4 (make-ivory-word 0 #o10 (or (getf meta :timestamp1) 0)))
      (world-write-ivory-q out 5 (make-ivory-word 0 #o10 (or (getf meta :timestamp2) 0)))
      (world-write-ivory-q out 6 (make-ivory-word 0 #o10 (or (getf meta :parent-timestamp1) 0)))
      (world-write-ivory-q out 7 (make-ivory-word 0 #o10 (or (getf meta :parent-timestamp2) 0))))
    ;; Write load map entries + data/tag pages
    (let ((cur-page 0)
          (q 8))
      (loop for sec in sections
            for pcnt in page-counts
            do (let* ((words (ir-section-words sec))
                      (cnt (length words))
                      (vma (ir-section-vma sec)))
                 (world-write-ivory-q out q       (make-ivory-word 0 #o10 vma))
                 (world-write-ivory-q out (+ q 1) (make-ivory-word 0 #o10 (logior (ash +load-map-data-pages+ 24)
                                                                                  (logand cnt #xFFFFFF))))
                 (world-write-ivory-q out (+ q 2) (make-ivory-word 0 #o10 cur-page))
                 (incf q 3)
                 (dotimes (i cnt)
                   (multiple-value-bind (dp qi) (floor i +vlod-page-qs+)
                     (let* ((pg (+ cur-page dp))
                            (w (aref words i))
                            (tag (logior (ash (ivory-word-cdr w) 6) (ivory-word-dtp w)))
                            (data (ivory-word-data w))
                            (tag-off (+ (* +vlod-block-size+ (+ tags-base (* pg +vlod-blocks-per-tags+))) qi))
                            (data-off (+ (* +vlod-block-size+ (+ data-base (* pg +vlod-blocks-per-data+))) (* qi 4))))
                       (setf (aref out tag-off) tag
                             (aref out data-off)       (ldb (byte 8 0) data)
                             (aref out (+ data-off 1)) (ldb (byte 8 8) data)
                             (aref out (+ data-off 2)) (ldb (byte 8 16) data)
                             (aref out (+ data-off 3)) (ldb (byte 8 24) data)))))
                 (incf cur-page pcnt))))
    out))

(defmethod write-container ((fmt ilod-format) module)
  "Serialize an IR-MODULE into an Ivory .ILOD world file."
  (let* ((sections (ir-module-sections module))
         (n-entries (length sections))
         (header-qs (+ 8 (* n-entries 3)))
         (header-pages (max 1 (ceiling header-qs +ilod-page-qs+)))
         (page-counts (mapcar (lambda (s) (max 1 (ceiling (length (ir-section-words s)) +ilod-page-qs+)))
                              sections))
         (total-pages (+ header-pages (reduce #'+ page-counts :initial-value 0)))
         (out (make-octet-vector (* total-pages +ilod-page-bytes+) :initial-element 0)))
    ;; Q0..Q3 tags = #x48, #x49, #x4A, #x63 -> LE u32 #x634A4948 (IvoryWorldFileCookie)
    (world-write-ivory-q out 0 (make-ivory-word (ldb (byte 2 6) #x48) (ldb (byte 6 0) #x48) 0))
    (world-write-ivory-q out 1 (make-ivory-word (ldb (byte 2 6) #x49) (ldb (byte 6 0) #x49) n-entries))
    (world-write-ivory-q out 2 (make-ivory-word (ldb (byte 2 6) #x4A) (ldb (byte 6 0) #x4A) 0))
    (world-write-ivory-q out 3 (make-ivory-word (ldb (byte 2 6) #x63) (ldb (byte 6 0) #x63) 0))
    (let ((cur-page header-pages)
          (q 8))
      (loop for sec in sections
            for pcnt in page-counts
            do (let* ((words (ir-section-words sec))
                      (cnt (length words))
                      (vma (ir-section-vma sec)))
                 (world-write-ivory-q out q       (make-ivory-word 0 #o10 vma))
                 (world-write-ivory-q out (+ q 1) (make-ivory-word 0 #o10 (logior (ash +load-map-data-pages+ 24)
                                                                                  (logand cnt #xFFFFFF))))
                 (world-write-ivory-q out (+ q 2) (make-ivory-word 0 #o10 cur-page))
                 (incf q 3)
                 (dotimes (i cnt)
                   (world-write-ivory-q out (+ (* cur-page +ilod-page-qs+) i) (aref words i)))
                 (incf cur-page pcnt))))
    out))

(register-format (make-instance 'vlod-format))
(register-format (make-instance 'ilod-format))
