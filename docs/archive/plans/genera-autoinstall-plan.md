# Genera 8.3 Unattended Auto-Installer & Complete Layered Products Guide

> **Status: `[DONE]` (`s7` Scheme Auto-Installer + 1.2G Complete Image Builder)** — [`scripts/build-complete-genera-image.sh`](../../scripts/build-complete-genera-image.sh), [`scripts/run-genera-autoinstall.sh`](../../scripts/run-genera-autoinstall.sh), and [`scripts/genera-autoinstall.scm`](../../scripts/genera-autoinstall.scm). Complements [`scripts/install-genera-8.3-from-cdrom.sh`](../../scripts/install-genera-8.3-from-cdrom.sh) and [`docs/genera-8.3-cdrom-install.md`](../genera-8.3-cdrom-install.md).

**Target Emulator:** C11 XL1200 Emulator (`emu/`)  
**Media Policy:** Requires **user-supplied** Symbolics Boot PROMs (`ivory-fep-roms/fep330/rom.dump` or `115988`+`115989`), Genera 8.3 Master Distribution CD-ROM (`P.N. 995854`), and optional layered-product CD-ROMs (`P.N. 995863`, `P.N. 995865`, `P.N. 995884`). Zero Symbolics binaries or media are distributed with this repository.

---

## 1. Architecture & Multi-Phase Workflow

[`scripts/genera-autoinstall.scm`](../../scripts/genera-autoinstall.scm) drives the unmodified Symbolics Device PROM, CD-ROM `IFEP Kernel`, and Genera 8.3 strictly through authentic hardware interfaces (SLB keyboard/mouse, WD33C93A SCSI with live CD-ROM swaps, SCN68562 DUSCC Ch.B serial, and cold power reset) using the emulator's embedded `s7` Scheme runtime.

To eliminate brittle screen polling or blind sleeps, once Genera 8.3 boots, the installer opens a native Genera serial stream on Merlin DUSCC Channel B (`(serial:make-serial-stream :unit 1 :ascii-characters t :force-output t)`) backed by `--serial-b script` (`emu/wait-serial-text`) and streams structured `XL_BEGIN:<TAG>:<OK|ERR>:<MSG>:XL_END:<TAG>` completion markers, per-tape restore counters, loaded system versions, LMFS free-space metrics, and live network protocol tables back to the host script.

```mermaid
flowchart TD
    S1["Phase 1: Disk Restore (restore)<br/>emu/fep-create (1200 MiB / 512 MiB) -> Device PROM -> CART11: IFEP<br/>Disk Restore 7 (:Paging Space 160000 for 1.2G, :Standalone Site No)"]
    S2["Phase 2: Base World & Patches (lmfs-patches)<br/>Boot Genera-8-3.ilod.1 (--rtc-y2k-shift)<br/>Local LMFS + SYS:/GRAPHICS:/IMAGES:/JOSHUA:/KEE: + FEP8:>INSTPTCH.LISP<br/>(XL1200-EMU + XL1200-PATCHES) -> Save Inc-Base-Patched.ilod"]
    S2B["Phase 2B: Multi-CD-ROM Layered Products (layered)<br/>Boot Inc-Base-Patched.ilod (real-year RTC, y2k-fix active)<br/>CD4 (995854): Color/FrameThrower + C/Fortran/Pascal + optional sources<br/>CD5 swaps: 995863 (Concordia/DNA/Joshua/KEE) -> 995865 (Statice) -> 995884 (CLIM 2.1)<br/>Restore Distribution + Load System -> Save Inc-Complete.ilod"]
    S3["Phase 3: Node Personalization (personalize)<br/>Write standalone-objects.text + Local.boot<br/>(IPv4 + Chaosnet + optional DNA MAC)<br/>Cold reboot into Standalone site -> Save Inc-HOST.ilod"]
    S4["Phase 4: Standalone Verify (verify)<br/>Detach all CD-ROMs & patch disk, real-year RTC<br/>Cold boot -> verify IP/Chaos/DNA, XL1200-EMU, all system versions & disk usage"]

    S1 --> S2 --> S2B --> S3 --> S4
```

