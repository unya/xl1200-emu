;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: CL-USER; Base: 10 -*-
;;;; SPDX-License-Identifier: MIT
;;;; package.lisp — Package definitions for ivory-doc-convert.

(in-package "CL-USER")

(defpackage "DOC-CONVERT.COMPAT"
  (:use "COMMON-LISP")
  (:export
   #:command-line-arguments
   #:exit-process
   #:get-env
   #:make-octet-vector
   #:ensure-parent-dir
   #:read-file-octets
   #:write-file-octets
   #:write-utf8-file
   #:directory-p
   #:sab-filename-p
   #:walk-sab-files
   #:find-defbooks-file
   #:string-split
   #:string-join
   #:string-trim-ws
   #:string-prefix-p
   #:string-suffix-p
   #:replace-all
   #:slugify))

(defpackage "DOC-CONVERT.CHARSET"
  (:use "COMMON-LISP")
  (:export
   #:lispm-byte->unicode
   #:lispm-bytes->unicode-string
   #:unicode-string->pdf-winansi
   #:normalize-lispm-string))

(defpackage "DOC-CONVERT.BIN-STRING"
  (:use "COMMON-LISP" "DOC-CONVERT.CHARSET")
  (:export
   #:make-bin-loader
   #:bin-load-string
   #:styled-run
   #:styled-run-p
   #:make-styled-run
   #:styled-run-text
   #:styled-run-face
   #:styled-run-family
   #:styled-run-size
   #:fat-string
   #:fat-string-p
   #:make-fat-string
   #:fat-string-runs
   #:fat-string-plain-text))

(defpackage "DOC-CONVERT.SAB"
  (:use "COMMON-LISP" "DOC-CONVERT.COMPAT" "DOC-CONVERT.CHARSET" "DOC-CONVERT.BIN-STRING")
  (:export
   #:sab-sym
   #:sab-sym-p
   #:make-sab-sym
   #:sab-sym-package
   #:sab-sym-name
   #:sab-sym-kind
   #:sab-sym-name-upcase
   #:sab-fspec
   #:sab-fspec-p
   #:make-sab-fspec
   #:sab-fspec-text
   #:sab-envr
   #:sab-envr-p
   #:make-sab-envr
   #:sab-envr-name
   #:sab-envr-mods
   #:sab-envr-contents
   #:sab-cmd
   #:sab-cmd-p
   #:make-sab-cmd
   #:sab-cmd-name
   #:sab-cmd-arg
   #:sab-cmd-simple-p
   #:sab-macro
   #:sab-macro-p
   #:make-sab-macro
   #:sab-macro-name
   #:sab-macro-args
   #:sab-ref
   #:sab-ref-p
   #:make-sab-ref
   #:sab-ref-topic
   #:sab-ref-type
   #:sab-ref-unique-id
   #:sab-ref-view
   #:sab-ref-appearance
   #:sab-ref-booleans
   #:sab-ref-field
   #:sab-pic
   #:sab-pic-p
   #:make-sab-pic
   #:sab-pic-type
   #:sab-pic-file-name
   #:sab-pic-name
   #:sab-pic-data
   #:sab-pic-drawing-fn
   #:sab-record
   #:sab-record-p
   #:make-sab-record
   #:sab-record-topic
   #:sab-record-type
   #:sab-record-fields
   #:sab-record-index-fields
   #:sab-record-source-file
   #:sab-record-body-loaded-p
   #:ensure-sab-record-loaded
   #:sab-record-field
   #:sab-record-unique-id
   #:sab-record-unique-index
   #:sab-record-title
   #:sab-file
   #:sab-file-p
   #:sab-file-path
   #:sab-file-version
   #:sab-file-attributes
   #:sab-file-index
   #:sab-file-records
   #:read-sab-file
   #:parse-sab-octets))

(defpackage "DOC-CONVERT.DB"
  (:use "COMMON-LISP" "DOC-CONVERT.COMPAT" "DOC-CONVERT.SAB")
  (:export
   #:book-meta
   #:book-meta-p
   #:book-meta-title
   #:book-meta-doc-number
   #:book-meta-release
   #:book-meta-mnemonic
   #:doc-db
   #:doc-db-p
   #:doc-db-files
   #:doc-db-records
   #:doc-db-books-meta
   #:load-doc-database
   #:db-lookup-record
   #:db-list-books
   #:db-find-book
   #:db-find-topic
   #:db-resolve-ref
   #:db-search-candidates))

(defpackage "DOC-CONVERT.IR"
  (:use "COMMON-LISP" "DOC-CONVERT.COMPAT" "DOC-CONVERT.CHARSET"
        "DOC-CONVERT.BIN-STRING" "DOC-CONVERT.SAB" "DOC-CONVERT.DB")
  (:export
   #:ir-doc
   #:ir-doc-p
   #:make-ir-doc
   #:ir-doc-title
   #:ir-doc-subtitle
   #:ir-doc-metadata
   #:ir-doc-sections
   #:ir-doc-anchors
   #:ir-section
   #:ir-section-p
   #:make-ir-section
   #:ir-section-level
   #:ir-section-title
   #:ir-section-anchor
   #:ir-section-record-type
   #:ir-section-unique-id
   #:ir-section-arglist
   #:ir-section-oneliner
   #:ir-section-blocks
   #:ir-section-children
   #:build-document-from-book
   #:build-document-from-record
   #:build-document-from-file
   #:*extract-pictures-dir*))

(defpackage "DOC-CONVERT.EMIT.MD"
  (:use "COMMON-LISP" "DOC-CONVERT.COMPAT" "DOC-CONVERT.IR")
  (:export
   #:emit-markdown
   #:emit-markdown-to-file))

(defpackage "DOC-CONVERT.EMIT.ORG"
  (:use "COMMON-LISP" "DOC-CONVERT.COMPAT" "DOC-CONVERT.IR")
  (:export
   #:emit-org
   #:emit-org-to-file))

(defpackage "DOC-CONVERT.EMIT.PDF"
  (:use "COMMON-LISP" "DOC-CONVERT.COMPAT" "DOC-CONVERT.CHARSET" "DOC-CONVERT.IR")
  (:export
   #:emit-pdf-octets
   #:emit-pdf-to-file))

(defpackage "DOC-CONVERT.CLI"
  (:use "COMMON-LISP" "DOC-CONVERT.COMPAT" "DOC-CONVERT.SAB" "DOC-CONVERT.DB"
        "DOC-CONVERT.IR" "DOC-CONVERT.EMIT.MD" "DOC-CONVERT.EMIT.ORG"
        "DOC-CONVERT.EMIT.PDF")
  (:export
   #:main
   #:run-cli))
