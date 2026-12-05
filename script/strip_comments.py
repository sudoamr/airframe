#!/usr/bin/env python3
"""Strip C/C++/Objective-C comments, keeping every newline and every literal.

Two sources that strip to the same bytes compile to the same object: same
tokens, and every token on the same line (so __LINE__ is unchanged). Used by
reuse-build to recognise files that differ only in comments.

Handles: // and /* */ comments, "..." and '...' literals with escapes, encoding
prefixes (u8 L u U), raw strings R"delim(...)delim", line splices, and C++14
digit separators (1'000) so they aren't taken for char literals.
"""
import re
import sys

_RAW_OPEN = re.compile(rb'"([^ ()\\\t\n]{0,16})\(')
_RAW_PREFIXES = (b"R", b"u8R", b"LR", b"uR", b"UR")


def _word_before(src: bytes, i: int) -> bytes:
    k = i - 1
    while k >= 0 and (chr(src[k]).isalnum() or src[k] == 0x5F):
        k -= 1
    return src[k + 1:i]


def strip(src: bytes) -> bytes:
    out = bytearray()
    i, n = 0, len(src)
    while i < n:
        c = src[i]
        if c == 0x2F and i + 1 < n and src[i + 1] == 0x2F:  # //
            j = i + 2
            while j < n:
                if src[j] == 0x0A:
                    k = j - 1
                    while k > i and src[k] == 0x0D:
                        k -= 1
                    if src[k] == 0x5C:  # line splice continues the comment
                        out += b"\n"
                        j += 1
                        continue
                    break
                j += 1
            out += b" "
            i = j
        elif c == 0x2F and i + 1 < n and src[i + 1] == 0x2A:  # /*
            j = src.find(b"*/", i + 2)
            j = n if j < 0 else j + 2
            out += b" " + b"\n" * src.count(b"\n", i, j)
            i = j
        elif c == 0x22:  # "
            raw = _RAW_OPEN.match(src, i) if _word_before(src, i) in _RAW_PREFIXES else None
            if raw is not None:  # raw string R"delim( ... )delim"
                end = b")" + raw.group(1) + b'"'
                j = src.find(end, raw.end())
                j = n if j < 0 else j + len(end)
                out += src[i:j]
                i = j
                continue
            j = i + 1
            while j < n and src[j] != 0x22:
                if src[j] == 0x5C:
                    j += 1
                elif src[j] == 0x0A:
                    break
                j += 1
            out += src[i:j + 1]
            i = j + 1
        elif c == 0x27:  # ' : char literal, unless a digit separator
            word = _word_before(src, i)
            if word and word not in (b"u8", b"L", b"u", b"U"):
                out.append(c)  # inside a number or identifier: separator
                i += 1
                continue
            j = i + 1
            while j < n and src[j] != 0x27:
                if src[j] == 0x5C:
                    j += 1
                elif src[j] == 0x0A:
                    break
                j += 1
            out += src[i:j + 1]
            i = j + 1
        else:
            out.append(c)
            i += 1
    return bytes(out)


if __name__ == "__main__":
    for p in sys.argv[1:]:
        sys.stdout.buffer.write(strip(open(p, "rb").read()))