---

## 2. One-Command 1.2G Complete Patched + All-Layered-Products Image

[`scripts/build-complete-genera-image.sh`](../../scripts/build-complete-genera-image.sh) builds a complete patched and all-layered-products-installed Genera 8.3 XL1200 system image on a **1.2G (`1200 MiB`)** native FEPFS disk by default:

```bash
# Build complete 1.2G image (rebuilds XL1200 patch tape, installs all 4 CD-ROMs, cold-boot verifies):
./scripts/build-complete-genera-image.sh \
  --disk emu/disks/genera83-complete-1.2g.raw --force

# Build into /tmp with full Genera 8.3 sources & online DOC also restored into local LMFS:
./scripts/build-complete-genera-image.sh \
  --disk /tmp/xl1200-verify/complete-1.2g.raw \
  --with-base-sources --force

# Build a custom product subset (e.g. Color + C/Fortran/Pascal + CLIM 2.1 only):
./scripts/build-complete-genera-image.sh \
  --disk /tmp/genera-dev-1.2g.raw \
  --products color,fpc,clim --force

# Build a reusable un-personalized Inc-Complete.ilod base image for fast multi-node cloning:
./scripts/build-complete-genera-image.sh \
  --disk /tmp/xl1200-netlab/complete-base-1.2g.raw \
  --skip-personalize --force
```

### 1.2G (`1200 MiB`) FEPFS & LMFS Sizing Budget

Symbolics Ivory FEPFS uses **1280-byte blocks** (`1200 MiB` = **`983,040` FEPFS blocks**). Each LMFS record occupies 4 FEPFS blocks (`4096` bytes usable data).

| Partition / Allocation | FEPFS Blocks | Size (MiB) | Notes |
|---|---:|---:|---|
| Base `Disk Restore 7` (`I328-KERNEL.FEP`, `.FLOD`s, `Genera-8-3.ilod.1`) | ~45,260 | ~55.2 | Required parent world for incremental saves |
| Paging (`Paging-1.Page.1` + `Paging-2.Page.1`, `:Paging Space 160000`) | 160,000 | 195.3 | Sized so all layered products load comfortably with `--ram-mw 16` |
| Local LMFS (`FEP7:>lmfs.file.1`, 112,500 LMFS records) | 450,000 | 549.3 | All 8 layered-product tapes + patches + TV fonts ≈ ~84,000 blks (~103 MiB); adding `--with-base-sources` ≈ ~189,000 blks (~231 MiB), leaving **318–446 MiB free inside LMFS** |
| Free FEPFS on `FEP7:` (saved incremental/complete worlds) | ~327,780 | ~400.1 | Fits `Inc-Base-Patched.ilod` (~12 MiB) + `Inc-Complete.ilod` / `Inc-<HOST>.ilod` (~60–100 MiB) + generous headroom for future worlds |
| **Total (`1200 MiB` native FEPFS disk)** | **983,040** | **1200.0** | Verified up front by `build-complete-genera-image.sh` |

### Complete Authentic CD-ROM & Layered Products Inventory

Both `.iso` and `.cue` CD-ROM images are natively supported by `ivory-xl1200`. When restoring distribution tapes on Ivory, 3600-only `.BIN` files are skipped **only** when a sibling `.IBIN` exists on the same tape (preserving non-3600 `.BIN` assets such as Concordia Document Examiner index files and KEE tutor data).

