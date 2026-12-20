# Making a Genera 8.3 Distribution Tape (External Patches + `IVPV` / `IVFB` Drivers)

This guide walks through using **Genera 8.3 itself** (its System Construction Tool `SCT` and `Distribute Systems` facility) to author, compile, package, and verify a native Genera Release 7/8 Distribution Tape containing:

1. **`XL1200-Emu`** — the MIT-licensed emulator support system from [`lisp/xl1200-emu/`](../lisp/xl1200-emu/) providing the **`IVPV`** paravirtual board driver (idle yield, uncaptured multi-head mouse, bidirectional RPC, `HOST:` DMA filesystem, clipboard, and wall-clock sync) and the **`IVFB`** multi-head linear color framebuffer driver.
2. **`XL1200-Patches`** (plus optional **`XL1200-Xlib-Patches`** and **`XL1200-Big-LMFS-Patch`**) — SCT systems that compile and load the XL1200-applicable Genera 8.3 community patches from `patches/external/` (`LispEngineer/genera-patches` and `LispEngineer/genera-src`).

Authoring the distribution inside Genera compiles fresh Ivory `.IBIN` binaries with Genera's own compiler and writes an authentic `EMBEDDED-LENGTH-STREAM` volume (either to a SCSI SIMH `.tap` tape or to a disk-backed `.TAPE` file) that any Genera 8.3 XL1200 or emulator can restore with `Restore Distribution`.

> [!NOTE]
> If you only need a quick host-built source/bootstrap tape without running `Distribute Systems` interactively, use [`scripts/build-xl1200-patch-tape.sh`](../scripts/build-xl1200-patch-tape.sh) (documented in [Genera Distribution Media](genera-distribution-media.md)). You can also use that script in Step 1 below to stage the source files into Genera's LMFS before compiling and re-exporting a binary+source distribution tape from inside Genera.

---

## 1. Prerequisites & Host Preparation

### 1.1 Ensure `patches/external/` Is Populated
`patches/external/` is git-ignored. If it is not yet cloned on your host, fetch the pinned commits of `LispEngineer/genera-patches` and `LispEngineer/genera-src`:

```bash
# Option A: Let the helper script fetch the pinned commits automatically
./scripts/build-xl1200-patch-tape.sh --fetch --create-fep-disk patches/build/stage-fep.raw

# Option B: Clone manually at the pinned commits
mkdir -p patches/external
git clone https://github.com/LispEngineer/genera-patches.git patches/external/lisp-engineer-genera-patches
git -C patches/external/lisp-engineer-genera-patches checkout --detach 0eaf0cff00114d29513a1b5c9c6a80e404976bb3
git clone https://github.com/LispEngineer/genera-src.git patches/external/lisp-engineer-genera-src
git -C patches/external/lisp-engineer-genera-src checkout --detach 5890d062a23c1c9fd65cb3422ad2c121c82d86e0
```

### 1.2 Create a Blank Output Tape (for SCSI Tape Distribution)
If you want Genera to write directly to a SCSI tape image (SIMH `.tap` format), create a blank writable `.tap` file on the host:

```bash
# Using ivory-fep-convert directly:
./emu/build/ivory-fep-convert --create-tape patches/build/xl1200-dist.tap

# Or using the disk helper script:
./scripts/xl1200-disk.sh create xl1200-dist --type tape
```

### 1.3 Launch the XL1200 Emulator with the Tape Attached Read-Write
Attach the blank `.tap` image on SCSI target 5 with `:rw` (read-write) so Genera's tape drive (`CART` / `LOCAL|CART0:`) can write to it. Enable `--vme-ivpv` and `--vme-ivfb` if you also want to verify the `IVPV` and `IVFB` drivers live in the same session:

```bash
./emu/build/ivory-xl1200 \
  --scsi-disk 0:path/to/your-genera-disk.raw:rw \
  --scsi-disk 1:patches/build/stage-fep.raw:ro \
  --scsi-tape 5:patches/build/xl1200-dist.tap:rw \
  --vme-ivpv \
  --vme-ivfb:1
```

> [!TIP]
> If you prefer writing to a **disk-backed distribution file** (for example `FEP7:>XL1200-DIST.TAPE`) instead of a SCSI tape, you do not need `--scsi-tape`. You can also copy between disk and SCSI tape inside Genera at any time using `(dis::copy-distribution-tape)`.

---

