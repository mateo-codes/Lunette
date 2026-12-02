#!/usr/bin/env bash
#
# preflight.sh — run every check before you publish.
#
#   ./tools/preflight.sh
#
# This is the same set of checks CI runs, minus the compile. Run it before
# pushing an OTA update or a catalog change and you will not be debugging a
# size mismatch on the watch ten minutes later.
#
# It does not modify anything. Every failure tells you which generator to
# re-run.
set -uo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")/.."

RED=$'\033[31m'; GREEN=$'\033[32m'; DIM=$'\033[2m'; OFF=$'\033[0m'
fails=0

check() {
  local label="$1"; shift
  local out
  if out=$("$@" 2>&1); then
    printf "  %s✓%s %-34s %s%s%s\n" "$GREEN" "$OFF" "$label" "$DIM" "${out##*$'\n'}" "$OFF"
  else
    printf "  %s✗%s %-34s\n" "$RED" "$OFF" "$label"
    echo "$out" | sed 's/^/      /'
    fails=$((fails + 1))
  fi
}

echo
echo "Preflight"
echo "---------"

# Vendored Lua comes first, because without it NOTHING COMPILES and every check
# below still passes — they read metadata, not source. A green preflight ending
# in "safe to publish" on a tree that cannot build is the one lie this script
# must not tell.
#
# src/lua/ is gitignored (upstream source with a fixed version, reproduced by
# tools/vendor_lua.sh rather than committed), so a FRESH CLONE never has it. The
# compiler's complaint — "src/lua/lua.h: No such file or directory" — names the
# file and not the script that produces it.
#
# The second and third checks are the two failures vendor_lua.sh's own comments
# exist to warn about, both of which report somewhere other than the cause:
#   - LUA_32BITS unset  -> "Compiler does not support 'long long'" at luaconf.h:585
#   - lua.c / luac.c left in place -> duplicate main(), a link error naming neither
# vendor_lua.sh gets all three right; a hand-copied src/lua/ is what gets them
# wrong, and that is what this catches.
if [ ! -f src/lua/lua.h ]; then
  printf "  %s✗%s %-34s %s\n" "$RED" "$OFF" "vendored lua" "not vendored yet"
  echo "      ./tools/vendor_lua.sh"
  echo
  echo "  ${RED}src/lua/ is missing, so the firmware cannot compile.${OFF}"
  echo "  It is gitignored on purpose — a fresh clone always needs this once."
  echo "  Reopen the sketch in the Arduino IDE afterwards; it caches the file list."
  echo
  exit 1
fi
if ! grep -q '^#define LUA_32BITS 1' src/lua/luaconf.h 2>/dev/null; then
  printf "  %s✗%s %-34s %s\n" "$RED" "$OFF" "vendored lua" "LUA_32BITS not set"
  echo "      ./tools/vendor_lua.sh        # re-vendor; it patches luaconf.h"
  echo
  echo "  ${RED}src/lua/luaconf.h still has LUA_32BITS 0.${OFF}"
  echo "  The S3's FPU is single-precision, and the build fails with"
  echo "  \"Compiler does not support 'long long'\" pointing at luaconf.h — a"
  echo "  message that says nothing about this setting. See tools/vendor_lua.sh."
  echo
  exit 1
fi
if [ -f src/lua/lua.c ] || [ -f src/lua/luac.c ]; then
  printf "  %s✗%s %-34s %s\n" "$RED" "$OFF" "vendored lua" "standalone mains present"
  echo "      rm -f src/lua/lua.c src/lua/luac.c"
  echo
  echo "  ${RED}lua.c and luac.c each define main(), which collides with the${OFF}"
  echo "  ${RED}Arduino core's.${OFF} We want the library, not the command-line tools."
  echo
  exit 1