| Media / Source | SCSI Target | Distribution Tape(s) | Logical Host(s) | Systems Restored & Loaded (`--products all`) |
|---|---|---|---|---|
| **XL1200 Patch Tape** (`build-xl1200-patch-tape.sh`) | ID 1 (`FEP8:`) | `PATCHES.TAPE` + `INSTPTCH.LISP` | `SYS:` | `XL1200-Emu` (IVPV, IVFB, bidirectional RPC, `HOST:` DMA FS, clipboard/time, CP commands), `XL1200-Patches` (Tier 1 + safe Tier 2), optional `XL1200-Xlib-Patches` (`--xlib-patches`) & `XL1200-Big-LMFS-Patch` (`--big-lmfs-patch`) |
| **Genera 8.3 Master CD** (`P.N. 995854`) | ID 4 (`CDROM4:`) | `8_3_COLOR_DIST.TAPE` (22.2 MiB, 841 files) | `SYS:`, `GRAPHICS:`, `IMAGES:` | `Image-Substrate`, `Color`, `Framethrower` (+ `Framethrower-XL-Interface`), `Color-Editor`, `Images`, `Color-Demo` (all 30 color/graphics/image systems restored to LMFS) |
| **Genera 8.3 Master CD** (`P.N. 995854`) | ID 4 (`CDROM4:`) | `8_3_FPC_DIST.TAPE` (7.5 MiB, 850 files) | `SYS:` | `C`, `Fortran`, `Pascal` (+ runtimes, packages, Compiler Tools, Lexer, Syntax Editor, CFG/LL-1/LALR-1, docs) |
| **Genera 8.3 Master CD** (`P.N. 995854`) | ID 4 (`CDROM4:`) | Optional `8_3_SOURCE_DIST_{1,2}.TAPE` (`--with-base-sources`) | `SYS:` | `Hacks`, `Conversion-Tools` (plus full base Genera 8.3 sources, `DOC`, `TV-FONTS`, `X-Server`, `NFS-Server`, `Mailer`, `Print`, `Domain-Name-Server` when `--with-base-sources` is set) |
| **Layered Products CD** (`P.N. 995863`) | ID 5 (`CDROM5:`) | `8_3_CONCORDIA_DIST.TAPE` (5.7 MiB, 265 files) | `SYS:` | `Graphic-Editor`, `Bitmap-Editor`, `Postscript`, `Concordia` (with official patch 439.1) |
| **Layered Products CD** (`P.N. 995863`) | ID 5 (`CDROM5:`) | `8_3_DNA_DIST.TAPE` (1.2 MiB, 70 files) | `SYS:` | `DNA` (Symbolics DECnet 434.0) |
| **Layered Products CD** (`P.N. 995863`) | ID 5 (`CDROM5:`) | `8_3_JOSHUA_DIST.TAPE` (4.2 MiB, 278 files) | `SYS:`, `JOSHUA:` | `Metering`, `Joshua` (patches 237.1–237.3), `Jericho`, `Joshua-Metering` |
| **Layered Products CD** (`P.N. 995863`) | ID 5 (`CDROM5:`) | `8_3_KEE_DIST.TAPE` (6.4 MiB, 854 files) | `SYS:`, `KEE:` | `KEE`, `KEE-Rule-Compiler` (+ `Build-System`, `KEE-Aux-Files`, `KEE-Documentation` on LMFS) |
| **Statice CD** (`P.N. 995865`) | ID 5 (`CDROM5:`) | `8_3_STATICE_DIST.TAPE` (7.2 MiB, 479 files) | `SYS:` | CLOS-based `Statice-Runtime` (patches 460.1–460.4), `Statice` (patch 460.1), `Statice-Browser`, `DBFS-Utilities` (`Flavors-Statice*` restored to LMFS only to avoid package collision with CLOS Statice) |
| **CLIM 2.1 CD** (`P.N. 995884`) | ID 5 (`CDROM5:`) | `CLIM_2_1_IVORY_DIST.TAPE` (7.4 MiB, 265 files) | `SYS:` | `CLIM` 2.1 (v66, patches 66.1–66.3), `Genera-CLIM`, `CLX-CLIM`, `PostScript-CLIM` (patch 66.1), `CLIM-Demo` (patch 66.1), `CLIM-Doc` |

---

## 3. Fast Multi-Node Cloning Workflow (Compact 512 MiB or Complete 1.2G)

Install base Genera 8.3, local LMFS, `XL1200-EMU` + `XL1200-PATCHES`, and desired layered products **once** into a reusable `base.raw` image, then clone and personalize any number of networked Genera 8.3 nodes in ~1 minute each:

