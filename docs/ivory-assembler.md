# Ivory Assembler & Disassembler (`tools/ivasm/`)

`tools/ivasm/` is a standalone, portable ANSI Common Lisp multi-architecture assembler, disassembler, and binary container toolkit for Symbolics **Ivory Rev 4/4A**, **OpenGenera 2.0 / VLM (Ivory Rev 5 + Alpha AXP native instructions)**, and **Symbolics FrameThrower Photon ASQ** (`Weitek XL-8136` PSU + `XL-8137` IPU + 24-bit Photon Bank 1) microcode.

It shares the exact canonical Lisp S-expression syntax emitted by the C11 emulator's live disassembler ([`emu/src/cpu/ivory_disasm.c`](../emu/src/cpu/ivory_disasm.c)), requires zero external Quicklisp libraries, and runs on **SBCL**, **ECL**, and **GNU CLISP**.

---

## 1. Quickstart & CLI Reference

Invoke the CLI launcher at [`tools/ivasm/bin/ivasm`](../tools/ivasm/bin/ivasm). By default it runs under `sbcl`; override the runtime with `IVASM_LISP=sbcl|ecl|clisp`.

```bash
# Assemble S-expression source into a combined IFEP prom (v330) image + split 64 KiB EPROMs
./tools/ivasm/bin/ivasm asm prom/src/boot-prom.lisp \
  -o prom/build/custom-rom.dump \
  --split-lo prom/build/115988-custom.bin \
  --split-hi prom/build/115989-custom.bin

# Assemble an IFEP 328 .flod overlay
./tools/ivasm/bin/ivasm asm prom/overlays/hello-overlay.lisp \
  -o prom/build/custom-diag.flod

# Disassemble any supported binary (format auto-detected by header/magic)
./tools/ivasm/bin/ivasm disasm prom/build/custom-rom.dump -o /tmp/custom-rom.lisp

# Inspect container headers, sections, checksums, .flod command tables, .ibin/.vbin/.sync FASLs, or .vlod/.ilod worlds
./tools/ivasm/bin/ivasm inspect prom/build/custom-rom.dump
./tools/ivasm/bin/ivasm inspect prom/build/custom-diag.flod
./tools/ivasm/bin/ivasm inspect genera-original/sys.sct/ifep/i328-framethrower.sync.~1~
./tools/ivasm/bin/ivasm inspect og2/usr/opt/VLM200/lib/symbolics/Genera-8-5.vlod
./tools/ivasm/bin/ivasm disasm og2/usr/opt/VLM200/lib/symbolics/Genera-8-5.vlod --vma 0x08070000 --count 16

# Reverse-engineer Genera .ibin / OpenGenera .vbin / .sync FASL v5 files
./tools/ivasm/bin/ivasm unbin probe.ibin.~17~ --summary
./tools/ivasm/bin/ivasm unbin photon-hardware.ibin --forms -o /tmp/photon-hardware.forms.lisp
./tools/ivasm/bin/ivasm unbin command-queue.ibin --disasm-only --fn '*QUEUE*' --fn 'START-SYNC'
./tools/ivasm/bin/ivasm unbin xl-io.ibin --disasm-only --no-annotate

# Disassemble FrameThrower Photon ASQ 56-bit microcode (Weitek XL-8136 + XL-8137 + Bank 1)
./tools/ivasm/bin/ivasm disasm-asq genera-original/sys.sct/color/framethrower/microload-74.ibin --list
./tools/ivasm/bin/ivasm disasm-asq genera-original/sys.sct/color/framethrower/microload-74.ibin --record 75 --fn RESET --fn DRAW-RECTANGLE
./tools/ivasm/bin/ivasm disasm-asq genera-original/sys.sct/ifep/i328-framethrower.sync.~1~

# Verify byte-for-byte 0-diff disassemble -> reassemble round-trip
./tools/ivasm/bin/ivasm verify-roundtrip prom/build/custom-rom.dump

# Split or join 64 KiB physical EPROM dumps (115988 low + 115989 high)
./tools/ivasm/bin/ivasm split-prom rom.dump 115988.bin 115989.bin
./tools/ivasm/bin/ivasm join-prom 115988.bin 115989.bin -o rom.dump

# Run with an alternate Common Lisp implementation
IVASM_LISP=ecl   ./tools/ivasm/bin/ivasm inspect prom/build/custom-rom.dump
IVASM_LISP=clisp ./tools/ivasm/bin/ivasm inspect prom/build/custom-rom.dump
```

