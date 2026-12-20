# Agent Guidelines & Repository Conventions

> **Essential References**:
> - [`docs/DEVELOPER_GUIDE.md`](docs/DEVELOPER_GUIDE.md) — master developer guide (Ivory architecture, `"IFEP prom"` containers, Merlin-II map, build/test workflows).
> - [`docs/hardware-reference/README.md`](docs/hardware-reference/README.md) & [`docs/emulator/README.md`](docs/emulator/README.md) — authoritative hardware and C11 emulator references.
> - [`.agents/ATTEMPT_HISTORY.md`](.agents/ATTEMPT_HISTORY.md) — chronicle of past campaigns, gate logs, and dead ends to avoid.

---

## 1. Rule & `/learn` Routing Map

Keep always-on files small and place new rules, invariants, or `/learn` updates in the matching domain file:

| Domain | Canonical File | Loading Mode |
|---|---|---|
| Repo workflow, worklogs, `jj`, Nix tooling, anti-cheating | `AGENTS.md` | Always-on (root) |
| Clean-room legal boundaries, live user emulator safety | `emu/AGENTS.md` | Always-on (`emu/`) |
| Ivory CPU/ISA, 40-bit words, traps, FPA, `libivory_core` ABI/ELF | `.agents/rules/ivory-cpu-isa.md` | Conditional (`model_decision`) |
| Merlin-II physical map, Zone 31/PHT, Boot PROM, cold reset, SCSI DMA | `.agents/rules/xl1200-merlin-hw.md` | Conditional (`model_decision`) |
| FrameThrower LLE/FPU/JIT, Mode-0 DP, RAS-WR latch, VME hot-reload, S-Graphics | `.agents/rules/xl1200-framethrower.md` | Conditional (`model_decision`) |
| SDL3 console, `microui` UI, host shell, GUI power state, MinGW/Wine | `.agents/rules/xl1200-ui-shell.md` | Conditional (`model_decision`) |
| Hugo static site (`site/`), public docs (`deslopify`), datasheets archive, Nix packaging | `.agents/rules/docs-site-packaging.md` | Conditional (`model_decision`) |
| Live IPC (`xl1200-ctl.sh`), Genera/FEPFS/LMFS debugging, hot-reload runbooks | `.agents/skills/xl1200-live-debug/SKILL.md` | Skill (on-demand) |

---

## 2. Worklog Documentation Convention

Whenever an agent completes a work session, milestone, or significant investigation:
1. **Create a worklog file** at `.agents/worklog/<YYYY-MM-DDTHH-MM-SS.md>` (current local timestamp).
2. **Include**: Timestamp & Agent Profile, Objectives & Context, Analysis & Architectural Decisions, Changes & Artifacts Created, Validation & Verification (exact commands and outputs), and Next Steps / Open Questions.
3. **Commit the worklog** along with the corresponding code/docs using Jujutsu (`jj`).

---

## 3. Version Control (Jujutsu / `jj`) Rules

- **Always pass `--no-pager`**: e.g., `jj --no-pager status`, `jj --no-pager log`, `jj --no-pager diff`.
- **`jj commit` behavior**: Always pass `-m "..."` (creates a new empty working copy change `@` without opening an interactive editor).
- **Preserve unrelated local files in `@`**: Always check `jj --no-pager status` before committing; if `@` contains pre-existing local runtime edits (e.g. `emu/xl1200.nvram` or local changes to `emu/xl1200.scm.example`), never revert or blindly commit all of `@` — pass explicit file paths to `jj --no-pager commit -m "..." <files...>`.
- **No third-party assets in the repo**: Symbolics PDFs, component datasheets (`datasheets/`), MacIvory sources/PROM images, text extracts, ROM dumps, Genera media, and `linux-vlm/` are git-ignored local files (see `.gitignore`). Fetch public reference material with `scripts/fetch-assets.sh` (`--docs`, `--datasheets`) / `scripts/fetch-linux-vlm.sh` or supply media locally; never `jj file track` them.
- **Git interoperability**: The repo is backed by Git (`jj git init`); `jj` commits update the Git backend automatically.

---

## 4. Development Environment & NixOS Tooling

- **Nix DevShell & Builds**: Always build and test `emu/` inside Nix:
  ```bash
  nix develop --command make -C emu -j all              # ivory-xl1200, libivory_core.so, ivory-fep-convert
  nix develop --command make -C emu test                # unit suites (exit 77 = SKIP when ROM is absent)
  nix develop --command make -C emu test-e2e            # puppet E2E suite (skips without ROM)
  nix build .#default                                   # packaged Linux build (fileset limited to emu/)
  nix build .#windows                                   # MinGW-w64 Windows x86_64 distribution bundle
  nix build .#linux-bundle                              # self-contained Linux .tar.gz + .run (zero FUSE)
  nix build .#site                                      # pure Hugo static website (also used by Pages CI)
  ./scripts/build.sh linux|windows|linux-bundle|site    # selectable Nix build & packaging helper
  nix develop .#mingw --command make -C emu TARGET_OS=windows -j all dist-win test-win  # Wine CI
  ```