```bash
# 1. Build reusable compact patched base disk (512 MiB, 64,000-block LMFS, XL1200-EMU + XL1200-PATCHES + DNA):
./scripts/run-genera-autoinstall.sh \
  --phase base \
  --disk /tmp/xl1200-netlab/base.raw --force \
  --decnet-iso macivory/Symbolics/995863/layered_products01.iso

# 2. Clone & personalize Node A (10.12.0.10, Chaos 0401, DNA 1.10 / AA-00-04-00-0A-04):
./scripts/run-genera-autoinstall.sh \
  --phase personalize \
  --from-base /tmp/xl1200-netlab/base.raw \
  --disk /tmp/xl1200-netlab/node-a.raw --force \
  --out-dir /tmp/xl1200-netlab/out-a \
  --host XL-A --site XL-LAB \
  --ip 10.12.0.10 --mask 255.255.255.0 --gw 10.12.0.1 \
  --chaos 0401 --mac 08:00:05:00:00:10 --dna 1.10 \
  --peer-name XL-B --peer-ip 10.12.0.11 --peer-chaos 0402 --peer-dna 1.11

# 3. Clone & personalize Node B (10.12.0.11, Chaos 0402, DNA 1.11 / AA-00-04-00-0B-04):
./scripts/run-genera-autoinstall.sh \
  --phase personalize \
  --from-base /tmp/xl1200-netlab/base.raw \
  --disk /tmp/xl1200-netlab/node-b.raw --force \
  --out-dir /tmp/xl1200-netlab/out-b \
  --host XL-B --site XL-LAB \
  --ip 10.12.0.11 --mask 255.255.255.0 --gw 10.12.0.1 \
  --chaos 0402 --mac 08:00:05:00:00:11 --dna 1.11 \
  --peer-name XL-A --peer-ip 10.12.0.10 --peer-chaos 0401 --peer-dna 1.10
```

You can also invoke `scripts/genera-autoinstall.scm` directly via `ivory-xl1200 --headless --script scripts/genera-autoinstall.scm` using the `XL_*` environment variables documented at the top of the script.

---

## 4. Parameter Reference (`XL_*` Environment Variables / CLI Flags)

