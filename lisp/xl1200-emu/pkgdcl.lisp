;;; -*- Mode: LISP; Syntax: Common-lisp; Package: USER; Base: 10 -*-
;;;
;;; SPDX-License-Identifier: MIT
;;;
;;; Package declaration for XL1200-EMU ("XL1200 Emulator Support").

(defpackage xl1200-emu
  (:use :scl)
  (:export
    ;; Wave 1B IVPV constants & state (preserved for compatibility)
    #:+ivpv-vme-base+
    #:+ivpv-magic+
    #:+ivpv-version+
    #:+pv-feat-idle-yield+
    #:+pv-ctrl-enable+
    #:+pv-ctrl-idle-en+
    #:+ivpv-idle-min-us+
    #:+ivpv-idle-max-us+
    #:+ivpv-default-yield-us+
    #:+univision-vme-base+
    #:+univision-board-id+
    #:*ivpv-present*
    #:*ivpv-idle-enabled*
    #:*ivpv-idle-yield-us*
    #:*ivpv-version*
    #:*ivpv-features*
    #:probe-ivpv
    #:enable-idle-yield
    #:disable-idle-yield
    #:ivpv-idle-count
    #:ivpv-host-monotonic-us
    #:probe-univision-p
    #:emulator-status
    #:com-show-emulator-status
    #:com-set-emulator-idle-yield

    ;; Waves 2-3 IVPV constants, wired ISR, multi-head mouse, time & clipboard
    #:+ivpv-irq-level+
    #:+ivpv-default-irq-vector+
    #:+pv-feat-abs-mouse+
    #:+pv-feat-rpc+
    #:+pv-feat-host-dma+
    #:+pv-feat-color-fb+
    #:+pv-feat-hw-cursor+
    #:+pv-feat-clipboard+
    #:+pv-feat-host-time+
    #:+pv-ctrl-abs-mouse-en+
    #:+pv-ctrl-rpc-en+
    #:+pv-ctrl-irq-en+
    #:+pv-ctrl-rpc-vma-mode+
    #:+pv-irq-mouse-move+
    #:+pv-irq-mouse-btn+
    #:+pv-irq-rpc-rx+
    #:+pv-irq-display-cfg+
    #:+pv-irq-clipboard+
    #:*ivpv-mouse-enabled*
    #:*ivpv-rpc-enabled*
    #:*ivpv-irq-installed*
    #:*pv-active-screen-id*
    #:*pv-screen-table*
    #:*pv-wired-dma-area*
    #:shutdown-ivpv-before-cold
    #:enable-absolute-mouse
    #:disable-absolute-mouse
    #:register-pv-screen
    #:unregister-pv-screen
    #:pv-host-time
    #:sync-host-time
    #:get-host-clipboard
    #:set-host-clipboard
    #:sync-clipboard-from-host
    #:sync-clipboard-to-host
    #:verify-wired-environment

    ;; Bidirectional Solstice/UX-style RPC transport & sidecar dispatch
    #:+pv-rpc-chan-magic+
    #:+pv-rpc-mod-host-services+
    #:+pv-rpc-mod-guest-control+
    #:+pv-rpc-mod-sidecar-min+
    #:+pv-rpc-mod-sidecar-max+
    #:*pv-rpc-agent*
    #:pv-vme-transport-agent
    #:start-pv-rpc
    #:stop-pv-rpc
    #:reset-pv-rpc
    #:pv-rpc-ready-p
    #:pv-rpc-call
    #:pv-rpc-register-handler
    #:pv-rpc-unregister-handler
    #:pv-rpc-get-host-info
    #:pv-rpc-get-host-time
    #:pv-rpc-get-clipboard
    #:pv-rpc-set-clipboard
    #:pv-rpc-fs-stat
    #:pv-rpc-fs-list-dir
    #:pv-rpc-fs-open
    #:pv-rpc-fs-close
    #:pv-rpc-fs-read-dma
    #:pv-rpc-fs-write-dma
    #:pv-rpc-fs-rename
    #:pv-rpc-fs-delete
    #:pv-rpc-fs-mkdir

    ;; Zero-copy HOST: DMA filesystem
    #:*pv-host-file-host*
    #:pv-host-file-host
    #:pv-host-pathname
    #:pv-host-file-access-path
    #:register-host-filesystem
    #:host-filesystem-ready-p

    ;; Decoupled IVFB linear color framebuffer card (VME A32 0x14000000)
    #:+ivfb-vme-base+
    #:+ivfb-ctrl-base+
    #:+ivfb-magic+
    #:+ivfb-version+
    #:+ivfb-max-heads+
    #:+ivfb-fmt-off+
    #:+ivfb-fmt-8bpp+
    #:+ivfb-fmt-32bpp+
    #:*ivfb-present*
    #:*ivfb-head-count*
    #:*ivfb-screens*
    #:ivfb-color-screen
    #:probe-ivfb
    #:ivfb-configure-head
    #:ivfb-disable-head
    #:ivfb-set-clut-entry
    #:ivfb-load-standard-clut
    #:ivfb-set-cursor-sprite
    #:ivfb-move-cursor
    #:ivfb-create-screen
    #:ivfb-destroy-screen
    #:ivfb-status

    ;; Extended Command Processor commands
    #:com-set-emulator-mouse-mode
    #:com-sync-emulator-time
    #:com-sync-emulator-clipboard
    #:com-show-emulator-rpc-status
    #:com-reset-emulator-rpc
    #:com-show-emulator-color-heads
    #:com-configure-emulator-color-head
    #:com-test-emulator-host-filesystem))
