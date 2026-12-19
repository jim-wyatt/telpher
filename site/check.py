#!/usr/bin/env python3
"""Checks the built site (_site/ or the folder given): exits 1 and says what is wrong.

Standard library only. Run `uv run site/build.py` first.

What it checks, and why:
  - everything the page loads is a file of the site: no requests to other
    servers, so a visitor is not tracked and nothing can change under us;
  - a Content-Security-Policy, and no inline scripts, styles or event
    handlers, which that policy would block anyway;
  - every link and #anchor has a target, headings don't skip a level, every
    picture has alt text (for screen readers);
  - no IPv4 address or e-mail-like text (user@host) that the README doesn't
    already show: a recording or a template must not give away a real one;
  - the whole site stays under MAX_BYTES.
"""

import re
import sys
from html.parser import HTMLParser
from pathlib import Path
from urllib.parse import unquote, urlsplit

ROOT = Path(__file__).resolve().parent.parent
MAX_BYTES = 400 * 1024  # everything except files in a photos/ folder
SUBRESOURCE_RELS = {"stylesheet", "icon", "shortcut", "preload", "modulepreload",
                    "prefetch", "manifest", "apple-touch-icon", "mask-icon"}
# Mail text we accept without looking: the README's own forms.
EXAMPLE_LOCALS = {"user", "me", "demo"}

problems = []


def bad(where, msg):
    problems.append(f"{where}: {msg}")


def is_absolute(url):
    """Anything that is not a plain relative path: scheme, //host, or /root."""
    u = url.strip()
    p = urlsplit(u)
    return bool(p.scheme or p.netloc or u.startswith(("/", "\\")))


class Page(HTMLParser):
    """One HTML file: collects its ids, links, loaded files and text, and reports what is wrong in its tags."""

    def __init__(self, name):
        super().__init__(convert_charrefs=True)
        self.name = name
        self.ids = []
        self.links = []  # (attribute, url) that must resolve locally
        self.subresources = []
        self.csp = False
        self.lang = None
        self.last_heading = 0
        self.in_script = self.in_style = False
        self.text = []

    def err(self, msg):
        bad(f"{self.name}:{self.getpos()[0]}", msg)

    def handle_starttag(self, tag, attrs):
        a = {k: (v if v is not None else "") for k, v in attrs}
        if "id" in a:
            self.ids.append(a["id"])
        if "style" in a:
            self.err(f"inline style attribute on <{tag}>")
        for k in a:
            if k.startswith("on"):
                self.err(f"inline event handler {k} on <{tag}>")
        if tag == "html":
            self.lang = a.get("lang", "").strip()
        elif tag == "meta":
            if a.get("http-equiv", "").lower() == "content-security-policy" and a.get("content", "").strip():
                self.csp = True
        elif tag == "img":
            if "alt" not in a:
                self.err("<img> without alt")
        elif tag in ("h1", "h2", "h3", "h4", "h5", "h6"):
            n = int(tag[1])
            if n > self.last_heading + 1:
                self.err(f"heading <{tag}> follows h{self.last_heading}: levels skip")
            self.last_heading = n
        if tag == "style":
            self.err("<style> element")
            self.in_style = True
        if tag == "script":
            self.in_script = True
        if tag == "a" and "href" in a:
            self.links.append(("href", a["href"]))
        if tag == "link" and "href" in a:
            rels = set(a.get("rel", "").lower().split())
            if rels != {"canonical"}:
                self.subresources.append((f"<link rel={a.get('rel', '')}> href", a["href"]))
        for k in ("src", "poster", "data"):
            if k in a and tag in ("img", "script", "source", "video", "audio", "iframe",
                                  "embed", "track", "input", "object"):
                self.subresources.append((f"<{tag}> {k}", a[k]))
        if "srcset" in a:
            for item in a["srcset"].split(","):
                if item.strip():
                    self.subresources.append((f"<{tag}> srcset", item.split()[0]))

    def handle_endtag(self, tag):
        if tag == "script":
            self.in_script = False
        if tag == "style":
            self.in_style = False

    def handle_data(self, data):
        if self.in_script and data.strip():
            self.err("<script> with a body (inline script)")
        elif not self.in_style:
            self.text.append(data)


def css_refs(css):
    """The URLs a style sheet loads (url(...) and @import), comments left out."""
    css = re.sub(r"/\*.*?\*/", "", css, flags=re.S)
    for m in re.finditer(r"url\(\s*(['\"]?)(.*?)\1\s*\)", css, flags=re.I | re.S):
        yield m.group(2)
    for m in re.finditer(r"@import\s+(?:url\(\s*)?(['\"])(.*?)\1", css, flags=re.I):
        yield m.group(2)


