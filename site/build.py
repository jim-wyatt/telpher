#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.11"
# dependencies = ["markdown-it-py==4.4.0"]
# ///
"""Builds the site into _site/: site/index.html with parts of README.md put in.

The README is the only source of the text; the template has the frame, the hero
and the teasers. The demo player gets its recordings and the glyphs they need. Markers in the template say what goes where:

  <!-- readme: Install -->             the section under that heading
  <!-- readme: Install | base=3 -->    the same, below a level 3 heading
  <!-- readme: @intro-list -->         the bullet list before the first "##"
  <!-- demo: vim -->                   the same, from site/demo/transcript.md
  <!-- if repo_url -->...<!-- end -->  only once repo_url is set
  <a href="repo:docs/x.md">..</a>      a link into the repository, or plain text

    uv run site/build.py        uv reads the "/// script" block above and fetches markdown-it-py

How it fits: site/check.py checks what this wrote, and CI's job "site" runs
both. The recordings in site/casts/ come from site/demo/record.sh, which runs
real programs through test/host_test.c; site/player.js draws them in the
browser with the Tab5's own font files (main/fonts/), made smaller here.
The page loads nothing from other servers.
"""

import copy
import html
import json
import re
import shutil
import struct
import sys
import tomllib
import zlib
from pathlib import Path
from urllib.parse import quote, urlsplit

from markdown_it import MarkdownIt

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
OUT = ROOT / "_site"
STATUS = ("ssh me@pc.local", "VPN", "12:00")  # as in player.js, drawStatus()


def fail(msg):
    sys.exit(f"build.py: {msg}")


def slug(text):
    return re.sub(r"[^a-z0-9]+", "-", text.lower()).strip("-") or "section"


def level(tok):
    return int(tok.tag[1])


def heading_text(tokens, i):
    return tokens[i + 1].content.strip()


# --- picking parts of the README ---------------------------------------------


def find_section(tokens, name, source):
    """Tokens under the heading `name`, up to the next heading as high or higher."""
    for i, t in enumerate(tokens):
        if t.type == "heading_open" and heading_text(tokens, i) == name:
            lvl = level(t)
            end = len(tokens)
            for j in range(i + 3, len(tokens)):
                if tokens[j].type == "heading_open" and level(tokens[j]) <= lvl:
                    end = j
                    break
            return lvl, tokens[i + 3 : end]
    known = ", ".join(repr(heading_text(tokens, i)) for i, t in enumerate(tokens)
                      if t.type == "heading_open")
    fail(f"{source} has no heading {name!r}. Headings there: {known}")


def intro_list(tokens):
    """The first bullet list before the first level 2 heading."""
    for i, t in enumerate(tokens):
        if t.type == "heading_open" and level(t) == 2:
            break
        if t.type == "bullet_list_open":
            depth = 0
            for j in range(i, len(tokens)):
                depth += tokens[j].nesting
                if depth == 0:
                    return 0, tokens[i : j + 1]
    fail("README.md has no bullet list before its first '##' heading")


def shift_headings(tokens, src_level, base, ids):
    """Level src_level becomes base, so the outline of the page stays right."""
    for i, t in enumerate(tokens):
        if t.type != "heading_open":
            continue
        new = base + level(t) - src_level
        if new > 6:
            fail(f"heading {heading_text(tokens, i)!r} would become level {new}")
        t.tag = f"h{new}"
        want = slug(heading_text(tokens, i))
        cand, n = want, 2
        while cand in ids:
            cand, n = f"{want}-{n}", n + 1
        ids.add(cand)
        t.attrSet("id", cand)


# --- links and images ---------------------------------------------------------


def repo_link(path, frag, repo_url):
    """The URL of a file in the repository on its host, or None while site.toml has no repo_url."""
    if not repo_url:
        return None
    url = f"{repo_url}/blob/HEAD/{quote(path)}"
    return url + (f"#{frag}" if frag else "")


