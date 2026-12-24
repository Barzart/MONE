/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "wifisave.h"

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Lee exactamente len caracteres hexadecimales (len par) en out. */
static bool unhex(const char *s, size_t len, uint8_t *out) {
    for (size_t i = 0; i < len; i += 2) {
        int hi = hexval(s[i]), lo = hexval(s[i + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i / 2] = (uint8_t)(hi << 4 | lo);
    }
    return true;
}

static bool same_ssid(const struct wifi_saved *a, const struct wifi_saved *b) {
    if (a->ssid_len != b->ssid_len) return false;
    for (int i = 0; i < a->ssid_len; i++) {
        if (a->ssid[i] != b->ssid[i]) return false;
    }
    return true;
}

static bool parse_line(const char *s, size_t n, struct wifi_saved *e) {
    size_t sp = 0;
    while (sp < n && s[sp] != ' ') sp++;
    if (sp == 0 || sp > 64 || sp % 2 != 0 || sp == n) return false;
    const char *key = s + sp + 1;
    size_t klen = n - sp - 1;
    for (size_t i = 0; i < sizeof(*e); i++) ((uint8_t *)e)[i] = 0;
    if (!unhex(s, sp, e->ssid)) return false;
    e->ssid_len = (uint8_t)(sp / 2);
    static const char word[] = "abierta";
    if (klen == sizeof(word) - 1) {
        for (size_t i = 0; i < klen; i++) {
            if (key[i] != word[i]) return false;
        }
        e->open = true;
        return true;
    }
    return klen == 64 && unhex(key, 64, e->pmk);
}

int wifisave_parse(const char *data, size_t size, struct wifi_saved *out, int max) {
    int count = 0;
    size_t i = 0;
    while (i < size) {
        size_t start = i;
        while (i < size && data[i] != '\n') i++;
        size_t n = i - start;
        if (i < size) i++;
        if (n > 0 && data[start + n - 1] == '\r') n--;
        if (n == 0 || data[start] == '#' || n > 64 + 1 + 64) continue;
        struct wifi_saved e;
        if (!parse_line(data + start, n, &e)) continue;
        int at = 0;
        while (at < count && !same_ssid(&out[at], &e)) at++;
        if (at == count) {
            if (count == max) continue;
            count++;
        }
        out[at] = e;
        for (size_t k = 0; k < sizeof(e); k++) ((volatile uint8_t *)&e)[k] = 0;
    }
    return count;
}

static const char digits[] = "0123456789abcdef";

size_t wifisave_format(const struct wifi_saved *list, int count, char *buf, size_t cap) {
    static const char head[] = "# Redes wifi guardadas (solo el kernel lee este archivo)\n";
    size_t pos = 0;
    for (size_t i = 0; head[i] != '\0'; i++) {
        if (pos == cap) return 0;
        buf[pos++] = head[i];
    }
    for (int k = 0; k < count; k++) {
        const struct wifi_saved *e = &list[k];
        if (e->ssid_len == 0 || e->ssid_len > 32) continue;
        if (pos + (size_t)e->ssid_len * 2 + 1 + 64 + 1 > cap) return 0;
        for (int i = 0; i < e->ssid_len; i++) {
            buf[pos++] = digits[e->ssid[i] >> 4];
            buf[pos++] = digits[e->ssid[i] & 15];
        }
        buf[pos++] = ' ';
        if (e->open) {
            static const char word[] = "abierta";
            for (size_t i = 0; word[i] != '\0'; i++) buf[pos++] = word[i];
        } else {
            for (int i = 0; i < 32; i++) {
                buf[pos++] = digits[e->pmk[i] >> 4];
                buf[pos++] = digits[e->pmk[i] & 15];
            }
        }
        buf[pos++] = '\n';
    }
    return pos;
}