def resolve(base_file, url, site):
    """The file a local URL points to, or None if it leaves the site."""
    p = urlsplit(url)
    path = unquote(p.path)
    target = (base_file.parent / path).resolve() if path else base_file
    try:
        target.relative_to(site)
    except ValueError:
        return None
    if target.is_dir():
        target = target / "index.html"
    return target


def allowed_from_readme():
    """The IPv4 addresses and e-mail-like texts the README has: the page may show those."""
    try:
        text = (ROOT / "README.md").read_text()
    except OSError:
        return set(), set()
    ips = set(re.findall(r"(?<![\d.])\d{1,3}(?:\.\d{1,3}){3}(?![\d.])", text))
    mails = set(re.findall(r"[\w.+-]+@[\w.-]+", text))
    return ips, mails


def privacy(name, text, ok_ips, ok_mails):
    """Reports addresses and e-mail-like texts in the page's text that the README doesn't have."""
    for ip in re.findall(r"(?<![\d.])\d{1,3}(?:\.\d{1,3}){3}(?![\d.])", text):
        if ip in ok_ips:
            continue
        octets = [int(o) for o in ip.split(".")]
        if all(o <= 255 for o in octets):
            bad(name, f"IPv4 address {ip} that the README does not contain")
    for m in re.findall(r"[\w.+-]+@[\w.-]*\w", text):
        local = m.split("@")[0]
        if m in ok_mails or local in EXAMPLE_LOCALS:
            continue
        bad(name, f"e-mail-like text {m!r}")


def main():
    site = Path(sys.argv[1] if len(sys.argv) > 1 else ROOT / "_site").resolve()
    if not (site / "index.html").is_file():
        sys.exit(f"check.py: {site}/index.html not found; run `uv run site/build.py` first")
    ok_ips, ok_mails = allowed_from_readme()
    pages = {}
    for f in sorted(site.rglob("*.html")):
        rel = f.relative_to(site).as_posix()
        raw = f.read_text(errors="replace")
        pg = Page(rel)
        pg.feed(raw)
        pg.close()
        pages[f.resolve()] = pg
        dup = {i for i in pg.ids if pg.ids.count(i) > 1}
        for i in sorted(dup):
            bad(rel, f"id {i!r} is used more than once")
        if not pg.lang:
            bad(rel, "<html> has no lang")
        if not pg.csp:
            bad(rel, "Content-Security-Policy meta tag is missing")
        if re.search(r"\{\{|\}\}", raw):
            bad(rel, "unfilled {{...}} placeholder")
        for m in re.finditer(r"<!--\s*((?:readme|demo):|if\s|end\s*-->)|repo:", raw):
            bad(rel, f"leftover template marker {m.group(0)!r}")
        privacy(rel, "".join(pg.text) + " " + " ".join(u for _, u in pg.links), ok_ips, ok_mails)

    for f, pg in pages.items():
        rel = pg.name
        for what, url in pg.subresources:
            if is_absolute(url):
                bad(rel, f"{what} {url!r} is absolute or from another host")
            else:
                t = resolve(f, url, site)
                if t is None or not t.is_file():
                    bad(rel, f"{what} {url!r} has no target file")
        for _, url in pg.links:
            p = urlsplit(url)
            if p.scheme or p.netloc:
                continue  # a link out of the page, not something it loads
            if url.startswith("#") or not p.path:
                frag = unquote(p.fragment)
                if not frag or frag not in pg.ids:
                    bad(rel, f"in-page link {url!r} has no target id")
                continue
            t = resolve(f, url, site)
            if t is None or not t.exists():
                bad(rel, f"link {url!r} has no target file")
            elif p.fragment and t.resolve() in pages and unquote(p.fragment) not in pages[t.resolve()].ids:
                bad(rel, f"link {url!r}: no such id in {t.name}")

    total = 0
    for f in sorted(site.rglob("*")):
        if not f.is_file():
            continue
        rel = f.relative_to(site).as_posix()
        if "photos" not in f.relative_to(site).parts[:-1]:
            total += f.stat().st_size
        if f.suffix == ".css":
            css = f.read_text(errors="replace")
            for url in css_refs(css):
                if url.startswith("#"):
                    continue
                if is_absolute(url):
                    bad(rel, f"CSS reference {url!r} is absolute or from another host")
                else:
                    t = resolve(f, url, site)
                    if t is None or not t.is_file():
                        bad(rel, f"CSS reference {url!r} has no target file")
            if re.search(r"\{\{|\}\}", css):
                bad(rel, "unfilled {{...}} in CSS")
    if total > MAX_BYTES:
        bad("size", f"{total} bytes without photos/, limit {MAX_BYTES}")

    if problems:
        print("check.py: the page has problems:", file=sys.stderr)
        for p in problems:
            print(f"  {p}", file=sys.stderr)
        sys.exit(1)
    print(f"check.py: ok ({len(pages)} page(s), {total} bytes without photos/)")


if __name__ == "__main__":
    main()
