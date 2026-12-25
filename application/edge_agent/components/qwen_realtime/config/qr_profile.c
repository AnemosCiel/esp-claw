/* SPDX-License-Identifier: Apache-2.0 */
#include "qr_profile.h"
#include "qr_profile_memory.h"

#include <stddef.h>
#include <string.h>

const char *const qr_style_voices[QR_STYLE_COUNT] = QR_VOICE_NAMES;

/* Reject overlong encodings, lone continuations, surrogates and non-scalars.
 * All fields are one line. Invisible separators and bidi overrides must not
 * turn one visible preference into a second, hidden prompt. */
static bool next_scalar(const unsigned char **s, const unsigned char *end, unsigned *scalar)
{
    unsigned first = *(*s)++;
    unsigned n, value;
    if (first < 0x80) {
        n = 0;
        value = first;
    } else if (first >= 0xc2 && first <= 0xdf) {
        n = 1;
        value = first & 31;
    } else if (first >= 0xe0 && first <= 0xef) {
        n = 2;
        value = first & 15;
    } else if (first >= 0xf0 && first <= 0xf4) {
        n = 3;
        value = first & 7;
    } else {
        return false;
    }
    for (unsigned i = 0; i < n; i++) {
        if (*s == end || (**s & 0xc0) != 0x80) return false;
        value = (value << 6) | (*(*s)++ & 63);
    }
    *scalar = value;
    return !(n == 2 && value < 0x800) && !(n == 3 && value < 0x10000) &&
           !(value >= 0xd800 && value <= 0xdfff) && value <= 0x10ffff;
}

static bool valid_line(const char *s, size_t cap)
{
    const unsigned char *p = (const unsigned char *)s;
    const unsigned char *end = p + cap;
    while (p < end && *p) {
        unsigned c;
        if (!next_scalar(&p, end, &c) || c < 0x20 || (c >= 0x7f && c <= 0x9f) ||
            c == 0xad || c == 0x61c || (c >= 0x200b && c <= 0x200f) ||
            (c >= 0x2028 && c <= 0x202e) || (c >= 0x2060 && c <= 0x206f) || c == 0xfeff) {
            return false;
        }
    }
    return p < end;
}

bool qr_profile_valid(const qr_profile_t *p)
{
    if (!p || p->active > QR_PROFILE_COUNT || !valid_line(p->soul, sizeof(p->soul))) return false;
    for (int i = 0; i < QR_STYLE_COUNT; ++i) {
        if (!valid_line(p->styles[i], sizeof(p->styles[i]))) return false;
    }
    for (int i = 0; i < QR_PROFILE_COUNT; i++) {
        const qr_person_t *person = &p->people[i];
        if (!valid_line(person->relation, sizeof(person->relation)) ||
            !valid_line(person->care, sizeof(person->care))) return false;
        for (int j = 0; j < QR_MEMORY_COUNT; j++) {
            const char *fact = person->memories[j];
            if (!valid_line(fact, sizeof(person->memories[j]))) return false;
            for (int k = 0; *fact && k < j; k++) {
                if (!strcmp(fact, person->memories[k])) return false;
            }
        }
    }
    return true;
}

static bool starts(const char *s, const char *word)
{
    return strncmp(s, word, strlen(word)) == 0;
}

static const char *spaces(const char *s)
{
    while (*s == ' ' || starts(s, "　")) s += *s == ' ' ? 1 : 3;
    return s;
}

void qr_profile_excerpt(char *dst, size_t cap, const char *text)
{
    if (!dst || !cap) return;
    memset(dst, 0, cap);
    if (!text) return;
    size_t n = strlen(text);
    if (!valid_line(text, n + 1)) return;
    if (n >= cap) {
        n = cap - 1;
        while (n && ((unsigned char)text[n] & 0xc0) == 0x80) --n;
    }
    if (spaces(text) < text + n) memcpy(dst, text, n);
}

static bool whitespace(unsigned c)
{
    return c == ' ' || c == 0xa0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200a) ||
           c == 0x202f || c == 0x205f || c == 0x3000;
}

// Keep the original wording. Fold spacing, case and full-width ASCII only
// for credential detection, never to decide whether this is a user intent.
bool qr_profile_memory_text(const char *text, char out[QR_MEMORY_BYTES + 1])
{
    static const char *const credentials[] = {
        "密码", "密碼", "口令", "密钥", "密鑰", "秘钥", "密匙", "私钥", "验证码", "驗證碼",
        "授权码", "动态码", "令牌", "助记词", "身份證號", "身份证号", "银行卡号",
        "password", "passwd", "passphrase", "token", "secret", "bearer", "authorization",
        "apikey", "accesskey", "privatekey", "sessionid", "cookie=", "pwd=", "pwd:",
        "key=", "key:", "pin=", "pin:", "pin码", "pin是", "pin为", "sk-", "ghp_", "xoxb-", "ssh-rsa",
    };
    if (!valid_line(text, QR_MEMORY_BYTES + 1)) return false;
    const unsigned char *p = (const unsigned char *)text, *end = p + strlen(text);
    const unsigned char *first = NULL, *last = NULL;
    char folded[QR_MEMORY_BYTES + 1];
    size_t used = 0;
    while (p < end) {
        const unsigned char *start = p;
        unsigned c;
        if (!next_scalar(&p, end, &c) || c == 0x180e || (c >= 0xfff9 && c <= 0xfffb) ||
            (c >= 0xe0001 && c <= 0xe007f)) return false;
        if (whitespace(c)) continue;
        if (!first) first = start;
        last = p;
        if (c >= 0xff01 && c <= 0xff5e) c -= 0xfee0;
        if (c < 128) {
            folded[used++] = (char)(c >= 'A' && c <= 'Z' ? c + 'a' - 'A' : c);
        } else {
            memcpy(folded + used, start, p - start);
            used += p - start;
        }
    }
    if (!first) return false;
    folded[used] = 0;
    for (unsigned pass = 0; pass < 2; ++pass) {
        for (size_t i = 0; i < sizeof(credentials) / sizeof(*credentials); ++i) {
            if (strstr(folded, credentials[i])) return false;
        }
        if (pass == 0) {
            size_t n = 0;
            for (size_t i = 0; i < used; ++i) {
                if (folded[i] != '_' && folded[i] != '-') folded[n++] = folded[i];
            }
            folded[n] = 0;
        }
    }
    if (out) {
        memcpy(out, first, last - first);
        out[last - first] = 0;
    }
    return true;
}
