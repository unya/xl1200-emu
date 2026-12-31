;;; -*- Mode: LISP; Syntax: ANSI-Common-Lisp; Package: IVASM; Base: 10 -*-
;;;
;;; SPDX-License-Identifier: MIT
;;;
;;; genera-helper.lisp — Symbolics Genera 8.3 & OpenGenera 2.0 (Genera 8.5 / VLM)
;;; Command Processor integration and live FrameThrower microcode loader/disassembler.
;;;
;;; Loaded automatically on #+genera by src/load.lisp and defsystem.lisp.
;;; Safe to load even in Genera worlds without the Color/FrameThrower system
;;; loaded (FT: symbols are resolved dynamically at call time).

(in-package "IVASM")

;;; ---------------------------------------------------------------------------
;;; Dynamic FT: Package Bridge (Works With or Without FrameThrower Loaded)
;;; ---------------------------------------------------------------------------

(defun %ft-sym (name)
  (let ((pkg (find-package "FT")))
    (unless pkg
      (error "Symbolics FrameThrower (FT:) package is not loaded in this world."))
    (or (find-symbol name pkg)
        (error "Symbol FT:~A not found." name))))

(defun %ft-default-framebuffer (framebuffer)
  (or framebuffer
      (let ((sym (find-symbol "*FRAMEBUFFER*" (find-package "FT"))))
        (when (and sym (boundp sym))
          (symbol-value sym)))
      (error "No FrameThrower framebuffer supplied and FT:*FRAMEBUFFER* is unbound.")))

(defun %ft-select-photons (fb boards)
  "Return list of Photon board objects from framebuffer FB matching BOARDS (:all or index list)."
  (let* ((photons-fn (%ft-sym "PHOTONS"))
         (all (funcall photons-fn fb)))
    (cond
      ((or (null boards) (eq boards :all)) all)
      ((integerp boards) (list (nth boards all)))
      ((listp boards) (loop for idx in boards collect (nth idx all)))
      (t (error "Invalid :boards spec ~S (expected :all, integer, or list)" boards)))))

;;; ---------------------------------------------------------------------------
;;; Live FrameThrower Microcode Loaders & Disassemblers
;;; ---------------------------------------------------------------------------

(defun load-asq-into-photon (forms &key framebuffer (boards :all) (base-pc 0) (start-p nil))
  "Assemble 56-bit Photon ASQ S-expression FORMS and write them directly into
live FrameThrower Photon board(s) MICROCODE-BANK-0 and MICROCODE-BANK-1.
If START-P is true, pulses ASQ-RESET_N and sets MAIN-CONTROL.RUN=1."
  (multiple-value-bind (bank0 bank1 loaded symtab)
      (ivasm.framethrower:assemble-asq-forms forms :base-pc base-pc)
    (let* ((fb      (%ft-default-framebuffer framebuffer))
           (photons (%ft-select-photons fb boards))
           (wr-reg  (%ft-sym "WRITE-REGISTER"))
           (rd-reg  (%ft-sym "READ-REGISTER"))
           (mc-sym  (%ft-sym "MAIN-CONTROL"))
           (b0-sym  (%ft-sym "MICROCODE-BANK-0"))
           (b1-sym  (%ft-sym "MICROCODE-BANK-1"))
           (count   0))
      (dolist (p photons)
        (let ((mc (funcall rd-reg p mc-sym)))
          ;; Halt ASQ while loading microcode RAM
          (funcall wr-reg p mc-sym (logand mc (lognot (ash 1 18))))
          (loop for a from 0 below 32768
                when (aref loaded a)
                do (funcall wr-reg p b0-sym (aref bank0 a) a)
                   (funcall wr-reg p b1-sym (aref bank1 a) a)
                   (when (eq p (first photons)) (incf count)))
          (when start-p
            ;; Pulse ASQ-RESET_N (bit 2) low -> high, then RUN (bit 18) = 1
            (funcall wr-reg p mc-sym (logand mc (lognot (logior (ash 1 2) (ash 1 18)))))
            (funcall wr-reg p mc-sym (logior (logand mc (lognot (ash 1 18))) (ash 1 2)))
            (funcall wr-reg p mc-sym (logior mc (ash 1 2) (ash 1 18))))))
      (values count symtab))))