## 2. Inventory of What Goes on the Tape

### 2.1 System 1: `XL1200-Emu` (`IVPV` + `IVFB` Drivers)
Source directory on host: [`lisp/xl1200-emu/`](../lisp/xl1200-emu/)  
Logical directory in Genera: `SYS:XL1200-EMU;` (with locator `SYS:SITE;XL1200-EMU.SYSTEM`)

| File (compile/load order) | Role |
| :--- | :--- |
| `pkgdcl.lisp` | Defines the `XL1200-EMU` package and exports all `IVPV` and `IVFB` symbols. |
| `pv-defs.lisp` | VME A32 register constants (`IVPV` at `#xFE000000`, `IVFB` VRAM at `#xF8000000`, `IVFB` control/cursor SRAM at `#xFA000000`) and shared structs. |
| `pv-wired.lisp` | Wired DMA area allocation (`*pv-wired-dma-area*`) and wired interrupt handler (`si:defwiredfun`, 29-bit fixnum safe). |
| `ivpv.lisp` | `IVPV` board probe, idle yield (`process::idle-poll-wait-functions` advice), uncaptured multi-head mouse, host clock sync, and clipboard helpers. |
| `pv-rpc.lisp` | Bidirectional Solstice/UX-style VME RPC transport (`PV-VME-TRANSPORT-AGENT`) and sidecar dispatch. |
| `pv-host-fs.lisp` | Zero-copy DMA `HOST:` filesystem (`fs:file-access-path`) over `IVPV` RPC. |
| `ivfb.lisp` | Decoupled `IVFB` multi-head linear color framebuffer driver (`8-bpp` CLUT / `32-bpp` truecolor, `32x32` ARGB32 hardware cursor, `IVFB-COLOR-SCREEN`). |
| `commands.lisp` | Command Processor commands (`Show Emulator Status`, `Set Emulator Idle Yield`, `Set Emulator Mouse Mode`, `Sync Emulator Time`, `Sync Emulator Clipboard`, `Show Emulator RPC Status`, `Reset Emulator RPC`, `Test Emulator Host Filesystem`, `Show Emulator Color Heads`, `Configure Emulator Color Head`) and `:warm` initialization. |

*(Optional: `lisp/xl1200-emu/framethrower-hd-sync.lisp` provides 1920×1080p / 1920×1200p sync programs for FrameThrower Photon Rev 2 and requires the `Color` and `FrameThrower` systems to be loaded first, so it is kept separate from `XL1200-Emu`.)*

### 2.2 System 2: `XL1200-Patches` (Curated Patches from `patches/external/`)
Logical directory in Genera: `SYS:XL1200-PATCHES;` (with locator `SYS:SITE;XL1200-PATCHES.SYSTEM`)