### Subcommand Summary
| Command | Arguments & Flags | Behavior |
| :--- | :--- | :--- |
| `asm` | `<in.lisp> -o <out.bin> [--format <fmt>] [--split-lo <115988> --split-hi <115989>]` | Multi-pass assembly (macro expansion, halfword packing, label/fixup resolution, container serialization). `--format` overrides the module's `:format`. |
| `disasm` | `<in.bin> [-o <out.lisp>] [--format <fmt>] [--vma <hex> --count <n>]` | Disassembles container into canonical `(module ...)` S-expressions (stdout if `-o` omitted). `--vma` / `--count` disassembles a targeted VMA slice from `.vlod`/`.ilod` world files. |
| `inspect` | `<in.bin> [--format <fmt>]` | Prints container format, byte size, entry VMA, header metadata, section ranges, `.flod` command tables, `.vlod`/`.ilod` world load maps & UIDs, or `.ibin`/`.vbin`/`.sync` FASL summaries. |
| `unbin` | `<in.ibin\|.vbin\|.sync> [-o <out>] [--forms \| --disasm-only \| --summary] [--fn <pat> ...] [--no-annotate]` | Dumps Genera Ivory / OpenGenera VLM FASL v5 containers (all 43 BIN-OPs including `BIN-OP-NATIVE-INSTRUCTION` `#xF03A`): lossless wire tree (default), compact Lisp forms (`--forms`), compiled functions/methods only (`--disasm-only`), or fast index (`--summary`). |
| `disasm-asq` | `<microload.ibin\|.sync> [--list \| --summary] [--record <idx\|pat>] [--fn <pat>] [-o <out>]` | Extracts and disassembles FrameThrower Photon 56-bit ASQ microcode (`Weitek XL-8136` PSU + `XL-8137` IPU + 24-bit Bank 1 horizontal control + Photon ASQ external register names) with symbolic branch/call target resolution. |
| `verify-roundtrip` | `<in.bin> [--format <fmt>]` | Disassembles `<in.bin>`, reassembles the output in memory, and checks byte-for-byte equality (`0 diffs`). |
| `split-prom` | `<in.dump> <out-lo-115988> <out-hi-115989>` | Splits an `IFEP prom` image into two zero-padded 64 KiB EPROM files. |
| `join-prom` | `<in-lo-115988> <in-hi-115989> -o <out.dump>` | Concatenates low + high 64 KiB EPROM dumps into a combined `rom.dump`. |

Accepted `--format` values: `raw-words` (`raw`), `ifep-prom` (`prom`), `ifep-fep` (`fep`), `ifep-flod` (`flod`), `ibin-fasl` (`ibin`, `fasl`, `sync`), `vbin-fasl` (`vbin`), `vlod`, `ilod`. When omitted, `detect-format-from-octets` identifies `"IFEP overlayH"` (`:ifep-flod`), `"IFEP prom"` (`:ifep-prom`), `#xF013` (`:ibin-fasl` — independent of `.ibin`, `.vbin`, `.sync`, or Genera `.~N~` version suffixes), `#xA38A8988`/`#x88898AA3` (`:vlod`), `#x634A4948` (`:ilod`), 1,280-byte-aligned Page 0 header `0x48` (`:ifep-fep`), or falls back to `:raw-words`.

### Reverse-Engineering Views (`ivasm unbin`) & Inline Disassembler Annotations

