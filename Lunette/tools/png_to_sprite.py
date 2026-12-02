#!/usr/bin/env python3
"""
png_to_sprite.py — convert PNG art into sprites for gfx.sprite()

    python3 tools/png_to_sprite.py player_walk1.png player_walk2.png -o frames.lua
    python3 tools/png_to_sprite.py icon.png --name pet_happy
    python3 tools/png_to_sprite.py bg1.png bg2.png --raw -o lua/myapp/assets/

TWO OUTPUT MODES, for two different size problems

  DEFAULT (base64 Lua snippet) — paste into main.lua, decode with
  sprite.decode(). Simplest thing that works, and right for icon-scale art:
  the sprite ships in the one file the app already ships.

  --raw (.spr sidecar file) — writes a binary file destined for an app's
  assets/ folder, loaded on the watch with sprite.load(). Use this when art
  is large or numerous. A base64 literal costs SOURCE TEXT, charged against
  STORE_MAX_SCRIPT: a full-screen 240x280 frame is 134,400 raw bytes and
  ~179KB once base64'd, so a handful of frames exhausts the script cap long
  before the app comes near its runtime memory cap. A .spr file has no base64
  expansion and does not count against main.lua at all.

  Neither mode replaces the other. See docs/writing-apps.md.

THE .spr FORMAT (--raw)
  0..3   magic "SPR1"
  4..5   width  (uint16, little-endian)
  6..7   height (uint16, little-endian)
  8..    width * height * 2 bytes of RGB565, exactly as the base64 mode packs
         them (row-major, little-endian)

  The dimensions are IN THE FILE on purpose. Without a header, w and h would
  live as hand-typed numbers in main.lua, free to drift from the art they
  describe — and gfx.sprite's length check catches a short buffer loudly but
  passes 240x280 typed where 280x240 was meant, drawing garbage. Eight bytes
  removes the failure the length check cannot see.

WHY THIS EXISTS
Lua source on the watch has to be text ("t" mode only — see LuaVm.h), so raw
RGB565 pixel bytes cannot go into main.lua directly. This tool does the same
job for sprites that generate_catalog.py does for app metadata: it is the one
place that produces the artifact from source material, so what ships is a
fact about the input PNGs rather than something typed and drifted by hand.

WHAT IT DOES
  1. Loads each PNG, quantizes to RGB565 (the panel's native format).
  2. Any source pixel with alpha < 128 becomes the reserved chroma-key color
     (0xF81F, pure magenta) so gfx.sprite()'s default transparency just works.
     A source pixel that already IS 0xF81F is nudged by one bit — silently
     remapping someone's actual magenta is worse than a barely-visible color
     shift, and worth knowing about rather than debugging blind.
  3. Packs each pixel LITTLE-ENDIAN (low byte first) — not big-endian/network
     order, which would be the more obvious default. gfx.sprite() hands this
     buffer straight to Arduino_GFX::draw16bitRGBBitmap[WithTranColor], which
     reads it as `uint16_t *bitmap` and indexes it directly rather than
     assembling bytes itself, so the on-disk order has to already match the
     CPU's native word order (little-endian on the ESP32 this firmware
     targets). Get this backwards and every sprite's red/blue channels swap
     and the transparent chroma-key stops matching, which in practice reads
     as "the sprite doesn't appear at all."
  4. Encodes the row-major RGB565 bytes as base64 (~1.33x expansion — see the
     STORE_MAX_SCRIPT comment in Config.h for why base64 over raw bytes).
  5. Emits a Lua snippet: local tables with the base64 string, w, and h,
     ready to paste into main.lua and pass through sprite.decode().

WHAT IT VALIDATES
Every frame against SPRITE_MAX_BYTES (raw, pre-base64) so an oversized sprite
is refused here — on your machine, with a clear message — instead of failing
on the watch as a mysterious OOM or a STORE_MAX_SCRIPT rejection at publish
time. Mirrors how generate_catalog.py refuses an oversized main.lua rather
than letting the device find out over the air.
"""

import argparse
import base64
import re
import sys
from pathlib import Path

try:
    from PIL import Image
except ImportError:
    sys.exit("error: Pillow is required — pip install Pillow")

# Reserved chroma-key. Matches LuaVmDetail::SPRITE_TRANSPARENT in LuaVm.h.
# Not in Theme's palette (Theme.h) and unlikely to appear in real art.
TRANSPARENT_RGB565 = 0xF81F

# Below this alpha, a source pixel becomes the chroma-key rather than being
# blended — RGB565 has no alpha channel, so partial transparency cannot be
# represented; this is a hard cut, not a fade.
ALPHA_CUTOFF = 128

# Per-sprite ceiling on RAW (pre-base64, pre-decode) bytes. Deliberately well
# under the 2MB ScriptApp::MEM_CAP heap (AppScript.h) so a sprite sheet still
# leaves room for everything else a script allocates — see the sizing
# discussion for the tamagotchi/animation/game cases this tool exists for.
# Override with --max-bytes for a one-off larger asset.
SPRITE_MAX_BYTES = 140000 #8192

