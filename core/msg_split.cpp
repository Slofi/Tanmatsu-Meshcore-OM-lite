// SPDX-License-Identifier: MIT
#include "msg_split.h"

#include <stdio.h>
#include <string.h>

namespace om {
namespace mc {
namespace {

// Python str.isspace()'s set, which is what mesh_mc.py's splitter uses, plus the C ASCII controls Python also
// counts. (OM's JS uses /\s/, which differs by a few code points; the golden vectors come from the Python code,
// and those are the bytes pinned by the host test.)
bool isSpaceCp(uint32_t cp) {
    if (cp == 0x20 || (cp >= 0x09 && cp <= 0x0D)) return true;
    if (cp >= 0x1C && cp <= 0x1F) return true;
    return cp == 0x85 || cp == 0xA0 || cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200A) || cp == 0x2028 ||
           cp == 0x2029 || cp == 0x202F || cp == 0x205F || cp == 0x3000;
}

// One UTF-8 code point's byte length at `s` (at least one byte available). Invalid or truncated sequences are
// treated as single bytes, so a malformed draft can never make the walker loop or cut a valid sequence.
size_t cpLenAt(const char* s, size_t avail) {
    const unsigned char c = (unsigned char)s[0];
    if (c < 0x80) return 1;
    size_t need = 0;
    if (c >= 0xC2 && c <= 0xDF) need = 2;
    else if (c >= 0xE0 && c <= 0xEF) need = 3;
    else if (c >= 0xF0 && c <= 0xF4) need = 4;
    else return 1;
    if (need > avail) return 1;
    for (size_t i = 1; i < need; ++i) {
        if (((unsigned char)s[i] & 0xC0) != 0x80) return 1;
    }
    return need;
}

uint32_t decodeCp(const char* s, size_t len) {
    const unsigned char c = (unsigned char)s[0];
    if (len == 1) return c;
    uint32_t cp = c & (0xFFu >> (len + 1));
    for (size_t i = 1; i < len; ++i) cp = (cp << 6) | ((unsigned char)s[i] & 0x3Fu);
    return cp;
}

size_t skipSpaceForward(const char* s, size_t n, size_t at) {
    while (at < n) {
        const size_t l = cpLenAt(s + at, n - at);
        if (!isSpaceCp(decodeCp(s + at, l))) break;
        at += l;
    }
    return at;
}

size_t skipSpaceBackward(const char* s, size_t at) {
    while (at > 0) {
        // Find the START of the code point ending at `at`: at most three continuation bytes precede its lead.
        size_t start = at - 1;
        while (start > 0 && at - start < 4 && ((unsigned char)s[start] & 0xC0) == 0x80) --start;
        size_t l = at - start;
        // A malformed tail reads as one byte, so the walker still makes progress and never over-reads.
        if (cpLenAt(s + start, l) != l) {
            start = at - 1;
            l     = 1;
        }
        if (!isSpaceCp(decodeCp(s + start, l))) break;
        at = start;
    }
    return at;
}

// Append one finished part. False (and TooManyParts) once a seventh would be needed: OM's plain splitter stops
// after pushing the seventh and _mcSplitTextByBytes then refuses, so nothing is lost by refusing here.
bool appendPart(SplitResult& out, const char* s, size_t n) {
    if (out.count >= kMaxAutoSplitParts) {
        out.error = SplitError::TooManyParts;
        return false;
    }
    memcpy(out.part[out.count], s, n);
    out.part[out.count][n] = '\0';
    ++out.count;
    return true;
}

// mesh_mc.py:_mc_split_plain_text. `s` has already been trimmed on both ends; every later chunk is trimmed on
// its left as OM does (`rest.lstrip()`), and a word cut trims its right side.
SplitResult plainSplit(const char* s, size_t n, size_t limit) {
    SplitResult out;
    if (limit == 0) {
        out.error = SplitError::LimitTooSmall;
        return out;
    }
    size_t pos = 0;
    while (pos < n) {
        const size_t rest = n - pos;
        if (rest <= limit) {
            (void)appendPart(out, s + pos, rest);
            break;
        }

        // _mc_take_byte_chunk: the longest whole-code-point prefix that fits.
        size_t take = 0;
        while (pos + take < n) {
            const size_t l = cpLenAt(s + pos + take, n - pos - take);
            if (take + l > limit) break;
            take += l;
        }

        // The LAST whitespace in that chunk (Python's `for idx, ch in enumerate(chunk): if ch.isspace()`).
        size_t split_at = (size_t)-1;
        for (size_t i = 0; i < take;) {
            const size_t l = cpLenAt(s + pos + i, take - i);
            if (isSpaceCp(decodeCp(s + pos + i, l))) split_at = i;
            i += l;
        }

        size_t cut = take;
        if (split_at != (size_t)-1 && split_at > 0 && split_at >= limit / 2) {
            // chunk[:split_at].rstrip(): split_at is a code point boundary and `split_at` counts bytes from the
            // start of this chunk, so its byte length is simply split_at.
            cut = skipSpaceBackward(s + pos, split_at);
        }
        if (cut == 0) {
            out.error = SplitError::CodePointTooLarge;
            return out;
        }
        if (!appendPart(out, s + pos, cut)) return out;
        pos = skipSpaceForward(s, n, pos + cut);
    }
    return out;
}

SplitResult singlePart(const char* s, size_t n) {
    SplitResult out;
    (void)appendPart(out, s, n);
    return out;
}

}  // namespace

const char* splitErrorText(SplitError e) {
    switch (e) {
        case SplitError::None: return "";
        case SplitError::LimitTooSmall: return "MC message limit is too small to send safely";
        case SplitError::CodePointTooLarge:
            return "MC message contains a character that is too large for the available byte limit";
        case SplitError::TooManyParts: return "MC message too long to auto-split (max 6 parts)";
        case SplitError::BodyLimitTooSmall: return "MC message limit is too small to auto-split safely";
        case SplitError::Unstable: return "MC message could not be split into safe chunks";
    }
    return "";
}

bool utf8Valid(const char* text, size_t len) {
    size_t at = 0;
    while (at < len) {
        const unsigned char c = (unsigned char)text[at];
        size_t need = 0;
        uint32_t cp = 0;
        if (c < 0x80) {
            need = 1;
            cp   = c;
        } else if (c >= 0xC2 && c <= 0xDF) {
            need = 2;
            cp   = c & 0x1Fu;
        } else if (c >= 0xE0 && c <= 0xEF) {
            need = 3;
            cp   = c & 0x0Fu;
        } else if (c >= 0xF0 && c <= 0xF4) {
            need = 4;
            cp   = c & 0x07u;
        } else {
            return false;
        }
        if (at + need > len) return false;
        for (size_t i = 1; i < need; ++i) {
            const unsigned char b = (unsigned char)text[at + i];
            if ((b & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (b & 0x3Fu);
        }
        if (need == 3 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) return false;
        if (need == 4 && (cp < 0x10000 || cp > 0x10FFFF)) return false;
        at += need;
    }
    return true;
}

SplitResult splitText(const char* text, size_t limit) {
    SplitResult out;
    if (text == nullptr) text = "";
    if (limit == 0) {
        out.error = SplitError::LimitTooSmall;
        return out;
    }
    // No MeshCore message may exceed MAX_TEXT_LEN, and the part buffer is that size. The app only ever asks for
    // 158 (DM) or the channel limit, both below this.
    if (limit > kMaxSplitPartBytes) limit = kMaxSplitPartBytes;

    const size_t n = strlen(text);
    // mesh_mc.py first returns [text.strip()] when the ORIGINAL bytes fit. A shorter trimmed text gives the
    // same single part either way; keeping this order is exact for whitespace-only drafts too.
    if (n <= limit) {
        const size_t a = skipSpaceForward(text, n, 0);
        const size_t b = skipSpaceBackward(text, a == n ? n : n);
        return singlePart(text + a, b > a ? b - a : 0);
    }

    const size_t a = skipSpaceForward(text, n, 0);
    const size_t b = skipSpaceBackward(text, n);
    if (a >= b) return SplitResult{};   // whitespace only and over the limit: OM produces no chunks
    const size_t body_n = b - a;

    SplitResult chunks = plainSplit(text + a, body_n, limit);
    if (chunks.error != SplitError::None) return chunks;
    if (chunks.count <= 1) return chunks;

    // _mc_split_text_by_bytes: re-split with the body limit of the widest "[N/N] " prefix until the count is
    // stable, at most four tries.
    for (int attempt = 0; attempt < 4; ++attempt) {
        const int total = chunks.count;
        if (total > kMaxAutoSplitParts) {
            out.error = SplitError::TooManyParts;
            return out;
        }
        char prefix[32];
        snprintf(prefix, sizeof(prefix), "[%u/%u] ", (unsigned)total, (unsigned)total);
        const size_t prefix_bytes = strlen(prefix);
        if (limit <= prefix_bytes) {
            out.error = SplitError::BodyLimitTooSmall;
            return out;
        }
        const size_t body_limit = limit - prefix_bytes;
        if (body_limit < kMinSplitBodyBytes) {
            out.error = SplitError::BodyLimitTooSmall;
            return out;
        }
        SplitResult next = plainSplit(text + a, body_n, body_limit);
        if (next.error != SplitError::None) return next;
        if (next.count == total) {
            out.count = total;
            for (int i = 0; i < total; ++i) {
                // Prefix then body by hand: the proof is body_limit = limit - bytes(prefix) and the stable
                // count, so the compiler's worst-case 160-byte body warning is impossible here. The explicit
                // bound check keeps a future caller from ever writing past the part buffer.
                const int prefix_n = snprintf(out.part[i], sizeof(out.part[i]), "[%d/%d] ", i + 1, total);
                const size_t body_n = strlen(next.part[i]);
                if (prefix_n < 0 || (size_t)prefix_n + body_n >= sizeof(out.part[i])) {
                    out.count = 0;
                    out.error = SplitError::Unstable;
                    return out;
                }
                memcpy(out.part[i] + prefix_n, next.part[i], body_n + 1);
            }
            return out;
        }
        chunks = next;
    }
    out.error = SplitError::Unstable;
    return out;
}

}  // namespace mc
}  // namespace om
