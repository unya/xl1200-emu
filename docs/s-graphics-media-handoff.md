# Symbolics S-Graphics / S-Products Install Media & Documentation Handoff

Research handoff cataloging verified findings, primary-source part numbers, surviving native media, and archival gaps for the **Symbolics Graphics Division (SGD)** software suite (**S-Graphics / S-Products**: S-Paint / PaintAmation, S-Geometry, S-Dynamics, S-Render, S-RenderMan, and S-Utilities).

> [!NOTE]
> **Local-Only Media Policy**: Original Symbolics CD-ROM trees, `.ilod` worlds, tape images, and third-party PDF manuals (`genera-original/`, `bitsavers/`, `macivory/`) are git-ignored local assets and are cited below by path for verification only.

---

## 1. Executive Summary

- **No standalone S-Graphics / S-Products CD-ROM is documented** in public archives or in Symbolics' official Genera 8.1 / 8.3 installation guides, and no standalone `P.N. 995xxx` tape or CD part numbers for S-Paint, S-Geometry, S-Dynamics, or S-Render are currently indexed publicly.
- **Genera 8.3 All-Platforms CD-ROM (`P.N. 995854`) contains the Color + S-Utilities layer only**: `8_3_color_dist.tape` and `color_from_genera_8_3.ilod` provide `Color`, `FrameThrower`, `S-Record`, `S-Compositor`, `S-Convert`, `S-Colorize`, `FFT`, `FFractals`, and `S-Utilities` docs, **not** the four core S-Products (`S-Paint`, `S-Geometry`, `S-Dynamics`, `S-Render`).
- **Surviving native Ivory executable suite**: No standalone SCT distribution tapes/CDs for S-Geometry, S-Dynamics, S-Render, or S-Paint/PaintAmation are known to be publicly preserved. The primary preserved native Ivory environment is the pre-loaded Genera 8.1.1 saved world **`animation-mac-6-2.ilod.1`** recovered from a physical MacIvory disk.
- **Verified SGD documentation numbering (`980xxx` series)**: Concordia/SAGE book registrations inside `genera-original/` confirm that SGD `:document-type 's-product` books used `980xxx` document numbers (`980366` for *The Color System*, `980371` for *S-Utilities*), distinct from core Genera 8.x `999xxx` manuals. Four earlier 1985–1988 SGD manuals are scanned on Internet Archive (`mepian` uploads).

---

## 2. Historical Distribution Timeline

Two primary-source constraints explain why standalone S-Graphics CD-ROMs do not appear alongside Genera 8.3 optical media:

1. **Tape-era shipping during SGD's Symbolics tenure**:
   - Symbolics introduced CD-ROM support in **Genera 8.1** (*"Changes to Enable CD-ROM Distribution"*, `Genera_8.1_Release_Notes.pdf`) and switched Ivory-based platforms to CD-ROM-only distribution in **Genera 8.3** (early 1993).
   - Throughout the 3600-family and early Ivory (XL400/XL1200, MacIvory) generations, SGD shipped licensed Color and S-Products packages on **magnetic cartridge tapes** (`QIC-11` on 3600-family, `QIC-100` on XL/MacIvory, plus 9-track and Exabyte 8mm tapes) in Symbolics Distribution Format.
   - Primary confirmation in `genera-original/sys.sct/color/doc/color-chx-appendix-a-ivory-color.sab.~33~` (*Loading Ivory Color System Tapes*):
     > *"The software is distributed on a cart tape in the normal distribution format. All normal distribution loading procedures apply. In addition to loading the color tape, be sure you also load all ECOs for Genera 7.4 Ivory... In addition to `SYS:COLOR;`, you need translation files for `GRAPHICS:**;` and `FFT:**;`. See the document 'Ivory Color System Installation Instructions'."*

