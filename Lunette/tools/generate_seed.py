#!/usr/bin/env python3
"""
generate_seed.py — turn lua/<id>/ into SeededApps.h

    python3 tools/generate_seed.py            # regenerate
    python3 tools/generate_seed.py --check    # fail if stale (for CI)

WHY THIS EXISTS
Apps that ship inside the firmware have to reach the device as C string
literals, because there is no filesystem to read them from until they have been
written to one. Writing Lua directly in that form means "\\n" on every line, no
syntax highlighting, no linting, and an escaping mistake for every quote — a
tax paid on every edit forever.

So: authors write real .lua files in lua/<id>/, and this does the escaping.
Nothing downstream knows the difference.

WHAT THIS IS *NOT* FOR
Only apps bundled into the firmware — the demo and the sandbox tests. Once the
store exists, third-party apps arrive over the network and land straight on
LittleFS; they never pass through here, never appear in this repo, and never
require a rebuild. This is the bootstrap case, not the normal one.

RELATIONSHIP TO generate_apps.py
Different things, easy to confuse:
  generate_apps.py  native C++ apps in apps/<id>/  -> GeneratedApps.h  (compiled in)
  generate_seed.py  Lua apps in lua/<id>/          -> SeededApps.h     (written to the filesystem)
"""

import argparse
import json
import re
import sys
from pathlib import Path

import assets as assetlib

# Same rule as App::id() and AppManager::validId(): NVS namespaces cap at 15
# characters and storage() spends 4 of them on the "app_" prefix.
ID_RE = re.compile(r"^[a-z0-9_]{1,11}$")

REQUIRED = ("id", "name", "version", "author")

# ---- sidecar assets --------------------------------------------------------
# A seeded app may ship binary files in lua/<id>/assets/, written to
# /apps/<id>/assets/ at boot and read by sprite.load(). The per-file and
# per-app rules live in tools/assets.py, shared with generate_catalog.py.
#
# What is specific to SEEDED apps is the budget below, because seeded assets
# have a cost store assets do not.

# THERE IS NO TOTAL BUDGET ON SEEDED ASSETS, on purpose. The per-file and
# per-app limits in tools/assets.py still apply; what is deliberately absent is
# a ceiling across everything seeded.
#
# A cap was tried and removed. It would have bought very little: the cost of
# seeded assets is real but entirely visible, and it falls on the one person
# who chose to add them. What it is worth understanding, since nothing stops
# you any more:
#
#   A seeded asset is compiled INTO THE FIRMWARE as a byte array. It costs
#   ~5 bytes of generated C source per byte (so 55KB of art is ~530KB of
#   SeededApps.h and the compile time to match), space in the image itself, and
#   therefore space in BOTH 3MB OTA slots — downloaded by every watch that
#   takes the update, whether or not anyone opens that app.
#
#   A STORE asset costs none of that. It lives on the host, lands in LittleFS
#   only on watches that install the app, and can be replaced by re-uploading
#   rather than by shipping firmware.
#
# So seeding is for the bootstrap case this file exists to serve — something
# that must work on a watch that has never reached the store. Anything
# genuinely asset-heavy belongs in store-apps/. The summary printed at the end
# of a run shows the totals so the trade stays in front of you.

HEADER = """// ---------------------------------------------------------------------------
// SeededApps.h — GENERATED FILE, DO NOT EDIT
//
// Produced by tools/generate_seed.py from lua/<id>/main.lua + app.json, plus
// any binary sidecars in lua/<id>/assets/.
// Edit the .lua file and re-run the generator; anything typed here is lost.
//
// These are the apps written to LittleFS at first boot so the watch has
// something to run before a store exists. Vfs::seedApps() rewrites any whose
// content has changed, so editing a .lua and reflashing is enough — no flash
// erase needed.
//
// Bundled here ({count}): {ids}
// ---------------------------------------------------------------------------
#pragma once

namespace SeededApps {

  // One sidecar file in an app's assets/ folder. Binary, so it carries its own
  // length — unlike the Lua and JSON above, these are not C strings and may
  // legitimately contain NUL bytes (a .spr file usually does).
  struct Asset {
    const char    *name;
    const uint8_t *data;
    uint32_t       len;
  };

  struct Entry {
    const char  *id;
    const char  *json;
    const char  *lua;
    bool         test;   // only seeded when SEED_TEST_APPS is on
    const Asset *assets;
    uint8_t      assetCount;
  };
"""


