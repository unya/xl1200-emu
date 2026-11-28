#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""
build-site.py — Static documentation & project website generator for Ivory XL1200.

Reads docs/**/*.md directly (without requiring frontmatter edits), rewrites
relative Markdown links to relative HTML paths, renders GitHub alerts into
Genera-framed callout boxes, highlights code via Pygments, preserves Mermaid
blocks, copies shared screenshots from docs/assets/screenshots/, and emits a
self-contained static site suitable for GitHub Pages or local HTTP preview.
"""

from __future__ import annotations

import argparse
import html
import os
import posixpath
import re
import shutil
from dataclasses import dataclass
from pathlib import Path
from typing import Dict, List, Optional, Tuple

import markdown


EXCLUDED_DOC_DIRS = {
    "reference",
    "assets",
}

ALERT_RE = re.compile(
    r"<blockquote>\s*<p>\[!(NOTE|TIP|IMPORTANT|WARNING|CAUTION)\]\s*(.*?)</p>(.*?)</blockquote>",
    re.DOTALL,
)

MERMAID_CODE_RE = re.compile(
    r'<pre><code class="language-mermaid">(.*?)</code></pre>',
    re.DOTALL,
)

MERMAID_HILITE_RE = re.compile(
    r'<div class="codehilite"><pre><span></span><code>(.*?)</code></pre></div>',
    re.DOTALL,
)

HREF_RE = re.compile(r'(<a\b[^>]*\bhref=")([^"]+)(")', re.IGNORECASE)
IMG_SRC_RE = re.compile(r'(<img\b[^>]*\bsrc=")([^"]+)(")', re.IGNORECASE)


@dataclass
class DocPage:
    rel_md: str          # e.g. "ROADMAP.md" or "emulator/README.md"
    rel_html: str        # e.g. "docs/ROADMAP.html" or "docs/emulator/README.html"
    title: str
    section: str
    order: int
    raw_md: str
    rendered_html: str = ""
    has_mermaid: bool = False


START_HERE_ORDER = {
    "HISTORY.md": 10,
    "ROADMAP.md": 20,
    "DEVELOPER_GUIDE.md": 30,
    "KEYBOARD_REFERENCE.md": 40,
    "genera-8.3-cdrom-install.md": 50,
    "architecture.md": 60,
}

SECTION_ORDER = [
    "Start Here",
    "C11 Emulator",
    "Hardware Reference",
    "Architecture & Guides",
    "Plans & Roadmap Specs",
    "Archive & Legacy Notes",
]


def classify_doc(rel_md: str) -> Tuple[str, int]:
    if rel_md in START_HERE_ORDER:
        return ("Start Here", START_HERE_ORDER[rel_md])
    if rel_md.startswith("emulator/"):
        order = 0 if rel_md == "emulator/README.md" else 10
        return ("C11 Emulator", order)
    if rel_md.startswith("hardware-reference/"):
        order = 0 if rel_md == "hardware-reference/README.md" else 10
        return ("Hardware Reference", order)
    if rel_md.startswith("history/"):
        return ("Archive & Legacy Notes", 10)
    if rel_md.endswith("-plan.md") or rel_md == "genera-pv.md":
        return ("Plans & Roadmap Specs", 10)
    return ("Architecture & Guides", 10)


def extract_title(raw_md: str, fallback: str) -> str:
    for line in raw_md.splitlines():
        s = line.strip()
        if s.startswith("# "):
            title = s[2:].strip()
            # Strip inline markdown backticks for clean nav titles
            title = re.sub(r"`([^`]+)`", r"\1", title)
            return title
    return fallback


def rel_url(from_html: str, to_path: str) -> str:
    from_dir = posixpath.dirname(from_html) or "."
    rel = posixpath.relpath(to_path, from_dir)
    return rel


def preprocess_markdown(raw_md: str) -> Tuple[str, List[str]]:
    """Extract ```mermaid blocks before Pygments touches them."""
    mermaids: List[str] = []

    def _stash(match: re.Match[str]) -> str:
        idx = len(mermaids)
        mermaids.append(match.group(1).strip())
        return f"\n\nIVORY_MERMAID_PLACEHOLDER_{idx}\n\n"

    cleaned = re.sub(r"```mermaid\s*\n(.*?)```", _stash, raw_md, flags=re.DOTALL)
    return cleaned, mermaids


def restore_mermaids(rendered: str, mermaids: List[str]) -> str:
    for idx, src in enumerate(mermaids):
        block = f'<pre class="mermaid">{html.escape(src)}</pre>'
        rendered = rendered.replace(f"<p>IVORY_MERMAID_PLACEHOLDER_{idx}</p>", block)
        rendered = rendered.replace(f"IVORY_MERMAID_PLACEHOLDER_{idx}", block)
    return rendered


def convert_github_alerts(rendered: str) -> str:
    def _sub(m: re.Match[str]) -> str:
        kind = m.group(1)
        first = m.group(2).strip()
        rest = m.group(3).strip()
        cls = {
            "NOTE": "callout callout-note",
            "TIP": "callout callout-note",
            "IMPORTANT": "callout callout-important",
            "WARNING": "callout callout-warning",
            "CAUTION": "callout callout-caution",
        }.get(kind, "callout")
        body = f"<p>{first}</p>{rest}" if first else rest
        return f'<div class="{cls}"><div class="callout-title">{kind}</div>{body}</div>'

    return ALERT_RE.sub(_sub, rendered)


def rewrite_links(
    rendered: str,
    page: DocPage,
    md_to_html: Dict[str, str],
    repo_root: Path,
    repo_url: str,
) -> str:
    src_md_dir = posixpath.dirname(f"docs/{page.rel_md}")

    def _rewrite_href(m: re.Match[str]) -> str:
        prefix, href, suffix = m.group(1), m.group(2), m.group(3)
        if href.startswith(("http://", "https://", "mailto:", "#", "javascript:")):
            return m.group(0)

        path_part, frag = (href.split("#", 1) + [""])[:2]
        anchor = f"#{frag}" if frag else ""
        if not path_part:
            return m.group(0)

        resolved_repo = posixpath.normpath(posixpath.join(src_md_dir, path_part))

        # Directory link like "./" or "../" -> docs index or README.md inside it
        if path_part.endswith("/") or (repo_root / resolved_repo).is_dir():
            cand_readme = posixpath.join(resolved_repo, "README.md")
            if cand_readme in md_to_html:
                return f"{prefix}{rel_url(page.rel_html, md_to_html[cand_readme])}{anchor}{suffix}"
            if resolved_repo == "docs":
                return f"{prefix}{rel_url(page.rel_html, 'docs/index.html')}{anchor}{suffix}"

        # Direct Markdown doc link
        if resolved_repo in md_to_html:
            return f"{prefix}{rel_url(page.rel_html, md_to_html[resolved_repo])}{anchor}{suffix}"

        # Local HTML asset under docs/ (e.g. docs/keyboard-reference.html)
        if resolved_repo.startswith("docs/") and resolved_repo.endswith(".html"):
            if (repo_root / resolved_repo).is_file():
                return f"{prefix}{rel_url(page.rel_html, resolved_repo)}{anchor}{suffix}"

        # Repo source file link (emu/, scripts/, AGENTS.md, LICENSE, etc.)
        if repo_url:
            clean_repo = resolved_repo.lstrip("./")
            base = repo_url.rstrip("/")
            return f"{prefix}{base}/blob/main/{clean_repo}{anchor}{suffix}"

        return f"{prefix}{rel_url(page.rel_html, 'docs/index.html')}{suffix}"

    def _rewrite_img(m: re.Match[str]) -> str:
        prefix, src, suffix = m.group(1), m.group(2), m.group(3)
        if src.startswith(("http://", "https://", "data:")):
            return m.group(0)
        resolved = posixpath.normpath(posixpath.join(src_md_dir, src))
        if resolved.startswith("docs/assets/"):
            site_asset = resolved[len("docs/"):]
            return f"{prefix}{rel_url(page.rel_html, site_asset)}{suffix}"
        return m.group(0)

    rendered = HREF_RE.sub(_rewrite_href, rendered)
    rendered = IMG_SRC_RE.sub(_rewrite_img, rendered)
    return rendered


def render_shell(
    *,
    page_title: str,
    current_html: str,
    nav_active: str,
    body_html: str,
    repo_url: str,
    has_mermaid: bool = False,
) -> str:
    css_href = rel_url(current_html, "assets/genera.css")
    js_href = rel_url(current_html, "assets/genera.js")
    home_href = rel_url(current_html, "index.html")
    docs_href = rel_url(current_html, "docs/index.html")
    hist_href = rel_url(current_html, "docs/HISTORY.html")
    road_href = rel_url(current_html, "docs/ROADMAP.html")

    def nav_cls(key: str) -> str:
        return ' class="active"' if nav_active == key else ""

    gh_link = ""
    if repo_url:
        gh_link = f'<a href="{html.escape(repo_url)}" target="_blank" rel="noopener">GitHub</a>'

    mermaid_tag = ""
    if has_mermaid:
        mermaid_tag = (
            '<script src="https://cdn.jsdelivr.net/npm/mermaid@11/dist/mermaid.min.js"></script>\n'
            "<script>if(window.mermaid){mermaid.initialize({startOnLoad:true,"
            "theme:document.documentElement.getAttribute('data-theme')==='wob'?'dark':'neutral'});}</script>"
        )

    return f"""<!DOCTYPE html>
<html lang="en">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>{html.escape(page_title)} — Ivory XL1200 Emulator</title>
  <link rel="stylesheet" href="{css_href}">
</head>
<body>
  <header class="genera-topbar">
    <div class="genera-topbar-inner">
      <a class="genera-brand" href="{home_href}" data-hint="Ivory XL1200 Home">
        <span class="genera-brand-badge">XL1200</span>
        <span>Ivory Clean-Room Emulator</span>
      </a>
      <nav class="genera-nav" aria-label="Primary">
        <a href="{home_href}"{nav_cls("home")}>Overview</a>
        <a href="{home_href}#quickstart">Quickstart</a>
        <a href="{home_href}#screenshots">Screenshots</a>
        <a href="{docs_href}"{nav_cls("docs")}>Docs</a>
        <a href="{hist_href}"{nav_cls("history")}>History</a>
        <a href="{road_href}"{nav_cls("roadmap")}>Roadmap</a>
        {gh_link}
        <button id="polarity-toggle" class="genera-btn" type="button" data-hint="Toggle Black-on-White / White-on-Black display polarity">Polarity: BOW</button>
      </nav>
    </div>
  </header>

  <main>
{body_html}
  </main>

  <footer class="genera-wholine" aria-label="Status Who-Line">
    <span id="wholine-mouse" class="wholine-mouse">L: Follow Link &nbsp; | &nbsp; Hover any link for Genera presentation box &nbsp; | &nbsp; Click screenshots to zoom</span>
    <span class="wholine-status">IVORY-XL1200 &nbsp;|&nbsp; ABI v4 &nbsp;|&nbsp; C11 &nbsp;|&nbsp; MIT &nbsp;|&nbsp; <strong id="wholine-polarity">BOW</strong></span>
  </footer>

  <div id="lightbox" class="lightbox-backdrop" role="dialog" aria-modal="true" aria-label="Screenshot Preview">
    <div class="lightbox-frame">
      <div class="lightbox-bar">
        <span id="lightbox-cap">Screenshot</span>
        <button id="lightbox-close" class="genera-btn" type="button" data-hint="Close preview (Esc)">Close [Esc]</button>
      </div>
      <img id="lightbox-img" alt="">
    </div>
  </div>

  <script src="{js_href}"></script>
  {mermaid_tag}
</body>
</html>
"""


def render_sidebar(pages: List[DocPage], current_html: str) -> str:
    by_section: Dict[str, List[DocPage]] = {s: [] for s in SECTION_ORDER}
    for p in pages:
        by_section.setdefault(p.section, []).append(p)

    chunks = [
        '<aside class="docs-sidebar" aria-label="Documentation Navigation">',
        '<input id="doc-filter" class="sidebar-filter" type="search" placeholder="Filter docs..." aria-label="Filter documentation">',
    ]
    index_href = rel_url(current_html, "docs/index.html")
    idx_cls = ' class="current"' if current_html == "docs/index.html" else ""
    chunks.append(
        '<div class="sidebar-section">'
        '<div class="sidebar-section-title">Directory</div>'
        '<ul class="sidebar-list">'
        f'<li data-filter-item data-filter-text="documentation index all pages">'
        f'<a href="{index_href}"{idx_cls}>All Documentation</a></li>'
        "</ul></div>"
    )

    for sec in SECTION_ORDER:
        sec_pages = by_section.get(sec, [])
        if not sec_pages:
            continue
        chunks.append(f'<div class="sidebar-section"><div class="sidebar-section-title">{html.escape(sec)}</div><ul class="sidebar-list">')
        for p in sec_pages:
            href = rel_url(current_html, p.rel_html)
            cls = ' class="current"' if p.rel_html == current_html else ""
            chunks.append(
                f'<li data-filter-item data-filter-text="{html.escape(p.title + " " + p.rel_md)}">'
                f'<a href="{href}"{cls}>{html.escape(p.title)}</a></li>'
            )
        chunks.append("</ul></div>")
    chunks.append("</aside>")
    return "\n".join(chunks)


def build_home_html(pages: List[DocPage], repo_url: str) -> str:
    by_section: Dict[str, List[DocPage]] = {s: [] for s in SECTION_ORDER}
    for p in pages:
        by_section.setdefault(p.section, []).append(p)

    doc_groups_html: List[str] = []
    for sec in ("Start Here", "C11 Emulator", "Hardware Reference", "Plans & Roadmap Specs"):
        items = by_section.get(sec, [])
        if not items:
            continue
        lis = "".join(
            f'<li><a href="{p.rel_html}">{html.escape(p.title)}</a></li>'
            for p in items[:8]
        )
        doc_groups_html.append(
            f'<div class="doc-group-box"><h3>{html.escape(sec)}</h3><ul>{lis}</ul></div>'
        )

    gh_item = ""
    if repo_url:
        gh_item = f'<a href="{html.escape(repo_url)}" target="_blank" rel="noopener">Source Repository (GitHub)</a>'

    body = f"""
  <div class="home-wrap">
    <section class="pane">
      <div class="pane-titlebar">
        <span>XL1200 Hardware Emulator</span>
        <span class="pane-titlebar-meta">Clean-Room C11 &middot; Ivory Rev 4/4A &middot; Merlin-II</span>
      </div>
      <div class="pane-body">
        <div class="hero-grid">
          <div>
            <h1 class="hero-title">Symbolics XL1200 Lisp Machine Emulator</h1>
            <p class="hero-lead">
              A clean-room, register-level emulator for the Symbolics XL1200 workstation and its
              40-bit tagged Ivory Rev 4/4A VLSI processor, written in C11. It boots unmodified
              Symbolics firmware starting from the physical Boot PROM (<code>115988</code> +
              <code>115989</code> or combined <code>rom.dump</code>) through Genera 8.3.
            </p>
            <div class="callout callout-important">
              <div class="callout-title">No Symbolics Binaries Distributed</div>
              <p>
                This project ships emulator code and documentation only. You must supply your own
                Boot PROM dumps, disk images, and Genera distribution media.
              </p>
            </div>
            <div class="quick-links-row">
              <a href="#quickstart">Quickstart &amp; Build</a>
              <a href="docs/index.html">Read Documentation ({len(pages)} pages)</a>
              <a href="docs/HISTORY.html">Project History</a>
              <a href="docs/ROADMAP.html">Engineering Roadmap</a>
              {gh_item}
            </div>
          </div>
          <figure class="hero-figure">
            <img src="assets/screenshots/genera-desktop.png" alt="Symbolics Genera 8.3 Lisp Listener running in ivory-xl1200" data-zoom="1">
            <figcaption>Unmodified Genera 8.3 running on emulated XL1200 Merlin-II hardware (1084&times;840 trimmed console + passive LED bezel).</figcaption>
          </figure>
        </div>

        <div class="spec-strip" aria-label="Architecture Summary">
          <div class="spec-cell"><strong>40-bit Ivory Rev 4</strong><span>64 DTP tags, PHT MMU, W3x64 FPA</span></div>
          <div class="spec-cell"><strong>~150 MIPS (Zen 4)</strong><span>Portable C11 + AVX-512 / ASM tiers</span></div>
          <div class="spec-cell"><strong>Hot-Reload ABI v4</strong><span>Stateless libivory_core.so / .dll</span></div>
          <div class="spec-cell"><strong>Linux &amp; Windows</strong><span>SDL3, microui, s7 Scheme, Wine CI</span></div>
        </div>
      </div>
    </section>

    <section class="pane" id="quickstart">
      <div class="pane-titlebar">
        <span>Quickstart &amp; Easy Build</span>
        <span class="pane-titlebar-meta">Nix Flake &middot; Linux x86_64 &middot; Windows x86_64</span>
      </div>
      <div class="pane-body doc-content">
        <div class="two-col">
          <div>
            <h3>1. Build with <code>scripts/build.sh</code> (Nix)</h3>
            <pre><code># Interactive target selector:
./scripts/build.sh

# Local Linux binaries (+ 15 unit test suites):
./scripts/build.sh linux --test

# Windows x86_64 cross-build + .zip archive:
./scripts/build.sh windows --test

# Self-contained Linux .tar.gz + .run (zero FUSE):
./scripts/build.sh linux-bundle

# Rebuild and preview this website locally:
./scripts/build.sh site --serve</code></pre>
          </div>
          <div>
            <h3>2. Boot Your Own Boot PROM</h3>
            <pre><code># Launch GUI (starts powered off; configure ROMs &amp; SCSI in Machine Setup):
./emu/build/ivory-xl1200 --config emu/xl1200.scm.example

# Or boot directly from split 64 KiB EPROM dumps:
./emu/build/ivory-xl1200 \\
  --rom 115988-e.bin --rom-hi 115989-e.bin --autostart

# Or a combined 128 KiB IFEP prom image:
./emu/build/ivory-xl1200 --rom rom.dump --autostart</code></pre>
            <p>
              Without Nix, install a C11 compiler, GNU <code>make</code>, <code>pkg-config</code>,
              <code>SDL3</code>, <code>libslirp</code>, and <code>glib-2.0</code>, then run
              <code>make -C emu -j all test</code>.
            </p>
          </div>
        </div>

        <h3>Emulated Hardware &amp; Workbench</h3>
        <ul>
          <li><strong>Motherboard &amp; I/O</strong>: Merlin-II C-Bus/B-Bus, 82C54 PIT timers, Mostek MK48T02 2 KiB NVRAM/TOD clock, WD33C93A SCSI-2 (1,280-byte disks, ISO-9660 CD-ROM, SIMH <code>.tap</code> tape, sparse <code>.ovl</code> overlays), Intel 82586 Ethernet (<code>libslirp</code> NAT and Linux TAP/veth), Signetics SCN68562 DUSCC dual serial + Intel 8237A DMAC, and 1152&times;896 monochrome VRAM.</li>
          <li><strong>Workbench UI</strong>: 28 px top menu bar, embedded 15 px / 18 px antialiased Inter font, 6 floating windows (<code>Machine Setup</code>, <code>Disk &amp; Image Tools</code>, <code>Network &amp; Serial</code>, <code>Debug &amp; Snapshots</code>, <code>Video Recording</code>, <code>s7 Lisp REPL</code>), single-button <code>Bug Dump</code> (<code>.zip</code> diagnostic bundle), and 9 switchable host keyboard maps.</li>
          <li><strong>Scripting &amp; Time-Travel</strong>: Embedded <code>s7</code> Scheme <code>(define-machine ...)</code> profiles, cooperative <code>call/cc</code> automation, COW checkpoints, sparse <code>.snap</code> saves, and live <code>AF_UNIX</code> / Win32 Named Pipe / TCP control.</li>
        </ul>
      </div>
    </section>

    <section class="pane" id="screenshots">
      <div class="pane-titlebar">
        <span>Screenshots</span>
        <span class="pane-titlebar-meta">Click any image to inspect full resolution</span>
      </div>
      <div class="pane-body">
        <div class="gallery-grid">
          <figure class="gallery-card">
            <img src="assets/screenshots/workbench-setup.png" alt="Clean-room SDL3 and microui Machine Setup workbench (Disks and SCSI tab)" data-zoom="1">
            <figcaption><strong>Machine Setup (Disks &amp; SCSI)</strong> — 15 px antialiased workbench over passive LED bezel.</figcaption>
          </figure>
          <figure class="gallery-card">
            <img src="assets/screenshots/workbench-video-rec.png" alt="Video Recording floating workbench window for YUV4MPEG2 capture" data-zoom="1">
            <figcaption><strong>Video Recording</strong> — Configurable FPS, capture geometry, and live Stop REC indicator.</figcaption>
          </figure>
          <figure class="gallery-card">
            <img src="assets/screenshots/fep-prompt.png" alt="XL1200 FEP 3.30 boot banner and FEP prompt" data-zoom="1">
            <figcaption><strong>FEP 3.30 Cold Boot</strong> — Authentic IFEP promJ executing from physical Boot PROM dumps.</figcaption>
          </figure>
          <figure class="gallery-card">
            <img src="assets/screenshots/genera-zmacs.png" alt="Zmacs text editor running under Genera 8.3" data-zoom="1">
            <figcaption><strong>Genera 8.3 Zmacs</strong> — Interactive Lisp editor running natively on the C11 core.</figcaption>
          </figure>
          <figure class="gallery-card">
            <img src="assets/screenshots/genera-doc-examiner.png" alt="Symbolics Document Examiner running under Genera 8.3" data-zoom="1">
            <figcaption><strong>Document Examiner</strong> — Symbolics online documentation browser via CD-ROM / LMFS.</figcaption>
          </figure>
          <figure class="gallery-card">
            <img src="assets/screenshots/genera-peek.png" alt="Genera 8.3 Peek process monitor" data-zoom="1">
            <figcaption><strong>Genera Peek</strong> — Live process table and scheduler running on emulated PIT timers.</figcaption>
          </figure>
        </div>
      </div>
    </section>

    <section class="pane">
      <div class="pane-titlebar">
        <span>Documentation Directory</span>
        <span class="pane-titlebar-meta"><a href="docs/index.html">Browse all {len(pages)} pages &rarr;</a></span>
      </div>
      <div class="pane-body">
        <div class="doc-group-grid">
          {''.join(doc_groups_html)}
        </div>
      </div>
    </section>
  </div>
"""
    return render_shell(
        page_title="Overview",
        current_html="index.html",
        nav_active="home",
        body_html=body,
        repo_url=repo_url,
        has_mermaid=False,
    )


def build_docs_index_html(pages: List[DocPage], repo_url: str) -> str:
    by_section: Dict[str, List[DocPage]] = {s: [] for s in SECTION_ORDER}
    for p in pages:
        by_section.setdefault(p.section, []).append(p)

    sections_html: List[str] = []
    for sec in SECTION_ORDER:
        sec_pages = by_section.get(sec, [])
        if not sec_pages:
            continue
        rows = []
        for p in sec_pages:
            href = rel_url("docs/index.html", p.rel_html)
            rows.append(
                f'<tr data-filter-item data-filter-text="{html.escape(p.title + " " + p.rel_md + " " + sec)}">'
                f'<td><a href="{href}">{html.escape(p.title)}</a></td>'
                f'<td><code>docs/{html.escape(p.rel_md)}</code></td>'
                f"</tr>"
            )
        sections_html.append(
            f"<h2>{html.escape(sec)}</h2>"
            "<table><thead><tr><th>Document</th><th>Source File</th></tr></thead>"
            f"<tbody>{''.join(rows)}</tbody></table>"
        )

    sidebar = render_sidebar(pages, "docs/index.html")
    body = f"""
  <div class="docs-shell">
    {sidebar}
    <article class="pane">
      <div class="pane-titlebar">
        <span>Documentation Index</span>
        <span class="pane-titlebar-meta">{len(pages)} Markdown documents generated from docs/</span>
      </div>
      <div class="pane-body doc-content">
        <h1>Ivory XL1200 Documentation</h1>
        <p>
          Every Markdown file under <code>docs/</code> is rendered directly into this static site by
          <code>scripts/build-site.py</code>. Use the filter box in the left sidebar to narrow by
          title or file path.
        </p>
        {''.join(sections_html)}
      </div>
    </article>
  </div>
"""
    return render_shell(
        page_title="Documentation",
        current_html="docs/index.html",
        nav_active="docs",
        body_html=body,
        repo_url=repo_url,
        has_mermaid=False,
    )


def build_doc_page_html(
    page: DocPage,
    pages: List[DocPage],
    prev_page: Optional[DocPage],
    next_page: Optional[DocPage],
    repo_url: str,
) -> str:
    sidebar = render_sidebar(pages, page.rel_html)
    prev_link = (
        f'<a href="{rel_url(page.rel_html, prev_page.rel_html)}">&larr; {html.escape(prev_page.title)}</a>'
        if prev_page
        else "<span></span>"
    )
    next_link = (
        f'<a href="{rel_url(page.rel_html, next_page.rel_html)}">{html.escape(next_page.title)} &rarr;</a>'
        if next_page
        else "<span></span>"
    )

    nav_key = "docs"
    if page.rel_md == "HISTORY.md":
        nav_key = "history"
    elif page.rel_md == "ROADMAP.md":
        nav_key = "roadmap"

    src_meta = f"docs/{page.rel_md}"
    if repo_url:
        src_url = f"{repo_url.rstrip('/')}/blob/main/docs/{page.rel_md}"
        src_meta = f'<a href="{html.escape(src_url)}" target="_blank" rel="noopener">docs/{html.escape(page.rel_md)}</a>'

    body = f"""
  <div class="docs-shell">
    {sidebar}
    <article class="pane">
      <div class="pane-titlebar">
        <span>{html.escape(page.section)}</span>
        <span class="pane-titlebar-meta">{src_meta}</span>
      </div>
      <div class="pane-body doc-content">
        {page.rendered_html}
        <nav class="doc-pager" aria-label="Document Pagination">
          {prev_link}
          {next_link}
        </nav>
      </div>
    </article>
  </div>
"""
    return render_shell(
        page_title=page.title,
        current_html=page.rel_html,
        nav_active=nav_key,
        body_html=body,
        repo_url=repo_url,
        has_mermaid=page.has_mermaid,
    )


def collect_docs(docs_dir: Path) -> List[DocPage]:
    pages: List[DocPage] = []
    for md_path in sorted(docs_dir.rglob("*.md")):
        rel_parts = md_path.relative_to(docs_dir).parts
        if any(part in EXCLUDED_DOC_DIRS for part in rel_parts):
            continue
        rel_md = posixpath.join(*rel_parts)
        rel_html = "docs/" + rel_md[:-3] + ".html"
        raw_md = md_path.read_text(encoding="utf-8")
        section, order = classify_doc(rel_md)
        title = extract_title(raw_md, md_path.stem)
        pages.append(DocPage(rel_md=rel_md, rel_html=rel_html, title=title, section=section, order=order, raw_md=raw_md))

    sec_rank = {name: i for i, name in enumerate(SECTION_ORDER)}
    pages.sort(key=lambda p: (sec_rank.get(p.section, 99), p.order, p.rel_md.lower()))
    return pages


def main() -> None:
    parser = argparse.ArgumentParser(description="Build the Ivory XL1200 static documentation site.")
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parent.parent, help="Repository root")
    parser.add_argument("--out", type=Path, default=None, help="Output directory (default: <root>/_site)")
    parser.add_argument("--repo-url", default="", help="Optional GitHub repo URL for source links")
    args = parser.parse_args()

    repo_root = args.root.resolve()
    out_dir = (args.out or (repo_root / "_site")).resolve()
    docs_dir = repo_root / "docs"
    site_static = repo_root / "site" / "static"

    if out_dir.exists():
        shutil.rmtree(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)

    # Copy static CSS/JS assets & shared screenshots
    assets_out = out_dir / "assets"
    assets_out.mkdir(parents=True, exist_ok=True)
    for f in site_static.iterdir():
        if f.is_file():
            shutil.copy2(f, assets_out / f.name)

    shots_src = docs_dir / "assets" / "screenshots"
    if shots_src.is_dir():
        shutil.copytree(shots_src, assets_out / "screenshots")

    # Copy standalone HTML docs (e.g. docs/keyboard-reference.html) if present
    for html_doc in docs_dir.glob("*.html"):
        dst = out_dir / "docs" / html_doc.name
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(html_doc, dst)

    pages = collect_docs(docs_dir)
    md_to_html = {f"docs/{p.rel_md}": p.rel_html for p in pages}

    md_ext = [
        "fenced_code",
        "tables",
        "toc",
        "sane_lists",
        "codehilite",
    ]
    md_ext_cfg = {
        "codehilite": {
            "guess_lang": False,
            "css_class": "codehilite",
        },
        "toc": {
            "permalink": False,
        },
    }

    for p in pages:
        cleaned, mermaids = preprocess_markdown(p.raw_md)
        p.has_mermaid = len(mermaids) > 0
        md = markdown.Markdown(extensions=md_ext, extension_configs=md_ext_cfg)
        rendered = md.convert(cleaned)
        rendered = restore_mermaids(rendered, mermaids)
        rendered = convert_github_alerts(rendered)
        rendered = rewrite_links(rendered, p, md_to_html, repo_root, args.repo_url)
        p.rendered_html = rendered

    # Emit landing page & docs index
    (out_dir / "index.html").write_text(build_home_html(pages, args.repo_url), encoding="utf-8")
    docs_out = out_dir / "docs"
    docs_out.mkdir(parents=True, exist_ok=True)
    (docs_out / "index.html").write_text(build_docs_index_html(pages, args.repo_url), encoding="utf-8")

    # Emit each doc page
    for i, p in enumerate(pages):
        prev_p = pages[i - 1] if i > 0 else None
        next_p = pages[i + 1] if i + 1 < len(pages) else None
        dest = out_dir / p.rel_html
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_text(build_doc_page_html(p, pages, prev_p, next_p, args.repo_url), encoding="utf-8")

    # Disable Jekyll on GitHub Pages
    (out_dir / ".nojekyll").write_text("", encoding="utf-8")
    print(f"Built static site into {out_dir} ({len(pages)} doc pages + index + docs/index)")


if __name__ == "__main__":
    main()