| Group | File | Source in `patches/external/` | Notes |
| :--- | :--- | :--- | :--- |
| **Loader** | `LOADER.LISP` | *(authored in Step 1)* | Provides `(xl1200-patches:install ...)` and `(xl1200-patches:export-binary-distribution)`. |
| **Tier 1** | `Y2K-FIX.LISP` | `lisp-engineer-genera-patches/xl1201/y2k-fix.lisp` | Fixes both `TIME:READ-CALENDAR-CLOCK` (2-digit RTC rollover) and `TV:NWATCH-WHO-FUNCTION` (Who-Line 2-digit year). Supersedes `calendar-clock-y2k-fix.lisp`. |
| **Tier 1** | `COMM-CHIP-HUNG-FIX.LISP` | `lisp-engineer-genera-patches/xl1201/comm-chip-hung-fix.lisp` | Prevents `NETI:82586-SET-SCB-COMMAND` and Ethernet interrupt handler from signaling fatal `ferror` on transient 82586 hangs. |
| **Tier 1** | `FEPFS-PATCH.LISP` | `lisp-engineer-genera-patches/xl1201/fepfs-patch.lisp` | Makes FEPFS `byte-length` unsigned (fixes >16 MiB / large disk FEPFS files). **Contains raw LispM `0x1C` (`≤`) and `0x1D` (`≥`) bytes.** |
| **Tier 1** | `COPY-WORLD-PATCH.LISP` | `lisp-engineer-genera-patches/xl1201/copy-world-patch.lisp` | Handles zero / non-fixnum byte lengths in `SI:RECEIVE-BAND-WITH-RETRY` and `SI:BASE-DISK-STREAM`. |
| **Tier 1** | `NEWER-FTP-PATCH.LISP` | `lisp-engineer-genera-patches/xl1201/newer-ftp-patch.lisp` | Fixes FTP server pathname parsing for FEP/host colons and tracks last host seen. Supersedes `new-ftp-fep-patch.lisp`. |
| **Tier 1** | `PW-DISABLE-PATCH.LISP` | `lisp-engineer-genera-src/nfs/pw-disable-patch.lisp` | Disables NFS password prompting where incompatible with modern Unix NFS servers. |
| **Tier 2** | `SHOW-FILE-WITH-LINE-NUMBERS.LISP` | `lisp-engineer-genera-patches/xl1201/show-file-with-line-numbers.lisp` | Adds line-numbered file display utility. |
| **Tier 2** | `TAPE-SIMULATION.LISP` | `lisp-engineer-genera-patches/xl1201/tape-simulation.lisp` | Simulated disk-backed tape stream; **must be compiled/loaded in the `USER` package** and before `TAPE-SPEC-PATCH`. |
| **Tier 2** | `TAPE-SPEC-PATCH.LISP` | `lisp-engineer-genera-patches/xl1201/tape-spec-patch.lisp` | Integrates `simulated=<dir>` into Genera tape specs; depends on `TAPE-SIMULATION`. |
| **Tier 2** | `Y2K-PARSER.LISP` | `lisp-engineer-genera-src/xl/y2k-parser.lisp` | Fixes NFILE 3-digit year parsing in `SYS:IO;OPEN.LISP`. **Wrap with `SCT:BEGIN-PATCH-SECTION` header** (see Step 1.2) and preserve raw LispM `0x1C` bytes. |
| **Examples** | `EXAMPLES;KBD-REPEAT.LISP`<br>`EXAMPLES;LISPM-INIT.LISP`<br>`EXAMPLES;LMFS-BACKUP-TO-LINUX.TEXT` | `xl1201/kbd-repeat.lisp`<br>`xl/lispm-init.lisp`<br>`xl1201/lmfs-backup-to-linux.text` | Non-compiled reference files (`:type :lisp-example` / `:text`). |

### 2.3 Optional Systems (Opt-In)
Keeping these as separate SCT systems lets target machines load them only when needed (for example, `XL1200-Xlib-Patches` requires the X11/CLX system to be present):

- **`XL1200-Xlib-Patches`** (`SYS:SITE;XL1200-XLIB-PATCHES.SYSTEM`, `SYS:XL1200-PATCHES;XLIB-SYSDCL.LISP`):
  - `lisp-engineer-genera-src/x11/xlib-patch.lisp` (CLX `set-modifier-mapping` no-op patch)
  - `lisp-engineer-genera-src/x11/set-x-kb-map.lisp` (`Set X Keyboard Mapping` CP command)
- **`XL1200-Big-LMFS-Patch`** (`SYS:SITE;XL1200-BIG-LMFS-PATCH.SYSTEM`, `SYS:XL1200-PATCHES;BIG-LMFS-SYSDCL.LISP`):
  - `lisp-engineer-genera-patches/xl1201/big-lmfs-file-patch.lisp` (31-bit relative address field in LMFS `block-check-words`)

### 2.4 What Is Excluded from `patches/external/` (and Why)
Not every file in `patches/external/` should be loaded on a standalone XL1200 running Genera 8.3:

| File(s) in `patches/external/` | Reason Excluded by Default |
| :--- | :--- |
| `xl1201/calendar-clock-y2k-fix.lisp` | Strictly superseded by `xl1201/y2k-fix.lisp` (which includes the exact same `TIME:READ-CALENDAR-CLOCK` patch plus the Who-Line fix). |
| `xl1201/new-ftp-fep-patch.lisp` | Strictly superseded by `xl1201/newer-ftp-patch.lisp`. |
| `macivory/*` | Duplicates of `xl1201/` patches, plus `load-9g-disk.lisp` (a MacIvory-specific disk migration script). |
| `xl1201/arkimage-motion-menus-patch.lisp` | Targets Genera 8.1.1 ArkImage / S-Paint (`PAINT:IMAGE-OPERATIONS`), not stock Genera 8.3. |
| `xl1201/quickdraw-patch-for-pict.lisp` | Targets MacIvory QuickDraw (`SYS:EMBEDDING;MACIVORY;UI;QUICKDRAW.LISP`). |
| `xl1201/exabyte-variable-record-patch.lisp` | Sets physical Exabyte 8mm SCSI tape drives to variable block mode (`Set Tape Block Size`). Add it to `XL1200-Patches` only if targeting a real Exabyte drive. |
| `xl1201/doc-on-cd-host.lisp`, `doc-on-local-host.lisp`, `translations.lisp` | Hardcoded site-specific `SYS:` / `Joshua:` / `Graphics:` logical pathname translations for another site's hosts (`DIS-SYS-HOST`, `DIS-LOCAL-HOST`). |
| `lisp-engineer-genera-src/{clim,gczm,macivory,wasd,x11/*xquartz*,x11/*vnc*}` | Standalone demos (`puzzle-dpf`), Z-machine interpreter (`gczm`), Apple/XQuartz/VNC host keymaps, and SVG keyboard artwork rather than Genera system patches. |

