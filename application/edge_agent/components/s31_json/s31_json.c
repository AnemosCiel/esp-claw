// SPDX-License-Identifier: Apache-2.0
#include "s31_json.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
static SRWLOCK parse_lock = SRWLOCK_INIT;
#else
#include <pthread.h>
static pthread_mutex_t parse_lock = PTHREAD_MUTEX_INITIALIZER;
#endif

enum { DEPTH_LIMIT = 16 };

typedef struct {
    const unsigned char *p;
    const unsigned char *end;
} cursor_t;

static bool take(cursor_t *s, unsigned char c)
{
    if (s->p == s->end || *s->p != c) {
        return false;
    }
    ++s->p;
    return true;
}

static void whitespace(cursor_t *s)
{
    while (s->p < s->end) {
        unsigned char c = *s->p;
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
            break;
        }
        ++s->p;
    }
}

static int hex4(cursor_t *s)
{
    if (s->end - s->p < 4) {
        return -1;
    }
    int value = 0;
    for (int i = 0; i < 4; ++i) {
        unsigned char c = *s->p++;
        value *= 16;
        if (c >= '0' && c <= '9') {
            value += c - '0';
        } else if (c >= 'a' && c <= 'f') {
            value += c - 'a' + 10;
        } else if (c >= 'A' && c <= 'F') {
            value += c - 'A' + 10;
        } else {
            return -1;
        }
    }
    return value;
}

static bool escape(cursor_t *s)
{
    if (s->p == s->end) {
        return false;
    }
    if (!take(s, 'u')) {
        unsigned char c = *s->p++;
        return c && strchr("\"\\/bfnrt", c);
    }
    int code = hex4(s);
    if (code >= 0xd800 && code <= 0xdbff) {
        if (!take(s, '\\') || !take(s, 'u')) {
            return false;
        }
        int low = hex4(s);
        return low >= 0xdc00 && low <= 0xdfff;
    }
    return code > 0 && (code < 0xdc00 || code > 0xdfff);
}

// First continuation bounds exclude overlong forms, surrogate code points
// and values above U+10FFFF. The caller consumed the non-ASCII lead byte.
static bool utf8_tail(cursor_t *s, unsigned char lead)
{
    if (lead < 0xc2 || lead > 0xf4) {
        return false;
    }
    int count = lead < 0xe0 ? 1 : lead < 0xf0 ? 2 : 3;
    if (s->end - s->p < count) {
        return false;
    }
    unsigned char first = *s->p;
    if ((lead == 0xe0 && first < 0xa0) || (lead == 0xed && first > 0x9f) ||
        (lead == 0xf0 && first < 0x90) || (lead == 0xf4 && first > 0x8f)) {
        return false;
    }
    while (count--) {
        if ((*s->p++ & 0xc0) != 0x80) {
            return false;
        }
    }
    return true;
}

bool s31_utf8(const char *text, size_t len)
{
    if (!text) return false;
    cursor_t s = {(const unsigned char *)text, (const unsigned char *)text + len};
    while (s.p < s.end) {
        unsigned char ch = *s.p++;
        if (!ch || (ch >= 0x80 && !utf8_tail(&s, ch))) return false;
    }
    return true;
}

static bool quoted(cursor_t *s)
{
    if (!take(s, '"')) {
        return false;
    }
    while (s->p < s->end) {
        unsigned char c = *s->p++;
        if (c == '"') {
            return true;
        }
        if (c < 0x20 || (c == '\\' && !escape(s)) || (c >= 0x80 && !utf8_tail(s, c))) {
            return false;
        }
    }
    return false;
}

static bool digits(cursor_t *s)
{
    const unsigned char *start = s->p;
    while (s->p < s->end && *s->p >= '0' && *s->p <= '9') {
        ++s->p;
    }
    return start != s->p;
}

static bool number(cursor_t *s, bool uint_only)
{
    const unsigned char *start = s->p;
    if (!uint_only) {
        take(s, '-');
    }
    if (!take(s, '0') && !digits(s)) {
        return false;
    }
    if (uint_only) {
        return s->p - start <= 10;
    }
    if (take(s, '.') && !digits(s)) {
        return false;
    }
    if (take(s, 'e') || take(s, 'E')) {
        if (!take(s, '+')) {
            take(s, '-');
        }
        return digits(s);
    }
    return true;
}

static bool scalar(cursor_t *s, bool uint_only)
{
    if (*s->p == '"') {
        return quoted(s);
    }
    const char *literal;
    switch (*s->p) {
    case 't': literal = "true"; break;
    case 'f': literal = "false"; break;
    case 'n': literal = "null"; break;
    default: return number(s, uint_only);
    }
    size_t n = strlen(literal);
    if ((size_t)(s->end - s->p) < n || memcmp(s->p, literal, n)) {
        return false;
    }
    s->p += n;
    return true;
}

