;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: IVASM.FRAMETHROWER; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; arch/framethrower/backend.lisp — Pluggable FrameThrower AVP, Photon ASQ &
;;;; TMS34082 FPU assembler/disassembler backends.

(in-package "IVASM.FRAMETHROWER")

(defclass framethrower-avp-architecture (target-architecture) ())
(defclass framethrower-asq-architecture (target-architecture) ())
(defclass framethrower-fpu-architecture (target-architecture) ())

(defmethod arch-name ((arch framethrower-avp-architecture)) :framethrower-avp)
(defmethod arch-name ((arch framethrower-asq-architecture)) :framethrower-asq)
(defmethod arch-name ((arch framethrower-fpu-architecture)) :framethrower-fpu)

(defmethod arch-word-spec ((arch framethrower-avp-architecture))
  '(:word-bits 32 :slots (:word) :endian :little :engine :am2910-sync-sequencer))

(defmethod arch-word-spec ((arch framethrower-asq-architecture))
  '(:word-bits 32 :slots (:word) :endian :little :engine :weitek-xl8136-xl8137-photon-asq))

(defmethod arch-word-spec ((arch framethrower-fpu-architecture))
  '(:word-bits 32 :slots (:word) :endian :little :engine :ti-tms34082-fpu))

;;; ---------------------------------------------------------------------------
;;; Formatting / Disassembly
;;; ---------------------------------------------------------------------------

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

(defmethod arch-format-word ((arch framethrower-fpu-architecture) word vma &key comment)
  (multiple-value-bind (asm ok tgt kind) (tms34082-decode-word word vma)
    (declare (ignore tgt kind))
    (format nil "  (fpu-word #x~8,'0X) ; #x~4,'0X ~A~A~A"
            (logand word #xFFFFFFFF) vma asm
            (if ok "" " [UNKNOWN]")
            (if comment (format nil " | ~A" comment) ""))))

(defmethod arch-decode-region ((arch framethrower-avp-architecture) words base-vma &key meta word-attrs)
  (declare (ignore meta word-attrs))
  (loop for i from 0 below (length words)
        collect (arch-format-word arch (aref words i) (+ base-vma i))))

(defmethod arch-decode-region ((arch framethrower-asq-architecture) words base-vma &key meta word-attrs)
  (declare (ignore meta word-attrs))
  (loop for i from 0 below (length words)
        collect (arch-format-word arch (aref words i) (+ base-vma i))))

(defmethod arch-decode-region ((arch framethrower-fpu-architecture) words base-vma &key meta word-attrs)
  (declare (ignore meta word-attrs))
  (loop for i from 0 below (length words)
        collect (arch-format-word arch (aref words i) (+ base-vma i))))

;;; ---------------------------------------------------------------------------
;;; Assembly & Fixup Resolution
;;; ---------------------------------------------------------------------------

(defun ft-define-label (symtab sym pc)
  (let ((key (string-downcase (string sym))))
    (setf (gethash key symtab) pc
          (gethash sym symtab) pc)))

(defun ft-lookup-label (symtab sym)
  (or (gethash sym symtab)
      (gethash (string-downcase (string sym)) symtab)))

(defmethod arch-pack-section-items ((arch framethrower-avp-architecture) forms base-vma symtab)
  (let ((words (make-array (length forms) :adjustable t :fill-pointer 0))
        (fixups nil)
        (pc base-vma))
    (dolist (f forms)
      (cond
        ((and (consp f) (string= (sym-lc (first f)) "label"))
         (ft-define-label symtab (second f) pc))
        (t
         (multiple-value-bind (lo hi lbl has-hi) (parse-avp2910-form f)
           (declare (ignore hi has-hi))
           (let ((idx (length words)))
             (vector-push-extend lo words)
             (when lbl
               (push (make-ir-fixup :word-index idx :slot :word :kind :avp12
                                    :target lbl :vma pc)
                     fixups))
             (incf pc))))))
    (values words (nreverse fixups))))

(defmethod arch-resolve-fixup ((arch framethrower-avp-architecture) fixup words symtab)
  (let* ((idx (ir-fixup-word-index fixup))
         (lbl (ir-fixup-target fixup))
         (tgt (ft-lookup-label symtab lbl)))
    (unless tgt
      (error "Undefined Am2910A AVP label: ~S" lbl))
    (unless (<= 0 tgt #xFFF)
      (error "Am2910A AVP label ~S target #x~X out of 12-bit range" lbl tgt))
    (setf (aref words idx)
          (logior (logand (aref words idx) #xFFFFF000) (logand tgt #xFFF)))))

(defmethod arch-pack-section-items ((arch framethrower-asq-architecture) forms base-vma symtab)
  (let ((words (make-array (length forms) :adjustable t :fill-pointer 0))
        (fixups nil)
        (pc base-vma))
    (dolist (f forms)
      (cond
        ((and (consp f) (string= (sym-lc (first f)) "label"))
         (ft-define-label symtab (second f) pc))
        (t
         (multiple-value-bind (w0 w1 fx) (encode-asq-instruction f pc)
           (declare (ignore w1))
           (let ((idx (length words)))
             (vector-push-extend w0 words)
             (when fx
               (push (make-ir-fixup :word-index idx :slot :word :kind (getf fx :kind)
                                    :target (getf fx :label) :vma pc :extra fx)
                     fixups))
             (incf pc))))))
    (values words (nreverse fixups))))

(defmethod arch-resolve-fixup ((arch framethrower-asq-architecture) fixup words symtab)
  (let* ((idx (ir-fixup-word-index fixup))
         (lbl (ir-fixup-target fixup))
         (tgt (ft-lookup-label symtab lbl)))
    (unless tgt
      (error "Undefined Photon ASQ label: ~S" lbl))
    (setf (aref words idx)
          (resolve-asq-fixup (aref words idx) (ir-fixup-extra fixup) tgt))))

(defmethod arch-pack-section-items ((arch framethrower-fpu-architecture) forms base-vma symtab)
  (let ((words (make-array (length forms) :adjustable t :fill-pointer 0))
        (fixups nil)
        (pc base-vma))
    (dolist (f forms)
      (cond
        ((and (consp f) (string= (sym-lc (first f)) "label"))
         (ft-define-label symtab (second f) pc))
        (t
         (multiple-value-bind (w fx) (encode-tms34082-form f)
           (let ((idx (length words)))
             (vector-push-extend w words)
             (when fx
               (push (make-ir-fixup :word-index idx :slot :word :kind (getf fx :kind)
                                    :target (getf fx :label) :vma pc :extra fx)
                     fixups))
             (incf pc))))))
    (values words (nreverse fixups))))

(defmethod arch-resolve-fixup ((arch framethrower-fpu-architecture) fixup words symtab)
  (let* ((idx (ir-fixup-word-index fixup))
         (lbl (ir-fixup-target fixup))
         (tgt (ft-lookup-label symtab lbl)))
    (unless tgt
      (error "Undefined TMS34082 FPU label: ~S" lbl))
    (ecase (ir-fixup-kind fixup)
      (:addr16 (setf (aref words idx)
                     (logior (logand (aref words idx) #xFFFF0000) (logand tgt #xFFFF))))
      (:addr17 (setf (aref words idx)
                     (logior (logand (aref words idx) #xFFFE0000) (logand tgt #x1FFFF)))))))

(register-architecture (make-instance 'framethrower-avp-architecture))
(register-architecture (make-instance 'framethrower-asq-architecture))
(register-architecture (make-instance 'framethrower-fpu-architecture))
