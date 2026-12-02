#!/usr/bin/env bash
#
# build_editor.sh — rebuild EditorBundle.h, the dev server's code editor.
#
#   ./tools/build_editor.sh
#
# Needs Node 18+ and npm. Only for changing the editor: the firmware build
# compiles the committed EditorBundle.h and needs neither. Run it after
# editing tools/editor/, after bumping a version in tools/editor/package.json,
# or when preflight says the bundle or its API list is stale (a new Lua
# binding in LuaVm.h, a changed row in docs/writing-apps.md).
#
# Three steps, each of which can be run alone:
#   1. generate_editor.py api     LuaVm.h + docs -> tools/editor/src/api.json
#   2. npm ci && node build.mjs   CodeMirror + api.json -> tools/editor/dist/editor.js
#   3. generate_editor.py header  dist/editor.js -> EditorBundle.h (gzipped, budgeted)
#
# `npm ci`, not `npm install`: it installs exactly what package-lock.json says,
# so the bundle is the same on every machine. See docs/web-editor.md.
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."

python3 tools/generate_editor.py api
(
  cd tools/editor
  npm ci --no-audit --no-fund --loglevel=error
  node build.mjs
)
python3 tools/generate_editor.py header