2. **1992 divestiture to Nichimen Graphics Corporation**:
   - Before Genera 8.3 shipped on `P.N. 995854` in March 1993, SGD had already been sold to **Nichimen Graphics Corporation**.
   - Primary confirmation in `genera-original/notice.text.112` (dated Feb 3, 1993):
     > *"S-RECORD, Displacement Animation, FrameThrower, and PaintAmation are trademarks and S-DYNAMICS, S-GEOMETRY, S-PAINT, and S-RENDER are registered trademarks of Nichimen Graphics Corporation."*
   - Nichimen subsequently ported the Lisp codebase off Symbolics hardware onto Silicon Graphics (IRIX) and Windows NT (using Franz Allegro Common Lisp) as **N-World** (later **Mirai** and **Nendo** under Izware). Commercial CD-ROM distributions of that lineage shipped under the N-World / Mirai branding, not as Symbolics S-Graphics.

---

## 3. Verified Symbolics Media Part Numbers (`P.N. 995xxx`)

Symbolics assigned `995xxx` part numbers to physical software distribution media. The verified Genera 8.1 and 8.3 media manifest below is extracted directly from `bitsavers/software/genera_8/Genera_8.1_Software_Installation_Guide.pdf` (pp. 327–330) and the Genera 8.3 platform installation guides (`XL`, `MacIvory`, `3600`):

| Part Number | Media & Format | Title / Contents |
| :--- | :--- | :--- |
| **`P.N. 995854`** | 1× ISO-9660 CD-ROM | **Genera 8.3 Distribution Worlds, Sources, and Bundled Products (All Platforms)** — OS worlds, sources, fonts, docs, C/Fortran/Pascal, plus the licensed **Symbolics Color** layered product (`8_3_color_dist.tape`, `color_from_genera_8_3.ilod`). |
| `P.N. 995731` | 2× QIC-100 tape (IFS) | Genera 8.1 Distribution Worlds for XL Family and MacIvory (1/2, 2/2). |
| `P.N. 995732` | 2× QIC-11 tape (IFS) | Genera 8.1 Distribution Worlds for UX Family (1/2, 2/2). |
| `P.N. 995735` / `995736` | 2× QIC-11 or QIC-100 (Dist) | Genera 8.1 Sources (All Platforms). |
| `P.N. 995737`–`995741` | 5× Mac diskettes | Symbolics MacIvory v4.0 (Genera 8.1): Applications (`995737`), System (`995738`), Installer (`995739`), Development (`995740`), FEP (`995741`). |
| `P.N. 995742` | 2× Mac diskettes | Symantec AntiVirus for Macintosh (SAM) v3.0 (Genera 8.1 kit). |
| `P.N. 995743` | 1× QIC-11 tape (`extract_unbundled`) | Symbolics UX UNIX Software for SunOS 4.1, Genera 8.1. |
| `P.N. 995781` | 1× QIC-100 tape (IFS) | Symbolics Genera 8.1 CD-ROM XL Bootstrap Tape (Breath-of-Life IFEP kernel to enable CD-ROM install on XL). |
| `P.N. 995855` | 1× QIC-11 tape (IFS) | Genera 8.3 Distribution World for 3600-Family Machines (microcodes, 8.3 World, Netboot Core). |
| `P.N. 995856` | 2× QIC-11 tape (Dist) | Genera 8.3 Sources (All Platforms). |
| `P.N. 995857`–`995861` | 5× Mac diskettes | Symbolics MacIvory v4.2 (Genera 8.3): Installer (`995857`), System (`995858`), FEP (`995859`), Applications (`995860`), Development (`995861`). |

> [!NOTE]
> **Layered product tapes**: `Genera_8.1_Software_Installation_Guide.pdf` (p. 327) notes only: *"All tape sites will receive tapes for any layered products for which they are licensed."* Individual `995xxx` numbers for standalone licensed S-Products tapes (`S-Paint`, `S-Geometry`, `S-Dynamics`, `S-Render`) are not listed in the base Genera guides.

---

## 4. Exact SGD / Color Inventory on Genera 8.3 CD-ROM (`P.N. 995854`)

