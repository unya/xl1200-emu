;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: FUTURE-COMMON-LISP-USER; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; package.lisp — Package definitions for tools/ivasm/

(in-package #-genera "CL-USER" #+genera "FUTURE-COMMON-LISP-USER")

(defpackage #:ivasm.compat
  (:use #-genera #:cl #+genera #:future-common-lisp)
  (:export #:command-line-arguments
           #:exit-process
           #:get-env
           #:read-file-octets
           #:write-file-octets
           #:ensure-parent-dir
           #:make-octet-vector
           #:u16-le-ref
           #:u32-le-ref
           #:push-u16-le
           #:push-u32-le
           #:octets-to-ascii
           #:ascii-to-octets
           #:octets-equal-p
           #:define-constant))

(defpackage #:ivasm.core
  (:use #-genera #:cl #+genera #:future-common-lisp #:ivasm.compat)
  (:export ;; Architecture CLOS protocol
           #:target-architecture
           #:*architectures*
           #:register-architecture
           #:find-architecture
           #:arch-name
           #:arch-word-spec
           #:arch-expand-macro
           #:arch-encode-form
           #:arch-resolve-fixup
           #:arch-decode-region
           #:arch-format-word
           #:arch-pack-section-items
           ;; Format CLOS protocol
           #:binary-format
           #:*formats*
           #:register-format
           #:find-format
           #:format-name
           #:read-container
           #:write-container
           #:inspect-container
           #:detect-format-from-octets
           ;; IR structures
           #:ir-module
           #:make-ir-module
           #:ir-module-arch
           #:ir-module-format
           #:ir-module-entry
           #:ir-module-meta
           #:ir-module-sections
           #:ir-section
           #:make-ir-section
           #:ir-section-name
           #:ir-section-vma
           #:ir-section-words
           #:ir-section-word-attrs
           #:ir-section-meta
           #:ir-section-forms
           #:ir-fixup
           #:make-ir-fixup
           #:ir-fixup-word-index
           #:ir-fixup-slot
           #:ir-fixup-kind
           #:ir-fixup-target
           #:ir-fixup-vma
           #:ir-fixup-extra
           #:ir-fixup-section
           ;; Assembler / disassembler entry points
           #:parse-module-form
           #:read-module-file
           #:assemble-module
           #:assemble-string
           #:assemble-file
           #:disassemble-container
           #:disassemble-to-string
           #:disassemble-file-to-string
           #:disasm-context
           #:make-disasm-context
           #:disasm-context-p
           #:disasm-context-base-vma
           #:disasm-context-n-instructions
           #:disasm-context-fn-name
           #:disasm-context-arglist
           #:disasm-context-constants
           #:disasm-context-open-coded-constants
           #:disasm-context-locals
           #:disasm-context-ivars
           #:disasm-context-lexvars
           #:disasm-context-labels
           #:disasm-context-annotator
           #:disasm-context-annotate-p
           #:disasm-context-indent
           #:disassemble-words
           #:format-disassembly))

(defpackage #:ivasm.ivory
  (:use #-genera #:cl #+genera #:future-common-lisp #:ivasm.compat #:ivasm.core)
  (:export #:+cdr-next+ #:+cdr-nil+ #:+cdr-normal+ #:+cdr-jump+
           #:cdr-keyword #:keyword-to-cdr
           #:dtp-keyword #:keyword-to-dtp
           #:make-ivory-word
           #:ivory-word-cdr
           #:ivory-word-dtp
           #:ivory-word-data
           #:ivory-word-packed-p
           #:ivory-word-call-starter-p
           #:ivory-word-even-hw
           #:ivory-word-odd-hw
           #:make-packed-word
           #:pack-word-5bytes
           #:unpack-word-5bytes
           #:lookup-opcode-by-name
           #:lookup-opcode-by-code
           #:opcode-entry-code
           #:opcode-entry-name
           #:opcode-entry-format
           #:lookup-internal-reg
           #:internal-reg-name
           #:lookup-coprocessor-reg
           #:coprocessor-reg-name
           #:*ivory-vlm-mode*
           #:decode-alpha-axp-instruction
           #:encode-halfword
           #:decode-halfword-to-form
           #:format-halfword-canonical
           #:format-word-canonical
           #:encode-fullword
           #:ivory-rev4-architecture
           #:ivory-vlm-architecture
           #:register-ivory-macro
           #:memory-cycle-name
           #:decode-entry-word
           #:decode-byte-spec
           #:decode-branch-target
           #:decode-finish-call
           #:annotate-ivory-word))

(defpackage #:ivasm.framethrower
  (:use #-genera #:cl #+genera #:future-common-lisp #:ivasm.compat #:ivasm.core)
  (:export #:framethrower-avp-architecture
           #:framethrower-asq-architecture
           #:decode-xl8137-op
           #:decode-xl8136-word
           #:decode-photon-bank1
           #:format-asq-instruction
           #:asq-ucode-record
           #:asq-ucode-record-index
           #:asq-ucode-record-id
           #:asq-ucode-record-name
           #:asq-ucode-record-description
           #:asq-ucode-record-bank0
           #:asq-ucode-record-bank1
           #:asq-ucode-record-loaded-mask
           #:asq-ucode-record-word-count
           #:asq-ucode-record-symbols
           #:extract-asq-records-from-octets
           #:asq-pattern-match-p
           #:disassemble-asq-record
           #:am2910-opcode-from-name
           #:encode-avp2910-word
           #:parse-avp2910-form
           #:encode-photon-bank1
           #:encode-xl8137-op
           #:encode-asq-instruction
           #:resolve-asq-fixup
           #:assemble-asq-forms
           #:emit-asq-scheme-loader
           #:encode-tms34082-form
           #:assemble-tms34082-forms))

(defpackage #:ivasm.formats
  (:use #-genera #:cl #+genera #:future-common-lisp #:ivasm.compat #:ivasm.core #:ivasm.ivory)
  (:export #:inspect-container
           #:detect-format-from-octets
           #:split-ifep-prom-octets
           #:join-ifep-prom-octets
           #:compute-ifep-prom-checksum
           #:compute-ifep-fep-checksum
           #:unpack-fep-page
           #:pack-fep-page
           #:parse-ibin-fasl
           #:parse-ibin-stream
           #:emit-ibin-ast
           #:emit-ibin-fasl
           #:unbin-container
           #:ibin-parsed-version
           #:ibin-parsed-attributes
           #:ibin-parsed-commands
           #:ibin-parsed-table
           #:ibin-parsed-functions
           #:ibin-parsed-top-level-values
           #:ibin-compiled-fn-sec-name
           #:ibin-compiled-fn-total-size
           #:ibin-compiled-fn-suffix-size
           #:ibin-compiled-fn-name-storage
           #:ibin-compiled-fn-words
           #:ibin-compiled-fn-word-attrs
           #:ibin-format-sem-val
           #:ibin-format-ieee-f32
           #:ibin-format-ieee-f64
           #:ibin-fn-match-p
           #:ibin-extract-fn-extra-info
           #:ibin-build-disasm-context
           #:ibin-format-lisp-form
           #:parse-world-lod
           #:world-lod-info
           #:world-lod-info-kind
           #:world-lod-info-version
           #:world-lod-info-byte-swapped-p
           #:world-lod-info-sysout-generation
           #:world-lod-info-wired-entries
           #:world-lod-info-unwired-entries
           #:world-lod-read-range))

(defpackage #:ivasm.cli
  (:use #-genera #:cl #+genera #:future-common-lisp #:ivasm.compat #:ivasm.core #:ivasm.ivory #:ivasm.framethrower #:ivasm.formats)
  (:export #:main
           #:inspect-container
           #:detect-format-from-octets))

(defpackage #:ivasm
  (:use #-genera #:cl #+genera #:future-common-lisp #:ivasm.compat #:ivasm.core #:ivasm.ivory #:ivasm.formats #:ivasm.cli)
  (:export #:find-architecture
           #:find-format
           #:detect-format-from-octets
           #:read-container
           #:write-container
           #:inspect-container
           #:assemble-module
           #:assemble-string
           #:assemble-file
           #:disassemble-container
           #:disassemble-to-string
           #:disassemble-file-to-string
           #:disasm-context
           #:make-disasm-context
           #:disassemble-words
           #:format-disassembly
           #:unbin-container
           #:parse-ibin-fasl
           #:emit-ibin-fasl
           #:split-ifep-prom-octets
           #:join-ifep-prom-octets
           #:main))