---

## 3. Step 1 — Stage Sources and System Definitions into Genera (`SYS:`)

Choose **either** the fast staging path (Method A) or the fully manual path (Method B).

### Method A (Recommended): Stage Sources via the Bootstrap FEPFS Disk
Building a temporary staging disk on the host handles Unix-to-LispM text translation (`0x0A -> 0x8D`, preserving raw `0x1C`/`0x1D` bytes) and wraps `y2k-parser.lisp` with its `SCT:BEGIN-PATCH-SECTION` header automatically:

1. On the host:
   ```bash
   ./scripts/build-xl1200-patch-tape.sh --create-fep-disk patches/build/stage-fep.raw
   ```
2. Attach `patches/build/stage-fep.raw` as SCSI target 1 (`FEP8:`) and boot Genera.
3. In a Genera Lisp Listener, restore the staged source tree into `SYS:SITE;`, `SYS:XL1200-EMU;`, and `SYS:XL1200-PATCHES;`:
   ```text
   Restore Distribution :Use Disk Yes :Menu No :Skip Restoration Yes
   ```
   When prompted for the disk file pathname, enter:
   ```text
   FEP8:>PATCHES.TAPE
   ```
   *(Alternatively, `(load "FEP8:>INSTPTCH.LISP")` restores the files, compiles `XL1200-Emu`, and compiles/loads Tier 1 & Tier 2 patches in one step—letting you jump straight to Step 3.)*

### Method B (Manual): Copy Sources & Author `.system` / `SYSDCL.LISP` Inside Genera

If you are staging files manually (over `HOST:`, FTP, NFS, or `ivory-fep-convert --inject --text`):

1. **Create the LMFS directories** in the Genera Command Processor:
   ```text
   Create Directory SYS:XL1200-EMU;
   Create Directory SYS:XL1200-PATCHES;
   Create Directory SYS:XL1200-PATCHES;EXAMPLES;
   ```