- **Default (lossless authoring mode)**: Emits the full `SI:UNBIN-FILE`-style wire AST plus normalized column-0 `; --- Disassembly of <name> ---` blocks for every compiled function (top-level `BIN-OP-FDEFINE` and nested `BIN-OP-FORM` flavor methods/closures alike).
- **`--forms`**: Folds data-building `BIN-OP-*` streams into compact Lisp S-expressions (`defvar`, `defconst`, `setq`, `fdefine`, `#(...)` vectors, strings, characters, Zetalisp `\xHH` escapes, and summarized large tables) alongside annotated function disassemblies.
- **`--disasm-only`**: Emits only compiled functions, flavor methods, and named closures with decoded `entry` (`min`/`max`/`&rest`), `arglist`, `locals`, `ivars`, `lexvars`, `constants`, `inline` (`LT:INLINE-FORM`), and annotated Ivory disassembly.
- **`--summary`**: Fast table of contents (FASL version, byte size, slot/record/function/instruction counts, file attributes, and function/arglist index; runs in `<1s` even on 1.87 MB `microload-74.ibin`).
- **`--fn <pattern>`** (repeatable, accepts `--fn=<pattern>`): Case-insensitive substring or `*` glob wildcard filter applied across `--disasm-only`, `--forms`, `--summary`, and default mode.
- **`--no-annotate`**: Suppresses inline disassembly annotations when raw canonical instruction text is preferred. Passing more than one of `--forms`, `--disasm-only`, or `--summary` exits with status `2`.
- **Inline Ivory Annotations (`disasm-context` / `format-disassembly`)**: Annotates relative branch/loop target PCs (`-> @+0x0D:E (hw 0x1A, +23hw)`), `LDB`/`DPB` byte specs (`(byte sz pos) <hi:lo>`), internal register names (`reg=BAR-0`, `reg=TOS`), `finish-call-n` disposition/arg counts (`call(:value, 5 args)`), `memory-read` cycles (`mem=RAW-READ`), entry words, local variable slots (`FP|n`/`LP|n`), instance/lexical variables, open-coded constants, and `CALL` targets without breaking canonical `cl:read` syntax.

### Programmatic Lisp API (`inspect-container` & Top-Level `ivasm` Package)

`inspect-container` and `detect-format-from-octets` are defined in `ivasm.core` (`format-protocol.lisp`) and re-exported with identical symbol identity from `ivasm.formats`, `ivasm.cli`, and the top-level `ivasm` convenience package:

```lisp
;; Inspect any container file by path (auto-detects .prom/.fep/.flod/.ibin/.sync.~N~)
(ivasm.formats:inspect-container "genera-original/sys.sct/ifep/i328-framethrower.sync.~1~")

;; Capture formatted report + structured metadata plist programmatically (stream = NIL)
(multiple-value-bind (report meta)
    (ivasm:inspect-container #P"probe.ibin.~17~" nil)
  (values report meta))

;; Backwards-compatible 3-argument protocol call
(ivasm.formats:inspect-container (ivasm.core:find-format :ibin-fasl) octets *standard-output*)
```

---

## 2. Package Architecture & Source Layout

`tools/ivasm/` uses a small CLOS architecture/format registry so new instruction sets or binary containers can be added without modifying the core assembler loop:

```text
tools/ivasm/
├── Makefile                    # test, test-sbcl, test-ecl, test-clisp, test-cli, test-golden-c, test-real-media, test-ibin-corpus
├── ivasm.asd                   # Optional ASDF system definition (zero external dependencies)
├── bin/ivasm                   # Portable POSIX launcher (IVASM_LISP=sbcl|ecl|clisp)
├── src/
│   ├── package.lisp            # Packages: ivasm, ivasm.compat, ivasm.core, ivasm.ivory, ivasm.framethrower, ivasm.formats, ivasm.cli
│   ├── compat.lisp             # Portable CLI args, exit, binary octet I/O, define-constant (SBCL/ECL/CLISP)
│   ├── ir.lisp                 # IR structs (ir-module, ir-section, ir-fixup) & recursive (:include ...) reader
│   ├── arch-protocol.lisp      # CLOS generics: arch-word-spec, arch-expand-macro, arch-pack-section-items, arch-resolve-fixup, arch-decode-region
│   ├── format-protocol.lisp    # CLOS generics: read-container, write-container, inspect-container + detect-format-from-octets
│   ├── assembler.lisp          # Two-pass global assembler (macro expansion -> layout -> cross-section fixups)
│   ├── disassembler.lisp       # Generic disassembler, disasm-context hook, disassemble-words, format-disassembly
│   ├── cli.lisp                # CLI parser & subcommand dispatch (asm, disasm, inspect, unbin, disasm-asq, verify-roundtrip, split/join-prom)
│   ├── load.lisp               # Plain CL loader (used by bin/ivasm & Makefile without requiring ASDF)
│   ├── arch/
│   │   ├── ivory/
│   │   │   ├── word.lisp       # 40-bit word helpers, 4 CDR codes, 64 DTP tags, internal register & memory-cycle names
│   │   │   ├── opcodes.lisp    # Complete 256-entry Ivory Rev 4/4A opcode table & operand formats
│   │   │   ├── codec.lisp      # Halfword/fullword encoder & decoder, branch/byte-spec/entry/call annotations
│   │   │   └── macros.lisp     # Built-in Ivory assembly macro kit (defproc, pma-read/write, defstring, def-ibin-fn, ...)
│   │   └── framethrower/
│   │       ├── xl8000.lisp     # 56-bit FrameThrower ASQ disassembler (Weitek XL-8136/XL-8137 Bank 0 + 24-bit Photon Bank 1) & microload/.sync extractor
│   │       ├── avp2910.lisp    # Complete 32-bit AMD Am2910A AVP sync-sequencer disassembler (NTSC/PAL-AVP & UNIVERSAL-AVP)
│   │       └── backend.lisp    # Registered backends: :framethrower-asq (Weitek XL-8136/XL-8137) and :framethrower-avp (AMD Am2910A)
│   └── formats/
│       ├── raw-words.lisp      # :raw-words (5-byte little-endian packed 40-bit words)
│       ├── ifep-prom.lisp      # :ifep-prom ("IFEP prom" + LE u32 version, checksums, 64 KiB split/join)
│       ├── ifep-fep.lisp       # :ifep-fep (1,280B pages, 20B tag-first chunks, Page 0 descriptors, ones-comp checksum)
│       ├── ifep-flod.lisp      # :ifep-flod (IFEP overlayH v1, 64-bit Kernel UID, command table)
│       ├── ibin-codec.lisp     # 42-opcode Genera Ivory .IBIN/.SYNC FASL wire codec & v5 dumper
│       └── ibin-fasl.lisp      # :ibin-fasl container backend, inspect, lossless unbin & --forms/--disasm-only/--summary views
└── tests/
    ├── suite.lisp              # Portable unit test harness (SBCL, ECL, and CLISP)
    ├── test-ivory-isa.lisp     # 256 opcodes, packing, branch/byte-spec/reg/context annotations
    ├── test-framethrower.lisp  # Weitek XL-8136/XL-8137, brc/endloop polarity, Photon Bank 1, real microload-74.ibin & .sync checks
    ├── test-formats.lisp       # Synthetic container round-trips & inspect-container multi-package checks
    ├── test-ibin.lisp          # .IBIN authoring, round-trip, normalized headers, --forms/--disasm-only/--summary/--fn
    ├── test-cli.sh             # End-to-end bin/ivasm CLI flag, error-handling, and real-media smoke tests (34 checks)
    ├── test-golden-c.lisp      # 304-case C (emu/build/test_disasm) <-> CL syntax/encoding cross-check
    ├── test-real-media.lisp    # 0-diff round-trip & perf checks on local PROM/.fep/.flod/.ibin/.sync files
    └── test-ibin-corpus.lisp   # Full local Genera .ibin/.sync corpus 0-diff round-trip gate
```

### Registered Architectures
| Keyword | Word Width | Status |
| :--- | :---: | :--- |
| `:ivory-rev4` | `40 bits` (`5 B`) | Complete Ivory Rev 4/4A encoder, decoder, macro kit, and 256-entry ISA table |
| `:ivory-vlm` (`:ivory-rev5`, `:opengenera`) | `40 bits` (`5 B`) | OpenGenera 2.0 / VLM Rev 5 superset: `double-float-op` (`#o016`), `DTP-NATIVE-INSTRUCTION` (`#o41`) with inline DEC Alpha AXP decoder (`alpha-axp.lisp`), and all 27 VLM coprocessor registers (`#x202..#x28F`) |
| `:framethrower-asq` | `32 bits` Bank 0 + `24 bits` Bank 1 (`56 bits` total) | Complete Weitek `XL-8136`/`XL-8137` + Photon Bank 1 microcode disassembler (`100%` decode coverage on `microload-74.ibin` and `i328-framethrower.sync.~1~`) |
| `:framethrower-avp` | `32 bits` (`4 B`) | Complete AMD Am2910A sync-sequencer disassembler (`avp2910.lisp`, decodes all 12 AVP sync records `[62..73]` in `microload-74.ibin` for `NTSC/PAL-AVP` and `UNIVERSAL-AVP`) |

