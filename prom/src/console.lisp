;;;; SPDX-License-Identifier: MIT
;;;; console.lisp — SCN68562 DUSCC Ch.B Serial Diagnostics & Minimal 1bpp Framebuffer Banner

;;; (console-putc ch) — write one ASCII byte to SCN68562 DUSCC Ch.B TXFIFO (0x44017030)
(defproc console-putc (1 1)
  (push-pma PMA-DUSCC-CHB-TXFIFO)
  (push (fp 2))
  (ldb (byte 8 0))
  (memory-write (sp-pop))
  (ret-fixnum 0))

;;; (console-puts str-loc) — print NUL-terminated packed LE 4-char/word string at STR-LOC
;;; Locals: lp0 = word-ptr, lp1 = cur-word, lp2 = byte-idx
(defproc console-puts (1 1)
  (push-n-nils (imm 3))
  (push (fp 2))
  (pop (lp 0))
(:label cputs-word-loop)
  (push (lp 0))
  (memory-read (imm #x2C0))
  (pop (lp 1))
  ;; Byte 0: bits <7:0>
  (push (lp 1))
  (ldb (byte 8 0))
  (movem (lp 2))
  (zerop (sp-pop))
  (branch-true cputs-done)
  (call-void console-putc (push (lp 2)))
  ;; Byte 1: bits <15:8>
  (push (lp 1))
  (ldb (byte 8 8))
  (movem (lp 2))
  (zerop (sp-pop))
  (branch-true cputs-done)
  (call-void console-putc (push (lp 2)))
  ;; Byte 2: bits <23:16>
  (push (lp 1))
  (ldb (byte 8 16))
  (movem (lp 2))
  (zerop (sp-pop))
  (branch-true cputs-done)
  (call-void console-putc (push (lp 2)))
  ;; Byte 3: bits <31:24>
  (push (lp 1))
  (ldb (byte 8 24))
  (movem (lp 2))
  (zerop (sp-pop))
  (branch-true cputs-done)
  (call-void console-putc (push (lp 2)))
  (pointer-increment (lp 0))
  (branch cputs-word-loop)
(:label cputs-done)
  (ret-fixnum 0))

;;; (console-putln str-loc) — print STR-LOC followed by CR+LF
(defproc console-putln (1 1)
  (call-void console-puts (push (fp 2)))
  (call-void console-putc (push-fixnum 13))
  (call-void console-putc (push-fixnum 10))
  (ret-fixnum 0))

;;; (console-poll-key) — non-blocking check of SCN68562 Ch.B RXFIFO; returns ASCII char or 0
(defproc console-poll-key (0 0)
  (pma-read PMA-DUSCC-GSR)
  (logand (imm #x10)) ; bit 4 = RXRDY_B
  (zerop (sp-pop))
  (branch-true cpk-none)
  (pma-read PMA-DUSCC-CHB-RXFIFO)
  (ldb (byte 8 0))
  (ret-tos)
(:label cpk-none)
  (ret-fixnum 0))

;;; (fb-draw-progress step) — draw a crisp progress indicator bar on top rows of 1bpp VRAM (0x48000000)
;;; Draws a solid 32px x 4px block at column STEP (stride 64 words/row).
(defproc fb-draw-progress (1 1)
  (push-n-nils (imm 2))
  (push-fixnum 0)
  (pop (lp 0)) ; row 0..3
(:label fbdp-row)
  ;; addr = PMA-VRAM-BASE + (row + 8) * 64 + step + 2
  (push (lp 0))
  (add (imm 8))
  (push-fixnum 64)
  (multiply (sp-pop))
  (push (fp 2))
  (add (sp-pop))
  (add (imm 2))
  (pop (lp 1))
  (push-pma PMA-VRAM-BASE)
  (push (lp 1))
  (pointer-plus (sp-pop))
  (push-fixnum #x0FFFFFF0)
  (memory-write (sp-pop))
  (increment (lp 0))
  (push (lp 0))
  (lessp (imm 4))
  (branch-true fbdp-row)
  (ret-fixnum 0))
