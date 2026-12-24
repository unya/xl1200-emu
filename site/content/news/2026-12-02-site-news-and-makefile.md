---
title: "Public Documentation Site, Top-Level Makefile & Human-Prose Attribution"
date: 2026-12-02
commit: "d94e4d9e0f35ef02843e291ae5407863c2a29429"
summary: "Added the top-level Makefile (including local Hugo dev server), inline human-written prose framing and edit guards, and this News section."
---

The project website now includes a dedicated **News** directory (`site/content/news/`)
surfaced directly on the welcome page alongside the documentation and hardware reference.

### What's New

- **Top-level `Makefile`**: Run `make` from the repository root to list all targets,
  `make all` to build the C11 emulator, clean-room Boot PROM, and static site, `make dist-all`
  for Linux/Windows distribution bundles, or `make site-serve` (`make dev`) for a live-reloading
  Hugo server at `http://127.0.0.1:1313/`.
- **Visible Human vs. LLM Prose Separation**: Inline `> [!HUMAN]` blockquotes and
  `<!-- HUMAN:START -->` … `<!-- HUMAN:END -->` blocks render inside distinct
  **Written by human** frames on the website and are checked for immutability by
  `scripts/check-human-prose.sh`.
- **Site-Wide AI Stamp**: The red AI experiment stamp now stays visible across all
  documentation, datasheet, and news pages in the sticky sidebar.

### Writing New Entries

Create a Markdown file under `site/content/news/` with `title`, `date`, and an optional
`summary` in YAML frontmatter (or scaffold one with `hugo new --source site news/YYYY-MM-DD-slug.md`).
Entries appear automatically on the welcome page (latest 5) and in the full `/news/` archive.
