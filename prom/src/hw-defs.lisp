;;;; SPDX-License-Identifier: MIT
;;;; hw-defs.lisp — Verified Merlin-II XL1200 PMA Map, WD33C93A SCSI, SCN68562 DUSCC & Scratch RAM

;;; =========================================================================
;;; Merlin-II C-Bus Core & Motherboard Peripherals (DTP-PHYSICAL-ADDRESS)
;;; =========================================================================
(defconst PMA-LED-REG              #x0A000000) ; 8-bit diagnostic LEDs
(defconst PMA-CACHE-CTRL           #x0A000004) ; Cache Control (<1:0>: 2 = enabled)
(defconst PMA-VME-TIMEOUT          #x0A000008) ; ECO / VME Timeout
(defconst PMA-IRQ-CTRL             #x0A00000C) ; R: pending IRQs, W: enable mask

;;; Signetics SCN68562 DUSCC Serial Controller (NOT Z8530). Channel A is the console link:
;;; its receiver feeds AM9517 DMA channel 0, which puts console bytes into buffer memory.
;;; Channel B provides a parallel RS-232 mirror (TX and RX) for headless console operation.
;;; Read registers through io-read (scsi-wd33c93a.lisp), not with a plain read.
(defconst PMA-SERIAL-CTRL          #x44014800) ; %merlin-serial-control-register (<7> chips out of reset, <5> DMA bank, <2> break NMI)
(defconst PMA-DUSCC-WR-BASE        #x44017000) ; Write reg = base + (reg & 0x3F)
(defconst PMA-DUSCC-RD-BASE        #x44017100) ; Read reg  = base + (reg & 0x3F)
(defconst PMA-DUSCC-CHA-CMR1       #x44017000)
(defconst PMA-DUSCC-CHA-CMR2       #x44017001)
(defconst PMA-DUSCC-CHA-S1R        #x44017002)
(defconst PMA-DUSCC-CHA-TPR        #x44017004)
(defconst PMA-DUSCC-CHA-TTR        #x44017005)
(defconst PMA-DUSCC-CHA-RPR        #x44017006)
(defconst PMA-DUSCC-CHA-RTR        #x44017007)
(defconst PMA-DUSCC-CHA-OMR        #x4401700B)
(defconst PMA-DUSCC-CHA-PCR        #x4401700E)
(defconst PMA-DUSCC-CHA-CCR        #x4401700F) ; Ch.A Command Register
(defconst PMA-DUSCC-CHA-IER        #x4401701C)
(defconst PMA-DUSCC-CHB-CCR        #x4401702F) ; Ch.B Command Register (0x02=TX en, 0x42=RX en)
(defconst PMA-DUSCC-CHB-TXFIFO     #x44017030) ; Ch.B TXFIFO (raw ASCII RS-232)
(defconst PMA-DUSCC-CHB-RXFIFO     #x44017134) ; Ch.B RXFIFO (read via io-read)
(defconst PMA-DUSCC-GSR            #x4401711B) ; General Status Reg (<0>=RXRDY_A, <4>=RXRDY_B, read via io-read)

;;; AM9517 DMA controller: write reg = base + reg, read reg = base + #x100 + reg (through io-read)
(defconst PMA-DMAC-CH0-ADDR        #x44017200) ; channel 0 address, low byte then high
(defconst PMA-DMAC-CH0-COUNT       #x44017201) ; channel 0 count, low byte then high
(defconst PMA-DMAC-COMMAND         #x44017208)
(defconst PMA-DMAC-MASK            #x4401720A) ; <1:0> channel, <2> masked
(defconst PMA-DMAC-MODE            #x4401720B)
(defconst PMA-DMAC-CLEAR-FF        #x4401720C) ; next address/count byte is the low one
(defconst PMA-DMAC-MASTER-CLEAR    #x4401720D)
(defconst PMA-DMAC-CH0-ADDR-RD     #x44017300)
(defconst PMA-CONSOLE-RING         #x40004000) ; buffer memory where DMA channel 0 puts console bytes (bank 1, address 0)
(defconst CONSOLE-RING-BYTES       #x400)

;;; 1bpp Monochrome Framebuffer (2048x1024 in memory = 64 KW, 64 words/row, LSB = leftmost px;
;;; the 80 MHz monitor shows 1152x880 of it) and the Signetics SCN2674 AVDC
(defconst PMA-VRAM-BASE            #x48000000)
(defconst VRAM-WORDS               #x10000)
(defconst PMA-VIDEO-CTRL           #x4402C000) ; <1> runs the sync, <0> inverts (0x02: a 1 bit is black)
(defconst PMA-VIDEO-SYNC-IR        #x4402D000) ; SCN2674 initialization registers, IR0 first
(defconst PMA-VIDEO-SYNC-CMD       #x4402D001) ; SCN2674 command register (0 master reset, #x29 display on)

;;; WD33C93A SCSI Controller & 32 KiB IO0 SRAM DMA Ring
(defconst PMA-SCSI-SRAM-BASE       #x40005000) ; 8,192 words = 32 KiB DMA ring
(defconst PMA-SCSI-CTRL            #x44015000) ; <0>=INHIBIT_RESET, <3>=BUS_RST, <6>=TX, <7>=DMA_DIS
(defconst PMA-WD-WR-BASE           #x44017800) ; WD33C93A register write window (+reg 0x00..0x19)
(defconst PMA-WD-RD-BASE           #x44017900) ; WD33C93A register read window  (+reg 0x00..0x1F)
(defconst PMA-WD-OWN-ID            #x44017800) ; own ID <2:0>, clock divisor <7:6>, read by the Reset command
(defconst PMA-WD-CONTROL           #x44017801) ; WD_REG_CONTROL (0x80 = DMA mode)
(defconst PMA-WD-TIMEOUT           #x44017802) ; WD_REG_TIMEOUT
(defconst PMA-WD-CDB0              #x44017803) ; WD_REG_CDB[0..11]
(defconst PMA-WD-TARGET-LUN        #x4401780F) ; W: LUN, R (0x4401790F): SCSI Status byte
(defconst PMA-WD-TARGET-LUN-RD     #x4401790F)
(defconst PMA-WD-CMD-PHASE         #x44017810) ; WD_REG_CMD_PHASE
(defconst PMA-WD-XFER-HI           #x44017812) ; XFER_CNT[2] (MSB)
(defconst PMA-WD-XFER-MID          #x44017813) ; XFER_CNT[1]
(defconst PMA-WD-XFER-LO           #x44017814) ; XFER_CNT[0] (LSB)
(defconst PMA-WD-DEST-ID           #x44017815) ; Target ID <2:0>
(defconst PMA-WD-SOURCE-ID         #x44017816) ; <7> enables reselection
(defconst PMA-WD-STATUS            #x44017917) ; Interrupt Status (read clears INT)
(defconst PMA-WD-COMMAND           #x44017818) ; Command reg (0x09 = SELECT_NO_ATN_AND_XFER)
(defconst PMA-WD-AUX-STATUS        #x4401791F) ; Aux Status (0x80 = INT)
(defconst PMA-SCSI-START-WRAP      #x4401A000) ; (wrap_seg<<3)|start_seg = (7<<3)|5 = 0x3D
(defconst PMA-SCSI-DMA-COUNTER     #x4401B800) ; DMA word offset within segment

;;; National DP8466 ESDI Disk Controller & 64 KiB IO0 SRAM DMA Ring
(defconst PMA-ESDI-SRAM-BASE       #x40000000) ; 16,384 words = 64 KiB DMA ring (seg 0..3)
(defconst PMA-ESDI-CABLE-STATUS    #x44014000) ; RO: Ext<15:10>, Int<9:8,3:0> (ack,status,idx,attn,sec,rdy)
(defconst PMA-ESDI-CTRL            #x44015800) ; <7>=DMA_TX, <6>=CLR_TRIG, <5>=CLR_OVR, <4>=EN_HD, <3>=RST_8466_N, <2>=CLR_8466_IRQ
(defconst PMA-ESDI-INT-RESP        #x44016800) ; R:<9:6>=drive-sel resp, <5:2>=cmd-complete; W: clear cable IRQ
(defconst PMA-ESDI-START-WRAP      #x44018000) ; (wrap_seg<<3)|start_seg = (4<<3)|0 = 0x20
(defconst PMA-ESDI-OVERRUN         #x44018800) ; DMA overrun pointer
(defconst PMA-ESDI-TRIGGER         #x44019000) ; DMA trigger pointer
(defconst PMA-ESDI-DMA-COUNTER     #x44019800) ; R: 15-bit (start<<12)|cnt<11:0>, W: cnt<11:0>
(defconst PMA-DP8466-BASE          #x44020000) ; National DP8466 64-byte register window (+0x00..+0x3F)
(defconst PMA-ESDI-IFACE-CTRL      #x44028000) ; <15:14>=cable_en, <13>=REQ, <12>=CMD_DATA, <11>=int_xfer, <10:8>=drv_sel
(defconst PMA-ESDI-HEAD-SELECT     #x44030000) ; <3:0>=head select

;;; Boot Data Area (sysdf1 BOOT-DATA-AREA), 46 words into the Boot Spy Block set aside by
;;; the Boot ROM and named in *BOOT-SPY-BLOCK-ADDRESS* (0xFFFE0007). Located in the top 256
;;; words under FEP overlays (0xF8000F00..0xF8000FFF) above the boot stack, so Genera world
;;; loads into 0xF8040000+ do not overwrite BOOT-FEP-KERNEL-DPN or BOOT-DEVICE-PROM-VERSION.
(defconst VMA-BOOT-SPY-BLOCK           #xF8000F00)
(defconst VMA-BOOT-SPY-CMD             #xF8000F2E)
(defconst VMA-BOOT-SPY-STATUS          #xF8000F2F)
(defconst VMA-BOOT-CRASH-ACTION        #xF8000F30)
(defconst VMA-BOOT-CRASH-TYPE          #xF8000F31)
(defconst VMA-BOOT-CRASH-PC            #xF8000F32)
(defconst VMA-BOOT-CRASH-VMA           #xF8000F33)
(defconst VMA-BOOT-CRASH-VECTOR        #xF8000F34)
(defconst VMA-BOOT-FEP-KERNEL-DPN      #xF8000F35) ; (unit << 27) | dpn
(defconst VMA-BOOT-DEVICE-PROM-VERSION #xF8000F36) ; owned by Boot ROM; do not overwrite
(defconst VMA-BOOT-COLOR-STARTUP-DPN   #xF8000F37)
(defconst VMA-BOOT-CONSOLE-TYPE        #xF8000F38)
(defconst VMA-FCA-BASE                 #xF8041000) ; FEP-COMMUNICATION-AREA
(defconst VMA-FCA-VERSION              #xF8041000) ; FEP-VERSION-NUMBER
(defconst VMA-FCA-FEP-STARTUP          #xF8041002) ; (FUNCTION FEP-STARTUP)
(defconst VMA-NIL                      #xF8041200)

;;; PROM Private Scratch RAM (Zone 31, disjoint from stack 0xF8000100, PROM 0xF8007162..0xF8009FFF, IFEP 0xF800C000+)
(defconst VMA-G-TARGET             #xF800A000) ; Active SCSI target (0 or 4)
(defconst VMA-G-BLKSIZE            #xF800A001) ; Sector size (1280 or 2048)
(defconst VMA-G-BOOT-UNIT          #xF800A002) ; 7 (FEP7:) or 11 (CART11:)
(defconst VMA-G-FEP-DPN            #xF800A003) ; Boot kernel DPN or CD LBA
(defconst VMA-G-CD-LBA             #xF800A004) ; Current CD-ROM stream LBA
(defconst VMA-G-CD-POS             #xF800A005) ; Current byte offset (0..2047) in CD sector buf
(defconst VMA-G-CD-VALID           #xF800A006) ; 1 if CD sector buffer holds VMA-G-CD-LBA
(defconst VMA-G-FEP-CKSUM          #xF800A007) ; Running ones-complement checksum
(defconst VMA-G-EXT-COUNT          #xF800A008) ; Flattened disk extent count
(defconst VMA-G-EXT-IDX            #xF800A009) ; Current disk extent index
(defconst VMA-G-EXT-OFF            #xF800A00A) ; Page offset within current extent
(defconst VMA-G-IS-CDROM           #xF800A00B) ; 0=disk stream, 1=CD-ROM stream
(defconst VMA-G-FORCE-BOOT         #xF800A00C) ; 0=auto, 1=disk, 2=cdrom
(defconst VMA-G-SCRATCH0           #xF800A00D) ; General scratch
(defconst VMA-G-SCRATCH1           #xF800A00E) ; General scratch
(defconst VMA-G-FB-COL             #xF800A010) ; 1bpp framebuffer text cursor column (0..119)
(defconst VMA-G-FB-ROW             #xF800A011) ; 1bpp framebuffer text cursor row (0..55)
(defconst VMA-G-SLB-STATE          #xF800A012) ; DUSCC Ch.A SLB packet parser state (1 = await keycode)
(defconst VMA-G-DEFAULT-TID        #xF800A013) ; Preferred default boot SCSI target (0..6 or 255)
(defconst VMA-G-ELIGIBLE-CNT       #xF800A014) ; Number of eligible boot devices discovered (ESDI+SCSI)
(defconst VMA-G-KBD-RDPTR          #xF800A015) ; Next byte to read from AM9517 Ch.0 console ring (0..#x3FF)
(defconst VMA-G-ACTIVE-BUS         #xF800A016) ; Active boot bus: 0=SCSI (units 7..13), 1=ESDI (units 0..6)
(defconst VMA-G-ESDI-PORT          #xF800A017) ; Last probed ESDI radial port (0..3; cable = port>>1)
(defconst VMA-G-ESDI-CYLS          #xF800A018) ; Last probed ESDI cylinders
(defconst VMA-G-ESDI-HEADS         #xF800A019) ; Last probed ESDI heads
(defconst VMA-G-ESDI-SPT           #xF800A01A) ; Last probed ESDI sectors/track
(defconst VMA-G-ESDI-TOTAL         #xF800A01B) ; Last probed ESDI total 1280B blocks
(defconst VMA-G-DEFAULT-DEV        #xF800A01C) ; Preferred default boot unit (0..6=ESDI, 7..13=SCSI, 255=none)
(defconst VMA-G-SCRATCH2           #xF800A01D) ; General scratch
(defconst VMA-SCSI-SCAN-TBL        #xF800A040) ; 7 targets x 4 words (kind, boot_loc, total_blocks, blksize)
(defconst VMA-ESDI-SCAN-TBL        #xF800A060) ; 7 drives (id 1..7) x 8 words (kind, boot_loc, total_blks, cyls, heads, spt, port, flags)

;;; Scratch Buffers in Zone 31 RAM
(defconst VMA-CD-SECTOR-BUF        #xF800A100) ; 512 words = 2,048 bytes (CD-ROM sector)
(defconst VMA-RAW-PAGE-BUF         #xF800A400) ; 320 words = 1,280 bytes (raw FEP/LABL/FEPF page)
(defconst VMA-FEP-PAGE0-BUF        #xF800A600) ; 256 words (unpacked 40-bit .fep Page 0)
(defconst VMA-EXTENT-TBL           #xF800A800) ; Up to 512 (dpn, npages) pairs = 1024 words
