---
title: "Release v0.12.3: FrameThrower AVP & Live Video Capture, ivasm on Genera, B&W Overscan Fix, and Document Examiner Tools"
date: 2026-12-18T23:45:00+01:00
commit: "8379618d32424cc0e1c05f06fc75ef62b2a7ddc3"
summary: "Closes out the 0.12 FrameThrower series with default 56-bit ASQ LLE, all three AVP video boards, live SDL3 camera & TCP Y4M video I/O, native Genera 8.3 ivasm microcode authoring, exact 1024x846 B&W overscan trimming, and two new Symbolics Document Examiner (.sab) companion tools."
heroImage: "assets/news/v0-12-3-framethrower-hero.jpg"
heroImageAlt: "Illustration of an extended Symbolics XL1200 with ribbon VME extenders feeding an external 9U card cage full of FrameThrower and AVP boards driving 1080p HD output next to a Symbolics B&W Console, while Conrad Barski's Lisp Alien wonders whether to be terrified or impressed"
heroCaption: "Emulated XL1200 VME expansion: 4-board Photon Rev 2 FrameThrower + 3 AVP boards driving 1080p HD output alongside the B&W Console (Lisp Alien inspired by Conrad Barski)."
---

**`v0.12.3`** wraps up the `0.12` FrameThrower release series and ships two new Common Lisp companion tools for reading and converting Symbolics Document Examiner (`.sab`) documentation libraries outside Genera.

<figure style="margin: 1.5rem 0;">
  <video controls muted loop playsinline preload="metadata" poster="../../assets/screenshots/framethrower-avp-framegrab.png" style="width:100%;display:block;border:1px solid #333944;background:#111318;">
    <source src="../../assets/screenshots/framethrower-avp-live-capture.mp4" type="video/mp4">
  </video>
  <figcaption><strong>Dual-Monitor Live AVP/DVC Capture</strong> — Genera 8.1.1 running continuous <code>FT::%FRAMEGRAB</code> on <code>240m-1920-1035-sync</code> while receiving a live TCP Y4M video stream through 4-board Photon Rev 2 LLE.</figcaption>
</figure>

## FrameThrower Hardware Completion & Live Video I/O

- **LLE by default & Rev 2 `170 MHz` Bt461 RAMDAC**: `--framethrower-mode auto` now runs the 56-bit ASQ Low-Level Emulation (LLE) engine directly, with legacy 41-opcode HLE retained as an opt-in `--framethrower-mode hle` fallback. Photon Rev 2 boards present the higher speed-grade 170 MHz Bt461 RAMDAC IDs, and physical-hardware-safe `1920×1080p` and `1920×1200p` sync programs are included alongside interlaced BIT field weaving and fused AVX2 zero-copy scanout.
- **All three AVP boards & DVC framegrabber**: `NTSC/PAL-AVP` (slot 4), `601-AVP` (slot 5, with banked `601-LUT`/`RGB-LUT` and `STATIC-K`→`RETURNED-K`), and `UNIVERSAL-AVP` (slot 6) are all emulated with live AMD `Am2910A` sync sequencers, `RGB-to-601` DVC loopback, DP context-3 plane-masked and interlaced field capture, `AVP0` v2 snapshots, and synchronized 4-board per-scanline `EXT2` framegrabbing. On Genera 8.1.1 (`FrameThrower 10.52`), `(ft:probe-system-slots 8)` discovers all 7 boards and `Run AVP Diagnostics VME-ACCESS` passes 100%.
- **Live video input & output**: Feed live video directly into the AVP/DVC pipeline from a host webcam (`--framethrower-video-in camera[:<idx>]`, selectable in `Machine Setup`), a live TCP Y4M stream (`tcp-listen:<[addr:]port>`), a `.y4m`/`.ppm` file, or built-in SMPTE color bars — and stream FrameThrower output out via `--framethrower-video-out tcp-connect:<[addr:]port>|<file.y4m>` in both GUI and headless runs.

![Dual-monitor 3D Gouraud render on 4-board FrameThrower LLE](../../assets/screenshots/framethrower-3d-gouraud.png)

## `ivasm` FrameThrower Microcode Authoring & Native Genera 8.3 Port

`tools/ivasm/` now assembles and disassembles all three FrameThrower microcode architectures — 56-bit Photon ASQ (`XL-8136`/`XL-8137` + Bank 1), TI `TMS34082` FPU, and AMD `Am2910A` AVP sync sequencers (`ivasm asm-asq` / `disasm-asq`) — and runs natively inside **Symbolics Genera 8.3** via an SCT `defsystem` and `CP:DEFINE-COMMAND` live Photon microcode loaders while remaining portable across SBCL, ECL, and CLISP.

## Exact B&W Console Overscan Trim (`1024×846`)

Both FEP and Genera (`tv:main-screen :inside-edges (61 18 1085 816)` plus `tv:who-line-screen` on rows `816..863`) draw inside the exact `1024×846` rectangle at `(61, 18)` within the `1152×880` SCN2674 raster. The default `--overscan trim` viewport now matches `(61, 18, 1024, 846)` (`1024×874` with the 28 px XL1200 LED bezel), preserving the full top Genera window frame and the bottom who-line while removing all overscan borders.

## New Companion Tools: `ivory-doc-convert` & `ivory-doc-examiner`

Two standalone Common Lisp tools were added under `tools/` for working with Symbolics Document Examiner (`.sab`) compiled documentation libraries:

- **[`tools/doc-convert/`](https://github.com/unya/xl1200-emu/tree/master/tools/doc-convert)** (`ivory-doc-convert`): Zero-dependency portable ANSI Common Lisp CLI (SBCL, ECL, CLISP) that converts single `.sab` files, individual topics, or full Genera documentation trees to GitHub-Flavored Markdown, Org-mode, and searchable PDF (including outline bookmarks, internal cross-reference links, and borderless/tabbed `VERBATIM`/`DISPLAY` tables).
- **[`tools/doc-examiner/`](https://github.com/unya/xl1200-emu/tree/master/tools/doc-examiner)** (`ivory-doc-examiner`): A live McCLIM 6-pane Symbolics Document Examiner desktop viewer backed by `ivory-doc-convert`, featuring sub-0.3 s lazy `.sab` library loading, a decoupled `clim-styles` registry (`:bow`, `:wob`, `:paper`, `:amber`), Symbolics binary-graphics rendering, continuous book scrolling, hierarchical TOC & right-click context menus, a reverse-video pointer-documentation bar, and a Genera-style who-line status bar.
