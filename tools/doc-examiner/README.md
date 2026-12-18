# `ivory-doc-examiner` — McCLIM Symbolics Document Examiner Viewer

A live McCLIM desktop viewer that reads Symbolics Document Examiner (`.sab`) files and full Genera / OpenGenera documentation trees directly via `tools/doc-convert/`, modeled after the authentic 6-pane Symbolics Document Examiner (`genera-original/sys.sct/nsage/ddex/examiner.lisp`).

## Features

- **Authentic 6-Pane Layout**: Title pane, scrollable Viewer pane, Current Candidates pane, Bookmarks chronology pane, CLIM `:interactor` Commands pane (with live topic/command tab-completion), and 2×4 Command Menu.
- **Extensible `CLIM-STYLES` Subsystem** (`ivory-doc-examiner/styles`): Decoupled, reusable McCLIM style registry (`define-style`, `find-style`, `list-styles`, `apply-style-to-frame`) with built-in `:bow` (Black-on-White), `:wob` (White-on-Black), `:paper`, and `:amber` styles. Toggle `BOW` ↔ `WOB` or switch/cycle any registered style at runtime.
- **Fast Lazy Loading**: Opens the entire 595-file / 12,097-record Genera 8.3 documentation library in <0.3 s using `:index-only` loading, hydrating record bodies on demand.
- **Interactive CLIM Presentations & Overview Grapher**: Clickable cross-references, candidate hits, TOC entries, bookmarks, `Show Overview` (`clim:format-graph-from-roots`), and built-in `Export PDF` / `Export Markdown` / `Export Org`.
- **Cross-Platform Backend Ready**: Defaults to `clx-ttf`; supports `--backend sdl2` via upstream McCLIM's `mcclim-sdl2` backend (`vendor/lisp/mcclim/Backends/SDL2/`).

## Quick Start

```bash
# Fetch/update upstream McCLIM into git-ignored vendor/lisp/mcclim/
make -C tools/doc-examiner deps

# Launch against the full Genera 8.3 documentation tree (defaults to BOW)
./tools/doc-examiner/bin/ivory-doc-examiner genera-original/sys.sct/doc/installed-437

# Launch directly in White-on-Black (WOB) mode on a specific book or topic
./tools/doc-examiner/bin/ivory-doc-examiner --wob --book "Program Development Utilities" \
    genera-original/sys.sct/doc/installed-437

./tools/doc-examiner/bin/ivory-doc-examiner --style amber --topic "CLOS:MAKE-LOAD-FORM" \
    genera-original/sys.sct/doc/installed-437

# Run unit tests & live McCLIM window smoke test
make -C tools/doc-examiner test
make -C tools/doc-examiner test-smoke
```
