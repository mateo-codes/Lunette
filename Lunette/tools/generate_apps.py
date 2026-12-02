#!/usr/bin/env python3
"""
generate_apps.py — turn apps/<id>/app.json into GeneratedApps.h

This is the seam between "a folder someone uploaded" and "a firmware image".
The build service will run exactly this script with a --only filter naming the
apps a given user picked; running it with no filter (what you do locally)
bundles everything present.

    python3 tools/generate_apps.py                     # bundle every app
    python3 tools/generate_apps.py --only snake,run    # just these two
    python3 tools/generate_apps.py --check             # validate, write nothing

WHY A GENERATOR AND NOT JUST MORE LINES IN setup()
Hand-written registration is fine while a human knows every app by name. The
build service does not: it has to register code it has never seen, chosen at
request time, without editing the sketch. The generated file is the only part
of the build that varies per user, which also means a cached build can be keyed
on the app-id set alone.

WHAT IT DELIBERATELY DOES NOT DO
No cross-app wiring. The watch face needing the launcher's index, and Settings
needing the update app's, stay hand-written in Lunette.ino, because those are
OS plumbing rather than catalog entries. Apps that need to reach another app do
it by slug at runtime through AppManager::indexOf(), which survives any bundle.
"""

import argparse
import json
import re
import sys
from pathlib import Path

# Mirrors the fields of SystemServices in App.h. An app declaring a need not on
# this list is almost always a typo, and a typo here is a null pointer at
# runtime, so it is rejected rather than ignored.
#
# NOT the same set as generate_catalog.py's KNOWN_NEEDS, and the difference is
# deliberate: that one gates LUA apps and so may only contain services LuaVm.h
# actually binds. "steps" is here because native apps get SystemServices
# directly; it is absent there because sys.steps() does not exist yet.
KNOWN_NEEDS = {"clock", "net", "bt", "ams", "settings", "battery", "imu", "steps",
               "buzzer", "alarms"}

# Must match App::id()'s contract and AppManager::validId(). NVS namespaces cap
# at 15 characters and storage() spends 4 on the "app_" prefix.
ID_RE = re.compile(r"^[a-z0-9_]{1,11}$")

REQUIRED = ("id", "name", "class", "header")

# The slot budget is READ from the sketch, not restated here. This check used
# to say "max 20 alongside the core four" long after MAX_APPS had left 24 and
# the core apps numbered six — a copy of a number is one more thing to forget.
MAX_APPS_RE = re.compile(r"static\s+const\s+uint8_t\s+MAX_APPS\s*=\s*(\d+)\s*;")
CORE_ADD_RE = re.compile(r"^\s*int8_t\s+\w+\s*=\s*apps\.add\(&", re.M)

BANNER = """// ---------------------------------------------------------------------------
// GeneratedApps.h — GENERATED FILE, DO NOT EDIT
//
// Produced by tools/generate_apps.py from apps/<id>/app.json.
// Any change here is lost the next time the generator runs; edit the app's
// app.json, or the generator itself, instead.
//
// Bundled in this build ({count}): {ids}
// ---------------------------------------------------------------------------
"""


class AppError(Exception):
    pass


def load_app(folder: Path) -> dict:
    manifest = folder / "app.json"
    try:
        meta = json.loads(manifest.read_text())
    except json.JSONDecodeError as e:
        raise AppError(f"{manifest}: invalid JSON — {e}")

    for field in REQUIRED:
        if field not in meta or not str(meta[field]).strip():
            raise AppError(f"{manifest}: missing required field '{field}'")

    app_id = meta["id"]
    if not ID_RE.match(app_id):
        raise AppError(
            f"{manifest}: id '{app_id}' must be 1-11 chars of [a-z0-9_] "
            f"(NVS namespaces cap at 15 and storage() prefixes 'app_')"
        )

    # The folder name is what a submission is identified by, so a mismatch
    # means two different answers to "which app is this".
    if folder.name != app_id:
        raise AppError(f"{manifest}: id '{app_id}' does not match folder '{folder.name}'")

    header = folder / meta["header"]
    if not header.is_file():
        raise AppError(f"{manifest}: header '{meta['header']}' not found in {folder}")

    unknown = set(meta.get("needs", [])) - KNOWN_NEEDS
    if unknown:
        raise AppError(
            f"{manifest}: unknown needs {sorted(unknown)}; "
            f"valid values are {sorted(KNOWN_NEEDS)}"
        )

    # Cross-check the declared id against what the C++ actually returns. These
    # drift the moment someone copies an app folder to start a new one, and the
    # symptom on-device is one app silently reading another's saved data.
    src = header.read_text()
    m = re.search(r'const\s+char\s*\*\s*id\s*\(\s*\)\s*const\s*override\s*\{\s*return\s*"([^"]*)"', src)
    if not m:
        raise AppError(f"{header}: no `const char *id() const override` found")
    if m.group(1) != app_id:
        raise AppError(f"{header}: id() returns '{m.group(1)}' but app.json says '{app_id}'")

    meta["_folder"] = folder
    return meta