// Each iteration consumes one value. An object key belongs to its child
// node in cJSON. Validate the complete grammar before spending any heap.
static bool preflight(cursor_t s, unsigned max_depth, unsigned remaining, bool uint_only)
{
    unsigned char close[DEPTH_LIMIT];
    unsigned depth = 0;
    for (;;) {
        whitespace(&s);
        if (depth && close[depth - 1] == '}') {
            if (!quoted(&s)) {
                return false;
            }
            whitespace(&s);
            if (!take(&s, ':')) {
                return false;
            }
            whitespace(&s);
        }
        if (!remaining || s.p == s.end) {
            return false;
        }
        --remaining;
        if (*s.p == '[' || *s.p == '{') {
            if (depth >= DEPTH_LIMIT || depth >= max_depth) {
                return false;
            }
            close[depth++] = *s.p++ == '[' ? ']' : '}';
            whitespace(&s);
            if (s.p == s.end || *s.p != close[depth - 1]) {
                continue;
            }
        } else if (!scalar(&s, uint_only)) {
            return false;
        }

        // A completed value can end any number of enclosing containers.
        whitespace(&s);
        while (depth && take(&s, close[depth - 1])) {
            --depth;
            whitespace(&s);
        }
        if (!depth) {
            return s.p == s.end;
        }
        if (!take(&s, ',')) {
            return false;
        }
    }
}

static int compare_keys(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

// Compare decoded names. Avoid scratch allocation for small wire objects,
// and sort wide profiles without reordering the caller's cJSON tree.
static bool unique_keys(const cJSON *object, bool *duplicate)
{
    size_t count = 0;
    const cJSON *field;
    cJSON_ArrayForEach(field, object) {
        ++count;
    }
    if (count <= 16) {
        cJSON_ArrayForEach(field, object) {
            for (const cJSON *other = field->next; other; other = other->next) {
                if (!strcmp(field->string, other->string)) {
                    *duplicate = true;
                    return false;
                }
            }
        }
        return true;
    }
    if (count > SIZE_MAX / sizeof(const char *)) {
        return false;
    }
    const char **keys = cJSON_malloc(count * sizeof(*keys));
    if (!keys) {
        return false;
    }
    size_t i = 0;
    cJSON_ArrayForEach(field, object) {
        keys[i++] = field->string;
    }
    qsort(keys, count, sizeof(*keys), compare_keys);
    for (i = 1; i < count; ++i) {
        if (!strcmp(keys[i - 1], keys[i])) {
            *duplicate = true;
            break;
        }
    }
    cJSON_free(keys);
    return !*duplicate;
}

static bool valid_tree(const cJSON *node, bool *duplicate)
{
    if ((cJSON_IsNumber(node) && !isfinite(node->valuedouble)) ||
        (cJSON_IsObject(node) && !unique_keys(node, duplicate))) {
        return false;
    }
    const cJSON *child;
    cJSON_ArrayForEach(child, node) {
        if (!valid_tree(child, duplicate)) {
            return false;
        }
    }
    return true;
}

static cJSON *parse(const char *text, size_t len, size_t max_bytes,
                    unsigned max_depth, unsigned max_nodes, bool uint_only, bool *duplicate)
{
    bool ignored;
    if (!duplicate) {
        duplicate = &ignored;
    }
    *duplicate = false;
    if (!text || !len || len > max_bytes || len > PTRDIFF_MAX || !max_nodes) {
        return NULL;
    }
    const unsigned char *bytes = (const unsigned char *)text;
    cursor_t span = {bytes, bytes + len};
    if (!preflight(span, max_depth, max_nodes, uint_only)) {
        return NULL;
    }

    // Even successful parses write cJSON's process-global error location.
    const char *end = NULL;
#ifdef _WIN32
    AcquireSRWLockExclusive(&parse_lock);
#else
    if (pthread_mutex_lock(&parse_lock)) {
        return NULL;
    }
#endif
    cJSON *root = cJSON_ParseWithLengthOpts(text, len, &end, false);
#ifdef _WIN32
    ReleaseSRWLockExclusive(&parse_lock);
#else
    pthread_mutex_unlock(&parse_lock);
#endif
    if (!root) {
        return NULL;
    }
    span.p = (const unsigned char *)end;
    whitespace(&span);
    if (span.p != span.end || !valid_tree(root, duplicate)) {
        cJSON_Delete(root);
        return NULL;
    }
    return root;
}

cJSON *s31_json_parse(const char *text, size_t len, size_t max_bytes,
                      unsigned max_depth, unsigned max_nodes)
{
    return parse(text, len, max_bytes, max_depth, max_nodes, false, NULL);
}

cJSON *s31_json_parse_uint(const char *text, size_t len, size_t max_bytes,
                           unsigned max_depth, unsigned max_nodes, bool *duplicate)
{
    return parse(text, len, max_bytes, max_depth, max_nodes, true, duplicate);
}