- **Common Lisp (SBCL)**: `sbcl` is available on the host for evaluating Common Lisp snippets, macro expansions, and Zetalisp/CL analysis.
- **Common Lisp Dependencies (`vendor/lisp/`)**: For standalone Common Lisp tools that need portable libraries (e.g., `mcclim` in `tools/doc-examiner/`, `usocket` + `bordeaux-threads` in `tools/gns/`), fetch recent upstream repos into git-ignored `vendor/lisp/` via a `Makefile` `deps` target and load them via `asdf:initialize-source-registry` (`(:tree "<repo>/vendor/lisp/")`) with zero Quicklisp required; never `jj file track` `vendor/lisp/`.
- **Native Tooling Priority**: Implement analysis, disk conversion, scripting, and diagnostics inside `emu/` (`ivory-fep-convert`, `s7` Scheme workbench, `scripts/xl1200-ctl.sh` debug IPC) rather than throwaway scripts.
- **Headless Genera Test Loop**: Always use `scripts/xl1200-test-eval.sh` (`scripts/boot-and-eval.scm`) with `--snap /tmp/xl1200-snaps/<name>.snap` for headless Genera Lisp/hardware tests (~0.2 s snapshot resume + Serial Ch.B eval) instead of writing ad-hoc Python/socket boot scripts; see `.agents/skills/xl1200-live-debug/SKILL.md` §5.

---

## 5. Clean-Room & Anti-Cheating Invariants

1. **Strict Clean-Room Rule**: `emu/` MUST derive solely from `docs/hardware-reference/`, `emu/include/ivory_hw.h`, public Symbolics manuals (`I_Machine/`, `bitsavers/`), and local `genera-original/sys.sct/`. Never read, copy, or consult `linux-vlm/` when developing `emu/` (see `emu/AGENTS.md`).
   - **Terminology in Docs & Comments**: Avoid overusing `"clean-room"` in documentation, READMEs, or code comments for `emu/` (it implies formal legal clean-room rigor beyond what was performed). Describe `emu/` as *developed from scratch* using available program sources and PDFs/manuals as documentation; reserve `"clean-room"` for `prom/` where appropriate.
2. **No Synthetic Guest Code for Platform Verification**: Never synthesize guest instruction streams, mock bootloaders, or fake FEP loops in host code, and never overwrite authentic ROM/Kernel entry addresses with synthetic trampolines. Platform/E2E verification MUST load and execute genuine user-supplied firmware (`115988`+`115989` / `rom.dump`, genuine FEP kernels, `.ilod`/`.vlod` worlds).
3. **No Fake String Emitters or Mock Assertions**: Never inject hardcoded strings (`"FEP> "`, etc.) into guest memory or console buffers. Verify real CPU progression (`instr_count`/`cycle_count`, authentic PC/SP/FP/LP trajectories, real VRAM bitmaps, genuine hardware register/DMA transactions).
4. **Permitted Scope for Hand-Assembled Code**: Narrow, isolated micro-unit tests in `emu/tests/test_{isa_ops,cpu_core,mem}.c` verifying single instruction/memory contracts only. Strictly forbidden in E2E/integration suites.
5. **Honest Error Propagation**: `ivory-xl1200` (`emu/src/main.c`) must never suppress halts, swallow unhandled opcodes, or fake exit code 0 on guest faults.
6. **Immutable Human-Written Prose**: NEVER modify, reword, reformat, spellcheck, or delete human-attributed prose marked with either `> [!HUMAN]` blockquotes or `<!-- HUMAN:START ... -->` … `<!-- HUMAN:END -->` fences, and NEVER author text inside those markers pretending to be human. Even during documentation refreshes, link repairs, or "deslopify" sweeps, leave human blocks untouched and report any broken links or typos to the user instead. After editing documentation, run `scripts/check-human-prose.sh --against master` (or `@-`) to verify zero drift.

---

## 6. Antigravity Agent Tooling Rules

- **`write_file` Artifact Metadata**: `ArtifactMetadata` is strictly for files under `<appDataDir>/brain/<conversation-id>/`. Never pass `ArtifactMetadata` when writing workspace files (e.g., `.agents/worklog/`, `.agents/rules/`, `docs/`, `emu/`).
