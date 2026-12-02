#!/usr/bin/env python3
"""
generate_editor.py — the dev server's code editor, built into the firmware.

    python3 tools/generate_editor.py api       # LuaVm.h + docs -> tools/editor/src/api.json
    python3 tools/generate_editor.py header    # tools/editor/dist/editor.js -> EditorBundle.h
    python3 tools/generate_editor.py --check   # fail if either is stale (preflight)

Normally you run neither by hand: tools/build_editor.sh runs `api`, bundles
CodeMirror with esbuild, then runs `header`. See docs/web-editor.md.

WHY TWO STEPS
The bundle needs Node; the firmware build must not. So EditorBundle.h is
committed, like SeededApps.h, and the Arduino IDE compiles it without knowing
Node exists. The price is that the header can go stale, which is what --check
is for: the header records a hash of every INPUT (the editor source, the
lockfile, api.json), and --check recomputes it. It cannot rebuild the bundle —
that needs Node — but it can say that one is due, and name the script.

WHERE THE AUTOCOMPLETE LIST COMES FROM
LuaVm.h is the authority on what exists: every luaL_Reg table, the global it
lands in, and the `grants & G_X` gate around it. docs/writing-apps.md supplies
the human part — the signature and a one-line description — matched by name.
A binding with no doc row still completes (bare name); a doc row with no
binding is reported, because that is a doc describing a function the watch
does not have.
"""

import argparse
import gzip
import hashlib
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent          # Lunette/
LUAVM = ROOT / "LuaVm.h"
DOCS = ROOT / "docs" / "writing-apps.md"
EDITOR = ROOT / "tools" / "editor"
API_JSON = EDITOR / "src" / "api.json"
BUNDLE_JS = EDITOR / "dist" / "editor.js"
HEADER = ROOT / "EditorBundle.h"

# Everything that shapes the bundle. A change to any of these means the
# committed header no longer matches what build_editor.sh would produce.
INPUTS = [EDITOR / "src" / "main.js", EDITOR / "build.mjs", EDITOR / "package.json",
          EDITOR / "package-lock.json", API_JSON]

# Phase 3's hard budget. Past this the generator refuses, rather than letting
# the firmware creep towards the 3 MB slot one dependency bump at a time.
BUDGET = 256 * 1024

GRANTS = {"G_ALARM": "alarm", "G_SOUND": "sound", "G_MEDIA": "media", "G_NOTIFY": "notify",
          "G_CLOCK": "clock", "G_BATTERY": "battery", "G_IMU": "imu", "G_NET": "net",
          "G_STEPS": "steps"}

# The standard library the sandbox opens (LuaVm::openSafeLibs: base, table,
# string, math). Lua 5.4 names; the stripped base functions are removed below
# using the strip[] list parsed from LuaVm.h, so the two cannot disagree.
STD = {
    "": ["assert", "error", "getmetatable", "ipairs", "next", "pairs", "pcall",
         "rawequal", "rawget", "rawlen", "rawset", "select", "setmetatable",
         "tonumber", "tostring", "type", "xpcall", "load", "dofile", "loadfile",
         "require", "collectgarbage"],
    "string": ["byte", "char", "find", "format", "gmatch", "gsub", "len", "lower",
               "match", "pack", "packsize", "rep", "reverse", "sub", "unpack", "upper"],
    "table": ["concat", "insert", "move", "pack", "remove", "sort", "unpack"],
    "math": ["abs", "ceil", "cos", "deg", "exp", "floor", "fmod", "log", "max",
             "min", "modf", "rad", "random", "randomseed", "sin", "sqrt", "tan",
             "tointeger", "type", "ult", "atan", "asin", "acos"],
}
STD_CONST = {"math": ["pi", "huge", "maxinteger", "mininteger"]}


def fail(msg):
    print(f"error: {msg}")
    sys.exit(1)


# ---- LuaVm.h ---------------------------------------------------------------

def strip_comments(src):
    src = re.sub(r"/\*.*?\*/", "", src, flags=re.S)
    return re.sub(r"//[^\n]*", "", src)


