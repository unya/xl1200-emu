;;;; SPDX-License-Identifier: MIT
;;;; console.lisp — Dual 1bpp Framebuffer (8x8 Font) + SCN68562 DUSCC Serial Ch.B Console
;;;;                & Dual XL1200 SLB Keyboard (Ch.A) + Serial Ch.B Input

;;; (fb-write-byte pma lane byte-val) — deposit 8-bit glyph row into 1bpp VRAM word at PMA
;;; Uses Ivory OP_P_DPB for direct tag-safe physical read-modify-write into VRAM.
;;; Args: fp2=pma (DTP-PHYSICAL-ADDRESS), fp3=lane (0..3), fp4=byte-val (0..255)
(defproc fb-write-byte (3 3)
  (push (fp 4)) ; new_byte (NOS for p-dpb)
  (push (fp 2)) ; ptr = PMA (TOS for p-dpb)
  (push (fp 3))
  (zerop (sp-pop))
  (branch-true fwb-l0)
  (push (fp 3))
  (equal-number (imm 1))
  (branch-true fwb-l1)
  (push (fp 3))
  (equal-number (imm 2))
  (branch-true fwb-l2)
  (p-dpb (byte 8 24))
  (ret-fixnum 0)
(:label fwb-l0)
  (p-dpb (byte 8 0))
  (ret-fixnum 0)
(:label fwb-l1)
  (p-dpb (byte 8 8))
  (ret-fixnum 0)
(:label fwb-l2)
  (p-dpb (byte 8 16))
  (ret-fixnum 0))

