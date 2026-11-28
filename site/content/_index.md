---
title: "Overview"
heroTitle: "Symbolics XL1200 Lisp Machine Emulator"
paneTitle: "XL1200 Hardware Emulator"
paneMeta: "Clean-Room C11 · Ivory Rev 4/4A · Merlin-II"
heroImage: "assets/screenshots/genera-desktop.png"
heroImageAlt: "Symbolics Genera 8.3 Lisp Listener running in ivory-xl1200"
heroCaption: "Unmodified Genera 8.3 running on emulated XL1200 Merlin-II hardware (1084×840 trimmed console + passive LED bezel)."
---

A clean-room, register-level emulator for the Symbolics XL1200 workstation and its
40-bit tagged Ivory Rev 4/4A VLSI processor, written in C11. It boots unmodified
Symbolics firmware starting from the physical Boot PROM (`115988` + `115989` or
combined `rom.dump`) through Genera 8.3.

> [!IMPORTANT]
> **No Symbolics Binaries Distributed** — This project ships emulator code and
> documentation only. You must supply your own Boot PROM dumps, disk images, and
> Genera distribution media.
