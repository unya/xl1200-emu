;;;; SPDX-License-Identifier: MIT
;;;; boot-prom.lisp — Clean-Room Open-Source XL1200 ESDI, SCSI & ISO-9660 CD-ROM Boot PROM v1.2
;;;;
;;;; Assembles via tools/ivasm/ into a standard checksummed IFEP prom container
;;;; (custom-rom.dump + split 64 KiB Low 115988 / High 115989 EPROMs).
;;;; Executed unmodified by emu/src/loader.c on genuine Ivory Rev 4/4A & Merlin-II hardware.

(module :arch :ivory-rev4
        :format :ifep-prom
        :entry boot-entry
        :meta (:prom-version 330
               :header-tail (#x00 #x10 #x04 #xF8 #x01 #x00 #x00 #x00
                             #x4A #x01 #x00 #x00 #x08 #x53 #x00 #x00 #x00))

  (section :vma #xF8007162 :name :code
    (:include "hw-defs.lisp")
    (:include "entry.lisp")
    (:include "console.lisp")
    (:include "scsi-wd33c93a.lisp")
    (:include "esdi-dp8466.lisp")
    (:include "fep-loader.lisp")
    (:include "fepfs-boot.lisp")
    (:include "fepfs-format.lisp")
    (:include "iso9660-boot.lisp")
    (:include "boot-main.lisp")
    (:include "font8x8.lisp")))