;;; (fb-putc ch) — render one ASCII character onto 1bpp monochrome VRAM (0x48000000, BOW)
;;; Uses 5x7-in-8x8 font8x8-table (4 chars per 32-bit word, x0=64px, y0=48px, 12px row pitch).
;;; Args: fp2=ch (0..255)
;;; Locals: lp0=col, lp1=row, lp2=pma, lp3=lane, lp4=w0, lp5=w1, lp6=glyph-ptr
(defproc fb-putc (1 1)
  (push-n-nils (imm 7))
  ;; CR (13) -> col = 0
  (push (fp 2))
  (equal-number (imm 13))
  (branch-false fbp-chk-lf)
  (gvar-store VMA-G-FB-COL (push-fixnum 0))
  (ret-fixnum 0)

(:label fbp-chk-lf)
  ;; LF (10) -> col = 0, row = (row + 1) mod 54
  (push (fp 2))
  (equal-number (imm 10))
  (branch-false fbp-chk-print)
  (gvar-store VMA-G-FB-COL (push-fixnum 0))
  (gvar-get VMA-G-FB-ROW)
  (add (imm 1))
  (pop (lp 1))
  (push (lp 1))
  (lessp (imm 54))
  (branch-true fbp-save-row)
  (push-fixnum 0)
  (pop (lp 1))
(:label fbp-save-row)
  (gvar-store VMA-G-FB-ROW (push (lp 1)))
  (ret-fixnum 0)

(:label fbp-chk-print)
  ;; Only render printable ASCII 0x20..0x7E
  (push (fp 2))
  (lessp (imm #x20))
  (branch-true fbp-done)
  (push (fp 2))
  (greaterp (imm #x7E))
  (branch-true fbp-done)

  ;; Look up 2-word glyph at font8x8-table + (ch - 32) * 2
  (push (fp 2))
  (sub (imm #x20))
  (push-fixnum 2)
  (multiply (sp-pop))
  (pop (lp 6))
  (push-locative font8x8-table)
  (push (lp 6))
  (pointer-plus (sp-pop))
  (pop (lp 6))
  (push (lp 6))
  (memory-read (imm #x2C0))
  (pop (lp 4)) ; w0 (rows 0..3)
  (pointer-increment (lp 6))
  (push (lp 6))
  (memory-read (imm #x2C0))
  (pop (lp 5)) ; w1 (rows 4..7)

  ;; Compute base VRAM PMA = PMA-VRAM-BASE + (48 + row*12)*64 + 2 + (col >> 2)
  (gvar-get VMA-G-FB-COL)
  (pop (lp 0))
  (gvar-get VMA-G-FB-ROW)
  (pop (lp 1))
  (push (lp 0))
  (ldb (byte 2 0))
  (pop (lp 3)) ; lane 0..3

  (push (lp 1))
  (push-fixnum 12)
  (multiply (sp-pop))
  (add (imm 48))
  (push-fixnum 64)
  (multiply (sp-pop))
  (add (imm 2))
  (push (lp 0))
  (ldb (byte 30 2))
  (add (sp-pop))
  (pop (lp 2))
  (push-pma PMA-VRAM-BASE)
  (push (lp 2))
  (pointer-plus (sp-pop))
  (pop (lp 2)) ; base scanline 0 PMA

  ;; Draw rows 0..3 from lp4 (w0)
  (call-compiled-even fb-write-byte)
  (push (lp 2))
  (push (lp 3))
  (push (lp 4))
  (ldb (byte 8 0))
  (finish-call-n :effect 3)

  (push (lp 2))
  (pointer-plus (imm 64))
  (pop (lp 2))
  (call-compiled-even fb-write-byte)
  (push (lp 2))
  (push (lp 3))
  (push (lp 4))
  (ldb (byte 8 8))
  (finish-call-n :effect 3)

  (push (lp 2))
  (pointer-plus (imm 64))
  (pop (lp 2))
  (call-compiled-even fb-write-byte)
  (push (lp 2))
  (push (lp 3))
  (push (lp 4))
  (ldb (byte 8 16))
  (finish-call-n :effect 3)

  (push (lp 2))
  (pointer-plus (imm 64))
  (pop (lp 2))
  (call-compiled-even fb-write-byte)
  (push (lp 2))
  (push (lp 3))
  (push (lp 4))
  (ldb (byte 8 24))
  (finish-call-n :effect 3)

  ;; Draw rows 4..7 from lp5 (w1)
  (push (lp 2))
  (pointer-plus (imm 64))
  (pop (lp 2))
  (call-compiled-even fb-write-byte)
  (push (lp 2))
  (push (lp 3))
  (push (lp 5))
  (ldb (byte 8 0))
  (finish-call-n :effect 3)

  (push (lp 2))
  (pointer-plus (imm 64))
  (pop (lp 2))
  (call-compiled-even fb-write-byte)
  (push (lp 2))
  (push (lp 3))
  (push (lp 5))
  (ldb (byte 8 8))
  (finish-call-n :effect 3)

  (push (lp 2))
  (pointer-plus (imm 64))
  (pop (lp 2))
  (call-compiled-even fb-write-byte)
  (push (lp 2))
  (push (lp 3))
  (push (lp 5))
  (ldb (byte 8 16))
  (finish-call-n :effect 3)

  (push (lp 2))
  (pointer-plus (imm 64))
  (pop (lp 2))
  (call-compiled-even fb-write-byte)
  (push (lp 2))
  (push (lp 3))
  (push (lp 5))
  (ldb (byte 8 24))
  (finish-call-n :effect 3)

  ;; Advance cursor column (wrap at 116)
  (increment (lp 0))
  (push (lp 0))
  (lessp (imm 116))
  (branch-true fbp-save-col)
  (push-fixnum 0)
  (pop (lp 0))
  (increment (lp 1))
  (push (lp 1))
  (lessp (imm 54))
  (branch-true fbp-wrap-row)
  (push-fixnum 0)
  (pop (lp 1))
(:label fbp-wrap-row)
  (gvar-store VMA-G-FB-ROW (push (lp 1)))
(:label fbp-save-col)
  (gvar-store VMA-G-FB-COL (push (lp 0)))

(:label fbp-done)
  (ret-fixnum 0))

;;; (console-putc ch) — write one ASCII byte to BOTH SCN68562 DUSCC Ch.B TXFIFO and 1bpp VRAM
(defproc console-putc (1 1)
  (push-pma PMA-DUSCC-CHB-TXFIFO)
  (push (fp 2))
  (ldb (byte 8 0))
  (memory-write (sp-pop))
  (call-void fb-putc (push (fp 2)))
  (ret-fixnum 0))

;;; (console-puts str-loc) — print NUL-terminated packed LE 4-char/word string at STR-LOC
;;; Locals: lp0 = word-ptr, lp1 = cur-word, lp2 = byte-val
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

;;; (console-put-uint n) — print non-negative decimal integer N to console
(defproc console-put-uint (1 1)
  (push-n-nils (imm 2))
  (push (fp 2))
  (quotient (imm 10))
  (pop (lp 0))
  (push (fp 2))
  (remainder (imm 10))
  (pop (lp 1))
  (push (lp 0))
  (zerop (sp-pop))
  (branch-true cpu-emit)
  (call-void console-put-uint (push (lp 0)))
(:label cpu-emit)
  (call-compiled-even console-putc)
  (push (lp 1))
  (add (imm 48))
  (finish-call-n :effect 1)
  (ret-fixnum 0))

;;; Full 88-entry XL1200 SLB KEY_DOWN scancode (0..87, octal #o000..#o127) -> ASCII table.
;;; 0 = pure modifier or non-ASCII function key (ignored so Shift/Ctrl/Meta don't interrupt).
(:align-word)
(:label slb-key-table)
(word :cdr :next :dtp :fixnum :data   0) ; #o000 LOCAL
(word :cdr :next :dtp :fixnum :data   0) ; #o001 CAPS-LOCK
(word :cdr :next :dtp :fixnum :data   0) ; #o002 L-HYPER
(word :cdr :next :dtp :fixnum :data   0) ; #o003 L-META
(word :cdr :next :dtp :fixnum :data   0) ; #o004 R-CTRL
(word :cdr :next :dtp :fixnum :data   0) ; #o005 R-SUPER
(word :cdr :next :dtp :fixnum :data   0) ; #o006 SCROLL
(word :cdr :next :dtp :fixnum :data   0) ; #o007 MODE-LOCK
(word :cdr :next :dtp :fixnum :data   0) ; #o010 SELECT
(word :cdr :next :dtp :fixnum :data   0) ; #o011 L-SYMBOL
(word :cdr :next :dtp :fixnum :data   0) ; #o012 L-SUPER
(word :cdr :next :dtp :fixnum :data   0) ; #o013 L-CTRL
(word :cdr :next :dtp :fixnum :data  32) ; #o014 SPACE
(word :cdr :next :dtp :fixnum :data   0) ; #o015 R-META
(word :cdr :next :dtp :fixnum :data   0) ; #o016 R-HYPER
(word :cdr :next :dtp :fixnum :data   0) ; #o017 END
(word :cdr :next :dtp :fixnum :data  90) ; #o020 'Z'
(word :cdr :next :dtp :fixnum :data  67) ; #o021 'C'
(word :cdr :next :dtp :fixnum :data  66) ; #o022 'B'
(word :cdr :next :dtp :fixnum :data  77) ; #o023 'M'
(word :cdr :next :dtp :fixnum :data  46) ; #o024 '.'
(word :cdr :next :dtp :fixnum :data   0) ; #o025 R-SHIFT
(word :cdr :next :dtp :fixnum :data   0) ; #o026 REPEAT
(word :cdr :next :dtp :fixnum :data  27) ; #o027 ABORT -> ESC
(word :cdr :next :dtp :fixnum :data   0) ; #o030 L-SHIFT
(word :cdr :next :dtp :fixnum :data  88) ; #o031 'X'
(word :cdr :next :dtp :fixnum :data  86) ; #o032 'V'
(word :cdr :next :dtp :fixnum :data  78) ; #o033 'N'
(word :cdr :next :dtp :fixnum :data  44) ; #o034 ','
(word :cdr :next :dtp :fixnum :data  47) ; #o035 '/'
(word :cdr :next :dtp :fixnum :data   0) ; #o036 R-SYMBOL
(word :cdr :next :dtp :fixnum :data  63) ; #o037 HELP -> '?'
(word :cdr :next :dtp :fixnum :data 127) ; #o040 RUBOUT
(word :cdr :next :dtp :fixnum :data  83) ; #o041 'S'
(word :cdr :next :dtp :fixnum :data  70) ; #o042 'F'
(word :cdr :next :dtp :fixnum :data  72) ; #o043 'H'
(word :cdr :next :dtp :fixnum :data  75) ; #o044 'K'
(word :cdr :next :dtp :fixnum :data  59) ; #o045 ';'
(word :cdr :next :dtp :fixnum :data  13) ; #o046 RETURN
(word :cdr :next :dtp :fixnum :data   0) ; #o047 COMPLETE
(word :cdr :next :dtp :fixnum :data   0) ; #o050 NETWORK
(word :cdr :next :dtp :fixnum :data  65) ; #o051 'A'
(word :cdr :next :dtp :fixnum :data  68) ; #o052 'D'
(word :cdr :next :dtp :fixnum :data  71) ; #o053 'G'
(word :cdr :next :dtp :fixnum :data  74) ; #o054 'J'
(word :cdr :next :dtp :fixnum :data  76) ; #o055 'L'
(word :cdr :next :dtp :fixnum :data  39) ; #o056 "'"
(word :cdr :next :dtp :fixnum :data  10) ; #o057 LINE
(word :cdr :next :dtp :fixnum :data   0) ; #o060 FUNCTION
(word :cdr :next :dtp :fixnum :data  87) ; #o061 'W'
(word :cdr :next :dtp :fixnum :data  82) ; #o062 'R'
(word :cdr :next :dtp :fixnum :data  89) ; #o063 'Y'
(word :cdr :next :dtp :fixnum :data  73) ; #o064 'I'
(word :cdr :next :dtp :fixnum :data  80) ; #o065 'P'
(word :cdr :next :dtp :fixnum :data  41) ; #o066 ')'
(word :cdr :next :dtp :fixnum :data   0) ; #o067 PAGE
(word :cdr :next :dtp :fixnum :data   9) ; #o070 TAB
(word :cdr :next :dtp :fixnum :data  81) ; #o071 'Q'
(word :cdr :next :dtp :fixnum :data  69) ; #o072 'E'
(word :cdr :next :dtp :fixnum :data  84) ; #o073 'T'
(word :cdr :next :dtp :fixnum :data  85) ; #o074 'U'
(word :cdr :next :dtp :fixnum :data  79) ; #o075 'O'
(word :cdr :next :dtp :fixnum :data  40) ; #o076 '('
(word :cdr :next :dtp :fixnum :data   8) ; #o077 BACKSPACE
(word :cdr :next :dtp :fixnum :data  58) ; #o100 ':'
(word :cdr :next :dtp :fixnum :data  50) ; #o101 '2'
(word :cdr :next :dtp :fixnum :data  52) ; #o102 '4'
(word :cdr :next :dtp :fixnum :data  54) ; #o103 '6'
(word :cdr :next :dtp :fixnum :data  56) ; #o104 '8'
(word :cdr :next :dtp :fixnum :data  48) ; #o105 '0'
(word :cdr :next :dtp :fixnum :data  61) ; #o106 '='
(word :cdr :next :dtp :fixnum :data  92) ; #o107 '\'
(word :cdr :next :dtp :fixnum :data  49) ; #o110 '1'
(word :cdr :next :dtp :fixnum :data  51) ; #o111 '3'
(word :cdr :next :dtp :fixnum :data  53) ; #o112 '5'
(word :cdr :next :dtp :fixnum :data  55) ; #o113 '7'
(word :cdr :next :dtp :fixnum :data  57) ; #o114 '9'
(word :cdr :next :dtp :fixnum :data  45) ; #o115 '-'
(word :cdr :next :dtp :fixnum :data  96) ; #o116 '`'
(word :cdr :next :dtp :fixnum :data 124) ; #o117 '|'
(word :cdr :next :dtp :fixnum :data  27) ; #o120 ESCAPE
(word :cdr :next :dtp :fixnum :data   0) ; #o121 REFRESH
(word :cdr :next :dtp :fixnum :data   0) ; #o122 SQUARE
(word :cdr :next :dtp :fixnum :data   0) ; #o123 CIRCLE
(word :cdr :next :dtp :fixnum :data   0) ; #o124 TRIANGLE
(word :cdr :next :dtp :fixnum :data   0) ; #o125 CLEAR-INPUT
(word :cdr :next :dtp :fixnum :data   0) ; #o126 SUSPEND
(word :cdr :next :dtp :fixnum :data   0) ; #o127 RESUME

;;; (console-decode-slb-key slb-code) — map XL1200 SLB KEY_DOWN code (0..87) to ASCII
;;; Returns ASCII (>0) for printable/control keys (uppercase A-Z, 0-9, Return, Esc, etc.),
;;; or 0 for pure modifiers and unmapped function keys.
(defproc console-decode-slb-key (1 1)
  (push (fp 2))
  (minusp (sp-pop))
  (branch-true csk-ignore)
  (push (fp 2))
  (lessp (imm 88))
  (branch-false csk-ignore)
  (push-locative slb-key-table)
  (push (fp 2))
  (pointer-plus (sp-pop))
  (memory-read (imm #x2C0))
  (ret-tos)
(:label csk-ignore)
  (ret-fixnum 0))

;;; (console-init) — initialize 1bpp monochrome video (Signetics SCN2674 80 MHz 1152x880 +
;;; 64 KW VRAM clear), DUSCC Ch.A + AM9517 Ch.0 1 KiB SLB keyboard DMA ring at 0x40004000,
;;; and DUSCC Ch.B TX/RX for headless serial console mirror.
;;; Locals: lp0=word pointer, lp1=words remaining
(defproc console-init (0 0)
  (push-n-nils (imm 2))
  (pma-write PMA-VIDEO-CTRL 0)
  (push-pma PMA-VRAM-BASE)
  (pop (lp 0))
  (push-fixnum VRAM-WORDS)
  (pop (lp 1))
(:label cin-clear)
  (push (lp 0))
  (push-fixnum 0)
  (memory-write (sp-pop))
  (pointer-increment (lp 0))
  (decrement (lp 1))
  (push (lp 1))
  (zerop (sp-pop))
  (branch-false cin-clear)
  ;; Signetics SCN2674 AVDC: double master reset, load 80 MHz 1152x880 sync program, display on
  (pma-write PMA-VIDEO-SYNC-CMD 0)
  (pma-write PMA-VIDEO-SYNC-CMD 0)
  (pma-write PMA-VIDEO-SYNC-IR 56)   ; IR0: 8 scan lines per character row
  (pma-write PMA-VIDEO-SYNC-IR 14)   ; IR1: equalizing constant
  (pma-write PMA-VIDEO-SYNC-IR 9)    ; IR2: horizontal sync and back porch
  (pma-write PMA-VIDEO-SYNC-IR 2)    ; IR3: vertical porches
  (pma-write PMA-VIDEO-SYNC-IR 109)  ; IR4: 110 rows (110 * 8 = 880 visible lines)
  (pma-write PMA-VIDEO-SYNC-IR 35)   ; IR5: 36 characters (36 * 32 = 1152 visible pixels)
  (pma-write PMA-VIDEO-SYNC-IR 0)    ; IR6
  (pma-write PMA-VIDEO-SYNC-IR 192)  ; IR7: vertical sync
  (pma-write PMA-VIDEO-SYNC-CMD #x29)
  (pma-write PMA-VIDEO-CTRL #x02)

  ;; Serial control: keep NMI bit 2 = 0 during PROM (no FEP reset trap handler installed yet)
  (pma-write PMA-SERIAL-CTRL #x00)
  (pma-write PMA-SERIAL-CTRL #x80)
  ;; SCN68562 DUSCC Ch.A: SLB console link feeding AM9517 DMAC Ch.0
  (pma-write PMA-DUSCC-CHA-CCR #x00)  ; reset transmitter
  (pma-write PMA-DUSCC-CHA-CCR #x40)  ; reset receiver
  (pma-write PMA-DUSCC-CHA-CMR1 #x87)
  (pma-write PMA-DUSCC-CHA-CMR2 #x10)
  (pma-write PMA-DUSCC-CHA-S1R #x00)
  (pma-write PMA-DUSCC-CHA-PCR #xF8)
  (pma-write PMA-DUSCC-CHA-TPR #x73)
  (pma-write PMA-DUSCC-CHA-TTR #xAD)
  (pma-write PMA-DUSCC-CHA-RPR #x0B)
  (pma-write PMA-DUSCC-CHA-RTR #xDF)
  (pma-write PMA-DUSCC-CHA-OMR #x10)
  (pma-write PMA-DUSCC-CHA-IER #x00)
  (pma-write PMA-DUSCC-CHA-CCR #x42)  ; Ch.A enable receiver
  (pma-write PMA-DUSCC-CHA-CCR #x02)  ; Ch.A enable transmitter
  ;; SCN68562 DUSCC Ch.B: RS-232 mirror TX + RX for headless serial console
  (pma-write PMA-DUSCC-CHB-CCR #x02)  ; Ch.B enable transmitter
  (pma-write PMA-DUSCC-CHB-CCR #x42)  ; Ch.B enable receiver
  ;; AM9517 DMAC Ch.0: 1 KiB auto-initialized ring at buffer word 0x40004000 (bank 1, addr 0)
  (pma-write PMA-DMAC-MODE #x54)      ; Ch.0 single write to memory, auto-init
  (pma-write PMA-DMAC-MASTER-CLEAR 0)
  (pma-write PMA-SERIAL-CTRL #xA0)    ; DMA bank 1 (byte 0x10000 = word 0x4000), NMI bit 2 = 0
  (pma-write PMA-DMAC-CLEAR-FF 0)
  (pma-write PMA-DMAC-CH0-ADDR 0)
  (pma-write PMA-DMAC-CH0-ADDR 0)
  (pma-write PMA-DMAC-CLEAR-FF 0)
  (pma-write PMA-DMAC-CH0-COUNT #xFF)
  (pma-write PMA-DMAC-CH0-COUNT #x03) ; CONSOLE-RING-BYTES - 1 (1023)
  (pma-write PMA-DMAC-MASK 0)         ; unmask Ch.0
  (pma-write PMA-DMAC-COMMAND #x40)
  (gvar-store VMA-G-KBD-RDPTR (push-fixnum 0))
  (gvar-store VMA-G-FB-COL (push-fixnum 0))
  (gvar-store VMA-G-FB-ROW (push-fixnum 0))
  (gvar-store VMA-G-SLB-STATE (push-fixnum 0))
  (ret-fixnum 0))

;;; (console-next-byte) — return next SLB byte from AM9517 Ch.0 DMA ring, or -1 if ring is empty.
;;; Locals: lp0=DMAC current address, lp1=read pointer, lp2=ring word
(defproc console-next-byte (0 0)
  (push-n-nils (imm 3))
  (pma-write PMA-DMAC-CLEAR-FF 0)
  (call-val io-read (push-pma PMA-DMAC-CH0-ADDR-RD))
  (pop (lp 0))
  (call-val io-read (push-pma PMA-DMAC-CH0-ADDR-RD))
  (push-fixnum 256)
  (multiply (sp-pop))
  (add (lp 0))
  (pop (lp 0))
  (gvar-get VMA-G-KBD-RDPTR)
  (pop (lp 1))
  (push (lp 1))
  (equal-number (lp 0))
  (branch-false cnb-have)
  (ret-fixnum -1)
(:label cnb-have)
  (push-pma PMA-CONSOLE-RING)
  (push (lp 1))
  (ldb (byte 30 2))
  (pointer-plus (sp-pop))
  (memory-read (imm #x2C0))
  (pop (lp 2))
  ;; Advance read pointer modulo CONSOLE-RING-BYTES (1024)
  (push-locative VMA-G-KBD-RDPTR)
  (push (lp 1))
  (add (imm 1))
  (push-fixnum #x3FF)
  (logand (sp-pop))
  (memory-write (sp-pop))
  ;; Extract byte lane (rdptr & 3)
  (push (lp 1))
  (ldb (byte 2 0))
  (pop (lp 1))
  (push (lp 1))
  (zerop (sp-pop))
  (branch-true cnb-l0)
  (push (lp 1))
  (equal-number (imm 1))
  (branch-true cnb-l1)
  (push (lp 1))
  (equal-number (imm 2))
  (branch-true cnb-l2)
  (push (lp 2))
  (ldb (byte 8 24))
  (ret-tos)
(:label cnb-l0)
  (push (lp 2))
  (ldb (byte 8 0))
  (ret-tos)
(:label cnb-l1)
  (push (lp 2))
  (ldb (byte 8 8))
  (ret-tos)
(:label cnb-l2)
  (push (lp 2))
  (ldb (byte 8 16))
  (ret-tos))

;;; (console-poll-key) — non-blocking poll of BOTH Serial Ch.B RX and XL1200 SLB Keyboard
;;; (via AM9517 Ch.0 DMA ring fed by DUSCC Ch.A). Returns ASCII (>0) or 0 if no key available.
;;; Locals: lp0=byte, lp1=decoded
(defproc console-poll-key (0 0)
  (push-n-nils (imm 2))
  ;; 1. Check SCN68562 Ch.B RXFIFO (GSR bit 4 = RXRDY_B) via two-step io-read
  (call-val io-read (push-pma PMA-DUSCC-GSR))
  (ldb (byte 1 4))
  (zerop (sp-pop))
  (branch-true cpk-next)
  (call-val io-read (push-pma PMA-DUSCC-CHB-RXFIFO))
  (ldb (byte 8 0))
  (ret-tos)

(:label cpk-next)
  ;; 2. Drain SLB keyboard bytes from AM9517 Ch.0 DMA ring for KEY_DOWN wire packets (0xC0 + key)
  (call-val console-next-byte)
  (pop (lp 0))
  (push (lp 0))
  (minusp (sp-pop))
  (branch-true cpk-none)
  ;; Command byte has bit 7 == 1
  (push (lp 0))
  (ldb (byte 1 7))
  (zerop (sp-pop))
  (branch-true cpk-slb-data)
  ;; Check if packet type is SLB_TYPE_KEY_DOWN (top nibble == 0xC)
  (push (lp 0))
  (ldb (byte 4 4))
  (equal-number (imm #x0C))
  (branch-true cpk-slb-kd)
  (gvar-store VMA-G-SLB-STATE (push-fixnum 0))
  (branch cpk-next)
(:label cpk-slb-kd)
  (gvar-store VMA-G-SLB-STATE (push-fixnum 1))
  (branch cpk-next)

(:label cpk-slb-data)
  (gvar-get VMA-G-SLB-STATE)
  (zerop (sp-pop))
  (branch-true cpk-next)
  (gvar-store VMA-G-SLB-STATE (push-fixnum 0))
  (call-val console-decode-slb-key (push (lp 0)))
  (pop (lp 1))
  (push (lp 1))
  (zerop (sp-pop))
  (branch-true cpk-next)
  (push (lp 1))
  (ret-tos)

(:label cpk-none)
  (ret-fixnum 0))

;;; (read-us-clock) — read Ivory Rev 4 microsecond clock internal register (#o47)
(defproc read-us-clock (0 0)
  (read-internal-register :microsecond-clock)
  (ret-tos))

;;; (fb-draw-progress step) — compact progress bar on top margin of 1bpp VRAM (y=24..27)
(defproc fb-draw-progress (1 1)
  (push-n-nils (imm 2))
  (push-fixnum 0)
  (pop (lp 0))
(:label fbdp-row)
  (push (lp 0))
  (add (imm 24))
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