---

## 3. Canonical Ivory S-Expression Assembly Syntax

Every source file is a standard Common Lisp S-expression read with `*read-eval*` bound to `nil` (safe against arbitrary reader evaluation).

### Module & Section Structure
```lisp
(module :arch :ivory-rev4
        :format :ifep-prom
        :entry boot-entry
        :meta (:prom-version "J"
               :header-words (#x00000001 #x01F80410 #x4A000000 #x08000001 #x00000053))

  (section :vma #xF8007162 :name :code
    (:include "hw-defs.lisp")
    (:include "entry.lisp")
    ...))
```

- **`:entry`**: integer VMA or symbolic label defined in any section.
- **`(:include "relpath.lisp")`**: recursively splices forms from a file relative to the including file's directory.
- **`:meta`**: format-specific plist:
  - `:ifep-prom`: `:prom-version` (`"J"`), `:header-words` (5 u32s), optional `:pad-to` (e.g., `131072`) and `:tail-non-zero`.
  - `:ifep-flod`: `:version` (`1`), `:header-pad`, `:kernel-uid` (16-hex-char string), `:commands ((:name "..." :doc "..." :entry label) ...)`.
  - `:ifep-fep`: Page 0 descriptors and inline patches preserved transparently during round-trips.

### Directives & Explicit Word Forms
| Form | Meaning |
| :--- | :--- |
| `(:label sym)` | Binds `sym` to the current `(vma . slot)` (`:even` or `:odd`). Case-insensitive. |
| `(:align-word)` | If currently at the `:odd` halfword slot, finalizes the pending word with `:cdr :jump` + `:odd (no-op)` so the next item starts on an `:even` word boundary. |
| `(word :cdr :next :dtp :fixnum :data #x1234)` | Emits an exact full 40-bit tagged word (auto-aligns to word boundary). `:data` may be an integer or a symbolic label / `defconst` constant. |
| `(:word :cdr :next :even (<instr>) :odd (<instr>))` | Emits an explicitly paired 40-bit packed instruction word (used for exact round-trip fidelity and pinning `entry-*` / `CDR-JUMP` headers). |

### Addressing Modes & Instruction Operands
Standard 18-bit halfword instructions pack automatically two per 40-bit word (`even` then `odd`). Fullword instructions (`word` constants, `call-compiled-even`, `call-compiled-odd`, `call-indirect`, `call-generic`, and `-prefetch` variants) automatically align to a word boundary and emit a single 40-bit word.

