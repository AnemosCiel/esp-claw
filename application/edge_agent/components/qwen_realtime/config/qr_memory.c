// SPDX-License-Identifier: Apache-2.0
#include "qr_profile_memory.h"

#if QR_PROFILE_DATA && defined(S31_WAVE4) && S31_WAVE4 == 1

#include <string.h>

// SplitMix64's bijective finalizer. IDs are opaque selectors, never proof of
// authorization. The owner checks the current slot, revision and turn token.
static uint64_t mix(uint64_t n)
{
    n = (n ^ (n >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    n = (n ^ (n >> 27)) * UINT64_C(0x94d049bb133111eb);
    return n ^ (n >> 31);
}

bool qr_memory_id(const qr_profile_t *p, unsigned index, char out[QR_MEMORY_ID_CAP])
{
    if (!out) return false;
    out[0] = 0;
    if (!p || !p->revision || !p->active || p->active > QR_PROFILE_COUNT ||
        index >= QR_MEMORY_COUNT || !p->people[p->active - 1].memories[index][0]) return false;
    // Two words retain the full 64-bit revision and distinct slot/position.
    uint64_t position = ((uint64_t)p->active << 8) | index;
    uint64_t a = mix(p->revision + mix(position));
    uint64_t b = mix(a ^ position);
    static const char hex[] = "0123456789abcdef";
    for (unsigned i = 0; i < 16; ++i) {
        out[15 - i] = hex[a & 15];
        out[31 - i] = hex[b & 15];
        a >>= 4;
        b >>= 4;
    }
    out[32] = 0;
    return true;
}

// Require fully bounded fields, including an all-zero tail. A truncated or
// embedded-NUL JSON string must also be rejected before constructing req.
static bool clean(const char *field, size_t cap)
{
    const char *end = field + cap;
    const char *s = memchr(field, 0, cap);
    if (!s) return false;
    while (s < end) if (*s++) return false;
    return true;
}

bool qr_memory_edit(qr_profile_t *p, const qr_memory_request_t *req)
{
    if (!p || !p->active || p->active > QR_PROFILE_COUNT || !req ||
        !clean(req->id, sizeof(req->id)) || !clean(req->text, sizeof(req->text))) return false;
    bool add = req->op == QR_MEMORY_ADD;
    bool remove = req->op == QR_MEMORY_DELETE;
    if ((!add && !remove && req->op != QR_MEMORY_UPDATE) ||
        (add ? req->id[0] != 0 : strlen(req->id) != QR_MEMORY_ID_CAP - 1) ||
        (remove && req->text[0])) return false;
    char text[QR_MEMORY_BYTES + 1] = {0};
    if (!remove && !qr_profile_memory_text(req->text, text)) return false;

    qr_person_t *person = &p->people[p->active - 1];
    char *target = NULL;
    for (unsigned i = 0; i < QR_MEMORY_COUNT; ++i) {
        char *entry = person->memories[i];
        if (!entry[0]) {
            if (add && !target) target = entry;
            continue;
        }
        if (!remove && !strcmp(text, entry)) return false;
        if (!add) {
            char id[QR_MEMORY_ID_CAP];
            if (qr_memory_id(p, i, id) && !strcmp(req->id, id)) target = entry;
        }
    }
    if (!target) return false;
    memcpy(target, text, sizeof(text));
    return qr_profile_valid(p);
}
#endif