class SeedError(Exception):
    pass


def c_string(text: str, indent: str = "    ") -> str:
    """One C literal per source line, so the generated file stays readable and
    a diff points at the line that actually changed."""
    if not text:
        return f'{indent}""'
    out = []
    for line in text.splitlines(keepends=True):
        esc = (line.replace("\\", "\\\\")
                   .replace('"', '\\"')
                   .replace("\t", "\\t")
                   .replace("\r", "\\r")
                   .replace("\n", "\\n"))
        out.append(f'{indent}"{esc}"')
    return "\n".join(out)


def c_bytes(blob: bytes, indent: str = "    ", per_line: int = 16) -> str:
    """A binary blob as a C initializer list.

    Not a string literal: these are arbitrary bytes, and a .spr file is full of
    NULs and characters that would need octal escapes — which cost MORE source
    per byte than "0x00," does and produce something no diff can read.
    """
    if not blob:
        return f"{indent}0"
    lines = []
    for i in range(0, len(blob), per_line):
        chunk = blob[i:i + per_line]
        lines.append(indent + "".join(f"0x{b:02x}," for b in chunk))
    return "\n".join(lines)


def load_assets(folder: Path) -> list:
    """Read lua/<id>/assets/ using the shared rules in tools/assets.py.

    Seeded and store apps must accept exactly the same set of files — an app
    should not become invalid by moving from lua/ to store-apps/ — so the rules
    live in one module rather than being written out twice and drifting.
    """
    try:
        return assetlib.scan(folder)
    except assetlib.AssetError as e:
        raise SeedError(str(e))


def load(folder: Path) -> dict:
    manifest = folder / "app.json"
    script = folder / "main.lua"

    if not manifest.is_file():
        raise SeedError(f"{folder}: no app.json")
    if not script.is_file():
        raise SeedError(f"{folder}: no main.lua")

    try:
        meta = json.loads(manifest.read_text())
    except json.JSONDecodeError as e:
        raise SeedError(f"{manifest}: invalid JSON — {e}")

    for field in REQUIRED:
        if field not in meta or not str(meta[field]).strip():
            raise SeedError(f"{manifest}: missing required field '{field}'")

    app_id = meta["id"]
    if not ID_RE.match(app_id):
        raise SeedError(
            f"{manifest}: id '{app_id}' must be 1-11 chars of [a-z0-9_] "
            f"(NVS namespaces cap at 15; storage() prefixes 'app_')")
    if folder.name != app_id:
        raise SeedError(f"{manifest}: id '{app_id}' does not match folder '{folder.name}'")

    source = script.read_text()

    # The literals below are plain C strings. Non-ASCII would need escaping
    # that varies by compiler and locale, and Lua source has no reason to
    # contain any — so refuse rather than emit something that might not build.
    try:
        source.encode("ascii")
    except UnicodeEncodeError as e:
        raise SeedError(f"{script}: non-ASCII character at byte {e.start}; keep seeded scripts ASCII")

    # The device re-reads app.json off the filesystem for the launcher label,
    # so ship exactly the fields it needs and nothing else.
    device_meta = {
        "id": app_id,
        "name": meta["name"],
        "version": meta["version"],
        "author": meta["author"],
        "description": meta.get("description", ""),
        "needs": meta.get("needs", []),
    }

    assets = load_assets(folder)

    return {
        "id": app_id,
        "lua": source,
        "json": json.dumps(device_meta, indent=2) + "\n",
        "test": bool(meta.get("test", False)),
        "bytes": len(source),
        "assets": assets,
        "asset_bytes": sum(len(a["data"]) for a in assets),
    }