| Operand Form | Encoding / Meaning |
| :--- | :--- |
| `(fp N)` | Frame Pointer offset `N` (`0..255`; arguments start at `(fp 2)`) |
| `(lp N)` | Local Pointer offset `N` (`0..255`; locals allocated via `(push-n-nils (imm K))`) |
| `(sp N)` | Stack Pointer relative offset `N` (`1..255`) |
| `(sp-pop)` | Pop top-of-stack (`SP` mode, offset `0`) |
| `(imm N)` | 8-bit immediate (`0..255` unsigned or `-128..127` signed depending on opcode) |
| `(byte size pos)` | Byte-field immediate for `ldb`, `dpb`, `p-ldb`, `p-dpb`, `char-ldb`, etc. (`((size - 1) << 5) \| pos`) |
| `label` or `(target :vma #x... :slot :even\|:odd)` | Branch target (10-bit signed halfword displacement `[-512, +511]` from the branch instruction's halfword PC) |
| `:microsecond-clock`, `:control-register`, etc. | Named Ivory internal registers for `read-internal-register` / `write-internal-register` |
| `:value`, `:effect`, `:return`, `:multiple` | Disposition keywords for `finish-call-n` (`(finish-call-n :value N)`) |
| `:tos`, `:constant-nil`, `:constant-t` | Return source keywords for `return-single` |

> [!TIP]
> **10-bit Branch Range**: Ivory halfword branches carry a 10-bit signed halfword displacement (`[-512, +511]` halfwords ≈ `±255` words). Keep individual `defproc` bodies compact (< ~200 words) so intra-procedure branches never overflow.

---

## 4. Built-In Ivory Macro Kit (`arch/ivory/macros.lisp`)

Macros expand recursively in Pass 1 before instruction packing and fixup resolution:

| Macro | Expansion / Behavior |
| :--- | :--- |
| `(defconst NAME VAL)` | Defines a compile-time integer constant resolved inside macros, `word :data`, and call starters. |
| `(defproc NAME (min [max] [:rest t]) body...)` | Emits `(:align-word)`, `(:label NAME)`, and `(entry-rest-not-accepted (+ 2 min) (+ 2 max))` (or `entry-rest-accepted` when `:rest t`). |
| `(push-fixnum N)` | Emits `(push (imm N))` when `-128 <= N <= 127`, otherwise a fullword `(word :cdr :next :dtp :fixnum :data N)`. |
| `(push-pma ADDR)` | Emits `(word :cdr :next :dtp :physical-address :data ADDR)` for direct Merlin-II physical bus access. |
| `(push-locative ADDR)` | Emits `(word :cdr :next :dtp :locative :data ADDR)` (accepts integer or symbolic label). |
| `(pma-read ADDR)` | `(push-pma ADDR)` followed by `(memory-read (imm #x2C0))` (`RAW_READ` cycle `11`). |
| `(pma-write ADDR VAL)` | `(push-pma ADDR)`, `(push-fixnum VAL)`, `(memory-write (sp-pop))`. |
| `(merlin-led CODE)` | Shorthand for `(pma-write #x0A000000 CODE)`. |
| `(call-void FN arg1 ... argN)` | Emits `(call-compiled-even FN)`, each `arg` form, and `(finish-call-n :effect N)`. |
| `(call-val FN arg1 ... argN)` | Emits `(call-compiled-even FN)`, each `arg` form, and `(finish-call-n :value N)`. |
| `(defstring LABEL "text")` | Emits word-aligned NUL-terminated packed little-endian 4-char/word `DTP-FIXNUM` words (used by Boot PROM console routines). |
| `(def-ivory-string LABEL "text")` | Emits an authentic uncompressed Ivory 8-bit `DTP-STRING` object (`DTP-HEADER-I` `#x50000000 \| len` followed by packed LE `DTP-FIXNUM` words — passable directly to IFEP `FORMAT`). |
| `(ret-tos)` / `(ret-fixnum N)` | Emits `(return-single :tos)` (preceded by `(push-fixnum N)` for `ret-fixnum`). |
| `(gvar-get ADDR)` | Raw-reads Zone 31 global at `ADDR` onto TOS (`push-locative` + `memory-read (imm #x2C0)`). |
| `(gvar-store ADDR val-forms...)` | Pushes locative `ADDR`, evaluates `val-forms...`, and executes `(memory-write (sp-pop))`. |

> [!WARNING]
> **`call-void` / `call-val` Argument Counting**: `call-void` and `call-val` pass `(length arg-forms)` as the argument count `N` to `finish-call-n`. Whenever an argument requires more than one instruction (for example computing `tid + 7`), emit `(call-compiled-even fn) ... (finish-call-n :value|:effect N)` explicitly instead of nesting multi-instruction expressions inside `call-void` / `call-val`.

---

## 5. Binary Container Formats (`src/formats/`)

| Format Keyword | Container Spec | Key Implementation Details |
| :--- | :--- | :--- |
| `:raw-words` | Raw 5-byte LE Ivory words | `Data<7:0>, Data<15:8>, Data<23:16>, Data<31:24>, (CDR<<6)\|DTP` |
| `:ifep-prom` | `"IFEP prom"` + LE `u32` version (e.g. `330`→`'J'`, `328`→`'H'`, `325`→`'E'`) | 30-byte header (`"IFEP prom"` + LE `u32@9` version + 17 B tail), checksummed `(vma, nwords, 5B words, u32 byte-sum)` sections, `(entry_vma, 0xFFFFFFFF)` footer, plus 64 KiB `115988`/`115989` split/join |
| `:ifep-fep` | Disk-resident `.fep` kernel | 1,280-byte pages (64 × 20-byte tag-first chunks: 4 tag bytes + 4 u32 LE payload words), Page 0 3-word descriptors (`target_vma, spec, source`), inline patches, and 32-bit ones-complement end-around-carry checksum (`w[5]`) |
| `:ifep-flod` | `IFEP overlayH` v1 dynamic overlay | `"IFEP overlayH"` header, 64-bit Kernel Build UID (`5c3931aef3e75a93` for IFEP 328), command directory (`name`, `doc`, resolved `:entry` VMA), and checksummed overlay sections (typically `0xF8001100+`) |
| `:ibin-fasl` / `:vbin-fasl` | `#xF013` QFASL / IBIN / VBIN / SYNC FASL v5 | Complete 43-opcode wire codec (including OpenGenera `BIN-OP-NATIVE-INSTRUCTION` `#xF03A`), high-level authoring emitter, `inspect-container` metadata, lossless `unbin` + `--forms`/`--disasm-only`/`--summary`/`--fn` views, and 0-diff round-trip serializer |
| `:vlod` / `:ilod` | OpenGenera `.VLOD` (VLM V1/V2) & Ivory `.ILOD` worlds | Auto-detected by `0xA38A8988`/`0x88898AA3` (`.vlod`) and `0x634A4948` (`.ilod`); parses Ivory-paged headers, base/incremental sysout UIDs, wired/unwired load maps, targeted `--vma`/`--count` slice disassembly, and synthetic round-trip serialization |

---

## 6. FrameThrower 56-Bit ASQ Microcode Disassembler (`ivasm disasm-asq`)

[`tools/ivasm/src/arch/framethrower/xl8000.lisp`](../tools/ivasm/src/arch/framethrower/xl8000.lisp) implements a full 56-bit microcode disassembler and `.ibin`/`.sync` record extractor for the **Symbolics FrameThrower Photon (`PCBA 170857`)** graphics sequencer, cross-validated against Weitek XL-8000/XL-8236/XL-8237 manuals and authentic Genera 8.3 FrameThrower microcode:

- **56-Bit Microinstruction Split**:
  - **Bank 0 (`32 bits`)**: **Weitek `XL-8136` Program Sequencing Unit (PSU)** (`<31:24>` sequencer opcode or long 24/28-bit branch/call/intrasystem transfer) executing in parallel with the **Weitek `XL-8137` 32-bit Integer Processing Unit (IPU)** (`<23:0>` ALU, shift/extract, address-gen, load/store, register-bank swap, and 4-way `FPCN` condition-input polling via `uCBUS<20:19>` covering P3 Src/Dst, Diff Eng sign, and the optional TI `TMS34082` FPU `COINT` pin; the `TMS34082` itself executes host-independently from the 32 KW Scratchpad).
  - **Bank 1 (`24 bits`)**: Photon horizontal control word. Current `xl8000.lisp` emits compact inline tags (`mem-rd` `<19>`, `mem-wr` `<18>`, `diff-step` `<17>`, `dp-addr-step` `<16>`, `agen` `<21:20>`, `asq-aux` `<23>`, `b22` `<22>`, `pix` `<15:7>`, `draw-inc` `<6>`, and `dp` `<5:0>`); aligning these mnemonics to the primary Photon hardware bitfields (`uALT-AD-BUS-ADDR<23>`, spare `<22>`, `uADDR-GEN<21>`, `uMISC<20:18>`, `uDIFF-ENG<17>`, `uDP-ADDR-GEN<16>`, `uPIXEL-PIPE<15:14>`, `uPIXEL-PATH<13:7>`, `uNO-PREEMPT<6>`, `uMEM/DP<5:0>`) is tracked as Gate 0 in [`docs/designs/framethrower-lle-design.md`](designs/framethrower-lle-design.md).
- **Verified `brc` / `endloop` Condition Polarity**: Short conditional forward branches (`01 c imm5`) and loop-termination ops (`#x08`/`#x0C`) follow the XL-8236 rule **`c=0` branches/ends on condition false** (`bf`, `bfpf`, `endloop.f`, `endloop.fpf`) and **`c=1` on condition true** (`bt`, `bfpt`, `endloop.t`, `endloop.fpt`), confirmed directly against `PHOTON-DIAGNOSTICS:Ucode-Cond-Bit-Test` and `Ext4-Interrupt-Test`.
- **Symbolic ASQ External Registers & Branch Targets**: Resolves `XL-8136` internal registers (`.tim`, `.ssr`, `.iea`, `.ifa`, `.brk`, `.ibr`), Symbolics **Photon ASQ companion ASIC** external registers (`asq:sync-control`, `asq:sync-timing`, `asq:blank-timing`, `asq:diff-op0`/`diff-acc`/`diff-op1`, `asq:addr-gen-*`, `asq:dp-addr-*`, `asq:fg-*`, `asq:pix-mult-*`, `asq:soft-matte-sum`, `asq:bus-comm`, `asq:ila`), and embedded record symbol tables for branch/call targets.
- **100% Verified Coverage**:
  - **`microload-74.ibin`**: **`153,198 / 153,198` words (`0` unknown)** across all **`344`** microcode records (including `29,879` words in Rev-2 `Photon-Main` record 75 and all `248` `PHOTON-DIAGNOSTICS` records).
  - **`i328-framethrower.sync.~1~`**: **`418 / 418` words (`0` unknown)** across all monitor sync programs.

See [`docs/hardware-reference/07-vme-color-graphics.md`](hardware-reference/07-vme-color-graphics.md) for the complete Photon `PCBA 170857` hardware BOM and ASQ microarchitecture reference.

---

## 7. Verification & Test Suites

Run the full multi-CL and cross-implementation test matrix from [`tools/ivasm/Makefile`](../tools/ivasm/Makefile):

```bash
# Default suite: SBCL unit tests (28/28) + CLI suite (34/34) + Golden C<->CL (304/304)
make -C tools/ivasm test

# Run individual CL runtime suites (28/28 unit tests each)
make -C tools/ivasm test-sbcl
make -C tools/ivasm test-ecl
make -C tools/ivasm test-clisp

# CLI flag, mutual-exclusion, inspect, and unbin view tests (34/34)
make -C tools/ivasm test-cli

# 304-case C (emu/src/cpu/ivory_disasm.c) <-> CL syntax & encoding cross-check
make -C emu tests-build
make -C tools/ivasm test-golden-c

# Byte-exact 0-diff round-trip checks against local PROM/.fep/.flod/.ibin/.sync media (34/34)
make -C tools/ivasm test-real-media

# Full local Genera .ibin/.sync corpus round-trip gate (1,354/1,354, 0 diffs)
make -C tools/ivasm test-ibin-corpus
```

- **`test-sbcl` / `test-ecl` / `test-clisp` (`28/28`)**: verifies 40-bit word encoding, halfword packing, CDR-Jump, fullword calls, branch fixups, immediate signedness sync, macro expansion, disassembler annotation hooks, FrameThrower Weitek `XL-8136`/`XL-8137` + Bank 1 ASQ decoding (`brc`/`endloop` polarity, Photon ASQ external registers, and real `microload-74.ibin` / `i328-framethrower.sync.~1~` checks when present), `:ifep-prom` / `:ifep-fep` / `:ifep-flod` / `:ibin-fasl` containers, `inspect-container` package ergonomics, and `unbin` views/filters with zero SBCL warnings.
- **`test-cli` (`34/34`)**: runs `tests/test-cli.sh` against `bin/ivasm`, testing `--help`, mutually exclusive view flag errors (exit `2`), `inspect` on `.ibin`/`.sync.~1~`, and `unbin --forms` / `--disasm-only` / `--summary` / `--fn` / `--no-annotate`.
- **`test-golden-c` (`304/304`)**: executes `emu/build/test_disasm --emit-golden` to export 304 representative Ivory instructions in canonical Lisp S-expression form and confirms `tools/ivasm/` reassembles every single one back to the exact original 40-bit word.
- **`test-real-media` & `test-ibin-corpus`**: automatically skip absent git-ignored media and verify 0-byte-diff round-trips on locally present Boot PROM dumps, `.fep` kernels, `.flod` overlays, FrameThrower `.ibin` + `.sync.~1~` files (plus `<1s` `microload-74.ibin --summary` performance), and the full Genera `.ibin`/`.sync` corpus.
