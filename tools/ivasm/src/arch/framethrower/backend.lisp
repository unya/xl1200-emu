;;;; SPDX-License-Identifier: MIT
;;;; arch/framethrower/backend.lisp — Pluggable FrameThrower AVP & Photon ASQ backend skeleton.
;;;; Supports docs/color-graphics-plan.md Phase 3 binary microcode analysis.

(in-package #:ivasm.framethrower)

(defclass framethrower-avp-architecture (target-architecture) ())
(defclass framethrower-asq-architecture (target-architecture) ())

(defmethod arch-name ((arch framethrower-avp-architecture)) :framethrower-avp)
(defmethod arch-name ((arch framethrower-asq-architecture)) :framethrower-asq)

(defmethod arch-word-spec ((arch framethrower-avp-architecture))
  '(:word-bits 32 :slots (:word) :endian :little :engine :am2910-sync-sequencer))

(defmethod arch-word-spec ((arch framethrower-asq-architecture))
  '(:word-bits 32 :slots (:word) :endian :little :engine :weitek-xl8136-xl8137-photon-asq))

(defmethod arch-format-word ((arch framethrower-avp-architecture) word vma &key comment)
  (multiple-value-bind (asm ok tgt) (decode-avp2910-word word 0 vma)
    (declare (ignore tgt))
    (format nil "  (avp-word #x~8,'0X) ; #x~4,'0X ~A~A~A"
            (logand word #xFFFFFFFF) vma asm
            (if ok "" " [UNKNOWN]")
            (if comment (format nil " | ~A" comment) ""))))

(defmethod arch-format-word ((arch framethrower-asq-architecture) word vma &key comment)
  (multiple-value-bind (seq ipu ok tgt) (decode-xl8136-word word vma)
    (declare (ignore tgt))
    (let ((asm (cond
                 ((null ipu) seq)
                 ((and (string= seq "cont") (not (string= ipu "nop"))) ipu)
                 ((and (string= seq "cont") (string= ipu "nop")) "nop")
                 ((string= ipu "nop") seq)
                 (t (format nil "~A ; ~A" seq ipu)))))
      (format nil "  (asq-word #x~8,'0X) ; #x~4,'0X ~A~A~A"
              (logand word #xFFFFFFFF) vma asm
              (if ok "" " [UNKNOWN]")
              (if comment (format nil " | ~A" comment) "")))))

(defmethod arch-decode-region ((arch framethrower-avp-architecture) words base-vma &key meta word-attrs)
  (declare (ignore meta word-attrs))
  (loop for i from 0 below (length words)
        collect (arch-format-word arch (aref words i) (+ base-vma i))))

(defmethod arch-decode-region ((arch framethrower-asq-architecture) words base-vma &key meta word-attrs)
  (declare (ignore meta word-attrs))
  (loop for i from 0 below (length words)
        collect (arch-format-word arch (aref words i) (+ base-vma i))))

(defmethod arch-pack-section-items ((arch framethrower-avp-architecture) forms base-vma symtab)
  (declare (ignore base-vma symtab))
  (let ((words (make-array (length forms) :adjustable t :fill-pointer 0)))
    (dolist (f forms)
      (unless (and (consp f) (integerp (second f)))
        (error "Expected (avp-word u32), got ~S" f))
      (vector-push-extend (logand (second f) #xFFFFFFFF) words))
    (values words nil)))

(defmethod arch-pack-section-items ((arch framethrower-asq-architecture) forms base-vma symtab)
  (declare (ignore base-vma symtab))
  (let ((words (make-array (length forms) :adjustable t :fill-pointer 0)))
    (dolist (f forms)
      (unless (and (consp f) (integerp (second f)))
        (error "Expected (asq-word u32), got ~S" f))
      (vector-push-extend (logand (second f) #xFFFFFFFF) words))
    (values words nil)))

(defmethod arch-resolve-fixup ((arch framethrower-avp-architecture) fixup words symtab)
  (declare (ignore fixup words symtab))
  nil)

(defmethod arch-resolve-fixup ((arch framethrower-asq-architecture) fixup words symtab)
  (declare (ignore fixup words symtab))
  nil)

(register-architecture (make-instance 'framethrower-avp-architecture))
(register-architecture (make-instance 'framethrower-asq-architecture))