| CLI Flag (`run-genera-autoinstall.sh`) | Env Var | Default | Purpose |
|---|---|---|---|
| `--phase` | `XL_PHASE` | `all` | `all`, `restore`, `lmfs-patches`, `base`, `layered`, `personalize`, `verify`, or `complete` |
| `--preset` | `XL_PRESET` | *(unset)* | `complete-1.2g` preset (1200 MiB disk, 450000 LMFS blocks, 160000 paging blocks, 16 MW RAM, all layered products) |
| `--disk` | `XL_DISK` | `/tmp/xl1200-netlab/genera83.raw` | Target FEPFS SCSI disk image |
| `--size-mb` | `XL_DISK_SIZE_MB` | `512` (`1200` for `complete`) | Blank FEPFS disk size in MiB (keep paging files `<= 2047 MiB`) |
| `--lmfs-blocks` | `XL_LMFS_BLOCKS` | `64000` (`450000` for `>=1024 MiB`) | Local LMFS size in 1280-byte FEP blocks |
| `--paging-blocks` | `XL_PAGING_BLOCKS` | `100000` (`160000` for `>=1024 MiB`) | `Disk Restore :Paging Space <blocks>` across `Paging-1` and `Paging-2` |
| `--ram-mw` | `*(emulator flag)*` | `16` | XL1200 RAM size in MegaWords during installation (keep `<= 16` for Genera 8.3 `si:disk-save` `art-16b` MMPT limit) |
| `--cdrom` | `XL_CDROM` | `macivory/macivory_cdrom.iso` | Genera 8.3 master CD-ROM `995854` (`.iso`/`.cue`, SCSI ID 4 -> `CART11:` / `CDROM4:`) |
| `--patches-disk` | `XL_PATCHES_DISK` | `/tmp/xl1200-netlab/patches-fep.raw` | Patch FEP disk built by `build-xl1200-patch-tape.sh` (SCSI ID 1 -> `FEP8:`) |
| `--layered-iso` / `--decnet-iso` | `XL_LAYERED_ISO` / `XL_DECNET_ISO` | *(unset)* | Layered Products CD-ROM `995863` (`.iso`/`.cue`, SCSI ID 5 -> `CDROM5:`) |
| `--statice-iso` | `XL_STATICE_ISO` | *(unset)* | Statice CD-ROM `995865` (`.iso`/`.cue`, SCSI ID 5 -> `CDROM5:`) |
| `--clim-iso` | `XL_CLIM_ISO` | *(unset)* | CLIM 2.1 CD-ROM `995884` (`.iso`/`.cue`, SCSI ID 5 -> `CDROM5:`) |
| `--layered-products` | `XL_LAYERED_PRODUCTS` | *(unset; `all` for `complete`)* | Comma-separated products (`color,fpc,c,fortran,pascal,concordia,dna,joshua,kee,statice,clim,hacks,conversion-tools,base-sources`) or `all`/`none` |
| `--restore-only` | `XL_LOAD_LAYERED=0` | `1` | Restore layered products to LMFS without running `sct:load-system` |
| `--with-base-sources` | `XL_WITH_BASE_SOURCES=1` | `0` | Also restore `8_3_SOURCE_DIST_{1,2}.TAPE` onto local LMFS (100% local `SYS:`) |
| `--keep-3600-bin` | `XL_SKIP_3600_BIN=0` | `1` | Restore 3600-only `.BIN` files alongside `.IBIN` |
| `--xlib-patches` / `--big-lmfs-patch` | `XL_INSTALL_XLIB_PATCHES` / `XL_INSTALL_BIG_LMFS_PATCH` | `0` | Opt-in optional patch systems from `PATCHES.TAPE` |
| `--host` / `--site` | `XL_HOST_NAME` / `XL_SITE_NAME` | `XL-A` / `XL-LAB` | Local Genera host name and standalone site pretty name |
| `--ip` / `--mask` / `--gw` | `XL_IP_ADDR` / `XL_SUBNET_MASK` / `XL_GATEWAY_IP` | `10.12.0.10` / `255.255.255.0` / `10.12.0.1` | IPv4 host address, subnet mask, and gateway written to `FEP7:>Local.boot` and namespace |
| `--chaos` | `XL_CHAOS_ADDR` | `0401` | Local Chaosnet octal address |
| `--mac` | `XL_MAC_ADDR` | `08:00:05:00:00:10` | Hardware ID ROM / NVRAM MAC (keep Symbolics OUI `08:00:05:xx:xx:xx` for IFEP) |
| `--dna` | `XL_DNA_ADDR` | *(unset)* | Optional DECnet Phase IV `area.node` (e.g. `1.10`); derives `Set Ethernet Address AA-00-04-00-LO-HI` in `Local.boot` |
| `--peer-*` | `XL_PEER_{NAME,IP,CHAOS,MAC,DNA_ADDR}` | *(unset)* | Optional peer Genera host stanza added to `standalone-objects.text` |
| `--tz` | `XL_TIMEZONE` | `UTC` | Local timezone written to `SITE STANDALONE` |
| `--world-name` / `--layered-world-name` | `XL_WORLD_NAME` / `XL_LAYERED_WORLD_NAME` | `Inc-<HOST>.ilod` / `Inc-Complete.ilod` | Saved incremental `.ilod` filenames on `FEP7:` |
| `--no-serial` | `XL_USE_SERIAL=0` | `1` | Disable DUSCC Ch.B script serial telemetry and fall back to run-light idle detection |

---

## 5. Known Genera 8.3 Automation Guardrails Handled Automatically

