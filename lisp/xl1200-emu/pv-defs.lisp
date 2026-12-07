;;; -*- Mode: LISP; Syntax: Common-lisp; Package: XL1200-EMU; Base: 10 -*-
;;;
;;; SPDX-License-Identifier: MIT
;;;
;;; Hardware register constants, RPC wire protocol constants, IVFB constants,
;;; and wired-storage declarations for XL1200-EMU on Genera 8.3.
;;;
;;; Aligned byte-for-byte with emu/include/ivory_hw.h and
;;; emu/include/ivory_pv_host.h.
;;;
;;; All IVPV registers read by wired code (sys:defwiredfun) fit in unsigned
;;; 29-bit positive fixnums (0 .. #x1FFFFFFF), avoiding heap bignum allocation.

;;; ============================================================================
;;; 1. IVPV Paravirtual VMEbus Board Constants (VME A32 #xFE000000, 1 KiB)
;;; ============================================================================

(defconstant +ivpv-vme-base+ #xFE000000
  "Default VME A32 byte base address of the IVPV paravirtual board.")

(defconstant +ivpv-vme-base-wired+ (- #xFE000000 #x100000000)
  "Signed 32-bit Ivory fixnum (-#x02000000) whose 32-bit two's-complement bit
pattern is #xFE000000.  Used by SYS:DEFWIREDFUN ISRs and hot-path idle yield so
CLI::BUS-READ-INTERNAL / BUS-WRITE-INTERNAL execute with zero bignum traps.")

(defconstant +ivpv-magic+ #x49565056
  "Expected PV_REG_MAGIC value (ASCII 'IVPV', positive 32-bit Ivory fixnum).")

(defconstant +ivpv-version+ #x00010000
  "Expected IVPV protocol version (Major 1 in <31:16>, Minor 0 in <15:0>).")

(defconstant +ivpv-irq-level+ 4
  "Merlin-II VMEbus IRQ level asserted by IVPV (maps to high-priority VME IRQ).")

(defconstant +ivpv-default-irq-vector+ #x60
  "Default VMEbus IACK vector for IVPV (#x5F is reserved by Merlin-II).")

(defconstant +ivpv-idle-min-us+ 1
  "Minimum PV_REG_IDLE_YIELD duration hint in microseconds.")

(defconstant +ivpv-idle-max-us+ 100000
  "Maximum PV_REG_IDLE_YIELD duration hint in microseconds.")

(defconstant +ivpv-default-yield-us+ 10000
  "Default idle yield hint in microseconds (10 ms; bounded by host next timer IRQ).")

;;; IVPV Feature Bits (PV_REG_FEATURES, +0x0008)
(defconstant +pv-feat-idle-yield+ #x01)
(defconstant +pv-feat-abs-mouse+  #x02)
(defconstant +pv-feat-rpc+        #x04)
(defconstant +pv-feat-host-dma+   #x08)
(defconstant +pv-feat-color-fb+   #x10)
(defconstant +pv-feat-hw-cursor+  #x20)
(defconstant +pv-feat-clipboard+  #x40)
(defconstant +pv-feat-host-time+  #x80)

;;; IVPV Control Bits (PV_REG_CTRL, +0x000C)
(defconstant +pv-ctrl-enable+       #x01)
(defconstant +pv-ctrl-abs-mouse-en+ #x02)
(defconstant +pv-ctrl-idle-en+      #x04)
(defconstant +pv-ctrl-rpc-en+       #x08)
(defconstant +pv-ctrl-irq-en+       #x10)
(defconstant +pv-ctrl-rpc-vma-mode+ #x20)

;;; IVPV IRQ Status (RW1C, +0x0010) & Mask (RW, +0x0014) Bits
(defconstant +pv-irq-mouse-move+  #x01)
(defconstant +pv-irq-mouse-btn+   #x02)
(defconstant +pv-irq-rpc-rx+      #x04)
(defconstant +pv-irq-display-cfg+ #x08)
(defconstant +pv-irq-clipboard+   #x10)
(defconstant +pv-irq-mask-all+    #x1F)

;;; IVPV VME A32 Register Byte Addresses
(defconstant +ivpv-reg-magic+            (+ +ivpv-vme-base+ #x0000))
(defconstant +ivpv-reg-version+          (+ +ivpv-vme-base+ #x0004))
(defconstant +ivpv-reg-features+         (+ +ivpv-vme-base+ #x0008))
(defconstant +ivpv-reg-ctrl+             (+ +ivpv-vme-base+ #x000C))
(defconstant +ivpv-reg-irq-status+       (+ +ivpv-vme-base+ #x0010))
(defconstant +ivpv-reg-irq-mask+         (+ +ivpv-vme-base+ #x0014))
(defconstant +ivpv-reg-irq-vector+       (+ +ivpv-vme-base+ #x0018))
(defconstant +ivpv-reg-host-mono-lo+     (+ +ivpv-vme-base+ #x001C))
(defconstant +ivpv-reg-host-mono-hi+     (+ +ivpv-vme-base+ #x0020))
(defconstant +ivpv-reg-host-time-sec-lo+ (+ +ivpv-vme-base+ #x0024))
(defconstant +ivpv-reg-host-time-sec-hi+ (+ +ivpv-vme-base+ #x0028))
(defconstant +ivpv-reg-host-time-usec+   (+ +ivpv-vme-base+ #x002C))
(defconstant +ivpv-reg-host-time-tz+     (+ +ivpv-vme-base+ #x0030))
(defconstant +ivpv-reg-idle-yield+       (+ +ivpv-vme-base+ #x0040))
(defconstant +ivpv-reg-idle-count+       (+ +ivpv-vme-base+ #x0044))
(defconstant +ivpv-reg-mouse-xy+         (+ +ivpv-vme-base+ #x0060))
(defconstant +ivpv-reg-mouse-btn+        (+ +ivpv-vme-base+ #x0064))
(defconstant +ivpv-reg-rpc-chan-pma+     (+ +ivpv-vme-base+ #x0080))
(defconstant +ivpv-reg-rpc-doorbell+     (+ +ivpv-vme-base+ #x0084))
(defconstant +ivpv-reg-rpc-status+       (+ +ivpv-vme-base+ #x0088))
(defconstant +ivpv-reg-rpc-dma-pma+      (+ +ivpv-vme-base+ #x008C))
(defconstant +ivpv-reg-rpc-dma-len+      (+ +ivpv-vme-base+ #x0090))
(defconstant +ivpv-reg-clip-ctrl+        (+ +ivpv-vme-base+ #x00A0))
(defconstant +ivpv-reg-clip-status+      (+ +ivpv-vme-base+ #x00A4))
(defconstant +ivpv-reg-clip-pma+         (+ +ivpv-vme-base+ #x00A8))
(defconstant +ivpv-reg-clip-len+         (+ +ivpv-vme-base+ #x00AC))

;;; Signed 32-bit fixnum VME register addresses for zero-consing wired code
(defconstant +ivpv-reg-irq-status-wired+ (+ +ivpv-vme-base-wired+ #x0010))
(defconstant +ivpv-reg-idle-yield-wired+ (+ +ivpv-vme-base-wired+ #x0040))
(defconstant +ivpv-reg-mouse-xy-wired+   (+ +ivpv-vme-base-wired+ #x0060))
(defconstant +ivpv-reg-mouse-btn-wired+  (+ +ivpv-vme-base-wired+ #x0064))

;;; Host time timezone bias (UTC+0 == 720, non-negative fixnum)
(defconstant +pv-time-tz-bias+ 720)
(defconstant +pv-time-tz-valid-bit+ #x10000)

;;; Unix epoch (1970-01-01) minus CL universal time epoch (1900-01-01) in seconds
(defconstant +unix-to-universal-time-offset+ 2208988800)

;;; Mouse register bitfield constants
(defconstant +pv-mouse-wheel-bias+ 128)

;;; RPC doorbell & status bits
(defconstant +pv-rpc-db-g2h-tx+  #x01)
(defconstant +pv-rpc-db-h2g-ack+ #x02)

(defconstant +pv-rpc-status-host-ready+    #x01)
(defconstant +pv-rpc-status-chan-valid+    #x02)
(defconstant +pv-rpc-status-fs-ready+      #x04)
(defconstant +pv-rpc-status-sidecar-ready+ #x08)

;;; Clipboard MMIO ops & status bits
(defconstant +pv-clip-op-get+            1)
(defconstant +pv-clip-op-set+            2)
(defconstant +pv-clip-flag-char-per-word+ #x10)
(defconstant +pv-clip-max-bytes+         65536)

(defconstant +pv-clip-status-ready+ #x01)
(defconstant +pv-clip-status-done+  #x02)
(defconstant +pv-clip-status-error+ #x04)

;;; ============================================================================
;;; 2. Bidirectional RPC Shared-Memory Wire Protocol Constants
;;; ============================================================================

(defconstant +pv-rpc-chan-magic+          #x12504331)
(defconstant +pv-rpc-chan-version+        1)
(defconstant +pv-rpc-chan-hdr-words+      16)
(defconstant +pv-rpc-ring-hdr-words+      4)
(defconstant +pv-rpc-pkt-hdr-words+       8)

;;; Default wired channel geometry (all allocated in wired RAM via VMA mode)
(defconstant +pv-rpc-g2h-ring-cap+        32)
(defconstant +pv-rpc-h2g-ring-cap+        32)
(defconstant +pv-rpc-pool-buf-words+      1024)
(defconstant +pv-rpc-pool-count+          32)
(defconstant +pv-rpc-h2g-pool-start+      24) ; host calls use bufs 24..31

;;; PvRpcChannelHeader word offsets
(defconstant +pv-rpc-hdr-magic+          0)
(defconstant +pv-rpc-hdr-version+        1)
(defconstant +pv-rpc-hdr-g2h-call-q+     2)
(defconstant +pv-rpc-hdr-h2g-reply-q+    3)
(defconstant +pv-rpc-hdr-h2g-call-q+     4)
(defconstant +pv-rpc-hdr-g2h-reply-q+    5)
(defconstant +pv-rpc-hdr-pool-base+      6)
(defconstant +pv-rpc-hdr-pool-buf-words+ 7)
(defconstant +pv-rpc-hdr-pool-count+     8)
(defconstant +pv-rpc-hdr-h2g-pool-start+ 9)
(defconstant +pv-rpc-hdr-addr-mode+      10)

;;; PvRpcRing word offsets
(defconstant +pv-rpc-ring-capacity+   0)
(defconstant +pv-rpc-ring-put-index+  1)
(defconstant +pv-rpc-ring-take-index+ 2)
(defconstant +pv-rpc-ring-flags+      3)
(defconstant +pv-rpc-ring-slots+      4)

;;; PvRpcPacketHeader word offsets
(defconstant +pv-rpc-pkt-msg-type+      0)
(defconstant +pv-rpc-pkt-call-id+       1)
(defconstant +pv-rpc-pkt-module-id+     2)
(defconstant +pv-rpc-pkt-proc-id+       3)
(defconstant +pv-rpc-pkt-status+        4)
(defconstant +pv-rpc-pkt-payload-bytes+ 5)
(defconstant +pv-rpc-pkt-flags+         6)
(defconstant +pv-rpc-pkt-reserved+      7)
(defconstant +pv-rpc-pkt-payload-words+ 8)

;;; Message types
(defconstant +pv-rpc-msg-call+  1)
(defconstant +pv-rpc-msg-reply+ 2)

;;; RPC error codes (PvRpcErrorCode)
(defconstant +pv-rpc-ok+                     0)
(defconstant +pv-rpc-err-unknown-module+     1)
(defconstant +pv-rpc-err-unknown-proc+       2)
(defconstant +pv-rpc-err-invalid-args+       3)
(defconstant +pv-rpc-err-access-denied+      4)
(defconstant +pv-rpc-err-not-found+          5)
(defconstant +pv-rpc-err-io+                 6)
(defconstant +pv-rpc-err-exists+             7)
(defconstant +pv-rpc-err-is-dir+             8)
(defconstant +pv-rpc-err-not-dir+            9)
(defconstant +pv-rpc-err-bad-handle+         10)
(defconstant +pv-rpc-err-too-many-files+     11)
(defconstant +pv-rpc-err-module-unavailable+ 12)
(defconstant +pv-rpc-err-dma-bounds+         13)
(defconstant +pv-rpc-err-timeout+            14)

;;; Built-in & sidecar module IDs
(defconstant +pv-rpc-mod-host-services+ #x50560001)
(defconstant +pv-rpc-mod-guest-control+ #x50560002)
(defconstant +pv-rpc-mod-sidecar-min+   #x50561000)
(defconstant +pv-rpc-mod-sidecar-max+   #x5056FFFF)

;;; PV_RPC_MOD_HOST_SERVICES procedure IDs (Guest -> Host)
(defconstant +pv-proc-host-get-info+      1)
(defconstant +pv-proc-host-get-time+      2)
(defconstant +pv-proc-host-get-clipboard+ 3)
(defconstant +pv-proc-host-set-clipboard+ 4)
(defconstant +pv-proc-fs-stat+            10)
(defconstant +pv-proc-fs-list-dir+        11)
(defconstant +pv-proc-fs-open+            12)
(defconstant +pv-proc-fs-close+           13)
(defconstant +pv-proc-fs-read-dma+        14)
(defconstant +pv-proc-fs-write-dma+       15)
(defconstant +pv-proc-fs-rename+          16)
(defconstant +pv-proc-fs-delete+          17)
(defconstant +pv-proc-fs-mkdir+           18)

;;; PV_RPC_MOD_GUEST_CONTROL procedure IDs (Host -> Guest)
(defconstant +pv-gproc-ping+              1)
(defconstant +pv-gproc-eval-string+       2)
(defconstant +pv-gproc-compile-load-host+ 3)
(defconstant +pv-gproc-save-world+        4)

;;; HOST: FS open flags, file kinds, and DMA translation modes
(defconstant +pv-fs-o-read+   #x01)
(defconstant +pv-fs-o-write+  #x02)
(defconstant +pv-fs-o-create+ #x04)
(defconstant +pv-fs-o-trunc+  #x08)
(defconstant +pv-fs-o-append+ #x10)

(defconstant +pv-fs-kind-none+  0)
(defconstant +pv-fs-kind-file+  1)
(defconstant +pv-fs-kind-dir+   2)
(defconstant +pv-fs-kind-other+ 3)

(defconstant +pv-fs-xlate-raw-bytes+  0)
(defconstant +pv-fs-xlate-bin16+      1)
(defconstant +pv-fs-xlate-lisp-text+  2)
(defconstant +pv-fs-xlate-lisp-chars+ 3)
(defconstant +pv-fs-xlate-flag-vma+   #x100)

;;; ============================================================================
;;; 3. Decoupled IVFB Linear Color Framebuffer Card Constants (VME A32)
;;; ============================================================================

(defconstant +ivfb-vme-base+         #xF8000000)
(defconstant +ivfb-head-vram-size+   #x00800000) ; 8 MiB per head
(defconstant +ivfb-ctrl-offset+      #x02000000)
(defconstant +ivfb-ctrl-base+        (+ +ivfb-vme-base+ +ivfb-ctrl-offset+)) ; #xFA000000
(defconstant +ivfb-ctrl-base-wired+  (- (+ #xF8000000 #x02000000) #x100000000)) ; -#x06000000 fixnum
(defconstant +ivfb-magic+            #x19564642) ; 29-bit pos fixnum ('VFB')
(defconstant +ivfb-version+          #x00010000)
(defconstant +ivfb-max-heads+        4)
(defconstant +ivfb-default-width+    1152)
(defconstant +ivfb-default-height+   900)
(defconstant +ivfb-cursor-dim+       32)

;;; IVFB global registers (relative to +ivfb-ctrl-base+)
(defconstant +ivfb-reg-magic+       (+ +ivfb-ctrl-base+ #x0000))
(defconstant +ivfb-reg-version+     (+ +ivfb-ctrl-base+ #x0004))
(defconstant +ivfb-reg-head-count+  (+ +ivfb-ctrl-base+ #x0008))
(defconstant +ivfb-reg-head-select+ (+ +ivfb-ctrl-base+ #x000C))

;;; IVFB direct per-head register banks: +ivfb-ctrl-base+ + #x0100 + h * #x0100 (h = 0..3)
(defconstant +ivfb-head-bank-base+   #x0100)
(defconstant +ivfb-head-bank-stride+ #x0100)
(defconstant +ivfb-hreg-mode+        #x00)
(defconstant +ivfb-hreg-stride+      #x04)
(defconstant +ivfb-hreg-vram-pma+    #x08)
(defconstant +ivfb-hreg-clut-idx+    #x0C)
(defconstant +ivfb-hreg-clut-rgb+    #x10)
(defconstant +ivfb-hreg-cur-ctl+     #x14)
(defconstant +ivfb-hreg-cur-hotspot+ #x18)
(defconstant +ivfb-hreg-cur-pma+     #x1C)

;;; IVFB per-head 32x32 ARGB32 cursor sprite SRAM
(defconstant +ivfb-cursor-ram-base+   #x1000)
(defconstant +ivfb-cursor-ram-stride+ #x1000)

;;; IVFB pixel formats & mode bits
(defconstant +ivfb-mode-enable+ #x01)
(defconstant +ivfb-fmt-off+     0)
(defconstant +ivfb-fmt-8bpp+    1)
(defconstant +ivfb-fmt-32bpp+   2)
(defconstant +ivfb-cur-visible+ #x01)

;;; Other VME graphics cards (for emulator-status probe)
(defconstant +univision-vme-base+ #x90000000
  "Default VME A32 byte base address of the Univision UDC-3400 status register.")

(defconstant +univision-board-id+ #xC000
  "Expected Univision UDC-3400 board ID in status register bits <31:16>.")

;;; ============================================================================
;;; 4. Wired Variables & Wired Function-Cell Storage-Category Declarations
;;; ============================================================================
;;;
;;; Mandatory Genera 8.3 wired rules (genera-original/sys.sct/sys2/memory-cold.lisp,
;;; sys2/storage-categories.lisp):
;;;   1. Every global touched by a sys:defwiredfun MUST be a sys:defwiredvar.
;;;   2. Every function called in wired ISR context MUST declare its function cell
;;;      :WIRED before definition so the function cell itself resides in wired RAM.

(sys:defwiredvar *pv-wired-present* nil)
(sys:defwiredvar *pv-wired-mouse-enabled* nil)
(sys:defwiredvar *pv-wired-rpc-enabled* nil)
(sys:defwiredvar *pv-wired-irq-vector* +ivpv-default-irq-vector+)

;;; 29-bit wrap-safe diagnostic IRQ counters
(sys:defwiredvar *pv-wired-irq-count* 0)
(sys:defwiredvar *pv-wired-mouse-irq-count* 0)
(sys:defwiredvar *pv-wired-rpc-irq-count* 0)
(sys:defwiredvar *pv-wired-clip-irq-count* 0)
(sys:defwiredvar *pv-wired-display-irq-count* 0)

;;; Multi-head mouse wired state (screen_id 0 = B&W console, 1..4 = IVFB heads)
(sys:defwiredvar *pv-active-screen-id* 0)
(sys:defwiredvar *pv-pending-screen-switch* nil)
(sys:defwiredvar *pv-pending-screen-id* 0)
(sys:defwiredvar *pv-pending-mouse-x* 0)
(sys:defwiredvar *pv-pending-mouse-y* 0)
(sys:defwiredvar *pv-pending-mouse-btn* 0)
(sys:defwiredvar *pv-last-mouse-seq* -1)
(sys:defwiredvar *pv-last-wheel-delta* 0)
(sys:defwiredvar *pv-screen-switch-process* nil)

;;; RPC & host notification wired wakeup state
(sys:defwiredvar *pv-rpc-rx-flag* nil)
(sys:defwiredvar *pv-rpc-dispatch-process* nil)
(sys:defwiredvar *pv-clip-changed-flag* nil)
(sys:defwiredvar *pv-display-cfg-flag* nil)

;;; IVFB hardware cursor fast-path wired state
(sys:defwiredvar *pv-ivfb-present-wired* nil)
(sys:defwiredvar *pv-ivfb-head-cursor-mask* 0) ; bit (sid - 1) set if head has hw cursor
(sys:defwiredvar *pv-ivfb-ctrl-base-wired* +ivfb-ctrl-base-wired+)

;;; Declare wired function cells BEFORE sys:defwiredfun definitions in pv-wired.lisp
(si::declare-storage-category :function-cell pv-wired-bus-read :wired)
(si::declare-storage-category :function-cell pv-wired-bus-write :wired)
(si::declare-storage-category :function-cell pv-wired-update-ivfb-cursor :wired)
(si::declare-storage-category :function-cell pv-wired-mouse-service :wired)
(si::declare-storage-category :function-cell pv-vme-interrupt-handler :wired)
(si::declare-storage-category :function-cell pv-wired-ring-space :wired)
(si::declare-storage-category :function-cell pv-wired-ring-filled :wired)
(si::declare-storage-category :function-cell pv-wired-ring-put :wired)
(si::declare-storage-category :function-cell pv-wired-ring-take :wired)
