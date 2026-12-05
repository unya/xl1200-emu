# Genera 8.3 Unattended Auto-Installer & Layered Products Guide

> **Status: Implemented & Verified (`s7` Scheme Auto-Installer)** — [`scripts/genera-autoinstall.scm`](../scripts/genera-autoinstall.scm) + [`scripts/run-genera-autoinstall.sh`](../scripts/run-genera-autoinstall.sh). Complements [`scripts/install-genera-8.3-from-cdrom.sh`](../scripts/install-genera-8.3-from-cdrom.sh) and [`docs/genera-8.3-cdrom-install.md`](genera-8.3-cdrom-install.md).

**Target Emulator:** C11 XL1200 Emulator (`emu/`)  
**Media Policy:** Requires **user-supplied** Symbolics Boot PROMs (`ivory-fep-roms/fep330/rom.dump` or `115988`+`115989`), Genera 8.3 distribution CD-ROM (`P.N. 995854`), and optional layered-product CD-ROMs/tapes (such as `995863` for Symbolics DECnet `DNA 434.0`). Zero Symbolics binaries or media are distributed with this repository.

---

## 1. Architecture & Multi-Phase Workflow

[`scripts/genera-autoinstall.scm`](../scripts/genera-autoinstall.scm) drives the unmodified Symbolics Device PROM, CD-ROM `IFEP Kernel`, and Genera 8.3 strictly through authentic hardware interfaces (SLB keyboard/mouse, WD33C93A SCSI, SCN68562 DUSCC Ch.B serial, and cold power reset) using the emulator's embedded `s7` Scheme runtime.

To eliminate brittle screen polling or blind sleeps, once Genera 8.3 boots, the installer opens a native Genera serial stream on Merlin DUSCC Channel B (`(serial:make-serial-stream :unit 1 :ascii-characters t :force-output t)`) backed by `--serial-b script` (`emu/wait-serial-text`) and streams structured `XL_BEGIN:<TAG>:<OK|ERR>:<MSG>:XL_END:<TAG>` completion markers plus live network protocol tables back to the host script.

```mermaid
flowchart TD
    S1["Phase 1: Disk Restore (restore)<br/>emu/fep-create -> Device PROM -> CART11: IFEP<br/>Disk Restore 7 (:Standalone Site No)"]
    S2["Phase 2: Base World (lmfs-patches)<br/>Boot Genera-8-3.ilod.1 (--rtc-y2k-shift)<br/>LMFS + writable SYS: + FEP8:>INSTPTCH.LISP<br/>Optional DECnet DNA 434.0 from CDROM5:<br/>Save Inc-Base-Patched.ilod (:query nil)"]
    S3["Phase 3: Node Personalization (personalize)<br/>Clone base.raw -> node.raw (cp --reflink=auto)<br/>Write standalone-objects.text + Local.boot<br/>(IPv4 + Chaosnet + optional DNA MAC)<br/>Cold reboot into Standalone site + Save Inc-HOST.ilod"]
    S4["Phase 4: Standalone Verify (verify)<br/>Detach CD-ROMs & patch disk, real-year RTC<br/>Cold boot -> verify IP/Chaos/DNA + XL1200-EMU"]

    S1 --> S2 --> S3 --> S4
```

### Fast Multi-Node Cloning Workflow

Install base Genera 8.3, local LMFS, `XL1200-EMU` + `XL1200-PATCHES` (`y2k-fix`, `comm-chip-hung-fix`, `fepfs-patch`, `copy-world-patch`, `newer-ftp-patch`, `pw-disable-patch`, Tier 2 patches), and optional DECnet (`DNA 434.0`) **once** into a reusable `base.raw` image, then clone and personalize any number of networked Genera 8.3 nodes in ~1 minute each:

