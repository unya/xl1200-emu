;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: IVASM.FORMATS; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; formats/ifep-fep.lisp — .fep kernel / BOL container (1,280-byte pages, 64 x 20-byte chunks).
;;;;
;;;; Verified directly against genuine i328-kernel.fep.~44~ (193 pp) & i325-bol.fep.~11~ (305 pp):
;;;;   - Each 1,280-byte page = 64 x 20-byte chunks (256 x 40-bit Ivory words).
;;;;   - Each 20-byte chunk stores TAGS FIRST:
;;;;       bytes[0..3]  = [Tag0, Tag1, Tag2, Tag3] where Tag = (cdr << 6) | dtp
;;;;       bytes[4..19] = 4 x u32 LE data words
;;;;   - Page 0 holds header words w[0..7] + load/patch descriptors starting at w[8]:
;;;;       w[0] = #x00410040 (hdr tag 0x48), w[1] = descriptor_count (5), w[4] = build_id,
;;;;       w[5] = 32-bit ones-complement (end-around-carry) checksum of all u32 LE words in pages 1..N-1,
;;;;       w[7] = digest/UID.
;;;;       Each 3-word descriptor: (target_vma, spec, source)
;;;;         (logbitp 24 spec) = NIL -> page-extent load of `spec` words from file page `source`
;;;;         (logbitp 24 spec) = T   -> inline single-word patch writing `source` word to `target_vma`
;;;;         (e.g. #xF8041002 = (FUNCTION FEP-STARTUP) -> kernel entry VMA).

(in-package "IVASM.FORMATS")

(defclass ifep-fep-format (binary-format) ())

(defmethod format-name ((fmt ifep-fep-format)) :ifep-fep)

(define-constant +fep-page-bytes+ 1280)
(define-constant +fep-page-words+ 256)

(defun unpack-fep-page (octets page-index)
  "Unpack 1,280-byte FEP page PAGE-INDEX into a 256-element vector of 40-bit Ivory words."
  (let ((base (* page-index +fep-page-bytes+))
        (words (make-array +fep-page-words+)))
    (dotimes (chunk 64 words)
      (let ((cbase (+ base (* chunk 20)))
            (wbase (* chunk 4)))
        (dotimes (k 4)
          (let* ((tag (aref octets (+ cbase k)))
                 (cdr (ldb (byte 2 6) tag))
                 (dtp (ldb (byte 6 0) tag))
                 (data (u32-le-ref octets (+ cbase 4 (* k 4)))))
            (setf (aref words (+ wbase k)) (make-ivory-word cdr dtp data))))))))

(defun pack-fep-page (words out-vec)
  "Append 256 Ivory words as one 1,280-byte FEP page (64 x 20-byte tag-first chunks)."
  (unless (= (length words) +fep-page-words+)
    (error "FEP page requires exactly 256 words, got ~D" (length words)))
  (dotimes (chunk 64 out-vec)
    (let ((wbase (* chunk 4)))
      ;; 4 tag bytes FIRST
      (dotimes (k 4)
        (let ((w (aref words (+ wbase k))))
          (vector-push-extend (logior (ash (ivory-word-cdr w) 6) (ivory-word-dtp w)) out-vec)))
      ;; 4 x u32 LE data words
      (dotimes (k 4)
        (push-u32-le (ivory-word-data (aref words (+ wbase k))) out-vec)))))

(defun compute-ifep-fep-checksum (octets &optional (start +fep-page-bytes+) (end (length octets)))
  "32-bit ones-complement (end-around-carry) sum of all u32 LE words across pages 1..N-1."
  (let ((acc 0))
    (loop for off from start below end by 4
          do (let ((sum (+ acc (u32-le-ref octets off))))
               (setf acc (+ (logand sum #xFFFFFFFF) (ash sum -32)))))
    ;; Fold any remaining carry once more
    (setf acc (+ (logand acc #xFFFFFFFF) (ash acc -32)))
    (logand acc #xFFFFFFFF)))

(defmethod read-container ((fmt ifep-fep-format) octets &key (arch :ivory-rev4))
  (let ((len (length octets)))
    (when (or (< len +fep-page-bytes+) (/= (mod len +fep-page-bytes+) 0))
      (error "Invalid .fep size ~D (must be non-zero multiple of 1280 bytes)" len))
    (let* ((npages (floor len +fep-page-bytes+))
           (page0 (unpack-fep-page octets 0))
           (magic-data (ivory-word-data (aref page0 0)))
           (desc-count (ivory-word-data (aref page0 1)))
           (build-id (ivory-word-data (aref page0 4)))
           (stored-ck (ivory-word-data (aref page0 5)))
           (digest (ivory-word-data (aref page0 7)))
           (calc-ck (compute-ifep-fep-checksum octets +fep-page-bytes+ len)))
      (unless (= calc-ck stored-ck)
        (error ".fep ones-complement checksum mismatch: calc=#x~8,'0X stored=#x~8,'0X"
               calc-ck stored-ck))
      (let ((sections nil)
            (patches nil)
            (entry-vma nil)
            (extents nil))
        ;; Parse 3-word descriptors starting at w[8]
        (dotimes (d desc-count)
          (let* ((base (+ 8 (* d 3)))
                 (tword (aref page0 base))
                 (sword (aref page0 (+ base 1)))
                 (vword (aref page0 (+ base 2)))
                 (tvma (ivory-word-data tword))
                 (spec (ivory-word-data sword))
                 (src (ivory-word-data vword)))
            (if (logbitp 24 spec)
                (progn
                  (push (list :vma tvma :spec spec
                              :cdr (ivory-word-cdr vword)
                              :dtp (ivory-word-dtp vword)
                              :data src)
                        patches)
                  (when (= tvma #xF8041002)
                    (setf entry-vma src)))
                (let* ((wcount spec)
                       (pcount (floor wcount +fep-page-words+))
                       (start-pg src)
                       (words (make-array wcount)))
                  (dotimes (p pcount)
                    (let ((pg (unpack-fep-page octets (+ start-pg p))))
                      (dotimes (i +fep-page-words+)
                        (setf (aref words (+ (* p +fep-page-words+) i)) (aref pg i)))))
                  (push (list :vma tvma :words wcount :start-page start-pg) extents)
                  (push (make-ir-section
                         :name (intern (format nil "EXTENT-~D" d) :keyword)
                         :vma tvma
                         :meta (list :start-page start-pg)
                         :words words)
                        sections)))))
        ;; Preserve any non-default words in page0 beyond header/descriptors for bit-exact round-trip
        (let ((hdr-tags (list (ivory-word-cdr (aref page0 0)) (ivory-word-dtp (aref page0 0))
                              (ivory-word-cdr (aref page0 1)) (ivory-word-dtp (aref page0 1))
                              (ivory-word-cdr (aref page0 2)) (ivory-word-dtp (aref page0 2))
                              (ivory-word-cdr (aref page0 3)) (ivory-word-dtp (aref page0 3))))
              (desc-raw (loop for d from 0 below desc-count
                              for b = (+ 8 (* d 3))
                              collect (list (aref page0 b) (aref page0 (+ b 1)) (aref page0 (+ b 2))))))
          (make-ir-module
           :arch arch
           :format :ifep-fep
           :entry entry-vma
           :meta (list :magic-data magic-data
                       :build-id build-id
                       :digest digest
                       :total-pages npages
                       :hdr-tags hdr-tags
                       :patches (nreverse patches)
                       :extents (nreverse extents)
                       :desc-raw desc-raw)
           :sections (nreverse sections)))))))

(defmethod write-container ((fmt ifep-fep-format) module)
  (let* ((meta (ir-module-meta module))
         (magic-data (or (getf meta :magic-data) #x00410040))
         (build-id (or (getf meta :build-id) 0))
         (digest (or (getf meta :digest) 0))
         (patches (getf meta :patches))
         (desc-raw (getf meta :desc-raw))
         (sections (ir-module-sections module))
         ;; Sort/place sections by :start-page if specified, else sequential starting at page 1
         (placed nil)
         (next-page 1))
    (dolist (sec sections)
      (let* ((words (ir-section-words sec))
             (wlen (length words))
             (npages (ceiling wlen +fep-page-words+))
             (spg (or (getf (ir-section-meta sec) :start-page) next-page)))
        (push (list spg npages sec) placed)
        (setf next-page (max next-page (+ spg npages)))))
    (let* ((total-pages (max (or (getf meta :total-pages) 1) next-page))
           (page-data (make-array total-pages :initial-element nil)))
      ;; Populate pages 1..total-pages-1
      (dotimes (p total-pages)
        (setf (aref page-data p)
              (make-array +fep-page-words+
                          :initial-element (make-ivory-word +cdr-next+ #o10 0))))
      (dolist (item placed)
        (destructuring-bind (spg npages sec) item
          (let* ((words (ir-section-words sec))
                 (wlen (length words)))
            (dotimes (p npages)
              (let ((pg (aref page-data (+ spg p))))
                (dotimes (i +fep-page-words+)
                  (let ((idx (+ (* p +fep-page-words+) i)))
                    (when (< idx wlen)
                      (setf (aref pg i) (aref words idx))))))))))
      ;; Pack pages 1..N-1 first so we can compute the exact ones-complement checksum
      (let ((body-octets (make-octet-vector (* (1- total-pages) +fep-page-bytes+)
                                            :adjustable t :fill-pointer 0)))
        (loop for p from 1 below total-pages
              do (pack-fep-page (aref page-data p) body-octets))
        (let* ((ck (compute-ifep-fep-checksum body-octets 0 (length body-octets)))
               (page0 (aref page-data 0))
               (ndesc (if desc-raw (length desc-raw) (+ (length placed) (length patches)))))
          ;; Page 0 header words w[0..7]
          (setf (aref page0 0) (make-ivory-word +cdr-nil+ #o10 magic-data))
          (setf (aref page0 1) (make-ivory-word +cdr-nil+ #o11 ndesc))
          (setf (aref page0 2) (make-ivory-word +cdr-nil+ #o12 0))
          (setf (aref page0 3) (make-ivory-word +cdr-nil+ #o43 0))
          (setf (aref page0 4) (make-ivory-word +cdr-next+ #o10 build-id))
          (setf (aref page0 5) (make-ivory-word +cdr-next+ #o10 ck))
          (setf (aref page0 6) (make-ivory-word +cdr-next+ #o10 0))
          (setf (aref page0 7) (make-ivory-word +cdr-next+ #o10 digest))
          (if desc-raw
              (loop for d from 0 below ndesc
                    for raw in desc-raw
                    for b = (+ 8 (* d 3))
                    do (setf (aref page0 b) (first raw)
                             (aref page0 (+ b 1)) (second raw)
                             (aref page0 (+ b 2)) (third raw)))
              (let ((d 0))
                (dolist (item (nreverse placed))
                  (destructuring-bind (spg npages sec) item
                    (let ((b (+ 8 (* d 3))))
                      (setf (aref page0 b) (make-ivory-word +cdr-next+ #o10 (ir-section-vma sec))
                            (aref page0 (+ b 1)) (make-ivory-word +cdr-next+ #o10 (* npages +fep-page-words+))
                            (aref page0 (+ b 2)) (make-ivory-word +cdr-next+ #o10 spg))
                      (incf d))))
                (dolist (pt patches)
                  (let ((b (+ 8 (* d 3))))
                    (setf (aref page0 b) (make-ivory-word +cdr-next+ #o10 (getf pt :vma))
                          (aref page0 (+ b 1)) (make-ivory-word +cdr-next+ #o10 (or (getf pt :spec) #x01000001))
                          (aref page0 (+ b 2)) (make-ivory-word (or (getf pt :cdr) 0)
                                                                (or (getf pt :dtp) #o10)
                                                                (or (getf pt :data) 0)))
                    (incf d)))))
          (let ((out (make-octet-vector (* total-pages +fep-page-bytes+)
                                        :adjustable t :fill-pointer 0)))
            (pack-fep-page page0 out)
            (dotimes (i (length body-octets))
              (vector-push-extend (aref body-octets i) out))
            out))))))

(defmethod inspect-container ((fmt ifep-fep-format) &optional octets (stream *standard-output*))
  (let* ((mod (read-container fmt octets))
         (meta (ir-module-meta mod))
         (sections (ir-module-sections mod))
         (patches (getf meta :patches))
         (report-meta (list :format :ifep-fep
                            :bytes (length octets)
                            :total-pages (getf meta :total-pages)
                            :build-id (getf meta :build-id)
                            :digest (getf meta :digest)
                            :entry (ir-module-entry mod)
                            :extents (length sections)
                            :patches (length patches))))
    (flet ((emit (out)
             (format out "Format      : :ifep-fep (1,280B tag-first 20B-chunk pages)~%")
             (format out "Total bytes : ~D (~D pages)~%" (length octets) (getf meta :total-pages))
             (format out "Build ID    : #x~8,'0X  Digest: #x~8,'0X~%"
                     (getf meta :build-id) (getf meta :digest))
             (when (ir-module-entry mod)
               (format out "Entry VMA   : #x~8,'0X ((FUNCTION FEP-STARTUP) at #xF8041002)~%"
                       (ir-module-entry mod)))
             (format out "Extents (~D):~%" (length sections))
             (dolist (sec sections)
               (let ((n (length (ir-section-words sec))))
                 (format out "  ~A: VMA #x~8,'0X .. #x~8,'0X (~D words, ~D pages, file-page ~D)~%"
                         (ir-section-name sec)
                         (ir-section-vma sec) (+ (ir-section-vma sec) n)
                         n (floor n +fep-page-words+)
                         (getf (ir-section-meta sec) :start-page))))
             (format out "Inline FCA Patches (~D):~%" (length patches))
             (dolist (pt patches)
               (format out "  #x~8,'0X <- [cdr=~D dtp=0o~2,'0O data=#x~8,'0X]~%"
                       (getf pt :vma) (getf pt :cdr) (getf pt :dtp) (getf pt :data)))))
      (if stream
          (progn (emit stream) report-meta)
          (values (with-output-to-string (s) (emit s)) report-meta)))))

(register-format (make-instance 'ifep-fep-format))