# --raw mode's ceiling instead. Mirrors ASSET_MAX_BYTES in Config.h (1MB since
# 2026-09-16, was 192KB), minus the
# 8-byte header, so what this tool accepts is exactly what sprite.load will:
# a file refused on the watch is a bad trip through publishing, whereas a file
# refused here is a message on your own machine with the PNG still in hand.
ASSET_MAX_BYTES = 1024 * 1024
SPR_HEADER_BYTES = 8
RAW_MAX_BYTES = ASSET_MAX_BYTES - SPR_HEADER_BYTES

# Mirrors APP_ASSETS_MAX_BYTES in Config.h — the ceiling on an app's WHOLE
# assets folder, which this tool can only warn about since it sees one export
# at a time. generate_seed.py enforces it.
APP_ASSETS_MAX_BYTES = 4 * 1024 * 1024

SPR_MAGIC = b"SPR1"

# Mirrors ASSET_NAME_MAX in Config.h. The name is the whole filename including
# ".spr", which is what leaves 11 characters for the sprite itself.
ASSET_NAME_MAX = 15
ASSET_NAME_RE = re.compile(r"^[a-z0-9][a-z0-9_.-]*$")

ID_RE = re.compile(r"^[a-z_][a-z0-9_]*$")


def rgb565(r: int, g: int, b: int) -> int:
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)


def convert(path: Path, max_bytes: int) -> dict:
    img = Image.open(path).convert("RGBA")
    w, h = img.size
    if w <= 0 or h <= 0:
        raise SystemExit(f"error: {path}: {w}x{h} — width and height must be positive")
    # The .spr header stores each as a uint16, and sprite.load reads them back
    # as one. The byte budget below is the ceiling that actually bites long
    # before this one does; this exists so an absurd input fails by name
    # rather than by silently wrapping a dimension.
    if w > 0xFFFF or h > 0xFFFF:
        raise SystemExit(f"error: {path}: {w}x{h} — dimensions must fit in a uint16")

    raw = bytearray(w * h * 2)
    nudged = 0
    idx = 0
    for py in range(h):
        for px in range(w):
            r, g, b, a = img.getpixel((px, py))
            if a < ALPHA_CUTOFF:
                packed = TRANSPARENT_RGB565
            else:
                packed = rgb565(r, g, b)
                if packed == TRANSPARENT_RGB565:
                    packed ^= 0x0001   # nudge one bit off the reserved key
                    nudged += 1
            # Little-endian: low byte first. gfx.sprite() hands this buffer to
            # Arduino_GFX::draw16bitRGBBitmap[WithTranColor], which reads it
            # as `uint16_t *bitmap` and indexes it directly rather than
            # assembling bytes -- so the on-disk order has to already match
            # the CPU's native word order (little-endian on ESP32), not the
            # more "obvious" big-endian/network-byte-order choice.
            raw[idx]     = packed & 0xFF
            raw[idx + 1] = (packed >> 8) & 0xFF
            idx += 2

    if len(raw) > max_bytes:
        raise SystemExit(
            f"error: {path}: {len(raw)} raw bytes ({w}x{h}) exceeds the "
            f"{max_bytes}-byte sprite budget — shrink the image, cut colors, "
            f"or pass --max-bytes to override for this run"
        )

    if nudged:
        print(f"warning: {path}: {nudged} opaque pixel(s) collided with the "
              f"reserved chroma-key and were shifted by one bit", file=sys.stderr)

    # The raw bytes are what both modes are built from; base64 is computed in
    # emit() rather than here so --raw does not pay to encode ~180KB of text it
    # is about to throw away.
    return {
        "path": path,
        "w": w,
        "h": h,
        "raw_bytes": len(raw),
        "raw": bytes(raw),
    }


def lua_name(path: Path, override) -> str:
    stem = override or path.stem
    name = re.sub(r"[^a-z0-9_]", "_", stem.lower())
    if not ID_RE.match(name):
        name = "_" + name
    return name


# Wrap width for base64 output, in characters per line. 76 matches the
# traditional MIME wrap (RFC 2045) — not load-bearing here, just a familiar
# width that keeps lines well clear of any editor's soft-wrap point.
B64_WRAP = 76


def wrap_b64(b64: str) -> str:
    return "\n".join(b64[i:i + B64_WRAP] for i in range(0, len(b64), B64_WRAP))


def emit(frames: list, names: list) -> str:
    lines = [
        "-- Generated by tools/png_to_sprite.py — do not edit by hand.",
        "-- Decode once (e.g. in on_enter), reuse the result every render().",
        "",
    ]
    total_raw = 0
    b64s = []
    for frame, name in zip(frames, names):
        total_raw += frame["raw_bytes"]
        frame = dict(frame, b64=base64.b64encode(frame["raw"]).decode("ascii"))
        b64s.append(frame["b64"])
        lines.append(f"local {name}_w, {name}_h = {frame['w']}, {frame['h']}")
        # Long-bracket string ([[ ]]), not a quoted "...", so the base64 can
        # be wrapped across multiple lines instead of one line that scrolls
        # off-screen. Safe here specifically because the base64 alphabet
        # (A-Za-z0-9+/=) never contains ']', so it can't accidentally close
        # the bracket early — that would NOT be true of arbitrary text.
        # Lua discards a single newline immediately after the opening [[, so
        # the wrapped content starts clean on its own line with no leading
        # blank line in the decoded string.
        lines.append(f"local {name}_b64 = [[")
        lines.append(wrap_b64(frame["b64"]))
        lines.append("]]")
        lines.append(f"local {name} = sprite.decode({name}_b64)")
        lines.append("")

    lines.append(f"-- {len(frames)} frame(s), {total_raw} raw bytes "
                 f"({sum(len(b) for b in b64s)} base64 bytes in this file)")
    return "\n".join(lines) + "\n"


