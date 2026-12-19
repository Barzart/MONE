/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "utf8.h"

uint32_t utf8_next(const char **s) {
    const uint8_t *p = (const uint8_t *)*s;
    uint32_t c = p[0];
    int extra = 0;
    if (c >= 0xf0) { c &= 0x07; extra = 3; }
    else if (c >= 0xe0) { c &= 0x0f; extra = 2; }
    else if (c >= 0xc0) { c &= 0x1f; extra = 1; }
    p++;
    for (int i = 0; i < extra && (*p & 0xc0) == 0x80; i++) {
        c = (c << 6) | (*p++ & 0x3f);
    }
    *s = (const char *)p;
    return c;
}

void utf8_put(char *out, size_t size, size_t *pos, uint32_t cp) {
    int n = cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
    if (*pos + (size_t)n >= size) {
        return;
    }
    if (n == 1) {
        out[(*pos)++] = (char)cp;
    } else if (n == 2) {
        out[(*pos)++] = (char)(0xc0 | (cp >> 6));
        out[(*pos)++] = (char)(0x80 | (cp & 0x3f));
    } else if (n == 3) {
        out[(*pos)++] = (char)(0xe0 | (cp >> 12));
        out[(*pos)++] = (char)(0x80 | ((cp >> 6) & 0x3f));
        out[(*pos)++] = (char)(0x80 | (cp & 0x3f));
    } else {
        out[(*pos)++] = (char)(0xf0 | (cp >> 18));
        out[(*pos)++] = (char)(0x80 | ((cp >> 12) & 0x3f));
        out[(*pos)++] = (char)(0x80 | ((cp >> 6) & 0x3f));
        out[(*pos)++] = (char)(0x80 | (cp & 0x3f));
    }
}

void utf16_to_utf8(const uint16_t *in, size_t len, char *out, size_t size) {
    size_t pos = 0;
    for (size_t i = 0; i < len; i++) {
        uint32_t cp = in[i];
        if (cp >= 0xd800 && cp < 0xdc00 && i + 1 < len && in[i + 1] >= 0xdc00 && in[i + 1] < 0xe000) {
            cp = 0x10000 + ((cp - 0xd800) << 10) + (in[i + 1] - 0xdc00u);
            i++;
        }
        utf8_put(out, size, &pos, cp);
    }
    out[pos] = '\0';
}

uint32_t unicode_fold(uint32_t c) {
    if (c >= 'A' && c <= 'Z') return c + 32;
    if (c >= 0xc0 && c <= 0xde && c != 0xd7) return c + 32; /* À-Þ → à-þ */
    return c;
}

bool name_equal(const char *a, const char *b, size_t blen) {
    const char *bend = b + blen;
    while (*a != '\0' && b < bend) {
        if (unicode_fold(utf8_next(&a)) != unicode_fold(utf8_next(&b))) return false;
    }
    return *a == '\0' && b == bend;
}