def parse_bindings(src):
    """-> (members: {table: {name: needs}}, globals: {name: kind}, stripped)"""
    code = strip_comments(src)
    body = code[code.index("void installBindings("):]
    body = body[:body.index("void pushConst(")]

    members, globals_ = {}, {}
    open_tables = []      # newlib'd tables not yet stored anywhere: [(fields, needs)]

    # Walk the statements that matter, in order.
    tok = re.compile(
        r"static const luaL_Reg (?P<reg>\w+)\[\]\s*=\s*\{(?P<regbody>.*?)\};"
        r"|luaL_newlib\(_lua,\s*(?P<newlib>\w+)\)"
        r"|lua_createtable\(_lua[^)]*\)(?P<ctab>)"
        r"|pushConst\(\"(?P<const>\w+)\""
        r"|lua_pushcfunction\(_lua,\s*\w+\)(?P<cfn>)"
        r"|lua_setglobal\(_lua,\s*\"(?P<glob>\w+)\"\)"
        r"|lua_setfield\(_lua,\s*-2,\s*\"(?P<field>\w+)\"\)"
        r"|if\s*\(\(grants\s*&\s*(?P<gate>G_\w+)\)", re.S)

    regs, gate, pending_fn = {}, None, False
    for m in tok.finditer(body):
        if m.group("reg"):
            regs[m.group("reg")] = re.findall(r"\{\"(\w+)\",\s*\w+\}", m.group("regbody"))
        elif m.group("gate"):
            gate = GRANTS.get(m.group("gate"), m.group("gate").lower())
        elif m.group("newlib"):
            name = m.group("newlib")
            if name not in regs:
                fail(f"LuaVm.h: luaL_newlib({name}) before its luaL_Reg table")
            open_tables.append(({f: ("function", None) for f in regs[name]}, gate))
            gate = None
        elif m.group("ctab") is not None:
            open_tables.append(({}, None))
        elif m.group("const"):
            if not open_tables:
                fail("LuaVm.h: pushConst outside a table")
            open_tables[-1][0][m.group("const")] = ("constant", None)
        elif m.group("cfn") is not None:
            pending_fn = True
        elif m.group("field"):
            fields, needs = open_tables.pop()
            parent = open_tables[-1][0]
            parent[m.group("field")] = ("table", needs)
            members.setdefault("__pending__", []).append((m.group("field"), fields, needs))
        elif m.group("glob"):
            g = m.group("glob")
            if pending_fn:
                globals_[g] = ("function", None)
                pending_fn = False
                continue
            fields, needs = open_tables.pop()
            globals_[g] = ("table", needs)
            members[g] = fields
            # Sub-tables stored into this one with setfield (sys.alarm, ...).
            for sub, sfields, sneeds in members.pop("__pending__", []):
                members[f"{g}.{sub}"] = sfields

    if open_tables:
        fail("LuaVm.h: a table was built but never stored — the parser is out of date")

    m = re.search(r"static const char \*strip\[\]\s*=\s*\{(.*?)\};", code, re.S)
    stripped = re.findall(r"\"(\w+)\"", m.group(1)) if m else []
    return members, globals_, stripped


# ---- docs/writing-apps.md --------------------------------------------------

def parse_docs(text):
    """-> {dotted.name: [(signature, description, needs)]} from the API tables."""
    out = {}
    for line in text.splitlines():
        if not line.startswith("| `"):
            continue
        cells = [c.strip() for c in line.strip().strip("|").split("|")]
        first = re.findall(r"`([^`]+)`", cells[0])
        for sig in first:
            m = re.match(r"([A-Za-z_][\w.]*)", sig)
            if not m:
                continue
            name = m.group(1)
            rest = [c for c in cells[1:] if c]
            needs = None
            # The sys table has a Needs column: `clock`, or an em dash.
            if len(rest) >= 2 and re.fullmatch(r"`\w+`|—|-", rest[0]):
                needs = rest[0].strip("`") if rest[0].startswith("`") else None
                rest = rest[1:]
            desc = re.sub(r"`([^`]*)`", r"\1", rest[0]) if rest else ""
            desc = re.sub(r"\*\*([^*]*)\*\*", r"\1", desc)
            desc = re.sub(r"\[([^\]]*)\]\([^)]*\)", r"\1", desc)
            out.setdefault(name, []).append((sig if "(" in sig or "{" in sig else "", desc, needs))
    return out


