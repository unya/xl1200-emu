;;; -*- Mode: LISP; Syntax: Common-lisp; Package: USER; Base: 10 -*-
;;;
;;; SPDX-License-Identifier: MIT
;;;
;;; Package declaration for XL1200-EMU ("XL1200 Emulator Support").

(defpackage xl1200-emu
  (:use :scl)
  (:export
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
    #:com-set-emulator-idle-yield))