```bash
# 1. Build reusable patched base disk (512 MiB, 64,000-block LMFS, XL1200-EMU + XL1200-PATCHES + DNA):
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

## 2. Parameter Reference (`XL_*` Environment Variables / CLI Flags)

| CLI Flag | Env Var | Default | Purpose |
|---|---|---|---|
| `--phase` | `XL_PHASE` | `all` | `all`, `restore`, `lmfs-patches`, `base`, `personalize`, or `verify` |
| `--disk` | `XL_DISK` | `/tmp/xl1200-netlab/genera83.raw` | Target FEPFS SCSI disk image |
| `--size-mb` | `XL_DISK_SIZE_MB` | `512` | Blank FEPFS disk size in MiB (keep paging files `<= 2047 MiB`) |
| `--lmfs-blocks` | `XL_LMFS_BLOCKS` | `64000` | Local LMFS size in 1280-byte FEP blocks (~78 MiB default) |
| `--cdrom` | `XL_CDROM` | `macivory/macivory_cdrom.iso` | Genera 8.3 master CD-ROM (SCSI ID 4 -> `CART11:` / `CDROM4:`) |
| `--patches-disk` | `XL_PATCHES_DISK` | `/tmp/xl1200-netlab/patches-fep.raw` | 4-system patch FEP disk built by `build-xl1200-patch-tape.sh` (SCSI ID 1 -> `FEP8:`) |
| `--decnet-iso` | `XL_DECNET_ISO` | *(unset)* | Optional DECnet (`DNA`) layered products ISO (SCSI ID 5 -> `CDROM5:`) |
| `--host` / `--site` | `XL_HOST_NAME` / `XL_SITE_NAME` | `XL-A` / `XL-LAB` | Local Genera host name and standalone site pretty name |
| `--ip` / `--mask` / `--gw` | `XL_IP_ADDR` / `XL_SUBNET_MASK` / `XL_GATEWAY_IP` | `10.12.0.10` / `255.255.255.0` / `10.12.0.1` | IPv4 host address, subnet mask, and gateway written to `FEP7:>Local.boot` and namespace |
| `--chaos` | `XL_CHAOS_ADDR` | `0401` | Local Chaosnet octal address |
| `--mac` | `XL_MAC_ADDR` | `08:00:05:00:00:10` | Hardware ID ROM / NVRAM MAC (keep Symbolics OUI `08:00:05:xx:xx:xx` for IFEP) |
| `--dna` | `XL_DNA_ADDR` | *(unset)* | Optional DECnet Phase IV `area.node` (e.g. `1.10`); derives `Set Ethernet Address AA-00-04-00-LO-HI` in `Local.boot` |
| `--peer-*` | `XL_PEER_{NAME,IP,CHAOS,MAC,DNA_ADDR}` | *(unset)* | Optional peer Genera host stanza added to `standalone-objects.text` |
| `--tz` | `XL_TIMEZONE` | `UTC` | Local timezone written to `SITE STANDALONE` |
| `--world-name` | `XL_WORLD_NAME` | `Inc-Base-Patched.ilod` / `Inc-<HOST>.ilod` | Saved incremental `.ilod` filename on `FEP7:` |
| `--no-serial` | `XL_USE_SERIAL=0` | `1` | Disable DUSCC Ch.B script serial telemetry and fall back to run-light idle detection |

---

## 3. Known Genera 8.3 Automation Guardrails Handled Automatically

1. **Distribution `SYS:SITE;` Override**: In Distribution mode (`DIS-LOCAL-HOST`), Genera's global `SYS` `:site-directory` rule redirects `SYS:SITE;` to `DIS-SYS-HOST` (Chaos `24620`). Phase 2 configures `LOCAL:>sys>site>sys.translations` with `:physical-host "LOCAL"`, `:rules '((:iso9660 ("SYS: **; *.*.*" :iso9660-heuristicate)))`, and explicit local rules for `SYS:SITE;`, `SYS:XL1200-EMU;`, `SYS:XL1200-PATCHES;`, `SYS:STANDALONE-SITE;`, `SYS:DNA;`, and `SYS:PATCH;` ahead of the `LOCAL|CDROM4:` fallback.
2. **Unpatched Y2K RTC & Post-Patch Verification**: Unpatched `Genera-8-3.ilod.1` rejects RTC years `>= 2000`. Phases 1–2 boot with `--rtc-y2k-shift` (-28 years) and install `y2k-fix` into `Inc-Base-Patched.ilod`; Phases 3–4 run **without** `--rtc-y2k-shift` to verify authentic current-year cold boot with zero date prompt.
3. **Suppressing `**MORE**` Pauses & Interactive Prompts**: The installer temporarily clears `tv:more-processing-global-enable` and `tv:more-processing-truly-global-enable` during unattended commands (restoring both to `t` and closing `*xl-ser*` before `si:disk-save`), and invokes `(si:disk-save ... t :query nil)` so world saves never block on herald or label confirmation.
4. **FEP `Set Ethernet Address` for DECnet**: Hardware `--eth-mac` keeps the Symbolics OUI (`08:00:05:xx:xx:xx`) required by `i328-loaders.flod`; when `XL_DNA_ADDR` is supplied, Phase 3 appends `Set Ethernet Address AA-00-04-00-LO-HI` to `FEP7:>Local.boot`, enabling `NETI:DNA-NETWORK` (`0x6003`) alongside `INTERNET` (`0x0800`), `CHAOS` (`0x0804`), and `ARP` (`0x0806`).
5. **World Integrity & Clean LMFS Shutdown**: After every save, `emu/fep-info` verifies that the saved `.ilod` exists with finalized non-zero byte length (`> 100 KB`), and every phase finishes with `(lmfs:shutwarm)` → `Logout` → `Halt Machine :Query No`.

---

## 4. Future Extensions: Additional Layered Products

The same `xl1200-restore-distribution-from-disk` + `sct:load-system` mechanism verified for `XL1200-EMU`, `XL1200-PATCHES`, and `DNA 434.0` extends directly to other user-supplied Genera 8.3 distribution media:
- **Genera 8.3 Master CD-ROM (`995854`)**: `8_3_SOURCE_DIST_{1,2}.TAPE`, `8_3_COLOR_DIST.TAPE`, `8_3_FPC_DIST.TAPE` (Symbolics Fortran, Pascal, C) — increase `--size-mb 1024 --lmfs-blocks 250000` when restoring full sources and online `DOC`.
- **Layered Products CD-ROMs (`995863`, `995865`, `995884`)**: `CONCORDIA`, `JOSHUA`, `KEE`, `STATICE`, and `CLIM 2.1` (`CLIM_2_1_IVORY_DIST.TAPE`).
- **SIMH `.tap` Distribution Tapes**: Attach on SCSI target 5 (`--scsi-tape 5:<path.tap>:ro`) for tape-backed layered product or ECO patch installs.
