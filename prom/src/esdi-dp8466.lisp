;;;; SPDX-License-Identifier: MIT
;;;; esdi-dp8466.lisp — Clean-Room National DP8466 ESDI Disk Driver (Merlin I/O Board 0)
;;;;
;;;; Register map (Merlin IO0, base 0x44000000):
;;;;   0x40000000         : 64 KiB ESDI DMA SRAM ring (16,384 words, segments 0..3)
;;;;   0x44014000         : Cable Status (RO: Ext<15:10>, Int<9:8,3:0>)
;;;;   0x44015800         : ESDI Control (<7>=DMA_TX, <6>=CLR_TRIG, <5>=CLR_OVR, <4>=EN_HD, <3>=RST_N, <2>=CLR_IRQ)
;;;;   0x44016800         : Interrupt/Response (R:<9:6>=drv_sel, <5:2>=cmd_complete; W: clr cable IRQ)
;;;;   0x44018000..9800   : DMA ring (start/wrap, overrun, trigger, dma_counter)
;;;;   0x44020000..3F     : National DP8466 64-byte register window
;;;;   0x44028000         : Interface Control (<15:14>=cable_en, <13>=REQ, <12>=CMD_DATA, <11>=int_xfer, <10:8>=drv_sel)
;;;;   0x44030000         : Head Select (<3:0>)

