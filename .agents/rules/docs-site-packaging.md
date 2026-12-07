---
trigger: model_decision
description: "Use when modifying the Hugo static website (site/), public documentation (README.md, docs/HISTORY.md, docs/ROADMAP.md), component datasheets archive (scripts/assets.tsv, scripts/fetch-assets.sh), GitHub Pages CI, or Nix release packaging (flake.nix, scripts/build.sh)."
---

# Documentation, Pure Hugo Static Site & Nix Packaging Invariants

## 1. Pure Hugo Architecture (`site/`)
- **Zero page data or inline HTML in scripts**: Do not write custom static-site generators or embed HTML/copy in Python/shell scripts. Keep prose in `site/content/`, structured metadata in `site/data/*.toml`, and templates/Goldmark render hooks in `site/layouts/`.
- **Frontmatter-free `docs/`**: Never add YAML/TOML frontmatter to `docs/**/*.md`; Hugo mounts `../docs`, `../docs/assets/screenshots`, `../docs/keyboard-reference.html`, and `../scripts/assets.tsv` directly via `site/hugo.toml` `[[module.mounts]]`.
- **Hugo `0.165.0+` gotchas**:
  - **Portable relative URLs on Project Pages**: Never combine a subpath `baseURL` (e.g., `/xl1200-emu/`) with `relativeURLs = true` (Hugo emits broken `../../xl1200-emu/...` paths). Keep `baseURL = "/"` with `relativeURLs = true` and store the canonical URL in `params.siteUrl`.
  - **Clean working copy**: Always invoke Hugo with `--noBuildLock` (and `--renderToMemory` for `hugo server`), and keep `/site/public/`, `/site/resources/`, and `/site/.hugo_build.lock` in `.gitignore`.
  - **Zero-warning modern Hugo config**: Use `locale`, `hugo.Data`, and `module.mounts.files` (not deprecated `languageCode`, `.Site.Data`, or `excludeFiles`). Keep `markup.goldmark.renderer.unsafe = true` so inline `<br>` tags inside Markdown tables render cleanly.
  - **Template pitfalls**: Never write `*/` (such as `docs/**/*.md`) inside Go template `/* ... */` comments. In `baseof.html`, force Goldmark evaluation (`{{- $noop := .WordCount -}}`) before `<head>` checks `.Store.Get "hasMath"` / `.Store.Get "hasMermaid"` so conditional KaTeX CSS loads cleanly.

## 2. Public Docs Style, Roadmap Tokens & Site UX
- **Deslopify public prose**: Keep `README.md`, `docs/HISTORY.md`, and `site/content/` direct, concrete, and technical — avoid AI filler/buzzwords (`delve`, `tapestry`, `testament`, `seamless`, `cutting-edge`, `game-changer`, `robust`, `leverage`, etc.) and avoid overusing `"clean-room"` for `emu/` (say *developed from scratch* using available program sources and PDFs/manuals as documentation).
- **One Hugo news post per calendar day**: Keep at most one file per date (`site/content/news/YYYY-MM-DD-*.md`); consolidate same-day milestones into that single entry rather than adding multiple same-day posts, and thank external bug reporters/contributors when shipping community-reported fixes.
- **Human-written prose separation & immutability**: Inline human-authored prose uses either `> [!HUMAN]` (short notes, handled by `render-blockquote.html`) or `<!-- HUMAN:START ... -->` … `<!-- HUMAN:END -->` (longer sections, with optional `author="..."`, `title="..."`, `date="..."` and optional GitHub-visible `---` + ``**`HUMAN`**`` framing deduplicated by `render_prose.html`; default author `params.humanAuthor = "human"`). The `ai_stamp.html` stamp stays visible across all site pages (hero/margin on Home, sticky sidebar on Docs & Datasheets). Agents MUST NEVER touch, reformat, or forge content inside either marker syntax; verify with `scripts/check-human-prose.sh --against master` after doc edits.
- **Roadmap status tokens**: Mark plan documents with `[DONE]`, `[PARTIAL]`, `[WIP]`, or `[TODO]` in `docs/ROADMAP.md` and `site/data/docs_catalog.toml` so sidebar badges, plan titlebars, and roadmap tables stay synchronized.
- **Genera visual defaults**: Default polarity to OS `prefers-color-scheme` (`BOW` light / `WOB` dark) via synchronous `<head>` init + CSS `@media (prefers-color-scheme: dark)` fallback until toggled; keep classic blue underlined links (`#0000ee`) with 1px Genera presentation hover outlines and live bottom Who-Line updates.

