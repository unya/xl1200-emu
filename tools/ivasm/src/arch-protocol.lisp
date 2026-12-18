;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: IVASM.CORE; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; arch-protocol.lisp — CLOS generic protocol for target architectures.

(in-package "IVASM.CORE")

(defclass target-architecture () ()
  (:documentation "Base class for pluggable assembler/disassembler architectures."))

(defvar *architectures* (make-hash-table :test #'eq))

(defgeneric arch-name (arch)
  (:documentation "Return keyword identifier (e.g. :ivory-rev4, :framethrower-avp)."))

(defgeneric arch-word-spec (arch)
  (:documentation "Return plist describing word width, slots, and endianness."))

(defgeneric arch-expand-macro (arch form env)
  (:documentation "Expand an architecture-specific macro form, returning (values forms expanded-p)."))

(defgeneric arch-encode-form (arch form cursor symtab)
  (:documentation "Encode a single form into target word(s) and/or fixups."))

(defgeneric arch-resolve-fixup (arch fixup words symtab)
  (:documentation "Patch one relocation/fixup entry into WORDS once symbol addresses stabilize."))

(defgeneric arch-decode-region (arch words base-vma &key meta word-attrs)
  (:documentation "Decode a vector of target words at BASE-VMA into canonical S-expression strings."))

(defgeneric arch-format-word (arch word vma &key comment)
  (:documentation "Format a single target word as a canonical S-expression string."))

(defgeneric arch-pack-section-items (arch forms base-vma symtab)
  (:documentation "Assemble section forms into (values words fixups word-attrs)."))

(defmethod arch-expand-macro ((arch target-architecture) form env)
  (declare (ignore env))
  (values (list form) nil))

(defun register-architecture (arch)
  (setf (gethash (arch-name arch) *architectures*) arch)
  arch)

(defun find-architecture (name)
  (or (gethash name *architectures*)
      (error "Unknown target architecture: ~S" name)))