;;; (esdi-tbl-get idx off) — read word OFF (0..7) of ESDI drive slot IDX (0..6 for ID 1..7)
(defproc esdi-tbl-get (2 2)
  (push-locative VMA-ESDI-SCAN-TBL)
  (push (fp 2))
  (push-fixnum 8)
  (multiply (sp-pop))
  (push (fp 3))
  (add (sp-pop))
  (pointer-plus (sp-pop))
  (memory-read (imm #x2C0))
  (ret-tos))

;;; (esdi-tbl-set idx off val) — write word OFF (0..7) of ESDI drive slot IDX (0..6 for ID 1..7)
(defproc esdi-tbl-set (3 3)
  (push-locative VMA-ESDI-SCAN-TBL)
  (push (fp 2))
  (push-fixnum 8)
  (multiply (sp-pop))
  (push (fp 3))
  (add (sp-pop))
  (pointer-plus (sp-pop))
  (push (fp 4))
  (memory-write (sp-pop))
  (ret-fixnum 0))

;;; (dp8466-read reg) — read 8-bit National DP8466 register REG (0x00..0x3F)
(defproc dp8466-read (1 1)
  (push-pma PMA-DP8466-BASE)
  (push (fp 2))
  (pointer-plus (sp-pop))
  (memory-read (imm #x2C0))
  (ldb (byte 8 0))
  (ret-tos))

;;; (dp8466-write reg val) — write 8-bit VAL to National DP8466 register REG (0x00..0x3F)
(defproc dp8466-write (2 2)
  (push-pma PMA-DP8466-BASE)
  (push (fp 2))
  (pointer-plus (sp-pop))
  (push (fp 3))
  (ldb (byte 8 0))
  (memory-write (sp-pop))
  (ret-fixnum 0))

;;; (esdi-copy-from-sram dst-vma nwords) — copy NWORDS u32 fixnums from 0x40000000 to DST-VMA
;;; Locals: lp0=src-pma, lp1=dst-loc, lp2=rem
(defproc esdi-copy-from-sram (2 2)
  (push-n-nils (imm 3))
  (push-pma PMA-ESDI-SRAM-BASE)
  (pop (lp 0))
  (push-locative 0)
  (push (fp 2))
  (pointer-plus (sp-pop))
  (pop (lp 1))
  (push (fp 3))
  (pop (lp 2))
(:label ecfs-loop)
  (push (lp 2))
  (zerop (sp-pop))
  (branch-true ecfs-done)
  (push (lp 1))
  (push (lp 0))
  (memory-read (imm #x2C0))
  (memory-write (sp-pop))
  (pointer-increment (lp 0))
  (pointer-increment (lp 1))
  (decrement (lp 2))
  (branch ecfs-loop)
(:label ecfs-done)
  (ret-fixnum 0))

;;; (esdi-copy-to-sram src-vma nwords) — copy NWORDS u32 fixnums from SRC-VMA to 0x40000000
;;; Locals: lp0=src-loc, lp1=dst-pma, lp2=rem
(defproc esdi-copy-to-sram (2 2)
  (push-n-nils (imm 3))
  (push-locative 0)
  (push (fp 2))
  (pointer-plus (sp-pop))
  (pop (lp 0))
  (push-pma PMA-ESDI-SRAM-BASE)
  (pop (lp 1))
  (push (fp 3))
  (pop (lp 2))
(:label ects-loop)
  (push (lp 2))
  (zerop (sp-pop))
  (branch-true ects-done)
  (push (lp 1))
  (push (lp 0))
  (memory-read (imm #x2C0))
  (memory-write (sp-pop))
  (pointer-increment (lp 0))
  (pointer-increment (lp 1))
  (decrement (lp 2))
  (branch ects-loop)
(:label ects-done)
  (ret-fixnum 0))

;;; (esdi-twiddle-id id) — apply Merlin non-rev0 3-bit drive-ID bit-reversal
;;; Matches merlin-esdi-disk-driver.lisp:449-455: when IO0 ECO nibble <19:16> != 0 and != 15,
;;; bit-reverse the 3-bit drive ID: ((id&1)<<2) | (id&2) | ((id>>2)&1).
;;; Locals: lp0=eco, lp1=id3
(defproc esdi-twiddle-id (1 1)
  (push-n-nils (imm 2))
  (push (fp 2))
  (ldb (byte 3 0))
  (pop (lp 1))
  (pma-read PMA-VME-TIMEOUT)
  (ldb (byte 4 16))
  (pop (lp 0))
  (push (lp 0))
  (zerop (sp-pop))
  (branch-true eti-raw)
  (push (lp 0))
  (equal-number (imm 15))
  (branch-true eti-raw)
  ;; Reverse 3 bits of lp1
  (push (lp 1))
  (ldb (byte 1 0))
  (lsh (imm 2))
  (push (lp 1))
  (push-fixnum 2)
  (logand (sp-pop))
  (logior (sp-pop))
  (push (lp 1))
  (ldb (byte 1 2))
  (logior (sp-pop))
  (ret-tos)
(:label eti-raw)
  (push (lp 1))
  (ret-tos))

;;; (esdi-init) — reset & configure Merlin IO0 ESDI interface and National DP8466
;;; Locals: lp0=polls
(defproc esdi-init (0 0)
  (push-n-nils (imm 1))
  ;; Disable spurious DMA trigger/overrun interrupts
  (pma-write PMA-ESDI-TRIGGER #xFFFFFFFF)
  (pma-write PMA-ESDI-OVERRUN #xFFFFFFFF)
  ;; Pulse DP8466 external reset, then enable head-select buffer & clear IRQ latches
  (pma-write PMA-ESDI-CTRL 0)
  (pma-write PMA-ESDI-CTRL #x1C) ; EN_HD(4) | RST_8466_N(3) | CLR_8466_IRQ(2)
  (pma-write PMA-ESDI-INT-RESP 0) ; clear cable IRQ
  (pma-write PMA-ESDI-IFACE-CTRL 0) ; deselect all drives/cables

  ;; DP8466 internal reset (reg 0x11 bit 0)
  (call-void dp8466-write (push-fixnum #x11) (push-fixnum 1))
  (call-void dp8466-write (push-fixnum #x11) (push-fixnum 0))

  ;; Reenable DP8466 (cmd 0x03) and wait for NDC (status bit 1)
  (call-void dp8466-write (push-fixnum #x10) (push-fixnum #x03))
  (push-fixnum 4096)
  (pop (lp 0))
(:label ei-ndc-wait)
  (call-val dp8466-read (push-fixnum #x00))
  (ldb (byte 1 1))
  (zerop (sp-pop))
  (branch-false ei-cfg)
  (decrement (lp 0))
  (push (lp 0))
  (zerop (sp-pop))
  (branch-false ei-ndc-wait)

(:label ei-cfg)
  ;; Configure DP8466 hard-sector parameters for 1,280-byte Symbolics FEPFS sectors
  (call-void dp8466-write (push-fixnum #x36) (push-fixnum #xA2))
  (call-void dp8466-write (push-fixnum #x37) (push-fixnum #x00))
  (call-void dp8466-write (push-fixnum #x35) (push-fixnum #xDC)) ; 48-bit ECC, hard sector
  (call-void dp8466-write (push-fixnum #x38) (push-fixnum #x00)) ; sector size lo (1280 = 0x0500)
  (call-void dp8466-write (push-fixnum #x39) (push-fixnum #x05)) ; sector size hi
  (call-void dp8466-write (push-fixnum #x0E) (push-fixnum #x97)) ; ECC control

  ;; Program 64 KiB DMA ring at 0x40000000 (segments 0..3 -> wrap=4, start=0 => 0x20)
  (pma-write PMA-ESDI-START-WRAP #x20)
  (pma-write PMA-ESDI-DMA-COUNTER 0)
  (ret-fixnum 0))

;;; (esdi-deselect) — deselect ESDI drive and cable
(defproc esdi-deselect (0 0)
  (pma-write PMA-ESDI-IFACE-CTRL 0)
  (ret-fixnum 0))

;;; (esdi-select-drive id port) — assert drive ID (1..7) on radial PORT (0..3: 0-1 int, 2-3 ext)
;;; Checks drive-select response in 0x44016800<9:6>. Returns 1 if selected, 0 otherwise.
;;; Args: fp2=id (1..7), fp3=port (0..3)
;;; Locals: lp0=cable, lp1=iface, lp2=resp
(defproc esdi-select-drive (2 2)
  (push-n-nils (imm 3))
  ;; cable = (port >> 1) & 1; cable_en = 1 << cable (1=internal, 2=external)
  (push (fp 3))
  (ldb (byte 1 1))
  (pop (lp 0))

  (push-fixnum 1)
  (push (lp 0))
  (lsh (sp-pop))
  (lsh (imm 14)) ; cable_en << 14

  (push (lp 0))
  (lsh (imm 11)) ; internal-transfer << 11 (0=int, 1=ext)
  (logior (sp-pop))
  (pop (lp 1))

  (call-val esdi-twiddle-id (push (fp 2)))
  (lsh (imm 8)) ; twiddled drive-select << 8
  (push (lp 1))
  (logior (sp-pop))
  (push-fixnum 1) ; read-gate-delay = 1
  (logior (sp-pop))
  (pop (lp 1))

  (push-pma PMA-ESDI-IFACE-CTRL)
  (push (lp 1))
  (memory-write (sp-pop))

  ;; Check drive-select response bit (port) in PMA-ESDI-INT-RESP<9:6>
  (pma-read PMA-ESDI-INT-RESP)
  (ldb (byte 4 6))
  (push-fixnum 0)
  (push (fp 3))
  (sub (sp-pop)) ; -port
  (lsh (sp-pop))
  (ldb (byte 1 0))
  (ret-tos))

;;; (esdi-odd-parity16 word) — return odd parity bit (0 or 1) for 16-bit WORD
;;; Locals: lp0=p
(defproc esdi-odd-parity16 (1 1)
  (push-n-nils (imm 1))
  (push (fp 2))
  (ldb (byte 16 0))
  (pop (lp 0))
  (push (lp 0))
  (ldb (byte 8 8))
  (push (lp 0))
  (logxor (sp-pop))
  (pop (lp 0))
  (push (lp 0))
  (ldb (byte 4 4))
  (push (lp 0))
  (logxor (sp-pop))
  (pop (lp 0))
  (push (lp 0))
  (ldb (byte 2 2))
  (push (lp 0))
  (logxor (sp-pop))
  (pop (lp 0))
  (push (lp 0))
  (ldb (byte 1 1))
  (push (lp 0))
  (logxor (sp-pop))
  (push-fixnum 1)
  (logxor (sp-pop))
  (ldb (byte 1 0))
  (ret-tos))

;;; (esdi-read-ack cable) — read Transfer Acknowledge bit (bit 9 int, bit 15 ext)
(defproc esdi-read-ack (1 1)
  (pma-read PMA-ESDI-CABLE-STATUS)
  (push (fp 2))
  (zerop (sp-pop))
  (branch-false era-ext)
  (ldb (byte 1 9))
  (ret-tos)
(:label era-ext)
  (ldb (byte 1 15))
  (ret-tos))

;;; (esdi-read-status-bit cable) — read Serial Status bit (bit 8 int, bit 14 ext)
(defproc esdi-read-status-bit (1 1)
  (pma-read PMA-ESDI-CABLE-STATUS)
  (push (fp 2))
  (zerop (sp-pop))
  (branch-false ers-ext)
  (ldb (byte 1 8))
  (ret-tos)
(:label ers-ext)
  (ldb (byte 1 14))
  (ret-tos))

;;; (esdi-await-cmd-complete port) — poll 0x44016800<5:2> bit PORT until set
;;; Returns 1 on success, 0 on timeout.
;;; Locals: lp0=polls
(defproc esdi-await-cmd-complete (1 1)
  (push-n-nils (imm 1))
  (push-fixnum 100000)
  (pop (lp 0))
(:label eacc-loop)
  (pma-read PMA-ESDI-INT-RESP)
  (ldb (byte 4 2))
  (push-fixnum 0)
  (push (fp 2))
  (sub (sp-pop))
  (lsh (sp-pop))
  (ldb (byte 1 0))
  (zerop (sp-pop))
  (branch-false eacc-ok)
  (decrement (lp 0))
  (push (lp 0))
  (zerop (sp-pop))
  (branch-false eacc-loop)
  (ret-fixnum 0)
(:label eacc-ok)
  (ret-fixnum 1))

;;; (esdi-serial-cmd cable port cmd16) — send 17-bit MSB-first odd-parity ESDI serial command
;;; Args: fp2=cable (0=int, 1=ext), fp3=port (0..3), fp4=cmd16
;;; Locals: lp0=word17, lp1=bit-idx (17..1), lp2=polls
;;; Returns 1 on success, 0 on timeout.
(defproc esdi-serial-cmd (3 3)
  (push-n-nils (imm 3))
  ;; Ensure Command Complete is asserted before transmitting
  (call-val esdi-await-cmd-complete (push (fp 3)))
  (zerop (sp-pop))
  (branch-true esc-fail)

  ;; word17 = (cmd16 << 1) | odd_parity(cmd16)
  (call-val esdi-odd-parity16 (push (fp 4)))
  (push (fp 4))
  (ldb (byte 16 0))
  (lsh (imm 1))
  (logior (sp-pop))
  (pop (lp 0))

  (push-fixnum 17)
  (pop (lp 1))
(:label esc-bit-loop)
  ;; 1. Wait for ACK == 0
  (push-fixnum 10000)
  (pop (lp 2))
(:label esc-w0)
  (call-val esdi-read-ack (push (fp 2)))
  (zerop (sp-pop))
  (branch-true esc-put)
  (decrement (lp 2))
  (push (lp 2))
  (zerop (sp-pop))
  (branch-false esc-w0)
  (branch esc-fail)

(:label esc-put)
  ;; 2. Drive CMD_DATA (bit 12) with bit 16 of word17, then assert REQ (bit 13 = 1)
  (push (lp 0))
  (ldb (byte 1 16))
  (push-pma PMA-ESDI-IFACE-CTRL)
  (p-dpb (byte 1 12))
  (push-fixnum 1)
  (push-pma PMA-ESDI-IFACE-CTRL)
  (p-dpb (byte 1 13))

  ;; 3. Wait for ACK == 1
  (push-fixnum 10000)
  (pop (lp 2))
(:label esc-w1)
  (call-val esdi-read-ack (push (fp 2)))
  (zerop (sp-pop))
  (branch-false esc-deassert)
  (decrement (lp 2))
  (push (lp 2))
  (zerop (sp-pop))
  (branch-false esc-w1)
  (branch esc-fail)

(:label esc-deassert)
  ;; 4. Deassert REQ (bit 13 = 0) and shift word17 left by 1
  (push-fixnum 0)
  (push-pma PMA-ESDI-IFACE-CTRL)
  (p-dpb (byte 1 13))
  (push (lp 0))
  (lsh (imm 1))
  (pop (lp 0))

  (decrement (lp 1))
  (push (lp 1))
  (zerop (sp-pop))
  (branch-false esc-bit-loop)

  ;; Clear CMD_DATA (bit 12 = 0)
  (push-fixnum 0)
  (push-pma PMA-ESDI-IFACE-CTRL)
  (p-dpb (byte 1 12))
  (ret-fixnum 1)

(:label esc-fail)
  (push-fixnum 0)
  (push-pma PMA-ESDI-IFACE-CTRL)
  (p-dpb (byte 1 13))
  (push-fixnum 0)
  (push-pma PMA-ESDI-IFACE-CTRL)
  (p-dpb (byte 1 12))
  (ret-fixnum 0))

;;; (esdi-serial-status cable port) — receive 17-bit MSB-first odd-parity ESDI status word
;;; Args: fp2=cable (0=int, 1=ext), fp3=port (0..3)
;;; Locals: lp0=word17, lp1=rem, lp2=polls, lp3=status16
;;; Returns 16-bit status (0..65535) or -1 on timeout/parity error.
(defproc esdi-serial-status (2 2)
  (push-n-nils (imm 4))
  (push-fixnum 0)
  (pop (lp 0))
  (push-fixnum 17)
  (pop (lp 1))

(:label ess-bit-loop)
  ;; 1. Wait for ACK == 0
  (push-fixnum 10000)
  (pop (lp 2))
(:label ess-w0)
  (call-val esdi-read-ack (push (fp 2)))
  (zerop (sp-pop))
  (branch-true ess-req)
  (decrement (lp 2))
  (push (lp 2))
  (zerop (sp-pop))
  (branch-false ess-w0)
  (branch ess-fail)

(:label ess-req)
  ;; 2. Assert REQ (bit 13 = 1)
  (push-fixnum 1)
  (push-pma PMA-ESDI-IFACE-CTRL)
  (p-dpb (byte 1 13))

  ;; 3. Wait for ACK == 1
  (push-fixnum 10000)
  (pop (lp 2))
(:label ess-w1)
  (call-val esdi-read-ack (push (fp 2)))
  (zerop (sp-pop))
  (branch-false ess-sample)
  (decrement (lp 2))
  (push (lp 2))
  (zerop (sp-pop))
  (branch-false ess-w1)
  (branch ess-fail)

(:label ess-sample)
  ;; 4. Sample STATUS bit, shift into word17, deassert REQ
  (push (lp 0))
  (lsh (imm 1))
  (call-val esdi-read-status-bit (push (fp 2)))
  (logior (sp-pop))
  (pop (lp 0))

  (push-fixnum 0)
  (push-pma PMA-ESDI-IFACE-CTRL)
  (p-dpb (byte 1 13))

  (decrement (lp 1))
  (push (lp 1))
  (zerop (sp-pop))
  (branch-false ess-bit-loop)

  ;; Verify odd parity: odd_parity16(status16) == (word17 & 1)
  (push (lp 0))
  (ldb (byte 16 1))
  (pop (lp 3))
  (call-val esdi-odd-parity16 (push (lp 3)))
  (push (lp 0))
  (ldb (byte 1 0))
  (equal-number (sp-pop))
  (branch-false ess-fail)
  (push (lp 3))
  (ret-tos)

(:label ess-fail)
  (push-fixnum 0)
  (push-pma PMA-ESDI-IFACE-CTRL)
  (p-dpb (byte 1 13))
  (ret-fixnum -1))

;;; (esdi-read-config cable port mod) — Request Configuration (cmd 0x3, modifier MOD)
;;; Returns 16-bit config word or -1 on error.
;;; Locals: lp0=val
(defproc esdi-read-config (3 3)
  (push-n-nils (imm 1))
  (push-fixnum #x3000)
  (push (fp 4))
  (ldb (byte 4 0))
  (lsh (imm 8))
  (logior (sp-pop))
  (pop (lp 0))
  (call-val esdi-serial-cmd (push (fp 2)) (push (fp 3)) (push (lp 0)))
  (zerop (sp-pop))
  (branch-true erc-fail)
  (call-val esdi-serial-status (push (fp 2)) (push (fp 3)))
  (pop (lp 0))
  (push (lp 0))
  (minusp (sp-pop))
  (branch-true erc-fail)
  (call-void esdi-await-cmd-complete (push (fp 3)))
  (push (lp 0))
  (ret-tos)
(:label erc-fail)
  (ret-fixnum -1))

;;; (esdi-probe-drive id) — probe ESDI drive ID (1..7) across ports 0..3
;;; Populates VMA-G-ESDI-{PORT,CYLS,HEADS,SPT,TOTAL} and returns 1 if present, else 0.
;;; Locals: lp0=port, lp1=cable, lp2=cyls, lp3=heads, lp4=bpt, lp5=spt, lp6=bps, lp7=tmp
(defproc esdi-probe-drive (1 1)
  (push-n-nils (imm 8))
  (gvar-store VMA-G-ESDI-TOTAL (push-fixnum 0))
  (push-fixnum 0)
  (pop (lp 0)) ; port = 0..3

(:label epd-port-loop)
  (push (lp 0))
  (lessp (imm 4))
  (branch-false epd-none)

  (call-val esdi-select-drive (push (fp 2)) (push (lp 0)))
  (zerop (sp-pop))
  (branch-true epd-next-port)

  (push (lp 0))
  (ldb (byte 1 1))
  (pop (lp 1)) ; cable

  ;; Request Configuration mod 0: bit 6 = fixed disk
  (call-val esdi-read-config (push (lp 1)) (push (lp 0)) (push-fixnum 0))
  (pop (lp 7))
  (push (lp 7))
  (minusp (sp-pop))
  (branch-true epd-next-port)
  (push (lp 7))
  (ldb (byte 1 6))
  (zerop (sp-pop))
  (branch-true epd-next-port)

  ;; Read cyls (mod 1), heads (mod 3), bytes/track (mod 4)
  (call-val esdi-read-config (push (lp 1)) (push (lp 0)) (push-fixnum 1))
  (pop (lp 2))
  (call-val esdi-read-config (push (lp 1)) (push (lp 0)) (push-fixnum 3))
  (pop (lp 3))
  (call-val esdi-read-config (push (lp 1)) (push (lp 0)) (push-fixnum 4))
  (pop (lp 4))

  ;; Guard against zero/invalid geometry
  (push (lp 2))
  (greaterp (imm 0))
  (branch-false epd-next-port)
  (push (lp 3))
  (greaterp (imm 0))
  (branch-false epd-next-port)
  (push (lp 4))
  (push-fixnum 1300)
  (lessp (sp-pop))
  (branch-true epd-next-port)

  ;; Compute sector overhead from mod 7 (ISG) and mod 8 (PLO sync) per Merlin-ESDI-drive-query
  ;; overhead = 20 + isg_after_idx + 2*plo_sync; bytes_per_sector = 1280 + overhead
  (call-val esdi-read-config (push (lp 1)) (push (lp 0)) (push-fixnum 7))
  (pop (lp 7))
  (push (lp 7))
  (minusp (sp-pop))
  (branch-true epd-def-oh)
  (push (lp 7))
  (ldb (byte 8 8)) ; isg_after_idx
  (add (imm 20))
  (pop (lp 6))
  (call-val esdi-read-config (push (lp 1)) (push (lp 0)) (push-fixnum 8))
  (pop (lp 7))
  (push (lp 7))
  (minusp (sp-pop))
  (branch-true epd-def-oh)
  (push (lp 7))
  (ldb (byte 8 0)) ; plo_sync
  (lsh (imm 1))
  (push (lp 6))
  (add (sp-pop))
  (push-fixnum 1280)
  (add (sp-pop))
  (pop (lp 6)) ; bytes_per_sector
  (branch epd-calc-spt)

(:label epd-def-oh)
  (push-fixnum 1320)
  (pop (lp 6))

(:label epd-calc-spt)
  ;; spt = bytes_per_track / bytes_per_sector
  (push (lp 4))
  (push (lp 6))
  (quotient (sp-pop))
  (pop (lp 5))
  (push (lp 5))
  (greaterp (imm 0))
  (branch-false epd-next-port)

  ;; Issue Set Sector Size (0x9000 | bytes_per_sector)
  (push-fixnum #x9000)
  (push (lp 6))
  (ldb (byte 12 0))
  (logior (sp-pop))
  (pop (lp 7))
  (call-void esdi-serial-cmd (push (lp 1)) (push (lp 0)) (push (lp 7)))
  (call-void esdi-await-cmd-complete (push (lp 0)))

  ;; Store discovered geometry in VMA-G-ESDI-*
  (gvar-store VMA-G-ESDI-PORT  (push (lp 0)))
  (gvar-store VMA-G-ESDI-CYLS  (push (lp 2)))
  (gvar-store VMA-G-ESDI-HEADS (push (lp 3)))
  (gvar-store VMA-G-ESDI-SPT   (push (lp 5)))
  ;; total_blocks = cyls * heads * spt
  (push (lp 2))
  (push (lp 3))
  (multiply (sp-pop))
  (push (lp 5))
  (multiply (sp-pop))
  (pop (lp 7))
  (gvar-store VMA-G-ESDI-TOTAL (push (lp 7)))

  (call-void esdi-deselect)
  (ret-fixnum 1)

(:label epd-next-port)
  (increment (lp 0))
  (branch epd-port-loop)

(:label epd-none)
  (call-void esdi-deselect)
  (ret-fixnum 0))

;;; (esdi-rw-block id lba buf-vma is-write) — read or write one 1,280-byte sector on ESDI drive ID (1..7)
;;; Args: fp2=id (1..7), fp3=lba, fp4=buf-vma (fixnum), fp5=is-write (0=read, 1=write)
;;; Locals: lp0=idx, lp1=port, lp2=heads, lp3=spt, lp4=cyl, lp5=head, lp6=sec, lp7=tmp
;;; Returns 1 on success, 0 on error.
(defproc esdi-rw-block (4 4)
  (push-n-nils (imm 8))
  (push (fp 2))
  (sub (imm 1))
  (pop (lp 0)) ; idx = id - 1 (0..6)

  ;; Load geometry & port from VMA-ESDI-SCAN-TBL[idx]
  (call-val esdi-tbl-get (push (lp 0)) (push-fixnum 4))
  (pop (lp 2)) ; heads
  (call-val esdi-tbl-get (push (lp 0)) (push-fixnum 5))
  (pop (lp 3)) ; spt
  (call-val esdi-tbl-get (push (lp 0)) (push-fixnum 6))
  (pop (lp 1)) ; port

  (push (lp 2))
  (zerop (sp-pop))
  (branch-true erwb-fail)
  (push (lp 3))
  (zerop (sp-pop))
  (branch-true erwb-fail)

  ;; Convert LBA -> (cyl, head, sec)
  ;; sec_per_cyl = heads * spt
  (push (lp 2))
  (push (lp 3))
  (multiply (sp-pop))
  (pop (lp 7))
  (push (fp 3))
  (push (lp 7))
  (quotient (sp-pop))
  (pop (lp 4)) ; cyl
  (push (fp 3))
  (push (lp 7))
  (remainder (sp-pop))
  (pop (lp 7)) ; rem within cyl
  (push (lp 7))
  (push (lp 3))
  (quotient (sp-pop))
  (pop (lp 5)) ; head
  (push (lp 7))
  (push (lp 3))
  (remainder (sp-pop))
  (pop (lp 6)) ; sec

  ;; Select drive
  (call-val esdi-select-drive (push (fp 2)) (push (lp 1)))
  (zerop (sp-pop))
  (branch-true erwb-fail)

  ;; Seek cylinder (cyl==0 -> Recalibrate 0x1000, else Seek 0x0000|cyl)
  (push (lp 1))
  (ldb (byte 1 1))
  (pop (lp 7)) ; cable
  (push (lp 4))
  (zerop (sp-pop))
  (branch-true erwb-recal)
  (call-val esdi-serial-cmd (push (lp 7)) (push (lp 1)) (push (lp 4)))
  (zerop (sp-pop))
  (branch-true erwb-fail)
  (branch erwb-wait-seek)
(:label erwb-recal)
  (call-val esdi-serial-cmd (push (lp 7)) (push (lp 1)) (push-fixnum #x1000))
  (zerop (sp-pop))
  (branch-true erwb-fail)
(:label erwb-wait-seek)
  (call-val esdi-await-cmd-complete (push (lp 1)))
  (zerop (sp-pop))
  (branch-true erwb-fail)

  ;; Select head (0x44030000)
  (push-pma PMA-ESDI-HEAD-SELECT)
  (push (lp 5))
  (ldb (byte 4 0))
  (memory-write (sp-pop))

  ;; Configure DMA direction & copy to SRAM if writing
  (push (fp 5))
  (zerop (sp-pop))
  (branch-false erwb-prep-wr)
  (pma-write PMA-ESDI-CTRL #x1C) ; DMA_TX=0 (receive), EN_HD|RST_N|CLR_IRQ
  (branch erwb-arm-dma)
(:label erwb-prep-wr)
  (call-void esdi-copy-to-sram (push (fp 4)) (push-fixnum 320))
  (pma-write PMA-ESDI-CTRL #x9C) ; DMA_TX=1 (transmit), EN_HD|RST_N|CLR_IRQ

(:label erwb-arm-dma)
  ;; Program DMA ring at 0x40000000 (start=0, wrap=4 -> 0x20; counter=0)
  (pma-write PMA-ESDI-START-WRAP #x20)
  (pma-write PMA-ESDI-DMA-COUNTER 0)

  ;; Program DP8466 sector size = 1280 and CHS header registers
  (call-void dp8466-write (push-fixnum #x38) (push-fixnum #x00))
  (call-void dp8466-write (push-fixnum #x39) (push-fixnum #x05))
  (call-void dp8466-write (push-fixnum #x12) (push (lp 6))) ; sector counter
  (call-void dp8466-write (push-fixnum #x13) (push-fixnum 1)) ; 1 sector
  (call-compiled-even dp8466-write)
  (push-fixnum #x14)
  (push (lp 4))
  (ldb (byte 8 8)) ; cyl hi
  (finish-call-n :effect 2)
  (call-compiled-even dp8466-write)
  (push-fixnum #x15)
  (push (lp 4))
  (ldb (byte 8 0)) ; cyl lo
  (finish-call-n :effect 2)
  (call-void dp8466-write (push-fixnum #x16) (push (lp 5))) ; head

  ;; Issue DP8466 command: 0xD6 Read Sectors / 0x96 Write Sectors
  (push (fp 5))
  (zerop (sp-pop))
  (branch-false erwb-cmd-wr)
  (call-void dp8466-write (push-fixnum #x10) (push-fixnum #xD6))
  (branch erwb-poll)
(:label erwb-cmd-wr)
  (call-void dp8466-write (push-fixnum #x10) (push-fixnum #x96))

(:label erwb-poll)
  ;; Poll DP8466 Status (reg 0x00) until NDC (bit 1) is set
  (push-fixnum 200000)
  (pop (lp 7))
(:label erwb-poll-loop)
  (call-val dp8466-read (push-fixnum #x00))
  (pop (lp 0))
  (push (lp 0))
  (ldb (byte 1 1))
  (zerop (sp-pop))
  (branch-false erwb-got-ndc)
  (decrement (lp 7))
  (push (lp 7))
  (zerop (sp-pop))
  (branch-false erwb-poll-loop)
  (branch erwb-fail)

(:label erwb-got-ndc)
  ;; Clear latched DP8466 interrupt via PMA-ESDI-CTRL bit 2 (0 then 1)
  (push-fixnum 0)
  (push-pma PMA-ESDI-CTRL)
  (p-dpb (byte 1 2))
  (push-fixnum 1)
  (push-pma PMA-ESDI-CTRL)
  (p-dpb (byte 1 2))

  ;; Check error bit 7 in DP8466 Status
  (push (lp 0))
  (ldb (byte 1 7))
  (zerop (sp-pop))
  (branch-false erwb-fail)

  ;; If read, copy 320 words from ESDI SRAM 0x40000000 to buf-vma
  (push (fp 5))
  (zerop (sp-pop))
  (branch-false erwb-ok)
  (call-void esdi-copy-from-sram (push (fp 4)) (push-fixnum 320))

(:label erwb-ok)
  (call-void esdi-deselect)
  (ret-fixnum 1)

(:label erwb-fail)
  (call-void esdi-deselect)
  (ret-fixnum 0))

;;; (esdi-read-block id lba dst-vma) -> 1 on success, 0 on error
(defproc esdi-read-block (3 3)
  (call-val esdi-rw-block (push (fp 2)) (push (fp 3)) (push (fp 4)) (push-fixnum 0))
  (ret-tos))

;;; (esdi-write-block id lba src-vma) -> 1 on success, 0 on error
(defproc esdi-write-block (3 3)
  (call-val esdi-rw-block (push (fp 2)) (push (fp 3)) (push (fp 4)) (push-fixnum 1))
  (ret-tos))
