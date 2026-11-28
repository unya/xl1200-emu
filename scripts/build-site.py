#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""
build-site.py — Static documentation & project website generator for Ivory XL1200.

Reads docs/**/*.md directly (without requiring frontmatter edits), normalizes
CommonMark-style lists (blank lines & 2-space nesting) for Python-Markdown,
renders LaTeX math via KaTeX, highlights code via Pygments, preserves Mermaid
blocks, annotates roadmap & plan documents with status tokens ([DONE], [PARTIAL],
[WIP], [TODO]), rewrites relative links to relative HTML paths, copies shared
screenshots, and emits a self-contained static site suitable for GitHub Pages
or local HTTP preview.
"""

from __future__ import annotations

import argparse
import html
import posixpath
import re
import shutil
import textwrap
from dataclasses import dataclass
from pathlib import Path
from typing import Dict, List, Optional, Tuple

import markdown
from pygments import highlight as pygments_highlight
from pygments.formatters import HtmlFormatter
from pygments.lexers import get_lexer_by_name
from pygments.util import ClassNotFound


EXCLUDED_DOC_DIRS = {
    "reference",
    "assets",
}

ALERT_RE = re.compile(
    r"<blockquote>\s*<p>\[!(NOTE|TIP|IMPORTANT|WARNING|CAUTION)\]\s*(.*?)</p>(.*?)</blockquote>",
    re.DOTALL,
)

HREF_RE = re.compile(r'(<a\b[^>]*\bhref=")([^"]+)(")', re.IGNORECASE)
IMG_SRC_RE = re.compile(r'(<img\b[^>]*\bsrc=")([^"]+)(")', re.IGNORECASE)

FENCE_OPEN_RE = re.compile(r"^([ \t]*)(`{3,}|~{3,})(.*)$")
BQ_PREFIX_RE = re.compile(r"^((?:[ \t]*>[ \t]?)+)(.*)$")
LIST_ITEM_RE = re.compile(r"^([ \t]*)(?:[-*+]|\d+\.)[ \t]+")
HR_RE = re.compile(r"^[ \t]*(?:[-*_][ \t]*){3,}$")

STATUS_INLINE_RE = re.compile(
    r"(?:<code>)?\[(DONE|PARTIAL|WIP|TODO)\](?:</code>)?",
)

# Display math: $$ ... $$ (single-line or multi-line)
DISPLAY_MATH_RE = re.compile(r"\$\$(.+?)\$\$", re.DOTALL)
# Inline math: $...$ (single line, no leading/trailing space inside delimiters)
INLINE_MATH_RE = re.compile(r"(?<!\\)(?<!\$)\$(?!\$|\s)((?:\\\$|[^$\n])+?)(?<!\s)\$(?!\$)")
# Inline code spans (`...` or ``...``)
INLINE_CODE_RE = re.compile(r"(`+)(.+?)\1")


BITSAVERS_MIRROR = "https://www.mirrorservice.org/sites/www.bitsavers.org/"


@dataclass
class DatasheetEntry:
    dest: str
    filename: str
    sha256: str
    size: int
    url: str
    mirror_url: str
    chip: str
    role: str
    source: str
    pattern: re.Pattern[str]


# Metadata & chip-matching regexes keyed by filename in scripts/assets.tsv
DATASHEET_META: Dict[str, Tuple[str, str, str]] = {
    "intel_82C54_pit.pdf": (
        "Intel 82C54",
        "Merlin-II Programmable Interval Timer (PIT)",
        r"\b82C?54\b",
    ),
    "intel_8237A_dmac.pdf": (
        "Intel 8237A",
        "Merlin-II Serial DMA Controller (DMAC)",
        r"\b8237A?\b",
    ),
    "st_M48T02_MK48T02_timekeeper.pdf": (
        "Mostek MK48T02 / ST M48T02",
        "Merlin-II 2 KiB Timekeeper NVRAM & TOD Clock",
        r"\bM[K]?48T02\b",
    ),
    "wd_WD33C93A_scsi_datasheet.pdf": (
        "Western Digital WD33C93A",
        "Merlin-II SCSI-2 Bus Interface Controller (Data Sheet)",
        r"\bWD33C93A?\b",
    ),
    "wd_WD33C93A_datasheet_and_appnotes_1990.pdf": (
        "Western Digital WD33C93A",
        "Merlin-II SCSI-2 SBIC Data Sheet & Application Notes (1990)",
        r"\bWD33C93A?\b",
    ),
    "intel_82586_lan_coprocessor.pdf": (
        "Intel 82586",
        "Merlin-II IEEE 802.3 Ethernet LAN Coprocessor (Data Sheet)",
        r"\b82586\b",
    ),
    "intel_82586_reference_manual_1983.pdf": (
        "Intel 82586",
        "Merlin-II IEEE 802.3 Ethernet LAN Reference Manual (1983)",
        r"\b82586\b",
    ),
    "signetics_1991_IC019_data_comm_SCN68562.pdf": (
        "Signetics SCN68562 / SCN26562",
        "Merlin-II Dual Universal Serial Comm Controller (1991 IC019 Databook)",
        r"\bSCN(?:68|26)562\b|\bDUSCC\b",
    ),
    "national_1988_mass_storage_DP8466.pdf": (
        "National DP8466 / DP8466A",
        "Merlin-II ESDI Disk Data Controller (1988 Mass Storage Handbook)",
        r"\bDP8466A?\b",
    ),
    "national_DP8466A_AN0500_esdi_1987.pdf": (
        "National DP8466A (AN-0500)",
        "Designing an ESDI Disk Controller Subsystem with DP8466A (1987)",
        r"\bDP8466A?\b",
    ),
    "cypress_VIC068A_VAC068A_users_guide.pdf": (
        "VTC / Cypress VIC068A",
        "Merlin-II VMEbus Interface Controller User's Guide",
        r"\bVIC068A?\b",
    ),
    "intel_82786_preliminary_datasheet_1986.pdf": (
        "Intel 82786",
        "Univision UDC-3400 CHMOS Graphics Coprocessor Preliminary Data Sheet",
        r"\b82786\b",
    ),
    "intel_82786_users_manual.pdf": (
        "Intel 82786",
        "Univision UDC-3400 Graphics Coprocessor User's Manual",
        r"\b82786\b",
    ),
    "brooktree_1989_product_databook_Bt458.pdf": (
        "Brooktree Bt458",
        "Univision UDC-3400 Triple 8-bit Color RAMDAC (1989 Product Databook)",
        r"\bBt458\b",
    ),
    "weitek_WTL3132_3332_fpdp_1988.pdf": (
        "Weitek WTL3132/3332 (W3x64 family)",
        "32-bit FPDP sibling of XL1200 W3164/W3364 FPA (1988)",
        r"\bW(?:TL)?3[13]64\b|\bW3x64\b|\bWeitek\b",
    ),
    "weitek_WTL1164_1165_64bit_ieee_1986.pdf": (
        "Weitek WTL1164/1165 (W3x64 family)",
        "64-bit IEEE-754 ALU/Multiplier predecessor to W3164/W3364 (1986)",
        r"\bW(?:TL)?3[13]64\b|\bW3x64\b|\bWeitek\b",
    ),
    "weitek_WTL3167_coprocessor_1988.pdf": (
        "Weitek WTL3167 (W3x64 core)",
        "Abacus coprocessor embedding the WTL3164 64-bit FPDP core (1988)",
        r"\bW(?:TL)?3[13]64\b|\bW3x64\b|\bWeitek\b",
    ),
}


def format_bytes(size: int) -> str:
    if size >= 1024 * 1024:
        return f"{size / (1024 * 1024):.1f} MiB"
    return f"{max(1, size // 1024)} KiB"


def load_datasheets(repo_root: Path) -> List[DatasheetEntry]:
    manifest = repo_root / "scripts" / "assets.tsv"
    if not manifest.is_file():
        return []
    entries: List[DatasheetEntry] = []
    for line in manifest.read_text(encoding="utf-8").splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        parts = line.split("\t")
        if len(parts) < 5 or parts[4].strip() != "datasheet":
            continue
        dest, sha, size_s, url = parts[0].strip(), parts[1].strip(), parts[2].strip(), parts[3].strip()
        fname = posixpath.basename(dest)
        chip, role, pat = DATASHEET_META.get(fname, (fname, "Component reference datasheet", r"$^"))
        mirror = ""
        source = "Archive"
        if url.startswith("https://bitsavers.org/"):
            mirror = BITSAVERS_MIRROR + url[len("https://bitsavers.org/"):]
            source = "Bitsavers"
        elif "pdos.csail.mit.edu" in url:
            source = "MIT PDOS"
        elif "archive.org" in url:
            source = "Internet Archive"
        entries.append(
            DatasheetEntry(
                dest=dest,
                filename=fname,
                sha256=sha,
                size=int(size_s),
                url=url,
                mirror_url=mirror,
                chip=chip,
                role=role,
                source=source,
                pattern=re.compile(pat, re.IGNORECASE),
            )
        )
    return entries


def render_datasheet_links(ds: DatasheetEntry) -> str:
    primary = f'<a href="{html.escape(ds.url)}" target="_blank" rel="noopener"><code>{html.escape(ds.filename)}</code></a>'
    if ds.mirror_url:
        mirror = f' (<a href="{html.escape(ds.mirror_url)}" target="_blank" rel="noopener">mirror</a>)'
        return primary + mirror
    return primary


def render_related_datasheets(page: DocPage, datasheets: List[DatasheetEntry]) -> str:
    if not datasheets or page.rel_md == "hardware-reference/README.md":
        return ""
    matched = [ds for ds in datasheets if ds.pattern.search(page.raw_md)]
    if not matched:
        return ""
    all_href = rel_url(page.rel_html, "docs/datasheets.html")
    lis = []
    for ds in matched:
        lis.append(
            f'<li><strong>{html.escape(ds.chip)}</strong> &mdash; {render_datasheet_links(ds)} '
            f'<span class="datasheet-meta">({format_bytes(ds.size)}, {html.escape(ds.source)})</span></li>'
        )
    return (
        '\n<section class="datasheet-box" aria-label="Related Chip Datasheets">\n'
        '  <div class="datasheet-box-bar">\n'
        f'    <span>Related Chip Datasheets ({len(matched)})</span>\n'
        f'    <a href="{all_href}">All Component Datasheets &rarr;</a>\n'
        '  </div>\n'
        f'  <ul class="datasheet-list">{"".join(lis)}</ul>\n'
        '</section>\n'
    )


@dataclass
class DocPage:
    rel_md: str          # e.g. "ROADMAP.md" or "emulator/README.md"
    rel_html: str        # e.g. "docs/ROADMAP.html" or "docs/emulator/README.html"
    title: str
    section: str
    order: int
    raw_md: str
    status: str = ""     # "", "done", "partial", "wip", "todo"
    rendered_html: str = ""
    has_mermaid: bool = False
    has_math: bool = False


START_HERE_ORDER = {
    "HISTORY.md": 10,
    "ROADMAP.md": 20,
    "DEVELOPER_GUIDE.md": 30,
    "KEYBOARD_REFERENCE.md": 40,
    "genera-8.3-cdrom-install.md": 50,
    "architecture.md": 60,
}

# Ordered to match docs/ROADMAP.md (completed first, then Tier 1 -> Tier 3)
PLAN_ORDER = {
    "cpu-acceleration-plan.md": 10,
    "gui-scripting-windows-plan.md": 20,
    "debugger-profiler-plan.md": 30,
    "audio-plan.md": 40,
    "networking-chaosnet-plan.md": 50,
    "memory-expansion-plan.md": 60,
    "vme-bus-plan.md": 70,
    "genera-pv.md": 80,
    "color-graphics-plan.md": 90,
    "platforms-and-ci-plan.md": 100,
    "genera-autoinstall-plan.md": 110,
}

# Explicit status overrides for plans where baseline capabilities already exist
# (or matches docs/ROADMAP.md dashboard tokens)
DOC_STATUS_OVERRIDES = {
    "cpu-acceleration-plan.md": "done",
    "gui-scripting-windows-plan.md": "done",
    "avx512.md": "done",
    "networking-chaosnet-plan.md": "partial",
    "platforms-and-ci-plan.md": "partial",
    "genera-autoinstall-plan.md": "partial",
    "debugger-profiler-plan.md": "todo",
    "audio-plan.md": "todo",
    "memory-expansion-plan.md": "todo",
    "vme-bus-plan.md": "todo",
    "genera-pv.md": "todo",
    "color-graphics-plan.md": "todo",
}

STATUS_META = {
    "done": ("DONE", "Implemented and verified"),
    "partial": ("PARTIAL", "Baseline implemented; planned extensions remain"),
    "wip": ("WIP", "Implementation in progress"),
    "todo": ("TODO", "Proposed design plan; not yet implemented"),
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
    if rel_md in PLAN_ORDER or rel_md.endswith("-plan.md") or rel_md == "genera-pv.md":
        return ("Plans & Roadmap Specs", PLAN_ORDER.get(rel_md, 200))
    return ("Architecture & Guides", 10)


def detect_doc_status(rel_md: str, raw_md: str) -> str:
    if rel_md in DOC_STATUS_OVERRIDES:
        return DOC_STATUS_OVERRIDES[rel_md]
    head = "\n".join(raw_md.splitlines()[:12])
    m = re.search(r"Status\s*:\s*([^\n]+)", head, re.IGNORECASE)
    if not m:
        return ""
    val = m.group(1).lower()
    if any(k in val for k in ("implemented", "completed", "complete", "done")):
        return "done"
    if any(k in val for k in ("partial", "extends the working")):
        return "partial"
    if any(k in val for k in ("in progress", "wip", "active")):
        return "wip"
    if any(k in val for k in ("future", "proposed", "planned", "not yet", "optional")):
        return "todo"
    return ""


def render_status_token(status: str) -> str:
    if status not in STATUS_META:
        return ""
    label, hint = STATUS_META[status]
    return f'<span class="status-token status-{status}" title="{html.escape(hint)}">{label}</span>'


def extract_title(raw_md: str, fallback: str) -> str:
    for line in raw_md.splitlines():
        s = line.strip()
        if s.startswith("# "):
            title = s[2:].strip()
            title = re.sub(r"`([^`]+)`", r"\1", title)
            return title
    return fallback


def rel_url(from_html: str, to_path: str) -> str:
    from_dir = posixpath.dirname(from_html) or "."
    return posixpath.relpath(to_path, from_dir)


def _split_blockquote(line: str) -> Tuple[str, str]:
    m = BQ_PREFIX_RE.match(line)
    if m:
        return m.group(1), m.group(2)
    return "", line


def normalize_markdown_lists(raw_md: str) -> str:
    """
    Bridge CommonMark/GFM list conventions to Python-Markdown:
      1. Ensure a blank line precedes the start of a list when immediately
         following a paragraph or non-list line (including inside blockquotes).
      2. Re-indent 2-space / 3-space nested list items (and their continuation
         lines) to 4-space multiples so Python-Markdown builds proper nested
         <ul>/<ol> elements instead of merging items inline.
    Fenced code blocks are tracked and left unmodified (except list-relative
    indentation when a fence lives inside a normalized list item).
    """
    lines = raw_md.splitlines()
    out: List[str] = []

    in_fence = False
    fence_char = ""
    fence_len = 0
    fence_indent_delta = 0

    # Active list indent stack per blockquote depth: list of (orig_indent, norm_indent)
    indent_stack: List[Tuple[int, int]] = []
    active_bq = ""
    prev_was_list_context = False

    for line in lines:
        bq, body = _split_blockquote(line)
        bq_key = ">" * bq.count(">")

        if in_fence:
            fm = FENCE_OPEN_RE.match(body)
            if fm and fm.group(2)[0] == fence_char and len(fm.group(2)) >= fence_len and fm.group(3).strip() == "":
                in_fence = False
                if fence_indent_delta > 0 and body.strip():
                    body = (" " * fence_indent_delta) + body
                fence_indent_delta = 0
                out.append(bq + body)
                continue
            if fence_indent_delta > 0 and body:
                body = (" " * fence_indent_delta) + body
            out.append(bq + body)
            continue

        # Check for fenced code block start
        fm = FENCE_OPEN_RE.match(body)
        if fm:
            in_fence = True
            fence_char = fm.group(2)[0]
            fence_len = len(fm.group(2))
            fence_indent_delta = 0
            raw_ind = len(fm.group(1).expandtabs(4))
            if indent_stack and bq_key == active_bq and raw_ind > 0:
                orig_top, norm_top = indent_stack[-1]
                target_ind = norm_top + 4
                if raw_ind < target_ind:
                    fence_indent_delta = target_ind - raw_ind
                    body = (" " * fence_indent_delta) + body
            else:
                indent_stack.clear()
                prev_was_list_context = False
            out.append(bq + body)
            continue

        # Switching blockquote depth resets list context
        if bq_key != active_bq:
            indent_stack.clear()
            prev_was_list_context = False
            active_bq = bq_key

        stripped = body.strip()
        if not stripped:
            out.append(line)
            continue

        lm = LIST_ITEM_RE.match(body)
        if lm and not HR_RE.match(body):
            raw_ind = len(lm.group(1).expandtabs(4))
            content_after_indent = body[len(lm.group(1)):]

            # If starting a list (top-level or nested) or next item directly after a non-blank non-list line, insert blank separator
            if out:
                prev_bq, prev_body = _split_blockquote(out[-1])
                prev_bq_key = ">" * prev_bq.count(">")
                prev_s = prev_body.strip()
                if (
                    prev_bq_key == bq_key
                    and prev_s
                    and not LIST_ITEM_RE.match(prev_body)
                    and not prev_s.startswith("#")
                    and not prev_s.startswith("|")
                    and not HR_RE.match(prev_body)
                ):
                    out.append(bq.rstrip() if bq else "")

            # Compute normalized 4-space nesting level
            dedented = False
            while indent_stack and raw_ind < indent_stack[-1][0]:
                indent_stack.pop()
                dedented = True
            if not indent_stack:
                norm_ind = 0
                indent_stack.append((raw_ind, norm_ind))
            elif raw_ind == indent_stack[-1][0]:
                norm_ind = indent_stack[-1][1]
            else:
                # Deeper than top of stack -> nest one level (+4 spaces)
                norm_ind = indent_stack[-1][1] + 4
                indent_stack.append((raw_ind, norm_ind))

            if dedented and out and out[-1].strip():
                out.append(bq.rstrip() if bq else "")

            out.append(bq + (" " * norm_ind) + content_after_indent)
            prev_was_list_context = True
            continue

        # Non-list, non-blank line
        raw_ind = len(body) - len(body.lstrip(" \t"))
        raw_ind_exp = len(body[:raw_ind].expandtabs(4))

        if indent_stack and prev_was_list_context and raw_ind_exp > indent_stack[0][0]:
            # Indented continuation line inside current list item
            while len(indent_stack) > 1 and raw_ind_exp <= indent_stack[-1][0]:
                indent_stack.pop()
            orig_top, norm_top = indent_stack[-1]
            extra = max(0, raw_ind_exp - (orig_top + 2))
            norm_cont = norm_top + 4 + extra
            out.append(bq + (" " * norm_cont) + body.lstrip(" \t"))
        else:
            indent_stack.clear()
            prev_was_list_context = False
            out.append(line)

    return "\n".join(out) + ("\n" if raw_md.endswith("\n") else "")


def render_fenced_code_html(lang: str, raw_code: str) -> str:
    """Highlight an indented fenced code block via Pygments (matching codehilite)."""
    code = textwrap.dedent(raw_code).strip("\n") + "\n"
    lang_clean = lang.strip().lower()
    if lang_clean and lang_clean not in ("text", "plain", "txt", "none"):
        try:
            lexer = get_lexer_by_name(lang_clean, stripall=False)
            formatter = HtmlFormatter(cssclass="codehilite")
            return pygments_highlight(code, lexer, formatter).strip()
        except ClassNotFound:
            pass
    return f'<div class="codehilite"><pre><span></span><code>{html.escape(code)}</code></pre></div>'


def preprocess_markdown(raw_md: str) -> Tuple[str, List[str], List[str], List[str], List[str]]:
    """
    1. Normalize CommonMark lists for Python-Markdown.
    2. Extract ```mermaid blocks before Pygments touches them.
    3. Pre-render indented fenced code blocks (inside list items, which
       Python-Markdown's built-in fenced_code extension does not parse) and
       temporarily mask top-level fenced code blocks & inline code spans.
    4. Extract LaTeX display ($$...$$) and inline ($...$) math, then restore
       masked top-level code.
    """
    text = normalize_markdown_lists(raw_md)

    mermaids: List[str] = []
    indented_fences: List[str] = []
    fences: List[str] = []
    inline_codes: List[str] = []
    block_maths: List[str] = []
    inline_maths: List[str] = []

    def _stash_fence(m: re.Match[str]) -> str:
        indent = m.group(1)
        lang = (m.group(2) or "").strip()
        body = m.group(3)
        if lang.lower() == "mermaid":
            idx = len(mermaids)
            mermaids.append(textwrap.dedent(body).strip())
            return f"\n\n{indent}IVORY_MERMAID_PLACEHOLDER_{idx}\n\n"
        if len(indent) > 0:
            idx = len(indented_fences)
            indented_fences.append(render_fenced_code_html(lang, body))
            return f"\n\n{indent}IVORY_HTML_FENCE_{idx}\n\n"
        idx = len(fences)
        fences.append(m.group(0))
        return f"IVORY_CODE_FENCE_MASK_{idx}"

    text = re.sub(
        r"^([ \t]*)```([^\n]*)\n(.*?)^[ \t]*```[ \t]*$",
        _stash_fence,
        text,
        flags=re.DOTALL | re.MULTILINE,
    )

    # Temporarily mask inline code spans (`...`) so $ inside code is never treated as math
    def _mask_inline_code(m: re.Match[str]) -> str:
        idx = len(inline_codes)
        inline_codes.append(m.group(0))
        return f"IVORY_INLINE_CODE_MASK_{idx}"

    text = INLINE_CODE_RE.sub(_mask_inline_code, text)

    # Extract display math $$...$$
    def _stash_display_math(m: re.Match[str]) -> str:
        idx = len(block_maths)
        block_maths.append(m.group(1).strip())
        return f"\n\nIVORY_MATH_BLOCK_{idx}\n\n"

    text = DISPLAY_MATH_RE.sub(_stash_display_math, text)

    # Extract inline math $...$
    def _stash_inline_math(m: re.Match[str]) -> str:
        idx = len(inline_maths)
        inline_maths.append(m.group(1).strip())
        return f"IVORY_MATH_INLINE_{idx}"

    text = INLINE_MATH_RE.sub(_stash_inline_math, text)

    # Restore masked inline code & top-level fenced code blocks
    for idx in range(len(inline_codes) - 1, -1, -1):
        text = text.replace(f"IVORY_INLINE_CODE_MASK_{idx}", inline_codes[idx])
    for idx in range(len(fences) - 1, -1, -1):
        text = text.replace(f"IVORY_CODE_FENCE_MASK_{idx}", fences[idx])

    return text, mermaids, indented_fences, block_maths, inline_maths


def restore_indented_fences(rendered: str, indented_fences: List[str]) -> str:
    for idx, block in enumerate(indented_fences):
        rendered = rendered.replace(f"<p>IVORY_HTML_FENCE_{idx}</p>", block)
        rendered = rendered.replace(f"IVORY_HTML_FENCE_{idx}", block)
    return rendered


def restore_mermaids(rendered: str, mermaids: List[str]) -> str:
    for idx, src in enumerate(mermaids):
        block = f'<pre class="mermaid">{html.escape(src)}</pre>'
        rendered = rendered.replace(f"<p>IVORY_MERMAID_PLACEHOLDER_{idx}</p>", block)
        rendered = rendered.replace(f"IVORY_MERMAID_PLACEHOLDER_{idx}", block)
    return rendered


def restore_math(rendered: str, block_maths: List[str], inline_maths: List[str]) -> str:
    for idx, tex in enumerate(block_maths):
        esc = html.escape(tex, quote=True)
        block = f'<div class="math-block" data-tex="{esc}">$${html.escape(tex)}$$</div>'
        rendered = rendered.replace(f"<p>IVORY_MATH_BLOCK_{idx}</p>", block)
        rendered = rendered.replace(f"IVORY_MATH_BLOCK_{idx}", block)
    for idx, tex in enumerate(inline_maths):
        esc = html.escape(tex, quote=True)
        span = f'<span class="math-inline" data-tex="{esc}">\\({html.escape(tex)}\\)</span>'
        rendered = rendered.replace(f"IVORY_MATH_INLINE_{idx}", span)
    return rendered


def convert_status_tokens(rendered: str) -> str:
    """Convert inline [DONE], [PARTIAL], [WIP], [TODO] markers into styled status tokens."""
    def _sub(m: re.Match[str]) -> str:
        return render_status_token(m.group(1).lower())
    return STATUS_INLINE_RE.sub(_sub, rendered)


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

        if path_part.endswith("/") or (repo_root / resolved_repo).is_dir():
            cand_readme = posixpath.join(resolved_repo, "README.md")
            if cand_readme in md_to_html:
                return f"{prefix}{rel_url(page.rel_html, md_to_html[cand_readme])}{anchor}{suffix}"
            if resolved_repo == "docs":
                return f"{prefix}{rel_url(page.rel_html, 'docs/index.html')}{anchor}{suffix}"

        if resolved_repo in md_to_html:
            return f"{prefix}{rel_url(page.rel_html, md_to_html[resolved_repo])}{anchor}{suffix}"

        if resolved_repo.startswith("docs/") and resolved_repo.endswith(".html"):
            if (repo_root / resolved_repo).is_file():
                return f"{prefix}{rel_url(page.rel_html, resolved_repo)}{anchor}{suffix}"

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


THEME_INIT_SCRIPT = (
    "<script>"
    "(function(){try{"
    "var s=localStorage.getItem('ivory-xl1200-polarity');"
    "var t=(s==='wob'||s==='bow')?s:(window.matchMedia&&window.matchMedia('(prefers-color-scheme: dark)').matches?'wob':'bow');"
    "document.documentElement.setAttribute('data-theme',t);"
    "}catch(_){}})();"
    "</script>"
)


def render_shell(
    *,
    page_title: str,
    current_html: str,
    nav_active: str,
    body_html: str,
    repo_url: str,
    has_mermaid: bool = False,
    has_math: bool = False,
) -> str:
    css_href = rel_url(current_html, "assets/genera.css")
    js_href = rel_url(current_html, "assets/genera.js")
    home_href = rel_url(current_html, "index.html")
    docs_href = rel_url(current_html, "docs/index.html")
    ds_href = rel_url(current_html, "docs/datasheets.html")
    hist_href = rel_url(current_html, "docs/HISTORY.html")
    road_href = rel_url(current_html, "docs/ROADMAP.html")

    def nav_cls(key: str) -> str:
        return ' class="active"' if nav_active == key else ""

    gh_link = ""
    if repo_url:
        gh_link = f'<a href="{html.escape(repo_url)}" target="_blank" rel="noopener">GitHub</a>'

    katex_css = ""
    katex_js = ""
    if has_math:
        katex_css = (
            '\n  <link rel="stylesheet" '
            'href="https://cdn.jsdelivr.net/npm/katex@0.16.11/dist/katex.min.css" crossorigin="anonymous">'
        )
        katex_js = (
            '\n  <script src="https://cdn.jsdelivr.net/npm/katex@0.16.11/dist/katex.min.js" crossorigin="anonymous"></script>'
            "\n  <script>(function(){if(!window.katex)return;"
            "document.querySelectorAll('.math-block[data-tex]').forEach(function(el){"
            "katex.render(el.getAttribute('data-tex'),el,{displayMode:true,throwOnError:false});});"
            "document.querySelectorAll('.math-inline[data-tex]').forEach(function(el){"
            "katex.render(el.getAttribute('data-tex'),el,{displayMode:false,throwOnError:false});});"
            "})();</script>"
        )

    mermaid_tag = ""
    if has_mermaid:
        mermaid_tag = (
            '\n  <script src="https://cdn.jsdelivr.net/npm/mermaid@11/dist/mermaid.min.js"></script>'
            "\n  <script>if(window.mermaid){mermaid.initialize({startOnLoad:true,"
            "theme:document.documentElement.getAttribute('data-theme')==='wob'?'dark':'neutral'});}</script>"
        )

    return f"""<!DOCTYPE html>
<html lang="en">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>{html.escape(page_title)} — Ivory XL1200 Emulator</title>
  {THEME_INIT_SCRIPT}
  <link rel="stylesheet" href="{css_href}">{katex_css}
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
        <a href="{ds_href}"{nav_cls("datasheets")}>Datasheets</a>
        <a href="{hist_href}"{nav_cls("history")}>History</a>
        <a href="{road_href}"{nav_cls("roadmap")}>Roadmap</a>
        {gh_link}
        <button id="polarity-toggle" class="genera-btn" type="button" data-hint="Toggle Black-on-White / White-on-Black display polarity (defaults to system preference)">Polarity: BOW</button>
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

  <script src="{js_href}"></script>{katex_js}{mermaid_tag}
</body>
</html>
"""


def render_sidebar(pages: List[DocPage], current_html: str) -> str:
    by_section: Dict[str, List[DocPage]] = {s: [] for s in SECTION_ORDER}
    for p in pages:
        by_section.setdefault(p.section, []).append(p)

    chunks = [
        '<aside class="docs-sidebar" aria-label="Documentation Navigation">',
        '<input id="doc-filter" class="sidebar-filter" type="search" placeholder="Filter docs or status..." aria-label="Filter documentation">',
    ]
    index_href = rel_url(current_html, "docs/index.html")
    idx_cls = ' class="current"' if current_html == "docs/index.html" else ""
    ds_href = rel_url(current_html, "docs/datasheets.html")
    ds_cls = ' class="current"' if current_html == "docs/datasheets.html" else ""
    chunks.append(
        '<div class="sidebar-section">'
        '<div class="sidebar-section-title">Directory</div>'
        '<ul class="sidebar-list">'
        f'<li data-filter-item data-filter-text="documentation index all pages">'
        f'<a href="{index_href}"{idx_cls}>All Documentation</a></li>'
        f'<li data-filter-item data-filter-text="component datasheets pdf chips 82c54 8237a mk48t02 wd33c93a 82586 scn68562 dp8466 vic068 82786 bt458 weitek">'
        f'<a href="{ds_href}"{ds_cls}>Component Datasheets</a></li>'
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
            badge = render_status_token(p.status)
            status_word = STATUS_META[p.status][0] if p.status in STATUS_META else ""
            filter_text = html.escape(f"{p.title} {p.rel_md} {status_word}".strip())
            chunks.append(
                f'<li data-filter-item data-filter-text="{filter_text}">'
                f'<a href="{href}"{cls}>{html.escape(p.title)}</a>{badge}</li>'
            )
        chunks.append("</ul></div>")
    chunks.append("</aside>")
    return "\n".join(chunks)


def build_home_html(pages: List[DocPage], datasheets: List[DatasheetEntry], repo_url: str) -> str:
    by_section: Dict[str, List[DocPage]] = {s: [] for s in SECTION_ORDER}
    for p in pages:
        by_section.setdefault(p.section, []).append(p)

    doc_groups_html: List[str] = []
    for sec in ("Start Here", "C11 Emulator", "Hardware Reference", "Plans & Roadmap Specs"):
        items = by_section.get(sec, [])
        if not items:
            continue
        limit = 12 if sec == "Plans & Roadmap Specs" else 8
        lis = "".join(
            f'<li><a href="{p.rel_html}">{html.escape(p.title)}</a> {render_status_token(p.status)}</li>'
            for p in items[:limit]
        )
        if sec == "Hardware Reference" and datasheets:
            lis += f'<li><a href="docs/datasheets.html">Component Datasheets Archive ({len(datasheets)} PDFs)</a></li>'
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
              <a href="docs/datasheets.html">Chip Datasheets ({len(datasheets)} PDFs)</a>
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
        has_math=False,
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
        has_any_status = any(p.status for p in sec_pages)
        rows = []
        for p in sec_pages:
            href = rel_url("docs/index.html", p.rel_html)
            badge = render_status_token(p.status)
            status_word = STATUS_META[p.status][0] if p.status in STATUS_META else ""
            status_td = f"<td>{badge}</td>" if has_any_status else ""
            rows.append(
                f'<tr data-filter-item data-filter-text="{html.escape(p.title + " " + p.rel_md + " " + sec + " " + status_word)}">'
                f'<td><a href="{href}">{html.escape(p.title)}</a></td>'
                f"{status_td}"
                f'<td><code>docs/{html.escape(p.rel_md)}</code></td>'
                f"</tr>"
            )
        status_th = "<th>Status</th>" if has_any_status else ""
        sections_html.append(
            f"<h2>{html.escape(sec)}</h2>"
            f"<table><thead><tr><th>Document</th>{status_th}<th>Source File</th></tr></thead>"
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
          title, file path, or status token (<code>DONE</code>, <code>PARTIAL</code>, <code>TODO</code>).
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
        has_math=False,
    )


def build_datasheets_html(pages: List[DocPage], datasheets: List[DatasheetEntry], repo_url: str) -> str:
    sidebar = render_sidebar(pages, "docs/datasheets.html")
    rows = []
    for ds in datasheets:
        ftext = html.escape(f"{ds.chip} {ds.role} {ds.filename} {ds.source}".lower())
        rows.append(
            f'<tr data-filter-item data-filter-text="{ftext}">'
            f'<td><strong>{html.escape(ds.chip)}</strong></td>'
            f'<td>{html.escape(ds.role)}</td>'
            f'<td>{render_datasheet_links(ds)}</td>'
            f'<td>{format_bytes(ds.size)}</td>'
            f'<td><code>{html.escape(ds.sha256[:12])}</code></td>'
            f'</tr>'
        )

    manifest_meta = "scripts/assets.tsv"
    if repo_url:
        manifest_meta = f'<a href="{html.escape(repo_url.rstrip("/"))}/blob/main/scripts/assets.tsv" target="_blank" rel="noopener">scripts/assets.tsv</a>'

    body = f"""
  <div class="docs-shell">
    {sidebar}
    <article class="pane">
      <div class="pane-titlebar">
        <span>Component Datasheets Archive</span>
        <span class="pane-titlebar-meta">{len(datasheets)} pinned PDFs &middot; {manifest_meta}</span>
      </div>
      <div class="pane-body doc-content">
        <h1>XL1200, Merlin-II &amp; VME Component Datasheets</h1>
        <p>
          Public datasheets and vendor reference manuals for the off-the-shelf ICs on the Symbolics
          XL1200, Merlin-II motherboard, and VMEbus color boards. Third-party PDFs are not committed
          to Git; every file below is pinned by SHA-256 in <code>scripts/assets.tsv</code> and can be
          opened directly from the upstream archive or fetched locally into <code>datasheets/</code>:
        </p>
        <pre><code>scripts/fetch-assets.sh --datasheets
scripts/fetch-assets.sh --datasheets --check</code></pre>
        <table>
          <thead>
            <tr>
              <th>Chip</th>
              <th>Role / Document</th>
              <th>Archived PDF (Upstream / Mirror)</th>
              <th>Size</th>
              <th>SHA-256</th>
            </tr>
          </thead>
          <tbody>
            {''.join(rows)}
          </tbody>
        </table>
        <div class="callout callout-note">
          <div class="callout-title">Unarchived Vintage Parts</div>
          <p>
            Standalone vendor datasheets for the <strong>Weitek WTL3164 / WTL3364</strong> (64-bit
            FPA) and <strong>AMD Am8158</strong> (monochrome video timing controller) are not
            publicly archived on Bitsavers or Internet Archive. Closest Weitek FPDP family sheets
            (<code>WTL3132/3332</code>, <code>WTL1164/1165</code>, and <code>WTL3167</code>) are
            included above, and register-level behavior for both parts is documented in
            <a href="hardware-reference/01-cpu-data-types-and-registers.html">Hardware Reference Vol. 1</a>
            and <a href="hardware-reference/05-xl1200-workstation-peripherals.html">Vol. 5</a>.
          </p>
        </div>
      </div>
    </article>
  </div>
"""
    return render_shell(
        page_title="Component Datasheets",
        current_html="docs/datasheets.html",
        nav_active="datasheets",
        body_html=body,
        repo_url=repo_url,
        has_mermaid=False,
        has_math=False,
    )


def build_doc_page_html(
    page: DocPage,
    pages: List[DocPage],
    datasheets: List[DatasheetEntry],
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

    titlebar_badge = render_status_token(page.status)
    titlebar_left = (
        f'<span class="pane-titlebar-left"><span>{html.escape(page.section)}</span>{titlebar_badge}</span>'
        if titlebar_badge
        else f"<span>{html.escape(page.section)}</span>"
    )

    related_ds = render_related_datasheets(page, datasheets)

    body = f"""
  <div class="docs-shell">
    {sidebar}
    <article class="pane">
      <div class="pane-titlebar">
        {titlebar_left}
        <span class="pane-titlebar-meta">{src_meta}</span>
      </div>
      <div class="pane-body doc-content">
        {page.rendered_html}
        {related_ds}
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
        has_math=page.has_math,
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
        status = detect_doc_status(rel_md, raw_md)
        pages.append(
            DocPage(
                rel_md=rel_md,
                rel_html=rel_html,
                title=title,
                section=section,
                order=order,
                raw_md=raw_md,
                status=status,
            )
        )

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
    datasheets = load_datasheets(repo_root)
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
        cleaned, mermaids, indented_fences, block_maths, inline_maths = preprocess_markdown(p.raw_md)
        p.has_mermaid = len(mermaids) > 0
        p.has_math = (len(block_maths) + len(inline_maths)) > 0
        md = markdown.Markdown(extensions=md_ext, extension_configs=md_ext_cfg)
        rendered = md.convert(cleaned)
        rendered = restore_mermaids(rendered, mermaids)
        rendered = restore_indented_fences(rendered, indented_fences)
        rendered = restore_math(rendered, block_maths, inline_maths)
        rendered = convert_github_alerts(rendered)
        rendered = convert_status_tokens(rendered)
        rendered = rewrite_links(rendered, p, md_to_html, repo_root, args.repo_url)
        p.rendered_html = rendered

    # Emit landing page, docs index & component datasheets directory
    (out_dir / "index.html").write_text(build_home_html(pages, datasheets, args.repo_url), encoding="utf-8")
    docs_out = out_dir / "docs"
    docs_out.mkdir(parents=True, exist_ok=True)
    (docs_out / "index.html").write_text(build_docs_index_html(pages, args.repo_url), encoding="utf-8")
    (docs_out / "datasheets.html").write_text(build_datasheets_html(pages, datasheets, args.repo_url), encoding="utf-8")

    # Emit each doc page
    for i, p in enumerate(pages):
        prev_p = pages[i - 1] if i > 0 else None
        next_p = pages[i + 1] if i + 1 < len(pages) else None
        dest = out_dir / p.rel_html
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_text(build_doc_page_html(p, pages, datasheets, prev_p, next_p, args.repo_url), encoding="utf-8")

    # Disable Jekyll on GitHub Pages
    (out_dir / ".nojekyll").write_text("", encoding="utf-8")
    math_pages = sum(1 for p in pages if p.has_math)
    status_pages = sum(1 for p in pages if p.status)
    ds_linked_pages = sum(
        1 for p in pages
        if p.rel_md != "hardware-reference/README.md" and any(ds.pattern.search(p.raw_md) for ds in datasheets)
    )
    print(
        f"Built static site into {out_dir} "
        f"({len(pages)} doc pages + index + docs/index + docs/datasheets; "
        f"{math_pages} math pages, {status_pages} status-tagged, {len(datasheets)} datasheets linked across {ds_linked_pages} pages)"
    )


if __name__ == "__main__":
    main()