def emit(apps: list) -> str:
    ids = ", ".join(a["id"] for a in apps) if apps else "(none)"
    # .replace(), not .format(): the template is C++ and is full of literal
    # braces, every one of which str.format would try to read as a field.
    parts = [HEADER.replace("{count}", str(len(apps))).replace("{ids}", ids)]

    for a in apps:
        up = a["id"].upper()
        parts.append(f'\n  static const char {up}_LUA[] =\n{c_string(a["lua"])};\n')
        parts.append(f'\n  static const char {up}_JSON[] =\n{c_string(a["json"])};\n')

        for i, asset in enumerate(a["assets"]):
            parts.append(
                f'\n  // {asset["name"]} — {len(asset["data"])} bytes\n'
                f'  static const uint8_t {up}_ASSET{i}[] = {{\n'
                f'{c_bytes(asset["data"])}\n  }};\n')

        if a["assets"]:
            parts.append(f'\n  static const Asset {up}_ASSETS[] = {{\n')
            for i, asset in enumerate(a["assets"]):
                parts.append(f'    {{ "{asset["name"]}", {up}_ASSET{i}, '
                             f'{len(asset["data"])} }},\n')
            parts.append("  };\n")

    parts.append("\n  static const Entry ENTRIES[] = {\n")
    for a in apps:
        up = a["id"].upper()
        flag = "true " if a["test"] else "false"
        assets = f"{up}_ASSETS" if a["assets"] else "nullptr"
        parts.append(f'    {{ "{a["id"]}", {up}_JSON, {up}_LUA, {flag}, '
                     f'{assets}, {len(a["assets"])} }},\n')
    if not apps:
        parts.append("    { nullptr, nullptr, nullptr, false, nullptr, 0 }\n")
    parts.append("  };\n")
    parts.append(f"\n  static const unsigned COUNT = {len(apps)};\n")
    parts.append("\n} // namespace SeededApps\n")
    return "".join(parts)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--root", default=Path(__file__).resolve().parent.parent, type=Path)
    ap.add_argument("--check", action="store_true", help="validate only; write nothing")
    args = ap.parse_args()

    lua_dir = args.root / "lua"
    if not lua_dir.is_dir():
        print(f"error: no lua/ directory at {lua_dir}", file=sys.stderr)
        return 1

    apps, errors = [], []
    for folder in sorted(p for p in lua_dir.iterdir() if p.is_dir()):
        try:
            apps.append(load(folder))
        except SeedError as e:
            errors.append(str(e))

    if errors:
        for e in errors:
            print(f"error: {e}", file=sys.stderr)
        return 1

    seeded_assets = sum(a["asset_bytes"] for a in apps)

    text = emit(apps)
    target = args.root / "SeededApps.h"

    if args.check:
        current = target.read_text() if target.is_file() else None
        if current != text:
            print("error: SeededApps.h is stale — re-run tools/generate_seed.py", file=sys.stderr)
            return 1
        print(f"ok: {len(apps)} seeded app(s) valid and SeededApps.h up to date")
        return 0

    target.write_text(text)
    total = sum(a["bytes"] for a in apps)
    print(f"wrote {target.name} with {len(apps)} app(s), {total} bytes of Lua"
          + (f" and {seeded_assets} bytes of assets:" if seeded_assets else ":"))
    for a in apps:
        tag = "  [test]" if a["test"] else ""
        extra = (f"  + {len(a['assets'])} asset(s), {a['asset_bytes']} B"
                 if a["assets"] else "")
        print(f"  {a['id']:<8} {a['bytes']:>5} B{extra}{tag}")

    # Nothing refuses a large seeded asset set, so the cost is reported
    # instead. It is charged to the firmware image, which means to every OTA
    # and to both 3MB slots — unlike a store asset, which only lands on the
    # watches that install that app.
    if seeded_assets:
        print(f"\n  {seeded_assets:,} B of assets are compiled into the firmware")
        print(f"  ({len(text):,} B of {target.name}, ~5 bytes of C per asset byte)")
        try:
            fw = json.loads((args.root / "manifest.json").read_text())["size"]
            print(f"  = {seeded_assets / fw * 100:.1f}% of the last image you built "
                  f"({fw:,} B), carried by every watch that updates.")
        except Exception:
            pass
        print("  Assets this large usually belong in store-apps/ instead — see "
              "docs/writing-apps.md.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
