;;;; SPDX-License-Identifier: MIT
;;;; hw-defs.lisp — Verified Merlin-II XL1200 PMA Map, WD33C93A SCSI, SCN68562 DUSCC & Scratch RAM

;;; =========================================================================
;;; Merlin-II C-Bus Core & Motherboard Peripherals (DTP-PHYSICAL-ADDRESS)
;;; =========================================================================
(defconst PMA-LED-REG              #x0A000000) ; 8-bit diagnostic LEDs
(defconst PMA-CACHE-CTRL           #x0A000004) ; Cache Control (<1:0>: 2 = enabled)
(defconst PMA-VME-TIMEOUT          #x0A000008) ; ECO / VME Timeout
(defconst PMA-IRQ-CTRL             #x0A00000C) ; R: pending IRQs, W: enable mask

;;; Signetics SCN68562 DUSCC Serial Controller (NOT Z8530)
(defconst PMA-SERIAL-CTRL          #x44014800) ; %merlin-serial-control-register
(defconst PMA-DUSCC-WR-BASE        #x44017000) ; Write reg = base + (reg & 0x3F)
(defconst PMA-DUSCC-RD-BASE        #x44017100) ; Read reg  = base + (reg & 0x3F)
(defconst PMA-DUSCC-CHA-CCR        #x4401700F) ; Ch.A Command Register (0x42=RX en for SLB keyboard)
(defconst PMA-DUSCC-CHA-RXFIFO     #x44017114) ; Ch.A RXFIFO (XL1200 SLB keyboard wire packets)
(defconst PMA-DUSCC-CHB-CCR        #x4401702F) ; Ch.B Command Register (0x02=TX en, 0x42=RX en)
(defconst PMA-DUSCC-CHB-TXFIFO     #x44017030) ; Ch.B TXFIFO (raw ASCII RS-232)
(defconst PMA-DUSCC-CHB-RXFIFO     #x44017134) ; Ch.B RXFIFO
(defconst PMA-DUSCC-GSR            #x4401711B) ; General Status Reg (<0>=RXRDY_A, <4>=RXRDY_B)

;;; 1bpp Monochrome Framebuffer (1152x896, stride 64 words/row, LSB = leftmost px)
(defconst PMA-VRAM-BASE            #x48000000)
(defconst PMA-VIDEO-CTRL           #x4402C000) ; <1>=enable (0x02 = enabled, BOW)

;;; WD33C93A SCSI Controller & 32 KiB IO0 SRAM DMA Ring
(defconst PMA-SCSI-SRAM-BASE       #x40005000) ; 8,192 words = 32 KiB DMA ring
(defconst PMA-SCSI-CTRL            #x44015000) ; <0>=INHIBIT_RESET, <3>=BUS_RST, <6>=TX, <7>=DMA_DIS
(defconst PMA-WD-WR-BASE           #x44017800) ; WD33C93A register write window (+reg 0x00..0x19)
(defconst PMA-WD-RD-BASE           #x44017900) ; WD33C93A register read window  (+reg 0x00..0x1F)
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
(defconst PMA-WD-STATUS            #x44017917) ; Interrupt Status (read clears INT)
(defconst PMA-WD-COMMAND           #x44017818) ; Command reg (0x09 = SELECT_NO_ATN_AND_XFER)
(defconst PMA-WD-AUX-STATUS        #x4401791F) ; Aux Status (0x80 = INT)
(defconst PMA-SCSI-START-WRAP      #x4401A000) ; (wrap_seg<<3)|start_seg = (7<<3)|5 = 0x3D
(defconst PMA-SCSI-DMA-COUNTER     #x4401B800) ; DMA word offset within segment

;;; Wired Boot Comm Area (0xFFFE0000..0xFFFE003F) & BOOT-DATA-AREA (0xF8040940)
(defconst VMA-BOOT-COMM-BASE       #xFFFE0000)
(defconst VMA-BOOT-SPY-CMD         #xF804096E)
(defconst VMA-BOOT-SPY-STATUS      #xF804096F)
(defconst VMA-BOOT-CRASH-ACTION    #xF8040970)
(defconst VMA-BOOT-FEP-KERNEL-DPN  #xF8040975) ; (unit << 27) | dpn
(defconst VMA-FCA-BASE             #xF8041000) ; FEP-COMMUNICATION-AREA
(defconst VMA-FCA-VERSION          #xF8041000) ; FEP-VERSION-NUMBER
(defconst VMA-FCA-FEP-STARTUP      #xF8041002) ; (FUNCTION FEP-STARTUP)
(defconst VMA-NIL                  #xF8041200)

;;; PROM Private Scratch RAM (Zone 31, disjoint from stack 0xF8000000, PROM 0xF8007162, IFEP 0xF800C000+)
(defconst VMA-G-TARGET             #xF8008000) ; Active SCSI target (0 or 4)
(defconst VMA-G-BLKSIZE            #xF8008001) ; Sector size (1280 or 2048)
(defconst VMA-G-BOOT-UNIT          #xF8008002) ; 7 (FEP7:) or 11 (CART11:)
(defconst VMA-G-FEP-DPN            #xF8008003) ; Boot kernel DPN or CD LBA
(defconst VMA-G-CD-LBA             #xF8008004) ; Current CD-ROM stream LBA
(defconst VMA-G-CD-POS             #xF8008005) ; Current byte offset (0..2047) in CD sector buf
(defconst VMA-G-CD-VALID           #xF8008006) ; 1 if CD sector buffer holds VMA-G-CD-LBA
(defconst VMA-G-FEP-CKSUM          #xF8008007) ; Running ones-complement checksum
(defconst VMA-G-EXT-COUNT          #xF8008008) ; Flattened disk extent count
(defconst VMA-G-EXT-IDX            #xF8008009) ; Current disk extent index
(defconst VMA-G-EXT-OFF            #xF800800A) ; Page offset within current extent
(defconst VMA-G-IS-CDROM           #xF800800B) ; 0=disk stream, 1=CD-ROM stream
(defconst VMA-G-FORCE-BOOT         #xF800800C) ; 0=auto, 1=disk, 2=cdrom
(defconst VMA-G-SCRATCH0           #xF800800D) ; General scratch
(defconst VMA-G-SCRATCH1           #xF800800E) ; General scratch
(defconst VMA-G-FB-COL             #xF8008010) ; 1bpp framebuffer text cursor column (0..119)
(defconst VMA-G-FB-ROW             #xF8008011) ; 1bpp framebuffer text cursor row (0..55)
(defconst VMA-G-SLB-STATE          #xF8008012) ; DUSCC Ch.A SLB packet parser state (1 = await keycode)
(defconst VMA-G-DEFAULT-TID        #xF8008013) ; Preferred default boot SCSI target (0..6 or -1)
(defconst VMA-G-ELIGIBLE-CNT       #xF8008014) ; Number of eligible SCSI boot devices discovered
(defconst VMA-SCSI-SCAN-TBL        #xF8008040) ; 7 targets x 4 words (kind, boot_loc, blksize, flags)

;;; Scratch Buffers in Zone 31 RAM
(defconst VMA-CD-SECTOR-BUF        #xF8008100) ; 512 words = 2,048 bytes (CD-ROM sector)
(defconst VMA-RAW-PAGE-BUF         #xF8008400) ; 320 words = 1,280 bytes (raw FEP/LABL/FEPF page)
(defconst VMA-FEP-PAGE0-BUF        #xF8008600) ; 256 words (unpacked 40-bit .fep Page 0)
(defconst VMA-EXTENT-TBL           #xF8008800) ; Up to 512 (dpn, npages) pairs = 1024 words
