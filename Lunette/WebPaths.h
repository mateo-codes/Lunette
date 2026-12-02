#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

// ---------------------------------------------------------------------------
// WebPaths — what the dev server is allowed to touch.
//
// This is the security boundary of WebEdit.h, and it is the whole of it. Every
// request path goes through check() before anything opens a file, and anything
// that is not Ok is a 400 that never reaches the filesystem.
//
// ARDUINO-FREE, for the same reason UiGeom.h and FilesFormat.h are:
// tools/test_webpaths.cpp compiles it with a host compiler and tries the
// attacks. Path traversal is not a theoretical bug here — "/apps/x/../.."
// resolving to "/" is the difference between "delete one file" and "delete
// every app", and it is exactly the kind of check that looks obviously
// correct while being wrong for one input nobody typed by hand.
//
// WHY A WHITELIST. The rules below say what a legal path IS rather than
// listing what it must not be. A blacklist has to anticipate every encoding of
// "..", every separator, every control character; a whitelist of
// [A-Za-z0-9._-] plus '/' has nothing to anticipate. Anything outside it is
// refused without needing to know why it was sent.
//
// WHY THE WHOLE FILESYSTEM NOW (2026-09-25). This used to be confined to
// /apps/, on the reasoning that it was the only tree meant to change at
// runtime. The hotspot work widened it on purpose: this is a dev kit, and
// being able to put a data file, a log or a scratch folder anywhere on the
// partition is part of what the dev server is for. The widening costs less
// than it sounds, because of what the partition holds:
//   - Only /apps/<id>/main.lua is ever EXECUTED. Writing elsewhere cannot
//     run code; writing under /apps was already allowed.
//   - Wi-Fi credentials, settings and per-app storage live in NVS, which is
//     a different partition that no path here can name.
//   - Firmware is its own partition too, and signature-gated in Ota.h.
// What is still refused: "/" and "/apps" themselves as targets (deleting
// either would take every app with it), and the ".tmp" / ".new" suffixes
// that atomic writes and Catalog.h's asset downloads use as scratch.
//
// Deleting an app FOLDER is not a file operation at all — see
// classifyDelete() below and AppStore::uninstall.
// ---------------------------------------------------------------------------
namespace WebPaths {
  static const size_t  MAX_LEN   = 128;
  // /apps/<id>/assets/<name> is 4; two more leave room for /data/<x>/<y>/...
  static const uint8_t MAX_DEPTH = 6;
  // The installed-apps tree. No longer a boundary, but still special: it is
  // what appIdOf() and classifyDelete() recognise as an app.
  static const char    ROOT[]    = "/apps/";
  static const char    APPS[]    = "/apps";
  static const char    TEMP_EXT[] = ".tmp";
  // Catalog.h downloads assets to "<name>.new" and renames on success. An
  // upload landing there mid-download would be swapped in as the asset.
  static const char    DL_EXT[]   = ".new";

  enum class Result : uint8_t {
    Ok,
    Empty,
    TooLong,
    NotAbsolute,      // must start with '/'
    BadChar,
    EmptySegment,     // "//" or a trailing slash
    DotSegment,       // "." or ".." anywhere in the path
    TooDeep,
    ReservedSuffix,   // ".tmp" / ".new" — see tempPath and DL_EXT
    ReservedPath      // "/" or "/apps" as a target
  };

  inline const char *resultText(Result r) {
    switch (r) {
      case Result::Ok:             return "ok";
      case Result::Empty:          return "empty path";
      case Result::TooLong:        return "path too long";
      case Result::NotAbsolute:    return "path must start with /";
      case Result::BadChar:        return "illegal character in path";
      case Result::EmptySegment:   return "empty path segment";
      case Result::DotSegment:     return "'.' or '..' not allowed";
      case Result::TooDeep:        return "path too deep";
      case Result::ReservedSuffix: return "'.tmp' and '.new' are reserved";
      case Result::ReservedPath:   return "'/' and '/apps' cannot be targets";
    }
    return "invalid path";
  }

  inline bool legalChar(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
  }

  inline bool endsWith(const char *p, size_t len, const char *ext, size_t extLen) {
    return len > extLen && strcmp(p + len - extLen, ext) == 0;
  }