fi
lua_part() { sed -n "s/^#define $1[[:space:]]*\"\\(.*\\)\".*/\\1/p" src/lua/lua.h | head -1; }
LUA_REL="$(lua_part LUA_VERSION_MAJOR).$(lua_part LUA_VERSION_MINOR).$(lua_part LUA_VERSION_RELEASE)"
[ "$LUA_REL" = ".." ] && LUA_REL="unknown version"
LUA_C=$(ls -1 src/lua/*.c 2>/dev/null | wc -l | tr -d ' ')
printf "  %s✓%s %-34s %s%s, %s .c files, LUA_32BITS=1%s\n" \
       "$GREEN" "$OFF" "vendored lua" "$DIM" "${LUA_REL:-unknown}" "$LUA_C" "$OFF"

# Bootstrap first: the two generated security headers are not in the repo,
# because only you can produce them (your key, and a certificate read from the
# live host). Without them nothing compiles, and every check below would fail
# for a reason that points somewhere else entirely.
missing=0
if grep -q "^#error" Signing.h 2>/dev/null || [ ! -f Signing.h ]; then
  printf "  %s✗%s %-34s %s\n" "$RED" "$OFF" "signing keys" "missing"
  echo "      git checkout Signing.h              # it is COMMITTED - this is the usual fix"
  echo ""
  echo "      Running your own fleet instead? That is a different thing, and it"
  echo "      also means changing OTA_MANIFEST_URL and STORE_CATALOG_URL:"
  echo "      python3 tools/signing.py keygen     # once, then BACK IT UP"
  echo "      python3 tools/signing.py pubkey"
  echo "      see README and docs/two-key-signing.md"
  missing=1
fi
if grep -q "^#error" Certs.h 2>/dev/null || [ ! -f Certs.h ]; then
  printf "  %s✗%s %-34s %s\n" "$RED" "$OFF" "pinned CA certificate" "missing"
  echo "      git checkout Certs.h                # it is COMMITTED - this is the usual fix"
  echo "      python3 tools/fetch_ca.py           # only if you host the files yourself"
  missing=1
fi
if [ "$missing" -eq 1 ]; then
  echo
  echo "  ${RED}A generated security header is missing.${OFF}"
  echo "  Both are committed to this repo — they hold PUBLIC material, and they are"
  echo "  what lets a watch you built verify what this project publishes. Restoring"
  echo "  them is almost always the right fix. See docs/security.md."
  echo
  exit 1
fi

check "trusted signing keys"          python3 tools/signing.py pubkey --check
check "offline key vectors"            python3 tools/signing.py verify-vectors
check "pinned CA still valid"         python3 tools/fetch_ca.py --check
check "native app registry"  python3 tools/generate_apps.py --check
check "seeded lua apps"      python3 tools/generate_seed.py --check
check "editor bundle"        python3 tools/generate_editor.py --check
check "store catalog"        python3 tools/generate_catalog.py --check
check "ota manifest"         python3 tools/generate_manifest.py --validate
check "namespace references" python3 tools/check_namespaces.py
check "dev server page synced" python3 tools/check_page.py --check

# The only checks here that compile anything.
#
# UiGeom.h, AlarmSchedule.h, SoundPattern.h and apps/files/FilesFormat.h are all
# deliberately Arduino-free so
# their arithmetic can be built and exercised on this machine instead of on the
# watch — see the header comment in each. A failure is a real bug in that code,
# not a generator that needs re-running, so it does not belong in the hint list
# at the bottom of this script.
hosttest() {
  local label="$1" src="$2" out bin
  if ! command -v c++ >/dev/null 2>&1; then
    printf "  %s-%s %-34s %sno host c++ compiler%s\n" \
           "$DIM" "$OFF" "$label" "$DIM" "$OFF"
    return
  fi
  bin=$(mktemp -t hosttest.XXXXXX)
  if out=$(c++ -std=c++17 -Wall -Wextra -o "$bin" "$src" 2>&1) && out=$("$bin" 2>&1); then
    printf "  %s✓%s %-34s %s%s%s\n" "$GREEN" "$OFF" "$label" "$DIM" "${out##*$'\n'}" "$OFF"
  else
    printf "  %s✗%s %-34s\n" "$RED" "$OFF" "$label"
    echo "$out" | sed 's/^/      /'
    fails=$((fails + 1))
  fi
  rm -f "$bin"
}

hosttest "list geometry"   tools/test_list.cpp
hosttest "files formatting" tools/test_files.cpp
hosttest "web paths"       tools/test_webpaths.cpp
hosttest "alarm schedule"  tools/test_alarms.cpp
hosttest "sound patterns"  tools/test_sound.cpp
hosttest "hotspot creds"   tools/test_apcreds.cpp
hosttest "web settings"    tools/test_websettings.cpp
hosttest "dev console log" tools/test_devlog.cpp
hosttest "ancs parsing"    tools/test_ancs.cpp
hosttest "notification store" tools/test_notifications.cpp

# Optional: only if Lua is installed locally. Not worth failing over, since the
# generators already refuse a script they cannot read.
if command -v luac5.4 >/dev/null 2>&1 || command -v luac >/dev/null 2>&1; then
  LUAC=$(command -v luac5.4 || command -v luac)
  bad=""
  for f in lua/*/main.lua store-apps/*/main.lua; do
    [ -e "$f" ] || continue
    "$LUAC" -p "$f" >/dev/null 2>&1 || bad="$bad $f"
  done
  if [ -z "$bad" ]; then
    printf "  %s✓%s %-34s %s%s%s\n" "$GREEN" "$OFF" "lua syntax" "$DIM" "all parse" "$OFF"
  else
    printf "  %s✗%s %-34s%s\n" "$RED" "$OFF" "lua syntax" "$bad"
    fails=$((fails + 1))
  fi
else
  printf "  %s-%s %-34s %sluac not installed (brew install lua)%s\n" \
         "$DIM" "$OFF" "lua syntax" "$DIM" "$OFF"
fi

# Optional, like luac above: only if Node is installed. The page is one script,
# so a syntax error anywhere kills the whole dev server page, while the firmware
# still compiles (to C++ it is just a string). node --check parses without
# running anything.
if command -v node >/dev/null 2>&1; then
  check "dev server page script" python3 tools/check_page.py --js
else
  printf "  %s-%s %-34s %snode not installed (brew install node)%s\n" \
         "$DIM" "$OFF" "dev server page script" "$DIM" "$OFF"
fi

echo
if [ "$fails" -eq 0 ]; then
  echo "  ${GREEN}all clear${OFF} — safe to publish"
  echo
  exit 0
fi

echo "  ${RED}${fails} problem(s)${OFF} — fix before publishing"
echo
echo "  Most failures mean a generator needs re-running:"
echo "    python3 tools/generate_apps.py"
echo "    python3 tools/generate_seed.py"
echo "    ./tools/build_editor.sh              # editor bundle (needs Node)"
echo "    python3 tools/check_page.py --write  # after editing tools/WebEdit.html"
echo "    python3 tools/generate_catalog.py"
echo "    python3 tools/generate_manifest.py --notes \"what changed\""
echo
exit 1