1. **Distribution `SYS:SITE;` Override & Multi-Host Translations**: In Distribution mode (`DIS-LOCAL-HOST`), Genera's global `SYS` `:site-directory` rule redirects `SYS:SITE;` to `DIS-SYS-HOST` (Chaos `24620`). The installer writes and loads `LOCAL:>sys>site>sys.translations` (mapping all layered-product directories, site files, patches, and documentation subtrees to local LMFS, or all of `SYS:**;` locally when `--with-base-sources` is enabled) plus `graphics.translations` (`GRAPHICS:`), `images.translations` (`IMAGES:`), `joshua.translations` (`JOSHUA:`), and `kee.translations` (`KEE:`). When Concordia is installed without `--with-base-sources`, base `SYS:FONTS;TV;` files are copied from `CDROM4:` into local LMFS so Concordia's font files never shadow Genera's stock fonts.
2. **ISO 9660 Underscore Normalization**: When copying base `.SYSTEM` locators from `LOCAL|CDROM4:>SYS>SITE>*.*;*` to local LMFS, ISO 9660 `_` characters are normalized back to Genera `-` characters (e.g. `CONVERSION_TOOLS.SYSTEM` → `CONVERSION-TOOLS.SYSTEM`).
3. **Live SCSI CD-ROM Hot-Swaps**: When rotating CD-ROMs `995863` → `995865` → `995884` on SCSI ID 5 (`LOCAL|CDROM5:`), `scsi attach 5 cdrom <path>` asserts SCSI `UNIT ATTENTION` (`ASC=0x28`) and the installer also invokes `:reset` on `LOCAL|CDROM5`'s ISO 9660 access paths so Genera immediately reads the new volume descriptor.
4. **CLIM 2.1 System Pointer Precedence**: `SYS:SITE;CLIM.SYSTEM` registers `:clim`, `:genera-clim`, `:clx-clim`, `:postscript-clim`, and `:clim-demo` against `SYS:CLIM;REL-2;...`, whereas legacy `CLIM-DEMO.SYSTEM` points to CLIM 1/2.0. The installer loads `SYS:SITE;CLIM.SYSTEM` first and loads all CLIM 2.1 subsystems + official 66.x patches directly from it.
5. **CLOS Statice vs. Flavors Statice**: Both are restored to LMFS from `995865`, while only CLOS-based `Statice-Runtime`, `Statice`, `Statice-Browser`, and `DBFS-Utilities` (with official 460.x patches) are loaded into the complete world so packages do not collide with `Flavors-Statice`.
6. **Unpatched Y2K RTC & Post-Patch Verification**: Unpatched `Genera-8-3.ilod.1` rejects RTC years `>= 2000`. Phases 1–2 boot with `--rtc-y2k-shift` (-28 years) and install `y2k-fix` into `Inc-Base-Patched.ilod`; Phases 2B, 3, and 4 all run **without** `--rtc-y2k-shift` to verify authentic current-year cold boot with zero date prompt.
7. **Suppressing `**MORE**` Pauses & Interactive Prompts**: The installer temporarily clears `tv:more-processing-global-enable` and `tv:more-processing-truly-global-enable` during unattended commands (restoring both to `t` and closing `*xl-ser*` before `si:disk-save`), binds `sys:inhibit-fdefine-warnings` to `:just-warn`, and invokes `(si:disk-save ... t :query nil)` so world saves never block on herald or label confirmation.
8. **World Integrity & Clean LMFS Shutdown**: After every save, `emu/fep-info` verifies that the saved `.ilod` exists with finalized non-zero byte length (`> 100 KB`), and every phase finishes with `(lmfs:shutwarm)` → `Logout` → `Halt Machine :Query No`.
9. **Genera 8.3 `si:disk-save` 16 MW Physical RAM Limit (`art-16b` MMPT Index)**: Stock Genera 8.3 `l-sys/disk-save.lisp` stores physical MMPT frame indices in an `art-16b` array (maximum frame index `65,535` = `16 MW` physical RAM). Running a large world save with `--ram-mw > 16` truncates frame index `65,536` modulo `65536` to PPN `0` (Ivory PHT). The builder therefore defaults to `--ram-mw 16` combined with `:Paging Space 160000` (195.3 MiB virtual swap), which holds all 32 layered products (34 installed systems including `XL1200-Emu` and `XL1200-Patches`) comfortably while keeping every physical frame within `0..65535`.
