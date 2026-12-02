#!/usr/bin/env python3
"""
check_page.py — keep the dev server's page in one piece.

    python3 tools/check_page.py --check   # WebEdit.h's copy matches tools/WebEdit.html
    python3 tools/check_page.py --write   # paste tools/WebEdit.html into WebEdit.h
    python3 tools/check_page.py --js      # the page's script parses (needs Node)

THE TWO COPIES
The page is edited as tools/WebEdit.html, a real HTML file an editor can
highlight, and ships as the raw string WEBEDIT_PAGE in WebEdit.h, because the
firmware has no filesystem to read it from before one exists. Keeping them
equal used to be done by hand. When the two drift, the watch quietly serves
whichever one is in WebEdit.h. --write does the paste; --check is what
preflight runs.

WHY --js
The page is one script. A syntax error anywhere in it takes out the whole page:
Connect, Files, Settings, all of it. The firmware still compiles, because to
the C++ compiler it is a string. `node --check` parses without running, so it
needs no browser and touches nothing. It checks the copy in WebEdit.h, because
that is the one that ships.
"""

import argparse
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent          # Lunette/
HEADER = ROOT / "WebEdit.h"
HTML = ROOT / "tools" / "WebEdit.html"
OPEN, CLOSE = 'R"HTML(', ')HTML"'


def fail(msg):
    print(f"error: {msg}")
    sys.exit(1)


def split_header():
    """-> (before, page, after) around WEBEDIT_PAGE's raw string."""
    src = HEADER.read_text(encoding="utf-8")
    if src.count(OPEN) != 1 or src.count(CLOSE) != 1:
        fail(f"WebEdit.h must hold exactly one {OPEN} ... {CLOSE} string "
             f"(found {src.count(OPEN)} / {src.count(CLOSE)})")
    a = src.index(OPEN) + len(OPEN)
    b = src.index(CLOSE)
    return src[:a], src[a:b], src[b:]


def read_html():
    html = HTML.read_text(encoding="utf-8")
    # The raw string ends at the first )HTML" — one inside the page would cut
    # it short and the rest would be compiled as C++.
    if CLOSE in html:
        fail(f"tools/WebEdit.html contains {CLOSE}, which would end WEBEDIT_PAGE early")
    return html


def check():
    _, page, _ = split_header()
    html = read_html()
    if page == html:
        print(f"ok: WebEdit.h carries tools/WebEdit.html ({len(html)} bytes)")
        return
    a, b = page.splitlines(), html.splitlines()
    line = next((i for i, (x, y) in enumerate(zip(a, b)) if x != y), min(len(a), len(b)))
    fail(f"WebEdit.h's page differs from tools/WebEdit.html, first at line {line + 1} "
         f"of the page — run: python3 tools/check_page.py --write")


def write():
    before, page, after = split_header()
    html = read_html()
    if page == html:
        print("already in sync; nothing written")
        return
    HEADER.write_text(before + html + after, encoding="utf-8")
    print(f"pasted tools/WebEdit.html into WebEdit.h ({len(html)} bytes)")


def js():
    node = shutil.which("node")
    if not node:
        fail("node not found")
    _, page, _ = split_header()
    scripts = re.findall(r"<script>(.*?)</script>", page, flags=re.S)
    if not scripts:
        fail("no <script> in the page")
    # One file per script, so an error's line number is within its script and
    # the first line of the message says which one.
    for i, code in enumerate(scripts, 1):
        start = page[:page.index(code)].count("\n") + 1
        with tempfile.NamedTemporaryFile("w", suffix=".js", delete=False, encoding="utf-8") as f:
            f.write(code)
            path = f.name
        r = subprocess.run([node, "--check", path], capture_output=True, text=True)
        Path(path).unlink(missing_ok=True)
        if r.returncode != 0:
            # Report lines as lines of tools/WebEdit.html — the file you edit.
            # The page string starts at that file's line 1, so the offset is
            # just where this script begins in it.
            detail = re.sub(re.escape(path) + r":(\d+)",
                            lambda m: f"tools/WebEdit.html:{start + int(m.group(1)) - 1}",
                            r.stderr.strip())
            detail = "\n".join(l for l in detail.splitlines()
                                if not l.lstrip().startswith(("at ", "Node.js")))
            fail(f"the page's script does not parse:\n{detail}")
    print(f"ok: {len(scripts)} page script(s) parse")


def main():
    ap = argparse.ArgumentParser()
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--check", action="store_true")
    g.add_argument("--write", action="store_true")
    g.add_argument("--js", action="store_true")
    a = ap.parse_args()
    if a.check:
        check()
    elif a.write:
        write()
    else:
        js()


if __name__ == "__main__":
    main()