def spr_bytes(frame: dict) -> bytes:
    """Pack one frame as a .spr file: SPR1 magic, uint16 w, uint16 h, pixels.

    Little-endian throughout, matching both the pixel packing above and the
    ESP32's native word order — see the note in convert().
    """
    return (SPR_MAGIC
            + frame["w"].to_bytes(2, "little")
            + frame["h"].to_bytes(2, "little")
            + frame["raw"])


def asset_filename(name: str) -> str:
    """`name` -> `name.spr`, validated against what sprite.load will accept.

    Checked here rather than left to the watch because the failure on-device is
    a nil return inside someone else's app — the message would be true and
    useless. The rules mirror Config.h's ASSET_NAME_MAX and the character set
    in LuaVmDetail::assetNameOk.
    """
    filename = f"{name}.spr"
    if len(filename) > ASSET_NAME_MAX:
        raise SystemExit(
            f"error: '{filename}' is {len(filename)} chars — an asset filename is "
            f"capped at {ASSET_NAME_MAX} including '.spr', so the name itself has "
            f"{ASSET_NAME_MAX - 4} to work with. Pass a shorter --name."
        )
    if not ASSET_NAME_RE.match(filename):
        raise SystemExit(
            f"error: '{filename}' — asset filenames may use a-z 0-9 . _ - only, "
            f"and must not start with a dot"
        )
    return filename


def write_raw(frames: list, names: list, out_dir: Path) -> None:
    out_dir.mkdir(parents=True, exist_ok=True)
    total = 0
    for frame, name in zip(frames, names):
        blob = spr_bytes(frame)
        target = out_dir / asset_filename(name)
        target.write_bytes(blob)
        total += len(blob)
        print(f"  {target.name:<16} {frame['w']}x{frame['h']:<5} {len(blob):>7} B")

    print(f"wrote {len(frames)} .spr file(s) to {out_dir} — {total} bytes total")

    # Advisory, not fatal: this tool sees only the files it was asked to make,
    # not whatever else already lives in assets/. generate_seed.py enforces the
    # real per-app total at build time, when the whole folder is visible.
    if total > APP_ASSETS_MAX_BYTES:
        print(f"warning: these files alone total {total} bytes, over the "
              f"{APP_ASSETS_MAX_BYTES}-byte per-app assets budget — the build "
              f"will refuse this app", file=sys.stderr)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("images", nargs="+", type=Path, help="one or more PNG frames")
    ap.add_argument("-o", "--out", type=Path,
                    help="base64 mode: write to this FILE instead of stdout. "
                         "--raw mode: write .spr files into this DIRECTORY "
                         "(default: the current directory)")
    ap.add_argument("--name", help="base Lua identifier / .spr filename (default: "
                                   "derived from filename); multiple frames get "
                                   "_1, _2, ... suffixes")
    ap.add_argument("--raw", action="store_true",
                    help="write .spr sidecar files for an app's assets/ folder "
                         "(loaded with sprite.load) instead of a base64 Lua snippet")
    ap.add_argument("--max-bytes", type=int, default=None,
                    help=f"per-frame raw byte ceiling (default {SPRITE_MAX_BYTES} "
                         f"for base64 mode, {RAW_MAX_BYTES} for --raw)")
    args = ap.parse_args()

    # The two modes have different ceilings because they hit different limits:
    # base64 art is charged against the SCRIPT cap, a .spr file against
    # ASSET_MAX_BYTES. Defaulting per mode means neither number has to be
    # remembered or passed by hand in the common case.
    max_bytes = args.max_bytes
    if max_bytes is None:
        max_bytes = RAW_MAX_BYTES if args.raw else SPRITE_MAX_BYTES

    frames = [convert(p, max_bytes) for p in args.images]

    if args.name and len(frames) > 1:
        names = [f"{args.name}_{i+1}" for i in range(len(frames))]
    elif args.name:
        names = [args.name]
    else:
        names = [lua_name(p, None) for p in args.images]

    if args.raw:
        write_raw(frames, names, args.out or Path("."))
        return 0

    text = emit(frames, names)

    if args.out:
        args.out.write_text(text)
        total = sum(f["raw_bytes"] for f in frames)
        print(f"wrote {args.out} — {len(frames)} frame(s), {total} raw bytes total")
    else:
        print(text, end="")

    return 0


if __name__ == "__main__":
    sys.exit(main())
