;;;; SPDX-License-Identifier: MIT
;;;; boot-prom.lisp — Clean-Room Open-Source XL1200 SCSI & ISO-9660 CD-ROM Boot PROM
;;;;
;;;; Assembles via tools/ivasm/ into a standard checksummed IFEP prom container
;;;; (custom-rom.dump + split 64 KiB Low 115988 / High 115989 EPROMs).
;;;; Executed unmodified by emu/src/loader.c on genuine Ivory Rev 4/4A & Merlin-II hardware.

(module :arch :ivory-rev4
        :format :ifep-prom
        :entry boot-entry
        :meta (:prom-version "J"
               :header-words (#x00000001 #x01F80410 #x4A000000 #x08000001 #x00000053))

  (section :vma #xF8007162 :name :code
    (:include "hw-defs.lisp")
    (:include "entry.lisp")
    (:include "console.lisp")
    (:include "scsi-wd33c93a.lisp")
    (:include "fep-loader.lisp")
    (:include "fepfs-boot.lisp")
    (:include "iso9660-boot.lisp")
    (:include "boot-main.lisp")
    (:include "font8x8.lisp")))
