# Third-Party Notices

The project's own code and documentation are licensed under the MIT License
(see [LICENSE](LICENSE)). This file lists third-party components that are
**vendored** (distributed in this repository), plus third-party material that is
only **referenced** and is never distributed here.

## Vendored components

### microui 2.02 — `emu/vendor/microui/`

- Upstream: <https://github.com/rxi/microui>
- License: MIT

```
Copyright (c) 2024 rxi

Permission is hereby granted, free of charge, to any person obtaining a copy of
this software and associated documentation files (the "Software"), to deal in
the Software without restriction, including without limitation the rights to
use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies
of the Software, and to permit persons to whom the Software is furnished to do
so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

### s7 Scheme 11.9 — `emu/vendor/s7/`

- Upstream: <https://cm-gitlab.stanford.edu/bil/s7>
- License: 0BSD (`SPDX-License-Identifier: 0BSD`)
- `SPDX-FileCopyrightText: 2008 Bill Schottstaedt, bil@ccrma.stanford.edu (and others)`
- Local change: MinGW-w64 guard around `<pthread.h>` (see
  [emu/vendor/s7/README.md](emu/vendor/s7/README.md)).

```
Permission to use, copy, modify, and/or distribute this software for any
purpose with or without fee is hereby granted.

THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES WITH
REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF MERCHANTABILITY
AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT,
INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM
LOSS OF USE, DATA OR PROFITS, WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR
OTHER TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE OR
PERFORMANCE OF THIS SOFTWARE.
```

### Inter — `emu/include/ui_font_atlas.h`

- Upstream: <https://rsms.me/inter/> (<https://github.com/rsms/inter>)
- Copyright: Copyright 2020 The Inter Project Authors
- License: SIL Open Font License 1.1 (OFL-1.1)
- Usage: Pre-rasterized 15 px and 18 px antialiased ASCII glyph coverage bitmaps
  for the SDL3/`microui` workbench UI.

### Michroma — `site/static/assets/fonts/michroma-latin-400-normal.woff2`

- Designer: Vernon Adams (via Google Fonts / `@fontsource/michroma`)
- Upstream: <https://github.com/googlefonts/michroma>
- License: SIL Open Font License 1.1 (OFL-1.1)

## Referenced, not distributed

### Symbolics material

**No Symbolics, Inc. software, firmware, ROM images, source code or manuals
are included in this repository.** Symbolics, Genera, Open Genera, Ivory,
MacIvory and XL1200 are names of their respective owners and are used here
only to describe the hardware being emulated.

- Scanned manuals (bitsavers.org) and the MacIvory Support 4.2 disk image
  (archive.org) are downloaded by the user with
  [scripts/fetch-assets.sh](scripts/fetch-assets.sh); the manifest
  [scripts/assets.tsv](scripts/assets.tsv) only records paths, URLs and
  sha256 checksums.
- Boot PROM dumps, Genera worlds, FEP disk images and distribution media are
  **user-supplied** (see "Files you must supply" in [README.md](README.md)).

### linux-vlm (Open Genera VLM sources) — GPL-3.0

- Upstream: <https://github.com/jjachemich/linux-vlm>, pinned commit
  `4157f06770e81684c98056a9591af1a68af84806`.
- Only *referenced* by documentation as a reading aid. It is cloned locally
  by [scripts/fetch-linux-vlm.sh](scripts/fetch-linux-vlm.sh) and is **not
  vendored, not compiled and not linked** into anything in this repository.
  The C11 emulator in `emu/` (developed from scratch using available Symbolics manuals and program sources as documentation) does not use it.