# ---- api.json --------------------------------------------------------------

def build_api():
    members, globals_, stripped = parse_bindings(LUAVM.read_text(encoding="utf-8"))
    docs = parse_docs(DOCS.read_text(encoding="utf-8"))
    used, notes = set(), []

    def entry(full, kind, needs):
        e = {"kind": kind}
        rows = docs.get(full)
        if rows:
            used.add(full)
            sigs = [r[0] for r in rows if r[0]]
            if sigs:
                e["sig"] = " / ".join(dict.fromkeys(sigs))
            descs = [r[1] for r in rows if r[1]]
            if descs:
                e["info"] = descs[0]
            needs = needs or next((r[2] for r in rows if r[2]), None)
        if needs:
            e["needs"] = needs
        return e

    api = {"globals": {}, "members": {}, "callbacks": {}}
    for g, (kind, needs) in sorted(globals_.items()):
        api["globals"][g] = entry(g, kind, needs)
    for tbl, fields in sorted(members.items()):
        tneeds = globals_.get(tbl, (None, None))[1]
        if "." in tbl:                      # sys.alarm: its gate sits on the parent's field
            head, sub = tbl.split(".", 1)
            tneeds = members.get(head, {}).get(sub, (None, None))[1]
        api["members"][tbl] = {f: entry(f"{tbl}.{f}", k, n or tneeds)
                               for f, (k, n) in sorted(fields.items())}

    # The standard library, minus what the sandbox strips.
    for f in STD[""]:
        if f not in stripped:
            api["globals"].setdefault(f, {"kind": "function", "std": True})
    for lib in ("string", "table", "math"):
        api["globals"].setdefault(lib, {"kind": "table", "std": True})
        api["members"][lib] = {f: {"kind": "function", "std": True} for f in STD[lib]}
        for c in STD_CONST.get(lib, []):
            api["members"][lib][c] = {"kind": "constant", "std": True}

    # Lifecycle callbacks: the rows of the lifecycle table.
    for name in ("on_enter", "update", "render", "on_event", "on_exit"):
        rows = docs.get(name)
        if rows:
            used.add(name)
            api["callbacks"][name] = {"sig": rows[0][0], "info": rows[0][1]}

    # Doc rows naming a binding that does not exist. Fields of tables that are
    # not bindings (list specs, app.json keys) are not dotted API names, so only
    # names under a real global count.
    for name in docs:
        head = name.split(".")[0]
        if name in used or head not in api["globals"] or "." not in name:
            continue
        parent, leaf = name.rsplit(".", 1)
        if parent in api["members"] and leaf not in api["members"][parent]:
            notes.append(f"docs/writing-apps.md documents {name}, which LuaVm.h does not bind")
    return api, notes


def api_text(api):
    return json.dumps(api, indent=1, sort_keys=True, ensure_ascii=False) + "\n"


# ---- EditorBundle.h --------------------------------------------------------

def inputs_hash():
    h = hashlib.sha256()
    for p in INPUTS:
        if not p.is_file():
            fail(f"{p.relative_to(ROOT)} is missing")
        h.update(p.relative_to(ROOT).as_posix().encode() + b"\0")
        h.update(p.read_bytes().replace(b"\r\n", b"\n") + b"\0")
    return h.hexdigest()[:16]


