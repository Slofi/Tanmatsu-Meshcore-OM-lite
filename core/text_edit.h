// SPDX-License-Identifier: MIT
// S526 rG (2): ONE cursor-aware text model for every field in the app.
//
// Each field keeps its own bytes and capacity; this header owns the part that must not be re-invented once
// per page: where the cursor is, what one Left/Right moves over, and which bytes Backspace/Delete remove. The
// cursor is a BYTE INDEX that is always a UTF-8 code-point boundary, so a Slovenian "č" is stepped over and
// deleted as one character, never split into two invalid bytes.
//
// The callers still own their per-field rules (password bytes, name characters, the chat's mention mode, the
// maximum length). insert() refuses the WHOLE insertion when it would cross max_len, which keeps the old
// "the buffer stops at N" behaviour while the cursor is in the middle.
#pragma once

#include <stddef.h>
#include <string.h>

namespace om {
namespace text {

struct Edit {
  char*  buf = nullptr;
  size_t cap = 0;      // includes the NUL
  size_t len = 0;      // bytes before the NUL
  size_t cursor = 0;   // byte index, 0..len, always on a code-point boundary

  void reset() {
    len = 0;
    cursor = 0;
    if (buf != nullptr && cap > 0) buf[0] = '\0';
  }
  // Start from an existing, already NUL-terminated string with the caret at its end.
  void set(const char* s) {
    if (buf == nullptr || cap == 0) return;
    size_t n = 0;
    while (s != nullptr && s[n] != '\0' && n + 1 < cap) ++n;
    if (n > 0) memcpy(buf, s, n);
    buf[n] = '\0';
    len = n;
    cursor = n;   // callers pass whole, valid strings (a stored name or setting)
  }
};

// The byte offset one code point to the LEFT of `at` (0 stays 0).
inline size_t prevCodepoint(const char* buf, size_t at) {
  if (buf == nullptr || at == 0) return 0;
  size_t i = at - 1;
  while (i > 0 && ((unsigned char)buf[i] & 0xC0) == 0x80) --i;
  return i;
}

// The byte offset one code point to the RIGHT of `at` (len stays len). A truncated/invalid lead byte moves
// one byte so the caller can never spin.
inline size_t nextCodepoint(const char* buf, size_t at, size_t len) {
  if (buf == nullptr || at >= len) return len;
  const unsigned char c = (unsigned char)buf[at];
  size_t step = 1;
  if ((c & 0xE0) == 0xC0) step = 2;
  else if ((c & 0xF0) == 0xE0) step = 3;
  else if ((c & 0xF8) == 0xF0) step = 4;
  if (at + step > len) return at + 1;
  for (size_t k = 1; k < step; ++k)
    if (((unsigned char)buf[at + k] & 0xC0) != 0x80) return at + 1;
  return at + step;
}

// Insert `n` bytes at the cursor. False when the field has no room for the WHOLE insertion (its old length
// limit), in which case nothing changes. On success the cursor sits after the inserted text.
inline bool insert(Edit& e, const char* bytes, size_t n, size_t max_len) {
  if (e.buf == nullptr || bytes == nullptr || n == 0) return false;
  if (e.cursor > e.len || e.len + n >= e.cap || e.len + n > max_len) return false;
  memmove(e.buf + e.cursor + n, e.buf + e.cursor, e.len - e.cursor + 1);
  memcpy(e.buf + e.cursor, bytes, n);
  e.len += n;
  e.cursor += n;
  return true;
}

inline bool insertChar(Edit& e, char c, size_t max_len) { return insert(e, &c, 1, max_len); }

// S556 C-B1: insert one typed key the way the chat composer and Nodes search already do — the BSP hands the
// whole UTF-8 sequence in args_keyboard.utf8 (Alt_R+e -> "é") and only the base key in ascii; when utf8 is
// empty the plain ASCII key is inserted. The whole sequence is refused when the field cannot hold it.
inline bool insertTyped(Edit& e, const char* utf8, char ascii, size_t max_len) {
  if (utf8 != nullptr && utf8[0] != '\0') return insert(e, utf8, strlen(utf8), max_len);
  return insertChar(e, ascii, max_len);
}

inline bool backspace(Edit& e) {
  if (e.buf == nullptr || e.cursor == 0) return false;
  const size_t from = prevCodepoint(e.buf, e.cursor);
  if (from >= e.cursor) return false;
  const size_t n = e.cursor - from;
  memmove(e.buf + from, e.buf + e.cursor, e.len - e.cursor + 1);
  e.len -= n;
  e.cursor = from;
  return true;
}

inline bool deleteRight(Edit& e) {
  if (e.buf == nullptr || e.cursor >= e.len) return false;
  const size_t to = nextCodepoint(e.buf, e.cursor, e.len);
  if (to <= e.cursor) return false;
  const size_t n = to - e.cursor;
  memmove(e.buf + e.cursor, e.buf + e.cursor + n, e.len - e.cursor - n + 1);
  e.len -= n;
  return true;
}

// Left/Right move over ONE code point; at the ends they stay put. No `bool` return: a move at an edge is a
// successful no-op, and the caller may still want to repaint.
inline void left(Edit& e) {
  if (e.buf != nullptr && e.cursor > 0) e.cursor = prevCodepoint(e.buf, e.cursor);
}

inline void right(Edit& e) {
  if (e.buf != nullptr && e.cursor < e.len) e.cursor = nextCodepoint(e.buf, e.cursor, e.len);
}

inline void home(Edit& e) { e.cursor = 0; }
inline void end(Edit& e) { e.cursor = e.len; }

}  // namespace text
}  // namespace om