def fix_inline(tokens, ids, repo_url, assets):
    """Makes the README's links and pictures work on the page.

    A link to a heading that is on the page stays; a link to a file becomes a
    link into the repository (or plain text without repo_url); pictures are
    copied next to the page. Links out of the repository stop the build.
    """
    for t in tokens:
        if t.type != "inline" or not t.children:
            continue
        out, dropping = [], False
        for c in t.children:
            if c.type == "link_open":
                href = c.attrGet("href")
                parts = urlsplit(href)
                if parts.scheme or parts.netloc:
                    out.append(c)
                    continue
                if not parts.path and parts.fragment in ids:
                    out.append(c)
                    continue
                path = parts.path or "README.md"
                if path.startswith("/") or ".." in path.split("/"):
                    fail(f"README link {href!r} leaves the repository")
                new = repo_link(path, parts.fragment, repo_url)
                if new:
                    c.attrSet("href", new)
                    out.append(c)
                else:
                    dropping = True  # plain text: keep the words, lose the link
            elif c.type == "link_close" and dropping:
                dropping = False
            elif c.type == "link_close":
                out.append(c)
            else:
                if c.type == "image":
                    c.attrSet("src", asset(c.attrGet("src"), assets))
                out.append(c)
        t.children = out


def asset(src, assets):
    """Copies a picture from the README next to the page; returns its new URL."""
    parts = urlsplit(src)
    if parts.scheme or parts.netloc:
        fail(f"README picture {src!r} is not in the repository (no outside requests)")
    path = (ROOT / parts.path).resolve()
    if ROOT not in path.parents or not path.is_file():
        fail(f"README picture {src!r} is not a file in the repository")
    assets[path.name] = path
    return f"assets/{quote(path.name)}"


# --- the demo player ------------------------------------------------------------