def header_text(gz, ihash):
    ghash = hashlib.sha256(gz).hexdigest()[:12]
    lines = [
        "// ---------------------------------------------------------------------------",
        "// EditorBundle.h — GENERATED FILE, DO NOT EDIT",
        "//",
        "// The dev server's code editor: CodeMirror 6 plus the Lunette autocomplete",
        "// list, minified and gzipped. Produced by tools/build_editor.sh from",
        "// tools/editor/; served as GET /editor.js by WebEdit.h. Only compiled when",
        "// WEB_EDIT and WEB_EDITOR are both 1. See docs/web-editor.md.",
        "//",
        "// CodeMirror is MIT-licensed; its notices are inside the bundle and listed",
        "// in THIRD-PARTY-NOTICES.md.",
        "//",
        f"// {len(gz)} bytes gzipped (budget {BUDGET}).",
        f"// inputs {ihash}",
        "// ---------------------------------------------------------------------------",
        "#pragma once",
        "#include <stdint.h>",
        "#include <stddef.h>",
        "",
        "namespace EditorBundle {",
        "",
        "// Changes whenever the bytes do. The page asks for /editor.js?v=<this>, so a",
        "// browser caches it forever and still fetches the new one after an update.",
        f"static const char VERSION[] = \"{ghash}\";",
        f"static const size_t GZ_LEN = {len(gz)};",
        "",
        "static const uint8_t GZ[] PROGMEM = {",
    ]
    for i in range(0, len(gz), 20):
        lines.append("  " + ",".join(f"0x{b:02x}" for b in gz[i:i + 20]) + ",")
    lines += ["};", "", "} // namespace EditorBundle", ""]
    return "\n".join(lines)


def header_inputs(text):
    m = re.search(r"^// inputs ([0-9a-f]+)$", text, re.M)
    return m.group(1) if m else None


def make_gz():
    if not BUNDLE_JS.is_file():
        fail(f"{BUNDLE_JS.relative_to(ROOT)} not found — run tools/build_editor.sh")
    # mtime=0 and no filename: the same bundle always gzips to the same bytes,
    # so an unchanged editor never shows up as a changed header.
    gz = gzip.compress(BUNDLE_JS.read_bytes(), compresslevel=9, mtime=0)
    if len(gz) > BUDGET:
        fail(f"editor bundle is {len(gz)} bytes gzipped, over the {BUDGET}-byte budget. "
             "Drop an extension from tools/editor/src/main.js, or raise BUDGET here "
             "on purpose — it is firmware space on every watch.")
    return gz


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("what", nargs="?", choices=["api", "header"])
    ap.add_argument("--check", action="store_true")
    a = ap.parse_args()

    if a.check:
        api, notes = build_api()
        if not API_JSON.is_file() or API_JSON.read_text(encoding="utf-8") != api_text(api):
            fail("tools/editor/src/api.json is stale (LuaVm.h or docs/writing-apps.md "
                 "changed) — run tools/build_editor.sh")
        if not HEADER.is_file():
            fail("EditorBundle.h missing — run tools/build_editor.sh")
        want, got = inputs_hash(), header_inputs(HEADER.read_text(encoding="utf-8"))
        if want != got:
            fail("EditorBundle.h is older than tools/editor/ — run tools/build_editor.sh")
        size = re.search(r"GZ_LEN = (\d+)", HEADER.read_text(encoding="utf-8"))
        n = int(size.group(1)) if size else 0
        for note in notes:
            print(f"note: {note}")
        print(f"ok: editor bundle current, {n} bytes gzipped of {BUDGET} budget")
        return

    if a.what == "api":
        api, notes = build_api()
        API_JSON.parent.mkdir(parents=True, exist_ok=True)
        API_JSON.write_text(api_text(api), encoding="utf-8")
        for note in notes:
            print(f"note: {note}")
        n = sum(len(v) for v in api["members"].values()) + len(api["globals"])
        print(f"wrote {API_JSON.relative_to(ROOT)} ({n} names)")
    elif a.what == "header":
        gz = make_gz()
        HEADER.write_text(header_text(gz, inputs_hash()), encoding="utf-8")
        print(f"wrote {HEADER.name}: {len(gz)} bytes gzipped "
              f"({BUNDLE_JS.stat().st_size} raw), budget {BUDGET}")
    else:
        ap.print_help()


if __name__ == "__main__":
    main()