2. **Copy all source files** from `lisp/xl1200-emu/` into `SYS:XL1200-EMU;` and from `patches/external/` into `SYS:XL1200-PATCHES;` (and `SYS:XL1200-PATCHES;EXAMPLES;`).
   - When copying via `ivory-fep-convert --inject`, always pass `--text` for `.lisp`, `.system`, and `.text` files so LF (`0x0A`) becomes LispM Return (`0x8D`) while raw `0x1C` (`≤`) and `0x1D` (`≥`) bytes remain intact.
   - **Important for `Y2K-PARSER.LISP`**: Replace line 1 of `patches/external/lisp-engineer-genera-src/xl/y2k-parser.lisp` with an authentic Genera private patch header (keeping the rest of the file's bytes untouched):
     ```lisp
     ;;; -*- Mode: LISP; Syntax: Common-Lisp; Package: USER; Base: 10; Patch-File: T -*-
     (SCT:FILES-PATCHED-IN-THIS-PATCH-FILE "SYS:IO;OPEN.LISP")
     (SCT:NOTE-PRIVATE-PATCH "Genera 8.3 NFILE Y2K 3-digit year parser")
     (SCT:BEGIN-PATCH-SECTION)
     (SCT:PATCH-SECTION-SOURCE-FILE "SYS:IO;OPEN.LISP")
     (SCT:PATCH-SECTION-ATTRIBUTES "-*- Mode: LISP; Syntax: Zetalisp; Package: FILE-SYSTEM; Base: 8 -*-")
     ```
3. **Create the `.system` locator files in `SYS:SITE;`** (using Zmacs `c-X c-F`):

   `SYS:SITE;XL1200-EMU.SYSTEM`:
   ```lisp
   ;;; -*- Mode: LISP; Syntax: Common-lisp; Package: USER; Base: 10 -*-
   (sct:set-system-source-file "XL1200-Emu" "SYS:XL1200-EMU;SYSDCL.LISP")
   ```

   `SYS:SITE;XL1200-PATCHES.SYSTEM`:
   ```lisp
   ;;; -*- Mode: LISP; Syntax: Common-lisp; Package: USER; Base: 10 -*-
   (sct:set-system-source-file "XL1200-Patches" "SYS:XL1200-PATCHES;SYSDCL.LISP")
   ```

   `SYS:SITE;XL1200-XLIB-PATCHES.SYSTEM`:
   ```lisp
   ;;; -*- Mode: LISP; Syntax: Common-lisp; Package: USER; Base: 10 -*-
   (sct:set-system-source-file "XL1200-Xlib-Patches" "SYS:XL1200-PATCHES;XLIB-SYSDCL.LISP")
   ```

   `SYS:SITE;XL1200-BIG-LMFS-PATCH.SYSTEM`:
   ```lisp
   ;;; -*- Mode: LISP; Syntax: Common-lisp; Package: USER; Base: 10 -*-
   (sct:set-system-source-file "XL1200-Big-LMFS-Patch" "SYS:XL1200-PATCHES;BIG-LMFS-SYSDCL.LISP")
   ```

4. **Verify or create the `sct:defsystem` files**:

   `SYS:XL1200-EMU;SYSDCL.LISP` (already present in `lisp/xl1200-emu/sysdcl.lisp`):
   ```lisp
   ;;; -*- Mode: LISP; Syntax: Common-lisp; Package: USER; Base: 10 -*-
   (sct:defsystem xl1200-emu
       (:pretty-name "XL1200 Emulator Support"
        :default-pathname "SYS:XL1200-EMU;"
        :maintain-journals nil
        :patchable nil
        :distribute-sources t
        :distribute-binaries t)
     (:serial
       "pkgdcl"
       "pv-defs"
       "pv-wired"
       "ivpv"
       "pv-rpc"
       "pv-host-fs"
       "ivfb"
       "commands"))
   ```

   `SYS:XL1200-PATCHES;SYSDCL.LISP`:
   ```lisp
   ;;; -*- Mode: LISP; Syntax: Common-lisp; Package: USER; Base: 10 -*-
   (sct:defsystem xl1200-patches
       (:pretty-name "XL1200 Curated Genera 8.3 Patches"
        :default-pathname "SYS:XL1200-PATCHES;"
        :maintain-journals nil
        :patchable nil
        :distribute-sources t
        :distribute-binaries t
        :source-category :basic)
     (:module loader
      ("loader"))
     (:module tier1
      ("y2k-fix"
       "comm-chip-hung-fix"
       "fepfs-patch"
       "copy-world-patch"
       "newer-ftp-patch"
       "pw-disable-patch"))
     (:module tier2-pre
      ("show-file-with-line-numbers"
       "tape-simulation"))
     (:module tier2-post
      ("tape-spec-patch"
       "y2k-parser")
      (:in-order-to (:compile :load) (:load tier2-pre)))
     (:module example-lisp
      ("SYS:XL1200-PATCHES;EXAMPLES;KBD-REPEAT.LISP"
       "SYS:XL1200-PATCHES;EXAMPLES;LISPM-INIT.LISP")
      (:type :lisp-example))
     (:module example-text
      ("SYS:XL1200-PATCHES;EXAMPLES;LMFS-BACKUP-TO-LINUX.TEXT")
      (:type :text)))
   ```

   `SYS:XL1200-PATCHES;XLIB-SYSDCL.LISP`:
   ```lisp
   ;;; -*- Mode: LISP; Syntax: Common-lisp; Package: USER; Base: 10 -*-
   (sct:defsystem xl1200-xlib-patches
       (:pretty-name "XL1200 X11/CLX Optional Patches"
        :default-pathname "SYS:XL1200-PATCHES;"
        :maintain-journals nil
        :patchable nil
        :distribute-sources t
        :distribute-binaries t
        :source-category :basic)
     (:serial
       "xlib-patch"
       "set-x-kb-map"))
   ```

   `SYS:XL1200-PATCHES;BIG-LMFS-SYSDCL.LISP`:
   ```lisp
   ;;; -*- Mode: LISP; Syntax: Common-lisp; Package: USER; Base: 10 -*-
   (sct:defsystem xl1200-big-lmfs-patch
       (:pretty-name "XL1200 Big LMFS Optional Patch"
        :default-pathname "SYS:XL1200-PATCHES;"
        :maintain-journals nil
        :patchable nil
        :distribute-sources t
        :distribute-binaries t
        :source-category :basic)
     (:serial
       "big-lmfs-file-patch"))
   ```

   *(Why `:maintain-journals nil` and `:patchable nil`? These are self-contained add-on systems rather than journaled Symbolics release subsystems, so SCT does not try to allocate or require `SYS:PATCH;` journal directories when compiling or distributing them.)*

---

## 4. Step 2 — Register, Compile, and Verify the Systems in Genera

Before running `Distribute Systems`, register the `.system` pointers and compile every system so Genera writes fresh `.IBIN` binaries alongside the `.LISP` sources in `SYS:XL1200-EMU;` and `SYS:XL1200-PATCHES;`.

### 4.1 Register the System Pointers
In a Genera Lisp Listener:

```lisp
(dolist (ptr '("SYS:SITE;XL1200-EMU.SYSTEM"
               "SYS:SITE;XL1200-PATCHES.SYSTEM"
               "SYS:SITE;XL1200-XLIB-PATCHES.SYSTEM"
               "SYS:SITE;XL1200-BIG-LMFS-PATCH.SYSTEM"))
  (load ptr :verbose t))
```

### 4.2 Compile and Test `XL1200-Emu` (`IVPV` + `IVFB`)
In the Genera Command Processor:

```text
Compile System XL1200-Emu :Recompile Yes :Reload Yes :Query No
```

Verify that both drivers initialized cleanly:

```text
Show Emulator Status
Show Emulator Color Heads
```

You should see `IVPV` detected at `#xFE000000` (with idle yield enabled, plus RPC / mouse / `HOST:` status) and, when `--vme-ivfb` is enabled, `IVFB` detected at `#xFA000000` with its configured head count.

### 4.3 Compile and Load the External Patch Systems
Private patch files intentionally redefine functions in core Genera packages (`TIME`, `TV`, `NETI`, `SI`, `TCP`, `RPC`, `FILE-SYSTEM`, `LMFS`), so compiling them with default settings prompts on every redefinition.

- **If you staged `SYS:XL1200-PATCHES;LOADER.LISP`** (Method A), load it and let it bind `sys:inhibit-fdefine-warnings` to `:just-warn` while compiling fresh `.IBIN`s in dependency order:
  ```lisp
  (load "SYS:XL1200-PATCHES;LOADER.LISP")

  ;; Force-compile XL1200-Emu + Tier 1 & Tier 2 patches:
  (xl1200-patches:install :emu nil :patches t :tier2 t :compile :force)

  ;; Optional: also compile Big-LMFS and (if X11/CLX is loaded) Xlib patches
  (xl1200-patches:install :emu nil :patches nil :big-lmfs t :compile :force)
  ;; (xl1200-patches:install :emu nil :patches nil :xlib t :compile :force)
  ```
- **If you are compiling directly via SCT without `LOADER.LISP`**, bind `sys:inhibit-fdefine-warnings` first:
  ```lisp
  (let ((sys:inhibit-fdefine-warnings :just-warn))
    (sct:compile-system "XL1200-Patches" :recompile t :reload t :query :no-confirm :load-patches nil)
    (sct:compile-system "XL1200-Big-LMFS-Patch" :recompile t :reload t :query :no-confirm :load-patches nil)
    ;; Only if X11/CLX is loaded in this world:
    ;; (sct:compile-system "XL1200-Xlib-Patches" :recompile t :reload t :query :no-confirm :load-patches nil)
    )
  ```

Check that every `.LISP` module now has a matching `.IBIN` file:

```text
Show Directory SYS:XL1200-EMU;*.IBIN
Show Directory SYS:XL1200-PATCHES;*.IBIN
```

---

## 5. Step 3 — Build the Distribution Tape Inside Genera

Genera's `Distribute Systems` command writes a Release 7/8 `EMBEDDED-LENGTH-STREAM` distribution volume containing the `.SYSTEM` locators, `SYSDCL.LISP` definitions, `.LISP` sources, and compiled `.IBIN` binaries.

### 5.1 Option A: Command Processor (`Distribute Systems`)

#### Write directly to a SCSI Tape (SIMH `.tap` on target 5)
```text
Distribute Systems XL1200-Emu, XL1200-Patches, XL1200-Xlib-Patches, XL1200-Big-LMFS-Patch :Default Version Newest :File Types Both :Use Disk No :Include Patches No :Include Components No :Query Confirm-Only
```

> [!IMPORTANT]
> Always pass **`:Default Version Newest`** (or specify `XL1200-Emu Newest, ...`) for systems defined with `:maintain-journals nil`. The default for `Distribute Systems` is `:Released`, which expects a released journal version.

If you have multiple tape drives configured, also pass `:Tape Spec <spec>` (press `<Help>` at the keyword prompt to see your configured tape drive specs).

#### Write to a Disk-Backed Distribution File (`.TAPE`)
To write a single portable `.TAPE` file on FEPFS or LMFS instead of a SCSI tape:

```text
Distribute Systems XL1200-Emu, XL1200-Patches, XL1200-Xlib-Patches, XL1200-Big-LMFS-Patch :Default Version Newest :File Types Both :Use Disk Yes :Include Patches No :Include Components No :Query Confirm-Only
```

When prompted for the output pathname, enter a path such as `FEP7:>XL1200-DIST.TAPE` (or a path on `HOST:` if `XL1200-Emu`'s `HOST:` filesystem is mounted).

### 5.2 Option B: Interactive Dynamic Windows Menu
If you prefer reviewing every file and option visually before writing:

```text
Distribute Systems XL1200-Emu, XL1200-Patches, XL1200-Xlib-Patches, XL1200-Big-LMFS-Patch :Default Version Newest :File Types Both :Menu Yes
```

In the **Distribute Systems** frame:
1. Verify all systems appear in the systems list with version `Newest` and `Sources` + `Binaries` enabled.
2. Choose **Tape** (or **Disk**) as the output medium and confirm the tape spec or disk pathname.
3. Click **Write Tape** (or press `<End>`) and confirm when prompted.

### 5.3 Option C: Programmatic Lisp Helper
If `SYS:XL1200-PATCHES;LOADER.LISP` is loaded, you can run the built-in wrapper around `dis::write-distribution-on-tape`:

```lisp
;; Write to SCSI tape (SIMH .tap):
(xl1200-patches:export-binary-distribution :use-disk nil)

;; Or write to a disk-backed .TAPE file:
(xl1200-patches:export-binary-distribution :use-disk t)

;; Or distribute only XL1200-Emu and XL1200-Patches:
(xl1200-patches:export-binary-distribution
  :systems '("XL1200-Emu" "XL1200-Patches")
  :use-disk nil)
```

### 5.4 Copying Between Disk `.TAPE` and SCSI Tape Inside Genera
If you created a disk-backed `.TAPE` first and want Genera to duplicate it onto a SCSI tape (or vice versa):

```lisp
(dis::copy-distribution-tape)
```

Select `:disk` or `:tape` for source and destination in the `Accepting Values` dialog.

---

## 6. Step 4 — Verify the Distribution Tape

Always verify the newly written tape before ejecting or distributing it.

### 6.1 Inspect the Tape Catalog
```text
;; For SCSI tape:
Show Distribution Directory :Use Disk No

;; For disk-backed .TAPE:
Show Distribution Directory :Use Disk Yes
```

Confirm that:
- All intended systems (`XL1200-Emu`, `XL1200-Patches`, and any optional systems) are listed under **Systems on this tape**.
- Every `.SYSTEM`, `.LISP`, and compiled `.IBIN` file appears with its expected `SYS:SITE;`, `SYS:XL1200-EMU;`, or `SYS:XL1200-PATCHES;` logical pathname.

### 6.2 Verify Media Integrity
```text
;; For SCSI tape:
Verify Distribution :Use Disk No

;; For disk-backed .TAPE:
Verify Distribution :Use Disk Yes
```

`Verify Distribution` reads every embedded-length block on the tape from start to end and checks framing and record lengths without modifying files on disk.

---

## 7. Step 5 — Restoring the Tape on a Target Genera 8.3 Machine

On any target XL1200 (real hardware or emulator) with the distribution tape attached on SCSI target 5 (or the `.TAPE` file on `FEP7:` / `FEP8:`):

1. **Restore the files into `SYS:`**:
   ```text
   ;; Interactive menu (lets you pick specific systems or files):
   Restore Distribution :Use Disk No :Menu Yes

   ;; Non-interactive restore of everything (skipping existing versions):
   Restore Distribution :Use Disk No :Menu No :Skip Restoration Yes
   ```
   *(Pass `:Use Disk Yes` if restoring from a disk-backed `.TAPE` file.)*

2. **Load `XL1200-Emu` (`IVPV` + `IVFB`)**:
   ```lisp
   (load "SYS:SITE;XL1200-EMU.SYSTEM")
   ```
   Then in the Command Processor:
   ```text
   Load System XL1200-Emu
   ```
   Because compiled `.IBIN` binaries are already on the tape, `Load System` loads them immediately without recompiling.

3. **Load the external patches**:
   ```lisp
   (load "SYS:XL1200-PATCHES;LOADER.LISP")

   ;; Load precompiled Tier 1 + Tier 2 patches (skipping XL1200-Emu since it is already loaded):
   (xl1200-patches:install :emu nil :patches t :tier2 t :compile nil)

   ;; Optional systems, if desired:
   ;; (xl1200-patches:install :emu nil :patches nil :xlib t :compile nil)
   ;; (xl1200-patches:install :emu nil :patches nil :big-lmfs t :compile nil)
   ```

4. **Verify and save an incremental world**:
   ```text
   Show Emulator Status
   Show Emulator Color Heads
   Save World Incremental FEP7:>Inc-XL1200-Patched.ilod
   ```

---

## 8. Troubleshooting & Common Pitfalls

| Symptom | Cause | Fix |
| :--- | :--- | :--- |
| `Distribute Systems` reports no released version for `XL1200-Emu` / `XL1200-Patches` | Default version keyword is `:Released`, but these systems have `:maintain-journals nil`. | Pass `:Default Version Newest` to `Distribute Systems`. |
| SCSI tape write fails with write-protect or I/O error | SIMH `.tap` was attached `:ro` (read-only) or not initialized. | Create a blank tape with `ivory-fep-convert --create-tape` and attach it with `:rw` (`--scsi-tape 5:path.tap:rw`). |
| Reader error or mangled `<=` / `>=` in `FEPFS-PATCH.LISP` or `Y2K-PARSER.LISP` | File was edited or copied through a UTF-8/ASCII filter that altered raw LispM `0x1C` / `0x1D` bytes. | Copy the raw original from `patches/external/` using `ivory-fep-convert --inject --text` (which translates only the 6-byte `si:*unix-translation-table*`) or Method A's staging tape. |
| `Y2K-PARSER.LISP` fails with syntax or package errors | Missing `SCT:BEGIN-PATCH-SECTION` header (`Syntax: Zetalisp; Package: FILE-SYSTEM; Base: 8`). | Wrap `y2k-parser.lisp` with the 6-line SCT private patch header shown in Step 1 (Method B) or use Method A. |
| `TAPE-SPEC-PATCH.LISP` fails to compile or load | `TAPE-SIMULATION.LISP` was not loaded first, or was loaded in the wrong package. | Compile and load `TAPE-SIMULATION.LISP` in package `USER` before `TAPE-SPEC-PATCH.LISP`. |
| `XL1200-Xlib-Patches` fails to compile | X11/CLX (`X-SCREEN` / `XLIB`) is not loaded in the current world. | Omit `XL1200-Xlib-Patches` when compiling in a world without X11/CLX, or distribute it with `:File Types Sources` only. |
| Repeated "redefining function ..." prompts during patch compilation | Genera warns when private patches redefine system functions. | Bind `(let ((sys:inhibit-fdefine-warnings :just-warn)) ...)` or use `(xl1200-patches:install ...)`. |

---

## See Also

- [Genera Distribution Media, CD-ROMs & Disk Image Architecture](genera-distribution-media.md)
- [XL1200 VME Paravirtual Board (`IVPV`) & `IVFB` Specification](genera-pv.md)
- [Genera 8.3 CD-ROM Installation Guide](genera-8.3-cdrom-install.md)
- [Automated Host Patch Tape Builder (`scripts/build-xl1200-patch-tape.sh`)](../scripts/build-xl1200-patch-tape.sh)
