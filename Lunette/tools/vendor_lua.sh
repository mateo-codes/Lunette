#!/usr/bin/env bash
#
# vendor_lua.sh — drop Lua 5.4 into src/lua/ so the Arduino build compiles it.
#
#   ./tools/vendor_lua.sh
#
# Run once. Re-running is safe and overwrites what's there.
#
# WHY src/ SPECIFICALLY
# The Arduino IDE compiles the sketch root plus everything under src/,
# recursively. Any other subfolder is ignored by the build, so src/lua/ is the
# only place these .c files will actually get compiled from.
#
# WHAT GETS REMOVED
# lua.c and luac.c are the standalone interpreter and bytecode compiler. Each
# defines its own main(), which collides with the Arduino core's. We want the
# library, not the command-line tools.
#
# WHY LUA_32BITS
# It makes lua_Number a float and lua_Integer an int32 instead of double and
# int64. The ESP32-S3's FPU is single-precision only, so doubles are emulated
# in software — slow, and every number in the VM pays for it. Nothing a watch
# app does needs 64-bit integers or double precision, and this shrinks every
# value on the stack at the same time.
set -euo pipefail

VERSION="${LUA_VERSION:-5.4.7}"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DEST="$HERE/src/lua"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

echo "==> fetching Lua $VERSION"
curl -fL "https://www.lua.org/ftp/lua-$VERSION.tar.gz" -o "$TMP/lua.tar.gz"
tar xzf "$TMP/lua.tar.gz" -C "$TMP"

SRC="$TMP/lua-$VERSION/src"
[ -d "$SRC" ] || { echo "error: unexpected archive layout at $SRC" >&2; exit 1; }

echo "==> installing into src/lua/"
rm -rf "$DEST"
mkdir -p "$DEST"
cp "$SRC"/*.c "$SRC"/*.h "$DEST/"

# The two standalone mains — see the note above.
rm -f "$DEST/lua.c" "$DEST/luac.c"

echo "==> patching luaconf.h for the ESP32-S3"
CONF="$DEST/luaconf.h"

# LUA_32BITS CANNOT BE SET FROM THE COMMAND LINE. This costs an hour if you
# don't know it, so: luaconf.h contains
#
#     #define LUA_32BITS  0        (~line 138)
#     ...
#     #if LUA_32BITS               (~line 153)
#
# an UNCONDITIONAL define, tested by VALUE rather than with defined(). So both
# -DLUA_32BITS=1 on the command line and any define prepended to this file are
# silently overwritten by line 138 before the test on line 153 ever runs. You
# get "Compiler does not support 'long long'" pointing at line 585, with no
# hint that your setting was discarded.
#
# The #error's own advice to "use option -DLUA_32BITS" is left over from Lua
# 5.3, where the test really was #if defined(LUA_32BITS). In 5.4 the supported
# way to configure this is to edit the value here, which is what we do.
#
# LUA_C89_NUMBERS (~line 149) has exactly the same shape, so it is not an
# alternative escape hatch either.
#
# -i.bak works on both BSD sed (macOS, where -i needs an argument) and GNU sed.
sed -i.bak 's/^#define LUA_32BITS[[:space:]].*/#define LUA_32BITS 1/' "$CONF"
rm -f "$CONF.bak"

# Verify rather than assume — a silent no-op here resurfaces as that same
# misleading long-long error.
if ! grep -q '^#define LUA_32BITS 1' "$CONF"; then
  echo "error: could not set LUA_32BITS in $CONF" >&2
  echo "       look for '#define LUA_32BITS' and set it to 1 by hand" >&2
  exit 1
fi
echo "    LUA_32BITS = 1 (float + int32; the S3 FPU is single-precision only)"

COUNT_C=$(ls -1 "$DEST"/*.c | wc -l | tr -d ' ')
SIZE=$(du -sh "$DEST" | cut -f1)
echo
echo "done: $COUNT_C .c files, $SIZE in src/lua/"
echo
echo "Next:"
echo "  1. Reopen the sketch in the Arduino IDE (it caches the file list)."
echo "  2. Build. First build is slow — it compiles all of Lua once."
echo "  3. Watch the serial log for the [lua] cost lines."