Inspection of `genera-original/distribution/8_3_color_dist.tape` (23,279,280 bytes, built March 10, 1993) and `genera-original/sys.sct/color/distribution/sysdcl.lisp.~24~` (`Color-Distribution` v21) establishes the exact boundary between what `P.N. 995854` ships and what it omits.

### 4.1 Included Systems on `P.N. 995854` (`8_3_color_dist.tape`)

| SCT System | Version (IMach) | Logical Host / Role |
| :--- | :---: | :--- |
| **`Color`** (+ `Color-Demo`, `Color-Editor`, `Images`, `Image-Data`, `Graphics-Support`, `Graphics-Toolkit`, `Genera-Extensions`) | 426 | `SYS:COLOR;` — Framebuffer/palette foundation, IMAN image substrate, demos, interactive color editor. |
| **`FrameThrower`** (+ `XL-Interface`, `Utilities`, `Diagnostics`, `Photon-Microcode`) | 13 / 13 / 8 / 7 | `SYS:COLOR;FRAMETHROWER;` — XL FrameThrower board drivers and `MICROLOAD-74.IBIN.1` (1,873,240 octets). See [FrameThrower Architecture](framethrower-architecture-and-pipelines.md). |
| **`Record` (S-Record)** | 70 | `GRAPHICS:RECORD;` — Frame/sequence recording and external video deck/Abekas A60/MINIVAS control. |
| **`Compositor` (S-Compositor)** | 15 | `GRAPHICS:COMPOSITOR;` — 32-bit multi-layer digital image compositing. |
| **`Convert` (S-Convert)** | 12 | `GRAPHICS:CONVERT;` — Image format and tape conversion. |
| **`Colorize-Tables` (S-Colorize)** | 23 | `GRAPHICS:COLORIZE-TABLES;` — Color lookup tables and color correction. |
| **`FFT`** & **`FFractals`** | 11 / 21 | `GRAPHICS:FFT;`, `GRAPHICS:FFRACTALS;` — Fast Fourier Transform and Fourier Fractals generators. |
| **`Abekas-Exabyte-Support`** | 6 | `GRAPHICS:ABEKAS-EXABYTE-SUPPORT;` — Abekas / RGBA Exabyte tape interchange. |
| **`Field-Mouse`**, **`GLIB`**, **`APROC-Graphics-Stubs`** | 5 / 13 / — | `GRAPHICS:` — Input/UI support libraries and array-processor graphics stubs. |
| **`SGD-Book-Design`**, **`Color-Doc`**, **`Utilities-Doc`** | 9 / 9 / 10 | `SYS:DOC;SGD;BOOK-DESIGN;`, `SYS:COLOR;DOC;`, `GRAPHICS:S-UTILITIES;DOC;` — Concordia book design (`S-Product`) and online manuals. |

### 4.2 Omitted from `P.N. 995854` (Common Pitfall)

- **Not present**: Standalone installers, `.IBIN` sets, or source trees for **S-Geometry**, **S-Dynamics**, **S-Render**, **S-Paint / PaintAmation**, or **S-RenderMan**.
- **Sample-data-only directories**: The top-level `/paint` directory (5 sample `.dump`/`.image` pairs dated 1985–1986: `mandrill`, `new_city`, `news_graphic_composite`, `palisades_park`, `knx_tv_valley_night_sky`) and `/render` directory (3 sample images: `saturn_for_post_card`, `table_composition`, `two_vase_peano`, plus `the_fft_system.sab` and `the_fourier_fractals_system.sab` under `/render/doc`) contain demonstration assets and FFT/fractal documentation, not S-Paint or S-Render program code.
- **Directory restoration trap**: `Record`, `Compositor`, `Convert`, `Colorize-Tables`, `FFractals`, `FFT`, and `S-Utilities` live under top-level CD directories mapped via the `GRAPHICS:` logical host rather than `/SYS`. Copying only `/SYS` drops their implementations. Use `Restore Distribution` against `8_3_color_dist.tape`.
- **Incremental Color world**: `worlds/color_from_genera_8_3.ilod` (20,928,000 bytes) is an incremental world layered on the exact `worlds/genera_8_3.ilod` parent (56,834,560 bytes) and contains the 8.3 Color stack, not the animation suite.

