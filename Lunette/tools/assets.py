#!/usr/bin/env python3
"""
assets.py — the rules for an app's assets/ folder, in one place.

Imported by generate_seed.py (apps baked into the firmware) and
generate_catalog.py (apps published to the store). Both enforce identical
rules, and the only way to guarantee that is for there to be one copy of them.

These mirror Config.h. If you change a number there, change it here — the
values are asserted against each other by tools/preflight.sh, so a drift is
caught at publish time rather than by an app that validates on your machine and
is refused by the watch.

WHY THE DEVICE CHECKS AGAIN ANYWAY
An app installed from the store never passed through either generator on the
watch's side of the wire. The generators keep you from publishing something
broken; Catalog.h and sprite.load keep the watch from trusting it. Same layered
reasoning as validId() in AppStore.h.
"""

import hashlib
import re
from pathlib import Path

# ---- mirrors of Config.h ---------------------------------------------------
ASSET_MAX_BYTES = 1024 * 1024           # ASSET_MAX_BYTES      — one file
APP_ASSETS_MAX_BYTES = 4 * 1024 * 1024  # APP_ASSETS_MAX_BYTES — one app's folder
ASSET_NAME_MAX = 15                 # ASSET_NAME_MAX       — incl. extension
STORE_MAX_ASSETS = 32               # STORE_MAX_ASSETS     — files per app

# Flat names only: sprite.load rejects anything containing '/', so a
# subdirectory could never be read on the watch. Leading dots are out because
# "." and ".." would otherwise be expressible.
NAME_RE = re.compile(r"^[a-z0-9][a-z0-9_.-]*$")


class AssetError(Exception):
    pass


def scan(folder: Path, *, max_count: int = STORE_MAX_ASSETS) -> list:
    """Validated contents of folder/assets/, or [] when there is no such folder.

    Returns dicts of {name, data, size, sha256}. Callers that only need
    metadata can ignore `data`; it is read once here so that the digest and the
    size describe the same bytes, rather than two separate stat/read pairs that
    could straddle an edit.
    """
    assets_dir = folder / "assets"
    if not assets_dir.is_dir():
        return []

    out, total = [], 0
    for path in sorted(assets_dir.iterdir()):
        if path.is_dir():
            raise AssetError(
                f"{path}: assets/ is flat — sprite.load rejects any name containing "
                f"'/', so a subdirectory could never be read on the watch")
        if path.name.startswith("."):
            continue                      # .DS_Store and friends are not assets

        if len(path.name) > ASSET_NAME_MAX:
            raise AssetError(f"{path}: filename is {len(path.name)} chars, "
                             f"max {ASSET_NAME_MAX} (ASSET_NAME_MAX in Config.h)")
        if not NAME_RE.match(path.name):
            raise AssetError(f"{path}: filename may use a-z 0-9 . _ - only, "
                             f"and must not start with a dot")

        blob = path.read_bytes()
        if not blob:
            raise AssetError(f"{path}: empty file")
        if len(blob) > ASSET_MAX_BYTES:
            raise AssetError(f"{path}: {len(blob)} bytes exceeds ASSET_MAX_BYTES "
                             f"({ASSET_MAX_BYTES})")
        total += len(blob)
        out.append({
            "name": path.name,
            "data": blob,
            "size": len(blob),
            "sha256": hashlib.sha256(blob).hexdigest(),
        })

    if len(out) > max_count:
        raise AssetError(f"{assets_dir}: {len(out)} files, max {max_count}. The "
                         f"device holds the list in a fixed array; a longer one "
                         f"would be silently truncated, so it is refused here.")
    if total > APP_ASSETS_MAX_BYTES:
        raise AssetError(f"{assets_dir}: {total} bytes total exceeds "
                         f"APP_ASSETS_MAX_BYTES ({APP_ASSETS_MAX_BYTES})")

    return out


def manifest(assets: list) -> list:
    """The catalog form: metadata only, no payload."""
    return [{"name": a["name"], "size": a["size"], "sha256": a["sha256"]}
            for a in assets]