## 3. Third-Party Reference & Component Datasheet Archive
- **Never commit vendor PDFs or external patch repos**: Symbolics manuals (`I_Machine/`, `bitsavers/`), off-the-shelf IC datasheets (`datasheets/`), and external Genera patch/source clones (`patches/external/`) stay git-ignored and are fetched at pinned hashes/commits via `scripts/fetch-assets.sh` (`scripts/assets.tsv`) or `scripts/build-xl1200-patch-tape.sh --fetch`.
- **Single source of truth**: Because Hugo mounts `../scripts/assets.tsv` directly, adding a new `datasheet` row in `scripts/assets.tsv` plus its chip/role/regex entry in `site/data/datasheets_meta.toml` automatically exposes it on `/docs/datasheets/` and in per-page `Related Chip Datasheets` panels.

## 4. Nix Packaging & Flake Gotchas (`flake.nix`, `scripts/build.sh`)
- **Never run `nix build path:.#...` in this repo**: `path:.` copies gigabytes of git-ignored local disk images, Genera media, and `datasheets/` into `/nix/store` before `lib.fileset` evaluates. Use `./scripts/build.sh <target>` locally while dirty, and verify `nix build .#<pkg>` against tracked commits.
- **Nix multiline string escaping**: Inside Nix `'' ... ''` strings, escape shell parameter expansions as `''${VAR:-default}` (never `\${...}`).
- **Cross-repo `siteSrc` fileset**: Any file mounted by `site/hugo.toml` outside `site/` (such as `./scripts/assets.tsv`) must also be listed in `siteSrc` in `flake.nix` so pure `nix build .#site` (and GitHub Actions Pages CI) sees it.
- **Pure Nix Sandbox `#!/usr/bin/env` Gotcha (`flake.nix`)**: Pure Nix sandboxes lack `/usr/bin/env`; invoke `tools/ivasm/bin/ivasm` inside Nix derivations via `make -C prom IVASM="bash ../tools/ivasm/bin/ivasm" ...` (as in `packages.boot-prom`).
- **Unified Release Packaging & Tag CI (`.github/workflows/release.yml`, `scripts/stage-release-extras.sh`, `scripts/bundle-macos-dylibs.sh`)**:
  - Keep `scripts/stage-release-extras.sh` as the single source of truth shared by `flake.nix` (`linux-bundle`, `windows`), `scripts/build.sh`, and `.github/workflows/release.yml` so every platform archive ships `prom/`, ready-to-run `xl1200.scm` (with `genera-autoinstall.scm` prepackaged into the Actions menu via `*xl-gui-action-mode*`), autoinstall + debug control scripts, `lisp/xl1200-emu/`, and `skills/xl1200-live-debug/SKILL.md`.
  - Keep `packages.linux-bundle` multi-arch (`linuxArch = pkgs.stdenv.hostPlatform.uname.processor;`), always smoke-test unpacked archives from `/tmp` (unrelated CWD), and keep `scripts/bundle-macos-dylibs.sh` enforcing zero `/opt/homebrew` or `/usr/local` refs in `otool -L` plus ad-hoc Mach-O signing (`codesign --force --sign -`).

## 5. Release Preparation, Tagging & Publication Checklist
- **Version & docs sync**: Bump all four `version = "X.Y.Z";` fields in `flake.nix` (`default`, `windows`, `linux-bundle`, `site`), synchronize stale Core ABI version / unit test count / Hardware Reference volume count in `README.md`, `docs/DEVELOPER_GUIDE.md`, `docs/architecture.md`, and `docs/emulator/README.md`, update `CHANGELOG.md`, and consolidate the release announcement into that calendar day's single Hugo news post.
- **Pre-tag verification gate**: Run Linux native (`make -C emu all test test-e2e` + `e2e_suite.scm` + ELF/ABI hygiene), Windows MinGW-w64 + Wine (`TARGET_OS=windows all test-win`), `make -C prom clean all`, `make -C tools/ivasm test`, `hugo --noBuildLock --source site --minify`, and `./scripts/check-human-prose.sh --against origin/master`.
- **Commit, Nix build & tag**: Commit release files with explicit paths (preserving pre-existing local files in `@`), verify `nix build --no-link .#site .#default .#windows .#linux-bundle`, advance `master` (`jj bookmark set master -r <rev>`), and tag (`jj tag set vX.Y -r <rev>`). Push (`jj git push --bookmark master` and `jj git push --tag vX.Y`) only when the user explicitly requests pushing.
