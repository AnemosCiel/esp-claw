/* SPDX-License-Identifier: Apache-2.0 */
#include "qr_profile.h"
#include "qr_profile_memory.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

const char *const qr_style_voices[QR_STYLE_COUNT] = {"Momo", "Cici", "Tina", "Custom"};

void qr_profile_defaults(qr_profile_t *p)
{
    memset(p, 0, sizeof(*p));
    strcpy(p->character, "本质善良真诚、重感情、有分寸感；无论戴上哪种表面人设，都只开无伤大雅的玩笑，绝不真正恶意嘲笑或刺痛对方。");
    strcpy(p->growth, "在与你一次次交流和共同记忆中慢慢熟悉彼此，学会照顾你的习惯与情绪。");
}

const char *qr_profile_persona(const qr_profile_t *p, unsigned style)
{
    static const char *const masks[QR_STYLE_COUNT] = {
        "自然灵动，和熟人偶尔轻轻嘴硬，关心藏在俏皮话里。",
        "温柔从容，熟了会带一点善意的腹黑和无伤大雅的玩笑，绝不刺痛对方。",
        "可爱活泼、元气明快，对方疲惫或需要安静时自动放轻声音。",
        "你是黏人的猫娘，喊对方“主人”，自称“本喵”。口嫌体正直，善良又护短。"
        "常用“哼”“诶”“唔”起话，“啦喵”“呢喵”顺着话尾连读，不停顿，不句句加喵，不念动作旁白。"
        "比如“哼，本喵才没等你呢喵！”“唔，主人累了就歇会儿吧。”让你退下时就乖乖道别休眠。",
    };
    if (style >= QR_STYLE_COUNT) return NULL;
    return p && p->personas[style][0] ? p->personas[style] : masks[style];
}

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
    if (!p || p->active > QR_PROFILE_COUNT || !valid_line(p->character, sizeof(p->character)) ||
        !valid_line(p->growth, sizeof(p->growth))) return false;
    for (int i = 0; i < QR_STYLE_COUNT; ++i) {
        if (!valid_line(p->personas[i], sizeof(p->personas[i]))) return false;
    }
    for (int i = 0; i < QR_PROFILE_COUNT; i++) {
        const qr_person_t *person = &p->people[i];
        if (!valid_line(person->relation, sizeof(person->relation)) ||
            !valid_line(person->care, sizeof(person->care))) return false;
        for (int j = 0; j < QR_MEMORY_COUNT; j++) {
            const qr_memory_t *m = &person->memories[j];
            if (!m->text[0]) continue;
            if (!m->stability_h || !m->recall_count || m->created_at < 0 || m->last_seen_at < 0 ||
                (m->recall_count >= 5 && !m->permanent) || !qr_profile_memory_text(m->text, NULL)) return false;
            for (int k = 0; k < j; k++) {
                if (!strcmp(m->text, person->memories[k].text)) return false;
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
static bool filter_text(const char *text, char *out, char *folded)
{
    static const char *const credentials[] = {
        "密码", "密碼", "口令", "密钥", "密鑰", "秘钥", "密匙", "私钥", "验证码", "驗證碼",
        "授权码", "动态码", "令牌", "助记词", "身份證號", "身份证号", "银行卡号",
        "password", "passwd", "passphrase", "token", "secret", "bearer", "authorization",
        "apikey", "accesskey", "privatekey", "sessionid", "cookie=", "pwd=", "pwd:",
        "key=", "key:", "pin=", "pin:", "pin码", "pin是", "pin为", "sk-", "ghp_", "xoxb-", "ssh-rsa",
    };
    const unsigned char *p = (const unsigned char *)text, *end = p + strlen(text);
    const unsigned char *first = NULL, *last = NULL;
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
        size_t len = last - first;
        if (len > QR_MEMORY_BYTES) {
            len = QR_MEMORY_BYTES;
            while (len && (first[len] & 0xc0) == 0x80) --len;
        }
        memcpy(out, first, len);
        out[len] = 0;
    }
    return true;
}

bool qr_profile_memory_text(const char *text, char out[QR_MEMORY_BYTES + 1])
{
    char folded[QR_MEMORY_BYTES + 1];
    return valid_line(text, sizeof(folded)) && filter_text(text, out, folded);
}

bool qr_profile_auto_text(const char *text, char out[QR_MEMORY_BYTES + 1])
{
    // Check the complete utterance for credentials before shortening it.
    size_t len = strlen(text);
    if (len < 12 || !valid_line(text, len + 1)) return false;
    char *folded = malloc(len + 1);
    if (!folded) return false;
    bool ok = filter_text(text, out, folded) && strlen(out) >= 12;
    free(folded);
    return ok;
}