  // The shape every path must have, target or not: absolute, whitelisted
  // characters only, no empty or dot segments, within length and depth.
  // "/" alone is well-formed (depth 0) — whether it is ALLOWED is the
  // caller's question, which is why this is separate from check().
  inline Result syntax(const char *p) {
    if (!p || !p[0]) return Result::Empty;
    const size_t len = strlen(p);
    if (len >= MAX_LEN) return Result::TooLong;
    if (p[0] != '/') return Result::NotAbsolute;
    if (len == 1) return Result::Ok;

    // Walk segments from the leading slash. Every segment must be non-empty,
    // must not be "." or "..", and must be built from legal characters only.
    uint8_t depth = 0;
    size_t  i     = 0;
    while (i < len) {
      if (p[i] != '/') return Result::BadChar;   // cannot happen on the first
      i++;                                        // pass; guards the loop
      const size_t segStart = i;
      while (i < len && p[i] != '/') {
        if (!legalChar(p[i])) return Result::BadChar;
        i++;
      }
      const size_t segLen = i - segStart;
      if (segLen == 0) return Result::EmptySegment;   // "//" or trailing "/"
      if (segLen == 1 && p[segStart] == '.') return Result::DotSegment;
      if (segLen == 2 && p[segStart] == '.' && p[segStart + 1] == '.') {
        return Result::DotSegment;
      }
      depth++;
      if (depth > MAX_DEPTH) return Result::TooDeep;
    }
    return Result::Ok;
  }

  // A legal TARGET: something to read, write, create or delete. Well-formed,
  // not "/" or "/apps", and not in a reserved scratch namespace.
  inline Result check(const char *p) {
    const Result r = syntax(p);
    if (r != Result::Ok) return r;
    if (strcmp(p, "/") == 0 || strcmp(p, APPS) == 0) return Result::ReservedPath;
    const size_t len = strlen(p);
    if (endsWith(p, len, TEMP_EXT, sizeof(TEMP_EXT) - 1) ||
        endsWith(p, len, DL_EXT, sizeof(DL_EXT) - 1)) {
      return Result::ReservedSuffix;
    }
    return Result::Ok;
  }

  inline bool ok(const char *p) { return check(p) == Result::Ok; }

  // What a delete of `p` actually means. Only meaningful for a path check()
  // accepted.
  //   AppFolder — "/apps/<id>": an installed app. Must go through
  //               AppStore::uninstall, which also clears its NVS namespace,
  //               seed state, launcher entry and alarms. A raw remove leaves
  //               orphaned settings and, for a seeded app, a folder that
  //               re-seeds itself on the next boot.
  //   AppCore   — "/apps/<id>/main.lua" or "/apps/<id>/app.json": refused.
  //               Either one gone leaves an app that is registered and
  //               cannot load. Delete the app instead.
  //   Plain     — anything else, including other files inside an app.
  // idOut receives <id> for both app kinds. An id that will not fit is
  // reported as AppCore — refused — rather than truncated into some other
  // app's name.
  enum class DeleteKind : uint8_t { Plain, AppFolder, AppCore };

  inline DeleteKind classifyDelete(const char *p, char *idOut = nullptr,
                                   size_t idSize = 0) {
    if (idOut && idSize) idOut[0] = 0;
    if (!p) return DeleteKind::Plain;
    const size_t rootLen = sizeof(ROOT) - 1;
    if (strncmp(p, ROOT, rootLen) != 0) return DeleteKind::Plain;
    const char *id = p + rootLen;
    const char *slash = strchr(id, '/');
    const size_t idLen = slash ? (size_t)(slash - id) : strlen(id);
    if (idLen == 0) return DeleteKind::Plain;
    if (idOut && idSize) {
      if (idLen >= idSize) return DeleteKind::AppCore;
      memcpy(idOut, id, idLen);
      idOut[idLen] = 0;
    }
    if (!slash) return DeleteKind::AppFolder;
    const char *rest = slash + 1;
    if (strcmp(rest, "main.lua") == 0 || strcmp(rest, "app.json") == 0) {
      return DeleteKind::AppCore;
    }
    return DeleteKind::Plain;
  }

  // "<path>.tmp" — the scratch file an atomic write goes through.
  //
  // Vfs::writeAll truncates before it writes, so a connection dropped halfway
  // through a save would otherwise leave a main.lua that does not compile and
  // an app that cannot be opened to fix it. Writing beside the target and
  // renaming means the old file survives right up until the new one is whole.
  //
  // Returns false when the result would not fit, which is the caller's cue to
  // refuse the write rather than save to a truncated name.
  inline bool tempPath(char *dst, size_t dstSize, const char *p) {
    if (!dst || dstSize == 0) return false;
    dst[0] = 0;
    if (!p) return false;
    const size_t len = strlen(p);
    const size_t ext = sizeof(TEMP_EXT) - 1;
    if (len + ext + 1 > dstSize) return false;
    memcpy(dst, p, len);
    memcpy(dst + len, TEMP_EXT, ext);
    dst[len + ext] = 0;
    return true;
  }

  // Directory listing is looser than a target: "/" and "/apps" are both
  // worth listing, and neither is a legal thing to write to or delete.
  inline bool listable(const char *p) {
    return syntax(p) == Result::Ok;
  }

} // namespace WebPaths
