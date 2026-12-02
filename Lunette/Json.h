#pragma once
#include <Arduino.h>

// ---------------------------------------------------------------------------
// Json — minimal extractors for flat JSON objects.
//
// Pulled out of Ota.h once app manifests needed the same four lines. No escape
// handling, no nesting, no arrays: the only producers of the documents these
// read are our own manifest generator and app.json files that CI has already
// validated. A real parser is ~20KB of flash for what amounts to four string
// lookups.
//
// If a document ever grows structure, replace this with a real parser rather
// than extending these — the failure mode of a half-parser on nested input is
// a value that looks plausible and is wrong.
// ---------------------------------------------------------------------------
namespace Json {

  inline bool str(const String &src, const char *key, char *out, size_t cap) {
    String needle = String("\"") + key + "\"";
    int k = src.indexOf(needle);
    if (k < 0) return false;
    int c = src.indexOf(':', k + (int)needle.length());
    if (c < 0) return false;
    int q1 = src.indexOf('"', c + 1);
    if (q1 < 0) return false;
    int q2 = src.indexOf('"', q1 + 1);
    if (q2 < 0) return false;
    strlcpy(out, src.substring(q1 + 1, q2).c_str(), cap);
    return true;
  }

  // Does the array at `key` contain the string `value`? Used for app.json's
  // "needs", which until now was documented but never read — a permission
  // list nothing enforces is worse than no list at all, because it reads like
  // a guarantee.
  inline bool arrayHas(const String &src, const char *key, const char *value) {
    String needle = String("\"") + key + "\"";
    int k = src.indexOf(needle);
    if (k < 0) return false;
    int open = src.indexOf('[', k + (int)needle.length());
    if (open < 0) return false;
    int close = src.indexOf(']', open + 1);
    if (close < 0) return false;
    String body = src.substring(open + 1, close);
    return body.indexOf(String("\"") + value + "\"") >= 0;
  }

  inline bool num(const String &src, const char *key, uint32_t &out) {
    String needle = String("\"") + key + "\"";
    int k = src.indexOf(needle);
    if (k < 0) return false;
    int c = src.indexOf(':', k + (int)needle.length());
    if (c < 0) return false;
    int i = c + 1;
    while (i < (int)src.length() && isspace((int)src[i])) i++;
    int start = i;
    while (i < (int)src.length() && isdigit((int)src[i])) i++;
    if (i == start) return false;
    out = (uint32_t)src.substring(start, i).toInt();
    return true;
  }

  // ---- arrays of objects --------------------------------------------------
  // Everything above works on a flat object. A catalog is a list of them, so
  // this splits `"key": [ {...}, {...} ]` into its top-level members and hands
  // each one back for the flat lookups to work on.
  //
  // Brace-MATCHED rather than split on commas, because every entry contains
  // commas of its own; and string-aware, because a description containing a
  // brace would otherwise end the entry early. Still not a real parser: it
  // does not handle escaped quotes inside strings. Catalog text is generated
  // by our own tooling, and CI validates it with a real JSON parser before it
  // is ever published, so the device side only has to handle what already
  // parsed cleanly once.
  //
  // Returns false when there are no more entries.
  inline bool arrayNext(const String &src, const char *key, int &cursor, String &out) {
    int from = cursor;
    if (from <= 0) {
      String needle = String("\"") + key + "\"";
      int k = src.indexOf(needle);
      if (k < 0) return false;
      from = src.indexOf('[', k + (int)needle.length());
      if (from < 0) return false;
      from++;
    }

    // Find the next '{' that starts an entry.
    int i = from, depth = 0, start = -1;
    bool inStr = false;
    for (; i < (int)src.length(); i++) {
      char c = src[i];
      if (inStr) { if (c == '"') inStr = false; continue; }
      if (c == '"') { inStr = true; continue; }
      if (c == ']' && depth == 0) return false;   // end of the array
      if (c == '{') {
        if (depth == 0) start = i;
        depth++;
      } else if (c == '}') {
        depth--;
        if (depth == 0 && start >= 0) {
          out = src.substring(start, i + 1);
          cursor = i + 1;
          return true;
        }
      }
    }
    return false;
  }

  inline uint8_t arrayCount(const String &src, const char *key) {
    int cursor = 0;
    String entry;
    uint8_t n = 0;
    while (arrayNext(src, key, cursor, entry) && n < 250) n++;
    return n;
  }

} // namespace Json