---

## 5. Surviving Native Ivory S-Graphics Software (`animation-mac-6-2.ilod.1`)

Because standalone S-Products 6.x distribution tapes have not surfaced in public archives, the primary preserved native Ivory executable environment for the full S-Graphics suite is a **generation-zero saved world** recovered from a physical MacIvory hard disk (`MacIvory_Virginal_9GB.img.7z`), documented in `symbolics-mister-fpga/research/XL1200_Application_Installation_Handoff.md`:

- **World filename**: `animation-mac-6-2.ilod.1` (Genera 8.1.1 / System 436.39, standalone, no incremental parent)
- **Uncompressed size**: `101,016,320` bytes
- **SHA-256**: `579b6c6c628789fd4c4a9ada177b4ef2bd57b4d8eb7bfe1d4171dd8586b27931`
- **Byte order**: Standalone native Ivory order (already word-swapped from the big-endian MacIvory FEP container)

| Loaded SCT System | Version | Notes |
| :--- | :---: | :--- |
| **`S-Geometry`** | `18.5` | 3D winged-edge polygonal modeler, scene/object/camera editor |
| **`S-Dynamics`** | `18.1` | Time-based animation scripting & motion control (compatible with Craig Reynolds' `boids.lisp`) |
| **`S-Render`** | `33.0` | 3D renderer |
| **`PaintAmation`** (S-Paint) | `8.10` | Native compiled S-Paint / PaintAmation objects (`PaintAmation` is the actual SCT name) |
| **`S-RenderMan`** (+ `Renderman-Interface`) | `8.0` (`10.0`) | RenderMan integration (does not include a standalone Pixar renderer) |
| **`S-Record` / `S-Compositor` / `S-Convert`** | `68.7` / `12.0` / `9.9` | S-Utilities matched to Genera 8.1.1 |
| **`Colorize-Tables` / `FFractals` / `FFT`** | `20.3` / `18.0` / `8.0` | Color-table and procedural-image tools |
| **`Color`** & **`Ivory Color Support`** | `422.21` / `10.1` | Base color subsystem |
| **`FrameThrower`** (+ `XL Interface`, `Utilities`, `Diagnostics`) | `10.52` / `10.1` / `6.27` / `5.5` | Includes XL interface despite MacIvory disk provenance |

**Operational cautions**:
- Boot `animation-mac-6-2.ilod.1` as an independent Genera 8.1.1 world; do not attempt to transplant its objects into Genera 8.3 via `Load File`.
- Keep its matched FrameThrower `10.52` / XL Interface `10.1` stack intact rather than overlaying Genera 8.3's FrameThrower `13` tree.
- **Use dual-head (1-bit B&W primary + 4-board 32-bit FrameThrower secondary), not `--color-primary` 8-bit CCU**: Per the *Symbolics S-Geometry Manual* (`#980190`, April 1988, *Outputting to Color Windows*, pp. 155–160), S-Geometry (and the S-Graphics suite) runs its editor frame on a **1-bit monochrome console** and sends shaded/rendered/painted output to a **separate color monitor**. Live inspection on an 8-bit FrameThrower CCU (`--color-primary`, `MANAGED-PHOTON-FB-SCREEN`) confirmed three guest incompatibilities caused by `TV:SCREEN-ARRAY` being `ART-8B` instead of `ART-1B`:
  1. `3D:DYNAMIC-EYEPOINT-MIXIN` hardcodes its double-buffer (`3D::TEMP-SHEET`, `771×1024`) as `ART-1B` (128 bytes/row) and blits it directly onto `TV:SCREEN-ARRAY` (`ART-8B`, `693×917`). While `3D::TEMP-SHEET` in Lisp RAM contains a clean, un-squashed 3D wireframe, `BITBLT` writes those raw monochrome bit-bytes directly as 8-bit CLUT indices and tiles the 128-byte source 7× across the 917-pixel View Window (1:8 horizontal squash + rainbow palette colors).
  2. `Camera → .Overlays.` (`3D:OVERLAY-MIXIN :DRAW-SAFE-AREAS`) passes the raw `ART-1B` `3D::OVERLAY-SHEET` (`771×1024`) into `TV:PREPARE-SHEET-1` / `TV:SHEET-GET-LOCK`, trapping because `TV:SHEET-GET-LOCK` expects a `TV:SHEET` instance.
  3. `Output → .Shade.` and `Output → .Render.` (S-Render 33.0) run to completion against a `Geometry Color Window` created on the 8-bit `MANAGED-PHOTON-FB-SCREEN` (`3d:*color-screens* = NIL`, `:8-BIT`), but leave the 8-bit window's raster all `0` (white in `bow-mode`); a dedicated 32-bit color screen (4-board FrameThrower secondary without `--color-primary`, or a 32-bit `Bitmap Screen` via Middle-click on `Render Window`/`Output Window`) is required.
- If S-Geometry opens showing only the stippled `S-Frame` background and `3d Live Window 1`, right-click the gray background and select **`set configuration` → `Geometry`** to expose the View Window and stationary command menus.

---

## 6. Documentation Catalog & Document Part Numbers

### 6.1 Symbolics SGD Document Numbering Scheme (`980xxx` Series)

Core Genera 8.x manuals registered in `genera-original/sys.sct/doc/defbooks.lisp.~129~` use **`999xxx`** document numbers (`999952`–`999995`, `999706`–`999857`). In contrast, SGD books using the Concordia `S-Product` book design (`genera-original/sys.sct/doc/sgd/book-design/s-product.lisp.~13~`) use **`980xxx`** document numbers:

| Doc # | Book Title | Release / Scope | Primary Source in `genera-original/` |
| :--- | :--- | :--- | :--- |
| **`980366`** | ***The Color System*** | Genera 8.0 (`:document-type 's-product`) | `sys.sct/color/doc/defbook.lisp.~13~` (full `.sab` chapters + IMAN reference + Appendix A Ivory Color) |
| **`980371`** | ***S-Utilities*** | Genera 8.x (`:document-type 'sage::S-Product`) — covers S-Record (incl. 5.0 Release Notes), S-Compositor, S-Convert, S-Colorize, IMAN, FFT, Fourier Fractals | `s_utilities/doc/725_register_book_s_utilit.lisp.11` (`.sab` sources in `{s_utilities,record,compositor,convert,render}/doc/`) |
| *(unnumbered ref)* | ***Ivory Color System Installation Instructions*** | Companion pamphlet shipped with the Ivory Color cartridge tape | Cited in `sys.sct/color/doc/color-chx-appendix-a-ivory-color.sab.~33~` |

*(Adjacent numbers in the `98036x`–`98037x` block are the primary candidate range for Genera 7.x/8.x editions of the S-Paint, S-Geometry, S-Dynamics, and S-Render manuals.)*

### 6.2 Publicly Archived Manuals, Scans & Catalog Entries

Bitsavers (`pdf/symbolics/`) does not currently host standalone S-Graphics manuals, but four primary manuals were digitized and uploaded to the Internet Archive in 2024 (by Reddit contributor `mepian`), alongside museum and historical web records:

| Title | Edition / System Release | Archive / Catalog Reference |
| :--- | :--- | :--- |
| ***Symbolics S-Dynamics v6 Manual*** | Aug 1985 (System Release 6.0; a Nov 1986 edition is also cited in SIGGRAPH/academic literature) | Internet Archive: `symbolics-s-dynamics-manual` |
| ***Symbolics S-Geometry Manual*** (`#980190`) | April 1988 (Genera 7.2+; an Aug 1990 *S-Geometry User Reference Manual* is cited in Craig Reynolds' bibliography) | Internet Archive: `symbolics-s-geometry-manual` |
| ***Symbolics S-Render Manual*** | 1985 (Version 10 / System Release 6.0) | Internet Archive: `symbolics-s-render` |
| ***Symbolics Color System Manual*** | 1986 (Genera 7.0+) | Internet Archive: `symbolics-color-system-manual` |
| ***Symbolics - S-Paint*** | Physical artifact (not digitized online) | Computer History Museum Catalog `#102704416` |
| ***Symbolics Color Graphics System*** (brochure) | SGD overview marketing collateral | Mirrored on Lemonodor and Ralf Möller's `informatik.uni-hamburg.de/~moeller/symbolics-info` |

---

## 7. Negative Results (Already Checked)

To avoid duplicating dead ends, the following sources were audited and yielded **no** standalone S-Products media part numbers or standalone S-Graphics CD-ROM records:

- **Bitsavers (`pdf/symbolics/` and local `bitsavers/`)**: Full text scan of all local Release 6, Genera 7, and Genera 8 PDFs found only trademark boilerplate, the `P.N. 995xxx` Genera 8.1/8.3 media tables above, and a single table entry in `MacIvory_Delivery_User_s_Manual.pdf` marking `S-products` as unavailable for Delivery worlds.
- **Internet Archive metadata for `mepian` scans**: Public item metadata does not index printed internal Symbolics document numbers.
- **Symbolics-DKS (`symbolics-dks.com`)**: Covers Genera / Open Genera, Macsyma, PDEase, Joshua, Statice, and Concordia; lists no SGD / S-Graphics media or documentation.
- **Public library catalogs (WorldCat, MIT Libraries, Stanford Libraries)**: Proprietary SGD loose-leaf binders are not indexed with Symbolics Doc#s or ISBNs.
- **Web search for `980365`–`980375` + Symbolics**: No public web pages index those `980xxx` numbers for Symbolics (results collide with unrelated IBM Storwize / Volvo / Raybestos / Logitech codes).

---

## 8. Actionable Next Steps for Archival Follow-Up

1. **Extract printed Doc#s from the four Internet Archive PDFs**: Download `symbolics-s-dynamics-manual`, `symbolics-s-geometry-manual`, `symbolics-s-render`, and `symbolics-color-system-manual` and inspect their cover, copyright, and colophon pages for printed `980xxx` / `99xxxx` document numbers, exact print dates, and cross-referenced companion manual titles.
2. **Introspect `animation-mac-6-2.ilod.1` inside Genera 8.1.1**: Once booted on the XL1200 emulator or FPGA core, inspect Concordia/SAGE book registries (`sage::*books*` or equivalent), SCT system definitions, and patch directories inside the live image — the saved world may still contain the exact `980xxx` Doc#s, system version histories, and logical pathname hosts for `S-Geometry`, `S-Dynamics`, `S-Render`, `PaintAmation`, and `S-RenderMan`.
3. **Query CHM Catalog `#102704416` (*Symbolics - S-Paint*)**: Request accession metadata or photographs from the Computer History Museum to verify whether the item includes physical tape/media labels and a Symbolics `995xxx` or `980xxx` part number.
4. **Community & collector tape outreach**: Check VCFed, `r/lispm`, `r/vintagecgi`, and Rainer Joswig's `lispm.de` / photo archives for labeled `QIC-11`, `QIC-100`, or Exabyte 8mm distribution tapes from S-Products 4.0 / 5.0 / 6.0 / 6.1 / 6.2 (especially former post-production / CGI studio archives) to capture `P.N. 995xxx` tape stickers and raw tape dumps.

---

## See Also

- [Genera Distribution Media & Disk Image Architecture](genera-distribution-media.md)
- [Genera 8.3 CD-ROM Installation Guide](genera-8.3-cdrom-install.md)
- [FrameThrower Architecture & Pipelines](framethrower-architecture-and-pipelines.md)
- [VME Color Graphics Hardware Reference](hardware-reference/07-vme-color-graphics.md)
