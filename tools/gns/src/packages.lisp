;;;; SPDX-License-Identifier: MIT
;;;; Package definitions for GNS — Genera Network Server Framework

(defpackage #:gns.compat
  (:use #:cl)
  (:export
   #:*verbose*
   #:gns-log
   #:+unix-epoch-offset+
   #:monotonic-seconds
   #:universal-time-now
   #:uptime-60hz-ticks
   #:reset-start-time
   #:command-line-arguments
   #:exit-process
   #:octets
   #:make-octets
   #:copy-octets
   #:octets-concat
   #:read-u16-le
   #:write-u16-le
   #:read-u16-be
   #:write-u16-be
   #:read-u32-le
   #:write-u32-le
   #:read-u32-be
   #:write-u32-be
   #:ascii-bytes-to-string
   #:string-to-ascii-bytes
   #:utf8-bytes-to-string
   #:string-to-utf8-bytes
   #:spawn-thread
   #:make-lock
   #:with-lock
   #:make-condvar
   #:condvar-wait
   #:condvar-notify
   #:condvar-notify-all
   #:ipv4-vector-to-string
   #:parse-ipv4-string
   #:host-address-to-string
   #:open-tcp-listener
   #:open-udp-socket
   #:socket-local-port
   #:close-socket-safely
   #:ensure-directory
   #:safe-join-path))

(defpackage #:gns.charset
  (:use #:cl #:gns.compat)
  (:export
   #:+lispm-cr+
   #:+lispm-lf+
   #:+lispm-tab+
   #:+lispm-ff+
   #:+lispm-bs+
   #:+lispm-rubout+
   #:lispm-byte-to-char
   #:char-to-lispm-byte
   #:lispm-bytes-to-string
   #:string-to-lispm-bytes
   #:lispm-string-to-ascii
   #:ascii-string-to-lispm))

(defpackage #:gns.chaos
  (:use #:cl #:gns.compat #:gns.charset)
  (:export
   ;; Constants & opcodes
   #:+chaos-header-size+
   #:+chaos-max-data-bytes+
   #:+chaos-max-packet-size+
   #:+chaos-max-window+
   #:+chaos-default-window+
   #:+chaos-brd-bitmap-size+
   #:+op-rfc+
   #:+op-opn+
   #:+op-cls+
   #:+op-fwd+
   #:+op-ans+
   #:+op-sns+
   #:+op-sts+
   #:+op-rut+
   #:+op-los+
   #:+op-lsn+
   #:+op-mnt+
   #:+op-eof+
   #:+op-unc+
   #:+op-brd+
   #:+op-dat+
   #:+op-sync-mark+
   #:+op-async-mark+
   #:+op-notification+
   #:+op-dwd+
   #:+chudp-header+
   #:+chudp-default-port+
   ;; Packet struct & codec
   #:chaos-packet
   #:make-chaos-packet
   #:chaos-packet-p
   #:chaos-packet-opcode
   #:chaos-packet-fwd-count
   #:chaos-packet-nbytes
   #:chaos-packet-dest-addr
   #:chaos-packet-dest-idx
   #:chaos-packet-src-addr
   #:chaos-packet-src-idx
   #:chaos-packet-pkt-num
   #:chaos-packet-ack-num
   #:chaos-packet-data
   #:decode-chaos-packet
   #:encode-chaos-packet
   #:chaos-subnet
   #:chaos-host-id
   #:make-chaos-addr
   #:format-chaos-addr
   #:parse-chaos-addr
   #:make-brd-bitmap
   #:brd-bitmap-matches-p
   #:parse-rfc-contact
   #:parse-brd-packet
   #:make-rfc-packet
   #:make-brd-packet
   #:make-opn-packet
   #:make-cls-packet
   #:make-ans-packet
   #:make-sns-packet
   #:make-sts-packet
   #:make-eof-packet
   #:make-dat-packet
   #:make-dwd-packet
   #:make-mark-packet
   #:make-unc-packet
   #:make-los-packet
   ;; NCP
   #:chaos-stats
   #:make-chaos-stats
   #:chaos-stats-rx-pkts
   #:chaos-stats-tx-pkts
   #:chaos-stats-tx-aborts
   #:chaos-stats-lost-rsc
   #:chaos-stats-crc-errors
   #:chaos-stats-ram-errors
   #:chaos-stats-aln-errors
   #:chaos-stats-short-pkts
   #:chaos-ncp
   #:make-chaos-ncp
   #:ncp-local-addr
   #:ncp-stats
   #:ncp-register-contact
   #:ncp-unregister-contact
   #:ncp-receive-packet
   #:ncp-send-packet
   #:ncp-start
   #:ncp-stop
   #:chaos-connection
   #:conn-state
   #:conn-local-addr
   #:conn-local-idx
   #:conn-remote-addr
   #:conn-remote-idx
   #:conn-contact
   #:conn-args
   #:conn-brd-p
   #:conn-ncp
   #:conn-accept
   #:conn-reject
   #:conn-answer
   #:conn-send-dat
   #:conn-send-dwd
   #:conn-send-mark
   #:conn-send-eof
   #:conn-send-unc
   #:conn-close
   #:conn-read-packet
   #:conn-read-bytes
   #:conn-write-bytes
   #:ncp-open-rfc
   #:ncp-send-simple-rfc
   #:ncp-send-simple-brd
   #:ncp-listen-once
   ;; CHUDP Hub
   #:chudp-encode-frame
   #:chudp-decode-frame
   #:chudp-hub
   #:make-chudp-hub
   #:chudp-hub-port
   #:chudp-hub-ncp
   #:chudp-hub-start
   #:chudp-hub-stop
   #:chudp-hub-send-packet
   #:chudp-hub-peers
   ;; Optional Linux TAP / AF_PACKET L2 Chaosnet
   #:tap-supported-p
   #:tap-transport
   #:make-tap-transport
   #:tap-transport-interface
   #:tap-transport-mode
   #:tap-transport-mac
   #:tap-transport-arp-table
   #:tap-transport-start
   #:tap-transport-stop
   #:tap-process-frame
   #:format-mac-address))

(defpackage #:gns.medium
  (:use #:cl #:gns.compat #:gns.charset #:gns.chaos)
  (:export
   ;; Service registry & macro
   #:*services*
   #:service-spec
   #:service-spec-name
   #:service-spec-contact
   #:service-spec-tcp-port
   #:service-spec-udp-port
   #:service-spec-medium
   #:service-spec-charset
   #:service-spec-handler
   #:define-service
   #:find-service
   #:list-services
   ;; Request context
   #:service-request
   #:make-service-request
   #:request-transport
   #:request-medium
   #:request-contact
   #:request-args
   #:request-remote-addr
   #:request-remote-port
   #:request-brd-p
   #:request-server
   #:request-raw
   #:datagram-reply
   #:datagram-reject
   ;; Medium stream
   #:mark-seen
   #:mark-seen-stream
   #:medium-stream
   #:make-chaos-medium-stream
   #:make-tcp-medium-stream
   #:stream-transport
   #:stream-charset
   #:stream-remote-addr
   #:stream-server
   #:stream-closed-p
   #:stream-eof-p
   #:stream-with-mark-p
   #:stream-read-byte
   #:stream-read-byte-or-mark
   #:stream-read-bytes
   #:stream-write-byte
   #:stream-write-bytes
   #:stream-flush
   #:stream-send-mark
   #:stream-send-eof
   #:stream-close
   #:read-lispm-line
   #:write-lispm-line
   #:write-lispm-string
   #:read-ascii-line
   #:write-ascii-line
   #:write-ascii-string
   #:start-open-auxiliary-stream
   ;; Token-list-stream
   #:+tls-count-limit+
   #:+tls-pad+
   #:+tls-long+
   #:+tls-top-begin+
   #:+tls-top-end+
   #:+tls-begin+
   #:+tls-end+
   #:+tls-short-int+
   #:+tls-long-int+
   #:+tls-keyword+
   #:+tls-true+
   #:token-stream
   #:make-token-stream
   #:token-stream-raw
   #:encode-token-list
   #:decode-token-list
   #:read-token-list
   #:write-token-list
   #:read-token-data-chunk
   #:write-token-data-chunk
   #:write-token-data-eof
   #:token-stream-send-mark
   #:token-stream-flush
   #:token-stream-close
   ;; Record-stream (RECORD STREAM VERSION 1)
   #:record-stream
   #:make-record-stream
   #:record-stream-raw
   #:record-stream-send-banner
   #:record-stream-read-banner
   #:read-record
   #:write-record
   #:write-string-record
   #:record-stream-flush
   #:record-stream-close
   ;; IP transport
   #:ip-transport
   #:make-ip-transport
   #:ip-transport-start
   #:ip-transport-stop
   #:ip-transport-tcp-port
   #:ip-transport-udp-port
   ;; Server lifecycle
   #:*current-server*
   #:gns-server
   #:make-gns-server
   #:server-ncp
   #:server-chudp
   #:server-tap
   #:server-ip
   #:server-site-db
   #:server-site-config
   #:server-chudp-port
   #:server-tcp-offset
   #:server-running-p
   #:start-server
   #:stop-server))

(defpackage #:gns.site
  (:use #:cl #:gns.compat #:gns.charset #:gns.chaos)
  (:export
   #:*site-db*
   #:site-db
   #:make-site-db
   #:reset-site-db
   #:site-db-timestamp
   #:site-db-server-config
   #:site-db-objects
   #:ns-object
   #:ns-object-class
   #:ns-object-name
   #:ns-object-namespace
   #:ns-object-attrs
   #:server-config
   #:make-server-config
   #:server-config-host
   #:server-config-chudp-port
   #:server-config-tcp-offset
   #:server-config-tap-interface
   #:server-config-eth-interface
   #:server-config-nfile-root
   #:server-config-auto-sys-translations
   #:server-config-spool-dir
   #:server-config-post-print-hook
   #:server-config-mail-dir
   #:server-config-tape-drives
   #:server-config-allow-eval
   ;; DSL macros
   #:define-namespace
   #:define-site
   #:define-network
   #:define-host
   #:define-user
   #:define-printer
   #:define-file-system
   #:define-server
   #:load-site-file
   ;; Queries & lookups
   #:find-ns-object
   #:list-ns-objects
   #:find-host-by-chaos-addr
   #:find-host-by-ip-addr
   #:who-am-i-lookup
   #:query-ns-objects
   #:complete-ns-names
   #:upsert-ns-object
   #:delete-ns-object
   #:get-server-chaos-addr
   #:get-server-host-name
   #:get-site-directory
   #:default-namespace-name
   ;; Wire serialization & parsing
   #:format-ns-record-string
   #:serialize-ns-object
   #:serialize-complete-dump
   #:parse-ns-record-tokens))

(defpackage #:gns
  (:use #:cl #:gns.compat #:gns.charset #:gns.chaos #:gns.medium #:gns.site)
  (:export
   ;; Entrypoint (implemented in main.lisp)
   #:main
   ;; Logging & time
   #:*verbose*
   #:gns-log
   #:universal-time-now
   #:uptime-60hz-ticks
   #:monotonic-seconds
   #:command-line-arguments
   #:exit-process
   ;; Charset
   #:+lispm-cr+
   #:+lispm-lf+
   #:+lispm-tab+
   #:lispm-bytes-to-string
   #:string-to-lispm-bytes
   ;; Service & server API
   #:define-service
   #:find-service
   #:list-services
   #:*current-server*
   #:gns-server
   #:make-gns-server
   #:start-server
   #:stop-server
   #:server-ncp
   #:server-chudp
   #:server-ip
   #:server-site-db
   #:server-site-config
   #:server-chudp-port
   #:server-tcp-offset
   ;; Stream & request helpers
   #:service-request
   #:request-transport
   #:request-medium
   #:request-contact
   #:request-args
   #:request-remote-addr
   #:request-remote-port
   #:request-brd-p
   #:request-server
   #:datagram-reply
   #:datagram-reject
   #:mark-seen
   #:stream-read-byte
   #:stream-read-byte-or-mark
   #:stream-read-bytes
   #:stream-write-byte
   #:stream-write-bytes
   #:stream-flush
   #:stream-send-mark
   #:stream-send-eof
   #:stream-close
   #:read-lispm-line
   #:write-lispm-line
   #:write-lispm-string
   #:read-ascii-line
   #:write-ascii-line
   #:write-ascii-string
   #:start-open-auxiliary-stream
   ;; Token-list & record streams
   #:read-token-list
   #:write-token-list
   #:read-token-data-chunk
   #:write-token-data-chunk
   #:write-token-data-eof
   #:read-record
   #:write-record
   #:write-string-record
   ;; Site DSL
   #:*site-db*
   #:load-site-file
   #:reset-site-db
   #:define-namespace
   #:define-site
   #:define-network
   #:define-host
   #:define-user
   #:define-printer
   #:define-file-system
   #:define-server))

(defpackage #:gns.services
  (:use #:cl #:gns #:gns.compat #:gns.charset #:gns.chaos #:gns.medium #:gns.site))

(defpackage #:gns-user
  (:use #:cl #:gns #:gns.site))