def emit(apps: list) -> str:
    ids = ", ".join(a["id"] for a in apps) if apps else "(none)"
    out = [BANNER.format(count=len(apps), ids=ids), "#pragma once", ""]

    for a in apps:
        out.append(f'#include "apps/{a["id"]}/{a["header"]}"')
    out.append("")

    out.append("// One static instance each. Static, not heap: the watch has no allocator")
    out.append("// pressure to spare and an app that fails to construct at runtime is a")
    out.append("// failure mode with nowhere useful to report itself.")
    for a in apps:
        out.append(f'{a["class"]} gen_{a["id"]};')
    out.append("")

    out.append("// Registers every bundled app. AppManager::add() calls attach() with the")
    out.append("// SystemServices already handed to it, validates the id, and refuses")
    out.append("// duplicates — so there is nothing app-specific left to say here.")
    out.append("//")
    out.append("// Call AFTER apps.setServices() and after the core apps are added, so")
    out.append("// indices 0..n stay stable for the watch face and launcher.")
    out.append("inline void registerGeneratedApps(AppManager &apps, MenuApp &menu) {")
    if not apps:
        out.append("  (void)apps; (void)menu;   // nothing bundled in this build")
    for a in apps:
        out.append("")
        out.append(f'  // {a["name"]} — {a.get("description", "")}'.rstrip())
        out.append(f'  int8_t i_{a["id"]} = apps.add(&gen_{a["id"]});')
        if a.get("hidden"):
            out.append(f'  if (i_{a["id"]} >= 0) menu.hide(i_{a["id"]});')
        else:
            out.append(f'  (void)i_{a["id"]};')
    out.append("}")
    out.append("")
    return "\n".join(out)


def native_budget(root: Path):
    """(slots left for generated apps, how that was worked out) or (None, error)."""
    app_h = root / "App.h"
    m = MAX_APPS_RE.search(app_h.read_text()) if app_h.is_file() else None
    if not m:
        return None, f"cannot find AppManager::MAX_APPS in {app_h}"
    max_apps = int(m.group(1))
    core = sum(len(CORE_ADD_RE.findall(p.read_text()))
               for p in sorted(root.glob("*.ino")))
    if not core:
        return None, f"cannot find the core apps.add() calls in {root}/*.ino"
    return max_apps - core, f"MAX_APPS {max_apps} minus {core} core apps"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--root", default=Path(__file__).resolve().parent.parent,
                    type=Path, help="sketch folder (default: parent of tools/)")
    ap.add_argument("--only", default="",
                    help="comma-separated app ids to bundle (default: all)")
    ap.add_argument("--check", action="store_true",
                    help="validate only; do not write GeneratedApps.h")
    args = ap.parse_args()

    apps_dir = args.root / "apps"
    if not apps_dir.is_dir():
        print(f"error: no apps/ directory at {apps_dir}", file=sys.stderr)
        return 1

    wanted = [s.strip() for s in args.only.split(",") if s.strip()]

    found, errors = [], []
    for folder in sorted(p for p in apps_dir.iterdir() if p.is_dir()):
        if not (folder / "app.json").is_file():
            # A folder without a manifest is scaffolding, not an app. The
            # template lives here and is deliberately not bundled.
            continue
        try:
            found.append(load_app(folder))
        except AppError as e:
            errors.append(str(e))

    if errors:
        for e in errors:
            print(f"error: {e}", file=sys.stderr)
        return 1

    by_id = {a["id"]: a for a in found}
    if wanted:
        missing = [w for w in wanted if w not in by_id]
        if missing:
            print(f"error: requested app(s) not found: {', '.join(missing)}", file=sys.stderr)
            print(f"       available: {', '.join(sorted(by_id))}", file=sys.stderr)
            return 1
        selected = [by_id[w] for w in wanted]
    else:
        selected = found

    budget, why = native_budget(args.root)
    if budget is None:
        print(f"error: {why}", file=sys.stderr)
        return 1
    if len(selected) > budget:
        print(f"error: {len(selected)} apps selected, max {budget} ({why})",
              file=sys.stderr)
        return 1

    text = emit(selected)
    target = args.root / "GeneratedApps.h"

    if args.check:
        current = target.read_text() if target.is_file() else None
        if current != text:
            print("error: GeneratedApps.h is stale — re-run tools/generate_apps.py",
                  file=sys.stderr)
            return 1
        print(f"ok: {len(selected)} app(s) valid and GeneratedApps.h up to date")
        return 0

    target.write_text(text)
    print(f"wrote {target.relative_to(args.root)} with {len(selected)} app(s): "
          f"{', '.join(a['id'] for a in selected)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