def subset_font(data, used):
    """The same font file (format: tools/make_term_font.py) with fewer glyphs.

    `used` has pairs (code point, bold). A bold character without a bold glyph
    is drawn with the regular one, as glyph() in main/render.c does.
    """
    if data[:8] != b"T5FN0001":
        fail("main/fonts: not a font file of the known format")
    w, h, nreg, nbold = struct.unpack_from("<4H", data, 8)
    cps = struct.unpack_from(f"<{nreg + nbold}H", data, 16)
    size = w * ((h + 1) // 2)
    bold = [i for i in range(nreg, nreg + nbold) if (cps[i], True) in used]
    drawn_bold = {cps[i] for i in bold}
    wanted = {cp for cp, is_bold in used if not (is_bold and cp in drawn_bold)} | {0xFFFD}
    regular = [i for i in range(nreg) if cps[i] in wanted]
    keep, glyphs = regular + bold, 16 + 2 * len(cps)
    return (data[:8] + struct.pack("<4H", w, h, len(regular), len(bold))
            + struct.pack(f"<{len(keep)}H", *(cps[i] for i in keep))
            + b"".join(data[glyphs + i * size : glyphs + (i + 1) * size] for i in keep))


def player_files():
    """player.js, the recordings, and for each size the glyphs that they use."""
    script = (HERE / "player.js").read_text()
    shutil.copy(HERE / "player.js", OUT / "player.js")
    (OUT / "casts").mkdir()
    (OUT / "fonts").mkdir()
    for text in STATUS:
        if f"'{text}'" not in script:
            fail(f"player.js doesn't write {text!r} in the status bar: change STATUS too")
    status = {(ord(c), False) for c in "".join(STATUS)}
    used = {}
    for path in sorted((HERE / "casts").glob("*.json")):
        cast = json.loads(path.read_text())
        chars = used.setdefault(cast["font"], set(status))
        for _, _, runs in cast["frames"]:
            for _, _, text, _, _, attrs in runs:
                chars |= {(ord(c), bool(attrs & 1)) for c in text}
        shutil.copy(path, OUT / "casts" / path.name)
    for size, chars in used.items():
        if not re.fullmatch(r"\d+x\d+", size):
            fail(f"site/casts: unknown font {size!r}")
        data = subset_font((ROOT / "main" / "fonts" / f"term{size}.bin").read_bytes(), chars)
        # Deflated here: GitHub Pages doesn't compress .bin files by itself.
        (OUT / "fonts" / f"term{size}.bin").write_bytes(zlib.compress(data, 9))


# --- the page -------------------------------------------------------------------


def main():
    """Reads site.toml, the template and the README, and writes the whole site into _site/."""
    cfg = tomllib.loads((HERE / "site.toml").read_text())
    for key in ("name", "tagline", "repo_url"):
        if not isinstance(cfg.get(key), str):
            fail(f"site.toml needs a text value for {key!r}")
    repo_url = cfg["repo_url"].strip().rstrip("/")
    if repo_url and not re.fullmatch(r"https?://[^\s\"'<>]+", repo_url):
        fail("repo_url must be empty or start with https://")

    page = (HERE / "index.html").read_text()
    md = MarkdownIt("commonmark", {"html": False}).enable("table")
    sources = {"readme": ROOT / "README.md", "demo": HERE / "demo" / "transcript.md"}
    texts = {kind: md.parse(path.read_text()) for kind, path in sources.items()}

    # Everything in the template first: the README text comes in afterwards
    # and must never be touched by these substitutions.
    page = re.sub(r"<!--\s*if repo_url\s*-->(.*?)<!--\s*end\s*-->",
                  lambda m: m.group(1) if repo_url else "", page, flags=re.S)
    values = {"name": cfg["name"], "tagline": cfg["tagline"], "repo_url": repo_url}

    def fill(m):
        if m.group(1) not in values:
            fail(f"index.html: unknown placeholder {m.group(0)}")
        return html.escape(values[m.group(1)], quote=True)

    page = re.sub(r"\{\{\s*(\w+)\s*\}\}", fill, page)

    def repo_anchor(m):
        url = repo_link(m.group(1), "", repo_url)
        return f'<a href="{html.escape(url, quote=True)}">{m.group(2)}</a>' if url else m.group(2)

    page = re.sub(r'<a href="repo:([^"#]+)">(.*?)</a>', repo_anchor, page)
    if "repo:" in page:
        fail("index.html: a repo: link is not of the form <a href=\"repo:path\">text</a>")

    # Pass 1: choose the parts and give their headings ids, so that pass 2
    # knows which "#links" stay on the page.
    ids = set(re.findall(r'\bid="([^"]+)"', page))
    marker = re.compile(r"<!--\s*(readme|demo):\s*(.*?)\s*-->")
    parts = {}
    for m in marker.finditer(page):
        kind, spec = m.groups()
        name, _, opt = (s.strip() for s in spec.partition("|"))
        base = 2
        if opt:
            mo = re.fullmatch(r"base=([1-6])", opt)
            if not mo:
                fail(f"marker {spec!r}: unknown option {opt!r}")
            base = int(mo.group(1))
        if name == "@intro-list":
            src, toks = intro_list(texts[kind])
        else:
            src, toks = find_section(texts[kind], name, sources[kind].name)
        toks = copy.deepcopy(toks)
        shift_headings(toks, src + 1, base + 1, ids)
        parts[kind, spec] = toks

    # Pass 2: links, pictures, HTML.
    assets = {}
    for toks in parts.values():
        fix_inline(toks, ids, repo_url, assets)
    page = marker.sub(lambda m: md.renderer.render(parts[m.groups()], md.options, {}), page)
    # Long lines scroll sideways: only what has the focus can be scrolled by keyboard.
    page = page.replace("<pre>", '<pre tabindex="0">')

    # Write only below _site/ in the repository.
    if OUT.exists():
        shutil.rmtree(OUT)
    (OUT / "assets").mkdir(parents=True)
    (OUT / "index.html").write_text(page)
    shutil.copy(HERE / "style.css", OUT / "style.css")
    if (HERE / "assets").is_dir():
        shutil.copytree(HERE / "assets", OUT / "assets", dirs_exist_ok=True)
    assets["screen.png"] = ROOT / "docs" / "screen.png"  # the hero's still
    for name, path in assets.items():
        shutil.copy(path, OUT / "assets" / name)
    player_files()
    # The licence texts travel with the page, as plain files.
    shutil.copy(ROOT / "LICENSE", OUT / "LICENSE.txt")
    shutil.copy(ROOT / "THIRD_PARTY_NOTICES.md", OUT / "THIRD_PARTY_NOTICES.txt")
    # GitHub Pages must serve the files as they are.
    (OUT / ".nojekyll").write_text("")
    print(f"build.py: wrote {OUT} ({len(page)} bytes, {len(parts)} parts from elsewhere)")


if __name__ == "__main__":
    main()
