---
title: "Overview"
heroTitle: "Symbolics XL1200 Lisp Machine Emulator"
paneTitle: "XL1200 Hardware Emulator"
paneMeta: "C11 · Ivory Rev 4A · Merlin-II (XL1200) board"
heroImage: "assets/screenshots/genera-desktop.png"
heroImageAlt: "Symbolics Genera 8.3 Lisp Listener running in ivory-xl1200"
heroCaption: "Unmodified Genera 8.3 running on emulated XL1200 Merlin-II hardware (1084×840 trimmed console + passive LED bezel)."
---

A register-level emulator for the Symbolics XL1200 workstation and its
40-bit tagged Ivory Rev 4/4A VLSI processor, written in C11. It boots unmodified
Symbolics IFEP kernels and Genera 8.3 using either the included clean-room
open-source Boot PROM (`prom/`) or optional physical Boot PROM dumps
(`115988` + `115989` or combined `rom.dump`).

> [!IMPORTANT]
> **No Symbolics Binaries Distributed** — This project ships emulator code,
> an open-source clean-room Boot PROM (`prom/`), and documentation only.
> Original Boot PROM dumps are **not** required: build the clean-room Boot PROM
> (`make -C prom`) to boot directly from a user-supplied Genera 8.3 distribution
> CD-ROM (not OpenGenera) or FEPFS disk image. Physical `115988` + `115989`
> dumps remain supported if you prefer to run the stock Symbolics Device PROM.

