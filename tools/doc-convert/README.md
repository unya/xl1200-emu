# `ivory-doc-convert` — Symbolics Document Examiner (`.sab`) Converter

Zero-dependency, portable ANSI Common Lisp CLI tool (SBCL, ECL, CLISP) that parses Symbolics Document Examiner / Concordia compiled binary documentation files (`.sab`) and full Genera / OpenGenera documentation trees, converting them to:

- **Markdown (`.md`)** — GitHub-Flavored Markdown with headings, generated TOC, fenced `lisp` code blocks, GFM tables, keycaps, blockquotes, and working `#slug` cross-reference links.
- **Org-mode (`.org`)** — Native outline hierarchy (`*`..`*****`), `#+TITLE`/`#+OPTIONS`, `:PROPERTIES:` drawers (`:CUSTOM_ID:`, `:RECORD_TYPE:`, `:UNIQUE_ID:`, `:ARGLIST:`), `#+begin_src lisp` blocks, Org tables, description lists, and `[[#custom-id][Title]]` internal links.
- **Searchable PDF (`.pdf`)** — Built-in zero-dependency PDF 1.4 writer with Type 1 fonts (Helvetica/Courier + AFM width tables), word-wrapping, shaded code blocks, bordered tables, running headers/footers, hierarchical PDF sidebar bookmarks (`/Outlines`), clickable internal `/Link` annotations, and 100% searchable text.

## Usage

```bash
# List all books (SCRIPT roots) in a Genera documentation tree
./tools/doc-convert/bin/ivory-doc-convert list genera-original/sys.sct/doc/installed-437 --books

# Inspect a single .sab file's header attributes and records
./tools/doc-convert/bin/ivory-doc-convert inspect genera-original/sys.sct/doc/installed-437/ansi-cl/ansi1.sab.~8~

# Convert a single .sab file to Markdown, Org-mode, or searchable PDF
./tools/doc-convert/bin/ivory-doc-convert convert path/to/file.sab -f md  -o out.md
./tools/doc-convert/bin/ivory-doc-convert convert path/to/file.sab -f org -o out.org
./tools/doc-convert/bin/ivory-doc-convert convert path/to/file.sab -f pdf -o out.pdf

# Assemble a complete multi-file book from a Genera doc tree
./tools/doc-convert/bin/ivory-doc-convert convert genera-original/sys.sct/doc/installed-437 \
    --book "Program Development Utilities" -f pdf -o pdu.pdf

# Convert a single topic (and its included subtopics)
./tools/doc-convert/bin/ivory-doc-convert convert genera-original/sys.sct/doc/installed-437 \
    --topic "The Compiler" -f org -o compiler.org

# Batch-convert every book in a doc tree to a directory
./tools/doc-convert/bin/ivory-doc-convert convert genera-original/sys.sct/doc/installed-437 \
    --all-books -f md --out-dir ./genera-docs-md
```

Select an alternate Common Lisp implementation via `DOC_CONVERT_LISP=sbcl|ecl|clisp`.

## Running Tests

```bash
nix develop --command make -C tools/doc-convert test       # SBCL unit + CLI tests
nix develop --command make -C tools/doc-convert test-all   # SBCL + ECL + CLISP + CLI + full authentic .sab corpus gate
```