(defun load-fpu-into-photon (forms &key framebuffer (boards :all) (base-addr 0) (run-p nil))
  "Assemble 32-bit TI TMS34082 FPU S-expression FORMS and write them directly
into live Photon board(s) SCRATCHPAD-MEMORY starting at BASE-ADDR.
If RUN-P is true, releases FPU-CONTROL.FPU-RESET (bit 20 = 0)."
  (multiple-value-bind (words symtab)
      (ivasm.framethrower:assemble-tms34082-forms forms :base-addr base-addr)
    (let* ((fb       (%ft-default-framebuffer framebuffer))
           (photons  (%ft-select-photons fb boards))
           (wr-reg   (%ft-sym "WRITE-REGISTER"))
           (fpu-sym  (%ft-sym "FPU-CONTROL"))
           (spad-sym (%ft-sym "SCRATCHPAD-MEMORY"))
           (n        (length words)))
      (dolist (p photons)
        ;; Hold TMS34082 in reset (bit 20 = 1) while loading Scratchpad
        (funcall wr-reg p fpu-sym (ash 1 20))
        (dotimes (i n)
          (funcall wr-reg p spad-sym (aref words i) (+ base-addr i)))
        (when run-p
          (funcall wr-reg p fpu-sym 0)))
      (values n symtab))))

(defun disasm-photon-range (start count &key framebuffer (board 0) (stream *standard-output*))
  "Read COUNT live 56-bit ASQ microcode words starting at START from Photon BOARD
and print formatted disassembly to STREAM."
  (let* ((fb     (%ft-default-framebuffer framebuffer))
         (p      (first (%ft-select-photons fb (list board))))
         (rd-reg (%ft-sym "READ-REGISTER"))
         (b0-sym (%ft-sym "MICROCODE-BANK-0"))
         (b1-sym (%ft-sym "MICROCODE-BANK-1")))
    (dotimes (i count)
      (let* ((pc (+ start i))
             (w0 (funcall rd-reg p b0-sym pc))
             (w1 (funcall rd-reg p b1-sym pc)))
        (multiple-value-bind (line ok)
            (ivasm.framethrower:format-asq-instruction w0 w1 pc)
          (declare (ignore ok))
          (write-line line stream))))
    (values)))

(export '(load-asq-into-photon
          load-fpu-into-photon
          disasm-photon-range)
        (find-package '#:ivasm))

;;; ---------------------------------------------------------------------------
;;; Genera Command Processor Commands (CP:DEFINE-COMMAND)
;;; ---------------------------------------------------------------------------

#+genera
(progn
  (cp:define-command (com-ivasm-inspect :name "Inspect Ivory Binary"
                                        :command-table "User")
      ((pathname 'scl:pathname :prompt "binary pathname"))
    "Inspect an Ivory/OpenGenera/FrameThrower binary container (.ibin, .vbin, .vlod, .ilod, .flod, .dump, .sync)."
    (let ((octets (ivasm.compat:read-file-octets pathname)))
      (ivasm:inspect-container octets :stream *standard-output*))
    (values))

  (cp:define-command (com-ivasm-unbin :name "Unbin IBIN File"
                                      :command-table "User")
      ((pathname 'scl:pathname :prompt "IBIN pathname")
       &key
       (summary 'scl:boolean :default nil :documentation "Show fast table of contents only.")
       (forms   'scl:boolean :default nil :documentation "Show reconstructed Lisp forms.")
       (fn      '((scl:null-or-type scl:string)) :default nil :documentation "Filter functions by substring/glob."))
    "Disassemble or summarize a Genera .ibin / .vbin / .sync FASL file via ivasm."
    (let ((octets (ivasm.compat:read-file-octets pathname)))
      (ivasm:unbin-container octets
                             :stream *standard-output*
                             :mode (cond (summary :summary)
                                         (forms   :forms)
                                         (t       :raw))
                             :fn-filter (when fn (list fn))))
    (values))

  (cp:define-command (com-ivasm-assemble-asq :name "Assemble ASQ Microcode"
                                             :command-table "User")
      ((pathname 'scl:pathname :prompt "ASQ source pathname")
       &key
       (load-into-photon 'scl:boolean :default nil
                         :documentation "Load assembled 56-bit words directly into FT:*FRAMEBUFFER*."))
    "Assemble a 56-bit Photon ASQ microcode source file and print its disassembly."
    (let ((forms nil))
      (with-open-file (in pathname :direction :input)
        (let ((*package* (find-package '#:ivasm.framethrower)))
          (loop for f = (read in nil :eof)
                until (eq f :eof)
                do (push f forms))))
      (setf forms (nreverse forms))
      (if load-into-photon
          (multiple-value-bind (n symtab) (load-asq-into-photon forms)
            (declare (ignore symtab))
            (format t "~&Loaded ~D 56-bit ASQ words into FT:*FRAMEBUFFER*.~%" n))
          (multiple-value-bind (b0 b1 loaded symtab)
              (ivasm.framethrower:assemble-asq-forms forms)
            (declare (ignore symtab))
            (loop for a from 0 below 32768
                  when (aref loaded a)
                  do (multiple-value-bind (line ok)
                         (ivasm.framethrower:format-asq-instruction (aref b0 a) (aref b1 a) a)
                       (declare (ignore ok))
                       (write-line line))))))
    (values)))
