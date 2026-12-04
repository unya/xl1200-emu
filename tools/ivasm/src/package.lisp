;;;; SPDX-License-Identifier: MIT
;;;; package.lisp — Package definitions for tools/ivasm/

(defpackage #:ivasm.compat
  (:use #:cl)
  (:export #:command-line-arguments
           #:exit-process
           #:get-env
           #:read-file-octets
           #:write-file-octets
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
  (:use #:cl #:ivasm.compat)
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
           #:disassemble-file-to-string))

(defpackage #:ivasm.ivory
  (:use #:cl #:ivasm.compat #:ivasm.core)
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
           #:encode-halfword
           #:decode-halfword-to-form
           #:format-halfword-canonical
           #:format-word-canonical
           #:encode-fullword
           #:ivory-rev4-architecture
           #:register-ivory-macro))

(defpackage #:ivasm.framethrower
  (:use #:cl #:ivasm.compat #:ivasm.core)
  (:export #:framethrower-avp-architecture
           #:framethrower-asq-architecture))

(defpackage #:ivasm.formats
  (:use #:cl #:ivasm.compat #:ivasm.core #:ivasm.ivory)
  (:export #:split-ifep-prom-octets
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
           #:ibin-compiled-fn-sec-name
           #:ibin-compiled-fn-total-size
           #:ibin-compiled-fn-suffix-size
           #:ibin-compiled-fn-name-storage
           #:ibin-compiled-fn-words
           #:ibin-compiled-fn-word-attrs
           #:ibin-format-sem-val
           #:ibin-format-ieee-f32
           #:ibin-format-ieee-f64))

(defpackage #:ivasm.cli
  (:use #:cl #:ivasm.compat #:ivasm.core #:ivasm.ivory #:ivasm.formats)
  (:export #:main))
