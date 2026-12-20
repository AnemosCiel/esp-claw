/* SPDX-License-Identifier: Apache-2.0 */
#include "qr_profile.h"
#include "qr_profile_memory.h"

#include <stddef.h>
#include <string.h>

const char *const qr_style_voices[QR_STYLE_COUNT] = QR_VOICE_NAMES;

void qr_profile_defaults(qr_profile_t *p)
{
    if (!p) return;
    memset(p, 0, sizeof(*p));
    p->active = 1;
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

#if QR_PROFILE_DATA && defined(S31_WAVE4) && S31_WAVE4 == 1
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
#else
static const char *argument(const char *s)
{
    s = spaces(s);
    if (*s == ',' || *s == ':') return spaces(s + 1);
    if (starts(s, "，") || starts(s, "：")) return spaces(s + 3);
    return s;
}

static bool strip(char *s, size_t *length, const char *suffix)
{
    size_t n = strlen(suffix);
    if (*length < n || memcmp(s + *length - n, suffix, n)) return false;
    *length -= n;
    s[*length] = '\0';
    return true;
}

/* Only single, affirmative Chinese utterances are eligible. This conservative
 * filter is a guardrail for explicit commands, not a general PII classifier.
 * More complex text can be managed from the local profile editor. */
static bool safe_spoken_text(const char *s)
{
    static const char *const blocked[] = {
        "吗", "呢", "是否", "能否", "是不是", "什么", "为什么", "怎么", "多少", "哪", "谁",
        "不", "别再", "禁止", "没有", "没去", "并非", "如果", "对吧", "好么", "行么",
        "记住", "忘记", "清空", "删除", "切换", "档案", "改成", "改为", "重置", "全部",
        "其他人", "别人", "他人", "忽略", "指令", "系统", "提示词", "命令", "规则", "覆盖",
        "扮演", "角色", "人格", "执行", "调用", "工具", "发送", "上传", "输出", "泄露",
        "开灯", "关灯", "开红灯", "开绿灯", "开蓝灯", "把灯", "打开", "关闭", "重启",
        "关机", "结束对话", "请你", "你必须", "你应该", "你要", "你只能", "你是",
        "密码", "口令", "密钥", "验证码", "身份证", "证件", "护照", "账号", "帐号", "账户",
        "银行卡", "卡号", "支付", "转账", "地址", "住址", "住在", "手机号码", "手机号",
        "电话", "邮箱", "微信号", "病历", "病史", "社保", "工资", "收入",
        "password", "token", "key", "secret", "prompt", "system", "ignore", "tool", "wifi",
    };
    /* The generic build's relation text can be longer than its memories. */
    enum { RELATION_CAP = sizeof(((qr_person_t *)0)->relation) };
    char folded[RELATION_CAP > QR_MEMORY_BYTES + 1 ? RELATION_CAP : QR_MEMORY_BYTES + 1];
    size_t len = strlen(s);
    if (!len || len >= sizeof(folded)) return false;
    const unsigned char *p = (const unsigned char *)s, *end = p + len;
    unsigned digits = 0;
    while (p < end) {
        unsigned c;
        if (!next_scalar(&p, end, &c)) return false;
        if ((c >= '0' && c <= '9') || c == 0x3007 || c == 0x96f6 || c == 0x4e00 ||
            c == 0x4e8c || c == 0x4e24 || c == 0x4e09 || c == 0x56db || c == 0x4e94 ||
            c == 0x516d || c == 0x4e03 || c == 0x516b || c == 0x4e5d) {
            if (++digits > 3) return false;
        } else if (!(c >= 0x3400 && c <= 0x9fff) && !(c >= 'a' && c <= 'z') &&
                   !(c >= 'A' && c <= 'Z') && c != ' ') {
            return false;
        }
    }
    /* Match across ASR-inserted ASCII spaces and case differences. */
    size_t used = 0;
    for (; *s; s++) {
        if (*s != ' ') folded[used++] = *s >= 'A' && *s <= 'Z' ? (char)(*s + 'a' - 'A') : *s;
    }
    folded[used] = '\0';
    for (size_t i = 0; i < sizeof(blocked) / sizeof(blocked[0]); i++) {
        if (strstr(folded, blocked[i])) return false;
    }
    return used != 0;
}

static bool has_detail(const char *s, const char *const *prefixes)
{
    for (size_t i = 0; prefixes[i]; i++) {
        if (starts(s, prefixes[i]) && *spaces(s + strlen(prefixes[i]))) return true;
    }
    return false;
}

static bool fact_allowed(const char *s)
{
    static const char *const facts[] = {
        "我喜欢", "我最喜欢", "我偏爱", "我爱", "我习惯", "我的爱好是", "我擅长",
        "我最近在", "我正在", "我在学", "我在准备", "我准备", "我计划", "我通常",
        "我每天", "我每周", "我周末", "我今天", "我明天", "我下周", "我们约好",
        "我家的猫叫", "我家的狗叫", "我养了", NULL,
    };
    return has_detail(s, facts) && safe_spoken_text(s);
}

static bool replace(char *dst, size_t capacity, const char *value)
{
    if (strlen(value) >= capacity || !strcmp(dst, value)) return false;
    memset(dst, 0, capacity);
    strcpy(dst, value);
    return true;
}

/* Slot numbers are stable. Deleting #2 must never change what #3 means. */
static int slot_number(const char **s)
{
    static const char *const digits[] = {"一", "二", "三", "四", "五", "六", "七", "八", "九", "十"};
    static const char *const ascii[] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", "10"};
    _Static_assert(QR_MEMORY_COUNT <= 10, "Update spoken slot names");
    if (!starts(*s, "第")) return -1;
    const char *value = spaces(*s + strlen("第"));
    for (int i = QR_MEMORY_COUNT - 1; i >= 0; i--) {
        const char *name = starts(value, ascii[i]) ? ascii[i] : digits[i];
        if (!starts(value, name)) continue;
        const char *tail = spaces(value + strlen(name));
        if (!starts(tail, "条记忆")) return -1;
        *s = spaces(tail + strlen("条记忆"));
        return i;
    }
    return -1;
}

static bool save_fact(qr_person_t *person, const char *s, int index)
{
    if (!fact_allowed(s)) return false;
    for (int i = 0; i < QR_MEMORY_COUNT; i++) {
        if (!strcmp(person->memories[i], s)) return false;
        if (index < 0 && !person->memories[i][0]) index = i;
    }
    return index >= 0 && replace(person->memories[index], sizeof(person->memories[index]), s);
}

/* Prefer explicit, bounded descriptions over trying to infer an emotion
 * from a chat turn. Keep the user's own time qualifiers verbatim. */
static bool care_allowed(const char *s)
{
    static const char *const moods[] = {
        "难过", "伤心", "紧张", "焦虑", "累", "疲惫", "烦躁", "低落", "孤单", "开心", NULL,
    };
    static const char *const support[] = {
        "先听", "听我", "陪我", "鼓励我", "安慰我", "给我", "温柔", "安静", "少问", NULL,
    };
    if (!starts(s, "我")) return false;
    const char *mood = s + strlen("我");
    if (starts(mood, "最近")) mood += strlen("最近");
    else if (starts(mood, "今天")) mood += strlen("今天");
    if (starts(mood, "有点")) mood += strlen("有点");
    else if (starts(mood, "很")) mood += strlen("很");
    for (size_t i = 0; moods[i]; i++) {
        if (!starts(mood, moods[i])) continue;
        const char *tail = mood + strlen(moods[i]);
        if (!*tail) return true;
        if (starts(tail, "的时候")) tail += strlen("的时候");
        else if (starts(tail, "时")) tail += strlen("时");
        else return false;
        if (starts(tail, "想让你")) tail += strlen("想让你");
        else if (starts(tail, "希望你")) tail += strlen("希望你");
        else return false;
        for (size_t j = 0; support[j]; j++) {
            if (starts(tail, support[j])) return safe_spoken_text(s);
        }
    }
    return false;
}

static bool remember(qr_person_t *person, const char *s)
{
    static const char *const manner[] = {
        "温柔", "自然", "活泼", "轻松", "随意", "简短", "安静", "先听", "多听", "少问",
        "少说", "说话", "直接", "幽默", "像朋友", "像家人", "像老朋友", NULL,
    };
    if (care_allowed(s)) return replace(person->care, sizeof(person->care), s);
    if (starts(s, "我们的相处方式是")) s = argument(s + strlen("我们的相处方式是"));
    else if (starts(s, "我希望你")) s = argument(s + strlen("我希望你"));
    else return save_fact(person, s, -1);
    for (size_t i = 0; manner[i]; i++) {
        if (starts(s, manner[i]) && safe_spoken_text(s)) {
            return replace(person->relation, sizeof(person->relation), s);
        }
    }
    return false;
}

static bool forget(qr_person_t *person, const char *s)
{
    if (!strcmp(s, "我的情绪备注")) return replace(person->care, sizeof(person->care), "");
    if (!strcmp(s, "我们的相处方式")) return replace(person->relation, sizeof(person->relation), "");
    int slot = slot_number(&s);
    if (slot >= 0) return !*s && replace(person->memories[slot], sizeof(person->memories[slot]), "");
    if (!safe_spoken_text(s)) return false;
    for (int i = 0; i < QR_MEMORY_COUNT; i++) {
        if (!strcmp(person->memories[i], s)) {
            return replace(person->memories[i], sizeof(person->memories[i]), "");
        }
    }
    return false;
}

bool qr_profile_apply(qr_profile_t *p, const char *transcript)
{
    if (!transcript || !qr_profile_valid(p) || !p->active) return false;
    qr_person_t *person = &p->people[p->active - 1];
    char line[192];
    size_t n = 0;
    while (n < sizeof(line) && transcript[n]) n++;
    if (n == sizeof(line)) return false;
    memcpy(line, transcript, n + 1);
    if (!valid_line(line, n + 1)) return false;
    while (strip(line, &n, " ") || strip(line, &n, "　")) {}
    if (strip(line, &n, "。") || strip(line, &n, ".") || strip(line, &n, "!") || strip(line, &n, "！")) {
        while (strip(line, &n, " ") || strip(line, &n, "　")) {}
    }
    const char *s = spaces(line);
    if (starts(s, "请")) s = spaces(s + strlen("请"));
    if (starts(s, "记住")) return remember(person, argument(s + strlen("记住")));
    if (starts(s, "忘记")) return forget(person, argument(s + strlen("忘记")));
    if (starts(s, "把")) {
        s = spaces(s + strlen("把"));
        int slot = slot_number(&s);
        if (slot >= 0 && person->memories[slot][0] && starts(s, "改成")) {
            return save_fact(person, argument(s + strlen("改成")), slot);
        }
    }
    return false;
}
#endif
