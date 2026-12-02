#!/usr/bin/env python3
"""Verify every Ns::symbol used in the tree is actually declared in Ns's header.

WHY THIS EXISTS
---------------
The host tests (test_list, test_files, test_webpaths) compile the LEAF modules
— UiGeom.h, FilesFormat.h, WebPaths.h — and prove their logic. Nothing compiles
their CALLERS, because those pull in Arduino, WiFi and LittleFS. So a call site
naming the wrong namespace is invisible to every check here and surfaces only
in the Arduino build.

That is not hypothetical: `WebEdit.h` called `WebPaths::childPath`, which lives
in `FilesFormat` (the Files app) and never existed in `WebPaths`. Three green
host tests, 201 passing cases, and the error appeared at the first compile.

This is a grep, not a compiler. It catches the wrong-namespace and typo'd-symbol
class of mistake, which is the one the tests structurally cannot see.
"""
import re, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# Only namespaces whose entire surface is declared in one self-contained
# header. Adding one whose symbols come from several files, or from a macro,
# would produce noise — and a check that cries wolf gets ignored.
NAMESPACES = {
    "WebPaths":    "WebPaths.h",
    "FilesFormat": "apps/files/FilesFormat.h",
    "Vfs":         "Vfs.h",
    "ScriptApps":  "AppScript.h",
    "AppStore":    "AppStore.h",
    "AlarmSchedule": "AlarmSchedule.h",
    "SoundPattern":  "SoundPattern.h",
    "DevLog":        "DevLog.h",
    "EditorBundle":  "EditorBundle.h",
}

SKIP = ("src/lua", "build", "tools", ".git")


def strip(code: str) -> str:
    """Comments and string literals — a symbol named in prose is not a call."""
    code = re.sub(r'R"HTML\(.*?\)HTML"', "", code, flags=re.S)
    code = re.sub(r"/\*.*?\*/", "", code, flags=re.S)
    code = re.sub(r"//[^\n]*", "", code)
    code = re.sub(r'"(?:[^"\\]|\\.)*"', '""', code)
    return code


def declares(header: str, sym: str) -> bool:
    return bool(
        re.search(r"\b" + re.escape(sym) + r"\b\s*[({=\[]", header)
        or re.search(r"\b(?:enum class|struct|class|using)\s+" + re.escape(sym) + r"\b", header)
        or re.search(r"\b" + re.escape(sym) + r"\s*;", header)
    )


def main() -> int:
    decls = {}
    for ns, rel in NAMESPACES.items():
        path = ROOT / rel
        if not path.is_file():
            print(f"error: {rel} not found for namespace {ns}")
            return 1
        decls[ns] = strip(path.read_text(encoding="utf-8", errors="replace"))

    sources = [
        p for p in list(ROOT.rglob("*.h")) + list(ROOT.rglob("*.ino"))
        if not any(s in p.as_posix() for s in SKIP)
    ]

    bad, checked = [], 0
    for src in sources:
        body = strip(src.read_text(encoding="utf-8", errors="replace"))
        for ns, header in decls.items():
            for sym in sorted(set(re.findall(ns + r"::(\w+)", body))):
                checked += 1
                if not declares(header, sym):
                    bad.append(f"{src.relative_to(ROOT)}: {ns}::{sym} "
                               f"is not declared in {NAMESPACES[ns]}")

    for line in bad:
        print(f"  {line}")
    if bad:
        print(f"{len(bad)} undeclared reference(s)")
        return 1
    print(f"ok: {checked} references across {len(NAMESPACES)} namespaces resolve")
    return 0


if __name__ == "__main__":
    sys.exit(main())
